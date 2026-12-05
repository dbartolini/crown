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

	inline u32 auxiliary_size(const ParticleCloud &cloud)
	{
		// One expiration bit per slot. Keep the next block table aligned.
		return (cloud.flags & ParticleCloudFlags::EXPIRES)
			? (cloud.capacity + 63) / 64 * sizeof(u64)
			: 0;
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
