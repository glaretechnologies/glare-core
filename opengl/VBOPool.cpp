/*=====================================================================
VBOPool.cpp
-----------
Copyright Glare Technologies Limited 2025 -
=====================================================================*/
#include "VBOPool.h"


#include "VBO.h"
#include "IncludeOpenGL.h"
#include <utils/Lock.h>
#include <utils/StringUtils.h>
#include <utils/ConPrint.h>
#include <utils/RuntimeCheck.h>
#include <limits>


static const size_t ON_DEMAND_POOL_INDEX = std::numeric_limits<size_t>::max();


VBOPool::VBOPool(GLenum buffer_type_, bool low_memory_mode)
:	buffer_type(buffer_type_),
	max_on_demand_size_B(low_memory_mode ? (32 * 1024 * 1024) : 0),
	max_on_demand_in_flight(low_memory_mode ? 1 : 0),
	num_on_demand_in_flight(0),
	on_demand_mem_usage_B(0),
	total_on_demand_allocs(0)
{
	const GLenum usage = GL_STREAM_DRAW;

	const bool create_persistently_mapped_buffer = false;

	// In low_memory_mode, keep only small/medium VBOs permanently pooled (<= 1 MB) and allocate temporary on-demand VBOs
	// for rare > 1 MB uploads (up to 32 MB), saving ~34 MB per pool of permanently resident GPU memory.
	// In normal mode (e.g. desktop GPU), pre-allocate the 32 MB VBO to avoid buffer creation/deletion churn on large meshes.
	const int num_64kb = 4;
	const int num_1mb  = low_memory_mode ? 2 : 4;

	for(int i=0; i<num_64kb; ++i)
	{
		VBOInfo info;
		info.vbo = new VBO(nullptr, 64 * 1024, buffer_type, usage, create_persistently_mapped_buffer);
		vbo_infos.push_back(info);
	}
	
	for(int i=0; i<num_1mb; ++i)
	{
		VBOInfo info;
		info.vbo = new VBO(nullptr, 1024 * 1024, buffer_type, usage, create_persistently_mapped_buffer);
		vbo_infos.push_back(info);
	}

	if(!low_memory_mode)
	{
		VBOInfo info;
		info.vbo = new VBO(nullptr, 32 * 1024 * 1024, buffer_type, usage, create_persistently_mapped_buffer);
		vbo_infos.push_back(info);
	}

	size_t prev_VBO_size = std::numeric_limits<size_t>::max();
	size_t total_size = 0;
	for(size_t i=0; i<vbo_infos.size(); ++i)
	{
		vbo_infos[i].vbo->pool_index = i;

		total_size += vbo_infos[i].vbo->getSize();

		if(vbo_infos[i].vbo->getSize() != prev_VBO_size)
			size_info.push_back(SizeInfo({vbo_infos[i].vbo->getSize(), /*offset=*/i}));
		prev_VBO_size = vbo_infos[i].vbo->getSize();
	}
	conPrint("Total VBO pool size: " + uInt32ToStringCommaSeparated((uint32)total_size) + " B (max async " + getNiceByteSize(getLargestVBOSize()) + ")");
}


VBOPool::~VBOPool()
{
	for(size_t i=0; i<vbo_infos.size(); ++i)
	{
		if(vbo_infos[i].vbo->getMappedPtr())
			vbo_infos[i].vbo->unmap();
	}
}


VBORef VBOPool::getUnusedVBO(size_t size_B)
{
	Lock lock(mutex);

	const size_t largest_pooled_size = size_info.empty() ? 0 : size_info.back().size;
	if(size_B <= largest_pooled_size)
	{
		// Work out start index: where we can start searching in vbo_infos for a VBO of sufficient size.
		size_t start_index = vbo_infos.size();
		for(size_t i=0; i<size_info.size(); ++i)
			if(size_info[i].size >= size_B)
			{
				start_index = size_info[i].offset;
				break;
			}

		for(size_t i=start_index; i<vbo_infos.size(); ++i)
		{
			assert(vbo_infos[i].vbo->getSize() >= size_B);
			if(!vbo_infos[i].used)
			{
				vbo_infos[i].used = true;

				return vbo_infos[i].vbo;
			}
		}

		return nullptr;
	}

	// Larger than permanent pooled buffers: allocate a temporary on-demand VBO for this async upload if within limits.
	if(size_B <= max_on_demand_size_B && num_on_demand_in_flight < max_on_demand_in_flight)
	{
		VBORef vbo = new VBO(nullptr, size_B, buffer_type, GL_STREAM_DRAW, /*create_persistently_mapped_buffer=*/false);
		vbo->pool_index = ON_DEMAND_POOL_INDEX;
		num_on_demand_in_flight++;
		on_demand_mem_usage_B += size_B;
		total_on_demand_allocs++;
		return vbo;
	}

	return nullptr;
}


void VBOPool::vboBecameUnused(const Reference<VBO>& vbo)
{
	Lock lock(mutex);

	if(vbo->pool_index == ON_DEMAND_POOL_INDEX)
	{
		runtimeCheck(num_on_demand_in_flight > 0);
		runtimeCheck(on_demand_mem_usage_B >= vbo->getSize());
		num_on_demand_in_flight--;
		on_demand_mem_usage_B -= vbo->getSize();
		return; // Caller drops the last Reference<VBO>, freeing the GL buffer immediately.
	}

	runtimeCheck(vbo->pool_index < vbo_infos.size());

	vbo_infos[vbo->pool_index].used = false;
}


size_t VBOPool::getLargestVBOSize() const
{
	const size_t largest_pooled = size_info.empty() ? 0 : size_info.back().size;
	return largest_pooled > max_on_demand_size_B ? largest_pooled : max_on_demand_size_B;
}


size_t VBOPool::getTotalMemUsageB() const
{
	Lock lock(mutex);

	size_t sum = on_demand_mem_usage_B;
	for(size_t i=0; i<vbo_infos.size(); ++i)
		sum += vbo_infos[i].vbo->getSize();
	return sum;
}


size_t VBOPool::getUsedMemUsageB() const
{
	Lock lock(mutex);

	size_t sum = on_demand_mem_usage_B;
	for(size_t i=0; i<vbo_infos.size(); ++i)
		if(vbo_infos[i].used)
			sum += vbo_infos[i].vbo->getSize();
	return sum;
}


std::string VBOPool::getDiagnostics() const
{
	Lock lock(mutex);

	size_t total_B = on_demand_mem_usage_B;
	size_t used_B = on_demand_mem_usage_B;
	size_t num_used = 0;
	for(size_t i=0; i<vbo_infos.size(); ++i)
	{
		const size_t sz = vbo_infos[i].vbo->getSize();
		total_B += sz;
		if(vbo_infos[i].used)
		{
			used_B += sz;
			num_used++;
		}
	}

	std::string s = getMBSizeString(used_B) + " / " + getMBSizeString(total_B) + " (" + toString(num_used) + " / " + toString(vbo_infos.size()) + " pooled used, max async " + getNiceByteSize(getLargestVBOSize()) + ")";
	if(num_on_demand_in_flight > 0 || total_on_demand_allocs > 0)
		s += " [on-demand: " + toString(num_on_demand_in_flight) + " active (" + getMBSizeString(on_demand_mem_usage_B) + "), " + toString(total_on_demand_allocs) + " total]";
	return s;
}
