/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "core/containers/types.h"
#include "core/list.h"
#include "core/math/constants.h"
#include "core/math/types.h"
#include "core/memory/pool_allocator.h"
#include "core/strings/string_id.h"
#include "resource/particles_resource.h"
#include "world/types.h"
#include <bgfx/bgfx.h>

namespace crown
{
struct ResourceManager;
struct ParticleBlock;
struct ParticleChildPool;
struct ParticleCloudInstance;
struct ViewLighting;

struct ParticleStorage
{
	Allocator *_allocator;
	PoolAllocator _pool;
	HashMap<u32, PoolAllocator *> _metadata_pools;
	Array<u8 *> _free_blocks;
	Array<ParticleBlock> _child_blocks;
	Vector<ParticleChildPool> _children;
	u32 _num_free;
	u32 _next_block;
	u32 _reserved_blocks;
	u32 _reserved_slots;
	u32 _byte_limit;
	u32 _slot_limit;
	bgfx::VertexBufferHandle _quad_vertices;
	bgfx::IndexBufferHandle _quad_indices;
	bool _vertex_id;
	u32 _particles_skipped;
	u32 _draws_skipped;
	bgfx::VertexLayout _quad_layouts[particles_resource::MAX_REGISTERS + 1];

	///
	explicit ParticleStorage(Allocator &a);

	///
	~ParticleStorage();

	///
	bool can_reserve(u64 blocks, u64 slots) const;
};

struct ParticleEmitterLink
{
	const ParticleCloudInstance *target;
	ParticleEvent::Enum event;
	f32 inherit_velocity;
};

struct ParticleEmitter
{
	const ParticleSpawn *spawn;
	const f32 *init_values;
	const ParticleTimeline *timeline;
	const f32 *burst_counts;
	const ParticleEmitterLink *links;
	u32 num_links;
	f32 rate_min;
	f32 rate_max;
	f32 duration;
	u32 capacity;
	u16 auxiliary_size;
	u8 birth_inputs;
	u8 death_inputs;
};

struct ParticleVisual
{
	const ParticleCurve *lifetime;
	const ParticleCurve *speed;
	const f32 *range;
	u32 output;
	u32 base;
	u8 components;
	ParticleInterpolation::Enum lifetime_interpolation;
	ParticleInterpolation::Enum speed_interpolation;
};

struct ParticleSimulation
{
	const f32 *motion;
	u32 num_forces;
	u32 num_drags;
	ParticleChannelIndices index;
	f32 constant_lifetime;
	f32 constant_spin;
	u16 constant_axes;
	u8 num_visuals;
	u8 num_dynamic_visuals;
	f32 constant_velocity[3];
	u32 scalar_count;
	const ParticleVisual *visuals;
	const ParticleOrbit *orbit;
	union
	{
		u64 copy_mask;
		const u64 *copy_masks;
	};
};

struct ParticleDrawLayout
{
	const Material *material;
	const ParticleMapping *mappings;
	u32 particles_per_group;
	u32 blocks_per_group;
	u32 position_index;
	u32 flags;
	u8 num_mappings;
	u8 num_float_mappings;
	u8 render_stride;
	Vector3 center;
#if CROWN_CAN_RELOAD
	const MaterialResource *material_resource;
#endif
};

struct ParticleCloudInstance
{
	ParticleEmitter *emitter;
	ParticleSimulation *simulation;
	ParticleDrawLayout *draw;
	u32 flags : 21;
	u32 particles_per_group : 11;
	u16 blocks_per_group;
	u16 num_blocks;
	u32 blocks_offset;
	u32 count;
	u32 old_count : 19;
	u32 rate_random : 13; // Stable across frames and variable changes, private to each activation.
	u32 burst;
	u32 random;
	f32 emission;

	///
	u8 *const *blocks() const;
};

struct ParticleTaskRange
{
	ParticleCloudInstance *cloud;
	u32 begin;
	f64 emission_dt;
};

union ParticleTask
{
	ParticleTaskRange input;
	u32 expired; // One bit per nonempty 16-particle mask.
};

struct ParticleEmission
{
	enum Enum : u8
	{
		STOPPED,
		ENDING,
		ACTIVE,
		COUNT
	};
};

struct ParticleRenderCloud
{
	const ParticleDrawLayout *layout;
	u8 *const *blocks;
	u32 count;

	///
	void pack(u8 *dst
		, u32 num
		, u32 vertices_per_particle
		, const Matrix4x4 &pose
		, const Matrix4x4 &view
		) const;
};

struct ParticleDrawRange
{
	u32 begin;
	u32 end;

	///
	bool empty() const;
};

struct ParticleInstanceWork
{
	ParticleDrawRange draws;
	f64 emission_dt;
};

struct ParticleParameter
{
	const u32 *program;
	f32 *value;
};

// Slot zero is the end marker. Iteration preserves slot order across reuse.
struct ParticleMask
{
	u64 *words;
	u32 groups;
	u64 occupied[65536 / (64 * 64)];

	///
	void set(u32 slot);

	///
	void clear(u32 slot);

	///
	bool has(u32 slot) const;

	///
	u32 next(u32 first = 1) const;
};

struct ParticleInstanceData
{
	u32 size;
	u32 capacity;
	void *buffer;

	ParticleMask playing;
	ParticleMask linked;
	ParticleMask variables_dirty;
	ParticleMask dirty;

	ParticleCloudInstance **roots;
	u32 *num_roots;
	ListNode **children;
	f32 *lifetime;
	bool *loop;
	f64 *time;
	ParticleInstanceWork *work;
	ParticleEmission::Enum *emission;

	Matrix4x4 *pose;
	Matrix4x4 *local_pose;
	UnitId *linked_unit;

	u32 *cull_id; // Last ID published to the culling set, or zero.

	const ParticlesResource **resource;
	ParticleParameter **parameters;
	u32 *num_parameters;
	f32 **variables;
	PoolAllocator **pool;
	u16 *generation;

	///
	void set_variable(u32 slot, u32 id, f32 value);
};

struct ParticleManager
{
	ParticleStorage *_storage;
	RenderWorld *_render_world;
	ParticleInstanceData _data;
	Array<u16> _free;
	const char *_error;
	Array<ParticleRenderCloud> _draws;
	Array<ParticleTask> _tasks;
	u32 _max_ranges;
	u32 _max_children;
	u32 _max_empty_children;

	///
	ParticleManager(ParticleStorage &storage, RenderWorld &rw);

	///
	~ParticleManager();

	///
	u32 play(StringId64 name, const Matrix4x4 &pose);

	///
	bool play_level(u32 *ids, const LevelResource &level, const Matrix4x4 &pose);

	///
	void stop(u32 id);

	///
	void destroy(u32 id);

	///
	void set_pose(u32 id, const Matrix4x4 &pose);

	///
	void link(u32 id, UnitId unit);

	///
	bool has(u32 id) const;

	///
	void on_unit_destroyed(UnitId unit);

	///
	void update(f32 dt);

	///
	void render(u32 id, const Matrix4x4 &view, const ViewLighting &lighting);
#if CROWN_CAN_RELOAD
	///
	void reload_materials(const MaterialResource *old_resource
		, const MaterialResource *new_resource
		);

	///
	static bool reload(ParticleStorage &storage
		, ResourceManager &resources
		, StringId64 name
		, const Array<ParticleManager *> &managers
		);
#endif
};

} // namespace crown
