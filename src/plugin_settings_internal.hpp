#pragma once
#include <jansson.h>


namespace rack {
namespace settings {
namespace internal {


/** Returns a new reference to a deep copy of `settings::pluginSettingsJ`, or
NULL if it is unset. Safe to call concurrently with settings::save(),
settings::load(), and settings::destroy(); callers never receive the shared
global pointer itself.
*/
json_t* pluginSettingsSnapshot();


} // namespace internal
} // namespace settings
} // namespace rack
