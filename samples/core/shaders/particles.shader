include = [
	"core/shaders/common.shader"
	"core/shaders/lighting.shader"
]

render_states = {
	particle = {
		inherit = "default"
		states = {
			cull_mode = "none"
			depth_write_enable = false
			blend_enable = true
			"defined(ADDITIVE)" = {
				blend_dst = "one"
			}
		}
	}
}

bgfx_shaders = {
	particles = {
		includes = [ "common" "lighting" "fog" ]
		varying = """
			vec2 v_texcoord0 : TEXCOORD0 = vec2(0.0, 0.0);
			vec4 v_color0 : COLOR0 = vec4(1.0, 1.0, 1.0, 1.0);
			vec3 v_normal : NORMAL = vec3(0.0, 0.0, 1.0);
			vec3 v_tangent : TANGENT = vec3(1.0, 0.0, 0.0);
			vec3 v_bitangent : BITANGENT = vec3(0.0, 1.0, 0.0);
			vec3 v_camera : TEXCOORD2 = vec3(0.0, 0.0, 0.0);
			vec3 v_world_pos : TEXCOORD3 = vec3(0.0, 0.0, 0.0);
			vec3 v_camera_pos : TEXCOORD4 = vec3(0.0, 0.0, 0.0);
			vec3 a_position : POSITION;
			vec2 a_texcoord0 : TEXCOORD0;
			vec4 i_data0 : TEXCOORD7;
			vec4 i_data1 : TEXCOORD6;
			vec4 i_data2 : TEXCOORD5;
		"""
		vs_input_output = """
			$input a_position, i_data0, i_data1
			$output v_color0
		#if defined(ALBEDO_MAP) || defined(EMISSION_MAP) \
		 || (!defined(NO_LIGHT) && (defined(NORMAL_MAP) || defined(RMA) || defined(AO_MAP) \
		 || defined(METALLIC_MAP) || defined(ROUGHNESS_MAP)))
		#	define PARTICLE_UV
			$input a_texcoord0
			$output v_texcoord0
		#endif
		#if !defined(NO_LIGHT) || !defined(NO_FOG)
			$output v_camera
		#endif
		#if !defined(NO_LIGHT)
			$output v_normal, v_world_pos, v_camera_pos
		#	if defined(NORMAL_MAP)
			$output v_tangent, v_bitangent
		#	endif
		#endif
		"""
		vs_code = """
		#if defined(VELOCITY_STRETCH)
			uniform vec4 u_velocity_stretch; // { val=0.1 min=0 label="Velocity Stretch" tooltip="Extend the particle by the distance it travels in this many seconds in the camera plane." }
		#endif

			vec4 particles_vertex(out vec4 color, out vec2 right, out vec2 up
				, vec2 corner, vec4 position_size, vec4 tint, vec4 motion
				)
			{
				vec4 pos = mul(u_modelView, vec4(position_size.xyz, 1.0));
				vec2 size = position_size.w * vec2(length(mul(u_modelView, vec4(1.0, 0.0, 0.0, 0.0)).xyz)
					, length(mul(u_modelView, vec4(0.0, 1.0, 0.0, 0.0)).xyz)
					);
			#if defined(ROTATION)
				right = vec2(cos(motion.w), sin(motion.w));
			#else
				right = vec2(1.0, 0.0);
			#endif
				up = vec2(-right.y, right.x);
				vec2 offset = (right * corner.x + up * corner.y) * size;
			#if defined(VELOCITY_ALIGNED) || defined(VELOCITY_STRETCH)
				vec2 velocity = mul(u_modelView, vec4(motion.xyz, 0.0)).xy;
				float speed = length(velocity);
				if (speed > 0.00001) {
					// Keep rotation relative to the projected direction of travel.
					up = (right * velocity.x + up * velocity.y) / speed;
					right = vec2(up.y, -up.x);
			#	if defined(VELOCITY_STRETCH)
					size.y += speed * u_velocity_stretch.x;
			#	endif
					offset = right * (corner.x * size.x) + up * (corner.y * size.y);
				}
			#endif
				pos.xy += offset;
				color = toLinearAccurate(tint);
				return pos;
			}

			// The including shader supplies the UV transform.
			vec2 particle_uv(vec2 uv, vec4 data);

			void main()
			{
				vec2 right, up;
				vec4 pos = particles_vertex(v_color0, right, up, a_position.xy, i_data0, i_data1, i_data2);
				gl_Position = mul(u_proj, pos);
			#if defined(PARTICLE_UV)
				v_texcoord0 = particle_uv(a_texcoord0, i_data2);
			#endif
			#if !defined(NO_LIGHT)
				v_world_pos = mul(u_invView, pos).xyz;
				v_camera_pos = mul(u_invView, vec4(0.0, 0.0, 0.0, 1.0)).xyz;
				v_camera = v_camera_pos - v_world_pos;
				v_normal = normalize(mul(u_invView, vec4(0.0, 0.0, 1.0, 0.0)).xyz);
			#	if defined(NORMAL_MAP)
				v_tangent = normalize(mul(u_invView, vec4(right, 0.0, 0.0)).xyz);
				v_bitangent = normalize(mul(u_invView, vec4(up, 0.0, 0.0)).xyz);
			#	endif
			#elif !defined(NO_FOG)
				v_camera = -pos.xyz;
			#endif
			}
		"""
		fs_input_output = """
			$input v_color0
		#if defined(ALBEDO_MAP) || defined(EMISSION_MAP) \
		 || (!defined(NO_LIGHT) && (defined(NORMAL_MAP) || defined(RMA) || defined(AO_MAP) \
		 || defined(METALLIC_MAP) || defined(ROUGHNESS_MAP)))
		#	define PARTICLE_UV
			$input v_texcoord0
		#endif
		#if !defined(NO_LIGHT) || !defined(NO_FOG)
			$input v_camera
		#endif
		#if !defined(NO_LIGHT)
			$input v_normal, v_world_pos, v_camera_pos
		#	if defined(NORMAL_MAP)
			$input v_tangent, v_bitangent
		#	endif
		#endif
		"""
		fs_code = """
		#if defined(ALBEDO_MAP)
			SAMPLER2D(u_albedo_map, 0); // { label="Albedo Map" tooltip="Texture supplying the particle base color." }
		#endif
		#if !defined(NO_LIGHT)
			uniform vec4 u_albedo; // { val=[1 1 1] label="Albedo" tooltip="Base color multiplied with the particle color." editor="color" }
		#	if defined(NORMAL_MAP)
			SAMPLER2D(u_normal_map, 1); // { label="Normal Map" tooltip="Texture supplying tangent-space particle normals." }
		#	endif
		#	if defined(RMA)
			SAMPLER2D(u_rma_map, 2); // { label="RMA Map" tooltip="Texture supplying roughness, metallic and ambient occlusion in RGB." }
		#	else
		#		if defined(METALLIC_MAP)
			SAMPLER2D(u_metallic_map, 2); // { label="Metallic Map" tooltip="Texture supplying the particle metallic factor." }
		#		else
			uniform vec4 u_metallic; // { val=0 min=0 max=1 label="Metallic" tooltip="Metallic factor from zero for dielectrics to one for metals." }
		#		endif
		#		if defined(ROUGHNESS_MAP)
			SAMPLER2D(u_roughness_map, 3); // { label="Roughness Map" tooltip="Texture supplying the particle roughness." }
		#		else
			uniform vec4 u_roughness; // { val=1 min=0 max=1 label="Roughness" tooltip="Surface roughness from zero for smooth to one for rough." }
		#		endif
		#		if defined(AO_MAP)
			SAMPLER2D(u_ao_map, 4); // { label="Ambient Occlusion Map" tooltip="Texture supplying particle ambient occlusion." }
		#		endif
		#	endif
		#endif
		#if defined(EMISSION_MAP)
			SAMPLER2D(u_emission_map, 5); // { label="Emission Map" tooltip="Texture supplying the emitted particle color." }
		#elif defined(EMISSION)
			uniform vec4 u_emission_color; // { val=[0 0 0] label="Emission Color" tooltip="Color emitted by the particle." editor="color" }
		#endif
		#if defined(EMISSION) || defined(EMISSION_MAP)
			uniform vec4 u_emission_intensity; // { val=1 min=0 label="Emission Intensity" tooltip="Multiplier applied to the emitted color." }
		#endif

			vec4 particles(vec2 uv, vec4 color
			#if !defined(NO_LIGHT) || !defined(NO_FOG)
				, vec3 camera
			#endif
			#if !defined(NO_LIGHT)
				, vec3 billboard_normal, vec3 world_pos, vec3 camera_pos
			#	if defined(NORMAL_MAP)
				, vec3 tangent, vec3 bitangent
			#	endif
			#endif
				)
			{
				vec4 albedo = color;
			#if defined(ALBEDO_MAP)
				albedo *= texture2D(u_albedo_map, uv);
			#endif
			#if defined(EMISSION_MAP)
				vec3 emission = u_emission_intensity.r * texture2D(u_emission_map, uv).rgb;
			#elif defined(EMISSION)
				vec3 emission = u_emission_intensity.r * u_emission_color.rgb;
			#else
				vec3 emission = vec3_splat(0.0);
			#endif
			#if defined(NO_LIGHT)
				vec3 radiance = albedo.rgb + emission;
			#else
				albedo.rgb *= u_albedo.rgb;
				vec3 normal = normalize(billboard_normal);
			#	if defined(NORMAL_MAP)
				vec2 xy = -1.0 + 2.0 * texture2DBc5(u_normal_map, uv);
				float z = sqrt(max(0.0, 1.0 - dot(xy, xy)));
				vec3 n = normalize(xy.x * tangent + xy.y * bitangent + z * normal);
			#	else
				vec3 n = normal;
			#	endif
			#	if defined(RMA)
				vec3 rma = texture2D(u_rma_map, uv).rgb;
				float roughness = rma.r;
				float metallic = rma.g;
				float ao = rma.b;
			#	else
			#		if defined(METALLIC_MAP)
				float metallic = texture2D(u_metallic_map, uv).r;
			#		else
				float metallic = u_metallic.r;
			#		endif
			#		if defined(ROUGHNESS_MAP)
				float roughness = texture2D(u_roughness_map, uv).r;
			#		else
				float roughness = u_roughness.r;
			#		endif
			#		if defined(AO_MAP)
				float ao = texture2D(u_ao_map, uv).r;
			#		else
				float ao = 1.0;
			#		endif
			#	endif
				// Shade in world space so only normal-mapped particles need a tangent frame.
				mat3 identity = mtxFromCols(vec3(1.0, 0.0, 0.0), vec3(0.0, 1.0, 0.0), vec3(0.0, 0.0, 1.0));
				vec3 f0 = mix(vec3_splat(0.04), albedo.rgb, metallic);
				vec3 radiance = calc_lighting(identity, n, normal, normalize(camera)
					, world_pos, camera, camera_pos, world_pos
					, albedo.rgb, metallic, roughness, ao, emission, f0);
			#endif
			#if !defined(NO_FOG)
				radiance = apply_fog(radiance, length(camera));
			#endif
			#if !defined(NO_LIGHT) || defined(EMISSION) || defined(EMISSION_MAP)
				radiance = clamp(radiance, -65504.0, 65504.0);
			#endif
				return vec4(radiance, albedo.a);
			}

			void main()
			{
			#if defined(PARTICLE_UV)
				vec2 uv = v_texcoord0;
			#else
				vec2 uv = vec2_splat(0.0);
			#endif
				gl_FragColor = particles(uv, v_color0
				#if !defined(NO_LIGHT) || !defined(NO_FOG)
					, v_camera
				#endif
				#if !defined(NO_LIGHT)
					, v_normal, v_world_pos, v_camera_pos
				#	if defined(NORMAL_MAP)
					, v_tangent, v_bitangent
				#	endif
				#endif
					);
			}
		"""
	}

	particle = {
		includes = [ "particles" ]
		samplers = {
			u_albedo_map = { sampler_state = "clamp_point" }
			u_normal_map = { sampler_state = "clamp_point" }
			u_metallic_map = { sampler_state = "clamp_point" }
			u_roughness_map = { sampler_state = "clamp_point" }
			u_ao_map = { sampler_state = "clamp_point" }
			u_emission_map = { sampler_state = "clamp_point" }
			u_rma_map = { sampler_state = "clamp_point" }
		}
		vs_input_output = """
		#if defined(ROTATION) || defined(VELOCITY_ALIGNED) || defined(VELOCITY_STRETCH)
			$input i_data2
		#else
		#	define i_data2 vec4_splat(0.0)
		#endif
		"""
		vs_code = """
			vec2 particle_uv(vec2 uv, vec4 data)
			{
				return uv;
			}
		"""
	}
}
