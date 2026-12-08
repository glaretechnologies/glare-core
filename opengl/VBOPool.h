/*=====================================================================
VBOPool.h
---------
Copyright Glare Technologies Limited 2025 -
=====================================================================*/
#pragma once


#include "BasicOpenGLTypes.h"
#include <utils/ThreadSafeRefCounted.h>
#include <utils/Reference.h>
#include <utils/Mutex.h>
#include <string>
#include <vector>
class VBO;


/*=====================================================================
VBOPool
-------
For asynchronous mesh geometry uploads.
=====================================================================*/
class VBOPool : public ThreadSafeRefCounted
{
public:
	explicit VBOPool(GLenum buffer_type, bool low_memory_mode);
	~VBOPool();

	// Threadsafe (note: on-demand VBO allocation for size_B > largest pooled size must be called on the OpenGL context thread).
	Reference<VBO> getUnusedVBO(size_t size_B);

	// Threadsafe
	void vboBecameUnused(const Reference<VBO>& vbo);

	size_t getLargestVBOSize() const;

	size_t getTotalMemUsageB() const;
	size_t getUsedMemUsageB() const;
	std::string getDiagnostics() const;

	
	struct VBOInfo
	{
		VBOInfo() : used(false) {}
		Reference<VBO> vbo;
		bool used;
	};
	std::vector<VBOInfo> vbo_infos			GUARDED_BY(mutex);
	mutable Mutex mutex;

	// For fast lookups of VBOs of a particular size.
	struct SizeInfo
	{
		size_t size;
		size_t offset;
	};
	std::vector<SizeInfo> size_info;

private:
	GLenum buffer_type;
	size_t max_on_demand_size_B;
	size_t max_on_demand_in_flight;
	size_t num_on_demand_in_flight			GUARDED_BY(mutex);
	size_t on_demand_mem_usage_B			GUARDED_BY(mutex);
	size_t total_on_demand_allocs			GUARDED_BY(mutex);
};
