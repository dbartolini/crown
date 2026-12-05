/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: MIT
 */

#include "config.h"
#include "core/filesystem/file.h"
#include "core/memory/allocator.h"
#include "resource/particles_resource.inl"

#if CROWN_CAN_COMPILE
#include "core/containers/array.inl"
#include "core/containers/vector.inl"
#include "core/guid.inl"
#include "core/json/json_object.inl"
#include "core/json/sjson.h"
#include "core/math/aabb.inl"
#include "core/math/constants.h"
#include "core/math/vector3.inl"
#include "core/memory/temp_allocator.inl"
#include "core/strings/dynamic_string.inl"
#include "core/strings/string_id.inl"
#include "core/strings/string_view.inl"
#include "device/log.h"
#include "resource/compile_options.inl"
#include "resource/expression_language.h"
#include "resource/level_resource.h"
#include "resource/shader_resource.h"
#include <algorithm>
#include <float.h>
#include <math.h>
#include <string.h>

LOG_SYSTEM(PARTICLES_RESOURCE, "particles_resource")
#endif // if CROWN_CAN_COMPILE

namespace crown
{
namespace particles_resource_internal
{
	void *load(File &file, Allocator &a)
	{
		const u32 size = file.size();
		void *data = a.allocate(size, particles_resource::ALIGNMENT);
		file.read(data, size);
		return data;
	}

#if CROWN_CAN_COMPILE
	static const u32 MAX_CLOUDS = 256;
	static const char *const AXIS[] = { "x", "y", "z", "w" };
	CE_STATIC_ASSERT(MAX_CLOUDS * 3 <= UINT16_MAX); // At most three visual outputs per cloud.
	CE_STATIC_ASSERT(ParticleOperationType::COUNT <= UINT8_MAX);
	CE_STATIC_ASSERT(particles_resource::MAX_MAPPINGS * sizeof(f32) <= UINT8_MAX);
	CE_STATIC_ASSERT(particles_resource::MAX_MAPPINGS <= 32);
	CE_STATIC_ASSERT(particles_resource::MAX_MAPPINGS <= particles_resource::BLOCK_ALIGNMENT);
	CE_STATIC_ASSERT(countof(AXIS) == 4);

	static void write_header(CompileOptions &opts, const ParticlesResource &header)
	{
		opts.write(header.version);
		opts.write(header.total_capacity);
		opts.write(header.num_root_blocks);
		opts.write(header.num_clouds);
		opts.write(header.num_visuals);
		opts.write(header.num_roots);
		opts.write(header.num_root_sources);
		opts.write(header.loop);
		opts.write(header.lifetime);
		opts.write(header.root_aux_bytes);
		opts.write(header.num_variables);
		opts.write(header.num_bindings);
		opts.write(header.num_sub_emitters);
		opts.write(header.parameter_bytes);
		opts.write(header.parameters_offset);
		opts.write(header.clouds_offset);
		opts.write(header.variable_names_offset);
		opts.write(header.obb);
		opts.write(header.sphere);
	}

	static void write_visual(CompileOptions &opts, const ParticleVisualDesc &visual)
	{
		opts.write(visual.output);
		opts.write(visual.base);
		opts.write(visual.lifetime_offset);
		opts.write(visual.speed_offset);
		opts.write(visual.range_offset);
		opts.write(visual.components);
		opts.write(visual.bound);
		opts.write((u8)visual.lifetime_interpolation);
		opts.write((u8)visual.speed_interpolation);
	}

	static JsonArray array_field(Allocator &a, const char *value)
	{
		JsonArray items(a);
		if (value != NULL)
			sjson::parse_array(items, value);

		return items;
	}

	static DynamicString string_field(Allocator &a, const char *value)
	{
		DynamicString str(a);
		if (value != NULL)
			sjson::parse_string(str, value);

		return str;
	}

	static f32 number(const char *value, f32 fallback = 0.0f)
	{
		return value == NULL ? fallback : sjson::parse_float(value);
	}

	struct ExpressionCompiler
	{
		CompileOptions &opts;
		Array<const char *> names;
		Array<f32> defaults;
		Array<u32> code;
		Array<ParticleBinding> bindings;
		Array<f32> parameters;
		const void *base;
		bool failed;

		ExpressionCompiler(Allocator &a, CompileOptions &options)
			: opts(options)
			, names(a)
			, defaults(a)
			, code(a)
			, bindings(a)
			, parameters(a)
			, base(NULL)
			, failed(false)
		{
		}

		// Returns true if the value depends on instance variables.
		bool read_at(f32 &out
			, const char *json
			, ParticleBindingTarget::Enum target
			, u32 offset
			, f32 fallback = 0.0f
			)
		{
			if (json == NULL) {
				out = fallback;
				return false;
			}

			if (sjson::type(json) != JsonValueType::STRING) {
				opts.error(PARTICLES_RESOURCE, "Expected a particle expression string");
				failed = true;
				out = fallback;
				return false;
			}

			TempAllocator256 ta;
			const DynamicString text = string_field(ta, json);
			const char *constants[] = { "PI" };
			const f32 values[] = { PI };
			const u32 index = array::size(code);
			// A token uses at least one source byte. Reserve one extra word for the terminator.
			const u32 capacity = text.length() + 1;
			array::resize(code, index + capacity);
			u32 *program = array::begin(code) + index;
			const u32 words = expression_language::compile(program
				, capacity
				, text.c_str()
				, array::size(names)
				, array::begin(names)
				, countof(constants)
				, constants
				, values
				, expression_language::CompileMode::SINGLE_VALUE
				);
			f32 data[32];
			expression_language::Stack stack(data, countof(data));
			if (words == 0 || words > capacity
				|| !expression_language::run(stack, program, array::begin(defaults))
				|| stack.size != 1 || !isfinite(data[0])) {
				opts.error(PARTICLES_RESOURCE, "Invalid particle expression '%s'", text.c_str());
				failed = true;
				out = fallback;
				return false;
			}

			out = data[0];
			if (expression_language::is_constant(program)) {
				array::resize(code, index);
				return false;
			}

			array::resize(code, index + words);
			array::push_back(bindings, { target, offset, index });
			return true;
		}

		void read(f32 &out, const char *json, f32 fallback = 0.0f)
		{
			const u32 offset = (u32)((uintptr_t)&out - (uintptr_t)base);
			read_at(out, json, ParticleBindingTarget::TABLE, offset, fallback);
		}

		void component(f32 &out
			, const JsonObject &obj
			, const char *prefix
			, const char *suffix
			, f32 fallback = 0.0f
			)
		{
			TempAllocator64 ta;
			DynamicString key(ta);
			key = prefix;
			key += suffix;
			read(out, obj[key.string_view()], fallback);
		}
	};

	struct ParticleChannel
	{
		StringId32 name;
		u32 type;
		u32 scalar_index;
		u32 components;
		bool initialized;
	};

	static u32 find_channel(const Array<ParticleChannel> &channels, StringId32 id)
	{
		for (u32 i = 0; i < array::size(channels); ++i)
			if (channels[i].name == id)
				return i;

		return UINT32_MAX;
	}

	struct TangentMode
	{
		enum Enum
		{
			LINEAR,
			FREE,
			STEP,
			COUNT
		};
	};

	static s32 tangent_mode(TangentMode::Enum &mode, const char *value, CompileOptions &opts)
	{
		if (!value)
			return 0;

		TempAllocator64 ta;
		const DynamicString name = RETURN_IF_ERROR(string_field(ta, value));
		if (name == "linear") {
			mode = TangentMode::LINEAR;
		} else if (name == "free") {
			mode = TangentMode::FREE;
		} else {
			RETURN_IF_FALSE(PARTICLES_RESOURCE, name == "step"
				, opts, "Unknown curve tangent mode '%s'", name.c_str()
				);
			mode = TangentMode::STEP;
		}

		return 0;
	}

	struct CompiledCurve
	{
		Array<f32> times;
		Array<f32> values;
		Array<u32> segments;
		Array<f32> tangents;
		ParticleInterpolation::Enum interpolation;
		bool constant;

		explicit CompiledCurve(Allocator &a)
			: times(a)
			, values(a)
			, segments(a)
			, tangents(a)
			, interpolation(ParticleInterpolation::LINEAR)
			, constant(true)
		{
		}
	};

	struct CompiledVisual
	{
		ParticleVisualDesc desc;
		CompiledCurve lifetime;
		CompiledCurve speed;
		Array<f32> range;

		bool is_active() const
		{
			return !array::empty(lifetime.times) || !array::empty(speed.times);
		}

		explicit CompiledVisual(Allocator &a)
			: desc()
			, lifetime(a)
			, speed(a)
			, range(a)
		{
		}
	};

	struct Mapping
	{
		u32 scalar;
		u32 lane;
	};

	struct SubEmitter
	{
		Guid guid;
		const char *expression;
		u16 target;
		ParticleEvent::Enum event;
		f32 inherit_velocity;
	};

	struct CompiledCloud
	{
		ALLOCATOR_AWARE;

		ParticleCloud cloud;
		ParticleChannels channels;
		u32 first_link;
		u32 incoming;
		u32 runtime_index;
		Vector3 center;
		Array<ParticleInitializer> init;
		Array<f32> init_values;
		Array<u32> zero_scalars;
		CompiledCurve rate_scale;
		Array<f32> burst_times;
		Array<f32> burst_counts;
		Array<f32> motion;
		ParticleOrbit orbit;
		CompiledCurve orbit_scale;
		CompiledVisual visuals[3]; // Size, RGB and opacity.
		Array<u64> copy_masks;
		Array<Mapping> mappings;

		explicit CompiledCloud(Allocator &a)
			: cloud()
			, channels()
			, first_link(0)
			, incoming(0)
			, runtime_index(0)
			, center()
			, init(a)
			, init_values(a)
			, zero_scalars(a)
			, rate_scale(a)
			, burst_times(a)
			, burst_counts(a)
			, motion(a)
			, orbit()
			, orbit_scale(a)
			, visuals{CompiledVisual(a), CompiledVisual(a), CompiledVisual(a)}
			, copy_masks(a)
			, mappings(a)
		{
		}
	};

	struct CurveType
	{
		enum Enum
		{
			SIZE,
			TINT,
			OPACITY,
			RATE,
			ORBIT,
			COUNT
		};
	};

	static s32 compile_keys(CompiledCurve &curve
		, CurveType::Enum type
		, const JsonObject &obj
		, CompileOptions &opts
		)
	{
		TempAllocator1024 ta;
		const bool gradient = type == CurveType::TINT;
		const f32 maximum = type == CurveType::SIZE || type == CurveType::ORBIT ? FLT_MAX : 1.0f;
		const JsonArray keys = RETURN_IF_ERROR(array_field(ta, obj[gradient ? "keys" : "scale"]));
		const u32 num_keys = array::size(keys);

		struct Key
		{
			f32 time;
			f32 color[3]; // A scale key has one component, a tint key has three.
			f32 left_tangent;
			f32 right_tangent;
			TangentMode::Enum left_mode;
			TangentMode::Enum right_mode;

			static bool by_time(const Key &a, const Key &b)
			{
				return a.time < b.time;
			}
		};

		Array<Key> compiled(ta);
		array::reserve(compiled, num_keys);
		for (u32 i = 0; i < num_keys; ++i) {
			JsonObject ko(ta);
			RETURN_IF_ERROR(sjson::parse_object(ko, keys[i]));
			Key key = {};
			key.time = RETURN_IF_ERROR(number(ko["time"]));
			if (gradient) {
				const char *color = ko["color"];
				const Vector3 rgb = RETURN_IF_ERROR(color
					? sjson::parse_vector3(color)
					: VECTOR3_ONE);
				key.color[0] = rgb.x;
				key.color[1] = rgb.y;
				key.color[2] = rgb.z;
				for (f32 v : key.color)
					RETURN_IF_FALSE(PARTICLES_RESOURCE, v >= 0.0f && v <= 1.0f
						, opts, "Particle tint components must be in [0, 1]"
						);
			} else {
				key.color[0] = RETURN_IF_ERROR(number(ko["value"], 1.0f));
				key.left_tangent = RETURN_IF_ERROR(number(ko["left_tangent"]));
				key.right_tangent = RETURN_IF_ERROR(number(ko["right_tangent"]));
				RETURN_IF_FALSE(PARTICLES_RESOURCE
					, isfinite(key.left_tangent) && isfinite(key.right_tangent)
					, opts, "Invalid particle curve tangent"
					);
				if (tangent_mode(key.left_mode, ko["left_mode"], opts) != 0
					|| tangent_mode(key.right_mode, ko["right_mode"], opts) != 0)
					return -1;
			}

			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, key.time >= 0.0f && key.time <= 1.0f
				&& key.color[0] >= 0.0f && key.color[0] <= maximum
				, opts, gradient ? "Invalid color key time" : "Invalid particle scale key"
				);
			array::push_back(compiled, key);
		}

		std::sort(array::begin(compiled), array::end(compiled), Key::by_time);
		RETURN_IF_FALSE(PARTICLES_RESOURCE
			, num_keys >= 2
			&& array::front(compiled).time == 0.0f
			&& array::back(compiled).time == 1.0f
			, opts
			, gradient ? "Tint gradient must cover [0, 1]" : "Particle scale must cover [0, 1]"
			);
		for (u32 i = 0; i < num_keys; ++i) {
			const Key &key = compiled[i];
			RETURN_IF_FALSE(PARTICLES_RESOURCE, i == 0 || key.time > compiled[i - 1].time
				, opts, gradient ? "Duplicate color key time" : "Duplicate particle scale key time"
				);
			array::push_back(curve.times, key.time);
			array::push(curve.values, key.color, gradient ? 3 : 1);
			if (i == 0)
				continue;

			const Key &prev = compiled[i - 1];
			if (gradient) {
				curve.constant &= memcmp(prev.color, key.color, sizeof(key.color)) == 0;
			} else {
				curve.constant &= prev.color[0] == key.color[0]
					&& (prev.right_mode != TangentMode::FREE || prev.right_tangent == 0.0f)
					&& (key.left_mode != TangentMode::FREE || key.left_tangent == 0.0f);
				ParticleInterpolation::Enum mode;
				f32 right = 0.0f;
				f32 left = 0.0f;
				if (prev.right_mode == TangentMode::STEP || key.left_mode == TangentMode::STEP) {
					mode = ParticleInterpolation::STEP;
					array::push_back(curve.segments, (u32)mode);
				} else if (prev.right_mode == TangentMode::LINEAR
					&& key.left_mode == TangentMode::LINEAR) {
					mode = ParticleInterpolation::LINEAR;
					array::push_back(curve.segments, (u32)mode);
				} else {
					// Hermite tangents scaled to the segment's time interval.
					mode = ParticleInterpolation::HERMITE;
					array::push_back(curve.segments, mode + array::size(curve.tangents) / 2);
					const f32 dt = key.time - prev.time;
					const f32 dv = key.color[0] - prev.color[0];
					right = prev.right_mode == TangentMode::FREE ? dt*prev.right_tangent : dv;
					left = key.left_mode == TangentMode::FREE ? dt*key.left_tangent : dv;
					array::push_back(curve.tangents, right);
					array::push_back(curve.tangents, left);
				}

				if (i == 1)
					curve.interpolation = mode;
				else if (mode != curve.interpolation)
					curve.interpolation = ParticleInterpolation::MIXED;

				// Check the extrema too. Negative scales subtract births or reverse radial motion.
				if (mode != ParticleInterpolation::HERMITE
					|| (type != CurveType::RATE && type != CurveType::ORBIT))
					continue;

				const f64 a = prev.color[0];
				const f64 b = key.color[0];
				const f64 quadratic = 3.0*(b - a) - 2.0*right - left;
				const f64 cubic = (f64)right + left - 2.0*(b - a);
				const f64 discriminant = quadratic*quadratic - 3.0*cubic*right;
				if (discriminant <= 0.0)
					continue;

				const f64 root = -quadratic - copysign(sqrt(discriminant), quadratic);
				const f64 times[] = { cubic == 0.0 ? 0.0 : root / (3.0*cubic), right / root };
				for (f64 t : times) {
					if (t <= 0.0 || t >= 1.0)
						continue;

					const f64 value = a + t*(right + t*(quadratic + t*cubic));
					RETURN_IF_FALSE(PARTICLES_RESOURCE, value >= 0.0 && value <= maximum
						, opts
						, type == CurveType::RATE
							? "Particle emission scale must stay in [0, 1] between keys"
							: "Orbit speed scale must stay nonnegative between keys"
						);
				}
			}
		}

		// Identity factors need neither curve data nor a copy of the birth sample.
		if (curve.constant && curve.values[0] == 1.0f
			&& (!gradient || (curve.values[1] == 1.0f && curve.values[2] == 1.0f)))
			array::clear(curve.times);

		return 0;
	}

	// Init writes each channel once. Acceleration and drag can stack in update.
	struct Group
	{
		enum Enum
		{
			AGE,
			LIFETIME,
			POSITION,
			VELOCITY,
			SIZE,
			COLOR,
			ROTATION,
			SPIN,
			CHANNEL,
			COUNT
		};
	};

	struct Operation
	{
		const char *name;
		Group::Enum group;
		const char *first;
		const char *second;
	};

	static const Operation OPERATIONS[] =
	{
		{ "particle_init_channel",          Group::CHANNEL,   NULL,          NULL        },
		{ "particle_position_point",        Group::POSITION,  "",            NULL        },
		{ "particle_position_segment",      Group::POSITION,  "start_",      "end_"      },
		{ "particle_position_box",          Group::POSITION,  "min_",        "max_"      },
		{ "particle_position_sphere",       Group::POSITION,  "center_",     NULL        },
		{ "particle_position_disk",         Group::POSITION,  "center_",     "normal_"   },
		{ "particle_velocity_linear",       Group::VELOCITY,  "min_",        "max_"      },
		{ "particle_velocity_cone",         Group::VELOCITY,  "direction_",  NULL        },
		{ "particle_velocity_radial",       Group::VELOCITY,  "origin_",     NULL        },
		{ "particle_velocity_tangential",   Group::VELOCITY,  "origin_",     "axis_"     },
		{ "particle_set_rotation",          Group::ROTATION,  "angle_min",   "angle_max" },
		{ "particle_acceleration",          Group::VELOCITY,  "",            NULL        },
		{ "particle_exponential_drag",      Group::VELOCITY,  "coefficient", NULL        },
		{ "particle_speed_limit",           Group::VELOCITY,  "max_speed",   NULL        },
		{ "particle_orbit",                 Group::POSITION,  NULL,          NULL        },
		{ "particle_size_over_lifetime",    Group::SIZE,      NULL,          NULL        },
		{ "particle_size_by_speed",         Group::SIZE,      NULL,          NULL        },
		{ "particle_tint_over_lifetime",    Group::COLOR,     NULL,          NULL        },
		{ "particle_tint_by_speed",         Group::COLOR,     NULL,          NULL        },
		{ "particle_opacity_over_lifetime", Group::COLOR,     NULL,          NULL        },
		{ "particle_opacity_by_speed",      Group::COLOR,     NULL,          NULL        },
	};
	CE_STATIC_ASSERT(countof(OPERATIONS) == ParticleOperationType::OPACITY_BY_SPEED + 1);

	// The general operand layout is only used while parsing and sorting.
	struct ParticleOperation
	{
		u32 type;
		u32 index;
		f32 first[4];
		f32 second[4];
		u32 begin;
		u32 end;
	};

	static bool operation_before(const ParticleOperation &a, const ParticleOperation &b)
	{
		return a.type == b.type ? a.index < b.index : a.type < b.type;
	}

	struct Phase
	{
		enum Enum
		{
			INIT,
			UPDATE,
			COUNT
		};
	};

	// Shape and integer samplers advance the random stream even with zero inputs.
	static bool samples_random(u32 type, u32 channel_type)
	{
		return channel_type == ParticleChannelType::INT32
			|| type == ParticleOperationType::POSITION_SPHERE
			|| type == ParticleOperationType::POSITION_DISK
			|| type == ParticleOperationType::VELOCITY_CONE
			|| type == ParticleOperationType::VELOCITY_RADIAL
			|| type == ParticleOperationType::VELOCITY_TANGENTIAL;
	}

	// Rebase expression destinations as the operands are appended without unused lanes.
	static void append_values(Array<f32> &values
		, ExpressionCompiler &expressions
		, const ParticleOperation &op
		, u32 first
		, u32 second
		)
	{
		for (u32 i = op.begin; i < op.end; ++i) {
			u32 &offset = expressions.bindings[i].offset;
			const u32 lane = offset / sizeof(f32);
			const u32 base = lane >= 4 ? first : 0;
			offset = (array::size(values) + base + lane % 4) * sizeof(f32);
		}

		array::push(values, op.first, first);
		if (second)
			array::push(values, op.second, second);
	}

	// Keep the range expressions until the spawn operands are packed together.
	struct InitialRange
	{
		const char *min;
		const char *max;
	};

	struct ChannelInput
	{
		const char *name;
		u32 type;
		u32 *scalar;
		u32 index = UINT32_MAX;
		InitialRange range = {};
	};

	struct InitialRanges
	{
		ChannelInput *channels;
		InitialRange rotation;
		InitialRange speed;
	};

	static s32 compile_phase(CompiledCloud &out
		, InitialRanges &ranges
		, Array<ParticleChannel> &channels
		, ExpressionCompiler &expressions
		, Phase::Enum phase
		, const JsonObject &cloud
		, CompileOptions &opts
		)
	{
		TempAllocator4096 ta;
		ParticleCloud &pc = out.cloud;
		ParticleChannels &sim = out.channels;
		const bool has_lifetime = sim.age_index != UINT32_MAX && sim.lifetime_index != UINT32_MAX;
		Array<ParticleOperation> operations(ta);
		const u32 first_binding = array::size(expressions.bindings);
		const char *phase_name = phase == Phase::INIT ? "init" : "update";
		const JsonArray objects = RETURN_IF_ERROR(array_field(ta, cloud[phase_name]));
		bool seen[countof(OPERATIONS)] = {};
		ChannelInput *inputs = ranges.channels;
		for (u32 i = 0; i < array::size(objects); ++i) {
			JsonObject obj(ta);
			RETURN_IF_ERROR(sjson::parse_object(obj, objects[i]));
			const DynamicString name = RETURN_IF_ERROR(string_field(ta, obj["_type"]));
			u32 type = 0;
			while (type < countof(OPERATIONS) && name != OPERATIONS[type].name)
				++type;

			RETURN_IF_FALSE(PARTICLES_RESOURCE, type < countof(OPERATIONS)
				, opts, "Unknown particle operation '%s'", name.c_str()
				);
			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, (type < ParticleOperationType::ACCELERATION) == (phase == Phase::INIT)
				, opts, "'%s' cannot run in '%s'", name.c_str(), phase_name
				);
			const Operation &def = OPERATIONS[type];
			DynamicString custom(ta);
			const char *target;
			u32 index;
			if (def.group == Group::CHANNEL) {
				custom = RETURN_IF_ERROR(string_field(ta, obj["channel"]));
				for (u32 j = 0; j < Group::CHANNEL; ++j)
					RETURN_IF_FALSE(PARTICLES_RESOURCE, custom != inputs[j].name
						, opts
						, "Cannot initialize built-in channel '%s' as a custom channel"
						, inputs[j].name
						);
				target = custom.c_str();
				index = find_channel(channels, custom.to_string_id());
			} else {
				target = inputs[def.group].name;
				index = inputs[def.group].index;
			}

			RETURN_IF_FALSE(PARTICLES_RESOURCE, index != UINT32_MAX
				, opts, "'%s' requires a '%s' channel", def.name, target
				);
			if (type == ParticleOperationType::VELOCITY_RADIAL
				|| type == ParticleOperationType::VELOCITY_TANGENTIAL)
				RETURN_IF_FALSE(PARTICLES_RESOURCE, sim.position_index != UINT32_MAX
					, opts, "'%s' requires a 'position' channel", def.name
					);

			ParticleChannel &channel = channels[index];
			if (phase == Phase::INIT) {
				RETURN_IF_FALSE(PARTICLES_RESOURCE, !channel.initialized
					, opts, "Duplicate initializer for particle channel '%s'", target
					);
				channel.initialized = true;
			} else if (type != ParticleOperationType::ACCELERATION
				&& type != ParticleOperationType::EXPONENTIAL_DRAG) {
				RETURN_IF_FALSE(PARTICLES_RESOURCE, !seen[type]
					, opts, "Duplicate particle updater '%s'", def.name
					);
				seen[type] = true;
			}

			ParticleOperation b = {};
			expressions.base = b.first;
			b.begin = array::size(expressions.bindings);
			b.type = type;
			b.index = phase == Phase::INIT ? index : UINT32_MAX;

			if (def.group == Group::CHANNEL) {
				for (u32 k = 0; k < channel.components; ++k) {
					expressions.component(b.first[k], obj, "min_", AXIS[k]);
					expressions.component(b.second[k], obj, "max_", AXIS[k]);
					RETURN_IF_FALSE(PARTICLES_RESOURCE, b.first[k] <= b.second[k]
						, opts, "Invalid particle channel range"
						);
					if (channel.type == ParticleChannelType::INT32)
						RETURN_IF_FALSE(PARTICLES_RESOURCE
							, b.first[k] >= -2147483648.0f
							&& b.second[k] < 2147483648.0f
							&& floorf(b.first[k]) == b.first[k]
							&& floorf(b.second[k]) == b.second[k]
							, opts, "Invalid int32 channel range"
							);
				}
			} else if (type == ParticleOperationType::ORBIT) {
				ranges.rotation = { obj["rotation_min"], obj["rotation_max"] };
				ranges.speed = { obj["speed_min"], obj["speed_max"] };
				ENSURE_OR_RETURN(PARTICLES_RESOURCE
					, compile_keys(out.orbit_scale, CurveType::ORBIT, obj, opts) == 0
					, opts
					);
				RETURN_IF_FALSE(PARTICLES_RESOURCE
					, out.orbit_scale.constant || has_lifetime
					, opts, "Orbit speed animation requires 'age' and 'lifetime' channels"
					);
				out.orbit.scale = out.orbit_scale.values[0];
				out.orbit.interpolation = out.orbit_scale.constant
					? ParticleInterpolation::NONE
					: out.orbit_scale.interpolation;
				pc.flags |= ParticleCloudFlags::ORBIT;
				continue;
			} else if (type >= ParticleOperationType::SIZE_OVER_LIFETIME) {
				const u32 visual_index = type - ParticleOperationType::SIZE_OVER_LIFETIME;
				b.index = visual_index / 2;
				static const CurveType::Enum curve_types[] =
				{
					CurveType::SIZE, CurveType::TINT, CurveType::OPACITY
				};
				CE_STATIC_ASSERT(countof(curve_types) == countof(out.visuals));
				const CurveType::Enum curve_type = curve_types[b.index];
				CompiledVisual &visual = out.visuals[b.index];
				visual.desc.output = channel.scalar_index + (b.index == 2 ? 3 : 0);
				visual.desc.components = b.index == 1 ? 3 : 1;
				if ((visual_index & 1) == 0) {
					RETURN_IF_FALSE(PARTICLES_RESOURCE
						, has_lifetime
						, opts, "'%s' requires 'age' and 'lifetime' channels", def.name
						);
					ENSURE_OR_RETURN(PARTICLES_RESOURCE
						, compile_keys(visual.lifetime, curve_type, obj, opts) == 0
						, opts
						);
					if (type != ParticleOperationType::TINT_OVER_LIFETIME)
						inputs[def.group].range = { obj["min"], obj["max"] };
					continue;
				}

				RETURN_IF_FALSE(PARTICLES_RESOURCE, sim.velocity_index != UINT32_MAX
					, opts, "'%s' requires a 'velocity' channel", def.name
					);
				ENSURE_OR_RETURN(PARTICLES_RESOURCE
					, compile_keys(visual.speed, curve_type, obj, opts) == 0
					, opts
					);
				const u32 code_begin = array::size(expressions.code);
				expressions.read(b.first[0], obj["speed_min"]);
				expressions.read(b.first[1], obj["speed_max"], 1.0f);
				RETURN_IF_FALSE(PARTICLES_RESOURCE, b.first[0] >= 0.0f && b.first[0] < b.first[1]
					, opts, "Invalid speed range"
					);
				// Validate the range even for a flat curve, then omit unused bindings.
				if (visual.speed.constant && !expressions.failed && !sjson::has_error()) {
					array::resize(expressions.code, code_begin);
					array::resize(expressions.bindings, b.begin);
					if (array::empty(visual.speed.times))
						continue;
					b.first[0] = 0.0f;
					b.first[1] = 1.0f;
				}
			} else if (def.group == Group::ROTATION) {
				expressions.read(b.first[0], obj[def.first]);
				expressions.read(b.second[0], obj[def.second] ? obj[def.second] : obj[def.first]);
				RETURN_IF_FALSE(PARTICLES_RESOURCE, b.first[0] <= b.second[0]
					, opts, "Invalid rotation range"
					);
				inputs[Group::SPIN].range =
				{
					obj["angular_speed_min"], obj["angular_speed_max"]
				};
			} else if (type == ParticleOperationType::SPEED_LIMIT
				|| type == ParticleOperationType::EXPONENTIAL_DRAG) {
				const bool limit = type == ParticleOperationType::SPEED_LIMIT;
				expressions.read(b.first[0], obj[def.first], limit ? 1.0f : 0.0f);
				RETURN_IF_FALSE(PARTICLES_RESOURCE, b.first[0] >= 0.0f
					, opts, limit ? "Invalid maximum speed" : "Invalid particle drag coefficient"
					);
			} else {
				const bool disk = type == ParticleOperationType::POSITION_DISK;
				const bool cone = type == ParticleOperationType::VELOCITY_CONE;
				const bool tangent = type == ParticleOperationType::VELOCITY_TANGENTIAL;
				const bool range = type == ParticleOperationType::VELOCITY_LINEAR
					|| type == ParticleOperationType::POSITION_BOX;
				for (u32 j = 0; j < 3; ++j) {
					expressions.component(b.first[j]
						, obj
						, def.first
						, AXIS[j]
						, cone && j == 2 ? 1.0f : 0.0f
						);
					if (def.second == NULL)
						continue;

					expressions.component(b.second[j]
						, obj
						, def.second
						, AXIS[j]
						, j == 2 && (disk || tangent) ? 1.0f : 0.0f
						);
					RETURN_IF_FALSE(PARTICLES_RESOURCE, !range || b.first[j] <= b.second[j]
						, opts, "Invalid particle operation range"
						);
				}

				if (disk || cone || tangent) {
					const f32 *n = cone ? b.first : b.second;
					const f32 len2 = length_squared(Vector3{ n[0], n[1], n[2] });
					RETURN_IF_FALSE(PARTICLES_RESOURCE, len2 > 0.0f && isfinite(len2)
						, opts, "Invalid direction for '%s'", def.name
						);
				}

				if (disk || type == ParticleOperationType::POSITION_SPHERE) {
					f32 &outer = b.second[disk ? 3 : 0];
					expressions.read(b.first[3], obj["inner_radius"]);
					expressions.read(outer, obj["outer_radius"], 1.0f);
					RETURN_IF_FALSE(PARTICLES_RESOURCE, b.first[3] >= 0.0f && b.first[3] <= outer
						, opts, "Invalid particle radii"
						);
				} else if (cone || tangent || type == ParticleOperationType::VELOCITY_RADIAL) {
					if (cone) {
						expressions.read(b.first[3], obj["angle"], frad(30.0f));
						RETURN_IF_FALSE(PARTICLES_RESOURCE, b.first[3] >= 0.0f && b.first[3] <= PI
							, opts, "Invalid cone angle"
							);
					}

					f32 &low = tangent ? b.first[3] : b.second[0];
					f32 &high = b.second[tangent ? 3 : 1];
					expressions.read(low, obj["speed_min"], 1.0f);
					expressions.read(high, obj["speed_max"], 1.0f);
					RETURN_IF_FALSE(PARTICLES_RESOURCE, (!cone || low >= 0.0f) && low <= high
						, opts, "Invalid speed range"
						);
				}
			}

			if (expressions.failed || sjson::has_error())
				return -1;

			b.end = array::size(expressions.bindings);
			if (phase == Phase::UPDATE && type < ParticleOperationType::SIZE_OVER_LIFETIME
				&& b.begin != b.end)
				pc.flags |= ParticleCloudFlags::BOUND_MOTION;
			array::push_back(operations, b);
		}

		if (phase == Phase::INIT) {
			InitialRange &lifetime = inputs[Group::LIFETIME].range;
			lifetime = { cloud["lifetime_min"], cloud["lifetime_max"] };
			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, sim.lifetime_index == UINT32_MAX || (lifetime.min && lifetime.max)
				, opts, "A lifetime channel requires cloud lifetime_min and lifetime_max"
				);

			// A tint gradient writes RGB at birth, so only alpha needs initialization.
			const CompiledVisual &tint = out.visuals[1];
			const u32 color = tint.is_active()
				? ParticleOperationType::SET_OPACITY
				: ParticleOperationType::SET_COLOR;
			struct Initializer
			{
				Group::Enum group;
				u32 type;
			};
			const Initializer initializers[] =
			{
				{ Group::LIFETIME, ParticleOperationType::SET_LIFETIME         },
				{ Group::SPIN,     ParticleOperationType::SET_ANGULAR_VELOCITY },
				{ Group::SIZE,     ParticleOperationType::SET_SIZE             },
				{ Group::COLOR,    color                                       },
			};
			for (const Initializer &init : initializers) {
				const InitialRange &range = inputs[init.group].range;
				const bool spin = init.group == Group::SPIN;
				const u32 index = inputs[init.group].index;
				if (!spin && index == UINT32_MAX)
					continue;
				if (spin && !range.min && !range.max)
					continue;

				ParticleOperation op = {};
				op.type = init.type;
				op.index = index;
				op.begin = array::size(expressions.bindings);
				expressions.base = op.first;
				const u32 c = init.type == ParticleOperationType::SET_COLOR ? 3 : 0;
				for (u32 j = 0; j < c; ++j)
					op.first[j] = op.second[j] = array::empty(tint.lifetime.values)
						? 1.0f
						: tint.lifetime.values[j];
				expressions.read(op.first[c], range.min, spin ? 0.0f : 1.0f);
				expressions.read(op.second[c], range.max ? range.max : range.min, op.first[c]);
				op.end = array::size(expressions.bindings);
				if (expressions.failed || sjson::has_error())
					return -1;
				RETURN_IF_FALSE(PARTICLES_RESOURCE
					, init.group != Group::LIFETIME || op.first[c] > 0.0f
					, opts, "Particle lifetime must be positive"
					);
				RETURN_IF_FALSE(PARTICLES_RESOURCE
					, op.first[c] <= op.second[c]
					&& (spin || op.first[c] >= 0.0f)
					&& (init.group != Group::COLOR || op.second[c] <= 1.0f)
					, opts
					, "Invalid particle %s range"
					, init.group == Group::COLOR ? "opacity" : inputs[init.group].name
					);

				// Zero spin needs neither an operation nor an angular velocity channel.
				if (spin
					&& op.begin == op.end
					&& op.first[c] == 0.0f
					&& op.second[c] == 0.0f)
					continue;
				RETURN_IF_FALSE(PARTICLES_RESOURCE, index != UINT32_MAX
					, opts, "Missing '%s' channel for particle range", inputs[init.group].name
					);
				channels[index].initialized = true;
				array::push_back(operations, op);
			}

			if (pc.flags & ParticleCloudFlags::ORBIT) {
				ParticleOrbit &orbit = out.orbit;
				struct OrbitInput
				{
					InitialRange range;
					u32 *index;
					f32 *value;
					const char *name;
				};
				const OrbitInput orbit_inputs[] =
				{
					{ ranges.rotation, &orbit.rotation_index, &orbit.rotation, "rotation" },
					{ ranges.speed,    &orbit.speed_index,    &orbit.speed,    "speed"    },
				};
				for (const OrbitInput &input : orbit_inputs) {
					const InitialRange &range = input.range;
					ParticleOperation op = {};
					op.begin = array::size(expressions.bindings);
					expressions.base = op.first;
					expressions.read(op.first[0], range.min);
					expressions.read(op.second[0], range.max ? range.max : range.min, op.first[0]);
					op.end = array::size(expressions.bindings);
					if (expressions.failed || sjson::has_error())
						return -1;
					RETURN_IF_FALSE(PARTICLES_RESOURCE, op.first[0] <= op.second[0]
						, opts, "Invalid orbit %s range", input.name
						);
					if (op.begin == op.end && op.first[0] == op.second[0]) {
						*input.index = UINT32_MAX;
						*input.value = op.first[0];
						continue;
					}

					// Only varying inputs need a private scalar sampled at birth.
					*input.index = pc.scalar_count++;
					op.type = ParticleOperationType::ORBIT;
					op.index = array::size(channels);
					array::push_back(channels
						, { StringId32(), ParticleChannelType::FLOAT, *input.index, 1, true }
						);
					array::push_back(operations, op);
				}

				if (orbit.rotation_index == UINT32_MAX && orbit.speed_index == UINT32_MAX
					&& orbit.rotation == 0.0f && orbit.speed == 0.0f)
					pc.flags &= ~ParticleCloudFlags::ORBIT;
			}
		}

		// Object sets are unordered. Run operations in simulation order.
		std::sort(array::begin(operations), array::end(operations), operation_before);
		if (array::size(expressions.bindings) != first_binding)
			pc.flags |= phase == Phase::INIT
				? ParticleCloudFlags::BOUND_INIT
				: ParticleCloudFlags::BOUND_UPDATE;

		if (phase == Phase::INIT) {
			const bool bound = (pc.flags & ParticleCloudFlags::BOUND_INIT) != 0;
			Array<f32> &values = bound ? expressions.parameters : out.init_values;
			sim.init_values_offset = array::size(values) * sizeof(f32);
			for (u32 j = 0; j < array::size(operations); ++j) {
				const ParticleOperation &op = operations[j];
				ParticleChannel &channel = channels[op.index];
				const f32 zero[4] = {};
				if (!bound
					&& !samples_random(op.type, channel.type)
					&& memcmp(op.first, zero, sizeof(zero)) == 0
					&& memcmp(op.second, zero, sizeof(zero)) == 0) {
					channel.initialized = false;
					continue;
				}

				const bool alpha_only = op.type == ParticleOperationType::SET_OPACITY;
				u32 first = alpha_only ? 1 : channel.components;
				u32 second = first;
				switch (op.type) {
				case ParticleOperationType::POSITION_SPHERE: first = 4; second = 1; break;
				case ParticleOperationType::POSITION_DISK:
				case ParticleOperationType::VELOCITY_TANGENTIAL: first = second = 4; break;
				case ParticleOperationType::VELOCITY_CONE:   first = 4; second = 2; break;
				case ParticleOperationType::VELOCITY_RADIAL: second = 2; break;
				case ParticleOperationType::POSITION_POINT: second = 0; break;
				default:
					if (op.begin == op.end
						&& !memcmp(op.first, op.second, first * sizeof(f32)))
						second = 0;
					break;
				}

				const u32 output = channel.scalar_index + (alpha_only ? 3 : 0);
				const ParticleInitializer init =
				{
					output,
					(u8)op.type,
					(u8)(alpha_only ? ParticleChannelType::FLOAT : channel.type),
					(u8)(first + second),
					(u8)(second ? first : 0)
				};
				array::push_back(out.init, init);
				append_values(values, expressions, op, first, second);
			}
			return 0;
		}

		Array<f32> &motion = (pc.flags & ParticleCloudFlags::BOUND_MOTION)
			? expressions.parameters
			: out.motion;
		if (pc.flags & ParticleCloudFlags::BOUND_MOTION)
			sim.motion_offset = array::size(expressions.parameters) * sizeof(f32);
		for (u32 j = 0; j < array::size(operations); ++j) {
			const ParticleOperation &op = operations[j];
			if (op.type < ParticleOperationType::SIZE_OVER_LIFETIME) {
				const bool acceleration = op.type == ParticleOperationType::ACCELERATION;
				sim.num_forces += acceleration;
				sim.num_drags += op.type == ParticleOperationType::EXPONENTIAL_DRAG;
				if (op.type == ParticleOperationType::SPEED_LIMIT)
					pc.flags |= ParticleCloudFlags::LIMIT_SPEED;
				append_values(motion, expressions, op, acceleration ? 3 : 1, 0);
			} else {
				// Only speed ranges have expression operands among the visual operations.
				CompiledVisual &visual = out.visuals[op.index];
				visual.desc.bound = op.begin != op.end;
				if (visual.desc.bound)
					visual.desc.range_offset = array::size(expressions.parameters) * sizeof(f32);

				Array<f32> &range = visual.desc.bound ? expressions.parameters : visual.range;
				append_values(range, expressions, op, 2, 0);
			}
		}

		// A uniform tint on its own fits in the spawn color.
		CompiledVisual &tint = out.visuals[1];
		if (tint.lifetime.constant && array::empty(tint.speed.times))
			array::clear(tint.lifetime.times);

		// Reserve only the original components that a later update will read.
		const bool motion_changes = sim.num_forces
			|| sim.num_drags
			|| (pc.flags & ParticleCloudFlags::LIMIT_SPEED);
		for (CompiledVisual &visual : out.visuals) {
			ParticleVisualDesc &desc = visual.desc;
			if (!visual.is_active())
				continue;

			++sim.num_visuals;
			pc.flags |= ParticleCloudFlags::UPDATE_VISUALS;
			desc.lifetime_interpolation = visual.lifetime.interpolation;
			desc.speed_interpolation = visual.speed.interpolation;
			desc.base = desc.output;
			if (visual.lifetime.constant
				&& (visual.speed.constant || (!motion_changes && !desc.bound)))
				continue;

			++sim.num_dynamic_visuals;
			// Gradients supply RGB directly. Only size and opacity have birth samples.
			desc.base = desc.components == 3 ? UINT32_MAX : pc.scalar_count++;
			if (!array::empty(visual.lifetime.times))
				pc.flags |= ParticleCloudFlags::AGE_INPUT;
			if (!array::empty(visual.speed.times))
				pc.flags |= ParticleCloudFlags::SPEED_INPUT;
		}

		return 0;
	}

	static bool nonzero(const f32 v[3])
	{
		return v[0] != 0.0f || v[1] != 0.0f || v[2] != 0.0f;
	}

	static void mark_scalar(u64 *masks, u32 scalar)
	{
		masks[scalar / 64] |= 1ull << (scalar % 64);
	}

	static void write_stream(u32 &offset, CompileOptions &opts, const Array<f32> &stream)
	{
		if (array::empty(stream))
			return;

		opts.align(particles_resource::ALIGNMENT);
		offset = opts._output.position();
		opts.write(stream);
	}

	static void write_curve(CompileOptions &opts, const CompiledCurve &curve)
	{
		opts.write(array::size(curve.times));
		if (array::size(curve.times) > 2)
			opts.write(curve.times);
		opts.write(curve.values);
		if (curve.interpolation == ParticleInterpolation::MIXED)
			opts.write(curve.segments);
		opts.write(curve.tangents);
	}

	static void write_curve(u32 &offset, CompileOptions &opts, const CompiledCurve &curve)
	{
		if (array::empty(curve.times))
			return;

		opts.align(particles_resource::ALIGNMENT);
		offset = opts._output.position();
		write_curve(opts, curve);
	}

	static bool same_values(const Array<f32> &a, const Array<f32> &b)
	{
		if (array::size(a) != array::size(b))
			return false;

		return array::empty(a)
			|| memcmp(array::begin(a), array::begin(b), array::size(a) * sizeof(f32)) == 0;
	}

	static bool same_curve(const CompiledCurve &a, const CompiledCurve &b)
	{
		return a.interpolation == b.interpolation
			&& array::size(a.segments) == array::size(b.segments)
			&& same_values(a.times, b.times)
			&& same_values(a.values, b.values)
			&& same_values(a.tangents, b.tangents)
			&& std::equal(array::begin(a.segments)
			, array::end(a.segments)
			, array::begin(b.segments)
			);
	}

	static void write_cloud_data(CompileOptions &opts
		, const Vector<CompiledCloud> &clouds
		, const u32 *order
		, const Array<SubEmitter> &subs
		)
	{
		for (u32 i = 0; i < vector::size(clouds); ++i) {
			const ParticleCloud &cloud = clouds[order[i]].cloud;
			opts.write(cloud.material);
			opts.write(cloud.name);
			opts.write(cloud.flags);
			opts.write(cloud.capacity);
			opts.write(cloud.particles_per_group);
			opts.write(cloud.blocks_per_group);
			opts.write(cloud.num_blocks);
			opts.write(cloud.birth_inputs);
			opts.write(cloud.death_inputs);
			opts.write(cloud.num_mappings);
			opts.write(cloud.num_float_mappings);
			opts.write(cloud.render_stride);
			opts.write(cloud.mappings_offset);
			opts.write(cloud.rate_min);
			opts.write(cloud.rate_max);
			opts.write(cloud.emission_duration);
			opts.write(cloud.timeline_offset);
			opts.write(cloud.burst_counts_offset);
			opts.write(cloud.num_sub_emitters);
			opts.write(cloud.scalar_count);
		}

		for (u32 i = 0; i < vector::size(clouds); ++i)
			opts.write(clouds[order[i]].center);
		opts.align(8);

		for (u32 i = 0; i < vector::size(clouds); ++i) {
			const CompiledCloud &out = clouds[order[i]];
			const ParticleCloud &pc = out.cloud;
			if (pc.scalar_count) {
				const ParticleChannels &channels = out.channels;
				opts.write(channels.copy_mask);
				opts.write(channels.spawn_offset);
				opts.write(channels.init_values_offset);
				opts.write(channels.age_index);
				opts.write(channels.lifetime_index);
				opts.write(channels.position_index);
				opts.write(channels.velocity_index);
				opts.write(channels.rotation_index);
				opts.write(channels.angular_velocity_index);
				opts.write(channels.num_forces);
				opts.write(channels.num_drags);
				opts.write(channels.motion_offset);
				opts.write(channels.constant_lifetime);
				opts.write(channels.constant_spin);
				opts.write(channels.constant_axes);
				opts.write(channels.num_visuals);
				opts.write(channels.num_dynamic_visuals);
				for (f32 v : channels.constant_velocity)
					opts.write(v);
				opts.write(channels.orbit_offset);
			}

			// Animated outputs form the prefix traversed every frame.
			for (const CompiledVisual &visual : out.visuals)
				if (visual.desc.base != visual.desc.output && visual.is_active())
					write_visual(opts, visual.desc);
			for (const CompiledVisual &visual : out.visuals)
				if (visual.desc.base == visual.desc.output && visual.is_active())
					write_visual(opts, visual.desc);

			for (u32 j = 0; j < pc.num_sub_emitters; ++j) {
				const SubEmitter &sub = subs[out.first_link + j];
				opts.write((u16)clouds[sub.target].runtime_index);
				opts.write((u16)sub.event);
				opts.write(sub.inherit_velocity);
			}
		}
	}

	static bool mapping_index(u32 &index, const char *value, const char *const *names, u32 count)
	{
		index = 0;
		if (value == NULL)
			return true;

		if (sjson::type(value) != JsonValueType::STRING)
			return false;

		TempAllocator64 ta;
		const DynamicString name = string_field(ta, value);
		while (index < count && name != names[index])
			++index;

		return !sjson::has_error() && index < count;
	}

	s32 compile(ParticlesResource &header
		, Array<LevelParticleVariable> *overrides
		, const char *path
		, const char *variables
		, CompileOptions &opts
		)
	{
		Buffer buf = opts.read(path);
		TempAllocator4096 ta;
		JsonObject root(ta);
		RETURN_IF_ERROR(sjson::parse(root, buf));
		const JsonArray variables_json = RETURN_IF_ERROR(array_field(ta, root["variables"]));
		const JsonArray clouds_json = RETURN_IF_ERROR(array_field(ta, root["clouds"]));
		RETURN_IF_FALSE(PARTICLES_RESOURCE, array::size(clouds_json) > 0
			, opts, "Particles resource needs a cloud"
			);
		RETURN_IF_FALSE(PARTICLES_RESOURCE, array::size(clouds_json) <= MAX_CLOUDS
			, opts, "Too many particle clouds"
			);
		header = {};
		header.version = RESOURCE_HEADER(RESOURCE_VERSION_PARTICLES);
		RETURN_IF_FALSE(PARTICLES_RESOURCE
			, json_object::has(root, "lifetime") && json_object::has(root, "loop")
			, opts, "Particles lifetime and loop are required"
			);
		header.lifetime = RETURN_IF_ERROR(sjson::parse_float(root["lifetime"]));
		header.loop = sjson::parse_bool(root["loop"]) ? 1u : 0u;
		RETURN_IF_FALSE(PARTICLES_RESOURCE, header.lifetime > 0.0f && !sjson::has_error()
			, opts, "Invalid particles lifetime or loop"
			);
		header.num_clouds = array::size(clouds_json);
		header.num_variables = array::size(variables_json);
		Vector<CompiledCloud> clouds(ta);
		vector::reserve(clouds, header.num_clouds);
		Guid guids[MAX_CLOUDS];
		Array<SubEmitter> subs(ta);

		ExpressionCompiler expressions(ta, opts);
		Vector<DynamicString> names(ta);
		Array<u32> ids(ta);
		for (u32 i = 0; i < header.num_variables; ++i) {
			JsonObject v(ta);
			RETURN_IF_ERROR(sjson::parse_object(v, variables_json[i]));
			const DynamicString name = RETURN_IF_ERROR(string_field(ta, v["name"]));
			RETURN_IF_FALSE(PARTICLES_RESOURCE, !name.empty()
				, opts, "Particle variable name is empty"
				);
			const u32 id = name.to_string_id()._id;
			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, std::find(array::begin(ids), array::end(ids), id) == array::end(ids)
				, opts, "Duplicate particle variable '%s'", name.c_str()
				);
			const f32 value = RETURN_IF_ERROR(number(v["value"]));
			array::push_back(ids, id);
			vector::push_back(names, name);
			array::push_back(expressions.defaults, value);
		}

		// Check the placement's expressions with all overrides applied together.
		if (variables) {
			const JsonArray values = RETURN_IF_ERROR(array_field(ta, variables));
			const u32 first_override = array::size(*overrides);
			for (u32 i = 0; i < array::size(values); ++i) {
				JsonObject v(ta);
				RETURN_IF_ERROR(sjson::parse_object(v, values[i]));
				const DynamicString name = RETURN_IF_ERROR(string_field(ta, v["name"]));
				const auto it = std::find(vector::begin(names), vector::end(names), name);
				RETURN_IF_FALSE(PARTICLES_RESOURCE, it != vector::end(names)
					, opts, "Unknown particle variable '%s' in '%s'", name.c_str(), path
					);
				const u32 index = it - vector::begin(names);
				const StringId32 id(ids[index]);
				for (u32 j = first_override; j < array::size(*overrides); ++j)
					RETURN_IF_FALSE(PARTICLES_RESOURCE, (*overrides)[j].name != id
						, opts
						, "Duplicate override for particle variable '%s' in '%s'"
						, name.c_str()
						, path
						);
				const f32 value = RETURN_IF_ERROR(sjson::parse_float(v["value"]));
				expressions.defaults[index] = value;
				array::push_back(*overrides, { id, value });
			}
		}

		for (u32 i = 0; i < header.num_variables; ++i)
			array::push_back(expressions.names, names[i].c_str());

		AABB bounds;
		for (u32 i = 0; i < header.num_clouds; ++i) {
			JsonObject cloud(ta);
			RETURN_IF_ERROR(sjson::parse_object(cloud, clouds_json[i]));
			guids[i] = RETURN_IF_ERROR(cloud["_guid"]
				? sjson::parse_guid(cloud["_guid"])
				: GUID_ZERO);
			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, guids[i] == GUID_ZERO || std::find(guids, guids + i, guids[i]) == guids + i
				, opts, "Duplicate cloud GUID"
				);
			const DynamicString name = RETURN_IF_ERROR(string_field(ta, cloud["name"]));
			DynamicString material = RETURN_IF_ERROR(string_field(ta, cloud["material"]));
			const DynamicString space = RETURN_IF_ERROR(string_field(ta, cloud["space"]));
			RETURN_IF_FALSE(PARTICLES_RESOURCE, !name.empty() && !material.empty()
				, opts, "Cloud needs name and material"
				);
			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, space.empty() || space == "local" || space == "world"
				, opts, "Invalid cloud space"
				);
			vector::push_back(clouds, CompiledCloud(ta));
			CompiledCloud &out = clouds[i];
			ParticleCloud &pc = out.cloud;
			pc.name = name.to_string_id();
			for (u32 j = 0; j < i; ++j)
				RETURN_IF_FALSE(PARTICLES_RESOURCE, clouds[j].cloud.name != pc.name
					, opts, "Duplicate cloud name"
					);

			pc.material = StringId64(material.c_str());
			const f32 capacity = RETURN_IF_ERROR(number(cloud["capacity"]));
			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, capacity > 0.0f && capacity <= particles_resource::MAX_SLOTS
				&& floorf(capacity) == capacity
				, opts, "Invalid particle cloud capacity"
				);
			pc.capacity = (u32)capacity;
			pc.flags = space == "world" ? (u32)ParticleCloudFlags::WORLD_SPACE : 0u;
			if (json_object::has(cloud, "sort") && sjson::parse_bool(cloud["sort"]))
				pc.flags |= ParticleCloudFlags::SORT;

			pc.emission_duration = RETURN_IF_ERROR(number(cloud["emission_duration"]));
			RETURN_IF_FALSE(PARTICLES_RESOURCE, pc.emission_duration >= 0.0f
				, opts, "Invalid cloud emission duration"
				);
			ParticleChannels &sim = out.channels;
			AABB box;
			box.min = RETURN_IF_ERROR(cloud["bounds_min"]
				? sjson::parse_vector3(cloud["bounds_min"])
				: -VECTOR3_ONE);
			box.max = RETURN_IF_ERROR(cloud["bounds_max"]
				? sjson::parse_vector3(cloud["bounds_max"])
				: VECTOR3_ONE);
			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, box.min.x <= box.max.x && box.min.y <= box.max.y && box.min.z <= box.max.z
				, opts, "Invalid particle bounds"
				);
			out.center = aabb::center(box);
			bounds = i == 0 ? box : aabb::merge(bounds, box);

			u32 shader_inputs = UINT32_MAX;
			if (!overrides) {
				RETURN_IF_MISSING(PARTICLES_RESOURCE, "material", material.c_str(), opts);
				opts.add_requirement("material", material.c_str());
				material += ".material";
				Buffer source = opts.read(material.c_str());
				JsonObject mat(ta);
				RETURN_IF_ERROR(sjson::parse(mat, source));
				DynamicString shader(ta);
				RETURN_IF_ERROR(sjson::parse_string(shader, mat["shader"]));
				StringView shader_name;
				Vector<StringView> defines(ta);
				shader_compiler::parse_variant(shader_name, defines, shader.c_str());

				// Only the built-in shader has a fixed layout. Preserve custom shader mappings.
				if (shader_name == "particle") {
					DynamicString library(ta);
					if (mat["shader_library"]
						&& sjson::type(mat["shader_library"]) != JsonValueType::NIL) {
						RETURN_IF_ERROR(sjson::parse_string(library, mat["shader_library"]));
					}

					if (library.empty() || library == "core/shaders/default")
						shader_inputs = 0xffu; // i_data0: position and size, i_data1: color.
				}
				for (u32 j = 0; j < vector::size(defines); ++j) {
					const StringView &define = defines[j];
					if (define == "ROTATION")
						shader_inputs |= 1u << 11; // i_data2.w
					else if (define == "VELOCITY_ALIGNED" || define == "VELOCITY_STRETCH")
						shader_inputs |= 7u << 8; // i_data2.xyz
					else if (define == "NO_LIGHT")
						pc.flags |= ParticleCloudFlags::NO_LIGHT;
					else if (define == "NO_FOG")
						pc.flags |= ParticleCloudFlags::NO_FOG;
				}
			}

			Array<ParticleChannel> channels(ta);
			TempAllocator4096 channel_allocator;
			static const char *const types[] =
			{
				"float", "int32", "Vector2", "Vector3", "Vector4"
			};
			CE_STATIC_ASSERT(countof(types) == ParticleChannelType::COUNT);
			static const char *const registers[] =
			{
				"i_data0", "i_data1", "i_data2", "i_data3", "i_data4"
			};
			CE_STATIC_ASSERT(countof(registers) == particles_resource::MAX_REGISTERS);
			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, !cloud["render"] && !cloud["mappings"] && !cloud["behaviors"]
				, opts, "Move mappings into channels and split behaviors into init and update"
				);
			Mapping floats[particles_resource::MAX_MAPPINGS];
			Mapping integers[particles_resource::MAX_MAPPINGS];
			u32 num_integers = 0;
			u32 used = 0;
			const JsonArray channels_json = RETURN_IF_ERROR(array_field(channel_allocator
				, cloud["channels"]
				));
			for (u32 j = 0; j < array::size(channels_json); ++j) {
				JsonObject ch(channel_allocator);
				RETURN_IF_ERROR(sjson::parse_object(ch, channels_json[j]));
				const DynamicString ch_name = RETURN_IF_ERROR(string_field(channel_allocator
					, ch["name"]
					));
				const DynamicString ch_type = RETURN_IF_ERROR(string_field(channel_allocator
					, ch["type"]
					));
				u32 type = 0;
				while (type < countof(types) && ch_type != types[type])
					++type;

				RETURN_IF_FALSE(PARTICLES_RESOURCE, type < countof(types)
					, opts, "Invalid channel type '%s'", ch_type.c_str()
					);
				const StringId32 channel_name = ch_name.to_string_id();
				RETURN_IF_FALSE(PARTICLES_RESOURCE
					, !ch_name.empty() && find_channel(channels, channel_name) == UINT32_MAX
					, opts, "Duplicate or empty particle channel '%s'", ch_name.c_str()
					);
				RETURN_IF_FALSE(PARTICLES_RESOURCE, !ch["initial_min_x"] && !ch["initial_max_x"]
					, opts, "Move initial values for '%s' into 'init'", ch_name.c_str()
					);
				const ParticleChannel c =
				{
					channel_name, type, pc.scalar_count, max(1u, type), false
				};
				pc.scalar_count += c.components;
				array::push_back(channels, c);

				RETURN_IF_FALSE(PARTICLES_RESOURCE, !ch["render"]
					, opts, "Rename 'render' to 'mappings' on channel '%s'", ch_name.c_str()
					);
				const JsonArray mappings = RETURN_IF_ERROR(array_field(channel_allocator
					, ch["mappings"]
					));
				for (u32 k = 0; k < array::size(mappings); ++k) {
					JsonObject ro(channel_allocator);
					RETURN_IF_ERROR(sjson::parse_object(ro, mappings[k]));
					u32 component, reg, lane;
					RETURN_IF_FALSE(PARTICLES_RESOURCE
						, !ro["channel"]
						&& mapping_index(component, ro["component"], AXIS, c.components)
						&& mapping_index(reg, ro["register"], registers, countof(registers))
						&& mapping_index(lane, ro["lane"], AXIS, countof(AXIS))
						, opts, "Invalid mapping for '%s'", ch_name.c_str()
						);
					const u32 dst = reg * 4 + lane;
					RETURN_IF_FALSE(PARTICLES_RESOURCE, !(used & (1u << dst))
						, opts, "Duplicate mapping"
						);
					used |= 1u << dst;
					if (!(shader_inputs & (1u << dst)))
						continue;

					pc.render_stride = max(pc.render_stride, (u8)((reg + 1) * 16u));
					const Mapping map = { c.scalar_index + component, dst };
					if (c.type == ParticleChannelType::INT32)
						integers[num_integers++] = map;
					else
						floats[pc.num_float_mappings++] = map;
				}
			}

			const u32 missing = shader_inputs & ~used;
			if (shader_inputs != UINT32_MAX && missing) {
				for (u32 j = 0; j < particles_resource::MAX_MAPPINGS; ++j) {
					RETURN_IF_FALSE(PARTICLES_RESOURCE, !(missing & (1u << j))
						, opts, "Cloud '%s' needs a mapping for %s.%s"
						, name.c_str(), registers[j / 4], AXIS[j % 4]
						);
				}
			}

			// Resolve simulation inputs once, independently of declaration order.
			ChannelInput inputs[] =
			{
				{ "age",              ParticleChannelType::FLOAT,   &sim.age_index              },
				{ "lifetime",         ParticleChannelType::FLOAT,   &sim.lifetime_index         },
				{ "position",         ParticleChannelType::VECTOR3, &sim.position_index         },
				{ "velocity",         ParticleChannelType::VECTOR3, &sim.velocity_index         },
				{ "size",             ParticleChannelType::FLOAT,   NULL                        },
				{ "color",            ParticleChannelType::VECTOR4, NULL                        },
				{ "rotation",         ParticleChannelType::FLOAT,   &sim.rotation_index         },
				{ "angular_velocity", ParticleChannelType::FLOAT,   &sim.angular_velocity_index },
			};
			CE_STATIC_ASSERT(countof(inputs) == Group::CHANNEL);
			for (ChannelInput &input : inputs) {
				const u32 index = find_channel(channels, StringId32(input.name));
				input.index = index;
				if (input.scalar)
					*input.scalar = index == UINT32_MAX ? UINT32_MAX : channels[index].scalar_index;
				if (index == UINT32_MAX)
					continue;

				const ParticleChannel &channel = channels[index];
				RETURN_IF_FALSE(PARTICLES_RESOURCE, channel.type == input.type
					, opts
					, "Particle channel '%s' must have type '%s'"
					, input.name
					, types[input.type]
					);
			}

			InitialRanges ranges = { inputs, {}, {} };
			ENSURE_OR_RETURN(PARTICLES_RESOURCE
				, compile_phase(out, ranges, channels, expressions, Phase::UPDATE, cloud, opts) == 0
				, opts
				);
			ENSURE_OR_RETURN(PARTICLES_RESOURCE
				, compile_phase(out, ranges, channels, expressions, Phase::INIT, cloud, opts) == 0
				, opts
				);

			// Only clear inputs that no initializer writes.
			for (u32 j = 0; j < array::size(channels); ++j) {
				if (channels[j].initialized)
					continue;
				for (u32 c = 0; c < channels[j].components; ++c)
					array::push_back(out.zero_scalars, channels[j].scalar_index + c);
			}

			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, !(pc.flags & ParticleCloudFlags::SORT) || sim.position_index != UINT32_MAX
				, opts, "Particle sorting requires a 'position' channel"
				);

			out.first_link = array::size(subs);
			const JsonArray emitters_json = RETURN_IF_ERROR(array_field(ta, cloud["emitters"]));
			bool has_rate = false;
			struct Burst
			{
				f32 time;
				const char *count;

				static bool by_time(const Burst &a, const Burst &b)
				{
					return a.time < b.time;
				}
			};

			Array<Burst> bursts(ta);
			for (u32 j = 0; j < array::size(emitters_json); ++j) {
				JsonObject emitter(ta);
				RETURN_IF_ERROR(sjson::parse_object(emitter, emitters_json[j]));
				const DynamicString type = RETURN_IF_ERROR(string_field(ta, emitter["_type"]));
				if (type == "particle_emission_rate") {
					RETURN_IF_FALSE(PARTICLES_RESOURCE, !has_rate
						, opts, "Cloud has more than one rate emitter"
						);
					RETURN_IF_FALSE(PARTICLES_RESOURCE, emitter["min"] && emitter["max"]
						, opts, "Rate emitter requires min and max"
						);
					expressions.read_at(pc.rate_min
						, emitter["min"]
						, ParticleBindingTarget::RATE_MIN
						, i
						);
					expressions.read_at(pc.rate_max
						, emitter["max"]
						, ParticleBindingTarget::RATE_MAX
						, i
						);
					RETURN_IF_FALSE(PARTICLES_RESOURCE
						, !expressions.failed && pc.rate_min >= 0.0f
						&& pc.rate_min <= pc.rate_max && !sjson::has_error()
						, opts, "Invalid particle emission rate range"
						);
					ENSURE_OR_RETURN(PARTICLES_RESOURCE
						, compile_keys(out.rate_scale, CurveType::RATE, emitter, opts) == 0
						, opts
						);
					has_rate = true;
				} else if (type == "particle_emission_sub") {
					RETURN_IF_FALSE(PARTICLES_RESOURCE, json_object::has(emitter, "target_cloud")
						, opts, "Sub-emitter target is missing"
						);
					const Guid target = RETURN_IF_ERROR(sjson::parse_guid(emitter["target_cloud"]));
					RETURN_IF_FALSE(PARTICLES_RESOURCE, target != GUID_ZERO
						, opts, "Sub-emitter target is missing"
						);
					const DynamicString event = RETURN_IF_ERROR(string_field(ta, emitter["event"]));
					RETURN_IF_FALSE(PARTICLES_RESOURCE, event == "birth" || event == "death"
						, opts, "Invalid sub-emitter event"
						);
					const ParticleEvent::Enum trigger = event == "birth"
						? ParticleEvent::BIRTH
						: ParticleEvent::DEATH;
					array::push_back(subs
						, { target, emitter["inherit_velocity"], 0, trigger, 0.0f }
						);
					++pc.num_sub_emitters;
					if (trigger == ParticleEvent::DEATH) {
						RETURN_IF_FALSE(PARTICLES_RESOURCE
							, sim.age_index != UINT32_MAX && sim.lifetime_index != UINT32_MAX
							, opts, "Death events require 'age' and 'lifetime' channels"
							);
						pc.flags |= ParticleCloudFlags::DEATH_EVENTS;
					}
				} else {
					RETURN_IF_FALSE(PARTICLES_RESOURCE, type == "particle_emission_burst"
						, opts, "Unknown particle emitter '%s'", type.c_str()
						);
					const f32 time = RETURN_IF_ERROR(number(emitter["time"]));
					RETURN_IF_FALSE(PARTICLES_RESOURCE, time >= 0.0f && emitter["count"]
						, opts, "Invalid particle burst"
						);
					array::push_back(bursts, { time, emitter["count"] });
				}
			}

			std::stable_sort(array::begin(bursts), array::end(bursts), Burst::by_time);

			for (u32 j = 0; j < array::size(bursts); ++j) {
				f32 count;
				const u32 offset = (array::size(expressions.parameters) + j) * sizeof(f32);
				const bool bound = expressions.read_at(count
					, bursts[j].count
					, ParticleBindingTarget::TABLE
					, offset
					);
				if (bound)
					pc.flags |= ParticleCloudFlags::BOUND_BURSTS;
				RETURN_IF_FALSE(PARTICLES_RESOURCE
					, !expressions.failed && !sjson::has_error() && count >= (bound ? 0.0f : 1.0f)
					, opts, "Invalid particle burst count"
					);
				array::push_back(out.burst_times, bursts[j].time);
				array::push_back(out.burst_counts, floorf(count));
			}

			if (pc.flags & ParticleCloudFlags::BOUND_BURSTS) {
				pc.burst_counts_offset = array::size(expressions.parameters) * sizeof(f32);
				array::push(expressions.parameters
					, array::begin(out.burst_counts)
					, array::size(out.burst_counts)
					);
				array::clear(out.burst_counts);
			}

			pc.num_mappings = (u8)(pc.num_float_mappings + num_integers);
			array::push(out.mappings, floats, pc.num_float_mappings);
			array::push(out.mappings, integers, num_integers);
		}

		// Resolve forward references before classifying root and triggered clouds.
		for (u32 i = 0; i < header.num_clouds; ++i) {
			const CompiledCloud &out = clouds[i];
			for (u32 j = 0; j < out.cloud.num_sub_emitters; ++j) {
				SubEmitter &sub = subs[out.first_link + j];
				const u32 index = std::find(guids, guids + header.num_clouds, sub.guid) - guids;
				RETURN_IF_FALSE(PARTICLES_RESOURCE, index < header.num_clouds && index != i
					, opts, "Sub-emitter target must be a different cloud in the same resource"
					);
				sub.target = (u16)index;
				++clouds[index].incoming;
			}
		}

		u32 ready[MAX_CLOUDS];
		for (u32 i = 0; i < header.num_clouds; ++i) {
			CompiledCloud &out = clouds[i];
			ParticleCloud &pc = out.cloud;
			if (out.incoming != 0) {
				RETURN_IF_FALSE(PARTICLES_RESOURCE, pc.emission_duration > 0.0f
					, opts, "A sub-emitter target needs a positive emission duration"
					);
				pc.flags |= ParticleCloudFlags::TRIGGERED;
			} else {
				ready[header.num_roots++] = i;
			}

			const f32 last_burst = array::empty(out.burst_times) ? 0.0f : array::back(out.burst_times);
			RETURN_IF_FALSE(PARTICLES_RESOURCE
				, out.incoming ? last_burst <= pc.emission_duration : last_burst < header.lifetime
				, opts, "Burst occurs outside its emission period"
				);
			if (out.channels.age_index != UINT32_MAX && out.channels.lifetime_index != UINT32_MAX)
				pc.flags |= ParticleCloudFlags::EXPIRES;
			if (pc.num_sub_emitters)
				pc.flags |= ParticleCloudFlags::SOURCE;

			out.orbit.frame_index = UINT32_MAX;
			if ((pc.flags & ParticleCloudFlags::ORBIT)
				&& (pc.flags & (ParticleCloudFlags::WORLD_SPACE | ParticleCloudFlags::TRIGGERED))) {
				out.orbit.frame_index = pc.scalar_count;
				pc.scalar_count += (pc.flags & ParticleCloudFlags::WORLD_SPACE) ? 6 : 3;
			}

			// Whole lanes keep each array aligned. Death events need one extra byte per particle.
			const u32 step = particles_resource::BLOCK_ALIGNMENT / sizeof(f32);
			const u32 block_size = particles_resource::BLOCK_SIZE;
			const u32 death_bytes = (pc.flags & ParticleCloudFlags::DEATH_EVENTS) ? 1 : 0;
			const u64 bytes_per_particle = (u64)pc.scalar_count * sizeof(f32) + death_bytes;
			const u32 particles = bytes_per_particle
				? (u32)(block_size / bytes_per_particle) / step * step
				: step;
			pc.particles_per_group = max(particles, step);
			const u32 stride = pc.particles_per_group;
			const u64 groups = ((u64)pc.capacity + stride - 1) / stride;
			const u32 blocks_per_group = particles_resource::blocks_per_group(pc);
			const u64 blocks = groups * blocks_per_group;
			RETURN_IF_FALSE(PARTICLES_RESOURCE, blocks <= particles_resource::MAX_BLOCKS
				, opts, "Particle cloud storage exceeds 64 MiB"
				);
			pc.blocks_per_group = (u16)blocks_per_group;
			pc.num_blocks = (u16)blocks;

			// Store counts so byte sizes use the runtime's pointer width.
			if (!(pc.flags & ParticleCloudFlags::TRIGGERED)) {
				header.total_capacity += pc.capacity;
				header.num_root_blocks += pc.num_blocks;
				header.root_aux_bytes += particles_resource::auxiliary_size(pc);
				if (pc.num_sub_emitters != 0)
					++header.num_root_sources;
			}
		}

		RETURN_IF_FALSE(PARTICLES_RESOURCE
			, header.total_capacity <= particles_resource::MAX_SLOTS
			&& header.num_root_blocks <= particles_resource::MAX_BLOCKS
			, opts, "Particle roots exceed the storage or slot limit"
			);

		// Consume incoming edge counts in topological order, roots first.
		u32 num_ready = header.num_roots;
		for (u32 i = 0; i < num_ready; ++i) {
			CompiledCloud &source = clouds[ready[i]];
			source.runtime_index = i;
			for (u32 j = 0; j < source.cloud.num_sub_emitters; ++j) {
				const u32 target = subs[source.first_link + j].target;
				if (--clouds[target].incoming == 0)
					ready[num_ready++] = target;
			}
		}

		RETURN_IF_FALSE(PARTICLES_RESOURCE, num_ready == header.num_clouds
			, opts, "Sub-emitter cloud references form a cycle"
			);

		// Resolve links in place. Bindings use the same order as write_cloud_data().
		for (u32 i = 0; i < num_ready; ++i) {
			CompiledCloud &out = clouds[ready[i]];
			ParticleCloud &pc = out.cloud;
			for (u32 j = 0; j < pc.num_sub_emitters; ++j) {
				SubEmitter &sub = subs[out.first_link + j];
				f32 &inherit = sub.inherit_velocity;
				const bool bound = expressions.read_at(inherit
					, sub.expression
					, ParticleBindingTarget::INHERIT_VELOCITY
					, header.num_sub_emitters
					, 1.0f
					);
				RETURN_IF_FALSE(PARTICLES_RESOURCE
					, !expressions.failed
					&& inherit >= 0.0f
					&& inherit <= 1.0f
					&& !sjson::has_error()
					, opts, "Invalid sub-emitter velocity inheritance"
					);
				++header.num_sub_emitters;

				const ParticleChannels &target = clouds[sub.target].channels;
				u8 &inputs = sub.event == ParticleEvent::BIRTH ? pc.birth_inputs : pc.death_inputs;
				if (target.position_index != UINT32_MAX) {
					RETURN_IF_FALSE(PARTICLES_RESOURCE, out.channels.position_index != UINT32_MAX
						, opts, "Sub-emitter position requires a 'position' channel on the source"
						);
					inputs |= ParticleEventInput::POSITION;
				}

				if (target.velocity_index != UINT32_MAX && (bound || inherit != 0.0f)) {
					RETURN_IF_FALSE(PARTICLES_RESOURCE, out.channels.velocity_index != UINT32_MAX
						, opts
						, "Sub-emitter velocity inheritance requires a 'velocity' channel "
						"on the source"
						);
					inputs |= ParticleEventInput::VELOCITY;
				}
			}

			if (overrides)
				continue;
			header.num_visuals += out.channels.num_visuals;

			// Determine which channels need simulation and which must move with survivors.
			ParticleChannels &sim = out.channels;
			const bool bound_init = (pc.flags & ParticleCloudFlags::BOUND_INIT) != 0;
			const bool bound_update = (pc.flags & ParticleCloudFlags::BOUND_MOTION) != 0;
			const f32 *values = bound_init
				? array::begin(expressions.parameters) + sim.init_values_offset / sizeof(f32)
				: array::begin(out.init_values);
			const f32 *motion = bound_update
				? array::begin(expressions.parameters) + sim.motion_offset / sizeof(f32)
				: array::begin(out.motion);

			// Displaced survivors already have the right value in uniform channels.
			const bool expires = (pc.flags & ParticleCloudFlags::EXPIRES) != 0;
			u64 *masks = &sim.copy_mask;
			if (expires) {
				const u32 words = (pc.scalar_count + 63) / 64;
				if (words > 1) {
					array::resize(out.copy_masks, words);
					masks = array::begin(out.copy_masks);
					memset(masks, 0, words * sizeof(u64));
				}

				mark_scalar(masks, sim.age_index);
				for (u32 j = out.orbit.frame_index; j < pc.scalar_count; ++j)
					mark_scalar(masks, j);
			}

			bool velocity = false;
			bool spin = false;
			sim.constant_axes = (pc.flags & ParticleCloudFlags::TRIGGERED) ? 0 : 7;
			for (u32 j = 0; j < array::size(out.init); ++j) {
				const ParticleInitializer &op = out.init[j];
				const f32 *first = values;
				const f32 *second = values + op.second;
				values += op.num_values;
				if (op.type == ParticleOperationType::SET_LIFETIME
					&& !bound_init
					&& first[0] == second[0])
					sim.constant_lifetime = first[0];
				if (op.type == ParticleOperationType::SET_ANGULAR_VELOCITY) {
					spin = bound_init || first[0] != 0.0f || second[0] != 0.0f;
					if (!bound_init && first[0] == second[0])
						sim.constant_spin = first[0];
				}

				if (op.type == ParticleOperationType::VELOCITY_LINEAR) {
					velocity |= bound_init || nonzero(first) || nonzero(second);
					for (u32 c = 0; c < 3; ++c) {
						if (bound_init || first[c] != second[c])
							sim.constant_axes &= ~(1u << c);
						sim.constant_velocity[c] = first[c];
					}
				}

				if (op.type == ParticleOperationType::VELOCITY_TANGENTIAL) {
					velocity |= bound_init || first[3] != 0.0f || second[3] != 0.0f;
					sim.constant_axes = 0;
				}

				if (op.type == ParticleOperationType::VELOCITY_CONE
					|| op.type == ParticleOperationType::VELOCITY_RADIAL) {
					velocity |= bound_init || second[0] != 0.0f || second[1] != 0.0f;
					sim.constant_axes = 0;
				}

				if (!expires || (!bound_init && op.type == ParticleOperationType::POSITION_POINT))
					continue;

				const bool varies = bound_init || samples_random(op.type, op.channel_type);
				for (u32 c = 0; c < max(1u, (u32)op.channel_type); ++c)
					if (varies || first[c] != second[c])
						mark_scalar(masks, op.index + c);
			}

			// Each birth can have a different world transform.
			if (velocity && (pc.flags & ParticleCloudFlags::WORLD_SPACE))
				sim.constant_axes = 0;

			bool changes_velocity = false;
			u32 flags = pc.flags;
			for (u32 j = 0; j < sim.num_forces; ++j) {
				const f32 *force = motion + 3*j;
				const bool active = bound_update || nonzero(force);
				velocity |= active;
				changes_velocity |= active;
				for (u32 c = 0; c < 3; ++c)
					if (bound_update || force[c] != 0.0f)
						sim.constant_axes &= ~(1u << c);
			}

			for (u32 j = 0; j < sim.num_drags; ++j) {
				if (bound_update || motion[3*sim.num_forces + j] != 0.0f) {
					changes_velocity = true;
					sim.constant_axes = 0;
				}
			}

			if (flags & ParticleCloudFlags::LIMIT_SPEED) {
				changes_velocity = true;
				sim.constant_axes = 0;
			}

			if (sim.num_dynamic_visuals == 0)
				flags |= ParticleCloudFlags::FIXED_VISUALS;

			const bool orbit = (pc.flags & ParticleCloudFlags::ORBIT) != 0;
			if (orbit) {
				// A declared but unused velocity channel can stay untouched during orbit.
				out.orbit.has_velocity = sim.velocity_index != UINT32_MAX
					&& (velocity || (flags & ParticleCloudFlags::TRIGGERED));
				sim.constant_axes = out.orbit.has_velocity ? 0 : 7;
			}

			const bool move = orbit
				|| (velocity
				&& sim.position_index != UINT32_MAX
				&& sim.velocity_index != UINT32_MAX);
			spin &= sim.rotation_index != UINT32_MAX;
			if (!move)
				flags |= ParticleCloudFlags::FIXED_POSITION;
			if (!spin)
				flags |= ParticleCloudFlags::FIXED_ROTATION;
			if (move || spin || changes_velocity || sim.age_index != UINT32_MAX
				|| sim.num_dynamic_visuals)
				flags |= ParticleCloudFlags::SIMULATE;
			pc.flags = flags;

			if (!expires)
				continue;

			const u32 transform_flags = ParticleCloudFlags::WORLD_SPACE
				| ParticleCloudFlags::TRIGGERED
				| ParticleCloudFlags::ORBIT;
			const bool transform = (pc.flags & transform_flags) != 0;
			for (u32 c = 0; c < 3; ++c) {
				const bool fixed = (sim.constant_axes & (1u << c)) != 0;
				if (sim.velocity_index != UINT32_MAX && !fixed)
					mark_scalar(masks, sim.velocity_index + c);
				if (sim.position_index != UINT32_MAX
					&& (transform || !fixed || sim.constant_velocity[c] != 0.0f))
					mark_scalar(masks, sim.position_index + c);
			}

			if (!(pc.flags & ParticleCloudFlags::FIXED_ROTATION))
				mark_scalar(masks, sim.rotation_index);

			for (const CompiledVisual &visual : out.visuals) {
				const ParticleVisualDesc &op = visual.desc;
				if (!visual.is_active())
					continue;
				for (u32 c = 0; c < op.components; ++c) {
					const u32 output = op.output + c;
					if (op.components == 1
						&& op.base != op.output
						&& (masks[output / 64] & (1ull << (output % 64))))
						mark_scalar(masks, op.base + c);
					if (!visual.lifetime.constant || !visual.speed.constant)
						mark_scalar(masks, output);
				}
			}
		}

		if (overrides)
			return 0;

		// All clouds, including sub-emitters, share one effect-local culling volume.
		header.obb.tm = from_translation(aabb::center(bounds));
		header.obb.half_extents = (bounds.max - bounds.min) * 0.5f;
		header.sphere = aabb::to_sphere(bounds);

		// Reserve the setup records, then fill in the offsets once the streams are laid out.
		header.parameter_bytes = array::size(expressions.parameters) * sizeof(f32);
		header.num_bindings = array::size(expressions.bindings);
		write_header(opts, header);
		const u8 empty[sizeof(ParticleBinding)] = {};
		for (u32 i = 0; i < header.num_bindings; ++i)
			opts.write(empty, sizeof(ParticleBinding));
		header.parameters_offset = opts._output.position();
		opts.write(expressions.parameters);
		opts.write(expressions.defaults);
		opts.align(particles_resource::ALIGNMENT);
		header.clouds_offset = opts._output.position();
		write_cloud_data(opts, clouds, ready, subs);

		u32 code_offset = 0;
		if (!array::empty(expressions.code)) {
			opts.align(particles_resource::ALIGNMENT);
			code_offset = opts._output.position();
			opts.write(expressions.code);
		}

		// Follow the runtime traversal of roots, then child templates, in each pass.
		for (u32 i = 0; i < header.num_clouds; ++i) {
			CompiledCloud &out = clouds[ready[i]];
			const bool scale = !array::empty(out.rate_scale.times);
			if (scale || !array::empty(out.burst_times)) {
				opts.align(particles_resource::ALIGNMENT);
				out.cloud.timeline_offset = opts._output.position();
				opts.write(array::size(out.burst_times));
				const u8 mode = scale ? out.rate_scale.interpolation : ParticleInterpolation::NONE;
				opts.write(mode);
				opts.write((u8)0);
				opts.write((u16)0);
				opts.write(out.burst_times);
				if (scale)
					write_curve(opts, out.rate_scale);
			}

			write_stream(out.cloud.burst_counts_offset, opts, out.burst_counts);
		}

		for (u32 i = 0; i < header.num_clouds; ++i) {
			CompiledCloud &out = clouds[ready[i]];
			if (!out.cloud.scalar_count)
				continue;

			opts.align(particles_resource::ALIGNMENT);
			out.channels.spawn_offset = opts._output.position();
			opts.write(array::size(out.zero_scalars));
			opts.write(array::size(out.init));
			opts.write((out.cloud.flags & ParticleCloudFlags::BOUND_INIT)
				? 0u
				: particles_resource::draws_per_birth(array::begin(out.init)
				, array::size(out.init)
				, array::begin(out.init_values)
				)
				);
			opts.write(out.zero_scalars);
			for (u32 j = 0; j < array::size(out.init); ++j) {
				const ParticleInitializer &op = out.init[j];
				opts.write(op.index);
				opts.write(op.type);
				opts.write(op.channel_type);
				opts.write(op.num_values);
				opts.write(op.second);
			}

			if (!array::empty(out.init_values)) {
				out.channels.init_values_offset = opts._output.position();
				opts.write(out.init_values);
			}
		}

		for (u32 i = 0; i < header.num_clouds; ++i) {
			CompiledCloud &out = clouds[ready[i]];
			write_stream(out.channels.motion_offset, opts, out.motion);
			if (out.cloud.flags & ParticleCloudFlags::ORBIT) {
				opts.align(particles_resource::ALIGNMENT);
				out.channels.orbit_offset = opts._output.position();
				opts.write(out.orbit.rotation_index);
				opts.write(out.orbit.speed_index);
				opts.write(out.orbit.frame_index);
				opts.write(out.orbit.rotation);
				opts.write(out.orbit.speed);
				opts.write(out.orbit.scale);
				opts.write((u8)out.orbit.interpolation);
				opts.write(out.orbit.has_velocity);
				opts.write((u16)0);
				if (out.orbit.interpolation != ParticleInterpolation::NONE)
					write_curve(opts, out.orbit_scale);
			}

			for (CompiledVisual &visual : out.visuals) {
				ParticleVisualDesc &desc = visual.desc;
				if (!visual.is_active())
					continue;
				// Size and opacity often have the same scalar envelope.
				const CompiledVisual &size = out.visuals[0];
				const bool opacity = &visual == &out.visuals[2];
				if (opacity && !desc.bound && same_values(size.range, visual.range))
					desc.range_offset = size.desc.range_offset;
				else
					write_stream(desc.range_offset, opts, visual.range);
				if (opacity && same_curve(size.lifetime, visual.lifetime))
					desc.lifetime_offset = size.desc.lifetime_offset;
				else
					write_curve(desc.lifetime_offset, opts, visual.lifetime);
				if (opacity && same_curve(size.speed, visual.speed))
					desc.speed_offset = size.desc.speed_offset;
				else
					write_curve(desc.speed_offset, opts, visual.speed);
			}

			if (!array::empty(out.copy_masks)) {
				opts.align(particles_resource::ALIGNMENT);
				out.channels.copy_mask = opts._output.position();
				opts.write(out.copy_masks);
			}
		}

		for (u32 i = 0; i < header.num_clouds; ++i) {
			CompiledCloud &out = clouds[ready[i]];
			if (!out.cloud.num_mappings)
				continue;
			opts.align(particles_resource::ALIGNMENT);
			out.cloud.mappings_offset = opts._output.position();
			for (u32 j = 0; j < out.cloud.num_mappings; ++j) {
				const Mapping &map = out.mappings[j];
				const u32 offset = map.scalar * out.cloud.particles_per_group * sizeof(f32);
				opts.write(offset | map.lane);
			}
		}

		if (header.num_variables) {
			opts.align(particles_resource::ALIGNMENT);
			header.variable_names_offset = opts._output.position();
			opts.write(ids);
		}

		const u32 end = opts._output.position();
		opts._output.seek(0);
		write_header(opts, header);
		for (u32 i = 0; i < header.num_bindings; ++i) {
			const ParticleBinding &binding = expressions.bindings[i];
			opts.write((u32)binding.target);
			const bool rate = binding.target == ParticleBindingTarget::RATE_MIN
				|| binding.target == ParticleBindingTarget::RATE_MAX;
			opts.write(rate ? clouds[binding.offset].runtime_index : binding.offset);
			opts.write((u32)(code_offset + binding.bytecode_offset * sizeof(u32)));
		}

		opts._output.seek(header.clouds_offset);
		write_cloud_data(opts, clouds, ready, subs);
		opts._output.seek(end);
		return 0;
	}

	s32 compile(CompileOptions &opts)
	{
		ParticlesResource header;
		return compile(header, NULL, opts.source_path(), NULL, opts);
	}
#endif // CROWN_CAN_COMPILE

} // namespace particles_resource_internal

} // namespace crown
