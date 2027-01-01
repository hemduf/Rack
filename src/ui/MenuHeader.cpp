#include <ui/MenuHeader.hpp>
#include <ui/Style.hpp>
#include <app/Theme.hpp>
#include <context.hpp>

#include <algorithm>


namespace rack {
namespace ui {


static const float kHeaderPadLeft = 18.f;
static const float kHeaderPadRight = 18.f;
static const float kHeaderPadTop = 12.f;
static const float kHeaderPadBottom = 11.f;
static const float kHeaderTitleSize = 13.f;
static const float kHeaderSubtitleSize = 11.f;
static const float kHeaderTitleLine = 17.f;
static const float kHeaderSubtitleLine = 14.f;
static const float kHeaderSubtitleGap = 2.f;


void MenuHeader::step() {
	NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
	float titleW = style::measureText(vg, title, kHeaderTitleSize, style::FONT_SEMIBOLD);
	float subtitleW = subtitle.empty() ? 0.f : style::measureText(vg, subtitle, kHeaderSubtitleSize, style::FONT_REGULAR);
	box.size.x = std::max(titleW, subtitleW) + kHeaderPadLeft + kHeaderPadRight;
	box.size.y = kHeaderPadTop + kHeaderTitleLine + (subtitle.empty() ? 0.f : kHeaderSubtitleGap + kHeaderSubtitleLine) + kHeaderPadBottom;
	Widget::step();
}

void MenuHeader::draw(const DrawArgs& args) {
	const app::theme::Palette p = app::theme::palette();
	NVGcontext* vg = args.vg;
	float w = box.size.x;
	float h = box.size.y;

	// Translucent band spanning the full menu width, rounded on the top corners.
	nvgBeginPath(vg);
	nvgRoundedRectVarying(vg, 1.f, 1.f, std::max(0.f, w - 2.f), std::max(0.f, h - 1.f), 7.f, 7.f, 0.f, 0.f);
	nvgFillColor(vg, p.accentSoft);
	nvgFill(vg);

	// Subtle separator highlighting the action section below the header.
	nvgBeginPath(vg);
	nvgMoveTo(vg, 1.f, h - 0.5f);
	nvgLineTo(vg, w - 1.f, h - 0.5f);
	nvgStrokeWidth(vg, 1.f);
	nvgStrokeColor(vg, p.separator);
	nvgStroke(vg);

	style::drawText(vg, title, kHeaderPadLeft, kHeaderPadTop + kHeaderTitleLine * 0.5f,
		kHeaderTitleSize, style::FONT_SEMIBOLD, p.text);
	if (!subtitle.empty()) {
		style::drawText(vg, subtitle, kHeaderPadLeft,
			kHeaderPadTop + kHeaderTitleLine + kHeaderSubtitleGap + kHeaderSubtitleLine * 0.5f,
			kHeaderSubtitleSize, style::FONT_REGULAR, p.muted);
	}
}


} // namespace ui
} // namespace rack
