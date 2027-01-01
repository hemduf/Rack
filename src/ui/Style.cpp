#include <ui/Style.hpp>
#include <app/Theme.hpp>
#include <asset.hpp>
#include <context.hpp>
#include <window/Window.hpp>

#include <algorithm>
#include <memory>


namespace rack {
namespace ui {
namespace style {


static NVGcontext* gFontVg = NULL;
static int gFontRegular = -1;
static int gFontMedium = -1;
static int gFontSemiBold = -1;


static void ensureFonts(NVGcontext* vg) {
	if (!vg || !APP || !APP->window)
		return;
	if (vg == gFontVg && gFontMedium >= 0)
		return;
	gFontVg = vg;
	std::shared_ptr<window::Font> regular = APP->window->loadFont(asset::system("res/fonts/Inter-Regular.ttf"));
	std::shared_ptr<window::Font> medium = APP->window->loadFont(asset::system("res/fonts/Inter-Medium.ttf"));
	std::shared_ptr<window::Font> semiBold = APP->window->loadFont(asset::system("res/fonts/Inter-SemiBold.ttf"));
	gFontRegular = regular ? regular->handle : -1;
	gFontMedium = medium ? medium->handle : -1;
	gFontSemiBold = semiBold ? semiBold->handle : -1;
	if (gFontRegular < 0)
		gFontRegular = gFontMedium;
	if (gFontMedium < 0)
		gFontMedium = gFontRegular;
	if (gFontSemiBold < 0)
		gFontSemiBold = gFontMedium;
	if (gFontRegular < 0 && APP->window->uiFont)
		gFontRegular = gFontMedium = gFontSemiBold = APP->window->uiFont->handle;
}


int fontId(NVGcontext* vg, int weight) {
	ensureFonts(vg);
	if (weight == FONT_SEMIBOLD)
		return gFontSemiBold;
	if (weight == FONT_MEDIUM)
		return gFontMedium;
	return gFontRegular;
}


void drawText(NVGcontext* vg, const std::string& text, float x, float y, float fontSize, int weight, NVGcolor color,
              int align) {
	if (!vg || text.empty())
		return;
	int font = fontId(vg, weight);
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, fontSize);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, text.c_str(), NULL);
}


float measureText(NVGcontext* vg, const std::string& text, float fontSize, int weight) {
	if (!vg || text.empty())
		return 0.f;
	int font = fontId(vg, weight);
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, fontSize);
	return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
}


static void popUtf8Codepoint(std::string& s) {
	while (!s.empty()) {
		unsigned char c = (unsigned char) s.back();
		s.pop_back();
		if ((c & 0xC0) != 0x80)
			break;
	}
}


std::string ellipsize(NVGcontext* vg, const std::string& text, float fontSize, int weight, float maxWidth) {
	if (text.empty() || maxWidth <= 0.f)
		return "";
	if (measureText(vg, text, fontSize, weight) <= maxWidth)
		return text;
	const std::string ellipsis = "…";
	std::string s = text;
	while (!s.empty() && measureText(vg, s + ellipsis, fontSize, weight) > maxWidth)
		popUtf8Codepoint(s);
	return s + ellipsis;
}


void drawPanel(NVGcontext* vg, const math::Rect& r, float radius, NVGcolor fill, NVGcolor border) {
	if (!vg)
		return;
	nvgBeginPath(vg);
	nvgRoundedRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, std::max(0.f, r.size.x - 1.f), std::max(0.f, r.size.y - 1.f), radius);
	if (fill.a > 0.f) {
		nvgFillColor(vg, fill);
		nvgFill(vg);
	}
	if (border.a > 0.02f) {
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, border);
		nvgStroke(vg);
	}
}


void drawShadow(NVGcontext* vg, const math::Rect& r, float radius, NVGcolor shadow) {
	if (!vg || shadow.a <= 0.f)
		return;
	nvgBeginPath(vg);
	nvgRect(vg, r.pos.x - 20.f, r.pos.y - 10.f, r.size.x + 40.f, r.size.y + 40.f);
	nvgFillPaint(vg, nvgBoxGradient(vg, r.pos.x, r.pos.y + 4.f, r.size.x, r.size.y, radius + 10.f, 28.f,
		shadow, color::BLACK_TRANSPARENT));
	nvgFill(vg);
}


} // namespace style
} // namespace ui
} // namespace rack
