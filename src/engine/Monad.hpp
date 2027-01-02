#pragma once
#include <map>
#include <string>
#include <vector>

#include <jansson.h>

#include <engine/Module.hpp>


namespace rack {
namespace plugin {
struct Model;
}
namespace engine {


struct MonadGroup;


/** Per-Module monadic metadata.
Kept inside Module::Internal so public Module/Engine layouts stay ABI-identical.
*/
struct MonadState {
	/** True after fromJson() has parsed monad metadata, until the Engine consumes it. */
	bool pending = false;
	/** Whether the module wants to be in a monad group (from JSON or UI). */
	bool linked = false;
	/** Serialized/pending sync-outputs flag, or mirror of group->syncOutputs once active. */
	bool syncOutputs = false;
	/** Monad group ID (serialized), valid when linked. */
	std::string id;
	/** Readable monad group name (serialized on every member; live group is authoritative). */
	std::string name;
	/** Active MonadGroup owned by the Engine's MonadManager, or NULL. */
	MonadGroup* group = NULL;
	/** Serialized/pending shared parameter IDs. */
	std::vector<int> sharedParamIds;
};


/** Returns the module's persistent monad state, or NULL. Implemented in Module.cpp. */
MonadState* moduleMonadState(Module* module);


/** A monad group belongs to exactly one Engine and links instances of one Model. */
struct MonadGroup {
	std::string id;
	/** Readable, user-editable group name. Never empty for a live group. */
	std::string name;
	/** Model shared by all members. */
	plugin::Model* model = NULL;
	/** Member modules (not owned by the group). */
	std::vector<Module*> members;
	/** Deterministic leader: lowest module ID. */
	Module* leader = NULL;
	bool syncOutputs = false;
	/** sharedMask[paramId] is nonzero iff that parameter is shared across members. */
	std::vector<uint8_t> sharedMask;

	bool isParamShared(int paramId) const {
		return paramId >= 0 && (size_t) paramId < sharedMask.size() && sharedMask[paramId] != 0;
	}

	void setSharedParams(const std::vector<int>& paramIds, size_t paramCount) {
		sharedMask.assign(paramCount, 0);
		for (int paramId : paramIds) {
			if (paramId >= 0 && (size_t) paramId < paramCount)
				sharedMask[paramId] = 1;
		}
	}

	std::vector<int> getSharedParamIds() const {
		std::vector<int> paramIds;
		for (size_t i = 0; i < sharedMask.size(); i++) {
			if (sharedMask[i])
				paramIds.push_back((int) i);
		}
		return paramIds;
	}
};


/** Per-Engine monad registry. Owns MonadGroup objects; never shared between Engines. */
struct MonadManager {
	std::map<std::string, MonadGroup*> groups;
	/** Prebuilt list of groups with syncOutputs enabled and at least two members.
	Used by Engine_stepFrame() on the audio thread: read-only, no allocations/locks.
	*/
	std::vector<MonadGroup*> syncGroups;
	/** True while Engine::fromJson() adds all modules; finalization picks the
	lowest-ID leader's saved params/sync flag after all members are present.
	*/
	bool batchLoading = false;
	/** Modules added with pending monad metadata while batchLoading is true. */
	std::vector<Module*> batchModules;

	MonadManager();
	~MonadManager();

	void clear();
	void refreshSyncGroups();
	void updateLeader(MonadGroup* group);

	MonadGroup* findGroup(const std::string& id);
	/** Creates a group with the given (already sanitized or empty/deferred) name.
	Callers are responsible for assigning a default name when empty unless they
	are batch-loading and will resolve defaults deterministically afterwards.
	*/
	MonadGroup* createGroup(const std::string& id, Module* module, bool syncOutputs, const std::vector<int>& sharedParamIds, const std::string& name = "");
	void attachExisting(Module* module, MonadGroup* group);
	void removeFromGroup(Module* module, bool clearState);
	void attachOrCreate(Module* module, const std::string& id, bool syncOutputs, const std::vector<int>& sharedParamIds, const std::string& name = "");
	/** Builds the next free human-readable default name for a model, e.g. "Branches B". */
	std::string makeDefaultName(plugin::Model* model, const std::string& excludeGroupId = "") const;
	/** Assigns the default name to a group when its name is empty. */
	void assignDefaultName(MonadGroup* group);
	/** Sets group and member state names, generating a default when empty. */
	void setGroupName(MonadGroup* group, const std::string& name);

	/** Called around Engine::fromJson()'s module-add loop. */
	void beginBatchLoad();
	void finishBatchLoad();
	/** Called by Engine::addModule_NoLock() after the module ID is assigned. */
	void addModule(Module* module);
	/** Called by Engine::removeModule_NoLock(). */
	void removeModule(Module* module);
	/** Apply parsed monad metadata to a module already owned by the Engine. */
	void reconcileModule(Module* module);
	/** Temporarily remove a module from its group before reloading its JSON. */
	void detachForReload(Module* module);

	bool create(Module* module);
	bool join(Module* module, const std::string& id);
	bool unlink(Module* module);
	bool setSyncOutputs(Module* module, bool syncOutputs);
	bool setName(Module* module, const std::string& name);
	bool getName(Module* module, std::string* name) const;
	bool setParamShared(Module* module, int paramId, bool shared);
	bool isParamShared(Module* module, int paramId) const;
	std::vector<int> getSharedParamIds(Module* module) const;

	/** Returns module's active group only if it is owned by this manager. */
	MonadGroup* ownedGroup(Module* module) const;
	/** Restores membership/mask/sync/name after a failed Engine::moduleFromJson(). */
	void restoreAfterFailedReload(Module* module, const std::string& id, bool syncOutputs, const std::vector<int>& sharedParamIds, const std::string& name = "");

	bool getInfo(Module* module, std::string* id, int* memberCount, bool* syncOutputs, std::string* name = NULL) const;
	std::vector<std::string> getGroupIds(plugin::Model* model) const;
	int getGroupMemberCount(const std::string& id) const;
	std::vector<int64_t> getGroupMemberIds(const std::string& id) const;

	/** Writes a parameter value to all other members of the module's group.
	The value is expected to be normalized already by the source module's
	ParamQuantity. Real-time safe: no heap allocation, locks, logging, or
	ParamQuantity virtual calls.
	*/
	void writePeerParams(Module* source, int paramId, float value) const;
	bool sameGroup(Module* a, Module* b) const;
	bool isInGroup(Module* module) const;

	/** Copies leader outputs to synchronized followers. Real-time safe.
	Called after all modules are processed and before cables are transferred.
	*/
	void syncOutputs();
};


/** Generates a fresh, valid monad ID. */
std::string generateMonadId();
/** Checks ID syntax/limits; rejects corrupt IDs from patches. */
bool parseMonadId(const std::string& id);
/** Cleans a user-provided monad name (single line, collapsed spaces, trimmed, bounded length).
Returns an empty string when no usable name remains.
*/
std::string sanitizeMonadName(const std::string& name);
/** Returns the letter suffix used by generated names: A..Z, AA, AB, ... */
std::string monadNameSuffix(int index);
/** Reads and validates the optional root["monad"] object. Returns false if absent/corrupt. */
bool extractMonadJson(json_t* rootJ, std::string* id, bool* syncOutputs, std::vector<int>* sharedParamIds = NULL, std::string* name = NULL);
/** Applies ParamQuantity clamp/snap semantics without consulting APP. */
float normalizeMonadParamValue(Module* module, int paramId, float value);


} // namespace engine
} // namespace rack
