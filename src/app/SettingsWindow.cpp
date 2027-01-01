#include <app/SettingsWindow.hpp>
#include <app/Theme.hpp>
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
	std::shared_ptr<window::Font> regular = APP->window->loadFont(asset::system("res/fonts/Inter-Regular.ttf"));
	std::shared_ptr<window::Font> medium = APP->window->loadFont(asset::system("res/fonts/Inter-Medium.ttf"));
	std::shared_ptr<window::Font> semiBold = APP->window->loadFont(asset::system("res/fonts/Inter-SemiBold.ttf"));
	gFontRegular = regular ? regular->handle : -1;
	gFontMedium = medium ? medium->handle : -1;
	gFontSemiBold = semiBold ? semiBold->handle : -1;
	if (gFontRegular < 0)
		gFontRegular = gFontMedium;
	if (gFontMedium < 0)
		gFontMedium = gFontRegular;
	if (gFontSemiBold < 0)
		gFontSemiBold = gFontMedium;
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
		settings::language != gMetricsLanguage) {
		gMetricsInitialized = true;
		gMetricsVg = vg;
		gMetricsFontRegular = gFontRegular;
		gMetricsFontMedium = gFontMedium;
		gMetricsFontSemiBold = gFontSemiBold;
		gMetricsThemeGeneration = ui::themeGeneration();
		gMetricsLanguage = settings::language;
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


////////////////////
// Controls
////////////////////


struct ToggleSwitch : widget::OpaqueWidget {
	bool* value = NULL;
	std::function<void(bool)> onChange;

	ToggleSwitch() {
		box.size = math::Vec(42.f, 22.f);
	}

	void draw(const DrawArgs& args) override {
		const SettingsPalette& p = getPalette();
		bool on = value && *value;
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
			if (value)
				*value = !*value;
			if (onChange)
				onChange(value ? *value : false);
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
	std::string title;
	std::string subtitle;
	std::vector<SettingRow*> rows;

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

	void step() override {
		float y = 78.f;
		float width = std::max(0.f, box.size.x - 56.f);
		for (SettingRow* row : rows) {
			row->box.pos = math::Vec(28.f, y);
			row->box.size = math::Vec(width, row->rowHeight);
			y += row->rowHeight;
		}
		Widget::step();
	}

	float preferredRowWidth(NVGcontext* vg) const {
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

	float preferredHeight() const {
		uint64_t structure = gSettingsStructureRevision;
		if (mPreferredHeightStructure == structure)
			return mPreferredHeight;
		float y = 66.f;
		for (SettingRow* row : rows)
			y += row->rowHeight;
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


static const char* kPageIcons[4] = {"palette", "sliders-horizontal", "cpu", "settings"};
static const char* kPageTitleKeys[4] = {"MenuBar.view.appearance", "Settings.interface", "Settings.engine", "MenuBar.view.modules"};


struct SettingsPanel : widget::OpaqueWidget {
	int page = 0;
	std::vector<SettingsPage*> pages;
	float sidebarWidth = 190.f;
	float headerHeight = 52.f;

	std::string mHeaderTitle;
	std::string mCategoryLabels[4];
	uint64_t mCategoryLabelsRevision = (uint64_t) -1;
	mutable CachedText mSidebarLabelCaches[4];

	bool mMeasureValid = false;
	uint64_t mMeasureRevision = (uint64_t) -1;
	uint64_t mMeasureStructure = (uint64_t) -1;
	float mMaxRowWidth = 0.f;
	float mMaxPageHeight = 0.f;

	SettingsPanel(int initialPage = 0) : page(initialPage) {
		pages.resize(4);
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
		for (int i = 0; i < 4; i++)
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
		for (int i = 0; i < 4; i++) {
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
				for (int i = 0; i < 4; i++)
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
		for (int i = 0; i < 4; i++) {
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

	SettingsOverlay(int page = 0) {
		bgColor = getPalette().overlay;
		panel = new SettingsPanel(page);
		addChild(panel);
	}

	~SettingsOverlay() {
		settings::save();
	}

	void step() override {
		bgColor = getPalette().overlay;
		MenuOverlay::step();
	}
};


////////////////////
// Content
////////////////////


static ToggleSwitch* makeToggle(bool* value, std::function<void(bool)> onChange = std::function<void(bool)>()) {
	ToggleSwitch* t = new ToggleSwitch;
	t->value = value;
	t->onChange = onChange;
	return t;
}

static SettingsSlider* makePercentSlider(float* value, float defaultValue) {
	SettingsSlider* s = new SettingsSlider;
	s->getter = [=]() { return *value; };
	s->setter = [=](float v) { *value = math::clamp(v, 0.f, 1.f); };
	s->minValue = 0.f;
	s->maxValue = 1.f;
	s->defaultValue = defaultValue;
	s->formatter = [](float v) { return string::f("%.0f%%", v * 100.f); };
	return s;
}

static SettingRow* row(const std::string& titleKey, const std::string& descKey, widget::Widget* control, float controlWidth, float controlHeight, float rowHeight) {
	return new SettingRow(string::translate(titleKey), descKey.empty() ? "" : string::translate(descKey), control, controlWidth, controlHeight, rowHeight);
}

static void buildAppearancePage(SettingsPage* page) {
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
	theme->getSelected = [=]() -> int {
		for (size_t i = 0; i < themes.size(); i++) {
			if (settings::uiTheme == themes[i])
				return (int) i;
		}
		return -1;
	};
	theme->onSelect = [=](int i) {
		if (i < 0 || i >= (int) themes.size())
			return;
		settings::uiTheme = themes[i];
		ui::refreshTheme();
	};
	page->addRow(row("MenuBar.view.uiTheme", "Settings.uiTheme.desc", theme, theme->box.size.x, 26.f, 34.f));

	page->addRow(row("MenuBar.view.preferDarkPanels", "Settings.preferDarkPanels.desc", makeToggle(&settings::preferDarkPanels), 42.f, 22.f, 34.f));
	page->addRow(row("MenuBar.view.showTooltips", "Settings.showTooltips.desc", makeToggle(&settings::tooltips), 42.f, 22.f, 34.f));
	page->addRow(row("MenuBar.view.roomBrightness", "Settings.rackBrightness.desc", makePercentSlider(&settings::rackBrightness, 1.f), 240.f, 34.f, 40.f));
	page->addRow(row("MenuBar.view.lightBloom", "Settings.haloBrightness.desc", makePercentSlider(&settings::haloBrightness, 0.25f), 240.f, 34.f, 40.f));
	page->addRow(row("MenuBar.view.cableOpacity", "Settings.cableOpacity.desc", makePercentSlider(&settings::cableOpacity, 0.5f), 240.f, 34.f, 40.f));
	page->addRow(row("MenuBar.view.cableTension", "Settings.cableTension.desc", makePercentSlider(&settings::cableTension, 0.5f), 240.f, 34.f, 40.f));
	page->addRow(row("MenuBar.view.cableColors.autoRotate", "Settings.cableAutoRotate.desc", makeToggle(&settings::cableAutoRotate), 42.f, 22.f, 34.f));
}

static void buildInterfacePage(SettingsPage* page) {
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
	language->getSelected = [=]() -> int {
		for (size_t i = 0; i < languageCodes.size(); i++) {
			if (settings::language == languageCodes[i])
				return (int) i;
		}
		return -1;
	};
	language->onSelect = [=](int i) {
		if (i < 0 || i >= (int) languageCodes.size())
			return;
		std::string lang = languageCodes[i];
		if (settings::language == lang)
			return;
		std::string oldLang = settings::language;
		settings::language = lang;
		std::string msg = string::f(string::translate("MenuBar.help.language.restart"), string::translate("language"));
		if (osdialog_message(OSDIALOG_INFO, OSDIALOG_OK_CANCEL, msg.c_str())) {
			APP->window->close();
			settings::restart = true;
		}
		else {
			settings::language = oldLang;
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
	addFrameRate(settings::frameRateLimit);
	std::sort(frameRates.begin(), frameRates.end());
	std::vector<std::string> frameRateLabels;
	for (float rate : frameRates)
		frameRateLabels.push_back(string::f("%.1f Hz", rate));
	frameRate->options = frameRateLabels;
	frameRate->fitWidth();
	frameRate->getSelected = [=]() -> int {
		for (size_t i = 0; i < frameRates.size(); i++) {
			if (std::fabs(settings::frameRateLimit - frameRates[i]) < 0.5f)
				return (int) i;
		}
		return -1;
	};
	frameRate->onSelect = [=](int i) {
		if (i >= 0 && i < (int) frameRates.size())
			settings::frameRateLimit = frameRates[i];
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
	pixelRatio->getSelected = [=]() -> int {
		for (size_t i = 0; i < pixelRatios.size(); i++) {
			if (std::fabs(settings::pixelRatio - pixelRatios[i]) < 0.01f)
				return (int) i;
		}
		return -1;
	};
	pixelRatio->onSelect = [=](int i) {
		if (i >= 0 && i < (int) pixelRatios.size())
			settings::pixelRatio = pixelRatios[i];
	};
	page->addRow(row("MenuBar.view.pixelRatio", "Settings.pixelRatio.desc", pixelRatio, pixelRatio->box.size.x, 26.f, 42.f));

	// Mouse wheel mode
	SegmentedControl* wheel = new SegmentedControl;
	wheel->options = {
		string::f(string::translate("MenuBar.view.mouseWheelZoom.scroll"), RACK_MOD_CTRL_NAME),
		string::f(string::translate("MenuBar.view.mouseWheelZoom.zoom"), RACK_MOD_CTRL_NAME),
	};
	wheel->getSelected = []() -> int { return settings::mouseWheelZoom ? 1 : 0; };
	wheel->onSelect = [](int i) { settings::mouseWheelZoom = (i == 1); };
	wheel->fitWidth();
	page->addRow(row("MenuBar.view.mouseWheelZoom", "Settings.mouseWheelZoom.desc", wheel, wheel->box.size.x, 26.f, 42.f));

	// Knob mode
	SegmentedControl* knob = new SegmentedControl;
	std::vector<int> knobModes = {0, 2, 3};
	knob->options = {
		string::translate("MenuBar.view.knob.linear"),
		string::translate("MenuBar.view.knob.absRotary"),
		string::translate("MenuBar.view.knob.relRotary"),
	};
	knob->getSelected = [=]() -> int {
		for (size_t i = 0; i < knobModes.size(); i++) {
			if ((int) settings::knobMode == knobModes[i])
				return (int) i;
		}
		return -1;
	};
	knob->onSelect = [=](int i) {
		if (i >= 0 && i < (int) knobModes.size())
			settings::knobMode = (settings::KnobMode) knobModes[i];
	};
	knob->fitWidth();
	page->addRow(row("MenuBar.view.knob", "Settings.knobMode.desc", knob, knob->box.size.x, 26.f, 42.f));

	page->addRow(row("MenuBar.view.knobScroll", "Settings.knobScroll.desc", makeToggle(&settings::knobScroll), 42.f, 22.f, 42.f));

	// Wheel sensitivity
	SettingsSlider* sensitivity = new SettingsSlider;
	sensitivity->getter = []() { return settings::knobScrollSensitivity; };
	sensitivity->setter = [](float v) { settings::knobScrollSensitivity = math::clamp(v, 1e-4f, 1e-2f); };
	sensitivity->minValue = 1e-4f;
	sensitivity->maxValue = 1e-2f;
	sensitivity->defaultValue = 1e-3f;
	sensitivity->logarithmic = true;
	sensitivity->formatter = [](float v) { return string::f("%.2f×", v / 1e-3f); };
	page->addRow(row("MenuBar.view.wheelSensitivity", "Settings.wheelSensitivity.desc", sensitivity, 240.f, 34.f, 52.f));

	page->addRow(row("MenuBar.view.lockCursor", "Settings.cursorLock.desc", makeToggle(&settings::allowCursorLock), 42.f, 22.f, 42.f));
}

static void buildEnginePage(SettingsPage* page) {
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
	sampleRate->getSelected = [=]() -> int {
		for (size_t i = 0; i < sampleRates.size(); i++) {
			if (std::fabs(settings::sampleRate - sampleRates[i]) < 0.5f)
				return (int) i;
		}
		return -1;
	};
	sampleRate->onSelect = [=](int i) {
		if (i >= 0 && i < (int) sampleRates.size())
			settings::sampleRate = sampleRates[i];
	};
	page->addRow(row("MenuBar.engine.sampleRate", "Settings.sampleRate.desc", sampleRate, sampleRate->box.size.x, 26.f, 42.f));

	// Threads
	int logicalCores = std::max(2, system::getLogicalCoreCount());
	int recommendedThreads = std::max(1, logicalCores / 2);
	SettingsSlider* threads = new SettingsSlider;
	threads->getter = []() { return (float) settings::threadCount; };
	threads->setter = [](float v) { settings::threadCount = (int) std::round(v); };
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

	page->addRow(row("MenuBar.engine.cpuMeter", "Settings.cpuMeter.desc", makeToggle(&settings::cpuMeter), 42.f, 22.f, 42.f));
}

static void buildModulesPage(SettingsPage* page) {
	page->title = string::translate("MenuBar.view.modules");
	page->subtitle = string::translate("Settings.modules.desc");

	page->addRow(row("MenuBar.view.lockModules", "Settings.lockModules.desc", makeToggle(&settings::lockModules), 42.f, 22.f, 34.f));
	page->addRow(row("MenuBar.view.squeezeModules", "Settings.squeezeModules.desc", makeToggle(&settings::squeezeModules), 42.f, 22.f, 34.f));
	page->addRow(row("Settings.mcpServer", "Settings.mcpServer.desc", makeToggle(&settings::mcpEnabled), 42.f, 22.f, 34.f));
}


////////////////////
// Public API
////////////////////


static SettingsOverlay* findSettingsOverlay() {
	if (!APP || !APP->scene)
		return NULL;
	for (widget::Widget* child : APP->scene->children) {
		if (SettingsOverlay* overlay = dynamic_cast<SettingsOverlay*>(child))
			return overlay;
	}
	return NULL;
}


bool settingsWindowIsOpen() {
	SettingsOverlay* overlay = findSettingsOverlay();
	return overlay && overlay->isVisible();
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


void openSettingsWindow(int page) {
	if (!APP || !APP->scene)
		return;

	// Close any existing settings overlay first.
	closeSettingsWindow();

	SettingsOverlay* overlay = new SettingsOverlay(page);
	SettingsPanel* panel = overlay->panel;

	SettingsPage* appearance = new SettingsPage;
	buildAppearancePage(appearance);
	panel->addPage(0, appearance);

	SettingsPage* interfacePage = new SettingsPage;
	buildInterfacePage(interfacePage);
	panel->addPage(1, interfacePage);

	SettingsPage* enginePage = new SettingsPage;
	buildEnginePage(enginePage);
	panel->addPage(2, enginePage);

	SettingsPage* modulesPage = new SettingsPage;
	buildModulesPage(modulesPage);
	panel->addPage(3, modulesPage);

	panel->setPage(page);
	APP->scene->addChild(overlay);
}


} // namespace app
} // namespace rack
