#pragma once
#include "plugin.hpp"
#include <app/Theme.hpp>
#include <app/NodalExtension.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>


namespace rack {
namespace core {
namespace nodal {


struct MiniPalette {
	NVGcolor bg;
	NVGcolor panel;
	NVGcolor panelAlt;
	NVGcolor control;
	NVGcolor border;
	NVGcolor text;
	NVGcolor muted;
	NVGcolor accent;
	NVGcolor accentText;
	NVGcolor green;
	NVGcolor yellow;
	NVGcolor red;
	NVGcolor blue;
	NVGcolor purple;
	NVGcolor cyan;
	NVGcolor orange;
};


inline MiniPalette palette() {
	const app::theme::Palette t = app::theme::palette();
	MiniPalette p;
	p.bg = t.bg;
	p.panel = t.panel;
	p.panelAlt = t.panelAlt;
	p.control = t.controlBg;
	p.border = t.border;
	p.text = t.text;
	p.muted = t.muted;
	p.accent = t.accent;
	p.accentText = t.accentText;
	p.green = componentlibrary::SCHEME_GREEN;
	p.yellow = componentlibrary::SCHEME_YELLOW;
	p.red = componentlibrary::SCHEME_RED;
	p.blue = componentlibrary::SCHEME_BLUE;
	p.purple = componentlibrary::SCHEME_PURPLE;
	p.cyan = componentlibrary::SCHEME_CYAN;
	p.orange = componentlibrary::SCHEME_ORANGE;
	return p;
}


inline NVGcolor alpha(NVGcolor c, float a) {
	c.a *= a;
	return c;
}


inline int uiFontHandle() {
	if (APP && APP->window && APP->window->uiFont)
		return APP->window->uiFont->handle;
	return -1;
}


struct MonoFontCacheEntry {
	window::Window* window = NULL;
	uint64_t generation = 0;
	int handle = -1;
	std::weak_ptr<window::Font> font;
};


/** Per-NVGcontext monospace font handle cache (safe when several windows/contexts alternate). */
inline int monoFontHandle(NVGcontext* vg) {
	if (!vg || !APP || !APP->window)
		return -1;
	window::Window* win = APP->window;
	uint64_t gen = (vg == win->vg || vg == win->fbVg) ? window::getRenderContextGeneration() : 0;
	// Function-local statics in an inline function are shared by all callers in the library.
	static std::mutex mutex;
	static std::map<NVGcontext*, MonoFontCacheEntry> cache;
	{
		std::lock_guard<std::mutex> lock(mutex);
		auto it = cache.find(vg);
		if (it != cache.end() && it->second.window == win && it->second.generation == gen &&
		    (it->second.handle < 0 || !it->second.font.expired())) {
			return it->second.handle;
		}
	}
	std::shared_ptr<window::Font> font = win->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
	int handle = font ? font->handle : -1;
	{
		std::lock_guard<std::mutex> lock(mutex);
		MonoFontCacheEntry& entry = cache[vg];
		entry.window = win;
		entry.generation = gen;
		entry.handle = handle;
		entry.font = font;
		if (cache.size() > 64) {
			for (auto it = cache.begin(); it != cache.end();) {
				if (it->first != vg && it->second.font.expired())
					it = cache.erase(it);
				else
					++it;
			}
		}
	}
	return handle;
}


inline void text(NVGcontext* vg, const std::string& s, float x, float y, float size, NVGcolor color,
                 int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, bool mono = false) {
	if (s.empty())
		return;
	int font = mono ? monoFontHandle(vg) : uiFontHandle();
	if (font < 0)
		font = uiFontHandle();
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, s.c_str(), NULL);
}


inline float measure(NVGcontext* vg, const std::string& s, float size, bool mono = false) {
	if (s.empty())
		return 0.f;
	int font = mono ? monoFontHandle(vg) : uiFontHandle();
	if (font < 0)
		font = uiFontHandle();
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	return nvgTextBounds(vg, 0.f, 0.f, s.c_str(), NULL, NULL);
}


inline std::string ellipsize(NVGcontext* vg, const std::string& s, float size, float maxW, bool mono = false) {
	if (s.empty() || maxW <= 0.f)
		return "";
	if (measure(vg, s, size, mono) <= maxW)
		return s;
	std::string out = s;
	while (!out.empty() && measure(vg, out + "…", size, mono) > maxW) {
		unsigned char ch = (unsigned char) out.back();
		out.pop_back();
		if ((ch & 0xC0) == 0x80) {
			while (!out.empty() && ((unsigned char) out.back() & 0xC0) == 0x80)
				out.pop_back();
		}
	}
	return out + "…";
}


inline void rect(NVGcontext* vg, float x, float y, float w, float h, float r, NVGcolor fill,
                 NVGcolor stroke = nvgRGBA(0, 0, 0, 0), float strokeW = 1.f) {
	if (w <= 0.f || h <= 0.f)
		return;
	nvgBeginPath(vg);
	nvgRoundedRect(vg, x, y, w, h, std::max(0.f, r));
	nvgFillColor(vg, fill);
	nvgFill(vg);
	if (stroke.a > 0.f) {
		nvgStrokeWidth(vg, strokeW);
		nvgStrokeColor(vg, stroke);
		nvgStroke(vg);
	}
}


inline void circle(NVGcontext* vg, float x, float y, float r, NVGcolor fill, NVGcolor stroke = nvgRGBA(0, 0, 0, 0), float strokeW = 1.f) {
	nvgBeginPath(vg);
	nvgCircle(vg, x, y, r);
	nvgFillColor(vg, fill);
	nvgFill(vg);
	if (stroke.a > 0.f) {
		nvgStrokeWidth(vg, strokeW);
		nvgStrokeColor(vg, stroke);
		nvgStroke(vg);
	}
}


inline NVGcolor ledColor(NVGcolor color, bool on, float dim = 0.18f) {
	return on ? color : alpha(color, dim);
}


/** Dark LCD surface used by Core module displays, consistent in every theme. */
inline NVGcolor lcdBg() {
	return nvgRGB(13, 15, 18);
}


inline NVGcolor lcdBorder() {
	return nvgRGBAf(1.f, 1.f, 1.f, 0.09f);
}


inline NVGcolor lcdText(NVGcolor c, bool dim = false) {
	return dim ? alpha(c, 0.32f) : c;
}


/** Neutral text colors for dark LCD panels, independent of the active UI theme. */
inline NVGcolor lcdTextBright() {
	return nvgRGB(228, 232, 238);
}


inline NVGcolor lcdTextDim() {
	return nvgRGB(148, 156, 168);
}


inline void lcdPanel(NVGcontext* vg, float x, float y, float w, float h, float r = 3.f) {
	rect(vg, x, y, w, h, r, lcdBg(), lcdBorder(), 1.f);
}


inline void ledDot(NVGcontext* vg, float x, float y, float r, NVGcolor c, bool on, float dim = 0.20f) {
	if (on)
		circle(vg, x, y, r * 1.9f, alpha(c, 0.20f));
	circle(vg, x, y, r, on ? c : alpha(c, dim));
	if (on)
		circle(vg, x - r * 0.28f, y - r * 0.28f, r * 0.35f, alpha(nvgRGB(255, 255, 255), 0.65f));
}


inline void cellBackground(NVGcontext* vg, const math::Rect& c, bool active, bool learn, NVGcolor activeColor) {
	const MiniPalette p = palette();
	NVGcolor fill = lcdBg();
	NVGcolor border = lcdBorder();
	float strokeW = 1.f;
	if (learn) {
		fill = color::lerp(lcdBg(), p.yellow, 0.12f);
		border = p.yellow;
		strokeW = 1.4f;
	}
	else if (active) {
		fill = color::lerp(lcdBg(), activeColor, 0.16f);
		border = alpha(activeColor, 0.85f);
		strokeW = 1.4f;
	}
	rect(vg, c.pos.x, c.pos.y, c.size.x, c.size.y, 3.f, fill, border, strokeW);
}


inline float chipWidth(NVGcontext* vg, const std::string& label, float size = 8.5f) {
	return measure(vg, label, size, false) + 11.f;
}


inline float drawChip(NVGcontext* vg, float x, float y, float h, const std::string& label, bool active, NVGcolor color, float size = 8.5f) {
	const MiniPalette p = palette();
	float w = chipWidth(vg, label, size);
	rect(vg, x, y, w, h, h * 0.5f,
		active ? alpha(color, 0.16f) : nvgRGBAf(1.f, 1.f, 1.f, 0.04f),
		active ? alpha(color, 0.70f) : nvgRGBAf(1.f, 1.f, 1.f, 0.10f), 1.f);
	text(vg, label, x + w * 0.5f, y + h * 0.5f + 0.5f, size, active ? color : lcdTextDim(),
		NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	return w;
}


inline void drawHeaderStrip(NVGcontext* vg, float x, float y, float w, float h,
                            const std::string& title, NVGcolor titleColor, NVGcolor dotColor, bool dotOn,
                            const std::string& rightText, NVGcolor rightColor) {
	const MiniPalette p = palette();
	lcdPanel(vg, x, y, w, h, 3.f);
	float cy = y + h * 0.5f;
	ledDot(vg, x + 10.f, cy, 2.6f, dotColor, dotOn);
	text(vg, ellipsize(vg, title, 9.5f, w - 42.f), x + 18.f, cy + 0.5f, 9.5f, titleColor,
		NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
	if (!rightText.empty()) {
		text(vg, ellipsize(vg, rightText, 8.5f, w * 0.55f), x + w - 8.f, cy + 0.5f, 8.5f, rightColor,
			NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
	}
}


inline void bar(NVGcontext* vg, float x, float y, float w, float h, float value, NVGcolor color, NVGcolor bg) {
	value = math::clamp(value, 0.f, 1.f);
	rect(vg, x, y, w, h, h * 0.5f, bg);
	if (value > 0.001f)
		rect(vg, x, y, std::max(h, w * value), h, h * 0.5f, color);
}


inline void bipolarBar(NVGcontext* vg, float x, float y, float w, float h, float value, NVGcolor color, NVGcolor bg) {
	value = math::clamp(value, -1.f, 1.f);
	rect(vg, x, y, w, h, h * 0.5f, bg);
	float mid = x + w * 0.5f;
	if (value >= 0.f) {
		float bw = (w * 0.5f - 1.f) * value;
		if (bw > 0.5f)
			rect(vg, mid + 1.f, y, bw, h, h * 0.5f, color);
	}
	else {
		float bw = (w * 0.5f - 1.f) * (-value);
		if (bw > 0.5f)
			rect(vg, mid - 1.f - bw, y, bw, h, h * 0.5f, color);
	}
	rect(vg, mid - 0.5f, y, 1.f, h, 0.f, alpha(color, 0.55f));
}


inline void meterSegments(NVGcontext* vg, float x, float y, float w, float h, float value, int segments, NVGcolor bg) {
	value = math::clamp(value, 0.f, 1.f);
	const float gap = 1.5f;
	float sw = (w - gap * (segments - 1)) / segments;
	if (sw <= 0.f)
		return;
	const MiniPalette p = palette();
	for (int i = 0; i < segments; i++) {
		float t = (i + 0.5f) / segments;
		bool lit = value >= t;
		NVGcolor c = bg;
		if (lit) {
			if (t > 0.82f)
				c = p.red;
			else if (t > 0.60f)
				c = p.yellow;
			else
				c = p.green;
		}
		rect(vg, x + i * (sw + gap), y, sw, h, 1.f, c);
	}
}


inline math::Rect gridCell(float x, float y, float w, float h, int cols, int rows, int index, float gap) {
	int col = index % cols;
	int row = index / cols;
	float cw = (w - gap * (cols - 1)) / cols;
	float ch = (h - gap * (rows - 1)) / rows;
	return math::Rect(x + col * (cw + gap), y + row * (ch + gap), cw, ch);
}


inline std::string noteName(int note) {
	static const char* names[] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
	if (note < 0 || note > 127)
		return "--";
	int octave = note / 12 - 1;
	return string::f("%s%d", names[note % 12], octave);
}


inline std::string fmtSigned(float v, int digits = 2) {
	if (std::fabs(v) < 0.0005f)
		v = 0.f;
	if (std::fabs(v) < 0.005f)
		return string::f("%.*f", digits, 0.f);
	return string::f("%+.*f", digits, v);
}


inline std::string fmtVoltage(float v) {
	if (std::fabs(v) < 0.005f)
		return "0.0";
	return string::f("%.1f", v);
}


struct ChannelCell {
	int note = 60;
	bool gate = false;
	float velocity = 0.f;
	bool enabled = true;
};


inline void drawChannelGrid(NVGcontext* vg, float x, float y, float w, float h,
                            const ChannelCell* cells, int count, NVGcolor gateColor, NVGcolor noteColor) {
	const MiniPalette p = palette();
	const float gap = 5.f;
	for (int c = 0; c < count; c++) {
		math::Rect cell = gridCell(x, y, w, h, 4, 4, c, gap);
		const ChannelCell& s = cells[c];
		cellBackground(vg, cell, s.enabled && s.gate, false, gateColor);
		text(vg, string::f("%d", c + 1), cell.pos.x + 5.f, cell.pos.y + 10.f, 8.f,
			s.enabled ? lcdTextDim() : alpha(lcdTextDim(), 0.45f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, true);
		ledDot(vg, cell.pos.x + cell.size.x - 9.f, cell.pos.y + 9.f, 2.5f, gateColor, s.enabled && s.gate);
		if (s.enabled) {
			float fs = math::clamp(cell.size.y * 0.25f, 11.f, 18.f);
			text(vg, noteName(s.note), cell.pos.x + cell.size.x * 0.5f, cell.pos.y + cell.size.y * 0.50f, fs,
				s.gate ? gateColor : alpha(noteColor, 0.85f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, true);
		}
		else {
			text(vg, "--", cell.pos.x + cell.size.x * 0.5f, cell.pos.y + cell.size.y * 0.50f, 11.f,
				alpha(lcdTextDim(), 0.40f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, true);
		}
		float vel = s.enabled ? math::clamp(s.velocity, 0.f, 1.f) : 0.f;
		float barH = std::max(3.f, std::min(5.f, cell.size.y * 0.08f));
		bar(vg, cell.pos.x + 6.f, cell.pos.y + cell.size.y - barH - 6.f, cell.size.x - 12.f, barH,
			vel, (s.enabled && s.gate) ? gateColor : alpha(noteColor, 0.55f), nvgRGBAf(1.f, 1.f, 1.f, 0.09f));
	}
}


inline void drawWheelRow(NVGcontext* vg, float x, float y, float w, const std::string& label,
                         float value, bool bipolar, NVGcolor color, const std::string& valueText) {
	const MiniPalette p = palette();
	text(vg, label, x, y, 8.f, lcdTextDim(), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, true);
	float bx = x + 30.f;
	float bw = std::max(10.f, w - 30.f - 38.f);
	if (bipolar)
		bipolarBar(vg, bx, y - 3.f, bw, 6.f, value, color, nvgRGBAf(1.f, 1.f, 1.f, 0.10f));
	else
		bar(vg, bx, y - 3.f, bw, 6.f, value, color, nvgRGBAf(1.f, 1.f, 1.f, 0.10f));
	text(vg, valueText, x + w, y, 8.f, lcdTextBright(), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, true);
}


inline void drawTransportLed(NVGcontext* vg, float x, float y, const std::string& label, bool on, NVGcolor color) {
	const MiniPalette p = palette();
	ledDot(vg, x, y, 2.5f, color, on);
	text(vg, label, x, y + 11.f, 7.f, on ? color : lcdTextDim(), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, true);
}


struct MapCell {
	std::string value;
	std::string sub;
	std::string valueText;
	float level = 0.f;
	bool active = false;
	bool learn = false;
	bool valid = true;
};


inline void drawMapGrid(NVGcontext* vg, float x, float y, float w, float h,
                        const MapCell* cells, int count, NVGcolor accent) {
	const MiniPalette p = palette();
	const float gap = 5.f;
	for (int i = 0; i < count; i++) {
		math::Rect cell = gridCell(x, y, w, h, 4, 4, i, gap);
		const MapCell& c = cells[i];
		cellBackground(vg, cell, c.active, c.learn, accent);
		text(vg, string::f("%d", i + 1), cell.pos.x + 5.f, cell.pos.y + 10.f, 7.5f,
			lcdTextDim(), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, true);
		if (c.learn) {
			text(vg, "LEARN", cell.pos.x + cell.size.x - 5.f, cell.pos.y + 10.f, 7.f, p.yellow,
				NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		}
		else {
			ledDot(vg, cell.pos.x + cell.size.x - 8.f, cell.pos.y + 9.f, 2.2f, accent, c.active);
		}
		float fs = math::clamp(cell.size.y * 0.28f, 11.f, 18.f);
		NVGcolor vc = c.valid ? (c.learn ? p.yellow : p.cyan) : alpha(lcdTextDim(), 0.45f);
		float valueY = c.sub.empty() ? cell.pos.y + cell.size.y * 0.48f : cell.pos.y + cell.size.y * 0.43f;
		text(vg, c.value, cell.pos.x + cell.size.x * 0.5f, valueY, fs, vc,
			NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, true);
		if (!c.sub.empty())
			text(vg, c.sub, cell.pos.x + cell.size.x * 0.5f, valueY + fs * 0.78f, 7.f,
				lcdTextDim(), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, true);
		bool hasText = !c.valueText.empty();
		float barH = std::max(3.f, std::min(5.f, cell.size.y * 0.07f));
		float barY = cell.pos.y + cell.size.y - barH - (hasText ? 15.f : 7.f);
		bar(vg, cell.pos.x + 6.f, barY, cell.size.x - 12.f, barH, c.level,
			c.learn ? p.yellow : accent, nvgRGBAf(1.f, 1.f, 1.f, 0.09f));
		if (hasText)
			text(vg, c.valueText, cell.pos.x + cell.size.x - 6.f, cell.pos.y + cell.size.y - 7.f, 7.5f,
				lcdTextBright(), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, true);
	}
}


inline int sizeWidth(engine::Module* module, void* data) {
	(void) module;
	return data ? ((const int*) data)[0] : 0;
}


inline int sizeHeight(engine::Module* module, void* data) {
	(void) module;
	return data ? ((const int*) data)[1] : 0;
}


inline void registerView(const char* modelSlug, const int* size,
                         void (*draw)(NVGcontext*, float, float, engine::Module*, void*)) {
	app::NodalExtension ext;
	std::memset(&ext, 0, sizeof(ext));
	ext.structSize = sizeof(ext);
	ext.abiVersion = 1;
	ext.userData = (void*) size;
	ext.drawMiniView = draw;
	ext.getWidthUnits = size ? sizeWidth : NULL;
	ext.getHeightUnits = size ? sizeHeight : NULL;
	ext.createInspector = NULL;
	app::registerNodalExtension("Core", modelSlug, &ext);
}


} // namespace nodal
} // namespace core
} // namespace rack
