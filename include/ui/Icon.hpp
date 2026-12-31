#pragma once
#include <string>

#include <nanovg.h>

#include <common.hpp>
#include <math.hpp>


namespace rack {
namespace widget {
struct Widget;
}
namespace ui {


/** Icon metadata attached to a widget.
Stored out-of-line so public widget layouts stay ABI-compatible with plugins
compiled against the stock Rack 2.6.6 headers.
*/
struct IconSpec {
	std::string name;
	float size = 14.f;
	float gap = 6.f;
	float padding = 24.f;
};


/** Attaches a Lucide icon to a widget. */
void setIcon(widget::Widget* widget, const std::string& name, float size = 14.f, float gap = 6.f);
/** Sets the left padding reserved for a TextField icon. */
void setIconPadding(widget::Widget* widget, float padding);
/** Returns the icon attached to a widget (empty name if none). */
IconSpec getIcon(const widget::Widget* widget);
/** Removes the icon attached to a widget. Called from Widget's destructor. */
void removeIcon(const widget::Widget* widget);


/** Draws a bundled Lucide icon (white SVG) tinted with `color`.
`pos` is the top-left corner and `size` is the rendered square size.
*/
void drawIcon(NVGcontext* vg, const std::string& name, math::Vec pos, float size, NVGcolor color);

/** Draws an icon + text label horizontally centered in `box`. */
void drawIconLabelCentered(NVGcontext* vg, const std::string& icon, const std::string& text,
                           const math::Rect& box, float iconSize, float gap, NVGcolor color);
/** Draws an icon + text label left-aligned inside `box`. */
void drawIconLabelLeft(NVGcontext* vg, const std::string& icon, const std::string& text,
                       const math::Rect& box, float iconSize, float gap, float paddingLeft, NVGcolor color);


} // namespace ui
} // namespace rack
