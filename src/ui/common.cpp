#include <ui/common.hpp>
#include <app/Theme.hpp>
#include <color.hpp>
#include <settings.hpp>

#include <atomic>
#include <map>
#include <mutex>

#include "../UiCaches.hpp"


namespace rack {
namespace ui {


static std::atomic<uint64_t>& themeGenerationCounter() {
	static std::atomic<uint64_t>* generation = new std::atomic<uint64_t>(0);
	return *generation;
}


void init() {
	refreshTheme();
}


void destroy() {
	clearIconCaches();
}


uint64_t themeGeneration() {
	return themeGenerationCounter().load(std::memory_order_acquire);
}


namespace blendish {


static std::recursive_mutex& blendishMutex() {
	// Intentionally leaked to keep teardown of contexts/plugins safe.
	static std::recursive_mutex* m = new std::recursive_mutex;
	return *m;
}


static std::map<NVGcontext*, int>& contextFonts() {
	static std::map<NVGcontext*, int>* fonts = new std::map<NVGcontext*, int>;
	return *fonts;
}


/** Shadow copy of vendored Blendish's static bnd_font. All writes go through
setActiveFontLocked() while blendishMutex() is held, allowing nested
ContextLocks to restore the previous handle (Blendish has no getter). */
static int& activeFontShadow() {
	static int font = -1;
	return font;
}


static int contextFontLocked(NVGcontext* vg) {
	if (!vg)
		return -1;
	auto it = contextFonts().find(vg);
	if (it == contextFonts().end())
		return -1;
	return it->second;
}


static void setActiveFontLocked(int font) {
	activeFontShadow() = font;
	bndSetFont(font);
}


std::recursive_mutex& mutex() {
	return blendishMutex();
}


void setContextFont(NVGcontext* vg, int fontHandle) {
	std::lock_guard<std::recursive_mutex> lock(blendishMutex());
	if (vg) {
		if (fontHandle >= 0)
			contextFonts()[vg] = fontHandle;
		else
			contextFonts().erase(vg);
	}
	setActiveFontLocked(fontHandle);
}


void removeContext(NVGcontext* vg) {
	std::lock_guard<std::recursive_mutex> lock(blendishMutex());
	if (vg) {
		auto it = contextFonts().find(vg);
		if (it != contextFonts().end())
			contextFonts().erase(it);
	}
	// Never leave a destroyed context's handle active in Blendish.
	setActiveFontLocked(-1);
}


void activateContext(NVGcontext* vg, int fontHint) {
	if (vg && fontHint >= 0)
		contextFonts()[vg] = fontHint;
	// Never leave a font handle from another NVGcontext active in Blendish.
	setActiveFontLocked(contextFontLocked(vg));
}


ContextLock::ContextLock(NVGcontext* vg, int fontHint, int fontOverride) : lock(mutex()) {
	previousFont = activeFontShadow();
	if (vg && fontHint >= 0)
		contextFonts()[vg] = fontHint;
	if (fontOverride >= 0)
		setActiveFontLocked(fontOverride);
	else
		setActiveFontLocked(contextFontLocked(vg));
}


ContextLock::~ContextLock() {
	setActiveFontLocked(previousFont);
}


} // namespace blendish


void setTheme(NVGcolor bg, NVGcolor fg) {
	BNDwidgetTheme w;
	w.outlineColor = color::lerp(bg, fg, 0.1);
	w.itemColor = fg;
	w.innerColor = color::lerp(bg, fg, 0.1);
	w.innerSelectedColor = color::lerp(bg, fg, 0.2);
	w.textColor = fg;
	w.textSelectedColor = fg;
	w.shadeTop = 0;
	w.shadeDown = 0;

	BNDtheme t;
	t.backgroundColor = bg;
	t.regularTheme = w;
	t.toolTheme = w;
	t.radioTheme = w;
	t.textFieldTheme = w;
	t.optionTheme = w;
	t.choiceTheme = w;
	t.numberFieldTheme = w;
	t.sliderTheme = w;
	t.scrollBarTheme = w;
	t.tooltipTheme = w;
	t.menuTheme = w;
	t.menuItemTheme = w;

	// Slider filled background
	t.sliderTheme.itemColor = color::lerp(bg, fg, 0.4);
	// Slider background
	t.sliderTheme.innerColor = color::lerp(bg, fg, 0.0);
	t.sliderTheme.innerSelectedColor = color::lerp(bg, fg, 0.1);

	// Text field background
	t.textFieldTheme.innerColor = color::lerp(bg, fg, 0.7);
	t.textFieldTheme.innerSelectedColor = color::lerp(bg, fg, 0.8);
	// Text
	t.textFieldTheme.textColor = color::lerp(bg, fg, -0.2);
	t.textFieldTheme.textSelectedColor = t.textFieldTheme.textColor;
	// Placeholder text and highlight background
	t.textFieldTheme.itemColor = color::lerp(bg, fg, 0.3);

	t.scrollBarTheme.itemColor = color::lerp(bg, fg, 0.4);
	t.scrollBarTheme.innerColor = color::lerp(bg, fg, 0.1);

	// Menu background
	t.menuTheme.innerColor = bg;
	// Menu label text
	t.menuTheme.textColor = color::lerp(bg, fg, 0.6);
	t.menuTheme.textSelectedColor = t.menuTheme.textColor;

	// Tooltip background
	t.tooltipTheme.innerColor = bg;
	t.tooltipTheme.textColor = fg;

	// The vendored Blendish theme is a single global; serialize writes and
	// bump the generation while holding the lock so palette snapshots cannot
	// combine a new generation with an old theme.
	std::lock_guard<std::recursive_mutex> lock(blendish::mutex());
	bndSetTheme(t);
	themeGenerationCounter().fetch_add(1, std::memory_order_acq_rel);
}


void refreshTheme() {
	if (settings::uiTheme == "light") {
		setTheme(nvgRGB(0xf0, 0xf0, 0xf0), nvgRGB(0x04, 0x04, 0x04));
	}
	else if (settings::uiTheme == "hcdark") {
		setTheme(nvgRGB(0x00, 0x00, 0x00), nvgRGB(0xff, 0xff, 0xff));
	}
	else {
		// Dark
		setTheme(nvgRGB(0x20, 0x20, 0x20), nvgRGB(0xf0, 0xf0, 0xf0));
	}
}


} // namespace ui


namespace app {
namespace theme {


Palette palette() {
	static thread_local Palette cached;
	static thread_local uint64_t cachedGeneration = (uint64_t) -1;
	uint64_t generation = ui::themeGeneration();
	if (generation == cachedGeneration)
		return cached;

	BNDtheme themeCopy;
	{
		std::lock_guard<std::recursive_mutex> lock(ui::blendish::mutex());
		themeCopy = *bndGetTheme();
		generation = ui::themeGeneration();
	}
	NVGcolor bg = themeCopy.backgroundColor;
	NVGcolor fg = themeCopy.regularTheme.textColor;
	Palette p;
	p.bg = bg;
	p.panel = color::lerp(bg, fg, 0.04f);
	p.panelAlt = color::lerp(bg, fg, 0.02f);
	p.header = color::lerp(bg, fg, 0.08f);
	p.controlBg = color::lerp(bg, fg, 0.12f);
	p.controlHover = color::lerp(bg, fg, 0.22f);
	p.border = color::lerp(bg, fg, 0.16f);
	p.borderStrong = color::lerp(bg, fg, 0.28f);
	p.separator = color::lerp(bg, fg, 0.12f);
	p.text = fg;
	p.muted = color::lerp(bg, fg, 0.6f);
	p.accent = color::lerp(bg, fg, 0.85f);
	p.accentText = bg;
	p.accentSoft = color::alpha(fg, 0.14f);
	p.danger = nvgRGB(0xed, 0x2c, 0x24);
	bool hc = settings::uiTheme == "hcdark";
	bool light = settings::uiTheme == "light";
	p.grid = color::alpha(fg, hc ? 0.10f : 0.06f);
	p.shadow = nvgRGBAf(0.f, 0.f, 0.f, light ? 0.14f : 0.35f);
	p.overlay = nvgRGBAf(0.f, 0.f, 0.f, light ? 0.25f : 0.50f);

	cached = p;
	cachedGeneration = generation;
	return cached;
}


} // namespace theme
} // namespace app
} // namespace rack
