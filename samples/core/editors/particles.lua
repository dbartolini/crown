-- Copyright (c) 2012-2026 Daniele Bartolini et al.
-- SPDX-License-Identifier: MIT

require "core/editors/unit"

ParticleObject = class(ParticleObject, UnitBox)

function ParticleObject:init(world, id, pos, rot, scale)
	local unit = World.spawn_empty_unit(world)
	SceneGraph.create(World.scene_graph(world), unit, pos, rot, scale)
	UnitBox.init(self, world, id, unit, nil)
end

function ParticleObject:destroy_effect()
	if self._effect ~= nil then
		World.destroy_particles(self._world, self._effect)
		self._effect = nil
	end
end

function ParticleObject:configure(name, autoplay, variables, hidden)
	if hidden or not autoplay or self._name ~= name then
		self:destroy_effect()
	elseif self._effect ~= nil then
		-- Restart to restore defaults for overrides that were removed.
		for variable in pairs(self._variables) do
			if variables[variable] == nil then
				self:destroy_effect()
				break
			end
		end
	end

	self._name = name
	self._autoplay = autoplay
	self._variables = variables
	self._hidden = hidden

	if hidden or not autoplay then return end

	if self._effect == nil then
		self._effect = World.play_particles(self._world, name, self:local_position())
		World.link_particles(self._world, self._effect, self._unit_id)
	end

	for variable, value in pairs(variables) do
		local index = World.particles_variable_id(self._world, self._effect, variable)
		if index ~= nil then
			World.set_particles_variable(self._world, self._effect, index, value)
		end
	end
end

function ParticleObject:destroy()
	self:destroy_effect()
	UnitBox.destroy(self)
end

function ParticleObject:on_selected(selected)
	self._selected = selected
end

function ParticleObject:obb()
	local pose = Matrix4x4.from_quaternion_translation(self:world_rotation(), self:world_position())
	return pose, Vector3(0.5, 0.5, 0.5)
end

function ParticleObject:raycast(pos, dir)
	if not self:is_selectable() then return -1.0 end

	local pose, extents = self:obb()
	return Math.ray_obb_intersection(pos, dir, pose, extents)
end

function ParticleObject:draw()
	if self._hidden then return end

	local pose, extents = self:obb()
	local color = self._selected and Color4.white() or Color4.yellow()
	DebugLine.add_obb(LevelEditor._lines_no_depth, pose, extents, color)

	if self._effect ~= nil then
		if World.particles_time(self._world, self._effect) ~= nil then return true end
		self._effect = nil
	end
end

function ParticleObject:send()
	Device.console_send { type = "particles_spawned"
		, id = self._id
		, name = self._name
		, position = self:local_position()
		, rotation = self:local_rotation()
		, scale = self:local_scale()
		, autoplay = self._autoplay
		}
end
