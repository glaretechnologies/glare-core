/*=====================================================================
InterProcessLock.cpp
--------------------
Copyright Glare Technologies Limited 2026 -
=====================================================================*/
#include "InterProcessLock.h"


#if !defined(EMSCRIPTEN)


#include "Exception.h"
#include "PlatformUtils.h"
#include "StringUtils.h"
#if defined(_WIN32)
#include "IncludeWindows.h"
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif


InterProcessLock::InterProcessLock(const std::string& path, Mode mode)
{
#if defined(_WIN32)
	file_handle = CreateFileW(
		/*lpFileName=*/StringUtils::UTF8ToWString(path).c_str(),
		/*dwDesiredAccess=*/GENERIC_READ | GENERIC_WRITE,
		/*dwShareMode=*/FILE_SHARE_READ | FILE_SHARE_WRITE, // Let other processes open the file and contend for the byte-range lock.
		/*lpSecurityAttributes=*/NULL,
		/*dwCreationDisposition=*/OPEN_ALWAYS, // Create the lock file if it doesn't exist.
		/*dwFlagsAndAttributes=*/FILE_ATTRIBUTE_NORMAL,
		/*hTemplateFile=*/NULL);
	if(file_handle == INVALID_HANDLE_VALUE)
		throw glare::Exception("Failed to open lock file '" + path + "': " + PlatformUtils::getLastErrorString());

	// Lock the first byte of the file.  LockFileEx permits locking past the end of an empty file.
	const DWORD flags = LOCKFILE_EXCLUSIVE_LOCK | ((mode == Mode_NonBlocking) ? LOCKFILE_FAIL_IMMEDIATELY : 0);
	OVERLAPPED overlapped = {}; // Offset and OffsetHigh are zero, so lock from byte 0.
	if(!LockFileEx(file_handle, /*dwFlags=*/flags, /*dwReserved=*/0,
		/*nNumberOfBytesToLockLow=*/1, /*nNumberOfBytesToLockHigh=*/0,
		/*lpOverlapped=*/&overlapped))
	{
		const DWORD error = GetLastError();
		CloseHandle(file_handle);
		file_handle = INVALID_HANDLE_VALUE;

		if((mode != Mode_NonBlocking) || (error != ERROR_LOCK_VIOLATION))
			throw glare::Exception("Failed to lock '" + path + "': " + PlatformUtils::getErrorStringForCode(error));
	}
#else
	fd = open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
	if(fd == -1)
		throw glare::Exception("Failed to open lock file '" + path + "': " + PlatformUtils::getLastErrorString());

	const int flags = LOCK_EX | ((mode == Mode_NonBlocking) ? LOCK_NB : 0);
	while(flock(fd, flags) == -1)
	{
		const int error = errno;
		if(error == EINTR)
			continue;

		close(fd);
		fd = -1;

		if((mode != Mode_NonBlocking) || (error != EWOULDBLOCK))
			throw glare::Exception("Failed to lock '" + path + "': " + PlatformUtils::getErrorStringForCode(error));
		return;
	}
#endif
}


InterProcessLock::~InterProcessLock()
{
#if defined(_WIN32)
	if(isLocked())
	{
		OVERLAPPED overlapped = {}; // Unlock the same byte at offset 0.
		UnlockFileEx(file_handle, /*dwReserved=*/0, /*nNumberOfBytesToLockLow=*/1, /*nNumberOfBytesToLockHigh=*/0, &overlapped);
		CloseHandle(file_handle);
	}
#else
	if(isLocked())
		close(fd);
#endif
}


bool InterProcessLock::isLocked() const
{
#if defined(_WIN32)
	return file_handle != INVALID_HANDLE_VALUE;
#else
	return fd != -1;
#endif
}


#endif // !defined(EMSCRIPTEN)
