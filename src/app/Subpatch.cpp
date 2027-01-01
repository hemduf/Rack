#include <app/Subpatch.hpp>
#include <app/Scene.hpp>
#include <app/RackWidget.hpp>
#include <app/ModuleWidget.hpp>
#include <app/PortWidget.hpp>
#include <app/NodalView.hpp>
#include <app/CableWidget.hpp>
#include <context.hpp>
#include <settings.hpp>
#include <history.hpp>
#include <string.hpp>
#include <color.hpp>
#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <engine/Cable.hpp>
#include <engine/PortInfo.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <utility>


namespace rack {
namespace app {
namespace subpatch {


////////////////////
// Storage
////////////////////


static std::map<engine::Engine*, Manager>& managers() {
	static std::map<engine::Engine*, Manager> map;
	return map;
}


Manager& get(engine::Engine* engine) {
	if (!engine)
		engine = APP->engine;
	return managers()[engine];
}


void clear(engine::Engine* engine) {
	if (!engine)
		engine = APP->engine;
	Manager& m = managers()[engine];
	m.subpatches.clear();
	m.moduleParent.clear();
	m.virtualPorts.clear();
	m.nextId = 1;
	m.focus = 0;
	m.backStack.clear();
	m.forwardStack.clear();
	m.selectedSubpatches.clear();
	m.jackPositions.clear();
	m.revision++;
}


void release(engine::Engine* engine) {
	managers().erase(engine);
}


void touch(Manager& m) {
	m.revision++;
}


////////////////////
// Names & colors
////////////////////


static const NVGcolor kFallbackColors[] = {
	nvgRGB(0xf3, 0x37, 0x4b), // VCV Rack cable red
	nvgRGB(0xff, 0xb4, 0x37), // VCV Rack cable yellow
	nvgRGB(0x00, 0xb5, 0x6e), // VCV Rack cable green
	nvgRGB(0x36, 0x95, 0xef), // VCV Rack cable blue
	nvgRGB(0x8b, 0x4a, 0xde), // VCV Rack cable purple
};


std::vector<NVGcolor> colorPalette() {
	if (!settings::cableColors.empty())
		return settings::cableColors;
	return std::vector<NVGcolor>(kFallbackColors, kFallbackColors + sizeof(kFallbackColors) / sizeof(kFallbackColors[0]));
}


std::string defaultName(Manager& m) {
	std::set<std::string> used;
	for (auto& pair : m.subpatches)
		used.insert(pair.second.name);
	for (int i = 1; i < 10000; i++) {
		std::string name = string::f("Group %d", i);
		if (!used.count(name))
			return name;
	}
	return "Group";
}


NVGcolor nextColor(Manager& m) {
	std::vector<NVGcolor> colors = colorPalette();
	if (colors.empty())
		return nvgRGB(0x80, 0x80, 0x80);
	return colors[m.subpatches.size() % colors.size()];
}


////////////////////
// Hierarchy queries
////////////////////


int64_t moduleParent(Manager& m, int64_t moduleId) {
	auto it = m.moduleParent.find(moduleId);
	return it == m.moduleParent.end() ? 0 : it->second;
}


bool isSubpatchInSubtree(Manager& m, int64_t subId, int64_t ancestorId) {
	if (ancestorId == 0)
		return true;
	if (subId == 0)
		return false;
	int64_t cur = subId;
	int guard = 0;
	while (cur != 0 && guard++ < 1000) {
		if (cur == ancestorId)
			return true;
		auto it = m.subpatches.find(cur);
		if (it == m.subpatches.end())
			return false;
		cur = it->second.parent;
	}
	return false;
}


bool isModuleInSubtree(Manager& m, int64_t moduleId, int64_t subpatchId) {
	if (subpatchId == 0)
		return true;
	int64_t cur = moduleParent(m, moduleId);
	int guard = 0;
	while (cur != 0 && guard++ < 1000) {
		if (cur == subpatchId)
			return true;
		auto it = m.subpatches.find(cur);
		if (it == m.subpatches.end())
			return false;
		cur = it->second.parent;
	}
	return false;
}


bool isSubpatchForceExpanded(Manager& m, int64_t subpatchId) {
	if (subpatchId == 0 || m.focus == 0 || !m.subpatches.count(m.focus))
		return false;
	return subpatchId == m.focus || isSubpatchInSubtree(m, m.focus, subpatchId);
}


bool isModuleHiddenInRack(Manager& m, int64_t moduleId) {
	int64_t focus = (m.focus != 0 && m.subpatches.count(m.focus)) ? m.focus : 0;
	int64_t parent = moduleParent(m, moduleId);
	if (focus != 0)
		return parent != focus;
	int64_t cur = parent;
	int guard = 0;
	while (cur != 0 && guard++ < 1000) {
		auto it = m.subpatches.find(cur);
		if (it == m.subpatches.end())
			break;
		if (it->second.collapsed)
			return true;
		cur = it->second.parent;
	}
	return false;
}


std::vector<int64_t> childModules(Manager& m, int64_t parentId) {
	std::vector<int64_t> out;
	if (parentId == 0) {
		for (auto& pair : m.moduleParent) {
			if (pair.second == 0)
				out.push_back(pair.first);
		}
		// Modules without an explicit entry are at root.
		if (APP && APP->engine) {
			std::vector<int64_t> ids = APP->engine->getModuleIds();
			for (int64_t id : ids) {
				if (!m.moduleParent.count(id))
					out.push_back(id);
			}
		}
	}
	else {
		for (auto& pair : m.moduleParent) {
			if (pair.second == parentId)
				out.push_back(pair.first);
		}
	}
	return out;
}


std::vector<int64_t> childSubpatches(Manager& m, int64_t parentId) {
	std::vector<int64_t> out;
	for (auto& pair : m.subpatches) {
		if (pair.second.parent == parentId)
			out.push_back(pair.first);
	}
	return out;
}


std::map<int64_t, std::vector<int64_t>> childSubpatchIndex(Manager& m) {
	std::map<int64_t, std::vector<int64_t>> index;
	for (auto& pair : m.subpatches)
		index[pair.second.parent].push_back(pair.first);
	return index;
}


std::map<int64_t, int> subpatchDepthIndex(Manager& m) {
	std::map<int64_t, int> depths;
	for (auto& pair : m.subpatches) {
		if (depths.count(pair.first))
			continue;
		std::vector<int64_t> stack;
		int64_t cur = pair.first;
		int guard = 0;
		while (cur != 0 && !depths.count(cur) && guard++ < 1000) {
			auto it = m.subpatches.find(cur);
			if (it == m.subpatches.end()) {
				cur = 0;
				break;
			}
			stack.push_back(cur);
			cur = it->second.parent;
		}
		int depth = 0;
		auto dit = depths.find(cur);
		if (dit != depths.end())
			depth = dit->second;
		for (auto rit = stack.rbegin(); rit != stack.rend(); ++rit)
			depths[*rit] = ++depth;
	}
	return depths;
}


std::vector<int64_t> subtreeSubpatches(Manager& m, int64_t subpatchId) {
	std::vector<int64_t> out;
	if (subpatchId == 0) {
		out.reserve(m.subpatches.size());
		for (auto& pair : m.subpatches)
			out.push_back(pair.first);
		return out;
	}
	if (!m.subpatches.count(subpatchId))
		return out;
	auto children = childSubpatchIndex(m);
	out.push_back(subpatchId);
	std::set<int64_t> seen;
	seen.insert(subpatchId);
	for (size_t i = 0; i < out.size(); i++) {
		auto it = children.find(out[i]);
		if (it == children.end())
			continue;
		for (int64_t c : it->second) {
			if (seen.insert(c).second)
				out.push_back(c);
		}
	}
	return out;
}


std::vector<int64_t> subtreeModules(Manager& m, int64_t subpatchId) {
	std::vector<int64_t> out;
	if (subpatchId == 0) {
		out.reserve(m.moduleParent.size());
		std::set<int64_t> seen;
		for (auto& pair : m.moduleParent) {
			out.push_back(pair.first);
			seen.insert(pair.first);
		}
		if (APP && APP->engine) {
			std::vector<int64_t> ids = APP->engine->getModuleIds();
			for (int64_t id : ids) {
				if (!seen.count(id))
					out.push_back(id);
			}
		}
		return out;
	}
	if (!m.subpatches.count(subpatchId))
		return out;
	std::vector<int64_t> subs = subtreeSubpatches(m, subpatchId);
	std::set<int64_t> subSet(subs.begin(), subs.end());
	for (auto& pair : m.moduleParent) {
		if (subSet.count(pair.second))
			out.push_back(pair.first);
	}
	return out;
}


std::vector<int64_t> pathToRoot(Manager& m, int64_t id) {
	std::vector<int64_t> path;
	int guard = 0;
	while (id != 0 && guard++ < 1000) {
		auto it = m.subpatches.find(id);
		if (it == m.subpatches.end())
			break;
		path.push_back(id);
		id = it->second.parent;
	}
	std::reverse(path.begin(), path.end());
	return path;
}


int64_t deepestSubpatchForModule(Manager& m, int64_t moduleId) {
	int64_t cur = moduleParent(m, moduleId);
	int64_t deepest = 0;
	int guard = 0;
	while (cur != 0 && guard++ < 1000) {
		if (m.subpatches.count(cur))
			deepest = cur;
		auto it = m.subpatches.find(cur);
		if (it == m.subpatches.end())
			break;
		cur = it->second.parent;
	}
	return deepest;
}


////////////////////
// Ports
////////////////////


std::string uniquePortName(Manager& m, int64_t subpatchId, const std::string& base) {
	std::string clean = base.empty() ? "Port" : base;
	std::set<std::string> used;
	for (auto& pair : m.virtualPorts) {
		if (pair.second.subpatchId == subpatchId)
			used.insert(pair.second.name);
	}
	if (used.insert(clean).second)
		return clean;
	for (int i = 2; i < 10000; i++) {
		std::string candidate = string::f("%s %d", clean.c_str(), i);
		if (used.insert(candidate).second)
			return candidate;
	}
	return clean;
}


static std::string basePortName(int64_t moduleId, int portId, bool isInput) {
	engine::Module* module = (APP && APP->engine) ? APP->engine->getModule(moduleId) : NULL;
	if (!module)
		return string::f("Port %d", portId);
	std::string moduleName = module->model ? module->model->name : "Module";
	engine::PortInfo* info = NULL;
	if (isInput) {
		if (portId >= 0 && portId < (int) module->inputInfos.size())
			info = module->inputInfos[portId];
	}
	else {
		if (portId >= 0 && portId < (int) module->outputInfos.size())
			info = module->outputInfos[portId];
	}
	std::string portName = (info && !info->getName().empty()) ? info->getName() : string::f("Port %d", portId + 1);
	return moduleName + " " + portName;
}


bool virtualPortContains(const VirtualPort& vp, int64_t moduleId, int portId) {
	for (const PortTarget& t : vp.targets) {
		if (t.moduleId == moduleId && t.portId == portId)
			return true;
	}
	return false;
}


VirtualPort* findVirtualPort(Manager& m, int64_t subpatchId, int64_t moduleId, int portId, bool isInput) {
	for (auto& pair : m.virtualPorts) {
		VirtualPort& vp = pair.second;
		if (vp.subpatchId == subpatchId && vp.isInput == isInput && virtualPortContains(vp, moduleId, portId))
			return &vp;
	}
	return NULL;
}


VirtualPort* findVirtualPortContaining(Manager& m, int64_t subpatchId, int64_t moduleId, int portId, bool isInput) {
	return findVirtualPort(m, subpatchId, moduleId, portId, isInput);
}


VirtualPort* findVirtualPortById(Manager& m, int64_t virtualPortId) {
	auto it = m.virtualPorts.find(virtualPortId);
	return it == m.virtualPorts.end() ? NULL : &it->second;
}


VirtualPort* addVirtualPort(Manager& m, int64_t subpatchId, int64_t moduleId, int portId, bool isInput, const std::string& name) {
	if (!m.subpatches.count(subpatchId))
		return NULL;
	if (VirtualPort* existing = findVirtualPort(m, subpatchId, moduleId, portId, isInput))
		return existing;
	VirtualPort vp;
	vp.id = m.nextId++;
	vp.subpatchId = subpatchId;
	vp.isInput = isInput;
	PortTarget target;
	target.moduleId = moduleId;
	target.portId = portId;
	vp.targets.push_back(target);
	vp.name = uniquePortName(m, subpatchId, name.empty() ? basePortName(moduleId, portId, isInput) : name);
	m.virtualPorts[vp.id] = vp;
	touch(m);
	return &m.virtualPorts[vp.id];
}


VirtualPort* addVirtualPortWithId(Manager& m, int64_t id, int64_t subpatchId, int64_t moduleId, int portId, bool isInput, const std::string& name) {
	if (id <= 0 || !m.subpatches.count(subpatchId))
		return NULL;
	auto existing = m.virtualPorts.find(id);
	if (existing != m.virtualPorts.end())
		return &existing->second;
	if (findVirtualPort(m, subpatchId, moduleId, portId, isInput))
		return NULL;
	VirtualPort vp;
	vp.id = id;
	vp.subpatchId = subpatchId;
	vp.isInput = isInput;
	PortTarget target;
	target.moduleId = moduleId;
	target.portId = portId;
	vp.targets.push_back(target);
	vp.name = name.empty() ? basePortName(moduleId, portId, isInput) : name;
	m.virtualPorts[id] = vp;
	if (m.nextId <= id)
		m.nextId = id + 1;
	touch(m);
	return &m.virtualPorts[id];
}


bool addVirtualPortTarget(Manager& m, int64_t virtualPortId, int64_t moduleId, int portId) {
	auto it = m.virtualPorts.find(virtualPortId);
	if (it == m.virtualPorts.end())
		return false;
	VirtualPort& vp = it->second;
	if (virtualPortContains(vp, moduleId, portId))
		return true;
	// A physical port can only belong to one virtual port of the same subpatch/direction.
	if (findVirtualPort(m, vp.subpatchId, moduleId, portId, vp.isInput))
		return false;
	if (APP && APP->engine) {
		engine::Module* module = APP->engine->getModule(moduleId);
		if (!module)
			return false;
		if (vp.isInput) {
			if (portId < 0 || portId >= (int) module->inputInfos.size())
				return false;
		}
		else {
			if (portId < 0 || portId >= (int) module->outputInfos.size())
				return false;
		}
	}
	PortTarget target;
	target.moduleId = moduleId;
	target.portId = portId;
	vp.targets.push_back(target);
	touch(m);
	return true;
}


void removeVirtualPortTarget(Manager& m, int64_t virtualPortId, int64_t moduleId, int portId) {
	auto it = m.virtualPorts.find(virtualPortId);
	if (it == m.virtualPorts.end())
		return;
	VirtualPort& vp = it->second;
	for (auto tit = vp.targets.begin(); tit != vp.targets.end(); ++tit) {
		if (tit->moduleId == moduleId && tit->portId == portId) {
			vp.targets.erase(tit);
			break;
		}
	}
	if (vp.targets.empty()) {
		m.jackPositions.erase(virtualPortId);
		m.virtualPorts.erase(it);
	}
	touch(m);
}


void removeVirtualPort(Manager& m, int64_t virtualPortId) {
	m.virtualPorts.erase(virtualPortId);
	m.jackPositions.erase(virtualPortId);
	touch(m);
}


std::vector<const VirtualPort*> virtualPortsFor(Manager& m, int64_t subpatchId, bool isInput) {
	std::vector<const VirtualPort*> out;
	// Manager::virtualPorts is ordered by id, so iteration order is already sorted.
	for (auto& pair : m.virtualPorts) {
		const VirtualPort& vp = pair.second;
		if (vp.subpatchId == subpatchId && vp.isInput == isInput)
			out.push_back(&vp);
	}
	return out;
}


void pruneInvalidPorts(Manager& m) {
	for (auto it = m.virtualPorts.begin(); it != m.virtualPorts.end();) {
		VirtualPort& vp = it->second;
		bool subExists = m.subpatches.count(vp.subpatchId) > 0;
		for (auto tit = vp.targets.begin(); tit != vp.targets.end();) {
			bool moduleExists = !APP || !APP->engine || APP->engine->getModule(tit->moduleId) != NULL;
			if (!subExists || !moduleExists || !isModuleInSubtree(m, tit->moduleId, vp.subpatchId))
				tit = vp.targets.erase(tit);
			else
				++tit;
		}
		if (vp.targets.empty()) {
			m.jackPositions.erase(it->first);
			it = m.virtualPorts.erase(it);
		}
		else {
			++it;
		}
	}
}


static void pruneInvalidPortsFor(Manager& m, int64_t subId) {
	for (auto it = m.virtualPorts.begin(); it != m.virtualPorts.end();) {
		VirtualPort& vp = it->second;
		if (vp.subpatchId == subId) {
			for (auto tit = vp.targets.begin(); tit != vp.targets.end();) {
				if (!isModuleInSubtree(m, tit->moduleId, subId))
					tit = vp.targets.erase(tit);
				else
					++tit;
			}
			if (vp.targets.empty()) {
				m.jackPositions.erase(it->first);
				it = m.virtualPorts.erase(it);
				continue;
			}
		}
		++it;
	}
}


int64_t boundaryVirtualPortForCable(Manager& m, engine::Cable* cable, int64_t moduleId, int portId, bool isInput) {
	if (!cable || !cable->inputModule || !cable->outputModule)
		return 0;
	// Walk from the innermost containing subpatch outwards.
	int64_t cur = deepestSubpatchForModule(m, moduleId);
	int guard = 0;
	while (cur != 0 && guard++ < 1000) {
		// Only boundary cables: the other end must be outside this subpatch.
		int64_t otherModuleId = isInput ? cable->outputModule->id : cable->inputModule->id;
		if (!isModuleInSubtree(m, otherModuleId, cur)) {
			VirtualPort* vp = findVirtualPort(m, cur, moduleId, portId, isInput);
			if (vp)
				return vp->id;
		}
		auto it = m.subpatches.find(cur);
		if (it == m.subpatches.end())
			break;
		cur = it->second.parent;
	}
	return 0;
}


void ensureBoundaryPortsForCable(Manager& m, engine::Cable* cable, std::vector<int64_t>* createdOut) {
	if (!cable || !cable->inputModule || !cable->outputModule)
		return;
	auto ensureEndpoint = [&](int64_t moduleId, int portId, bool isInput, int64_t otherModuleId) {
		int64_t cur = deepestSubpatchForModule(m, moduleId);
		int guard = 0;
		while (cur != 0 && guard++ < 1000) {
			if (!isModuleInSubtree(m, otherModuleId, cur) && !findVirtualPort(m, cur, moduleId, portId, isInput)) {
				if (VirtualPort* vp = addVirtualPort(m, cur, moduleId, portId, isInput)) {
					if (createdOut)
						createdOut->push_back(vp->id);
				}
			}
			auto it = m.subpatches.find(cur);
			if (it == m.subpatches.end())
				break;
			cur = it->second.parent;
		}
	};
	ensureEndpoint(cable->outputModule->id, cable->outputId, false, cable->inputModule->id);
	ensureEndpoint(cable->inputModule->id, cable->inputId, true, cable->outputModule->id);
}


void autoCreateBoundaryPorts(Manager& m, int64_t subpatchId) {
	if (subpatchId == 0 || !m.subpatches.count(subpatchId))
		return;
	pruneInvalidPortsFor(m, subpatchId);
	if (!APP || !APP->engine)
		return;
	std::vector<int64_t> insideVec = subtreeModules(m, subpatchId);
	std::set<int64_t> inside(insideVec.begin(), insideVec.end());
	for (int64_t cid : APP->engine->getCableIds()) {
		engine::Cable* cable = APP->engine->getCable(cid);
		if (!cable || !cable->inputModule || !cable->outputModule)
			continue;
		bool inInput = inside.count(cable->inputModule->id) > 0;
		bool inOutput = inside.count(cable->outputModule->id) > 0;
		if (inInput && !inOutput) {
			addVirtualPort(m, subpatchId, cable->inputModule->id, cable->inputId, true);
		}
		else if (!inInput && inOutput) {
			addVirtualPort(m, subpatchId, cable->outputModule->id, cable->outputId, false);
		}
	}
	touch(m);
}


////////////////////
// Mutations
////////////////////


int64_t createSubpatch(Manager& m, int64_t parentId, const std::string& name,
                       const std::vector<int64_t>& moduleIds, const std::vector<int64_t>& subpatchIds) {
	if (parentId != 0 && !m.subpatches.count(parentId))
		parentId = 0;
	Info info;
	info.id = m.nextId++;
	info.name = name.empty() ? defaultName(m) : name;
	info.parent = parentId;
	info.color = nextColor(m);
	m.subpatches[info.id] = info;
	for (int64_t moduleId : moduleIds) {
		m.moduleParent[moduleId] = info.id;
	}
	for (int64_t subId : subpatchIds) {
		if (subId == info.id || !m.subpatches.count(subId))
			continue;
		// Do not move a subpatch into its own descendant.
		if (isSubpatchInSubtree(m, parentId, subId))
			continue;
		m.subpatches[subId].parent = info.id;
	}
	autoCreateBoundaryPorts(m, info.id);
	touch(m);
	return info.id;
}


void ungroupSubpatch(Manager& m, int64_t subpatchId) {
	auto it = m.subpatches.find(subpatchId);
	if (it == m.subpatches.end())
		return;
	int64_t parent = it->second.parent;
	for (auto& pair : m.moduleParent) {
		if (pair.second == subpatchId)
			pair.second = parent;
	}
	for (auto& pair : m.subpatches) {
		if (pair.second.parent == subpatchId)
			pair.second.parent = parent;
	}
	for (auto pit = m.virtualPorts.begin(); pit != m.virtualPorts.end();) {
		if (pit->second.subpatchId == subpatchId) {
			m.jackPositions.erase(pit->first);
			pit = m.virtualPorts.erase(pit);
		}
		else {
			++pit;
		}
	}
	m.subpatches.erase(it);
	m.selectedSubpatches.erase(subpatchId);
	if (m.focus == subpatchId)
		m.focus = parent;
	if (parent != 0)
		autoCreateBoundaryPorts(m, parent);
	pruneInvalidPorts(m);
	touch(m);
}


void deleteSubpatchTree(Manager& m, int64_t subpatchId) {
	auto it = m.subpatches.find(subpatchId);
	if (it == m.subpatches.end())
		return;
	int64_t parent = it->second.parent;
	std::vector<int64_t> subs = subtreeSubpatches(m, subpatchId);
	std::set<int64_t> subSet(subs.begin(), subs.end());
	std::vector<int64_t> modules;
	for (auto& pair : m.moduleParent) {
		if (subSet.count(pair.second))
			modules.push_back(pair.first);
	}
	for (int64_t moduleId : modules) {
		m.moduleParent.erase(moduleId);
	}
	for (auto& pair : m.moduleParent) {
		if (subSet.count(pair.second))
			pair.second = parent;
	}
	for (auto pit = m.virtualPorts.begin(); pit != m.virtualPorts.end();) {
		if (subSet.count(pit->second.subpatchId)) {
			m.jackPositions.erase(pit->first);
			pit = m.virtualPorts.erase(pit);
		}
		else {
			++pit;
		}
	}
	for (int64_t subId : subs) {
		m.subpatches.erase(subId);
		m.selectedSubpatches.erase(subId);
	}
	if (subSet.count(m.focus))
		m.focus = parent;
	pruneInvalidPorts(m);
	touch(m);
}


void moveItemsToSubpatch(Manager& m, const std::vector<int64_t>& moduleIds,
                         const std::vector<int64_t>& subpatchIds, int64_t parentId) {
	if (parentId != 0 && !m.subpatches.count(parentId))
		return;
	std::set<int64_t> oldParents;
	for (int64_t moduleId : moduleIds) {
		int64_t old = moduleParent(m, moduleId);
		if (old != 0)
			oldParents.insert(old);
		m.moduleParent[moduleId] = parentId;
		if (parentId == 0)
			m.moduleParent.erase(moduleId);
	}
	for (int64_t subId : subpatchIds) {
		auto it = m.subpatches.find(subId);
		if (it == m.subpatches.end() || subId == parentId)
			continue;
		if (isSubpatchInSubtree(m, parentId, subId))
			continue;
		if (it->second.parent != 0)
			oldParents.insert(it->second.parent);
		it->second.parent = parentId;
	}
	for (int64_t old : oldParents) {
		if (old != parentId && old != 0)
			pruneInvalidPortsFor(m, old);
	}
	pruneInvalidPorts(m);
	if (parentId != 0)
		autoCreateBoundaryPorts(m, parentId);
	touch(m);
}


void moveSubtreeNodal(Manager& m, RackWidget* rack, int64_t subpatchId, math::Vec delta) {
	if (!rack || !m.subpatches.count(subpatchId))
		return;
	for (int64_t moduleId : subtreeModules(m, subpatchId)) {
		ModuleWidget* mw = rack->getModule(moduleId);
		if (!mw)
			continue;
		math::Vec pos;
		if (rack->getNodalPos(mw, &pos))
			rack->setNodalPos(mw, pos.plus(delta));
	}
	for (int64_t subId : subtreeSubpatches(m, subpatchId)) {
		m.subpatches[subId].nodalPos = m.subpatches[subId].nodalPos.plus(delta);
	}
	touch(m);
}


////////////////////
// Selection & navigation
////////////////////


void selectSubpatch(Manager& m, int64_t id, bool selected) {
	if (id == 0 || !m.subpatches.count(id))
		return;
	if (selected)
		m.selectedSubpatches.insert(id);
	else
		m.selectedSubpatches.erase(id);
}


void clearSubpatchSelection(Manager& m) {
	m.selectedSubpatches.clear();
}


void toggleSubpatchSelection(Manager& m, int64_t id) {
	if (m.selectedSubpatches.count(id))
		m.selectedSubpatches.erase(id);
	else if (m.subpatches.count(id))
		m.selectedSubpatches.insert(id);
}


bool isSubpatchSelected(Manager& m, int64_t id) {
	return m.selectedSubpatches.count(id) > 0;
}


void navigateTo(Manager& m, int64_t id, bool pushHistory) {
	if (id != 0 && !m.subpatches.count(id))
		return;
	if (id == m.focus)
		return;
	if (pushHistory && m.focus != id) {
		m.backStack.push_back(m.focus);
		m.forwardStack.clear();
		if (m.backStack.size() > 100)
			m.backStack.erase(m.backStack.begin());
	}
	m.focus = id;
	m.selectedSubpatches.clear();
	touch(m);
}


void navigateBack(Manager& m) {
	while (!m.backStack.empty()) {
		int64_t id = m.backStack.back();
		m.backStack.pop_back();
		if (id == 0 || m.subpatches.count(id)) {
			m.forwardStack.push_back(m.focus);
			m.focus = id;
			m.selectedSubpatches.clear();
			touch(m);
			return;
		}
	}
}


void navigateForward(Manager& m) {
	while (!m.forwardStack.empty()) {
		int64_t id = m.forwardStack.back();
		m.forwardStack.pop_back();
		if (id == 0 || m.subpatches.count(id)) {
			m.backStack.push_back(m.focus);
			m.focus = id;
			m.selectedSubpatches.clear();
			touch(m);
			return;
		}
	}
}


void navigateUp(Manager& m) {
	if (m.focus == 0)
		return;
	auto it = m.subpatches.find(m.focus);
	int64_t parent = it == m.subpatches.end() ? 0 : it->second.parent;
	navigateTo(m, parent, true);
}


////////////////////
// JSON
////////////////////


static json_t* infoToJson(const Info& info, const std::vector<const VirtualPort*>& ports) {
	json_t* obj = json_object();
	json_object_set_new(obj, "id", json_integer(info.id));
	json_object_set_new(obj, "name", json_string(info.name.c_str()));
	json_object_set_new(obj, "parent", json_integer(info.parent));
	std::string colorStr = color::toHexString(info.color);
	json_object_set_new(obj, "color", json_string(colorStr.c_str()));
	json_object_set_new(obj, "collapsed", json_boolean(info.collapsed));
	json_object_set_new(obj, "nodalPos", json_pack("[f, f]", info.nodalPos.x, info.nodalPos.y));
	json_object_set_new(obj, "widthUnits", json_integer(info.widthUnits));
	json_object_set_new(obj, "heightUnits", json_integer(info.heightUnits));
	if (!info.panelDesign.empty())
		json_object_set_new(obj, "panelDesign", json_stringn(info.panelDesign.data(), info.panelDesign.size()));
	if (!info.panelSource.empty()) {
		json_object_set_new(obj, "panelName", json_string(info.panelName.c_str()));
		json_object_set_new(obj, "panelSource", json_stringn(info.panelSource.data(), info.panelSource.size()));
		json_object_set_new(obj, "panelHp", json_integer(info.panelHp));
		if (!info.panelValues.empty()) {
			json_t* valsJ = json_object();
			for (auto& vp : info.panelValues) {
				if (vp.first.empty() || vp.first.size() > 128 || !std::isfinite(vp.second))
					continue;
				json_object_set_new(valsJ, vp.first.c_str(), json_real(vp.second));
			}
			json_object_set_new(obj, "panelValues", valsJ);
		}
	}

	json_t* portsJ = json_array();
	for (const VirtualPort* vpPtr : ports) {
		if (!vpPtr)
			continue;
		const VirtualPort& vp = *vpPtr;
		json_t* portJ = json_object();
		json_object_set_new(portJ, "id", json_integer(vp.id));
		json_object_set_new(portJ, "name", json_string(vp.name.c_str()));
		json_object_set_new(portJ, "isInput", json_boolean(vp.isInput));
		json_t* targetsJ = json_array();
		for (const PortTarget& t : vp.targets) {
			json_t* targetJ = json_object();
			json_object_set_new(targetJ, "moduleId", json_integer(t.moduleId));
			json_object_set_new(targetJ, "portId", json_integer(t.portId));
			json_array_append_new(targetsJ, targetJ);
		}
		json_object_set_new(portJ, "targets", targetsJ);
		if (!vp.targets.empty()) {
			json_object_set_new(portJ, "moduleId", json_integer(vp.targets.front().moduleId));
			json_object_set_new(portJ, "portId", json_integer(vp.targets.front().portId));
		}
		json_array_append_new(portsJ, portJ);
	}
	json_object_set_new(obj, "ports", portsJ);
	return obj;
}


json_t* toJson(Manager& m) {
	json_t* rootJ = json_object();
	json_object_set_new(rootJ, "nextId", json_integer(m.nextId));

	// Bucket virtual ports by subpatch once instead of scanning them for every subpatch.
	std::map<int64_t, std::vector<const VirtualPort*>> portsBySubpatch;
	for (auto& pair : m.virtualPorts)
		portsBySubpatch[pair.second.subpatchId].push_back(&pair.second);

	json_t* subsJ = json_array();
	const std::vector<const VirtualPort*> emptyPorts;
	for (auto& pair : m.subpatches) {
		auto pit = portsBySubpatch.find(pair.second.id);
		const std::vector<const VirtualPort*>& ports = pit == portsBySubpatch.end() ? emptyPorts : pit->second;
		json_array_append_new(subsJ, infoToJson(pair.second, ports));
	}
	json_object_set_new(rootJ, "subpatches", subsJ);

	json_t* parentsJ = json_array();
	for (auto& pair : m.moduleParent) {
		if (pair.second == 0)
			continue;
		json_t* parentJ = json_object();
		json_object_set_new(parentJ, "module", json_integer(pair.first));
		json_object_set_new(parentJ, "parent", json_integer(pair.second));
		json_array_append_new(parentsJ, parentJ);
	}
	json_object_set_new(rootJ, "moduleParents", parentsJ);
	return rootJ;
}


void fromJson(Manager& m, json_t* rootJ) {
	m.subpatches.clear();
	m.moduleParent.clear();
	m.virtualPorts.clear();
	m.nextId = 1;
	m.jackPositions.clear();
	if (!rootJ || !json_is_object(rootJ)) {
		m.focus = 0;
		m.backStack.clear();
		m.forwardStack.clear();
		m.selectedSubpatches.clear();
		touch(m);
		return;
	}

	json_t* nextIdJ = json_object_get(rootJ, "nextId");
	if (nextIdJ)
		m.nextId = std::max<int64_t>(1, json_integer_value(nextIdJ));

	json_t* subsJ = json_object_get(rootJ, "subpatches");
	if (subsJ && json_is_array(subsJ)) {
		size_t i;
		json_t* subJ;
		json_array_foreach(subsJ, i, subJ) {
			if (!json_is_object(subJ))
				continue;
			Info info;
			info.id = json_integer_value(json_object_get(subJ, "id"));
			if (info.id <= 0)
				continue;
			json_t* nameJ = json_object_get(subJ, "name");
			info.name = nameJ && json_is_string(nameJ) ? json_string_value(nameJ) : "Group";
			info.parent = json_integer_value(json_object_get(subJ, "parent"));
			json_t* colorJ = json_object_get(subJ, "color");
			if (colorJ && json_is_string(colorJ)) {
				info.color = color::fromHexString(json_string_value(colorJ));
				// Migrate the old custom default palette to the VCV Rack cable palette
				static const NVGcolor oldDefaults[] = {
					nvgRGB(0x4f, 0x8c, 0xff), nvgRGB(0x8b, 0x5c, 0xf6), nvgRGB(0x14, 0xb8, 0xa6), nvgRGB(0xf5, 0x9e, 0x0b),
					nvgRGB(0xec, 0x48, 0x99), nvgRGB(0x22, 0xc5, 0x5e), nvgRGB(0xf9, 0x73, 0x16), nvgRGB(0x64, 0x74, 0x8b),
				};
				std::vector<NVGcolor> palette = colorPalette();
				if (!palette.empty()) {
					for (size_t ci = 0; ci < sizeof(oldDefaults) / sizeof(oldDefaults[0]); ci++) {
						if (color::isEqual(info.color, oldDefaults[ci])) {
							info.color = palette[ci % palette.size()];
							break;
						}
					}
				}
			}
			else {
				std::vector<NVGcolor> colors = colorPalette();
				info.color = colors.empty() ? nvgRGB(0x80, 0x80, 0x80) : colors[m.subpatches.size() % colors.size()];
			}
			info.collapsed = json_is_true(json_object_get(subJ, "collapsed"));
			json_t* posJ = json_object_get(subJ, "nodalPos");
			if (posJ) {
				double x = 0.0, y = 0.0;
				if (json_unpack(posJ, "[F, F]", &x, &y) == 0)
					info.nodalPos = math::Vec(x, y);
			}
			json_t* wJ = json_object_get(subJ, "widthUnits");
			json_t* hJ = json_object_get(subJ, "heightUnits");
			if (wJ)
				info.widthUnits = (int) math::clamp(json_integer_value(wJ), 4, 16);
			if (hJ)
				info.heightUnits = (int) math::clamp(json_integer_value(hJ), 2, 16);
			json_t* panelNameJ = json_object_get(subJ, "panelName");
			if (panelNameJ && json_is_string(panelNameJ))
				info.panelName = json_string_value(panelNameJ);
			json_t* panelSourceJ = json_object_get(subJ, "panelSource");
			if (panelSourceJ && json_is_string(panelSourceJ)) {
				size_t len = json_string_length(panelSourceJ);
				if (len > 0 && len <= 256u * 1024u)
					info.panelSource.assign(json_string_value(panelSourceJ), len);
			}
			json_t* panelHpJ = json_object_get(subJ, "panelHp");
			if (panelHpJ && json_is_integer(panelHpJ))
				info.panelHp = (int) math::clamp(json_integer_value(panelHpJ), 1, 128);
			json_t* panelDesignJ = json_object_get(subJ, "panelDesign");
			if (panelDesignJ && json_is_string(panelDesignJ)) {
				size_t len = json_string_length(panelDesignJ);
				if (len > 0 && len <= 512u * 1024u)
					info.panelDesign.assign(json_string_value(panelDesignJ), len);
			}
			json_t* panelValuesJ = json_object_get(subJ, "panelValues");
			if (panelValuesJ && json_is_object(panelValuesJ)) {
				const char* key;
				json_t* value;
				int count = 0;
				json_object_foreach(panelValuesJ, key, value) {
					if (++count > 512)
						break;
					if (!key || !*key || std::strlen(key) > 128 || !json_is_number(value))
						continue;
					double v = json_number_value(value);
					if (std::isfinite(v))
						info.panelValues[key] = (double) math::clamp((float) v, 0.f, 1.f);
				}
			}
			int64_t infoId = info.id;
			auto existingSub = m.subpatches.find(infoId);
			if (existingSub != m.subpatches.end())
				existingSub->second = std::move(info);
			else
				m.subpatches.emplace(infoId, std::move(info));
			m.nextId = std::max(m.nextId, infoId + 1);

			json_t* portsJ = json_object_get(subJ, "ports");
			if (portsJ && json_is_array(portsJ)) {
				size_t pi;
				json_t* portJ;
				json_array_foreach(portsJ, pi, portJ) {
					if (!json_is_object(portJ))
						continue;
					VirtualPort vp;
					vp.id = json_integer_value(json_object_get(portJ, "id"));
					if (vp.id <= 0)
						vp.id = m.nextId++;
					vp.subpatchId = infoId;
					json_t* pnameJ = json_object_get(portJ, "name");
					vp.name = pnameJ && json_is_string(pnameJ) ? json_string_value(pnameJ) : "Port";
					vp.isInput = json_is_true(json_object_get(portJ, "isInput"));
					json_t* targetsJ = json_object_get(portJ, "targets");
					if (targetsJ && json_is_array(targetsJ)) {
						size_t ti;
						json_t* targetJ;
						json_array_foreach(targetsJ, ti, targetJ) {
							if (!json_is_object(targetJ))
								continue;
							PortTarget target;
							target.moduleId = json_integer_value(json_object_get(targetJ, "moduleId"));
							target.portId = (int) json_integer_value(json_object_get(targetJ, "portId"));
							if (target.moduleId > 0)
								vp.targets.push_back(target);
						}
					}
					else {
						PortTarget target;
						target.moduleId = json_integer_value(json_object_get(portJ, "moduleId"));
						target.portId = (int) json_integer_value(json_object_get(portJ, "portId"));
						if (target.moduleId > 0)
							vp.targets.push_back(target);
					}
					if (vp.targets.empty())
						continue;
					int64_t vpId = vp.id;
					auto existingPort = m.virtualPorts.find(vpId);
					if (existingPort != m.virtualPorts.end())
						existingPort->second = std::move(vp);
					else
						m.virtualPorts.emplace(vpId, std::move(vp));
					m.nextId = std::max(m.nextId, vpId + 1);
				}
			}
		}
	}
	// Fix up parents pointing to missing subpatches or cycles
	size_t subCount = m.subpatches.size();
	for (auto& pair : m.subpatches) {
		if (pair.second.parent != 0 && !m.subpatches.count(pair.second.parent))
			pair.second.parent = 0;
	}
	for (auto& pair : m.subpatches) {
		int64_t cur = pair.second.parent;
		size_t guard = 0;
		while (cur != 0 && guard++ <= subCount) {
			if (cur == pair.first) {
				pair.second.parent = 0;
				break;
			}
			auto it = m.subpatches.find(cur);
			if (it == m.subpatches.end()) {
				pair.second.parent = 0;
				break;
			}
			if (it->second.parent == cur) {
				it->second.parent = 0;
				break;
			}
			cur = it->second.parent;
		}
		if (guard > subCount)
			pair.second.parent = 0;
	}

	json_t* parentsJ = json_object_get(rootJ, "moduleParents");
	if (parentsJ && json_is_array(parentsJ)) {
		size_t i;
		json_t* parentJ;
		json_array_foreach(parentsJ, i, parentJ) {
			if (!json_is_object(parentJ))
				continue;
			int64_t moduleId = json_integer_value(json_object_get(parentJ, "module"));
			int64_t parentId = json_integer_value(json_object_get(parentJ, "parent"));
			if (parentId != 0 && m.subpatches.count(parentId))
				m.moduleParent[moduleId] = parentId;
		}
	}

	if (m.focus != 0 && !m.subpatches.count(m.focus))
		m.focus = 0;
	for (auto it = m.selectedSubpatches.begin(); it != m.selectedSubpatches.end();) {
		if (!m.subpatches.count(*it))
			it = m.selectedSubpatches.erase(it);
		else
			++it;
	}
	m.backStack.erase(std::remove_if(m.backStack.begin(), m.backStack.end(), [&](int64_t id) {
		return id != 0 && !m.subpatches.count(id);
	}), m.backStack.end());
	m.forwardStack.erase(std::remove_if(m.forwardStack.begin(), m.forwardStack.end(), [&](int64_t id) {
		return id != 0 && !m.subpatches.count(id);
	}), m.forwardStack.end());
	touch(m);
}


json_t* snapshot(Manager& m) {
	json_t* rootJ = toJson(m);
	if (APP && APP->scene && APP->scene->rack) {
		json_t* nodalJ = json_array();
		for (ModuleWidget* mw : APP->scene->rack->getModules()) {
			if (!mw || !mw->module)
				continue;
			math::Vec pos;
			if (!APP->scene->rack->getNodalPos(mw, &pos))
				continue;
			json_t* entry = json_object();
			json_object_set_new(entry, "module", json_integer(mw->module->id));
			json_object_set_new(entry, "pos", json_pack("[f, f]", pos.x, pos.y));
			json_array_append_new(nodalJ, entry);
		}
		json_object_set_new(rootJ, "nodalPositions", nodalJ);
	}
	return rootJ;
}


void restore(Manager& m, json_t* rootJ) {
	fromJson(m, rootJ);
	if (rootJ && APP && APP->scene && APP->scene->rack) {
		RackWidget* rack = APP->scene->rack;
		std::vector<ModuleWidget*> modules = rack->getModules();
		std::map<int64_t, ModuleWidget*> moduleById;
		for (ModuleWidget* mw : modules) {
			if (mw && mw->module)
				moduleById[mw->module->id] = mw;
		}
		std::set<int64_t> restoredIds;
		json_t* nodalJ = json_object_get(rootJ, "nodalPositions");
		bool hasNodalSnapshot = nodalJ && json_is_array(nodalJ);
		if (hasNodalSnapshot) {
			size_t i;
			json_t* entry;
			json_array_foreach(nodalJ, i, entry) {
				if (!json_is_object(entry))
					continue;
				int64_t moduleId = json_integer_value(json_object_get(entry, "module"));
				auto mit = moduleById.find(moduleId);
				if (mit == moduleById.end() || !mit->second)
					continue;
				json_t* posJ = json_object_get(entry, "pos");
				double x = 0.0, y = 0.0;
				if (posJ && json_unpack(posJ, "[F, F]", &x, &y) == 0) {
					rack->setNodalPos(mit->second, math::Vec(x, y));
					restoredIds.insert(moduleId);
				}
			}
			// Modules that had no custom nodal position in the snapshot must not
			// keep a stale position from the current state.
			for (ModuleWidget* mw : modules) {
				if (mw && mw->module && !restoredIds.count(mw->module->id))
					rack->eraseNodalPos(mw->module->id);
			}
		}
	}
	touch(m);
}


struct SnapshotAction : history::Action {
	json_t* oldJ = NULL;
	json_t* newJ = NULL;

	~SnapshotAction() {
		if (oldJ)
			json_decref(oldJ);
		if (newJ)
			json_decref(newJ);
	}

	void undo() override {
		restore(get(), oldJ);
	}

	void redo() override {
		restore(get(), newJ);
	}
};


history::Action* makeSnapshotAction(const std::string& name, json_t* beforeJ) {
	if (!beforeJ)
		return NULL;
	Manager& m = get();
	json_t* afterJ = snapshot(m);
	if (json_equal(beforeJ, afterJ)) {
		json_decref(beforeJ);
		json_decref(afterJ);
		return NULL;
	}
	SnapshotAction* h = new SnapshotAction;
	h->name = name;
	h->oldJ = beforeJ;
	h->newJ = afterJ;
	return h;
}


void pushSnapshotAction(const std::string& name, json_t* beforeJ) {
	history::Action* h = makeSnapshotAction(name, beforeJ);
	if (h)
		APP->history->push(h);
}


////////////////////
// User actions
////////////////////


static RackWidget* resolveRack(RackWidget* rack) {
	if (rack)
		return rack;
	return (APP && APP->scene) ? APP->scene->rack : NULL;
}


void groupSelectionAction(RackWidget* rack) {
	rack = resolveRack(rack);
	if (!rack)
		return;
	Manager& m = get();
	std::vector<int64_t> moduleIds;
	for (ModuleWidget* mw : rack->getSelected()) {
		if (mw && mw->module)
			moduleIds.push_back(mw->module->id);
	}
	std::vector<int64_t> subIds;
	for (int64_t id : m.selectedSubpatches) {
		if (!m.subpatches.count(id))
			continue;
		// Skip if an ancestor is also selected.
		bool nested = false;
		for (int64_t other : m.selectedSubpatches) {
			if (other != id && isSubpatchInSubtree(m, id, other)) {
				nested = true;
				break;
			}
		}
		if (!nested)
			subIds.push_back(id);
	}
	if (moduleIds.empty() && subIds.empty())
		return;

	int64_t parentId = m.focus;
	if (parentId != 0 && !m.subpatches.count(parentId))
		parentId = 0;

	math::Vec minPos(INFINITY, INFINITY);
	bool anyPos = false;
	for (int64_t id : moduleIds) {
		ModuleWidget* mw = rack->getModule(id);
		math::Vec pos;
		if (mw && rack->getNodalPos(mw, &pos)) {
			minPos = anyPos ? minPos.min(pos) : pos;
			anyPos = true;
		}
	}
	for (int64_t id : subIds) {
		math::Vec pos = m.subpatches[id].nodalPos;
		minPos = anyPos ? minPos.min(pos) : pos;
		anyPos = true;
	}
	if (!anyPos)
		minPos = math::Vec(0.f, 0.f);

	json_t* beforeJ = snapshot(m);
	int64_t newId = createSubpatch(m, parentId, "", moduleIds, subIds);
	if (m.subpatches.count(newId))
		m.subpatches[newId].nodalPos = minPos;
	rack->deselectAll();
	m.selectedSubpatches.clear();
	selectSubpatch(m, newId, true);
	if (getNodalViewMode() != 0)
		m.pendingRename = newId;
	touch(m);
	pushSnapshotAction(string::translate("Subpatch.history.group"), beforeJ);
}


void ungroupSubpatchAction(RackWidget* rack, int64_t subpatchId) {
	Manager& m = get();
	if (!m.subpatches.count(subpatchId))
		return;
	json_t* beforeJ = snapshot(m);
	ungroupSubpatch(m, subpatchId);
	pushSnapshotAction(string::translate("Subpatch.history.ungroup"), beforeJ);
}


void deleteSubpatchAction(RackWidget* rack, int64_t subpatchId) {
	rack = resolveRack(rack);
	if (!rack)
		return;
	Manager& m = get();
	if (!m.subpatches.count(subpatchId))
		return;
	json_t* beforeJ = snapshot(m);

	history::ComplexAction* complexAction = new history::ComplexAction;
	complexAction->name = string::translate("Subpatch.history.delete");

	std::vector<int64_t> moduleIds = subtreeModules(m, subpatchId);
	for (int64_t moduleId : moduleIds) {
		ModuleWidget* mw = rack->getModule(moduleId);
		if (!mw)
			continue;
		mw->appendDisconnectActions(complexAction);
		history::ModuleRemove* moduleRemove = new history::ModuleRemove;
		moduleRemove->setModule(mw);
		complexAction->push(moduleRemove);
		rack->removeModule(mw);
		delete mw;
	}
	deleteSubpatchTree(m, subpatchId);
	if (history::Action* snap = makeSnapshotAction(complexAction->name, beforeJ))
		complexAction->push(snap);
	if (!complexAction->isEmpty())
		APP->history->push(complexAction);
	else
		delete complexAction;
}


void deleteSelectionAction(RackWidget* rack) {
	rack = resolveRack(rack);
	if (!rack)
		return;
	Manager& m = get();
	std::set<int64_t> moduleSet;
	for (ModuleWidget* mw : rack->getSelected()) {
		if (mw && mw->module)
			moduleSet.insert(mw->module->id);
	}
	std::vector<int64_t> topSubs;
	for (int64_t id : m.selectedSubpatches) {
		if (!m.subpatches.count(id))
			continue;
		bool nested = false;
		for (int64_t other : m.selectedSubpatches) {
			if (other != id && isSubpatchInSubtree(m, id, other)) {
				nested = true;
				break;
			}
		}
		if (nested)
			continue;
		topSubs.push_back(id);
		for (int64_t mid : subtreeModules(m, id))
			moduleSet.insert(mid);
	}
	if (moduleSet.empty() && topSubs.empty())
		return;

	json_t* beforeJ = snapshot(m);
	history::ComplexAction* complexAction = new history::ComplexAction;
	complexAction->name = string::translate("RackWidget.history.deleteModules");

	for (int64_t moduleId : moduleSet) {
		ModuleWidget* mw = rack->getModule(moduleId);
		if (!mw)
			continue;
		mw->appendDisconnectActions(complexAction);
		history::ModuleRemove* moduleRemove = new history::ModuleRemove;
		moduleRemove->setModule(mw);
		complexAction->push(moduleRemove);
		rack->removeModule(mw);
		delete mw;
	}
	for (int64_t id : topSubs)
		deleteSubpatchTree(m, id);
	if (history::Action* snap = makeSnapshotAction(complexAction->name, beforeJ))
		complexAction->push(snap);
	if (!complexAction->isEmpty())
		APP->history->push(complexAction);
	else
		delete complexAction;
}


void renameSubpatchAction(int64_t subpatchId, const std::string& name) {
	Manager& m = get();
	auto it = m.subpatches.find(subpatchId);
	if (it == m.subpatches.end())
		return;
	std::string trimmed = name;
	size_t a = trimmed.find_first_not_of(" \t\r\n");
	if (a == std::string::npos)
		return;
	trimmed = trimmed.substr(a, trimmed.find_last_not_of(" \t\r\n") - a + 1);
	if (trimmed.empty() || trimmed == it->second.name)
		return;
	json_t* beforeJ = snapshot(m);
	it->second.name = trimmed;
	touch(m);
	pushSnapshotAction(string::translate("Subpatch.history.rename"), beforeJ);
}


void setSubpatchColorAction(int64_t subpatchId, NVGcolor color) {
	Manager& m = get();
	auto it = m.subpatches.find(subpatchId);
	if (it == m.subpatches.end() || color::isEqual(it->second.color, color))
		return;
	json_t* beforeJ = snapshot(m);
	it->second.color = color;
	touch(m);
	pushSnapshotAction(string::translate("Subpatch.history.color"), beforeJ);
}


void setSubpatchCollapsedAction(int64_t subpatchId, bool collapsed) {
	Manager& m = get();
	auto it = m.subpatches.find(subpatchId);
	if (it == m.subpatches.end() || it->second.collapsed == collapsed)
		return;
	json_t* beforeJ = snapshot(m);
	it->second.collapsed = collapsed;
	touch(m);
	pushSnapshotAction(string::translate("Subpatch.history.collapse"), beforeJ);
}


void setSubpatchPosAction(int64_t subpatchId, math::Vec pos) {
	Manager& m = get();
	auto it = m.subpatches.find(subpatchId);
	if (it == m.subpatches.end())
		return;
	json_t* beforeJ = snapshot(m);
	it->second.nodalPos = pos;
	touch(m);
	pushSnapshotAction(string::translate("Subpatch.history.move"), beforeJ);
}


void addVirtualPortAction(int64_t subpatchId, int64_t moduleId, int portId, bool isInput) {
	Manager& m = get();
	if (!m.subpatches.count(subpatchId))
		return;
	if (findVirtualPort(m, subpatchId, moduleId, portId, isInput))
		return;
	json_t* beforeJ = snapshot(m);
	addVirtualPort(m, subpatchId, moduleId, portId, isInput);
	pushSnapshotAction(string::translate("Subpatch.history.addPort"), beforeJ);
}


void addVirtualPortTargetAction(int64_t virtualPortId, int64_t moduleId, int portId) {
	Manager& m = get();
	auto it = m.virtualPorts.find(virtualPortId);
	if (it == m.virtualPorts.end())
		return;
	if (virtualPortContains(it->second, moduleId, portId))
		return;
	if (findVirtualPort(m, it->second.subpatchId, moduleId, portId, it->second.isInput))
		return;
	json_t* beforeJ = snapshot(m);
	if (!addVirtualPortTarget(m, virtualPortId, moduleId, portId)) {
		json_decref(beforeJ);
		return;
	}
	pushSnapshotAction(string::translate("Subpatch.history.addPortTarget"), beforeJ);
}


void removeVirtualPortTargetAction(int64_t virtualPortId, int64_t moduleId, int portId) {
	Manager& m = get();
	auto it = m.virtualPorts.find(virtualPortId);
	if (it == m.virtualPorts.end() || !virtualPortContains(it->second, moduleId, portId))
		return;
	json_t* beforeJ = snapshot(m);
	removeVirtualPortTarget(m, virtualPortId, moduleId, portId);
	pushSnapshotAction(string::translate("Subpatch.history.removePortTarget"), beforeJ);
}


void removeVirtualPortAction(int64_t virtualPortId) {
	Manager& m = get();
	if (!m.virtualPorts.count(virtualPortId))
		return;
	json_t* beforeJ = snapshot(m);
	removeVirtualPort(m, virtualPortId);
	pushSnapshotAction(string::translate("Subpatch.history.removePort"), beforeJ);
}


void renameVirtualPortAction(int64_t virtualPortId, const std::string& name) {
	Manager& m = get();
	auto it = m.virtualPorts.find(virtualPortId);
	if (it == m.virtualPorts.end())
		return;
	std::string trimmed = name;
	size_t a = trimmed.find_first_not_of(" \t\r\n");
	if (a == std::string::npos)
		return;
	trimmed = trimmed.substr(a, trimmed.find_last_not_of(" \t\r\n") - a + 1);
	if (trimmed.empty() || trimmed == it->second.name)
		return;
	json_t* beforeJ = snapshot(m);
	it->second.name = trimmed;
	touch(m);
	pushSnapshotAction(string::translate("Subpatch.history.renamePort"), beforeJ);
}


void moveSelectionIntoSubpatchAction(RackWidget* rack, int64_t parentId, math::Vec nodalDelta) {
	rack = resolveRack(rack);
	if (!rack)
		return;
	Manager& m = get();
	if (parentId != 0 && !m.subpatches.count(parentId))
		return;
	std::vector<int64_t> moduleIds;
	for (ModuleWidget* mw : rack->getSelected()) {
		if (mw && mw->module)
			moduleIds.push_back(mw->module->id);
	}
	std::vector<int64_t> subIds;
	for (int64_t id : m.selectedSubpatches) {
		if (m.subpatches.count(id))
			subIds.push_back(id);
	}
	if (moduleIds.empty() && subIds.empty())
		return;
	bool changed = false;
	for (int64_t id : moduleIds) {
		if (moduleParent(m, id) != parentId) {
			changed = true;
			break;
		}
	}
	for (int64_t id : subIds) {
		if (m.subpatches[id].parent != parentId) {
			changed = true;
			break;
		}
	}
	if (!changed && nodalDelta.isZero())
		return;
	json_t* beforeJ = snapshot(m);
	if (changed)
		moveItemsToSubpatch(m, moduleIds, subIds, parentId);
	if (!nodalDelta.isZero()) {
		for (int64_t id : moduleIds) {
			ModuleWidget* mw = rack->getModule(id);
			math::Vec pos;
			if (mw && rack->getNodalPos(mw, &pos))
				rack->setNodalPos(mw, pos.plus(nodalDelta));
		}
		for (int64_t id : subIds)
			m.subpatches[id].nodalPos = m.subpatches[id].nodalPos.plus(nodalDelta);
		touch(m);
	}
	pushSnapshotAction(string::translate("Subpatch.history.moveInto"), beforeJ);
}


} // namespace subpatch
} // namespace app
} // namespace rack
