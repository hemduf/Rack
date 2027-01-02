#include <algorithm>
#include <ui/Style.hpp>
#include <cctype>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include <nanovg.h>
#include <asset.hpp>
#include <color.hpp>
#include <context.hpp>
#include <helpers.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <system.hpp>
#include <window/Window.hpp>

#include <app/Browser.hpp>
#include <app/Theme.hpp>
#include <ui/Icon.hpp>
#include <ui/TextField.hpp>
#include <ui/Tooltip.hpp>
#include <ui/common.hpp>

#include "BrowserInternal.hpp"
#include "../UiCaches.hpp"


namespace rack {
namespace app {
namespace browser {


struct BrowserFontHandles {
	int regular = -1;
	int medium = -1;
	int semiBold = -1;
};


static std::mutex& browserFontMutex() {
	static std::mutex* m = new std::mutex;
	return *m;
}


static std::map<NVGcontext*, BrowserFontHandles>& browserFontCache() {
	// Keyed by NVGcontext* so alternating/parallel editors use their own handles.
	static std::map<NVGcontext*, BrowserFontHandles>* cache = new std::map<NVGcontext*, BrowserFontHandles>;
	return *cache;
}


static int selectBrowserFont(const BrowserFontHandles& h, int weight) {
	if (weight == B_FONT_SEMIBOLD)
		return h.semiBold;
	if (weight == B_FONT_MEDIUM)
		return h.medium;
	return h.regular;
}


void resetBrowserFonts() {
	std::lock_guard<std::mutex> lock(browserFontMutex());
	browserFontCache().clear();
}


void resetBrowserFontsForContext(NVGcontext* vg) {
	if (!vg)
		return;
	std::lock_guard<std::mutex> lock(browserFontMutex());
	browserFontCache().erase(vg);
}


void ensureBrowserFonts(NVGcontext* vg) {
	if (!vg || !APP || !APP->window)
		return;
	{
		std::lock_guard<std::mutex> lock(browserFontMutex());
		auto it = browserFontCache().find(vg);
		if (it != browserFontCache().end() && it->second.medium >= 0)
			return;
	}
	BrowserFontHandles handles;
	handles.regular = ui::style::fontId(vg, ui::style::FONT_REGULAR);
	handles.medium = ui::style::fontId(vg, ui::style::FONT_MEDIUM);
	handles.semiBold = ui::style::fontId(vg, ui::style::FONT_SEMIBOLD);
	std::lock_guard<std::mutex> lock(browserFontMutex());
	browserFontCache()[vg] = handles;
}


int browserFontId(int weight) {
	NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
	if (!vg)
		return -1;
	ensureBrowserFonts(vg);
	std::lock_guard<std::mutex> lock(browserFontMutex());
	auto it = browserFontCache().find(vg);
	if (it == browserFontCache().end())
		return -1;
	return selectBrowserFont(it->second, weight);
}


static int browserFontForVg(NVGcontext* vg, int weight) {
	if (!vg)
		return -1;
	ensureBrowserFonts(vg);
	std::lock_guard<std::mutex> lock(browserFontMutex());
	auto it = browserFontCache().find(vg);
	if (it == browserFontCache().end())
		return -1;
	return selectBrowserFont(it->second, weight);
}


void browserText(NVGcontext* vg, const std::string& text, float x, float y, float size, int weight, NVGcolor color,
                 int align) {
	if (!vg || text.empty())
		return;
	int font = browserFontForVg(vg, weight);
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, text.c_str(), NULL);
}

float browserMeasure(NVGcontext* vg, const std::string& text, float size, int weight) {
	if (!vg || text.empty())
		return 0.f;
	int font = browserFontForVg(vg, weight);
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
}

static void popBrowserUtf8Codepoint(std::string& s) {
	while (!s.empty()) {
		unsigned char c = (unsigned char) s.back();
		s.pop_back();
		if ((c & 0xC0) != 0x80)
			break;
	}
}

std::string browserEllipsize(NVGcontext* vg, const std::string& text, float size, int weight, float maxWidth) {
	if (text.empty() || maxWidth <= 0.f)
		return "";
	if (browserMeasure(vg, text, size, weight) <= maxWidth)
		return text;
	std::string s = text;
	const std::string ellipsis = "…";
	while (!s.empty() && browserMeasure(vg, s + ellipsis, size, weight) > maxWidth)
		popBrowserUtf8Codepoint(s);
	return s + ellipsis;
}

void drawBrowserControl(NVGcontext* vg, const math::Rect& r, const std::string& label, const std::string& icon,
                               bool hover, bool pressed, bool active, bool disabled, bool choiceArrow, NVGcolor activeColor) {
	const theme::Palette& p = theme::palette();
	NVGcolor bg = p.controlBg;
	NVGcolor border = p.border;
	NVGcolor fg = p.text;
	if (disabled) {
		bg = color::alpha(p.controlBg, 0.5f);
		border = color::alpha(p.border, 0.5f);
		fg = color::alpha(p.muted, 0.5f);
	}
	else if (active) {
		bg = color::alpha(activeColor, 0.16f);
		border = color::alpha(activeColor, 0.65f);
	}
	else if (hover) {
		bg = p.controlHover;
		border = color::alpha(p.muted, 0.85f);
	}
	if (pressed)
		bg = color::lerp(bg, p.text, 0.08f);

	nvgBeginPath(vg);
	nvgRoundedRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, std::max(0.f, r.size.x - 1.f), std::max(0.f, r.size.y - 1.f), 6.f);
	nvgFillColor(vg, bg);
	nvgFill(vg);
	nvgStrokeWidth(vg, 1.f);
	nvgStrokeColor(vg, border);
	nvgStroke(vg);

	const float fontSize = 11.5f;
	float cy = r.pos.y + r.size.y * 0.5f;
	float iconW = icon.empty() ? 0.f : 14.f;
	if (choiceArrow) {
		float x = r.pos.x + 9.f;
		if (!icon.empty()) {
			ui::drawIcon(vg, icon, math::Vec(x, cy - 7.f), 14.f, active ? activeColor : fg);
			x += iconW + 6.f;
		}
		float arrowX = r.pos.x + r.size.x - 9.f - 12.f;
		float maxTextW = std::max(0.f, arrowX - 4.f - x);
		if (!label.empty() && maxTextW > 0.f)
			browserText(vg, browserEllipsize(vg, label, fontSize, B_FONT_MEDIUM, maxTextW), x, cy, fontSize, B_FONT_MEDIUM, fg);
		NVGcolor arrowColor = color::alpha(fg, (hover || active) ? 0.85f : 0.6f);
		ui::drawIcon(vg, "chevron-down", math::Vec(arrowX, cy - 6.f), 12.f, arrowColor);
		return;
	}
	bool hasLabel = !label.empty();
	std::string displayLabel = label;
	float maxLabelW = std::max(0.f, r.size.x - 12.f - iconW - ((icon.empty() || !hasLabel) ? 0.f : 6.f));
	float labelW = hasLabel ? browserMeasure(vg, displayLabel, fontSize, B_FONT_MEDIUM) : 0.f;
	if (hasLabel && labelW > maxLabelW) {
		displayLabel = browserEllipsize(vg, displayLabel, fontSize, B_FONT_MEDIUM, maxLabelW);
		labelW = browserMeasure(vg, displayLabel, fontSize, B_FONT_MEDIUM);
	}
	float gap = (icon.empty() || !hasLabel) ? 0.f : 6.f;
	float totalW = iconW + gap + labelW;
	float x = r.pos.x + std::max(6.f, (r.size.x - totalW) * 0.5f);
	if (!icon.empty()) {
		ui::drawIcon(vg, icon, math::Vec(x, cy - 7.f), 14.f, active ? activeColor : fg);
		x += iconW + gap;
	}
	if (hasLabel)
		browserText(vg, displayLabel, x, cy, fontSize, B_FONT_MEDIUM, fg);
}


void browserParagraph(NVGcontext* vg, const std::string& text, float cx, float y, float width, float size, int weight, NVGcolor color) {
	if (!vg || text.empty())
		return;
	int font = browserFontForVg(vg, weight);
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_TOP);
	nvgFillColor(vg, color);
	nvgTextBox(vg, cx - width * 0.5f, y, width, text.c_str(), NULL);
}


static const float kTextFieldFontSize = 12.5f;

int chromeTextFieldPos(const ui::TextField& field, math::Vec mousePos, const math::Rect& box, float iconPadding, float rightPadding) {
	if (!APP || !APP->window)
		return 0;
	NVGcontext* vg = APP->window->vg;
	int byteLen = (int) field.text.size();
	int cursor = (int) math::clamp((float) field.cursor, 0.f, (float) byteLen);
	float visibleW = std::max(0.f, box.size.x - iconPadding - rightPadding);
	float cursorX = browserMeasure(vg, field.text.substr(0, cursor), kTextFieldFontSize, B_FONT_MEDIUM);
	float shift = std::max(0.f, cursorX - visibleW);
	float x = mousePos.x - iconPadding + shift;
	int bestPos = 0;
	float bestDist = std::fabs(x);
	size_t bytePos = 0;
	while (bytePos < field.text.size()) {
		size_t next = string::UTF8NextCodepoint(field.text, bytePos);
		if (next <= bytePos)
			break;
		float w = browserMeasure(vg, field.text.substr(0, next), kTextFieldFontSize, B_FONT_MEDIUM);
		float dist = std::fabs(x - w);
		if (dist < bestDist) {
			bestDist = dist;
			bestPos = (int) next;
		}
		bytePos = next;
	}
	return bestPos;
}

void drawChromeTextField(NVGcontext* vg, const math::Rect& r, const ui::TextField& field, const std::string& icon,
                               float iconPadding, float rightPadding, bool selected, bool hover, bool showClear, bool clearHover) {
	const theme::Palette& p = theme::palette();
	NVGcolor border = selected ? p.accent : (hover ? color::alpha(p.muted, 0.9f) : p.border);
	nvgBeginPath(vg);
	nvgRoundedRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, std::max(0.f, r.size.x - 1.f), std::max(0.f, r.size.y - 1.f), 7.f);
	nvgFillColor(vg, p.controlBg);
	nvgFill(vg);
	nvgStrokeWidth(vg, selected ? 1.4f : 1.f);
	nvgStrokeColor(vg, border);
	nvgStroke(vg);

	if (!icon.empty()) {
		NVGcolor ic = selected ? p.text : color::alpha(p.muted, 0.9f);
		ui::drawIcon(vg, icon, math::Vec(r.pos.x + 10.f, r.pos.y + (r.size.y - 15.f) * 0.5f), 15.f, ic);
	}
	if (showClear) {
		float cx = r.pos.x + r.size.x - 20.f;
		float cy = r.pos.y + r.size.y * 0.5f;
		if (clearHover) {
			nvgBeginPath(vg);
			nvgCircle(vg, cx, cy, 10.f);
			nvgFillColor(vg, color::alpha(p.text, 0.12f));
			nvgFill(vg);
		}
		ui::drawIcon(vg, "x", math::Vec(cx - 5.f, cy - 5.f), 10.f, clearHover ? p.text : color::alpha(p.muted, 0.9f));
	}

	const std::string& text = field.text;
	int byteLen = (int) text.size();
	int cursor = (int) math::clamp((float) field.cursor, 0.f, (float) byteLen);
	int sel = (int) math::clamp((float) field.selection, 0.f, (float) byteLen);
	int begin = std::min(cursor, sel);
	int end = std::max(cursor, sel);
	float innerX = r.pos.x + iconPadding;
	float visibleW = std::max(0.f, r.size.x - iconPadding - rightPadding);
	float textY = r.pos.y + r.size.y * 0.5f;
	float cursorX = browserMeasure(vg, text.substr(0, cursor), kTextFieldFontSize, B_FONT_MEDIUM);
	float shift = std::max(0.f, cursorX - visibleW);

	nvgSave(vg);
	nvgScissor(vg, r.pos.x + iconPadding - 1.f, r.pos.y + 1.f, visibleW + 2.f, std::max(0.f, r.size.y - 2.f));
	if (text.empty()) {
		std::string placeholder = browserEllipsize(vg, field.placeholder, kTextFieldFontSize, B_FONT_REGULAR, visibleW);
		browserText(vg, placeholder, innerX, textY, kTextFieldFontSize, B_FONT_REGULAR, color::alpha(p.muted, 0.82f));
	}
	else {
		if (end > begin) {
			float sx0 = innerX + browserMeasure(vg, text.substr(0, begin), kTextFieldFontSize, B_FONT_MEDIUM) - shift;
			float sx1 = innerX + browserMeasure(vg, text.substr(0, end), kTextFieldFontSize, B_FONT_MEDIUM) - shift;
			nvgBeginPath(vg);
			nvgRect(vg, sx0, r.pos.y + 5.f, std::max(1.f, sx1 - sx0), std::max(0.f, r.size.y - 10.f));
			nvgFillColor(vg, color::alpha(p.accent, 0.30f));
			nvgFill(vg);
		}
		browserText(vg, text, innerX - shift, textY, kTextFieldFontSize, B_FONT_MEDIUM, p.text);
		if (selected) {
			double t = std::fmod(system::getTime(), 1.0);
			if (t < 0.55) {
				float cx = innerX + cursorX - shift;
				nvgBeginPath(vg);
				nvgRect(vg, cx, r.pos.y + 6.f, 1.5f, std::max(0.f, r.pos.y + r.size.y - 6.f - (r.pos.y + 6.f)));
				nvgFillColor(vg, p.accent);
				nvgFill(vg);
			}
		}
	}
	nvgRestore(vg);
}

void showBrowserTooltip(ui::Tooltip** tooltip, const std::string& text) {
	if (!tooltip)
		return;
	if (*tooltip) {
		(*tooltip)->requestDelete();
		*tooltip = NULL;
	}
	if (text.empty())
		return;
	*tooltip = new ui::Tooltip;
	(*tooltip)->text = text;
	if (APP && APP->scene)
		APP->scene->addChild(*tooltip);
}

void hideBrowserTooltip(ui::Tooltip** tooltip) {
	if (!tooltip || !*tooltip)
		return;
	(*tooltip)->requestDelete();
	*tooltip = NULL;
}


} // namespace browser
} // namespace app
} // namespace rack
