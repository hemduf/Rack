#include <app/ToolsUI.hpp>
#include <app/Commands.hpp>
#include <app/ScriptPanel.hpp>
#include <app/ScriptRepository.hpp>
#include <app/Document.hpp>
#include <app/Scene.hpp>
#include <app/Theme.hpp>
#include <app/Subpatch.hpp>
#include <app/PanelRuntime.hpp>
#include <app/PanelDesigner.hpp>
#include <app/PresentationView.hpp>
#include <app/SettingsWindow.hpp>
#include <ui/MenuOverlay.hpp>
#include <ui/TextField.hpp>
#include <ui/Icon.hpp>
#include <ui/Style.hpp>
#include <window/Window.hpp>
#include <context.hpp>
#include <system.hpp>
#include <asset.hpp>
#include <string.hpp>
#include <settings.hpp>
#include <osdialog.h>
#include <cmath>
#include <chrono>
#include <algorithm>
#include <map>
#include <vector>


namespace rack {
namespace app {
namespace toolsui {


namespace {


using namespace ui::style;
using ui::drawIcon;
using doc::Document;
using doc::ScriptAttachment;


static const char* getString(json_t* obj, const char* key, const char* fallback = "") {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_string(v)) ? json_string_value(v) : fallback;
}


static bool getBool(json_t* obj, const char* key, bool fallback = false) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v)
		return fallback;
	if (json_is_boolean(v))
		return json_is_true(v);
	if (json_is_number(v))
		return json_number_value(v) != 0.0;
	return fallback;
}


struct ToolsPalette {
	NVGcolor overlay;
	NVGcolor panel;
	NVGcolor panelBorder;
	NVGcolor headerBorder;
	NVGcolor sidebar;
	NVGcolor sidebarBorder;
	NVGcolor text;
	NVGcolor muted;
	NVGcolor separator;
	NVGcolor controlBg;
	NVGcolor controlBorder;
	NVGcolor controlHover;
	NVGcolor accent;
	NVGcolor accentText;
	NVGcolor accentSoft;
	NVGcolor card;
	NVGcolor cardBorder;
	NVGcolor danger;
	NVGcolor warning;
	NVGcolor success;
	NVGcolor shadow;
};


static const ToolsPalette& getPalette() {
	static ToolsPalette p;
	static uint64_t cachedGeneration = (uint64_t) -1;
	static bool cachedValid = false;
	uint64_t generation = ui::themeGeneration();
	if (cachedValid && cachedGeneration == generation)
		return p;
	const theme::Palette t = theme::palette();
	p.overlay = t.overlay;
	p.panel = t.panel;
	p.panelBorder = t.borderStrong;
	p.headerBorder = t.separator;
	p.sidebar = t.bg;
	p.sidebarBorder = t.separator;
	p.text = t.text;
	p.muted = t.muted;
	p.separator = t.separator;
	p.controlBg = t.controlBg;
	p.controlBorder = t.border;
	p.controlHover = t.controlHover;
	p.accent = t.accent;
	p.accentText = t.accentText;
	p.accentSoft = t.accentSoft;
	p.card = t.panelAlt;
	p.cardBorder = t.separator;
	p.danger = t.danger;
	p.warning = settings::uiTheme == "light" ? nvgRGB(0xa8, 0x60, 0x00) : nvgRGB(0xff, 0xd7, 0x14);
	p.success = settings::uiTheme == "light" ? nvgRGB(0x2f, 0x8a, 0x3f) : nvgRGB(0x90, 0xc7, 0x3e);
	p.shadow = t.shadow;
	cachedGeneration = generation;
	cachedValid = true;
	return p;
}


static void drawRoundRect(NVGcontext* vg, float x, float y, float w, float h, float r, NVGcolor fill,
                          NVGcolor stroke = nvgRGBA(0, 0, 0, 0), float strokeW = 1.f) {
	if (w <= 0.f || h <= 0.f)
		return;
	nvgBeginPath(vg);
	nvgRoundedRect(vg, x, y, w, h, std::max(0.f, r));
	nvgFillColor(vg, fill);
	nvgFill(vg);
	if (stroke.a > 0.f) {
		nvgStrokeWidth(vg, strokeW);
		nvgStrokeColor(vg, stroke);
		nvgStroke(vg);
	}
}


static void drawLine(NVGcontext* vg, float x1, float y1, float x2, float y2, NVGcolor color, float width = 1.f) {
	nvgBeginPath(vg);
	nvgMoveTo(vg, x1, y1);
	nvgLineTo(vg, x2, y2);
	nvgStrokeWidth(vg, width);
	nvgStrokeColor(vg, color);
	nvgStroke(vg);
}


static std::string trim(const std::string& s) {
	size_t a = s.find_first_not_of(" \t\r\n");
	if (a == std::string::npos)
		return "";
	size_t b = s.find_last_not_of(" \t\r\n");
	return s.substr(a, b - a + 1);
}


static std::string lowerStr(const std::string& s) {
	std::string r = s;
	std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) { return (char) std::tolower(c); });
	return r;
}


static bool sourceHasOnTick(const std::string& source) {
	return source.find("onTick") != std::string::npos;
}


static bool sourceHasBuildPanel(const std::string& source) {
	return source.find("buildPanel") != std::string::npos;
}


static std::string firstLineComment(const std::string& source) {
	size_t start = 0;
	int lines = 0;
	while (start < source.size() && lines < 12) {
		size_t end = source.find('\n', start);
		if (end == std::string::npos)
			end = source.size();
		std::string line = trim(source.substr(start, end - start));
		if (line.size() >= 2 && line[0] == '/' && line[1] == '/') {
			std::string text = trim(line.substr(2));
			if (!text.empty())
				return text;
		}
		else if (!line.empty()) {
			break;
		}
		start = end + 1;
		lines++;
	}
	return "";
}


static std::vector<std::string> wrapLines(NVGcontext* vg, const std::string& text, float fontSize, int weight,
                                          float maxW, int maxLines = 8) {
	std::vector<std::string> out;
	if (text.empty() || maxW <= 4.f || maxLines <= 0)
		return out;
	size_t lineStart = 0;
	while (lineStart <= text.size() && (int) out.size() < maxLines) {
		size_t lineEnd = text.find('\n', lineStart);
		if (lineEnd == std::string::npos)
			lineEnd = text.size();
		std::string line = text.substr(lineStart, lineEnd - lineStart);
		if (line.empty()) {
			out.push_back("");
		}
		else {
			std::string current;
			size_t i = 0;
			while (i < line.size()) {
				size_t sp = line.find(' ', i);
				if (sp == std::string::npos)
					sp = line.size();
				std::string word = line.substr(i, sp - i);
				std::string candidate = current.empty() ? word : current + " " + word;
				if (measureText(vg, candidate, fontSize, weight) <= maxW) {
					current = candidate;
				}
				else {
					if (!current.empty()) {
						out.push_back(current);
						if ((int) out.size() >= maxLines)
							break;
					}
					current = word;
					if (measureText(vg, current, fontSize, weight) > maxW)
						current = ellipsize(vg, current, fontSize, weight, maxW);
				}
				i = sp + 1;
			}
			if (!current.empty() && (int) out.size() < maxLines)
				out.push_back(current);
		}
		if (lineEnd == text.size())
			break;
		lineStart = lineEnd + 1;
	}
	if (lineStart < text.size() && !out.empty())
		out.back() = ellipsize(vg, out.back() + " …", fontSize, weight, maxW);
	return out;
}


static float clampFloat(float v, float lo, float hi) {
	return std::max(lo, std::min(hi, v));
}


////////////////////
// Preferences
////////////////////


static std::string prefsPath() {
	return asset::user("tools-prefs.json");
}


static std::vector<std::string> gRecentTools;
static bool gRecentLoaded = false;


static void loadRecent() {
	if (gRecentLoaded)
		return;
	gRecentLoaded = true;
	gRecentTools.clear();
	if (!system::isFile(prefsPath()) || system::getFileSize(prefsPath()) > 256u * 1024u)
		return;
	try {
		std::vector<uint8_t> data = system::readFile(prefsPath());
		std::string text(data.begin(), data.end());
		json_error_t jerr;
		json_t* root = json_loads(text.c_str(), 0, &jerr);
		if (root && json_is_object(root)) {
			json_t* arr = json_object_get(root, "recent");
			if (arr && json_is_array(arr)) {
				size_t n = json_array_size(arr);
				for (size_t i = 0; i < n && gRecentTools.size() < 12; i++) {
					json_t* v = json_array_get(arr, i);
					if (v && json_is_string(v))
						gRecentTools.push_back(json_string_value(v));
				}
			}
		}
		if (root)
			json_decref(root);
	}
	catch (...) {
	}
}


static void saveRecent() {
	json_t* root = json_object();
	json_t* arr = json_array();
	for (const std::string& name : gRecentTools)
		json_array_append_new(arr, json_string(name.c_str()));
	json_object_set_new(root, "recent", arr);
	char* dumped = json_dumps(root, JSON_COMPACT);
	json_decref(root);
	if (!dumped)
		return;
	try {
		std::string text(dumped);
		std::vector<uint8_t> data(text.begin(), text.end());
		system::writeFile(prefsPath(), data);
	}
	catch (...) {
	}
	free(dumped);
}


static void recordRecent(const std::string& name) {
	if (name.empty())
		return;
	loadRecent();
	gRecentTools.erase(std::remove(gRecentTools.begin(), gRecentTools.end(), name), gRecentTools.end());
	gRecentTools.insert(gRecentTools.begin(), name);
	if (gRecentTools.size() > 12)
		gRecentTools.resize(12);
	saveRecent();
}


////////////////////
// Snapshot
////////////////////


struct ToolItem {
	std::string name;
	std::string description;
	std::string tags;
	std::string path;
	std::string source;
	bool builtin = false;
	bool favorite = false;
	bool inPatch = false;
	bool patchEnabled = false;
	bool patchAutorun = false;
	bool sourceDiffers = false;
	bool hasOnTick = false;
	bool hasBuildPanel = false;
};


struct PatchScriptItem {
	std::string name;
	bool builtin = false;
	bool enabled = false;
	bool autorun = false;
	bool hasOnTick = false;
	bool userExists = false;
	bool sourceDiffers = false;
	int tickErrorCount = 0;
	std::string lastError;
	std::string userPath;
};


struct InterfaceItem {
	bool presentation = false;
	int64_t subpatchId = 0;
	std::string title;
	std::string subtitle;
	std::string error;
	bool active = false;
	bool openOnLoad = false;
};


struct Snapshot {
	std::vector<ToolItem> tools;
	std::vector<ToolItem> examples;
	std::vector<PatchScriptItem> patchScripts;
	std::vector<InterfaceItem> interfaces;
};


static Snapshot loadSnapshot() {
	Snapshot snap;
	Document* doc = (APP && APP->scene) ? APP->scene->document : NULL;
	json_t* metaJ = scriptrepo::metadata();
	auto metaFor = [&](const std::string& name) -> json_t* {
		json_t* obj = json_object_get(metaJ, name.c_str());
		return (obj && json_is_object(obj)) ? obj : NULL;
	};
	json_t* listJ = scriptrepo::list();
	for (const char* key : {"user", "examples"}) {
		json_t* arr = json_object_get(listJ, key);
		if (!arr || !json_is_array(arr))
			continue;
		bool builtin = std::strcmp(key, "examples") == 0;
		size_t n = std::min<size_t>(json_array_size(arr), 512u);
		for (size_t i = 0; i < n; i++) {
			json_t* e = json_array_get(arr, i);
			ToolItem t;
			t.name = getString(e, "name", "");
			t.path = getString(e, "path", "");
			t.builtin = builtin;
			std::string err;
			if (scriptrepo::read(t.name, &t.source, builtin, &err)) {
				t.hasOnTick = sourceHasOnTick(t.source);
				t.hasBuildPanel = sourceHasBuildPanel(t.source);
				t.description = firstLineComment(t.source);
			}
			if (json_t* meta = metaFor(t.name)) {
				std::string md = getString(meta, "description", "");
				if (!md.empty())
					t.description = md;
				t.tags = getString(meta, "tags", "");
				if (!builtin)
					t.favorite = getBool(meta, "favorite", false);
			}
			if (builtin)
				snap.examples.push_back(t);
			else
				snap.tools.push_back(t);
		}
	}
	json_decref(listJ);
	if (doc) {
		for (ScriptAttachment& s : doc->attachedScripts()) {
			PatchScriptItem p;
			p.name = s.name;
			p.builtin = s.builtin;
			p.enabled = s.enabled;
			p.autorun = s.autorun;
			p.hasOnTick = sourceHasOnTick(s.source) || s.hasOnTick;
			p.tickErrorCount = s.tickErrorCount;
			p.lastError = s.lastError;
			p.userExists = scriptrepo::exists(s.name, false);
			p.userPath = scriptrepo::userPathFor(s.name);
			if (p.userExists) {
				std::string source, err;
				if (scriptrepo::read(s.name, &source, false, &err))
					p.sourceDiffers = (source != s.source);
			}
			for (ToolItem& t : snap.tools) {
				if (t.name == s.name) {
					t.inPatch = true;
					t.patchEnabled = s.enabled;
					t.patchAutorun = s.autorun;
					t.sourceDiffers = p.sourceDiffers;
					break;
				}
			}
			snap.patchScripts.push_back(p);
		}
		subpatch::Info* pres = doc->presentationInfo();
		if (pres && (!pres->panelSource.empty() || pres->openOnLoad)) {
			InterfaceItem it;
			it.presentation = true;
			it.title = pres->panelName.empty() ? string::translate("Script.contextPresentation") : pres->panelName;
			it.subtitle = string::translate("Tools.kind.presentation");
			it.openOnLoad = pres->openOnLoad;
			it.active = presentationIsActive();
			if (doc->panels())
				it.error = doc->panels()->panelError(0);
			snap.interfaces.push_back(it);
		}
		subpatch::Manager& sm = subpatch::get();
		for (auto& pair : sm.subpatches) {
			const subpatch::Info& info = pair.second;
			if (info.panelSource.empty())
				continue;
			InterfaceItem it;
			it.presentation = false;
			it.subpatchId = info.id;
			it.title = info.panelName.empty() ? (info.name.empty() ? string::translate("Script.patchGroupPanel") : info.name) : info.panelName;
			it.subtitle = info.name.empty() ? string::translate("Script.patchGroupPanel")
				: string::f(string::translate("Tools.kind.group"), info.name.c_str());
			if (doc->panels())
				it.error = doc->panels()->panelError(info.id);
			snap.interfaces.push_back(it);
		}
	}
	json_decref(metaJ);
	return snap;
}


////////////////////
// Operations
////////////////////


struct RunResult {
	bool ok = false;
	std::string output;
	std::string error;
	long long ms = 0;
};


static RunResult runToolItem(const ToolItem& t, bool builtin) {
	RunResult r;
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc) {
		r.error = string::translate("Tools.error.noDocument");
		return r;
	}
	std::string source = t.source, err;
	if (source.empty() && !scriptrepo::read(t.name, &source, builtin, &err)) {
		r.error = err;
		return r;
	}
	auto t0 = std::chrono::steady_clock::now();
	bool ok = doc->runScript(source, scriptrepo::normalizeName(t.name), "script", true, &r.output, &r.error, 1500);
	r.ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	r.ok = ok;
	if (ok) {
		recordRecent(t.name);
	}
	return r;
}


static bool enablePatchAttachment(int index, std::string* out, std::string* err) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc || index < 0 || index >= (int) doc->attachedScripts().size()) {
		if (err)
			*err = string::translate("Tools.error.scriptNotAttached");
		return false;
	}
	ScriptAttachment& s = doc->attachedScripts()[index];
	if (s.enabled) {
		if (out)
			*out = "";
		return true;
	}
	std::string runOut, runErr;
	bool ok = doc->runScript(s.source, s.name, "script", false, &runOut, &runErr, 1500);
	if (out)
		*out = runOut;
	if (!ok) {
		s.enabled = false;
		s.lastError = runErr.empty() ? string::translate("Script.toolRunFailed") : runErr;
		if (err)
			*err = s.lastError;
		return false;
	}
	s.enabled = true;
	s.tickErrorCount = 0;
	s.lastError.clear();
	return true;
}


static int attachmentIndex(Document* doc, const std::string& name) {
	if (!doc)
		return -1;
	for (int i = 0; i < (int) doc->attachedScripts().size(); i++) {
		if (doc->attachedScripts()[i].name == name)
			return i;
	}
	return -1;
}


static bool ensureToolActive(const std::string& rawName, bool builtin, std::string* createdOut, std::string* out, std::string* err) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc) {
		if (err)
			*err = string::translate("Tools.error.noDocument");
		return false;
	}
	std::string name = scriptrepo::normalizeName(rawName);
	bool ex = builtin;
	if (ex) {
		std::string created;
		if (!scriptrepo::duplicate(name, true, &created, err))
			return false;
		name = created;
		ex = false;
		if (createdOut)
			*createdOut = created;
	}
	int idx = attachmentIndex(doc, name);
	if (idx >= 0) {
		if (doc->attachedScripts()[idx].enabled) {
			if (out)
				*out = "";
			recordRecent(name);
			return true;
		}
		bool ok = enablePatchAttachment(idx, out, err);
		if (ok)
			recordRecent(name);
		return ok;
	}
	std::string source, readErr;
	if (!scriptrepo::read(name, &source, false, &readErr)) {
		if (err)
			*err = readErr;
		return false;
	}
	doc->attachScript(name, source, false, false);
	idx = attachmentIndex(doc, name);
	bool ok = enablePatchAttachment(idx, out, err);
	if (ok)
		recordRecent(name);
	return ok;
}


static bool togglePatchAttachment(const std::string& name, std::string* out, std::string* err) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	int idx = attachmentIndex(doc, name);
	if (idx < 0)
		return ensureToolActive(name, false, NULL, out, err);
	ScriptAttachment& s = doc->attachedScripts()[idx];
	if (s.enabled) {
		s.enabled = false;
		s.lastError.clear();
		return true;
	}
	bool ok = enablePatchAttachment(idx, out, err);
	if (ok)
		recordRecent(name);
	return ok;
}


static bool togglePatchTick(const std::string& name, std::string* out, std::string* err) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	int idx = attachmentIndex(doc, name);
	if (idx < 0) {
		if (err)
			*err = string::translate("Script.attachedNotFound");
		return false;
	}
	ScriptAttachment& s = doc->attachedScripts()[idx];
	if (s.autorun) {
		s.autorun = false;
		return true;
	}
	if (!sourceHasOnTick(s.source) && !s.hasOnTick) {
		if (err)
			*err = string::translate("Script.attachmentNoOnTick");
		return false;
	}
	if (!s.enabled) {
		if (!enablePatchAttachment(idx, out, err))
			return false;
	}
	if (idx < (int) doc->attachedScripts().size()) {
		doc->attachedScripts()[idx].autorun = true;
		doc->attachedScripts()[idx].lastError.clear();
	}
	return true;
}


static bool syncPatchAttachment(const std::string& name, std::string* err) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	int idx = attachmentIndex(doc, name);
	if (idx < 0) {
		if (err)
			*err = string::translate("Script.attachedNotFound");
		return false;
	}
	std::string source, readErr;
	if (!scriptrepo::read(name, &source, false, &readErr)) {
		if (err)
			*err = readErr;
		return false;
	}
	ScriptAttachment& s = doc->attachedScripts()[idx];
	s.source = source;
	s.builtin = false;
	s.hasOnTick = sourceHasOnTick(source);
	s.tickErrorCount = 0;
	s.lastError.clear();
	return true;
}


static bool savePatchCopyAsTool(const std::string& name, std::string* createdOut, std::string* err) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	int idx = attachmentIndex(doc, name);
	if (idx < 0) {
		if (err)
			*err = string::translate("Script.attachedNotFound");
		return false;
	}
	std::string created;
	if (!scriptrepo::writeNewTool(name, doc->attachedScripts()[idx].source, &created, err))
		return false;
	ScriptAttachment& s = doc->attachedScripts()[idx];
	s.name = created;
	s.builtin = false;
	s.lastError.clear();
	if (createdOut)
		*createdOut = created;
	return true;
}


static bool removePatchScript(const std::string& name) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	return doc && doc->detachScript(name);
}


////////////////////
// Toast feedback
////////////////////


struct ToolsToast;
static ToolsToast* gToasts = NULL;


struct ToolsToast : widget::OpaqueWidget {
	std::string title;
	std::string detail;
	bool error = false;
	double endTime = 0.0;
	float height = 48.f;


	ToolsToast(const std::string& title_, const std::string& detail_, bool error_) {
		title = title_;
		detail = detail_;
		error = error_;
		endTime = system::getTime() + (error ? 6.0 : 3.8);
	}

	~ToolsToast() override {
		if (gToasts == this)
			gToasts = NULL;
	}

	void updateGeometry() {
		if (!APP || !APP->window)
			return;
		NVGcontext* vg = APP->window->vg;
		if (!vg)
			return;
		float maxW = 360.f;
		std::vector<std::string> lines = wrapLines(vg, detail, 11.f, FONT_REGULAR, maxW - 28.f, 4);
		height = 34.f + lines.size() * 15.f;
		box.size = math::Vec(maxW, height);
		if (parent) {
			math::Vec ps = parent->box.size;
			box.pos = math::Vec((ps.x - box.size.x) * 0.5f, std::max(40.f, ps.y - 64.f - box.size.y));
		}
	}

	void step() override {
		updateGeometry();
		if (system::getTime() >= endTime)
			requestDelete();
		Widget::step();
	}

	void draw(const DrawArgs& args) override {
		const ToolsPalette& p = getPalette();
		NVGcontext* vg = args.vg;
		float w = box.size.x;
		float h = box.size.y;
		NVGcolor accent = error ? p.danger : p.success;
		ui::style::drawShadow(vg, math::Rect(0.f, 0.f, w, h), 7.f, p.shadow);
		drawRoundRect(vg, 0.5f, 0.5f, w - 1.f, h - 1.f, 7.f, p.panel, error ? color::alpha(p.danger, 0.55f) : p.panelBorder);
		drawRoundRect(vg, 0.f, 0.f, 4.f, h, 2.f, accent);
		drawText(vg, ellipsize(vg, title, 12.5f, FONT_SEMIBOLD, w - 28.f), 14.f, 17.f, 12.5f, FONT_SEMIBOLD,
			error ? p.danger : p.text);
		std::vector<std::string> lines = wrapLines(vg, detail, 11.f, FONT_REGULAR, w - 28.f, 4);
		for (size_t i = 0; i < lines.size(); i++)
			drawText(vg, lines[i], 14.f, 34.f + i * 15.f, 11.f, FONT_REGULAR, error ? p.danger : p.muted);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			requestDelete();
			e.consume(this);
		}
	}
};


static void showToast(const std::string& title, const std::string& detail, bool error = false) {
	if (!APP || !APP->scene)
		return;
	if (gToasts) {
		gToasts->requestDelete();
		gToasts = NULL;
	}
	ToolsToast* toast = new ToolsToast(title, detail, error);
	gToasts = toast;
	APP->scene->addChild(toast);
}


static void logConsole(const std::string& text, bool error = false) {
	if (text.empty())
		return;
	scriptPanelLogMessage(text, error);
}


static std::string summarizeErr(const std::string& err) {
	return err.empty() ? string::translate("Script.toolRunFailed") : err;
}


static std::string runFeedbackDetail(const RunResult& r) {
	std::string detail = r.output;
	if (!r.ok) {
		if (!detail.empty())
			detail += "\n";
		detail += summarizeErr(r.error);
	}
	return detail;
}


////////////////////
// Launcher / Manager controls
////////////////////


struct ToolsTextField : ui::TextField {
	std::function<void()> onChanged;
	std::function<bool(const SelectKeyEvent&)> onSpecialKey;
	float fontSize = 12.5f;

	ToolsTextField() {
		box.size.y = 32.f;
	}

	int getTextPosition(math::Vec mousePos) override {
		if (!APP || !APP->window)
			return 0;
		NVGcontext* vg = APP->window->vg;
		float visibleW = std::max(0.f, box.size.x - 20.f);
		int cursorDisplay = (int) math::clamp((float) cursor, 0.f, (float) text.size());
		float cursorX = measureText(vg, text.substr(0, cursorDisplay), fontSize, FONT_MEDIUM);
		float shift = std::max(0.f, cursorX - visibleW);
		float x = mousePos.x - 10.f + shift;
		int bestPos = 0;
		float bestDist = std::fabs(x);
		size_t bytePos = 0;
		while (bytePos < text.size()) {
			size_t next = string::UTF8NextCodepoint(text, bytePos);
			if (next <= bytePos)
				break;
			float w = measureText(vg, text.substr(0, std::min(next, text.size())), fontSize, FONT_MEDIUM);
			float dist = std::fabs(x - w);
			if (dist < bestDist) {
				bestDist = dist;
				bestPos = (int) next;
			}
			bytePos = next;
		}
		return bestPos;
	}

	void draw(const DrawArgs& args) override {
		const ToolsPalette& p = getPalette();
		NVGcontext* vg = args.vg;
		bool selected = APP && APP->event && APP->event->selectedWidget == this;
		bool hover = APP && APP->event && APP->event->hoveredWidget == this;
		NVGcolor border = selected ? p.accent : (hover ? p.muted : p.controlBorder);
		drawRoundRect(vg, 0.5f, 0.5f, std::max(0.f, box.size.x - 1.f), std::max(0.f, box.size.y - 1.f), 5.f,
			p.controlBg, border, selected ? 1.4f : 1.f);
		float innerX = 10.f;
		float visibleW = std::max(0.f, box.size.x - 20.f);
		float textY = box.size.y * 0.5f;
		int cursorDisplay = (int) math::clamp((float) cursor, 0.f, (float) text.size());
		int begin = std::min(cursor, selection);
		int end = std::max(cursor, selection);
		begin = (int) math::clamp((float) begin, 0.f, (float) text.size());
		end = (int) math::clamp((float) end, 0.f, (float) text.size());
		float cursorX = measureText(vg, text.substr(0, cursorDisplay), fontSize, FONT_MEDIUM);
		float shift = std::max(0.f, cursorX - visibleW);
		nvgSave(vg);
		nvgScissor(vg, 2.f, 1.f, std::max(0.f, box.size.x - 4.f), std::max(0.f, box.size.y - 2.f));
		if (text.empty()) {
			drawText(vg, placeholder, innerX, textY, fontSize, FONT_REGULAR, color::alpha(p.muted, 0.85f));
		}
		else {
			if (end > begin) {
				float sx0 = innerX + measureText(vg, text.substr(0, begin), fontSize, FONT_MEDIUM) - shift;
				float sx1 = innerX + measureText(vg, text.substr(0, end), fontSize, FONT_MEDIUM) - shift;
				nvgBeginPath(vg);
				nvgRect(vg, sx0, 5.f, std::max(1.f, sx1 - sx0), box.size.y - 10.f);
				nvgFillColor(vg, color::alpha(p.accent, 0.30f));
				nvgFill(vg);
			}
			int font = ui::style::fontId(vg, FONT_MEDIUM);
			if (font >= 0) {
				nvgFontFaceId(vg, font);
				nvgFontSize(vg, fontSize);
				nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
				nvgFillColor(vg, p.text);
				nvgText(vg, innerX - shift, textY, text.c_str(), NULL);
			}
			if (selected) {
				double t = std::fmod(system::getTime(), 1.0);
				if (t < 0.55) {
					float cx = innerX + cursorX - shift;
					nvgBeginPath(vg);
					nvgRect(vg, cx, 6.f, 1.5f, box.size.y - 12.f);
					nvgFillColor(vg, p.accent);
					nvgFill(vg);
				}
			}
		}
		nvgRestore(vg);
	}

	void onChange(const ChangeEvent& e) override {
		if (onChanged)
			onChanged();
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			if (onSpecialKey && onSpecialKey(e)) {
				e.consume(this);
				return;
			}
		}
		ui::TextField::onSelectKey(e);
	}
};


enum class ButtonStyle {
	Secondary,
	Primary,
	Active,
	Danger,
	Ghost,
};


static float buttonWidth(NVGcontext* vg, const std::string& label, const char* icon = "") {
	bool hasIcon = icon && *icon;
	return std::max(44.f, measureText(vg, label, 11.5f, FONT_MEDIUM) + (hasIcon ? 38.f : 22.f));
}


static void drawToolsButton(NVGcontext* vg, const math::Rect& r, const std::string& label, const char* icon,
                            ButtonStyle style, bool hover, bool enabled = true) {
	const ToolsPalette& p = getPalette();
	NVGcolor bg = p.controlBg;
	NVGcolor border = p.controlBorder;
	NVGcolor fg = p.text;
	if (!enabled) {
		bg = color::alpha(p.controlBg, 0.55f);
		border = color::alpha(p.controlBorder, 0.55f);
		fg = color::alpha(p.muted, 0.55f);
	}
	else if (style == ButtonStyle::Primary) {
		bg = hover ? color::lerp(p.accent, p.text, 0.14f) : p.accent;
		border = p.accent;
		fg = p.accentText;
	}
	else if (style == ButtonStyle::Active) {
		bg = p.accentSoft;
		border = color::alpha(p.accent, 0.55f);
		fg = p.text;
	}
	else if (style == ButtonStyle::Danger) {
		bg = hover ? color::alpha(p.danger, 0.16f) : color::alpha(p.danger, 0.f);
		border = color::alpha(p.danger, hover ? 0.45f : 0.2f);
		fg = p.danger;
	}
	else if (style == ButtonStyle::Ghost) {
		bg = hover ? color::alpha(p.text, 0.10f) : color::alpha(p.text, 0.f);
		border = color::alpha(p.text, 0.f);
		fg = hover ? p.text : p.muted;
	}
	else {
		bg = hover ? p.controlHover : p.controlBg;
		border = hover ? p.muted : p.controlBorder;
	}
	drawRoundRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, std::max(0.f, r.size.x - 1.f), std::max(0.f, r.size.y - 1.f), 5.f, bg, border);
	float cy = r.pos.y + r.size.y * 0.5f;
	bool hasIcon = icon && *icon;
	if (hasIcon) {
		drawIcon(vg, icon, math::Vec(r.pos.x + 10.f, cy - 7.f), 14.f, fg);
		drawText(vg, ellipsize(vg, label, 11.5f, FONT_MEDIUM, std::max(8.f, r.size.x - 34.f)), r.pos.x + 29.f, cy, 11.5f, FONT_MEDIUM, fg);
	}
	else {
		drawText(vg, ellipsize(vg, label, 11.5f, FONT_MEDIUM, std::max(8.f, r.size.x - 14.f)), r.pos.x + r.size.x * 0.5f, cy, 11.5f, FONT_MEDIUM, fg,
			NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	}
}


static float drawChip(NVGcontext* vg, const std::string& label, float x, float cy, NVGcolor color) {
	const ToolsPalette& p = getPalette();
	float w = measureText(vg, label, 10.f, FONT_SEMIBOLD) + 14.f;
	drawRoundRect(vg, x, cy - 9.f, w, 18.f, 9.f, color::alpha(color, 0.14f), color::alpha(color, 0.35f));
	drawText(vg, label, x + w * 0.5f, cy, 10.f, FONT_SEMIBOLD, color, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	return w;
}


} // namespace (anonymous)




std::vector<ToolSummary> listTools() {
	Snapshot snap = loadSnapshot();
	std::vector<ToolSummary> out;
	for (const ToolItem& t : snap.tools) {
		ToolSummary s;
		s.name = t.name;
		s.description = t.description;
		s.builtin = false;
		s.favorite = t.favorite;
		s.inPatch = t.inPatch;
		s.patchEnabled = t.patchEnabled;
		out.push_back(s);
	}
	for (const ToolItem& t : snap.examples) {
		ToolSummary s;
		s.name = t.name;
		s.description = t.description;
		s.builtin = true;
		s.favorite = false;
		s.inPatch = false;
		s.patchEnabled = false;
		out.push_back(s);
	}
	return out;
}


std::vector<std::string> recentTools() {
	loadRecent();
	return gRecentTools;
}


void recordRecentTool(const std::string& name) {
	recordRecent(name);
}


namespace {


////////////////////
// Tools manager
////////////////////


enum class SelKind {
	None,
	Tool,
	Example,
	PatchScript,
	Presentation,
	Group,
};


enum class UiAct {
	None,
	Close,
	Page,
	Select,
	FavoritesToggle,
	NewTool,
	ImportTool,
	BrowseTools,
	OpenEditor,
	Run,
	Test,
	UsePatch,
	ToggleActive,
	ToggleTick,
	SyncPatch,
	Duplicate,
	Favorite,
	Export,
	Rename,
	EditDesc,
	EditTags,
	Reveal,
	Delete,
	UsePresentation,
	SaveCopyAsTool,
	RemovePatch,
	EditInterface,
	Designer,
	TogglePresentation,
	OpenExamples,
	OpenConsole,
};


struct UiHit {
	math::Rect r;
	UiAct act = UiAct::None;
	int arg = 0;
	SelKind kind = SelKind::None;
	std::string key;
};


struct ManagerRow {
	bool header;
	SelKind kind;
	std::string key;
	int index;
	std::string headerText;
};


struct ManagerLayout {
	float sidebarW = 190.f;
	float headerH = 56.f;
	math::Rect content;
	math::Rect search;
	math::Rect favBtn;
	math::Rect action1;
	math::Rect action2;
	math::Rect list;
	math::Rect detail;
};


struct BrowseFilter {
	SelKind kind = SelKind::None;
	std::string key;
};


static bool matchesQuery(const std::string& hay, const std::vector<std::string>& tokens) {
	if (tokens.empty())
		return true;
	std::string low = lowerStr(hay);
	for (const std::string& tok : tokens)
		if (low.find(tok) == std::string::npos)
			return false;
	return true;
}


static std::vector<std::string> splitQuery(const std::string& query) {
	std::vector<std::string> tokens;
	std::string low = lowerStr(trim(query));
	size_t i = 0;
	while (i < low.size()) {
		while (i < low.size() && low[i] == ' ')
			i++;
		size_t j = i;
		while (j < low.size() && low[j] != ' ')
			j++;
		if (j > i)
			tokens.push_back(low.substr(i, j - i));
		i = j;
	}
	return tokens;
}


struct ToolsPanel : widget::OpaqueWidget {
	int page = 0;
	ToolsTextField* searchField = NULL;
	std::string searchText;
	bool favoritesOnly = false;
	Snapshot snapshot;
	std::vector<ManagerRow> rows;
	SelKind selKind = SelKind::None;
	std::string selKey;
	double lastRefresh = -100.0;
	float scrollY = 0.f;
	bool ensureVisible = true;
	bool focusedOnce = false;
	std::string feedbackTitle;
	std::string feedbackDetail;
	bool feedbackError = false;
	std::vector<UiHit> hits;
	ManagerLayout layout;

	ToolsPanel(int initialPage) {
		page = math::clamp(initialPage, 0, 2);
		searchField = new ToolsTextField;
		searchField->placeholder = string::translate("Script.toolsSearchPlaceholder");
		searchField->fontSize = 12.5f;
		addChild(searchField);
		searchField->onChanged = [this]() {
			searchText = trim(searchField->getText());
			rebuildRows(true);
			ensureVisible = true;
		};
		searchField->onSpecialKey = [this](const SelectKeyEvent& e) -> bool {
			if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
				closeSelf();
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_UP)) {
				moveSelection(-1);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_DOWN)) {
				moveSelection(1);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_PAGE_UP)) {
				moveSelection(-7);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_PAGE_DOWN)) {
				moveSelection(7);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_HOME)) {
				selectEdge(false);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_END)) {
				selectEdge(true);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER)) {
				activatePrimary();
				return true;
			}
			return false;
		};
		reload(NULL, NULL, false);
		if (APP && APP->event)
			APP->event->setSelectedWidget(searchField);
	}

	void closeSelf() {
		if (parent)
			parent->requestDelete();
	}

	ManagerLayout computeLayout(float w, float h, NVGcontext* vg) {
		ManagerLayout l;
		l.sidebarW = 190.f;
		l.headerH = 56.f;
		l.content = math::Rect(l.sidebarW, l.headerH, std::max(0.f, w - l.sidebarW), std::max(0.f, h - l.headerH));
		float pad = 18.f;
		float top = l.headerH + 14.f;
		float bh = 32.f;
		float contentW = l.content.size.x;
		float right = l.content.pos.x + contentW - pad;
		auto placeRight = [&](const std::string& label, const char* icon, math::Rect& out) {
			float bw = buttonWidth(vg, label, icon);
			out = math::Rect(right - bw, top, bw, bh);
			right -= bw + 8.f;
		};
		if (page == 0) {
			placeRight(string::translate("Script.toolsImport"), "download", l.action2);
			placeRight(string::translate("Script.toolsNew"), "file-plus", l.action1);
		}
		else if (page == 1) {
			placeRight(string::translate("Tools.action.examplesFolder"), "folder-open", l.action1);
		}
		else {
			placeRight(string::translate("Tools.action.browseTools"), "library", l.action1);
		}
		float searchW = std::max(120.f, std::min(320.f, right - (l.content.pos.x + pad) - 110.f));
		l.search = math::Rect(l.content.pos.x + pad, top, searchW, bh);
		if (page == 0) {
			float fw = buttonWidth(vg, string::translate("Script.toolsFavorites"), "star");
			l.favBtn = math::Rect(l.search.pos.x + l.search.size.x + 8.f, top, fw, bh);
		}
		float listTop = top + bh + 14.f;
		float regionH = std::max(80.f, h - listTop - 16.f);
		float regionW = std::max(120.f, contentW - pad * 2.f);
		float splitGap = 14.f;
		float listW = std::max(220.f, (regionW - splitGap) * 0.44f);
		if (listW > regionW - 220.f)
			listW = std::max(160.f, regionW - 220.f - splitGap);
		l.list = math::Rect(l.content.pos.x + pad, listTop, listW, regionH);
		l.detail = math::Rect(l.list.pos.x + l.list.size.x + splitGap, listTop,
			std::max(160.f, regionW - listW - splitGap), regionH);
		return l;
	}

	void step() override {
		if (!APP || !APP->window)
			return;
		NVGcontext* vg = APP->window->vg;
		if (parent) {
			math::Vec ps = parent->box.size;
			float w = std::min(1060.f, std::max(560.f, ps.x - 100.f));
			w = std::min(w, std::max(320.f, ps.x - 20.f));
			float h = std::min(680.f, std::max(440.f, ps.y - 100.f));
			h = std::min(h, std::max(320.f, ps.y - 20.f));
			box.size = math::Vec(w, h);
			box.pos = math::Vec((ps.x - w) * 0.5f, (ps.y - h) * 0.5f);
		}
		layout = computeLayout(box.size.x, box.size.y, vg);
		searchField->box.pos = layout.search.pos;
		searchField->box.size = layout.search.size;
		if (page == 2)
			searchField->placeholder = string::translate("Tools.searchPatch");
		else if (page == 1)
			searchField->placeholder = string::translate("Tools.searchExamples");
		else
			searchField->placeholder = string::translate("Script.toolsSearchPlaceholder");
		if (!focusedOnce) {
			focusedOnce = true;
			if (APP->event)
				APP->event->setSelectedWidget(searchField);
		}
		double now = system::getTime();
		if (now - lastRefresh >= 0.5) {
			lastRefresh = now;
			reload(&selKind, &selKey, false);
		}
		Widget::step();
	}

	bool isSelectable(const ManagerRow& r) const {
		return !r.header && r.kind != SelKind::None;
	}

	void rebuildRows(bool resetSelection) {
		rows.clear();
		std::vector<std::string> tokens = splitQuery(searchText);
		if (page == 0) {
			for (int i = 0; i < (int) snapshot.tools.size(); i++) {
				const ToolItem& t = snapshot.tools[i];
				if (favoritesOnly && !t.favorite)
					continue;
				if (!matchesQuery(t.name + " " + t.description + " " + t.tags, tokens))
					continue;
				rows.push_back(ManagerRow{false, SelKind::Tool, t.name, i, ""});
			}
			std::stable_sort(rows.begin(), rows.end(), [&](const ManagerRow& a, const ManagerRow& b) {
				const ToolItem& ta = snapshot.tools[a.index];
				const ToolItem& tb = snapshot.tools[b.index];
				if (ta.favorite != tb.favorite)
					return ta.favorite > tb.favorite;
				return ta.name < tb.name;
			});
		}
		else if (page == 1) {
			for (int i = 0; i < (int) snapshot.examples.size(); i++) {
				const ToolItem& t = snapshot.examples[i];
				if (!matchesQuery(t.name + " " + t.description + " " + t.tags, tokens))
					continue;
				rows.push_back(ManagerRow{false, SelKind::Example, t.name, i, ""});
			}
		}
		else {
			rows.push_back(ManagerRow{true, SelKind::None, "", -1, string::translate("Tools.patchScripts")});
			int scripts = 0;
			for (int i = 0; i < (int) snapshot.patchScripts.size(); i++) {
				const PatchScriptItem& p = snapshot.patchScripts[i];
				if (!matchesQuery(p.name + " " + p.lastError, tokens))
					continue;
				rows.push_back(ManagerRow{false, SelKind::PatchScript, p.name, i, ""});
				scripts++;
			}
			if (scripts == 0)
				rows.push_back(ManagerRow{false, SelKind::None, "", -1, string::translate("Script.patchNoScripts")});
			rows.push_back(ManagerRow{true, SelKind::None, "", -1, string::translate("Script.patchInterfacesHeader")});
			int interfaces = 0;
			for (int i = 0; i < (int) snapshot.interfaces.size(); i++) {
				const InterfaceItem& it = snapshot.interfaces[i];
				std::string key = it.presentation ? std::string("presentation") : std::to_string((long long) it.subpatchId);
				if (!matchesQuery(it.title + " " + it.subtitle + " " + it.error, tokens))
					continue;
				rows.push_back(ManagerRow{false, it.presentation ? SelKind::Presentation : SelKind::Group, key, i, ""});
				interfaces++;
			}
			if (interfaces == 0)
				rows.push_back(ManagerRow{false, SelKind::None, "", -1, string::translate("Script.patchNoInterfaces")});
		}
		if (resetSelection)
			selKind = SelKind::None, selKey.clear();
		if (!selectKey(selKind, selKey)) {
			if (resetSelection || !findKeyInRows(selKind, selKey))
				selectFirst();
		}
		syncFeedbackVisibility();
	}

	bool findKeyInRows(SelKind kind, const std::string& key) const {
		for (const ManagerRow& r : rows) {
			if (isSelectable(r) && r.kind == kind && r.key == key)
				return true;
		}
		return false;
	}

	bool selectKey(SelKind kind, const std::string& key) {
		if (kind == SelKind::None || key.empty())
			return false;
		for (const ManagerRow& r : rows) {
			if (isSelectable(r) && r.kind == kind && r.key == key) {
				selKind = kind;
				selKey = key;
				return true;
			}
		}
		return false;
	}

	void selectFirst() {
		selKind = SelKind::None;
		selKey.clear();
		for (const ManagerRow& r : rows) {
			if (isSelectable(r)) {
				selKind = r.kind;
				selKey = r.key;
				break;
			}
		}
		ensureVisible = true;
	}

	void selectEdge(bool end) {
		for (int i = end ? (int) rows.size() - 1 : 0; end ? i >= 0 : i < (int) rows.size(); i += end ? -1 : 1) {
			if (isSelectable(rows[i])) {
				selKind = rows[i].kind;
				selKey = rows[i].key;
				ensureVisible = true;
				return;
			}
		}
	}

	void moveSelection(int delta) {
		if (rows.empty())
			return;
		std::vector<int> selectable;
		int current = -1;
		for (int i = 0; i < (int) rows.size(); i++) {
			if (!isSelectable(rows[i]))
				continue;
			if (rows[i].kind == selKind && rows[i].key == selKey)
				current = (int) selectable.size();
			selectable.push_back(i);
		}
		if (selectable.empty())
			return;
		if (current < 0)
			current = delta >= 0 ? 0 : (int) selectable.size() - 1;
		else
			current = math::clamp(current + delta, 0, (int) selectable.size() - 1);
		const ManagerRow& r = rows[selectable[current]];
		selKind = r.kind;
		selKey = r.key;
		ensureVisible = true;
		syncFeedbackVisibility();
	}

	void clearFeedback() {
		feedbackTitle.clear();
		feedbackDetail.clear();
		feedbackError = false;
	}

	void setFeedback(const std::string& title, const std::string& detail, bool error) {
		feedbackTitle = title;
		feedbackDetail = detail;
		feedbackError = error;
	}

	void syncFeedbackVisibility() {
		// Feedback is tied to the current selection; changing rows drops stale text.
	}

	void reload(const SelKind* wantedKind, const std::string* wantedKey, bool resetSel = true) {
		SelKind keepKind = wantedKind ? *wantedKind : selKind;
		std::string keepKey = wantedKey ? *wantedKey : selKey;
		snapshot = loadSnapshot();
		rows.clear();
		std::vector<std::string> tokens = splitQuery(searchText);
		if (page == 0) {
			for (int i = 0; i < (int) snapshot.tools.size(); i++) {
				const ToolItem& t = snapshot.tools[i];
				if (favoritesOnly && !t.favorite)
					continue;
				if (!matchesQuery(t.name + " " + t.description + " " + t.tags, tokens))
					continue;
				rows.push_back(ManagerRow{false, SelKind::Tool, t.name, i, ""});
			}
			std::stable_sort(rows.begin(), rows.end(), [&](const ManagerRow& a, const ManagerRow& b) {
				const ToolItem& ta = snapshot.tools[a.index];
				const ToolItem& tb = snapshot.tools[b.index];
				if (ta.favorite != tb.favorite)
					return ta.favorite > tb.favorite;
				return ta.name < tb.name;
			});
		}
		else if (page == 1) {
			for (int i = 0; i < (int) snapshot.examples.size(); i++) {
				const ToolItem& t = snapshot.examples[i];
				if (!matchesQuery(t.name + " " + t.description + " " + t.tags, tokens))
					continue;
				rows.push_back(ManagerRow{false, SelKind::Example, t.name, i, ""});
			}
		}
		else {
			rows.push_back(ManagerRow{true, SelKind::None, "", -1, string::translate("Tools.patchScripts")});
			int scripts = 0;
			for (int i = 0; i < (int) snapshot.patchScripts.size(); i++) {
				const PatchScriptItem& p = snapshot.patchScripts[i];
				if (!matchesQuery(p.name + " " + p.lastError, tokens))
					continue;
				rows.push_back(ManagerRow{false, SelKind::PatchScript, p.name, i, ""});
				scripts++;
			}
			if (scripts == 0)
				rows.push_back(ManagerRow{false, SelKind::None, "", -1, string::translate("Script.patchNoScripts")});
			rows.push_back(ManagerRow{true, SelKind::None, "", -1, string::translate("Script.patchInterfacesHeader")});
			int interfaces = 0;
			for (int i = 0; i < (int) snapshot.interfaces.size(); i++) {
				const InterfaceItem& it = snapshot.interfaces[i];
				std::string key = it.presentation ? std::string("presentation") : std::to_string((long long) it.subpatchId);
				if (!matchesQuery(it.title + " " + it.subtitle + " " + it.error, tokens))
					continue;
				rows.push_back(ManagerRow{false, it.presentation ? SelKind::Presentation : SelKind::Group, key, i, ""});
				interfaces++;
			}
			if (interfaces == 0)
				rows.push_back(ManagerRow{false, SelKind::None, "", -1, string::translate("Script.patchNoInterfaces")});
		}
		if (!selectKey(keepKind, keepKey)) {
			if (resetSel || !findKeyInRows(keepKind, keepKey))
				selectFirst();
		}
	}

	void setPage(int p) {
		p = math::clamp(p, 0, 2);
		if (p == page)
			return;
		page = p;
		selKind = SelKind::None;
		selKey.clear();
		scrollY = 0;
		clearFeedback();
		reload(NULL, NULL, true);
		if (searchField && APP && APP->event)
			APP->event->setSelectedWidget(searchField);
	}

	const ToolItem* selectedTool() const {
		if (selKind == SelKind::Tool) {
			for (const ToolItem& t : snapshot.tools)
				if (t.name == selKey)
					return &t;
		}
		else if (selKind == SelKind::Example) {
			for (const ToolItem& t : snapshot.examples)
				if (t.name == selKey)
					return &t;
		}
		return NULL;
	}

	const PatchScriptItem* selectedPatchScript() const {
		if (selKind != SelKind::PatchScript)
			return NULL;
		for (const PatchScriptItem& p : snapshot.patchScripts)
			if (p.name == selKey)
				return &p;
		return NULL;
	}

	const InterfaceItem* selectedInterface() const {
		if (selKind != SelKind::Presentation && selKind != SelKind::Group)
			return NULL;
		for (const InterfaceItem& it : snapshot.interfaces) {
			std::string key = it.presentation ? std::string("presentation") : std::to_string((long long) it.subpatchId);
			if (key == selKey)
				return &it;
		}
		return NULL;
	}

	void activatePrimary() {
		if (selKind == SelKind::Tool) {
			closeSelf();
			scriptPanelOpenScript(selKey);
		}
		else if (selKind == SelKind::Example) {
			std::string created, err;
			if (scriptrepo::duplicate(selKey, true, &created, &err)) {
				setPage(0);
				reload(NULL, NULL, true);
				if (selectKey(SelKind::Tool, created))
					selKind = SelKind::Tool, selKey = created;
				ensureVisible = true;
				setFeedback(string::f(string::translate("Script.toolsCreated"), created.c_str()), "", false);
			}
			else {
				setFeedback(string::translate("Script.toolsImportFailed"), summarizeErr(err), true);
			}
		}
		else if (selKind == SelKind::PatchScript) {
			const PatchScriptItem* p = selectedPatchScript();
			if (p && p->userExists) {
				closeSelf();
				scriptPanelOpenScript(p->name);
			}
			else {
				std::string created, err;
				if (savePatchCopyAsTool(selKey, &created, &err)) {
					setPage(0);
					reload(NULL, NULL, true);
					selectKey(SelKind::Tool, created);
					ensureVisible = true;
					setFeedback(string::f(string::translate("Script.patchCopiedToTool"), created.c_str()), "", false);
				}
				else {
					setFeedback(string::translate("Script.toolsImportFailed"), summarizeErr(err), true);
				}
			}
		}
		else if (selKind == SelKind::Presentation || selKind == SelKind::Group) {
			const InterfaceItem* it = selectedInterface();
			if (it) {
				bool pres = it->presentation;
				int64_t id = it->subpatchId;
				closeSelf();
				scriptPanelOpenPanelSource(pres, id);
			}
		}
	}

	void applyAction(const UiHit& h) {
		const ToolsPalette& p = getPalette();
		(void) p;
		switch (h.act) {
			case UiAct::Close:
				closeSelf();
				break;
			case UiAct::Page:
				setPage(h.arg);
				break;
			case UiAct::Select:
				selKind = h.kind;
				selKey = h.key;
				ensureVisible = true;
				clearFeedback();
				break;
			case UiAct::FavoritesToggle:
				favoritesOnly = !favoritesOnly;
				reload(NULL, NULL, true);
				break;
			case UiAct::NewTool:
				closeSelf();
				scriptPanelNewTool();
				break;
			case UiAct::ImportTool: {
				osdialog_filters* filters = osdialog_filters_parse("AngelScript (.as):as");
				char* pathC = osdialog_file(OSDIALOG_OPEN, scriptrepo::userDir().c_str(), NULL, filters);
				if (filters)
					osdialog_filters_free(filters);
				if (!pathC)
					break;
				std::string path = pathC;
				std::free(pathC);
				std::string created, err;
				if (scriptrepo::importTool(path, &created, &err)) {
					if (!searchText.empty()) {
						searchText.clear();
						searchField->setText("");
					}
					if (page != 0)
						setPage(0);
					lastRefresh = -100.0;
					reload(NULL, NULL, true);
					// snapshot reloaded above; select the new tool
					selectKey(SelKind::Tool, created);
					selKind = SelKind::Tool;
					selKey = created;
					ensureVisible = true;
					setFeedback(string::f(string::translate("Script.toolsImported"), created.c_str()), "", false);
				}
				else {
					setFeedback(string::translate("Script.toolsImportFailed"), summarizeErr(err), true);
				}
				break;
			}
			case UiAct::BrowseTools:
				setPage(0);
				break;
			case UiAct::OpenExamples:
				setPage(1);
				break;
			case UiAct::OpenEditor: {
				std::string name;
				if (const ToolItem* t = selectedTool())
					name = t->name;
				else if (const PatchScriptItem* ps = selectedPatchScript())
					name = ps->name;
				if (name.empty())
					break;
				closeSelf();
				scriptPanelOpenScript(name);
				break;
			}
			case UiAct::Run:
			case UiAct::Test: {
				const ToolItem* t = selectedTool();
				if (!t)
					break;
				ToolItem copy = *t;
				bool builtin = (selKind == SelKind::Example);
				RunResult r = runToolItem(copy, builtin);
				std::string detail = runFeedbackDetail(r);
				logConsole(detail, !r.ok);
				std::string title = string::f(string::translate("Tools.feedback.runTitle"), copy.name.c_str(), r.ms);
				setFeedback(title, detail, !r.ok);
				reload(&selKind, &selKey, false);
				break;
			}
			case UiAct::UsePatch: {
				const ToolItem* t = selectedTool();
				if (!t)
					break;
				std::string name = t->name;
				bool builtin = (selKind == SelKind::Example);
				std::string created, out, err;
				bool ok = ensureToolActive(name, builtin, &created, &out, &err);
				if (ok) {
					std::string finalName = created.empty() ? name : created;
					recordRecent(finalName);
					std::string detail = string::f(string::translate("Script.attachmentEnabled"), finalName.c_str());
					if (!out.empty())
						detail += "\n" + out;
					logConsole(detail, false);
					setFeedback(string::translate("Script.toolsUse"), detail, false);
					if (!created.empty() && page != 0)
						setPage(0);
					reload(NULL, NULL, true);
					selectKey(SelKind::Tool, finalName);
					selKind = SelKind::Tool;
					selKey = finalName;
					ensureVisible = true;
					reload(&selKind, &selKey, false);
				}
				else {
					std::string detail = summarizeErr(err);
					logConsole(detail, true);
					setFeedback(string::translate("Script.toolsUse"), detail, true);
					reload(&selKind, &selKey, false);
				}
				break;
			}
			case UiAct::ToggleActive: {
				std::string name = selKey;
				bool wasPatch = (selKind == SelKind::PatchScript);
				std::string out, err;
				bool ok = togglePatchAttachment(name, &out, &err);
				std::string detail;
				if (ok) {
					bool enabledNow = false;
					if (Document* doc = APP->scene ? APP->scene->document : NULL) {
						int idx = attachmentIndex(doc, name);
						enabledNow = idx >= 0 && doc->attachedScripts()[idx].enabled;
					}
					detail = string::f(string::translate(enabledNow ? "Script.attachmentEnabled" : "Script.attachmentDisabled"), name.c_str());
					if (!out.empty())
						detail += "\n" + out;
					logConsole(detail, false);
					setFeedback(string::translate(enabledNow ? "Tools.status.active" : "Tools.status.inactive"), detail, false);
				}
				else {
					detail = summarizeErr(err);
					logConsole(detail, true);
					setFeedback(string::translate("Tools.status.inactive"), detail, true);
				}
				SelKind keepKind = wasPatch ? SelKind::PatchScript : SelKind::Tool;
				reload(&keepKind, &name, false);
				break;
			}
			case UiAct::ToggleTick: {
				std::string name = selKey;
				std::string out, err;
				bool ok = togglePatchTick(name, &out, &err);
				if (ok) {
					bool on = false;
					if (Document* doc = APP->scene ? APP->scene->document : NULL) {
						int idx = attachmentIndex(doc, name);
						on = idx >= 0 && doc->attachedScripts()[idx].autorun;
					}
					setFeedback(on ? string::translate("Script.toolsEachTick") : string::translate("Script.autorun"), "", false);
				}
				else {
					setFeedback(string::translate("Script.toolsEachTick"), summarizeErr(err), true);
				}
				SelKind keepKind = (selKind == SelKind::PatchScript) ? SelKind::PatchScript : SelKind::Tool;
				reload(&keepKind, &name, false);
				break;
			}
			case UiAct::SyncPatch: {
				std::string name = selKey;
				std::string err;
				if (syncPatchAttachment(name, &err)) {
					setFeedback(string::translate("Script.contextSyncPatch"),
						string::f(string::translate("Script.patchSyncDone"), name.c_str()), false);
				}
				else {
					setFeedback(string::translate("Script.contextSyncPatch"), summarizeErr(err), true);
				}
				SelKind keepKind = (selKind == SelKind::PatchScript) ? SelKind::PatchScript : SelKind::Tool;
				reload(&keepKind, &name, false);
				break;
			}
			case UiAct::Duplicate: {
				const ToolItem* t = selectedTool();
				if (!t)
					break;
				std::string name = t->name;
				bool builtin = (selKind == SelKind::Example);
				std::string created, err;
				if (scriptrepo::duplicate(name, builtin, &created, &err)) {
					if (!searchText.empty()) {
						searchText.clear();
						searchField->setText("");
					}
					if (builtin || page != 0)
						setPage(0);
					reload(NULL, NULL, true);
					if (selectKey(SelKind::Tool, created)) {
						selKind = SelKind::Tool;
						selKey = created;
					}
					ensureVisible = true;
					setFeedback(string::f(string::translate("Script.toolsCreated"), created.c_str()), "", false);
				}
				else {
					setFeedback(string::translate("Script.toolsDuplicate"), summarizeErr(err), true);
				}
				break;
			}
			case UiAct::Favorite: {
				const ToolItem* t = selectedTool();
				if (!t || t->builtin)
					break;
				std::string name = t->name;
				std::string err;
				scriptrepo::setMetadata(name, t->description, t->tags, !t->favorite, &err);
				reload(NULL, NULL, true);
				selectKey(SelKind::Tool, name);
				ensureVisible = true;
				break;
			}
			case UiAct::Export: {
				const ToolItem* t = selectedTool();
				if (!t)
					break;
				ToolItem copy = *t;
				bool builtin = (selKind == SelKind::Example);
				std::string source = copy.source, err;
				if (source.empty() && !scriptrepo::read(copy.name, &source, builtin, &err)) {
					setFeedback(string::translate("Script.toolsExport"), summarizeErr(err), true);
					break;
				}
				osdialog_filters* filters = osdialog_filters_parse("AngelScript (.as):as");
				char* pathC = osdialog_file(OSDIALOG_SAVE, scriptrepo::userDir().c_str(), copy.name.c_str(), filters);
				if (filters)
					osdialog_filters_free(filters);
				if (!pathC)
					break;
				std::string path = pathC;
				std::free(pathC);
				if (system::getExtension(path) != ".as")
					path += ".as";
				try {
					std::vector<uint8_t> data(source.begin(), source.end());
					system::writeFile(path, data);
					setFeedback(string::translate("Script.toolsExport"),
						string::f(string::translate("Script.toolsExported"), path.c_str()), false);
				}
				catch (...) {
					setFeedback(string::translate("Script.toolsExport"),
						string::f(string::translate("Script.toolsExportFailed"), path.c_str()), true);
				}
				break;
			}
			case UiAct::Rename: {
				const ToolItem* t = selectedTool();
				if (!t || t->builtin)
					break;
				std::string oldName = t->name;
				char* resultC = osdialog_prompt(OSDIALOG_INFO, string::translate("Script.renamePrompt").c_str(), oldName.c_str());
				if (!resultC)
					break;
				std::string newRaw = trim(resultC);
				std::free(resultC);
				std::string newName = scriptrepo::normalizeName(newRaw);
				if (newName.empty()) {
					setFeedback(string::translate("Script.renamePrompt"), string::translate("Script.invalidName"), true);
					break;
				}
				if (newName == oldName)
					break;
				std::string err;
				if (!scriptrepo::rename(oldName, newName, &err)) {
					setFeedback(string::translate("Script.renamePrompt"), summarizeErr(err), true);
					break;
				}
				Document* doc = APP->scene ? APP->scene->document : NULL;
				if (doc) {
					if (ScriptAttachment* s = doc->findAttachedScript(oldName))
						s->name = newName;
				}
				scriptPanelToolRenamed(oldName, newName);
				reload(NULL, NULL, true);
				if (selectKey(SelKind::Tool, newName)) {
					selKind = SelKind::Tool;
					selKey = newName;
				}
				ensureVisible = true;
				setFeedback(string::f(string::translate("Script.toolsRenamed"), newName.c_str()), "", false);
				break;
			}
			case UiAct::EditDesc: {
				const ToolItem* t = selectedTool();
				if (!t || t->builtin)
					break;
				std::string name = t->name;
				char* resultC = osdialog_prompt(OSDIALOG_INFO, string::translate("Script.toolsDescriptionPrompt").c_str(), t->description.c_str());
				if (!resultC)
					break;
				std::string desc = trim(resultC);
				std::free(resultC);
				std::string err;
				if (!scriptrepo::setMetadata(name, desc, t->tags, t->favorite, &err))
					setFeedback(string::translate("Script.toolsDescriptionPrompt"), summarizeErr(err), true);
				reload(NULL, NULL, true);
				selectKey(SelKind::Tool, name);
				break;
			}
			case UiAct::EditTags: {
				const ToolItem* t = selectedTool();
				if (!t || t->builtin)
					break;
				std::string name = t->name;
				char* resultC = osdialog_prompt(OSDIALOG_INFO, string::translate("Script.toolsTagsPrompt").c_str(), t->tags.c_str());
				if (!resultC)
					break;
				std::string tags = trim(resultC);
				std::free(resultC);
				std::string err;
				if (!scriptrepo::setMetadata(name, t->description, tags, t->favorite, &err))
					setFeedback(string::translate("Script.toolsTagsPrompt"), summarizeErr(err), true);
				reload(NULL, NULL, true);
				selectKey(SelKind::Tool, name);
				break;
			}
			case UiAct::Reveal: {
				const ToolItem* t = selectedTool();
				if (page == 1 || (t && t->builtin))
					system::openDirectory(scriptrepo::examplesDir());
				else
					system::openDirectory(scriptrepo::userDir());
				break;
			}
			case UiAct::Delete: {
				const ToolItem* t = selectedTool();
				if (!t || t->builtin)
					break;
				std::string name = t->name;
				std::string msg = string::f(string::translate("Script.toolsConfirmDelete"), name.c_str());
				if (!osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, msg.c_str()))
					break;
				std::string err;
				if (scriptrepo::remove(name, &err)) {
					reload(NULL, NULL, true);
					setFeedback(string::f(string::translate("Script.toolsDeleted"), name.c_str()), "", false);
				}
				else {
					setFeedback(string::translate("Script.toolsDelete"), summarizeErr(err), true);
				}
				break;
			}
			case UiAct::UsePresentation: {
				const ToolItem* t = selectedTool();
				Document* doc = APP->scene ? APP->scene->document : NULL;
				if (!t || !doc)
					break;
				std::string toolName = t->name;
				bool builtin = (selKind == SelKind::Example);
				if (builtin) {
					std::string created, err;
					if (!scriptrepo::duplicate(toolName, true, &created, &err)) {
						setFeedback(string::translate("Script.toolsUsePresentation"), summarizeErr(err), true);
						break;
					}
					toolName = created;
				}
				std::string source, err;
				if (!scriptrepo::read(toolName, &source, false, &err)) {
					setFeedback(string::translate("Script.toolsUsePresentation"), summarizeErr(err), true);
					break;
				}
				json_t* req = json_object();
				json_object_set_new(req, "name", json_string(toolName.c_str()));
				json_object_set_new(req, "source", json_stringn(source.data(), source.size()));
				json_t* res = NULL;
				bool ok = doc->dispatchCall("presentation.set", req, true, &res, &err);
				if (res)
					json_decref(res);
				json_decref(req);
				if (ok) {
					setPage(2);
					reload(NULL, NULL, true);
					selectKey(SelKind::Presentation, "presentation");
					ensureVisible = true;
					setFeedback(string::f(string::translate("Script.toolsPresentationSet"), toolName.c_str()), "", false);
				}
				else {
					setFeedback(string::translate("Script.toolsUsePresentation"), summarizeErr(err), true);
				}
				break;
			}
			case UiAct::SaveCopyAsTool: {
				const PatchScriptItem* ps = selectedPatchScript();
				if (!ps)
					break;
				std::string name = ps->name;
				std::string created, err;
				if (savePatchCopyAsTool(name, &created, &err)) {
					if (!searchText.empty()) {
						searchText.clear();
						searchField->setText("");
					}
					setPage(0);
					reload(NULL, NULL, true);
					if (selectKey(SelKind::Tool, created)) {
						selKind = SelKind::Tool;
						selKey = created;
					}
					ensureVisible = true;
					setFeedback(string::f(string::translate("Script.patchCopiedToTool"), created.c_str()), "", false);
				}
				else {
					setFeedback(string::translate("Script.patchSaveAsTool"), summarizeErr(err), true);
					reload(NULL, NULL, true);
				}
				break;
			}
			case UiAct::RemovePatch: {
				if (selKind == SelKind::PatchScript || selKind == SelKind::Presentation || selKind == SelKind::Group) {
					std::string label = selKey;
					if (const InterfaceItem* it = selectedInterface())
						label = it->title;
					std::string msg = string::f(string::translate("Script.toolsConfirmRemovePatch"), label.c_str());
					if (!osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, msg.c_str()))
						break;
					Document* doc = APP->scene ? APP->scene->document : NULL;
					if (!doc)
						break;
					bool ok = true;
					std::string err;
					if (selKind == SelKind::PatchScript) {
						ok = doc->detachScript(selKey);
					}
					else if (selKind == SelKind::Presentation) {
						json_t* req = json_object();
						json_t* res = NULL;
						ok = doc->dispatchCall("presentation.clear", req, true, &res, &err);
						if (res)
							json_decref(res);
						json_decref(req);
					}
					else {
						const InterfaceItem* it = selectedInterface();
						if (it) {
							json_t* req = json_object();
							json_object_set_new(req, "id", json_integer(it->subpatchId));
							json_t* res = NULL;
							ok = doc->dispatchCall("subpatches.clearPanel", req, true, &res, &err);
							if (res)
								json_decref(res);
							json_decref(req);
						}
					}
					if (ok) {
						setFeedback(string::translate("Script.patchRemove"), string::f(string::translate("Script.detached"), label.c_str()), false);
						reload(NULL, NULL, true);
					}
					else {
						setFeedback(string::translate("Script.patchRemove"), summarizeErr(err), true);
						reload(NULL, NULL, true);
					}
				}
				break;
			}
			case UiAct::EditInterface: {
				const InterfaceItem* it = selectedInterface();
				if (!it)
					break;
				bool pres = it->presentation;
				int64_t id = it->subpatchId;
				closeSelf();
				scriptPanelOpenPanelSource(pres, id);
				break;
			}
			case UiAct::Designer: {
				const InterfaceItem* it = selectedInterface();
				if (!it)
					break;
				bool pres = it->presentation;
				int64_t id = it->subpatchId;
				closeSelf();
				panelDesignerOpen(pres, id);
				break;
			}
			case UiAct::TogglePresentation: {
				Document* doc = APP->scene ? APP->scene->document : NULL;
				if (!doc)
					break;
				bool active = !presentationIsActive();
				json_t* req = json_object();
				json_object_set_new(req, "active", json_boolean(active));
				json_t* res = NULL;
				std::string err;
				bool ok = doc->dispatchCall("presentation.setActive", req, true, &res, &err);
				if (res)
					json_decref(res);
				json_decref(req);
				if (!ok)
					setFeedback(string::translate("Tools.kind.presentation"), summarizeErr(err), true);
				reload(&selKind, &selKey, false);
				break;
			}
			case UiAct::OpenConsole: {
				closeSelf();
				scriptPanelShowTab(0);
				break;
			}
			default:
				break;
		}
		if (searchField && APP && APP->event)
			APP->event->setSelectedWidget(searchField);
	}

	void addHit(const math::Rect& r, UiAct act, int arg = 0, SelKind kind = SelKind::None, const std::string& key = "") {
		UiHit h;
		h.r = r;
		h.act = act;
		h.arg = arg;
		h.kind = kind;
		h.key = key;
		hits.push_back(h);
	}

	void drawSidebar(NVGcontext* vg, math::Vec mouse, const math::Rect& panel) {
		const ToolsPalette& p = getPalette();
		float sw = layout.sidebarW;
		drawRoundRect(vg, 0.5f, layout.headerH, sw - 1.f, panel.size.y - layout.headerH - 0.5f, 0.f, p.sidebar);
		drawLine(vg, sw, layout.headerH, sw, panel.size.y, p.sidebarBorder);
		struct PageDef { const char* key; const char* icon; };
		static const PageDef defs[] = {
			{"Tools.sidebar.tools", "library"},
			{"Tools.sidebar.examples", "file-text"},
			{"Tools.sidebar.patch", "workflow"},
		};
		float y = layout.headerH + 18.f;
		for (int i = 0; i < 3; i++) {
			math::Rect r(10.f, y, sw - 20.f, 38.f);
			bool active = (page == i);
			bool hover = r.contains(mouse);
			if (active)
				drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 5.f, p.accentSoft);
			else if (hover)
				drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 5.f, p.controlHover);
			if (active)
				drawRoundRect(vg, r.pos.x, r.pos.y + 8.f, 3.f, r.size.y - 16.f, 1.5f, p.accent);
			NVGcolor color = active ? p.text : p.muted;
			drawIcon(vg, defs[i].icon, math::Vec(r.pos.x + 12.f, r.pos.y + 11.f), 16.f, color);
			drawText(vg, string::translate(defs[i].key), r.pos.x + 36.f, r.pos.y + r.size.y * 0.5f, 12.5f,
				active ? FONT_SEMIBOLD : FONT_MEDIUM, color);
			int count = 0;
			if (i == 0) count = (int) snapshot.tools.size();
			else if (i == 1) count = (int) snapshot.examples.size();
			else count = (int) snapshot.patchScripts.size() + (int) snapshot.interfaces.size();
			drawText(vg, std::to_string(count), r.pos.x + r.size.x - 10.f, r.pos.y + r.size.y * 0.5f, 10.5f, FONT_MEDIUM, p.muted,
				NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
			addHit(r, UiAct::Page, i);
			y += 44.f;
		}
		// Launcher shortcut hint at bottom of sidebar.
		std::string shortcut = widget::getKeyCommandName(GLFW_KEY_P, RACK_MOD_CTRL | GLFW_MOD_SHIFT);
		std::string hint = string::f(string::translate("Tools.launcherShortcut"), shortcut.c_str());
		drawText(vg, ellipsize(vg, hint, 10.f, FONT_REGULAR, sw - 24.f), 12.f, panel.size.y - 18.f, 10.f, FONT_REGULAR, p.muted);
	}

	void drawHeader(NVGcontext* vg, math::Vec mouse, const math::Rect& panel) {
		const ToolsPalette& p = getPalette();
		drawText(vg, string::translate("Tools.title"), 20.f, 21.f, 17.f, FONT_SEMIBOLD, p.text);
		drawText(vg, string::translate("Tools.subtitle"), 20.f, 39.f, 10.5f, FONT_REGULAR, p.muted);
		drawLine(vg, 0.f, layout.headerH - 0.5f, panel.size.x, layout.headerH - 0.5f, p.headerBorder);
		math::Rect closeR(panel.size.x - 44.f, 14.f, 28.f, 28.f);
		if (closeR.contains(mouse))
			drawRoundRect(vg, closeR.pos.x, closeR.pos.y, closeR.size.x, closeR.size.y, 6.f, p.controlHover);
		drawIcon(vg, "x", math::Vec(closeR.pos.x + 7.f, closeR.pos.y + 7.f), 14.f, closeR.contains(mouse) ? p.text : p.muted);
		addHit(closeR, UiAct::Close);
	}

	void drawToolbar(NVGcontext* vg, math::Vec mouse) {
		const ToolsPalette& p = getPalette();
		if (page == 0) {
			bool favHover = layout.favBtn.contains(mouse);
			drawToolsButton(vg, layout.favBtn, string::translate("Script.toolsFavorites"), "star",
				favoritesOnly ? ButtonStyle::Active : ButtonStyle::Secondary, favHover);
			addHit(layout.favBtn, UiAct::FavoritesToggle);
		}
		if (!layout.action1.size.x)
			return;
		if (page == 0) {
			bool hover = layout.action1.contains(mouse);
			drawToolsButton(vg, layout.action1, string::translate("Script.toolsNew"), "file-plus", ButtonStyle::Primary, hover);
			addHit(layout.action1, UiAct::NewTool);
			bool hover2 = layout.action2.contains(mouse);
			drawToolsButton(vg, layout.action2, string::translate("Script.toolsImport"), "download", ButtonStyle::Secondary, hover2);
			addHit(layout.action2, UiAct::ImportTool);
		}
		else if (page == 1) {
			bool hover = layout.action1.contains(mouse);
			drawToolsButton(vg, layout.action1, string::translate("Tools.action.examplesFolder"), "folder-open", ButtonStyle::Secondary, hover);
			addHit(layout.action1, UiAct::Reveal);
		}
		else {
			bool hover = layout.action1.contains(mouse);
			drawToolsButton(vg, layout.action1, string::translate("Tools.action.browseTools"), "library", ButtonStyle::Secondary, hover);
			addHit(layout.action1, UiAct::BrowseTools);
		}
	}

	float rowHeight(const ManagerRow& r) const {
		if (r.header)
			return 26.f;
		if (!isSelectable(r))
			return 28.f;
		return 46.f;
	}

	void ensureSelectedVisible(float listH, const math::Rect& list) {
		if (!ensureVisible)
			return;
		float y = 4.f;
		float selectedTop = -1.f, selectedBottom = -1.f;
		for (const ManagerRow& r : rows) {
			float rh = rowHeight(r);
			if (isSelectable(r) && r.kind == selKind && r.key == selKey) {
				selectedTop = y;
				selectedBottom = y + rh;
				break;
			}
			y += rh;
		}
		if (selectedTop >= 0.f) {
			float viewH = list.size.y - 2.f;
			if (selectedTop < scrollY)
				scrollY = std::max(0.f, selectedTop - 4.f);
			else if (selectedBottom > scrollY + viewH - 4.f)
				scrollY = selectedBottom - viewH + 4.f;
		}
		ensureVisible = false;
	}

	void drawList(NVGcontext* vg, math::Vec mouse) {
		const ToolsPalette& p = getPalette();
		math::Rect list = layout.list;
		drawRoundRect(vg, list.pos.x + 0.5f, list.pos.y + 0.5f, list.size.x - 1.f, list.size.y - 1.f, 6.f, p.card, p.cardBorder);
		float totalH = 8.f;
		for (const ManagerRow& r : rows)
			totalH += rowHeight(r);
		float maxScroll = std::max(0.f, totalH - list.size.y + 4.f);
		scrollY = math::clamp(scrollY, 0.f, maxScroll);
		ensureSelectedVisible(list.size.y, list);
		scrollY = math::clamp(scrollY, 0.f, maxScroll);
		nvgSave(vg);
		nvgScissor(vg, list.pos.x + 1.f, list.pos.y + 1.f, list.size.x - 2.f, list.size.y - 2.f);
		float y = list.pos.y + 4.f - scrollY;
		for (const ManagerRow& r : rows) {
			float rh = rowHeight(r);
			float top = y;
			float bottom = y + rh;
			y = bottom;
			if (bottom < list.pos.y || top > list.pos.y + list.size.y)
				continue;
			if (r.header) {
				drawText(vg, r.headerText, list.pos.x + 12.f, top + rh * 0.5f, 10.f, FONT_SEMIBOLD, p.muted);
				continue;
			}
			if (!isSelectable(r)) {
				drawText(vg, r.headerText, list.pos.x + 14.f, top + rh * 0.5f, 11.f, FONT_REGULAR, color::alpha(p.muted, 0.85f));
				continue;
			}
			math::Rect rr(list.pos.x + 4.f, top + 2.f, list.size.x - 8.f, rh - 4.f);
			bool selected = (r.kind == selKind && r.key == selKey);
			if (selected)
				drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 5.f, p.accentSoft);
			else if (rr.contains(mouse))
				drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 5.f, p.controlHover);
			const ToolItem* tool = NULL;
			if (r.kind == SelKind::Tool && r.index < (int) snapshot.tools.size())
				tool = &snapshot.tools[r.index];
			else if (r.kind == SelKind::Example && r.index < (int) snapshot.examples.size())
				tool = &snapshot.examples[r.index];
			if (tool) {
				float nameX = list.pos.x + 34.f;
				if (r.kind == SelKind::Tool) {
					drawIcon(vg, tool->favorite ? "star-filled" : "star", math::Vec(list.pos.x + 12.f, top + (rh - 14.f) * 0.5f), 14.f,
						tool->favorite ? p.warning : color::alpha(p.muted, 0.65f));
				}
				else {
					drawIcon(vg, "file-text", math::Vec(list.pos.x + 12.f, top + (rh - 14.f) * 0.5f), 14.f, color::alpha(p.muted, 0.65f));
				}
				std::string right;
				NVGcolor rightColor = p.muted;
				if (r.kind == SelKind::Example)
					right = string::translate("Script.example");
				else if (tool->inPatch) {
					right = string::translate(tool->patchEnabled ? "Script.patchActive" : "Script.patchInactive");
					rightColor = tool->patchEnabled ? p.success : p.muted;
				}
				float rightW = right.empty() ? 0.f : measureText(vg, right, 10.f, FONT_MEDIUM);
				float nameMax = std::max(30.f, list.pos.x + list.size.x - 12.f - rightW - 8.f - nameX);
				drawText(vg, ellipsize(vg, tool->name, 12.5f, FONT_SEMIBOLD, nameMax), nameX, top + 15.f, 12.5f, FONT_SEMIBOLD, p.text);
				std::string desc = tool->description;
				if (tool->hasOnTick)
					desc += (desc.empty() ? "" : "  ·  ") + string::translate("Script.toolsEachTick");
				if (tool->hasBuildPanel)
					desc += (desc.empty() ? "" : "  ·  ") + string::translate("Tools.cap.interfaceShort");
				drawText(vg, ellipsize(vg, desc.empty() ? string::translate("Script.toolsNoDescription") : desc, 10.5f, FONT_REGULAR,
					std::max(20.f, list.pos.x + list.size.x - 12.f - nameX)), nameX, top + 32.f, 10.5f, FONT_REGULAR, p.muted);
				if (!right.empty())
					drawText(vg, right, list.pos.x + list.size.x - 12.f, top + 15.f, 10.f, FONT_MEDIUM, rightColor, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
			}
			else {
				std::string name, sub, right;
				NVGcolor subColor = p.muted;
				NVGcolor rightColor = p.muted;
				if (r.kind == SelKind::PatchScript && r.index < (int) snapshot.patchScripts.size()) {
					const PatchScriptItem& ps = snapshot.patchScripts[r.index];
					name = ps.name;
					right = string::translate(ps.enabled ? "Script.patchActive" : "Script.patchInactive");
					rightColor = ps.enabled ? p.success : p.muted;
					if (!ps.lastError.empty()) {
						sub = ps.lastError;
						subColor = p.danger;
					}
					else if (ps.tickErrorCount >= 3) {
						sub = string::translate("Script.patchDisabledErrors");
						subColor = p.danger;
					}
					else if (!ps.userExists) {
						sub = string::translate(ps.builtin ? "Script.patchFromExample" : "Script.patchCopyOnly");
						subColor = ps.builtin ? p.muted : p.warning;
					}
					else if (ps.sourceDiffers) {
						sub = string::translate("Script.patchOutOfSync");
						subColor = p.warning;
					}
					else {
						sub = ps.autorun ? string::translate("Tools.status.eachTick") : string::translate("Tools.status.ready");
					}
				}
				else if ((r.kind == SelKind::Presentation || r.kind == SelKind::Group) && r.index < (int) snapshot.interfaces.size()) {
					const InterfaceItem& it = snapshot.interfaces[r.index];
					name = it.title;
					sub = it.error.empty() ? it.subtitle : it.error;
					subColor = it.error.empty() ? p.muted : p.danger;
					if (it.presentation) {
						right = string::translate(it.active ? "Script.patchActive" : "Script.patchInactive");
						rightColor = it.active ? p.success : p.muted;
					}
				}
				float rightW = right.empty() ? 0.f : measureText(vg, right, 10.f, FONT_MEDIUM);
				float nameMax = std::max(30.f, list.pos.x + list.size.x - 12.f - rightW - 8.f - (list.pos.x + 12.f));
				drawText(vg, ellipsize(vg, name, 12.5f, FONT_SEMIBOLD, nameMax), list.pos.x + 12.f, top + 15.f, 12.5f, FONT_SEMIBOLD, p.text);
				if (!sub.empty())
					drawText(vg, ellipsize(vg, sub, 10.5f, FONT_REGULAR, std::max(20.f, list.pos.x + list.size.x - 24.f)),
						list.pos.x + 12.f, top + 32.f, 10.5f, FONT_REGULAR, subColor);
				if (!right.empty())
					drawText(vg, right, list.pos.x + list.size.x - 12.f, top + 15.f, 10.f, FONT_MEDIUM, rightColor, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
			}
			math::Rect hitR = rr;
			hitR.pos.y = std::max(hitR.pos.y, list.pos.y + 1.f);
			hitR.size.y = std::max(0.f, std::min(rr.pos.y + rr.size.y, list.pos.y + list.size.y - 1.f) - hitR.pos.y);
			if (hitR.size.y > 0.f)
				addHit(hitR, UiAct::Select, 0, r.kind, r.key);
		}
		nvgRestore(vg);
		if (maxScroll > 0.f && list.size.y > 20.f) {
			float barH = std::max(22.f, (list.size.y - 10.f) * (list.size.y / totalH));
			float t = scrollY / maxScroll;
			float barY = list.pos.y + 5.f + (list.size.y - 10.f - barH) * t;
			drawRoundRect(vg, list.pos.x + list.size.x - 6.f, barY, 3.f, barH, 1.5f, color::alpha(p.muted, 0.35f));
		}
	}

	void drawActionButtonRow(NVGcontext* vg, math::Vec mouse, const math::Rect& area, float& x, float& y, float& rowH,
	                         const std::string& label, const char* icon, ButtonStyle style, UiAct act, bool enabled = true, int arg = 0) {
		float w = buttonWidth(vg, label, icon);
		if (x + w > area.pos.x + area.size.x - 16.f) {
			x = area.pos.x + 16.f;
			y += rowH + 8.f;
		}
		math::Rect r(x, y, w, rowH);
		bool inBounds = (r.pos.y + r.size.y <= area.pos.y + area.size.y - 8.f);
		bool hover = r.contains(mouse) && enabled && inBounds;
		drawToolsButton(vg, r, label, icon, style, hover, enabled);
		if (enabled && inBounds)
			addHit(r, act, arg);
		x += w + 8.f;
	}

	void drawEmptyDetail(NVGcontext* vg, math::Vec mouse) {
		const ToolsPalette& p = getPalette();
		math::Rect d = layout.detail;
		drawRoundRect(vg, d.pos.x + 0.5f, d.pos.y + 0.5f, d.size.x - 1.f, d.size.y - 1.f, 6.f, p.card, p.cardBorder);
		float cx = d.pos.x + d.size.x * 0.5f;
		float cy = d.pos.y + d.size.y * 0.42f;
		drawIcon(vg, page == 2 ? "workflow" : "boxes", math::Vec(cx - 12.f, cy - 46.f), 24.f, p.muted);
		std::string title, body;
		if (!searchText.empty()) {
			title = string::translate("Script.toolsNoMatch");
			body = string::translate("Tools.empty.searchBody");
		}
		else if (page == 2) {
			title = string::translate("Tools.empty.patchTitle");
			body = string::translate("Tools.empty.patchBody");
		}
		else if (page == 1) {
			title = string::translate("Tools.sidebar.examples");
			body = string::translate("Tools.empty.examplesBody");
		}
		else {
			title = string::translate("Script.toolsEmpty");
			body = string::translate("Script.toolsEmptyHint");
		}
		drawText(vg, ellipsize(vg, title, 14.f, FONT_SEMIBOLD, d.size.x - 40.f), cx, cy - 8.f, 14.f, FONT_SEMIBOLD, p.text,
			NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		std::vector<std::string> lines = wrapLines(vg, body, 11.f, FONT_REGULAR, d.size.x - 60.f, 3);
		for (size_t i = 0; i < lines.size(); i++)
			drawText(vg, lines[i], cx, cy + 12.f + i * 16.f, 11.f, FONT_REGULAR, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		float bx = cx;
		float y = cy + 48.f + std::min<size_t>(lines.size(), 3) * 15.f;
		std::vector<std::pair<std::string, UiAct>> btns;
		if (page == 0) {
			btns.push_back({string::translate("Script.toolsNew"), UiAct::NewTool});
			btns.push_back({string::translate("Tools.action.browseExamples"), UiAct::OpenExamples});
		}
		else if (page == 1) {
			btns.push_back({string::translate("Script.toolsNew"), UiAct::NewTool});
			btns.push_back({string::translate("Tools.action.browseTools"), UiAct::BrowseTools});
		}
		else {
			btns.push_back({string::translate("Tools.action.browseTools"), UiAct::BrowseTools});
		}
		float total = 0.f;
		for (auto& b : btns)
			total += buttonWidth(vg, b.first) + 8.f;
		total -= 8.f;
		float x = cx - total * 0.5f;
		for (auto& b : btns) {
			float w = buttonWidth(vg, b.first);
			math::Rect r(x, y, w, 30.f);
			bool hover = r.contains(mouse);
			drawToolsButton(vg, r, b.first, "", b.second == UiAct::NewTool ? ButtonStyle::Primary : ButtonStyle::Secondary, hover);
			addHit(r, b.second);
			x += w + 8.f;
		}
	}

	void drawFeedback(NVGcontext* vg, math::Rect area, float y) {
		if (feedbackDetail.empty() && feedbackTitle.empty())
			return;
		const ToolsPalette& p = getPalette();
		NVGcolor c = feedbackError ? p.danger : p.success;
		float x = area.pos.x + 16.f;
		float w = area.size.x - 32.f;
		float maxBottom = area.pos.y + area.size.y - 10.f;
		if (y + 24.f > maxBottom)
			return;
		drawLine(vg, x, y, x + w, y, p.separator);
		drawText(vg, ellipsize(vg, feedbackTitle, 11.5f, FONT_SEMIBOLD, w), x, y + 14.f, 11.5f, FONT_SEMIBOLD, c);
		y += 28.f;
		std::vector<std::string> lines = wrapLines(vg, feedbackDetail, 10.5f, FONT_REGULAR, w, 5);
		for (const std::string& line : lines) {
			if (y + 15.f > maxBottom)
				break;
			drawText(vg, line, x, y + 6.f, 10.5f, FONT_REGULAR, feedbackError ? p.danger : p.muted);
			y += 15.f;
		}
	}

	void drawToolDetail(NVGcontext* vg, math::Vec mouse, const ToolItem& t, bool builtin) {
		const ToolsPalette& p = getPalette();
		math::Rect d = layout.detail;
		drawRoundRect(vg, d.pos.x + 0.5f, d.pos.y + 0.5f, d.size.x - 1.f, d.size.y - 1.f, 6.f, p.card, p.cardBorder);
		nvgSave(vg);
		nvgScissor(vg, d.pos.x + 1.f, d.pos.y + 1.f, d.size.x - 2.f, d.size.y - 2.f);
		float x = d.pos.x + 16.f;
		float w = d.size.x - 32.f;
		float y = d.pos.y + 16.f;
		drawIcon(vg, builtin ? "file-text" : (t.inPatch && t.patchEnabled ? "power" : "file-text"),
			math::Vec(x, y + 2.f), 18.f, builtin ? p.muted : (t.inPatch && t.patchEnabled ? p.success : p.accent));
		std::string name = t.name;
		drawText(vg, ellipsize(vg, name, 15.f, FONT_SEMIBOLD, w - 26.f), x + 26.f, y + 11.f, 15.f, FONT_SEMIBOLD, p.text);
		y += 34.f;
		// Chips
		float cx = x;
		float cy = y + 2.f;
		if (!builtin && t.favorite)
			cx += drawChip(vg, string::translate("Tools.action.favorite"), cx, cy, p.warning) + 6.f;
		if (builtin)
			cx += drawChip(vg, string::translate("Script.toolsExampleReadOnly"), cx, cy, p.muted) + 6.f;
		else {
			cx += drawChip(vg, string::translate(t.inPatch ? (t.patchEnabled ? "Script.patchActive" : "Script.patchInactive")
				: "Script.toolsGlobal"), cx, cy, t.inPatch ? (t.patchEnabled ? p.success : p.muted) : p.muted) + 6.f;
			if (t.inPatch && t.patchAutorun)
				cx += drawChip(vg, string::translate("Script.toolsEachTick"), cx, cy, p.accent) + 6.f;
		}
		if (t.hasOnTick)
			cx += drawChip(vg, string::translate("Tools.cap.onTick"), cx, cy, p.accent) + 6.f;
		if (t.hasBuildPanel)
			cx += drawChip(vg, string::translate("Tools.cap.interfaceShort"), cx, cy, p.accent) + 6.f;
		y += 26.f;
		// Description
		std::string desc = t.description.empty() ? string::translate("Script.toolsNoDescription") : t.description;
		std::vector<std::string> descLines = wrapLines(vg, desc, 11.5f, FONT_REGULAR, w, 4);
		for (const std::string& line : descLines) {
			drawText(vg, line, x, y + 6.f, 11.5f, FONT_REGULAR, p.text);
			y += 16.f;
		}
		if (!t.tags.empty()) {
			std::string tagText = "#" + t.tags;
			drawText(vg, ellipsize(vg, tagText, 10.5f, FONT_REGULAR, w), x, y + 6.f, 10.5f, FONT_REGULAR, p.muted);
			y += 18.f;
		}
		y += 6.f;
		drawLine(vg, x, y, x + w, y, p.separator);
		y += 12.f;
		// Info rows
		drawText(vg, string::translate("Tools.detail.pathLabel"), x, y, 10.5f, FONT_MEDIUM, p.muted);
		drawText(vg, ellipsize(vg, t.path.empty() ? "—" : t.path, 10.5f, FONT_REGULAR, w - 62.f), x + 62.f, y, 10.5f, FONT_REGULAR, p.text);
		y += 20.f;
		drawText(vg, string::translate("Tools.detail.statusLabel"), x, y, 10.5f, FONT_MEDIUM, p.muted);
		std::string status;
		NVGcolor statusColor = p.text;
		if (builtin)
			status = string::translate("Script.toolsExampleReadOnly");
		else if (t.inPatch) {
			status = string::translate(t.patchEnabled ? "Tools.detail.inPatchActive" : "Script.patchInactive");
			if (t.patchAutorun)
				status += " · " + string::translate("Script.toolsEachTick");
			statusColor = t.patchEnabled ? p.success : p.muted;
		}
		else
			status = string::translate("Tools.detail.notInPatch");
		drawText(vg, ellipsize(vg, status, 10.5f, FONT_REGULAR, w - 62.f), x + 62.f, y, 10.5f, FONT_REGULAR, statusColor);
		y += 20.f;
		drawText(vg, string::translate("Tools.detail.capabilitiesLabel"), x, y, 10.5f, FONT_MEDIUM, p.muted);
		std::string caps = string::translate("Tools.cap.utility");
		if (t.hasOnTick)
			caps += " · onTick";
		if (t.hasBuildPanel)
			caps += " · " + string::translate("Tools.cap.interface");
		drawText(vg, ellipsize(vg, caps, 10.5f, FONT_REGULAR, w - 82.f), x + 82.f, y, 10.5f, FONT_REGULAR, p.text);
		y += 22.f;
		if (!builtin && t.inPatch && t.sourceDiffers) {
			drawText(vg, string::translate("Script.patchOutOfSync"), x, y + 5.f, 10.5f, FONT_MEDIUM, p.warning);
			y += 18.f;
		}
		y += 4.f;
		// Action buttons
		float rowH = 30.f;
		float flowX = x;
		float flowY = y;
		float right = d.pos.x + d.size.x - 14.f;
		auto addBtn = [&](const std::string& label, const char* icon, ButtonStyle style, UiAct act, bool enabled = true) {
			float bw = buttonWidth(vg, label, icon);
			if (flowX + bw > right && flowX > x) {
				flowX = x;
				flowY += rowH + 8.f;
			}
			math::Rect r(flowX, flowY, bw, rowH);
			bool inBounds = r.pos.y + r.size.y <= d.pos.y + d.size.y - 8.f;
			bool hover = inBounds && enabled && r.contains(mouse);
			drawToolsButton(vg, r, label, icon, style, hover, enabled);
			if (inBounds && enabled)
				addHit(r, act);
			flowX += bw + 8.f;
		};
		auto nextRow = [&]() {
			flowX = x;
			flowY += rowH + 8.f;
		};
		if (!builtin) {
			addBtn(string::translate("Tools.action.openEditor"), "pen-line", ButtonStyle::Primary, UiAct::OpenEditor);
			addBtn(string::translate("Script.run"), "play", ButtonStyle::Secondary, UiAct::Run);
			if (t.inPatch) {
				addBtn(string::translate(t.patchEnabled ? "Tools.action.activeInPatch" : "Tools.action.activateInPatch"), "power",
					t.patchEnabled ? ButtonStyle::Active : ButtonStyle::Secondary, UiAct::ToggleActive);
			}
			else {
				addBtn(string::translate("Script.toolsUse"), "power", ButtonStyle::Secondary, UiAct::UsePatch);
			}
			nextRow();
			addBtn(string::translate("Tools.action.favorite"), "star",
				t.favorite ? ButtonStyle::Active : ButtonStyle::Secondary, UiAct::Favorite);
			if (t.inPatch && t.hasOnTick)
				addBtn(string::translate("Tools.action.eachTick"), "", t.patchAutorun ? ButtonStyle::Active : ButtonStyle::Secondary, UiAct::ToggleTick);
			if (t.inPatch && t.sourceDiffers)
				addBtn(string::translate("Tools.action.syncPatch"), "", ButtonStyle::Secondary, UiAct::SyncPatch);
			addBtn(string::translate("Tools.action.duplicateShort"), "", ButtonStyle::Secondary, UiAct::Duplicate);
			addBtn(string::translate("Tools.action.exportShort"), "", ButtonStyle::Secondary, UiAct::Export);
			addBtn(string::translate("Tools.action.descriptionShare"), "", ButtonStyle::Secondary, UiAct::EditDesc);
			addBtn(string::translate("Tools.action.tagsShort"), "", ButtonStyle::Secondary, UiAct::EditTags);
			addBtn(string::translate("Tools.action.renameShort"), "", ButtonStyle::Secondary, UiAct::Rename);
			if (t.hasBuildPanel)
				addBtn(string::translate("Script.toolsUsePresentation"), "presentation", ButtonStyle::Secondary, UiAct::UsePresentation);
			addBtn(string::translate("Tools.action.revealShort"), "", ButtonStyle::Secondary, UiAct::Reveal);
			addBtn(string::translate("Tools.action.deleteShort"), "", ButtonStyle::Danger, UiAct::Delete);
		}
		else {
			addBtn(string::translate("Script.toolsDuplicate"), "copy-plus", ButtonStyle::Primary, UiAct::Duplicate);
			addBtn(string::translate("Script.toolsTest"), "play", ButtonStyle::Secondary, UiAct::Test);
			nextRow();
			if (t.hasBuildPanel)
				addBtn(string::translate("Script.toolsUsePresentation"), "presentation", ButtonStyle::Secondary, UiAct::UsePresentation);
			addBtn(string::translate("Tools.action.exportShort"), "", ButtonStyle::Secondary, UiAct::Export);
			addBtn(string::translate("Tools.action.examplesFolder"), "folder-open", ButtonStyle::Secondary, UiAct::Reveal);
		}
		y = flowY + rowH + 10.f;
		drawFeedback(vg, d, y);
		nvgRestore(vg);
	}

	void drawPatchScriptDetail(NVGcontext* vg, math::Vec mouse, const PatchScriptItem& ps) {
		const ToolsPalette& p = getPalette();
		math::Rect d = layout.detail;
		drawRoundRect(vg, d.pos.x + 0.5f, d.pos.y + 0.5f, d.size.x - 1.f, d.size.y - 1.f, 6.f, p.card, p.cardBorder);
		nvgSave(vg);
		nvgScissor(vg, d.pos.x + 1.f, d.pos.y + 1.f, d.size.x - 2.f, d.size.y - 2.f);
		float x = d.pos.x + 16.f;
		float w = d.size.x - 32.f;
		float y = d.pos.y + 16.f;
		drawIcon(vg, "workflow", math::Vec(x, y + 2.f), 18.f, ps.enabled ? p.success : p.muted);
		drawText(vg, ellipsize(vg, ps.name, 15.f, FONT_SEMIBOLD, w - 26.f), x + 26.f, y + 11.f, 15.f, FONT_SEMIBOLD, p.text);
		y += 34.f;
		float cx = x;
		float cy = y + 2.f;
		cx += drawChip(vg, string::translate(ps.enabled ? "Script.patchActive" : "Script.patchInactive"), cx, cy,
			ps.enabled ? p.success : p.muted) + 6.f;
		if (ps.autorun)
			cx += drawChip(vg, string::translate("Script.toolsEachTick"), cx, cy, p.accent) + 6.f;
		if (ps.hasOnTick)
			cx += drawChip(vg, string::translate("Tools.cap.onTick"), cx, cy, p.accent) + 6.f;
		if (!ps.userExists)
			cx += drawChip(vg, string::translate(ps.builtin ? "Script.patchFromExample" : "Script.patchCopyOnly"), cx, cy,
				ps.builtin ? p.muted : p.warning) + 6.f;
		y += 26.f;
		std::string desc;
		NVGcolor descColor = p.muted;
		if (!ps.lastError.empty()) {
			desc = ps.lastError;
			descColor = p.danger;
		}
		else if (ps.tickErrorCount >= 3) {
			desc = string::translate("Script.patchDisabledErrors");
			descColor = p.danger;
		}
		else if (!ps.userExists) {
			desc = string::translate(ps.builtin ? "Script.patchFromExample" : "Script.patchCopyOnly");
			descColor = ps.builtin ? p.muted : p.warning;
		}
		else if (ps.sourceDiffers) {
			desc = string::translate("Script.patchOutOfSync");
			descColor = p.warning;
		}
		else {
			desc = ps.autorun ? string::translate("Script.patchRunningEachTick") : string::translate("Tools.status.ready");
		}
		std::vector<std::string> lines = wrapLines(vg, desc, 11.5f, FONT_REGULAR, w, 5);
		for (const std::string& line : lines) {
			drawText(vg, line, x, y + 6.f, 11.5f, FONT_REGULAR, descColor);
			y += 16.f;
		}
		y += 8.f;
		drawLine(vg, x, y, x + w, y, p.separator);
		y += 12.f;
		if (ps.userExists) {
			drawText(vg, string::translate("Tools.detail.sourceLabel"), x, y, 10.5f, FONT_MEDIUM, p.muted);
			drawText(vg, ellipsize(vg, ps.userPath.empty() ? ps.name : ps.userPath, 10.5f, FONT_REGULAR, w - 66.f), x + 66.f, y, 10.5f, FONT_REGULAR, p.text);
			y += 22.f;
		}
		else {
			drawText(vg, string::translate("Script.patchCopyOnly"), x, y, 10.5f, FONT_REGULAR, p.warning);
			y += 20.f;
		}
		float rowH = 30.f;
		float flowX = x;
		float flowY = y;
		float right = d.pos.x + d.size.x - 14.f;
		auto addBtn = [&](const std::string& label, const char* icon, ButtonStyle style, UiAct act, bool enabled = true) {
			float bw = buttonWidth(vg, label, icon);
			if (flowX + bw > right && flowX > x) {
				flowX = x;
				flowY += rowH + 8.f;
			}
			math::Rect r(flowX, flowY, bw, rowH);
			bool inBounds = r.pos.y + r.size.y <= d.pos.y + d.size.y - 8.f;
			bool hover = inBounds && enabled && r.contains(mouse);
			drawToolsButton(vg, r, label, icon, style, hover, enabled);
			if (inBounds && enabled)
				addHit(r, act);
			flowX += bw + 8.f;
		};
		auto nextRow = [&]() {
			flowX = x;
			flowY += rowH + 8.f;
		};
		addBtn(string::translate(ps.enabled ? "Tools.action.deactivate" : "Tools.action.activate"), "power",
			ps.enabled ? ButtonStyle::Active : ButtonStyle::Secondary, UiAct::ToggleActive);
		if (ps.hasOnTick)
			addBtn(string::translate("Tools.action.eachTick"), "", ps.autorun ? ButtonStyle::Active : ButtonStyle::Secondary, UiAct::ToggleTick);
		if (ps.sourceDiffers)
			addBtn(string::translate("Tools.action.syncPatch"), "", ButtonStyle::Secondary, UiAct::SyncPatch);
		if (ps.userExists)
			addBtn(string::translate("Tools.action.openTool"), "pen-line", ButtonStyle::Secondary, UiAct::OpenEditor);
		else
			addBtn(string::translate("Script.patchSaveAsTool"), "save", ButtonStyle::Primary, UiAct::SaveCopyAsTool);
		nextRow();
		addBtn(string::translate("Script.patchRemove"), "", ButtonStyle::Danger, UiAct::RemovePatch);
		y = flowY + rowH + 10.f;
		drawFeedback(vg, d, y);
		nvgRestore(vg);
	}

	void drawInterfaceDetail(NVGcontext* vg, math::Vec mouse, const InterfaceItem& it) {
		const ToolsPalette& p = getPalette();
		math::Rect d = layout.detail;
		drawRoundRect(vg, d.pos.x + 0.5f, d.pos.y + 0.5f, d.size.x - 1.f, d.size.y - 1.f, 6.f, p.card, p.cardBorder);
		nvgSave(vg);
		nvgScissor(vg, d.pos.x + 1.f, d.pos.y + 1.f, d.size.x - 2.f, d.size.y - 2.f);
		float x = d.pos.x + 16.f;
		float w = d.size.x - 32.f;
		float y = d.pos.y + 16.f;
		drawIcon(vg, it.presentation ? "presentation" : "layout-template", math::Vec(x, y + 2.f), 18.f, p.accent);
		drawText(vg, ellipsize(vg, it.title, 15.f, FONT_SEMIBOLD, w - 26.f), x + 26.f, y + 11.f, 15.f, FONT_SEMIBOLD, p.text);
		y += 34.f;
		float cx = x;
		cx += drawChip(vg, it.subtitle, cx, y + 2.f, p.muted) + 6.f;
		if (it.presentation) {
			cx += drawChip(vg, string::translate(it.active ? "Script.patchActive" : "Script.patchInactive"), cx, y + 2.f,
				it.active ? p.success : p.muted) + 6.f;
			if (it.openOnLoad)
				cx += drawChip(vg, string::translate("Script.patchPresentationOpenOnLoad"), cx, y + 2.f, p.accent) + 6.f;
		}
		y += 28.f;
		std::string desc = it.error.empty() ? string::translate("Script.contextStoredInPatch") : it.error;
		std::vector<std::string> lines = wrapLines(vg, desc, 11.5f, FONT_REGULAR, w, 5);
		for (const std::string& line : lines) {
			drawText(vg, line, x, y + 6.f, 11.5f, FONT_REGULAR, it.error.empty() ? p.muted : p.danger);
			y += 16.f;
		}
		y += 10.f;
		drawLine(vg, x, y, x + w, y, p.separator);
		y += 14.f;
		float rowH = 30.f;
		float flowX = x;
		float flowY = y;
		float right = d.pos.x + d.size.x - 14.f;
		auto addBtn = [&](const std::string& label, const char* icon, ButtonStyle style, UiAct act, bool enabled = true) {
			float bw = buttonWidth(vg, label, icon);
			if (flowX + bw > right && flowX > x) {
				flowX = x;
				flowY += rowH + 8.f;
			}
			math::Rect r(flowX, flowY, bw, rowH);
			bool inBounds = r.pos.y + r.size.y <= d.pos.y + d.size.y - 8.f;
			bool hover = inBounds && enabled && r.contains(mouse);
			drawToolsButton(vg, r, label, icon, style, hover, enabled);
			if (inBounds && enabled)
				addHit(r, act);
			flowX += bw + 8.f;
		};
		auto nextRow = [&]() {
			flowX = x;
			flowY += rowH + 8.f;
		};
		addBtn(string::translate("Tools.action.editScript"), "pen-line", ButtonStyle::Primary, UiAct::EditInterface);
		addBtn(string::translate("Script.patchDesigner"), "pencil", ButtonStyle::Secondary, UiAct::Designer);
		if (it.presentation)
			addBtn(string::translate(it.active ? "Tools.action.deactivate" : "Tools.action.activate"), "presentation",
				it.active ? ButtonStyle::Active : ButtonStyle::Secondary, UiAct::TogglePresentation);
		nextRow();
		addBtn(string::translate("Script.patchRemove"), "", ButtonStyle::Danger, UiAct::RemovePatch);
		y = flowY + rowH + 10.f;
		drawFeedback(vg, d, y);
		nvgRestore(vg);
	}

	void draw(const DrawArgs& args) override {
		const ToolsPalette& p = getPalette();
		NVGcontext* vg = args.vg;
		math::Vec mouse = APP->scene ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);
		hits.clear();
		math::Rect panel(0.f, 0.f, box.size.x, box.size.y);
		drawShadow(vg, panel, 8.f, p.shadow);
		drawRoundRect(vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, 8.f, p.panel, p.panelBorder);
		drawHeader(vg, mouse, panel);
		drawSidebar(vg, mouse, panel);
		drawToolbar(vg, mouse);
		drawList(vg, mouse);
		if (selKind == SelKind::Tool || selKind == SelKind::Example) {
			if (const ToolItem* t = selectedTool())
				drawToolDetail(vg, mouse, *t, selKind == SelKind::Example);
			else
				drawEmptyDetail(vg, mouse);
		}
		else if (selKind == SelKind::PatchScript) {
			if (const PatchScriptItem* ps = selectedPatchScript())
				drawPatchScriptDetail(vg, mouse, *ps);
			else
				drawEmptyDetail(vg, mouse);
		}
		else if (selKind == SelKind::Presentation || selKind == SelKind::Group) {
			if (const InterfaceItem* it = selectedInterface())
				drawInterfaceDetail(vg, mouse, *it);
			else
				drawEmptyDetail(vg, mouse);
		}
		else {
			drawEmptyDetail(vg, mouse);
		}
		// The search field is a child widget drawn by Widget::draw below.
		Widget::draw(args);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
				if (it->r.contains(e.pos)) {
					UiHit h = *it;
					applyAction(h);
					e.consume(this);
					return;
				}
			}
			if (searchField && APP && APP->event)
				APP->event->setSelectedWidget(searchField);
			e.consume(this);
			return;
		}
		OpaqueWidget::onButton(e);
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		OpaqueWidget::onHoverScroll(e);
		if (e.isConsumed())
			return;
		if (layout.list.contains(e.pos)) {
			scrollY -= (float) e.scrollDelta.y * 42.f;
			if (scrollY < 0.f)
				scrollY = 0.f;
			ensureVisible = false;
		}
		e.consume(this);
	}
};


struct ToolsOverlay : ui::MenuOverlay {
	ToolsPanel* panel = NULL;

	ToolsOverlay(int page) {
		bgColor = getPalette().overlay;
		panel = new ToolsPanel(page);
		addChild(panel);
	}

	void step() override {
		bgColor = getPalette().overlay;
		MenuOverlay::step();
	}
};


static ToolsOverlay* findToolsOverlay() {
	if (!APP || !APP->scene)
		return NULL;
	for (widget::Widget* child : APP->scene->children) {
		if (ToolsOverlay* overlay = dynamic_cast<ToolsOverlay*>(child)) {
			if (overlay->isVisible() && !overlay->requestedDelete)
				return overlay;
		}
	}
	return NULL;
}


////////////////////
// Tool launcher
////////////////////


struct LauncherRow {
	bool command = false;
	std::string key;
	std::string title;
	std::string detail;
	std::string category;
	std::string icon;
	int commandIndex = -1;
	bool checked = false;
	bool disabled = false;
	bool favorite = false;
	bool inPatch = false;
	bool patchEnabled = false;
	bool hasOnTick = false;
	bool hasBuildPanel = false;
	bool builtin = false;
};


struct LauncherHit {
	math::Rect r;
	int row;
};


struct LauncherResult {
	bool active = false;
	bool error = false;
	std::string title;
	std::string detail;
};




struct ToolLauncherPanel : widget::OpaqueWidget {
	ToolsTextField* searchField = NULL;
	std::string query;
	Snapshot snapshot;
	std::vector<commands::Command> paletteCommands;
	std::vector<LauncherRow> rows;
	std::vector<LauncherHit> hits;
	int selected = 0;
	int scrollRow = 0;
	int visibleRows = 9;
	bool ensureVisible = true;
	bool focusedOnce = false;
	LauncherResult result;
	std::vector<std::string> recent;
	double lastSnapshotRefresh = -100.0;

	ToolLauncherPanel(const std::string& initialQuery) {
		query = trim(initialQuery);
		searchField = new ToolsTextField;
		searchField->placeholder = string::translate("Tools.launcher.placeholder");
		searchField->fontSize = 14.f;
		addChild(searchField);
		searchField->setText(query);
		searchField->cursor = searchField->selection = (int) searchField->text.size();
		searchField->onChanged = [this]() {
			query = trim(searchField->getText());
			selected = 0;
			scrollRow = 0;
			result.active = false;
			rebuild();
		};
		searchField->onSpecialKey = [this](const SelectKeyEvent& e) -> bool {
			if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
				closeSelf();
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_UP)) {
				moveSelection(-1);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_DOWN)) {
				moveSelection(1);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_PAGE_UP)) {
				moveSelection(-visibleRows);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_PAGE_DOWN)) {
				moveSelection(visibleRows);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_HOME)) {
				selected = rows.empty() ? 0 : 0;
				ensureVisible = true;
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_END)) {
				selected = rows.empty() ? 0 : (int) rows.size() - 1;
				ensureVisible = true;
				return true;
			}
			bool enter = e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER);
			bool cmdEnter = e.isKeyCommand(GLFW_KEY_ENTER, RACK_MOD_CTRL) || e.isKeyCommand(GLFW_KEY_KP_ENTER, RACK_MOD_CTRL);
			bool altEnter = e.isKeyCommand(GLFW_KEY_ENTER, RACK_MOD_ALT) || e.isKeyCommand(GLFW_KEY_KP_ENTER, RACK_MOD_ALT);
			bool shiftEnter = e.isKeyCommand(GLFW_KEY_ENTER, GLFW_MOD_SHIFT) || e.isKeyCommand(GLFW_KEY_KP_ENTER, GLFW_MOD_SHIFT);
			if (enter || cmdEnter || altEnter || shiftEnter) {
				if (cmdEnter)
					executeSelected(1);
				else if (altEnter || shiftEnter)
					executeSelected(2);
				else
					executeSelected(0);
				return true;
			}
			return false;
		};
		loadRecent();
		recent = gRecentTools;
		snapshot = loadSnapshot();
		refreshPaletteCommands();
		rebuild();
	}

	void refreshPaletteCommands() {
		paletteCommands = commands::collect();
	}

	void closeSelf() {
		if (parent)
			parent->requestDelete();
	}

	int matchScore(const std::string& hay, const std::string& title, const std::string& tokensAll) {
		std::string lowHay = lowerStr(hay);
		std::string lowTitle = lowerStr(title);
		std::vector<std::string> tokens = splitQuery(tokensAll);
		for (const std::string& t : tokens)
			if (lowHay.find(t) == std::string::npos)
				return -1;
		if (tokensAll.empty())
			return 1;
		std::string q = lowerStr(trim(tokensAll));
		int score = 10;
		if (lowTitle == q)
			score = 1000;
		else if (lowTitle.compare(0, q.size(), q) == 0)
			score = 600;
		else if (lowHay.find(q) != std::string::npos)
			score = 250;
		for (const std::string& t : tokens) {
			if (lowTitle.find(t) != std::string::npos)
				score += 20;
			else
				score += 5;
		}
		return score;
	}

	void rebuild() {
		rows.clear();
		std::string q = trim(query);
		std::vector<std::string> tokens = splitQuery(q);
		loadRecent();
		recent = gRecentTools;
		std::vector<std::pair<int, LauncherRow>> ranked;
		for (const ToolItem& t : snapshot.tools) {
			std::string hay = t.name + " " + t.description + " " + t.tags;
			int score = matchScore(hay, t.name, q);
			if (score < 0)
				continue;
			int recentIdx = -1;
			for (int i = 0; i < (int) recent.size(); i++) {
				if (recent[i] == t.name) {
					recentIdx = i;
					break;
				}
			}
			if (t.favorite)
				score += 70;
			if (recentIdx >= 0)
				score += 45 - std::min(recentIdx, 9) * 3;
			if (q.empty())
				score = 100 + (t.favorite ? 1000 : 0) + (recentIdx >= 0 ? 500 - recentIdx * 10 : 0);
			LauncherRow r;
			r.command = false;
			r.key = t.name;
			r.title = t.name;
			r.detail = t.description.empty() ? string::translate("Tools.toolDetailDefault") : t.description;
			r.favorite = t.favorite;
			r.inPatch = t.inPatch;
			r.patchEnabled = t.patchEnabled;
			r.hasOnTick = t.hasOnTick;
			r.hasBuildPanel = t.hasBuildPanel;
			r.icon = "file-text";
			ranked.push_back({score, r});
		}
		for (int ci = 0; ci < (int) paletteCommands.size(); ci++) {
			const commands::Command& cmd = paletteCommands[ci];
			std::string title = cmd.displayPaletteTitle();
			std::string detail = cmd.displayDetail();
			std::string right = cmd.displayRightText();
			std::string hay = title + " " + detail + " " + right + " " + cmd.category + " " + cmd.id;
			int score = matchScore(hay, title, q);
			if (score < 0)
				continue;
			if (q.empty())
				score = 10;
			else
				score -= 30;
			LauncherRow r;
			r.command = true;
			r.commandIndex = ci;
			r.title = title;
			r.detail = detail;
			if (!right.empty()) {
				if (r.detail.empty())
					r.detail = right;
				else
					r.detail = right + "  ·  " + r.detail;
			}
			r.category = cmd.category;
			r.checked = cmd.isChecked();
			r.disabled = !cmd.isEnabled();
			r.icon = cmd.displayIcon();
			ranked.push_back({score, r});
		}
		std::stable_sort(ranked.begin(), ranked.end(), [&](const std::pair<int, LauncherRow>& a, const std::pair<int, LauncherRow>& b) {
			if (a.first != b.first)
				return a.first > b.first;
			if (a.second.command != b.second.command)
				return a.second.command < b.second.command;
			return false;
		});
		for (auto& pair : ranked)
			rows.push_back(pair.second);
		if (selected >= (int) rows.size())
			selected = std::max(0, (int) rows.size() - 1);
		if (rows.empty())
			selected = -1;
		ensureVisible = true;
	}

	void moveSelection(int delta) {
		if (rows.empty())
			return;
		selected = math::clamp(selected + delta, 0, (int) rows.size() - 1);
		ensureVisible = true;
	}

	void setResult(const std::string& title, const std::string& detail, bool error) {
		result.active = true;
		result.error = error;
		result.title = title;
		result.detail = detail;
	}

	void executeRow(int idx, int mode) {
		if (idx < 0 || idx >= (int) rows.size())
			return;
		const LauncherRow& row = rows[idx];
		if (row.command) {
			if (row.commandIndex < 0 || row.commandIndex >= (int) paletteCommands.size())
				return;
			const commands::Command cmd = paletteCommands[row.commandIndex];
			if (!cmd.isEnabled()) {
				setResult(cmd.displayPaletteTitle(), string::translate("Tools.launcher.unavailable"), true);
				return;
			}
			closeSelf();
			if (cmd.run)
				cmd.run();
			return;
		}
		std::string name = row.key;
		if (mode == 2) {
			closeSelf();
			scriptPanelOpenScript(name);
			return;
		}
		if (mode == 1) {
			std::string out, err, created;
			bool ok = ensureToolActive(name, false, &created, &out, &err);
			if (ok) {
				std::string detail = string::f(string::translate("Script.attachmentEnabled"), name.c_str());
				if (!out.empty())
					detail += "\n" + out;
				logConsole(detail, false);
				recordRecent(name);
				showToast(string::f(string::translate("Script.attached"), name.c_str()), detail, false);
				closeSelf();
			}
			else {
				std::string detail = summarizeErr(err);
				logConsole(detail, true);
				setResult(string::translate("Script.toolsUse"), detail, true);
				snapshot = loadSnapshot();
				refreshPaletteCommands();
				rebuild();
			}
			return;
		}
		// Run the tool.
		ToolItem item;
		for (const ToolItem& t : snapshot.tools) {
			if (t.name == name) {
				item = t;
				break;
			}
		}
		RunResult rr = runToolItem(item, false);
		std::string detail = runFeedbackDetail(rr);
		logConsole(detail, !rr.ok);
		if (rr.ok && detail.empty()) {
			showToast(string::f(string::translate("Tools.feedback.runTitle"), name.c_str(), rr.ms), "", false);
			closeSelf();
			return;
		}
		setResult(string::f(string::translate("Tools.feedback.runTitle"), name.c_str(), rr.ms), detail, !rr.ok);
		loadRecent();
		recent = gRecentTools;
		snapshot = loadSnapshot();
		refreshPaletteCommands();
		rebuild();
	}

	void executeSelected(int mode) {
		if (selected < 0 || selected >= (int) rows.size())
			return;
		executeRow(selected, mode);
	}

	void step() override {
		if (!APP || !APP->window)
			return;
		NVGcontext* vg = APP->window->vg;
		if (parent) {
			math::Vec ps = parent->box.size;
			float w = std::min(760.f, std::max(380.f, ps.x - 80.f));
			w = std::min(w, std::max(260.f, ps.x - 20.f));
			// Compute height from result lines and visible rows.
			float resultH = 0.f;
			if (result.active) {
				std::vector<std::string> lines = wrapLines(vg, result.detail, 11.f, FONT_REGULAR, w - 36.f, 5);
				resultH = 32.f + std::max(1, (int) lines.size()) * 15.f;
			}
			visibleRows = std::max(1, std::min(9, (int) rows.size()));
			float listH = rows.empty() ? 54.f : (visibleRows * 42.f + 8.f);
			float h = 50.f + listH + resultH + 34.f;
			box.size = math::Vec(w, h);
			box.pos = math::Vec((ps.x - w) * 0.5f, std::max(48.f, ps.y * 0.12f));
			if (box.pos.y + box.size.y > ps.y - 12.f)
				box.pos.y = std::max(12.f, ps.y - 12.f - box.size.y);
		}
		searchField->box.pos = math::Vec(12.f, 9.f);
		searchField->box.size = math::Vec(std::max(80.f, box.size.x - 24.f), 34.f);
		if (!focusedOnce) {
			focusedOnce = true;
			if (APP->event)
				APP->event->setSelectedWidget(searchField);
		}
		Widget::step();
	}

	void draw(const DrawArgs& args) override {
		const ToolsPalette& p = getPalette();
		NVGcontext* vg = args.vg;
		math::Vec mouse = APP->scene ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);
		hits.clear();
		math::Rect panel(0.f, 0.f, box.size.x, box.size.y);
		drawShadow(vg, panel, 8.f, p.shadow);
		drawRoundRect(vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, 8.f, p.panel, p.panelBorder);
		drawLine(vg, 0.f, 49.5f, box.size.x, 49.5f, p.headerBorder);
		float listTop = 50.f;
		float listH = rows.empty() ? 54.f : (visibleRows * 42.f + 8.f);
		if (rows.empty()) {
			drawText(vg, string::translate("Tools.launcher.empty"), box.size.x * 0.5f, listTop + 27.f, 12.f, FONT_REGULAR, p.muted,
				NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		}
		else {
			if (ensureVisible) {
				if (selected < scrollRow)
					scrollRow = selected;
				else if (selected >= scrollRow + visibleRows)
					scrollRow = selected - visibleRows + 1;
				ensureVisible = false;
			}
			int maxScroll = std::max(0, (int) rows.size() - visibleRows);
			scrollRow = math::clamp(scrollRow, 0, maxScroll);
			nvgSave(vg);
			nvgScissor(vg, 1.f, listTop, box.size.x - 2.f, listH);
			for (int r = 0; r < visibleRows; r++) {
				int idx = scrollRow + r;
				if (idx >= (int) rows.size())
					break;
				const LauncherRow& row = rows[idx];
				float y = listTop + 4.f + r * 42.f;
				math::Rect rr(6.f, y, box.size.x - 12.f, 38.f);
				bool sel = (idx == selected);
				if (sel)
					drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 5.f, p.accentSoft);
				else if (rr.contains(mouse))
					drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 5.f, p.controlHover);
				float iconX = rr.pos.x + 10.f;
				if (!row.command && row.favorite) {
					drawIcon(vg, "star-filled", math::Vec(iconX, rr.pos.y + 12.f), 14.f, p.warning);
					iconX += 18.f;
				}
				NVGcolor iconColor = (row.command && row.disabled) ? color::alpha(p.muted, 0.55f) : (row.command ? p.muted : p.accent);
				drawIcon(vg, row.icon.empty() ? (row.command ? "terminal" : "file-text") : row.icon,
					math::Vec(iconX, rr.pos.y + 12.f), 14.f, iconColor);
				float textX = iconX + 22.f;
				std::string right;
				if (row.command) {
					if (row.disabled)
						right = string::translate("Tools.launcher.unavailable");
					else {
						right = row.category.empty() ? string::translate("Tools.launcher.categoryCommand") : row.category;
						if (row.checked)
							right += "  " CHECKMARK_STRING;
					}
				}
				else {
					right = string::translate("Tools.launcher.categoryTool");
					if (row.inPatch)
						right = string::translate(row.patchEnabled ? "Script.patchActive" : "Script.patchInactive") + " · " + right;
				}
				float rightW = measureText(vg, right, 10.f, FONT_MEDIUM);
				NVGcolor titleColor = (row.command && row.disabled) ? color::alpha(p.muted, 0.7f) : p.text;
				std::string title = ellipsize(vg, row.title, 12.5f, FONT_SEMIBOLD, std::max(40.f, box.size.x - textX - 20.f - rightW - 12.f));
				drawText(vg, title, textX, rr.pos.y + 14.f, 12.5f, FONT_SEMIBOLD, titleColor);
				std::string detail = row.detail;
				if (!row.command && row.hasBuildPanel)
					detail += std::string(detail.empty() ? "" : "  ·  ") + string::translate("Tools.cap.interfaceShort");
				if (!row.command && row.hasOnTick)
					detail += std::string(detail.empty() ? "" : "  ·  ") + string::translate("Tools.cap.onTick");
				drawText(vg, ellipsize(vg, detail, 10.5f, FONT_REGULAR, std::max(30.f, box.size.x - textX - 20.f - rightW - 12.f)),
					textX, rr.pos.y + 29.f, 10.5f, FONT_REGULAR, p.muted);
				drawText(vg, right, box.size.x - 14.f, rr.pos.y + 14.f, 10.f, FONT_MEDIUM, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				hits.push_back(LauncherHit{rr, idx});
			}
			nvgRestore(vg);
			if ((int) rows.size() > visibleRows) {
				float trackH = listH - 8.f;
				float barH = std::max(20.f, trackH * visibleRows / (float) rows.size());
				float t = (float) scrollRow / std::max(1, (int) rows.size() - visibleRows);
				float barY = listTop + 4.f + (trackH - barH) * t;
				drawRoundRect(vg, box.size.x - 4.f, barY, 3.f, barH, 1.5f, color::alpha(p.muted, 0.35f));
			}
		}
		float y = listTop + listH;
		if (result.active) {
			drawLine(vg, 0.f, y + 0.5f, box.size.x, y + 0.5f, p.headerBorder);
			float x = 18.f;
			float w = box.size.x - 36.f;
			NVGcolor c = result.error ? p.danger : p.success;
			drawText(vg, ellipsize(vg, result.title, 11.5f, FONT_SEMIBOLD, w), x, y + 16.f, 11.5f, FONT_SEMIBOLD, c);
			y += 30.f;
			std::vector<std::string> lines = wrapLines(vg, result.detail, 11.f, FONT_REGULAR, w, 5);
			for (const std::string& line : lines) {
				drawText(vg, line, x, y + 6.f, 11.f, FONT_REGULAR, result.error ? p.danger : p.muted);
				y += 15.f;
			}
		}
		// Footer hints
		float footerY = box.size.y - 16.f;
		static std::string enterKey = widget::getKeyCommandName(GLFW_KEY_ENTER, 0);
		static std::string ctrlEnterKey = widget::getKeyCommandName(GLFW_KEY_ENTER, RACK_MOD_CTRL);
		static std::string altEnterKey = widget::getKeyCommandName(GLFW_KEY_ENTER, RACK_MOD_ALT);
		std::string hints = enterKey + " " + string::translate("Tools.launcher.hintRun") +
			"   " + ctrlEnterKey + " " + string::translate("Tools.launcher.hintUse") +
			"   " + altEnterKey + " " + string::translate("Tools.launcher.hintEdit") +
			"   Esc " + string::translate("Tools.launcher.hintClose");
		drawText(vg, ellipsize(vg, hints, 10.f, FONT_REGULAR, box.size.x - 28.f), 14.f, footerY, 10.f, FONT_REGULAR, p.muted);
		Widget::draw(args);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
				if (it->r.contains(e.pos)) {
					selected = it->row;
					executeSelected(0);
					e.consume(this);
					return;
				}
			}
			if (searchField && APP && APP->event)
				APP->event->setSelectedWidget(searchField);
			e.consume(this);
			return;
		}
		OpaqueWidget::onButton(e);
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		OpaqueWidget::onHoverScroll(e);
		if (e.isConsumed())
			return;
		int delta = (int) std::round(e.scrollDelta.y);
		scrollRow = math::clamp(scrollRow - delta, 0, std::max(0, (int) rows.size() - visibleRows));
		ensureVisible = false;
		e.consume(this);
	}
};


struct LauncherOverlay : ui::MenuOverlay {
	ToolLauncherPanel* panel = NULL;

	LauncherOverlay(const std::string& query) {
		bgColor = getPalette().overlay;
		panel = new ToolLauncherPanel(query);
		addChild(panel);
	}

	void step() override {
		bgColor = getPalette().overlay;
		MenuOverlay::step();
	}
};


static LauncherOverlay* findLauncherOverlay() {
	if (!APP || !APP->scene)
		return NULL;
	for (widget::Widget* child : APP->scene->children) {
		if (LauncherOverlay* overlay = dynamic_cast<LauncherOverlay*>(child)) {
			if (overlay->isVisible() && !overlay->requestedDelete)
				return overlay;
		}
	}
	return NULL;
}


static void showMenuToastResult(const std::string& name, const RunResult& r, bool forUse) {
	std::string detail = runFeedbackDetail(r);
	std::string title;
	if (forUse) {
		title = string::f(string::translate("Script.attached"), name.c_str());
	}
	else {
		title = string::f(string::translate("Tools.feedback.runTitle"), name.c_str(), r.ms);
	}
	showToast(title, detail, !r.ok);
}


} // namespace (anonymous)
} // namespace toolsui

using namespace toolsui;


void toolsManagerOpen(int page) {
	if (!APP || !APP->scene)
		return;
	toolsManagerClose();
	toolLauncherClose();
	ToolsOverlay* overlay = new ToolsOverlay(page);
	APP->scene->addChild(overlay);
}


bool toolsManagerIsOpen() {
	ToolsOverlay* overlay = findToolsOverlay();
	return overlay && overlay->isVisible();
}


int toolsManagerPage() {
	ToolsOverlay* overlay = findToolsOverlay();
	if (!overlay || !overlay->panel)
		return -1;
	return overlay->panel->page;
}


void toolsManagerClose() {
	if (!APP || !APP->scene)
		return;
	for (widget::Widget* child : APP->scene->children) {
		if (ToolsOverlay* overlay = dynamic_cast<ToolsOverlay*>(child)) {
			overlay->hide();
			overlay->requestDelete();
		}
	}
}


void toolLauncherOpen(const std::string& initialQuery) {
	if (!APP || !APP->scene)
		return;
	toolsManagerClose();
	toolLauncherClose();
	LauncherOverlay* overlay = new LauncherOverlay(initialQuery);
	APP->scene->addChild(overlay);
}


bool toolLauncherIsOpen() {
	LauncherOverlay* overlay = findLauncherOverlay();
	return overlay && overlay->isVisible();
}


void toolLauncherClose() {
	if (!APP || !APP->scene)
		return;
	for (widget::Widget* child : APP->scene->children) {
		if (LauncherOverlay* overlay = dynamic_cast<LauncherOverlay*>(child)) {
			overlay->hide();
			overlay->requestDelete();
		}
	}
}


bool toolRunByName(const std::string& rawName, bool builtin) {
	Snapshot snap = loadSnapshot();
	std::string name = scriptrepo::normalizeName(rawName);
	const ToolItem* found = NULL;
	if (builtin) {
		for (const ToolItem& t : snap.examples)
			if (t.name == name)
				found = &t;
	}
	else {
		for (const ToolItem& t : snap.tools)
			if (t.name == name)
				found = &t;
	}
	if (!found) {
		showToast(string::translate("Script.error.notFound"), "", true);
		return false;
	}
	ToolItem copy = *found;
	RunResult r = runToolItem(copy, builtin);
	std::string detail = runFeedbackDetail(r);
	logConsole(detail, !r.ok);
	showMenuToastResult(copy.name, r, false);
	return r.ok;
}


bool toolRunFavorite(int index) {
	loadRecent();
	std::vector<ToolSummary> all = listTools();
	std::vector<std::string> favorites;
	for (const ToolSummary& t : all) {
		if (!t.builtin && t.favorite)
			favorites.push_back(t.name);
	}
	std::sort(favorites.begin(), favorites.end());
	if (index < 0 || index >= (int) favorites.size())
		return false;
	return toolRunByName(favorites[index], false);
}


void toolsImportDialog() {
	if (!APP || !APP->scene)
		return;
	osdialog_filters* filters = osdialog_filters_parse("AngelScript (.as):as");
	char* pathC = osdialog_file(OSDIALOG_OPEN, scriptrepo::userDir().c_str(), NULL, filters);
	if (filters)
		osdialog_filters_free(filters);
	if (!pathC)
		return;
	std::string path = pathC;
	std::free(pathC);
	std::string created, err;
	if (scriptrepo::importTool(path, &created, &err)) {
		recordRecent(created);
		showToast(string::f(string::translate("Script.toolsImported"), created.c_str()), "", false);
	}
	else {
		showToast(string::translate("Script.toolsImport"), summarizeErr(err), true);
	}
}


} // namespace app
} // namespace rack
