/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: MIT
 */

#include "core/containers/array.inl"
#include "core/containers/hash_map.inl"
#include "core/containers/vector.inl"
#include "core/list.inl"
#include "core/math/matrix4x4.inl"
#include "core/math/vector3.inl"
#include "core/math/vector4.inl"
#include "core/memory/globals.h"
#include "core/memory/memory.inl"
#include "core/memory/temp_allocator.inl"
#include "core/strings/string_id.inl"
#include "core/thread/task_manager.h"
#include "resource/expression_language.h"
#include "resource/level_resource.h"
#include "resource/particles_resource.inl"
#include "resource/resource_manager.h"
#include "world/material.h"
#include "world/material_manager.h"
#include "world/particles.h"
#include "world/render_world.h"
#include "world/scene_graph.h"
#include <algorithm>
#include <atomic>
#include <bx/math.h>
#include <math.h>
#include <string.h>

namespace crown
{
static const u32 PARTICLES_PER_RANGE = 512;
static const u32 SPAWN_BATCH_SIZE = 64;
static const u32 PARALLEL_WORK = 65536;
static const u32 MAX_PARTICLE_COST = 8;
using particles_resource::MAX_BLOCKS;
CE_STATIC_ASSERT(PARTICLES_PER_RANGE == 32 * 16);
CE_STATIC_ASSERT(sizeof(ParticleEmitter) <= particles_resource::ALIGNMENT);
CE_STATIC_ASSERT(sizeof(ParticleCloudInstance) <= particles_resource::ALIGNMENT);
CE_STATIC_ASSERT(sizeof(ParticleSimulation) <= 2 * particles_resource::ALIGNMENT);
CE_STATIC_ASSERT(particles_resource::MAX_SLOTS / 8 <= UINT16_MAX);
CE_STATIC_ASSERT(particles_resource::MAX_SLOTS < (1u << 19));
CE_STATIC_ASSERT(particles_resource::BLOCK_SIZE / sizeof(f32) < (1u << 11));

struct ParticleBlock
{
	CE_ALIGN_DECL(particles_resource::BLOCK_ALIGNMENT, u8 data[particles_resource::BLOCK_SIZE]);
};

struct TriggeredCloud;

struct ParticleChildPool
{
	struct Line
	{
		CE_ALIGN_DECL(CROWN_CACHE_LINE_SIZE, u8 data[CROWN_CACHE_LINE_SIZE]);
	};

	ParticleStorage *storage;
	Array<Line> lines;
	TriggeredCloud *free;
	u32 next;
	u32 stride;

	explicit ParticleChildPool(ParticleStorage &storage)
		: storage(&storage)
		, lines(*storage._allocator)
		, free(NULL)
		, next(0)
		, stride(0)
	{
	}
};

ParticleStorage::ParticleStorage(Allocator &a)
	: _allocator(&a)
	, _pool(a, 16, particles_resource::BLOCK_SIZE, particles_resource::BLOCK_ALIGNMENT)
	, _metadata_pools(a)
	, _free_blocks(a)
	, _child_blocks(a)
	, _children(a)
	, _num_free(0)
	, _next_block(0)
	, _reserved_blocks(0)
	, _reserved_slots(0)
	, _byte_limit(particles_resource::MAX_BYTES)
	, _slot_limit(particles_resource::MAX_SLOTS)
	, _quad_vertices(BGFX_INVALID_HANDLE)
	, _quad_indices(BGFX_INVALID_HANDLE)
	, _vertex_id(false)
	, _particles_skipped(0)
	, _draws_skipped(0)
{
	for (u32 i = 0; i < countof(_quad_layouts); ++i) {
		bgfx::VertexLayout &layout = _quad_layouts[i];
		layout.begin()
		.add(bgfx::Attrib::Position, 3, bgfx::AttribType::Float)
		.add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float);
		for (u32 j = 0; j < i; ++j)
			layout.add(bgfx::Attrib::Enum(bgfx::Attrib::TexCoord7 - j), 4, bgfx::AttribType::Float);

		layout.end();
	}
}

ParticleStorage::~ParticleStorage()
{
	for (auto it = hash_map::begin(_metadata_pools); it != hash_map::end(_metadata_pools); ++it) {
		HASH_MAP_SKIP_HOLE(_metadata_pools, it);
		CE_DELETE(*_allocator, it->second);
	}

	if (bgfx::isValid(_quad_vertices))
		bgfx::destroy(_quad_vertices);

	if (bgfx::isValid(_quad_indices))
		bgfx::destroy(_quad_indices);
}

bool ParticleStorage::can_reserve(u64 blocks, u64 slots) const
{
	return _reserved_blocks + blocks <= _byte_limit / particles_resource::BLOCK_SIZE
		&& _reserved_slots + slots <= _slot_limit;
}

PoolAllocator &ParticleStorage::metadata_pool(u32 size)
{
	const u32 granularity = particles_resource::BLOCK_ALIGNMENT;
	const u32 size_class = (size + granularity - 1) / granularity;
	PoolAllocator *pool = hash_map::get(_metadata_pools, size_class, (PoolAllocator *)NULL);
	if (pool == NULL) {
		pool = CE_NEW(*_allocator, PoolAllocator)(*_allocator
			, 2
			, size_class *granularity
			, granularity
			);
		hash_map::set(_metadata_pools, size_class, pool);
	}

	return *pool;
}

// Root headers are contiguous. Only triggered clouds carry links and spawn state.
struct TriggeredCloud
{
	ParticleCloudInstance cloud;
	ListNode node;
	f64 time;
	u32 pending_births;
	u32 assigned_blocks;
	union
	{
		ParticleChildPool *pool;
		TriggeredCloud *next_free;
	};
	ParticleCloudInstance *source;
	ListNode follower;
	u32 source_index;
	Matrix4x4 spawn_pose;
	Vector3 inherited_velocity;
};

static TriggeredCloud &trigger(ParticleCloudInstance &cloud)
{
	return *(TriggeredCloud *)container_of(&cloud, TriggeredCloud, cloud);
}

// Optional follower head immediately before the block table, expiration masks after it.
static ListNode &followers(ParticleCloudInstance &cloud)
{
	return ((ListNode *)cloud.blocks())[-1];
}

///
static void update_source(TriggeredCloud &child, const Matrix4x4 &pose);

static void detach(TriggeredCloud &child, const Matrix4x4 *pose)
{
	if (pose && child.time < child.cloud.emitter->duration)
		update_source(child, *pose);
	child.source = NULL;
}

static void detach_followers(ParticleCloudInstance &cloud, const Matrix4x4 *pose = NULL)
{
	ListNode &head = followers(cloud);
	for (ListNode *node = head.next; node != &head; node = node->next) {
		TriggeredCloud *child = (TriggeredCloud *)container_of(node, TriggeredCloud, follower);
		detach(*child, pose);
	}

	list::init_head(head);
}

static u16 *expiration_masks(ParticleCloudInstance &cloud)
{
	return (u16 *)(cloud.blocks() + cloud.num_blocks);
}

// A particle's scalar arrays can span several blocks, but each array fits in one.
struct Particle
{
	u8 *const *blocks;
	u32 stride;
	u32 index;
	u8 *block;

	f32 *array_at(u32 offset) const
	{
		if (block)
			return (f32 *)(block + offset);

		const u32 size = particles_resource::BLOCK_SIZE;
		return (f32 *)(blocks[offset / size] + offset % size);
	}

	f32 *scalar(u32 channel) const
	{
		return array_at(channel * stride * sizeof(f32)) + index;
	}

	u8 *death_events(const ParticleSimulation &cloud) const
	{
		return (u8 *)array_at(cloud.scalar_count * stride * sizeof(f32)) + index;
	}

	Vector3 vector(u32 channel) const
	{
		return { *scalar(channel), *scalar(channel + 1), *scalar(channel + 2) };
	}
};

static Particle particle(const ParticleCloudInstance &cloud, u32 index)
{
	const u32 stride = cloud.particles_per_group;
	const u32 blocks = cloud.blocks_per_group;
	u8 *const *group = cloud.blocks() + index / stride * blocks;
	return { group, stride, index % stride, blocks == 1 ? *group : NULL };
}

// Zero spin is skipped entirely and authored lifetimes are positive.
struct ScalarInput
{
	const f32 *values;
	f32 constant;

	ScalarInput(const Particle &p, u32 channel, f32 value)
		: values(value == 0.0f ? p.scalar(channel) : NULL)
		, constant(value)
	{
	}

	f32 get(u32 i) const
	{
		return values ? values[i] : constant;
	}
};

struct VectorStream
{
	f32 *x;
	f32 *y;
	f32 *z;

	VectorStream(const Particle &p, u32 channel)
		: x(p.scalar(channel))
		, y(p.scalar(channel + 1))
		, z(p.scalar(channel + 2))
	{
	}

	Vector3 get(u32 i) const
	{
		return { x[i], y[i], z[i] };
	}

	void set(u32 i, const Vector3 &v) const
	{
		x[i] = v.x;
		y[i] = v.y;
		z[i] = v.z;
	}
};

static f32 random_unit(u32 &state)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return (f32)(state & 0x00ffffffu) / (f32)0x01000000u;
}

static f32 sample_range(u32 &state, f32 low, f32 high)
{
	return low == high ? low : low + (high - low) * random_unit(state);
}

static Vector3 random_direction(u32 &state)
{
	const f32 z = 2.0f * random_unit(state) - 1.0f;
	const f32 angle = PI_TWO * random_unit(state);
	const f32 radius = sqrtf(1.0f - z*z);
	return { radius *cosf(angle), radius *sinf(angle), z };
}

static Vector3 divide(const Vector3 &v, f32 length)
{
	return { v.x / length, v.y / length, v.z / length };
}

static Vector3 random_direction_in_plane(u32 &state, const Vector3 &axis)
{
	// Choose a reference that is not parallel to the normal.
	const Vector3 reference = fabsf(axis.z) < 0.9f ? VECTOR3_ZAXIS : VECTOR3_XAXIS;
	const Vector3 t = cross(reference, axis);
	const Vector3 tangent = divide(t, length(t));
	const f32 angle = PI_TWO * random_unit(state);
	return cosf(angle)*tangent + sinf(angle)*cross(axis, tangent);
}

static f32 curve_ratio(f32 time, f32 begin, f32 end)
{
	return fmaxf(0.0f, fminf(1.0f, (time - begin) / (end - begin)));
}

// Each group covers 64 mask words. Resetting end invalidates both levels.
static bool has_word(const ParticleMask &mask, u32 word)
{
	return word + 1 == mask.end
		|| ((mask.groups & (1u << (word / 64)))
		&& (mask.occupied[word / 64] & (1ull << (word % 64))));
}

void ParticleMask::set(u32 slot)
{
	const u32 word = slot / 64;
	const u32 group = word / 64;
	if (!end)
		groups = 0;
	if (!(groups & (1u << group))) {
		groups |= 1u << group;
		occupied[group] = 0;
	}

	const u64 bit = 1ull << (word % 64);
	if (!(occupied[group] & bit)) {
		occupied[group] |= bit;
		words[word] = 0;
		end = max(end, word + 1);
	}

	words[word] |= 1ull << (slot % 64);
}

void ParticleMask::clear(u32 slot)
{
	if (!has(slot))
		return;

	const u32 word = slot / 64;
	words[word] &= ~(1ull << (slot % 64));
	if (words[word])
		return;

	const u32 group = word / 64;
	occupied[group] &= ~(1ull << (word % 64));
	if (!occupied[group])
		groups &= ~(1u << group);
	if (!groups) {
		end = 0;
	} else if (word + 1 == end) {
		const u32 last = 31 - bx::countLeadingZeros(groups);
		end = (last + 1) * 64 - bx::countLeadingZeros(occupied[last]);
	}
}

bool ParticleMask::has(u32 slot) const
{
	const u32 word = slot / 64;
	return word < end && has_word(*this, word) && (words[word] & (1ull << (slot % 64))) != 0;
}

u32 ParticleMask::next(u32 first) const
{
	u32 word = first / 64;
	if (word >= end)
		return 0;

	if (has_word(*this, word)) {
		const u64 bits = words[word] & (~0ull << (first % 64));
		if (bits)
			return word * 64 + bx::countTrailingZeros(bits);
	}

	// end is one past the last occupied word, so a later word is guaranteed.
	if (++word == end)
		return 0;
	u32 group = word / 64;
	u64 available = (groups & (1u << group)) ? occupied[group] & (~0ull << (word % 64)) : 0;
	if (!available) {
		group = bx::countTrailingZeros(groups & (~0u << (group + 1)));
		available = occupied[group];
	}

	word = group * 64 + bx::countTrailingZeros(available);
	return word * 64 + bx::countTrailingZeros(words[word]);
}

// Size and lay out the same columns in two passes, with one allocation per growth.
static u32 layout(ParticleInstanceData &d, u8 *buffer, u32 capacity)
{
	const u32 words = (capacity + 63) / 64;
	u32 offset = 0;
	memory::grow_column(d.playing.words, offset, buffer, d.playing.end, words);
	memory::grow_column(d.linked.words, offset, buffer, d.linked.end, words);
	memory::grow_column(d.variables_dirty.words, offset, buffer, d.variables_dirty.end, words);
	memory::grow_column(d.dirty.words, offset, buffer, d.dirty.end, words);
	memory::grow_column(d.roots, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.num_roots, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.children, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.lifetime, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.loop, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.time, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.work, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.emission, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.pose, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.local_pose, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.linked_unit, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.linked_node_unit, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.flags, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.prev_flags, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.resource, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.parameters, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.num_parameters, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.variables, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.num_variables, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.pool, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.generation, offset, buffer, d.capacity, capacity);
	memory::grow_column(d.removed_id, offset, buffer, d.capacity, capacity);
	return offset;
}

void ParticleInstanceData::grow(Allocator &a)
{
	const u32 count = capacity ? capacity * 2 : 8;
	const u32 bytes = layout(*this, NULL, count);
	u8 *columns = (u8 *)a.allocate(bytes, CROWN_CACHE_LINE_SIZE);
	layout(*this, columns, count);
	a.deallocate(buffer);
	buffer = columns;
	capacity = count;
}

void ParticleInstanceData::set_variable(u32 slot, u32 id, f32 value)
{
	if (variables[slot][id] != value) {
		variables[slot][id] = value;
		if (num_parameters[slot])
			variables_dirty.set(slot);
	}
}

void ParticleInstanceData::update_variables(u32 slot)
{
	const ParticleParameter *params = parameters[slot];
	const f32 *values = variables[slot];
	f32 data[32];
	expression_language::Stack stack(data, countof(data));
	for (u32 i = 0; i < num_parameters[slot]; ++i) {
		stack.size = 0;
		expression_language::run(stack, params[i].program, values);
		*params[i].value = data[0];
	}
}

void ParticleInstanceData::mark_dirty(u32 slot)
{
	flags[slot] |= RenderableFlags::DIRTY;
	dirty.set(slot);
}

ParticleManager::ParticleManager(ParticleStorage &storage, RenderWorld &rw)
	: _marker(PARTICLE_MANAGER_MARKER)
	, _storage(&storage)
	, _render_world(&rw)
	, _data()
	, _free(default_allocator())
	, _error(NULL)
	, _draws(default_allocator())
	, _tasks(*storage._allocator)
	, _max_ranges(0)
	, _max_children(0)
	, _max_empty_children(0)
{
	_data.size = 1; // Slot zero is invalid.
}

ParticleManager::~ParticleManager()
{
	for (u32 i = 1; i < _data.size; ++i)
		if (_data.roots[i])
			destroy(((u32)_data.generation[i] << 16) | i);

	_storage->_allocator->deallocate(_data.buffer);
	_marker = 0;
}

static u32 cloud_data_size(u32 blocks, u32 aux_bytes, u32 sources)
{
	return blocks * sizeof(u8 *) + aux_bytes + sources * sizeof(ListNode);
}

// Charge a block in equivalent slots. Across all worlds the sum cannot exceed
// twice the slot limit, including children with no scalar arrays.
static const u32 SLOTS_PER_BLOCK = particles_resource::MAX_SLOTS / MAX_BLOCKS;
static const u32 MAX_COST = particles_resource::MAX_SLOTS + MAX_BLOCKS * SLOTS_PER_BLOCK;

static u32 child_class(const ParticleCloudInstance &cloud)
{
	const u32 cost = cloud.emitter->capacity + cloud.num_blocks * SLOTS_PER_BLOCK;
	return 31 - bx::countLeadingZeros(cost);
}

// Channel-less children only consume slots. Keep them out of the block budget.
static ParticleChildPool &child_pool(ParticleStorage &storage, const ParticleCloudInstance &cloud)
{
	return storage._children[2 * child_class(cloud) + (cloud.num_blocks == 0)];
}

// Claim addresses from storage reserved at play. Only pages with live data need entries.
static void assign_blocks(u8 **blocks, ParticleStorage &storage, u32 count)
{
	const u32 reused = min(storage._num_free, count);
	if (reused) {
		storage._num_free -= reused;
		memcpy(blocks, &storage._free_blocks[storage._num_free], reused * sizeof(u8 *));
	}

	for (u32 i = reused; i < count; ++i)
		blocks[i] = storage._child_blocks[storage._next_block++].data;
}

static u8 *activate_cloud(ParticleStorage &storage
	, ParticleCloudInstance &cloud
	, u8 *data
	, u32 seed
	)
{
	const ParticleEmitter &emitter = *cloud.emitter;
	cloud.random = seed == 0 ? 1 : seed;
	// Sample once per activation, independently of particle draws and later variable changes.
	u32 rate_seed = cloud.random ^ 0x85ebca6bu;
	cloud.rate_random = (u32)(random_unit(rate_seed) * 8192.0f);
	if (cloud.flags & ParticleCloudFlags::SOURCE) {
		list::init_head(*(ListNode *)data);
		data += sizeof(ListNode);
	}

	cloud.blocks_offset = (u32)(data - (u8 *)&cloud);
	if (cloud.flags & ParticleCloudFlags::TRIGGERED)
		trigger(cloud).assigned_blocks = 0;
	else
		assign_blocks((u8 **)data, storage, cloud.num_blocks);
	storage._reserved_blocks += cloud.num_blocks;
	storage._reserved_slots += emitter.capacity;
	return data + cloud_data_size(cloud.num_blocks, emitter.auxiliary_size, 0);
}

static void deactivate_cloud(ParticleStorage &storage, ParticleCloudInstance &cloud, u32 count)
{
	if (cloud.flags & ParticleCloudFlags::SOURCE)
		detach_followers(cloud);
	if (count) {
		memcpy(&storage._free_blocks[storage._num_free], cloud.blocks(), count * sizeof(u8 *));
		storage._num_free += count;
	}

	storage._reserved_blocks -= cloud.num_blocks;
	storage._reserved_slots -= cloud.emitter->capacity;
}

static void destroy_child(ParticleManager &manager, TriggeredCloud *child)
{
	deactivate_cloud(*manager._storage, child->cloud, child->assigned_blocks);
	list::remove(child->node);
	if (child->source)
		list::remove(child->follower);
	ParticleChildPool &pool = *child->pool;
	child->next_free = pool.free;
	pool.free = child;
}

void particle_simulation::bind_channels(ParticleSimulation &sim
	, ParticleEmitter &emitter
	, ParticleVisual *visuals
	, const ParticleCloud &cloud
	, const ParticleChannels &channels
	, const u8 *base
	, const u8 *tables
	)
{
	sim.scalar_count = cloud.scalar_count;
	emitter.spawn = (const ParticleSpawn *)(base + channels.spawn_offset);
	const u8 *init = (cloud.flags & ParticleCloudFlags::BOUND_INIT) ? tables : base;
	emitter.init_values = (const f32 *)(init + channels.init_values_offset);

	const u8 *motion = (cloud.flags & ParticleCloudFlags::BOUND_MOTION) ? tables : base;
	sim.motion = (const f32 *)(motion + channels.motion_offset);
	sim.num_forces = channels.num_forces;
	sim.num_drags = channels.num_drags;
	sim.age_index = channels.age_index;
	sim.lifetime_index = channels.lifetime_index;
	sim.position_index = channels.position_index;
	sim.velocity_index = channels.velocity_index;
	sim.rotation_index = channels.rotation_index;
	sim.angular_velocity_index = channels.angular_velocity_index;
	sim.constant_lifetime = channels.constant_lifetime;
	sim.constant_spin = channels.constant_spin;
	sim.constant_axes = channels.constant_axes;
	memcpy(sim.constant_velocity, channels.constant_velocity, sizeof(channels.constant_velocity));
	if (cloud.scalar_count > 64)
		sim.copy_masks = (const u64 *)(base + channels.copy_mask);
	else
		sim.copy_mask = channels.copy_mask;

	sim.visuals = visuals;
	sim.num_visuals = channels.num_visuals;
	sim.num_dynamic_visuals = channels.num_dynamic_visuals;
	const ParticleVisualDesc *desc = (const ParticleVisualDesc *)(&channels + 1);
	sim.orbit = (cloud.flags & ParticleCloudFlags::ORBIT)
		? (const ParticleOrbit *)(base + channels.orbit_offset)
		: NULL;
	for (u32 i = 0; i < sim.num_visuals; ++i) {
		ParticleVisual &op = visuals[i];
		op.output = desc[i].output;
		op.base = desc[i].base;
		op.components = desc[i].components;
		op.lifetime_interpolation = desc[i].lifetime_interpolation;
		op.speed_interpolation = desc[i].speed_interpolation;
		op.lifetime = desc[i].lifetime_offset
			? (const ParticleCurve *)(base + desc[i].lifetime_offset)
			: NULL;
		op.speed = desc[i].speed_offset
			? (const ParticleCurve *)(base + desc[i].speed_offset)
			: NULL;
		op.range = op.speed
			? (const f32 *)((desc[i].bound ? tables : base) + desc[i].range_offset)
			: NULL;
	}
}

void particle_simulation::bind_parameters(ParticleParameter *params
	, ParticleEmitter *emitters
	, ParticleEmitterLink *links
	, u8 *tables
	, const ParticlesResource *resource
	)
{
	const u8 *base = (const u8 *)resource;
	const ParticleBinding *bindings = (const ParticleBinding *)(resource + 1);
	for (u32 i = 0; i < resource->num_bindings; ++i) {
		const ParticleBinding &binding = bindings[i];
		params[i].program = (const u32 *)(base + binding.bytecode_offset);
		switch (binding.target) {
		case ParticleBindingTarget::RATE_MIN:
			params[i].value = &emitters[binding.offset].rate_min;
			break;
		case ParticleBindingTarget::RATE_MAX:
			params[i].value = &emitters[binding.offset].rate_max;
			break;
		case ParticleBindingTarget::INHERIT_VELOCITY:
			params[i].value = &links[binding.offset].inherit_velocity;
			break;
		case ParticleBindingTarget::TABLE:
			params[i].value = (f32 *)(tables + binding.offset);
			break;
		default:
			CE_FATAL("Unknown particle binding target");
			break;
		}
	}
}

static u32 num_ranges(u32 count)
{
	return (count + PARTICLES_PER_RANGE - 1) / PARTICLES_PER_RANGE;
}

static void start_instance(ParticleManager &manager, u32 id, const ParticlesResource *resource)
{
	const u8 *base = (const u8 *)resource;
	const ParticleCloud *clouds = particles_resource::clouds(resource);
	const u32 count = resource->num_clouds;

	// Roots precede child templates. All live children share their template's tables.
	const u32 list_size = resource->num_root_sources ? sizeof(ListNode) : 0;
	const u32 data_size = cloud_data_size(resource->num_root_blocks
		, resource->root_aux_bytes
		, resource->num_root_sources
		);
	const u32 value_bytes = resource->parameter_bytes + resource->num_variables * sizeof(f32);
	const u32 cloud_size = sizeof(ParticleCloudInstance) + sizeof(ParticleSimulation)
		+ sizeof(ParticleEmitter) + sizeof(ParticleDrawLayout);
	const u32 size = count * cloud_size + list_size + data_size + value_bytes
		+ resource->num_sub_emitters * sizeof(ParticleEmitterLink)
		+ resource->num_visuals * sizeof(ParticleVisual)
		+ resource->num_bindings * sizeof(ParticleParameter);
	ParticleStorage &storage = *manager._storage;
	PoolAllocator &pool = storage.metadata_pool(size);
	ParticleCloudInstance *roots = (ParticleCloudInstance *)pool.allocate(size
		, alignof(ParticleCloudInstance)
		);
	ParticleSimulation *simulations = (ParticleSimulation *)(roots + count);
	ParticleVisual *visuals = (ParticleVisual *)(simulations + count);
	ParticleEmitter *emitters = (ParticleEmitter *)(visuals + resource->num_visuals);
	ParticleDrawLayout *draws = (ParticleDrawLayout *)(emitters + count);
	ParticleEmitterLink *links = (ParticleEmitterLink *)(draws + count);
	ParticleParameter *params = (ParticleParameter *)(links + resource->num_sub_emitters);
	ListNode *head = (ListNode *)(params + resource->num_bindings);
	u8 *data = (u8 *)head + list_size;
	u8 *tables = data + data_size;

	ParticleInstanceData &d = manager._data;
	const u32 slot = (u16)id;
	d.roots[slot] = roots;
	d.num_roots[slot] = resource->num_roots;
	d.children[slot] = list_size ? head : NULL;
	d.work[slot].draws = {};
	if (list_size)
		list::init_head(*head);
	d.pool[slot] = &pool;
	d.resource[slot] = resource;
	d.lifetime[slot] = resource->lifetime;
	d.loop[slot] = resource->loop != 0;
	d.time[slot] = 0.0;
	d.emission[slot] = ParticleEmission::ACTIVE;
	d.playing.set(slot);
	d.parameters[slot] = params;
	d.num_parameters[slot] = resource->num_bindings;
	particle_simulation::bind_parameters(params, emitters, links, tables, resource);

	d.num_variables[slot] = resource->num_variables;
	d.variables[slot] = (f32 *)(tables + resource->parameter_bytes);
	memcpy(tables, base + resource->parameters_offset, value_bytes);

	const Vector3 *centers = (const Vector3 *)(clouds + count);
	const u8 *setup = (const u8 *)memory::align_top(centers + count, 8);
	RenderWorld &rw = *manager._render_world;
	for (u32 i = 0; i < count; ++i) {
		const ParticleCloud &c = clouds[i];
		ParticleCloudInstance &cloud = construct<ParticleCloudInstance>(&roots[i], pool);
		ParticleEmitter &emitter = emitters[i];
		ParticleSimulation &sim = simulations[i];
		ParticleDrawLayout &draw = draws[i];
		cloud.emitter = &emitter;
		cloud.simulation = &sim;
		cloud.draw = &draw;
		cloud.flags = c.flags;
		cloud.particles_per_group = c.particles_per_group;
		cloud.blocks_per_group = c.blocks_per_group;
		cloud.num_blocks = c.num_blocks;

		emitter.timeline = c.timeline_offset
			? (const ParticleTimeline *)(base + c.timeline_offset)
			: NULL;
		const u8 *bursts = (c.flags & ParticleCloudFlags::BOUND_BURSTS) ? tables : base;
		emitter.burst_counts = (const f32 *)(bursts + c.burst_counts_offset);
		emitter.rate_min = c.rate_min;
		emitter.rate_max = c.rate_max;
		emitter.duration = c.emission_duration;
		emitter.capacity = c.capacity;
		emitter.auxiliary_size = particles_resource::auxiliary_size(c);
		emitter.birth_inputs = c.birth_inputs;
		emitter.death_inputs = c.death_inputs;
		emitter.links = links;
		emitter.num_links = c.num_sub_emitters;

		if (c.scalar_count) {
			const ParticleChannels &channels = *(const ParticleChannels *)setup;
			setup += sizeof(ParticleChannels);
			particle_simulation::bind_channels(sim, emitter, visuals, c, channels, base, tables);
			visuals += sim.num_visuals;
			setup += sim.num_visuals * sizeof(ParticleVisualDesc);
		} else {
			sim.scalar_count = 0;
			sim.position_index = sim.velocity_index = UINT32_MAX;
		}

		const ParticleSubEmitter *subs = (const ParticleSubEmitter *)setup;
		for (u32 j = 0; j < c.num_sub_emitters; ++j) {
			const ParticleSubEmitter &sub = subs[j];
			*links++ = { &roots[sub.target], sub.event, sub.inherit_velocity };
		}

		setup += c.num_sub_emitters * sizeof(ParticleSubEmitter);

		const MaterialResource *material
			= (const MaterialResource *)rw._resource_manager->get(RESOURCE_TYPE_MATERIAL
			, c.material
			);
#if CROWN_CAN_RELOAD
		draw.material_resource = material;
#endif
		draw.material = rw._material_manager->get(material);
		draw.mappings = (const ParticleMapping *)(base + c.mappings_offset);
		draw.particles_per_group = c.particles_per_group;
		draw.blocks_per_group = c.blocks_per_group;
		draw.position_index = sim.position_index;
		draw.num_mappings = c.num_mappings;
		draw.num_float_mappings = c.num_float_mappings;
		draw.render_stride = c.render_stride;
		draw.flags = c.flags;
		draw.center = centers[i];

		if (!(c.flags & ParticleCloudFlags::TRIGGERED)) {
			manager._max_ranges += num_ranges(cloud.emitter->capacity);
			const u32 required = storage._reserved_blocks + cloud.num_blocks;
			if (required > array::size(storage._free_blocks)) {
				array::reserve(storage._free_blocks, required);
				array::resize(storage._free_blocks, required);
				while (storage._num_free < cloud.num_blocks) {
					void *block = storage._pool.allocate(particles_resource::BLOCK_SIZE
						, particles_resource::BLOCK_ALIGNMENT
						);
					storage._free_blocks[storage._num_free++] = (u8 *)block;
				}
			}

			data = activate_cloud(storage, cloud, data, id ^ c.name._id ^ 0x9e3779b9u);
			continue;
		}

		cloud.random = c.name._id; // Mixed with the source seed at each birth.
		if (vector::empty(storage._children)) {
			vector::resize(storage._children, 2 * (32 - bx::countLeadingZeros(MAX_COST)));
			for (u32 j = 0; j < vector::size(storage._children); ++j)
				new (&storage._children[j]) ParticleChildPool(storage);
		}

		// Reserve the remaining payload once. Keep the pages untouched until birth.
		const u32 reserved = array::size(storage._free_blocks);
		if (cloud.num_blocks && reserved < MAX_BLOCKS) {
			array::resize(storage._child_blocks, MAX_BLOCKS - reserved);
			array::resize(storage._free_blocks, MAX_BLOCKS);
		}

		const u32 min_cost = 1u << child_class(cloud);
		u32 capacity;
		if (cloud.num_blocks) {
			capacity = min(MAX_BLOCKS, MAX_COST / min_cost);
			manager._max_children = max(manager._max_children, capacity);
		} else {
			capacity = particles_resource::MAX_SLOTS / min_cost;
			manager._max_empty_children = max(manager._max_empty_children, capacity);
		}

		ParticleChildPool &children = child_pool(storage, cloud);
		if (children.stride)
			continue;

		// All clouds in this class cost less than twice min_cost.
		const u32 max_cost = 2 * min_cost - 1;
		const u32 blocks = cloud.num_blocks ? min(MAX_BLOCKS, max_cost / SLOTS_PER_BLOCK) : 0;
		const u32 masks = blocks
			? (min(max_cost, particles_resource::MAX_SLOTS) + 63) / 64 * sizeof(u64)
			: 0;
		const u32 bytes = sizeof(TriggeredCloud) + cloud_data_size(blocks, masks, 1);
		children.stride = (bytes + CROWN_CACHE_LINE_SIZE - 1) / CROWN_CACHE_LINE_SIZE;
		array::resize(children.lines, capacity * children.stride);
	}

	// Published ranges must survive plays and destroys between views.
	const u32 max_draws = manager._max_ranges + manager._max_children + manager._max_empty_children;
	const u32 num_draws = min(particles_resource::MAX_SLOTS, max_draws);
	if (num_draws > array::size(manager._draws)) {
		array::reserve(manager._draws, num_draws);
		array::resize(manager._draws, num_draws);
	}

	// A scheduled cloud has at least one block, plus at most one range per full chunk.
	const u32 extra = particles_resource::MAX_SLOTS / PARTICLES_PER_RANGE;
	const u32 child_ranges = manager._max_children ? manager._max_children + extra : 0;
	const u32 tasks = min(MAX_BLOCKS + extra, manager._max_ranges + child_ranges);
	if (tasks > array::size(manager._tasks)) {
		array::reserve(manager._tasks, tasks);
		array::resize(manager._tasks, tasks);
	}
}

static void clear_clouds(ParticleManager &manager, u32 slot)
{
	ParticleInstanceData &d = manager._data;
	ParticleCloudInstance *roots = d.roots[slot];
	for (u32 i = 0; i < d.num_roots[slot]; ++i) {
		ParticleCloudInstance &cloud = roots[i];
		deactivate_cloud(*manager._storage, cloud, cloud.num_blocks);
		manager._max_ranges -= num_ranges(cloud.emitter->capacity);
	}

	if (ListNode *head = d.children[slot]) {
		while (head->next != head) {
			TriggeredCloud *child = (TriggeredCloud *)container_of(head->next
				, TriggeredCloud
				, node
				);
			destroy_child(manager, child);
		}
	}

	d.variables_dirty.clear(slot);
	if (d.flags[slot] & RenderableFlags::VISIBLE) {
		d.flags[slot] &= ~RenderableFlags::VISIBLE;
		d.mark_dirty(slot);
	}
}

static u32 create_instance(ParticleManager &manager
	, const ParticlesResource *resource
	, const Matrix4x4 &pose
	)
{
	ParticleInstanceData &d = manager._data;
	u32 slot;
	if (array::empty(manager._free)) {
		if (d.size >= d.capacity)
			d.grow(*manager._storage->_allocator);
		slot = d.size++;
		d.generation[slot] = 1;
		d.removed_id[slot] = 0;
	} else {
		slot = array::back(manager._free);
		array::pop_back(manager._free);
	}

	const u32 id = ((u32)d.generation[slot] << 16) | slot;
	d.pose[slot] = pose;
	d.flags[slot] = d.prev_flags[slot] = 0;
	start_instance(manager, id, resource);
	return id;
}

static bool can_play(ParticleManager &manager, u32 count, u64 blocks, u64 slots)
{
	if (!manager._storage->can_reserve(blocks, slots))
		manager._error = "Particle storage or slot budget exceeded";
	else if (count > array::size(manager._free)
		+ particles_resource::MAX_INSTANCES + 1 - manager._data.size)
		manager._error = "Particle instance ID table is full";
	else
		manager._error = NULL;

	return manager._error == NULL;
}

u32 ParticleManager::play(StringId64 name, const Matrix4x4 &pose)
{
	ResourceManager &rm = *_render_world->_resource_manager;
	const ParticlesResource *resource
		= (const ParticlesResource *)rm.get(RESOURCE_TYPE_PARTICLES, name);
	if (!can_play(*this, 1, resource->num_root_blocks, resource->total_capacity))
		return 0;

	return create_instance(*this, resource, pose);
}

bool ParticleManager::play_level(u32 *ids, const LevelResource &level, const Matrix4x4 &pose)
{
	// Effects can be reloaded while the level stays in memory.
	TempAllocator1024 ta;
	Array<const ParticlesResource *> resources(ta);
	ResourceManager &rm = *_render_world->_resource_manager;
	u64 blocks = 0;
	u64 slots = 0;
	for (u32 i = 0; i < level.num_particles; ++i) {
		ids[i] = 0;
		const LevelParticle *placed = level_resource::get_particle(&level, i);
		if (!placed->autoplay)
			continue;

		const ParticlesResource *resource
			= (const ParticlesResource *)rm.get(RESOURCE_TYPE_PARTICLES, placed->name);
		blocks += resource->num_root_blocks;
		slots += resource->total_capacity;
		array::push_back(resources, resource);
	}

	if (!can_play(*this, array::size(resources), blocks, slots))
		return false;

	// Create instances only after every placement has passed the shared limits.
	u32 next = 0;
	for (u32 i = 0; i < level.num_particles; ++i) {
		const LevelParticle *placed = level_resource::get_particle(&level, i);
		if (!placed->autoplay)
			continue;

		Matrix4x4 local = from_quaternion_translation(placed->rotation, placed->position);
		set_scale(local, placed->scale);
		const ParticlesResource *resource = resources[next++];
		ids[i] = create_instance(*this, resource, local * pose);
		const LevelParticleVariable *overrides = level_resource::particle_variables(&level, placed);
		for (u32 v = 0; v < placed->num_variables; ++v) {
			const u32 variable = particles_resource::find_variable(resource, overrides[v].name);
			_data.set_variable((u16)ids[i], variable, overrides[v].value);
		}
	}

	return true;
}

bool ParticleManager::has(u32 id) const
{
	const u16 slot = (u16)id;
	return slot != 0
		&& slot < _data.size
		&& _data.generation[slot] == (id >> 16)
		&& _data.roots[slot];
}

static void release_slot(ParticleManager &manager, u32 id)
{
	ParticleInstanceData &d = manager._data;
	const u32 slot = (u16)id;
	if (d.prev_flags[slot] & RenderableFlags::VISIBLE) {
		d.removed_id[slot] = id;
		d.dirty.set(slot);
	}

	d.pool[slot]->deallocate(d.roots[slot]);
	d.roots[slot] = NULL;
	d.flags[slot] = 0;
	d.playing.clear(slot);
	d.linked.clear(slot);
	// Retire the slot before a stale ID could become valid again.
	if (d.generation[slot] != UINT16_MAX) {
		++d.generation[slot];
		array::push_back(manager._free, (u16)slot);
	}
}

void ParticleManager::destroy(u32 id)
{
	clear_clouds(*this, (u16)id);
	release_slot(*this, id);
}

void ParticleManager::stop(u32 id)
{
	_data.emission[(u16)id] = ParticleEmission::STOPPED;
}

void ParticleManager::set_pose(u32 id, const Matrix4x4 &pose)
{
	const u32 slot = (u16)id;
	if (_data.linked.has(slot)) {
		_data.local_pose[slot] = pose;
	} else {
		_data.pose[slot] = pose;
		if (_data.flags[slot] & RenderableFlags::VISIBLE)
			_data.mark_dirty(slot);
	}
}

void ParticleManager::link(u32 id, UnitId unit, UnitId target)
{
	const u32 slot = (u16)id;
	_data.linked_unit[slot] = unit;
	_data.linked_node_unit[slot] = target;
	_data.local_pose[slot] = MATRIX4X4_IDENTITY;
	_data.linked.set(slot);
}

bool ParticleManager::is_playing(u32 id) const
{
	return _data.playing.has((u16)id);
}

static void update_link(ParticleInstanceData &d
	, u32 slot
	, SceneGraph &graph
	, UnitId destroyed = UNIT_INVALID
	)
{
	const TransformId transform = graph.instance(d.linked_node_unit[slot]);
	if (is_valid(transform)) {
		const Matrix4x4 pose = d.local_pose[slot] * graph.world_pose(transform);
		if (memcmp(&d.pose[slot], &pose, sizeof(pose)) != 0) {
			d.pose[slot] = pose;
			if (d.flags[slot] & RenderableFlags::VISIBLE)
				d.mark_dirty(slot);
		}
	}

	if (!is_valid(transform) || destroyed.is_valid()) {
		// Freeze the last pose while the remaining particles drain.
		d.linked.clear(slot);
		d.emission[slot] = ParticleEmission::STOPPED;
	}
}

void ParticleManager::on_unit_destroyed(UnitId unit)
{
	for (u32 i = _data.linked.next(); i; i = _data.linked.next(i + 1)) {
		if (_data.linked_unit[i] == unit || _data.linked_node_unit[i] == unit)
			update_link(_data, i, *_render_world->_scene_graph, unit);
	}
}

static void clamp_speed(const VectorStream &velocity, u32 count, f32 limit)
{
	for (u32 i = 0; i < count; ++i) {
		Vector3 v = velocity.get(i);
		const f32 speed = length(v);
		if (speed > limit)
			velocity.set(i, v * (limit / speed));
	}
}

static f32 scale_at(const ParticleCurve &curve, ParticleInterpolation::Enum interpolation, f32 time)
{
	f32 t;
	const u32 key = particles_resource::curve_segment(t, curve, time);
	return particles_resource::sample_curve(curve, interpolation, key, t);
}

static void apply_tint(Vector3 &color, const ParticleCurve &curve, f32 time)
{
	f32 t;
	const u32 key = particles_resource::curve_segment(t, curve, time);
	const f32 *rgb = particles_resource::values(curve) + key*3;
	color.x *= lerp(rgb[0], rgb[3], t);
	color.y *= lerp(rgb[1], rgb[4], t);
	color.z *= lerp(rgb[2], rgb[5], t);
}

// Each output is written once. Both factors apply to the original sample.
static void visuals(const Particle &p
	, u32 count
	, const ParticleVisual *ops
	, u32 num_ops
	, const f32 *ratios
	, const f32 *speeds
	)
{
	for (u32 j = 0; j < num_ops; ++j) {
		const ParticleVisual &op = ops[j];
		if (op.components == 3) {
			const VectorStream out(p, op.output);
			for (u32 i = 0; i < count; ++i) {
				Vector3 color = VECTOR3_ONE;
				if (op.lifetime)
					apply_tint(color, *op.lifetime, ratios[i]);
				if (op.speed)
					apply_tint(color, *op.speed, curve_ratio(speeds[i], op.range[0], op.range[1]));
				out.set(i, color);
			}
		} else {
			// Identical size and opacity envelopes need one sample per particle.
			const ParticleVisual &last = ops[num_ops - 1];
			const bool shared = &op != &last && last.components == 1
				&& op.lifetime == last.lifetime && op.speed == last.speed && op.range == last.range;
			const f32 *base = p.scalar(op.base);
			f32 *out = p.scalar(op.output);
			const f32 *other_base = shared ? p.scalar(last.base) : NULL;
			f32 *other = shared ? p.scalar(last.output) : NULL;
			if (shared)
				--num_ops;
			for (u32 i = 0; i < count; ++i) {
				f32 scale = 1.0f;
				if (op.lifetime)
					scale = scale_at(*op.lifetime, op.lifetime_interpolation, ratios[i]);
				if (op.speed)
					scale *= scale_at(*op.speed
						, op.speed_interpolation
						, curve_ratio(speeds[i], op.range[0], op.range[1])
						);
				out[i] = base[i] * scale;
				if (shared)
					other[i] = other_base[i] * scale;
			}
		}
	}
}

void particle_simulation::spawn(ParticleCloudInstance &cloud, const Matrix4x4 &pose, u32 count)
{
	const ParticleSimulation &def = *cloud.simulation;
	const u32 start = cloud.count;
	cloud.count += count;
	if (def.scalar_count == 0)
		return;

	const ParticleEmitter &emitter = *cloud.emitter;
	const bool triggered = (cloud.flags & ParticleCloudFlags::TRIGGERED) != 0;
	if (triggered) {
		TriggeredCloud &child = trigger(cloud);
		const u32 stride = cloud.particles_per_group;
		const u32 groups = (cloud.count + stride - 1) / stride;
		const u32 blocks = groups * cloud.blocks_per_group;
		if (blocks > child.assigned_blocks) {
			assign_blocks((u8 **)cloud.blocks() + child.assigned_blocks
				, *child.pool->storage
				, blocks - child.assigned_blocks
				);
			child.assigned_blocks = blocks;
		}
	}

	const Matrix4x4 *tm = triggered
		? &trigger(cloud).spawn_pose
		: (cloud.flags & ParticleCloudFlags::WORLD_SPACE)
		? &pose
		: NULL;
	const bool limit = (cloud.flags & ParticleCloudFlags::LIMIT_SPEED) != 0;
	const f32 max_speed = limit ? def.motion[3*def.num_forces + def.num_drags] : 0.0f;
	const ParticleSpawn &spawn = *emitter.spawn;
	const u32 *zero_scalars = (const u32 *)(&spawn + 1);
	const ParticleInitializer *init
		= (const ParticleInitializer *)(zero_scalars + spawn.num_zero_scalars);
	u32 draws = spawn.draws_per_birth;
	if (count == 1)
		draws = UINT32_MAX;
	else if (cloud.flags & ParticleCloudFlags::BOUND_INIT)
		draws = particles_resource::draws_per_birth(init, spawn.num_init, emitter.init_values);
	u32 seeds[SPAWN_BATCH_SIZE];
	const u32 batch_size = draws == UINT32_MAX ? 1u : (u32)countof(seeds);
	for (u32 begin = start; begin < cloud.count;) {
		const Particle p = particle(cloud, begin);
		const u32 n = min(cloud.count - begin, p.stride - p.index, batch_size);
		begin += n;
		for (u32 j = 0; j < spawn.num_zero_scalars; ++j)
			memset(p.scalar(zero_scalars[j]), 0, n * sizeof(f32));

		// Preserve particle-major random order while executing one initializer at a time.
		if (draws) {
			seeds[0] = cloud.random;
			for (u32 i = 1; i < n; ++i) {
				u32 seed = seeds[i - 1];
				for (u32 j = 0; j < draws; ++j)
					random_unit(seed);
				seeds[i] = seed;
			}
		}

		const f32 *values = emitter.init_values;
		for (u32 j = 0; j < spawn.num_init; ++j) {
			const ParticleInitializer &op = init[j];
			const f32 *first = values;
			const f32 *second = values + op.second;
			values += op.num_values;
			if (op.type == ParticleOperationType::POSITION_SEGMENT) {
				const Vector3 from = { first[0], first[1], first[2] };
				const Vector3 to = { second[0], second[1], second[2] };
				const VectorStream out(p, op.index);
				for (u32 i = 0; i < n; ++i)
					out.set(i, op.second ? from + (to - from)*random_unit(seeds[i]) : from);
			} else if (op.type == ParticleOperationType::POSITION_SPHERE) {
				const Vector3 center = { first[0], first[1], first[2] };
				const VectorStream out(p, op.index);
				// Sample uniformly in volume. Normalize radii before cubing.
				const f32 ratio = first[3] == second[0] ? 1.0f : first[3] / second[0];
				const f32 inner = ratio * ratio * ratio;
				for (u32 i = 0; i < n; ++i) {
					const Vector3 direction = random_direction(seeds[i]);
					const f32 radius = first[3] == second[0]
						? second[0]
						: second[0] * cbrtf(lerp(inner, 1.0f, random_unit(seeds[i])));
					out.set(i, center + direction * radius);
				}
			} else if (op.type == ParticleOperationType::POSITION_DISK) {
				const Vector3 center = { first[0], first[1], first[2] };
				const VectorStream out(p, op.index);
				const Vector3 normal = { second[0], second[1], second[2] };
				const Vector3 axis = divide(normal, length(normal));
				const f32 ratio = first[3] == second[3] ? 1.0f : first[3] / second[3];
				for (u32 i = 0; i < n; ++i) {
					const Vector3 direction = random_direction_in_plane(seeds[i], axis);
					const f32 radius = first[3] == second[3]
						? second[3]
						: second[3] * sqrtf(lerp(ratio*ratio, 1.0f, random_unit(seeds[i])));
					out.set(i, center + direction * radius);
				}
			} else if (op.type == ParticleOperationType::VELOCITY_CONE) {
				const Vector3 axis_direction = { first[0], first[1], first[2] };
				const VectorStream out(p, op.index);
				const f32 cos_angle = cosf(first[3]);
				const f32 len = length(axis_direction);
				const Vector3 axis = divide(axis_direction, len);
				for (u32 i = 0; i < n; ++i) {
					const f32 z = cos_angle + (1.0f - cos_angle)*random_unit(seeds[i]);
					const Vector3 radial = random_direction_in_plane(seeds[i], axis);
					const Vector3 direction = divide(z * axis_direction, len)
						+ sqrtf(1.0f - z*z) * radial;
					out.set(i, direction * sample_range(seeds[i], second[0], second[1]));
				}
			} else if (op.type == ParticleOperationType::VELOCITY_RADIAL) {
				const Vector3 center = { first[0], first[1], first[2] };
				const Vector3 dir = p.vector(def.position_index) - center;
				const f32 len = length(dir);
				const Vector3 direction = len == 0.0f
					? random_direction(seeds[0])
					: divide(dir, len);
				VectorStream(p
					, op.index
					).set(0, direction * sample_range(seeds[0], second[0], second[1]));
			} else if (op.type == ParticleOperationType::VELOCITY_TANGENTIAL) {
				const Vector3 origin = { first[0], first[1], first[2] };
				const Vector3 axis = { second[0], second[1], second[2] };
				const VectorStream position(p, def.position_index);
				const VectorStream out(p, op.index);
				for (u32 i = 0; i < n; ++i) {
					const Vector3 tangent = cross(axis, position.get(i) - origin);
					const f32 len = length(tangent);
					const f32 speed = sample_range(seeds[i], first[3], second[3]);
					out.set(i, len == 0.0f ? VECTOR3_ZERO : divide(tangent, len) * speed);
				}
			} else {
				const u32 components = op.num_values - op.second;
				for (u32 c = 0; c < components; ++c) {
					f32 *out = p.scalar(op.index + c);
					const f32 low = first[c];
					const f32 high = second[c];
					if (op.channel_type == ParticleChannelType::INT32) {
						const f64 range = (f64)high - low + 1.0;
						for (u32 i = 0; i < n; ++i) {
							const s32 integer = (s32)floor(low + random_unit(seeds[i]) * range);
							out[i] = bx::bitsToFloat((u32)integer);
						}
					} else if (low == high) {
						std::fill_n(out, n, low);
					} else {
						for (u32 i = 0; i < n; ++i)
							out[i] = low + (high - low) * random_unit(seeds[i]);
					}
				}
			}
		}

		if (draws)
			cloud.random = seeds[n - 1];

		if (tm != NULL) {
			// Later births can have a different pivot and orientation.
			if (def.orbit) {
				const u32 frame = def.orbit->frame_index;
				const Vector3 origin = translation(*tm);
				std::fill_n(p.scalar(frame), n, origin.x);
				std::fill_n(p.scalar(frame + 1), n, origin.y);
				std::fill_n(p.scalar(frame + 2), n, origin.z);
				if (cloud.flags & ParticleCloudFlags::WORLD_SPACE) {
					const Vector3 normal = z(*tm);
					const f32 len = length(normal);
					const Vector3 axis = len == 0.0f ? VECTOR3_ZAXIS : divide(normal, len);
					std::fill_n(p.scalar(frame + 3), n, axis.x);
					std::fill_n(p.scalar(frame + 4), n, axis.y);
					std::fill_n(p.scalar(frame + 5), n, axis.z);
				}
			}

			if (def.position_index != UINT32_MAX) {
				const VectorStream position(p, def.position_index);
				for (u32 i = 0; i < n; ++i)
					position.set(i, position.get(i) * *tm);
			}

			if (def.velocity_index != UINT32_MAX) {
				const VectorStream velocity(p, def.velocity_index);
				if (limit)
					clamp_speed(velocity, n, max_speed);
				for (u32 i = 0; i < n; ++i) {
					const Vector3 v = velocity.get(i);
					Vector3 transformed = to_vector3(Vector4{ v.x, v.y, v.z, 0.0f } **tm);
					if (triggered)
						transformed += trigger(cloud).inherited_velocity;
					velocity.set(i, transformed);
				}
			}
		}

		if (limit)
			clamp_speed(VectorStream(p, def.velocity_index), n, max_speed);

		if (!(cloud.flags & ParticleCloudFlags::UPDATE_VISUALS))
			continue;

		static const f32 ratios[SPAWN_BATCH_SIZE] = {};
		f32 speeds[SPAWN_BATCH_SIZE];
		bool speed = false;
		for (u32 j = 0; j < def.num_visuals; ++j) {
			const ParticleVisual &op = def.visuals[j];
			if (j < def.num_dynamic_visuals && op.components == 1)
				memcpy(p.scalar(op.base), p.scalar(op.output), n * sizeof(f32));
			speed |= op.speed != NULL;
		}

		if (speed) {
			const VectorStream velocity(p, def.velocity_index);
			for (u32 i = 0; i < n; ++i)
				speeds[i] = length(velocity.get(i));
		}

		visuals(p, n, def.visuals, def.num_visuals, ratios, speeds);
	}
}

// Keep velocity in registers through the force, drag, speed limit and position steps.
static void move_particles(const Particle &p
	, f32 *speeds
	, u32 count
	, const ParticleSimulation &def
	, u32 num_motion
	, f32 dt
	, u32 flags
	)
{
	const bool move = !(flags & ParticleCloudFlags::FIXED_POSITION);
	const bool limit = (flags &ParticleCloudFlags::LIMIT_SPEED) != 0;
	// Force triples, drag coefficients and the optional speed limit are contiguous.
	const f32 *forces = def.motion;
	const f32 *drags = forces + 3*def.num_forces;
	const f32 damping = def.num_drags ? expf(-drags[def.num_drags - 1] * dt) : 1.0f;
	if (!limit && !speeds && def.num_forces <= 1 && def.num_drags <= 1) {
		// Independent axes. Leave unchanged velocity components alone.
		for (u32 c = 0; c < 3; ++c) {
			if (def.constant_axes & (1u << c)) {
				const f32 step = def.constant_velocity[c] * dt;
				if (move && step != 0.0f) {
					f32 *position = p.scalar(def.position_index + c);
					for (u32 i = 0; i < count; ++i)
						position[i] += step;
				}

				continue;
			}

			const f32 delta = def.num_forces ? forces[c] * dt : 0.0f;
			f32 *velocity = p.scalar(def.velocity_index + c);
			if (!move) {
				if (delta != 0.0f || damping != 1.0f) {
					for (u32 i = 0; i < count; ++i)
						velocity[i] = (velocity[i] + delta) * damping;
				}

				continue;
			}

			f32 *position = p.scalar(def.position_index + c);
			if (delta == 0.0f && damping == 1.0f) {
				for (u32 i = 0; i < count; ++i)
					position[i] += velocity[i] * dt;
			} else {
				for (u32 i = 0; i < count; ++i) {
					const f32 v = (velocity[i] + delta) * damping;
					velocity[i] = v;
					position[i] += v * dt;
				}
			}
		}

		return;
	}

	const VectorStream velocity(p, def.velocity_index);
	const VectorStream position = move ? VectorStream(p, def.position_index) : velocity;
	Vector3 delta = VECTOR3_ZERO;
	if (def.num_forces)
		delta = Vector3{ forces[0], forces[1], forces[2] }*dt;
	const f32 max_speed = limit ? drags[def.num_drags] : 0.0f;

	// Read one line of stacked drag coefficients once per range.
	f32 factors[particles_resource::ALIGNMENT / sizeof(f32)];
	const u32 num_extra = def.num_drags ? def.num_drags - 1 : 0;
	const u32 cached = min(num_extra, (u32)countof(factors));
	for (u32 j = 0; j < cached; ++j)
		factors[j] = expf(-drags[j] * dt);

	for (u32 i = 0; i < count; ++i) {
		const Vector3 old = velocity.get(i);
		Vector3 v = old + delta;
		// Preserve the evaluation order of stacked forces and drags.
		for (u32 j = 1; j < def.num_forces; ++j) {
			const f32 *force = forces + 3*j;
			v += Vector3{ force[0], force[1], force[2] } *dt;
		}

		if (num_extra) {
			for (u32 j = 0; j < cached; ++j)
				v *= factors[j];
			for (u32 j = cached; j < num_extra; ++j)
				v *= expf(-drags[j] * dt);
		}

		v *= damping;
		if (limit) {
			const f32 speed = length(v);
			if (speed > max_speed)
				v *= max_speed / speed;
		}

		if (speeds)
			speeds[i] = length(v);
		if (num_motion) {
			if (v.x != old.x)
				velocity.x[i] = v.x;
			if (v.y != old.y)
				velocity.y[i] = v.y;
			if (v.z != old.z)
				velocity.z[i] = v.z;
		}

		if (move)
			position.set(i, position.get(i) + v * dt);
	}
}

///
static f64 scaled_time(const ParticleCurve &curve
	, ParticleInterpolation::Enum interpolation
	, f64 duration
	, f64 begin
	, f64 dt
	);

static void integrate(const Particle &p
	, u32 count
	, const ParticleSimulation &def
	, u32 num_motion
	, f32 dt
	, u32 flags
	, const f32 *ratios
	)
{
	if (!(flags & ParticleCloudFlags::FIXED_ROTATION)) {
		f32 *angle = p.scalar(def.rotation_index);
		const ScalarInput speed(p, def.angular_velocity_index, def.constant_spin);
		for (u32 i = 0; i < count; ++i)
			angle[i] += speed.get(i) * dt;
	}

	const bool by_speed = (flags & ParticleCloudFlags::SPEED_INPUT)
		&& !(flags & ParticleCloudFlags::FIXED_VISUALS);
	f32 speeds[PARTICLES_PER_RANGE];
	if (!(flags & ParticleCloudFlags::ORBIT) || dt == 0.0f) {
		if (num_motion || by_speed || !(flags & ParticleCloudFlags::FIXED_POSITION))
			move_particles(p, by_speed ? speeds : NULL, count, def, num_motion, dt, flags);
	} else {
		// Apply forces first. Orbit rotates the resulting displacement and velocity together.
		if (num_motion || by_speed)
			move_particles(p
				, by_speed ? speeds : NULL
				, count
				, def
				, num_motion
				, dt
				, flags | ParticleCloudFlags::FIXED_POSITION
				);

		const ParticleOrbit &orbit = *def.orbit;
		const f32 *rotation = orbit.rotation_index == UINT32_MAX
			? NULL
			: p.scalar(orbit.rotation_index);
		const f32 *speed = orbit.speed_index == UINT32_MAX ? NULL : p.scalar(orbit.speed_index);
		const ParticleCurve *scale = orbit.interpolation == ParticleInterpolation::NONE
			? NULL
			: (const ParticleCurve *)(&orbit + 1);
		const f32 *age = scale ? p.scalar(def.age_index) : NULL;
		const f32 *life = scale
			&& def.constant_lifetime == 0.0f ? p.scalar(def.lifetime_index) : NULL;
		const VectorStream position(p, def.position_index);
		const VectorStream velocity = orbit.has_velocity
			? VectorStream(p, def.velocity_index)
			: position;
		const VectorStream origin = orbit.frame_index == UINT32_MAX
			? position
			: VectorStream(p, orbit.frame_index);
		const bool world_space = (flags &ParticleCloudFlags::WORLD_SPACE) != 0;
		const VectorStream normal = world_space ? VectorStream(p, orbit.frame_index + 3) : position;
		f32 c = cosf(orbit.rotation * dt);
		f32 s = sinf(orbit.rotation * dt);
		for (u32 i = 0; i < count; ++i) {
			if (rotation) {
				c = cosf(rotation[i] * dt);
				s = sinf(rotation[i] * dt);
			}

			const Vector3 center = orbit.frame_index == UINT32_MAX ? VECTOR3_ZERO : origin.get(i);
			const Vector3 axis = world_space ? normal.get(i) : VECTOR3_ZAXIS;
			Vector3 offset = position.get(i) - center;
			if (orbit.has_velocity) {
				const Vector3 v = velocity.get(i);
				offset += v * dt;
				velocity.set(i, v*c + cross(axis, v)*s + axis*(dot(axis, v)*(1.0f - c)));
			}

			const Vector3 axial = axis * dot(axis, offset);
			Vector3 radial = offset - axial;
			const f32 rate = speed ? speed[i] : orbit.speed;
			if (rate != 0.0f) {
				f32 time = orbit.scale * dt;
				if (scale) {
					const f32 duration = life ? life[i] : def.constant_lifetime;
					time = (f32)scaled_time(*scale
						, orbit.interpolation
						, duration
						, max(0.0f, age[i] - dt)
						, dt
						);
				}

				const f32 radius = length(radial);
				const f32 next = max(0.0f, radius + rate * time);
				if (radius > 0.0f) {
					radial *= next / radius;
				} else if (next > 0.0f) {
					// A point on the axis has no azimuth. Start along +X in local space.
					const Vector3 &reference = fabsf(axis.y) < 0.9f
						? VECTOR3_YAXIS
						: VECTOR3_ZAXIS;
					const Vector3 direction = cross(reference, axis);
					radial = direction * (next / length(direction));
				}
			}

			position.set(i, center + axial + radial*c + cross(axis, radial)*s);
		}
	}

	if (!(flags & ParticleCloudFlags::FIXED_VISUALS))
		visuals(p, count, def.visuals, def.num_dynamic_visuals, ratios, speeds);
}

// A range starts on a 16-particle boundary. Workers own disjoint mask words.
void particle_simulation::simulate(ParticleTask &task, const ParticleTaskRange &range)
{
	ParticleCloudInstance &cloud = *range.cloud;
	const ParticleSimulation &def = *cloud.simulation;
	const f32 dt = range.dt;
	const f64 emission_dt = range.emission_dt;
	const u32 flags = dt == 0.0f
		? cloud.flags | ParticleCloudFlags::FIXED_POSITION | ParticleCloudFlags::FIXED_ROTATION
		: cloud.flags;
	const u32 num_motion = def.num_forces + def.num_drags
		+ ((flags &ParticleCloudFlags::LIMIT_SPEED) != 0);
	const bool by_age = (flags &ParticleCloudFlags::AGE_INPUT) != 0;
	const bool events = (emission_dt != 0.0 || dt == 0.0f) && (flags & ParticleCloudFlags::SOURCE);

	u32 groups = 0;
	f32 ratios[PARTICLES_PER_RANGE];
	for (u32 begin = range.begin; begin < range.end;) {
		Particle p = particle(cloud, begin);
		const u32 count = min(range.end - begin, p.stride - p.index);
		u32 run = 0;
		if (flags & ParticleCloudFlags::EXPIRES) {
			f32 *age = p.scalar(def.age_index);
			const ScalarInput life(p, def.lifetime_index, def.constant_lifetime);
			u16 *masks = expiration_masks(cloud) + begin / 16;
			for (u32 first = 0; first < count; first += 16) {
				u32 mask = 0;
				const u32 end = min(first + 16, count);
				for (u32 i = first; i < end; ++i) {
					const f32 a = age[i];
					const f32 lifetime = life.get(i);
					const f32 next = a + dt;
					if (next < lifetime) {
						if (dt != 0.0f)
							age[i] = next;
						if (by_age)
							ratios[i] = next / lifetime;
						continue;
					}

					// Only a follower or a death event can observe a dying particle's motion.
					mask |= 1u << (i - first);
					if (i != run)
						integrate(p
							, i - run
							, def
							, num_motion
							, dt
							, flags
							, by_age ? ratios + run : NULL
							);
					p.index += i - run;
					if (events) {
						const bool death = (flags & ParticleCloudFlags::DEATH_EVENTS)
							&& (f32)((f64)a + emission_dt) >= lifetime;
						if (flags & ParticleCloudFlags::DEATH_EVENTS)
							*p.death_events(def) = death;

						const ParticleEmitter &emitter = *cloud.emitter;
						u32 inputs = death ? emitter.death_inputs : 0;
						// Deferred births can inherit velocity. Followers only need position.
						if ((cloud.flags & ParticleCloudFlags::TRIGGERED)
							&& begin + i >= cloud.old_count - trigger(cloud).pending_births)
							inputs |= emitter.birth_inputs;
						else if ((emitter.birth_inputs & ParticleEventInput::POSITION)
							&& followers(cloud).next != &followers(cloud))
							inputs |= ParticleEventInput::POSITION;

						if (inputs) {
							u32 motion = flags
								| ParticleCloudFlags::FIXED_ROTATION
								| ParticleCloudFlags::FIXED_VISUALS;
							if (!(inputs & ParticleEventInput::POSITION))
								motion |= ParticleCloudFlags::FIXED_POSITION;
							if (flags & ParticleCloudFlags::ORBIT)
								age[i] = lifetime;
							integrate(p
								, 1
								, def
								, num_motion
								, min(dt, lifetime - a)
								, motion
								, NULL
								);
						}
					}
					++p.index;
					run = i + 1;
				}

				if (!mask)
					continue;
				groups |= 1u << ((begin + first - range.begin) / 16);
				masks[first / 16] = (u16)mask;
			}
		} else if (dt != 0.0f && def.age_index != UINT32_MAX) {
			f32 *age = p.scalar(def.age_index);
			for (u32 i = 0; i < count; ++i)
				age[i] += dt;
		}

		if (run != count)
			integrate(p
				, count - run
				, def
				, num_motion
				, dt
				, flags
				, by_age ? ratios + run : NULL
				);
		begin += count;
	}

	// The range is consumed. Publish only the results needed by the main thread.
	if (flags & ParticleCloudFlags::EXPIRES)
		task.expired = groups;
}

static void simulate_task(ParticleTask &task, f32 dt)
{
	ParticleCloudInstance *cloud = task.input.cloud;
	const u32 begin = task.input.begin;
	const u32 end = min(begin + PARTICLES_PER_RANGE, cloud->old_count);
	const f64 emission_dt = (cloud->flags & ParticleCloudFlags::SOURCE)
		? task.input.emission_dt
		: 0.0;
	particle_simulation::simulate(task, { cloud, begin, end, dt, emission_dt });
}

struct ParticleJobs
{
	ParticleTask *tasks;
	u32 count;
	u32 batch;
	f32 dt;
	std::atomic_uint next;
};

static s32 update_particle_ranges(void *data)
{
	ParticleJobs &jobs = *(ParticleJobs *)data;
	for (;;) {
		const u32 begin = jobs.next.fetch_add(jobs.batch, std::memory_order_relaxed);
		if (begin >= jobs.count)
			return 0;

		const u32 end = min(begin + jobs.batch, jobs.count);
		for (u32 i = begin; i < end; ++i)
			simulate_task(jobs.tasks[i], jobs.dt);
	}
}

static bool needs_simulation(const ParticleCloudInstance &cloud
	, ParticleEmission::Enum emission
	, f32 dt
	)
{
	const u32 variable = ParticleCloudFlags::BOUND_INIT
		| ParticleCloudFlags::BOUND_UPDATE
		| ParticleCloudFlags::LIMIT_SPEED;
	return cloud.old_count && (cloud.flags & ParticleCloudFlags::SIMULATE)
		&& (emission != ParticleEmission::STOPPED || (cloud.flags & ParticleCloudFlags::EXPIRES))
		&& (dt != 0.0f || (cloud.flags & variable));
}

// Both event delivery and compaction consume the workers' results in cloud order.
struct ParticleResults
{
	const ParticleTask *next;
	const Matrix4x4 *pose;
	f32 dt;
	ParticleEmission::Enum emission;

	const ParticleTask *take(const ParticleCloudInstance &cloud)
	{
		if (!needs_simulation(cloud, emission, dt))
			return NULL;

		const ParticleTask *first = next;
		next += num_ranges(cloud.old_count);
		return first;
	}
};

// Integral from the start of one normalized segment. Rate is measured per second.
static f64 curve_integral(const ParticleCurve &curve
	, ParticleInterpolation::Enum interpolation
	, u32 key
	, f64 t
	)
{
	const f32 *values = particles_resource::values(curve);
	const f32 *tangents = values + curve.num_keys;
	u32 mode = interpolation;
	if (interpolation == ParticleInterpolation::MIXED) {
		mode = ((const u32 *)tangents)[key];
		tangents += curve.num_keys - 1;
	}

	const f64 a = values[key];
	if (mode == ParticleInterpolation::STEP)
		return a*t;

	const f64 dv = (f64)values[key + 1] - a;
	if (mode == ParticleInterpolation::LINEAR)
		return t * (a + dv*t*0.5);

	const u32 pair = interpolation == ParticleInterpolation::MIXED
		? mode - ParticleInterpolation::HERMITE
		: key;
	const f64 right = tangents[2*pair];
	const f64 left = tangents[2*pair + 1];
	const f64 quadratic = 3.0*dv - 2.0*right - left;
	const f64 cubic = right + left - 2.0*dv;
	return t * (a + t * (right*0.5 + t * (quadratic/3.0 + t*cubic*0.25)));
}

// Split at key boundaries so a short pulse cannot disappear between frames.
static f64 scaled_time(const ParticleCurve &curve
	, ParticleInterpolation::Enum interpolation
	, f64 duration
	, f64 begin
	, f64 dt
	)
{
	const f32 *times = particles_resource::times(curve);
	const f64 end = (begin + dt) / duration;
	begin /= duration;
	f32 t;
	const u32 first = particles_resource::curve_segment(t, curve, (f32)begin);
	f64 area = 0.0;
	for (u32 k = first; k + 1 < curve.num_keys; ++k) {
		const f64 a = times ? times[k] : 0.0;
		const f64 b = times ? times[k + 1] : 1.0;
		const f64 lo = (max(begin, a) - a) / (b - a);
		const f64 hi = (min(end, b) - a) / (b - a);
		if (hi > lo)
			area += (b - a) * (curve_integral(curve, interpolation, k, hi)
				- curve_integral(curve, interpolation, k, lo));
		if (end <= b)
			break;
	}

	return max(0.0, duration * area);
}

static f64 emission_time(const ParticleTimeline *timeline, f64 duration, f64 begin, f64 dt)
{
	if (!timeline || timeline->interpolation == ParticleInterpolation::NONE || dt == 0.0)
		return dt;

	const f32 *bursts = (const f32 *)(timeline + 1);
	const ParticleCurve &curve = *(const ParticleCurve *)(bursts + timeline->num_bursts);
	return scaled_time(curve, timeline->interpolation, duration, begin, dt);
}

void particle_simulation::emit(ParticleCloudInstance &cloud
	, const Matrix4x4 &pose
	, f64 duration
	, f64 phase
	, f64 dt
	, f64 crossings
	, f64 end_phase
	)
{
	const ParticleEmitter &emitter = *cloud.emitter;
	const ParticleTimeline *timeline = emitter.timeline;
	const u32 num_bursts = timeline ? timeline->num_bursts : 0;
	const f32 *burst_times = timeline ? (const f32 *)(timeline + 1) : NULL;
	f64 rate = emitter.rate_min;
	if (emitter.rate_min != emitter.rate_max)
		rate += ((f64)emitter.rate_max - emitter.rate_min) * (cloud.rate_random / 8192.0);
	// A live variable edit can invalidate a previously valid rate.
	if (rate < 0.0 || !isfinite(rate))
		rate = 0.0;
	if (rate == 0.0 && crossings == 0.0
		&& (cloud.burst == num_bursts || burst_times[cloud.burst] > end_phase))
		return;

	const f32 *counts = emitter.burst_counts;
	f64 births = 0.0;
	f64 emission;
	if (crossings == 0.0) {
		emission = (f64)cloud.emission + rate * emission_time(timeline, duration, phase, dt);
	} else {
		// Count complete loops in bulk between the two partial intervals.
		const f64 first_emission = (f64)cloud.emission + rate * emission_time(timeline
			, duration
			, phase
			, duration - phase
			);
		births = floor(first_emission);
		while (cloud.burst < num_bursts)
			births += floorf(counts[cloud.burst++]);

		const f64 full_cycles = crossings - 1.0;
		if (full_cycles > 0.0) {
			f64 cycle_bursts = 0.0;
			for (u32 i = 0; i < num_bursts; ++i)
				cycle_bursts += floorf(counts[i]);

			const f64 cycle_time = emission_time(timeline, duration, 0.0, duration);
			births += full_cycles * (floor(rate * cycle_time) + cycle_bursts);
		}

		emission = rate * emission_time(timeline, duration, 0.0, end_phase);
		cloud.burst = 0;
	}

	births += floor(emission);
	cloud.emission = (f32)fmod(emission, 1.0);
	while (cloud.burst < num_bursts && burst_times[cloud.burst] <= end_phase)
		births += floorf(counts[cloud.burst++]);

	const u32 accepted = (u32)fmin((f64)(emitter.capacity - cloud.count), births);
	if (accepted) {
		if ((cloud.flags & ParticleCloudFlags::TRIGGERED) && trigger(cloud).source)
			update_source(trigger(cloud), pose);
		particle_simulation::spawn(cloud, pose, accepted);
	}
}

static Vector3 source_vector(const Matrix4x4 &world
	, const ParticleCloudInstance &child
	, const ParticleCloudInstance &source
	, const Particle &p
	, u32 channel
	, f32 w
	)
{
	const Vector3 v = p.vector(channel);
	// Convert only when the child and its source simulate in different spaces.
	if (!((source.flags ^ child.flags) & ParticleCloudFlags::WORLD_SPACE))
		return v;

	const Vector4 value = { v.x, v.y, v.z, w };
	const Matrix4x4 &pose = (child.flags & ParticleCloudFlags::WORLD_SPACE)
		? world
		: get_inverted(world);
	return to_vector3(value * pose);
}

// A follower only needs its source position at emission or when the source dies.
static void update_source(TriggeredCloud &child, const Matrix4x4 &pose)
{
	const ParticleCloudInstance &source = *child.source;
	const ParticleCloudInstance &cloud = child.cloud;
	if (cloud.simulation->position_index == UINT32_MAX
		|| ((source.flags & ParticleCloudFlags::FIXED_POSITION)
		&& !((source.flags ^ cloud.flags) & ParticleCloudFlags::WORLD_SPACE)))
		return;

	const Particle p = particle(source, child.source_index);
	set_translation(child.spawn_pose
		, source_vector(pose, cloud, source, p, source.simulation->position_index, 1.0f)
		);
}

// Dead indices arrive in birth order. Move only displaced runs and keep followers
// attached to the same survivor even when the run crosses a block boundary.
struct Compactor
{
	ParticleCloudInstance &cloud;
	TriggeredCloud *child;
	const Matrix4x4 *pose;
	u32 read;
	u32 write;

	void next_follower(ListNode *node)
	{
		child = node == &followers(cloud)
			? NULL
			: (TriggeredCloud *)container_of(node, TriggeredCloud, follower);
	}

	void keep_until(u32 end)
	{
		while (child != NULL && child->source_index < end) {
			if (read != write)
				child->source_index -= read - write;
			next_follower(child->follower.next);
		}

		if (read == write) {
			read = write = end;
			return;
		}

		const ParticleSimulation &sim = *cloud.simulation;
		while (read < end) {
			const Particle src = particle(cloud, read);
			const Particle dst = particle(cloud, write);
			const u32 count = min(end - read, src.stride - max(src.index, dst.index));
			for (u32 base = 0; base < sim.scalar_count; base += 64) {
				u64 fields = sim.scalar_count <= 64 ? sim.copy_mask : sim.copy_masks[base / 64];
				while (fields) {
					const u32 s = base + bx::countTrailingZeros(fields);
					memmove(dst.scalar(s), src.scalar(s), count * sizeof(f32));
					fields &= fields - 1;
				}
			}

			read += count;
			write += count;
		}
	}

	void expire(u32 index)
	{
		if (!read && (cloud.flags & ParticleCloudFlags::SOURCE))
			next_follower(followers(cloud).next);
		keep_until(index);
		while (child != NULL && child->source_index == index) {
			detach(*child, pose);
			list::remove(child->follower);
			next_follower(child->follower.next);
		}
		++read;
	}
};

void particle_simulation::compact(ParticleCloudInstance &cloud
	, ParticleEmission::Enum emission
	, const ParticleTask *tasks
	, const Matrix4x4 *pose
	)
{
	const u32 source = ParticleCloudFlags::TRIGGERED | ParticleCloudFlags::SOURCE;
	if ((cloud.flags & source) == source)
		trigger(cloud).pending_births = cloud.count - cloud.old_count;

	// Without both age and lifetime, particles live until emission stops.
	if (!(cloud.flags & ParticleCloudFlags::EXPIRES)) {
		if (emission == ParticleEmission::STOPPED) {
			cloud.count = 0;
			if (cloud.flags & ParticleCloudFlags::SOURCE)
				detach_followers(cloud, pose);
		}

		return;
	}

	Compactor c = { cloud, NULL, pose, 0, 0 };
	const u16 *masks = expiration_masks(cloud);
	const u32 simulated = tasks ? cloud.old_count : 0;
	for (u32 begin = 0; begin < simulated; begin += PARTICLES_PER_RANGE) {
		u32 groups = tasks[begin / PARTICLES_PER_RANGE].expired;
		while (groups) {
			const u32 i = begin + bx::countTrailingZeros(groups) * 16;
			u32 dead = masks[i / 16];
			while (dead) {
				c.expire(i + bx::countTrailingZeros(dead));
				dead &= dead - 1;
			}

			groups &= groups - 1;
		}
	}

	if (c.read != 0) {
		c.keep_until(cloud.count);
		cloud.count = c.write;
	}
}

static void emit_children(ParticleManager &manager
	, ListNode &head
	, ParticleCloudInstance &cloud
	, const Matrix4x4 &pose
	, u32 born_begin
	, u32 born_end
	, const ParticleTask *tasks
	)
{
	const bool deaths = tasks && (cloud.flags & ParticleCloudFlags::DEATH_EVENTS);
	if (born_begin == born_end && !deaths)
		return;

	ParticleStorage &storage = *manager._storage;
	const ParticleEmitter &emitter = *cloud.emitter;
	const u16 *masks = deaths ? expiration_masks(cloud) : NULL;
	// Visit the union in source order. A deferred birth and a death can coincide.
	u32 groups = 0;
	for (u32 first = deaths ? 0 : (born_begin & ~15u); first < born_end; first += 16) {
		if (deaths && first < cloud.old_count && first % PARTICLES_PER_RANGE == 0) {
			groups = tasks[first / PARTICLES_PER_RANGE].expired;
			if (!groups && first + PARTICLES_PER_RANGE <= born_begin) {
				first += PARTICLES_PER_RANGE - 16;
				continue;
			}
		}

		const u32 end = min(first + 16, born_end);
		const u32 expired = (groups & 1) ? masks[first / 16] : 0;
		groups >>= 1;
		const u32 births = end <= born_begin ? 0
			: ((1u << (end - first)) - 1) & (0xffffu << (max(first, born_begin) - first));
		for (u32 pending = births | expired; pending; pending &= pending - 1) {
			if (storage._reserved_slots >= storage._slot_limit)
				return;

			const u32 bit = bx::countTrailingZeros(pending);
			const u32 i = first + bit;
			const Particle p = particle(cloud, i);
			const bool born = (births & (1u << bit)) != 0;
			const bool dead = (expired & (1u << bit)) && *p.death_events(*cloud.simulation);
			if (!born && !dead)
				continue;

			for (u32 e = 0; e < emitter.num_links; ++e) {
				const ParticleEmitterLink &sub = emitter.links[e];
				if (sub.event == ParticleEvent::BIRTH ? !born : !dead)
					continue;

				const ParticleCloudInstance &target = *sub.target;
				if (!storage.can_reserve(target.num_blocks, target.emitter->capacity))
					continue;

				random_unit(cloud.random);
				ParticleChildPool &pool = child_pool(storage, target);
				TriggeredCloud *child = pool.free;
				if (child) {
					pool.free = child->next_free;
				} else {
					child = new (&pool.lines[pool.next]) TriggeredCloud;
					pool.next += pool.stride;
				}

				child->pool = &pool;
				child->cloud = target;
				child->source = NULL;
				child->time = 0.0;
				activate_cloud(storage
					, child->cloud
					, (u8 *)(child + 1)
					, cloud.random ^ target.random
					);
				list::insert(child->node, *head.prev, head);

				const bool position = target.simulation->position_index != UINT32_MAX;
				const bool velocity = target.simulation->velocity_index != UINT32_MAX;
				if (position || velocity)
					child->spawn_pose = (target.flags & ParticleCloudFlags::WORLD_SPACE)
						? pose
						: MATRIX4X4_IDENTITY;
				if (position)
					set_translation(child->spawn_pose
						, source_vector(pose
						, child->cloud
						, cloud
						, p
						, cloud.simulation->position_index
						, 1.0f
						)
						);
				if (velocity) {
					child->inherited_velocity = sub.inherit_velocity == 0.0f ? VECTOR3_ZERO
						: source_vector(pose
						, child->cloud
						, cloud
						, p
						, cloud.simulation->velocity_index
						, 0.0f
						) * sub.inherit_velocity;
					// Children sharing a template can inherit different velocities.
					const Vector3 v = child->inherited_velocity;
					if (position
						&& (child->cloud.flags & ParticleCloudFlags::FIXED_POSITION)
						&& (v.x != 0.0f || v.y != 0.0f || v.z != 0.0f)) {
						child->cloud.flags &= ~ParticleCloudFlags::FIXED_POSITION;
						child->cloud.flags |= ParticleCloudFlags::SIMULATE;
					}
				}

				particle_simulation::emit(child->cloud
					, pose
					, target.emitter->duration
					, 0.0
					, 0.0
					, 0.0
					, 0.0
					);
				if (sub.event == ParticleEvent::BIRTH) {
					// Survivors keep their birth order, so new followers always go last.
					ListNode &list = followers(cloud);
					list::insert(child->follower, *list.prev, list);
					child->source = &cloud;
					child->source_index = i;
				}
			}
		}
	}
}

static u32 add_ranges(Array<ParticleTask> &tasks
	, u32 &num_tasks
	, ParticleCloudInstance &cloud
	, f32 dt
	, f64 emission_dt
	, ParticleEmission::Enum emission
	)
{
	// Newborns join the next update.
	if (cloud.old_count != cloud.count)
		cloud.old_count = cloud.count;
	if (!needs_simulation(cloud, emission, dt))
		return 0;

	// Non-expiring particles disappear with the emitter. A source may still feed its children.
	if (!(cloud.flags & (ParticleCloudFlags::EXPIRES | ParticleCloudFlags::SOURCE))
		&& (emission == ParticleEmission::ENDING
		|| ((cloud.flags & ParticleCloudFlags::TRIGGERED)
		&& trigger(cloud).time + emission_dt >= cloud.emitter->duration))) {
		cloud.flags &= ~ParticleCloudFlags::SIMULATE;
		return 0;
	}

	// If even a full task array cannot reach the dispatch threshold, only store results.
	const u32 min_tasks = PARALLEL_WORK / (PARTICLES_PER_RANGE * MAX_PARTICLE_COST);
	const bool immediate = array::size(tasks) < min_tasks;
	for (u32 begin = 0; begin < cloud.old_count; begin += PARTICLES_PER_RANGE) {
		ParticleTask &task = tasks[num_tasks++];
		if (immediate) {
			const u32 end = min(begin + PARTICLES_PER_RANGE, cloud.old_count);
			particle_simulation::simulate(task, { &cloud, begin, end, dt, emission_dt });
			continue;
		}

		task.input.cloud = &cloud;
		task.input.begin = begin;
		if (cloud.flags & ParticleCloudFlags::SOURCE)
			task.input.emission_dt = emission_dt;
	}

	// Estimate dispatch cost relative to aging a particle.
	if (immediate)
		return 0;
	const u32 fixed = ParticleCloudFlags::FIXED_POSITION
		| ParticleCloudFlags::FIXED_ROTATION
		| ParticleCloudFlags::FIXED_VISUALS;
	const u32 costly = ParticleCloudFlags::LIMIT_SPEED | ParticleCloudFlags::ORBIT;
	const u32 weight = (cloud.flags & fixed) == fixed
		? 1
		: (cloud.flags & costly)
		? MAX_PARTICLE_COST
		: 4;
	return cloud.old_count * weight;
}

static void finish_cloud(ParticleDrawRange &range
	, ParticleRenderCloud *draws
	, u32 &previous
	, ParticleResults &results
	, ParticleCloudInstance &cloud
	, ParticleEmission::Enum emission
	)
{
	const u32 index = cloud.old_count ? previous++ : UINT32_MAX;
	const ParticleTask *tasks = results.take(cloud);
	if (emission == ParticleEmission::STOPPED
		|| (cloud.flags & (ParticleCloudFlags::EXPIRES | ParticleCloudFlags::SOURCE)))
		particle_simulation::compact(cloud, emission, tasks, results.pose);

	if (cloud.count == 0)
		return;

	// Reuse the published draw when its place in the submission order is unchanged.
	ParticleRenderCloud &draw = draws[range.end];
	if (index != range.end)
		draw = { cloud.draw, cloud.blocks(), cloud.count };
	else if (cloud.count != cloud.old_count)
		draw.count = cloud.count;
	++range.end;
}

void ParticleManager::update(f32 dt)
{
	ParticleInstanceData &d = _data;
	if (!d.playing.end)
		return;

	if (d.variables_dirty.end) {
		for (u32 i = d.variables_dirty.next(); i; i = d.variables_dirty.next(i + 1)) {
			if (d.playing.has(i))
				d.update_variables(i);
		}

		d.variables_dirty.end = 0;
	}

	for (u32 i = d.linked.next(); i; i = d.linked.next(i + 1)) {
		if (d.playing.has(i))
			update_link(d, i, *_render_world->_scene_graph);
	}

	u32 num_tasks = 0;
	u32 simulation_work = 0;
	for (u32 i = d.playing.next(); i; i = d.playing.next(i + 1)) {
		const u32 num_roots = d.num_roots[i];
		ListNode *head = d.children[i];
		ParticleEmission::Enum &emission = d.emission[i];
		f64 duration = 0.0;
		f64 phase = 0.0;
		f64 active_dt = 0.0;
		f64 crossings = 0.0;
		f64 end_phase = 0.0;
		if (emission == ParticleEmission::ACTIVE) {
			phase = d.time[i];
			duration = d.lifetime[i];
			const bool loop = d.loop[i];
			active_dt = loop ? (f64)dt : fmin((f64)dt, duration - phase);
			const f64 end = phase + active_dt;
			crossings = loop ? floor(end / duration) : 0.0;
			end_phase = loop ? fmod(end, duration) : end;
			if (!loop && end_phase >= duration)
				emission = ParticleEmission::ENDING;
			d.time[i] = end_phase;
			if (head)
				d.work[i].emission_dt = active_dt;
		}

		ParticleCloudInstance *roots = d.roots[i];
		for (u32 j = 0; j < num_roots; ++j) {
			simulation_work += add_ranges(_tasks, num_tasks, roots[j], dt, active_dt, emission);
			if (emission != ParticleEmission::STOPPED)
				particle_simulation::emit(roots[j]
					, d.pose[i]
					, duration
					, phase
					, active_dt
					, crossings
					, end_phase
					);
		}

		if (head) {
			for (ListNode *node = head->next; node != head; node = node->next) {
				TriggeredCloud *child = (TriggeredCloud *)container_of(node, TriggeredCloud, node);
				simulation_work += add_ranges(_tasks
					, num_tasks
					, child->cloud
					, dt
					, active_dt
					, emission
					);
			}
		}
	}

	// Dispatch large batches directly to the workers without growing the task queue.
	if (simulation_work >= PARALLEL_WORK && task_manager()._num_workers >= 2) {
		const u32 batches = task_manager()._num_workers * 8;
		const u32 batch = (num_tasks + batches - 1) / batches;
		ParticleJobs jobs = { array::begin(_tasks), num_tasks, batch, dt, 0 };
		task_manager().execute_on_workers(update_particle_ranges, &jobs);
	} else if (simulation_work) {
		for (u32 i = 0; i < num_tasks; ++i)
			simulate_task(_tasks[i], dt);
	}

	// Publish only live clouds, in submission order, as we compact them.
	ParticleResults results = { array::begin(_tasks), NULL, dt, ParticleEmission::STOPPED };
	u32 num_draws = 0;
	for (u32 i = d.playing.next(); i; i = d.playing.next(i + 1)) {
		const u32 num_roots = d.num_roots[i];
		ParticleCloudInstance *roots = d.roots[i];
		ParticleEmission::Enum &emission = d.emission[i];
		results.emission = emission;
		ListNode *head = d.children[i];
		results.pose = head && emission != ParticleEmission::STOPPED ? &d.pose[i] : NULL;
		if (results.pose) {
			// Event dispatch and compaction consume the same ranges independently.
			ParticleResults events = results;
			const Matrix4x4 &pose = *events.pose;
			const f64 emission_dt = d.work[i].emission_dt;
			// Stop at the old tail so new children join the next event pass.
			ListNode *last = head->prev;
			for (u32 j = 0; j < num_roots; ++j) {
				ParticleCloudInstance &cloud = roots[j];
				const ParticleTask *tasks = events.take(cloud);
				if (cloud.flags & ParticleCloudFlags::SOURCE)
					emit_children(*this, *head, cloud, pose, cloud.old_count, cloud.count, tasks);
			}

			ListNode *node = head;
			while (node != last) {
				node = node->next;
				TriggeredCloud *child = (TriggeredCloud *)container_of(node, TriggeredCloud, node);
				ParticleCloudInstance &cloud = child->cloud;
				const ParticleEmitter &emitter = *cloud.emitter;
				if (child->time < emitter.duration) {
					const f64 end = min(child->time + emission_dt, (f64)emitter.duration);
					particle_simulation::emit(cloud
						, pose
						, emitter.duration
						, child->time
						, end - child->time
						, 0.0
						, end
						);
					child->time = end;
				}

				const ParticleTask *tasks = events.take(cloud);
				if (emitter.num_links)
					emit_children(*this
						, *head
						, cloud
						, pose
						, cloud.old_count - child->pending_births
						, cloud.old_count
						, tasks
						);
			}
		}

		// Deliver the final frame's events before stopping the emitter.
		if (emission == ParticleEmission::ENDING)
			emission = ParticleEmission::STOPPED;

		ParticleRenderCloud *clouds = array::begin(_draws);
		ParticleDrawRange range = { num_draws, num_draws };
		ParticleDrawRange &draws = d.work[i].draws;
		u32 previous = draws.begin;
		for (u32 j = 0; j < num_roots; ++j) {
			ParticleCloudInstance &cloud = roots[j];
			if (cloud.count == 0)
				continue;

			finish_cloud(range, clouds, previous, results, cloud, emission);
		}

		if (head) {
			ListNode *node = head->next;
			while (node != head) {
				TriggeredCloud *child = (TriggeredCloud *)container_of(node, TriggeredCloud, node);
				node = node->next;
				ParticleCloudInstance &cloud = child->cloud;
				const ParticleEmission::Enum child_emission = emission == ParticleEmission::ACTIVE
					&& child->time < cloud.emitter->duration
					? ParticleEmission::ACTIVE
					: ParticleEmission::STOPPED;
				finish_cloud(range
					, clouds
					, previous
					, results
					, cloud
					, child_emission
					);
				if (!cloud.count && child_emission == ParticleEmission::STOPPED)
					destroy_child(*this, child);
			}
		}

		if (draws.begin != range.begin || draws.end != range.end)
			draws = range;
		const u32 visible = range.begin != range.end ? (u32)RenderableFlags::VISIBLE : 0u;
		if ((d.flags[i] & RenderableFlags::VISIBLE) != visible) {
			d.flags[i] = visible;
			d.mark_dirty(i);
		}
		num_draws = range.end;
		if (emission == ParticleEmission::STOPPED && range.begin == range.end)
			d.playing.clear(i);
	}
}

static const u32 QUADS_PER_BATCH = 4096;
struct QuadVertex
{
	f32 x, y, z;
	f32 u, v;
};
static const QuadVertex QUAD_VERTICES[] =
{
	{ -0.5f, -0.5f, 0.0f, 0.0f, 0.0f },
	{  0.5f, -0.5f, 0.0f, 1.0f, 0.0f },
	{  0.5f,  0.5f, 0.0f, 1.0f, 1.0f },
	{ -0.5f,  0.5f, 0.0f, 0.0f, 1.0f }
};
static const u16 QUAD_INDICES[] = { 0, 1, 2, 0, 2, 3 };

void ParticleStorage::init_geometry()
{
	const u64 caps = bgfx::getCaps()->supported;
	_vertex_id = (caps & BGFX_CAPS_VERTEX_ID) != 0;
	if (caps & BGFX_CAPS_INSTANCING) {
		const bgfx::Memory *vertices = bgfx::makeRef(QUAD_VERTICES, sizeof(QUAD_VERTICES));
		_quad_vertices = bgfx::createVertexBuffer(vertices, _quad_layouts[0]);
	}

	if (bgfx::isValid(_quad_vertices) && _vertex_id) {
		_quad_indices = bgfx::createIndexBuffer(bgfx::makeRef(QUAD_INDICES, sizeof(QUAD_INDICES)));
	} else {
		// Backends without vertex IDs expand quads for shaders with no instance attributes.
		static u16 indices[QUADS_PER_BATCH * countof(QUAD_INDICES)];
		for (u32 i = 0; i < QUADS_PER_BATCH; ++i)
			for (u32 j = 0; j < countof(QUAD_INDICES); ++j)
				indices[i * countof(QUAD_INDICES) + j] = (u16)(4*i + QUAD_INDICES[j]);

		_quad_indices = bgfx::createIndexBuffer(bgfx::makeRef(indices, sizeof(indices)));
	}
}

void ParticleRenderCloud::pack(u8 *dst
	, u32 num
	, u32 vertices_per_particle
	, const Matrix4x4 &pose
	, const Matrix4x4 &view
	) const
{
	const ParticleDrawLayout &draw = *layout;
	if (draw.render_stride == 0) {
		for (u32 i = 0; i < num; ++i)
			memcpy(dst + i * sizeof(QUAD_VERTICES), QUAD_VERTICES, sizeof(QUAD_VERTICES));
		return;
	}

	if (!(draw.flags & ParticleCloudFlags::SORT) || count == 1) {
		// Stream each mapped scalar directly into its destination lane.
		const u32 offset = vertices_per_particle == 4 ? sizeof(QuadVertex) : 0;
		const u32 stride = (offset + draw.render_stride) / sizeof(f32);
		Particle group = { blocks, draw.particles_per_group, 0, NULL };
		for (u32 begin = 0; begin < num; begin += group.stride) {
			const u32 n = min(num - begin, group.stride);
			const u32 bytes = n * vertices_per_particle * stride * sizeof(f32);
			if (draw.num_mappings * sizeof(f32) < draw.render_stride)
				memset(dst, 0, bytes);

			if (vertices_per_particle == 4) {
				for (u32 i = 0; i < n; ++i)
					for (u32 v = 0; v < vertices_per_particle; ++v)
						memcpy(dst + (i*vertices_per_particle + v) * stride * sizeof(f32)
							, &QUAD_VERTICES[v]
							, sizeof(QuadVertex)
							);
			}

			for (u32 m = 0; m < draw.num_mappings; ++m) {
				const ParticleMapping &map = draw.mappings[m];
				const f32 *src = group.array_at(map.offset());
				f32 *out = (f32 *)(dst + offset) + map.lane();
				if (m < draw.num_float_mappings) {
					for (u32 i = 0; i < n; ++i) {
						const f32 value = src[i];
						for (u32 v = 0; v < vertices_per_particle; ++v)
							out[(i*vertices_per_particle + v) * stride] = value;
					}
				} else {
					for (u32 i = 0; i < n; ++i) {
						const f32 value = (f32)(s32)bx::floatToBits(src[i]);
						for (u32 v = 0; v < vertices_per_particle; ++v)
							out[(i*vertices_per_particle + v) * stride] = value;
					}
				}
			}

			dst += bytes;
			group.blocks += draw.blocks_per_group;
		}

		return;
	}

	const Matrix4x4 model_view = pose * view;
	// Views and worlds submit serially. Only the current cloud needs keys.
	static u64 keys[particles_resource::MAX_SLOTS];
	Particle group = { blocks, draw.particles_per_group, 0, NULL };
	for (u32 begin = 0; begin < count; begin += group.stride) {
		const VectorStream positions(group, draw.position_index);
		group.blocks += draw.blocks_per_group;
		const u32 n = min(count - begin, group.stride);
		for (u32 i = 0; i < n; ++i) {
			const f32 depth = (positions.get(i) * model_view).z;
			keys[begin + i] = ((u64)bx::floatFlip(bx::floatToBits(depth)) << 32) | (begin + i);
		}
	}

	// Keep the logical index as the tie-breaker, even for a partial draw.
	if (num < count)
		std::nth_element(keys, keys + num, keys + count);
	std::sort(keys, keys + num);

	// Leave unmapped lanes zero across the batch. Expanded quads reuse the same record.
	const ParticleMapping *maps = draw.mappings;
	f32 values[particles_resource::MAX_MAPPINGS] = {};
	const u32 stride = draw.particles_per_group;
	for (u32 i = 0; i < num; ++i) {
		const u32 index = (u32)keys[i];
		const u32 block = index / stride * draw.blocks_per_group;
		const Particle p = { blocks + block, stride, index % stride, NULL };
		for (u32 m = 0; m < draw.num_float_mappings; ++m)
			values[maps[m].lane()] = p.array_at(maps[m].offset())[p.index];
		for (u32 m = draw.num_float_mappings; m < draw.num_mappings; ++m) {
			const f32 value = p.array_at(maps[m].offset())[p.index];
			values[maps[m].lane()] = (f32)(s32)bx::floatToBits(value);
		}

		for (u32 v = 0; v < vertices_per_particle; ++v) {
			if (vertices_per_particle == 4) {
				memcpy(dst, &QUAD_VERTICES[v], sizeof(QuadVertex));
				dst += sizeof(QuadVertex);
			}

			memcpy(dst, values, draw.render_stride);
			dst += draw.render_stride;
		}
	}
}

static const u8 DISCARD_GEOMETRY = BGFX_DISCARD_INDEX_BUFFER
	| BGFX_DISCARD_VERTEX_STREAMS
	| BGFX_DISCARD_INSTANCE_DATA;

// Keep the last draw pending until we know which bindings the next one can reuse.
struct ParticleBatch
{
	const Material *material;
	const Matrix4x4 *pose;
	u32 depth;
	bgfx::ProgramHandle program;
	u8 view_id;

	void submit(u8 flags) const
	{
		if (material)
			bgfx::submit(view_id, program, depth, flags);
	}
};

void ParticleManager::render(u32 id, const Matrix4x4 &view, const ViewLighting &lighting)
{
	const u32 slot = (u16)id;
	const ParticleDrawRange range = _data.work[slot].draws;
	ParticleBatch batch = {};
	ParticleStorage &storage = *_storage;
	RenderWorld &rw = *_render_world;
	const Matrix4x4 &world_pose = _data.pose[slot];
	for (u32 i = range.begin; i < range.end; ++i) {
		const ParticleRenderCloud &cloud = _draws[i];
		const ParticleDrawLayout &draw = *cloud.layout;
		const u32 stride = draw.render_stride;
		const bool instanced = bgfx::isValid(storage._quad_vertices)
			&& (stride || storage._vertex_id);
		const bgfx::VertexLayout &layout = storage._quad_layouts[stride / 16];

		const u32 count = !instanced
			? bgfx::getAvailTransientVertexBuffer(cloud.count * 4, layout) / 4
			: stride ? bgfx::getAvailInstanceDataBuffer(cloud.count, stride) : cloud.count;
		if (count < cloud.count) {
			storage._particles_skipped += cloud.count - count;
			if (instanced)
				storage._draws_skipped += count == 0;
			else
				storage._draws_skipped += (cloud.count + QUADS_PER_BATCH - 1) / QUADS_PER_BATCH
					- (count + QUADS_PER_BATCH - 1) / QUADS_PER_BATCH;
			if (count == 0)
				continue;
		}

		if (batch.material == draw.material) {
			batch.submit(DISCARD_GEOMETRY);
		} else {
			batch.submit(BGFX_DISCARD_ALL);
			batch.material = draw.material;
			batch.program = draw.material->_shader.program;
			batch.view_id = (draw.material->_shader.state & BGFX_STATE_BLEND_MASK)
				? View::TRANSPARENT
				: View::MESH;
			batch.pose = NULL;
			if (!(draw.flags & ParticleCloudFlags::NO_LIGHT))
				rw.bind_lighting(lighting);
			if (!(draw.flags & ParticleCloudFlags::NO_FOG))
				rw.bind_fog(lighting);
			rw._pipeline->set_time_uniform(rw._time_origin);
			draw.material->bind_state();
		}

		const Matrix4x4 &pose = (draw.flags & ParticleCloudFlags::WORLD_SPACE)
			? MATRIX4X4_IDENTITY
			: world_pose;
		if (batch.pose != &pose) {
			batch.pose = &pose;
			bgfx::setTransform(to_float_ptr(pose));
		}

		batch.depth = batch.view_id == View::TRANSPARENT
			? bx::floatFlip(bx::floatToBits(-(draw.center * world_pose * view).z))
			: 0;

		if (instanced) {
			if (stride == 0) {
				bgfx::setInstanceCount(count);
			} else {
				bgfx::InstanceDataBuffer instances;
				bgfx::allocInstanceDataBuffer(&instances, count, stride);
				cloud.pack(instances.data, count, 1, pose, view);
				bgfx::setInstanceDataBuffer(&instances);
			}

			bgfx::setVertexBuffer(0, storage._quad_vertices);
			bgfx::setIndexBuffer(storage._quad_indices, 0, countof(QUAD_INDICES));
		} else {
			bgfx::TransientVertexBuffer vertices;
			bgfx::allocTransientVertexBuffer(&vertices, count * 4, layout);
			cloud.pack(vertices.data, count, 4, pose, view);

			for (u32 first = 0; first < count; first += QUADS_PER_BATCH) {
				if (first)
					batch.submit(DISCARD_GEOMETRY);
				const u32 n = min(count - first, QUADS_PER_BATCH);
				bgfx::setVertexBuffer(0, &vertices, first * 4, n * 4);
				bgfx::setIndexBuffer(storage._quad_indices, 0, n * countof(QUAD_INDICES));
			}
		}
	}

	batch.submit(BGFX_DISCARD_ALL);
}

#if CROWN_CAN_RELOAD
void ParticleManager::reload_materials(const MaterialResource *old_resource
	, const MaterialResource *new_resource
	)
{
	for (u32 slot = 1; slot < _data.size; ++slot) {
		ParticleCloudInstance *roots = _data.roots[slot];
		if (!roots)
			continue;

		// Updating a template also updates every live child.
		for (u32 i = 0; i < _data.resource[slot]->num_clouds; ++i) {
			ParticleDrawLayout &draw = *roots[i].draw;
			if (draw.material_resource == old_resource) {
				draw.material_resource = new_resource;
				draw.material = _render_world->_material_manager->get(new_resource);
			}
		}
	}
}

bool ParticleManager::reload(ParticleStorage &storage
	, ResourceManager &resources
	, StringId64 name
	, const Array<ParticleManager *> &managers
	)
{
	struct Restart
	{
		ParticleManager *manager;
		u32 id;
	};

	TempAllocator1024 ta;
	Array<Restart> restarts(ta);
	const ParticlesResource *old_resource
		= (const ParticlesResource *)resources.get(RESOURCE_TYPE_PARTICLES, name);
	for (u32 w = 0; w < array::size(managers); ++w) {
		ParticleManager &manager = *managers[w];
		ParticleInstanceData &d = manager._data;
		for (u32 i = 1; i < d.size; ++i) {
			if (!d.roots[i] || d.resource[i] != old_resource)
				continue;

			array::push_back(restarts, { &manager, ((u32)d.generation[i] << 16) | i });
			clear_clouds(manager, i);
		}
	}

	const u32 count = array::size(restarts);
	Array<StringId32> old_names(ta);
	if (count && old_resource->num_variables)
		array::push(old_names
			, particles_resource::variable_names(old_resource)
			, old_resource->num_variables
			);

	const ParticlesResource *resource
		= (const ParticlesResource *)resources.reload(RESOURCE_TYPE_PARTICLES, name);
	if (count == 0)
		return true;

	if (!storage.can_reserve((u64)count * resource->num_root_blocks
		, (u64)count * resource->total_capacity
		)) {
		for (u32 i = 0; i < count; ++i)
			release_slot(*restarts[i].manager, restarts[i].id);

		return false;
	}

	// Every instance of this resource shares the same variable mapping.
	Array<u32> new_indices(ta);
	for (u32 i = 0; i < array::size(old_names); ++i)
		array::push_back(new_indices, particles_resource::find_variable(resource, old_names[i]));

	for (u32 i = 0; i < count; ++i) {
		const Restart &r = restarts[i];
		ParticleInstanceData &d = r.manager->_data;
		const u32 slot = (u16)r.id;
		ParticleCloudInstance *old_roots = d.roots[slot];
		PoolAllocator *old_pool = d.pool[slot];
		const f32 *old_variables = d.variables[slot];
		start_instance(*r.manager, r.id, resource);
		for (u32 v = 0; v < array::size(new_indices); ++v) {
			if (new_indices[v] != UINT32_MAX)
				d.set_variable(slot, new_indices[v], old_variables[v]);
		}

		old_pool->deallocate(old_roots);
	}

	return true;
}
#endif // if CROWN_CAN_RELOAD

} // namespace crown
