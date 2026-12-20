/*=====================================================================
InterProcessLock.h
------------------
Copyright Glare Technologies Limited 2026 -
=====================================================================*/
#pragma once


#include "ThreadSafeRefCounted.h"
#include <string>


/*=====================================================================
InterProcessLock
----------------
Acquires an exclusive lock on construction and releases it on destruction.
Processes sharing a resource must use the same lock file and leave it on disk.
=====================================================================*/
class InterProcessLock : public ThreadSafeRefCounted
{
public:
	enum Mode
	{
		Mode_Blocking, // Constructor waits until the lock becomes available, then acquires it.
		Mode_NonBlocking // Constructor returns immediately.  isLocked() is false if the lock was busy.
	};

	// In non-blocking mode, isLocked() returns false if another process holds the lock.
	// Throws glare::Exception on other errors.
	InterProcessLock(const std::string& path, Mode mode);
	~InterProcessLock();

	bool isLocked() const;

private:
	GLARE_DISABLE_COPY(InterProcessLock);

#if defined(_WIN32)
	void* file_handle;
#else
	int fd;
#endif
};
