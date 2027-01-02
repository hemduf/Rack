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


/** Returns the palette derived from the active BND theme.
Implemented in src/ui/common.cpp so the BND theme snapshot is read under the
Blendish lock; each thread caches the derived values per theme generation. */
Palette palette();


} // namespace theme
} // namespace app
} // namespace rack
