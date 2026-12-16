
in vec3 position_in;
in vec3 normal_in;

#if SKINNING
in uvec4 joint;
in vec4 weight;
#endif

#if SKINNING
UBO_LAYOUT(JOINT_MATRICES_UBO_BINDING_POINT_INDEX) uniform JointMatrixUniforms
{
	mat4 joint_matrix[256];
};
#endif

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



void main()
{
	vec4 pos_os = per_object_data.dequantise_scale * vec4(position_in.xyz, 1.0) + per_object_data.dequantise_translation;

#if SKINNING
	// See https://www.khronos.org/files/gltf20-reference-guide.pdf
	mat4 skin_matrix =
		weight.x * joint_matrix[int(joint.x & 0xFFu)] +
		weight.y * joint_matrix[int(joint.y & 0xFFu)] +
		weight.z * joint_matrix[int(joint.z & 0xFFu)] +
		weight.w * joint_matrix[int(joint.w & 0xFFu)];

	gl_Position = proj_matrix * (view_matrix * (per_object_data.model_matrix * (skin_matrix * pos_os)));
#else
	gl_Position = proj_matrix * (view_matrix * (per_object_data.model_matrix * pos_os));
#endif
}
