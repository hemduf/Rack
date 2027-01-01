#pragma once
#include <app/Navigation.hpp>


namespace rack {
struct Context;


namespace app {
namespace nav {


/** Process-wide defaults loaded from settings.json and copied into new contexts. */
PRIVATE void setDefaultSettings(const Settings& settings);
PRIVATE Settings getDefaultSettings();

/** Per-context navigation settings stored in an internal side table keyed by Context*. */
PRIVATE Settings getContextSettings(Context* context);
PRIVATE void setContextSettings(Context* context, const Settings& settings);
PRIVATE void releaseContext(Context* context);

/** Settings of the current APP context, or the process defaults when no context is set. */
PRIVATE Settings getSettings();
PRIVATE void setSettings(const Settings& settings);


} // namespace nav
} // namespace app
} // namespace rack
