-- Copyright (c) 2012-2026 Daniele Bartolini et al.
-- SPDX-License-Identifier: MIT

require "core/editors/level_editor/camera"

LevelEditor = LevelEditor or {}

function LevelEditor:init()
	self._world = Device.create_world()
	self._pw = World.physics_world(self._world)
	self._rw = World.render_world(self._world)

	local pos = Vector3(20, -20, 20)
	local dir = Vector3.normalize(-pos)
	local unit = World.spawn_unit(self._world, "core/units/camera", pos, Quaternion.look(dir))
	self._camera = Camera(self._world, unit)
	self._camera._target_distance = Vector3.length(pos)
	self._mouse = { x = 0, y = 0, x_last = 0, y_last = 0, wheel = { delta = 0 } }

	self._lines = World.create_debug_line(self._world, true)
	self:set_bounds()

	World.load_level(self._world, "core/editors/levels/empty")
end

function LevelEditor:shutdown()
	World.destroy_debug_line(self._world, self._lines)
	Device.destroy_world(self._world)
end

function LevelEditor:reset()
	LevelEditor:shutdown()
	LevelEditor:init()
end

function LevelEditor:update(dt)
	World.update(self._world, dt)

	local mouse = self._mouse
	local dx = mouse.x - mouse.x_last
	local dy = mouse.y - mouse.y_last
	mouse.x_last = mouse.x
	mouse.y_last = mouse.y
	self._camera:mouse_wheel(mouse.wheel.delta)
	self._camera:update(dt, mouse.x, mouse.y, dx, dy)
	mouse.wheel.delta = 0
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

function LevelEditor:set_mouse_state(x, y)
	local _, height = Device.resolution()
	self._mouse.x = x
	self._mouse.y = height - y
end

function LevelEditor:mouse_wheel(delta)
	self._mouse.wheel.delta = self._mouse.wheel.delta + delta
end

-- EditorView sends these events even when only camera drags are used.
function LevelEditor:mouse_down(x, y)
end

function LevelEditor:mouse_up(x, y)
end

function LevelEditor:key_down(key)
end

function LevelEditor:key_up(key)
end

function LevelEditor:enable_debug_render_world(enabled)
	RenderWorld.enable_debug_drawing(self._rw, enabled)
end

function LevelEditor:enable_debug_physics_world(enabled)
	PhysicsWorld.enable_debug_drawing(self._pw, enabled)
end

function LevelEditor:spawn_skydome(name)
	World.spawn_skydome(self._world, name)
end

function LevelEditor:camera_view_perspective()
	self._camera:set_perspective()
end

function LevelEditor:camera_view_front()
	self._camera:set_orthographic(Vector3.forward(), Vector3.up())
end

function LevelEditor:camera_view_back()
	self._camera:set_orthographic(Vector3.backward(), Vector3.up())
end

function LevelEditor:camera_view_right()
	self._camera:set_orthographic(Vector3.left(), Vector3.up())
end

function LevelEditor:camera_view_left()
	self._camera:set_orthographic(Vector3.right(), Vector3.up())
end

function LevelEditor:camera_view_top()
	self._camera:set_orthographic(Vector3.down(), Vector3.forward())
end

function LevelEditor:camera_view_bottom()
	self._camera:set_orthographic(Vector3.up(), Vector3.forward())
end

function LevelEditor:camera_drag_start(mode)
	self._camera:set_mode(mode, self._mouse.x, self._mouse.y)
end

function LevelEditor:camera_drag_start_relative(mode)
	self._camera:set_mode(mode, 0, 0)
end

ParticlePreview = { _generation = 0 }

function ParticlePreview:destroy_instance()
	if self._id ~= nil then
		local particles = World.particles(LevelEditor._world)
		Particles.destroy(particles, self._id)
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
	local particles = World.particles(LevelEditor._world)
	if self._id ~= nil and self._name == name and Particles.is_playing(particles, self._id) then
		self:update()
		return
	end

	self:destroy_instance()
	self._id = Particles.play(particles, name)
	self._name = name
	self:update()
end

function ParticlePreview:restart(name, generation)
	self:destroy_instance()
	self:play(name, generation)
end

function ParticlePreview:update()
	if self._id == nil then return end

	local particles = World.particles(LevelEditor._world)
	local time, lifetime = Particles.get_time(particles, self._id)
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
