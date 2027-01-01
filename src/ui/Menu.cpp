#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuHeader.hpp>
#include <ui/Style.hpp>
#include <app/Theme.hpp>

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

	float wantedH = contentH + 2.f * kMenuPaddingY;
	float availableH = parent ? std::max(60.f, parent->box.size.y - kMenuVerticalMargin) : wantedH;
	float visibleH = std::min(wantedH, availableH);
	maxScroll = std::max(0.f, wantedH - visibleH);
	scroll = math::clamp(scroll, 0.f, maxScroll);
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
	if (keyboardItem && keyboardItem->visible) {
		float itemTop = keyboardItem->box.pos.y;
		float itemBottom = itemTop + keyboardItem->box.size.y;
		float viewTop = kMenuPaddingY;
		float viewBottom = visibleH - kMenuPaddingY;
		float delta = 0.f;
		if (itemTop < viewTop)
			delta = itemTop - viewTop;
		else if (itemBottom > viewBottom)
			delta = itemBottom - viewBottom;
		if (std::fabs(delta) > 0.01f) {
			scroll = math::clamp(scroll + delta, 0.f, maxScroll);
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
	if (maxScroll > 0.f) {
		scroll = math::clamp(scroll - e.scrollDelta.y, 0.f, maxScroll);
		return;
	}
	if (parent && !parent->box.contains(box))
		box.pos.y += e.scrollDelta.y;
}


} // namespace ui
} // namespace rack
