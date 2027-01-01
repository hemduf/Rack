#include <app/ScriptRepository.hpp>
#include <asset.hpp>
#include <system.hpp>
#include <string.hpp>

#include <algorithm>
#include <cstdio>
#include <mutex>
#include <sys/stat.h>
#include <fstream>
#include <sstream>


namespace rack {
namespace app {
namespace scriptrepo {


static bool isValidChar(char c) {
	unsigned char u = (unsigned char) c;
	if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') || (u >= '0' && u <= '9'))
		return true;
	return c == '.' || c == '_' || c == '-' || c == ' ';
}


static const std::string& userDirRef() {
	static const std::string dir = []() {
		std::string d = asset::user("scripts");
		system::createDirectories(d);
		return d;
	}();
	return dir;
}


std::string userDir() {
	return userDirRef();
}


std::string examplesDir() {
	return asset::system("res/scripts/examples");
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
		std::string filename = system::getFilename(fullPath);
		if (system::getExtension(filename) != ".as")
			continue;
		std::string path = fullPath;
		if (!system::isFile(path))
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
	return ok && system::isFile(path);
}


bool statScript(const std::string& name, bool builtin, double* modified, long long* size) {
	bool ok = false;
	std::string path = pathFor(name, builtin, &ok);
	if (!ok)
		return false;
	struct stat st;
	if (stat(path.c_str(), &st) != 0)
		return false;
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
	std::ifstream file(path, std::ios::binary);
	if (!file) {
		if (error)
			*error = string::f(string::translate("Script.error.notFound").c_str(), name.c_str());
		return false;
	}
	std::ostringstream ss;
	ss << file.rdbuf();
	if (source)
		*source = ss.str();
	return true;
}


bool write(const std::string& name, const std::string& source, std::string* error) {
	bool ok = false;
	std::string path = pathFor(name, false, &ok);
	if (!ok) {
		if (error)
			*error = string::translate("Script.error.invalidName");
		return false;
	}
	if (source.size() > 1024 * 1024) {
		if (error)
			*error = string::translate("Script.error.tooLarge");
		return false;
	}
	std::string tmp = path + ".tmp";
	{
		std::ofstream file(tmp, std::ios::binary | std::ios::trunc);
		if (!file) {
			if (error)
				*error = string::f(string::translate("Script.error.writeFailed").c_str(), path.c_str());
			return false;
		}
		file.write(source.data(), (std::streamsize) source.size());
		if (!file.good()) {
			if (error)
				*error = string::f(string::translate("Script.error.writeFailed").c_str(), path.c_str());
			return false;
		}
	}
	if (std::rename(tmp.c_str(), path.c_str()) != 0) {
		std::remove(tmp.c_str());
		if (error)
			*error = string::f(string::translate("Script.error.replaceFailed").c_str(), path.c_str());
		return false;
	}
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
	if (std::remove(path.c_str()) != 0) {
		if (error)
			*error = string::f(string::translate("Script.error.deleteFailed").c_str(), name.c_str());
		return false;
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
	if (system::isFile(to)) {
		if (error)
			*error = string::translate("Script.error.exists");
		return false;
	}
	if (std::rename(from.c_str(), to.c_str()) != 0) {
		if (error)
			*error = string::translate("Script.error.renameFailed");
		return false;
	}
	invalidateListCache();
	return true;
}


bool copyExample(const std::string& name, std::string* error) {
	std::string source;
	if (!read(name, &source, true, error))
		return false;
	if (!write(name, source, error))
		return false;
	invalidateListCache();
	return true;
}


} // namespace scriptrepo
} // namespace app
} // namespace rack
