#include <ui/MenuOverlay.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <context.hpp>
#include "MenuState.hpp"

#include <vector>


namespace rack {
namespace ui {


static Menu* findRootMenu(MenuOverlay* overlay) {
	for (widget::Widget* child : overlay->children) {
		Menu* menu = dynamic_cast<Menu*>(child);
		if (menu && menu->visible && !menu->parentMenu && !menu->requestedDelete)
			return menu;
	}
	return NULL;
}


static Menu* deepestMenu(Menu* root) {
	if (!root)
		return NULL;
	Menu* menu = root;
	while (menu->childMenu && menu->childMenu->visible)
		menu = menu->childMenu;
	return menu;
}


static std::vector<MenuItem*> navigableItems(Menu* menu) {
	std::vector<MenuItem*> items;
	if (!menu)
		return items;
	for (widget::Widget* child : menu->children) {
		if (!child->visible)
			continue;
		MenuItem* item = dynamic_cast<MenuItem*>(child);
		if (item && !item->disabled)
			items.push_back(item);
	}
	return items;
}


static void moveKeyboardSelection(Menu* menu, int delta) {
	if (!menu)
		return;
	MenuState* state = menuState(menu);
	if (!state)
		return;
	std::vector<MenuItem*> items = navigableItems(menu);
	if (items.empty()) {
		state->keyboardItem = NULL;
		return;
	}
	int current = -1;
	for (size_t i = 0; i < items.size(); i++) {
		if (items[i] == state->keyboardItem) {
			current = (int) i;
			break;
		}
	}
	int next;
	if (current < 0)
		next = delta > 0 ? 0 : (int) items.size() - 1;
	else
		next = (current + delta + (int) items.size()) % (int) items.size();
	state->keyboardItem = items[next];
}


static void moveKeyboardToEdge(Menu* menu, bool end) {
	if (!menu)
		return;
	MenuState* state = menuState(menu);
	if (!state)
		return;
	std::vector<MenuItem*> items = navigableItems(menu);
	if (items.empty()) {
		state->keyboardItem = NULL;
		return;
	}
	state->keyboardItem = end ? items.back() : items.front();
}


static void activateKeyboardItem(Menu* menu) {
	if (!menu)
		return;
	MenuState* state = menuState(menu);
	if (!state)
		return;
	MenuItem* item = state->keyboardItem;
	if (!item) {
		moveKeyboardSelection(menu, 1);
		item = state->keyboardItem;
	}
	if (!item || item->disabled)
		return;
	widget::Widget::EnterEvent enter;
	item->onEnter(enter);
	if (menu->childMenu) {
		moveKeyboardSelection(menu->childMenu, 1);
		return;
	}
	item->doAction(true);
}


MenuOverlay::MenuOverlay() {
	bgColor = nvgRGBA(0, 0, 0, 0);
	addChild(new MenuOverlayState);
}


MenuOverlayState* menuOverlayState(MenuOverlay* overlay) {
	if (!overlay)
		return NULL;
	for (widget::Widget* child : overlay->children) {
		if (MenuOverlayState* state = dynamic_cast<MenuOverlayState*>(child))
			return state;
	}
	return NULL;
}


bool menuOverlayIsModal(MenuOverlay* overlay) {
	MenuOverlayState* state = menuOverlayState(overlay);
	return state ? state->modal : true;
}


void setMenuOverlayModal(MenuOverlay* overlay, bool modal) {
	MenuOverlayState* state = menuOverlayState(overlay);
	if (state)
		state->modal = modal;
}


void setMenuOverlayKeySwitch(MenuOverlay* overlay, const std::function<bool(int)>& handler) {
	MenuOverlayState* state = menuOverlayState(overlay);
	if (state)
		state->keySwitch = handler;
}


void MenuOverlay::draw(const DrawArgs& args) {
	if (bgColor.a > 0.f) {
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0, 0, VEC_ARGS(box.size));
		nvgFillColor(args.vg, bgColor);
		nvgFill(args.vg);
	}

	OpaqueWidget::draw(args);
}


void MenuOverlay::step() {
	// Adopt parent's size
	box = parent->box.zeroPos();

	Widget::step();
}


void MenuOverlay::onButton(const ButtonEvent& e) {
	OpaqueWidget::onButton(e);
	if (e.isConsumed() && e.getTarget() != this)
		return;

	if (e.action == GLFW_PRESS) {
		ActionEvent eAction;
		onAction(eAction);
	}

	// Consume all buttons.
	e.consume(this);
}


void MenuOverlay::onHoverKey(const HoverKeyEvent& e) {
	OpaqueWidget::onHoverKey(e);
	if (e.isConsumed())
		return;

	if (e.action == GLFW_PRESS && e.isKeyCommand(GLFW_KEY_ESCAPE)) {
		ActionEvent eAction;
		onAction(eAction);
		e.consume(this);
		return;
	}

	Menu* root = findRootMenu(this);
	if (root && (e.action == GLFW_PRESS || e.action == GLFW_REPEAT)) {
		Menu* menu = deepestMenu(root);
		bool handled = false;
		if (e.key == GLFW_KEY_DOWN) {
			moveKeyboardSelection(menu, 1);
			handled = true;
		}
		else if (e.key == GLFW_KEY_UP) {
			moveKeyboardSelection(menu, -1);
			handled = true;
		}
		else if (e.key == GLFW_KEY_HOME) {
			moveKeyboardToEdge(menu, false);
			handled = true;
		}
		else if (e.key == GLFW_KEY_END) {
			moveKeyboardToEdge(menu, true);
			handled = true;
		}
		else if (e.key == GLFW_KEY_ENTER || e.key == GLFW_KEY_KP_ENTER) {
			if (e.action == GLFW_PRESS) {
				activateKeyboardItem(menu);
				handled = true;
			}
		}
		else if (e.key == GLFW_KEY_RIGHT) {
			if (e.action == GLFW_PRESS) {
				MenuState* state = menuState(menu);
				MenuItem* keyboardItem = state ? state->keyboardItem : NULL;
				MenuOverlayState* overlayState = menuOverlayState(this);
				if (!keyboardItem) {
					if (!menu->parentMenu && overlayState && overlayState->keySwitch && overlayState->keySwitch(GLFW_KEY_RIGHT))
						handled = true;
					else
						moveKeyboardSelection(menu, 1);
				}
				keyboardItem = state ? state->keyboardItem : NULL;
				if (!handled && keyboardItem) {
					MenuItem* item = keyboardItem;
					widget::Widget::EnterEvent enter;
					item->onEnter(enter);
					if (menu->childMenu)
						moveKeyboardSelection(menu->childMenu, 1);
					else if (overlayState && overlayState->keySwitch)
						overlayState->keySwitch(GLFW_KEY_RIGHT);
				}
				handled = true;
			}
		}
		else if (e.key == GLFW_KEY_LEFT) {
			if (e.action == GLFW_PRESS) {
				if (menu->parentMenu) {
					Menu* parentMenu = menu->parentMenu;
					parentMenu->setChildMenu(NULL);
					parentMenu->activeEntry = NULL;
				}
				else {
					MenuOverlayState* overlayState = menuOverlayState(this);
					if (overlayState && overlayState->keySwitch)
						overlayState->keySwitch(GLFW_KEY_LEFT);
				}
				handled = true;
			}
		}
		if (handled) {
			e.consume(this);
			return;
		}
	}

	// Consume all keys.
	// Unfortunately this prevents MIDI computer keyboard from playing while a menu is open, but that might be a good thing for safety.
	e.consume(this);
}


void MenuOverlay::onAction(const ActionEvent& e) {
	requestDelete();
}


} // namespace ui
} // namespace rack
