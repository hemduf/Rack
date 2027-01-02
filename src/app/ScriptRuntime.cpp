#include <app/ScriptRuntime.hpp>
#include <app/Document.hpp>
#include <app/AudioAnalysis.hpp>
#include <app/PanelRuntime.hpp>
#include <app/Scene.hpp>
#include <app/RackWidget.hpp>
#include <app/ModuleWidget.hpp>
#include <app/CableWidget.hpp>
#include <app/Subpatch.hpp>
#include <app/NodalView.hpp>
#include <context.hpp>
#include <color.hpp>
#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <engine/ParamQuantity.hpp>
#include <engine/Port.hpp>
#include <engine/PortInfo.hpp>
#include <engine/Cable.hpp>
#include <history.hpp>
#include <math.hpp>
#include <plugin/Model.hpp>
#include <plugin/Plugin.hpp>
#include <string.hpp>
#include <system.hpp>

#include <angelscript.h>
#include <scriptstdstring/scriptstdstring.h>
#include <scriptarray/scriptarray.h>
#include <scriptdictionary/scriptdictionary.h>
#include <scriptmath/scriptmath.h>
#include <scriptbuilder/scriptbuilder.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <deque>
#include <time.h>
#include <new>
#include <set>
#include <string>
#include <vector>


namespace rack {
namespace app {
namespace doc {


static void adjustWrappedDiagnostics(std::string& text);
static bool quietDocCall(const std::string& method, json_t* args);


////////////////////
// JSON helpers
////////////////////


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


////////////////////
// Per-runtime state
////////////////////


struct ScriptRack {};
struct Scripts {};

struct ScriptAudioFacade {
	int dummy = 0;
};

struct ScriptAudioSource {
	std::string name;
};

struct ScriptAudioSnapshot {
	std::atomic<int> refs {1};
	AudioSnapshotPtr snapshot;

	explicit ScriptAudioSnapshot(AudioSnapshotPtr snap) : snapshot(std::move(snap)) {}
};

static void ScriptAudioSnapshotAddRef(ScriptAudioSnapshot* self) {
	if (self)
		self->refs.fetch_add(1, std::memory_order_relaxed);
}

static void ScriptAudioSnapshotRelease(ScriptAudioSnapshot* self) {
	if (self && self->refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
		delete self;
}

struct ModuleCacheEntry {
	uint64_t hash = 0;
	bool wrapped = false;
	std::string moduleName;
	int64_t lastUsed = 0;
};

struct DebugState {
	bool active = false;
	bool paused = false;
	bool privileged = false;
	Document* document = NULL;
	asIScriptContext* ctx = NULL;
	std::string moduleName;
	std::string filename;
	std::set<int> breakpoints;
	bool stepMode = false;
	bool stepAny = false;
	int stepDepth = 0;
	int64_t deadlineMs = 0;
	int64_t remainingBudgetMs = 15000;
	int64_t runStartMs = 0;
	bool timedOut = false;
	int currentLine = 0;
	int skipBreakLine = 0;
	int skipStepLine = 0;
	size_t logBytes = 0;
	bool logTruncated = false;
	std::string output;
	std::string error;
};


static void debugReleaseContext(DebugState& dbg) {
	if (dbg.ctx) {
		dbg.ctx->Release();
		dbg.ctx = NULL;
	}
	dbg.active = false;
	dbg.paused = false;
}


static void debugCleanup(DebugState& dbg);


struct MemoryTracker {
	std::atomic<size_t> allocated {0};
	std::atomic<size_t> peak {0};
	std::atomic<size_t> failures {0};
};


struct RuntimeState {
	MemoryTracker memory;
	asIScriptEngine* engine = NULL;
	CScriptDictionary* state = NULL;
	CScriptDictionary* stateHandle = NULL;
	ScriptRack rack;
	ScriptRack* rackHandle = NULL;
	ScriptAudioFacade audio;
	Scripts scripts;
	Scripts* scriptsHandle = NULL;
	int callCount = 0;
	size_t logBytes = 0;
	bool logTruncated = false;
	int64_t deadlineMs = 0;
	bool timedOut = false;
	bool suspended = false;
	std::string messages;
	json_t* apiManifestJ = NULL;
	std::map<std::string, ModuleCacheEntry> moduleCache;
	int64_t moduleUseCounter = 0;
	int64_t consoleCounter = 0;
	bool privileged = true;
	std::string* output = NULL;
	Document* document = NULL;
	panel::Panel* panelHandle = NULL;
	panel::Canvas* canvasHandle = NULL;
	int boolTypeId = -1;
	int lineCounter = 0;
	bool timeoutGraceUsed = false;
	int panelCallbackDepth = 0;
	struct CachedPanelFn {
		asIScriptFunction* fn = NULL;
		bool boolRet = false;
		uint64_t generation = 0;
		std::string name;
		std::string sig;
	};
	struct PanelModuleState {
		asIScriptModule* module = NULL;
		uint64_t generation = 0;
		std::unordered_map<uint64_t, CachedPanelFn> fns;
	};
	std::unordered_map<std::string, PanelModuleState> panelModules;
	std::string panelModuleLastName;
	asIScriptModule* panelModuleLast = NULL;
	uint64_t panelGenerationCounter = 0;
	std::deque<asIScriptContext*> freeContexts;
};

static thread_local RuntimeState* gRt = NULL;


/** RAII guard keeping the thread-local active runtime balanced on every
return and exception path. */
struct RuntimeGuard {
	RuntimeState* previous;

	explicit RuntimeGuard(RuntimeState* state) : previous(gRt) {
		gRt = state;
	}

	~RuntimeGuard() {
		gRt = previous;
	}

	RuntimeGuard(const RuntimeGuard&) = delete;
	RuntimeGuard& operator=(const RuntimeGuard&) = delete;
};

#define gEngine (gRt->engine)
#define gState (gRt->state)
#define gCallCount (gRt->callCount)
#define gLogBytes (gRt->logBytes)
#define gLogTruncated (gRt->logTruncated)
#define gDeadlineMs (gRt->deadlineMs)
#define gTimedOut (gRt->timedOut)
#define gSuspended (gRt->suspended)
#define gMessages (gRt->messages)
#define gApiManifestJ (gRt->apiManifestJ)
#define gModuleCache (gRt->moduleCache)
#define gModuleUseCounter (gRt->moduleUseCounter)
#define gConsoleCounter (gRt->consoleCounter)


////////////////////
// Memory budget (per ScriptRuntime, thread-safe accounting)
////////////////////


static const size_t kMemoryLimitBytes = 64u * 1024u * 1024u;
static const uint64_t kMemMagic = 0x41534D454D4F5259ull;
static const size_t kMemHeaderSize = 32;

struct MemHeader {
	uint64_t size;
	uint64_t magic;
	MemoryTracker* owner;
};

static void updateMemoryPeak(MemoryTracker* tracker, size_t value) {
	if (!tracker)
		return;
	size_t peak = tracker->peak.load(std::memory_order_relaxed);
	while (value > peak && !tracker->peak.compare_exchange_weak(peak, value, std::memory_order_relaxed)) {
	}
}

static void* trackedAlloc(size_t size) {
	// Per-runtime accounting: allocations made while a runtime is active are
	// charged to that runtime and limited by its 64 MB budget. Allocations made
	// outside a runtime (e.g. engine-wide bootstrap allocations) are tracked
	// with a null owner and never mixed into another instance's budget.
	MemoryTracker* tracker = gRt ? &gRt->memory : NULL;
	size_t current = 0;
	if (tracker) {
		if (size > kMemoryLimitBytes) {
			tracker->failures.fetch_add(1, std::memory_order_relaxed);
			return NULL;
		}
		current = tracker->allocated.load(std::memory_order_relaxed);
		for (;;) {
			if (current > kMemoryLimitBytes - size) {
				tracker->failures.fetch_add(1, std::memory_order_relaxed);
				return NULL;
			}
			if (tracker->allocated.compare_exchange_weak(current, current + size, std::memory_order_acq_rel, std::memory_order_relaxed))
				break;
		}
	}
	uint8_t* raw = (uint8_t*) std::malloc(size + kMemHeaderSize);
	if (!raw) {
		if (tracker) {
			tracker->allocated.fetch_sub(size, std::memory_order_acq_rel);
			tracker->failures.fetch_add(1, std::memory_order_relaxed);
		}
		return NULL;
	}
	MemHeader* header = (MemHeader*) raw;
	header->size = (uint64_t) size;
	header->magic = kMemMagic;
	header->owner = tracker;
	if (tracker)
		updateMemoryPeak(tracker, current + size);
	return raw + kMemHeaderSize;
}

static void trackedFree(void* ptr) {
	if (!ptr)
		return;
	uint8_t* raw = (uint8_t*) ptr - kMemHeaderSize;
	MemHeader* header = (MemHeader*) raw;
	if (header->magic != kMemMagic)
		return;
	MemoryTracker* tracker = header->owner;
	size_t size = (size_t) header->size;
	header->magic = 0;
	std::free(raw);
	if (!tracker)
		return;
	for (;;) {
		size_t current = tracker->allocated.load(std::memory_order_relaxed);
		size_t next = current >= size ? current - size : 0;
		if (tracker->allocated.compare_exchange_weak(current, next, std::memory_order_acq_rel, std::memory_order_relaxed))
			break;
	}
}


static int64_t nowMs() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count();
}


static const int kCallLimit = 20000;
static const size_t kLogLimit = 256u * 1024u;
static const size_t kMaxScriptSourceBytes = 1024u * 1024u;


static void writeLog(const std::string& text, bool newline = true) {
	if (!gRt || !gRt->output)
		return;
	std::string& out = *gRt->output;
	if (gRt->logBytes >= kLogLimit) {
		if (!gRt->logTruncated) {
			gRt->logTruncated = true;
			out += "\n[output truncated]\n";
		}
		return;
	}
	std::string s = text;
	if (newline)
		s += "\n";
	size_t remaining = kLogLimit - gRt->logBytes;
	if (s.size() > remaining) {
		s.resize(remaining);
		gRt->logTruncated = true;
	}
	gRt->logBytes += s.size();
	out += s;
}


static void raiseScriptError(const std::string& msg) {
	asIScriptContext* ctx = asGetActiveContext();
	if (ctx)
		ctx->SetException(msg.c_str(), false);
}


static json_t* rpcCall(const std::string& method, json_t* args) {
	if (++gCallCount > kCallLimit) {
		raiseScriptError("Too many API calls in one script (limit " + std::to_string(kCallLimit) + ")");
		return NULL;
	}
	if (!gRt || !gRt->document) {
		raiseScriptError("No document");
		return NULL;
	}
	json_t* emptyArgs = NULL;
	if (!args) {
		emptyArgs = json_object();
		args = emptyArgs;
	}
	json_t* resultJ = NULL;
	std::string err;
	bool ok = gRt->document->dispatchCall(method, args, gRt->privileged, &resultJ, &err);
	if (emptyArgs)
		json_decref(emptyArgs);
	if (!ok) {
		raiseScriptError(err.empty() ? "Document call failed" : err);
		if (resultJ)
			json_decref(resultJ);
		return NULL;
	}
	return resultJ ? resultJ : json_null();
}


////////////////////
// Script value types
////////////////////


struct ScriptModel {
	std::string plugin;
	std::string brand;
	std::string slug;
	std::string name;
	std::string fullName;
	std::string description;
	std::string tags;
	bool hidden = false;
};

struct ScriptCable {
	int64_t id = -1;
};

struct ScriptSubpatch {
	int64_t id = -1;
};

struct ScriptVirtualPort {
	int64_t id = -1;
};

struct ScriptInfo {
	std::string name;
	std::string description;
	std::string tags;
	bool builtin = false;
	bool autorun = false;
	bool enabled = false;
	bool favorite = false;
	bool inPatch = false;
	bool patchEnabled = false;
	bool patchAutorun = false;
	bool sourceDiffers = false;
	bool hasOnTick = false;
	int tickErrorCount = 0;
	std::string lastError;
	double modified = 0.0;
};


template <class T>
static void ValueConstruct(void* mem) {
	new (mem) T();
}

template <class T>
static void ValueCopyConstruct(const T& other, void* mem) {
	new (mem) T(other);
}

template <class T>
static void ValueDestruct(T* obj) {
	obj->~T();
}

template <class T>
static T& ValueAssign(const T& other, T* self) {
	*self = other;
	return *self;
}


static void checkReg(int r, const char* what) {
	if (r < 0) {
		std::fprintf(stderr, "rack-script-host: registration failed (%s): %d\n", what, r);
		std::exit(2);
	}
}


template <class T>
static void registerValueType(const char* name) {
	int r = gEngine->RegisterObjectType(name, sizeof(T), asOBJ_VALUE | asGetTypeTraits<T>());
	checkReg(r, name);
	r = gEngine->RegisterObjectBehaviour(name, asBEHAVE_CONSTRUCT, "void f()", asFUNCTION(ValueConstruct<T>), asCALL_CDECL_OBJLAST);
	checkReg(r, name);
	std::string copyDecl = std::string("void f(const ") + name + " &in)";
	r = gEngine->RegisterObjectBehaviour(name, asBEHAVE_CONSTRUCT, copyDecl.c_str(), asFUNCTION(ValueCopyConstruct<T>), asCALL_CDECL_OBJLAST);
	checkReg(r, name);
	r = gEngine->RegisterObjectBehaviour(name, asBEHAVE_DESTRUCT, "void f()", asFUNCTION(ValueDestruct<T>), asCALL_CDECL_OBJLAST);
	checkReg(r, name);
	std::string assignDecl = std::string(name) + " &opAssign(const " + name + " &in)";
	r = gEngine->RegisterObjectMethod(name, assignDecl.c_str(), asFUNCTION(ValueAssign<T>), asCALL_CDECL_OBJLAST);
	checkReg(r, name);
}


static CScriptArray* newArrayOfCount(const char* elementTypeDecl, asUINT count) {
	std::string arrayDecl = std::string("array<") + elementTypeDecl + ">";
	asITypeInfo* ti = gEngine->GetTypeInfoByDecl(arrayDecl.c_str());
	if (!ti) {
		std::fprintf(stderr, "rack-script-host: missing array type %s\n", arrayDecl.c_str());
		return NULL;
	}
	return CScriptArray::Create(ti, count);
}


#if defined(__GNUC__) || defined(__clang__)
#define SCRIPT_UNUSED_FN __attribute__((unused))
#else
#define SCRIPT_UNUSED_FN
#endif


static void SCRIPT_UNUSED_FN arraySetString(CScriptArray* arr, asUINT idx, const std::string& s) {
	if (!arr)
		return;
	arr->SetValue(idx, (void*) &s);
}


template <class T>
static void arraySetValue(CScriptArray* arr, asUINT idx, const T& value) {
	if (!arr)
		return;
	T copy = value;
	arr->SetValue(idx, (void*) &copy);
}


static std::string rootStringValue(json_t* v) {
	if (!v || !json_is_string(v))
		return "";
	return std::string(json_string_value(v), json_string_length(v));
}


static CScriptArray* stringArrayFromJson(json_t* arrJ) {
	asUINT count = (arrJ && json_is_array(arrJ)) ? (asUINT) json_array_size(arrJ) : 0;
	CScriptArray* arr = newArrayOfCount("string", count);
	if (!arr)
		return NULL;
	for (asUINT i = 0; i < count; i++) {
		json_t* v = json_array_get(arrJ, i);
		arraySetString(arr, i, rootStringValue(v));
	}
	return arr;
}


////////////////////
// Direct C++ facade helpers
////////////////////


static Context* currentContext() {
	return contextGet();
}


static RackWidget* currentRackWidget() {
	Context* ctx = currentContext();
	if (!ctx || !ctx->scene)
		return NULL;
	return ctx->scene->rack;
}


static subpatch::Manager* currentSubpatchManager() {
	Context* ctx = currentContext();
	if (!ctx || !ctx->engine)
		return NULL;
	return &subpatch::get(ctx->engine);
}


static engine::Module* findModuleDirect(int64_t id) {
	if (id < 0)
		return NULL;
	Context* ctx = currentContext();
	if (!ctx || !ctx->engine)
		return NULL;
	engine::Module* m = ctx->engine->getModule(id);
	if (m)
		return m;
	// Fallback for transitional states where the engine lookup is unavailable.
	if (ctx->scene && ctx->scene->rack) {
		ModuleWidget* mw = ctx->scene->rack->getModule(id);
		if (mw && mw->module)
			return mw->module;
	}
	return NULL;
}


static ModuleWidget* findModuleWidgetDirect(int64_t id) {
	if (id < 0)
		return NULL;
	RackWidget* rack = currentRackWidget();
	if (!rack)
		return NULL;
	return rack->getModule(id);
}


static engine::ParamQuantity* findModuleParamDirect(int64_t moduleId, int paramId) {
	engine::Module* m = findModuleDirect(moduleId);
	if (!m || paramId < 0 || paramId >= (int) m->paramQuantities.size())
		return NULL;
	return m->paramQuantities[paramId];
}


static engine::Port* findModulePortDirect(engine::Module* m, int portId, bool isInput) {
	if (!m || portId < 0)
		return NULL;
	if (isInput) {
		if (portId >= (int) m->inputs.size())
			return NULL;
		return &m->inputs[portId];
	}
	if (portId >= (int) m->outputs.size())
		return NULL;
	return &m->outputs[portId];
}


static engine::PortInfo* findModulePortInfoDirect(engine::Module* m, int portId, bool isInput) {
	if (!m || portId < 0)
		return NULL;
	std::vector<engine::PortInfo*>& infos = isInput ? m->inputInfos : m->outputInfos;
	if (portId >= (int) infos.size())
		return NULL;
	return infos[portId];
}


static void fillModuleMeta(ScriptModule& h, engine::Module* m) {
	if (!m)
		return;
	h.id = m->id;
	plugin::Model* model = m->model;
	h.plugin = (model && model->plugin) ? model->plugin->slug : "";
	h.brand = (model && model->plugin) ? model->plugin->getBrand() : "";
	h.slug = model ? model->slug : "";
	h.name = model ? model->name : "";
	h.fullName = model ? model->getFullName() : "";
	h.paramCount = (int) m->paramQuantities.size();
	h.inputCount = (int) m->inputs.size();
	h.outputCount = (int) m->outputs.size();
	h.metaValid = true;
}


static ScriptModule moduleFromEngine(engine::Module* m) {
	ScriptModule h;
	fillModuleMeta(h, m);
	return h;
}


static void ensureModuleMeta(const ScriptModule* self) {
	if (!self || self->metaValid || self->id < 0)
		return;
	engine::Module* m = findModuleDirect(self->id);
	if (!m)
		return;
	fillModuleMeta(*const_cast<ScriptModule*>(self), m);
}


static void fillParamMeta(ScriptParam& p, engine::ParamQuantity* pq) {
	if (!pq)
		return;
	p.name = pq->name;
	p.label = pq->getLabel();
	p.description = pq->getDescription();
	p.unit = pq->unit;
	p.minValue = pq->getMinValue();
	p.maxValue = pq->getMaxValue();
	p.defaultValue = pq->getDefaultValue();
	p.metaValid = true;
}


static ScriptParam paramFromPQ(int64_t moduleId, int paramId, engine::ParamQuantity* pq) {
	ScriptParam p;
	p.moduleId = moduleId;
	p.paramId = paramId;
	fillParamMeta(p, pq);
	return p;
}


static void ensureParamMeta(const ScriptParam* self) {
	if (!self || self->metaValid || self->moduleId < 0 || self->paramId < 0)
		return;
	engine::ParamQuantity* pq = findModuleParamDirect(self->moduleId, self->paramId);
	if (!pq)
		return;
	fillParamMeta(*const_cast<ScriptParam*>(self), pq);
}


static void fillPortMeta(ScriptPort& p, engine::Module* m, int portId, bool isInput) {
	if (!m)
		return;
	p.moduleId = m->id;
	p.portId = portId;
	p.isInput = isInput;
	engine::PortInfo* info = findModulePortInfoDirect(m, portId, isInput);
	p.name = info ? info->getName() : "";
	p.fullName = info ? info->getFullName() : "";
	p.metaValid = true;
}


static ScriptPort portFromInfo(engine::Module* m, int portId, bool isInput) {
	ScriptPort p;
	if (m)
		fillPortMeta(p, m, portId, isInput);
	else {
		p.portId = portId;
		p.isInput = isInput;
	}
	return p;
}


static void ensurePortMeta(const ScriptPort* self) {
	if (!self || self->metaValid || self->moduleId < 0 || self->portId < 0)
		return;
	engine::Module* m = findModuleDirect(self->moduleId);
	if (!m)
		return;
	fillPortMeta(*const_cast<ScriptPort*>(self), m, self->portId, self->isInput);
}


static bool equalsLowerAscii(const std::string& text, const std::string& lowerQuery) {
	if (text.size() != lowerQuery.size())
		return false;
	for (size_t i = 0; i < text.size(); i++) {
		if ((unsigned char) std::tolower((unsigned char) text[i]) != (unsigned char) lowerQuery[i])
			return false;
	}
	return true;
}


static bool containsLowerAscii(const std::string& text, const std::string& lowerQuery) {
	if (lowerQuery.empty())
		return true;
	if (text.size() < lowerQuery.size())
		return false;
	size_t limit = text.size() - lowerQuery.size();
	for (size_t i = 0; i <= limit; i++) {
		size_t j = 0;
		while (j < lowerQuery.size() && (unsigned char) std::tolower((unsigned char) text[i + j]) == (unsigned char) lowerQuery[j])
			j++;
		if (j == lowerQuery.size())
			return true;
	}
	return false;
}


static int resolveParamIdByName(engine::Module* m, const std::string& input) {
	if (!m)
		return -1;
	std::string query = string::lowercase(input);
	for (size_t i = 0; i < m->paramQuantities.size(); i++) {
		engine::ParamQuantity* pq = m->paramQuantities[i];
		if (!pq)
			continue;
		if (equalsLowerAscii(pq->name, query) || equalsLowerAscii(pq->getLabel(), query))
			return (int) i;
	}
	for (size_t i = 0; i < m->paramQuantities.size(); i++) {
		engine::ParamQuantity* pq = m->paramQuantities[i];
		if (pq && containsLowerAscii(pq->name, query))
			return (int) i;
	}
	return -1;
}


static int resolvePortIdByName(engine::Module* m, bool isInput, const std::string& input) {
	if (!m)
		return -1;
	std::string query = string::lowercase(input);
	std::vector<engine::PortInfo*>& infos = isInput ? m->inputInfos : m->outputInfos;
	for (size_t i = 0; i < infos.size(); i++) {
		if (!infos[i])
			continue;
		if (equalsLowerAscii(infos[i]->getName(), query) || equalsLowerAscii(infos[i]->getFullName(), query))
			return (int) i;
	}
	for (size_t i = 0; i < infos.size(); i++) {
		if (infos[i] && containsLowerAscii(infos[i]->getName(), query))
			return (int) i;
	}
	return -1;
}


static bool consumeApiCall() {
	if (++gCallCount > kCallLimit) {
		raiseScriptError("Too many API calls in one script (limit " + std::to_string(kCallLimit) + ")");
		return false;
	}
	return true;
}


static void applyParamValueDirect(engine::Module* m, int paramId, bool scaled, double valueOrScaled) {
	if (!m)
		return;
	if (paramId < 0 || paramId >= (int) m->paramQuantities.size()) {
		raiseScriptError("Parameter index " + std::to_string((long long) paramId) + " out of range");
		return;
	}
	engine::ParamQuantity* pq = m->paramQuantities[paramId];
	if (!pq) {
		raiseScriptError("Parameter has no ParamQuantity");
		return;
	}
	double value = 0.0;
	if (scaled)
		value = pq->fromScaled(math::clamp((float) valueOrScaled, 0.f, 1.f));
	else
		value = valueOrScaled;
	float newValue = (float) value;
	if (!std::isfinite(newValue)) {
		raiseScriptError("Parameter value is not finite");
		return;
	}
	newValue = math::clampSafe(newValue, pq->getMinValue(), pq->getMaxValue());
	if (pq->snapEnabled)
		newValue = std::round(newValue);
	float oldValue = pq->getValue();
	if (std::fabs(newValue - oldValue) < 1e-7f)
		return;
	Context* ctx = currentContext();
	if (!ctx || !ctx->engine)
		return;
	history::ParamChange* h = new history::ParamChange;
	h->moduleId = m->id;
	h->paramId = paramId;
	h->oldValue = oldValue;
	h->newValue = newValue;
	ctx->engine->setParamValue(m, paramId, newValue);
	if (ctx->history)
		ctx->history->push(h);
	else
		delete h;
}


static ScriptModule moduleFromJson(json_t* obj) {
	ScriptModule m;
	if (obj && json_is_object(obj)) {
		m.id = getInt(obj, "id", -1);
		m.plugin = getString(obj, "plugin", "");
		m.brand = getString(obj, "brand", "");
		m.slug = getString(obj, "slug", "");
		m.name = getString(obj, "name", "");
		m.fullName = getString(obj, "fullName", "");
		m.paramCount = (int) getInt(obj, "paramCount", 0);
		m.inputCount = (int) getInt(obj, "inputCount", 0);
		m.outputCount = (int) getInt(obj, "outputCount", 0);
		m.metaValid = true;
	}
	return m;
}


static ScriptModel modelFromJson(json_t* obj) {
	ScriptModel m;
	if (!obj || !json_is_object(obj))
		return m;
	m.plugin = getString(obj, "plugin", "");
	m.brand = getString(obj, "brand", "");
	m.slug = getString(obj, "slug", "");
	m.name = getString(obj, "name", "");
	m.fullName = getString(obj, "fullName", "");
	m.description = getString(obj, "description", "");
	m.hidden = getBool(obj, "hidden", false);
	json_t* tagsJ = json_object_get(obj, "tags");
	if (tagsJ && json_is_array(tagsJ)) {
		size_t i;
		json_t* t;
		json_array_foreach(tagsJ, i, t) {
			if (!json_is_string(t))
				continue;
			if (!m.tags.empty())
				m.tags += ", ";
			m.tags += json_string_value(t);
		}
	}
	return m;
}


static ScriptParam SCRIPT_UNUSED_FN paramFromJson(json_t* obj) {
	ScriptParam p;
	if (obj && json_is_object(obj)) {
		p.moduleId = getInt(obj, "moduleId", -1);
		p.paramId = (int) getInt(obj, "id", -1);
		p.name = getString(obj, "name", "");
		p.label = getString(obj, "label", "");
		p.description = getString(obj, "description", "");
		p.unit = getString(obj, "unit", "");
		p.minValue = getNumber(obj, "min", 0.0);
		p.maxValue = getNumber(obj, "max", 0.0);
		p.defaultValue = getNumber(obj, "default", 0.0);
		p.metaValid = true;
	}
	return p;
}


static ScriptPort SCRIPT_UNUSED_FN portFromJson(json_t* obj) {
	ScriptPort p;
	if (obj && json_is_object(obj)) {
		p.moduleId = getInt(obj, "moduleId", -1);
		p.portId = (int) getInt(obj, "portId", -1);
		p.isInput = getBool(obj, "isInput", true);
		p.name = getString(obj, "name", "");
		p.fullName = getString(obj, "fullName", "");
		p.metaValid = true;
	}
	return p;
}


static ScriptCable cableFromJson(json_t* obj) {
	ScriptCable c;
	if (obj && json_is_object(obj))
		c.id = getInt(obj, "id", -1);
	return c;
}


static ScriptSubpatch subpatchFromJson(json_t* obj) {
	ScriptSubpatch s;
	if (obj && json_is_object(obj))
		s.id = getInt(obj, "id", -1);
	return s;
}


static ScriptVirtualPort SCRIPT_UNUSED_FN vportFromJson(json_t* obj) {
	ScriptVirtualPort v;
	if (obj && json_is_object(obj))
		v.id = getInt(obj, "id", -1);
	return v;
}


static ScriptInfo infoFromJson(json_t* obj) {
	ScriptInfo s;
	if (!obj || !json_is_object(obj))
		return s;
	s.name = getString(obj, "name", "");
	s.description = getString(obj, "description", "");
	s.tags = getString(obj, "tags", "");
	s.builtin = getBool(obj, "builtin", false);
	s.autorun = getBool(obj, "autorun", false);
	s.enabled = getBool(obj, "enabled", false);
	s.favorite = getBool(obj, "favorite", false);
	s.inPatch = getBool(obj, "inPatch", false);
	s.patchEnabled = getBool(obj, "patchEnabled", s.enabled);
	s.patchAutorun = getBool(obj, "patchAutorun", s.autorun);
	s.sourceDiffers = getBool(obj, "sourceDiffers", false);
	s.hasOnTick = getBool(obj, "hasOnTick", false);
	s.tickErrorCount = (int) getInt(obj, "tickErrorCount", 0);
	s.lastError = getString(obj, "lastError", "");
	s.modified = getNumber(obj, "modified", 0.0);
	return s;
}


static json_t* makeArgs() {
	return json_object();
}


////////////////////
// Module bindings
////////////////////


static int64_t ScriptModule_id(const ScriptModule* self) { return self->id; }
static std::string ScriptModule_plugin(const ScriptModule* self) {
	if (self->id < 0) return "";
	ensureModuleMeta(self);
	return self->metaValid ? self->plugin : "";
}
static std::string ScriptModule_brand(const ScriptModule* self) {
	if (self->id < 0) return "";
	ensureModuleMeta(self);
	return self->metaValid ? self->brand : "";
}
static std::string ScriptModule_slug(const ScriptModule* self) {
	if (self->id < 0) return "";
	ensureModuleMeta(self);
	return self->metaValid ? self->slug : "";
}
static std::string ScriptModule_name(const ScriptModule* self) {
	if (self->id < 0) return "";
	ensureModuleMeta(self);
	return self->metaValid ? self->name : "";
}
static std::string ScriptModule_fullName(const ScriptModule* self) {
	if (self->id < 0) return "";
	ensureModuleMeta(self);
	return self->metaValid ? self->fullName : "";
}
static int64_t ScriptModule_subpatchId(const ScriptModule* self) {
	if (self->id < 0)
		return 0;
	if (!findModuleDirect(self->id))
		return 0;
	subpatch::Manager* sm = currentSubpatchManager();
	if (!sm)
		return 0;
	return subpatch::moduleParent(*sm, self->id);
}
static std::string ScriptModule_subpatchName(const ScriptModule* self) {
	if (self->id < 0)
		return "";
	if (!findModuleDirect(self->id))
		return "";
	subpatch::Manager* sm = currentSubpatchManager();
	if (!sm)
		return "";
	int64_t subId = subpatch::moduleParent(*sm, self->id);
	if (subId == 0)
		return "";
	auto it = sm->subpatches.find(subId);
	return it != sm->subpatches.end() ? it->second.name : "";
}
static bool ScriptModule_bypassed(const ScriptModule* self) {
	engine::Module* m = findModuleDirect(self->id);
	return m ? m->isBypassed() : false;
}
static int ScriptModule_paramCount(const ScriptModule* self) {
	if (self->id < 0) return 0;
	ensureModuleMeta(self);
	return self->metaValid ? self->paramCount : 0;
}
static int ScriptModule_inputCount(const ScriptModule* self) {
	if (self->id < 0) return 0;
	ensureModuleMeta(self);
	return self->metaValid ? self->inputCount : 0;
}
static int ScriptModule_outputCount(const ScriptModule* self) {
	if (self->id < 0) return 0;
	ensureModuleMeta(self);
	return self->metaValid ? self->outputCount : 0;
}
static double ScriptModule_x(const ScriptModule* self) {
	if (self->id < 0) return 0.0;
	ModuleWidget* mw = findModuleWidgetDirect(self->id);
	return mw ? (double) mw->box.pos.x : 0.0;
}
static double ScriptModule_y(const ScriptModule* self) {
	if (self->id < 0) return 0.0;
	ModuleWidget* mw = findModuleWidgetDirect(self->id);
	return mw ? (double) mw->box.pos.y : 0.0;
}
static bool ScriptModule_hasNodalPos(const ScriptModule* self) {
	if (self->id < 0) return false;
	RackWidget* rack = currentRackWidget();
	ModuleWidget* mw = findModuleWidgetDirect(self->id);
	if (!rack || !mw)
		return false;
	math::Vec pos;
	return rack->getNodalPos(mw, &pos);
}
static double ScriptModule_nodalX(const ScriptModule* self) {
	if (self->id < 0) return 0.0;
	RackWidget* rack = currentRackWidget();
	ModuleWidget* mw = findModuleWidgetDirect(self->id);
	if (!rack || !mw)
		return 0.0;
	math::Vec pos;
	if (!rack->getNodalPos(mw, &pos))
		return 0.0;
	return (double) pos.x;
}
static double ScriptModule_nodalY(const ScriptModule* self) {
	if (self->id < 0) return 0.0;
	RackWidget* rack = currentRackWidget();
	ModuleWidget* mw = findModuleWidgetDirect(self->id);
	if (!rack || !mw)
		return 0.0;
	math::Vec pos;
	if (!rack->getNodalPos(mw, &pos))
		return 0.0;
	return (double) pos.y;
}
static bool ScriptModule_exists(const ScriptModule* self) {
	if (self->id < 0) return false;
	return findModuleDirect(self->id) != NULL;
}

static ScriptParam ScriptModule_paramName(const ScriptModule* self, const std::string& name) {
	ScriptParam p;
	if (self->id < 0) { raiseScriptError("Invalid module handle"); return p; }
	engine::Module* m = findModuleDirect(self->id);
	if (!m)
		return p;
	int paramId = resolveParamIdByName(m, name);
	if (paramId < 0) {
		raiseScriptError("Parameter not found: " + name);
		return p;
	}
	return paramFromPQ(m->id, paramId, m->paramQuantities[paramId]);
}
static ScriptParam ScriptModule_paramId(const ScriptModule* self, int index) {
	ScriptParam p;
	if (self->id < 0) { raiseScriptError("Invalid module handle"); return p; }
	engine::Module* m = findModuleDirect(self->id);
	if (!m)
		return p;
	if (index < 0 || index >= (int) m->paramQuantities.size()) {
		raiseScriptError("Parameter index " + std::to_string((long long) index) + " out of range");
		return p;
	}
	engine::ParamQuantity* pq = m->paramQuantities[index];
	if (!pq)
		return p;
	return paramFromPQ(m->id, index, pq);
}
static void ScriptModule_setParamName(const ScriptModule* self, const std::string& name, double value) {
	if (self->id < 0) { raiseScriptError("Invalid module handle"); return; }
	engine::Module* m = findModuleDirect(self->id);
	if (!m) {
		raiseScriptError(string::f("Module %lld not found", (long long) self->id));
		return;
	}
	int paramId = resolveParamIdByName(m, name);
	if (paramId < 0) {
		raiseScriptError("Parameter not found: " + name);
		return;
	}
	if (!consumeApiCall())
		return;
	applyParamValueDirect(m, paramId, false, value);
}
static void ScriptModule_setParamId(const ScriptModule* self, int index, double value) {
	if (self->id < 0) { raiseScriptError("Invalid module handle"); return; }
	engine::Module* m = findModuleDirect(self->id);
	if (!m) {
		raiseScriptError(string::f("Module %lld not found", (long long) self->id));
		return;
	}
	if (index < 0 || index >= (int) m->paramQuantities.size()) {
		raiseScriptError("Parameter index " + std::to_string((long long) index) + " out of range");
		return;
	}
	if (!consumeApiCall())
		return;
	applyParamValueDirect(m, index, false, value);
}
static double ScriptModule_getParamName(const ScriptModule* self, const std::string& name) {
	if (self->id < 0) { raiseScriptError("Invalid module handle"); return 0.0; }
	engine::Module* m = findModuleDirect(self->id);
	if (!m)
		return 0.0;
	int paramId = resolveParamIdByName(m, name);
	if (paramId < 0) {
		raiseScriptError("Parameter not found: " + name);
		return 0.0;
	}
	engine::ParamQuantity* pq = m->paramQuantities[paramId];
	return pq ? (double) pq->getValue() : 0.0;
}
static double ScriptModule_getParamId(const ScriptModule* self, int index) {
	engine::Module* m = findModuleDirect(self->id);
	if (!m)
		return 0.0;
	if (index < 0 || index >= (int) m->paramQuantities.size()) {
		raiseScriptError("Parameter index " + std::to_string((long long) index) + " out of range");
		return 0.0;
	}
	engine::ParamQuantity* pq = m->paramQuantities[index];
	return pq ? (double) pq->getValue() : 0.0;
}
static ScriptPort ScriptModule_portByName(const ScriptModule* self, const std::string& name, bool isInput) {
	ScriptPort p;
	if (self->id < 0) { raiseScriptError("Invalid module handle"); return p; }
	engine::Module* m = findModuleDirect(self->id);
	if (!m)
		return p;
	int portId = resolvePortIdByName(m, isInput, name);
	if (portId < 0) {
		raiseScriptError(std::string(isInput ? "Input" : "Output") + " port not found: " + name);
		return p;
	}
	return portFromInfo(m, portId, isInput);
}
static ScriptPort ScriptModule_portById(const ScriptModule* self, int id, bool isInput) {
	ScriptPort p;
	if (self->id < 0) { raiseScriptError("Invalid module handle"); return p; }
	engine::Module* m = findModuleDirect(self->id);
	if (!m)
		return p;
	int count = isInput ? (int) m->inputs.size() : (int) m->outputs.size();
	if (id < 0 || id >= count) {
		raiseScriptError(std::string(isInput ? "Input" : "Output") + " port index " + std::to_string((long long) id) + " out of range");
		return p;
	}
	return portFromInfo(m, id, isInput);
}
static ScriptPort ScriptModule_inputName(const ScriptModule* self, const std::string& name) {
	return ScriptModule_portByName(self, name, true);
}
static ScriptPort ScriptModule_inputId(const ScriptModule* self, int id) {
	return ScriptModule_portById(self, id, true);
}
static ScriptPort ScriptModule_outputName(const ScriptModule* self, const std::string& name) {
	return ScriptModule_portByName(self, name, false);
}
static ScriptPort ScriptModule_outputId(const ScriptModule* self, int id) {
	return ScriptModule_portById(self, id, false);
}
static CScriptArray* ScriptModule_params(const ScriptModule* self) {
	engine::Module* m = findModuleDirect(self->id);
	if (!m)
		return newArrayOfCount("Param", 0);
	asUINT count = 0;
	for (size_t i = 0; i < m->paramQuantities.size(); i++) {
		if (m->paramQuantities[i])
			count++;
	}
	CScriptArray* arr = newArrayOfCount("Param", count);
	if (!arr) return NULL;
	asUINT idx = 0;
	for (size_t i = 0; i < m->paramQuantities.size(); i++) {
		engine::ParamQuantity* pq = m->paramQuantities[i];
		if (!pq)
			continue;
		ScriptParam p = paramFromPQ(m->id, (int) i, pq);
		arraySetValue(arr, idx++, p);
	}
	return arr;
}
static CScriptArray* ScriptModule_ports(const ScriptModule* self, bool isInput) {
	engine::Module* m = findModuleDirect(self->id);
	if (!m)
		return newArrayOfCount("Port", 0);
	size_t count = isInput ? m->inputs.size() : m->outputs.size();
	CScriptArray* arr = newArrayOfCount("Port", (asUINT) count);
	if (!arr) return NULL;
	for (size_t i = 0; i < count; i++) {
		ScriptPort p = portFromInfo(m, (int) i, isInput);
		arraySetValue(arr, (asUINT) i, p);
	}
	return arr;
}
static CScriptArray* ScriptModule_inputs(const ScriptModule* self) { return ScriptModule_ports(self, true); }
static CScriptArray* ScriptModule_outputs(const ScriptModule* self) { return ScriptModule_ports(self, false); }

static void ScriptModule_setBypassed(const ScriptModule* self, bool bypassed) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "bypassed", json_boolean(bypassed));
	json_t* res = rpcCall("modules.setBypass", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptModule_setPos(const ScriptModule* self, double x, double y) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "x", json_real(x));
	json_object_set_new(args, "y", json_real(y));
	json_t* res = rpcCall("modules.setPos", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptModule_setNodalPos(const ScriptModule* self, double x, double y) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "x", json_real(x));
	json_object_set_new(args, "y", json_real(y));
	json_t* res = rpcCall("modules.setNodalPos", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptModule_remove(const ScriptModule* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_t* res = rpcCall("modules.remove", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptModule_select(const ScriptModule* self) {
	json_t* args = makeArgs();
	json_t* ids = json_array();
	json_array_append_new(ids, json_integer(self->id));
	json_object_set_new(args, "moduleIds", ids);
	json_t* res = rpcCall("view.select", args);
	json_decref(args);
	if (res) json_decref(res);
}


static json_t* ScriptModule_monadGetRaw(const ScriptModule* self) {
	if (!self || self->id < 0) { raiseScriptError("Invalid module handle"); return NULL; }
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_t* res = rpcCall("modules.monadGet", args);
	json_decref(args);
	return res;
}
static bool ScriptModule_monadIsLinked(const ScriptModule* self) {
	json_t* res = ScriptModule_monadGetRaw(self);
	bool linked = getBool(res, "linked", false);
	if (res) json_decref(res);
	return linked;
}
static std::string ScriptModule_monadId(const ScriptModule* self) {
	json_t* res = ScriptModule_monadGetRaw(self);
	std::string v = getString(res, "id", "");
	if (res) json_decref(res);
	return v;
}
static std::string ScriptModule_monadName(const ScriptModule* self) {
	json_t* res = ScriptModule_monadGetRaw(self);
	std::string v = getString(res, "name", "");
	if (res) json_decref(res);
	return v;
}
static bool ScriptModule_monadSetName(const ScriptModule* self, const std::string& name) {
	if (!self || self->id < 0) { raiseScriptError("Invalid module handle"); return false; }
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(self->id));
	json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	json_t* res = rpcCall("monads.rename", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static int ScriptModule_monadMemberCount(const ScriptModule* self) {
	json_t* res = ScriptModule_monadGetRaw(self);
	int v = (int) getInt(res, "memberCount", 0);
	if (res) json_decref(res);
	return v;
}
static bool ScriptModule_monadSyncOutputs(const ScriptModule* self) {
	json_t* res = ScriptModule_monadGetRaw(self);
	bool v = getBool(res, "syncOutputs", false);
	if (res) json_decref(res);
	return v;
}
static CScriptArray* ScriptModule_monadSharedParams(const ScriptModule* self) {
	json_t* res = ScriptModule_monadGetRaw(self);
	json_t* arrJ = (res && json_is_object(res)) ? json_object_get(res, "sharedParams") : NULL;
	asUINT count = (arrJ && json_is_array(arrJ)) ? (asUINT) json_array_size(arrJ) : 0;
	CScriptArray* arr = newArrayOfCount("int", count);
	if (!arr) {
		if (res) json_decref(res);
		return NULL;
	}
	for (asUINT i = 0; i < count; i++) {
		json_t* v = json_array_get(arrJ, i);
		int paramId = (v && json_is_integer(v)) ? (int) json_integer_value(v) : -1;
		arraySetValue(arr, i, paramId);
	}
	if (res) json_decref(res);
	return arr;
}
static bool ScriptModule_monadIsParamShared(const ScriptModule* self, int paramId) {
	if (!self || self->id < 0) { raiseScriptError("Invalid module handle"); return false; }
	engine::Module* m = findModuleDirect(self->id);
	if (!m) { raiseScriptError(string::f("Module %lld not found", (long long) self->id)); return false; }
	if (paramId < 0 || paramId >= (int) m->paramQuantities.size()) {
		raiseScriptError("Parameter index " + std::to_string((long long) paramId) + " out of range");
		return false;
	}
	json_t* res = ScriptModule_monadGetRaw(self);
	json_t* arrJ = (res && json_is_object(res)) ? json_object_get(res, "sharedParams") : NULL;
	bool shared = false;
	if (arrJ && json_is_array(arrJ)) {
		size_t i;
		json_t* v;
		json_array_foreach(arrJ, i, v) {
			if (json_is_integer(v) && (int) json_integer_value(v) == paramId) {
				shared = true;
				break;
			}
		}
	}
	if (res) json_decref(res);
	return shared;
}
static bool ScriptModule_monadSetParamShared(const ScriptModule* self, int paramId, bool shared) {
	if (!self || self->id < 0) { raiseScriptError("Invalid module handle"); return false; }
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(self->id));
	json_object_set_new(args, "paramId", json_integer(paramId));
	json_object_set_new(args, "shared", json_boolean(shared));
	json_t* res = rpcCall("monads.setParamShared", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool ScriptModule_monadShareParam(const ScriptModule* self, int paramId) {
	return ScriptModule_monadSetParamShared(self, paramId, true);
}
static bool ScriptModule_monadUnshareParam(const ScriptModule* self, int paramId) {
	return ScriptModule_monadSetParamShared(self, paramId, false);
}
static bool ScriptModule_monadSetSyncOutputs(const ScriptModule* self, bool syncOutputs) {
	if (!self || self->id < 0) { raiseScriptError("Invalid module handle"); return false; }
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(self->id));
	json_object_set_new(args, "enabled", json_boolean(syncOutputs));
	json_t* res = rpcCall("monads.setSyncOutputs", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool ScriptModule_monadCreate(const ScriptModule* self) {
	if (!self || self->id < 0) { raiseScriptError("Invalid module handle"); return false; }
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(self->id));
	json_t* res = rpcCall("monads.create", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool ScriptModule_monadJoin(const ScriptModule* self, const std::string& monadId) {
	if (!self || self->id < 0) { raiseScriptError("Invalid module handle"); return false; }
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(self->id));
	json_object_set_new(args, "monadId", json_stringn(monadId.data(), monadId.size()));
	json_t* res = rpcCall("monads.join", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static void ScriptModule_monadUnlink(const ScriptModule* self) {
	if (!self || self->id < 0) { raiseScriptError("Invalid module handle"); return; }
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(self->id));
	json_t* res = rpcCall("monads.unlink", args);
	json_decref(args);
	if (res) json_decref(res);
}
static CScriptArray* monadGroupsArrayFor(const std::string& plugin, const std::string& slug, const std::string& query) {
	json_t* args = makeArgs();
	if (!query.empty())
		json_object_set_new(args, "query", json_stringn(query.data(), query.size()));
	json_t* res = rpcCall("monads.list", args);
	json_decref(args);
	json_t* groups = (res && json_is_array(res)) ? res : NULL;
	std::vector<std::string> ids;
	if (groups) {
		size_t n = json_array_size(groups);
		for (size_t i = 0; i < n; i++) {
			json_t* g = json_array_get(groups, i);
			if (!g || !json_is_object(g))
				continue;
			std::string gp = getString(g, "plugin", "");
			std::string gs = getString(g, "slug", "");
			if (!plugin.empty() && gp != plugin)
				continue;
			if (!slug.empty() && gs != slug)
				continue;
			std::string id = getString(g, "id", "");
			if (!id.empty())
				ids.push_back(id);
		}
	}
	if (res) json_decref(res);
	CScriptArray* arr = newArrayOfCount("string", (asUINT) ids.size());
	if (!arr) return NULL;
	for (size_t i = 0; i < ids.size(); i++)
		arraySetString(arr, (asUINT) i, ids[i]);
	return arr;
}
static CScriptArray* ScriptModule_monadListGroups(const ScriptModule* self) {
	ensureModuleMeta(self);
	return monadGroupsArrayFor(self ? self->plugin : "", self ? self->slug : "", "");
}
static int ScriptModule_monadGroupMemberCount(const ScriptModule* self, const std::string& monadId) {
	json_t* args = makeArgs();
	json_t* res = rpcCall("monads.list", args);
	json_decref(args);
	int count = 0;
	if (res && json_is_array(res)) {
		size_t n = json_array_size(res);
		for (size_t i = 0; i < n; i++) {
			json_t* g = json_array_get(res, i);
			if (g && json_is_object(g) && getString(g, "id", "") == monadId) {
				count = (int) getInt(g, "memberCount", 0);
				break;
			}
		}
	}
	if (res) json_decref(res);
	return count;
}
static CScriptArray* ScriptModule_monadGroupMemberIds(const ScriptModule* self, const std::string& monadId) {
	json_t* args = makeArgs();
	json_t* res = rpcCall("monads.list", args);
	json_decref(args);
	json_t* memberArr = NULL;
	if (res && json_is_array(res)) {
		size_t n = json_array_size(res);
		for (size_t i = 0; i < n; i++) {
			json_t* g = json_array_get(res, i);
			if (g && json_is_object(g) && getString(g, "id", "") == monadId) {
				memberArr = json_object_get(g, "memberIds");
				break;
			}
		}
	}
	asUINT count = (memberArr && json_is_array(memberArr)) ? (asUINT) json_array_size(memberArr) : 0;
	CScriptArray* arr = newArrayOfCount("int64", count);
	if (arr && memberArr) {
		for (asUINT i = 0; i < count; i++) {
			json_t* v = json_array_get(memberArr, i);
			arraySetValue(arr, i, (int64_t) (v && json_is_integer(v) ? json_integer_value(v) : -1));
		}
	}
	if (res) json_decref(res);
	return arr;
}


////////////////////
// Param bindings
////////////////////


static int64_t ScriptParam_moduleId(const ScriptParam* self) { return self->moduleId; }
static int ScriptParam_id(const ScriptParam* self) { return self->paramId; }
static std::string ScriptParam_name(const ScriptParam* self) {
	ensureParamMeta(self);
	return self->name;
}
static std::string ScriptParam_label(const ScriptParam* self) {
	ensureParamMeta(self);
	return self->label;
}
static std::string ScriptParam_displayValue(const ScriptParam* self) {
	engine::ParamQuantity* pq = findModuleParamDirect(self->moduleId, self->paramId);
	if (!pq)
		return "";
	return pq->getDisplayValueString() + pq->getUnit();
}
static std::string ScriptParam_unit(const ScriptParam* self) {
	ensureParamMeta(self);
	return self->unit;
}
static std::string ScriptParam_description(const ScriptParam* self) {
	ensureParamMeta(self);
	return self->description;
}
static double ScriptParam_value(const ScriptParam* self) {
	engine::ParamQuantity* pq = findModuleParamDirect(self->moduleId, self->paramId);
	return pq ? (double) pq->getValue() : 0.0;
}
static double ScriptParam_scaledValue(const ScriptParam* self) {
	engine::ParamQuantity* pq = findModuleParamDirect(self->moduleId, self->paramId);
	return pq ? (double) pq->getScaledValue() : 0.0;
}
static double ScriptParam_min(const ScriptParam* self) {
	ensureParamMeta(self);
	return self->minValue;
}
static double ScriptParam_max(const ScriptParam* self) {
	ensureParamMeta(self);
	return self->maxValue;
}
static double ScriptParam_default(const ScriptParam* self) {
	ensureParamMeta(self);
	return self->defaultValue;
}
static bool ScriptParam_exists(const ScriptParam* self) {
	if (self->moduleId < 0 || self->paramId < 0)
		return false;
	return findModuleParamDirect(self->moduleId, self->paramId) != NULL;
}
static void ScriptParam_setValue(const ScriptParam* self, double value) {
	if (self->moduleId < 0 || self->paramId < 0) { raiseScriptError("Invalid parameter handle"); return; }
	engine::Module* m = findModuleDirect(self->moduleId);
	if (!m) {
		raiseScriptError(string::f("Module %lld not found", (long long) self->moduleId));
		return;
	}
	if (!consumeApiCall())
		return;
	applyParamValueDirect(m, self->paramId, false, value);
}
static void ScriptParam_setScaled(const ScriptParam* self, double scaled) {
	if (self->moduleId < 0 || self->paramId < 0) { raiseScriptError("Invalid parameter handle"); return; }
	engine::Module* m = findModuleDirect(self->moduleId);
	if (!m) {
		raiseScriptError(string::f("Module %lld not found", (long long) self->moduleId));
		return;
	}
	if (!consumeApiCall())
		return;
	applyParamValueDirect(m, self->paramId, true, scaled);
}
static void ScriptParam_reset(const ScriptParam* self) {
	ScriptParam_setValue(self, ScriptParam_default(self));
}


////////////////////
// Port bindings
////////////////////


static engine::Port* lookupPortDirect(const ScriptPort* self) {
	if (!self || self->moduleId < 0 || self->portId < 0)
		return NULL;
	engine::Module* m = findModuleDirect(self->moduleId);
	return findModulePortDirect(m, self->portId, self->isInput);
}

static int64_t ScriptPort_moduleId(const ScriptPort* self) { return self->moduleId; }
static int ScriptPort_id(const ScriptPort* self) { return self->portId; }
static bool ScriptPort_isInput(const ScriptPort* self) { return self->isInput; }
static bool ScriptPort_isOutput(const ScriptPort* self) { return !self->isInput; }
static std::string ScriptPort_name(const ScriptPort* self) {
	ensurePortMeta(self);
	return self->name;
}
static std::string ScriptPort_fullName(const ScriptPort* self) {
	ensurePortMeta(self);
	return self->fullName;
}
static bool ScriptPort_connected(const ScriptPort* self) {
	engine::Port* port = lookupPortDirect(self);
	return port ? port->isConnected() : false;
}
static double ScriptPort_voltage(const ScriptPort* self) {
	engine::Port* port = lookupPortDirect(self);
	return port ? (double) port->getVoltage() : 0.0;
}
static int ScriptPort_channels(const ScriptPort* self) {
	engine::Port* port = lookupPortDirect(self);
	return port ? (int) port->getChannels() : 0;
}
static ScriptCable ScriptPort_connect(const ScriptPort* self, const ScriptPort& other) {
	ScriptCable c;
	if (self->isInput) {
		raiseScriptError("connect() must be called on an output port");
		return c;
	}
	if (other.isInput == false) {
		raiseScriptError("connect() target must be an input port");
		return c;
	}
	json_t* args = makeArgs();
	json_object_set_new(args, "outputModuleId", json_integer(self->moduleId));
	json_object_set_new(args, "outputId", json_integer(self->portId));
	json_object_set_new(args, "inputModuleId", json_integer(other.moduleId));
	json_object_set_new(args, "inputId", json_integer(other.portId));
	json_t* res = rpcCall("cables.connect", args);
	json_decref(args);
	if (res) { c = cableFromJson(res); json_decref(res); }
	return c;
}
static void ScriptPort_disconnect(const ScriptPort* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(self->moduleId));
	json_object_set_new(args, "port", json_integer(self->portId));
	json_object_set_new(args, "isInput", json_boolean(self->isInput));
	json_t* res = rpcCall("cables.disconnectPort", args);
	json_decref(args);
	if (res) json_decref(res);
}
static CScriptArray* ScriptPort_cables(const ScriptPort* self) {
	RackWidget* rack = currentRackWidget();
	if (!rack)
		return newArrayOfCount("Cable", 0);
	std::vector<CableWidget*> cables = rack->getCompleteCables();
	asUINT count = 0;
	for (CableWidget* cw : cables) {
		if (!cw || !cw->cable)
			continue;
		engine::Cable* cable = cw->cable;
		if (self->isInput) {
			if (cable->inputModule && cable->inputModule->id == self->moduleId && cable->inputId == self->portId)
				count++;
		}
		else {
			if (cable->outputModule && cable->outputModule->id == self->moduleId && cable->outputId == self->portId)
				count++;
		}
	}
	CScriptArray* arr = newArrayOfCount("Cable", count);
	if (!arr)
		return NULL;
	asUINT idx = 0;
	for (CableWidget* cw : cables) {
		if (!cw || !cw->cable)
			continue;
		engine::Cable* cable = cw->cable;
		bool match = self->isInput
			? (cable->inputModule && cable->inputModule->id == self->moduleId && cable->inputId == self->portId)
			: (cable->outputModule && cable->outputModule->id == self->moduleId && cable->outputId == self->portId);
		if (!match)
			continue;
		ScriptCable c;
		c.id = cable->id;
		arraySetValue(arr, idx++, c);
	}
	return arr;
}


////////////////////
// Cable bindings
////////////////////


static engine::Cable* lookupCableDirect(const ScriptCable* self) {
	if (!self || self->id < 0)
		return NULL;
	Context* ctx = currentContext();
	if (!ctx || !ctx->engine)
		return NULL;
	return ctx->engine->getCable(self->id);
}
static int64_t ScriptCable_id(const ScriptCable* self) { return self->id; }
static int64_t ScriptCable_outputModuleId(const ScriptCable* self) {
	engine::Cable* c = lookupCableDirect(self);
	if (!c) return -1;
	return c->outputModule ? c->outputModule->id : -1;
}
static int64_t ScriptCable_inputModuleId(const ScriptCable* self) {
	engine::Cable* c = lookupCableDirect(self);
	if (!c) return -1;
	return c->inputModule ? c->inputModule->id : -1;
}
static int ScriptCable_outputId(const ScriptCable* self) {
	engine::Cable* c = lookupCableDirect(self);
	return c ? c->outputId : -1;
}
static int ScriptCable_inputId(const ScriptCable* self) {
	engine::Cable* c = lookupCableDirect(self);
	return c ? c->inputId : -1;
}
static std::string ScriptCable_color(const ScriptCable* self) {
	RackWidget* rack = currentRackWidget();
	if (!rack || self->id < 0)
		return "";
	CableWidget* cw = rack->getCable(self->id);
	if (!cw || !cw->cable || !cw->isComplete() || cw->cable->id != self->id)
		return "";
	return color::toHexString(cw->color);
}
static ScriptModule ScriptCable_outputModule(const ScriptCable* self) {
	engine::Cable* c = lookupCableDirect(self);
	if (!c || !c->outputModule)
		return ScriptModule();
	return moduleFromEngine(c->outputModule);
}
static ScriptModule ScriptCable_inputModule(const ScriptCable* self) {
	engine::Cable* c = lookupCableDirect(self);
	if (!c || !c->inputModule)
		return ScriptModule();
	return moduleFromEngine(c->inputModule);
}
static ScriptPort ScriptCable_outputPort(const ScriptCable* self) {
	ScriptPort p;
	engine::Cable* c = lookupCableDirect(self);
	if (!c)
		return p;
	if (c->outputModule)
		return portFromInfo(c->outputModule, c->outputId, false);
	p.moduleId = -1;
	p.portId = c->outputId;
	p.isInput = false;
	return p;
}
static ScriptPort ScriptCable_inputPort(const ScriptCable* self) {
	ScriptPort p;
	engine::Cable* c = lookupCableDirect(self);
	if (!c)
		return p;
	if (c->inputModule)
		return portFromInfo(c->inputModule, c->inputId, true);
	p.moduleId = -1;
	p.portId = c->inputId;
	p.isInput = true;
	return p;
}
static void ScriptCable_remove(const ScriptCable* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "cableId", json_integer(self->id));
	json_t* res = rpcCall("cables.disconnect", args);
	json_decref(args);
	if (res) json_decref(res);
}


////////////////////
// Subpatch bindings
////////////////////


static const subpatch::Info* findSubpatchDirect(int64_t id) {
	subpatch::Manager* sm = currentSubpatchManager();
	if (!sm)
		return NULL;
	auto it = sm->subpatches.find(id);
	return it == sm->subpatches.end() ? NULL : &it->second;
}
static const subpatch::Info* getSubpatchDirect(const ScriptSubpatch* self) {
	if (!self || self->id < 0)
		return NULL;
	return findSubpatchDirect(self->id);
}
static int64_t ScriptSubpatch_id(const ScriptSubpatch* self) { return self->id; }
static std::string ScriptSubpatch_name(const ScriptSubpatch* self) {
	const subpatch::Info* info = getSubpatchDirect(self);
	return info ? info->name : "";
}
static int64_t ScriptSubpatch_parent(const ScriptSubpatch* self) {
	const subpatch::Info* info = getSubpatchDirect(self);
	return info ? info->parent : 0;
}
static std::string ScriptSubpatch_color(const ScriptSubpatch* self) {
	const subpatch::Info* info = getSubpatchDirect(self);
	return info ? color::toHexString(info->color) : "";
}
static bool ScriptSubpatch_collapsed(const ScriptSubpatch* self) {
	const subpatch::Info* info = getSubpatchDirect(self);
	return info ? info->collapsed : false;
}
static int ScriptSubpatch_moduleCount(const ScriptSubpatch* self) {
	subpatch::Manager* sm = currentSubpatchManager();
	if (!sm || !findSubpatchDirect(self->id))
		return 0;
	int count = 0;
	for (auto& pair : sm->moduleParent) {
		if (pair.second == self->id)
			count++;
	}
	return count;
}
static int ScriptSubpatch_childCount(const ScriptSubpatch* self) {
	subpatch::Manager* sm = currentSubpatchManager();
	if (!sm || !findSubpatchDirect(self->id))
		return 0;
	int count = 0;
	for (auto& pair : sm->subpatches) {
		if (pair.second.parent == self->id)
			count++;
	}
	return count;
}
static bool ScriptSubpatch_hasPanel(const ScriptSubpatch* self) {
	const subpatch::Info* info = getSubpatchDirect(self);
	return info ? !info->panelSource.empty() : false;
}
static int ScriptSubpatch_panelHp(const ScriptSubpatch* self) {
	const subpatch::Info* info = getSubpatchDirect(self);
	return info ? info->panelHp : 0;
}
static std::string ScriptSubpatch_panelName(const ScriptSubpatch* self) {
	const subpatch::Info* info = getSubpatchDirect(self);
	return info ? info->panelName : "";
}
static std::string ScriptSubpatch_panelError(const ScriptSubpatch* self) {
	if (!getSubpatchDirect(self))
		return "";
	Context* ctx = currentContext();
	Document* currentDoc = (ctx && ctx->scene) ? ctx->scene->document : NULL;
	panel::Manager* pm = currentDoc ? currentDoc->panels() : NULL;
	return pm ? pm->panelError(self->id) : "";
}
static void ScriptSubpatch_setPanel(const ScriptSubpatch* self, const std::string& script) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "script", json_string(script.c_str()));
	json_t* res = rpcCall("subpatches.setPanel", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptSubpatch_setPanelSource(const ScriptSubpatch* self, const std::string& name, const std::string& source) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_object_set_new(args, "source", json_stringn(source.data(), source.size()));
	json_t* res = rpcCall("subpatches.setPanel", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptSubpatch_clearPanel(const ScriptSubpatch* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_t* res = rpcCall("subpatches.clearPanel", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptSubpatch_setPanelHp(const ScriptSubpatch* self, int hp) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "hp", json_integer(hp));
	json_t* res = rpcCall("subpatches.setPanelHp", args);
	json_decref(args);
	if (res) json_decref(res);
}
static std::string ScriptSubpatch_panelView(const ScriptSubpatch* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string("panel"));
	json_object_set_new(args, "subpatchId", json_integer(self->id));
	json_t* res = rpcCall("panels.views", args);
	json_decref(args);
	std::string view = getString(res, "activeView", "");
	if (res) json_decref(res);
	return view;
}
static CScriptArray* ScriptSubpatch_panelViews(const ScriptSubpatch* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string("panel"));
	json_object_set_new(args, "subpatchId", json_integer(self->id));
	json_t* res = rpcCall("panels.views", args);
	json_decref(args);
	json_t* viewsJ = (res && json_is_object(res)) ? json_object_get(res, "views") : NULL;
	CScriptArray* arr = stringArrayFromJson(viewsJ);
	if (res) json_decref(res);
	return arr;
}
static bool ScriptSubpatch_setPanelView(const ScriptSubpatch* self, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string("panel"));
	json_object_set_new(args, "subpatchId", json_integer(self->id));
	json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	bool ok = quietDocCall("panels.setView", args);
	json_decref(args);
	return ok;
}
static void ScriptSubpatch_setMacro(const ScriptSubpatch* self, const std::string& name, double value) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_object_set_new(args, "value", json_real(value));
	json_t* res = rpcCall("subpatches.setPanelValue", args);
	json_decref(args);
	if (res) json_decref(res);
}
static double ScriptSubpatch_getMacro(const ScriptSubpatch* self, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_t* res = rpcCall("subpatches.getPanelValue", args);
	json_decref(args);
	double v = 0.0;
	if (res && json_is_number(res)) v = json_number_value(res);
	if (res) json_decref(res);
	return v;
}
static void ScriptSubpatch_rename(const ScriptSubpatch* self, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_t* res = rpcCall("subpatches.rename", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptSubpatch_setColor(const ScriptSubpatch* self, const std::string& color) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "color", json_string(color.c_str()));
	json_t* res = rpcCall("subpatches.setColor", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptSubpatch_setCollapsed(const ScriptSubpatch* self, bool collapsed) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "collapsed", json_boolean(collapsed));
	json_t* res = rpcCall("subpatches.setCollapsed", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptSubpatch_focus(const ScriptSubpatch* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_t* res = rpcCall("subpatches.focus", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptSubpatch_ungroup(const ScriptSubpatch* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_t* res = rpcCall("subpatches.ungroup", args);
	json_decref(args);
	if (res) json_decref(res);
}
static CScriptArray* ScriptSubpatch_modules(const ScriptSubpatch* self) {
	RackWidget* rack = currentRackWidget();
	subpatch::Manager* sm = currentSubpatchManager();
	if (!rack || !sm)
		return newArrayOfCount("Module", 0);
	std::vector<ModuleWidget*> mws = rack->getModules();
	asUINT count = 0;
	for (ModuleWidget* mw : mws) {
		if (mw && mw->module && subpatch::moduleParent(*sm, mw->module->id) == self->id)
			count++;
	}
	CScriptArray* arr = newArrayOfCount("Module", count);
	if (!arr) return NULL;
	asUINT idx = 0;
	for (ModuleWidget* mw : mws) {
		if (!mw || !mw->module || subpatch::moduleParent(*sm, mw->module->id) != self->id)
			continue;
		ScriptModule m = moduleFromEngine(mw->module);
		arraySetValue(arr, idx++, m);
	}
	return arr;
}
static CScriptArray* ScriptSubpatch_children(const ScriptSubpatch* self) {
	subpatch::Manager* sm = currentSubpatchManager();
	if (!sm)
		return newArrayOfCount("Subpatch", 0);
	asUINT count = 0;
	for (auto& pair : sm->subpatches) {
		if (pair.second.parent == self->id)
			count++;
	}
	CScriptArray* arr = newArrayOfCount("Subpatch", count);
	if (!arr) return NULL;
	asUINT idx = 0;
	for (auto& pair : sm->subpatches) {
		if (pair.second.parent != self->id)
			continue;
		ScriptSubpatch s;
		s.id = pair.first;
		arraySetValue(arr, idx++, s);
	}
	return arr;
}
static CScriptArray* ScriptSubpatch_virtualPorts(const ScriptSubpatch* self) {
	subpatch::Manager* sm = currentSubpatchManager();
	if (!sm)
		return newArrayOfCount("VirtualPort", 0);
	asUINT count = 0;
	for (auto& pair : sm->virtualPorts) {
		if (pair.second.subpatchId == self->id)
			count++;
	}
	CScriptArray* arr = newArrayOfCount("VirtualPort", count);
	if (!arr) return NULL;
	asUINT idx = 0;
	for (auto& pair : sm->virtualPorts) {
		if (pair.second.subpatchId != self->id)
			continue;
		ScriptVirtualPort v;
		v.id = pair.first;
		arraySetValue(arr, idx++, v);
	}
	return arr;
}
static void ScriptSubpatch_moveModule(const ScriptSubpatch* self, const ScriptModule& m) {
	json_t* args = makeArgs();
	json_object_set_new(args, "subpatchId", json_integer(self->id));
	json_t* ids = json_array();
	json_array_append_new(ids, json_integer(m.id));
	json_object_set_new(args, "moduleIds", ids);
	json_t* res = rpcCall("subpatches.moveModules", args);
	json_decref(args);
	if (res) json_decref(res);
}


////////////////////
// VirtualPort bindings
////////////////////


static const subpatch::VirtualPort* findVirtualPortDirect(int64_t id) {
	subpatch::Manager* sm = currentSubpatchManager();
	if (!sm)
		return NULL;
	auto it = sm->virtualPorts.find(id);
	return it == sm->virtualPorts.end() ? NULL : &it->second;
}
static int64_t ScriptVPort_id(const ScriptVirtualPort* self) { return self->id; }
static int64_t ScriptVPort_subpatchId(const ScriptVirtualPort* self) {
	const subpatch::VirtualPort* vp = findVirtualPortDirect(self->id);
	return vp ? vp->subpatchId : 0;
}
static std::string ScriptVPort_name(const ScriptVirtualPort* self) {
	const subpatch::VirtualPort* vp = findVirtualPortDirect(self->id);
	return vp ? vp->name : "";
}
static bool ScriptVPort_isInput(const ScriptVirtualPort* self) {
	const subpatch::VirtualPort* vp = findVirtualPortDirect(self->id);
	return vp ? vp->isInput : true;
}
static int ScriptVPort_targetCount(const ScriptVirtualPort* self) {
	const subpatch::VirtualPort* vp = findVirtualPortDirect(self->id);
	return vp ? (int) vp->targets.size() : 0;
}
static void ScriptVPort_rename(const ScriptVirtualPort* self, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_t* res = rpcCall("virtualPorts.rename", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptVPort_remove(const ScriptVirtualPort* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(self->id));
	json_t* res = rpcCall("virtualPorts.remove", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptVPort_addTarget(const ScriptVirtualPort* self, const ScriptPort& p) {
	json_t* args = makeArgs();
	json_object_set_new(args, "virtualPortId", json_integer(self->id));
	json_object_set_new(args, "moduleId", json_integer(p.moduleId));
	json_object_set_new(args, "port", json_integer(p.portId));
	json_t* res = rpcCall("virtualPorts.addTarget", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void ScriptVPort_removeTarget(const ScriptVirtualPort* self, const ScriptPort& p) {
	json_t* args = makeArgs();
	json_object_set_new(args, "virtualPortId", json_integer(self->id));
	json_object_set_new(args, "moduleId", json_integer(p.moduleId));
	json_object_set_new(args, "port", json_integer(p.portId));
	json_t* res = rpcCall("virtualPorts.removeTarget", args);
	json_decref(args);
	if (res) json_decref(res);
}


////////////////////
// ModelInfo / ScriptInfo
////////////////////


static std::string ScriptModel_plugin(const ScriptModel* self) { return self->plugin; }
static std::string ScriptModel_brand(const ScriptModel* self) { return self->brand; }
static std::string ScriptModel_slug(const ScriptModel* self) { return self->slug; }
static std::string ScriptModel_name(const ScriptModel* self) { return self->name; }
static std::string ScriptModel_fullName(const ScriptModel* self) { return self->fullName; }
static std::string ScriptModel_description(const ScriptModel* self) { return self->description; }
static std::string ScriptModel_tags(const ScriptModel* self) { return self->tags; }
static bool ScriptModel_hidden(const ScriptModel* self) { return self->hidden; }

static ScriptModule addModuleInternal(const std::string& model, const std::string& plugin, const std::string& slug,
                                      bool hasX, double x, bool hasY, double y, bool hasSub, int64_t subId) {
	ScriptModule m;
	json_t* args = makeArgs();
	if (!plugin.empty() && !slug.empty()) {
		json_object_set_new(args, "plugin", json_string(plugin.c_str()));
		json_object_set_new(args, "slug", json_string(slug.c_str()));
	}
	else if (!model.empty()) {
		json_object_set_new(args, "model", json_string(model.c_str()));
	}
	if (hasX)
		json_object_set_new(args, "x", json_real(x));
	if (hasY)
		json_object_set_new(args, "y", json_real(y));
	if (hasSub)
		json_object_set_new(args, "subpatchId", json_integer(subId));
	json_t* res = rpcCall("modules.add", args);
	json_decref(args);
	if (res) {
		m = moduleFromJson(res);
		json_decref(res);
	}
	return m;
}

static ScriptModule ScriptModel_create(const ScriptModel* self) {
	return addModuleInternal("", self->plugin, self->slug, false, 0, false, 0, false, 0);
}
static ScriptModule ScriptModel_createAt(const ScriptModel* self, double x, double y) {
	return addModuleInternal("", self->plugin, self->slug, true, x, true, y, false, 0);
}

static std::string ScriptInfo_name(const ScriptInfo* self) { return self->name; }
static std::string ScriptInfo_description(const ScriptInfo* self) { return self->description; }
static std::string ScriptInfo_tags(const ScriptInfo* self) { return self->tags; }
static bool ScriptInfo_builtin(const ScriptInfo* self) { return self->builtin; }
static bool ScriptInfo_autorun(const ScriptInfo* self) { return self->autorun; }
static bool ScriptInfo_enabled(const ScriptInfo* self) { return self->enabled; }
static bool ScriptInfo_favorite(const ScriptInfo* self) { return self->favorite; }
static bool ScriptInfo_inPatch(const ScriptInfo* self) { return self->inPatch; }
static bool ScriptInfo_patchEnabled(const ScriptInfo* self) { return self->patchEnabled; }
static bool ScriptInfo_patchAutorun(const ScriptInfo* self) { return self->patchAutorun; }
static bool ScriptInfo_sourceDiffers(const ScriptInfo* self) { return self->sourceDiffers; }
static bool ScriptInfo_hasOnTick(const ScriptInfo* self) { return self->hasOnTick; }
static int ScriptInfo_tickErrorCount(const ScriptInfo* self) { return self->tickErrorCount; }
static std::string ScriptInfo_lastError(const ScriptInfo* self) { return self->lastError; }
static double ScriptInfo_modified(const ScriptInfo* self) { return self->modified; }


////////////////////
// Rack bindings
////////////////////


static CScriptArray* modelsArray(const std::string& query) {
	json_t* args = makeArgs();
	json_object_set_new(args, "query", json_string(query.c_str()));
	json_t* res = rpcCall("models.list", args);
	json_decref(args);
	asUINT count = (res && json_is_array(res)) ? (asUINT) json_array_size(res) : 0;
	CScriptArray* arr = newArrayOfCount("ModelInfo", count);
	if (!arr) {
		if (res) json_decref(res);
		return NULL;
	}
	for (asUINT i = 0; i < count; i++) {
		json_t* mj = json_array_get(res, i);
		ScriptModel m = modelFromJson(mj);
		arraySetValue(arr, i, m);
	}
	if (res) json_decref(res);
	return arr;
}

static CScriptArray* Rack_findModels(const ScriptRack* self, const std::string& query) { return modelsArray(query); }
static CScriptArray* Rack_models(const ScriptRack* self) { return modelsArray(""); }

static ScriptModule Rack_addModule(const ScriptRack* self, const std::string& model) {
	return addModuleInternal(model, "", "", false, 0, false, 0, false, 0);
}
static ScriptModule Rack_addModuleAt(const ScriptRack* self, const std::string& model, double x, double y) {
	return addModuleInternal(model, "", "", true, x, true, y, false, 0);
}
static ScriptModule Rack_addModuleIn(const ScriptRack* self, const std::string& model, int64_t subpatchId) {
	return addModuleInternal(model, "", "", false, 0, false, 0, true, subpatchId);
}
static ScriptModule Rack_addModulePlugin(const ScriptRack* self, const std::string& plugin, const std::string& slug) {
	return addModuleInternal("", plugin, slug, false, 0, false, 0, false, 0);
}

static CScriptArray* Rack_modules(const ScriptRack* self) {
	RackWidget* rack = currentRackWidget();
	if (!rack)
		return newArrayOfCount("Module", 0);
	std::vector<ModuleWidget*> mws = rack->getModules();
	asUINT count = 0;
	for (ModuleWidget* mw : mws) {
		if (mw && mw->module)
			count++;
	}
	CScriptArray* arr = newArrayOfCount("Module", count);
	if (!arr) return NULL;
	asUINT idx = 0;
	for (ModuleWidget* mw : mws) {
		if (!mw || !mw->module)
			continue;
		ScriptModule m = moduleFromEngine(mw->module);
		arraySetValue(arr, idx++, m);
	}
	return arr;
}
static CScriptArray* Rack_findModules(const ScriptRack* self, const std::string& query) {
	RackWidget* rack = currentRackWidget();
	if (!rack)
		return newArrayOfCount("Module", 0);
	std::vector<ModuleWidget*> mws = rack->getModules();
	std::string q = string::lowercase(query);
	std::vector<engine::Module*> matches;
	matches.reserve(mws.size());
	for (ModuleWidget* mw : mws) {
		if (!mw || !mw->module)
			continue;
		engine::Module* m = mw->module;
		std::string hay = string::lowercase(m->model ? m->model->getFullName() + " " + m->model->slug + " " + (m->model->plugin ? m->model->plugin->slug : "") : "");
		if (hay.find(q) != std::string::npos)
			matches.push_back(m);
	}
	CScriptArray* arr = newArrayOfCount("Module", (asUINT) matches.size());
	if (!arr) return NULL;
	for (size_t i = 0; i < matches.size(); i++) {
		ScriptModule m = moduleFromEngine(matches[i]);
		arraySetValue(arr, (asUINT) i, m);
	}
	return arr;
}
static ScriptModule Rack_module(const ScriptRack* self, int64_t id) {
	engine::Module* m = findModuleDirect(id);
	if (!m)
		return ScriptModule();
	return moduleFromEngine(m);
}
static CScriptArray* Rack_cables(const ScriptRack* self) {
	RackWidget* rack = currentRackWidget();
	if (!rack)
		return newArrayOfCount("Cable", 0);
	std::vector<CableWidget*> cws = rack->getCompleteCables();
	asUINT count = 0;
	for (CableWidget* cw : cws) {
		if (cw && cw->cable)
			count++;
	}
	CScriptArray* arr = newArrayOfCount("Cable", count);
	if (!arr) return NULL;
	asUINT idx = 0;
	for (CableWidget* cw : cws) {
		if (!cw || !cw->cable)
			continue;
		ScriptCable c;
		c.id = cw->cable->id;
		arraySetValue(arr, idx++, c);
	}
	return arr;
}
static CScriptArray* Rack_subpatches(const ScriptRack* self) {
	subpatch::Manager* sm = currentSubpatchManager();
	if (!sm)
		return newArrayOfCount("Subpatch", 0);
	CScriptArray* arr = newArrayOfCount("Subpatch", (asUINT) sm->subpatches.size());
	if (!arr) return NULL;
	asUINT idx = 0;
	for (auto& pair : sm->subpatches) {
		ScriptSubpatch s;
		s.id = pair.first;
		arraySetValue(arr, idx++, s);
	}
	return arr;
}
static ScriptSubpatch Rack_subpatch(const ScriptRack* self, int64_t id) {
	ScriptSubpatch s;
	if (findSubpatchDirect(id))
		s.id = id;
	return s;
}
static ScriptSubpatch Rack_group(const ScriptRack* self, CScriptArray* ids, const std::string& name) {
	ScriptSubpatch s;
	if (!ids) { raiseScriptError("group() requires an array of module IDs"); return s; }
	json_t* args = makeArgs();
	json_t* mids = json_array();
	asUINT n = ids->GetSize();
	for (asUINT i = 0; i < n; i++) {
		int64_t id = *(const int64_t*) ids->At(i);
		json_array_append_new(mids, json_integer(id));
	}
	json_object_set_new(args, "moduleIds", mids);
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_t* res = rpcCall("subpatches.create", args);
	json_decref(args);
	if (res) { s = subpatchFromJson(res); json_decref(res); }
	return s;
}
static ScriptSubpatch Rack_groupSelection(const ScriptRack* self, const std::string& name) {
	ScriptSubpatch s;
	json_t* args = makeArgs();
	json_t* mids = json_array();
	RackWidget* rack = currentRackWidget();
	if (rack) {
		for (ModuleWidget* mw : rack->getSelected()) {
			if (mw && mw->module)
				json_array_append_new(mids, json_integer(mw->module->id));
		}
	}
	json_object_set_new(args, "moduleIds", mids);
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_t* res = rpcCall("subpatches.create", args);
	json_decref(args);
	if (res) { s = subpatchFromJson(res); json_decref(res); }
	return s;
}
static void Rack_select(const ScriptRack* self, const ScriptModule& m) {
	json_t* args = makeArgs();
	json_t* ids = json_array();
	json_array_append_new(ids, json_integer(m.id));
	json_object_set_new(args, "moduleIds", ids);
	json_t* res = rpcCall("view.select", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Rack_selectMany(const ScriptRack* self, CScriptArray* ids) {
	if (!ids) return;
	json_t* args = makeArgs();
	json_t* mids = json_array();
	asUINT n = ids->GetSize();
	for (asUINT i = 0; i < n; i++)
		json_array_append_new(mids, json_integer(*(const int64_t*) ids->At(i)));
	json_object_set_new(args, "moduleIds", mids);
	json_t* res = rpcCall("view.select", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Rack_selectAll(const ScriptRack* self) {
	json_t* res = rpcCall("view.selectAll", makeArgs());
	if (res) json_decref(res);
}
static void Rack_deselectAll(const ScriptRack* self) {
	json_t* res = rpcCall("view.deselectAll", makeArgs());
	if (res) json_decref(res);
}
static std::vector<engine::Module*> selectedModulesSorted() {
	std::vector<engine::Module*> out;
	RackWidget* rack = currentRackWidget();
	if (!rack)
		return out;
	for (ModuleWidget* mw : rack->getSelected()) {
		if (mw && mw->module)
			out.push_back(mw->module);
	}
	std::sort(out.begin(), out.end(), [](engine::Module* a, engine::Module* b) {
		return a->id < b->id;
	});
	return out;
}
static std::vector<int64_t> selectedSubpatchIdsSorted() {
	std::vector<int64_t> out;
	subpatch::Manager* sm = currentSubpatchManager();
	if (!sm)
		return out;
	for (int64_t id : sm->selectedSubpatches) {
		if (sm->subpatches.count(id))
			out.push_back(id);
	}
	std::sort(out.begin(), out.end());
	return out;
}
static CScriptArray* Rack_selected(const ScriptRack* self) {
	std::vector<engine::Module*> modules = selectedModulesSorted();
	CScriptArray* arr = newArrayOfCount("int64", (asUINT) modules.size());
	if (!arr) return NULL;
	for (size_t i = 0; i < modules.size(); i++)
		arraySetValue(arr, (asUINT) i, modules[i]->id);
	return arr;
}
static CScriptArray* Rack_selectedModules(const ScriptRack* self) {
	std::vector<engine::Module*> modules = selectedModulesSorted();
	CScriptArray* arr = newArrayOfCount("Module", (asUINT) modules.size());
	if (!arr) return NULL;
	for (size_t i = 0; i < modules.size(); i++) {
		ScriptModule m = moduleFromEngine(modules[i]);
		arraySetValue(arr, (asUINT) i, m);
	}
	return arr;
}
static CScriptArray* Rack_selectedSubpatches(const ScriptRack* self) {
	std::vector<int64_t> ids = selectedSubpatchIdsSorted();
	CScriptArray* arr = newArrayOfCount("Subpatch", (asUINT) ids.size());
	if (!arr) return NULL;
	for (size_t i = 0; i < ids.size(); i++) {
		ScriptSubpatch s;
		s.id = ids[i];
		arraySetValue(arr, (asUINT) i, s);
	}
	return arr;
}
static CScriptArray* Rack_selectedSubpatchIds(const ScriptRack* self) {
	std::vector<int64_t> ids = selectedSubpatchIdsSorted();
	CScriptArray* arr = newArrayOfCount("int64", (asUINT) ids.size());
	if (!arr) return NULL;
	for (size_t i = 0; i < ids.size(); i++)
		arraySetValue(arr, (asUINT) i, ids[i]);
	return arr;
}
static int Rack_viewMode(const ScriptRack* self) {
	return getNodalViewMode();
}
static void Rack_setViewMode(const ScriptRack* self, int mode) {
	json_t* args = makeArgs();
	json_object_set_new(args, "mode", json_integer(mode));
	json_t* res = rpcCall("view.setMode", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Rack_focusSubpatch(const ScriptRack* self, int64_t id) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(id));
	json_t* res = rpcCall("subpatches.focus", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Rack_focusRoot(const ScriptRack* self) {
	Rack_focusSubpatch(self, 0);
}
static void Rack_fitView(const ScriptRack* self) {
	json_t* res = rpcCall("view.fit", makeArgs());
	if (res) json_decref(res);
}
static std::string Rack_interface(const ScriptRack* self) {
	json_t* res = rpcCall("ui.get", makeArgs());
	std::string v = getString(res, "interface", "");
	if (res) json_decref(res);
	return v;
}
static CScriptArray* Rack_interfaces(const ScriptRack* self) {
	json_t* res = rpcCall("ui.get", makeArgs());
	json_t* arrJ = (res && json_is_object(res)) ? json_object_get(res, "interfaces") : NULL;
	asUINT count = (arrJ && json_is_array(arrJ)) ? (asUINT) json_array_size(arrJ) : 0;
	CScriptArray* arr = newArrayOfCount("string", count);
	if (!arr) {
		if (res) json_decref(res);
		return NULL;
	}
	for (asUINT i = 0; i < count; i++) {
		json_t* e = json_array_get(arrJ, i);
		std::string id = getString(e, "id", "");
		arraySetString(arr, i, id);
	}
	if (res) json_decref(res);
	return arr;
}
static bool rejectPanelCallback(const char* message) {
	if (gRt && (gRt->panelHandle || gRt->canvasHandle)) {
		raiseScriptError(message);
		return true;
	}
	return false;
}
static bool Rack_navigate(const ScriptRack* self, const std::string& target, const std::string& tab,
                          const std::string& view, int page, int64_t subpatchId,
                          const std::string& designerTarget) {
	if (rejectPanelCallback("Interface navigation is not allowed in panel callbacks"))
		return false;
	json_t* args = makeArgs();
	json_object_set_new(args, "interface", json_stringn(target.data(), target.size()));
	if (!tab.empty())
		json_object_set_new(args, "tab", json_stringn(tab.data(), tab.size()));
	if (!view.empty())
		json_object_set_new(args, "view", json_stringn(view.data(), view.size()));
	if (page >= 0)
		json_object_set_new(args, "page", json_integer(page));
	if (subpatchId > 0)
		json_object_set_new(args, "subpatchId", json_integer((json_int_t) subpatchId));
	if (!designerTarget.empty())
		json_object_set_new(args, "designerTarget", json_stringn(designerTarget.data(), designerTarget.size()));
	json_t* res = rpcCall("ui.navigate", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool Rack_setInterface(const ScriptRack* self, const std::string& target) {
	return Rack_navigate(self, target, "", "", -1, 0, "");
}
static bool Rack_nextInterface(const ScriptRack* self) {
	return Rack_navigate(self, "next", "", "", -1, 0, "");
}
static bool Rack_prevInterface(const ScriptRack* self) {
	return Rack_navigate(self, "prev", "", "", -1, 0, "");
}
static std::string Rack_screenshot(const ScriptRack* self, const std::string& path) {
	if (rejectPanelCallback("Screenshots are not allowed in panel callbacks"))
		return "";
	bool hasPath = !path.empty();
	json_t* args = makeArgs();
	if (hasPath)
		json_object_set_new(args, "path", json_stringn(path.data(), path.size()));
	json_object_set_new(args, "includeData", json_boolean(!hasPath));
	json_t* res = rpcCall("ui.screenshot", args);
	json_decref(args);
	if (!res)
		return "";
	std::string out = hasPath ? getString(res, "path", path.c_str()) : getString(res, "data", "");
	json_decref(res);
	return out;
}
static std::string Rack_patchThumbnail(const ScriptRack* self, const std::string& path) {
	if (rejectPanelCallback("Thumbnails are not allowed in panel callbacks"))
		return "";
	json_t* args = makeArgs();
	if (!path.empty())
		json_object_set_new(args, "path", json_stringn(path.data(), path.size()));
	json_object_set_new(args, "includeData", json_true());
	json_t* res = rpcCall("thumbnail.patch", args);
	json_decref(args);
	if (!res)
		return "";
	std::string out = getString(res, "data", "");
	json_decref(res);
	return out;
}
static std::string Rack_selectionThumbnail(const ScriptRack* self, const std::string& source, const std::string& path) {
	if (rejectPanelCallback("Thumbnails are not allowed in panel callbacks"))
		return "";
	json_t* args = makeArgs();
	std::string src = source.empty() ? "current" : source;
	json_object_set_new(args, "source", json_stringn(src.data(), src.size()));
	if (!path.empty())
		json_object_set_new(args, "path", json_stringn(path.data(), path.size()));
	json_object_set_new(args, "includeData", json_true());
	json_t* res = rpcCall("thumbnail.selection", args);
	json_decref(args);
	if (!res)
		return "";
	std::string out = getString(res, "data", "");
	json_decref(res);
	return out;
}
static CScriptArray* Rack_listMonadGroups(const ScriptRack* self, const std::string& query) {
	return monadGroupsArrayFor("", "", query);
}
static bool Rack_createMonad(const ScriptRack* self, int64_t moduleId) {
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(moduleId));
	json_t* res = rpcCall("monads.create", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool Rack_joinMonad(const ScriptRack* self, int64_t moduleId, const std::string& monadId) {
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(moduleId));
	json_object_set_new(args, "monadId", json_stringn(monadId.data(), monadId.size()));
	json_t* res = rpcCall("monads.join", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool Rack_createMonadFromSelection(const ScriptRack* self) {
	json_t* args = makeArgs();
	json_t* res = rpcCall("monads.createFromSelection", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool Rack_createMonadFromModules(const ScriptRack* self, CScriptArray* ids) {
	if (!ids) {
		raiseScriptError("createMonadFromModules() requires an array of module IDs");
		return false;
	}
	json_t* args = makeArgs();
	json_t* mids = json_array();
	asUINT n = ids->GetSize();
	for (asUINT i = 0; i < n; i++)
		json_array_append_new(mids, json_integer(*(const int64_t*) ids->At(i)));
	json_object_set_new(args, "moduleIds", mids);
	json_t* res = rpcCall("monads.createFromSelection", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool Rack_renameMonad(const ScriptRack* self, int64_t moduleId, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(moduleId));
	json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	json_t* res = rpcCall("monads.rename", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool Rack_unlinkMonad(const ScriptRack* self, int64_t moduleId) {
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(moduleId));
	json_t* res = rpcCall("monads.unlink", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool Rack_setMonadParamShared(const ScriptRack* self, int64_t moduleId, int paramId, bool shared) {
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(moduleId));
	json_object_set_new(args, "paramId", json_integer(paramId));
	json_object_set_new(args, "shared", json_boolean(shared));
	json_t* res = rpcCall("monads.setParamShared", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static bool Rack_setMonadSyncOutputs(const ScriptRack* self, int64_t moduleId, bool enabled) {
	json_t* args = makeArgs();
	json_object_set_new(args, "moduleId", json_integer(moduleId));
	json_object_set_new(args, "enabled", json_boolean(enabled));
	json_t* res = rpcCall("monads.setSyncOutputs", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static std::string Rack_monadInfo(const ScriptRack* self, int64_t moduleId) {
	json_t* args = makeArgs();
	json_object_set_new(args, "id", json_integer(moduleId));
	json_t* res = rpcCall("modules.monadGet", args);
	json_decref(args);
	if (!res)
		return "";
	char* text = json_dumps(res, JSON_COMPACT);
	json_decref(res);
	if (!text)
		return "";
	std::string out = text;
	std::free(text);
	return out;
}
static std::string Rack_patchPath(const ScriptRack* self) {
	json_t* res = rpcCall("patch.info", makeArgs());
	std::string v = getString(res, "path", "");
	if (res) json_decref(res);
	return v;
}
static bool Rack_dirty(const ScriptRack* self) {
	json_t* res = rpcCall("patch.info", makeArgs());
	bool v = getBool(res, "dirty", false);
	if (res) json_decref(res);
	return v;
}
static int Rack_moduleCount(const ScriptRack* self) {
	RackWidget* rack = currentRackWidget();
	return rack ? (int) rack->getModules().size() : 0;
}
static int Rack_cableCount(const ScriptRack* self) {
	RackWidget* rack = currentRackWidget();
	return rack ? (int) rack->getCompleteCables().size() : 0;
}
static void Rack_savePatch(const ScriptRack* self) {
	json_t* args = makeArgs();
	json_t* res = rpcCall("patch.save", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Rack_savePatchAs(const ScriptRack* self, const std::string& path) {
	json_t* args = makeArgs();
	json_object_set_new(args, "path", json_string(path.c_str()));
	json_t* res = rpcCall("patch.save", args);
	json_decref(args);
	if (res) json_decref(res);
}
static json_t* presentationGet() {
	return rpcCall("presentation.get", makeArgs());
}
static void Rack_setPresentation(const ScriptRack* self, const std::string& script) {
	json_t* args = makeArgs();
	json_object_set_new(args, "script", json_string(script.c_str()));
	json_t* res = rpcCall("presentation.set", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Rack_setPresentationSource(const ScriptRack* self, const std::string& name, const std::string& source) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_object_set_new(args, "source", json_stringn(source.data(), source.size()));
	json_t* res = rpcCall("presentation.set", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Rack_clearPresentation(const ScriptRack* self) {
	json_t* res = rpcCall("presentation.clear", makeArgs());
	if (res) json_decref(res);
}
static bool Rack_hasPresentation(const ScriptRack* self) {
	json_t* res = presentationGet();
	bool v = getBool(res, "has", false);
	if (res) json_decref(res);
	return v;
}
static std::string Rack_presentationName(const ScriptRack* self) {
	json_t* res = presentationGet();
	std::string v = getString(res, "name", "");
	if (res) json_decref(res);
	return v;
}
static std::string Rack_presentationError(const ScriptRack* self) {
	json_t* res = presentationGet();
	std::string v = getString(res, "error", "");
	if (res) json_decref(res);
	return v;
}
static bool Rack_presentationActive(const ScriptRack* self) {
	json_t* res = presentationGet();
	bool v = getBool(res, "active", false);
	if (res) json_decref(res);
	return v;
}
static void Rack_setPresentationActive(const ScriptRack* self, bool active) {
	json_t* args = makeArgs();
	json_object_set_new(args, "active", json_boolean(active));
	json_t* res = rpcCall("presentation.setActive", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Rack_setPresentationValue(const ScriptRack* self, const std::string& name, double value) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_object_set_new(args, "value", json_real(value));
	json_t* res = rpcCall("presentation.setValue", args);
	json_decref(args);
	if (res) json_decref(res);
}
static double Rack_getPresentationValue(const ScriptRack* self, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_t* res = rpcCall("presentation.getValue", args);
	double v = res && json_is_number(res) ? json_number_value(res) : 0.0;
	if (res) json_decref(res);
	return v;
}
static std::string Rack_getPanelDesign(const ScriptRack* self, bool presentation, int64_t subpatchId) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string(presentation ? "presentation" : "panel"));
	json_object_set_new(args, "subpatchId", json_integer(presentation ? 0 : subpatchId));
	json_t* res = rpcCall("design.get", args);
	json_decref(args);
	if (!res)
		return "";
	std::string out;
	json_t* design = json_object_get(res, "design");
	if (design && json_is_object(design)) {
		char* s = json_dumps(design, JSON_COMPACT | JSON_ENCODE_ANY | JSON_REAL_PRECISION(9));
		if (s) {
			out = s;
			std::free(s);
		}
	}
	json_decref(res);
	return out;
}
static void Rack_setPanelDesign(const ScriptRack* self, bool presentation, int64_t subpatchId, const std::string& designJson) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string(presentation ? "presentation" : "panel"));
	json_object_set_new(args, "subpatchId", json_integer(presentation ? 0 : subpatchId));
	json_object_set_new(args, "design", json_stringn(designJson.data(), designJson.size()));
	json_t* res = rpcCall("design.set", args);
	json_decref(args);
	if (res)
		json_decref(res);
}
static void Rack_openPanelDesigner(const ScriptRack* self, bool presentation, int64_t subpatchId) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string(presentation ? "presentation" : "panel"));
	json_object_set_new(args, "subpatchId", json_integer(presentation ? 0 : subpatchId));
	json_t* res = rpcCall("designer.open", args);
	json_decref(args);
	if (res)
		json_decref(res);
}
static void Rack_closePanelDesigner(const ScriptRack* self) {
	json_t* res = rpcCall("designer.close", makeArgs());
	if (res)
		json_decref(res);
}
static bool Rack_designerActive(const ScriptRack* self) {
	json_t* res = rpcCall("designer.get", makeArgs());
	bool v = getBool(res, "active", false);
	if (res)
		json_decref(res);
	return v;
}
static bool quietDocCall(const std::string& method, json_t* args) {
	if (++gCallCount > kCallLimit) {
		raiseScriptError("Too many API calls in one script (limit " + std::to_string(kCallLimit) + ")");
		return false;
	}
	if (!gRt || !gRt->document)
		return false;
	json_t* resultJ = NULL;
	std::string err;
	bool ok = gRt->document->dispatchCall(method, args, gRt->privileged, &resultJ, &err);
	if (resultJ)
		json_decref(resultJ);
	return ok;
}
static bool Rack_setPresentationView(const ScriptRack* self, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_string(name.c_str()));
	bool ok = quietDocCall("presentation.setView", args);
	json_decref(args);
	return ok;
}
static bool Rack_setPanelView(const ScriptRack* self, int64_t subpatchId, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string("panel"));
	json_object_set_new(args, "subpatchId", json_integer(subpatchId));
	json_object_set_new(args, "name", json_string(name.c_str()));
	bool ok = quietDocCall("panels.setView", args);
	json_decref(args);
	return ok;
}
static int64_t Rack_focusSubpatchId(const ScriptRack* self) {
	json_t* res = rpcCall("view.get", makeArgs());
	int64_t focus = getInt(res, "focus", 0);
	if (res) json_decref(res);
	return focus;
}
static bool Rack_reloadPanels(const ScriptRack* self) {
	return quietDocCall("subpatches.reloadPanels", makeArgs());
}
static bool Rack_reloadPresentation(const ScriptRack* self) {
	return quietDocCall("presentation.reload", makeArgs());
}
static bool Rack_presentationOpenOnLoad(const ScriptRack* self) {
	json_t* res = presentationGet();
	bool v = getBool(res, "openOnLoad", false);
	if (res) json_decref(res);
	return v;
}
static bool Rack_setPresentationOpenOnLoad(const ScriptRack* self, bool openOnLoad) {
	json_t* args = makeArgs();
	json_object_set_new(args, "openOnLoad", json_boolean(openOnLoad));
	bool ok = quietDocCall("presentation.setOpenOnLoad", args);
	json_decref(args);
	return ok;
}
static std::string Rack_presentationView(const ScriptRack* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string("presentation"));
	json_object_set_new(args, "subpatchId", json_integer(0));
	json_t* res = rpcCall("panels.views", args);
	json_decref(args);
	std::string view = getString(res, "activeView", "");
	if (res) json_decref(res);
	return view;
}
static CScriptArray* Rack_presentationViews(const ScriptRack* self) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string("presentation"));
	json_object_set_new(args, "subpatchId", json_integer(0));
	json_t* res = rpcCall("panels.views", args);
	json_decref(args);
	json_t* viewsJ = (res && json_is_object(res)) ? json_object_get(res, "views") : NULL;
	CScriptArray* arr = stringArrayFromJson(viewsJ);
	if (res) json_decref(res);
	return arr;
}
static std::string Rack_panelView(const ScriptRack* self, int64_t subpatchId) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string("panel"));
	json_object_set_new(args, "subpatchId", json_integer(subpatchId));
	json_t* res = rpcCall("panels.views", args);
	json_decref(args);
	std::string view = getString(res, "activeView", "");
	if (res) json_decref(res);
	return view;
}
static CScriptArray* Rack_panelViews(const ScriptRack* self, int64_t subpatchId) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string("panel"));
	json_object_set_new(args, "subpatchId", json_integer(subpatchId));
	json_t* res = rpcCall("panels.views", args);
	json_decref(args);
	json_t* viewsJ = (res && json_is_object(res)) ? json_object_get(res, "views") : NULL;
	CScriptArray* arr = stringArrayFromJson(viewsJ);
	if (res) json_decref(res);
	return arr;
}
static std::string dumpResultJson(json_t* res) {
	if (!res)
		return "";
	char* s = json_dumps(res, JSON_COMPACT | JSON_ENCODE_ANY | JSON_REAL_PRECISION(9));
	if (!s)
		return "";
	std::string out(s);
	std::free(s);
	return out;
}
static std::string Rack_createPanelDesign(const ScriptRack* self, bool presentation, int64_t subpatchId, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string(presentation ? "presentation" : "panel"));
	json_object_set_new(args, "subpatchId", json_integer(presentation ? 0 : subpatchId));
	if (!name.empty())
		json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	json_t* res = rpcCall("design.create", args);
	json_decref(args);
	std::string out = dumpResultJson(res);
	if (res) json_decref(res);
	return out;
}
static std::string Rack_designOp(const ScriptRack* self, bool presentation, int64_t subpatchId,
                                 const std::string& op, const std::string& argsJson) {
	json_t* opArgs = NULL;
	if (!argsJson.empty()) {
		json_error_t jerr;
		opArgs = json_loads(argsJson.c_str(), 0, &jerr);
		if (!opArgs || !json_is_object(opArgs)) {
			if (opArgs)
				json_decref(opArgs);
			raiseScriptError("designOp argsJson must be a JSON object");
			return "";
		}
	}
	else {
		opArgs = json_object();
	}
	json_t* args = makeArgs();
	json_object_set_new(args, "target", json_string(presentation ? "presentation" : "panel"));
	json_object_set_new(args, "subpatchId", json_integer(presentation ? 0 : subpatchId));
	json_object_set_new(args, "op", json_stringn(op.data(), op.size()));
	json_object_set_new(args, "args", opArgs);
	json_t* res = rpcCall("design.op", args);
	json_decref(args);
	std::string out = dumpResultJson(res);
	if (res) json_decref(res);
	return out;
}
static ScriptCable Rack_connect(const ScriptRack* self, const ScriptPort& out, const ScriptPort& in) {
	ScriptCable c;
	if (out.isInput || !in.isInput) {
		raiseScriptError("connect() requires an output port followed by an input port");
		return c;
	}
	json_t* args = makeArgs();
	json_object_set_new(args, "outputModuleId", json_integer(out.moduleId));
	json_object_set_new(args, "outputId", json_integer(out.portId));
	json_object_set_new(args, "inputModuleId", json_integer(in.moduleId));
	json_object_set_new(args, "inputId", json_integer(in.portId));
	json_t* res = rpcCall("cables.connect", args);
	json_decref(args);
	if (res) { c = cableFromJson(res); json_decref(res); }
	return c;
}


////////////////////
// Scripts bindings
////////////////////


static CScriptArray* scriptsArray(const char* which) {
	json_t* res = rpcCall("scripts.list", makeArgs());
	json_t* listJ = (res && json_is_object(res)) ? json_object_get(res, which) : NULL;
	asUINT count = (listJ && json_is_array(listJ)) ? (asUINT) json_array_size(listJ) : 0;
	CScriptArray* arr = newArrayOfCount("ScriptInfo", count);
	if (!arr) {
		if (res) json_decref(res);
		return NULL;
	}
	for (asUINT i = 0; i < count; i++) {
		ScriptInfo s = infoFromJson(json_array_get(listJ, i));
		arraySetValue(arr, i, s);
	}
	if (res) json_decref(res);
	return arr;
}
static CScriptArray* Scripts_list(const Scripts* self) { return scriptsArray("user"); }
static CScriptArray* Scripts_examples(const Scripts* self) { return scriptsArray("examples"); }
static std::string Scripts_readInternal(const std::string& name, bool builtin) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_object_set_new(args, "builtin", json_boolean(builtin));
	json_t* res = rpcCall("scripts.read", args);
	json_decref(args);
	std::string source = getString(res, "source", "");
	if (res) json_decref(res);
	return source;
}
static std::string Scripts_read(const Scripts* self, const std::string& name) {
	return Scripts_readInternal(name, false);
}
static std::string Scripts_readExample(const Scripts* self, const std::string& name) {
	return Scripts_readInternal(name, true);
}
static void Scripts_write(const Scripts* self, const std::string& name, const std::string& source) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_object_set_new(args, "source", json_stringn(source.data(), source.size()));
	json_t* res = rpcCall("scripts.write", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Scripts_remove(const Scripts* self, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_t* res = rpcCall("scripts.remove", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Scripts_rename(const Scripts* self, const std::string& oldName, const std::string& newName) {
	json_t* args = makeArgs();
	json_object_set_new(args, "old", json_string(oldName.c_str()));
	json_object_set_new(args, "name", json_string(newName.c_str()));
	json_t* res = rpcCall("scripts.rename", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Scripts_copyExample(const Scripts* self, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_t* res = rpcCall("scripts.copyExample", args);
	json_decref(args);
	if (res) json_decref(res);
}
static std::string Scripts_duplicate(const Scripts* self, const std::string& name, bool builtin) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	json_object_set_new(args, "builtin", json_boolean(builtin));
	json_t* res = rpcCall("scripts.duplicate", args);
	json_decref(args);
	std::string out = rootStringValue(res);
	if (res) json_decref(res);
	return out;
}
static std::string Scripts_writeNew(const Scripts* self, const std::string& name, const std::string& source) {
	json_t* args = makeArgs();
	if (!name.empty())
		json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	json_object_set_new(args, "source", json_stringn(source.data(), source.size()));
	json_t* res = rpcCall("scripts.writeNew", args);
	json_decref(args);
	std::string out = rootStringValue(res);
	if (res) json_decref(res);
	return out;
}
static std::string Scripts_import(const Scripts* self, const std::string& path) {
	json_t* args = makeArgs();
	json_object_set_new(args, "path", json_stringn(path.data(), path.size()));
	json_t* res = rpcCall("scripts.import", args);
	json_decref(args);
	std::string out = rootStringValue(res);
	if (res) json_decref(res);
	return out;
}
static std::string Scripts_metadataJson(const Scripts* self) {
	json_t* res = rpcCall("scripts.metadata", makeArgs());
	std::string out = dumpResultJson(res);
	if (res) json_decref(res);
	return out;
}
static void Scripts_setMetadata(const Scripts* self, const std::string& name, const std::string& description,
                                const std::string& tags, bool favorite) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	json_object_set_new(args, "description", json_stringn(description.data(), description.size()));
	json_object_set_new(args, "tags", json_stringn(tags.data(), tags.size()));
	json_object_set_new(args, "favorite", json_boolean(favorite));
	json_t* res = rpcCall("scripts.setMetadata", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Scripts_setFavorite(const Scripts* self, const std::string& name, bool favorite) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	json_object_set_new(args, "favorite", json_boolean(favorite));
	json_t* res = rpcCall("scripts.setMetadata", args);
	json_decref(args);
	if (res) json_decref(res);
}
static CScriptArray* Scripts_recent(const Scripts* self) {
	json_t* res = rpcCall("scripts.recent", makeArgs());
	CScriptArray* arr = stringArrayFromJson(res);
	if (res) json_decref(res);
	return arr;
}
static CScriptArray* Scripts_favorites(const Scripts* self) {
	json_t* res = rpcCall("scripts.list", makeArgs());
	json_t* listJ = (res && json_is_object(res)) ? json_object_get(res, "user") : NULL;
	std::vector<ScriptInfo> items;
	if (listJ && json_is_array(listJ)) {
		size_t n = json_array_size(listJ);
		for (size_t i = 0; i < n; i++) {
			ScriptInfo info = infoFromJson(json_array_get(listJ, i));
			if (info.favorite)
				items.push_back(info);
		}
	}
	CScriptArray* arr = newArrayOfCount("ScriptInfo", (asUINT) items.size());
	if (!arr) {
		if (res) json_decref(res);
		return NULL;
	}
	for (size_t i = 0; i < items.size(); i++)
		arraySetValue(arr, (asUINT) i, items[i]);
	if (res) json_decref(res);
	return arr;
}
static bool Scripts_syncAttached(const Scripts* self, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	json_t* res = rpcCall("scripts.syncAttached", args);
	json_decref(args);
	bool ok = res != NULL;
	if (res) json_decref(res);
	return ok;
}
static std::string Scripts_saveAttachedAsTool(const Scripts* self, const std::string& name, const std::string& newName) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	if (!newName.empty())
		json_object_set_new(args, "newName", json_stringn(newName.data(), newName.size()));
	json_t* res = rpcCall("scripts.saveAttachedAsTool", args);
	json_decref(args);
	std::string created = getString(res, "created", "");
	if (res) json_decref(res);
	return created;
}
static CScriptArray* Scripts_attached(const Scripts* self) {
	json_t* res = rpcCall("scripts.listAttached", makeArgs());
	asUINT count = (res && json_is_array(res)) ? (asUINT) json_array_size(res) : 0;
	CScriptArray* arr = newArrayOfCount("ScriptInfo", count);
	if (!arr) {
		if (res) json_decref(res);
		return NULL;
	}
	for (asUINT i = 0; i < count; i++) {
		ScriptInfo s = infoFromJson(json_array_get(res, i));
		arraySetValue(arr, i, s);
	}
	if (res) json_decref(res);
	return arr;
}
static void Scripts_attach(const Scripts* self, const std::string& name, bool autorun, bool builtin) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_stringn(name.data(), name.size()));
	json_object_set_new(args, "autorun", json_boolean(autorun));
	json_object_set_new(args, "builtin", json_boolean(builtin));
	json_t* res = rpcCall("scripts.attach", args);
	json_decref(args);
	if (res) json_decref(res);
}
static void Scripts_detach(const Scripts* self, const std::string& name) {
	json_t* args = makeArgs();
	json_object_set_new(args, "name", json_string(name.c_str()));
	json_t* res = rpcCall("scripts.detach", args);
	json_decref(args);
	if (res) json_decref(res);
}


////////////////////
// Global functions
////////////////////


static void asPrintStr(const std::string& s) { writeLog(s); }
static void asPrintInt(int v) { writeLog(std::to_string(v)); }
static void asPrintInt64(int64_t v) { writeLog(std::to_string((long long) v)); }
static void asPrintUInt(unsigned int v) { writeLog(std::to_string(v)); }
static void asPrintDouble(double v) { char buf[64]; std::snprintf(buf, sizeof(buf), "%.6g", v); writeLog(buf); }
static void asPrintBool(bool v) { writeLog(v ? "true" : "false"); }
static void asWarn(const std::string& s) { writeLog("warning: " + s); }
static void asError(const std::string& s) { writeLog("error: " + s); }
static void asAssert(bool cond, const std::string& msg) {
	if (!cond)
		raiseScriptError(msg.empty() ? "Assertion failed" : ("Assertion failed: " + msg));
}
static void asAssert1(bool cond) { asAssert(cond, ""); }



static void printManifestEntries(json_t* filterObj, const std::string& query) {
	std::string q = query;
	std::transform(q.begin(), q.end(), q.begin(), [](unsigned char c) { return (char) std::tolower(c); });
	int shown = 0;
	size_t n = json_array_size(gApiManifestJ);
	for (size_t i = 0; i < n; i++) {
		json_t* e = json_array_get(gApiManifestJ, i);
		if (!e || !json_is_object(e))
			continue;
		std::string sig = getString(e, "signature", "");
		std::string desc = getString(e, "description", "");
		std::string name = getString(e, "name", "");
		if (!q.empty()) {
			std::string hay = name + " " + sig + " " + desc;
			std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) { return (char) std::tolower(c); });
			if (hay.find(q) == std::string::npos)
				continue;
		}
		std::string line = sig;
		if (!desc.empty())
			line += "\n    " + desc;
		writeLog(line);
		shown++;
		if (shown >= 80) {
			writeLog("... (more results, refine your query)");
			break;
		}
	}
	if (shown == 0)
		writeLog("No API entry matches \"" + query + "\"");
}
static void asHelp() {
	printManifestEntries(NULL, "");
}
static void asHelpQuery(const std::string& q) {
	printManifestEntries(NULL, q);
}


////////////////////
// Audio API (rack.audio)
////////////////////


static AudioAnalysis* scriptAudioManager() {
	if (!gRt || !gRt->document)
		return NULL;
	return gRt->document->audioAnalysis();
}


static bool audioConfigAllowed() {
	if (gRt && gRt->canvasHandle) {
		raiseScriptError("Audio source configuration is not allowed in draw callbacks");
		return false;
	}
	return true;
}


static ScriptAudioSource AudioAPI_source(const ScriptAudioFacade* self, const std::string& name, int64_t moduleId, int portId, const std::string& channelMode) {
	ScriptAudioSource s;
	if (!audioConfigAllowed())
		return s;
	AudioAnalysis* mgr = scriptAudioManager();
	if (!mgr) {
		raiseScriptError("No audio manager");
		return s;
	}
	std::string err;
	if (!mgr->createOrGetSource(name, moduleId, portId, channelMode, &err)) {
		raiseScriptError(err.empty() ? "Could not create audio source" : err);
		return s;
	}
	s.name = name;
	return s;
}


static ScriptAudioSource AudioAPI_sourceDefault(const ScriptAudioFacade* self, const std::string& name, int64_t moduleId, int portId) {
	return AudioAPI_source(self, name, moduleId, portId, "mono");
}


static bool AudioAPI_release(const ScriptAudioFacade* self, const std::string& name) {
	if (!audioConfigAllowed())
		return false;
	AudioAnalysis* mgr = scriptAudioManager();
	if (!mgr)
		return false;
	return mgr->releaseSource(name);
}


static bool AudioAPI_exists(const ScriptAudioFacade* self, const std::string& name) {
	AudioAnalysis* mgr = scriptAudioManager();
	if (!mgr)
		return false;
	return mgr->hasSource(name);
}


static int AudioAPI_sourceCount(const ScriptAudioFacade* self) {
	AudioAnalysis* mgr = scriptAudioManager();
	if (!mgr)
		return 0;
	return (int) mgr->listSources().size();
}


static std::string AudioSource_name(const ScriptAudioSource* self) {
	return self->name;
}


static bool AudioSource_exists(const ScriptAudioSource* self) {
	AudioAnalysis* mgr = scriptAudioManager();
	return mgr && mgr->hasSource(self->name);
}


static ScriptAudioSnapshot* AudioSource_snapshot(const ScriptAudioSource* self) {
	AudioAnalysis* mgr = scriptAudioManager();
	if (!mgr)
		return NULL;
	AudioSnapshotPtr snap = mgr->latest(self->name);
	if (!snap)
		return NULL;
	return new ScriptAudioSnapshot(snap);
}


static bool AudioSource_setWaveform(const ScriptAudioSource* self, int samples) {
	if (!audioConfigAllowed())
		return false;
	AudioAnalysis* mgr = scriptAudioManager();
	return mgr && mgr->setWaveform(self->name, samples);
}


static bool AudioSource_setLevels(const ScriptAudioSource* self) {
	if (!audioConfigAllowed())
		return false;
	AudioAnalysis* mgr = scriptAudioManager();
	return mgr && mgr->setLevels(self->name);
}


static bool AudioSource_setLoudness(const ScriptAudioSource* self) {
	if (!audioConfigAllowed())
		return false;
	AudioAnalysis* mgr = scriptAudioManager();
	return mgr && mgr->setLoudness(self->name);
}


static bool AudioSource_setSpectrum(const ScriptAudioSource* self, int fftSize, double smoothing) {
	if (!audioConfigAllowed())
		return false;
	AudioAnalysis* mgr = scriptAudioManager();
	return mgr && mgr->setSpectrum(self->name, fftSize, smoothing);
}


static bool AudioSource_setSpectrogram(const ScriptAudioSource* self, int fftSize, int columns, int rows, double smoothing) {
	if (!audioConfigAllowed())
		return false;
	AudioAnalysis* mgr = scriptAudioManager();
	return mgr && mgr->setSpectrogram(self->name, fftSize, columns, rows, smoothing);
}


static bool AudioSource_setStereo(const ScriptAudioSource* self) {
	if (!audioConfigAllowed())
		return false;
	AudioAnalysis* mgr = scriptAudioManager();
	return mgr && mgr->setStereo(self->name);
}


static bool AudioSource_resetIntegrated(const ScriptAudioSource* self) {
	if (!audioConfigAllowed())
		return false;
	AudioAnalysis* mgr = scriptAudioManager();
	return mgr && mgr->resetIntegrated(self->name);
}


static double audioSnapshotAgeMs(const ScriptAudioSnapshot* self) {
	if (!self || !self->snapshot)
		return 0.0;
	double age = (system::getTime() - self->snapshot->publishedAt) * 1000.0;
	return age > 0.0 ? age : 0.0;
}


static bool AudioSnapshot_valid(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->valid;
}


static bool AudioSnapshot_stale(const ScriptAudioSnapshot* self) {
	return audioSnapshotAgeMs(self) > 500.0;
}


static double AudioSnapshot_ageMs(const ScriptAudioSnapshot* self) {
	return audioSnapshotAgeMs(self);
}


static double AudioSnapshot_sequence(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (double) self->snapshot->sequence : 0.0;
}


static double AudioSnapshot_epoch(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (double) self->snapshot->epoch : 0.0;
}


static double AudioSnapshot_engineFrame(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (double) self->snapshot->engineFrame : 0.0;
}


static double AudioSnapshot_sampleRate(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (double) self->snapshot->sampleRate : 0.0;
}


static int AudioSnapshot_channels(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->channels : 0;
}


static double AudioSnapshot_droppedSamples(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (double) self->snapshot->droppedSamples : 0.0;
}


static double AudioSnapshot_discontinuity(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (double) self->snapshot->discontinuity : 0.0;
}


static std::string AudioSnapshot_error(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->error : "";
}


static std::string AudioSnapshot_sourceName(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->sourceName : "";
}


static bool AudioSnapshot_hasWaveform(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->hasWaveform;
}


static int AudioSnapshot_waveformCount(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (int) self->snapshot->waveformSize() : 0;
}


static double AudioSnapshot_waveformSample(const ScriptAudioSnapshot* self, int i) {
	if (!self || !self->snapshot || i < 0 || i >= (int) self->snapshot->waveformSize())
		return 0.0;
	return (double) self->snapshot->waveformAt((size_t) i);
}


static double AudioSnapshot_waveformRms(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->waveformRms : 0.0;
}


static double AudioSnapshot_waveformMin(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->waveformMin : 0.0;
}


static double AudioSnapshot_waveformMax(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->waveformMax : 0.0;
}


static double AudioSnapshot_waveformFrequencyHz(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->waveformFrequencyHz : 0.0;
}


static bool AudioSnapshot_waveformTriggerFound(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->waveformTriggerFound;
}


static bool AudioSnapshot_hasLevels(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->hasLevels;
}


static double AudioSnapshot_peak(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->peak : 0.0;
}


static double AudioSnapshot_peakDb(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->peakDb : -120.0;
}


static double AudioSnapshot_peakHoldDb(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->peakHoldDb : -120.0;
}


static double AudioSnapshot_rmsFastDb(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->rmsFastDb : -120.0;
}


static double AudioSnapshot_rmsSlowDb(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->rmsSlowDb : -120.0;
}


static bool AudioSnapshot_clipped(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->clipped;
}


static bool AudioSnapshot_hasLoudness(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->hasLoudness;
}


static double AudioSnapshot_momentaryLufs(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->momentaryLufs : -70.0;
}


static double AudioSnapshot_shortTermLufs(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->shortTermLufs : -70.0;
}


static double AudioSnapshot_integratedLufs(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->integratedLufs : -70.0;
}


static double AudioSnapshot_lufsRmsFastDb(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->lufsRmsFastDb : -120.0;
}


static double AudioSnapshot_lufsRmsSlowDb(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->lufsRmsSlowDb : -120.0;
}


static double AudioSnapshot_lufsPeakDb(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->lufsPeakDb : -120.0;
}


static bool AudioSnapshot_lufsClipped(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->lufsClipped;
}


static double AudioSnapshot_integratedDurationMs(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->integratedDurationMs : 0.0;
}


static double AudioSnapshot_integratedActiveBlocks(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (double) self->snapshot->integratedActiveBlocks : 0.0;
}


static double AudioSnapshot_integratedGatedBlocks(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (double) self->snapshot->integratedGatedBlocks : 0.0;
}


static bool AudioSnapshot_hasSpectrum(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->hasSpectrum;
}


static int AudioSnapshot_fftSize(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->fftSize : 0;
}


static int AudioSnapshot_binCount(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (int) self->snapshot->spectrumBinCount() : 0;
}


static double AudioSnapshot_binDb(const ScriptAudioSnapshot* self, int i) {
	if (!self || !self->snapshot || i < 0 || i >= (int) self->snapshot->spectrumBinCount())
		return -120.0;
	return (double) self->snapshot->spectrumDbAt((size_t) i);
}


static double AudioSnapshot_binHz(const ScriptAudioSnapshot* self, int i) {
	if (!self || !self->snapshot || i < 0 || i >= (int) self->snapshot->spectrumBinCount())
		return 0.0;
	return (double) self->snapshot->spectrumHzAt((size_t) i);
}


static double AudioSnapshot_spectrumPeakHz(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->peakHz : 0.0;
}


static double AudioSnapshot_spectrumPeakDb(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->spectrumPeakDb : -120.0;
}


static std::string AudioSnapshot_spectrumPeakNote(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->peakNote : "";
}


static bool AudioSnapshot_hasSpectrogram(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->hasSpectrogram;
}


static int AudioSnapshot_spectrogramColumns(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->spectrogramColumns : 0;
}


static int AudioSnapshot_spectrogramRows(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->spectrogramRows : 0;
}


static int AudioSnapshot_spectrogramFftSize(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->spectrogramFftSize : 0;
}


static double AudioSnapshot_spectrogramCellDb(const ScriptAudioSnapshot* self, int col, int row) {
	if (!self || !self->snapshot)
		return -120.0;
	const AudioSnapshot& s = *self->snapshot;
	return (double) s.spectrogramCell(col, row);
}


static int AudioSnapshot_spectrogramColumnWrite(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (int) self->snapshot->spectrogramColumnWrite : 0;
}


static double AudioSnapshot_spectrogramFrames(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? (double) self->snapshot->spectrogramFrames : 0.0;
}


static bool AudioSnapshot_hasStereo(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->hasStereo;
}


static bool AudioSnapshot_stereoAvailable(const ScriptAudioSnapshot* self) {
	return self && self->snapshot && self->snapshot->stereoAvailable;
}


static int AudioSnapshot_stereoPointCount(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->stereoPointCount : 0;
}


static double AudioSnapshot_pointX(const ScriptAudioSnapshot* self, int i) {
	if (!self || !self->snapshot || i < 0 || i >= (int) self->snapshot->stereoPointSize())
		return 0.0;
	return (double) self->snapshot->stereoXAt((size_t) i);
}


static double AudioSnapshot_pointY(const ScriptAudioSnapshot* self, int i) {
	if (!self || !self->snapshot || i < 0 || i >= (int) self->snapshot->stereoPointSize())
		return 0.0;
	return (double) self->snapshot->stereoYAt((size_t) i);
}


static double AudioSnapshot_correlation(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->correlation : 1.0;
}


static double AudioSnapshot_corrLow(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->correlationLow : 1.0;
}


static double AudioSnapshot_corrMid(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->correlationMid : 1.0;
}


static double AudioSnapshot_corrHigh(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->correlationHigh : 1.0;
}


static double AudioSnapshot_width(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->stereoWidth : 0.0;
}


static double AudioSnapshot_balance(const ScriptAudioSnapshot* self) {
	return self && self->snapshot ? self->snapshot->stereoBalance : 0.0;
}


static ScriptAudioFacade* Rack_audio(const ScriptRack* self) {
	return &gRt->audio;
}


////////////////////
// Engine registration
////////////////////


static void regMethod(const char* type, const char* decl, void* fn) {
	int r = gEngine->RegisterObjectMethod(type, decl, asFUNCTION(fn), asCALL_CDECL_OBJFIRST);
	if (r < 0) {
		std::fprintf(stderr, "rack-script-host: method reg failed %s %s (%d)\n", type, decl, r);
		std::exit(2);
	}
}

#define REG_METHOD(T, DECL, FN) checkReg(gEngine->RegisterObjectMethod(T, DECL, asFUNCTION(FN), asCALL_CDECL_OBJFIRST), DECL)


static void registerScriptApi() {
	// Value types
	registerValueType<ScriptModel>("ModelInfo");
	registerValueType<ScriptModule>("Module");
	registerValueType<ScriptParam>("Param");
	registerValueType<ScriptPort>("Port");
	registerValueType<ScriptCable>("Cable");
	registerValueType<ScriptSubpatch>("Subpatch");
	registerValueType<ScriptVirtualPort>("VirtualPort");
	registerValueType<ScriptInfo>("ScriptInfo");
	registerValueType<ScriptAudioSource>("AudioSource");
	checkReg(gEngine->RegisterObjectType("AudioAPI", 0, asOBJ_REF | asOBJ_NOCOUNT), "AudioAPI");
	checkReg(gEngine->RegisterObjectType("AudioSnapshot", 0, asOBJ_REF), "AudioSnapshot");
	checkReg(gEngine->RegisterObjectBehaviour("AudioSnapshot", asBEHAVE_ADDREF, "void f()", asFUNCTION(ScriptAudioSnapshotAddRef), asCALL_CDECL_OBJFIRST), "AudioSnapshot.addref");
	checkReg(gEngine->RegisterObjectBehaviour("AudioSnapshot", asBEHAVE_RELEASE, "void f()", asFUNCTION(ScriptAudioSnapshotRelease), asCALL_CDECL_OBJFIRST), "AudioSnapshot.release");

	// ModelInfo
	REG_METHOD("ModelInfo", "string get_plugin() const", ScriptModel_plugin);
	REG_METHOD("ModelInfo", "string get_brand() const", ScriptModel_brand);
	REG_METHOD("ModelInfo", "string get_slug() const", ScriptModel_slug);
	REG_METHOD("ModelInfo", "string get_name() const", ScriptModel_name);
	REG_METHOD("ModelInfo", "string get_fullName() const", ScriptModel_fullName);
	REG_METHOD("ModelInfo", "string get_description() const", ScriptModel_description);
	REG_METHOD("ModelInfo", "string get_tags() const", ScriptModel_tags);
	REG_METHOD("ModelInfo", "bool get_hidden() const", ScriptModel_hidden);
	REG_METHOD("ModelInfo", "Module create()", ScriptModel_create);
	REG_METHOD("ModelInfo", "Module createAt(double x, double y)", ScriptModel_createAt);

	// Module
	REG_METHOD("Module", "int64 get_id() const", ScriptModule_id);
	REG_METHOD("Module", "string get_plugin() const", ScriptModule_plugin);
	REG_METHOD("Module", "string get_brand() const", ScriptModule_brand);
	REG_METHOD("Module", "string get_slug() const", ScriptModule_slug);
	REG_METHOD("Module", "string get_name() const", ScriptModule_name);
	REG_METHOD("Module", "string get_fullName() const", ScriptModule_fullName);
	REG_METHOD("Module", "int64 get_subpatchId() const", ScriptModule_subpatchId);
	REG_METHOD("Module", "string get_subpatchName() const", ScriptModule_subpatchName);
	REG_METHOD("Module", "bool get_bypassed() const", ScriptModule_bypassed);
	REG_METHOD("Module", "int get_paramCount() const", ScriptModule_paramCount);
	REG_METHOD("Module", "int get_inputCount() const", ScriptModule_inputCount);
	REG_METHOD("Module", "int get_outputCount() const", ScriptModule_outputCount);
	REG_METHOD("Module", "double get_x() const", ScriptModule_x);
	REG_METHOD("Module", "double get_y() const", ScriptModule_y);
	REG_METHOD("Module", "bool get_hasNodalPos() const", ScriptModule_hasNodalPos);
	REG_METHOD("Module", "double get_nodalX() const", ScriptModule_nodalX);
	REG_METHOD("Module", "double get_nodalY() const", ScriptModule_nodalY);
	REG_METHOD("Module", "bool exists() const", ScriptModule_exists);
	REG_METHOD("Module", "Param param(const string &in name) const", ScriptModule_paramName);
	REG_METHOD("Module", "Param param(int index) const", ScriptModule_paramId);
	REG_METHOD("Module", "void setParam(const string &in name, double value) const", ScriptModule_setParamName);
	REG_METHOD("Module", "void setParam(int index, double value) const", ScriptModule_setParamId);
	REG_METHOD("Module", "double getParam(const string &in name) const", ScriptModule_getParamName);
	REG_METHOD("Module", "double getParam(int index) const", ScriptModule_getParamId);
	REG_METHOD("Module", "Port input(const string &in name) const", ScriptModule_inputName);
	REG_METHOD("Module", "Port input(int id) const", ScriptModule_inputId);
	REG_METHOD("Module", "Port output(const string &in name) const", ScriptModule_outputName);
	REG_METHOD("Module", "Port output(int id) const", ScriptModule_outputId);
	REG_METHOD("Module", "array<Param>@ params() const", ScriptModule_params);
	REG_METHOD("Module", "array<Port>@ inputs() const", ScriptModule_inputs);
	REG_METHOD("Module", "array<Port>@ outputs() const", ScriptModule_outputs);
	REG_METHOD("Module", "void setBypassed(bool bypassed) const", ScriptModule_setBypassed);
	REG_METHOD("Module", "void setPos(double x, double y) const", ScriptModule_setPos);
	REG_METHOD("Module", "void setNodalPos(double x, double y) const", ScriptModule_setNodalPos);
	REG_METHOD("Module", "void remove() const", ScriptModule_remove);
	REG_METHOD("Module", "void select() const", ScriptModule_select);
	REG_METHOD("Module", "bool monadIsLinked() const", ScriptModule_monadIsLinked);
	REG_METHOD("Module", "string monadId() const", ScriptModule_monadId);
	REG_METHOD("Module", "string monadName() const", ScriptModule_monadName);
	REG_METHOD("Module", "bool monadSetName(const string &in name) const", ScriptModule_monadSetName);
	REG_METHOD("Module", "int monadMemberCount() const", ScriptModule_monadMemberCount);
	REG_METHOD("Module", "bool monadSyncOutputs() const", ScriptModule_monadSyncOutputs);
	REG_METHOD("Module", "array<int>@ monadSharedParams() const", ScriptModule_monadSharedParams);
	REG_METHOD("Module", "bool monadIsParamShared(int paramId) const", ScriptModule_monadIsParamShared);
	REG_METHOD("Module", "bool monadSetParamShared(int paramId, bool shared) const", ScriptModule_monadSetParamShared);
	REG_METHOD("Module", "bool monadShareParam(int paramId) const", ScriptModule_monadShareParam);
	REG_METHOD("Module", "bool monadUnshareParam(int paramId) const", ScriptModule_monadUnshareParam);
	REG_METHOD("Module", "bool monadSetSyncOutputs(bool syncOutputs) const", ScriptModule_monadSetSyncOutputs);
	REG_METHOD("Module", "bool monadCreate() const", ScriptModule_monadCreate);
	REG_METHOD("Module", "bool monadJoin(const string &in id) const", ScriptModule_monadJoin);
	REG_METHOD("Module", "void monadUnlink() const", ScriptModule_monadUnlink);
	REG_METHOD("Module", "array<string>@ monadListGroups() const", ScriptModule_monadListGroups);
	REG_METHOD("Module", "int monadGroupMemberCount(const string &in id) const", ScriptModule_monadGroupMemberCount);
	REG_METHOD("Module", "array<int64>@ monadGroupMemberIds(const string &in id) const", ScriptModule_monadGroupMemberIds);

	// Param
	REG_METHOD("Param", "int64 get_moduleId() const", ScriptParam_moduleId);
	REG_METHOD("Param", "int get_id() const", ScriptParam_id);
	REG_METHOD("Param", "string get_name() const", ScriptParam_name);
	REG_METHOD("Param", "string get_label() const", ScriptParam_label);
	REG_METHOD("Param", "string get_displayValue() const", ScriptParam_displayValue);
	REG_METHOD("Param", "string get_unit() const", ScriptParam_unit);
	REG_METHOD("Param", "string get_description() const", ScriptParam_description);
	REG_METHOD("Param", "double get_value() const", ScriptParam_value);
	REG_METHOD("Param", "void set_value(double value)", ScriptParam_setValue);
	REG_METHOD("Param", "double get_scaledValue() const", ScriptParam_scaledValue);
	REG_METHOD("Param", "void set_scaledValue(double value)", ScriptParam_setScaled);
	REG_METHOD("Param", "double get_min() const", ScriptParam_min);
	REG_METHOD("Param", "double get_max() const", ScriptParam_max);
	REG_METHOD("Param", "double get_default() const", ScriptParam_default);
	REG_METHOD("Param", "bool exists() const", ScriptParam_exists);
	REG_METHOD("Param", "void reset() const", ScriptParam_reset);

	// Port
	REG_METHOD("Port", "int64 get_moduleId() const", ScriptPort_moduleId);
	REG_METHOD("Port", "int get_id() const", ScriptPort_id);
	REG_METHOD("Port", "bool get_isInput() const", ScriptPort_isInput);
	REG_METHOD("Port", "bool get_isOutput() const", ScriptPort_isOutput);
	REG_METHOD("Port", "string get_name() const", ScriptPort_name);
	REG_METHOD("Port", "string get_fullName() const", ScriptPort_fullName);
	REG_METHOD("Port", "bool get_connected() const", ScriptPort_connected);
	REG_METHOD("Port", "double get_voltage() const", ScriptPort_voltage);
	REG_METHOD("Port", "int get_channels() const", ScriptPort_channels);
	REG_METHOD("Port", "Cable connect(const Port &in other) const", ScriptPort_connect);
	REG_METHOD("Port", "void disconnect() const", ScriptPort_disconnect);
	REG_METHOD("Port", "array<Cable>@ cables() const", ScriptPort_cables);

	// Cable
	REG_METHOD("Cable", "int64 get_id() const", ScriptCable_id);
	REG_METHOD("Cable", "int64 get_outputModuleId() const", ScriptCable_outputModuleId);
	REG_METHOD("Cable", "int64 get_inputModuleId() const", ScriptCable_inputModuleId);
	REG_METHOD("Cable", "int get_outputId() const", ScriptCable_outputId);
	REG_METHOD("Cable", "int get_inputId() const", ScriptCable_inputId);
	REG_METHOD("Cable", "string get_color() const", ScriptCable_color);
	REG_METHOD("Cable", "Module get_outputModule() const", ScriptCable_outputModule);
	REG_METHOD("Cable", "Module get_inputModule() const", ScriptCable_inputModule);
	REG_METHOD("Cable", "Port get_outputPort() const", ScriptCable_outputPort);
	REG_METHOD("Cable", "Port get_inputPort() const", ScriptCable_inputPort);
	REG_METHOD("Cable", "void remove() const", ScriptCable_remove);

	// Subpatch
	REG_METHOD("Subpatch", "int64 get_id() const", ScriptSubpatch_id);
	REG_METHOD("Subpatch", "string get_name() const", ScriptSubpatch_name);
	REG_METHOD("Subpatch", "int64 get_parent() const", ScriptSubpatch_parent);
	REG_METHOD("Subpatch", "string get_color() const", ScriptSubpatch_color);
	REG_METHOD("Subpatch", "bool get_collapsed() const", ScriptSubpatch_collapsed);
	REG_METHOD("Subpatch", "int get_moduleCount() const", ScriptSubpatch_moduleCount);
	REG_METHOD("Subpatch", "int get_childCount() const", ScriptSubpatch_childCount);
	REG_METHOD("Subpatch", "bool get_hasPanel() const", ScriptSubpatch_hasPanel);
	REG_METHOD("Subpatch", "int get_panelHp() const", ScriptSubpatch_panelHp);
	REG_METHOD("Subpatch", "string get_panelName() const", ScriptSubpatch_panelName);
	REG_METHOD("Subpatch", "string get_panelError() const", ScriptSubpatch_panelError);
	REG_METHOD("Subpatch", "void setPanel(const string &in script) const", ScriptSubpatch_setPanel);
	REG_METHOD("Subpatch", "void setPanelSource(const string &in name, const string &in source) const", ScriptSubpatch_setPanelSource);
	REG_METHOD("Subpatch", "void clearPanel() const", ScriptSubpatch_clearPanel);
	REG_METHOD("Subpatch", "void setPanelHp(int hp) const", ScriptSubpatch_setPanelHp);
	REG_METHOD("Subpatch", "string get_panelView() const", ScriptSubpatch_panelView);
	REG_METHOD("Subpatch", "array<string>@ panelViews() const", ScriptSubpatch_panelViews);
	REG_METHOD("Subpatch", "bool setPanelView(const string &in name) const", ScriptSubpatch_setPanelView);
	REG_METHOD("Subpatch", "void setMacro(const string &in name, double value) const", ScriptSubpatch_setMacro);
	REG_METHOD("Subpatch", "double getMacro(const string &in name) const", ScriptSubpatch_getMacro);
	REG_METHOD("Subpatch", "void rename(const string &in name) const", ScriptSubpatch_rename);
	REG_METHOD("Subpatch", "void setColor(const string &in color) const", ScriptSubpatch_setColor);
	REG_METHOD("Subpatch", "void setCollapsed(bool collapsed) const", ScriptSubpatch_setCollapsed);
	REG_METHOD("Subpatch", "void focus() const", ScriptSubpatch_focus);
	REG_METHOD("Subpatch", "void ungroup() const", ScriptSubpatch_ungroup);
	REG_METHOD("Subpatch", "array<Module>@ modules() const", ScriptSubpatch_modules);
	REG_METHOD("Subpatch", "array<Subpatch>@ children() const", ScriptSubpatch_children);
	REG_METHOD("Subpatch", "array<VirtualPort>@ virtualPorts() const", ScriptSubpatch_virtualPorts);
	REG_METHOD("Subpatch", "void moveModule(const Module &in m) const", ScriptSubpatch_moveModule);

	// VirtualPort
	REG_METHOD("VirtualPort", "int64 get_id() const", ScriptVPort_id);
	REG_METHOD("VirtualPort", "int64 get_subpatchId() const", ScriptVPort_subpatchId);
	REG_METHOD("VirtualPort", "string get_name() const", ScriptVPort_name);
	REG_METHOD("VirtualPort", "bool get_isInput() const", ScriptVPort_isInput);
	REG_METHOD("VirtualPort", "int get_targetCount() const", ScriptVPort_targetCount);
	REG_METHOD("VirtualPort", "void rename(const string &in name) const", ScriptVPort_rename);
	REG_METHOD("VirtualPort", "void remove() const", ScriptVPort_remove);
	REG_METHOD("VirtualPort", "void addTarget(const Port &in p) const", ScriptVPort_addTarget);
	REG_METHOD("VirtualPort", "void removeTarget(const Port &in p) const", ScriptVPort_removeTarget);

	// ScriptInfo
	REG_METHOD("ScriptInfo", "string get_name() const", ScriptInfo_name);
	REG_METHOD("ScriptInfo", "string get_description() const", ScriptInfo_description);
	REG_METHOD("ScriptInfo", "string get_tags() const", ScriptInfo_tags);
	REG_METHOD("ScriptInfo", "bool get_builtin() const", ScriptInfo_builtin);
	REG_METHOD("ScriptInfo", "bool get_autorun() const", ScriptInfo_autorun);
	REG_METHOD("ScriptInfo", "bool get_enabled() const", ScriptInfo_enabled);
	REG_METHOD("ScriptInfo", "bool get_favorite() const", ScriptInfo_favorite);
	REG_METHOD("ScriptInfo", "bool get_inPatch() const", ScriptInfo_inPatch);
	REG_METHOD("ScriptInfo", "bool get_patchEnabled() const", ScriptInfo_patchEnabled);
	REG_METHOD("ScriptInfo", "bool get_patchAutorun() const", ScriptInfo_patchAutorun);
	REG_METHOD("ScriptInfo", "bool get_sourceDiffers() const", ScriptInfo_sourceDiffers);
	REG_METHOD("ScriptInfo", "bool get_hasOnTick() const", ScriptInfo_hasOnTick);
	REG_METHOD("ScriptInfo", "int get_tickErrorCount() const", ScriptInfo_tickErrorCount);
	REG_METHOD("ScriptInfo", "string get_lastError() const", ScriptInfo_lastError);
	REG_METHOD("ScriptInfo", "double get_modified() const", ScriptInfo_modified);

	// Audio API (rack.audio)
	REG_METHOD("AudioAPI", "AudioSource source(const string &in name, int64 moduleId, int portId, const string &in channelMode)", AudioAPI_source);
	REG_METHOD("AudioAPI", "AudioSource source(const string &in name, int64 moduleId, int portId)", AudioAPI_sourceDefault);
	REG_METHOD("AudioAPI", "bool release(const string &in name)", AudioAPI_release);
	REG_METHOD("AudioAPI", "bool exists(const string &in name)", AudioAPI_exists);
	REG_METHOD("AudioAPI", "int get_sourceCount() const", AudioAPI_sourceCount);

	REG_METHOD("AudioSource", "string get_name() const", AudioSource_name);
	REG_METHOD("AudioSource", "bool exists() const", AudioSource_exists);
	REG_METHOD("AudioSource", "AudioSnapshot@ snapshot() const", AudioSource_snapshot);
	REG_METHOD("AudioSource", "bool setWaveform(int samples)", AudioSource_setWaveform);
	REG_METHOD("AudioSource", "bool setLevels()", AudioSource_setLevels);
	REG_METHOD("AudioSource", "bool setLoudness()", AudioSource_setLoudness);
	REG_METHOD("AudioSource", "bool setSpectrum(int fftSize, double smoothing = 0.0)", AudioSource_setSpectrum);
	REG_METHOD("AudioSource", "bool setSpectrogram(int fftSize, int columns = 128, int rows = 64, double smoothing = 0.0)", AudioSource_setSpectrogram);
	REG_METHOD("AudioSource", "bool setStereo()", AudioSource_setStereo);
	REG_METHOD("AudioSource", "bool resetIntegrated()", AudioSource_resetIntegrated);

	REG_METHOD("AudioSnapshot", "bool get_valid() const", AudioSnapshot_valid);
	REG_METHOD("AudioSnapshot", "bool get_stale() const", AudioSnapshot_stale);
	REG_METHOD("AudioSnapshot", "double get_ageMs() const", AudioSnapshot_ageMs);
	REG_METHOD("AudioSnapshot", "double get_sequence() const", AudioSnapshot_sequence);
	REG_METHOD("AudioSnapshot", "double get_epoch() const", AudioSnapshot_epoch);
	REG_METHOD("AudioSnapshot", "double get_engineFrame() const", AudioSnapshot_engineFrame);
	REG_METHOD("AudioSnapshot", "double get_sampleRate() const", AudioSnapshot_sampleRate);
	REG_METHOD("AudioSnapshot", "int get_channels() const", AudioSnapshot_channels);
	REG_METHOD("AudioSnapshot", "double get_droppedSamples() const", AudioSnapshot_droppedSamples);
	REG_METHOD("AudioSnapshot", "double get_discontinuity() const", AudioSnapshot_discontinuity);
	REG_METHOD("AudioSnapshot", "string get_error() const", AudioSnapshot_error);
	REG_METHOD("AudioSnapshot", "string get_sourceName() const", AudioSnapshot_sourceName);
	REG_METHOD("AudioSnapshot", "bool get_hasWaveform() const", AudioSnapshot_hasWaveform);
	REG_METHOD("AudioSnapshot", "int get_waveformCount() const", AudioSnapshot_waveformCount);
	REG_METHOD("AudioSnapshot", "double waveformSample(int i) const", AudioSnapshot_waveformSample);
	REG_METHOD("AudioSnapshot", "double get_waveformRms() const", AudioSnapshot_waveformRms);
	REG_METHOD("AudioSnapshot", "double get_waveformMin() const", AudioSnapshot_waveformMin);
	REG_METHOD("AudioSnapshot", "double get_waveformMax() const", AudioSnapshot_waveformMax);
	REG_METHOD("AudioSnapshot", "double get_waveformFrequencyHz() const", AudioSnapshot_waveformFrequencyHz);
	REG_METHOD("AudioSnapshot", "bool get_waveformTriggerFound() const", AudioSnapshot_waveformTriggerFound);
	REG_METHOD("AudioSnapshot", "bool get_hasLevels() const", AudioSnapshot_hasLevels);
	REG_METHOD("AudioSnapshot", "double get_peak() const", AudioSnapshot_peak);
	REG_METHOD("AudioSnapshot", "double get_peakDb() const", AudioSnapshot_peakDb);
	REG_METHOD("AudioSnapshot", "double get_peakHoldDb() const", AudioSnapshot_peakHoldDb);
	REG_METHOD("AudioSnapshot", "double get_rmsFastDb() const", AudioSnapshot_rmsFastDb);
	REG_METHOD("AudioSnapshot", "double get_rmsSlowDb() const", AudioSnapshot_rmsSlowDb);
	REG_METHOD("AudioSnapshot", "bool get_clipped() const", AudioSnapshot_clipped);
	REG_METHOD("AudioSnapshot", "bool get_hasLoudness() const", AudioSnapshot_hasLoudness);
	REG_METHOD("AudioSnapshot", "double get_momentaryLufs() const", AudioSnapshot_momentaryLufs);
	REG_METHOD("AudioSnapshot", "double get_shortTermLufs() const", AudioSnapshot_shortTermLufs);
	REG_METHOD("AudioSnapshot", "double get_integratedLufs() const", AudioSnapshot_integratedLufs);
	REG_METHOD("AudioSnapshot", "double get_lufsRmsFastDb() const", AudioSnapshot_lufsRmsFastDb);
	REG_METHOD("AudioSnapshot", "double get_lufsRmsSlowDb() const", AudioSnapshot_lufsRmsSlowDb);
	REG_METHOD("AudioSnapshot", "double get_lufsPeakDb() const", AudioSnapshot_lufsPeakDb);
	REG_METHOD("AudioSnapshot", "bool get_lufsClipped() const", AudioSnapshot_lufsClipped);
	REG_METHOD("AudioSnapshot", "double get_integratedDurationMs() const", AudioSnapshot_integratedDurationMs);
	REG_METHOD("AudioSnapshot", "double get_integratedActiveBlocks() const", AudioSnapshot_integratedActiveBlocks);
	REG_METHOD("AudioSnapshot", "double get_integratedGatedBlocks() const", AudioSnapshot_integratedGatedBlocks);
	REG_METHOD("AudioSnapshot", "bool get_hasSpectrum() const", AudioSnapshot_hasSpectrum);
	REG_METHOD("AudioSnapshot", "int get_fftSize() const", AudioSnapshot_fftSize);
	REG_METHOD("AudioSnapshot", "int get_binCount() const", AudioSnapshot_binCount);
	REG_METHOD("AudioSnapshot", "double binDb(int i) const", AudioSnapshot_binDb);
	REG_METHOD("AudioSnapshot", "double binHz(int i) const", AudioSnapshot_binHz);
	REG_METHOD("AudioSnapshot", "double get_spectrumPeakHz() const", AudioSnapshot_spectrumPeakHz);
	REG_METHOD("AudioSnapshot", "double get_spectrumPeakDb() const", AudioSnapshot_spectrumPeakDb);
	REG_METHOD("AudioSnapshot", "string get_spectrumPeakNote() const", AudioSnapshot_spectrumPeakNote);
	REG_METHOD("AudioSnapshot", "bool get_hasSpectrogram() const", AudioSnapshot_hasSpectrogram);
	REG_METHOD("AudioSnapshot", "int get_spectrogramColumns() const", AudioSnapshot_spectrogramColumns);
	REG_METHOD("AudioSnapshot", "int get_spectrogramRows() const", AudioSnapshot_spectrogramRows);
	REG_METHOD("AudioSnapshot", "int get_spectrogramFftSize() const", AudioSnapshot_spectrogramFftSize);
	REG_METHOD("AudioSnapshot", "double spectrogramCellDb(int col, int row) const", AudioSnapshot_spectrogramCellDb);
	REG_METHOD("AudioSnapshot", "int get_spectrogramColumnWrite() const", AudioSnapshot_spectrogramColumnWrite);
	REG_METHOD("AudioSnapshot", "double get_spectrogramFrames() const", AudioSnapshot_spectrogramFrames);
	REG_METHOD("AudioSnapshot", "bool get_hasStereo() const", AudioSnapshot_hasStereo);
	REG_METHOD("AudioSnapshot", "bool get_stereoAvailable() const", AudioSnapshot_stereoAvailable);
	REG_METHOD("AudioSnapshot", "int get_stereoPointCount() const", AudioSnapshot_stereoPointCount);
	REG_METHOD("AudioSnapshot", "double stereoPointX(int i) const", AudioSnapshot_pointX);
	REG_METHOD("AudioSnapshot", "double stereoPointY(int i) const", AudioSnapshot_pointY);
	REG_METHOD("AudioSnapshot", "double get_correlation() const", AudioSnapshot_correlation);
	REG_METHOD("AudioSnapshot", "double get_corrLow() const", AudioSnapshot_corrLow);
	REG_METHOD("AudioSnapshot", "double get_corrMid() const", AudioSnapshot_corrMid);
	REG_METHOD("AudioSnapshot", "double get_corrHigh() const", AudioSnapshot_corrHigh);
	REG_METHOD("AudioSnapshot", "double get_width() const", AudioSnapshot_width);
	REG_METHOD("AudioSnapshot", "double get_balance() const", AudioSnapshot_balance);

	// Rack handle type
	checkReg(gEngine->RegisterObjectType("Rack", 0, asOBJ_REF | asOBJ_NOCOUNT), "Rack");
	REG_METHOD("Rack", "AudioAPI@ get_audio() const", Rack_audio);
	REG_METHOD("Rack", "array<ModelInfo>@ findModels(const string &in query) const", Rack_findModels);
	REG_METHOD("Rack", "array<ModelInfo>@ models() const", Rack_models);
	REG_METHOD("Rack", "Module addModule(const string &in model) const", Rack_addModule);
	REG_METHOD("Rack", "Module addModuleAt(const string &in model, double x, double y) const", Rack_addModuleAt);
	REG_METHOD("Rack", "Module addModuleIn(const string &in model, int64 subpatchId) const", Rack_addModuleIn);
	REG_METHOD("Rack", "Module addModulePlugin(const string &in plugin, const string &in slug) const", Rack_addModulePlugin);
	REG_METHOD("Rack", "array<Module>@ modules() const", Rack_modules);
	REG_METHOD("Rack", "array<Module>@ findModules(const string &in query) const", Rack_findModules);
	REG_METHOD("Rack", "Module module(int64 id) const", Rack_module);
	REG_METHOD("Rack", "array<Cable>@ cables() const", Rack_cables);
	REG_METHOD("Rack", "array<Subpatch>@ subpatches() const", Rack_subpatches);
	REG_METHOD("Rack", "Subpatch subpatch(int64 id) const", Rack_subpatch);
	REG_METHOD("Rack", "Subpatch group(array<int64>@ ids, const string &in name) const", Rack_group);
	REG_METHOD("Rack", "Subpatch groupSelection(const string &in name) const", Rack_groupSelection);
	REG_METHOD("Rack", "void select(const Module &in m) const", Rack_select);
	REG_METHOD("Rack", "void select(array<int64>@ ids) const", Rack_selectMany);
	REG_METHOD("Rack", "void selectAll() const", Rack_selectAll);
	REG_METHOD("Rack", "void deselectAll() const", Rack_deselectAll);
	REG_METHOD("Rack", "array<int64>@ selected() const", Rack_selected);
	REG_METHOD("Rack", "array<Module>@ selectedModules() const", Rack_selectedModules);
	REG_METHOD("Rack", "array<Subpatch>@ selectedSubpatches() const", Rack_selectedSubpatches);
	REG_METHOD("Rack", "array<int64>@ selectedSubpatchIds() const", Rack_selectedSubpatchIds);
	REG_METHOD("Rack", "int get_viewMode() const", Rack_viewMode);
	REG_METHOD("Rack", "void set_viewMode(int mode)", Rack_setViewMode);
	REG_METHOD("Rack", "string get_interface() const", Rack_interface);
	REG_METHOD("Rack", "string get_currentInterface() const", Rack_interface);
	REG_METHOD("Rack", "array<string>@ interfaces() const", Rack_interfaces);
	REG_METHOD("Rack", "bool navigate(const string &in target, const string &in tab = \"\", const string &in view = \"\", int page = -1, int64 subpatchId = 0, const string &in designerTarget = \"\") const", Rack_navigate);
	REG_METHOD("Rack", "bool setInterface(const string &in target) const", Rack_setInterface);
	REG_METHOD("Rack", "bool nextInterface() const", Rack_nextInterface);
	REG_METHOD("Rack", "bool prevInterface() const", Rack_prevInterface);
	REG_METHOD("Rack", "string screenshot(const string &in path = \"\") const", Rack_screenshot);
	REG_METHOD("Rack", "string patchThumbnail(const string &in path = \"\") const", Rack_patchThumbnail);
	REG_METHOD("Rack", "string selectionThumbnail(const string &in source = \"current\", const string &in path = \"\") const", Rack_selectionThumbnail);
	REG_METHOD("Rack", "array<string>@ listMonadGroups(const string &in query = \"\") const", Rack_listMonadGroups);
	REG_METHOD("Rack", "bool createMonad(int64 moduleId) const", Rack_createMonad);
	REG_METHOD("Rack", "bool createMonadFromSelection() const", Rack_createMonadFromSelection);
	REG_METHOD("Rack", "bool createMonadFromModules(array<int64>@ ids) const", Rack_createMonadFromModules);
	REG_METHOD("Rack", "bool joinMonad(int64 moduleId, const string &in monadId) const", Rack_joinMonad);
	REG_METHOD("Rack", "bool renameMonad(int64 moduleId, const string &in name) const", Rack_renameMonad);
	REG_METHOD("Rack", "bool unlinkMonad(int64 moduleId) const", Rack_unlinkMonad);
	REG_METHOD("Rack", "bool setMonadParamShared(int64 moduleId, int paramId, bool shared) const", Rack_setMonadParamShared);
	REG_METHOD("Rack", "bool setMonadSyncOutputs(int64 moduleId, bool enabled) const", Rack_setMonadSyncOutputs);
	REG_METHOD("Rack", "string monadInfo(int64 moduleId) const", Rack_monadInfo);
	REG_METHOD("Rack", "void focusSubpatch(int64 id) const", Rack_focusSubpatch);
	REG_METHOD("Rack", "void focusRoot() const", Rack_focusRoot);
	REG_METHOD("Rack", "void fitView() const", Rack_fitView);
	REG_METHOD("Rack", "string get_patchPath() const", Rack_patchPath);
	REG_METHOD("Rack", "bool get_dirty() const", Rack_dirty);
	REG_METHOD("Rack", "int get_moduleCount() const", Rack_moduleCount);
	REG_METHOD("Rack", "int get_cableCount() const", Rack_cableCount);
	REG_METHOD("Rack", "void savePatch() const", Rack_savePatch);
	REG_METHOD("Rack", "void savePatch(const string &in path) const", Rack_savePatchAs);
	REG_METHOD("Rack", "void setPresentation(const string &in script) const", Rack_setPresentation);
	REG_METHOD("Rack", "void setPresentationSource(const string &in name, const string &in source) const", Rack_setPresentationSource);
	REG_METHOD("Rack", "void clearPresentation() const", Rack_clearPresentation);
	REG_METHOD("Rack", "bool get_hasPresentation() const", Rack_hasPresentation);
	REG_METHOD("Rack", "string get_presentationName() const", Rack_presentationName);
	REG_METHOD("Rack", "string get_presentationError() const", Rack_presentationError);
	REG_METHOD("Rack", "bool get_presentationActive() const", Rack_presentationActive);
	REG_METHOD("Rack", "void set_presentationActive(bool active)", Rack_setPresentationActive);
	REG_METHOD("Rack", "void setPresentationValue(const string &in name, double value) const", Rack_setPresentationValue);
	REG_METHOD("Rack", "double getPresentationValue(const string &in name) const", Rack_getPresentationValue);
	REG_METHOD("Rack", "bool setPresentationView(const string &in name) const", Rack_setPresentationView);
	REG_METHOD("Rack", "bool setPanelView(int64 subpatchId, const string &in name) const", Rack_setPanelView);
	REG_METHOD("Rack", "int64 get_focusSubpatchId() const", Rack_focusSubpatchId);
	REG_METHOD("Rack", "bool reloadPanels() const", Rack_reloadPanels);
	REG_METHOD("Rack", "bool reloadPresentation() const", Rack_reloadPresentation);
	REG_METHOD("Rack", "bool getPresentationOpenOnLoad() const", Rack_presentationOpenOnLoad);
	REG_METHOD("Rack", "bool setPresentationOpenOnLoad(bool openOnLoad) const", Rack_setPresentationOpenOnLoad);
	REG_METHOD("Rack", "string getPresentationView() const", Rack_presentationView);
	REG_METHOD("Rack", "array<string>@ presentationViews() const", Rack_presentationViews);
	REG_METHOD("Rack", "string getPanelView(int64 subpatchId) const", Rack_panelView);
	REG_METHOD("Rack", "array<string>@ panelViews(int64 subpatchId) const", Rack_panelViews);
	REG_METHOD("Rack", "string createPanelDesign(bool presentation = true, int64 subpatchId = 0, const string &in name = \"\") const", Rack_createPanelDesign);
	REG_METHOD("Rack", "string designOp(bool presentation, int64 subpatchId, const string &in op, const string &in argsJson = \"\") const", Rack_designOp);
	REG_METHOD("Rack", "string getPanelDesign(bool presentation = true, int64 subpatchId = 0) const", Rack_getPanelDesign);
	REG_METHOD("Rack", "void setPanelDesign(bool presentation, int64 subpatchId, const string &in designJson) const", Rack_setPanelDesign);
	REG_METHOD("Rack", "void openPanelDesigner(bool presentation = true, int64 subpatchId = 0) const", Rack_openPanelDesigner);
	REG_METHOD("Rack", "void closePanelDesigner() const", Rack_closePanelDesigner);
	REG_METHOD("Rack", "bool get_designerActive() const", Rack_designerActive);
	REG_METHOD("Rack", "Cable connect(const Port &in outPort, const Port &in inPort) const", Rack_connect);

	// Scripts handle type
	checkReg(gEngine->RegisterObjectType("Scripts", 0, asOBJ_REF | asOBJ_NOCOUNT), "Scripts");
	REG_METHOD("Scripts", "array<ScriptInfo>@ list() const", Scripts_list);
	REG_METHOD("Scripts", "array<ScriptInfo>@ examples() const", Scripts_examples);
	REG_METHOD("Scripts", "string read(const string &in name) const", Scripts_read);
	REG_METHOD("Scripts", "string readExample(const string &in name) const", Scripts_readExample);
	REG_METHOD("Scripts", "void write(const string &in name, const string &in source) const", Scripts_write);
	REG_METHOD("Scripts", "void remove(const string &in name) const", Scripts_remove);
	REG_METHOD("Scripts", "void rename(const string &in oldName, const string &in newName) const", Scripts_rename);
	REG_METHOD("Scripts", "void copyExample(const string &in name) const", Scripts_copyExample);
	REG_METHOD("Scripts", "string duplicate(const string &in name, bool builtin = false) const", Scripts_duplicate);
	REG_METHOD("Scripts", "string writeNew(const string &in name, const string &in source) const", Scripts_writeNew);
	REG_METHOD("Scripts", "string importTool(const string &in path) const", Scripts_import);
	REG_METHOD("Scripts", "string metadataJson() const", Scripts_metadataJson);
	REG_METHOD("Scripts", "void setMetadata(const string &in name, const string &in description, const string &in tags, bool favorite) const", Scripts_setMetadata);
	REG_METHOD("Scripts", "void setFavorite(const string &in name, bool favorite) const", Scripts_setFavorite);
	REG_METHOD("Scripts", "array<string>@ recent() const", Scripts_recent);
	REG_METHOD("Scripts", "array<ScriptInfo>@ favorites() const", Scripts_favorites);
	REG_METHOD("Scripts", "array<ScriptInfo>@ attached() const", Scripts_attached);
	REG_METHOD("Scripts", "void attach(const string &in name, bool autorun = false, bool builtin = false) const", Scripts_attach);
	REG_METHOD("Scripts", "bool syncAttached(const string &in name) const", Scripts_syncAttached);
	REG_METHOD("Scripts", "string saveAttachedAsTool(const string &in name, const string &in newName = \"\") const", Scripts_saveAttachedAsTool);
	REG_METHOD("Scripts", "void detach(const string &in name) const", Scripts_detach);

	// Global properties: rack, scripts, state
	gRt->rackHandle = &gRt->rack;
	checkReg(gEngine->RegisterGlobalProperty("Rack@ rack", &gRt->rackHandle), "rack");
	gRt->scriptsHandle = &gRt->scripts;
	checkReg(gEngine->RegisterGlobalProperty("Scripts@ scripts", &gRt->scriptsHandle), "scripts");

	gState = CScriptDictionary::Create(gEngine);
	if (gState)
		gState->AddRef();
	gRt->stateHandle = gState;
	checkReg(gEngine->RegisterGlobalProperty("dictionary@ state", &gRt->stateHandle), "state");

	// Global functions
	checkReg(gEngine->RegisterGlobalFunction("void print(const string &in s)", asFUNCTION(asPrintStr), asCALL_CDECL), "print");
	checkReg(gEngine->RegisterGlobalFunction("void print(int v)", asFUNCTION(asPrintInt), asCALL_CDECL), "print");
	checkReg(gEngine->RegisterGlobalFunction("void print(int64 v)", asFUNCTION(asPrintInt64), asCALL_CDECL), "print");
	checkReg(gEngine->RegisterGlobalFunction("void print(uint v)", asFUNCTION(asPrintUInt), asCALL_CDECL), "print");
	checkReg(gEngine->RegisterGlobalFunction("void print(double v)", asFUNCTION(asPrintDouble), asCALL_CDECL), "print");
	checkReg(gEngine->RegisterGlobalFunction("void print(bool v)", asFUNCTION(asPrintBool), asCALL_CDECL), "print");
	checkReg(gEngine->RegisterGlobalFunction("void println(const string &in s)", asFUNCTION(asPrintStr), asCALL_CDECL), "println");
	checkReg(gEngine->RegisterGlobalFunction("void println(int v)", asFUNCTION(asPrintInt), asCALL_CDECL), "println");
	checkReg(gEngine->RegisterGlobalFunction("void println(int64 v)", asFUNCTION(asPrintInt64), asCALL_CDECL), "println");
	checkReg(gEngine->RegisterGlobalFunction("void println(uint v)", asFUNCTION(asPrintUInt), asCALL_CDECL), "println");
	checkReg(gEngine->RegisterGlobalFunction("void println(double v)", asFUNCTION(asPrintDouble), asCALL_CDECL), "println");
	checkReg(gEngine->RegisterGlobalFunction("void println(bool v)", asFUNCTION(asPrintBool), asCALL_CDECL), "println");
	checkReg(gEngine->RegisterGlobalFunction("void warn(const string &in s)", asFUNCTION(asWarn), asCALL_CDECL), "warn");
	checkReg(gEngine->RegisterGlobalFunction("void error(const string &in s)", asFUNCTION(asError), asCALL_CDECL), "error");
	checkReg(gEngine->RegisterGlobalFunction("void assert(bool cond)", asFUNCTION(asAssert1), asCALL_CDECL), "assert");
	checkReg(gEngine->RegisterGlobalFunction("void assert(bool cond, const string &in msg)", asFUNCTION(asAssert), asCALL_CDECL), "assert");
	checkReg(gEngine->RegisterGlobalFunction("void help()", asFUNCTION(asHelp), asCALL_CDECL), "help");
	checkReg(gEngine->RegisterGlobalFunction("void help(const string &in query)", asFUNCTION(asHelpQuery), asCALL_CDECL), "help");

	// Custom panel scripting API (Panel/Component/Macro/Canvas/events + helpers)
	panel::registerScriptApi(gEngine);
	gRt->panelHandle = NULL;
	checkReg(gEngine->RegisterGlobalProperty("Panel@ panel", &gRt->panelHandle), "panel");
	gRt->canvasHandle = NULL;
	checkReg(gEngine->RegisterGlobalProperty("Canvas@ canvas", &gRt->canvasHandle), "canvas");
}


////////////////////
// API manifest
////////////////////


static void MessageCallback(const asSMessageInfo* msg, void* param) {
	if (!msg)
		return;
	if (msg->type == asMSGTYPE_INFORMATION)
		return;
	std::string prefix = (msg->type == asMSGTYPE_WARNING) ? "warning: " : "";
	gMessages += prefix + std::string(msg->section ? msg->section : "") + ":" +
	             std::to_string(msg->row) + ":" + std::to_string(msg->col) + ": " +
	             std::string(msg->message ? msg->message : "") + "\n";
}


static std::string lookupDoc(const std::string& category, const std::string& name, const std::string& signature) {
	struct Entry { const char* key; const char* doc; };
	static const Entry docs[] = {
		{"print", "Print a value to the console output."},
		{"println", "Print a value followed by a newline."},
		{"warn", "Print a warning to the console."},
		{"error", "Print an error to the console."},
		{"help", "Show API help. Use help(\"query\") to filter."},
		{"assert", "Abort the script with an error if the condition is false."},
		{"rgba", "Create a #RRGGBBAA color string from 0..255 channels."},
		{"themeColor", "Return the current theme color as a hex string (text, muted, accent, panel, border, ...)."},
		{"keyCode", "Map a key name (\"a\", \"space\", \"enter\", \"left\", \"f1\", ...) to a GLFW key code."},
		{"hasShift", "True when the event modifiers include Shift."},
		{"hasCtrl", "True when the event modifiers include Ctrl/Cmd."},
		{"hasAlt", "True when the event modifiers include Alt/Option."},
		{"rack.findModels", "Search available module models. Query supports words and filters plugin:, tag:, slug:, name:."},
		{"rack.models", "List all available module models."},
		{"rack.addModule", "Create a module from a model query (e.g. \"Fundamental:VCO-1\" or \"VCO-1\")."},
		{"rack.addModuleAt", "Create a module at a Rack pixel position."},
		{"rack.addModuleIn", "Create a module inside a subpatch."},
		{"rack.addModulePlugin", "Create a module from explicit plugin and model slugs."},
		{"rack.modules", "List modules in the current patch."},
		{"rack.findModules", "Search modules in the current patch by model/plugin/name."},
		{"rack.module", "Get a module by its numeric id."},
		{"rack.cables", "List all cables in the current patch."},
		{"rack.subpatches", "List all subpatches."},
		{"rack.group", "Group modules (array of ids) into a new subpatch."},
		{"rack.groupSelection", "Group the current selection into a new subpatch."},
		{"rack.connect", "Connect an output port to an input port."},
		{"rack.select", "Select a module or array of module ids."},
		{"rack.selectAll", "Select all modules in the current view."},
		{"rack.deselectAll", "Clear module and subpatch selection."},
		{"rack.selected", "Return selected module ids."},
		{"rack.selectedModules", "Return selected module handles."},
		{"rack.selectedSubpatches", "Return selected subpatch handles."},
		{"rack.selectedSubpatchIds", "Return selected subpatch ids."},
		{"rack.savePatch", "Save the current patch (to its path or the given path)."},
		{"rack.setPresentation", "Attach a root patch presentation panel script (user script or bundled example)."},
		{"rack.setPresentationSource", "Attach a root patch presentation panel from inline AngelScript source."},
		{"rack.clearPresentation", "Remove the root patch presentation panel."},
		{"rack.hasPresentation", "True when the root patch has a presentation panel script."},
		{"rack.presentationName", "Display name of the presentation panel script."},
		{"rack.presentationError", "Last presentation panel build/runtime error, if any."},
		{"rack.presentationActive", "True when the Rack window is showing presentation mode; assign to show or hide it."},
		{"rack.setPresentationValue", "Set a presentation panel macro/component value by name (0..1)."},
		{"rack.getPresentationValue", "Get a presentation panel macro/component value by name."},
		{"rack.setPresentationView", "Switch the active presentation view/page by name."},
		{"rack.setPanelView", "Switch the active view/page of a group panel by name."},
		{"rack.getPresentationView", "Current active presentation view/page name."},
		{"rack.presentationViews", "List presentation view/page names."},
		{"rack.getPanelView", "Current active view/page name of a group panel."},
		{"rack.panelViews", "List view/page names of a group panel."},
		{"rack.getPresentationOpenOnLoad", "True when this patch opens presentation mode automatically on load."},
		{"rack.setPresentationOpenOnLoad", "Enable/disable automatic presentation mode on patch load (undoable, saved in patch)."},
		{"rack.reloadPanels", "Rebuild all custom panels and the root presentation panel."},
		{"rack.reloadPresentation", "Rebuild the root presentation panel only."},
		{"rack.get_focusSubpatchId", "Id of the subpatch currently focused in the view (0 = root)."},
		{"rack.createPanelDesign", "Create an empty WYSIWYG design for the presentation or group panel and return its JSON result."},
		{"rack.designOp", "Apply one WYSIWYG design operation (views, components, macros, bindings, assets, audio sources) with JSON arguments; returns result JSON."},
		{"rack.getPanelDesign", "Get the WYSIWYG design model JSON for the presentation (default) or a group panel."},
		{"rack.setPanelDesign", "Replace the WYSIWYG design model JSON (generates and persists the panel script)."},
		{"rack.openPanelDesigner", "Open the Panel Designer overlay for the presentation (default) or a group panel."},
		{"rack.closePanelDesigner", "Close the Panel Designer overlay."},
		{"rack.designerActive", "True when the Panel Designer overlay is open."},
		{"rack.interface", "Current top-level interface id (rack, nodal, split, presentation, presentation-split, designer, browser, script, settings, tips)."},
		{"rack.currentInterface", "Current top-level interface id (property form, because 'interface' is an AngelScript keyword)."},
		{"rack.interfaces", "List available top-level interface ids for navigation."},
		{"rack.navigate", "Navigate to an interface id/alias, or \"next\"/\"prev\", with optional script tab, presentation view, settings page, designer subpatch and designerTarget; returns true on success."},
		{"rack.setInterface", "Alias for navigate(target): switch to an interface id/alias."},
		{"rack.nextInterface", "Switch to the next available interface in the cycle."},
		{"rack.prevInterface", "Switch to the previous available interface in the cycle."},
		{"rack.screenshot", "Capture only the VCV Rack window as PNG, never the OS desktop. With no path returns base64 PNG data; with a path saves the PNG (privileged runs only) and returns the path."},
		{"rack.patchThumbnail", "Return a base64 PNG thumbnail of the current patch, or of a saved .vcv when path is given (privileged; reads the archive entry without loading the patch). Refused in panel callbacks."},
		{"rack.selectionThumbnail", "Return a base64 PNG thumbnail of the current selection, a .vcvs file (source \"file\", privileged), or clipboard selection JSON (source \"clipboard\", privileged). Refused in panel callbacks."},
		{"rack.listMonadGroups", "List monad group ids; optional query filters plugin/model/slug/name."},
		{"rack.createMonad", "Create a monad group for a module (empty shared-parameter mask by default)."},
		{"rack.createMonadFromSelection", "Create a monad from the current rack module selection (all selected modules must share one model)."},
		{"rack.createMonadFromModules", "Create a monad from an array of module ids (all modules must share one model); linked modules are moved into the new group."},
		{"rack.joinMonad", "Join a module to an existing same-model monad group by id."},
		{"rack.renameMonad", "Rename a monad group; empty name resets the generated name."},
		{"rack.unlinkMonad", "Unlink a module from its monad group; the group is removed when empty."},
		{"rack.setMonadParamShared", "Enable/disable sharing one parameter in a monad group (share auto-creates a group for an unlinked module and snapshots leader value)."},
		{"rack.setMonadSyncOutputs", "Enable/disable synchronized output mirroring for a module's monad group."},
		{"rack.monadInfo", "Return a JSON object describing a module's monad link, members, sharedParams and syncOutputs."},
		{"Module.monadIsLinked", "True when this module belongs to a monad group."},
		{"Module.monadId", "Monad group id of this module (empty if unlinked)."},
		{"Module.monadName", "Readable monad group name of this module (empty if unlinked)."},
		{"Module.monadSetName", "Rename this module's monad group; empty name resets to a generated name."},
		{"Module.monadMemberCount", "Number of modules in this module's monad group."},
		{"Module.monadSyncOutputs", "True when output synchronization is enabled for the monad group."},
		{"Module.monadSharedParams", "Array of parameter indices shared by the monad group."},
		{"Module.monadIsParamShared", "True when parameter paramId is shared by the monad group."},
		{"Module.monadSetParamShared", "Toggle sharing for one parameter (ON snapshots leader value; OFF stops propagation and keeps values)."},
		{"Module.monadShareParam", "Share parameter paramId with the monad group (creates a monad if unlinked)."},
		{"Module.monadUnshareParam", "Stop sharing parameter paramId with the monad group."},
		{"Module.monadSetSyncOutputs", "Enable/disable output synchronization for this module's monad group."},
		{"Module.monadCreate", "Create a new monad group containing this module (no shared parameters by default)."},
		{"Module.monadJoin", "Join this module to an existing same-model monad group id."},
		{"Module.monadUnlink", "Unlink this module from its monad group."},
		{"Module.monadListGroups", "List monad group ids for this module's model."},
		{"Module.monadGroupMemberCount", "Member count of a monad group id."},
		{"Module.monadGroupMemberIds", "Member module ids of a monad group id."},
		{"rack.findModels", "Search available module models."},
		{"Module.param", "Get a parameter by name or index."},
		{"Module.setParam", "Set a parameter value by name or index."},
		{"Module.getParam", "Get a parameter value by name or index."},
		{"Module.input", "Get an input port by name or index."},
		{"Module.output", "Get an output port by name or index."},
		{"Module.remove", "Remove this module and its cables."},
		{"Module.setPos", "Move the module in the Rack view (pixels)."},
		{"Module.setNodalPos", "Move the module in the Nodal view (pixels)."},
		{"Module.setBypassed", "Bypass or unbypass the module."},
		{"Param.set_value", "Set the raw parameter value (clamped to range)."},
		{"Param.set_scaledValue", "Set the parameter value from a 0..1 scaled value."},
		{"Port.connect", "Connect this output port to an input port (replaces existing input cable)."},
		{"Port.disconnect", "Disconnect all cables from this port."},
		{"Port.voltage", "Read the current voltage on this port."},
		{"Cable.remove", "Remove this cable."},
		{"Subpatch.rename", "Rename this subpatch."},
		{"Subpatch.focus", "Navigate into this subpatch."},
		{"Subpatch.ungroup", "Ungroup this subpatch."},
		{"Subpatch.moveModule", "Move a module into this subpatch."},
		{"Subpatch.setPanel", "Attach a custom AngelScript panel (user or example script) to this group."},
		{"Subpatch.setPanelSource", "Attach a custom panel from inline AngelScript source."},
		{"Subpatch.clearPanel", "Remove the custom panel from this group."},
		{"Subpatch.setPanelHp", "Set the panel width in HP (the panel script also sets p.hp)."},
		{"Subpatch.setMacro", "Set a panel macro/component value by name (0..1)."},
		{"Subpatch.getMacro", "Get a panel macro/component value by name."},
		{"Subpatch.hasPanel", "True when this group has a custom panel script."},
		{"Subpatch.panelHp", "Width of the custom panel in HP."},
		{"Subpatch.panelName", "Display name of the custom panel script."},
		{"Subpatch.panelError", "Last panel build/runtime error, if any."},
		{"Subpatch.get_panelView", "Current active view/page of this group panel."},
		{"Subpatch.panelViews", "List view/page names of this group panel."},
		{"Subpatch.setPanelView", "Switch the active view/page of this group panel by name."},
		{"Subpatch.addTarget", "Add a target port to this virtual port."},
		{"Panel.hp", "Panel width in HP (required in buildPanel for group panels; ignored for presentation panels)."},
		{"Panel.addView", "Add a named view/page during buildPanel (max 16 views)."},
		{"Panel.setView", "Switch the build or runtime active view by name (returns false if unknown)."},
		{"Panel.view", "Current active/build view name."},
		{"Panel.viewCount", "Number of views defined on the panel."},
		{"Panel.viewAt", "Name of the view at an index."},
		{"Panel.hasView", "True when the panel defines a view with this name."},
		{"Panel.renameView", "Rename a view during buildPanel and update component view/viewTarget references."},
		{"Panel.removeView", "Remove a view and its components during buildPanel (at least one view must remain)."},
		{"Panel.moveView", "Reorder a view during buildPanel."},
		{"Panel.duplicateView", "Duplicate a view and its components during buildPanel; returns the new view name."},
		{"Panel.isPresentation", "True when buildPanel is building the root patch full-surface presentation panel."},
		{"Panel.width", "Panel width in pixels (hp * 15 for group panels, full surface width for presentation panels)."},
		{"Panel.height", "Panel height in pixels (340 for group panels, full surface height for presentation panels)."},
		{"Panel.addKnob", "Add a knob component. value is normalized 0..1; bind it to a parameter or macro."},
		{"Panel.addSlider", "Add a vertical or horizontal slider component."},
		{"Panel.addButton", "Add a momentary button component (use onClick)."},
		{"Panel.addToggle", "Add a toggle component (value 0 or 1)."},
		{"Panel.addLabel", "Add a static text label."},
		{"Panel.addLed", "Add an indicator LED bound to a parameter or macro."},
		{"Panel.addMeter", "Add a level meter component."},
		{"Panel.addDisplay", "Add a numeric/parameter value display."},
		{"Panel.addCustom", "Add a custom component drawn and handled by script callbacks."},
		{"Panel.addImage", "Add a static image component using an embedded design asset id."},
		{"Panel.createImage", "Create an offscreen CanvasImage cache (name, width, height, draw callback) during buildPanel. Max 64 images, 4096 px dimension, 4 Mpx per image and 6 Mpx per panel."},
		{"Panel.drawMs", "Duration in milliseconds of the last completed panel draw (including nested image renders/callbacks); useful for benchmarking."},
		{"Panel.image", "Get an offscreen CanvasImage by name (NULL if absent)."},
		{"Panel.imageAt", "Get an offscreen CanvasImage by index."},
		{"Panel.imageCount", "Number of offscreen CanvasImages defined by the panel."},
		{"Panel.addFilmstrip", "Add a sprite-sheet image component using an embedded asset; behavior can be static/knob/slider/toggle/button."},
		{"Panel.addMacro", "Create a panel macro (virtual control) that can drive multiple parameters."},
		{"Panel.macro", "Get a macro by name."},
		{"Panel.component", "Get a component by name."},
		{"Component.bind", "Bind this component to a module parameter. moduleQuery matches name/slug/plugin:slug or id; min/max are scaled parameter range."},
		{"Component.bindId", "Bind this component to a module id parameter."},
		{"Component.bindParam", "Bind this component to the first module in the group exposing the parameter."},
		{"Component.bindMacro", "Bind this component's value to a panel macro."},
		{"Component.onDraw", "Draw callback name: void fn(Panel@ p, Canvas@ c, Component@ w)."},
		{"Component.onMouse", "Mouse callback name: bool fn(Panel@ p, Component@ w, MouseEvent@ e). Return true or set e.consumed."},
		{"Component.onKey", "Key callback name: bool fn(Panel@ p, Component@ w, KeyEvent@ e)."},
		{"Component.onText", "Text callback name: bool fn(Panel@ p, Component@ w, TextEvent@ e)."},
		{"Component.onWheel", "Wheel callback name: bool fn(Panel@ p, Component@ w, MouseEvent@ e)."},
		{"Component.onClick", "Click callback name: void fn(Panel@ p, Component@ w) or (Panel@ p, Component@ w, double value)."},
		{"Component.onChange", "Value change callback name: void fn(Panel@ p, Component@ w, double value)."},
		{"Component.value", "Normalized 0..1 value of the component. Setting it updates bindings and macros."},
		{"Component.label", "Visible label text."},
		{"Component.macro", "Name of the macro bound to this component, or empty."},
		{"Component.name", "Unique component name used by Subpatch.getMacro/setMacro and persistence."},
		{"Component.view", "View/page this component belongs to (empty when the panel has no views)."},
		{"Component.viewTarget", "Optional view name to switch to when this component is clicked (button/toggle)."},
		{"Component.asset", "Asset id used by image/filmstrip components."},
		{"Component.frames", "Number of frames used by a filmstrip component."},
		{"Component.columns", "Filmstrip grid columns."},
		{"Component.rows", "Filmstrip grid rows."},
		{"Component.behavior", "Filmstrip interaction behavior: static, knob, slider, toggle, button."},
		{"Component.fit", "Image fit mode: stretch, contain, cover."},
		{"Component.opacity", "Image/filmstrip opacity 0..1."},
		{"Component.invert", "Reverse filmstrip frame order when true."},
		{"Macro.name", "Macro name."},
		{"Macro.value", "Macro value 0..1; changing it drives all bound parameters."},
		{"Macro.bind", "Bind this macro to a module parameter (multiple bindings allowed)."},
		{"Macro.bindParam", "Bind this macro to the first module in the group/patch exposing the parameter."},
		{"Macro.set_value", "Set macro value (0..1) and propagate to bound parameters."},
		{"Path.commandCount", "Number of path commands currently stored."},
		{"Path.empty", "True when the path has no commands."},
		{"Path.reset", "Remove all commands and reuse the Path."},
		{"Path.moveTo", "Start a new subpath at x,y."},
		{"Path.lineTo", "Add a line segment to x,y."},
		{"Path.quadTo", "Add a quadratic Bezier segment with control cx,cy ending at x,y."},
		{"Path.cubicTo", "Add a cubic Bezier segment with controls c1,c2 ending at x,y."},
		{"Path.arc", "Add an arc around cx,cy from angle a0 to a1 (dir >= 0 clockwise)."},
		{"Path.closePath", "Close the current subpath."},
		{"Path.line", "Append a standalone line segment (MoveTo + LineTo)."},
		{"Path.rect", "Append a rectangle subpath."},
		{"Path.roundRect", "Append a rounded rectangle subpath (radius >= 0)."},
		{"Path.circle", "Append a bounded-polygon circle subpath (cheap tessellation)."},
		{"Path.addPolyline", "Batch-append a polyline from a flat array of x,y doubles (one call, optional close)."},
		{"Path.addLines", "Batch-append disjoint lines from a flat array of x1,y1,x2,y2 doubles (one call)."},
		{"CanvasImage.name", "Unique image name."},
		{"CanvasImage.width", "Image width in logical pixels."},
		{"CanvasImage.height", "Image height in logical pixels."},
		{"CanvasImage.onDraw", "Draw callback name: void fn(Panel@ p, Canvas@ c) or void fn(Canvas@ c); changing it invalidates the cache."},
		{"CanvasImage.dirty", "True when the image must be re-rendered on the next draw. Set true to invalidate; set false to cancel."},
		{"CanvasImage.valid", "True when a rendered framebuffer/texture is available."},
		{"CanvasImage.renderCount", "Number of times the draw callback has been rendered into the framebuffer."},
		{"CanvasImage.blitCount", "Number of times the cached texture has been blitted via drawImage/drawImageRegion."},
		{"CanvasImage.lastRenderMs", "Duration in milliseconds of the last offscreen framebuffer render."},
		{"CanvasImage.invalidate", "Mark the cached image dirty so its callback redraws on the next draw."},
		{"CanvasImage.resize", "Resize the logical dimensions (validated against image/panel limits), invalidate and recreate the framebuffer on next draw."},
		{"Canvas.drawImage", "Draw a cached CanvasImage (handle or name) at x,y with optional size, alpha and fit (stretch/contain/cover); renders its callback first when dirty."},
		{"Canvas.drawImageRegion", "Draw a source sub-rectangle of a cached CanvasImage into a target rectangle (alpha 0..1); enables sprite atlases/tiled caches."},
		{"Canvas.imageName", "Name of the CanvasImage whose draw callback is currently running (empty outside image callbacks)."},
		{"Canvas.textSpaced", "Draw text with letter spacing in one NanoVG text call (align 0/1/2 overrides horizontal and centers vertically)."},
		{"Canvas.textWidthSpaced", "Measure text width including letter spacing (cached)."},
		{"Canvas.fillPath", "Replay a Path once into NanoVG and fill it (optional color overrides current fill paint)."},
		{"Canvas.strokePath", "Replay a Path once into NanoVG and stroke it (optional color/width override current stroke paint)."},
		{"Canvas.drawPath", "Replay a Path into NanoVG for fill and again for stroke in one script call (optional colors/width override current paints)."},
		{"Canvas.fillRect", "Fill a rectangle using the current fill paint or an optional color."},
		{"Canvas.fillRoundRect", "Fill a rounded rectangle."},
		{"Canvas.fillCircle", "Fill a circle."},
		{"Canvas.strokeRect", "Stroke a rectangle."},
		{"Canvas.strokeRoundRect", "Stroke a rounded rectangle."},
		{"Canvas.strokeCircle", "Stroke a circle."},
		{"Canvas.line", "Draw a line segment."},
		{"Canvas.beginPath", "Begin a custom vector path (moveTo/lineTo/quadTo/cubicTo/arc/fill/stroke)."},
		{"Canvas.text", "Draw text. align: 0 left, 1 center, 2 right (default uses setTextAlign)."},
		{"Canvas.icon", "Draw a bundled Lucide icon by name."},
		{"Canvas.setFillLinear", "Set a linear gradient fill."},
		{"Canvas.setFillRadial", "Set a radial gradient fill."},
		{"Canvas.clipRect", "Clip subsequent drawing to a rectangle (use save/restore)."},
		{"Global.rgba", "Create a #RRGGBBAA color string from 0..255 channels."},
		{"Global.themeColor", "Return the current theme color as a hex string (text, muted, accent, panel, border, ...)."},
		{"Global.keyCode", "Map a key name (\"a\", \"space\", \"enter\", \"left\", \"f1\", ...) to a GLFW key code."},
		{"ModelInfo.create", "Create an instance of this model."},
		{"Scripts.list", "List user tools with metadata, patch status and capabilities."},
		{"Scripts.examples", "List bundled example tools with metadata and capabilities."},
		{"Scripts.read", "Read a user tool source."},
		{"Scripts.readExample", "Read a bundled example tool source."},
		{"Scripts.write", "Write (overwrite) a user tool source (privileged runs only)."},
		{"Scripts.remove", "Delete a user tool (privileged runs only)."},
		{"Scripts.rename", "Rename a user tool (privileged runs only)."},
		{"Scripts.copyExample", "Copy a bundled example into a unique user tool name (privileged runs only)."},
		{"Scripts.duplicate", "Duplicate a user tool or example under a unique user tool name; returns the created name."},
		{"Scripts.writeNew", "Write source to a new unique user tool derived from name; returns the created name."},
		{"Scripts.importTool", "Import an external .as file as a new unique user tool; returns the created name (privileged)."},
		{"Scripts.metadataJson", "Return the user tools metadata map (.script-meta.json) as JSON."},
		{"Scripts.setMetadata", "Set description, tags and favorite metadata for a tool (privileged runs only)."},
		{"Scripts.setFavorite", "Toggle the favorite flag of a tool while preserving its other metadata (privileged)."},
		{"Scripts.recent", "Return recently run/used tool names, newest first."},
		{"Scripts.favorites", "Return favorite user tools as ScriptInfo handles."},
		{"Scripts.attached", "List tools attached to the current patch with runtime state."},
		{"Scripts.attach", "Attach a tool or example to the current patch (privileged)."},
		{"Scripts.detach", "Detach a tool from the current patch (privileged)."},
		{"Scripts.syncAttached", "Refresh an attached patch script source from its user tool file (privileged)."},
		{"Scripts.saveAttachedAsTool", "Save an attached patch script as a new unique user tool and rename the attachment; returns the created name."},
		{"ScriptInfo.name", "Tool script filename."},
		{"ScriptInfo.description", "Tool description from metadata or first line comment."},
		{"ScriptInfo.tags", "Tool tags metadata."},
		{"ScriptInfo.builtin", "True for bundled example tools."},
		{"ScriptInfo.autorun", "True when the attached script is ticked every frame."},
		{"ScriptInfo.enabled", "True when the attached script is enabled (or the tool is listed)."},
		{"ScriptInfo.favorite", "True when the user tool is marked as favorite."},
		{"ScriptInfo.inPatch", "True when a script with this name is attached to the current patch."},
		{"ScriptInfo.patchEnabled", "True when the attached copy is enabled."},
		{"ScriptInfo.patchAutorun", "True when the attached copy has autorun enabled."},
		{"ScriptInfo.sourceDiffers", "True when the attached patch copy differs from the tool file on disk."},
		{"ScriptInfo.hasOnTick", "True when the source defines onTick."},
		{"ScriptInfo.tickErrorCount", "Consecutive tick errors for the attached copy."},
		{"ScriptInfo.lastError", "Last runtime error of the attached copy, if any."},
		{"ScriptInfo.modified", "File modification time."},
	};
	std::string key = category == "Rack" ? ("rack." + name) : (category + "." + name);
	if (category == "Global")
		key = name;
	std::string altKey;
	size_t getPos = key.find(".get_");
	size_t setPos = key.find(".set_");
	if (getPos != std::string::npos)
		altKey = key.substr(0, getPos + 1) + key.substr(getPos + 5);
	else if (setPos != std::string::npos)
		altKey = key.substr(0, setPos + 1) + key.substr(setPos + 5);
	for (const Entry& e : docs) {
		if (key == e.key || (!altKey.empty() && altKey == e.key))
			return e.doc;
	}
	for (const Entry& e : docs) {
		if (key.find(e.key) != std::string::npos)
			return e.doc;
	}
	if (signature.find("get_") != std::string::npos)
		return "";
	return "";
}


static void addManifestEntry(json_t* arr, const std::string& kind, const std::string& category,
                             const std::string& name, const std::string& signature, const std::string& description) {
	json_t* e = json_object();
	json_object_set_new(e, "kind", json_string(kind.c_str()));
	json_object_set_new(e, "category", json_string(category.c_str()));
	json_object_set_new(e, "name", json_string(name.c_str()));
	json_object_set_new(e, "signature", json_string(signature.c_str()));
	json_object_set_new(e, "description", json_string(description.c_str()));
	json_array_append_new(arr, e);
}


static void buildApiManifest() {
	if (gApiManifestJ)
		json_decref(gApiManifestJ);
	gApiManifestJ = json_array();
	// Global functions
	asUINT fnCount = gEngine->GetGlobalFunctionCount();
	for (asUINT i = 0; i < fnCount; i++) {
		asIScriptFunction* fn = gEngine->GetGlobalFunctionByIndex(i);
		if (!fn)
			continue;
		const char* name = fn->GetName();
		const char* decl = fn->GetDeclaration(false, false, true);
		if (!name || !decl)
			continue;
		addManifestEntry(gApiManifestJ, "function", "Global", name, decl, lookupDoc("Global", name, decl));
	}
	// Global properties
	asUINT propCount = gEngine->GetGlobalPropertyCount();
	for (asUINT i = 0; i < propCount; i++) {
		const char* name = NULL;
		int typeId = 0;
		if (gEngine->GetGlobalPropertyByIndex(i, &name, NULL, &typeId, NULL, NULL, NULL, NULL) < 0 || !name)
			continue;
		const char* typeDecl = gEngine->GetTypeDeclaration(typeId, true);
		std::string sig = std::string(typeDecl ? typeDecl : "?") + " " + name;
		std::string desc = std::string(name) == "rack" ? "Document facade: modules, cables, subpatches, view, patch." :
		                   std::string(name) == "scripts" ? "Script library repository." :
		                   std::string(name) == "state" ? "Persistent dictionary shared across console runs." : "";
		addManifestEntry(gApiManifestJ, "property", "Global", name, sig, desc);
	}
	// Object types and methods
	static const char* ourTypes[] = {"Module", "Param", "Port", "Cable", "Subpatch", "VirtualPort", "ModelInfo", "ScriptInfo", "Rack", "Scripts",
		"AudioAPI", "AudioSource", "AudioSnapshot",
		"Panel", "Component", "Macro", "CanvasImage", "Path", "Canvas", "MouseEvent", "KeyEvent", "TextEvent"};
	asUINT typeCount = gEngine->GetObjectTypeCount();
	for (asUINT i = 0; i < typeCount; i++) {
		asITypeInfo* ti = gEngine->GetObjectTypeByIndex(i);
		if (!ti)
			continue;
		const char* typeName = ti->GetName();
		bool isOurs = false;
		for (const char* t : ourTypes) {
			if (std::strcmp(typeName, t) == 0) {
				isOurs = true;
				break;
			}
		}
		if (!isOurs)
			continue;
		std::string category = typeName;
		addManifestEntry(gApiManifestJ, "type", category, typeName, std::string("class ") + typeName, "");
		asUINT methodCount = ti->GetMethodCount();
		for (asUINT j = 0; j < methodCount; j++) {
			asIScriptFunction* fn = ti->GetMethodByIndex(j, true);
			if (!fn)
				continue;
			const char* mname = fn->GetName();
			const char* decl = fn->GetDeclaration(true, false, true);
			if (!mname || !decl)
				continue;
			addManifestEntry(gApiManifestJ, "method", category, mname, decl, lookupDoc(category, mname, decl));
		}
	}
}


////////////////////
// Compilation / execution
////////////////////




static uint64_t hashSource(const std::string& s) {
	uint64_t h = 1469598103934665603ull;
	for (unsigned char c : s) {
		h ^= c;
		h *= 1099511628211ull;
	}
	return h;
}


static bool looksLikeDeclarations(const std::string& source) {
	// Simple tokenizer that skips comments and strings
	size_t i = 0, n = source.size();
	std::vector<std::string> tokens;
	bool lineStart = true;
	while (i < n) {
		char c = source[i];
		if (c == '/' && i + 1 < n && source[i + 1] == '/') {
			while (i < n && source[i] != '\n')
				i++;
			continue;
		}
		if (c == '/' && i + 1 < n && source[i + 1] == '*') {
			i += 2;
			while (i + 1 < n && !(source[i] == '*' && source[i + 1] == '/'))
				i++;
			i += 2;
			continue;
		}
		if (c == '"' || c == '\'') {
			char quote = c;
			i++;
			while (i < n && source[i] != quote) {
				if (source[i] == '\\' && i + 1 < n)
					i++;
				i++;
			}
			i++;
			tokens.push_back("<str>");
			lineStart = false;
			continue;
		}
		if (std::isalpha((unsigned char) c) || c == '_') {
			size_t start = i;
			while (i < n && (std::isalnum((unsigned char) source[i]) || source[i] == '_'))
				i++;
			std::string tok = source.substr(start, i - start);
			if (tok == "class" || tok == "namespace" || tok == "funcdef" || tok == "enum" || tok == "interface" || tok == "mixin")
				return true;
			static const char* typeKeywords[] = {"void", "int", "int64", "uint", "uint64", "float", "double", "bool", "string"};
			bool isType = false;
			for (const char* kw : typeKeywords) {
				if (tok == kw) { isType = true; break; }
			}
			if (isType) {
				// Look ahead for identifier + '(' => function definition
				size_t j = i;
				while (j < n && (source[j] == ' ' || source[j] == '\t'))
					j++;
				if (j < n && (std::isalpha((unsigned char) source[j]) || source[j] == '_')) {
					size_t idStart = j;
					while (j < n && (std::isalnum((unsigned char) source[j]) || source[j] == '_'))
						j++;
					size_t idEnd = j;
					while (j < n && (source[j] == ' ' || source[j] == '\t'))
						j++;
					if (j < n && source[j] == '(' && idEnd > idStart) {
						// Could be a function call with cast-like syntax? e.g. "int(x)" not valid statement.
						return true;
					}
				}
			}
			lineStart = false;
			continue;
		}
		if (c == ';' || c == '{' || c == '}')
			lineStart = true;
		else if (!std::isspace((unsigned char) c))
			lineStart = false;
		i++;
	}
	return false;
}


static asIScriptModule* buildModule(const std::string& moduleName, const std::string& filename,
                                    const std::string& source, std::string* error) {
	gMessages.clear();
	if (asIScriptModule* old = gEngine->GetModule(moduleName.c_str()))
		old->Discard();
	CScriptBuilder builder;
	int r = builder.StartNewModule(gEngine, moduleName.c_str());
	if (r < 0) {
		if (error)
			*error = "Could not create script module";
		return NULL;
	}
	r = builder.AddSectionFromMemory(filename.c_str(), source.c_str(), (unsigned int) source.size());
	if (r < 0) {
		if (error)
			*error = gMessages.empty() ? "Could not add script section" : gMessages;
		return NULL;
	}
	r = builder.BuildModule();
	if (r < 0) {
		if (error)
			*error = gMessages.empty() ? "Script compilation failed" : gMessages;
		if (asIScriptModule* mod = gEngine->GetModule(moduleName.c_str()))
			mod->Discard();
		return NULL;
	}
	return builder.GetModule();
}


static std::string wrapSource(const std::string& source) {
	return "void main() { " + source + "\n}";
}


static void LineCallback(asIScriptContext* ctx, void* param) {
	// Check every 16 lines. If the wall deadline is crossed, grant a one-time
	// grace window before suspending: this absorbs OS preemption/CPU contention
	// while still stopping runaway scripts quickly. Nested panel callbacks
	// (depth > 1) never get a grace window and cannot extend the outer deadline.
	if ((++gRt->lineCounter & 15) != 0)
		return;
	if (nowMs() >= gDeadlineMs) {
		if (gRt->panelCallbackDepth <= 1 && !gRt->timeoutGraceUsed) {
			gRt->timeoutGraceUsed = true;
			gDeadlineMs = nowMs() + 20;
		}
		else {
			gTimedOut = true;
			ctx->Suspend();
		}
	}
}


static std::string formatException(asIScriptContext* ctx, const std::string& filename) {
	std::string msg;
	int col = 0;
	const char* section = NULL;
	int line = ctx->GetExceptionLineNumber(&col, &section);
	const char* ex = ctx->GetExceptionString();
	msg = std::string(section ? section : filename.c_str()) + ":" + std::to_string(line) + ":" + std::to_string(col) + ": " +
	      (ex ? ex : "Script exception");
	asUINT stackSize = ctx->GetCallstackSize();
	for (asUINT i = 1; i < stackSize && i < 12; i++) {
		asIScriptFunction* fn = ctx->GetFunction(i);
		int fline = ctx->GetLineNumber(i);
		if (fn)
			msg += "\n  at " + std::string(fn->GetDeclaration(true, true, false)) + " (line " + std::to_string(fline) + ")";
	}
	return msg;
}


static const size_t kMaxPooledContexts = 8;


static asIScriptContext* acquireRuntimeContext() {
	if (gRt && !gRt->freeContexts.empty()) {
		asIScriptContext* ctx = gRt->freeContexts.front();
		gRt->freeContexts.pop_front();
		return ctx;
	}
	asIScriptContext* ctx = gEngine ? gEngine->CreateContext() : NULL;
	if (ctx)
		ctx->SetLineCallback(asFUNCTION(LineCallback), NULL, asCALL_CDECL);
	return ctx;
}


static void releaseRuntimeContext(asIScriptContext* ctx) {
	if (!ctx)
		return;
	if (gRt && gRt->freeContexts.size() < kMaxPooledContexts) {
		gRt->freeContexts.push_back(ctx);
		return;
	}
	ctx->Release();
}


static void unpreparePooledContexts(RuntimeState* st) {
	if (!st)
		return;
	for (asIScriptContext* ctx : st->freeContexts) {
		if (ctx && ctx->GetState() != asEXECUTION_ACTIVE)
			ctx->Unprepare();
	}
}


static void releaseAllRuntimeContexts(RuntimeState* st) {
	if (!st)
		return;
	for (asIScriptContext* ctx : st->freeContexts) {
		if (ctx) {
			if (ctx->GetState() != asEXECUTION_ACTIVE)
				ctx->Unprepare();
			ctx->Release();
		}
	}
	st->freeContexts.clear();
}


static bool executeFunction(asIScriptModule* mod, const std::string& entry, const std::string& filename,
                            int timeoutMs, std::string* error) {
	asIScriptFunction* func = mod->GetFunctionByName(entry.c_str());
	if (!func) {
		if (error)
			*error = "Entry function not found: " + entry;
		return false;
	}
	gCallCount = 0;
	gLogBytes = 0;
	gLogTruncated = false;
	gTimedOut = false;
	gRt->lineCounter = 0;
	gRt->timeoutGraceUsed = false;
	size_t failuresBefore = gRt->memory.failures.load(std::memory_order_relaxed);
	int64_t budget = timeoutMs > 150 ? timeoutMs - 100 : timeoutMs;
	gDeadlineMs = nowMs() + std::max<int64_t>(5, budget);

	asIScriptContext* ctx = acquireRuntimeContext();
	if (!ctx) {
		if (error)
			*error = "Could not create script context";
		return false;
	}
	int r = ctx->Prepare(func);
	if (r < 0) {
		ctx->Release();
		if (error)
			*error = "Could not prepare script function";
		return false;
	}
	r = ctx->Execute();
	if (r == asEXECUTION_FINISHED && !gTimedOut) {
		releaseRuntimeContext(ctx);
		return true;
	}
	if (r == asEXECUTION_SUSPENDED || gTimedOut) {
		if (error)
			*error = "Script execution timed out";
		ctx->Release();
		return false;
	}
	if (r == asEXECUTION_EXCEPTION) {
		std::string msg = formatException(ctx, filename);
		if (gRt->memory.failures.load(std::memory_order_relaxed) > failuresBefore)
			msg += "\n  (script memory limit exceeded: " + std::to_string(kMemoryLimitBytes / (1024 * 1024)) + " MB)";
		if (error)
			*error = msg;
		ctx->Release();
		return false;
	}
	if (r == asEXECUTION_ABORTED) {
		if (error)
			*error = "Script execution aborted";
		ctx->Release();
		return false;
	}
	if (error)
		*error = "Script execution failed";
	ctx->Release();
	return false;
}


static bool runScriptRequest(const std::string& source, const std::string& filename, const std::string& mode,
                             int timeoutMs, std::string* error) {
	gMessages.clear();
	bool consoleMode = (mode == "console");
	bool isEvent = (mode == "event");

	if (consoleMode) {
		bool wrap = !looksLikeDeclarations(source);
		std::string moduleName = "console_" + std::to_string(++gConsoleCounter);
		std::string src = wrap ? wrapSource(source) : source;
		std::string buildErr;
		asIScriptModule* mod = buildModule(moduleName, filename.empty() ? "console" : filename, src, &buildErr);
		if (!mod) {
			if (error)
				*error = buildErr;
			return false;
		}
		std::string entry;
		if (mod->GetFunctionByName("main"))
			entry = "main";
		else if (mod->GetFunctionByName("onLoad"))
			entry = "onLoad";
		bool ok = true;
		if (!entry.empty()) {
			ok = executeFunction(mod, entry, filename.empty() ? "console" : filename, timeoutMs, error);
		}
		else if (!wrap) {
			writeLog("No main() or onLoad() function in script snippet.");
		}
		if (asIScriptModule* m = gEngine->GetModule(moduleName.c_str()))
			m->Discard();
		if ((++gConsoleCounter % 8) == 0)
			gEngine->GarbageCollect(asGC_FULL_CYCLE);
		return ok;
	}

	std::string key = filename.empty() ? std::string("<script>") : filename;
	std::string moduleName = "script_" + std::to_string(hashSource(key) & 0x7fffffffffffffffULL);
	// Never retain a full copy of the previous script source outside the
	// AngelScript memory budget; hashing is negligible compared to compiling.
	uint64_t sourceHash = hashSource(source);
	auto it = gModuleCache.find(key);
	asIScriptModule* mod = NULL;
	bool wrapped = true;
	bool wrap = false;
	if (it != gModuleCache.end() && it->second.hash == sourceHash) {
		mod = gEngine->GetModule(it->second.moduleName.c_str());
		if (mod) {
			wrapped = it->second.wrapped;
			wrap = wrapped;
			it->second.lastUsed = ++gModuleUseCounter;
		}
	}
	if (!mod) {
		wrap = !looksLikeDeclarations(source);
		wrapped = wrap;
		std::string buildErr;
		if (wrap) {
			std::string src = wrapSource(source);
			mod = buildModule(moduleName, filename, src, &buildErr);
			if (!mod) {
				adjustWrappedDiagnostics(buildErr);
				if (error)
					*error = buildErr;
				return false;
			}
		}
		else {
			mod = buildModule(moduleName, filename, source, &buildErr);
			if (!mod) {
				// Maybe it was actually a statement snippet despite the heuristic
				std::string src = wrapSource(source);
				mod = buildModule(moduleName, filename, src, &buildErr);
				if (!mod) {
					adjustWrappedDiagnostics(buildErr);
					if (error)
						*error = buildErr;
					return false;
				}
				wrapped = true;
			}
		}
		ModuleCacheEntry entry;
		entry.hash = sourceHash;
		entry.wrapped = wrapped;
		entry.moduleName = moduleName;
		entry.lastUsed = ++gModuleUseCounter;
		gModuleCache[key] = entry;
		// Evict oldest if needed
		if (gModuleCache.size() > 32) {
			auto oldest = gModuleCache.begin();
			for (auto ci = gModuleCache.begin(); ci != gModuleCache.end(); ++ci) {
				if (ci->first == key)
					continue;
				if (oldest->first == key || ci->second.lastUsed < oldest->second.lastUsed)
					oldest = ci;
			}
			if (oldest != gModuleCache.end() && oldest->first != key) {
				if (asIScriptModule* oldMod = gEngine->GetModule(oldest->second.moduleName.c_str()))
					oldMod->Discard();
				gModuleCache.erase(oldest);
			}
		}
	}

	std::string entry;
	if (isEvent) {
		if (mod->GetFunctionByName("onTick"))
			entry = "onTick";
	}
	else if (mod->GetFunctionByName("main"))
		entry = "main";
	else if (mod->GetFunctionByName("onLoad"))
		entry = "onLoad";
	if (entry.empty()) {
		if (isEvent)
			return true;
		// Event-only scripts are valid to enable/validate even without main()/onLoad().
		if (!wrap && mod->GetFunctionByName("onTick"))
			return true;
		// A script file with top-level statements is handled by wrapping
		if (!wrap) {
			std::string src = wrapSource(source);
			std::string buildErr;
			mod = buildModule(moduleName, filename, src, &buildErr);
			if (!mod) {
				adjustWrappedDiagnostics(buildErr);
				if (error)
					*error = buildErr;
				return false;
			}
			ModuleCacheEntry& ce = gModuleCache[key];
			ce.hash = sourceHash;
			ce.wrapped = true;
			ce.moduleName = moduleName;
			ce.lastUsed = ++gModuleUseCounter;
			entry = "main";
		}
		else {
			writeLog("No main() or onLoad() function in script.");
			return true;
		}
	}
	bool ok = executeFunction(mod, entry, filename, timeoutMs, error);
	if ((gModuleUseCounter % 16) == 0)
		gEngine->GarbageCollect(asGC_ONE_STEP);
	return ok;
}


////////////////////
// ScriptRuntime
////////////////////


struct ScriptRuntime::Internal {
	RuntimeState state;
	bool initialized = false;
	DebugState debug;
};


////////////////////
// Panel script callbacks
////////////////////


static bool panelTypeIdMatch(int actual, const char* decl) {
	int expected = gEngine->GetTypeIdByDecl(decl);
	if (expected < 0)
		return false;
	const int mask = ~(asTYPEID_OBJHANDLE | asTYPEID_HANDLETOCONST);
	return (actual & mask) == (expected & mask);
}


static asIScriptFunction* findPanelFn(asIScriptModule* mod, const std::string& name,
                                      std::initializer_list<const char*> params, bool* boolRet) {
	if (boolRet)
		*boolRet = false;
	if (!mod)
		return NULL;
	for (asUINT i = 0; i < mod->GetFunctionCount(); i++) {
		asIScriptFunction* fn = mod->GetFunctionByIndex(i);
		if (!fn || name != fn->GetName())
			continue;
		if (fn->GetParamCount() != params.size())
			continue;
		bool ok = true;
		size_t idx = 0;
		for (const char* decl : params) {
			int tid = 0;
			asDWORD flags = 0;
			if (fn->GetParam(idx, &tid, &flags) < 0 || !panelTypeIdMatch(tid, decl)) {
				ok = false;
				break;
			}
			idx++;
		}
		if (!ok)
			continue;
		int ret = fn->GetReturnTypeId();
		if (gRt->boolTypeId < 0)
			gRt->boolTypeId = gEngine->GetTypeIdByDecl("bool");
		bool isBool = (ret == gRt->boolTypeId);
		bool isVoid = (ret == asTYPEID_VOID);
		if (!isBool && !isVoid)
			continue;
		if (boolRet)
			*boolRet = isBool;
		return fn;
	}
	return NULL;
}


static void evictPanelModule(RuntimeState* st, const std::string& moduleName) {
	if (!st || moduleName.empty())
		return;
	st->panelModules.erase(moduleName);
	if (st->panelModuleLastName == moduleName) {
		st->panelModuleLastName.clear();
		st->panelModuleLast = NULL;
	}
}


static void clearPanelRuntimeCaches(RuntimeState* st) {
	if (!st)
		return;
	st->panelModules.clear();
	st->panelModuleLastName.clear();
	st->panelModuleLast = NULL;
}


static uint64_t panelCallbackKey(const std::string& name, const char* sig) {
	uint64_t h = 1469598103934665603ull;
	for (size_t i = 0; i < name.size(); i++) {
		h ^= (uint8_t) name[i];
		h *= 1099511628211ull;
	}
	h ^= 0x1f;
	h *= 1099511628211ull;
	if (sig) {
		for (const char* s = sig; *s; s++) {
			h ^= (uint8_t) *s;
			h *= 1099511628211ull;
		}
	}
	return h;
}


static RuntimeState::PanelModuleState* findPanelModuleState(asIScriptModule* mod, const std::string& moduleName) {
	if (!gRt || !mod)
		return NULL;
	auto it = gRt->panelModules.find(moduleName);
	if (it == gRt->panelModules.end())
		return NULL;
	RuntimeState::PanelModuleState& state = it->second;
	if (state.module != mod) {
		state.module = mod;
		state.generation = ++gRt->panelGenerationCounter;
		state.fns.clear();
	}
	return &state;
}


static asIScriptFunction* findPanelFnCached(asIScriptModule* mod, const std::string& moduleName,
                                            const std::string& name, const char* sig,
                                            std::initializer_list<const char*> params, bool* boolRet) {
	if (boolRet)
		*boolRet = false;
	if (!mod || !gRt)
		return NULL;
	RuntimeState::PanelModuleState* state = findPanelModuleState(mod, moduleName);
	if (!state) {
		RuntimeState::PanelModuleState& created = gRt->panelModules[moduleName];
		created.module = mod;
		created.generation = ++gRt->panelGenerationCounter;
		created.fns.clear();
		state = &created;
	}
	uint64_t key = panelCallbackKey(name, sig);
	auto it = state->fns.find(key);
	if (it != state->fns.end() && it->second.generation == state->generation &&
	    it->second.name == name && it->second.sig == (sig ? sig : "")) {
		if (boolRet)
			*boolRet = it->second.boolRet;
		return it->second.fn;
	}
	bool br = false;
	asIScriptFunction* fn = findPanelFn(mod, name, params, &br);
	RuntimeState::CachedPanelFn entry;
	entry.fn = fn;
	entry.boolRet = br;
	entry.generation = state->generation;
	entry.name = name;
	entry.sig = sig ? sig : "";
	state->fns[key] = entry;
	if (boolRet)
		*boolRet = br;
	return fn;
}


static asIScriptModule* getPanelModule(const std::string& moduleName) {
	if (!gEngine || !gRt)
		return NULL;
	if (gRt->panelModuleLast && gRt->panelModuleLastName == moduleName)
		return gRt->panelModuleLast;
	auto it = gRt->panelModules.find(moduleName);
	if (it != gRt->panelModules.end() && it->second.module) {
		gRt->panelModuleLastName = moduleName;
		gRt->panelModuleLast = it->second.module;
		return it->second.module;
	}
	asIScriptModule* mod = gEngine->GetModule(moduleName.c_str());
	if (!mod) {
		if (it != gRt->panelModules.end())
			gRt->panelModules.erase(it);
		return NULL;
	}
	RuntimeState::PanelModuleState& state = gRt->panelModules[moduleName];
	if (state.module != mod) {
		state.module = mod;
		state.generation = ++gRt->panelGenerationCounter;
		state.fns.clear();
	}
	gRt->panelModuleLastName = moduleName;
	gRt->panelModuleLast = mod;
	return mod;
}


static bool executePanelFunction(Document* document, const std::string& moduleName, asIScriptFunction* fn,
                                 void** objArgs, int objCount, bool hasDouble, double dval,
                                 bool* boolResultOut, std::string* error, int timeoutMs) {
	if (!fn) {
		if (error)
			*error = "Panel callback not found";
		return false;
	}
	if (boolResultOut)
		*boolResultOut = false;
	Document* prevDoc = gRt->document;
	bool prevPriv = gRt->privileged;
	std::string* prevOutput = gRt->output;
	int prevCalls = gCallCount;
	size_t prevLogBytes = gLogBytes;
	bool prevLogTrunc = gLogTruncated;
	bool prevTimedOut = gTimedOut;
	int64_t prevDeadline = gDeadlineMs;
	int prevLineCounter = gRt->lineCounter;
	bool prevTimeoutGraceUsed = gRt->timeoutGraceUsed;
	gRt->document = document;
	gRt->privileged = false;
	gRt->output = NULL;
	gCallCount = 0;
	gLogBytes = 0;
	gLogTruncated = false;
	gTimedOut = false;
	gRt->lineCounter = 0;
	gRt->timeoutGraceUsed = false;
	int budget = timeoutMs > 0 ? timeoutMs : 30;
	int64_t nestedNow = nowMs();
	int64_t nestedDeadline = nestedNow + std::max<int64_t>(5, budget);
	bool nestedCall = (gRt->panelCallbackDepth > 0);
	// Nested callbacks (e.g. offscreen image renders inside a draw callback) must
	// not extend the enclosing callback's wall-clock deadline, even if that
	// deadline has already expired.
	if (nestedCall && prevDeadline > 0 && prevDeadline < nestedDeadline)
		nestedDeadline = prevDeadline;
	gDeadlineMs = nestedDeadline;
	auto restoreState = [&](bool callbackTimedOut) {
		gRt->document = prevDoc;
		gRt->privileged = prevPriv;
		gRt->output = prevOutput;
		gCallCount = prevCalls;
		gLogBytes = prevLogBytes;
		gLogTruncated = prevLogTrunc;
		// Propagate a nested callback timeout to the outer callback instead of
		// swallowing it; the outer host must treat the whole callback as failed.
		gTimedOut = prevTimedOut || callbackTimedOut;
		gDeadlineMs = prevDeadline;
		gRt->lineCounter = prevLineCounter;
		gRt->timeoutGraceUsed = prevTimeoutGraceUsed || callbackTimedOut;
		if (callbackTimedOut && nestedCall) {
			asIScriptContext* outerCtx = asGetActiveContext();
			if (outerCtx && outerCtx->GetState() == asEXECUTION_ACTIVE)
				outerCtx->SetException("Script execution timed out", false);
		}
	};
	asIScriptContext* ctx = acquireRuntimeContext();
	if (!ctx) {
		if (error)
			*error = "Could not create script context";
		restoreState(false);
		return false;
	}
	int r = ctx->Prepare(fn);
	if (r < 0) {
		ctx->Release();
		if (error)
			*error = "Could not prepare panel callback";
		restoreState(false);
		return false;
	}
	asUINT paramCount = fn->GetParamCount();
	for (asUINT i = 0; i < paramCount; i++) {
		if ((int) i < objCount) {
			ctx->SetArgObject(i, objArgs[i]);
		}
		else if (hasDouble) {
			ctx->SetArgDouble(i, dval);
		}
	}
	gRt->panelCallbackDepth++;
	r = ctx->Execute();
	gRt->panelCallbackDepth--;
	bool callbackTimedOut = gTimedOut;
	bool ok = false;
	if (r == asEXECUTION_FINISHED && !callbackTimedOut) {
		if (boolResultOut) {
			int ret = fn->GetReturnTypeId();
			if (gRt->boolTypeId < 0)
				gRt->boolTypeId = gEngine->GetTypeIdByDecl("bool");
			if (ret == gRt->boolTypeId)
				*boolResultOut = ctx->GetReturnByte() != 0;
		}
		ok = true;
		releaseRuntimeContext(ctx);
	}
	else {
		if (r == asEXECUTION_SUSPENDED || callbackTimedOut) {
			if (error)
				*error = "Script execution timed out";
		}
		else if (r == asEXECUTION_EXCEPTION) {
			if (error)
				*error = formatException(ctx, moduleName);
		}
		else if (r == asEXECUTION_ABORTED) {
			if (error)
				*error = "Script execution aborted";
		}
		else {
			if (error)
				*error = "Panel callback failed";
		}
		// Do not pool a context that timed out or threw: release it cleanly.
		ctx->Release();
	}
	restoreState(callbackTimedOut);
	return ok;
}


bool ScriptRuntime::compilePanel(const std::string& source, const std::string& filename,
                                 const std::string& moduleName, std::string* error) {
	if (!ensure(error))
		return false;
	if (source.size() > 256u * 1024u) {
		if (error)
			*error = "Panel script source is too large (limit 256 KB)";
		return false;
	}
	if (moduleName.empty()) {
		if (error)
			*error = "Invalid panel module name";
		return false;
	}
	RuntimeGuard runtimeGuard(&internal->state);
	// Unprepare pooled contexts before discarding the old module so stale
	// function references do not keep it alive.
	unpreparePooledContexts(gRt);
	evictPanelModule(gRt, moduleName);
	if (gEngine) {
		if (asIScriptModule* old = gEngine->GetModule(moduleName.c_str()))
			old->Discard();
	}
	asIScriptModule* mod = buildModule(moduleName, filename, source, error);
	if (!mod)
		evictPanelModule(gRt, moduleName);
	return mod != NULL;
}


void ScriptRuntime::unloadModule(const std::string& moduleName) {
	if (moduleName.empty() || !internal || !internal->initialized)
		return;
	RuntimeGuard runtimeGuard(&internal->state);
	unpreparePooledContexts(gRt);
	evictPanelModule(gRt, moduleName);
	if (gEngine) {
		if (asIScriptModule* mod = gEngine->GetModule(moduleName.c_str()))
			mod->Discard();
	}
}


bool ScriptRuntime::callPanelBuild(Document* document, const std::string& moduleName, panel::Panel* panel,
                                   std::string* error, int timeoutMs) {
	if (!ensure(error))
		return false;
	RuntimeGuard runtimeGuard(&internal->state);
	asIScriptModule* mod = getPanelModule(moduleName);
	if (!mod) {
		if (error)
			*error = "Panel module not found";
		return false;
	}
	bool boolRet = false;
	asIScriptFunction* fn = findPanelFnCached(mod, moduleName, "buildPanel", "P", {"Panel@"}, &boolRet);
	panel::Panel* prevPanel = gRt->panelHandle;
	panel::Canvas* prevCanvas = gRt->canvasHandle;
	gRt->panelHandle = panel;
	gRt->canvasHandle = NULL;
	bool ok = false;
	if (fn) {
		void* args[1] = {panel};
		ok = executePanelFunction(document, moduleName, fn, args, 1, false, 0.0, NULL, error, timeoutMs);
	}
	else {
		fn = findPanelFnCached(mod, moduleName, "buildPanel", "E", {}, &boolRet);
		if (!fn) {
			if (error)
				*error = "Panel script must define void buildPanel(Panel@ p)";
		}
		else {
			ok = executePanelFunction(document, moduleName, fn, NULL, 0, false, 0.0, NULL, error, timeoutMs);
		}
	}
	gRt->panelHandle = prevPanel;
	gRt->canvasHandle = prevCanvas;
	return ok;
}


bool ScriptRuntime::callPanelDraw(Document* document, const std::string& moduleName, panel::Panel* panel,
                                  panel::Canvas* canvas, const std::string& callbackName,
                                  panel::Component* component, bool* found, std::string* error, int timeoutMs) {
	if (found)
		*found = false;
	if (!ensure(error))
		return false;
	RuntimeGuard runtimeGuard(&internal->state);
	asIScriptModule* mod = getPanelModule(moduleName);
	if (!mod) {
		if (error)
			*error = "Panel module not found";
		return false;
	}
	static const std::string defaultDrawName = "onPanelDraw";
	const std::string& name = callbackName.empty() ? defaultDrawName : callbackName;
	bool boolRet = false;
	asIScriptFunction* fn = NULL;
	void* args[3] = {panel, canvas, component};
	int argCount = 0;
	if (component) {
		fn = findPanelFnCached(mod, moduleName, name, "PCC", {"Panel@", "Canvas@", "Component@"}, &boolRet);
		if (fn) argCount = 3;
		if (!fn) {
			fn = findPanelFnCached(mod, moduleName, name, "PC", {"Panel@", "Canvas@"}, &boolRet);
			if (fn) argCount = 2;
		}
		if (!fn) {
			fn = findPanelFnCached(mod, moduleName, name, "CC", {"Canvas@", "Component@"}, &boolRet);
			if (fn) {
				argCount = 2;
				args[0] = canvas;
				args[1] = component;
			}
		}
	}
	else {
		fn = findPanelFnCached(mod, moduleName, name, "PC", {"Panel@", "Canvas@"}, &boolRet);
		if (fn) argCount = 2;
		if (!fn) {
			fn = findPanelFnCached(mod, moduleName, name, "C", {"Canvas@"}, &boolRet);
			if (fn) {
				argCount = 1;
				args[0] = canvas;
			}
		}
	}
	if (!fn) {
		return true;
	}
	if (found)
		*found = true;
	panel::Panel* prevPanel = gRt->panelHandle;
	panel::Canvas* prevCanvas = gRt->canvasHandle;
	gRt->panelHandle = panel;
	gRt->canvasHandle = canvas;
	bool ok = executePanelFunction(document, moduleName, fn, args, argCount, false, 0.0, NULL, error, timeoutMs);
	gRt->panelHandle = prevPanel;
	gRt->canvasHandle = prevCanvas;
	return ok;
}


bool ScriptRuntime::callPanelMouse(Document* document, const std::string& moduleName, panel::Panel* panel,
                                   panel::Component* component, const std::string& callbackName,
                                   panel::PanelMouseEvent* event, bool* found, bool* consumed,
                                   std::string* error, int timeoutMs) {
	if (found) *found = false;
	if (consumed) *consumed = false;
	if (!ensure(error))
		return false;
	RuntimeGuard runtimeGuard(&internal->state);
	asIScriptModule* mod = getPanelModule(moduleName);
	if (!mod) {
		if (error) *error = "Panel module not found";
		return false;
	}
	static const std::string defaultName = "onPanelMouse";
	const std::string& name = callbackName.empty() ? defaultName : callbackName;
	bool boolRet = false;
	asIScriptFunction* fn = NULL;
	void* args[3] = {panel, component, event};
	int argCount = 0;
	if (component) {
		fn = findPanelFnCached(mod, moduleName, name, "PCM", {"Panel@", "Component@", "MouseEvent@"}, &boolRet);
		if (fn) argCount = 3;
	}
	else {
		fn = findPanelFnCached(mod, moduleName, name, "PM", {"Panel@", "MouseEvent@"}, &boolRet);
		if (fn) {
			argCount = 2;
			args[0] = panel;
			args[1] = event;
		}
	}
	if (!fn) {
		return true;
	}
	if (found) *found = true;
	panel::Panel* prevPanel = gRt->panelHandle;
	panel::Canvas* prevCanvas = gRt->canvasHandle;
	gRt->panelHandle = panel;
	gRt->canvasHandle = NULL;
	bool boolResult = false;
	bool ok = executePanelFunction(document, moduleName, fn, args, argCount, false, 0.0, &boolResult, error, timeoutMs);
	gRt->panelHandle = prevPanel;
	gRt->canvasHandle = prevCanvas;
	if (consumed) *consumed = boolResult || (event && event->consumed);
	return ok;
}


bool ScriptRuntime::callPanelKey(Document* document, const std::string& moduleName, panel::Panel* panel,
                                 panel::Component* component, const std::string& callbackName,
                                 panel::PanelKeyEvent* event, bool* found, bool* consumed,
                                 std::string* error, int timeoutMs) {
	if (found) *found = false;
	if (consumed) *consumed = false;
	if (!ensure(error))
		return false;
	RuntimeGuard runtimeGuard(&internal->state);
	asIScriptModule* mod = getPanelModule(moduleName);
	if (!mod) {
		if (error) *error = "Panel module not found";
		return false;
	}
	static const std::string defaultName = "onPanelKey";
	const std::string& name = callbackName.empty() ? defaultName : callbackName;
	bool boolRet = false;
	asIScriptFunction* fn = NULL;
	void* args[3] = {panel, component, event};
	int argCount = 0;
	if (component) {
		fn = findPanelFnCached(mod, moduleName, name, "PCK", {"Panel@", "Component@", "KeyEvent@"}, &boolRet);
		if (fn) argCount = 3;
	}
	else {
		fn = findPanelFnCached(mod, moduleName, name, "PK", {"Panel@", "KeyEvent@"}, &boolRet);
		if (fn) {
			argCount = 2;
			args[0] = panel;
			args[1] = event;
		}
	}
	if (!fn) {
		return true;
	}
	if (found) *found = true;
	panel::Panel* prevPanel = gRt->panelHandle;
	panel::Canvas* prevCanvas = gRt->canvasHandle;
	gRt->panelHandle = panel;
	gRt->canvasHandle = NULL;
	bool boolResult = false;
	bool ok = executePanelFunction(document, moduleName, fn, args, argCount, false, 0.0, &boolResult, error, timeoutMs);
	gRt->panelHandle = prevPanel;
	gRt->canvasHandle = prevCanvas;
	if (consumed) *consumed = boolResult || (event && event->consumed);
	return ok;
}


bool ScriptRuntime::callPanelText(Document* document, const std::string& moduleName, panel::Panel* panel,
                                  panel::Component* component, const std::string& callbackName,
                                  panel::PanelTextEvent* event, bool* found, bool* consumed,
                                  std::string* error, int timeoutMs) {
	if (found) *found = false;
	if (consumed) *consumed = false;
	if (!ensure(error))
		return false;
	RuntimeGuard runtimeGuard(&internal->state);
	asIScriptModule* mod = getPanelModule(moduleName);
	if (!mod) {
		if (error) *error = "Panel module not found";
		return false;
	}
	static const std::string defaultName = "onPanelText";
	const std::string& name = callbackName.empty() ? defaultName : callbackName;
	bool boolRet = false;
	asIScriptFunction* fn = NULL;
	void* args[3] = {panel, component, event};
	int argCount = 0;
	if (component) {
		fn = findPanelFnCached(mod, moduleName, name, "PCT", {"Panel@", "Component@", "TextEvent@"}, &boolRet);
		if (fn) argCount = 3;
	}
	else {
		fn = findPanelFnCached(mod, moduleName, name, "PT", {"Panel@", "TextEvent@"}, &boolRet);
		if (fn) {
			argCount = 2;
			args[0] = panel;
			args[1] = event;
		}
	}
	if (!fn) {
		return true;
	}
	if (found) *found = true;
	panel::Panel* prevPanel = gRt->panelHandle;
	panel::Canvas* prevCanvas = gRt->canvasHandle;
	gRt->panelHandle = panel;
	gRt->canvasHandle = NULL;
	bool boolResult = false;
	bool ok = executePanelFunction(document, moduleName, fn, args, argCount, false, 0.0, &boolResult, error, timeoutMs);
	gRt->panelHandle = prevPanel;
	gRt->canvasHandle = prevCanvas;
	if (consumed) *consumed = boolResult || (event && event->consumed);
	return ok;
}


bool ScriptRuntime::callPanelChange(Document* document, const std::string& moduleName, panel::Panel* panel,
                                    panel::Component* component, const std::string& callbackName, double value,
                                    bool* found, std::string* error, int timeoutMs) {
	if (found) *found = false;
	if (!ensure(error))
		return false;
	RuntimeGuard runtimeGuard(&internal->state);
	asIScriptModule* mod = getPanelModule(moduleName);
	if (!mod) {
		if (error) *error = "Panel module not found";
		return false;
	}
	if (callbackName.empty()) {
		return true;
	}
	bool boolRet = false;
	asIScriptFunction* fn = NULL;
	void* args[2] = {panel, component};
	int argCount = 0;
	bool hasDouble = false;
	if (component) {
		fn = findPanelFnCached(mod, moduleName, callbackName, "PCd", {"Panel@", "Component@", "double"}, &boolRet);
		if (fn) {
			argCount = 2;
			hasDouble = true;
		}
		if (!fn) {
			fn = findPanelFnCached(mod, moduleName, callbackName, "PC", {"Panel@", "Component@"}, &boolRet);
			if (fn) argCount = 2;
		}
	}
	else {
		fn = findPanelFnCached(mod, moduleName, callbackName, "Pd", {"Panel@", "double"}, &boolRet);
		if (fn) {
			argCount = 1;
			hasDouble = true;
		}
		if (!fn) {
			fn = findPanelFnCached(mod, moduleName, callbackName, "P", {"Panel@"}, &boolRet);
			if (fn) argCount = 1;
		}
	}
	if (!fn) {
		return true;
	}
	if (found) *found = true;
	panel::Panel* prevPanel = gRt->panelHandle;
	panel::Canvas* prevCanvas = gRt->canvasHandle;
	gRt->panelHandle = panel;
	gRt->canvasHandle = NULL;
	bool ok = executePanelFunction(document, moduleName, fn, args, argCount, hasDouble, value, NULL, error, timeoutMs);
	gRt->panelHandle = prevPanel;
	gRt->canvasHandle = prevCanvas;
	return ok;
}


ScriptRuntime::ScriptRuntime() {
	internal = new Internal;
}


static void releaseRuntimeStateObjects(RuntimeState* st) {
	if (!st)
		return;
	CScriptDictionary* dict = st->state;
	CScriptDictionary* handle = st->stateHandle;
	st->state = NULL;
	st->stateHandle = NULL;
	// Release our dictionary reference and the reference held by the global
	// `state` handle before the engine is shut down (dictionary type objects
	// are engine-owned and become invalid after ShutDownAndRelease).
	if (dict)
		dict->Release();
	if (handle)
		handle->Release();
	st->rackHandle = NULL;
	st->scriptsHandle = NULL;
	st->panelHandle = NULL;
	st->canvasHandle = NULL;
}


ScriptRuntime::~ScriptRuntime() {
	{
		RuntimeGuard runtimeGuard(&internal->state);
		debugCleanup(internal->debug);
		internal->debug = DebugState();
		if (gApiManifestJ) {
			json_decref(gApiManifestJ);
			gApiManifestJ = NULL;
		}
		releaseAllRuntimeContexts(gRt);
		clearPanelRuntimeCaches(gRt);
		releaseRuntimeStateObjects(gRt);
		gRt->moduleCache.clear();
		gRt->messages.clear();
		if (gEngine) {
			gEngine->ShutDownAndRelease();
			gEngine = NULL;
		}
	}
	delete internal;
}


bool ScriptRuntime::ensure(std::string* error) {
	if (internal->initialized)
		return true;
	RuntimeGuard runtimeGuard(&internal->state);
	bool ok = false;
	static std::once_flag memoryFunctionsOnce;
	std::call_once(memoryFunctionsOnce, []() {
		asSetGlobalMemoryFunctions(trackedAlloc, trackedFree);
	});
	gEngine = asCreateScriptEngine(ANGELSCRIPT_VERSION);
	if (!gEngine) {
		if (error)
			*error = "Could not create AngelScript engine";
	}
	else {
		gEngine->SetEngineProperty(asEP_MAX_STACK_SIZE, 128 * 1024);
		gEngine->SetEngineProperty(asEP_MAX_CALL_STACK_SIZE, 512);
		gEngine->SetEngineProperty(asEP_MAX_NESTED_CALLS, 32);
		gEngine->SetEngineProperty(asEP_PROPERTY_ACCESSOR_MODE, 2);
		gEngine->SetMessageCallback(asFUNCTION(MessageCallback), NULL, asCALL_CDECL);
		RegisterStdString(gEngine);
		RegisterScriptArray(gEngine, true);
		RegisterStdStringUtils(gEngine);
		RegisterScriptDictionary(gEngine);
		RegisterScriptMath(gEngine);
		registerScriptApi();
		buildApiManifest();
		internal->initialized = true;
		ok = true;
	}
	return ok;
}


bool ScriptRuntime::ready() const {
	return internal->initialized;
}


void ScriptRuntime::reset() {
	RuntimeGuard runtimeGuard(&internal->state);
	debugCleanup(internal->debug);
	internal->debug = DebugState();
	if (gRt->apiManifestJ) {
		json_decref(gRt->apiManifestJ);
		gRt->apiManifestJ = NULL;
	}
	releaseAllRuntimeContexts(gRt);
	clearPanelRuntimeCaches(gRt);
	releaseRuntimeStateObjects(gRt);
	if (gRt->engine) {
		gRt->engine->ShutDownAndRelease();
		gRt->engine = NULL;
	}
	gRt->moduleCache.clear();
	gRt->messages.clear();
	gRt->moduleUseCounter = 0;
	gRt->consoleCounter = 0;
	gRt->boolTypeId = -1;
	gRt->lineCounter = 0;
	gRt->timeoutGraceUsed = false;
	gRt->panelCallbackDepth = 0;
	gRt->panelGenerationCounter = 0;
	gRt->callCount = 0;
	gRt->logBytes = 0;
	gRt->logTruncated = false;
	gRt->timedOut = false;
	gRt->suspended = false;
	gRt->deadlineMs = 0;
	gRt->privileged = true;
	gRt->document = NULL;
	gRt->output = NULL;
	internal->initialized = false;
}


json_t* ScriptRuntime::apiManifest() {
	std::string err;
	if (!ensure(&err))
		return NULL;
	RuntimeGuard runtimeGuard(&internal->state);
	json_t* out = gApiManifestJ ? json_incref(gApiManifestJ) : NULL;
	return out;
}


/** Builds a script module using the same declaration/wrapper heuristic as run(). */
/** Adjusts first-line columns shifted by wrapSource()'s `void main() { ` prefix. */
static void adjustWrappedDiagnostics(std::string& text) {
	static const int kPrefixLen = 14;
	const size_t n = text.size();
	std::string out;
	out.reserve(n + 16);
	size_t start = 0;
	while (start < n) {
		size_t end = text.find('\n', start);
		bool hasNewline = (end != std::string::npos);
		if (!hasNewline)
			end = n;
		size_t pos = std::string::npos;
		for (size_t i = start; i + 3 <= end; i++) {
			if (text[i] == ':' && text[i + 1] == '1' && text[i + 2] == ':') {
				pos = i;
				break;
			}
		}
		bool replaced = false;
		if (pos != std::string::npos) {
			size_t numStart = pos + 3;
			size_t numEnd = numStart;
			while (numEnd < end && std::isdigit((unsigned char) text[numEnd]))
				numEnd++;
			if (numEnd > numStart && numEnd < end && text[numEnd] == ':') {
				long col = std::strtol(text.substr(numStart, numEnd - numStart).c_str(), NULL, 10);
				long adjusted = std::max(1L, col - kPrefixLen);
				out.append(text, start, pos + 3 - start);
				out += std::to_string(adjusted);
				out.append(text, numEnd, end - numEnd);
				replaced = true;
			}
		}
		if (!replaced)
			out.append(text, start, end - start);
		if (hasNewline)
			out.push_back('\n');
		if (!hasNewline)
			break;
		start = end + 1;
	}
	text.swap(out);
}


static asIScriptModule* buildScriptModule(const std::string& moduleName, const std::string& filename,
                                          const std::string& source, std::string* error,
                                          bool* wrappedOut = NULL) {
	bool wrap = !looksLikeDeclarations(source);
	if (wrap) {
		asIScriptModule* mod = buildModule(moduleName, filename, wrapSource(source), error);
		if (!mod && error)
			adjustWrappedDiagnostics(*error);
		if (wrappedOut)
			*wrappedOut = true;
		return mod;
	}
	std::string buildErr;
	asIScriptModule* mod = buildModule(moduleName, filename, source, &buildErr);
	if (mod) {
		if (wrappedOut)
			*wrappedOut = false;
		return mod;
	}
	std::string wrappedErr;
	mod = buildModule(moduleName, filename, wrapSource(source), &wrappedErr);
	if (wrappedOut)
		*wrappedOut = true;
	if (mod) {
		if (error)
			error->clear();
		return mod;
	}
	adjustWrappedDiagnostics(wrappedErr);
	if (error)
		*error = wrappedErr;
	return NULL;
}


bool ScriptRuntime::check(const std::string& source, const std::string& filename, const std::string& mode,
                          std::string* diagnostics, std::string* error) {
	if (diagnostics)
		diagnostics->clear();
	if (error)
		error->clear();
	size_t sourceLimit = (mode == "panel") ? 256u * 1024u : kMaxScriptSourceBytes;
	if (source.size() > sourceLimit) {
		if (error)
			*error = (mode == "panel") ? "Panel script source is too large (limit 256 KB)" : "Script source is too large (limit 1 MB)";
		return false;
	}
	std::string initErr;
	if (!ensure(&initErr)) {
		if (error)
			*error = initErr;
		return false;
	}
	RuntimeGuard runtimeGuard(&internal->state);
	RuntimeState& st = internal->state;
	st.messages.clear();

	static std::atomic<int> checkCounter(0);
	int checkIndex = checkCounter.fetch_add(1, std::memory_order_relaxed) + 1;
	std::string moduleName = "check_" + std::to_string(checkIndex);
	if (gEngine) {
		if (asIScriptModule* old = gEngine->GetModule(moduleName.c_str()))
			old->Discard();
	}

	bool ok = false;
	std::string msgs;
	std::string checkFilename = filename.empty() ? "check.as" : filename;
	if (mode == "panel") {
		if (source.size() > 256u * 1024u) {
			msgs = "Panel script source is too large (limit 256 KB)";
		}
		else {
			std::string buildErr;
			asIScriptModule* mod = buildModule(moduleName, checkFilename, source, &buildErr);
			if (mod) {
				ok = true;
				msgs = gMessages;
			}
			else {
				msgs = buildErr;
			}
		}
	}
	else {
		std::string buildErr;
		asIScriptModule* mod = buildScriptModule(moduleName, checkFilename, source, &buildErr);
		if (mod) {
			ok = true;
			msgs = gMessages;
		}
		else {
			msgs = buildErr;
		}
	}
	if (gEngine) {
		if (asIScriptModule* mod = gEngine->GetModule(moduleName.c_str()))
			mod->Discard();
	}
	if (diagnostics)
		*diagnostics = msgs;
	if (!ok && error)
		*error = msgs.empty() ? "Script compilation failed" : msgs;
	return ok;
}


static void debugLineCallback(asIScriptContext* ctx, void* param) {
	DebugState* dbg = (DebugState*) param;
	if (!dbg || !dbg->active)
		return;
	if (nowMs() >= dbg->deadlineMs) {
		dbg->timedOut = true;
		ctx->Suspend();
		return;
	}
	int line = ctx->GetLineNumber();
	dbg->currentLine = line;
	bool hit = false;
	bool skipped = (dbg->skipBreakLine != 0 && line == dbg->skipBreakLine);
	if (dbg->skipBreakLine != 0 && line != dbg->skipBreakLine)
		dbg->skipBreakLine = 0;
	if (dbg->breakpoints.count(line) > 0 && !skipped)
		hit = true;
	bool skipStep = (dbg->skipStepLine != 0 && line == dbg->skipStepLine);
	if (dbg->skipStepLine != 0)
		dbg->skipStepLine = 0;
	if (dbg->stepMode && !skipStep) {
		int depth = (int) ctx->GetCallstackSize();
		if (dbg->stepAny || depth <= dbg->stepDepth)
			hit = true;
	}
	if (hit) {
		dbg->stepMode = false;
		dbg->paused = true;
		ctx->Suspend();
	}
}


static void debugCleanup(DebugState& dbg) {
	if (dbg.active && !dbg.moduleName.empty() && gRt && gRt->engine) {
		if (asIScriptModule* mod = gRt->engine->GetModule(dbg.moduleName.c_str()))
			mod->Discard();
	}
	debugReleaseContext(dbg);
	dbg.stepMode = false;
	dbg.moduleName.clear();
}


static bool debugHandleResult(DebugState& dbg, int r, std::string* output, std::string* error,
                              bool* pausedOut, bool* finishedOut) {
	if (pausedOut)
		*pausedOut = false;
	if (finishedOut)
		*finishedOut = false;
	if (r == asEXECUTION_SUSPENDED) {
		if (dbg.timedOut) {
			dbg.error = "Script execution timed out";
			debugCleanup(dbg);
			if (error)
				*error = dbg.error;
			if (finishedOut)
				*finishedOut = true;
			return false;
		}
		if (dbg.paused) {
			if (output)
				*output = dbg.output;
			if (pausedOut)
				*pausedOut = true;
			return true;
		}
		dbg.error = "Script execution suspended";
		debugCleanup(dbg);
		if (error)
			*error = dbg.error;
		if (finishedOut)
			*finishedOut = true;
		return false;
	}
	if (r == asEXECUTION_FINISHED) {
		if (output)
			*output = dbg.output;
		if (finishedOut)
			*finishedOut = true;
		debugCleanup(dbg);
		return true;
	}
	if (r == asEXECUTION_EXCEPTION) {
		dbg.error = dbg.ctx ? formatException(dbg.ctx, dbg.filename) : "Script exception";
		debugCleanup(dbg);
		if (error)
			*error = dbg.error;
		if (finishedOut)
			*finishedOut = true;
		return false;
	}
	dbg.error = "Script execution failed";
	debugCleanup(dbg);
	if (error)
		*error = dbg.error;
	if (finishedOut)
		*finishedOut = true;
	return false;
}


bool ScriptRuntime::debugStart(Document* document, const std::string& source, const std::string& filename,
                               const std::set<int>& breakpoints, bool privileged, std::string* output,
                               std::string* error, bool* pausedOut) {
	if (output)
		output->clear();
	if (error)
		error->clear();
	if (pausedOut)
		*pausedOut = false;
	if (source.size() > kMaxScriptSourceBytes) {
		if (error)
			*error = "Script source is too large (limit 1 MB)";
		return false;
	}
	if (internal->debug.active) {
		if (error)
			*error = "A debug session is already active";
		return false;
	}
	std::string initErr;
	if (!ensure(&initErr)) {
		if (error)
			*error = initErr;
		return false;
	}
	RuntimeGuard runtimeGuard(&internal->state);
	RuntimeState& st = internal->state;
	DebugState& dbg = internal->debug;
	dbg = DebugState();
	dbg.active = true;
	dbg.privileged = privileged;
	dbg.document = document;
	dbg.filename = filename.empty() ? "debug.as" : filename;
	dbg.breakpoints = breakpoints;

	st.document = document;
	st.privileged = privileged;
	st.output = &dbg.output;
	st.callCount = 0;
	st.logBytes = 0;
	st.logTruncated = false;
	st.timedOut = false;
	st.messages.clear();

	static std::atomic<int> debugCounter(0);
	int debugIndex = debugCounter.fetch_add(1, std::memory_order_relaxed) + 1;
	dbg.moduleName = "debug_" + std::to_string(debugIndex);
	std::string buildErr;
	asIScriptModule* mod = buildScriptModule(dbg.moduleName, dbg.filename, source, &buildErr);
	if (!mod) {
		dbg.error = buildErr.empty() ? "Script compilation failed" : buildErr;
		debugCleanup(dbg);
		st.document = NULL;
		st.output = NULL;
		if (error)
			*error = dbg.error;
		return false;
	}
	std::string entry;
	if (mod->GetFunctionByName("main"))
		entry = "main";
	else if (mod->GetFunctionByName("onLoad"))
		entry = "onLoad";
	if (entry.empty()) {
		dbg.error = "No main() or onLoad() function in script.";
		debugCleanup(dbg);
		st.document = NULL;
		st.output = NULL;
		if (error)
			*error = dbg.error;
		return false;
	}
	asIScriptFunction* fn = mod->GetFunctionByName(entry.c_str());
	dbg.ctx = gEngine->CreateContext();
	if (!dbg.ctx) {
		dbg.error = "Could not create script context";
		debugCleanup(dbg);
		st.document = NULL;
		st.output = NULL;
		if (error)
			*error = dbg.error;
		return false;
	}
	int r = dbg.ctx->Prepare(fn);
	if (r < 0) {
		dbg.error = "Could not prepare script function";
		debugCleanup(dbg);
		st.document = NULL;
		st.output = NULL;
		if (error)
			*error = dbg.error;
		return false;
	}
	dbg.ctx->SetLineCallback(asFUNCTION(debugLineCallback), &dbg, asCALL_CDECL);
	dbg.remainingBudgetMs = 15000;
	dbg.logBytes = 0;
	dbg.logTruncated = false;
	st.logBytes = 0;
	st.logTruncated = false;
	dbg.paused = false;
	dbg.timedOut = false;
	dbg.stepMode = false;
	dbg.skipBreakLine = 0;
	dbg.currentLine = 1;
	dbg.runStartMs = nowMs();
	dbg.deadlineMs = dbg.runStartMs + dbg.remainingBudgetMs;
	r = dbg.ctx->Execute();
	{
		int64_t elapsed = nowMs() - dbg.runStartMs;
		if (elapsed < 1)
			elapsed = 1;
		if (elapsed >= dbg.remainingBudgetMs)
			dbg.remainingBudgetMs = 0;
		else
			dbg.remainingBudgetMs -= elapsed;
		dbg.logBytes = st.logBytes;
		dbg.logTruncated = st.logTruncated;
	}
	bool ok = debugHandleResult(dbg, r, output, error, pausedOut, NULL);
	st.document = NULL;
	st.output = NULL;
	return ok;
}


bool ScriptRuntime::debugResume(DebugResumeMode mode, std::string* output, std::string* error, bool* pausedOut, bool* finishedOut) {
	if (pausedOut)
		*pausedOut = false;
	if (finishedOut)
		*finishedOut = false;
	DebugState& dbg = internal->debug;
	if (!dbg.active || !dbg.ctx) {
		if (error)
			*error = "No active debug session";
		return false;
	}
	RuntimeGuard runtimeGuard(&internal->state);
	RuntimeState& st = internal->state;
	st.document = dbg.document;
	st.privileged = dbg.privileged;
	st.output = &dbg.output;
	st.callCount = 0;
	st.logBytes = dbg.logBytes;
	st.logTruncated = dbg.logTruncated;
	st.timedOut = false;
	if (dbg.remainingBudgetMs <= 0) {
		dbg.timedOut = true;
		bool ok = debugHandleResult(dbg, asEXECUTION_SUSPENDED, output, error, pausedOut, finishedOut);
		st.document = NULL;
		st.output = NULL;
		return ok;
	}
	dbg.skipStepLine = 0;
	if (mode == DEBUG_CONTINUE) {
		dbg.stepMode = false;
		dbg.skipBreakLine = dbg.currentLine;
	}
	else if (mode == DEBUG_STEP_INTO) {
		dbg.stepMode = true;
		dbg.stepAny = true;
		dbg.stepDepth = 0;
		dbg.skipBreakLine = 0;
		dbg.skipStepLine = dbg.currentLine;
	}
	else if (mode == DEBUG_STEP_OVER) {
		dbg.stepMode = true;
		dbg.stepAny = false;
		dbg.stepDepth = (int) dbg.ctx->GetCallstackSize();
		dbg.skipBreakLine = 0;
		dbg.skipStepLine = dbg.currentLine;
	}
	else if (mode == DEBUG_STEP_OUT) {
		dbg.stepMode = true;
		dbg.stepAny = false;
		dbg.stepDepth = std::max(0, (int) dbg.ctx->GetCallstackSize() - 1);
		dbg.skipBreakLine = 0;
		dbg.skipStepLine = dbg.currentLine;
	}
	dbg.paused = false;
	dbg.timedOut = false;
	dbg.runStartMs = nowMs();
	dbg.deadlineMs = dbg.runStartMs + std::max<int64_t>(1, dbg.remainingBudgetMs);
	int r = dbg.ctx->Execute();
	{
		int64_t elapsed = nowMs() - dbg.runStartMs;
		if (elapsed < 1)
			elapsed = 1;
		if (elapsed >= dbg.remainingBudgetMs)
			dbg.remainingBudgetMs = 0;
		else
			dbg.remainingBudgetMs -= elapsed;
		dbg.logBytes = st.logBytes;
		dbg.logTruncated = st.logTruncated;
	}
	bool ok = debugHandleResult(dbg, r, output, error, pausedOut, finishedOut);
	st.document = NULL;
	st.output = NULL;
	return ok;
}


void ScriptRuntime::debugStop() {
	if (!internal || !internal->debug.active)
		return;
	RuntimeGuard runtimeGuard(&internal->state);
	debugCleanup(internal->debug);
}


bool ScriptRuntime::debugActive() const {
	return internal && internal->debug.active;
}


int ScriptRuntime::debugLine() const {
	return (internal && internal->debug.active) ? internal->debug.currentLine : 0;
}


std::string ScriptRuntime::debugStack() {
	if (!internal || !internal->debug.active || !internal->debug.ctx)
		return "";
	asIScriptContext* ctx = internal->debug.ctx;
	std::string out;
	asUINT n = ctx->GetCallstackSize();
	for (asUINT i = 0; i < n; i++) {
		asIScriptFunction* fn = ctx->GetFunction(i);
		int line = ctx->GetLineNumber(i);
		if (!fn)
			continue;
		if (!out.empty())
			out += "\n";
		out += "at " + std::string(fn->GetDeclaration(true, true, false)) + " (line " + std::to_string(line) + ")";
	}
	return out;
}


std::string ScriptRuntime::debugVariables() {
	if (!internal || !internal->debug.active || !internal->debug.ctx)
		return "";
	asIScriptContext* ctx = internal->debug.ctx;
	std::string out;
	asUINT count = (asUINT) ctx->GetVarCount(0);
	for (asUINT i = 0; i < count; i++) {
		const char* name = NULL;
		int typeId = 0;
		asETypeModifiers mods = asTM_NONE;
		bool onHeap = false;
		int stackOffset = 0;
		if (ctx->GetVar(i, 0, &name, &typeId, &mods, &onHeap, &stackOffset) < 0)
			continue;
		const char* decl = ctx->GetVarDeclaration(i, 0, true);
		std::string line = decl ? decl : (name ? name : "?");
		void* addr = ctx->GetAddressOfVar(i, 0, false, false);
		std::string value;
		if (addr) {
			if (typeId == asTYPEID_INT32)
				value = std::to_string(*(int32_t*) addr);
			else if (typeId == asTYPEID_UINT32)
				value = std::to_string(*(uint32_t*) addr);
			else if (typeId == asTYPEID_INT64)
				value = std::to_string(*(int64_t*) addr);
			else if (typeId == asTYPEID_UINT64)
				value = std::to_string(*(uint64_t*) addr);
			else if (typeId == asTYPEID_FLOAT)
				value = std::to_string(*(float*) addr);
			else if (typeId == asTYPEID_DOUBLE)
				value = std::to_string(*(double*) addr);
			else if (typeId == asTYPEID_BOOL)
				value = (*(bool*) addr) ? "true" : "false";
		}
		if (!value.empty())
			line += " = " + value;
		if (!out.empty())
			out += "\n";
		out += line;
	}
	return out;
}


bool ScriptRuntime::run(Document* document, const std::string& source, const std::string& filename,
                        const std::string& mode, bool privileged, std::string* output,
                        std::string* error, int timeoutMs) {
	if (source.size() > kMaxScriptSourceBytes) {
		if (error)
			*error = "Script source is too large (limit 1 MB)";
		return false;
	}
	std::string initErr;
	if (!ensure(&initErr)) {
		if (error)
			*error = initErr;
		return false;
	}
	if (timeoutMs <= 0)
		timeoutMs = 1500;
	if (timeoutMs > 10000)
		timeoutMs = 10000;
	if (output)
		output->clear();
	RuntimeGuard runtimeGuard(&internal->state);
	RuntimeState& st = internal->state;
	st.document = document;
	st.privileged = privileged;
	st.output = output;
	st.callCount = 0;
	st.logBytes = 0;
	st.logTruncated = false;
	st.timedOut = false;
	st.messages.clear();
	bool ok = runScriptRequest(source, filename, mode, timeoutMs, error);
	st.document = NULL;
	st.output = NULL;
	return ok;
}


} // namespace doc
} // namespace app
} // namespace rack
