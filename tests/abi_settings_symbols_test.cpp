#include <settings.hpp>
#include <library.hpp>

#include <cstdio>


// Binary compatibility for the pre-ABI-restore v2.1 bool isSyncing() function.
#if defined ARCH_MAC
bool rackLibraryIsSyncingV21() asm("__ZN4rack7library9isSyncingEv");
#else
bool rackLibraryIsSyncingV21() asm("_ZN4rack7library9isSyncingEv");
#endif


/** ABI fixture: precompiled plugins may reference the exported settings::* globals.
This test compiles against the public header and links against libRack to ensure
those symbols remain exported. */
int main() {
	volatile bool invertZoom = rack::settings::invertZoom;
	volatile bool mouseWheelZoom = rack::settings::mouseWheelZoom;
	// Legacy library globals referenced by precompiled plugins.
	volatile std::string* loginStatus = &rack::library::loginStatus;
	volatile std::map<std::string, rack::library::UpdateInfo>* updateInfos = &rack::library::updateInfos;
	volatile std::string* updateStatus = &rack::library::updateStatus;
	volatile std::string* updateSlug = &rack::library::updateSlug;
	volatile float* updateProgress = &rack::library::updateProgress;
	volatile bool* isSyncing = &rack::library::isSyncing;
	volatile bool* restartRequested = &rack::library::restartRequested;
	volatile bool* refreshRequested = &rack::library::refreshRequested;
	volatile std::string* appVersion = &rack::library::appVersion;
	volatile std::string* appDownloadUrl = &rack::library::appDownloadUrl;
	volatile std::string* appChangelogUrl = &rack::library::appChangelogUrl;
	// Rack 2.6.6 exported library functions (PRE-ABI-restore signatures).
	void (*initFn)() = &rack::library::init;
	void (*destroyFn)() = &rack::library::destroy;
	void (*checkAppUpdateFn)() = &rack::library::checkAppUpdate;
	bool (*isAppUpdateAvailableFn)() = &rack::library::isAppUpdateAvailable;
	bool (*isLoggedInFn)() = &rack::library::isLoggedIn;
	void (*logInFn)(std::string, std::string) = &rack::library::logIn;
	void (*logOutFn)() = &rack::library::logOut;
	void (*checkUpdatesFn)() = &rack::library::checkUpdates;
	bool (*hasUpdatesFn)() = &rack::library::hasUpdates;
	void (*syncUpdateFn)(std::string) = &rack::library::syncUpdate;
	void (*syncUpdatesFn)() = &rack::library::syncUpdates;
	(void) initFn;
	(void) destroyFn;
	(void) checkAppUpdateFn;
	(void) isAppUpdateAvailableFn;
	(void) isLoggedInFn;
	(void) logInFn;
	(void) logOutFn;
	(void) checkUpdatesFn;
	(void) hasUpdatesFn;
	(void) syncUpdateFn;
	(void) syncUpdatesFn;
	(void) appVersion;
	(void) appDownloadUrl;
	(void) appChangelogUrl;
	(void) loginStatus;
	(void) updateInfos;
	(void) updateStatus;
	(void) updateSlug;
	(void) updateProgress;
	(void) isSyncing;
	(void) restartRequested;
	(void) refreshRequested;
	volatile bool v21IsSyncing = rackLibraryIsSyncingV21();
	(void) v21IsSyncing;
	std::printf("ABI settings globals ok: invertZoom=%d mouseWheelZoom=%d\n",
	            (int) invertZoom, (int) mouseWheelZoom);
	std::printf("ABI library globals ok\n");
	return 0;
}
