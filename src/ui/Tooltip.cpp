#include <ui/Tooltip.hpp>
#include <ui/Style.hpp>
#include <app/Scene.hpp>
#include <app/Theme.hpp>
#include <context.hpp>

#include <algorithm>
#include <vector>


namespace rack {
namespace ui {


static const float kTooltipFontSize = 11.5f;
static const float kTooltipMaxTextWidth = 300.f;
static const float kTooltipPaddingX = 9.f;
static const float kTooltipPaddingY = 6.f;
static const float kTooltipLineHeight = 15.5f;


static size_t nextCodepointLength(const std::string& s, size_t pos) {
	unsigned char c = (unsigned char) s[pos];
	if ((c & 0x80) == 0)
		return 1;
	if ((c & 0xE0) == 0xC0)
		return std::min<size_t>(2, s.size() - pos);
	if ((c & 0xF0) == 0xE0)
		return std::min<size_t>(3, s.size() - pos);
	if ((c & 0xF8) == 0xF0)
		return std::min<size_t>(4, s.size() - pos);
	return 1;
}


static void appendSplitWord(NVGcontext* vg, const std::string& word, std::vector<std::string>& lines) {
	if (word.empty())
		return;
	if (style::measureText(vg, word, kTooltipFontSize, style::FONT_MEDIUM) <= kTooltipMaxTextWidth) {
		lines.push_back(word);
		return;
	}
	std::string chunk;
	size_t pos = 0;
	while (pos < word.size()) {
		size_t len = nextCodepointLength(word, pos);
		std::string next = chunk + word.substr(pos, len);
		if (!chunk.empty() && style::measureText(vg, next, kTooltipFontSize, style::FONT_MEDIUM) > kTooltipMaxTextWidth) {
			lines.push_back(chunk);
			chunk = word.substr(pos, len);
		}
		else {
			chunk = next;
		}
		pos += len;
	}
	if (!chunk.empty())
		lines.push_back(chunk);
}


static std::vector<std::string> wrapTooltip(NVGcontext* vg, const std::string& text) {
	std::vector<std::string> lines;
	size_t start = 0;
	while (start <= text.size()) {
		size_t newline = text.find('\n', start);
		std::string paragraph = text.substr(start, newline == std::string::npos ? std::string::npos : newline - start);
		if (paragraph.empty()) {
			lines.push_back("");
		}
		else {
			std::string current;
			size_t pos = 0;
			while (pos < paragraph.size()) {
				while (pos < paragraph.size() && paragraph[pos] == ' ')
					pos++;
				size_t space = paragraph.find(' ', pos);
				std::string word = paragraph.substr(pos, space == std::string::npos ? std::string::npos : space - pos);
				if (word.empty())
					break;
				std::string candidate = current.empty() ? word : current + " " + word;
				if (style::measureText(vg, candidate, kTooltipFontSize, style::FONT_MEDIUM) <= kTooltipMaxTextWidth) {
					current = candidate;
				}
				else {
					if (!current.empty())
						lines.push_back(current);
					current.clear();
					if (style::measureText(vg, word, kTooltipFontSize, style::FONT_MEDIUM) > kTooltipMaxTextWidth) {
						appendSplitWord(vg, word, lines);
						// Keep the remaining current empty; next word starts a fresh line.
					}
					else {
						current = word;
					}
				}
				if (space == std::string::npos)
					break;
				pos = space + 1;
			}
			if (!current.empty())
				lines.push_back(current);
		}
		if (newline == std::string::npos)
			break;
		start = newline + 1;
	}
	if (lines.empty())
		lines.push_back("");
	return lines;
}


void Tooltip::step() {
	NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
	std::vector<std::string> lines = wrapTooltip(vg, text);
	float textW = 0.f;
	for (const std::string& line : lines)
		textW = std::max(textW, style::measureText(vg, line, kTooltipFontSize, style::FONT_MEDIUM));
	box.size = math::Vec(textW + 2.f * kTooltipPaddingX, lines.size() * kTooltipLineHeight + 2.f * kTooltipPaddingY);
	// Position near cursor. This assumes that the Tooltip is added to the root widget.
	box.pos = APP->scene->mousePos.plus(math::Vec(14, 16));
	// Fit inside parent
	assert(parent);
	box = box.nudge(parent->box.zeroPos());

	Widget::step();
}

void Tooltip::draw(const DrawArgs& args) {
	const app::theme::Palette p = app::theme::palette();
	style::drawShadow(args.vg, math::Rect(math::Vec(), box.size), 5.f, p.shadow);
	style::drawPanel(args.vg, math::Rect(math::Vec(), box.size), 5.f, p.panel, p.borderStrong);
	std::vector<std::string> lines = wrapTooltip(args.vg, text);
	float y = kTooltipPaddingY + kTooltipLineHeight * 0.5f;
	for (const std::string& line : lines) {
		style::drawText(args.vg, line, kTooltipPaddingX, y, kTooltipFontSize, style::FONT_MEDIUM, p.text);
		y += kTooltipLineHeight;
	}
	Widget::draw(args);
}


} // namespace ui
} // namespace rack
