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


PBOPool::PBOInfo::PBOInfo() : used(false) {}


PBOPool::PBOPool()
{
	const bool create_persistently_mapped_buffer = false;

	for(int i=0; i<8; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(4 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<2; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(16 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<2; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(64 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<4; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(64 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<2; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(512 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}
	
	for(int i=0; i<2; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(1024 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<1; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(1024 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<1; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(16 * 1024 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
	}

	for(int i=0; i<1; ++i)
	{
		PBOInfo info;
		info.pbo = new PBO(32 * 1024 * 1024, /*for upload=*/true, create_persistently_mapped_buffer);
		pbo_infos.push_back(info);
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
	conPrint("Total PBO pool size: " + uInt32ToStringCommaSeparated((uint32)total_size) + " B");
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


void PBOPool::pboBecameUnused(Reference<PBO> pbo)
{
	ZoneScoped; // Tracy profiler

	Lock lock(mutex);

	runtimeCheck(pbo->pool_index < pbo_infos.size());

	pbo_infos[pbo->pool_index].used = false;
}


size_t PBOPool::getTotalMemUsageB() const
{
	Lock lock(mutex);

	size_t sum = 0;
	for(size_t i=0; i<pbo_infos.size(); ++i)
		sum += pbo_infos[i].pbo->getSize();
	return sum;
}


size_t PBOPool::getUsedMemUsageB() const
{
	Lock lock(mutex);

	size_t sum = 0;
	for(size_t i=0; i<pbo_infos.size(); ++i)
		if(pbo_infos[i].used)
			sum += pbo_infos[i].pbo->getSize();
	return sum;
}


std::string PBOPool::getDiagnostics() const
{
	Lock lock(mutex);

	size_t total_B = 0;
	size_t used_B = 0;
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

	return getMBSizeString(used_B) + " / " + getMBSizeString(total_B) + " (" + toString(num_used) + " / " + toString(pbo_infos.size()) + " used, max buf " + getNiceByteSize(getLargestPBOSize()) + ")";
}
