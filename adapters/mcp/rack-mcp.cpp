// rack-mcp: stdio <-> TCP bridge for the in-process Rack MCP server.
//
// MCP clients launch this program as a stdio MCP server. It discovers the
// running Rack standalone instance via <Rack user dir>/mcp.json (or
// RACK_MCP_DISCOVERY / RACK_MCP_PORT + RACK_MCP_TOKEN), authenticates, then
// forwards newline-delimited JSON-RPC 2.0 messages between stdin/stdout and
// the Rack process.
//
// Usage:
//   rack-mcp [--discovery PATH] [--port PORT] [--token TOKEN]
// Env:
//   RACK_MCP_DISCOVERY, RACK_MCP_PORT, RACK_MCP_TOKEN, RACK_MCP_WAIT_MS

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
	#define WIN32_LEAN_AND_MEAN
	#include <winsock2.h>
	#include <ws2tcpip.h>
	#include <windows.h>
	typedef SOCKET Socket;
	static const Socket kInvalidSocket = INVALID_SOCKET;
	static void closeSocket(Socket s) { if (s != INVALID_SOCKET) closesocket(s); }
	static void shutdownSocket(Socket s) { if (s != INVALID_SOCKET) shutdown(s, SD_BOTH); }
#else
	#include <sys/types.h>
	#include <sys/socket.h>
	#include <netinet/in.h>
	#include <arpa/inet.h>
	#include <unistd.h>
	#include <errno.h>
	#include <poll.h>
	#include <dirent.h>
	typedef int Socket;
	static const Socket kInvalidSocket = -1;
	static void closeSocket(Socket s) { if (s >= 0) ::close(s); }
	static void shutdownSocket(Socket s) { if (s >= 0) shutdown(s, SHUT_RDWR); }
#endif

namespace {


static const size_t kMaxBridgeLineBytes = 32u * 1024u * 1024u;
static const size_t kMaxDiscoveryBytes = 64u * 1024u;


static std::string readFileLimited(const std::string& path, size_t maxBytes) {
	std::ifstream in(path, std::ios::binary);
	if (!in)
		return "";
	std::string out;
	char buf[4096];
	while (in) {
		in.read(buf, sizeof(buf));
		std::streamsize n = in.gcount();
		if (n <= 0)
			continue;
		if (out.size() + (size_t) n > maxBytes)
			return "";
		out.append(buf, (size_t) n);
	}
	if (in.bad())
		return "";
	return out;
}


static std::string escapeJsonString(const std::string& text) {
	std::string out;
	out.reserve(text.size() + 8);
	static const char hex[] = "0123456789abcdef";
	for (size_t i = 0; i < text.size(); i++) {
		unsigned char c = (unsigned char) text[i];
		switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\b': out += "\\b"; break;
			case '\f': out += "\\f"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20) {
					out += "\\u00";
					out += hex[(c >> 4) & 0xf];
					out += hex[c & 0xf];
				}
				else {
					out += (char) c;
				}
				break;
		}
	}
	return out;
}


static std::string defaultDiscoveryPath() {
	const char* envDiscovery = std::getenv("RACK_MCP_DISCOVERY");
	if (envDiscovery && *envDiscovery)
		return envDiscovery;
	const char* envUser = std::getenv("RACK_USER_DIR");
	if (envUser && *envUser) {
		std::string dir = envUser;
		if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
			dir += "/";
		return dir + "mcp.json";
	}
#if defined(_WIN32)
	const char* localAppData = std::getenv("LOCALAPPDATA");
	if (localAppData && *localAppData) {
		std::string dir = localAppData;
		dir += "\\Rack2\\";
		return dir + "mcp.json";
	}
	return "mcp.json";
#elif defined(__APPLE__)
	const char* home = std::getenv("HOME");
	if (home && *home) {
		std::string dir = home;
		dir += "/Library/Application Support/Rack2/";
		return dir + "mcp.json";
	}
	return "mcp.json";
#else
	const char* xdg = std::getenv("XDG_DATA_HOME");
	const char* home = std::getenv("HOME");
	std::string base;
	if (xdg && *xdg)
		base = xdg;
	else if (home && *home)
		base = std::string(home) + "/.local/share";
	else
		base = ".";
	return base + "/Rack2/mcp.json";
#endif
}


static std::string directoryOfPath(const std::string& path) {
	size_t pos = path.find_last_of("/\\");
	if (pos == std::string::npos)
		return ".";
	if (pos == 0)
		return path.substr(0, 1);
	return path.substr(0, pos);
}


static std::string joinPath(const std::string& dir, const std::string& name) {
	if (dir.empty())
		return name;
	char last = dir.back();
	if (last == '/' || last == '\\')
		return dir + name;
#if defined(_WIN32)
	return dir + "\\" + name;
#else
	return dir + "/" + name;
#endif
}


static bool fileNameIsPluginDiscovery(const std::string& name) {
	if (name.size() <= 11)
		return false;
	if (name.compare(0, 4, "mcp-") != 0)
		return false;
	if (name.compare(name.size() - 5, 5, ".json") != 0)
		return false;
	// Exclude temporary files such as mcp-....json.tmp....json
	if (name.find(".tmp.") != std::string::npos)
		return false;
	return true;
}


/** Lists mcp.json and per-instance mcp-*.json discovery candidates in the
user directory. If `explicitPath` is true, only that path is returned.
*/
static std::vector<std::string> discoveryCandidates(const std::string& defaultPath, bool explicitPath) {
	std::vector<std::string> out;
	if (explicitPath) {
		std::ifstream exactIn(defaultPath, std::ios::binary);
		if (exactIn.good()) {
			out.push_back(defaultPath);
			return out;
		}
		// In plugin mode RACK_MCP_DISCOVERY is suffixed per instance; scan
		// sibling <stem>-*.json files so a shared environment path works.
		std::string dir = directoryOfPath(defaultPath);
		std::string base = defaultPath;
		size_t slash = base.find_last_of("/\\");
		if (slash != std::string::npos)
			base = base.substr(slash + 1);
		std::string stem = base;
		if (stem.size() > 5 && stem.compare(stem.size() - 5, 5, ".json") == 0)
			stem = stem.substr(0, stem.size() - 5);
		std::string prefix = stem + "-";
		std::vector<std::string> names;
#if defined(_WIN32)
		std::string pattern = joinPath(dir, prefix + "*.json");
		WIN32_FIND_DATAA data;
		HANDLE find = FindFirstFileA(pattern.c_str(), &data);
		if (find != INVALID_HANDLE_VALUE) {
			do {
				if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
					names.push_back(data.cFileName);
			} while (FindNextFileA(find, &data));
			FindClose(find);
		}
#else
		DIR* d = opendir(dir.c_str());
		if (d) {
			struct dirent* entry = NULL;
			while ((entry = readdir(d)) != NULL)
				names.push_back(entry->d_name);
			closedir(d);
		}
#endif
		std::sort(names.begin(), names.end());
		for (const std::string& name : names) {
			if (name.compare(0, prefix.size(), prefix) != 0)
				continue;
			if (name.size() <= 5 || name.compare(name.size() - 5, 5, ".json") != 0)
				continue;
			if (name.find(".tmp.") != std::string::npos)
				continue;
			out.push_back(joinPath(dir, name));
		}
		if (out.empty())
			out.push_back(defaultPath);
		return out;
	}
	std::ifstream defaultIn(defaultPath, std::ios::binary);
	if (defaultIn.good())
		out.push_back(defaultPath);
	std::string dir = directoryOfPath(defaultPath);
	std::vector<std::string> names;
#if defined(_WIN32)
	std::string pattern = joinPath(dir, "mcp-*.json");
	WIN32_FIND_DATAA data;
	HANDLE find = FindFirstFileA(pattern.c_str(), &data);
	if (find != INVALID_HANDLE_VALUE) {
		do {
			if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
				names.push_back(data.cFileName);
		} while (FindNextFileA(find, &data));
		FindClose(find);
	}
#else
	DIR* d = opendir(dir.c_str());
	if (d) {
		struct dirent* entry = NULL;
		while ((entry = readdir(d)) != NULL)
			names.push_back(entry->d_name);
		closedir(d);
	}
#endif
	std::sort(names.begin(), names.end());
	for (const std::string& name : names) {
		if (!fileNameIsPluginDiscovery(name))
			continue;
		out.push_back(joinPath(dir, name));
	}
	if (out.empty())
		out.push_back(defaultPath);
	return out;
}


/** Finds `"key" : "..."` in a small JSON object and unescapes basic escapes. */
static bool extractJsonString(const std::string& json, const std::string& key, std::string* out) {
	std::string needle = "\"" + key + "\"";
	size_t pos = json.find(needle);
	if (pos == std::string::npos)
		return false;
	pos = json.find(':', pos + needle.size());
	if (pos == std::string::npos)
		return false;
	pos++;
	while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\n' || json[pos] == '\r'))
		pos++;
	if (pos >= json.size() || json[pos] != '"')
		return false;
	pos++;
	std::string value;
	bool closed = false;
	while (pos < json.size()) {
		char c = json[pos++];
		if (c == '"') {
			closed = true;
			break;
		}
		if (c == '\\' && pos < json.size()) {
			char e = json[pos++];
			switch (e) {
				case 'n': value += '\n'; break;
				case 'r': value += '\r'; break;
				case 't': value += '\t'; break;
				case 'b': value += '\b'; break;
				case 'f': value += '\f'; break;
				case '"': value += '"'; break;
				case '\\': value += '\\'; break;
				case '/': value += '/'; break;
				default: value += e; break;
			}
		}
		else {
			value += c;
		}
	}
	if (!closed)
		return false;
	if (out)
		*out = value;
	return true;
}


static bool extractJsonInt(const std::string& json, const std::string& key, int* out) {
	std::string needle = "\"" + key + "\"";
	size_t pos = json.find(needle);
	if (pos == std::string::npos)
		return false;
	pos = json.find(':', pos + needle.size());
	if (pos == std::string::npos)
		return false;
	pos++;
	while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == '\n' || json[pos] == '\r'))
		pos++;
	char* end = nullptr;
	long v = std::strtol(json.c_str() + pos, &end, 10);
	if (end == json.c_str() + pos)
		return false;
	if (out)
		*out = (int) v;
	return true;
}


static bool sendAll(Socket s, const std::string& data) {
	size_t offset = 0;
	auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (offset < data.size()) {
#if defined(__linux__)
		int flags = MSG_NOSIGNAL;
#else
		int flags = 0;
#endif
		int n = (int) send(s, data.data() + offset, (int) std::min<size_t>(data.size() - offset, 1 << 20), flags);
		if (n > 0) {
			offset += (size_t) n;
			continue;
		}
		bool retry = false;
		if (n < 0) {
#if defined(_WIN32)
			int err = WSAGetLastError();
			retry = (err == WSAEWOULDBLOCK || err == WSAETIMEDOUT || err == WSAEINTR);
#else
			retry = (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
#endif
		}
		if (!retry)
			return false;
		if (std::chrono::steady_clock::now() >= deadline)
			return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return true;
}


static bool readLine(Socket s, std::string* buffer, std::string* lineOut, size_t* scanFrom = nullptr) {
	size_t localScan = 0;
	size_t* scan = scanFrom ? scanFrom : &localScan;
	while (true) {
		if (buffer->size() > kMaxBridgeLineBytes)
			return false;
		if (*scan > buffer->size())
			*scan = 0;
		size_t nl = buffer->find('\n', *scan);
		if (nl != std::string::npos) {
			if (nl > kMaxBridgeLineBytes)
				return false;
			std::string line = buffer->substr(0, nl);
			buffer->erase(0, nl + 1);
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			*lineOut = line;
			*scan = 0;
			return true;
		}
		size_t scanned = buffer->size();
		char tmp[4096];
		int n = (int) recv(s, tmp, sizeof(tmp), 0);
		if (n > 0) {
			buffer->append(tmp, n);
			if (buffer->size() > kMaxBridgeLineBytes)
				return false;
			*scan = scanned;
			continue;
		}
		if (n == 0)
			return false;
#if defined(_WIN32)
		int err = WSAGetLastError();
		if (err == WSAETIMEDOUT || err == WSAEWOULDBLOCK)
			return false;
		if (err == WSAEINTR)
			continue;
#else
		if (errno == EAGAIN || errno == EWOULDBLOCK)
			return false;
		if (errno == EINTR)
			continue;
#endif
		return false;
	}
}


struct Endpoint {
	int port = 0;
	std::string token;
	int pid = 0;
	std::string instanceId;
	std::string discoveryPath;
};


static bool loadEndpoint(const std::string& discoveryPath, Endpoint* out, std::string* error) {
	int envPort = 0;
	const char* envPortStr = std::getenv("RACK_MCP_PORT");
	if (envPortStr && *envPortStr) {
		int p = std::atoi(envPortStr);
		if (p > 0 && p <= 65535)
			envPort = p;
	}
	const char* envToken = std::getenv("RACK_MCP_TOKEN");
	if (envPort > 0 && envToken && *envToken) {
		std::string token = envToken;
		if (token.size() > 1024) {
			if (error)
				*error = "RACK_MCP_TOKEN is too long";
			return false;
		}
		out->port = envPort;
		out->token = token;
		return true;
	}
	std::string json = readFileLimited(discoveryPath, kMaxDiscoveryBytes);
	if (json.empty()) {
		if (envPort > 0) {
			out->port = envPort;
			out->token = envToken ? envToken : "";
			return true;
		}
		if (error)
			*error = "Rack MCP discovery file not found: " + discoveryPath + " (start Rack with MCP enabled)";
		return false;
	}
	int port = 0;
	std::string token;
	if (!extractJsonInt(json, "port", &port) || port <= 0 || port > 65535) {
		if (error)
			*error = "Invalid port in Rack MCP discovery file: " + discoveryPath;
		return false;
	}
	if (!extractJsonString(json, "token", &token)) {
		if (error)
			*error = "Missing token in Rack MCP discovery file: " + discoveryPath;
		return false;
	}
	std::string selectedToken = (envPort > 0 && envToken && *envToken) ? envToken : token;
	if (selectedToken.empty() || selectedToken.size() > 1024) {
		if (error)
			*error = "Invalid token in Rack MCP discovery file: " + discoveryPath;
		return false;
	}
	out->port = envPort > 0 ? envPort : port;
	out->token = selectedToken;
	extractJsonInt(json, "pid", &out->pid);
	extractJsonString(json, "instanceId", &out->instanceId);
	out->discoveryPath = discoveryPath;
	return true;
}


static Socket connectTo(const Endpoint& ep, const std::string& discoveryPath, std::string* error) {
#if defined(_WIN32)
	static bool wsaInitialized = false;
	if (!wsaInitialized) {
		WSADATA data;
		WSAStartup(MAKEWORD(2, 2), &data);
		wsaInitialized = true;
	}
#endif
	Socket s = socket(AF_INET, SOCK_STREAM, 0);
	if (s == kInvalidSocket) {
		if (error)
			*error = "Could not create socket";
		return kInvalidSocket;
	}
#if defined(__APPLE__)
	int one = 1;
	setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
	struct sockaddr_in addr;
	std::memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	addr.sin_port = htons((uint16_t) ep.port);
	if (connect(s, (struct sockaddr*) &addr, sizeof(addr)) != 0) {
		closeSocket(s);
		if (error)
			*error = "Could not connect to Rack MCP server on 127.0.0.1:" + std::to_string(ep.port);
		return kInvalidSocket;
	}
#if defined(_WIN32)
	DWORD sendTimeout = 1000;
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*) &sendTimeout, sizeof(sendTimeout));
#else
	struct timeval sendTv;
	sendTv.tv_sec = 1;
	sendTv.tv_usec = 0;
	setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &sendTv, sizeof(sendTv));
#endif
	// Authenticate with the per-process token.
	std::string auth = "{\"rackAuth\":\"" + escapeJsonString(ep.token) + "\"}\n";
	if (!sendAll(s, auth)) {
		closeSocket(s);
		if (error)
			*error = "Could not send Rack MCP authentication";
		return kInvalidSocket;
	}
#if defined(__APPLE__)
	struct timeval tv;
	tv.tv_sec = 3;
	tv.tv_usec = 0;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#elif defined(_WIN32)
	DWORD timeout = 3000;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*) &timeout, sizeof(timeout));
#else
	struct timeval tv;
	tv.tv_sec = 3;
	tv.tv_usec = 0;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
	std::string buffer;
	std::string line;
	size_t authScan = 0;
	if (!readLine(s, &buffer, &line, &authScan) || line.find("\"ok\"") == std::string::npos) {
		closeSocket(s);
		if (error)
			*error = "Rack MCP authentication failed (stale discovery file? restart Rack)";
		return kInvalidSocket;
	}
	// Clear the auth timeout for normal streaming.
#if defined(_WIN32)
	DWORD timeout = 0;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*) &timeout, sizeof(timeout));
#else
	struct timeval tvClear;
	tvClear.tv_sec = 0;
	tvClear.tv_usec = 0;
	setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tvClear, sizeof(tvClear));
#endif
	(void) discoveryPath;
	return s;
}


static void printHelp() {
	std::fprintf(stderr,
		"rack-mcp 2.6.6\n"
		"MCP stdio <-> in-process Rack MCP server bridge.\n"
		"\n"
		"Usage: rack-mcp [--discovery PATH] [--instance ID] [--list] [--port PORT] [--token TOKEN]\n"
		"Environment: RACK_MCP_DISCOVERY, RACK_MCP_PORT, RACK_MCP_TOKEN, RACK_MCP_WAIT_MS\n"
		"When --discovery/RACK_MCP_DISCOVERY is not set, rack-mcp scans mcp.json and\n"
		"per-instance mcp-*.json discovery files in the Rack user directory.\n");
}


} // namespace


int main(int argc, char** argv) {
	const char* envDiscovery = std::getenv("RACK_MCP_DISCOVERY");
	bool discoveryExplicit = (envDiscovery && *envDiscovery);
	std::string discoveryPath = defaultDiscoveryPath();
	std::string instanceFilter;
	bool listOnly = false;
	int overridePort = 0;
	std::string overrideToken;
	for (int i = 1; i < argc; i++) {
		std::string arg = argv[i];
		if (arg == "--help" || arg == "-h") {
			printHelp();
			return 0;
		}
		if (arg == "--version") {
			std::printf("rack-mcp 2.6.6\n");
			return 0;
		}
		if (arg == "--discovery" && i + 1 < argc) {
			discoveryPath = argv[++i];
			discoveryExplicit = true;
		}
		else if (arg == "--instance" && i + 1 < argc) {
			instanceFilter = argv[++i];
		}
		else if (arg == "--list") {
			listOnly = true;
		}
		else if (arg == "--port" && i + 1 < argc) {
			overridePort = std::atoi(argv[++i]);
		}
		else if (arg == "--token" && i + 1 < argc) {
			overrideToken = argv[++i];
		}
		else {
			std::fprintf(stderr, "rack-mcp: unknown argument: %s\n", arg.c_str());
			printHelp();
			return 2;
		}
	}
	if (listOnly) {
		std::vector<std::string> paths = discoveryCandidates(discoveryPath, discoveryExplicit);
		bool any = false;
		for (const std::string& path : paths) {
			std::string json = readFileLimited(path, kMaxDiscoveryBytes);
			if (json.empty())
				continue;
			Endpoint ep;
			if (!extractJsonInt(json, "port", &ep.port) || !extractJsonString(json, "token", &ep.token))
				continue;
			extractJsonInt(json, "pid", &ep.pid);
			extractJsonString(json, "instanceId", &ep.instanceId);
			if (!instanceFilter.empty() && ep.instanceId != instanceFilter && std::to_string(ep.pid) != instanceFilter)
				continue;
			std::printf("{\"instanceId\":\"%s\",\"pid\":%d,\"port\":%d,\"discoveryPath\":\"%s\"}\n",
				escapeJsonString(ep.instanceId).c_str(), ep.pid, ep.port, escapeJsonString(path).c_str());
			any = true;
		}
		if (!any)
			std::fprintf(stderr, "rack-mcp: no Rack MCP discovery files found\n");
		return any ? 0 : 1;
	}
	if (overridePort > 0) {
		std::string p = std::to_string(overridePort);
		// Command-line values take priority without mutating the environment;
		// simple local override via environment-like fields below.
		static std::string portArg = p;
		// loadEndpoint reads RACK_MCP_PORT; set it once (POSIX/Windows).
#if defined(_WIN32)
		_putenv_s("RACK_MCP_PORT", portArg.c_str());
#else
		setenv("RACK_MCP_PORT", portArg.c_str(), 1);
#endif
	}
	if (!overrideToken.empty()) {
#if defined(_WIN32)
		_putenv_s("RACK_MCP_TOKEN", overrideToken.c_str());
#else
		setenv("RACK_MCP_TOKEN", overrideToken.c_str(), 1);
#endif
	}

	int waitMs = 4000;
	if (const char* envWait = std::getenv("RACK_MCP_WAIT_MS")) {
		int v = std::atoi(envWait);
		if (v >= 0 && v <= 60000)
			waitMs = v;
	}
	std::string activeDiscoveryPath;
	auto tryConnect = [&](Socket* sockOut, std::string* errOut) -> bool {
		std::vector<std::string> paths = discoveryCandidates(discoveryPath, discoveryExplicit);
		if (!activeDiscoveryPath.empty()) {
			auto it = std::find(paths.begin(), paths.end(), activeDiscoveryPath);
			if (it != paths.end())
				paths.erase(it);
			paths.insert(paths.begin(), activeDiscoveryPath);
		}
		std::string lastErr = "Rack MCP discovery file not found: " + discoveryPath;
		bool matchedInstance = false;
		for (const std::string& path : paths) {
			Endpoint ep;
			std::string err;
			if (!loadEndpoint(path, &ep, &err)) {
				lastErr = err;
				continue;
			}
			if (!instanceFilter.empty() && ep.instanceId != instanceFilter && std::to_string(ep.pid) != instanceFilter) {
				lastErr = "No Rack MCP instance matching: " + instanceFilter;
				continue;
			}
			matchedInstance = true;
			Socket s = connectTo(ep, path, &err);
			if (s != kInvalidSocket) {
				*sockOut = s;
				activeDiscoveryPath = path;
				return true;
			}
			lastErr = err;
		}
		if (!instanceFilter.empty() && !matchedInstance)
			lastErr = "No Rack MCP instance matching: " + instanceFilter;
		if (errOut)
			*errOut = lastErr;
		return false;
	};

	auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
	Socket sock = kInvalidSocket;
	std::string lastError;
	while (true) {
		std::string err;
		if (tryConnect(&sock, &err))
			break;
		lastError = err;
		if (std::chrono::steady_clock::now() >= deadline)
			break;
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
	}
	if (sock == kInvalidSocket) {
		std::fprintf(stderr, "rack-mcp: %s\n", lastError.c_str());
		return 1;
	}

#if !defined(_WIN32)
	// Single-threaded poll loop: stdin <-> socket with line forwarding and reconnect.
	auto emitSocketLines = [&](std::string* buffer, size_t* scanFrom) -> bool {
		while (true) {
			if (*scanFrom > buffer->size())
				*scanFrom = 0;
			size_t nl = buffer->find('\n', *scanFrom);
			if (nl == std::string::npos) {
				*scanFrom = buffer->size();
				return true;
			}
			if (nl > kMaxBridgeLineBytes)
				return false;
			std::string line = buffer->substr(0, nl);
			buffer->erase(0, nl + 1);
			*scanFrom = 0;
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			if (line.empty())
				continue;
			std::fwrite(line.data(), 1, line.size(), stdout);
			std::fputc('\n', stdout);
			std::fflush(stdout);
		}
	};
	std::string inBuffer;
	size_t emitScanFrom = 0;
	bool stdinEof = false;
	while (true) {
		struct pollfd fds[2];
		int nfds = 0;
		if (!stdinEof)
			fds[nfds++] = {0, POLLIN, 0};
		int sockIdx = nfds;
		fds[nfds++] = {sock, POLLIN, 0};
		int pr = poll(fds, (nfds_t) nfds, -1);
		if (pr < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		bool socketClosed = false;
		if (!stdinEof && (fds[0].revents & (POLLIN | POLLHUP | POLLERR))) {
			char buf[4096];
			ssize_t n = read(0, buf, sizeof(buf));
			if (n > 0) {
				if (!sendAll(sock, std::string(buf, (size_t) n)))
					socketClosed = true;
			}
			else if (n == 0) {
				stdinEof = true;
				break;
			}
			else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
				stdinEof = true;
				break;
			}
		}
		if (!socketClosed && (fds[sockIdx].revents & (POLLIN | POLLHUP | POLLERR))) {
			char buf[4096];
			ssize_t n = recv(sock, buf, sizeof(buf), 0);
			if (n > 0) {
				inBuffer.append(buf, (size_t) n);
				if (inBuffer.size() > kMaxBridgeLineBytes)
					break;
				if (!emitSocketLines(&inBuffer, &emitScanFrom))
					break;
			}
			else if (n == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
				socketClosed = true;
			}
		}
		if (!socketClosed)
			continue;
		if (stdinEof)
			break;
		// Rack went away (restart/crash): close and try to rediscover/reconnect.
		closeSocket(sock);
		sock = kInvalidSocket;
		auto reconnectDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(waitMs, 15000));
		std::string reconnectError = "Rack MCP connection closed";
		bool reconnected = false;
		while (std::chrono::steady_clock::now() < reconnectDeadline) {
			std::string err;
			if (tryConnect(&sock, &err)) {
				reconnected = true;
				break;
			}
			reconnectError = err;
			std::this_thread::sleep_for(std::chrono::milliseconds(150));
		}
		if (!reconnected) {
			std::fprintf(stderr, "rack-mcp: %s\n", reconnectError.c_str());
			return 1;
		}
		inBuffer.clear();
		emitScanFrom = 0;
	}
	if (sock != kInvalidSocket) {
		shutdownSocket(sock);
		closeSocket(sock);
	}
	return 0;
#else
	// Shared state keeps the detached stdin thread independent of main's locals.
	struct BridgeState {
		std::atomic<bool> closed{false};
		std::mutex sendMutex;
		Socket sock = kInvalidSocket;
	};
	std::shared_ptr<BridgeState> state = std::make_shared<BridgeState>();
	state->sock = sock;
	std::thread stdinThread([state]() {
		auto sendLine = [&](std::string& line) -> bool {
			if (!line.empty() && line.back() == '\r')
				line.pop_back();
			if (line.empty())
				return true;
			line += "\n";
			std::lock_guard<std::mutex> lock(state->sendMutex);
			if (state->closed.load())
				return false;
			if (!sendAll(state->sock, line)) {
				state->closed.store(true);
				shutdownSocket(state->sock);
				return false;
			}
			return true;
		};
		std::string line;
		char c;
		bool ok = true;
		while (ok && !state->closed.load() && std::cin.get(c)) {
			if (c == '\n') {
				ok = sendLine(line);
				line.clear();
				continue;
			}
			if (line.size() >= kMaxBridgeLineBytes) {
				ok = false;
				break;
			}
			line.push_back(c);
		}
		if (ok && !line.empty() && !state->closed.load())
			sendLine(line);
		state->closed.store(true);
		{
			std::lock_guard<std::mutex> lock(state->sendMutex);
			if (state->sock != kInvalidSocket)
				shutdownSocket(state->sock);
		}
	});
	stdinThread.detach();

	std::string buffer;
	std::string line;
	size_t scanFrom = 0;
	while (!state->closed.load() && readLine(sock, &buffer, &line, &scanFrom)) {
		if (line.empty())
			continue;
		std::fwrite(line.data(), 1, line.size(), stdout);
		std::fputc('\n', stdout);
		std::fflush(stdout);
	}
	state->closed.store(true);
	shutdownSocket(sock);
	{
		std::lock_guard<std::mutex> lock(state->sendMutex);
		if (state->sock != kInvalidSocket) {
			shutdownSocket(state->sock);
			closeSocket(state->sock);
			state->sock = kInvalidSocket;
		}
	}
	sock = kInvalidSocket;
	return 0;
#endif
}
