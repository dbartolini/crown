/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: MIT
 */

#include "core/list.inl"
#include "core/math/constants.h"
#include "core/memory/memory.inl"
#include "core/strings/string_id.inl"
#include "resource/level_resource.inl"
#include "world/level.h"

namespace crown
{
Level::Level(const LevelResource *level_resource, UnitId *unit_lookup, u32 *particle_lookup)
	: _marker(LEVEL_MARKER)
	, _resource(level_resource)
	, _unit_lookup(unit_lookup)
	, _particle_lookup(particle_lookup)
{
	list::init_head(_node);
}

Level::~Level()
{
	_marker = 0;

	_node.next = NULL;
	_node.prev = NULL;
}

UnitId Level::unit_by_name(StringId32 name)
{
	const StringId32 *unit_names = level_resource::unit_names(_resource);
	for (u32 i = 0; i < _resource->num_units; ++i) {
		if (unit_names[i] == name)
			return _unit_lookup[i];
	}

	return UNIT_INVALID;
}

namespace level
{
	Level *create(Allocator &a, const LevelResource *level_resource)
	{
		const u32 size = sizeof(Level)
			+ level_resource->num_units * sizeof(UnitId)
			+ level_resource->num_particles * sizeof(u32);
		Level *l = (Level *)a.allocate(size, alignof(Level));
		UnitId *units = (UnitId *)&l[1];
		u32 *particles = (u32 *)(units + level_resource->num_units);
		return new (l) Level(level_resource, units, particles);
	}

	void destroy(Allocator &a, Level *level)
	{
		CE_DELETE(a, level);
	}

} // namespace level

} // namespace crown
