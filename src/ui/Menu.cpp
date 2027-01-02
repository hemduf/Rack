#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuHeader.hpp>
#include <ui/Style.hpp>
#include <app/Theme.hpp>
#include "MenuState.hpp"

#include <algorithm>
#include <cmath>


namespace rack {
namespace ui {


static const float kMenuPaddingX = 6.f;
static const float kMenuPaddingY = 7.f;
static const float kMenuMinContentWidth = 160.f;
static const float kMenuVerticalMargin = 16.f;


Menu::Menu() {
	box.size = math::Vec(0, 0);
	// Keep extra interaction state in an invisible child so ui::Menu's public
	// layout remains ABI-compatible with third-party plugins.
	addChild(new MenuState);
}


MenuState* menuState(Menu* menu) {
	if (!menu)
		return NULL;
	for (widget::Widget* child : menu->children) {
		if (MenuState* state = dynamic_cast<MenuState*>(child))
			return state;
	}
	return NULL;
}

Menu::~Menu() {
	setChildMenu(NULL);
}

void Menu::setChildMenu(Menu* menu) {
	if (childMenu) {
		childMenu->parentMenu = NULL;
		childMenu->parent->removeChild(childMenu);
		delete childMenu;
		childMenu = NULL;
	}
	if (menu) {
		childMenu = menu;
		childMenu->parentMenu = this;
		assert(parent);
		parent->addChild(childMenu);
	}
}

void Menu::step() {
	Widget::step();

	// Measure the natural widths and heights of the entries.
	MenuHeader* header = NULL;
	float contentW = kMenuMinContentWidth;
	float contentH = 0.f;
	for (widget::Widget* child : children) {
		if (!child->visible)
			continue;
		if (MenuHeader* h = dynamic_cast<MenuHeader*>(child)) {
			if (!header)
				header = h;
			contentW = std::max(contentW, child->box.size.x - 2.f * kMenuPaddingX);
		}
		else {
			contentW = std::max(contentW, child->box.size.x);
		}
		contentH += child->box.size.y;
	}

	MenuState* state = menuState(this);
	float wantedH = contentH + 2.f * kMenuPaddingY;
	float availableH = parent ? std::max(60.f, parent->box.size.y - kMenuVerticalMargin) : wantedH;
	float visibleH = std::min(wantedH, availableH);
	if (state) {
		state->maxScroll = std::max(0.f, wantedH - visibleH);
		state->scroll = math::clamp(state->scroll, 0.f, state->maxScroll);
	}
	float scroll = state ? state->scroll : 0.f;
	box.size = math::Vec(contentW + 2.f * kMenuPaddingX, visibleH);

	auto layoutChildren = [&]() {
		if (header) {
			header->box.pos = math::Vec(0.f, -scroll);
			header->box.size.x = box.size.x;
		}
		float y = (header ? header->box.size.y + kMenuPaddingY : kMenuPaddingY) - scroll;
		for (widget::Widget* child : children) {
			if (!child->visible || child == header)
				continue;
			child->box.pos = math::Vec(kMenuPaddingX, y);
			child->box.size.x = contentW;
			y += child->box.size.y;
		}
	};
	layoutChildren();

	// Keep the keyboard-focused entry visible when navigating long menus.
	if (state && state->keyboardItem && state->keyboardItem->visible) {
		float itemTop = state->keyboardItem->box.pos.y;
		float itemBottom = itemTop + state->keyboardItem->box.size.y;
		float viewTop = kMenuPaddingY;
		float viewBottom = visibleH - kMenuPaddingY;
		float delta = 0.f;
		if (itemTop < viewTop)
			delta = itemTop - viewTop;
		else if (itemBottom > viewBottom)
			delta = itemBottom - viewBottom;
		if (std::fabs(delta) > 0.01f) {
			state->scroll = math::clamp(state->scroll + delta, 0.f, state->maxScroll);
			scroll = state->scroll;
			layoutChildren();
		}
	}

	// Fit inside parent
	assert(parent);
	box = box.nudge(parent->box.zeroPos());
}

void Menu::draw(const DrawArgs& args) {
	const app::theme::Palette p = app::theme::palette();
	style::drawShadow(args.vg, math::Rect(math::Vec(), box.size), 8.f, p.shadow);
	style::drawPanel(args.vg, math::Rect(math::Vec(), box.size), 8.f, p.panel, p.borderStrong);

	// Clip scrolling entries inside the panel.
	nvgSave(args.vg);
	nvgScissor(args.vg, 1.f, 1.f, std::max(0.f, box.size.x - 2.f), std::max(0.f, box.size.y - 2.f));
	Widget::draw(args);
	nvgRestore(args.vg);

	MenuState* state = menuState(this);
	float maxScroll = state ? state->maxScroll : 0.f;
	float scroll = state ? state->scroll : 0.f;
	if (maxScroll > 0.f) {
		float trackX = box.size.x - 5.f;
		float trackY = 8.f;
		float trackH = std::max(4.f, box.size.y - 16.f);
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, trackX, trackY, 3.f, trackH, 1.5f);
		nvgFillColor(args.vg, p.controlBg);
		nvgFill(args.vg);
		float viewFrac = (box.size.y) / (box.size.y + maxScroll);
		float thumbH = std::max(14.f, trackH * viewFrac);
		float thumbY = trackY + (trackH - thumbH) * math::clamp(scroll / maxScroll, 0.f, 1.f);
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, trackX, thumbY, 3.f, thumbH, 1.5f);
		nvgFillColor(args.vg, p.muted);
		nvgFill(args.vg);
	}
}

void Menu::onHoverScroll(const HoverScrollEvent& e) {
	MenuState* state = menuState(this);
	if (state && state->maxScroll > 0.f) {
		state->scroll = math::clamp(state->scroll - e.scrollDelta.y, 0.f, state->maxScroll);
		return;
	}
	if (parent && !parent->box.contains(box))
		box.pos.y += e.scrollDelta.y;
}


} // namespace ui
} // namespace rack
