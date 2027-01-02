#pragma once
#include <app/common.hpp>
#include <app/Navigation.hpp>
#include <color.hpp>
#include <library.hpp>
#include <settings.hpp>

#include <string>
#include <vector>


namespace rack {
namespace app {


/** Data adapter consumed by the Settings window.

The Settings UI never reads or writes process-global settings or library state
directly. Implementations provide the backing store and operations, so each
Rack context (for example a VST3 instance) can bind its own data source and
tests can inject a fake adapter.
*/
class SettingsAdapter {
public:
	virtual ~SettingsAdapter() {}

	/** Persists pending scalar settings. */
	virtual void save() = 0;

	// General state
	virtual bool isDevMode() const = 0;
	virtual bool isPlugin() const = 0;
	/** Requests an application/helper restart after the current session. */
	virtual void requestRestart() = 0;

	// Appearance
	virtual std::string getUiTheme() const = 0;
	virtual void setUiTheme(const std::string& value) = 0;
	virtual bool getPreferDarkPanels() const = 0;
	virtual void setPreferDarkPanels(bool value) = 0;
	virtual bool getTooltips() const = 0;
	virtual void setTooltips(bool value) = 0;
	virtual float getRackBrightness() const = 0;
	virtual void setRackBrightness(float value) = 0;
	virtual float getHaloBrightness() const = 0;
	virtual void setHaloBrightness(float value) = 0;
	virtual float getCableOpacity() const = 0;
	virtual void setCableOpacity(float value) = 0;
	virtual float getCableTension() const = 0;
	virtual void setCableTension(float value) = 0;
	virtual bool getCableAutoRotate() const = 0;
	virtual void setCableAutoRotate(bool value) = 0;

	// Cable color palette
	virtual std::vector<NVGcolor> getCableColors() const = 0;
	virtual std::vector<std::string> getCableLabels() const = 0;
	virtual void addCableColor(const NVGcolor& color) = 0;
	virtual void removeCableColor(int index) = 0;
	virtual void swapCableColors(int a, int b) = 0;
	virtual void setCableColor(int index, const NVGcolor& color) = 0;
	virtual void setCableLabel(int index, const std::string& label) = 0;
	virtual void resetCables() = 0;

	// Interface
	virtual std::string getLanguage() const = 0;
	virtual void setLanguage(const std::string& value) = 0;
	virtual float getFrameRateLimit() const = 0;
	virtual void setFrameRateLimit(float value) = 0;
	virtual float getPixelRatio() const = 0;
	virtual void setPixelRatio(float value) = 0;
	virtual bool getMouseWheelZoom() const = 0;
	virtual void setMouseWheelZoom(bool value) = 0;
	virtual nav::Settings getNavigation() const = 0;
	virtual void setNavigation(const nav::Settings& value) = 0;
	virtual settings::KnobMode getKnobMode() const = 0;
	virtual void setKnobMode(settings::KnobMode value) = 0;
	virtual bool getKnobScroll() const = 0;
	virtual void setKnobScroll(bool value) = 0;
	virtual float getKnobScrollSensitivity() const = 0;
	virtual void setKnobScrollSensitivity(float value) = 0;
	virtual bool getAllowCursorLock() const = 0;
	virtual void setAllowCursorLock(bool value) = 0;

	// Audio & Engine
	virtual float getSampleRate() const = 0;
	virtual void setSampleRate(float value) = 0;
	virtual int getThreadCount() const = 0;
	virtual void setThreadCount(int value) = 0;
	virtual bool getCpuMeter() const = 0;
	virtual void setCpuMeter(bool value) = 0;

	// Modules
	virtual bool getLockModules() const = 0;
	virtual void setLockModules(bool value) = 0;
	virtual bool getSqueezeModules() const = 0;
	virtual void setSqueezeModules(bool value) = 0;
	virtual bool getMcpEnabled() const = 0;
	virtual void setMcpEnabled(bool value) = 0;

	// Library providers and account
	virtual bool isLegacyProvider(const std::string& providerId) const = 0;
	virtual std::vector<settings::LibraryProvider> getProviders() const = 0;
	virtual library::ProviderStatus getProviderStatus(const std::string& providerId) const = 0;
	virtual std::string addProvider(const std::string& name, const std::string& url, const std::string& token) = 0;
	virtual bool updateProvider(const std::string& providerId, const std::string& name, const std::string& url, const std::string& token) = 0;
	virtual bool removeProvider(const std::string& providerId) = 0;
	virtual void setProviderEnabled(const std::string& providerId, bool enabled) = 0;

	virtual bool isLoggedIn() const = 0;
	virtual std::string getLoginStatus() const = 0;
	virtual void clearLoginStatus() = 0;
	virtual bool isLoggingIn() const = 0;
	virtual void logInAsync(const std::string& email, const std::string& password) = 0;
	virtual void logOut() = 0;

	// Library updates
	virtual void checkUpdatesAsync(const std::string& providerId) = 0;
	virtual std::vector<library::UpdateRecord> getUpdates() const = 0;
	virtual void syncUpdatesAsync() = 0;
	virtual void syncUpdateAsync(const std::string& providerId, const std::string& slug) = 0;
	virtual bool isSyncing() const = 0;
	virtual std::string getUpdateSlug() const = 0;
	virtual std::string getUpdateProviderId() const = 0;
	virtual float getUpdateProgress() const = 0;
	virtual bool hasDownloadedUpdates() const = 0;
};


/** Default adapter backed by Rack's process settings and library services.
Used by the standalone app and inside each isolated worker process.
*/
class GlobalSettingsAdapter : public SettingsAdapter {
public:
	void save() override;

	bool isDevMode() const override;
	bool isPlugin() const override;
	void requestRestart() override;

	std::string getUiTheme() const override;
	void setUiTheme(const std::string& value) override;
	bool getPreferDarkPanels() const override;
	void setPreferDarkPanels(bool value) override;
	bool getTooltips() const override;
	void setTooltips(bool value) override;
	float getRackBrightness() const override;
	void setRackBrightness(float value) override;
	float getHaloBrightness() const override;
	void setHaloBrightness(float value) override;
	float getCableOpacity() const override;
	void setCableOpacity(float value) override;
	float getCableTension() const override;
	void setCableTension(float value) override;
	bool getCableAutoRotate() const override;
	void setCableAutoRotate(bool value) override;

	std::vector<NVGcolor> getCableColors() const override;
	std::vector<std::string> getCableLabels() const override;
	void addCableColor(const NVGcolor& color) override;
	void removeCableColor(int index) override;
	void swapCableColors(int a, int b) override;
	void setCableColor(int index, const NVGcolor& color) override;
	void setCableLabel(int index, const std::string& label) override;
	void resetCables() override;

	std::string getLanguage() const override;
	void setLanguage(const std::string& value) override;
	float getFrameRateLimit() const override;
	void setFrameRateLimit(float value) override;
	float getPixelRatio() const override;
	void setPixelRatio(float value) override;
	bool getMouseWheelZoom() const override;
	void setMouseWheelZoom(bool value) override;
	nav::Settings getNavigation() const override;
	void setNavigation(const nav::Settings& value) override;
	settings::KnobMode getKnobMode() const override;
	void setKnobMode(settings::KnobMode value) override;
	bool getKnobScroll() const override;
	void setKnobScroll(bool value) override;
	float getKnobScrollSensitivity() const override;
	void setKnobScrollSensitivity(float value) override;
	bool getAllowCursorLock() const override;
	void setAllowCursorLock(bool value) override;

	float getSampleRate() const override;
	void setSampleRate(float value) override;
	int getThreadCount() const override;
	void setThreadCount(int value) override;
	bool getCpuMeter() const override;
	void setCpuMeter(bool value) override;

	bool getLockModules() const override;
	void setLockModules(bool value) override;
	bool getSqueezeModules() const override;
	void setSqueezeModules(bool value) override;
	bool getMcpEnabled() const override;
	void setMcpEnabled(bool value) override;

	bool isLegacyProvider(const std::string& providerId) const override;
	std::vector<settings::LibraryProvider> getProviders() const override;
	library::ProviderStatus getProviderStatus(const std::string& providerId) const override;
	std::string addProvider(const std::string& name, const std::string& url, const std::string& token) override;
	bool updateProvider(const std::string& providerId, const std::string& name, const std::string& url, const std::string& token) override;
	bool removeProvider(const std::string& providerId) override;
	void setProviderEnabled(const std::string& providerId, bool enabled) override;

	bool isLoggedIn() const override;
	std::string getLoginStatus() const override;
	void clearLoginStatus() override;
	bool isLoggingIn() const override;
	void logInAsync(const std::string& email, const std::string& password) override;
	void logOut() override;

	void checkUpdatesAsync(const std::string& providerId) override;
	std::vector<library::UpdateRecord> getUpdates() const override;
	void syncUpdatesAsync() override;
	void syncUpdateAsync(const std::string& providerId, const std::string& slug) override;
	bool isSyncing() const override;
	std::string getUpdateSlug() const override;
	std::string getUpdateProviderId() const override;
	float getUpdateProgress() const override;
	bool hasDownloadedUpdates() const override;
};


} // namespace app
} // namespace rack
