/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include "core/filesystem/types.h"
#include "core/math/types.h"
#include "core/memory/types.h"
#include "core/strings/string_id.h"
#include "resource/types.h"

namespace crown
{
struct LevelResource
{
	u32 version;
	u32 num_units;
	u32 unit_names_offset;
	u32 units_offset;
	u32 num_sounds;
	u32 sounds_offset;
	StringId64 skydome_unit;
	u32 num_particles;
	u32 particles_offset;
	// StringId32[num_units]  <-- unit_names_offset
	// UnitResource           <-- units_offset
	// LevelSound[num_sounds] <-- sounds_offset
	// LevelParticle[num_particles] <-- particles_offset
};

struct LevelSound
{
	StringId64 name;
	Vector3 position;
	f32 volume;
	f32 range;
	u32 loop;
	StringId32 group;
	u8 _pad[4];
};

struct LevelParticle
{
	StringId64 name;
	Vector3 position;
	Quaternion rotation;
	Vector3 scale;
	u32 autoplay;
	u32 num_variables;
	u32 variables_offset;
	u32 _pad;
};

struct LevelParticleVariable
{
	StringId32 name;
	f32 value;
};

namespace level_resource
{
	/// Returns the unit names in the level.
	const StringId32 *unit_names(const LevelResource *lr);

	/// Returns the unit resource in the level.
	const UnitResource *unit_resource(const LevelResource *lr);

	/// Returns the number of sounds in the level resource.
	u32 num_sounds(const LevelResource *lr);

	/// Returns the sound @a i.
	const LevelSound *get_sound(const LevelResource *lr, u32 i);

	/// Returns the placed particle effect @a i.
	const LevelParticle *get_particle(const LevelResource *lr, u32 i);

	/// Returns the variable overrides of a placed particle effect.
	const LevelParticleVariable *particle_variables(const LevelResource *lr
		, const LevelParticle *particle
		);

} // namespace level_resource

} // namespace crown
