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
namespace commands {
class MenuSink;
}


PRIVATE std::string cableColorLabel(int index);
PRIVATE bool pickCableColor(const NVGcolor& initial, NVGcolor* out);
/** Builds the cable color picker entries as commands/menu entries. */
PRIVATE void appendCableColorMenu(commands::MenuSink& menu);
/** Appends the quick cable color picker to a live ui::Menu via the menu adapter.
*/
PRIVATE void appendCableColorQuickMenu(ui::Menu* menu);


} // namespace app
} // namespace rack
