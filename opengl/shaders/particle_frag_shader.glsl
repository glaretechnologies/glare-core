/*
Shades one particle billboard.  See ParticleRenderer.cpp.

The parameters follow OpenGLMaterial: an albedo lit by the sun and sky, an opacity, and an emitted radiance.  The output
is premultiplied by coverage and blended with the "over" operator, src + dst * (1 - src_alpha), so a particle with zero
opacity just adds its emission to what's behind it.

The particle is shaded as a sphere: the billboard corner gives the normal, so lit particles are brighter on their
sunward side, and the sky lighting comes from the sky in the direction of that normal.

Built by OpenGLEngine::buildParticleDrawProgram(), with the engine's preprocessor defines, MaterialCommonUniforms and
frag_utils.glsl ahead of this.
*/
precision highp float;


in vec2 corner;
in float age_frac;
in vec3 pos_ws;
in vec3 pos_cs;

uniform vec4 start_albedo_alpha; // Linear sRGB albedo, and opacity in w, at birth.
uniform vec4 end_albedo_alpha; // ... and at death.
uniform vec3 start_emission; // Linear sRGB spectral radiance * 1.0e-9 - the same units as OpenGLMaterial emission_linear_rgb * emission_scale - at birth.
uniform vec3 end_emission; // ... and at death.
uniform int use_texture; // Non-zero if the particle is drawn as diffuse_tex, rather than as a round blob.

uniform sampler2D diffuse_tex; // Linear sRGB colour, and coverage in alpha.  Only read when use_texture is non-zero.

uniform sampler2DShadow dynamic_depth_tex;
uniform sampler2DShadow static_depth_tex;
uniform samplerCube cosine_env_tex;
uniform sampler2D fbm_tex;

out vec4 colour_out;


void main()
{
	// Radial falloff, so a particle reads as a soft round blob without needing a texture.  Squared rather than linear
	// falloff: its derivative reaches zero at the rim as well, so there's no visible edge where the quad ends.
	float r2 = dot(corner, corner);
	float falloff = max(0.0, 1.0 - r2);
	falloff *= falloff;

	// A textured particle takes its shape from the texture's alpha instead, and its RGB tints both albedo and emission.
	// Image data is uploaded top row first, so the top row of the image is at texture coordinate t = 0 (no tex_matrix flip here, unlike materials).
	// corner.y = 1 is the top of the billboard.
	vec3 tex_col = vec3(1.0);
	if(use_texture != 0)
	{
		vec4 texel = texture(diffuse_tex, vec2(0.5 + 0.5 * corner.x, 0.5 - 0.5 * corner.y));
		tex_col = texel.rgb;
		falloff = texel.a;
	}

	vec4 albedo_alpha = mix(start_albedo_alpha, end_albedo_alpha, age_frac);
	albedo_alpha.xyz *= tex_col;
	float alpha = albedo_alpha.w;

	vec3 col = mix(start_emission, end_emission, age_frac) * tex_col; // Emission isn't scaled by opacity: a fully transparent particle still glows.

	// age_frac is the same over the whole billboard, so this branch is too, and the texture lookups inside it have valid derivatives.
	if(alpha > 0.0)
	{
		vec3 normal_cs = vec3(corner, sqrt(max(0.0, 1.0 - r2)));
		vec3 normal_ws = normal_cs * mat3(frag_view_matrix); // v * M = transpose(M) * v, which takes camera space to world space as the view rotation is orthonormal.

#if SHADOW_MAPPING
		vec3 shadow_tex_coords[NUM_DEPTH_TEXTURES];
		for(int i = 0; i < NUM_DEPTH_TEXTURES; ++i)
			shadow_tex_coords[i] = (frag_shadow_texture_matrix[i] * vec4(pos_ws, 1.0)).xyz;

		float sun_vis_factor = getShadowMappingSunVisFactorFast(shadow_tex_coords, dynamic_depth_tex, static_depth_tex, pos_cs);
#else
		float sun_vis_factor = 1.0;
#endif

#if RENDER_CLOUD_SHADOWS
		if(((mat_common_flags & CLOUD_SHADOWS_FLAG) != 0) && (pos_ws.z < 1000.0))
			sun_vis_factor *= getCumulusTransparencyFactor(pos_ws, sundir_ws.xyz, time, fbm_tex);
#endif

		vec3 sun_light = sun_spec_rad_times_solid_angle.xyz * sun_vis_factor; // Sun spectral radiance multiplied by solid angle.
		float sun_cos = max(0.0, dot(normal_cs, sundir_cs.xyz));

		// cosine_env_tex assumes the sun is in the +x direction, so rotate the normal accordingly.
		float neg_env_phi = -env_phi;
		vec3 rot_norm = vec3(
			cos(neg_env_phi) * normal_ws.x - sin(neg_env_phi) * normal_ws.y,
			sin(neg_env_phi) * normal_ws.x + cos(neg_env_phi) * normal_ws.y,
			normal_ws.z
		);
		vec3 sky_irradiance = texture(cosine_env_tex, rot_norm).xyz; // Integral over hemisphere of cosine * incoming radiance from sky * 1.0e-9.

		// Lambertian, premultiplied by opacity.
		col += albedo_alpha.xyz * (sky_irradiance + sun_light * sun_cos) * (alpha * (1.0 / 3.141592653589793));
	}

#if DEPTH_FOG
	// Aerial perspective, as for other geometry.  The in-scattered light only replaces the occluding part of the particle,
	// so it is premultiplied by opacity too.
	float dist = max(0.0, -pos_cs.z);
	vec3 transmission = exp(air_scattering_coeffs.xyz * -dist);
	col = col * transmission + sun_and_sky_av_spec_rad.xyz * (1.0 - transmission) * alpha;
#endif

#if !DO_POST_PROCESSING
	col = toNonLinear(col);
#endif

	colour_out = vec4(col * falloff, alpha * falloff);
}
