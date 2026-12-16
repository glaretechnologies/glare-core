
in highp vec3 normal_cs;
in highp vec3 normal_ws;
in highp vec3 pos_cs;
#if GENERATE_PLANAR_UVS
in highp vec3 pos_os;
#endif
in highp vec3 pos_ws;
in highp vec2 texture_coords;
in highp vec3 cam_to_pos_ws;
flat in ivec4 light_indices_0;
flat in ivec4 light_indices_1;

uniform sampler2DShadow dynamic_depth_tex;
uniform sampler2DShadow static_depth_tex;
uniform sampler2D specular_env_tex;
uniform sampler2D fbm_tex;
uniform sampler2D cirrus_tex;


//----------------------------------------------------------------------------------------------------------------------------
#if OB_AND_MAT_DATA_GPU_RESIDENT

#if USE_MULTIDRAW_ELEMENTS_INDIRECT
flat in int material_index; // Per-draw material index from the vertex shader (gl_DrawID is not available in fragment shaders)
#define MAT_INDEX material_index
#else
// Read the material index directly from the per-draw uniform block, so the compiler knows it is dynamically uniform.
UBO_LAYOUT(OB_JOINT_AND_MAT_INDICES_UBO_BINDING_POINT_INDEX) uniform ObJointAndMatIndices
{
	ObJointAndMatIndicesStruct ob_joint_and_mat_indices;
};
#define MAT_INDEX ob_joint_and_mat_indices.material_index
#endif


SSBO_LAYOUT(PHONG_DATA_SSBO_BINDING_POINT_INDEX) readonly buffer PhongUniforms
{
	MaterialData material_data[];
};

#define MAT_UNIFORM					material_data[MAT_INDEX]

#define DIFFUSE_TEX					MAT_UNIFORM.diffuse_tex
#define EMISSION_TEX				MAT_UNIFORM.emission_tex

//----------------------------------------------------------------------------------------------------------------------------
#else // else if !OB_AND_MAT_DATA_GPU_RESIDENT:


UBO_LAYOUT(PHONG_UBO_BINDING_POINT_INDEX) uniform PhongUniforms
{
	MaterialData matdata;

} mat_data;

#define MAT_UNIFORM mat_data.matdata


#if !USE_BINDLESS_TEXTURES
uniform sampler2D diffuse_tex;
uniform sampler2D emission_tex;
#endif


#if USE_BINDLESS_TEXTURES
#define DIFFUSE_TEX  MAT_UNIFORM.diffuse_tex
#define EMISSION_TEX MAT_UNIFORM.emission_tex
#else
#define DIFFUSE_TEX  diffuse_tex
#define EMISSION_TEX emission_tex
#endif

#endif // end if !OB_AND_MAT_DATA_GPU_RESIDENT
//----------------------------------------------------------------------------------------------------------------------------

#if USE_SSBOS
SSBO_LAYOUT(LIGHT_DATA_SSBO_BINDING_POINT_INDEX) readonly buffer LightDataStorage
{
	LightData light_data[];
};
#else
layout (std140) uniform LightDataStorage
{
	LightData light_data[256];
};
#endif


#if ORDER_INDEPENDENT_TRANSPARENCY
// Various outputs for order-independent transparency.
layout(location = 0) out vec4 transmittance_out;
layout(location = 1) out vec4 accum_out; // Emitted and in-scattered spectral radiance
#else
layout(location = 0) out vec4 colour_out;
#endif




void main()
{
	highp vec3 use_normal_cs;
	highp vec3 use_normal_ws;
	highp vec2 use_texture_coords = texture_coords;
	if((MAT_UNIFORM.flags & HAVE_SHADING_NORMALS_FLAG) != 0)
	{
		use_normal_cs = normal_cs;
		use_normal_ws = normal_ws;
	}
	else
	{
		highp vec3 dp_dx = dFdx(pos_cs);
		highp vec3 dp_dy = dFdy(pos_cs); 
		highp vec3 N_g = normalize(cross(dp_dx, dp_dy)); 
		use_normal_cs = N_g;

#if GENERATE_PLANAR_UVS
		// For voxels: Compute texture coords based on object-space geometric normal.
		dp_dx = dFdx(pos_os);
		dp_dy = dFdy(pos_os);
		highp vec3 N_g_os = cross(dp_dx, dp_dy);

		if(abs(N_g_os.x) > abs(N_g_os.y) && abs(N_g_os.x) > abs(N_g_os.z))
		{
			use_texture_coords.x = pos_os.y;
			use_texture_coords.y = pos_os.z;
			if(N_g_os.x < 0.0)
				use_texture_coords.x = -use_texture_coords.x;
		}
		else if(abs(N_g_os.y) > abs(N_g_os.x) && abs(N_g_os.y) > abs(N_g_os.z))
		{
			use_texture_coords.x = pos_os.x;
			use_texture_coords.y = pos_os.z;
			if(N_g_os.y > 0.0)
				use_texture_coords.x = -use_texture_coords.x;
		}
		else
		{
			use_texture_coords.x = pos_os.x;
			use_texture_coords.y = pos_os.y;
			if(N_g_os.z < 0.0)
				use_texture_coords.x = -use_texture_coords.x;
		}
#endif
		// Compute world-space geometric normal.
		dp_dx = dFdx(pos_ws);
		dp_dy = dFdy(pos_ws);
		N_g = cross(dp_dx, dp_dy);
		use_normal_ws = N_g;
	}

	highp vec2 main_tex_coords = MAT_UNIFORM.texture_upper_left_matrix_col0 * use_texture_coords.x + MAT_UNIFORM.texture_upper_left_matrix_col1 * use_texture_coords.y + MAT_UNIFORM.texture_matrix_translation;

	vec3 emission_col = vec3(MAT_UNIFORM.emission_colour_r, MAT_UNIFORM.emission_colour_g, MAT_UNIFORM.emission_colour_b);
#if SDF_TEXT
	float half_w = (fwidth(main_tex_coords.x) + fwidth(main_tex_coords.y)) * 30.0f;
	float dist_field_tex_val = texture(DIFFUSE_TEX, main_tex_coords).w;
	float sdf_alpha = smoothstep(0.5f - half_w, 0.5f + half_w, dist_field_tex_val);
	emission_col *= sdf_alpha;
#else
	if((MAT_UNIFORM.flags & HAVE_EMISSION_TEX_FLAG) != 0)
		emission_col *= texture(EMISSION_TEX, main_tex_coords).xyz;
#endif

	highp vec4 col;
#if !ORDER_INDEPENDENT_TRANSPARENCY
	highp float alpha; // highp: sun specular can exceed the fp16 max (65504).
#endif
	if((MAT_UNIFORM.flags & IS_HOLOGRAM_FLAG) != 0)
	{
		col = vec4(emission_col, 0.0);
#if ORDER_INDEPENDENT_TRANSPARENCY
		transmittance_out = vec4(1, 1, 1, 1);
#else
		alpha = 0.0; // For completely additive blending (hologram shader), we don't multiply by alpha in the fragment shader, and set a fragment colour with alpha = 0, so dest factor = 1 - 0 = 1.
#endif
	}
	else
	{
		highp vec3 unit_normal_cs = normalize(use_normal_cs);

		highp vec3 frag_to_cam = normalize(-pos_cs);

		highp vec3 unit_normal_ws = normalize(use_normal_ws);
		if(dot(unit_normal_ws, cam_to_pos_ws) > 0.0)
		{
			unit_normal_ws = -unit_normal_ws;
			unit_normal_cs = -unit_normal_cs;
		}

		highp vec3 unit_cam_to_pos_ws = normalize(cam_to_pos_ws);

		const float roughness = 0.15;
		highp float alpha2 = alpha2ForRoughness(roughness);
		const float fresnel_scale = 1.0;

		//----------------------- Direct lighting from interior lights ----------------------------
		// Load indices into a local array, so we can iterate over the array in a for loop.  TODO: find a better way of doing this.
		int indices[8];
		indices[0] = light_indices_0.x;
		indices[1] = light_indices_0.y;
		indices[2] = light_indices_0.z;
		indices[3] = light_indices_0.w;
		indices[4] = light_indices_1.x;
		indices[5] = light_indices_1.y;
		indices[6] = light_indices_1.z;
		indices[7] = light_indices_1.w;

		highp vec4 local_light_radiance = vec4(0.f);
		for(int i=0; i<8; ++i)
		{
			int light_index = indices[i];
			if(light_index >= 0)
			{
				vec3 light_emitted_radiance = light_data[light_index].col.xyz;

				highp vec3 pos_to_light = light_data[light_index].pos.xyz - pos_ws;
				highp float pos_to_light_len2 = dot(pos_to_light, pos_to_light);
				highp vec3 unit_pos_to_light = pos_to_light * inversesqrt(pos_to_light_len2);

				float dir_factor;
				if(light_data[light_index].light_type == 0) // Point light:
				{
					dir_factor = 1.0;
				}
				else
				{
					// light_type == 1: spotlight
					float from_light_cos_angle = -dot(light_data[light_index].dir.xyz, unit_pos_to_light);
					dir_factor =
						//smoothstep(0.4f, 0.9f, from_light_cos_angle) * 0.03 + // A little light outside of the main cone
						smoothstep(light_data[light_index].cone_min_cos_angle, light_data[light_index].cone_max_cos_angle, from_light_cos_angle);
				}

				float cos_theta_term = max(0.f, dot(unit_normal_ws, unit_pos_to_light));

				// Compute specular bsdf
				highp vec3 h_sum = unit_pos_to_light - unit_cam_to_pos_ws;
				highp float h_len2 = dot(h_sum, h_sum);
				highp vec3 h_ws = (h_len2 > 1.0e-12) ? (h_sum * inversesqrt(h_len2)) : unit_normal_ws;
				highp float h_cos_theta = abs(dot(h_ws, unit_normal_ws));
				vec4 specular_fresnel = vec4(dielectricFresnelReflForIOR2(h_cos_theta));

				highp vec4 specular = trowbridgeReitzPDF(h_cos_theta, alpha2) * fresnel_scale * specular_fresnel;

				highp vec3 bsdf = specular.xyz;
				highp vec3 reflected_radiance = bsdf * (cos_theta_term * dir_factor / pos_to_light_len2) * light_emitted_radiance;

				local_light_radiance.xyz += reflected_radiance;
			}
		}


		highp vec3 sunrefl_h_sum = frag_to_cam + sundir_cs.xyz;
		highp float sunrefl_h_len2 = dot(sunrefl_h_sum, sunrefl_h_sum);
		highp float sun_specular = 0.0;
		if(sunrefl_h_len2 > 1.0e-12)
		{
			highp vec3 sunrefl_h = sunrefl_h_sum * inversesqrt(sunrefl_h_len2);
			highp float sunrefl_h_cos_theta = abs(dot(sunrefl_h, unit_normal_cs));

			highp float sun_V = smithMaskingShadowingV(unit_normal_cs, sundir_cs.xyz, frag_to_cam, alpha2);

			sun_specular = trowbridgeReitzPDF(sunrefl_h_cos_theta, alpha2) * sun_V *
				fresnel_scale * dielectricFresnelReflForIOR2(sunrefl_h_cos_theta); // NOTE: using an unrealistically high IOR for now to make glass reflections more visible.
		}

		// Reflect cam-to-fragment vector in ws normal
		vec3 reflected_dir_ws = unit_cam_to_pos_ws - unit_normal_ws * (2.0 * dot(unit_normal_ws, unit_cam_to_pos_ws));

		//========================= Look up env map for reflected dir ============================
		int map_lower = int(roughness * 6.9999);
		int map_higher = map_lower + 1;
		float map_t = roughness * 6.9999 - float(map_lower);

		float refl_theta = fastApproxACos(reflected_dir_ws.z);
		float refl_phi = fastApproxAtan(reflected_dir_ws.y, reflected_dir_ws.x) - 1.f; // -1.f is to rotate reflection so it aligns with env rotation.
		vec2 refl_map_coords = vec2(refl_phi * (1.0 / PI), clamp(refl_theta * (1.0 / PI), 1.0 / 64.0, 1.0 - 1.0 / 64.0)); // Clamp to avoid texture coord wrapping artifacts.

		vec4 spec_refl_light_lower  = texture(specular_env_tex, vec2(refl_map_coords.x, float(map_lower)  * (1.0/8.0) + refl_map_coords.y * (1.0/8.0))); //  -refl_map_coords / 8.0 + map_lower  * (1.0 / 8)));
		vec4 spec_refl_light_higher = texture(specular_env_tex, vec2(refl_map_coords.x, float(map_higher) * (1.0/8.0) + refl_map_coords.y * (1.0/8.0)));
		vec4 spec_refl_light = spec_refl_light_lower * (1.0 - map_t) + spec_refl_light_higher * map_t; // spectral radiance * 1.0e-9


		// Blend in reflection of cumulus clouds.  Old: Skip cirrus clouds as an optimisation.
#if RENDER_SKY_AND_CLOUD_REFLECTIONS

		vec2 cloudfrac_cumulus_edge = getCloudFrac(pos_ws, reflected_dir_ws, time, fbm_tex, cirrus_tex);
		float cloudfrac    = cloudfrac_cumulus_edge.x;
		float cumulus_edge = cloudfrac_cumulus_edge.y;

		vec4 cloudcol = sun_and_sky_av_spec_rad;
		spec_refl_light = mix(spec_refl_light, cloudcol, max(0.f, cloudfrac));
#endif // RENDER_SKY_AND_CLOUD_REFLECTIONS

#if ORDER_INDEPENDENT_TRANSPARENCY
		vec4 transmission_col = vec4(0.6f) + 0.4f * MAT_UNIFORM.diffuse_colour; // Desaturate transmission colour a bit.
#else
		vec4 transmission_col = MAT_UNIFORM.diffuse_colour;
#endif		

		float spec_refl_cos_theta = abs(dot(frag_to_cam, unit_normal_cs));
		float spec_refl_fresnel = dielectricFresnelReflForIOR2(spec_refl_cos_theta);

#if NUM_DEPTH_TEXTURES > 0
		float sun_vis_factor = getShadowMappingSunVisFactorFast(pos_ws, dynamic_depth_tex, static_depth_tex, pos_cs);
#else
		float sun_vis_factor = 1.0;
#endif
		vec4 sun_light = sun_spec_rad_times_solid_angle * sun_vis_factor;

	
		col = spec_refl_light * spec_refl_fresnel + 
			sun_light * sun_specular + 
			local_light_radiance + // Reflected light from local light sources.
			vec4(emission_col, 0.0);

#if ORDER_INDEPENDENT_TRANSPARENCY
		float T = 1.f - spec_refl_fresnel; // transmittance
		transmittance_out = transmission_col * T;
#else
		col += transmission_col * 0.5 * sun_and_sky_av_spec_rad;

		alpha = spec_refl_fresnel + sun_specular * sun_vis_factor;
		col.xyz *= alpha; // To apply an alpha factor to the source colour if desired, we can just multiply by alpha in the fragment shader.
#endif
	}

#if ORDER_INDEPENDENT_TRANSPARENCY
	
	#if DO_POST_PROCESSING
	accum_out = vec4(col.xyz, 1.0);
	#else
	accum_out = vec4(toNonLinear(col.xyz), 1.0);
	#endif
#else // else if !ORDER_INDEPENDENT_TRANSPARENCY:

	#if DO_POST_PROCESSING
	colour_out = vec4(col.xyz, alpha);
	#else
	colour_out = vec4(toneMapToNonLinear(col.xyz), alpha);
	#endif
#endif


#if DRAW_PLANAR_UV_GRID
	float du_dx = abs(dFdx(use_texture_coords.x));
	float du_dy = abs(dFdy(use_texture_coords.x));

	float dv_dx = abs(dFdx(use_texture_coords.y));
	float dv_dy = abs(dFdy(use_texture_coords.y));

	float a = max(du_dx, du_dy);
	float b = max(dv_dx, dv_dy);

	float border_w_u = max(0.01f, a * 0.5f);
	float border_w_v = max(0.01f, b * 0.5f);
	if( fract(use_texture_coords.x) < border_w_u || fract(use_texture_coords.x) >= (1.0 - border_w_u) ||
		fract(use_texture_coords.y) < border_w_v || fract(use_texture_coords.y) >= (1.0 - border_w_v))
		accum_out = vec4(0.2f, 0.8f, 0.54f, 1.f);
#endif
}
