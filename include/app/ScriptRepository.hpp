#pragma once
#include <app/common.hpp>
#include <jansson.h>
#include <string>


namespace rack {
namespace app {
namespace scriptrepo {


/** Returns the user scripts directory, creating it if needed. */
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
/** Returns file modification time and byte size without reading the file. */
bool statScript(const std::string& name, bool builtin, double* modified, long long* size);
bool read(const std::string& name, std::string* source, bool builtin = false, std::string* error = NULL);
bool write(const std::string& name, const std::string& source, std::string* error = NULL);
bool remove(const std::string& name, std::string* error = NULL);
bool rename(const std::string& oldName, const std::string& newName, std::string* error = NULL);
bool copyExample(const std::string& name, std::string* error = NULL);


} // namespace scriptrepo
} // namespace app
} // namespace rack
