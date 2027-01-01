#pragma once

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

	/** Serializes UI/state mutations that touch Rack's process-global UI state
	 * (SVG cache, Blendish globals, settings, random IDs during patch edits).
	 */
	std::recursive_mutex& globalUiMutex() { return globalUiMutex_; }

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
	std::mutex instanceMutex_;
	int activeInstances_ = 0;
	int nextInstanceId_ = 1;
};

} // namespace rackvst3
