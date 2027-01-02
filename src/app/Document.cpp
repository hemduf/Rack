#include <app/Document.hpp>
#include <app/MonadActions.hpp>
#include <app/PanelAssets.hpp>
#include "../thumbnail_internal.hpp"
#include <app/AudioAnalysis.hpp>
#include <app/ScriptRuntime.hpp>
#include <app/ScriptRepository.hpp>
#include <app/PanelRuntime.hpp>
#include <app/PanelDesign.hpp>
#include <app/McpServer.hpp>
#include <app/PresentationView.hpp>
#include <app/PanelDesigner.hpp>
#include <app/Scene.hpp>
#include <app/RackWidget.hpp>
#include <app/ModuleWidget.hpp>
#include <app/CableWidget.hpp>
#include <app/PortWidget.hpp>
#include <app/Subpatch.hpp>
#include <app/NodalView.hpp>
#include <app/SubpatchUI.hpp>
#include <app/Theme.hpp>
#include <app/UiNavigation.hpp>
#include <app/ToolsUI.hpp>
#include <asset.hpp>
#include <color.hpp>
#include <context.hpp>
#include <engine/Cable.hpp>
#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <engine/ParamQuantity.hpp>
#include <engine/PortInfo.hpp>
#include <history.hpp>
#include <patch.hpp>
#include <plugin.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <system.hpp>
#include <tag.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>


namespace rack {
namespace app {
namespace doc {


static const char* getString(json_t* obj, const char* key, const char* fallback = "") {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_string(v)) ? json_string_value(v) : fallback;
}

static int64_t getInt(json_t* obj, const char* key, int64_t fallback = 0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v)
		return fallback;
	if (json_is_integer(v))
		return json_integer_value(v);
	if (json_is_real(v))
		return (int64_t) json_number_value(v);
	if (json_is_boolean(v))
		return json_is_true(v) ? 1 : 0;
	return fallback;
}

static double getNumber(json_t* obj, const char* key, double fallback = 0.0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return v && json_is_number(v) ? json_number_value(v) : fallback;
}

static bool getBool(json_t* obj, const char* key, bool fallback = false) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v)
		return fallback;
	if (json_is_boolean(v))
		return json_is_true(v);
	if (json_is_number(v))
		return json_number_value(v) != 0.0;
	return fallback;
}


static bool sourceHasOnTick(const std::string& source) {
	return source.find("onTick") != std::string::npos;
}


static bool sourceHasBuildPanel(const std::string& source) {
	return source.find("buildPanel") != std::string::npos;
}


static std::string sourceFirstComment(const std::string& source) {
	size_t start = 0;
	int lines = 0;
	while (start < source.size() && lines < 12) {
		size_t end = source.find('\n', start);
		if (end == std::string::npos)
			end = source.size();
		std::string line = string::trim(source.substr(start, end - start));
		if (line.size() >= 2 && line[0] == '/' && line[1] == '/') {
			std::string text = string::trim(line.substr(2));
			if (!text.empty())
				return text;
		}
		else if (!line.empty()) {
			break;
		}
		start = end + 1;
		lines++;
	}
	return "";
}


/** Shallow top-level object copy (values are referenced, not deep-copied). */
static json_t* shallowCopyObject(json_t* obj) {
	if (!obj || !json_is_object(obj))
		return NULL;
	json_t* copy = json_object();
	if (!copy)
		return NULL;
	const char* key;
	json_t* value;
	json_object_foreach(obj, key, value) {
		if (json_object_set_new(copy, key, json_incref(value)) != 0) {
			json_decref(copy);
			return NULL;
		}
	}
	return copy;
}



/** Precomputed lowercase search metadata for an installed model. */
struct ModelSearchEntry {
	plugin::Model* model = NULL;
	std::string rawPluginSlug;
	std::string rawSlug;
	std::string pluginSlug;
	std::string pluginBrand;
	std::string slug;
	std::string name;
	std::string fullName;
	std::string description;
	std::string tags;
};

/** Lazily rebuilt cache of normalized model search metadata.
 * Invalidated whenever the global plugin/model registry revision changes.
 */
struct ModelSearchIndex {
	int revision = -1;
	std::vector<ModelSearchEntry> entries;

	void ensure() {
		int rev = plugin::getPluginsRevision();
		if (revision == rev)
			return;
		std::vector<ModelSearchEntry> built;
		int builtRevision = rev;
		{
			plugin::PluginLock pluginLock;
			for (plugin::Plugin* plugin : plugin::plugins) {
				if (!plugin)
					continue;
				std::string pluginSlug = string::lowercase(plugin->slug);
				std::string pluginBrand = string::lowercase(plugin->getBrand());
				for (plugin::Model* model : plugin->models) {
					if (!model || model->hidden)
						continue;
					ModelSearchEntry e;
					e.model = model;
					e.rawPluginSlug = plugin->slug;
					e.rawSlug = model->slug;
					e.pluginSlug = pluginSlug;
					e.pluginBrand = pluginBrand;
					e.slug = string::lowercase(model->slug);
					e.name = string::lowercase(model->name);
					e.fullName = string::lowercase(model->getFullName());
					e.description = string::lowercase(model->description);
					for (int tagId : model->tagIds) {
						e.tags += string::lowercase(tag::getTag(tagId));
						e.tags += " ";
					}
					built.push_back(std::move(e));
				}
			}
			builtRevision = plugin::getPluginsRevision();
		}
		entries.swap(built);
		revision = builtRevision;
	}
};


struct Document::Internal {
	ScriptRuntime* runtime = NULL;
	panel::Manager* panels = NULL;
	McpServer* mcp = NULL;
	AudioAnalysis* audio = NULL;
	/** Root patch presentation interface (subpatch id 0). */
	subpatch::Info presentation;
	std::vector<ScriptAttachment> attached;
	std::vector<std::string> eventMessages;
	std::vector<std::string> pendingSaves;
	bool inScriptRun = false;
	bool debugTransactionActive = false;
	int frameCounter = 0;
	size_t nextTickIndex = 0;
	ModelSearchIndex modelIndex;
};


Document::Document() {
	internal = new Internal;
	internal->runtime = new ScriptRuntime();
	internal->panels = new panel::Manager(this);
	internal->mcp = new McpServer(this);
	internal->audio = new AudioAnalysis();
}


Document::~Document() {
	if (internal->mcp)
		delete internal->mcp;
	if (internal->panels) {
		panel::Manager* panels = internal->panels;
		internal->panels = NULL;
		delete panels;
	}
	if (internal->audio) {
		delete internal->audio;
		internal->audio = NULL;
	}
	if (internal->runtime)
		delete internal->runtime;
	delete internal;
}


Document* get() {
	if (!APP || !APP->scene)
		return NULL;
	return APP->scene->document;
}


void Document::step() {
	if (internal->audio)
		internal->audio->ensureAttached();
	if (internal->mcp)
		internal->mcp->step();
	if (internal->panels)
		internal->panels->step();
	if (!internal->runtime)
		return;
	internal->frameCounter++;
	if ((internal->frameCounter % 4) != 0)
		return;
	if (!internal->runtime->ready())
		return;
	// Do not report errors for onTick scripts while another action (e.g. a
	// panel drag or cable move) owns the active history transaction.
	if (APP->history && APP->history->isTransactionActive())
		return;
	// Run onTick handlers for enabled+autorun attached scripts with a bounded
	// per-tick wall-clock budget. The cursor rotates so scripts starved by the
	// budget run first on the next tick.
	size_t count = internal->attached.size();
	if (count == 0) {
		internal->nextTickIndex = 0;
		return;
	}
	const double budgetSeconds = 0.008;
	double deadline = system::getTime() + budgetSeconds;
	size_t start = internal->nextTickIndex % count;
	for (size_t n = 0; n < count; n++) {
		if (internal->attached.size() != count) {
			internal->nextTickIndex = internal->attached.empty() ? 0 : internal->nextTickIndex % internal->attached.size();
			return;
		}
		size_t i = (start + n) % count;
		if (system::getTime() >= deadline) {
			internal->nextTickIndex = i;
			return;
		}
		ScriptAttachment& s = internal->attached[i];
		if (!s.enabled || !s.autorun || !s.hasOnTick || s.tickErrorCount >= 3) {
			internal->nextTickIndex = (start + n + 1) % count;
			continue;
		}
		std::string scriptName = s.name;
		std::string out, err;
		bool ok = runScript(s.source, scriptName, "event", false, &out, &err, 80);
		if (!out.empty())
			internal->eventMessages.push_back(out);
		if (internal->attached.size() != count) {
			internal->nextTickIndex = internal->attached.empty() ? 0 : (i + 1) % internal->attached.size();
			if (!ok)
				internal->eventMessages.push_back("[" + scriptName + "] " + err + "\n");
			return;
		}
		if (!ok) {
			s.tickErrorCount++;
			s.lastError = err;
			internal->eventMessages.push_back("[" + scriptName + "] " + err + "\n");
			if (s.tickErrorCount >= 3) {
				internal->eventMessages.push_back("[" + scriptName + "] disabled after repeated errors\n");
				s.enabled = false;
			}
		}
		else {
			s.lastError.clear();
		}
		internal->nextTickIndex = (start + n + 1) % count;
		if (system::getTime() >= deadline)
			return;
	}
}


bool Document::consumeEventMessages(std::string* out) {
	if (internal->eventMessages.empty())
		return false;
	if (out) {
		for (const std::string& m : internal->eventMessages)
			out->append(m);
	}
	internal->eventMessages.clear();
	return true;
}


void Document::beginTransaction(const std::string& name) {
	APP->history->beginTransaction(name);
}


void Document::commitTransaction() {
	APP->history->commitTransaction();
}


void Document::abortTransaction() {
	APP->history->abortTransaction();
}


bool Document::isTransactionActive() {
	return APP->history->isTransactionActive();
}


bool Document::ensureRuntime(std::string* error) {
	return internal->runtime && internal->runtime->ensure(error);
}


bool Document::runtimeReady() {
	return internal->runtime && internal->runtime->ready();
}


void Document::resetRuntime() {
	if (internal->panels)
		internal->panels->clear();
	if (internal->runtime)
		internal->runtime->reset();
	for (ScriptAttachment& s : internal->attached) {
		s.tickErrorCount = 0;
		s.lastError.clear();
	}
	internal->nextTickIndex = 0;
}


ScriptRuntime* Document::scriptRuntime() {
	return internal->runtime;
}


panel::Manager* Document::panels() {
	return internal->panels;
}


AudioAnalysis* Document::audioAnalysis() {
	return internal->audio;
}


subpatch::Info* Document::presentationInfo() {
	if (internal && internal->panels)
		return &internal->presentation;
	return NULL;
}


McpServer* Document::mcpServer() {
	return internal->mcp;
}


void Document::pushEventMessage(const std::string& message) {
	internal->eventMessages.push_back(message);
}


json_t* Document::apiManifest() {
	if (!internal->runtime)
		return NULL;
	return internal->runtime->apiManifest();
}


static bool savePatchNow(const std::string& target, std::string* error);

static bool flushPendingSaves(std::vector<std::string>& pendingSaves, bool* savedOut, std::string* error) {
	bool saved = false;
	for (const std::string& target : pendingSaves) {
		if (!savePatchNow(target, error))
			return false;
		saved = true;
	}
	pendingSaves.clear();
	if (savedOut)
		*savedOut = saved;
	return true;
}


bool Document::checkScript(const std::string& source, const std::string& filename, const std::string& mode,
                           std::string* diagnostics, std::string* error) {
	if (!ensureRuntime(error))
		return false;
	return internal->runtime->check(source, filename, mode, diagnostics, error);
}


bool Document::debugStart(const std::string& source, const std::string& filename, const std::set<int>& breakpoints,
                          bool privileged, std::string* output, std::string* error, bool* pausedOut) {
	if (!APP || !APP->history) {
		if (error)
			*error = "No Rack context";
		return false;
	}
	if (APP->history->isTransactionActive()) {
		if (error)
			*error = "A script transaction is already running";
		return false;
	}
	if (!ensureRuntime(error))
		return false;
	APP->history->beginTransaction("debug: " + (filename.empty() ? std::string("script") : filename));
	internal->debugTransactionActive = true;
	internal->pendingSaves.clear();
	internal->inScriptRun = true;
	bool paused = false;
	std::string dbgErr;
	bool ok = internal->runtime->debugStart(this, source, filename, breakpoints, privileged, output, &dbgErr, &paused);
	internal->inScriptRun = false;
	if (!ok) {
		internal->pendingSaves.clear();
		APP->history->abortTransaction();
		internal->debugTransactionActive = false;
		if (error)
			*error = dbgErr;
		return false;
	}
	if (paused) {
		if (pausedOut)
			*pausedOut = true;
		return true;
	}
	bool savedDeferred = false;
	if (!flushPendingSaves(internal->pendingSaves, &savedDeferred, &dbgErr)) {
		APP->history->abortTransaction();
		internal->debugTransactionActive = false;
		if (error)
			*error = dbgErr;
		if (pausedOut)
			*pausedOut = false;
		return false;
	}
	APP->history->commitTransaction();
	if (savedDeferred)
		APP->history->setSaved();
	internal->debugTransactionActive = false;
	if (pausedOut)
		*pausedOut = false;
	return true;
}


bool Document::debugResume(DebugResumeMode mode, std::string* output, std::string* error, bool* pausedOut, bool* finishedOut) {
	if (!internal->debugTransactionActive) {
		if (error)
			*error = "No active debug session";
		return false;
	}
	internal->inScriptRun = true;
	bool paused = false;
	bool finished = false;
	std::string dbgErr;
	bool ok = internal->runtime->debugResume(mode, output, &dbgErr, &paused, &finished);
	internal->inScriptRun = false;
	if (!ok) {
		internal->pendingSaves.clear();
		if (APP && APP->history)
			APP->history->abortTransaction();
		internal->debugTransactionActive = false;
		if (error)
			*error = dbgErr;
		if (pausedOut)
			*pausedOut = false;
		if (finishedOut)
			*finishedOut = true;
		return false;
	}
	if (paused) {
		if (pausedOut)
			*pausedOut = true;
		if (finishedOut)
			*finishedOut = false;
		return true;
	}
	bool savedDeferred = false;
	if (APP && !flushPendingSaves(internal->pendingSaves, &savedDeferred, &dbgErr)) {
		APP->history->abortTransaction();
		internal->debugTransactionActive = false;
		if (error)
			*error = dbgErr;
		if (pausedOut)
			*pausedOut = false;
		if (finishedOut)
			*finishedOut = true;
		return false;
	}
	if (APP && APP->history) {
		APP->history->commitTransaction();
		if (savedDeferred)
			APP->history->setSaved();
	}
	internal->debugTransactionActive = false;
	if (pausedOut)
		*pausedOut = false;
	if (finishedOut)
		*finishedOut = true;
	return true;
}


void Document::debugStop() {
	if (!internal->debugTransactionActive)
		return;
	if (internal->runtime)
		internal->runtime->debugStop();
	internal->pendingSaves.clear();
	if (APP && APP->history)
		APP->history->abortTransaction();
	internal->debugTransactionActive = false;
}


bool Document::debugActive() {
	return internal->debugTransactionActive;
}


int Document::debugLine() {
	return internal->runtime ? internal->runtime->debugLine() : 0;
}


std::string Document::debugStack() {
	return internal->runtime ? internal->runtime->debugStack() : "";
}


std::string Document::debugVariables() {
	return internal->runtime ? internal->runtime->debugVariables() : "";
}


bool Document::runScript(const std::string& source, const std::string& filename, const std::string& mode,
                         bool privileged, std::string* output, std::string* error, int timeoutMs) {
	if (!APP || !APP->history) {
		if (error)
			*error = "No Rack context";
		return false;
	}
	if (APP->history->isTransactionActive()) {
		if (error)
			*error = "A script transaction is already running";
		return false;
	}
	std::string txName = "script: " + (filename.empty() ? std::string("console") : filename);
	APP->history->beginTransaction(txName);
	internal->pendingSaves.clear();
	internal->inScriptRun = true;
	std::string runErr;
	bool ok = internal->runtime->run(this, source, filename, mode, privileged, output, &runErr, timeoutMs);
	internal->inScriptRun = false;
	bool savedDeferred = false;
	if (ok) {
		// Flush deferred savePatch() requests only if the script succeeded,
		// before committing the transaction so a failed save rolls back cleanly.
		for (const std::string& target : internal->pendingSaves) {
			if (!savePatchNow(target, &runErr)) {
				ok = false;
				break;
			}
			savedDeferred = true;
		}
	}
	internal->pendingSaves.clear();
	if (ok) {
		APP->history->commitTransaction();
		if (savedDeferred)
			APP->history->setSaved();
	}
	else {
		APP->history->abortTransaction();
		if (error)
			*error = runErr;
	}
	return ok;
}


static bool savePatchNow(const std::string& target, std::string* error) {
	if (!APP || !APP->patch) {
		if (error)
			*error = "No patch manager";
		return false;
	}
	try {
		APP->patch->save(target);
	}
	catch (Exception& e) {
		if (error)
			*error = e.what();
		return false;
	}
	APP->patch->path = target;
	APP->history->setSaved();
	APP->patch->pushRecentPath(target);
	return true;
}


bool Document::savePatch(const std::string& path, std::string* error) {
	if (!APP || !APP->patch) {
		if (error)
			*error = "No patch manager";
		return false;
	}
	std::string target = path.empty() ? APP->patch->path : path;
	if (target.empty()) {
		if (error)
			*error = "No patch path set; use savePatch(\"/path/to/patch.vcv\")";
		return false;
	}
	if (target.size() > 4096) {
		if (error)
			*error = "Path too long";
		return false;
	}
	if (APP->history->isTransactionActive()) {
		if (internal->inScriptRun) {
			// Defer until the script finishes and the transaction commits.
			internal->pendingSaves.push_back(target);
			return true;
		}
		if (error)
			*error = "Cannot save patch inside a transaction";
		return false;
	}
	return savePatchNow(target, error);
}


bool Document::loadPatch(const std::string& path, std::string* error) {
	if (!APP || !APP->patch) {
		if (error)
			*error = "No patch manager";
		return false;
	}
	if (APP->history->isTransactionActive()) {
		if (error)
			*error = "Cannot load a patch inside a transaction";
		return false;
	}
	if (path.empty() || path.size() > 4096) {
		if (error)
			*error = "Invalid patch path";
		return false;
	}
	try {
		APP->patch->load(path);
	}
	catch (Exception& e) {
		if (error)
			*error = e.what();
		return false;
	}
	APP->patch->path = path;
	APP->history->setSaved();
	APP->patch->pushRecentPath(path);
	return true;
}


////////////////////
// Attached scripts / patch persistence
////////////////////


void Document::clearAttachedScripts() {
	internal->attached.clear();
	internal->nextTickIndex = 0;
}


void Document::attachScript(const std::string& name, const std::string& source, bool builtin, bool autorun) {
	for (ScriptAttachment& s : internal->attached) {
		if (s.name == name) {
			if (s.source != source) {
				s.source = source;
				s.hasOnTick = sourceHasOnTick(source);
				s.tickErrorCount = 0;
				s.lastError.clear();
			}
			s.builtin = builtin;
			s.autorun = autorun;
			return;
		}
	}
	ScriptAttachment s;
	s.name = name;
	s.source = source;
	s.builtin = builtin;
	s.autorun = autorun;
	s.enabled = false;
	s.hasOnTick = sourceHasOnTick(source);
	internal->attached.push_back(s);
}


bool Document::detachScript(const std::string& name) {
	for (auto it = internal->attached.begin(); it != internal->attached.end(); ++it) {
		if (it->name == name) {
			internal->attached.erase(it);
			if (internal->nextTickIndex >= internal->attached.size())
				internal->nextTickIndex = 0;
			return true;
		}
	}
	return false;
}


ScriptAttachment* Document::findAttachedScript(const std::string& name) {
	for (ScriptAttachment& s : internal->attached) {
		if (s.name == name)
			return &s;
	}
	return NULL;
}


std::vector<ScriptAttachment>& Document::attachedScripts() {
	return internal->attached;
}


static json_t* attachmentSummaryJson(const ScriptAttachment& s, bool includeSource = false) {
	json_t* obj = json_object();
	json_object_set_new(obj, "name", json_string(s.name.c_str()));
	json_object_set_new(obj, "builtin", json_boolean(s.builtin));
	json_object_set_new(obj, "autorun", json_boolean(s.autorun));
	json_object_set_new(obj, "enabled", json_boolean(s.enabled));
	json_object_set_new(obj, "inPatch", json_boolean(true));
	json_object_set_new(obj, "patchEnabled", json_boolean(s.enabled));
	json_object_set_new(obj, "patchAutorun", json_boolean(s.autorun));
	json_object_set_new(obj, "hasOnTick", json_boolean(s.hasOnTick));
	json_object_set_new(obj, "tickErrorCount", json_integer(s.tickErrorCount));
	if (!s.lastError.empty())
		json_object_set_new(obj, "lastError", json_string(s.lastError.c_str()));
	bool userExists = scriptrepo::exists(s.name, false);
	json_object_set_new(obj, "userExists", json_boolean(userExists));
	if (userExists)
		json_object_set_new(obj, "userPath", json_string(scriptrepo::userPathFor(s.name).c_str()));
	bool sourceDiffers = false;
	if (userExists) {
		std::string source, err;
		if (scriptrepo::read(s.name, &source, false, &err))
			sourceDiffers = source != s.source;
	}
	json_object_set_new(obj, "sourceDiffers", json_boolean(sourceDiffers));
	if (includeSource)
		json_object_set_new(obj, "source", json_stringn(s.source.data(), s.source.size()));
	return obj;
}


json_t* Document::attachedScriptsJson() {
	json_t* arr = json_array();
	for (const ScriptAttachment& s : internal->attached)
		json_array_append_new(arr, attachmentSummaryJson(s, true));
	return arr;
}


static json_t* panelViewsJson(panel::Manager* pm, int64_t id, const subpatch::Info* info, std::string* activeOut = NULL) {
	json_t* arr = json_array();
	if (activeOut)
		activeOut->clear();
	if (pm) {
		if (panel::Panel* p = pm->panel(id)) {
			if (activeOut)
				*activeOut = p->activeView;
			for (const std::string& v : p->views)
				json_array_append_new(arr, json_string(v.c_str()));
			return arr;
		}
	}
	if (info && !info->panelDesign.empty()) {
		json_error_t jerr;
		json_t* design = json_loads(info->panelDesign.c_str(), 0, &jerr);
		if (design && json_is_object(design)) {
			json_t* views = json_object_get(design, "views");
			if (views && json_is_array(views)) {
				size_t i;
				json_t* v;
				json_array_foreach(views, i, v) {
					if (!v || !json_is_object(v))
						continue;
					std::string name = getString(v, "name", "");
					if (!name.empty())
						json_array_append_new(arr, json_string(name.c_str()));
				}
			}
			if (activeOut && json_array_size(arr) > 0)
				*activeOut = json_string_value(json_array_get(arr, 0));
		}
		if (design)
			json_decref(design);
	}
	return arr;
}


static json_t* presentationToJson(const subpatch::Info& info, bool includeSource = true, bool includeDesign = true) {
	json_t* obj = json_object();
	json_object_set_new(obj, "name", json_string(info.panelName.c_str()));
	if (includeSource) {
		json_object_set_new(obj, "source", json_stringn(info.panelSource.data(), info.panelSource.size()));
	}
	else {
		json_object_set_new(obj, "hasSource", json_boolean(!info.panelSource.empty()));
		json_object_set_new(obj, "sourceLength", json_integer((json_int_t) info.panelSource.size()));
	}
	json_object_set_new(obj, "openOnLoad", json_boolean(info.openOnLoad));
	if (includeDesign) {
		if (!info.panelDesign.empty())
			json_object_set_new(obj, "design", json_stringn(info.panelDesign.data(), info.panelDesign.size()));
	}
	else if (!info.panelDesign.empty()) {
		json_object_set_new(obj, "hasDesign", json_boolean(true));
		json_object_set_new(obj, "designLength", json_integer((json_int_t) info.panelDesign.size()));
	}
	json_t* valsJ = json_object();
	for (auto& vp : info.panelValues) {
		if (!vp.first.empty() && vp.first.size() <= 128 && std::isfinite(vp.second))
			json_object_set_new(valsJ, vp.first.c_str(), json_real(vp.second));
	}
	json_object_set_new(obj, "values", valsJ);
	return obj;
}


static void presentationFromJson(subpatch::Info& info, json_t* obj) {
	info = subpatch::Info();
	info.id = 0;
	if (!obj || !json_is_object(obj))
		return;
	json_t* nameJ = json_object_get(obj, "name");
	if (nameJ && json_is_string(nameJ)) {
		const char* n = json_string_value(nameJ);
		if (n)
			info.panelName = std::string(n).substr(0, 256);
	}
	json_t* sourceJ = json_object_get(obj, "source");
	if (sourceJ && json_is_string(sourceJ)) {
		size_t len = json_string_length(sourceJ);
		if (len > 0 && len <= 256u * 1024u)
			info.panelSource.assign(json_string_value(sourceJ), len);
	}
	info.openOnLoad = getBool(obj, "openOnLoad", false);
	json_t* designJ = json_object_get(obj, "design");
	if (designJ && json_is_string(designJ)) {
		size_t len = json_string_length(designJ);
		if (len > 0 && len <= 512u * 1024u)
			info.panelDesign.assign(json_string_value(designJ), len);
	}
	json_t* valsJ = json_object_get(obj, "values");
	if (valsJ && json_is_object(valsJ)) {
		const char* key;
		json_t* value;
		int count = 0;
		json_object_foreach(valsJ, key, value) {
			if (++count > 512)
				break;
			if (!key || !*key || std::strlen(key) > 128 || !json_is_number(value))
				continue;
			double v = json_number_value(value);
			if (std::isfinite(v))
				info.panelValues[key] = (double) math::clamp((float) v, 0.f, 1.f);
		}
	}
}


/** Panel-only state used by targeted undo actions (avoids full subpatch snapshots). */
struct PanelFields {
	std::string name;
	std::string source;
	std::string design;
	int hp = 8;
	std::map<std::string, double> values;
	bool openOnLoad = false;
};


static PanelFields capturePanelFields(const subpatch::Info& info) {
	PanelFields f;
	f.name = info.panelName;
	f.source = info.panelSource;
	f.design = info.panelDesign;
	f.hp = info.panelHp;
	f.values = info.panelValues;
	f.openOnLoad = info.openOnLoad;
	return f;
}


static void applyPanelFields(subpatch::Info& info, const PanelFields& f) {
	info.panelName = f.name;
	info.panelSource = f.source;
	info.panelDesign = f.design;
	info.panelHp = f.hp;
	info.panelValues = f.values;
	info.openOnLoad = f.openOnLoad;
}


static bool panelFieldsEqual(const PanelFields& a, const PanelFields& b) {
	return a.name == b.name && a.source == b.source && a.design == b.design &&
	       a.hp == b.hp && a.values == b.values && a.openOnLoad == b.openOnLoad;
}


struct PanelFieldsAction : history::Action {
	Document* doc = NULL;
	bool presentation = false;
	int64_t subpatchId = 0;
	PanelFields before;
	PanelFields after;

	void restore(const PanelFields& f) {
		if (!doc)
			return;
		if (presentation) {
			if (subpatch::Info* info = doc->presentationInfo())
				applyPanelFields(*info, f);
			if (doc->panels())
				doc->panels()->reloadPanel(0);
			return;
		}
		subpatch::Manager& sm = subpatch::get();
		auto it = sm.subpatches.find(subpatchId);
		if (it == sm.subpatches.end())
			return;
		applyPanelFields(it->second, f);
		subpatch::touch(sm);
		if (doc->panels())
			doc->panels()->reloadPanel(subpatchId);
	}
	void undo() override { restore(before); }
	void redo() override { restore(after); }
};


static void pushPanelFieldsAction(Document* doc, bool presentation, int64_t subpatchId,
                                  const PanelFields& before, const PanelFields& after, const std::string& name) {
	if (!APP || !APP->history)
		return;
	PanelFieldsAction* act = new PanelFieldsAction;
	act->doc = doc;
	act->presentation = presentation;
	act->subpatchId = subpatchId;
	act->before = before;
	act->after = after;
	act->name = name;
	APP->history->push(act);
}


/** Tiny field action for the root presentation openOnLoad toggle (no Info copies). */
struct PresentationOpenOnLoadAction : history::Action {
	Document* doc = NULL;
	bool before = false;
	bool after = false;

	void apply(bool enabled) {
		if (!doc || !doc->internal)
			return;
		doc->internal->presentation.openOnLoad = enabled;
	}
	void undo() override { apply(before); }
	void redo() override { apply(after); }
};


bool Document::presentationOpenOnLoad() {
	return internal->presentation.openOnLoad;
}


void Document::setPresentationOpenOnLoad(bool enabled) {
	bool before = internal->presentation.openOnLoad;
	if (before == enabled)
		return;
	internal->presentation.openOnLoad = enabled;
	if (APP && APP->history) {
		PresentationOpenOnLoadAction* act = new PresentationOpenOnLoadAction;
		act->doc = this;
		act->before = before;
		act->after = enabled;
		act->name = "open presentation on load";
		APP->history->push(act);
	}
}


void Document::patchToJson(json_t* rootJ) {
	if (!rootJ)
		return;
	json_t* arr = json_array();
	for (const ScriptAttachment& s : internal->attached) {
		json_t* obj = json_object();
		json_object_set_new(obj, "name", json_string(s.name.c_str()));
		json_object_set_new(obj, "source", json_stringn(s.source.data(), s.source.size()));
		json_object_set_new(obj, "autorun", json_boolean(s.autorun));
		json_array_append_new(arr, obj);
	}
	json_object_set_new(rootJ, "scripts", arr);
	const subpatch::Info& pres = internal->presentation;
	if (!pres.panelSource.empty() || !pres.panelValues.empty() || pres.openOnLoad)
		json_object_set_new(rootJ, "presentation", presentationToJson(pres));
}


void Document::patchFromJson(json_t* rootJ) {
	presentationSetActive(false);
	panelDesignerClose();
	clearAttachedScripts();
	if (internal->panels)
		internal->panels->clear();
	if (internal->audio)
		internal->audio->clearSources();
	presentationFromJson(internal->presentation, rootJ ? json_object_get(rootJ, "presentation") : NULL);
	if (!rootJ)
		return;
	json_t* arr = json_object_get(rootJ, "scripts");
	if (arr && json_is_array(arr)) {
		size_t i;
		json_t* obj;
		json_array_foreach(arr, i, obj) {
			if (!json_is_object(obj))
				continue;
			const char* name = getString(obj, "name", "");
			json_t* srcJ = json_object_get(obj, "source");
			if (!name || !*name || !srcJ || !json_is_string(srcJ))
				continue;
			ScriptAttachment s;
			s.name = name;
			s.source = json_string_value(srcJ);
			if (s.source.size() > 1024 * 1024)
				continue;
			s.autorun = getBool(obj, "autorun", false);
			// Patch-provided scripts are never auto-enabled without explicit user action.
			s.enabled = false;
			s.hasOnTick = sourceHasOnTick(s.source);
			internal->attached.push_back(s);
		}
	}
	if (internal->presentation.openOnLoad && !internal->presentation.panelSource.empty())
		presentationSetActive(true);
}


////////////////////
// JSON helpers
////////////////////


static json_t* vecJson(math::Vec v) {
	return json_pack("[f, f]", v.x, v.y);
}


static bool argString(json_t* args, const char* key, std::string* out, bool required = false) {
	json_t* v = args ? json_object_get(args, key) : NULL;
	if (!v || !json_is_string(v)) {
		if (required)
			return false;
		if (out)
			out->clear();
		return true;
	}
	if (out)
		*out = json_string_value(v);
	return true;
}


static bool argInt(json_t* args, const char* key, int64_t* out, bool required = true) {
	json_t* v = args ? json_object_get(args, key) : NULL;
	if (!v || !json_is_integer(v)) {
		if (required)
			return false;
		return true;
	}
	*out = json_integer_value(v);
	return true;
}


static bool argNumber(json_t* args, const char* key, double* out, bool required = false) {
	json_t* v = args ? json_object_get(args, key) : NULL;
	if (!v || !json_is_number(v)) {
		if (required)
			return false;
		return true;
	}
	*out = json_number_value(v);
	return true;
}


static bool argBool(json_t* args, const char* key, bool* out, bool required = false) {
	json_t* v = args ? json_object_get(args, key) : NULL;
	if (!v || !json_is_boolean(v)) {
		if (required)
			return false;
		return true;
	}
	*out = json_is_true(v);
	return true;
}


/** Eurorack module coordinates are world positions in the Rack canvas.
Negative values fall outside the scrollable/zoomable rack area, so the model
must reject them instead of storing unreachable modules.
*/
static bool validateModuleCoordinate(const char* method, const char* axis, double value, std::string* error) {
	if (!std::isfinite(value) || value < 0.0) {
		if (error)
			*error = string::f("%s requires finite non-negative %s coordinate", method, axis);
		return false;
	}
	return true;
}


static std::string lower(const std::string& s) {
	return string::lowercase(s);
}


static bool containsToken(const std::string& haystackLower, const std::string& token) {
	return haystackLower.find(token) != std::string::npos;
}


////////////////////
// Models
////////////////////


static json_t* modelJson(plugin::Model* model) {
	json_t* obj = json_object();
	std::string pluginSlug = model->plugin ? model->plugin->slug : "";
	std::string brand = model->plugin ? model->plugin->getBrand() : "";
	json_object_set_new(obj, "plugin", json_string(pluginSlug.c_str()));
	json_object_set_new(obj, "brand", json_string(brand.c_str()));
	json_object_set_new(obj, "slug", json_string(model->slug.c_str()));
	json_object_set_new(obj, "name", json_string(model->name.c_str()));
	json_object_set_new(obj, "fullName", json_string(model->getFullName().c_str()));
	json_object_set_new(obj, "description", json_string(model->description.c_str()));
	json_object_set_new(obj, "hidden", json_boolean(model->hidden));
	json_t* tagsJ = json_array();
	for (int tagId : model->tagIds) {
		std::string t = tag::getTag(tagId);
		if (!t.empty())
			json_array_append_new(tagsJ, json_string(t.c_str()));
	}
	json_object_set_new(obj, "tags", tagsJ);
	return obj;
}


struct ModelMatch {
	plugin::Model* model;
	int score;
	const ModelSearchEntry* entry;
};


static std::vector<ModelMatch> searchModels(ModelSearchIndex& index, const std::string& query) {
	plugin::PluginLock pluginLock;
	index.ensure();
	std::vector<ModelMatch> matches;
	std::vector<std::string> tokens;
	std::string pluginFilter, tagFilter, slugFilter, nameFilter;
	// Split query into tokens
	std::string cur;
	auto flush = [&]() {
		if (cur.empty())
			return;
		std::string l = lower(cur);
		if (l.rfind("plugin:", 0) == 0)
			pluginFilter = l.substr(7);
		else if (l.rfind("tag:", 0) == 0)
			tagFilter = l.substr(4);
		else if (l.rfind("slug:", 0) == 0)
			slugFilter = l.substr(5);
		else if (l.rfind("name:", 0) == 0)
			nameFilter = l.substr(5);
		else
			tokens.push_back(l);
		cur.clear();
	};
	for (char c : query) {
		if (c == ' ' || c == '\t' || c == '\n') {
			flush();
		}
		else {
			cur.push_back(c);
		}
	}
	flush();
	std::string q = query.empty() ? std::string() : lower(query);

	for (const ModelSearchEntry& e : index.entries) {
		if (!e.model)
			continue;
		if (!pluginFilter.empty() && e.pluginSlug.find(pluginFilter) == std::string::npos && e.pluginBrand.find(pluginFilter) == std::string::npos)
			continue;
		if (!slugFilter.empty() && e.slug.find(slugFilter) == std::string::npos)
			continue;
		if (!nameFilter.empty() && e.name.find(nameFilter) == std::string::npos)
			continue;
		if (!tagFilter.empty() && e.tags.find(tagFilter) == std::string::npos)
			continue;
		bool ok = true;
		for (const std::string& t : tokens) {
			if (!containsToken(e.slug, t) && !containsToken(e.name, t) && !containsToken(e.fullName, t) &&
			    !containsToken(e.description, t) && !containsToken(e.tags, t) && !containsToken(e.pluginSlug, t) &&
			    !containsToken(e.pluginBrand, t)) {
				ok = false;
				break;
			}
		}
		if (!ok)
			continue;
		int score = 0;
		if (!q.empty()) {
			if (e.slug == q || e.name == q || e.fullName == q)
				score += 100;
			if (e.slug.find(q) != std::string::npos)
				score += 30;
			if (e.name.find(q) != std::string::npos)
				score += 30;
			for (const std::string& t : tokens) {
				if (e.slug.find(t) != std::string::npos)
					score += 10;
				if (e.name.find(t) != std::string::npos)
					score += 10;
				if (e.tags.find(t) != std::string::npos)
					score += 4;
			}
		}
		else {
			score = 1;
		}
		matches.push_back({e.model, score, &e});
	}
	std::sort(matches.begin(), matches.end(), [](const ModelMatch& a, const ModelMatch& b) {
		if (a.score != b.score)
			return a.score > b.score;
		if (a.entry->rawPluginSlug != b.entry->rawPluginSlug)
			return a.entry->rawPluginSlug < b.entry->rawPluginSlug;
		return a.entry->rawSlug < b.entry->rawSlug;
	});
	return matches;
}


static plugin::Model* resolveModel(ModelSearchIndex& modelIndex, const std::string& query, std::string* error) {
	std::string q = query;
	// plugin:slug or plugin/slug
	size_t sep = q.find(':');
	if (sep == std::string::npos)
		sep = q.find('/');
	if (sep != std::string::npos) {
		std::string pluginSlug = q.substr(0, sep);
		std::string modelSlug = q.substr(sep + 1);
		plugin::Model* m = plugin::getModel(pluginSlug, modelSlug);
		if (!m) {
			if (error)
				*error = string::f("Model not found: %s:%s", pluginSlug.c_str(), modelSlug.c_str());
			return NULL;
		}
		return m;
	}
	std::vector<ModelMatch> matches = searchModels(modelIndex, q);
	if (matches.empty()) {
		if (error)
			*error = "No model matches \"" + query + "\"";
		return NULL;
	}
	// Exact slug/name/fullName match wins
	std::string lq = lower(query);
	struct ExactEntry {
		plugin::Model* model;
		const ModelSearchEntry* entry;
	};
	std::vector<ExactEntry> exact;
	for (const ModelMatch& mm : matches) {
		if (mm.entry->slug == lq || mm.entry->name == lq || mm.entry->fullName == lq)
			exact.push_back({mm.model, mm.entry});
	}
	if (exact.size() == 1)
		return exact[0].model;
	if (matches.size() == 1)
		return matches[0].model;
	if (exact.size() > 1) {
		matches.clear();
		for (const ExactEntry& ex : exact)
			matches.push_back({ex.model, 100, ex.entry});
	}
	// If the top-scoring match is unique and strong, accept it
	if (!matches.empty() && (matches.size() == 1 || matches[0].score >= 50 && (matches.size() < 2 || matches[0].score > matches[1].score))) {
		return matches[0].model;
	}
	std::string candidates;
	for (size_t i = 0; i < matches.size() && i < 8; i++) {
		if (i > 0)
			candidates += ", ";
		candidates += matches[i].entry->rawPluginSlug + ":" + matches[i].entry->rawSlug;
	}
	if (error)
		*error = "Ambiguous model \"" + query + "\"; candidates: " + candidates;
	return NULL;
}


////////////////////
// Entity JSON
////////////////////


static engine::Module* findModule(int64_t id, ModuleWidget** mwOut = NULL) {
	if (!APP || !APP->engine || !APP->scene || !APP->scene->rack)
		return NULL;
	ModuleWidget* mw = APP->scene->rack->getModule(id);
	if (mwOut)
		*mwOut = mw;
	engine::Module* m = APP->engine->getModule(id);
	return m ? m : (mw ? mw->module : NULL);
}


static json_t* monadInfoJson(engine::Module* module);


static json_t* moduleJson(engine::Module* module, ModuleWidget* mw = NULL) {
	if (!module)
		return json_null();
	if (!mw)
		mw = APP->scene->rack->getModule(module->id);
	json_t* obj = json_object();
	json_object_set_new(obj, "id", json_integer(module->id));
	std::string pluginSlug = module->model && module->model->plugin ? module->model->plugin->slug : "";
	std::string brand = module->model && module->model->plugin ? module->model->plugin->getBrand() : "";
	std::string modelSlug = module->model ? module->model->slug : "";
	std::string modelName = module->model ? module->model->name : "";
	std::string fullName = module->model ? module->model->getFullName() : "";
	json_object_set_new(obj, "plugin", json_string(pluginSlug.c_str()));
	json_object_set_new(obj, "brand", json_string(brand.c_str()));
	json_object_set_new(obj, "slug", json_string(modelSlug.c_str()));
	json_object_set_new(obj, "model", json_string(modelSlug.c_str()));
	json_object_set_new(obj, "name", json_string(modelName.c_str()));
	json_object_set_new(obj, "fullName", json_string(fullName.c_str()));
	json_object_set_new(obj, "bypassed", json_boolean(module->isBypassed()));
	json_object_set_new(obj, "paramCount", json_integer((json_int_t) module->paramQuantities.size()));
	json_object_set_new(obj, "inputCount", json_integer((json_int_t) module->inputs.size()));
	json_object_set_new(obj, "outputCount", json_integer((json_int_t) module->outputs.size()));
	if (mw) {
		json_object_set_new(obj, "pos", vecJson(mw->box.pos));
		math::Vec nodalPos;
		if (APP->scene->rack->getNodalPos(mw, &nodalPos)) {
			json_object_set_new(obj, "hasNodalPos", json_boolean(true));
			json_object_set_new(obj, "nodalPos", vecJson(nodalPos));
		}
		else {
			json_object_set_new(obj, "hasNodalPos", json_boolean(false));
		}
	}
	subpatch::Manager& sm = subpatch::get();
	int64_t subId = subpatch::moduleParent(sm, module->id);
	json_object_set_new(obj, "subpatchId", json_integer(subId));
	std::string subName;
	if (subId != 0 && sm.subpatches.count(subId))
		subName = sm.subpatches[subId].name;
	json_object_set_new(obj, "subpatchName", json_string(subName.c_str()));
	json_object_set_new(obj, "monad", monadInfoJson(module));
	return obj;
}


static json_t* monadInfoJson(engine::Module* module) {
	json_t* obj = json_object();
	if (!module || !APP || !APP->engine) {
		json_object_set_new(obj, "linked", json_false());
		return obj;
	}
	std::string monadId;
	int memberCount = 0;
	bool syncOutputs = false;
	bool linked = APP->engine->monadGetInfo(module, &monadId, &memberCount, &syncOutputs);
	json_object_set_new(obj, "linked", json_boolean(linked));
	if (!linked)
		return obj;
	json_object_set_new(obj, "id", json_string(monadId.c_str()));
	std::string monadName = APP->engine->monadGetName(module);
	json_object_set_new(obj, "name", json_string(monadName.c_str()));
	json_object_set_new(obj, "memberCount", json_integer(memberCount));
	json_object_set_new(obj, "syncOutputs", json_boolean(syncOutputs));
	std::vector<int64_t> memberIds = APP->engine->monadGetGroupMemberIds(monadId);
	json_t* membersJ = json_array();
	for (int64_t memberId : memberIds)
		json_array_append_new(membersJ, json_integer(memberId));
	json_object_set_new(obj, "memberIds", membersJ);
	if (!memberIds.empty())
		json_object_set_new(obj, "leaderId", json_integer(memberIds.front()));
	std::vector<int> shared = APP->engine->monadGetSharedParamIds(module);
	json_t* sharedJ = json_array();
	for (int p : shared)
		json_array_append_new(sharedJ, json_integer(p));
	json_object_set_new(obj, "sharedParams", sharedJ);
	return obj;
}


static json_t* monadGroupJson(const std::string& monadId) {
	if (!APP || !APP->engine || monadId.empty())
		return NULL;
	std::vector<int64_t> memberIds = APP->engine->monadGetGroupMemberIds(monadId);
	if (memberIds.empty())
		return NULL;
	engine::Module* leader = APP->engine->getModule(memberIds.front());
	if (!leader)
		return NULL;
	std::string infoId;
	int memberCount = 0;
	bool syncOutputs = false;
	if (!APP->engine->monadGetInfo(leader, &infoId, &memberCount, &syncOutputs))
		return NULL;
	json_t* obj = json_object();
	json_object_set_new(obj, "id", json_string(monadId.c_str()));
	std::string monadName = APP->engine->monadGetName(leader);
	json_object_set_new(obj, "name", json_string(monadName.c_str()));
	json_object_set_new(obj, "plugin", json_string(leader->model && leader->model->plugin ? leader->model->plugin->slug.c_str() : ""));
	json_object_set_new(obj, "slug", json_string(leader->model ? leader->model->slug.c_str() : ""));
	json_object_set_new(obj, "model", json_string(leader->model ? leader->model->name.c_str() : ""));
	json_object_set_new(obj, "fullName", json_string(leader->model ? leader->model->getFullName().c_str() : ""));
	json_object_set_new(obj, "memberCount", json_integer(memberCount));
	json_object_set_new(obj, "leaderId", json_integer(memberIds.front()));
	json_object_set_new(obj, "syncOutputs", json_boolean(syncOutputs));
	json_t* membersJ = json_array();
	for (int64_t memberId : memberIds)
		json_array_append_new(membersJ, json_integer(memberId));
	json_object_set_new(obj, "memberIds", membersJ);
	json_t* sharedJ = json_array();
	std::vector<int> shared = APP->engine->monadGetSharedParamIds(leader);
	for (int p : shared)
		json_array_append_new(sharedJ, json_integer(p));
	json_object_set_new(obj, "sharedParams", sharedJ);
	return obj;
}


static bool parseSharedParamsArg(engine::Module* module, json_t* args, std::vector<int>* out, std::string* error) {
	out->clear();
	json_t* arr = args ? json_object_get(args, "sharedParams") : NULL;
	if (!arr || !json_is_array(arr)) {
		if (error)
			*error = "sharedParams must be an array of parameter indices";
		return false;
	}
	size_t n = json_array_size(arr);
	if (n > (size_t) module->paramQuantities.size()) {
		if (error)
			*error = "sharedParams contains too many entries";
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		json_t* v = json_array_get(arr, i);
		if (!json_is_integer(v)) {
			if (error)
				*error = "sharedParams entries must be integer parameter indices";
			return false;
		}
		int64_t id = json_integer_value(v);
		if (id < 0 || id >= (int64_t) module->paramQuantities.size()) {
			if (error)
				*error = string::f("sharedParams parameter index %lld out of range", (long long) id);
			return false;
		}
		out->push_back((int) id);
	}
	std::sort(out->begin(), out->end());
	out->erase(std::unique(out->begin(), out->end()), out->end());
	return true;
}


static json_t* thumbnailResponseJson(const std::vector<uint8_t>& png, const char* source, bool includeData,
                                     const std::string& path = "") {
	int width = 0, height = 0;
	std::string err;
	if (!thumbnail::validatePng(png, &width, &height, &err))
		return NULL;
	json_t* obj = json_object();
	json_object_set_new(obj, "ok", json_true());
	json_object_set_new(obj, "source", json_string(source ? source : ""));
	json_object_set_new(obj, "format", json_string("png"));
	json_object_set_new(obj, "mimeType", json_string("image/png"));
	json_object_set_new(obj, "width", json_integer(width));
	json_object_set_new(obj, "height", json_integer(height));
	json_object_set_new(obj, "bytes", json_integer((json_int_t) png.size()));
	if (!path.empty())
		json_object_set_new(obj, "path", json_stringn(path.data(), path.size()));
	if (includeData) {
		std::string b64 = panelassets::base64Encode(png.data(), png.size());
		json_object_set_new(obj, "data", json_stringn(b64.data(), b64.size()));
	}
	return obj;
}


static json_t* paramJson(engine::Module* module, int paramId) {
	if (!module || paramId < 0 || paramId >= (int) module->paramQuantities.size())
		return NULL;
	engine::ParamQuantity* pq = module->paramQuantities[paramId];
	if (!pq)
		return NULL;
	json_t* obj = json_object();
	json_object_set_new(obj, "moduleId", json_integer(module->id));
	json_object_set_new(obj, "id", json_integer(paramId));
	json_object_set_new(obj, "name", json_string(pq->name.c_str()));
	json_object_set_new(obj, "label", json_string(pq->getLabel().c_str()));
	json_object_set_new(obj, "value", json_real(pq->getValue()));
	json_object_set_new(obj, "scaledValue", json_real(pq->getScaledValue()));
	std::string display = pq->getDisplayValueString() + pq->getUnit();
	json_object_set_new(obj, "displayValue", json_string(display.c_str()));
	json_object_set_new(obj, "unit", json_string(pq->unit.c_str()));
	json_object_set_new(obj, "min", json_real(pq->getMinValue()));
	json_object_set_new(obj, "max", json_real(pq->getMaxValue()));
	json_object_set_new(obj, "default", json_real(pq->getDefaultValue()));
	json_object_set_new(obj, "description", json_string(pq->getDescription().c_str()));
	json_object_set_new(obj, "bounded", json_boolean(pq->isBounded()));
	bool monadShared = APP && APP->engine && APP->engine->monadIsParamShared(module, paramId);
	json_object_set_new(obj, "monadShared", json_boolean(monadShared));
	return obj;
}


static json_t* portJson(engine::Module* module, int portId, bool isInput) {
	if (!module)
		return NULL;
	engine::Port* port = NULL;
	if (isInput) {
		if (portId >= 0 && portId < (int) module->inputs.size())
			port = &module->inputs[portId];
	}
	else {
		if (portId >= 0 && portId < (int) module->outputs.size())
			port = &module->outputs[portId];
	}
	if (!port)
		return NULL;
	engine::PortInfo* info = isInput ? (portId < (int) module->inputInfos.size() ? module->inputInfos[portId] : NULL)
	                                 : (portId < (int) module->outputInfos.size() ? module->outputInfos[portId] : NULL);
	json_t* obj = json_object();
	json_object_set_new(obj, "moduleId", json_integer(module->id));
	json_object_set_new(obj, "portId", json_integer(portId));
	json_object_set_new(obj, "isInput", json_boolean(isInput));
	json_object_set_new(obj, "name", json_string(info ? info->getName().c_str() : ""));
	json_object_set_new(obj, "fullName", json_string(info ? info->getFullName().c_str() : ""));
	json_object_set_new(obj, "description", json_string(info ? info->getDescription().c_str() : ""));
	json_object_set_new(obj, "connected", json_boolean(port->isConnected()));
	json_object_set_new(obj, "voltage", json_real(port->getVoltage()));
	json_object_set_new(obj, "channels", json_integer(port->getChannels()));
	return obj;
}


static json_t* cableJson(CableWidget* cw) {
	if (!cw || !cw->cable)
		return NULL;
	engine::Cable* cable = cw->cable;
	json_t* obj = json_object();
	json_object_set_new(obj, "id", json_integer(cable->id));
	json_object_set_new(obj, "outputModuleId", json_integer(cable->outputModule ? cable->outputModule->id : -1));
	json_object_set_new(obj, "outputId", json_integer(cable->outputId));
	json_object_set_new(obj, "inputModuleId", json_integer(cable->inputModule ? cable->inputModule->id : -1));
	json_object_set_new(obj, "inputId", json_integer(cable->inputId));
	json_object_set_new(obj, "color", json_string(color::toHexString(cw->color).c_str()));
	std::string outName, inName;
	if (cable->outputModule && cable->outputId >= 0 && cable->outputId < (int) cable->outputModule->outputInfos.size() && cable->outputModule->outputInfos[cable->outputId])
		outName = cable->outputModule->outputInfos[cable->outputId]->getName();
	if (cable->inputModule && cable->inputId >= 0 && cable->inputId < (int) cable->inputModule->inputInfos.size() && cable->inputModule->inputInfos[cable->inputId])
		inName = cable->inputModule->inputInfos[cable->inputId]->getName();
	json_object_set_new(obj, "outputName", json_string(outName.c_str()));
	json_object_set_new(obj, "inputName", json_string(inName.c_str()));
	return obj;
}


static json_t* subpatchJson(const subpatch::Manager& sm, const subpatch::Info& info,
                            const std::map<int64_t, int>* moduleCounts = NULL,
                            const std::map<int64_t, int>* childCounts = NULL) {
	json_t* obj = json_object();
	json_object_set_new(obj, "id", json_integer(info.id));
	json_object_set_new(obj, "name", json_string(info.name.c_str()));
	json_object_set_new(obj, "parent", json_integer(info.parent));
	json_object_set_new(obj, "color", json_string(color::toHexString(info.color).c_str()));
	json_object_set_new(obj, "collapsed", json_boolean(info.collapsed));
	json_object_set_new(obj, "nodalPos", vecJson(info.nodalPos));
	int moduleCount = 0;
	if (moduleCounts) {
		auto it = moduleCounts->find(info.id);
		if (it != moduleCounts->end())
			moduleCount = it->second;
	}
	else {
		moduleCount = (int) subpatch::childModules(const_cast<subpatch::Manager&>(sm), info.id).size();
	}
	int childCount = 0;
	if (childCounts) {
		auto it = childCounts->find(info.id);
		if (it != childCounts->end())
			childCount = it->second;
	}
	else {
		childCount = (int) subpatch::childSubpatches(const_cast<subpatch::Manager&>(sm), info.id).size();
	}
	json_object_set_new(obj, "moduleCount", json_integer((json_int_t) moduleCount));
	json_object_set_new(obj, "childCount", json_integer((json_int_t) childCount));
	bool hasPanel = !info.panelSource.empty();
	json_object_set_new(obj, "hasPanel", json_boolean(hasPanel));
	json_object_set_new(obj, "panelHp", json_integer(info.panelHp));
	json_object_set_new(obj, "panelName", json_string(info.panelName.c_str()));
	Document* currentDoc = get();
	panel::Manager* pm = currentDoc ? currentDoc->panels() : NULL;
	if (pm) {
		std::string perr = pm->panelError(info.id);
		if (!perr.empty())
			json_object_set_new(obj, "panelError", json_string(perr.c_str()));
		if (hasPanel)
			json_object_set_new(obj, "panelBuilt", json_boolean(pm->hasPanel(info.id)));
	}
	if (hasPanel) {
		std::string active;
		json_t* viewsJ = panelViewsJson(pm, info.id, &info, &active);
		json_object_set_new(obj, "panelActiveView", json_string(active.c_str()));
		json_object_set_new(obj, "panelViews", viewsJ);
	}
	return obj;
}


/** Selected module widgets ordered by module id for deterministic API output. */
static std::vector<ModuleWidget*> selectedModuleWidgets(RackWidget* rack) {
	std::vector<ModuleWidget*> out;
	if (!rack)
		return out;
	for (ModuleWidget* mw : rack->getSelected()) {
		if (mw && mw->module)
			out.push_back(mw);
	}
	std::sort(out.begin(), out.end(), [](ModuleWidget* a, ModuleWidget* b) {
		return a->module->id < b->module->id;
	});
	return out;
}


/** Selected subpatch ids, filtering stale entries, ordered ascending. */
static std::vector<int64_t> selectedSubpatchIds(const subpatch::Manager& sm) {
	std::vector<int64_t> out;
	for (int64_t id : sm.selectedSubpatches) {
		if (sm.subpatches.count(id))
			out.push_back(id);
	}
	std::sort(out.begin(), out.end());
	return out;
}


/** Unified selection payload for the document model (ids + optional full objects). */
static json_t* selectionJson(RackWidget* rack, const subpatch::Manager& sm, bool detailed) {
	std::vector<ModuleWidget*> modules = selectedModuleWidgets(rack);
	std::vector<int64_t> subIds = selectedSubpatchIds(sm);
	json_t* obj = json_object();
	json_t* moduleIds = json_array();
	for (ModuleWidget* mw : modules)
		json_array_append_new(moduleIds, json_integer(mw->module->id));
	json_t* subpatchIds = json_array();
	for (int64_t id : subIds)
		json_array_append_new(subpatchIds, json_integer(id));
	int total = (int) (modules.size() + subIds.size());
	json_object_set_new(obj, "moduleIds", moduleIds);
	json_object_set_new(obj, "subpatchIds", subpatchIds);
	json_object_set_new(obj, "moduleCount", json_integer((json_int_t) modules.size()));
	json_object_set_new(obj, "subpatchCount", json_integer((json_int_t) subIds.size()));
	json_object_set_new(obj, "count", json_integer(total));
	json_object_set_new(obj, "hasSelection", json_boolean(total > 0));
	if (detailed) {
		json_t* modulesJ = json_array();
		for (ModuleWidget* mw : modules)
			json_array_append_new(modulesJ, moduleJson(mw->module, mw));
		json_object_set_new(obj, "modules", modulesJ);
		json_t* subpatchesJ = json_array();
		for (int64_t id : subIds) {
			auto it = sm.subpatches.find(id);
			if (it != sm.subpatches.end())
				json_array_append_new(subpatchesJ, subpatchJson(sm, it->second));
		}
		json_object_set_new(obj, "subpatches", subpatchesJ);
	}
	return obj;
}


static json_t* virtualPortJson(const subpatch::VirtualPort& vp) {
	json_t* obj = json_object();
	json_object_set_new(obj, "id", json_integer(vp.id));
	json_object_set_new(obj, "subpatchId", json_integer(vp.subpatchId));
	json_object_set_new(obj, "name", json_string(vp.name.c_str()));
	json_object_set_new(obj, "isInput", json_boolean(vp.isInput));
	json_t* targetsJ = json_array();
	for (const subpatch::PortTarget& t : vp.targets) {
		json_t* tj = json_object();
		json_object_set_new(tj, "moduleId", json_integer(t.moduleId));
		json_object_set_new(tj, "portId", json_integer(t.portId));
		json_array_append_new(targetsJ, tj);
	}
	json_object_set_new(obj, "targets", targetsJ);
	return obj;
}


////////////////////
// RPC dispatch
////////////////////


static bool resolveParamId(engine::Module* module, json_t* args, int* paramIdOut, std::string* error) {
	json_t* p = args ? json_object_get(args, "param") : NULL;
	if (!p)
		p = json_object_get(args, "paramId");
	if (!p) {
		if (error)
			*error = "Missing parameter argument";
		return false;
	}
	if (json_is_integer(p)) {
		int64_t id = json_integer_value(p);
		if (id < 0 || id >= (int64_t) module->paramQuantities.size()) {
			if (error)
				*error = string::f("Parameter index %lld out of range", (long long) id);
			return false;
		}
		*paramIdOut = (int) id;
		return true;
	}
	if (json_is_string(p)) {
		std::string query = lower(json_string_value(p));
		int found = -1;
		for (size_t i = 0; i < module->paramQuantities.size(); i++) {
			engine::ParamQuantity* pq = module->paramQuantities[i];
			if (!pq)
				continue;
			if (lower(pq->name) == query || lower(pq->getLabel()) == query) {
				found = (int) i;
				break;
			}
		}
		if (found < 0) {
			for (size_t i = 0; i < module->paramQuantities.size(); i++) {
				engine::ParamQuantity* pq = module->paramQuantities[i];
				if (pq && lower(pq->name).find(query) != std::string::npos) {
					found = (int) i;
					break;
				}
			}
		}
		if (found < 0) {
			if (error)
				*error = "Parameter not found: " + std::string(json_string_value(p));
			return false;
		}
		*paramIdOut = found;
		return true;
	}
	if (error)
		*error = "Invalid parameter argument";
	return false;
}


static bool resolvePortId(engine::Module* module, json_t* args, bool isInput, int* portIdOut, std::string* error) {
	json_t* p = args ? json_object_get(args, "port") : NULL;
	if (!p)
		p = json_object_get(args, "portId");
	if (!p) {
		if (error)
			*error = "Missing port argument";
		return false;
	}
	int count = isInput ? (int) module->inputs.size() : (int) module->outputs.size();
	if (json_is_integer(p)) {
		int64_t id = json_integer_value(p);
		if (id < 0 || id >= count) {
			if (error)
				*error = string::f("%s port index %lld out of range", isInput ? "Input" : "Output", (long long) id);
			return false;
		}
		*portIdOut = (int) id;
		return true;
	}
	if (json_is_string(p)) {
		std::string query = lower(json_string_value(p));
		auto& infos = isInput ? module->inputInfos : module->outputInfos;
		int found = -1;
		for (size_t i = 0; i < infos.size(); i++) {
			if (!infos[i])
				continue;
			if (lower(infos[i]->getName()) == query || lower(infos[i]->getFullName()) == query) {
				found = (int) i;
				break;
			}
		}
		if (found < 0) {
			for (size_t i = 0; i < infos.size(); i++) {
				if (infos[i] && lower(infos[i]->getName()).find(query) != std::string::npos) {
					found = (int) i;
					break;
				}
			}
		}
		if (found < 0) {
			if (error)
				*error = string::f("%s port not found: %s", isInput ? "Input" : "Output", json_string_value(p));
			return false;
		}
		*portIdOut = found;
		return true;
	}
	if (error)
		*error = "Invalid port argument";
	return false;
}


static void disconnectModuleActions(ModuleWidget* mw) {
	if (!mw)
		return;
	for (PortWidget* pw : mw->getPorts()) {
		if (!pw)
			continue;
		for (CableWidget* cw : APP->scene->rack->getCompleteCablesOnPort(pw)) {
			history::CableRemove* h = new history::CableRemove;
			h->setCable(cw);
			APP->history->push(h);
			APP->scene->rack->removeCable(cw);
			delete cw;
		}
	}
}


bool Document::dispatchCall(const std::string& method, json_t* args, bool privileged,
                            json_t** resultJ, std::string* error) {
	if (resultJ)
		*resultJ = NULL;
	auto fail = [&](const std::string& msg) -> bool {
		if (error)
			*error = msg;
		return false;
	};
	auto succeed = [&](json_t* value) -> bool {
		if (resultJ)
			*resultJ = value ? value : json_null();
		else if (value)
			json_decref(value);
		return true;
	};
	if (!APP || !APP->engine || !APP->scene || !APP->scene->rack)
		return fail("No Rack context");
	RackWidget* rack = APP->scene->rack;
	subpatch::Manager& sm = subpatch::get();

	if (method == "models.list") {
		std::string query;
		argString(args, "query", &query, false);
		int64_t limit = -1;
		if (args) {
			json_t* limJ = json_object_get(args, "limit");
			if (limJ && json_is_integer(limJ) && json_integer_value(limJ) >= 0)
				limit = json_integer_value(limJ);
		}
		std::vector<ModelMatch> matches = searchModels(internal->modelIndex, query);
		json_t* arr = json_array();
		for (size_t i = 0; i < matches.size(); i++) {
			if (limit >= 0 && (int64_t) i >= limit)
				break;
			json_array_append_new(arr, modelJson(matches[i].model));
		}
		return succeed(arr);
	}
	if (method == "models.get") {
		std::string pluginSlug, slug;
		if (!argString(args, "plugin", &pluginSlug, true) || !argString(args, "slug", &slug, true))
			return fail("models.get requires plugin and slug");
		plugin::Model* model = plugin::getModel(pluginSlug, slug);
		if (!model)
			return fail("Model not found: " + pluginSlug + ":" + slug);
		return succeed(modelJson(model));
	}
	if (method == "models.resolve") {
		std::string query;
		if (!argString(args, "query", &query, true))
			return fail("models.resolve requires query");
		std::string err;
		plugin::Model* model = resolveModel(internal->modelIndex, query, &err);
		if (!model)
			return fail(err);
		return succeed(modelJson(model));
	}
	if (method == "modules.list") {
		bool filterSub = args && json_object_get(args, "subpatchId") && json_is_integer(json_object_get(args, "subpatchId"));
		int64_t filterId = filterSub ? json_integer_value(json_object_get(args, "subpatchId")) : 0;
		bool deep = getBool(args, "deep", false);
		json_t* arr = json_array();
		for (ModuleWidget* mw : rack->getModules()) {
			if (!mw || !mw->module)
				continue;
			if (filterSub) {
				if (deep) {
					if (!subpatch::isModuleInSubtree(sm, mw->module->id, filterId))
						continue;
				}
				else if (subpatch::moduleParent(sm, mw->module->id) != filterId) {
					continue;
				}
			}
			json_array_append_new(arr, moduleJson(mw->module, mw));
		}
		return succeed(arr);
	}
	if (method == "modules.find") {
		std::string query;
		if (!argString(args, "query", &query, true))
			return fail("modules.find requires query");
		std::string q = lower(query);
		bool filterSub = args && json_object_get(args, "subpatchId") && json_is_integer(json_object_get(args, "subpatchId"));
		int64_t filterId = filterSub ? json_integer_value(json_object_get(args, "subpatchId")) : 0;
		bool deep = getBool(args, "deep", false);
		json_t* arr = json_array();
		for (ModuleWidget* mw : rack->getModules()) {
			if (!mw || !mw->module)
				continue;
			engine::Module* m = mw->module;
			if (filterSub) {
				if (deep) {
					if (!subpatch::isModuleInSubtree(sm, m->id, filterId))
						continue;
				}
				else if (subpatch::moduleParent(sm, m->id) != filterId) {
					continue;
				}
			}
			std::string hay = lower(m->model ? m->model->getFullName() + " " + m->model->slug + " " + (m->model->plugin ? m->model->plugin->slug : "") : "");
			if (hay.find(q) != std::string::npos)
				json_array_append_new(arr, moduleJson(m, mw));
		}
		return succeed(arr);
	}
	if (method == "modules.get") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("modules.get requires integer id");
		ModuleWidget* mw = NULL;
		engine::Module* m = findModule(id, &mw);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		return succeed(moduleJson(m, mw));
	}
	if (method == "modules.monadGet") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("modules.monadGet requires integer id");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		return succeed(monadInfoJson(m));
	}
	if (method == "monads.list") {
		std::string query;
		argString(args, "model", &query, false);
		if (query.empty())
			argString(args, "query", &query, false);
		std::string q = lower(query);
		json_t* arr = json_array();
		for (const std::string& id : APP->engine->monadGetGroupIds(NULL)) {
			json_t* group = monadGroupJson(id);
			if (!group)
				continue;
			if (!q.empty()) {
				std::string hay = lower(std::string(json_string_value(json_object_get(group, "name")) ? json_string_value(json_object_get(group, "name")) : "") + " " +
				                        (json_string_value(json_object_get(group, "fullName")) ? json_string_value(json_object_get(group, "fullName")) : "") + " " +
				                        (json_string_value(json_object_get(group, "model")) ? json_string_value(json_object_get(group, "model")) : "") + " " +
				                        (json_string_value(json_object_get(group, "slug")) ? json_string_value(json_object_get(group, "slug")) : "") + " " +
				                        (json_string_value(json_object_get(group, "plugin")) ? json_string_value(json_object_get(group, "plugin")) : ""));
				if (hay.find(q) == std::string::npos) {
					json_decref(group);
					continue;
				}
			}
			json_array_append_new(arr, group);
		}
		return succeed(arr);
	}
	if (method == "monads.create") {
		int64_t id = 0;
		if (!(argInt(args, "moduleId", &id) || argInt(args, "id", &id)))
			return fail("monads.create requires integer moduleId");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		if (APP->engine->monadIsLinked(m))
			return fail("Module is already in a monad");
		std::vector<int> sharedParams;
		if (args && json_object_get(args, "sharedParams")) {
			std::string parseErr;
			if (!parseSharedParamsArg(m, args, &sharedParams, &parseErr))
				return fail(parseErr);
		}
		bool ok = history::runMonadMutation(APP->engine, APP->history, m->id, "", "create monad", [&]() -> bool {
			if (!APP->engine->monadCreate(m))
				return false;
			for (int paramId : sharedParams) {
				if (!APP->engine->monadSetParamShared(m, paramId, true))
					return false;
			}
			return true;
		});
		if (!ok)
			return fail("Could not create monad");
		return succeed(monadInfoJson(m));
	}
	if (method == "monads.createFromSelection") {
		if (!APP || !APP->engine || !APP->scene || !APP->scene->rack)
			return fail("Rack window is unavailable");
		std::vector<int64_t> ids;
		json_t* idsJ = args ? json_object_get(args, "moduleIds") : NULL;
		if (idsJ) {
			if (!json_is_array(idsJ))
				return fail("monads.createFromSelection moduleIds must be an array of integers");
			size_t n = json_array_size(idsJ);
			if (n > 4096)
				return fail("monads.createFromSelection moduleIds contains too many entries");
			for (size_t i = 0; i < n; i++) {
				json_t* v = json_array_get(idsJ, i);
				if (!json_is_integer(v))
					return fail("monads.createFromSelection moduleIds entries must be integers");
				int64_t id = json_integer_value(v);
				if (!APP->engine->getModule(id))
					return fail(string::f("Module %lld not found", (long long) id));
				ids.push_back(id);
			}
		}
		else {
			for (ModuleWidget* mw : APP->scene->rack->getSelected()) {
				if (mw && mw->module)
					ids.push_back(mw->module->id);
			}
		}
		std::sort(ids.begin(), ids.end());
		ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
		if (ids.empty())
			return fail("No modules selected");
		plugin::Model* model = NULL;
		for (int64_t id : ids) {
			engine::Module* m = APP->engine->getModule(id);
			if (!m || !m->model)
				return fail(string::f("Module %lld not found", (long long) id));
			if (!model)
				model = m->model;
			else if (m->model != model)
				return fail("Selected modules must share the same model");
		}
		if (!monadCreateFromModuleIds(ids))
			return fail("Could not create monad from selection");
		engine::Module* first = APP->engine->getModule(ids.front());
		if (!first)
			return fail("Could not create monad from selection");
		return succeed(monadInfoJson(first));
	}
	if (method == "monads.join") {
		int64_t id = 0;
		if (!(argInt(args, "moduleId", &id) || argInt(args, "id", &id)))
			return fail("monads.join requires integer moduleId");
		std::string monadId;
		if (!argString(args, "monadId", &monadId, true) || monadId.empty())
			return fail("monads.join requires string monadId");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		if (APP->engine->monadGetGroupMemberCount(monadId) <= 0)
			return fail("Monad group not found: " + monadId);
		if (!history::runMonadMutation(APP->engine, APP->history, m->id, monadId, "join monad", [&]() -> bool {
			return APP->engine->monadJoin(m, monadId);
		}))
			return fail("Could not join monad (model mismatch or invalid group)");
		return succeed(monadInfoJson(m));
	}
	if (method == "monads.unlink") {
		int64_t id = 0;
		if (!(argInt(args, "moduleId", &id) || argInt(args, "id", &id)))
			return fail("monads.unlink requires integer moduleId");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		if (!APP->engine->monadIsLinked(m))
			return fail("Module is not in a monad");
		bool ok = history::runMonadMutation(APP->engine, APP->history, m->id, "", "unlink monad", [&]() -> bool {
			APP->engine->monadUnlink(m);
			return !APP->engine->monadIsLinked(m);
		});
		if (!ok)
			return fail("Could not unlink module from monad");
		return succeed(moduleJson(m));
	}
	if (method == "monads.setSyncOutputs") {
		int64_t id = 0;
		if (!(argInt(args, "moduleId", &id) || argInt(args, "id", &id)))
			return fail("monads.setSyncOutputs requires integer moduleId");
		bool enabled = false;
		if (!argBool(args, "enabled", &enabled, true))
			return fail("monads.setSyncOutputs requires boolean enabled");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		if (!APP->engine->monadIsLinked(m))
			return fail("Module is not in a monad");
		if (!history::runMonadMutation(APP->engine, APP->history, m->id, "", "synchronize monad outputs", [&]() -> bool {
			return APP->engine->monadSetSyncOutputs(m, enabled);
		}))
			return fail("Could not update monad output sync");
		return succeed(monadInfoJson(m));
	}
	if (method == "monads.rename") {
		int64_t id = 0;
		if (!(argInt(args, "moduleId", &id) || argInt(args, "id", &id)))
			return fail("monads.rename requires integer moduleId");
		std::string name;
		if (!argString(args, "name", &name, true))
			return fail("monads.rename requires string name");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		if (!APP->engine->monadIsLinked(m))
			return fail("Module is not in a monad");
		std::string oldName = APP->engine->monadGetName(m);
		std::string actionName = oldName.empty() ? std::string("rename monad") : string::f(string::translate("Monad.history.rename"), oldName.c_str());
		if (!history::runMonadMutation(APP->engine, APP->history, m->id, "", actionName, [&]() -> bool {
			engine::Module* mm = APP->engine->getModule(id);
			return mm && APP->engine->monadSetName(mm, name);
		}))
			return fail("Could not rename monad");
		return succeed(monadInfoJson(APP->engine->getModule(id)));
	}
	if (method == "monads.setParamShared") {
		int64_t id = 0;
		if (!(argInt(args, "moduleId", &id) || argInt(args, "id", &id)))
			return fail("monads.setParamShared requires integer moduleId");
		bool shared = false;
		if (!argBool(args, "shared", &shared, true))
			return fail("monads.setParamShared requires boolean shared");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		int paramId = -1;
		if (!resolveParamId(m, args, &paramId, error))
			return false;
		if (!shared && !APP->engine->monadIsLinked(m)) {
			return fail("Module is not in a monad");
		}
		bool ok = history::runMonadMutation(APP->engine, APP->history, m->id, "", "share monad parameter", [&]() -> bool {
			if (shared && !APP->engine->monadIsLinked(m)) {
				if (!APP->engine->monadCreate(m))
					return false;
			}
			return APP->engine->monadSetParamShared(m, paramId, shared);
		});
		if (!ok)
			return fail("Could not update shared parameter");
		return succeed(monadInfoJson(m));
	}
	if (method == "monads.setSharedParams") {
		int64_t id = 0;
		if (!(argInt(args, "moduleId", &id) || argInt(args, "id", &id)))
			return fail("monads.setSharedParams requires integer moduleId");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		std::vector<int> target;
		std::string parseErr;
		if (!parseSharedParamsArg(m, args, &target, &parseErr))
			return fail(parseErr);
		if (!APP->engine->monadIsLinked(m) && target.empty())
			return succeed(monadInfoJson(m));
		bool ok = history::runMonadMutation(APP->engine, APP->history, m->id, "", "share monad parameters", [&]() -> bool {
			if (!APP->engine->monadIsLinked(m)) {
				if (!APP->engine->monadCreate(m))
					return false;
			}
			std::vector<int> current = APP->engine->monadGetSharedParamIds(m);
			for (int p : current) {
				if (std::find(target.begin(), target.end(), p) == target.end()) {
					if (!APP->engine->monadSetParamShared(m, p, false))
						return false;
				}
			}
			for (int p : target) {
				if (std::find(current.begin(), current.end(), p) == current.end()) {
					if (!APP->engine->monadSetParamShared(m, p, true))
						return false;
				}
			}
			return true;
		});
		if (!ok)
			return fail("Could not update shared parameters");
		return succeed(monadInfoJson(m));
	}
	if (method == "thumbnail.patch") {
		std::string path;
		if (!argString(args, "path", &path, false))
			return fail("thumbnail.patch path must be a string");
		bool includeData = getBool(args, "includeData", true);
		std::vector<uint8_t> png;
		std::string err;
		std::string source = "rendered";
		if (!path.empty()) {
			if (!privileged)
				return fail("This script is not allowed to read thumbnail files");
			if (path.size() > 4096 || path.find('\0') != std::string::npos)
				return fail("Invalid patch path");
			if (!thumbnail::readPatchThumbnail(path, &png, &err))
				return fail(err.empty() ? ("Could not read patch thumbnail: " + path) : err);
			source = "file";
		}
		else {
			if (!APP->window || !APP->scene || !APP->scene->rack)
				return fail("Rack window is unavailable");
			int width = 0, height = 0;
			thumbnail::RenderStatus status = thumbnail::renderPatchThumbnail(APP->scene->rack, &png, &width, &height, &err);
			if (status != thumbnail::RenderStatus::Ok)
				return fail(err.empty() ? "Could not render patch thumbnail" : err);
		}
		json_t* out = thumbnailResponseJson(png, source.c_str(), includeData, source == "file" ? path : "");
		if (!out)
			return fail("Could not encode patch thumbnail response");
		return succeed(out);
	}
	if (method == "thumbnail.selection") {
		std::string source;
		argString(args, "source", &source, false);
		if (source.empty())
			source = "current";
		std::string path;
		argString(args, "path", &path, false);
		bool includeData = getBool(args, "includeData", true);
		std::vector<uint8_t> png;
		std::string err;
		std::string resultSource = "rendered";
		if (source == "current") {
			if (!APP->window || !APP->scene || !APP->scene->rack)
				return fail("Rack window is unavailable");
			int width = 0, height = 0;
			thumbnail::RenderStatus status = thumbnail::renderSelectionThumbnail(APP->scene->rack, &png, &width, &height, &err);
			if (status != thumbnail::RenderStatus::Ok)
				return fail(err.empty() ? "Could not render selection thumbnail" : err);
		}
		else if (source == "file") {
			if (!privileged)
				return fail("This script is not allowed to read thumbnail files");
			if (path.empty() || path.size() > 4096 || path.find('\0') != std::string::npos)
				return fail("Invalid selection path");
			if (!thumbnail::readSelectionThumbnail(path, &png, &err))
				return fail(err.empty() ? ("Could not read selection thumbnail: " + path) : err);
			resultSource = "file";
		}
		else if (source == "clipboard") {
			if (!privileged)
				return fail("This script is not allowed to read clipboard thumbnails");
			if (!APP->window)
				return fail("Rack window is unavailable");
			std::string text = APP->window->getClipboardString();
			if (text.size() > thumbnail::SELECTION_FILE_MAX_BYTES)
				return fail("Clipboard selection JSON is too large");
			if (!thumbnail::readSelectionThumbnailFromJsonString(text, &png, &err))
				return fail(err.empty() ? "Clipboard does not contain a selection thumbnail" : err);
			resultSource = "clipboard";
		}
		else {
			return fail("thumbnail.selection source must be current, file or clipboard");
		}
		json_t* out = thumbnailResponseJson(png, resultSource.c_str(), includeData, resultSource == "file" ? path : "");
		if (!out)
			return fail("Could not encode selection thumbnail response");
		return succeed(out);
	}
	if (method == "modules.add") {
		if (!APP->window)
			return fail("Scripting requires an open UI window");
		std::string query;
		std::string pluginSlug, slug;
		bool hasPlugin = argString(args, "plugin", &pluginSlug, false) && !pluginSlug.empty();
		bool hasSlug = argString(args, "slug", &slug, false) && !slug.empty();
		bool hasModel = argString(args, "model", &query, false) && !query.empty();
		plugin::Model* model = NULL;
		std::string err;
		if (hasPlugin && hasSlug)
			model = resolveModel(internal->modelIndex, pluginSlug + ":" + slug, &err);
		else if (hasModel)
			model = resolveModel(internal->modelIndex, query, &err);
		else
			return fail("modules.add requires model or plugin+slug");
		if (!model)
			return fail(err);
		// Validate Eurorack coordinates before creating or mutating anything.
		double x = 0.0, y = 0.0;
		json_t* xJ = args ? json_object_get(args, "x") : NULL;
		json_t* yJ = args ? json_object_get(args, "y") : NULL;
		bool hasPos = xJ && json_is_number(xJ);
		bool hasPosY = yJ && json_is_number(yJ);
		std::string coordErr;
		if (hasPos) {
			x = json_number_value(xJ);
			if (!validateModuleCoordinate("modules.add", "x", x, &coordErr))
				return fail(coordErr);
		}
		if (hasPosY) {
			y = json_number_value(yJ);
			if (!validateModuleCoordinate("modules.add", "y", y, &coordErr))
				return fail(coordErr);
		}
		engine::Module* module = model->createModule();
		if (!module)
			return fail("Model failed to create module: " + model->getFullName());
		module->model = model;
		ModuleWidget* mw = NULL;
		bool rackAdded = false;
		try {
			APP->engine->addModule(module);
			mw = model->createModuleWidget(module);
			if (!mw) {
				APP->engine->removeModule(module);
				delete module;
				return fail("Model failed to create module widget: " + model->getFullName());
			}
			rack->addModule(mw);
			rackAdded = true;

			// Subpatch membership
			int64_t subId = -1;
			if (args && json_object_get(args, "subpatchId") && json_is_integer(json_object_get(args, "subpatchId")))
				subId = json_integer_value(json_object_get(args, "subpatchId"));
			if (subId >= 0) {
				if (subId != 0 && !sm.subpatches.count(subId)) {
					// Roll back
					rack->removeModule(mw);
					delete mw;
					return fail(string::f("Subpatch %lld not found", (long long) subId));
				}
				if (subId == 0)
					sm.moduleParent.erase(module->id);
				else
					sm.moduleParent[module->id] = subId;
				subpatch::touch(sm);
			}

			// Position in rack (pixels) or default to the right of existing modules
			if (hasPos && hasPosY) {
				rack->setModulePosNearest(mw, math::Vec(x, y));
			}
			else {
				float maxRight = RACK_OFFSET.x;
				for (ModuleWidget* other : rack->getModules()) {
					if (!other || other == mw)
						continue;
					maxRight = std::max(maxRight, other->box.pos.x + other->box.size.x + RACK_GRID_WIDTH * 2.f);
				}
				rack->setModulePosNearest(mw, math::Vec(maxRight, RACK_OFFSET.y));
			}

			// Nodal position
			double nx = 0.0, ny = 0.0;
			if (argNumber(args, "nodalX", &nx, false) && argNumber(args, "nodalY", &ny, false) &&
			    args && json_object_get(args, "nodalX") && args && json_object_get(args, "nodalY")) {
				rack->setNodalPos(mw, math::Vec(nx, ny));
			}

			// History action (buffered if inside a script transaction)
			history::ModuleAdd* ha = new history::ModuleAdd;
			ha->setModule(mw);
			APP->history->push(ha);
			return succeed(moduleJson(module));
		}
		catch (Exception& e) {
			if (mw) {
				if (rackAdded)
					rack->removeModule(mw);
				delete mw;
			}
			else {
				APP->engine->removeModule(module);
				delete module;
			}
			return fail(e.what());
		}
		catch (std::exception& e) {
			if (mw) {
				if (rackAdded)
					rack->removeModule(mw);
				delete mw;
			}
			else {
				APP->engine->removeModule(module);
				delete module;
			}
			return fail(e.what());
		}
	}
	if (method == "modules.remove") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("modules.remove requires integer id");
		ModuleWidget* mw = rack->getModule(id);
		if (!mw)
			return fail(string::f("Module %lld not found", (long long) id));
		disconnectModuleActions(mw);
		history::ModuleRemove* mr = new history::ModuleRemove;
		mr->setModule(mw);
		APP->history->push(mr);
		rack->removeModule(mw);
		delete mw;
		return succeed(json_boolean(true));
	}
	if (method == "modules.params") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("modules.params requires integer id");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		json_t* arr = json_array();
		for (int i = 0; i < (int) m->paramQuantities.size(); i++) {
			json_t* pj = paramJson(m, i);
			if (pj)
				json_array_append_new(arr, pj);
		}
		return succeed(arr);
	}
	if (method == "modules.getParam") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("modules.getParam requires integer id");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		int paramId = -1;
		if (!resolveParamId(m, args, &paramId, error))
			return false;
		return succeed(paramJson(m, paramId));
	}
	if (method == "modules.setParam") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("modules.setParam requires integer id");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		int paramId = -1;
		if (!resolveParamId(m, args, &paramId, error))
			return false;
		engine::ParamQuantity* pq = m->paramQuantities[paramId];
		if (!pq)
			return fail("Parameter has no ParamQuantity");
		double value = 0.0;
		bool hasScaled = args && json_object_get(args, "scaled") && json_is_number(json_object_get(args, "scaled"));
		if (hasScaled) {
			double scaled = json_number_value(json_object_get(args, "scaled"));
			value = pq->fromScaled(math::clamp((float) scaled, 0.f, 1.f));
		}
		else if (!argNumber(args, "value", &value, true)) {
			return fail("modules.setParam requires value or scaled");
		}
		float newValue = (float) value;
		if (!std::isfinite(newValue))
			return fail("Parameter value is not finite");
		newValue = math::clampSafe(newValue, pq->getMinValue(), pq->getMaxValue());
		if (pq->snapEnabled)
			newValue = std::round(newValue);
		float oldValue = pq->getValue();
		if (std::fabs(newValue - oldValue) < 1e-7f)
			return succeed(paramJson(m, paramId));
		history::ParamChange* h = new history::ParamChange;
		h->moduleId = m->id;
		h->paramId = paramId;
		h->oldValue = oldValue;
		h->newValue = newValue;
		APP->engine->setParamValue(m, paramId, newValue);
		APP->history->push(h);
		return succeed(paramJson(m, paramId));
	}
	if (method == "modules.setBypass") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("modules.setBypass requires integer id");
		bool bypassed = false;
		if (!argBool(args, "bypassed", &bypassed, true))
			return fail("modules.setBypass requires boolean bypassed");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		if (m->isBypassed() != bypassed) {
			history::ModuleBypass* h = new history::ModuleBypass;
			h->moduleId = id;
			h->bypassed = bypassed;
			APP->engine->bypassModule(m, bypassed);
			APP->history->push(h);
		}
		return succeed(moduleJson(m));
	}
	if (method == "modules.setPos") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("modules.setPos requires integer id");
		double x = 0, y = 0;
		if (!argNumber(args, "x", &x, true) || !argNumber(args, "y", &y, true))
			return fail("modules.setPos requires x and y");
		std::string coordErr;
		if (!validateModuleCoordinate("modules.setPos", "x", x, &coordErr) ||
		    !validateModuleCoordinate("modules.setPos", "y", y, &coordErr))
			return fail(coordErr);
		ModuleWidget* mw = rack->getModule(id);
		if (!mw)
			return fail(string::f("Module %lld not found", (long long) id));
		history::ModuleMove* h = new history::ModuleMove;
		h->moduleId = id;
		h->oldPos = mw->box.pos;
		h->newPos = math::Vec(x, y);
		mw->box.pos = h->newPos;
		rack->updateExpanders();
		APP->history->push(h);
		return succeed(moduleJson(mw->module));
	}
	if (method == "modules.setNodalPos") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("modules.setNodalPos requires integer id");
		double x = 0, y = 0;
		if (!argNumber(args, "x", &x, true) || !argNumber(args, "y", &y, true))
			return fail("modules.setNodalPos requires x and y");
		ModuleWidget* mw = rack->getModule(id);
		if (!mw)
			return fail(string::f("Module %lld not found", (long long) id));
		rack->setNodalPos(mw, math::Vec(x, y));
		return succeed(moduleJson(mw->module));
	}
	if (method == "ports.list") {
		int64_t id = 0;
		if (!(argInt(args, "moduleId", &id) || argInt(args, "id", &id)))
			return fail("ports.list requires moduleId");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		bool onlyInput = getBool(args, "isInput", false);
		bool hasFilter = args && json_object_get(args, "isInput") && json_is_boolean(json_object_get(args, "isInput"));
		json_t* arr = json_array();
		if (!hasFilter || onlyInput) {
			for (int i = 0; i < (int) m->inputs.size(); i++)
				json_array_append_new(arr, portJson(m, i, true));
		}
		if (!hasFilter || !onlyInput) {
			for (int i = 0; i < (int) m->outputs.size(); i++)
				json_array_append_new(arr, portJson(m, i, false));
		}
		return succeed(arr);
	}
	if (method == "ports.get") {
		int64_t id = 0;
		if (!(argInt(args, "moduleId", &id) || argInt(args, "id", &id)))
			return fail("ports.get requires moduleId");
		engine::Module* m = findModule(id);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) id));
		bool isInput = getBool(args, "isInput", true);
		int portId = -1;
		if (!resolvePortId(m, args, isInput, &portId, error))
			return false;
		json_t* pj = portJson(m, portId, isInput);
		if (!pj)
			return fail("Port not found");
		return succeed(pj);
	}
	if (method == "cables.list") {
		json_t* arr = json_array();
		for (CableWidget* cw : rack->getCompleteCables()) {
			json_t* cj = cableJson(cw);
			if (cj)
				json_array_append_new(arr, cj);
		}
		return succeed(arr);
	}
	if (method == "cables.connect") {
		int64_t outModId = 0, inModId = 0;
		if (!argInt(args, "outputModuleId", &outModId) || !argInt(args, "inputModuleId", &inModId))
			return fail("cables.connect requires outputModuleId and inputModuleId");
		engine::Module* outMod = findModule(outModId);
		engine::Module* inMod = findModule(inModId);
		if (!outMod || !inMod)
			return fail("cables.connect: module not found");
		int64_t outId64 = -1, inId64 = -1;
		if (!argInt(args, "outputId", &outId64, false) && !argInt(args, "outputPort", &outId64, false))
			return fail("cables.connect requires outputId");
		if (!argInt(args, "inputId", &inId64, false) && !argInt(args, "inputPort", &inId64, false))
			return fail("cables.connect requires inputId");
		if (outId64 < 0 || outId64 >= (int64_t) outMod->outputs.size())
			return fail("Output port index out of range");
		if (inId64 < 0 || inId64 >= (int64_t) inMod->inputs.size())
			return fail("Input port index out of range");
		int outId = (int) outId64, inId = (int) inId64;
		bool replace = getBool(args, "replace", true);
		if (replace) {
			for (CableWidget* cw : rack->getCompleteCables()) {
				if (cw && cw->cable && cw->cable->inputModule == inMod && cw->cable->inputId == inId) {
					history::CableRemove* h = new history::CableRemove;
					h->setCable(cw);
					APP->history->push(h);
					rack->removeCable(cw);
					delete cw;
				}
			}
		}
		engine::Cable* cable = new engine::Cable;
		cable->outputModule = outMod;
		cable->outputId = outId;
		cable->inputModule = inMod;
		cable->inputId = inId;
		APP->engine->addCable(cable);
		CableWidget* cw = new CableWidget;
		cw->setCable(cable);
		std::string colorStr;
		if (argString(args, "color", &colorStr, false) && !colorStr.empty() && colorStr[0] == '#')
			cw->color = color::fromHexString(colorStr);
		else
			cw->color = rack->getNextCableColor();
		rack->addCable(cw);
		history::CableAdd* h = new history::CableAdd;
		h->setCable(cw);
		APP->history->push(h);
		return succeed(cableJson(cw));
	}
	if (method == "cables.disconnect") {
		int64_t cableId = 0;
		if (!argInt(args, "cableId", &cableId))
			return fail("cables.disconnect requires cableId");
		CableWidget* cw = rack->getCable(cableId);
		if (!cw)
			return fail(string::f("Cable %lld not found", (long long) cableId));
		history::CableRemove* h = new history::CableRemove;
		h->setCable(cw);
		APP->history->push(h);
		rack->removeCable(cw);
		delete cw;
		return succeed(json_boolean(true));
	}
	if (method == "cables.disconnectPort") {
		int64_t moduleId = 0;
		if (!argInt(args, "moduleId", &moduleId))
			return fail("cables.disconnectPort requires moduleId");
		engine::Module* m = findModule(moduleId);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) moduleId));
		bool isInput = getBool(args, "isInput", true);
		int portId = -1;
		if (!resolvePortId(m, args, isInput, &portId, error))
			return false;
		ModuleWidget* mw = rack->getModule(moduleId);
		PortWidget* pw = mw ? (isInput ? mw->getInput(portId) : mw->getOutput(portId)) : NULL;
		int count = 0;
		if (pw) {
			std::vector<CableWidget*> cables = rack->getCompleteCablesOnPort(pw);
			for (CableWidget* cw : cables) {
				history::CableRemove* h = new history::CableRemove;
				h->setCable(cw);
				APP->history->push(h);
				rack->removeCable(cw);
				delete cw;
				count++;
			}
		}
		return succeed(json_integer(count));
	}
	if (method == "subpatches.list") {
		// Build parent histograms once instead of rescanning every map per subpatch.
		std::map<int64_t, int> moduleCounts;
		std::map<int64_t, int> childCounts;
		for (auto& pair : sm.moduleParent)
			moduleCounts[pair.second]++;
		for (auto& pair : sm.subpatches)
			childCounts[pair.second.parent]++;
		json_t* arr = json_array();
		for (auto& pair : sm.subpatches)
			json_array_append_new(arr, subpatchJson(sm, pair.second, &moduleCounts, &childCounts));
		return succeed(arr);
	}
	if (method == "subpatches.get") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.get requires id");
		auto it = sm.subpatches.find(id);
		if (it == sm.subpatches.end())
			return fail(string::f("Subpatch %lld not found", (long long) id));
		return succeed(subpatchJson(sm, it->second));
	}
	if (method == "subpatches.create") {
		std::vector<int64_t> moduleIds;
		json_t* midsJ = args ? json_object_get(args, "moduleIds") : NULL;
		if (midsJ && json_is_array(midsJ)) {
			size_t i;
			json_t* v;
			json_array_foreach(midsJ, i, v) {
				if (json_is_integer(v)) {
					int64_t mid = json_integer_value(v);
					if (rack->getModule(mid))
						moduleIds.push_back(mid);
				}
			}
		}
		if (moduleIds.empty())
			return fail("subpatches.create requires at least one valid moduleId");
		std::string name;
		argString(args, "name", &name, false);
		int64_t parentId = 0;
		if (args && json_object_get(args, "parentId") && json_is_integer(json_object_get(args, "parentId")))
			parentId = json_integer_value(json_object_get(args, "parentId"));
		else
			parentId = sm.focus;
		if (parentId != 0 && !sm.subpatches.count(parentId))
			parentId = 0;
		json_t* beforeJ = subpatch::snapshot(sm);
		int64_t newId = subpatch::createSubpatch(sm, parentId, name, moduleIds, {});
		if (history::Action* snap = subpatch::makeSnapshotAction("group modules", beforeJ))
			APP->history->push(snap);
		auto it = sm.subpatches.find(newId);
		if (it == sm.subpatches.end())
			return fail("Could not create subpatch");
		return succeed(subpatchJson(sm, it->second));
	}
	if (method == "subpatches.ungroup") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.ungroup requires id");
		if (!sm.subpatches.count(id))
			return fail(string::f("Subpatch %lld not found", (long long) id));
		subpatch::ungroupSubpatchAction(rack, id);
		return succeed(json_boolean(true));
	}
	if (method == "subpatches.rename") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.rename requires id");
		std::string name;
		if (!argString(args, "name", &name, true))
			return fail("subpatches.rename requires name");
		if (!sm.subpatches.count(id))
			return fail(string::f("Subpatch %lld not found", (long long) id));
		subpatch::renameSubpatchAction(id, name);
		return succeed(subpatchJson(sm, sm.subpatches[id]));
	}
	if (method == "subpatches.setColor") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.setColor requires id");
		std::string colorStr;
		if (!argString(args, "color", &colorStr, true) || colorStr.empty() || colorStr[0] != '#')
			return fail("subpatches.setColor requires #RRGGBB color");
		if (!sm.subpatches.count(id))
			return fail(string::f("Subpatch %lld not found", (long long) id));
		subpatch::setSubpatchColorAction(id, color::fromHexString(colorStr));
		return succeed(subpatchJson(sm, sm.subpatches[id]));
	}
	if (method == "subpatches.setCollapsed") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.setCollapsed requires id");
		bool collapsed = false;
		if (!argBool(args, "collapsed", &collapsed, true))
			return fail("subpatches.setCollapsed requires collapsed");
		if (!sm.subpatches.count(id))
			return fail(string::f("Subpatch %lld not found", (long long) id));
		subpatch::setSubpatchCollapsedAction(id, collapsed);
		return succeed(subpatchJson(sm, sm.subpatches[id]));
	}
	if (method == "subpatches.focus") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.focus requires id");
		if (id != 0 && !sm.subpatches.count(id))
			return fail(string::f("Subpatch %lld not found", (long long) id));
		subpatch::navigateTo(sm, id, true);
		return succeed(json_boolean(true));
	}
	if (method == "subpatches.moveModules") {
		int64_t subId = 0;
		if (!argInt(args, "subpatchId", &subId))
			return fail("subpatches.moveModules requires subpatchId");
		if (subId != 0 && !sm.subpatches.count(subId))
			return fail(string::f("Subpatch %lld not found", (long long) subId));
		std::vector<int64_t> moduleIds;
		json_t* midsJ = args ? json_object_get(args, "moduleIds") : NULL;
		if (midsJ && json_is_array(midsJ)) {
			size_t i;
			json_t* v;
			json_array_foreach(midsJ, i, v) {
				if (json_is_integer(v) && rack->getModule(json_integer_value(v)))
					moduleIds.push_back(json_integer_value(v));
			}
		}
		if (moduleIds.empty())
			return fail("subpatches.moveModules requires moduleIds");
		subpatch::moveItemsToSubpatchAction(rack, moduleIds, {}, subId, math::Vec(0.f, 0.f),
		                                    "move modules to subpatch");
		return succeed(json_boolean(true));
	}
	if (method == "subpatches.setPanel") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.setPanel requires id");
		auto it = sm.subpatches.find(id);
		if (it == sm.subpatches.end())
			return fail(string::f("Subpatch %lld not found", (long long) id));
		std::string name, script, source;
		bool hasName = argString(args, "name", &name, false);
		bool hasSource = args && json_object_get(args, "source") && json_is_string(json_object_get(args, "source"));
		bool hasScript = argString(args, "script", &script, false) && !script.empty();
		if (hasSource) {
			source = getString(args, "source", "");
		}
		else if (hasScript) {
			std::string rerr;
			if (!scriptrepo::read(script, &source, false, &rerr)) {
				std::string rerr2;
				if (!scriptrepo::read(script, &source, true, &rerr2))
					return fail("Cannot read panel script: " + rerr2);
				if (!hasName)
					name = scriptrepo::normalizeName(script);
			}
			else if (!hasName) {
				name = scriptrepo::normalizeName(script);
			}
		}
		else {
			return fail("subpatches.setPanel requires source or script");
		}
		if (source.empty())
			return fail("Panel script source is empty");
		if (source.size() > 256u * 1024u)
			return fail("Panel script source is too large (limit 256 KB)");
		if (!hasName || name.empty())
			name = it->second.panelName.empty() ? "panel.as" : it->second.panelName;
		int hp = it->second.panelHp;
		int64_t hpArg = 0;
		if (args && json_object_get(args, "hp") && json_is_integer(json_object_get(args, "hp"))) {
			hpArg = json_integer_value(json_object_get(args, "hp"));
			if (hpArg < 1 || hpArg > 128)
				return fail("Panel HP must be between 1 and 128");
			hp = (int) hpArg;
		}
		PanelFields before = capturePanelFields(it->second);
		if (it->second.panelSource != source) {
			it->second.panelSource = source;
			it->second.panelDesign.clear();
			it->second.panelValues.clear();
		}
		it->second.panelName = name;
		it->second.panelHp = hp;
		PanelFields after = capturePanelFields(it->second);
		if (!panelFieldsEqual(before, after)) {
			subpatch::touch(sm);
			if (internal->panels && (before.source != after.source || before.hp != after.hp))
				internal->panels->reloadPanel(id);
			pushPanelFieldsAction(this, false, id, before, after, "set custom panel");
		}
		return succeed(subpatchJson(sm, sm.subpatches[id]));
	}
	if (method == "subpatches.clearPanel") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.clearPanel requires id");
		auto it = sm.subpatches.find(id);
		if (it == sm.subpatches.end())
			return fail(string::f("Subpatch %lld not found", (long long) id));
		if (it->second.panelSource.empty() && it->second.panelValues.empty())
			return succeed(subpatchJson(sm, it->second));
		bool dPres = false;
		int64_t dId = 0;
		if (panelDesignerGetTarget(&dPres, &dId) && !dPres && dId == id)
			panelDesignerClose();
		PanelFields before = capturePanelFields(it->second);
		it->second.panelSource.clear();
		it->second.panelDesign.clear();
		it->second.panelName.clear();
		it->second.panelHp = 8;
		it->second.panelValues.clear();
		PanelFields after = capturePanelFields(it->second);
		if (!panelFieldsEqual(before, after)) {
			subpatch::touch(sm);
			if (internal->panels && before.source != after.source)
				internal->panels->reloadPanel(id);
			pushPanelFieldsAction(this, false, id, before, after, "clear custom panel");
		}
		return succeed(subpatchJson(sm, sm.subpatches[id]));
	}
	if (method == "subpatches.getPanel") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.getPanel requires id");
		auto it = sm.subpatches.find(id);
		if (it == sm.subpatches.end())
			return fail(string::f("Subpatch %lld not found", (long long) id));
		const subpatch::Info& info = it->second;
		bool includeSource = true;
		if (args) {
			json_t* incJ = json_object_get(args, "includeSource");
			if (incJ && json_is_boolean(incJ))
				includeSource = json_is_true(incJ);
		}
		json_t* obj = json_object();
		json_object_set_new(obj, "name", json_string(info.panelName.c_str()));
		if (includeSource) {
			json_object_set_new(obj, "source", json_stringn(info.panelSource.data(), info.panelSource.size()));
		}
		else {
			json_object_set_new(obj, "hasSource", json_boolean(!info.panelSource.empty()));
			json_object_set_new(obj, "sourceLength", json_integer((json_int_t) info.panelSource.size()));
		}
		json_object_set_new(obj, "hp", json_integer(info.panelHp));
		json_t* valsJ = json_object();
		for (auto& vp : info.panelValues) {
			if (vp.first.empty() || vp.first.size() > 128 || !std::isfinite(vp.second))
				continue;
			json_object_set_new(valsJ, vp.first.c_str(), json_real(vp.second));
		}
		json_object_set_new(obj, "values", valsJ);
		if (internal->panels) {
			std::string perr = internal->panels->panelError(id);
			if (!perr.empty())
				json_object_set_new(obj, "error", json_string(perr.c_str()));
			json_object_set_new(obj, "built", json_boolean(internal->panels->hasPanel(id)));
		}
		std::string activeView;
		json_t* viewsJ = panelViewsJson(internal->panels, id, &info, &activeView);
		json_object_set_new(obj, "activeView", json_string(activeView.c_str()));
		json_object_set_new(obj, "views", viewsJ);
		json_object_set_new(obj, "viewCount", json_integer(json_array_size(viewsJ)));
		return succeed(obj);
	}
	if (method == "subpatches.setPanelHp") {
		int64_t id = 0, hp = 0;
		if (!argInt(args, "id", &id) || !argInt(args, "hp", &hp))
			return fail("subpatches.setPanelHp requires id and hp");
		if (hp < 1 || hp > 128)
			return fail("Panel HP must be between 1 and 128");
		auto it = sm.subpatches.find(id);
		if (it == sm.subpatches.end())
			return fail(string::f("Subpatch %lld not found", (long long) id));
		PanelFields before = capturePanelFields(it->second);
		it->second.panelHp = (int) hp;
		PanelFields after = capturePanelFields(it->second);
		if (!panelFieldsEqual(before, after)) {
			subpatch::touch(sm);
			pushPanelFieldsAction(this, false, id, before, after, "set panel HP");
		}
		return succeed(subpatchJson(sm, sm.subpatches[id]));
	}
	if (method == "subpatches.setPanelValue") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.setPanelValue requires id");
		std::string name;
		if (!argString(args, "name", &name, true) || name.empty() || name.size() > 128)
			return fail("subpatches.setPanelValue requires a valid name");
		double value = 0.0;
		if (!argNumber(args, "value", &value, true) || !std::isfinite(value))
			return fail("subpatches.setPanelValue requires a finite value");
		if (!sm.subpatches.count(id))
			return fail(string::f("Subpatch %lld not found", (long long) id));
		if (!internal->panels || !internal->panels->setExternalValue(id, name, value))
			return fail("Cannot set panel value");
		return succeed(json_boolean(true));
	}
	if (method == "subpatches.getPanelValue") {
		int64_t id = 0;
		if (!argInt(args, "id", &id))
			return fail("subpatches.getPanelValue requires id");
		std::string name;
		if (!argString(args, "name", &name, true) || name.empty() || name.size() > 128)
			return fail("subpatches.getPanelValue requires a valid name");
		if (!sm.subpatches.count(id))
			return fail(string::f("Subpatch %lld not found", (long long) id));
		double value = 0.0;
		if (!internal->panels || !internal->panels->getExternalValue(id, name, &value))
			return fail("Panel value not found: " + name);
		return succeed(json_real(value));
	}
	if (method == "subpatches.reloadPanels") {
		if (internal->panels)
			internal->panels->invalidateAll();
		return succeed(json_boolean(true));
	}
	if (method == "virtualPorts.list") {
		bool filter = args && json_object_get(args, "subpatchId") && json_is_integer(json_object_get(args, "subpatchId"));
		int64_t subId = filter ? json_integer_value(json_object_get(args, "subpatchId")) : 0;
		json_t* arr = json_array();
		for (auto& pair : sm.virtualPorts) {
			if (filter && pair.second.subpatchId != subId)
				continue;
			json_array_append_new(arr, virtualPortJson(pair.second));
		}
		return succeed(arr);
	}
	if (method == "virtualPorts.add") {
		int64_t subId = 0, moduleId = 0;
		if (!argInt(args, "subpatchId", &subId) || !argInt(args, "moduleId", &moduleId))
			return fail("virtualPorts.add requires subpatchId and moduleId");
		if (!sm.subpatches.count(subId))
			return fail(string::f("Subpatch %lld not found", (long long) subId));
		engine::Module* m = findModule(moduleId);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) moduleId));
		bool isInput = getBool(args, "isInput", true);
		int portId = -1;
		if (!resolvePortId(m, args, isInput, &portId, error))
			return false;
		std::string name;
		argString(args, "name", &name, false);
		if (subpatch::findVirtualPort(sm, subId, moduleId, portId, isInput))
			return fail("A virtual port already exists for this port");
		subpatch::VirtualPort* vp = subpatch::addVirtualPortAction(subId, moduleId, portId, isInput, name,
		                                                          "add virtual port");
		if (!vp)
			return fail("Could not add virtual port");
		return succeed(virtualPortJson(*vp));
	}
	if (method == "virtualPorts.remove") {
		int64_t vpId = 0;
		if (!argInt(args, "id", &vpId))
			return fail("virtualPorts.remove requires id");
		if (!sm.virtualPorts.count(vpId))
			return fail(string::f("Virtual port %lld not found", (long long) vpId));
		subpatch::removeVirtualPortAction(vpId);
		return succeed(json_boolean(true));
	}
	if (method == "virtualPorts.rename") {
		int64_t vpId = 0;
		if (!argInt(args, "id", &vpId))
			return fail("virtualPorts.rename requires id");
		std::string name;
		if (!argString(args, "name", &name, true))
			return fail("virtualPorts.rename requires name");
		if (!sm.virtualPorts.count(vpId))
			return fail(string::f("Virtual port %lld not found", (long long) vpId));
		subpatch::renameVirtualPortAction(vpId, name);
		return succeed(virtualPortJson(sm.virtualPorts[vpId]));
	}
	if (method == "virtualPorts.addTarget") {
		int64_t vpId = 0, moduleId = 0;
		if (!argInt(args, "virtualPortId", &vpId) || !argInt(args, "moduleId", &moduleId))
			return fail("virtualPorts.addTarget requires virtualPortId and moduleId");
		auto it = sm.virtualPorts.find(vpId);
		if (it == sm.virtualPorts.end())
			return fail(string::f("Virtual port %lld not found", (long long) vpId));
		engine::Module* m = findModule(moduleId);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) moduleId));
		int portId = -1;
		if (!resolvePortId(m, args, it->second.isInput, &portId, error))
			return false;
		subpatch::addVirtualPortTargetAction(vpId, moduleId, portId);
		return succeed(virtualPortJson(sm.virtualPorts[vpId]));
	}
	if (method == "virtualPorts.removeTarget") {
		int64_t vpId = 0, moduleId = 0;
		if (!argInt(args, "virtualPortId", &vpId) || !argInt(args, "moduleId", &moduleId))
			return fail("virtualPorts.removeTarget requires virtualPortId and moduleId");
		auto it = sm.virtualPorts.find(vpId);
		if (it == sm.virtualPorts.end())
			return fail(string::f("Virtual port %lld not found", (long long) vpId));
		engine::Module* m = findModule(moduleId);
		if (!m)
			return fail(string::f("Module %lld not found", (long long) moduleId));
		int portId = -1;
		if (!resolvePortId(m, args, it->second.isInput, &portId, error))
			return false;
		subpatch::removeVirtualPortTargetAction(vpId, moduleId, portId);
		return succeed(virtualPortJson(sm.virtualPorts[vpId]));
	}
	if (method == "ui.get") {
		return succeed(uinav::stateJson(this));
	}
	if (method == "ui.list") {
		return succeed(uinav::listJson(this));
	}
	if (method == "ui.navigate") {
		json_t* out = NULL;
		std::string err;
		if (!uinav::navigate(this, args, &out, &err)) {
			if (out)
				json_decref(out);
			return fail(err);
		}
		return succeed(out);
	}
	if (method == "ui.screenshot") {
		std::string path;
		json_t* pathJ = args ? json_object_get(args, "path") : NULL;
		if (pathJ) {
			if (!json_is_string(pathJ))
				return fail("ui.screenshot path must be a string");
			path.assign(json_string_value(pathJ), json_string_length(pathJ));
		}
		bool includeData = getBool(args, "includeData", true);
		json_t* out = NULL;
		std::string err;
		if (!uinav::screenshot(this, path, includeData, privileged, &out, &err)) {
			if (out)
				json_decref(out);
			return fail(err);
		}
		return succeed(out);
	}
	if (method == "view.get") {
		json_t* obj = json_object();
		int mode = getNodalViewMode();
		json_object_set_new(obj, "mode", json_integer(mode));
		json_object_set_new(obj, "focus", json_integer(sm.focus));
		std::vector<ModuleWidget*> modules = selectedModuleWidgets(rack);
		std::vector<int64_t> subIds = selectedSubpatchIds(sm);
		json_t* sel = json_array();
		for (ModuleWidget* mw : modules)
			json_array_append_new(sel, json_integer(mw->module->id));
		json_t* subIdsJ = json_array();
		for (int64_t id : subIds)
			json_array_append_new(subIdsJ, json_integer(id));
		int total = (int) (modules.size() + subIds.size());
		json_object_set_new(obj, "selectedModules", sel);
		// Kept for backwards compatibility: selectedSubpatches is the count.
		json_object_set_new(obj, "selectedSubpatches", json_integer((json_int_t) subIds.size()));
		json_object_set_new(obj, "selectedSubpatchCount", json_integer((json_int_t) subIds.size()));
		json_object_set_new(obj, "selectedSubpatchIds", subIdsJ);
		json_object_set_new(obj, "selectedModuleCount", json_integer((json_int_t) modules.size()));
		json_object_set_new(obj, "selectionCount", json_integer(total));
		json_object_set_new(obj, "hasSelection", json_boolean(total > 0));
		return succeed(obj);
	}
	if (method == "selection.get") {
		bool detailed = getBool(args, "detailed", true);
		return succeed(selectionJson(rack, sm, detailed));
	}
	if (method == "view.setMode") {
		int64_t mode = 0;
		if (!argInt(args, "mode", &mode) || mode < 0 || mode > 2)
			return fail("view.setMode requires mode 0, 1 or 2");
		setNodalViewMode((int) mode);
		return succeed(json_integer(mode));
	}
	if (method == "view.fit") {
		nodalViewZoomFit();
		return succeed(json_boolean(true));
	}
	if (method == "view.select") {
		rack->deselectAll();
		json_t* idsJ = args ? json_object_get(args, "moduleIds") : NULL;
		int count = 0;
		if (idsJ && json_is_array(idsJ)) {
			size_t i;
			json_t* v;
			json_array_foreach(idsJ, i, v) {
				if (!json_is_integer(v))
					continue;
				ModuleWidget* mw = rack->getModule(json_integer_value(v));
				if (mw) {
					rack->select(mw, true);
					count++;
				}
			}
		}
		return succeed(json_integer(count));
	}
	if (method == "view.selectAll") {
		rack->selectAll();
		return succeed(json_boolean(true));
	}
	if (method == "view.deselectAll") {
		rack->deselectAll();
		sm.selectedSubpatches.clear();
		subpatch::touch(sm);
		return succeed(json_boolean(true));
	}
	if (method == "patch.info") {
		json_t* obj = json_object();
		json_object_set_new(obj, "path", json_string(APP->patch->path.c_str()));
		json_object_set_new(obj, "dirty", json_boolean(!APP->history->isSaved()));
		json_object_set_new(obj, "moduleCount", json_integer((json_int_t) rack->getModules().size()));
		json_object_set_new(obj, "cableCount", json_integer((json_int_t) rack->getCompleteCables().size()));
		json_object_set_new(obj, "subpatchCount", json_integer((json_int_t) sm.subpatches.size()));
		json_object_set_new(obj, "undoName", json_string(APP->history->getUndoName().c_str()));
		json_object_set_new(obj, "redoName", json_string(APP->history->getRedoName().c_str()));
		return succeed(obj);
	}
	if (method == "patch.save") {
		if (!privileged)
			return fail("This script is not allowed to save patches");
		std::string path;
		argString(args, "path", &path, false);
		std::string err;
		if (!savePatch(path, &err))
			return fail(err);
		return succeed(json_string(path.empty() ? APP->patch->path.c_str() : path.c_str()));
	}
	if (method == "scripts.list") {
		json_t* listJ = scriptrepo::list();
		json_t* metaJ = scriptrepo::metadata();
		for (const char* key : {"user", "examples"}) {
			json_t* arr = json_object_get(listJ, key);
			if (!arr || !json_is_array(arr))
				continue;
			bool builtin = std::strcmp(key, "examples") == 0;
			size_t n = std::min<size_t>(json_array_size(arr), 512u);
			for (size_t i = 0; i < n; i++) {
				json_t* entry = json_array_get(arr, i);
				if (!entry || !json_is_object(entry))
					continue;
				std::string name = getString(entry, "name", "");
				std::string description, tags;
				bool favorite = false;
				if (json_t* meta = json_object_get(metaJ, name.c_str())) {
					if (json_is_object(meta)) {
						description = getString(meta, "description", "");
						tags = getString(meta, "tags", "");
						if (!builtin)
							favorite = getBool(meta, "favorite", false);
					}
				}
				std::string source;
				bool hasOnTick = false;
				bool hasBuildPanel = false;
				if (!name.empty() && scriptrepo::read(name, &source, builtin, NULL)) {
					if (description.empty())
						description = sourceFirstComment(source);
					hasOnTick = sourceHasOnTick(source);
					hasBuildPanel = sourceHasBuildPanel(source);
				}
				ScriptAttachment* att = NULL;
				for (ScriptAttachment& as : internal->attached) {
					if (as.name == name) {
						att = &as;
						break;
					}
				}
				json_object_set_new(entry, "description", json_string(description.c_str()));
				json_object_set_new(entry, "tags", json_string(tags.c_str()));
				json_object_set_new(entry, "favorite", json_boolean(favorite));
				json_object_set_new(entry, "inPatch", json_boolean(att != NULL));
				json_object_set_new(entry, "patchEnabled", json_boolean(att && att->enabled));
				json_object_set_new(entry, "patchAutorun", json_boolean(att && att->autorun));
				json_object_set_new(entry, "sourceDiffers", json_boolean(att && !source.empty() && att->source != source));
				json_object_set_new(entry, "hasOnTick", json_boolean(hasOnTick));
				json_object_set_new(entry, "hasBuildPanel", json_boolean(hasBuildPanel));
			}
		}
		json_decref(metaJ);
		return succeed(listJ);
	}
	if (method == "scripts.metadata") {
		return succeed(scriptrepo::metadata());
	}
	if (method == "scripts.setMetadata") {
		if (!privileged)
			return fail("This script is not allowed to update tool metadata");
		std::string name;
		if (!argString(args, "name", &name, true))
			return fail("scripts.setMetadata requires name");
		std::string norm = scriptrepo::normalizeName(name);
		if (norm.empty())
			return fail("Invalid tool name");
		if (!scriptrepo::exists(norm, false) && !scriptrepo::exists(norm, true))
			return fail("Tool not found: " + norm);
		json_t* metaAll = scriptrepo::metadata();
		std::string description, tags;
		bool favorite = false;
		if (json_t* ex = json_object_get(metaAll, norm.c_str())) {
			if (json_is_object(ex)) {
				description = getString(ex, "description", "");
				tags = getString(ex, "tags", "");
				favorite = getBool(ex, "favorite", false);
			}
		}
		json_decref(metaAll);
		if (args && json_object_get(args, "description")) {
			if (!argString(args, "description", &description, true))
				return fail("scripts.setMetadata description must be a string");
			description = string::trim(description);
			if (description.size() > 1024)
				description.resize(1024);
		}
		if (args && json_object_get(args, "tags")) {
			if (!argString(args, "tags", &tags, true))
				return fail("scripts.setMetadata tags must be a string");
			tags = string::trim(tags);
			if (tags.size() > 512)
				tags.resize(512);
		}
		if (args && json_object_get(args, "favorite")) {
			if (!argBool(args, "favorite", &favorite, true))
				return fail("scripts.setMetadata favorite must be a boolean");
		}
		std::string err;
		if (!scriptrepo::setMetadata(norm, description, tags, favorite, &err))
			return fail(err);
		json_t* obj = json_object();
		json_object_set_new(obj, "name", json_string(norm.c_str()));
		json_object_set_new(obj, "description", json_string(description.c_str()));
		json_object_set_new(obj, "tags", json_string(tags.c_str()));
		json_object_set_new(obj, "favorite", json_boolean(favorite));
		return succeed(obj);
	}
	if (method == "scripts.duplicate") {
		if (!privileged)
			return fail("This script is not allowed to duplicate tools");
		std::string name;
		if (!argString(args, "name", &name, true))
			return fail("scripts.duplicate requires name");
		bool builtin = getBool(args, "builtin", false);
		std::string created, err;
		if (!scriptrepo::duplicate(name, builtin, &created, &err))
			return fail(err);
		return succeed(json_string(created.c_str()));
	}
	if (method == "scripts.writeNew") {
		if (!privileged)
			return fail("This script is not allowed to write tool files");
		std::string source;
		if (!argString(args, "source", &source, true))
			return fail("scripts.writeNew requires source");
		std::string baseName;
		argString(args, "name", &baseName, false);
		if (baseName.empty())
			baseName = "tool.as";
		std::string created, err;
		if (!scriptrepo::writeNewTool(baseName, source, &created, &err))
			return fail(err);
		return succeed(json_string(created.c_str()));
	}
	if (method == "scripts.import") {
		if (!privileged)
			return fail("This script is not allowed to import tools");
		std::string path;
		if (!argString(args, "path", &path, true) || path.empty())
			return fail("scripts.import requires path");
		if (path.size() > 4096)
			return fail("Tool path is too long");
		std::string created, err;
		if (!scriptrepo::importTool(path, &created, &err))
			return fail(err);
		return succeed(json_string(created.c_str()));
	}
	if (method == "scripts.recent") {
		json_t* arr = json_array();
		for (const std::string& name : toolsui::recentTools())
			json_array_append_new(arr, json_string(name.c_str()));
		return succeed(arr);
	}
	if (method == "scripts.use") {
		if (!privileged)
			return fail("This script is not allowed to activate tools");
		std::string name;
		if (!argString(args, "name", &name, true) || name.empty())
			return fail("scripts.use requires name");
		bool builtin = getBool(args, "builtin", false);
		bool hasAutorun = false;
		bool autorun = false;
		if (args && json_object_get(args, "autorun")) {
			if (!argBool(args, "autorun", &autorun, true))
				return fail("scripts.use autorun must be a boolean");
			hasAutorun = true;
		}
		std::string norm = scriptrepo::normalizeName(name);
		if (norm.empty())
			return fail("Invalid tool name");
		std::string created;
		if (builtin) {
			std::string err;
			if (!scriptrepo::duplicate(norm, true, &created, &err))
				return fail(err);
			norm = created;
		}
		ScriptAttachment* existing = findAttachedScript(norm);
		bool createdAttachment = false;
		if (!existing) {
			std::string source, err;
			if (!scriptrepo::read(norm, &source, false, &err))
				return fail(err);
			attachScript(norm, source, false, autorun);
			existing = findAttachedScript(norm);
			if (!existing)
				return fail("Could not attach tool: " + norm);
			createdAttachment = true;
		}
		else if (hasAutorun) {
			existing->autorun = autorun;
		}
		std::string runOut;
		bool ok = true;
		if (!existing->enabled) {
			std::string runErr;
			ok = runScript(existing->source, existing->name, "script", false, &runOut, &runErr, 1500);
			if (!ok) {
				if (ScriptAttachment* s2 = findAttachedScript(norm))
					s2->lastError = runErr.empty() ? "Tool failed to run" : runErr;
				if (createdAttachment)
					detachScript(norm);
				std::string msg = runErr.empty() ? "Tool failed to run" : runErr;
				if (!runOut.empty())
					msg += "\n" + runOut;
				return fail(msg);
			}
			if (ScriptAttachment* s2 = findAttachedScript(norm)) {
				s2->enabled = true;
				s2->tickErrorCount = 0;
				s2->lastError.clear();
			}
		}
		toolsui::recordRecentTool(norm);
		ScriptAttachment* finalAtt = findAttachedScript(norm);
		json_t* obj = finalAtt ? attachmentSummaryJson(*finalAtt) : json_object();
		if (!created.empty())
			json_object_set_new(obj, "created", json_string(created.c_str()));
		json_object_set_new(obj, "output", json_stringn(runOut.data(), runOut.size()));
		return succeed(obj);
	}
	if (method == "scripts.syncAttached") {
		if (!privileged)
			return fail("This script is not allowed to update attached scripts");
		std::string name;
		if (!argString(args, "name", &name, true) || name.empty())
			return fail("scripts.syncAttached requires name");
		ScriptAttachment* s = findAttachedScript(name);
		if (!s)
			s = findAttachedScript(scriptrepo::normalizeName(name));
		if (!s)
			return fail("Attached script not found: " + name);
		std::string toolName = s->name;
		std::string source, err;
		if (!scriptrepo::read(toolName, &source, false, &err))
			return fail(err);
		s->source = source;
		s->builtin = false;
		s->hasOnTick = sourceHasOnTick(source);
		s->tickErrorCount = 0;
		s->lastError.clear();
		return succeed(attachmentSummaryJson(*s));
	}
	if (method == "scripts.saveAttachedAsTool") {
		if (!privileged)
			return fail("This script is not allowed to save patch scripts as tools");
		std::string name;
		if (!argString(args, "name", &name, true) || name.empty())
			return fail("scripts.saveAttachedAsTool requires name");
		ScriptAttachment* s = findAttachedScript(name);
		if (!s)
			s = findAttachedScript(scriptrepo::normalizeName(name));
		if (!s)
			return fail("Attached script not found: " + name);
		std::string baseName;
		argString(args, "newName", &baseName, false);
		if (baseName.empty())
			baseName = s->name;
		std::string created, err;
		if (!scriptrepo::writeNewTool(baseName, s->source, &created, &err))
			return fail(err);
		s->name = created;
		s->builtin = false;
		s->lastError.clear();
		json_t* obj = attachmentSummaryJson(*s);
		json_object_set_new(obj, "created", json_string(created.c_str()));
		return succeed(obj);
	}
	if (method == "scripts.read") {
		std::string name;
		if (!argString(args, "name", &name, true))
			return fail("scripts.read requires name");
		bool builtin = getBool(args, "builtin", false);
		std::string source, err;
		if (!scriptrepo::read(name, &source, builtin, &err))
			return fail(err);
		json_t* obj = json_object();
		json_object_set_new(obj, "name", json_string(scriptrepo::normalizeName(name).c_str()));
		json_object_set_new(obj, "source", json_stringn(source.data(), source.size()));
		json_object_set_new(obj, "builtin", json_boolean(builtin));
		return succeed(obj);
	}
	if (method == "scripts.write") {
		if (!privileged)
			return fail("This script is not allowed to write script files");
		std::string name, source;
		if (!argString(args, "name", &name, true) || !argString(args, "source", &source, true))
			return fail("scripts.write requires name and source");
		std::string err;
		if (!scriptrepo::write(name, source, &err))
			return fail(err);
		return succeed(json_string(scriptrepo::normalizeName(name).c_str()));
	}
	if (method == "scripts.remove") {
		if (!privileged)
			return fail("This script is not allowed to delete script files");
		std::string name;
		if (!argString(args, "name", &name, true))
			return fail("scripts.remove requires name");
		std::string err;
		if (!scriptrepo::remove(name, &err))
			return fail(err);
		return succeed(json_boolean(true));
	}
	if (method == "scripts.rename") {
		if (!privileged)
			return fail("This script is not allowed to rename script files");
		std::string oldName, newName;
		if (!argString(args, "old", &oldName, true) || !argString(args, "name", &newName, true))
			return fail("scripts.rename requires old and name");
		std::string err;
		if (!scriptrepo::rename(oldName, newName, &err))
			return fail(err);
		return succeed(json_string(scriptrepo::normalizeName(newName).c_str()));
	}
	if (method == "scripts.copyExample") {
		if (!privileged)
			return fail("This script is not allowed to copy examples");
		std::string name;
		if (!argString(args, "name", &name, true))
			return fail("scripts.copyExample requires name");
		std::string err, created;
		if (!scriptrepo::copyExample(name, &created, &err))
			return fail(err);
		return succeed(json_string(created.c_str()));
	}
	if (method == "scripts.listAttached") {
		return succeed(attachedScriptsJson());
	}
	if (method == "scripts.attach") {
		if (!privileged)
			return fail("This script is not allowed to attach scripts");
		std::string name;
		if (!argString(args, "name", &name, true))
			return fail("scripts.attach requires name");
		bool builtin = getBool(args, "builtin", false);
		std::string source, err;
		if (!scriptrepo::read(name, &source, builtin, &err))
			return fail(err);
		bool autorun = getBool(args, "autorun", false);
		attachScript(scriptrepo::normalizeName(name), source, builtin, autorun);
		return succeed(json_boolean(true));
	}
	if (method == "scripts.detach") {
		if (!privileged)
			return fail("This script is not allowed to detach scripts");
		std::string name;
		if (!argString(args, "name", &name, true))
			return fail("scripts.detach requires name");
		bool ok = detachScript(name);
		if (!ok)
			ok = detachScript(scriptrepo::normalizeName(name));
		if (!ok)
			return fail("Attached script not found: " + name);
		return succeed(json_boolean(true));
	}
	if (method == "scripts.updateAttached") {
		if (!privileged)
			return fail("This script is not allowed to update attached scripts");
		std::string name;
		if (!argString(args, "name", &name, true) || name.empty())
			return fail("scripts.updateAttached requires name");
		ScriptAttachment* s = findAttachedScript(name);
		if (!s)
			s = findAttachedScript(scriptrepo::normalizeName(name));
		if (!s)
			return fail("Attached script not found: " + name);
		std::string runOut;
		json_t* enJ = args ? json_object_get(args, "enabled") : NULL;
		if (enJ && json_is_boolean(enJ)) {
			bool en = json_is_true(enJ);
			if (en && !s->enabled) {
				std::string runErr;
				bool ok = runScript(s->source, s->name, "script", false, &runOut, &runErr, 1500);
				if (!ok) {
					std::string msg = runErr.empty() ? "Attached script failed to enable" : runErr;
					if (!runOut.empty())
						msg += "\n" + runOut;
					return fail(msg);
				}
				s->enabled = true;
				s->tickErrorCount = 0;
				s->lastError.clear();
			}
			else if (!en) {
				s->enabled = false;
			}
		}
		json_t* auJ = args ? json_object_get(args, "autorun") : NULL;
		if (auJ && json_is_boolean(auJ))
			s->autorun = json_is_true(auJ);
		json_t* obj = attachmentSummaryJson(*s);
		json_object_set_new(obj, "output", json_stringn(runOut.data(), runOut.size()));
		return succeed(obj);
	}
	if (method == "presentation.get") {
		bool includeSource = true;
		bool includeDesign = true;
		if (args) {
			json_t* incSourceJ = json_object_get(args, "includeSource");
			if (incSourceJ && json_is_boolean(incSourceJ))
				includeSource = json_is_true(incSourceJ);
			json_t* incDesignJ = json_object_get(args, "includeDesign");
			if (incDesignJ && json_is_boolean(incDesignJ))
				includeDesign = json_is_true(incDesignJ);
		}
		json_t* obj = presentationToJson(internal->presentation, includeSource, includeDesign);
		bool has = !internal->presentation.panelSource.empty();
		bool built = internal->panels && internal->panels->hasPanel(0);
		json_object_set_new(obj, "has", json_boolean(has));
		json_object_set_new(obj, "built", json_boolean(built));
		if (internal->panels) {
			std::string perr = internal->panels->panelError(0);
			if (!perr.empty())
				json_object_set_new(obj, "error", json_string(perr.c_str()));
			if (panel::Panel* p = internal->panels->panel(0)) {
				json_object_set_new(obj, "width", json_real(p->presentationWidth));
				json_object_set_new(obj, "height", json_real(p->presentationHeight));
			}
		}
		std::string activeView;
		json_t* viewsJ = panelViewsJson(internal->panels, 0, &internal->presentation, &activeView);
		json_object_set_new(obj, "activeView", json_string(activeView.c_str()));
		json_object_set_new(obj, "views", viewsJ);
		json_object_set_new(obj, "viewCount", json_integer(json_array_size(viewsJ)));
		json_object_set_new(obj, "active", json_boolean(presentationIsActive()));
		return succeed(obj);
	}
	if (method == "presentation.set") {
		std::string name, script, source;
		bool hasName = argString(args, "name", &name, false);
		bool hasSource = args && json_object_get(args, "source") && json_is_string(json_object_get(args, "source"));
		bool hasScript = argString(args, "script", &script, false) && !script.empty();
		if (hasSource) {
			source = getString(args, "source", "");
		}
		else if (hasScript) {
			std::string rerr;
			if (!scriptrepo::read(script, &source, false, &rerr)) {
				std::string rerr2;
				if (!scriptrepo::read(script, &source, true, &rerr2))
					return fail("Cannot read presentation script: " + rerr2);
				if (!hasName)
					name = scriptrepo::normalizeName(script);
			}
			else if (!hasName) {
				name = scriptrepo::normalizeName(script);
			}
		}
		else {
			return fail("presentation.set requires source or script");
		}
		if (source.empty())
			return fail("Presentation script source is empty");
		if (source.size() > 256u * 1024u)
			return fail("Presentation script source is too large (limit 256 KB)");
		if (!hasName || name.empty())
			name = internal->presentation.panelName.empty() ? "presentation.as" : internal->presentation.panelName;
		if (name.size() > 256)
			name = name.substr(0, 256);
		bool sourceChanged = internal->presentation.panelSource != source;
		bool nameChanged = internal->presentation.panelName != name;
		if (!sourceChanged && !nameChanged)
			return succeed(json_boolean(true));
		PanelFields before = capturePanelFields(internal->presentation);
		if (sourceChanged) {
			internal->presentation.panelSource = source;
			internal->presentation.panelDesign.clear();
			internal->presentation.panelValues.clear();
		}
		internal->presentation.panelName = name;
		PanelFields after = capturePanelFields(internal->presentation);
		if (internal->panels && sourceChanged)
			internal->panels->reloadPanel(0);
		pushPanelFieldsAction(this, true, 0, before, after, "set presentation");
		return succeed(json_boolean(true));
	}
	if (method == "presentation.clear") {
		bool dPres = false;
		int64_t dId = 0;
		if (panelDesignerGetTarget(&dPres, &dId) && dPres)
			panelDesignerClose();
		if (!internal->presentation.panelSource.empty() || !internal->presentation.panelValues.empty()) {
			PanelFields before = capturePanelFields(internal->presentation);
			internal->presentation = subpatch::Info();
			internal->presentation.id = 0;
			if (internal->panels)
				internal->panels->reloadPanel(0);
			PanelFields after = capturePanelFields(internal->presentation);
			pushPanelFieldsAction(this, true, 0, before, after, "clear presentation");
		}
		presentationSetActive(false);
		return succeed(json_boolean(true));
	}
	if (method == "presentation.setValue") {
		std::string name;
		if (!argString(args, "name", &name, true) || name.empty() || name.size() > 128)
			return fail("presentation.setValue requires a valid name");
		double value = 0.0;
		if (!argNumber(args, "value", &value, true) || !std::isfinite(value))
			return fail("presentation.setValue requires a finite value");
		if (!internal->panels || !internal->panels->setExternalValue(0, name, value))
			return fail("Cannot set presentation value");
		return succeed(json_boolean(true));
	}
	if (method == "presentation.getValue") {
		std::string name;
		if (!argString(args, "name", &name, true) || name.empty() || name.size() > 128)
			return fail("presentation.getValue requires a valid name");
		double value = 0.0;
		if (!internal->panels || !internal->panels->getExternalValue(0, name, &value))
			return fail("Presentation value not found: " + name);
		return succeed(json_real(value));
	}
	if (method == "presentation.setActive") {
		bool active = false;
		if (!argBool(args, "active", &active))
			return fail("presentation.setActive requires active");
		if (!APP || !APP->scene)
			return fail("Presentation view unavailable");
		presentationSetActive(active);
		return succeed(json_boolean(presentationIsActive()));
	}
	if (method == "presentation.setOpenOnLoad") {
		bool openOnLoad = false;
		if (!argBool(args, "openOnLoad", &openOnLoad) && !argBool(args, "enabled", &openOnLoad))
			return fail("presentation.setOpenOnLoad requires openOnLoad boolean");
		setPresentationOpenOnLoad(openOnLoad);
		return succeed(json_boolean(internal->presentation.openOnLoad));
	}
	if (method == "presentation.reload") {
		if (internal->panels)
			internal->panels->reloadPanel(0);
		return succeed(json_boolean(true));
	}
	if (method == "panels.setView") {
		bool presentation = true;
		int64_t id = 0;
		if (args && json_object_get(args, "target")) {
			std::string target = getString(args, "target", "presentation");
			presentation = (target != "panel");
		}
		id = getInt(args, "subpatchId", getInt(args, "id", 0));
		if (presentation)
			id = 0;
		std::string viewName;
		if (!argString(args, "name", &viewName, true) && !argString(args, "view", &viewName, true))
			return fail("panels.setView requires view");
		if (!presentation && !sm.subpatches.count(id))
			return fail(string::f("Subpatch %lld not found", (long long) id));
		if (!internal->panels || !internal->panels->setView(presentation ? 0 : id, viewName))
			return fail("Panel view not found: " + viewName);
		return succeed(json_boolean(true));
	}
	if (method == "presentation.setView") {
		std::string viewName;
		if (!argString(args, "name", &viewName, true) && !argString(args, "view", &viewName, true))
			return fail("presentation.setView requires view");
		if (!internal->panels || !internal->panels->setView(0, viewName))
			return fail("Presentation view not found: " + viewName);
		return succeed(json_boolean(true));
	}
	if (method == "panels.views") {
		bool presentation = true;
		if (args && json_object_get(args, "target")) {
			std::string target = getString(args, "target", "presentation");
			presentation = target != "panel";
		}
		int64_t id = getInt(args, "subpatchId", getInt(args, "id", 0));
		if (presentation)
			id = 0;
		subpatch::Info* info = &internal->presentation;
		if (!presentation) {
			auto it = sm.subpatches.find(id);
			if (id <= 0 || it == sm.subpatches.end())
				return fail(string::f("Subpatch %lld not found", (long long) id));
			info = &it->second;
		}
		std::string activeView;
		json_t* viewsJ = panelViewsJson(internal->panels, presentation ? 0 : id, info, &activeView);
		json_t* obj = json_object();
		json_object_set_new(obj, "target", json_string(presentation ? "presentation" : "panel"));
		json_object_set_new(obj, "subpatchId", json_integer(presentation ? 0 : id));
		json_object_set_new(obj, "built", json_boolean(internal->panels && internal->panels->hasPanel(presentation ? 0 : id)));
		json_object_set_new(obj, "activeView", json_string(activeView.c_str()));
		json_object_set_new(obj, "views", viewsJ);
		json_object_set_new(obj, "viewCount", json_integer(json_array_size(viewsJ)));
		json_object_set_new(obj, "hasViews", json_boolean(json_array_size(viewsJ) > 0));
		return succeed(obj);
	}

	// WYSIWYG panel/presentation design model API
	auto designParseTarget = [&](json_t* a, bool* presentationOut, int64_t* idOut, subpatch::Info** infoOut) -> std::string {
		std::string target = a ? getString(a, "target", "") : "";
		bool presentation = !(target == "panel" || target == "subpatch" || target == "group");
		int64_t id = getInt(a, "subpatchId", getInt(a, "id", 0));
		if (presentation) {
			id = 0;
			if (presentationOut) *presentationOut = true;
			if (idOut) *idOut = 0;
			if (infoOut) *infoOut = &internal->presentation;
			return "";
		}
		if (id <= 0)
			return "Design target requires subpatchId";
		auto it = sm.subpatches.find(id);
		if (it == sm.subpatches.end())
			return string::f("Subpatch %lld not found", (long long) id);
		if (presentationOut) *presentationOut = false;
		if (idOut) *idOut = id;
		if (infoOut) *infoOut = &it->second;
		return "";
	};
	auto designBuildResult = [&](bool presentation, int64_t id, subpatch::Info* info, bool includeSource = true,
	                             json_t* designOverride = NULL, int syncedOverride = -1) -> json_t* {
		json_t* obj = json_object();
		json_object_set_new(obj, "target", json_string(presentation ? "presentation" : "panel"));
		json_object_set_new(obj, "subpatchId", json_integer(id));
		json_object_set_new(obj, "hasDesign", json_boolean(!info->panelDesign.empty()));
		json_t* designJ = designOverride;
		bool ownsDesign = false;
		if (!designJ && !info->panelDesign.empty()) {
			json_error_t jerr;
			designJ = json_loads(info->panelDesign.c_str(), 0, &jerr);
			ownsDesign = true;
		}
		bool synced = false;
		if (syncedOverride >= 0)
			synced = syncedOverride != 0;
		else if (designJ && json_is_object(designJ)) {
			std::string generated = paneldesign::generateScript(designJ, presentation);
			synced = generated == info->panelSource;
		}
		json_object_set_new(obj, "design", designJ ? json_incref(designJ) : json_null());
		if (includeSource)
			json_object_set_new(obj, "source", json_stringn(info->panelSource.data(), info->panelSource.size()));
		json_object_set_new(obj, "name", json_string(info->panelName.c_str()));
		json_object_set_new(obj, "hp", json_integer(info->panelHp));
		json_object_set_new(obj, "synced", json_boolean(synced));
		bool built = internal->panels && internal->panels->hasPanel(presentation ? 0 : id);
		json_object_set_new(obj, "built", json_boolean(built));
		json_object_set_new(obj, "designerActive", json_boolean(panelDesignerIsActive()));
		if (internal->panels) {
			if (panel::Panel* p = internal->panels->panel(presentation ? 0 : id))
				json_object_set_new(obj, "activeView", json_string(p->activeView.c_str()));
		}
		if (internal->panels) {
			std::string perr = internal->panels->panelError(presentation ? 0 : id);
			if (!perr.empty())
				json_object_set_new(obj, "error", json_string(perr.c_str()));
		}
		if (ownsDesign && designJ)
			json_decref(designJ);
		return obj;
	};
	auto designApply = [&](bool presentation, int64_t id, subpatch::Info* info, json_t* design, const std::string& name,
	                       std::string* errOut) -> bool {
		int hpFallback = presentation ? 12 : info->panelHp;
		if (!paneldesign::validate(design, presentation, hpFallback, errOut))
			return false;
		int hp = hpFallback;
		if (!presentation) {
			double hpVal = getNumber(design, "hp", (double) (info->panelHp > 0 ? info->panelHp : 12));
			hp = (int) std::lround(math::clamp((float) hpVal, 1.f, 128.f));
			json_object_set_new(design, "hp", json_integer(hp));
		}
		std::string source = paneldesign::generateScript(design, presentation);
		if (source.empty()) {
			if (errOut) *errOut = "Could not generate panel script";
			return false;
		}
		std::string designStr = paneldesign::serialize(design);
		PanelFields before = capturePanelFields(*info);
		if (presentation) {
			if (name.size() > 256)
				info->panelName = name.substr(0, 256);
			else if (!name.empty())
				info->panelName = name;
			else if (info->panelName.empty())
				info->panelName = "presentation.as";
		}
		else {
			info->panelHp = hp;
			if (info->panelName.empty())
				info->panelName = "panel.as";
			if (!name.empty() && name.size() <= 256)
				info->panelName = name;
		}
		info->panelSource = source;
		info->panelDesign = designStr;
		PanelFields after = capturePanelFields(*info);
		if (panelFieldsEqual(before, after))
			return true;
		if (!presentation)
			subpatch::touch(sm);
		if (internal->panels && (before.source != after.source || before.hp != after.hp))
			internal->panels->reloadPanel(presentation ? 0 : id);
		pushPanelFieldsAction(this, presentation, id, before, after,
			presentation ? "update presentation design" : "update panel design");
		return true;
	};
	if (method == "design.get") {
		bool presentation = true;
		int64_t id = 0;
		subpatch::Info* info = NULL;
		std::string serr = designParseTarget(args, &presentation, &id, &info);
		if (!serr.empty())
			return fail(serr);
		return succeed(designBuildResult(presentation, id, info));
	}
	if (method == "design.create") {
		bool presentation = true;
		int64_t id = 0;
		subpatch::Info* info = NULL;
		std::string serr = designParseTarget(args, &presentation, &id, &info);
		if (!serr.empty())
			return fail(serr);
		double cw = 1024.0, ch = 720.0;
		if (presentation && APP && APP->scene) {
			cw = std::max(160.0, (double) APP->scene->box.size.x);
			ch = std::max(120.0, (double) APP->scene->box.size.y);
		}
		int hp = presentation ? 12 : (info->panelHp > 0 ? info->panelHp : 12);
		json_t* design = paneldesign::createDefault(presentation, hp, cw, ch);
		std::string name = args ? getString(args, "name", "") : "";
		std::string aerr;
		bool ok = designApply(presentation, id, info, design, name, &aerr);
		if (!ok) {
			json_decref(design);
			return fail(aerr);
		}
		json_t* result = designBuildResult(presentation, id, info, false, design, 1);
		json_decref(design);
		return succeed(result);
	}
	if (method == "design.set") {
		bool presentation = true;
		int64_t id = 0;
		subpatch::Info* info = NULL;
		std::string serr = designParseTarget(args, &presentation, &id, &info);
		if (!serr.empty())
			return fail(serr);
		json_t* designArg = args ? json_object_get(args, "design") : NULL;
		if (!designArg && args)
			designArg = json_object_get(args, "layout");
		json_t* design = NULL;
		if (designArg && json_is_string(designArg)) {
			json_error_t jerr;
			design = json_loads(json_string_value(designArg), 0, &jerr);
			if (!design)
				return fail(std::string("Invalid design JSON: ") + jerr.text);
		}
		else if (designArg && json_is_object(designArg)) {
			design = shallowCopyObject(designArg);
			if (!design)
				return fail("Could not copy design object");
		}
		else {
			return fail("design.set requires design object or JSON string");
		}
		// Default presentation canvas fields when omitted.
		if (presentation) {
			if (!json_object_get(design, "canvasWidth"))
				json_object_set_new(design, "canvasWidth", json_real(1024.0));
			if (!json_object_get(design, "canvasHeight"))
				json_object_set_new(design, "canvasHeight", json_real(720.0));
		}
		std::string name = args ? getString(args, "name", "") : "";
		std::string aerr;
		bool ok = designApply(presentation, id, info, design, name, &aerr);
		if (!ok) {
			json_decref(design);
			return fail(aerr);
		}
		json_t* result = designBuildResult(presentation, id, info, false, design, 1);
		json_decref(design);
		return succeed(result);
	}
	if (method == "design.op") {
		bool presentation = true;
		int64_t id = 0;
		subpatch::Info* info = NULL;
		std::string serr = designParseTarget(args, &presentation, &id, &info);
		if (!serr.empty())
			return fail(serr);
		std::string op;
		if (!argString(args, "op", &op, true) || op.empty())
			return fail("design.op requires op");
		json_t* opArgs = args ? json_object_get(args, "args") : NULL;
		json_t* emptyOpArgs = NULL;
		if (!opArgs || !json_is_object(opArgs)) {
			emptyOpArgs = json_object();
			opArgs = emptyOpArgs;
		}
		json_t* design = NULL;
		if (!info->panelDesign.empty()) {
			json_error_t jerr;
			design = json_loads(info->panelDesign.c_str(), 0, &jerr);
		}
		if (!design || !json_is_object(design)) {
			// Create an empty design on first component/macro/view operation.
			int hp = presentation ? 12 : (info->panelHp > 0 ? info->panelHp : 12);
			double cw = 1024.0, ch = 720.0;
			if (presentation && APP && APP->scene) {
				cw = std::max(160.0, (double) APP->scene->box.size.x);
				ch = std::max(120.0, (double) APP->scene->box.size.y);
			}
			design = paneldesign::createDefault(presentation, hp, cw, ch);
		}
		json_t* opRes = NULL;
		std::string oerr;
		bool okOp = paneldesign::applyOperation(design, presentation, info->panelHp > 0 ? info->panelHp : 12, op, opArgs, &opRes, &oerr);
		if (emptyOpArgs)
			json_decref(emptyOpArgs);
		if (!okOp) {
			json_decref(design);
			if (opRes) json_decref(opRes);
			return fail(oerr);
		}
		std::string aerr;
		bool ok = designApply(presentation, id, info, design, getString(args, "name", ""), &aerr);
		if (!ok) {
			json_decref(design);
			if (opRes) json_decref(opRes);
			return fail(aerr);
		}
		json_t* result = designBuildResult(presentation, id, info, false, design, 1);
		if (opRes)
			json_object_set_new(result, "result", opRes);
		json_decref(design);
		return succeed(result);
	}
	if (method == "designer.open") {
		bool presentation = true;
		int64_t id = 0;
		std::string target = args ? getString(args, "target", "") : "";
		if (target == "panel" || target == "subpatch" || target == "group") {
			presentation = false;
			id = getInt(args, "subpatchId", getInt(args, "id", 0));
			if (id <= 0 || !sm.subpatches.count(id))
				return fail(string::f("Subpatch %lld not found", (long long) id));
		}
		panelDesignerOpen(presentation, id);
		bool active = panelDesignerIsActive();
		bool scriptEditor = false;
		if (!active) {
			// Script-authored panels with no design open in the script editor instead.
			std::string source, design;
			if (presentation) {
				source = internal->presentation.panelSource;
				design = internal->presentation.panelDesign;
			}
			else {
				auto it = sm.subpatches.find(id);
				if (it != sm.subpatches.end()) {
					source = it->second.panelSource;
					design = it->second.panelDesign;
				}
			}
			scriptEditor = !source.empty() && design.empty();
		}
		json_t* obj = json_object();
		json_object_set_new(obj, "active", json_boolean(active));
		json_object_set_new(obj, "scriptEditor", json_boolean(scriptEditor));
		json_object_set_new(obj, "target", json_string(presentation ? "presentation" : "panel"));
		json_object_set_new(obj, "subpatchId", json_integer(presentation ? 0 : id));
		return succeed(obj);
	}
	if (method == "designer.close") {
		panelDesignerClose();
		return succeed(json_boolean(true));
	}
	if (method == "designer.get") {
		json_t* obj = json_object();
		bool presentation = true;
		int64_t id = 0;
		bool active = panelDesignerGetTarget(&presentation, &id);
		json_object_set_new(obj, "active", json_boolean(active));
		if (active) {
			json_object_set_new(obj, "target", json_string(presentation ? "presentation" : "panel"));
			json_object_set_new(obj, "subpatchId", json_integer(id));
		}
		return succeed(obj);
	}
	return fail("Unknown script API method: " + method);
}


} // namespace doc
} // namespace app
} // namespace rack
