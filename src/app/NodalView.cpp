#include <app/NodalView.hpp>
#include <app/NodalExtension.hpp>
#include <app/Scene.hpp>
#include <app/RackScrollWidget.hpp>
#include <app/RackWidget.hpp>
#include <app/ModuleWidget.hpp>
#include <app/PortWidget.hpp>
#include <app/CableWidget.hpp>
#include <app/Browser.hpp>
#include <widget/OpaqueWidget.hpp>
#include <widget/ZoomWidget.hpp>
#include <ui/Icon.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuSeparator.hpp>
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
#include <set>
#include <string>
#include <vector>


namespace rack {
namespace app {


////////////////////
// Extension registry (ABI-safe)
////////////////////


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
	extensionRegistry()[extensionKey(pluginSlug, modelSlug)] = copy;
	return true;
}

static const NodalExtension* getExtensionForModel(plugin::Model* model) {
	if (!model || !model->plugin)
		return NULL;
	auto it = extensionRegistry().find(extensionKey(model->plugin->slug, model->slug));
	if (it == extensionRegistry().end())
		return NULL;
	return &it->second;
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
	NodalPalette p;
	p.accent = nvgRGB(0x4f, 0x8c, 0xff);
	p.bypass = nvgRGB(0xff, 0x6b, 0x6b);
	if (settings::uiTheme == "light") {
		p.canvas = nvgRGB(0xee, 0xf0, 0xf3);
		p.grid = nvgRGBAf(0.f, 0.f, 0.f, 0.05f);
		p.node = nvgRGB(0xff, 0xff, 0xff);
		p.nodeBorder = nvgRGBAf(0.f, 0.f, 0.f, 0.16f);
		p.nodeHeader = nvgRGB(0xf7, 0xf8, 0xfa);
		p.miniBg = nvgRGB(0xf0, 0xf2, 0xf5);
		p.text = nvgRGB(0x1b, 0x1e, 0x24);
		p.muted = nvgRGB(0x6b, 0x72, 0x80);
		p.accentSoft = nvgRGBAf(0x4f / 255.f, 0x8c / 255.f, 1.f, 0.14f);
		p.inspector = nvgRGB(0xff, 0xff, 0xff);
		p.inspectorBorder = nvgRGBAf(0.f, 0.f, 0.f, 0.10f);
		p.separator = nvgRGBAf(0.f, 0.f, 0.f, 0.08f);
		p.controlBg = nvgRGB(0xf1, 0xf3, 0xf6);
		p.controlBorder = nvgRGBAf(0.f, 0.f, 0.f, 0.14f);
		p.controlHover = nvgRGB(0xe7, 0xea, 0xef);
	}
	else if (settings::uiTheme == "hcdark") {
		p.canvas = nvgRGB(0x00, 0x00, 0x00);
		p.grid = nvgRGBAf(1.f, 1.f, 1.f, 0.07f);
		p.node = nvgRGB(0x11, 0x11, 0x11);
		p.nodeBorder = nvgRGBAf(1.f, 1.f, 1.f, 0.30f);
		p.nodeHeader = nvgRGB(0x1a, 0x1a, 0x1a);
		p.miniBg = nvgRGB(0x08, 0x08, 0x08);
		p.text = nvgRGB(0xff, 0xff, 0xff);
		p.muted = nvgRGB(0xbb, 0xbb, 0xbb);
		p.accentSoft = nvgRGBAf(0x4f / 255.f, 0x8c / 255.f, 1.f, 0.30f);
		p.inspector = nvgRGB(0x0d, 0x0d, 0x0d);
		p.inspectorBorder = nvgRGBAf(1.f, 1.f, 1.f, 0.25f);
		p.separator = nvgRGBAf(1.f, 1.f, 1.f, 0.18f);
		p.controlBg = nvgRGB(0x1a, 0x1a, 0x1a);
		p.controlBorder = nvgRGBAf(1.f, 1.f, 1.f, 0.35f);
		p.controlHover = nvgRGB(0x26, 0x26, 0x26);
	}
	else {
		p.canvas = nvgRGB(0x15, 0x17, 0x1b);
		p.grid = nvgRGBAf(1.f, 1.f, 1.f, 0.045f);
		p.node = nvgRGB(0x1e, 0x22, 0x29);
		p.nodeBorder = nvgRGBAf(1.f, 1.f, 1.f, 0.10f);
		p.nodeHeader = nvgRGB(0x24, 0x29, 0x32);
		p.miniBg = nvgRGB(0x16, 0x19, 0x1f);
		p.text = nvgRGB(0xe8, 0xea, 0xed);
		p.muted = nvgRGB(0x8b, 0x92, 0x9e);
		p.accentSoft = nvgRGBAf(0x4f / 255.f, 0x8c / 255.f, 1.f, 0.16f);
		p.inspector = nvgRGB(0x1b, 0x1e, 0x24);
		p.inspectorBorder = nvgRGBAf(1.f, 1.f, 1.f, 0.09f);
		p.separator = nvgRGBAf(1.f, 1.f, 1.f, 0.07f);
		p.controlBg = nvgRGB(0x24, 0x28, 0x30);
		p.controlBorder = nvgRGBAf(1.f, 1.f, 1.f, 0.10f);
		p.controlHover = nvgRGB(0x2e, 0x33, 0x3c);
	}
	return p;
}


enum FontWeight {
	FONT_REGULAR = 0,
	FONT_MEDIUM = 1,
	FONT_SEMIBOLD = 2,
};

static NVGcontext* gNodalFontVg = NULL;
static int gNodalFontRegular = -1;
static int gNodalFontMedium = -1;
static int gNodalFontSemiBold = -1;

static void ensureNodalFonts(NVGcontext* vg) {
	if (!vg || !APP || !APP->window)
		return;
	if (vg == gNodalFontVg && gNodalFontMedium >= 0)
		return;
	gNodalFontVg = vg;
	std::shared_ptr<window::Font> regular = APP->window->loadFont(asset::system("res/fonts/Inter-Regular.ttf"));
	std::shared_ptr<window::Font> medium = APP->window->loadFont(asset::system("res/fonts/Inter-Medium.ttf"));
	std::shared_ptr<window::Font> semiBold = APP->window->loadFont(asset::system("res/fonts/Inter-SemiBold.ttf"));
	gNodalFontRegular = regular ? regular->handle : -1;
	gNodalFontMedium = medium ? medium->handle : -1;
	gNodalFontSemiBold = semiBold ? semiBold->handle : -1;
	if (gNodalFontRegular < 0)
		gNodalFontRegular = gNodalFontMedium;
	if (gNodalFontMedium < 0)
		gNodalFontMedium = gNodalFontRegular;
	if (gNodalFontSemiBold < 0)
		gNodalFontSemiBold = gNodalFontMedium;
}

static int nodalFontHandle(int weight) {
	if (weight == FONT_SEMIBOLD)
		return gNodalFontSemiBold;
	if (weight == FONT_MEDIUM)
		return gNodalFontMedium;
	return gNodalFontRegular;
}

static void nodalDrawText(NVGcontext* vg, const std::string& text, float x, float y, float size, int weight, NVGcolor color,
                          int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE) {
	if (text.empty())
		return;
	ensureNodalFonts(vg);
	int font = nodalFontHandle(weight);
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, text.c_str(), NULL);
}

static float nodalMeasureText(NVGcontext* vg, const std::string& text, float size, int weight) {
	if (text.empty())
		return 0.f;
	ensureNodalFonts(vg);
	int font = nodalFontHandle(weight);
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

	int tab = 0; // 0 = parameters, 1 = live preview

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
		bool isInput = true;
	};
	std::vector<Row> rows;
	math::Rect contentRect;
	math::Rect bypassRect;
	math::Rect tabParamRect;
	math::Rect tabPreviewRect;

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
		target = mw;
		scroll = 0.f;
		draggingParam = false;
		updateCustomWidget();
	}

	void updateCustomWidget() {
		clearCustomWidget();
		if (!target || !target->module)
			return;
		const NodalExtension* ext = getExtensionForModel(target->model);
		if (ext && ext->createInspector) {
			customWidget = ext->createInspector(target, ext->userData);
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
		rows.clear();
		bypassRect = math::Rect(box.size.x - 48.f, 48.f, 34.f, 22.f);
		tabParamRect = math::Rect(0.f, 92.f, box.size.x * 0.5f, 32.f);
		tabPreviewRect = math::Rect(box.size.x * 0.5f, 92.f, box.size.x * 0.5f, 32.f);
		contentRect = math::Rect(0.f, contentTop(), box.size.x, std::max(0.f, box.size.y - contentTop() - 26.f));
		if (!target || !target->module || tab != 0)
			return;
		if (customWidget)
			return;

		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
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
		nvgRoundedRect(vg, bypassRect.pos.x, bypassRect.pos.y, bypassRect.size.x, bypassRect.size.y, 6.f);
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
		const std::string tabLabels[2] = {string::translate("Nodal.parameters"), string::translate("Nodal.preview")};
		const math::Rect tabRects[2] = {tabParamRect, tabPreviewRect};
		for (int i = 0; i < 2; i++) {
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
			for (const Row& r : rows) {
				float y = baseY + r.rect.pos.y;
				if (y + r.rect.size.y < contentRect.pos.y || y > contentRect.pos.y + contentRect.size.y)
					continue;
				if (r.type == Row::SECTION) {
					nodalDrawText(vg, r.text, 14.f, y + 15.f, 10.5f, FONT_SEMIBOLD, p.muted);
				}
				else if (r.type == Row::PARAM && r.pq) {
					std::string label = nodalEllipsize(vg, r.text, 12.f, FONT_MEDIUM, box.size.x - 130.f);
					nodalDrawText(vg, label, 14.f, y + 13.f, 12.f, FONT_MEDIUM, p.text);
					std::string value = nodalEllipsize(vg, r.value, 11.f, FONT_REGULAR, 110.f);
					nodalDrawText(vg, value, box.size.x - 14.f, y + 13.f, 11.f, FONT_REGULAR, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);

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
		else {
			nodalDrawText(vg, nodalEllipsize(vg, string::translate("Nodal.previewHint"), 10.5f, FONT_REGULAR, box.size.x - 28.f),
				14.f, box.size.y - 16.f, 10.5f, FONT_REGULAR, p.muted);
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
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		if (tab != 0 || customWidget || !target)
			return;
		scroll = math::clamp(scroll - e.scrollDelta.y * 28.f, 0.f, maxScroll);
		e.consume(this);
	}
};


////////////////////
// Nodal view
////////////////////


struct NodalNode {
	ModuleWidget* mw = NULL;
	const NodalExtension* ext = NULL;
	math::Rect rect;
	math::Rect miniRect;
	float portColW = 70.f;

	struct Port {
		PortWidget* pw = NULL;
		math::Vec pos;
		bool isInput = true;
		std::string name;
	};
	std::vector<Port> ports;
	int widthUnits = 2;
	int heightUnits = 2;
};


struct NodalView : widget::OpaqueWidget {
	int viewMode = 0; // 0 = Eurorack, 1 = Nodal, 2 = Split
	float zoom = 1.f;
	math::Vec pan = math::Vec(40.f, 40.f);
	InspectorPanel* inspector = NULL;

	// Cached layout
	std::vector<NodalNode> nodes;
	std::map<PortWidget*, math::Vec> portPositions;
	std::map<ModuleWidget*, NodalNode*> nodeByModule;
	bool layoutValid = false;

	// Interaction state
	enum DragMode {
		DRAG_NONE,
		DRAG_PAN,
		DRAG_NODES,
		DRAG_CABLE,
	};
	DragMode dragMode = DRAG_NONE;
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
		bool tried = false;
	};
	std::map<plugin::Model*, ThumbTexture> thumbnails;
	NVGcontext* thumbVg = NULL;
	math::Vec panStart;
	math::Vec panOrigin;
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
	}

	~NodalView() {
		cancelCableDrag();
		clearThumbnails();
	}

	void clearThumbnails() {
		if (APP && APP->window && APP->window->vg) {
			for (auto& pair : thumbnails) {
				if (pair.second.handle >= 0)
					nvgDeleteImage(APP->window->vg, pair.second.handle);
			}
		}
		thumbnails.clear();
		thumbVg = NULL;
	}

	void onContextDestroy(const widget::Widget::ContextDestroyEvent& e) override {
		thumbnails.clear();
		thumbVg = NULL;
		OpaqueWidget::onContextDestroy(e);
	}

	ThumbTexture* getThumbnail(plugin::Model* model) {
		if (!model || !APP || !APP->window || !APP->window->vg)
			return NULL;
		NVGcontext* vg = APP->window->vg;
		if (thumbVg != vg) {
			thumbnails.clear();
			thumbVg = vg;
		}
		auto it = thumbnails.find(model);
		if (it != thumbnails.end())
			return it->second.handle >= 0 ? &it->second : NULL;
		ThumbTexture& t = thumbnails[model];
		t.tried = true;
		int w = 0, h = 0;
		std::vector<uint8_t> pixels;
		if (!getModulePreviewPixels(model, &w, &h, &pixels) || w <= 0 || h <= 0)
			return NULL;
		int handle = nvgCreateImageRGBA(vg, w, h, NVG_IMAGE_PREMULTIPLIED, pixels.data());
		if (handle > 0) {
			t.handle = handle;
			t.width = w;
			t.height = h;
		}
		return t.handle >= 0 ? &t : NULL;
	}

	float canvasWidth() const {
		return std::max(0.f, box.size.x - kInspectorWidth);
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
		for (auto it = nodes.rbegin(); it != nodes.rend(); ++it) {
			NodalNode& node = *it;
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
		portPositions.clear();
		nodeByModule.clear();
		if (!APP || !APP->scene || !APP->scene->rack)
			return;
		RackWidget* rack = APP->scene->rack;
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		std::vector<ModuleWidget*> modules = rack->getModules();

		// First compute sizes to auto-place missing modules
		std::map<ModuleWidget*, math::Vec> sizes;
		std::map<ModuleWidget*, const NodalExtension*> exts;
		for (ModuleWidget* mw : modules) {
			if (!mw || !mw->module)
				continue;
			const NodalExtension* ext = getExtensionForModel(mw->model);
			exts[mw] = ext;
			int wu = autoWidthUnits(vg, mw, ext);
			int hu = autoHeightUnits(mw, ext);
			sizes[mw] = math::Vec(wu * kUnit, hu * kUnit);
		}
		autoLayoutMissing(modules, sizes);

		for (ModuleWidget* mw : modules) {
			if (!mw || !mw->module)
				continue;
			NodalNode node;
			node.mw = mw;
			node.ext = exts[mw];
			node.widthUnits = autoWidthUnits(vg, mw, node.ext);
			node.heightUnits = autoHeightUnits(mw, node.ext);
			math::Vec pos;
			if (!rack->getNodalPos(mw, &pos))
				pos = math::Vec(0.f, 0.f);
			math::Vec snappedPos = snapToGrid(pos);
			if (!snappedPos.equals(pos)) {
				rack->setNodalPos(mw, snappedPos);
				pos = snappedPos;
			}
			node.rect = math::Rect(pos, math::Vec(node.widthUnits * kUnit, node.heightUnits * kUnit));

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
				node.ports.push_back(port);
				portPositions[pw] = port.pos;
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
				node.ports.push_back(port);
				portPositions[pw] = port.pos;
				row++;
			}

			node.miniRect = math::Rect(
				node.rect.pos.x + node.portColW + 4.f,
				node.rect.pos.y + kHeaderH + 6.f,
				std::max(0.f, node.rect.size.x - 2.f * node.portColW - 8.f),
				std::max(0.f, node.rect.size.y - kHeaderH - 12.f));

			nodes.push_back(node);
		}
		for (NodalNode& node : nodes)
			nodeByModule[node.mw] = &node;
	}

	math::Vec portPosition(PortWidget* pw) {
		auto it = portPositions.find(pw);
		if (it != portPositions.end())
			return it->second;
		return mouseWorld;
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
		cableStartOverrideValid = false;
		cableHoverIsPreview = false;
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

	void beginCableDrag(PortWidget* port) {
		RackWidget* rack = APP->scene->rack;
		cableHistory = new history::ComplexAction;
		cableHistory->name = string::translate("PortWidget.history.moveCable");

		int mods = APP->window->getMods();
		bool forceNew = (mods & RACK_MOD_MASK) == RACK_MOD_CTRL;
		CableWidget* existing = forceNew ? NULL : rack->getTopCable(port);

		cableMissingType = (port->type == engine::Port::INPUT) ? engine::Port::OUTPUT : engine::Port::INPUT;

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
		cableOriginPort = port;
		cableDragStarted = true;
		cableHoverPort = NULL;
	}

	void finishCableDrag() {
		if (!cableDragStarted) {
			draggingCableReset();
			return;
		}
		RackWidget* rack = APP->scene->rack;
		bool attached = false;
		if (cableWidget && cableHoverPort && cableWidget->getPort(cableMissingType) == NULL) {
			PortWidget* outputPort = (cableMissingType == engine::Port::OUTPUT) ? cableHoverPort : cableWidget->getPort(engine::Port::OUTPUT);
			PortWidget* inputPort = (cableMissingType == engine::Port::INPUT) ? cableHoverPort : cableWidget->getPort(engine::Port::INPUT);
			if (outputPort && inputPort && !rack->getCable(outputPort, inputPort)) {
				cableWidget->getPort(cableMissingType) = cableHoverPort;
				cableWidget->updateCable();
				if (cableWidget->isComplete()) {
					history::CableAdd* h = new history::CableAdd;
					h->setCable(cableWidget);
					cableHistory->push(h);
					attached = true;
				}
			}
		}
		if (!attached) {
			// Remove incomplete or rejected cable
			if (cableWidget) {
				rack->removeCable(cableWidget);
				delete cableWidget;
				cableWidget = NULL;
			}
		}
		cableWidget = NULL;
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
			math::Vec a = portPosition(cw->outputPort);
			math::Vec b = portPosition(cw->inputPort);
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
		updateLayout();
		updateInspectorTarget();
		// Preload generic thumbnails for nodes without a custom mini-view
		for (const NodalNode& node : nodes) {
			if (!(node.ext && node.ext->drawMiniView))
				getThumbnail(node.mw->model);
		}
		if (pendingAddValid && APP && APP->scene && APP->scene->browser && !APP->scene->browser->isVisible())
			pendingAddValid = false;
		float cw = canvasWidth();
		inspector->box.pos = math::Vec(cw, 0.f);
		inspector->box.size = math::Vec(kInspectorWidth, box.size.y);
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

	void drawGenericMiniView(NVGcontext* vg, const NodalNode& node, const NodalPalette& p) {
		math::Rect r = node.miniRect;
		if (r.size.x <= 8.f || r.size.y <= 8.f)
			return;
		// Prefer the module preview thumbnail
		ThumbTexture* thumb = getThumbnail(node.mw->model);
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

		// Complete cables
		RackWidget* rack = APP->scene->rack;
		for (CableWidget* cw : rack->getCompleteCables()) {
			if (!cw || !cw->isComplete())
				continue;
			math::Vec a = portPosition(cw->outputPort);
			math::Vec b = portPosition(cw->inputPort);
			float opacity = settings::cableOpacity;
			float thickness = 4.5f;
			if (cw->cable && cw->cable->outputModule && cw->cable->outputId >= 0) {
				engine::Output* output = &cw->cable->outputModule->outputs[cw->cable->outputId];
				if (output->isPolyphonic())
					thickness = 6.5f;
				if (output->getChannels() == 0)
					opacity *= 0.5f;
			}
			drawCable(vg, a, b, cw->color, thickness, opacity);
		}

		// Incomplete / dragged cable
		if (cableWidget && cableDragStarted) {
			PortWidget* attached = cableWidget->getPort(engine::Port::INPUT) ? cableWidget->getPort(engine::Port::INPUT) : cableWidget->getPort(engine::Port::OUTPUT);
			if (attached) {
				math::Vec a = cableStartOverrideValid ? cableStartOverrideWorld : portPosition(attached);
				math::Vec b = cableHoverPort ? (cableHoverIsPreview ? mouseWorld : portPosition(cableHoverPort)) : mouseWorld;
				if (attached->type == engine::Port::INPUT)
					drawCable(vg, b, a, cableWidget->color, 4.5f, 1.f);
				else
					drawCable(vg, a, b, cableWidget->color, 4.5f, 1.f);
			}
		}

		// Nodes
		for (const NodalNode& node : nodes) {
			ModuleWidget* mw = node.mw;
			bool selected = rack->isSelected(mw);
			bool bypassed = mw->module && mw->module->isBypassed();
			math::Rect r = node.rect;

			// Card
			nvgBeginPath(vg);
			nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 8.f);
			nvgFillColor(vg, p.node);
			nvgFill(vg);
			nvgStrokeWidth(vg, selected ? 2.f : 1.f);
			nvgStrokeColor(vg, selected ? p.accent : p.nodeBorder);
			nvgStroke(vg);

			// Header
			nvgBeginPath(vg);
			nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, kHeaderH, 8.f);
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
				std::string name = nodalEllipsize(vg, mw->model->name, 11.5f, FONT_SEMIBOLD, r.size.x - 16.f);
				nodalDrawText(vg, name, r.pos.x + 8.f, r.pos.y + 12.f, 11.5f, FONT_SEMIBOLD, color::alpha(p.text, headerAlpha));
				std::string brand = nodalEllipsize(vg, mw->model->plugin ? mw->model->plugin->brand : "", 9.f, FONT_REGULAR, r.size.x - 16.f);
				nodalDrawText(vg, brand, r.pos.x + 8.f, r.pos.y + 23.f, 9.f, FONT_REGULAR, color::alpha(p.muted, headerAlpha));
			}

			// Mini-view
			math::Rect mini = node.miniRect;
			if (mini.size.x > 4.f && mini.size.y > 4.f) {
				nvgBeginPath(vg);
				nvgRoundedRect(vg, mini.pos.x, mini.pos.y, mini.size.x, mini.size.y, 5.f);
				nvgFillColor(vg, p.miniBg);
				nvgFill(vg);
				nvgSave(vg);
				nvgScissor(vg, mini.pos.x, mini.pos.y, mini.size.x, mini.size.y);
				if (node.ext && node.ext->drawMiniView && mw->module) {
					nvgSave(vg);
					nvgTranslate(vg, mini.pos.x, mini.pos.y);
					node.ext->drawMiniView(vg, mini.size.x, mini.size.y, mw->module, node.ext->userData);
					nvgRestore(vg);
				}
				else {
					drawGenericMiniView(vg, node, p);
				}
				nvgRestore(vg);
			}

			// Ports
			for (const NodalNode::Port& port : node.ports) {
				float labelMax = node.portColW - 18.f;
				std::string label = nodalEllipsize(vg, port.name, 10.f, FONT_REGULAR, labelMax);
				NVGcolor labelColor = color::alpha(p.text, bypassed ? 0.45f : 0.85f);
				bool hovered = cableHoverPort && cableHoverPort == port.pw;
				if (port.isInput) {
					nodalDrawText(vg, label, r.pos.x + 20.f, port.pos.y, 10.f, FONT_REGULAR, labelColor);
				}
				else {
					nodalDrawText(vg, label, r.pos.x + r.size.x - 20.f, port.pos.y, 10.f, FONT_REGULAR, labelColor, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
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
		}

		nvgRestore(vg);

		// Inspector child
		Widget::draw(args);
	}

	void onHover(const HoverEvent& e) override {
		mousePos = e.pos;
		mouseWorld = screenToWorld(e.pos);
		if (e.pos.x < canvasWidth()) {
			lastCanvasMouseWorld = mouseWorld;
			lastCanvasMouseValid = true;
			NodalNode::Port* port = NULL;
			nodeAtWorld(mouseWorld, &port);
			// Hover event consumed by NodalView; child inspector still needs hover when applicable
			e.consume(this);
		}
		else {
			OpaqueWidget::onHover(e);
		}
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		if (e.pos.x >= canvasWidth()) {
			OpaqueWidget::onHoverScroll(e);
			return;
		}
		int mods = APP->window->getMods();
		bool doZoom = mods & RACK_MOD_CTRL;
		if (settings::mouseWheelZoom)
			doZoom ^= true;
		if (doZoom) {
			float zoomDelta = e.scrollDelta.y / 50.f / 4.f;
			if (settings::invertZoom)
				zoomDelta *= -1.f;
			float newZoom = math::clamp(zoom * std::pow(2.f, zoomDelta), 0.25f, 2.f);
			math::Vec world = screenToWorld(e.pos);
			zoom = newZoom;
			pan = e.pos.minus(world.mult(zoom));
		}
		else {
			pan.x -= e.scrollDelta.x * 20.f;
			pan.y -= e.scrollDelta.y * 20.f;
		}
		e.consume(this);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.pos.x >= canvasWidth()) {
			OpaqueWidget::onButton(e);
			return;
		}
		mousePos = e.pos;
		mouseWorld = screenToWorld(e.pos);
		RackWidget* rack = APP->scene->rack;

		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
			NodalNode::Port* port = NULL;
			NodalNode* node = nodeAtWorld(mouseWorld, &port);
			if (node) {
				if (!rack->isSelected(node->mw)) {
					rack->deselectAll();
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
			e.consume(this);
			return;
		}

		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			e.consume(this);
			pressedPort = NULL;
			pressedNode = NULL;
			cableDragStarted = false;
			NodalNode::Port* port = NULL;
			NodalNode* node = nodeAtWorld(mouseWorld, &port);
			if (port) {
				pressedPort = port->pw;
				pressedPortPos = e.pos;
				cableOriginPort = NULL;
				return;
			}
			if (node) {
				int mods = APP->window->getMods();
				bool shift = (mods & RACK_MOD_MASK) == GLFW_MOD_SHIFT;
				if (shift) {
					rack->select(node->mw, !rack->isSelected(node->mw));
				}
				else if (!rack->isSelected(node->mw)) {
					rack->deselectAll();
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
			// Empty canvas
			int mods = APP->window->getMods();
			bool shift = (mods & RACK_MOD_MASK) == GLFW_MOD_SHIFT;
			if (!shift) {
				rack->deselectAll();
				inspector->setTarget(NULL);
			}
			return;
		}

		if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			e.consume(this);
		}
	}

	void onDragStart(const DragStartEvent& e) override {
		if (e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (mousePos.x >= canvasWidth())
			return;
		RackWidget* rack = APP->scene->rack;

		if (pressedPort) {
			// Delay cable creation until mouse actually moves
			dragMode = DRAG_CABLE;
			return;
		}
		if (pressedNode) {
			if (settings::lockModules)
				return;
			dragMode = DRAG_NODES;
			dragStartWorld = mouseWorld;
			dragStartPositions.clear();
			for (ModuleWidget* mw : rack->getSelected()) {
				math::Vec pos;
				if (rack->getNodalPos(mw, &pos))
					dragStartPositions[mw] = pos;
			}
			if (dragStartPositions.find(pressedNode) == dragStartPositions.end()) {
				math::Vec pos;
				if (rack->getNodalPos(pressedNode, &pos))
					dragStartPositions[pressedNode] = pos;
			}
			return;
		}
		// Empty canvas: pan
		dragMode = DRAG_PAN;
		panStart = mousePos;
		panOrigin = pan;
	}

	void onDragMove(const DragMoveEvent& e) override {
		if (mousePos.x >= canvasWidth()) {
			mousePos = APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f)));
		}
		else {
			mousePos = APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f)));
		}
		mouseWorld = screenToWorld(mousePos);

		if (dragMode == DRAG_PAN) {
			pan = panOrigin.plus(mousePos.minus(panStart));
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
				if (pressedPort && mousePos.minus(pressedPortPos).norm() > 4.f)
					beginCableDrag(pressedPort);
			}
			if (cableDragStarted) {
				PortWidget* hovered = NULL;
				bool hoveredPreview = false;
				if (mousePos.x >= canvasWidth()) {
					hovered = inspector->previewPortAtScene(APP->scene->getMousePos(), NULL);
					hoveredPreview = hovered != NULL;
				}
				else {
					NodalNode::Port* port = NULL;
					nodeAtWorld(mouseWorld, &port);
					hovered = port ? port->pw : NULL;
				}
				if (hovered && hovered->type != cableMissingType) {
					hovered = NULL;
					hoveredPreview = false;
				}
				cableHoverPort = hovered;
				cableHoverIsPreview = hoveredPreview;
			}
		}
	}

	void onDragEnd(const DragEndEvent& e) override {
		if (e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (dragMode == DRAG_CABLE) {
			if (cableDragStarted)
				finishCableDrag();
			else
				draggingCableReset();
		}
		else if (dragMode == DRAG_NODES) {
			// Positions are already persisted through setNodalPos
		}
		dragMode = DRAG_NONE;
		pressedNode = NULL;
		pressedPort = NULL;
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
	view->viewMode = (int) math::clamp(mode, 0, 2);
	if (view->viewMode != 0) {
		view->updateLayout();
		if (APP && APP->scene && APP->scene->rack) {
			if (!view->inspector->target) {
				const std::set<ModuleWidget*>& selected = APP->scene->rack->getSelected();
				if (!selected.empty())
					view->inspector->setTarget(*selected.begin());
			}
		}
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
	view->updateLayout();
	if (view->nodes.empty())
		return;
	math::Rect bounds = view->nodes[0].rect;
	for (size_t i = 1; i < view->nodes.size(); i++)
		bounds = bounds.expand(view->nodes[i].rect);
	bounds = bounds.grow(math::Vec(40.f, 40.f));
	float cw = view->canvasWidth();
	float ch = view->box.size.y;
	if (bounds.size.x <= 0.f || bounds.size.y <= 0.f || cw <= 0.f || ch <= 0.f)
		return;
	float z = math::clamp(std::min(cw / bounds.size.x, ch / bounds.size.y), 0.25f, 1.5f);
	view->zoom = z;
	view->pan = math::Vec(cw * 0.5f, ch * 0.5f).minus(bounds.getCenter().mult(z));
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
