/*=====================================================================
PBOPool.h
---------
Copyright Glare Technologies Limited 2025 -
=====================================================================*/
#pragma once


#include <utils/ThreadSafeRefCounted.h>
#include <utils/Reference.h>
#include <utils/Mutex.h>
#include <string>
#include <vector>
class PBO;


/*=====================================================================
PBOPool
-------
For asynchronous texture uploads.

Also tried using a single PBO with a BestFitAllocator, the problem 
is nvidia OpenGL drivers don't seem to signal uploads as completed
until all pending uploads from the buffer have been done.
See 'patches/using single VBO and PBO for async uploads.diff'.
=====================================================================*/
class PBOPool : public ThreadSafeRefCounted
{
public:
	explicit PBOPool(bool low_memory_mode);
	~PBOPool();

	// Threadsafe (note: on-demand PBO allocation for size_B > largest pooled size must be called on the OpenGL context thread).
	Reference<PBO> getUnusedVBO(size_t size_B);

	// Threadsafe
	void pboBecameUnused(Reference<PBO> pbo);

	size_t getLargestPBOSize() const;

	size_t getTotalMemUsageB() const;
	size_t getUsedMemUsageB() const;
	std::string getDiagnostics() const;

private:
	struct PBOInfo
	{
		PBOInfo();
		Reference<PBO> pbo;
		bool used;
	};
	std::vector<PBOInfo> pbo_infos			GUARDED_BY(mutex);
	mutable Mutex mutex;

	// For fast lookups of PBOs of a particular size.
	struct SizeInfo
	{
		size_t size;
		size_t offset;
	};
	std::vector<SizeInfo> size_info;

	size_t max_on_demand_size_B;
	size_t max_on_demand_in_flight;
	size_t num_on_demand_in_flight			GUARDED_BY(mutex);
	size_t on_demand_mem_usage_B			GUARDED_BY(mutex);
	size_t total_on_demand_allocs			GUARDED_BY(mutex);
};
