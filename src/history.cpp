#include <history.hpp>
#include <algorithm>
#include <map>
#include <mutex>
#include <logger.hpp>
#include <context.hpp>
#include <app/Scene.hpp>
#include <app/Subpatch.hpp>
#include <app/CableWidget.hpp>
#include "app/CableWidgetState.hpp"
#include <engine/Cable.hpp>
#include <engine/Engine.hpp>


namespace rack {
namespace history {


struct State::Internal {
	bool transactionActive = false;
	std::string transactionName;
	std::vector<Action*> transactionActions;
};


namespace {


/** Subpatch boundary virtual ports auto-created for each cable action.
Kept outside history::CableAdd to preserve the public action layout for plugins.
*/
static std::map<const CableAdd*, std::vector<CableAutoPort>> cableAddAutoPorts;
static std::mutex cableAddAutoPortsMutex;


static std::vector<CableAutoPort> cableAddAutoPortsFor(const CableAdd* action) {
	std::lock_guard<std::mutex> lock(cableAddAutoPortsMutex);
	auto it = cableAddAutoPorts.find(action);
	if (it == cableAddAutoPorts.end())
		return std::vector<CableAutoPort>();
	return it->second;
}


static void setCableAddAutoPorts(const CableAdd* action, const std::vector<CableAutoPort>& autoPorts) {
	std::lock_guard<std::mutex> lock(cableAddAutoPortsMutex);
	if (autoPorts.empty())
		cableAddAutoPorts.erase(action);
	else
		cableAddAutoPorts[action] = autoPorts;
}


static void eraseCableAddAutoPorts(const CableAdd* action) {
	std::lock_guard<std::mutex> lock(cableAddAutoPortsMutex);
	cableAddAutoPorts.erase(action);
}


} // namespace


ComplexAction::~ComplexAction() {
	for (Action* action : actions) {
		delete action;
	}
}

void ComplexAction::undo() {
	for (auto it = actions.rbegin(); it != actions.rend(); it++) {
		Action* action = *it;
		action->undo();
	}
}

void ComplexAction::redo() {
	for (Action* action : actions) {
		action->redo();
	}
}

void ComplexAction::push(Action* action) {
	actions.push_back(action);
}

bool ComplexAction::isEmpty() {
	return actions.empty();
}


ModuleAdd::~ModuleAdd() {
	json_decref(moduleJ);
}

void ModuleAdd::setModule(app::ModuleWidget* mw) {
	assert(mw);
	model = mw->getModel();
	assert(mw->getModule());
	moduleId = mw->getModule()->id;
	pos = mw->box.pos;
	// ModuleAdd doesn't *really* need the state to be serialized, although ModuleRemove certainly does.
	// However, creating a module may give it a nondeterministic initial state for whatever reason, so serialize anyway.
	moduleJ = APP->engine->moduleToJson(mw->getModule());
	app::subpatch::Manager& sm = app::subpatch::get();
	json_object_set_new(moduleJ, "_subpatchParent", json_integer(app::subpatch::moduleParent(sm, moduleId)));
	math::Vec nodalPos;
	if (APP->scene && APP->scene->rack && APP->scene->rack->getNodalPos(mw, &nodalPos))
		json_object_set_new(moduleJ, "_nodalPos", json_pack("[f, f]", nodalPos.x, nodalPos.y));
}

void ModuleAdd::undo() {
	app::ModuleWidget* mw = APP->scene->rack->getModule(moduleId);
	if (!mw)
		return;
	APP->scene->rack->removeModule(mw);
	delete mw;
}

void ModuleAdd::redo() {
	INFO("Creating module %s", model->getFullName().c_str());
	engine::Module* module = model->createModule();
	module->id = moduleId;
	try {
		module->fromJson(moduleJ);
	}
	catch (Exception& e) {
		WARN("%s", e.what());
	}
	APP->engine->addModule(module);

	INFO("Creating module widget %s", model->getFullName().c_str());
	app::ModuleWidget* mw = model->createModuleWidget(module);
	mw->box.pos = pos;
	APP->scene->rack->addModule(mw);
	if (moduleJ) {
		json_t* nodalPosJ = json_object_get(moduleJ, "_nodalPos");
		double nx = 0.0, ny = 0.0;
		if (nodalPosJ && json_unpack(nodalPosJ, "[F, F]", &nx, &ny) == 0)
			APP->scene->rack->setNodalPos(mw, math::Vec(nx, ny));
	}

	// Restore the subpatch membership saved when the module was removed/added
	app::subpatch::Manager& sm = app::subpatch::get();
	json_t* parentJ = moduleJ ? json_object_get(moduleJ, "_subpatchParent") : NULL;
	int64_t parent = parentJ ? json_integer_value(parentJ) : 0;
	if (parent != 0 && sm.subpatches.count(parent))
		sm.moduleParent[moduleId] = parent;
	else
		sm.moduleParent.erase(moduleId);
	app::subpatch::touch(sm);
}


void ModuleMove::undo() {
	app::ModuleWidget* mw = APP->scene->rack->getModule(moduleId);
	if (!mw)
		return;
	mw->box.pos = oldPos;
	APP->scene->rack->updateExpanders();
}

void ModuleMove::redo() {
	app::ModuleWidget* mw = APP->scene->rack->getModule(moduleId);
	if (!mw)
		return;
	mw->box.pos = newPos;
	APP->scene->rack->updateExpanders();
}


void ModuleBypass::undo() {
	engine::Module* module = APP->engine->getModule(moduleId);
	if (!module)
		return;
	APP->engine->bypassModule(module, !bypassed);
}

void ModuleBypass::redo() {
	engine::Module* module = APP->engine->getModule(moduleId);
	if (!module)
		return;
	APP->engine->bypassModule(module, bypassed);
}


ModuleChange::~ModuleChange() {
	json_decref(oldModuleJ);
	json_decref(newModuleJ);
}

void ModuleChange::undo() {
	engine::Module* module = APP->engine->getModule(moduleId);
	if (!module)
		return;
	APP->engine->moduleFromJson(module, oldModuleJ);
}

void ModuleChange::redo() {
	engine::Module* module = APP->engine->getModule(moduleId);
	if (!module)
		return;
	APP->engine->moduleFromJson(module, newModuleJ);
}


MonadChange::~MonadChange() {
	for (Entry& entry : entries) {
		if (entry.oldModuleJ)
			json_decref(entry.oldModuleJ);
		if (entry.newModuleJ)
			json_decref(entry.newModuleJ);
	}
}

void MonadChange::captureOld(engine::Engine* engine, const std::vector<int64_t>& moduleIds) {
	if (!engine)
		return;
	for (int64_t moduleId : moduleIds) {
		if (moduleId < 0)
			continue;
		Entry* entry = NULL;
		for (Entry& e : entries) {
			if (e.moduleId == moduleId) {
				entry = &e;
				break;
			}
		}
		if (!entry) {
			Entry e;
			e.moduleId = moduleId;
			entries.push_back(e);
			entry = &entries.back();
		}
		if (entry->oldModuleJ)
			continue;
		engine::Module* module = engine->getModule(moduleId);
		if (module)
			entry->oldModuleJ = engine->moduleToJson(module);
	}
}

void MonadChange::captureNew(engine::Engine* engine, const std::vector<int64_t>& moduleIds) {
	if (!engine)
		return;
	for (int64_t moduleId : moduleIds) {
		if (moduleId < 0)
			continue;
		Entry* entry = NULL;
		for (Entry& e : entries) {
			if (e.moduleId == moduleId) {
				entry = &e;
				break;
			}
		}
		if (!entry) {
			Entry e;
			e.moduleId = moduleId;
			entries.push_back(e);
			entry = &entries.back();
		}
		if (entry->newModuleJ)
			continue;
		engine::Module* module = engine->getModule(moduleId);
		if (module)
			entry->newModuleJ = engine->moduleToJson(module);
	}
}

static void applyMonadChange(MonadChange* change, bool useOld) {
	if (!change || !APP || !APP->engine)
		return;
	engine::Engine* engine = APP->engine;
	std::vector<MonadChange::Entry*> sorted;
	for (MonadChange::Entry& entry : change->entries) {
		if (entry.moduleId >= 0)
			sorted.push_back(&entry);
	}
	std::sort(sorted.begin(), sorted.end(), [](const MonadChange::Entry* a, const MonadChange::Entry* b) {
		return a->moduleId < b->moduleId;
	});
	// Detach all affected modules first so replayed module JSON deterministically
	// recreates groups, masks and sync flags from the snapshot.
	for (MonadChange::Entry* entry : sorted) {
		engine::Module* module = engine->getModule(entry->moduleId);
		if (module)
			engine->monadUnlink(module);
	}
	for (MonadChange::Entry* entry : sorted) {
		engine::Module* module = engine->getModule(entry->moduleId);
		if (!module)
			continue;
		json_t* moduleJ = useOld ? entry->oldModuleJ : entry->newModuleJ;
		if (!moduleJ)
			continue;
		try {
			engine->moduleFromJson(module, moduleJ);
		}
		catch (Exception& e) {
			WARN("Cannot restore monad module %lld: %s", (long long) entry->moduleId, e.what());
		}
	}
}

void MonadChange::undo() {
	applyMonadChange(this, true);
}

void MonadChange::redo() {
	applyMonadChange(this, false);
}


std::vector<int64_t> monadScope(engine::Engine* engine, int64_t moduleId, const std::string& extraMonadId) {
	std::vector<int64_t> ids;
	if (!engine || moduleId < 0)
		return ids;
	engine::Module* module = engine->getModule(moduleId);
	if (!module)
		return ids;
	ids.push_back(moduleId);
	auto addGroup = [&](const std::string& groupId) {
		if (groupId.empty())
			return;
		std::vector<int64_t> members = engine->monadGetGroupMemberIds(groupId);
		ids.insert(ids.end(), members.begin(), members.end());
	};
	std::string currentId;
	int count = 0;
	bool syncOutputs = false;
	if (engine->monadGetInfo(module, &currentId, &count, &syncOutputs))
		addGroup(currentId);
	addGroup(extraMonadId);
	std::sort(ids.begin(), ids.end());
	ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
	return ids;
}


static bool monadChangeChanged(const MonadChange* action) {
	for (const MonadChange::Entry& entry : action->entries) {
		if (!entry.oldModuleJ || !entry.newModuleJ)
			continue;
		if (!json_equal(entry.oldModuleJ, entry.newModuleJ))
			return true;
	}
	return false;
}


bool runMonadMutation(engine::Engine* engine, State* state, int64_t moduleId,
                      const std::string& extraMonadId, const std::string& name,
                      const std::function<bool()>& mutate) {
	if (!engine || !mutate)
		return false;
	std::vector<int64_t> scope = monadScope(engine, moduleId, extraMonadId);
	MonadChange* action = NULL;
	if (state && !scope.empty()) {
		action = new MonadChange;
		action->name = name;
		action->captureOld(engine, scope);
	}
	bool ok = false;
	try {
		ok = mutate();
	}
	catch (...) {
		if (action) {
			action->captureNew(engine, scope);
			if (monadChangeChanged(action))
				action->undo();
			delete action;
		}
		throw;
	}
	if (!ok) {
		if (action) {
			action->captureNew(engine, scope);
			if (monadChangeChanged(action))
				action->undo();
			delete action;
		}
		return false;
	}
	if (action) {
		action->captureNew(engine, scope);
		if (state && monadChangeChanged(action)) {
			state->push(action);
		}
		else {
			delete action;
		}
	}
	return true;
}


void ParamChange::undo() {
	engine::Module* module = APP->engine->getModule(moduleId);
	if (!module)
		return;
	APP->engine->setParamValue(module, paramId, oldValue);
}

void ParamChange::redo() {
	engine::Module* module = APP->engine->getModule(moduleId);
	if (!module)
		return;
	APP->engine->setParamValue(module, paramId, newValue);
}


void CableAdd::setCable(app::CableWidget* cw) {
	assert(cw);
	assert(cw->cable);
	assert(cw->cable->id >= 0);
	cableId = cw->cable->id;
	assert(cw->cable->outputModule);
	outputModuleId = cw->cable->outputModule->id;
	outputId = cw->cable->outputId;
	assert(cw->cable->inputModule);
	inputModuleId = cw->cable->inputModule->id;
	inputId = cw->cable->inputId;
	color = cw->color;
	std::vector<CableAutoPort> autoPorts;
	if (APP && APP->engine) {
		app::subpatch::Manager& sm = app::subpatch::get();
		const std::vector<int64_t>* autoVirtualPortIds = app::getCableAutoVirtualPortIds(cw);
		if (autoVirtualPortIds) {
			for (int64_t vpId : *autoVirtualPortIds) {
				app::subpatch::VirtualPort* vp = app::subpatch::findVirtualPortById(sm, vpId);
				if (!vp || vp->targets.empty())
					continue;
				CableAutoPort ap;
				ap.id = vp->id;
				ap.subpatchId = vp->subpatchId;
				ap.moduleId = vp->targets.front().moduleId;
				ap.portId = vp->targets.front().portId;
				ap.isInput = vp->isInput;
				ap.name = vp->name;
				autoPorts.push_back(ap);
			}
		}
	}
	setCableAddAutoPorts(this, autoPorts);
}


CableAdd::~CableAdd() {
	eraseCableAddAutoPorts(this);
}

bool CableAdd::isCable(app::CableWidget* cw) const {
	if (!(cw && cw->cable && cw->cable->id >= 0 && cw->cable->outputModule && cw->cable->inputModule))
		return false;
	engine::Cable* c = cw->cable;
	return c->inputModule->id == inputModuleId && c->inputId == inputId && c->outputModule->id == outputModuleId && c->outputId == outputId;
}

void CableAdd::undo() {
	app::CableWidget* cw = APP->scene->rack->getCable(cableId);
	if (cw) {
		APP->scene->rack->removeCable(cw);
		delete cw;
	}
	// Remove the boundary virtual ports that were auto-created for this cable,
	// so undo returns the subpatch model to its pre-cable state.
	std::vector<CableAutoPort> autoPorts = cableAddAutoPortsFor(this);
	if (!autoPorts.empty() && APP && APP->engine) {
		app::subpatch::Manager& sm = app::subpatch::get();
		for (const CableAutoPort& ap : autoPorts) {
			if (sm.virtualPorts.count(ap.id))
				app::subpatch::removeVirtualPort(sm, ap.id);
		}
	}
}

void CableAdd::redo() {
	engine::Cable* cable = new engine::Cable;
	cable->id = cableId;
	cable->inputModule = APP->engine->getModule(inputModuleId);
	if (!cable->inputModule) {
		delete cable;
		return;
	}
	cable->inputId = inputId;
	cable->outputModule = APP->engine->getModule(outputModuleId);
	if (!cable->outputModule) {
		delete cable;
		return;
	}
	cable->outputId = outputId;
	APP->engine->addCable(cable);

	// Restore the auto-created boundary ports with their original ids before
	// re-attaching the cable (setCable() then reuses them).
	std::vector<CableAutoPort> autoPorts = cableAddAutoPortsFor(this);
	if (!autoPorts.empty() && APP && APP->engine) {
		app::subpatch::Manager& sm = app::subpatch::get();
		for (const CableAutoPort& ap : autoPorts)
			app::subpatch::addVirtualPortWithId(sm, ap.id, ap.subpatchId, ap.moduleId, ap.portId, ap.isInput, ap.name);
	}

	app::CableWidget* cw = new app::CableWidget;
	cw->setCable(cable);
	cw->color = color;
	APP->scene->rack->addCable(cw);
}


void CableColorChange::setCable(app::CableWidget* cw) {
	assert(cw);
	assert(cw->cable);
	assert(cw->cable->id >= 0);
	cableId = cw->cable->id;
}

void CableColorChange::undo() {
	app::CableWidget* cw = APP->scene->rack->getCable(cableId);
	if (!cw)
		return;
	cw->color = oldColor;
}

void CableColorChange::redo() {
	app::CableWidget* cw = APP->scene->rack->getCable(cableId);
	if (!cw)
		return;
	cw->color = newColor;
}


State::State() {
	internal = new Internal;
	clear();
}

State::~State() {
	clear();
	delete internal;
}

void State::clear() {
	if (internal->transactionActive) {
		for (Action* action : internal->transactionActions)
			delete action;
		internal->transactionActions.clear();
		internal->transactionActive = false;
	}
	for (Action* action : actions) {
		delete action;
	}
	actions.clear();
	actionIndex = 0;
	savedIndex = -1;
}

void State::push(Action* action) {
	if (internal->transactionActive) {
		internal->transactionActions.push_back(action);
		return;
	}
	// Delete all future actions (if we have undone some actions)
	for (int i = actionIndex; i < (int) actions.size(); i++) {
		delete actions[i];
	}
	actions.resize(actionIndex);
	// Delete actions from beginning if limit is reached
	static const int limit = 500;
	int n = (int) actions.size() - limit + 1;
	if (n > 0) {
		for (int i = 0; i < n; i++) {
			delete actions[i];
		}
		actions.erase(actions.begin(), actions.begin() + n);
		actionIndex -= n;
		savedIndex -= n;
	}
	// Push action
	actions.push_back(action);
	actionIndex++;
	// Unset the savedIndex if we just permanently overwrote the saved state
	if (actionIndex == savedIndex) {
		savedIndex = -1;
	}
}

void State::beginTransaction(const std::string& name) {
	if (internal->transactionActive)
		abortTransaction();
	internal->transactionActive = true;
	internal->transactionName = name;
	internal->transactionActions.clear();
}

void State::commitTransaction() {
	if (!internal->transactionActive)
		return;
	internal->transactionActive = false;
	std::vector<Action*> pending;
	pending.swap(internal->transactionActions);
	if (pending.empty())
		return;
	ComplexAction* complex = new ComplexAction;
	complex->name = internal->transactionName.empty() ? "script" : internal->transactionName;
	for (Action* action : pending)
		complex->push(action);
	push(complex);
}

void State::abortTransaction() {
	if (!internal->transactionActive)
		return;
	internal->transactionActive = false;
	for (auto it = internal->transactionActions.rbegin(); it != internal->transactionActions.rend(); ++it) {
		if (*it)
			(*it)->undo();
	}
	for (Action* action : internal->transactionActions)
		delete action;
	internal->transactionActions.clear();
}

bool State::isTransactionActive() {
	return internal->transactionActive;
}

void State::undo() {
	if (canUndo()) {
		actionIndex--;
		actions[actionIndex]->undo();
	}
}

void State::redo() {
	if (canRedo()) {
		actions[actionIndex]->redo();
		actionIndex++;
	}
}

bool State::canUndo() {
	return actionIndex > 0;
}

bool State::canRedo() {
	return actionIndex < (int) actions.size();
}

std::string State::getUndoName() {
	if (!canUndo())
		return "";
	return actions[actionIndex - 1]->name;
}

std::string State::getRedoName() {
	if (!canRedo())
		return "";
	return actions[actionIndex]->name;
}

void State::setSaved() {
	savedIndex = actionIndex;
}

bool State::isSaved() {
	return actionIndex == savedIndex;
}


} // namespace history
} // namespace rack
