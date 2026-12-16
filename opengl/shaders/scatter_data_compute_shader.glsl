
struct DataUpdateStruct
{
	PerObjectVertUniformsStruct data;

	uint write_index; // location to write data to

	uint padding_0;
	uint padding_1;
	uint padding_2;
};



SSBO_LAYOUT(DATA_UPDATES_SSBO_BINDING_POINT_INDEX) buffer DataUpdate
{
	DataUpdateStruct data_updates[];
};


SSBO_LAYOUT(PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX) buffer PerObjectVertUniforms
{
	PerObjectVertUniformsStruct per_object_data[];
};


layout(local_size_x = /*WORK_GROUP_SIZE*/1, local_size_y = 1, local_size_z = 1) in;

void main()
{
	const uint i = gl_GlobalInvocationID.x;

	per_object_data[data_updates[i].write_index] = data_updates[i].data;
}
