/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

namespace Crown
{
public struct PlacedParticles
{
	// Data
	public Database _db;
	public Guid _id;

	public PlacedParticles(Database db, Guid id)
	{
		_db = db;
		_id = id;
	}

	public void set_local_pose(Vector3 pos, Quaternion rot, Vector3 scl)
	{
		_db.set_vector3(_id
			, _db.property_index(_id, STRING_ID_64("position", 0x8bbeb160190f613a))
			, pos
			);
		_db.set_quaternion(_id
			, _db.property_index(_id, STRING_ID_64("rotation", 0x2060566242789baa))
			, rot
			);
		_db.set_vector3(_id
			, _db.property_index(_id, STRING_ID_64("scale", 0xeec8c5fba3c8bc0b))
			, scl
			);
	}

	public void generate_sync_command(GLib.StringBuilder sb, Level level)
	{
		string name = _db.get_resource(_id
			, _db.property_index(_id, STRING_ID_64("name", 0xd4c943cba60c270b))
			, "core/particles/default"
			);
		Vector3 pos = _db.get_vector3(_id
			, _db.property_index(_id, STRING_ID_64("position", 0x8bbeb160190f613a))
			);
		Quaternion rot = _db.get_quaternion(_id
			, _db.property_index(_id, STRING_ID_64("rotation", 0x2060566242789baa))
			);
		Vector3 scl = _db.get_vector3(_id
			, _db.property_index(_id, STRING_ID_64("scale", 0xeec8c5fba3c8bc0b))
			);
		bool autoplay = _db.get_bool(_id
			, _db.property_index(_id, STRING_ID_64("autoplay", 0x54ec06246b117a04))
			, true
			);

		sb.append_printf("LevelEditor:sync_particles_at(\"%s\", \"%s\", %s, %s, %s, %s, %s, %s, {"
			, _id.to_string()
			, escape_json(name)
			, Lua.vector3_elements(pos)
			, Lua.quaternion_elements(rot)
			, Lua.vector3_elements(scl)
			, Lua.bool(autoplay)
			, Lua.bool(level.object_hidden(_id))
			, Lua.bool(level.object_locked(_id))
			);
		foreach (Guid? variable in _db.get_set(_id
			, _db.property_index(_id, STRING_ID_64("variables", 0x4fb1ab3fd540bd03))
			)) {
			string variable_name = _db.get_string(variable
				, _db.property_index(variable, STRING_ID_64("name", 0xd4c943cba60c270b))
				);
			double value = _db.get_double(variable
				, _db.property_index(variable, STRING_ID_64("value", 0x920b430f38928dc9))
				);
			sb.append_printf("[\"%s\"]=%.17g,", escape_json(variable_name), value);
		}
		sb.append("})");
	}

	public static int generate_sync_commands(GLib.StringBuilder sb, Guid?[] object_ids, Level level)
	{
		StringId64 type = STRING_ID_64(OBJECT_TYPE_PARTICLES_INSTANCE, 0xac683c49a9cf7cca);
		int i = 0;
		for (; i < object_ids.length; ++i) {
			Guid id = object_ids[i];
			if (level._db.object_type(id) != type)
				break;

			PlacedParticles effect = PlacedParticles(level._db, id);
			effect.generate_sync_command(sb, level);
		}

		return i;
	}
}

} /* namespace Crown */
