#pragma once
#include <map>
#include <string>


namespace rack {
namespace settings {
namespace internal {


/** User-defined search keywords/aliases for a module. Stored outside
settings::ModuleInfo to keep its public plugin ABI layout stable.
*/
std::string getModuleKeywords(const std::string& pluginSlug, const std::string& moduleSlug);
void setModuleKeywords(const std::string& pluginSlug, const std::string& moduleSlug, const std::string& keywords);
std::map<std::string, std::map<std::string, std::string>> moduleKeywordsSnapshot();


} // namespace internal
} // namespace settings
} // namespace rack
