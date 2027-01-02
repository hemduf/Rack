#include <ui/ProgressBar.hpp>
#include <ui/Icon.hpp>

#include "../UiCaches.hpp"


namespace rack {
namespace ui {


ProgressBar::ProgressBar() {
	box.size.y = BND_WIDGET_HEIGHT;
}

void ProgressBar::draw(const DrawArgs& args) {
	float progress = quantity ? quantity->getScaledValue() : 0.f;
	std::string text = quantity ? quantity->getString() : "";
	IconSpec icon = getIcon(this);
	NVGcolor iconColor;
	{
		blendish::ContextLock blendishLock(args.vg);
		bndSlider(args.vg, 0.0, 0.0, box.size.x, box.size.y, BND_CORNER_ALL, BND_DEFAULT, progress, text.c_str(), NULL);
		iconColor = bndGetTheme()->sliderTheme.textColor;
	}
	if (!icon.name.empty()) {
		drawIcon(args.vg, icon.name, math::Vec(8.f, (box.size.y - icon.size) * 0.5f), icon.size, iconColor);
	}
}


} // namespace ui
} // namespace rack
