-- Copyright (c) 2012-2026 Daniele Bartolini et al.
-- SPDX-License-Identifier: MIT

require "core/editors/unit"

ParticleObject = class(nil, UnitBox)

function ParticleObject:init(world, id, pos, rot, scale)
	local unit = World.spawn_empty_unit(world)
	SceneGraph.create(World.scene_graph(world), unit, pos, rot, scale)
	UnitBox.init(self, world, id, unit, nil)
	self._manager = World.particles(world)
	self._variables = {}
end

function ParticleObject:destroy_effect()
	if self._effect ~= nil then
		Particles.destroy(self._manager, self._effect)
		self._effect = nil
	end
end

function ParticleObject:configure(name, autoplay, variables, hidden)
	-- Restart to restore defaults for overrides that were removed.
	local restart = self._name ~= name
	for variable in pairs(self._variables) do
		if variables[variable] == nil then
			restart = true
			break
		end
	end

	self._name = name
	self._autoplay = autoplay
	self._variables = variables
	self._hidden = hidden

	if hidden or not autoplay then
		self:destroy_effect()
		return
	end

	if restart then
		self:destroy_effect()
	end

	if self._effect == nil then
		self._effect = Particles.play(self._manager, name, self:local_pose())
		Particles.link(self._manager, self._effect, self._unit_id)
	end

	for variable, value in pairs(variables) do
		local index = Particles.variable_id(self._manager, self._effect, variable)
		Particles.set_variable(self._manager, self._effect, index, value)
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
		return Particles.is_playing(self._manager, self._effect)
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
