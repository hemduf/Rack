#pragma once
#include <app/common.hpp>
#include <widget/Widget.hpp>


namespace rack {
namespace app {


struct ModuleWidget;


PRIVATE widget::Widget* createNodalView();
/** 0 = Eurorack only, 1 = Nodal only, 2 = Split (Eurorack top, Nodal bottom). */
PRIVATE int getNodalViewMode();
PRIVATE void setNodalViewMode(int mode);
PRIVATE bool isNodalViewActive();
PRIVATE void setNodalViewActive(bool active);
PRIVATE void toggleNodalView();
PRIVATE void nodalViewZoomFit();
PRIVATE void nodalViewFitSelection();
PRIVATE void nodalViewPanBy(math::Vec viewDelta);
PRIVATE void nodalViewZoomStep(int direction);
PRIVATE void nodalViewResetZoom();
PRIVATE void nodalViewPrepareAdd();
PRIVATE void focusModuleInRack(ModuleWidget* mw);


} // namespace app
} // namespace rack
