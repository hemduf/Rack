#pragma once
#include <common.hpp>
#include <settings.hpp>

#include <map>
#include <string>
#include <vector>


namespace rack {
/** Synchronizes plugins with plugin library providers and handles accounts. */
namespace library {


struct UpdateInfo {
	std::string name;
	std::string version;
	std::string changelogUrl;
	/** Only defined if plugin does not meet Rack version requirement */
	std::string minRackVersion;
	bool downloaded = false;
};


/** Update entry returned by getUpdates(), including its provider and plugin slug.
Its layout matches the pre-ABI-restore v2.1 UpdateInfo so getUpdates() keeps its
mangled symbol and binary return-value layout.
*/
struct UpdateRecord {
	std::string providerId;
	std::string slug;
	std::string name;
	std::string version;
	std::string changelogUrl;
	/** Only defined if plugin does not meet Rack version requirement */
	std::string minRackVersion;
	bool downloaded = false;
};


struct ProviderStatus {
	bool checking = false;
	bool checked = false;
	bool success = false;
	std::string error;
};


PRIVATE void init();
PRIVATE void destroy();

PRIVATE void checkAppUpdate();
bool isAppUpdateAvailable();
std::string getAppVersion();
std::string getAppDownloadUrl();
std::string getAppChangelogUrl();

// Providers
const char* legacyProviderId();
bool isLegacyProvider(const std::string& providerId);
std::vector<settings::LibraryProvider> getProviders();
bool getProvider(const std::string& providerId, settings::LibraryProvider* out);
ProviderStatus getProviderStatus(const std::string& providerId);
PRIVATE std::string addProvider(const std::string& name, const std::string& url, const std::string& token);
PRIVATE bool updateProvider(const std::string& providerId, const std::string& name, const std::string& url, const std::string& token);
PRIVATE bool removeProvider(const std::string& providerId);
PRIVATE void setProviderEnabled(const std::string& providerId, bool enabled);

// VCV legacy account
bool isLoggedIn();
std::string getLoginStatus();
PRIVATE void clearLoginStatus();
bool isLoggingIn();
PRIVATE void logIn(std::string email, std::string password);
PRIVATE void logOut();
PRIVATE void logOutProvider(const std::string& providerId);

// Updates
PRIVATE void checkUpdates();
PRIVATE void checkUpdates(const std::string& providerId);
PRIVATE bool hasUpdates();
bool hasDownloadedUpdates();
std::vector<UpdateRecord> getUpdates();
std::string updateKey(const std::string& providerId, const std::string& slug);
PRIVATE void syncUpdate(std::string slug);
PRIVATE void syncUpdate(const std::string& providerId, const std::string& slug);
PRIVATE void syncUpdates();
PRIVATE void syncUpdates(const std::string& providerId);

bool isUpdateSyncing();
std::string getUpdateSlug();
std::string getUpdateProviderId();
float getUpdateProgress();
/** Returns true once after plugins were downloaded, to request a restart. */
bool consumeRestartRequested();


extern std::string appVersion;
extern std::string appDownloadUrl;
extern std::string appChangelogUrl;

extern std::string loginStatus;
// plugin slug -> UpdateInfo
extern std::map<std::string, UpdateInfo> updateInfos;
extern std::string updateStatus;
extern std::string updateSlug;
extern float updateProgress;
/** Whether plugins are currently downloading. */
extern bool isSyncing;
/** Whether the UI should ask the user to restart after updating plugins. */
extern bool restartRequested;
/** Whether the UI should refresh the plugin updates menu. */
extern bool refreshRequested;


} // namespace library
} // namespace rack
