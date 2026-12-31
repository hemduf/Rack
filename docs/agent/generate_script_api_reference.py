#!/usr/bin/env python3
"""Generate docs/agent/scripting-api.md from the live AngelScript manifest.

The manifest JSON is captured from the `rack://api` MCP resource (or
Document::apiManifest()). This script adds human-readable descriptions for
every category and writes a complete grouped reference for agents.
"""
from pathlib import Path
import json
import sys

ROOT = Path(__file__).resolve().parent
MANIFEST = ROOT / "scripting-api.json"
OUT = ROOT / "scripting-api.md"

SUPPLEMENT = {
    "Global": {
        "print": "Print a value to the console output.",
        "println": "Print a value followed by a newline.",
        "warn": "Write a warning line to the console output.",
        "error": "Write an error line to the console output.",
        "assert": "Abort the script with an exception if the condition is false.",
        "help": "Show API help. help(\"query\") filters by name, signature or description.",
        "rgba": "Build a #RRGGBBAA color string from 0..255 channels.",
        "themeColor": "Return a current UI theme color as hex: bg, panel, panelAlt, header, controlBg, controlHover, border, borderStrong, separator, text, muted, accent, accentText, accentSoft, danger, grid.",
        "keyCode": "Map a key name (\"a\", \"space\", \"enter\", \"tab\", \"escape\", \"left\", \"f1\", ...) to a GLFW key code.",
        "hasShift": "True when event modifiers contain Shift.",
        "hasCtrl": "True when event modifiers contain Ctrl (Cmd on macOS).",
        "hasAlt": "True when event modifiers contain Alt/Option.",
        "rack": "Global document facade: models, modules, cables, subpatches, virtual ports, view and patches.",
        "scripts": "Global script library handle (user scripts, examples, attached scripts).",
        "state": "Persistent AngelScript dictionary shared across script runs in this Rack session.",
        "panel": "Currently building/drawing panel handle during panel callbacks (also passed explicitly).",
        "canvas": "Currently drawing canvas during panel draw callbacks (also passed explicitly).",
        "format": "Format a string with printf-style placeholders (AngelScript string add-on).",
        "formatInt": "Format an integer with options (AngelScript string add-on).",
        "formatUInt": "Format an unsigned integer with options (AngelScript string add-on).",
        "formatFloat": "Format a float/double with options and precision (AngelScript string add-on).",
        "parseInt": "Parse a signed integer from a string with base (AngelScript string add-on).",
        "parseUInt": "Parse an unsigned integer from a string with base (AngelScript string add-on).",
        "parseFloat": "Parse a floating point number from a string (AngelScript string add-on).",
        "join": "Join an array of strings with a separator (AngelScript string add-on).",
        "scan": "Scan a string with format specifiers and write the parsed values to out references (AngelScript string add-on).",
        "fpFromIEEE": "Reinterpret IEEE bit representation as a float or double.",
        "fpToIEEE": "Reinterpret a float or double as its IEEE bit representation.",
        "closeTo": "True when two floats or doubles are within epsilon of each other.",
        "cos": "Cosine of an angle in radians.",
        "sin": "Sine of an angle in radians.",
        "tan": "Tangent of an angle in radians.",
        "acos": "Arc cosine in radians.",
        "asin": "Arc sine in radians.",
        "atan": "Arc tangent in radians.",
        "atan2": "Arc tangent of y/x using the signs to pick the quadrant.",
        "cosh": "Hyperbolic cosine.",
        "sinh": "Hyperbolic sine.",
        "tanh": "Hyperbolic tangent.",
        "log": "Natural logarithm.",
        "log10": "Base-10 logarithm.",
        "pow": "Raise a value to a power.",
        "sqrt": "Square root.",
        "ceil": "Round up to the nearest integer.",
        "abs": "Absolute value.",
        "floor": "Round down to the nearest integer.",
        "fraction": "Fractional part of a float.",
    },
    "Rack": {
        "Rack": "Document facade exposed as the global `rack`.",
        "findModels": "Search installed models. Query supports words and filters plugin:, tag:, slug:, name:.",
        "models": "Return all installed models.",
        "addModule": "Create a module from a model query (e.g. \"Fundamental:VCO-1\" or \"Core:Notes\").",
        "addModuleAt": "Create a module at a Rack pixel position (Eurorack view).",
        "addModuleIn": "Create a module inside a subpatch id (0 = root).",
        "addModulePlugin": "Create a module from explicit plugin slug and model slug.",
        "modules": "Return all modules in the patch.",
        "findModules": "Search modules in the patch by model/plugin/name.",
        "module": "Get a module handle by numeric id.",
        "cables": "Return all complete cables.",
        "subpatches": "Return all subpatches/groups.",
        "subpatch": "Get a subpatch handle by numeric id (0 = root).",
        "group": "Group an array of module ids into a new subpatch with a name.",
        "groupSelection": "Group the current Rack selection into a new subpatch.",
        "select": "Replace selection with a module or array of module ids.",
        "selectAll": "Select all modules.",
        "deselectAll": "Clear module and subpatch selection.",
        "selected": "Return selected module ids.",
        "get_viewMode": "Return the current view mode: 0 Eurorack, 1 Nodal, 2 Split.",
        "set_viewMode": "Set view mode: 0 Eurorack, 1 Nodal, 2 Split.",
        "focusSubpatch": "Navigate into a subpatch (0 = root).",
        "focusRoot": "Return to the root subpatch.",
        "fitView": "Zoom/fit the current view to the patch.",
        "get_patchPath": "Current patch file path (empty if unsaved).",
        "get_dirty": "True if the patch has unsaved changes.",
        "get_moduleCount": "Number of modules in the patch.",
        "get_cableCount": "Number of complete cables.",
        "savePatch": "Save the current patch to its path or to the given path.",
        "connect": "Connect an output port to an input port and return the new cable.",
    },
    "ModelInfo": {
        "ModelInfo": "Value handle describing a module model.",
        "get_plugin": "Plugin slug.",
        "get_brand": "Plugin brand name.",
        "get_slug": "Model slug.",
        "get_name": "Model display name.",
        "get_fullName": "Full model name (plugin/brand + name).",
        "get_description": "Model description text.",
        "get_tags": "Comma-separated tag names.",
        "get_hidden": "True if the model is hidden.",
        "create": "Create an instance of this model.",
        "createAt": "Create an instance at a Rack pixel position.",
    },
    "Module": {
        "Module": "Value handle for a module instance (invalid handle has id -1).",
        "get_id": "Unique numeric module id.",
        "get_plugin": "Plugin slug of the module model.",
        "get_brand": "Brand of the module model.",
        "get_slug": "Model slug.",
        "get_name": "Model name.",
        "get_fullName": "Full model name.",
        "get_subpatchId": "Containing subpatch id (0 = root).",
        "get_subpatchName": "Containing subpatch name (empty at root).",
        "get_bypassed": "True if the module is bypassed.",
        "get_paramCount": "Number of parameters.",
        "get_inputCount": "Number of input ports.",
        "get_outputCount": "Number of output ports.",
        "get_x": "X position in the Eurorack view (Rack pixels).",
        "get_y": "Y position in the Eurorack view (Rack pixels).",
        "get_hasNodalPos": "True if a custom Nodal position is stored.",
        "get_nodalX": "X position in the Nodal view (pixels).",
        "get_nodalY": "Y position in the Nodal view (pixels).",
        "exists": "True if the module still exists.",
        "param": "Get a parameter handle by name/label or integer index.",
        "setParam": "Set a raw parameter value by name/label or index.",
        "getParam": "Get a raw parameter value by name/label or index.",
        "input": "Get an input port handle by name/label or index.",
        "output": "Get an output port handle by name/label or index.",
        "params": "Return all parameters.",
        "inputs": "Return all input ports.",
        "outputs": "Return all output ports.",
        "setBypassed": "Bypass or unbypass the module.",
        "setPos": "Move the module in the Eurorack view (Rack pixels).",
        "setNodalPos": "Move the module in the Nodal view (pixels).",
        "remove": "Remove the module and disconnect its cables.",
        "select": "Select this module.",
    },
    "Param": {
        "Param": "Value handle for one module parameter.",
        "get_moduleId": "Owning module id.",
        "get_id": "Parameter index within the module.",
        "get_name": "Parameter name.",
        "get_label": "Parameter label (may include display formatting).",
        "get_displayValue": "Formatted display value including unit.",
        "get_unit": "Parameter unit string.",
        "get_description": "Parameter description.",
        "get_value": "Raw parameter value.",
        "set_value": "Set raw value (clamped to parameter range).",
        "get_scaledValue": "Normalized value in 0..1.",
        "set_scaledValue": "Set normalized value in 0..1.",
        "get_min": "Minimum raw value.",
        "get_max": "Maximum raw value.",
        "get_default": "Default raw value.",
        "exists": "True if the parameter still exists.",
        "reset": "Reset parameter to its default value.",
    },
    "Port": {
        "Port": "Value handle for one module port.",
        "get_moduleId": "Owning module id.",
        "get_id": "Port index on the module.",
        "get_isInput": "True for an input port.",
        "get_isOutput": "True for an output port.",
        "get_name": "Short port name.",
        "get_fullName": "Full port name.",
        "get_connected": "True if any cable is connected.",
        "get_voltage": "Current voltage on the port (audio thread snapshot).",
        "get_channels": "Channel count (0/1 = mono, >1 = poly).",
        "connect": "Connect this output port to an input port (replaces existing input cable).",
        "disconnect": "Disconnect all cables from this port.",
        "cables": "Return cables attached to this port.",
    },
    "Cable": {
        "Cable": "Value handle for a cable.",
        "get_id": "Cable id.",
        "get_outputModuleId": "Output module id.",
        "get_inputModuleId": "Input module id.",
        "get_outputId": "Output port index.",
        "get_inputId": "Input port index.",
        "get_color": "Cable color as hex string.",
        "get_outputModule": "Output module handle.",
        "get_inputModule": "Input module handle.",
        "get_outputPort": "Output port handle.",
        "get_inputPort": "Input port handle.",
        "remove": "Remove the cable.",
    },
    "Subpatch": {
        "Subpatch": "Value handle for a subpatch/group.",
        "get_id": "Subpatch id (0 = root).",
        "get_name": "Subpatch name.",
        "get_parent": "Parent subpatch id (0 = root).",
        "get_color": "Subpatch color as #RRGGBB.",
        "get_collapsed": "True if collapsed to its proxy panel.",
        "get_moduleCount": "Direct child module count.",
        "get_childCount": "Direct child subpatch count.",
        "get_hasPanel": "True if a custom panel script is attached.",
        "get_panelHp": "Panel width in HP.",
        "get_panelName": "Custom panel script display name.",
        "get_panelError": "Last panel build/runtime error, if any.",
        "setPanel": "Attach a custom panel from a user or example script name.",
        "setPanelSource": "Attach a custom panel from inline AngelScript source.",
        "clearPanel": "Remove the custom panel.",
        "setPanelHp": "Set stored panel width in HP (script p.hp wins at build).",
        "setMacro": "Set a panel macro/component value 0..1 by name.",
        "getMacro": "Get a panel macro/component value by name.",
        "rename": "Rename the subpatch.",
        "setColor": "Set subpatch color from a #RRGGBB string.",
        "setCollapsed": "Collapse or expand the subpatch.",
        "focus": "Navigate into the subpatch.",
        "ungroup": "Ungroup the subpatch into its parent.",
        "modules": "Direct child modules.",
        "children": "Direct child subpatches.",
        "virtualPorts": "Virtual boundary ports of this subpatch.",
        "moveModule": "Move a module into this subpatch.",
    },
    "VirtualPort": {
        "VirtualPort": "Value handle for a virtual boundary port.",
        "get_id": "Virtual port id.",
        "get_subpatchId": "Owning subpatch id.",
        "get_name": "Display name.",
        "get_isInput": "True for an input virtual port.",
        "get_targetCount": "Number of target physical ports.",
        "rename": "Rename the virtual port.",
        "remove": "Remove the virtual port.",
        "addTarget": "Add a physical port as a target.",
        "removeTarget": "Remove a physical port target.",
    },
    "ModelInfo_Methods": {},
    "ScriptInfo": {
        "ScriptInfo": "Value handle describing a script entry.",
        "get_name": "Script file name.",
        "get_builtin": "True for a bundled example script.",
        "get_autorun": "True if the attached script runs onTick automatically when enabled.",
        "get_enabled": "True if attached script is enabled.",
        "get_modified": "Modification timestamp (Unix seconds).",
    },
    "Scripts": {
        "Scripts": "Script repository handle exposed as global `scripts`.",
        "list": "List user scripts.",
        "examples": "List bundled example scripts.",
        "read": "Read a user script source.",
        "readExample": "Read an example script source.",
        "write": "Write a user script (privileged runs only).",
        "remove": "Delete a user script.",
        "rename": "Rename a user script.",
        "copyExample": "Copy an example into the user library.",
        "attached": "List scripts attached to the current patch.",
        "attach": "Attach a repository script to the current patch (disabled until enabled).",
        "detach": "Detach a script from the current patch.",
    },
    "Panel": {
        "Panel": "Panel model passed to buildPanel(Panel@ p) and callbacks.",
        "get_hp": "Panel width in HP. Must be set in buildPanel (required).",
        "set_hp": "Set panel width in HP (1..128); only valid during buildPanel.",
        "get_subpatchId": "Owning group id.",
        "get_width": "Body width in Rack pixels (hp * 15).",
        "get_height": "Body height in Rack pixels (340 = 3U minus 40px group header).",
        "get_title": "Optional panel title metadata.",
        "set_title": "Set panel title metadata.",
        "get_background": "Background color string (empty = theme panel).",
        "set_background": "Set background color (#RRGGBB/#RRGGBBAA, named or transparent).",
        "get_accent": "Accent color override.",
        "set_accent": "Set accent color.",
        "get_onDraw": "Optional override callback name for onPanelDraw.",
        "set_onDraw": "Set panel draw callback name: void fn(Panel@ p, Canvas@ c).",
        "get_onMouse": "Optional override callback name for onPanelMouse.",
        "set_onMouse": "Set panel mouse callback name: bool fn(Panel@ p, MouseEvent@ e).",
        "get_onKey": "Optional override callback name for onPanelKey.",
        "set_onKey": "Set panel key callback name: bool fn(Panel@ p, KeyEvent@ e).",
        "get_onText": "Optional override callback name for onPanelText.",
        "set_onText": "Set panel text callback name: bool fn(Panel@ p, TextEvent@ e).",
        "addKnob": "Add a knob (value 0..1). x,y is top-left of the knob square; radius default 14.",
        "addSlider": "Add a slider (value 0..1) with optional horizontal orientation.",
        "addButton": "Add a momentary button; use onClick callback.",
        "addToggle": "Add a toggle (value 0 or 1); use onClick/onChange.",
        "addLabel": "Add static text at x,y (top-left).",
        "addLed": "Add an indicator LED.",
        "addMeter": "Add a level meter (value 0..1).",
        "addDisplay": "Add a parameter/text value display.",
        "addCustom": "Add a script-drawn component with callbacks onDraw/onMouse/onKey/onText/onWheel.",
        "component": "Get a component by unique name.",
        "componentAt": "Get component by index.",
        "get_componentCount": "Number of active components.",
        "removeComponent": "Remove a component by name (callbacks/handles stay safe).",
        "addMacro": "Create a panel-owned macro (virtual 0..1 control) that can drive multiple parameters.",
        "macro": "Get a macro by name.",
        "macroAt": "Get macro by index.",
        "get_macroCount": "Number of macros.",
    },
    "Component": {
        "Component": "High-level or custom component owned by a Panel.",
        "get_id": "Unique component id.",
        "get_name": "Unique component name (used by Subpatch.getMacro/setMacro and persistence).",
        "set_name": "Rename component (unique, non-empty).",
        "get_kind": "Component kind: knob, slider, button, toggle, label, led, meter, display, custom.",
        "get_label": "Visible label text.",
        "set_label": "Set visible label text.",
        "get_x": "X position in panel coordinates.",
        "set_x": "Set X position.",
        "get_y": "Y position in panel coordinates.",
        "set_y": "Set Y position.",
        "get_width": "Component width.",
        "set_width": "Set component width.",
        "get_height": "Component height.",
        "set_height": "Set component height.",
        "get_value": "Normalized 0..1 value. Setting it propagates to bindings/macro and is undoable.",
        "set_value": "Set normalized 0..1 value and propagate to bindings/macro.",
        "get_visible": "Visibility flag.",
        "set_visible": "Show/hide component.",
        "get_enabled": "Interaction enabled flag.",
        "set_enabled": "Enable/disable interaction.",
        "get_color": "Accent color override.",
        "set_color": "Set accent color override.",
        "get_background": "Background color override.",
        "set_background": "Set background color override.",
        "get_hovered": "True while mouse hovers the component.",
        "get_pressed": "True while the component is pressed.",
        "get_dragging": "True while dragging the component.",
        "get_macro": "Name of bound macro (or empty).",
        "clearBindings": "Remove direct bindings and macro binding.",
        "get_bindingCount": "Number of direct parameter bindings.",
    },
    "Macro": {
        "Macro": "Panel macro (virtual 0..1 control with bindings to multiple parameters).",
        "get_name": "Macro name.",
        "get_value": "Macro value 0..1; setting it drives all bound parameters and components.",
        "set_value": "Set macro value 0..1 and propagate to bindings/components.",
        "get_pressed": "Pressed state flag.",
        "get_onChange": "onChange callback name.",
        "set_onChange": "Set onChange callback: void fn(Panel@ p, double value).",
        "clearBindings": "Remove all parameter bindings.",
        "get_bindingCount": "Number of parameter bindings.",
    },
    "Canvas": {
        "Canvas": "Low-level NanoVG drawing context passed to draw callbacks.",
        "get_width": "Canvas width in local coordinates.",
        "get_height": "Canvas height in local coordinates.",
        "save": "Push NanoVG state (max 16 nested saves per callback).",
        "restore": "Pop NanoVG state.",
        "translate": "Translate subsequent drawing.",
        "rotate": "Rotate subsequent drawing (radians).",
        "scale": "Scale subsequent drawing.",
        "alpha": "Set global alpha 0..1.",
        "clipRect": "Intersect clipping rectangle (use inside save/restore).",
        "setFill": "Set solid fill color.",
        "setStroke": "Set solid stroke color.",
        "setStrokeWidth": "Set stroke width.",
        "setLineCap": "Set line cap (NVG_BUTT/ROUND/SQUARE).",
        "setLineJoin": "Set line join (NVG_MITER/ROUND/BEVEL).",
        "setFillLinear": "Set linear gradient fill.",
        "setStrokeLinear": "Set linear gradient stroke.",
        "setFillRadial": "Set radial gradient fill.",
        "setStrokeRadial": "Set radial gradient stroke.",
        "fillRect": "Fill rectangle with optional color override.",
        "strokeRect": "Stroke rectangle.",
        "fillRoundRect": "Fill rounded rectangle.",
        "strokeRoundRect": "Stroke rounded rectangle.",
        "fillCircle": "Fill circle.",
        "strokeCircle": "Stroke circle.",
        "line": "Draw line segment.",
        "beginPath": "Begin vector path.",
        "moveTo": "Start path subpath at x,y.",
        "lineTo": "Line to x,y.",
        "quadTo": "Quadratic Bezier to x,y with control cx,cy.",
        "cubicTo": "Cubic Bezier to x,y.",
        "arc": "Arc around cx,cy from angle a0 to a1; dir >= 0 clockwise.",
        "closePath": "Close current path.",
        "fill": "Fill current path with current/optional color.",
        "stroke": "Stroke current path with current/optional color and width.",
        "setTextAlign": "Set horizontal (0 left,1 center,2 right) and vertical (0 top,1 middle,2 bottom) alignment.",
        "setFontWeight": "Set font weight (>=600 uses semibold).",
        "text": "Draw text; align param 0/1/2 overrides horizontal and centers vertically.",
        "textWidth": "Measure text width with the current font weight.",
        "textHeight": "Approximate text line height.",
        "icon": "Draw bundled Lucide icon (name, x, y, size, color).",
        "reset": "Restore outstanding saves and reset paint/state.",
    },
    "MouseEvent": {
        "MouseEvent": "Mouse event passed to panel/component callbacks.",
        "get_x": "Local X coordinate (component-local inside component callbacks).",
        "get_y": "Local Y coordinate.",
        "get_panelX": "Panel-local X coordinate.",
        "get_panelY": "Panel-local Y coordinate.",
        "get_dx": "Drag/move delta X since previous event.",
        "get_dy": "Drag/move delta Y since previous event.",
        "get_scrollX": "Horizontal wheel delta.",
        "get_scrollY": "Vertical wheel delta.",
        "get_button": "GLFW mouse button (0 left, 1 right, 2 middle).",
        "get_action": "GLFW action (1 press, 0 release, 3 held/move).",
        "get_mods": "Modifier bitmask (use hasShift/hasCtrl/hasAlt).",
        "get_press": "True on press.",
        "get_release": "True on release.",
        "get_move": "True on move/hover.",
        "get_dragging": "True while a mouse button is held during a move.",
        "get_wheel": "True for wheel events.",
        "get_doubleClick": "True on double-click press.",
        "get_consumed": "True if event was consumed.",
        "set_consumed": "Set true to consume the event and stop fallback handling.",
    },
    "KeyEvent": {
        "KeyEvent": "Keyboard event passed to panel/component key callbacks.",
        "get_key": "GLFW key code (use keyCode(\"space\") etc).",
        "get_scancode": "Platform scancode.",
        "get_action": "GLFW action (press/release/repeat/held).",
        "get_mods": "Modifier bitmask.",
        "get_keyName": "Printable key name or empty.",
        "get_press": "True on key press.",
        "get_release": "True on key release.",
        "get_repeat": "True on key repeat.",
        "get_held": "True for RACK_HELD frames while key is held.",
        "get_consumed": "True if event was consumed.",
        "set_consumed": "Set true to consume the event.",
    },
    "TextEvent": {
        "TextEvent": "Unicode text input event passed to text callbacks.",
        "get_codepoint": "Unicode code point.",
        "get_text": "UTF-8 encoded text string.",
        "get_consumed": "True if event was consumed.",
        "set_consumed": "Set true to consume the event.",
    },
}


def describe(entry, manifest_descriptions):
    cat = entry["category"]
    name = entry["name"]
    desc = entry.get("description", "").strip()
    if desc:
        return desc
    table = SUPPLEMENT.get(cat, {})
    if name in table:
        return table[name]
    if name == "opAssign":
        return "Value assignment operator generated for this handle type."
    if entry["kind"] == "type":
        return f"{name} handle type."
    return ""


def main():
    api = json.loads(MANIFEST.read_text())
    categories = []
    for entry in api:
        if entry["category"] not in categories:
            categories.append(entry["category"])
    preferred = [
        "Global", "Rack", "ModelInfo", "Module", "Param", "Port", "Cable",
        "Subpatch", "VirtualPort", "ScriptInfo", "Scripts",
        "Panel", "Component", "Macro", "Canvas", "MouseEvent", "KeyEvent", "TextEvent",
    ]
    ordered = [c for c in preferred if c in categories] + [c for c in categories if c not in preferred]

    lines = []
    lines.append("# AngelScript API Reference (Rack 2.6.6)")
    lines.append("")
    lines.append("This reference is generated from the live AngelScript manifest (`rack://api` / `Document::apiManifest()`).")
    lines.append(f"It contains **{len(api)} entries** across {len(categories)} categories. JSON snapshot: [`scripting-api.json`](scripting-api.json).")
    lines.append("")
    lines.append("## Runtime model and limits")
    lines.append("")
    lines.append("- AngelScript 2.39 in-process runtime, one per `Document`/Rack context, UI thread only.")
    lines.append("- Console/editor/script runs: timeout **1500 ms**; `onTick` event runs: **80 ms**; MCP `rack_run_script`: configurable 50–10000 ms (default 1500 ms).")
    lines.append("- Memory budget: **64 MB** per runtime; script stack 128 KB; max API calls **20000** per run; nested calls 32.")
    lines.append("- Each console/script/MCP run executes in a history transaction: errors/timeouts roll back document mutations.")
    lines.append("- Attached patch scripts are unprivileged by default (no `rack.savePatch`, no script file writes). Use explicit MCP tools or console privileged runs for those.")
    lines.append("- Values are handles (`Module`, `Param`, `Port`, `Cable`, `Subpatch`, `VirtualPort`, `Panel`, `Component`, `Macro`); check `.exists()` where available.")
    lines.append("")
    lines.append("## Script structure and callbacks")
    lines.append("")
    lines.append("Console snippets may be bare statements or declare `void main()` / `void onLoad()`. Script files run `main()` if present, else `onLoad()`.")
    lines.append("")
    lines.append("Event scripts attached to a patch can define `void onTick()`; enable them with the Script panel Activer + Autorun toggles (or attach with autorun and enable).")
    lines.append("")
    lines.append("Custom group panel scripts define `void buildPanel(Panel@ p)` and set `p.hp` (required); optional callbacks:")
    lines.append("")
    lines.append("- `void onPanelDraw(Panel@ p, Canvas@ c)`")
    lines.append("- `bool onPanelMouse(Panel@ p, MouseEvent@ e)`")
    lines.append("- `bool onPanelKey(Panel@ p, KeyEvent@ e)`")
    lines.append("- `bool onPanelText(Panel@ p, TextEvent@ e)`")
    lines.append("- Component callbacks: `void drawName(Panel@ p, Canvas@ c, Component@ w)`, `bool mouseName(Panel@ p, Component@ w, MouseEvent@ e)`, `bool keyName(...)`, `bool textName(...)`, `bool wheelName(...)`, `void clickName(Panel@ p, Component@ w[, double v])`, `void changeName(Panel@ p, Component@ w, double v)`.")
    lines.append("")
    lines.append("Callback return `true` or setting `e.consumed = true` consumes input. Callback errors/timeouts roll back the event and disable callbacks after repeated errors; errors are reported in the Script panel console.")
    lines.append("")
    lines.append("## Complete manifest")
    lines.append("")
    for cat in ordered:
        entries = [e for e in api if e["category"] == cat]
        lines.append(f"### {cat}")
        lines.append("")
        lines.append("| Kind | Name | Signature | Description |")
        lines.append("| --- | --- | --- | --- |")
        for e in entries:
            desc = describe(e, {})
            sig = e.get("signature", "").replace("|", "\\|")
            desc = desc.replace("|", "\\|").replace("\n", " ")
            lines.append(f"| {e.get('kind','')} | `{e.get('name','')}` | `{sig}` | {desc} |")
        lines.append("")
    lines.append("## Notes")
    lines.append("")
    lines.append("- `Port.connect()` replaces existing cables on the destination input; `Rack.connect()` is the explicit form.")
    lines.append("- Parameter bindings on custom panels use the parameter's **scaled 0..1** range; `min`/`max` restrict a sub-range.")
    lines.append("- `Subpatch.setPanel(\"name.as\")` resolves user scripts first, then bundled examples. `Subpatch.setPanelSource(name, source)` embeds source in the patch.")
    lines.append("- Panel scripts execute unprivileged on the UI thread; `p.hp` is mandatory and validated at build for group panels.")
    lines.append("- Root patch presentation panels use the same `buildPanel(Panel@ p)` with `p.isPresentation == true`; `p.width`/`p.height` are the live full-surface dimensions, `p.hp` is ignored, and the panel rebuilds on resize. See `presentation.md`.")
    lines.append("- Colors are `#RGB`, `#RRGGBB`, `#RRGGBBAA`, basic names, or `transparent`; `rgba(r,g,b,a)` and `themeColor(name)` help build them.")
    lines.append("")
    OUT.write_text("\n".join(lines) + "\n")
    missing = [e for e in api if not describe(e, {}) and e["name"] not in ("opAssign",)]
    print(f"Wrote {OUT} ({len(api)} entries). Undescribed: {len(missing)}")
    for e in missing[:20]:
        print("  missing:", e["category"], e["name"])


if __name__ == "__main__":
    main()
