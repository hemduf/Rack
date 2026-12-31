#pragma once
#include <app/common.hpp>
#include <widget/Widget.hpp>


namespace rack {
namespace app {


PRIVATE widget::Widget* createPanelDesignerView();
PRIVATE bool panelDesignerIsActive();
PRIVATE void panelDesignerOpen(bool presentation, int64_t subpatchId = 0);
PRIVATE void panelDesignerClose();
PRIVATE bool panelDesignerGetTarget(bool* presentationOut, int64_t* subpatchIdOut);


} // namespace app
} // namespace rack
