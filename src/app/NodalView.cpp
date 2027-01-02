#include <app/Navigation.hpp>
#include "../internal_hooks.hpp"
#include "NavigationStore.hpp"
#include <app/NodalView.hpp>
#include <ui/Style.hpp>
#include <app/Subpatch.hpp>
#include <app/SubpatchUI.hpp>
#include <app/Theme.hpp>
#include <app/NodalExtension.hpp>
#include <app/Scene.hpp>
#include <app/RackScrollWidget.hpp>
#include <app/RackWidget.hpp>
#include <app/ModuleWidget.hpp>
#include <app/PortWidget.hpp>
#include <app/CableWidget.hpp>
#include <app/Browser.hpp>
#include <ui/Tooltip.hpp>
#include <ui/TextField.hpp>
#include <osdialog.h>
#include <widget/OpaqueWidget.hpp>
#include <widget/ZoomWidget.hpp>
#include <ui/Icon.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuSeparator.hpp>
#include <ui/MenuLabel.hpp>
#include <ui/common.hpp>
#include <context.hpp>
#include <settings.hpp>
#include <history.hpp>
#include <string.hpp>
#include <system.hpp>
#include <asset.hpp>
#include <window/Window.hpp>
#include <helpers.hpp>
#include <engine/Module.hpp>
#include <engine/ParamQuantity.hpp>
#include <engine/PortInfo.hpp>
#include <engine/Engine.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>


namespace rack {
namespace app {


////////////////////
// Extension registry (ABI-safe)
////////////////////


static std::mutex& extensionRegistryMutex() {
	static std::mutex mutex;
	return mutex;
}

static std::map<std::string, NodalExtension>& extensionRegistry() {
	static std::map<std::string, NodalExtension> registry;
	return registry;
}

static std::string extensionKey(const std::string& pluginSlug, const std::string& modelSlug) {
	return pluginSlug + "/" + modelSlug;
}

bool registerNodalExtension(const char* pluginSlug, const char* modelSlug, const NodalExtension* extension) {
	if (!pluginSlug || !modelSlug || !extension)
		return false;
	if (extension->abiVersion != 1)
		return false;
	if (extension->structSize < sizeof(NodalExtension))
		return false;
	NodalExtension copy = *extension;
	copy.structSize = sizeof(NodalExtension);
	copy.abiVersion = 1;
	std::lock_guard<std::mutex> lock(extensionRegistryMutex());
	extensionRegistry()[extensionKey(pluginSlug, modelSlug)] = copy;
	return true;
}

static bool getExtensionForModel(plugin::Model* model, NodalExtension* out) {
	if (!model || !model->plugin)
		return false;
	std::string key = extensionKey(model->plugin->slug, model->slug);
	std::lock_guard<std::mutex> lock(extensionRegistryMutex());
	auto it = extensionRegistry().find(key);
	if (it == extensionRegistry().end())
		return false;
	if (out)
		*out = it->second;
	return true;
}


////////////////////
// Theme, fonts, text helpers
////////////////////


struct NodalPalette {
	NVGcolor canvas;
	NVGcolor grid;
	NVGcolor node;
	NVGcolor nodeBorder;
	NVGcolor nodeHeader;
	NVGcolor miniBg;
	NVGcolor text;
	NVGcolor muted;
	NVGcolor accent;
	NVGcolor accentSoft;
	NVGcolor inspector;
	NVGcolor inspectorBorder;
	NVGcolor separator;
	NVGcolor controlBg;
	NVGcolor controlBorder;
	NVGcolor controlHover;
	NVGcolor bypass;
};

static NodalPalette nodalPalette() {
	const theme::Palette t = theme::palette();
	NodalPalette p;
	p.canvas = t.bg;
	p.grid = t.grid;
	p.node = t.panel;
	p.nodeBorder = t.border;
	p.nodeHeader = t.header;
	p.miniBg = t.panelAlt;
	p.text = t.text;
	p.muted = t.muted;
	p.accent = t.accent;
	p.accentSoft = t.accentSoft;
	p.inspector = t.panel;
	p.inspectorBorder = t.border;
	p.separator = t.separator;
	p.controlBg = t.controlBg;
	p.controlBorder = t.border;
	p.controlHover = t.controlHover;
	p.bypass = t.danger;
	return p;
}


enum FontWeight {
	FONT_REGULAR = 0,
	FONT_MEDIUM = 1,
	FONT_SEMIBOLD = 2,
};

struct NodalFontEntry {
	window::Window* window = NULL;
	uint64_t generation = 0;
	int regular = -1;
	int medium = -1;
	int semiBold = -1;
	bool valid = false;
};

static std::mutex gNodalFontsMutex;
static std::map<NVGcontext*, NodalFontEntry> gNodalFontEntries;

static thread_local NVGcontext* tNodalFontVg = NULL;
static thread_local window::Window* tNodalFontWin = NULL;
static thread_local uint64_t tNodalFontGen = 0;
static thread_local int tNodalFontRegular = -1;
static thread_local int tNodalFontMedium = -1;
static thread_local int tNodalFontSemiBold = -1;
static thread_local bool tNodalFontValid = false;


static uint64_t nodalFontGeneration(window::Window* window, NVGcontext* vg) {
	if (!window)
		return 0;
	if (vg == window->vg || vg == window->fbVg)
		return window::getRenderContextGeneration();
	return 0;
}


static int nodalFontHandle(NVGcontext* vg, int weight) {
	if (!vg)
		return -1;
	window::Window* win = (APP && APP->window) ? APP->window : NULL;
	uint64_t gen = nodalFontGeneration(win, vg);
	if (!(tNodalFontValid && tNodalFontVg == vg && tNodalFontWin == win && tNodalFontGen == gen)) {
		int regular = -1;
		int medium = -1;
		int semiBold = -1;
		if (win) {
			std::lock_guard<std::mutex> lock(gNodalFontsMutex);
			NodalFontEntry& entry = gNodalFontEntries[vg];
			if (!entry.valid || entry.window != win || entry.generation != gen) {
				entry.window = win;
				entry.generation = gen;
				entry.regular = ui::style::fontId(vg, ui::style::FONT_REGULAR);
				entry.medium = ui::style::fontId(vg, ui::style::FONT_MEDIUM);
				entry.semiBold = ui::style::fontId(vg, ui::style::FONT_SEMIBOLD);
				if (entry.regular < 0 && win->uiFont)
					entry.regular = win->uiFont->handle;
				if (entry.medium < 0)
					entry.medium = entry.regular;
				if (entry.semiBold < 0)
					entry.semiBold = entry.medium;
				if (entry.regular < 0)
					entry.regular = entry.medium;
				entry.valid = true;
			}
			regular = entry.regular;
			medium = entry.medium;
			semiBold = entry.semiBold;
		}
		else {
			std::lock_guard<std::mutex> lock(gNodalFontsMutex);
			auto it = gNodalFontEntries.find(vg);
			if (it != gNodalFontEntries.end() && it->second.valid) {
				regular = it->second.regular;
				medium = it->second.medium;
				semiBold = it->second.semiBold;
			}
		}
		tNodalFontVg = vg;
		tNodalFontWin = win;
		tNodalFontGen = gen;
		tNodalFontRegular = regular;
		tNodalFontMedium = medium;
		tNodalFontSemiBold = semiBold;
		tNodalFontValid = true;
	}
	if (weight == FONT_SEMIBOLD)
		return tNodalFontSemiBold;
	if (weight == FONT_MEDIUM)
		return tNodalFontMedium;
	return tNodalFontRegular;
}


static void clearNodalFontCache(NVGcontext* vg) {
	if (!vg)
		return;
	{
		std::lock_guard<std::mutex> lock(gNodalFontsMutex);
		gNodalFontEntries.erase(vg);
	}
	if (tNodalFontVg == vg) {
		tNodalFontValid = false;
		tNodalFontVg = NULL;
		tNodalFontWin = NULL;
		tNodalFontGen = 0;
		tNodalFontRegular = -1;
		tNodalFontMedium = -1;
		tNodalFontSemiBold = -1;
	}
}


static void nodalDrawText(NVGcontext* vg, const std::string& text, float x, float y, float size, int weight, NVGcolor color,
                          int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE) {
	if (text.empty() || !vg)
		return;
	int font = nodalFontHandle(vg, weight);
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, text.c_str(), NULL);
}

static float nodalMeasureText(NVGcontext* vg, const std::string& text, float size, int weight) {
	if (text.empty() || !vg)
		return 0.f;
	int font = nodalFontHandle(vg, weight);
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
}

static void popUtf8Codepoint(std::string& s) {
	while (!s.empty()) {
		unsigned char c = (unsigned char) s.back();
		s.pop_back();
		if ((c & 0xC0) != 0x80)
			break;
	}
}

static std::string nodalEllipsize(NVGcontext* vg, const std::string& text, float size, int weight, float maxWidth) {
	if (text.empty() || maxWidth <= 0.f)
		return "";
	if (nodalMeasureText(vg, text, size, weight) <= maxWidth)
		return text;
	const std::string ellipsis = "…";
	std::string s = text;
	while (!s.empty() && nodalMeasureText(vg, s + ellipsis, size, weight) > maxWidth)
		popUtf8Codepoint(s);
	return s + ellipsis;
}


////////////////////
// Constants
////////////////////


static const float kUnit = 60.f;
static const int kMinWidthUnits = 4;
static const int kMaxWidthUnits = 12;
static const int kMinHeightUnits = 2;
static const int kMaxHeightUnits = 12;

static math::Vec snapToGrid(math::Vec p) {
	return math::Vec(std::round(p.x / kUnit) * kUnit, std::round(p.y / kUnit) * kUnit);
}
static const float kHeaderH = 30.f;
static const float kPortRowH = 20.f;
static const float kPortTopPad = 8.f;
static const float kInspectorWidth = 310.f;


////////////////////
// Inspector panel
////////////////////


struct PreviewContainer : widget::Widget {
	void draw(const DrawArgs& args) override {
		nvgSave(args.vg);
		nvgScissor(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		Widget::draw(args);
		nvgRestore(args.vg);
	}
};


struct PreviewOverlay : widget::Widget {
	std::function<PortWidget*(math::Vec pos, math::Vec* portCenter)> hitTest;
	std::function<void(PortWidget*, math::Vec sceneStart)> onStart;
	std::function<void()> onUpdate;
	std::function<void()> onEnd;

	PortWidget* pressedPort = NULL;
	math::Vec pressedPos;
	math::Vec pressedCenter;
	bool dragging = false;

	void onButton(const ButtonEvent& e) override {
		if (e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (e.action == GLFW_PRESS) {
			math::Vec center;
			PortWidget* port = hitTest ? hitTest(e.pos, &center) : NULL;
			if (!port)
				return;
			pressedPort = port;
			pressedPos = e.pos;
			pressedCenter = center;
			dragging = false;
			e.consume(this);
		}
		else if (e.action == GLFW_RELEASE && pressedPort) {
			e.consume(this);
		}
	}

	void onDragMove(const DragMoveEvent& e) override {
		if (!pressedPort)
			return;
		math::Vec local = APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f)));
		if (!dragging) {
			if (local.minus(pressedPos).norm() < 4.f)
				return;
			dragging = true;
			if (onStart)
				onStart(pressedPort, getAbsoluteOffset(pressedCenter));
		}
		if (onUpdate)
			onUpdate();
	}

	void onDragEnd(const DragEndEvent& e) override {
		if (e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (dragging && onEnd)
			onEnd();
		dragging = false;
		pressedPort = NULL;
	}
};


struct InspectorPanel : widget::OpaqueWidget {
	ModuleWidget* target = NULL;
	widget::Widget* customWidget = NULL;
	ModuleWidget* customTarget = NULL;
	float scroll = 0.f;
	float maxScroll = 0.f;
	bool draggingParam = false;
	int dragParamId = -1;
	float dragOldValue = 0.f;
	math::Rect dragTrack;

	int tab = 0; // 0 = parameters, 1 = live preview, 2 = module menu

	struct MenuRow {
		int type = 0; // 0 = separator, 1 = label, 2 = item
		ui::MenuEntry* entry = NULL;
		math::Rect rect;
		std::string text;
		std::string rightText;
		bool disabled = false;
	};
	ui::Menu* menuRoot = NULL;
	std::vector<ui::Menu*> menuStack;
	std::vector<std::string> menuTitles;
	ModuleWidget* menuTarget = NULL;
	bool menuNeedsRebuild = false;
	float menuScroll = 0.f;
	float menuMaxScroll = 0.f;
	math::Rect menuBackRect;
	std::vector<MenuRow> menuRows;

	PreviewContainer* previewContainer = NULL;
	widget::ZoomWidget* previewZoom = NULL;
	PreviewOverlay* previewOverlay = NULL;
	ModuleWidget* previewWidget = NULL;

	std::function<void(PortWidget*, math::Vec)> onPreviewCableStart;
	std::function<void()> onPreviewCableUpdate;
	std::function<void()> onPreviewCableEnd;

	struct Row {
		enum Type {
			SECTION,
			PARAM,
			PORT,
		};
		Type type = SECTION;
		math::Rect rect;
		int paramId = -1;
		engine::ParamQuantity* pq = NULL;
		std::string text;
		std::string value;
		std::string labelDisplay;
		std::string valueDisplay;
		bool displayDirty = true;
		bool isInput = true;
	};
	std::vector<Row> rows;
	math::Rect contentRect;
	math::Rect bypassRect;
	math::Rect tabParamRect;
	math::Rect tabPreviewRect;
	math::Rect tabMenuRect;
	bool layoutDirty = true;
	ModuleWidget* layoutTarget = NULL;
	engine::Module* layoutModule = NULL;
	int layoutTab = -1;
	math::Vec layoutSize;
	bool layoutHasCustom = false;
	std::string layoutLanguage;

	InspectorPanel() {
		box.size.x = kInspectorWidth;

		previewContainer = new PreviewContainer;
		previewContainer->visible = false;
		addChild(previewContainer);

		previewZoom = new widget::ZoomWidget;
		previewContainer->addChild(previewZoom);

		previewOverlay = new PreviewOverlay;
		previewContainer->addChild(previewOverlay);
		previewOverlay->hitTest = [this](math::Vec pos, math::Vec* center) -> PortWidget* {
			return hitTestPreviewPort(pos, center);
		};
		previewOverlay->onStart = [this](PortWidget* port, math::Vec sceneStart) {
			if (onPreviewCableStart)
				onPreviewCableStart(port, sceneStart);
		};
		previewOverlay->onUpdate = [this]() {
			if (onPreviewCableUpdate)
				onPreviewCableUpdate();
		};
		previewOverlay->onEnd = [this]() {
			if (onPreviewCableEnd)
				onPreviewCableEnd();
		};
	}

	~InspectorPanel() {
		destroyPreviewWidget();
		clearCustomWidget();
		clearMenu();
	}

	void clearMenu() {
		for (ui::Menu* m : menuStack) {
			if (m) {
				if (m->parent)
					removeChild(m);
				delete m;
			}
		}
		menuStack.clear();
		menuTitles.clear();
		menuRows.clear();
		menuRoot = NULL;
		menuTarget = NULL;
		menuNeedsRebuild = false;
		menuScroll = 0.f;
		menuMaxScroll = 0.f;
		menuBackRect = math::Rect();
	}

	void buildMenuRoot() {
		clearMenu();
		if (!target || !target->module || !target->model)
			return;
		ui::Menu* root = new ui::Menu;
		root->visible = false;
		addChild(root);
		root->addChild(createMenuLabel(target->model->name));
		root->addChild(createMenuLabel(target->model->plugin->brand));
		target->appendContextMenu(root);
		menuRoot = root;
		menuStack.push_back(root);
		menuTitles.push_back("");
		menuTarget = target;
		menuNeedsRebuild = false;
		menuScroll = 0.f;
	}

	void clearCustomWidget() {
		if (customWidget) {
			removeChild(customWidget);
			delete customWidget;
			customWidget = NULL;
		}
		customTarget = NULL;
	}

	void destroyPreviewWidget() {
		if (!previewWidget)
			return;
		// Disconnect child ports before deleting so they don't touch the real module.
		for (PortWidget* pw : previewWidget->getPorts()) {
			if (pw)
				pw->module = NULL;
		}
		previewWidget->module = NULL;
		previewZoom->removeChild(previewWidget);
		delete previewWidget;
		previewWidget = NULL;
	}

	void setTarget(ModuleWidget* mw) {
		if (target == mw)
			return;
		destroyPreviewWidget();
		clearMenu();
		target = mw;
		scroll = 0.f;
		draggingParam = false;
		layoutDirty = true;
		updateCustomWidget();
	}

	void updateCustomWidget() {
		clearCustomWidget();
		layoutDirty = true;
		if (!target || !target->module)
			return;
		NodalExtension ext;
		if (getExtensionForModel(target->model, &ext) && ext.createInspector) {
			customWidget = ext.createInspector(target, ext.userData);
			if (customWidget) {
				customTarget = target;
				addChild(customWidget);
			}
		}
	}

	float contentTop() const {
		return 124.f;
	}

	PortWidget* hitTestPreviewPort(math::Vec pos, math::Vec* centerOut) {
		if (!previewWidget || !target)
			return NULL;
		math::Vec overlayOrigin = previewOverlay->getAbsoluteOffset(math::Vec(0.f, 0.f));
		for (PortWidget* pp : previewWidget->getPorts()) {
			if (!pp)
				continue;
			math::Vec absCenter = pp->getAbsoluteOffset(pp->box.zeroPos().getCenter());
			math::Vec local = absCenter.minus(overlayOrigin);
			if (local.minus(pos).norm() > 13.f)
				continue;
			PortWidget* rackPort = NULL;
			if (pp->type == engine::Port::INPUT)
				rackPort = target->getInput(pp->portId);
			else
				rackPort = target->getOutput(pp->portId);
			if (rackPort && centerOut)
				*centerOut = local;
			return rackPort;
		}
		return NULL;
	}

	/** Hit-tests a preview port using scene coordinates (for reverse cable drags). */
	PortWidget* previewPortAtScene(math::Vec scenePos, math::Vec* centerOut = NULL) {
		if (tab != 1 || !previewWidget || !target || !previewOverlay)
			return NULL;
		math::Vec overlayOrigin = previewOverlay->getAbsoluteOffset(math::Vec(0.f, 0.f));
		math::Vec local = scenePos.minus(overlayOrigin);
		if (!previewOverlay->box.contains(local))
			return NULL;
		return hitTestPreviewPort(local, centerOut);
	}

	void updateLayout() {
		bool structural = layoutDirty || layoutTarget != target || layoutModule != (target ? target->module : NULL)
			|| layoutTab != tab || !layoutSize.equals(box.size) || layoutHasCustom != (customWidget != NULL)
			|| layoutLanguage != settings::language;
		if (!structural)
			return;
		layoutDirty = false;
		layoutTarget = target;
		layoutModule = target ? target->module : NULL;
		layoutTab = tab;
		layoutSize = box.size;
		layoutHasCustom = (customWidget != NULL);
		layoutLanguage = settings::language;
		rows.clear();
		bypassRect = math::Rect(box.size.x - 48.f, 48.f, 34.f, 22.f);
		float tabW = box.size.x / 3.f;
		tabParamRect = math::Rect(0.f, 92.f, tabW, 32.f);
		tabPreviewRect = math::Rect(tabW, 92.f, tabW, 32.f);
		tabMenuRect = math::Rect(tabW * 2.f, 92.f, tabW, 32.f);
		contentRect = math::Rect(0.f, contentTop(), box.size.x, std::max(0.f, box.size.y - contentTop() - 26.f));
		if (!target || !target->module || tab != 0)
			return;
		if (customWidget)
			return;

		float y = 0.f;
		float w = box.size.x;

		engine::Module* module = target->module;
		int paramCount = (int) module->paramQuantities.size();
		bool hasParams = false;
		for (int i = 0; i < paramCount; i++) {
			if (module->paramQuantities[i]) {
				hasParams = true;
				break;
			}
		}
		if (hasParams) {
			Row section;
			section.type = Row::SECTION;
			section.rect = math::Rect(14.f, y, w - 28.f, 28.f);
			section.text = string::translate("Nodal.parameters");
			rows.push_back(section);
			y += 28.f;
			for (int i = 0; i < paramCount; i++) {
				engine::ParamQuantity* pq = module->paramQuantities[i];
				if (!pq)
					continue;
				Row r;
				r.type = Row::PARAM;
				r.paramId = i;
				r.pq = pq;
				r.rect = math::Rect(0.f, y, w, 44.f);
				r.text = pq->name;
				r.value = pq->getDisplayValueString();
				rows.push_back(r);
				y += 44.f;
			}
			y += 4.f;
		}

		float totalHeight = y + 10.f;
		maxScroll = std::max(0.f, totalHeight - contentRect.size.y);
		scroll = math::clamp(scroll, 0.f, maxScroll);
	}

	void step() override {
		updateLayout();
		bool showPreview = (tab == 1 && target && target->module && target->model);
		if (showPreview) {
			if (!previewWidget) {
				previewWidget = target->model->createModuleWidget(target->module);
				if (previewWidget) {
					previewWidget->box.pos = math::Vec(0.f, 0.f);
					previewZoom->addChild(previewWidget);
				}
			}
			previewContainer->visible = true;
			previewContainer->box.pos = math::Vec(0.f, contentTop());
			previewContainer->box.size = math::Vec(box.size.x, std::max(0.f, box.size.y - contentTop() - 24.f));
			previewOverlay->box.pos = math::Vec(0.f, 0.f);
			previewOverlay->box.size = previewContainer->box.size;
			if (previewWidget) {
				previewWidget->box.pos = math::Vec(0.f, 0.f);
				float availW = std::max(40.f, previewContainer->box.size.x - 24.f);
				float availH = std::max(40.f, previewContainer->box.size.y - 24.f);
				math::Vec mwSize = previewWidget->box.size;
				float z = std::min(availW / std::max(1.f, mwSize.x), availH / std::max(1.f, mwSize.y));
				z = math::clamp(z, 0.25f, 2.f);
				previewZoom->setZoom(z);
				previewZoom->box.size = mwSize.mult(z);
				previewZoom->box.pos = math::Vec((previewContainer->box.size.x - mwSize.x * z) * 0.5f, 12.f);
			}
		}
		else {
			previewContainer->visible = false;
			destroyPreviewWidget();
		}
		if (customWidget) {
			customWidget->visible = (tab == 0);
			customWidget->box.pos = math::Vec(0.f, contentTop());
			customWidget->box.size = math::Vec(box.size.x, std::max(0.f, box.size.y - contentTop() - 26.f));
		}
		if (tab == 2 && target && target->module && target->model) {
			if (menuTarget != target || menuStack.empty() || menuNeedsRebuild)
				buildMenuRoot();
		}
		OpaqueWidget::step();
	}

	void draw(const DrawArgs& args) override {
		const NodalPalette p = nodalPalette();
		NVGcontext* vg = args.vg;

		// Background
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(vg, p.inspector);
		nvgFill(vg);
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.5f, 0.f);
		nvgLineTo(vg, 0.5f, box.size.y);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.inspectorBorder);
		nvgStroke(vg);

		// Title
		nodalDrawText(vg, string::translate("Nodal.inspector"), 14.f, 20.f, 13.f, FONT_SEMIBOLD, p.text);
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.f, 38.5f);
		nvgLineTo(vg, box.size.x, 38.5f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.separator);
		nvgStroke(vg);

		if (!target || !target->module || !target->model) {
			std::string hint = string::translate("Nodal.noSelection");
			nodalDrawText(vg, hint, box.size.x * 0.5f, box.size.y * 0.42f, 12.f, FONT_REGULAR, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			Widget::draw(args);
			return;
		}

		// Module header
		nodalDrawText(vg, target->model->plugin->brand, 14.f, 54.f, 10.5f, FONT_REGULAR, p.muted);
		std::string name = nodalEllipsize(vg, target->model->name, 14.f, FONT_SEMIBOLD, box.size.x - 72.f);
		nodalDrawText(vg, name, 14.f, 73.f, 14.f, FONT_SEMIBOLD, p.text);

		// Bypass button
		bool bypassed = target->module->isBypassed();
		math::Vec mouseLocal = APP->scene ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);
		bool bypassHover = bypassRect.contains(mouseLocal);
		nvgBeginPath(vg);
		nvgRoundedRect(vg, bypassRect.pos.x, bypassRect.pos.y, bypassRect.size.x, bypassRect.size.y, 4.f);
		nvgFillColor(vg, bypassed ? color::alpha(p.bypass, 0.25f) : (bypassHover ? p.controlHover : p.controlBg));
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, bypassed ? p.bypass : p.controlBorder);
		nvgStroke(vg);
		ui::drawIcon(vg, "power", math::Vec(bypassRect.pos.x + (bypassRect.size.x - 14.f) * 0.5f, bypassRect.pos.y + (bypassRect.size.y - 14.f) * 0.5f), 14.f, bypassed ? p.bypass : p.text);

		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.f, 90.5f);
		nvgLineTo(vg, box.size.x, 90.5f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.separator);
		nvgStroke(vg);

		// Tabs
		const std::string tabLabels[3] = {string::translate("Nodal.parameters"), string::translate("Nodal.preview"), string::translate("Nodal.menu")};
		const math::Rect tabRects[3] = {tabParamRect, tabPreviewRect, tabMenuRect};
		for (int i = 0; i < 3; i++) {
			bool selected = (tab == i);
			bool hover = tabRects[i].contains(mouseLocal);
			NVGcolor color = selected ? p.text : (hover ? p.muted : color::alpha(p.muted, 0.8f));
			nodalDrawText(vg, tabLabels[i], tabRects[i].pos.x + tabRects[i].size.x * 0.5f, tabRects[i].pos.y + tabRects[i].size.y * 0.5f - 1.f, 12.f,
				selected ? FONT_SEMIBOLD : FONT_MEDIUM, color, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			if (selected) {
				nvgBeginPath(vg);
				nvgRoundedRect(vg, tabRects[i].pos.x + 18.f, tabRects[i].pos.y + tabRects[i].size.y - 3.f, tabRects[i].size.x - 36.f, 2.5f, 1.25f);
				nvgFillColor(vg, p.accent);
				nvgFill(vg);
			}
		}
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.f, 123.5f);
		nvgLineTo(vg, box.size.x, 123.5f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.separator);
		nvgStroke(vg);

		if (tab == 0) {
			if (customWidget) {
				Widget::draw(args);
				return;
			}
			// Content (clipped + scrolled)
			nvgSave(vg);
			nvgScissor(vg, 0.f, contentRect.pos.y, contentRect.size.x, contentRect.size.y);
			float baseY = contentRect.pos.y - scroll;
			for (Row& r : rows) {
				float y = baseY + r.rect.pos.y;
				if (y + r.rect.size.y < contentRect.pos.y || y > contentRect.pos.y + contentRect.size.y)
					continue;
				if (r.type == Row::SECTION) {
					nodalDrawText(vg, r.text, 14.f, y + 15.f, 10.5f, FONT_SEMIBOLD, p.muted);
				}
				else if (r.type == Row::PARAM && r.pq) {
					std::string value = r.pq->getDisplayValueString();
					if (value != r.value) {
						r.value = value;
						r.displayDirty = true;
					}
					if (r.displayDirty) {
						r.labelDisplay = nodalEllipsize(vg, r.text, 12.f, FONT_MEDIUM, box.size.x - 130.f);
						r.valueDisplay = nodalEllipsize(vg, r.value, 11.f, FONT_REGULAR, 110.f);
						r.displayDirty = false;
					}
					nodalDrawText(vg, r.labelDisplay, 14.f, y + 13.f, 12.f, FONT_MEDIUM, p.text);
					nodalDrawText(vg, r.valueDisplay, box.size.x - 14.f, y + 13.f, 11.f, FONT_REGULAR, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);

					float trackX = 14.f;
					float trackW = box.size.x - 28.f;
					float trackY = y + 32.f;
					float norm = math::clamp(r.pq->getScaledValue(), 0.f, 1.f);
					nvgBeginPath(vg);
					nvgRoundedRect(vg, trackX, trackY - 2.f, trackW, 4.f, 2.f);
					nvgFillColor(vg, p.controlBg);
					nvgFill(vg);
					float fillW = std::max(4.f, trackW * norm);
					nvgBeginPath(vg);
					nvgRoundedRect(vg, trackX, trackY - 2.f, fillW, 4.f, 2.f);
					nvgFillColor(vg, p.accent);
					nvgFill(vg);
					float knobX = trackX + math::clamp(trackW * norm, 6.f, trackW - 6.f);
					nvgBeginPath(vg);
					nvgCircle(vg, knobX, trackY, 6.f);
					nvgFillColor(vg, p.text);
					nvgFill(vg);
				}
			}
			nvgRestore(vg);

			nodalDrawText(vg, nodalEllipsize(vg, string::translate("Nodal.hint"), 10.5f, FONT_REGULAR, box.size.x - 28.f),
				14.f, box.size.y - 16.f, 10.5f, FONT_REGULAR, p.muted);
		}
		else if (tab == 1) {
			nodalDrawText(vg, nodalEllipsize(vg, string::translate("Nodal.previewHint"), 10.5f, FONT_REGULAR, box.size.x - 28.f),
				14.f, box.size.y - 16.f, 10.5f, FONT_REGULAR, p.muted);
		}
		else if (tab == 2) {
			menuRows.clear();
			menuBackRect = math::Rect();
			ui::Menu* current = menuStack.empty() ? NULL : menuStack.back();
			if (!current) {
				nodalDrawText(vg, string::translate("Nodal.menuEmpty"), box.size.x * 0.5f, contentRect.pos.y + contentRect.size.y * 0.4f, 11.f, FONT_REGULAR, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			}
			else {
				float relY = 0.f;
				if (menuStack.size() > 1)
					relY += 32.f;
				for (widget::Widget* child : current->children) {
					if (!child || !child->visible)
						continue;
					MenuRow row;
					if (dynamic_cast<ui::MenuSeparator*>(child)) {
						row.type = 0;
						row.entry = dynamic_cast<ui::MenuEntry*>(child);
						row.rect = math::Rect(14.f, relY, box.size.x - 28.f, 9.f);
						relY += 9.f;
					}
					else if (ui::MenuLabel* label = dynamic_cast<ui::MenuLabel*>(child)) {
						row.type = 1;
						row.entry = label;
						row.text = label->text;
						row.rect = math::Rect(14.f, relY, box.size.x - 28.f, 26.f);
						relY += 26.f;
					}
					else if (ui::MenuItem* item = dynamic_cast<ui::MenuItem*>(child)) {
						row.type = 2;
						row.entry = item;
						row.text = item->text;
						row.rightText = item->rightText;
						row.disabled = item->disabled;
						row.rect = math::Rect(14.f, relY, box.size.x - 28.f, 30.f);
						relY += 30.f;
					}
					else {
						continue;
					}
					menuRows.push_back(row);
				}
				menuMaxScroll = std::max(0.f, relY - contentRect.size.y);
				menuScroll = math::clamp(menuScroll, 0.f, menuMaxScroll);
				for (MenuRow& row : menuRows)
					row.rect.pos.y += contentRect.pos.y - menuScroll;
				if (menuStack.size() > 1)
					menuBackRect = math::Rect(14.f, contentRect.pos.y, box.size.x - 28.f, 28.f);

				nvgSave(vg);
				nvgScissor(vg, 0.f, contentRect.pos.y, contentRect.size.x, contentRect.size.y);
				if (menuStack.size() > 1) {
					bool hover = menuBackRect.contains(mouseLocal);
					if (hover) {
						nvgBeginPath(vg);
						nvgRoundedRect(vg, RECT_ARGS(menuBackRect), 4.f);
						nvgFillColor(vg, p.controlHover);
						nvgFill(vg);
					}
					ui::drawIcon(vg, "arrow-left", math::Vec(menuBackRect.pos.x + 6.f, menuBackRect.pos.y + 7.f), 14.f, p.text);
					std::string title = menuTitles.size() > 1 ? menuTitles.back() : "";
					title = nodalEllipsize(vg, title, 11.5f, FONT_SEMIBOLD, menuBackRect.size.x - 86.f);
					nodalDrawText(vg, title, menuBackRect.pos.x + 26.f, menuBackRect.pos.y + 14.f, 11.5f, FONT_SEMIBOLD, p.text);
					nodalDrawText(vg, string::translate("Subpatch.back"), menuBackRect.pos.x + menuBackRect.size.x - 8.f, menuBackRect.pos.y + 14.f, 10.f, FONT_REGULAR, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
					nvgBeginPath(vg);
					nvgMoveTo(vg, 14.f, menuBackRect.pos.y + 31.5f);
					nvgLineTo(vg, box.size.x - 14.f, menuBackRect.pos.y + 31.5f);
					nvgStrokeWidth(vg, 1.f);
					nvgStrokeColor(vg, p.separator);
					nvgStroke(vg);
				}
				bool anyRow = false;
				for (const MenuRow& row : menuRows) {
					if (row.rect.pos.y + row.rect.size.y < contentRect.pos.y || row.rect.pos.y > contentRect.pos.y + contentRect.size.y)
						continue;
					if (row.type == 0) {
						nvgBeginPath(vg);
						nvgMoveTo(vg, 14.f, row.rect.pos.y + 4.5f);
						nvgLineTo(vg, box.size.x - 14.f, row.rect.pos.y + 4.5f);
						nvgStrokeWidth(vg, 1.f);
						nvgStrokeColor(vg, p.separator);
						nvgStroke(vg);
						anyRow = true;
					}
					else if (row.type == 1) {
						std::string text = nodalEllipsize(vg, row.text, 10.5f, FONT_SEMIBOLD, box.size.x - 28.f);
						nodalDrawText(vg, text, 14.f, row.rect.pos.y + 13.f, 10.5f, FONT_SEMIBOLD, p.muted);
						anyRow = true;
					}
					else if (row.type == 2) {
						bool hover = !row.disabled && row.rect.contains(mouseLocal);
						if (hover) {
							nvgBeginPath(vg);
							nvgRoundedRect(vg, row.rect.pos.x, row.rect.pos.y + 1.f, row.rect.size.x, row.rect.size.y - 2.f, 4.f);
							nvgFillColor(vg, p.controlHover);
							nvgFill(vg);
						}
						float rightW = row.rightText.empty() ? 0.f : nodalMeasureText(vg, row.rightText, 10.5f, FONT_REGULAR) + 12.f;
						float maxTextW = std::max(20.f, row.rect.size.x - 12.f - rightW);
						std::string text = nodalEllipsize(vg, row.text, 12.f, FONT_MEDIUM, maxTextW);
						NVGcolor textColor = row.disabled ? color::alpha(p.muted, 0.5f) : p.text;
						nodalDrawText(vg, text, row.rect.pos.x + 6.f, row.rect.pos.y + 15.f, 12.f, FONT_MEDIUM, textColor);
						if (!row.rightText.empty()) {
							NVGcolor rightColor = row.disabled ? color::alpha(p.muted, 0.5f) : p.muted;
							nodalDrawText(vg, row.rightText, row.rect.pos.x + row.rect.size.x - 6.f, row.rect.pos.y + 15.f, 10.5f, FONT_REGULAR, rightColor, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
						}
						anyRow = true;
					}
				}
				if (!anyRow && menuRows.empty()) {
					nodalDrawText(vg, string::translate("Nodal.menuEmpty"), box.size.x * 0.5f, contentRect.pos.y + contentRect.size.y * 0.4f, 11.f, FONT_REGULAR, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				}
				nvgRestore(vg);
			}
		}

		Widget::draw(args);
	}

	Row* paramRowAt(math::Vec pos, math::Rect* trackOut = NULL) {
		if (tab != 0 || pos.y < contentRect.pos.y || pos.y > contentRect.pos.y + contentRect.size.y)
			return NULL;
		for (Row& r : rows) {
			if (r.type != Row::PARAM || !r.pq)
				continue;
			float y = contentRect.pos.y - scroll + r.rect.pos.y;
			math::Rect hit(0.f, y, box.size.x, r.rect.size.y);
			if (hit.contains(pos)) {
				if (trackOut)
					*trackOut = math::Rect(14.f, y + 22.f, box.size.x - 28.f, 20.f);
				return &r;
			}
		}
		return NULL;
	}

	void setParamFromX(Row* r, float x) {
		if (!r || !r->pq)
			return;
		float trackX = 14.f;
		float trackW = box.size.x - 28.f;
		float norm = math::clamp((x - trackX) / std::max(1.f, trackW), 0.f, 1.f);
		r->pq->setScaledValue(norm);
		r->value = r->pq->getDisplayValueString();
		r->displayDirty = true;
	}

	void toggleBypass() {
		if (!target || !target->module)
			return;
		bool bypassed = target->module->isBypassed();
		history::ModuleBypass* h = new history::ModuleBypass;
		h->moduleId = target->module->id;
		h->bypassed = !bypassed;
		h->name = !bypassed ? string::translate("RackWidget.history.bypassModules") : string::translate("RackWidget.history.unbypassModules");
		APP->engine->bypassModule(target->module, !bypassed);
		APP->history->push(h);
	}

	void onButton(const ButtonEvent& e) override {
		OpaqueWidget::onButton(e);
		if (e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (e.isConsumed() && e.getTarget() != this)
			return;
		if (!target || !target->module)
			return;
		if (bypassRect.contains(e.pos)) {
			toggleBypass();
			e.consume(this);
			return;
		}
		if (tabParamRect.contains(e.pos)) {
			if (tab != 0) {
				tab = 0;
				destroyPreviewWidget();
			}
			e.consume(this);
			return;
		}
		if (tabPreviewRect.contains(e.pos)) {
			if (tab != 1) {
				tab = 1;
				destroyPreviewWidget();
			}
			e.consume(this);
			return;
		}
		if (tabMenuRect.contains(e.pos)) {
			if (tab != 2) {
				tab = 2;
				destroyPreviewWidget();
				menuNeedsRebuild = true;
			}
			e.consume(this);
			return;
		}
		if (tab == 2) {
			if (!contentRect.contains(e.pos))
				return;
			if (menuStack.size() > 1 && menuBackRect.contains(e.pos)) {
				ui::Menu* child = menuStack.back();
				menuStack.pop_back();
				menuTitles.pop_back();
				if (child) {
					if (child->parent)
						removeChild(child);
					delete child;
				}
				menuRows.clear();
				menuScroll = 0.f;
				e.consume(this);
				return;
			}
			for (const MenuRow& row : menuRows) {
				if (row.type != 2 || row.disabled || !row.rect.contains(e.pos))
					continue;
				ui::MenuItem* item = dynamic_cast<ui::MenuItem*>(row.entry);
				if (!item)
					break;
				e.consume(this);
				ui::Menu* child = item->createChildMenu();
				if (child) {
					child->visible = false;
					addChild(child);
					menuStack.push_back(child);
					menuTitles.push_back(item->text);
					menuRows.clear();
					menuScroll = 0.f;
					return;
				}
				item->doAction(false);
				menuNeedsRebuild = true;
				menuRows.clear();
				return;
			}
			return;
		}
		if (tab != 0 || customWidget)
			return;
		math::Rect track;
		Row* r = paramRowAt(e.pos, &track);
		if (r && r->pq) {
			draggingParam = true;
			dragParamId = r->paramId;
			dragOldValue = r->pq->getValue();
			dragTrack = track;
			setParamFromX(r, e.pos.x);
			e.consume(this);
		}
	}

	void onDragMove(const DragMoveEvent& e) override {
		if (!draggingParam || !target || !target->module)
			return;
		if (dragParamId < 0 || dragParamId >= (int) target->module->paramQuantities.size())
			return;
		engine::ParamQuantity* pq = target->module->paramQuantities[dragParamId];
		if (!pq)
			return;
		math::Vec local = APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f)));
		float norm = math::clamp((local.x - 14.f) / std::max(1.f, box.size.x - 28.f), 0.f, 1.f);
		pq->setScaledValue(norm);
		for (Row& r : rows) {
			if (r.type == Row::PARAM && r.paramId == dragParamId) {
				r.value = pq->getDisplayValueString();
				r.displayDirty = true;
				break;
			}
		}
	}

	void onDragEnd(const DragEndEvent& e) override {
		if (!draggingParam)
			return;
		draggingParam = false;
		if (!target || !target->module || dragParamId < 0 || dragParamId >= (int) target->module->paramQuantities.size())
			return;
		engine::ParamQuantity* pq = target->module->paramQuantities[dragParamId];
		if (!pq)
			return;
		float newValue = pq->getValue();
		if (newValue != dragOldValue) {
			history::ParamChange* h = new history::ParamChange;
			h->name = string::translate("ParamWidget.history.setParam");
			h->moduleId = target->module->id;
			h->paramId = dragParamId;
			h->oldValue = dragOldValue;
			h->newValue = newValue;
			APP->history->push(h);
		}
		dragParamId = -1;
	}

	void onDoubleClick(const DoubleClickEvent& e) override {
		if (!target || !target->module || customWidget || tab != 0)
			return;
		math::Rect track;
		Row* r = paramRowAt(APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))), &track);
		if (!r || !r->pq)
			return;
		draggingParam = false;
		dragParamId = -1;
		engine::ParamQuantity* pq = r->pq;
		if (!pq->resetEnabled)
			return;
		float oldValue = pq->getValue();
		pq->reset();
		float newValue = pq->getValue();
		if (oldValue != newValue) {
			history::ParamChange* h = new history::ParamChange;
			h->name = string::translate("ParamWidget.history.reset");
			h->moduleId = target->module->id;
			h->paramId = r->paramId;
			h->oldValue = oldValue;
			h->newValue = newValue;
			APP->history->push(h);
		}
		r->value = pq->getDisplayValueString();
		r->displayDirty = true;
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		if (tab == 2) {
			menuScroll = math::clamp(menuScroll - e.scrollDelta.y * 28.f, 0.f, menuMaxScroll);
			e.consume(this);
			return;
		}
		if (tab != 0 || customWidget || !target)
			return;
		scroll = math::clamp(scroll - e.scrollDelta.y * 28.f, 0.f, maxScroll);
		e.consume(this);
	}
};


////////////////////
// Nodal floating toolbar
////////////////////


struct NodalToolButton : widget::OpaqueWidget {
	std::string icon;
	std::function<std::string()> getLabel;
	std::function<std::string()> getText;
	std::function<void()> action;
	std::function<bool()> isActive;
	std::function<bool()> isEnabled;
	ui::Tooltip* tooltip = NULL;

	NodalToolButton() {
		box.size = math::Vec(28.f, 26.f);
	}

	bool enabled() const {
		return !isEnabled || isEnabled();
	}

	bool active() const {
		return isActive && isActive();
	}

	void draw(const DrawArgs& args) override {
		const NodalPalette p = nodalPalette();
		bool en = enabled();
		bool act = active();
		bool hover = APP->event->getHoveredWidget() == this;
		bool pressed = APP->event->getDraggedWidget() == this;

		if (act) {
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 1.f, 1.f, box.size.x - 2.f, box.size.y - 2.f, 4.f);
			nvgFillColor(args.vg, p.accentSoft);
			nvgFill(args.vg);
		}
		else if (en && (hover || pressed)) {
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 1.f, 1.f, box.size.x - 2.f, box.size.y - 2.f, 4.f);
			nvgFillColor(args.vg, pressed ? p.controlHover : color::alpha(p.text, 0.07f));
			nvgFill(args.vg);
		}

		NVGcolor color = !en ? color::alpha(p.muted, 0.45f) : (act ? p.accent : p.text);
		if (getText) {
			std::string text = getText();
			nodalDrawText(args.vg, text, box.size.x * 0.5f, box.size.y * 0.5f, 10.5f, FONT_MEDIUM, color, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		}
		else {
			const float iconSize = 15.f;
			ui::drawIcon(args.vg, icon, math::Vec((box.size.x - iconSize) * 0.5f, (box.size.y - iconSize) * 0.5f), iconSize, color);
		}
	}

	void onDragDrop(const DragDropEvent& e) override {
		if (e.origin == this && enabled() && action)
			action();
	}

	void onEnter(const EnterEvent& e) override {
		if (tooltip) {
			tooltip->requestDelete();
			tooltip = NULL;
		}
		std::string text = getLabel ? getLabel() : "";
		if (!text.empty()) {
			tooltip = new ui::Tooltip;
			tooltip->text = text;
			APP->scene->addChild(tooltip);
		}
	}

	void onLeave(const LeaveEvent& e) override {
		if (tooltip) {
			tooltip->requestDelete();
			tooltip = NULL;
		}
	}

	void onHide(const HideEvent& e) override {
		if (tooltip) {
			tooltip->requestDelete();
			tooltip = NULL;
		}
		OpaqueWidget::onHide(e);
	}
};


struct NodalToolbar : widget::OpaqueWidget {
	std::vector<float> separators;
	float cursorX = 6.f;

	NodalToolbar() {
		box.size = math::Vec(100.f, 32.f);
	}

	void addButton(const std::string& icon, std::function<std::string()> label, std::function<void()> action,
	               std::function<bool()> active = std::function<bool()>(),
	               std::function<bool()> enabled = std::function<bool()>()) {
		NodalToolButton* b = new NodalToolButton;
		b->icon = icon;
		b->getLabel = label;
		b->action = action;
		b->isActive = active;
		b->isEnabled = enabled;
		b->box.pos = math::Vec(cursorX, 3.f);
		addChild(b);
		cursorX += 28.f + 2.f;
		box.size.x = cursorX + 4.f;
	}

	void addTextButton(std::function<std::string()> text, std::function<std::string()> label, std::function<void()> action) {
		NodalToolButton* b = new NodalToolButton;
		b->getText = text;
		b->getLabel = label;
		b->action = action;
		b->box.size.x = 46.f;
		b->box.pos = math::Vec(cursorX, 3.f);
		addChild(b);
		cursorX += 46.f + 2.f;
		box.size.x = cursorX + 4.f;
	}

	void addSeparator() {
		cursorX += 4.f;
		separators.push_back(cursorX);
		cursorX += 1.f + 4.f;
		box.size.x = cursorX + 4.f;
	}

	void draw(const DrawArgs& args) override {
		const NodalPalette p = nodalPalette();
		NVGcontext* vg = args.vg;

		// Floating pill background
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 0.f, 0.f, box.size.x, box.size.y, 5.f);
		nvgFillColor(vg, p.inspector);
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.inspectorBorder);
		nvgStroke(vg);

		for (float sx : separators) {
			nvgBeginPath(vg);
			nvgMoveTo(vg, sx + 0.5f, 8.f);
			nvgLineTo(vg, sx + 0.5f, box.size.y - 8.f);
			nvgStrokeWidth(vg, 1.f);
			nvgStrokeColor(vg, p.separator);
			nvgStroke(vg);
		}

		Widget::draw(args);
	}
};


////////////////////
// Nodal view
////////////////////


struct NodalSubpatchPort {
	int64_t vpId = 0;
	std::vector<PortWidget*> pws;
	std::vector<math::Vec> visibleTargetPositions;
	math::Vec pos;
	bool isInput = true;
	bool hasVisibleTarget = false;
	std::string name;
	std::string label;
	float labelWidth = 0.f;
};


struct NodalSubpatch {
	int64_t id = 0;
	int64_t parent = 0;
	std::string name;
	NVGcolor color = nvgRGB(0x4f, 0x8c, 0xff);
	std::string displayName;
	bool collapsed = false;
	math::Rect rect;
	math::Rect header;
	math::Rect collapseRect;
	math::Rect miniRect;
	int depth = 0;
	int widthUnits = 6;
	int heightUnits = 4;
	bool dimmed = false;
	std::vector<int64_t> subtreeModuleIds;
	std::vector<NodalSubpatchPort> ports;
};


struct InlineRenameField : ui::TextField {
	int64_t subpatchId = 0;
	std::function<void(int64_t, const std::string&)> onCommit;
	std::function<void()> onCancel;

	InlineRenameField() {
		box.size = math::Vec(160.f, 24.f);
	}

	void onAction(const ActionEvent& e) override {
		if (onCommit)
			onCommit(subpatchId, getText());
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		if (e.action == GLFW_PRESS && e.key == GLFW_KEY_ESCAPE) {
			if (onCancel)
				onCancel();
			e.consume(this);
			return;
		}
		ui::TextField::onSelectKey(e);
	}
};


struct SubpatchInspector : widget::OpaqueWidget {
	int64_t subpatchId = 0;
	math::Rect nameRect;
	math::Rect collapseRect;
	math::Rect ungroupRect;
	math::Rect duplicateRect;
	math::Rect deleteRect;
	std::vector<math::Rect> colorRects;
	struct PortRow {
		int64_t vpId = 0;
		math::Rect row;
		math::Rect nameRect;
		math::Rect removeRect;
	};
	std::vector<PortRow> portRows;
	struct TargetRow {
		int64_t vpId = 0;
		int64_t moduleId = 0;
		int portId = 0;
		math::Rect row;
		math::Rect removeRect;
	};
	std::vector<TargetRow> targetRows;

	void drawButton(NVGcontext* vg, math::Rect r, const std::string& label, const NodalPalette& p, bool danger = false) {
		bool hover = r.contains(APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))));
		nvgBeginPath(vg);
		nvgRoundedRect(vg, RECT_ARGS(r), 4.f);
		nvgFillColor(vg, hover ? p.controlHover : p.controlBg);
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.controlBorder);
		nvgStroke(vg);
		NVGcolor c = danger ? p.bypass : p.text;
		nodalDrawText(vg, label, r.pos.x + r.size.x * 0.5f, r.pos.y + r.size.y * 0.5f, 11.f, FONT_MEDIUM, c, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	}

	void draw(const DrawArgs& args) override {
		const NodalPalette p = nodalPalette();
		NVGcontext* vg = args.vg;
		subpatch::Manager& sm = subpatch::get();
		auto it = sm.subpatches.find(subpatchId);
		if (it == sm.subpatches.end())
			return;
		const subpatch::Info& info = it->second;

		// Background
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(vg, p.inspector);
		nvgFill(vg);
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.5f, 0.f);
		nvgLineTo(vg, 0.5f, box.size.y);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.inspectorBorder);
		nvgStroke(vg);

		// Title
		nodalDrawText(vg, string::translate("Subpatch.inspector"), 14.f, 20.f, 13.f, FONT_SEMIBOLD, p.text);
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.f, 38.5f);
		nvgLineTo(vg, box.size.x, 38.5f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.separator);
		nvgStroke(vg);

		float x = 14.f;
		float w = box.size.x - 28.f;
		float y = 52.f;

		// Name + rename
		nameRect = math::Rect(x, y, w - 28.f, 26.f);
		std::string name = nodalEllipsize(vg, info.name, 13.f, FONT_SEMIBOLD, w - 36.f);
		nodalDrawText(vg, name, x + 2.f, y + 13.f, 13.f, FONT_SEMIBOLD, p.text);
		ui::drawIcon(vg, "pencil", math::Vec(x + w - 20.f, y + 6.f), 14.f, p.muted);
		y += 30.f;

		// Path
		std::vector<int64_t> path = subpatch::pathToRoot(sm, subpatchId);
		std::string pathText = string::translate("Subpatch.root");
		for (int64_t pid : path) {
			if (pid == subpatchId)
				continue;
			auto pit = sm.subpatches.find(pid);
			if (pit != sm.subpatches.end())
				pathText += " / " + pit->second.name;
		}
		pathText = nodalEllipsize(vg, pathText, 10.f, FONT_REGULAR, w);
		nodalDrawText(vg, pathText, x + 2.f, y + 6.f, 10.f, FONT_REGULAR, p.muted);
		y += 24.f;

		// Color swatches (same palette as VCV Rack patch cables)
		colorRects.clear();
		std::vector<NVGcolor> colors = subpatch::colorPalette();
		for (int i = 0; i < (int) colors.size() && i < 8; i++) {
			math::Rect r(x + i * 28.f, y, 22.f, 22.f);
			colorRects.push_back(r);
			nvgBeginPath(vg);
			nvgCircle(vg, r.pos.x + 11.f, r.pos.y + 11.f, 8.f);
			nvgFillColor(vg, colors[i]);
			nvgFill(vg);
			if (color::isEqual(colors[i], info.color)) {
				nvgBeginPath(vg);
				nvgCircle(vg, r.pos.x + 11.f, r.pos.y + 11.f, 10.5f);
				nvgStrokeWidth(vg, 1.5f);
				nvgStrokeColor(vg, p.text);
				nvgStroke(vg);
			}
		}
		y += 34.f;

		// Collapse button
		collapseRect = math::Rect(x, y, w, 28.f);
		drawButton(vg, collapseRect, info.collapsed ? string::translate("Subpatch.expand") : string::translate("Subpatch.collapse"), p);
		y += 38.f;

		// Stats
		int moduleCount = (int) subpatch::subtreeModules(sm, subpatchId).size();
		int subCount = (int) subpatch::subtreeSubpatches(sm, subpatchId).size() - 1;
		int portCount = 0;
		for (auto& pair : sm.virtualPorts)
			if (pair.second.subpatchId == subpatchId)
				portCount++;
		std::string stats = string::f(string::translate("Subpatch.stats"), moduleCount, std::max(0, subCount), portCount);
		nodalDrawText(vg, stats, x + 2.f, y + 6.f, 10.5f, FONT_REGULAR, p.muted);
		y += 24.f;

		// Virtual ports section
		nodalDrawText(vg, string::translate("Subpatch.ports"), x + 2.f, y + 8.f, 11.f, FONT_SEMIBOLD, p.text);
		y += 22.f;
		portRows.clear();
		targetRows.clear();
		float listTop = y;
		float listLimit = box.size.y - 116.f;
		for (auto& pair : sm.virtualPorts) {
			const subpatch::VirtualPort& vp = pair.second;
			if (vp.subpatchId != subpatchId)
				continue;
			if (y + 26.f > listLimit)
				break;
			PortRow row;
			row.vpId = vp.id;
			row.row = math::Rect(x, y, w, 24.f);
			row.nameRect = math::Rect(x + 26.f, y, w - 54.f, 24.f);
			row.removeRect = math::Rect(x + w - 24.f, y + 1.f, 22.f, 22.f);
			portRows.push_back(row);

			// Direction badge
			nvgBeginPath(vg);
			nvgCircle(vg, x + 10.f, y + 12.f, 6.f);
			nvgFillColor(vg, vp.isInput ? p.controlBg : p.accentSoft);
			nvgFill(vg);
			nvgStrokeWidth(vg, 1.5f);
			nvgStrokeColor(vg, vp.isInput ? p.muted : p.accent);
			nvgStroke(vg);
			nodalDrawText(vg, vp.isInput ? "I" : "O", x + 10.f, y + 12.f, 8.f, FONT_SEMIBOLD, vp.isInput ? p.muted : p.accent, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);

			std::string pname = nodalEllipsize(vg, vp.name, 11.f, FONT_MEDIUM, w - 60.f);
			nodalDrawText(vg, pname, x + 26.f, y + 12.f, 11.f, FONT_MEDIUM, p.text);
			ui::drawIcon(vg, "x", math::Vec(row.removeRect.pos.x + 4.f, row.removeRect.pos.y + 4.f), 12.f, p.muted);
			y += 25.f;

			for (const subpatch::PortTarget& target : vp.targets) {
				if (y + 18.f > listLimit)
					break;
				TargetRow tr;
				tr.vpId = vp.id;
				tr.moduleId = target.moduleId;
				tr.portId = target.portId;
				tr.row = math::Rect(x + 26.f, y, w - 26.f, 18.f);
				tr.removeRect = math::Rect(x + w - 20.f, y + 1.f, 16.f, 16.f);
				targetRows.push_back(tr);
				std::string targetName;
				if (APP && APP->engine) {
					engine::Module* mod = APP->engine->getModule(target.moduleId);
					if (mod) {
						std::string modName = mod->model ? mod->model->name : "Module";
						std::string portName = string::f("%d", target.portId + 1);
						engine::PortInfo* info = NULL;
						if (vp.isInput) {
							if (target.portId >= 0 && target.portId < (int) mod->inputInfos.size())
								info = mod->inputInfos[target.portId];
						}
						else {
							if (target.portId >= 0 && target.portId < (int) mod->outputInfos.size())
								info = mod->outputInfos[target.portId];
						}
						if (info && !info->getName().empty())
							portName = info->getName();
						targetName = modName + " · " + portName;
					}
				}
				if (targetName.empty())
					targetName = string::f("Module %lld · port %d", (long long) target.moduleId, target.portId + 1);
				targetName = nodalEllipsize(vg, targetName, 9.f, FONT_REGULAR, w - 66.f);
				nvgBeginPath(vg);
				nvgCircle(vg, x + 32.f, y + 9.f, 2.f);
				nvgFillColor(vg, p.muted);
				nvgFill(vg);
				nodalDrawText(vg, targetName, x + 40.f, y + 9.f, 9.f, FONT_REGULAR, p.muted);
				ui::drawIcon(vg, "x", math::Vec(tr.removeRect.pos.x + 2.f, tr.removeRect.pos.y + 2.f), 10.f, color::alpha(p.muted, 0.8f));
				y += 19.f;
			}
			y += 4.f;
		}
		if (portRows.empty())
			nodalDrawText(vg, string::translate("Subpatch.noPorts"), x + 2.f, y + 8.f, 10.f, FONT_REGULAR, p.muted);
		y = std::max(y + 16.f, listTop + 16.f);

		// Bottom actions
		float by = box.size.y - 98.f;
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.f, by - 10.5f);
		nvgLineTo(vg, box.size.x, by - 10.5f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.separator);
		nvgStroke(vg);
		ungroupRect = math::Rect(x, by, w, 28.f);
		drawButton(vg, ungroupRect, string::translate("Subpatch.ungroup"), p);
		duplicateRect = math::Rect(x, by + 34.f, w * 0.5f - 4.f, 28.f);
		deleteRect = math::Rect(x + w * 0.5f + 4.f, by + 34.f, w * 0.5f - 4.f, 28.f);
		drawButton(vg, duplicateRect, string::translate("RackWidget.duplicate"), p);
		drawButton(vg, deleteRect, string::translate("RackWidget.delete"), p, true);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		subpatch::Manager& sm = subpatch::get();
		auto it = sm.subpatches.find(subpatchId);
		if (it == sm.subpatches.end())
			return;
		math::Vec pos = e.pos;
		e.consume(this);
		if (nameRect.contains(pos)) {
			char* s = osdialog_prompt(OSDIALOG_INFO, string::translate("Subpatch.rename").c_str(), it->second.name.c_str());
			if (s) {
				subpatch::renameSubpatchAction(subpatchId, s);
				std::free(s);
			}
			return;
		}
		std::vector<NVGcolor> colors = subpatch::colorPalette();
		for (int i = 0; i < (int) colorRects.size() && i < (int) colors.size(); i++) {
			if (colorRects[i].contains(pos)) {
				subpatch::setSubpatchColorAction(subpatchId, colors[i]);
				return;
			}
		}
		if (collapseRect.contains(pos)) {
			subpatch::setSubpatchCollapsedAction(subpatchId, !it->second.collapsed);
			return;
		}
		for (const TargetRow& row : targetRows) {
			if (row.removeRect.contains(pos)) {
				subpatch::removeVirtualPortTargetAction(row.vpId, row.moduleId, row.portId);
				return;
			}
		}
		for (const PortRow& row : portRows) {
			if (row.removeRect.contains(pos)) {
				subpatch::removeVirtualPortAction(row.vpId);
				return;
			}
			if (row.nameRect.contains(pos)) {
				auto vit = sm.virtualPorts.find(row.vpId);
				if (vit != sm.virtualPorts.end()) {
					char* s = osdialog_prompt(OSDIALOG_INFO, string::translate("Subpatch.renamePort").c_str(), vit->second.name.c_str());
					if (s) {
						subpatch::renameVirtualPortAction(row.vpId, s);
						std::free(s);
					}
				}
				return;
			}
		}
		if (ungroupRect.contains(pos)) {
			subpatch::ungroupSubpatchAction(NULL, subpatchId);
			return;
		}
		if (duplicateRect.contains(pos)) {
			sm.selectedSubpatches.clear();
			if (APP->scene && APP->scene->rack)
				APP->scene->rack->deselectAll();
			subpatch::selectSubpatch(sm, subpatchId, true);
			if (APP->scene && APP->scene->rack)
				APP->scene->rack->cloneSelectionAction(false);
			return;
		}
		if (deleteRect.contains(pos)) {
			subpatch::deleteSubpatchAction(NULL, subpatchId);
			return;
		}
	}
};


struct NodalNode {
	ModuleWidget* mw = NULL;
	bool hasExt = false;
	NodalExtension ext = {};
	math::Rect rect;
	math::Rect miniRect;
	float portColW = 70.f;
	std::string displayName;
	std::string displayBrand;

	struct Port {
		PortWidget* pw = NULL;
		math::Vec pos;
		bool isInput = true;
		std::string name;
		std::string label;
	};
	std::vector<Port> ports;
	int widthUnits = 2;
	int heightUnits = 2;
};


struct NodalView : widget::OpaqueWidget {
	int viewMode = 0; // 0 = Eurorack, 1 = Nodal, 2 = Split
	float zoom = 1.f;
	math::Vec pan = math::Vec(40.f, 56.f);
	InspectorPanel* inspector = NULL;
	NodalToolbar* toolbar = NULL;
	InlineRenameField* renameField = NULL;
	SubpatchInspector* subpatchInspector = NULL;
	bool showGrid = true;
	bool showMiniViews = true;
	bool inspectorVisible = true;
	bool pendingFitFocus = false;

	// Cached layout
	std::vector<NodalNode> nodes;
	std::vector<NodalSubpatch> subpatchNodes;
	std::map<PortWidget*, math::Vec> portPositions;
	std::map<ModuleWidget*, NodalNode*> nodeByModule;
	std::map<int64_t, math::Vec> virtualPortPositions;
	std::map<int64_t, std::vector<PortWidget*>> virtualPortTargets;
	std::map<int64_t, math::Rect> allModuleRects;
	std::set<int64_t> visibleModuleIds;
	bool layoutValid = false;
	bool showMiniViewsLayout = true;
	std::string languageLayout;
	RackWidget* layoutRack = NULL;
	struct LayoutModuleSig {
		ModuleWidget* mw = NULL;
		int64_t moduleId = 0;
		math::Vec pos;
		bool hasPos = false;
	};
	std::vector<LayoutModuleSig> layoutModuleSig;

	// Subpatch interaction state
	int hoveredVirtualPort = 0;
	int64_t pressedSubpatch = 0;
	int64_t draggedSubpatch = 0;
	bool subpatchDragMoved = false;
	int64_t pressedVirtualPort = 0;
	math::Vec pressedVirtualPortPos;
	math::Vec cableHoverVirtualPos;
	bool cableHoverVirtualValid = false;
	uint64_t lastSubpatchRevision = 0;
	int64_t lastFocus = -1;
	double lastSubpatchClickTime = -INFINITY;
	int64_t lastClickedSubpatch = 0;
	std::map<int64_t, math::Vec> dragStartSubpatchPos;
	std::map<int64_t, math::Vec> dragStartModulePosById;
	json_t* dragBeforeSnapshot = NULL;

	// Interaction state
	enum DragMode {
		DRAG_NONE,
		DRAG_PAN,
		DRAG_SELECT,
		DRAG_NODES,
		DRAG_SUBPATCH,
		DRAG_CABLE,
	};
	DragMode dragMode = DRAG_NONE;
	bool ignoreNextDrag = false;
	math::Vec selectionStartWorld;
	math::Vec selectionEndWorld;
	math::Vec mousePos;
	math::Vec mouseWorld;
	math::Vec lastCanvasMouseWorld;
	bool lastCanvasMouseValid = false;
	math::Vec pendingAddPos;
	bool pendingAddValid = false;

	struct ThumbTexture {
		int handle = -1;
		int width = 0;
		int height = 0;
		uint64_t requestId = 0;
		uint64_t lastUsedFrame = 0;
		bool failed = false;
	};
	std::map<plugin::Model*, ThumbTexture> thumbnails;
	NVGcontext* thumbVg = NULL;
	uint64_t thumbnailFrame = 0;
	math::Vec panStart;
	math::Vec panOrigin;
	bool rightPanPending = false;
	bool rightPanMoved = false;
	math::Vec dragStartWorld;
	std::map<ModuleWidget*, math::Vec> dragStartPositions;

	// Pending cable press (to distinguish click from drag)
	PortWidget* pressedPort = NULL;
	math::Vec pressedPortPos;
	bool cableDragStarted = false;
	PortWidget* cableOriginPort = NULL;
	CableWidget* cableWidget = NULL;
	PortWidget* cableHoverPort = NULL;
	history::ComplexAction* cableHistory = NULL;
	engine::Port::Type cableMissingType = engine::Port::INPUT;
	bool cableStartOverrideValid = false;
	math::Vec cableStartOverrideWorld;
	bool cableHoverIsPreview = false;
	int64_t cableOriginVirtualPort = 0;
	std::vector<PortWidget*> cableOriginTargets;
	bool cableOriginForceNew = false;
	bool cableOriginExisting = false;
	int64_t cableHoverVirtualPort = 0;
	PortWidget* cableLinkTargetPort = NULL;
	int64_t cableLinkTargetVp = 0;

	ModuleWidget* pressedNode = NULL;
	float lastNodeClickTime = -INFINITY;
	ModuleWidget* lastClickedNode = NULL;

	NodalView() {
		box.size = math::Vec(100.f, 100.f);
		inspector = new InspectorPanel;
		addChild(inspector);
		inspector->onPreviewCableStart = [this](PortWidget* port, math::Vec sceneStart) {
			startCableDragFromPreview(port, sceneStart);
		};
		inspector->onPreviewCableUpdate = [this]() {
			updateCableDragFromSceneMouse();
		};
		inspector->onPreviewCableEnd = [this]() {
			endCableDragFromPreview();
		};

		toolbar = new NodalToolbar;
		addChild(toolbar);
		toolbar->addButton("zoom-out",
			[]() { return string::translate("Nodal.zoomOut"); },
			[this]() { zoomStep(1.f / 1.2f); });
		toolbar->addTextButton(
			[this]() { return string::f("%.0f%%", zoom * 100.f); },
			[]() { return string::translate("Nodal.zoomReset"); },
			[this]() { resetZoom(); });
		toolbar->addButton("zoom-in",
			[]() { return string::translate("Nodal.zoomIn"); },
			[this]() { zoomStep(1.2f); });
		toolbar->addButton("maximize",
			[]() { return string::translate("Nodal.fitAll"); },
			[this]() { fitToContent(); });
		toolbar->addButton("crosshair",
			[]() { return string::translate("Nodal.centerSelection"); },
			[this]() { centerOnSelection(); },
			std::function<bool()>(),
			[]() { return APP->scene && APP->scene->rack && !APP->scene->rack->getSelected().empty(); });
		toolbar->addSeparator();
		toolbar->addButton("layout-grid",
			[]() { return string::translate("Nodal.toggleGrid"); },
			[this]() { showGrid = !showGrid; },
			[this]() { return showGrid; });
		toolbar->addButton("image",
			[]() { return string::translate("Nodal.toggleMiniViews"); },
			[this]() {
				showMiniViews = !showMiniViews;
				updateLayout();
			},
			[this]() { return showMiniViews; });
		toolbar->addButton("panel-right",
			[]() { return string::translate("Nodal.toggleInspector"); },
			[this]() { inspectorVisible = !inspectorVisible; },
			[this]() { return inspectorVisible; });
		toolbar->addSeparator();
		toolbar->addButton("layout-template",
			[]() { return string::translate("Nodal.autoArrange"); },
			[this]() { autoArrangeWithConfirm(); });

		subpatchInspector = new SubpatchInspector;
		subpatchInspector->hide();
		addChild(subpatchInspector);
	}

	~NodalView() {
		releaseDragSnapshot();
		cancelCableDrag();
		clearThumbnails(true);
	}

	void releaseDragSnapshot() {
		if (dragBeforeSnapshot) {
			json_decref(dragBeforeSnapshot);
			dragBeforeSnapshot = NULL;
		}
	}

	void cancelThumbnailRequests() {
		for (auto& pair : thumbnails) {
			if (pair.second.requestId != 0) {
				cancelModulePreview(pair.second.requestId);
				pair.second.requestId = 0;
			}
		}
	}

	void clearThumbnails(bool deleteImages = true) {
		bool canDelete = deleteImages && thumbVg && APP && APP->window && APP->window->vg == thumbVg;
		for (auto& pair : thumbnails) {
			if (pair.second.requestId != 0) {
				cancelModulePreview(pair.second.requestId);
				pair.second.requestId = 0;
			}
			if (canDelete && pair.second.handle >= 0)
				nvgDeleteImage(thumbVg, pair.second.handle);
		}
		thumbnails.clear();
		thumbVg = NULL;
	}

	void onContextDestroy(const widget::Widget::ContextDestroyEvent& e) override {
		clearThumbnails(false);
		layoutValid = false;
		clearNodalFontCache(e.vg);
		OpaqueWidget::onContextDestroy(e);
	}

	void onShow(const ShowEvent& e) override {
		layoutValid = false;
		OpaqueWidget::onShow(e);
	}

	void onHide(const HideEvent& e) override {
		releaseDragSnapshot();
		cancelThumbnailRequests();
		if (dragMode == DRAG_SUBPATCH || dragMode == DRAG_NODES) {
			draggedSubpatch = 0;
			subpatchDragMoved = false;
			dragStartSubpatchPos.clear();
			dragStartModulePosById.clear();
		}
		dragMode = DRAG_NONE;
		OpaqueWidget::onHide(e);
	}

	/** Returns a ready thumbnail texture. Never loads, renders, or uploads. */
	ThumbTexture* findThumbnail(plugin::Model* model) {
		if (!model)
			return NULL;
		auto it = thumbnails.find(model);
		if (it == thumbnails.end())
			return NULL;
		ThumbTexture& t = it->second;
		if (t.handle >= 0 && t.width > 0 && t.height > 0)
			return &t;
		return NULL;
	}

	/** Requests and polls thumbnails for viewport-visible generic nodes.
	Only touches the UI for polling/uploads (bounded per frame); disk loads and
	cache-miss renders are handled asynchronously by the Browser preview service.
	*/
	void updateVisibleThumbnails() {
		if (!visible)
			return;
		if (!APP || !APP->window || !APP->window->vg)
			return;
		NVGcontext* vg = APP->window->vg;
		if (thumbVg != vg) {
			// Context changed without onContextDestroy(); old handles are invalid.
			clearThumbnails(false);
			thumbVg = vg;
		}
		if (!showMiniViews) {
			cancelThumbnailRequests();
			return;
		}
		thumbnailFrame++;

		math::Vec tl = screenToWorld(math::Vec(0.f, 0.f));
		math::Vec br = screenToWorld(math::Vec(canvasWidth(), box.size.y));
		math::Rect viewport = math::Rect::fromCorners(tl, br);

		std::set<plugin::Model*> visibleModels;
		for (const NodalNode& node : nodes) {
			if (node.hasExt && node.ext.drawMiniView)
				continue;
			if (!node.mw || !node.mw->module || !node.mw->model)
				continue;
			if (!node.rect.intersects(viewport))
				continue;
			visibleModels.insert(node.mw->model);
		}

		// Cancel pending requests for nodes that left the viewport; refresh LRU stamps.
		for (auto& pair : thumbnails) {
			ThumbTexture& t = pair.second;
			if (!visibleModels.count(pair.first)) {
				if (t.requestId != 0) {
					cancelModulePreview(t.requestId);
					t.requestId = 0;
				}
				continue;
			}
			t.lastUsedFrame = thumbnailFrame;
		}

		// Advance worker loads and time-slice at most one cache-miss render per frame.
		stepModulePreviews(1);

		// Poll completed results and upload textures (bounded per frame).
		int uploads = 0;
		const int maxUploads = 4;
		for (auto& pair : thumbnails) {
			if (uploads >= maxUploads)
				break;
			ThumbTexture& t = pair.second;
			if (t.requestId == 0)
				continue;
			if (!visibleModels.count(pair.first)) {
				cancelModulePreview(t.requestId);
				t.requestId = 0;
				continue;
			}
			if (t.failed) {
				cancelModulePreview(t.requestId);
				t.requestId = 0;
				continue;
			}
			ModulePreviewResult result;
			if (!pollModulePreview(t.requestId, &result))
				continue;
			t.requestId = 0;
			if (!result.ready || !result.pixels || result.width <= 0 || result.height <= 0) {
				t.failed = true;
				continue;
			}
			int handle = nvgCreateImageRGBA(vg, result.width, result.height, NVG_IMAGE_PREMULTIPLIED, result.pixels->data());
			if (handle > 0) {
				t.handle = handle;
				t.width = result.width;
				t.height = result.height;
				t.lastUsedFrame = thumbnailFrame;
				uploads++;
			}
			else {
				t.failed = true;
			}
		}

		// Request new previews with a per-frame budget, for visible generic nodes only.
		int newRequests = 0;
		const int maxNewRequests = 4;
		for (const NodalNode& node : nodes) {
			if (newRequests >= maxNewRequests)
				break;
			if (node.hasExt && node.ext.drawMiniView)
				continue;
			if (!node.mw || !node.mw->module || !node.mw->model)
				continue;
			if (!node.rect.intersects(viewport))
				continue;
			plugin::Model* model = node.mw->model;
			if (!model->plugin)
				continue;
			auto it = thumbnails.find(model);
			if (it == thumbnails.end()) {
				ThumbTexture t;
				t.lastUsedFrame = thumbnailFrame;
				it = thumbnails.insert(std::make_pair(model, t)).first;
			}
			ThumbTexture& t = it->second;
			if (t.handle >= 0 || t.failed || t.requestId != 0)
				continue;
			uint64_t id = requestModulePreview(model);
			if (id == 0)
				break; // Queue full or unavailable; retry next frame.
			t.requestId = id;
			t.lastUsedFrame = thumbnailFrame;
			newRequests++;
		}

		// Bound GPU memory: evict least-recently-used textures for offscreen nodes.
		size_t totalBytes = 0;
		size_t textureCount = 0;
		for (const auto& pair : thumbnails) {
			const ThumbTexture& t = pair.second;
			if (t.handle >= 0) {
				totalBytes += static_cast<size_t>(t.width) * static_cast<size_t>(t.height) * 4;
				textureCount++;
			}
		}
		const size_t maxTextures = 256;
		const size_t maxBytes = 48ull * 1024ull * 1024ull;
		if (textureCount > maxTextures || totalBytes > maxBytes) {
			std::vector<std::pair<uint64_t, plugin::Model*>> candidates;
			for (const auto& pair : thumbnails) {
				const ThumbTexture& t = pair.second;
				if (t.handle < 0)
					continue;
				if (visibleModels.count(pair.first))
					continue;
				candidates.push_back(std::make_pair(t.lastUsedFrame, pair.first));
			}
			std::sort(candidates.begin(), candidates.end());
			for (size_t i = 0; i < candidates.size() && (textureCount > maxTextures || totalBytes > maxBytes); i++) {
				auto it = thumbnails.find(candidates[i].second);
				if (it == thumbnails.end())
					continue;
				ThumbTexture& t = it->second;
				if (t.handle < 0 || t.requestId != 0)
					continue;
				if (thumbVg)
					nvgDeleteImage(thumbVg, t.handle);
				totalBytes -= static_cast<size_t>(t.width) * static_cast<size_t>(t.height) * 4;
				textureCount--;
				thumbnails.erase(it);
			}
		}
	}

	float canvasWidth() const {
		return std::max(0.f, box.size.x - (inspectorVisible ? kInspectorWidth : 0.f));
	}

	void zoomAt(float newZoom, math::Vec pivot) {
		newZoom = math::clamp(newZoom, nav::minZoom(nav::getSettings()), nav::maxZoom(nav::getSettings()));
		math::Vec world = screenToWorld(pivot);
		zoom = newZoom;
		pan = pivot.minus(world.mult(zoom));
	}

	void zoomStep(float factor) {
		math::Vec pivot(canvasWidth() * 0.5f, box.size.y * 0.5f);
		zoomAt(zoom * factor, pivot);
	}

	void zoomStepDirection(int direction) {
		math::Vec pivot(canvasWidth() * 0.5f, box.size.y * 0.5f);
		zoomAt(nav::steppedZoom(zoom, direction), pivot);
	}

	math::Vec zoomPivotAt(math::Vec pointer) const {
		if (nav::getSettings().zoomPivot == nav::PIVOT_CENTER)
			return math::Vec(canvasWidth() * 0.5f, box.size.y * 0.5f);
		return pointer;
	}

	void panByViewDelta(math::Vec viewDelta) {
		pan = pan.minus(viewDelta);
	}

	void resetZoom() {
		math::Vec pivot(canvasWidth() * 0.5f, box.size.y * 0.5f);
		zoomAt(1.f, pivot);
	}

	void fitToSelection() {
		ensureLayout();
		RackWidget* rack = (APP && APP->scene) ? APP->scene->rack : NULL;
		subpatch::Manager& sm = subpatch::get();
		bool found = false;
		math::Rect bounds;
		for (const NodalNode& node : nodes) {
			if (!rack || !rack->isSelected(node.mw))
				continue;
			bounds = found ? bounds.expand(node.rect) : node.rect;
			found = true;
		}
		for (const NodalSubpatch& sp : subpatchNodes) {
			if (!sm.selectedSubpatches.count(sp.id))
				continue;
			bounds = found ? bounds.expand(sp.rect) : sp.rect;
			found = true;
		}
		if (!found) {
			fitToContent();
			return;
		}
		fitRectToCanvas(bounds);
	}

	void fitToContent() {
		ensureLayout();
		bool found = false;
		math::Rect bounds;
		for (const NodalNode& node : nodes) {
			bounds = found ? bounds.expand(node.rect) : node.rect;
			found = true;
		}
		for (const NodalSubpatch& sp : subpatchNodes) {
			bounds = found ? bounds.expand(sp.rect) : sp.rect;
			found = true;
		}
		if (!found)
			return;
		fitRectToCanvas(bounds);
	}

	void centerOnSelection() {
		if (!APP || !APP->scene || !APP->scene->rack)
			return;
		ensureLayout();
		math::Rect bounds;
		bool found = false;
		for (const NodalNode& node : nodes) {
			if (!APP->scene->rack->isSelected(node.mw))
				continue;
			if (!found) {
				bounds = node.rect;
				found = true;
			}
			else {
				bounds = bounds.expand(node.rect);
			}
		}
		if (!found)
			return;
		pan = math::Vec(canvasWidth() * 0.5f, box.size.y * 0.5f).minus(bounds.getCenter().mult(zoom));
	}

	void autoArrangeAll() {
		if (!APP || !APP->scene || !APP->scene->rack)
			return;
		RackWidget* rack = APP->scene->rack;
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		std::vector<ModuleWidget*> modules = rack->getModules();
		std::map<ModuleWidget*, math::Vec> sizes;
		for (ModuleWidget* mw : modules) {
			if (!mw || !mw->module)
				continue;
			NodalExtension ext;
			bool hasExt = getExtensionForModel(mw->model, &ext);
			int wu = autoWidthUnits(vg, mw, hasExt ? &ext : NULL);
			int hu = autoHeightUnits(mw, hasExt ? &ext : NULL);
			sizes[mw] = math::Vec(wu * kUnit, hu * kUnit);
		}
		std::map<ModuleWidget*, int> depth;
		for (ModuleWidget* mw : modules)
			depth[mw] = 0;
		for (int iter = 0; iter < (int) modules.size(); iter++) {
			bool changed = false;
			for (CableWidget* cw : rack->getCompleteCables()) {
				if (!cw || !cw->outputPort || !cw->inputPort)
					continue;
				ModuleWidget* outMw = rack->getModule(cw->outputPort->module->id);
				ModuleWidget* inMw = rack->getModule(cw->inputPort->module->id);
				if (!outMw || !inMw || outMw == inMw)
					continue;
				int nd = depth[outMw] + 1;
				if (nd > depth[inMw] && nd < (int) modules.size()) {
					depth[inMw] = nd;
					changed = true;
				}
			}
			if (!changed)
				break;
		}
		std::map<int, std::vector<ModuleWidget*>> columns;
		for (ModuleWidget* mw : modules)
			columns[depth[mw]].push_back(mw);
		float x = 0.f;
		for (auto& pair : columns) {
			float y = 0.f;
			float colW = 0.f;
			for (ModuleWidget* mw : pair.second) {
				math::Vec size = sizes.count(mw) ? sizes.at(mw) : math::Vec(240.f, 120.f);
				rack->setNodalPos(mw, snapToGrid(math::Vec(x, y)));
				y += size.y + kUnit;
				colW = std::max(colW, size.x);
			}
			x = snapToGrid(math::Vec(x + colW + kUnit * 2.f, 0.f)).x;
		}
		updateLayout();
		fitToContent();
	}

	void autoArrangeWithConfirm() {
		std::string msg = string::translate("Nodal.confirmAutoArrange");
		if (!osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, msg.c_str()))
			return;
		autoArrangeAll();
	}

	void captureLayoutSignature(RackWidget* rack, const std::vector<ModuleWidget*>& modules) {
		layoutRack = rack;
		layoutModuleSig.clear();
		layoutModuleSig.reserve(modules.size());
		for (ModuleWidget* mw : modules) {
			if (!mw)
				continue;
			LayoutModuleSig sig;
			sig.mw = mw;
			sig.moduleId = mw->module ? mw->module->id : 0;
			sig.hasPos = rack ? rack->getNodalPos(mw, &sig.pos) : false;
			layoutModuleSig.push_back(sig);
		}
	}

	bool layoutSignatureMatches(RackWidget* rack) {
		if (!rack)
			return layoutModuleSig.empty();
		std::vector<ModuleWidget*> modules = rack->getModules();
		size_t count = 0;
		for (ModuleWidget* mw : modules) {
			if (mw)
				count++;
		}
		if (count != layoutModuleSig.size())
			return false;
		size_t idx = 0;
		for (ModuleWidget* mw : modules) {
			if (!mw)
				continue;
			const LayoutModuleSig& sig = layoutModuleSig[idx++];
			if (sig.mw != mw)
				return false;
			int64_t moduleId = mw->module ? mw->module->id : 0;
			if (sig.moduleId != moduleId)
				return false;
			math::Vec pos;
			bool hasPos = rack->getNodalPos(mw, &pos);
			if (hasPos != sig.hasPos || (hasPos && !pos.equals(sig.pos)))
				return false;
		}
		return true;
	}

	bool layoutNeedsUpdate() {
		if (!layoutValid)
			return true;
		RackWidget* rack = (APP && APP->scene) ? APP->scene->rack : NULL;
		if (rack != layoutRack)
			return true;
		if (showMiniViews != showMiniViewsLayout)
			return true;
		if (settings::language != languageLayout)
			return true;
		subpatch::Manager& sm = subpatch::get();
		if (sm.revision != lastSubpatchRevision)
			return true;
		if (!layoutSignatureMatches(rack))
			return true;
		return false;
	}

	void ensureLayout() {
		if (layoutNeedsUpdate())
			updateLayout();
	}

	math::Vec screenToWorld(math::Vec p) const {
		return p.minus(pan).div(zoom);
	}

	math::Vec worldToScreen(math::Vec p) const {
		return p.mult(zoom).plus(pan);
	}

	NodalNode* nodeAtWorld(math::Vec world, NodalNode::Port** portOut = NULL) {
		if (portOut)
			*portOut = NULL;
		int64_t focus = currentFocus();
		for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
			NodalNode& node = *it;
			if (focus != 0 && !isModuleEditable(node.mw))
				continue;
			if (portOut) {
				for (NodalNode::Port& port : node.ports) {
					math::Vec local = world.minus(port.pos);
					if (std::fabs(local.x) <= 9.f && std::fabs(local.y) <= 10.f) {
						*portOut = &port;
						return &node;
					}
				}
			}
			if (node.rect.contains(world))
				return &node;
		}
		return NULL;
	}

	PortWidget* findPortAtWorld(math::Vec world, NodalNode::Port** portOut = NULL) {
		NodalNode::Port* p = NULL;
		NodalNode* node = nodeAtWorld(world, &p);
		(void) node;
		if (portOut)
			*portOut = p;
		return p ? p->pw : NULL;
	}

	int autoWidthUnits(NVGcontext* vg, ModuleWidget* mw, const NodalExtension* ext) {
		int units = 4;
		if (ext && ext->getWidthUnits && mw->module) {
			int requested = ext->getWidthUnits(mw->module, ext->userData);
			if (requested > 0)
				units = requested;
		}
		else {
			// Generic auto width: slightly larger when port names are long
			float maxName = 0.f;
			if (vg) {
				for (PortWidget* pw : mw->getInputs()) {
					if (!pw || !pw->getPortInfo())
						continue;
					maxName = std::max(maxName, nodalMeasureText(vg, pw->getPortInfo()->getName(), 10.f, FONT_REGULAR));
				}
				for (PortWidget* pw : mw->getOutputs()) {
					if (!pw || !pw->getPortInfo())
						continue;
					maxName = std::max(maxName, nodalMeasureText(vg, pw->getPortInfo()->getName(), 10.f, FONT_REGULAR));
				}
			}
			if (maxName > 72.f)
				units = 5;
		}
		return (int) math::clamp(units, kMinWidthUnits, kMaxWidthUnits);
	}

	int autoHeightUnits(ModuleWidget* mw, const NodalExtension* ext) {
		int ports = (int) std::max(mw->getInputs().size(), mw->getOutputs().size());
		int requested = 0;
		if (ext && ext->getHeightUnits && mw->module)
			requested = ext->getHeightUnits(mw->module, ext->userData);
		float needed = kHeaderH + kPortTopPad + ports * kPortRowH + 10.f;
		int minUnits = (int) std::ceil(needed / kUnit);
		int units = requested > 0 ? requested : minUnits;
		units = std::max(units, minUnits);
		if (!showMiniViews)
			units = minUnits;
		return (int) math::clamp(units, kMinHeightUnits, kMaxHeightUnits);
	}

	void autoLayoutMissing(const std::vector<ModuleWidget*>& modules, const std::map<ModuleWidget*, math::Vec>& sizes) {
		if (!APP || !APP->scene || !APP->scene->rack)
			return;
		RackWidget* rack = APP->scene->rack;
		std::vector<ModuleWidget*> missing;
		for (ModuleWidget* mw : modules) {
			if (!rack->getNodalPos(mw, NULL))
				missing.push_back(mw);
		}
		if (missing.empty())
			return;

		// If no module has a position yet, use a simple layered layout from cables.
		bool anyPosition = false;
		for (ModuleWidget* mw : modules) {
			if (rack->getNodalPos(mw, NULL)) {
				anyPosition = true;
				break;
			}
		}
		if (!anyPosition) {
			std::map<ModuleWidget*, int> depth;
			for (ModuleWidget* mw : modules)
				depth[mw] = 0;
			for (int iter = 0; iter < (int) modules.size(); iter++) {
				bool changed = false;
				for (CableWidget* cw : rack->getCompleteCables()) {
					if (!cw || !cw->outputPort || !cw->inputPort)
						continue;
					ModuleWidget* outMw = rack->getModule(cw->outputPort->module->id);
					ModuleWidget* inMw = rack->getModule(cw->inputPort->module->id);
					if (!outMw || !inMw || outMw == inMw)
						continue;
					int nd = depth[outMw] + 1;
					if (nd > depth[inMw] && nd < (int) modules.size()) {
						depth[inMw] = nd;
						changed = true;
					}
				}
				if (!changed)
					break;
			}
			std::map<int, std::vector<ModuleWidget*>> columns;
			for (ModuleWidget* mw : modules)
				columns[depth[mw]].push_back(mw);
			float x = 0.f;
			for (auto& pair : columns) {
				float y = 0.f;
				float colW = 0.f;
				for (ModuleWidget* mw : pair.second) {
					math::Vec size = sizes.count(mw) ? sizes.at(mw) : math::Vec(240.f, 120.f);
					rack->setNodalPos(mw, snapToGrid(math::Vec(x, y)));
					y += size.y + kUnit;
					colW = std::max(colW, size.x);
				}
				x = snapToGrid(math::Vec(x + colW + kUnit * 2.f, 0.f)).x;
			}
			return;
		}

		// Some positions already exist: place new modules in the current viewport
		// at the first free slot, so modules added in the Eurorack view are
		// immediately visible when switching to the Nodal view.
		std::vector<math::Rect> occupied;
		for (ModuleWidget* mw : modules) {
			math::Vec pos;
			if (!rack->getNodalPos(mw, &pos))
				continue;
			math::Vec size = sizes.count(mw) ? sizes.at(mw) : math::Vec(220.f, 104.f);
			occupied.push_back(math::Rect(pos, size));
		}

		math::Vec viewTL = screenToWorld(math::Vec(24.f, 24.f));
		math::Vec viewBR = screenToWorld(math::Vec(std::max(48.f, canvasWidth() - 24.f), std::max(48.f, box.size.y - 24.f)));
		bool validView = viewBR.x > viewTL.x && viewBR.y > viewTL.y;
		if (!validView) {
			viewTL = math::Vec(0.f, 0.f);
			viewBR = math::Vec(1000.f, 700.f);
		}

		auto overlaps = [&](const math::Rect& r) {
			math::Rect padded = r.grow(math::Vec(16.f, 16.f));
			for (const math::Rect& o : occupied) {
				if (padded.intersects(o))
					return true;
			}
			return false;
		};

		auto clampToView = [&](math::Vec pos, math::Vec size) {
			float minX = std::ceil((viewTL.x + 16.f) / kUnit) * kUnit;
			float minY = std::ceil((viewTL.y + 16.f) / kUnit) * kUnit;
			float maxX = std::floor((viewBR.x - size.x - 16.f) / kUnit) * kUnit;
			float maxY = std::floor((viewBR.y - size.y - 16.f) / kUnit) * kUnit;
			if (maxX < minX)
				maxX = minX;
			if (maxY < minY)
				maxY = minY;
			pos = snapToGrid(pos);
			return math::Vec(math::clamp(pos.x, minX, maxX), math::clamp(pos.y, minY, maxY));
		};

		// Module added from the Nodal view: center it at the canvas click position.
		if (pendingAddValid && !missing.empty()) {
			ModuleWidget* mw = missing.back();
			math::Vec size = sizes.count(mw) ? sizes.at(mw) : math::Vec(240.f, 120.f);
			math::Vec pos = clampToView(pendingAddPos.minus(size.div(2.f)), size);
			rack->setNodalPos(mw, pos);
			occupied.push_back(math::Rect(pos, size));
			missing.pop_back();
			pendingAddValid = false;
		}

		float startX = std::ceil((viewTL.x + 16.f) / kUnit) * kUnit;
		float startY = std::ceil((viewTL.y + 16.f) / kUnit) * kUnit;
		float cursorX = startX;
		float cursorY = startY;
		for (ModuleWidget* mw : missing) {
			math::Vec size = sizes.count(mw) ? sizes.at(mw) : math::Vec(240.f, 120.f);
			float maxX = std::max(startX, std::floor((viewBR.x - size.x - 16.f) / kUnit) * kUnit);
			float maxY = std::max(startY, std::floor((viewBR.y - size.y - 16.f) / kUnit) * kUnit);
			math::Rect candidate(math::Vec(cursorX, cursorY), size);
			bool found = false;
			for (int attempt = 0; attempt < 400; attempt++) {
				cursorX = math::clamp(cursorX, startX, maxX);
				cursorY = math::clamp(cursorY, startY, maxY);
				candidate = math::Rect(snapToGrid(math::Vec(cursorX, cursorY)), size);
				if (!overlaps(candidate)) {
					found = true;
					break;
				}
				cursorX += kUnit;
				if (cursorX > maxX) {
					cursorX = startX;
					cursorY += kUnit;
					if (cursorY > maxY)
						cursorY = startY;
				}
			}
			if (!found) {
				// Keep it visible even if the viewport is crowded
				math::Vec centerPos = snapToGrid(math::Vec((startX + maxX) * 0.5f, (startY + maxY) * 0.5f));
				centerPos = math::Vec(math::clamp(centerPos.x, startX, maxX), math::clamp(centerPos.y, startY, maxY));
				candidate = math::Rect(centerPos, size);
			}
			rack->setNodalPos(mw, candidate.pos);
			occupied.push_back(candidate);
			cursorX = candidate.pos.x + size.x + kUnit;
			if (cursorX > maxX) {
				cursorX = startX;
				cursorY = candidate.pos.y + size.y + kUnit;
				if (cursorY > maxY)
					cursorY = startY;
			}
		}
	}

	void updateLayout() {
		layoutValid = true;
		nodes.clear();
		subpatchNodes.clear();
		portPositions.clear();
		nodeByModule.clear();
		virtualPortPositions.clear();
		virtualPortTargets.clear();
		allModuleRects.clear();
		visibleModuleIds.clear();
		if (!APP || !APP->scene || !APP->scene->rack) {
			layoutValid = false;
			return;
		}
		RackWidget* rack = APP->scene->rack;
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		subpatch::Manager& sm = subpatch::get();
		int64_t focus = sm.subpatches.count(sm.focus) ? sm.focus : 0;
		std::vector<ModuleWidget*> modules = rack->getModules();

		// Build hierarchy indices and module buckets once for this layout pass.
		std::map<int64_t, std::vector<int64_t>> childrenByParent = subpatch::childSubpatchIndex(sm);
		std::map<int64_t, int> depthById = subpatch::subpatchDepthIndex(sm);
		std::map<int64_t, std::vector<ModuleWidget*>> modulesByParent;

		// First compute sizes to auto-place missing modules
		std::map<ModuleWidget*, math::Vec> sizes;
		std::map<ModuleWidget*, NodalExtension> exts;
		std::map<ModuleWidget*, int> widthUnitsByWidget;
		std::map<ModuleWidget*, int> heightUnitsByWidget;
		std::map<int64_t, ModuleWidget*> moduleById;
		for (ModuleWidget* mw : modules) {
			if (!mw || !mw->module)
				continue;
			NodalExtension ext;
			bool hasExt = getExtensionForModel(mw->model, &ext);
			if (hasExt)
				exts[mw] = ext;
			int wu = autoWidthUnits(vg, mw, hasExt ? &ext : NULL);
			int hu = autoHeightUnits(mw, hasExt ? &ext : NULL);
			widthUnitsByWidget[mw] = wu;
			heightUnitsByWidget[mw] = hu;
			sizes[mw] = math::Vec(wu * kUnit, hu * kUnit);
			moduleById[mw->module->id] = mw;
			modulesByParent[subpatch::moduleParent(sm, mw->module->id)].push_back(mw);
		}
		autoLayoutMissing(modules, sizes);

		for (ModuleWidget* mw : modules) {
			if (!mw || !mw->module)
				continue;
			math::Vec pos;
			if (!rack->getNodalPos(mw, &pos))
				pos = math::Vec(0.f, 0.f);
			math::Vec snappedPos = snapToGrid(pos);
			auto sit = sizes.find(mw);
			math::Vec size = sit != sizes.end() ? sit->second : math::Vec(4 * kUnit, 2 * kUnit);
			allModuleRects[mw->module->id] = math::Rect(snappedPos, size);
		}

		// Visibility: Reaktor-like one-level navigation when focused inside a subpatch.
		std::set<int64_t> visibleSubs;
		if (focus != 0 && sm.subpatches.count(focus)) {
			visibleSubs.insert(focus);
			auto cit = childrenByParent.find(focus);
			if (cit != childrenByParent.end()) {
				for (int64_t sid : cit->second)
					visibleSubs.insert(sid);
			}
			auto mit = modulesByParent.find(focus);
			if (mit != modulesByParent.end()) {
				for (ModuleWidget* mw : mit->second) {
					if (mw && mw->module)
						visibleModuleIds.insert(mw->module->id);
				}
			}
		}
		else {
			std::function<void(int64_t)> collect = [&](int64_t parent) {
				auto cit = childrenByParent.find(parent);
				if (cit != childrenByParent.end()) {
					for (int64_t sid : cit->second) {
						auto it = sm.subpatches.find(sid);
						if (it == sm.subpatches.end())
							continue;
						visibleSubs.insert(sid);
						if (!it->second.collapsed)
							collect(sid);
					}
				}
				auto mit = modulesByParent.find(parent);
				if (mit != modulesByParent.end()) {
					for (ModuleWidget* mw : mit->second) {
						if (mw && mw->module)
							visibleModuleIds.insert(mw->module->id);
					}
				}
			};
			collect(0);
		}

		// Module nodes
		nodes.reserve(visibleModuleIds.size());
		for (ModuleWidget* mw : modules) {
			if (!mw || !mw->module || !visibleModuleIds.count(mw->module->id))
				continue;
			NodalNode node;
			node.mw = mw;
			auto extIt = exts.find(mw);
			if (extIt != exts.end()) {
				node.hasExt = true;
				node.ext = extIt->second;
			}
			auto wuIt = widthUnitsByWidget.find(mw);
			auto huIt = heightUnitsByWidget.find(mw);
			node.widthUnits = wuIt != widthUnitsByWidget.end() ? wuIt->second : 4;
			node.heightUnits = huIt != heightUnitsByWidget.end() ? huIt->second : 2;
			math::Vec pos;
			if (!rack->getNodalPos(mw, &pos))
				pos = math::Vec(0.f, 0.f);
			math::Vec snappedPos = snapToGrid(pos);
			if (!snappedPos.equals(pos)) {
				rack->setNodalPos(mw, snappedPos);
				pos = snappedPos;
			}
			node.rect = math::Rect(pos, math::Vec(node.widthUnits * kUnit, node.heightUnits * kUnit));
			if (mw->model) {
				node.displayName = nodalEllipsize(vg, mw->model->name, 11.5f, FONT_SEMIBOLD, node.rect.size.x - 16.f);
				node.displayBrand = nodalEllipsize(vg, mw->model->plugin ? mw->model->plugin->brand : "", 9.f, FONT_REGULAR, node.rect.size.x - 16.f);
			}

			std::vector<PortWidget*> inputs = mw->getInputs();
			std::vector<PortWidget*> outputs = mw->getOutputs();
			std::sort(inputs.begin(), inputs.end(), [](PortWidget* a, PortWidget* b) { return a->portId < b->portId; });
			std::sort(outputs.begin(), outputs.end(), [](PortWidget* a, PortWidget* b) { return a->portId < b->portId; });

			float maxName = 0.f;
			for (PortWidget* pw : inputs) {
				engine::PortInfo* info = pw ? pw->getPortInfo() : NULL;
				if (info)
					maxName = std::max(maxName, nodalMeasureText(vg, info->getName(), 10.f, FONT_REGULAR));
			}
			for (PortWidget* pw : outputs) {
				engine::PortInfo* info = pw ? pw->getPortInfo() : NULL;
				if (info)
					maxName = std::max(maxName, nodalMeasureText(vg, info->getName(), 10.f, FONT_REGULAR));
			}
			node.portColW = math::clamp(maxName + 26.f, 58.f, node.rect.size.x * 0.36f);
			node.ports.reserve(inputs.size() + outputs.size());

			int row = 0;
			for (PortWidget* pw : inputs) {
				if (!pw)
					continue;
				NodalNode::Port port;
				port.pw = pw;
				port.isInput = true;
				port.pos = math::Vec(node.rect.pos.x + 11.f, node.rect.pos.y + kHeaderH + kPortTopPad + row * kPortRowH + kPortRowH * 0.5f);
				engine::PortInfo* info = pw->getPortInfo();
				port.name = info ? info->getName() : "";
				port.label = nodalEllipsize(vg, port.name, 10.f, FONT_REGULAR, node.portColW - 18.f);
				node.ports.push_back(std::move(port));
				portPositions[pw] = node.ports.back().pos;
				row++;
			}
			row = 0;
			for (PortWidget* pw : outputs) {
				if (!pw)
					continue;
				NodalNode::Port port;
				port.pw = pw;
				port.isInput = false;
				port.pos = math::Vec(node.rect.pos.x + node.rect.size.x - 11.f, node.rect.pos.y + kHeaderH + kPortTopPad + row * kPortRowH + kPortRowH * 0.5f);
				engine::PortInfo* info = pw->getPortInfo();
				port.name = info ? info->getName() : "";
				port.label = nodalEllipsize(vg, port.name, 10.f, FONT_REGULAR, node.portColW - 18.f);
				node.ports.push_back(std::move(port));
				portPositions[pw] = node.ports.back().pos;
				row++;
			}

			node.miniRect = math::Rect(
				node.rect.pos.x + node.portColW + 4.f,
				node.rect.pos.y + kHeaderH + 6.f,
				std::max(0.f, node.rect.size.x - 2.f * node.portColW - 8.f),
				std::max(0.f, node.rect.size.y - kHeaderH - 12.f));

			nodes.push_back(std::move(node));
		}

		// Bucket virtual ports once per layout pass.
		std::map<int64_t, std::vector<const subpatch::VirtualPort*>> inVpsBySub;
		std::map<int64_t, std::vector<const subpatch::VirtualPort*>> outVpsBySub;
		for (auto& pair : sm.virtualPorts) {
			const subpatch::VirtualPort& vp = pair.second;
			if (vp.isInput)
				inVpsBySub[vp.subpatchId].push_back(&vp);
			else
				outVpsBySub[vp.subpatchId].push_back(&vp);
		}
		const std::vector<const subpatch::VirtualPort*> emptyVps;

		// Subtree module ids per subpatch (used by mini-maps), computed with memoization.
		std::map<int64_t, std::vector<int64_t>> subtreeModulesBySub;
		std::function<const std::vector<int64_t>&(int64_t)> getSubtreeModules;
		getSubtreeModules = [&](int64_t sid) -> const std::vector<int64_t>& {
			auto found = subtreeModulesBySub.find(sid);
			if (found != subtreeModulesBySub.end())
				return found->second;
			std::vector<int64_t> list;
			auto mit = modulesByParent.find(sid);
			if (mit != modulesByParent.end()) {
				for (ModuleWidget* mw : mit->second) {
					if (mw && mw->module)
						list.push_back(mw->module->id);
				}
			}
			auto cit = childrenByParent.find(sid);
			if (cit != childrenByParent.end()) {
				for (int64_t cid : cit->second) {
					const std::vector<int64_t>& child = getSubtreeModules(cid);
					list.insert(list.end(), child.begin(), child.end());
				}
			}
			auto inserted = subtreeModulesBySub.emplace(sid, std::move(list));
			return inserted.first->second;
		};

		// Subpatch containers: compute deepest first so parents can enclose children
		std::vector<int64_t> visSubs(visibleSubs.begin(), visibleSubs.end());
		std::sort(visSubs.begin(), visSubs.end(), [&](int64_t a, int64_t b) {
			auto da = depthById.find(a);
			auto db = depthById.find(b);
			int wa = da == depthById.end() ? 0 : da->second;
			int wb = db == depthById.end() ? 0 : db->second;
			if (wa != wb)
				return wa > wb;
			return a < b;
		});
		std::map<int64_t, NodalSubpatch> built;
		for (int64_t sid : visSubs) {
			auto infoIt = sm.subpatches.find(sid);
			if (infoIt == sm.subpatches.end())
				continue;
			const subpatch::Info& info = infoIt->second;
			NodalSubpatch sp;
			sp.id = sid;
			sp.parent = info.parent;
			sp.name = info.name;
			sp.color = info.color;
			if (focus != 0) {
				sp.collapsed = (sid != focus);
				sp.dimmed = false;
			}
			else {
				sp.collapsed = info.collapsed;
				sp.dimmed = false;
			}
			auto dit = depthById.find(sid);
			sp.depth = dit == depthById.end() ? 1 : dit->second;
			auto inIt = inVpsBySub.find(sid);
			const std::vector<const subpatch::VirtualPort*>& inVps = inIt == inVpsBySub.end() ? emptyVps : inIt->second;
			auto outIt = outVpsBySub.find(sid);
			const std::vector<const subpatch::VirtualPort*>& outVps = outIt == outVpsBySub.end() ? emptyVps : outIt->second;
			int maxPorts = (int) std::max(inVps.size(), outVps.size());
			sp.subtreeModuleIds = getSubtreeModules(sid);

			if (sp.collapsed) {
				int wu = (int) math::clamp(info.widthUnits, kMinWidthUnits, 16);
				int minHu = (int) std::ceil((kHeaderH + 20.f + maxPorts * kPortRowH) / kUnit);
				int hu = (int) math::clamp(std::max(info.heightUnits, std::max(2, minHu)), 2, 16);
				sp.widthUnits = wu;
				sp.heightUnits = hu;
				math::Vec pos = snapToGrid(info.nodalPos);
				sp.rect = math::Rect(pos, math::Vec(wu * kUnit, hu * kUnit));
				sp.header = math::Rect(sp.rect.pos, math::Vec(sp.rect.size.x, kHeaderH));
				sp.collapseRect = math::Rect(sp.rect.pos.x + sp.rect.size.x - 26.f, sp.rect.pos.y + 5.f, 20.f, 20.f);
				float maxLabel = 0.f;
				for (const subpatch::VirtualPort* vp : inVps)
					maxLabel = std::max(maxLabel, nodalMeasureText(vg, vp->name, 9.5f, FONT_REGULAR));
				for (const subpatch::VirtualPort* vp : outVps)
					maxLabel = std::max(maxLabel, nodalMeasureText(vg, vp->name, 9.5f, FONT_REGULAR));
				float sidePad = math::clamp(maxLabel + 28.f, 56.f, sp.rect.size.x * 0.34f);
				sp.miniRect = math::Rect(
					sp.rect.pos.x + sidePad,
					sp.rect.pos.y + kHeaderH + 8.f,
					std::max(0.f, sp.rect.size.x - sidePad * 2.f),
					std::max(0.f, sp.rect.size.y - kHeaderH - 16.f));
			}
			else {
				math::Rect bounds;
				bool any = false;
				auto mit = modulesByParent.find(sid);
				if (mit != modulesByParent.end()) {
					for (ModuleWidget* mw : mit->second) {
						if (!mw || !mw->module || !visibleModuleIds.count(mw->module->id))
							continue;
						auto rIt = allModuleRects.find(mw->module->id);
						if (rIt == allModuleRects.end())
							continue;
						bounds = any ? bounds.expand(rIt->second) : rIt->second;
						any = true;
					}
				}
				auto cit = childrenByParent.find(sid);
				if (cit != childrenByParent.end()) {
					for (int64_t cid : cit->second) {
						auto cIt = built.find(cid);
						if (cIt == built.end())
							continue;
						bounds = any ? bounds.expand(cIt->second.rect) : cIt->second.rect;
						any = true;
					}
				}
				if (!any) {
					math::Vec pos = snapToGrid(info.nodalPos);
					bounds = math::Rect(pos, math::Vec(4 * kUnit, 3 * kUnit));
				}
				float maxLabel = 0.f;
				for (const subpatch::VirtualPort* vp : inVps)
					maxLabel = std::max(maxLabel, nodalMeasureText(vg, vp->name, 9.5f, FONT_REGULAR));
				for (const subpatch::VirtualPort* vp : outVps)
					maxLabel = std::max(maxLabel, nodalMeasureText(vg, vp->name, 9.5f, FONT_REGULAR));
				const float padX = math::clamp(maxLabel + 32.f, 30.f, 150.f);
				const float padTop = kHeaderH + 18.f;
				const float padBottom = 18.f;
				sp.rect = math::Rect(
					math::Vec(bounds.pos.x - padX, bounds.pos.y - padTop),
					math::Vec(std::max(bounds.size.x + padX * 2.f, 4 * kUnit), bounds.size.y + padTop + padBottom));
				sp.header = math::Rect(sp.rect.pos, math::Vec(sp.rect.size.x, kHeaderH));
				sp.collapseRect = math::Rect(sp.rect.pos.x + sp.rect.size.x - 26.f, sp.rect.pos.y + 5.f, 20.f, 20.f);
				sp.widthUnits = (int) std::ceil(sp.rect.size.x / kUnit);
				sp.heightUnits = (int) std::ceil(sp.rect.size.y / kUnit);
				sp.miniRect = math::Rect(0.f, 0.f, 0.f, 0.f);
			}

			// Virtual ports on left/right edges
			sp.displayName = nodalEllipsize(vg, sp.name, 11.5f, FONT_SEMIBOLD, sp.rect.size.x - 88.f);
			sp.ports.reserve(inVps.size() + outVps.size());
			auto buildSide = [&](bool isInput) {
				const std::vector<const subpatch::VirtualPort*>& vps = isInput ? inVps : outVps;
				struct Item {
					const subpatch::VirtualPort* vp = NULL;
					std::vector<PortWidget*> pws;
					float y = 0.f;
				};
				std::vector<Item> items;
				for (const subpatch::VirtualPort* vp : vps) {
					if (!vp)
						continue;
					Item item;
					item.vp = vp;
					item.y = (sp.rect.pos.y + kHeaderH + sp.rect.pos.y + sp.rect.size.y) * 0.5f;
					float sumY = 0.f;
					int count = 0;
					for (const subpatch::PortTarget& target : vp->targets) {
						auto mwit = moduleById.find(target.moduleId);
						if (mwit == moduleById.end())
							continue;
						ModuleWidget* mw = mwit->second;
						if (!mw)
							continue;
						PortWidget* pw = isInput ? mw->getInput(target.portId) : mw->getOutput(target.portId);
						if (!pw)
							continue;
						item.pws.push_back(pw);
						auto pp = portPositions.find(pw);
						if (pp != portPositions.end() && !sp.collapsed) {
							sumY += pp->second.y;
							count++;
						}
					}
					if (item.pws.empty())
						continue;
					if (count > 0)
						item.y = sumY / (float) count;
					items.push_back(std::move(item));
				}
				int n = (int) items.size();
				if (n == 0)
					return;
				float top = sp.rect.pos.y + kHeaderH + (sp.collapsed ? 14.f : 18.f);
				float bottom = sp.rect.pos.y + sp.rect.size.y - (sp.collapsed ? 14.f : 18.f);
				if (bottom < top)
					bottom = top;
				if (sp.collapsed || n == 1) {
					for (int i = 0; i < n; i++)
						items[i].y = (n == 1) ? (top + bottom) * 0.5f : top + (bottom - top) * ((float) i / (float) (n - 1));
				}
				else {
					std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.y < b.y; });
					float minSpacing = kPortRowH;
					if (bottom - top < minSpacing * (n - 1)) {
						for (int i = 0; i < n; i++)
							items[i].y = (n == 1) ? (top + bottom) * 0.5f : top + (bottom - top) * ((float) i / (float) (n - 1));
					}
					else {
						for (int i = 0; i < n; i++)
							items[i].y = math::clamp(items[i].y, top, bottom);
						for (int i = 1; i < n; i++)
							items[i].y = std::max(items[i].y, items[i - 1].y + minSpacing);
						for (int i = n - 2; i >= 0; i--)
							items[i].y = std::min(items[i].y, items[i + 1].y - minSpacing);
					}
				}
				for (int i = 0; i < n; i++) {
					NodalSubpatchPort port;
					port.vpId = items[i].vp->id;
					port.pws = std::move(items[i].pws);
					port.isInput = isInput;
					port.name = items[i].vp->name;
					port.pos = math::Vec(isInput ? sp.rect.pos.x : sp.rect.pos.x + sp.rect.size.x, items[i].y);
					bool anyVisible = false;
					for (PortWidget* pw : port.pws) {
						auto pp = portPositions.find(pw);
						if (pp != portPositions.end()) {
							port.visibleTargetPositions.push_back(pp->second);
							anyVisible = true;
						}
					}
					port.hasVisibleTarget = !sp.collapsed && anyVisible;
					float maxLabelW = sp.collapsed ? std::max(24.f, sp.miniRect.pos.x - sp.rect.pos.x - 22.f) : 120.f;
					port.label = nodalEllipsize(vg, port.name, 9.5f, FONT_REGULAR, maxLabelW);
					port.labelWidth = nodalMeasureText(vg, port.label, 9.5f, FONT_REGULAR);
					sp.ports.push_back(std::move(port));
				}
			};
			buildSide(true);
			buildSide(false);
			built.emplace(sid, std::move(sp));
		}

		// Store subpatch nodes outer-first for drawing, reverse for hit testing
		std::vector<int64_t> drawOrder(visibleSubs.begin(), visibleSubs.end());
		std::sort(drawOrder.begin(), drawOrder.end(), [&](int64_t a, int64_t b) {
			auto da = depthById.find(a);
			auto db = depthById.find(b);
			int wa = da == depthById.end() ? 0 : da->second;
			int wb = db == depthById.end() ? 0 : db->second;
			if (wa != wb)
				return wa < wb;
			return a < b;
		});
		subpatchNodes.reserve(drawOrder.size());
		for (int64_t sid : drawOrder) {
			auto it = built.find(sid);
			if (it == built.end())
				continue;
			subpatchNodes.push_back(std::move(it->second));
		}
		for (const NodalSubpatch& sp : subpatchNodes) {
			for (const NodalSubpatchPort& port : sp.ports) {
				virtualPortPositions[port.vpId] = port.pos;
				virtualPortTargets[port.vpId] = port.pws;
			}
		}

		for (NodalNode& node : nodes)
			nodeByModule[node.mw] = &node;
		if (hoveredVirtualPort && !virtualPortPositions.count(hoveredVirtualPort))
			hoveredVirtualPort = 0;

		showMiniViewsLayout = showMiniViews;
		languageLayout = settings::language;
		lastSubpatchRevision = sm.revision;
		captureLayoutSignature(rack, modules);
	}

	math::Vec portPosition(PortWidget* pw) {
		auto it = portPositions.find(pw);
		if (it != portPositions.end())
			return it->second;
		return mouseWorld;
	}

	PortWidget* portAtWorld(math::Vec world, math::Vec* posOut = NULL, int64_t* vpOut = NULL, bool* isInputOut = NULL, std::string* nameOut = NULL) {
		if (vpOut)
			*vpOut = 0;
		int64_t focus = currentFocus();
		for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
			if (focus != 0 && !isModuleEditable(it->mw))
				continue;
			for (const NodalNode::Port& port : it->ports) {
				math::Vec d = world.minus(port.pos);
				if (std::fabs(d.x) <= 10.f && std::fabs(d.y) <= 11.f) {
					if (posOut)
						*posOut = port.pos;
					if (isInputOut)
						*isInputOut = port.isInput;
					if (nameOut)
						*nameOut = port.name;
					return port.pw;
				}
			}
		}
		for (auto it = subpatchNodes.rbegin(); it != subpatchNodes.rend(); ++it) {
			if (focus != 0 && !isSubpatchEditable(*it))
				continue;
			for (const NodalSubpatchPort& port : it->ports) {
				math::Vec d = world.minus(port.pos);
				if (std::fabs(d.x) <= 11.f && std::fabs(d.y) <= 11.f) {
					if (posOut)
						*posOut = port.pos;
					if (vpOut)
						*vpOut = port.vpId;
					if (isInputOut)
						*isInputOut = port.isInput;
					if (nameOut)
						*nameOut = port.name;
					return port.pws.empty() ? NULL : port.pws.front();
				}
			}
		}
		return NULL;
	}

	NodalSubpatch* subpatchHitAtWorld(math::Vec world) {
		for (auto it = subpatchNodes.rbegin(); it != subpatchNodes.rend(); ++it) {
			if (it->dimmed)
				continue;
			if (it->collapsed) {
				if (it->rect.contains(world))
					return &*it;
			}
			else if (it->header.contains(world)) {
				return &*it;
			}
		}
		return NULL;
	}

	NodalSubpatch* subpatchRectAtWorld(math::Vec world) {
		for (auto it = subpatchNodes.rbegin(); it != subpatchNodes.rend(); ++it) {
			if (it->dimmed)
				continue;
			if (it->rect.contains(world))
				return &*it;
		}
		return NULL;
	}

	NodalSubpatch* subpatchById(int64_t id) {
		for (NodalSubpatch& sp : subpatchNodes)
			if (sp.id == id)
				return &sp;
		return NULL;
	}

	int64_t currentFocus() {
		subpatch::Manager& sm = subpatch::get();
		return sm.subpatches.count(sm.focus) ? sm.focus : 0;
	}

	bool isModuleEditable(ModuleWidget* mw) {
		if (!mw || !mw->module)
			return false;
		int64_t focus = currentFocus();
		if (focus == 0)
			return true;
		return subpatch::moduleParent(subpatch::get(), mw->module->id) == focus;
	}

	bool isSubpatchEditable(const NodalSubpatch& sp) {
		int64_t focus = currentFocus();
		return focus == 0 || sp.id == focus || sp.parent == focus;
	}

	bool cableEndpointPos(CableWidget* cw, PortWidget* pw, math::Vec* out) {
		if (!pw || !pw->module)
			return false;
		if (cw && cw->cable) {
			subpatch::Manager& sm = subpatch::get();
			int64_t vpId = subpatch::boundaryVirtualPortForCable(sm, cw->cable, pw->module->id, pw->portId, pw->type == engine::Port::INPUT);
			if (vpId > 0) {
				auto it = virtualPortPositions.find(vpId);
				if (it != virtualPortPositions.end()) {
					*out = it->second;
					return true;
				}
			}
		}
		auto it = portPositions.find(pw);
		if (it != portPositions.end()) {
			*out = it->second;
			return true;
		}
		return false;
	}

	void updateSelectionFromWorldRect() {
		RackWidget* rack = APP->scene->rack;
		subpatch::Manager& sm = subpatch::get();
		rack->deselectAll();
		sm.selectedSubpatches.clear();
		math::Rect selectionBox = math::Rect::fromCorners(selectionStartWorld, selectionEndWorld);
		if (selectionBox.size.x <= 0.f && selectionBox.size.y <= 0.f)
			return;
		for (const NodalNode& node : nodes) {
			if (selectionBox.intersects(node.rect))
				rack->select(node.mw, true);
		}
		for (const NodalSubpatch& sp : subpatchNodes) {
			if (sp.collapsed && selectionBox.intersects(sp.rect))
				subpatch::selectSubpatch(sm, sp.id, true);
		}
	}

	void fitRectToCanvas(math::Rect bounds) {
		float cw = canvasWidth();
		float ch = box.size.y;
		if (bounds.size.x <= 0.f || bounds.size.y <= 0.f || cw <= 0.f || ch <= 0.f)
			return;
		const float topInset = 72.f;
		const float sideInset = 64.f;
		const float bottomInset = 56.f;
		float availW = std::max(40.f, cw - sideInset * 2.f);
		float availH = std::max(40.f, ch - topInset - bottomInset);
		float z = math::clamp(std::min(availW / bounds.size.x, availH / bounds.size.y), nav::minZoom(nav::getSettings()), std::min(1.5f, nav::maxZoom(nav::getSettings())));
		zoom = z;
		math::Vec center(cw * 0.5f, topInset + availH * 0.5f);
		pan = center.minus(bounds.getCenter().mult(z));
	}

	void fitToFocus() {
		ensureLayout();
		subpatch::Manager& sm = subpatch::get();
		int64_t focus = sm.subpatches.count(sm.focus) ? sm.focus : 0;
		if (focus == 0) {
			fitToContent();
			return;
		}
		if (NodalSubpatch* sp = subpatchById(focus)) {
			fitRectToCanvas(sp->rect);
		}
	}

	void cancelRename() {
		if (!renameField)
			return;
		renameField->hide();
		if (APP && APP->event)
			APP->event->setSelectedWidget(NULL);
	}

	void beginRename(int64_t id) {
		subpatch::Manager& sm = subpatch::get();
		auto it = sm.subpatches.find(id);
		if (it == sm.subpatches.end())
			return;
		ensureLayout();
		NodalSubpatch* sp = subpatchById(id);
		if (!sp)
			return;
		if (!renameField) {
			renameField = new InlineRenameField;
			addChild(renameField);
			renameField->onCommit = [this](int64_t sid, const std::string& text) {
				subpatch::renameSubpatchAction(sid, text);
				cancelRename();
			};
			renameField->onCancel = [this]() {
				cancelRename();
			};
		}
		renameField->subpatchId = id;
		renameField->setText(it->second.name);
		renameField->selectAll();
		math::Vec tl = worldToScreen(sp->header.pos);
		renameField->box.pos = tl.plus(math::Vec(42.f * zoom, 4.f * zoom));
		renameField->box.size = math::Vec(std::max(90.f, (sp->header.size.x - 84.f) * zoom), std::max(20.f, 22.f * zoom));
		renameField->show();
		if (APP && APP->event)
			APP->event->setSelectedWidget(renameField);
	}

	void openSubpatchMenu(int64_t id) {
		subpatch::Manager& sm = subpatch::get();
		auto it = sm.subpatches.find(id);
		if (it == sm.subpatches.end())
			return;
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(it->second.name));
		menu->addChild(createMenuItem(string::translate("Subpatch.enter"), "", [id]() {
			subpatch::navigateTo(subpatch::get(), id, true);
			subpatchNotifyFocusChanged();
		}));
		menu->addChild(createMenuItem(string::translate("Subpatch.rename"), "", [id]() {
			auto it2 = subpatch::get().subpatches.find(id);
			if (it2 == subpatch::get().subpatches.end())
				return;
			char* s = osdialog_prompt(OSDIALOG_INFO, string::translate("Subpatch.rename").c_str(), it2->second.name.c_str());
			if (s) {
				subpatch::renameSubpatchAction(id, s);
				std::free(s);
			}
		}));
		menu->addChild(createSubmenuItem(string::translate("Subpatch.color"), "", [id](ui::Menu* submenu) {
			for (NVGcolor c : subpatch::colorPalette()) {
				submenu->addChild(createMenuItem(color::toHexString(c), "", [id, c]() {
					subpatch::setSubpatchColorAction(id, c);
				}));
			}
		}));
		bool collapsed = it->second.collapsed;
		menu->addChild(createMenuItem(collapsed ? string::translate("Subpatch.expand") : string::translate("Subpatch.collapse"), "", [id, collapsed]() {
			subpatch::setSubpatchCollapsedAction(id, !collapsed);
		}));
		menu->addChild(createMenuItem(string::translate("Subpatch.selectContents"), "", [id]() {
			subpatch::Manager& mm = subpatch::get();
			subpatch::navigateTo(mm, id, true);
			if (APP->scene && APP->scene->rack) {
				APP->scene->rack->deselectAll();
				for (int64_t mid : subpatch::childModules(mm, id)) {
					ModuleWidget* mw = APP->scene->rack->getModule(mid);
					if (mw)
						APP->scene->rack->select(mw, true);
				}
			}
		}));
		menu->addChild(new ui::MenuSeparator);
		menu->addChild(createMenuItem(string::translate("RackWidget.copy"), "", [id]() {
			subpatch::Manager& mm = subpatch::get();
			mm.selectedSubpatches.clear();
			if (APP->scene && APP->scene->rack)
				APP->scene->rack->deselectAll();
			subpatch::selectSubpatch(mm, id, true);
			if (APP->scene && APP->scene->rack)
				APP->scene->rack->copyClipboardSelection();
		}));
		menu->addChild(createMenuItem(string::translate("RackWidget.duplicate"), "", [id]() {
			subpatch::Manager& mm = subpatch::get();
			mm.selectedSubpatches.clear();
			if (APP->scene && APP->scene->rack)
				APP->scene->rack->deselectAll();
			subpatch::selectSubpatch(mm, id, true);
			if (APP->scene && APP->scene->rack)
				APP->scene->rack->cloneSelectionAction(false);
		}));
		menu->addChild(new ui::MenuSeparator);
		menu->addChild(createMenuItem(string::translate("Subpatch.ungroup"), "", [id]() {
			subpatch::ungroupSubpatchAction(NULL, id);
		}));
		menu->addChild(createMenuItem(string::translate("RackWidget.delete"), "", [id]() {
			subpatch::deleteSubpatchAction(NULL, id);
		}));
	}

	void cancelCableDrag() {
		if (cableWidget) {
			APP->scene->rack->removeCable(cableWidget);
			delete cableWidget;
			cableWidget = NULL;
		}
		if (cableHistory) {
			delete cableHistory;
			cableHistory = NULL;
		}
		draggingCableReset();
	}

	void draggingCableReset() {
		cableDragStarted = false;
		cableOriginPort = NULL;
		cableHoverPort = NULL;
		cableMissingType = engine::Port::INPUT;
		pressedPort = NULL;
		pressedVirtualPort = 0;
		cableStartOverrideValid = false;
		cableHoverIsPreview = false;
		cableHoverVirtualValid = false;
		cableOriginVirtualPort = 0;
		cableOriginTargets.clear();
		cableOriginForceNew = false;
		cableOriginExisting = false;
		cableHoverVirtualPort = 0;
		cableLinkTargetPort = NULL;
		cableLinkTargetVp = 0;
	}

	void pushCableHistory() {
		if (!cableHistory)
			return;
		if (cableHistory->isEmpty()) {
			delete cableHistory;
		}
		else if (cableHistory->actions.size() == 1) {
			APP->history->push(cableHistory->actions[0]);
			cableHistory->actions.clear();
			delete cableHistory;
		}
		else {
			APP->history->push(cableHistory);
		}
		cableHistory = NULL;
	}

	std::vector<PortWidget*> virtualPortTargetWidgets(int64_t vpId, engine::Port::Type type) {
		std::vector<PortWidget*> out;
		if (vpId <= 0 || !APP || !APP->scene || !APP->scene->rack)
			return out;
		subpatch::Manager& sm = subpatch::get();
		subpatch::VirtualPort* vp = subpatch::findVirtualPortById(sm, vpId);
		if (!vp)
			return out;
		for (const subpatch::PortTarget& target : vp->targets) {
			ModuleWidget* mw = APP->scene->rack->getModule(target.moduleId);
			if (!mw)
				continue;
			PortWidget* pw = (type == engine::Port::INPUT) ? mw->getInput(target.portId) : mw->getOutput(target.portId);
			if (pw && pw->type == type)
				out.push_back(pw);
		}
		return out;
	}

	void beginCableDrag(PortWidget* port) {
		RackWidget* rack = APP->scene->rack;
		cableHistory = new history::ComplexAction;
		cableHistory->name = string::translate("PortWidget.history.moveCable");
		cableOriginVirtualPort = 0;
		cableOriginTargets.clear();
		cableOriginExisting = false;

		int mods = APP->window->getMods();
		bool forceNew = (mods & RACK_MOD_MASK) == RACK_MOD_CTRL;
		CableWidget* existing = forceNew ? NULL : rack->getTopCable(port);
		cableOriginExisting = existing != NULL;

		if (existing) {
			history::CableRemove* h = new history::CableRemove;
			h->setCable(existing);
			cableHistory->push(h);
			existing->getPort(port->type) = NULL;
			existing->updateCable();
			cableWidget = existing;
		}
		else {
			CableWidget* cw = new CableWidget;
			cw->color = rack->getNextCableColor();
			cw->getPort(port->type) = port;
			rack->addCable(cw);
			cableWidget = cw;
		}
		// Determine the actual missing endpoint type from the fixed endpoint
		if (cableWidget && cableWidget->outputPort && !cableWidget->inputPort)
			cableMissingType = engine::Port::INPUT;
		else if (cableWidget && cableWidget->inputPort && !cableWidget->outputPort)
			cableMissingType = engine::Port::OUTPUT;
		else
			cableMissingType = (port->type == engine::Port::INPUT) ? engine::Port::OUTPUT : engine::Port::INPUT;
		cableOriginPort = port;
		cableOriginForceNew = forceNew;
		cableLinkTargetPort = NULL;
		cableLinkTargetVp = 0;
		cableDragStarted = true;
		cableHoverPort = NULL;
	}

	void beginVirtualCableDrag(int64_t vpId) {
		RackWidget* rack = APP->scene->rack;
		subpatch::VirtualPort* vp = subpatch::findVirtualPortById(subpatch::get(), vpId);
		if (!vp || !rack)
			return;
		engine::Port::Type portType = vp->isInput ? engine::Port::INPUT : engine::Port::OUTPUT;
		std::vector<PortWidget*> targets = virtualPortTargetWidgets(vpId, portType);
		if (targets.empty())
			return;
		cableHistory = new history::ComplexAction;
		cableHistory->name = string::translate("PortWidget.history.moveCable");
		int mods = APP->window->getMods();
		bool forceNew = (mods & RACK_MOD_MASK) == RACK_MOD_CTRL;
		NVGcolor color = rack->getNextCableColor();
		if (!forceNew) {
			for (PortWidget* pw : targets) {
				for (CableWidget* cw : rack->getCompleteCablesOnPort(pw)) {
					if (cw) {
						color = cw->color;
						break;
					}
				}
				break;
			}
		}
		CableWidget* cw = new CableWidget;
		cw->color = color;
		cw->getPort(portType) = targets.front();
		rack->addCable(cw);
		cableWidget = cw;
		cableOriginVirtualPort = vpId;
		cableOriginTargets = targets;
		cableOriginForceNew = forceNew;
		cableLinkTargetPort = NULL;
		cableLinkTargetVp = 0;
		cableMissingType = (portType == engine::Port::INPUT) ? engine::Port::OUTPUT : engine::Port::INPUT;
		cableOriginPort = targets.front();
		cableDragStarted = true;
		cableHoverPort = NULL;
	}

	void finishCableDrag() {
		if (!cableDragStarted) {
			draggingCableReset();
			return;
		}
		RackWidget* rack = APP->scene->rack;
		NVGcolor color = cableWidget ? cableWidget->color : rack->getNextCableColor();

		// Same-direction drop: link a physical port to a virtual port target list
		if (cableLinkTargetPort && cableOriginVirtualPort > 0) {
			int64_t vpId = cableOriginVirtualPort;
			int64_t moduleId = cableLinkTargetPort->module ? cableLinkTargetPort->module->id : 0;
			int portId = cableLinkTargetPort->portId;
			if (cableWidget) {
				rack->removeCable(cableWidget);
				delete cableWidget;
				cableWidget = NULL;
			}
			pushCableHistory();
			draggingCableReset();
			if (moduleId != 0)
				subpatch::addVirtualPortTargetAction(vpId, moduleId, portId);
			return;
		}
		if (cableLinkTargetVp > 0 && cableOriginPort && cableOriginPort->module) {
			int64_t vpId = cableLinkTargetVp;
			int64_t moduleId = cableOriginPort->module->id;
			int portId = cableOriginPort->portId;
			if (cableWidget) {
				rack->removeCable(cableWidget);
				delete cableWidget;
				cableWidget = NULL;
			}
			pushCableHistory();
			draggingCableReset();
			subpatch::addVirtualPortTargetAction(vpId, moduleId, portId);
			return;
		}

		// Resolve fixed and destination port groups
		std::vector<PortWidget*> fixedPorts;
		if (cableOriginVirtualPort > 0) {
			fixedPorts = cableOriginTargets;
		}
		else if (cableWidget) {
			PortWidget* fixed = (cableMissingType == engine::Port::INPUT) ? cableWidget->outputPort : cableWidget->inputPort;
			if (fixed)
				fixedPorts.push_back(fixed);
		}

		std::vector<PortWidget*> destPorts;
		if (cableHoverVirtualPort > 0)
			destPorts = virtualPortTargetWidgets(cableHoverVirtualPort, cableMissingType);
		else if (cableHoverPort && cableHoverPort->type == cableMissingType)
			destPorts.push_back(cableHoverPort);

		struct Pair {
			PortWidget* out;
			PortWidget* in;
		};
		std::vector<Pair> pairs;
		if (cableMissingType == engine::Port::INPUT) {
			for (PortWidget* out : fixedPorts) {
				for (PortWidget* in : destPorts) {
					if (out && in && out->type == engine::Port::OUTPUT && in->type == engine::Port::INPUT && !rack->getCable(out, in))
						pairs.push_back({out, in});
				}
			}
		}
		else {
			for (PortWidget* out : destPorts) {
				for (PortWidget* in : fixedPorts) {
					if (out && in && out->type == engine::Port::OUTPUT && in->type == engine::Port::INPUT && !rack->getCable(out, in))
						pairs.push_back({out, in});
				}
			}
		}

		if (pairs.empty()) {
			if (cableOriginExisting && cableWidget && cableOriginPort) {
				cableWidget->getPort(cableOriginPort->type) = cableOriginPort;
				cableWidget->updateCable();
				cableWidget = NULL;
				delete cableHistory;
				cableHistory = NULL;
			}
			else {
				if (cableWidget) {
					rack->removeCable(cableWidget);
					delete cableWidget;
					cableWidget = NULL;
				}
				if (cableHistory) {
					if (cableHistory->isEmpty()) {
						delete cableHistory;
						cableHistory = NULL;
					}
					else {
						pushCableHistory();
					}
				}
			}
			draggingCableReset();
			return;
		}

		// Default virtual-port drag moves existing connections; Ctrl drag adds new ones
		if (cableOriginVirtualPort > 0 && !cableOriginForceNew) {
			std::vector<CableWidget*> oldCables;
			for (PortWidget* pw : fixedPorts) {
				for (CableWidget* cw : rack->getCompleteCablesOnPort(pw)) {
					if (cw && cw != cableWidget && std::find(oldCables.begin(), oldCables.end(), cw) == oldCables.end())
						oldCables.push_back(cw);
				}
			}
			for (CableWidget* cw : oldCables) {
				history::CableRemove* h = new history::CableRemove;
				h->setCable(cw);
				cableHistory->push(h);
				rack->removeCable(cw);
				delete cw;
			}
		}
		// Remove temporary / grabbed cable widget
		if (cableWidget) {
			rack->removeCable(cableWidget);
			delete cableWidget;
			cableWidget = NULL;
		}
		for (const Pair& pair : pairs) {
			CableWidget* cw = new CableWidget;
			cw->color = color;
			cw->outputPort = pair.out;
			cw->inputPort = pair.in;
			rack->addCable(cw);
			cw->updateCable();
			history::CableAdd* h = new history::CableAdd;
			h->setCable(cw);
			cableHistory->push(h);
		}
		pushCableHistory();
		draggingCableReset();
	}

	void startCableDragFromPreview(PortWidget* port, math::Vec sceneStart) {
		if (!port)
			return;
		cancelCableDrag();
		beginCableDrag(port);
		if (cableDragStarted) {
			math::Vec local = sceneStart.minus(getAbsoluteOffset(math::Vec(0.f, 0.f)));
			cableStartOverrideWorld = screenToWorld(local);
			cableStartOverrideValid = true;
		}
		dragMode = DRAG_NONE;
	}

	void updateCableDragFromSceneMouse() {
		if (!cableDragStarted)
			return;
		math::Vec local = APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f)));
		mousePos = local;
		mouseWorld = screenToWorld(local);
		NodalNode::Port* port = NULL;
		nodeAtWorld(mouseWorld, &port);
		PortWidget* hovered = port ? port->pw : NULL;
		if (hovered && hovered->type != cableMissingType)
			hovered = NULL;
		cableHoverPort = hovered;
		cableHoverIsPreview = false;
	}

	void endCableDragFromPreview() {
		if (cableDragStarted)
			finishCableDrag();
		else
			draggingCableReset();
		cableStartOverrideValid = false;
		dragMode = DRAG_NONE;
	}

	void deleteCable(CableWidget* cw) {
		if (!cw)
			return;
		history::CableRemove* h = new history::CableRemove;
		h->setCable(cw);
		APP->history->push(h);
		APP->scene->rack->removeCable(cw);
		delete cw;
	}

	CableWidget* cableAtWorld(math::Vec world) {
		if (!APP || !APP->scene || !APP->scene->rack)
			return NULL;
		CableWidget* best = NULL;
		float bestDist = 10.f / std::max(0.5f, zoom);
		for (CableWidget* cw : APP->scene->rack->getCompleteCables()) {
			if (!cw || !cw->isComplete())
				continue;
			math::Vec a, b;
			if (!cableEndpointPos(cw, cw->outputPort, &a) || !cableEndpointPos(cw, cw->inputPort, &b))
				continue;
			math::Vec slump = a.plus(b).div(2.f);
			slump.y += (1.f - settings::cableTension) * (150.f + a.minus(b).norm());
			for (int i = 0; i <= 24; i++) {
				float t = i / 24.f;
				float mt = 1.f - t;
				math::Vec p = a.mult(mt * mt).plus(slump.mult(2.f * mt * t)).plus(b.mult(t * t));
				float d = p.minus(world).norm();
				if (d < bestDist) {
					bestDist = d;
					best = cw;
				}
			}
		}
		return best;
	}

	void updateInspectorTarget() {
		RackWidget* rack = APP->scene->rack;
		// Validate current target
		if (inspector->target) {
			bool found = false;
			for (ModuleWidget* mw : rack->getModules()) {
				if (mw == inspector->target) {
					found = true;
					break;
				}
			}
			if (!found)
				inspector->setTarget(NULL);
		}
		if (!inspector->target) {
			const std::set<ModuleWidget*>& selected = rack->getSelected();
			if (!selected.empty())
				inspector->setTarget(*selected.begin());
		}
	}

	void step() override {
		if (!visible)
			return;
		subpatch::Manager& sm = subpatch::get();
		bool focusChanged = false;
		if (lastFocus == -1) {
			lastFocus = sm.focus;
			layoutValid = false;
		}
		else if (lastFocus != sm.focus) {
			lastFocus = sm.focus;
			layoutValid = false;
			focusChanged = true;
		}
		ensureLayout();
		if (focusChanged || pendingFitFocus) {
			pendingFitFocus = false;
			fitToFocus();
		}
		updateInspectorTarget();
		updateVisibleThumbnails();
		if (pendingAddValid && APP && APP->scene && APP->scene->browser && !APP->scene->browser->isVisible())
			pendingAddValid = false;
		if (sm.pendingRename) {
			int64_t id = sm.pendingRename;
			sm.pendingRename = 0;
			beginRename(id);
		}
		float cw = canvasWidth();
		bool showSubInspector = false;
		if (!sm.selectedSubpatches.empty()) {
			int64_t sid = *sm.selectedSubpatches.begin();
			if (sm.subpatches.count(sid)) {
				subpatchInspector->subpatchId = sid;
				showSubInspector = true;
			}
		}
		inspector->visible = inspectorVisible && !showSubInspector;
		inspector->box.pos = math::Vec(cw, 0.f);
		inspector->box.size = math::Vec(kInspectorWidth, box.size.y);
		subpatchInspector->visible = inspectorVisible && showSubInspector;
		subpatchInspector->box.pos = math::Vec(cw, 0.f);
		subpatchInspector->box.size = math::Vec(kInspectorWidth, box.size.y);
		if (renameField && renameField->visible && APP && APP->event && APP->event->getSelectedWidget() != renameField) {
			cancelRename();
		}
		if (renameField && renameField->visible) {
			if (NodalSubpatch* sp = subpatchById(renameField->subpatchId)) {
				math::Vec tl = worldToScreen(sp->header.pos);
				renameField->box.pos = tl.plus(math::Vec(42.f * zoom, 4.f * zoom));
				renameField->box.size = math::Vec(std::max(90.f, (sp->header.size.x - 84.f) * zoom), std::max(20.f, 22.f * zoom));
			}
			else {
				cancelRename();
			}
		}
		toolbar->box.pos = math::Vec(std::max(8.f, (cw - toolbar->box.size.x) * 0.5f), 12.f);
		if (APP && APP->scene)
			mousePos = APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f)));
		mouseWorld = screenToWorld(mousePos);
		OpaqueWidget::step();
	}

	void drawCable(NVGcontext* vg, math::Vec a, math::Vec b, NVGcolor color, float thickness, float opacity) {
		if (opacity <= 0.f)
			return;
		math::Vec slump = a.plus(b).div(2.f);
		slump.y += (1.f - settings::cableTension) * (150.f + a.minus(b).norm());
		NVGcolor c = color;
		c.a *= std::pow(math::clamp(opacity, 0.f, 1.f), 1.5f);
		nvgLineCap(vg, NVG_ROUND);
		nvgLineJoin(vg, NVG_ROUND);
		// Shadow
		nvgBeginPath(vg);
		nvgMoveTo(vg, VEC_ARGS(a.plus(math::Vec(0.f, 3.f))));
		nvgQuadTo(vg, VEC_ARGS(slump.plus(math::Vec(0.f, 5.f))), VEC_ARGS(b.plus(math::Vec(0.f, 3.f))));
		nvgStrokeWidth(vg, thickness + 2.f);
		nvgStrokeColor(vg, nvgRGBAf(0.f, 0.f, 0.f, 0.25f * c.a));
		nvgStroke(vg);
		// Cable
		nvgBeginPath(vg);
		nvgMoveTo(vg, VEC_ARGS(a));
		nvgQuadTo(vg, VEC_ARGS(slump), VEC_ARGS(b));
		nvgStrokeWidth(vg, thickness);
		nvgStrokeColor(vg, c);
		nvgStroke(vg);
	}

	void drawPlugCap(NVGcontext* vg, math::Vec pos, NVGcolor color, float radius) {
		nvgBeginPath(vg);
		nvgCircle(vg, pos.x, pos.y, radius + 2.2f);
		nvgFillColor(vg, nvgRGBAf(0.06f, 0.07f, 0.09f, 0.92f));
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.1f);
		nvgStrokeColor(vg, color::alpha(color, 0.55f));
		nvgStroke(vg);
		nvgBeginPath(vg);
		nvgCircle(vg, pos.x, pos.y, radius);
		nvgFillColor(vg, color);
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.1f);
		nvgStrokeColor(vg, color::mult(color, 0.55f));
		nvgStroke(vg);
		nvgBeginPath(vg);
		nvgCircle(vg, pos.x - radius * 0.28f, pos.y - radius * 0.28f, radius * 0.28f);
		nvgFillColor(vg, nvgRGBAf(1.f, 1.f, 1.f, 0.30f));
		nvgFill(vg);
	}

	void drawGenericMiniView(NVGcontext* vg, const NodalNode& node, const NodalPalette& p) {
		math::Rect r = node.miniRect;
		if (r.size.x <= 8.f || r.size.y <= 8.f)
			return;
		// Prefer the module preview thumbnail if already uploaded; never block here.
		ThumbTexture* thumb = (thumbVg == vg) ? findThumbnail(node.mw ? node.mw->model : NULL) : NULL;
		if (thumb && thumb->handle >= 0 && thumb->width > 0 && thumb->height > 0) {
			float scale = std::min(r.size.x / thumb->width, r.size.y / thumb->height);
			float dw = thumb->width * scale;
			float dh = thumb->height * scale;
			float dx = r.pos.x + (r.size.x - dw) * 0.5f;
			float dy = r.pos.y + (r.size.y - dh) * 0.5f;
			nvgBeginPath(vg);
			nvgRect(vg, dx, dy, dw, dh);
			NVGpaint paint = nvgImagePattern(vg, dx, dy, dw, dh, 0.f, thumb->handle, 1.f);
			nvgFillPaint(vg, paint);
			nvgFill(vg);
			return;
		}
		// Fallback if no preview could be rendered
		engine::Module* module = node.mw->module;
		if (!module)
			return;
		int rows = (int) std::floor((r.size.y - 4.f) / 16.f);
		if (rows <= 0)
			return;
		int drawn = 0;
		for (int i = 0; i < (int) module->paramQuantities.size() && drawn < rows; i++) {
			engine::ParamQuantity* pq = module->paramQuantities[i];
			if (!pq)
				continue;
			float y = r.pos.y + 3.f + drawn * 16.f;
			std::string name = nodalEllipsize(vg, pq->name, 8.5f, FONT_REGULAR, r.size.x - 4.f);
			nodalDrawText(vg, name, r.pos.x + 2.f, y + 5.f, 8.5f, FONT_REGULAR, p.muted);
			float norm = math::clamp(pq->getScaledValue(), 0.f, 1.f);
			float trackW = std::max(4.f, r.size.x - 4.f);
			nvgBeginPath(vg);
			nvgRoundedRect(vg, r.pos.x + 2.f, y + 10.f, trackW, 2.5f, 1.25f);
			nvgFillColor(vg, p.controlBg);
			nvgFill(vg);
			nvgBeginPath(vg);
			nvgRoundedRect(vg, r.pos.x + 2.f, y + 10.f, std::max(2.f, trackW * norm), 2.5f, 1.25f);
			nvgFillColor(vg, p.accent);
			nvgFill(vg);
			drawn++;
		}
	}

	void drawMiniMap(NVGcontext* vg, const NodalSubpatch& sp, const NodalPalette& p) {
		math::Rect r = sp.miniRect;
		if (r.size.x <= 8.f || r.size.y <= 8.f)
			return;
		nvgBeginPath(vg);
		nvgRoundedRect(vg, RECT_ARGS(r), 3.f);
		nvgFillColor(vg, p.miniBg);
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, color::alpha(sp.color, 0.30f));
		nvgStroke(vg);

		math::Rect bounds;
		bool any = false;
		std::map<int64_t, math::Rect> rectById;
		for (int64_t mid : sp.subtreeModuleIds) {
			auto it = allModuleRects.find(mid);
			if (it == allModuleRects.end())
				continue;
			rectById[mid] = it->second;
			bounds = any ? bounds.expand(it->second) : it->second;
			any = true;
		}
		if (!any) {
			nodalDrawText(vg, string::translate("Subpatch.empty"), r.pos.x + r.size.x * 0.5f, r.pos.y + r.size.y * 0.5f, 9.f, FONT_REGULAR, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			return;
		}
		float pad = 8.f;
		float availW = std::max(4.f, r.size.x - pad * 2.f);
		float availH = std::max(4.f, r.size.y - pad * 2.f);
		float scale = std::min(availW / std::max(1.f, bounds.size.x), availH / std::max(1.f, bounds.size.y));
		math::Vec offset = math::Vec(r.pos.x + pad, r.pos.y + pad)
			.plus(math::Vec(availW - bounds.size.x * scale, availH - bounds.size.y * scale) * 0.5f)
			.minus(bounds.pos.mult(scale));
		auto toMini = [&](math::Vec v) { return v.mult(scale).plus(offset); };

		// Internal cables
		if (APP && APP->scene && APP->scene->rack) {
			for (CableWidget* cw : APP->scene->rack->getCompleteCables()) {
				if (!cw || !cw->cable || !cw->cable->inputModule || !cw->cable->outputModule)
					continue;
				int64_t inId = cw->cable->inputModule->id;
				int64_t outId = cw->cable->outputModule->id;
				if (!rectById.count(inId) || !rectById.count(outId))
					continue;
				math::Vec a = toMini(rectById[outId].getCenter());
				math::Vec b = toMini(rectById[inId].getCenter());
				nvgBeginPath(vg);
				nvgMoveTo(vg, VEC_ARGS(a));
				nvgLineTo(vg, VEC_ARGS(b));
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, color::alpha(cw->color, 0.55f));
				nvgStroke(vg);
			}
		}

		// Nodes
		for (auto& pair : rectById) {
			math::Rect mr(
				toMini(pair.second.pos),
				math::Vec(std::max(3.f, pair.second.size.x * scale), std::max(3.f, pair.second.size.y * scale)));
			nvgBeginPath(vg);
			nvgRoundedRect(vg, RECT_ARGS(mr), 1.5f);
			nvgFillColor(vg, color::alpha(sp.color, 0.55f));
			nvgFill(vg);
		}
	}

	void draw(const DrawArgs& args) override {
		const NodalPalette p = nodalPalette();
		NVGcontext* vg = args.vg;
		float cw = canvasWidth();

		// Canvas background
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, cw, box.size.y);
		nvgFillColor(vg, p.canvas);
		nvgFill(vg);

		nvgSave(vg);
		nvgScissor(vg, 0.f, 0.f, cw, box.size.y);
		nvgTranslate(vg, pan.x, pan.y);
		nvgScale(vg, zoom, zoom);

		// Grid
		math::Vec topLeft = screenToWorld(math::Vec(0.f, 0.f));
		math::Vec bottomRight = screenToWorld(math::Vec(cw, box.size.y));
		if (showGrid) {
			float gridStep = kUnit;
			nvgBeginPath(vg);
			for (float x = std::floor(topLeft.x / gridStep) * gridStep; x <= bottomRight.x; x += gridStep) {
				nvgMoveTo(vg, x, topLeft.y);
				nvgLineTo(vg, x, bottomRight.y);
			}
			for (float y = std::floor(topLeft.y / gridStep) * gridStep; y <= bottomRight.y; y += gridStep) {
				nvgMoveTo(vg, topLeft.x, y);
				nvgLineTo(vg, bottomRight.x, y);
			}
			nvgStrokeWidth(vg, 1.f / zoom);
			nvgStrokeColor(vg, p.grid);
			nvgStroke(vg);
		}

		subpatch::Manager& sm = subpatch::get();
		RackWidget* rack = APP->scene->rack;

		// Subpatch frames and collapsed cards (background pass)
		for (const NodalSubpatch& sp : subpatchNodes) {
			bool selected = sm.selectedSubpatches.count(sp.id) > 0;
			NVGcolor c = sp.color;
			nvgSave(vg);
			nvgGlobalAlpha(vg, sp.dimmed ? 0.35f : 1.f);
			if (sp.collapsed) {
				math::Rect r = sp.rect;
				nvgBeginPath(vg);
				nvgRoundedRect(vg, RECT_ARGS(r), 4.f);
				nvgFillColor(vg, p.node);
				nvgFill(vg);
				nvgStrokeWidth(vg, selected ? 2.2f : 1.2f);
				nvgStrokeColor(vg, selected ? p.accent : color::alpha(c, 0.85f));
				nvgStroke(vg);
				// Header
				nvgBeginPath(vg);
				nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, kHeaderH, 4.f);
				nvgFillColor(vg, color::alpha(c, 0.20f));
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgRect(vg, r.pos.x, r.pos.y + kHeaderH - 8.f, r.size.x, 8.f);
				nvgFillColor(vg, color::alpha(c, 0.20f));
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgMoveTo(vg, r.pos.x, r.pos.y + kHeaderH + 0.5f);
				nvgLineTo(vg, r.pos.x + r.size.x, r.pos.y + kHeaderH + 0.5f);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, p.separator);
				nvgStroke(vg);
				// Color dot
				nvgBeginPath(vg);
				nvgCircle(vg, r.pos.x + 15.f, r.pos.y + kHeaderH * 0.5f, 4.5f);
				nvgFillColor(vg, c);
				nvgFill(vg);
				ui::drawIcon(vg, "folder-open", math::Vec(r.pos.x + 25.f, r.pos.y + 8.f), 14.f, color::alpha(p.text, 0.85f));
				nodalDrawText(vg, sp.displayName, r.pos.x + 45.f, r.pos.y + kHeaderH * 0.5f, 11.5f, FONT_SEMIBOLD, p.text);
				ui::drawIcon(vg, "chevron-right", math::Vec(sp.collapseRect.pos.x + 3.f, sp.collapseRect.pos.y + 3.f), 14.f, p.muted);
				drawMiniMap(vg, sp, p);
			}
			else {
				math::Rect r = sp.rect;
				nvgBeginPath(vg);
				nvgRoundedRect(vg, RECT_ARGS(r), 5.f);
				nvgFillColor(vg, color::alpha(c, selected ? 0.10f : 0.055f));
				nvgFill(vg);
				nvgStrokeWidth(vg, selected ? 2.2f : 1.4f);
				nvgStrokeColor(vg, color::alpha(c, selected ? 0.95f : 0.65f));
				nvgStroke(vg);
				// Header bar
				nvgBeginPath(vg);
				nvgRoundedRect(vg, sp.header.pos.x, sp.header.pos.y, sp.header.size.x, kHeaderH + 8.f, 4.f);
				nvgFillColor(vg, color::alpha(c, selected ? 0.28f : 0.18f));
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgRect(vg, sp.header.pos.x, sp.header.pos.y + kHeaderH - 8.f, sp.header.size.x, 8.f);
				nvgFillColor(vg, color::alpha(c, selected ? 0.28f : 0.18f));
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgCircle(vg, sp.header.pos.x + 15.f, sp.header.pos.y + kHeaderH * 0.5f, 4.5f);
				nvgFillColor(vg, c);
				nvgFill(vg);
				ui::drawIcon(vg, "folder-open", math::Vec(sp.header.pos.x + 25.f, sp.header.pos.y + 8.f), 14.f, color::alpha(p.text, 0.85f));
				nodalDrawText(vg, sp.displayName, sp.header.pos.x + 45.f, sp.header.pos.y + kHeaderH * 0.5f, 11.5f, FONT_SEMIBOLD, p.text);
				ui::drawIcon(vg, "chevron-down", math::Vec(sp.collapseRect.pos.x + 3.f, sp.collapseRect.pos.y + 3.f), 14.f, p.muted);
			}
			nvgRestore(vg);
		}

		// Complete cables
		for (CableWidget* cw : rack->getCompleteCables()) {
			if (!cw || !cw->isComplete())
				continue;
			math::Vec a, b;
			if (!cableEndpointPos(cw, cw->outputPort, &a) || !cableEndpointPos(cw, cw->inputPort, &b))
				continue;
			float opacity = settings::cableOpacity;
			float thickness = 4.5f;
			if (cw->cable && cw->cable->outputModule && cw->cable->outputId >= 0) {
				engine::Output* output = &cw->cable->outputModule->outputs[cw->cable->outputId];
				if (output->isPolyphonic())
					thickness = 6.5f;
				if (output->getChannels() == 0)
					opacity *= 0.5f;
			}
			int64_t focus = currentFocus();
			if (focus != 0 && cw->cable && cw->cable->outputModule && cw->cable->inputModule) {
				bool outIn = subpatch::isModuleInSubtree(sm, cw->cable->outputModule->id, focus);
				bool inIn = subpatch::isModuleInSubtree(sm, cw->cable->inputModule->id, focus);
				if (!outIn && !inIn)
					opacity *= 0.35f;
			}
			drawCable(vg, a, b, cw->color, thickness, opacity);
		}

		// Incomplete / dragged cable
		if (cableWidget && cableDragStarted) {
			PortWidget* attached = cableWidget->getPort(engine::Port::INPUT) ? cableWidget->getPort(engine::Port::INPUT) : cableWidget->getPort(engine::Port::OUTPUT);
			if (attached) {
				math::Vec a = cableStartOverrideValid ? cableStartOverrideWorld : portPosition(attached);
				math::Vec b;
				if (cableHoverPort) {
					if (cableHoverIsPreview)
						b = mouseWorld;
					else if (cableHoverVirtualValid)
						b = cableHoverVirtualPos;
					else
						b = portPosition(cableHoverPort);
				}
				else {
					b = mouseWorld;
				}
				if (attached->type == engine::Port::INPUT)
					drawCable(vg, b, a, cableWidget->color, 4.5f, 1.f);
				else
					drawCable(vg, a, b, cableWidget->color, 4.5f, 1.f);
			}
		}

		// Module nodes
		for (const NodalNode& node : nodes) {
			ModuleWidget* mw = node.mw;
			bool selected = rack->isSelected(mw);
			bool bypassed = mw->module && mw->module->isBypassed();
			math::Rect r = node.rect;
			nvgSave(vg);
			nvgGlobalAlpha(vg, isModuleEditable(mw) ? 1.f : 0.35f);

			// Card
			nvgBeginPath(vg);
			nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 4.f);
			nvgFillColor(vg, p.node);
			nvgFill(vg);
			nvgStrokeWidth(vg, selected ? 2.f : 1.f);
			nvgStrokeColor(vg, selected ? p.accent : p.nodeBorder);
			nvgStroke(vg);

			// Header
			nvgBeginPath(vg);
			nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, kHeaderH, 4.f);
			nvgFillColor(vg, p.nodeHeader);
			nvgFill(vg);
			nvgBeginPath(vg);
			nvgRect(vg, r.pos.x, r.pos.y + kHeaderH - 8.f, r.size.x, 8.f);
			nvgFillColor(vg, p.nodeHeader);
			nvgFill(vg);
			nvgBeginPath(vg);
			nvgMoveTo(vg, r.pos.x, r.pos.y + kHeaderH + 0.5f);
			nvgLineTo(vg, r.pos.x + r.size.x, r.pos.y + kHeaderH + 0.5f);
			nvgStrokeWidth(vg, 1.f);
			nvgStrokeColor(vg, p.separator);
			nvgStroke(vg);

			float headerAlpha = bypassed ? 0.45f : 1.f;
			if (mw->model) {
				nodalDrawText(vg, node.displayName, r.pos.x + 8.f, r.pos.y + 12.f, 11.5f, FONT_SEMIBOLD, color::alpha(p.text, headerAlpha));
				nodalDrawText(vg, node.displayBrand, r.pos.x + 8.f, r.pos.y + 23.f, 9.f, FONT_REGULAR, color::alpha(p.muted, headerAlpha));
			}

			// Mini-view
			math::Rect mini = node.miniRect;
			if (showMiniViews && mini.size.x > 4.f && mini.size.y > 4.f) {
				nvgBeginPath(vg);
				nvgRoundedRect(vg, mini.pos.x, mini.pos.y, mini.size.x, mini.size.y, 3.f);
				nvgFillColor(vg, p.miniBg);
				nvgFill(vg);
				nvgSave(vg);
				nvgIntersectScissor(vg, mini.pos.x, mini.pos.y, mini.size.x, mini.size.y);
				if (node.hasExt && node.ext.drawMiniView && mw->module) {
					nvgSave(vg);
					nvgTranslate(vg, mini.pos.x, mini.pos.y);
					node.ext.drawMiniView(vg, mini.size.x, mini.size.y, mw->module, node.ext.userData);
					nvgRestore(vg);
				}
				else {
					drawGenericMiniView(vg, node, p);
				}
				nvgRestore(vg);
			}

			// Ports
			for (const NodalNode::Port& port : node.ports) {
				NVGcolor labelColor = color::alpha(p.text, bypassed ? 0.45f : 0.85f);
				bool hovered = cableHoverPort && cableHoverPort == port.pw;
				if (port.isInput) {
					nodalDrawText(vg, port.label, r.pos.x + 20.f, port.pos.y, 10.f, FONT_REGULAR, labelColor);
				}
				else {
					nodalDrawText(vg, port.label, r.pos.x + r.size.x - 20.f, port.pos.y, 10.f, FONT_REGULAR, labelColor, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				}
				nvgBeginPath(vg);
				nvgCircle(vg, port.pos.x, port.pos.y, hovered ? 5.5f : 4.5f);
				nvgFillColor(vg, port.isInput ? p.controlBg : p.accent);
				nvgFill(vg);
				nvgStrokeWidth(vg, hovered ? 2.f : 1.2f);
				nvgStrokeColor(vg, hovered ? p.text : (port.isInput ? p.muted : p.accent));
				nvgStroke(vg);
			}

			if (bypassed) {
				std::string bypassText = string::translate("RackWidget.bypass");
				nodalDrawText(vg, bypassText, r.pos.x + r.size.x - 8.f, r.pos.y + 23.f, 8.5f, FONT_SEMIBOLD, p.bypass, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
			}
			nvgRestore(vg);
		}

		// Internal virtual-port to physical-port cables (always visible)
		for (const NodalSubpatch& sp : subpatchNodes) {
			if (sp.collapsed)
				continue;
			nvgSave(vg);
			nvgGlobalAlpha(vg, sp.dimmed ? 0.35f : 1.f);
			for (const NodalSubpatchPort& port : sp.ports) {
				bool hovered = (port.vpId == hoveredVirtualPort);
				if (!hovered && cableHoverVirtualValid && cableHoverPort) {
					for (PortWidget* pw : port.pws) {
						if (pw == cableHoverPort) {
							hovered = true;
							break;
						}
					}
				}
				for (const math::Vec& targetPos : port.visibleTargetPositions)
					drawCable(vg, port.pos, targetPos, sp.color, hovered ? 5.5f : 4.4f, hovered ? 1.f : 0.9f);
			}
			nvgRestore(vg);
		}

		// Virtual ports pass (on top of cables and nodes)
		for (const NodalSubpatch& sp : subpatchNodes) {
			bool selected = sm.selectedSubpatches.count(sp.id) > 0;
			NVGcolor c = sp.color;
			nvgSave(vg);
			nvgGlobalAlpha(vg, sp.dimmed ? 0.35f : 1.f);
			for (const NodalSubpatchPort& port : sp.ports) {
				bool hovered = (port.vpId == hoveredVirtualPort);
				if (!hovered && cableHoverVirtualValid && cableHoverPort) {
					for (PortWidget* pw : port.pws) {
						if (pw == cableHoverPort) {
							hovered = true;
							break;
						}
					}
				}
				bool hasVisibleTarget = !sp.collapsed && port.hasVisibleTarget;
				if (hasVisibleTarget) {
					for (const math::Vec& targetPos : port.visibleTargetPositions)
						drawPlugCap(vg, targetPos, c, hovered ? 6.2f : 5.2f);
				}
				// Label background
				const std::string& label = port.label;
				float tw = port.labelWidth;
				float lx = port.isInput ? port.pos.x + 11.f : port.pos.x - 11.f;
				float bx = port.isInput ? lx - 3.f : lx - tw - 3.f;
				nvgBeginPath(vg);
				nvgRoundedRect(vg, bx, port.pos.y - 8.f, tw + 6.f, 16.f, 3.f);
				nvgFillColor(vg, color::alpha(sp.collapsed ? p.node : p.canvas, 0.80f));
				nvgFill(vg);
				nodalDrawText(vg, label, lx, port.pos.y, 9.5f, FONT_REGULAR, p.text,
					port.isInput ? (NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE) : (NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE));

				// Jack
				nvgBeginPath(vg);
				nvgCircle(vg, port.pos.x, port.pos.y, hovered ? 7.5f : 6.f);
				nvgFillColor(vg, p.controlBg);
				nvgFill(vg);
				nvgStrokeWidth(vg, hovered ? 2.4f : 2.f);
				nvgStrokeColor(vg, hovered ? p.text : c);
				nvgStroke(vg);
				nvgBeginPath(vg);
				nvgCircle(vg, port.pos.x, port.pos.y, 2.2f);
				nvgFillColor(vg, port.isInput ? p.muted : c);
				nvgFill(vg);
				if (hasVisibleTarget)
					drawPlugCap(vg, port.pos, c, hovered ? 6.2f : 5.2f);
			}
			nvgRestore(vg);
		}

		// Highlight virtual-port link target during drag
		if (cableLinkTargetPort) {
			auto it = portPositions.find(cableLinkTargetPort);
			if (it != portPositions.end()) {
				nvgBeginPath(vg);
				nvgCircle(vg, it->second.x, it->second.y, 11.f);
				nvgStrokeWidth(vg, 2.5f);
				nvgStrokeColor(vg, p.accent);
				nvgStroke(vg);
			}
		}
		else if (cableLinkTargetVp > 0) {
			auto it = virtualPortPositions.find(cableLinkTargetVp);
			if (it != virtualPortPositions.end()) {
				nvgBeginPath(vg);
				nvgCircle(vg, it->second.x, it->second.y, 12.f);
				nvgStrokeWidth(vg, 2.5f);
				nvgStrokeColor(vg, p.accent);
				nvgStroke(vg);
			}
		}

		// Rubber-band selection rectangle (same style as the Eurorack view)
		if (dragMode == DRAG_SELECT) {
			math::Rect selectionBox = math::Rect::fromCorners(selectionStartWorld, selectionEndWorld);
			nvgBeginPath(vg);
			nvgRect(vg, RECT_ARGS(selectionBox));
			nvgFillColor(vg, nvgRGBAf(1.f, 0.f, 0.f, 0.25f));
			nvgFill(vg);
			nvgStrokeWidth(vg, 2.f / std::max(0.25f, zoom));
			nvgStrokeColor(vg, nvgRGBAf(1.f, 0.f, 0.f, 0.5f));
			nvgStroke(vg);
		}

		nvgRestore(vg);

		// Inspector child
		Widget::draw(args);
	}

	void onHover(const HoverEvent& e) override {
		mousePos = e.pos;
		mouseWorld = screenToWorld(e.pos);
		bool overToolbar = toolbar && toolbar->box.contains(e.pos);
		if (e.pos.x < canvasWidth() && !overToolbar) {
			lastCanvasMouseWorld = mouseWorld;
			lastCanvasMouseValid = true;
			int64_t vpId = 0;
			portAtWorld(mouseWorld, NULL, &vpId);
			hoveredVirtualPort = (int) vpId;
			// Hover event consumed by NodalView; child inspector still needs hover when applicable
			e.consume(this);
		}
		else {
			hoveredVirtualPort = 0;
			OpaqueWidget::onHover(e);
		}
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		if (e.pos.x >= canvasWidth() || (toolbar && toolbar->box.contains(e.pos))) {
			OpaqueWidget::onHoverScroll(e);
			return;
		}
		int mods = APP->window->getMods();
		bool doZoom = nav::wheelZooms(nav::getSettings(), (mods & RACK_MOD_CTRL) != 0);
		if (doZoom) {
			float factor = nav::scrollZoomFactor(nav::getSettings(), e.scrollDelta.y);
			math::Vec pivot = zoomPivotAt(e.pos);
			float newZoom = math::clamp(zoom * factor, nav::minZoom(nav::getSettings()), nav::maxZoom(nav::getSettings()));
			math::Vec world = screenToWorld(pivot);
			zoom = newZoom;
			pan = pivot.minus(world.mult(zoom));
		}
		else {
			math::Vec scrollDelta = e.scrollDelta;
#if !defined ARCH_MAC
			if ((mods & RACK_MOD_MASK) & GLFW_MOD_SHIFT)
				scrollDelta = scrollDelta.flip();
#endif
			pan.x += scrollDelta.x;
			pan.y += scrollDelta.y;
		}
		e.consume(this);
	}

	void openRightClickMenu(math::Vec localPos) {
		mousePos = localPos;
		mouseWorld = screenToWorld(localPos);
		RackWidget* rack = APP->scene->rack;
		subpatch::Manager& sm = subpatch::get();
		int64_t vpId = 0;
		bool portIsInput = true;
		std::string portName;
		PortWidget* port = portAtWorld(mouseWorld, NULL, &vpId, &portIsInput, &portName);
		if (port && vpId > 0) {
			ui::Menu* menu = createMenu();
			menu->addChild(createMenuLabel(portName));
			menu->addChild(createMenuItem(string::translate("Subpatch.renamePort"), "", [vpId, portName]() {
				char* s = osdialog_prompt(OSDIALOG_INFO, string::translate("Subpatch.renamePort").c_str(), portName.c_str());
				if (s) {
					subpatch::renameVirtualPortAction(vpId, s);
					std::free(s);
				}
			}));
			menu->addChild(createMenuItem(string::translate("Subpatch.removePort"), "", [vpId]() {
				subpatch::removeVirtualPortAction(vpId);
			}));
			return;
		}
		if (port && port->module) {
			int64_t subId = subpatch::deepestSubpatchForModule(sm, port->module->id);
			if (subId != 0) {
				int64_t moduleId = port->module->id;
				int portId = port->portId;
				bool isInput = portIsInput;
				ui::Menu* menu = createMenu();
				menu->addChild(createMenuLabel(port->getPortInfo() ? port->getPortInfo()->getFullName() : ""));
				appendVirtualPortMenu(menu, subId, moduleId, portId, isInput);
				return;
			}
		}
		if (NodalSubpatch* sp = subpatchHitAtWorld(mouseWorld)) {
			openSubpatchMenu(sp->id);
			return;
		}
		NodalNode::Port* nodePort = NULL;
		NodalNode* node = nodeAtWorld(mouseWorld, &nodePort);
		if (node) {
			if (!rack->isSelected(node->mw)) {
				rack->deselectAll();
				sm.selectedSubpatches.clear();
				rack->select(node->mw, true);
			}
			inspector->setTarget(node->mw);
			ui::Menu* menu = createMenu();
			if (node->mw->model) {
				menu->addChild(createMenuLabel(node->mw->model->name));
				menu->addChild(createMenuLabel(node->mw->model->plugin->brand));
			}
			node->mw->appendContextMenu(menu);
			menu->addChild(new ui::MenuSeparator);
			rack->appendSelectionContextMenu(menu);
		}
		else {
			CableWidget* cw = cableAtWorld(mouseWorld);
			if (cw) {
				ui::Menu* menu = createMenu();
				menu->addChild(createMenuItem(string::translate("RackWidget.delete"), "", [=]() {
					deleteCable(cw);
				}));
			}
			else {
				pendingAddPos = mouseWorld;
				pendingAddValid = true;
				lastCanvasMouseWorld = mouseWorld;
				lastCanvasMouseValid = true;
				APP->scene->browser->show();
			}
		}
	}

	void onButton(const ButtonEvent& e) override {
		if (e.pos.x >= canvasWidth() || (toolbar && toolbar->box.contains(e.pos))) {
			OpaqueWidget::onButton(e);
			return;
		}
		mousePos = e.pos;
		mouseWorld = screenToWorld(e.pos);
		RackWidget* rack = APP->scene->rack;
		subpatch::Manager& sm = subpatch::get();

		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_MIDDLE) {
			if (!nav::getSettings().panMiddleDrag) {
				// Still swallow the middle click so nothing else reacts to it.
			}
			e.consume(this);
			return;
		}
		if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_MIDDLE) {
			e.consume(this);
			return;
		}
		if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_RIGHT && rightPanPending) {
			bool moved = rightPanMoved;
			rightPanPending = false;
			rightPanMoved = false;
			dragMode = DRAG_NONE;
			e.consume(this);
			if (!moved)
				openRightClickMenu(e.pos);
			return;
		}
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
			if (nav::getSettings().panRightDrag) {
				rightPanPending = true;
				rightPanMoved = false;
				panStart = e.pos;
				panOrigin = pan;
				e.consume(this);
				return;
			}
			openRightClickMenu(e.pos);
			e.consume(this);
			return;
		}

		if (e.action == GLFW_PRESS && (e.button == GLFW_MOUSE_BUTTON_4 || e.button == GLFW_MOUSE_BUTTON_5)) {
			if (nav::getSettings().shortcutsRack) {
				float factor = (e.button == GLFW_MOUSE_BUTTON_4) ? std::pow(2.f, -0.5f) : std::pow(2.f, 0.5f);
				zoomAt(zoom * factor, zoomPivotAt(e.pos));
			}
			e.consume(this);
			return;
		}

		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			if (nav::getSettings().shortcutsDesign && APP->scene && APP->scene->isZoomToolHeld()) {
				int dir = (e.mods & GLFW_MOD_ALT) ? -1 : 1;
				zoomAt(nav::steppedZoom(zoom, dir), e.pos);
				pressedPort = NULL;
				pressedNode = NULL;
				pressedSubpatch = 0;
				pressedVirtualPort = 0;
				cableDragStarted = false;
				ignoreNextDrag = true;
				e.consume(this);
				return;
			}
			// Hand tool / Space-drag intercepts before node/port interaction
			bool spacePan = APP->scene && (APP->scene->isHandMode() || (nav::getSettings().panSpaceDrag && APP->scene->isSpaceHeld()));
			if (spacePan) {
				e.consume(this);
				return;
			}
			e.consume(this);
			pressedPort = NULL;
			pressedNode = NULL;
			pressedSubpatch = 0;
			pressedVirtualPort = 0;
			cableDragStarted = false;
			math::Vec portPos;
			int64_t vpId = 0;
			PortWidget* port = portAtWorld(mouseWorld, &portPos, &vpId);
			if (port) {
				pressedPort = port;
				pressedPortPos = e.pos;
				pressedVirtualPort = vpId;
				pressedVirtualPortPos = portPos;
				cableOriginPort = NULL;
				return;
			}
			NodalNode::Port* nodePort = NULL;
			NodalNode* node = nodeAtWorld(mouseWorld, &nodePort);
			if (node) {
				int mods = APP->window->getMods();
				bool shift = (mods & RACK_MOD_MASK) == GLFW_MOD_SHIFT;
				if (shift) {
					rack->select(node->mw, !rack->isSelected(node->mw));
				}
				else if (!rack->isSelected(node->mw)) {
					rack->deselectAll();
					sm.selectedSubpatches.clear();
					rack->select(node->mw, true);
				}
				inspector->setTarget(node->mw);
				pressedNode = node->mw;
				// Double-click detection
				double now = system::getTime();
				if (now - lastNodeClickTime < 0.35 && lastClickedNode == node->mw) {
					focusModuleInRack(node->mw);
					lastNodeClickTime = -INFINITY;
					lastClickedNode = NULL;
					return;
				}
				lastNodeClickTime = now;
				lastClickedNode = node->mw;
				return;
			}
			if (NodalSubpatch* sp = subpatchHitAtWorld(mouseWorld)) {
				if (sp->collapseRect.contains(mouseWorld)) {
					subpatch::setSubpatchCollapsedAction(sp->id, !sp->collapsed);
					return;
				}
				int mods = APP->window->getMods();
				bool shift = (mods & RACK_MOD_MASK) == GLFW_MOD_SHIFT;
				if (shift) {
					subpatch::toggleSubpatchSelection(sm, sp->id);
				}
				else if (!sm.selectedSubpatches.count(sp->id)) {
					rack->deselectAll();
					sm.selectedSubpatches.clear();
					subpatch::selectSubpatch(sm, sp->id, true);
				}
				inspector->setTarget(NULL);
				pressedSubpatch = sp->id;
				double now = system::getTime();
				if (now - lastSubpatchClickTime < 0.35 && lastClickedSubpatch == sp->id) {
					subpatch::navigateTo(sm, sp->id, true);
					subpatchNotifyFocusChanged();
					pendingFitFocus = true;
					ignoreNextDrag = true;
					lastSubpatchClickTime = -INFINITY;
					lastClickedSubpatch = 0;
					pressedSubpatch = 0;
					return;
				}
				lastSubpatchClickTime = now;
				lastClickedSubpatch = sp->id;
				return;
			}
			// Empty canvas
			int mods = APP->window->getMods();
			bool shift = (mods & RACK_MOD_MASK) == GLFW_MOD_SHIFT;
			if (!shift) {
				rack->deselectAll();
				sm.selectedSubpatches.clear();
				inspector->setTarget(NULL);
			}
			return;
		}

		if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			e.consume(this);
		}
	}

	void onDragStart(const DragStartEvent& e) override {
		if (e.button == GLFW_MOUSE_BUTTON_RIGHT && nav::getSettings().panRightDrag) {
			dragMode = DRAG_PAN;
			rightPanPending = true;
			rightPanMoved = false;
			panStart = mousePos;
			panOrigin = pan;
			return;
		}
		if (e.button != GLFW_MOUSE_BUTTON_LEFT && e.button != GLFW_MOUSE_BUTTON_MIDDLE)
			return;
		if (ignoreNextDrag) {
			ignoreNextDrag = false;
			dragMode = DRAG_NONE;
			return;
		}
		if (mousePos.x >= canvasWidth())
			return;
		RackWidget* rack = APP->scene->rack;
		subpatch::Manager& sm = subpatch::get();
		if (dragBeforeSnapshot) {
			json_decref(dragBeforeSnapshot);
			dragBeforeSnapshot = NULL;
		}
		if (e.button == GLFW_MOUSE_BUTTON_MIDDLE) {
			if (!nav::getSettings().panMiddleDrag) {
				dragMode = DRAG_NONE;
				return;
			}
			dragMode = DRAG_PAN;
			rightPanPending = false;
			panStart = mousePos;
			panOrigin = pan;
			return;
		}
		bool spacePan = APP->scene && (APP->scene->isHandMode() || (nav::getSettings().panSpaceDrag && APP->scene->isSpaceHeld()));
		if (spacePan) {
			dragMode = DRAG_PAN;
			rightPanPending = false;
			panStart = mousePos;
			panOrigin = pan;
			return;
		}

		if (pressedPort) {
			// Delay cable creation until mouse actually moves
			dragMode = DRAG_CABLE;
			return;
		}
		if (pressedSubpatch) {
			if (settings::lockModules)
				return;
			dragMode = DRAG_SUBPATCH;
			draggedSubpatch = pressedSubpatch;
			dragStartWorld = mouseWorld;
			subpatchDragMoved = false;
			dragStartSubpatchPos.clear();
			dragStartModulePosById.clear();
			for (int64_t sid : subpatch::subtreeSubpatches(sm, pressedSubpatch))
				dragStartSubpatchPos[sid] = sm.subpatches[sid].nodalPos;
			for (int64_t mid : subpatch::subtreeModules(sm, pressedSubpatch)) {
				ModuleWidget* mw = rack->getModule(mid);
				if (!mw)
					continue;
				math::Vec pos;
				if (!rack->getNodalPos(mw, &pos))
					pos = math::Vec(0.f, 0.f);
				dragStartModulePosById[mid] = pos;
			}
			dragBeforeSnapshot = subpatch::snapshotNodalDrag(sm);
			return;
		}
		if (pressedNode) {
			if (settings::lockModules)
				return;
			dragMode = DRAG_NODES;
			dragStartWorld = mouseWorld;
			dragStartPositions.clear();
			for (ModuleWidget* mw : rack->getSelected()) {
				if (!mw || !mw->module || !visibleModuleIds.count(mw->module->id))
					continue;
				math::Vec pos;
				if (rack->getNodalPos(mw, &pos))
					dragStartPositions[mw] = pos;
			}
			if (dragStartPositions.find(pressedNode) == dragStartPositions.end()) {
				math::Vec pos;
				if (rack->getNodalPos(pressedNode, &pos))
					dragStartPositions[pressedNode] = pos;
			}
			dragBeforeSnapshot = subpatch::snapshotNodalDrag(sm);
			return;
		}
		// Empty canvas: rubber-band selection, like the Eurorack view
		dragMode = DRAG_SELECT;
		selectionStartWorld = mouseWorld;
		selectionEndWorld = mouseWorld;
		rack->deselectAll();
		sm.selectedSubpatches.clear();
	}

	void onDragMove(const DragMoveEvent& e) override {
		mousePos = APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f)));
		mouseWorld = screenToWorld(mousePos);
		subpatch::Manager& sm = subpatch::get();

		if (dragMode == DRAG_PAN) {
			if (rightPanPending) {
				if (!rightPanMoved) {
					if (mousePos.minus(panStart).norm() <= 4.f)
						return;
					rightPanMoved = true;
					panStart = mousePos;
					panOrigin = pan;
					return;
				}
			}
			pan = panOrigin.plus(mousePos.minus(panStart));
			return;
		}
		if (dragMode == DRAG_SELECT) {
			selectionEndWorld = mouseWorld;
			updateSelectionFromWorldRect();
			return;
		}
		if (dragMode == DRAG_SUBPATCH) {
			RackWidget* rack = APP->scene->rack;
			math::Vec delta = mouseWorld.minus(dragStartWorld);
			math::Vec snapped(std::round(delta.x / kUnit) * kUnit, std::round(delta.y / kUnit) * kUnit);
			if (!snapped.isZero())
				subpatchDragMoved = true;
			for (auto& pair : dragStartModulePosById) {
				ModuleWidget* mw = rack->getModule(pair.first);
				if (mw)
					rack->setNodalPos(mw, pair.second.plus(snapped));
			}
			for (auto& pair : dragStartSubpatchPos) {
				auto it = sm.subpatches.find(pair.first);
				if (it != sm.subpatches.end())
					it->second.nodalPos = pair.second.plus(snapped);
			}
			if (subpatchDragMoved) {
				subpatch::touch(sm);
				updateLayout();
			}
			return;
		}
		if (dragMode == DRAG_NODES) {
			RackWidget* rack = APP->scene->rack;
			math::Vec delta = mouseWorld.minus(dragStartWorld);
			for (auto& pair : dragStartPositions) {
				if (!pair.first)
					continue;
				rack->setNodalPos(pair.first, snapToGrid(pair.second.plus(delta)));
			}
			updateLayout();
			return;
		}
		if (dragMode == DRAG_CABLE) {
			if (!cableDragStarted) {
				if (pressedPort && mousePos.minus(pressedPortPos).norm() > 4.f) {
					if (pressedVirtualPort > 0 && subpatch::findVirtualPortById(subpatch::get(), pressedVirtualPort))
						beginVirtualCableDrag(pressedVirtualPort);
					else
						beginCableDrag(pressedPort);
					if (cableDragStarted && pressedVirtualPort > 0 && virtualPortPositions.count(pressedVirtualPort)) {
						cableStartOverrideWorld = virtualPortPositions[pressedVirtualPort];
						cableStartOverrideValid = true;
					}
				}
			}
			if (cableDragStarted) {
				PortWidget* hovered = NULL;
				bool hoveredPreview = false;
				bool hoveredVirtual = false;
				int64_t hoveredVp = 0;
				if (mousePos.x >= canvasWidth()) {
					hovered = inspector->previewPortAtScene(APP->scene->getMousePos(), NULL);
					hoveredPreview = hovered != NULL;
				}
				else {
					hovered = portAtWorld(mouseWorld, NULL, &hoveredVp);
					hoveredVirtual = hoveredVp > 0;
				}
				// Same-direction drag = add target to a virtual port
				cableLinkTargetPort = NULL;
				cableLinkTargetVp = 0;
				subpatch::Manager& sm = subpatch::get();
				engine::Port::Type originType = cableOriginPort ? cableOriginPort->type : cableMissingType;
				if (cableOriginVirtualPort > 0) {
					subpatch::VirtualPort* ovp = subpatch::findVirtualPortById(sm, cableOriginVirtualPort);
					if (hovered && hoveredVp == 0 && hovered->module && ovp && hovered->type == originType
					    && subpatch::isModuleInSubtree(sm, hovered->module->id, ovp->subpatchId)
					    && !subpatch::virtualPortContains(*ovp, hovered->module->id, hovered->portId)) {
						cableLinkTargetPort = hovered;
					}
				}
				else if (hovered && hoveredVp > 0 && cableOriginPort && cableOriginPort->module) {
					subpatch::VirtualPort* vp = subpatch::findVirtualPortById(sm, hoveredVp);
					if (vp && (vp->isInput ? engine::Port::INPUT : engine::Port::OUTPUT) == originType
					    && subpatch::isModuleInSubtree(sm, cableOriginPort->module->id, vp->subpatchId)
					    && !subpatch::virtualPortContains(*vp, cableOriginPort->module->id, cableOriginPort->portId)) {
						cableLinkTargetVp = hoveredVp;
					}
				}
				if (cableLinkTargetPort || cableLinkTargetVp > 0) {
					cableHoverPort = NULL;
					cableHoverIsPreview = false;
					cableHoverVirtualValid = false;
					cableHoverVirtualPort = 0;
					if (cableWidget)
						cableWidget->visible = false;
					return;
				}
				if (cableWidget)
					cableWidget->visible = true;
				if (hovered && hovered->type != cableMissingType) {
					hovered = NULL;
					hoveredPreview = false;
					hoveredVirtual = false;
				}
				cableHoverPort = hovered;
				cableHoverIsPreview = hoveredPreview;
				cableHoverVirtualValid = false;
				cableHoverVirtualPort = (hovered && hoveredVirtual) ? hoveredVp : 0;
				if (hovered && hoveredVirtual) {
					auto it = virtualPortPositions.find(hoveredVp);
					if (it != virtualPortPositions.end()) {
						cableHoverVirtualPos = it->second;
						cableHoverVirtualValid = true;
					}
				}
			}
		}
	}

	void onDragEnd(const DragEndEvent& e) override {
		if (e.button != GLFW_MOUSE_BUTTON_LEFT && e.button != GLFW_MOUSE_BUTTON_MIDDLE && e.button != GLFW_MOUSE_BUTTON_RIGHT)
			return;
		rightPanPending = false;
		rightPanMoved = false;
		subpatch::Manager& sm = subpatch::get();
		if (dragMode == DRAG_SELECT) {
			selectionEndWorld = mouseWorld;
			updateSelectionFromWorldRect();
		}
		else if (dragMode == DRAG_CABLE) {
			if (cableDragStarted)
				finishCableDrag();
			else
				draggingCableReset();
		}
		else if (dragMode == DRAG_SUBPATCH) {
			if (dragBeforeSnapshot) {
				json_t* beforeJ = dragBeforeSnapshot;
				dragBeforeSnapshot = NULL;
				if (subpatchDragMoved)
					subpatch::pushNodalDragAction(string::translate("Subpatch.history.move"), beforeJ);
				else
					json_decref(beforeJ);
			}
			draggedSubpatch = 0;
			subpatchDragMoved = false;
			dragStartSubpatchPos.clear();
			dragStartModulePosById.clear();
		}
		else if (dragMode == DRAG_NODES) {
			RackWidget* rack = APP->scene->rack;
			bool changed = false;
			NodalSubpatch* targetSp = subpatchRectAtWorld(mouseWorld);
			int64_t focus = currentFocus();
			int64_t targetId = targetSp ? targetSp->id : focus;
			std::vector<int64_t> moduleIds;
			for (auto& pair : dragStartPositions) {
				if (!pair.first || !pair.first->module)
					continue;
				moduleIds.push_back(pair.first->module->id);
				if (subpatch::moduleParent(sm, pair.first->module->id) != targetId)
					changed = true;
				math::Vec pos;
				if (rack->getNodalPos(pair.first, &pos) && !pos.equals(pair.second))
					changed = true;
			}
			if (changed && !moduleIds.empty()) {
				bool needsReparent = false;
				for (int64_t mid : moduleIds) {
					if (subpatch::moduleParent(sm, mid) != targetId)
						needsReparent = true;
				}
				if (needsReparent)
					subpatch::moveItemsToSubpatch(sm, moduleIds, {}, targetId);
			}
			if (dragBeforeSnapshot) {
				json_t* beforeJ = dragBeforeSnapshot;
				dragBeforeSnapshot = NULL;
				if (changed)
					subpatch::pushNodalDragAction(string::translate("Subpatch.history.move"), beforeJ);
				else
					json_decref(beforeJ);
			}
		}
		dragMode = DRAG_NONE;
		pressedNode = NULL;
		pressedPort = NULL;
		pressedSubpatch = 0;
		pressedVirtualPort = 0;
	}
};


////////////////////
// Helpers & public API
////////////////////


static NodalView* findNodalView() {
	if (!APP || !APP->scene)
		return NULL;
	for (widget::Widget* child : APP->scene->children) {
		if (NodalView* view = dynamic_cast<NodalView*>(child))
			return view;
	}
	return NULL;
}


widget::Widget* createNodalView() {
	return new NodalView;
}


int getNodalViewMode() {
	NodalView* view = findNodalView();
	return view ? view->viewMode : 0;
}


void setNodalViewMode(int mode) {
	NodalView* view = findNodalView();
	if (!view)
		return;
	int oldMode = view->viewMode;
	view->viewMode = (int) math::clamp(mode, 0, 2);
	if (view->viewMode != 0) {
		view->updateLayout();
		if (oldMode != view->viewMode)
			view->pendingFitFocus = true;
		if (APP && APP->scene && APP->scene->rack) {
			if (!view->inspector->target) {
				const std::set<ModuleWidget*>& selected = APP->scene->rack->getSelected();
				if (!selected.empty())
					view->inspector->setTarget(*selected.begin());
			}
		}
	}
	if (oldMode != view->viewMode && view->viewMode != 1) {
		if (subpatch::get().focus != 0)
			subpatchNotifyFocusChanged();
	}
}


bool isNodalViewActive() {
	return getNodalViewMode() == 1;
}


void setNodalViewActive(bool active) {
	setNodalViewMode(active ? 1 : 0);
}


void toggleNodalView() {
	setNodalViewMode(getNodalViewMode() == 0 ? 1 : 0);
}


void nodalViewZoomFit() {
	NodalView* view = findNodalView();
	if (!view || view->viewMode == 0)
		return;
	view->fitToContent();
}


void nodalViewFitSelection() {
	NodalView* view = findNodalView();
	if (!view || view->viewMode == 0)
		return;
	view->fitToSelection();
}


void nodalViewPanBy(math::Vec viewDelta) {
	NodalView* view = findNodalView();
	if (!view || view->viewMode == 0)
		return;
	view->panByViewDelta(viewDelta);
}


void nodalViewZoomStep(int direction) {
	NodalView* view = findNodalView();
	if (!view || view->viewMode == 0)
		return;
	view->zoomStepDirection(direction);
}


void nodalViewResetZoom() {
	NodalView* view = findNodalView();
	if (!view || view->viewMode == 0)
		return;
	view->resetZoom();
}


void nodalViewPrepareAdd() {
	NodalView* view = findNodalView();
	if (!view || view->viewMode == 0)
		return;
	view->updateLayout();
	if (view->lastCanvasMouseValid) {
		view->pendingAddPos = view->lastCanvasMouseWorld;
	}
	else {
		float cw = view->canvasWidth();
		view->pendingAddPos = view->screenToWorld(math::Vec(cw * 0.5f, view->box.size.y * 0.5f));
	}
	view->pendingAddValid = true;
}


void focusModuleInRack(ModuleWidget* mw) {
	if (!APP || !APP->scene || !APP->scene->rack || !mw)
		return;
	setNodalViewMode(0);
	RackWidget* rack = APP->scene->rack;
	rack->deselectAll();
	rack->select(mw, true);
	RackScrollWidget* rs = APP->scene->rackScroll;
	if (rs) {
		float zoom = rs->getZoom();
		if (zoom < 0.75f) {
			rs->setZoom(1.f);
			zoom = 1.f;
		}
		math::Vec center = mw->box.getCenter();
		rs->offset = center.mult(zoom).minus(rs->box.size.div(2.f));
	}
}


} // namespace app
} // namespace rack


namespace rack {
namespace internal_hooks {


void releaseNodalViewRenderCaches(NVGcontext* vg) {
	app::clearNodalFontCache(vg);
}


} // namespace internal_hooks
} // namespace rack
