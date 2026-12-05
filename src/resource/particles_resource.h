/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "config.h"
#include "core/containers/types.h"
#include "core/math/types.h"
#include "core/strings/string_id.h"
#include "resource/types.h"

namespace crown
{
struct ParticleChannelType
{
	enum Enum : u32
	{
		FLOAT,
		INT32,
		VECTOR2,
		VECTOR3,
		VECTOR4,
		COUNT
	};
};

struct ParticleOperationType
{
	// Execution order is fixed. Visual operations are paired by lifetime and speed.
	enum Enum : u32
	{
		INIT_CHANNEL,
		POSITION_POINT,
		POSITION_SEGMENT,
		POSITION_BOX,
		POSITION_SPHERE,
		POSITION_DISK,
		VELOCITY_LINEAR,
		VELOCITY_CONE,
		VELOCITY_RADIAL,
		VELOCITY_TANGENTIAL,
		SET_ROTATION,
		ACCELERATION,
		EXPONENTIAL_DRAG,
		SPEED_LIMIT,
		ORBIT,
		SIZE_OVER_LIFETIME,
		SIZE_BY_SPEED,
		TINT_OVER_LIFETIME,
		TINT_BY_SPEED,
		OPACITY_OVER_LIFETIME,
		OPACITY_BY_SPEED,

		// Additional spawn operations generated from the authored ranges.
		SET_LIFETIME,
		SET_ANGULAR_VELOCITY,
		SET_SIZE,
		SET_COLOR,
		SET_OPACITY,
		COUNT
	};
};

struct ParticleBindingTarget
{
	enum Enum : u32
	{
		TABLE,
		RATE_MIN,
		RATE_MAX,
		INHERIT_VELOCITY,
		COUNT
	};
};

struct ParticleBinding
{
	ParticleBindingTarget::Enum target;
	u32 offset; // Byte offset in private values, or emitter or link index.
	u32 bytecode_offset;
};

struct ParticleCloudFlags
{
	enum Enum : u32
	{
		WORLD_SPACE    = 1u << 0,
		SORT           = 1u << 1,
		TRIGGERED      = 1u << 2,
		DEATH_EVENTS   = 1u << 3,
		SIMULATE       = 1u << 4,
		EXPIRES        = 1u << 5,
		SOURCE         = 1u << 6,
		BOUND_INIT     = 1u << 7,
		BOUND_UPDATE   = 1u << 8,
		BOUND_BURSTS   = 1u << 9,
		FIXED_POSITION = 1u << 10,
		FIXED_ROTATION = 1u << 11,
		FIXED_VISUALS  = 1u << 12,
		UPDATE_VISUALS = 1u << 13,
		SPEED_INPUT    = 1u << 14,
		LIMIT_SPEED    = 1u << 15,
		AGE_INPUT      = 1u << 16,
		BOUND_MOTION   = 1u << 17,
		ORBIT          = 1u << 18,
		NO_LIGHT       = 1u << 19,
		NO_FOG         = 1u << 20
	};
};

struct ParticleEvent
{
	enum Enum : u16
	{
		BIRTH,
		DEATH,
		COUNT
	};
};

struct ParticleEventInput
{
	enum Enum : u8
	{
		POSITION = 1u << 0,
		VELOCITY = 1u << 1
	};
};

struct ParticleSubEmitter
{
	u16 target;
	ParticleEvent::Enum event;
	f32 inherit_velocity;
};

struct ParticleInitializer
{
	u32 index;
	u8 type;
	u8 channel_type;
	u8 num_values;
	u8 second; // Float offset from the first operand, zero for a fixed value.
};

struct ParticleSpawn
{
	u32 num_zero_scalars;
	u32 num_init;
	u32 draws_per_birth;
	// u32 zero_scalars[num_zero_scalars]
	// ParticleInitializer init[num_init]
	// f32 values[] unless BOUND_INIT
};

struct ParticleInterpolation
{
	enum Enum : u8
	{
		LINEAR,
		STEP,
		HERMITE,
		MIXED,
		NONE,
		COUNT
	};
};

struct ParticleCurve
{
	u32 num_keys;
	// f32 times[num_keys] for more than two keys. A single segment spans [0, 1].
	// f32 values[num_keys] or f32 colors[num_keys][3]
	// u32 segments[num_keys - 1] for MIXED only. LINEAR, STEP or HERMITE + tangent pair index.
	// f32 tangents[][2] for Hermite segments only, scaled to the segment duration.
};

// Shared by all activations of an emitter. Absent for continuous, unscaled emission.
struct ParticleTimeline
{
	u32 num_bursts;
	ParticleInterpolation::Enum interpolation;
	u8 _pad[3];
	// f32 burst_times[num_bursts]
	// ParticleCurve scale unless interpolation == NONE
};

struct ParticleOrbit
{
	u32 rotation_index; // UINT32_MAX for a fixed rotation or speed.
	u32 speed_index;
	u32 frame_index; // Birth origin for triggered clouds, origin and axis in world space.
	f32 rotation;
	f32 speed;
	f32 scale;
	ParticleInterpolation::Enum interpolation;
	u8 has_velocity;
	u8 _pad[2];
	// ParticleCurve scale unless interpolation == NONE
};

struct ParticleVisualDesc
{
	u32 output;
	u32 base; // Original size or opacity, output for static visuals, UINT32_MAX for animated RGB.
	u32 lifetime_offset;
	u32 speed_offset;
	u32 range_offset; // Two speed thresholds, private when bound.
	u8 components;
	u8 bound;
	ParticleInterpolation::Enum lifetime_interpolation;
	ParticleInterpolation::Enum speed_interpolation;
};

struct ParticleMapping
{
	// Scalar arrays are 64-byte aligned. The low bits hold the destination lane.
	u32 offset_lane;

	///
	u32 offset() const;

	///
	u32 lane() const;
};

// Only clouds with scalar channels have this record.
struct ParticleChannels
{
	u64 copy_mask; // Offset of the mask array for more than 64 scalars.
	u32 spawn_offset;
	u32 init_values_offset; // Private byte offset when BOUND_INIT, otherwise resource offset.

	// Scalar indices are UINT32_MAX for absent channels.
	u32 age_index;
	u32 lifetime_index;
	u32 position_index;
	u32 velocity_index;
	u32 rotation_index;
	u32 angular_velocity_index;
	u32 num_forces;
	u32 num_drags;
	// Force triples, drag coefficients and optional speed limit. Private when BOUND_MOTION.
	u32 motion_offset;
	f32 constant_lifetime;
	f32 constant_spin;
	u16 constant_axes;
	u8 num_visuals;
	u8 num_dynamic_visuals;
	f32 constant_velocity[3];
	u32 orbit_offset;
};

// One cache line per cloud, read once at play time.
struct ParticleCloud
{
	StringId64 material;
	StringId32 name;
	u32 flags; // ParticleCloudFlags.
	u32 capacity;
	u16 particles_per_group;
	u16 blocks_per_group;
	u16 num_blocks;
	u8 birth_inputs;
	u8 death_inputs;
	u16 num_mappings;
	u8 num_float_mappings;
	u8 render_stride;
	u32 mappings_offset;
	f32 rate_min;
	f32 rate_max;
	f32 emission_duration;
	u32 timeline_offset;
	u32 burst_counts_offset;
	u32 num_sub_emitters;
	u32 scalar_count;
};

struct ParticlesResource
{
	u32 version;
	u32 total_capacity; // Slots reserved by root clouds at play time.
	u32 num_root_blocks;
	u16 num_clouds;
	u16 num_visuals;
	u32 num_roots;
	u32 num_root_sources;
	u32 loop;
	f32 lifetime;
	u32 root_aux_bytes;
	u32 num_variables;
	u32 num_bindings;
	u32 num_sub_emitters;
	u32 parameter_bytes;
	u32 parameters_offset;
	u32 clouds_offset;
	u32 variable_names_offset;
	OBB obb;
	Sphere sphere;
	// ParticleBinding bindings[num_bindings]
	// f32 parameters[parameter_bytes / sizeof(f32)]
	// f32 defaults[num_variables]
	// ParticleCloud clouds[num_clouds], roots followed by child templates
	// Vector3 centers[num_clouds] for transparent draw order
	// The following records appear in cloud order when present.
	//   ParticleChannels channels       if scalar_count
	//   ParticleVisualDesc visuals[channels.num_visuals] with animated outputs first
	//   ParticleSubEmitter links[num_sub_emitters]
	// Aligned streams follow in access order, with variable names last.
	// Each offset is relative to the resource unless it refers to private values.
};

namespace particles_resource
{
	static const u32 ALIGNMENT = 64; // Compiled streams and resource base.
	CE_STATIC_ASSERT(sizeof(ParticlesResource) == 156);
	CE_STATIC_ASSERT(sizeof(ParticleCloud) == ALIGNMENT);
	CE_STATIC_ASSERT(sizeof(ParticleChannels) == 80);
	CE_STATIC_ASSERT(sizeof(ParticleVisualDesc) == 24);
	CE_STATIC_ASSERT(sizeof(ParticleBinding) == 12);
	CE_STATIC_ASSERT(sizeof(ParticleSubEmitter) == 8);
	CE_STATIC_ASSERT(sizeof(ParticleInitializer) == 8);
	CE_STATIC_ASSERT(sizeof(ParticleSpawn) == 12);
	CE_STATIC_ASSERT(sizeof(ParticleCurve) == 4);
	CE_STATIC_ASSERT(sizeof(ParticleTimeline) == 8);
	CE_STATIC_ASSERT(sizeof(ParticleOrbit) == 28);
	CE_STATIC_ASSERT(sizeof(ParticleMapping) == sizeof(u32));
	static const u32 MAX_BYTES = 64u * 1024u * 1024u;
	static const u32 MAX_SLOTS = 262144u;
	static const u32 MAX_INSTANCES = UINT16_MAX; // Slot zero is invalid.
	static const u32 BLOCK_SIZE = 4096;
	static const u32 MAX_BLOCKS = MAX_BYTES / BLOCK_SIZE;
	CE_STATIC_ASSERT(MAX_BLOCKS <= UINT16_MAX);
	static const u32 BLOCK_ALIGNMENT = 64;
	static const u32 MAX_REGISTERS = 5;
	static const u32 MAX_MAPPINGS = MAX_REGISTERS * 4;

	/// Find the segment and its interpolation parameter for a normalized age.
	u32 curve_segment(f32 &t, const ParticleCurve &curve, f32 age);

	///
	f32 sample_curve(const ParticleCurve &curve
		, ParticleInterpolation::Enum interpolation
		, u32 key
		, f32 t
		);

	///
	u32 blocks_per_group(const ParticleCloud &cloud);

	///
	u32 auxiliary_size(const ParticleCloud &cloud);

	///
	const ParticleCloud *clouds(const ParticlesResource *r);

	///
	const StringId32 *variable_names(const ParticlesResource *r);

	///
	u32 find_variable(const ParticlesResource *resource, StringId32 name);

} // namespace particles_resource

#if CROWN_CAN_COMPILE
struct LevelParticleVariable;

namespace particles_resource_internal
{
	///
	s32 compile(ParticlesResource &header
		, Array<LevelParticleVariable> *overrides
		, const char *path
		, const char *variables
		, CompileOptions &opts
		);

} // namespace particles_resource_internal
#endif

} // namespace crown
