#include <app/Navigation.hpp>
#include <app/SettingsWindow.hpp>
#include <app/SettingsAdapter.hpp>
#include <ui/Style.hpp>
#include <app/CableColors.hpp>
#include <app/Theme.hpp>
#include <library.hpp>
#include <plugin.hpp>
#include <ui/ScrollWidget.hpp>
#include <ui/TextField.hpp>
#include <app/Scene.hpp>
#include <widget/OpaqueWidget.hpp>
#include <ui/MenuOverlay.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/Icon.hpp>
#include <ui/common.hpp>
#include <context.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <asset.hpp>
#include <window/Window.hpp>
#include <helpers.hpp>
#include <system.hpp>
#include <osdialog.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <string>
#include <vector>


namespace rack {
namespace app {


////////////////////
// Theme & typography
////////////////////


struct SettingsPalette {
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
	NVGcolor closeHover;
	NVGcolor card;
	NVGcolor danger;
};

static const SettingsPalette& getPalette() {
	static SettingsPalette p;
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
	p.closeHover = t.controlHover;
	p.card = t.panelAlt;
	p.danger = t.danger;
	cachedGeneration = generation;
	cachedValid = true;
	return p;
}


enum FontWeight {
	FONT_REGULAR = 0,
	FONT_MEDIUM = 1,
	FONT_SEMIBOLD = 2,
};

static NVGcontext* gFontVg = NULL;
static int gFontRegular = -1;
static int gFontMedium = -1;
static int gFontSemiBold = -1;

static void ensureFonts(NVGcontext* vg) {
	if (!vg || !APP || !APP->window)
		return;
	if (vg == gFontVg && gFontMedium >= 0)
		return;
	gFontVg = vg;
	gFontRegular = ui::style::fontId(vg, ui::style::FONT_REGULAR);
	gFontMedium = ui::style::fontId(vg, ui::style::FONT_MEDIUM);
	gFontSemiBold = ui::style::fontId(vg, ui::style::FONT_SEMIBOLD);
}

static int fontHandle(int weight) {
	if (weight == FONT_SEMIBOLD)
		return gFontSemiBold;
	if (weight == FONT_MEDIUM)
		return gFontMedium;
	return gFontRegular;
}

// Invalidation key for cached text measurements and ellipsized strings.
// Theme, language, font handles and NanoVG context all invalidate metrics.
static NVGcontext* gMetricsVg = NULL;
static int gMetricsFontRegular = -1;
static int gMetricsFontMedium = -1;
static int gMetricsFontSemiBold = -1;
static uint64_t gMetricsThemeGeneration = (uint64_t) -1;
static std::string gMetricsLanguage;
static bool gMetricsInitialized = false;
static uint64_t gMetricsRevision = 0;
static uint64_t gSettingsStructureRevision = 0;

static uint64_t metricsRevision(NVGcontext* vg) {
	ensureFonts(vg);
	if (!gMetricsInitialized ||
		vg != gMetricsVg ||
		gFontRegular != gMetricsFontRegular ||
		gFontMedium != gMetricsFontMedium ||
		gFontSemiBold != gMetricsFontSemiBold ||
		ui::themeGeneration() != gMetricsThemeGeneration ||
		string::getLanguage() != gMetricsLanguage) {
		gMetricsInitialized = true;
		gMetricsVg = vg;
		gMetricsFontRegular = gFontRegular;
		gMetricsFontMedium = gFontMedium;
		gMetricsFontSemiBold = gFontSemiBold;
		gMetricsThemeGeneration = ui::themeGeneration();
		gMetricsLanguage = string::getLanguage();
		gMetricsRevision++;
	}
	return gMetricsRevision;
}

static void drawText(NVGcontext* vg, const std::string& text, float x, float y, float size, int weight, NVGcolor color,
                     int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE) {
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

static float measureText(NVGcontext* vg, const std::string& text, float size, int weight) {
	if (text.empty() || !vg)
		return 0.f;
	ensureFonts(vg);
	int font = fontHandle(weight);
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

/** Truncates text with an ellipsis so it fits within maxWidth pixels. */
static std::string ellipsizeToWidth(NVGcontext* vg, const std::string& text, float size, int weight, float maxWidth) {
	if (text.empty() || maxWidth <= 0.f)
		return "";
	if (measureText(vg, text, size, weight) <= maxWidth)
		return text;
	const std::string ellipsis = "…";
	std::string s = text;
	while (!s.empty() && measureText(vg, s + ellipsis, size, weight) > maxWidth)
		popUtf8Codepoint(s);
	return s + ellipsis;
}

/** Single-entry cached ellipsized text for stable on-screen labels. */
struct CachedText {
	uint64_t mRevision = (uint64_t) -1;
	float mSize = 0.f;
	int mWeight = -1;
	float mMaxWidth = 0.f;
	bool mValid = false;
	std::string mSource;
	std::string mResult;

	const std::string& get(NVGcontext* vg, const std::string& text, float size, int weight, float maxWidth) {
		uint64_t revision = metricsRevision(vg);
		if (mValid &&
			mRevision == revision &&
			mSize == size &&
			mWeight == weight &&
			mMaxWidth == maxWidth &&
			mSource == text)
			return mResult;
		mRevision = revision;
		mSize = size;
		mWeight = weight;
		mMaxWidth = maxWidth;
		mSource = text;
		mResult = ellipsizeToWidth(vg, text, size, weight, maxWidth);
		mValid = true;
		return mResult;
	}

	void invalidate() {
		mValid = false;
	}
};

static void drawControlBackground(NVGcontext* vg, float w, float h, bool hover, const SettingsPalette& p, float radius = 6.f) {
	nvgBeginPath(vg);
	nvgRoundedRect(vg, 0.5f, 0.5f, w - 1.f, h - 1.f, radius);
	nvgFillColor(vg, hover ? p.controlHover : p.controlBg);
	nvgFill(vg);
	nvgStrokeWidth(vg, 1.f);
	nvgStrokeColor(vg, p.controlBorder);
	nvgStroke(vg);
}


static void drawTruncatedText(NVGcontext* vg, const std::string& text, float x, float y, float size, int weight, NVGcolor color,
                               float maxWidth, int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE) {
	if (!vg || maxWidth <= 0.f)
		return;
	std::string truncated = ellipsizeToWidth(vg, text, size, weight, maxWidth);
	drawText(vg, truncated, x, y, size, weight, color, align);
}


enum SettingsButtonStyle {
	BUTTON_SECONDARY,
	BUTTON_PRIMARY,
	BUTTON_GHOST,
	BUTTON_DANGER,
};

static float settingsButtonWidth(NVGcontext* vg, const std::string& text, const std::string& icon = "", float minWidth = 0.f) {
	float textW = measureText(vg, text, 11.5f, FONT_MEDIUM);
	float iconW = icon.empty() ? 0.f : 14.f + 6.f;
	return std::max(minWidth, textW + iconW + 24.f);
}

static void drawSettingsButton(NVGcontext* vg, const math::Rect& r, const std::string& text, const std::string& icon,
                               SettingsButtonStyle style, bool hover, bool pressed, bool disabled) {
	const SettingsPalette& p = getPalette();
	NVGcolor bg = p.controlBg;
	NVGcolor border = p.controlBorder;
	NVGcolor fg = p.text;
	if (disabled) {
		bg = color::alpha(p.controlBg, 0.55f);
		border = color::alpha(p.controlBorder, 0.55f);
		fg = color::alpha(p.muted, 0.55f);
	}
	else if (style == BUTTON_PRIMARY) {
		bg = hover ? color::lerp(p.accent, p.text, 0.14f) : p.accent;
		border = p.accent;
		fg = p.accentText;
	}
	else if (style == BUTTON_GHOST) {
		bg = hover ? color::alpha(p.text, 0.10f) : color::alpha(p.text, 0.f);
		border = color::alpha(p.text, 0.f);
		fg = hover ? p.text : p.muted;
	}
	else if (style == BUTTON_DANGER) {
		bg = hover ? color::alpha(p.danger, 0.16f) : color::alpha(p.danger, 0.f);
		border = color::alpha(p.danger, 0.f);
		fg = p.danger;
	}
	else {
		bg = hover ? p.controlHover : p.controlBg;
		border = hover ? p.muted : p.controlBorder;
		fg = p.text;
	}
	if (pressed && !disabled)
		bg = color::lerp(bg, p.text, 0.08f);

	if (bg.a > 0.f || border.a > 0.f) {
		nvgBeginPath(vg);
		nvgRoundedRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, std::max(0.f, r.size.x - 1.f), std::max(0.f, r.size.y - 1.f), 5.f);
		if (bg.a > 0.f) {
			nvgFillColor(vg, bg);
			nvgFill(vg);
		}
		if (border.a > 0.02f) {
			nvgStrokeWidth(vg, 1.f);
			nvgStrokeColor(vg, border);
			nvgStroke(vg);
		}
	}

	float textW = measureText(vg, text, 11.5f, FONT_MEDIUM);
	float iconW = icon.empty() ? 0.f : 14.f + 6.f;
	float totalW = textW + iconW;
	float x = r.pos.x + (r.size.x - totalW) * 0.5f;
	float cy = r.pos.y + r.size.y * 0.5f;
	if (!icon.empty()) {
		ui::drawIcon(vg, icon, math::Vec(x, cy - 7.f), 14.f, fg);
		x += 14.f + 6.f;
	}
	drawText(vg, text, x, cy, 11.5f, FONT_MEDIUM, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
}

static void drawSettingsToggle(NVGcontext* vg, const math::Rect& hit, bool on, bool hover, bool disabled) {
	const SettingsPalette& p = getPalette();
	float w = 40.f;
	float h = 22.f;
	float x = hit.pos.x + (hit.size.x - w) * 0.5f;
	float y = hit.pos.y + (hit.size.y - h) * 0.5f;
	float r = h * 0.5f;
	nvgBeginPath(vg);
	nvgRoundedRect(vg, x + 0.5f, y + 0.5f, w - 1.f, h - 1.f, r);
	NVGcolor bg = on ? p.accent : p.controlBg;
	if (disabled)
		bg = color::alpha(bg, 0.45f);
	nvgFillColor(vg, bg);
	nvgFill(vg);
	nvgStrokeWidth(vg, 1.f);
	nvgStrokeColor(vg, hover ? color::alpha(p.text, 0.55f) : (on ? p.accent : p.controlBorder));
	nvgStroke(vg);
	float knobR = r - 4.5f;
	float cx = on ? x + w - 3.5f - knobR : x + 3.5f + knobR;
	nvgBeginPath(vg);
	nvgCircle(vg, cx, y + r, knobR);
	NVGcolor knob = on ? p.accentText : p.text;
	if (disabled)
		knob = color::alpha(knob, 0.55f);
	nvgFillColor(vg, knob);
	nvgFill(vg);
}

static void drawSettingsCard(NVGcontext* vg, const math::Rect& r, NVGcolor fill, NVGcolor border) {
	nvgBeginPath(vg);
	nvgRoundedRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, std::max(0.f, r.size.x - 1.f), std::max(0.f, r.size.y - 1.f), 6.f);
	nvgFillColor(vg, fill);
	nvgFill(vg);
	nvgStrokeWidth(vg, 1.f);
	nvgStrokeColor(vg, border);
	nvgStroke(vg);
}

static void drawStatusDot(NVGcontext* vg, float cx, float cy, NVGcolor col) {
	nvgBeginPath(vg);
	nvgCircle(vg, cx, cy, 3.5f);
	nvgFillColor(vg, col);
	nvgFill(vg);
}

static float badgeWidth(NVGcontext* vg, const std::string& text) {
	return measureText(vg, text, 10.f, FONT_SEMIBOLD) + 14.f;
}

static void drawBadge(NVGcontext* vg, const std::string& text, float x, float cy) {
	const SettingsPalette& p = getPalette();
	float w = badgeWidth(vg, text);
	float h = 18.f;
	nvgBeginPath(vg);
	nvgRoundedRect(vg, x, cy - h * 0.5f, w, h, 9.f);
	nvgFillColor(vg, p.accentSoft);
	nvgFill(vg);
	drawText(vg, text, x + w * 0.5f, cy, 10.f, FONT_SEMIBOLD, p.text, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
}


struct SettingsTextField : ui::TextField {
	std::function<void()> onEnter;
	float fontSize = 12.5f;

	SettingsTextField() {
		box.size.y = 30.f;
	}

	int getTextPosition(math::Vec mousePos) override {
		if (!APP || !APP->window)
			return 0;
		NVGcontext* vg = APP->window->vg;
		ensureFonts(vg);
		std::string display = password ? std::string(string::UTF8Length(text), '*') : text;
		int cursorDisplay = password ? (int) string::UTF8CodepointIndex(text, (size_t) std::max(0, cursor)) : cursor;
		cursorDisplay = (int) math::clamp((float) cursorDisplay, 0.f, (float) display.size());
		float visibleW = std::max(0.f, box.size.x - 20.f);
		float cursorX = measureText(vg, display.substr(0, cursorDisplay), fontSize, FONT_MEDIUM);
		float shift = std::max(0.f, cursorX - visibleW);
		float x = mousePos.x - 10.f + shift;
		int bestPos = 0;
		float bestDist = std::fabs(x);
		size_t bytePos = 0;
		while (bytePos < text.size()) {
			size_t next = string::UTF8NextCodepoint(text, bytePos);
			if (next <= bytePos)
				break;
			size_t displayPos = password ? string::UTF8CodepointIndex(text, next) : next;
			displayPos = std::min(displayPos, display.size());
			float w = measureText(vg, display.substr(0, displayPos), fontSize, FONT_MEDIUM);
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
		const SettingsPalette& p = getPalette();
		bool selected = APP && APP->event && APP->event->selectedWidget == this;
		bool hover = APP && APP->event && APP->event->hoveredWidget == this;
		NVGcolor border = selected ? p.accent : (hover ? p.muted : p.controlBorder);

		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0.5f, 0.5f, std::max(0.f, box.size.x - 1.f), std::max(0.f, box.size.y - 1.f), 5.f);
		nvgFillColor(args.vg, p.controlBg);
		nvgFill(args.vg);
		nvgStrokeWidth(args.vg, selected ? 1.4f : 1.f);
		nvgStrokeColor(args.vg, border);
		nvgStroke(args.vg);

		std::string display = password ? std::string(string::UTF8Length(text), '*') : text;
		int begin = std::min(cursor, selection);
		int end = std::max(cursor, selection);
		int cursorDisplay = password ? (int) string::UTF8CodepointIndex(text, (size_t) std::max(0, cursor)) : cursor;
		int beginDisplay = password ? (int) string::UTF8CodepointIndex(text, (size_t) std::max(0, begin)) : begin;
		int endDisplay = password ? (int) string::UTF8CodepointIndex(text, (size_t) std::max(0, end)) : end;
		cursorDisplay = (int) math::clamp((float) cursorDisplay, 0.f, (float) display.size());
		beginDisplay = (int) math::clamp((float) beginDisplay, 0.f, (float) display.size());
		endDisplay = (int) math::clamp((float) endDisplay, 0.f, (float) display.size());

		float innerX = 10.f;
		float visibleW = std::max(0.f, box.size.x - 20.f);
		float textY = box.size.y * 0.5f;
		float cursorX = measureText(args.vg, display.substr(0, cursorDisplay), fontSize, FONT_MEDIUM);
		float shift = std::max(0.f, cursorX - visibleW);

		nvgSave(args.vg);
		nvgScissor(args.vg, 2.f, 1.f, std::max(0.f, box.size.x - 4.f), std::max(0.f, box.size.y - 2.f));
		if (text.empty()) {
			drawText(args.vg, placeholder, innerX, textY, fontSize, FONT_REGULAR, color::alpha(p.muted, 0.85f));
		}
		else {
			if (endDisplay > beginDisplay) {
				float sx0 = innerX + measureText(args.vg, display.substr(0, beginDisplay), fontSize, FONT_MEDIUM) - shift;
				float sx1 = innerX + measureText(args.vg, display.substr(0, endDisplay), fontSize, FONT_MEDIUM) - shift;
				nvgBeginPath(args.vg);
				nvgRect(args.vg, sx0, 5.f, std::max(1.f, sx1 - sx0), box.size.y - 10.f);
				nvgFillColor(args.vg, color::alpha(p.accent, 0.30f));
				nvgFill(args.vg);
			}
			ensureFonts(args.vg);
			int font = fontHandle(FONT_MEDIUM);
			if (font >= 0) {
				nvgFontFaceId(args.vg, font);
				nvgFontSize(args.vg, fontSize);
				nvgTextAlign(args.vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
				nvgFillColor(args.vg, p.text);
				nvgText(args.vg, innerX - shift, textY, display.c_str(), NULL);
			}
			if (selected) {
				double t = std::fmod(system::getTime(), 1.0);
				if (t < 0.55) {
					float cx = innerX + cursorX - shift;
					nvgBeginPath(args.vg);
					nvgRect(args.vg, cx, 6.f, 1.5f, box.size.y - 12.f);
					nvgFillColor(args.vg, p.accent);
					nvgFill(args.vg);
				}
			}
		}
		nvgRestore(args.vg);
	}

	void onAction(const ActionEvent& e) override {
		if (onEnter) {
			onEnter();
			e.consume(this);
		}
	}
};


////////////////////
// Controls
////////////////////


struct ToggleSwitch : widget::OpaqueWidget {
	std::function<bool()> getter;
	std::function<void(bool)> setter;
	std::function<void(bool)> onChange;

	ToggleSwitch() {
		box.size = math::Vec(42.f, 22.f);
	}

	void draw(const DrawArgs& args) override {
		const SettingsPalette& p = getPalette();
		bool on = getter && getter();
		bool hover = APP->event->getHoveredWidget() == this || APP->event->getDraggedWidget() == this;
		float r = box.size.y * 0.5f;

		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, r);
		nvgFillColor(args.vg, on ? p.accent : p.controlBg);
		nvgFill(args.vg);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, on ? p.accent : (hover ? p.muted : p.controlBorder));
		nvgStroke(args.vg);

		float knobR = r - 4.5f;
		float cx = on ? box.size.x - 3.5f - knobR : 3.5f + knobR;
		nvgBeginPath(args.vg);
		nvgCircle(args.vg, cx, r, knobR);
		nvgFillColor(args.vg, on ? p.accentText : p.text);
		nvgFill(args.vg);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			if (getter && setter) {
				bool value = !getter();
				setter(value);
				if (onChange)
					onChange(value);
			}
			e.consume(this);
		}
	}
};


struct SettingsSlider : widget::OpaqueWidget {
	std::function<float()> getter;
	std::function<void(float)> setter;
	float minValue = 0.f;
	float maxValue = 1.f;
	float defaultValue = 0.f;
	float step = 0.f;
	bool logarithmic = false;
	std::function<std::string(float)> formatter;

	mutable bool mFormattedValid = false;
	mutable float mFormattedValue = 0.f;
	mutable std::string mFormattedText;
	mutable CachedText mValueLabelCache;

	SettingsSlider() {
		box.size = math::Vec(240.f, 34.f);
	}

	float getNorm() const {
		if (!getter)
			return 0.f;
		float v = math::clamp(getter(), minValue, maxValue);
		if (logarithmic && minValue > 0.f && maxValue > 0.f) {
			return (std::log(v) - std::log(minValue)) / (std::log(maxValue) - std::log(minValue));
		}
		return (v - minValue) / (maxValue - minValue);
	}

	void setNorm(float norm) {
		norm = math::clamp(norm, 0.f, 1.f);
		float v;
		if (logarithmic && minValue > 0.f && maxValue > 0.f) {
			v = std::exp(std::log(minValue) + norm * (std::log(maxValue) - std::log(minValue)));
		}
		else {
			v = minValue + norm * (maxValue - minValue);
		}
		if (step > 0.f)
			v = std::round(v / step) * step;
		v = math::clamp(v, minValue, maxValue);
		if (setter)
			setter(v);
	}

	void setFromX(float x) {
		setNorm(x / std::max(1.f, box.size.x));
	}

	void draw(const DrawArgs& args) override {
		const SettingsPalette& p = getPalette();
		float v = getter ? getter() : minValue;
		float norm = getNorm();
		float trackY = box.size.y - 10.f;

		if (!mFormattedValid || mFormattedValue != v) {
			mFormattedValue = v;
			mFormattedText = formatter ? formatter(v) : string::f("%.0f", v);
			mFormattedValid = true;
		}
		const std::string& valueText = mValueLabelCache.get(args.vg, mFormattedText, 11.f, FONT_MEDIUM, box.size.x);
		drawText(args.vg, valueText, box.size.x, trackY - 11.f, 11.f, FONT_MEDIUM, p.text, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);

		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0.f, trackY - 2.f, box.size.x, 4.f, 2.f);
		nvgFillColor(args.vg, p.controlBg);
		nvgFill(args.vg);

		float fillW = std::max(4.f, box.size.x * norm);
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0.f, trackY - 2.f, fillW, 4.f, 2.f);
		nvgFillColor(args.vg, p.accent);
		nvgFill(args.vg);

		bool active = APP->event->getHoveredWidget() == this || APP->event->getDraggedWidget() == this;
		float knobX = math::clamp(box.size.x * norm, 7.f, box.size.x - 7.f);
		nvgBeginPath(args.vg);
		nvgCircle(args.vg, knobX, trackY, active ? 7.f : 6.5f);
		nvgFillColor(args.vg, p.text);
		nvgFill(args.vg);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			setFromX(e.pos.x);
			e.consume(this);
		}
	}

	void onDragMove(const DragMoveEvent& e) override {
		if (!APP || !APP->scene)
			return;
		math::Vec local = APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f)));
		setFromX(local.x);
	}

	void onDoubleClick(const DoubleClickEvent& e) override {
		if (setter)
			setter(defaultValue);
	}
};


struct SettingsChoice : widget::OpaqueWidget {
	std::vector<std::string> options;
	std::function<int()> getSelected;
	std::function<void(int)> onSelect;
	mutable CachedText mSelectedLabelCache;

	SettingsChoice() {
		box.size = math::Vec(240.f, 26.f);
	}

	/** Sizes the control to fit its longest option in the current language. */
	void fitWidth() {
		if (!APP || !APP->window)
			return;
		float maxText = 0.f;
		for (const std::string& option : options)
			maxText = std::max(maxText, measureText(APP->window->vg, option, 12.f, FONT_MEDIUM));
		box.size.x = math::clamp(maxText + 42.f, 180.f, 380.f);
	}

	void draw(const DrawArgs& args) override {
		const SettingsPalette& p = getPalette();
		bool hover = APP->event->getHoveredWidget() == this || APP->event->getDraggedWidget() == this;
		drawControlBackground(args.vg, box.size.x, box.size.y, hover, p);

		int selected = getSelected ? getSelected() : -1;
		static const std::string empty;
		const std::string& rawLabel = (selected >= 0 && selected < (int) options.size()) ? options[selected] : empty;
		const std::string& label = mSelectedLabelCache.get(args.vg, rawLabel, 12.f, FONT_MEDIUM, box.size.x - 40.f);
		drawText(args.vg, label, 10.f, box.size.y * 0.5f, 12.f, FONT_MEDIUM, p.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

		NVGcolor arrowColor = p.muted;
		ui::drawIcon(args.vg, "chevron-down", math::Vec(box.size.x - 10.f - 12.f, (box.size.y - 12.f) * 0.5f), 12.f, arrowColor);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		e.consume(this);

		int current = getSelected ? getSelected() : -1;
		ui::Menu* menu = createMenu();
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0.f, box.size.y + 4.f));
		for (size_t i = 0; i < options.size(); i++) {
			int index = (int) i;
			menu->addChild(createCheckMenuItem(options[i], "",
				[=]() { return current == index; },
				[=]() {
					if (onSelect)
						onSelect(index);
				}
			));
		}
	}
};


struct SegmentedControl : widget::OpaqueWidget {
	std::vector<std::string> options;
	std::function<int()> getSelected;
	std::function<void(int)> onSelect;

	mutable std::vector<std::string> mMeasuredOptions;
	mutable std::vector<float> mSegmentWidths;
	mutable std::vector<CachedText> mLabelCaches;
	mutable float mTotalText = 0.f;
	mutable uint64_t mMeasureRevision = (uint64_t) -1;
	mutable bool mMeasureValid = false;

	SegmentedControl() {
		box.size = math::Vec(300.f, 26.f);
	}

	void ensureMeasurements(NVGcontext* vg) const {
		uint64_t revision = metricsRevision(vg);
		if (mMeasureValid && mMeasureRevision == revision && mMeasuredOptions == options)
			return;
		size_t n = options.size();
		mSegmentWidths.resize(n);
		mTotalText = 0.f;
		for (size_t i = 0; i < n; i++) {
			float textW = measureText(vg, options[i], 11.5f, FONT_MEDIUM);
			float width = std::max(56.f, textW + 20.f);
			mSegmentWidths[i] = width;
			mTotalText += width;
		}
		mMeasuredOptions = options;
		mLabelCaches.resize(n);
		mMeasureRevision = revision;
		mMeasureValid = true;
	}

	/** Sizes segments according to their translated labels. */
	void fitWidth() {
		if (!APP || !APP->window)
			return;
		mMeasureValid = false;
		float total = 4.f;
		for (const std::string& option : options) {
			float textW = measureText(APP->window->vg, option, 11.5f, FONT_MEDIUM);
			total += std::max(64.f, textW + 24.f);
		}
		box.size.x = math::clamp(total, 180.f, 420.f);
	}

	void draw(const DrawArgs& args) override {
		const SettingsPalette& p = getPalette();
		int selected = getSelected ? getSelected() : -1;
		int n = (int) options.size();
		if (n <= 0)
			return;
		ensureMeasurements(args.vg);

		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, 4.f);
		nvgFillColor(args.vg, p.controlBg);
		nvgFill(args.vg);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, p.controlBorder);
		nvgStroke(args.vg);

		// Use per-segment widths fitted to their labels so translations never overflow.
		float innerW = box.size.x - 4.f;
		float extra = std::max(0.f, innerW - mTotalText) / n;
		float x = 2.f;
		for (int i = 0; i < n; i++) {
			float segW = mSegmentWidths[i] + extra;
			bool isSelected = (i == selected);
			if (isSelected) {
				nvgBeginPath(args.vg);
				nvgRoundedRect(args.vg, x + 1.f, 2.5f, segW - 2.f, box.size.y - 5.f, 4.5f);
				nvgFillColor(args.vg, p.accent);
				nvgFill(args.vg);
			}
			NVGcolor color = isSelected ? p.accentText : p.muted;
			const std::string& label = mLabelCaches[i].get(args.vg, options[i], 11.5f, FONT_MEDIUM, segW - 8.f);
			drawText(args.vg, label, x + segW * 0.5f, box.size.y * 0.5f, 11.5f, FONT_MEDIUM, color, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			x += segW;
		}
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		int n = (int) options.size();
		if (n <= 0)
			return;
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		ensureMeasurements(vg);
		float innerW = box.size.x - 4.f;
		float extra = std::max(0.f, innerW - mTotalText) / n;
		float x = 2.f;
		int index = n - 1;
		for (int i = 0; i < n; i++) {
			float segW = mSegmentWidths[i] + extra;
			if (e.pos.x >= x && e.pos.x < x + segW) {
				index = i;
				break;
			}
			x += segW;
		}
		if (onSelect)
			onSelect(index);
		e.consume(this);
	}
};


struct SettingRow : widget::OpaqueWidget {
	std::string title;
	std::string subtitle;
	widget::Widget* control = NULL;
	float controlWidth = 240.f;
	float controlHeight = 26.f;
	float rowHeight = 42.f;

	mutable float mPreferredLabelWidth = 0.f;
	mutable uint64_t mPreferredLabelRevision = (uint64_t) -1;
	mutable std::string mMeasuredTitle;
	mutable std::string mMeasuredSubtitle;
	mutable CachedText mTitleCache;
	mutable CachedText mSubtitleCache;

	SettingRow(const std::string& title, const std::string& subtitle, widget::Widget* control, float controlWidth, float controlHeight, float rowHeight)
		: title(title), subtitle(subtitle), control(control), controlWidth(controlWidth), controlHeight(controlHeight), rowHeight(rowHeight) {
		if (control)
			addChild(control);
	}

	void invalidateLayout() {
		mPreferredLabelRevision = (uint64_t) -1;
		mTitleCache.invalidate();
		mSubtitleCache.invalidate();
		gSettingsStructureRevision++;
	}

	void step() override {
		if (control) {
			control->box.size = math::Vec(controlWidth, controlHeight);
			control->box.pos = math::Vec(box.size.x - controlWidth, (box.size.y - controlHeight) * 0.5f);
		}
		Widget::step();
	}

	float preferredLabelWidth(NVGcontext* vg) const {
		uint64_t revision = metricsRevision(vg);
		if (mPreferredLabelRevision == revision &&
			mMeasuredTitle == title &&
			mMeasuredSubtitle == subtitle)
			return mPreferredLabelWidth;
		float w = measureText(vg, title, 13.f, FONT_MEDIUM);
		if (!subtitle.empty())
			w = std::max(w, measureText(vg, subtitle, 11.f, FONT_REGULAR));
		mPreferredLabelWidth = w;
		mPreferredLabelRevision = revision;
		mMeasuredTitle = title;
		mMeasuredSubtitle = subtitle;
		return w;
	}

	void draw(const DrawArgs& args) override {
		const SettingsPalette& p = getPalette();
		float h = box.size.y;
		float maxLabelWidth = std::max(40.f, box.size.x - controlWidth - 24.f);
		if (subtitle.empty()) {
			const std::string& titleText = mTitleCache.get(args.vg, title, 13.f, FONT_MEDIUM, maxLabelWidth);
			drawText(args.vg, titleText, 0.f, h * 0.5f, 13.f, FONT_MEDIUM, p.text);
		}
		else {
			const std::string& titleText = mTitleCache.get(args.vg, title, 13.f, FONT_MEDIUM, maxLabelWidth);
			const std::string& subtitleText = mSubtitleCache.get(args.vg, subtitle, 11.f, FONT_REGULAR, maxLabelWidth);
			drawText(args.vg, titleText, 0.f, h * 0.5f - 7.f, 13.f, FONT_MEDIUM, p.text);
			drawText(args.vg, subtitleText, 0.f, h * 0.5f + 8.f, 11.f, FONT_REGULAR, p.muted);
		}
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, 0.f, h - 0.5f);
		nvgLineTo(args.vg, box.size.x, h - 0.5f);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, p.separator);
		nvgStroke(args.vg);
		Widget::draw(args);
	}
};


struct SettingsPage : widget::Widget {
	struct ExtraWidget {
		widget::Widget* widget = NULL;
		std::function<float()> height;
	};
	std::string title;
	std::string subtitle;
	std::vector<SettingRow*> rows;
	std::vector<ExtraWidget> extraWidgets;

	mutable float mPreferredRowWidth = 0.f;
	mutable uint64_t mPreferredRowWidthRevision = (uint64_t) -1;
	mutable uint64_t mPreferredRowWidthStructure = (uint64_t) -1;
	mutable float mPreferredHeight = 0.f;
	mutable uint64_t mPreferredHeightStructure = (uint64_t) -1;
	mutable CachedText mTitleCache;
	mutable CachedText mSubtitleCache;

	void invalidateLayout() {
		mPreferredRowWidthRevision = (uint64_t) -1;
		mPreferredHeightStructure = (uint64_t) -1;
		mTitleCache.invalidate();
		mSubtitleCache.invalidate();
		gSettingsStructureRevision++;
	}

	void addRow(SettingRow* row) {
		rows.push_back(row);
		addChild(row);
		invalidateLayout();
	}

	void addExtraWidget(widget::Widget* widget, std::function<float()> height) {
		ExtraWidget extra;
		extra.widget = widget;
		extra.height = height;
		extraWidgets.push_back(extra);
		addChild(widget);
		invalidateLayout();
	}

	void step() override {
		float y = 78.f;
		float width = std::max(0.f, box.size.x - 56.f);
		for (SettingRow* row : rows) {
			row->box.pos = math::Vec(28.f, y);
			row->box.size = math::Vec(width, row->rowHeight);
			y += row->rowHeight;
		}
		for (ExtraWidget& extra : extraWidgets) {
			if (!extra.widget)
				continue;
			float h = extra.height ? extra.height() : extra.widget->box.size.y;
			extra.widget->box.pos = math::Vec(28.f, y);
			extra.widget->box.size = math::Vec(width, h);
			y += h;
		}
		Widget::step();
	}

	virtual float preferredRowWidth(NVGcontext* vg) const {
		uint64_t revision = metricsRevision(vg);
		uint64_t structure = gSettingsStructureRevision;
		if (mPreferredRowWidthRevision == revision && mPreferredRowWidthStructure == structure)
			return mPreferredRowWidth;
		float w = 0.f;
		for (SettingRow* row : rows) {
			float labelW = row->preferredLabelWidth(vg);
			w = std::max(w, labelW + 24.f + row->controlWidth);
		}
		mPreferredRowWidth = w;
		mPreferredRowWidthRevision = revision;
		mPreferredRowWidthStructure = structure;
		return w;
	}

	virtual float preferredHeight() const {
		uint64_t structure = gSettingsStructureRevision;
		if (mPreferredHeightStructure == structure)
			return mPreferredHeight;
		float y = 66.f;
		for (SettingRow* row : rows)
			y += row->rowHeight;
		for (const ExtraWidget& extra : extraWidgets) {
			if (extra.height)
				y += extra.height();
			else if (extra.widget)
				y += extra.widget->box.size.y;
		}
		mPreferredHeight = y + 12.f;
		mPreferredHeightStructure = structure;
		return mPreferredHeight;
	}

	void draw(const DrawArgs& args) override {
		const SettingsPalette& p = getPalette();
		float maxTextWidth = std::max(40.f, box.size.x - 56.f);
		const std::string& titleText = mTitleCache.get(args.vg, title, 19.f, FONT_SEMIBOLD, maxTextWidth);
		const std::string& subtitleText = mSubtitleCache.get(args.vg, subtitle, 11.5f, FONT_REGULAR, maxTextWidth);
		drawText(args.vg, titleText, 28.f, 30.f, 19.f, FONT_SEMIBOLD, p.text);
		drawText(args.vg, subtitleText, 28.f, 53.f, 11.5f, FONT_REGULAR, p.muted);
		nvgSave(args.vg);
		nvgScissor(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		Widget::draw(args);
		nvgRestore(args.vg);
	}
};


////////////////////
// Panel
////////////////////


static const int kPageCount = 6;
static const char* kPageIcons[kPageCount] = {"palette", "sliders-horizontal", "crosshair", "cpu", "settings", "library"};
static const char* kPageTitleKeys[kPageCount] = {"MenuBar.view.appearance", "Settings.interface", "MenuBar.view.navigation", "Settings.engine", "MenuBar.view.modules", "Settings.library"};


struct SettingsPanel : widget::OpaqueWidget {
	int page = 0;
	std::vector<SettingsPage*> pages;
	float sidebarWidth = 190.f;
	float headerHeight = 52.f;

	std::string mHeaderTitle;
	std::string mCategoryLabels[kPageCount];
	uint64_t mCategoryLabelsRevision = (uint64_t) -1;
	mutable CachedText mSidebarLabelCaches[kPageCount];

	bool mMeasureValid = false;
	uint64_t mMeasureRevision = (uint64_t) -1;
	uint64_t mMeasureStructure = (uint64_t) -1;
	float mMaxRowWidth = 0.f;
	float mMaxPageHeight = 0.f;

	SettingsPanel(int initialPage = 0) : page(initialPage) {
		pages.resize(kPageCount);
	}

	void addPage(int index, SettingsPage* p) {
		pages[index] = p;
		addChild(p);
		p->visible = (index == page);
		gSettingsStructureRevision++;
	}

	void ensureTranslatedLabels(NVGcontext* vg) {
		uint64_t revision = metricsRevision(vg);
		if (mCategoryLabelsRevision == revision)
			return;
		mHeaderTitle = string::translate("Settings.title");
		for (int i = 0; i < kPageCount; i++)
			mCategoryLabels[i] = string::translate(kPageTitleKeys[i]);
		mCategoryLabelsRevision = revision;
	}

	void setPage(int index) {
		page = (int) math::clamp(index, 0, (int) pages.size() - 1);
		for (size_t i = 0; i < pages.size(); i++) {
			if (pages[i])
				pages[i]->visible = ((int) i == page);
		}
	}

	math::Rect closeRect() const {
		return math::Rect(box.size.x - 16.f - 28.f, 16.f, 28.f, 28.f);
	}

	float sidebarItemStart() const {
		return headerHeight + 16.f;
	}

	float sidebarItemHeight() const {
		return 38.f;
	}

	float sidebarItemGap() const {
		return 6.f;
	}

	math::Rect sidebarItemRect(int index) const {
		float y = sidebarItemStart() + index * (sidebarItemHeight() + sidebarItemGap());
		return math::Rect(12.f, y, sidebarWidth - 24.f, sidebarItemHeight());
	}

	int sidebarItemAt(math::Vec pos) const {
		for (int i = 0; i < kPageCount; i++) {
			if (sidebarItemRect(i).contains(pos))
				return i;
		}
		return -1;
	}

	void close() {
		ui::MenuOverlay* overlay = getAncestorOfType<ui::MenuOverlay>();
		if (overlay)
			overlay->requestDelete();
	}

	void step() override {
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		uint64_t revision = metricsRevision(vg);
		uint64_t structure = gSettingsStructureRevision;
		if (!mMeasureValid || mMeasureRevision != revision || mMeasureStructure != structure) {
			ensureTranslatedLabels(vg);

			// Fit sidebar, panel width and height to the current language's labels.
			float maxCategoryLabel = 0.f;
			if (vg) {
				for (int i = 0; i < kPageCount; i++)
					maxCategoryLabel = std::max(maxCategoryLabel, measureText(vg, mCategoryLabels[i], 13.f, FONT_SEMIBOLD));
			}
			sidebarWidth = math::clamp(maxCategoryLabel + 62.f, 180.f, 280.f);

			float maxRowWidth = 0.f;
			float maxPageHeight = 0.f;
			for (SettingsPage* p : pages) {
				if (!p)
					continue;
				if (vg)
					maxRowWidth = std::max(maxRowWidth, p->preferredRowWidth(vg));
				maxPageHeight = std::max(maxPageHeight, p->preferredHeight());
			}
			mMaxRowWidth = maxRowWidth;
			mMaxPageHeight = maxPageHeight;
			mMeasureRevision = revision;
			mMeasureStructure = structure;
			mMeasureValid = true;
		}

		if (parent) {
			math::Vec parentSize = parent->box.size;
			float maxW = std::max(480.f, parentSize.x - 48.f);
			float maxH = std::max(360.f, parentSize.y - 48.f);
			float desiredW = sidebarWidth + 56.f + mMaxRowWidth;
			float desiredH = headerHeight + mMaxPageHeight;
			float capW = std::min(980.f, maxW);
			float capH = std::min(700.f, maxH);
			float w = std::max(std::min(desiredW, capW), std::min(620.f, capW));
			float h = std::max(std::min(desiredH, capH), std::min(460.f, capH));
			box.size = math::Vec(w, h);
			box.pos = math::Vec((parentSize.x - w) * 0.5f, (parentSize.y - h) * 0.5f);
		}

		for (SettingsPage* p : pages) {
			if (!p)
				continue;
			p->box.pos = math::Vec(sidebarWidth, headerHeight);
			p->box.size = math::Vec(std::max(0.f, box.size.x - sidebarWidth), std::max(0.f, box.size.y - headerHeight));
		}
		Widget::step();
	}

	void draw(const DrawArgs& args) override {
		const SettingsPalette& p = getPalette();
		NVGcontext* vg = args.vg;
		ensureTranslatedLabels(vg);

		// Panel shadow
		nvgBeginPath(vg);
		nvgRect(vg, -20.f, -10.f, box.size.x + 40.f, box.size.y + 40.f);
		NVGcolor shadow = theme::palette().shadow;
		nvgFillPaint(vg, nvgBoxGradient(vg, 0.f, 4.f, box.size.x, box.size.y, 16.f, 28.f, shadow, color::BLACK_TRANSPARENT));
		nvgFill(vg);

		// Panel body
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 0.f, 0.f, box.size.x, box.size.y, 6.f);
		nvgFillColor(vg, p.panel);
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.panelBorder);
		nvgStroke(vg);

		// Sidebar background
		nvgSave(vg);
		nvgScissor(vg, 0.f, 0.f, sidebarWidth, box.size.y);
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 0.f, 0.f, box.size.x, box.size.y, 6.f);
		nvgFillColor(vg, p.sidebar);
		nvgFill(vg);
		nvgRestore(vg);

		// Sidebar border
		nvgBeginPath(vg);
		nvgMoveTo(vg, sidebarWidth + 0.5f, 0.f);
		nvgLineTo(vg, sidebarWidth + 0.5f, box.size.y);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.sidebarBorder);
		nvgStroke(vg);

		// Header
		drawText(vg, mHeaderTitle, 24.f, headerHeight * 0.5f, 17.f, FONT_SEMIBOLD, p.text);
		nvgBeginPath(vg);
		nvgMoveTo(vg, sidebarWidth, headerHeight + 0.5f);
		nvgLineTo(vg, box.size.x - 16.f, headerHeight + 0.5f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.headerBorder);
		nvgStroke(vg);

		math::Vec mouse = APP->scene ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);

		// Close button
		math::Rect cr = closeRect();
		bool closeHover = cr.contains(mouse);
		if (closeHover) {
			nvgBeginPath(vg);
			nvgRoundedRect(vg, cr.pos.x, cr.pos.y, cr.size.x, cr.size.y, 7.f);
			nvgFillColor(vg, p.closeHover);
			nvgFill(vg);
		}
		ui::drawIcon(vg, "x", math::Vec(cr.pos.x + 7.f, cr.pos.y + 7.f), 14.f, closeHover ? p.text : p.muted);

		// Sidebar items
		for (int i = 0; i < kPageCount; i++) {
			math::Rect r = sidebarItemRect(i);
			bool active = (i == page);
			bool hover = r.contains(mouse);
			if (active) {
				nvgBeginPath(vg);
				nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 4.f);
				nvgFillColor(vg, p.accentSoft);
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgRoundedRect(vg, r.pos.x, r.pos.y + 9.f, 3.f, r.size.y - 18.f, 1.5f);
				nvgFillColor(vg, p.accent);
				nvgFill(vg);
			}
			else if (hover) {
				nvgBeginPath(vg);
				nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 4.f);
				nvgFillColor(vg, p.closeHover);
				nvgFill(vg);
			}
			NVGcolor color = active ? p.text : p.muted;
			int labelWeight = active ? FONT_SEMIBOLD : FONT_MEDIUM;
			ui::drawIcon(vg, kPageIcons[i], math::Vec(r.pos.x + 12.f, r.pos.y + (r.size.y - 16.f) * 0.5f), 16.f, color);
			const std::string& label = mSidebarLabelCaches[i].get(vg, mCategoryLabels[i], 13.f, labelWeight, r.size.x - 48.f);
			drawText(vg, label, r.pos.x + 38.f, r.pos.y + r.size.y * 0.5f, 13.f, labelWeight, color);
		}

		Widget::draw(args);
	}

	void onButton(const ButtonEvent& e) override {
		OpaqueWidget::onButton(e);
		if (e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (e.isConsumed() && e.getTarget() != this)
			return;

		if (closeRect().contains(e.pos)) {
			close();
			return;
		}
		int item = sidebarItemAt(e.pos);
		if (item >= 0) {
			setPage(item);
			return;
		}
	}
};


struct SettingsOverlay : ui::MenuOverlay {
	SettingsPanel* panel = NULL;
	SettingsAdapter* adapter = NULL;

	SettingsOverlay(int page = 0, SettingsAdapter* adapter_ = NULL) {
		bgColor = getPalette().overlay;
		adapter = adapter_ ? adapter_ : new GlobalSettingsAdapter;
		panel = new SettingsPanel(page);
		addChild(panel);
	}

	~SettingsOverlay() {
		if (adapter) {
			adapter->save();
			delete adapter;
		}
	}

	void step() override {
		bgColor = getPalette().overlay;
		MenuOverlay::step();
	}
};


////////////////////
// Content
////////////////////


static ToggleSwitch* makeToggle(SettingsAdapter* adapter, bool (SettingsAdapter::*getter)() const, void (SettingsAdapter::*setter)(bool),
                                std::function<void(bool)> onChange = std::function<void(bool)>()) {
	ToggleSwitch* t = new ToggleSwitch;
	t->getter = [adapter, getter]() { return (adapter->*getter)(); };
	t->setter = [adapter, setter](bool v) { (adapter->*setter)(v); };
	t->onChange = onChange;
	return t;
}

static SettingsSlider* makePercentSlider(SettingsAdapter* adapter, float (SettingsAdapter::*getter)() const, void (SettingsAdapter::*setter)(float),
                                         float defaultValue) {
	SettingsSlider* s = new SettingsSlider;
	s->getter = [adapter, getter]() { return (adapter->*getter)(); };
	s->setter = [adapter, setter](float v) { (adapter->*setter)(math::clamp(v, 0.f, 1.f)); };
	s->minValue = 0.f;
	s->maxValue = 1.f;
	s->defaultValue = defaultValue;
	s->formatter = [](float v) { return string::f("%.0f%%", v * 100.f); };
	return s;
}

static SettingRow* row(const std::string& titleKey, const std::string& descKey, widget::Widget* control, float controlWidth, float controlHeight, float rowHeight) {
	return new SettingRow(string::translate(titleKey), descKey.empty() ? "" : string::translate(descKey), control, controlWidth, controlHeight, rowHeight);
}

/** Flat editor for the cable color palette. All color editing lives here so
the toolbar swatch and View menu only need a quick picker.
*/
struct CableColorsEditor : widget::OpaqueWidget {
	static const int kMaxVisibleRows = 5;
	SettingsAdapter* adapter = NULL;
	float headerH = 24.f;
	float rowH = 34.f;
	float footerH = 44.f;
	float scroll = 0.f;

	explicit CableColorsEditor(SettingsAdapter* adapter_) : adapter(adapter_) {}

	int count() const {
		return (int) adapter->getCableColors().size();
	}

	int visibleRows() const {
		return std::max(1, std::min(count(), kMaxVisibleRows));
	}

	float preferredHeight() const {
		return headerH + visibleRows() * rowH + footerH + 8.f;
	}

	math::Rect cardRect() const {
		float listH = visibleRows() * rowH;
		return math::Rect(0.f, headerH, box.size.x, listH + footerH);
	}

	math::Rect rowRect(int index) const {
		math::Rect card = cardRect();
		float y = card.pos.y + index * rowH - scroll;
		return math::Rect(card.pos.x, y, card.size.x, rowH);
	}

	math::Rect swatchRect(int index) const {
		math::Rect r = rowRect(index);
		return math::Rect(r.pos.x + 14.f, r.pos.y + (rowH - 18.f) * 0.5f, 18.f, 18.f);
	}

	math::Rect labelRect(int index) const {
		math::Rect r = rowRect(index);
		math::Rect sw = swatchRect(index);
		math::Rect up;
		computeRowButtons(index, NULL, &up, NULL, NULL);
		float x = sw.pos.x + sw.size.x + 10.f;
		return math::Rect(x, r.pos.y, std::max(10.f, up.pos.x - 8.f - x), rowH);
	}

	void computeRowButtons(int index, math::Rect* up, math::Rect* down, math::Rect* edit, math::Rect* del) const {
		math::Rect card = cardRect();
		math::Rect r = rowRect(index);
		float right = card.pos.x + card.size.x - 16.f;
		if (del) {
			*del = math::Rect(right - 28.f, r.pos.y + 3.f, 28.f, 28.f);
		}
		right -= 32.f;
		if (edit) {
			*edit = math::Rect(right - 28.f, r.pos.y + 3.f, 28.f, 28.f);
		}
		right -= 32.f;
		if (down) {
			*down = math::Rect(right - 28.f, r.pos.y + 3.f, 28.f, 28.f);
		}
		right -= 32.f;
		if (up) {
			*up = math::Rect(right - 28.f, r.pos.y + 3.f, 28.f, 28.f);
		}
	}

	math::Rect addButtonRect(NVGcontext* vg) const {
		math::Rect card = cardRect();
		float w = settingsButtonWidth(vg, string::translate("Toolbar.addColor"), "plus");
		float listH = visibleRows() * rowH;
		return math::Rect(card.pos.x + 14.f, card.pos.y + listH + (footerH - 30.f) * 0.5f, w, 30.f);
	}

	math::Rect restoreButtonRect(NVGcontext* vg) const {
		math::Rect card = cardRect();
		float w = settingsButtonWidth(vg, string::translate("MenuBar.view.cableColors.restoreFactory"), "rotate-ccw");
		float listH = visibleRows() * rowH;
		return math::Rect(card.pos.x + card.size.x - 14.f - w, card.pos.y + listH + (footerH - 30.f) * 0.5f, w, 30.f);
	}

	void notifyChanged() {
		gSettingsStructureRevision++;
	}

	void clampScroll() {
		float listH = visibleRows() * rowH;
		float maxScroll = std::max(0.f, count() * rowH - listH);
		scroll = math::clamp(scroll, 0.f, maxScroll);
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		float listH = visibleRows() * rowH;
		float maxScroll = std::max(0.f, count() * rowH - listH);
		if (maxScroll > 0.f) {
			scroll = math::clamp(scroll - e.scrollDelta.y, 0.f, maxScroll);
			e.consume(this);
		}
	}

	void drawIconButton(NVGcontext* vg, const math::Rect& r, const std::string& icon, bool hover, bool disabled, bool danger = false) const {
		const SettingsPalette& p = getPalette();
		if (hover && !disabled) {
			nvgBeginPath(vg);
			nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 5.f);
			nvgFillColor(vg, p.controlHover);
			nvgFill(vg);
		}
		NVGcolor fg = disabled ? color::alpha(p.muted, 0.35f) : (danger && hover ? p.danger : (hover ? p.text : p.muted));
		ui::drawIcon(vg, icon, math::Vec(r.pos.x + (r.size.x - 14.f) * 0.5f, r.pos.y + (r.size.y - 14.f) * 0.5f), 14.f, fg);
	}

	void draw(const DrawArgs& args) override {
		const SettingsPalette& p = getPalette();
		NVGcontext* vg = args.vg;
		math::Vec mouse = (APP && APP->scene) ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);
		auto hovered = [&](const math::Rect& r) {
			return r.size.x > 0.f && r.size.y > 0.f && r.contains(mouse);
		};

		drawText(vg, string::translate("MenuBar.view.cableColors"), 0.f, 13.f, 11.f, FONT_SEMIBOLD, p.muted);

		math::Rect card = cardRect();
		drawSettingsCard(vg, card, p.card, p.separator);

		float listH = visibleRows() * rowH;
		std::vector<NVGcolor> colors = adapter->getCableColors();
		std::vector<std::string> labels = adapter->getCableLabels();
		nvgSave(vg);
		nvgScissor(vg, card.pos.x + 1.f, card.pos.y + 1.f, std::max(0.f, card.size.x - 2.f), std::max(0.f, listH - 1.f));
		int n = count();
		for (int i = 0; i < n; i++) {
			math::Rect r = rowRect(i);
			if (r.pos.y + r.size.y < card.pos.y || r.pos.y > card.pos.y + listH)
				continue;
			if (i > 0) {
				nvgBeginPath(vg);
				nvgMoveTo(vg, card.pos.x + 14.f, r.pos.y + 0.5f);
				nvgLineTo(vg, card.pos.x + card.size.x - 14.f, r.pos.y + 0.5f);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, p.separator);
				nvgStroke(vg);
			}
			math::Rect sw = swatchRect(i);
			bool swHover = hovered(sw) || hovered(labelRect(i));
			NVGcolor col = i < (int) colors.size() ? colors[i] : color::WHITE;
			nvgBeginPath(vg);
			nvgRoundedRect(vg, sw.pos.x, sw.pos.y, sw.size.x, sw.size.y, 5.f);
			nvgFillColor(vg, col);
			nvgFill(vg);
			nvgStrokeWidth(vg, swHover ? 1.5f : 1.f);
			nvgStrokeColor(vg, swHover ? p.accent : color::alpha(p.text, 0.35f));
			nvgStroke(vg);

			math::Rect lr = labelRect(i);
			bool placeholder = i >= (int) labels.size() || labels[i].empty();
			std::string label = placeholder ? string::f("Color #%d", i + 1) : labels[i];
			NVGcolor labelColor = placeholder ? p.muted : p.text;
			const std::string& labelText = ellipsizeToWidth(vg, label, 12.5f, FONT_MEDIUM, lr.size.x);
			drawText(vg, labelText, lr.pos.x, lr.pos.y + rowH * 0.5f, 12.5f, FONT_MEDIUM, labelColor);

			math::Rect up, down, edit, del;
			computeRowButtons(i, &up, &down, &edit, &del);
			drawIconButton(vg, up, "arrow-up", hovered(up), i == 0);
			drawIconButton(vg, down, "arrow-down", hovered(down), i + 1 >= n);
			drawIconButton(vg, edit, "pencil", hovered(edit), false);
			drawIconButton(vg, del, "trash-2", hovered(del), n <= 1, true);
		}
		nvgRestore(vg);

		if (n > kMaxVisibleRows) {
			float maxScroll = std::max(1.f, n * rowH - listH);
			float trackX = card.pos.x + card.size.x - 7.f;
			float trackY = card.pos.y + 8.f;
			float trackH = std::max(4.f, listH - 16.f);
			nvgBeginPath(vg);
			nvgRoundedRect(vg, trackX, trackY, 3.f, trackH, 1.5f);
			nvgFillColor(vg, p.controlBg);
			nvgFill(vg);
			float thumbH = std::max(14.f, trackH * listH / (n * rowH));
			float thumbY = trackY + (trackH - thumbH) * math::clamp(scroll / maxScroll, 0.f, 1.f);
			nvgBeginPath(vg);
			nvgRoundedRect(vg, trackX, thumbY, 3.f, thumbH, 1.5f);
			nvgFillColor(vg, p.muted);
			nvgFill(vg);
		}

		// Footer
		nvgBeginPath(vg);
		nvgMoveTo(vg, card.pos.x + 14.f, card.pos.y + listH + 0.5f);
		nvgLineTo(vg, card.pos.x + card.size.x - 14.f, card.pos.y + listH + 0.5f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.separator);
		nvgStroke(vg);

		math::Rect addRect = addButtonRect(vg);
		drawSettingsButton(vg, addRect, string::translate("Toolbar.addColor"), "plus", BUTTON_SECONDARY, hovered(addRect), false, false);
		math::Rect restoreRect = restoreButtonRect(vg);
		drawSettingsButton(vg, restoreRect, string::translate("MenuBar.view.cableColors.restoreFactory"), "rotate-ccw", BUTTON_GHOST, hovered(restoreRect), false, n <= 0);

		Widget::draw(args);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (e.isConsumed())
			return;
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		math::Vec pos = e.pos;
		int n = count();
		math::Rect card = cardRect();
		float listH = visibleRows() * rowH;

		math::Rect addRect = addButtonRect(vg);
		math::Rect restoreRect = restoreButtonRect(vg);
		if (addRect.contains(pos)) {
			std::vector<NVGcolor> colors = adapter->getCableColors();
			NVGcolor initial = colors.empty() ? color::WHITE : colors.back();
			NVGcolor newColor;
			if (pickCableColor(initial, &newColor)) {
				adapter->addCableColor(newColor);
				notifyChanged();
				scroll = std::max(0.f, count() * rowH - visibleRows() * rowH);
			}
			e.consume(this);
			return;
		}
		if (restoreRect.contains(pos)) {
			if (osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, string::translate("MenuBar.view.cableColors.overwriteFactory").c_str())) {
				adapter->resetCables();
				scroll = 0.f;
				notifyChanged();
			}
			e.consume(this);
			return;
		}

		if (pos.y < card.pos.y || pos.y >= card.pos.y + listH)
			return;
		for (int i = 0; i < n; i++) {
			math::Rect r = rowRect(i);
			if (!r.contains(pos))
				continue;
			math::Rect up, down, edit, del;
			computeRowButtons(i, &up, &down, &edit, &del);
			if (swatchRect(i).contains(pos)) {
				std::vector<NVGcolor> colors = adapter->getCableColors();
				if (i < (int) colors.size()) {
					NVGcolor newColor;
					if (pickCableColor(colors[i], &newColor))
						adapter->setCableColor(i, newColor);
				}
				e.consume(this);
				return;
			}
			if (labelRect(i).contains(pos) || edit.contains(pos)) {
				std::vector<std::string> labels = adapter->getCableLabels();
				std::string current = (i < (int) labels.size()) ? labels[i] : "";
				char* s = osdialog_prompt(OSDIALOG_INFO, "", current.c_str());
				if (s) {
					adapter->setCableLabel(i, s);
					free(s);
				}
				e.consume(this);
				return;
			}
			if (up.contains(pos) && i > 0) {
				adapter->swapCableColors(i, i - 1);
				e.consume(this);
				return;
			}
			if (down.contains(pos) && i + 1 < n) {
				adapter->swapCableColors(i, i + 1);
				e.consume(this);
				return;
			}
			if (del.contains(pos) && n > 1) {
				adapter->removeCableColor(i);
				notifyChanged();
				clampScroll();
				e.consume(this);
				return;
			}
			e.consume(this);
			return;
		}
	}
};


static void buildAppearancePage(SettingsPage* page, SettingsAdapter* adapter) {
	page->title = string::translate("MenuBar.view.appearance");
	page->subtitle = string::translate("Settings.appearance.desc");

	// UI theme
	SegmentedControl* theme = new SegmentedControl;
	std::vector<std::string> themes = {"dark", "light", "hcdark"};
	std::vector<std::string> themeLabels = {
		string::translate("MenuBar.view.appearance.dark"),
		string::translate("MenuBar.view.appearance.light"),
		string::translate("MenuBar.view.appearance.hcdark"),
	};
	theme->options = themeLabels;
	theme->fitWidth();
	theme->getSelected = [adapter, themes]() -> int {
		std::string current = adapter->getUiTheme();
		for (size_t i = 0; i < themes.size(); i++) {
			if (current == themes[i])
				return (int) i;
		}
		return -1;
	};
	theme->onSelect = [adapter, themes](int i) {
		if (i < 0 || i >= (int) themes.size())
			return;
		adapter->setUiTheme(themes[i]);
		ui::refreshTheme();
	};
	page->addRow(row("MenuBar.view.uiTheme", "Settings.uiTheme.desc", theme, theme->box.size.x, 26.f, 34.f));

	page->addRow(row("MenuBar.view.preferDarkPanels", "Settings.preferDarkPanels.desc",
		makeToggle(adapter, &SettingsAdapter::getPreferDarkPanels, &SettingsAdapter::setPreferDarkPanels), 42.f, 22.f, 34.f));
	page->addRow(row("MenuBar.view.showTooltips", "Settings.showTooltips.desc",
		makeToggle(adapter, &SettingsAdapter::getTooltips, &SettingsAdapter::setTooltips), 42.f, 22.f, 34.f));
	page->addRow(row("MenuBar.view.roomBrightness", "Settings.rackBrightness.desc",
		makePercentSlider(adapter, &SettingsAdapter::getRackBrightness, &SettingsAdapter::setRackBrightness, 1.f), 240.f, 34.f, 40.f));
	page->addRow(row("MenuBar.view.lightBloom", "Settings.haloBrightness.desc",
		makePercentSlider(adapter, &SettingsAdapter::getHaloBrightness, &SettingsAdapter::setHaloBrightness, 0.25f), 240.f, 34.f, 40.f));
	page->addRow(row("MenuBar.view.cableOpacity", "Settings.cableOpacity.desc",
		makePercentSlider(adapter, &SettingsAdapter::getCableOpacity, &SettingsAdapter::setCableOpacity, 0.5f), 240.f, 34.f, 40.f));
	page->addRow(row("MenuBar.view.cableTension", "Settings.cableTension.desc",
		makePercentSlider(adapter, &SettingsAdapter::getCableTension, &SettingsAdapter::setCableTension, 0.5f), 240.f, 34.f, 40.f));
	page->addRow(row("MenuBar.view.cableColors.autoRotate", "Settings.cableAutoRotate.desc",
		makeToggle(adapter, &SettingsAdapter::getCableAutoRotate, &SettingsAdapter::setCableAutoRotate), 42.f, 22.f, 34.f));

	CableColorsEditor* colors = new CableColorsEditor(adapter);
	page->addExtraWidget(colors, [colors]() { return colors->preferredHeight(); });
}

static void buildInterfacePage(SettingsPage* page, SettingsAdapter* adapter) {
	page->title = string::translate("Settings.interface");
	page->subtitle = string::translate("Settings.interface.desc");

	// Language
	SettingsChoice* language = new SettingsChoice;
	std::vector<std::string> languageCodes = string::getLanguages();
	std::vector<std::string> languageLabels;
	for (const std::string& code : languageCodes)
		languageLabels.push_back(string::translate("language", code));
	language->options = languageLabels;
	language->fitWidth();
	language->getSelected = [adapter, languageCodes]() -> int {
		std::string current = adapter->getLanguage();
		for (size_t i = 0; i < languageCodes.size(); i++) {
			if (current == languageCodes[i])
				return (int) i;
		}
		return -1;
	};
	language->onSelect = [adapter, languageCodes](int i) {
		if (i < 0 || i >= (int) languageCodes.size())
			return;
		std::string lang = languageCodes[i];
		if (adapter->getLanguage() == lang)
			return;
		std::string oldLang = adapter->getLanguage();
		adapter->setLanguage(lang);
		std::string msg = string::f(string::translate("MenuBar.help.language.restart"), string::translate("language"));
		if (osdialog_message(OSDIALOG_INFO, OSDIALOG_OK_CANCEL, msg.c_str())) {
			APP->window->close();
			adapter->requestRestart();
		}
		else {
			adapter->setLanguage(oldLang);
		}
	};
	page->addRow(row("MenuBar.help.language", "Settings.language.desc", language, language->box.size.x, 26.f, 42.f));

	// Frame rate
	SettingsChoice* frameRate = new SettingsChoice;
	std::vector<float> frameRates;
	const float builtinRates[] = {24.f, 30.f, 48.f, 60.f, 90.f, 120.f, 144.f, 240.f};
	double monitorRate = APP->window ? APP->window->getMonitorRefreshRate() : 60.0;
	auto addFrameRate = [&](double rate) {
		if (!std::isfinite(rate) || rate < 1.0 || rate > 1000.0)
			return;
		for (float existing : frameRates) {
			if (std::fabs(existing - rate) < 0.5f)
				return;
		}
		frameRates.push_back((float) rate);
	};
	for (float rate : builtinRates)
		addFrameRate(rate);
	for (int i = 1; i <= 6; i++)
		addFrameRate(monitorRate / i);
	addFrameRate(adapter->getFrameRateLimit());
	std::sort(frameRates.begin(), frameRates.end());
	std::vector<std::string> frameRateLabels;
	for (float rate : frameRates)
		frameRateLabels.push_back(string::f("%.1f Hz", rate));
	frameRate->options = frameRateLabels;
	frameRate->fitWidth();
	frameRate->getSelected = [adapter, frameRates]() -> int {
		float current = adapter->getFrameRateLimit();
		for (size_t i = 0; i < frameRates.size(); i++) {
			if (std::fabs(current - frameRates[i]) < 0.5f)
				return (int) i;
		}
		return -1;
	};
	frameRate->onSelect = [adapter, frameRates](int i) {
		if (i >= 0 && i < (int) frameRates.size())
			adapter->setFrameRateLimit(frameRates[i]);
	};
	page->addRow(row("MenuBar.view.frameRate", "Settings.frameRate.desc", frameRate, frameRate->box.size.x, 26.f, 42.f));

	// UI scale
	SettingsChoice* pixelRatio = new SettingsChoice;
	std::vector<float> pixelRatios = {0.f, 1.f, 1.5f, 2.f, 2.5f, 3.f};
	std::vector<std::string> pixelRatioLabels;
	for (float ratio : pixelRatios)
		pixelRatioLabels.push_back(ratio == 0.f ? string::translate("MenuBar.view.pixelRatio.auto") : string::f("%.0f%%", ratio * 100.f));
	pixelRatio->options = pixelRatioLabels;
	pixelRatio->fitWidth();
	pixelRatio->getSelected = [adapter, pixelRatios]() -> int {
		float current = adapter->getPixelRatio();
		for (size_t i = 0; i < pixelRatios.size(); i++) {
			if (std::fabs(current - pixelRatios[i]) < 0.01f)
				return (int) i;
		}
		return -1;
	};
	pixelRatio->onSelect = [adapter, pixelRatios](int i) {
		if (i >= 0 && i < (int) pixelRatios.size())
			adapter->setPixelRatio(pixelRatios[i]);
	};
	page->addRow(row("MenuBar.view.pixelRatio", "Settings.pixelRatio.desc", pixelRatio, pixelRatio->box.size.x, 26.f, 42.f));

	// Knob mode
	SegmentedControl* knob = new SegmentedControl;
	std::vector<int> knobModes = {0, 2, 3};
	knob->options = {
		string::translate("MenuBar.view.knob.linear"),
		string::translate("MenuBar.view.knob.absRotary"),
		string::translate("MenuBar.view.knob.relRotary"),
	};
	knob->getSelected = [adapter, knobModes]() -> int {
		int current = (int) adapter->getKnobMode();
		for (size_t i = 0; i < knobModes.size(); i++) {
			if (current == knobModes[i])
				return (int) i;
		}
		return -1;
	};
	knob->onSelect = [adapter, knobModes](int i) {
		if (i >= 0 && i < (int) knobModes.size())
			adapter->setKnobMode((settings::KnobMode) knobModes[i]);
	};
	knob->fitWidth();
	page->addRow(row("MenuBar.view.knob", "Settings.knobMode.desc", knob, knob->box.size.x, 26.f, 42.f));

	page->addRow(row("MenuBar.view.knobScroll", "Settings.knobScroll.desc",
		makeToggle(adapter, &SettingsAdapter::getKnobScroll, &SettingsAdapter::setKnobScroll), 42.f, 22.f, 42.f));

	// Wheel sensitivity
	SettingsSlider* sensitivity = new SettingsSlider;
	sensitivity->getter = [adapter]() { return adapter->getKnobScrollSensitivity(); };
	sensitivity->setter = [adapter](float v) { adapter->setKnobScrollSensitivity(math::clamp(v, 1e-4f, 1e-2f)); };
	sensitivity->minValue = 1e-4f;
	sensitivity->maxValue = 1e-2f;
	sensitivity->defaultValue = 1e-3f;
	sensitivity->logarithmic = true;
	sensitivity->formatter = [](float v) { return string::f("%.2f×", v / 1e-3f); };
	page->addRow(row("MenuBar.view.wheelSensitivity", "Settings.wheelSensitivity.desc", sensitivity, 240.f, 34.f, 52.f));

	page->addRow(row("MenuBar.view.lockCursor", "Settings.cursorLock.desc",
		makeToggle(adapter, &SettingsAdapter::getAllowCursorLock, &SettingsAdapter::setAllowCursorLock), 42.f, 22.f, 42.f));
}

static void buildNavigationPage(SettingsPage* page, SettingsAdapter* adapter) {
	page->title = string::translate("MenuBar.view.navigation");
	page->subtitle = string::translate("Settings.navigation.desc");

	auto navToggle = [adapter](bool nav::Settings::*field) -> ToggleSwitch* {
		ToggleSwitch* t = new ToggleSwitch;
		t->getter = [adapter, field]() {
			nav::Settings s = adapter->getNavigation();
			return s.*field;
		};
		t->setter = [adapter, field](bool v) {
			nav::Settings s = adapter->getNavigation();
			s.*field = v;
			nav::markCustom(s);
			adapter->setNavigation(s);
		};
		return t;
	};

	// Profile
	SegmentedControl* profile = new SegmentedControl;
	profile->options = {
		string::translate("Settings.navigation.profile.rack"),
		string::translate("Settings.navigation.profile.design"),
		string::translate("Settings.navigation.profile.custom"),
	};
	profile->getSelected = [adapter]() -> int { return (int) adapter->getNavigation().preset; };
	profile->onSelect = [adapter](int i) {
		nav::Settings s = adapter->getNavigation();
		nav::applyPreset(s, i);
		adapter->setNavigation(s);
	};
	profile->fitWidth();
	page->addRow(row("Settings.navigation.profile", "Settings.navigation.profile.desc", profile, profile->box.size.x, 26.f, 48.f));

	// Mouse wheel mode
	SegmentedControl* wheel = new SegmentedControl;
	wheel->options = {
		string::f(string::translate("MenuBar.view.mouseWheelZoom.scroll"), RACK_MOD_CTRL_NAME),
		string::f(string::translate("MenuBar.view.mouseWheelZoom.zoom"), RACK_MOD_CTRL_NAME),
	};
	wheel->getSelected = [adapter]() -> int {
		return adapter->getNavigation().wheelMode == nav::WHEEL_ZOOM ? 1 : 0;
	};
	wheel->onSelect = [adapter](int i) {
		nav::Settings s = adapter->getNavigation();
		s.wheelMode = (i == 1) ? nav::WHEEL_ZOOM : nav::WHEEL_PAN;
		nav::markCustom(s);
		adapter->setNavigation(s);
	};
	wheel->fitWidth();
	page->addRow(row("MenuBar.view.mouseWheelZoom", "Settings.mouseWheelZoom.desc", wheel, wheel->box.size.x, 26.f, 42.f));

	page->addRow(row("MenuBar.view.invertZoom", "Settings.navigation.invertZoom.desc", navToggle(&nav::Settings::invertZoom), 42.f, 22.f, 34.f));

	// Zoom pivot
	SegmentedControl* pivot = new SegmentedControl;
	pivot->options = {
		string::translate("Settings.navigation.zoomPivot.pointer"),
		string::translate("Settings.navigation.zoomPivot.center"),
	};
	pivot->getSelected = [adapter]() -> int {
		return adapter->getNavigation().zoomPivot == nav::PIVOT_CENTER ? 1 : 0;
	};
	pivot->onSelect = [adapter](int i) {
		nav::Settings s = adapter->getNavigation();
		s.zoomPivot = (i == 1) ? nav::PIVOT_CENTER : nav::PIVOT_POINTER;
		nav::markCustom(s);
		adapter->setNavigation(s);
	};
	pivot->fitWidth();
	page->addRow(row("Settings.navigation.zoomPivot", "Settings.navigation.zoomPivot.desc", pivot, pivot->box.size.x, 26.f, 42.f));

	// Pan gestures
	page->addRow(row("Settings.navigation.panMiddle", "Settings.navigation.panMiddle.desc", navToggle(&nav::Settings::panMiddleDrag), 42.f, 22.f, 34.f));
	page->addRow(row("Settings.navigation.panRight", "Settings.navigation.panRight.desc", navToggle(&nav::Settings::panRightDrag), 42.f, 22.f, 34.f));
	page->addRow(row("Settings.navigation.panSpace", "Settings.navigation.panSpace.desc", navToggle(&nav::Settings::panSpaceDrag), 42.f, 22.f, 34.f));
	page->addRow(row("Settings.navigation.handTool", "Settings.navigation.handTool.desc", navToggle(&nav::Settings::handTool), 42.f, 22.f, 34.f));
	page->addRow(row("Settings.navigation.arrowPan", "Settings.navigation.arrowPan.desc", navToggle(&nav::Settings::arrowPan), 42.f, 22.f, 34.f));

	// Keyboard shortcuts
	page->addRow(row("Settings.navigation.shortcutsRack", "Settings.navigation.shortcutsRack.desc", navToggle(&nav::Settings::shortcutsRack), 42.f, 22.f, 34.f));
	page->addRow(row("Settings.navigation.shortcutsDesign", "Settings.navigation.shortcutsDesign.desc", navToggle(&nav::Settings::shortcutsDesign), 42.f, 22.f, 34.f));

	// Zoom range
	SegmentedControl* range = new SegmentedControl;
	range->options = {
		string::translate("Settings.navigation.zoomRange.standard"),
		string::translate("Settings.navigation.zoomRange.wide"),
	};
	range->getSelected = [adapter]() -> int { return adapter->getNavigation().zoomRangeWide ? 1 : 0; };
	range->onSelect = [adapter](int i) {
		nav::Settings s = adapter->getNavigation();
		s.zoomRangeWide = (i == 1);
		nav::markCustom(s);
		adapter->setNavigation(s);
	};
	range->fitWidth();
	page->addRow(row("Settings.navigation.zoomRange", "Settings.navigation.zoomRange.desc", range, range->box.size.x, 26.f, 42.f));
}

static void buildEnginePage(SettingsPage* page, SettingsAdapter* adapter) {
	page->title = string::translate("Settings.engine");
	page->subtitle = string::translate("Settings.engine.desc");

	// Sample rate
	SettingsChoice* sampleRate = new SettingsChoice;
	std::vector<float> sampleRates;
	std::vector<std::string> sampleRateLabels;
	sampleRates.push_back(0.f);
	sampleRateLabels.push_back(string::translate("MenuBar.engine.sampleRate.auto"));
	for (int i = -2; i <= 4; i++) {
		for (int j = 0; j < 2; j++) {
			float oversample = std::pow(2.f, i);
			float rate = (j == 0 ? 44100.f : 48000.f) * oversample;
			std::string label = string::f("%g kHz", rate / 1000.f);
			if (oversample > 1.f)
				label += string::f(" (%.0fx)", oversample);
			else if (oversample < 1.f)
				label += string::f(" (1/%.0fx)", 1.f / oversample);
			sampleRates.push_back(rate);
			sampleRateLabels.push_back(label);
		}
	}
	sampleRate->options = sampleRateLabels;
	sampleRate->fitWidth();
	sampleRate->getSelected = [adapter, sampleRates]() -> int {
		float current = adapter->getSampleRate();
		for (size_t i = 0; i < sampleRates.size(); i++) {
			if (std::fabs(current - sampleRates[i]) < 0.5f)
				return (int) i;
		}
		return -1;
	};
	sampleRate->onSelect = [adapter, sampleRates](int i) {
		if (i >= 0 && i < (int) sampleRates.size())
			adapter->setSampleRate(sampleRates[i]);
	};
	page->addRow(row("MenuBar.engine.sampleRate", "Settings.sampleRate.desc", sampleRate, sampleRate->box.size.x, 26.f, 42.f));

	// Threads
	int logicalCores = std::max(2, system::getLogicalCoreCount());
	int recommendedThreads = std::max(1, logicalCores / 2);
	SettingsSlider* threads = new SettingsSlider;
	threads->getter = [adapter]() { return (float) adapter->getThreadCount(); };
	threads->setter = [adapter](float v) { adapter->setThreadCount((int) std::round(v)); };
	threads->minValue = 1.f;
	threads->maxValue = (float) logicalCores;
	threads->defaultValue = (float) recommendedThreads;
	threads->step = 1.f;
	threads->formatter = [=](float v) {
		int n = (int) std::round(v);
		if (n == recommendedThreads)
			return string::f("%d %s", n, string::translate("MenuBar.engine.threads.most"));
		return string::f("%d", n);
	};
	page->addRow(row("MenuBar.engine.threads", "Settings.threads.desc", threads, 240.f, 34.f, 52.f));

	page->addRow(row("MenuBar.engine.cpuMeter", "Settings.cpuMeter.desc",
		makeToggle(adapter, &SettingsAdapter::getCpuMeter, &SettingsAdapter::setCpuMeter), 42.f, 22.f, 42.f));
}

static void buildModulesPage(SettingsPage* page, SettingsAdapter* adapter) {
	page->title = string::translate("MenuBar.view.modules");
	page->subtitle = string::translate("Settings.modules.desc");

	page->addRow(row("MenuBar.view.lockModules", "Settings.lockModules.desc",
		makeToggle(adapter, &SettingsAdapter::getLockModules, &SettingsAdapter::setLockModules), 42.f, 22.f, 34.f));
	page->addRow(row("MenuBar.view.squeezeModules", "Settings.squeezeModules.desc",
		makeToggle(adapter, &SettingsAdapter::getSqueezeModules, &SettingsAdapter::setSqueezeModules), 42.f, 22.f, 34.f));
	page->addRow(row("Settings.mcpServer", "Settings.mcpServer.desc",
		makeToggle(adapter, &SettingsAdapter::getMcpEnabled, &SettingsAdapter::setMcpEnabled), 42.f, 22.f, 34.f));
}


////////////////////
// Library page
////////////////////


enum ProviderBodyKind {
	PROVIDER_BODY_DISABLED,
	PROVIDER_BODY_DEV_MODE,
	PROVIDER_BODY_LOGIN,
	PROVIDER_BODY_SIGNED_IN,
	PROVIDER_BODY_STATUS,
	PROVIDER_BODY_EDIT,
};

enum SettingsTone {
	TONE_MUTED,
	TONE_ACCENT,
	TONE_SUCCESS,
	TONE_DANGER,
};

struct LibraryProviderLayout {
	math::Rect card;
	math::Rect iconRect;
	math::Rect toggle;
	math::Rect loginButton;
	math::Rect registerButton;
	math::Rect loginMessageRect;
	math::Rect browseButton;
	math::Rect accountButton;
	math::Rect logoutButton;
	math::Rect editButton;
	math::Rect removeButton;
	math::Rect saveButton;
	math::Rect cancelButton;
	float nameX = 0.f;
	float headerCenterY = 0.f;
	float urlCenterY = 0.f;
	float bodyTop = 0.f;
	float bodyX = 0.f;
	float bodyW = 0.f;
	float statusCenterY = 0.f;
	float statusMaxWidth = 0.f;
	float editSeparatorY = 0.f;
	float editErrorY = 0.f;
	int bodyKind = PROVIDER_BODY_STATUS;
	int statusTone = TONE_MUTED;
	int loginMessageTone = TONE_MUTED;
	std::string statusText;
	std::string loginMessage;
	bool loginWide = false;
};

struct LibraryUpdateLayout {
	std::string providerId;
	std::string slug;
	std::string changelogUrl;
	math::Rect updateButton;
	math::Rect changelogButton;
	std::string detailText;
	std::string statusText;
	int statusTone = TONE_MUTED;
	float textMaxWidth = 0.f;
};

struct LibraryContentView : widget::OpaqueWidget {
	SettingsAdapter* adapter = NULL;
	bool addFormOpen = false;
	std::string editingProviderId;
	std::string addFormError;
	std::string editFormError;
	std::string loginFormError;
	bool wasLoggedIn = false;
	widget::Widget* pendingFocus = NULL;
	ui::ScrollWidget* scroll = NULL;
	SettingsTextField* lastSelectedField = NULL;
	std::string observedLoginEmail;
	std::string observedLoginPassword;

	// Current snapshots refreshed in step().
	std::vector<settings::LibraryProvider> providers;
	std::vector<library::UpdateInfo> updates;
	std::map<std::string, library::ProviderStatus> statuses;

	// Layout results cached for drawing and hit-testing.
	math::Rect addProviderButton;
	math::Rect addFormCard;
	math::Rect addSaveButton;
	math::Rect addCancelButton;
	float addFormTitleY = 0.f;
	float addFormHintY = 0.f;
	float addFormErrorY = 0.f;
	float providersHeaderY = 0.f;
	std::map<std::string, LibraryProviderLayout> providerLayouts;

	float updatesHeaderY = 0.f;
	math::Rect checkButton;
	math::Rect updateAllButton;
	bool updateAllVisible = false;
	bool checkEnabled = false;
	bool updateAllEnabled = false;
	math::Rect restartBanner;
	math::Rect restartButton;
	float restartTextY = 0.f;
	bool restartButtonVisible = false;
	math::Rect updatesProgressRect;
	math::Rect updatesEmptyRect;
	math::Rect updatesListRect;
	std::map<std::string, LibraryUpdateLayout> updateLayouts;

	// Form fields.
	std::map<SettingsTextField*, bool> fieldStaged;
	SettingsTextField* loginEmailField = NULL;
	SettingsTextField* loginPasswordField = NULL;
	SettingsTextField* addNameField = NULL;
	SettingsTextField* addUrlField = NULL;
	SettingsTextField* addTokenField = NULL;
	SettingsTextField* editNameField = NULL;
	SettingsTextField* editUrlField = NULL;
	SettingsTextField* editTokenField = NULL;

	explicit LibraryContentView(SettingsAdapter* adapter_) : adapter(adapter_) {
		loginEmailField = new SettingsTextField;
		loginEmailField->placeholder = string::translate("MenuBar.library.email");
		loginPasswordField = new SettingsTextField;
		loginPasswordField->placeholder = string::translate("MenuBar.library.password");
		loginPasswordField->password = true;
		loginEmailField->nextField = loginPasswordField;
		loginEmailField->prevField = loginPasswordField;
		loginPasswordField->prevField = loginEmailField;
		loginPasswordField->nextField = loginEmailField;
		loginEmailField->onEnter = [this]() {
			pendingFocus = loginPasswordField;
		};
		loginPasswordField->onEnter = [this]() {
			submitLogin();
		};
		addChild(loginEmailField);
		addChild(loginPasswordField);
		loginEmailField->hide();
		loginPasswordField->hide();

		addNameField = new SettingsTextField;
		addNameField->placeholder = string::translate("Settings.library.namePlaceholder");
		addUrlField = new SettingsTextField;
		addUrlField->placeholder = string::translate("Settings.library.urlPlaceholder");
		addTokenField = new SettingsTextField;
		addTokenField->placeholder = string::translate("Settings.library.tokenPlaceholder");
		addTokenField->password = true;
		addNameField->nextField = addUrlField;
		addNameField->prevField = addTokenField;
		addUrlField->prevField = addNameField;
		addUrlField->nextField = addTokenField;
		addTokenField->prevField = addUrlField;
		addTokenField->nextField = addNameField;
		addNameField->onEnter = [this]() {
			pendingFocus = addUrlField;
		};
		addUrlField->onEnter = [this]() {
			pendingFocus = addTokenField;
		};
		addTokenField->onEnter = [this]() {
			submitAddProvider();
		};
		addChild(addNameField);
		addChild(addUrlField);
		addChild(addTokenField);
		addNameField->hide();
		addUrlField->hide();
		addTokenField->hide();

		editNameField = new SettingsTextField;
		editNameField->placeholder = string::translate("Settings.library.namePlaceholder");
		editUrlField = new SettingsTextField;
		editUrlField->placeholder = string::translate("Settings.library.urlPlaceholder");
		editTokenField = new SettingsTextField;
		editTokenField->placeholder = string::translate("Settings.library.tokenPlaceholder");
		editTokenField->password = true;
		editNameField->nextField = editUrlField;
		editNameField->prevField = editTokenField;
		editUrlField->prevField = editNameField;
		editUrlField->nextField = editTokenField;
		editTokenField->prevField = editUrlField;
		editTokenField->nextField = editNameField;
		editNameField->onEnter = [this]() {
			pendingFocus = editUrlField;
		};
		editUrlField->onEnter = [this]() {
			pendingFocus = editTokenField;
		};
		editTokenField->onEnter = [this]() {
			submitEditProvider();
		};
		addChild(editNameField);
		addChild(editUrlField);
		addChild(editTokenField);
		editNameField->hide();
		editUrlField->hide();
		editTokenField->hide();

		wasLoggedIn = adapter->isLoggedIn();
	}

	void showField(SettingsTextField* field, bool show) {
		if (!field)
			return;
		if (show) {
			fieldStaged[field] = true;
			if (!field->visible)
				field->setVisible(true);
			return;
		}
		if (!field->visible)
			return;
		if (APP && APP->event && APP->event->selectedWidget == field)
			APP->event->setSelectedWidget(NULL);
		field->setVisible(false);
	}

	void finishFieldPass() {
		SettingsTextField* allFields[] = {
			loginEmailField, loginPasswordField,
			addNameField, addUrlField, addTokenField,
			editNameField, editUrlField, editTokenField,
		};
		for (SettingsTextField* field : allFields) {
			if (!field)
				continue;
			auto it = fieldStaged.find(field);
			if (it == fieldStaged.end() || !it->second)
				showField(field, false);
		}
	}

	void clearField(SettingsTextField* field, bool hide = true) {
		if (!field)
			return;
		if (hide)
			showField(field, false);
		field->text = "";
		field->cursor = 0;
		field->selection = 0;
	}

	void closeAddForm() {
		addFormOpen = false;
		addFormError = "";
		clearField(addNameField);
		clearField(addUrlField);
		clearField(addTokenField);
	}

	void openAddForm() {
		if (!addFormOpen) {
			cancelEditProvider();
			addFormOpen = true;
			addFormError = "";
			clearField(addNameField, false);
			clearField(addUrlField, false);
			clearField(addTokenField, false);
		}
		pendingFocus = addNameField;
	}

	void startEditProvider(const settings::LibraryProvider& provider) {
		if (provider.builtin || adapter->isLegacyProvider(provider.id))
			return;
		closeAddForm();
		editingProviderId = provider.id;
		editFormError = "";
		editNameField->setText(provider.name);
		editUrlField->setText(provider.url);
		editTokenField->setText(provider.token);
		pendingFocus = editNameField;
	}

	void cancelEditProvider() {
		editingProviderId = "";
		editFormError = "";
		clearField(editNameField);
		clearField(editUrlField);
		clearField(editTokenField);
	}

	static bool isValidProviderUrl(const std::string& raw) {
		size_t start = raw.find_first_not_of(" \t\r\n");
		if (start == std::string::npos)
			return false;
		size_t end = raw.find_last_not_of(" \t\r\n");
		std::string url = raw.substr(start, end - start + 1);
		std::string rest;
		if (string::startsWith(url, "https://"))
			rest = url.substr(8);
		else if (string::startsWith(url, "http://"))
			rest = url.substr(7);
		else
			return false;
		if (rest.empty())
			return false;
		for (char c : url) {
			if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
				return false;
		}
		return true;
	}

	void triggerProviderCheck(const std::string& providerId) {
		if (adapter->isDevMode() || providerId.empty())
			return;
		adapter->checkUpdatesAsync(providerId);
	}

	void submitAddProvider() {
		if (string::trim(addNameField->text).empty()) {
			addFormError = string::translate("Settings.library.errorName");
			pendingFocus = addNameField;
			return;
		}
		if (!isValidProviderUrl(addUrlField->text)) {
			addFormError = string::translate("Settings.library.errorUrl");
			pendingFocus = addUrlField;
			return;
		}
		addFormError = "";
		std::string id = adapter->addProvider(addNameField->text, addUrlField->text, addTokenField->text);
		if (id.empty()) {
			addFormError = string::translate("Settings.library.errorUrl");
			pendingFocus = addUrlField;
			return;
		}
		adapter->save();
		closeAddForm();
		triggerProviderCheck(id);
	}

	void submitEditProvider() {
		if (editingProviderId.empty())
			return;
		if (string::trim(editNameField->text).empty()) {
			editFormError = string::translate("Settings.library.errorName");
			pendingFocus = editNameField;
			return;
		}
		if (!isValidProviderUrl(editUrlField->text)) {
			editFormError = string::translate("Settings.library.errorUrl");
			pendingFocus = editUrlField;
			return;
		}
		editFormError = "";
		std::string id = editingProviderId;
		if (!adapter->updateProvider(id, editNameField->text, editUrlField->text, editTokenField->text)) {
			editFormError = string::translate("Settings.library.errorUrl");
			pendingFocus = editUrlField;
			return;
		}
		adapter->save();
		cancelEditProvider();
		triggerProviderCheck(id);
	}

	void submitLogin() {
		if (adapter->isLoggingIn())
			return;
		std::string email = string::trim(loginEmailField->text);
		std::string password = loginPasswordField->text;
		if (email.empty() || password.empty()) {
			loginFormError = string::translate("Settings.library.credentialsRequired");
			pendingFocus = email.empty() ? (widget::Widget*) loginEmailField : (widget::Widget*) loginPasswordField;
			return;
		}
		loginFormError = "";
		adapter->logInAsync(email, password);
	}

	void logoutVcv() {
		adapter->logOut();
		adapter->save();
		loginFormError = "";
		clearField(loginPasswordField);
	}

	void toggleProvider(const settings::LibraryProvider& provider, bool enabled) {
		adapter->setProviderEnabled(provider.id, enabled);
		adapter->save();
		if (enabled && !adapter->isDevMode() && (!provider.builtin || adapter->isLoggedIn()))
			triggerProviderCheck(provider.id);
	}

	void removeProvider(const settings::LibraryProvider& provider) {
		if (provider.builtin || adapter->isLegacyProvider(provider.id))
			return;
		std::string message = string::f(string::translate("Settings.library.removeConfirm"), provider.name.c_str());
		if (!osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, message.c_str()))
			return;
		adapter->removeProvider(provider.id);
		adapter->save();
		if (editingProviderId == provider.id)
			cancelEditProvider();
	}

	void checkNow() {
		if (adapter->isDevMode())
			return;
		adapter->checkUpdatesAsync("");
	}

	void updateAll() {
		if (adapter->isDevMode())
			return;
		adapter->syncUpdatesAsync();
	}

	void updateOne(const std::string& providerId, const std::string& slug) {
		if (adapter->isDevMode() || adapter->isSyncing())
			return;
		adapter->syncUpdateAsync(providerId, slug);
	}

	void restartNow() {
		if (adapter->isPlugin())
			return;
		APP->window->close();
		adapter->requestRestart();
	}

	void openUrl(const std::string& url) {
		if (!url.empty())
			system::openBrowser(url);
	}

	int updateCountForProvider(const std::string& providerId) const {
		int count = 0;
		for (const library::UpdateInfo& update : updates) {
			if (update.providerId == providerId && !update.downloaded)
				count++;
		}
		return count;
	}

	std::string providerName(const std::string& providerId) const {
		for (const settings::LibraryProvider& provider : providers) {
			if (provider.id == providerId)
				return provider.name;
		}
		return providerId;
	}

	static NVGcolor toneColor(int tone) {
		const SettingsPalette& p = getPalette();
		switch (tone) {
			case TONE_ACCENT: return p.accent;
			case TONE_SUCCESS: return nvgRGB(0x3c, 0xc2, 0x7a);
			case TONE_DANGER: return p.danger;
			default: return p.muted;
		}
	}

	std::string providerStatusText(const settings::LibraryProvider& provider, const library::ProviderStatus& status, int* toneOut) const {
		if (!provider.enabled) {
			*toneOut = TONE_MUTED;
			return string::translate("Settings.library.statusDisabled");
		}
		if (status.checking) {
			*toneOut = TONE_ACCENT;
			return string::translate("Settings.library.statusChecking");
		}
		if (status.checked && !status.success) {
			*toneOut = TONE_DANGER;
			return status.error.empty() ? string::translate("library.providerError") : status.error;
		}
		if (status.checked && status.success) {
			int count = updateCountForProvider(provider.id);
			if (count == 0) {
				*toneOut = TONE_SUCCESS;
				return string::translate("Settings.library.statusUpToDate");
			}
			*toneOut = TONE_ACCENT;
			if (count == 1)
				return string::translate("Settings.library.statusUpdatesOne");
			return string::f(string::translate("Settings.library.statusUpdatesMany"), count);
		}
		if (provider.builtin) {
			*toneOut = TONE_SUCCESS;
			return string::translate("Settings.library.statusSignedIn");
		}
		*toneOut = TONE_MUTED;
		return string::translate("Settings.library.statusIdle");
	}

	math::Rect placeButton(NVGcontext* vg, const std::string& text, const std::string& icon, float x, float y, float h, float minW = 0.f) {
		float w = settingsButtonWidth(vg, text, icon, minW);
		return math::Rect(x, y, w, h);
	}

	/** Lays out a provider add/edit form starting at startY. Returns the height from startY to the buttons bottom. */
	float layoutFormFields(NVGcontext* vg, float cardX, float cardW, float innerX, float innerW, float startY,
	                       SettingsTextField* nameField, SettingsTextField* urlField, SettingsTextField* tokenField,
	                       const std::string& error, const std::string& submitLabel,
	                       math::Rect& saveRect, math::Rect& cancelRect, float& errorY, bool withTitle, float& titleY) {
		const float pad = 14.f;
		float y = startY;
		if (withTitle) {
			titleY = y;
			y += 24.f;
		}
		bool wide = innerW >= 400.f;
		const float fieldH = 30.f;
		const float groupH = 46.f;
		auto place = [&](SettingsTextField* field, float x, float fy, float w) {
			field->box.pos = math::Vec(x, fy + 16.f);
			field->box.size = math::Vec(std::max(40.f, w), fieldH);
			showField(field, true);
		};
		if (wide) {
			float nameW = std::max(120.f, (innerW - 12.f) * 0.36f);
			float urlW = innerW - nameW - 12.f;
			place(nameField, innerX, y, nameW);
			place(urlField, innerX + nameW + 12.f, y, urlW);
			y += groupH + 8.f;
		}
		else {
			place(nameField, innerX, y, innerW);
			y += groupH + 8.f;
			place(urlField, innerX, y, innerW);
			y += groupH + 8.f;
		}
		place(tokenField, innerX, y, innerW);
		y += groupH;
		if (!error.empty()) {
			y += 6.f;
			errorY = y;
			y += 18.f;
		}
		y += 4.f;
		float cancelW = settingsButtonWidth(vg, string::translate("Settings.library.cancel"));
		float saveW = settingsButtonWidth(vg, submitLabel);
		float right = cardX + cardW - pad;
		saveRect = math::Rect(right - saveW, y, saveW, 28.f);
		cancelRect = math::Rect(saveRect.pos.x - 8.f - cancelW, y, cancelW, 28.f);
		y += 28.f;
		return y - startY;
	}

	void layout(NVGcontext* vg) {
		fieldStaged.clear();
		providerLayouts.clear();
		updateLayouts.clear();
		addProviderButton = math::Rect();
		addFormCard = math::Rect();
		addSaveButton = math::Rect();
		addCancelButton = math::Rect();
		checkButton = math::Rect();
		updateAllButton = math::Rect();
		restartBanner = math::Rect();
		restartButton = math::Rect();
		updatesProgressRect = math::Rect();
		updatesEmptyRect = math::Rect();
		updatesListRect = math::Rect();

		float W = box.size.x;
		if (W <= 1.f) {
			finishFieldPass();
			box.size.y = 0.f;
			return;
		}
		const float pad = 14.f;
		const float gap = 10.f;
		float y = 0.f;

		// Providers section header
		providersHeaderY = y;
		std::string addProviderLabel = string::translate("Settings.library.addProvider");
		float addW = settingsButtonWidth(vg, addProviderLabel, "plus");
		float providersLabelW = measureText(vg, string::translate("Settings.library.providers"), 11.f, FONT_SEMIBOLD);
		bool stackProviderHeader = addW + providersLabelW + 16.f > W;
		if (stackProviderHeader) {
			float buttonW = std::min(addW, W);
			addProviderButton = math::Rect(W - buttonW, y + 20.f, buttonW, 28.f);
			y += 20.f + 28.f + 8.f;
		}
		else {
			addProviderButton = math::Rect(W - addW, y, addW, 28.f);
			y += 34.f;
		}

		// Add provider form
		if (addFormOpen) {
			addFormTitleY = y + pad;
			addFormHintY = addFormTitleY + 26.f;
			float fieldsTop = addFormTitleY + 40.f;
			float dummyTitleY = 0.f;
			float usedH = layoutFormFields(vg, 0.f, W, pad, W - pad * 2.f, fieldsTop, addNameField, addUrlField, addTokenField,
				addFormError, addProviderLabel, addSaveButton, addCancelButton, addFormErrorY, false, dummyTitleY);
			float cardH = (fieldsTop + usedH + pad) - y;
			addFormCard = math::Rect(0.f, y, W, cardH);
			y += cardH + gap;
		}

		bool loggedIn = adapter->isLoggedIn();
		std::string loginMessage = !loginFormError.empty() ? loginFormError : adapter->getLoginStatus();
		bool loggingIn = adapter->isLoggingIn();
		int loginMessageTone = loggingIn ? TONE_MUTED : TONE_DANGER;
		if (loginMessage.empty() && loggingIn)
			loginMessage = string::translate("library.loggingIn");

		for (const settings::LibraryProvider& provider : providers) {
			bool builtin = provider.builtin || adapter->isLegacyProvider(provider.id);
			bool editing = !builtin && editingProviderId == provider.id;
			auto stIt = statuses.find(provider.id);
			library::ProviderStatus status = (stIt != statuses.end()) ? stIt->second : library::ProviderStatus();

			LibraryProviderLayout pl;
			pl.card = math::Rect(0.f, y, W, 0.f);
			pl.headerCenterY = y + pad + 13.f;
			pl.iconRect = math::Rect(pad, y + pad, 26.f, 26.f);
			pl.nameX = pad + 26.f + 10.f;
			pl.urlCenterY = y + pad + 37.f;
			pl.bodyTop = y + pad + 49.f;
			pl.bodyX = pl.nameX;
			pl.bodyW = W - pad - pl.bodyX;
			pl.toggle = math::Rect(W - pad - 42.f, y + pad, 42.f, 26.f);
			if (pl.bodyW < 80.f)
				pl.bodyW = std::max(40.f, W - pad * 2.f);

			if (builtin && !provider.enabled) {
				pl.bodyKind = PROVIDER_BODY_DISABLED;
				pl.statusText = string::translate("Settings.library.statusDisabled");
				pl.statusTone = TONE_MUTED;
				pl.statusCenterY = pl.bodyTop + 10.f;
				pl.statusMaxWidth = pl.bodyW;
				y = pl.bodyTop + 20.f + pad;
			}
			else if (builtin && adapter->isDevMode()) {
				pl.bodyKind = PROVIDER_BODY_DEV_MODE;
				pl.statusText = string::translate("MenuBar.library.devMode");
				pl.statusTone = TONE_MUTED;
				pl.statusCenterY = pl.bodyTop + 10.f;
				pl.statusMaxWidth = pl.bodyW;
				y = pl.bodyTop + 20.f + pad;
			}
			else if (builtin && !loggedIn) {
				pl.bodyKind = PROVIDER_BODY_LOGIN;
				pl.loginMessage = loginMessage;
				pl.loginMessageTone = loginMessageTone;
				const float fieldH = 30.f;
				std::string loginLabel = string::translate("MenuBar.library.login");
				std::string registerLabel = string::translate("MenuBar.library.register");
				float loginW = settingsButtonWidth(vg, loginLabel, "", 78.f);
				float registerW = settingsButtonWidth(vg, registerLabel, "", 0.f);
				bool wide = pl.bodyW >= 390.f;
				pl.loginWide = wide;
				if (wide) {
					float emailW = std::max(140.f, (pl.bodyW - loginW - 16.f) * 0.55f);
					float passW = pl.bodyW - loginW - 16.f - emailW;
					if (passW < 110.f) {
						wide = false;
						pl.loginWide = false;
					}
					else {
						loginEmailField->box.pos = math::Vec(pl.bodyX, pl.bodyTop);
						loginEmailField->box.size = math::Vec(emailW, fieldH);
						loginPasswordField->box.pos = math::Vec(pl.bodyX + emailW + 8.f, pl.bodyTop);
						loginPasswordField->box.size = math::Vec(passW, fieldH);
						showField(loginEmailField, true);
						showField(loginPasswordField, true);
						pl.loginButton = math::Rect(pl.bodyX + pl.bodyW - loginW, pl.bodyTop, loginW, fieldH);
						float rowBY = pl.bodyTop + fieldH + 8.f;
						pl.registerButton = math::Rect(pl.bodyX + pl.bodyW - registerW, rowBY, registerW, 24.f);
						pl.loginMessageRect = math::Rect(pl.bodyX, rowBY, std::max(0.f, pl.bodyW - registerW - 12.f), 24.f);
					}
				}
				if (!wide) {
					loginEmailField->box.pos = math::Vec(pl.bodyX, pl.bodyTop);
					loginEmailField->box.size = math::Vec(pl.bodyW, fieldH);
					loginPasswordField->box.pos = math::Vec(pl.bodyX, pl.bodyTop + fieldH + 8.f);
					loginPasswordField->box.size = math::Vec(pl.bodyW, fieldH);
					showField(loginEmailField, true);
					showField(loginPasswordField, true);
					float btnY = pl.bodyTop + (fieldH + 8.f) * 2.f;
					pl.loginButton = math::Rect(pl.bodyX, btnY, pl.bodyW, fieldH);
					float rowBY = btnY + fieldH + 8.f;
					pl.registerButton = math::Rect(pl.bodyX, rowBY, pl.bodyW, 26.f);
					y = rowBY + 26.f;
					if (!pl.loginMessage.empty()) {
						pl.loginMessageRect = math::Rect(pl.bodyX, y + 6.f, pl.bodyW, 18.f);
						y += 24.f;
					}
					y += pad;
				}
				else {
					pl.loginMessageRect.pos.y = pl.bodyTop + fieldH + 8.f;
					y = pl.bodyTop + fieldH + 8.f + 24.f + pad;
				}
			}
			else if (builtin) {
				pl.bodyKind = PROVIDER_BODY_SIGNED_IN;
				pl.statusText = providerStatusText(provider, status, &pl.statusTone);
				std::string browseLabel = string::translate("MenuBar.library.browse");
				std::string accountLabel = string::translate("MenuBar.library.account");
				std::string logoutLabel = string::translate("MenuBar.library.logOut");
				float browseW = settingsButtonWidth(vg, browseLabel);
				float accountW = settingsButtonWidth(vg, accountLabel);
				float logoutW = settingsButtonWidth(vg, logoutLabel);
				float totalW = browseW + accountW + logoutW + 16.f;
				bool sameRow = (pl.bodyW - totalW - 12.f) >= 120.f;
				if (sameRow) {
					float bx = W - pad - totalW;
					pl.browseButton = math::Rect(bx, pl.bodyTop, browseW, 28.f);
					pl.accountButton = math::Rect(bx + browseW + 8.f, pl.bodyTop, accountW, 28.f);
					pl.logoutButton = math::Rect(bx + browseW + 8.f + accountW + 8.f, pl.bodyTop, logoutW, 28.f);
					pl.statusCenterY = pl.bodyTop + 14.f;
					pl.statusMaxWidth = std::max(0.f, W - pad - totalW - 12.f - pl.bodyX - 14.f);
					y = pl.bodyTop + 28.f + pad;
				}
				else {
					pl.statusCenterY = pl.bodyTop + 10.f;
					pl.statusMaxWidth = pl.bodyW;
					struct ActionButton {
						float width;
						math::Rect* rect;
					};
					ActionButton actions[] = {
						{browseW, &pl.browseButton},
						{accountW, &pl.accountButton},
						{logoutW, &pl.logoutButton},
					};
					float rowY = pl.bodyTop + 26.f;
					size_t index = 0;
					while (index < 3) {
						size_t start = index;
						float rowW = 0.f;
						while (index < 3) {
							float w = actions[index].width;
							float nextW = rowW == 0.f ? w : rowW + 8.f + w;
							if (rowW > 0.f && nextW > pl.bodyW)
								break;
							rowW = nextW;
							index++;
						}
						float bx = std::max(pad, W - pad - rowW);
						for (size_t j = start; j < index; j++) {
							*actions[j].rect = math::Rect(bx, rowY, actions[j].width, 28.f);
							bx += actions[j].width + 8.f;
						}
						rowY += 28.f;
						if (index < 3)
							rowY += 6.f;
					}
					y = rowY + pad;
				}
			}
			else if (editing) {
				pl.bodyKind = PROVIDER_BODY_EDIT;
				pl.editSeparatorY = pl.bodyTop - 6.f;
				std::string saveLabel = string::translate("Settings.library.save");
				float formH = layoutFormFields(vg, 0.f, W, pl.bodyX, pl.bodyW, pl.bodyTop,
					editNameField, editUrlField, editTokenField, editFormError, saveLabel,
					pl.saveButton, pl.cancelButton, pl.editErrorY, false, pl.editSeparatorY);
				y = pl.bodyTop + formH + pad;
			}
			else {
				pl.bodyKind = PROVIDER_BODY_STATUS;
				pl.statusText = providerStatusText(provider, status, &pl.statusTone);
				std::string editLabel = string::translate("Settings.library.edit");
				std::string removeLabel = string::translate("Settings.library.remove");
				float editW = settingsButtonWidth(vg, editLabel);
				float removeW = settingsButtonWidth(vg, removeLabel);
				float totalW = editW + removeW + 6.f;
				bool sameRow = (pl.bodyW - totalW - 12.f) >= 120.f;
				if (sameRow) {
					float bx = W - pad - totalW;
					pl.editButton = math::Rect(bx, pl.bodyTop, editW, 26.f);
					pl.removeButton = math::Rect(bx + editW + 6.f, pl.bodyTop, removeW, 26.f);
					pl.statusCenterY = pl.bodyTop + 13.f;
					pl.statusMaxWidth = std::max(0.f, W - pad - totalW - 12.f - pl.bodyX - 14.f);
					y = pl.bodyTop + 28.f + pad;
				}
				else {
					pl.statusCenterY = pl.bodyTop + 10.f;
					pl.statusMaxWidth = pl.bodyW;
					struct ActionButton {
						float width;
						math::Rect* rect;
					};
					ActionButton actions[] = {
						{editW, &pl.editButton},
						{removeW, &pl.removeButton},
					};
					float rowY = pl.bodyTop + 26.f;
					size_t index = 0;
					while (index < 2) {
						size_t start = index;
						float rowW = 0.f;
						while (index < 2) {
							float w = actions[index].width;
							float nextW = rowW == 0.f ? w : rowW + 6.f + w;
							if (rowW > 0.f && nextW > pl.bodyW)
								break;
							rowW = nextW;
							index++;
						}
						float bx = std::max(pad, W - pad - rowW);
						for (size_t j = start; j < index; j++) {
							*actions[j].rect = math::Rect(bx, rowY, actions[j].width, 26.f);
							bx += actions[j].width + 6.f;
						}
						rowY += 26.f;
						if (index < 2)
							rowY += 6.f;
					}
					y = rowY + pad;
				}
			}

			pl.card.size.y = y - pl.card.pos.y;
			providerLayouts[provider.id] = pl;
			y += gap;
		}

		// Reconcile add/check states with current provider list.
		bool anyEnabled = false;
		bool anyChecking = false;
		bool anyEligible = false;
		for (const settings::LibraryProvider& provider : providers) {
			auto stIt = statuses.find(provider.id);
			bool checking = stIt != statuses.end() && stIt->second.checking;
			if (provider.enabled) {
				anyEnabled = true;
				if (checking)
					anyChecking = true;
				if (!provider.builtin || !provider.token.empty())
					anyEligible = true;
			}
		}
		bool syncing = adapter->isSyncing();
		bool hasPendingUpdates = false;
		for (const library::UpdateInfo& update : updates) {
			if (!update.downloaded && update.minRackVersion.empty())
				hasPendingUpdates = true;
		}
		bool devMode = adapter->isDevMode();

		y += 8.f;
		updatesHeaderY = y;
		std::string checkLabel = string::translate("Settings.library.checkNow");
		std::string updateAllLabel = string::translate("Settings.library.updateAll");
		float checkW = settingsButtonWidth(vg, checkLabel, "refresh-cw");
		float updateAllW = settingsButtonWidth(vg, updateAllLabel);
		updateAllVisible = hasPendingUpdates;
		updateAllEnabled = !devMode && !syncing && !anyChecking && hasPendingUpdates;
		checkEnabled = !devMode && !syncing && !anyChecking && anyEnabled && anyEligible;
		float totalActionsW = checkW + (updateAllVisible ? updateAllW + 8.f : 0.f);
		float updatesLabelW = measureText(vg, string::translate("Settings.library.updates"), 11.f, FONT_SEMIBOLD);
		bool stackActions = totalActionsW + updatesLabelW + 16.f > W;
		if (stackActions) {
			float rowY = updatesHeaderY + 22.f;
			float cw = std::min(checkW, W);
			checkButton = math::Rect(W - cw, rowY, cw, 28.f);
			rowY += 28.f;
			if (updateAllVisible) {
				rowY += 6.f;
				float uw = std::min(updateAllW, W);
				updateAllButton = math::Rect(W - uw, rowY, uw, 28.f);
				rowY += 28.f;
			}
			y = rowY + 12.f;
		}
		else {
			float actionRight = W;
			if (updateAllVisible) {
				updateAllButton = math::Rect(actionRight - updateAllW, y, updateAllW, 28.f);
				actionRight -= updateAllW + 8.f;
			}
			checkButton = math::Rect(actionRight - checkW, y, checkW, 28.f);
			y += 28.f + 12.f;
		}

		// Restart banner
		restartButtonVisible = false;
		restartTextY = 0.f;
		if (adapter->hasDownloadedUpdates()) {
			bool stacked = !adapter->isPlugin() && W < 460.f;
			float bannerH = stacked ? 82.f : 46.f;
			restartBanner = math::Rect(0.f, y, W, bannerH);
			restartTextY = y + (stacked ? 18.f : bannerH * 0.5f);
			if (!adapter->isPlugin()) {
				restartButtonVisible = true;
				float restartW = settingsButtonWidth(vg, string::translate("Settings.library.restartNow"));
				float buttonY = stacked ? y + 44.f : y + 9.f;
				restartButton = math::Rect(W - pad - restartW, buttonY, restartW, 28.f);
			}
			y += bannerH + 8.f;
		}

		// Syncing progress
		if (syncing) {
			updatesProgressRect = math::Rect(0.f, y, W, 44.f);
			y += 44.f + 8.f;
		}

		// Updates list / empty state
		if (updates.empty()) {
			updatesEmptyRect = math::Rect(0.f, y, W, 44.f);
			y += 44.f;
		}
		else {
			const float rowH = 54.f;
			updatesListRect = math::Rect(0.f, y, W, rowH * updates.size());
			std::string updateLabel = string::translate("Settings.library.update");
			std::string changelogLabel = string::translate("MenuBar.library.changelog");
			float updateW = settingsButtonWidth(vg, updateLabel, "", 58.f);
			float changelogW = settingsButtonWidth(vg, changelogLabel, "", 0.f);
			float maxControlsW = std::max(80.f, W - pad * 2.f - 90.f);
			updateW = std::min(updateW, maxControlsW);
			bool showChangelog = (updateW + 8.f + changelogW) <= maxControlsW;
			for (size_t i = 0; i < updates.size(); i++) {
				const library::UpdateInfo& update = updates[i];
				float rowY = updatesListRect.pos.y + rowH * i;
				LibraryUpdateLayout ul;
				ul.providerId = update.providerId;
				ul.slug = update.slug;
				ul.changelogUrl = update.changelogUrl;
				std::string installedVersion;
				if (plugin::Plugin* p = plugin::getPlugin(update.slug))
					installedVersion = p->version;
				ul.detailText = providerName(update.providerId) + "  ·  ";
				if (!installedVersion.empty())
					ul.detailText += installedVersion + " → ";
				ul.detailText += update.version;
				bool eligible = update.minRackVersion.empty() && !update.downloaded;
				float controlsLeft = W - pad;
				if (eligible) {
					ul.updateButton = math::Rect(W - pad - updateW, rowY + (rowH - 26.f) * 0.5f, updateW, 26.f);
					controlsLeft = ul.updateButton.pos.x;
					if (!update.changelogUrl.empty() && showChangelog) {
						ul.changelogButton = math::Rect(ul.updateButton.pos.x - 8.f - changelogW, ul.updateButton.pos.y, changelogW, 26.f);
						controlsLeft = ul.changelogButton.pos.x;
					}
				}
				else if (!update.minRackVersion.empty()) {
					ul.statusText = string::f(string::translate("MenuBar.library.requiresRack"), update.minRackVersion.c_str());
					ul.statusTone = TONE_MUTED;
				}
				else if (update.downloaded) {
					ul.statusText = string::translate("Settings.library.downloaded");
					ul.statusTone = TONE_SUCCESS;
				}
				if (!ul.statusText.empty()) {
					float statusW = measureText(vg, ul.statusText, 11.5f, FONT_MEDIUM);
					if (eligible)
						ul.textMaxWidth = std::max(60.f, controlsLeft - pad - 14.f - statusW - 16.f);
					else
						ul.textMaxWidth = std::max(60.f, W - pad * 2.f - statusW - 28.f);
				}
				else if (eligible) {
					ul.textMaxWidth = std::max(60.f, controlsLeft - pad - 28.f);
				}
				else {
					ul.textMaxWidth = std::max(60.f, W - pad * 2.f - 14.f);
				}
				updateLayouts[library::updateKey(update.providerId, update.slug)] = ul;
			}
			y += updatesListRect.size.y;
		}
		y += 8.f;
		box.size.y = y;
		finishFieldPass();
	}

	void step() override {
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		providers = adapter->getProviders();
		updates = adapter->getUpdates();
		std::sort(updates.begin(), updates.end(), [](const library::UpdateInfo& a, const library::UpdateInfo& b) {
			if (a.name != b.name)
				return a.name < b.name;
			return a.slug < b.slug;
		});
		statuses.clear();
		for (const settings::LibraryProvider& provider : providers)
			statuses[provider.id] = adapter->getProviderStatus(provider.id);
		if (!editingProviderId.empty()) {
			bool found = false;
			for (const settings::LibraryProvider& provider : providers) {
				if (provider.id == editingProviderId && !provider.builtin && !adapter->isLegacyProvider(provider.id)) {
					found = true;
					break;
				}
			}
			if (!found)
				cancelEditProvider();
		}
		bool loggedIn = adapter->isLoggedIn();
		if (loggedIn && !wasLoggedIn) {
			loginFormError = "";
			clearField(loginPasswordField);
		}
		wasLoggedIn = loggedIn;
		if (!loginFormError.empty() && !loginEmailField->text.empty() && !loginPasswordField->text.empty())
			loginFormError = "";
		std::string emailNow = loginEmailField->text;
		std::string passwordNow = loginPasswordField->text;
		if (emailNow != observedLoginEmail || passwordNow != observedLoginPassword) {
			if (!adapter->isLoggingIn() && !adapter->getLoginStatus().empty())
				adapter->clearLoginStatus();
			observedLoginEmail = emailNow;
			observedLoginPassword = passwordNow;
		}
		if (vg)
			layout(vg);
		if (pendingFocus) {
			if (pendingFocus->isVisible() && APP && APP->event)
				APP->event->setSelectedWidget(pendingFocus);
			pendingFocus = NULL;
		}
		SettingsTextField* selectedField = (APP && APP->event) ? dynamic_cast<SettingsTextField*>(APP->event->selectedWidget) : NULL;
		if (selectedField && selectedField != lastSelectedField && selectedField->isVisible() && scroll)
			scroll->scrollTo(selectedField->box);
		lastSelectedField = selectedField;
		Widget::step();
	}

	void drawProviderIcon(NVGcontext* vg, const LibraryProviderLayout& pl, const std::string& icon, bool disabled) {
		const SettingsPalette& p = getPalette();
		nvgBeginPath(vg);
		nvgRoundedRect(vg, pl.iconRect.pos.x, pl.iconRect.pos.y, pl.iconRect.size.x, pl.iconRect.size.y, 5.f);
		nvgFillColor(vg, p.accentSoft);
		nvgFill(vg);
		NVGcolor color = disabled ? color::alpha(p.muted, 0.7f) : p.text;
		ui::drawIcon(vg, icon, math::Vec(pl.iconRect.pos.x + 6.f, pl.iconRect.pos.y + 6.f), 14.f, color);
	}

	void drawFieldLabel(NVGcontext* vg, SettingsTextField* field, const std::string& label) {
		if (!field || !field->isVisible())
			return;
		const SettingsPalette& p = getPalette();
		drawText(vg, label, field->box.pos.x, field->box.pos.y - 8.f, 10.5f, FONT_REGULAR, p.muted);
	}

	std::string emptyUpdatesText(bool* upToDateOut) const {
		if (upToDateOut)
			*upToDateOut = false;
		if (adapter->isDevMode())
			return string::translate("MenuBar.library.devMode");
		bool anyChecking = false;
		bool anyEnabled = false;
		bool anyCustomEnabled = false;
		bool anySuccess = false;
		bool anyError = false;
		bool legacyEnabled = false;
		for (const settings::LibraryProvider& provider : providers) {
			if (!provider.enabled)
				continue;
			anyEnabled = true;
			if (!provider.builtin)
				anyCustomEnabled = true;
			else
				legacyEnabled = true;
			auto stIt = statuses.find(provider.id);
			if (stIt != statuses.end()) {
				if (stIt->second.checking)
					anyChecking = true;
				if (stIt->second.checked && stIt->second.success)
					anySuccess = true;
				if (stIt->second.checked && !stIt->second.success)
					anyError = true;
			}
		}
		if (anyChecking)
			return string::translate("Settings.library.statusChecking");
		if (!anyEnabled)
			return string::translate("Settings.library.noProvidersEnabled");
		if (legacyEnabled && !adapter->isLoggedIn() && !anyCustomEnabled)
			return string::translate("Settings.library.signInHint");
		if (anySuccess && !anyError) {
			if (upToDateOut)
				*upToDateOut = true;
			return string::translate("Settings.library.noUpdates");
		}
		return string::translate("Settings.library.emptyHint");
	}

	void draw(const DrawArgs& args) override {
		const SettingsPalette& p = getPalette();
		NVGcontext* vg = args.vg;
		math::Vec mouse = (APP && APP->scene) ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);
		auto hovered = [&](const math::Rect& r) {
			return r.size.x > 0.f && r.size.y > 0.f && r.contains(mouse);
		};

		// Providers header
		drawText(vg, string::translate("Settings.library.providers"), 0.f, providersHeaderY + 14.f, 11.f, FONT_SEMIBOLD, p.muted);
		drawSettingsButton(vg, addProviderButton, string::translate("Settings.library.addProvider"), "plus", BUTTON_SECONDARY, hovered(addProviderButton), false, false);

		// Add provider form
		if (addFormOpen) {
			drawSettingsCard(vg, addFormCard, p.card, color::alpha(p.accent, 0.55f));
			drawText(vg, string::translate("Settings.library.addProvider"), addFormCard.pos.x + 14.f, addFormTitleY + 8.f, 13.f, FONT_SEMIBOLD, p.text);
			drawTruncatedText(vg, string::translate("Settings.library.providerHint"), addFormCard.pos.x + 14.f, addFormHintY, 11.f, FONT_REGULAR, p.muted, addFormCard.size.x - 28.f);
			drawFieldLabel(vg, addNameField, string::translate("Settings.library.name"));
			drawFieldLabel(vg, addUrlField, string::translate("Settings.library.url"));
			drawFieldLabel(vg, addTokenField, string::translate("Settings.library.tokenOptional"));
			if (!addFormError.empty())
				drawTruncatedText(vg, addFormError, addFormCard.pos.x + 14.f, addFormErrorY + 9.f, 11.f, FONT_REGULAR, p.danger, addFormCard.size.x - 28.f);
			drawSettingsButton(vg, addSaveButton, string::translate("Settings.library.addProvider"), "", BUTTON_PRIMARY, hovered(addSaveButton), false, false);
			drawSettingsButton(vg, addCancelButton, string::translate("Settings.library.cancel"), "", BUTTON_SECONDARY, hovered(addCancelButton), false, false);
		}

		// Provider cards
		bool loggingIn = adapter->isLoggingIn();
		for (const settings::LibraryProvider& provider : providers) {
			auto layoutIt = providerLayouts.find(provider.id);
			if (layoutIt == providerLayouts.end())
				continue;
			const LibraryProviderLayout& pl = layoutIt->second;
			bool builtin = provider.builtin || adapter->isLegacyProvider(provider.id);
			bool disabled = !provider.enabled;
			NVGcolor cardBorder = pl.bodyKind == PROVIDER_BODY_EDIT ? color::alpha(p.accent, 0.55f) : p.separator;
			drawSettingsCard(vg, pl.card, p.card, cardBorder);
			drawProviderIcon(vg, pl, builtin ? "library" : "boxes", disabled);

			// Name + built-in badge
			std::string badgeText = builtin ? string::translate("Settings.library.builtin") : "";
			float bw = builtin ? badgeWidth(vg, badgeText) : 0.f;
			float maxNameW = pl.toggle.pos.x - pl.nameX - 12.f - (builtin ? bw + 8.f : 0.f);
			std::string nameText = ellipsizeToWidth(vg, provider.name, 13.5f, FONT_SEMIBOLD, std::max(20.f, maxNameW));
			NVGcolor nameColor = disabled ? color::alpha(p.text, 0.65f) : p.text;
			drawText(vg, nameText, pl.nameX, pl.headerCenterY, 13.5f, FONT_SEMIBOLD, nameColor);
			if (builtin) {
				float nameW = measureText(vg, nameText, 13.5f, FONT_SEMIBOLD);
				drawBadge(vg, badgeText, pl.nameX + nameW + 8.f, pl.headerCenterY);
			}
			drawTruncatedText(vg, provider.url, pl.nameX, pl.urlCenterY, 11.f, FONT_REGULAR, p.muted, std::max(20.f, pl.card.pos.x + pl.card.size.x - 14.f - pl.nameX));
			drawSettingsToggle(vg, pl.toggle, provider.enabled, hovered(pl.toggle), false);

			if (pl.bodyKind == PROVIDER_BODY_DISABLED) {
				drawStatusDot(vg, pl.bodyX + 3.5f, pl.statusCenterY, p.muted);
				drawTruncatedText(vg, string::translate("Settings.library.statusDisabled"), pl.bodyX + 14.f, pl.statusCenterY, 12.f, FONT_REGULAR, p.muted, pl.statusMaxWidth);
			}
			else if (pl.bodyKind == PROVIDER_BODY_DEV_MODE) {
				drawTruncatedText(vg, string::translate("MenuBar.library.devMode"), pl.bodyX, pl.statusCenterY, 12.f, FONT_REGULAR, p.muted, pl.statusMaxWidth);
			}
			else if (pl.bodyKind == PROVIDER_BODY_LOGIN) {
				std::string loginLabel = string::translate("MenuBar.library.login");
				drawSettingsButton(vg, pl.loginButton, loginLabel, "", BUTTON_PRIMARY, hovered(pl.loginButton), false, loggingIn);
				drawSettingsButton(vg, pl.registerButton, string::translate("MenuBar.library.register"), "", BUTTON_GHOST, hovered(pl.registerButton), false, false);
				if (!pl.loginMessage.empty() && pl.loginMessageRect.size.x > 0.f) {
					drawTruncatedText(vg, pl.loginMessage, pl.loginMessageRect.pos.x, pl.loginMessageRect.pos.y + pl.loginMessageRect.size.y * 0.5f,
						11.f, FONT_REGULAR, toneColor(pl.loginMessageTone), pl.loginMessageRect.size.x);
				}
			}
			else if (pl.bodyKind == PROVIDER_BODY_SIGNED_IN || pl.bodyKind == PROVIDER_BODY_STATUS) {
				drawStatusDot(vg, pl.bodyX + 3.5f, pl.statusCenterY, toneColor(pl.statusTone));
				NVGcolor statusColor = pl.statusTone == TONE_DANGER ? p.danger : (pl.statusTone == TONE_MUTED ? p.muted : p.text);
				drawTruncatedText(vg, pl.statusText, pl.bodyX + 14.f, pl.statusCenterY, 12.f, FONT_REGULAR, statusColor, pl.statusMaxWidth);
				if (pl.bodyKind == PROVIDER_BODY_SIGNED_IN) {
					drawSettingsButton(vg, pl.browseButton, string::translate("MenuBar.library.browse"), "", BUTTON_SECONDARY, hovered(pl.browseButton), false, false);
					drawSettingsButton(vg, pl.accountButton, string::translate("MenuBar.library.account"), "", BUTTON_SECONDARY, hovered(pl.accountButton), false, false);
					drawSettingsButton(vg, pl.logoutButton, string::translate("MenuBar.library.logOut"), "", BUTTON_SECONDARY, hovered(pl.logoutButton), false, false);
				}
				else {
					drawSettingsButton(vg, pl.editButton, string::translate("Settings.library.edit"), "", BUTTON_SECONDARY, hovered(pl.editButton), false, false);
					drawSettingsButton(vg, pl.removeButton, string::translate("Settings.library.remove"), "", BUTTON_DANGER, hovered(pl.removeButton), false, false);
				}
			}
			else if (pl.bodyKind == PROVIDER_BODY_EDIT) {
				nvgBeginPath(vg);
				nvgMoveTo(vg, pl.bodyX, pl.editSeparatorY + 4.f);
				nvgLineTo(vg, pl.card.pos.x + pl.card.size.x - 14.f, pl.editSeparatorY + 4.f);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, p.separator);
				nvgStroke(vg);
				drawFieldLabel(vg, editNameField, string::translate("Settings.library.name"));
				drawFieldLabel(vg, editUrlField, string::translate("Settings.library.url"));
				drawFieldLabel(vg, editTokenField, string::translate("Settings.library.tokenOptional"));
				if (!editFormError.empty())
					drawTruncatedText(vg, editFormError, pl.bodyX, pl.editErrorY + 9.f, 11.f, FONT_REGULAR, p.danger, pl.bodyW);
				drawSettingsButton(vg, pl.saveButton, string::translate("Settings.library.save"), "", BUTTON_PRIMARY, hovered(pl.saveButton), false, false);
				drawSettingsButton(vg, pl.cancelButton, string::translate("Settings.library.cancel"), "", BUTTON_SECONDARY, hovered(pl.cancelButton), false, false);
			}
		}

		// Updates header
		drawText(vg, string::translate("Settings.library.updates"), 0.f, updatesHeaderY + 14.f, 11.f, FONT_SEMIBOLD, p.muted);
		drawSettingsButton(vg, checkButton, string::translate("Settings.library.checkNow"), "refresh-cw", BUTTON_SECONDARY, hovered(checkButton), false, !checkEnabled);
		if (updateAllVisible)
			drawSettingsButton(vg, updateAllButton, string::translate("Settings.library.updateAll"), "", BUTTON_PRIMARY, hovered(updateAllButton), false, !updateAllEnabled);

		// Restart banner
		if (restartBanner.size.x > 0.f) {
			drawSettingsCard(vg, restartBanner, color::alpha(p.accent, 0.10f), color::alpha(p.accent, 0.35f));
			std::string restartText = string::translate(adapter->isPlugin() ? "Settings.library.restartBannerDaw" : "Settings.library.restartBanner");
			float textMaxW = restartBanner.size.x - 28.f;
			if (restartButtonVisible && restartButton.pos.y < restartTextY + 12.f)
				textMaxW = std::max(80.f, restartButton.pos.x - 12.f - 14.f);
			drawTruncatedText(vg, restartText, 14.f, restartTextY, 12.f, FONT_MEDIUM, p.text, textMaxW);
			if (restartButtonVisible)
				drawSettingsButton(vg, restartButton, string::translate("Settings.library.restartNow"), "", BUTTON_PRIMARY, hovered(restartButton), false, false);
		}

		// Syncing progress
		bool syncing = adapter->isSyncing();
		if (syncing && updatesProgressRect.size.x > 0.f) {
			float progress = math::clamp(adapter->getUpdateProgress(), 0.f, 1.f);
			std::string slug = adapter->getUpdateSlug();
			std::string providerId = adapter->getUpdateProviderId();
			std::string pluginName = slug;
			for (const library::UpdateInfo& update : updates) {
				if (update.providerId == providerId && update.slug == slug) {
					pluginName = update.name;
					break;
				}
			}
			std::string label = pluginName.empty()
				? string::translate("MenuBar.library.updating")
				: string::f(string::translate("Settings.library.updatingPlugin"), pluginName.c_str());
			float cy = updatesProgressRect.pos.y + 10.f;
			drawTruncatedText(vg, label, 0.f, cy, 12.f, FONT_MEDIUM, p.text, updatesProgressRect.size.x - 60.f);
			drawText(vg, string::f("%.0f%%", progress * 100.f), updatesProgressRect.size.x, cy, 11.5f, FONT_MEDIUM, p.accent, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
			float barY = updatesProgressRect.pos.y + 26.f;
			float barW = updatesProgressRect.size.x;
			nvgBeginPath(vg);
			nvgRoundedRect(vg, 0.f, barY, barW, 4.f, 2.f);
			nvgFillColor(vg, p.controlBg);
			nvgFill(vg);
			if (progress > 0.f) {
				nvgBeginPath(vg);
				nvgRoundedRect(vg, 0.f, barY, std::max(4.f, barW * progress), 4.f, 2.f);
				nvgFillColor(vg, p.accent);
				nvgFill(vg);
			}
		}

		// Empty state
		if (updates.empty() && !syncing && updatesEmptyRect.size.x > 0.f) {
			drawSettingsCard(vg, updatesEmptyRect, p.card, p.separator);
			bool upToDate = false;
			std::string text = emptyUpdatesText(&upToDate);
			NVGcolor iconColor = upToDate ? nvgRGB(0x3c, 0xc2, 0x7a) : p.muted;
			ui::drawIcon(vg, upToDate ? "circle-check" : "library", math::Vec(14.f, updatesEmptyRect.pos.y + (updatesEmptyRect.size.y - 14.f) * 0.5f), 14.f, iconColor);
			drawTruncatedText(vg, text, 36.f, updatesEmptyRect.pos.y + updatesEmptyRect.size.y * 0.5f, 12.f, FONT_REGULAR, upToDate ? p.text : p.muted, updatesEmptyRect.size.x - 50.f);
		}

		// Updates list
		if (!updates.empty() && updatesListRect.size.x > 0.f) {
			drawSettingsCard(vg, updatesListRect, p.card, p.separator);
			const float rowH = 54.f;
			for (size_t i = 0; i < updates.size(); i++) {
				const library::UpdateInfo& update = updates[i];
				auto ulIt = updateLayouts.find(library::updateKey(update.providerId, update.slug));
				if (ulIt == updateLayouts.end())
					continue;
				const LibraryUpdateLayout& ul = ulIt->second;
				float rowY = updatesListRect.pos.y + rowH * i;
				if (i > 0) {
					nvgBeginPath(vg);
					nvgMoveTo(vg, 14.f, rowY + 0.5f);
					nvgLineTo(vg, updatesListRect.pos.x + updatesListRect.size.x - 14.f, rowY + 0.5f);
					nvgStrokeWidth(vg, 1.f);
					nvgStrokeColor(vg, p.separator);
					nvgStroke(vg);
				}
				drawTruncatedText(vg, update.name, 14.f, rowY + 19.f, 13.f, FONT_MEDIUM, p.text, ul.textMaxWidth);
				drawTruncatedText(vg, ul.detailText, 14.f, rowY + 37.f, 11.f, FONT_REGULAR, p.muted, ul.textMaxWidth);
				if (ul.updateButton.size.x > 0.f) {
					drawSettingsButton(vg, ul.updateButton, string::translate("Settings.library.update"), "", BUTTON_SECONDARY,
						hovered(ul.updateButton), false, syncing || adapter->isDevMode());
				}
				if (ul.changelogButton.size.x > 0.f)
					drawSettingsButton(vg, ul.changelogButton, string::translate("MenuBar.library.changelog"), "", BUTTON_GHOST, hovered(ul.changelogButton), false, false);
				if (!ul.statusText.empty()) {
					float cy = rowY + rowH * 0.5f;
					NVGcolor statusColor = ul.statusTone == TONE_ACCENT ? p.accent : (ul.statusTone == TONE_SUCCESS ? nvgRGB(0x3c, 0xc2, 0x7a) : p.muted);
					if (ul.statusTone == TONE_DANGER)
						statusColor = p.danger;
					drawTruncatedText(vg, ul.statusText, updatesListRect.pos.x + updatesListRect.size.x - 14.f, cy, 11.5f, FONT_MEDIUM, statusColor,
						updatesListRect.size.x - 28.f, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				}
			}
		}

		// Draw fields above cards.
		Widget::draw(args);
	}

	void onButton(const ButtonEvent& e) override {
		OpaqueWidget::onButton(e);
		if (e.action != GLFW_PRESS || e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (e.isConsumed() && e.getTarget() != this)
			return;
		math::Vec pos = e.pos;
		auto hit = [&](const math::Rect& r) {
			return r.size.x > 0.f && r.size.y > 0.f && r.contains(pos);
		};

		if (hit(addProviderButton)) {
			openAddForm();
			return;
		}
		if (addFormOpen) {
			if (hit(addSaveButton)) {
				submitAddProvider();
				return;
			}
			if (hit(addCancelButton)) {
				closeAddForm();
				return;
			}
		}
		for (const settings::LibraryProvider& provider : providers) {
			auto it = providerLayouts.find(provider.id);
			if (it == providerLayouts.end())
				continue;
			const LibraryProviderLayout& pl = it->second;
			if (hit(pl.toggle)) {
				toggleProvider(provider, !provider.enabled);
				return;
			}
			if (hit(pl.loginButton)) {
				if (!adapter->isLoggingIn())
					submitLogin();
				return;
			}
			if (hit(pl.registerButton)) {
				openUrl("https://vcvrack.com/login");
				return;
			}
			if (hit(pl.browseButton)) {
				openUrl("https://library.vcvrack.com/");
				return;
			}
			if (hit(pl.accountButton)) {
				openUrl("https://vcvrack.com/account");
				return;
			}
			if (hit(pl.logoutButton)) {
				logoutVcv();
				return;
			}
			if (hit(pl.editButton)) {
				startEditProvider(provider);
				return;
			}
			if (hit(pl.removeButton)) {
				removeProvider(provider);
				return;
			}
			if (hit(pl.saveButton)) {
				submitEditProvider();
				return;
			}
			if (hit(pl.cancelButton)) {
				cancelEditProvider();
				return;
			}
		}
		if (hit(checkButton) && checkEnabled) {
			checkNow();
			return;
		}
		if (hit(updateAllButton) && updateAllEnabled) {
			updateAll();
			return;
		}
		if (restartButtonVisible && hit(restartButton)) {
			restartNow();
			return;
		}
		for (const auto& pair : updateLayouts) {
			const LibraryUpdateLayout& ul = pair.second;
			if (hit(ul.updateButton)) {
				if (!adapter->isSyncing() && !adapter->isDevMode())
					updateOne(ul.providerId, ul.slug);
				return;
			}
			if (hit(ul.changelogButton)) {
				openUrl(ul.changelogUrl);
				return;
			}
		}
	}
};


struct LibraryPage : SettingsPage {
	SettingsAdapter* adapter = NULL;
	ui::ScrollWidget* scroll = NULL;
	LibraryContentView* content = NULL;
	bool wasVisible = false;

	explicit LibraryPage(SettingsAdapter* adapter_) : adapter(adapter_) {
		title = string::translate("Settings.library");
		subtitle = string::translate("Settings.library.desc");
		scroll = new ui::ScrollWidget;
		content = new LibraryContentView(adapter);
		scroll->container->addChild(content);
		content->scroll = scroll;
		addChild(scroll);
	}

	virtual float preferredRowWidth(NVGcontext* vg) const override {
		return 600.f;
	}

	virtual float preferredHeight() const override {
		return 600.f;
	}

	void step() override {
		if (visible && !wasVisible && !adapter->isDevMode()) {
			// Refresh library status when the page becomes visible.
			adapter->checkUpdatesAsync("");
		}
		wasVisible = visible;
		float contentW = std::max(160.f, box.size.x - 56.f - 18.f);
		content->box.size.x = contentW;
		scroll->box.pos = math::Vec(28.f, 78.f);
		scroll->box.size = math::Vec(std::max(0.f, box.size.x - 56.f), std::max(0.f, box.size.y - 78.f - 10.f));
		Widget::step();
	}
};


////////////////////
// Public API
////////////////////


static SettingsOverlay* findSettingsOverlay() {
	if (!APP || !APP->scene)
		return NULL;
	for (widget::Widget* child : APP->scene->children) {
		if (SettingsOverlay* overlay = dynamic_cast<SettingsOverlay*>(child)) {
			// Ignore overlays that were just closed and are waiting for step() to delete them.
			if (overlay->isVisible() && !overlay->requestedDelete)
				return overlay;
		}
	}
	return NULL;
}


bool settingsWindowIsOpen() {
	SettingsOverlay* overlay = findSettingsOverlay();
	return overlay && overlay->isVisible();
}


int settingsWindowPage() {
	SettingsOverlay* overlay = findSettingsOverlay();
	if (!overlay || !overlay->isVisible() || !overlay->panel)
		return -1;
	return overlay->panel->page;
}


void closeSettingsWindow() {
	if (!APP || !APP->scene)
		return;
	for (widget::Widget* child : APP->scene->children) {
		if (SettingsOverlay* overlay = dynamic_cast<SettingsOverlay*>(child)) {
			overlay->hide();
			overlay->requestDelete();
		}
	}
}


void openSettingsWindow(int page, SettingsAdapter* adapter) {
	if (!APP || !APP->scene)
		return;

	// Close any existing settings overlay first.
	closeSettingsWindow();

	SettingsOverlay* overlay = new SettingsOverlay(page, adapter);
	SettingsPanel* panel = overlay->panel;
	SettingsAdapter* data = overlay->adapter;

	SettingsPage* appearance = new SettingsPage;
	buildAppearancePage(appearance, data);
	panel->addPage(0, appearance);

	SettingsPage* interfacePage = new SettingsPage;
	buildInterfacePage(interfacePage, data);
	panel->addPage(1, interfacePage);

	SettingsPage* navigationPage = new SettingsPage;
	buildNavigationPage(navigationPage, data);
	panel->addPage(2, navigationPage);

	SettingsPage* enginePage = new SettingsPage;
	buildEnginePage(enginePage, data);
	panel->addPage(3, enginePage);

	SettingsPage* modulesPage = new SettingsPage;
	buildModulesPage(modulesPage, data);
	panel->addPage(4, modulesPage);

	LibraryPage* libraryPage = new LibraryPage(data);
	panel->addPage(5, libraryPage);

	panel->setPage(page);
	APP->scene->addChild(overlay);
}


} // namespace app
} // namespace rack
