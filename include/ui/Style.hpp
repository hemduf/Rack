#pragma once
#include <string>
#include <nanovg.h>
#include <common.hpp>
#include <color.hpp>
#include <math.hpp>


namespace rack {
namespace ui {
namespace style {


/** Typography weights used by the flat chrome (menus, toolbar, footer, tooltips). */
enum FontWeight {
	FONT_REGULAR = 0,
	FONT_MEDIUM = 1,
	FONT_SEMIBOLD = 2,
};


/** Returns the NanoVG font handle for the Inter weight, loading it on demand. */
int fontId(NVGcontext* vg, int weight);
void drawText(NVGcontext* vg, const std::string& text, float x, float y, float fontSize, int weight, NVGcolor color,
              int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
float measureText(NVGcontext* vg, const std::string& text, float fontSize, int weight);
/** Truncates text with an ellipsis so it fits within maxWidth pixels. */
std::string ellipsize(NVGcontext* vg, const std::string& text, float fontSize, int weight, float maxWidth);

/** Flat rounded surface with a 1px border, matching the Settings panel tokens. */
void drawPanel(NVGcontext* vg, const math::Rect& r, float radius, NVGcolor fill, NVGcolor border);
/** Soft elevation shadow drawn behind a floating panel (menus, tooltips). */
void drawShadow(NVGcontext* vg, const math::Rect& r, float radius, NVGcolor shadow);


} // namespace style
} // namespace ui
} // namespace rack
