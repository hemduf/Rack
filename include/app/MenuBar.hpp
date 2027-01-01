#pragma once
#include <app/common.hpp>
#include <app/Commands.hpp>
#include <widget/Widget.hpp>
#include <ui/Menu.hpp>


namespace rack {
namespace app {
namespace menuBar {
PRIVATE void appendMenuCommands(commands::MenuSink& sink);
}


PRIVATE widget::Widget* createMenuBar();
PRIVATE widget::Widget* createFooter();
PRIVATE void appendLanguageMenu(commands::MenuSink& menu);
PRIVATE void appendLanguageMenu(ui::Menu* menu);
/** Handles F10 and Alt+F/E/V/N/H menu bar shortcuts. Returns true if a menu was opened. */
PRIVATE bool menuBarHandleKey(widget::Widget* menuBar, int key, int mods);


} // namespace app
} // namespace rack
