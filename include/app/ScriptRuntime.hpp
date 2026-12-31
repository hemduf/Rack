#pragma once
#include <app/common.hpp>
#include <jansson.h>
#include <string>


namespace rack {
namespace app {
namespace doc {


struct Document;


/** In-process AngelScript runtime. One instance per Document/Context.
Runs only on the UI thread. Protects the host with script-level limits:
memory budget, execution timeout, stack/call depth, API call budget,
strict Document validation and transactional rollback on errors.
*/
struct ScriptRuntime {
	struct Internal;
	Internal* internal;
	std::string lastError;

	ScriptRuntime();
	~ScriptRuntime();

	bool ensure(std::string* error);
	bool ready() const;
	void reset();

	bool run(Document* document, const std::string& source, const std::string& filename,
	         const std::string& mode, bool privileged, std::string* output,
	         std::string* error, int timeoutMs);

	/** Returns a new reference to the API manifest array, or NULL. */
	json_t* apiManifest();
};


} // namespace doc
} // namespace app
} // namespace rack
