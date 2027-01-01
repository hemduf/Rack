#include <ui/MenuLabel.hpp>
#include <ui/Style.hpp>
#include <app/Theme.hpp>
#include <context.hpp>


namespace rack {
namespace ui {


void MenuLabel::draw(const DrawArgs& args) {
	const app::theme::Palette p = app::theme::palette();
	style::drawText(args.vg, text, 12.f, box.size.y * 0.5f, 11.f, style::FONT_MEDIUM, p.muted);
}

void MenuLabel::step() {
	box.size.y = 26.f;
	NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
	box.size.x = style::measureText(vg, text, 11.f, style::FONT_MEDIUM) + 24.f;
	Widget::step();
}


} // namespace ui
} // namespace rack
