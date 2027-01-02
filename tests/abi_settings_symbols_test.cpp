#include <settings.hpp>
#include <library.hpp>

#include <cstdio>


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
	(void) loginStatus;
	(void) updateInfos;
	(void) updateStatus;
	(void) updateSlug;
	(void) updateProgress;
	(void) isSyncing;
	(void) restartRequested;
	(void) refreshRequested;
	std::printf("ABI settings globals ok: invertZoom=%d mouseWheelZoom=%d\n",
	            (int) invertZoom, (int) mouseWheelZoom);
	std::printf("ABI library globals ok\n");
	return 0;
}
