#include "runtime.h"
#include "audio_driver.h"
#include "midi_driver.h"

#include <arch.hpp>

#if defined ARCH_WIN
	#include <windows.h>
#else
	#include <dlfcn.h>
#endif
#if defined ARCH_MAC
	#include <mach-o/dyld.h>
#endif

#if defined ARCH_MAC
	#include <dispatch/dispatch.h>
	#include <pthread.h>
#endif

#include <cstdlib>
#include <cstring>
#include <functional>

#include <asset.hpp>
#include <audio.hpp>
#include <context.hpp>
#include <logger.hpp>
#include <midi.hpp>
#include <midiloopback.hpp>
#include <keyboard.hpp>
#include <network.hpp>
#include <plugin.hpp>
#include <random.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <system.hpp>
#include <ui/common.hpp>
#include <app/Browser.hpp>

namespace rackvst3 {

namespace {

void moduleAnchor() {}

std::string modulePath() {
#if defined ARCH_WIN
	HMODULE module = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
	                       reinterpret_cast<LPCWSTR>(&moduleAnchor), &module)) {
		wchar_t buffer[MAX_PATH] = {};
		DWORD length = GetModuleFileNameW(module, buffer, MAX_PATH);
		if (length > 0)
			return rack::string::UTF16toUTF8(buffer);
	}
	return "";
#else
	Dl_info info = {};
	if (dladdr(reinterpret_cast<void*>(&moduleAnchor), &info) && info.dli_fname)
		return info.dli_fname;
	return "";
#endif
}

std::string directoryOf(const std::string& path) {
	size_t pos = path.find_last_of("/\\");
	return pos == std::string::npos ? "" : path.substr(0, pos);
}

std::string parentOf(const std::string& path) {
	size_t end = path.find_last_of("/\\");
	if (end == std::string::npos)
		return "";
	end = path.find_last_of("/\\", end - 1);
	return end == std::string::npos ? "" : path.substr(0, end);
}

/** Returns true if another libRack.dylib image is already loaded in this process.
 * This happens when the .vst3 bundle is replaced while the host is running:
 * the host keeps the old libRack mapped and loads the new one for new plugin
 * instances. Rack's globals and thread-local Context are per-image, so mixing
 * two copies crashes (e.g. APP == NULL while drawing module previews).
 */
bool hasOtherRackLibraryLoaded() {
#if defined ARCH_MAC
	Dl_info info = {};
	if (!dladdr(reinterpret_cast<void*>(&rack::contextGet), &info) || !info.dli_fbase)
		return false;
	uint32_t imageCount = _dyld_image_count();
	for (uint32_t i = 0; i < imageCount; i++) {
		const char* name = _dyld_get_image_name(i);
		if (!name)
			continue;
		const char* base = std::strrchr(name, '/');
		base = base ? base + 1 : name;
		if (std::strcmp(base, "libRack.dylib") != 0)
			continue;
		if (reinterpret_cast<const void*>(_dyld_get_image_header(i)) != info.dli_fbase)
			return true;
	}
#endif
	return false;
}

#if defined ARCH_MAC
void runMainThreadFunction(void* context) {
	const std::function<void()>* fn = static_cast<const std::function<void()>*>(context);
	(*fn)();
}
#endif

} // namespace

void Runtime::runOnMainThread(const std::function<void()>& fn) {
	if (!fn)
		return;
#if defined ARCH_MAC
	if (pthread_main_np() != 0) {
		fn();
		return;
	}
	dispatch_sync_f(dispatch_get_main_queue(), const_cast<std::function<void()>*>(&fn),
	                &runMainThreadFunction);
#else
	fn();
#endif
}

void Runtime::editorAttached() {
	attachedEditors_.fetch_add(1, std::memory_order_acq_rel);
}

void Runtime::editorDetached() {
	int previous = attachedEditors_.fetch_sub(1, std::memory_order_acq_rel);
	if (previous <= 0)
		attachedEditors_.store(0, std::memory_order_release);
}

bool Runtime::hasAttachedEditors() const {
	return attachedEditors_.load(std::memory_order_acquire) > 0;
}

Runtime& Runtime::get() {
	static Runtime runtime;
	return runtime;
}

bool Runtime::resolvePaths() {
	const char* envResources = std::getenv("RACK_VST3_RESOURCES");
	if (envResources && *envResources) {
		resourcesDir_ = envResources;
		bundlePath_ = parentOf(parentOf(resourcesDir_));
		return rack::system::isDirectory(resourcesDir_);
	}

	std::string exePath = modulePath();
	if (exePath.empty())
		return false;

	// Expected VST3 bundle layout:
	//   <Name>.vst3/Contents/MacOS/<binary>       (macOS)
	//   <Name>.vst3/Contents/x86_64-win/<binary>  (Windows)
	//   <Name>.vst3/Contents/x86_64-linux/<binary> (Linux)
	std::string exeDir = directoryOf(exePath);
	std::string contentsDir = directoryOf(exeDir);
	std::string bundle = contentsDir.empty() ? "" : directoryOf(contentsDir);
	bundlePath_ = bundle;
	resourcesDir_ = contentsDir.empty() ? exeDir : contentsDir + "/Resources";

	if (!rack::system::isDirectory(resourcesDir_))
		resourcesDir_ = exeDir;
	return rack::system::isDirectory(resourcesDir_);
}

bool Runtime::init() {
	std::lock_guard<std::mutex> lock(initMutex_);
	if (initialized_)
		return ok_;
	initialized_ = true;

	if (!resolvePaths()) {
		std::fprintf(stderr, "Rack VST3: could not locate plugin resources directory\n");
		return ok_ = false;
	}
	if (hasOtherRackLibraryLoaded()) {
		std::fprintf(stderr, "Rack VST3: another libRack.dylib is already loaded in this process. "
		                     "The plugin bundle was probably updated while the host was running; "
		                     "restart the host application to load a single Rack runtime.\n");
		return ok_ = false;
	}

	// Rack's asset system must see the plugin bundle, not the DAW bundle.
	rack::settings::devMode = false;
	rack::settings::headless = true;
	rack::settings::isPlugin = true;
	rack::settings::safeMode = false;
	rack::asset::systemDir = resourcesDir_;
	rack::asset::bundlePath = bundlePath_;

	rack::system::init();
	rack::asset::init();
	{
		const char* logLabel = std::getenv("RACK_VST3_INSTANCE_ID");
		if (logLabel && *logLabel)
			rack::logger::logPath = rack::asset::user(std::string("log-vst3-") + logLabel + ".txt");
		else
			rack::logger::logPath = rack::asset::user("log-vst3.txt");
	}
	rack::logger::init();
	rack::random::init();
	rack::string::init();
	rack::settings::init();
	try {
		rack::settings::load();
	}
	catch (rack::Exception& e) {
		WARN("Could not load Rack settings: %s", e.what());
	}

	// Plugin-safe overrides. These are process-wide by design in Rack.
	rack::settings::devMode = false;
	rack::settings::headless = true; // prevents patch::Manager from writing global autosave on destruction
	rack::settings::isPlugin = true;
	rack::settings::safeMode = false;
	rack::settings::autosaveInterval = 0.f;
	enforcePluginSettings();
	rack::settings::autoCheckUpdates = false;
	// MCP defaults to disabled in plugin mode (the standalone default is true).
	// A DAW process may host many instances, so listeners are opt-in via the
	// Settings toggle or RACK_MCP/RACK_MCP_PORT.
	rack::settings::mcpEnabled = false;

	rack::network::init();
	rack::audio::init();
	rack::midi::init();
	registerVstAudioDriver();
	registerVstMidiDriver(); // register before other MIDI drivers so new MIDI modules default to VST3
	rack::midiloopback::init();
	rack::keyboard::init();

	bool pluginsEmpty = false;
	{
		rack::plugin::PluginLock lock;
		pluginsEmpty = rack::plugin::plugins.empty();
	}
	if (pluginsEmpty) {
		// Load Core + Fundamental only. The other user plugins are loaded by
		// patch state on demand and in the background, so a DAW never freezes
		// while hundreds of .vcvplugin libraries are initialized.
		rack::plugin::initCore();
	}
	rack::app::browserInit();
	rack::ui::init();

	INFO("Rack VST3 runtime initialized (resources: %s)", resourcesDir_.c_str());
	return ok_ = true;
}

void Runtime::retainInstance() {
	std::unique_lock<std::mutex> lock(instanceMutex_);
	// A new instance reserves itself before initialization starts. If the last
	// instance is stopping the process-wide loader, wait until it is joined
	// instead of racing a new loader start against that teardown.
	while (stoppingLastInstance_)
		instanceCondition_.wait(lock);
	activeInstances_++;
}

void Runtime::releaseInstance() {
	{
		std::lock_guard<std::mutex> lock(instanceMutex_);
		if (activeInstances_ > 0)
			activeInstances_--;
		if (activeInstances_ > 0)
			return;
		stoppingLastInstance_ = true;
	}
	// Join the background plugin loader outside instanceMutex_ so another
	// thread can reserve/initialize while not holding the lock across the join.
	// Do NOT save settings here: plugin-owned overrides must not be written back
	// into the standalone user's settings.json during DAW teardown.
	rack::plugin::stopLoadingUserPlugins();
	{
		std::lock_guard<std::mutex> lock(instanceMutex_);
		stoppingLastInstance_ = false;
	}
	instanceCondition_.notify_all();
}

void Runtime::startBackgroundPluginLoading() {
	rack::plugin::startLoadingUserPlugins();
}

void Runtime::enforcePluginSettings() {
	// In plugin mode the DAW owns sample rate and the audio thread; the
	// standalone Settings UI must not override these process-wide values.
	// Call only from init/control boundaries (never the audio thread). The
	// recursive UI lock serializes this with other control/UI mutations.
	std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
	if (rack::settings::sampleRate != 0.f)
		rack::settings::sampleRate = 0.f;
	if (rack::settings::threadCount != 1)
		rack::settings::threadCount = 1;
	if (rack::settings::devMode)
		rack::settings::devMode = false;
	if (!rack::settings::headless)
		rack::settings::headless = true;
	if (!rack::settings::isPlugin)
		rack::settings::isPlugin = true;
	if (rack::settings::safeMode)
		rack::settings::safeMode = false;
	if (rack::settings::autosaveInterval != 0.f)
		rack::settings::autosaveInterval = 0.f;
	if (rack::settings::autoCheckUpdates)
		rack::settings::autoCheckUpdates = false;
}

int Runtime::allocateInstanceId() {
	std::lock_guard<std::mutex> lock(initMutex_);
	return nextInstanceId_++;
}

} // namespace rackvst3
