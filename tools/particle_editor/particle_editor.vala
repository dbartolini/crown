/*
 * Copyright (c) 2012-2026 Daniele Bartolini et al.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

namespace Crown
{
///
public delegate void ParticleEditorSaveCallback();

public class ParticleEditor : Gtk.ApplicationWindow
{
	// Data
	public LevelEditorApplication _application;
	public DatabaseEditor _database_editor;
	public Database _database;
	public RuntimeInstance _runtime;
	public uint32 _preview_generation;
	public string _particles_name;
	public string? _particles_path;
	public Guid _particles_id;
	public string _pending_name;
	public ParticleEditorSaveCallback? _continuation;

	// Widgets
	public EditorViewport _editor_viewport;
	public ObjectTree _objects_tree;
	public ObjectProperties _objects_properties;
	public Gtk.ProgressBar _timebar;
	public SaveResourceDialog? _save_dialog;
	public Gtk.Dialog? _confirm_dialog;

	// Signals
	///
	public signal void saved();

	public ParticleEditor(LevelEditorApplication application
		, PreferencesDialog preferences
		, DataCompiler data_compiler
		, Project project
		, string boot_dir
		, string console_addr
		, uint16 console_port
		)
	{
		GLib.Object(application: application);

		_application = application;
		_database = new Database(project);
		uint32 undo_size = (uint32)preferences._undo_redo_max_size.value * 1024 * 1024;
		_database_editor = new DatabaseEditor(undo_size, _database);
		this.insert_action_group("database", _database_editor._action_group);

		_database.objects_created.connect(on_objects_created);
		_database.objects_destroyed.connect(on_objects_destroyed);
		_database.objects_changed.connect(on_objects_changed);

		_database_editor.load_types();
		create_particle_object_types(_database);

		_objects_tree = new ParticleTree(_database_editor);
		_database.objects_created.connect(_objects_tree.on_objects_created);
		_database.objects_destroyed.connect(_objects_tree.on_objects_destroyed);
		_database.objects_changed.connect(_objects_tree.on_objects_changed);

		_objects_properties = new ObjectProperties(_database_editor);
		_objects_properties.set_max_subobject_depth(0);
		StringId64 cloud = STRING_ID_64(OBJECT_TYPE_PARTICLE_CLOUD, 0xf06595c4cf6acaa9);
		StringId64 init = STRING_ID_64(OBJECT_TYPE_PARTICLE_INIT_CHANNEL, 0x040e95defe20e254);
		_objects_properties.register_object_type(cloud, new ParticleGrid(cloud, _database_editor));
		_objects_properties.register_object_type(init, new ParticleGrid(init, _database_editor));

		_editor_viewport = new EditorViewport("particle_editor"
			, data_compiler
			, _database_editor
			, project
			, boot_dir
			, console_addr
			, console_port
			, preferences
			, ViewportRenderMode.CONTINUOUS
			);
		this.insert_action_group("viewport", _editor_viewport._action_group);
		_runtime = _editor_viewport._runtime;
		_runtime.connected.connect(on_editor_connected);
		_runtime.message_received.connect(on_message_received);
		_runtime.disconnected.connect(on_editor_disconnected);
		_runtime.disconnected_unexpected.connect(on_editor_disconnected);
		_database_editor.selection_changed.connect(update_bounds);

		_timebar = new Gtk.ProgressBar();
		_timebar.halign = Gtk.Align.FILL;
		_timebar.valign = Gtk.Align.END;
		_timebar.margin_bottom = 8;
		_timebar.show_text = true;
#if CROWN_GTK3
		_timebar.no_show_all = true;
#else
		_timebar.can_target = false;
#endif
		_timebar.visible = false;
		_editor_viewport._overlay.add_overlay(_timebar);
#if CROWN_GTK3
		_editor_viewport._overlay.set_overlay_pass_through(_timebar, true);
#endif

		Gtk.Button save_button = new Gtk.Button.with_label(_("Save & Reload"));
		Gtk.Button play = new Gtk.Button.with_label(_("Play"));
		Gtk.Button restart = new Gtk.Button.with_label(_("Restart"));
		save_button.clicked.connect(on_save_clicked);
		play.clicked.connect(on_play_clicked);
		restart.clicked.connect(on_restart_clicked);

		Gtk.HeaderBar header_bar = new Gtk.HeaderBar();
		header_bar.pack_end(save_button);
		GLib.Menu menu = new GLib.Menu();
		menu.append_submenu(_("Edit"), make_database_editor_menu());

		Gtk.Paned inspector = new Gtk.Paned(Gtk.Orientation.VERTICAL);
		Gtk.Paned paned = new Gtk.Paned(Gtk.Orientation.HORIZONTAL);
		Gtk.Box box = new Gtk.Box(Gtk.Orientation.VERTICAL, 0);
#if CROWN_GTK3
		save_button.get_style_context().add_class("suggested-action");
		header_bar.title = _("Particle Editor");
		header_bar.show_close_button = true;
		header_bar.pack_start(new Gtk.MenuBar.from_model(menu));

		const bool RESIZE = true;
		const bool NO_SHRINK = false;
		inspector.pack1(_objects_tree, RESIZE, NO_SHRINK);
		inspector.pack2(_objects_properties, RESIZE, NO_SHRINK);
		paned.pack1(_editor_viewport, RESIZE, NO_SHRINK);
		paned.pack2(inspector, !RESIZE, NO_SHRINK);
		box.pack_start(paned);
		this.add(box);
		this.delete_event.connect(on_close_request);
#else
		save_button.add_css_class("suggested-action");
		header_bar.title_widget = new Gtk.Label(_("Particle Editor"));
		header_bar.show_title_buttons = true;
		this.show_menubar = false;

		inspector.set_start_child(_objects_tree);
		inspector.set_end_child(_objects_properties);
		paned.set_start_child(_editor_viewport);
		paned.set_end_child(inspector);
		paned.resize_start_child = true;
		paned.shrink_start_child = false;
		paned.resize_end_child = false;
		paned.shrink_end_child = false;
		paned.vexpand = true;
		box.append(new Gtk.PopoverMenuBar.from_model(menu));
		box.append(paned);
		this.set_child(box);
		this.close_request.connect(on_close_request);
#endif /* if CROWN_GTK3 */
		header_bar.pack_start(play);
		header_bar.pack_start(restart);
		this.title = _("Particle Editor");
		this.set_titlebar(header_bar);
		this.set_default_size(1280, 720);
		paned.set_position(920);

		reset();
		_editor_viewport.restart_runtime.begin();
	}

	public void on_play_clicked()
	{
		preview("play");
	}

	public void on_restart_clicked()
	{
		preview("restart");
	}

	public void on_editor_connected(RuntimeInstance ri, string address, int port)
	{
		update_bounds();
		preview("restart");
	}

	public void on_editor_disconnected(RuntimeInstance ri)
	{
		++_preview_generation;
		_timebar.visible = false;
	}

	public void on_message_received(RuntimeInstance ri, ConsoleClient client, uint8[] json)
	{
		try {
			var msg = (GLib.HashTable<string, GLib.Value?>)JSON.decode(json);
			string type = (string)msg["type"];
			if (type != "particle_preview_time") {
				_application.handle_message(ri, client, type, msg);
				return;
			}

			// Ignore messages queued before a restart or disconnect.
			if (number_as_double(msg["generation"]) != _preview_generation)
				return;

			if (!(bool)msg["active"]) {
				_timebar.visible = false;
				return;
			}

			double time = number_as_double(msg["time"]);
			double lifetime = number_as_double(msg["lifetime"]);
			if (lifetime <= 0.0)
				return;

			_timebar.set_fraction(double.max(0.0, double.min(time / lifetime, 1.0)));
			_timebar.set_text(_("%.3f / %.3f s").printf(time, lifetime));
			_timebar.visible = true;
		} catch (JsonSyntaxError e) {
			loge(e.message);
		}
	}

	public void preview(string action)
	{
		if (_particles_id == GUID_ZERO || !_runtime.is_connected())
			return;

		++_preview_generation;
		if (action == "restart")
			_timebar.visible = false;

		_runtime.send_script("ParticlePreview:%s(\"%s\", %u)".printf(action
			, escape_json(_particles_name)
			, _preview_generation
			));
	}

	public void update_bounds()
	{
		if (_particles_id == GUID_ZERO || !_runtime.is_connected())
			return;

		// Nested selections use their owning cloud's bounds.
		Guid?[]? clouds = null;
		if (_database_editor._selection.length == 1) {
			Guid id = _database_editor._selection[0];
			StringId64 cloud_type = STRING_ID_64(OBJECT_TYPE_PARTICLE_CLOUD, 0xf06595c4cf6acaa9);
			while (id != GUID_ZERO && id != _particles_id && _database.is_alive(id)) {
				if (_database.object_type(id) == cloud_type) {
					clouds = { id };
					break;
				}
				id = _database.owner(id);
			}
		}

		if (clouds == null) {
			StringId64 key = STRING_ID_64("clouds", 0x053e22567468ca4d);
			clouds = _database.get_set(_particles_id, _database.property_index(_particles_id, key));
		}
		if (clouds.length == 0) {
			_runtime.send_script("LevelEditor:set_bounds()");
			return;
		}

		Vector3 min = VECTOR3_MAX;
		Vector3 max = VECTOR3_MIN;
		StringId64 bounds_min = STRING_ID_64("bounds_min", 0x0424510e82d7c38b);
		StringId64 bounds_max = STRING_ID_64("bounds_max", 0xa5ce3ec0993dc215);
		foreach (Guid? cloud in clouds) {
			uint32 lo = _database.property_index(cloud, bounds_min);
			uint32 hi = _database.property_index(cloud, bounds_max);
			Vector3 a = _database.get_vector3(cloud, lo, Vector3(-1.0, -1.0, -1.0));
			Vector3 b = _database.get_vector3(cloud, hi, VECTOR3_ONE);
			min.x = double.min(min.x, a.x);
			min.y = double.min(min.y, a.y);
			min.z = double.min(min.z, a.z);
			max.x = double.max(max.x, b.x);
			max.y = double.max(max.y, b.y);
			max.z = double.max(max.z, b.z);
		}

		_runtime.send_script("LevelEditor:set_bounds(%s, %s)".printf(Lua.vector3(min)
			, Lua.vector3(max)
			));
	}

	public void update_window_title()
	{
		string title = "";

		if (_database.changed())
			title += " • ";

		title += _particles_id == GUID_ZERO ? "unnamed" : _particles_name;
		title += " - ";
		title += CROWN_EDITOR_NAME;

		if (this.title != title)
			this.title = title;
	}

	public void reset()
	{
		_database.reset();
		_particles_name = "";
		_particles_path = null;
		_particles_id = GUID_ZERO;
	}

	public bool do_save(string path)
	{
		if (_particles_id == GUID_ZERO)
			return false;

		string display_name = _particles_name;
		string filename = _database._project.resource_filename(path);
		string? resource_name = ResourceId.name(ResourceId.normalize(filename));
		if (resource_name != null)
			display_name = resource_name;

		if (_database.save(path, _particles_id) != 0) {
			_particles_path = null;
			Gtk.MessageDialog md = new Gtk.MessageDialog(this
				, Gtk.DialogFlags.MODAL
				, Gtk.MessageType.WARNING
				, Gtk.ButtonsType.NONE
				, _("Unable to save object '%s'").printf(display_name)
				);
			md.add_button(_("_Ok"), Gtk.ResponseType.OK);
			md.set_default_response(Gtk.ResponseType.OK);
			md.response.connect(md.destroy);
#if CROWN_GTK3
			md.show_all();
#else
			md.show();
#endif
			update_window_title();
			return false;
		}

		_particles_name = display_name;
		_particles_path = path;
		saved();
		update_window_title();
		return true;
	}

	public void on_save_clicked()
	{
		if (_particles_id == GUID_ZERO)
			return;

		if (_save_dialog != null) {
			_save_dialog.present();
			return;
		}

		if (_particles_path != null) {
			ParticleEditorSaveCallback? continuation = (owned)_continuation;
			if (do_save(_particles_path) && continuation != null)
				continuation();

			return;
		}

		string current_name = _particles_name == "" ? "" : GLib.Path.get_basename(_particles_name);
		_save_dialog = new SaveResourceDialog(_("Save As...")
			, this
			, OBJECT_TYPE_PARTICLES
			, current_name
			, _database._project
			);
		_save_dialog.safer_response.connect(on_save_dialog_response);
		_save_dialog.show();
	}

	public void on_save_dialog_response(int response_id, string? path)
	{
		SaveResourceDialog dialog = (owned)_save_dialog;
		ParticleEditorSaveCallback? continuation = (owned)_continuation;
		dialog.destroy();

		if (response_id == Gtk.ResponseType.ACCEPT && path != null && do_save(path)
			&& continuation != null)
			continuation();
	}

	public void on_objects_created(Guid?[] object_ids, uint32 flags)
	{
		_objects_tree.set_object(_particles_id);
		if ((flags& ActionTypeFlags.FROM_OBJECTS_SET_EDITOR) != 0) {
			_objects_properties.read_selection(_database_editor._selection.data);
			update_bounds();
		} else {
			Guid last_created = object_ids[object_ids.length - 1];
			_database_editor.selection_set({ last_created });
		}

		update_window_title();
	}

	public void on_objects_destroyed(Guid?[] object_ids, uint32 flags = 0)
	{
		_objects_tree.set_object(_particles_id);
		_database_editor.selection_set({ _particles_id });
		update_window_title();
	}

	public void on_objects_changed(Guid?[] object_ids, uint32 flags = 0)
	{
		_objects_tree.set_object(_particles_id);
		// Undo and redo can replace the selected operation with another type.
		if (_database_editor._selection.length == 1
			&& !_database.is_alive(_database_editor._selection[0])) {
			_database_editor.selection_set(object_ids);
		} else {
			_objects_properties.read_selection(_database_editor._selection.data);
			update_bounds();
		}
		update_window_title();
	}

	public void set_particles(string name)
	{
		if (_particles_name == name)
			return;

		if (_confirm_dialog == null && _save_dialog == null)
			_pending_name = name;
		confirm_changes(load_pending_particles);
	}

	public void load_pending_particles()
	{
		string name = _pending_name;

		string resource_path = ResourceId.path(OBJECT_TYPE_PARTICLES, name);
		_particles_name = name;
		_particles_path = _database._project.absolute_path(resource_path);

		LoadError err = _database.load_from_path(out _particles_id, _particles_path, resource_path);
		if (err == LoadError.NOT_FOUND) {
			UndoRedo? undo_redo = _database.disable_undo();
			_particles_id = Guid.new_guid();
			_database.create(_particles_id
				, STRING_ID_64(OBJECT_TYPE_PARTICLES, 0xa8193123526fad64)
				);
			_database.set_name(_particles_id, GLib.Path.get_basename(name));
			_database.restore_undo(undo_redo);
		} else if (err != LoadError.SUCCESS) {
			return;
		}

		_objects_tree.set_object(_particles_id);
		_database_editor.selection_set({ _particles_id });
		update_window_title();
		preview("restart");
	}

	public void confirm_changes(owned ParticleEditorSaveCallback continuation)
	{
		if (_confirm_dialog != null) {
			_confirm_dialog.present();
			return;
		}

		if (_save_dialog != null) {
			_save_dialog.present();
			return;
		}

		if (!_database.changed()) {
			continuation();
			return;
		}

		_continuation = (owned)continuation;
		_confirm_dialog = new_resource_changed_dialog(this, _particles_name);
		_confirm_dialog.response.connect(on_confirm_response);
#if CROWN_GTK3
		_confirm_dialog.show_all();
#else
		_confirm_dialog.present();
#endif
	}

	public void on_confirm_response(int response_id)
	{
		Gtk.Dialog dialog = (owned)_confirm_dialog;
		dialog.destroy();

		if (response_id == Gtk.ResponseType.YES) {
			on_save_clicked();
		} else {
			ParticleEditorSaveCallback continuation = (owned)_continuation;
			if (response_id == Gtk.ResponseType.NO)
				continuation();
		}
	}

	public void close_and_unload()
	{
		_continuation = null;
		if (_confirm_dialog != null) {
			_confirm_dialog.destroy();
			_confirm_dialog = null;
		}

		if (_save_dialog != null) {
			_save_dialog.destroy();
			_save_dialog = null;
		}

		this.hide();
		++_preview_generation;
		_timebar.visible = false;
		if (_runtime.is_connected())
			_runtime.send_script("ParticlePreview:clear(%u)".printf(_preview_generation));

		reset();
		_database_editor.selection_read({});
		_objects_tree.set_object(GUID_ZERO);
		_objects_properties.set_object(GUID_ZERO);
		update_window_title();
	}

#if CROWN_GTK3
	public bool on_close_request(Gdk.EventAny event)
#else
	public bool on_close_request()
#endif
	{
		confirm_changes(close_and_unload);
		return Gdk.EVENT_STOP;
	}
}

} /* namespace Crown */
