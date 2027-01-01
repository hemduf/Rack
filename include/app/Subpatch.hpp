#pragma once
#include <app/common.hpp>
#include <engine/Engine.hpp>
#include <history.hpp>
#include <jansson.h>
#include <map>
#include <set>
#include <string>
#include <vector>


namespace rack {
namespace app {

struct RackWidget;
struct ModuleWidget;

namespace subpatch {


struct Info {
	int64_t id = 0;
	std::string name;
	int64_t parent = 0;
	NVGcolor color = nvgRGB(0x4f, 0x8c, 0xff);
	bool collapsed = false;
	math::Vec nodalPos = math::Vec(0.f, 0.f);
	int widthUnits = 8;
	int heightUnits = 4;

	// Optional scripted custom panel (collapsed group proxy in the Rack view)
	std::string panelName;
	std::string panelSource;
	int panelHp = 8;
	std::map<std::string, double> panelValues;
	/** JSON layout model for the WYSIWYG panel designer (generated panelSource). */
	std::string panelDesign;
	/** Root presentation only: enter presentation mode automatically when the patch loads. */
	bool openOnLoad = false;
};


struct PortTarget {
	int64_t moduleId = 0;
	int portId = 0;
};


struct VirtualPort {
	int64_t id = 0;
	int64_t subpatchId = 0;
	std::string name;
	bool isInput = true;
	std::vector<PortTarget> targets;
};


struct Manager {
	std::map<int64_t, Info> subpatches;
	/** moduleId -> subpatchId (0 = root) */
	std::map<int64_t, int64_t> moduleParent;
	std::map<int64_t, VirtualPort> virtualPorts;
	int64_t nextId = 1;
	int64_t focus = 0;
	std::vector<int64_t> backStack;
	std::vector<int64_t> forwardStack;
	std::set<int64_t> selectedSubpatches;
	/** Incremented on every model change so views can invalidate caches. */
	uint64_t revision = 0;
	/** Runtime only: virtual jack positions in RackWidget coordinates, keyed by virtual port id. */
	std::map<int64_t, math::Vec> jackPositions;
	int64_t pendingRename = 0;
};


Manager& get(engine::Engine* engine = NULL);
void clear(engine::Engine* engine = NULL);
void release(engine::Engine* engine);
void touch(Manager& m);

std::string defaultName(Manager& m);
std::vector<NVGcolor> colorPalette();
NVGcolor nextColor(Manager& m);

int64_t moduleParent(Manager& m, int64_t moduleId);
bool isSubpatchInSubtree(Manager& m, int64_t subId, int64_t ancestorId);
bool isSubpatchForceExpanded(Manager& m, int64_t subpatchId);
bool isModuleInSubtree(Manager& m, int64_t moduleId, int64_t subpatchId);
bool isModuleHiddenInRack(Manager& m, int64_t moduleId);
std::vector<int64_t> childModules(Manager& m, int64_t parentId);
std::vector<int64_t> childSubpatches(Manager& m, int64_t parentId);
std::vector<int64_t> subtreeModules(Manager& m, int64_t subpatchId);
std::vector<int64_t> subtreeSubpatches(Manager& m, int64_t subpatchId);
std::vector<int64_t> pathToRoot(Manager& m, int64_t id);
/** Builds a parent -> direct children subpatch id index in one pass. */
std::map<int64_t, std::vector<int64_t>> childSubpatchIndex(Manager& m);
/** Builds a subpatch id -> depth map (root children have depth 1) without per-node path allocations. */
std::map<int64_t, int> subpatchDepthIndex(Manager& m);
int64_t deepestSubpatchForModule(Manager& m, int64_t moduleId);

int64_t createSubpatch(Manager& m, int64_t parentId, const std::string& name,
                       const std::vector<int64_t>& moduleIds, const std::vector<int64_t>& subpatchIds);
void ungroupSubpatch(Manager& m, int64_t subpatchId);
void deleteSubpatchTree(Manager& m, int64_t subpatchId);
void moveItemsToSubpatch(Manager& m, const std::vector<int64_t>& moduleIds,
                         const std::vector<int64_t>& subpatchIds, int64_t parentId);
void autoCreateBoundaryPorts(Manager& m, int64_t subpatchId);
/** Ensures a virtual port exists at every subpatch boundary crossed by `cable`.
 * Newly created virtual port ids are appended to `createdOut` when provided.
 */
void ensureBoundaryPortsForCable(Manager& m, engine::Cable* cable, std::vector<int64_t>* createdOut = NULL);
void pruneInvalidPorts(Manager& m);
void moveSubtreeNodal(Manager& m, RackWidget* rack, int64_t subpatchId, math::Vec delta);

VirtualPort* addVirtualPort(Manager& m, int64_t subpatchId, int64_t moduleId, int portId, bool isInput, const std::string& name = "");
/** Restores an auto-created virtual port with its original id (used by cable redo). */
VirtualPort* addVirtualPortWithId(Manager& m, int64_t id, int64_t subpatchId, int64_t moduleId, int portId, bool isInput, const std::string& name);
void removeVirtualPort(Manager& m, int64_t virtualPortId);
bool virtualPortContains(const VirtualPort& vp, int64_t moduleId, int portId);
VirtualPort* findVirtualPort(Manager& m, int64_t subpatchId, int64_t moduleId, int portId, bool isInput);
VirtualPort* findVirtualPortById(Manager& m, int64_t virtualPortId);
VirtualPort* findVirtualPortContaining(Manager& m, int64_t subpatchId, int64_t moduleId, int portId, bool isInput);
bool addVirtualPortTarget(Manager& m, int64_t virtualPortId, int64_t moduleId, int portId);
void removeVirtualPortTarget(Manager& m, int64_t virtualPortId, int64_t moduleId, int portId);
std::vector<const VirtualPort*> virtualPortsFor(Manager& m, int64_t subpatchId, bool isInput);
int64_t boundaryVirtualPortForCable(Manager& m, engine::Cable* cable, int64_t moduleId, int portId, bool isInput);
std::string uniquePortName(Manager& m, int64_t subpatchId, const std::string& base);

void selectSubpatch(Manager& m, int64_t id, bool selected = true);
void clearSubpatchSelection(Manager& m);
void toggleSubpatchSelection(Manager& m, int64_t id);
bool isSubpatchSelected(Manager& m, int64_t id);

void navigateTo(Manager& m, int64_t id, bool pushHistory = true);
void navigateBack(Manager& m);
void navigateForward(Manager& m);
void navigateUp(Manager& m);

json_t* toJson(Manager& m);
void fromJson(Manager& m, json_t* rootJ);
json_t* snapshot(Manager& m);
/** Lightweight snapshot for Nodal drags (positions/parents only, no panel sources/designs). */
json_t* snapshotNodalDrag(Manager& m);
void restore(Manager& m, json_t* rootJ);
void pushSnapshotAction(const std::string& name, json_t* beforeJ);
void pushNodalDragAction(const std::string& name, json_t* beforeJ);
/** Creates a SubpatchSnapshot action from beforeJ to the current state, to push into a ComplexAction. */
history::Action* makeSnapshotAction(const std::string& name, json_t* beforeJ);
history::Action* makeNodalDragAction(const std::string& name, json_t* beforeJ);


// User actions with undo/redo

void groupSelectionAction(RackWidget* rack);
void ungroupSubpatchAction(RackWidget* rack, int64_t subpatchId);
void deleteSubpatchAction(RackWidget* rack, int64_t subpatchId);
void deleteSelectionAction(RackWidget* rack);
void renameSubpatchAction(int64_t subpatchId, const std::string& name);
void setSubpatchColorAction(int64_t subpatchId, NVGcolor color);
void setSubpatchCollapsedAction(int64_t subpatchId, bool collapsed);
void setSubpatchPosAction(int64_t subpatchId, math::Vec pos);
VirtualPort* addVirtualPortAction(int64_t subpatchId, int64_t moduleId, int portId, bool isInput,
                                  const std::string& name = "", const std::string& actionName = "");
void addVirtualPortTargetAction(int64_t virtualPortId, int64_t moduleId, int portId);
void removeVirtualPortTargetAction(int64_t virtualPortId, int64_t moduleId, int portId);
void removeVirtualPortAction(int64_t virtualPortId);
void renameVirtualPortAction(int64_t virtualPortId, const std::string& name);
/** Reparents items with a compact field-level undo action (no full manager snapshot). */
void moveItemsToSubpatchAction(RackWidget* rack, const std::vector<int64_t>& moduleIds,
                               const std::vector<int64_t>& subpatchIds, int64_t parentId,
                               math::Vec nodalDelta, const std::string& actionName);
void moveSelectionIntoSubpatchAction(RackWidget* rack, int64_t parentId, math::Vec nodalDelta = math::Vec(0.f, 0.f));


} // namespace subpatch
} // namespace app
} // namespace rack
