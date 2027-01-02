#include <thread>
#include <mutex>
#include <condition_variable>

#include <algorithm>
#include <atomic>

#include <library.hpp>
#include <settings.hpp>
#include <app/common.hpp>
#include <network.hpp>
#include "network_internal.hpp"
#include <system.hpp>
#include <context.hpp>
#include <window/Window.hpp>
#include <asset.hpp>
#include <plugin.hpp>
#include <string.hpp>


namespace rack {
namespace library {


static std::mutex appUpdateMutex;
/** Serializes library network operations (checks and downloads). */
static std::mutex opMutex;
/** Serializes VCV account login requests; logouts don't block on it. */
static std::mutex loginMutex;
/** Guards state shared between library threads and the UI. */
static std::mutex dataMutex;
static std::mutex timeoutMutex;
static std::condition_variable updateCv;

// Guarded by dataMutex.
static std::map<std::string, UpdateRecord> updateRecords;
static std::map<std::string, ProviderStatus> providerStatuses;
static bool loggingIn = false;
static std::string updatingProviderId;
static bool destroying = false;
/** Incremented on logout so an in-flight login cannot restore a stale token. */
static unsigned long loginGeneration = 0;

/** Written by the download thread and read by the UI. */
static std::atomic<float> updateProgressAtomic(0.f);

// Public ABI globals (guard writes with dataMutex; legacy readers are unsynchronized like Rack 2.6.6).
std::string loginStatus;
std::map<std::string, UpdateInfo> updateInfos;
std::string updateStatus;
std::string updateSlug;
float updateProgress = 0.f;
bool isSyncing = false;
bool restartRequested = false;
bool refreshRequested = false;


static UpdateInfo toLegacyUpdateInfo(const UpdateRecord& record) {
	UpdateInfo legacy;
	legacy.name = record.name;
	legacy.version = record.version;
	legacy.changelogUrl = record.changelogUrl;
	legacy.minRackVersion = record.minRackVersion;
	legacy.downloaded = record.downloaded;
	return legacy;
}


/** Refreshes the legacy public updateInfos map from the provider-aware records. Must be called with dataMutex held. */
static void rebuildLegacyUpdateInfosLocked() {
	updateInfos.clear();
	for (const auto& pair : updateRecords) {
		const UpdateRecord& record = pair.second;
		UpdateInfo legacy = toLegacyUpdateInfo(record);
		if (isLegacyProvider(record.providerId))
			updateInfos[record.slug] = legacy;
		else
			updateInfos[pair.first] = legacy;
	}
}


/** Synchronizes the legacy plain-float ABI mirror under dataMutex. */
static void setLegacyUpdateProgress(float value) {
	std::lock_guard<std::mutex> lock(dataMutex);
	updateProgress = value;
}


static void mirrorLegacyUpdateProgress(float progress, void* userData) {
	(void) userData;
	setLegacyUpdateProgress(progress);
}


static bool libraryIsDestroying() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return destroying;
}


static std::string trimWhitespace(const std::string& input) {
	size_t start = input.find_first_not_of(" \t\r\n");
	if (start == std::string::npos)
		return "";
	size_t end = input.find_last_not_of(" \t\r\n");
	return input.substr(start, end - start + 1);
}


static std::string normalizeProviderUrl(std::string url) {
	url = trimWhitespace(url);
	while (url.size() > 1 && url.back() == '/')
		url.pop_back();
	return url;
}


static std::string providerBaseUrl(const settings::LibraryProvider& provider) {
	if (provider.builtin || provider.id == legacyProviderId())
		return API_URL;
	return normalizeProviderUrl(provider.url);
}


static network::CookieMap providerCookies(const settings::LibraryProvider& provider) {
	network::CookieMap cookies;
	if (!provider.token.empty())
		cookies["token"] = provider.token;
	return cookies;
}


static bool parseJsonError(json_t* resJ, std::string* errorOut) {
	json_t* errorJ = json_object_get(resJ, "error");
	if (!errorJ)
		return false;
	if (json_is_string(errorJ))
		*errorOut = json_string_value(errorJ);
	else
		*errorOut = string::translate("library.providerError");
	return true;
}


/** Must be called with dataMutex held. */
static bool providerStillMatchesLocked(const settings::LibraryProvider& provider) {
	for (const settings::LibraryProvider& current : settings::libraryProviders) {
		if (current.id == provider.id)
			return current.enabled && current.url == provider.url && current.token == provider.token;
	}
	return false;
}


static bool setProviderChecking(const settings::LibraryProvider& provider) {
	std::lock_guard<std::mutex> lock(dataMutex);
	if (!providerStillMatchesLocked(provider))
		return false;
	ProviderStatus status;
	status.checking = true;
	providerStatuses[provider.id] = status;
	if (provider.id == legacyProviderId())
		updateStatus = string::translate("library.queryingUpdates");
	return true;
}


static void setProviderFinished(const settings::LibraryProvider& provider, bool success, const std::string& error) {
	std::lock_guard<std::mutex> lock(dataMutex);
	if (!providerStillMatchesLocked(provider))
		return;
	ProviderStatus status;
	status.checking = false;
	status.checked = true;
	status.success = success;
	status.error = error;
	providerStatuses[provider.id] = status;
	if (provider.id == legacyProviderId())
		updateStatus = success ? "" : error;
}


static void eraseNonDownloadedUpdatesLocked(const std::string& providerId) {
	for (auto it = updateRecords.begin(); it != updateRecords.end();) {
		if (it->second.providerId == providerId && !it->second.downloaded)
			it = updateRecords.erase(it);
		else
			++it;
	}
	rebuildLegacyUpdateInfosLocked();
}


static void eraseAllUpdatesLocked(const std::string& providerId) {
	for (auto it = updateRecords.begin(); it != updateRecords.end();) {
		if (it->second.providerId == providerId)
			it = updateRecords.erase(it);
		else
			++it;
	}
	rebuildLegacyUpdateInfosLocked();
}


void init() {
	{
		std::lock_guard<std::mutex> lock(dataMutex);
		destroying = false;
	}
	if (!settings::autoCheckUpdates)
		return;
	// Dev mode is typically used when Rack or plugins are compiled from source, so updating might overwrite assets.
	if (settings::devMode)
		return;
	// Safe mode disables plugin loading, so Rack will unnecessarily try to sync all plugins.
	if (settings::safeMode)
		return;

	std::thread t([&]() {
		system::setThreadName("Library");
		// Wait a few seconds before updating in case library is destroyed immediately afterwards
		{
			std::unique_lock<std::mutex> lock(timeoutMutex);
			if (updateCv.wait_for(lock, std::chrono::duration<double>(4.0)) != std::cv_status::timeout)
				return;
		}

		checkAppUpdate();
		checkUpdates();
	});
	t.detach();
}


void destroy() {
	{
		std::lock_guard<std::mutex> lock(dataMutex);
		destroying = true;
	}
	// Wait until all library threads are finished
	updateCv.notify_all();
	std::lock_guard<std::mutex> timeoutLock(timeoutMutex);
	std::lock_guard<std::mutex> appUpdateLock(appUpdateMutex);
	std::lock_guard<std::mutex> opLock(opMutex);
	std::lock_guard<std::mutex> loginLock(loginMutex);

	// Clear globals in case init() is called again
	std::lock_guard<std::mutex> dataLock(dataMutex);
	loginStatus = "";
	loggingIn = false;
	loginGeneration++;
	providerStatuses.clear();
	updateRecords.clear();
	rebuildLegacyUpdateInfosLocked();
	updateStatus = "";
	refreshRequested = false;
	isSyncing = false;
	updateSlug = "";
	updatingProviderId = "";
	restartRequested = false;
	updateProgressAtomic.store(0.f, std::memory_order_relaxed);
	updateProgress = 0.f;
}


void checkAppUpdate() {
	if (!appUpdateMutex.try_lock())
		return;
	DEFER({appUpdateMutex.unlock();});

	std::string versionUrl = API_URL + "/version";
	json_t* reqJ = json_object();
	json_object_set_new(reqJ, "edition", json_string(APP_EDITION.c_str()));
	DEFER({json_decref(reqJ);});

	json_t* resJ = network::requestJson(network::METHOD_GET, versionUrl, reqJ);
	if (!resJ) {
		WARN("Request for version failed");
		return;
	}
	DEFER({json_decref(resJ);});

	std::string currentVersion;
	std::string currentChangelogUrl;
	std::string currentDownloadUrl;
	{
		std::lock_guard<std::mutex> lock(dataMutex);
		currentVersion = appVersion;
		currentChangelogUrl = appChangelogUrl;
		currentDownloadUrl = appDownloadUrl;
	}

	json_t* versionJ = json_object_get(resJ, "version");
	if (versionJ && json_is_string(versionJ)) {
		std::string remoteVersion = json_string_value(versionJ);
		// Check if app version is more recent than current version
		if (string::Version(APP_VERSION) < string::Version(remoteVersion))
			currentVersion = remoteVersion;
	}

	json_t* changelogUrlJ = json_object_get(resJ, "changelogUrl");
	if (changelogUrlJ && json_is_string(changelogUrlJ))
		currentChangelogUrl = json_string_value(changelogUrlJ);

	json_t* downloadUrlsJ = json_object_get(resJ, "downloadUrls");
	if (downloadUrlsJ) {
		std::string arch = APP_OS + "-" + APP_CPU;
		json_t* downloadUrlJ = json_object_get(downloadUrlsJ, arch.c_str());
		if (downloadUrlJ && json_is_string(downloadUrlJ))
			currentDownloadUrl = json_string_value(downloadUrlJ);
	}

	std::lock_guard<std::mutex> lock(dataMutex);
	appVersion = currentVersion;
	appChangelogUrl = currentChangelogUrl;
	appDownloadUrl = currentDownloadUrl;
}

bool isAppUpdateAvailable() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return !appVersion.empty();
}


std::string getAppVersion() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return appVersion;
}


std::string getAppDownloadUrl() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return appDownloadUrl;
}


std::string getAppChangelogUrl() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return appChangelogUrl;
}


const char* legacyProviderId() {
	return "vcv";
}


bool isLegacyProvider(const std::string& providerId) {
	return providerId == legacyProviderId();
}


std::vector<settings::LibraryProvider> getProviders() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return settings::libraryProviders;
}


bool getProvider(const std::string& providerId, settings::LibraryProvider* out) {
	std::lock_guard<std::mutex> lock(dataMutex);
	for (const settings::LibraryProvider& provider : settings::libraryProviders) {
		if (provider.id == providerId) {
			if (out)
				*out = provider;
			return true;
		}
	}
	return false;
}


ProviderStatus getProviderStatus(const std::string& providerId) {
	std::lock_guard<std::mutex> lock(dataMutex);
	auto it = providerStatuses.find(providerId);
	if (it == providerStatuses.end())
		return ProviderStatus();
	return it->second;
}


std::string addProvider(const std::string& name, const std::string& url, const std::string& token) {
	std::string normalizedName = trimWhitespace(name);
	std::string normalizedUrl = normalizeProviderUrl(url);
	std::string normalizedToken = trimWhitespace(token);
	if (normalizedUrl.empty())
		return "";
	if (normalizedName.empty())
		normalizedName = "Custom Library";

	std::lock_guard<std::mutex> lock(dataMutex);
	std::string id;
	for (int n = 1; ; n++) {
		id = string::f("custom-%d", n);
		bool exists = false;
		for (const settings::LibraryProvider& provider : settings::libraryProviders) {
			if (provider.id == id) {
				exists = true;
				break;
			}
		}
		if (!exists)
			break;
	}
	settings::LibraryProvider provider;
	provider.id = id;
	provider.name = normalizedName;
	provider.url = normalizedUrl;
	provider.token = normalizedToken;
	provider.enabled = true;
	provider.builtin = false;
	settings::libraryProviders.push_back(provider);
	return id;
}


bool updateProvider(const std::string& providerId, const std::string& name, const std::string& url, const std::string& token) {
	if (isLegacyProvider(providerId))
		return false;
	std::string normalizedName = trimWhitespace(name);
	std::string normalizedUrl = normalizeProviderUrl(url);
	std::string normalizedToken = trimWhitespace(token);
	if (normalizedName.empty() || normalizedUrl.empty())
		return false;

	std::lock_guard<std::mutex> lock(dataMutex);
	for (settings::LibraryProvider& provider : settings::libraryProviders) {
		if (provider.id != providerId)
			continue;
		provider.name = normalizedName;
		provider.url = normalizedUrl;
		provider.token = normalizedToken;
		providerStatuses.erase(providerId);
		eraseNonDownloadedUpdatesLocked(providerId);
		return true;
	}
	return false;
}


bool removeProvider(const std::string& providerId) {
	if (isLegacyProvider(providerId))
		return false;
	std::lock_guard<std::mutex> lock(dataMutex);
	for (auto it = settings::libraryProviders.begin(); it != settings::libraryProviders.end(); ++it) {
		if (it->id == providerId) {
			settings::libraryProviders.erase(it);
			providerStatuses.erase(providerId);
			eraseAllUpdatesLocked(providerId);
			return true;
		}
	}
	return false;
}


void setProviderEnabled(const std::string& providerId, bool enabled) {
	std::lock_guard<std::mutex> lock(dataMutex);
	for (settings::LibraryProvider& provider : settings::libraryProviders) {
		if (provider.id != providerId)
			continue;
		provider.enabled = enabled;
		if (!enabled) {
			providerStatuses.erase(providerId);
			eraseNonDownloadedUpdatesLocked(providerId);
		}
		return;
	}
}


bool isLoggedIn() {
	std::lock_guard<std::mutex> lock(dataMutex);
	for (const settings::LibraryProvider& provider : settings::libraryProviders) {
		if (provider.id == legacyProviderId())
			return !provider.token.empty();
	}
	return !settings::token.empty();
}


std::string getLoginStatus() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return loginStatus;
}


void clearLoginStatus() {
	std::lock_guard<std::mutex> lock(dataMutex);
	if (!loggingIn)
		loginStatus = "";
}


bool isLoggingIn() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return loggingIn;
}


void logIn(std::string email, std::string password) {
	std::lock_guard<std::mutex> loginLock(loginMutex);
	settings::LibraryProvider provider;
	unsigned long generation = 0;
	{
		std::lock_guard<std::mutex> lock(dataMutex);
		if (destroying)
			return;
		bool found = false;
		for (const settings::LibraryProvider& candidate : settings::libraryProviders) {
			if (candidate.id == legacyProviderId()) {
				provider = candidate;
				found = true;
				break;
			}
		}
		if (!found) {
			loginStatus = string::translate("library.noResponse");
			return;
		}
		generation = loginGeneration;
		loginStatus = string::translate("library.loggingIn");
		loggingIn = true;
	}
	DEFER({
		std::lock_guard<std::mutex> lock(dataMutex);
		loggingIn = false;
	});
	auto setLoginError = [&](const std::string& error) {
		std::lock_guard<std::mutex> lock(dataMutex);
		if (!destroying && generation == loginGeneration)
			loginStatus = error;
	};

	json_t* reqJ = json_object();
	json_object_set_new(reqJ, "email", json_string(email.c_str()));
	json_object_set_new(reqJ, "password", json_string(password.c_str()));
	std::string url = providerBaseUrl(provider) + "/token";
	json_t* resJ = network::requestJson(network::METHOD_POST, url, reqJ);
	json_decref(reqJ);

	if (!resJ) {
		setLoginError(string::translate("library.noResponse"));
		return;
	}
	DEFER({json_decref(resJ);});

	std::string error;
	if (parseJsonError(resJ, &error)) {
		setLoginError(error);
		return;
	}

	json_t* tokenJ = json_object_get(resJ, "token");
	if (!tokenJ || !json_is_string(tokenJ)) {
		setLoginError(string::translate("library.noToken"));
		return;
	}

	std::string tokenStr = json_string_value(tokenJ);
	std::lock_guard<std::mutex> lock(dataMutex);
	if (destroying || generation != loginGeneration)
		return;
	settings::token = tokenStr;
	for (settings::LibraryProvider& candidate : settings::libraryProviders) {
		if (candidate.id == legacyProviderId()) {
			candidate.token = tokenStr;
			break;
		}
	}
	loginStatus = "";
	refreshRequested = true;
	providerStatuses.erase(legacyProviderId());
}

void logOutProvider(const std::string& providerId) {
	std::lock_guard<std::mutex> lock(dataMutex);
	for (settings::LibraryProvider& provider : settings::libraryProviders) {
		if (provider.id == providerId)
			provider.token = "";
	}
	if (isLegacyProvider(providerId)) {
		settings::token = "";
		loginStatus = "";
		loggingIn = false;
		loginGeneration++;
		refreshRequested = true;
	}
	providerStatuses.erase(providerId);
	eraseAllUpdatesLocked(providerId);
}


void logOut() {
	logOutProvider(legacyProviderId());
}


static bool checkProviderLocked(const settings::LibraryProvider& provider) {
	if (!setProviderChecking(provider))
		return false;
	auto fail = [&](const std::string& error) -> bool {
		WARN("Library provider %s: %s", provider.id.c_str(), error.c_str());
		setProviderFinished(provider, false, error);
		return false;
	};

	if (provider.builtin && provider.token.empty())
		return fail(string::translate("library.notSignedIn"));

	std::string baseUrl = providerBaseUrl(provider);
	if (baseUrl.empty())
		return fail(string::translate("library.providerError"));
	network::CookieMap cookies = providerCookies(provider);

	// The built-in VCV provider checks the account before querying the library.
	if (provider.builtin) {
		std::string userUrl = baseUrl + "/user";
		json_t* userResJ = network::requestJson(network::METHOD_GET, userUrl, NULL, cookies);
		if (!userResJ)
			return fail(string::translate("library.queryAccountFailed"));
		DEFER({json_decref(userResJ);});

		std::string userError;
		if (parseJsonError(userResJ, &userError)) {
			std::lock_guard<std::mutex> lock(dataMutex);
			settings::token = "";
			for (settings::LibraryProvider& candidate : settings::libraryProviders) {
				if (candidate.id == legacyProviderId()) {
					candidate.token = "";
					break;
				}
			}
			loginStatus = userError;
			// Keep showing the account error on the sign-in form rather than on a
			// provider status that will be hidden while logged out.
			providerStatuses.erase(provider.id);
			WARN("Request for user account error: %s", userError.c_str());
			return false;
		}
	}

	// Get library manifests
	std::string manifestsUrl = baseUrl + "/library/manifests";
	json_t* manifestsReq = json_object();
	json_object_set_new(manifestsReq, "version", json_string(APP_VERSION_MAJOR.c_str()));
	json_t* manifestsResJ = network::requestJson(network::METHOD_GET, manifestsUrl, manifestsReq);
	json_decref(manifestsReq);
	if (!manifestsResJ)
		return fail(string::translate("library.queryManifestsFailed"));
	DEFER({json_decref(manifestsResJ);});

	std::string manifestsError;
	if (parseJsonError(manifestsResJ, &manifestsError))
		return fail(manifestsError);
	json_t* manifestsJ = json_object_get(manifestsResJ, "manifests");
	if (!manifestsJ || !json_is_object(manifestsJ))
		return fail(string::translate("library.invalidResponse"));

	// Get the user's modules for this provider
	std::string modulesUrl = baseUrl + "/modules";
	json_t* modulesResJ = network::requestJson(network::METHOD_GET, modulesUrl, NULL, cookies);
	if (!modulesResJ)
		return fail(string::translate("library.queryModulesFailed"));
	DEFER({json_decref(modulesResJ);});

	std::string modulesError;
	if (parseJsonError(modulesResJ, &modulesError))
		return fail(modulesError);
	json_t* pluginsJ = json_object_get(modulesResJ, "modules");
	if (!pluginsJ || !json_is_object(pluginsJ))
		return fail(string::translate("library.invalidResponse"));

	std::map<std::string, UpdateRecord> newUpdates;
	const char* modulesKey;
	json_t* modulesJ;
	json_object_foreach(pluginsJ, modulesKey, modulesJ) {
		std::string pluginSlug = modulesKey;
		// Get plugin manifest
		json_t* manifestJ = json_object_get(manifestsJ, pluginSlug.c_str());
		if (!manifestJ || !json_is_object(manifestJ)) {
			// Skip plugin silently
			continue;
		}

		UpdateRecord update;
		update.providerId = provider.id;
		update.slug = pluginSlug;

		// Get plugin name
		json_t* nameJ = json_object_get(manifestJ, "name");
		if (nameJ && json_is_string(nameJ))
			update.name = json_string_value(nameJ);
		if (update.name.empty())
			update.name = pluginSlug;

		// Get version
		json_t* versionJ = json_object_get(manifestJ, "version");
		if (!versionJ || !json_is_string(versionJ))
			continue;
		update.version = json_string_value(versionJ);
		// Reject plugins with ABI mismatch
		if (!string::startsWith(update.version, APP_VERSION_MAJOR + "."))
			continue;

		// Check that update is needed
		plugin::Plugin* p = plugin::getPlugin(pluginSlug);
		if (p) {
			if (update.version == p->version)
				continue;
			if (string::Version(update.version) < string::Version(p->version))
				continue;
		}

		// Check that plugin is available for this arch
		json_t* archesJ = json_object_get(manifestJ, "arches");
		if (!archesJ || !json_is_object(archesJ))
			continue;
		std::string arch = APP_OS + "-" + APP_CPU;
		json_t* archJ = json_object_get(archesJ, arch.c_str());
		if (!json_boolean_value(archJ))
			continue;

		// Get changelog URL
		json_t* changelogUrlJ = json_object_get(manifestJ, "changelogUrl");
		if (changelogUrlJ && json_is_string(changelogUrlJ))
			update.changelogUrl = json_string_value(changelogUrlJ);

		// Get minRackVersion
		json_t* minRackVersionJ = json_object_get(manifestJ, "minRackVersion");
		if (minRackVersionJ && json_is_string(minRackVersionJ)) {
			std::string minRackVersion = json_string_value(minRackVersionJ);
			// Check that Rack version is at least minRackVersion
			if (string::Version(APP_VERSION) < string::Version(minRackVersion))
				update.minRackVersion = minRackVersion;
		}

		newUpdates[updateKey(provider.id, pluginSlug)] = update;
	}

	// Merge the VCV module whitelist from the legacy provider only. Other
	// providers contribute plugins without changing visibility of installed ones.
	if (provider.builtin) {
		// Clone plugin slugs from settings to temporary whitelist.
		// This makes existing plugins entirely hidden if removed from user's VCV account.
		std::map<std::string, settings::PluginWhitelist> moduleWhitelist;
		for (const auto& pluginPair : settings::moduleWhitelist) {
			std::string pluginSlug = pluginPair.first;
			moduleWhitelist[pluginSlug] = settings::PluginWhitelist();
		}

		// Iterate plugins
		const char* modulesKey2;
		json_t* modulesJ2;
		json_object_foreach(pluginsJ, modulesKey2, modulesJ2) {
			std::string pluginSlug = modulesKey2;
			settings::PluginWhitelist& pw = moduleWhitelist[pluginSlug];

			// If value is "true", plugin is subscribed
			if (json_is_true(modulesJ2)) {
				pw.subscribed = true;
				continue;
			}

			if (!json_is_array(modulesJ2))
				continue;
			// Iterate modules in plugin
			size_t moduleIndex;
			json_t* moduleSlugJ;
			json_array_foreach(modulesJ2, moduleIndex, moduleSlugJ) {
				if (!json_is_string(moduleSlugJ))
					continue;
				std::string moduleSlug = json_string_value(moduleSlugJ);
				// Insert module in whitelist
				pw.moduleSlugs.insert(moduleSlug);
			}
		}

		settings::moduleWhitelist = moduleWhitelist;
		settings::moduleRevision++;
	}

	bool valid = false;
	{
		std::lock_guard<std::mutex> lock(dataMutex);
		if (providerStillMatchesLocked(provider)) {
			valid = true;
			eraseNonDownloadedUpdatesLocked(provider.id);
			for (const auto& pair : newUpdates) {
				auto existing = updateRecords.find(pair.first);
				if (existing != updateRecords.end() && existing->second.downloaded)
					continue;
				updateRecords[pair.first] = pair.second;
			}
			rebuildLegacyUpdateInfosLocked();
			refreshRequested = true;
			if (provider.id == legacyProviderId())
				updateStatus = "";
			ProviderStatus status;
			status.checking = false;
			status.checked = true;
			status.success = true;
			providerStatuses[provider.id] = status;
		}
	}
	return valid;
}


void checkUpdates() {
	checkUpdates("");
}


void checkUpdates(const std::string& providerId) {
	if (settings::devMode)
		return;
	std::lock_guard<std::mutex> opLock(opMutex);
	if (libraryIsDestroying())
		return;

	std::vector<settings::LibraryProvider> providers;
	{
		std::lock_guard<std::mutex> lock(dataMutex);
		providers = settings::libraryProviders;
		if (providerId.empty() || providerId == legacyProviderId())
			updateStatus = string::translate("library.queryingUpdates");
	}
	for (const settings::LibraryProvider& provider : providers) {
		if (!providerId.empty() && provider.id != providerId)
			continue;
		if (!provider.enabled)
			continue;
		if (provider.builtin && provider.token.empty())
			continue;
		checkProviderLocked(provider);
	}
}


bool hasUpdates() {
	std::lock_guard<std::mutex> lock(dataMutex);
	for (const auto& pair : updateRecords) {
		if (!pair.second.downloaded && pair.second.minRackVersion.empty())
			return true;
	}
	return false;
}


bool hasDownloadedUpdates() {
	std::lock_guard<std::mutex> lock(dataMutex);
	for (const auto& pair : updateRecords) {
		if (pair.second.downloaded)
			return true;
	}
	return false;
}


std::string updateKey(const std::string& providerId, const std::string& slug) {
	return providerId + ":" + slug;
}


std::vector<UpdateRecord> getUpdates() {
	std::lock_guard<std::mutex> lock(dataMutex);
	std::vector<UpdateRecord> updates;
	updates.reserve(updateRecords.size());
	for (const auto& pair : updateRecords)
		updates.push_back(pair.second);
	return updates;
}


/** Must be called with opMutex held. */
static bool downloadUpdateLocked(const settings::LibraryProvider& provider, const UpdateRecord& update) {
	if (!provider.enabled)
		return false;
	if (provider.builtin && provider.token.empty())
		return false;
	if (update.minRackVersion != "")
		return false;
	if (update.downloaded)
		return false;

	std::string key = updateKey(provider.id, update.slug);
	{
		std::lock_guard<std::mutex> lock(dataMutex);
		if (!providerStillMatchesLocked(provider))
			return false;
		auto it = updateRecords.find(key);
		if (it == updateRecords.end() || it->second.downloaded || it->second.minRackVersion != "")
			return false;
		if (isSyncing)
			return false;
		isSyncing = true;
		updateSlug = update.slug;
		updatingProviderId = provider.id;
	}
	updateProgressAtomic.store(0.f, std::memory_order_relaxed);
	setLegacyUpdateProgress(0.f);
	DEFER({
		std::lock_guard<std::mutex> lock(dataMutex);
		isSyncing = false;
		updateSlug = "";
		updatingProviderId = "";
	});
	DEFER({
		updateProgressAtomic.store(0.f, std::memory_order_relaxed);
		setLegacyUpdateProgress(0.f);
	});

	INFO("Downloading plugin %s v%s from %s for %s-%s", update.slug.c_str(), update.version.c_str(), provider.name.c_str(), APP_OS.c_str(), APP_CPU.c_str());

	// Get download URL
	std::string downloadUrl = providerBaseUrl(provider) + "/download";
	downloadUrl += "?slug=" + network::encodeUrl(update.slug);
	downloadUrl += "&version=" + network::encodeUrl(update.version);
	downloadUrl += "&arch=" + network::encodeUrl(APP_OS + "-" + APP_CPU);

	// Get file path
	std::string packageFilename = update.slug + "-" + update.version + "-" + APP_OS + "-" + APP_CPU + ".vcvplugin";
	std::string packagePath = system::join(plugin::pluginsPath, packageFilename);

	// Download plugin package
	network::CookieMap cookies = providerCookies(provider);
	if (!network::requestDownloadAtomicWithProgressCallback(downloadUrl, packagePath, &updateProgressAtomic, mirrorLegacyUpdateProgress, NULL, cookies)) {
		WARN("Plugin %s download was unsuccessful", update.slug.c_str());
		setProviderFinished(provider, false, string::translate("library.downloadFailed"));
		return false;
	}

	bool committed = false;
	{
		std::lock_guard<std::mutex> lock(dataMutex);
		if (providerStillMatchesLocked(provider)) {
			auto it = updateRecords.find(key);
			if (it != updateRecords.end() && !it->second.downloaded) {
				it->second.downloaded = true;
				rebuildLegacyUpdateInfosLocked();
				committed = true;
			}
		}
	}
	if (!committed) {
		WARN("Provider %s changed during download; update was not recorded", provider.id.c_str());
		return false;
	}
	setProviderFinished(provider, true, "");
	return true;
}

void syncUpdate(std::string slug) {
	syncUpdate(legacyProviderId(), slug);
}


void syncUpdate(const std::string& providerId, const std::string& slug) {
	if (settings::devMode)
		return;
	std::lock_guard<std::mutex> opLock(opMutex);
	if (libraryIsDestroying())
		return;

	settings::LibraryProvider provider;
	if (!getProvider(providerId, &provider))
		return;
	UpdateRecord update;
	bool found = false;
	{
		std::lock_guard<std::mutex> lock(dataMutex);
		auto it = updateRecords.find(updateKey(providerId, slug));
		if (it != updateRecords.end()) {
			update = it->second;
			found = true;
		}
	}
	if (!found)
		return;
	if (downloadUpdateLocked(provider, update)) {
		std::lock_guard<std::mutex> lock(dataMutex);
		restartRequested = true;
	}
}


void syncUpdates() {
	syncUpdates("");
}


void syncUpdates(const std::string& providerId) {
	if (settings::devMode)
		return;
	std::lock_guard<std::mutex> opLock(opMutex);
	if (libraryIsDestroying())
		return;

	std::vector<UpdateRecord> updates = getUpdates();
	bool downloadedAny = false;
	for (const UpdateRecord& update : updates) {
		if (!providerId.empty() && update.providerId != providerId)
			continue;
		if (update.downloaded || !update.minRackVersion.empty())
			continue;
		settings::LibraryProvider provider;
		if (!getProvider(update.providerId, &provider) || !provider.enabled)
			continue;
		if (provider.builtin && provider.token.empty())
			continue;
		if (downloadUpdateLocked(provider, update))
			downloadedAny = true;
	}
	if (downloadedAny) {
		std::lock_guard<std::mutex> lock(dataMutex);
		restartRequested = true;
	}
}

bool isUpdateSyncing() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return isSyncing;
}


// Binary compatibility for code built against the pre-ABI-restore v2.1 header,
// where isSyncing() was an exported function rather than the 2.6.6 global.
#if defined ARCH_MAC
bool isSyncingFunctionCompat() asm("__ZN4rack7library9isSyncingEv");
#else
bool isSyncingFunctionCompat() asm("_ZN4rack7library9isSyncingEv");
#endif
bool isSyncingFunctionCompat() {
	return isUpdateSyncing();
}


std::string getUpdateSlug() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return updateSlug;
}


std::string getUpdateProviderId() {
	std::lock_guard<std::mutex> lock(dataMutex);
	return updatingProviderId;
}


float getUpdateProgress() {
	return updateProgressAtomic.load(std::memory_order_relaxed);
}


bool consumeRestartRequested() {
	std::lock_guard<std::mutex> lock(dataMutex);
	if (!restartRequested)
		return false;
	restartRequested = false;
	return true;
}


std::string appVersion;
std::string appDownloadUrl;
std::string appChangelogUrl;


} // namespace library
} // namespace rack
