/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

namespace Crown
{
public const string PARTICLE_TEMPLATE = "core/particles/default.particles";

public enum ParticleOperationGroup
{
	POSITION,
	VELOCITY,
	LIMIT,
	ORBIT,
	ROTATION,
	SIZE_OVER_LIFETIME,
	SIZE_BY_SPEED,
	TINT_OVER_LIFETIME,
	TINT_BY_SPEED,
	OPACITY_OVER_LIFETIME,
	OPACITY_BY_SPEED,
	STACKABLE,
	INVALID,
}

public enum ParticleOperationCategory
{
	POSITION,
	VELOCITY,
	MOTION,
	ROTATION,
	SIZE,
	TINT,
	OPACITY,
	CUSTOM,
}

public const string[] PARTICLE_OPERATION_CATEGORIES =
{
	N_("Spawn Position"),
	N_("Velocity"),
	N_("Motion"),
	N_("Rotation"),
	N_("Size"),
	N_("Tint"),
	N_("Opacity"),
	N_("Custom"),
};

public struct ParticleOperation
{
	public unowned string type;
	public unowned string label;
	public unowned string phase;
	public ParticleOperationGroup group;
	public ParticleOperationCategory category;
}

// Operations in the same group replace each other unless they can stack.
public const ParticleOperation[] PARTICLE_OPERATIONS =
{
	{ OBJECT_TYPE_PARTICLE_POSITION_POINT,        N_("Point"),            "init"
	  , ParticleOperationGroup.POSITION,              ParticleOperationCategory.POSITION },
	{ OBJECT_TYPE_PARTICLE_POSITION_SEGMENT,      N_("Segment"),          "init"
	  , ParticleOperationGroup.POSITION,              ParticleOperationCategory.POSITION },
	{ OBJECT_TYPE_PARTICLE_POSITION_BOX,          N_("Box"),              "init"
	  , ParticleOperationGroup.POSITION,              ParticleOperationCategory.POSITION },
	{ OBJECT_TYPE_PARTICLE_POSITION_SPHERE,       N_("Sphere"),           "init"
	  , ParticleOperationGroup.POSITION,              ParticleOperationCategory.POSITION },
	{ OBJECT_TYPE_PARTICLE_POSITION_DISK,         N_("Disk"),             "init"
	  , ParticleOperationGroup.POSITION,              ParticleOperationCategory.POSITION },
	{ OBJECT_TYPE_PARTICLE_VELOCITY_LINEAR,       N_("Linear"),           "init"
	  , ParticleOperationGroup.VELOCITY,              ParticleOperationCategory.VELOCITY },
	{ OBJECT_TYPE_PARTICLE_VELOCITY_CONE,         N_("Cone"),             "init"
	  , ParticleOperationGroup.VELOCITY,              ParticleOperationCategory.VELOCITY },
	{ OBJECT_TYPE_PARTICLE_VELOCITY_RADIAL,       N_("Radial"),           "init"
	  , ParticleOperationGroup.VELOCITY,              ParticleOperationCategory.VELOCITY },
	{ OBJECT_TYPE_PARTICLE_VELOCITY_TANGENTIAL,   N_("Tangential"),       "init"
	  , ParticleOperationGroup.VELOCITY,              ParticleOperationCategory.VELOCITY },
	{ OBJECT_TYPE_PARTICLE_ACCELERATION,          N_("Acceleration"),     "update"
	  , ParticleOperationGroup.STACKABLE,             ParticleOperationCategory.MOTION   },
	{ OBJECT_TYPE_PARTICLE_EXPONENTIAL_DRAG,      N_("Exponential Drag"), "update"
	  , ParticleOperationGroup.STACKABLE,             ParticleOperationCategory.MOTION   },
	{ OBJECT_TYPE_PARTICLE_SPEED_LIMIT,           N_("Speed Limit"),      "update"
	  , ParticleOperationGroup.LIMIT,                 ParticleOperationCategory.MOTION   },
	{ OBJECT_TYPE_PARTICLE_ORBIT,                 N_("Orbit"),            "update"
	  , ParticleOperationGroup.ORBIT,                 ParticleOperationCategory.MOTION   },
	{ OBJECT_TYPE_PARTICLE_SET_ROTATION,          N_("Rotation"),         "init"
	  , ParticleOperationGroup.ROTATION,              ParticleOperationCategory.ROTATION },
	{ OBJECT_TYPE_PARTICLE_SIZE_OVER_LIFETIME,    N_("Over Lifetime"),    "update"
	  , ParticleOperationGroup.SIZE_OVER_LIFETIME,    ParticleOperationCategory.SIZE     },
	{ OBJECT_TYPE_PARTICLE_SIZE_BY_SPEED,         N_("By Speed"),         "update"
	  , ParticleOperationGroup.SIZE_BY_SPEED,         ParticleOperationCategory.SIZE     },
	{ OBJECT_TYPE_PARTICLE_TINT_OVER_LIFETIME,    N_("Over Lifetime"),    "update"
	  , ParticleOperationGroup.TINT_OVER_LIFETIME,    ParticleOperationCategory.TINT     },
	{ OBJECT_TYPE_PARTICLE_TINT_BY_SPEED,         N_("By Speed"),         "update"
	  , ParticleOperationGroup.TINT_BY_SPEED,         ParticleOperationCategory.TINT     },
	{ OBJECT_TYPE_PARTICLE_OPACITY_OVER_LIFETIME, N_("Over Lifetime"),    "update"
	  , ParticleOperationGroup.OPACITY_OVER_LIFETIME, ParticleOperationCategory.OPACITY  },
	{ OBJECT_TYPE_PARTICLE_OPACITY_BY_SPEED,      N_("By Speed"),         "update"
	  , ParticleOperationGroup.OPACITY_BY_SPEED,      ParticleOperationCategory.OPACITY  },
	{ OBJECT_TYPE_PARTICLE_INIT_CHANNEL,          N_("Custom Channel"),   "init"
	  , ParticleOperationGroup.STACKABLE,             ParticleOperationCategory.CUSTOM   },
};

public static void particle_operation_name_aspect(out string name, Database db, Guid id)
{
	StringId64 type = db.object_type(id);
	if (type == STRING_ID_64(OBJECT_TYPE_PARTICLE_INIT_CHANNEL, 0x040e95defe20e254)) {
		uint32 channel_key = db.property_index(id, STRING_ID_64("channel", 0x69de5123fa4a72cb));
		name = db.get_string(id, channel_key);
		if (name == "")
			name = _("Custom Channel");

		return;
	}

	name = db.type_name(type);
	foreach (unowned ParticleOperation operation in PARTICLE_OPERATIONS) {
		if (operation.type != name)
			continue;

		if (operation.category == ParticleOperationCategory.POSITION)
			name = _("Position %s").printf(_(operation.label));
		else if (operation.category == ParticleOperationCategory.VELOCITY
			|| operation.category == ParticleOperationCategory.SIZE
			|| operation.category == ParticleOperationCategory.TINT
			|| operation.category == ParticleOperationCategory.OPACITY)
			name = "%s %s".printf(_(PARTICLE_OPERATION_CATEGORIES[operation.category])
				, _(operation.label)
				);
		else
			name = _(operation.label);

		return;
	}
}

public static void particle_emitter_name_aspect(out string name, Database db, Guid id)
{
	StringId64 type = db.object_type(id);
	if (type == STRING_ID_64(OBJECT_TYPE_PARTICLE_EMISSION_RATE, 0xa2def24dae19f975)) {
		name = _("Rate");
	} else if (type == STRING_ID_64(OBJECT_TYPE_PARTICLE_EMISSION_BURST, 0xd393aaba47576a5b)) {
		uint32 time_key = db.property_index(id, STRING_ID_64("time", 0x7b9caf6a2ec7c1b2));
		double time = db.get_double(id, time_key);
		name = _("Burst at %.2f s").printf(time);
	} else {
		uint32 event_key = db.property_index(id, STRING_ID_64("event", 0xceeef8e1db253a5a));
		string event = db.get_string(id, event_key, "birth");
		name = event == "death" ? _("On Death") : _("On Birth");
	}
}

public static void particle_cloud_name_aspect(out string name, Database db, Guid id)
{
	uint32 name_key = db.property_index(id, STRING_ID_64("name", 0xd4c943cba60c270b));
	string cloud_name = db.get_string(id, name_key, "cloud");
	uint32 capacity_key = db.property_index(id, STRING_ID_64("capacity", 0x0da427f0de2d5cc4));
	double capacity = db.get_double(id, capacity_key, 100.0);
	name = "%s (%g)".printf(cloud_name, capacity);
}

public static void particle_mapping_name_aspect(out string name, Database db, Guid id)
{
	Guid owner = db.owner(id);
	uint32 name_key = db.property_index(owner, STRING_ID_64("name", 0xd4c943cba60c270b));
	string channel = db.get_string(owner, name_key);
	uint32 component_key = db.property_index(id, STRING_ID_64("component", 0x6d56563a939d2887));
	string component = db.get_string(id, component_key, "x");
	uint32 register_key = db.property_index(id, STRING_ID_64("register", 0x00c56be9cf10e4fb));
	string reg = db.get_string(id, register_key, "i_data0");
	uint32 lane_key = db.property_index(id, STRING_ID_64("lane", 0xbaf0449b5a31aa3e));
	string lane = db.get_string(id, lane_key, "x");
	if (channel == "")
		name = _("Mapping");
	else
		name = "%s.%s → %s.%s".printf(channel, component, reg, lane);
}

public static void particle_scale_key_name_aspect(out string name, Database db, Guid id)
{
	uint32 time_key = db.property_index(id, STRING_ID_64("time", 0x7b9caf6a2ec7c1b2));
	double time = db.get_double(id, time_key);
	uint32 value_key = db.property_index(id, STRING_ID_64("value", 0x920b430f38928dc9));
	double value = db.get_double(id, value_key, 1.0);
	name = "%.2f: %.2f".printf(time, value);
}

public static void particle_color_key_name_aspect(out string name, Database db, Guid id)
{
	uint32 time_key = db.property_index(id, STRING_ID_64("time", 0x7b9caf6a2ec7c1b2));
	double time = db.get_double(id, time_key);
	name = "%.2f".printf(time);
}

public static ParticleOperationGroup particle_operation_group(string type, string? phase = null)
{
	foreach (unowned ParticleOperation operation in PARTICLE_OPERATIONS) {
		if (operation.type == type && (phase == null || operation.phase == phase))
			return operation.group;
	}

	return ParticleOperationGroup.INVALID;
}

public static Guid[] particle_operations(Database database, Guid cloud_id)
{
	// Keep stackable operations out of the replacement menu.
	Guid[] current = new Guid[ParticleOperationGroup.INVALID];
	foreach (string phase in new string[] { "init", "update" }) {
		uint32 set = database.property_index(cloud_id, StringId64(phase));
		foreach (Guid? child in database.get_set(cloud_id, set)) {
			string type = database.type_name(database.object_type(child));
			ParticleOperationGroup group = particle_operation_group(type);
			if (group < ParticleOperationGroup.STACKABLE && current[group] == GUID_ZERO)
				current[group] = child;
		}
	}

	return current;
}

public static Guid?[] particle_custom_channels(Database db, Guid cloud, Guid current = GUID_ZERO)
{
	string[] builtins =
	{
		"age", "lifetime", "position", "velocity", "rotation", "angular_velocity", "size", "color"
	};
	var reserved = new GLib.GenericSet<string>(GLib.str_hash, GLib.str_equal);
	foreach (string name in builtins)
		reserved.add(name);

	StringId64 custom = STRING_ID_64(OBJECT_TYPE_PARTICLE_INIT_CHANNEL, 0x040e95defe20e254);
	uint32 init_set = db.property_index(cloud, STRING_ID_64("init", 0x44181d1a66341876));
	foreach (Guid? init in db.get_set(cloud, init_set)) {
		if (init == current || db.object_type(init) != custom)
			continue;

		uint32 key = db.property_index(init, STRING_ID_64("channel", 0x69de5123fa4a72cb));
		reserved.add(db.get_string(init, key));
	}

	Guid?[] available = {};
	uint32 channels = db.property_index(cloud, STRING_ID_64("channels", 0xc579d4daf43017c2));
	foreach (Guid? channel in db.get_set(cloud, channels)) {
		uint32 key = db.property_index(channel, STRING_ID_64("name", 0xd4c943cba60c270b));
		string name = db.get_string(channel, key);
		if (name != "" && !reserved.contains(name))
			available += channel;
	}

	return available;
}

public static bool particle_emission_rate_exists(Database db, Guid cloud_id)
{
	StringId64 rate = STRING_ID_64(OBJECT_TYPE_PARTICLE_EMISSION_RATE, 0xa2def24dae19f975);
	uint32 emitters = db.property_index(cloud_id, STRING_ID_64("emitters", 0xa591cce7f2766de4));
	foreach (Guid? child in db.get_set(cloud_id, emitters))
		if (db.object_type(child) == rate)
			return true;

	return false;
}

public class ParticleTree : ObjectTree
{
	public ParticleTree(DatabaseEditor editor)
	{
		base(editor, SortMode.TYPE);
		set_object_aspect_func(particle_aspect);
		populate_set_menu.connect(on_populate_set_menu);

		// Only the particle tree restricts duplication and offers typed additions.
		var duplicate = new GLib.SimpleAction("duplicate", null);
		duplicate.activate.connect(on_duplicate);
		editor._action_group.add_action(duplicate);
		var add = new GLib.SimpleAction("add-set-type", new GLib.VariantType("(sss)"));
		add.activate.connect(on_add_set_type);
		editor._action_group.add_action(add);

		StringId64 name_key = STRING_ID_64("name", 0xd4c943cba60c270b);
		_database.set_aspect(STRING_ID_64(OBJECT_TYPE_PARTICLE_CLOUD, 0xf06595c4cf6acaa9)
			, name_key, particle_cloud_name_aspect
			);
		_database.set_aspect(STRING_ID_64(OBJECT_TYPE_PARTICLE_MAPPING, 0x38c91ee1a7fba545)
			, name_key, particle_mapping_name_aspect
			);
		_database.set_aspect(STRING_ID_64(OBJECT_TYPE_PARTICLE_EMISSION_RATE, 0xa2def24dae19f975)
			, name_key, particle_emitter_name_aspect
			);
		_database.set_aspect(STRING_ID_64(OBJECT_TYPE_PARTICLE_EMISSION_BURST, 0xd393aaba47576a5b)
			, name_key, particle_emitter_name_aspect
			);
		_database.set_aspect(STRING_ID_64(OBJECT_TYPE_PARTICLE_EMISSION_SUB, 0x99ca894f9adb144f)
			, name_key, particle_emitter_name_aspect
			);
		_database.set_aspect(STRING_ID_64(OBJECT_TYPE_PARTICLE_SCALE_KEY, 0xce37a2f6317e88f6)
			, name_key, particle_scale_key_name_aspect
			);
		_database.set_aspect(STRING_ID_64(OBJECT_TYPE_PARTICLE_OPACITY_KEY, 0x442c60f20ca09834)
			, name_key, particle_scale_key_name_aspect
			);
		_database.set_aspect(STRING_ID_64(OBJECT_TYPE_PARTICLE_RATE_KEY, 0x607da2dea8eddd77)
			, name_key, particle_scale_key_name_aspect
			);
		_database.set_aspect(STRING_ID_64(OBJECT_TYPE_PARTICLE_COLOR_KEY, 0x54432ee0c4868bc1)
			, name_key, particle_color_key_name_aspect
			);

		foreach (unowned ParticleOperation operation in PARTICLE_OPERATIONS)
			_database.set_aspect(StringId64(operation.type), name_key, particle_operation_name_aspect);
	}

	public void on_duplicate(GLib.SimpleAction action, GLib.Variant? param)
	{
		foreach (Guid? id in _database_editor._selection.data) {
			if (!can_duplicate(_database, id))
				return;
		}

		_database_editor.on_duplicate(action, param);
	}

	public void on_add_set_type(GLib.SimpleAction action, GLib.Variant? param)
	{
		Guid owner_id = Guid.parse((string)param.get_child_value(0));
		string set_name = (string)param.get_child_value(1);
		if (handles(owner_id, set_name))
			add_item(_database_editor, owner_id, set_name, (string)param.get_child_value(2));
	}

	public override SetRowKey set_row_key(StringId64 object_type, SetRowKey key)
	{
		if (object_type != STRING_ID_64(OBJECT_TYPE_PARTICLE_CLOUD, 0xf06595c4cf6acaa9))
			return key;

		unowned PropertyDefinition[] properties = _database.object_definition(object_type);
		if (properties[key.set_index].name == "update") {
			for (int i = 0; i < key.set_index; ++i)
				if (properties[i].name == "init")
					return SetRowKey(key.id, i);
		}

		return key;
	}

	public void particle_aspect(out int kind, out string icon_name, Guid id)
	{
		kind = 0;
		icon_name = IconTheme.LEVEL_OBJECT_UNIT;
		unowned string type = _database.type_name(_database.object_type(id));
		for (int i = 0; i < PARTICLE_OPERATIONS.length; ++i) {
			if (type == PARTICLE_OPERATIONS[i].type) {
				kind = i + 1;
				break;
			}
		}
	}

	public bool handles(Guid owner_id, string set_name)
	{
		if (!_database.is_alive(owner_id))
			return false;

		StringId64 type = _database.object_type(owner_id);
		if (set_name == "clouds")
			return type == STRING_ID_64(OBJECT_TYPE_PARTICLES, 0xa8193123526fad64);

		return type == STRING_ID_64(OBJECT_TYPE_PARTICLE_CLOUD, 0xf06595c4cf6acaa9)
			&& (set_name == "init" || set_name == "update" || set_name == "emitters");
	}

	public void append_item(GLib.Menu menu
		, Guid owner_id
		, string set_name
		, string type
		, string label
		)
	{
		GLib.MenuItem item = new GLib.MenuItem(label, null);
		item.set_action_and_target_value("database.add-set-type"
			, new GLib.Variant("(sss)", owner_id.to_string(), set_name, type)
			);
		menu.append_item(item);
	}

	public bool on_populate_set_menu(GLib.Menu menu, Guid owner_id, string set_name)
	{
		if (!handles(owner_id, set_name))
			return false;

		if (set_name == "clouds") {
			append_item(menu, owner_id, set_name, OBJECT_TYPE_PARTICLE_CLOUD, _("Cloud"));
			return true;
		}

		if (set_name == "emitters") {
			if (!particle_emission_rate_exists(_database, owner_id))
				append_item(menu
					, owner_id
					, set_name
					, OBJECT_TYPE_PARTICLE_EMISSION_RATE
					, _("Rate")
					);

			append_item(menu, owner_id, set_name, OBJECT_TYPE_PARTICLE_EMISSION_BURST, _("Burst"));
			append_item(menu
				, owner_id
				, set_name
				, OBJECT_TYPE_PARTICLE_EMISSION_SUB
				, _("Sub-emitter")
				);
			return true;
		}

		Guid[] existing = particle_operations(_database, owner_id);
		GLib.Menu?[] categories = new GLib.Menu?[PARTICLE_OPERATION_CATEGORIES.length];
		foreach (unowned ParticleOperation operation in PARTICLE_OPERATIONS) {
			if (operation.category == ParticleOperationCategory.CUSTOM
				&& particle_custom_channels(_database, owner_id).length == 0)
				continue;

			Guid current = existing[operation.group];
			if (current != GUID_ZERO && _database.object_type(current) == StringId64(operation.type))
				continue;

			int category = operation.category;
			if (category == ParticleOperationCategory.ROTATION
				|| category == ParticleOperationCategory.CUSTOM) {
				append_item(menu, owner_id, operation.phase, operation.type, _(operation.label));
				continue;
			}

			if (categories[category] == null) {
				GLib.Menu items = new GLib.Menu();
				categories[category] = items;
				if (current != GUID_ZERO) {
					items = new GLib.Menu();
					items.append_section(_("Replace"), categories[category]);
				}
				menu.append_submenu(_(PARTICLE_OPERATION_CATEGORIES[category]), items);
			}

			append_item(categories[category]
				, owner_id
				, operation.phase
				, operation.type
				, _(operation.label)
				);
		}

		return true;
	}

	public static bool can_duplicate(Database database, Guid id)
	{
		Guid owner = database.owner(id);
		StringId64 cloud = STRING_ID_64(OBJECT_TYPE_PARTICLE_CLOUD, 0xf06595c4cf6acaa9);
		if (owner == GUID_ZERO || database.object_type(owner) != cloud)
			return true;

		string type = database.type_name(database.object_type(id));
		ParticleOperationGroup group = particle_operation_group(type);
		return type != OBJECT_TYPE_PARTICLE_EMISSION_RATE
			&& type != OBJECT_TYPE_PARTICLE_INIT_CHANNEL
			&& (group == ParticleOperationGroup.INVALID
			|| group == ParticleOperationGroup.STACKABLE);
	}

	public static void add_item(DatabaseEditor editor, Guid owner_id, string set_name, string type)
	{
		Database database = editor._database;
		if (set_name == "clouds") {
			Database defaults = new Database(database._project);
			create_particle_object_types(defaults);
			Guid resource;
			LoadError err = defaults.add_from_resource_path(out resource, PARTICLE_TEMPLATE);
			if (err != LoadError.SUCCESS)
				return;

			StringId64 clouds = STRING_ID_64("clouds", 0x053e22567468ca4d);
			StringId64[] sets =
			{
				STRING_ID_64("channels", 0xc579d4daf43017c2),
				STRING_ID_64("init", 0x44181d1a66341876),
				STRING_ID_64("update", 0xb09bdf90e8a56b76),
			};

			Guid cloud = Guid.new_guid();
			database.create(cloud, STRING_ID_64(OBJECT_TYPE_PARTICLE_CLOUD, 0xf06595c4cf6acaa9));
			uint32 sources = defaults.property_index(resource, clouds);
			foreach (Guid? source in defaults.get_set(resource, sources)) {
				foreach (StringId64 set in sets) {
					uint32 items = defaults.property_index(source, set);
					foreach (Guid? item in defaults.get_set(source, items)) {
						Guid copy = Guid.new_guid();
						defaults.duplicate_one(item, copy, database);
						database.add_to_set(cloud, database.property_index(cloud, set), copy);
					}
				}

				break;
			}

			database.add_to_set(owner_id, database.property_index(owner_id, clouds), cloud);
			database.add_restore_point((int)ActionType.CREATE_OBJECTS, { cloud });
			return;
		}

		string channel_name = "";
		Guid current = GUID_ZERO;
		if (set_name == "init" || set_name == "update") {
			ParticleOperationGroup group = particle_operation_group(type, set_name);
			if (group == ParticleOperationGroup.INVALID)
				return;

			if (type == OBJECT_TYPE_PARTICLE_INIT_CHANNEL) {
				Guid?[] available = particle_custom_channels(database, owner_id);
				if (available.length == 0)
					return;

				StringId64 key = STRING_ID_64("name", 0xd4c943cba60c270b);
				uint32 property = database.property_index(available[0], key);
				channel_name = database.get_string(available[0], property);
			}

			current = particle_operations(database, owner_id)[group];
			if (current != GUID_ZERO && database.object_type(current) == StringId64(type))
				return;
		} else if (type == OBJECT_TYPE_PARTICLE_EMISSION_RATE) {
			if (particle_emission_rate_exists(database, owner_id))
				return;
		} else if (type != OBJECT_TYPE_PARTICLE_EMISSION_BURST
			&& type != OBJECT_TYPE_PARTICLE_EMISSION_SUB) {
			return;
		}

		if (current != GUID_ZERO)
			database.destroy(current);

		Guid id = Guid.new_guid();
		StringId64 type_id = StringId64(type);
		database.create(id, type_id);
		if (channel_name != "")
			database.set_string(id
				, database.property_index(id, STRING_ID_64("channel", 0x69de5123fa4a72cb))
				, channel_name
				);

		// Include both curve endpoints in the same undo step as their operation.
		Guid?[] created = { id };
		foreach (unowned PropertyDefinition def in database.object_definition(type_id)) {
			if (def.editor != PropertyEditorType.CURVE && def.editor != PropertyEditorType.GRADIENT)
				continue;

			uint32 set = database.property_index(id, StringId64(def.name));
			Guid start = Guid.new_guid();
			Guid end = Guid.new_guid();
			database.create(start, def.object_type);
			database.create(end, def.object_type);
			database.set_double(end
				, database.property_index(end, STRING_ID_64("time", 0x7b9caf6a2ec7c1b2))
				, 1.0
				);
			database.add_to_set(id, set, start);
			database.add_to_set(id, set, end);
			created = { start, end, id };
			break;
		}

		database.add_to_set(owner_id, database.property_index(owner_id, StringId64(set_name)), id);
		if (current != GUID_ZERO) {
			// A replacement changes both children's membership, including on undo.
			database.add_restore_point(ActionType.CHANGE_OBJECTS, { owner_id });
			editor.selection_set({ id });
		} else {
			database.add_restore_point(ActionType.CREATE_OBJECTS, created);
		}
	}
}

public class ParticleGrid : PropertyGrid
{
	public ParticleGrid(StringId64 type, DatabaseEditor editor)
	{
		base.from_object_type(type, editor._database, editor, GUID_ZERO, 0);
	}

	public override bool show_property(PropertyDefinition def)
	{
		return !def.hidden || def.name == "emission_duration";
	}

	public void set_field_visible(Gtk.Widget widget, bool visible)
	{
#if CROWN_GTK3
		if (!widget.no_show_all) {
			widget.show_all();
			widget.no_show_all = true;
		}
#endif
		widget.visible = visible;
	}

	public override void read_properties()
	{
		base.read_properties();
		if (_db == null || _id == GUID_ZERO || !_db.is_alive(_id))
			return;

		Database db = _db;
		if (_type == STRING_ID_64(OBJECT_TYPE_PARTICLE_CLOUD, 0xf06595c4cf6acaa9)) {
			InputField? duration = _widgets["emission_duration"];
			if (duration == null)
				return;

			Guid particles = db.owner(_id);
			bool targeted = false;
			if (particles != GUID_ZERO && db.is_alive(particles)) {
				StringId64 clouds = STRING_ID_64("clouds", 0x053e22567468ca4d);
				StringId64 emitters = STRING_ID_64("emitters", 0xa591cce7f2766de4);
				StringId64 target = STRING_ID_64("target_cloud", 0x3434539eebe05d6e);
				StringId64 sub
					= STRING_ID_64(OBJECT_TYPE_PARTICLE_EMISSION_SUB, 0x99ca894f9adb144f);
				uint32 set = db.property_index(particles, clouds);
				foreach (Guid? cloud in db.get_set(particles, set)) {
					uint32 items = db.property_index(cloud, emitters);
					foreach (Guid? emitter in db.get_set(cloud, items)) {
						if (db.object_type(emitter) != sub)
							continue;

						uint32 key = db.property_index(emitter, target);
						if (db.get_reference(emitter, key) == _id) {
							targeted = true;
							break;
						}
					}

					if (targeted)
						break;
				}
			}

			set_field_visible(duration, targeted);
			for (int row = 0; row < _rows; ++row) {
				if (get_child_at(1, row) != duration)
					continue;

				Gtk.Widget? label = get_child_at(0, row);
				if (label != null)
					set_field_visible(label, targeted);

				break;
			}

			return;
		}

		Guid cloud = db.owner(_id);
		uint32 key = db.property_index(_id, STRING_ID_64("channel", 0x69de5123fa4a72cb));
		string target = db.get_string(_id, key);
		InputEnum selector = (InputEnum)_widgets["channel"];
		selector.value_changed.disconnect(on_property_value_changed);
		selector.clear();

		string channel_type = "float";
		foreach (Guid? channel in particle_custom_channels(db, cloud, _id)) {
			uint32 name_key = db.property_index(channel, STRING_ID_64("name", 0xd4c943cba60c270b));
			string name = db.get_string(channel, name_key);
			selector.append(name, name);
			if (name == target) {
				uint32 type_key = db.property_index(channel
					, STRING_ID_64("type", 0xa21bd0e01ac8f01f)
					);
				channel_type = db.get_string(channel, type_key);
			}
		}

		selector.value = target;
		selector.value_changed.connect(on_property_value_changed);

		int components = channel_type == "Vector2" ? 2
			: channel_type == "Vector3" ? 3
			: channel_type == "Vector4" ? 4 : 1;
		string[] suffixes = { "x", "y", "z", "w" };
		for (int i = 0; i < suffixes.length; ++i) {
			InputField? minimum = _widgets["min_" + suffixes[i]];
			InputField? maximum = _widgets["max_" + suffixes[i]];
			if (minimum != null)
				set_field_visible(minimum, i < components);

			if (maximum != null)
				set_field_visible(maximum, i < components);
		}
	}
}

} /* namespace Crown */
