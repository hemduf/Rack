#include <app/PresentationView.hpp>
#include <app/Scene.hpp>
#include <app/Document.hpp>
#include <app/Subpatch.hpp>
#include <app/PanelRuntime.hpp>
#include <app/PanelDesigner.hpp>
#include <app/ScriptPanel.hpp>
#include <app/Theme.hpp>
#include <context.hpp>
#include <asset.hpp>
#include <string.hpp>
#include <system.hpp>
#include <settings.hpp>
#include <ui/Icon.hpp>
#include <window/Window.hpp>
#include <color.hpp>
#include <widget/OpaqueWidget.hpp>

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>


namespace rack {
namespace app {


static bool gPresentationActive = false;
static bool gPresentationSplitActive = false;
static bool gPresentationSplitOpenedPanel = false;
static widget::Widget* gPresentationView = NULL;


namespace {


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


static float measureText(NVGcontext* vg, const std::string& text, float size, int weight = 0) {
	if (text.empty())
		return 0.f;
	ensureFonts(vg);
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
	int codepoints = 0;
	for (unsigned char c : text) {
		if ((c & 0xC0) != 0x80)
			codepoints++;
	}
	auto byteOffsetForCodepoints = [&](int count) -> size_t {
		if (count <= 0)
			return 0;
		int seen = 0;
		size_t off = 0;
		while (off < text.size() && seen < count) {
			unsigned char c = (unsigned char) text[off];
			off++;
			if ((c & 0xC0) != 0x80)
				seen++;
			while (off < text.size() && (((unsigned char) text[off]) & 0xC0) == 0x80)
				off++;
		}
		return off;
	};
	int lo = 0, hi = codepoints;
	int best = 0;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		size_t off = byteOffsetForCodepoints(mid);
		std::string candidate(text, 0, off);
		candidate += "\xE2\x80\xA6";
		if (measureText(vg, candidate, size, weight) <= maxW) {
			best = mid;
			lo = mid + 1;
		}
		else {
			hi = mid - 1;
		}
	}
	size_t bestOff = byteOffsetForCodepoints(best);
	std::string out(text, 0, bestOff);
	out += "\xE2\x80\xA6";
	return out;
}


struct PresentationWidget : widget::OpaqueWidget {
	math::Rect exitRect;
	math::Rect editRect;
	math::Rect splitRect;
	math::Rect openRect;
	bool exitHovered = false;
	bool editHovered = false;
	bool splitHovered = false;
	bool openHovered = false;
	int pressedPill = 0; // 0 none, 1 edit, 2 exit, 3 split console, 4 open on load

	// Cached translated UI labels and widths (per language).
	bool labelsValid = false;
	std::string labelsLang;
	std::string exitLabel, editLabel, consoleLabel, openLabel;
	float exitLabelW = 0.f, editLabelW = 0.f, consoleLabelW = 0.f, openLabelW = 0.f;
	float pillsBoxW = -1.f;

	// Cached fallback text layout (per size/error/language).
	bool fallbackValid = false;
	bool fallbackHasError = false;
	std::string fallbackErr;
	std::string fallbackLang;
	math::Vec fallbackSize;
	std::string fallbackTitle;
	std::vector<std::string> fallbackLines;

	void ensureButtonLabels(NVGcontext* vg) {
		if (labelsValid && labelsLang == settings::language)
			return;
		labelsLang = settings::language;
		exitLabel = string::translate("Presentation.exit");
		editLabel = string::translate("Designer.edit");
		consoleLabel = string::translate("Script.tab.console");
		openLabel = string::translate("Presentation.openOnLoad");
		ensureFonts(vg);
		if (fontHandle(0) < 0 && fontHandle(1) < 0 && fontHandle(2) < 0) {
			labelsValid = false;
			return;
		}
		exitLabelW = measureText(vg, exitLabel, 10.5f, 1);
		editLabelW = measureText(vg, editLabel, 10.5f, 1);
		consoleLabelW = measureText(vg, consoleLabel, 10.5f, 1);
		openLabelW = measureText(vg, openLabel, 10.5f, 1);
		pillsBoxW = -1.f;
		labelsValid = true;
	}

	void ensureFallback(NVGcontext* vg, const std::string& err) {
		if (fallbackValid && fallbackErr == err && fallbackLang == settings::language &&
		    fallbackSize.x == box.size.x && fallbackSize.y == box.size.y)
			return;
		fallbackValid = false;
		fallbackErr = err;
		fallbackLang = settings::language;
		fallbackSize = box.size;
		fallbackHasError = !err.empty();
		ensureFonts(vg);
		float cy = box.size.y * 0.5f;
		float maxW = std::max(80.f, box.size.x - 80.f);
		std::string title = string::translate(fallbackHasError ? "Presentation.errorTitle" : "Presentation.noPanelTitle");
		fallbackTitle = ellipsizeText(vg, title, 22.f, maxW, 2);
		std::string body = fallbackHasError ? err : string::translate("Presentation.noPanelBody");
		fallbackLines.clear();
		const float lineH = 20.f;
		size_t start = 0;
		float y = cy + 6.f;
		while (start <= body.size() && y < box.size.y - 40.f) {
			size_t nl = body.find('\n', start);
			std::string line = (nl == std::string::npos) ? body.substr(start) : body.substr(start, nl - start);
			fallbackLines.push_back(ellipsizeText(vg, line, 13.f, maxW, 1));
			y += lineH;
			if (nl == std::string::npos)
				break;
			start = nl + 1;
		}
		fallbackValid = (fontHandle(0) >= 0 || fontHandle(1) >= 0 || fontHandle(2) >= 0);
	}

	static panel::Manager* panelManager() {
		if (!APP || !APP->scene || !APP->scene->document)
			return NULL;
		return APP->scene->document->panels();
	}

	static int currentMods() {
		return (APP && APP->window) ? APP->window->getMods() : 0;
	}

	void drawFallback(NVGcontext* vg, const std::string& err) {
		ensureFallback(vg, err);
		const theme::Palette pal = theme::palette();
		float cx = box.size.x * 0.5f;
		float cy = box.size.y * 0.5f;
		drawText(vg, fallbackTitle, cx, cy - 28.f, 22.f,
		         fallbackHasError ? pal.danger : pal.text, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 2);
		const float lineH = 20.f;
		float y = cy + 6.f;
		for (const std::string& line : fallbackLines) {
			drawText(vg, line, cx, y, 13.f, pal.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
			y += lineH;
		}
	}


	void drawPill(NVGcontext* vg, math::Rect r, const char* icon, const std::string& label, bool hovered, bool active = false) {
		const theme::Palette pal = theme::palette();
		nvgBeginPath(vg);
		nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 6.f);
		if (active)
			nvgFillColor(vg, color::alpha(pal.accent, hovered ? 0.96f : 0.84f));
		else
			nvgFillColor(vg, nvgRGBAf(0.f, 0.f, 0.f, hovered ? 0.72f : 0.52f));
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, nvgRGBAf(1.f, 1.f, 1.f, hovered ? 0.35f : (active ? 0.30f : 0.18f)));
		nvgStroke(vg);
		NVGcolor fg = active ? pal.accentText : (hovered ? nvgRGB(0xff, 0xff, 0xff) : nvgRGBAf(1.f, 1.f, 1.f, 0.86f));
		ui::drawIcon(vg, icon, math::Vec(r.pos.x + 9.f, r.pos.y + (r.size.y - 12.f) * 0.5f), 12.f, fg);
		drawText(vg, label, r.pos.x + 26.f, r.pos.y + r.size.y * 0.5f + 0.5f, 10.5f, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
	}

	void drawOpenToggle(NVGcontext* argsVg, math::Rect r, const std::string& label, bool checked, bool hovered) {
		const theme::Palette pal = theme::palette();
		nvgBeginPath(argsVg);
		nvgRoundedRect(argsVg, r.pos.x, r.pos.y, r.size.x, r.size.y, 6.f);
		nvgFillColor(argsVg, nvgRGBAf(0.f, 0.f, 0.f, hovered ? 0.72f : 0.52f));
		nvgFill(argsVg);
		nvgStrokeWidth(argsVg, 1.f);
		nvgStrokeColor(argsVg, nvgRGBAf(1.f, 1.f, 1.f, hovered ? 0.35f : 0.18f));
		nvgStroke(argsVg);
		float boxSize = 12.f;
		float bx = r.pos.x + 9.f;
		float by = r.pos.y + (r.size.y - boxSize) * 0.5f;
		nvgBeginPath(argsVg);
		nvgRoundedRect(argsVg, bx, by, boxSize, boxSize, 2.5f);
		if (checked) {
			nvgFillColor(argsVg, pal.accent);
			nvgFill(argsVg);
			nvgBeginPath(argsVg);
			nvgMoveTo(argsVg, bx + 2.6f, by + 6.2f);
			nvgLineTo(argsVg, bx + 5.1f, by + 8.7f);
			nvgLineTo(argsVg, bx + 9.4f, by + 3.6f);
			nvgStrokeWidth(argsVg, 1.6f);
			nvgStrokeColor(argsVg, pal.accentText);
			nvgLineCap(argsVg, NVG_ROUND);
			nvgLineJoin(argsVg, NVG_ROUND);
			nvgStroke(argsVg);
		}
		else {
			nvgStrokeWidth(argsVg, 1.f);
			nvgStrokeColor(argsVg, nvgRGBAf(1.f, 1.f, 1.f, hovered ? 0.78f : 0.5f));
			nvgStroke(argsVg);
		}
		NVGcolor fg = hovered ? nvgRGB(0xff, 0xff, 0xff) : nvgRGBAf(1.f, 1.f, 1.f, 0.86f);
		drawText(argsVg, label, bx + boxSize + 8.f, r.pos.y + r.size.y * 0.5f + 0.5f, 10.5f, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
	}

	void drawExitButton(NVGcontext* argsVg) {
		ensureButtonLabels(argsVg);
		float h = 24.f;
		if (pillsBoxW != box.size.x) {
			float ew = exitLabelW + 36.f;
			float edw = editLabelW + 36.f;
			float cw = consoleLabelW + 36.f;
			float ow = openLabelW + 39.f;
			exitRect = math::Rect(box.size.x - ew - 12.f, 12.f, ew, h);
			editRect = math::Rect(exitRect.pos.x - edw - 6.f, 12.f, edw, h);
			splitRect = math::Rect(editRect.pos.x - cw - 6.f, 12.f, cw, h);
			openRect = math::Rect(splitRect.pos.x - ow - 6.f, 12.f, ow, h);
			pillsBoxW = box.size.x;
		}
		math::Vec mouse = (APP && APP->scene) ? APP->scene->getMousePos() : math::Vec(-1.f, -1.f);
		exitHovered = exitRect.contains(mouse);
		editHovered = editRect.contains(mouse);
		splitHovered = splitRect.contains(mouse);
		openHovered = openRect.contains(mouse);
		bool openOnLoad = false;
		if (APP && APP->scene && APP->scene->document)
			openOnLoad = APP->scene->document->presentationOpenOnLoad();
		drawOpenToggle(argsVg, openRect, openLabel, openOnLoad, openHovered);
		drawPill(argsVg, splitRect, "terminal", consoleLabel, splitHovered, presentationSplitActive());
		drawPill(argsVg, editRect, "pencil", editLabel, editHovered);
		drawPill(argsVg, exitRect, "x", exitLabel, exitHovered);
	}


	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		const theme::Palette pal = theme::palette();
		// Fallback background; a built presentation panel paints its own background.
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(vg, pal.bg);
		nvgFill(vg);
		panel::Manager* pm = panelManager();
		bool built = pm && pm->drawPanel(0, vg, math::Rect(0.f, 0.f, box.size.x, box.size.y), 1.f);
		if (!built) {
			std::string err = pm ? pm->panelError(0) : "";
			drawFallback(vg, err);
		}
		drawExitButton(vg);
	}


	void onHover(const HoverEvent& e) override {
		if (panel::Manager* pm = panelManager())
			pm->mouseHover(0, e.pos, currentMods(), e.mouseDelta);
		e.consume(this);
	}

	void onLeave(const LeaveEvent& e) override {
		if (panel::Manager* pm = panelManager())
			pm->leavePanel(0);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT) {
			if (e.action == GLFW_PRESS && editRect.contains(e.pos)) {
				pressedPill = 1;
				e.consume(this);
				return;
			}
			if (e.action == GLFW_PRESS && exitRect.contains(e.pos)) {
				pressedPill = 2;
				e.consume(this);
				return;
			}
			if (e.action == GLFW_PRESS && splitRect.contains(e.pos)) {
				pressedPill = 3;
				e.consume(this);
				return;
			}
			if (e.action == GLFW_PRESS && openRect.contains(e.pos)) {
				pressedPill = 4;
				e.consume(this);
				return;
			}
			if (e.action == GLFW_RELEASE && pressedPill != 0) {
				int pill = pressedPill;
				pressedPill = 0;
				if (pill == 1) {
					presentationSetActive(false);
					panelDesignerOpen(true, 0);
				}
				else if (pill == 2) {
					presentationSetActive(false);
				}
				else if (pill == 3) {
					presentationSplitSetActive(!presentationSplitActive());
				}
				else if (pill == 4) {
					if (APP && APP->scene && APP->scene->document)
						APP->scene->document->setPresentationOpenOnLoad(!APP->scene->document->presentationOpenOnLoad());
				}
				e.consume(this);
				return;
			}
		}
		if (panel::Manager* pm = panelManager()) {
			if (e.action == GLFW_PRESS)
				pm->mousePress(0, e.pos, e.button, e.mods);
			else if (e.action == GLFW_RELEASE)
				pm->mouseRelease(0, e.pos, e.mods);
		}
		e.consume(this);
	}

	void onDragStart(const DragStartEvent& e) override {
		e.consume(this);
	}

	void onDragHover(const DragHoverEvent& e) override {
		if (panel::Manager* pm = panelManager())
			pm->mouseMove(0, e.pos, currentMods(), e.mouseDelta);
		e.consume(this);
	}

	void onDragMove(const DragMoveEvent& e) override {
		e.consume(this);
	}

	void onDragEnd(const DragEndEvent& e) override {
		e.consume(this);
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		if (panel::Manager* pm = panelManager())
			pm->mouseWheel(0, e.pos, e.scrollDelta, currentMods());
		e.consume(this);
	}

	void forwardText(uint32_t codepoint) {
		if (panel::Manager* pm = panelManager())
			pm->textEvent(0, codepoint);
	}

	template <typename KeyEventT>
	bool forwardKey(const KeyEventT& e) {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			if (e.isKeyCommand(GLFW_KEY_F5) || e.isKeyCommand(GLFW_KEY_P, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
				if (e.action == GLFW_PRESS)
					presentationSetActive(false);
				e.consume(this);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_F6)) {
				if (e.action == GLFW_PRESS) {
					presentationSetActive(false);
					panelDesignerOpen(true, 0);
				}
				e.consume(this);
				return true;
			}
		}
		panel::Manager* pm = panelManager();
		bool handled = pm && pm->keyEvent(0, e.key, e.scancode, e.action, e.mods, e.keyName);
		if (!handled && e.action == GLFW_PRESS && e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			presentationSetActive(false);
			e.consume(this);
			return true;
		}
		e.consume(this);
		return handled;
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		forwardKey(e);
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		forwardKey(e);
	}

	void onSelectText(const SelectTextEvent& e) override {
		forwardText(e.codepoint);
		e.consume(this);
	}

	void onHoverText(const HoverTextEvent& e) override {
		forwardText(e.codepoint);
		e.consume(this);
	}
};


} // anonymous namespace


widget::Widget* createPresentationView() {
	PresentationWidget* w = new PresentationWidget;
	gPresentationView = w;
	gPresentationActive = false;
	return w;
}


bool presentationIsActive() {
	return gPresentationActive && gPresentationView != NULL;
}


void presentationSetActive(bool active) {
	if (!gPresentationView)
		return;
	if (gPresentationActive == active)
		return;
	gPresentationActive = active;
	if (active) {
		gPresentationSplitActive = false;
		gPresentationSplitOpenedPanel = false;
		if (APP && APP->event)
			APP->event->setSelectedWidget(gPresentationView);
	}
	else {
		gPresentationSplitActive = false;
		if (gPresentationSplitOpenedPanel && scriptPanelIsVisible())
			scriptPanelToggle();
		gPresentationSplitOpenedPanel = false;
		if (APP && APP->scene && APP->scene->document) {
			if (panel::Manager* pm = APP->scene->document->panels()) {
				pm->clearFocus();
				pm->leavePanel(0);
			}
		}
		if (APP && APP->event)
			APP->event->setSelectedWidget(NULL);
	}
}


void presentationToggle() {
	presentationSetActive(!gPresentationActive);
}


bool presentationSplitActive() {
	if (!gPresentationActive)
		return false;
	if (!scriptPanelIsVisible()) {
		// The Script panel can be closed from its own X button while split:
		// drop the split state so the pill and layout return to full presentation.
		gPresentationSplitActive = false;
		return false;
	}
	return gPresentationSplitActive;
}


void presentationSplitSetActive(bool active) {
	if (!gPresentationActive) {
		gPresentationSplitActive = false;
		return;
	}
	if (active) {
		if (!scriptPanelIsVisible())
			gPresentationSplitOpenedPanel = true;
		else
			gPresentationSplitOpenedPanel = false;
		gPresentationSplitActive = true;
		scriptPanelShow();
	}
	else {
		gPresentationSplitActive = false;
		if (gPresentationSplitOpenedPanel) {
			gPresentationSplitOpenedPanel = false;
			if (scriptPanelIsVisible())
				scriptPanelToggle();
		}
		if (APP && APP->event)
			APP->event->setSelectedWidget(gPresentationView);
	}
}


math::Vec presentationSurfaceSize() {
	if (gPresentationView && gPresentationView->box.size.x > 0.f && gPresentationView->box.size.y > 0.f)
		return gPresentationView->box.size;
	if (APP && APP->scene)
		return APP->scene->box.size;
	return math::Vec(0.f, 0.f);
}


} // namespace app
} // namespace rack
