#pragma once
#include <app/common.hpp>
#include <widget/Widget.hpp>


namespace rack {

namespace ui {
struct Menu;
}

namespace app {

struct RackWidget;

PRIVATE widget::Widget* createSubpatchNavBar();
PRIVATE widget::Widget* createSubpatchOverlay(RackWidget* rack);
PRIVATE void focusSubpatchInRack(int64_t subpatchId);
PRIVATE void subpatchNotifyFocusChanged();
PRIVATE void appendVirtualPortMenu(ui::Menu* menu, int64_t subpatchId, int64_t moduleId, int portId, bool isInput);


} // namespace app
} // namespace rack
