# AngelScript API Reference (Rack 2.6.6)

This reference is generated from the live AngelScript manifest (`rack://api` / `Document::apiManifest()`).
It contains **713 entries** across 23 categories. JSON snapshot: [`scripting-api.json`](scripting-api.json).

## Runtime model and limits

- AngelScript 2.39 in-process runtime, one per `Document`/Rack context, UI thread only.
- Console/editor/script runs: timeout **1500 ms**; `onTick` event runs: **80 ms**; MCP `rack_run_script`: configurable 50–10000 ms (default 1500 ms).
- Memory budget: **64 MB** per runtime; script stack 128 KB; max API calls **20000** per run; nested calls 32.
- Script source limit: **1 MB** (panel/presentation **256 KB**); script repository reads/writes are capped at **1 MB** and reject symlinks.
- Each console/script/MCP run executes in a history transaction: errors/timeouts roll back document mutations.
- Attached patch scripts are unprivileged by default (no `rack.savePatch`, no script file writes). Use explicit MCP tools or console privileged runs for those.
- Values are handles (`Module`, `Param`, `Port`, `Cable`, `Subpatch`, `VirtualPort`, `Panel`, `Component`, `Macro`); check `.exists()` where available.

## Script structure and callbacks

Console snippets may be bare statements or declare `void main()` / `void onLoad()`. Script files run `main()` if present, else `onLoad()`.

Event scripts attached to a patch can define `void onTick()`; enable them with the Script panel Activer + Autorun toggles (or attach with autorun and enable).

Custom group panel scripts define `void buildPanel(Panel@ p)` and set `p.hp` (required); optional callbacks:

- `void onPanelDraw(Panel@ p, Canvas@ c)`
- `bool onPanelMouse(Panel@ p, MouseEvent@ e)`
- `bool onPanelKey(Panel@ p, KeyEvent@ e)`
- `bool onPanelText(Panel@ p, TextEvent@ e)`
- Component callbacks: `void drawName(Panel@ p, Canvas@ c, Component@ w)`, `bool mouseName(Panel@ p, Component@ w, MouseEvent@ e)`, `bool keyName(...)`, `bool textName(...)`, `bool wheelName(...)`, `void clickName(Panel@ p, Component@ w[, double v])`, `void changeName(Panel@ p, Component@ w, double v)`.

Callback return `true` or setting `e.consumed = true` consumes input. Callback errors/timeouts roll back the event and disable callbacks after repeated errors; errors are reported in the Script panel console.

## Complete manifest

### Global

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| function | `scan` | `uint scan(const string&in str, ?&out...)` | Scan a string with format specifiers and write the parsed values to out references (AngelScript string add-on). |
| function | `format` | `string format(const string&in fmt, const ?&in...)` | Format a string with printf-style placeholders (AngelScript string add-on). |
| function | `formatInt` | `string formatInt(int64 val, const string&in options = "", uint width = 0)` | Format an integer with options (AngelScript string add-on). |
| function | `formatUInt` | `string formatUInt(uint64 val, const string&in options = "", uint width = 0)` | Format an unsigned integer with options (AngelScript string add-on). |
| function | `formatFloat` | `string formatFloat(double val, const string&in options = "", uint width = 0, uint precision = 0)` | Format a float/double with options and precision (AngelScript string add-on). |
| function | `parseInt` | `int64 parseInt(const string&in, uint base = 10, uint&out byteCount = 0)` | Parse a signed integer from a string with base (AngelScript string add-on). |
| function | `parseUInt` | `uint64 parseUInt(const string&in, uint base = 10, uint&out byteCount = 0)` | Parse an unsigned integer from a string with base (AngelScript string add-on). |
| function | `parseFloat` | `double parseFloat(const string&in, uint&out byteCount = 0)` | Parse a floating point number from a string (AngelScript string add-on). |
| function | `join` | `string join(const string[]&in, const string&in)` | Join an array of strings with a separator (AngelScript string add-on). |
| function | `fpFromIEEE` | `float fpFromIEEE(uint)` | Reinterpret IEEE bit representation as a float or double. |
| function | `fpToIEEE` | `uint fpToIEEE(float)` | Reinterpret a float or double as its IEEE bit representation. |
| function | `fpFromIEEE` | `double fpFromIEEE(uint64)` | Reinterpret IEEE bit representation as a float or double. |
| function | `fpToIEEE` | `uint64 fpToIEEE(double)` | Reinterpret a float or double as its IEEE bit representation. |
| function | `closeTo` | `bool closeTo(float, float, float = 0.00001f)` | True when two floats or doubles are within epsilon of each other. |
| function | `closeTo` | `bool closeTo(double, double, double = 0.0000000001)` | True when two floats or doubles are within epsilon of each other. |
| function | `cos` | `float cos(float)` | Cosine of an angle in radians. |
| function | `sin` | `float sin(float)` | Sine of an angle in radians. |
| function | `tan` | `float tan(float)` | Tangent of an angle in radians. |
| function | `acos` | `float acos(float)` | Arc cosine in radians. |
| function | `asin` | `float asin(float)` | Arc sine in radians. |
| function | `atan` | `float atan(float)` | Arc tangent in radians. |
| function | `atan2` | `float atan2(float, float)` | Arc tangent of y/x using the signs to pick the quadrant. |
| function | `cosh` | `float cosh(float)` | Hyperbolic cosine. |
| function | `sinh` | `float sinh(float)` | Hyperbolic sine. |
| function | `tanh` | `float tanh(float)` | Hyperbolic tangent. |
| function | `log` | `float log(float)` | Natural logarithm. |
| function | `log10` | `float log10(float)` | Base-10 logarithm. |
| function | `pow` | `float pow(float, float)` | Raise a value to a power. |
| function | `sqrt` | `float sqrt(float)` | Square root. |
| function | `ceil` | `float ceil(float)` | Round up to the nearest integer. |
| function | `abs` | `float abs(float)` | Absolute value. |
| function | `floor` | `float floor(float)` | Round down to the nearest integer. |
| function | `fraction` | `float fraction(float)` | Fractional part of a float. |
| function | `print` | `void print(const string&in s)` | Print a value to the console output. |
| function | `print` | `void print(int v)` | Print a value to the console output. |
| function | `print` | `void print(int64 v)` | Print a value to the console output. |
| function | `print` | `void print(uint v)` | Print a value to the console output. |
| function | `print` | `void print(double v)` | Print a value to the console output. |
| function | `print` | `void print(bool v)` | Print a value to the console output. |
| function | `println` | `void println(const string&in s)` | Print a value followed by a newline. |
| function | `println` | `void println(int v)` | Print a value followed by a newline. |
| function | `println` | `void println(int64 v)` | Print a value followed by a newline. |
| function | `println` | `void println(uint v)` | Print a value followed by a newline. |
| function | `println` | `void println(double v)` | Print a value followed by a newline. |
| function | `println` | `void println(bool v)` | Print a value followed by a newline. |
| function | `warn` | `void warn(const string&in s)` | Print a warning to the console. |
| function | `error` | `void error(const string&in s)` | Print an error to the console. |
| function | `assert` | `void assert(bool cond)` | Abort the script with an error if the condition is false. |
| function | `assert` | `void assert(bool cond, const string&in msg)` | Abort the script with an error if the condition is false. |
| function | `help` | `void help()` | Show API help. Use help("query") to filter. |
| function | `help` | `void help(const string&in query)` | Show API help. Use help("query") to filter. |
| function | `rgba` | `string rgba(int r, int g, int b, int a = 255)` | Create a #RRGGBBAA color string from 0..255 channels. |
| function | `rgba` | `string rgba(int r, int g, int b)` | Create a #RRGGBBAA color string from 0..255 channels. |
| function | `themeColor` | `string themeColor(const string&in name)` | Return the current theme color as a hex string (text, muted, accent, panel, border, ...). |
| function | `keyCode` | `int keyCode(const string&in name)` | Map a key name ("a", "space", "enter", "left", "f1", ...) to a GLFW key code. |
| function | `hasShift` | `bool hasShift(int mods)` | True when the event modifiers include Shift. |
| function | `hasCtrl` | `bool hasCtrl(int mods)` | True when the event modifiers include Ctrl/Cmd. |
| function | `hasAlt` | `bool hasAlt(int mods)` | True when the event modifiers include Alt/Option. |
| property | `rack` | `Rack@ rack` | Document facade: modules, cables, subpatches, view, patch. |
| property | `scripts` | `Scripts@ scripts` | Script library repository. |
| property | `state` | `dictionary@ state` | Persistent dictionary shared across console runs. |
| property | `panel` | `Panel@ panel` | Currently building/drawing panel handle during panel callbacks (also passed explicitly). |
| property | `canvas` | `Canvas@ canvas` | Currently drawing canvas during panel draw callbacks (also passed explicitly). |

### Rack

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Rack` | `class Rack` | Document facade exposed as the global `rack`. |
| method | `get_audio` | `AudioAPI@ Rack::get_audio() const` | Audio analysis facade (`rack.audio`) for real-time waveform, levels, LUFS, spectrum, spectrogram and stereo data. |
| method | `findModels` | `ModelInfo[]@ Rack::findModels(const string&in query) const` | Search available module models. Query supports words and filters plugin:, tag:, slug:, name:. |
| method | `models` | `ModelInfo[]@ Rack::models() const` | List all available module models. |
| method | `addModule` | `Module Rack::addModule(const string&in model) const` | Create a module from a model query (e.g. "Fundamental:VCO-1" or "VCO-1"). |
| method | `addModuleAt` | `Module Rack::addModuleAt(const string&in model, double x, double y) const` | Create a module at a Rack pixel position. |
| method | `addModuleIn` | `Module Rack::addModuleIn(const string&in model, int64 subpatchId) const` | Create a module inside a subpatch. |
| method | `addModulePlugin` | `Module Rack::addModulePlugin(const string&in plugin, const string&in slug) const` | Create a module from explicit plugin and model slugs. |
| method | `modules` | `Module[]@ Rack::modules() const` | List modules in the current patch. |
| method | `findModules` | `Module[]@ Rack::findModules(const string&in query) const` | Search modules in the current patch by model/plugin/name. |
| method | `module` | `Module Rack::module(int64 id) const` | Get a module by its numeric id. |
| method | `cables` | `Cable[]@ Rack::cables() const` | List all cables in the current patch. |
| method | `subpatches` | `Subpatch[]@ Rack::subpatches() const` | List all subpatches. |
| method | `subpatch` | `Subpatch Rack::subpatch(int64 id) const` | Get a subpatch handle by numeric id (0 = root). |
| method | `group` | `Subpatch Rack::group(int64[]@ ids, const string&in name) const` | Group modules (array of ids) into a new subpatch. |
| method | `groupSelection` | `Subpatch Rack::groupSelection(const string&in name) const` | Group the current selection into a new subpatch. |
| method | `select` | `void Rack::select(const Module&in m) const` | Select a module or array of module ids. |
| method | `select` | `void Rack::select(int64[]@ ids) const` | Select a module or array of module ids. |
| method | `selectAll` | `void Rack::selectAll() const` | Select all modules in the current view. |
| method | `deselectAll` | `void Rack::deselectAll() const` | Clear module and subpatch selection. |
| method | `selected` | `int64[]@ Rack::selected() const` | Return selected module ids. |
| method | `selectedModules` | `Module[]@ Rack::selectedModules() const` | Return selected module handles. |
| method | `selectedSubpatches` | `Subpatch[]@ Rack::selectedSubpatches() const` | Return selected subpatch handles. |
| method | `selectedSubpatchIds` | `int64[]@ Rack::selectedSubpatchIds() const` | Return selected subpatch ids. |
| method | `get_viewMode` | `int Rack::get_viewMode() const` | Return the current view mode: 0 Eurorack, 1 Nodal, 2 Split. |
| method | `set_viewMode` | `void Rack::set_viewMode(int mode)` | Set view mode: 0 Eurorack, 1 Nodal, 2 Split. |
| method | `get_interface` | `string Rack::get_interface() const` | Current top-level interface id (rack, nodal, split, presentation, presentation-split, designer, browser, script, settings, tips). |
| method | `get_currentInterface` | `string Rack::get_currentInterface() const` | Current top-level interface id (property form, because 'interface' is an AngelScript keyword). |
| method | `interfaces` | `string[]@ Rack::interfaces() const` | List available top-level interface ids for navigation. |
| method | `navigate` | `bool Rack::navigate(const string&in target, const string&in tab = "", const string&in view = "", int page = -1, int64 subpatchId = 0, const string&in designerTarget = "") const` | Navigate to an interface id/alias, or "next"/"prev", with optional script tab, presentation view, settings page, designer subpatch and designerTarget; returns true on success. |
| method | `setInterface` | `bool Rack::setInterface(const string&in target) const` | Alias for navigate(target): switch to an interface id/alias. |
| method | `nextInterface` | `bool Rack::nextInterface() const` | Switch to the next available interface in the cycle. |
| method | `prevInterface` | `bool Rack::prevInterface() const` | Switch to the previous available interface in the cycle. |
| method | `screenshot` | `string Rack::screenshot(const string&in path = "") const` | Capture only the VCV Rack window as PNG, never the OS desktop. With no path returns base64 PNG data; with a path saves the PNG (privileged runs only) and returns the path. |
| method | `patchThumbnail` | `string Rack::patchThumbnail(const string&in path = "") const` | Return a base64 PNG thumbnail of the current patch, or of a saved .vcv when path is given (privileged; reads the archive entry without loading the patch). Refused in panel callbacks. |
| method | `selectionThumbnail` | `string Rack::selectionThumbnail(const string&in source = "current", const string&in path = "") const` | Return a base64 PNG thumbnail of the current selection, a .vcvs file (source "file", privileged), or clipboard selection JSON (source "clipboard", privileged). Refused in panel callbacks. |
| method | `listMonadGroups` | `string[]@ Rack::listMonadGroups(const string&in query = "") const` | List monad group ids; optional query filters plugin/model/slug/name. |
| method | `createMonad` | `bool Rack::createMonad(int64 moduleId) const` | Create a monad group for a module (empty shared-parameter mask by default). |
| method | `createMonadFromSelection` | `bool Rack::createMonadFromSelection() const` | Create a monad from the current rack module selection (all selected modules must share one model). |
| method | `createMonadFromModules` | `bool Rack::createMonadFromModules(array<int64>@ ids) const` | Create a monad from an array of module ids (all modules must share one model); linked modules are moved into the new group. |
| method | `joinMonad` | `bool Rack::joinMonad(int64 moduleId, const string&in monadId) const` | Join a module to an existing same-model monad group by id. |
| method | `renameMonad` | `bool Rack::renameMonad(int64 moduleId, const string&in name) const` | Rename a module's monad group; empty name resets to a generated name. |
| method | `unlinkMonad` | `bool Rack::unlinkMonad(int64 moduleId) const` | Unlink a module from its monad group; the group is removed when empty. |
| method | `setMonadParamShared` | `bool Rack::setMonadParamShared(int64 moduleId, int paramId, bool shared) const` | Enable/disable sharing one parameter in a monad group (share auto-creates a group for an unlinked module and snapshots leader value). |
| method | `setMonadSyncOutputs` | `bool Rack::setMonadSyncOutputs(int64 moduleId, bool enabled) const` | Enable/disable synchronized output mirroring for a module's monad group. |
| method | `monadInfo` | `string Rack::monadInfo(int64 moduleId) const` | Return a JSON object describing a module's monad link, members, sharedParams and syncOutputs. |
| method | `focusSubpatch` | `void Rack::focusSubpatch(int64 id) const` | Navigate into a subpatch (0 = root). |
| method | `focusRoot` | `void Rack::focusRoot() const` | Return to the root subpatch. |
| method | `fitView` | `void Rack::fitView() const` | Zoom/fit the current view to the patch. |
| method | `get_patchPath` | `string Rack::get_patchPath() const` | Current patch file path (empty if unsaved). |
| method | `get_dirty` | `bool Rack::get_dirty() const` | True if the patch has unsaved changes. |
| method | `get_moduleCount` | `int Rack::get_moduleCount() const` | Number of modules in the patch. |
| method | `get_cableCount` | `int Rack::get_cableCount() const` | Number of complete cables. |
| method | `savePatch` | `void Rack::savePatch() const` | Save the current patch (to its path or the given path). |
| method | `savePatch` | `void Rack::savePatch(const string&in path) const` | Save the current patch (to its path or the given path). |
| method | `setPresentation` | `void Rack::setPresentation(const string&in script) const` | Attach a root patch presentation panel script (user script or bundled example). |
| method | `setPresentationSource` | `void Rack::setPresentationSource(const string&in name, const string&in source) const` | Attach a root patch presentation panel from inline AngelScript source. |
| method | `clearPresentation` | `void Rack::clearPresentation() const` | Remove the root patch presentation panel. |
| method | `get_hasPresentation` | `bool Rack::get_hasPresentation() const` | True when the root patch has a presentation panel script. |
| method | `get_presentationName` | `string Rack::get_presentationName() const` | Display name of the presentation panel script. |
| method | `get_presentationError` | `string Rack::get_presentationError() const` | Last presentation panel build/runtime error, if any. |
| method | `get_presentationActive` | `bool Rack::get_presentationActive() const` | True when the Rack window is showing presentation mode; assign to show or hide it. |
| method | `set_presentationActive` | `void Rack::set_presentationActive(bool active)` | True when the Rack window is showing presentation mode; assign to show or hide it. |
| method | `setPresentationValue` | `void Rack::setPresentationValue(const string&in name, double value) const` | Set a presentation panel macro/component value by name (0..1). |
| method | `getPresentationValue` | `double Rack::getPresentationValue(const string&in name) const` | Get a presentation panel macro/component value by name. |
| method | `setPresentationView` | `bool Rack::setPresentationView(const string&in name) const` | Switch the active presentation view/page by name. |
| method | `setPanelView` | `bool Rack::setPanelView(int64 subpatchId, const string&in name) const` | Switch the active view/page of a group panel by name. |
| method | `get_focusSubpatchId` | `int64 Rack::get_focusSubpatchId() const` | Id of the subpatch currently focused in the view (0 = root). |
| method | `reloadPanels` | `bool Rack::reloadPanels() const` | Rebuild all custom panels and the root presentation panel. |
| method | `reloadPresentation` | `bool Rack::reloadPresentation() const` | Rebuild the root presentation panel only. |
| method | `getPresentationOpenOnLoad` | `bool Rack::getPresentationOpenOnLoad() const` | True when this patch opens presentation mode automatically on load. |
| method | `setPresentationOpenOnLoad` | `bool Rack::setPresentationOpenOnLoad(bool openOnLoad) const` | Enable/disable automatic presentation mode on patch load (undoable, saved in patch). |
| method | `getPresentationView` | `string Rack::getPresentationView() const` | Current active presentation view/page name. |
| method | `presentationViews` | `string[]@ Rack::presentationViews() const` | List presentation view/page names. |
| method | `getPanelView` | `string Rack::getPanelView(int64 subpatchId) const` | Current active view/page name of a group panel. |
| method | `panelViews` | `string[]@ Rack::panelViews(int64 subpatchId) const` | List view/page names of a group panel. |
| method | `createPanelDesign` | `string Rack::createPanelDesign(bool presentation = true, int64 subpatchId = 0, const string&in name = "") const` | Create an empty WYSIWYG design for the presentation or group panel and return its JSON result. |
| method | `designOp` | `string Rack::designOp(bool presentation, int64 subpatchId, const string&in op, const string&in argsJson = "") const` | Apply one WYSIWYG design operation (views, components, macros, bindings, assets, audio sources) with JSON arguments; returns result JSON. |
| method | `getPanelDesign` | `string Rack::getPanelDesign(bool presentation = true, int64 subpatchId = 0) const` | Get the WYSIWYG design model JSON for the presentation (default) or a group panel. |
| method | `setPanelDesign` | `void Rack::setPanelDesign(bool presentation, int64 subpatchId, const string&in designJson) const` | Replace the WYSIWYG design model JSON (generates and persists the panel script). |
| method | `openPanelDesigner` | `void Rack::openPanelDesigner(bool presentation = true, int64 subpatchId = 0) const` | Open the Panel Designer overlay for the presentation (default) or a group panel. |
| method | `closePanelDesigner` | `void Rack::closePanelDesigner() const` | Close the Panel Designer overlay. |
| method | `get_designerActive` | `bool Rack::get_designerActive() const` | True when the Panel Designer overlay is open. |
| method | `connect` | `Cable Rack::connect(const Port&in outPort, const Port&in inPort) const` | Connect an output port to an input port. |

### ModelInfo

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `ModelInfo` | `class ModelInfo` | Value handle describing a module model. |
| method | `opAssign` | `ModelInfo& ModelInfo::opAssign(const ModelInfo&in)` | Value assignment operator generated for this handle type. |
| method | `get_plugin` | `string ModelInfo::get_plugin() const` | Plugin slug. |
| method | `get_brand` | `string ModelInfo::get_brand() const` | Plugin brand name. |
| method | `get_slug` | `string ModelInfo::get_slug() const` | Model slug. |
| method | `get_name` | `string ModelInfo::get_name() const` | Model display name. |
| method | `get_fullName` | `string ModelInfo::get_fullName() const` | Full model name (plugin/brand + name). |
| method | `get_description` | `string ModelInfo::get_description() const` | Model description text. |
| method | `get_tags` | `string ModelInfo::get_tags() const` | Comma-separated tag names. |
| method | `get_hidden` | `bool ModelInfo::get_hidden() const` | True if the model is hidden. |
| method | `create` | `Module ModelInfo::create()` | Create an instance of this model. |
| method | `createAt` | `Module ModelInfo::createAt(double x, double y)` | Create an instance of this model. |

### Module

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Module` | `class Module` | Value handle for a module instance (invalid handle has id -1). |
| method | `opAssign` | `Module& Module::opAssign(const Module&in)` | Value assignment operator generated for this handle type. |
| method | `get_id` | `int64 Module::get_id() const` | Unique numeric module id. |
| method | `get_plugin` | `string Module::get_plugin() const` | Plugin slug of the module model. |
| method | `get_brand` | `string Module::get_brand() const` | Brand of the module model. |
| method | `get_slug` | `string Module::get_slug() const` | Model slug. |
| method | `get_name` | `string Module::get_name() const` | Model name. |
| method | `get_fullName` | `string Module::get_fullName() const` | Full model name. |
| method | `get_subpatchId` | `int64 Module::get_subpatchId() const` | Containing subpatch id (0 = root). |
| method | `get_subpatchName` | `string Module::get_subpatchName() const` | Containing subpatch name (empty at root). |
| method | `get_bypassed` | `bool Module::get_bypassed() const` | True if the module is bypassed. |
| method | `get_paramCount` | `int Module::get_paramCount() const` | Number of parameters. |
| method | `get_inputCount` | `int Module::get_inputCount() const` | Number of input ports. |
| method | `get_outputCount` | `int Module::get_outputCount() const` | Number of output ports. |
| method | `get_x` | `double Module::get_x() const` | X position in the Eurorack view (Rack pixels). |
| method | `get_y` | `double Module::get_y() const` | Y position in the Eurorack view (Rack pixels). |
| method | `get_hasNodalPos` | `bool Module::get_hasNodalPos() const` | True if a custom Nodal position is stored. |
| method | `get_nodalX` | `double Module::get_nodalX() const` | X position in the Nodal view (pixels). |
| method | `get_nodalY` | `double Module::get_nodalY() const` | Y position in the Nodal view (pixels). |
| method | `exists` | `bool Module::exists() const` | True if the module still exists. |
| method | `param` | `Param Module::param(const string&in name) const` | Get a parameter by name or index. |
| method | `param` | `Param Module::param(int index) const` | Get a parameter by name or index. |
| method | `setParam` | `void Module::setParam(const string&in name, double value) const` | Set a parameter value by name or index. |
| method | `setParam` | `void Module::setParam(int index, double value) const` | Set a parameter value by name or index. |
| method | `getParam` | `double Module::getParam(const string&in name) const` | Get a parameter value by name or index. |
| method | `getParam` | `double Module::getParam(int index) const` | Get a parameter value by name or index. |
| method | `input` | `Port Module::input(const string&in name) const` | Get an input port by name or index. |
| method | `input` | `Port Module::input(int id) const` | Get an input port by name or index. |
| method | `output` | `Port Module::output(const string&in name) const` | Get an output port by name or index. |
| method | `output` | `Port Module::output(int id) const` | Get an output port by name or index. |
| method | `params` | `Param[]@ Module::params() const` | Get a parameter by name or index. |
| method | `inputs` | `Port[]@ Module::inputs() const` | Get an input port by name or index. |
| method | `outputs` | `Port[]@ Module::outputs() const` | Get an output port by name or index. |
| method | `setBypassed` | `void Module::setBypassed(bool bypassed) const` | Bypass or unbypass the module. |
| method | `setPos` | `void Module::setPos(double x, double y) const` | Move the module in the Rack view (pixels). |
| method | `setNodalPos` | `void Module::setNodalPos(double x, double y) const` | Move the module in the Nodal view (pixels). |
| method | `remove` | `void Module::remove() const` | Remove this module and its cables. |
| method | `select` | `void Module::select() const` | Select this module. |
| method | `monadIsLinked` | `bool Module::monadIsLinked() const` | True when this module belongs to a monad group. |
| method | `monadId` | `string Module::monadId() const` | Monad group id of this module (empty if unlinked). |
| method | `monadName` | `string Module::monadName() const` | Readable monad group name of this module (empty if unlinked). |
| method | `monadSetName` | `bool Module::monadSetName(const string&in name) const` | Rename this module's monad group; empty name resets to a generated name. |
| method | `monadMemberCount` | `int Module::monadMemberCount() const` | Number of modules in this module's monad group. |
| method | `monadSyncOutputs` | `bool Module::monadSyncOutputs() const` | True when output synchronization is enabled for the monad group. |
| method | `monadSharedParams` | `int[]@ Module::monadSharedParams() const` | Array of parameter indices shared by the monad group. |
| method | `monadIsParamShared` | `bool Module::monadIsParamShared(int paramId) const` | True when parameter paramId is shared by the monad group. |
| method | `monadSetParamShared` | `bool Module::monadSetParamShared(int paramId, bool shared) const` | Toggle sharing for one parameter (ON snapshots leader value; OFF stops propagation and keeps values). |
| method | `monadShareParam` | `bool Module::monadShareParam(int paramId) const` | Share parameter paramId with the monad group (creates a monad if unlinked). |
| method | `monadUnshareParam` | `bool Module::monadUnshareParam(int paramId) const` | Stop sharing parameter paramId with the monad group. |
| method | `monadSetSyncOutputs` | `bool Module::monadSetSyncOutputs(bool syncOutputs) const` | Enable/disable output synchronization for this module's monad group. |
| method | `monadCreate` | `bool Module::monadCreate() const` | Create a new monad group containing this module (no shared parameters by default). |
| method | `monadJoin` | `bool Module::monadJoin(const string&in id) const` | Join this module to an existing same-model monad group id. |
| method | `monadUnlink` | `void Module::monadUnlink() const` | Unlink this module from its monad group. |
| method | `monadListGroups` | `string[]@ Module::monadListGroups() const` | List monad group ids for this module's model. |
| method | `monadGroupMemberCount` | `int Module::monadGroupMemberCount(const string&in id) const` | Member count of a monad group id. |
| method | `monadGroupMemberIds` | `int64[]@ Module::monadGroupMemberIds(const string&in id) const` | Member module ids of a monad group id. |

### Param

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Param` | `class Param` | Value handle for one module parameter. |
| method | `opAssign` | `Param& Param::opAssign(const Param&in)` | Value assignment operator generated for this handle type. |
| method | `get_moduleId` | `int64 Param::get_moduleId() const` | Owning module id. |
| method | `get_id` | `int Param::get_id() const` | Parameter index within the module. |
| method | `get_name` | `string Param::get_name() const` | Parameter name. |
| method | `get_label` | `string Param::get_label() const` | Parameter label (may include display formatting). |
| method | `get_displayValue` | `string Param::get_displayValue() const` | Formatted display value including unit. |
| method | `get_unit` | `string Param::get_unit() const` | Parameter unit string. |
| method | `get_description` | `string Param::get_description() const` | Parameter description. |
| method | `get_value` | `double Param::get_value() const` | Raw parameter value. |
| method | `set_value` | `void Param::set_value(double value)` | Set the raw parameter value (clamped to range). |
| method | `get_scaledValue` | `double Param::get_scaledValue() const` | Normalized value in 0..1. |
| method | `set_scaledValue` | `void Param::set_scaledValue(double value)` | Set the parameter value from a 0..1 scaled value. |
| method | `get_min` | `double Param::get_min() const` | Minimum raw value. |
| method | `get_max` | `double Param::get_max() const` | Maximum raw value. |
| method | `get_default` | `double Param::get_default() const` | Default raw value. |
| method | `exists` | `bool Param::exists() const` | True if the parameter still exists. |
| method | `reset` | `void Param::reset() const` | Reset parameter to its default value. |

### Port

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Port` | `class Port` | Value handle for one module port. |
| method | `opAssign` | `Port& Port::opAssign(const Port&in)` | Value assignment operator generated for this handle type. |
| method | `get_moduleId` | `int64 Port::get_moduleId() const` | Owning module id. |
| method | `get_id` | `int Port::get_id() const` | Port index on the module. |
| method | `get_isInput` | `bool Port::get_isInput() const` | True for an input port. |
| method | `get_isOutput` | `bool Port::get_isOutput() const` | True for an output port. |
| method | `get_name` | `string Port::get_name() const` | Short port name. |
| method | `get_fullName` | `string Port::get_fullName() const` | Full port name. |
| method | `get_connected` | `bool Port::get_connected() const` | True if any cable is connected. |
| method | `get_voltage` | `double Port::get_voltage() const` | Read the current voltage on this port. |
| method | `get_channels` | `int Port::get_channels() const` | Channel count (0/1 = mono, >1 = poly). |
| method | `connect` | `Cable Port::connect(const Port&in other) const` | Connect this output port to an input port (replaces existing input cable). |
| method | `disconnect` | `void Port::disconnect() const` | Disconnect all cables from this port. |
| method | `cables` | `Cable[]@ Port::cables() const` | Return cables attached to this port. |

### Cable

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Cable` | `class Cable` | Value handle for a cable. |
| method | `opAssign` | `Cable& Cable::opAssign(const Cable&in)` | Value assignment operator generated for this handle type. |
| method | `get_id` | `int64 Cable::get_id() const` | Cable id. |
| method | `get_outputModuleId` | `int64 Cable::get_outputModuleId() const` | Output module id. |
| method | `get_inputModuleId` | `int64 Cable::get_inputModuleId() const` | Input module id. |
| method | `get_outputId` | `int Cable::get_outputId() const` | Output port index. |
| method | `get_inputId` | `int Cable::get_inputId() const` | Input port index. |
| method | `get_color` | `string Cable::get_color() const` | Cable color as hex string. |
| method | `get_outputModule` | `Module Cable::get_outputModule() const` | Output module handle. |
| method | `get_inputModule` | `Module Cable::get_inputModule() const` | Input module handle. |
| method | `get_outputPort` | `Port Cable::get_outputPort() const` | Output port handle. |
| method | `get_inputPort` | `Port Cable::get_inputPort() const` | Input port handle. |
| method | `remove` | `void Cable::remove() const` | Remove this cable. |

### Subpatch

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Subpatch` | `class Subpatch` | Value handle for a subpatch/group. |
| method | `opAssign` | `Subpatch& Subpatch::opAssign(const Subpatch&in)` | Value assignment operator generated for this handle type. |
| method | `get_id` | `int64 Subpatch::get_id() const` | Subpatch id (0 = root). |
| method | `get_name` | `string Subpatch::get_name() const` | Subpatch name. |
| method | `get_parent` | `int64 Subpatch::get_parent() const` | Parent subpatch id (0 = root). |
| method | `get_color` | `string Subpatch::get_color() const` | Subpatch color as #RRGGBB. |
| method | `get_collapsed` | `bool Subpatch::get_collapsed() const` | True if collapsed to its proxy panel. |
| method | `get_moduleCount` | `int Subpatch::get_moduleCount() const` | Direct child module count. |
| method | `get_childCount` | `int Subpatch::get_childCount() const` | Direct child subpatch count. |
| method | `get_hasPanel` | `bool Subpatch::get_hasPanel() const` | True when this group has a custom panel script. |
| method | `get_panelHp` | `int Subpatch::get_panelHp() const` | Width of the custom panel in HP. |
| method | `get_panelName` | `string Subpatch::get_panelName() const` | Display name of the custom panel script. |
| method | `get_panelError` | `string Subpatch::get_panelError() const` | Last panel build/runtime error, if any. |
| method | `setPanel` | `void Subpatch::setPanel(const string&in script) const` | Attach a custom AngelScript panel (user or example script) to this group. |
| method | `setPanelSource` | `void Subpatch::setPanelSource(const string&in name, const string&in source) const` | Attach a custom panel from inline AngelScript source. |
| method | `clearPanel` | `void Subpatch::clearPanel() const` | Remove the custom panel from this group. |
| method | `setPanelHp` | `void Subpatch::setPanelHp(int hp) const` | Set the panel width in HP (the panel script also sets p.hp). |
| method | `get_panelView` | `string Subpatch::get_panelView() const` | Current active view/page of this group panel. |
| method | `panelViews` | `string[]@ Subpatch::panelViews() const` | List view/page names of this group panel. |
| method | `setPanelView` | `bool Subpatch::setPanelView(const string&in name) const` | Switch the active view/page of this group panel by name. |
| method | `setMacro` | `void Subpatch::setMacro(const string&in name, double value) const` | Set a panel macro/component value by name (0..1). |
| method | `getMacro` | `double Subpatch::getMacro(const string&in name) const` | Get a panel macro/component value by name. |
| method | `rename` | `void Subpatch::rename(const string&in name) const` | Rename this subpatch. |
| method | `setColor` | `void Subpatch::setColor(const string&in color) const` | Set subpatch color from a #RRGGBB string. |
| method | `setCollapsed` | `void Subpatch::setCollapsed(bool collapsed) const` | Collapse or expand the subpatch. |
| method | `focus` | `void Subpatch::focus() const` | Navigate into this subpatch. |
| method | `ungroup` | `void Subpatch::ungroup() const` | Ungroup this subpatch. |
| method | `modules` | `Module[]@ Subpatch::modules() const` | Direct child modules. |
| method | `children` | `Subpatch[]@ Subpatch::children() const` | Direct child subpatches. |
| method | `virtualPorts` | `VirtualPort[]@ Subpatch::virtualPorts() const` | Virtual boundary ports of this subpatch. |
| method | `moveModule` | `void Subpatch::moveModule(const Module&in m) const` | Move a module into this subpatch. |

### VirtualPort

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `VirtualPort` | `class VirtualPort` | Value handle for a virtual boundary port. |
| method | `opAssign` | `VirtualPort& VirtualPort::opAssign(const VirtualPort&in)` | Value assignment operator generated for this handle type. |
| method | `get_id` | `int64 VirtualPort::get_id() const` | Virtual port id. |
| method | `get_subpatchId` | `int64 VirtualPort::get_subpatchId() const` | Owning subpatch id. |
| method | `get_name` | `string VirtualPort::get_name() const` | Display name. |
| method | `get_isInput` | `bool VirtualPort::get_isInput() const` | True for an input virtual port. |
| method | `get_targetCount` | `int VirtualPort::get_targetCount() const` | Number of target physical ports. |
| method | `rename` | `void VirtualPort::rename(const string&in name) const` | Rename the virtual port. |
| method | `remove` | `void VirtualPort::remove() const` | Remove the virtual port. |
| method | `addTarget` | `void VirtualPort::addTarget(const Port&in p) const` | Add a physical port as a target. |
| method | `removeTarget` | `void VirtualPort::removeTarget(const Port&in p) const` | Remove a physical port target. |

### ScriptInfo

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `ScriptInfo` | `class ScriptInfo` | Value handle describing a script entry. |
| method | `opAssign` | `ScriptInfo& ScriptInfo::opAssign(const ScriptInfo&in)` | Value assignment operator generated for this handle type. |
| method | `get_name` | `string ScriptInfo::get_name() const` | Tool script filename. |
| method | `get_description` | `string ScriptInfo::get_description() const` | Tool description from metadata or first line comment. |
| method | `get_tags` | `string ScriptInfo::get_tags() const` | Tool tags metadata. |
| method | `get_builtin` | `bool ScriptInfo::get_builtin() const` | True for bundled example tools. |
| method | `get_autorun` | `bool ScriptInfo::get_autorun() const` | True when the attached script is ticked every frame. |
| method | `get_enabled` | `bool ScriptInfo::get_enabled() const` | True when the attached script is enabled (or the tool is listed). |
| method | `get_favorite` | `bool ScriptInfo::get_favorite() const` | True when the user tool is marked as favorite. |
| method | `get_inPatch` | `bool ScriptInfo::get_inPatch() const` | True when a script with this name is attached to the current patch. |
| method | `get_patchEnabled` | `bool ScriptInfo::get_patchEnabled() const` | True when the attached copy is enabled. |
| method | `get_patchAutorun` | `bool ScriptInfo::get_patchAutorun() const` | True when the attached copy has autorun enabled. |
| method | `get_sourceDiffers` | `bool ScriptInfo::get_sourceDiffers() const` | True when the attached patch copy differs from the tool file on disk. |
| method | `get_hasOnTick` | `bool ScriptInfo::get_hasOnTick() const` | True when the source defines onTick. |
| method | `get_tickErrorCount` | `int ScriptInfo::get_tickErrorCount() const` | Consecutive tick errors for the attached copy. |
| method | `get_lastError` | `string ScriptInfo::get_lastError() const` | Last runtime error of the attached copy, if any. |
| method | `get_modified` | `double ScriptInfo::get_modified() const` | File modification time. |

### Scripts

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Scripts` | `class Scripts` | Script repository handle exposed as global `scripts`. |
| method | `list` | `ScriptInfo[]@ Scripts::list() const` | List user tools with metadata, patch status and capabilities. |
| method | `examples` | `ScriptInfo[]@ Scripts::examples() const` | List bundled example tools with metadata and capabilities. |
| method | `read` | `string Scripts::read(const string&in name) const` | Read a user tool source. |
| method | `readExample` | `string Scripts::readExample(const string&in name) const` | Read a bundled example tool source. |
| method | `write` | `void Scripts::write(const string&in name, const string&in source) const` | Write (overwrite) a user tool source (privileged runs only). |
| method | `remove` | `void Scripts::remove(const string&in name) const` | Delete a user tool (privileged runs only). |
| method | `rename` | `void Scripts::rename(const string&in oldName, const string&in newName) const` | Rename a user tool (privileged runs only). |
| method | `copyExample` | `void Scripts::copyExample(const string&in name) const` | Copy a bundled example into a unique user tool name (privileged runs only). |
| method | `duplicate` | `string Scripts::duplicate(const string&in name, bool builtin = false) const` | Duplicate a user tool or example under a unique user tool name; returns the created name. |
| method | `writeNew` | `string Scripts::writeNew(const string&in name, const string&in source) const` | Write source to a new unique user tool derived from name; returns the created name. |
| method | `importTool` | `string Scripts::importTool(const string&in path) const` | Import an external .as file as a new unique user tool; returns the created name (privileged). |
| method | `metadataJson` | `string Scripts::metadataJson() const` | Return the user tools metadata map (.script-meta.json) as JSON. |
| method | `setMetadata` | `void Scripts::setMetadata(const string&in name, const string&in description, const string&in tags, bool favorite) const` | Set description, tags and favorite metadata for a tool (privileged runs only). |
| method | `setFavorite` | `void Scripts::setFavorite(const string&in name, bool favorite) const` | Toggle the favorite flag of a tool while preserving its other metadata (privileged). |
| method | `recent` | `string[]@ Scripts::recent() const` | Return recently run/used tool names, newest first. |
| method | `favorites` | `ScriptInfo[]@ Scripts::favorites() const` | Return favorite user tools as ScriptInfo handles. |
| method | `attached` | `ScriptInfo[]@ Scripts::attached() const` | List tools attached to the current patch with runtime state. |
| method | `attach` | `void Scripts::attach(const string&in name, bool autorun = false, bool builtin = false) const` | Attach a tool or example to the current patch (privileged). |
| method | `syncAttached` | `bool Scripts::syncAttached(const string&in name) const` | Refresh an attached patch script source from its user tool file (privileged). |
| method | `saveAttachedAsTool` | `string Scripts::saveAttachedAsTool(const string&in name, const string&in newName = "") const` | Save an attached patch script as a new unique user tool and rename the attachment; returns the created name. |
| method | `detach` | `void Scripts::detach(const string&in name) const` | Detach a tool from the current patch (privileged). |

### AudioAPI

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `AudioAPI` | `class AudioAPI` | Audio analysis facade exposed as rack.audio. |
| method | `source` | `AudioSource AudioAPI::source(const string&in name, int64 moduleId, int portId, const string&in channelMode)` | Create or get a named audio source tapping a module output port (name, moduleId, portId, channelMode). |
| method | `source` | `AudioSource AudioAPI::source(const string&in name, int64 moduleId, int portId)` | Create or get a named audio source tapping a module output port (name, moduleId, portId, channelMode). |
| method | `release` | `bool AudioAPI::release(const string&in name)` | Release a named audio source; existing snapshots stay valid. |
| method | `exists` | `bool AudioAPI::exists(const string&in name)` | True when a named audio source exists. |
| method | `get_sourceCount` | `int AudioAPI::get_sourceCount() const` | Number of active named audio sources. |

### AudioSource

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `AudioSource` | `class AudioSource` | Value handle for a named audio source. |
| method | `opAssign` | `AudioSource& AudioSource::opAssign(const AudioSource&in)` | Value assignment operator generated for this handle type. |
| method | `get_name` | `string AudioSource::get_name() const` | Source name. |
| method | `exists` | `bool AudioSource::exists() const` | True if the source still exists. |
| method | `snapshot` | `AudioSnapshot@ AudioSource::snapshot() const` | Return an immutable AudioSnapshot handle (null until the first snapshot). |
| method | `setWaveform` | `bool AudioSource::setWaveform(int samples)` | Enable waveform capture with up to N samples (16..16384). |
| method | `setLevels` | `bool AudioSource::setLevels()` | Enable peak / RMS / clip level analysis. |
| method | `setLoudness` | `bool AudioSource::setLoudness()` | Enable BS.1770 loudness (momentary, short-term, integrated) and RMS. |
| method | `setSpectrum` | `bool AudioSource::setSpectrum(int fftSize, double smoothing = 0.0)` | Enable FFT spectrum (fftSize 1024..16384, smoothing 0..0.95). |
| method | `setSpectrogram` | `bool AudioSource::setSpectrogram(int fftSize, int columns = 128, int rows = 64, double smoothing = 0.0)` | Enable spectrogram history (fftSize, columns, rows, smoothing). |
| method | `setStereo` | `bool AudioSource::setStereo()` | Enable stereo Lissajous points, correlation, width and balance. |
| method | `resetIntegrated` | `bool AudioSource::resetIntegrated()` | Reset integrated LUFS block history. |

### AudioSnapshot

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `AudioSnapshot` | `class AudioSnapshot` | Immutable audio analysis snapshot published at ~60 Hz max. |
| method | `get_valid` | `bool AudioSnapshot::get_valid() const` | True when the source is resolved and has produced samples. |
| method | `get_stale` | `bool AudioSnapshot::get_stale() const` | True when no new snapshot arrived for more than 500 ms. |
| method | `get_ageMs` | `double AudioSnapshot::get_ageMs() const` | Milliseconds since the snapshot was published. |
| method | `get_sequence` | `double AudioSnapshot::get_sequence() const` | Monotonic publication sequence number. |
| method | `get_epoch` | `double AudioSnapshot::get_epoch() const` | Configuration epoch (changes on source/analysis reconfiguration). |
| method | `get_engineFrame` | `double AudioSnapshot::get_engineFrame() const` | Engine frame index of the last captured sample. |
| method | `get_sampleRate` | `double AudioSnapshot::get_sampleRate() const` | Engine sample rate in Hz. |
| method | `get_channels` | `int AudioSnapshot::get_channels() const` | Channel count (1 mono, 2 stereo). |
| method | `get_droppedSamples` | `double AudioSnapshot::get_droppedSamples() const` | Samples dropped because the audio ring was full. |
| method | `get_discontinuity` | `double AudioSnapshot::get_discontinuity() const` | Discontinuity counter (ring overrun or reconfiguration). |
| method | `get_error` | `string AudioSnapshot::get_error() const` | Print an error to the console. |
| method | `get_sourceName` | `string AudioSnapshot::get_sourceName() const` | Name of the audio source this snapshot belongs to. |
| method | `get_hasWaveform` | `bool AudioSnapshot::get_hasWaveform() const` | True when waveform analysis is enabled and available. |
| method | `get_waveformCount` | `int AudioSnapshot::get_waveformCount() const` | Number of waveform samples in waveformSample(i). |
| method | `waveformSample` | `double AudioSnapshot::waveformSample(int i) const` | Waveform sample value at index i (volts). |
| method | `get_waveformRms` | `double AudioSnapshot::get_waveformRms() const` | RMS of the waveform window (volts). |
| method | `get_waveformMin` | `double AudioSnapshot::get_waveformMin() const` | Minimum sample value of the waveform window (volts). |
| method | `get_waveformMax` | `double AudioSnapshot::get_waveformMax() const` | Maximum sample value of the waveform window (volts). |
| method | `get_waveformFrequencyHz` | `double AudioSnapshot::get_waveformFrequencyHz() const` | Estimated fundamental frequency from zero crossings (Hz). |
| method | `get_waveformTriggerFound` | `bool AudioSnapshot::get_waveformTriggerFound() const` | True when a rising zero crossing was found for triggering. |
| method | `get_hasLevels` | `bool AudioSnapshot::get_hasLevels() const` | True when level analysis is enabled and available. |
| method | `get_peak` | `double AudioSnapshot::get_peak() const` | Instantaneous peak absolute amplitude (volts). |
| method | `get_peakDb` | `double AudioSnapshot::get_peakDb() const` | Peak level in dBFS (+/-10 V full scale). |
| method | `get_peakHoldDb` | `double AudioSnapshot::get_peakHoldDb() const` | Peak-hold level in dBFS with 20 dB/s falloff. |
| method | `get_rmsFastDb` | `double AudioSnapshot::get_rmsFastDb() const` | RMS level, 0.3 s window, in dBFS. |
| method | `get_rmsSlowDb` | `double AudioSnapshot::get_rmsSlowDb() const` | RMS level, 1.0 s window, in dBFS. |
| method | `get_clipped` | `bool AudioSnapshot::get_clipped() const` | True while a >= 10 V clip is held. |
| method | `get_hasLoudness` | `bool AudioSnapshot::get_hasLoudness() const` | True when loudness analysis is enabled and available. |
| method | `get_momentaryLufs` | `double AudioSnapshot::get_momentaryLufs() const` | Momentary loudness (400 ms window, LUFS). |
| method | `get_shortTermLufs` | `double AudioSnapshot::get_shortTermLufs() const` | Short-term loudness (3 s window, LUFS). |
| method | `get_integratedLufs` | `double AudioSnapshot::get_integratedLufs() const` | Integrated loudness with -70 LUFS absolute and -10 LU relative gating. |
| method | `get_lufsRmsFastDb` | `double AudioSnapshot::get_lufsRmsFastDb() const` | RMS fast (0.3 s) shown with loudness (dBFS). |
| method | `get_lufsRmsSlowDb` | `double AudioSnapshot::get_lufsRmsSlowDb() const` | RMS slow (1.0 s) shown with loudness (dBFS). |
| method | `get_lufsPeakDb` | `double AudioSnapshot::get_lufsPeakDb() const` | Peak level shown with loudness (dBFS). |
| method | `get_lufsClipped` | `bool AudioSnapshot::get_lufsClipped() const` | Clip indicator attached to loudness data. |
| method | `get_integratedDurationMs` | `double AudioSnapshot::get_integratedDurationMs() const` | Duration covered by integrated loudness gating blocks (ms). |
| method | `get_integratedActiveBlocks` | `double AudioSnapshot::get_integratedActiveBlocks() const` | Number of 400 ms blocks above the absolute gate. |
| method | `get_integratedGatedBlocks` | `double AudioSnapshot::get_integratedGatedBlocks() const` | Number of blocks passing the relative gate. |
| method | `get_hasSpectrum` | `bool AudioSnapshot::get_hasSpectrum() const` | True when spectrum analysis is enabled and available. |
| method | `get_fftSize` | `int AudioSnapshot::get_fftSize() const` | FFT size (bins = fftSize/2 + 1). |
| method | `get_binCount` | `int AudioSnapshot::get_binCount() const` | Number of spectrum bins. |
| method | `binDb` | `double AudioSnapshot::binDb(int i) const` | Smoothed magnitude of spectrum bin i in dBFS. |
| method | `binHz` | `double AudioSnapshot::binHz(int i) const` | Center frequency of spectrum bin i in Hz. |
| method | `get_spectrumPeakHz` | `double AudioSnapshot::get_spectrumPeakHz() const` | Frequency of the loudest spectrum bin (Hz). |
| method | `get_spectrumPeakDb` | `double AudioSnapshot::get_spectrumPeakDb() const` | Magnitude of the loudest spectrum bin (dBFS). |
| method | `get_spectrumPeakNote` | `string AudioSnapshot::get_spectrumPeakNote() const` | Note name of the loudest spectrum bin (e.g. A4). |
| method | `get_hasSpectrogram` | `bool AudioSnapshot::get_hasSpectrogram() const` | True when spectrogram analysis is enabled and available. |
| method | `get_spectrogramColumns` | `int AudioSnapshot::get_spectrogramColumns() const` | Number of spectrogram history columns. |
| method | `get_spectrogramRows` | `int AudioSnapshot::get_spectrogramRows() const` | Number of log-frequency rows per column. |
| method | `get_spectrogramFftSize` | `int AudioSnapshot::get_spectrogramFftSize() const` | FFT size used by the spectrogram. |
| method | `spectrogramCellDb` | `double AudioSnapshot::spectrogramCellDb(int col, int row) const` | Log-frequency dB cell for column and row (row 0 = highest frequency). |
| method | `get_spectrogramColumnWrite` | `int AudioSnapshot::get_spectrogramColumnWrite() const` | Index of the next spectrogram column ring write. |
| method | `get_spectrogramFrames` | `double AudioSnapshot::get_spectrogramFrames() const` | Total spectrogram columns written. |
| method | `get_hasStereo` | `bool AudioSnapshot::get_hasStereo() const` | True when stereo analysis is enabled and available. |
| method | `get_stereoAvailable` | `bool AudioSnapshot::get_stereoAvailable() const` | True when the tapped source is a real stereo pair. |
| method | `get_stereoPointCount` | `int AudioSnapshot::get_stereoPointCount() const` | Number of Lissajous points available. |
| method | `stereoPointX` | `double AudioSnapshot::stereoPointX(int i) const` | Left/right plotted X coordinate at point i (volts). |
| method | `stereoPointY` | `double AudioSnapshot::stereoPointY(int i) const` | Left/right plotted Y coordinate at point i (volts). |
| method | `get_correlation` | `double AudioSnapshot::get_correlation() const` | Stereo phase correlation (-1..+1). |
| method | `get_corrLow` | `double AudioSnapshot::get_corrLow() const` | Low-band stereo correlation (<= 200 Hz). |
| method | `get_corrMid` | `double AudioSnapshot::get_corrMid() const` | Mid-band stereo correlation (200 Hz..2 kHz). |
| method | `get_corrHigh` | `double AudioSnapshot::get_corrHigh() const` | High-band stereo correlation (>= 2 kHz). |
| method | `get_width` | `double AudioSnapshot::get_width() const` | Side/mid RMS ratio. |
| method | `get_balance` | `double AudioSnapshot::get_balance() const` | Right/left balance (-1..+1). |

### Panel

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Panel` | `class Panel` | Panel model passed to buildPanel(Panel@ p) and callbacks. |
| method | `get_hp` | `int Panel::get_hp() const` | Panel width in HP (required in buildPanel for group panels; ignored for presentation panels). |
| method | `set_hp` | `void Panel::set_hp(int hp)` | Panel width in HP (required in buildPanel for group panels; ignored for presentation panels). |
| method | `addView` | `void Panel::addView(const string&in name)` | Add a named view/page during buildPanel (max 16 views). |
| method | `setView` | `bool Panel::setView(const string&in name)` | Switch the build or runtime active view by name (returns false if unknown). |
| method | `get_view` | `string Panel::get_view() const` | Current active/build view name. |
| method | `get_viewCount` | `int Panel::get_viewCount() const` | Number of views defined on the panel. |
| method | `viewAt` | `string Panel::viewAt(int index) const` | Name of the view at an index. |
| method | `hasView` | `bool Panel::hasView(const string&in name) const` | True when the panel defines a view with this name. |
| method | `renameView` | `bool Panel::renameView(const string&in oldName, const string&in newName)` | Rename a view during buildPanel and update component view/viewTarget references. |
| method | `removeView` | `bool Panel::removeView(const string&in name)` | Remove a view and its components during buildPanel (at least one view must remain). |
| method | `moveView` | `bool Panel::moveView(const string&in name, int index)` | Reorder a view during buildPanel. |
| method | `duplicateView` | `string Panel::duplicateView(const string&in name, const string&in newName = "")` | Duplicate a view and its components during buildPanel; returns the new view name. |
| method | `get_isPresentation` | `bool Panel::get_isPresentation() const` | True when buildPanel is building the root patch full-surface presentation panel. |
| method | `get_subpatchId` | `int64 Panel::get_subpatchId() const` | Owning group id. |
| method | `get_width` | `double Panel::get_width() const` | Panel width in pixels (hp * 15 for group panels, full surface width for presentation panels). |
| method | `get_height` | `double Panel::get_height() const` | Panel height in pixels (340 for group panels, full surface height for presentation panels). |
| method | `get_title` | `string Panel::get_title() const` | Optional panel title metadata. |
| method | `set_title` | `void Panel::set_title(const string&in title)` | Set panel title metadata. |
| method | `get_background` | `string Panel::get_background() const` | Background color string (empty = theme panel). |
| method | `set_background` | `void Panel::set_background(const string&in color)` | Set background color (#RRGGBB/#RRGGBBAA, named or transparent). |
| method | `get_accent` | `string Panel::get_accent() const` | Accent color override. |
| method | `set_accent` | `void Panel::set_accent(const string&in color)` | Set accent color. |
| method | `get_onDraw` | `string Panel::get_onDraw() const` | Optional override callback name for onPanelDraw. |
| method | `set_onDraw` | `void Panel::set_onDraw(const string&in name)` | Set panel draw callback name: void fn(Panel@ p, Canvas@ c). |
| method | `get_onMouse` | `string Panel::get_onMouse() const` | Optional override callback name for onPanelMouse. |
| method | `set_onMouse` | `void Panel::set_onMouse(const string&in name)` | Set panel mouse callback name: bool fn(Panel@ p, MouseEvent@ e). |
| method | `get_onKey` | `string Panel::get_onKey() const` | Optional override callback name for onPanelKey. |
| method | `set_onKey` | `void Panel::set_onKey(const string&in name)` | Set panel key callback name: bool fn(Panel@ p, KeyEvent@ e). |
| method | `get_onText` | `string Panel::get_onText() const` | Optional override callback name for onPanelText. |
| method | `set_onText` | `void Panel::set_onText(const string&in name)` | Set panel text callback name: bool fn(Panel@ p, TextEvent@ e). |
| method | `addKnob` | `Component@ Panel::addKnob(const string&in label, double x, double y, double radius = 14.0)` | Add a knob component. value is normalized 0..1; bind it to a parameter or macro. |
| method | `addSlider` | `Component@ Panel::addSlider(const string&in label, double x, double y, double w, double h, bool horizontal = false)` | Add a vertical or horizontal slider component. |
| method | `addButton` | `Component@ Panel::addButton(const string&in label, double x, double y, double w, double h)` | Add a momentary button component (use onClick). |
| method | `addToggle` | `Component@ Panel::addToggle(const string&in label, double x, double y, double w, double h)` | Add a toggle component (value 0 or 1). |
| method | `addLabel` | `Component@ Panel::addLabel(const string&in text, double x, double y, double size = 10.0, const string&in color = "")` | Add a static text label. |
| method | `addLed` | `Component@ Panel::addLed(const string&in label, double x, double y, double radius = 5.0, const string&in color = "")` | Add an indicator LED bound to a parameter or macro. |
| method | `addMeter` | `Component@ Panel::addMeter(const string&in label, double x, double y, double w, double h, const string&in color = "")` | Add a level meter component. |
| method | `addDisplay` | `Component@ Panel::addDisplay(const string&in label, double x, double y, double w, double h)` | Add a numeric/parameter value display. |
| method | `addCustom` | `Component@ Panel::addCustom(const string&in name, double x, double y, double w, double h)` | Add a custom component drawn and handled by script callbacks. |
| method | `addImage` | `Component@ Panel::addImage(const string&in name, double x, double y, double w, double h, const string&in asset)` | Add a static image component using an embedded design asset id. |
| method | `createImage` | `CanvasImage@ Panel::createImage(const string&in name, double width, double height, const string&in drawCallback = "")` | Create an offscreen CanvasImage cache (name, width, height, draw callback) during buildPanel. Max 64 images, 4096 px dimension, 4 Mpx per image and 6 Mpx per panel. |
| method | `image` | `CanvasImage@ Panel::image(const string&in name) const` | Get an offscreen CanvasImage by name (NULL if absent). |
| method | `imageAt` | `CanvasImage@ Panel::imageAt(int index) const` | Get an offscreen CanvasImage by index. |
| method | `get_imageCount` | `int Panel::get_imageCount() const` | Number of offscreen CanvasImages defined by the panel. |
| method | `get_drawMs` | `double Panel::get_drawMs() const` | Duration in milliseconds of the last completed panel draw (including nested image renders/callbacks); useful for benchmarking. |
| method | `addFilmstrip` | `Component@ Panel::addFilmstrip(const string&in name, const string&in label, double x, double y, double w, double h, const string&in asset, int frames = 1, int columns = 1, int rows = 1, const string&in behavior = "static")` | Add a sprite-sheet image component using an embedded asset; behavior can be static/knob/slider/toggle/button. |
| method | `addAudioView` | `Component@ Panel::addAudioView(const string&in kind, const string&in name, double x, double y, double w, double h, const string&in source)` | Add a built-in audio monitor view (oscilloscope, waveform, spectrum, spectrogram, loudness, vu, stereometer) bound to a named audio source. |
| method | `component` | `Component@ Panel::component(const string&in name) const` | Get a component by name. |
| method | `componentAt` | `Component@ Panel::componentAt(int index) const` | Get a component by name. |
| method | `get_componentCount` | `int Panel::get_componentCount() const` | Number of active components. |
| method | `removeComponent` | `bool Panel::removeComponent(const string&in name)` | Remove a component by name (callbacks/handles stay safe). |
| method | `addMacro` | `Macro@ Panel::addMacro(const string&in name, double value = 0.5)` | Create a panel macro (virtual control) that can drive multiple parameters. |
| method | `macro` | `Macro@ Panel::macro(const string&in name) const` | Get a macro by name. |
| method | `macroAt` | `Macro@ Panel::macroAt(int index) const` | Get a macro by name. |
| method | `get_macroCount` | `int Panel::get_macroCount() const` | Number of macros. |

### Component

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Component` | `class Component` | High-level or custom component owned by a Panel. |
| method | `get_id` | `int Component::get_id() const` | Unique component id. |
| method | `get_name` | `string Component::get_name() const` | Unique component name used by Subpatch.getMacro/setMacro and persistence. |
| method | `set_name` | `void Component::set_name(const string&in name)` | Unique component name used by Subpatch.getMacro/setMacro and persistence. |
| method | `get_kind` | `string Component::get_kind() const` | Component kind: knob, slider, button, toggle, label, led, meter, display, custom, image, filmstrip, oscilloscope, waveform, spectrum, spectrogram, loudness, vu, stereometer. |
| method | `get_label` | `string Component::get_label() const` | Visible label text. |
| method | `set_label` | `void Component::set_label(const string&in label)` | Visible label text. |
| method | `get_view` | `string Component::get_view() const` | View/page this component belongs to (empty when the panel has no views). |
| method | `set_view` | `void Component::set_view(const string&in name)` | View/page this component belongs to (empty when the panel has no views). |
| method | `get_viewTarget` | `string Component::get_viewTarget() const` | Optional view name to switch to when this component is clicked (button/toggle). |
| method | `set_viewTarget` | `void Component::set_viewTarget(const string&in name)` | Optional view name to switch to when this component is clicked (button/toggle). |
| method | `get_x` | `double Component::get_x() const` | X position in panel coordinates. |
| method | `set_x` | `void Component::set_x(double x)` | Set X position. |
| method | `get_y` | `double Component::get_y() const` | Y position in panel coordinates. |
| method | `set_y` | `void Component::set_y(double y)` | Set Y position. |
| method | `get_width` | `double Component::get_width() const` | Component width. |
| method | `set_width` | `void Component::set_width(double w)` | Set component width. |
| method | `get_height` | `double Component::get_height() const` | Component height. |
| method | `set_height` | `void Component::set_height(double h)` | Set component height. |
| method | `get_value` | `double Component::get_value() const` | Normalized 0..1 value of the component. Setting it updates bindings and macros. |
| method | `set_value` | `void Component::set_value(double value)` | Normalized 0..1 value of the component. Setting it updates bindings and macros. |
| method | `get_visible` | `bool Component::get_visible() const` | Visibility flag. |
| method | `set_visible` | `void Component::set_visible(bool v)` | Show/hide component. |
| method | `get_enabled` | `bool Component::get_enabled() const` | Interaction enabled flag. |
| method | `set_enabled` | `void Component::set_enabled(bool v)` | Enable/disable interaction. |
| method | `get_color` | `string Component::get_color() const` | Accent color override. |
| method | `set_color` | `void Component::set_color(const string&in color)` | Set accent color override. |
| method | `get_background` | `string Component::get_background() const` | Background color override. |
| method | `set_background` | `void Component::set_background(const string&in color)` | Set background color override. |
| method | `get_onDraw` | `string Component::get_onDraw() const` | Draw callback name: void fn(Panel@ p, Canvas@ c, Component@ w). |
| method | `set_onDraw` | `void Component::set_onDraw(const string&in name)` | Draw callback name: void fn(Panel@ p, Canvas@ c, Component@ w). |
| method | `get_onMouse` | `string Component::get_onMouse() const` | Mouse callback name: bool fn(Panel@ p, Component@ w, MouseEvent@ e). Return true or set e.consumed. |
| method | `set_onMouse` | `void Component::set_onMouse(const string&in name)` | Mouse callback name: bool fn(Panel@ p, Component@ w, MouseEvent@ e). Return true or set e.consumed. |
| method | `get_onKey` | `string Component::get_onKey() const` | Key callback name: bool fn(Panel@ p, Component@ w, KeyEvent@ e). |
| method | `set_onKey` | `void Component::set_onKey(const string&in name)` | Key callback name: bool fn(Panel@ p, Component@ w, KeyEvent@ e). |
| method | `get_onText` | `string Component::get_onText() const` | Text callback name: bool fn(Panel@ p, Component@ w, TextEvent@ e). |
| method | `set_onText` | `void Component::set_onText(const string&in name)` | Text callback name: bool fn(Panel@ p, Component@ w, TextEvent@ e). |
| method | `get_onWheel` | `string Component::get_onWheel() const` | Wheel callback name: bool fn(Panel@ p, Component@ w, MouseEvent@ e). |
| method | `set_onWheel` | `void Component::set_onWheel(const string&in name)` | Wheel callback name: bool fn(Panel@ p, Component@ w, MouseEvent@ e). |
| method | `get_onClick` | `string Component::get_onClick() const` | Click callback name: void fn(Panel@ p, Component@ w) or (Panel@ p, Component@ w, double value). |
| method | `set_onClick` | `void Component::set_onClick(const string&in name)` | Click callback name: void fn(Panel@ p, Component@ w) or (Panel@ p, Component@ w, double value). |
| method | `get_onChange` | `string Component::get_onChange() const` | Value change callback name: void fn(Panel@ p, Component@ w, double value). |
| method | `set_onChange` | `void Component::set_onChange(const string&in name)` | Value change callback name: void fn(Panel@ p, Component@ w, double value). |
| method | `get_hovered` | `bool Component::get_hovered() const` | True while mouse hovers the component. |
| method | `get_pressed` | `bool Component::get_pressed() const` | True while the component is pressed. |
| method | `get_dragging` | `bool Component::get_dragging() const` | True while dragging the component. |
| method | `get_macro` | `string Component::get_macro() const` | Name of the macro bound to this component, or empty. |
| method | `get_asset` | `string Component::get_asset() const` | Asset id used by image/filmstrip components. |
| method | `set_asset` | `void Component::set_asset(const string&in id)` | Asset id used by image/filmstrip components. |
| method | `get_frames` | `int Component::get_frames() const` | Number of frames used by a filmstrip component. |
| method | `set_frames` | `void Component::set_frames(int frames)` | Number of frames used by a filmstrip component. |
| method | `get_columns` | `int Component::get_columns() const` | Filmstrip grid columns. |
| method | `set_columns` | `void Component::set_columns(int columns)` | Filmstrip grid columns. |
| method | `get_rows` | `int Component::get_rows() const` | Filmstrip grid rows. |
| method | `set_rows` | `void Component::set_rows(int rows)` | Filmstrip grid rows. |
| method | `get_behavior` | `string Component::get_behavior() const` | Filmstrip interaction behavior: static, knob, slider, toggle, button. |
| method | `set_behavior` | `void Component::set_behavior(const string&in behavior)` | Filmstrip interaction behavior: static, knob, slider, toggle, button. |
| method | `get_fit` | `string Component::get_fit() const` | Image fit mode: stretch, contain, cover. |
| method | `set_fit` | `void Component::set_fit(const string&in fit)` | Image fit mode: stretch, contain, cover. |
| method | `get_opacity` | `double Component::get_opacity() const` | Image/filmstrip opacity 0..1. |
| method | `set_opacity` | `void Component::set_opacity(double opacity)` | Image/filmstrip opacity 0..1. |
| method | `get_invert` | `bool Component::get_invert() const` | Reverse filmstrip frame order when true. |
| method | `set_invert` | `void Component::set_invert(bool invert)` | Reverse filmstrip frame order when true. |
| method | `bind` | `void Component::bind(const Module&in m, const string&in param, double min = 0.0, double max = 1.0)` | Bind this component to a module parameter. moduleQuery matches name/slug/plugin:slug or id; min/max are scaled parameter range. |
| method | `bind` | `void Component::bind(const string&in moduleQuery, const string&in param, double min = 0.0, double max = 1.0)` | Bind this component to a module parameter. moduleQuery matches name/slug/plugin:slug or id; min/max are scaled parameter range. |
| method | `bindId` | `void Component::bindId(int64 moduleId, const string&in param, double min = 0.0, double max = 1.0)` | Bind this component to a module id parameter. |
| method | `bindParam` | `void Component::bindParam(const string&in param, double min = 0.0, double max = 1.0)` | Bind this component to the first module in the group exposing the parameter. |
| method | `bindMacro` | `void Component::bindMacro(Macro@ m)` | Bind this component's value to a panel macro. |
| method | `clearBindings` | `void Component::clearBindings()` | Remove direct bindings and macro binding. |
| method | `get_bindingCount` | `int Component::get_bindingCount() const` | Number of direct parameter bindings. |
| method | `get_audioSource` | `string Component::get_audioSource() const` | Audio source name used by audio monitor components. |
| method | `set_audioSource` | `void Component::set_audioSource(const string&in v)` | Bind an audio monitor component to a named audio source. |
| method | `get_fftSize` | `int Component::get_fftSize() const` | Spectrum/spectrogram FFT size. |
| method | `set_fftSize` | `void Component::set_fftSize(int v)` | Set spectrum/spectrogram FFT size (1024..16384). |
| method | `get_scale` | `string Component::get_scale() const` | Spectrum/spectrogram frequency scale (log, linear, mel). |
| method | `set_scale` | `void Component::set_scale(const string&in v)` | Set spectrum/spectrogram frequency scale. |
| method | `get_smoothing` | `double Component::get_smoothing() const` | Spectrum smoothing 0..0.95. |
| method | `set_smoothing` | `void Component::set_smoothing(double v)` | Set spectrum/spectrogram smoothing. |
| method | `get_displayMode` | `string Component::get_displayMode() const` | Display mode (both, bars, line, integrated, momentary, short-term, rms-fast, rms-slow, all). |
| method | `set_displayMode` | `void Component::set_displayMode(const string&in v)` | Set audio component display mode. |
| method | `get_trigger` | `string Component::get_trigger() const` | Oscilloscope trigger mode (free, zero-crossing, pitch-follow). |
| method | `set_trigger` | `void Component::set_trigger(const string&in v)` | Set oscilloscope trigger mode. |
| method | `get_cycles` | `int Component::get_cycles() const` | Number of cycles shown by the oscilloscope (1..8). |
| method | `set_cycles` | `void Component::set_cycles(int v)` | Set oscilloscope cycle count. |
| method | `get_colorMode` | `string Component::get_colorMode() const` | Stereometer/waveform color mode (static, rgb, multiband). |
| method | `set_colorMode` | `void Component::set_colorMode(const string&in v)` | Set stereo/waveform color mode. |
| method | `get_orientation` | `string Component::get_orientation() const` | Spectrogram orientation (horizontal, vertical). |
| method | `set_orientation` | `void Component::set_orientation(const string&in v)` | Set spectrogram orientation. |
| method | `get_tilt` | `double Component::get_tilt() const` | Spectrogram/spectrum spectral tilt in dB per octave. |
| method | `set_tilt` | `void Component::set_tilt(double v)` | Set spectral tilt. |
| method | `get_historyColumns` | `int Component::get_historyColumns() const` | Spectrogram history columns (16..256). |
| method | `set_historyColumns` | `void Component::set_historyColumns(int v)` | Set spectrogram history columns. |
| method | `get_calDb` | `double Component::get_calDb() const` | VU calibration offset in dB. |
| method | `set_calDb` | `void Component::set_calDb(double v)` | Set VU calibration offset. |
| method | `get_overlay` | `string Component::get_overlay() const` | Spectrum overlay (none, peak, note, freq, dbhznote). |
| method | `set_overlay` | `void Component::set_overlay(const string&in v)` | Set spectrum overlay. |
| method | `get_peakHistory` | `bool Component::get_peakHistory() const` | Show peak history on waveform components. |
| method | `set_peakHistory` | `void Component::set_peakHistory(bool v)` | Toggle waveform peak history. |
| method | `get_waveformLoop` | `bool Component::get_waveformLoop() const` | Waveform scrolling loop toggle. |
| method | `set_waveformLoop` | `void Component::set_waveformLoop(bool v)` | Toggle waveform scrolling loop. |
| method | `get_waveformSpeed` | `double Component::get_waveformSpeed() const` | Waveform scroll speed multiplier. |
| method | `set_waveformSpeed` | `void Component::set_waveformSpeed(double v)` | Set waveform scroll speed. |

### Macro

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Macro` | `class Macro` | Panel macro (virtual 0..1 control with bindings to multiple parameters). |
| method | `get_name` | `string Macro::get_name() const` | Macro name. |
| method | `get_value` | `double Macro::get_value() const` | Macro value 0..1; changing it drives all bound parameters. |
| method | `set_value` | `void Macro::set_value(double value)` | Macro value 0..1; changing it drives all bound parameters. |
| method | `get_pressed` | `bool Macro::get_pressed() const` | Pressed state flag. |
| method | `get_onChange` | `string Macro::get_onChange() const` | onChange callback name. |
| method | `set_onChange` | `void Macro::set_onChange(const string&in name)` | Set onChange callback: void fn(Panel@ p, double value). |
| method | `bind` | `void Macro::bind(const Module&in m, const string&in param, double min = 0.0, double max = 1.0)` | Bind this macro to a module parameter (multiple bindings allowed). |
| method | `bind` | `void Macro::bind(const string&in moduleQuery, const string&in param, double min = 0.0, double max = 1.0)` | Bind this macro to a module parameter (multiple bindings allowed). |
| method | `bindId` | `void Macro::bindId(int64 moduleId, const string&in param, double min = 0.0, double max = 1.0)` | Bind this macro to a module parameter (multiple bindings allowed). |
| method | `bindParam` | `void Macro::bindParam(const string&in param, double min = 0.0, double max = 1.0)` | Bind this macro to the first module in the group/patch exposing the parameter. |
| method | `clearBindings` | `void Macro::clearBindings()` | Remove all parameter bindings. |
| method | `get_bindingCount` | `int Macro::get_bindingCount() const` | Number of parameter bindings. |

### CanvasImage

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `CanvasImage` | `class CanvasImage` | Offscreen NanoVG image cache owned by a panel. Its draw callback renders into a hardware framebuffer only when dirty, then Canvas.drawImage() blits the cached texture. |
| method | `get_name` | `string CanvasImage::get_name() const` | Unique image name. |
| method | `get_width` | `double CanvasImage::get_width() const` | Image width in logical pixels. |
| method | `get_height` | `double CanvasImage::get_height() const` | Image height in logical pixels. |
| method | `get_onDraw` | `string CanvasImage::get_onDraw() const` | Draw callback name: void fn(Panel@ p, Canvas@ c) or void fn(Canvas@ c); changing it invalidates the cache. |
| method | `set_onDraw` | `void CanvasImage::set_onDraw(const string&in name)` | Draw callback name: void fn(Panel@ p, Canvas@ c) or void fn(Canvas@ c); changing it invalidates the cache. |
| method | `get_dirty` | `bool CanvasImage::get_dirty() const` | True when the image must be re-rendered on the next draw. Set true to invalidate; set false to cancel. |
| method | `set_dirty` | `void CanvasImage::set_dirty(bool dirty)` | True when the image must be re-rendered on the next draw. Set true to invalidate; set false to cancel. |
| method | `get_valid` | `bool CanvasImage::get_valid() const` | True when a rendered framebuffer/texture is available. |
| method | `get_renderCount` | `int CanvasImage::get_renderCount() const` | Number of times the draw callback has been rendered into the framebuffer. |
| method | `get_blitCount` | `int CanvasImage::get_blitCount() const` | Number of times the cached texture has been blitted via drawImage/drawImageRegion. |
| method | `get_lastRenderMs` | `double CanvasImage::get_lastRenderMs() const` | Duration in milliseconds of the last offscreen framebuffer render. |
| method | `invalidate` | `void CanvasImage::invalidate()` | Mark the cached image dirty so its callback redraws on the next draw. |
| method | `resize` | `void CanvasImage::resize(double width, double height)` | Resize the logical dimensions (validated against image/panel limits), invalidate and recreate the framebuffer on next draw. |

### Path

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Path` | `class Path` | Reusable NanoVG path geometry built by script and submitted in one fill/stroke call; no GL resources. |
| method | `reset` | `void Path::reset()` | Remove all commands and reuse the Path. |
| method | `get_commandCount` | `int Path::get_commandCount() const` | Number of path commands currently stored. |
| method | `get_empty` | `bool Path::get_empty() const` | True when the path has no commands. |
| method | `moveTo` | `void Path::moveTo(double x, double y)` | Start a new subpath at x,y. |
| method | `lineTo` | `void Path::lineTo(double x, double y)` | Add a line segment to x,y. |
| method | `quadTo` | `void Path::quadTo(double cx, double cy, double x, double y)` | Add a quadratic Bezier segment with control cx,cy ending at x,y. |
| method | `cubicTo` | `void Path::cubicTo(double c1x, double c1y, double c2x, double c2y, double x, double y)` | Add a cubic Bezier segment with controls c1,c2 ending at x,y. |
| method | `arc` | `void Path::arc(double cx, double cy, double r, double a0, double a1, int dir = 1)` | Add an arc around cx,cy from angle a0 to a1 (dir >= 0 clockwise). |
| method | `closePath` | `void Path::closePath()` | Close the current subpath. |
| method | `line` | `void Path::line(double x1, double y1, double x2, double y2)` | Append a standalone line segment (MoveTo + LineTo). |
| method | `rect` | `void Path::rect(double x, double y, double w, double h)` | Append a rectangle subpath. |
| method | `roundRect` | `void Path::roundRect(double x, double y, double w, double h, double r)` | Append a rounded rectangle subpath (radius >= 0). |
| method | `circle` | `void Path::circle(double cx, double cy, double r)` | Append a bounded-polygon circle subpath (cheap tessellation). |
| method | `addPolyline` | `void Path::addPolyline(double[]@ points, bool closed = false)` | Batch-append a polyline from a flat array of x,y doubles (one call, optional close). |
| method | `addLines` | `void Path::addLines(double[]@ points)` | Batch-append disjoint lines from a flat array of x1,y1,x2,y2 doubles (one call). |

### Canvas

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `Canvas` | `class Canvas` | Low-level NanoVG drawing context passed to draw callbacks. |
| method | `get_width` | `double Canvas::get_width() const` | Canvas width in local coordinates. |
| method | `get_height` | `double Canvas::get_height() const` | Canvas height in local coordinates. |
| method | `get_imageName` | `string Canvas::get_imageName() const` | Name of the CanvasImage whose draw callback is currently running (empty outside image callbacks). |
| method | `drawImage` | `void Canvas::drawImage(CanvasImage@ image, double x, double y, double w = -1.0, double h = -1.0, double alpha = 1.0, const string&in fit = "stretch")` | Draw a cached CanvasImage (handle or name) at x,y with optional size, alpha and fit (stretch/contain/cover); renders its callback first when dirty. |
| method | `drawImage` | `void Canvas::drawImage(const string&in name, double x, double y, double w = -1.0, double h = -1.0, double alpha = 1.0, const string&in fit = "stretch")` | Draw a cached CanvasImage (handle or name) at x,y with optional size, alpha and fit (stretch/contain/cover); renders its callback first when dirty. |
| method | `drawImageRegion` | `void Canvas::drawImageRegion(CanvasImage@ image, double sx, double sy, double sw, double sh, double x, double y, double w, double h, double alpha = 1.0)` | Draw a source sub-rectangle of a cached CanvasImage into a target rectangle (alpha 0..1); enables sprite atlases/tiled caches. |
| method | `fillPath` | `void Canvas::fillPath(Path@ path, const string&in color = "")` | Replay a Path once into NanoVG and fill it (optional color overrides current fill paint). |
| method | `strokePath` | `void Canvas::strokePath(Path@ path, const string&in color = "", double width = 0.0)` | Replay a Path once into NanoVG and stroke it (optional color/width override current stroke paint). |
| method | `drawPath` | `void Canvas::drawPath(Path@ path, const string&in fillColor = "", const string&in strokeColor = "", double width = 0.0)` | Replay a Path into NanoVG for fill and again for stroke in one script call (optional colors/width override current paints). |
| method | `save` | `void Canvas::save()` | Push NanoVG state (max 16 nested saves per callback). |
| method | `restore` | `void Canvas::restore()` | Pop NanoVG state. |
| method | `translate` | `void Canvas::translate(double x, double y)` | Translate subsequent drawing. |
| method | `rotate` | `void Canvas::rotate(double radians)` | Rotate subsequent drawing (radians). |
| method | `scale` | `void Canvas::scale(double sx, double sy)` | Scale subsequent drawing. |
| method | `alpha` | `void Canvas::alpha(double a)` | Set global alpha 0..1. |
| method | `clipRect` | `void Canvas::clipRect(double x, double y, double w, double h)` | Clip subsequent drawing to a rectangle (use save/restore). |
| method | `setFill` | `void Canvas::setFill(const string&in color)` | Set solid fill color. |
| method | `setStroke` | `void Canvas::setStroke(const string&in color)` | Set solid stroke color. |
| method | `setStrokeWidth` | `void Canvas::setStrokeWidth(double width)` | Set stroke width. |
| method | `setLineCap` | `void Canvas::setLineCap(int cap)` | Set line cap (NVG_BUTT/ROUND/SQUARE). |
| method | `setLineJoin` | `void Canvas::setLineJoin(int join)` | Set line join (NVG_MITER/ROUND/BEVEL). |
| method | `setFillLinear` | `void Canvas::setFillLinear(double x0, double y0, double x1, double y1, const string&in color0, const string&in color1)` | Set a linear gradient fill. |
| method | `setStrokeLinear` | `void Canvas::setStrokeLinear(double x0, double y0, double x1, double y1, const string&in color0, const string&in color1)` | Set linear gradient stroke. |
| method | `setFillRadial` | `void Canvas::setFillRadial(double cx, double cy, double r0, double r1, const string&in color0, const string&in color1)` | Set a radial gradient fill. |
| method | `setStrokeRadial` | `void Canvas::setStrokeRadial(double cx, double cy, double r0, double r1, const string&in color0, const string&in color1)` | Set radial gradient stroke. |
| method | `fillRect` | `void Canvas::fillRect(double x, double y, double w, double h, const string&in color = "")` | Fill a rectangle using the current fill paint or an optional color. |
| method | `strokeRect` | `void Canvas::strokeRect(double x, double y, double w, double h, const string&in color = "", double width = 0.0)` | Stroke a rectangle. |
| method | `fillRoundRect` | `void Canvas::fillRoundRect(double x, double y, double w, double h, double r, const string&in color = "")` | Fill a rounded rectangle. |
| method | `strokeRoundRect` | `void Canvas::strokeRoundRect(double x, double y, double w, double h, double r, const string&in color = "", double width = 0.0)` | Stroke a rounded rectangle. |
| method | `fillCircle` | `void Canvas::fillCircle(double cx, double cy, double r, const string&in color = "")` | Fill a circle. |
| method | `strokeCircle` | `void Canvas::strokeCircle(double cx, double cy, double r, const string&in color = "", double width = 0.0)` | Stroke a circle. |
| method | `line` | `void Canvas::line(double x1, double y1, double x2, double y2, const string&in color = "", double width = 0.0)` | Draw a line segment. |
| method | `beginPath` | `void Canvas::beginPath()` | Begin a custom vector path (moveTo/lineTo/quadTo/cubicTo/arc/fill/stroke). |
| method | `moveTo` | `void Canvas::moveTo(double x, double y)` | Start path subpath at x,y. |
| method | `lineTo` | `void Canvas::lineTo(double x, double y)` | Draw a line segment. |
| method | `quadTo` | `void Canvas::quadTo(double cx, double cy, double x, double y)` | Quadratic Bezier to x,y with control cx,cy. |
| method | `cubicTo` | `void Canvas::cubicTo(double c1x, double c1y, double c2x, double c2y, double x, double y)` | Cubic Bezier to x,y. |
| method | `arc` | `void Canvas::arc(double cx, double cy, double r, double a0, double a1, int dir = 1)` | Arc around cx,cy from angle a0 to a1; dir >= 0 clockwise. |
| method | `closePath` | `void Canvas::closePath()` | Close current path. |
| method | `fill` | `void Canvas::fill(const string&in color = "")` | Fill current path with current/optional color. |
| method | `stroke` | `void Canvas::stroke(const string&in color = "", double width = 0.0)` | Stroke current path with current/optional color and width. |
| method | `setTextAlign` | `void Canvas::setTextAlign(int horizontal, int vertical)` | Set horizontal (0 left,1 center,2 right) and vertical (0 top,1 middle,2 bottom) alignment. |
| method | `setFontWeight` | `void Canvas::setFontWeight(int weight)` | Set font weight (>=600 uses semibold). |
| method | `text` | `void Canvas::text(const string&in text, double x, double y, double size = 10.0, const string&in color = "", int align = -1)` | Draw text. align: 0 left, 1 center, 2 right (default uses setTextAlign). |
| method | `textSpaced` | `void Canvas::textSpaced(const string&in text, double x, double y, double size, double spacing, const string&in color = "", int align = -1)` | Draw text with letter spacing in one NanoVG text call (align 0/1/2 overrides horizontal and centers vertically). |
| method | `textWidth` | `double Canvas::textWidth(const string&in text, double size = 10.0)` | Draw text. align: 0 left, 1 center, 2 right (default uses setTextAlign). |
| method | `textWidthSpaced` | `double Canvas::textWidthSpaced(const string&in text, double size, double spacing)` | Measure text width including letter spacing (cached). |
| method | `textHeight` | `double Canvas::textHeight(double size = 10.0)` | Draw text. align: 0 left, 1 center, 2 right (default uses setTextAlign). |
| method | `icon` | `void Canvas::icon(const string&in name, double x, double y, double size, const string&in color = "")` | Draw a bundled Lucide icon by name. |
| method | `reset` | `void Canvas::reset()` | Restore outstanding saves and reset paint/state. |

### MouseEvent

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `MouseEvent` | `class MouseEvent` | Mouse event passed to panel/component callbacks. |
| method | `get_x` | `double MouseEvent::get_x() const` | Local X coordinate (component-local inside component callbacks). |
| method | `get_y` | `double MouseEvent::get_y() const` | Local Y coordinate. |
| method | `get_panelX` | `double MouseEvent::get_panelX() const` | Panel-local X coordinate. |
| method | `get_panelY` | `double MouseEvent::get_panelY() const` | Panel-local Y coordinate. |
| method | `get_dx` | `double MouseEvent::get_dx() const` | Drag/move delta X since previous event. |
| method | `get_dy` | `double MouseEvent::get_dy() const` | Drag/move delta Y since previous event. |
| method | `get_scrollX` | `double MouseEvent::get_scrollX() const` | Horizontal wheel delta. |
| method | `get_scrollY` | `double MouseEvent::get_scrollY() const` | Vertical wheel delta. |
| method | `get_button` | `int MouseEvent::get_button() const` | GLFW mouse button (0 left, 1 right, 2 middle). |
| method | `get_action` | `int MouseEvent::get_action() const` | GLFW action (1 press, 0 release, 3 held/move). |
| method | `get_mods` | `int MouseEvent::get_mods() const` | Modifier bitmask (use hasShift/hasCtrl/hasAlt). |
| method | `get_press` | `bool MouseEvent::get_press() const` | True on press. |
| method | `get_release` | `bool MouseEvent::get_release() const` | True on release. |
| method | `get_move` | `bool MouseEvent::get_move() const` | True on move/hover. |
| method | `get_dragging` | `bool MouseEvent::get_dragging() const` | True while a mouse button is held during a move. |
| method | `get_wheel` | `bool MouseEvent::get_wheel() const` | True for wheel events. |
| method | `get_doubleClick` | `bool MouseEvent::get_doubleClick() const` | True on double-click press. |
| method | `get_consumed` | `bool MouseEvent::get_consumed() const` | True if event was consumed. |
| method | `set_consumed` | `void MouseEvent::set_consumed(bool consumed)` | Set true to consume the event and stop fallback handling. |

### KeyEvent

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `KeyEvent` | `class KeyEvent` | Keyboard event passed to panel/component key callbacks. |
| method | `get_key` | `int KeyEvent::get_key() const` | GLFW key code (use keyCode("space") etc). |
| method | `get_scancode` | `int KeyEvent::get_scancode() const` | Platform scancode. |
| method | `get_action` | `int KeyEvent::get_action() const` | GLFW action (press/release/repeat/held). |
| method | `get_mods` | `int KeyEvent::get_mods() const` | Modifier bitmask. |
| method | `get_keyName` | `string KeyEvent::get_keyName() const` | Printable key name or empty. |
| method | `get_press` | `bool KeyEvent::get_press() const` | True on key press. |
| method | `get_release` | `bool KeyEvent::get_release() const` | True on key release. |
| method | `get_repeat` | `bool KeyEvent::get_repeat() const` | True on key repeat. |
| method | `get_held` | `bool KeyEvent::get_held() const` | True for RACK_HELD frames while key is held. |
| method | `get_consumed` | `bool KeyEvent::get_consumed() const` | True if event was consumed. |
| method | `set_consumed` | `void KeyEvent::set_consumed(bool consumed)` | Set true to consume the event. |

### TextEvent

| Kind | Name | Signature | Description |
| --- | --- | --- | --- |
| type | `TextEvent` | `class TextEvent` | Unicode text input event passed to text callbacks. |
| method | `get_codepoint` | `uint TextEvent::get_codepoint() const` | Unicode code point. |
| method | `get_text` | `string TextEvent::get_text() const` | UTF-8 encoded text string. |
| method | `get_consumed` | `bool TextEvent::get_consumed() const` | True if event was consumed. |
| method | `set_consumed` | `void TextEvent::set_consumed(bool consumed)` | Set true to consume the event. |

## Notes

- `Port.connect()` replaces existing cables on the destination input; `Rack.connect()` is the explicit form.
- Parameter bindings on custom panels use the parameter's **scaled 0..1** range; `min`/`max` restrict a sub-range.
- `Subpatch.setPanel("name.as")` resolves user scripts first, then bundled examples. `Subpatch.setPanelSource(name, source)` embeds source in the patch.
- Panel scripts execute unprivileged on the UI thread; `p.hp` is mandatory and validated at build for group panels.
- Root patch presentation panels use the same `buildPanel(Panel@ p)` with `p.isPresentation == true`; `p.width`/`p.height` are the live full-surface dimensions, `p.hp` is ignored, and the panel rebuilds on resize. See `presentation.md`.
- Offscreen panel caches use `p.createImage(name, w, h, callback)` and `c.drawImage(image, x, y, w, h, alpha, fit)` (see `custom-panels.md`): max 64 images per panel, 4096 px per side, 4 Mpx logical per image and 6 Mpx logical per panel; device scale follows the UI pixel ratio (max 3×) with physical size capped at 8 Mpx per image. Image callbacks run lazily only when dirty (12 ms timeout), cannot start nested dirty renders, and framebuffers are released on panel reload/destroy and window context destruction. Timeouts/3 errors disable all panel callbacks until reload.
- Reusable `Path` objects (`Path()`, `path.addPolyline/addLines(...)`, `c.fillPath/strokePath/drawPath`) batch path geometry and submit it to NanoVG in one call: max 32768 commands per Path, 4096 live Path objects and 1M reserved command slots total; callbacks/draw shape limits apply.
- `rack.audio` exposes real-time audio analysis snapshots; `AudioSource` is a value handle, `AudioSnapshot` is a refcounted handle. See `audio-analysis.md`.
- Colors are `#RGB`, `#RRGGBB`, `#RRGGBBAA`, basic names, or `transparent`; `rgba(r,g,b,a)` and `themeColor(name)` help build them.
- UI navigation and screenshots: `rack.get_interface()` / `rack.currentInterface`, `rack.interfaces()`, `rack.navigate(id|"next"|"prev"[, tab, view, page, subpatchId, designerTarget])`, `rack.setInterface(target)`, `rack.nextInterface()`/`rack.prevInterface()` and `rack.screenshot([path])`; screenshots capture only the Rack window as PNG and are refused inside panel callbacks; saving to `path` requires a privileged run. Navigating to `designer` on a script-authored panel falls back to the Script editor.
- Views and presentation lifecycle: `rack.getPresentationView()` / `presentationViews()`, `rack.getPanelView(id)` / `panelViews(id)`, `rack.setPresentationView(name)` / `setPanelView(id, name)`, `rack.getPresentationOpenOnLoad()` / `setPresentationOpenOnLoad(bool)`, `rack.reloadPanels()` / `reloadPresentation()`, `rack.get_focusSubpatchId()`; group panels also expose `Subpatch.get_panelView()` / `panelViews()` / `setPanelView(name)`. Panel `buildPanel` can call `p.renameView(old, new)`, `p.removeView(name)`, `p.moveView(name, index)` and `p.duplicateView(name, newName)`; WYSIWYG operations are available through `rack.createPanelDesign(...)` and `rack.designOp(presentation, subpatchId, op, argsJson)`.
- Tools and scripting repository: user Tools live in `<Rack user dir>/tools` (legacy `scripts` migrated automatically), bundled examples in `res/tools/examples`, metadata in `.script-meta.json`. `scripts.list()`/`examples()` return `ScriptInfo` handles with description/tags/favorite/patch/sync fields; `scripts.duplicate`, `writeNew`, `importTool`, `metadataJson`, `setMetadata`, `setFavorite`, `recent`, `favorites`, `syncAttached` and `saveAttachedAsTool` manage them (writes require privileged runs). Running/activating tools from outside a script transaction uses the Tools manager, the View → Command Palette command launcher (`Ctrl/Cmd+Shift+P`), `:run <name>`, or MCP `rack_run_tool`/`rack_use_tool`.

