#pragma once
#include <vector>
#include <deque>
#include <functional>
#include <string>

#include <jansson.h>

#include <common.hpp>
#include <math.hpp>
#include <color.hpp>
#include <plugin/Model.hpp>


namespace rack {


namespace app {
struct ModuleWidget;
struct CableWidget;
} // namespace app
namespace engine {
struct Engine;
} // namespace engine


/** Action history for UI undo/redo */
namespace history {


/** An undo action with an inverse redo action.

Pointers to Modules, Params, etc. are not allowed in Actions because the object they refer to may be deleted and restored.
Instead, use moduleIds, etc.
*/
struct Action {
	/** Name of the action, lowercase. Used in the phrase "Undo ..." */
	std::string name;
	virtual ~Action() {}
	virtual void undo() {}
	virtual void redo() {}
};


template <class TAction>
struct InverseAction : TAction {
	void undo() override {
		TAction::redo();
	}
	void redo() override {
		TAction::undo();
	}
};


/** Batches multiple actions into one */
struct ComplexAction : Action {
	/** Ordered by time occurred. Undoing will replay them backwards. */
	std::vector<Action*> actions;
	~ComplexAction();
	void undo() override;
	void redo() override;
	void push(Action* action);
	bool isEmpty();
};


/** An action operating on a module.
Subclass this to create your own custom actions for your module.
*/
struct ModuleAction : Action {
	int64_t moduleId = -1;
};


struct ModuleAdd : ModuleAction {
	plugin::Model* model = NULL;
	math::Vec pos;
	json_t* moduleJ = NULL;
	ModuleAdd() {
		name = "add module";
	}
	~ModuleAdd();
	void setModule(app::ModuleWidget* mw);
	void undo() override;
	void redo() override;
};


struct ModuleRemove : InverseAction<ModuleAdd> {
	ModuleRemove() {
		name = "remove module";
	}
};


struct ModuleMove : ModuleAction {
	math::Vec oldPos;
	math::Vec newPos;
	void undo() override;
	void redo() override;
	ModuleMove() {
		name = "move module";
	}
};


struct ModuleBypass : ModuleAction {
	bool bypassed = false;
	void undo() override;
	void redo() override;
	ModuleBypass() {
		name = "bypass module";
	}
};


struct ModuleChange : ModuleAction {
	json_t* oldModuleJ = NULL;
	json_t* newModuleJ = NULL;
	ModuleChange() {
		name = "change module";
	}
	~ModuleChange();
	void undo() override;
	void redo() override;
};

/** Undo action for monadic link/mask/output-sync mutations.
Snapshots the JSON of every affected module before/after the mutation and
restores membership, shared-parameter mask, sync flag and parameter values by
unlinking the affected modules and replaying their saved module JSON in
ascending module-ID order (so the lowest-ID leader deterministically wins).
*/
struct MonadChange : Action {
	struct Entry {
		int64_t moduleId = -1;
		json_t* oldModuleJ = NULL;
		json_t* newModuleJ = NULL;
	};
	std::vector<Entry> entries;
	MonadChange() {
		name = "change monad";
	}
	~MonadChange();
	void captureOld(engine::Engine* engine, const std::vector<int64_t>& moduleIds);
	void captureNew(engine::Engine* engine, const std::vector<int64_t>& moduleIds);
	void undo() override;
	void redo() override;
};


struct ParamChange : ModuleAction {
	int paramId = -1;
	float oldValue = 0.f;
	float newValue = 0.f;
	void undo() override;
	void redo() override;
	ParamChange() {
		name = "change parameter";
	}
};


struct CableAutoPort {
	int64_t id = 0;
	int64_t subpatchId = 0;
	int64_t moduleId = 0;
	int portId = 0;
	bool isInput = true;
	std::string name;
};


struct CableAdd : Action {
	int64_t cableId = -1;
	int64_t inputModuleId = -1;
	int inputId = -1;
	int64_t outputModuleId = -1;
	int outputId = -1;
	NVGcolor color = color::BLACK_TRANSPARENT;
	/** Subpatch boundary virtual ports auto-created with this cable. */
	std::vector<CableAutoPort> autoPorts;
	void setCable(app::CableWidget* cw);
	bool isCable(app::CableWidget* cw) const;
	void undo() override;
	void redo() override;
	CableAdd() {
		name = "add cable";
	}
};


struct CableRemove : InverseAction<CableAdd> {
	CableRemove() {
		name = "remove cable";
	}
};


struct CableColorChange : Action {
	int64_t cableId = -1;
	NVGcolor newColor = color::BLACK_TRANSPARENT;
	NVGcolor oldColor = color::BLACK_TRANSPARENT;
	void setCable(app::CableWidget* cw);
	void undo() override;
	void redo() override;
	CableColorChange() {
		name = "change cable color";
	}
};


struct State {
	struct Internal;
	Internal* internal;

	std::deque<Action*> actions;
	int actionIndex;
	/** Action index of saved patch state. */
	int savedIndex;

	PRIVATE State();
	PRIVATE ~State();
	PRIVATE void clear();
	void push(Action* action);
	void undo();
	void redo();
	bool canUndo();
	bool canRedo();
	std::string getUndoName();
	std::string getRedoName();
	void setSaved();
	bool isSaved();

	/** Groups all actions pushed until commit into a single undoable ComplexAction.
	On abort, already applied actions are undone in reverse order.
	*/
	void beginTransaction(const std::string& name);
	void commitTransaction();
	void abortTransaction();
	bool isTransactionActive();
};

/** Collects the module id and its current monad group plus an optional extra
monad group id (e.g. a join target), sorted and unique. */
std::vector<int64_t> monadScope(engine::Engine* engine, int64_t moduleId, const std::string& extraMonadId = "");
/** Collects all module ids and their current monad groups plus an optional
extra monad group id, sorted and unique. Used for multi-module operations such
as creating a monad from a selection or dissolving a group. */
std::vector<int64_t> monadScope(engine::Engine* engine, const std::vector<int64_t>& moduleIds, const std::string& extraMonadId = "");

/** Runs a monad mutation while recording a MonadChange history action. On a
false return (or exception) the captured state is restored and no action is
pushed; unchanged results are not pushed either. */
bool runMonadMutation(engine::Engine* engine, State* state, int64_t moduleId,
                      const std::string& extraMonadId, const std::string& name,
                      const std::function<bool()>& mutate);
bool runMonadMutation(engine::Engine* engine, State* state,
                      const std::vector<int64_t>& moduleIds, const std::string& extraMonadId,
                      const std::string& name, const std::function<bool()>& mutate);
/** Dynamic-name variant: makeName is evaluated after the mutation succeeded
(so it can include a generated group name) and only when a history action is
actually pushed. */
bool runMonadMutation(engine::Engine* engine, State* state,
                      const std::vector<int64_t>& moduleIds, const std::string& extraMonadId,
                      const std::function<std::string()>& makeName,
                      const std::function<bool()>& mutate);


} // namespace history
} // namespace rack
