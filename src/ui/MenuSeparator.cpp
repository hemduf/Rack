#include <ui/MenuSeparator.hpp>
#include <app/Theme.hpp>


namespace rack {
namespace ui {


MenuSeparator::MenuSeparator() {
	box.size.y = 13.f;
}

void MenuSeparator::draw(const DrawArgs& args) {
	const app::theme::Palette p = app::theme::palette();
	nvgBeginPath(args.vg);
	const float margin = 8.f;
	nvgMoveTo(args.vg, margin, box.size.y * 0.5f);
	nvgLineTo(args.vg, box.size.x - margin, box.size.y * 0.5f);
	nvgStrokeWidth(args.vg, 1.f);
	nvgStrokeColor(args.vg, p.separator);
	nvgStroke(args.vg);
}


} // namespace ui
} // namespace rack
