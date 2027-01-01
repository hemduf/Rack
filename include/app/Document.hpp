#pragma once
#include <app/common.hpp>
#include <app/ScriptRuntime.hpp>
#include <set>
#include <jansson.h>
#include <string>
#include <vector>


namespace rack {
namespace app {

namespace panel { class Manager; }
namespace subpatch { struct Info; }
class AudioAnalysis;

namespace doc {


class McpServer;


struct ScriptAttachment {
	std::string name;
	std::string path;
	std::string source;
	bool enabled = false;
	bool autorun = false;
	bool builtin = false;
	/** Cached source metadata so the per-tick loop does not rescan source. */
	bool hasOnTick = false;
	int tickErrorCount = 0;
	/** Last runtime error for UI status (transient, not serialized). */
	std::string lastError;
};


/** Trusted document model facade and scripting host.
Owned by Scene, one per Rack Context.
*/
struct Document {
	struct Internal;
	Internal* internal;

	Document();
	~Document();

	/** Called from Scene::step on the UI thread. */
	void step();
	bool consumeEventMessages(std::string* out);

	/** Transactions (single undo step, atomic rollback). */
	void beginTransaction(const std::string& name);
	void commitTransaction();
	void abortTransaction();
	bool isTransactionActive();

	/** RPC dispatch for the script worker. All arguments are validated here. */
	bool dispatchCall(const std::string& method, json_t* args, bool privileged,
	                  json_t** resultJ, std::string* error);

	// Patch scripts attached to the current patch
	void clearAttachedScripts();
	void attachScript(const std::string& name, const std::string& source, bool builtin, bool autorun);
	bool detachScript(const std::string& name);
	ScriptAttachment* findAttachedScript(const std::string& name);
	std::vector<ScriptAttachment>& attachedScripts();
	json_t* attachedScriptsJson();
	void patchToJson(json_t* rootJ);
	void patchFromJson(json_t* rootJ);

	// Console-only helpers
	bool savePatch(const std::string& path, std::string* error);
	bool loadPatch(const std::string& path, std::string* error);

	// Script execution (console/editor/events)
	bool runScript(const std::string& source, const std::string& filename, const std::string& mode,
	               bool privileged, std::string* output, std::string* error, int timeoutMs = 0);
	/** Compiles without executing. Returns true when valid; diagnostics holds warnings or errors. */
	bool checkScript(const std::string& source, const std::string& filename, const std::string& mode,
	                 std::string* diagnostics, std::string* error);
	// Interactive debugger (script mode)
	bool debugStart(const std::string& source, const std::string& filename, const std::set<int>& breakpoints,
	                bool privileged, std::string* output, std::string* error, bool* pausedOut);
	bool debugResume(DebugResumeMode mode, std::string* output, std::string* error, bool* pausedOut, bool* finishedOut);
	void debugStop();
	bool debugActive();
	int debugLine();
	std::string debugStack();
	std::string debugVariables();

	// Script runtime (in-process AngelScript, one per Document)
	json_t* apiManifest();
	bool ensureRuntime(std::string* error);
	bool runtimeReady();
	void resetRuntime();
	ScriptRuntime* scriptRuntime();

	// Scripted custom group panels
	panel::Manager* panels();
	// Audio tapping and analysis (rack.audio)
	AudioAnalysis* audioAnalysis();
	/** Root patch presentation panel state (id 0). Owned by this Document. */
	subpatch::Info* presentationInfo();
	/** Whether the root patch presentation opens automatically on patch load. */
	bool presentationOpenOnLoad();
	void setPresentationOpenOnLoad(bool enabled);
	void pushEventMessage(const std::string& message);

	// In-process MCP (Model Context Protocol) server
	McpServer* mcpServer();
};


Document* get();


} // namespace doc
} // namespace app
} // namespace rack
