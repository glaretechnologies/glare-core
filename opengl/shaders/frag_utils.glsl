// Common code used in various shaders


const highp float PI       = 3.1415926535897932384626433832795;
const highp float RECIP_PI = 0.31830988618379067153776752674503;
const highp float PI_2     = 1.5707963267948966192313216916398;


// From SRGBUtils::fastApproxLinearSRGBToNonLinearSRGB().
vec3 fastApproxLinearSRGBToNonLinearSRGB(vec3 c)
{
	vec3 sqrt_c = sqrt(c);
	vec3 nonlinear = c*(c*0.0404024488f + vec3(-0.19754737849999998f)) + 
		sqrt_c*1.0486722787999998f + sqrt(sqrt_c)*0.1634726509f - vec3(0.055f);

	vec3 linear = c * 12.92f;

	return mix(nonlinear, linear, lessThanEqual(c, vec3(0.0031308f)));
}


vec3 toNonLinear(vec3 v)
{
	return fastApproxLinearSRGBToNonLinearSRGB(v);
}


// See http://chilliant.blogspot.com/2012/08/srgb-approximations-for-hlsl.html, expression for C_lin_3.
vec3 fastApproxNonLinearSRGBToLinearSRGB(vec3 c)
{
	vec3 c2 = c * c;
	return c * c2 * 0.305306011f + c2 * 0.682171111f + c * 0.012522878f;
}


float square(float x) { return x*x; }
float pow4(float x) { return (x*x)*(x*x); }
float pow5(float x) { return (x*x)*(x*x)*x; }

highp float highpSquare(highp float x) { return x*x; }
highp float highpPow4(highp float x) { return highpSquare(highpSquare(x)); }


float length2(vec2 v) { return dot(v, v); }

// Microfacet specular terms require highp on mobile GPUs: at roughness = 0.04, alpha2 = r^4 = 2.56e-6 is subnormal
// in fp16 (and flushes to 0 on FTZ GPUs), (alpha2 - 1.0) rounds to -1.0 for roughness < 0.15 causing divide-by-zero
// at the highlight peak, and peak D (~124,000) overflows fp16 max (65504).
highp float alpha2ForRoughness(highp float r)
{
	return highpPow4(r);
}

highp float trowbridgeReitzPDF(highp float cos_theta, highp float alpha2)
{
	return /*cos_theta **/ alpha2 / (PI * highpSquare(highpSquare(cos_theta) * (alpha2 - 1.0) + 1.0));
}


// From https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.pdf, B.3.2. Specular BRDF
// Note that we know dot(H, L) >= 0 and dot(H, V) >= from how we constructed H.
highp float smithMaskingShadowingV(highp vec3 N, /*vec3 H, */highp vec3 L, highp vec3 V, highp float alpha2)
{
	highp float N_dot_L = dot(N, L);
	highp float N_dot_V = dot(N, V);
	if(N_dot_L <= 0.0 || N_dot_V <= 0.0)
		return 0.0;

	return 1.0 / (
		(N_dot_L + sqrt(alpha2 + (1.0 - alpha2) * highpSquare(N_dot_L))) *
		(N_dot_V + sqrt(alpha2 + (1.0 - alpha2) * highpSquare(N_dot_V)))
	);
}


// See 'Some Fresnel curve approximations', https://forwardscattering.org/post/65
float dielectricFresnelReflForIOR1_5(float cos_theta_i)
{
	float cos_theta_2 = cos_theta_i*cos_theta_i;
	return 
		(-2.4615278*cos_theta_2 +  3.473652*cos_theta_i + -1.9117112) /
		(-13.303401*cos_theta_2 + -7.186081*cos_theta_i + -1.9189386);
}

float dielectricFresnelReflForIOR1_333(float cos_theta_i)
{
	float cos_theta_2 = cos_theta_i*cos_theta_i;
	return 
		(1.1040283f*cos_theta_2 + -1.6791086f*cos_theta_i + 0.86057293f) /
		(9.739124f *cos_theta_2 + 3.293334f  *cos_theta_i + 0.8676968f);
}

float dielectricFresnelReflForIOR2(float cos_theta_i)
{
	float cos_theta_2 = cos_theta_i*cos_theta_i;
	return 
		(-2.703471f *cos_theta_2 + 2.4928381f*cos_theta_i + -1.932341f) /
		(-8.6749525f*cos_theta_2 + -8.674303f*cos_theta_i + -1.9317712f);
}


float metallicFresnelApprox(float cos_theta, float r_0)
{
	return r_0 + (1.0 - r_0)*pow5(1.0 - cos_theta);
}


// Analytic fit to the split-sum environment BRDF: the GGX specular lobe's reflectance, averaged over the lobe including Smith masking, as F0 * A + B.
// From Brian Karis, "Physically Based Shading on Mobile" (Unreal Engine blog, 2014), after Dimitar Lazarov, "Getting More Physical in Call of Duty:
// Black Ops II" (SIGGRAPH 2013).  Unlike Schlick's Fresnel for the mirror direction, the reflectance of rough surfaces only rises a little towards white
// at grazing angles.  roughness is perceptual roughness (alpha = roughness^2).
vec3 envBRDFApprox(vec3 F0, float roughness, float n_dot_v)
{
	const vec4 c0 = vec4(-1.0, -0.0275, -0.572,  0.022);
	const vec4 c1 = vec4( 1.0,  0.0425,  1.04,  -0.04);
	vec4 r = roughness * c0 + c1;
	float a004 = min(r.x * r.x, exp2(-9.28 * n_dot_v)) * r.x + r.y;
	vec2 AB = vec2(-1.04, 1.04) * a004 + r.zw;
	return F0 * AB.x + AB.y;
}

highp float rayPlaneIntersect(highp vec3 raystart, vec3 ray_unitdir, highp float plane_h)
{
	highp float start_to_plane_dist = raystart.z - plane_h;

	return start_to_plane_dist / -ray_unitdir.z;
}


const float WATER_IOR = 1.333;


// Integral of exp(-k t) over t in [0, d].
vec3 integrateExp(vec3 k, float d)
{
	return mix((vec3(1.0) - exp(-k * d)) / k, vec3(d), lessThan(abs(k), vec3(1.0e-4)));
}


#if defined(HAVE_MATERIAL_COMMON_UNIFORMS) // The water optical properties below are in MaterialCommonUniforms.

// Distance through the water past which the scene behind is attenuated to nothing: transmittance < exp(-8) ~= 3.4e-4.
float waterMaxVisibleDist()
{
	return water_sigma_t.w;
}


// Single-scattered sun and sky light, scattered towards the viewer along a straight segment through the water, as
// seen from the segment start.  The water surface is taken to be the flat plane at water_level_z.
// start_depth is the depth of the segment start below the surface, unit_dir points along the segment away from the viewer.
// The sun and sky values are passed in (sundir_ws, sun_spec_rad_times_solid_angle and sky_av_spec_rad), rather than
// read from MaterialCommonUniforms, as not every shader that includes this file has that block.
// sun_vis is the fraction of the sun term that isn't shadowed, see waterInscatterSunVisFraction() in water_frag_shader.glsl.
vec3 waterInscatteredRadiance(float start_depth, vec3 unit_dir, float d, vec3 sun_dir, vec3 sun_rad_times_solid_angle, vec3 sky_av_rad, float sun_vis)
{
	start_depth = max(0.0, start_depth);
	float mu_v = -unit_dir.z; // Rate of increase of depth along the segment.
	if(mu_v < 0.0)
		d = min(d, start_depth / -mu_v); // Stop at the surface.

	// Direction to the sun after refraction into the water.  mu_s stays above ~0.66 even for a sun on the horizon.
	float sun_cos = max(0.0, sun_dir.z);
	float mu_s = sqrt(1.0 - (1.0 - square(sun_cos)) * (1.0 / square(WATER_IOR)));
	vec3 sun_dir_w = vec3(sun_dir.xy * (1.0 / WATER_IOR), mu_s);

	vec3 sun_irradiance = sun_rad_times_solid_angle * (1.0 - dielectricFresnelReflForIOR1_333(sun_cos));

	// Henyey-Greenstein phase function.  Particle scattering in water is far more forward-peaked than this (g ~= 0.9),
	// but seen from above the water the sun term is all backscatter, and the broader lobe partly stands in for the
	// multiple scattering that is left out.
	const float g = 0.4;
	float cos_theta = dot(sun_dir_w, unit_dir); // Between the sunlight's propagation direction and the direction towards the viewer.
	float phase = (1.0 - g*g) / (4.0 * PI * pow(1.0 + g*g - 2.0 * g * cos_theta, 1.5));

	// Sunlight reaching depth z has travelled z / mu_s through the water.
	vec3 sun_term = water_sigma_s.xyz * (phase * sun_vis) * sun_irradiance * exp(water_sigma_t.xyz * (-start_depth / mu_s)) *
		integrateExp(water_sigma_t.xyz * (1.0 + mu_v / mu_s), d);

	// Skylight is treated as an isotropic radiance field in the water: sky_av_rad over the upper hemisphere, less ~7%
	// Fresnel reflection, decaying with depth at roughly water_sigma_t.  Scalar irradiance 2 pi L, times the isotropic
	// phase function 1 / (4 pi), gives the factor 0.5.
	vec3 sky_term = water_sigma_s.xyz * (0.5 * 0.93) * sky_av_rad * exp(water_sigma_t.xyz * -start_depth) *
		integrateExp(water_sigma_t.xyz * (1.0 + mu_v), d);

	return sun_term + sky_term;
}

#endif // HAVE_MATERIAL_COMMON_UNIFORMS



// Shadow map sample offsets, in texture pixel coordinates.  Rotated per-pixel by R in the sampling
// functions below.
#if 1
// Two rings of 4: an axis-aligned ring at radius 0.539 texels and a diagonal one at 1.382 texels, so the 8 tap
// directions are spaced exactly 45 degrees apart.
//
// These are not point samples: each sampler2DShadow lookup is a bilinear PCF tap, i.e. a tent-weighted average of
// the comparison results over a 2x2 texel support, weight 1 at the tap position falling linearly to 0 at +/-1 texel
// on each axis.  So what a pattern applies is the mean of its taps' tent kernels, and taps spaced much closer than
// a texel have strongly overlapping kernels and add little - which is why 8 taps suffice here.
//
// The two radii are fitted so the resulting kernel matches the radial profile of the 16-tap pattern below, i.e. how
// tight the shadows look (half-weight radius 0.93 texels, the same).  Even angular spacing then makes the response
// to a shadow edge nearly independent of the edge's orientation, which is what keeps the noise down.  Against a
// randomly oriented edge: 10%-90% edge width 2.25 texels, peak per-pixel noise 0.080, RMS noise 0.030 - slightly
// quieter than the 16-tap pattern, for half the taps.
const int NUM_SHADOW_SAMPLES = 4;
const vec2 samples[NUM_SHADOW_SAMPLES] = vec2[](
	vec2( 0.53938176,  0.00000000),
	vec2( 0.00000000,  0.53938176),
	//vec2(-0.53938176,  0.00000000),
	//vec2( 0.00000000, -0.53938176),
	vec2( 0.97683456,  0.97683456),
	vec2(-0.97683456,  0.97683456)
	//vec2(-0.97683456, -0.97683456),
	//vec2( 0.97683456, -0.97683456)
);
#else
// 16 hand-placed samples, spanning a disc of radius about 2 texels.  Half-weight radius 0.93 texels, 10%-90% edge
// width 2.41 texels, peak per-pixel noise 0.084, RMS noise 0.032.
const int NUM_SHADOW_SAMPLES = 16;
const vec2 samples[NUM_SHADOW_SAMPLES] = vec2[](
	vec2(-0.691999, -1.487995),
	vec2( 1.155994, -1.328005),
	vec2( 0.028000, -1.124004),
	vec2(-1.200005, -0.243999),
	vec2(-0.363991, -0.432005),
	vec2( 0.396001, -0.396001),
	vec2(-0.039999, -0.120001),
	vec2(-0.451994,  0.295997),
	vec2( 0.184001,  0.139999),
	vec2( 0.743997,  0.120001),
	vec2( 1.255997,  0.180001),
	vec2(-0.016000,  0.591995),
	vec2(-1.831997,  0.896000),
	vec2(-0.468009,  1.207992),
	vec2( 0.396001,  0.864010),
	vec2( 1.459999, -0.532009)
);
#endif

// Returns a value approximately in [-1, 1]
float fbm(highp vec2 p, in sampler2D fbm_tex)
{
	return (texture(fbm_tex, p).x - 0.5) * 2.f;
}

// Returns a value approximately in [0, 1]
float fbm01(highp vec2 p, in sampler2D fbm_tex)
{
	return texture(fbm_tex, p).x;
}

highp vec2 rot(highp vec2 p) // highp as this is used on texture coordinates, which can be large.
{
	highp float theta = 1.618034 * 3.141592653589 * 2.0;
	return vec2(cos(theta) * p.x - sin(theta) * p.y, sin(theta) * p.x + cos(theta) * p.y);
}

float fbmMix(highp vec2 p, in sampler2D fbm_tex)
{
	return
		fbm(p, fbm_tex) +
		(texture(fbm_tex, rot(p * 2.0)).x - 0.5); // = fbm(rot(p * 2.0), fbm_tex) * 0.5
}


// As fbmMix(), but with an explicit mip level.  Needed by callers that sample inside a loop, where the implicit
// derivatives are not well defined.  The second octave is at twice the frequency, so it takes one mip level more.
float fbmMixLod(highp vec2 p, in sampler2D fbm_tex, float lod)
{
	return
		(textureLod(fbm_tex, p, lod).x - 0.5) * 2.f +
		(textureLod(fbm_tex, rot(p * 2.0), lod + 1.0).x - 0.5);
}


// Shadow map coordinates and depths need full precision: WebGL fragment shaders default to mediump, which is 16-bit on
// mobile GPUs, and quantises shadow map texel positions and depth comparisons.  Restored to mediump after the shadow
// mapping functions below.
#ifdef GL_ES
precision highp float;
#endif


float sampleDynamicDepthMap(mat2 R, vec3 shadow_coords, float bias, in sampler2DShadow dynamic_depth_tex)
{
	ivec2 tex_res = textureSize(dynamic_depth_tex, /*mip level*/0);
	vec2 xy_scale = vec2(1.0 / float(tex_res.x), 1.0 / float(tex_res.y)) * 1.44;
	float biased_z = shadow_coords.z - bias;

	// Use textureLod to specify the LOD level explicitly.
	// Without this, the ANGLE D3D11 backend will flatten the branches and execute all depth map lookups, so that it can calculate derivatives.
	// We don't actually need these derivatives since we are just doing bilinear filtering with no mipmaps.
	// Exploit central symmetry of the 8-tap pattern (samples[2] == -samples[0], etc.) to halve matrix multiplies.
	vec2 offset_0 = (R * samples[0]) * xy_scale;
	vec2 offset_1 = (R * samples[1]) * xy_scale;
	vec2 offset_2 = (R * samples[2]) * xy_scale;
	vec2 offset_3 = (R * samples[3]) * xy_scale;

	float sum =
		textureLod(dynamic_depth_tex, vec3(shadow_coords.xy + offset_0, biased_z), 0.0) +
		textureLod(dynamic_depth_tex, vec3(shadow_coords.xy - offset_0, biased_z), 0.0) +
		textureLod(dynamic_depth_tex, vec3(shadow_coords.xy + offset_1, biased_z), 0.0) +
		textureLod(dynamic_depth_tex, vec3(shadow_coords.xy - offset_1, biased_z), 0.0) +
		textureLod(dynamic_depth_tex, vec3(shadow_coords.xy + offset_2, biased_z), 0.0) +
		textureLod(dynamic_depth_tex, vec3(shadow_coords.xy - offset_2, biased_z), 0.0) +
		textureLod(dynamic_depth_tex, vec3(shadow_coords.xy + offset_3, biased_z), 0.0) +
		textureLod(dynamic_depth_tex, vec3(shadow_coords.xy - offset_3, biased_z), 0.0);
	return sum * (1.f / 8.0);
}


float sampleStaticDepthMap(mat2 R, vec3 shadow_coords, float bias, in sampler2DShadow static_depth_tex)
{
	ivec2 tex_res = textureSize(static_depth_tex, /*mip level*/0);
	vec2 xy_scale = vec2(1.0 / float(tex_res.x), 1.0 / float(tex_res.y)) * 1.44;
	float biased_z = shadow_coords.z - bias;

	vec2 offset_0 = (R * samples[0]) * xy_scale;
	vec2 offset_1 = (R * samples[1]) * xy_scale;
	vec2 offset_2 = (R * samples[2]) * xy_scale;
	vec2 offset_3 = (R * samples[3]) * xy_scale;

	float sum =
		textureLod(static_depth_tex, vec3(shadow_coords.xy + offset_0, biased_z), 0.0) +
		textureLod(static_depth_tex, vec3(shadow_coords.xy - offset_0, biased_z), 0.0) +
		textureLod(static_depth_tex, vec3(shadow_coords.xy + offset_1, biased_z), 0.0) +
		textureLod(static_depth_tex, vec3(shadow_coords.xy - offset_1, biased_z), 0.0) +
		textureLod(static_depth_tex, vec3(shadow_coords.xy + offset_2, biased_z), 0.0) +
		textureLod(static_depth_tex, vec3(shadow_coords.xy - offset_2, biased_z), 0.0) +
		textureLod(static_depth_tex, vec3(shadow_coords.xy + offset_3, biased_z), 0.0) +
		textureLod(static_depth_tex, vec3(shadow_coords.xy - offset_3, biased_z), 0.0);
	return sum * (1.f / 8.0);
}


float sampleDynamicDepthMapFast(vec3 shadow_coords, in sampler2DShadow dynamic_depth_tex)
{
	return textureLod(dynamic_depth_tex, shadow_coords, /*lod=*/0.0);
}


float sampleStaticDepthMapFast(vec3 shadow_coords, in sampler2DShadow static_depth_tex)
{
	return textureLod(static_depth_tex, shadow_coords, /*lod=*/0.0);
}


#if MATERIALISE_EFFECT

// https://www.shadertoy.com/view/MdcfDj
float hash( highp uvec2 q )
{
	const highp uint M1 = 1597334677U;     //1719413*929
	const highp uint M2 = 3812015801U;     //140473*2467*11
	highp uvec2 mult = uvec2(M1, M2);
	q *= mult;

	highp uint n = (q.x ^ q.y) * M1;

	highp float nf = float(n);
	const highp float inv_u32_max = 1.0 / 4294967295.0;
	return nf * inv_u32_max;
}

// https://iquilezles.org/articles/functions/
float cubicPulse( float c, float w, float x )
{
	x = abs(x - c);
	if( x>w ) return 0.0;
	x /= w;
	return 1.0 - x*x*(3.0-2.0*x);
}

// https://www.shadertoy.com/view/cscSW8
#define SQRT_3 1.7320508

// highp since p is typically a scaled world-space position.
highp vec2 closestHexCentre(highp vec2 p)
{
	highp vec2 grid_p = vec2(p.x, p.y * (1.0 / SQRT_3));

	// Alternating rows of hexagon centres form their own rectanglular lattices.
	// Find closest hexagon centre on each lattice.
	highp vec2 p_1 = (floor((grid_p + vec2(1,1)) * 0.5) * 2.0            ) * vec2(1, SQRT_3);
	highp vec2 p_2 = (floor( grid_p              * 0.5) * 2.0 + vec2(1,1)) * vec2(1, SQRT_3);

	// Now return the closest centre from the two lattices.
	float d_1 = length2(p - p_1);
	float d_2 = length2(p - p_2);
	return d_1 < d_2 ? p_1 : p_2;
}


// Fraction along line from hexagon centre at (0,0) through p to hexagon edge.
// Also 1 - distance from boundary (I think)
float hexFracToEdge(in vec2 p)
{
	p = abs(p);
	float right_frac = p.x;
	float upper_right_frac = dot(p, vec2(0.5, 0.5*SQRT_3));
	return max(right_frac, upper_right_frac);
}

#endif // MATERIALISE_EFFECT



#if SHADOW_MAPPING && defined(HAVE_MATERIAL_COMMON_UNIFORMS) // The functions below read frag_shadow_texture_matrix from MaterialCommonUniforms.


// The shadow map bias is expressed as this many texels of the receiver plane's depth slope.  A tap is placed up to
// ~1.4 texels from the fragment and reads a 2x2 texel neighbourhood around itself, so the depth the comparison wants
// can be a couple of texels of slope from the fragment's own depth.  Measured against the 8 tap pattern above: at 1.0
// a lit self-shadowing plane reads 0.87 instead of 1.0, at 2.2 it is fully lit.
//
// The conversion from texels of slope to normalised depth is the per-cascade bias scale uniform, which is
// (world size of a depth map texel) / (depth range of that cascade's ortho volume) - see
// ShadowMapping::dynamic_cascade_bias_scale.  Both factors change every frame, as the ortho volumes are refitted to
// the sun direction and view frustum, and the texel size also depends on the shadow map resolution, which varies
// with the shadow mapping detail setting and with max_texture_size.  So this is the only constant needed here, and
// unlike the per-cascade constants it replaces, it is a property of the sample pattern rather than of the scene.
const float SHADOW_BIAS_TEXELS = 2.2 * 1.44;


// Compute shadow texture coordinates on demand from pos_ws instead of interpolating all NUM_DEPTH_TEXTURES
// cascades (15 floats) from the vertex shader.  Only the 1 (or 2 at blend edges) active cascade matrices are evaluated.
// The cascade matrices are read from frag_shadow_texture_matrix directly rather than passed in as an array parameter:
// passing the uniform block array by value crashes the Adreno 730 shader compiler (Assertion failed: vecTy->isVectorTy()).
float getShadowMappingSunVisFactor(vec3 pos_ws, in sampler2DShadow dynamic_depth_tex, in sampler2DShadow static_depth_tex,
	float pixel_hash, vec3 pos_cs, float to_light_dot_n, vec4 dynamic_bias_scales, vec4 static_bias_scales)
{
	float dist = -pos_cs.z;
#if STATIC_SHADOW_MAPS
	if(dist >= 1024.0)
		return 1.0;
#else
	if(dist >= DEPTH_TEXTURE_SCALE_MULT*DEPTH_TEXTURE_SCALE_MULT) // No shadow maps past the last dynamic cascade.
		return 1.0;
#endif

	float pattern_theta = pixel_hash * 6.283185307179586f;
	mat2 R = mat2(cos(pattern_theta), sin(pattern_theta), -sin(pattern_theta), cos(pattern_theta));

	float cos_theta = clamp(to_light_dot_n, 0.01, 1.0);
	float light_angle_factor = sqrt(1.0 - cos_theta*cos_theta) / cos_theta; // = tan(theta)
	float bias_base = SHADOW_BIAS_TEXELS * light_angle_factor;

	vec4 pos_ws_4 = vec4(pos_ws, 1.0);
	float sun_vis_factor = 0.0;

	if(dist < DEPTH_TEXTURE_SCALE_MULT*DEPTH_TEXTURE_SCALE_MULT)
	{
		if(dist < DEPTH_TEXTURE_SCALE_MULT) // if dynamic_depth_tex_index == 0:
		{
			vec3 shadow_cds = (frag_shadow_texture_matrix[0] * pos_ws_4).xyz;
			float tex_0_vis = sampleDynamicDepthMap(R, shadow_cds, /*bias=*/bias_base * dynamic_bias_scales[0], dynamic_depth_tex);

			float edge_dist = 0.8f * DEPTH_TEXTURE_SCALE_MULT;
			if(dist > edge_dist)
			{
				vec3 next_shadow_cds = (frag_shadow_texture_matrix[1] * pos_ws_4).xyz;
				float tex_1_vis = sampleDynamicDepthMap(R, next_shadow_cds, /*bias=*/bias_base * dynamic_bias_scales[1], dynamic_depth_tex);

				float blend_factor = smoothstep(edge_dist, DEPTH_TEXTURE_SCALE_MULT, dist);
				sun_vis_factor = mix(tex_0_vis, tex_1_vis, blend_factor);
			}
			else
				sun_vis_factor = tex_0_vis;
		}
		else
		{
			vec3 shadow_cds = (frag_shadow_texture_matrix[1] * pos_ws_4).xyz;
			sun_vis_factor = sampleDynamicDepthMap(R, shadow_cds, /*bias=*/bias_base * dynamic_bias_scales[1], dynamic_depth_tex);

			float edge_dist = 0.6f * (DEPTH_TEXTURE_SCALE_MULT * DEPTH_TEXTURE_SCALE_MULT);

			// Blending with static shadow map 0, or fading out to unshadowed if there are no static shadow maps.
			if(dist > edge_dist)
			{
#if STATIC_SHADOW_MAPS
				vec3 static_shadow_cds = (frag_shadow_texture_matrix[NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;

				float static_sun_vis_factor = sampleStaticDepthMap(R, static_shadow_cds, bias_base * static_bias_scales[0], static_depth_tex);
#else
				float static_sun_vis_factor = 1.0;
#endif

				float blend_factor = smoothstep(edge_dist, DEPTH_TEXTURE_SCALE_MULT * DEPTH_TEXTURE_SCALE_MULT, dist);
				sun_vis_factor = mix(sun_vis_factor, static_sun_vis_factor, blend_factor);
			}
		}
	}
#if STATIC_SHADOW_MAPS
	else
	{
		if(dist < 64.0)
		{
			vec3 shadow_cds = (frag_shadow_texture_matrix[0 + NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
			sun_vis_factor = sampleStaticDepthMap(R, shadow_cds, bias_base * static_bias_scales[0], static_depth_tex);
#if DO_STATIC_SHADOW_MAP_CASCADE_BLENDING
			const float edge_dist = 0.7f * 64.0;
			if(dist > edge_dist)
			{
				vec3 next_shadow_cds = (frag_shadow_texture_matrix[1 + NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
				float next_sun_vis_factor = sampleStaticDepthMap(R, next_shadow_cds, bias_base * static_bias_scales[1], static_depth_tex);
				sun_vis_factor = mix(sun_vis_factor, next_sun_vis_factor, smoothstep(edge_dist, 64.0, dist));
			}
#endif
		}
		else if(dist < 256.0)
		{
			vec3 shadow_cds = (frag_shadow_texture_matrix[1 + NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
			sun_vis_factor = sampleStaticDepthMap(R, shadow_cds, bias_base * static_bias_scales[1], static_depth_tex);
#if DO_STATIC_SHADOW_MAP_CASCADE_BLENDING
			const float edge_dist = 0.7f * 256.0;
			if(dist > edge_dist)
			{
				vec3 next_shadow_cds = (frag_shadow_texture_matrix[2 + NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
				float next_sun_vis_factor = sampleStaticDepthMap(R, next_shadow_cds, bias_base * static_bias_scales[2], static_depth_tex);
				sun_vis_factor = mix(sun_vis_factor, next_sun_vis_factor, smoothstep(edge_dist, 256.0, dist));
			}
#endif
		}
		else
		{
			vec3 shadow_cds = (frag_shadow_texture_matrix[2 + NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
			sun_vis_factor = sampleStaticDepthMap(R, shadow_cds, bias_base * static_bias_scales[2], static_depth_tex);
		}
	}
#endif // STATIC_SHADOW_MAPS

	return sun_vis_factor;
}


// Sun visibility during a probe capture.
//
// getShadowMappingSunVisFactor() picks its cascade from -pos_cs.z, which during a capture is distance from the
// probe, not from the camera.  So a fragment a few metres from a probe selects dynamic cascade 0 however far the
// probe is from the camera, and the dynamic cascades are fitted to the main camera's view frustum - the fragment
// is nowhere near the volume those depth maps cover, and the lookup returns nonsense.  The shadow texture
// coordinates themselves are fine: they are built from pos_ws, so they do not depend on the capture's view matrix.
//
// The static cascades, unlike the dynamic ones, are axis-aligned boxes centred on the camera rather than fitted
// to its frustum - cascade 0 spans +/-64 m horizontally and +/-256 m vertically.  That contains the whole probe
// grid whichever direction a probe lies in, so selecting it unconditionally sidesteps the problem rather than
// papering over it.
//
// Static only, so dynamic objects cast no shadows into the grid.  Acceptable here: the bounce is dominated by
// static geometry, and the result is convolved down to an 8x8 irradiance tile regardless.
float getProbeCaptureSunVisFactor(vec3 pos_ws, in sampler2DShadow static_depth_tex,
	float pixel_hash, float to_light_dot_n, vec4 static_bias_scales)
{
#if !STATIC_SHADOW_MAPS
	return 1.0; // Nothing to sample, so captures see no sun shadows.
#else
	float pattern_theta = pixel_hash * 6.283185307179586f;
	mat2 R = mat2(cos(pattern_theta), sin(pattern_theta), -sin(pattern_theta), cos(pattern_theta));

	// Same as static_depth_map_0_bias in getShadowMappingSunVisFactor(), since this samples static cascade 0 too.
	float cos_theta = clamp(to_light_dot_n, 0.01, 1.0);
	float light_angle_factor = sqrt(1.0 - cos_theta*cos_theta) / cos_theta; // = tan(theta)
	float bias = SHADOW_BIAS_TEXELS * light_angle_factor * static_bias_scales[0];

	vec3 shadow_cds = (frag_shadow_texture_matrix[NUM_DYNAMIC_DEPTH_TEXTURES] * vec4(pos_ws, 1.0)).xyz;
	return sampleStaticDepthMap(R, shadow_cds, bias, static_depth_tex);
#endif
}


float getShadowMappingSunVisFactorFast(vec3 pos_ws, in sampler2DShadow dynamic_depth_tex, in sampler2DShadow static_depth_tex,
	vec3 pos_cs)
{
	float dist = -pos_cs.z;
#if STATIC_SHADOW_MAPS
	if(dist >= 1024.0)
		return 1.0;
#else
	if(dist >= DEPTH_TEXTURE_SCALE_MULT*DEPTH_TEXTURE_SCALE_MULT) // No shadow maps past the last dynamic cascade.
		return 1.0;
#endif

	vec4 pos_ws_4 = vec4(pos_ws, 1.0);
	float sun_vis_factor = 0.0;

	if(dist < DEPTH_TEXTURE_SCALE_MULT*DEPTH_TEXTURE_SCALE_MULT)
	{
		if(dist < DEPTH_TEXTURE_SCALE_MULT)
		{
			vec3 shadow_cds = (frag_shadow_texture_matrix[0] * pos_ws_4).xyz;
			float tex_0_vis = sampleDynamicDepthMapFast(shadow_cds, dynamic_depth_tex);

			float edge_dist = 0.8f * DEPTH_TEXTURE_SCALE_MULT;
			if(dist > edge_dist)
			{
				vec3 next_shadow_cds = (frag_shadow_texture_matrix[1] * pos_ws_4).xyz;
				float tex_1_vis = sampleDynamicDepthMapFast(next_shadow_cds, dynamic_depth_tex);
				sun_vis_factor = mix(tex_0_vis, tex_1_vis, smoothstep(edge_dist, DEPTH_TEXTURE_SCALE_MULT, dist));
			}
			else
				sun_vis_factor = tex_0_vis;
		}
		else
		{
			vec3 shadow_cds = (frag_shadow_texture_matrix[1] * pos_ws_4).xyz;
			sun_vis_factor = sampleDynamicDepthMapFast(shadow_cds, dynamic_depth_tex);

			float edge_dist = 0.6f * (DEPTH_TEXTURE_SCALE_MULT * DEPTH_TEXTURE_SCALE_MULT);
			if(dist > edge_dist)
			{
#if STATIC_SHADOW_MAPS
				vec3 static_shadow_cds = (frag_shadow_texture_matrix[NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
				float static_sun_vis_factor = sampleStaticDepthMapFast(static_shadow_cds, static_depth_tex);
#else
				float static_sun_vis_factor = 1.0; // Fade out to unshadowed.
#endif
				sun_vis_factor = mix(sun_vis_factor, static_sun_vis_factor, smoothstep(edge_dist, DEPTH_TEXTURE_SCALE_MULT * DEPTH_TEXTURE_SCALE_MULT, dist));
			}
		}
	}
#if STATIC_SHADOW_MAPS
	else
	{
		if(dist < 64.0)
		{
			vec3 shadow_cds = (frag_shadow_texture_matrix[0 + NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
			sun_vis_factor = sampleStaticDepthMapFast(shadow_cds, static_depth_tex);
#if DO_STATIC_SHADOW_MAP_CASCADE_BLENDING
			const float edge_dist = 0.7f * 64.0;
			if(dist > edge_dist)
			{
				vec3 next_shadow_cds = (frag_shadow_texture_matrix[1 + NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
				float next_sun_vis_factor = sampleStaticDepthMapFast(next_shadow_cds, static_depth_tex);
				sun_vis_factor = mix(sun_vis_factor, next_sun_vis_factor, smoothstep(edge_dist, 64.0, dist));
			}
#endif
		}
		else if(dist < 256.0)
		{
			vec3 shadow_cds = (frag_shadow_texture_matrix[1 + NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
			sun_vis_factor = sampleStaticDepthMapFast(shadow_cds, static_depth_tex);
#if DO_STATIC_SHADOW_MAP_CASCADE_BLENDING
			const float edge_dist = 0.7f * 256.0;
			if(dist > edge_dist)
			{
				vec3 next_shadow_cds = (frag_shadow_texture_matrix[2 + NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
				float next_sun_vis_factor = sampleStaticDepthMapFast(next_shadow_cds, static_depth_tex);
				sun_vis_factor = mix(sun_vis_factor, next_sun_vis_factor, smoothstep(edge_dist, 256.0, dist));
			}
#endif
		}
		else
		{
			vec3 shadow_cds = (frag_shadow_texture_matrix[2 + NUM_DYNAMIC_DEPTH_TEXTURES] * pos_ws_4).xyz;
			sun_vis_factor = sampleStaticDepthMapFast(shadow_cds, static_depth_tex);
		}
	}
#endif // STATIC_SHADOW_MAPS

	return sun_vis_factor;
}

#endif // end if SHADOW_MAPPING

#ifdef GL_ES
precision mediump float; // Restore the default set before sampleDynamicDepthMap() above.
#endif



// Converts a unit vector to a point in octahedral representation ('oct').
// 'A Survey of Efficient Representations for Independent Unit Vectors', listing 1.

// Returns +- 1
vec2 signNotZero(vec2 v) {
	return vec2(((v.x >= 0.0) ? 1.0 : -1.0), ((v.y >= 0.0) ? 1.0 : -1.0));
}
// Assume normalized input. Output is on [-1, 1] for each component.
vec2 float32x3_to_oct(in vec3 v) {
	// Project the sphere onto the octahedron, and then onto the xy plane
	vec2 p = v.xy * (1.0 / (abs(v.x) + abs(v.y) + abs(v.z)));
	// Reflect the folds of the lower hemisphere over the diagonals
	return (v.z <= 0.0) ? ((1.0 - abs(p.yx)) * signNotZero(p)) : p;
}

// Optimized snorm12x2 packing into unorm8x3
// From 'A Survey of Efficient Representations for Independent Unit Vectors', listing 5.
#if NORMAL_TEXTURE_IS_UINT
uvec4 snorm12x2_to_unorm8x3(vec2 f) {
	vec2 u = vec2(round(clamp(f, -1.0, 1.0) * 2047.0 + 2047.0));
	float t = floor(u.y / 256.0);
	// If storing to GL_RGB8UI, omit the final division
	return uvec4(uint(u.x / 16.0),
		uint(fract(u.x / 16.0) * 256.0 + t),
		uint(u.y - t * 256.0),
		0);
}
#else
vec3 snorm12x2_to_unorm8x3(vec2 f) {
	vec2 u = vec2(round(clamp(f, -1.0, 1.0) * 2047.0 + 2047.0));
	float t = floor(u.y / 256.0);
	return vec3(uint(u.x / 16.0),
		uint(fract(u.x / 16.0) * 256.0 + t),
		uint(u.y - t * 256.0)) / 255.0;
}
#endif



vec3 oct_to_float32x3(vec2 e) {
	vec3 v = vec3(e.xy, 1.0 - abs(e.x) - abs(e.y));
	if (v.z < 0.0) v.xy = (1.0 - abs(v.yx)) * signNotZero(v.xy);
	return normalize(v);
}

#if NORMAL_TEXTURE_IS_UINT
vec2 unorm8x3_to_snorm12x2(uvec4 u_) {
	vec3 u = vec3(u_.xyz);
	u.y *= (1.0 / 16.0);
	vec2 s = vec2(u.x * 16.0 + floor(u.y),
		fract(u.y) * (16.0 * 256.0) + u.z);
	return clamp(s * (1.0 / 2047.0) - 1.0, vec2(-1.0), vec2(1.0));
}
#else // else if !NORMAL_TEXTURE_IS_UINT:
// 'A Survey of Efficient Representations for Independent Unit Vectors', listing 5.
vec2 unorm8x3_to_snorm12x2(vec3 u) {
	u *= 255.0;
	u.y *= (1.0 / 16.0);
	vec2 s = vec2(u.x * 16.0 + floor(u.y),
		fract(u.y) * (16.0 * 256.0) + u.z);
	return clamp(s * (1.0 / 2047.0) - 1.0, vec2(-1.0), vec2(1.0));
}
#endif // !NORMAL_TEXTURE_IS_UINT



// From https://knarkowicz.wordpress.com/2016/01/06/aces-filmic-tone-mapping-curve/
// Evaluated in highp: in fp16 (mediump), x*(2.51*x+0.03) overflows to Inf for x > ~161 (e.g. bright specular
// highlights), turning Inf/Inf into NaN (black/coloured pixels).
vec3 ACESFilm(highp vec3 x)
{
	highp float a = 2.51f;
	highp float b = 0.03f;
	highp float c = 2.43f;
	highp float d = 0.59f;
	highp float e = 0.14f;
	return clamp((x*(a*x+b))/(x*(c*x+d)+e), 0.f, 1.f);
}


const float PRE_TONE_MAP_SCALE_FACTOR = 2.0;

vec3 toneMapToNonLinear(highp vec3 col3)
{
	return toNonLinear(ACESFilm(col3 * PRE_TONE_MAP_SCALE_FACTOR));
	//return toNonLinear(col3 * 4.0); // linear tone-mapping
}


// See 'Calculations for recovering depth values from depth buffer' in OpenGLEngine.cpp
highp float getDepthFromDepthTextureValue(highp float near_clip_dist_, highp float val)
{
#if USE_REVERSE_Z
	return near_clip_dist_ / val;
#else
	return -near_clip_dist_ / (val - 1.0);
#endif
}


// See https://forwardscattering.org/post/66
float fastApproxACos(float x)
{
	if(x < 0.f)
		return 3.14159265f - ((x * 0.124605335f + 0.1570634f) * (0.99418175f + x) + sqrt(2.f + 2.f * x));
	else
		return (x * -0.124605335f + 0.1570634f) * (0.99418175f - x) + sqrt(2.f - 2.f * x);
}


float fastApproxAtan(float y, float x)
{
	highp float hx = x;
	highp float hy = y;
	highp float len2 = hx*hx + hy*hy;
	if(len2 <= 1.0e-12)
		return 0.0;
	// TODO: Could use hx * inversesqrt(len2) here if fastApproxACos clamps its input to [-1, 1] (inversesqrt can overshoot 1.0 by 1-2 ULP).
	return fastApproxACos(hx / sqrt(len2)) * ((y >= 0.0) ? 1.0 : -1.0);
}


//========================= Cumulus cloud coverage =========================
// The fraction of the sky covered by cumulus over a given world-space xy position.  This is the single source
// of truth about where the clouds are: the flat cloud layer in the sky shader, the cloud shadows cast onto the
// ground, and the volumetric cloud raymarch in cloud_frag_shader.glsl all shape their clouds from it, so that
// all three agree.  The layer drifts in +x at 20 m/s.

const float CUMULUS_COVERAGE_UV_PER_M = 1.0e-4f; // One wrap of fbm_tex spans 10 km of world.
const float CUMULUS_TOP_UV_PER_M = 0.35e-4f;     // See cumulusTopHeightFrac().


// Coordinates in the fbm texture corresponding to a world-space xy position.
highp vec2 cumulusCoverageCoords(highp vec2 pos_xy, highp float time)
{
	highp vec2 p = pos_xy * CUMULUS_COVERAGE_UV_PER_M;
	p.x += time * 0.002;

	return vec2(p.x + 2.3453, p.y + 1.4354);
}


float cumulusCoverageFromFBMVal(float fbm_val)
{
	return clamp(fbm_val * 1.6 - 1.0f, 0.f, 1.f);
}


float cumulusCoverage(highp vec2 pos_xy, highp float time, in sampler2D fbm_tex)
{
	return cumulusCoverageFromFBMVal(fbmMix(cumulusCoverageCoords(pos_xy, time), fbm_tex));
}


const float FBM_TEX_RES = 1024.0; // Resolution fbm_tex is created at, see OpenGLEngine::buildTextures().


// Mip level at which to sample fbm_tex, for a field that scales world coordinates by uv_per_metre and whose
// caller takes samples sample_spacing_ws metres apart.  Keeps the field from carrying detail finer than the
// caller can resolve, which would otherwise alias into blocky patches.
float fbmLodForSampleSpacing(float uv_per_metre, float sample_spacing_ws)
{
	return max(0.0, log2(sample_spacing_ws * uv_per_metre * FBM_TEX_RES));
}


// Volumetric coverage with explicit LOD.  Apply the bias before clamping so that dry regions can
// remain empty instead of all receiving the same positive minimum coverage.
float cumulusCoverageLod(highp vec2 pos_xy, highp float time, in sampler2D fbm_tex, float sample_spacing_ws, float coverage_bias)
{
	float lod = fbmLodForSampleSpacing(CUMULUS_COVERAGE_UV_PER_M, sample_spacing_ws);

	float weather = fbmMixLod(cumulusCoverageCoords(pos_xy, time), fbm_tex, lod);
	return clamp(weather * 1.6 - 1.0 + coverage_bias, 0.0, 1.0);
}


// How tall the clouds over a given world-space xy position grow, as a fraction of the layer's thickness.
// Read from a field several times lower in frequency than the coverage, so that a whole group of clouds towers
// together and the next group along stays flat.  Without this every cloud tops out at exactly the same height,
// and a cloud field seen from a distance reads as one flat slab rather than as clouds.
float cumulusTopHeightFrac(highp vec2 pos_xy, highp float time, in sampler2D fbm_tex, float sample_spacing_ws)
{
	highp vec2 p = pos_xy * CUMULUS_TOP_UV_PER_M;
	p.x += time * 0.0007; // Drifts with the layer, at the same 20 m/s.

	float lod = fbmLodForSampleSpacing(CUMULUS_TOP_UV_PER_M, sample_spacing_ws);
	float v = fbmMixLod(vec2(p.x + 8.1234, p.y + 5.6789), fbm_tex, lod);

	return clamp(0.62 + v * 0.5, 0.25, 1.0);
}


//========================= Volumetric cloud directional map =========================
// The volumetric clouds are raymarched once per frame into a lat-long map of world-space directions, so that
// reflective surfaces can look them up without marching anything themselves.  Water evaluates its reflection
// once per sub-sample, so a march there is out of the question.
//
// The map is captured from the camera, so every ray with a given direction gets the same clouds regardless of
// where it started.  That treats the layer as far enough away for only direction to matter, which for clouds a
// kilometre or more up and reflectors within a few hundred metres of the camera is a small error.

// The theta axis is warped to put most of the map's rows near the horizon.  Spacing them evenly wastes nearly
// all of them: water seen from a couple of metres up reflects a band only ten or twenty degrees wide just above
// the horizon, so an evenly spaced 128-row map gives that band about a dozen rows, stretched over half the
// screen - which is what turns reflected clouds into featureless vertical streaks.
// 1.0 = evenly spaced.  Anything above 1 concentrates rows near the horizon, but note that the whole family is
// singular there - dv/dtheta tends to infinity as theta approaches PI/2 - so a reflection off near-horizontal
// water sweeps an unbounded number of rows per unit angle and breaks up into noise no matter how many rows the
// map has.  Measured: raising the map from 512x256 to 4096x2048 changed the result not at all, while dropping
// this from 3.0 to 1.0 removed most of the noise.  Use a warp with bounded derivative if concentrating rows
// near the horizon turns out to be worth it.
const float CLOUD_ENV_MAP_THETA_POWER = 1.0;


float cloudEnvMapThetaForV(float v)
{
	float t = v * 2.0 - 1.0;                                  // [-1, 1], 0 at the horizon
	float s = sign(t) * pow(abs(t), CLOUD_ENV_MAP_THETA_POWER);

	return PI_2 + s * PI_2;
}


float cloudEnvMapVForTheta(float theta)
{
	float s = (theta - PI_2) * (1.0 / PI_2);                  // [-1, 1]
	float t = sign(s) * pow(abs(s), 1.0 / CLOUD_ENV_MAP_THETA_POWER);

	return t * 0.5 + 0.5;
}


// Must match the mapping cloud_frag_shader.glsl inverts when CLOUD_ENV_MAP is set.
vec2 cloudEnvMapCoordsForDir(vec3 dir_ws)
{
	float phi   = fastApproxAtan(dir_ws.y, dir_ws.x); // [-PI, PI]
	float theta = fastApproxACos(dir_ws.z);           // [0, PI]

	return vec2(phi * (0.5 / PI) + 0.5, clamp(cloudEnvMapVForTheta(theta), 0.0, 1.0));
}


// rgb = radiance scattered towards the viewer, a = transmittance, as in the main cloud pass.
// Composite over whatever lies behind with: light = light * result.a + result.rgb.
vec4 sampleCloudEnvMap(vec3 dir_ws, in sampler2D cloud_env_tex)
{
	// Explicit LOD: this is called from the water shader's sub-sample loop, where derivatives are undefined.
	return textureLod(cloud_env_tex, cloudEnvMapCoordsForDir(dir_ws), 0.0);
}


// Beyond this the parallax correction is negligible, and the intersection distances near the horizon grow
// without bound, so the ray is treated as reaching the layer here.
const float CLOUD_ENV_MAP_MAX_PARALLAX_DIST = 40000.0;


// As sampleCloudEnvMap(), but with a cubic B-spline filter, for surfaces that magnify the map enough for bilinear filtering to show the texel grid.
// The 4x4 texel footprint is gathered with 4 bilinear fetches, by placing each fetch between two texels such that the hardware's lerp gives the
// ratio of their B-spline weights (Sigg and Hadwiger, "Fast Third-Order Texture Filtering", GPU Gems 2).
vec4 sampleCloudEnvMapBicubic(vec3 dir_ws, in sampler2D cloud_env_tex)
{
	vec2 tex_res = vec2(textureSize(cloud_env_tex, /*lod=*/0));
	vec2 st = cloudEnvMapCoordsForDir(dir_ws) * tex_res - 0.5; // Texel space, with texel centres at integers.
	vec2 i = floor(st);
	vec2 f = st - i;

	// B-spline weights of the texels at i - 1, i, i + 1 and i + 2.
	vec2 one_minus_f = 1.0 - f;
	vec2 w0 = one_minus_f * one_minus_f * one_minus_f * (1.0 / 6.0);
	vec2 w3 = f * f * f * (1.0 / 6.0);
	vec2 w1 = (2.0 / 3.0) - 0.5 * f * f * (2.0 - f);
	vec2 w2 = 1.0 - w0 - w1 - w3;

	vec2 g0 = w0 + w1;
	vec2 g1 = w2 + w3;
	vec2 uv0 = (i - 0.5 + w1 / g0) / tex_res; // (i - 1 + w1 / g0 + 0.5) / tex_res
	vec2 uv1 = (i + 1.5 + w3 / g1) / tex_res; // (i + 1 + w3 / g1 + 0.5) / tex_res

	// Explicit LOD for the same reason as sampleCloudEnvMap().  Wraps in u and clamps in v, as the map's wrapping modes are set up for.
	return
		g0.y * (g0.x * textureLod(cloud_env_tex, vec2(uv0.x, uv0.y), 0.0) + g1.x * textureLod(cloud_env_tex, vec2(uv1.x, uv0.y), 0.0)) +
		g1.y * (g0.x * textureLod(cloud_env_tex, vec2(uv0.x, uv1.y), 0.0) + g1.x * textureLod(cloud_env_tex, vec2(uv1.x, uv1.y), 0.0));
}


// Direction to look the cloud env map up along for a ray from pos_ws in direction dir_ws, corrected for the map having been captured from a single point.
//
// Looking the map up by direction alone treats the clouds as infinitely far away, so every point on a reflective
// surface sees the same cloud in a given direction.  On water that reads as plainly wrong, and worst where it
// shows most: the bright glints come from tilted wave facets, whose reflected rays are steep enough to reach the
// layer within a couple of kilometres, so a facet a few hundred metres from the camera ends up showing whatever
// is above the camera rather than what is above the facet.  (For a flat surface it barely matters - grazing rays
// reach the layer tens of kilometres out, where the same offset is nothing.)
//
// So intersect the ray with the cloud layer and look up along the direction from the map's own origin to that
// point.  Exact for a sheet of cloud at cloud_layer_mid_z; for a layer of real thickness its middle lines up and
// the top and bottom are progressively less correct.
// layer_z is passed in rather than read from MaterialCommonUniforms because this file is prepended to every
// fragment shader, including ones that don't include that block.
vec3 cloudEnvMapParallaxDir(highp vec3 pos_ws, vec3 dir_ws, highp vec3 map_origin_ws, highp float layer_z)
{
	highp float t = rayPlaneIntersect(pos_ws, dir_ws, layer_z);
	if(!(t > 0.0))
		return dir_ws; // Pointing away from the layer.

	highp vec3 hit_pos = pos_ws + dir_ws * min(t, CLOUD_ENV_MAP_MAX_PARALLAX_DIST);

	return normalize(hit_pos - map_origin_ws);
}


// As sampleCloudEnvMap(), but corrected for the map having been captured from a single point.  See cloudEnvMapParallaxDir().
vec4 sampleCloudEnvMapWithParallax(highp vec3 pos_ws, vec3 dir_ws, highp vec3 map_origin_ws, highp float layer_z, in sampler2D cloud_env_tex)
{
	return sampleCloudEnvMap(cloudEnvMapParallaxDir(pos_ws, dir_ws, map_origin_ws, layer_z), cloud_env_tex);
}


float getCirrusCloudFrac(highp vec3 env_campos_ws, vec3 dir_ws, highp float time, in sampler2D fbm_tex, in sampler2D cirrus_tex)
{
	// Get position ray hits cloud plane
	highp float ray_t = rayPlaneIntersect(env_campos_ws, dir_ws, 6000.0);
	if(ray_t <= 0.0)
		return 0.0;

	highp vec3 hitpos = env_campos_ws + dir_ws * ray_t;
	highp vec2 p = hitpos.xy * 0.0001;
	p.x += time * 0.002;

	highp vec2 coarse_noise_coords = vec2(p.x * 0.16, p.y * 0.20);
	float course_detail = fbmMix(coarse_noise_coords, fbm_tex);

	return max(course_detail * 0.9, 0.f) * texture(cirrus_tex, p).x * 1.5;
}


// return (cloud frac, cumulus_edge)
vec2 getCloudFrac(highp vec3 env_campos_ws, vec3 dir_ws, highp float time, in sampler2D fbm_tex, in sampler2D cirrus_tex)
{
	float cirrus_cloudfrac = getCirrusCloudFrac(env_campos_ws, dir_ws, time, fbm_tex, cirrus_tex);

	float cumulus_cloudfrac = 0.0;
	float cumulus_edge = 0.0;
	{
		highp float cumulus_ray_t = rayPlaneIntersect(env_campos_ws, dir_ws, 1000.0);
		if(cumulus_ray_t > 0.0)
		{
			highp vec3 hitpos = env_campos_ws + dir_ws * cumulus_ray_t;

			float cumulus_val = cumulusCoverage(hitpos.xy, time, fbm_tex);

			cumulus_edge = smoothstep(0.0001, 0.1, cumulus_val) - smoothstep(0.2, 0.6, cumulus_val) * 0.5;

			float dist_factor = 1.f - smoothstep(20000.0, 40000.0, cumulus_ray_t);

			cumulus_cloudfrac = dist_factor * cumulus_val;
		}
	}

	float cloudfrac = max(cirrus_cloudfrac, cumulus_cloudfrac);
	return vec2(cloudfrac, cumulus_edge);
}


float getCumulusTransparencyFactor(highp vec3 pos_ws, vec3 sundir_ws, highp float time, in sampler2D fbm_tex)
{
	// Compute position on cumulus cloud layer
	highp vec3 cum_layer_pos = pos_ws + sundir_ws * (1000.f - pos_ws.z) / sundir_ws.z;

	float cumulus_val = cumulusCoverage(cum_layer_pos.xy, time, fbm_tex);

	float cumulus_trans = max(0.f, 1.f - cumulus_val * 1.4);
	return cumulus_trans;
}


//========================= Irradiance probe atlas =========================
// Probes are stored as octahedral maps packed into a 2D atlas.  Each tile is PROBE_TILE_INTERIOR_RES^2
// interior texels surrounded by a PROBE_TILE_BORDER-texel ring holding wrapped-around copies of interior
// texels, so that a bilinear tap near a tile edge stays within the same probe.
// PROBE_* values are #defined by OpenGLEngine from IrradianceProbes::getShaderPreprocessorDefines().
//
// The whole section is compiled out unless OpenGLEngineSettings::irradiance_probes_support is set, since the
// PROBE_* defines are only emitted in that case.
#if IRRADIANCE_PROBES_SUPPORT

// The octahedral mapping itself is float32x3_to_oct() / oct_to_float32x3() above, which the normal encoding
// already uses.  Both are from Cigolle et al., "A Survey of Efficient Representations for Independent Unit
// Vectors", and are exact inverses of each other.

// Fold an octahedral coordinate that has strayed outside [-1, 1]^2 back onto the octahedron.  Used to give
// the border ring of a tile the directions its wrapped-around interior neighbours have.
vec2 wrapOctCoord(vec2 p)
{
	if(p.x >  1.0) { p.x =  2.0 - p.x; p.y = -p.y; }
	else if(p.x < -1.0) { p.x = -2.0 - p.x; p.y = -p.y; }

	if(p.y >  1.0) { p.y =  2.0 - p.y; p.x = -p.x; }
	else if(p.y < -1.0) { p.y = -2.0 - p.y; p.x = -p.x; }

	return p;
}

// Atlas texture coordinates at which to sample probe 'probe_index' for direction 'dir'.
// The irradiance tiles form a band across the top of the atlas; the depth tiles a band below it.  Columns are
// pitched at PROBE_ATLAS_COLUMN_PITCH in both.
vec2 probeAtlasTexCoords(int probe_index, vec3 dir)
{
	vec2 oct_uv = float32x3_to_oct(dir) * 0.5 + vec2(0.5); // To [0, 1] x [0, 1]

	// Texel position within the tile.  oct_uv = 0 lands on the boundary between the border texel and the
	// first interior texel, which is where the border ring is needed.
	vec2 tile_texel = vec2(float(PROBE_TILE_BORDER)) + oct_uv * float(PROBE_TILE_INTERIOR_RES);

	vec2 tile_origin = vec2(
		float(probe_index % PROBE_ATLAS_PROBES_PER_ROW) * float(PROBE_ATLAS_COLUMN_PITCH),
		float(probe_index / PROBE_ATLAS_PROBES_PER_ROW) * float(PROBE_TILE_RES));

	return (tile_origin + tile_texel) / vec2(float(PROBE_ATLAS_W), float(PROBE_ATLAS_H));
}


vec2 probeDepthAtlasTexCoords(int probe_index, vec3 dir)
{
	vec2 oct_uv = float32x3_to_oct(dir) * 0.5 + vec2(0.5);

	vec2 tile_texel = vec2(float(PROBE_DEPTH_TILE_BORDER)) + oct_uv * float(PROBE_DEPTH_TILE_INTERIOR_RES);

	vec2 tile_origin = vec2(
		float(probe_index % PROBE_ATLAS_PROBES_PER_ROW) * float(PROBE_ATLAS_COLUMN_PITCH),
		float(PROBE_DEPTH_REGION_Y) + float(probe_index / PROBE_ATLAS_PROBES_PER_ROW) * float(PROBE_DEPTH_TILE_RES));

	return (tile_origin + tile_texel) / vec2(float(PROBE_ATLAS_W), float(PROBE_ATLAS_H));
}


// Mean distance and mean squared distance stored for probe 'probe_index' in direction 'dir'.
vec2 sampleProbeDepth(int probe_index, vec3 dir, in sampler2D probe_irradiance_tex)
{
	// textureLod: the probe atlas is allocated with has_mipmaps = false (IrradianceProbes::allocateGLResources()), so
	// lod 0 is the only level, and this is called from the 8-probe loop in sampleIrradianceProbes(), which has a
	// 'continue' in it.  A gradient instruction in a loop that some lanes of the quad leave early has undefined
	// derivatives (D3D warning X3595), and an explicit lod avoids asking for derivatives we have no use for.
	return textureLod(probe_irradiance_tex, probeDepthAtlasTexCoords(probe_index, dir), /*lod=*/0.0).xy;
}

// Set to 0 to go back to plain bilinear, for comparison.
#define PROBE_IRRADIANCE_BICUBIC 1


#if PROBE_IRRADIANCE_BICUBIC

// Cubic B-spline reconstruction of a 2D texture, using 4 bilinear fetches rather than 16 point fetches: each
// pair of adjacent taps is folded into one fetch placed between them, weighted so the hardware's own linear
// blend produces the pair's contribution (Sigg & Hadwiger).
// See also ("Using a a single linearly interpolated sample to evaluate a weighted sum of two texels") https://forwardscattering.org/post/76
//
// tex_coord is in texel space, where texel k's centre is at k + 0.5.
vec3 sampleTextureBSplineBicubic(in sampler2D tex, vec2 tex_coord, vec2 tex_size)
{
	vec2 c = tex_coord - 0.5; // Sample-index space, where texel k sits at integer k.
	vec2 i = floor(c);
	vec2 f = c - i;
	vec2 f2 = f * f;
	vec2 f3 = f2 * f;

	// Uniform cubic B-spline basis over the 4 taps i-1, i, i+1, i+2.  These sum to 1.
	vec2 w0 = -(1.0 / 6.0) * f3 +       0.5 * f2 - 0.5 * f + (1.0 / 6.0);
	vec2 w1 =         0.5  * f3 -             f2           + (2.0 / 3.0);
	vec2 w2 =        -0.5  * f3 +       0.5 * f2 + 0.5 * f + (1.0 / 6.0);
	vec2 w3 =  (1.0 / 6.0) * f3;

	// Pair weights, and the position between each pair at which a bilinear fetch reproduces it.  Neither sum can
	// reach zero over f in [0, 1] - s0 runs 5/6 down to 1/6 and s1 the other way - so the divides are safe.
	vec2 s0 = w0 + w1;
	vec2 s1 = w2 + w3;
	vec2 t0 = (i - 1.0 + w1 / s0 + 0.5) / tex_size;
	vec2 t1 = (i + 1.0 + w3 / s1 + 0.5) / tex_size;

	// textureLod for the same reason as in sampleProbeDepth() above: the only caller is the probe atlas, which has no
	// mip levels, and these fetches sit inside a loop with a 'continue'.
	return
		(textureLod(tex, vec2(t0.x, t0.y), /*lod=*/0.0).xyz * s0.x + textureLod(tex, vec2(t1.x, t0.y), /*lod=*/0.0).xyz * s1.x) * s0.y +
		(textureLod(tex, vec2(t0.x, t1.y), /*lod=*/0.0).xyz * s0.x + textureLod(tex, vec2(t1.x, t1.y), /*lod=*/0.0).xyz * s1.x) * s1.y;
}

#endif // PROBE_IRRADIANCE_BICUBIC


// Cosine-weighted irradiance arriving at a surface with normal 'dir', from probe 'probe_index'.
// Units match the old cosine_env_tex: integral over hemisphere of cosine * incoming radiance * 1.0e-9.
vec3 sampleProbeIrradiance(int probe_index, vec3 dir, in sampler2D probe_irradiance_tex)
{
	// Use bicubic sampling, since linear sampling has some nasty visible artifacts around x=0 and y=0 on the sphere of normals, due to the 45 degree slope of the texels in the 
	// octahedral encoding and the way bilinear sampling works.
#if PROBE_IRRADIANCE_BICUBIC
	// The B-spline reaches taps i-1 .. i+2.  With a 2-texel border the tile texel coordinate runs over
	// [2, 2 + PROBE_TILE_INTERIOR_RES], so the taps span exactly the tile's own texels and never stray into a
	// neighbouring probe - see IRRADIANCE_TILE_BORDER in IrradianceProbes.h.
	return sampleTextureBSplineBicubic(probe_irradiance_tex,
		probeAtlasTexCoords(probe_index, dir) * vec2(float(PROBE_ATLAS_W), float(PROBE_ATLAS_H)),
		vec2(float(PROBE_ATLAS_W), float(PROBE_ATLAS_H)));
#else
	return textureLod(probe_irradiance_tex, probeAtlasTexCoords(probe_index, dir), /*lod=*/0.0).xyz;
#endif
}


// Atlas index of the grid probe at window coordinates 'c'.
// grid_dims: xyz = probe counts along each axis, w = atlas index of the first grid probe.
// base_cell: world cell coordinates of window cell (0, 0, 0).
//
// Slots are assigned toroidally, by world cell modulo the grid dimensions, so that scrolling the window by one
// cell only invalidates the newly exposed slab instead of shifting every probe to a different slot.  Must agree
// with IrradianceProbes::gridProbeIndex().
int probeIndexForGridCoords(ivec3 c, ivec3 base_cell, ivec4 grid_dims)
{
	ivec3 slot = (c + base_cell) % grid_dims.xyz;
	slot += ivec3(lessThan(slot, ivec3(0))) * grid_dims.xyz; // % can be negative in GLSL, as in C.

	return grid_dims.w + (slot.z * grid_dims.y + slot.y) * grid_dims.x + slot.x;
}

// Distance outside the probe volume, in probe spacings, over which the result fades to the global sky probe.
// One spacing is enough to hide the transition without the band reaching so far in that it dilutes the
// outermost probes.
const float PROBE_VOLUME_FADE_BAND = 1.0;

// Irradiance at pos_ws for a surface with normal 'dir', trilinearly interpolated from the 8 grid probes
// surrounding pos_ws.
//
// Outside the volume the 8-tap lookup has nothing to interpolate - the grid coordinates clamp, so it just
// smears the boundary probes outwards, which is only defensible right at the boundary.  So the result fades to
// the global sky probe over PROBE_VOLUME_FADE_BAND, and beyond that the grid is not sampled at all.  Shading
// inside the volume is untouched, since the fade factor is zero there.
//
// dir is in world space.  So is the global sky probe tile - probe_bake_from_cubemap_frag_shader.glsl rotates out
// of cosine_env_tex's sun-aligned frame at bake time - so every tile here is indexed the same way.
// grid_origin: xyz = world space position of grid probe (0, 0, 0), w = probe spacing.
// Weights are accumulated and normalised rather than assumed to sum to 1, because individual probes get
// dropped by the backface and visibility tests.
// sky_fallback: blend to the global sky probe outside the volume.  False during a probe capture, where that sky
// is unoccluded and would be fed back into the grid on every iteration, putting a floor under how dark an
// enclosed space can get.  Fading to zero instead converges from below, which is the safer error.
vec3 sampleProbeGridIrradiance(highp vec3 pos_ws, vec3 dir, highp vec4 grid_origin, ivec4 grid_dims, bool use_visibility, bool sky_fallback, in sampler2D probe_irradiance_tex)
{
	highp float grid_spacing = grid_origin.w;

	highp vec3 grid_coords = (pos_ws - grid_origin.xyz) * (1.0 / grid_spacing);

	ivec3 max_coords = grid_dims.xyz - ivec3(1);

	// Per-axis overshoot past the outermost probe planes, negative when inside.  Taking the length of the
	// positive part gives the Euclidean distance to the volume, so the fade behaves the same across faces,
	// edges and corners.
	vec3 overshoot = max(-grid_coords, grid_coords - vec3(max_coords));
	float dist_outside = length(max(overshoot, vec3(0.0)));

	float sky_blend = clamp(dist_outside * (1.0 / PROBE_VOLUME_FADE_BAND), 0.0, 1.0);

	vec3 sky_probe_irradiance = (sky_blend > 0.0 && sky_fallback) ? sampleProbeIrradiance(GLOBAL_SKY_PROBE_INDEX, dir, probe_irradiance_tex) : vec3(0.0);

	if(sky_blend >= 1.0)
		return sky_probe_irradiance; // Fully outside the band: skip the 8 grid taps and their depth taps.

	vec3 base_coords = floor(grid_coords);
	vec3 frac_coords = grid_coords - base_coords;
	ivec3 base = ivec3(base_coords);

	// World cell of window cell (0,0,0), needed for the toroidal slot mapping.  Derived rather than passed in,
	// since grid_origin is snapped to whole probe spacings.
	highp ivec3 base_cell = ivec3(floor(grid_origin.xyz / grid_spacing + vec3(0.5)));

	vec3 irradiance_sum = vec3(0.0);
	float weight_sum = 0.0;

	// Accumulated without the visibility term, as a fallback for when every probe gets rejected.
	vec3 unweighted_sum = vec3(0.0);
	float unweighted_weight_sum = 0.0;

	for(int i=0; i<8; ++i)
	{
		ivec3 offset = ivec3(i & 1, (i >> 1) & 1, (i >> 2) & 1);

		vec3 axis_weights = mix(vec3(1.0) - frac_coords, frac_coords, vec3(offset));
		float weight = axis_weights.x * axis_weights.y * axis_weights.z;
		if(weight <= 0.0)
			continue;

		ivec3 c = clamp(base + offset, ivec3(0), max_coords);
		int probe_index = probeIndexForGridCoords(c, base_cell, grid_dims);

		vec3 probe_irradiance = sampleProbeIrradiance(probe_index, dir, probe_irradiance_tex);

		unweighted_sum += probe_irradiance * weight;
		unweighted_weight_sum += weight;

		if(use_visibility)
		{
			highp vec3 probe_pos = grid_origin.xyz + vec3(c) * grid_spacing;
			highp vec3 to_probe = probe_pos - pos_ws;
			highp float dist_to_probe = length(to_probe);
			vec3 unit_to_probe = (dist_to_probe > 1.0e-6) ? (to_probe / dist_to_probe) : dir;

			// Probes behind the surface see a different side of it, so fade them out.  Smooth rather than a hard
			// cutoff, otherwise the transition shows up as a seam.
			weight *= square(max(0.0, dot(dir, unit_to_probe)) * 0.5 + 0.5);

			// Chebyshev's inequality bounds the probability that the shading point is further from the probe than
			// whatever the probe can see in this direction - i.e. the probability it is not occluded from it.
			// The depth tile is indexed by direction away from the probe, hence -unit_to_probe.
			vec2 depth_stats = sampleProbeDepth(probe_index, -unit_to_probe, probe_irradiance_tex);
			float mean_dist = depth_stats.x;

			if(dist_to_probe > mean_dist)
			{
				float variance = max(0.0, depth_stats.y - mean_dist * mean_dist);
				float excess = dist_to_probe - mean_dist;
				float chebyshev = variance / (variance + excess * excess);

				weight *= chebyshev * chebyshev * chebyshev; // Cubed to bias hard towards rejecting occluded probes.
			}
		}

		irradiance_sum += probe_irradiance * weight;
		weight_sum += weight;
	}

	// Where every probe was rejected there is nothing sensible to interpolate, so fall back to plain trilinear
	// rather than going black.
	vec3 grid_irradiance;
	if(weight_sum <= 1.0e-6)
		grid_irradiance = (unweighted_weight_sum > 0.0) ? (unweighted_sum * (1.0 / unweighted_weight_sum)) : vec3(0.0);
	else
		grid_irradiance = irradiance_sum * (1.0 / weight_sum);

	return mix(grid_irradiance, sky_probe_irradiance, sky_blend);
}

#endif // IRRADIANCE_PROBES_SUPPORT
