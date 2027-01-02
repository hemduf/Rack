#include <arch.hpp>

#include <thread>
#include <map>
#include <unordered_map>
#include <utility>
#include <mutex>
#include <atomic>
#include <stdexcept>
#include <tuple>
#include <regex>
#include <cstdio>

#include <sys/types.h>
#include <sys/stat.h>
#include <unistd.h>
#include <sys/param.h> // for MAXPATHLEN
#include <fcntl.h>
#if defined ARCH_WIN
	#include <windows.h>
	#include <direct.h>
#else
	#include <dlfcn.h> // for dlopen
#endif
#include <dirent.h>

#include <osdialog.h>
#include <jansson.h>

#include <plugin.hpp>
#include <system.hpp>
#include <asset.hpp>
#include <string.hpp>
#include <context.hpp>
#include <plugin/callbacks.hpp>
#include <settings.hpp>
#include "plugin_settings_internal.hpp"


namespace rack {

namespace core {
void init(rack::plugin::Plugin* plugin);
} // namespace core

namespace plugin {


////////////////////
// private API
////////////////////


/** Protects the global plugin registry (the `plugins` vector) and the staged
 * plugin list. Only quick operations may hold this lock.
 */
static std::recursive_mutex pluginMutex;
/** Serializes the expensive dlopen() + plugin init() calls between the
 * background loader and on-demand loads from the main/UI thread.
 */
static std::mutex pluginLoadMutex;
static std::vector<Plugin*> stagedPlugins;
/** Fast slug -> Plugin lookup, protected by pluginMutex. Kept in sync with the
 * public `plugins` vector below.
 */
static std::unordered_map<std::string, Plugin*> pluginsBySlug;
static std::thread userPluginLoaderThread;
static std::mutex loaderLifecycleMutex;
static std::atomic<bool> userPluginLoaderStop{false};
static std::atomic<bool> userPluginLoaderRunning{false};
static std::atomic<int> pluginsRevision{0};

PluginLock::PluginLock() {
	pluginMutex.lock();
}

PluginLock::~PluginLock() {
	pluginMutex.unlock();
}

static void destroyPlugin(Plugin* plugin);

static bool hasStagedPluginLocked(const std::string& slug) {
	for (Plugin* p : stagedPlugins) {
		if (p->slug == slug)
			return true;
	}
	return false;
}

/** Appends to the public `plugins` vector and updates the slug lookup cache.
 * Caller must hold pluginMutex.
 */
static void addPluginLocked(Plugin* plugin) {
	plugins.push_back(plugin);
	pluginsBySlug[plugin->slug] = plugin;
}

static bool promoteStagedPluginLocked(const std::string& slug) {
	for (auto it = stagedPlugins.begin(); it != stagedPlugins.end(); ++it) {
		if ((*it)->slug == slug) {
			Plugin* plugin = *it;
			stagedPlugins.erase(it);
			addPluginLocked(plugin);
			pluginsRevision.fetch_add(1, std::memory_order_release);
			return true;
		}
	}
	return false;
}


static void* getSymbol(void* handle, const char* name) {
	if (!handle)
		return NULL;

#if defined ARCH_WIN
	return (void*) GetProcAddress((HMODULE) handle, name);
#else
	return dlsym(handle, name);
#endif
}

#if !defined ARCH_WIN
static bool symlinkPointsTo(const std::string& linkPath, const std::string& target) {
	char buffer[MAXPATHLEN];
	ssize_t len = ::readlink(linkPath.c_str(), buffer, sizeof(buffer) - 1);
	if (len <= 0)
		return false;
	buffer[len] = '\0';
	return target == buffer;
}

/** Atomically ensures `/tmp/Rack2` points at `target`.
 *
 * Plugins on Linux/Mac have a literal DT_NEEDED/dependency path
 * `/tmp/Rack2/libRack.<ext>`, so the link path itself cannot be randomized.
 * The original code removed and recreated the link around every dlopen, which
 * left a window where concurrent plugin loads (background loader, another
 * process, another VST3 instance) resolved libRack through a missing link.
 * Create the link via a unique temporary symlink in /tmp and rename it over
 * the destination atomically; if it already points at `target`, do nothing.
 * The link is intentionally left in place (removing it is never safe while
 * another process might dlopen a plugin).
 */
static bool ensureRackDependencySymlink(const std::string& linkPath, const std::string& target) {
	if (symlinkPointsTo(linkPath, target))
		return true;

	static std::mutex linkMutex;
	static std::atomic<unsigned> linkCounter{0};
	std::lock_guard<std::mutex> lock(linkMutex);
	if (symlinkPointsTo(linkPath, target))
		return true;

	std::string tempLink = linkPath + ".tmp." + std::to_string((long long) ::getpid()) +
		"." + std::to_string(linkCounter.fetch_add(1, std::memory_order_relaxed));
	::unlink(tempLink.c_str());
	if (::symlink(target.c_str(), tempLink.c_str()) != 0)
		return false;
	if (std::rename(tempLink.c_str(), linkPath.c_str()) != 0) {
		::unlink(tempLink.c_str());
		return false;
	}
	return true;
}
#endif

/** Returns library handle */
static void* loadLibrary(std::string libraryPath) {
#if defined ARCH_WIN
	SetErrorMode(SEM_NOOPENFILEERRORBOX | SEM_FAILCRITICALERRORS);
	std::wstring libraryFilenameW = string::UTF8toUTF16(libraryPath);
	HINSTANCE handle = LoadLibraryW(libraryFilenameW.c_str());
	SetErrorMode(0);
	if (!handle) {
		int error = GetLastError();
		throw Exception("Failed to load library %s: code %d", libraryPath.c_str(), error);
	}
#else
	// Since Rack 2, plugins on Linux/Mac link to the absolute path /tmp/Rack2/libRack.<ext>
	// Ensure the dependency symlink exists once/atomically instead of churning
	// it around every dlopen.
	std::string systemDir = system::getAbsolute(asset::systemDir);
	if (!settings::devMode)
		ensureRackDependencySymlink("/tmp/Rack2", systemDir);
	// Load library with dlopen
	void* handle = NULL;
	#if defined ARCH_LIN
	handle = dlopen(libraryPath.c_str(), RTLD_NOW | RTLD_LOCAL);
	#elif defined ARCH_MAC
	handle = dlopen(libraryPath.c_str(), RTLD_NOW | RTLD_LOCAL);
	#endif
	if (!handle)
		throw Exception("Failed to load library %s: %s", libraryPath.c_str(), dlerror());
#endif
	return handle;
}

typedef void (*InitCallback)(Plugin*);

static InitCallback loadPluginCallback(Plugin* plugin) {
	// Load plugin library
	std::string libraryExt;
#if defined ARCH_LIN
	libraryExt = "so";
#elif defined ARCH_WIN
	libraryExt = "dll";
#elif defined ARCH_MAC
	libraryExt = "dylib";
#endif

	std::string libraryFilename = "plugin." + libraryExt;
	std::string libraryPath = system::join(plugin->path, libraryFilename);

	// Check file existence
	if (!system::isFile(libraryPath))
		throw Exception("Plugin binary not found at %s", libraryPath.c_str());

	// Load dynamic/shared library
	plugin->handle = loadLibrary(libraryPath);

	// Get plugin's init() function
	InitCallback initCallback = (InitCallback) getSymbol(plugin->handle, "init");
	if (!initCallback)
		throw Exception("Failed to read init() symbol in %s", libraryPath.c_str());

	return initCallback;
}


/** If path is blank, loads Core. Does not append to the global registry. */
static Plugin* loadPluginInternal(std::string path) {
	if (path == "")
		INFO("Loading Core plugin");
	else
		INFO("Loading plugin from %s", path.c_str());

	Plugin* plugin = new Plugin;

	try {
		if (path == "")
			plugin->version = APP_VERSION;

		// Set plugin path
		plugin->path = (path == "") ? asset::systemDir : path;

		// Get modified timestamp
		if (path != "") {
			struct stat statbuf;
			if (!stat(path.c_str(), &statbuf)) {
#if defined ARCH_MAC
				plugin->modifiedTimestamp = (double) statbuf.st_mtimespec.tv_sec + statbuf.st_mtimespec.tv_nsec * 1e-9;
#elif defined ARCH_WIN
				plugin->modifiedTimestamp = (double) statbuf.st_mtime;
#elif defined ARCH_LIN
				plugin->modifiedTimestamp = (double) statbuf.st_mtim.tv_sec + statbuf.st_mtim.tv_nsec * 1e-9;
#endif
			}
		}

		// Load plugin.json
		std::string manifestFilename = (path == "") ? asset::system("Core.json") : system::join(path, "plugin.json");
		FILE* file = std::fopen(manifestFilename.c_str(), "r");
		if (!file)
			throw Exception("Manifest file %s does not exist", manifestFilename.c_str());
		DEFER({std::fclose(file);});

		json_error_t error;
		json_t* rootJ = json_loadf(file, 0, &error);
		if (!rootJ)
			throw Exception("JSON parsing error at %s %d:%d %s", manifestFilename.c_str(), error.line, error.column, error.text);
		DEFER({json_decref(rootJ);});

		// Load manifest
		plugin->fromJson(rootJ);

		// Reject plugin if slug already exists
		Plugin* existingPlugin = getPlugin(plugin->slug);
		if (existingPlugin)
			throw Exception("Plugin %s is already loaded, not attempting to load it again", plugin->slug.c_str());

		// Call init callback
		InitCallback initCallback;
		if (path == "") {
			initCallback = core::init;
		}
		else {
			initCallback = loadPluginCallback(plugin);
		}
		initCallback(plugin);

		// Load modules manifest
		json_t* modulesJ = json_object_get(rootJ, "modules");
		plugin->modulesFromJson(modulesJ);

		// Call settingsFromJson() if exists
		// Returns NULL for Core.
		auto settingsFromJson = (decltype(&::settingsFromJson)) getSymbol(plugin->handle, "settingsFromJson");
		if (settingsFromJson) {
			// Copy under the settings mutex, then invoke the external callback
			// without holding it so plugin code can safely call settings APIs.
			json_t* pluginSettings = settings::internal::pluginSettingsSnapshot();
			if (pluginSettings) {
				DEFER({json_decref(pluginSettings);});
				json_t* settingsJ = json_object_get(pluginSettings, plugin->slug.c_str());
				if (settingsJ)
					settingsFromJson(settingsJ);
			}
		}
	}
	catch (Exception& e) {
		WARN("Could not load plugin %s: %s", path.c_str(), e.what());
		delete plugin;
		return NULL;
	}
	catch (const std::exception& e) {
		WARN("Could not load plugin %s: %s", path.c_str(), e.what());
		delete plugin;
		return NULL;
	}
	catch (...) {
		WARN("Could not load plugin %s: unknown exception", path.c_str());
		delete plugin;
		return NULL;
	}

	INFO("Loaded plugin %s %s", plugin->slug.c_str(), plugin->version.c_str());
	return plugin;
}


static Plugin* loadPlugin(std::string path) {
	std::lock_guard<std::recursive_mutex> lock(pluginMutex);
	Plugin* plugin = loadPluginInternal(path);
	if (plugin) {
		addPluginLocked(plugin);
		pluginsRevision.fetch_add(1, std::memory_order_release);
	}
	return plugin;
}


static void loadPlugins(std::string path) {
	for (std::string pluginPath : system::getEntries(path)) {
		if (!system::isDirectory(pluginPath))
			continue;
		if (!loadPlugin(pluginPath)) {
			// Ignore bad plugins. They are reported in the log.
		}
	}
}


static std::string readPluginManifestSlug(const std::string& path) {
	std::string manifestFilename = system::join(path, "plugin.json");
	FILE* file = std::fopen(manifestFilename.c_str(), "r");
	if (!file)
		return "";
	DEFER({std::fclose(file);});
	json_error_t error;
	json_t* rootJ = json_loadf(file, 0, &error);
	if (!rootJ)
		return "";
	DEFER({json_decref(rootJ);});
	json_t* slugJ = json_object_get(rootJ, "slug");
	if (!slugJ || !json_is_string(slugJ))
		return "";
	return normalizeSlug(json_string_value(slugJ));
}


static void extractPackages(std::string path) {
	std::string message;

	for (std::string packagePath : system::getEntries(path)) {
		if (!system::isFile(packagePath))
			continue;
		if (system::getExtension(packagePath) != ".vcvplugin")
			continue;

		// Extract package
		INFO("Extracting package %s", packagePath.c_str());
		try {
			system::unarchiveToDirectory(packagePath, path);
		}
		catch (Exception& e) {
			WARN("Plugin package %s failed to extract: %s", packagePath.c_str(), e.what());
			message += string::f("Could not extract plugin package %s\n", packagePath);
			continue;
		}
		// Remove package
		system::remove(packagePath.c_str());
	}
	if (!message.empty() && !settings::isPlugin) {
		osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK, message.c_str());
	}
}

static std::string getFundamentalPackagePath() {
	for (const std::string& path : system::getEntries(asset::systemDir)) {
		std::string filename = system::getFilename(path);
		if (string::startsWith(filename, "Fundamental-") && string::endsWith(filename, APP_OS + "-" + APP_CPU + ".vcvplugin"))
			return path;
	}
	return "";
}

////////////////////
// public API
////////////////////

static bool loadBundledFundamental() {
	if (settings::devMode || getPlugin("Fundamental"))
		return getPlugin("Fundamental") != NULL;
	std::string fundamentalDir = system::join(pluginsPath, "Fundamental");
	// Prefer the user's installed Fundamental if present.
	if (system::isFile(system::join(fundamentalDir, "plugin.json"))) {
		if (loadPlugin(fundamentalDir))
			return true;
	}
	std::string fundamentalPackage = getFundamentalPackagePath();
	if (fundamentalPackage == "" || !system::isFile(fundamentalPackage))
		return false;
	INFO("Extracting bundled Fundamental package");
	try {
		system::unarchiveToDirectory(fundamentalPackage.c_str(), pluginsPath.c_str());
		return loadPlugin(fundamentalDir) != NULL;
	}
	catch (Exception& e) {
		WARN("Could not extract Fundamental package: %s", e.what());
		return false;
	}
}

/** Loads Core and sets up pluginsPath.
 * Does NOT load the user's other plugins, so plugin hosts do not freeze while
 * hundreds of .vcvplugin libraries are loaded.
 * In plugin mode, Fundamental is loaded synchronously because the default
 * template patch depends on it; in standalone mode, packages are extracted
 * and Fundamental is loaded by loadUserPlugins() before any user plugin.
 */
void initCore() {
	std::lock_guard<std::recursive_mutex> lock(pluginMutex);
	assert(plugins.empty());

	// Load Core
	loadPlugin("");

	// Get user plugins directory
	if (settings::devMode) {
		pluginsPath = asset::user("plugins");
	}
	else {
		pluginsPath = asset::user("plugins-" + APP_OS + "-" + APP_CPU);
	}

	// In Rack <2.4.0, plugins dir was "plugins" regardless of arch.
	// Rename old dir if running x64.
#if defined ARCH_X64
	std::string oldPluginsPath = asset::user("plugins");
	if (system::isDirectory(oldPluginsPath)) {
		system::rename(oldPluginsPath, pluginsPath);
	}
#endif

	system::createDirectory(pluginsPath);

	if (settings::safeMode)
		return;

	if (settings::isPlugin)
		loadBundledFundamental();
}

void loadUserPlugins() {
	std::lock_guard<std::recursive_mutex> lock(pluginMutex);
	if (settings::safeMode)
		return;
	// Only standalone Rack extracts .vcvplugin packages. In a DAW, extracting
	// packages while plugins are already loaded (or while Rack's library
	// updater is downloading them) could overwrite mapped dylibs or block the
	// host UI with a modal dialog.
	extractPackages(pluginsPath);
	loadPlugins(pluginsPath);
	loadBundledFundamental();
}

void init() {
	initCore();
	loadUserPlugins();
}


void initPreviewWorker() {
	initCore();
	if (settings::safeMode)
		return;
	std::lock_guard<std::recursive_mutex> lock(pluginMutex);
	loadPlugins(pluginsPath);
}


static void userPluginLoaderRun() {
	system::setThreadName("Rack plugin loader");
	try {
		std::vector<std::string> entries = system::getEntries(pluginsPath);

		for (const std::string& pluginPath : entries) {
			if (userPluginLoaderStop.load(std::memory_order_acquire))
				break;
			if (!system::isDirectory(pluginPath))
				continue;
			std::string slug = readPluginManifestSlug(pluginPath);
			if (slug.empty())
				continue;

			// Quick pre-check without taking the heavy load lock.
			{
				std::lock_guard<std::recursive_mutex> lock(pluginMutex);
				if (userPluginLoaderStop.load(std::memory_order_acquire))
					break;
				if (getPlugin(slug) || hasStagedPluginLocked(slug))
					continue;
			}

			// Serialize the actual dlopen()/init() with on-demand loads.
			std::lock_guard<std::mutex> loadLock(pluginLoadMutex);
			{
				std::lock_guard<std::recursive_mutex> lock(pluginMutex);
				if (userPluginLoaderStop.load(std::memory_order_acquire))
					break;
				if (getPlugin(slug) || hasStagedPluginLocked(slug))
					continue;
			}
			Plugin* plugin = loadPluginInternal(pluginPath);
			if (plugin) {
				std::lock_guard<std::recursive_mutex> lock(pluginMutex);
				if (!getPlugin(plugin->slug) && !hasStagedPluginLocked(plugin->slug))
					stagedPlugins.push_back(plugin);
				else
					destroyPlugin(plugin);
			}
		}
	}
	catch (const std::exception& e) {
		WARN("Background plugin loader stopped: %s", e.what());
	}
	catch (...) {
		WARN("Background plugin loader stopped: unknown exception");
	}
	userPluginLoaderRunning.store(false, std::memory_order_release);
}

void startLoadingUserPlugins() {
	if (settings::safeMode)
		return;
	std::lock_guard<std::mutex> lifecycleLock(loaderLifecycleMutex);
	if (userPluginLoaderRunning.load(std::memory_order_acquire))
		return;
	if (userPluginLoaderThread.joinable())
		userPluginLoaderThread.join();
	userPluginLoaderStop.store(false, std::memory_order_release);
	userPluginLoaderRunning.store(true, std::memory_order_release);
	userPluginLoaderThread = std::thread(userPluginLoaderRun);
}

void stopLoadingUserPlugins() {
	std::lock_guard<std::mutex> lifecycleLock(loaderLifecycleMutex);
	userPluginLoaderStop.store(true, std::memory_order_release);
	if (userPluginLoaderThread.joinable())
		userPluginLoaderThread.join();
	userPluginLoaderRunning.store(false, std::memory_order_release);
}

int commitStagedPlugins() {
	// Rebuilding the browser model database on every UI tick while the loader
	// runs would stall the editor. Wait until the loader has finished, then
	// commit all staged plugins at once.
	if (userPluginLoaderRunning.load(std::memory_order_acquire))
		return 0;
	std::lock_guard<std::recursive_mutex> lock(pluginMutex);
	int count = 0;
	for (Plugin* plugin : stagedPlugins) {
		if (!getPlugin(plugin->slug)) {
			addPluginLocked(plugin);
			count++;
		}
		else {
			destroyPlugin(plugin);
		}
	}
	stagedPlugins.clear();
	if (count > 0)
		pluginsRevision.fetch_add(count, std::memory_order_release);
	return count;
}

int getPluginsRevision() {
	return pluginsRevision.load(std::memory_order_acquire);
}

static std::string findPluginPathBySlug(const std::string& pluginSlug) {
	// Fast path: directory names match plugin slugs for standard installs.
	std::string direct = system::join(pluginsPath, pluginSlug);
	if (system::isDirectory(direct) && system::isFile(system::join(direct, "plugin.json")))
		return direct;
	// Slow path: scan manifests.
	for (const std::string& pluginPath : system::getEntries(pluginsPath)) {
		if (!system::isDirectory(pluginPath))
			continue;
		if (readPluginManifestSlug(pluginPath) == pluginSlug)
			return pluginPath;
	}
	return "";
}

bool loadPluginBySlug(const std::string& pluginSlug) {
	if (pluginSlug.empty() || !isSlugValid(pluginSlug))
		return false;
	{
		std::lock_guard<std::recursive_mutex> lock(pluginMutex);
		if (getPlugin(pluginSlug))
			return true;
		if (promoteStagedPluginLocked(pluginSlug))
			return true;
	}
	if (settings::safeMode)
		return false;

	std::string pluginPath = findPluginPathBySlug(pluginSlug);
	if (pluginPath.empty())
		return false;

	std::lock_guard<std::mutex> loadLock(pluginLoadMutex);
	{
		std::lock_guard<std::recursive_mutex> lock(pluginMutex);
		if (getPlugin(pluginSlug))
			return true;
		if (promoteStagedPluginLocked(pluginSlug))
			return true;
	}
	Plugin* plugin = loadPluginInternal(pluginPath);
	if (!plugin)
		return false;
	{
		std::lock_guard<std::recursive_mutex> lock(pluginMutex);
		addPluginLocked(plugin);
		pluginsRevision.fetch_add(1, std::memory_order_release);
	}
	return true;
}


static void destroyPlugin(Plugin* plugin) {
	void* handle = plugin->handle;

	// Call destroy() if defined in the plugin library
	typedef void (*DestroyCallback)();
	DestroyCallback destroyCallback = NULL;
	if (handle) {
		destroyCallback = (DestroyCallback) getSymbol(handle, "destroy");
	}
	if (destroyCallback) {
		try {
			destroyCallback();
		}
		catch (Exception& e) {
			WARN("Could not destroy plugin %s", plugin->slug.c_str());
		}
	}

	// We must delete the Plugin instance *before* freeing the library, because the vtables of Model subclasses are defined in the library, which are needed in the Plugin destructor.
	delete plugin;

	// Free library handle
	if (handle) {
#if defined ARCH_WIN
		FreeLibrary((HINSTANCE) handle);
#else
		dlclose(handle);
#endif
	}
}


void destroy() {
	stopLoadingUserPlugins();
	std::lock_guard<std::recursive_mutex> lock(pluginMutex);
	while (!stagedPlugins.empty()) {
		Plugin* plugin = stagedPlugins.back();
		stagedPlugins.pop_back();
		destroyPlugin(plugin);
	}
	while (!plugins.empty()) {
		Plugin* plugin = plugins.back();
		INFO("Destroying plugin %s", plugin->name.c_str());
		destroyPlugin(plugin);
		plugins.pop_back();
	}
	pluginsBySlug.clear();
	assert(plugins.empty());
}


void settingsMergeJson(json_t* rootJ) {
	// Hold the registry lock across callbacks so plugin libraries cannot be
	// unloaded while their settingsToJson() code is running.
	PluginLock lock;
	std::vector<std::pair<std::string, void*>> snapshot;
	snapshot.reserve(plugins.size());
	for (Plugin* plugin : plugins) {
		if (plugin)
			snapshot.push_back(std::make_pair(plugin->slug, plugin->handle));
	}
	for (const auto& entry : snapshot) {
		auto settingsToJson = (decltype(&::settingsToJson)) getSymbol(entry.second, "settingsToJson");
		if (settingsToJson) {
			json_t* settingsJ = settingsToJson();
			if (settingsJ)
				json_object_set_new(rootJ, entry.first.c_str(), settingsJ);
			else
				json_object_del(rootJ, entry.first.c_str());
		}
		else {
			json_object_del(rootJ, entry.first.c_str());
		}
	}
}


/** Given slug => fallback slug.
Supports bidirectional fallbacks.
To request fallback slugs to be added to this list, contact VCV support.
*/
static const std::map<std::string, std::string> pluginSlugFallbacks = {
	{"VultModulesFree", "VultModules"},
	{"VultModules", "VultModulesFree"},
	{"AudibleInstrumentsPreview", "AudibleInstruments"},
	{"SequelSequencers", "DanielDavies"},
	{"DelexanderVol1", "DelexandraVol1"},
	{"VCV-Pro", "Fundamental"},
	// {"", ""},
};


Plugin* getPlugin(const std::string& pluginSlug) {
	if (pluginSlug.empty())
		return NULL;
	std::lock_guard<std::recursive_mutex> lock(pluginMutex);

	auto it = pluginsBySlug.find(pluginSlug);
	if (it != pluginsBySlug.end())
		return it->second;
	return NULL;
}


void loadPluginsForJson(json_t* rootJ) {
	if (!rootJ)
		return;
	json_t* modulesJ = json_object_get(rootJ, "modules");
	if (!modulesJ || !json_is_array(modulesJ))
		return;
	size_t index;
	json_t* moduleJ;
	json_array_foreach(modulesJ, index, moduleJ) {
		json_t* pluginSlugJ = json_object_get(moduleJ, "plugin");
		if (!pluginSlugJ || !json_is_string(pluginSlugJ))
			continue;
		std::string slug = normalizeSlug(json_string_value(pluginSlugJ));
		if (slug.empty() || getPlugin(slug))
			continue;
		if (loadPluginBySlug(slug))
			continue;
		auto it = pluginSlugFallbacks.find(slug);
		if (it != pluginSlugFallbacks.end())
			loadPluginBySlug(it->second);
	}
}


Plugin* getPluginFallback(const std::string& pluginSlug) {
	if (pluginSlug.empty())
		return NULL;

	// Attempt example plugin
	Plugin* p = getPlugin(pluginSlug);
	if (p)
		return p;

	// Attempt fallback plugin slug
	auto it = pluginSlugFallbacks.find(pluginSlug);
	if (it != pluginSlugFallbacks.end())
		return getPlugin(it->second);

	return NULL;
}


/** Given slug => fallback slug.
Correctly handles bidirectional fallbacks.
To request fallback slugs to be added to this list, open a GitHub issue.
*/
using PluginModuleSlug = std::tuple<std::string, std::string>;
static const std::map<PluginModuleSlug, PluginModuleSlug> moduleSlugFallbacks = {
	{{"MindMeld-ShapeMasterPro", "ShapeMasterPro"}, {"MindMeldModular", "ShapeMaster"}},
	{{"MindMeldModular", "ShapeMaster"}, {"MindMeld-ShapeMasterPro", "ShapeMasterPro"}},
	// {{"", ""}, {"", ""}},
};


Model* getModel(const std::string& pluginSlug, const std::string& modelSlug) {
	if (pluginSlug.empty() || modelSlug.empty())
		return NULL;

	Plugin* p = getPlugin(pluginSlug);
	if (!p)
		return NULL;

	return p->getModel(modelSlug);
}


Model* getModelFallback(const std::string& pluginSlug, const std::string& modelSlug) {
	if (pluginSlug.empty() || modelSlug.empty())
		return NULL;

	// Attempt exact plugin and model
	Model* m = getModel(pluginSlug, modelSlug);
	if (m)
		return m;

	// Attempt fallback module
	auto it = moduleSlugFallbacks.find(std::make_tuple(pluginSlug, modelSlug));
	if (it != moduleSlugFallbacks.end()) {
		Model* m = getModel(std::get<0>(it->second), std::get<1>(it->second));
		if (m)
			return m;
	}

	// Attempt fallback plugin
	auto it2 = pluginSlugFallbacks.find(pluginSlug);
	if (it2 != pluginSlugFallbacks.end()) {
		Model* m = getModel(it2->second, modelSlug);
		if (m)
			return m;
	}

	return NULL;
}


Model* modelFromJson(json_t* moduleJ) {
	// Get slugs
	json_t* pluginSlugJ = json_object_get(moduleJ, "plugin");
	if (!pluginSlugJ)
		throw Exception("\"plugin\" property not found in module JSON");
	std::string pluginSlug = json_string_value(pluginSlugJ);
	pluginSlug = normalizeSlug(pluginSlug);

	json_t* modelSlugJ = json_object_get(moduleJ, "model");
	if (!modelSlugJ)
		throw Exception("\"model\" property not found in module JSON");
	std::string modelSlug = json_string_value(modelSlugJ);
	modelSlug = normalizeSlug(modelSlug);

	// Get Model
	Model* model = getModelFallback(pluginSlug, modelSlug);
	if (!model)
		throw Exception("Could not find module %s/%s", pluginSlug.c_str(), modelSlug.c_str());
	return model;
}


bool isSlugValid(const std::string& slug) {
	for (char c : slug) {
		if (!(std::isalnum(c) || c == '-' || c == '_'))
			return false;
	}
	return true;
}


std::string normalizeSlug(const std::string& slug) {
	std::string s;
	for (char c : slug) {
		if (!(std::isalnum(c) || c == '-' || c == '_'))
			continue;
		s += c;
	}
	return s;
}


std::string pluginsPath;
std::vector<Plugin*> plugins;


} // namespace plugin
} // namespace rack
