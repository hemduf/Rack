#include "NavigationStore.hpp"

#include <context.hpp>

#include <map>
#include <mutex>


namespace rack {
namespace app {
namespace nav {


namespace {

std::mutex gMutex;
std::map<Context*, Settings> gByContext;
Settings gDefaults = presetSettings(PRESET_RACK);

} // namespace


void setDefaultSettings(const Settings& settings) {
	std::lock_guard<std::mutex> lock(gMutex);
	gDefaults = settings;
}


Settings getDefaultSettings() {
	std::lock_guard<std::mutex> lock(gMutex);
	return gDefaults;
}


Settings getContextSettings(Context* context) {
	if (!context)
		return getDefaultSettings();
	std::lock_guard<std::mutex> lock(gMutex);
	auto it = gByContext.find(context);
	if (it == gByContext.end())
		it = gByContext.emplace(context, gDefaults).first;
	return it->second;
}


void setContextSettings(Context* context, const Settings& settings) {
	if (!context) {
		setDefaultSettings(settings);
		return;
	}
	std::lock_guard<std::mutex> lock(gMutex);
	gByContext[context] = settings;
}


void releaseContext(Context* context) {
	if (!context)
		return;
	std::lock_guard<std::mutex> lock(gMutex);
	gByContext.erase(context);
}


Settings getSettings() {
	return getContextSettings(contextGet());
}


void setSettings(const Settings& settings) {
	Context* context = contextGet();
	if (context)
		setContextSettings(context, settings);
	else
		setDefaultSettings(settings);
}


} // namespace nav
} // namespace app
} // namespace rack
