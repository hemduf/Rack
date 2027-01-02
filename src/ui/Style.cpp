#include <ui/Style.hpp>
#include <app/Theme.hpp>
#include <asset.hpp>
#include <context.hpp>
#include <window/Window.hpp>

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <mutex>

#include "../UiCaches.hpp"


namespace rack {
namespace ui {
namespace style {


struct FontHandles {
	int regular = -1;
	int medium = -1;
	int semiBold = -1;
};


struct FontCacheState {
	std::mutex mutex;
	std::map<NVGcontext*, FontHandles> fonts;
	std::atomic<uint64_t> version;
	FontCacheState() : version(1) {}
};


static FontCacheState& fontCache() {
	// Intentionally leaked so context cleanup during process/library teardown is safe.
	static FontCacheState* cache = new FontCacheState;
	return *cache;
}


namespace {


struct ThreadFontCache {
	NVGcontext* vg = NULL;
	uint64_t version = 0;
	FontHandles handles;
	bool valid = false;
};


static thread_local ThreadFontCache gThreadFontCache;


static int selectHandle(const FontHandles& h, int weight) {
	if (weight == FONT_SEMIBOLD)
		return h.semiBold;
	if (weight == FONT_MEDIUM)
		return h.medium;
	return h.regular;
}


static bool handlesValid(const FontHandles& h) {
	return h.regular >= 0 || h.medium >= 0 || h.semiBold >= 0;
}


static void ensureFonts(NVGcontext* vg) {
	if (!vg || !APP || !APP->window)
		return;
	FontCacheState& cache = fontCache();
	{
		std::lock_guard<std::mutex> lock(cache.mutex);
		auto it = cache.fonts.find(vg);
		if (it != cache.fonts.end() && handlesValid(it->second))
			return;
	}
	// Load fonts outside the cache lock; each Window owns its own font cache.
	std::shared_ptr<window::Font> regular = APP->window->loadFont(asset::system("res/fonts/Inter-Regular.ttf"));
	std::shared_ptr<window::Font> medium = APP->window->loadFont(asset::system("res/fonts/Inter-Medium.ttf"));
	std::shared_ptr<window::Font> semiBold = APP->window->loadFont(asset::system("res/fonts/Inter-SemiBold.ttf"));
	FontHandles handles;
	handles.regular = regular ? regular->handle : -1;
	handles.medium = medium ? medium->handle : -1;
	handles.semiBold = semiBold ? semiBold->handle : -1;
	if (handles.regular < 0)
		handles.regular = handles.medium;
	if (handles.medium < 0)
		handles.medium = handles.regular;
	if (handles.semiBold < 0)
		handles.semiBold = handles.medium;
	if (handles.regular < 0 && APP->window->uiFont)
		handles.regular = handles.medium = handles.semiBold = APP->window->uiFont->handle;
	{
		std::lock_guard<std::mutex> lock(cache.mutex);
		auto it = cache.fonts.find(vg);
		if (it == cache.fonts.end() || !handlesValid(it->second))
			cache.fonts[vg] = handles;
		cache.version.fetch_add(1, std::memory_order_release);
	}
}


} // anonymous namespace


void removeContext(NVGcontext* vg) {
	if (!vg)
		return;
	FontCacheState& cache = fontCache();
	std::lock_guard<std::mutex> lock(cache.mutex);
	cache.fonts.erase(vg);
	cache.version.fetch_add(1, std::memory_order_release);
	if (gThreadFontCache.vg == vg)
		gThreadFontCache.valid = false;
}


int fontId(NVGcontext* vg, int weight) {
	if (!vg)
		return -1;
	FontCacheState& cache = fontCache();
	uint64_t version = cache.version.load(std::memory_order_acquire);
	if (!gThreadFontCache.valid || gThreadFontCache.vg != vg || gThreadFontCache.version != version) {
		ensureFonts(vg);
		FontHandles handles;
		uint64_t readVersion;
		{
			std::lock_guard<std::mutex> lock(cache.mutex);
			auto it = cache.fonts.find(vg);
			if (it != cache.fonts.end())
				handles = it->second;
			readVersion = cache.version.load(std::memory_order_acquire);
		}
		gThreadFontCache.vg = vg;
		gThreadFontCache.handles = handles;
		gThreadFontCache.version = readVersion;
		gThreadFontCache.valid = handlesValid(handles);
	}
	return selectHandle(gThreadFontCache.handles, weight);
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
