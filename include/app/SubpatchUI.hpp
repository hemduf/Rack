#pragma once
#include <app/common.hpp>
#include <widget/Widget.hpp>


namespace rack {
namespace app {

struct RackWidget;

PRIVATE widget::Widget* createSubpatchNavBar();
PRIVATE widget::Widget* createSubpatchOverlay(RackWidget* rack);
PRIVATE void focusSubpatchInRack(int64_t subpatchId);
PRIVATE void subpatchNotifyFocusChanged();


} // namespace app
} // namespace rack
