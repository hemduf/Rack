#pragma once
#include <app/common.hpp>
#include <jansson.h>
#include <string>


namespace rack {
namespace app {
namespace scriptrepo {


/** Returns the user tools directory (<Rack>/tools), creating it if needed.
Legacy <Rack>/scripts files are migrated automatically. */
std::string userDir();
/** Returns the read-only bundled examples directory. */
std::string examplesDir();

/** Normalizes a script name to a safe basename ending with ".as".
Returns an empty string if the name is invalid.
*/
std::string normalizeName(const std::string& name);

/** Lists user and example scripts as a JSON array. */
json_t* list();

bool exists(const std::string& name, bool builtin = false);
/** Returns the on-disk path for a script name, or an empty string if invalid. */
std::string pathForScript(const std::string& name, bool builtin = false);
/** Returns the user tools folder path for a script name (even if the file does not exist yet). */
std::string userPathFor(const std::string& name);
/** Returns file modification time and byte size without reading the file. */
bool statScript(const std::string& name, bool builtin, double* modified, long long* size);
bool read(const std::string& name, std::string* source, bool builtin = false, std::string* error = NULL);
bool write(const std::string& name, const std::string& source, std::string* error = NULL);
bool remove(const std::string& name, std::string* error = NULL);
bool rename(const std::string& oldName, const std::string& newName, std::string* error = NULL);
/** Copies a bundled example into the user tools folder under a unique name.
Never overwrites an existing user tool. Returns the created name in outName. */
bool copyExample(const std::string& name, std::string* outName, std::string* error = NULL);
bool copyExample(const std::string& name, std::string* error = NULL);
/** Duplicates a user tool or example as a new user tool with a unique name. */
bool duplicate(const std::string& name, bool builtin, std::string* outName, std::string* error = NULL);
/** Imports an external .as file as a new user tool with a unique name. */
bool importTool(const std::string& srcPath, std::string* outName, std::string* error = NULL);
/** Writes source to a new user tool using a unique name derived from baseName. */
bool writeNewTool(const std::string& baseName, const std::string& source, std::string* outName, std::string* error = NULL);

/** Per-tool metadata stored in the user tools folder (.script-meta.json).
The returned JSON object maps script names to {description, tags, favorite}. */
json_t* metadata();
bool setMetadata(const std::string& name, const std::string& description, const std::string& tags, bool favorite, std::string* error = NULL);


} // namespace scriptrepo
} // namespace app
} // namespace rack
