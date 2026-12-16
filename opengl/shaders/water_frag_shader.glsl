
in vec3 normal_ws;
in highp vec3 pos_cs;
#if GENERATE_PLANAR_UVS
in highp vec3 pos_os;
#endif
in highp vec3 pos_ws;
//in vec2 texture_coords;
in highp vec3 cam_to_pos_ws;


// March the clouds along each reflected ray, instead of looking them up in the directional cloud map?  More
// accurate - the map has no parallax, which is visible on water - but it marches once per reflection
// sub-sample, which measured at roughly double the frame time (190 -> 100 fps).
#define WATER_RAYMARCH_CLOUDS 0

// Local wind.  Sets the drift of the gusts from waterGustRoughness().
#define WATER_WIND_SPEED 7.0 // m/s, at 12.5 m above the sea.
#define WATER_WIND_DIR normalize(vec2(1.0, 0.4)) // Direction the wind blows towards, in the x-y plane.

#define WATER_GUST_AMOUNT 1.0     // Contrast of the gust patches.  0 = uniform roughness.
#define WATER_GUST_CONTRAST 2.0   // Maps fbm() (roughly [-0.5, 0.5]) to gust in [0, 1].



uniform sampler2D specular_env_tex;
uniform sampler2D fbm_tex;
uniform sampler2D blue_noise_tex;
uniform sampler2D cirrus_tex;
uniform sampler2D cloud_env_tex;
uniform sampler2D aurora_tex;


uniform sampler2D main_colour_texture; // source texture
uniform sampler2D main_normal_texture;
uniform highp sampler2D main_depth_texture;

uniform sampler2DShadow dynamic_depth_tex;
uniform sampler2DShadow static_depth_tex;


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


//#if USE_SSBOS
//layout (std430) buffer LightDataStorage
//{
//	LightData light_data[];
//};
//#else
//layout (std140) uniform LightDataStorage
//{
//	LightData light_data[256];
//};
//#endif



layout(location = 0) out vec4 colour_out;
#if NORMAL_TEXTURE_IS_UINT
layout(location = 1) out uvec4 normal_out;
#else
layout(location = 1) out vec3 normal_out;
#endif


// NOTE: the wave spectrum - the hash, the amplitudes and the sum over components - lives in
// water_wave_utils.glsl, which is appended to both this shader and water_vert_shader.glsl.  The vertex shader
// displaces the tessellated mesh by the coarse end of that spectrum, so what is left to do here is the fine end.


// 'A Survey of Efficient Representations for Independent Unit Vectors', listing 1+2.
// Returns +- 1
//vec2 signNotZero(vec2 v) {
//	return vec2(((v.x >= 0.0) ? 1.0 : -1.0), ((v.y >= 0.0) ? 1.0 : -1.0));
//}

//vec3 oct_to_float32x3(vec2 e) {
//	vec3 v = vec3(e.xy, 1.0 - abs(e.x) - abs(e.y));
//	if (v.z < 0.0) v.xy = (1.0 - abs(v.yx)) * signNotZero(v.xy);
//	return normalize(v);
//}
//
//// 'A Survey of Efficient Representations for Independent Unit Vectors', listing 5.
//vec2 unorm8x3_to_snorm12x2(vec3 u) {
//	u *= 255.0;
//	u.y *= (1.0 / 16.0);
//	vec2 s = vec2(u.x * 16.0 + floor(u.y),
//		fract(u.y) * (16.0 * 256.0) + u.z);
//	return clamp(s * (1.0 / 2047.0) - 1.0, vec2(-1.0), vec2(1.0));
//}



// Converts a unit vector to a point in octahedral representation ('oct').
// 'A Survey of Efficient Representations for Independent Unit Vectors', listing 1.

// Assume normalized input. Output is on [-1, 1] for each component.
//vec2 float32x3_to_oct(in vec3 v) {
//	// Project the sphere onto the octahedron, and then onto the xy plane
//	vec2 p = v.xy * (1.0 / (abs(v.x) + abs(v.y) + abs(v.z)));
//	// Reflect the folds of the lower hemisphere over the diagonals
//	return (v.z <= 0.0) ? ((1.0 - abs(p.yx)) * signNotZero(p)) : p;
//}

// 'A Survey of Efficient Representations for Independent Unit Vectors', listing 5.
//vec3 snorm12x2_to_unorm8x3(vec2 f) {
//	vec2 u = vec2(round(clamp(f, -1.0, 1.0) * 2047.0 + 2047.0));
//	float t = floor(u.y / 256.0);
//	// If storing to GL_RGB8UI, omit the final division
//	return floor(vec3(u.x / 16.0,
//		fract(u.x / 16.0) * 256.0 + t,
//		u.y - t * 256.0)) / 255.0;
//}




// See 'Calculations for recovering depth values from depth buffer' in OpenGLEngine.cpp
highp float getDepthFromDepthTextureOrthographic(float px, float py)
{
	// Use textureLod: main_depth_texture has no mipmaps, so this samples exactly what texture() would, but without
	// emitting a gradient instruction.  This is called from inside the ray-marching loops below, and a gradient
	// instruction in a loop whose trip count varies over the quad has undefined derivatives (D3D warning X3595).
	highp float z_01 = textureLod(main_depth_texture, vec2(px, py), /*lod=*/0.0).x;

	highp float n = near_clip_dist;
	highp float f = far_clip_dist;
	return (0.5 - z_01)*(f-n) + 0.5*(f+n);

	// TODO: Handle non-USE_REVERSE_Z case
}


highp float getDepthFromDepthTexture(float px, float py)
{
	// See comment in getDepthFromDepthTextureOrthographic() above for why textureLod is used here.
	return getDepthFromDepthTextureValue(near_clip_dist, textureLod(main_depth_texture, vec2(px, py), /*lod=*/0.0).x);
}


// Returns coords in [0, 1] for visible positions
vec2 cameraToScreenSpace(vec3 pos_cs)
{
	return vec2(
		pos_cs.x / -pos_cs.z * l_over_w + 0.5,
		pos_cs.y / -pos_cs.z * l_over_h + 0.5
	);
}


// As in fog_frag_shader.glsl.
float shadowMapSunFactorAtPoint(vec3 pos_cs, vec3 pos_ws)
{
#if NUM_DEPTH_TEXTURES > 0
	return getShadowMappingSunVisFactorFast(pos_ws, dynamic_depth_tex, static_depth_tex, pos_cs);
#else
	return 1.0;
#endif
}


// Fraction of the single-scattered sunlight along a segment through the water that isn't shadowed, for the sun_vis
// argument of waterInscatteredRadiance().  The arguments are as for that function, plus the segment start position.
//
// The shadow map is sampled at points distributed along the segment in proportion to the sun in-scattering at them, so
// the samples all have equal weight.  The in-scattering falls off as exp(-k t), with k as in waterInscatteredRadiance();
// the green channel's k is used, so the distribution is only exact for green.
// Each point is tested where its refracted sunlight entered the water, so the shadows of occluders above the water - a
// boat, a cliff - bend at the surface as they should.  Occluders under the water don't shadow the in-scattering.
float waterInscatterSunVisFraction(vec3 start_ws, float start_depth, vec3 unit_dir, float d, float pixel_hash)
{
#if NUM_DEPTH_TEXTURES > 0
	start_depth = max(0.0, start_depth);
	float mu_v = -unit_dir.z;
	if(mu_v < 0.0)
		d = min(d, start_depth / -mu_v); // Stop at the surface.

	float mu_s = sqrt(1.0 - (1.0 - square(max(0.0, sundir_ws.z))) * (1.0 / square(WATER_IOR)));
	vec3 sun_dir_w = vec3(sundir_ws.xy * (1.0 / WATER_IOR), mu_s);

	float k = water_sigma_t.y * (1.0 + mu_v / mu_s);
	float cdf_d = 1.0 - exp(-k * d); // Unnormalised CDF at d.  k is negative for a segment rising faster than the sunlight does, which this still handles.

	const int NUM_SAMPLES = 4;
	float vis_sum = 0.0;
	for(int i=0; i<NUM_SAMPLES; ++i)
	{
		// Stratified, jittered per pixel, and mapped through the inverse CDF.
		float u = (float(i) + pixel_hash) * (1.0 / float(NUM_SAMPLES));
		float t = (abs(k) < 1.0e-4) ? (u * d) : (-log(1.0 - u * cdf_d) / k);

		vec3 p = start_ws + unit_dir * t;
		vec3 entry_ws = p + sun_dir_w * (max(0.0, water_level_z - p.z) / mu_s); // Where the sunlight reaching p entered the water.
		vec3 entry_cs = (frag_view_matrix * vec4(entry_ws, 1.0)).xyz;
		vis_sum += shadowMapSunFactorAtPoint(entry_cs, entry_ws);
	}
	return vis_sum * (1.0 / float(NUM_SAMPLES));
#else
	return 1.0;
#endif
}


// Returns spectral radiance from refracted_hitpos_ws towards camera.
// inscattering is the light scattered into the path by the water, see waterInscatteredRadiance().
vec3 colourForUnderwaterPoint(vec3 refracted_hitpos_ws, float refracted_px, float refracted_py, float final_refracted_water_ground_d, float water_to_ground_sun_d,
	vec3 inscattering)
{
	vec3 src_col = textureLod(main_colour_texture, vec2(refracted_px, refracted_py), /*lod=*/0.0).xyz; // Get colour value at refracted ground position.  main_colour_texture has no mipmaps, so lod 0 is what texture() would sample anyway.
//return src_col;
	//vec3 src_normal_encoded = texture(main_normal_texture, vec2(refracted_px, refracted_py)).xyz; // Encoded as a RGB8 texture (converted to floating point)
	//vec3 src_normal_ws = oct_to_float32x3(unorm8x3_to_snorm12x2(src_normal_encoded)); // Read normal from normal texture

	//--------------- Apply caustic texture ---------------
	// Caustics are projected onto a plane normal to the direction to the sun.
//	vec3 sun_right = normalize(cross(sundir_ws.xyz, vec3(0,0,1)));
//	vec3 sun_up = cross(sundir_ws.xyz, sun_right);
//	vec2 hitpos_sunbasis = vec2(dot(refracted_hitpos_ws, sun_right), dot(refracted_hitpos_ws, sun_up));
//
//	float sun_lambert_factor = max(0.0, dot(src_normal_ws, sundir_ws.xyz));
//
//	float caustic_depth_factor = 0.03 + 0.9 * (smoothstep(0.1, 2.0, water_to_ground_sun_d) - 0.8 *smoothstep(2.0, 8.0, water_to_ground_sun_d)); // Caustics should not be visible just under the surface.
//	float caustic_frac = fract(time * 24.0); // Get fraction through frame, assuming 24 fps.
//	float scale_factor = 1.0; // Controls width of caustic pattern in world space.
//	// Interpolate between caustic animation frames
//	vec3 caustic_val = mix(texture(caustic_tex_a, hitpos_sunbasis * scale_factor),  texture(caustic_tex_b, hitpos_sunbasis * scale_factor), caustic_frac).xyz;

	// Since the caustic is focused light, we should dim the src texture slightly between the focused caustic light areas.
//	src_col *= mix(vec3(1.0), vec3(0.3, 0.5, 0.7) + vec3(3.0, 1.0, 0.8) * caustic_val * 7.0, caustic_depth_factor * sun_lambert_factor);

	vec3 attentuated_col = src_col * exp(water_sigma_t.xyz * -final_refracted_water_ground_d);

	return attentuated_col + inscattering;
}




// Perturbs a water normal by a random slope drawn from the unresolved part of the wave spectrum.  slope_var is the
// per-axis variance of that part; the slope distribution of a sum of many uncorrelated components is Gaussian, and
// this is the Box-Muller transform of two uniform randoms into an isotropic 2D Gaussian slope.
// Note that this is also exactly Beckmann NDF importance sampling, since the Beckmann slope distribution is Gaussian.
vec3 perturbNormalBySlope(vec3 normal_ws, float slope_var, float u1, float u2)
{
	highp float h_slope_var = slope_var;
	highp float h_u1 = u1;
	highp float r = sqrt(max(0.0, -2.0 * h_slope_var * log(max(h_u1, 1.0e-7))));
	float theta = u2 * (2.0 * PI);

	normal_ws.x -= r * cos(theta);
	normal_ws.y -= r * sin(theta);

	// Reflecting about N, and N.V as cos(incidence), both assume unit length.
	return normalize(normal_ws);
}


// Returns the spectral radiance (* 1.0e-9) arriving from the environment - sky and sun disc - along a direction.
vec3 envReflectedRadiance(vec3 reflected_dir_ws, float roughness)
{
	int map_lower = int(roughness * 6.9999);
	int map_higher = map_lower + 1;
	float map_t = roughness * 6.9999 - float(map_lower);

	float refl_theta = fastApproxACos(reflected_dir_ws.z);
	float refl_phi = fastApproxAtan(reflected_dir_ws.y, reflected_dir_ws.x) - env_phi; // -1.f is to rotate reflection so it aligns with env rotation.
	vec2 refl_map_coords = vec2(refl_phi * (1.0 / PI), clamp(refl_theta * (1.0 / PI), 1.0 / 64.0, 1.0 - 1.0 / 64.0)); // Clamp to avoid texture coord wrapping artifacts.

	// textureLod: specular_env_tex is created with use_mipmaps = false, so lod 0 is the only level there is, and this
	// is called from the multisampling loop in main(), where a gradient instruction would have undefined derivatives.
	vec3 spec_refl_light_lower  = textureLod(specular_env_tex, vec2(refl_map_coords.x, float(map_lower)  * (1.0/8.0) + refl_map_coords.y * (1.0/8.0)), /*lod=*/0.0).xyz;
	vec3 spec_refl_light_higher = textureLod(specular_env_tex, vec2(refl_map_coords.x, float(map_higher) * (1.0/8.0) + refl_map_coords.y * (1.0/8.0)), /*lod=*/0.0).xyz;
	vec3 spec_refl_light = spec_refl_light_lower * (1.0 - map_t) + spec_refl_light_higher * map_t; // spectral radiance * 1.0e-9

	//-------------- sun ---------------------
	highp float d = dot(sundir_ws.xyz, reflected_dir_ws);

	highp float sunscale = 0.15;
	const highp float sun_solid_angle = 0.00006780608; // See SkyModel2Generator::makeSkyEnvMap();
	highp vec3 suncol = sun_spec_rad_times_solid_angle.xyz * (1.0 / sun_solid_angle) * sunscale;

	highp float sun_disc = smoothstep(0.99997, 0.9999892083461507, d);
	spec_refl_light = mix(spec_refl_light, suncol, sun_disc);

	//-------------- clouds ---------------------
	// NOTE: the clouds are evaluated per sample, not once for the pixel centre direction.  getCloudFrac() intersects
	// cloud planes at 1000m and 6000m, and near the horizon that intersection distance becomes enormous, so a tiny
	// change in the reflected direction slides the sample point across the cloud plane by a long way.  Cloud
	// reflections therefore alias at grazing angles just like everything else here, and being higher contrast than
	// the sky gradient they alias more visibly.
#if VOLUMETRIC_CLOUDS
	// Cirrus still comes from the flat layer; the cumulus is reflected from the directional cloud map, which
	// already carries its own lighting and transmittance, so it composites exactly as it does over the sky.
	// Unlike getCloudFrac() this is filtered, so the cloud reflection no longer aliases at grazing angles.
	float cirrus_frac = getCirrusCloudFrac(pos_ws, reflected_dir_ws, time, fbm_tex, cirrus_tex);
	spec_refl_light = mix(spec_refl_light, sun_and_sky_av_spec_rad.xyz, max(0.f, cirrus_frac));

#if WATER_RAYMARCH_CLOUDS
	// Marching the reflected ray gets the clouds actually above this point; the map has no parallax, which on
	// water is visible.  Runs per sub-sample, hence the coarser step than the sky pass uses.  The aerial
	// perspective inside needs distance from the camera: to the water, plus along the reflected ray.
	const float WATER_CLOUD_STEP_SCALE = 3.0;

	// Decorrelate the step phase between sub-samples, so their phase errors average out instead of matching.
	float cloud_pixel_hash = fract(texture(blue_noise_tex, gl_FragCoord.xy * (1.0 / 64.0)).x +
		fract(dot(reflected_dir_ws, vec3(12.9898, 78.233, 37.719)) * 43758.5453));

	vec4 refl_cloud = raymarchClouds(pos_ws, reflected_dir_ws, /*scene dist=*/1.0e9, cloud_pixel_hash, WATER_CLOUD_STEP_SCALE,
		/*aerial dist offset=*/distance(pos_ws, mat_common_campos_ws.xyz), fbm_tex);
#else
	vec4 refl_cloud = sampleCloudEnvMapWithParallax(pos_ws, reflected_dir_ws, mat_common_campos_ws.xyz, cloud_layer_mid_z, cloud_env_tex);
#endif
	spec_refl_light = spec_refl_light * refl_cloud.a + refl_cloud.rgb;
#else
	vec2 cloudfrac_cumulus_edge = getCloudFrac(pos_ws, reflected_dir_ws, time, fbm_tex, cirrus_tex);
	float cloudfrac    = cloudfrac_cumulus_edge.x;
	float cumulus_edge = cloudfrac_cumulus_edge.y;

	vec3 cloudcol = sun_and_sky_av_spec_rad.xyz;
	spec_refl_light = mix(spec_refl_light, cloudcol, max(0.f, cloudfrac));
	vec3 suncloudcol = cloudcol * 2.5;
	float blend = max(0.f, cumulus_edge) * pow(max(0.0, d), 32.0);// smoothstep(0.9, 0.9999892083461507, d);
	spec_refl_light = mix(spec_refl_light, suncloudcol, blend);
#endif

	return spec_refl_light;
}


// Returns the amplitude multiplier for the short wind waves at pos_xy, in [0.5, 1.5].
// Large scale variation of the sea surface in world space, much larger than the wave spectrum's patterns: gusts
// ("cat's paws"), patches of rougher water a few hundred metres across drifting downwind.  Rough water reflects less
// of the bright sky near the horizon, so from a low viewpoint gusts read as dark patches.
float waterGustRoughness(vec2 pos_xy)
{
	vec2 w = WATER_WIND_DIR;

	// Gust patterns travel with the wind, at roughly its speed near the surface.
	vec2 p = pos_xy - w * (WATER_WIND_SPEED * 0.7 * time);

	// Two octaves, ~600 m and ~230 m features, the second slowly morphing.
	float g1 = fbm(p * (1.0 / 620.0), fbm_tex);
	float g2 = fbm(rot(p * (1.0 / 230.0)) + vec2(time * 0.0009, 0.37), fbm_tex);
	float gust = clamp((g1 * 0.62 + g2 * 0.38) * (WATER_GUST_CONTRAST * WATER_GUST_AMOUNT) + 0.5, 0.0, 1.0);

	return mix(0.7, 1.2, gust);
}


#if WATER_DO_SCREENSPACE_REFL_AND_REFR
// Walks the reflected ray through the depth buffer looking for an intersection with the scene.  Returns true if one
// was found, in which case hit_col_out is set to the (already fogged) colour at the intersection.
//
// Split out of main() so that it can be run once per sub-sample of the wave normal - see the multisampling loop in
// main().  Reflections of scene geometry go through here rather than through the environment map, so if this is not
// inside that loop then everything the trace hits gets shaded from a single unperturbed normal, and reflections of
// terrain and buildings come out mirror sharp at any distance.
//
// Reads the fragment's camera space position from the pos_cs varying.
bool traceScreenSpaceRefl(vec3 reflected_dir_ws, out vec3 hit_col_out)
{
	hit_col_out = vec3(0.0);
	bool hit_something = false;

	// First get dir in screen space.
	/*
	suppose we have a point in camera space along some parameterised line:
	p_cs = o_cs + t_1 d_cs

	and a function f that projects a point in camera space onto screen space:
	f(p) = (p_x/-p_z l/w + 1/2, p_y/-p_z l/w w/h + 1/2)

	then the projected point in scren space is
	p_ss = f(p_cs) = f(o_cs + t_1 d_cs)

	and its x coordinate is
	p_ss_x = (o_cs_x + t_1 d_cs_x)/-(o_cs_z + t_1 d_cs_z) l/w

	Solving for t_1:
	t_1 = (o_cs_z (p_ss_x - 1/2)  +  o_cs_x l/w) / (d_cs_z (-p_ss_x + 1/2) - d_cs_x l/w)

	singularity when
	d_cs_z (-p_ss_x + 1/2) - d_cs_x l/w = 0
	*/

	vec2 o_ss = cameraToScreenSpace(pos_cs); // Get current fragment screen space position

	// Get a point some distance along the reflected dir, in world space, and transform to camera space.
	vec3 dir_cs = (frag_view_matrix * vec4(reflected_dir_ws, 0.0)).xyz; // view matrix shouldn't change lengths so don't need to normalise
	vec3 advanced_pos_cs = pos_cs + dir_cs;
	vec2 advanced_p_ss = cameraToScreenSpace(advanced_pos_cs);

	vec2 dir_ss = normalize(advanced_p_ss - o_ss); // Compute normalized dir in screen space

	// Have a minimum intersection depth, to avoid rays intersecting with objects in the foreground (closer to the camera than the fragment), for example avatars.
	float intersection_depth_threshold = -pos_cs.z;

	// Solve for t_1 using x or y coordinates, which ever one changes faster.
	float o_ss_xy, d_ss_xy, l_over_w_factor, o_cs_xy, d_cs_xy;
	if(abs(dir_ss.x) > abs(dir_ss.y))
	{
		o_ss_xy = o_ss.x;
		d_ss_xy = dir_ss.x;
		l_over_w_factor = l_over_w;
		o_cs_xy = pos_cs.x;
		d_cs_xy = dir_cs.x;
	}
	else
	{
		o_ss_xy = o_ss.y;
		d_ss_xy = dir_ss.y;
		l_over_w_factor = l_over_h;
		o_cs_xy = pos_cs.y;
		d_cs_xy = dir_cs.y;
	}

	// Now walk along it
	int MAX_STEPS = 64;
	float step_t = 0.004;
	float prev_t = 0.0;
	float t = -1.0;
	for(int i=1; i<MAX_STEPS; ++i)
	{
		step_t += 0.00008;
		t = float(i) * step_t; // TODO: use += instead of *

		vec2  cur_ss  = o_ss    + dir_ss  * t; // Compute current screen space position
		float p_ss_xy = o_ss_xy + d_ss_xy * t;

		if(p_ss_xy < 0.0 || p_ss_xy > 1.0)
			break; // We walked off the screen
		float t_1 =  (pos_cs.z*(p_ss_xy - 0.5) + o_cs_xy * l_over_w_factor) / (dir_cs.z*(-p_ss_xy + 0.5) - d_cs_xy * l_over_w_factor); // Solve for distance t_1 along camera space ray
		if(t_1 < 0.0)
			t_1 = 100000.0;

		float p_cs_z = pos_cs.z + dir_cs.z * t_1; // Z coordinate of point on camera-space ray that projects onto the current screen space point
		float cur_step_depth = -p_cs_z;

		// Get depth at screen space point
		float cur_depth_buf_depth = getDepthFromDepthTexture(cur_ss.x, cur_ss.y); // Get depth from depth buffer for current step position

		if((cur_step_depth > cur_depth_buf_depth)  && (cur_depth_buf_depth > intersection_depth_threshold)) // if we hit something:
		{
			hit_something = true;
			break;
		}

		prev_t = t;
		intersection_depth_threshold = cur_step_depth * 0.990;//cur_step_depth - 0.1;
	}

	if(hit_something)
	{
		// Binary search to refine hit
		float lower_t = prev_t; // Lower bound of screen-space line interval to search
		float upper_t = t;      // Upper bound

		for(int i=0; i<4; ++i)
		{
			t = (lower_t + upper_t) * 0.5f;
			float p_ss_xy = o_ss_xy + d_ss_xy * t;
			float t_1 =  (pos_cs.z*(p_ss_xy - 0.5) + o_cs_xy * l_over_w_factor) / (dir_cs.z*(-p_ss_xy + 0.5) - d_cs_xy * l_over_w_factor);
			float p_cs_z = pos_cs.z + dir_cs.z * t_1; // Z coordinate of point on camera-space ray that projects onto the current screen space point
			float midpoint_depth = -p_cs_z;
			vec2 cur_ss = o_ss + dir_ss * t;
			float cur_depth_buf_depth = getDepthFromDepthTexture(cur_ss.x, cur_ss.y); // Get depth from depth buffer for current step position
			if(midpoint_depth < cur_depth_buf_depth)
				lower_t = t; // Intersection lies in upper half of interval, update interval to be the upper half of previous interval.
			else
				upper_t = t; // Intersection lies in lower half of interval
		}

		// Take the final point as the midpoint (in screen space) of the interval in which the intersection lies
		t = (lower_t + upper_t) * 0.5f;
		vec2 cur_ss = o_ss + dir_ss * t;
		hit_col_out = textureLod(main_colour_texture, cur_ss, /*lod=*/0.0).xyz;
	}

	return hit_something;
}


// Returns the distance along the refracted ray, from the water surface, of the point on the ray with camera space depth 'depth'.
// Camera space depth is linear along the ray.
float refrRayDistForDepth(float depth, float start_depth, float end_depth, float ray_len, float s)
{
	float d_depth = end_depth - start_depth;
	return (abs(d_depth) > 1.0e-5) ? (ray_len * (depth - start_depth) / d_depth) : (ray_len * s); // If the ray is parallel to the image plane, screen space is linear in distance along the ray.
}


// Walks the refracted ray through the depth buffer, looking for where it hits the scene under the water.  Only perspective cameras are supported.
// Returns true if a hit was found.  hit_ss_out is set to the screen space position of the hit (or of the end of the traced ray segment if there was no hit),
// and hit_pos_ws_out to the corresponding world space position.
//
// Marches in screen space, over the projection of the ray segment from the water surface to waterMaxVisibleDist() along the ray.  The number of steps
// depends on the projected length of the segment in pixels, so distant water, where the segment covers only a few pixels, takes only a few steps.
// Steps are spaced quadratically, so they are finest near the water surface, where the water is shallow and the hit position matters most.
// The ray depth at each step is computed with perspective-correct interpolation.
bool traceScreenSpaceRefr(vec3 refracted_dir_ws, out vec2 hit_ss_out, out vec3 hit_pos_ws_out)
{
	vec3 dir_cs = (frag_view_matrix * vec4(refracted_dir_ws, 0.0)).xyz; // view matrix shouldn't change lengths so don't need to normalise

	// Clip the ray segment against the near plane, in case it heads back towards the camera.
	float ray_len = waterMaxVisibleDist(); // Past this the water attenuates the scene to nothing, so the ray is not traced further.
	vec3 end_cs = pos_cs + dir_cs * ray_len;
	float min_depth = near_clip_dist * 1.01;
	if(-end_cs.z < min_depth)
	{
		ray_len = max(0.0, (-min_depth - pos_cs.z) / dir_cs.z); // Solve pos_cs.z + dir_cs.z * t = -min_depth for t.
		end_cs = pos_cs + dir_cs * ray_len;
	}

	vec2 start_ss = cameraToScreenSpace(pos_cs);
	vec2 end_ss   = cameraToScreenSpace(end_cs);

	float start_depth = -pos_cs.z;
	float end_depth   = -end_cs.z;
	float recip_start_depth = 1.0 / start_depth;
	float recip_end_depth   = 1.0 / end_depth;

	float len_px = length((end_ss - start_ss) * vec2(textureSize(main_depth_texture, 0))); // Length of the projected segment in pixels
	int num_steps = clamp(int(ceil(2.0 * sqrt(len_px))), 1, 32); // With the quadratic spacing, the first step is < 1/4 pixel and the last step is ~ sqrt(len_px) pixels.
	float recip_num_steps = 1.0 / float(num_steps);

	float prev_s = 0.0; // Fraction along the screen space segment of the previous step
	float prev_ray_depth = start_depth;
	for(int i=1; i<=num_steps; ++i)
	{
		float s = square(float(i) * recip_num_steps); // Fraction along the screen space segment
		vec2 cur_ss = mix(start_ss, end_ss, s);
		float ray_depth = 1.0 / mix(recip_start_depth, recip_end_depth, s); // Camera space depth of the ray at this screen space point
		float buf_depth = getDepthFromDepthTexture(cur_ss.x, cur_ss.y);

		if(ray_depth > buf_depth) // If the ray has gone behind the depth buffer surface:
		{
			float hit_s;
			float hit_depth;
			if(buf_depth < prev_ray_depth)
			{
				// The surface was already in front of the ray at the previous step, so rather than hitting the surface, the ray has gone behind an
				// object in the foreground.  Use the previous step position.
				hit_s = prev_s;
				hit_depth = prev_ray_depth;
			}
			else
			{
				// Binary search to refine hit
				float lower_s = prev_s;
				float upper_s = s;
				for(int z=0; z<4; ++z)
				{
					float mid_s = (lower_s + upper_s) * 0.5;
					vec2 mid_ss = mix(start_ss, end_ss, mid_s);
					float mid_ray_depth = 1.0 / mix(recip_start_depth, recip_end_depth, mid_s);
					if(mid_ray_depth < getDepthFromDepthTexture(mid_ss.x, mid_ss.y))
						lower_s = mid_s; // Intersection lies in upper half of interval
					else
						upper_s = mid_s; // Intersection lies in lower half of interval
				}
				hit_s = (lower_s + upper_s) * 0.5;
				hit_depth = 1.0 / mix(recip_start_depth, recip_end_depth, hit_s);
			}

			hit_ss_out = mix(start_ss, end_ss, hit_s);
			hit_pos_ws_out = pos_ws + refracted_dir_ws * refrRayDistForDepth(hit_depth, start_depth, end_depth, ray_len, hit_s);
			return true;
		}

		prev_s = s;
		prev_ray_depth = ray_depth;
	}

	hit_ss_out = end_ss;
	hit_pos_ws_out = pos_ws + refracted_dir_ws * ray_len;
	return false;
}

#endif // end if WATER_DO_SCREENSPACE_REFL_AND_REFR


void main()
{
	vec2 use_texture_coords = vec2(0, 0);

	//vec3 frag_to_cam = normalize(-pos_cs);

	//vec3 sunrefl_h = normalize(frag_to_cam + sundir_cs.xyz);
	//float sunrefl_h_cos_theta = abs(dot(sunrefl_h, unit_normal_cs));
	float roughness = 0.01;
	//float fresnel_scale = 1.0;
	//float sun_specular = trowbridgeReitzPDF(sunrefl_h_cos_theta, max(1.0e-8f, alpha2ForRoughness(roughness))) * 
	//	fresnel_scale * fresnellApprox(sunrefl_h_cos_theta, ior);


	// waves
	vec3 unit_normal_ws = normalize(normal_ws);

	float deriv = length(dFdx(pos_ws));
	float sin_window = 1.0 - smoothstep(0.0, 0.04, deriv);

	float fbm_window = 1.0 - smoothstep(0.0, 0.2, deriv);

	// Work out the world space width of this pixel's footprint on the water surface.
	// NOTE: both derivatives are needed.  Near the horizon the dFdy footprint is orders of magnitude larger than the
	// dFdx one, so using dFdx alone (as `deriv` above does) drastically underestimates the footprint exactly where the
	// worst aliasing is.  Taking the max over-blurs across the view direction, since the true footprint is very
	// anisotropic at grazing angles, but is conservative.
	highp vec2 dpos_dx = dFdx(pos_ws.xy);
	highp vec2 dpos_dy = dFdy(pos_ws.xy);
	highp float footprint_w = max(length(dpos_dx), length(dpos_dy));

	// A wave component of wavenumber k has wavelength 2pi/k, and this pixel can only resolve it if that wavelength is
	// more than about twice the footprint width, e.g. if k < pi / footprint_w.
	highp float k_nyquist = PI / max(footprint_w, 1.0e-5);

	// The water mesh isn't displaced, so sum everything this pixel can resolve.
	float k_geom = 0.0;

	// Gusts scale the short wind waves.
	float short_wave_scale = waterGustRoughness(pos_ws.xy);
	float total_slope_var = waterTotalSlopeVar(short_wave_scale);

	// Sum the components this pixel can resolve.  This happens once, no matter how many samples are taken below.
	// The components above k_nyquist are deliberately not summed.  They are not dropped either: resolved_slope_var
	// comes back as the part of TOTAL_SLOPE_VAR that the geometry and this sum between them account for, so that the
	// sub-samples below can put the remainder back stochastically, one Gaussian draw per sub-sample rather than more
	// sin() calls.  That works because those components are, by definition, at effectively uncorrelated phase from
	// one sub-pixel position to the next, so their sum over the footprint is Gaussian by the central limit theorem.
	vec2 wave_slope;
	float resolved_slope_var;
	waterWaveSum(pos_ws.xy, time, /*k_lowpass=*/k_nyquist, /*k_highpass=*/k_geom, short_wave_scale, wave_slope, resolved_slope_var);
	unit_normal_ws -= vec3(wave_slope, 0.0);

	// Per-axis slope variance of everything the sum above left out.  The sub-samples below put this back stochastically.
	float unresolved_slope_var = max(0.0, total_slope_var - resolved_slope_var);


	//unit_normal_ws.y += (fbmMix(pos_ws.xy * 0.1 + vec2(0, -time * 0.1), fbm_tex) * 0.04 + sin(dot(pos_ws.xy, vec2(0.6, 0.3)) * 10.0 + time * 2.0) * 0.003 + sin(pos_ws.y * 20.0 + -time * 2.0) * 0.04) * sin_window;
	//unit_normal_ws.x += sin(dot(pos_ws.xy, vec2(0.2, 0.3)) * 10.0 + time * 2.0) * 0.003 + sin(pos_ws.y * 10.0 + -time * 2.0) * 0.002;

	//unit_normal_ws.x += (fbmMix(pos_ws.xy * 0.1, fbm_tex) * 0.01 + fbmMix(pos_ws.xy * 0.01, fbm_tex) * 0.01) * fbm_window;

//	unit_normal_ws = normalize(unit_normal_ws);
	
	if(dot(unit_normal_ws, cam_to_pos_ws) > 0.0)
		unit_normal_ws = -unit_normal_ws;

	// Decide how many sub-samples to take of the unresolved part of the spectrum.  Where the pixel resolves the whole
	// spectrum there is nothing left to sample and this stays at 1, so water close to the camera behaves and costs
	// exactly as it did before.  The count is capped because at the horizon the footprint is effectively unbounded and
	// no practical number of samples fully resolves it: past that point extra samples only cut the residual noise by
	// sqrt(N).
	// NOTE: each sample now runs its own screen space ray march.  Raise it for less noise, lower it for speed. 
	const int MAX_WATER_SAMPLES = 4;

	// How many times to redraw a facet whose reflection points below the horizon before giving up on it.  At
	// grazing incidence a good fraction of the distribution is masked, so a couple of retries are common.
	const int MAX_REFL_RESAMPLES = 4;
	float unresolved_frac = unresolved_slope_var / total_slope_var; // In [0, 1]
	int num_samples = 1 + int(float(MAX_WATER_SAMPLES - 1) * smoothstep(0.0, 0.6, unresolved_frac) + 0.5);

	// Decorrelate the sample sequence between neighbouring pixels, so that what noise remains looks like noise rather
	// than a moire pattern banding across the water.
	float water_sample_seed = texture(blue_noise_tex, gl_FragCoord.xy * (1.0 / 64.0)).x;

	highp vec3 unit_cam_to_pos_ws = normalize(cam_to_pos_ws);

	//ivec2 tex_res = textureSize(main_colour_texture, 0);
	//float width_over_height = float(tex_res.x) / float(tex_res.y);

	vec3 col = vec3(0.0); // spectral radiance * 1.0e-9
	float spec_refl_fresnel = 0.0; // Fresnel reflactance
	bool hit_point_under_water = false;

	if(mat_common_campos_ws.z < water_level_z) // If the camera is under the water (TEMP: assuming water is flat horizontal plane)
	{
		vec3 I = unit_cam_to_pos_ws;
		vec3 N = unit_normal_ws;
		float eta = 1.3;
		float k = 1.0 - eta * eta * (1.0 - square(dot(N, I)));
		if(k < 0.0)
		{
			// Total internal reflection

#if WATER_DO_SCREENSPACE_REFL_AND_REFR
			// image coordinates of this fragment
			float px = pos_cs.x / -pos_cs.z * l_over_w + 0.5;
			float py = pos_cs.y / -pos_cs.z * l_over_h + 0.5;

			float water_dist = -pos_cs.z;
			float ground_dist = getDepthFromDepthTexture(px, py); // Get depth from depth buffer.

			vec3 reflected_dir_ws = I - N * (2.0 * dot(N, I));

			// Step through water, projecting back onto depth buffer, and looking for an intersection with the world surface, as defined by the depth buffer.
			int MAX_STEPS = 64;
			float step_d = 0.01; // Start with a small step distance, increase it slightly each step.
			float cur_d = step_d;

			float refracted_px = px; // Tex coords of point where refracted ray hits ground, starting at water surface
			float refracted_py = py;
			float prev_penetration_depth = water_dist - ground_dist;
			vec3 refracted_hitpos_ws = pos_ws; // World space position where refracted ray hits ground, starting at water surface
			bool hit_ground = false;
			for(int i=0; i<MAX_STEPS; ++i)
			{
				vec3 cur_pos_ws = pos_ws + reflected_dir_ws * cur_d; // Current step position = fragment position + refraction vector * dist along refraction vector

				// Transform current step position into cam space.
				vec3 projected_cur_pos_cs = (frag_view_matrix * vec4(cur_pos_ws, 1.0)).xyz;

				// get depth texture coords for the current step position
				float cur_px = projected_cur_pos_cs.x / -projected_cur_pos_cs.z * l_over_w + 0.5;
				float cur_py = projected_cur_pos_cs.y / -projected_cur_pos_cs.z * l_over_h + 0.5;

				float cur_depth = -projected_cur_pos_cs.z;

				float cur_depth_buf_depth = getDepthFromDepthTexture(cur_px, cur_py); // Get depth from depth buffer for current step position

				float penetration_depth = cur_depth - cur_depth_buf_depth;

				if(penetration_depth > 0.0) // We have hit something
				{
					// If the ray penetrated the surface too far, then it indicates we are 'wrapping around' an object in the foreground.  So stop tracing and use the previous position.
					if(penetration_depth > step_d * 5.0)
					{}
					else
					{
						// Solve for approximate distance along ray where we intersect surface.
						float frac = -prev_penetration_depth / (penetration_depth - prev_penetration_depth); // frac = -prev_penetration_depth / (-prev_penetration_depth + penetration_depth);
						float prev_d = cur_d - step_d;
						float intersect_d = mix(prev_d, cur_d, frac);

						cur_pos_ws = pos_ws + reflected_dir_ws * intersect_d; // Current step position = fragment position + refraction vector * dist along refraction vecgor

						// Transform current step position into cam space.
						projected_cur_pos_cs = (frag_view_matrix * vec4(cur_pos_ws, 1.0)).xyz;

						// get depth texture coords for the current step position
						refracted_px = projected_cur_pos_cs.x / -projected_cur_pos_cs.z * l_over_w + 0.5;
						refracted_py = projected_cur_pos_cs.y / -projected_cur_pos_cs.z * l_over_h + 0.5;
						refracted_hitpos_ws = cur_pos_ws;
					}

					hit_ground = true;
					break;
				}

				refracted_px = cur_px;
				refracted_py = cur_py;
				refracted_hitpos_ws = cur_pos_ws;

				step_d += 0.015; // NOTE: increment step_d first, before adding to cur_d, as need to know the cur_d that was last added to step_d when solving for this position above.
				cur_d += step_d;
				prev_penetration_depth = penetration_depth;
			}

			float use_ground_cam_depth = getDepthFromDepthTexture(refracted_px, refracted_py);
			
			// Distance from water surface to ground, along the refracted ray path.  Used for optical depth computation for water colour etc.
			float final_refracted_water_ground_d = hit_ground ? distance(refracted_hitpos_ws, pos_ws) : 1.0e10;

			// For the TIR case, the path length is from the camera to the water surface, then from the water
			// surface to the seafloor.
			// NOTE: using this for colourForUnderwaterPoint is actually incorrect since the colour buffer already has water extinction.
			float cam_to_ground_hit_dist = length(pos_cs) + final_refracted_water_ground_d;

			// Distance from water surface to ground, along the sun direction.  Used for computing the caustic effect envelope.
			float water_to_ground_sun_d = hit_ground ? ((pos_ws.z - refracted_hitpos_ws.z) / sundir_ws.z) : 1.0e10;

			//vec3 src_col = texture(main_colour_texture, vec2(refracted_px, refracted_py)).xyz * (1.0 / 0.000000003); // Get colour value at refracted ground position, undo tonemapping.
			//col = src_col;

			// In-scattering along the camera to water surface segment, then along the reflected segment down to the ground.
			float cam_to_surface_dist = length(pos_cs);
			float cam_depth = water_level_z - mat_common_campos_ws.z;
			float cam_seg_sun_vis     = waterInscatterSunVisFraction(mat_common_campos_ws.xyz, cam_depth, I, cam_to_surface_dist, water_sample_seed);
			float reflected_seg_sun_vis = waterInscatterSunVisFraction(pos_ws, /*start_depth=*/0.0, reflected_dir_ws, final_refracted_water_ground_d, water_sample_seed);
			vec3 inscattering = waterInscatteredRadiance(cam_depth, I, cam_to_surface_dist,
					sundir_ws.xyz, sun_spec_rad_times_solid_angle.xyz, sky_av_spec_rad.xyz, cam_seg_sun_vis) +
				exp(water_sigma_t.xyz * -cam_to_surface_dist) * waterInscatteredRadiance(/*start_depth=*/0.0, reflected_dir_ws, final_refracted_water_ground_d,
					sundir_ws.xyz, sun_spec_rad_times_solid_angle.xyz, sky_av_spec_rad.xyz, reflected_seg_sun_vis);

			col = colourForUnderwaterPoint(refracted_hitpos_ws, refracted_px, refracted_py, cam_to_ground_hit_dist, water_to_ground_sun_d, inscattering);
#else // else if !WATER_DO_SCREENSPACE_REFL_AND_REFR:
			// No main colour and depth copies to trace against, so use the same constant underwater colour as the above-water case.
			col = vec3(0.004, 0.015, 0.03);
#endif
		}
		else // else if not totally internally reflected:
		{
			vec3 refracted_dir_ws = eta * I - (eta * dot(N, I) + sqrt(k)) * N;

			vec3 refracted_dir_cs =  (frag_view_matrix * vec4(refracted_dir_ws, 0.0)).xyz;

			float px = refracted_dir_cs.x / -refracted_dir_cs.z * l_over_w + 0.5;
			float py = refracted_dir_cs.y / -refracted_dir_cs.z * l_over_h + 0.5;

#if WATER_DO_SCREENSPACE_REFL_AND_REFR
			vec3 src_col = textureLod(main_colour_texture, vec2(px, py), /*lod=*/0.0).xyz; // Get colour value at refracted ground position.
#else
			vec3 src_col = envReflectedRadiance(refracted_dir_ws, roughness); // No main colour copy to read, so just see the sky through the surface.
#endif

			col = src_col;
		}

	}
	else // Else if cam is above water surface:
	{
		// Reflect cam-to-fragment vector in ws normal
		float unit_cam_to_pos_ws_dot_normal_ws = dot(unit_normal_ws, unit_cam_to_pos_ws);

		// TODO: reflected_dir_ws only used for aurora now, move into that scope.
		vec3 reflected_dir_ws = unit_cam_to_pos_ws - unit_normal_ws * (2.0 * unit_cam_to_pos_ws_dot_normal_ws);

		if(reflected_dir_ws.z < 0.0)
			reflected_dir_ws.z = 0.05;


		vec3 refracted_dir_ws = refract(unit_cam_to_pos_ws, unit_normal_ws, 1.0 / 1.33);

		// Vectors on plane orthogonal to incident direction
		vec3 right_ws = normalize(cross(unit_cam_to_pos_ws, vec3(0,0,1)));
		vec3 up_ws = cross(right_ws, unit_cam_to_pos_ws);

		refracted_dir_ws = normalize(refracted_dir_ws - up_ws * dot(refracted_dir_ws, up_ws)); // Remove up/down component of refraction in plane orthogonal to incident direction


		//========================= Multisampled reflection =============================
		// Take several sub-samples of the reflection, each with its own perturbed normal, and average the radiance.
		vec3 env_refl_sum = vec3(0.0);   // Sum of fresnel * env map radiance over the samples that missed.
		vec3 ssr_refl_sum = vec3(0.0);   // Sum of fresnel * scene colour over the samples that hit.  Already fogged.
		float env_fresnel_sum = 0.0;     // Sum of fresnel over the samples that missed.  Needed by the cloud and aurora terms below.
		float num_env_samples = 0.0;     // Number of samples that missed.
		float fresnel_sum = 0.0;         // Sum of fresnel over all samples.  Only used for the transmitted (underwater) part.

		for(int s=0; s<num_samples; ++s)
		{
			// Stratified in u1 so the samples cover the distribution evenly, offset per pixel to decorrelate
			// neighbours.  The golden ratio increment for u2 keeps the angles well spread for any sample count.
			float u1 = (float(s) + water_sample_seed) * (1.0 / float(num_samples));
			float u2 = fract(water_sample_seed + float(s) * 0.61803399);

			// Put back the wave components this pixel could not resolve, as a random slope drawn from their
			// distribution.  Where nothing was filtered out - water close to the camera - unresolved_slope_var is zero
			// and this leaves the normal untouched, so the near field behaves exactly as it did before.
			vec3 sample_normal_ws = perturbNormalBySlope(unit_normal_ws, unresolved_slope_var, u1, u2);

			float sample_n_dot_v = dot(sample_normal_ws, unit_cam_to_pos_ws);

			// A back-facing facet can't be the one we are looking at, so draw another rather than keeping it.
			// (Kept, it gets cos = 0 from the max() below, i.e. the brightest Fresnel there is.)
			for(int attempt = 0; (attempt < MAX_REFL_RESAMPLES) && (sample_n_dot_v > 0.0); ++attempt)
			{
				u1 = fract(u1 + 0.61803399); // The stratification above is spent; irrational steps keep the retries spread.
				u2 = fract(u2 + 0.75487766);

				sample_normal_ws = perturbNormalBySlope(unit_normal_ws, unresolved_slope_var, u1, u2);
				sample_n_dot_v = dot(sample_normal_ws, unit_cam_to_pos_ws);
			}

			if(sample_n_dot_v > 0.0) // Every attempt was back-facing: fall back to the unperturbed normal.
			{
				sample_normal_ws = unit_normal_ws;
				sample_n_dot_v = dot(sample_normal_ws, unit_cam_to_pos_ws);
			}

			vec3 sample_refl_dir_ws = unit_cam_to_pos_ws - sample_normal_ws * (2.0 * sample_n_dot_v);

			// A reflection below the horizon immediately re-hits the water, at 80-89 degrees incidence where it
			// is a near-mirror.  Treat it as a specular skip off a locally horizontal neighbouring facet, which
			// reflects the ray to -z with incidence cosine |z|.
			float sample_skip_refl = 1.0;
			if(sample_refl_dir_ws.z < 0.0)
			{
				sample_skip_refl = dielectricFresnelReflForIOR1_333(-sample_refl_dir_ws.z);
				sample_refl_dir_ws.z = -sample_refl_dir_ws.z;
			}

			float sample_fresnel = dielectricFresnelReflForIOR1_333(max(0.0, -sample_n_dot_v));
			fresnel_sum += sample_fresnel;

			bool sample_hit = false;
			vec3 sample_hit_col = vec3(0.0);
#if WATER_DO_SCREENSPACE_REFL_AND_REFR
			sample_hit = traceScreenSpaceRefl(sample_refl_dir_ws, sample_hit_col);
#endif
			if(sample_hit)
				ssr_refl_sum += sample_hit_col * sample_fresnel * sample_skip_refl;
			else
			{
				env_refl_sum += envReflectedRadiance(sample_refl_dir_ws, roughness) * sample_fresnel * sample_skip_refl;
				env_fresnel_sum += sample_fresnel;
				num_env_samples += 1.0;
			}
		}

		float inv_num_samples = 1.0 / float(num_samples);

		vec3 spec_refl_light_already_fogged = ssr_refl_sum * inv_num_samples; // Already Fresnel weighted, see above.

		spec_refl_fresnel = fresnel_sum * inv_num_samples;

		vec3 spec_refl_light = env_refl_sum * inv_num_samples;               // (1/N) * sum of fresnel * env radiance.

		//========================= Add aurora ============================
		if(num_env_samples > 0.0)
		{
			float env_fresnel_frac = env_fresnel_sum * inv_num_samples;     // (1/N) * sum of fresnel.

			// NOTE: spec_refl_light is Fresnel weighted, but the aurora radiance added below is not, so it has to be
			// scaled by env_fresnel_frac to be combined with it.

			// NOTE: the aurora below is single sampled, using the pixel centre reflected direction.
			// It is expensive enough to skip multisampling it.

#if DRAW_AURORA
			// NOTE: code duplicated in env_frag_shader
			const float MAX_AURORA_SUNDIR_Z = 0.1;
			if(sundir_ws.z < MAX_AURORA_SUNDIR_Z)
			{
				float aurora_factor = 1.0 - smoothstep(0.0, MAX_AURORA_SUNDIR_Z, sundir_ws.z);

				vec3 dir_ws = reflected_dir_ws;
				vec3 env_campos_ws = pos_ws;

				float min_aurora_z = 1000.0;
				float max_aurora_z = 8000.0;
				float aurora_start_ray_t = rayPlaneIntersect(env_campos_ws, dir_ws, min_aurora_z);
				float aurora_end_ray_t = rayPlaneIntersect(env_campos_ws, dir_ws, max_aurora_z);

				int num_steps = 32;
				float t_step = min(600.0, (aurora_end_ray_t - aurora_start_ray_t) / float(num_steps));
				float pixel_hash = texture(blue_noise_tex, gl_FragCoord.xy * (1.0 / 64.f)).x;
				float t_offset = pixel_hash * t_step;

				vec3 aurora_up = normalize(vec3(0.3, 0.0, 1.0));
				vec3 aurora_forw = normalize(cross(aurora_up, vec3(0,0,1))); // vector along aurora surface
				vec3 aurora_right = cross(aurora_up, aurora_forw);

				vec4 green_col = vec4(0, pow(0.79, 2.2), pow(0.47, 2.2), 0);
				vec4 blue_col  = vec4(0, pow(0.1, 2.2),  pow(0.6, 2.2), 0);

				for(int i=0; i<num_steps; ++i)
				{
					float ray_t = aurora_start_ray_t + t_offset + t_step * float(i);
					vec3 p = env_campos_ws + dir_ws * ray_t;

					vec3 p_as = vec3(500.0 + dot(p, aurora_right), dot(p, aurora_forw), dot(p, aurora_up));

					vec2 st = p_as.xy * 0.0001;
					if(st.x > -1.0 && st.x <= 1.0 && st.y >= -1.0 && st.y <= 1.0)
					{
						vec4 aurora_val = textureLod(aurora_tex, st, /*lod=*/0.0); // aurora_tex has no mipmaps, and this is inside a loop, so sample with an explicit lod.

						float aurora_start_z = 1000.0 + aurora_val.y * 1000.0;
						if(p_as.z >= aurora_start_z)
						{
							// Smoothly start aurora above aurora_start_z
							float z_factor = smoothstep(aurora_start_z, aurora_start_z + 600.0, p_as.z);
				
							// Smoothly decrease intensity as z increases
							float z_ramp_intensity_factor = exp(-(p_as.z - 1200.0) * 0.001);
							float high_freq_intensity_factor = 1.0 + 3.0 * z_ramp_intensity_factor * (aurora_val.y - 0.5);//(1.0 + aurora_val.y * 2.0 * ramp_intensity_factor*ramp_intensity_factor);
							//float ramp_intensity_factor = max(0.0, 1000 / (p_as.z - 1100) - p_as.z * 0.001);
				
							vec4 col_for_height = mix(green_col, blue_col, min(1.0, (p_as.z - aurora_start_z) * (1.0 / 2000.0)));
				
							spec_refl_light += (0.001 * t_step * col_for_height * aurora_val.r * z_ramp_intensity_factor * high_freq_intensity_factor * z_factor).xyz * aurora_factor * env_fresnel_frac;
						}
					}
				}
			}
#endif
		}


		//vec4 transmission_col = vec4(0.05, 0.2, 0.7, 1.0); //  MAT_UNIFORM.diffuse_colour;

		//float sun_vis_factor = 1.0f;//TODO: use shadow mapping to compute this.
		//vec3 sun_light = vec3(1662102582.6479533,1499657101.1924045,1314152016.0871031) * sun_vis_factor; // Sun spectral radiance multiplied by solid angle, see SkyModel2Generator::makeSkyEnvMap().

		//vec4 col = transmission_col*80000000 + spec_refl_light * spec_refl_fresnel + sun_light * sun_specular;
		//spec_refl_light += sun_light * sun_specular;

#if WATER_DO_SCREENSPACE_REFL_AND_REFR

		float px, py; // image coordinates of this fragment
		float ground_dist;
		if(camera_type == CameraType_Perspective)
		{
			px = pos_cs.x / -pos_cs.z * l_over_w + 0.5;
			py = pos_cs.y / -pos_cs.z * l_over_h + 0.5;
			ground_dist = getDepthFromDepthTexture(px, py); // Get depth from depth buffer.
		}
		else // else if camera_type == CameraType_Orthographic || camera_type == CameraType_DiagonalOrthographic:
		{
			px = pos_cs.x * l_over_w + 0.5; // l is just set to 1 for ortho camera, so l_over_w = 1/w
			py = pos_cs.y * l_over_h + 0.5;
			ground_dist = getDepthFromDepthTextureOrthographic(px, py); // Get depth from depth buffer.
		}
		

		float water_dist = -pos_cs.z;
		float depth = max(0.0, ground_dist - water_dist);


	

		// Trace the refracted ray through the depth buffer, to find where it hits the ground (or other scene geometry) under the water.
		float refracted_px = px; // Tex coords of point where refracted ray hits ground
		float refracted_py = py;
		vec3 refracted_hitpos_ws = pos_ws; // World space position where refracted ray hits ground
		bool hit_ground = false;
		if(camera_type == CameraType_Perspective) // For orthographic cameras, the values computed here are overridden below.
		{
			vec2 refracted_hit_ss;
			hit_ground = traceScreenSpaceRefr(refracted_dir_ws, refracted_hit_ss, refracted_hitpos_ws);
			refracted_px = refracted_hit_ss.x;
			refracted_py = refracted_hit_ss.y;
		}

		float final_ground_dist = ground_dist; // getDepthFromDepthTe xture(refracted_px, refracted_py); // Get depth from depth buffer.
	
		//float depth = max(0.0, final_ground_dist - water_dist); // Depth from water surface to ground, used for optical depth computation for water colour etc.
		//float final_water_ground_d = max(0.0, (pos_ws.z - refracted_hitpos_ws.z) * 1.3); // max(0.0, final_ground_dist - water_dist);
		// The correct value would be cur_d, but that suffers from artifacts when we stop tracing due to wrapping around objects.  So use this value instead.

		//vec3 unrefracted_ground_pos_ws = /*pos_ws + */unit_cam_to_pos_ws * ground_dist;
	

		float use_ground_cam_depth = getDepthFromDepthTexture(refracted_px, refracted_py);

		//float final_refracted_water_ground_d = max(0.0, pos_ws.z - unrefracted_ground_pos_ws.z);
	
		// Distance from water surface to ground, along the refracted ray path.  Used for optical depth computation for water colour etc.
		float final_refracted_water_ground_d = hit_ground ? max(0.0, use_ground_cam_depth - water_dist) : 1.0e10;

		//float final_water_ground_d = use_depth * abs(unit_cam_to_pos_ws.z); 
	
		// Distance from water surface to ground, along the sun direction.  Used for computing the caustic effect envelope.
		float water_to_ground_sun_d = hit_ground ? ((pos_ws.z - refracted_hitpos_ws.z) / sundir_ws.z) : 1.0e10;




	//	vec3 extinction = vec3(1.0, 0.10, 0.1) * 2;
	//	vec3 scattering = vec3(0.4, 0.4, 0.1);
	//
	//	vec3 src_col = texture2D(main_colour_texture, vec2(refracted_px, refracted_py)).xyz * (1.0 / 0.000000003); // Get colour value at refracted ground position, undo tonemapping.
	//
	//	vec3 src_normal_encoded = texture2D(main_normal_texture, vec2(refracted_px, refracted_py)).xyz; // Encoded as a RGB8 texture (converted to floating point)
	//	vec3 src_normal_ws = oct_to_float32x3(unorm8x3_to_snorm12x2(src_normal_encoded)); // Read normal from normal texture
	//
	//	//--------------- Apply caustic texture ---------------
	//	// Caustics are projected onto a plane normal to the direction to the sun.
	//	vec3 sun_right = normalize(cross(sundir_ws.xyz, vec3(0,0,1)));
	//	vec3 sun_up = cross(sundir_ws.xyz, sun_right);
	//	vec2 hitpos_sunbasis = vec2(dot(refracted_hitpos_ws, sun_right), dot(refracted_hitpos_ws, sun_up));
	//
	//	float sun_lambert_factor = max(0.0, dot(src_normal_ws, sundir_ws.xyz));
	//
	//	float caustic_depth_factor = 0.03 + 0.9 * (smoothstep(0.1, 2.0, water_to_ground_sun_d) - 0.8 *smoothstep(2.0, 8.0, water_to_ground_sun_d)); // Caustics should not be visible just under the surface.
	//	float caustic_frac = fract(time * 24.0); // Get fraction through frame, assuming 24 fps.
	//	float scale_factor = 1.0; // Controls width of caustic pattern in world space.
	//	// Interpolate between caustic animation frames
	//	vec3 caustic_val = mix(texture2D(caustic_tex_a, hitpos_sunbasis * scale_factor),  texture2D(caustic_tex_b, hitpos_sunbasis * scale_factor), caustic_frac).xyz;
	//
	//	// Since the caustic is focused light, we should dim the src texture slightly between the focused caustic light areas.
	//	src_col *= mix(vec3(1.0), vec3(0.3, 0.5, 0.7) + vec3(3.0, 1.0, 0.8) * caustic_val * 7.0, caustic_depth_factor * sun_lambert_factor);
	//
	//	vec3 inscatter_radiance_sigma_s_over_sigma_t = vec3(1000000.0, 10000000.0, 30000000.0);
	//	vec3 exp_optical_depth = exp(extinction * -final_refracted_water_ground_d);
	//	vec3 inscattering = inscatter_radiance_sigma_s_over_sigma_t * (vec3(1.0) - exp_optical_depth);
	//
	//	vec3 attentuated_col = src_col * exp_optical_depth;
	//
	//	col = //attentuated_col + inscattering;
	//		(attentuated_col + inscattering) * (1.0 - spec_refl_fresnel) +
	//		spec_refl_light                  * spec_refl_fresnel;

		// Handle water depth calculations (in hacky way) for ortho camera types.
		if(camera_type == CameraType_Orthographic || camera_type == CameraType_DiagonalOrthographic)
		{
			final_refracted_water_ground_d = depth;
			water_to_ground_sun_d = depth;
			refracted_px = px;
			refracted_py = py;
		}


		float inscatter_sun_vis = waterInscatterSunVisFraction(pos_ws, /*start_depth=*/0.0, refracted_dir_ws, final_refracted_water_ground_d, water_sample_seed);
		vec3 inscattering = waterInscatteredRadiance(/*start_depth=*/0.0, refracted_dir_ws, final_refracted_water_ground_d,
			sundir_ws.xyz, sun_spec_rad_times_solid_angle.xyz, sky_av_spec_rad.xyz, inscatter_sun_vis);
		vec3 underwater_col = colourForUnderwaterPoint(refracted_hitpos_ws, refracted_px, refracted_py, final_refracted_water_ground_d, water_to_ground_sun_d, inscattering);
#else // else if !WATER_DO_SCREENSPACE_REFL_AND_REFR:
		vec3 underwater_col = vec3(0.004, 0.015, 0.03);
#endif

		col = underwater_col * (1.0 - spec_refl_fresnel) +
			spec_refl_light;

#if DEPTH_FOG
		// Blend with background/fog colour
		highp float dist_ = max(0.0, -pos_cs.z); // Max with 0 avoids bright artifacts on horizon.
		vec3 transmission = exp(air_scattering_coeffs.xyz * -dist_);

		col.xyz *= transmission;
		col.xyz += sun_and_sky_av_spec_rad.xyz * (1.0 - transmission);
#endif
		col += spec_refl_light_already_fogged; // Already Fresnel weighted per sample, see the multisampling loop above.


	} // End if cam is above water surface

	//TEMP
	//vec2 o_ss = cameraToScreenSpace(pos_cs); // Get current fragment screen space position
	//col = vec3(getDepthFromDepthTexture(o_ss.x, o_ss.y)) * 0.001;

#if DO_POST_PROCESSING
	colour_out = vec4(col, 1.f);
#else
	colour_out = vec4(toneMapToNonLinear(col.xyz), 1.0);
#endif

	normal_out = snorm12x2_to_unorm8x3(float32x3_to_oct(unit_normal_ws));
}
