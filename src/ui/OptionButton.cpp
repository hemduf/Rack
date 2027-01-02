#include <ui/OptionButton.hpp>
#include <ui/Icon.hpp>
#include <context.hpp>

#include "../UiCaches.hpp"


namespace rack {
namespace ui {


void OptionButton::draw(const DrawArgs& args) {
	BNDwidgetState state = BND_DEFAULT;
	if (APP->event->getHoveredWidget() == this)
		state = BND_HOVER;
	if (quantity) {
		if (quantity->isMax())
			state = BND_ACTIVE;
	}

	std::string text = this->text;
	if (text.empty() && quantity)
		text = quantity->getLabel();
	IconSpec icon = getIcon(this);
	if (icon.name.empty()) {
		blendish::ContextLock blendishLock(args.vg);
		bndOptionButton(args.vg, 0.0, 0.0, INFINITY, box.size.y, state, text.c_str());
	}
	else {
		NVGcolor color;
		{
			blendish::ContextLock blendishLock(args.vg);
			bndOptionButton(args.vg, 0.0, 0.0, INFINITY, box.size.y, state, "");
			color = bndTextColor(&bndGetTheme()->optionTheme, state);
		}
		drawIconLabelLeft(args.vg, icon.name, text, math::Rect(math::Vec(), box.size), icon.size, icon.gap, 12.f, color);
	}
}


} // namespace ui
} // namespace rack
