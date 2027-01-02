#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>

namespace rackvst3 {

/** Process-wide Rack services shared by every VST3 instance in the host process.
 *
 * Rack's plugin registry, audio/MIDI driver registries, asset paths, settings,
 * logger, translations and UI theme are process-global. They are initialized
 * exactly once, lazily, when the first VST3 component is initialized. Nothing
 * here runs while the host scans the plugin factory.
 */
class Runtime {
public:
	static Runtime& get();

	bool init();

	void retainInstance();
	void releaseInstance();
	void startBackgroundPluginLoading();

	/** Restores plugin-safe global settings that editor UI must not change
	 * (DAW owns sample rate and worker thread count in plugin mode).
	 */
	static void enforcePluginSettings();

	const std::string& bundlePath() const { return bundlePath_; }
	const std::string& resourcesDir() const { return resourcesDir_; }

	/** Serializes rare host-triggered mutations of Rack's process-global UI
	 * caches (SVG/icon/font caches, Blendish/theme globals, browser model db)
	 * when they cannot be serialized by the main thread. Editor ticks, input
	 * and draws do NOT take this lock: they run exclusively on the main thread
	 * and use the per-instance RackInstance::uiMutex() instead. On macOS,
	 * global-cache-mutating host calls are marshaled to the main thread with
	 * runOnMainThread(), so rendering and state/plugin initialization never
	 * access Rack's unsynchronized globals concurrently.
	 */
	std::recursive_mutex& globalUiMutex() { return globalUiMutex_; }

	/** Runs a UI/global-cache-touching task synchronously on the host main
	 * thread. If already on the main thread the task runs inline. On macOS
	 * an off-main caller dispatches synchronously to the main queue; on
	 * platforms without a native Rack editor it runs inline (callers still
	 * serialize shared state with globalUiMutex()).
	 */
	static void runOnMainThread(const std::function<void()>& fn);

	/** Tracks attached native editor views. When at least one editor is
	 * attached, host operations that mutate Rack's global UI caches are
	 * marshaled to the main thread so they serialize with editor rendering.
	 * With no attached editors (headless hosts/tests) they can run inline
	 * under globalUiMutex() without risking a main-thread dispatch deadlock.
	 */
	void editorAttached();
	void editorDetached();
	bool hasAttachedEditors() const;

	int allocateInstanceId();

private:
	Runtime() = default;
	Runtime(const Runtime&) = delete;
	Runtime& operator=(const Runtime&) = delete;

	bool resolvePaths();
	bool initRack();

	std::mutex initMutex_;
	bool initialized_ = false;
	bool ok_ = false;
	std::string bundlePath_;
	std::string resourcesDir_;
	std::recursive_mutex globalUiMutex_;
	std::atomic<int> attachedEditors_{0};
	std::mutex instanceMutex_;
	std::condition_variable instanceCondition_;
	int activeInstances_ = 0;
	bool stoppingLastInstance_ = false;
	int nextInstanceId_ = 1;
};

} // namespace rackvst3
