
uniform sampler2D albedo_texture;
uniform int x_blur;

in vec2 pos; // [0, 1] x [0, 1]

out vec4 colour_out;

void main()
{
	// See code in OpenGLEngine::doBloomPostProcess() that generates the 17-tap Gaussian weights (-8..+8).
	// Paired into 9 linear-sampling taps (w_ab = w_a + w_b, o_ab = (a*w_a + b*w_b) / w_ab), mathematically identical
	// using hardware bilinear filtering on downsize_target_textures and blur_target_textures_x.
	const float w0  = 0.1596759408712387;
	const float w12 = 0.2633480057120323;
	const float w34 = 0.1221184916794300;
	const float w56 = 0.03057316225022078;
	const float w78 = 0.004122372542042285;

	const float o12 = 1.4402863653226502;
	const float o34 = 3.3635474518456760;
	const float o56 = 5.2931778223003760;
	const float o78 = 7.2314752198532790;

	vec2 step_dir = (x_blur == 1)
		? vec2(1.0 / float(textureSize(albedo_texture, 0).x), 0.0)
		: vec2(0.0, 1.0 / float(textureSize(albedo_texture, 0).y));

	vec4 col = textureLod(albedo_texture, pos, 0.0) * w0;
	col += (textureLod(albedo_texture, pos + step_dir * o12, 0.0) + textureLod(albedo_texture, pos - step_dir * o12, 0.0)) * w12;
	col += (textureLod(albedo_texture, pos + step_dir * o34, 0.0) + textureLod(albedo_texture, pos - step_dir * o34, 0.0)) * w34;
	col += (textureLod(albedo_texture, pos + step_dir * o56, 0.0) + textureLod(albedo_texture, pos - step_dir * o56, 0.0)) * w56;
	col += (textureLod(albedo_texture, pos + step_dir * o78, 0.0) + textureLod(albedo_texture, pos - step_dir * o78, 0.0)) * w78;

	colour_out = col;
}
