#pragma once
#include <app/common.hpp>
#include <cstdint>
#include <string>
#include <vector>


namespace rack {
namespace engine {
struct Engine;
struct Module;
} // namespace engine
namespace app {


/** Eligibility of the current rack selection for "create monad from selection". */
struct MonadSelectionSummary {
	int count = 0;
	bool canCreate = false;
	bool empty = true;
	bool mixedModels = false;
};


/** Summarizes the current rack module selection. */
PRIVATE MonadSelectionSummary monadSelectionSummary();
/** Creates a monad from the current rack module selection (same model required). */
PRIVATE bool monadCreateFromSelection();
/** Creates a monad from explicit module ids (same model required; moves linked modules to the new monad). */
PRIVATE bool monadCreateFromModuleIds(std::vector<int64_t> moduleIds);

/** Readable member label (e.g. "Branches #1") using either an explicit group or the module's current group. */
PRIVATE std::string monadModuleLabel(engine::Engine* engine, int64_t moduleId, const std::string& groupId = "");
/** Readable group name for a group id (empty if unknown). */
PRIVATE std::string monadGroupName(engine::Engine* engine, const std::string& groupId);

/** Monad mutations with history recording and toast feedback (with Undo when changed). */
PRIVATE bool monadCreate(engine::Module* module, const std::string& name = "");
PRIVATE bool monadJoin(engine::Module* module, const std::string& targetGroupId);
PRIVATE bool monadUnlink(engine::Module* module);
PRIVATE bool monadDissolve(const std::string& groupId);
PRIVATE bool monadSetSyncOutputs(engine::Module* module, bool enabled);
PRIVATE bool monadSetParamShared(engine::Module* module, int paramId, bool shared);
PRIVATE bool monadRename(engine::Module* module, const std::string& name);

/** True when a module is linked to a monad (null-safe). */
PRIVATE bool monadIsLinked(engine::Module* module);


} // namespace app
} // namespace rack
