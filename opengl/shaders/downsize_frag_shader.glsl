
uniform sampler2D albedo_texture; // source texture

uniform int dest_xres;
uniform int dest_yres;

in vec2 pos; // [0, 1] x [0, 1]

out vec4 colour_out;


vec4 resolveTextureSample(ivec2 px_coords, ivec2 tex_res)
{
	// Use zero for out of bounds, otherwise bright spots become brighter when on the edge of the screen.
	if(any(greaterThanEqual(px_coords, tex_res)) || any(lessThan(px_coords, ivec2(0,0))))
		return vec4(0.0); // Out of bounds
	else
		return texelFetch(albedo_texture, px_coords, /*mip level=*/0);
}


/*

Note that dest texture xres = ceil(src texture xres / 2)

x = texture sample coordinate
 src texture (xres = 5)

0     0.5    1       1.5      2     2.5      3       3.5     4     4.5      5
-----------------------------------------------------------------------------
|            |                |              |               |              |
|     x      |       x        |      x       |        x      |      x       |


dest texture (xres = ceil(src_xres / 2) = 3)


0           0.5               1             1.5             2.0             2.5            3
--------------------------------------------------------------------------------------------
|                             |                              |                             |
|            x                |              x               |               x             |
 
                                             ^
                                          example

So to get src integer texel coord for dest coord:
Start with dest coord in [0, 1].  Multiply by dest tex width to get in [0, dest_xres] = [0, 3]
multiply by 2, which will result in an integer value, e.g. 1.5 * 2 = 3.  Subtract 0.5 then truncate to integer, giving floor(3 - 0.5)
= floor(2.5) = 2
Texel integer coords 2 and 3 are the ones we want.
*/


void main()
{
	// Get res of source texture
	ivec2 src_res = textureSize(albedo_texture, /*mip level*/0);

	ivec2 px_coords = ivec2(int(pos.x * float(dest_xres) * 2.0 + 0.5), int(pos.y * float(dest_yres) * 2.0 + 0.5));


	vec4 col = vec4(0.0);
	const int r = 2;
	if(px_coords.x >= r && px_coords.x + (r - 1) < src_res.x && px_coords.y >= r && px_coords.y + (r - 1) < src_res.y)
	{
#if DOWNSIZE_FROM_MAIN_BUF
		// Source is nearest-filtered main/OIT/DOF buffer: sum all 16 interior texels without per-tap bounds checks.
		for(int y = -r; y < r; ++y)
		for(int x = -r; x < r; ++x)
			col += texelFetch(albedo_texture, px_coords + ivec2(x, y), /*mip level=*/0);
		col *= (1.0 / 16.0);
#else
		// Source is bilinear-filtered downsize_target_textures[i-1]: 4 hardware-bilinear taps match the 4x4 box filter exactly.
		vec2 inv_src_res = 1.0 / vec2(src_res);
		vec2 base_px = vec2(px_coords);
		col = (
			textureLod(albedo_texture, (base_px + vec2(-1.0, -1.0)) * inv_src_res, 0.0) +
			textureLod(albedo_texture, (base_px + vec2( 1.0, -1.0)) * inv_src_res, 0.0) +
			textureLod(albedo_texture, (base_px + vec2(-1.0,  1.0)) * inv_src_res, 0.0) +
			textureLod(albedo_texture, (base_px + vec2( 1.0,  1.0)) * inv_src_res, 0.0)
		) * 0.25;
#endif
	}
	else
	{
		for(int y=-r; y<r; ++y)
		for(int x=-r; x<r; ++x)
		{
			vec4 texcol = resolveTextureSample(px_coords + ivec2(x, y), src_res);
			col += texcol;
		}
		col *= (1.0 / (float((2 * r) * (2 * r))));
	}

	float av = (col.x + col.y + col.z) * (1.0 / 3.0);

#if DOWNSIZE_FROM_MAIN_BUF
	// Check for NaNs, also only use pixels that are sufficiently bright, to avoid blooming the whole image.
	if(av < 1.0 || isnan(av))
		col = vec4(0.0);
#endif

	colour_out = vec4(col.xyz, 1.0);
}
