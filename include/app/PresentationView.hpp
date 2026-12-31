#pragma once
#include <app/common.hpp>
#include <widget/Widget.hpp>


namespace rack {
namespace app {


PRIVATE widget::Widget* createPresentationView();
PRIVATE bool presentationIsActive();
PRIVATE void presentationSetActive(bool active);
PRIVATE void presentationToggle();
PRIVATE bool presentationSplitActive();
PRIVATE void presentationSplitSetActive(bool active);
/** Actual surface size available to the presentation panel (shrinks in split view). */
PRIVATE math::Vec presentationSurfaceSize();


} // namespace app
} // namespace rack
