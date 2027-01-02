#include <app/MonadActions.hpp>
#include "MonadPanelModel.hpp"
#include <app/ModuleWidget.hpp>
#include <app/RackWidget.hpp>
#include <app/Scene.hpp>
#include <app/Toast.hpp>
#include <context.hpp>
#include <engine/Engine.hpp>
#include <engine/ParamQuantity.hpp>
#include <history.hpp>
#include <plugin/Model.hpp>
#include <plugin/Plugin.hpp>
#include <string.hpp>

#include <algorithm>
#include <cmath>
#include <set>


namespace rack {
namespace app {


static std::string historyNameKey(const char* key, const std::string& groupName) {
	if (groupName.empty())
		return string::translate(key);
	return string::f(string::translate(key), groupName.c_str());
}


static std::string moduleModelName(engine::Module* module) {
	if (!module || !module->model)
		return "Module";
	if (!module->model->name.empty())
		return module->model->name;
	if (!module->model->slug.empty())
		return module->model->slug;
	return "Module";
}


static std::vector<int64_t> sortedModuleIds(const std::vector<int64_t>& ids) {
	std::vector<int64_t> out = ids;
	std::sort(out.begin(), out.end());
	out.erase(std::unique(out.begin(), out.end()), out.end());
	return out;
}


PRIVATE bool monadIsLinked(engine::Module* module) {
	return APP && APP->engine && module && APP->engine->monadIsLinked(module);
}


PRIVATE std::string monadGroupName(engine::Engine* engine, const std::string& groupId) {
	if (!engine || groupId.empty())
		return "";
	std::vector<int64_t> ids = engine->monadGetGroupMemberIds(groupId);
	if (ids.empty())
		return "";
	engine::Module* leader = engine->getModule(ids.front());
	if (!leader)
		return "";
	return engine->monadGetName(leader);
}


PRIVATE std::string monadModuleLabel(engine::Engine* engine, int64_t moduleId, const std::string& groupId) {
	if (!engine || moduleId < 0)
		return "";
	engine::Module* module = engine->getModule(moduleId);
	if (!module)
		return "";
	std::string gid = groupId;
	if (gid.empty()) {
		std::string current;
		int count = 0;
		bool sync = false;
		if (engine->monadGetInfo(module, &current, &count, &sync))
			gid = current;
	}
	int index = 0;
	if (!gid.empty()) {
		std::vector<int64_t> ids = engine->monadGetGroupMemberIds(gid);
		auto it = std::find(ids.begin(), ids.end(), moduleId);
		if (it != ids.end())
			index = (int) (it - ids.begin());
	}
	return monadpanel::memberLabel(moduleModelName(module), index);
}


PRIVATE MonadSelectionSummary monadSelectionSummary() {
	MonadSelectionSummary summary;
	if (!APP || !APP->scene || !APP->scene->rack)
		return summary;
	std::vector<std::string> keys;
	plugin::Model* firstModel = NULL;
	bool pointerMismatch = false;
	for (ModuleWidget* mw : APP->scene->rack->getSelected()) {
		if (!mw || !mw->module || !mw->module->model)
			continue;
		if (!firstModel)
			firstModel = mw->module->model;
		else if (mw->module->model != firstModel)
			pointerMismatch = true;
		std::string pluginSlug = mw->module->model->plugin ? mw->module->model->plugin->slug : "";
		keys.push_back(pluginSlug + "/" + mw->module->model->slug);
	}
	monadpanel::SelectionSummary s = monadpanel::summarizeSelection(keys);
	summary.count = s.count;
	summary.canCreate = s.canCreate && !pointerMismatch;
	summary.empty = s.reason == monadpanel::SELECTION_EMPTY;
	summary.mixedModels = !summary.empty && (!summary.canCreate || s.reason == monadpanel::SELECTION_MIXED_MODELS);
	return summary;
}


PRIVATE bool monadCreate(engine::Module* module, const std::string& name) {
	if (!APP || !APP->engine || !module)
		return false;
	engine::Engine* engine = APP->engine;
	if (engine->monadIsLinked(module))
		return false;
	int64_t moduleId = module->id;
	std::vector<int64_t> scopeIds(1, moduleId);
	bool ok = history::runMonadMutation(engine, APP->history, scopeIds, "",
		[&]() -> std::string {
			engine::Module* m = engine->getModule(moduleId);
			std::string groupName = m ? engine->monadGetName(m) : "";
			return historyNameKey("Monad.history.create", groupName);
		},
		[&]() -> bool {
			engine::Module* m = engine->getModule(moduleId);
			if (!m || !engine->monadCreate(m))
				return false;
			if (!name.empty() && !engine->monadSetName(m, name))
				return false;
			return true;
		});
	if (!ok)
		return false;
	engine::Module* m = engine->getModule(moduleId);
	std::string groupName = m ? engine->monadGetName(m) : "";
	toastShow(string::f(string::translate("Monad.toast.created"), groupName.c_str()),
		historyNameKey("Monad.history.create", groupName));
	return true;
}


PRIVATE bool monadCreateFromModuleIds(std::vector<int64_t> moduleIds) {
	if (!APP || !APP->engine)
		return false;
	engine::Engine* engine = APP->engine;
	moduleIds = sortedModuleIds(moduleIds);
	std::vector<engine::Module*> modules;
	plugin::Model* model = NULL;
	for (int64_t id : moduleIds) {
		engine::Module* m = engine->getModule(id);
		if (!m || !m->model)
			return false;
		if (!model)
			model = m->model;
		else if (m->model != model)
			return false;
		modules.push_back(m);
	}
	if (modules.empty())
		return false;
	int64_t firstId = modules[0]->id;
	int total = (int) modules.size();
	bool ok = history::runMonadMutation(engine, APP->history, moduleIds, "",
		[&]() -> std::string {
			engine::Module* first = engine->getModule(firstId);
			std::string groupName = first ? engine->monadGetName(first) : "";
			return historyNameKey("Monad.history.create", groupName);
		},
		[&]() -> bool {
			std::vector<engine::Module*> live;
			for (int64_t id : moduleIds) {
				engine::Module* m = engine->getModule(id);
				if (m && m->model == model)
					live.push_back(m);
			}
			if (live.empty())
				return false;
			for (engine::Module* m : live) {
				if (engine->monadIsLinked(m))
					engine->monadUnlink(m);
			}
			if (!engine->monadCreate(live[0]))
				return false;
			std::string groupId;
			int count = 0;
			bool sync = false;
			if (!engine->monadGetInfo(live[0], &groupId, &count, &sync) || groupId.empty())
				return false;
			for (size_t i = 1; i < live.size(); i++) {
				if (!engine->monadJoin(live[i], groupId))
					return false;
			}
			return true;
		});
	if (!ok)
		return false;
	engine::Module* first = engine->getModule(firstId);
	std::string groupName = first ? engine->monadGetName(first) : "";
	toastShow(string::f(string::translate("Monad.toast.createdSelection"), groupName.c_str(), total),
		historyNameKey("Monad.history.create", groupName));
	return true;
}


PRIVATE bool monadCreateFromSelection() {
	if (!APP || !APP->scene || !APP->scene->rack)
		return false;
	MonadSelectionSummary summary = monadSelectionSummary();
	if (!summary.canCreate)
		return false;
	std::vector<int64_t> ids;
	for (ModuleWidget* mw : APP->scene->rack->getSelected()) {
		if (mw && mw->module)
			ids.push_back(mw->module->id);
	}
	return monadCreateFromModuleIds(ids);
}


PRIVATE bool monadJoin(engine::Module* module, const std::string& targetGroupId) {
	if (!APP || !APP->engine || !module)
		return false;
	engine::Engine* engine = APP->engine;
	if (targetGroupId.empty())
		return false;
	std::string targetName = monadGroupName(engine, targetGroupId);
	if (targetName.empty())
		return false;
	int64_t moduleId = module->id;
	std::string currentId;
	int count = 0;
	bool sync = false;
	if (engine->monadGetInfo(module, &currentId, &count, &sync) && currentId == targetGroupId)
		return true;
	std::string actionName = historyNameKey("Monad.history.join", targetName);
	bool ok = history::runMonadMutation(engine, APP->history, moduleId, targetGroupId, actionName,
		[&]() -> bool {
			engine::Module* m = engine->getModule(moduleId);
			if (!m || !engine->monadJoin(m, targetGroupId))
				return false;
			std::string id;
			int c = 0;
			bool s = false;
			return engine->monadGetInfo(m, &id, &c, &s) && id == targetGroupId;
		});
	if (!ok)
		return false;
	std::string label = monadModuleLabel(engine, moduleId, targetGroupId);
	toastShow(string::f(string::translate("Monad.toast.joined"), label.c_str(), targetName.c_str()), actionName);
	return true;
}


PRIVATE bool monadUnlink(engine::Module* module) {
	if (!APP || !APP->engine || !module)
		return false;
	engine::Engine* engine = APP->engine;
	if (!engine->monadIsLinked(module))
		return false;
	int64_t moduleId = module->id;
	std::string groupName = engine->monadGetName(module);
	std::string label = monadModuleLabel(engine, moduleId);
	int memberCount = 0;
	std::string id;
	int count = 0;
	bool sync = false;
	if (engine->monadGetInfo(module, &id, &count, &sync))
		memberCount = count;
	std::string actionName = historyNameKey("Monad.history.unlink", groupName);
	bool ok = history::runMonadMutation(engine, APP->history, moduleId, "", actionName,
		[&]() -> bool {
			engine::Module* m = engine->getModule(moduleId);
			if (!m)
				return false;
			engine->monadUnlink(m);
			return !engine->monadIsLinked(m);
		});
	if (!ok)
		return false;
	if (memberCount <= 1) {
		toastShow(string::f(string::translate("Monad.toast.dissolved"), groupName.c_str()), actionName);
	}
	else {
		toastShow(string::f(string::translate("Monad.toast.unlinked"), label.c_str(), groupName.c_str()), actionName);
	}
	return true;
}


PRIVATE bool monadDissolve(const std::string& groupId) {
	if (!APP || !APP->engine || groupId.empty())
		return false;
	engine::Engine* engine = APP->engine;
	std::vector<int64_t> ids = engine->monadGetGroupMemberIds(groupId);
	if (ids.empty())
		return false;
	std::string groupName = monadGroupName(engine, groupId);
	std::string actionName = historyNameKey("Monad.history.dissolve", groupName);
	bool ok = history::runMonadMutation(engine, APP->history, ids, groupId, actionName,
		[&]() -> bool {
			bool any = false;
			for (int64_t id : ids) {
				engine::Module* m = engine->getModule(id);
				if (m && engine->monadIsLinked(m)) {
					engine->monadUnlink(m);
					any = true;
				}
			}
			return any;
		});
	if (!ok)
		return false;
	toastShow(string::f(string::translate("Monad.toast.dissolved"), groupName.c_str()), actionName);
	return true;
}


PRIVATE bool monadSetSyncOutputs(engine::Module* module, bool enabled) {
	if (!APP || !APP->engine || !module)
		return false;
	engine::Engine* engine = APP->engine;
	if (!engine->monadIsLinked(module))
		return false;
	int64_t moduleId = module->id;
	std::string groupName = engine->monadGetName(module);
	std::string id;
	int count = 0;
	bool currentSync = false;
	if (!engine->monadGetInfo(module, &id, &count, &currentSync) || currentSync == enabled)
		return true;
	std::string actionName = historyNameKey("Monad.history.sync", groupName);
	bool ok = history::runMonadMutation(engine, APP->history, moduleId, "", actionName,
		[&]() -> bool {
			engine::Module* m = engine->getModule(moduleId);
			return m && engine->monadSetSyncOutputs(m, enabled);
		});
	if (!ok)
		return false;
	const char* msgKey = enabled ? "Monad.toast.syncOn" : "Monad.toast.syncOff";
	toastShow(string::f(string::translate(msgKey), groupName.c_str()), actionName);
	return true;
}


PRIVATE bool monadSetParamShared(engine::Module* module, int paramId, bool shared) {
	if (!APP || !APP->engine || !module)
		return false;
	engine::Engine* engine = APP->engine;
	if (paramId < 0 || (size_t) paramId >= module->params.size())
		return false;
	int64_t moduleId = module->id;
	bool linked = engine->monadIsLinked(module);
	bool currentlyShared = linked && engine->monadIsParamShared(module, paramId);
	if (linked && currentlyShared == shared)
		return true;
	if (!linked && !shared)
		return false;

	engine::ParamQuantity* pq = (size_t) paramId < module->paramQuantities.size() ? module->paramQuantities[paramId] : NULL;
	std::string label = pq ? pq->getLabel() : string::f("#%d", paramId + 1);
	std::string display = pq ? (pq->getDisplayValueString() + pq->getUnit()) : string::f("%.2f", module->params[paramId].getValue());
	std::string groupNameBefore = linked ? engine->monadGetName(module) : "";
	std::string groupIdCurrent;
	int memberCount = 1;
	std::vector<int64_t> memberIds;
	if (linked) {
		int count = 0;
		bool ignoredSync = false;
		if (engine->monadGetInfo(module, &groupIdCurrent, &count, &ignoredSync))
			memberCount = count;
		memberIds = engine->monadGetGroupMemberIds(groupIdCurrent);
		if (memberIds.empty())
			memberIds.push_back(moduleId);
	}

	std::string toastMessage;
	if (shared) {
		if (!linked || memberCount <= 1) {
			toastMessage = string::f(string::translate("Monad.toast.paramSharedAlone"), label.c_str());
		}
		else {
			int64_t leaderId = memberIds.front();
			engine::Module* leader = engine->getModule(leaderId);
			engine::ParamQuantity* leaderPq = (leader && (size_t) paramId < leader->paramQuantities.size()) ? leader->paramQuantities[paramId] : NULL;
			std::string leaderDisplay = leaderPq ? (leaderPq->getDisplayValueString() + leaderPq->getUnit()) : display;
			float leaderValue = (leader && (size_t) paramId < leader->params.size()) ? leader->params[paramId].getValue() : module->params[paramId].getValue();
			std::vector<std::string> changedLabels;
			for (int64_t mid : memberIds) {
				if (mid == leaderId)
					continue;
				engine::Module* m = engine->getModule(mid);
				if (!m || (size_t) paramId >= m->params.size())
					continue;
				if (!monadpanel::monadValuesEqual(leaderValue, m->params[paramId].getValue()))
					changedLabels.push_back(monadModuleLabel(engine, mid, groupIdCurrent));
			}
			if (!changedLabels.empty()) {
				std::string leaderLabel = monadModuleLabel(engine, leaderId);
				std::string joined;
				for (size_t i = 0; i < changedLabels.size(); i++) {
					if (i > 0)
						joined += ", ";
					joined += changedLabels[i];
				}
				toastMessage = string::f(string::translate("Monad.toast.paramSharedDiff"),
					label.c_str(), leaderDisplay.c_str(), leaderLabel.c_str(), joined.c_str());
			}
			else {
				toastMessage = string::f(string::translate("Monad.toast.paramShared"),
					label.c_str(), leaderDisplay.c_str(), memberCount - 1);
			}
		}
	}
	else {
		toastMessage = string::f(string::translate("Monad.toast.paramUnshared"), label.c_str());
	}

	const char* actionKey = shared ? "Monad.history.shareParam" : "Monad.history.unshareParam";
	std::vector<int64_t> scopeIds(1, moduleId);
	bool ok = history::runMonadMutation(engine, APP->history, scopeIds, "",
		[&]() -> std::string {
			engine::Module* m = engine->getModule(moduleId);
			std::string groupName = m ? engine->monadGetName(m) : groupNameBefore;
			return historyNameKey(actionKey, groupName);
		},
		[&]() -> bool {
			engine::Module* m = engine->getModule(moduleId);
			if (!m)
				return false;
			if (shared && !engine->monadIsLinked(m)) {
				if (!engine->monadCreate(m))
					return false;
			}
			return engine->monadSetParamShared(m, paramId, shared);
		});
	if (!ok)
		return false;
	engine::Module* live = engine->getModule(moduleId);
	std::string groupNameAfter = live ? engine->monadGetName(live) : groupNameBefore;
	std::string actionName = historyNameKey(actionKey, groupNameAfter);
	toastShow(toastMessage, actionName);
	return true;
}


PRIVATE bool monadRename(engine::Module* module, const std::string& name) {
	if (!APP || !APP->engine || !module)
		return false;
	engine::Engine* engine = APP->engine;
	if (!engine->monadIsLinked(module))
		return false;
	int64_t moduleId = module->id;
	std::string oldName = engine->monadGetName(module);
	std::string actionName = historyNameKey("Monad.history.rename", oldName);
	bool ok = history::runMonadMutation(engine, APP->history, moduleId, "", actionName,
		[&]() -> bool {
			engine::Module* m = engine->getModule(moduleId);
			return m && engine->monadSetName(m, name);
		});
	if (!ok)
		return false;
	engine::Module* live = engine->getModule(moduleId);
	std::string newName = live ? engine->monadGetName(live) : oldName;
	if (newName != oldName)
		toastShow(string::f(string::translate("Monad.toast.renamed"), newName.c_str()), actionName);
	return true;
}


} // namespace app
} // namespace rack
