#include "ipc.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <new>
#include <thread>

#if defined(_WIN32)
	#include <windows.h>
#else
	#include <dirent.h>
	#include <fcntl.h>
	#include <poll.h>
	#include <signal.h>
	#include <sys/mman.h>
	#include <sys/socket.h>
	#include <sys/stat.h>
	#include <sys/un.h>
	#include <sys/wait.h>
	#include <unistd.h>
	#include <spawn.h>
	extern char** environ;
#endif

namespace rackvst3 {
namespace ipc {

namespace {

struct FrameHeader {
	uint32_t magic;
	uint16_t version;
	uint16_t type;
	uint32_t requestId;
	uint32_t payloadLength;
	uint32_t reserved;
};

bool setFdBlocking(int fd, bool blocking) {
#if defined(_WIN32)
	(void) fd;
	(void) blocking;
	return true;
#else
	int flags = fcntl(fd, F_GETFL, 0);
	if (flags < 0)
		return false;
	if (blocking)
		flags &= ~O_NONBLOCK;
	else
		flags |= O_NONBLOCK;
	return fcntl(fd, F_SETFL, flags) == 0;
#endif
}

bool waitFd(int fd, short events, int timeoutMs) {
#if defined(_WIN32)
	(void) fd;
	(void) events;
	(void) timeoutMs;
	return false;
#else
	if (timeoutMs < 0)
		timeoutMs = 0;
	struct pollfd pfd;
	pfd.fd = fd;
	pfd.events = events;
	pfd.revents = 0;
	while (true) {
		int result = ::poll(&pfd, 1, timeoutMs);
		if (result < 0 && errno == EINTR)
			continue;
		if (result <= 0)
			return false;
		if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))
			return false;
		return (pfd.revents & events) != 0;
	}
#endif
}

bool writeAllTimeout(int fd, const uint8_t* data, size_t size, int timeoutMs) {
	size_t offset = 0;
	while (offset < size) {
		if (!waitFd(fd, POLLOUT, timeoutMs))
			return false;
#if defined(_WIN32)
		int n = ::send(fd, reinterpret_cast<const char*>(data + offset), static_cast<int>(std::min<size_t>(size - offset, 1u << 20)), 0);
#else
		ssize_t n = ::send(fd, data + offset, std::min<size_t>(size - offset, 1u << 20), MSG_NOSIGNAL);
#endif
		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
				continue;
			return false;
		}
		if (n == 0)
			return false;
		offset += static_cast<size_t>(n);
	}
	return true;
}

bool readAllTimeout(int fd, uint8_t* data, size_t size, int timeoutMs) {
	size_t offset = 0;
	while (offset < size) {
		if (!waitFd(fd, POLLIN, timeoutMs))
			return false;
		ssize_t n = ::recv(fd, data + offset, std::min<size_t>(size - offset, 1u << 20), 0);
		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)
				continue;
			return false;
		}
		if (n == 0)
			return false;
		offset += static_cast<size_t>(n);
	}
	return true;
}

} // namespace

SharedMapping::~SharedMapping() {
	close();
}

bool SharedMapping::create(const std::string& filePath, std::string* error) {
	close();
#if defined(_WIN32)
	(void) filePath;
	if (error)
		*error = "Shared memory IPC is not implemented on Windows yet";
	return false;
#else
	int fd = ::open(filePath.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
	if (fd < 0) {
		// A stale file from a crashed helper may still exist in our private dir.
		fd = ::open(filePath.c_str(), O_RDWR, 0600);
	}
	if (fd < 0) {
		if (error)
			*error = std::string("open shared memory failed: ") + std::strerror(errno);
		return false;
	}
	if (ftruncate(fd, static_cast<off_t>(kShmTotalSize)) != 0) {
		if (error)
			*error = std::string("ftruncate shared memory failed: ") + std::strerror(errno);
		::close(fd);
		return false;
	}
	void* map = ::mmap(nullptr, kShmTotalSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	::close(fd);
	if (map == MAP_FAILED) {
		if (error)
			*error = std::string("mmap shared memory failed: ") + std::strerror(errno);
		return false;
	}
	base = map;
	size = kShmTotalSize;
	path = filePath;
	std::memset(base, 0, kShmTotalSize);
	ShmHeader* h = new (base) ShmHeader();
	h->magic = kShmMagic;
	h->version = kShmVersion;
	h->totalSize = kShmTotalSize;
	return true;
#endif
}

bool SharedMapping::open(const std::string& filePath, std::string* error) {
	close();
#if defined(_WIN32)
	(void) filePath;
	if (error)
		*error = "Shared memory IPC is not implemented on Windows yet";
	return false;
#else
	int fd = ::open(filePath.c_str(), O_RDWR, 0600);
	if (fd < 0) {
		if (error)
			*error = std::string("open shared memory failed: ") + std::strerror(errno);
		return false;
	}
	struct stat st;
	if (fstat(fd, &st) != 0 || static_cast<size_t>(st.st_size) < kShmTotalSize) {
		if (error)
			*error = "shared memory file has unexpected size";
		::close(fd);
		return false;
	}
	void* map = ::mmap(nullptr, kShmTotalSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	::close(fd);
	if (map == MAP_FAILED) {
		if (error)
			*error = std::string("mmap shared memory failed: ") + std::strerror(errno);
		return false;
	}
	base = map;
	size = kShmTotalSize;
	path = filePath;
	ShmHeader* h = header();
	if (h->magic != kShmMagic || h->version != kShmVersion || h->totalSize != kShmTotalSize) {
		if (error)
			*error = "shared memory header mismatch";
		close();
		return false;
	}
	return true;
#endif
}

void SharedMapping::close() {
#if defined(_WIN32)
	base = nullptr;
	size = 0;
	path.clear();
#else
	if (base) {
		::munmap(base, size);
		base = nullptr;
	}
	size = 0;
	path.clear();
#endif
}

bool writeFrame(int fd, const Frame& frame, int timeoutMs) {
	if (fd < 0)
		return false;
	FrameHeader h;
	h.magic = kFrameMagic;
	h.version = kProtocolVersion;
	h.type = frame.type;
	h.requestId = frame.requestId;
	h.payloadLength = static_cast<uint32_t>(frame.payload.size());
	h.reserved = 0;
	if (!writeAllTimeout(fd, reinterpret_cast<const uint8_t*>(&h), sizeof(h), timeoutMs))
		return false;
	if (!frame.payload.empty() &&
	    !writeAllTimeout(fd, frame.payload.data(), frame.payload.size(), timeoutMs))
		return false;
	return true;
}

bool readFrame(int fd, Frame* frame, int timeoutMs) {
	if (fd < 0 || !frame)
		return false;
	FrameHeader h;
	if (!readAllTimeout(fd, reinterpret_cast<uint8_t*>(&h), sizeof(h), timeoutMs))
		return false;
	if (h.magic != kFrameMagic || h.version != kProtocolVersion || h.payloadLength > (64u << 20))
		return false;
	frame->type = h.type;
	frame->requestId = h.requestId;
	frame->payload.resize(h.payloadLength);
	if (h.payloadLength > 0 && !readAllTimeout(fd, frame->payload.data(), h.payloadLength, timeoutMs))
		return false;
	return true;
}

int connectUnixSocket(const std::string& path, int timeoutMs) {
#if defined(_WIN32)
	(void) path;
	(void) timeoutMs;
	return -1;
#else
	int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	struct sockaddr_un addr;
	std::memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (path.size() >= sizeof(addr.sun_path)) {
		::close(fd);
		return -1;
	}
	std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
	while (true) {
		if (::connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0) {
			setFdBlocking(fd, true);
			return fd;
		}
		if (errno != ENOENT && errno != ECONNREFUSED && errno != EAGAIN) {
			::close(fd);
			return -1;
		}
		if (std::chrono::steady_clock::now() >= deadline) {
			::close(fd);
			return -1;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
#endif
}

int listenUnixSocket(const std::string& path, mode_t mode) {
#if defined(_WIN32)
	(void) path;
	(void) mode;
	return -1;
#else
	::unlink(path.c_str());
	int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	struct sockaddr_un addr;
	std::memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (path.size() >= sizeof(addr.sun_path)) {
		::close(fd);
		return -1;
	}
	std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
	if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
		::close(fd);
		return -1;
	}
	::chmod(path.c_str(), mode);
	if (::listen(fd, 4) != 0) {
		::close(fd);
		::unlink(path.c_str());
		return -1;
	}
	return fd;
#endif
}

int acceptUnixSocket(int listenFd, int timeoutMs) {
	if (listenFd < 0)
		return -1;
	if (!waitFd(listenFd, POLLIN, timeoutMs))
		return -1;
#if defined(_WIN32)
	return -1;
#else
	int fd = ::accept(listenFd, nullptr, nullptr);
	if (fd >= 0)
		setFdBlocking(fd, true);
	return fd;
#endif
}

bool createInstanceDir(std::string* dirOut, std::string* error) {
	if (!dirOut)
		return false;
#if defined(_WIN32)
	if (error)
		*error = "IPC instance directory is not implemented on Windows yet";
	return false;
#else
	char templ[] = "/tmp/rackv3-XXXXXX";
	char* made = ::mkdtemp(templ);
	if (!made) {
		if (error)
			*error = std::string("mkdtemp failed: ") + std::strerror(errno);
		return false;
	}
	::chmod(made, 0700);
	*dirOut = made;
	return true;
#endif
}

void removeInstanceDir(const std::string& dir) {
	if (dir.empty())
		return;
	std::error_code ec;
	std::filesystem::remove_all(dir, ec);
}

bool SpawnedProcess::spawn(const std::vector<std::string>& args, const std::vector<std::string>& env, std::string* error) {
#if defined(_WIN32)
	(void) args;
	(void) env;
	if (error)
		*error = "Helper process spawn is not implemented on Windows yet";
	return false;
#else
	if (args.empty()) {
		if (error)
			*error = "empty spawn args";
		return false;
	}
	executable = args[0];
	std::vector<std::string> storage = args;
	std::vector<char*> argv;
	argv.reserve(storage.size() + 1);
	for (std::string& arg : storage)
		argv.push_back(const_cast<char*>(arg.c_str()));
	argv.push_back(nullptr);

	std::vector<std::string> envStorage;
	if (!env.empty()) {
		envStorage.push_back(std::string("PATH=") + (std::getenv("PATH") ? std::getenv("PATH") : "/usr/bin:/bin"));
		const char* userDir = std::getenv("RACK_USER_DIR");
		if (userDir && *userDir)
			envStorage.push_back(std::string("RACK_USER_DIR=") + userDir);
		const char* tempDir = std::getenv("TMPDIR");
		if (tempDir && *tempDir)
			envStorage.push_back(std::string("TMPDIR=") + tempDir);
		for (const std::string& e : env)
			envStorage.push_back(e);
	}
	std::vector<char*> envp;
	if (!envStorage.empty()) {
		envp.reserve(envStorage.size() + 1);
		for (std::string& e : envStorage)
			envp.push_back(const_cast<char*>(e.c_str()));
		envp.push_back(nullptr);
	}

	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);

	pid_t pid = -1;
	int rc = posix_spawn(&pid, argv[0], &actions, nullptr, argv.data(), envStorage.empty() ? environ : envp.data());
	posix_spawn_file_actions_destroy(&actions);
	if (rc != 0) {
		if (error)
			*error = std::string("posix_spawn failed: ") + std::strerror(rc);
		pid = -1;
		return false;
	}
	this->pid = static_cast<int>(pid);
	return true;
#endif
}

bool SpawnedProcess::running() {
	if (pid <= 0)
		return false;
	int status = 0;
#if defined(_WIN32)
	return false;
#else
	pid_t result = ::waitpid(static_cast<pid_t>(pid), &status, WNOHANG);
	if (result == 0)
		return true;
	if (result == static_cast<pid_t>(pid)) {
		pid = -1;
		return false;
	}
	// ECHILD: not our child or already reaped; treat as not running.
	pid = -1;
	return false;
#endif
}

int SpawnedProcess::waitExit(bool block) {
	if (pid <= 0)
		return -1;
	int status = 0;
#if defined(_WIN32)
	(void) block;
	return -1;
#else
	int options = block ? 0 : WNOHANG;
	pid_t result;
	do {
		result = ::waitpid(static_cast<pid_t>(pid), &status, options);
	} while (result < 0 && errno == EINTR);
	if (result == 0)
		return 0;
	if (result < 0)
		return -1;
	pid = -1;
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return -WTERMSIG(status);
	return 0;
#endif
}

void SpawnedProcess::terminate(int graceMs) {
	if (pid <= 0)
		return;
#if !defined(_WIN32)
	::kill(static_cast<pid_t>(pid), SIGTERM);
	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(graceMs);
	while (std::chrono::steady_clock::now() < deadline) {
		if (!running())
			return;
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	kill(9);
#endif
}

bool SpawnedProcess::kill(int signal) {
	if (pid <= 0)
		return false;
#if defined(_WIN32)
	(void) signal;
	return false;
#else
	if (::kill(static_cast<pid_t>(pid), signal) != 0)
		return false;
	if (signal == SIGKILL) {
		int status = 0;
		::waitpid(static_cast<pid_t>(pid), &status, 0);
		pid = -1;
	}
	return true;
#endif
}

} // namespace ipc
} // namespace rackvst3
