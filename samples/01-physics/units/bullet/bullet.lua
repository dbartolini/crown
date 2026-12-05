-- Note: the following table must be global and uniquely named.
Bullet = Bullet or {
	data = {}
}

local data = Bullet.data
local MIN_IMPACT_SPEED = 18

-- Called after units are spawned into a world.
function Bullet.spawned(world, units)
	if data[world] == nil then
		data[world] = {}
	end

	local world_data = data[world]

	for _, unit in pairs(units) do
		-- Store instance-specific data.
		if world_data[unit] == nil then
			world_data[unit] = { }
		end
	end
end

-- Called once per frame.
function Bullet.update(world, dt)
	local world_data = data[world]

	for unit, unit_data in pairs(world_data) do
		-- Update unit.
	end
end

-- Called before units are unspawned from a world.
function Bullet.unspawned(world, units)
	local world_data = data[world]

	-- Cleanup.
	for _, unit in pairs(units) do
		if world_data[unit] then
			world_data[unit] = nil
		end
	end
end

function Bullet.collision_begin(world, unit, other_unit, actor, other_actor, position, normal, distance)
	World.play_sound(world, "sfx/bounce", false, 1.0, 200, position)

	local physics_world = World.physics_world(world)
	local velocity = PhysicsWorld.actor_linear_velocity(physics_world, actor)
	if Vector3.length(velocity) >= MIN_IMPACT_SPEED then
		local z_axis = Vector3.normalize(-normal)
		-- Use a different reference when the impact normal is almost vertical.
		local reference = math.abs(z_axis.z) > 0.999 and Vector3.forward() or Vector3.up()
		local x_axis = Vector3.normalize(Vector3.cross(reference, z_axis))
		local y_axis = Vector3.cross(z_axis, x_axis)
		World.play_particles(world, "particles/effect5", position, Quaternion.look(y_axis, z_axis))
	end
end

return Bullet

