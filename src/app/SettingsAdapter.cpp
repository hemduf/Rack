#include <app/SettingsAdapter.hpp>
#include <app/Document.hpp>
#include <app/McpServer.hpp>
#include "NavigationStore.hpp"
#include <settings.hpp>
#include <library.hpp>
#include <string.hpp>
#include <system.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>


namespace rack {
namespace app {


namespace {


/** Owns async library worker threads and joins them before static teardown.
Plugin-instance calls are ignored instead of spawning detached threads.
*/
struct AsyncTaskGroup {
	struct Task {
		std::thread thread;
		std::shared_ptr<std::atomic<bool>> done;
	};
	std::mutex mutex;
	std::vector<Task> tasks;
	bool shuttingDown = false;

	~AsyncTaskGroup() {
		std::vector<std::thread> threads;
		{
			std::lock_guard<std::mutex> lock(mutex);
			shuttingDown = true;
			threads.reserve(tasks.size());
			for (Task& task : tasks)
				threads.push_back(std::move(task.thread));
			tasks.clear();
		}
		for (std::thread& thread : threads) {
			if (thread.joinable())
				thread.join();
		}
	}

	void reapFinished() {
		std::vector<std::thread> finished;
		{
			std::lock_guard<std::mutex> lock(mutex);
			for (auto it = tasks.begin(); it != tasks.end();) {
				if (it->done && it->done->load(std::memory_order_acquire)) {
					finished.push_back(std::move(it->thread));
					it = tasks.erase(it);
				}
				else {
					++it;
				}
			}
		}
		for (std::thread& thread : finished) {
			if (thread.joinable())
				thread.join();
		}
	}

	void submit(const std::function<void()>& fn) {
		if (!fn || settings::isPlugin)
			return;
		reapFinished();
		std::shared_ptr<std::atomic<bool>> done(new std::atomic<bool>(false));
		std::thread thread;
		try {
			thread = std::thread([fn, done]() {
				try {
					fn();
				}
				catch (...) {
				}
				done->store(true, std::memory_order_release);
			});
		}
		catch (...) {
			return;
		}
		Task task;
		task.thread = std::move(thread);
		task.done = done;
		bool canceled = false;
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (shuttingDown)
				canceled = true;
			else
				tasks.push_back(std::move(task));
		}
		if (canceled && task.thread.joinable())
			task.thread.join();
	}
};


static AsyncTaskGroup& asyncTaskGroup() {
	static AsyncTaskGroup group;
	return group;
}


static void runLibraryTask(const std::function<void()>& fn) {
	if (!fn || settings::isPlugin)
		return;
	asyncTaskGroup().submit(fn);
}


} // namespace


void GlobalSettingsAdapter::save() {
	settings::save();
}


bool GlobalSettingsAdapter::isDevMode() const {
	return settings::devMode;
}


bool GlobalSettingsAdapter::isPlugin() const {
	return settings::isPlugin;
}


void GlobalSettingsAdapter::requestRestart() {
	settings::restart = true;
}


std::string GlobalSettingsAdapter::getUiTheme() const {
	return settings::uiTheme;
}


void GlobalSettingsAdapter::setUiTheme(const std::string& value) {
	settings::uiTheme = value;
}


bool GlobalSettingsAdapter::getPreferDarkPanels() const {
	return settings::preferDarkPanels;
}


void GlobalSettingsAdapter::setPreferDarkPanels(bool value) {
	settings::preferDarkPanels = value;
}


bool GlobalSettingsAdapter::getTooltips() const {
	return settings::tooltips;
}


void GlobalSettingsAdapter::setTooltips(bool value) {
	settings::tooltips = value;
}


float GlobalSettingsAdapter::getRackBrightness() const {
	return settings::rackBrightness;
}


void GlobalSettingsAdapter::setRackBrightness(float value) {
	settings::rackBrightness = value;
}


float GlobalSettingsAdapter::getHaloBrightness() const {
	return settings::haloBrightness;
}


void GlobalSettingsAdapter::setHaloBrightness(float value) {
	settings::haloBrightness = value;
}


float GlobalSettingsAdapter::getCableOpacity() const {
	return settings::cableOpacity;
}


void GlobalSettingsAdapter::setCableOpacity(float value) {
	settings::cableOpacity = value;
}


float GlobalSettingsAdapter::getCableTension() const {
	return settings::cableTension;
}


void GlobalSettingsAdapter::setCableTension(float value) {
	settings::cableTension = value;
}


bool GlobalSettingsAdapter::getCableAutoRotate() const {
	return settings::cableAutoRotate;
}


void GlobalSettingsAdapter::setCableAutoRotate(bool value) {
	settings::cableAutoRotate = value;
}


std::vector<NVGcolor> GlobalSettingsAdapter::getCableColors() const {
	return settings::cableColors;
}


std::vector<std::string> GlobalSettingsAdapter::getCableLabels() const {
	return settings::cableLabels;
}


void GlobalSettingsAdapter::addCableColor(const NVGcolor& color) {
	settings::cableLabels.resize(settings::cableColors.size());
	settings::cableColors.push_back(color);
	settings::cableLabels.push_back("");
}


void GlobalSettingsAdapter::removeCableColor(int index) {
	if (index < 0 || index >= (int) settings::cableColors.size())
		return;
	settings::cableLabels.resize(settings::cableColors.size());
	settings::cableColors.erase(settings::cableColors.begin() + index);
	settings::cableLabels.erase(settings::cableLabels.begin() + index);
}


void GlobalSettingsAdapter::swapCableColors(int a, int b) {
	int count = (int) settings::cableColors.size();
	if (a < 0 || b < 0 || a >= count || b >= count)
		return;
	settings::cableLabels.resize(settings::cableColors.size());
	std::swap(settings::cableColors[a], settings::cableColors[b]);
	std::swap(settings::cableLabels[a], settings::cableLabels[b]);
}


void GlobalSettingsAdapter::setCableColor(int index, const NVGcolor& color) {
	if (index < 0 || index >= (int) settings::cableColors.size())
		return;
	settings::cableColors[index] = color;
}


void GlobalSettingsAdapter::setCableLabel(int index, const std::string& label) {
	if (index < 0 || index >= (int) settings::cableColors.size())
		return;
	settings::cableLabels.resize(settings::cableColors.size());
	settings::cableLabels[index] = label;
}


void GlobalSettingsAdapter::resetCables() {
	settings::resetCables();
}


std::string GlobalSettingsAdapter::getLanguage() const {
	return settings::language;
}


void GlobalSettingsAdapter::setLanguage(const std::string& value) {
	settings::language = value;
}


float GlobalSettingsAdapter::getFrameRateLimit() const {
	return settings::frameRateLimit;
}


void GlobalSettingsAdapter::setFrameRateLimit(float value) {
	settings::frameRateLimit = value;
}


float GlobalSettingsAdapter::getPixelRatio() const {
	return settings::pixelRatio;
}


void GlobalSettingsAdapter::setPixelRatio(float value) {
	settings::pixelRatio = value;
}


bool GlobalSettingsAdapter::getMouseWheelZoom() const {
	return nav::getSettings().wheelMode == nav::WHEEL_ZOOM;
}


void GlobalSettingsAdapter::setMouseWheelZoom(bool value) {
	nav::Settings s = nav::getSettings();
	s.wheelMode = value ? nav::WHEEL_ZOOM : nav::WHEEL_PAN;
	nav::markCustom(s);
	nav::setSettings(s);
	settings::invertZoom = s.invertZoom;
	settings::mouseWheelZoom = value;
}


nav::Settings GlobalSettingsAdapter::getNavigation() const {
	return nav::getSettings();
}


void GlobalSettingsAdapter::setNavigation(const nav::Settings& value) {
	nav::setSettings(value);
	settings::invertZoom = value.invertZoom;
	settings::mouseWheelZoom = value.wheelMode == nav::WHEEL_ZOOM;
}


settings::KnobMode GlobalSettingsAdapter::getKnobMode() const {
	return settings::knobMode;
}


void GlobalSettingsAdapter::setKnobMode(settings::KnobMode value) {
	settings::knobMode = value;
}


bool GlobalSettingsAdapter::getKnobScroll() const {
	return settings::knobScroll;
}


void GlobalSettingsAdapter::setKnobScroll(bool value) {
	settings::knobScroll = value;
}


float GlobalSettingsAdapter::getKnobScrollSensitivity() const {
	return settings::knobScrollSensitivity;
}


void GlobalSettingsAdapter::setKnobScrollSensitivity(float value) {
	settings::knobScrollSensitivity = value;
}


bool GlobalSettingsAdapter::getAllowCursorLock() const {
	return settings::allowCursorLock;
}


void GlobalSettingsAdapter::setAllowCursorLock(bool value) {
	settings::allowCursorLock = value;
}


float GlobalSettingsAdapter::getSampleRate() const {
	return settings::sampleRate;
}


void GlobalSettingsAdapter::setSampleRate(float value) {
	if (settings::isPlugin)
		return;
	settings::sampleRate = value;
}


int GlobalSettingsAdapter::getThreadCount() const {
	return settings::threadCount;
}


void GlobalSettingsAdapter::setThreadCount(int value) {
	if (settings::isPlugin)
		return;
	settings::threadCount = value;
}


bool GlobalSettingsAdapter::getCpuMeter() const {
	return settings::cpuMeter;
}


void GlobalSettingsAdapter::setCpuMeter(bool value) {
	settings::cpuMeter = value;
}


bool GlobalSettingsAdapter::getLockModules() const {
	return settings::lockModules;
}


void GlobalSettingsAdapter::setLockModules(bool value) {
	settings::lockModules = value;
}


bool GlobalSettingsAdapter::getSqueezeModules() const {
	return settings::squeezeModules;
}


void GlobalSettingsAdapter::setSqueezeModules(bool value) {
	settings::squeezeModules = value;
}


bool GlobalSettingsAdapter::getMcpEnabled() const {
	if (doc::Document* document = doc::get()) {
		if (doc::McpServer* mcp = document->mcpServer())
			return mcp->getEnabledSetting();
	}
	return settings::mcpEnabled;
}


void GlobalSettingsAdapter::setMcpEnabled(bool value) {
	if (doc::Document* document = doc::get()) {
		if (doc::McpServer* mcp = document->mcpServer()) {
			mcp->setEnabledSetting(value);
			if (!settings::isPlugin)
				settings::mcpEnabled = value;
			return;
		}
	}
	if (!settings::isPlugin)
		settings::mcpEnabled = value;
}


bool GlobalSettingsAdapter::isLegacyProvider(const std::string& providerId) const {
	return library::isLegacyProvider(providerId);
}


std::vector<settings::LibraryProvider> GlobalSettingsAdapter::getProviders() const {
	return library::getProviders();
}


library::ProviderStatus GlobalSettingsAdapter::getProviderStatus(const std::string& providerId) const {
	return library::getProviderStatus(providerId);
}


std::string GlobalSettingsAdapter::addProvider(const std::string& name, const std::string& url, const std::string& token) {
	return library::addProvider(name, url, token);
}


bool GlobalSettingsAdapter::updateProvider(const std::string& providerId, const std::string& name, const std::string& url, const std::string& token) {
	return library::updateProvider(providerId, name, url, token);
}


bool GlobalSettingsAdapter::removeProvider(const std::string& providerId) {
	return library::removeProvider(providerId);
}


void GlobalSettingsAdapter::setProviderEnabled(const std::string& providerId, bool enabled) {
	library::setProviderEnabled(providerId, enabled);
}


bool GlobalSettingsAdapter::isLoggedIn() const {
	return library::isLoggedIn();
}


std::string GlobalSettingsAdapter::getLoginStatus() const {
	return library::getLoginStatus();
}


void GlobalSettingsAdapter::clearLoginStatus() {
	library::clearLoginStatus();
}


bool GlobalSettingsAdapter::isLoggingIn() const {
	return library::isLoggingIn();
}


void GlobalSettingsAdapter::logInAsync(const std::string& email, const std::string& password) {
	runLibraryTask([email, password]() {
		system::setThreadName("Library");
		library::logIn(email, password);
		if (library::isLoggedIn())
			library::checkUpdates(library::legacyProviderId());
	});
}


void GlobalSettingsAdapter::logOut() {
	library::logOut();
}


void GlobalSettingsAdapter::checkUpdatesAsync(const std::string& providerId) {
	runLibraryTask([providerId]() {
		system::setThreadName("Library");
		library::checkUpdates(providerId);
	});
}


std::vector<library::UpdateRecord> GlobalSettingsAdapter::getUpdates() const {
	return library::getUpdates();
}


void GlobalSettingsAdapter::syncUpdatesAsync() {
	runLibraryTask([]() {
		system::setThreadName("Library");
		library::syncUpdates();
	});
}


void GlobalSettingsAdapter::syncUpdateAsync(const std::string& providerId, const std::string& slug) {
	runLibraryTask([providerId, slug]() {
		system::setThreadName("Library");
		library::syncUpdate(providerId, slug);
	});
}


bool GlobalSettingsAdapter::isSyncing() const {
	return library::isUpdateSyncing();
}


std::string GlobalSettingsAdapter::getUpdateSlug() const {
	return library::getUpdateSlug();
}


std::string GlobalSettingsAdapter::getUpdateProviderId() const {
	return library::getUpdateProviderId();
}


float GlobalSettingsAdapter::getUpdateProgress() const {
	return library::getUpdateProgress();
}


bool GlobalSettingsAdapter::hasDownloadedUpdates() const {
	return library::hasDownloadedUpdates();
}


} // namespace app
} // namespace rack
