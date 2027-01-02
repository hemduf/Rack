#include <ui/MenuItem.hpp>
#include <ui/Icon.hpp>
#include <ui/MenuOverlay.hpp>
#include <ui/Style.hpp>
#include <app/Theme.hpp>
#include <context.hpp>
#include "MenuState.hpp"

#include <algorithm>
#include <cstring>


namespace rack {
namespace ui {


static const float kItemPadLeft = 12.f;
static const float kItemPadRight = 14.f;
static const float kItemFontSize = 12.5f;
static const float kRightFontSize = 11.5f;
static const float kIndicatorWidth = 18.f;


/** Returns whether any visible child of the menu has an icon. */
static bool menuHasIcons(const widget::Widget* menu) {
	if (!menu)
		return false;
	for (widget::Widget* child : menu->children) {
		if (child->visible && !getIcon(child).name.empty())
			return true;
	}
	return false;
}


struct MenuRightText {
	std::string text;
	bool check = false;
	bool arrow = false;
};


static void trimTrailingSpaces(std::string& s) {
	while (!s.empty() && s.back() == ' ')
		s.pop_back();
}


static bool endsWith(std::string& s, const char* token) {
	size_t len = std::strlen(token);
	if (s.size() < len || s.compare(s.size() - len, len, token) != 0)
		return false;
	s.erase(s.size() - len);
	return true;
}


/** Separates shortcut/value text from the check mark and submenu arrow glyphs. */
static MenuRightText parseRightText(const std::string& raw) {
	MenuRightText result;
	std::string s = raw;
	trimTrailingSpaces(s);
	for (;;) {
		if (endsWith(s, CHECKMARK_STRING)) {
			result.check = true;
			trimTrailingSpaces(s);
		}
		else if (endsWith(s, RIGHT_ARROW)) {
			result.arrow = true;
			trimTrailingSpaces(s);
		}
		else {
			break;
		}
	}
	result.text = s;
	return result;
}


void MenuItem::draw(const DrawArgs& args) {
	drawOffset(args.vg, 0);
}

void MenuItem::drawOffset(NVGcontext* vg, float offset) {
	const app::theme::Palette p = app::theme::palette();
	bool hovered = APP && APP->event && APP->event->hoveredWidget == this;
	Menu* parentMenu = dynamic_cast<Menu*>(parent);
	bool active = parentMenu && parentMenu->activeEntry == this;
	MenuState* parentState = parentMenu ? menuState(parentMenu) : NULL;
	bool keyboardFocus = parentState && parentState->keyboardItem == this;
	bool highlighted = !disabled && (hovered || active || keyboardFocus);

	if (highlighted) {
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 1.5f, 1.f, std::max(0.f, box.size.x - 3.f), std::max(0.f, box.size.y - 2.f), 4.f);
		nvgFillColor(vg, keyboardFocus && !hovered && !active ? p.accentSoft : p.controlHover);
		nvgFill(vg);
	}

	NVGcolor textColor = disabled ? color::alpha(p.muted, 0.55f) : p.text;
	NVGcolor rightColor = disabled ? color::alpha(p.muted, 0.55f)
		: (highlighted ? color::alpha(p.text, 0.78f) : p.muted);

	float x = offset + kItemPadLeft;
	IconSpec icon = getIcon(this);
	if (!icon.name.empty()) {
		drawIcon(vg, icon.name, math::Vec(x, (box.size.y - icon.size) * 0.5f), icon.size, textColor);
		x += icon.size + icon.gap;
	}
	else if (offset == 0.f && menuHasIcons(parent)) {
		x += 14.f + 6.f;
	}

	style::drawText(vg, text, x, box.size.y * 0.5f, kItemFontSize, style::FONT_MEDIUM, textColor);

	MenuRightText right = parseRightText(rightText);
	float indicatorX = box.size.x - kItemPadRight - 14.f;
	if (right.check || right.arrow) {
		NVGcolor indicatorColor;
		if (right.check)
			indicatorColor = disabled ? color::alpha(p.muted, 0.55f) : p.accent;
		else
			indicatorColor = rightColor;
		NVGcolor color = right.check ? indicatorColor : rightColor;
		drawIcon(vg, right.arrow ? "chevron-right" : "check", math::Vec(indicatorX, (box.size.y - 14.f) * 0.5f), 14.f, color);
	}

	if (!right.text.empty()) {
		float rightEdge = (right.check || right.arrow) ? indicatorX - 6.f : box.size.x - kItemPadRight;
		style::drawText(vg, right.text, rightEdge, box.size.y * 0.5f, kRightFontSize, style::FONT_REGULAR, rightColor,
			NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
	}
}

void MenuItem::step() {
	NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
	IconSpec icon = getIcon(this);
	float gutter = 0.f;
	if (!icon.name.empty())
		gutter = icon.size + icon.gap;
	else if (menuHasIcons(parent))
		gutter = 14.f + 6.f;

	MenuRightText right = parseRightText(rightText);
	float width = kItemPadLeft + gutter + style::measureText(vg, text, kItemFontSize, style::FONT_MEDIUM) + kItemPadRight;
	if (!right.text.empty())
		width += 24.f + style::measureText(vg, right.text, kRightFontSize, style::FONT_REGULAR);
	if (right.check || right.arrow)
		width += (right.text.empty() ? 8.f : 4.f) + kIndicatorWidth;
	box.size.x = width;

	Widget::step();
}

void MenuItem::onEnter(const EnterEvent& e) {
	Menu* parentMenu = dynamic_cast<Menu*>(parent);
	if (!parentMenu)
		return;

	MenuState* parentState = menuState(parentMenu);
	if (parentState) {
		if (!disabled)
			parentState->keyboardItem = this;
		else
			parentState->keyboardItem = NULL;
	}

	parentMenu->activeEntry = NULL;

	// Try to create child menu
	Menu* childMenu = createChildMenu();
	if (childMenu) {
		parentMenu->activeEntry = this;
		childMenu->box.pos = parent->box.pos.plus(box.getTopRight());
	}
	parentMenu->setChildMenu(childMenu);
}

void MenuItem::onDragDrop(const DragDropEvent& e) {
	if (e.origin == this && !disabled) {
		int mods = APP->window->getMods();
		doAction((mods & RACK_MOD_MASK) != RACK_MOD_CTRL);
	}
}

void MenuItem::doAction(bool consume) {
	widget::EventContext cAction;
	ActionEvent eAction;
	eAction.context = &cAction;
	if (consume) {
		eAction.consume(this);
	}
	onAction(eAction);
	if (!cAction.consumed)
		return;

	// Close menu
	MenuOverlay* overlay = getAncestorOfType<MenuOverlay>();
	if (overlay) {
		overlay->requestDelete();
	}
}


void MenuItem::onAction(const ActionEvent& e) {
}


void ColorDotMenuItem::draw(const DrawArgs& args) {
	drawOffset(args.vg, 20.0);

	// Color dot
	nvgBeginPath(args.vg);
	float radius = 6.0;
	nvgCircle(args.vg, 8.0 + radius, box.size.y / 2, radius);
	nvgFillColor(args.vg, color);
	nvgFill(args.vg);
	nvgStrokeWidth(args.vg, 1.0);
	nvgStrokeColor(args.vg, color::mult(color, 0.5));
	nvgStroke(args.vg);
}

void ColorDotMenuItem::step() {
	MenuItem::step();
	box.size.x += 20.0;
}


} // namespace ui
} // namespace rack
