
// Upsamples the half-resolution volumetric cloud buffer written by cloud_frag_shader.glsl, for blending into the scene colour with
// colour = cloud.rgb + colour * cloud.a.  See OpenGLEngine::doVolumetricCloudPass().
//
// The upsample is depth-aware.  Each half-res pixel traced its ray for one particular full-res pixel - the one
// at twice its coordinates - and stopped at whatever that pixel's depth was.  So a half-res pixel that stopped
// at a nearby rooftop holds a very different amount of cloud from its neighbour that ran on to the horizon, and
// blending the two bilinearly would draw a halo of sky-cloud around every silhouette.  Weighting each of the
// four taps by how well its depth matches this pixel's keeps the cloud on the correct side of the edge.


uniform sampler2D cloud_texture;	// Half resolution.  rgb = in-scattered radiance, a = transmittance.
uniform sampler2D depth_tex;		// Main depth buffer, full resolution.

in vec2 pos; // [0, 1] x [0, 1]

out vec4 colour_out;


// Distance at which two samples are considered to be on different surfaces, as a fraction of the distance to
// the nearer of them.
const float DEPTH_MISMATCH_TOLERANCE = 0.01;


highp float linearDistAtTexel(ivec2 px)
{
	highp float depth_val = texelFetch(depth_tex, px, /*mip level=*/0).x;

	// Sky pixels are at an effectively infinite distance; clamp so that two of them compare as equal rather
	// than as inf - inf.
	return min(getDepthFromDepthTextureValue(near_clip_dist, depth_val), 1.0e9); // getDepthFrom... is in frag_utils.glsl
}


void main()
{
	ivec2 full_res = textureSize(depth_tex, /*mip level=*/0);
	ivec2 half_res = textureSize(cloud_texture, /*mip level=*/0);
	ivec2 px = ivec2(gl_FragCoord.xy);

	// Position of this pixel in half-res texel-centre units, so that flooring gives the lower-left of the four
	// taps to blend between.
	vec2 half_coords = (vec2(px) + vec2(0.5)) * 0.5 - vec2(0.5);
	ivec2 base = ivec2(floor(half_coords));
	vec2 frac = half_coords - vec2(base);

	ivec2 max_half = half_res - ivec2(1);
	ivec2 tap00 = clamp(base,               ivec2(0), max_half);
	ivec2 tap10 = clamp(base + ivec2(1, 0), ivec2(0), max_half);
	ivec2 tap01 = clamp(base + ivec2(0, 1), ivec2(0), max_half);
	ivec2 tap11 = clamp(base + ivec2(1, 1), ivec2(0), max_half);

	vec4 c00 = texelFetch(cloud_texture, tap00, /*mip level=*/0);
	vec4 c10 = texelFetch(cloud_texture, tap10, /*mip level=*/0);
	vec4 c01 = texelFetch(cloud_texture, tap01, /*mip level=*/0);
	vec4 c11 = texelFetch(cloud_texture, tap11, /*mip level=*/0);

	// If all 4 surrounding half-res taps have transmittance 1 (no cloud hit / occluded by foreground geometry),
	// blending (0,0,0,1) is a no-op: discard to skip all 5 full-res depth fetches and 4x MSAA blend writes.
	if(min(min(c00.a, c10.a), min(c01.a, c11.a)) >= 0.99999)
		discard;

	highp float linear_dist = linearDistAtTexel(px);
	ivec2 max_full = full_res - ivec2(1);

	float w00_b = (1.0 - frac.x) * (1.0 - frac.y);
	float w10_b =        frac.x  * (1.0 - frac.y);
	float w01_b = (1.0 - frac.x) *        frac.y;
	float w11_b =        frac.x  *        frac.y;

	highp float d00 = linearDistAtTexel(min(tap00 * 2, max_full));
	highp float d10 = linearDistAtTexel(min(tap10 * 2, max_full));
	highp float d01 = linearDistAtTexel(min(tap01 * 2, max_full));
	highp float d11 = linearDistAtTexel(min(tap11 * 2, max_full));

	float w00 = w00_b / (abs(d00 - linear_dist) / max(min(d00, linear_dist), 1.0) + DEPTH_MISMATCH_TOLERANCE);
	float w10 = w10_b / (abs(d10 - linear_dist) / max(min(d10, linear_dist), 1.0) + DEPTH_MISMATCH_TOLERANCE);
	float w01 = w01_b / (abs(d01 - linear_dist) / max(min(d01, linear_dist), 1.0) + DEPTH_MISMATCH_TOLERANCE);
	float w11 = w11_b / (abs(d11 - linear_dist) / max(min(d11, linear_dist), 1.0) + DEPTH_MISMATCH_TOLERANCE);

	colour_out = (c00 * w00 + c10 * w10 + c01 * w01 + c11 * w11) / (w00 + w10 + w01 + w11); // rgb = in-scattered radiance, a = transmittance.
}
