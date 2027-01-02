#include <algorithm>
#include <cstdint>
#include <cstdio>

#include "Monad.hpp"
#include <engine/ParamQuantity.hpp>
#include <math.hpp>
#include <random.hpp>
#include <logger.hpp>
#include <string.hpp>


namespace rack {
namespace engine {


static const size_t kMonadNameMaxCodepoints = 64;


std::string sanitizeMonadName(const std::string& raw) {
	std::string cleaned;
	cleaned.reserve(raw.size());
	bool pendingSpace = false;
	for (unsigned char c : raw) {
		if (c < 0x20 || c == 0x7f) {
			if (!cleaned.empty())
				pendingSpace = true;
			continue;
		}
		if (c == ' ') {
			if (!cleaned.empty())
				pendingSpace = true;
			continue;
		}
		if (pendingSpace) {
			cleaned.push_back(' ');
			pendingSpace = false;
		}
		cleaned.push_back((char) c);
	}
	cleaned = string::trim(cleaned);
	if (cleaned.empty())
		return "";
	cleaned = string::truncate(cleaned, kMonadNameMaxCodepoints);
	return string::trim(cleaned);
}


std::string monadNameSuffix(int index) {
	if (index < 0)
		index = 0;
	std::string suffix;
	int n = index;
	while (true) {
		suffix.push_back((char) ('A' + (n % 26)));
		if (n < 26)
			break;
		n = n / 26 - 1;
	}
	std::reverse(suffix.begin(), suffix.end());
	return suffix;
}


MonadManager::MonadManager() {
}


MonadManager::~MonadManager() {
	clear();
}


void MonadManager::clear() {
	for (auto& pair : groups) {
		MonadGroup* group = pair.second;
		if (!group)
			continue;
		for (Module* member : group->members) {
			MonadState* ms = member ? moduleMonadState(member) : NULL;
			if (ms && ms->group == group) {
				ms->group = NULL;
				ms->linked = false;
				ms->id.clear();
				ms->name.clear();
				ms->sharedParamIds.clear();
			}
		}
		delete group;
	}
	groups.clear();
	syncGroups.clear();
	batchModules.clear();
	batchLoading = false;
}


void MonadManager::refreshSyncGroups() {
	syncGroups.clear();
	for (auto& pair : groups) {
		MonadGroup* group = pair.second;
		if (group && group->syncOutputs && group->members.size() >= 2 && group->leader) {
			syncGroups.push_back(group);
		}
	}
}


void MonadManager::updateLeader(MonadGroup* group) {
	if (!group) {
		return;
	}
	Module* leader = NULL;
	for (Module* module : group->members) {
		if (!module) {
			continue;
		}
		if (!leader || module->id < leader->id) {
			leader = module;
		}
	}
	group->leader = leader;
}


MonadGroup* MonadManager::findGroup(const std::string& id) {
	if (id.empty()) {
		return NULL;
	}
	auto it = groups.find(id);
	if (it == groups.end()) {
		return NULL;
	}
	return it->second;
}


/** Normalizes a shared parameter value through the source module's
ParamQuantity and writes the same value to both source and destination so all
members end up identical (including clamp/snap semantics). */
static void copyParamValue(Module* source, Module* destination, int paramId) {
	if (!source || !destination || paramId < 0)
		return;
	if ((size_t) paramId >= source->params.size())
		return;
	if ((size_t) paramId >= destination->params.size())
		return;
	float value = normalizeMonadParamValue(source, paramId, source->params[paramId].getValue());
	source->params[paramId].setValue(value);
	destination->params[paramId].setValue(value);
}

static void copySharedParams(Module* source, Module* destination, const MonadGroup* group) {
	if (!source || !destination || !group) {
		return;
	}
	size_t count = std::min(source->params.size(), destination->params.size());
	count = std::min(count, group->sharedMask.size());
	for (size_t i = 0; i < count; i++) {
		if (group->sharedMask[i]) {
			float value = normalizeMonadParamValue(source, (int) i, source->params[i].getValue());
			source->params[i].setValue(value);
			destination->params[i].setValue(value);
		}
	}
}


std::string MonadManager::makeDefaultName(plugin::Model* model, const std::string& excludeGroupId) const {
	std::string base;
	if (model) {
		base = sanitizeMonadName(model->name);
		if (base.empty())
			base = sanitizeMonadName(model->slug);
	}
	if (base.empty())
		base = "Monad";
	std::vector<std::string> taken;
	for (const auto& pair : groups) {
		const MonadGroup* group = pair.second;
		if (!group || group->id == excludeGroupId || group->name.empty())
			continue;
		taken.push_back(string::lowercase(group->name));
	}
	for (int i = 0; i < 100000; i++) {
		std::string suffix = monadNameSuffix(i);
		int maxBase = (int) kMonadNameMaxCodepoints - (int) suffix.size() - 1;
		if (maxBase < 1)
			maxBase = 1;
		std::string basePart = string::trim(string::truncate(base, (size_t) maxBase));
		if (basePart.empty())
			basePart = "Monad";
		std::string candidate = sanitizeMonadName(basePart + " " + suffix);
		std::string lowerCandidate = string::lowercase(candidate);
		bool used = false;
		for (const std::string& name : taken) {
			if (name == lowerCandidate) {
				used = true;
				break;
			}
		}
		if (!used)
			return candidate;
	}
	return sanitizeMonadName(base + " " + monadNameSuffix((int) groups.size()));
}


void MonadManager::setGroupName(MonadGroup* group, const std::string& name) {
	if (!group)
		return;
	std::string next = sanitizeMonadName(name);
	if (next.empty())
		next = makeDefaultName(group->model, group->id);
	group->name = next;
	for (Module* member : group->members) {
		MonadState* ms = member ? moduleMonadState(member) : NULL;
		if (ms)
			ms->name = group->name;
	}
}


void MonadManager::assignDefaultName(MonadGroup* group) {
	if (!group || !group->name.empty())
		return;
	setGroupName(group, "");
}


MonadGroup* MonadManager::createGroup(const std::string& id, Module* module, bool syncOutputs, const std::vector<int>& sharedParamIds, const std::string& name) {
	if (!module || !parseMonadId(id)) {
		return NULL;
	}
	MonadGroup* group = new MonadGroup;
	group->id = id;
	group->name = sanitizeMonadName(name);
	group->model = module->model;
	group->syncOutputs = syncOutputs;
	group->setSharedParams(sharedParamIds, module->params.size());
	group->members.push_back(module);
	group->leader = module;
	groups[id] = group;

	MonadState* ms = moduleMonadState(module);
	if (ms) {
		ms->pending = false;
		ms->linked = true;
		ms->syncOutputs = syncOutputs;
		ms->id = id;
		ms->name = group->name;
		ms->group = group;
		ms->sharedParamIds = group->getSharedParamIds();
	}
	refreshSyncGroups();
	return group;
}


void MonadManager::attachExisting(Module* module, MonadGroup* group) {
	if (!module || !group) {
		return;
	}
	auto ownedIt = groups.find(group->id);
	if (ownedIt == groups.end() || ownedIt->second != group) {
		return;
	}
	if (group->model != module->model) {
		WARN("Monad %s has a different module model, ignoring link for module %lld", group->id.c_str(), (long long) module->id);
		MonadState* ms = moduleMonadState(module);
		if (ms) {
			ms->pending = false;
			ms->linked = false;
			ms->syncOutputs = false;
			ms->id.clear();
			ms->name.clear();
			ms->group = NULL;
			ms->sharedParamIds.clear();
		}
		return;
	}
	assignDefaultName(group);
	MonadState* ms = moduleMonadState(module);
	if (group->sharedMask.size() < module->params.size()) {
		group->sharedMask.resize(module->params.size(), 0);
	}
	// A joining member snaps only shared parameters to the group's current
	// values. During a batch patch load, finalization copies only the leader's
	// shared parameters after all members are present.
	updateLeader(group);
	if (!batchLoading && group->leader && group->leader != module) {
		copySharedParams(group->leader, module, group);
	}
	if (std::find(group->members.begin(), group->members.end(), module) == group->members.end()) {
		group->members.push_back(module);
	}
	// Lowest module ID becomes the deterministic leader. The new member's shared
	// params were snapped above, so leadership only affects synchronized outputs
	// and the leader's values used when later sharing parameters.
	updateLeader(group);
	if (ms) {
		ms->pending = false;
		ms->linked = true;
		if (!batchLoading) {
			ms->syncOutputs = group->syncOutputs;
			ms->sharedParamIds.clear();
		}
		ms->id = group->id;
		ms->name = group->name;
		ms->group = group;
	}
	refreshSyncGroups();
}


void MonadManager::beginBatchLoad() {
	batchLoading = true;
	batchModules.clear();
}


void MonadManager::finishBatchLoad() {
	batchLoading = false;
	std::vector<Module*> pending;
	pending.swap(batchModules);

	// Bucket pending modules by monad ID. Mixed models sharing one ID are
	// rejected deterministically (all modules unlinked) instead of depending on
	// patch module order.
	std::map<std::string, std::vector<Module*>> byId;
	for (Module* module : pending) {
		MonadState* ms = module ? moduleMonadState(module) : NULL;
		if (!ms || !ms->pending)
			continue;
		if (!ms->linked || !parseMonadId(ms->id)) {
			ms->pending = false;
			ms->linked = false;
			ms->syncOutputs = false;
			ms->id.clear();
			ms->name.clear();
			ms->sharedParamIds.clear();
			continue;
		}
		byId[ms->id].push_back(module);
	}
	for (auto& pair : byId) {
		const std::string& id = pair.first;
		std::vector<Module*>& members = pair.second;
		if (members.empty())
			continue;
		plugin::Model* model = members[0] ? members[0]->model : NULL;
		bool mixedModels = false;
		for (Module* module : members) {
			if (!module || module->model != model) {
				mixedModels = true;
				break;
			}
		}
		if (!model || mixedModels) {
			WARN("Monad %s spans multiple module models, ignoring link", id.c_str());
			for (Module* module : members) {
				MonadState* ms = moduleMonadState(module);
				if (ms) {
					ms->pending = false;
					ms->linked = false;
					ms->syncOutputs = false;
					ms->id.clear();
					ms->name.clear();
					ms->group = NULL;
					ms->sharedParamIds.clear();
				}
			}
			continue;
		}
		std::sort(members.begin(), members.end(), [](Module* a, Module* b) {
			if (!a)
				return false;
			if (!b)
				return true;
			return a->id < b->id;
		});
		Module* leader = members[0];
		MonadState* leaderState = moduleMonadState(leader);
		if (!leaderState)
			continue;
		bool syncOutputs = leaderState->syncOutputs;
		std::vector<int> sharedParamIds = leaderState->sharedParamIds;
		// Leader's saved name wins; fall back to the first named member in ID order.
		std::string name = sanitizeMonadName(leaderState->name);
		if (name.empty()) {
			for (Module* member : members) {
				MonadState* memberState = moduleMonadState(member);
				if (memberState) {
					name = sanitizeMonadName(memberState->name);
					if (!name.empty())
						break;
				}
			}
		}
		MonadGroup* group = createGroup(id, leader, syncOutputs, sharedParamIds, name);
		if (!group)
			continue;
		for (size_t i = 1; i < members.size(); i++) {
			Module* member = members[i];
			MonadState* memberState = moduleMonadState(member);
			if (!memberState)
				continue;
			group->members.push_back(member);
			memberState->pending = false;
			memberState->linked = true;
			memberState->syncOutputs = group->syncOutputs;
			memberState->id = group->id;
			memberState->group = group;
			memberState->sharedParamIds.clear();
		}
		updateLeader(group);
		for (size_t i = 1; i < members.size(); i++) {
			copySharedParams(leader, members[i], group);
		}
	}
	// Assign default names to unnamed/legacy groups in deterministic leader-ID order.
	std::vector<MonadGroup*> unnamed;
	for (auto& pair : groups) {
		MonadGroup* group = pair.second;
		if (group && group->name.empty())
			unnamed.push_back(group);
	}
	std::sort(unnamed.begin(), unnamed.end(), [](MonadGroup* a, MonadGroup* b) {
		int64_t aid = (a && a->leader) ? a->leader->id : INT64_MAX;
		int64_t bid = (b && b->leader) ? b->leader->id : INT64_MAX;
		if (aid != bid)
			return aid < bid;
		return a && b && a->id < b->id;
	});
	for (MonadGroup* group : unnamed) {
		assignDefaultName(group);
	}
	// Mirror resolved names onto every member's serialized state.
	for (auto& pair : groups) {
		MonadGroup* group = pair.second;
		if (!group)
			continue;
		for (Module* member : group->members) {
			MonadState* ms = member ? moduleMonadState(member) : NULL;
			if (ms)
				ms->name = group->name;
		}
	}
	refreshSyncGroups();
}


void MonadManager::removeFromGroup(Module* module, bool clearState) {
	if (!module) {
		return;
	}
	MonadState* ms = moduleMonadState(module);
	MonadGroup* group = ms ? ms->group : NULL;
	if (group) {
		auto it = std::find(group->members.begin(), group->members.end(), module);
		if (it != group->members.end()) {
			group->members.erase(it);
		}
		if (ms) {
			ms->group = NULL;
		}
		if (group->members.empty()) {
			auto groupIt = groups.find(group->id);
			if (groupIt != groups.end() && groupIt->second == group) {
				groups.erase(groupIt);
			}
			delete group;
		}
		else {
			updateLeader(group);
		}
	}
	if (clearState && ms) {
		ms->pending = false;
		ms->linked = false;
		ms->syncOutputs = false;
		ms->id.clear();
		ms->name.clear();
		ms->group = NULL;
		ms->sharedParamIds.clear();
	}
	refreshSyncGroups();
}


void MonadManager::attachOrCreate(Module* module, const std::string& id, bool syncOutputs, const std::vector<int>& sharedParamIds, const std::string& name) {
	if (!module || !parseMonadId(id)) {
		return;
	}
	MonadGroup* group = findGroup(id);
	if (!group) {
		group = createGroup(id, module, syncOutputs, sharedParamIds, name);
		if (group)
			assignDefaultName(group);
		return;
	}
	if (group->model != module->model) {
		WARN("Monad %s belongs to a different module model; ignoring link for module %lld", id.c_str(), (long long) module->id);
		MonadState* ms = moduleMonadState(module);
		if (ms) {
			ms->pending = false;
			ms->linked = false;
			ms->syncOutputs = false;
			ms->id.clear();
			ms->name.clear();
			ms->group = NULL;
			ms->sharedParamIds.clear();
		}
		return;
	}
	attachExisting(module, group);
}


void MonadManager::addModule(Module* module) {
	if (!module) {
		return;
	}
	MonadState* ms = moduleMonadState(module);
	if (!ms) {
		return;
	}
	// Remove any stale pointer if the same module was re-added without cleanup.
	if (ms->group) {
		removeFromGroup(module, false);
	}
	ms->group = NULL;
	if (ms->pending && batchLoading) {
		// Keep pending metadata; finishBatchLoad() resolves groups after all
		// modules (and their final IDs) are present.
		batchModules.push_back(module);
		return;
	}
	if (ms->pending) {
		bool wantsLink = ms->linked;
		std::string id = ms->id;
		std::string name = ms->name;
		bool syncOutputs = ms->syncOutputs;
		std::vector<int> sharedParamIds = ms->sharedParamIds;
		ms->pending = false;
		if (wantsLink && parseMonadId(id)) {
			attachOrCreate(module, id, syncOutputs, sharedParamIds, name);
		}
		else {
			ms->linked = false;
			ms->syncOutputs = false;
			ms->id.clear();
			ms->name.clear();
			ms->sharedParamIds.clear();
		}
	}
	else {
		ms->linked = false;
		ms->syncOutputs = false;
		ms->id.clear();
		ms->name.clear();
		ms->sharedParamIds.clear();
	}
}


void MonadManager::removeModule(Module* module) {
	removeFromGroup(module, true);
}


void MonadManager::detachForReload(Module* module) {
	if (!module) {
		return;
	}
	MonadState* ms = moduleMonadState(module);
	if (!ms) {
		return;
	}
	if (ms->group) {
		removeFromGroup(module, false);
	}
	ms->pending = false;
	ms->group = NULL;
	ms->linked = false;
	ms->syncOutputs = false;
	ms->id.clear();
	ms->name.clear();
	ms->sharedParamIds.clear();
}


MonadGroup* MonadManager::ownedGroup(Module* module) const {
	if (!module)
		return NULL;
	MonadState* ms = moduleMonadState(module);
	if (!ms || !ms->group)
		return NULL;
	MonadGroup* group = ms->group;
	auto it = groups.find(group->id);
	if (it == groups.end() || it->second != group)
		return NULL;
	if (std::find(group->members.begin(), group->members.end(), module) == group->members.end())
		return NULL;
	return group;
}


void MonadManager::restoreAfterFailedReload(Module* module, const std::string& id, bool syncOutputs, const std::vector<int>& sharedParamIds, const std::string& name) {
	if (!module)
		return;
	MonadState* ms = moduleMonadState(module);
	if (!ms)
		return;
	if (!parseMonadId(id)) {
		ms->pending = false;
		ms->linked = false;
		ms->syncOutputs = false;
		ms->id.clear();
		ms->name.clear();
		ms->group = NULL;
		ms->sharedParamIds.clear();
		return;
	}
	MonadGroup* group = findGroup(id);
	if (group && group->model == module->model) {
		if (std::find(group->members.begin(), group->members.end(), module) == group->members.end()) {
			group->members.push_back(module);
		}
		updateLeader(group);
		ms->pending = false;
		ms->linked = true;
		ms->syncOutputs = group->syncOutputs;
		ms->id = group->id;
		ms->name = group->name;
		ms->group = group;
		ms->sharedParamIds.clear();
		refreshSyncGroups();
		return;
	}
	ms->pending = false;
	ms->linked = false;
	ms->syncOutputs = false;
	ms->id.clear();
	ms->name.clear();
	ms->group = NULL;
	ms->sharedParamIds.clear();
	attachOrCreate(module, id, syncOutputs, sharedParamIds, name);
}


void MonadManager::reconcileModule(Module* module) {
	if (!module) {
		return;
	}
	MonadState* ms = moduleMonadState(module);
	if (!ms) {
		return;
	}
	bool wantsLink = ms->linked && parseMonadId(ms->id);
	MonadGroup* group = ms->group;
	if (group) {
		if (!wantsLink || group->model != module->model || group->id != ms->id) {
			removeFromGroup(module, false);
			group = NULL;
		}
	}
	if (wantsLink) {
		if (group) {
			// Same group: live group mask/sync settings are authoritative; JSON
			// parameters already propagated through Engine::setParamValue for
			// shared params only. Keep membership and mirror group metadata.
			if (std::find(group->members.begin(), group->members.end(), module) == group->members.end()) {
				group->members.push_back(module);
			}
			updateLeader(group);
			ms->pending = false;
			ms->linked = true;
			ms->syncOutputs = group->syncOutputs;
			ms->id = group->id;
			ms->name = group->name;
			ms->group = group;
			ms->sharedParamIds.clear();
		}
		else {
			ms->pending = false;
			std::vector<int> sharedParamIds = ms->sharedParamIds;
			attachOrCreate(module, ms->id, ms->syncOutputs, sharedParamIds, ms->name);
		}
	}
	else {
		if (ms->group) {
			removeFromGroup(module, true);
		}
		else {
			ms->pending = false;
			ms->linked = false;
			ms->syncOutputs = false;
			ms->id.clear();
			ms->name.clear();
			ms->sharedParamIds.clear();
		}
	}
	ms->pending = false;
}


bool MonadManager::create(Module* module) {
	if (!module) {
		return false;
	}
	MonadState* ms = moduleMonadState(module);
	if (!ms || ms->group) {
		return false;
	}
	std::string id = generateMonadId();
	while (groups.count(id)) {
		id = generateMonadId();
	}
	MonadGroup* group = createGroup(id, module, false, std::vector<int>());
	if (!group)
		return false;
	assignDefaultName(group);
	return true;
}


bool MonadManager::join(Module* module, const std::string& id) {
	if (!module || !parseMonadId(id)) {
		return false;
	}
	MonadState* ms = moduleMonadState(module);
	if (!ms) {
		return false;
	}
	MonadGroup* group = findGroup(id);
	if (!group) {
		return false;
	}
	if (group->model != module->model) {
		return false;
	}
	MonadGroup* current = ownedGroup(module);
	if (ms->group && !current) {
		// Module belongs to another Engine; never mutate it from this manager.
		return false;
	}
	if (current == group) {
		return true;
	}
	if (current) {
		removeFromGroup(module, false);
	}
	attachExisting(module, group);
	return ownedGroup(module) == group;
}


bool MonadManager::unlink(Module* module) {
	if (!module) {
		return false;
	}
	MonadState* ms = moduleMonadState(module);
	if (!ms) {
		return false;
	}
	if (ms->group && !ownedGroup(module)) {
		return false;
	}
	bool wasLinked = ownedGroup(module) != NULL || ms->linked;
	removeFromGroup(module, true);
	return wasLinked;
}


bool MonadManager::setSyncOutputs(Module* module, bool syncOutputs) {
	if (!module) {
		return false;
	}
	MonadGroup* group = ownedGroup(module);
	if (!group) {
		return false;
	}
	if (group->syncOutputs != syncOutputs) {
		group->syncOutputs = syncOutputs;
		for (Module* member : group->members) {
			MonadState* memberState = moduleMonadState(member);
			if (memberState) {
				memberState->syncOutputs = syncOutputs;
			}
		}
		refreshSyncGroups();
	}
	return true;
}


bool MonadManager::setName(Module* module, const std::string& name) {
	MonadGroup* group = ownedGroup(module);
	if (!group)
		return false;
	std::string next = sanitizeMonadName(name);
	if (next.empty())
		next = makeDefaultName(group->model, group->id);
	if (next == group->name) {
		for (Module* member : group->members) {
			MonadState* ms = member ? moduleMonadState(member) : NULL;
			if (ms)
				ms->name = group->name;
		}
		return true;
	}
	group->name = next;
	for (Module* member : group->members) {
		MonadState* ms = member ? moduleMonadState(member) : NULL;
		if (ms)
			ms->name = group->name;
	}
	return true;
}


bool MonadManager::getName(Module* module, std::string* name) const {
	MonadGroup* group = ownedGroup(module);
	if (!group)
		return false;
	if (name)
		*name = group->name;
	return true;
}


bool MonadManager::setParamShared(Module* module, int paramId, bool shared) {
	if (!module || paramId < 0 || (size_t) paramId >= module->params.size()) {
		return false;
	}
	MonadGroup* group = ownedGroup(module);
	if (!group) {
		return false;
	}
	if (group->sharedMask.size() < module->params.size()) {
		group->sharedMask.resize(module->params.size(), 0);
	}
	bool currentlyShared = group->isParamShared(paramId);
	if (currentlyShared == shared) {
		return true;
	}
	if (shared) {
		group->sharedMask[paramId] = 1;
		updateLeader(group);
		Module* leader = group->leader;
		if (leader) {
			// Snapshot the leader's current value to every other member.
			for (Module* member : group->members) {
				if (!member || member == leader) {
					continue;
				}
				copyParamValue(leader, member, paramId);
			}
		}
	}
	else {
		// Toggling OFF leaves every member at its current value and independent.
		group->sharedMask[paramId] = 0;
	}
	return true;
}


bool MonadManager::isParamShared(Module* module, int paramId) const {
	MonadGroup* group = ownedGroup(module);
	return group && group->isParamShared(paramId);
}


std::vector<int> MonadManager::getSharedParamIds(Module* module) const {
	MonadGroup* group = ownedGroup(module);
	if (!group) {
		return std::vector<int>();
	}
	return group->getSharedParamIds();
}


bool MonadManager::getInfo(Module* module, std::string* id, int* memberCount, bool* syncOutputs, std::string* name) const {
	MonadGroup* group = ownedGroup(module);
	if (!group) {
		return false;
	}
	if (id) {
		*id = group->id;
	}
	if (memberCount) {
		*memberCount = (int) group->members.size();
	}
	if (syncOutputs) {
		*syncOutputs = group->syncOutputs;
	}
	if (name) {
		*name = group->name;
	}
	return true;
}


std::vector<std::string> MonadManager::getGroupIds(plugin::Model* model) const {
	std::vector<std::string> ids;
	for (const auto& pair : groups) {
		const MonadGroup* group = pair.second;
		if (!group || !group->model) {
			continue;
		}
		if (model && group->model != model) {
			continue;
		}
		if (!group->members.empty()) {
			ids.push_back(group->id);
		}
	}
	return ids;
}


int MonadManager::getGroupMemberCount(const std::string& id) const {
	auto it = groups.find(id);
	if (it == groups.end() || !it->second) {
		return 0;
	}
	return (int) it->second->members.size();
}


std::vector<int64_t> MonadManager::getGroupMemberIds(const std::string& id) const {
	std::vector<int64_t> ids;
	auto it = groups.find(id);
	if (it == groups.end() || !it->second) {
		return ids;
	}
	for (Module* module : it->second->members) {
		if (module) {
			ids.push_back(module->id);
		}
	}
	std::sort(ids.begin(), ids.end());
	return ids;
}


void MonadManager::writePeerParams(Module* source, int paramId, float value) const {
	if (!source || paramId < 0) {
		return;
	}
	MonadGroup* group = ownedGroup(source);
	if (!group) {
		return;
	}
	if (!group->isParamShared(paramId)) {
		return;
	}
	for (Module* member : group->members) {
		if (!member || member == source) {
			continue;
		}
		if ((size_t) paramId >= member->params.size()) {
			continue;
		}
		// The source value was normalized once through the writing module's
		// ParamQuantity; write the exact same value so peers stay identical
		// (including during smoothing ramps) without virtual PQ calls per frame.
		member->params[paramId].setValue(value);
	}
}


bool MonadManager::sameGroup(Module* a, Module* b) const {
	if (!a || !b) {
		return false;
	}
	MonadGroup* aGroup = ownedGroup(a);
	MonadGroup* bGroup = ownedGroup(b);
	return aGroup && aGroup == bGroup;
}


bool MonadManager::isInGroup(Module* module) const {
	return ownedGroup(module) != NULL;
}


void MonadManager::syncOutputs() {
	for (MonadGroup* group : syncGroups) {
		if (!group || !group->leader) {
			continue;
		}
		Module* leader = group->leader;
		size_t leaderOutputCount = leader->outputs.size();
		for (Module* member : group->members) {
			if (!member || member == leader) {
				continue;
			}
			size_t outputCount = std::min(leaderOutputCount, member->outputs.size());
			for (size_t portId = 0; portId < outputCount; portId++) {
				Output& source = leader->outputs[portId];
				Output& destination = member->outputs[portId];
				uint8_t sourceChannels = source.channels;
				if (sourceChannels > PORT_MAX_CHANNELS) {
					sourceChannels = PORT_MAX_CHANNELS;
				}
				if (sourceChannels == 0) {
					// Leader output disconnected: Rack modules skip computing
					// disconnected outputs, so keep the follower's own valid
					// output instead of overwriting it with stale leader data.
					continue;
				}
				if (destination.channels == 0) {
					// Never fabricate a connection on a disconnected follower;
					// clear any stale voltages above its 0 channels.
					for (int c = 0; c < PORT_MAX_CHANNELS; c++) {
						destination.voltages[c] = 0.f;
					}
					destination.channels = 0;
					continue;
				}
				for (int c = 0; c < sourceChannels; c++) {
					destination.voltages[c] = source.voltages[c];
				}
				for (int c = sourceChannels; c < PORT_MAX_CHANNELS; c++) {
					destination.voltages[c] = 0.f;
				}
				destination.channels = sourceChannels;
			}
		}
	}
}


std::string generateMonadId() {
	char buffer[64];
	uint64_t value = random::u64();
	std::snprintf(buffer, sizeof(buffer), "monad-%016llx", (unsigned long long) value);
	return std::string(buffer);
}


bool parseMonadId(const std::string& id) {
	if (id.empty() || id.size() > 64) {
		return false;
	}
	for (char c : id) {
		bool valid = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
			(c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
		if (!valid) {
			return false;
		}
	}
	return true;
}


bool extractMonadJson(json_t* rootJ, std::string* id, bool* syncOutputs, std::vector<int>* sharedParamIds, std::string* name) {
	if (id) {
		id->clear();
	}
	if (syncOutputs) {
		*syncOutputs = false;
	}
	if (sharedParamIds) {
		sharedParamIds->clear();
	}
	if (name) {
		name->clear();
	}
	if (!rootJ || !json_is_object(rootJ)) {
		return false;
	}
	json_t* monadJ = json_object_get(rootJ, "monad");
	if (!monadJ || !json_is_object(monadJ)) {
		return false;
	}
	json_t* idJ = json_object_get(monadJ, "id");
	if (!idJ || !json_is_string(idJ)) {
		return false;
	}
	const char* idString = json_string_value(idJ);
	if (!idString) {
		return false;
	}
	std::string parsedId(idString);
	if (!parseMonadId(parsedId)) {
		return false;
	}
	if (id) {
		*id = parsedId;
	}
	if (name) {
		json_t* nameJ = json_object_get(monadJ, "name");
		if (nameJ && json_is_string(nameJ)) {
			const char* nameString = json_string_value(nameJ);
			if (nameString)
				*name = sanitizeMonadName(nameString);
		}
	}
	if (syncOutputs) {
		json_t* syncJ = json_object_get(monadJ, "syncOutputs");
		*syncOutputs = syncJ ? json_is_true(syncJ) : false;
	}
	if (sharedParamIds) {
		json_t* sharedJ = json_object_get(monadJ, "sharedParams");
		if (!sharedJ)
			sharedJ = json_object_get(monadJ, "params");
		if (sharedJ && json_is_array(sharedJ)) {
			size_t index;
			json_t* paramJ;
			json_array_foreach(sharedJ, index, paramJ) {
				if (sharedParamIds->size() >= 4096)
					break;
				if (!json_is_integer(paramJ))
					continue;
				json_int_t value = json_integer_value(paramJ);
				if (value < 0 || value > 65535)
					continue;
				sharedParamIds->push_back((int) value);
			}
			std::sort(sharedParamIds->begin(), sharedParamIds->end());
			sharedParamIds->erase(std::unique(sharedParamIds->begin(), sharedParamIds->end()), sharedParamIds->end());
		}
	}
	return true;
}


float normalizeMonadParamValue(Module* module, int paramId, float value) {
	if (!module || paramId < 0 || (size_t) paramId >= module->paramQuantities.size()) {
		return value;
	}
	ParamQuantity* pq = module->paramQuantities[paramId];
	if (!pq) {
		return value;
	}
	value = math::clampSafe(value, pq->getMinValue(), pq->getMaxValue());
	if (pq->snapEnabled) {
		value = std::round(value);
	}
	return value;
}


} // namespace engine
} // namespace rack
