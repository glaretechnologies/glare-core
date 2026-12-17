
in vec3 position_in;
//in vec3 normal_in;
in vec2 texture_coords_0_in;

//out vec3 normal; // cam (view) space
out vec3 pos_cs;
out vec2 texture_coords;
out vec3 dir_ws;

#if OB_DATA_GPU_RESIDENT

	// The data for all objects is in an SSBO, and per_ob_data_index, which is set for each object drawn, selects the data for this object.
	SSBO_LAYOUT(PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX) readonly buffer PerObjectVertUniforms
	{
		PerObjectVertUniformsStruct per_object_data_array[];
	};
	uniform int per_ob_data_index;
	#define per_object_data per_object_data_array[per_ob_data_index]

#else // else if !OB_DATA_GPU_RESIDENT:

	UBO_LAYOUT(PER_OBJECT_VERT_UBO_BINDING_POINT_INDEX) uniform PerObjectVertUniforms
	{
		PerObjectVertUniformsStruct per_object_data;
	};

#endif

uniform mat4 env_proj_matrix; // proj_matrix, except with an orthographic camera, where it's a narrow perspective projection.  See drawBackgroundEnvMap().


void main()
{
	vec3 pos_ws = (per_object_data.model_matrix * vec4(position_in, 1.0)).xyz;
	vec3 pos_cs_3 = mat3(view_matrix) * pos_ws; // Rotation only, as the env sphere is centred on the camera.
	vec4 clip_pos = env_proj_matrix * vec4(pos_cs_3, 1.0);

	// Set skybox depth to the far plane so that when drawn after opaque geometry with GL_GEQUAL/GL_LEQUAL,
	// hardware Early-Z rejects pixels already covered by the scene.
#if USE_REVERSE_Z
	gl_Position = vec4(clip_pos.xy, 0.0, clip_pos.w);
#else
	gl_Position = vec4(clip_pos.xy, clip_pos.w, clip_pos.w);
#endif

	pos_cs = pos_cs_3;
	dir_ws = pos_ws; // dir from camera to frag (ws)

	texture_coords = texture_coords_0_in;
}
