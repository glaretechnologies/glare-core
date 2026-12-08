/*=====================================================================
PBOPool.cpp
-----------
Copyright Glare Technologies Limited 2025 -
=====================================================================*/
#include "PBOPool.h"


#include "PBO.h"
#include <utils/Lock.h>
#include <utils/StringUtils.h>
#include <utils/ConPrint.h>
#include <utils/RuntimeCheck.h>
#include <tracy/Tracy.hpp>
#include <limits>


static const size_t ON_DEMAND_POOL_INDEX = std::numeric_limits<size_t>::max();


PBOPool::PBOInfo::PBOInfo() : used(false) {}


PBOPool::PBOPool(bool low_memory_mode)
:	max_on_demand_size_B(low_memory_mode ? (32 * 1024 * 1024) : 0),
	max_on_demand_in_flight(low_memory_mode ? 1 : 0),
	num_on_demand_in_flight(0),
	on_demand_mem_usage_B(0),
	total_on_demand_allocs(0)
{
	const bool create_persistently_mapped_buffer = false;

	// In low_memory_mode, keep only small/medium PBOs permanently pooled (<= 1 MB) and allocate temporary on-demand PBOs
	// for rare > 1 MB uploads (up to 32 MB), saving ~49 MB of permanently resident GPU memory.
	// In normal mode (e.g. desktop GPU), pre-allocate the 16 MB and 32 MB PBOs to avoid buffer creation/deletion churn on large 2K/4K textures.
	const int num_4kb   = low_memory_mode ? 4 : 8;
	const int num_16kb  = 2;
	const int num_64kb  = low_memory_mode ? 4 : 6;
	const int num_512kb = 2;
	const int num_1mb   = low_memory_mode ? 2 : 3;

	for(int i=0; i<num_4kb; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(4 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<num_16kb; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(16 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<num_64kb; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(64 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<num_512kb; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(512 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<num_1mb; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(1024 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	if(!low_memory_mode)
	{
		{
			PBOInfo info;
			info.pbo = new PBO(16 * 1024 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
			pbo_infos.push_back(info);
		}
		{
			PBOInfo info;
			info.pbo = new PBO(32 * 1024 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
			pbo_infos.push_back(info);
		}
	}

	size_t prev_PBO_size = std::numeric_limits<size_t>::max();
	size_t total_size = 0;
	for(size_t i=0; i<pbo_infos.size(); ++i)
	{
		pbo_infos[i].pbo->pool_index = i;

		total_size += pbo_infos[i].pbo->getSize();

		if(pbo_infos[i].pbo->getSize() != prev_PBO_size)
			size_info.push_back(SizeInfo({pbo_infos[i].pbo->getSize(), /*offset=*/i}));
		prev_PBO_size = pbo_infos[i].pbo->getSize();
	}
	conPrint("Total PBO pool size: " + uInt32ToStringCommaSeparated((uint32)total_size) + " B (max async " + getNiceByteSize(getLargestPBOSize()) + ")");
}


PBOPool::~PBOPool()
{
	for(size_t i=0; i<pbo_infos.size(); ++i)
	{
		if(pbo_infos[i].pbo->getMappedPtr())
			pbo_infos[i].pbo->unmap();
	}
}


PBORef PBOPool::getUnusedVBO(size_t size_B)
{
	Lock lock(mutex);

	const size_t largest_pooled_size = size_info.empty() ? 0 : size_info.back().size;
	if(size_B <= largest_pooled_size)
	{
		// Work out start index: where we can start searching in pbo_infos for a PBO of sufficient size.
		size_t start_index = pbo_infos.size();
		for(size_t i=0; i<size_info.size(); ++i)
			if(size_info[i].size >= size_B)
			{
				start_index = size_info[i].offset;
				break;
			}

		for(size_t i=start_index; i<pbo_infos.size(); ++i)
		{
			assert(pbo_infos[i].pbo->getSize() >= size_B);
			if(!pbo_infos[i].used)
			{
				pbo_infos[i].used = true;

				return pbo_infos[i].pbo;
			}
		}

		return nullptr;
	}

	// Larger than permanent pooled buffers: allocate a temporary on-demand PBO for this async upload if within limits.
	if(size_B <= max_on_demand_size_B && num_on_demand_in_flight < max_on_demand_in_flight)
	{
		PBORef pbo = new PBO(size_B, /*for upload=*/true, /*create_persistently_mapped_buffer=*/false);
		pbo->pool_index = ON_DEMAND_POOL_INDEX;
		num_on_demand_in_flight++;
		on_demand_mem_usage_B += size_B;
		total_on_demand_allocs++;
		return pbo;
	}

	return nullptr;
}


void PBOPool::pboBecameUnused(Reference<PBO> pbo)
{
	ZoneScoped; // Tracy profiler

	Lock lock(mutex);

	if(pbo->pool_index == ON_DEMAND_POOL_INDEX)
	{
		runtimeCheck(num_on_demand_in_flight > 0);
		runtimeCheck(on_demand_mem_usage_B >= pbo->getSize());
		num_on_demand_in_flight--;
		on_demand_mem_usage_B -= pbo->getSize();
		return; // Caller drops the last Reference<PBO>, freeing the GL buffer immediately.
	}

	runtimeCheck(pbo->pool_index < pbo_infos.size());

	pbo_infos[pbo->pool_index].used = false;
}


size_t PBOPool::getLargestPBOSize() const
{
	const size_t largest_pooled = size_info.empty() ? 0 : size_info.back().size;
	return largest_pooled > max_on_demand_size_B ? largest_pooled : max_on_demand_size_B;
}


size_t PBOPool::getTotalMemUsageB() const
{
	Lock lock(mutex);

	size_t sum = on_demand_mem_usage_B;
	for(size_t i=0; i<pbo_infos.size(); ++i)
		sum += pbo_infos[i].pbo->getSize();
	return sum;
}


size_t PBOPool::getUsedMemUsageB() const
{
	Lock lock(mutex);

	size_t sum = on_demand_mem_usage_B;
	for(size_t i=0; i<pbo_infos.size(); ++i)
		if(pbo_infos[i].used)
			sum += pbo_infos[i].pbo->getSize();
	return sum;
}


std::string PBOPool::getDiagnostics() const
{
	Lock lock(mutex);

	size_t total_B = on_demand_mem_usage_B;
	size_t used_B = on_demand_mem_usage_B;
	size_t num_used = 0;
	for(size_t i=0; i<pbo_infos.size(); ++i)
	{
		const size_t sz = pbo_infos[i].pbo->getSize();
		total_B += sz;
		if(pbo_infos[i].used)
		{
			used_B += sz;
			num_used++;
		}
	}

	std::string s = getMBSizeString(used_B) + " / " + getMBSizeString(total_B) + " (" + toString(num_used) + " / " + toString(pbo_infos.size()) + " pooled used, max async " + getNiceByteSize(getLargestPBOSize()) + ")";
	if(num_on_demand_in_flight > 0 || total_on_demand_allocs > 0)
		s += " [on-demand: " + toString(num_on_demand_in_flight) + " active (" + getMBSizeString(on_demand_mem_usage_B) + "), " + toString(total_on_demand_allocs) + " total]";
	return s;
}
