#pragma once
#include <app/common.hpp>
#include <jansson.h>
#include <set>
#include <string>


namespace rack {
namespace app {

namespace panel {
struct Panel;
struct Component;
struct Canvas;
struct PanelMouseEvent;
struct PanelKeyEvent;
struct PanelTextEvent;
}

namespace doc {


struct Document;

/** Commands accepted by the interactive debugger when paused. */
enum DebugResumeMode {
	DEBUG_CONTINUE = 0,
	DEBUG_STEP_INTO = 1,
	DEBUG_STEP_OVER = 2,
	DEBUG_STEP_OUT = 3,
};

/** Lightweight value handle for a module (shared by scripting and panel bindings). */
struct ScriptModule {
	int64_t id = -1;
	/** Immutable metadata cached when the handle is created, so property reads
	do not round-trip through the JSON facade. */
	bool metaValid = false;
	std::string plugin;
	std::string brand;
	std::string slug;
	std::string name;
	std::string fullName;
	int paramCount = 0;
	int inputCount = 0;
	int outputCount = 0;
};

/** Cached immutable metadata for a parameter handle. */
struct ScriptParam {
	int64_t moduleId = -1;
	int paramId = -1;
	bool metaValid = false;
	std::string name;
	std::string label;
	std::string description;
	std::string unit;
	double minValue = 0.0;
	double maxValue = 0.0;
	double defaultValue = 0.0;
};

/** Cached immutable metadata for a port handle. */
struct ScriptPort {
	int64_t moduleId = -1;
	int portId = -1;
	bool isInput = true;
	bool metaValid = false;
	std::string name;
	std::string fullName;
};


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

	/** Compiles a script or panel source without executing it.
	On success, `diagnostics` receives compiler warnings (if any). On failure it
	receives compiler errors and the function returns false.
	*/
	bool check(const std::string& source, const std::string& filename, const std::string& mode,
	           std::string* diagnostics, std::string* error);

	/** Interactive debugger (script mode). Breakpoints are 1-based line numbers. */
	bool debugStart(Document* document, const std::string& source, const std::string& filename,
	                const std::set<int>& breakpoints, bool privileged, std::string* output,
	                std::string* error, bool* pausedOut);
	bool debugResume(DebugResumeMode mode, std::string* output, std::string* error, bool* pausedOut, bool* finishedOut);
	void debugStop();
	bool debugActive() const;
	int debugLine() const;
	std::string debugStack();
	std::string debugVariables();

	/** Returns a new reference to the API manifest array, or NULL. */
	json_t* apiManifest();

	// Panel scripting callbacks (executed only on the UI thread, never while run() is active)
	bool compilePanel(const std::string& source, const std::string& filename, const std::string& moduleName,
	                  std::string* error);
	void unloadModule(const std::string& moduleName);
	bool callPanelBuild(Document* document, const std::string& moduleName, panel::Panel* panel,
	                    std::string* error, int timeoutMs);
	bool callPanelDraw(Document* document, const std::string& moduleName, panel::Panel* panel,
	                   panel::Canvas* canvas, const std::string& callbackName, panel::Component* component,
	                   bool* found, std::string* error, int timeoutMs);
	bool callPanelMouse(Document* document, const std::string& moduleName, panel::Panel* panel,
	                    panel::Component* component, const std::string& callbackName,
	                    panel::PanelMouseEvent* event, bool* found, bool* consumed, std::string* error, int timeoutMs);
	bool callPanelKey(Document* document, const std::string& moduleName, panel::Panel* panel,
	                  panel::Component* component, const std::string& callbackName,
	                  panel::PanelKeyEvent* event, bool* found, bool* consumed, std::string* error, int timeoutMs);
	bool callPanelText(Document* document, const std::string& moduleName, panel::Panel* panel,
	                   panel::Component* component, const std::string& callbackName,
	                   panel::PanelTextEvent* event, bool* found, bool* consumed, std::string* error, int timeoutMs);
	bool callPanelChange(Document* document, const std::string& moduleName, panel::Panel* panel,
	                     panel::Component* component, const std::string& callbackName, double value,
	                     bool* found, std::string* error, int timeoutMs);
};


} // namespace doc
} // namespace app
} // namespace rack
