#pragma once
#include <common.hpp>


namespace rack {
namespace app {


/** Opens the Settings panel on the given page.
Pages: 0 = Appearance, 1 = Interface, 2 = Audio & Engine, 3 = Modules, 4 = Library.
*/
PRIVATE void openSettingsWindow(int page = 0);
PRIVATE bool settingsWindowIsOpen();
/** Returns the active page index, or -1 if Settings is closed. */
PRIVATE int settingsWindowPage();
PRIVATE void closeSettingsWindow();


} // namespace app
} // namespace rack
