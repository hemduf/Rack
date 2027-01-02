# Monadic modules

Monadic modules let multiple instances of the same module model in one Rack patch form a group that explicitly shares selected parameters and, optionally, output signals. Typical examples are duplicated clocks or quantizers that must stay on the same mode/range/phase without forcing unrelated parameters (for example per-instance trim) to synchronize.

## Semantics

- Monad groups are owned by an `Engine` (`Engine::Internal`'s `MonadManager`), so they are scoped to one patch/Context. Two Engines in the same process never share groups.
- All members must have the same `plugin::Model*`. A stale/corrupt/mismatched monad ID in a module's JSON is ignored safely instead of failing patch load.
- **Selective parameter mask**: each group stores an explicit shared-parameter mask (`sharedParams`, indexed by parameter ID for its model). Only parameter IDs in the mask are synchronized; every other parameter remains independent per instance.
  - Defaults: **Create monad** creates a group with **no shared parameters**. Clicking **Share with monad** on a parameter of an unlinked module creates a monad containing that module with that parameter as the initial shared parameter. Duplicating or pasting a linked module inherits the group's mask; joining an existing group uses that group's mask; missing `sharedParams` in older monad JSON defaults to an empty mask.
- Membership:
  - Every added module is unlinked unless its JSON has a valid optional `"monad"` object. Modules loaded together from a patch with the same monad ID form one group.
  - A group stores its members and elects a deterministic leader: the member with the lowest module ID (`Module::id`).
  - Joining/duplicating/pasting/loading a new member snaps **only shared parameters** to the group's current leader values; its unshared parameters keep their own instance values. During a full patch load (`Engine::fromJson`), members are added as a batch and then normalized to the lowest-ID leader's saved `sharedParams`, `syncOutputs`, and shared parameter values, so a hand-edited/inconsistent patch resolves deterministically regardless of module array order while unshared parameters stay per-instance.
  - Toggling a parameter from unshared to shared snapshots the leader's current value to all members. Toggling shared to unshared leaves every member at its current value and stops propagation immediately.
  - Removing or unlinking one member leaves the rest linked. The group is deleted when its last member is removed/unlinked. Undo/redo of module removal restores the link because the full group metadata is saved in the module JSON.
- Parameter sharing:
  - Only shared parameter IDs propagate. Writes through `ParamQuantity` (UI knobs, text entry, context menus, reset, randomize, history undo/redo), `Engine::setParamValue`, `Engine::setModuleParamValue` (used by the VST3 `ParameterSurface`), `Module::paramsFromJson`/`Engine::moduleFromJson`, scripts, and panel scripts propagate to all members for shared params only.
  - Reset/randomize/`paramsFromJson` apply to all parameters of the acting module, but propagation is filtered per parameter: shared params update peers, while unshared params on other members are never touched.
  - Propagation writes `Param::setValue()` directly on peers and does not re-enter `Engine::setParamValue`, so there is no recursion. Shared values are normalized through each member's `ParamQuantity` (`clampSafe` between min/max and `snapEnabled` rounding) so members end up with the same clamped/snapped value. Unshared params keep normal non-monad `Engine::setParamValue` semantics.
  - Parameter smoothing still uses the Engine's single active smoothing slot. For a shared monad parameter, peers report the same smoothing target (`getParamSmoothValue`) and the smoothed value is copied to all members before modules process each frame. Dragging a different member retargets the ramp from the shared current value; a direct set on any member cancels smoothing for that shared group parameter. An unshared smoothed parameter behaves like a normal independent parameter and is not shared or treated as a group target.
  - `Engine::setModuleParamValue` (VST3 automation) performs read-only group/mask traversal with prebuilt vectors and plain atomic `Param` writes: no heap allocation, locks beyond the existing shared engine lock, or I/O on the audio thread. It does not touch smoothing state to stay real-time safe; if host automation targets a currently smoothed parameter, the active smoothing ramp may temporarily keep writing samples until it finishes or is canceled by a non-smoothing write.
- Synchronized outputs:
  - Toggling **Synchronize outputs** sets `syncOutputs` on the group. After all modules are processed and before cables transfer voltages (`Engine_stepFrame`), the leader's output ports (all voltages and, for connected follower ports, channel counts) are copied to every other member. The prebuilt `syncGroups` list is updated only on membership/toggle changes, so the per-frame loop has no allocations or locks. Output sync is independent of the parameter mask.
  - A follower output with `channels == 0` (disconnected in Rack) stays disconnected even if the leader has a signal; voltages are still mirrored, but the connection invariant is not fabricated. When the leader is connected and the follower is connected, the follower mirrors the leader's channel count.
  - Output sync is immediate on enable/disable: disabling lets the next processed frame use each instance's own output again. Plug lights and module lights are not overwritten.

## UI

Right-click a module and use the **Monadic** section in its context menu:

- Unlinked module:
  - **Create monad** creates a new group with this module and no shared parameters.
  - **Join monad** appears when same-model groups exist and lists existing groups by short ID, member count, and member module IDs. Choosing one links this module and snapshots only the group's shared parameters.
- Linked module:
  - A label shows the monad's short ID and member count.
  - **Shared parameters** submenu shows `shared/total` in its right text and checkable entries for each module parameter. Clicking toggles that parameter's sharing (ON snapshots leader value; OFF leaves values and stops propagation).
  - **Synchronize outputs** is checkable and toggles group output mirroring.
  - **Unlink from monad** detaches this module; the group is deleted if this was the last member.

Right-click any parameter widget (`ParamWidget`) and choose **Share with monad**:

- When the module is linked, the item is checkable and toggles that parameter in the group's shared mask.
- When the module is unlinked, clicking creates a monad containing that module with this parameter shared (same as Create monad + Share this parameter).

Duplicating a linked module (Ctrl/Cmd+D, selection duplicate, copy/paste) automatically carries the monad metadata including the `sharedParams` mask in the copied module JSON, so the duplicate joins the same group, snapshots only shared parameters, and remains in sync with no extra action.

## Persistence format and ABI

- Persisted inside each module's existing JSON object (no RKV3/state format change):
  ```json
  "monad": {
    "id": "monad-0123456789abcdef",
    "name": "Branches A",
    "syncOutputs": false,
    "sharedParams": [0, 2]
  }
  ```
  The field is optional. Older Rack versions ignore unknown fields, and patches without it load unchanged. Missing `sharedParams` defaults to `[]` (no shared parameters). The parser also accepts `"params"` as an input alias and ignores non-integer, duplicate, negative, out-of-range, or unknown parameter IDs. Corrupt monad values (non-object, missing/non-string/oversized/illegal ID) are ignored and unlink the module safely; valid but unknown IDs create a new single-member group safely. IDs are limited to 1–64 alphanumeric/`-`/`_`/`.` characters.
  - `"name"` is an optional readable group label (single line, trimmed, collapsed whitespace, max 64 UTF-8 codepoints). It is written on every member; the lowest-ID leader's saved name wins on load, falling back to the first named member and then to a generated name. Missing/corrupt/non-string names are ignored. Generated names use the model name plus a letter suffix (`Branches A`, `Branches B`, ...) and are assigned deterministically in leader-ID order among same-model groups, skipping names already used in the patch. Renaming to an empty string resets the group to a generated free name. Custom names are never silently renamed; duplicate custom names are allowed.
- `Module::toJson()` reads active group state (or pending deserialization metadata); `Module::fromJson()` parses the optional object into per-module metadata stored in `Module::Internal` (opaque, so `sizeof(Module)` and its vtable are unchanged). `Engine::addModule_NoLock()` attaches pending metadata (using the mask when creating a group); `Engine::removeModule_NoLock()` cleans up membership; `Engine::moduleFromJson()` detaches/reconciles when preset/undo JSON changes monad metadata. For an already-linked module reloading JSON with the same monad ID, the live group mask/sync settings are authoritative and only shared parameter values propagate. `Engine` gained non-virtual methods only, so its layout and vtable are unchanged.
- Group IDs are generated from Rack's RNG as `monad-<16 hex digits>`; groups are only looked up in the owning Engine. Patch save/load and VST3 state round-trips therefore preserve groups and their shared masks per instance without cross-instance leakage.
- Engine-level API added: `monadCreate`, `monadJoin`, `monadUnlink`, `monadGetName`, `monadSetName`, `monadSetSyncOutputs`, `monadIsParamShared`, `monadGetSharedParamIds`, `monadSetParamShared`, `monadIsLinked`, `monadGetInfo`, `monadGetGroupIds`, `monadGetGroupMemberCount`, `monadGetGroupMemberIds`. `monadSetParamShared(module, paramId, true)` auto-creates a monad if the module is unlinked. `monadSetName` requires a linked module and returns false otherwise; empty names reset to a generated name.

## Script API / MCP surface

### Document RPC methods

- `modules.monadGet` (`{id}`): returns `{linked:false}` for an unlinked module,
  otherwise `{linked:true, id, name, memberCount, syncOutputs, memberIds, leaderId,
  sharedParams}`. `leaderId` is the lowest member module ID.
- `monads.list` (`{model?}` or `{query?}`): returns an array of group objects
  `{id, name, plugin, slug, model, fullName, memberCount, leaderId, syncOutputs,
  memberIds, sharedParams}`; the optional query filters case-insensitively on
  name/full name/model/slug/plugin.
- `monads.rename` (`{moduleId, name}`): renames the module's monad group;
  returns monad info. Empty name resets to a generated name. Renaming does not
  change the monad ID.
- `monads.create` (`{moduleId, sharedParams?:[int]}`): creates a group (empty
  mask by default); optionally shares the listed parameter indices in order.
  Returns the module's monad info.
- `monads.join` (`{moduleId, monadId}`): joins a same-model existing group,
  snapshotting only the group's shared parameters. Returns monad info.
- `monads.unlink` (`{moduleId}`): detaches the module, keeps values, deletes
  the group when empty; returns the module JSON.
- `monads.setSyncOutputs` (`{moduleId, enabled}`): toggles group output sync;
  returns monad info.
- `monads.setParamShared` (`{moduleId, param|paramId, shared}`): toggles one
  parameter (param accepts a name, label or integer index). `shared:true` on an
  unlinked module auto-creates a group; `shared:false` on an unlinked module
  fails. Returns monad info.
- `monads.setSharedParams` (`{moduleId, sharedParams:[int]}`): replaces the
  group's shared mask via delta (newly shared parameters snapshot the leader;
  removed ones keep values and stop propagating). Empty target on an unlinked
  module is a no-op returning `{linked:false}`; non-empty auto-creates a group.
- Metadata: `modules.get`/`modules.list` include `monad` on each module;
  parameter JSON (`modules.params`, `modules.get`, `params.*`) includes
  `monadShared`. All mutations are validated (module exists, parameter index
  in range, same model, group exists) and return a clear error without
  mutating state on failure.

### AngelScript API

`Module` methods:

- `bool monadIsLinked() const`
- `string monadId() const`
- `string monadName() const`
- `bool monadSetName(const string &in name) const` (empty resets to generated name)
- `int monadMemberCount() const`
- `bool monadSyncOutputs() const`
- `array<int>@ monadSharedParams() const`
- `bool monadIsParamShared(int paramId) const`
- `bool monadSetParamShared(int paramId, bool shared) const`
- `bool monadShareParam(int paramId) const` / `bool monadUnshareParam(int paramId) const`
- `bool monadSetSyncOutputs(bool syncOutputs) const`
- `bool monadCreate() const`
- `bool monadJoin(const string &in id) const`
- `void monadUnlink() const`
- `array<string>@ monadListGroups() const` (groups for this module's model)
- `int monadGroupMemberCount(const string &in id) const`
- `array<int64>@ monadGroupMemberIds(const string &in id) const`

`Rack` helper methods:

- `array<string>@ listMonadGroups(const string &in query = "") const`
- `bool createMonad(int64 moduleId) const`
- `bool joinMonad(int64 moduleId, const string &in monadId) const`
- `bool renameMonad(int64 moduleId, const string &in name) const` (empty resets to generated name)
- `bool unlinkMonad(int64 moduleId) const`
- `bool setMonadParamShared(int64 moduleId, int paramId, bool shared) const`
- `bool setMonadSyncOutputs(int64 moduleId, bool enabled) const`
- `string monadInfo(int64 moduleId) const` (JSON string matching
  `modules.monadGet`)

Errors raise a script exception (like other Document calls). `Rack.createMonad`
creates an empty mask; use `setMonadParamShared` afterwards to share parameters.
Successful UI/Document/MCP monad mutations push a `MonadChange` undo history
entry snapshotting every affected module (membership, mask, sync flag and
parameter values); unchanged calls push nothing, and failed script
transactions roll back all mutations. `rack_undo`/`rack_redo` and the toolbar
arrows restore these actions.

### MCP tools

| Tool | Arguments | Semantics |
| --- | --- | --- |
| `rack_monad_list` | `model?:string` (optional filter) | List monad groups in the patch (`monadGroupJson` fields). Read-only. |
| `rack_monad_get` | `moduleId:int` | Module monad info (`modules.monadGet`). Read-only. |
| `rack_monad_create` | `moduleId:int`, `sharedParams?:[int]` | Create a group (empty mask default) and optionally share listed parameters. |
| `rack_monad_join` | `moduleId:int`, `monadId:string` | Join a same-model group, snapshotting only its shared parameters. |
| `rack_monad_rename` | `moduleId:int`, `name:string` | Rename the module's monad group; empty name resets to a generated name. |
| `rack_monad_unlink` | `moduleId:int` | Unlink the module; group removed when empty. |
| `rack_monad_set_shared_params` | `moduleId:int`, `sharedParams:[int]` | Replace the shared mask atomically via delta. |
| `rack_monad_set_param_shared` | `moduleId:int`, `param:string|int`, `shared:bool` | Toggle one parameter by name/label/index. |
| `rack_monad_set_sync_outputs` | `moduleId:int`, `enabled:bool` | Toggle synchronized output mirroring. |

All monad mutation tools validate arguments and reject invalid/stale IDs or
model mismatches without mutating state. Successful calls push an undoable
`MonadChange` history action (snapshotting affected modules so membership,
shared mask, sync flag and parameter values restore together). Metadata is
also available in `rack_get_patch` (`module.monad`) and `rack_get_param`
(`monadShared`).

## Limitations / notes

- Monad membership, shared-parameter mask, and output-sync toggles push `MonadChange` undo actions from UI/Document/MCP; module add/remove undo/redo also restores links/masks via saved module JSON, and a failed script transaction rolls back mutations. Undo restores module JSON snapshots through `Engine::moduleFromJson()`.
- Only shared parameters and output ports are synchronized; internal module data/state (e.g. clock phase, quantizer state) is not copied except as reflected in the shared parameters and synchronized outputs.
- Group names are optional in JSON for backward compatibility; legacy patches generate readable names on load. Choosing a custom leader/reference (instead of the deterministic lowest module ID) is not implemented.
- Parameter smoothing remains single-slot per Engine; simultaneous smoothing of multiple parameters is not supported (same as unlinked modules).
- VST3 automation on a shared monad parameter is real-time safe and propagates to peers; VST3 automation on an unshared parameter only updates its own instance. The automation call uses the existing shared engine lock and normalization; changing monad membership/mask from another thread is serialized with stepping by the Engine mutex.
- A preset saved from a linked module carries `"monad"` metadata including its shared mask; loading it where the group ID does not exist creates a safe singleton group with that mask, and loading it onto an existing group keeps the live group's mask/sync and snaps only shared params.

## Test

`tests/monad_test.cpp` is a standalone integration test linked against `libRack` (registering a test model under a temporary Core plugin entry). It covers readable/default/renamed group names and their JSON round-trip/deterministic load resolution, create/duplicate/join/unlink/remove cleanup, shared-parameter bidirectional propagation, unshared independence in both directions and across reset/randomize/paramsFromJson/moduleFromJson, toggling ON leader snapshot and OFF stop-propagation/current-value preservation, auto-create via sharing an unlinked parameter, join/batch-load shared-only snapping, clamping/snap, smoothing of shared params, synchronized output leader/follower behavior and channel counts, JSON/patch round-trip including mask, legacy/no-mask defaults, corrupt metadata, and two independent Engines/Contexts. It is built by the `MONAD_TEST` Makefile target (`build/tests/monad_test`) and run by `make test`.
