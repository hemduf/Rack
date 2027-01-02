#include <app/ScriptRepository.hpp>
#include "AtomicFile.hpp"
#include <asset.hpp>
#include <system.hpp>
#include <string.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <mutex>
#include <sys/stat.h>
#include <fstream>
#include <sstream>
#if !defined ARCH_WIN
	#include <fcntl.h>
	#include <unistd.h>
#else
	#include <process.h>
#endif


namespace rack {
namespace app {
namespace scriptrepo {


static const size_t kMaxScriptBytes = 1024u * 1024u;
static const size_t kMaxListEntries = 4096;


static bool isValidChar(char c) {
	unsigned char u = (unsigned char) c;
	if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9'))
		return true;
	return c == '.' || c == '_' || c == '-' || c == ' ';
}


static bool parseJsonFile(const std::string& path, json_t** out) {
	*out = NULL;
	if (!system::isFile(path) || system::getFileSize(path) > 4u * 1024u * 1024u)
		return false;
	try {
		std::vector<uint8_t> data = system::readFile(path);
		if (data.empty())
			return false;
		std::string text(data.begin(), data.end());
		json_error_t jerr;
		json_t* parsed = json_loads(text.c_str(), 0, &jerr);
		if (parsed && json_is_object(parsed)) {
			*out = parsed;
			return true;
		}
		if (parsed)
			json_decref(parsed);
	}
	catch (...) {
	}
	return false;
}


/** Moves legacy <Rack>/scripts files into the explicit <Rack>/tools folder. */
static void migrateLegacyUserDir(const std::string& toolsDir, const std::string& legacyDir) {
	if (legacyDir.empty() || legacyDir == toolsDir || !system::isDirectory(legacyDir))
		return;
	std::vector<std::string> entries = system::getEntries(legacyDir);
	for (const std::string& src : entries) {
		std::string filename = system::getFilename(src);
		if (filename.empty() || filename == ".DS_Store" || !system::isFile(src))
			continue;
		std::string dest = system::join(toolsDir, filename);
		if (filename == ".script-meta.json") {
			if (!system::isFile(dest)) {
				system::rename(src, dest);
				continue;
			}
			atomicfile::FileLock metaLock;
			metaLock.lock(dest, NULL);
			json_t* dst = NULL;
			json_t* legacy = NULL;
			bool hasDst = parseJsonFile(dest, &dst);
			bool hasLegacy = parseJsonFile(src, &legacy);
			if (hasLegacy) {
				if (!hasDst)
					dst = json_object();
				const char* key;
				json_t* value;
				json_object_foreach(legacy, key, value) {
					if (!json_object_get(dst, key))
						json_object_set_new(dst, key, json_deep_copy(value));
				}
				char* dumped = json_dumps(dst, JSON_INDENT(2) | JSON_PRESERVE_ORDER);
				if (dumped) {
					std::string text(dumped);
					atomicfile::writeFileAtomic(dest, text, NULL);
					free(dumped);
				}
			}
			if (dst)
				json_decref(dst);
			if (legacy)
				json_decref(legacy);
			continue;
		}
		if (!system::exists(dest))
			system::rename(src, dest);
	}
#if !defined ARCH_WIN
	// Remove the legacy folder once it no longer contains any tools.
	std::vector<std::string> remaining = system::getEntries(legacyDir);
	bool onlyFinders = true;
	for (const std::string& path : remaining) {
		if (system::getFilename(path) != ".DS_Store") {
			onlyFinders = false;
			break;
		}
	}
	if (onlyFinders) {
		std::string ds = system::join(legacyDir, ".DS_Store");
		if (system::isFile(ds))
			std::remove(ds.c_str());
		::rmdir(legacyDir.c_str());
	}
#endif
}


static const std::string& userDirRef() {
	static const std::string dir = []() {
		std::string d = asset::user("tools");
		system::createDirectories(d);
		migrateLegacyUserDir(d, asset::user("scripts"));
		return d;
	}();
	return dir;
}


std::string userDir() {
	return userDirRef();
}


std::string examplesDir() {
	static const std::string dir = []() {
		std::string d = asset::system("res/tools/examples");
		if (system::isDirectory(d))
			return d;
		return asset::system("res/scripts/examples");
	}();
	return dir;
}


/** Returns true for an existing regular file, rejecting symlinks on POSIX. */
static bool isRegularEntry(const std::string& path) {
#if defined ARCH_WIN
	return system::isFile(path);
#else
	struct stat st;
	return ::lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
#endif
}


static bool entryExists(const std::string& path) {
#if defined ARCH_WIN
	return system::exists(path);
#else
	struct stat st;
	return ::lstat(path.c_str(), &st) == 0;
#endif
}


std::string normalizeName(const std::string& name) {
	std::string trimmed = name;
	size_t a = trimmed.find_first_not_of(" \t\r\n");
	if (a == std::string::npos)
		return "";
	size_t b = trimmed.find_last_not_of(" \t\r\n");
	trimmed = trimmed.substr(a, b - a + 1);
	if (trimmed.empty() || trimmed.size() > 120)
		return "";
	if (trimmed.find('/') != std::string::npos || trimmed.find('\\') != std::string::npos ||
	    trimmed.find("..") != std::string::npos)
		return "";
	for (char c : trimmed) {
		if (!isValidChar(c))
			return "";
	}
	if (trimmed[0] == '.')
		return "";
	if (trimmed.size() < 3 || trimmed.substr(trimmed.size() - 3) != ".as")
		trimmed += ".as";
	if (trimmed == ".as" || trimmed.size() > 124)
		return "";
	return trimmed;
}


static json_t* listDir(const std::string& dir, bool builtin) {
	json_t* arr = json_array();
	if (!system::isDirectory(dir))
		return arr;
	std::vector<std::string> entries = system::getEntries(dir);
	std::sort(entries.begin(), entries.end());
	for (const std::string& fullPath : entries) {
		if (json_array_size(arr) >= (size_t) kMaxListEntries)
			break;
		std::string filename = system::getFilename(fullPath);
		if (system::getExtension(filename) != ".as")
			continue;
		std::string path = fullPath;
		if (!isRegularEntry(path))
			continue;
		json_t* entry = json_object();
		std::string baseName = system::getFilename(path);
		json_object_set_new(entry, "name", json_string(baseName.c_str()));
		json_object_set_new(entry, "path", json_string(path.c_str()));
		json_object_set_new(entry, "builtin", json_boolean(builtin));
		// Last modified time, if available
		double mtime = 0.0;
		struct stat st;
		if (stat(path.c_str(), &st) == 0)
			mtime = (double) st.st_mtime;
		json_object_set_new(entry, "modified", json_real(mtime));
		json_array_append_new(arr, entry);
	}
	return arr;
}


static double dirModified(const std::string& dir) {
	struct stat st;
	if (stat(dir.c_str(), &st) == 0)
		return (double) st.st_mtime;
	return -1.0;
}


struct ScriptListCache {
	json_t* root = NULL;
	double userMtime = -2.0;
	double examplesMtime = -2.0;
	bool valid = false;
};


static std::mutex gListMutex;
static ScriptListCache gListCache;


static void invalidateListCache() {
	std::lock_guard<std::mutex> lock(gListMutex);
	if (gListCache.root) {
		json_decref(gListCache.root);
		gListCache.root = NULL;
	}
	gListCache.valid = false;
}


json_t* list() {
	std::lock_guard<std::mutex> lock(gListMutex);
	const std::string& userPath = userDirRef();
	std::string examplesPath = examplesDir();
	double userMtime = dirModified(userPath);
	double examplesMtime = dirModified(examplesPath);
	if (gListCache.valid && gListCache.root && gListCache.userMtime == userMtime && gListCache.examplesMtime == examplesMtime)
		return json_deep_copy(gListCache.root);
	json_t* rootJ = json_object();
	json_object_set_new(rootJ, "user", listDir(userPath, false));
	json_object_set_new(rootJ, "examples", listDir(examplesPath, true));
	if (gListCache.root)
		json_decref(gListCache.root);
	gListCache.root = json_incref(rootJ);
	gListCache.userMtime = userMtime;
	gListCache.examplesMtime = examplesMtime;
	gListCache.valid = true;
	return rootJ;
}


static const char* kMetaFileName = ".script-meta.json";


static std::string metaPath() {
	return system::join(userDirRef(), kMetaFileName);
}


static json_t* loadMetaRoot() {
	json_t* root = json_object();
	std::string path = metaPath();
	if (!system::isFile(path) || system::getFileSize(path) > 4u * 1024u * 1024u)
		return root;
	try {
		std::vector<uint8_t> data = system::readFile(path);
		if (data.empty())
			return root;
		std::string text(data.begin(), data.end());
		json_error_t jerr;
		json_t* parsed = json_loads(text.c_str(), 0, &jerr);
		if (parsed && json_is_object(parsed)) {
			json_decref(root);
			return parsed;
		}
		if (parsed)
			json_decref(parsed);
	}
	catch (...) {
	}
	return root;
}


static bool saveMetaRoot(json_t* root, std::string* error) {
	char* dumped = json_dumps(root, JSON_INDENT(2) | JSON_PRESERVE_ORDER);
	if (!dumped) {
		if (error)
			*error = "Could not serialize script metadata";
		return false;
	}
	std::string text(dumped);
	free(dumped);
	if (!atomicfile::writeFileAtomic(metaPath(), text, NULL)) {
		if (error)
			*error = "Could not write script metadata";
		return false;
	}
	return true;
}


static void clearMetaFor(json_t* root, const std::string& name) {
	json_t* obj = json_object_get(root, name.c_str());
	if (obj)
		json_object_del(root, name.c_str());
}


static void copyMetaEntry(json_t* root, const std::string& from, const std::string& to) {
	json_t* obj = json_object_get(root, from.c_str());
	if (obj && json_is_object(obj))
		json_object_set_new(root, to.c_str(), json_deep_copy(obj));
}


static std::string uniqueUserName(const std::string& rawName) {
	std::string normalized = normalizeName(rawName);
	if (normalized.empty())
		return "";
	if (!exists(normalized, false))
		return normalized;
	std::string stem = normalized.substr(0, normalized.size() - 3);
	for (int i = 2; i < 10000; i++) {
		std::string suffix = "_" + std::to_string(i);
		std::string candidate = stem;
		if (candidate.size() + suffix.size() + 3 > 124)
			candidate.resize(std::max<size_t>(1, 124 - suffix.size() - 3));
		candidate += suffix + ".as";
		if (!exists(candidate, false))
			return candidate;
	}
	return "";
}


static std::string pathFor(const std::string& name, bool builtin, bool* ok = NULL) {
	std::string normalized = normalizeName(name);
	if (ok)
		*ok = !normalized.empty();
	if (normalized.empty())
		return "";
	if (builtin)
		return system::join(examplesDir(), normalized);
	return system::join(userDirRef(), normalized);
}


bool exists(const std::string& name, bool builtin) {
	bool ok = false;
	std::string path = pathFor(name, builtin, &ok);
	return ok && isRegularEntry(path);
}


std::string pathForScript(const std::string& name, bool builtin) {
	bool ok = false;
	std::string path = pathFor(name, builtin, &ok);
	return ok ? path : "";
}


std::string userPathFor(const std::string& name) {
	bool ok = false;
	std::string path = pathFor(name, false, &ok);
	return ok ? path : "";
}


json_t* metadata() {
	json_t* root = loadMetaRoot();
	json_t* copy = json_deep_copy(root);
	json_decref(root);
	return copy;
}


bool setMetadata(const std::string& name, const std::string& description, const std::string& tags, bool favorite, std::string* error) {
	std::string normalized = normalizeName(name);
	if (normalized.empty()) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	atomicfile::FileLock metaLock;
	metaLock.lock(metaPath(), NULL);
	json_t* root = loadMetaRoot();
	json_t* obj = json_object();
	if (!description.empty())
		json_object_set_new(obj, "description", json_string(description.c_str()));
	if (!tags.empty())
		json_object_set_new(obj, "tags", json_string(tags.c_str()));
	if (favorite)
		json_object_set_new(obj, "favorite", json_boolean(true));
	if (json_object_size(obj) == 0)
		clearMetaFor(root, normalized);
	else
		json_object_set_new(root, normalized.c_str(), obj);
	bool ok = saveMetaRoot(root, error);
	json_decref(root);
	return ok;
}


bool statScript(const std::string& name, bool builtin, double* modified, long long* size) {
	bool ok = false;
	std::string path = pathFor(name, builtin, &ok);
	if (!ok)
		return false;
	struct stat st;
#if defined ARCH_WIN
	if (::stat(path.c_str(), &st) != 0 || !system::isFile(path))
		return false;
#else
	if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
		return false;
#endif
	if (modified)
		*modified = (double) st.st_mtime;
	if (size)
		*size = (long long) st.st_size;
	return true;
}


bool read(const std::string& name, std::string* source, bool builtin, std::string* error) {
	bool ok = false;
	std::string path = pathFor(name, builtin, &ok);
	if (!ok) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	auto notFound = [&]() {
		if (error)
			*error = string::f(string::translate("Script.error.notFound").c_str(), name.c_str());
		return false;
	};
	auto tooLarge = [&]() {
		if (error)
			*error = string::translate("Script.error.tooLarge");
		return false;
	};
#if !defined ARCH_WIN
	int fd = -1;
	do {
		fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	} while (fd < 0 && errno == EINTR);
	if (fd < 0)
		return notFound();
	struct stat st;
	if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		::close(fd);
		return notFound();
	}
	if (st.st_size < 0 || (uint64_t) st.st_size > (uint64_t) kMaxScriptBytes) {
		::close(fd);
		return tooLarge();
	}
	std::string out;
	out.reserve(std::min<size_t>((size_t) st.st_size, kMaxScriptBytes));
	char buf[65536];
	for (;;) {
		ssize_t n = ::read(fd, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			::close(fd);
			return notFound();
		}
		if (n == 0)
			break;
		if (out.size() + (size_t) n > kMaxScriptBytes) {
			::close(fd);
			return tooLarge();
		}
		out.append(buf, (size_t) n);
	}
	if (::close(fd) != 0 && errno != EINTR)
		return notFound();
	if (source)
		*source = std::move(out);
	return true;
#else
	if (!isRegularEntry(path))
		return notFound();
	std::ifstream file(path, std::ios::binary);
	if (!file)
		return notFound();
	std::string out;
	char buf[65536];
	while (file) {
		file.read(buf, sizeof(buf));
		std::streamsize n = file.gcount();
		if (n > 0) {
			if (out.size() + (size_t) n > kMaxScriptBytes)
				return tooLarge();
			out.append(buf, (size_t) n);
		}
	}
	if (file.bad())
		return notFound();
	if (source)
		*source = std::move(out);
	return true;
#endif
}


bool write(const std::string& name, const std::string& source, std::string* error) {
	bool ok = false;
	std::string path = pathFor(name, false, &ok);
	if (!ok) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	if (source.size() > kMaxScriptBytes) {
		if (error)
			*error = string::translate("Script.error.tooLarge");
		return false;
	}
	static std::atomic<unsigned> tmpCounter{0};
#if !defined ARCH_WIN
	std::string tmp;
	int fd = -1;
	for (int attempt = 0; attempt < 16; attempt++) {
		unsigned n = tmpCounter.fetch_add(1, std::memory_order_relaxed);
		tmp = path + ".tmp." + std::to_string((long long) ::getpid()) + "." + std::to_string(n);
		fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (fd >= 0)
			break;
		if (errno != EEXIST)
			break;
	}
	if (fd < 0) {
		if (error)
			*error = string::f(string::translate("Script.error.writeFailed").c_str(), path.c_str());
		return false;
	}
	bool writeOk = true;
	size_t offset = 0;
	while (offset < source.size()) {
		ssize_t n = ::write(fd, source.data() + offset, source.size() - offset);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			writeOk = false;
			break;
		}
		if (n == 0) {
			writeOk = false;
			break;
		}
		offset += (size_t) n;
	}
	if (writeOk && ::fsync(fd) != 0)
		writeOk = false;
	if (::close(fd) != 0)
		writeOk = false;
	if (!writeOk) {
		::unlink(tmp.c_str());
		if (error)
			*error = string::f(string::translate("Script.error.writeFailed").c_str(), path.c_str());
		return false;
	}
	if (std::rename(tmp.c_str(), path.c_str()) != 0) {
		::unlink(tmp.c_str());
		if (error)
			*error = string::f(string::translate("Script.error.replaceFailed").c_str(), path.c_str());
		return false;
	}
#else
	std::string tmp;
	unsigned n = tmpCounter.fetch_add(1, std::memory_order_relaxed);
	tmp = path + ".tmp." + std::to_string((long long) _getpid()) + "." + std::to_string(n);
	{
		std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
		if (!file) {
			if (error)
				*error = string::f(string::translate("Script.error.writeFailed").c_str(), path.c_str());
			return false;
		}
		file.write(source.data(), (std::streamsize) source.size());
		if (!file.good()) {
			file.close();
			std::remove(tmp.c_str());
			if (error)
				*error = string::f(string::translate("Script.error.writeFailed").c_str(), path.c_str());
			return false;
		}
	}
	std::remove(path.c_str());
	if (std::rename(tmp.c_str(), path.c_str()) != 0) {
		std::remove(tmp.c_str());
		if (error)
			*error = string::f(string::translate("Script.error.replaceFailed").c_str(), path.c_str());
		return false;
	}
#endif
	invalidateListCache();
	return true;
}


bool remove(const std::string& name, std::string* error) {
	bool ok = false;
	std::string path = pathFor(name, false, &ok);
	if (!ok) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	if (!isRegularEntry(path)) {
		if (error)
			*error = string::f(string::translate("Script.error.deleteFailed").c_str(), name.c_str());
		return false;
	}
#if defined ARCH_WIN
	if (std::remove(path.c_str()) != 0) {
#else
	if (::unlink(path.c_str()) != 0) {
#endif
		if (error)
			*error = string::f(string::translate("Script.error.deleteFailed").c_str(), name.c_str());
		return false;
	}
	{
		atomicfile::FileLock metaLock;
		metaLock.lock(metaPath(), NULL);
		json_t* meta = loadMetaRoot();
		clearMetaFor(meta, normalizeName(name));
		saveMetaRoot(meta, NULL);
		json_decref(meta);
	}
	invalidateListCache();
	return true;
}


bool rename(const std::string& oldName, const std::string& newName, std::string* error) {
	bool ok1 = false, ok2 = false;
	std::string from = pathFor(oldName, false, &ok1);
	std::string to = pathFor(newName, false, &ok2);
	if (!ok1 || !ok2) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	if (!isRegularEntry(from)) {
		if (error)
			*error = string::translate("Script.error.renameFailed");
		return false;
	}
	if (entryExists(to)) {
		if (error)
			*error = string::translate("Script.error.exists");
		return false;
	}
	if (std::rename(from.c_str(), to.c_str()) != 0) {
		if (error)
			*error = string::translate("Script.error.renameFailed");
		return false;
	}
	{
		atomicfile::FileLock metaLock;
		metaLock.lock(metaPath(), NULL);
		json_t* meta = loadMetaRoot();
		std::string oldNorm = normalizeName(oldName);
		std::string newNorm = normalizeName(newName);
		if (json_object_get(meta, oldNorm.c_str())) {
			copyMetaEntry(meta, oldNorm, newNorm);
			clearMetaFor(meta, oldNorm);
			saveMetaRoot(meta, NULL);
		}
		json_decref(meta);
	}
	invalidateListCache();
	return true;
}


bool copyExample(const std::string& name, std::string* outName, std::string* error) {
	std::string source;
	if (!read(name, &source, true, error))
		return false;
	std::string dest = uniqueUserName(name);
	if (dest.empty()) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	if (!write(dest, source, error))
		return false;
	if (outName)
		*outName = dest;
	return true;
}


bool copyExample(const std::string& name, std::string* error) {
	return copyExample(name, NULL, error);
}


bool duplicate(const std::string& name, bool builtin, std::string* outName, std::string* error) {
	std::string source, readErr;
	std::string normalized = normalizeName(name);
	if (normalized.empty()) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	if (!read(normalized, &source, builtin, &readErr)) {
		if (error)
			*error = readErr;
		return false;
	}
	std::string dest = uniqueUserName(normalized);
	if (dest.empty()) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	if (!write(dest, source, error))
		return false;
	if (!builtin) {
		atomicfile::FileLock metaLock;
		metaLock.lock(metaPath(), NULL);
		json_t* meta = loadMetaRoot();
		copyMetaEntry(meta, normalized, dest);
		saveMetaRoot(meta, NULL);
		json_decref(meta);
	}
	if (outName)
		*outName = dest;
	return true;
}


bool writeNewTool(const std::string& baseName, const std::string& source, std::string* outName, std::string* error) {
	std::string normalized = normalizeName(baseName);
	if (normalized.empty())
		normalized = "tool.as";
	std::string dest = uniqueUserName(normalized);
	if (dest.empty()) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	if (!write(dest, source, error))
		return false;
	if (outName)
		*outName = dest;
	return true;
}


bool importTool(const std::string& srcPath, std::string* outName, std::string* error) {
	if (!system::isFile(srcPath)) {
		if (error)
			*error = string::translate("Script.error.notFound");
		return false;
	}
	if (system::getFileSize(srcPath) > (int) kMaxScriptBytes) {
		if (error)
			*error = string::translate("Script.error.tooLarge");
		return false;
	}
	std::vector<uint8_t> data;
	try {
		data = system::readFile(srcPath);
	}
	catch (...) {
		if (error)
			*error = string::translate("Script.error.notFound");
		return false;
	}
	std::string source(data.begin(), data.end());
	std::string base = system::getFilename(srcPath);
	std::string normalized = normalizeName(base);
	if (normalized.empty())
		normalized = "imported.as";
	std::string dest = uniqueUserName(normalized);
	if (dest.empty()) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	if (!write(dest, source, error))
		return false;
	if (outName)
		*outName = dest;
	return true;
}


} // namespace scriptrepo
} // namespace app
} // namespace rack
