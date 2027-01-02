#include <ui/ChoiceButton.hpp>
#include <ui/Icon.hpp>
#include <context.hpp>

#include "../UiCaches.hpp"


namespace rack {
namespace ui {


void ChoiceButton::draw(const DrawArgs& args) {
	BNDwidgetState state = BND_DEFAULT;
	if (APP->event->getHoveredWidget() == this)
		state = BND_HOVER;
	if (APP->event->getDraggedWidget() == this)
		state = BND_ACTIVE;

	std::string text = this->text;
	if (text.empty() && quantity)
		text = quantity->getLabel();
	IconSpec icon = getIcon(this);
	if (icon.name.empty()) {
		blendish::ContextLock blendishLock(args.vg);
		bndChoiceButton(args.vg, 0.0, 0.0, box.size.x, box.size.y, BND_CORNER_NONE, state, -1, text.c_str());
	}
	else {
		NVGcolor color;
		{
			blendish::ContextLock blendishLock(args.vg);
			bndChoiceButton(args.vg, 0.0, 0.0, box.size.x, box.size.y, BND_CORNER_NONE, state, -1, "");
			color = bndTextColor(&bndGetTheme()->choiceTheme, state);
		}
		drawIconLabelLeft(args.vg, icon.name, text, math::Rect(math::Vec(), box.size), icon.size, icon.gap, 10.f, color);
	}
}


} // namespace ui
} // namespace rack
