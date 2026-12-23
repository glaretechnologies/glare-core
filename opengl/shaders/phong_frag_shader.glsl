
in highp vec3 normal_ws;
//in vec3 pos_cs;
#if GENERATE_PLANAR_UVS
in highp vec3 pos_os;
#endif
in highp vec3 pos_ws; // highp for shadow map lookups and world-space texture coordinates.
in highp vec2 texture_coords; // highp, as WebGL defaults to mediump, which is 16-bit on mobile GPUs, and texture coordinates get scaled up a lot (e.g. terrain detail maps).
#if VERT_COLOURS
in vec3 vert_colour;
#endif
#if LIGHTMAPPING
in vec2 lightmap_coords;
#endif

#if VERT_TANGENTS
in vec4 tangent_ws;
#endif

flat in ivec4 light_indices_0;
flat in ivec4 light_indices_1;

#if COMBINED
flat in int combined_mat_index;
#endif

#if DECAL
in highp mat4 world_to_ob;

#if NORMAL_TEXTURE_IS_UINT
uniform usampler2D main_normal_texture;
#else
uniform sampler2D main_normal_texture;
#endif

uniform highp sampler2D main_depth_texture;
#endif // end #if DECAL

#if !USE_BINDLESS_TEXTURES
uniform sampler2D diffuse_tex;
#if !TERRAIN // Terrain materials don't support these maps, to stay under the limit of 16 samplers per fragment shader in WebGL and Mac OpenGL.
uniform sampler2D metallic_roughness_tex;
uniform sampler2D emission_tex;
uniform sampler2D normal_map;
#endif

#if FANCY_DOUBLE_SIDED || COMBINED
uniform sampler2D backface_albedo_tex; // For COMBINED we will use backface_albedo_tex for mat info
#endif

#if FANCY_DOUBLE_SIDED
uniform sampler2D transmission_tex;
#endif

#if COMBINED
uniform sampler2DArray combined_array_tex;
#endif

#endif // end #if !USE_BINDLESS_TEXTURES


uniform sampler2DShadow dynamic_depth_tex;
uniform sampler2DShadow static_depth_tex;
uniform samplerCube cosine_env_tex;
#if IRRADIANCE_PROBES_SUPPORT
uniform sampler2D probe_irradiance_tex;
#endif
uniform sampler2D specular_env_tex;
#if VOLUMETRIC_CLOUDS
uniform sampler2D cloud_env_tex;
#endif
uniform sampler2D blue_noise_tex;
uniform sampler2D fbm_tex;
#if TERRAIN
//uniform sampler2D detail_tex_0; // rock
uniform sampler2D detail_tex_1; // sediment
uniform sampler2D detail_tex_2; // vegetation
uniform sampler2D detail_tex_3; // beach sand
uniform sampler2D detail_normal_map_3; // beach sand normal map

//uniform sampler2D detail_heightmap_0; // rock
#endif // end #if TERRAIN

uniform sampler2DArray caustic_tex; // One layer per caustic animation frame.

#if SSAO_SUPPORT
uniform sampler2D ssao_tex;
uniform sampler2D ssao_specular_tex;
uniform highp sampler2D prepass_depth_tex; // SSAO prepass depth texture
#if NORMAL_TEXTURE_IS_UINT
uniform usampler2D prepass_normal_tex;// SSAO prepass normal texture
#else
uniform sampler2D prepass_normal_tex;// SSAO prepass normal texture
#endif
#endif

// uniform sampler2D snow_ice_normal_map;

#if !DECAL // Snow is not drawn on decals.
uniform sampler2D fbm_slope_tex; // x and y slope of fbm_tex.
#if SNOW_TRACKS_SUPPORT
uniform sampler2D snow_track_tex; // How far the snow has been pressed down, e.g. by snowboards.  See SnowTrackMap in Substrata.
#endif
#endif

#if LIGHTMAPPING
#if !USE_BINDLESS_TEXTURES
uniform sampler2D lightmap_tex;
#endif
#endif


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


#define MAT_UNIFORM material_data[MAT_INDEX]

//----------------------------------------------------------------------------------------------------------------------------
#else // else if !OB_AND_MAT_DATA_GPU_RESIDENT:

UBO_LAYOUT(PHONG_UBO_BINDING_POINT_INDEX) uniform PhongUniforms
{
	MaterialData matdata;

} mat_data;

#define MAT_UNIFORM mat_data.matdata

#endif // end if !OB_AND_MAT_DATA_GPU_RESIDENT
//----------------------------------------------------------------------------------------------------------------------------

#if USE_BINDLESS_TEXTURES

#define DIFFUSE_TEX					MAT_UNIFORM.diffuse_tex
#define METALLIC_ROUGHNESS_TEX		MAT_UNIFORM.metallic_roughness_tex
#define LIGHTMAP_TEX				MAT_UNIFORM.lightmap_tex
#define EMISSION_TEX				MAT_UNIFORM.emission_tex
#define BACKFACE_ALBEDO_TEX			MAT_UNIFORM.backface_albedo_tex
#define TRANSMISSION_TEX			MAT_UNIFORM.transmission_tex
#define NORMAL_MAP					MAT_UNIFORM.normal_map
#define COMBINED_ARRAY_TEX			MAT_UNIFORM.combined_array_tex

#else

#define DIFFUSE_TEX					diffuse_tex
#define METALLIC_ROUGHNESS_TEX		metallic_roughness_tex
#define LIGHTMAP_TEX				lightmap_tex
#define EMISSION_TEX				emission_tex
#define BACKFACE_ALBEDO_TEX			backface_albedo_tex
#define TRANSMISSION_TEX			transmission_tex
#define NORMAL_MAP					normal_map
#define COMBINED_ARRAY_TEX			combined_array_tex

#endif



#if BLOB_SHADOWS
uniform int num_blob_positions;
uniform highp vec4 blob_positions[8]; // highp: world-space positions
#endif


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


layout(location = 0) out vec4 colour_out;
#if NORMAL_TEXTURE_IS_UINT
layout(location = 1) out uvec4 normal_out;
#else
layout(location = 1) out vec3 normal_out;
#endif








#if DECAL
// See 'Calculations for recovering depth values from depth buffer' in OpenGLEngine.cpp
highp float getDepthFromDepthTexture(vec2 pos_ss)
{
	return getDepthFromDepthTextureValue(near_clip_dist, texture(main_depth_texture, pos_ss).x);
}
#endif // DECAL


highp vec3 removeComponentInDir(highp vec3 v, highp vec3 unit_dir)
{
	return v - unit_dir * dot(v, unit_dir);
}


ivec2 matInfoPixelCoords(int index)
{
	return ivec2(index % 128, index / 128);
}

// Returns coords in [0, 1] for visible positions
vec2 cameraToScreenSpace(vec3 pos_cs)
{
	return vec2(
		pos_cs.x / -pos_cs.z * l_over_w + 0.5,
		pos_cs.y / -pos_cs.z * l_over_h + 0.5
	);
}


vec3 computeFresnelReflectance(float h_cos_theta, vec3 refl_diffuse_col, float final_fresnel_scale, float final_metallic_frac)
{
	//vec4 dielectric_fresnel = vec4(useFresnelApprox(h_cos_theta, 1.5) * final_fresnel_scale);
	vec3 dielectric_fresnel = vec3(dielectricFresnelReflForIOR1_5(h_cos_theta) * final_fresnel_scale);
	vec3 metal_fresnel = vec3(
		metallicFresnelApprox(h_cos_theta, refl_diffuse_col.r),
		metallicFresnelApprox(h_cos_theta, refl_diffuse_col.g),
		metallicFresnelApprox(h_cos_theta, refl_diffuse_col.b));

	// Blend between metal_fresnel and dielectric_fresnel based on final_metallic_frac.
	return mix(dielectric_fresnel, metal_fresnel, final_metallic_frac);
}


// Reflectance for the specular reflection of the environment (env map or SSR).  Metals use envBRDFApprox().  Dielectrics use the same Fresnel as direct
// lighting, scaled by final_fresnel_scale, which is already reduced for rough surfaces.
vec3 computeEnvFresnelReflectance(float n_dot_v, vec3 refl_diffuse_col, float final_roughness, float final_fresnel_scale, float final_metallic_frac)
{
	vec3 dielectric_fresnel = vec3(dielectricFresnelReflForIOR1_5(n_dot_v) * final_fresnel_scale);

	// Interpolated and normal-mapped shading normals at silhouettes can face slightly away from the camera.  n_dot_v is floored so those texels don't get
	// the full grazing-angle reflectance.
	vec3 metal_fresnel = envBRDFApprox(refl_diffuse_col, final_roughness, max(0.05, n_dot_v));

	return mix(dielectric_fresnel, metal_fresnel, final_metallic_frac);
}


#if !DECAL

const float SNOW_TRACK_MAP_WIDTH = 64.0; // Width of the area covered by snow_track_tex, in metres.  NOTE: needs to match MAP_RES / TEXELS_PER_METRE in SnowTrackMap.cpp.
const float SNOW_TRACK_MAX_DEPTH = 0.1;  // Depth in metres of a track with a texture value of 1.  NOTE: needs to match MAX_TRACK_DEPTH in SnowTrackMap.cpp.

// How far the snow has been pressed down, as a fraction of SNOW_TRACK_MAX_DEPTH.
// snow_track_tex is centred on the camera (to within a metre) and addressed with wrapping, so fade tracks out before the edge of the area it covers.
#if SNOW_TRACKS_SUPPORT
const float SNOW_TRACK_FADE_END = 30.0; // Distance from the camera in x or y at which tracks are fully faded out, in metres.
float snowTrackFrac(highp vec2 p, highp vec2 dx, highp vec2 dy)
{
	highp vec2 cam_offset = abs(p - mat_common_campos_ws.xy);
	float fade = 1.0 - smoothstep(26.0, SNOW_TRACK_FADE_END, max(cam_offset.x, cam_offset.y));
	const float uv_scale = 1.0 / SNOW_TRACK_MAP_WIDTH;
	return textureGrad(snow_track_tex, p * uv_scale, dx * uv_scale, dy * uv_scale).x * fade;
}
#endif


// Returns the slope of fbm_tex, i.e. the change in FBM value per unit of texture coordinate.
vec2 fbmSlope(highp vec2 uv, highp vec2 dx, highp vec2 dy)
{
	const float FBM_SLOPE_TEX_MAX_SLOPE = 16.0; // NOTE: needs to match MAX_SLOPE in OpenGLEngine.cpp.
	return (textureGrad(fbm_slope_tex, uv, dx, dy).xy - vec2(128.0 / 255.0)) * (255.0 / 127.0 * FBM_SLOPE_TEX_MAX_SLOPE);
}


// Gradient of the height of the procedural snow surface, used for perturbing the snow normal.
// p is the world space xy position, and dx and dy are its screen-space derivatives, used for choosing the texture mip levels.
// fbm_slope_tex tiles once per texture coordinate unit, and has 4 base-octave noise cells across it, so a texture coordinate scale of 1/(4 L)
// gives features of size L, plus finer octaves.  The second layer is rotated and has a different scale, to hide the tiling.
// Sets track_frac_out to how far the snow has been pressed down, as a fraction of SNOW_TRACK_MAX_DEPTH.
vec2 snowGradient(highp vec2 p, highp vec2 dx, highp vec2 dy, out float track_frac_out)
{
	const float DRIFT_SCALE  = 1.0 / 24.0; // ~6 m drifts
	const float DRIFT_HEIGHT = 0.25;
	const float LUMP_SCALE   = 1.0 / 5.0;  // ~1.25 m lumps
	const float LUMP_HEIGHT  = 0.12;

	vec2 drift_slope    = fbmSlope(p * DRIFT_SCALE, dx * DRIFT_SCALE, dy * DRIFT_SCALE);
	vec2 rot_lump_slope = fbmSlope(rot(p * LUMP_SCALE), rot(dx * LUMP_SCALE), rot(dy * LUMP_SCALE));
	vec2 lump_slope     = vec2(dot(rot_lump_slope, rot(vec2(1.0, 0.0))), dot(rot_lump_slope, rot(vec2(0.0, 1.0)))); // Apply the inverse rotation

	float track_frac = 0.0;
	vec2 track_slope = vec2(0.0); // Change in track_frac per metre
#if SNOW_TRACKS_SUPPORT
	highp vec2 cam_offset = abs(p - mat_common_campos_ws.xy);
	if(max(cam_offset.x, cam_offset.y) < SNOW_TRACK_FADE_END)
	{
		const float EPS = 0.05; // Forward difference step, in metres.
		track_frac = snowTrackFrac(p, dx, dy);
		track_slope = vec2(
			snowTrackFrac(p + vec2(EPS, 0.0), dx, dy) - track_frac,
			snowTrackFrac(p + vec2(0.0, EPS), dx, dy) - track_frac
		) * (1.0 / EPS);
	}
#endif

	track_frac_out = track_frac;

	// Pressed snow has flatter lumps.  As the lumps flatten out towards the bottom of a track, the surface also drops by the lump height, approximated with the average height.
	return drift_slope * (DRIFT_HEIGHT * DRIFT_SCALE) + lump_slope * (LUMP_HEIGHT * LUMP_SCALE * (1.0 - track_frac)) - track_slope * (SNOW_TRACK_MAX_DEPTH + LUMP_HEIGHT * 0.5);
}

#endif // end #if !DECAL


void main()
{
	highp vec3 unit_normal_ws; // highp for accurate specular highlights and dFdx/dFdy cross products.  Normalised below before use.
	highp vec2 use_texture_coords = texture_coords;
	if((MAT_UNIFORM.flags & HAVE_SHADING_NORMALS_FLAG) != 0)
	{
		unit_normal_ws = normal_ws;
	}
	else
	{
		highp vec3 dp_dx, dp_dy, N_g;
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
		unit_normal_ws = N_g;
	}

#if TERRAIN
	// When the camera is above water, terrain deeper than waterMaxVisibleDist() below the water surface is not visible, as the water shader
	// attenuates it to nothing, so skip the shading.
	// Depth is still written, so the water shader still computes the water path length and in-scattering correctly.
	// Not done for probe captures, since they don't draw the water surface.
	if(((mat_common_flags & (DRAW_WATER_FLAG | DOING_PROBE_CAPTURE_FLAG)) == DRAW_WATER_FLAG) && (mat_common_campos_ws.z > water_level_z) && (pos_ws.z < water_level_z - waterMaxVisibleDist()))
	{
		colour_out = vec4(0.0, 0.0, 0.0, 1.0);
		vec3 early_unit_normal = normalize(unit_normal_ws);
		if((mat_common_flags & DOING_SSAO_PREPASS_FLAG) != 0) // If doing prepass:
			early_unit_normal = normalize(frag_view_matrix * vec4(early_unit_normal, 0.0)).xyz; // use cam space normal
		normal_out = snorm12x2_to_unorm8x3(float32x3_to_oct(early_unit_normal));
		return;
	}
#endif


	highp vec3 pos_cs = (frag_view_matrix * vec4(pos_ws, 1.0)).xyz;
	highp vec3 cam_to_pos_ws = pos_ws - mat_common_campos_ws.xyz;
	highp vec3 shadow_pos_ws = pos_ws;


	// Note that this code updates use_texture_coords and unit_normal_ws.
#if DECAL
	{
		// Compute world-space position and normal of existing fragment based on normal and depth buffer.

		// image coordinates of this fragment
		vec2 pos_ss = cameraToScreenSpace(pos_cs);

		float dir_dot_forwards = -normalize(pos_cs).z;

#if NORMAL_TEXTURE_IS_UINT
		vec3 src_normal_ws = oct_to_float32x3(unorm8x3_to_snorm12x2(texture(main_normal_texture, pos_ss))); // Read normal from normal texture
#else
		vec3 src_normal_ws = oct_to_float32x3(unorm8x3_to_snorm12x2(texture(main_normal_texture, pos_ss).xyz)); // Read normal from normal texture
#endif

		highp float depth = getDepthFromDepthTexture(pos_ss); // Get depth from depth buffer for existing fragment
		highp vec3 src_pos_ws = mat_common_campos_ws.xyz + normalize(cam_to_pos_ws) * (depth / dir_dot_forwards); // position in world space of existing fragment TODO: take into account cos(theta)?

		highp vec3 pos_os = (world_to_ob * vec4(src_pos_ws, 1.0)).xyz; // Transform src position in world space into position in decal object space.

		use_texture_coords.x = pos_os.x;
		use_texture_coords.y = pos_os.y;

		if(pos_os.x < 0.0 || pos_os.x > 1.0 || pos_os.y < 0.0 || pos_os.y > 1.0 || pos_os.z < 0.0 || pos_os.z > 1.0)
			discard;


		if((MAT_UNIFORM.flags & SIMPLE_DOUBLE_SIDED_FLAG) == 0) // If not simple double-sided:
		{
			// Only faces with normals oriented in the +z direction should receive the decal.
			vec3 src_normal_decal_space = normalize((world_to_ob * vec4(src_normal_ws, 0.0)).xyz);
			if(src_normal_decal_space.z < 0.1)
				discard;
		}

		unit_normal_ws = src_normal_ws;
		pos_cs.z = -depth; // Update pos_cs (used for shadow mapping)
		shadow_pos_ws = src_pos_ws;
	}
#endif


#if COMBINED
	highp vec2 main_tex_coords = use_texture_coords;

	/*
	struct OutputMatInfo
	{
		Matrix2f tex_matrix; // 0, 1, 2, 3
		float emission_lum_flux_or_lum; // 4
		float roughness; // 5
		float metallic; // 6
		Colour3f colour_rgb; // 7, 8, 9
		uint32 flags // 10
		float array_image_index // 11
	};
	*/
	#define OUTPUT_MAT_INFO_FLOATS 12
	int mat_info_begin = combined_mat_index * OUTPUT_MAT_INFO_FLOATS;

	// For COMBINED we will use backface_albedo_tex for mat info
	 
	// Apply WorldMaterial tex_matrix
	{
		mat2 tex_matrix = mat2(
			texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 0), /*lod=*/0).x,
			texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 1), /*lod=*/0).x,
			texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 2), /*lod=*/0).x,
			texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 3), /*lod=*/0).x
		);
		main_tex_coords = tex_matrix * main_tex_coords;
	}
	main_tex_coords.y *= -1.0; // Negate y coord to compensate for atlas texture being loaded upside down as OpenGL considers it.

	int use_flags = (texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 10), /*lod=*/0).x != 0.f) ? 2 : 0;

	float use_roughness     = texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 5), /*lod=*/0).x;
	float use_metallic_frac = texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 6), /*lod=*/0).x;

	vec4 use_diffuse_colour = vec4(
		texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 7), /*lod=*/0).x,
		texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 8), /*lod=*/0).x,
		texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 9), /*lod=*/0).x,
		1.0
	);

	float array_image_index = texelFetch(BACKFACE_ALBEDO_TEX, matInfoPixelCoords(mat_info_begin + 11), /*lod=*/0).x;

#else // else if !COMBINED:
	highp vec2 main_tex_coords = MAT_UNIFORM.texture_upper_left_matrix_col0 * use_texture_coords.x + MAT_UNIFORM.texture_upper_left_matrix_col1 * use_texture_coords.y + MAT_UNIFORM.texture_matrix_translation;
	int use_flags = MAT_UNIFORM.flags;
	vec4 use_diffuse_colour = MAT_UNIFORM.diffuse_colour;
	float use_metallic_frac = MAT_UNIFORM.metallic_frac;
	float use_roughness     = MAT_UNIFORM.roughness;
#endif

	// Cosine of angle between surface normal and sun direction, before normal-mapping is applied.
	float pre_normal_map_sun_cos_theta;

	// Get normal from normal map if we have one
#if !TERRAIN
	if((use_flags & HAVE_NORMAL_MAP_FLAG) != 0)
	{
		// The shadow map bias is the depth change over the receiver plane, and that plane is the triangle the depth
		// map was rasterised from, not the shading normal.  So take cos(theta) against the sun here, before the
		// normal map perturbs the normal: perturbing it tilts the assumed plane as well, which overstates the slope
		// on a surface that really faces the sun, and understates it on one that does not.
		// abs() since only the tilt matters, and shadow casters are rendered with culling disabled.
		pre_normal_map_sun_cos_theta = abs(dot(normalize(unit_normal_ws), sundir_ws.xyz));

		highp vec2 st = main_tex_coords;
		vec3 norm_map_v = texture(NORMAL_MAP, st).xyz;
		norm_map_v = norm_map_v * 2.0 - vec3(1.0);
#if VERT_TANGENTS
		highp vec3 bitangent_ws = cross(unit_normal_ws, tangent_ws.xyz) * tangent_ws.w; // From GLTF spec

		unit_normal_ws = normalize(
			tangent_ws.xyz   * norm_map_v.x + 
			bitangent_ws  * norm_map_v.y + 
			unit_normal_ws * norm_map_v.z
		);
#else
		highp vec3 dp_dx = dFdx(pos_ws);
		highp vec3 dp_dy = dFdy(pos_ws);

		// ( ds/dx  ds/dy )
		// ( dt/dx  dt/dy )
		highp mat2 dst_dxy;
		dst_dxy[0] = dFdx(st);
		dst_dxy[1] = dFdy(st);

		// ( dx/ds  dx/dt )
		// ( dy/ds  dy/dt )
		highp mat2 dxy_dst = inverse(dst_dxy);

		// Compute dp/ds and dp/dt
		// dp/ds = dp/dx dx/ds + dp/dy dy/ds
		// dp/dt = dp/dx dx/dt + dp/dy dy/dt
		highp vec3 dp_ds = dp_dx * dxy_dst[0].x + dp_dy * dxy_dst[0].y;
		highp vec3 dp_dt = dp_dx * dxy_dst[1].x + dp_dy * dxy_dst[1].y;

		unit_normal_ws = normalize(unit_normal_ws); // removeComponentInDir requires a unit direction.
		dp_ds = normalize(removeComponentInDir(dp_ds, unit_normal_ws));
		dp_dt = normalize(removeComponentInDir(dp_dt, unit_normal_ws));

		unit_normal_ws = normalize(
			 dp_ds * norm_map_v.x +
			-dp_dt * norm_map_v.y +
			unit_normal_ws * norm_map_v.z
		);

		// Sanitise unit_normal_ws, we may end up with NaNs from the code above.
		if(isnan(unit_normal_ws.x))
			unit_normal_ws = vec3(0,0,1);
#endif
	}
	else
#endif // end #if !TERRAIN
	{
		unit_normal_ws = normalize(unit_normal_ws);
		pre_normal_map_sun_cos_theta = abs(dot(unit_normal_ws, sundir_ws.xyz));
	}

	// unit_normal_ws is now normalised.


	float snow_frac = 0.0;
	if(((mat_common_flags & SNOW_ENABLED_FLAG) != 0) && ((MAT_UNIFORM.flags & DRAW_SNOW_FLAG) != 0))
	{
		snow_frac = smoothstep(0.56, 0.6, unit_normal_ws.z);
		if(((mat_common_flags & DRAW_WATER_FLAG) != 0) && (pos_ws.z < water_level_z - 3.0)) // No snow on surfaces well below the water surface.
			snow_frac = 0.0;
	}

#if DECAL
	snow_frac = 0.0;
#endif


	if((MAT_UNIFORM.flags & SIMPLE_DOUBLE_SIDED_FLAG) != 0) // If simple double-sided:
	{
		// Flip normal if needed so points into the halfspace that the camera is in.
		if(dot(unit_normal_ws, cam_to_pos_ws) > 0.0)
			unit_normal_ws = -unit_normal_ws;
	}

	float light_cos_theta = dot(unit_normal_ws, sundir_ws.xyz);

#if FANCY_DOUBLE_SIDED
	float sun_light_cos_theta_factor = abs(light_cos_theta);
#else
	float sun_light_cos_theta_factor = max(0.f, light_cos_theta);
#endif

	highp float cam_to_pos_dist = length(cam_to_pos_ws);
	highp vec3 unit_cam_to_pos_ws = cam_to_pos_ws / cam_to_pos_dist;
	highp vec3 frag_to_cam_ws = -unit_cam_to_pos_ws;


	vec4 refl_diffuse_col = use_diffuse_colour; // Reflective linear colour of surface.  W coord is alpha.
	vec3 trans_diffuse_col = vec3(MAT_UNIFORM.transmission_colour_r, MAT_UNIFORM.transmission_colour_g, MAT_UNIFORM.transmission_colour_b); // Transmissive colour of surface

	float frag_to_cam_dot_normal = dot(frag_to_cam_ws, unit_normal_ws);

	if((use_flags & HAVE_TEXTURE_FLAG) != 0)
	{
		vec4 refl_texture_diffuse_col;
		vec3 trans_texture_diffuse_col;
#if COMBINED
		refl_texture_diffuse_col = texture(COMBINED_ARRAY_TEX, vec3(main_tex_coords, array_image_index));
		trans_texture_diffuse_col = refl_texture_diffuse_col.xyz;
#else

#if FANCY_DOUBLE_SIDED
		// Work out if we are seeing the front or back face of the material
		//float frag_to_cam_dot_normal = dot(frag_to_cam_ws, unit_normal_ws);
		if(frag_to_cam_dot_normal < 0.f)
		{
			refl_texture_diffuse_col = texture(BACKFACE_ALBEDO_TEX, main_tex_coords); // backface
			//refl_texture_diffuse_col.xyz = vec3(1,0,0);//TEMP
		}
		else
		{
			refl_texture_diffuse_col = texture(DIFFUSE_TEX,          main_tex_coords); // frontface
			//refl_texture_diffuse_col.xyz = vec3(0,1,0);//TEMP
		}

		trans_texture_diffuse_col = texture(TRANSMISSION_TEX, main_tex_coords).xyz;
#else
		refl_texture_diffuse_col = texture(DIFFUSE_TEX, main_tex_coords);
		trans_texture_diffuse_col = refl_texture_diffuse_col.xyz;
#endif
		if((use_flags & SWIZZLE_ALBEDO_TEX_R_TO_RGB_FLAG) != 0)
		{
			refl_texture_diffuse_col.xyz  = vec3(refl_texture_diffuse_col.x);
			trans_texture_diffuse_col     = vec3(trans_texture_diffuse_col.x);
		}

		if((use_flags & CONVERT_ALBEDO_FROM_SRGB_FLAG) != 0)
		{
			// Texture value is in non-linear sRGB, convert to linear sRGB.
			refl_texture_diffuse_col.xyz  = fastApproxNonLinearSRGBToLinearSRGB(refl_texture_diffuse_col.xyz);
			trans_texture_diffuse_col     = fastApproxNonLinearSRGBToLinearSRGB(trans_texture_diffuse_col);
		}

#endif // end if !COMBINED

		refl_diffuse_col  *= refl_texture_diffuse_col;
		trans_diffuse_col *= trans_texture_diffuse_col;
	}
	else
	{
	}

	// Reflective or transmissive colour of surface depending on if sun is on same side or other side as camera.
#if FANCY_DOUBLE_SIDED
	vec3 direct_sun_diffuse_col = (frag_to_cam_dot_normal * light_cos_theta <= 0.f) ? trans_diffuse_col : refl_diffuse_col.xyz; 
#else
	vec3 direct_sun_diffuse_col = refl_diffuse_col.xyz;
#endif

#if TERRAIN
	float terrain_wetness = 0.0; // Used to lower the roughness of wet sand.

	// NOTE: Simplified a bit to stop crashing Chrome's GPU process.
	// Removed rock (wasn't visible anyway) and vegetation colour variation.

	highp vec2 mask_coords = main_tex_coords + vec2(0.5 + 0.5 / 1024.0, 0.5 + 0.5 / 1024.0);
	vec4 mask = texture(DIFFUSE_TEX, mask_coords);
	
	highp vec2 detail_map_uvs = main_tex_coords * (8.0 * 1024.0 / 4.0);
	vec2 detail_map_uvs_dx = dFdx(detail_map_uvs);
	vec2 detail_map_uvs_dy = dFdy(detail_map_uvs);

	float non_beach_factor = smoothstep(water_level_z + 0.0, water_level_z + 2.0, pos_ws.z);
	float beach_factor = 1.0 - non_beach_factor;

	// Vegetation as a fraction of (vegetation + sediment): strictly 0 or 1.
	// fbmMix() is in [-1.5, 1.5], so fbmMix()*0.3 + 0.5 + beach_factor >= 0.05; skip fbmMix() when mask.z cannot exceed it.
	float veg_frac = 0.0;
	if(mask.z > 0.05 + beach_factor)
	{
		highp vec2 fbm_uvs = detail_map_uvs * 0.2;
		float fbm_val =
			(textureGrad(fbm_tex, fbm_uvs, detail_map_uvs_dx * 0.2, detail_map_uvs_dy * 0.2).x - 0.5) * 2.f +
			(textureGrad(fbm_tex, rot(fbm_uvs * 2.0), rot(detail_map_uvs_dx * 0.4), rot(detail_map_uvs_dy * 0.4)).x - 0.5);
		veg_frac = (mask.z > fbm_val * 0.3 + 0.5 + beach_factor) ? 1.0 : 0.0;
	}

	float sed_weight = 1.0 - veg_frac;

	// Only fetch whichever of sediment (detail_tex_1) or vegetation (detail_tex_2) is actually selected.
	vec4 texcol = (veg_frac > 0.5)
		? textureGrad(detail_tex_2, detail_map_uvs, detail_map_uvs_dx, detail_map_uvs_dy)
		: textureGrad(detail_tex_1, detail_map_uvs, detail_map_uvs_dx, detail_map_uvs_dy);
	texcol.w = 1.0;

	if((mat_common_flags & DRAW_WATER_FLAG) != 0)
	{
		// Beach sand, on non-vegetated, not-too-steep ground from below the water line up to a few metres above it (with a noisy upper limit).
		// The sand is detail_tex_3 with the detail_normal_map_3 normal map, with large-scale tone and saturation variation, paler dry sand higher up, a broken wrack line (seaweed, debris) at the high-tide mark, and a dark, shiny wet band at the water's edge.
		// fbm_tex tiles once per texture coordinate unit, and has 4 base-octave noise cells across it, so a texture coordinate scale of 1/(4 L)
		// gives base features of about L metres, repeating every 4 L metres.
		// The work is skipped where the beach weight is zero (vegetation, steep slopes, above the highest possible beach top), and underwater, where the sand is
		// fully wet, only the tone variation is computed.  The branches are taken where the results are zero or the same either way, so the implicit texture
		// LODs being undefined in non-uniform control flow at the branch edges doesn't matter.
		{
			// Sand texture coordinates and their derivatives, computed here in uniform control flow, for textureGrad() in the branch below.
			const float sand_tex_size_m = 8.0; // Width of the sand texture in metres
			highp vec2 sand_uvs = pos_ws.xy * (1.0 / sand_tex_size_m);
			vec2 sand_uvs_dx = dFdx(sand_uvs);
			vec2 sand_uvs_dy = dFdy(sand_uvs);

			highp float h = pos_ws.z - water_level_z;
			float unit_normal_z = normalize(unit_normal_ws).z;
			const float max_beach_h = 4.1; // Upper bound on beach_top + 0.2 below (fbm() is at most ~1.03).  Update if the beach_top formula changes.
			if((sed_weight > 0.0) && (unit_normal_z > 0.85) && (h < max_beach_h))
			{
				float n_large = fbm(pos_ws.xy * (1.0 / 800.0), fbm_tex);                    // ~200 m
				float n_mid   = fbm(pos_ws.xy * (1.0 / 80.0)  + vec2(0.31, 0.77), fbm_tex); // ~20 m

				float beach_top = 3.5 + n_large * 0.2 + n_mid * 0.1;
				float beach_weight = (1.0 - smoothstep(beach_top - 0.3, beach_top + 0.2, h)) * smoothstep(0.85, 0.95, unit_normal_z) * sed_weight;

				// The sand texture colour is multiplied here to make it brighter - to look like white sand.
				const float SAND_TEX_MULTIPLIER = 2.3;
				vec3 sand = textureGrad(detail_tex_3, sand_uvs, sand_uvs_dx, sand_uvs_dy).xyz * vec3(SAND_TEX_MULTIPLIER);

				sand *= 1.0 + n_large * 0.2 + n_mid * 0.1; // Macro tone
				sand = mix(sand, vec3(dot(sand, vec3(0.333))), clamp(n_large * 0.3, 0.0, 0.15)); // Greyer patches

				// Wet sand colour: darker, and half-way to the mean sand colour, which reduces the ripple shading baked into the texture (the swash
				// smooths wet sand).  The top mip level (the level is clamped) is the mean texture colour.
				vec3 mean_sand_col = textureLod(detail_tex_3, sand_uvs, 16.0).xyz * SAND_TEX_MULTIPLIER;

				if(h < -0.5)
				{
					// Underwater: fully wet, no wrack or normal map, and (since h + n_mid < 1.5) no drying.
					// Must match the wet sand colour and terrain_wetness of the branch below at h = -0.5, where wetness = 1.
					sand = mix(sand, mean_sand_col, 0.5) * 0.5;
					terrain_wetness = beach_weight * 0.9;
				}
				else
				{
					float n_fine  = fbm(pos_ws.xy * (1.0 / 6.0)   + vec2(0.53, 0.19), fbm_tex); // ~1.5 m

					sand *= mix(vec3(1.0), vec3(1.08, 1.07, 1.04), smoothstep(1.5, 4.0, h + n_mid)); // Drier, paler sand higher up

					// Wrack line: thin, since the beach slope is gentle.
					// Broken up at two scales: the fine noise gives gaps of a metre or so, and the clump noise (~30 cm) breaks what's left into small clumps.
					float n_clump = fbm(pos_ws.xy * (1.0 / 1.2) + vec2(0.13, 0.57), fbm_tex); // ~30 cm
					float wrack = (1.0 - smoothstep(0.0, 0.06, abs(h - (1.5 + n_mid * 0.3)))) * smoothstep(0.0, 0.4, n_fine + n_mid * 0.5) * smoothstep(0.0, 0.25, n_clump);
					sand = mix(sand, vec3(0.10, 0.085, 0.05), wrack * 1.0);

					float wetness = 1.0 - smoothstep(0.1, 0.18 + n_mid * 0.05 + n_fine * 0.01, h);
					sand = mix(sand, mix(sand, mean_sand_col, 0.5) * 0.5, wetness);

					// Sand normal map.  The sand texture coordinates are world x and y, so the tangent frame is world x, y and the terrain normal, which is
					// close to vertical on the beach.  Weakened on wet sand.
					// The normal map is OpenGL convention (green = slope towards the top of the image), but textures are uploaded with the top image row at
					// v = 0, so +v (world +y) is towards the bottom of the image, and the y component is negated.
					{
						vec3 n_ts = textureGrad(detail_normal_map_3, sand_uvs, sand_uvs_dx, sand_uvs_dy).xyz * 2.0 - 1.0;
						n_ts.y = -n_ts.y;
						float normal_map_strength = beach_weight * (1.0 - wetness * 0.97);
						unit_normal_ws = normalize(unit_normal_ws * n_ts.z + vec3(n_ts.xy * normal_map_strength, 0.0));

						// The sun cos(theta) terms were computed from the unperturbed normal, above, so recompute them.
						light_cos_theta = dot(unit_normal_ws, sundir_ws.xyz);
						sun_light_cos_theta_factor = max(0.f, light_cos_theta);
					}

					terrain_wetness = wetness * beach_weight * (0.9 + n_fine * 0.1 * smoothstep(-0.5, -0.2, h)); // The n_fine variation is faded out towards h = -0.5, to match the underwater branch.
				}

				texcol.xyz = mix(texcol.xyz, sand, beach_weight);
			}
		}

		// Shallow seabed: seagrass meadows and dark rubble / rock heads, about 1.2 - 14 m below the water surface.
		// The masks are procedural, from just 3 noise lookups: a large-scale field sets out the meadows, limited to a depth band whose limits are
		// jittered by the mid-scale noise, so the meadow edges don't follow the depth contours.  The mid-scale noise also makes the meadow edges
		// ragged, cuts sand holes in the meadows (at its high end) and places rubble (at its low end).  The fine-scale noise gives blade clumps and tone.
		// fbm_tex tiles once per texture coordinate unit, and has 4 base-octave noise cells across it, so a texture coordinate scale of 1/(4 L)
		// gives base features of about L metres, repeating every 4 L metres.
		// Noise is sampled with textureLod, at a mip level computed here in uniform control flow, since the sampling is inside the depth branch.
		// The level is isotropic, from the larger of the two screen-space derivatives: the seabed is mostly seen at grazing angles, where
		// anisotropic filtering (with textureGrad) was expensive, for little visible benefit under the water surface.
		{
			vec2 seabed_dpdx = dFdx(pos_ws.xy);
			vec2 seabed_dpdy = dFdy(pos_ws.xy);
			float seabed_depth = water_level_z - pos_ws.z;
			if((seabed_depth > 1.2) && (seabed_depth < 14.0))
			{
				float seabed_lod_base = log2(max(length(seabed_dpdx), length(seabed_dpdy)) * float(textureSize(fbm_tex, 0).x)); // Mip level for a texture coordinate scale of 1.
				#define SEABED_FBM(scale, offset) ((textureLod(fbm_tex, pos_ws.xy * (scale) + (offset), seabed_lod_base + log2(scale)).x - 0.5) * 2.0)

				float big  = SEABED_FBM(1.0 / 340.0, vec2(0.0));        // ~85 m features
				float mid  = SEABED_FBM(1.0 / 48.0,  vec2(0.23, 0.61)); // ~12 m
				float fine = SEABED_FBM(1.0 / 6.0,   vec2(0.71, 0.37)); // ~1.5 m

				#undef SEABED_FBM

				vec3 under = texcol.xyz;

				// Seagrass field, favouring depths around 5.5 m.
				float jittered_depth = seabed_depth + mid * 1.1;
				float depth_window = smoothstep(1.7, 2.8, jittered_depth) * (1.0 - smoothstep(8.5, 12.5, jittered_depth)) * smoothstep(1.2, 1.6, seabed_depth);
				float f = big + mid * 0.3 + 0.12 * (1.0 - abs(seabed_depth - 5.5) * 0.25) - 0.2 * mask.x;
				float grass = smoothstep(0.1, 0.3, f) * depth_window;
				grass *= 1.0 - 0.95 * smoothstep(0.42, 0.62, mid); // Sand holes in the meadows

				// Ragged, clumpy meadow edges
				float macro = big * 0.5 + 0.5;
				float clumps = fine * 0.5;
				float seagrass_w = smoothstep(0.3, 0.55, grass + clumps);

				float tone = fine * 0.5 + 0.5;
				vec3 meadow = mix(vec3(0.080, 0.100, 0.040), vec3(0.160, 0.170, 0.070), smoothstep(0.35, 0.75, tone));
				meadow = mix(meadow, vec3(0.100, 0.075, 0.032), smoothstep(0.55, 0.8, tone + (macro - 0.5) * 0.4) * 0.5); // Brownish epiphytes
				meadow = mix(under, meadow, smoothstep(0.3, 0.85, grass + clumps * 0.5) * 0.35 + 0.65); // Sparse at the fringe: sand shows between the blades
				under = mix(under, meadow, seagrass_w);

				// Rubble / rock heads: sparse patches, more of them in rocky areas.
				float rubble_depth_window = smoothstep(1.8, 3.0, seabed_depth) * (1.0 - smoothstep(11.0, 14.0, seabed_depth));
				float rubble = smoothstep(0.52, 0.66, -mid + mask.x * 0.35) * rubble_depth_window * (1.0 - grass * 0.6);
				float rubble_w = smoothstep(0.3, 0.6, rubble + (tone - 0.5) * 0.4);
				vec3 rubble_col = mix(vec3(0.110, 0.100, 0.070), vec3(0.220, 0.190, 0.120), smoothstep(0.3, 0.7, tone)); // Rock
				rubble_col = mix(rubble_col, vec3(0.070, 0.090, 0.030), smoothstep(0.5, 0.7, clumps + 0.5) * 0.6); // Algal turf
				under = mix(under, rubble_col, rubble_w);

				texcol.xyz = under;
			}
		}
	}

	refl_diffuse_col        = texcol;
	direct_sun_diffuse_col  = texcol.xyz;
#endif

	highp vec3 prepass_unit_normal_ws = unit_normal_ws; // The normal without snow bumps, as written by the prepass.  Used for matching this fragment with prepass texels.

	// Apply snow.
#if !DECAL
	highp vec2 snow_pos_dx = dFdx(pos_ws.xy); // Computed outside the branch, since implicit derivatives are undefined in non-uniform control flow.
	highp vec2 snow_pos_dy = dFdy(pos_ws.xy);
	if(snow_frac > 0.0)
	{
		float track_frac = 0.0;
		if((mat_common_flags & DOING_SSAO_PREPASS_FLAG) == 0) // Snow bumps and tracks are not needed in the prepass.
		{
			// Perturb the normal with the gradient of a procedural height field over world x and y.
			vec2 snow_grad = snowGradient(pos_ws.xy, snow_pos_dx, snow_pos_dy, track_frac);
			unit_normal_ws = normalize(unit_normal_ws - vec3(snow_grad * snow_frac, 0.0));

			// The sun cos(theta) terms were computed from the unperturbed normal, above, so recompute them.
			light_cos_theta = dot(unit_normal_ws, sundir_ws.xyz);
#if FANCY_DOUBLE_SIDED
			sun_light_cos_theta_factor = abs(light_cos_theta);
#else
			sun_light_cos_theta_factor = max(0.f, light_cos_theta);
#endif
		}

		// Pressed snow is a little darker and bluer.
		vec3 snow_albedo = mix(vec3(0.85), vec3(0.62, 0.67, 0.74), track_frac);
		direct_sun_diffuse_col = mix(direct_sun_diffuse_col, snow_albedo, snow_frac);
		refl_diffuse_col.xyz   = mix(refl_diffuse_col.xyz,   snow_albedo, snow_frac); // Alpha is left alone, so that alpha-tested cutouts keep their shape.
	}
#endif // end #if !DECAL

	// Apply vertex colour, if enabled.
#if VERT_COLOURS
	vec3 linear_vert_col = fastApproxNonLinearSRGBToLinearSRGB(vert_colour);

	refl_diffuse_col.xyz   *= linear_vert_col;
	trans_diffuse_col      *= linear_vert_col;
	direct_sun_diffuse_col *= linear_vert_col;
#endif

	// Fade out (to fade in an imposter), if enabled.
#if IMPOSTERABLE
	float pixel_hash = texture(blue_noise_tex, gl_FragCoord.xy * (1.f / 64.f)).x;
	float dist_alpha_factor = smoothstep(MAT_UNIFORM.begin_fade_out_distance, MAT_UNIFORM.end_fade_out_distance,  /*dist=*/-pos_cs.z);
	if(dist_alpha_factor > pixel_hash)
		discard;
#endif

#if ALPHA_TEST 
	if(refl_diffuse_col.a < 0.01f)
		discard; // Zero coverage regardless of technique - bail before the expensive shading below.

	//When using alpha-to-coverage, we don't discard, but rather output an alpha value that is used for MSAA coverage.
	if((mat_common_flags & ALPHA_TO_COVERAGE_ENABLED_FLAG) == 0) // If alpha-to-coverage is disabled:
		if(refl_diffuse_col.a < 0.5f)
			discard;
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
	if(	fract(use_texture_coords.x) < border_w_u || fract(use_texture_coords.x) >= (1.0 - border_w_u) ||
		fract(use_texture_coords.y) < border_w_v || fract(use_texture_coords.y) >= (1.0 - border_w_v))
	{
		refl_diffuse_col       = vec4(0.2f, 0.8f, 0.54f, 1.f);
		direct_sun_diffuse_col = vec3(0.2f, 0.8f, 0.54f);
	}
#endif

	// Flip normal into hemisphere camera is in.
	if(dot(unit_normal_ws, cam_to_pos_ws) > 0.0)
		unit_normal_ws = -unit_normal_ws;

	float final_metallic_frac = use_metallic_frac;
	float unclamped_roughness = use_roughness;
#if !TERRAIN
	if((MAT_UNIFORM.flags & HAVE_METALLIC_ROUGHNESS_TEX_FLAG) != 0)
	{
		vec2 mr_tex_val = texture(METALLIC_ROUGHNESS_TEX, main_tex_coords).bg;
		final_metallic_frac *= mr_tex_val.x;
		unclamped_roughness *= mr_tex_val.y;
	}
#else
	unclamped_roughness = mix(unclamped_roughness, 0.1, terrain_wetness); // Wet sand is shiny
#endif
	float final_roughness = max(0.04, unclamped_roughness); // Avoid too small roughness values resulting in glare/bloom artifacts

	final_roughness = mix(final_roughness, 0.6f, snow_frac);
	final_metallic_frac *= (1.0 - snow_frac);

	float final_fresnel_scale = MAT_UNIFORM.fresnel_scale * (1.0 - square(final_roughness)); // Reduce fresnel reflection at higher roughnesses

	if((mat_common_flags & DOING_SSAO_PREPASS_FLAG) != 0)
	{
		// The prepass colour is what the SSR and SSGI traces see when they hit this surface, from some other direction, but specular reflection depends on
		// the view direction.  So the prepass approximates the BRDF at normal incidence, the same from every direction, with no specular reflection.
		// Dielectrics are then just diffuse.  Metals, whose colour is their reflectance at normal incidence, F0, are treated as diffuse with albedo F0,
		// which under uniform sky radiance gives the same result as their specular reflection.
		final_fresnel_scale = 0.0;
		final_metallic_frac = 0.0;
	}

	highp float alpha2 = alpha2ForRoughness(final_roughness);

	//----------------------- Direct lighting from interior lights ----------------------------
	// light_indices are packed from index 0 with -1 filling the unused tail, so if index 0 is -1 there are no local lights.
	highp vec3 local_light_radiance = vec3(0.f);
	if(light_indices_0.x >= 0)
	{
		int indices[8];
		indices[0] = light_indices_0.x;
		indices[1] = light_indices_0.y;
		indices[2] = light_indices_0.z;
		indices[3] = light_indices_0.w;
		indices[4] = light_indices_1.x;
		indices[5] = light_indices_1.y;
		indices[6] = light_indices_1.z;
		indices[7] = light_indices_1.w;

		vec3 diffuse_bsdf = refl_diffuse_col.xyz * (1.0 / 3.141592653589793);
		for(int i=0; i<8; ++i)
		{
			int light_index = indices[i];
			if(light_index < 0)
				break;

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
			vec3 specular_fresnel = computeFresnelReflectance(h_cos_theta, refl_diffuse_col.xyz, final_fresnel_scale, final_metallic_frac);

			highp vec3 specular = trowbridgeReitzPDF(h_cos_theta, alpha2) * specular_fresnel;

			highp vec3 bsdf = diffuse_bsdf + specular;
			highp vec3 reflected_radiance = bsdf * (cos_theta_term * dir_factor / pos_to_light_len2) * light_emitted_radiance;

			local_light_radiance += reflected_radiance;
		}
	}


	//------------- Compute specular microfacet terms for sun lighting --------------
	highp vec3 specular = vec3(0.0);
	if(light_cos_theta > 0.0)//> -0.3)
	{
		highp vec3 h_sum = frag_to_cam_ws + sundir_ws.xyz;
		highp float h_len2 = dot(h_sum, h_sum);
		if(h_len2 > 1.0e-12)
		{
			highp vec3 h_ws = h_sum * inversesqrt(h_len2);
			float shadow_factor = light_cos_theta;//smoothstep(-0.3, 0.0, light_cos_theta);
			highp float h_cos_theta = max(0.0, dot(h_ws, unit_normal_ws));

			highp float V = smithMaskingShadowingV(unit_normal_ws, sundir_ws.xyz, frag_to_cam_ws, alpha2);

			vec3 specular_fresnel = computeFresnelReflectance(h_cos_theta, refl_diffuse_col.xyz, final_fresnel_scale, final_metallic_frac);

			specular = (V * trowbridgeReitzPDF(h_cos_theta, alpha2) * shadow_factor) * specular_fresnel;
		}
	}


	// Shadow mapping
	float sun_vis_factor = 0.0;
#if SHADOW_MAPPING

	if(sun_light_cos_theta_factor != 0.0) // Avoid doing shadow map lookups for faces facing away from sun.
	{
#if IRRADIANCE_PROBES_SUPPORT
		// A capture's pos_cs is relative to the probe, which breaks the usual cascade selection.  See
		// getProbeCaptureSunVisFactor().
		if((mat_common_flags & DOING_PROBE_CAPTURE_FLAG) != 0)
		{
			#if !IMPOSTERABLE
			float pixel_hash = texture(blue_noise_tex, gl_FragCoord.xy * (1.f / 64.f)).x;
			#endif
			sun_vis_factor = getProbeCaptureSunVisFactor(shadow_pos_ws, static_depth_tex, pixel_hash, pre_normal_map_sun_cos_theta, static_cascade_bias_scales);
		}
		else
#endif
		{
			if(-pos_cs.z < 1024.0)
			{
				#if !IMPOSTERABLE
				float pixel_hash = texture(blue_noise_tex, gl_FragCoord.xy * (1.f / 64.f)).x;
				#endif
				sun_vis_factor = getShadowMappingSunVisFactor(shadow_pos_ws, dynamic_depth_tex, static_depth_tex, pixel_hash, pos_cs, pre_normal_map_sun_cos_theta,
					dynamic_cascade_bias_scales, static_cascade_bias_scales);
			}
			else
				sun_vis_factor = 1.0;
		}
	}

#else // else if !SHADOW_MAPPING:
	sun_vis_factor = 1.0;
#endif

	// Apply cloud shadows
#if RENDER_CLOUD_SHADOWS
	if(((mat_common_flags & CLOUD_SHADOWS_FLAG) != 0) && pos_ws.z < 1000.f && sun_vis_factor != 0.0) // If below cloud layer, and sunlight factor is not already zero:
	{
		sun_vis_factor *= getCumulusTransparencyFactor(pos_ws, sundir_ws.xyz, time, fbm_tex);
	}
#endif


	

	vec3 sky_irradiance, transmission_sky_irradiance;
#if LIGHTMAPPING
	// glTexImage2D expects the start of the texture data to be the lower left of the image, whereas it is actually the upper left.  So flip y coord to compensate.
	sky_irradiance = texture(LIGHTMAP_TEX, vec2(lightmap_coords.x, -lightmap_coords.y)).xyz;
#else
	{
#if IRRADIANCE_PROBES_SUPPORT
		// Three sources, switchable at runtime for comparison: the probe grid, the global sky probe on its own,
		// or cosine_env_tex directly.  The latter two should look the same, since the global sky probe is just a
		// resampled copy of cosine_env_tex.
		//
		// Every probe tile is indexed by a world space direction: the grid probes because they are captured in
		// world space, the global sky probe because the bake rotates it out of cosine_env_tex's sun-aligned
		// frame.  So only the cosine_env_tex branch below needs the rotated normal.
		if((mat_common_flags & USE_PROBE_IRRADIANCE_FLAG) != 0)
		{
			if((mat_common_flags & USE_PROBE_GRID_FLAG) != 0)
			{
				// Outside the probe volume the lookup falls back to the global sky probe - except during a
				// capture, where that fallback would be unoccluded sky feeding back into the grid.
				bool sky_fallback = (mat_common_flags & DOING_PROBE_CAPTURE_FLAG) == 0;
				sky_irradiance = sampleProbeGridIrradiance(pos_ws, unit_normal_ws, probe_grid_origin, probe_grid_dims, (mat_common_flags & USE_PROBE_VISIBILITY_FLAG) != 0, sky_fallback, probe_irradiance_tex); // integral over hemisphere of cosine * incoming radiance * 1.0e-9
			#if FANCY_DOUBLE_SIDED
				transmission_sky_irradiance = sampleProbeGridIrradiance(pos_ws, -unit_normal_ws, probe_grid_origin, probe_grid_dims, (mat_common_flags & USE_PROBE_VISIBILITY_FLAG) != 0, sky_fallback, probe_irradiance_tex);
			#endif
			}
			else
			{
				sky_irradiance = sampleProbeIrradiance(GLOBAL_SKY_PROBE_INDEX, unit_normal_ws, probe_irradiance_tex);
			#if FANCY_DOUBLE_SIDED
				transmission_sky_irradiance = sampleProbeIrradiance(GLOBAL_SKY_PROBE_INDEX, -unit_normal_ws, probe_irradiance_tex);
			#endif
			}
		}
		else
#endif // IRRADIANCE_PROBES_SUPPORT
		{
			// cosine_env_tex assumes the sun is in the +x direction, so rotate unit_normal_ws accordingly.
			float neg_env_phi = -env_phi;
			vec3 rot_norm = vec3(
				cos(neg_env_phi) * unit_normal_ws.x - sin(neg_env_phi) * unit_normal_ws.y,
				sin(neg_env_phi) * unit_normal_ws.x + cos(neg_env_phi) * unit_normal_ws.y,
				unit_normal_ws.z
			);

			sky_irradiance = texture(cosine_env_tex, rot_norm).xyz; // integral over hemisphere of cosine * incoming radiance from sky * 1.0e-9
		#if FANCY_DOUBLE_SIDED
			transmission_sky_irradiance = texture(cosine_env_tex, -rot_norm).xyz; // integral over hemisphere of cosine * incoming radiance from sky * 1.0e-9
		#endif
		}
	}
#endif


#if BLOB_SHADOWS
	for(int i=0; i<num_blob_positions; ++i)
	{
		highp vec3 pos_to_blob_centre = blob_positions[i].xyz - pos_ws;
		const highp float r = 0.4;
		const highp float r2 = r * r;
		highp float d2 = dot(pos_to_blob_centre, pos_to_blob_centre); // d^2

		if(d2 > 1.0e-6)
		{
			float bl = max(0.0, dot(unit_normal_ws, pos_to_blob_centre) * inversesqrt(d2)) * min(1.0, r2 / d2);

			float vis = 1.0 - bl * 0.7f;
			sky_irradiance *= vis;
			local_light_radiance *= vis;
		}
	}
#endif


	// Reflect cam-to-fragment vector in ws normal
	highp vec3 reflected_dir_ws = unit_cam_to_pos_ws - unit_normal_ws * (2.0 * dot(unit_normal_ws, unit_cam_to_pos_ws));
	highp float frag_depth = -pos_cs.z;

	vec3 spec_refl_light = vec3(0.0); // spectral radiance * 1.0e-9
	vec4 ssr_val = vec4(0.0); // xyz = SSR hit spectral radiance * coverage, w = hit coverage.  See ssr_blur_pyramid_frag_shader.glsl.
#if SSAO_SUPPORT
	if((mat_common_flags & DO_SSAO_FLAG) != 0)
	{
		// Apply SSAO
		// prepass_depth_tex holds the packed ssao_depth_normal_texture written by compute_ssao_frag_shader.glsl:
		// xyz = cam-space normal, w = linear depth (or < 0 where nothing was drawn in the pre-pass).
		vec2 frag_coords = gl_FragCoord.xy;

		// Get coordinates for the 4 SSAO texels surrounding the current fragment.
		// Accumulate AO, indirect illumination and spec reflected radiance only from the surrounding texels that share similar depths and normals.
		vec2 prepass_frag_coords = frag_coords * 0.5f;
		ivec2 prepass_frag_coords_i = ivec2(int(prepass_frag_coords.x), int(prepass_frag_coords.y));
		ivec2 prepass_frag_coords_other_i;
		if(fract(prepass_frag_coords.x) < 0.5)
			prepass_frag_coords_other_i.x = prepass_frag_coords_i.x - 1;
		else
			prepass_frag_coords_other_i.x = prepass_frag_coords_i.x + 1;

		if(fract(prepass_frag_coords.y) < 0.5)
			prepass_frag_coords_other_i.y = prepass_frag_coords_i.y - 1;
		else
			prepass_frag_coords_other_i.y = prepass_frag_coords_i.y + 1;

		ivec2 a_texel_indices = prepass_frag_coords_i;
		ivec2 b_texel_indices = ivec2(prepass_frag_coords_other_i.x, prepass_frag_coords_i.y);
		ivec2 c_texel_indices = prepass_frag_coords_other_i;
		ivec2 d_texel_indices = ivec2(prepass_frag_coords_i.x, prepass_frag_coords_other_i.y);

		vec4 depth_norm_a = texelFetch(prepass_depth_tex, a_texel_indices, /*lod=*/0);
		vec4 depth_norm_b = texelFetch(prepass_depth_tex, b_texel_indices, /*lod=*/0);
		vec4 depth_norm_c = texelFetch(prepass_depth_tex, c_texel_indices, /*lod=*/0);
		vec4 depth_norm_d = texelFetch(prepass_depth_tex, d_texel_indices, /*lod=*/0);

		bool do_ssr = (frag_depth <= 80.0);

		// Fast path: if nothing was drawn in the prepass at all 4 surrounding texels and this fragment is beyond the prepass distance,
		// skip the depth/normal comparisons and 3x3 fallback loop completely.
		if(depth_norm_a.w < 0.0 && depth_norm_b.w < 0.0 && depth_norm_c.w < 0.0 && depth_norm_d.w < 0.0 && !do_ssr)
		{
			// ssao_val = (0,0,0,1), ssr_val = (0,0,0,0) -> sky_irradiance unchanged.
		}
		else
		{
			float V_dot_n = abs(dot(unit_cam_to_pos_ws, prepass_unit_normal_ws));
			float depth_thresh = 0.005 * frag_depth / max(0.05, V_dot_n);

			vec3 unit_normal_cs = normalize(frag_view_matrix * vec4(prepass_unit_normal_ws, 0.0)).xyz;

			const float NORM_DOT_THRESHOLD = 0.7;
			vec4 ssao_val = vec4(0.0);
			float weight = 0.0;
			if((depth_norm_a.w >= 0.0) && (abs(depth_norm_a.w - frag_depth) < depth_thresh) && (abs(dot(depth_norm_a.xyz, unit_normal_cs)) > NORM_DOT_THRESHOLD))
			{
				ssao_val        += texelFetch(ssao_tex,          a_texel_indices, /*lod=*/0);
				if(do_ssr) ssr_val += texelFetch(ssao_specular_tex, a_texel_indices, /*lod=*/0);
				weight += 1.0;
			}
			if((depth_norm_b.w >= 0.0) && (abs(depth_norm_b.w - frag_depth) < depth_thresh) && (abs(dot(depth_norm_b.xyz, unit_normal_cs)) > NORM_DOT_THRESHOLD))
			{
				ssao_val        += texelFetch(ssao_tex,          b_texel_indices, /*lod=*/0);
				if(do_ssr) ssr_val += texelFetch(ssao_specular_tex, b_texel_indices, /*lod=*/0);
				weight += 1.0;
			}
			if((depth_norm_c.w >= 0.0) && (abs(depth_norm_c.w - frag_depth) < depth_thresh) && (abs(dot(depth_norm_c.xyz, unit_normal_cs)) > NORM_DOT_THRESHOLD))
			{
				ssao_val        += texelFetch(ssao_tex,          c_texel_indices, /*lod=*/0);
				if(do_ssr) ssr_val += texelFetch(ssao_specular_tex, c_texel_indices, /*lod=*/0);
				weight += 1.0;
			}
			if((depth_norm_d.w >= 0.0) && (abs(depth_norm_d.w - frag_depth) < depth_thresh) && (abs(dot(depth_norm_d.xyz, unit_normal_cs)) > NORM_DOT_THRESHOLD))
			{
				ssao_val        += texelFetch(ssao_tex,          d_texel_indices, /*lod=*/0);
				if(do_ssr) ssr_val += texelFetch(ssao_specular_tex, d_texel_indices, /*lod=*/0);
				weight += 1.0;
			}

			if(weight == 0.0)
			{
				// No surrounding texel has a similar depth and normal.  This happens for surfaces too thin to have been captured in the half-res pre-pass, such as the side
				// faces at steps in depth, and for objects not drawn in the pre-pass at all.  For the former, use the texel with the closest depth, if it's reasonably close,
				// as no SSAO would make a visible discontinuity with the neighbouring pixels.
				// Search the 3x3 texels around the fragment, rather than just the 4 above: the pre-pass resolve gives texels on a depth edge the depth of the nearer
				// surface, so for a fragment on the farther side of an edge, the matching texels may be one texel further away.
				ivec2 prepass_res = textureSize(prepass_depth_tex, /*lod=*/0);
				ivec2 closest_texel_indices = a_texel_indices;
				float closest_depth_diff = 1.0e30;
				for(int dy=-1; dy<=1; ++dy)
				for(int dx=-1; dx<=1; ++dx)
				{
					ivec2 texel_indices = clamp(prepass_frag_coords_i + ivec2(dx, dy), ivec2(0), prepass_res - ivec2(1));
					float prepass_d = texelFetch(prepass_depth_tex, texel_indices, /*lod=*/0).w;
					if(prepass_d >= 0.0)
					{
						float depth_diff = abs(prepass_d - frag_depth);
						if(depth_diff < closest_depth_diff)
						{
							closest_depth_diff = depth_diff;
							closest_texel_indices = texel_indices;
						}
					}
				}

				if(closest_depth_diff < depth_thresh * 4.0)
				{
					ssao_val        = texelFetch(ssao_tex,          closest_texel_indices, /*lod=*/0);
					if(do_ssr) ssr_val = texelFetch(ssao_specular_tex, closest_texel_indices, /*lod=*/0);
				}
				else
				{
					ssao_val = vec4(0.0, 0.0, 0.0, 1.0);
					ssr_val = vec4(0.0); // No coverage, so the env map is used.
				}
			}
			else
			{
				float inv_weight = 1.0 / weight;
				ssao_val *= inv_weight;
				ssr_val *= inv_weight;
			}


			sky_irradiance = sky_irradiance * ssao_val.w;
			sky_irradiance += ssao_val.xyz;
		}
	}
#endif // end if SSAO_SUPPORT

	// During a probe capture this lookup is the last unoccluded-sky term left: it reads specular_env_tex directly,
	// which the probe grid does not gate, so an interior wall would keep a fresnel-weighted slice of full sky
	// however enclosed it is.  Left in, that puts a floor under how dark the grid can converge to.  Dropped rather
	// than redirected at the grid, since the capture is convolved to diffuse irradiance regardless.
	// spec_refl_light stays at its vec3(0.0) initialiser: the SSAO branch above cannot have run, DO_SSAO_FLAG is
	// never set during a capture.
	// With SSR, the env map is looked up here rather than in the half-res SSR pass, so that it uses the full-res, normal-mapped normal, and is not blurred
	// by the SSR blur, as it's already prefiltered for roughness.  It fills in where the SSR traces missed: (1 - coverage).
	if((mat_common_flags & DOING_PROBE_CAPTURE_FLAG) == 0)
	{
		bool use_ssr = ((mat_common_flags & DO_SSAO_FLAG) != 0) && (frag_depth <= 80.0);
		if(use_ssr && (ssr_val.w >= 0.9995))
		{
			spec_refl_light = ssr_val.xyz;
		}
		else if((final_fresnel_scale > 0.0) || (final_metallic_frac > 0.0))
		{
			//========================= Do specular reflection of environment, weighted by fresnel factor ============================
	
			// Look up env map for reflected dir
			highp float map_f = final_roughness * 6.9999;
			int map_lower = int(map_f);
			int map_higher = map_lower + 1;
			float map_t = map_f - float(map_lower);

			float refl_theta = fastApproxACos(reflected_dir_ws.z);
			float refl_phi = fastApproxAtan(reflected_dir_ws.y, reflected_dir_ws.x) - env_phi; // env_phi term is to rotate reflection so it aligns with env rotation.
			// Note: specular_env_tex is just one side of the sphere of directions, so phi varies from 0 to pi.
			vec2 refl_map_coords = vec2(refl_phi * (1.0 / PI), clamp(refl_theta * (1.0 / PI), 1.0 / 64.0, 1.0 - 1.0 / 64.0)); // Clamp to avoid texture coord wrapping artifacts.

			vec3 spec_refl_light_lower  = texture(specular_env_tex, vec2(refl_map_coords.x, float(map_lower)  * (1.0/8.0) + refl_map_coords.y * (1.0/8.0))).xyz; //  -refl_map_coords / 8.0 + map_lower  * (1.0 / 8)));
			vec3 spec_refl_light_higher = texture(specular_env_tex, vec2(refl_map_coords.x, float(map_higher) * (1.0/8.0) + refl_map_coords.y * (1.0/8.0))).xyz;
			spec_refl_light = spec_refl_light_lower * (1.0 - map_t) + spec_refl_light_higher * map_t; // spectral radiance * 1.0e-9

#if VOLUMETRIC_CLOUDS
			// The cloud env map isn't prefiltered for roughness, so fade the clouds out on rougher surfaces rather than reflect them sharply.
			float cloud_refl_weight = 1.0 - smoothstep(0.1, 0.3, final_roughness);
			if(cloud_refl_weight > 0.0)
			{
				// Bicubic, since a smooth surface reflecting the sky above it magnifies the map's texels to many pixels each.
				vec4 refl_cloud = sampleCloudEnvMapBicubic(cloudEnvMapParallaxDir(pos_ws, reflected_dir_ws, mat_common_campos_ws.xyz, cloud_layer_mid_z), cloud_env_tex);
				spec_refl_light = mix(spec_refl_light, spec_refl_light * refl_cloud.a + refl_cloud.rgb, cloud_refl_weight);
			}
#endif

			if(use_ssr)
				spec_refl_light = ssr_val.xyz + spec_refl_light * (1.0 - ssr_val.w);
		}
	}

	float fresnel_cos_theta = max(0.0, dot(reflected_dir_ws, unit_normal_ws));
	vec3 refl_fresnel = computeEnvFresnelReflectance(fresnel_cos_theta, refl_diffuse_col.xyz, final_roughness, final_fresnel_scale, final_metallic_frac);

	//========================= Emission ============================
	vec3 emission_col = vec3(MAT_UNIFORM.emission_colour_r, MAT_UNIFORM.emission_colour_g, MAT_UNIFORM.emission_colour_b);
#if !TERRAIN
	if((MAT_UNIFORM.flags & HAVE_EMISSION_TEX_FLAG) != 0)
	{
		vec3 emission_tex_col = texture(EMISSION_TEX, main_tex_coords).xyz;

		if((MAT_UNIFORM.flags & CONVERT_ALBEDO_FROM_SRGB_FLAG) != 0) // TODO: use different flag for emission
			emission_tex_col = fastApproxNonLinearSRGBToLinearSRGB(emission_tex_col);

		emission_col *= emission_tex_col;
	}
#endif



	vec3 sun_light = sun_spec_rad_times_solid_angle.xyz * sun_vis_factor; // sun_spec_rad_times_solid_angle is Sun spectral radiance multiplied by solid angle

	//------------------------------- Light reaching underwater surfaces ---------------------------
	// Light reaching a surface below the water has come down through it.  The unscattered sun beam is attenuated by
	// water_sigma_t, and carries the caustic pattern.  Scattering by particles in water is strongly forward-peaked, so the
	// light scattered out of the beam mostly carries on downwards, as a smooth glow: the downwelling light as a whole only
	// loses its absorbed and backscattered parts, giving the diffuse attenuation coefficient Kd ~= (a + b_b) / mu, where
	// the backscattered fraction b_b / b ~= 0.02 (Petzold).
	// The sun's cosine factor and shadows still use the unrefracted sun direction, to stay consistent with the shadow maps.
#if UNDERWATER_CAUSTICS
	// Caustics are projected onto a plane normal to the direction to the sun.  The texture repeats every metre.
	// Computed outside the branch below, as the derivatives would be undefined inside it.
	highp vec2 caustic_uv = vec2(dot(pos_ws, caustic_right_ws.xyz), dot(pos_ws, caustic_up_ws.xyz));
	vec2 caustic_uv_dx = dFdx(caustic_uv);
	vec2 caustic_uv_dy = dFdy(caustic_uv);
#endif

	if(((mat_common_flags & DRAW_WATER_FLAG) != 0) && (pos_ws.z < water_level_z))
	{
		float surface_depth = water_level_z - pos_ws.z;
		float sun_cos = max(0.0, sundir_ws.z);
		float refracted_sun_cos = sqrt(1.0 - (1.0 - square(sun_cos)) * (1.0 / square(WATER_IOR)));
		float sun_path_len = surface_depth / refracted_sun_cos;

		vec3 water_kd_coeff = water_sigma_a.xyz + water_sigma_s.xyz * 0.02; // Kd * mu
		vec3 sun_total_trans  = exp(water_kd_coeff * -sun_path_len); // Unscattered plus forward-scattered sunlight.
		vec3 sun_direct_trans = exp(water_sigma_t.xyz * -sun_path_len);  // Unscattered sunlight only.

		vec3 caustic = vec3(1.0); // Unscattered sun irradiance relative to its average over the caustic pattern.
#if UNDERWATER_CAUSTICS
		// Work out which two animation frames to blend between, assuming 24 fps.  caustic_tex is an array texture with
		// one layer per frame, so this is all done here rather than by binding two textures on the CPU side.
		// NOTE: wrap the time before scaling it up, not after.  time is a monotonically increasing float, so time*24.0
		// loses fractional precision as the session goes on: after a few hours the blend between frames would quantise
		// into visible steps and eventually stop advancing altogether.
		float num_caustic_frames = float(textureSize(caustic_tex, 0).z);
		float caustic_t = fract(time * (36.0 / num_caustic_frames)) * num_caustic_frames; // In [0, num_caustic_frames)
		float caustic_frame = floor(caustic_t);
		float caustic_frac = caustic_t - caustic_frame; // Get fraction through frame.
		float next_caustic_frame = mod(caustic_frame + 1.0, num_caustic_frames);

		// Interpolate between caustic animation frames.  NOTE: the layer coordinate of an array texture is not
		// filtered between layers, so the two layers have to be fetched and blended explicitly.
		vec3 caustic_val = mix(
			textureGrad(caustic_tex, vec3(caustic_uv, caustic_frame),      caustic_uv_dx, caustic_uv_dy).xyz,
			textureGrad(caustic_tex, vec3(caustic_uv, next_caustic_frame), caustic_uv_dx, caustic_uv_dy).xyz,
			caustic_frac);

		// Dividing by the pattern's mean per channel makes it conserve energy at each wavelength: dispersion splits the
		// colours apart, but doesn't change the average colour of the sunlight.  The mean is of the linear values over all
		// frames, as printed by the caustic texture building code in substrata's ResourceProcessing.cpp.  Update it if the texture changes.
		const vec3 caustic_mean = vec3(0.09202, 0.05443, 0.03778);

		// The light converges into the pattern over the first few metres below the waves, so the pattern fades in with depth.
		caustic = mix(vec3(1.0), caustic_val * (1.0 / caustic_mean), smoothstep(0.0, 2.0, sun_path_len));
#endif

		sun_light *= (1.0 - dielectricFresnelReflForIOR1_333(sun_cos)) * (sun_direct_trans * caustic + (sun_total_trans - sun_direct_trans));

		// Skylight comes down at all angles within Snell's window, with an average cosine of ~0.85 below the surface, and
		// ~7% of it is reflected at the surface.  The specular reflection is attenuated the same way, as a stand-in for
		// the surroundings it would really see.
		vec3 sky_trans = 0.93 * exp(water_kd_coeff * (-surface_depth / 0.85));
		sky_irradiance *= sky_trans;
		transmission_sky_irradiance *= sky_trans;
		spec_refl_light *= sky_trans;
	}

	
#if MATERIALISE_EFFECT
	// box mapping
	highp vec2 materialise_coords;
	if(abs(unit_normal_ws.x) > abs(unit_normal_ws.y))
	{
		if(abs(unit_normal_ws.x) > abs(unit_normal_ws.z)) // |x| > |z| && |x| > |y|
			materialise_coords = pos_ws.yz;
		else // |z| >= |x| > |y|:
			materialise_coords = pos_ws.xy;
	}
	else // else |y| >= |x|:
	{
		if(abs(unit_normal_ws.y) > abs(unit_normal_ws.z))
			materialise_coords = pos_ws.xz;
		else // |z| >= |y| >= |x|
			materialise_coords = pos_ws.xy;
	}

	float sweep_speed_factor = 3.0;
	float sweep_frac = (pos_ws.z - MAT_UNIFORM.materialise_lower_z) / (MAT_UNIFORM.materialise_upper_z - MAT_UNIFORM.materialise_lower_z); // Fraction up the object this fragment is
	float materialise_stage = fbmMix(materialise_coords * 0.2, fbm_tex) * 0.4 + sweep_frac; // At what fraction of the effect time [0, 1], should this fragment be materialised (opaque?)
	float use_frac = (time - MAT_UNIFORM.materialise_start_time) * sweep_speed_factor - materialise_stage - 0.0; // Fraction through effect we are for this fragment

	float band_1_centre = 0.1;
	float band_2_centre = 0.8;
	float band_1 = cubicPulse(/*centre*/band_1_centre, /*width=*/0.06, use_frac);
	float band_2 = cubicPulse(/*centre*/band_2_centre, /*width=*/0.06, use_frac);

	if(use_frac < band_1_centre)
		discard;
	if(use_frac >= band_1_centre + 0.05 && use_frac < band_2_centre)
	{
		highp vec2 hex_centre = closestHexCentre(materialise_coords * 40.0);
		float hex_frac = hexFracToEdge(hex_centre - materialise_coords * 40.0);

		highp uvec2 hex_id = uvec2(hex_centre + vec2(100000.0, 100000.0));
		float materialise_pixel_hash = hash(hex_id);

		float hex_interior_frac = (time - MAT_UNIFORM.materialise_start_time) * sweep_speed_factor;// - materialise_stage - 0.3;
		if(hex_interior_frac < materialise_pixel_hash + /*fill-in delay=*/0.7 + sweep_frac)
			discard;

		emission_col =  vec3(0.0,0.2,0.5) * //vec4(MAT_UNIFORM.materialise_r, MAT_UNIFORM.materialise_g, MAT_UNIFORM.materialise_b, 0.0) * 
			smoothstep(0.8, 0.9, hex_frac) * 4.0;
	}

	emission_col += (band_1 * vec3(1,1,1.0)  + band_2 * vec3(0.0,1,0.5)) * 10.0;
#endif // MATERIALISE_EFFECT


	highp vec3 col =
		sky_irradiance * refl_diffuse_col.xyz * (1.0 / PI) * (1.0 - refl_fresnel) * (1.0 - final_metallic_frac) +  // diffuse reflection part of BRDF * incoming radiance from sky
		spec_refl_light * refl_fresnel + // Specular reflection of sky or local environment with SSR
		sun_light * direct_sun_diffuse_col * ((1.0 - refl_fresnel) * (1.0 - final_metallic_frac) * (1.0 / PI) * sun_light_cos_theta_factor) + //  Diffuse substrate part of BRDF * direct sun light
		sun_light * specular * sun_light_cos_theta_factor + // direct sun light radiance * specular BSDF * cos(theta)
		local_light_radiance + // Reflected light from local light sources.
		emission_col;

#if FANCY_DOUBLE_SIDED
	col += transmission_sky_irradiance * trans_diffuse_col * (1.0 / PI);
#endif

#if IRRADIANCE_PROBES_SUPPORT && !FANCY_DOUBLE_SIDED
	// A probe capture draws with face culling off, so a probe inside solid geometry sees that geometry's interior.
	// Those fragments pick up direct sun they should not have.  The normal is flipped towards the viewer further
	// down ("Flip normal into hemisphere camera is in"), but light_cos_theta above was computed before that, from
	// the unflipped normal - so the back of a wall's outer skin tests against a normal pointing outwards towards
	// the sun, passes max(0, light_cos_theta), and is reported lit by the shadow map, since that surface really is
	// sunlit on its far side.  sky_irradiance is sampled after the flip and so comes out near zero; it is the sun
	// term alone that leaks, and it leaks at full strength.
	//
	// frag_to_cam_dot_normal < 0 is the same front/back test the FANCY_DOUBLE_SIDED path uses above; here the
	// camera is the probe, so it reads as "the probe is behind this surface".  It has to be the value computed
	// before the flip - afterwards the dot product is non-negative by construction and this could never fire.
	// Preferred over gl_FrontFacing, which is winding-based and would need correcting for mirrored objects -
	// normally handled by culling front faces instead of back, a correction the capture batches throw away when
	// they zero the culling bits.
	//
	// Black rather than discard: the fragment still has to write depth, since the capture depth buffer is what
	// the convolution turns into the probe's Chebyshev visibility tile.
	//
	// Genuinely two-sided materials are excluded: they have no inside, and their backfaces were being drawn long
	// before probe captures existed.
	if(((mat_common_flags & DOING_PROBE_CAPTURE_FLAG) != 0) &&
		(frag_to_cam_dot_normal < 0.0) &&
		((MAT_UNIFORM.flags & SIMPLE_DOUBLE_SIDED_FLAG) == 0))
	{
		col = vec3(0.0);
	}
#endif

	if((mat_common_flags & DO_SSAO_FLAG) == 0)
	{
		// If this is the prepass:
//		col += sky_irradiance * sun_diffuse_col * (1.0 / PI) * (1.0 - refl_fresnel) * (1.0 - final_metallic_frac);  // Diffuse substrate part of BRDF * incoming radiance from sky
	}
	
	//vec4 col = (sun_light + 3000000000.0)  * diffuse_col;

#if DEPTH_FOG
	// Blend with background/fog colour
	vec3 transmission = exp(air_scattering_coeffs.xyz * -cam_to_pos_dist);

	col *= transmission;
	col += sun_and_sky_av_spec_rad.xyz * (1.0 - transmission); // Add in-scattered sky+sunlight
#endif

	//------------------------------- Apply underwater attenuation and in-scattering along the view path ---------------------------
	// The water's effect on the light reaching the surface, including caustics, was applied to the light terms above.
	// If the camera is above the water, the water shader handles the path from the surface to the camera.
#if UNDERWATER_CAUSTICS
	if(((mat_common_flags & DRAW_WATER_FLAG) != 0) && (mat_common_campos_ws.z < water_level_z)) // If water is enabled and the camera is below the surface:
	{
		vec3 inscattering = waterInscatteredRadiance(/*start_depth=*/water_level_z - mat_common_campos_ws.z, unit_cam_to_pos_ws, cam_to_pos_dist,
			sundir_ws.xyz, sun_spec_rad_times_solid_angle.xyz, sky_av_spec_rad.xyz, /*sun_vis=*/1.0);

		col = col * exp(water_sigma_t.xyz * -cam_to_pos_dist) + inscattering;
	}
#endif // UNDERWATER_CAUSTICS
	//------------------------------- End apply underwater effects ---------------------------


#if SDF_TEXT
	float half_w = (fwidth(use_texture_coords.x) + fwidth(use_texture_coords.y)) * 30.0f;
	float dist_field_tex_val = texture(DIFFUSE_TEX, use_texture_coords).w;
	float alpha = smoothstep(0.5f - half_w, 0.5f + half_w, dist_field_tex_val);
#else

	float alpha;
	#if ALPHA_TEST
		if((mat_common_flags & ALPHA_TO_COVERAGE_ENABLED_FLAG) == 0) // If alpha-to-coverage is disabled:
			alpha = use_diffuse_colour.w; // Use alpha of material constant colour, for alpha cutout techniques.
		else
			alpha = refl_diffuse_col.w; // Output texture alpha to use for coverage.
	#else
		alpha = use_diffuse_colour.w; // Use alpha of material constant colour, for alpha cutout/punch-through techniques (showing web view in iframe under the opengl frame in browser).
	#endif
#endif
	
#if DO_POST_PROCESSING
	colour_out = vec4(col, alpha); // toNonLinear will be done after adding blurs etc.
#else
	colour_out = vec4(toneMapToNonLinear(col), alpha);
#endif

#if DECAL
	// materialise_start_time = particle spawn time
	float life_time = time - MAT_UNIFORM.materialise_start_time;
	float overall_alpha_factor = max(0.0, min(1.0, refl_diffuse_col.w + life_time * MAT_UNIFORM.dopacity_dt));

	colour_out.w = overall_alpha_factor;
#endif

	vec3 unit_normal;
	if((mat_common_flags & DOING_SSAO_PREPASS_FLAG) != 0) // If doing prepass:
	{
		unit_normal = normalize(frag_view_matrix * vec4(unit_normal_ws, 0.0)).xyz; // use cam space normal
		colour_out.w = unclamped_roughness;
	}
	else
		unit_normal = unit_normal_ws;
	normal_out = snorm12x2_to_unorm8x3(float32x3_to_oct(unit_normal));
}
