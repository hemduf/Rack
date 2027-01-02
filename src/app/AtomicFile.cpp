#include "AtomicFile.hpp"

#include <arch.hpp>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#if defined ARCH_WIN
	#define WIN32_LEAN_AND_MEAN
	#include <windows.h>
	#include <io.h>
	#include <fcntl.h>
	#include <process.h>
	#include <sys/stat.h>
	#include <string.hpp>
#else
	#include <fcntl.h>
	#include <unistd.h>
	#include <sys/file.h>
	#include <sys/stat.h>
#endif


namespace rack {
namespace app {
namespace atomicfile {


namespace {


static int atomicGetPid() {
#if defined ARCH_WIN
	return _getpid();
#else
	return (int) getpid();
#endif
}


static std::atomic<unsigned> gTempCounter{0};


static std::string makeTempPath(const std::string& path, unsigned counter) {
	return path + ".tmp." + std::to_string((long long) atomicGetPid()) + "." + std::to_string(counter);
}


#if !defined ARCH_WIN
/** Flushes the directory entry created by rename() so the publish is durable.
Errors are ignored because some filesystems do not support fsync() on a
directory (EINVAL/EBADF/etc.) and the rename itself has already succeeded.
*/
static void fsyncParentDirectory(const std::string& path) {
	std::string dir;
	size_t slash = path.find_last_of('/');
	if (slash == std::string::npos)
		dir = ".";
	else if (slash == 0)
		dir = "/";
	else
		dir = path.substr(0, slash);

	int fd = -1;
	do {
#if defined O_DIRECTORY
		fd = ::open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
#else
		fd = ::open(dir.c_str(), O_RDONLY | O_CLOEXEC);
#endif
	} while (fd < 0 && errno == EINTR);
	if (fd < 0)
		return;
	int rc;
	do {
		rc = ::fsync(fd);
	} while (rc != 0 && errno == EINTR);
	::close(fd);
}
#endif


} // namespace


struct FileLock::Impl {
#if defined ARCH_WIN
	HANDLE handle = INVALID_HANDLE_VALUE;
#else
	int fd = -1;
#endif
	bool locked = false;
};


FileLock::FileLock() {
	impl = new Impl();
}


FileLock::~FileLock() {
	unlock();
	delete impl;
	impl = NULL;
}


bool FileLock::lock(const std::string& path, std::string* error) {
	unlock();
	std::string lockPath = path + ".lock";
#if defined ARCH_WIN
	std::wstring lockPathW = string::UTF8toUTF16(lockPath);
	HANDLE h = CreateFileW(lockPathW.c_str(), GENERIC_READ | GENERIC_WRITE,
		FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (h == INVALID_HANDLE_VALUE) {
		if (error)
			*error = "Could not open lock file: " + lockPath;
		return false;
	}
	OVERLAPPED ov;
	std::memset(&ov, 0, sizeof(ov));
	if (!LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, MAXDWORD, &ov)) {
		CloseHandle(h);
		if (error)
			*error = "Could not acquire lock: " + lockPath;
		return false;
	}
	impl->handle = h;
	impl->locked = true;
	return true;
#else
	int fd = -1;
	do {
		fd = ::open(lockPath.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
	} while (fd < 0 && errno == EINTR);
	if (fd < 0) {
		if (error)
			*error = "Could not open lock file: " + lockPath;
		return false;
	}
	int rc = 0;
	do {
		rc = flock(fd, LOCK_EX);
	} while (rc != 0 && errno == EINTR);
	if (rc != 0) {
		::close(fd);
		if (error)
			*error = "Could not acquire lock: " + lockPath;
		return false;
	}
	impl->fd = fd;
	impl->locked = true;
	return true;
#endif
}


void FileLock::unlock() {
	if (!impl || !impl->locked)
		return;
#if defined ARCH_WIN
	if (impl->handle != INVALID_HANDLE_VALUE) {
		OVERLAPPED ov;
		std::memset(&ov, 0, sizeof(ov));
		UnlockFileEx(impl->handle, 0, MAXDWORD, MAXDWORD, &ov);
		CloseHandle(impl->handle);
		impl->handle = INVALID_HANDLE_VALUE;
	}
#else
	if (impl->fd >= 0) {
		flock(impl->fd, LOCK_UN);
		::close(impl->fd);
		impl->fd = -1;
	}
#endif
	impl->locked = false;
}


bool FileLock::isLocked() const {
	return impl && impl->locked;
}


bool writeFileAtomic(const std::string& path, const std::string& data, std::string* error) {
#if defined ARCH_WIN
	std::wstring pathW = string::UTF8toUTF16(path);
	int fd = -1;
	std::string tmp;
	for (int attempt = 0; attempt < 64; attempt++) {
		unsigned n = gTempCounter.fetch_add(1, std::memory_order_relaxed);
		tmp = makeTempPath(path, n);
		std::wstring tmpW = string::UTF8toUTF16(tmp);
		fd = _wopen(tmpW.c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT,
			_S_IREAD | _S_IWRITE);
		if (fd >= 0)
			break;
		if (errno != EEXIST)
			break;
	}
	if (fd < 0) {
		if (error)
			*error = "Could not create temporary file for: " + path;
		return false;
	}
	bool ok = true;
	size_t offset = 0;
	while (offset < data.size()) {
		size_t remaining = data.size() - offset;
		unsigned chunk = (unsigned) (remaining > (1u << 30) ? (1u << 30) : remaining);
		int n = _write(fd, data.data() + offset, chunk);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			ok = false;
			break;
		}
		if (n == 0) {
			ok = false;
			break;
		}
		offset += (size_t) n;
	}
	if (ok && _commit(fd) != 0)
		ok = false;
	if (_close(fd) != 0)
		ok = false;
	if (!ok) {
		std::wstring tmpW = string::UTF8toUTF16(tmp);
		_wunlink(tmpW.c_str());
		if (error)
			*error = "Could not write temporary file for: " + path;
		return false;
	}
	std::wstring tmpW = string::UTF8toUTF16(tmp);
	if (!MoveFileExW(tmpW.c_str(), pathW.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		_wunlink(tmpW.c_str());
		if (error)
			*error = "Could not publish file: " + path;
		return false;
	}
	return true;
#else
	// Preserve the mode of an existing destination. A brand-new file is created
	// private (0600) regardless of the process umask.
	mode_t targetMode = 0600;
	struct stat destStat;
	if (::stat(path.c_str(), &destStat) == 0)
		targetMode = (mode_t) (destStat.st_mode & 0777);

	std::string tmp;
	int fd = -1;
	for (int attempt = 0; attempt < 64; attempt++) {
		unsigned n = gTempCounter.fetch_add(1, std::memory_order_relaxed);
		tmp = makeTempPath(path, n);
		// Create the temp file with owner-only permissions first so a mode
		// copied from a wider destination never exposes the temp name.
		fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (fd >= 0)
			break;
		if (errno != EEXIST)
			break;
	}
	if (fd < 0) {
		if (error)
			*error = "Could not create temporary file for: " + path;
		return false;
	}
	if (::fchmod(fd, targetMode) != 0) {
		::close(fd);
		::unlink(tmp.c_str());
		if (error)
			*error = "Could not set temporary file permissions for: " + path;
		return false;
	}
	bool ok = true;
	size_t offset = 0;
	while (offset < data.size()) {
		ssize_t n = ::write(fd, data.data() + offset, data.size() - offset);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			ok = false;
			break;
		}
		if (n == 0) {
			ok = false;
			break;
		}
		offset += (size_t) n;
	}
	if (ok && ::fsync(fd) != 0)
		ok = false;
	if (::close(fd) != 0)
		ok = false;
	if (!ok) {
		::unlink(tmp.c_str());
		if (error)
			*error = "Could not write temporary file for: " + path;
		return false;
	}
	if (std::rename(tmp.c_str(), path.c_str()) != 0) {
		::unlink(tmp.c_str());
		if (error)
			*error = "Could not publish file: " + path;
		return false;
	}
	fsyncParentDirectory(path);
	return true;
#endif
}


} // namespace atomicfile
} // namespace app
} // namespace rack
