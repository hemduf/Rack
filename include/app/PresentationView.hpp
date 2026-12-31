#pragma once
#include <app/common.hpp>
#include <widget/Widget.hpp>


namespace rack {
namespace app {


PRIVATE widget::Widget* createPresentationView();
PRIVATE bool presentationIsActive();
PRIVATE void presentationSetActive(bool active);
PRIVATE void presentationToggle();


} // namespace app
} // namespace rack
