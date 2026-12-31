#include <app/PanelDesigner.hpp>
#include <app/PresentationView.hpp>
#include <app/Scene.hpp>
#include <app/Document.hpp>
#include <app/PanelRuntime.hpp>
#include <app/PanelDesign.hpp>
#include <app/Subpatch.hpp>
#include <app/Theme.hpp>
#include <context.hpp>
#include <asset.hpp>
#include <string.hpp>
#include <system.hpp>
#include <ui/Icon.hpp>
#include <ui/TextField.hpp>
#include <window/Window.hpp>
#include <color.hpp>
#include <history.hpp>
#include <settings.hpp>
#include <widget/OpaqueWidget.hpp>

#include <jansson.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <vector>


namespace rack {
namespace app {


namespace {


static bool gDesignerActive = false;
static widget::Widget* gDesignerView = NULL;


static std::string tr(const char* id) {
	return string::translate(id);
}


static NVGcontext* gFontVg = NULL;
static int gFontRegular = -1;
static int gFontMedium = -1;
static int gFontSemiBold = -1;
static std::shared_ptr<window::Font> gFontRegularPtr;
static std::shared_ptr<window::Font> gFontMediumPtr;
static std::shared_ptr<window::Font> gFontSemiBoldPtr;


static void ensureFonts(NVGcontext* vg) {
	if (!vg || !APP || !APP->window)
		return;
	if (gFontVg == vg && gFontRegular >= 0)
		return;
	gFontVg = vg;
	gFontRegularPtr = APP->window->loadFont(asset::system("res/fonts/Inter-Regular.ttf"));
	gFontMediumPtr = APP->window->loadFont(asset::system("res/fonts/Inter-Medium.ttf"));
	gFontSemiBoldPtr = APP->window->loadFont(asset::system("res/fonts/Inter-SemiBold.ttf"));
	gFontRegular = gFontRegularPtr ? gFontRegularPtr->handle : -1;
	gFontMedium = gFontMediumPtr ? gFontMediumPtr->handle : -1;
	gFontSemiBold = gFontSemiBoldPtr ? gFontSemiBoldPtr->handle : -1;
	if (gFontRegular < 0)
		gFontRegular = gFontMedium;
	if (gFontMedium < 0)
		gFontMedium = gFontRegular;
	if (gFontSemiBold < 0)
		gFontSemiBold = gFontMedium;
}


static int fontHandle(int weight) {
	if (weight == 2)
		return gFontSemiBold;
	if (weight == 1)
		return gFontMedium;
	return gFontRegular;
}


static float measureText(NVGcontext* vg, const std::string& text, float size, int weight = 0, bool mono = false) {
	if (text.empty())
		return 0.f;
	ensureFonts(vg);
	(void) mono;
	int font = fontHandle(weight);
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
}


static void drawText(NVGcontext* vg, const std::string& text, float x, float y, float size, NVGcolor color,
                     int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, int weight = 0) {
	if (text.empty())
		return;
	ensureFonts(vg);
	int font = fontHandle(weight);
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, text.c_str(), NULL);
}


static std::string ellipsizeText(NVGcontext* vg, const std::string& text, float size, float maxW, int weight = 0) {
	if (text.empty() || maxW <= 0.f)
		return "";
	if (measureText(vg, text, size, weight) <= maxW)
		return text;
	std::string s = text;
	while (!s.empty() && measureText(vg, s + "…", size, weight) > maxW) {
		while (!s.empty()) {
			unsigned char c = (unsigned char) s.back();
			s.pop_back();
			if ((c & 0xC0) != 0x80)
				break;
		}
	}
	return s + "…";
}


static NVGcolor alpha(NVGcolor c, float a) {
	c.a *= a;
	return c;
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


static std::string fmtNum(double v) {
	if (!std::isfinite(v))
		v = 0.0;
	char buf[48];
	std::snprintf(buf, sizeof(buf), "%.4g", v);
	std::string s = buf;
	if (s == "-0")
		s = "0";
	return s;
}


static double parseNum(const std::string& text, bool* ok = NULL) {
	std::string s = text;
	size_t a = s.find_first_not_of(" \t\r\n");
	if (a == std::string::npos) {
		if (ok) *ok = false;
		return 0.0;
	}
	size_t b = s.find_last_not_of(" \t\r\n");
	s = s.substr(a, b - a + 1);
	char* end = NULL;
	errno = 0;
	double v = std::strtod(s.c_str(), &end);
	bool good = end && end != s.c_str() && *end == '\0' && std::isfinite(v);
	if (ok)
		*ok = good;
	return good ? v : 0.0;
}


static std::string getStr(json_t* obj, const char* key, const std::string& fallback = "") {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_string(v)) ? std::string(json_string_value(v), json_string_length(v)) : fallback;
}


static double getNum(json_t* obj, const char* key, double fallback = 0.0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_number(v)) ? json_number_value(v) : fallback;
}


static bool getBoolVal(json_t* obj, const char* key, bool fallback = false) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v)
		return fallback;
	if (json_is_boolean(v))
		return json_is_true(v);
	if (json_is_number(v))
		return json_number_value(v) != 0.0;
	return fallback;
}


struct DesignField : ui::TextField {
	std::function<void(const std::string&)> onCommit;
	std::string committed;

	DesignField() {
		box.size.y = 22.f;
	}

	void setValueText(const std::string& s) {
		text = s;
		committed = s;
		cursor = selection = (int) text.size();
	}

	void commit() {
		if (text == committed)
			return;
		committed = text;
		if (onCommit)
			onCommit(text);
	}

	void onAction(const ActionEvent& e) override {
		commit();
		ui::TextField::onAction(e);
	}

	void onDeselect(const DeselectEvent& e) override {
		commit();
		ui::TextField::onDeselect(e);
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		if ((e.action == GLFW_PRESS || e.action == GLFW_REPEAT) && e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			text = committed;
			cursor = selection = (int) text.size();
			if (APP && APP->event)
				APP->event->setSelectedWidget(NULL);
			e.consume(this);
			return;
		}
		ui::TextField::onSelectKey(e);
	}
};


struct UiButton {
	math::Rect rect;
	std::string text;
	std::string icon;
	std::function<void()> onClick;
	bool enabled = true;
	bool active = false;
	bool checked = false;
	int style = 0; // 0 normal, 1 primary, 2 checkbox, 3 danger, 4 tab, 5 icon-only
};


struct UiLabel {
	std::string text;
	float x = 0.f;
	float y = 0.f;
	float size = 10.f;
	int style = 0; // 0 normal, 1 muted, 2 accent, 3 danger, 4 title, 5 warning
	int align = 0; // 0 left, 1 center, 2 right
	int weight = 0;
};


static const char* kKinds[] = {"knob", "slider", "button", "toggle", "label", "led", "meter", "display", "custom"};
static const char* kKindKeys[] = {
	"Designer.kind.knob", "Designer.kind.slider", "Designer.kind.button", "Designer.kind.toggle",
	"Designer.kind.label", "Designer.kind.led", "Designer.kind.meter", "Designer.kind.display",
	"Designer.kind.custom"
};


static int targetIdFor(bool presentation, int64_t subpatchId) {
	return presentation ? 0 : (int) subpatchId;
}


struct DesignerWidget : widget::OpaqueWidget {
	bool presentation = true;
	int64_t subpatchId = 0;
	json_t* design = NULL;
	std::string panelName;

	std::string lastStoredDesign;
	std::string lastStoredSource;
	bool scriptAuthored = false;
	bool synced = true;
	bool promptReplace = false;

	int editView = 0;
	std::string selectedComp;
	int selectedMacro = -1;
	int inspectorTab = 0; // 0 Component, 1 Macros, 2 Views

	bool dragging = false;
	bool dragChanged = false;
	bool suppressFieldCommits = false;
	int dragMode = 0; // 0 move, 1 TL, 2 TR, 3 BL, 4 BR
	int pressedButton = -1;
	math::Vec dragStartLogical;
	double dragOrigX = 0.0, dragOrigY = 0.0, dragOrigW = 0.0, dragOrigH = 0.0;
	std::string dragCompName;

	std::string lastError;
	std::string lastErrorSource;
	bool pendingRebuild = false;

	// layout cached by rebuildUi
	float lastBoxW = 0.f, lastBoxH = 0.f;
	float topH = 44.f, paletteW = 150.f, inspectorW = 310.f, hintH = 22.f;
	math::Rect paletteRect;
	math::Rect inspectorRect;
	math::Rect viewportRect;
	// mapping computed in draw
	double targetW = 1024.0, targetH = 720.0;
	double ds = 1.0, dox = 0.0, doy = 0.0, designW = 1024.0, designH = 720.0;
	double viewScale = 1.0, viewOffX = 0.0, viewOffY = 0.0;

	std::vector<DesignField*> fields;
	std::vector<UiButton> buttons;
	std::vector<UiLabel> labels;

	static panel::Manager* panelManager() {
		if (!APP || !APP->scene || !APP->scene->document)
			return NULL;
		return APP->scene->document->panels();
	}

	static doc::Document* currentDoc() {
		return (APP && APP->scene) ? APP->scene->document : NULL;
	}

	subpatch::Info* targetInfo() {
		doc::Document* doc = currentDoc();
		if (!doc)
			return NULL;
		if (presentation)
			return doc->presentationInfo();
		subpatch::Manager& sm = subpatch::get();
		auto it = sm.subpatches.find(subpatchId);
		return it == sm.subpatches.end() ? NULL : &it->second;
	}

	json_t* currentView() {
		if (!design)
			return NULL;
		json_t* views = json_object_get(design, "views");
		if (!views || !json_is_array(views) || json_array_size(views) == 0)
			return NULL;
		if (editView < 0)
			editView = 0;
		if (editView >= (int) json_array_size(views))
			editView = (int) json_array_size(views) - 1;
		return json_array_get(views, (size_t) editView);
	}

	std::string currentViewName() {
		json_t* v = currentView();
		return getStr(v, "name", "");
	}

	json_t* currentComponents() {
		json_t* v = currentView();
		return v ? json_object_get(v, "components") : NULL;
	}

	int selectedCompIndex() {
		json_t* comps = currentComponents();
		if (!comps || !json_is_array(comps) || selectedComp.empty())
			return -1;
		size_t i;
		json_t* c;
		json_array_foreach(comps, i, c) {
			if (getStr(c, "name") == selectedComp)
				return (int) i;
		}
		return -1;
	}

	json_t* selectedCompJson() {
		int idx = selectedCompIndex();
		if (idx < 0)
			return NULL;
		json_t* comps = currentComponents();
		return comps ? json_array_get(comps, (size_t) idx) : NULL;
	}

	json_t* macrosArray() {
		if (!design)
			return NULL;
		json_t* macros = json_object_get(design, "macros");
		if (!macros || !json_is_array(macros)) {
			macros = json_array();
			json_object_set_new(design, "macros", macros);
		}
		return macros;
	}

	json_t* selectedMacroJson() {
		json_t* macros = macrosArray();
		if (!macros || selectedMacro < 0 || selectedMacro >= (int) json_array_size(macros))
			return NULL;
		return json_array_get(macros, (size_t) selectedMacro);
	}

	void removeFields() {
		suppressFieldCommits = true;
		for (DesignField* f : fields) {
			f->onCommit = nullptr;
			removeChild(f);
			delete f;
		}
		fields.clear();
		suppressFieldCommits = false;
	}

	void destroyDesign() {
		if (design) {
			json_decref(design);
			design = NULL;
		}
	}

	void clearUi() {
		removeFields();
		buttons.clear();
		labels.clear();
	}

	void loadFromStored() {
		subpatch::Info* info = targetInfo();
		if (!info) {
			closeSelf();
			return;
		}
		lastStoredDesign = info->panelDesign;
		lastStoredSource = info->panelSource;
		panelName = info->panelName;
		destroyDesign();
		scriptAuthored = false;
		synced = true;
		promptReplace = false;
		selectedComp.clear();
		selectedMacro = -1;
		dragging = false;
		if (!info->panelDesign.empty()) {
			json_error_t jerr;
			json_t* parsed = json_loads(info->panelDesign.c_str(), 0, &jerr);
			if (parsed && json_is_object(parsed)) {
				design = parsed;
			}
			else if (parsed) {
				json_decref(parsed);
				design = NULL;
			}
		}
		if (!design && !info->panelSource.empty()) {
			scriptAuthored = true;
			promptReplace = true;
		}
		if (!design && !scriptAuthored) {
			double cw = 1024.0, ch = 720.0;
			if (presentation && APP && APP->scene) {
				cw = std::max(160.0, (double) APP->scene->box.size.x);
				ch = std::max(120.0, (double) APP->scene->box.size.y);
			}
			int hp = info->panelHp > 0 ? info->panelHp : 12;
			design = paneldesign::createDefault(presentation, hp, cw, ch);
		}
		if (design) {
			json_t* views = json_object_get(design, "views");
			if (!views || !json_is_array(views) || json_array_size(views) == 0) {
				editView = 0;
			}
			else if (editView >= (int) json_array_size(views)) {
				editView = (int) json_array_size(views) - 1;
			}
			if (editView < 0)
				editView = 0;
			if (!info->panelSource.empty())
				synced = paneldesign::generateScript(design, presentation) == info->panelSource;
			else
				synced = false;
		}
		pendingRebuild = true;
	}

	void syncFromStored() {
		subpatch::Info* info = targetInfo();
		if (!info) {
			closeSelf();
			return;
		}
		if (info->panelDesign != lastStoredDesign || info->panelSource != lastStoredSource) {
			// External change (Rack undo/redo, MCP or script): abort local drag.
			dragging = false;
			dragChanged = false;
			loadFromStored();
		}
	}

	void closeSelf() {
		panelDesignerClose();
	}

	bool applyLocalDesign(bool structural = false) {
		if (!design)
			return false;
		doc::Document* doc = currentDoc();
		if (!doc)
			return false;
		json_t* args = json_object();
		json_object_set_new(args, "target", json_string(presentation ? "presentation" : "panel"));
		json_object_set_new(args, "subpatchId", json_integer(presentation ? 0 : subpatchId));
		json_object_set_new(args, "design", json_incref(design));
		if (!panelName.empty())
			json_object_set_new(args, "name", json_string(panelName.c_str()));
		json_t* res = NULL;
		std::string err;
		bool ok = doc->dispatchCall("design.set", args, true, &res, &err);
		json_decref(args);
		if (res)
			json_decref(res);
		if (!ok) {
			lastError = err.empty() ? "Invalid design" : err;
			lastErrorSource = "design.set";
			// Roll back to last valid stored design
			loadFromStored();
			pendingRebuild = true;
			return false;
		}
		lastError.clear();
		lastErrorSource.clear();
		if (subpatch::Info* info = targetInfo()) {
			lastStoredDesign = info->panelDesign;
			lastStoredSource = info->panelSource;
			panelName = info->panelName;
			synced = paneldesign::generateScript(design, presentation) == info->panelSource;
		}
		if (structural)
			pendingRebuild = true;
		return true;
	}

	bool runOp(const std::string& op, json_t* args, json_t** resultOut = NULL, bool structural = false) {
		if (!design)
			return false;
		json_t* reqArgs = args ? args : json_object();
		json_t* res = NULL;
		std::string err;
		int hpFallback = presentation ? 12 : (targetInfo() ? targetInfo()->panelHp : 12);
		bool ok = paneldesign::applyOperation(design, presentation, hpFallback, op, reqArgs, &res, &err);
		if (!args && reqArgs)
			json_decref(reqArgs);
		if (!ok) {
			lastError = err.empty() ? "Invalid design operation" : err;
			lastErrorSource = "design.op";
			if (res)
				json_decref(res);
			pendingRebuild = true;
			return false;
		}
		if (resultOut) {
			*resultOut = res;
		}
		else if (res) {
			json_decref(res);
		}
		applyLocalDesign(structural);
		return true;
	}

	// ---- coordinate mapping ----
	void updateMapping() {
		subpatch::Info* info = targetInfo();
		if (!info)
			return;
		if (presentation) {
			targetW = std::max(160.0, (double) box.size.x);
			targetH = std::max(120.0, (double) box.size.y);
			if (design) {
				designW = std::max(1.0, getNum(design, "canvasWidth", 1024.0));
				designH = std::max(1.0, getNum(design, "canvasHeight", 720.0));
			}
			else {
				designW = targetW;
				designH = targetH;
			}
			ds = std::min(targetW / designW, targetH / designH);
			dox = (targetW - designW * ds) * 0.5;
			doy = (targetH - designH * ds) * 0.5;
		}
		else {
			int hp = design ? (int) std::lround(getNum(design, "hp", info->panelHp)) : info->panelHp;
			hp = std::max(1, std::min(128, hp));
			targetW = hp * 15.0;
			targetH = 340.0;
			designW = targetW;
			designH = targetH;
			ds = 1.0;
			dox = doy = 0.0;
		}
		if (viewportRect.size.x <= 0.f || viewportRect.size.y <= 0.f) {
			viewScale = 1.0;
			viewOffX = viewOffY = 0.0;
			return;
		}
		viewScale = std::min((double) viewportRect.size.x / std::max(1.0, targetW),
		                     (double) viewportRect.size.y / std::max(1.0, targetH));
		viewScale = std::max(0.05, viewScale);
		viewOffX = viewportRect.pos.x + ((double) viewportRect.size.x - targetW * viewScale) * 0.5;
		viewOffY = viewportRect.pos.y + ((double) viewportRect.size.y - targetH * viewScale) * 0.5;
	}

	math::Vec logicalToLocal(double x, double y) const {
		double tx = dox + x * ds;
		double ty = doy + y * ds;
		return math::Vec((float) (viewOffX + tx * viewScale), (float) (viewOffY + ty * viewScale));
	}

	math::Vec localToLogical(math::Vec p) const {
		double tx = ((double) p.x - viewOffX) / viewScale;
		double ty = ((double) p.y - viewOffY) / viewScale;
		return math::Vec((float) ((tx - dox) / ds), (float) ((ty - doy) / ds));
	}

	math::Rect logicalRectToLocal(double x, double y, double w, double h) const {
		math::Vec a = logicalToLocal(x, y);
		math::Vec b = logicalToLocal(x + w, y + h);
		return math::Rect(a.x, a.y, std::max(1.f, b.x - a.x), std::max(1.f, b.y - a.y));
	}

	void componentBounds(json_t* c, double* x, double* y, double* w, double* h) {
		*x = getNum(c, "x", 0.0);
		*y = getNum(c, "y", 0.0);
		*w = getNum(c, "w", 0.0);
		*h = getNum(c, "h", 0.0);
		std::string kind = getStr(c, "kind");
		if (kind == "knob" || kind == "led") {
			double side = std::min(*w, *h);
			*x += (*w - side) * 0.5;
			*y += (*h - side) * 0.5;
			*w = side;
			*h = side;
		}
		if (kind == "label") {
			double fs = getNum(c, "fontSize", 11.0);
			std::string label = getStr(c, "label");
			int codepoints = 0;
			for (unsigned char ch : label) {
				if ((ch & 0xC0) != 0x80)
					codepoints++;
			}
			*w = std::max(fs * 2.0, codepoints * fs * 0.58);
			*h = std::max(fs * 1.4, 10.0);
		}
	}

	// ---- UI building ----
	void addButton(UiButton b) {
		buttons.push_back(std::move(b));
	}

	void addLabel(const std::string& text, float x, float y, float size = 10.f, int style = 0, int align = 0, int weight = 0) {
		UiLabel l;
		l.text = text;
		l.x = x;
		l.y = y;
		l.size = size;
		l.style = style;
		l.align = align;
		l.weight = weight;
		labels.push_back(std::move(l));
	}

	DesignField* addFieldAt(math::Rect r, const std::string& value, const std::string& placeholder,
	                        std::function<void(const std::string&)> commit) {
		DesignField* f = new DesignField;
		f->box.pos = r.pos;
		f->box.size = r.size;
		f->placeholder = placeholder;
		f->onCommit = commit;
		f->setValueText(value);
		addChild(f);
		fields.push_back(f);
		return f;
	}

	DesignField* addRowField(float x, float y, float labelW, float fieldW, const char* labelKey,
	                         const std::string& value, const std::string& placeholder,
	                         std::function<void(const std::string&)> commit) {
		addLabel(tr(labelKey), x, y + 11.f, 9.5f, 1, 0, 1);
		return addFieldAt(math::Rect(x + labelW, y, fieldW, 22.f), value, placeholder, commit);
	}

	std::string bindingModule(json_t* b) { return getStr(b, "module"); }
	std::string bindingParam(json_t* b) { return getStr(b, "param"); }

	void addBindingRows(float x, float& y, float totalW, const std::string& target, const std::string& owner,
	                    json_t* ownerJ, bool allowAdd) {
		addLabel(tr("Designer.bindings"), x, y + 10.f, 9.5f, 1, 0, 1);
		if (allowAdd) {
			UiButton add;
			float bw = std::max(60.f, measureText(APP->window->vg, tr("Designer.addBinding"), 9.f, 1) + 18.f);
			add.rect = math::Rect(x + totalW - bw, y, bw, 20.f);
			add.text = tr("Designer.addBinding");
			add.style = 1;
			add.onClick = [this, target, owner]() {
				json_t* args = json_object();
				json_object_set_new(args, "target", json_string(target.c_str()));
				json_object_set_new(args, "name", json_string(owner.c_str()));
				json_object_set_new(args, "module", json_string(""));
				json_object_set_new(args, "param", json_string(""));
				json_object_set_new(args, "min", json_real(0.0));
				json_object_set_new(args, "max", json_real(1.0));
				runOp("addBinding", args, NULL, true);
				json_decref(args);
			};
			addButton(std::move(add));
		}
		y += 24.f;
		json_t* bindings = ownerJ ? json_object_get(ownerJ, "bindings") : NULL;
		if (!bindings || !json_is_array(bindings))
			return;
		float gap = 3.f;
		float modW = 80.f, parW = 80.f, minW = 42.f, maxW = 42.f, delW = 20.f;
		float total = modW + gap + parW + gap + minW + gap + maxW + gap + delW;
		if (total > totalW) {
			float scale = totalW / total;
			modW *= scale;
			parW *= scale;
			minW *= scale;
			maxW *= scale;
			delW *= scale;
			gap *= scale;
		}
		size_t i;
		json_t* b;
		json_array_foreach(bindings, i, b) {
			if (y > box.size.y - 50.f)
				break;
			float bx = x;
			int index = (int) i;
			std::string targetCopy = target;
			std::string ownerCopy = owner;
			addFieldAt(math::Rect(bx, y, modW, 22.f), getStr(b, "module"), tr("Designer.module"),
			           [this, targetCopy, ownerCopy, index](const std::string& text) {
				           if (!design) return;
				           json_t* args = json_object();
				           json_object_set_new(args, "target", json_string(targetCopy.c_str()));
				           json_object_set_new(args, "name", json_string(ownerCopy.c_str()));
				           json_object_set_new(args, "index", json_integer(index));
				           json_object_set_new(args, "module", json_string(text.c_str()));
				           runOp("updateBinding", args);
				           json_decref(args);
			           });
			bx += modW + gap;
			addFieldAt(math::Rect(bx, y, parW, 22.f), getStr(b, "param"), tr("Designer.param"),
			           [this, targetCopy, ownerCopy, index](const std::string& text) {
				           if (!design) return;
				           json_t* args = json_object();
				           json_object_set_new(args, "target", json_string(targetCopy.c_str()));
				           json_object_set_new(args, "name", json_string(ownerCopy.c_str()));
				           json_object_set_new(args, "index", json_integer(index));
				           json_object_set_new(args, "param", json_string(text.c_str()));
				           runOp("updateBinding", args);
				           json_decref(args);
			           });
			bx += parW + gap;
			addFieldAt(math::Rect(bx, y, minW, 22.f), fmtNum(getNum(b, "min", 0.0)), tr("Designer.min"),
			           [this, targetCopy, ownerCopy, index](const std::string& text) {
				           bool ok = false;
				           double v = parseNum(text, &ok);
				           if (!ok) { lastError = tr("Designer.invalidNumber"); lastErrorSource = "field"; pendingRebuild = true; return; }
				           json_t* args = json_object();
				           json_object_set_new(args, "target", json_string(targetCopy.c_str()));
				           json_object_set_new(args, "name", json_string(ownerCopy.c_str()));
				           json_object_set_new(args, "index", json_integer(index));
				           json_object_set_new(args, "min", json_real(v));
				           runOp("updateBinding", args);
				           json_decref(args);
			           });
			bx += minW + gap;
			addFieldAt(math::Rect(bx, y, maxW, 22.f), fmtNum(getNum(b, "max", 1.0)), tr("Designer.max"),
			           [this, targetCopy, ownerCopy, index](const std::string& text) {
				           bool ok = false;
				           double v = parseNum(text, &ok);
				           if (!ok) { lastError = tr("Designer.invalidNumber"); lastErrorSource = "field"; pendingRebuild = true; return; }
				           json_t* args = json_object();
				           json_object_set_new(args, "target", json_string(targetCopy.c_str()));
				           json_object_set_new(args, "name", json_string(ownerCopy.c_str()));
				           json_object_set_new(args, "index", json_integer(index));
				           json_object_set_new(args, "max", json_real(v));
				           runOp("updateBinding", args);
				           json_decref(args);
			           });
			bx += maxW + gap;
			UiButton del;
			del.rect = math::Rect(bx, y, delW, 22.f);
			del.icon = "x";
			del.style = 5;
			del.text = "";
			del.onClick = [this, targetCopy, ownerCopy, index]() {
				json_t* args = json_object();
				json_object_set_new(args, "target", json_string(targetCopy.c_str()));
				json_object_set_new(args, "name", json_string(ownerCopy.c_str()));
				json_object_set_new(args, "index", json_integer(index));
				runOp("removeBinding", args, NULL, true);
				json_decref(args);
			};
			addButton(std::move(del));
			y += 26.f;
		}
	}

	void rebuildUi() {
		clearUi();
		if (!APP || !APP->window || !APP->window->vg)
			return;
		NVGcontext* vg = APP->window->vg;
		ensureFonts(vg);
		float W = box.size.x, H = box.size.y;
		lastBoxW = W;
		lastBoxH = H;
		paletteRect = math::Rect(8.f, topH + 8.f, paletteW, std::max(40.f, H - topH - 8.f - hintH - 8.f));
		inspectorRect = math::Rect(W - inspectorW - 8.f, topH + 8.f, inspectorW, std::max(40.f, H - topH - 8.f - hintH - 8.f));
		float canvasX = paletteRect.pos.x + paletteRect.size.x + 8.f;
		float canvasW = std::max(80.f, inspectorRect.pos.x - canvasX - 8.f);
		viewportRect = math::Rect(canvasX, topH + 8.f, canvasW, std::max(40.f, H - topH - 8.f - hintH - 8.f));

		// Top bar buttons (right to left): Close, Preview, Redo, Undo
		if (!promptReplace) {
			float bx = W - 8.f;
			auto addTop = [&](const char* key, const char* icon, std::function<void()> fn, int style = 0) {
				std::string label = tr(key);
				float tw = measureText(vg, label, 10.5f, 1);
				float bw = std::max(44.f, tw + (icon && *icon ? 38.f : 22.f));
				bx -= bw;
				UiButton b;
				b.rect = math::Rect(bx, 9.f, bw, 26.f);
				b.text = label;
				b.icon = icon ? icon : "";
				b.style = style;
				b.onClick = fn;
				addButton(std::move(b));
				bx -= 6.f;
			};
			addTop("Designer.close", "x", [this]() { closeSelf(); });
			addTop("Designer.preview", "play", [this]() {
				if (design && !applyLocalDesign())
					return;
				if (presentation) {
					panelDesignerClose();
					presentationSetActive(true);
				}
				else {
					panelDesignerClose();
				}
			}, 1);
			addTop("Designer.redo", "redo-2", [this]() {
				if (APP && APP->history)
					APP->history->redo();
			});
			addTop("Designer.undo", "undo-2", [this]() {
				if (APP && APP->history)
					APP->history->undo();
			});
		}

		if (promptReplace) {
			float cw = std::min(560.f, W - 80.f);
			float ch = 190.f;
			float cx = (W - cw) * 0.5f;
			float cy = std::max(topH + 20.f, (H - ch) * 0.5f - 20.f);
			addLabel(tr("Designer.scriptTitle"), W * 0.5f, cy + 30.f, 16.f, 4, 1, 2);
			addLabel(tr("Designer.scriptBody"), W * 0.5f, cy + 78.f, 11.f, 1, 1, 1);
			UiButton replace;
			replace.rect = math::Rect(cx + cw * 0.5f - 176.f, cy + ch - 48.f, 180.f, 28.f);
			replace.text = tr("Designer.replaceWithDesign");
			replace.style = 1;
			replace.onClick = [this]() {
				subpatch::Info* info = targetInfo();
				if (!info)
					return;
				double cw2 = 1024.0, ch2 = 720.0;
				if (presentation && APP && APP->scene) {
					cw2 = std::max(160.0, (double) APP->scene->box.size.x);
					ch2 = std::max(120.0, (double) APP->scene->box.size.y);
				}
				int hp = info->panelHp > 0 ? info->panelHp : 12;
				json_t* d = paneldesign::createDefault(presentation, hp, cw2, ch2);
				if (design)
					json_decref(design);
				design = d;
				scriptAuthored = false;
				promptReplace = false;
				selectedComp.clear();
				selectedMacro = -1;
				editView = 0;
				applyLocalDesign(true);
				pendingRebuild = true;
			};
			addButton(std::move(replace));
			UiButton cancel;
			cancel.rect = math::Rect(cx + cw * 0.5f + 14.f, cy + ch - 48.f, 120.f, 28.f);
			cancel.text = tr("Designer.cancel");
			cancel.style = 0;
			cancel.onClick = [this]() { closeSelf(); };
			addButton(std::move(cancel));
			return;
		}

		// Palette
		addLabel(tr("Designer.palette"), paletteRect.pos.x + 10.f, paletteRect.pos.y + 16.f, 10.f, 1, 0, 1);
		float py = paletteRect.pos.y + 32.f;
		for (size_t i = 0; i < sizeof(kKinds) / sizeof(kKinds[0]); i++) {
			if (py + 26.f > paletteRect.pos.y + paletteRect.size.y - 4.f)
				break;
			std::string kind = kKinds[i];
			UiButton b;
			b.rect = math::Rect(paletteRect.pos.x + 8.f, py, paletteRect.size.x - 16.f, 26.f);
			b.text = tr(kKindKeys[i]);
			b.style = 0;
			b.onClick = [this, kind]() {
				if (!design)
					return;
				std::string viewName = currentViewName();
				json_t* args = json_object();
				json_object_set_new(args, "kind", json_string(kind.c_str()));
				json_object_set_new(args, "view", json_string(viewName.c_str()));
				json_t* res = NULL;
				if (runOp("addComponent", args, &res, true)) {
					if (res && json_is_object(res)) {
						json_t* comp = json_object_get(res, "component");
						std::string name = getStr(comp, "name");
						if (!name.empty())
							selectedComp = name;
					}
					inspectorTab = 0;
				}
				if (res)
					json_decref(res);
				json_decref(args);
				pendingRebuild = true;
			};
			addButton(std::move(b));
			py += 30.f;
		}

		// Inspector tabs
		float ix = inspectorRect.pos.x;
		float iy = inspectorRect.pos.y;
		float labelInset = 12.f;
		float fieldX = ix + 98.f;
		float fieldW = inspectorRect.size.x - 110.f;
		float contentTop = iy + 42.f;
		float tabW = (inspectorRect.size.x - 16.f) / 3.f;
		const char* tabKeys[3] = {"Designer.tab.component", "Designer.tab.macros", "Designer.tab.views"};
		for (int i = 0; i < 3; i++) {
			UiButton b;
			b.rect = math::Rect(ix + 8.f + i * tabW, iy + 8.f, tabW - 4.f, 26.f);
			b.text = tr(tabKeys[i]);
			b.style = 4;
			b.active = inspectorTab == i;
			b.onClick = [this, i]() {
				inspectorTab = i;
				pendingRebuild = true;
			};
			addButton(std::move(b));
		}

		if (inspectorTab == 0) {
			json_t* comp = selectedCompJson();
			if (!comp) {
				// Panel-level metadata when nothing is selected
				float my = contentTop;
				auto addMetaStr = [&](float& yy, const char* labelKey, const char* key, const std::string& value, const std::string& placeholder = "") {
					addLabel(tr(labelKey), ix + labelInset, yy + 11.f, 9.5f, 1, 0, 1);
					std::string keyCopy = key;
					addFieldAt(math::Rect(fieldX, yy, fieldW, 22.f), value, placeholder,
					           [this, keyCopy](const std::string& text) {
						           json_t* args = json_object();
						           json_object_set_new(args, keyCopy.c_str(), json_string(text.c_str()));
						           runOp("update", args);
						           json_decref(args);
					           });
					yy += 28.f;
				};
				auto addMetaNum = [&](float& yy, const char* labelKey, const char* key, double value, bool structural) {
					addLabel(tr(labelKey), ix + labelInset, yy + 11.f, 9.5f, 1, 0, 1);
					std::string keyCopy = key;
					addFieldAt(math::Rect(fieldX, yy, fieldW, 22.f), fmtNum(value), "",
					           [this, keyCopy, structural](const std::string& text) {
						           bool ok = false;
						           double v = parseNum(text, &ok);
						           if (!ok) { lastError = tr("Designer.invalidNumber"); lastErrorSource = "field"; pendingRebuild = true; return; }
						           json_t* args = json_object();
						           if (keyCopy == "hp") {
							           double r = std::round(v);
							           json_object_set_new(args, "hp", json_integer((json_int_t) r));
						           }
						           else {
							           json_object_set_new(args, keyCopy.c_str(), json_real(v));
						           }
						           runOp("update", args, NULL, structural);
						           json_decref(args);
					           });
					yy += 28.f;
				};
				addMetaStr(my, "Designer.panelTitle", "title", getStr(design, "title"));
				addMetaStr(my, "Designer.background", "background", getStr(design, "background"), "#RRGGBB");
				addMetaStr(my, "Designer.accent", "accent", getStr(design, "accent"), "#RRGGBB");
				if (presentation) {
					addMetaNum(my, "Designer.canvasWidth", "canvasWidth", getNum(design, "canvasWidth", 1024.0), true);
					addMetaNum(my, "Designer.canvasHeight", "canvasHeight", getNum(design, "canvasHeight", 720.0), true);
				}
				else {
					addMetaNum(my, "Designer.hpWidth", "hp", getNum(design, "hp", 12), true);
				}
				addLabel(tr("Designer.noSelection"), ix + inspectorRect.size.x * 0.5f, my + 24.f, 10.f, 1, 1, 1);
				return;
			}
			std::string compName = getStr(comp, "name");
			std::string kind = getStr(comp, "kind");
			// helper to bind a component string field
			auto addCompStrField = [&](float& y, const char* labelKey, const char* key, const std::string& value, const std::string& placeholder = "") {
				addLabel(tr(labelKey), ix + labelInset, y + 11.f, 9.5f, 1, 0, 1);
				std::string compNameCopy = compName;
				std::string keyCopy = key;
				addFieldAt(math::Rect(fieldX, y, fieldW, 22.f), value, placeholder,
				           [this, compNameCopy, keyCopy](const std::string& text) {
					           if (!design) return;
					           json_t* args = json_object();
					           json_object_set_new(args, "name", json_string(compNameCopy.c_str()));
					           json_object_set_new(args, keyCopy.c_str(), json_string(text.c_str()));
					           runOp("updateComponent", args);
					           json_decref(args);
				           });
				y += 28.f;
			};
			auto addCompNumField = [&](float& y, const char* labelKey, const char* key, double value) {
				addLabel(tr(labelKey), ix + labelInset, y + 11.f, 9.5f, 1, 0, 1);
				std::string compNameCopy = compName;
				std::string keyCopy = key;
				addFieldAt(math::Rect(fieldX, y, fieldW, 22.f), fmtNum(value), "",
				           [this, compNameCopy, keyCopy](const std::string& text) {
					           bool ok = false;
					           double v = parseNum(text, &ok);
					           if (!ok) { lastError = tr("Designer.invalidNumber"); lastErrorSource = "field"; pendingRebuild = true; return; }
					           if (!design) return;
					           json_t* args = json_object();
					           json_object_set_new(args, "name", json_string(compNameCopy.c_str()));
					           if (keyCopy == "radius") {
						           json_object_set_new(args, "radius", json_real(v));
					           }
					           else if (keyCopy == "fontSize") {
						           json_object_set_new(args, "fontSize", json_real(v));
					           }
					           else if (keyCopy == "value") {
						           json_object_set_new(args, "value", json_real(std::max(0.0, std::min(1.0, v))));
					           }
					           else {
						           json_object_set_new(args, keyCopy.c_str(), json_real(v));
					           }
					           runOp("updateComponent", args);
					           json_decref(args);
				           });
				y += 28.f;
			};
			float y = contentTop;
			addCompStrField(y, "Designer.label", "label", getStr(comp, "label"));
			addCompNumField(y, "Designer.x", "x", getNum(comp, "x", 0.0));
			addCompNumField(y, "Designer.y", "y", getNum(comp, "y", 0.0));
			if (kind == "knob" || kind == "led") {
				double r = std::min(getNum(comp, "w", 20.0), getNum(comp, "h", 20.0)) * 0.5;
				addCompNumField(y, "Designer.radius", "radius", r);
			}
			else if (kind == "label") {
				addCompNumField(y, "Designer.fontSize", "fontSize", getNum(comp, "fontSize", 11.0));
			}
			else {
				addCompNumField(y, "Designer.width", "w", getNum(comp, "w", 20.0));
				addCompNumField(y, "Designer.height", "h", getNum(comp, "h", 20.0));
			}
			if (kind != "label") {
				addCompNumField(y, "Designer.value", "value", getNum(comp, "value", 0.5));
			}
			if (kind != "label" && kind != "meter" && kind != "led") {
				addCompStrField(y, "Designer.color", "color", getStr(comp, "color"), "#RRGGBB");
			}
			if (kind != "label" && kind != "led") {
				addCompStrField(y, "Designer.background", "background", getStr(comp, "background"), "#RRGGBB");
			}
			if (kind != "label" && kind != "custom") {
				addCompStrField(y, "Designer.macro", "macro", getStr(comp, "macro"), tr("Designer.none"));
			}
			if (kind == "button" || kind == "toggle") {
				addCompStrField(y, "Designer.viewTarget", "viewTarget", getStr(comp, "viewTarget"), tr("Designer.none"));
			}
			// Checkboxes
			auto addCompCheck = [&](float& yy, const char* labelKey, const char* key, bool checked) {
				if (yy + 22.f > inspectorRect.pos.y + inspectorRect.size.y - 10.f)
					return;
				UiButton b;
				float tw = measureText(vg, tr(labelKey), 9.5f, 1);
				b.rect = math::Rect(ix + labelInset, yy, std::min(fieldW, tw + 28.f), 20.f);
				b.text = tr(labelKey);
				b.style = 2;
				b.checked = checked;
				std::string compNameCopy = compName;
				std::string keyCopy = key;
				b.onClick = [this, compNameCopy, keyCopy, checked]() {
					if (!design) return;
					json_t* args = json_object();
					json_object_set_new(args, "name", json_string(compNameCopy.c_str()));
					json_object_set_new(args, keyCopy.c_str(), json_boolean(!checked));
					runOp("updateComponent", args, NULL, true);
					json_decref(args);
				};
				addButton(std::move(b));
				yy += 24.f;
			};
			addCompCheck(y, "Designer.visible", "visible", getBoolVal(comp, "visible", true));
			addCompCheck(y, "Designer.enabled", "enabled", getBoolVal(comp, "enabled", true));
			if (kind == "slider")
				addCompCheck(y, "Designer.horizontal", "horizontal", getBoolVal(comp, "horizontal", false));
			if (kind != "label" && kind != "custom") {
				y += 2.f;
				addBindingRows(ix + labelInset, y, inspectorRect.size.x - 24.f, "component", compName, comp, true);
			}
			// Delete component button at bottom
			float delY = inspectorRect.pos.y + inspectorRect.size.y - 32.f;
			UiButton del;
			del.rect = math::Rect(ix + labelInset, delY, inspectorRect.size.x - 24.f, 24.f);
			del.text = tr("Designer.deleteComponent");
			del.style = 3;
			del.onClick = [this, compName]() {
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(compName.c_str()));
				runOp("removeComponent", args, NULL, true);
				json_decref(args);
				selectedComp.clear();
			};
			addButton(std::move(del));
			return;
		}

		if (inspectorTab == 1) {
			json_t* macros = macrosArray();
			float y = contentTop;
			UiButton addM;
			addM.rect = math::Rect(ix + labelInset, y, inspectorRect.size.x - 24.f, 24.f);
			addM.text = tr("Designer.addMacro");
			addM.style = 1;
			addM.onClick = [this]() {
				json_t* args = json_object();
				json_t* res = NULL;
				if (runOp("addMacro", args, &res, true)) {
					if (res) {
						json_t* m = json_object_get(res, "macro");
						std::string name = getStr(m, "name");
						json_t* macros2 = macrosArray();
						if (macros2) {
							selectedMacro = (int) json_array_size(macros2) - 1;
						}
						(void) name;
					}
				}
				if (res) json_decref(res);
				json_decref(args);
			};
			addButton(std::move(addM));
			y += 30.f;
			int count = macros && json_is_array(macros) ? (int) json_array_size(macros) : 0;
			if (count == 0) {
				addLabel(tr("Designer.noMacros"), ix + inspectorRect.size.x * 0.5f, y + 16.f, 10.f, 1, 1, 1);
				y += 30.f;
			}
			int show = std::min(count, 8);
			for (int i = 0; i < show; i++) {
				json_t* m = json_array_get(macros, (size_t) i);
				UiButton b;
				b.rect = math::Rect(ix + labelInset, y, inspectorRect.size.x - 24.f, 22.f);
				b.text = getStr(m, "name") + "   " + fmtNum(getNum(m, "value", 0.5));
				b.style = 4;
				b.active = selectedMacro == i;
				b.onClick = [this, i]() { selectedMacro = i; pendingRebuild = true; };
				addButton(std::move(b));
				y += 25.f;
			}
			if (selectedMacro >= count)
				selectedMacro = count - 1;
			json_t* m = selectedMacroJson();
			if (!m)
				return;
			std::string macroName = getStr(m, "name");
			y += 4.f;
			addLabel(tr("Designer.macroName"), ix + labelInset, y + 11.f, 9.5f, 1, 0, 1);
			addFieldAt(math::Rect(fieldX, y, fieldW, 22.f), macroName, tr("Designer.macroName"),
			           [this, macroName](const std::string& text) {
				           if (!design) return;
				           json_t* args = json_object();
				           json_object_set_new(args, "name", json_string(macroName.c_str()));
				           json_object_set_new(args, "newName", json_string(text.c_str()));
				           runOp("updateMacro", args, NULL, true);
				           json_decref(args);
			           });
			y += 28.f;
			addLabel(tr("Designer.macroValue"), ix + labelInset, y + 11.f, 9.5f, 1, 0, 1);
			addFieldAt(math::Rect(fieldX, y, fieldW, 22.f), fmtNum(getNum(m, "value", 0.5)), "",
			           [this, macroName](const std::string& text) {
				           bool ok = false;
				           double v = parseNum(text, &ok);
				           if (!ok) { lastError = tr("Designer.invalidNumber"); lastErrorSource = "field"; pendingRebuild = true; return; }
				           if (!design) return;
				           json_t* args = json_object();
				           json_object_set_new(args, "name", json_string(macroName.c_str()));
				           json_object_set_new(args, "value", json_real(std::max(0.0, std::min(1.0, v))));
				           runOp("updateMacro", args);
				           json_decref(args);
			           });
			y += 28.f;
			addBindingRows(ix + labelInset, y, inspectorRect.size.x - 24.f, "macro", macroName, m, true);
			float delY = inspectorRect.pos.y + inspectorRect.size.y - 32.f;
			UiButton del;
			del.rect = math::Rect(ix + labelInset, delY, inspectorRect.size.x - 24.f, 24.f);
			del.text = tr("Designer.deleteMacro");
			del.style = 3;
			del.onClick = [this, macroName]() {
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(macroName.c_str()));
				runOp("removeMacro", args, NULL, true);
				selectedMacro = -1;
				json_decref(args);
			};
			addButton(std::move(del));
			return;
		}

		// Views tab
		{
			float y = contentTop;
			UiButton addV;
			addV.rect = math::Rect(ix + labelInset, y, inspectorRect.size.x - 24.f, 24.f);
			addV.text = tr("Designer.addView");
			addV.style = 1;
			addV.onClick = [this]() {
				json_t* args = json_object();
				json_t* res = NULL;
				if (runOp("addView", args, &res, true)) {
					json_t* views = design ? json_object_get(design, "views") : NULL;
					if (views && json_is_array(views))
						editView = (int) json_array_size(views) - 1;
					selectedComp.clear();
				}
				if (res) json_decref(res);
				json_decref(args);
			};
			addButton(std::move(addV));
			y += 30.f;
			json_t* views = design ? json_object_get(design, "views") : NULL;
			int vcount = views && json_is_array(views) ? (int) json_array_size(views) : 0;
			for (int i = 0; i < vcount && i < 9; i++) {
				json_t* v = json_array_get(views, (size_t) i);
				UiButton b;
				b.rect = math::Rect(ix + labelInset, y, inspectorRect.size.x - 24.f, 22.f);
				b.text = getStr(v, "name");
				b.style = 4;
				b.active = editView == i;
				b.onClick = [this, i]() {
					editView = i;
					selectedComp.clear();
					pendingRebuild = true;
				};
				addButton(std::move(b));
				y += 25.f;
			}
			json_t* v = currentView();
			if (v) {
				std::string viewName = getStr(v, "name");
				y += 4.f;
				addLabel(tr("Designer.viewName"), ix + labelInset, y + 11.f, 9.5f, 1, 0, 1);
				addFieldAt(math::Rect(fieldX, y, fieldW, 22.f), viewName, tr("Designer.viewName"),
				           [this, viewName](const std::string& text) {
					           if (!design || text.empty()) return;
					           json_t* args = json_object();
					           json_object_set_new(args, "name", json_string(viewName.c_str()));
					           json_object_set_new(args, "newName", json_string(text.c_str()));
					           runOp("renameView", args, NULL, true);
					           json_decref(args);
				           });
				y += 28.f;
			}
			float delY = inspectorRect.pos.y + inspectorRect.size.y - 32.f;
			UiButton del;
			del.rect = math::Rect(ix + labelInset, delY, inspectorRect.size.x - 24.f, 24.f);
			del.text = tr("Designer.deleteView");
			del.style = 3;
			del.enabled = vcount > 1;
			del.onClick = [this]() {
				std::string vn = currentViewName();
				if (vn.empty())
					return;
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(vn.c_str()));
				if (runOp("removeView", args, NULL, true)) {
					json_t* views2 = design ? json_object_get(design, "views") : NULL;
					if (views2 && json_is_array(views2)) {
						editView = std::max(0, std::min(editView, (int) json_array_size(views2) - 1));
					}
					selectedComp.clear();
				}
				json_decref(args);
			};
			addButton(std::move(del));
		}
	}

	void step() override {
		if (!gDesignerActive)
			return;
		if (!targetInfo()) {
			panelDesignerClose();
			return;
		}
		syncFromStored();
		if (std::fabs(box.size.x - lastBoxW) > 0.5f || std::fabs(box.size.y - lastBoxH) > 0.5f)
			pendingRebuild = true;
		if (pendingRebuild && box.size.x > 0.f && box.size.y > 0.f) {
			pendingRebuild = false;
			rebuildUi();
		}
		// Update field positions? rebuild handles all layout changes.
		Widget::step();
	}

	void drawButton(NVGcontext* vg, const UiButton& b, bool hovered) {
		const theme::Palette pal = theme::palette();
		NVGcolor bg = pal.controlBg;
		NVGcolor border = pal.border;
		NVGcolor fg = pal.text;
		if (!b.enabled) {
			bg = alpha(pal.controlBg, 0.35f);
			border = alpha(pal.border, 0.5f);
			fg = alpha(pal.muted, 0.5f);
		}
		else if (b.style == 1) {
			bg = alpha(pal.accent, 0.22f);
			border = alpha(pal.accent, 0.7f);
			fg = pal.accent;
		}
		else if (b.style == 2) {
			bg = b.checked ? alpha(pal.accent, 0.2f) : alpha(pal.controlBg, 0.6f);
			border = b.checked ? alpha(pal.accent, 0.7f) : pal.border;
			fg = b.checked ? pal.accent : pal.text;
		}
		else if (b.style == 3) {
			bg = hovered ? alpha(pal.danger, 0.25f) : alpha(pal.controlBg, 0.6f);
			border = alpha(pal.danger, 0.55f);
			fg = pal.danger;
		}
		else if (b.style == 4) {
			bg = b.active ? alpha(pal.accent, 0.18f) : (hovered ? pal.controlHover : alpha(pal.controlBg, 0.55f));
			border = b.active ? alpha(pal.accent, 0.65f) : pal.border;
			fg = b.active ? pal.accent : pal.text;
		}
		else {
			bg = hovered ? pal.controlHover : alpha(pal.controlBg, 0.7f);
			border = pal.border;
		}
		drawRoundRect(vg, b.rect.pos.x, b.rect.pos.y, b.rect.size.x, b.rect.size.y, 4.f, bg, border, 1.f);
		if (b.style == 2 && b.checked) {
			float cbx = b.rect.pos.x + 6.f;
			float cby = b.rect.pos.y + b.rect.size.y * 0.5f - 5.f;
			drawRoundRect(vg, cbx, cby, 10.f, 10.f, 2.f, b.checked ? pal.accent : pal.controlBg, pal.border, 1.f);
			ui::drawIcon(vg, "check", math::Vec(cbx + 1.f, cby + 1.f), 8.f, pal.accentText);
			drawText(vg, ellipsizeText(vg, b.text, 9.5f, b.rect.size.x - 24.f, 1), b.rect.pos.x + 20.f, b.rect.pos.y + b.rect.size.y * 0.5f + 0.5f, 9.5f, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			return;
		}
		if (b.style == 2) {
			float cbx = b.rect.pos.x + 6.f;
			float cby = b.rect.pos.y + b.rect.size.y * 0.5f - 5.f;
			drawRoundRect(vg, cbx, cby, 10.f, 10.f, 2.f, pal.controlBg, pal.border, 1.f);
			drawText(vg, ellipsizeText(vg, b.text, 9.5f, b.rect.size.x - 24.f, 1), b.rect.pos.x + 20.f, b.rect.pos.y + b.rect.size.y * 0.5f + 0.5f, 9.5f, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			return;
		}
		if (!b.icon.empty()) {
			ui::drawIcon(vg, b.icon, math::Vec(b.rect.pos.x + 7.f, b.rect.pos.y + (b.rect.size.y - 12.f) * 0.5f), 12.f, fg);
			drawText(vg, ellipsizeText(vg, b.text, 9.5f, b.rect.size.x - 30.f, 1), b.rect.pos.x + 23.f, b.rect.pos.y + b.rect.size.y * 0.5f + 0.5f, 9.5f, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		}
		else {
			drawText(vg, ellipsizeText(vg, b.text, 9.5f, b.rect.size.x - 8.f, 1), b.rect.pos.x + b.rect.size.x * 0.5f, b.rect.pos.y + b.rect.size.y * 0.5f + 0.5f, 9.5f, fg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
		}
	}

	void drawCanvas(NVGcontext* vg) {
		const theme::Palette pal = theme::palette();
		drawRoundRect(vg, viewportRect.pos.x, viewportRect.pos.y, viewportRect.size.x, viewportRect.size.y, 4.f,
		              nvgRGB(11, 13, 17), nvgRGBAf(1.f, 1.f, 1.f, 0.07f));
		updateMapping();
		// Keep runtime preview on the edit view.
		panel::Manager* pm = panelManager();
		std::string viewName = currentViewName();
		if (pm && design && !viewName.empty()) {
			if (panel::Panel* p = pm->panel(presentation ? 0 : subpatchId)) {
				if (p->hasView(viewName) && p->activeView != viewName)
					pm->setView(presentation ? 0 : subpatchId, viewName);
			}
		}
		nvgSave(vg);
		nvgIntersectScissor(vg, viewportRect.pos.x, viewportRect.pos.y, viewportRect.size.x, viewportRect.size.y);
		nvgTranslate(vg, (float) viewOffX, (float) viewOffY);
		nvgScale(vg, (float) viewScale, (float) viewScale);
		bool built = pm && pm->drawPanel(presentation ? 0 : subpatchId, vg, math::Rect(0.f, 0.f, (float) targetW, (float) targetH), 1.f);
		if (!built) {
			nvgBeginPath(vg);
			nvgRect(vg, 0.f, 0.f, (float) targetW, (float) targetH);
			nvgFillColor(vg, pal.panel);
			nvgFill(vg);
		}
		nvgRestore(vg);
		// Design logical bounds outline for presentation letterboxing
		if (design && presentation && !promptReplace) {
			math::Vec a = logicalToLocal(0.0, 0.0);
			math::Vec b = logicalToLocal(designW, designH);
			nvgBeginPath(vg);
			nvgRect(vg, a.x, a.y, b.x - a.x, b.y - a.y);
			nvgStrokeWidth(vg, 1.f);
			nvgStrokeColor(vg, nvgRGBAf(1.f, 1.f, 1.f, 0.10f));
			nvgStroke(vg);
		}
		if (!built && !promptReplace && !scriptAuthored) {
			std::string err = pm ? pm->panelError(presentation ? 0 : subpatchId) : "";
			if (!err.empty())
				drawText(vg, ellipsizeText(vg, err, 10.f, viewportRect.size.x - 24.f, 1), viewportRect.pos.x + 12.f, viewportRect.pos.y + 16.f, 10.f, pal.danger, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		}
		// Selection overlay
		if (!promptReplace && !scriptAuthored && design) {
			json_t* comp = selectedCompJson();
			math::Rect sel;
			bool hasSel = false;
			if (comp) {
				double cx, cy, cw, ch;
				componentBounds(comp, &cx, &cy, &cw, &ch);
				sel = logicalRectToLocal(cx, cy, cw, ch);
				hasSel = true;
				nvgBeginPath(vg);
				nvgRect(vg, sel.pos.x, sel.pos.y, sel.size.x, sel.size.y);
				nvgFillColor(vg, nvgRGBAf(0.31f, 0.55f, 1.f, 0.10f));
				nvgFill(vg);
				nvgStrokeWidth(vg, 1.5f);
				nvgStrokeColor(vg, pal.accent);
				nvgStroke(vg);
				std::string kind = getStr(comp, "kind");
				if (kind != "label") {
					float hs = 4.f;
					math::Vec corners[4] = {
						math::Vec(sel.pos.x, sel.pos.y),
						math::Vec(sel.pos.x + sel.size.x, sel.pos.y),
						math::Vec(sel.pos.x, sel.pos.y + sel.size.y),
						math::Vec(sel.pos.x + sel.size.x, sel.pos.y + sel.size.y),
					};
					for (int i = 0; i < 4; i++) {
						drawRoundRect(vg, corners[i].x - hs, corners[i].y - hs, hs * 2.f, hs * 2.f, 2.f, pal.accent, pal.accentText, 1.f);
					}
				}
				std::string nm = getStr(comp, "name");
				if (!nm.empty()) {
					float tw = measureText(vg, nm, 8.5f, 1);
					float tx = sel.pos.x;
					float ty = std::max(viewportRect.pos.y + 2.f, sel.pos.y - 16.f);
					drawRoundRect(vg, tx - 2.f, ty - 7.f, std::min(tw + 8.f, viewportRect.size.x - 4.f), 14.f, 3.f, nvgRGBAf(0.f, 0.f, 0.f, 0.65f));
					drawText(vg, nm, tx + 2.f, ty, 8.5f, nvgRGB(255, 255, 255), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				}
			}
			if (dragging && comp) {
				double cx, cy, cw, ch;
				componentBounds(comp, &cx, &cy, &cw, &ch);
				math::Rect r = logicalRectToLocal(cx, cy, cw, ch);
				nvgBeginPath(vg);
				nvgRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y);
				nvgFillColor(vg, nvgRGBAf(0.31f, 0.55f, 1.f, 0.16f));
				nvgFill(vg);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, alpha(pal.accent, 0.9f));
				nvgStroke(vg);
				(void) hasSel;
			}
		}
	}

	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		ensureFonts(vg);
		const theme::Palette pal = theme::palette();
		// Backdrop
		drawRoundRect(vg, 0.f, 0.f, box.size.x, box.size.y, 0.f, pal.bg);
		// Top bar
		drawRoundRect(vg, 0.f, 0.f, box.size.x, topH, 0.f, pal.header);
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.f, topH - 0.5f);
		nvgLineTo(vg, box.size.x, topH - 0.5f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, pal.separator);
		nvgStroke(vg);
		ui::drawIcon(vg, "pencil", math::Vec(12.f, 15.f), 14.f, pal.accent);
		drawText(vg, tr("Designer.title"), 32.f, topH * 0.5f + 0.5f, 13.f, pal.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 2);
		float titleW = measureText(vg, tr("Designer.title"), 13.f, 2);
		std::string targetText = presentation ? tr("Designer.targetPresentation") : string::f(tr("Designer.targetGroup").c_str(), panelName.empty() ? std::to_string((long long) subpatchId).c_str() : panelName.c_str());
		drawText(vg, ellipsizeText(vg, targetText, 10.f, 260.f, 1), 32.f + titleW + 14.f, topH * 0.5f + 0.5f, 10.f, pal.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		// Sidebars
		drawRoundRect(vg, paletteRect.pos.x, paletteRect.pos.y, paletteRect.size.x, paletteRect.size.y, 4.f, pal.panel, nvgRGBAf(1.f, 1.f, 1.f, 0.07f));
		drawRoundRect(vg, inspectorRect.pos.x, inspectorRect.pos.y, inspectorRect.size.x, inspectorRect.size.y, 4.f, pal.panel, nvgRGBAf(1.f, 1.f, 1.f, 0.07f));
		// Canvas area (only if not prompt)
		if (!promptReplace && design && !scriptAuthored)
			drawCanvas(vg);
		else if (scriptAuthored) {
			// runtime preview behind prompt
			panel::Manager* pm = panelManager();
			updateMapping();
			nvgSave(vg);
			nvgIntersectScissor(vg, viewportRect.pos.x, viewportRect.pos.y, viewportRect.size.x, viewportRect.size.y);
			nvgTranslate(vg, (float) viewOffX, (float) viewOffY);
			nvgScale(vg, (float) viewScale, (float) viewScale);
			if (pm)
				pm->drawPanel(presentation ? 0 : subpatchId, vg, math::Rect(0.f, 0.f, (float) targetW, (float) targetH), 0.35f);
			nvgRestore(vg);
		}
		if (promptReplace) {
			nvgBeginPath(vg);
			nvgRect(vg, 0.f, topH, box.size.x, box.size.y - topH);
			nvgFillColor(vg, nvgRGBAf(0.f, 0.f, 0.f, 0.45f));
			nvgFill(vg);
			float cw = std::min(560.f, box.size.x - 80.f);
			float ch = 190.f;
			float cx = (box.size.x - cw) * 0.5f;
			float cy = std::max(topH + 20.f, (box.size.y - ch) * 0.5f - 20.f);
			drawRoundRect(vg, cx, cy, cw, ch, 8.f, pal.panel, alpha(pal.border, 0.9f), 1.f);
		}
		// Labels
		for (const UiLabel& l : labels) {
			NVGcolor color = pal.text;
			if (l.style == 1) color = pal.muted;
			else if (l.style == 2) color = pal.accent;
			else if (l.style == 3) color = pal.danger;
			else if (l.style == 4) color = pal.text;
			else if (l.style == 5) color = nvgRGB(0xff, 0xd7, 0x14);
			int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE;
			if (l.align == 1) align = NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE;
			else if (l.align == 2) align = NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE;
			drawText(vg, l.text, l.x, l.y, l.size, color, align, l.weight);
		}
		// Bottom hint / status
		std::string hint = tr("Designer.hint");
		if (!lastError.empty()) {
			drawText(vg, ellipsizeText(vg, lastError, 9.f, box.size.x - 24.f, 1), 12.f, box.size.y - hintH * 0.5f, 9.f, pal.danger, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		}
		else if (design && !synced && !scriptAuthored) {
			drawText(vg, ellipsizeText(vg, tr("Designer.scriptModified"), 9.f, box.size.x - 24.f, 1), 12.f, box.size.y - hintH * 0.5f, 9.f, nvgRGB(0xff, 0xd7, 0x14), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		}
		else {
			drawText(vg, ellipsizeText(vg, hint, 8.5f, box.size.x - 24.f, 0), 12.f, box.size.y - hintH * 0.5f, 8.5f, alpha(pal.muted, 0.8f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0);
		}
		// Buttons
		math::Vec mouse = (APP && APP->scene) ? APP->scene->getMousePos() : math::Vec(-1.f, -1.f);
		for (const UiButton& b : buttons) {
			bool hovered = b.enabled && b.rect.contains(mouse);
			drawButton(vg, b, hovered);
		}
		Widget::draw(args);
	}

	// ---- interactions ----
	void invokeButton(UiButton* b) {
		if (!b || !b->enabled)
			return;
		std::function<void()> fn = b->onClick;
		if (fn)
			fn();
	}

	void beginDrag(int mode, math::Vec logical, json_t* comp) {
		dragging = true;
		dragChanged = false;
		dragMode = mode;
		dragStartLogical = logical;
		dragCompName = getStr(comp, "name");
		double x, y, w, h;
		componentBounds(comp, &x, &y, &w, &h);
		dragOrigX = x;
		dragOrigY = y;
		dragOrigW = w;
		dragOrigH = h;
		std::string kind = getStr(comp, "kind");
		if (kind != "label") {
			dragOrigX = getNum(comp, "x", 0.0);
			dragOrigY = getNum(comp, "y", 0.0);
			dragOrigW = getNum(comp, "w", w);
			dragOrigH = getNum(comp, "h", h);
			if (kind == "knob" || kind == "led") {
				double side = std::min(dragOrigW, dragOrigH);
				dragOrigX += (dragOrigW - side) * 0.5;
				dragOrigY += (dragOrigH - side) * 0.5;
				dragOrigW = side;
				dragOrigH = side;
			}
		}
		dragStartLogical = logical;
	}

	void updateDrag(math::Vec logical) {
		if (!dragging || !design)
			return;
		json_t* comp = NULL;
		json_t* comps = currentComponents();
		if (comps && json_is_array(comps)) {
			size_t i;
			json_t* c;
			json_array_foreach(comps, i, c) {
				if (getStr(c, "name") == dragCompName) {
					comp = c;
					break;
				}
			}
		}
		if (!comp)
			return;
		std::string kind = getStr(comp, "kind");
		double dx = (double) logical.x - dragStartLogical.x;
		double dy = (double) logical.y - dragStartLogical.y;
		// Snap to 1px; snap to 4px when near integer? Keep rounded integer (or 8 with shift)
		int mods = (APP && APP->window) ? APP->window->getMods() : 0;
		bool snap8 = (mods & GLFW_MOD_SHIFT) != 0;
		auto snap = [&](double v) {
			return snap8 ? std::round(v / 8.0) * 8.0 : std::round(v);
		};
		if (dragMode == 0) {
			double nx = snap(dragOrigX + dx);
			double ny = snap(dragOrigY + dy);
			if (nx != getNum(comp, "x", 0.0) || ny != getNum(comp, "y", 0.0)) {
				json_object_set_new(comp, "x", json_real(nx));
				json_object_set_new(comp, "y", json_real(ny));
				dragChanged = true;
			}
			return;
		}
		if (kind == "label")
			return;
		bool square = (kind == "knob" || kind == "led");
		double minSize = (kind == "knob") ? 6.0 : (kind == "led" ? 4.0 : 12.0);
		double x1 = dragOrigX, y1 = dragOrigY;
		double x2 = dragOrigX + dragOrigW, y2 = dragOrigY + dragOrigH;
		if (dragMode == 1) { x1 = dragOrigX + dx; y1 = dragOrigY + dy; }
		else if (dragMode == 2) { x2 = dragOrigX + dragOrigW + dx; y1 = dragOrigY + dy; }
		else if (dragMode == 3) { x1 = dragOrigX + dx; y2 = dragOrigY + dragOrigH + dy; }
		else if (dragMode == 4) { x2 = dragOrigX + dragOrigW + dx; y2 = dragOrigY + dragOrigH + dy; }
		if (!square) {
			if (x2 - x1 < minSize) {
				if (dragMode == 1 || dragMode == 3) x1 = x2 - minSize;
				else x2 = x1 + minSize;
			}
			if (y2 - y1 < minSize) {
				if (dragMode == 1 || dragMode == 2) y1 = y2 - minSize;
				else y2 = y1 + minSize;
			}
			x1 = snap(x1);
			y1 = snap(y1);
			x2 = snap(x2);
			y2 = snap(y2);
		}
		else {
			double size = std::max(minSize, std::max(std::fabs(x2 - x1), std::fabs(y2 - y1)));
			size = std::max(minSize, snap(size));
			if (dragMode == 1) {
				x2 = snap(dragOrigX + dragOrigW); y2 = snap(dragOrigY + dragOrigH);
				x1 = x2 - size; y1 = y2 - size;
			}
			else if (dragMode == 2) {
				x1 = snap(dragOrigX); y2 = snap(dragOrigY + dragOrigH);
				x2 = x1 + size; y1 = y2 - size;
			}
			else if (dragMode == 3) {
				x2 = snap(dragOrigX + dragOrigW); y1 = snap(dragOrigY);
				x1 = x2 - size; y2 = y1 + size;
			}
			else {
				x1 = snap(dragOrigX); y1 = snap(dragOrigY);
				x2 = x1 + size; y2 = y1 + size;
			}
		}
		double nw = std::max(minSize, x2 - x1);
		double nh = std::max(minSize, y2 - y1);
		if (square) {
			double side = std::max(minSize, std::max(nw, nh));
			nw = nh = side;
		}
		if (x1 != getNum(comp, "x", 0.0) || y1 != getNum(comp, "y", 0.0) ||
		    nw != getNum(comp, "w", 0.0) || nh != getNum(comp, "h", 0.0)) {
			json_object_set_new(comp, "x", json_real(x1));
			json_object_set_new(comp, "y", json_real(y1));
			json_object_set_new(comp, "w", json_real(nw));
			json_object_set_new(comp, "h", json_real(nh));
			dragChanged = true;
		}
	}

	void finishDrag() {
		if (!dragging)
			return;
		dragging = false;
		bool changed = dragChanged;
		dragChanged = false;
		if (changed)
			applyLocalDesign(true);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			if (APP && APP->event)
				APP->event->setSelectedWidget(this);
			pressedButton = -1;
			for (int i = (int) buttons.size() - 1; i >= 0; i--) {
				const UiButton& b = buttons[i];
				if (b.enabled && b.rect.contains(e.pos)) {
					pressedButton = i;
					e.consume(this);
					return;
				}
			}
			if (promptReplace || scriptAuthored || !design) {
				e.consume(this);
				return;
			}
			if (viewportRect.contains(e.pos)) {
				math::Vec logical = localToLogical(e.pos);
				json_t* comp = selectedCompJson();
				// Check handles first
				if (comp) {
					double x, y, w, h;
					componentBounds(comp, &x, &y, &w, &h);
					std::string kind = getStr(comp, "kind");
					if (kind != "label") {
						math::Rect r = logicalRectToLocal(getNum(comp, "x", 0.0), getNum(comp, "y", 0.0), getNum(comp, "w", 0.0), getNum(comp, "h", 0.0));
						if (kind == "knob" || kind == "led") {
							double side = std::min(getNum(comp, "w", 0.0), getNum(comp, "h", 0.0));
							r = logicalRectToLocal(x, y, side, side);
						}
						math::Vec corners[4] = {
							math::Vec(r.pos.x, r.pos.y),
							math::Vec(r.pos.x + r.size.x, r.pos.y),
							math::Vec(r.pos.x, r.pos.y + r.size.y),
							math::Vec(r.pos.x + r.size.x, r.pos.y + r.size.y),
						};
						for (int i = 0; i < 4; i++) {
							math::Rect hr(corners[i].x - 7.f, corners[i].y - 7.f, 14.f, 14.f);
							if (hr.contains(e.pos)) {
								beginDrag(i + 1, logical, comp);
								e.consume(this);
								return;
							}
						}
					}
				}
				// Hit test components in current view (topmost last)
				json_t* comps = currentComponents();
				if (comps && json_is_array(comps)) {
					for (int i = (int) json_array_size(comps) - 1; i >= 0; i--) {
						json_t* c = json_array_get(comps, (size_t) i);
						double cx, cy, cw, ch;
						componentBounds(c, &cx, &cy, &cw, &ch);
						if (logical.x >= cx && logical.y >= cy && logical.x <= cx + cw && logical.y <= cy + ch) {
							selectedComp = getStr(c, "name");
							inspectorTab = 0;
							pendingRebuild = true;
							beginDrag(0, logical, c);
							e.consume(this);
							return;
						}
					}
				}
				selectedComp.clear();
				pendingRebuild = true;
				e.consume(this);
				return;
			}
		}
		else if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			int idx = pressedButton;
			pressedButton = -1;
			if (idx >= 0) {
				if (idx < (int) buttons.size() && buttons[idx].enabled) {
					std::function<void()> fn = buttons[idx].onClick;
					if (fn) {
						// Copy out before invoking: the callback may rebuild the UI.
						fn();
					}
				}
				e.consume(this);
				return;
			}
			if (dragging)
				finishDrag();
		}
		OpaqueWidget::onButton(e);
	}

	void onHover(const HoverEvent& e) override {
		e.consume(this);
	}

	void onDragStart(const DragStartEvent& e) override {
		if (dragging)
			e.consume(this);
	}

	void onDragHover(const DragHoverEvent& e) override {
		if (dragging) {
			updateDrag(localToLogical(e.pos));
			e.consume(this);
			return;
		}
		OpaqueWidget::onDragHover(e);
	}

	void onDragEnd(const DragEndEvent& e) override {
		if (dragging) {
			finishDrag();
			e.consume(this);
			return;
		}
		OpaqueWidget::onDragEnd(e);
	}

	void nudgeSelected(double dx, double dy) {
		json_t* comp = selectedCompJson();
		if (!comp)
			return;
		json_t* args = json_object();
		json_object_set_new(args, "name", json_string(getStr(comp, "name").c_str()));
		json_object_set_new(args, "x", json_real(getNum(comp, "x", 0.0) + dx));
		json_object_set_new(args, "y", json_real(getNum(comp, "y", 0.0) + dy));
		runOp("updateComponent", args, NULL, true);
		json_decref(args);
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		if (e.action != GLFW_PRESS && e.action != GLFW_REPEAT)
			return;
		bool pressed = (e.action == GLFW_PRESS);
		if (pressed && e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL)) {
			if (APP && APP->history)
				APP->history->undo();
			e.consume(this);
			return;
		}
		if (pressed && (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT) || e.isKeyCommand(GLFW_KEY_Y, RACK_MOD_CTRL))) {
			if (APP && APP->history)
				APP->history->redo();
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_F6)) {
			closeSelf();
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_ESCAPE) && (promptReplace || scriptAuthored || !design)) {
			closeSelf();
			e.consume(this);
			return;
		}
		if (promptReplace || scriptAuthored || !design) {
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_F5)) {
			// Preview directly instead of forwarding a fake event
			if (!applyLocalDesign()) {
				e.consume(this);
				return;
			}
			if (presentation) {
				panelDesignerClose();
				presentationSetActive(true);
			}
			else {
				panelDesignerClose();
			}
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_DELETE) || e.isKeyCommand(GLFW_KEY_BACKSPACE)) {
			if (!selectedComp.empty()) {
				std::string name = selectedComp;
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(name.c_str()));
				runOp("removeComponent", args, NULL, true);
				json_decref(args);
				selectedComp.clear();
			}
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_LEFT)) { nudgeSelected(-(e.mods & GLFW_MOD_SHIFT ? 8.0 : 1.0), 0.0); e.consume(this); return; }
		if (e.isKeyCommand(GLFW_KEY_RIGHT)) { nudgeSelected(e.mods & GLFW_MOD_SHIFT ? 8.0 : 1.0, 0.0); e.consume(this); return; }
		if (e.isKeyCommand(GLFW_KEY_UP)) { nudgeSelected(0.0, e.mods & GLFW_MOD_SHIFT ? -8.0 : -1.0); e.consume(this); return; }
		if (e.isKeyCommand(GLFW_KEY_DOWN)) { nudgeSelected(0.0, e.mods & GLFW_MOD_SHIFT ? 8.0 : 1.0); e.consume(this); return; }
		if (pressed && e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			if (!selectedComp.empty()) {
				selectedComp.clear();
				pendingRebuild = true;
			}
			else {
				panelDesignerClose();
			}
			e.consume(this);
			return;
		}
		e.consume(this);
	}
};


} // anonymous namespace


widget::Widget* createPanelDesignerView() {
	DesignerWidget* w = new DesignerWidget;
	gDesignerView = w;
	gDesignerActive = false;
	return w;
}


bool panelDesignerIsActive() {
	return gDesignerActive && gDesignerView != NULL;
}


bool panelDesignerGetTarget(bool* presentationOut, int64_t* subpatchIdOut) {
	if (!gDesignerActive || !gDesignerView)
		return false;
	DesignerWidget* w = dynamic_cast<DesignerWidget*>(gDesignerView);
	if (!w)
		return false;
	if (presentationOut)
		*presentationOut = w->presentation;
	if (subpatchIdOut)
		*subpatchIdOut = w->subpatchId;
	return true;
}


void panelDesignerOpen(bool presentation, int64_t subpatchId) {
	if (!gDesignerView)
		return;
	presentationSetActive(false);
	DesignerWidget* w = dynamic_cast<DesignerWidget*>(gDesignerView);
	if (!w)
		return;
	if (!presentation) {
		subpatch::Manager& sm = subpatch::get();
		if (subpatchId <= 0 || !sm.subpatches.count(subpatchId))
			return;
	}
	w->presentation = presentation;
	w->subpatchId = presentation ? 0 : subpatchId;
	w->editView = 0;
	w->selectedComp.clear();
	w->selectedMacro = -1;
	w->inspectorTab = 0;
	w->lastError.clear();
	w->dragging = false;
	gDesignerActive = true;
	w->show();
	w->loadFromStored();
	if (APP && APP->event)
		APP->event->setSelectedWidget(w);
}


void panelDesignerClose() {
	if (gDesignerView) {
		if (DesignerWidget* w = dynamic_cast<DesignerWidget*>(gDesignerView)) {
			w->clearUi();
			w->destroyDesign();
		}
		gDesignerView->hide();
	}
	gDesignerActive = false;
	if (APP && APP->event)
		APP->event->setSelectedWidget(NULL);
}


} // namespace app
} // namespace rack
