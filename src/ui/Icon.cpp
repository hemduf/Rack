#include <ui/Icon.hpp>
#include <ui/common.hpp>
#include <asset.hpp>
#include <context.hpp>
#include <window/Svg.hpp>
#include <window/Window.hpp>
#include <widget/Widget.hpp>

#include <mutex>
#include <unordered_map>

#include "../UiCaches.hpp"


namespace rack {
namespace ui {


static std::mutex& iconMutex() {
	// Intentionally leaked so widget destructors can safely unregister during shutdown.
	static std::mutex* m = new std::mutex;
	return *m;
}


static std::unordered_map<const widget::Widget*, IconSpec>& iconTable() {
	// Intentionally leaked so widget destructors can safely unregister during shutdown.
	static auto* table = new std::unordered_map<const widget::Widget*, IconSpec>();
	return *table;
}


static std::unordered_map<std::string, std::shared_ptr<window::Svg>>& iconSvgCache() {
	// Parsed SVGs are immutable geometry, but the map itself is shared across
	// contexts/threads and must be synchronized.
	static auto* cache = new std::unordered_map<std::string, std::shared_ptr<window::Svg>>();
	return *cache;
}


void clearIconCaches() {
	{
		std::lock_guard<std::mutex> lock(iconMutex());
		iconTable().clear();
		iconSvgCache().clear();
	}
}


void setIcon(widget::Widget* widget, const std::string& name, float size, float gap) {
	if (!widget)
		return;
	std::lock_guard<std::mutex> lock(iconMutex());
	IconSpec& spec = iconTable()[widget];
	spec.name = name;
	spec.size = size;
	spec.gap = gap;
}


void setIconPadding(widget::Widget* widget, float padding) {
	if (!widget)
		return;
	std::lock_guard<std::mutex> lock(iconMutex());
	iconTable()[widget].padding = padding;
}


IconSpec getIcon(const widget::Widget* widget) {
	if (!widget)
		return IconSpec();
	std::lock_guard<std::mutex> lock(iconMutex());
	auto it = iconTable().find(widget);
	if (it == iconTable().end())
		return IconSpec();
	return it->second;
}


void removeIcon(const widget::Widget* widget) {
	if (!widget)
		return;
	std::lock_guard<std::mutex> lock(iconMutex());
	iconTable().erase(widget);
}


void drawIcon(NVGcontext* vg, const std::string& name, math::Vec pos, float size, NVGcolor color) {
	if (!vg || name.empty() || size <= 0.f)
		return;
	// Icons are immutable bundled SVGs: cache the loaded handle per name instead
	// of re-forming the asset path and looking it up in Svg::load on every draw.
	std::shared_ptr<window::Svg> svg;
	{
		std::lock_guard<std::mutex> lock(iconMutex());
		auto it = iconSvgCache().find(name);
		if (it != iconSvgCache().end())
			svg = it->second;
	}
	if (!svg) {
		std::shared_ptr<window::Svg> loaded = window::Svg::load(asset::system("res/icons/" + name + ".svg"));
		std::lock_guard<std::mutex> lock(iconMutex());
		auto it = iconSvgCache().find(name);
		if (it != iconSvgCache().end())
			svg = it->second;
		else {
			iconSvgCache()[name] = loaded;
			svg = loaded;
		}
	}
	if (!svg)
		return;
	nvgSave(vg);
	nvgTranslate(vg, pos.x, pos.y);
	nvgScale(vg, size / 24.f, size / 24.f);
	nvgGlobalTint(vg, color);
	svg->draw(vg);
	nvgRestore(vg);
}


static void setupLabelFont(NVGcontext* vg) {
	if (!APP || !APP->window || !APP->window->uiFont)
		return;
	nvgFontFaceId(vg, APP->window->uiFont->handle);
	nvgFontSize(vg, BND_LABEL_FONT_SIZE);
	nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_BASELINE);
}


static float iconLabelTotalWidth(NVGcontext* vg, const std::string& icon, const std::string& text, float iconSize, float gap) {
	float textWidth = text.empty() ? 0.f : nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
	if (icon.empty())
		return textWidth;
	if (text.empty())
		return iconSize;
	return iconSize + gap + textWidth;
}


static void drawIconLabelAt(NVGcontext* vg, const std::string& icon, const std::string& text,
                            const math::Rect& box, float startX, float iconSize, float gap, NVGcolor color) {
	float baseline = box.pos.y + box.size.y - BND_TEXT_PAD_DOWN;
	float x = startX;
	if (!icon.empty()) {
		drawIcon(vg, icon, math::Vec(x, box.pos.y + (box.size.y - iconSize) * 0.5f), iconSize, color);
		x += iconSize + (text.empty() ? 0.f : gap);
	}
	if (!text.empty()) {
		nvgBeginPath(vg);
		nvgFillColor(vg, color);
		nvgText(vg, x, baseline, text.c_str(), NULL);
	}
}


void drawIconLabelCentered(NVGcontext* vg, const std::string& icon, const std::string& text,
                           const math::Rect& box, float iconSize, float gap, NVGcolor color) {
	if (!vg || (icon.empty() && text.empty()))
		return;
	setupLabelFont(vg);
	float width = iconLabelTotalWidth(vg, icon, text, iconSize, gap);
	float startX = box.pos.x + (box.size.x - width) * 0.5f;
	drawIconLabelAt(vg, icon, text, box, startX, iconSize, gap, color);
}


void drawIconLabelLeft(NVGcontext* vg, const std::string& icon, const std::string& text,
                       const math::Rect& box, float iconSize, float gap, float paddingLeft, NVGcolor color) {
	if (!vg || (icon.empty() && text.empty()))
		return;
	setupLabelFont(vg);
	drawIconLabelAt(vg, icon, text, box, box.pos.x + paddingLeft, iconSize, gap, color);
}


} // namespace ui
} // namespace rack
