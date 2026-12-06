

uniform sampler2D albedo_texture; // source texture

uniform sampler2D depth_normal_tex; // xyz = cam space normal, w = linear depth, or -1 where no object was drawn.  Written by compute_ssao_frag_shader.glsl.

uniform int blur_x;

in vec2 pos; // [0, 1] x [0, 1]

out vec4 colour_out;


vec3 camSpaceFromScreenSpacePos(vec2 normed_pos_ss, float depth)
{
	return vec3(
		(normed_pos_ss.x - 0.5) * depth * w_over_l,
		(normed_pos_ss.y - 0.5) * depth * h_over_l,
		-depth
	);
}


// See MitchellNetravali.h
float mitchellNetravaliEval(float x)
{
	float B = 1.0f; // max blur
	float C = 0.0f;

	float region_0_a = (float(12)  - B*9  - C*6) * (1.f/6);
	float region_0_b = (float(-18) + B*12 + C*6) * (1.f/6);
	float region_0_d = (float(6)   - B*2       ) * (1.f/6);

	float region_1_a = (-B - C*6)                * (1.f/6);
	float region_1_b = (B*6 + C*30)              * (1.f/6);
	float region_1_c = (B*-12 - C*48)            * (1.f/6);
	float region_1_d = (B*8 + C*24)              * (1.f/6);

	float region_0_f = region_0_a * (x*x*x) + region_0_b * (x*x) + region_0_d;
	float region_1_f = region_1_a * (x*x*x) + region_1_b * (x*x) + region_1_c * x + region_1_d;
	if(x < 1.0)
		return region_0_f;
	else if(x < 2.0)
		return region_1_f;
	else
		return 0.0;
}


// Blurs the SSAO (irradiance) texture.  The specular reflection texture is blurred by ssr_blur_pyramid_frag_shader.glsl.
void main()
{
	ivec2 tex_res = textureSize(albedo_texture, /*mip level*/0);

	ivec2 px_coords = ivec2(int(float(tex_res.x) * pos.x), int(float(tex_res.y) * pos.y));

	vec4 centre_depth_normal = texelFetch(depth_normal_tex, px_coords, /*mip level=*/0); // Read depth and normal at pixel
	float centre_depth = centre_depth_normal.w;
	if(centre_depth < 0.0) // If nothing was drawn here in the prepass:
	{
		// The main pass only uses SSAO texels whose prepass depth matches the fragment depth, so this texel's value is never used.
		colour_out = vec4(0.0, 0.0, 0.0, 1.0);
		return;
	}

	vec3 centre_n_cs = centre_depth_normal.xyz;

	// Compute V_dot_n = |dot(centre_n_cs, normalize(centre_p_cs))|.
	// The camera-space position is:
	//   centre_p_cs = camSpaceFromScreenSpacePos(pos, centre_depth)
	//               = vec3((pos.x - 0.5) * centre_depth * w_over_l,
	//                      (pos.y - 0.5) * centre_depth * h_over_l,
	//                      -centre_depth)
	//               = centre_depth * view_ray,
	// where view_ray = vec3((pos.x - 0.5) * w_over_l, (pos.y - 0.5) * h_over_l, -1.0).
	// Since centre_depth > 0, it cancels out when normalising:
	//   |dot(centre_n_cs, centre_p_cs)| / length(centre_p_cs)
	//     = (centre_depth * |dot(centre_n_cs, view_ray)|) / (centre_depth * length(view_ray))
	//     = |dot(centre_n_cs, view_ray)| / length(view_ray).
	vec3 view_ray = vec3((pos.x - 0.5) * w_over_l, (pos.y - 0.5) * h_over_l, -1.0);
	float V_dot_n = abs(dot(centre_n_cs, view_ray)) * inversesqrt(dot(view_ray, view_ray));
	float depth_thresh = 0.03 * centre_depth / max(0.05, V_dot_n);


	// Precomputed mitchellNetravaliEval(k * (2.0 / 5.0)) for B=1, C=0, radius=5 (k = 0..4).
	const int r = 4;
	const float MN_WEIGHTS[5] = float[](
		0.66666667, // k = 0 (x = 0.0)
		0.53866667, // k = 1 (x = 0.4)
		0.28266667, // k = 2 (x = 0.8)
		0.08533333, // k = 3 (x = 1.2)
		0.01066667  // k = 4 (x = 1.6)
	);

	vec4 val = vec4(0.0);
	float sum_weight = 0.0;
	if(blur_x != 0) // If should blur in x direction:
	{
		int y = px_coords.y;
		int x_begin = max(px_coords.x - r, 0); // Clamp the tap range to the texture, rather than checking each tap.
		int x_end   = min(px_coords.x + r, tex_res.x - 1);
		for(int x = x_begin; x <= x_end; ++x)
		{
			vec4 depth_normal = texelFetch(depth_normal_tex, ivec2(x, y), /*mip level=*/0); // Taps where nothing was drawn have depth -1, so fail the depth similarity test below.
			if((abs(depth_normal.w - centre_depth) < depth_thresh) && (dot(centre_n_cs, depth_normal.xyz) > 0.7)) // If depth and normal are similar:
			{
				float weight = MN_WEIGHTS[abs(x - px_coords.x)];
				val += texelFetch(albedo_texture, ivec2(x, y), /*mip level=*/0) * weight;
				sum_weight += weight;
			}
		}
	}
	else // else if should blur in y direction:
	{
		int x = px_coords.x;
		int y_begin = max(px_coords.y - r, 0); // Clamp the tap range to the texture, rather than checking each tap.
		int y_end   = min(px_coords.y + r, tex_res.y - 1);
		for(int y = y_begin; y <= y_end; ++y)
		{
			vec4 depth_normal = texelFetch(depth_normal_tex, ivec2(x, y), /*mip level=*/0); // Taps where nothing was drawn have depth -1, so fail the depth similarity test below.
			if((abs(depth_normal.w - centre_depth) < depth_thresh) && (dot(centre_n_cs, depth_normal.xyz) > 0.7)) // If depth and normal are similar:
			{
				float weight = MN_WEIGHTS[abs(y - px_coords.y)];
				val += texelFetch(albedo_texture, ivec2(x, y), /*mip level=*/0) * weight;
				sum_weight += weight;
			}
		}
	}

	colour_out = val / sum_weight;
}
