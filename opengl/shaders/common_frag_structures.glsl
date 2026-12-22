

// Data that is shared between all objects, and is updated once per frame.
// Should be the same layout as in OpenGLEngine.h
UBO_LAYOUT(MATERIAL_COMMON_UBO_BINDING_POINT_INDEX) uniform MaterialCommonUniforms
{
	highp mat4 frag_view_matrix; // World space to camera space matrix (highp for world-space translation)
	vec4 sundir_cs; // Dir to sun.
	vec4 sundir_ws; // Dir to sun.
	vec4 sun_spec_rad_times_solid_angle;
	vec4 sky_av_spec_rad;
	vec4 sun_and_sky_av_spec_rad;
	vec4 air_scattering_coeffs;
	highp vec4 mat_common_campos_ws; // highp: world-space camera position
	highp float near_clip_dist;
	highp float far_clip_dist;
	highp float time; // highp: monotonically increasing seconds; loses precision / overflows in fp16
	float l_over_w; // lens_sensor_dist / sensor width
	float l_over_h; // lens_sensor_dist / sensor height
	float env_phi;
	highp float water_level_z;
	int camera_type; // OpenGLScene::CameraType

	highp int mat_common_flags;
	highp float cloud_layer_mid_z; // Altitude the cloud env map is parallax-corrected against.  See sampleCloudEnvMapWithParallax().
	float w_over_l; // 1 / l_over_w, so shaders can multiply instead of divide
	float h_over_l; // 1 / l_over_h

	highp mat4 frag_shadow_texture_matrix[5]; // highp since WebGL fragment shaders default to mediump, which is too coarse for shadow map coordinates.

	highp vec4 probe_grid_origin; // xyz = world space position of grid probe (0, 0, 0).  w = probe spacing.
	ivec4 probe_grid_dims;  // xyz = number of probes along each axis.  w = atlas index of grid probe (0, 0, 0).

	// Per-cascade shadow map depth bias scale: (world size of a depth map texel) / (depth range of that cascade's
	// ortho volume).  Multiplied by tan(theta) in getShadowMappingSunVisFactor() to get the bias.  Only the first
	// NUM_DYNAMIC_DEPTH_TEXTURES / NUM_STATIC_DEPTH_TEXTURES components respectively are used.
	vec4 dynamic_cascade_bias_scales;
	vec4 static_cascade_bias_scales;

	// Basis of the plane normal to the sun direction that the underwater caustics are projected onto.
	vec4 caustic_right_ws;
	vec4 caustic_up_ws;

	// Water absorption, scattering and extinction coefficients, per metre, at ~650/550/450 nm.  Computed per frame from the scene's water turbidity, see setWaterUniforms() in OpenGLEngine.cpp.
	vec4 water_sigma_a;
	vec4 water_sigma_s;
	vec4 water_sigma_t; // w = distance through the water past which the scene behind is attenuated to nothing.
};

#define HAVE_MATERIAL_COMMON_UNIFORMS 1 // Some shaders include frag_utils.glsl without this file.  frag_utils.glsl tests this before using the uniforms above.


// mat_common_flags values
#define CLOUD_SHADOWS_FLAG					1
#define DO_SSAO_FLAG						2
#define DOING_SSAO_PREPASS_FLAG				4
#define USE_PROBE_IRRADIANCE_FLAG			8 // Read sky irradiance from the probe atlas instead of cosine_env_tex.
#define USE_PROBE_GRID_FLAG					16 // With the above: use the probe grid rather than just the global sky probe.
#define USE_PROBE_VISIBILITY_FLAG			32 // With the above: weight probes by the Chebyshev visibility test.
#define DOING_PROBE_CAPTURE_FLAG			64 // This draw is rendering a cube face for a probe capture, not the main view.
                                               // Suppresses the terms that would feed unoccluded sky back into the grid.
#define ALPHA_TO_COVERAGE_ENABLED_FLAG		128
#define DRAW_WATER_FLAG						256 // The scene has a water surface at water_level_z.
#define SNOW_ENABLED_FLAG					512 // Snow is enabled for the scene.  Drawn on materials with DRAW_SNOW_FLAG set.


// MaterialData flag values
#define HAVE_SHADING_NORMALS_FLAG			1
#define HAVE_TEXTURE_FLAG					2
#define HAVE_METALLIC_ROUGHNESS_TEX_FLAG	4
#define HAVE_EMISSION_TEX_FLAG				8
#define IS_HOLOGRAM_FLAG					16 // e.g. no light scattering, just emission
#define IMPOSTER_TEX_HAS_MULTIPLE_ANGLES	32
#define HAVE_NORMAL_MAP_FLAG				64
#define SIMPLE_DOUBLE_SIDED_FLAG			128
#define SWIZZLE_ALBEDO_TEX_R_TO_RGB_FLAG	256
#define CONVERT_ALBEDO_FROM_SRGB_FLAG		512
#define DRAW_SNOW_FLAG						1024 // Draw snow on upwards-facing surfaces, if SNOW_ENABLED_FLAG is set in mat_common_flags.


#define CameraType_Identity					0
#define CameraType_Perspective				1
#define CameraType_Orthographic				2
#define CameraType_DiagonalOrthographic		3


// Data that is specific to a single object.
// Should match PhongUniforms in OpenGLEngine.h
struct MaterialData
{
	vec4 diffuse_colour; // Alpha is stored in diffuse_colour.w
	float transmission_colour_r; // Avoid padding rules for vec3
	float transmission_colour_g;
	float transmission_colour_b;
	float emission_colour_r;
	float emission_colour_g;
	float emission_colour_b;
	vec2 texture_upper_left_matrix_col0;
	vec2 texture_upper_left_matrix_col1;
	vec2 texture_matrix_translation;

#if USE_BINDLESS_TEXTURES
	sampler2D diffuse_tex;
	sampler2D metallic_roughness_tex;
	sampler2D lightmap_tex;
	sampler2D emission_tex;
	sampler2D backface_albedo_tex;
	sampler2D transmission_tex;
	sampler2D normal_map;
	sampler2DArray combined_array_tex;
#else
	float padding0;
	float padding1;
	float padding2;
	float padding3;
	float padding4;
	float padding5;
	float padding6;
	float padding7;
	float padding8;
	float padding9;
	float padding10;
	float padding11;
	float padding12;
	float padding13;
	float padding14;
	float padding15;
#endif

	int flags;
	float roughness;
	float fresnel_scale;
	float metallic_frac;
	float begin_fade_out_distance;
	float end_fade_out_distance;

	highp float materialise_lower_z; // For imposters: begin_fade_in_distance.
	highp float materialise_upper_z; // For imposters: end_fade_in_distance.
	highp float materialise_start_time; // For participating media and decals which use dopacity_dt: spawn time

	float dopacity_dt; // dopacity/dt

	float padding_b0;
	float padding_b1;
};


// Should match LightGPUData struct in OpenGLEngine.h
struct LightData
{
	highp vec4 pos; // highp: world-space position
	vec4 dir;
	vec4 col;
	int light_type; // 0 = point light, 1 = spotlight
	float cone_min_cos_angle;
	float cone_max_cos_angle;

	float padding_l0;
};


struct ObJointAndMatIndicesStruct
{
	int per_ob_data_index;
	int joints_base_index;
	int material_index;
	int padding;
};
