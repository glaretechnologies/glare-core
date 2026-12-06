
in vec3 position_in;
//in vec3 normal_in;
in vec2 texture_coords_0_in;

//out vec3 normal; // cam (view) space
out vec3 pos_cs;
out vec2 texture_coords;
out vec3 dir_ws;

uniform mat4 proj_matrix;
uniform mat4 model_matrix;
uniform mat4 view_matrix;
uniform mat4 normal_matrix;


void main()
{
	vec4 pos_ws_4 = model_matrix * vec4(position_in, 1.0);
	vec4 pos_cs_4 = view_matrix * pos_ws_4;
	vec4 clip_pos = proj_matrix * pos_cs_4;

	// Set skybox depth to the far plane so that when drawn after opaque geometry with GL_GEQUAL/GL_LEQUAL,
	// hardware Early-Z rejects pixels already covered by the scene.
#if USE_REVERSE_Z
	gl_Position = vec4(clip_pos.xy, 0.0, clip_pos.w);
#else
	gl_Position = vec4(clip_pos.xy, clip_pos.w, clip_pos.w);
#endif

	pos_cs = pos_cs_4.xyz;
	dir_ws = pos_ws_4.xyz; // dir from camera to frag (ws)

	texture_coords = texture_coords_0_in;
}
