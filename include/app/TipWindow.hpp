#pragma once
#include <app/common.hpp>
#include <widget/Widget.hpp>


namespace rack {
namespace app {


PRIVATE widget::Widget* tipWindowCreate();
PRIVATE bool tipWindowIsOpen();
PRIVATE void tipWindowOpen();
PRIVATE void tipWindowClose();


} // namespace app
} // namespace rack
