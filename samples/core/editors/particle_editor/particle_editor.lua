-- Copyright (c) 2012-2026 Daniele Bartolini et al.
-- SPDX-License-Identifier: MIT

require "core/editors/viewport"

function LevelEditor:init()
	self._world = Device.create_world()
	self._pw = World.physics_world(self._world)
	self._rw = World.render_world(self._world)
	self:init_camera()

	self._lines = World.create_debug_line(self._world, true)
	self:set_bounds()

	World.load_level(self._world, "core/editors/levels/empty")
end

function LevelEditor:shutdown()
	World.destroy_debug_line(self._world, self._lines)
	Device.destroy_world(self._world)
end

function LevelEditor:update(dt)
	World.update(self._world, dt)
	self:update_camera(dt)
end

function LevelEditor:set_bounds(min, max)
	local nv, nq, nm = Device.temp_count()
	DebugLine.reset(self._lines)
	local gray = Color4(102, 102, 102, 255)
	for i = -10, 10 do
		local color = i == 0 and Color4.black() or gray
		DebugLine.add_line(self._lines, Vector3(-10, i, 0), Vector3(10, i, 0), color)
		DebugLine.add_line(self._lines, Vector3(i, -10, 0), Vector3(i, 10, 0), color)
	end

	if min and max then
		local tm = Matrix4x4.from_translation((min + max) * 0.5)
		DebugLine.add_obb(self._lines, tm, (max - min) * 0.5, Color4.red())
	end
	Device.set_temp_count(nv, nq, nm)
end

function LevelEditor:render(dt)
	DebugLine.submit(self._lines)
	Device.render(self._world, self._camera:unit())
end

ParticlePreview = ParticlePreview or { _generation = 0 }

function ParticlePreview:destroy_instance()
	if self._id ~= nil then
		World.destroy_particles(LevelEditor._world, self._id)
		self._id = nil
		self._name = nil
	end
end

function ParticlePreview:clear(generation)
	self._generation = generation
	self:destroy_instance()
	LevelEditor:set_bounds()
	Device.console_send { type = "particle_preview_time", generation = generation, active = false }
end

function ParticlePreview:play(name, generation)
	self._generation = generation
	self._last_time = nil
	if self._id ~= nil and self._name == name then
		self:update()
		if self._id ~= nil then return end
	end

	self:destroy_instance()
	self._id = World.play_particles(LevelEditor._world, name, Vector3.zero())
	self._name = name
	self:update()
end

function ParticlePreview:restart(name, generation)
	self:destroy_instance()
	self:play(name, generation)
end

function ParticlePreview:update()
	if self._id == nil then return end

	local time, lifetime = World.particles_time(LevelEditor._world, self._id)
	if time == nil then
		self._id = nil
		self._name = nil
		time, lifetime = self._last_lifetime, self._last_lifetime
	end
	if time == self._last_time and lifetime == self._last_lifetime then return end

	self._last_time = time
	self._last_lifetime = lifetime
	Device.console_send { type = "particle_preview_time"
		, generation = self._generation
		, active = true
		, time = time
		, lifetime = lifetime
		}
end
