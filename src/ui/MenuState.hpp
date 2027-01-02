#pragma once
#include <ui/Menu.hpp>
#include <ui/MenuOverlay.hpp>
#include <functional>


namespace rack {
namespace ui {


struct MenuItem;


/** Extra per-menu state kept outside ui::Menu so its public layout stays
ABI-compatible with third-party plugins compiled against the Rack SDK.
Stored as an invisible child widget owned by the Menu.
*/
struct MenuState : widget::Widget {
	MenuItem* keyboardItem = NULL;
	float scroll = 0.f;
	float maxScroll = 0.f;

	MenuState() {
		visible = false;
	}
};


/** Extra per-overlay state kept outside ui::MenuOverlay for the same ABI reason. */
struct MenuOverlayState : widget::Widget {
	bool modal = true;
	std::function<bool(int)> keySwitch;

	MenuOverlayState() {
		visible = false;
	}
};


MenuState* menuState(Menu* menu);
MenuOverlayState* menuOverlayState(MenuOverlay* overlay);
bool menuOverlayIsModal(MenuOverlay* overlay);
void setMenuOverlayModal(MenuOverlay* overlay, bool modal);
void setMenuOverlayKeySwitch(MenuOverlay* overlay, const std::function<bool(int)>& handler);


} // namespace ui
} // namespace rack
