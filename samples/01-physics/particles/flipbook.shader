include = [ "core/shaders/particles.shader" ]

bgfx_shaders = {
	particle_flipbook = {
		includes = [ "particles" "flipbook" ]
		samplers = {
			u_albedo_map = { sampler_state = "clamp_anisotropic" }
		}
		vs_input_output = """
			$input i_data2
		"""
		vs_code = """
		#if defined(ALBEDO_MAP)
			uniform vec4 u_frame_grid; // { val=[1 1] min=1 label="Frame Grid" tooltip="Columns and rows in each flipbook." }
			uniform vec4 u_frame_rate; // { val=12 min=0 label="Frames Per Second" }
			uniform vec4 u_flipbook_count; // { val=1 min=1 label="Flipbook Count" tooltip="Number of flipbooks packed side by side." }

			vec2 particle_uv(vec2 uv, vec4 data)
			{
				uv.y = 1.0 - uv.y;
				uv = flipbook_uv(uv, int(u_frame_grid.x), int(u_frame_grid.y), u_frame_rate.x, u_time);
				// Each particle selects a flipbook with i_data2.x.
				uv.x = (data.x + uv.x) / u_flipbook_count.x;
				return uv;
			}
		#endif
		"""
	}
}

shaders = {
	particle_flipbook = {
		defines = {
			NO_LIGHT = { label="Unlit" tooltip="Render without scene lighting." }
			NO_FOG = { label="Disable Fog" tooltip="Render without scene fog." }
			ROTATION = { label="Rotation" tooltip="Rotate each particle by its angle in radians." }
			ALBEDO_MAP = { label="Albedo Map" tooltip="Multiply particle color by the flipbook texture." }
			ADDITIVE = { label="Additive" tooltip="Add particle color to the scene, weighted by opacity." }
		}
		bgfx_shader = "particle_flipbook"
		render_state = "particle"
	}
}
