#pragma once
#include <common.hpp>
#include <color.hpp>
#include <nanovg.h>
#include <string>


namespace rack {
namespace ui {
struct Menu;
}
namespace app {


PRIVATE std::string cableColorLabel(int index);
PRIVATE bool pickCableColor(const NVGcolor& initial, NVGcolor* out);
/** Appends the quick cable color picker, auto-rotate toggle and the single
"Edit cable colors…" entry that opens Settings > Appearance.
*/
PRIVATE void appendCableColorQuickMenu(ui::Menu* menu);


} // namespace app
} // namespace rack
