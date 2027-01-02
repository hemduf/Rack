#include <jansson.h>

#include <algorithm>

#include <settings.hpp>
#include <app/Navigation.hpp>
#include "app/NavigationStore.hpp"
#include "app/AtomicFile.hpp"
#include "plugin_settings_internal.hpp"
#include "settings_internal.hpp"
#include <library.hpp>
#include <window/Window.hpp>
#include <plugin.hpp>
#include <plugin/Plugin.hpp>
#include <app/Scene.hpp>
#include <engine/Engine.hpp>
#include <context.hpp>
#include <patch.hpp>
#include <asset.hpp>
#include <system.hpp>

#include <memory>
#include <mutex>
#include <utility>
#include <vector>
#if defined ARCH_WIN
	#define WIN32_LEAN_AND_MEAN
	#include <windows.h>
#else
	#include <dlfcn.h>
#endif


namespace rack {
namespace settings {


std::string settingsPath;
bool devMode = false;
bool headless = false;
bool isPlugin = false;
bool restart = false;

std::string language = "en";
bool safeMode = false;
std::string token;
bool windowMaximized = false;
math::Vec windowSize = math::Vec(1024, 720);
math::Vec windowPos = math::Vec(NAN, NAN);
bool invertZoom = false;
bool mouseWheelZoom = false;
float pixelRatio = 0.0;
std::string uiTheme = "dark";
float cableOpacity = 0.5;
float cableTension = 1.0;
float rackBrightness = 1.0;
float spotlightBrightness = 0.2;
float spotlightRadius = 300.0;
float haloBrightness = 0.25;
bool allowCursorLock = true;
KnobMode knobMode = KNOB_MODE_LINEAR;
bool knobScroll = false;
float knobLinearSensitivity = 0.001f;
float knobScrollSensitivity = 0.001f;
float sampleRate = 0;
int threadCount = 1;
bool tooltips = true;
bool cpuMeter = false;
bool lockModules = false;
bool squeezeModules = true;
bool preferDarkPanels = false;
#if defined ARCH_MAC
	// Most Mac GPUs can't handle rendering the screen every frame, so use 30 Hz by default.
	float frameRateLimit = 30.f;
#else
	float frameRateLimit = 60.f;
#endif
float autosaveInterval = 15.0;
bool skipLoadOnLaunch = false;
std::string lastPatchDirectory;
std::string lastSelectionDirectory;
std::list<std::string> recentPatchPaths;
bool cableAutoRotate = true;
std::vector<NVGcolor> cableColors;
std::vector<std::string> cableLabels;
bool autoCheckUpdates = true;
bool verifyHttpsCerts = true;
bool showTipsOnLaunch = true;
int tipIndex = -1;
bool mcpEnabled = true;
int mcpPort = 37492;
bool designerShowGrid = true;
bool designerSnapGrid = true;
int designerGridSize = 8;
BrowserSort browserSort = BROWSER_SORT_UPDATED;
float browserZoom = -1.f;
bool browserPinned = false;
float browserSidebarWidth = 380.f;
json_t* pluginSettingsJ = NULL;
std::map<std::string, std::map<std::string, ModuleInfo>> moduleInfos;
/** Custom module keywords, stored outside ModuleInfo to keep the public ABI layout stable. */
static std::map<std::string, std::map<std::string, std::string>> moduleKeywords;
static std::mutex moduleKeywordsMutex;
std::map<std::string, PluginWhitelist> moduleWhitelist;
int moduleRevision = 0;
std::vector<LibraryProvider> libraryProviders;


/* Lock ordering:
 *   plugin::PluginLock (pluginMutex) is outermost.
 *   gSettingsSaveMutex (serializes save/load transactions) -> gPluginSettingsMutex
 *   (protects pluginSettingsJ).
 * Plugin loading can run plugin callbacks while holding PluginLock, so plugin
 * code must never acquire PluginLock while holding a settings mutex. External
 * plugin settingsToJson()/settingsFromJson() callbacks are invoked under
 * PluginLock only, never while gSettingsSaveMutex or gPluginSettingsMutex is
 * held.
 */
static std::recursive_mutex gSettingsSaveMutex;
static std::mutex gPluginSettingsMutex;


namespace {


struct PluginSettingsSnapshot {
	std::string slug;
	void* handle = NULL;
};


/** Copies the loaded plugin list under PluginLock, then invokes plugin
settingsToJson() callbacks while PluginLock stays held so plugin libraries
cannot be unloaded during the callbacks. The merge happens on a snapshot object
so settings::save() never mutates pluginSettingsJ or races plugin commits.
gPluginSettingsMutex is not held during callbacks.
*/
static void mergePluginSettingsSafe(json_t* target) {
	if (!target || !json_is_object(target))
		return;
	plugin::PluginLock lock;
	std::vector<PluginSettingsSnapshot> snapshot;
	snapshot.reserve(plugin::plugins.size());
	for (plugin::Plugin* p : plugin::plugins) {
		if (!p)
			continue;
		PluginSettingsSnapshot s;
		s.slug = p->slug;
		s.handle = p->handle;
		snapshot.push_back(std::move(s));
	}
	typedef json_t* (*SettingsToJsonFn)();
	for (const PluginSettingsSnapshot& s : snapshot) {
		void* symbol = NULL;
#if defined ARCH_WIN
		if (s.handle)
			symbol = (void*) GetProcAddress((HMODULE) s.handle, "settingsToJson");
#else
		if (s.handle)
			symbol = dlsym(s.handle, "settingsToJson");
#endif
		if (symbol) {
			SettingsToJsonFn settingsToJson = (SettingsToJsonFn) symbol;
			json_t* settingsJ = settingsToJson();
			if (settingsJ)
				json_object_set_new(target, s.slug.c_str(), settingsJ);
			else
				json_object_del(target, s.slug.c_str());
		}
		else {
			json_object_del(target, s.slug.c_str());
		}
	}
}


/** Returns a new JSON object containing persisted pluginSettingsJ merged with
plugins' settingsToJson() callbacks. The callbacks run under PluginLock only;
no settings mutex is held while plugin code executes.
*/
static json_t* buildPluginSettingsJson() {
	json_t* pluginSettings = NULL;
	{
		std::lock_guard<std::mutex> lock(gPluginSettingsMutex);
		if (pluginSettingsJ && json_is_object(pluginSettingsJ))
			pluginSettings = json_deep_copy(pluginSettingsJ);
	}
	if (!pluginSettings)
		pluginSettings = json_object();
	mergePluginSettingsSafe(pluginSettings);
	return pluginSettings;
}


} // namespace


namespace internal {


json_t* pluginSettingsSnapshot() {
	std::lock_guard<std::mutex> lock(gPluginSettingsMutex);
	if (!pluginSettingsJ)
		return NULL;
	return json_deep_copy(pluginSettingsJ);
}


std::map<std::string, std::map<std::string, std::string>> moduleKeywordsSnapshot() {
	std::lock_guard<std::mutex> lock(moduleKeywordsMutex);
	return moduleKeywords;
}


} // namespace internal


ModuleInfo* getModuleInfo(const std::string& pluginSlug, const std::string& moduleSlug) {
	auto pluginIt = moduleInfos.find(pluginSlug);
	if (pluginIt == moduleInfos.end())
		return NULL;
	auto moduleIt = pluginIt->second.find(moduleSlug);
	if (moduleIt == pluginIt->second.end())
		return NULL;
	return &moduleIt->second;
}


std::string internal::getModuleKeywords(const std::string& pluginSlug, const std::string& moduleSlug) {
	std::lock_guard<std::mutex> lock(moduleKeywordsMutex);
	auto pluginIt = moduleKeywords.find(pluginSlug);
	if (pluginIt == moduleKeywords.end())
		return "";
	auto moduleIt = pluginIt->second.find(moduleSlug);
	if (moduleIt == pluginIt->second.end())
		return "";
	return moduleIt->second;
}


void internal::setModuleKeywords(const std::string& pluginSlug, const std::string& moduleSlug, const std::string& keywords) {
	std::lock_guard<std::mutex> lock(moduleKeywordsMutex);
	if (keywords.empty()) {
		auto pluginIt = moduleKeywords.find(pluginSlug);
		if (pluginIt == moduleKeywords.end())
			return;
		pluginIt->second.erase(moduleSlug);
		if (pluginIt->second.empty())
			moduleKeywords.erase(pluginIt);
		return;
	}
	moduleKeywords[pluginSlug][moduleSlug] = keywords;
}


bool isModuleWhitelisted(const std::string& pluginSlug, const std::string& moduleSlug) {
	auto pluginIt = moduleWhitelist.find(pluginSlug);
	// All modules in a plugin are visible if plugin set is empty.
	if (pluginIt == moduleWhitelist.end())
		return true;
	// All modules in a plugin are visible if plugin set is subscribed.
	const PluginWhitelist& plugin = pluginIt->second;
	if (plugin.subscribed)
		return true;
	// Check if plugin whitelist contains module
	auto moduleIt = plugin.moduleSlugs.find(moduleSlug);
	if (moduleIt == plugin.moduleSlugs.end())
		return false;
	return true;
}


void resetCables() {
	cableColors = {
		color::fromHexString("#f3374b"), // red
		color::fromHexString("#ffb437"), // yellow
		color::fromHexString("#00b56e"), // green
		color::fromHexString("#3695ef"), // blue
		color::fromHexString("#8b4ade"), // purple
	};
	cableLabels.clear();
	cableLabels.resize(cableColors.size());
}


static LibraryProvider makeLegacyProvider(const std::string& legacyToken = "") {
	LibraryProvider provider;
	provider.id = "vcv";
	provider.name = "VCV Rack";
	provider.url = API_URL;
	provider.token = legacyToken;
	provider.enabled = true;
	provider.builtin = true;
	return provider;
}

/** Ensures the built-in VCV Rack provider exists, is first and has a usable URL. */
static void ensureLegacyProvider() {
	LibraryProvider legacy;
	bool found = false;
	std::vector<LibraryProvider> others;
	for (LibraryProvider& provider : libraryProviders) {
		provider.builtin = (provider.id == "vcv");
		if (provider.id == "vcv") {
			if (!found) {
				legacy = provider;
				found = true;
			}
		}
		else {
			others.push_back(provider);
		}
	}
	if (!found)
		legacy = makeLegacyProvider(token);
	legacy.id = "vcv";
	legacy.builtin = true;
	if (legacy.name.empty())
		legacy.name = "VCV Rack";
	// The built-in provider always talks to the VCV API, so a corrupted or
	// edited settings file can never redirect the legacy token elsewhere.
	legacy.url = API_URL;
	libraryProviders.clear();
	libraryProviders.push_back(legacy);
	for (LibraryProvider& provider : others)
		libraryProviders.push_back(provider);
}


void init() {
	settingsPath = asset::user("settings.json");
	resetCables();
	libraryProviders.clear();
	libraryProviders.push_back(makeLegacyProvider(token));
}


void destroy() {
	std::lock_guard<std::recursive_mutex> saveLock(gSettingsSaveMutex);
	std::lock_guard<std::mutex> lock(gPluginSettingsMutex);
	if (pluginSettingsJ) {
		json_decref(pluginSettingsJ);
		pluginSettingsJ = NULL;
	}
}


/** Builds the settings object with an already-collected pluginSettings object
(ownership of `pluginSettings` is transferred to the result). Callers that
need settings lock serialization build plugin settings before acquiring
gSettingsSaveMutex so plugin callbacks never run under a settings mutex.
*/
static json_t* toJsonWithPluginSettings(json_t* pluginSettings) {
	json_t* rootJ = json_object();

	json_object_set_new(rootJ, "language", json_string(language.c_str()));

	// Always disable safe mode when settings are saved.
	json_object_set_new(rootJ, "safeMode", json_boolean(false));

	// Snapshot providers under the library's lock; login/check threads may
	// update provider tokens while autosave runs on the UI thread.
	std::vector<LibraryProvider> providersSnapshot = library::getProviders();
	std::string legacyToken;
	for (const LibraryProvider& provider : providersSnapshot) {
		if (provider.id == "vcv") {
			legacyToken = provider.token;
			break;
		}
	}
	json_object_set_new(rootJ, "token", json_string(legacyToken.c_str()));

	json_t* libraryProvidersJ = json_array();
	for (const LibraryProvider& provider : providersSnapshot) {
		json_t* providerJ = json_object();
		json_object_set_new(providerJ, "id", json_string(provider.id.c_str()));
		json_object_set_new(providerJ, "name", json_string(provider.name.c_str()));
		json_object_set_new(providerJ, "url", json_string(provider.url.c_str()));
		json_object_set_new(providerJ, "token", json_string(provider.token.c_str()));
		json_object_set_new(providerJ, "enabled", json_boolean(provider.enabled));
		json_array_append_new(libraryProvidersJ, providerJ);
	}
	json_object_set_new(rootJ, "libraryProviders", libraryProvidersJ);

	json_object_set_new(rootJ, "windowMaximized", json_boolean(windowMaximized));

	json_t* windowSizeJ = json_pack("[f, f]", windowSize.x, windowSize.y);
	json_object_set_new(rootJ, "windowSize", windowSizeJ);

	json_t* windowPosJ = json_pack("[f, f]", windowPos.x, windowPos.y);
	json_object_set_new(rootJ, "windowPos", windowPosJ);

	app::nav::Settings navSettings = app::nav::getSettings();
	json_t* navigationJ = json_object();
	json_object_set_new(navigationJ, "preset", json_integer(navSettings.preset));
	json_object_set_new(navigationJ, "wheelMode", json_integer(navSettings.wheelMode));
	json_object_set_new(navigationJ, "invertZoom", json_boolean(navSettings.invertZoom));
	json_object_set_new(navigationJ, "zoomPivot", json_integer(navSettings.zoomPivot));
	json_object_set_new(navigationJ, "panMiddleDrag", json_boolean(navSettings.panMiddleDrag));
	json_object_set_new(navigationJ, "panRightDrag", json_boolean(navSettings.panRightDrag));
	json_object_set_new(navigationJ, "panSpaceDrag", json_boolean(navSettings.panSpaceDrag));
	json_object_set_new(navigationJ, "handTool", json_boolean(navSettings.handTool));
	json_object_set_new(navigationJ, "arrowPan", json_boolean(navSettings.arrowPan));
	json_object_set_new(navigationJ, "shortcutsRack", json_boolean(navSettings.shortcutsRack));
	json_object_set_new(navigationJ, "shortcutsDesign", json_boolean(navSettings.shortcutsDesign));
	json_object_set_new(navigationJ, "zoomRangeWide", json_boolean(navSettings.zoomRangeWide));
	json_object_set_new(rootJ, "navigation", navigationJ);

	// Legacy keys kept in sync for older builds.
	json_object_set_new(rootJ, "invertZoom", json_boolean(navSettings.invertZoom));
	json_object_set_new(rootJ, "mouseWheelZoom", json_boolean(navSettings.wheelMode == app::nav::WHEEL_ZOOM));

	json_object_set_new(rootJ, "pixelRatio", json_real(pixelRatio));

	json_object_set_new(rootJ, "uiTheme", json_string(uiTheme.c_str()));

	json_object_set_new(rootJ, "cableOpacity", json_real(cableOpacity));

	json_object_set_new(rootJ, "cableTension", json_real(cableTension));

	json_object_set_new(rootJ, "rackBrightness", json_real(rackBrightness));

	json_object_set_new(rootJ, "spotlightBrightness", json_real(spotlightBrightness));

	json_object_set_new(rootJ, "spotlightRadius", json_real(spotlightRadius));

	json_object_set_new(rootJ, "haloBrightness", json_real(haloBrightness));

	json_object_set_new(rootJ, "allowCursorLock", json_boolean(allowCursorLock));

	json_object_set_new(rootJ, "knobMode", json_integer((int) knobMode));

	json_object_set_new(rootJ, "knobScroll", json_boolean(knobScroll));

	json_object_set_new(rootJ, "knobLinearSensitivity", json_real(knobLinearSensitivity));

	json_object_set_new(rootJ, "knobScrollSensitivity", json_real(knobScrollSensitivity));

	json_object_set_new(rootJ, "sampleRate", json_real(sampleRate));

	json_object_set_new(rootJ, "threadCount", json_integer(threadCount));

	json_object_set_new(rootJ, "tooltips", json_boolean(tooltips));

	json_object_set_new(rootJ, "cpuMeter", json_boolean(cpuMeter));

	json_object_set_new(rootJ, "lockModules", json_boolean(lockModules));

	json_object_set_new(rootJ, "squeezeModules", json_boolean(squeezeModules));

	json_object_set_new(rootJ, "preferDarkPanels", json_boolean(preferDarkPanels));

	json_object_set_new(rootJ, "frameRateLimit", json_real(frameRateLimit));

	json_object_set_new(rootJ, "autosaveInterval", json_real(autosaveInterval));

	if (skipLoadOnLaunch)
		json_object_set_new(rootJ, "skipLoadOnLaunch", json_boolean(true));

	json_object_set_new(rootJ, "lastPatchDirectory", json_stringn(lastPatchDirectory.c_str(), lastPatchDirectory.size()));

	json_object_set_new(rootJ, "lastSelectionDirectory", json_stringn(lastSelectionDirectory.c_str(), lastSelectionDirectory.size()));

	json_t* recentPatchPathsJ = json_array();
	for (const std::string& path : recentPatchPaths) {
		json_array_append_new(recentPatchPathsJ, json_string(path.c_str()));
	}
	json_object_set_new(rootJ, "recentPatchPaths", recentPatchPathsJ);

	json_t* cableColorsJ = json_array();
	for (const NVGcolor& cableColor : cableColors) {
		std::string colorStr = color::toHexString(cableColor);
		json_array_append_new(cableColorsJ, json_string(colorStr.c_str()));
	}
	json_object_set_new(rootJ, "cableColors", cableColorsJ);

	json_t* cableLabelsJ = json_array();
	for (const std::string& cableLabel : cableLabels) {
		json_array_append_new(cableLabelsJ, json_string(cableLabel.c_str()));
	}
	json_object_set_new(rootJ, "cableLabels", cableLabelsJ);

	json_object_set_new(rootJ, "cableAutoRotate", json_boolean(cableAutoRotate));

	json_object_set_new(rootJ, "autoCheckUpdates", json_boolean(autoCheckUpdates));

	json_object_set_new(rootJ, "verifyHttpsCerts", json_boolean(verifyHttpsCerts));

	json_object_set_new(rootJ, "showTipsOnLaunch", json_boolean(showTipsOnLaunch));

	json_object_set_new(rootJ, "tipIndex", json_integer(tipIndex));

	json_object_set_new(rootJ, "mcpEnabled", json_boolean(mcpEnabled));

	json_object_set_new(rootJ, "mcpPort", json_integer(mcpPort));
	json_object_set_new(rootJ, "designerShowGrid", json_boolean(designerShowGrid));
	json_object_set_new(rootJ, "designerSnapGrid", json_boolean(designerSnapGrid));
	json_object_set_new(rootJ, "designerGridSize", json_integer(designerGridSize));

	json_object_set_new(rootJ, "browserSort", json_integer((int) browserSort));

	json_object_set_new(rootJ, "browserZoom", json_real(browserZoom));

	json_object_set_new(rootJ, "browserPinned", json_boolean(browserPinned));

	json_object_set_new(rootJ, "browserSidebarWidth", json_real(browserSidebarWidth));

	// Attach the pre-collected plugin settings snapshot.
	json_object_set_new(rootJ, "pluginSettings", pluginSettings ? pluginSettings : json_object());

	// moduleInfos (including keyword-only entries stored outside ModuleInfo)
	std::map<std::string, std::map<std::string, std::string>> keywordSnapshot = internal::moduleKeywordsSnapshot();
	json_t* moduleInfosJ = json_object();
	std::vector<std::string> moduleInfoPluginSlugs;
	moduleInfoPluginSlugs.reserve(moduleInfos.size() + keywordSnapshot.size());
	for (const auto& pluginPair : moduleInfos)
		moduleInfoPluginSlugs.push_back(pluginPair.first);
	for (const auto& keywordPair : keywordSnapshot) {
		if (!moduleInfos.count(keywordPair.first))
			moduleInfoPluginSlugs.push_back(keywordPair.first);
	}
	for (const std::string& pluginSlug : moduleInfoPluginSlugs) {
		json_t* pluginJ = json_object();
		auto moduleInfosIt = moduleInfos.find(pluginSlug);
		auto keywordsIt = keywordSnapshot.find(pluginSlug);
		auto addModule = [&](const std::string& moduleSlug, const ModuleInfo* m, const std::string& keywords) {
			json_t* moduleJ = json_object();
			// To make settings.json smaller, only set properties if not default values.
			if (m) {
				if (!m->enabled)
					json_object_set_new(moduleJ, "enabled", json_boolean(m->enabled));
				if (m->favorite)
					json_object_set_new(moduleJ, "favorite", json_boolean(m->favorite));
				if (m->added > 0)
					json_object_set_new(moduleJ, "added", json_integer(m->added));
				if (std::isfinite(m->lastAdded))
					json_object_set_new(moduleJ, "lastAdded", json_real(m->lastAdded));
			}
			if (!keywords.empty())
				json_object_set_new(moduleJ, "keywords", json_string(keywords.c_str()));
			if (json_object_size(moduleJ))
				json_object_set_new(pluginJ, moduleSlug.c_str(), moduleJ);
			else
				json_decref(moduleJ);
		};
		if (moduleInfosIt != moduleInfos.end()) {
			for (const auto& modulePair : moduleInfosIt->second) {
				std::string keywords;
				if (keywordsIt != keywordSnapshot.end()) {
					auto keywordIt = keywordsIt->second.find(modulePair.first);
					if (keywordIt != keywordsIt->second.end())
						keywords = keywordIt->second;
				}
				addModule(modulePair.first, &modulePair.second, keywords);
			}
			if (keywordsIt != keywordSnapshot.end()) {
				for (const auto& keywordPair : keywordsIt->second) {
					if (!moduleInfosIt->second.count(keywordPair.first))
						addModule(keywordPair.first, NULL, keywordPair.second);
				}
			}
		}
		else if (keywordsIt != keywordSnapshot.end()) {
			for (const auto& keywordPair : keywordsIt->second)
				addModule(keywordPair.first, NULL, keywordPair.second);
		}
		if (json_object_size(pluginJ))
			json_object_set_new(moduleInfosJ, pluginSlug.c_str(), pluginJ);
		else
			json_decref(pluginJ);
	}
	json_object_set_new(rootJ, "moduleInfos", moduleInfosJ);

	// moduleWhitelist
	json_t* moduleWhitelistJ = json_object();
	for (const auto& pluginPair : moduleWhitelist) {
		const PluginWhitelist& plugin = pluginPair.second;
		json_t* pluginJ;

		// If plugin is subscribed, set to true, otherwise an array of module slugs.
		if (plugin.subscribed) {
			pluginJ = json_true();
		}
		else {
			pluginJ = json_array();
			for (const std::string& moduleSlug : plugin.moduleSlugs) {
				json_array_append_new(pluginJ, json_stringn(moduleSlug.c_str(), moduleSlug.size()));
			}
		}

		json_object_set_new(moduleWhitelistJ, pluginPair.first.c_str(), pluginJ);
	}
	json_object_set_new(rootJ, "moduleWhitelist", moduleWhitelistJ);

	return rootJ;
}


json_t* toJson() {
	// Merge plugin settings into a snapshot instead of replacing/mutating
	// pluginSettingsJ, so plugins that fail to load keep their saved settings
	// and concurrent plugin commits cannot race this save.
	return toJsonWithPluginSettings(buildPluginSettingsJson());
}


void fromJson(json_t* rootJ) {
	std::lock_guard<std::recursive_mutex> saveLock(gSettingsSaveMutex);
	json_t* languageJ = json_object_get(rootJ, "language");
	if (languageJ)
		language = json_string_value(languageJ);

	json_t* safeModeJ = json_object_get(rootJ, "safeMode");
	if (safeModeJ) {
		// If safe mode is enabled (e.g. by command line flag), don't disable it when loading.
		if (json_boolean_value(safeModeJ))
			safeMode = true;
	}

	json_t* tokenJ = json_object_get(rootJ, "token");
	bool hasLegacyToken = tokenJ && json_is_string(tokenJ);
	if (hasLegacyToken)
		token = json_string_value(tokenJ);

	// Load library providers, migrating the legacy VCV token when needed.
	libraryProviders.clear();
	json_t* libraryProvidersJ = json_object_get(rootJ, "libraryProviders");
	if (libraryProvidersJ && json_is_array(libraryProvidersJ)) {
		size_t providerIndex;
		json_t* providerJ;
		json_array_foreach(libraryProvidersJ, providerIndex, providerJ) {
			if (!json_is_object(providerJ))
				continue;
			LibraryProvider provider;
			json_t* idJ = json_object_get(providerJ, "id");
			if (!idJ || !json_is_string(idJ))
				continue;
			provider.id = json_string_value(idJ);
			if (provider.id.empty())
				continue;
			bool duplicate = false;
			for (const LibraryProvider& existing : libraryProviders) {
				if (existing.id == provider.id) {
					duplicate = true;
					break;
				}
			}
			if (duplicate)
				continue;
			json_t* nameJ = json_object_get(providerJ, "name");
			provider.name = (nameJ && json_is_string(nameJ)) ? json_string_value(nameJ) : provider.id;
			if (provider.name.empty())
				provider.name = provider.id;
			json_t* urlJ = json_object_get(providerJ, "url");
			provider.url = (urlJ && json_is_string(urlJ)) ? json_string_value(urlJ) : "";
			if (provider.url.empty())
				continue;
			json_t* providerTokenJ = json_object_get(providerJ, "token");
			if (providerTokenJ && json_is_string(providerTokenJ))
				provider.token = json_string_value(providerTokenJ);
			json_t* enabledJ = json_object_get(providerJ, "enabled");
			provider.enabled = enabledJ ? json_boolean_value(enabledJ) : true;
			provider.builtin = (provider.id == "vcv");
			libraryProviders.push_back(provider);
		}
	}
	ensureLegacyProvider();
	// Migrate the legacy VCV token. A non-empty top-level token wins; when it
	// is empty, keep a persisted built-in provider token instead of logging out.
	if (hasLegacyToken && !token.empty()) {
		for (LibraryProvider& provider : libraryProviders) {
			if (provider.id == "vcv")
				provider.token = token;
		}
	}
	else {
		for (LibraryProvider& provider : libraryProviders) {
			if (provider.id == "vcv" && !provider.token.empty()) {
				token = provider.token;
				break;
			}
		}
	}

	json_t* windowMaximizedJ = json_object_get(rootJ, "windowMaximized");
	if (windowMaximizedJ)
		windowMaximized = json_boolean_value(windowMaximizedJ);

	json_t* windowSizeJ = json_object_get(rootJ, "windowSize");
	if (windowSizeJ) {
		double x, y;
		json_unpack(windowSizeJ, "[F, F]", &x, &y);
		windowSize = math::Vec(x, y);
	}

	json_t* windowPosJ = json_object_get(rootJ, "windowPos");
	if (windowPosJ) {
		double x, y;
		json_unpack(windowPosJ, "[F, F]", &x, &y);
		windowPos = math::Vec(x, y);
	}

	app::nav::Settings navigation = app::nav::presetSettings(app::nav::PRESET_RACK);
	json_t* navigationJ = json_object_get(rootJ, "navigation");
	if (navigationJ && json_is_object(navigationJ)) {
		json_t* v;
		v = json_object_get(navigationJ, "preset");
		if (v && json_is_integer(v))
			navigation.preset = (int) math::clamp((float) json_integer_value(v), 0.f, 2.f);
		v = json_object_get(navigationJ, "wheelMode");
		if (v && json_is_integer(v))
			navigation.wheelMode = json_integer_value(v) == app::nav::WHEEL_ZOOM ? app::nav::WHEEL_ZOOM : app::nav::WHEEL_PAN;
		v = json_object_get(navigationJ, "invertZoom");
		if (v)
			navigation.invertZoom = json_boolean_value(v);
		v = json_object_get(navigationJ, "zoomPivot");
		if (v && json_is_integer(v))
			navigation.zoomPivot = json_integer_value(v) == app::nav::PIVOT_CENTER ? app::nav::PIVOT_CENTER : app::nav::PIVOT_POINTER;
		v = json_object_get(navigationJ, "panMiddleDrag");
		if (v)
			navigation.panMiddleDrag = json_boolean_value(v);
		v = json_object_get(navigationJ, "panRightDrag");
		if (v)
			navigation.panRightDrag = json_boolean_value(v);
		v = json_object_get(navigationJ, "panSpaceDrag");
		if (v)
			navigation.panSpaceDrag = json_boolean_value(v);
		v = json_object_get(navigationJ, "handTool");
		if (v)
			navigation.handTool = json_boolean_value(v);
		v = json_object_get(navigationJ, "arrowPan");
		if (v)
			navigation.arrowPan = json_boolean_value(v);
		v = json_object_get(navigationJ, "shortcutsRack");
		if (v)
			navigation.shortcutsRack = json_boolean_value(v);
		v = json_object_get(navigationJ, "shortcutsDesign");
		if (!v)
			v = json_object_get(navigationJ, "shortcutsModern"); // migration from early builds
		if (!v)
			v = json_object_get(navigationJ, "shortcutsFigma");
		if (v)
			navigation.shortcutsDesign = json_boolean_value(v);
		v = json_object_get(navigationJ, "zoomRangeWide");
		if (v)
			navigation.zoomRangeWide = json_boolean_value(v);
	}
	else {
		// Migrate legacy flat keys.
		json_t* invertZoomJ = json_object_get(rootJ, "invertZoom");
		if (invertZoomJ)
			navigation.invertZoom = json_boolean_value(invertZoomJ);
		json_t* mouseWheelZoomJ = json_object_get(rootJ, "mouseWheelZoom");
		if (mouseWheelZoomJ && json_boolean_value(mouseWheelZoomJ))
			navigation.wheelMode = app::nav::WHEEL_ZOOM;
		if (navigation.invertZoom || navigation.wheelMode != app::nav::WHEEL_PAN)
			navigation.preset = app::nav::PRESET_CUSTOM;
	}
	app::nav::setDefaultSettings(navigation);
	if (APP)
		app::nav::setSettings(navigation);
	invertZoom = navigation.invertZoom;
	mouseWheelZoom = navigation.wheelMode == app::nav::WHEEL_ZOOM;

	json_t* pixelRatioJ = json_object_get(rootJ, "pixelRatio");
	if (pixelRatioJ)
		pixelRatio = json_number_value(pixelRatioJ);

	json_t* uiThemeJ = json_object_get(rootJ, "uiTheme");
	if (uiThemeJ)
		uiTheme = json_string_value(uiThemeJ);

	json_t* cableOpacityJ = json_object_get(rootJ, "cableOpacity");
	if (cableOpacityJ)
		cableOpacity = json_number_value(cableOpacityJ);

	json_t* cableTensionJ = json_object_get(rootJ, "cableTension");
	if (cableTensionJ)
		cableTension = json_number_value(cableTensionJ);

	json_t* rackBrightnessJ = json_object_get(rootJ, "rackBrightness");
	if (rackBrightnessJ)
		rackBrightness = json_number_value(rackBrightnessJ);

	json_t* spotlightBrightnessJ = json_object_get(rootJ, "spotlightBrightness");
	if (spotlightBrightnessJ)
		spotlightBrightness = json_number_value(spotlightBrightnessJ);

	json_t* spotlightRadiusJ = json_object_get(rootJ, "spotlightRadius");
	if (spotlightRadiusJ)
		spotlightRadius = json_number_value(spotlightRadiusJ);

	json_t* haloBrightnessJ = json_object_get(rootJ, "haloBrightness");
	if (haloBrightnessJ)
		haloBrightness = json_number_value(haloBrightnessJ);

	json_t* allowCursorLockJ = json_object_get(rootJ, "allowCursorLock");
	if (allowCursorLockJ)
		allowCursorLock = json_boolean_value(allowCursorLockJ);

	json_t* knobModeJ = json_object_get(rootJ, "knobMode");
	if (knobModeJ)
		knobMode = (KnobMode) json_integer_value(knobModeJ);

	json_t* knobScrollJ = json_object_get(rootJ, "knobScroll");
	if (knobScrollJ)
		knobScroll = json_boolean_value(knobScrollJ);

	json_t* knobLinearSensitivityJ = json_object_get(rootJ, "knobLinearSensitivity");
	if (knobLinearSensitivityJ)
		knobLinearSensitivity = json_number_value(knobLinearSensitivityJ);

	json_t* knobScrollSensitivityJ = json_object_get(rootJ, "knobScrollSensitivity");
	if (knobScrollSensitivityJ)
		knobScrollSensitivity = json_number_value(knobScrollSensitivityJ);

	json_t* sampleRateJ = json_object_get(rootJ, "sampleRate");
	if (sampleRateJ)
		sampleRate = json_number_value(sampleRateJ);

	json_t* threadCountJ = json_object_get(rootJ, "threadCount");
	if (threadCountJ)
		threadCount = json_integer_value(threadCountJ);

	json_t* tooltipsJ = json_object_get(rootJ, "tooltips");
	if (tooltipsJ)
		tooltips = json_boolean_value(tooltipsJ);

	json_t* cpuMeterJ = json_object_get(rootJ, "cpuMeter");
	if (cpuMeterJ)
		cpuMeter = json_boolean_value(cpuMeterJ);

	json_t* lockModulesJ = json_object_get(rootJ, "lockModules");
	if (lockModulesJ)
		lockModules = json_boolean_value(lockModulesJ);

	json_t* squeezeModulesJ = json_object_get(rootJ, "squeezeModules");
	if (squeezeModulesJ)
		squeezeModules = json_boolean_value(squeezeModulesJ);

	json_t* preferDarkPanelsJ = json_object_get(rootJ, "preferDarkPanels");
	if (preferDarkPanelsJ)
		preferDarkPanels = json_boolean_value(preferDarkPanelsJ);

	// Legacy setting in Rack <2.2
	json_t* frameSwapIntervalJ = json_object_get(rootJ, "frameSwapInterval");
	if (frameSwapIntervalJ) {
		// Assume 60 Hz monitor refresh rate.
		int frameSwapInterval = json_integer_value(frameSwapIntervalJ);
		if (frameSwapInterval > 0)
			frameRateLimit = 60.f / frameSwapInterval;
		else
			frameRateLimit = 0.f;
	}

	json_t* frameRateLimitJ = json_object_get(rootJ, "frameRateLimit");
	if (frameRateLimitJ)
		frameRateLimit = json_number_value(frameRateLimitJ);

	json_t* autosaveIntervalJ = json_object_get(rootJ, "autosaveInterval");
	if (autosaveIntervalJ)
		autosaveInterval = json_number_value(autosaveIntervalJ);

	json_t* skipLoadOnLaunchJ = json_object_get(rootJ, "skipLoadOnLaunch");
	if (skipLoadOnLaunchJ)
		skipLoadOnLaunch = json_boolean_value(skipLoadOnLaunchJ);

	json_t* lastPatchDirectoryJ = json_object_get(rootJ, "lastPatchDirectory");
	if (lastPatchDirectoryJ)
		lastPatchDirectory = json_string_value(lastPatchDirectoryJ);

	json_t* lastSelectionDirectoryJ = json_object_get(rootJ, "lastSelectionDirectory");
	if (lastSelectionDirectoryJ)
		lastSelectionDirectory = json_string_value(lastSelectionDirectoryJ);

	recentPatchPaths.clear();
	json_t* recentPatchPathsJ = json_object_get(rootJ, "recentPatchPaths");
	if (recentPatchPathsJ) {
		size_t i;
		json_t* pathJ;
		json_array_foreach(recentPatchPathsJ, i, pathJ) {
			std::string path = json_string_value(pathJ);
			recentPatchPaths.push_back(path);
		}
	}
	// Update recent patches to use new dir
	if (asset::oldUserDir != "") {
		for (std::string& path : recentPatchPaths) {
			if (string::startsWith(path, asset::oldUserDir)) {
				path.replace(0, asset::oldUserDir.size(), asset::userDir);
			}
		}
	}

	cableColors.clear();
	json_t* cableColorsJ = json_object_get(rootJ, "cableColors");
	if (cableColorsJ) {
		size_t i;
		json_t* cableColorJ;
		json_array_foreach(cableColorsJ, i, cableColorJ) {
			std::string colorStr = json_string_value(cableColorJ);
			cableColors.push_back(color::fromHexString(colorStr));
		}
	}

	cableLabels.clear();
	json_t* cableLabelsJ = json_object_get(rootJ, "cableLabels");
	if (cableLabelsJ) {
		size_t i;
		json_t* cableLabelJ;
		json_array_foreach(cableLabelsJ, i, cableLabelJ) {
			cableLabels.push_back(json_string_value(cableLabelJ));
		}
	}

	json_t* cableAutoRotateJ = json_object_get(rootJ, "cableAutoRotate");
	if (cableAutoRotateJ)
		cableAutoRotate = json_boolean_value(cableAutoRotateJ);

	json_t* autoCheckUpdatesJ = json_object_get(rootJ, "autoCheckUpdates");
	if (autoCheckUpdatesJ)
		autoCheckUpdates = json_boolean_value(autoCheckUpdatesJ);

	json_t* verifyHttpsCertsJ = json_object_get(rootJ, "verifyHttpsCerts");
	if (verifyHttpsCertsJ)
		verifyHttpsCerts = json_boolean_value(verifyHttpsCertsJ);

	json_t* showTipsOnLaunchJ = json_object_get(rootJ, "showTipsOnLaunch");
	if (showTipsOnLaunchJ)
		showTipsOnLaunch = json_boolean_value(showTipsOnLaunchJ);

	json_t* tipIndexJ = json_object_get(rootJ, "tipIndex");
	if (tipIndexJ)
		tipIndex = json_integer_value(tipIndexJ);

	json_t* mcpEnabledJ = json_object_get(rootJ, "mcpEnabled");
	if (mcpEnabledJ)
		mcpEnabled = json_is_true(mcpEnabledJ);

	json_t* mcpPortJ = json_object_get(rootJ, "mcpPort");
	if (mcpPortJ && json_is_integer(mcpPortJ))
		mcpPort = (int) math::clamp((float) json_integer_value(mcpPortJ), 0.f, 65535.f);
	json_t* designerShowGridJ = json_object_get(rootJ, "designerShowGrid");
	if (designerShowGridJ)
		designerShowGrid = json_is_true(designerShowGridJ);
	json_t* designerSnapGridJ = json_object_get(rootJ, "designerSnapGrid");
	if (designerSnapGridJ)
		designerSnapGrid = json_is_true(designerSnapGridJ);
	json_t* designerGridSizeJ = json_object_get(rootJ, "designerGridSize");
	if (designerGridSizeJ && json_is_integer(designerGridSizeJ))
		designerGridSize = (int) math::clamp((float) json_integer_value(designerGridSizeJ), 2.f, 128.f);

	json_t* browserSortJ = json_object_get(rootJ, "browserSort");
	if (browserSortJ)
		browserSort = (BrowserSort) json_integer_value(browserSortJ);

	json_t* browserZoomJ = json_object_get(rootJ, "browserZoom");
	if (browserZoomJ)
		browserZoom = json_number_value(browserZoomJ);

	json_t* browserPinnedJ = json_object_get(rootJ, "browserPinned");
	if (browserPinnedJ)
		browserPinned = json_boolean_value(browserPinnedJ);

	json_t* browserSidebarWidthJ = json_object_get(rootJ, "browserSidebarWidth");
	if (browserSidebarWidthJ)
		browserSidebarWidth = math::clamp((float) json_number_value(browserSidebarWidthJ), 280.f, 720.f);

	// Delete previous pluginSettings object
	{
		std::lock_guard<std::mutex> lock(gPluginSettingsMutex);
		if (pluginSettingsJ) {
			json_decref(pluginSettingsJ);
			pluginSettingsJ = NULL;
		}
		pluginSettingsJ = json_object_get(rootJ, "pluginSettings");
		if (pluginSettingsJ)
			json_incref(pluginSettingsJ);
	}

	moduleInfos.clear();
	{
		std::lock_guard<std::mutex> lock(moduleKeywordsMutex);
		moduleKeywords.clear();
	}
	json_t* moduleInfosJ = json_object_get(rootJ, "moduleInfos");
	if (moduleInfosJ) {
		const char* pluginSlug;
		json_t* pluginJ;
		json_object_foreach(moduleInfosJ, pluginSlug, pluginJ) {
			const char* moduleSlug;
			json_t* moduleJ;
			json_object_foreach(pluginJ, moduleSlug, moduleJ) {
				ModuleInfo m;

				json_t* enabledJ = json_object_get(moduleJ, "enabled");
				if (enabledJ)
					m.enabled = json_boolean_value(enabledJ);

				json_t* favoriteJ = json_object_get(moduleJ, "favorite");
				if (favoriteJ)
					m.favorite = json_boolean_value(favoriteJ);

				json_t* addedJ = json_object_get(moduleJ, "added");
				if (addedJ)
					m.added = json_integer_value(addedJ);

				json_t* lastAddedJ = json_object_get(moduleJ, "lastAdded");
				if (lastAddedJ)
					m.lastAdded = json_number_value(lastAddedJ);

				moduleInfos[pluginSlug][moduleSlug] = m;

				json_t* keywordsJ = json_object_get(moduleJ, "keywords");
				if (keywordsJ && json_is_string(keywordsJ))
					internal::setModuleKeywords(pluginSlug, moduleSlug, json_string_value(keywordsJ));
			}
		}
	}

	moduleWhitelist.clear();
	json_t* moduleWhitelistJ = json_object_get(rootJ, "moduleWhitelist");
	if (moduleWhitelistJ) {
		const char* pluginSlug;
		json_t* pluginJ;
		json_object_foreach(moduleWhitelistJ, pluginSlug, pluginJ) {
			auto& plugin = moduleWhitelist[pluginSlug];

			if (json_is_true(pluginJ)) {
				plugin.subscribed = true;
				continue;
			}

			size_t moduleIndex;
			json_t* moduleJ;
			json_array_foreach(pluginJ, moduleIndex, moduleJ) {
				std::string moduleSlug = json_string_value(moduleJ);
				plugin.moduleSlugs.insert(moduleSlug);
			}
		}
	}
	moduleRevision++;
}

void save(std::string path) {
	bool explicitPath = !path.empty();
	if (!explicitPath) {
		// Plugin/helper instances only read the user's standalone settings;
		// automatic saves from UI actions must not overwrite shared preferences.
		if (isPlugin)
			return;
		path = settingsPath;
	}

	INFO("Saving settings %s", path.c_str());
	// Plugin settingsToJson() callbacks run under PluginLock only (never under
	// a settings mutex). Keep PluginLock held until saveLock is acquired so
	// concurrent saves keep snapshot/write ordering.
	std::unique_ptr<plugin::PluginLock> pluginLock(new plugin::PluginLock);
	json_t* pluginSettings = buildPluginSettingsJson();
	std::lock_guard<std::recursive_mutex> saveLock(gSettingsSaveMutex);
	pluginLock.reset();
	json_t* rootJ = toJsonWithPluginSettings(pluginSettings);
	if (!rootJ)
		return;
	DEFER({json_decref(rootJ);});

	char* dumped = json_dumps(rootJ, JSON_INDENT(2));
	if (!dumped)
		return;
	std::string text(dumped);
	std::free(dumped);

	app::atomicfile::FileLock fileLock;
	std::string lockError;
	if (!fileLock.lock(path, &lockError))
		WARN("Could not lock settings file %s: %s", path.c_str(), lockError.c_str());
	std::string writeError;
	if (!app::atomicfile::writeFileAtomic(path, text, &writeError))
		WARN("Could not save settings %s: %s", path.c_str(), writeError.c_str());
}

void load(std::string path) {
	if (path.empty())
		path = settingsPath;

	INFO("Loading settings %s", path.c_str());
	std::unique_ptr<plugin::PluginLock> pluginLock(new plugin::PluginLock);
	std::lock_guard<std::recursive_mutex> saveLock(gSettingsSaveMutex);
	FILE* file = std::fopen(path.c_str(), "r");
	if (!file)
		return;
	DEFER({std::fclose(file);});

	json_error_t error;
	json_t* rootJ = json_loadf(file, 0, &error);
	if (!rootJ)
		throw Exception("Settings file has invalid JSON at %d:%d %s", error.line, error.column, error.text);
	DEFER({json_decref(rootJ);});

	fromJson(rootJ);
}


} // namespace settings
} // namespace rack
