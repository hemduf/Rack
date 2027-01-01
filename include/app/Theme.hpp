#pragma once
#include <ui/common.hpp>
#include <color.hpp>
#include <settings.hpp>


namespace rack {
namespace app {
namespace theme {


/** Palette derived from the active VCV Rack (BND) theme.
All custom Rack UI surfaces use these neutral tones so they match the host theme
(dark, light, high-contrast) instead of introducing an unrelated accent color.
*/
struct Palette {
	NVGcolor bg;
	NVGcolor panel;
	NVGcolor panelAlt;
	NVGcolor header;
	NVGcolor controlBg;
	NVGcolor controlHover;
	NVGcolor border;
	NVGcolor borderStrong;
	NVGcolor separator;
	NVGcolor text;
	NVGcolor muted;
	NVGcolor accent;
	NVGcolor accentText;
	NVGcolor accentSoft;
	NVGcolor danger;
	NVGcolor grid;
	NVGcolor shadow;
	NVGcolor overlay;
};


inline Palette palette() {
	// Cache the derived palette per UI theme generation so drawing paths can
	// request it frequently without recomputing color blends every time.
	static Palette cached;
	static uint64_t cachedGeneration = 0;
	static bool cachedValid = false;
	uint64_t generation = ui::themeGeneration();
	if (cachedValid && generation == cachedGeneration)
		return cached;

	const BNDtheme* t = bndGetTheme();
	NVGcolor bg = t->backgroundColor;
	NVGcolor fg = t->regularTheme.textColor;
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
	cachedValid = true;
	return cached;
}


} // namespace theme
} // namespace app
} // namespace rack
