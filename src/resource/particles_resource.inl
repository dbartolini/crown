/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "core/strings/string_id.inl"
#include "resource/particles_resource.h"

namespace crown
{
inline u32 ParticleMapping::offset() const
{
	return offset_lane & ~(particles_resource::BLOCK_ALIGNMENT - 1);
}

inline u32 ParticleMapping::lane() const
{
	return offset_lane & (particles_resource::BLOCK_ALIGNMENT - 1);
}

namespace particles_resource
{
	inline const f32 *times(const ParticleCurve &curve)
	{
		return curve.num_keys == 2 ? NULL : (const f32 *)(&curve + 1);
	}

	inline const f32 *values(const ParticleCurve &curve)
	{
		return curve.num_keys == 2 ? (const f32 *)(&curve + 1) : times(curve) + curve.num_keys;
	}

	inline u32 curve_segment(f32 &t, const ParticleCurve &curve, f32 age)
	{
		const f32 *keys = times(curve);
		if (!keys) {
			t = age;
			return 0;
		}

		// Narrow long timelines before scanning the remaining times linearly.
		u32 first = 0;
		u32 last = curve.num_keys - 1;
		while (last - first > ALIGNMENT / sizeof(f32)) {
			const u32 mid = first + (last - first) / 2;
			if (age > keys[mid])
				first = mid;
			else
				last = mid;
		}

		while (first + 1 < last && age > keys[first + 1])
			++first;

		// Strictly increasing keys span [0, 1], so this pair brackets age.
		t = (age - keys[first]) / (keys[first + 1] - keys[first]);
		return first;
	}

	inline f32 sample_curve(const ParticleCurve &curve
		, ParticleInterpolation::Enum interpolation
		, u32 key
		, f32 t
		)
	{
		const f32 *v = values(curve);
		const f32 *tangents = v + curve.num_keys;
		u32 mode = interpolation;
		if (interpolation == ParticleInterpolation::MIXED) {
			mode = ((const u32 *)tangents)[key];
			tangents += curve.num_keys - 1;
		}

		if (mode == ParticleInterpolation::STEP)
			return t < 1.0f ? v[key] : v[key + 1];

		const f32 a = v[key];
		const f32 dv = v[key + 1] - a;
		if (mode == ParticleInterpolation::LINEAR)
			return a + dv*t;

		const u32 pair = interpolation == ParticleInterpolation::MIXED
			? mode - ParticleInterpolation::HERMITE
			: key;
		const f32 right = tangents[2*pair];
		const f32 left = tangents[2*pair + 1];
		const f32 u = 1.0f - t;
		return a + dv*t*t*(3.0f - 2.0f*t) + t*u*(u*right - t*left);
	}

	// Count draws after variable bindings have resolved. Radial velocity can consume
	// extra draws at the origin, so it must advance the stream one birth at a time.
	inline u32 draws_per_birth(const ParticleInitializer *init, u32 count, const f32 *values)
	{
		u32 draws = 0;
		for (u32 j = 0; j < count; ++j) {
			const ParticleInitializer &op = init[j];
			const f32 *first = values;
			const f32 *second = values + op.second;
			values += op.num_values;
			switch (op.type) {
			case ParticleOperationType::VELOCITY_RADIAL:
				return UINT32_MAX;
			case ParticleOperationType::POSITION_SPHERE:
				draws += 2 + (first[3] != second[0]);
				break;
			case ParticleOperationType::POSITION_DISK:
				draws += 1 + (first[3] != second[3]);
				break;
			case ParticleOperationType::VELOCITY_CONE:
				draws += 2 + (second[0] != second[1]);
				break;
			case ParticleOperationType::POSITION_POINT:
				break;
			case ParticleOperationType::POSITION_SEGMENT:
				draws += op.second != 0;
				break;
			case ParticleOperationType::VELOCITY_TANGENTIAL:
				draws += first[3] != second[3];
				break;
			default:
				for (u32 c = 0; c < (op.channel_type ? op.channel_type : 1u); ++c)
					draws += op.channel_type == ParticleChannelType::INT32 || first[c] != second[c];
				break;
			}
		}

		return draws;
	}

	inline u32 blocks_per_group(const ParticleCloud &cloud)
	{
		// Only groups with one 64-byte lane per scalar can span multiple blocks.
		const u32 lanes_per_block = BLOCK_SIZE / BLOCK_ALIGNMENT;
		const bool deaths = (cloud.flags & ParticleCloudFlags::DEATH_EVENTS) != 0;
		const u64 lanes = (u64)cloud.scalar_count + deaths;
		return (u32)((lanes + lanes_per_block - 1) / lanes_per_block);
	}

	inline u32 auxiliary_size(const ParticleCloud &cloud)
	{
		// One expiration bit per slot. Keep the next block table aligned.
		return (cloud.flags & ParticleCloudFlags::EXPIRES)
			? (cloud.capacity + 63) / 64 * sizeof(u64)
			: 0;
	}

	inline const ParticleCloud *clouds(const ParticlesResource *r)
	{
		return (const ParticleCloud *)((const char *)r + r->clouds_offset);
	}

	inline const StringId32 *variable_names(const ParticlesResource *r)
	{
		return (const StringId32 *)((const char *)r + r->variable_names_offset);
	}

	inline u32 find_variable(const ParticlesResource *resource, StringId32 name)
	{
		const StringId32 *names = variable_names(resource);
		for (u32 i = 0; i < resource->num_variables; ++i) {
			if (names[i] == name)
				return i;
		}

		return UINT32_MAX;
	}

} // namespace particles_resource

} // namespace crown
