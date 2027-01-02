#include <app/UiNavigation.hpp>
#include <app/Document.hpp>
#include <app/Scene.hpp>
#include <app/Subpatch.hpp>
#include <app/NodalView.hpp>
#include <app/PanelDesigner.hpp>
#include <app/PresentationView.hpp>
#include <app/ScriptPanel.hpp>
#include <app/ToolsUI.hpp>
#include <app/SettingsWindow.hpp>
#include <app/TipWindow.hpp>
#include <app/PanelAssets.hpp>
#include <app/PanelRuntime.hpp>
#include <window/Window.hpp>
#include <context.hpp>
#include <system.hpp>
#include <string.hpp>
#include <settings.hpp>

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>


namespace rack {
namespace app {
namespace uinav {


namespace {


struct InterfaceDef {
	const char* id;
	const char* label;
	const char* aliases;
	const char* description;
};


static const InterfaceDef kInterfaces[] = {
	{"rack", "Eurorack rack", "eurorack,workspace,patch", "Main Eurorack rack workspace."},
	{"nodal", "Nodal view", "node,graph", "Nodal module/subpatch graph workspace."},
	{"split", "Split rack/nodal", "split-view", "Split Eurorack and Nodal workspace."},
	{"presentation", "Presentation interface", "present,presentation-mode,interface,root", "Full-surface root patch presentation interface."},
	{"presentation-split", "Presentation + script split", "presentation-console,presentation-script", "Presentation interface split with the Script panel."},
	{"designer", "Panel Designer", "panel-designer,panels,design", "WYSIWYG Panel Designer overlay."},
	{"browser", "Module Browser", "modules,module-browser,add-module", "Module browser overlay."},
	{"script", "Scripting", "console,editor,script-console,script-editor", "Scripting panel (Console / Editor tabs)."},
	{"tools", "Tools manager", "extensions,tools-manager,manage-tools", "Tools manager overlay (My Tools / Examples / In This Patch)."},
	{"launcher", "Command Palette", "tool-launcher,command-palette,run-tool", "Global tool and command palette."},
	{"settings", "Settings", "preferences,options", "Settings overlay."},
	{"tips", "Welcome tips", "welcome,tip", "Welcome tips overlay."},
};


static const InterfaceDef* findDef(const std::string& id) {
	for (const InterfaceDef& def : kInterfaces) {
		if (id == def.id)
			return &def;
	}
	return NULL;
}


static std::string trimLower(const std::string& input) {
	size_t a = input.find_first_not_of(" \t\r\n");
	if (a == std::string::npos)
		return "";
	size_t b = input.find_last_not_of(" \t\r\n");
	std::string out = input.substr(a, b - a + 1);
	for (char& c : out)
		c = (char) std::tolower((unsigned char) c);
	return out;
}


static std::string argString(json_t* obj, const char* key, const std::string& fallback = "") {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v || !json_is_string(v))
		return fallback;
	return std::string(json_string_value(v), json_string_length(v));
}


static int64_t argInt(json_t* obj, const char* key, int64_t fallback = 0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v)
		return fallback;
	if (json_is_integer(v))
		return json_integer_value(v);
	if (json_is_real(v))
		return (int64_t) json_number_value(v);
	return fallback;
}


static bool presentationAvailable(doc::Document* doc) {
	if (!doc)
		return false;
	subpatch::Info* info = doc->presentationInfo();
	return info && !info->panelSource.empty();
}


static bool interfaceAvailable(doc::Document* doc, const std::string& id) {
	if (id == "presentation" || id == "presentation-split")
		return presentationAvailable(doc);
	if (id == "browser")
		return APP && APP->scene && APP->scene->browser;
	return findDef(id) != NULL;
}


static std::string currentInterface(doc::Document* doc) {
	if (!APP || !APP->scene)
		return "rack";
	if (toolLauncherIsOpen())
		return "launcher";
	if (toolsManagerIsOpen())
		return "tools";
	if (settingsWindowIsOpen())
		return "settings";
	if (panelDesignerIsActive())
		return "designer";
	if (presentationIsActive())
		return presentationSplitActive() ? "presentation-split" : "presentation";
	if (APP->scene->browser && APP->scene->browser->isVisible() && !settings::browserPinned)
		return "browser";
	if (scriptPanelIsVisible())
		return "script";
	if (tipWindowIsOpen())
		return "tips";
	int mode = getNodalViewMode();
	if (mode == 1)
		return "nodal";
	if (mode == 2)
		return "split";
	return "rack";
}


static std::vector<std::string> splitCommaList(const char* csv) {
	std::vector<std::string> items;
	if (!csv)
		return items;
	std::string text = csv;
	size_t start = 0;
	while (start <= text.size()) {
		size_t comma = text.find(',', start);
		std::string item = (comma == std::string::npos) ? text.substr(start) : text.substr(start, comma - start);
		if (!item.empty())
			items.push_back(item);
		if (comma == std::string::npos)
			break;
		start = comma + 1;
	}
	return items;
}


static json_t* aliasesArray(const char* aliases) {
	json_t* arr = json_array();
	for (const std::string& alias : splitCommaList(aliases))
		json_array_append_new(arr, json_string(alias.c_str()));
	return arr;
}


static json_t* buildInterfacesJson(doc::Document* doc) {
	std::string active = currentInterface(doc);
	json_t* arr = json_array();
	for (const InterfaceDef& def : kInterfaces) {
		json_t* obj = json_object();
		json_object_set_new(obj, "id", json_string(def.id));
		json_object_set_new(obj, "label", json_string(def.label));
		json_object_set_new(obj, "description", json_string(def.description));
		json_object_set_new(obj, "active", json_boolean(active == def.id));
		json_object_set_new(obj, "available", json_boolean(interfaceAvailable(doc, def.id)));
		json_object_set_new(obj, "aliases", aliasesArray(def.aliases));
		json_array_append_new(arr, obj);
	}
	return arr;
}


struct ScriptTabName {
	const char* name;
	int index;
};


static const ScriptTabName kScriptTabs[] = {
	{"console", 0},
	{"editor", 1},
};


static int parseScriptTabName(const std::string& name) {
	for (size_t i = 0; i < sizeof(kScriptTabs) / sizeof(kScriptTabs[0]); i++) {
		const ScriptTabName& tab = kScriptTabs[i];
		if (name == tab.name) {
			return tab.index;
		}
	}
	return -1;
}


static bool resolveTab(json_t* args, bool* hasTab, int* tabOut, std::string* error) {
	*hasTab = false;
	*tabOut = 0;
	json_t* tabJ = args ? json_object_get(args, "tab") : NULL;
	if (!tabJ)
		return true;
	if (json_is_integer(tabJ)) {
		int64_t v = json_integer_value(tabJ);
		if (v < 0 || v > 3) {
			if (error)
				*error = "tab must be 0..1 for Scripting tabs (0=console, 1=editor); legacy 2/3 open the Tools manager";
			return false;
		}
		*hasTab = true;
		*tabOut = (int) v;
		return true;
	}
	if (json_is_string(tabJ)) {
		std::string name = trimLower(argString(args, "tab"));
		int tab = parseScriptTabName(name);
		// Legacy tab aliases from the old Scripting panel.
		if (tab < 0 && (name == "tools" || name == "library"))
			tab = 2;
		if (tab < 0 && (name == "patch" || name == "this-patch" || name == "thispatch"))
			tab = 3;
		if (tab < 0 && name.size() == 1 && name[0] >= '0' && name[0] <= '3')
			tab = name[0] - '0';
		if (tab < 0) {
			if (error)
				*error = "Unknown script tab '" + name + "' (use console/editor or 0..1; legacy 2/3 map to Tools)";
			return false;
		}
		*hasTab = true;
		*tabOut = tab;
		return true;
	}
	if (error)
		*error = "tab must be an integer 0..1 or console/editor";
	return false;
}


static bool resolvePage(json_t* args, int* pageOut, std::string* error) {
	*pageOut = 0;
	json_t* pageJ = args ? json_object_get(args, "page") : NULL;
	if (!pageJ)
		return true;
	if (json_is_integer(pageJ)) {
		int64_t v = json_integer_value(pageJ);
		if (v < 0 || v > 5) {
			if (error)
				*error = "page must be 0..5";
			return false;
		}
		*pageOut = (int) v;
		return true;
	}
	if (json_is_string(pageJ)) {
		std::string name = trimLower(argString(args, "page"));
		if (name == "0" || name == "appearance") *pageOut = 0;
		else if (name == "1" || name == "interface") *pageOut = 1;
		else if (name == "2" || name == "navigation" || name == "nav" || name == "camera") *pageOut = 2;
		else if (name == "3" || name == "engine" || name == "audio" || name == "audio-engine") *pageOut = 3;
		else if (name == "4" || name == "modules") *pageOut = 4;
		else if (name == "5" || name == "library" || name == "libraries" || name == "providers" || name == "provider" || name == "plugins" || name == "updates") *pageOut = 5;
		else {
			if (error)
				*error = "Unknown settings page '" + name + "' (use appearance/interface/navigation/engine/modules/library or 0..5)";
			return false;
		}
		return true;
	}
	if (error)
		*error = "page must be an integer 0..5 or a page name";
	return false;
}


static bool resolveTarget(const std::string& rawTarget, std::string* targetOut, bool* hasTab, int* tabOut,
                          std::string* error) {
	std::string raw = trimLower(rawTarget);
	if (raw.empty()) {
		if (error)
			*error = "ui.navigate requires an interface name";
		return false;
	}
	*hasTab = false;
	*tabOut = 0;
	// Legacy Tools aliases open the dedicated Tools manager sections.
	if (raw == "patch" || raw == "this-patch" || raw == "thispatch" || raw == "script-patch") {
		*targetOut = "tools";
		*hasTab = true;
		*tabOut = 3;
		return true;
	}
	if (raw == "tools" || raw == "library" || raw == "script-tools" || raw == "script-library") {
		*targetOut = "tools";
		*hasTab = true;
		*tabOut = 2;
		return true;
	}
	// Script tab aliases navigate to the Scripting panel with a specific tab.
	for (size_t i = 0; i < sizeof(kScriptTabs) / sizeof(kScriptTabs[0]); i++) {
		const ScriptTabName& tab = kScriptTabs[i];
		if (raw == tab.name || raw == std::string("script-") + tab.name) {
			*targetOut = "script";
			*hasTab = true;
			*tabOut = tab.index;
			return true;
		}
	}
	for (const InterfaceDef& def : kInterfaces) {
		if (raw == def.id) {
			*targetOut = def.id;
			return true;
		}
	}
	for (const InterfaceDef& def : kInterfaces) {
		for (const std::string& alias : splitCommaList(def.aliases)) {
			if (raw == alias) {
				*targetOut = def.id;
				return true;
			}
		}
	}
	if (error)
		*error = "Unknown interface '" + rawTarget + "' (use ui.list to list interfaces)";
	return false;
}


static bool findNextInterface(doc::Document* doc, bool forward, std::string* targetOut) {
	std::string active = currentInterface(doc);
	const int n = (int) (sizeof(kInterfaces) / sizeof(kInterfaces[0]));
	int activeIndex = -1;
	for (int i = 0; i < n; i++) {
		if (active == kInterfaces[i].id) {
			activeIndex = i;
			break;
		}
	}
	if (activeIndex < 0) {
		// Active id not in the cycle (shouldn't happen, but fall back to rack).
		for (int i = 0; i < n; i++) {
			if (interfaceAvailable(doc, kInterfaces[i].id)) {
				*targetOut = kInterfaces[i].id;
				return true;
			}
		}
		return false;
	}
	int step = forward ? 1 : -1;
	for (int count = 0; count < n; count++) {
		int idx = (activeIndex + step * (count + 1)) % n;
		if (idx < 0)
			idx += n;
		if (interfaceAvailable(doc, kInterfaces[idx].id)) {
			*targetOut = kInterfaces[idx].id;
			return true;
		}
	}
	return false;
}


} // anonymous namespace


json_t* stateJson(doc::Document* document) {
	std::string active = currentInterface(document);
	json_t* obj = json_object();
	json_object_set_new(obj, "interface", json_string(active.c_str()));
	json_object_set_new(obj, "active", json_string(active.c_str()));
	json_object_set_new(obj, "current", json_string(active.c_str()));

	int mode = getNodalViewMode();
	const char* modeName = (mode == 1) ? "nodal" : ((mode == 2) ? "split" : "eurorack");
	json_object_set_new(obj, "viewMode", json_integer(mode));
	json_object_set_new(obj, "viewModeName", json_string(modeName));
	json_object_set_new(obj, "focusSubpatch", json_integer((json_int_t) subpatch::get().focus));

	bool presAvail = presentationAvailable(document);
	bool presActive = presentationIsActive();
	bool presSplit = presActive ? presentationSplitActive() : false;
	json_object_set_new(obj, "presentationAvailable", json_boolean(presAvail));
	json_object_set_new(obj, "presentationActive", json_boolean(presActive));
	json_object_set_new(obj, "presentationSplit", json_boolean(presSplit));
	std::string presView;
	json_t* presViews = json_array();
	if (document && document->panels()) {
		if (panel::Panel* p = document->panels()->panel(0)) {
			presView = p->activeView;
			for (const std::string& v : p->views)
				json_array_append_new(presViews, json_string(v.c_str()));
		}
	}
	json_object_set_new(obj, "presentationView", json_string(presView.c_str()));
	json_object_set_new(obj, "presentationViews", presViews);

	bool designerActive = panelDesignerIsActive();
	bool designerPres = true;
	int64_t designerId = 0;
	panelDesignerGetTarget(&designerPres, &designerId);
	json_object_set_new(obj, "designerActive", json_boolean(designerActive));
	json_object_set_new(obj, "designerTarget", designerActive ? json_string(designerPres ? "presentation" : "panel") : json_null());
	json_object_set_new(obj, "designerSubpatchId", json_integer(designerActive ? (json_int_t) designerId : 0));

	bool browserVisible = APP && APP->scene && APP->scene->browser && APP->scene->browser->isVisible();
	json_object_set_new(obj, "browserVisible", json_boolean(browserVisible));
	json_object_set_new(obj, "browserPinned", json_boolean(settings::browserPinned));

	int sTab = scriptPanelTab();
	bool scriptVisible = scriptPanelIsVisible();
	json_object_set_new(obj, "scriptVisible", json_boolean(scriptVisible));
	json_object_set_new(obj, "scriptTab", json_string(scriptPanelTabName(sTab).c_str()));
	json_object_set_new(obj, "scriptTabIndex", json_integer(sTab));
	json_object_set_new(obj, "toolsManagerOpen", json_boolean(toolsManagerIsOpen()));
	json_object_set_new(obj, "toolsManagerPage", json_integer(toolsManagerPage()));
	json_object_set_new(obj, "toolLauncherOpen", json_boolean(toolLauncherIsOpen()));

	json_object_set_new(obj, "settingsVisible", json_boolean(settingsWindowIsOpen()));
	int settingsPage = settingsWindowPage();
	static const char* settingsPageNames[] = {"appearance", "interface", "navigation", "engine", "modules", "library"};
	json_object_set_new(obj, "settingsPageIndex", json_integer(settingsPage));
	if (settingsPage >= 0 && settingsPage < (int) (sizeof(settingsPageNames) / sizeof(settingsPageNames[0])))
		json_object_set_new(obj, "settingsPage", json_string(settingsPageNames[settingsPage]));
	else
		json_object_set_new(obj, "settingsPage", json_null());
	json_object_set_new(obj, "tipsVisible", json_boolean(tipWindowIsOpen()));

	if (APP && APP->window) {
		json_t* win = json_object();
		math::Vec size = APP->window->getSize();
		json_object_set_new(win, "width", json_real(size.x));
		json_object_set_new(win, "height", json_real(size.y));
		json_object_set_new(win, "pixelRatio", json_real(APP->window->pixelRatio));
		json_object_set_new(win, "fullscreen", json_boolean(APP->window->isFullScreen()));
		json_object_set_new(obj, "window", win);
	}

	json_object_set_new(obj, "interfaces", buildInterfacesJson(document));
	return obj;
}


json_t* listJson(doc::Document* document) {
	json_t* obj = json_object();
	json_object_set_new(obj, "current", json_string(currentInterface(document).c_str()));
	json_t* interfaces = buildInterfacesJson(document);
	json_object_set_new(obj, "count", json_integer((json_int_t) json_array_size(interfaces)));
	json_object_set_new(obj, "interfaces", interfaces);
	return obj;
}


bool navigate(doc::Document* document, json_t* args, json_t** resultJ, std::string* error) {
	if (resultJ)
		*resultJ = NULL;
	auto fail = [&](const std::string& msg) -> bool {
		if (error)
			*error = msg;
		return false;
	};
	doc::Document* currentDocument = doc::get();
	if (!currentDocument || currentDocument != document)
		return fail("No Rack scene available");

	// `interface`, `name` and `target` are accepted interface keys (in that
	// priority order). The Panel Designer target uses `designerTarget`.
	std::string raw = argString(args, "interface", "");
	if (raw.empty())
		raw = argString(args, "name", "");
	if (raw.empty())
		raw = argString(args, "target", "");
	std::string rawNorm = trimLower(raw);
	bool isNext = (rawNorm == "next");
	bool isPrev = (rawNorm == "prev" || rawNorm == "previous");

	bool explicitHasTab = false;
	int explicitTab = 0;
	if (!resolveTab(args, &explicitHasTab, &explicitTab, error))
		return false;

	std::string target;
	bool hasTab = false;
	int tab = 0;
	if (isNext || isPrev) {
		if (!findNextInterface(document, isNext, &target))
			return fail("No available interface to navigate to");
		hasTab = explicitHasTab;
		tab = explicitTab;
	}
	else {
		bool aliasHasTab = false;
		int aliasTab = 0;
		if (!resolveTarget(raw, &target, &aliasHasTab, &aliasTab, error))
			return false;
		if (explicitHasTab) {
			hasTab = true;
			tab = explicitTab;
		}
		else {
			hasTab = aliasHasTab;
			tab = aliasTab;
		}
	}

	int toolsPage = 0;
	if (target == "script" && hasTab && tab >= 2) {
		target = "tools";
		toolsPage = (tab == 3) ? 2 : 0;
		hasTab = false;
	}
	else if (target == "tools" && hasTab) {
		toolsPage = (tab == 3) ? 2 : 0;
		hasTab = false;
	}

	if (!interfaceAvailable(document, target)) {
		if (target == "presentation" || target == "presentation-split")
			return fail("Presentation interface is not available: attach a root presentation panel first");
		return fail("Interface is not available: " + target);
	}

	std::string view = argString(args, "view", "");

	// Validate the presentation view before mutating any UI state so a failed
	// navigation leaves the current interface untouched.
	if (!view.empty() && (target == "presentation" || target == "presentation-split")) {
		panel::Panel* pres = (document->panels()) ? document->panels()->panel(0) : NULL;
		bool found = false;
		if (pres) {
			for (const std::string& v : pres->views) {
				if (v == view) {
					found = true;
					break;
				}
			}
		}
		if (!found)
			return fail("Presentation view not found: " + view);
	}

	int settingsPage = 0;
	if (target == "settings") {
		if (!resolvePage(args, &settingsPage, error))
			return false;
	}

	bool designerPresentation = true;
	int64_t designerSubpatchId = 0;
	if (target == "designer") {
		std::string dt = trimLower(argString(args, "designerTarget", ""));
		int64_t sid = argInt(args, "subpatchId", 0);
		if (dt == "panel" || dt == "subpatch" || dt == "group" || (dt.empty() && sid > 0)) {
			if (sid <= 0)
				return fail("designer panel target requires subpatchId");
			subpatch::Manager& sm = subpatch::get();
			if (!sm.subpatches.count(sid))
				return fail(string::f("Subpatch %lld not found", (long long) sid));
			designerPresentation = false;
			designerSubpatchId = sid;
		}
		else if (dt == "presentation" || dt.empty()) {
			designerPresentation = true;
			designerSubpatchId = 0;
		}
		else {
			return fail("designerTarget must be 'presentation' or 'panel'");
		}
	}

	// Close interfaces that are not part of the target state first.
	if (target != "settings" && settingsWindowIsOpen())
		closeSettingsWindow();
	if (target != "tips" && tipWindowIsOpen())
		tipWindowClose();
	if (target != "designer" && panelDesignerIsActive())
		panelDesignerClose();
	if (target != "tools" && toolsManagerIsOpen())
		toolsManagerClose();
	if (target != "launcher" && toolLauncherIsOpen())
		toolLauncherClose();
	if (target != "presentation" && target != "presentation-split" && presentationIsActive())
		presentationSetActive(false);
	if (target != "browser" && APP->scene->browser && APP->scene->browser->isVisible() && !settings::browserPinned)
		APP->scene->browser->hide();
	bool keepScript = (target == "script" || target == "presentation-split");
	if (!keepScript && scriptPanelIsVisible())
		scriptPanelHide();

	if (target == "rack" || target == "nodal" || target == "split") {
		int mode = (target == "nodal") ? 1 : ((target == "split") ? 2 : 0);
		setNodalViewMode(mode);
	}
	else if (target == "presentation") {
		presentationSetActive(true);
		presentationSplitSetActive(false);
		if (!view.empty()) {
			if (!document->panels() || !document->panels()->setView(0, view))
				return fail("Presentation view not found: " + view);
		}
	}
	else if (target == "presentation-split") {
		presentationSetActive(true);
		presentationSplitSetActive(true);
		if (hasTab)
			scriptPanelShowTab(tab);
		if (!view.empty()) {
			if (!document->panels() || !document->panels()->setView(0, view))
				return fail("Presentation view not found: " + view);
		}
	}
	else if (target == "script") {
		scriptPanelShow();
		if (hasTab)
			scriptPanelShowTab(tab);
	}
	else if (target == "tools") {
		toolsManagerOpen(toolsPage);
	}
	else if (target == "launcher") {
		toolLauncherOpen();
	}
	else if (target == "designer") {
		panelDesignerOpen(designerPresentation, designerSubpatchId);
	}
	else if (target == "browser") {
		if (!APP->scene->browser)
			return fail("Module Browser is unavailable");
		APP->scene->browser->show();
	}
	else if (target == "settings") {
		openSettingsWindow(settingsPage);
	}
	else if (target == "tips") {
		tipWindowOpen();
	}
	else {
		return fail("Unknown interface target: " + target);
	}

	// Apply layout/visibility immediately so the current frame already draws
	// the new interface (important for navigate -> screenshot sequences).
	if (APP->scene)
		APP->scene->updateLayout();

	if (resultJ) {
		json_t* out = stateJson(document);
		std::string actual = currentInterface(document);
		json_object_set_new(out, "ok", json_true());
		json_object_set_new(out, "requested", json_string(raw.c_str()));
		json_object_set_new(out, "target", json_string(target.c_str()));
		json_object_set_new(out, "fallback", json_boolean(actual != target));
		*resultJ = out;
	}
	return true;
}


bool screenshot(doc::Document* document, const std::string& path, bool includeData,
                bool allowPathWrite, json_t** resultJ, std::string* error) {
	if (resultJ)
		*resultJ = NULL;
	auto fail = [&](const std::string& msg) -> bool {
		if (error)
			*error = msg;
		return false;
	};
	if (!APP || !APP->window || !APP->scene)
		return fail("Rack window is unavailable");
	if (!path.empty() && !allowPathWrite)
		return fail("This script is not allowed to save screenshots");
	if (path.size() > 4096 || path.find('\0') != std::string::npos)
		return fail("Invalid screenshot path");
	std::vector<uint8_t> png;
	int width = 0, height = 0;
	std::string captureErr;
	if (!APP->window->capturePNG(&png, &width, &height, &captureErr))
		return fail(captureErr.empty() ? "Could not capture Rack window" : captureErr);
	if (!path.empty()) {
		try {
			system::writeFile(path, png);
		}
		catch (Exception& e) {
			return fail(e.what());
		}
		catch (const std::exception& e) {
			return fail(e.what());
		}
	}
	json_t* obj = json_object();
	json_object_set_new(obj, "ok", json_true());
	json_object_set_new(obj, "source", json_string("rack-window"));
	json_object_set_new(obj, "mimeType", json_string("image/png"));
	json_object_set_new(obj, "format", json_string("png"));
	json_object_set_new(obj, "width", json_integer(width));
	json_object_set_new(obj, "height", json_integer(height));
	json_object_set_new(obj, "bytes", json_integer((json_int_t) png.size()));
	json_object_set_new(obj, "interface", json_string(currentInterface(document).c_str()));
	if (!path.empty())
		json_object_set_new(obj, "path", json_stringn(path.data(), path.size()));
	if (includeData) {
		std::string b64 = panelassets::base64Encode(png.data(), png.size());
		json_object_set_new(obj, "data", json_stringn(b64.data(), b64.size()));
	}
	if (resultJ)
		*resultJ = obj;
	else
		json_decref(obj);
	return true;
}


} // namespace uinav
} // namespace app
} // namespace rack
