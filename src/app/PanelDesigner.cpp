#include <app/Navigation.hpp>
#include "NavigationStore.hpp"
#include "AtomicFile.hpp"
#include <app/PanelDesigner.hpp>
#include <ui/Style.hpp>
#include <app/PresentationView.hpp>
#include <app/ScriptPanel.hpp>
#include <app/Scene.hpp>
#include <app/Document.hpp>
#include <app/PanelRuntime.hpp>
#include <app/PanelDesign.hpp>
#include <app/PanelAssets.hpp>
#include <app/RackWidget.hpp>
#include <app/ModuleWidget.hpp>
#include <engine/Module.hpp>
#include <engine/ParamQuantity.hpp>
#include <helpers.hpp>
#include <ui/MenuSeparator.hpp>
#include <osdialog.h>
#include <app/Subpatch.hpp>
#include <app/Theme.hpp>
#include <context.hpp>
#include <asset.hpp>
#include <string.hpp>
#include <system.hpp>
#include <ui/Icon.hpp>
#include <ui/TextField.hpp>
#include <window/Window.hpp>
#include <color.hpp>
#include <history.hpp>
#include <settings.hpp>
#include <widget/OpaqueWidget.hpp>
#include <widget/event.hpp>

#include <jansson.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined ARCH_WIN
#include <process.h>
#else
#include <unistd.h>
#endif

#include "SceneUiState.hpp"


namespace rack {
namespace app {


namespace {


static int currentProcessId() {
#if defined ARCH_WIN
	return _getpid();
#else
	return (int) ::getpid();
#endif
}


// Per-language translation cache (thread-local so concurrent editors cannot race).
static thread_local std::string gTrLanguage;
static thread_local std::unordered_map<const char*, std::string> gTrCache;

static const std::string& tr(const char* id) {
	if (gTrLanguage != settings::language) {
		gTrLanguage = settings::language;
		gTrCache.clear();
	}
	auto it = gTrCache.find(id);
	if (it != gTrCache.end())
		return it->second;
	std::string translated = string::translate(id);
	auto inserted = gTrCache.emplace(id, std::move(translated));
	return inserted.first->second;
}


struct DesignerState {
	bool active = false;
	widget::Widget* view = NULL;
};


struct ClipboardState {
	std::string clipboard;
	std::string view;
	const void* doc = NULL;
	int target = 0; // 0 presentation, else subpatch id (with panel flag)
	bool panel = false;
	int pasteSerial = 0;
	std::string origin;
	bool persistPending = false;
	double dirtyTime = 0.0;
	bool rejectedValid = false;
	size_t rejectedSize = 0;
	uint64_t rejectedHash = 0;
	bool persistedTried = false;
};


struct DesignerTables {
	std::mutex mutex;
	std::map<Scene*, DesignerState> designer;
	std::map<Scene*, ClipboardState> clipboard;
	// Bounded set of clipboard origins created in this process. Used only to
	// reject payloads published by another live/former Scene in this process.
	std::set<std::string> knownOrigins;
	std::deque<std::string> knownOriginOrder;
	uint64_t nextOriginId = 1;
};


static const size_t kMaxKnownOrigins = 256;


static void rememberOriginLocked(DesignerTables& tables, const std::string& origin) {
	if (origin.empty())
		return;
	if (tables.knownOrigins.insert(origin).second)
		tables.knownOriginOrder.push_back(origin);
	while (tables.knownOrigins.size() > kMaxKnownOrigins && !tables.knownOriginOrder.empty()) {
		std::string oldest = tables.knownOriginOrder.front();
		tables.knownOriginOrder.pop_front();
		tables.knownOrigins.erase(oldest);
	}
}


static DesignerTables& designerTables() {
	static DesignerTables* tables = new DesignerTables;
	return *tables;
}


static Scene* currentScene() {
	return (APP && APP->scene) ? APP->scene : NULL;
}


static ClipboardState& ensureClipboardLocked(DesignerTables& tables, Scene* scene) {
	auto it = tables.clipboard.find(scene);
	if (it != tables.clipboard.end())
		return it->second;
	ClipboardState state;
	state.origin = std::to_string(currentProcessId()) + "-" + std::to_string(tables.nextOriginId++);
	rememberOriginLocked(tables, state.origin);
	auto inserted = tables.clipboard.emplace(scene, std::move(state));
	return inserted.first->second;
}


// True when the payload originated from a different Scene in this process
// (including Scenes that have since been destroyed). Origins from another
// process or legacy payloads without an origin remain importable so OS
// clipboard sync and cross-restart persistence keep working.
static bool isForeignLiveOriginLocked(DesignerTables& tables, const std::string& origin, Scene* scene) {
	if (origin.empty())
		return false;
	auto it = tables.clipboard.find(scene);
	if (it != tables.clipboard.end() && it->second.origin == origin)
		return false;
	return tables.knownOrigins.find(origin) != tables.knownOrigins.end();
}


static bool designerActiveForWidget(const widget::Widget* w) {
	Scene* scene = currentScene();
	if (!scene)
		return false;
	DesignerTables& tables = designerTables();
	std::lock_guard<std::mutex> lock(tables.mutex);
	auto it = tables.designer.find(scene);
	return it != tables.designer.end() && it->second.active && it->second.view == w;
}


static void clearDesignerView(Scene* scene, widget::Widget* view) {
	if (!scene)
		return;
	DesignerTables& tables = designerTables();
	std::lock_guard<std::mutex> lock(tables.mutex);
	auto it = tables.designer.find(scene);
	if (it == tables.designer.end())
		return;
	if (it->second.view == view) {
		it->second.view = NULL;
		it->second.active = false;
	}
}


static uint64_t hashBytes(const char* data, size_t len) {
	uint64_t h = 1469598103934665603ULL;
	for (size_t i = 0; i < len; i++) {
		h ^= (unsigned char) data[i];
		h *= 1099511628211ULL;
	}
	return h;
}

static uint64_t hashString(const std::string& s) {
	return hashBytes(s.empty() ? "" : s.data(), s.size());
}

static const char* jsonStrPtr(json_t* obj, const char* key, size_t* lenOut = NULL) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v || !json_is_string(v)) {
		if (lenOut)
			*lenOut = 0;
		return NULL;
	}
	if (lenOut)
		*lenOut = json_string_length(v);
	return json_string_value(v);
}

static bool jsonStrEquals(json_t* obj, const char* key, const char* value) {
	size_t len = 0;
	const char* s = jsonStrPtr(obj, key, &len);
	return s && std::strlen(value) == len && (len == 0 || std::memcmp(s, value, len) == 0);
}

static bool jsonStrEquals(json_t* obj, const char* key, const std::string& value) {
	size_t len = 0;
	const char* s = jsonStrPtr(obj, key, &len);
	return s && len == value.size() && (len == 0 || std::memcmp(s, value.data(), len) == 0);
}


static int fontHandle(NVGcontext* vg, int weight) {
	return ui::style::fontId(vg, weight == 2 ? ui::style::FONT_SEMIBOLD : (weight == 1 ? ui::style::FONT_MEDIUM : ui::style::FONT_REGULAR));
}


static float measureText(NVGcontext* vg, const std::string& text, float size, int weight = 0, bool mono = false) {
	if (text.empty())
		return 0.f;
	(void) mono;
	int font = fontHandle(vg, weight);
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
}


static void drawText(NVGcontext* vg, const std::string& text, float x, float y, float size, NVGcolor color,
                     int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, int weight = 0) {
	if (text.empty())
		return;
	int font = fontHandle(vg, weight);
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, text.c_str(), NULL);
}


static std::string ellipsizeText(NVGcontext* vg, const std::string& text, float size, float maxW, int weight = 0) {
	if (text.empty() || maxW <= 0.f)
		return "";
	if (measureText(vg, text, size, weight) <= maxW)
		return text;
	int codepoints = 0;
	for (unsigned char c : text) {
		if ((c & 0xC0) != 0x80)
			codepoints++;
	}
	auto byteOffsetForCodepoints = [&](int count) -> size_t {
		if (count <= 0)
			return 0;
		int seen = 0;
		size_t off = 0;
		while (off < text.size() && seen < count) {
			unsigned char c = (unsigned char) text[off];
			off++;
			if ((c & 0xC0) != 0x80)
				seen++;
			while (off < text.size() && (((unsigned char) text[off]) & 0xC0) == 0x80)
				off++;
		}
		return off;
	};
	int lo = 0, hi = codepoints;
	int best = 0;
	while (lo <= hi) {
		int mid = (lo + hi) / 2;
		size_t off = byteOffsetForCodepoints(mid);
		std::string candidate(text, 0, off);
		candidate += "\xE2\x80\xA6";
		if (measureText(vg, candidate, size, weight) <= maxW) {
			best = mid;
			lo = mid + 1;
		}
		else {
			hi = mid - 1;
		}
	}
	size_t bestOff = byteOffsetForCodepoints(best);
	std::string out(text, 0, bestOff);
	out += "\xE2\x80\xA6";
	return out;
}


static NVGcolor alpha(NVGcolor c, float a) {
	c.a *= a;
	return c;
}


// Local Design-like dark chrome palette: neutral greys, blue accent, white text.
// Independent from the Rack theme so the editor keeps its Design look everywhere.
namespace figma {
static const NVGcolor canvas = nvgRGB(0x1e, 0x1e, 0x1e);
static const NVGcolor panel = nvgRGB(0x2c, 0x2c, 0x2c);
static const NVGcolor panelAlt = nvgRGB(0x25, 0x25, 0x25);
static const NVGcolor field = nvgRGB(0x38, 0x38, 0x38);
static const NVGcolor fieldHover = nvgRGB(0x47, 0x47, 0x47);
static const NVGcolor border = nvgRGB(0x44, 0x44, 0x44);
static const NVGcolor separator = nvgRGB(0x3a, 0x3a, 0x3a);
static const NVGcolor text = nvgRGB(0xff, 0xff, 0xff);
static const NVGcolor secondary = nvgRGB(0xb3, 0xb3, 0xb3);
static const NVGcolor muted = nvgRGB(0x80, 0x80, 0x80);
static const NVGcolor accent = nvgRGB(0x0d, 0x99, 0xff);
static const NVGcolor accentHover = nvgRGB(0x0c, 0x87, 0xe0);
static const NVGcolor accentText = nvgRGB(0xff, 0xff, 0xff);
static const NVGcolor danger = nvgRGB(0xf2, 0x48, 0x22);
static const NVGcolor warning = nvgRGB(0xff, 0xcd, 0x29);
} // namespace figma


// Small vector glyphs used by the floating component toolbar.
static void drawKindGlyph(NVGcontext* vg, const std::string& kind, math::Vec c, float s, NVGcolor color) {
	nvgSave(vg);
	nvgStrokeColor(vg, color);
	nvgFillColor(vg, color);
	nvgStrokeWidth(vg, 1.4f);
	nvgLineCap(vg, NVG_ROUND);
	if (kind == "knob") {
		nvgBeginPath(vg);
		nvgCircle(vg, c.x, c.y, s * 0.42f);
		nvgStroke(vg);
		nvgBeginPath(vg);
		nvgMoveTo(vg, c.x, c.y);
		nvgLineTo(vg, c.x, c.y - s * 0.32f);
		nvgStroke(vg);
	}
	else if (kind == "slider") {
		nvgBeginPath(vg);
		nvgMoveTo(vg, c.x, c.y - s * 0.45f);
		nvgLineTo(vg, c.x, c.y + s * 0.45f);
		nvgStroke(vg);
		nvgBeginPath(vg);
		nvgRoundedRect(vg, c.x - s * 0.26f, c.y - s * 0.12f, s * 0.52f, s * 0.24f, 2.f);
		nvgFill(vg);
	}
	else if (kind == "button") {
		nvgBeginPath(vg);
		nvgRoundedRect(vg, c.x - s * 0.42f, c.y - s * 0.24f, s * 0.84f, s * 0.48f, 2.5f);
		nvgStroke(vg);
	}
	else if (kind == "toggle") {
		nvgBeginPath(vg);
		nvgRoundedRect(vg, c.x - s * 0.44f, c.y - s * 0.22f, s * 0.88f, s * 0.44f, s * 0.22f);
		nvgStroke(vg);
		nvgBeginPath(vg);
		nvgCircle(vg, c.x + s * 0.2f, c.y, s * 0.12f);
		nvgFill(vg);
	}
	else if (kind == "label") {
		int font = fontHandle(vg, 2);
		if (font >= 0) {
			nvgFontFaceId(vg, font);
			nvgFontSize(vg, s * 1.05f);
			nvgTextAlign(vg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			nvgText(vg, c.x, c.y + 0.5f, "T", NULL);
		}
	}
	else if (kind == "led") {
		nvgBeginPath(vg);
		nvgCircle(vg, c.x, c.y, s * 0.3f);
		nvgFill(vg);
	}
	else if (kind == "meter") {
		for (int i = 0; i < 3; i++) {
			float h = s * (0.28f + 0.14f * i);
			nvgBeginPath(vg);
			nvgRoundedRect(vg, c.x - s * 0.36f + i * s * 0.28f, c.y + s * 0.38f - h, s * 0.16f, h, 1.f);
			nvgFill(vg);
		}
	}
	else if (kind == "display") {
		nvgBeginPath(vg);
		nvgRoundedRect(vg, c.x - s * 0.42f, c.y - s * 0.28f, s * 0.84f, s * 0.56f, 2.f);
		nvgStroke(vg);
		nvgBeginPath(vg);
		nvgMoveTo(vg, c.x - s * 0.24f, c.y);
		nvgLineTo(vg, c.x + s * 0.24f, c.y);
		nvgStroke(vg);
	}
	else if (kind == "custom") {
		nvgBeginPath(vg);
		nvgMoveTo(vg, c.x - s * 0.14f, c.y - s * 0.3f);
		nvgLineTo(vg, c.x - s * 0.38f, c.y);
		nvgLineTo(vg, c.x - s * 0.14f, c.y + s * 0.3f);
		nvgMoveTo(vg, c.x + s * 0.14f, c.y - s * 0.3f);
		nvgLineTo(vg, c.x + s * 0.38f, c.y);
		nvgLineTo(vg, c.x + s * 0.14f, c.y + s * 0.3f);
		nvgStroke(vg);
	}
	else if (kind == "image") {
		nvgBeginPath(vg);
		nvgRoundedRect(vg, c.x - s * 0.42f, c.y - s * 0.36f, s * 0.84f, s * 0.72f, 2.f);
		nvgStroke(vg);
		nvgBeginPath(vg);
		nvgCircle(vg, c.x - s * 0.16f, c.y - s * 0.12f, s * 0.09f);
		nvgFill(vg);
		nvgBeginPath(vg);
		nvgMoveTo(vg, c.x - s * 0.32f, c.y + s * 0.26f);
		nvgLineTo(vg, c.x - s * 0.04f, c.y - s * 0.02f);
		nvgLineTo(vg, c.x + s * 0.14f, c.y + s * 0.14f);
		nvgLineTo(vg, c.x + s * 0.26f, c.y + s * 0.04f);
		nvgLineTo(vg, c.x + s * 0.36f, c.y + s * 0.24f);
		nvgStroke(vg);
	}
	else if (kind == "filmstrip") {
		for (int i = 0; i < 3; i++) {
			nvgBeginPath(vg);
			nvgRoundedRect(vg, c.x - s * 0.44f + i * s * 0.16f, c.y - s * 0.34f, s * 0.3f, s * 0.68f, 1.5f);
			nvgStroke(vg);
		}
	}
	else if (kind == "oscilloscope" || kind == "waveform") {
		nvgBeginPath(vg);
		nvgMoveTo(vg, c.x - s * 0.44f, c.y);
		nvgBezierTo(vg, c.x - s * 0.22f, c.y - s * 0.52f, c.x - s * 0.02f, c.y + s * 0.52f, c.x + s * 0.1f, c.y);
		nvgBezierTo(vg, c.x + s * 0.2f, c.y - s * 0.35f, c.x + s * 0.32f, c.y + s * 0.35f, c.x + s * 0.44f, c.y);
		nvgStroke(vg);
	}
	else if (kind == "spectrum" || kind == "spectrogram") {
		for (int i = 0; i < 4; i++) {
			float bh = s * (0.2f + 0.16f * ((i * 7) % 4));
			nvgBeginPath(vg);
			nvgRoundedRect(vg, c.x - s * 0.4f + i * s * 0.22f, c.y + s * 0.4f - bh, s * 0.14f, bh, 1.f);
			nvgFill(vg);
		}
	}
	else if (kind == "loudness" || kind == "vu") {
		nvgBeginPath(vg);
		nvgRoundedRect(vg, c.x - s * 0.42f, c.y - s * 0.26f, s * 0.84f, s * 0.52f, 2.f);
		nvgStroke(vg);
		nvgBeginPath(vg);
		nvgMoveTo(vg, c.x - s * 0.3f, c.y);
		nvgLineTo(vg, c.x + s * 0.18f, c.y);
		nvgStroke(vg);
	}
	else if (kind == "stereometer") {
		nvgBeginPath(vg);
		nvgCircle(vg, c.x, c.y, s * 0.4f);
		nvgStroke(vg);
		nvgBeginPath(vg);
		nvgMoveTo(vg, c.x - s * 0.24f, c.y + s * 0.24f);
		nvgLineTo(vg, c.x + s * 0.24f, c.y - s * 0.24f);
		nvgStroke(vg);
	}
	else if (kind == "align-left" || kind == "align-right" || kind == "align-hcenter") {
		float lx = kind == "align-left" ? c.x - s * 0.44f : (kind == "align-right" ? c.x + s * 0.44f : c.x);
		nvgBeginPath(vg);
		nvgMoveTo(vg, lx, c.y - s * 0.42f);
		nvgLineTo(vg, lx, c.y + s * 0.42f);
		nvgStrokeWidth(vg, 1.3f);
		nvgStroke(vg);
		float bw[2] = {s * 0.72f, s * 0.46f};
		for (int i = 0; i < 2; i++) {
			float y = c.y - s * 0.3f + i * s * 0.34f;
			float x;
			if (kind == "align-left") x = lx + s * 0.08f;
			else if (kind == "align-right") x = lx - s * 0.08f - bw[i];
			else x = lx - bw[i] * 0.5f;
			nvgBeginPath(vg);
			nvgRoundedRect(vg, x, y, bw[i], s * 0.2f, 1.f);
			nvgFill(vg);
		}
	}
	else if (kind == "align-top" || kind == "align-bottom" || kind == "align-vcenter") {
		float ly = kind == "align-top" ? c.y - s * 0.44f : (kind == "align-bottom" ? c.y + s * 0.44f : c.y);
		nvgBeginPath(vg);
		nvgMoveTo(vg, c.x - s * 0.42f, ly);
		nvgLineTo(vg, c.x + s * 0.42f, ly);
		nvgStrokeWidth(vg, 1.3f);
		nvgStroke(vg);
		float bh[2] = {s * 0.72f, s * 0.46f};
		for (int i = 0; i < 2; i++) {
			float x = c.x - s * 0.3f + i * s * 0.34f;
			float y;
			if (kind == "align-top") y = ly + s * 0.08f;
			else if (kind == "align-bottom") y = ly - s * 0.08f - bh[i];
			else y = ly - bh[i] * 0.5f;
			nvgBeginPath(vg);
			nvgRoundedRect(vg, x, y, s * 0.2f, bh[i], 1.f);
			nvgFill(vg);
		}
	}
	else if (kind == "dist-h") {
		for (int i = 0; i < 3; i++) {
			nvgBeginPath(vg);
			nvgRoundedRect(vg, c.x - s * 0.44f + i * s * 0.33f, c.y - s * 0.25f, s * 0.15f, s * 0.5f, 1.f);
			nvgFill(vg);
		}
	}
	else if (kind == "dist-v") {
		for (int i = 0; i < 3; i++) {
			nvgBeginPath(vg);
			nvgRoundedRect(vg, c.x - s * 0.25f, c.y - s * 0.44f + i * s * 0.33f, s * 0.5f, s * 0.15f, 1.f);
			nvgFill(vg);
		}
	}
	else if (kind == "order-front" || kind == "order-forward" || kind == "order-backward" || kind == "order-back") {
		bool toTop = (kind == "order-front" || kind == "order-forward");
		bool filledTop = (kind == "order-front" || kind == "order-backward");
		auto sq = [&](float x, float y, float w, bool fill) {
			nvgBeginPath(vg);
			nvgRoundedRect(vg, x, y, w, w, 1.5f);
			if (fill) {
				nvgFillColor(vg, color);
				nvgFill(vg);
			}
			else {
				nvgStrokeColor(vg, color);
				nvgStrokeWidth(vg, 1.2f);
				nvgStroke(vg);
			}
		};
		float off = s * 0.18f;
		if (kind == "order-front" || kind == "order-back") {
			sq(c.x - s * 0.34f, c.y - s * 0.34f, s * 0.5f, false);
			sq(c.x - s * 0.08f, c.y - s * 0.08f, s * 0.5f, filledTop);
		}
		else if (kind == "order-forward") {
			sq(c.x - s * 0.36f, c.y - s * 0.36f, s * 0.5f, false);
			sq(c.x - s * 0.2f, c.y - s * 0.2f, s * 0.5f, true);
		}
		else {
			sq(c.x - s * 0.14f, c.y - s * 0.14f, s * 0.5f, true);
			sq(c.x - s * 0.32f, c.y - s * 0.32f, s * 0.5f, false);
		}
		// direction arrow
		float ax = c.x + s * 0.36f;
		float ay = c.y;
		nvgBeginPath(vg);
		if (toTop) {
			nvgMoveTo(vg, ax - s * 0.11f, ay - s * 0.03f);
			nvgLineTo(vg, ax, ay - s * 0.17f);
			nvgLineTo(vg, ax + s * 0.11f, ay - s * 0.03f);
		}
		else {
			nvgMoveTo(vg, ax - s * 0.11f, ay + s * 0.03f);
			nvgLineTo(vg, ax, ay + s * 0.17f);
			nvgLineTo(vg, ax + s * 0.11f, ay + s * 0.03f);
		}
		nvgStrokeWidth(vg, 1.3f);
		nvgStrokeColor(vg, color);
		nvgStroke(vg);
		(void) off;
	}
	else {
		nvgBeginPath(vg);
		nvgCircle(vg, c.x, c.y, s * 0.3f);
		nvgStroke(vg);
	}
	nvgRestore(vg);
}


static void drawRoundRect(NVGcontext* vg, float x, float y, float w, float h, float r, NVGcolor fill,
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


static std::string fmtNum(double v) {
	if (!std::isfinite(v))
		v = 0.0;
	char buf[48];
	std::snprintf(buf, sizeof(buf), "%.4g", v);
	std::string s = buf;
	if (s == "-0")
		s = "0";
	return s;
}


static double parseNum(const std::string& text, bool* ok = NULL) {
	std::string s = text;
	size_t a = s.find_first_not_of(" \t\r\n");
	if (a == std::string::npos) {
		if (ok) *ok = false;
		return 0.0;
	}
	size_t b = s.find_last_not_of(" \t\r\n");
	s = s.substr(a, b - a + 1);
	char* end = NULL;
	errno = 0;
	double v = std::strtod(s.c_str(), &end);
	bool good = end && end != s.c_str() && *end == '\0' && std::isfinite(v);
	if (ok)
		*ok = good;
	return good ? v : 0.0;
}


static std::string getStr(json_t* obj, const char* key, const std::string& fallback = "") {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_string(v)) ? std::string(json_string_value(v), json_string_length(v)) : fallback;
}


static double getNum(json_t* obj, const char* key, double fallback = 0.0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_number(v)) ? json_number_value(v) : fallback;
}


static bool getBoolVal(json_t* obj, const char* key, bool fallback = false) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v)
		return fallback;
	if (json_is_boolean(v))
		return json_is_true(v);
	if (json_is_number(v))
		return json_number_value(v) != 0.0;
	return fallback;
}


struct DesignField : ui::TextField {
	std::function<void(const std::string&)> onCommit;
	std::string committed;

	DesignField() {
		box.size.y = 22.f;
	}

	void setValueText(const std::string& s) {
		text = s;
		committed = s;
		cursor = selection = (int) text.size();
	}

	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		bool focused = APP && APP->event && APP->event->selectedWidget == this;
		bool hovered = APP && APP->event && APP->event->hoveredWidget == this;
		NVGcolor bg = hovered ? figma::fieldHover : figma::field;
		drawRoundRect(vg, 0.f, 0.f, box.size.x, box.size.y, 4.f, bg,
			focused ? figma::accent : nvgRGBA(0, 0, 0, 0), focused ? 1.f : 0.f);
		nvgSave(vg);
		nvgIntersectScissor(vg, 1.5f, 1.f, std::max(1.f, box.size.x - 3.f), std::max(1.f, box.size.y - 2.f));
		int font = fontHandle(vg, 0);
		float fs = 11.f;
		float tx = 7.f;
		float ty = box.size.y * 0.5f + 0.5f;
		if (font >= 0) {
			nvgFontFaceId(vg, font);
			nvgFontSize(vg, fs);
			nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
			const char* data = text.empty() ? "" : text.data();
			size_t textLen = text.size();
			int begin = std::max(0, std::min((int) textLen, std::min(cursor, selection)));
			int end = std::max(0, std::min((int) textLen, std::max(cursor, selection)));
			int cursorPos = std::max(0, std::min((int) textLen, cursor));
			auto measurePrefix = [&](int endByte) -> float {
				if (endByte <= 0 || text.empty())
					return 0.f;
				return nvgTextBounds(vg, 0.f, 0.f, data, data + endByte, NULL);
			};
			float cursorW = measurePrefix(cursorPos);
			float maxW = std::max(1.f, box.size.x - 14.f);
			float scroll = 0.f;
			if (focused) {
				float fullW = measurePrefix((int) textLen);
				if (cursorW > maxW)
					scroll = cursorW - maxW;
				if (scroll > std::max(0.f, fullW - maxW))
					scroll = std::max(0.f, fullW - maxW);
			}
			if (begin != end) {
				float bx = tx + measurePrefix(begin) - scroll;
				float ex = tx + measurePrefix(end) - scroll;
				nvgBeginPath(vg);
				nvgRect(vg, bx, 4.f, ex - bx, box.size.y - 8.f);
				nvgFillColor(vg, alpha(figma::accent, 0.4f));
				nvgFill(vg);
			}
			if (!text.empty()) {
				nvgFillColor(vg, figma::text);
				nvgText(vg, tx - scroll, ty, data, NULL);
			}
			else if (!placeholder.empty()) {
				nvgFillColor(vg, figma::muted);
				nvgText(vg, tx, ty, placeholder.c_str(), NULL);
			}
			if (focused) {
				nvgBeginPath(vg);
				nvgRect(vg, tx + cursorW - scroll, 4.f, 1.2f, box.size.y - 8.f);
				nvgFillColor(vg, figma::accent);
				nvgFill(vg);
			}
		}
		nvgRestore(vg);
	}

	void commit() {
		if (text == committed)
			return;
		committed = text;
		if (onCommit)
			onCommit(text);
	}

	void onAction(const ActionEvent& e) override {
		commit();
		ui::TextField::onAction(e);
	}

	void onDeselect(const DeselectEvent& e) override {
		commit();
		ui::TextField::onDeselect(e);
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		if ((e.action == GLFW_PRESS || e.action == GLFW_REPEAT) && e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			text = committed;
			cursor = selection = (int) text.size();
			if (APP && APP->event)
				APP->event->setSelectedWidget(NULL);
			e.consume(this);
			return;
		}
		ui::TextField::onSelectKey(e);
	}
};


struct UiButton {
	math::Rect rect;
	std::string text;
	std::string icon;
	std::function<void()> onClick;
	bool enabled = true;
	bool active = false;
	bool checked = false;
	bool mixed = false;
	int style = 0; // 0 normal, 1 primary, 2 checkbox, 3 danger, 4 tab, 5 icon-only
	bool inspector = false;
	std::string swatchColor;
	std::string dragType; // "component", "macro"
	std::string dragValue;
	std::string tooltip;
	std::string glyph; // custom vector glyph (component kinds, alignment tools)
	std::string prefix; // small muted prefix inside value fields (X, Y, W, H...)
	// Per-button ellipsized text cache (runtime draw only; reset on rebuild).
	mutable std::string fittedText;
	mutable float fittedMaxW = -1.f;
	mutable float fittedSize = 0.f;
	mutable int fittedWeight = -1;
};


struct UiLabel {
	std::string text;
	float x = 0.f;
	float y = 0.f;
	float size = 10.f;
	int style = 0; // 0 normal, 1 muted, 2 accent, 3 danger, 4 title, 5 warning
	int align = 0; // 0 left, 1 center, 2 right
	int weight = 0;
	bool inspector = false;
};


struct SourceRow {
	int kind = 0; // 1 patch parameter, 2 layer, 3 macro drop helper
	math::Rect rect;
	std::string text;
	std::string subtext;
	int64_t moduleId = 0;
	std::string moduleQuery;
	std::string moduleName;
	std::string paramName;
	std::string paramLabel;
	std::string layerName;
	int index = 0;
};


struct ViewCard {
	math::Rect rect;
	int index = 0;
	std::string name;
	mutable std::string fittedName;
	mutable float fittedMaxW = -1.f;
	mutable int fittedWeight = -1;
};


struct DropZone {
	int kind = 0; // 1 macro row, 2 new macro
	math::Rect rect;
	std::string name;
};


struct ModuleOption {
	struct ParamOption {
		int index = 0;
		std::string name;
		std::string label;
		std::string display;
		std::string lowerName;
		std::string lowerLabel;
	};
	int64_t id = 0;
	std::string fullName;
	std::string lowerFullName;
	std::string query;
	std::vector<ParamOption> params;
};


static const char* kKinds[] = {"knob", "slider", "button", "toggle", "label", "led", "meter", "display", "custom", "image", "filmstrip",
	"oscilloscope", "waveform", "spectrum", "spectrogram", "loudness", "vu", "stereometer"};
static const char* kKindKeys[] = {
	"Designer.kind.knob", "Designer.kind.slider", "Designer.kind.button", "Designer.kind.toggle",
	"Designer.kind.label", "Designer.kind.led", "Designer.kind.meter", "Designer.kind.display",
	"Designer.kind.custom", "Designer.kind.image", "Designer.kind.filmstrip",
	"oscilloscope", "waveform", "spectrum", "spectrogram", "loudness", "vu", "stereometer"
};


static bool isAudioKindStr(const std::string& kind) {
	return kind == "oscilloscope" || kind == "waveform" || kind == "spectrum" || kind == "spectrogram" ||
	       kind == "loudness" || kind == "vu" || kind == "stereometer";
}


static int targetIdFor(bool presentation, int64_t subpatchId) {
	return presentation ? 0 : (int) subpatchId;
}


static const char* kDesignClipboardFormat = "rack-panel-designer-clipboard";


static std::string designClipboardPath() {
	return asset::user("designer-clipboard.json");
}


// Returns a parsed clipboard root when the text is a Panel Designer clipboard
// payload (including legacy payloads with sourceView/components and no format).
static json_t* parseDesignClipboardRoot(const std::string& text) {
	if (text.empty() || text.size() > 48u * 1024u * 1024u)
		return NULL;
	json_error_t jerr;
	json_t* root = json_loads(text.c_str(), 0, &jerr);
	if (!root)
		return NULL;
	if (!json_is_object(root)) {
		json_decref(root);
		return NULL;
	}
	json_t* comps = json_object_get(root, "components");
	if (!comps || !json_is_array(comps) || json_array_size(comps) == 0) {
		json_decref(root);
		return NULL;
	}
	json_t* fmt = json_object_get(root, "format");
	if (fmt) {
		if (!json_is_string(fmt) ||
		    json_string_length(fmt) != std::strlen(kDesignClipboardFormat) ||
		    std::memcmp(json_string_value(fmt), kDesignClipboardFormat, json_string_length(fmt)) != 0) {
			json_decref(root);
			return NULL;
		}
	}
	else if (!json_object_get(root, "sourceView")) {
		json_decref(root);
		return NULL;
	}
	return root;
}


struct ClipboardSnapshot {
	std::string clipboard;
	std::string view;
	const void* doc = NULL;
	int target = 0;
	bool panel = false;
	int pasteSerial = 0;
};


static ClipboardSnapshot snapshotClipboard(Scene* scene) {
	ClipboardSnapshot snap;
	if (!scene)
		return snap;
	DesignerTables& tables = designerTables();
	std::lock_guard<std::mutex> lock(tables.mutex);
	auto it = tables.clipboard.find(scene);
	if (it == tables.clipboard.end())
		return snap;
	const ClipboardState& state = it->second;
	snap.clipboard = state.clipboard;
	snap.view = state.view;
	snap.doc = state.doc;
	snap.target = state.target;
	snap.panel = state.panel;
	snap.pasteSerial = state.pasteSerial;
	return snap;
}


static void writeDesignClipboardFile(const std::string& clipboard) {
	if (clipboard.empty())
		return;
	try {
		atomicfile::writeFileAtomic(designClipboardPath(), clipboard, NULL);
	}
	catch (...) {
	}
}


static void flushDesignClipboardPersist(Scene* scene, bool force = false) {
	if (!scene)
		return;
	std::string clipboard;
	{
		DesignerTables& tables = designerTables();
		std::lock_guard<std::mutex> lock(tables.mutex);
		auto it = tables.clipboard.find(scene);
		if (it == tables.clipboard.end())
			return;
		ClipboardState& state = it->second;
		if (!state.persistPending)
			return;
		if (!force && system::getTime() - state.dirtyTime < 0.15)
			return;
		state.persistPending = false;
		clipboard = state.clipboard;
	}
	writeDesignClipboardFile(clipboard);
}


static void loadPersistedDesignClipboard(Scene* scene) {
	if (!scene)
		return;
	{
		DesignerTables& tables = designerTables();
		std::lock_guard<std::mutex> lock(tables.mutex);
		ClipboardState& state = ensureClipboardLocked(tables, scene);
		if (state.persistedTried)
			return;
		state.persistedTried = true;
	}
	try {
		if (system::getFileSize(designClipboardPath()) > 48u * 1024u * 1024u)
			return;
		std::vector<uint8_t> data = system::readFile(designClipboardPath());
		if (data.empty())
			return;
		std::string text(data.begin(), data.end());
		json_t* root = parseDesignClipboardRoot(text);
		if (!root)
			return;
		std::string view = getStr(root, "sourceView");
		std::string origin = getStr(root, "origin");
		json_decref(root);
		DesignerTables& tables = designerTables();
		std::lock_guard<std::mutex> lock(tables.mutex);
		ClipboardState& state = ensureClipboardLocked(tables, scene);
		if (isForeignLiveOriginLocked(tables, origin, scene))
			return;
		if (!state.clipboard.empty())
			return;
		state.clipboard = text;
		state.view = view;
		state.doc = NULL;
		state.panel = false;
		state.target = 0;
		state.pasteSerial = 0;
	}
	catch (...) {
	}
}


static void syncDesignClipboardWithSystem(Scene* scene) {
	if (!scene || !APP || !APP->window)
		return;
	std::string sys = APP->window->getClipboardString();
	if (sys.empty())
		return;
	uint64_t sysHash = hashString(sys);
	{
		DesignerTables& tables = designerTables();
		std::lock_guard<std::mutex> lock(tables.mutex);
		ClipboardState& state = ensureClipboardLocked(tables, scene);
		if (sys == state.clipboard)
			return;
		if (state.rejectedValid && sys.size() == state.rejectedSize && sysHash == state.rejectedHash)
			return;
	}
	json_t* root = parseDesignClipboardRoot(sys);
	if (!root) {
		DesignerTables& tables = designerTables();
		std::lock_guard<std::mutex> lock(tables.mutex);
		ClipboardState& state = ensureClipboardLocked(tables, scene);
		state.rejectedValid = true;
		state.rejectedSize = sys.size();
		state.rejectedHash = sysHash;
		return;
	}
	std::string view = getStr(root, "sourceView");
	std::string origin = getStr(root, "origin");
	json_decref(root);
	DesignerTables& tables = designerTables();
	{
		std::lock_guard<std::mutex> lock(tables.mutex);
		ClipboardState& state = ensureClipboardLocked(tables, scene);
		// Never import a payload published by another Scene in this process.
		// External/legacy payloads (no origin or another process origin) still sync.
		if (isForeignLiveOriginLocked(tables, origin, scene)) {
			state.rejectedValid = true;
			state.rejectedSize = sys.size();
			state.rejectedHash = sysHash;
			return;
		}
		if (sys == state.clipboard)
			return;
		state.rejectedValid = false;
		state.clipboard = sys;
		state.view = view;
		// Unknown origin after a system clipboard import: no doc identity/view match.
		state.doc = NULL;
		state.panel = false;
		state.target = 0;
		state.pasteSerial = 0;
		state.persistedTried = true;
		state.persistPending = true;
		state.dirtyTime = system::getTime();
	}
}


static void publishDesignClipboardToSystem(Scene* scene) {
	if (!scene || !APP || !APP->window)
		return;
	ClipboardSnapshot snap = snapshotClipboard(scene);
	if (!snap.clipboard.empty())
		APP->window->setClipboardString(snap.clipboard);
}


struct DesignerWidget : widget::OpaqueWidget {
	Scene* ownerScene = NULL;
	bool presentation = true;
	int64_t subpatchId = 0;
	json_t* design = NULL;
	std::string panelName;

	~DesignerWidget() override {
		Scene* scene = ownerScene;
		ownerScene = NULL;
		if (scene)
			flushDesignClipboardPersist(scene, true);
		if (design) {
			json_decref(design);
			design = NULL;
		}
		clearDesignerView(scene, this);
	}

	// Cached fingerprint of the stored panel info (no duplicate multi-MB strings).
	size_t lastStoredDesignSize = 0;
	size_t lastStoredSourceSize = 0;
	uint64_t lastStoredDesignHash = 0;
	uint64_t lastStoredSourceHash = 0;
	uint64_t lastStoredStamp = 0;
	bool storedCacheValid = false;
	uint32_t syncCheckCounter = 0;
	bool scriptAuthored = false;
	bool synced = true;
	bool promptReplace = false;
	bool pendingScriptRedirect = false;

	int editView = 0;
	/** Primary (last selected) component; selectedComps holds the full multi-selection. */
	std::string selectedComp;
	std::vector<std::string> selectedComps;
	std::unordered_set<std::string> selectedSet;
	int selectedMacro = -1;
	int inspectorTab = 0; // 0 Component, 1 Macros, 2 Views
	int leftTab = 0; // 0 Components, 1 Patch, 2 Layers
	bool overviewMode = false;
	float inspectorScroll = 0.f;
	float inspectorMaxScroll = 0.f;
	bool cullingInspector = false;
	float cullTop = 0.f, cullBottom = 0.f;
	float inspectorContentMaxY = 0.f;
	int patchScroll = 0;
	int viewStripScroll = 0;

	// Drag source state (palette / patch parameters / macros / views / layers)
	int sourceDragKind = 0; // 1 component type, 2 patch param, 3 macro, 4 view, 5 layer
	bool sourceDragCandidate = false;
	bool sourceDragActive = false;
	bool sourceDragMulti = false;
	math::Vec sourceDragStart;
	math::Vec sourceDragPos;
	std::string srcCompKind;
	int64_t srcModuleId = 0;
	std::string srcModuleQuery;
	std::string srcParamName;
	std::string srcParamLabel;
	std::string srcMacroName;
	std::string srcViewName;
	std::string srcLayerName;
	int srcIndex = -1;
	int pressedSourceRow = -1;
	int pressedViewCardIndex = -1;

	bool dragging = false;
	bool dragChanged = false;
	bool suppressFieldCommits = false;
	int dragMode = 0; // 0 move, 1 TL, 2 TR, 3 BL, 4 BR
	bool dragGroup = false;
	int pressedButton = -1;
	math::Vec dragStartLogical;
	double dragOrigX = 0.0, dragOrigY = 0.0, dragOrigW = 0.0, dragOrigH = 0.0;
	std::string dragCompName;
	struct DragItem {
		json_t* comp = NULL;
		std::string name;
		std::string kind;
		double origX = 0.0, origY = 0.0;
		double origW = 0.0, origH = 0.0;
		double origFontSize = 11.0;
		double bx = 0.0, by = 0.0, bw = 0.0, bh = 0.0;
	};
	struct GeometryValue {
		const DragItem* item = NULL;
		double x = 0.0, y = 0.0, w = 0.0, h = 0.0, fontSize = 0.0;
		bool hasSize = false;
		bool hasFont = false;
	};
	std::vector<DragItem> dragItems;
	json_t* dragResizeComp = NULL;
	bool dragResizeLabel = false;
	bool dragResizeSquare = false;
	double dragLastPreviewTime = 0.0;
	std::vector<double> dragGuideLinesV;
	std::vector<double> dragGuideLinesH;
	std::vector<GeometryValue> dragGeoms;
	// Selection bounds snapshotted at drag start (smart guides use it + current delta)
	double dragSelX = 0.0, dragSelY = 0.0, dragSelW = 0.0, dragSelH = 0.0;
	// Marquee (rubber-band) selection
	bool marqueeCandidate = false;
	bool marqueeActive = false;
	math::Vec marqueeStart;
	math::Vec marqueeCurrent;
	// Smart alignment guides (during move drags)
	bool guideV = false, guideH = false;
	double guideX = 0.0, guideY = 0.0;

	std::string lastError;
	std::string lastErrorSource;
	bool pendingRebuild = false;

	// layout cached by rebuildUi
	float lastBoxW = 0.f, lastBoxH = 0.f;
	float topH = 40.f, paletteW = 248.f, inspectorW = 288.f, hintH = 22.f;
	math::Rect paletteRect;
	math::Rect inspectorRect;
	math::Rect viewportRect;
	math::Rect viewsRect;
	// floating component toolbar (draggable by its grip/background)
	math::Rect toolbarRect;
	float toolbarDx = 0.f, toolbarDy = 0.f;
	bool toolbarDragging = false;
	math::Vec toolbarDragStart;
	float toolbarDragDx0 = 0.f, toolbarDragDy0 = 0.f;
	// mapping computed in draw
	double targetW = 1024.0, targetH = 720.0;
	double ds = 1.0, dox = 0.0, doy = 0.0, designW = 1024.0, designH = 720.0;
	double viewScale = 1.0, viewOffX = 0.0, viewOffY = 0.0;
	// User camera layered on top of the auto-fit canvas mapping.
	double viewBaseScale = 1.0;
	double viewUserZoom = 1.0;
	double viewUserPanX = 0.0, viewUserPanY = 0.0;
	bool panningCanvas = false;
	int panButton = 0;
	bool panRightPending = false;
	bool panRightMoved = false;
	math::Vec panRightAccum;

	std::vector<DesignField*> fields;
	std::vector<UiButton> buttons;
	std::vector<UiLabel> labels;
	std::vector<math::Rect> rules;
	std::vector<SourceRow> sourceRows;
	std::vector<ViewCard> viewCards;
	std::vector<ViewCard> overviewCards;
	std::vector<DropZone> dropZones;

	// Toolbar layout (updated without rebuilding the whole UI while dragging).
	size_t toolbarButtonStart = 0;
	size_t toolbarButtonCount = 0;
	math::Rect toolbarLayoutRect;

	// Cached component name index / pointer list for the current view.
	uint64_t designRevision = 0;
	uint64_t componentIndexRevision = (uint64_t) -1;
	json_t* componentIndexDesign = NULL;
	int componentIndexView = -1;
	std::unordered_map<std::string, json_t*> componentIndex;
	std::vector<json_t*> viewComponents;
	struct CachedBounds {
		double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
	};
	std::unordered_map<json_t*, CachedBounds> boundsCache;
	uint64_t boundsCacheRevision = (uint64_t) -1;
	json_t* lastBuiltDesign = NULL;

	// Cached module/param list used by bindings, patch tab and pickers.
	std::shared_ptr<const std::vector<ModuleOption>> moduleOptionsCache;
	uint64_t moduleOptionsStamp = 0;
	bool moduleOptionsValid = false;

	// Per-revision view preview layout cache (sidebar thumbnails + overview).
	struct PreviewShape {
		float x = 0.f, y = 0.f, w = 0.f, h = 0.f;
		uint8_t type = 0; // 0 rect, 1 label, 2 circle, 3 button, 4 image
	};
	struct ViewPreviewCache {
		uint64_t revision = (uint64_t) -1;
		double cw = 0.0, ch = 0.0;
		std::vector<PreviewShape> shapes;
	};
	std::vector<ViewPreviewCache> previewCaches;
	uint64_t overviewLayoutRevision = (uint64_t) -1;
	math::Rect overviewLayoutViewport;
	int overviewLayoutCount = -1;

	// Monotonic paste suffix counters.
	std::map<std::string, int> pasteNameCounters;

	static panel::Manager* panelManager() {
		if (!APP || !APP->scene || !APP->scene->getDocument())
			return NULL;
		return APP->scene->getDocument()->panels();
	}

	static doc::Document* currentDoc() {
		return (APP && APP->scene) ? APP->scene->getDocument() : NULL;
	}

	subpatch::Info* targetInfo() {
		doc::Document* doc = currentDoc();
		if (!doc)
			return NULL;
		if (presentation)
			return doc->presentationInfo();
		subpatch::Manager& sm = subpatch::get();
		auto it = sm.subpatches.find(subpatchId);
		return it == sm.subpatches.end() ? NULL : &it->second;
	}

	json_t* currentView() {
		if (!design)
			return NULL;
		json_t* views = json_object_get(design, "views");
		if (!views || !json_is_array(views) || json_array_size(views) == 0)
			return NULL;
		if (editView < 0)
			editView = 0;
		if (editView >= (int) json_array_size(views))
			editView = (int) json_array_size(views) - 1;
		return json_array_get(views, (size_t) editView);
	}

	std::string currentViewName() {
		json_t* v = currentView();
		return getStr(v, "name", "");
	}

	json_t* currentComponents() {
		json_t* v = currentView();
		return v ? json_object_get(v, "components") : NULL;
	}

	void invalidateComponentCache() {
		componentIndexRevision = (uint64_t) -1;
		componentIndexDesign = NULL;
		componentIndexView = -1;
		componentIndex.clear();
		viewComponents.clear();
	}

	void ensureComponentCache() {
		if (componentIndexDesign == design && componentIndexRevision == designRevision && componentIndexView == editView)
			return;
		componentIndex.clear();
		viewComponents.clear();
		componentIndexDesign = design;
		componentIndexRevision = designRevision;
		componentIndexView = editView;
		json_t* comps = currentComponents();
		if (!comps || !json_is_array(comps))
			return;
		size_t i;
		json_t* c;
		json_array_foreach(comps, i, c) {
			if (!json_is_object(c))
				continue;
			viewComponents.push_back(c);
			size_t nlen = 0;
			const char* n = jsonStrPtr(c, "name", &nlen);
			if (n)
				componentIndex[std::string(n, nlen)] = c;
		}
	}

	int selectedCompIndex() {
		ensureComponentCache();
		json_t* comps = currentComponents();
		if (!comps || !json_is_array(comps) || selectedComp.empty())
			return -1;
		for (size_t i = 0; i < viewComponents.size(); i++) {
			if (jsonStrEquals(viewComponents[i], "name", selectedComp))
				return (int) i;
		}
		return -1;
	}

	json_t* selectedCompJson() {
		if (selectedComp.empty())
			return NULL;
		return componentByName(selectedComp);
	}

	json_t* componentByName(const std::string& name) {
		if (name.empty())
			return NULL;
		ensureComponentCache();
		auto it = componentIndex.find(name);
		return it == componentIndex.end() ? NULL : it->second;
	}

	bool isJsonSelected(json_t* c) const {
		if (!c)
			return false;
		size_t len = 0;
		const char* n = jsonStrPtr(c, "name", &len);
		if (!n || len == 0)
			return false;
		if (selectedComps.size() == 1) {
			const std::string& s = selectedComps[0];
			return s.size() == len && std::memcmp(s.data(), n, len) == 0;
		}
		if (!selectedSet.empty())
			return selectedSet.find(std::string(n, len)) != selectedSet.end();
		for (const std::string& s : selectedComps) {
			if (s.size() == len && std::memcmp(s.data(), n, len) == 0)
				return true;
		}
		return false;
	}

	bool isSelected(const std::string& name) const {
		return !name.empty() && selectedSet.find(name) != selectedSet.end();
	}

	int selectedCount() const {
		return (int) selectedComps.size();
	}

	void clearSelection() {
		selectedComp.clear();
		selectedComps.clear();
		selectedSet.clear();
	}

	void selectOnly(const std::string& name) {
		selectedComps.clear();
		selectedSet.clear();
		selectedComp.clear();
		if (!name.empty()) {
			selectedComps.push_back(name);
			selectedSet.insert(name);
			selectedComp = name;
		}
	}

	void selectAdd(const std::string& name) {
		if (name.empty())
			return;
		if (selectedSet.insert(name).second)
			selectedComps.push_back(name);
		selectedComp = name;
	}

	void selectToggle(const std::string& name) {
		if (name.empty())
			return;
		auto it = std::find(selectedComps.begin(), selectedComps.end(), name);
		if (it != selectedComps.end()) {
			selectedComps.erase(it);
			selectedSet.erase(name);
			if (selectedComp == name)
				selectedComp = selectedComps.empty() ? "" : selectedComps.back();
		}
		else {
			selectedComps.push_back(name);
			selectedSet.insert(name);
			selectedComp = name;
		}
	}

	void normalizeSelection() {
		json_t* comps = currentComponents();
		if (!comps || !json_is_array(comps) || selectedComps.empty()) {
			if (selectedComps.empty()) {
				selectedComp.clear();
				selectedSet.clear();
			}
			else {
				clearSelection();
			}
			return;
		}
		ensureComponentCache();
		std::vector<std::string> kept;
		kept.reserve(selectedComps.size());
		std::unordered_set<std::string> seen;
		for (const std::string& n : selectedComps) {
			if (seen.insert(n).second && componentIndex.count(n))
				kept.push_back(n);
		}
		selectedComps.swap(kept);
		selectedSet.clear();
		for (const std::string& n : selectedComps)
			selectedSet.insert(n);
		if (selectedComps.empty()) {
			selectedComp.clear();
		}
		else if (!isSelected(selectedComp)) {
			selectedComp = selectedComps.back();
		}
	}

	bool selectionBounds(double* xOut, double* yOut, double* wOut, double* hOut) {
		bool any = false;
		double x1 = 0.0, y1 = 0.0, x2 = 0.0, y2 = 0.0;
		for (const std::string& n : selectedComps) {
			json_t* c = componentByName(n);
			if (!c || getBoolVal(c, "locked", false))
				continue;
			double x, y, w, h;
			componentBounds(c, &x, &y, &w, &h);
			if (!any) {
				x1 = x; y1 = y; x2 = x + w; y2 = y + h;
				any = true;
			}
			else {
				x1 = std::min(x1, x);
				y1 = std::min(y1, y);
				x2 = std::max(x2, x + w);
				y2 = std::max(y2, y + h);
			}
		}
		if (!any)
			return false;
		if (xOut) *xOut = x1;
		if (yOut) *yOut = y1;
		if (wOut) *wOut = x2 - x1;
		if (hOut) *hOut = y2 - y1;
		return true;
	}


	json_t* macrosArray() {
		if (!design)
			return NULL;
		json_t* macros = json_object_get(design, "macros");
		if (!macros || !json_is_array(macros)) {
			macros = json_array();
			json_object_set_new(design, "macros", macros);
		}
		return macros;
	}

	json_t* selectedMacroJson() {
		json_t* macros = macrosArray();
		if (!macros || selectedMacro < 0 || selectedMacro >= (int) json_array_size(macros))
			return NULL;
		return json_array_get(macros, (size_t) selectedMacro);
	}

	void removeFields() {
		suppressFieldCommits = true;
		for (DesignField* f : fields) {
			f->onCommit = nullptr;
			if (APP && APP->event && APP->event->selectedWidget == f)
				APP->event->setSelectedWidget(NULL);
			removeChild(f);
			delete f;
		}
		fields.clear();
		suppressFieldCommits = false;
	}

	void destroyDesign() {
		if (design) {
			json_decref(design);
			design = NULL;
		}
		lastBuiltDesign = NULL;
		invalidateComponentCache();
		boundsCache.clear();
		boundsCacheRevision = (uint64_t) -1;
	}

	void clearUi() {
		removeFields();
		buttons.clear();
		labels.clear();
		rules.clear();
		sourceRows.clear();
		viewCards.clear();
		overviewCards.clear();
		dropZones.clear();
	}

	uint64_t computeStoredStamp(subpatch::Info* info) {
		if (!info)
			return 0;
		uint64_t h = 1469598103934665603ULL;
		auto mix = [&](uint64_t v) {
			h ^= v;
			h *= 1099511628211ULL;
		};
		mix((uint64_t) info->panelDesign.size());
		mix((uint64_t) info->panelSource.size());
		mix((uint64_t) (uintptr_t) (info->panelDesign.empty() ? "" : info->panelDesign.data()));
		mix((uint64_t) (uintptr_t) (info->panelSource.empty() ? "" : info->panelSource.data()));
		mix((uint64_t) info->panelName.size());
		mix((uint64_t) info->panelHp);
		if (!presentation)
			mix(subpatch::get().revision);
		if (APP && APP->history) {
			mix((uint64_t) APP->history->actions.size());
			mix((uint64_t) APP->history->actionIndex);
			if (APP->history->actionIndex > 0 && APP->history->actionIndex <= (int) APP->history->actions.size())
				mix((uint64_t) (uintptr_t) APP->history->actions[APP->history->actionIndex - 1]);
			if (APP->history->actionIndex >= 0 && APP->history->actionIndex < (int) APP->history->actions.size())
				mix((uint64_t) (uintptr_t) APP->history->actions[APP->history->actionIndex]);
		}
		return h;
	}

	void cacheStoredInfo(subpatch::Info* info) {
		if (!info) {
			storedCacheValid = false;
			return;
		}
		lastStoredDesignSize = info->panelDesign.size();
		lastStoredSourceSize = info->panelSource.size();
		lastStoredDesignHash = hashString(info->panelDesign);
		lastStoredSourceHash = hashString(info->panelSource);
		lastStoredStamp = computeStoredStamp(info);
		storedCacheValid = true;
	}

	bool storedInfoDiffers(subpatch::Info* info) {
		if (!info)
			return false;
		if (!storedCacheValid)
			return true;
		if (info->panelDesign.size() != lastStoredDesignSize || info->panelSource.size() != lastStoredSourceSize)
			return true;
		if (hashString(info->panelDesign) != lastStoredDesignHash)
			return true;
		if (hashString(info->panelSource) != lastStoredSourceHash)
			return true;
		return false;
	}

	void loadFromStored() {
		subpatch::Info* info = targetInfo();
		if (!info) {
			closeSelf();
			return;
		}
		panelName = info->panelName;
		destroyDesign();
		scriptAuthored = false;
		synced = true;
		promptReplace = false;
		pendingScriptRedirect = false;
		clearSelection();
		selectedMacro = -1;
		dragging = false;
		dragChanged = false;
		dragResizeComp = NULL;
		marqueeCandidate = false;
		marqueeActive = false;
		dragItems.clear();
		guideV = guideH = false;
		sourceDragCandidate = false;
		sourceDragActive = false;
		sourceDragKind = 0;
		pressedButton = -1;
		pressedSourceRow = -1;
		pressedViewCardIndex = -1;
		if (!info->panelDesign.empty()) {
			json_error_t jerr;
			json_t* parsed = json_loads(info->panelDesign.c_str(), 0, &jerr);
			if (parsed && json_is_object(parsed)) {
				design = parsed;
			}
			else if (parsed) {
				json_decref(parsed);
				design = NULL;
			}
		}
		if (!design && !info->panelSource.empty()) {
			// Script-authored panel with no design model: switch to script editing mode.
			scriptAuthored = true;
			promptReplace = false;
			pendingScriptRedirect = true;
		}
		if (!design && !scriptAuthored) {
			double cw = 1024.0, ch = 720.0;
			if (presentation && APP && APP->scene) {
				cw = std::max(160.0, (double) APP->scene->box.size.x);
				ch = std::max(120.0, (double) APP->scene->box.size.y);
			}
			int hp = info->panelHp > 0 ? info->panelHp : 12;
			design = paneldesign::createDefault(presentation, hp, cw, ch);
		}
		if (design) {
			json_t* views = json_object_get(design, "views");
			if (!views || !json_is_array(views) || json_array_size(views) == 0) {
				editView = 0;
			}
			else if (editView >= (int) json_array_size(views)) {
				editView = (int) json_array_size(views) - 1;
			}
			if (editView < 0)
				editView = 0;
			if (!info->panelSource.empty())
				synced = paneldesign::generateScript(design, presentation) == info->panelSource;
			else
				synced = false;
		}
		designRevision++;
		cacheStoredInfo(info);
		pendingRebuild = true;
	}

	void syncFromStored() {
		subpatch::Info* info = targetInfo();
		if (!info) {
			closeSelf();
			return;
		}
		uint64_t stamp = computeStoredStamp(info);
		bool check = !storedCacheValid || stamp != lastStoredStamp;
		// Small designs are cheap to hash every frame (guaranteed immediate detection).
		// Multi-MB stored strings rely on stamp/revision plus a throttled hash fallback.
		if (!check) {
			if (info->panelDesign.size() + info->panelSource.size() <= 4096)
				check = true;
			else if ((++syncCheckCounter & 63u) == 0u)
				check = true;
		}
		if (!check)
			return;
		if (storedInfoDiffers(info)) {
			// External change (Rack undo/redo, MCP or script): abort local drag.
			dragging = false;
			dragChanged = false;
			loadFromStored();
		}
		else {
			lastStoredStamp = stamp;
		}
	}

	void closeSelf() {
		panelDesignerClose();
	}

	bool applyLocalDesign(bool structural = false) {
		if (!design)
			return false;
		doc::Document* doc = currentDoc();
		if (!doc)
			return false;
		json_t* args = json_object();
		json_object_set_new(args, "target", json_string(presentation ? "presentation" : "panel"));
		json_object_set_new(args, "subpatchId", json_integer(presentation ? 0 : subpatchId));
		json_object_set_new(args, "design", json_incref(design));
		if (!panelName.empty())
			json_object_set_new(args, "name", json_string(panelName.c_str()));
		json_t* res = NULL;
		std::string err;
		bool ok = doc->dispatchCall("design.set", args, true, &res, &err);
		json_decref(args);
		if (res)
			json_decref(res);
		if (!ok) {
			lastError = err.empty() ? tr("Designer.error.invalidDesign") : err;
			lastErrorSource = "design.set";
			// Roll back to last valid stored design
			loadFromStored();
			pendingRebuild = true;
			return false;
		}
		lastError.clear();
		lastErrorSource.clear();
		designRevision++;
		if (subpatch::Info* info = targetInfo()) {
			panelName = info->panelName;
			// design.set regenerated the source from this exact design.
			synced = true;
			cacheStoredInfo(info);
		}
		// Non-structural commits must still refresh cached UI/layout.
		pendingRebuild = true;
		(void) structural;
		return true;
	}

	bool runOp(const std::string& op, json_t* args, json_t** resultOut = NULL, bool structural = false) {
		if (!design)
			return false;
		json_t* reqArgs = args ? args : json_object();
		json_t* res = NULL;
		std::string err;
		int hpFallback = presentation ? 12 : (targetInfo() ? targetInfo()->panelHp : 12);
		bool wantResult = resultOut != NULL;
		// design.set validates/generates once; avoid the duplicate validation here.
		bool ok = paneldesign::applyOperation(design, presentation, hpFallback, op, reqArgs,
		                                      wantResult ? &res : NULL, &err, false);
		if (!args && reqArgs)
			json_decref(reqArgs);
		if (!ok) {
			lastError = err.empty() ? tr("Designer.error.invalidOperation") : err;
			lastErrorSource = "design.op";
			if (res)
				json_decref(res);
			pendingRebuild = true;
			return false;
		}
		bool applied = applyLocalDesign(structural);
		if (!applied) {
			if (res)
				json_decref(res);
			return false;
		}
		if (resultOut) {
			*resultOut = res;
		}
		else if (res) {
			json_decref(res);
		}
		return true;
	}

	// ---- coordinate mapping ----
	void updateMapping() {
		subpatch::Info* info = targetInfo();
		if (!info)
			return;
		if (presentation) {
			targetW = std::max(160.0, (double) box.size.x);
			targetH = std::max(120.0, (double) box.size.y);
			if (design) {
				designW = std::max(1.0, getNum(design, "canvasWidth", 1024.0));
				designH = std::max(1.0, getNum(design, "canvasHeight", 720.0));
			}
			else {
				designW = targetW;
				designH = targetH;
			}
			ds = std::min(targetW / designW, targetH / designH);
			dox = (targetW - designW * ds) * 0.5;
			doy = (targetH - designH * ds) * 0.5;
		}
		else {
			int hp = design ? (int) std::lround(getNum(design, "hp", info->panelHp)) : info->panelHp;
			hp = std::max(1, std::min(128, hp));
			targetW = hp * 15.0;
			targetH = 340.0;
			designW = targetW;
			designH = targetH;
			ds = 1.0;
			dox = doy = 0.0;
		}
		if (viewportRect.size.x <= 0.f || viewportRect.size.y <= 0.f) {
			viewScale = 1.0;
			viewOffX = viewOffY = 0.0;
			return;
		}
		viewBaseScale = std::min((double) viewportRect.size.x / std::max(1.0, targetW),
		                         (double) viewportRect.size.y / std::max(1.0, targetH));
		viewBaseScale = std::max(0.05, viewBaseScale);
		double minZ = (double) nav::minZoom(nav::getSettings());
		double maxZ = (double) nav::maxZoom(nav::getSettings());
		// Fit is always allowed, even outside the configured manual zoom range.
		double baseDesign = ds * viewBaseScale;
		double minDesign = std::min(minZ, baseDesign);
		double maxDesign = std::max(maxZ, baseDesign);
		double minTarget = (ds > 0.0) ? (minDesign / ds) : minZ;
		double maxTarget = (ds > 0.0) ? (maxDesign / ds) : maxZ;
		viewScale = std::max(minTarget, std::min(maxTarget, viewBaseScale * viewUserZoom));
		double cx = viewportRect.pos.x + viewportRect.size.x * 0.5;
		double cy = viewportRect.pos.y + viewportRect.size.y * 0.5;
		viewOffX = cx + viewUserPanX - targetW * viewScale * 0.5;
		viewOffY = cy + viewUserPanY - targetH * viewScale * 0.5;
	}

	math::Vec logicalToLocal(double x, double y) const {
		double tx = dox + x * ds;
		double ty = doy + y * ds;
		return math::Vec((float) (viewOffX + tx * viewScale), (float) (viewOffY + ty * viewScale));
	}

	math::Vec localToLogical(math::Vec p) const {
		double tx = ((double) p.x - viewOffX) / viewScale;
		double ty = ((double) p.y - viewOffY) / viewScale;
		return math::Vec((float) ((tx - dox) / ds), (float) ((ty - doy) / ds));
	}

	math::Rect logicalRectToLocal(double x, double y, double w, double h) const {
		math::Vec a = logicalToLocal(x, y);
		math::Vec b = logicalToLocal(x + w, y + h);
		return math::Rect(a.x, a.y, std::max(1.f, b.x - a.x), std::max(1.f, b.y - a.y));
	}

	// ---- user canvas camera (pan / zoom on top of auto-fit) ----
	double currentDesignScale() const {
		return ds * viewScale;
	}

	void canvasDesignScaleRange(double* minOut, double* maxOut) const {
		double baseDesign = ds * viewBaseScale;
		double minZ = (double) nav::minZoom(nav::getSettings());
		double maxZ = (double) nav::maxZoom(nav::getSettings());
		*minOut = std::min(minZ, baseDesign);
		*maxOut = std::max(maxZ, baseDesign);
	}

	void panCanvasBy(math::Vec contentDelta) {
		viewUserPanX += contentDelta.x;
		viewUserPanY += contentDelta.y;
		updateMapping();
	}

	void panCanvasViewDelta(math::Vec viewDelta) {
		viewUserPanX -= viewDelta.x;
		viewUserPanY -= viewDelta.y;
		updateMapping();
	}

	void resetCanvasView() {
		viewUserZoom = 1.0;
		viewUserPanX = 0.0;
		viewUserPanY = 0.0;
		updateMapping();
	}

	void zoomCanvasToDesignScale(double newDesignScale, math::Vec pivot) {
		updateMapping();
		if (!(viewScale > 0.0) || !(viewBaseScale > 0.0) || !(ds > 0.0))
			return;
		double minD, maxD;
		canvasDesignScaleRange(&minD, &maxD);
		newDesignScale = std::max(minD, std::min(maxD, newDesignScale));
		double newTargetScale = newDesignScale / ds;
		double tx = ((double) pivot.x - viewOffX) / viewScale;
		double ty = ((double) pivot.y - viewOffY) / viewScale;
		double cx = viewportRect.pos.x + viewportRect.size.x * 0.5;
		double cy = viewportRect.pos.y + viewportRect.size.y * 0.5;
		viewUserPanX = (double) pivot.x - cx - (tx - targetW * 0.5) * newTargetScale;
		viewUserPanY = (double) pivot.y - cy - (ty - targetH * 0.5) * newTargetScale;
		viewUserZoom = newTargetScale / viewBaseScale;
		updateMapping();
	}

	void zoomCanvasBy(double factor, math::Vec pivot) {
		updateMapping();
		if (!(factor > 0.0) || !std::isfinite(factor))
			return;
		zoomCanvasToDesignScale(currentDesignScale() * factor, pivot);
	}

	void zoomCanvasStep(int direction, math::Vec pivot) {
		updateMapping();
		zoomCanvasToDesignScale(nav::steppedZoom((float) currentDesignScale(), direction), pivot);
	}

	void zoomCanvas100() {
		updateMapping();
		zoomCanvasToDesignScale(1.0, viewportRect.getCenter());
	}

	void fitCanvasAll() {
		resetCanvasView();
	}

	void fitCanvasSelection() {
		double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
		if (!selectionBounds(&x, &y, &w, &h)) {
			fitCanvasAll();
			return;
		}
		updateMapping();
		if (!(ds > 0.0) || !(viewScale > 0.0))
			return;
		double minD, maxD;
		canvasDesignScaleRange(&minD, &maxD);
		// Leave a constant 24 screen px margin around the selection.
		math::Rect inner = viewportRect;
		if (inner.size.x > 96.f && inner.size.y > 96.f) {
			inner.pos.x += 24.f;
			inner.pos.y += 24.f;
			inner.size.x -= 48.f;
			inner.size.y -= 48.f;
		}
		nav::Camera cam;
		cam.zoom = (float) currentDesignScale();
		cam.pan = math::Vec((float) (viewOffX + dox * viewScale), (float) (viewOffY + doy * viewScale));
		math::Rect designBounds((float) x, (float) y, (float) w, (float) h);
		cam.fitBounds(designBounds, inner, 0.f, (float) minD, (float) maxD);
		double newTargetScale = (double) cam.zoom / ds;
		double offX = (double) cam.pan.x - dox * newTargetScale;
		double offY = (double) cam.pan.y - doy * newTargetScale;
		double cx = viewportRect.pos.x + viewportRect.size.x * 0.5;
		double cy = viewportRect.pos.y + viewportRect.size.y * 0.5;
		viewUserPanX = offX - cx + targetW * newTargetScale * 0.5;
		viewUserPanY = offY - cy + targetH * newTargetScale * 0.5;
		viewUserZoom = newTargetScale / viewBaseScale;
		updateMapping();
	}

	math::Vec canvasZoomPivot(math::Vec pointer) const {
		if (nav::getSettings().zoomPivot == nav::PIVOT_CENTER)
			return viewportRect.getCenter();
		return pointer;
	}

	bool canvasHoveredAt(math::Vec pos) const {
		if (!design || scriptAuthored || promptReplace || overviewMode || !viewportRect.contains(pos))
			return false;
		if (toolbarRect.size.x > 0.f && toolbarRect.size.y > 0.f && toolbarRect.contains(pos))
			return false;
		return true;
	}

	bool canvasSpacePanActive() const {
		if (!APP || !APP->scene)
			return false;
		return APP->scene->isHandMode() || (nav::getSettings().panSpaceDrag && APP->scene->isSpaceHeld());
	}

	void componentBounds(json_t* c, double* x, double* y, double* w, double* h) {
		*x = getNum(c, "x", 0.0);
		*y = getNum(c, "y", 0.0);
		*w = getNum(c, "w", 0.0);
		*h = getNum(c, "h", 0.0);
		bool isRound = jsonStrEquals(c, "kind", "knob") || jsonStrEquals(c, "kind", "led");
		if (isRound) {
			double side = std::min(*w, *h);
			*x += (*w - side) * 0.5;
			*y += (*h - side) * 0.5;
			*w = side;
			*h = side;
		}
		else if (jsonStrEquals(c, "kind", "label")) {
			double fs = getNum(c, "fontSize", 11.0);
			size_t labelLen = 0;
			const char* label = jsonStrPtr(c, "label", &labelLen);
			int codepoints = 0;
			if (label) {
				for (size_t i = 0; i < labelLen; i++) {
					if (((unsigned char) label[i] & 0xC0) != 0x80)
						codepoints++;
				}
			}
			*w = std::max(fs * 2.0, codepoints * fs * 0.58);
			*h = std::max(fs * 1.4, 10.0);
		}
	}

	void componentBoundsCached(json_t* c, double* x, double* y, double* w, double* h) {
		if (!c) {
			*x = *y = *w = *h = 0.0;
			return;
		}
		if (boundsCacheRevision != designRevision) {
			boundsCache.clear();
			boundsCacheRevision = designRevision;
		}
		auto it = boundsCache.find(c);
		if (it != boundsCache.end()) {
			*x = it->second.x;
			*y = it->second.y;
			*w = it->second.w;
			*h = it->second.h;
			return;
		}
		CachedBounds cb;
		componentBounds(c, &cb.x, &cb.y, &cb.w, &cb.h);
		boundsCache[c] = cb;
		*x = cb.x;
		*y = cb.y;
		*w = cb.w;
		*h = cb.h;
	}

	// ---- UI building ----
	// While cullingInspector is true we are building scrollable inspector content:
	// it tags items for clipping/scroll shifting and tracks the total content height.
	void addButton(UiButton b) {
		if (cullingInspector) {
			b.inspector = true;
			inspectorContentMaxY = std::max(inspectorContentMaxY, b.rect.pos.y + b.rect.size.y);
		}
		buttons.push_back(std::move(b));
	}

	void addRule(float x, float y, float w, float h = 1.f) {
		if (cullingInspector)
			inspectorContentMaxY = std::max(inspectorContentMaxY, y + h);
		rules.push_back(math::Rect(x, y, w, h));
	}

	void addLabel(const std::string& text, float x, float y, float size = 10.f, int style = 0, int align = 0, int weight = 0) {
		if (cullingInspector) {
			float bottom = y + size * 0.7f;
			inspectorContentMaxY = std::max(inspectorContentMaxY, bottom);
		}
		UiLabel l;
		l.text = text;
		l.x = x;
		l.y = y;
		l.size = size;
		l.style = style;
		l.align = align;
		l.weight = weight;
		l.inspector = cullingInspector;
		labels.push_back(std::move(l));
	}

	DesignField* addFieldAt(math::Rect r, const std::string& value, const std::string& placeholder,
	                        std::function<void(const std::string&)> commit) {
		if (cullingInspector)
			inspectorContentMaxY = std::max(inspectorContentMaxY, r.pos.y + r.size.y);
		DesignField* f = new DesignField;
		f->box.pos = r.pos;
		f->box.size = r.size;
		f->placeholder = placeholder;
		f->onCommit = commit;
		f->setValueText(value);
		addChild(f);
		fields.push_back(f);
		return f;
	}

	void shiftInspectorContent(float dy) {
		if (dy == 0.f)
			return;
		for (UiButton& b : buttons) {
			if (b.inspector)
				b.rect.pos.y += dy;
		}
		for (UiLabel& l : labels) {
			if (l.inspector)
				l.y += dy;
		}
		for (math::Rect& r : rules)
			r.pos.y += dy;
		for (DesignField* f : fields) {
			if (f)
				f->box.pos.y += dy;
		}
		for (DropZone& dz : dropZones)
			dz.rect.pos.y += dy;
	}

	void updateFieldVisibility() {
		if (cullBottom <= cullTop)
			return;
		for (DesignField* f : fields) {
			if (!f)
				continue;
			float top = f->box.pos.y;
			float bottom = top + f->box.size.y;
			bool visible = bottom > cullTop && top < cullBottom;
			if (visible)
				f->show();
			else
				f->hide();
		}
	}

	void setInspectorScroll(float newScroll) {
		newScroll = std::max(0.f, std::min(inspectorMaxScroll, newScroll));
		float delta = newScroll - inspectorScroll;
		if (delta == 0.f)
			return;
		inspectorScroll = newScroll;
		shiftInspectorContent(-delta);
		updateFieldVisibility();
	}

	DesignField* addRowField(float x, float y, float labelW, float fieldW, const char* labelKey,
	                         const std::string& value, const std::string& placeholder,
	                         std::function<void(const std::string&)> commit) {
		addLabel(tr(labelKey), x, y + 11.f, 9.5f, 1, 0, 1);
		return addFieldAt(math::Rect(x + labelW, y, fieldW, 22.f), value, placeholder, commit);
	}

	std::string bindingModule(json_t* b) { return getStr(b, "module"); }
	std::string bindingParam(json_t* b) { return getStr(b, "param"); }

	void addBindingRows(float x, float& y, float totalW, const std::string& target, const std::string& owner,
	                    json_t* ownerJ, bool allowAdd, bool showLabel = true) {
		if (showLabel)
			addLabel(tr("Designer.bindings"), x, y + 11.f, 10.f, 1, 0, 0);
		if (allowAdd) {
			UiButton add;
			float bw = std::max(76.f, measureText(APP->window->vg, tr("Designer.addBinding"), 9.5f, 1) + 20.f);
			add.rect = math::Rect(x + totalW - bw, showLabel ? y - 2.f : y, bw, 24.f);
			add.text = tr("Designer.addBinding");
			add.style = 1;
			add.onClick = [this, target, owner]() {
				openParamPicker(target, owner, -1, true);
			};
			addButton(std::move(add));
		}
		y += showLabel ? 27.f : 28.f;
		json_t* bindings = ownerJ ? json_object_get(ownerJ, "bindings") : NULL;
		if (!bindings || !json_is_array(bindings))
			return;
		size_t i;
		json_t* b;
		json_array_foreach(bindings, i, b) {
			if (!json_is_object(b))
				continue;
			int index = (int) i;
			std::string targetCopy = target;
			std::string ownerCopy = owner;
			float gap = 3.f;
			float delW = 22.f;
			float avail = std::max(120.f, totalW - delW - gap * 3.f);
			float modW = avail * 0.30f;
			float parW = avail * 0.42f;
			float rangeW = avail * 0.28f;
			float bx = x;
			UiButton modBtn;
			modBtn.rect = math::Rect(bx, y, modW, 24.f);
			std::string modText = bindingModuleText(b);
			modBtn.text = modText.empty() ? tr("Designer.pickModule") : modText;
			modBtn.onClick = [this, targetCopy, ownerCopy, index]() { openParamPicker(targetCopy, ownerCopy, index, false); };
			addButton(std::move(modBtn));
			bx += modW + gap;
			UiButton parBtn;
			parBtn.rect = math::Rect(bx, y, parW, 24.f);
			std::string parText = bindingParamText(b);
			parBtn.text = parText.empty() ? tr("Designer.pickParam") : parText;
			parBtn.onClick = [this, targetCopy, ownerCopy, index]() { openParamPicker(targetCopy, ownerCopy, index, false); };
			addButton(std::move(parBtn));
			bx += parW + gap;
			UiButton rangeBtn;
			rangeBtn.rect = math::Rect(bx, y, rangeW, 24.f);
			double mn = getNum(b, "min", 0.0);
			double mx = getNum(b, "max", 1.0);
			rangeBtn.text = std::to_string((int) std::lround(mn * 100.0)) + "–" + std::to_string((int) std::lround(mx * 100.0)) + "%";
			rangeBtn.onClick = [this, targetCopy, ownerCopy, index, mn, mx]() { openRangePicker(targetCopy, ownerCopy, index, mn, mx); };
			addButton(std::move(rangeBtn));
			bx += rangeW + gap;
			UiButton del;
			del.rect = math::Rect(bx, y, delW, 24.f);
			del.icon = "x";
			del.style = 5;
			del.text = "";
			del.onClick = [this, targetCopy, ownerCopy, index]() {
				json_t* args = json_object();
				json_object_set_new(args, "target", json_string(targetCopy.c_str()));
				json_object_set_new(args, "name", json_string(ownerCopy.c_str()));
				json_object_set_new(args, "index", json_integer(index));
				runOp("removeBinding", args, NULL, true);
				json_decref(args);
				pendingRebuild = true;
			};
			addButton(std::move(del));
			y += 28.f;
		}
		y += 2.f;
	}

	static std::string sanitizeName(const std::string& raw, const std::string& fallback) {
		std::string out;
		for (unsigned char c : raw) {
			if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
				out.push_back((char) c);
			else if (c == ' ' || c == '-' || c == '_')
				out.push_back('_');
			if (out.size() >= 24)
				break;
		}
		if (out.empty())
			out = fallback;
		return out;
	}

	bool designComponentNameExists(const std::string& name) {
		if (!design)
			return false;
		json_t* views = json_object_get(design, "views");
		if (!views || !json_is_array(views))
			return false;
		size_t vi, ci;
		json_t* v;
		json_t* c;
		json_array_foreach(views, vi, v) {
			json_t* comps = json_is_object(v) ? json_object_get(v, "components") : NULL;
			if (!comps || !json_is_array(comps))
				continue;
			json_array_foreach(comps, ci, c) {
				if (json_is_object(c) && getStr(c, "name") == name)
					return true;
			}
		}
		return false;
	}

	std::string uniqueComponentName(const std::string& prefix) {
		std::string base = prefix.empty() ? "comp" : prefix;
		for (int i = 1; i < 10000; i++) {
			std::string name = base + std::to_string(i);
			if (name.size() > 64)
				name.resize(64);
			if (!designComponentNameExists(name))
				return name;
		}
		return "comp";
	}

	bool designNameExists(const char* arrayKey, const std::string& name) {
		if (!design)
			return false;
		json_t* arr = json_object_get(design, arrayKey);
		if (!arr || !json_is_array(arr))
			return false;
		size_t i;
		json_t* e;
		json_array_foreach(arr, i, e) {
			if (json_is_object(e) && getStr(e, "name") == name)
				return true;
		}
		return false;
	}

	std::string uniqueMacroName() {
		for (int i = 1; i < 10000; i++) {
			std::string name = "Macro" + std::to_string(i);
			if (!designNameExists("macros", name))
				return name;
		}
		return "Macro";
	}

	std::string uniqueViewName(const std::string& prefix = "Page ") {
		for (int i = 1; i < 10000; i++) {
			std::string name = prefix + std::to_string(i);
			if (!designNameExists("views", name))
				return name;
		}
		return "Page";
	}

	std::string uniqueAssetId() {
		for (int i = 1; i < 10000; i++) {
			std::string id = "asset" + std::to_string(i);
			bool exists = false;
			if (design) {
				json_t* assets = json_object_get(design, "assets");
				if (assets && json_is_array(assets)) {
					size_t ai;
					json_t* a;
					json_array_foreach(assets, ai, a) {
						if (json_is_object(a) && getStr(a, "id") == id) {
							exists = true;
							break;
						}
					}
				}
			}
			if (!exists)
				return id;
		}
		return "asset";
	}

	uint64_t computeModuleOptionsStamp() const {
		uint64_t h = 1469598103934665603ULL;
		auto mix = [&](uint64_t v) {
			h ^= v;
			h *= 1099511628211ULL;
		};
		mix(presentation ? 1u : 0u);
		mix((uint64_t) subpatchId);
		if (!APP || !APP->scene || !APP->scene->rack)
			return h;
		mix(subpatch::get().revision);
		widget::Widget* container = APP->scene->rack->getModuleContainer();
		if (container) {
			for (widget::Widget* w : container->children) {
				ModuleWidget* mw = dynamic_cast<ModuleWidget*>(w);
				if (!mw || !mw->module)
					continue;
				mix((uint64_t) mw->module->id);
				mix((uint64_t) (uintptr_t) mw->module);
			}
		}
		return h;
	}

	std::shared_ptr<const std::vector<ModuleOption>> getModuleOptions() {
		uint64_t stamp = computeModuleOptionsStamp();
		if (moduleOptionsCache && moduleOptionsValid && stamp == moduleOptionsStamp)
			return moduleOptionsCache;
		std::shared_ptr<std::vector<ModuleOption>> out = std::make_shared<std::vector<ModuleOption>>();
		if (APP && APP->scene && APP->scene->rack) {
			std::set<int64_t> scope;
			if (!presentation) {
				std::vector<int64_t> ids = subpatch::subtreeModules(subpatch::get(), subpatchId);
				scope.insert(ids.begin(), ids.end());
			}
			widget::Widget* container = APP->scene->rack->getModuleContainer();
			if (container) {
				for (widget::Widget* w : container->children) {
					ModuleWidget* mw = dynamic_cast<ModuleWidget*>(w);
					if (!mw || !mw->module)
						continue;
					engine::Module* m = mw->module;
					if (!presentation && !scope.count(m->id))
						continue;
					ModuleOption mo;
					mo.id = m->id;
					mo.fullName = m->model ? m->model->getFullName() : ("Module " + std::to_string((long long) m->id));
					mo.lowerFullName = string::lowercase(mo.fullName);
					mo.query = mo.fullName;
					for (int pi = 0; pi < (int) m->paramQuantities.size(); pi++) {
						engine::ParamQuantity* pq = m->paramQuantities[pi];
						if (!pq)
							continue;
						ModuleOption::ParamOption po;
						po.index = pi;
						po.name = pq->name.empty() ? ("param" + std::to_string(pi)) : pq->name;
						std::string pl = pq->getLabel();
						po.label = pl.empty() ? po.name : pl;
						std::string disp = pq->getDisplayValueString();
						std::string unit = pq->getUnit();
						if (!unit.empty() && disp.find(unit) == std::string::npos)
							disp += unit;
						po.display = disp;
						po.lowerName = string::lowercase(po.name);
						po.lowerLabel = string::lowercase(po.label);
						mo.params.push_back(std::move(po));
					}
					out->push_back(std::move(mo));
				}
			}
		}
		moduleOptionsCache = out;
		moduleOptionsStamp = stamp;
		moduleOptionsValid = true;
		return moduleOptionsCache;
	}

	engine::Module* findModuleForBinding(json_t* b) {
		if (!b || !APP || !APP->engine)
			return NULL;
		int64_t id = (int64_t) getNum(b, "moduleId", 0.0);
		if (id > 0)
			return APP->engine->getModule(id);
		std::string q = getStr(b, "module");
		if (q.empty())
			return NULL;
		std::string ql = string::lowercase(q);
		std::shared_ptr<const std::vector<ModuleOption>> mods = getModuleOptions();
		for (const ModuleOption& mo : *mods) {
			if (mo.lowerFullName == ql || mo.query == q)
				return APP->engine->getModule(mo.id);
		}
		return NULL;
	}

	engine::ParamQuantity* findParamForBinding(engine::Module* m, const std::string& param) {
		if (!m)
			return NULL;
		std::string pl = string::lowercase(param);
		std::shared_ptr<const std::vector<ModuleOption>> mods = getModuleOptions();
		for (const ModuleOption& mo : *mods) {
			if (mo.id != m->id)
				continue;
			for (const ModuleOption::ParamOption& po : mo.params) {
				if (po.lowerName == pl || po.lowerLabel == pl) {
					if (po.index >= 0 && po.index < (int) m->paramQuantities.size())
						return m->paramQuantities[po.index];
					return NULL;
				}
			}
		}
		for (int i = 0; i < (int) m->paramQuantities.size(); i++) {
			engine::ParamQuantity* pq = m->paramQuantities[i];
			if (!pq)
				continue;
			if (string::lowercase(pq->name) == pl || string::lowercase(pq->getLabel()) == pl)
				return pq;
		}
		return NULL;
	}

	std::string bindingModuleText(json_t* b) {
		engine::Module* m = findModuleForBinding(b);
		if (m && m->model) {
			std::string name = m->model->name.empty() ? m->model->getFullName() : m->model->name;
			return name;
		}
		return getStr(b, "module");
	}

	std::string bindingParamText(json_t* b) {
		engine::Module* m = findModuleForBinding(b);
		std::string p = getStr(b, "param");
		if (m) {
			if (engine::ParamQuantity* pq = findParamForBinding(m, p)) {
				std::string label = pq->getLabel();
				if (label.empty()) label = pq->name;
				return label;
			}
		}
		return p;
	}

	double gridSnap(double v, int mods = 0) const {
		double g = std::max(2, settings::designerGridSize);
		int m = mods;
		if (!mods && APP && APP->window)
			m = APP->window->getMods();
		bool freeMove = (m & GLFW_MOD_ALT) != 0;
		if (settings::designerSnapGrid && !freeMove)
			return std::round(v / g) * g;
		return std::round(v);
	}

	bool runBatch(const std::vector<std::pair<std::string, json_t*>>& ops) {
		if (!design)
			return false;
		std::string err;
		int hpFallback = presentation ? 12 : (targetInfo() ? targetInfo()->panelHp : 12);
		// One backup copy for the whole batch. Validation and script generation happen
		// once in design.set below (validateAfter=false avoids a duplicate validate).
		bool ok = paneldesign::applyOperations(design, presentation, hpFallback, ops, NULL, &err, false);
		for (const auto& op : ops) {
			if (op.second)
				json_decref(op.second);
		}
		if (!ok) {
			lastError = err.empty() ? tr("Designer.error.invalidOperation") : err;
			lastErrorSource = "design.op";
			pendingRebuild = true;
			return false;
		}
		if (!applyLocalDesign(true))
			return false;
		return true;
	}

	void componentBoundsOffsets(json_t* c, double* ox, double* oy) {
		double x, y, w, h;
		componentBounds(c, &x, &y, &w, &h);
		*ox = x - getNum(c, "x", 0.0);
		*oy = y - getNum(c, "y", 0.0);
	}

	void snapshotGuideLines() {
		dragGuideLinesV.clear();
		dragGuideLinesH.clear();
		dragGuideLinesV.reserve(4 + viewComponents.size() * 3);
		dragGuideLinesH.reserve(4 + viewComponents.size() * 3);
		dragGuideLinesV.push_back(0.0);
		dragGuideLinesV.push_back(designW * 0.5);
		dragGuideLinesV.push_back(designW);
		dragGuideLinesH.push_back(0.0);
		dragGuideLinesH.push_back(designH * 0.5);
		dragGuideLinesH.push_back(designH);
		ensureComponentCache();
		for (json_t* c : viewComponents) {
			if (!c || !getBoolVal(c, "visible", true))
				continue;
			if (isJsonSelected(c))
				continue;
			double cx, cy, cw, ch;
			componentBounds(c, &cx, &cy, &cw, &ch);
			dragGuideLinesV.push_back(cx);
			dragGuideLinesV.push_back(cx + cw * 0.5);
			dragGuideLinesV.push_back(cx + cw);
			dragGuideLinesH.push_back(cy);
			dragGuideLinesH.push_back(cy + ch * 0.5);
			dragGuideLinesH.push_back(cy + ch);
		}
	}

	// Snap one moving resize edge/coordinate to the nearest alignment guide.
	bool snapEdgeToGuide(double* value, bool vertical, double* guideLineOut) {
		double scale = std::max(0.05, ds * viewScale);
		double threshold = 6.0 / scale;
		const std::vector<double>& lines = vertical ? dragGuideLinesV : dragGuideLinesH;
		double bestAbs = threshold + 1.0, bestDelta = 0.0, bestLine = 0.0;
		for (double line : lines) {
			double d = line - *value;
			if (std::fabs(d) <= threshold && std::fabs(d) < bestAbs) {
				bestAbs = std::fabs(d);
				bestDelta = d;
				bestLine = line;
			}
		}
		if (bestAbs <= threshold) {
			*value += bestDelta;
			if (guideLineOut)
				*guideLineOut = bestLine;
			return true;
		}
		return false;
	}

	// Snapshot the unlocked selection geometry for group move/resize transforms.
	void snapshotSelectionForResize() {
		dragItems.clear();
		double sbx = 0.0, sby = 0.0, sbw = 0.0, sbh = 0.0;
		if (!selectionBounds(&sbx, &sby, &sbw, &sbh))
			return;
		dragSelX = sbx;
		dragSelY = sby;
		dragSelW = sbw;
		dragSelH = sbh;
		dragItems.reserve(selectedComps.size());
		for (const std::string& name : selectedComps) {
			json_t* c = componentByName(name);
			if (!c || getBoolVal(c, "locked", false))
				continue;
			DragItem it;
			it.comp = c;
			it.name = name;
			it.kind = getStr(c, "kind");
			it.origX = getNum(c, "x", 0.0);
			it.origY = getNum(c, "y", 0.0);
			it.origW = getNum(c, "w", 0.0);
			it.origH = getNum(c, "h", 0.0);
			it.origFontSize = getNum(c, "fontSize", 11.0);
			componentBounds(c, &it.bx, &it.by, &it.bw, &it.bh);
			dragItems.push_back(std::move(it));
		}
	}

	// Scale the snapshotted selection into the destination union rect
	// (top-left destX/destY, scale factors sx/sy relative to the snapshot).
	void computeTransformGeometry(double destX, double destY, double sx, double sy, std::vector<GeometryValue>& out) {
		auto r3 = [](double v) { return std::round(v * 1000.0) / 1000.0; };
		out.clear();
		out.reserve(dragItems.size());
		for (const DragItem& it : dragItems) {
			GeometryValue g;
			g.item = &it;
			if (it.kind == "label") {
				g.x = r3(destX + (it.bx - dragSelX) * sx);
				g.y = r3(destY + (it.by - dragSelY) * sy);
				double fs = it.origFontSize * std::sqrt(std::max(0.0001, sx * sy));
				g.fontSize = r3(std::max(4.0, std::min(128.0, fs)));
				g.hasFont = true;
			}
			else if (it.kind == "knob" || it.kind == "led") {
				double minSide = it.kind == "knob" ? 6.0 : 4.0;
				double maxSide = it.kind == "knob" ? 400.0 : 200.0;
				double cx = it.bx + it.bw * 0.5;
				double cy = it.by + it.bh * 0.5;
				double ncx = destX + (cx - dragSelX) * sx;
				double ncy = destY + (cy - dragSelY) * sy;
				double side = it.bw * std::min(sx, sy);
				side = std::max(minSide, std::min(maxSide, side));
				g.x = r3(ncx - side * 0.5);
				g.y = r3(ncy - side * 0.5);
				g.w = r3(side);
				g.h = r3(side);
				g.hasSize = true;
			}
			else {
				g.x = r3(destX + (it.origX - dragSelX) * sx);
				g.y = r3(destY + (it.origY - dragSelY) * sy);
				g.w = r3(std::max(1.0, std::min(4096.0, it.origW * sx)));
				g.h = r3(std::max(1.0, std::min(4096.0, it.origH * sy)));
				g.hasSize = true;
			}
			out.push_back(g);
		}
	}

	bool applyGeometryToComponentJson(json_t* c, const GeometryValue& g) {
		if (!c)
			return false;
		bool changed = false;
		if (g.hasFont) {
			if (getNum(c, "x", 0.0) != g.x || getNum(c, "y", 0.0) != g.y ||
			    getNum(c, "fontSize", 11.0) != g.fontSize) {
				json_object_set_new(c, "x", json_real(g.x));
				json_object_set_new(c, "y", json_real(g.y));
				json_object_set_new(c, "fontSize", json_real(g.fontSize));
				changed = true;
			}
		}
		else if (g.hasSize) {
			if (getNum(c, "x", 0.0) != g.x || getNum(c, "y", 0.0) != g.y ||
			    getNum(c, "w", 0.0) != g.w || getNum(c, "h", 0.0) != g.h) {
				json_object_set_new(c, "x", json_real(g.x));
				json_object_set_new(c, "y", json_real(g.y));
				json_object_set_new(c, "w", json_real(g.w));
				json_object_set_new(c, "h", json_real(g.h));
				changed = true;
			}
		}
		return changed;
	}

	bool applyGeometryToComponent(const GeometryValue& g) {
		json_t* c = g.item ? g.item->comp : NULL;
		return applyGeometryToComponentJson(c, g);
	}

	// Apply an exact target width/height to the multi-selection bounds (inspector W/H).
	bool resizeSelectionTo(double targetW, double targetH) {
		normalizeSelection();
		snapshotSelectionForResize();
		if (dragItems.empty() || dragSelW <= 0.0 || dragSelH <= 0.0)
			return false;
		targetW = std::max(1.0, std::min(100000.0, targetW));
		targetH = std::max(1.0, std::min(100000.0, targetH));
		if (std::fabs(targetW - dragSelW) < 1e-6 && std::fabs(targetH - dragSelH) < 1e-6)
			return false;
		double sx = targetW / dragSelW;
		double sy = targetH / dragSelH;
		std::vector<GeometryValue> geoms;
		computeTransformGeometry(dragSelX, dragSelY, sx, sy, geoms);
		std::vector<std::pair<std::string, json_t*>> ops;
		for (const GeometryValue& g : geoms) {
			if (!g.item)
				continue;
			json_t* a = json_object();
			json_object_set_new(a, "name", json_string(g.item->name.c_str()));
			json_object_set_new(a, "x", json_real(g.x));
			json_object_set_new(a, "y", json_real(g.y));
			if (g.hasFont)
				json_object_set_new(a, "fontSize", json_real(g.fontSize));
			else if (g.hasSize) {
				json_object_set_new(a, "w", json_real(g.w));
				json_object_set_new(a, "h", json_real(g.h));
			}
			ops.push_back({"updateComponent", a});
		}
		if (ops.empty())
			return false;
		bool ok = runBatch(ops);
		pendingRebuild = true;
		return ok;
	}

	struct CompPos {
		std::string name;
		double x = 0.0, y = 0.0;
	};

	bool applyComponentPositions(std::vector<CompPos> positions, bool structural = true) {
		if (positions.empty())
			return false;
		std::vector<std::pair<std::string, json_t*>> ops;
		for (const CompPos& p : positions) {
			json_t* a = json_object();
			json_object_set_new(a, "name", json_string(p.name.c_str()));
			json_object_set_new(a, "x", json_real(std::round(p.x * 1000.0) / 1000.0));
			json_object_set_new(a, "y", json_real(std::round(p.y * 1000.0) / 1000.0));
			ops.push_back({"updateComponent", a});
		}
		bool ok = runBatch(ops);
		if (structural)
			pendingRebuild = true;
		return ok;
	}

	// Align selected components: 0 left, 1 hcenter, 2 right, 3 top, 4 vcenter, 5 bottom.
	// Single selection aligns relative to the page/artboard; multi aligns to the selection bounds.
	bool alignSelection(int mode) {
		normalizeSelection();
		if (selectedComps.empty())
			return false;
		double sx, sy, sw, sh;
		if (!selectionBounds(&sx, &sy, &sw, &sh))
			return false;
		double refX = sx, refY = sy, refW = sw, refH = sh;
		if (selectedComps.size() == 1) {
			refX = 0.0;
			refY = 0.0;
			refW = designW;
			refH = designH;
		}
		std::vector<CompPos> positions;
		for (const std::string& name : selectedComps) {
			json_t* c = componentByName(name);
			if (!c || getBoolVal(c, "locked", false))
				continue;
			double cx, cy, cw, ch, ox, oy;
			componentBounds(c, &cx, &cy, &cw, &ch);
			componentBoundsOffsets(c, &ox, &oy);
			double nbx = cx, nby = cy;
			switch (mode) {
				case 0: nbx = refX; break;
				case 1: nbx = refX + (refW - cw) * 0.5; break;
				case 2: nbx = refX + refW - cw; break;
				case 3: nby = refY; break;
				case 4: nby = refY + (refH - ch) * 0.5; break;
				case 5: nby = refY + refH - ch; break;
			}
			CompPos cp;
			cp.name = name;
			cp.x = nbx - ox;
			cp.y = nby - oy;
			positions.push_back(cp);
		}
		if (positions.empty())
			return false;
		return applyComponentPositions(positions);
	}

	// Distribute selected components with equal gaps (requires >= 3 items).
	bool distributeSelection(bool horizontal) {
		normalizeSelection();
		if (selectedComps.size() < 3)
			return false;
		struct Item {
			std::string name;
			double bx, by, bw, bh, ox, oy;
		};
		std::vector<Item> items;
		for (const std::string& name : selectedComps) {
			json_t* c = componentByName(name);
			if (!c || getBoolVal(c, "locked", false))
				continue;
			Item it;
			it.name = name;
			componentBounds(c, &it.bx, &it.by, &it.bw, &it.bh);
			componentBoundsOffsets(c, &it.ox, &it.oy);
			items.push_back(it);
		}
		if (items.size() < 3)
			return false;
		std::stable_sort(items.begin(), items.end(), [horizontal](const Item& a, const Item& b) {
			if (horizontal) {
				if (a.bx != b.bx) return a.bx < b.bx;
				return a.by < b.by;
			}
			if (a.by != b.by) return a.by < b.by;
			return a.bx < b.bx;
		});
		double totalSize = 0.0;
		for (const Item& it : items)
			totalSize += horizontal ? it.bw : it.bh;
		double startEdge = horizontal ? items.front().bx : items.front().by;
		double endEdge = horizontal ? (items.back().bx + items.back().bw) : (items.back().by + items.back().bh);
		double gap = (endEdge - startEdge - totalSize) / (double) (items.size() - 1);
		double cursor = startEdge;
		std::vector<CompPos> positions;
		for (const Item& it : items) {
			CompPos cp;
			cp.name = it.name;
			double nbx = it.bx, nby = it.by;
			if (horizontal) {
				nbx = cursor;
				cursor += it.bw + gap;
			}
			else {
				nby = cursor;
				cursor += it.bh + gap;
			}
			cp.x = nbx - it.ox;
			cp.y = nby - it.oy;
			positions.push_back(cp);
		}
		return applyComponentPositions(positions);
	}

	// Z-order: 0 bring to front, 1 bring forward, 2 send backward, 3 send to back.
	bool arrangeSelection(int mode) {
		normalizeSelection();
		json_t* comps = currentComponents();
		if (!comps || !json_is_array(comps) || selectedComps.empty())
			return false;
		std::vector<std::string> names;
		std::vector<bool> sel;
		size_t i;
		json_t* c;
		json_array_foreach(comps, i, c) {
			std::string nm = getStr(c, "name");
			names.push_back(nm);
			sel.push_back(isSelected(nm) && !getBoolVal(c, "locked", false));
		}
		int n = (int) names.size();
		std::vector<std::string> desired = names;
		if (mode == 0) {
			desired.clear();
			for (int k = 0; k < n; k++)
				if (!sel[k]) desired.push_back(names[k]);
			for (int k = 0; k < n; k++)
				if (sel[k]) desired.push_back(names[k]);
		}
		else if (mode == 3) {
			desired.clear();
			for (int k = 0; k < n; k++)
				if (sel[k]) desired.push_back(names[k]);
			for (int k = 0; k < n; k++)
				if (!sel[k]) desired.push_back(names[k]);
		}
		else if (mode == 1) {
			std::vector<bool> moved = sel;
			for (int k = n - 2; k >= 0; k--) {
				if (!moved[k])
					continue;
				if (k + 1 < n && !moved[k + 1]) {
					std::swap(desired[k], desired[k + 1]);
					moved[k] = false;
					moved[k + 1] = true;
				}
			}
		}
		else if (mode == 2) {
			std::vector<bool> moved = sel;
			for (int k = 1; k < n; k++) {
				if (!moved[k])
					continue;
				if (k - 1 >= 0 && !moved[k - 1]) {
					std::swap(desired[k], desired[k - 1]);
					moved[k] = false;
					moved[k - 1] = true;
				}
			}
		}
		if (desired == names)
			return false;
		std::vector<std::pair<std::string, json_t*>> ops;
		std::vector<std::string> sim = names;
		std::string viewName = currentViewName();
		for (int pos = 0; pos < n; pos++) {
			int cur = -1;
			for (int k = 0; k < (int) sim.size(); k++) {
				if (sim[k] == desired[pos]) {
					cur = k;
					break;
				}
			}
			if (cur < 0 || cur == pos)
				continue;
			json_t* a = json_object();
			json_object_set_new(a, "name", json_string(desired[pos].c_str()));
			json_object_set_new(a, "view", json_string(viewName.c_str()));
			json_object_set_new(a, "index", json_integer(pos));
			ops.push_back({"moveLayer", a});
			sim.erase(sim.begin() + cur);
			sim.insert(sim.begin() + pos, desired[pos]);
		}
		if (ops.empty())
			return false;
		return runBatch(ops);
	}

	bool deleteSelection() {
		normalizeSelection();
		if (selectedComps.empty())
			return false;
		std::vector<std::pair<std::string, json_t*>> ops;
		for (const std::string& name : selectedComps) {
			json_t* c = componentByName(name);
			if (!c || getBoolVal(c, "locked", false))
				continue;
			json_t* a = json_object();
			json_object_set_new(a, "name", json_string(name.c_str()));
			ops.push_back({"removeComponent", a});
		}
		if (ops.empty())
			return false;
		bool ok = runBatch(ops);
		if (ok)
			clearSelection();
		pendingRebuild = true;
		return ok;
	}

	// Nudge all selected components by (dx, dy).
	bool nudgeSelection(double dx, double dy) {
		normalizeSelection();
		std::vector<CompPos> positions;
		for (const std::string& name : selectedComps) {
			json_t* c = componentByName(name);
			if (!c || getBoolVal(c, "locked", false))
				continue;
			CompPos cp;
			cp.name = name;
			cp.x = getNum(c, "x", 0.0) + dx;
			cp.y = getNum(c, "y", 0.0) + dy;
			positions.push_back(cp);
		}
		if (positions.empty())
			return false;
		return applyComponentPositions(positions);
	}

	// Translate the whole selection so its bounds move to (newX, newY).
	void moveSelectionTo(double newX, double newY) {
		normalizeSelection();
		double sx, sy, sw, sh;
		if (!selectionBounds(&sx, &sy, &sw, &sh))
			return;
		double dx = newX - sx, dy = newY - sy;
		if (dx == 0.0 && dy == 0.0)
			return;
		nudgeSelection(dx, dy);
	}

	// Smart guides: snap the moved selection bounds to edges/centres of other components
	// or the artboard when within ~6 screen pixels. Returns adjustment to the drag delta.
	void computeSmartGuides(double dx, double dy, double* adjX, double* adjY, bool* vGuide, double* guideXOut,
	                        bool* hGuide, double* guideYOut) {
		*adjX = 0.0;
		*adjY = 0.0;
		*vGuide = false;
		*hGuide = false;
		*guideXOut = 0.0;
		*guideYOut = 0.0;
		double sw = dragSelW, sh = dragSelH;
		if (sw <= 0.0 && sh <= 0.0)
			return;
		double scale = std::max(0.05, ds * viewScale);
		double threshold = 6.0 / scale;
		double mx = dragSelX + dx, my = dragSelY + dy;
		const std::vector<double>& vLines = dragGuideLinesV;
		const std::vector<double>& hLines = dragGuideLinesH;
		double selV[3] = {mx, mx + sw * 0.5, mx + sw};
		double selH[3] = {my, my + sh * 0.5, my + sh};
		double bestAbsX = threshold + 1.0, bestDx = 0.0, bestLineX = 0.0;
		for (double line : vLines) {
			for (int k = 0; k < 3; k++) {
				double d = line - selV[k];
				if (std::fabs(d) <= threshold && std::fabs(d) < bestAbsX) {
					bestAbsX = std::fabs(d);
					bestDx = d;
					bestLineX = line;
				}
			}
		}
		if (bestAbsX <= threshold) {
			*adjX = bestDx;
			*vGuide = true;
			*guideXOut = bestLineX;
		}
		double bestAbsY = threshold + 1.0, bestDy = 0.0, bestLineY = 0.0;
		for (double line : hLines) {
			for (int k = 0; k < 3; k++) {
				double d = line - selH[k];
				if (std::fabs(d) <= threshold && std::fabs(d) < bestAbsY) {
					bestAbsY = std::fabs(d);
					bestDy = d;
					bestLineY = line;
				}
			}
		}
		if (bestAbsY <= threshold) {
			*adjY = bestDy;
			*hGuide = true;
			*guideYOut = bestLineY;
		}
	}

	json_t* findDesignAssetById(const std::string& id) {
		if (!design || id.empty())
			return NULL;
		json_t* assets = json_object_get(design, "assets");
		if (!assets || !json_is_array(assets))
			return NULL;
		size_t i;
		json_t* a;
		json_array_foreach(assets, i, a) {
			if (json_is_object(a) && getStr(a, "id") == id)
				return a;
		}
		return NULL;
	}

	bool designHasViewNamed(const std::string& name) const {
		if (!design || name.empty())
			return false;
		json_t* views = json_object_get(design, "views");
		if (!views || !json_is_array(views))
			return false;
		size_t i;
		json_t* v;
		json_array_foreach(views, i, v) {
			if (json_is_object(v) && getStr(v, "name") == name)
				return true;
		}
		return false;
	}

	bool designHasMacroNamed(const std::string& name) const {
		if (!design || name.empty())
			return false;
		json_t* macros = json_object_get(design, "macros");
		if (!macros || !json_is_array(macros))
			return false;
		size_t i;
		json_t* m;
		json_array_foreach(macros, i, m) {
			if (json_is_object(m) && getStr(m, "name") == name)
				return true;
		}
		return false;
	}

	int editableSelectionCount() {
		int count = 0;
		for (const std::string& n : selectedComps) {
			json_t* c = componentByName(n);
			if (c && !getBoolVal(c, "locked", false))
				count++;
		}
		return count;
	}

	// Deep-copy selected components (in z-order) and the assets they reference.
	bool buildSelectionSnapshot(json_t** compsOut, json_t** assetsOut, json_t** audioOut = NULL) {
		*compsOut = NULL;
		*assetsOut = NULL;
		if (audioOut)
			*audioOut = NULL;
		normalizeSelection();
		if (selectedComps.empty())
			return false;
		ensureComponentCache();
		json_t* arr = json_array();
		std::vector<std::string> assetIds;
		std::set<std::string> seenAssets;
		std::vector<std::string> audioNames;
		std::set<std::string> seenAudio;
		for (json_t* c : viewComponents) {
			if (!json_is_object(c) || !isJsonSelected(c))
				continue;
			json_array_append_new(arr, json_deep_copy(c));
			size_t alen = 0;
			const char* aidPtr = jsonStrPtr(c, "asset", &alen);
			if (aidPtr && alen > 0) {
				std::string aid(aidPtr, alen);
				if (seenAssets.insert(aid).second)
					assetIds.push_back(aid);
			}
			size_t slen = 0;
			const char* srcPtr = jsonStrPtr(c, "source", &slen);
			if (srcPtr && slen > 0) {
				std::string sn(srcPtr, slen);
				if (seenAudio.insert(sn).second)
					audioNames.push_back(sn);
			}
		}
		if (json_array_size(arr) == 0) {
			json_decref(arr);
			return false;
		}
		json_t* assets = json_array();
		for (const std::string& id : assetIds) {
			json_t* a = findDesignAssetById(id);
			if (a)
				json_array_append(assets, a); // shares immutable asset data, no base64 copy
		}
		json_t* audio = json_array();
		json_t* audioSources = json_object_get(design, "audioSources");
		if (audioSources && json_is_array(audioSources)) {
			size_t ai;
			json_t* sJ;
			json_array_foreach(audioSources, ai, sJ) {
				if (!json_is_object(sJ))
					continue;
				size_t nlen = 0;
				const char* n = jsonStrPtr(sJ, "name", &nlen);
				if (!n)
					continue;
				if (seenAudio.count(std::string(n, nlen)))
					json_array_append(audio, sJ);
			}
		}
		*compsOut = arr;
		*assetsOut = assets;
		if (audioOut)
			*audioOut = audio;
		else
			json_decref(audio);
		return true;
	}

	bool copySelection() {
		json_t* comps = NULL;
		json_t* assets = NULL;
		json_t* audio = NULL;
		if (!buildSelectionSnapshot(&comps, &assets, &audio))
			return false;
		Scene* scene = currentScene();
		if (!scene)
			return false;
		DesignerTables& tables = designerTables();
		std::string origin;
		{
			std::lock_guard<std::mutex> lock(tables.mutex);
			origin = ensureClipboardLocked(tables, scene).origin;
		}
		json_t* root = json_object();
		json_object_set_new(root, "format", json_string(kDesignClipboardFormat));
		json_object_set_new(root, "version", json_integer(1));
		json_object_set_new(root, "sourceView", json_string(currentViewName().c_str()));
		if (!origin.empty())
			json_object_set_new(root, "origin", json_string(origin.c_str()));
		json_object_set_new(root, "components", comps);
		json_object_set_new(root, "assets", assets);
		json_object_set_new(root, "audioSources", audio);
		char* dumped = json_dumps(root, JSON_COMPACT);
		std::string clipboard = dumped ? dumped : "";
		if (dumped)
			std::free(dumped);
		json_decref(root);
		std::string viewName = currentViewName();
		{
			std::lock_guard<std::mutex> lock(tables.mutex);
			ClipboardState& state = ensureClipboardLocked(tables, scene);
			state.clipboard = clipboard;
			state.view = viewName;
			state.doc = (const void*) currentDoc();
			state.panel = !presentation;
			state.target = presentation ? 0 : (int) subpatchId;
			state.pasteSerial = 0;
			state.rejectedValid = false;
			state.persistedTried = true;
			state.persistPending = true;
			state.dirtyTime = system::getTime();
		}
		publishDesignClipboardToSystem(scene);
		return !clipboard.empty();
	}

	// Paste component snapshots into the current page with fresh unique names and remapped assets.
	bool pasteSnapshot(json_t* compsArr, json_t* clipAssets, json_t* clipAudio, double offsetX, double offsetY) {
		if (!design || !compsArr || !json_is_array(compsArr) || json_array_size(compsArr) == 0)
			return false;
		std::string viewName = currentViewName();
		if (viewName.empty())
			return false;
		std::vector<std::pair<std::string, json_t*>> ops;
		auto discardOps = [&]() {
			for (auto& op : ops) {
				if (op.second) {
					json_decref(op.second);
					op.second = NULL;
				}
			}
			ops.clear();
		};
		std::map<std::string, std::string> assetRemap;
		std::unordered_set<std::string> reservedAssets;
		auto makeAssetId = [&]() -> std::string {
			for (int i = 1; i < 10000; i++) {
				std::string candidate = "asset" + std::to_string(i);
				if (!findDesignAssetById(candidate) && !reservedAssets.count(candidate)) {
					reservedAssets.insert(candidate);
					return candidate;
				}
			}
			return "";
		};
		if (clipAssets && json_is_array(clipAssets)) {
			size_t ai;
			json_t* a;
			json_array_foreach(clipAssets, ai, a) {
				if (!json_is_object(a))
					continue;
				size_t idLen = 0;
				const char* idPtr = jsonStrPtr(a, "id", &idLen);
				json_t* dataJ = json_object_get(a, "data");
				if (!idPtr || idLen == 0 || !dataJ || !json_is_string(dataJ) || json_string_length(dataJ) == 0)
					continue;
				std::string id(idPtr, idLen);
				std::string newId = id;
				json_t* existing = findDesignAssetById(id);
				if (existing) {
					json_t* exData = json_object_get(existing, "data");
					if (exData && json_is_string(exData) &&
					    json_string_length(exData) == json_string_length(dataJ) &&
					    std::memcmp(json_string_value(exData), json_string_value(dataJ), json_string_length(dataJ)) == 0) {
						assetRemap[id] = id;
						continue;
					}
					newId = makeAssetId();
					if (newId.empty())
						continue;
				}
				else {
					if (reservedAssets.count(id))
						newId = makeAssetId();
					else
						reservedAssets.insert(id);
				}
				json_t* aa = json_object();
				json_object_set_new(aa, "id", json_string(newId.c_str()));
				size_t nameLen = 0, formatLen = 0;
				const char* namePtr = jsonStrPtr(a, "name", &nameLen);
				const char* formatPtr = jsonStrPtr(a, "format", &formatLen);
				json_object_set_new(aa, "name", json_stringn(namePtr && nameLen ? namePtr : newId.c_str(), namePtr && nameLen ? nameLen : newId.size()));
				json_object_set_new(aa, "format", json_stringn(formatPtr && formatLen ? formatPtr : "png", formatPtr && formatLen ? formatLen : 3));
				json_object_set_new(aa, "width", json_real(getNum(a, "width", 1.0)));
				json_object_set_new(aa, "height", json_real(getNum(a, "height", 1.0)));
				json_object_set_new(aa, "data", json_incref(dataJ));
				ops.push_back({"addAsset", aa});
				assetRemap[id] = newId;
			}
		}
		// Names already used across all views + monotonic per-base paste suffixes.
		std::unordered_set<std::string> usedNames;
		json_t* allViews = json_object_get(design, "views");
		if (allViews && json_is_array(allViews)) {
			size_t vi, ci2;
			json_t* vJ;
			json_t* c2;
			json_array_foreach(allViews, vi, vJ) {
				json_t* comps = json_is_object(vJ) ? json_object_get(vJ, "components") : NULL;
				if (!comps || !json_is_array(comps))
					continue;
				json_array_foreach(comps, ci2, c2) {
					size_t nlen = 0;
					const char* n = jsonStrPtr(c2, "name", &nlen);
					if (n)
						usedNames.insert(std::string(n, nlen));
				}
			}
		}
		std::vector<std::string> newNames;
		auto uniqueForPaste = [&](const std::string& raw, const std::string& fallback) -> std::string {
			std::string base = sanitizeName(raw.empty() ? fallback : raw, fallback.empty() ? "comp" : fallback);
			if (base.empty())
				base = "comp";
			int& next = pasteNameCounters[base];
			if (next < 1)
				next = 1;
			for (int i = next; i < 10000; i++) {
				std::string cand = base + std::to_string(i);
				if (cand.size() > 64)
					cand.resize(64);
				if (!usedNames.count(cand)) {
					usedNames.insert(cand);
					next = i + 1;
					return cand;
				}
			}
			return base;
		};
		// Audio sources available in target and clipboard.
		std::unordered_map<std::string, json_t*> targetAudio;
		json_t* targetAudioJ = json_object_get(design, "audioSources");
		if (targetAudioJ && json_is_array(targetAudioJ)) {
			size_t ai;
			json_t* sJ;
			json_array_foreach(targetAudioJ, ai, sJ) {
				if (!json_is_object(sJ))
					continue;
				size_t nlen = 0;
				const char* n = jsonStrPtr(sJ, "name", &nlen);
				if (n)
					targetAudio[std::string(n, nlen)] = sJ;
			}
		}
		std::unordered_map<std::string, json_t*> clipAudioByName;
		if (clipAudio && json_is_array(clipAudio)) {
			size_t ai;
			json_t* sJ;
			json_array_foreach(clipAudio, ai, sJ) {
				if (!json_is_object(sJ))
					continue;
				size_t nlen = 0;
				const char* n = jsonStrPtr(sJ, "name", &nlen);
				if (n)
					clipAudioByName[std::string(n, nlen)] = sJ;
			}
		}
		std::unordered_set<std::string> addedAudioNames;
		auto setStrFrom = [](json_t* obj, const char* key, json_t* src) {
			json_t* v = src ? json_object_get(src, key) : NULL;
			if (v && json_is_string(v))
				json_object_set_new(obj, key, json_incref(v));
		};
		size_t ci;
		json_t* cJ;
		json_array_foreach(compsArr, ci, cJ) {
			if (!json_is_object(cJ))
				continue;
			std::string kind = getStr(cJ, "kind", "knob");
			bool knownKind = false;
			for (size_t k = 0; k < sizeof(kKinds) / sizeof(kKinds[0]); k++)
				if (kind == kKinds[k])
					knownKind = true;
			if (!knownKind)
				continue;
			std::string newName = uniqueForPaste(getStr(cJ, "name"), kind);
			std::string assetIn;
			if (kind == "image" || kind == "filmstrip") {
				std::string rawAsset = getStr(cJ, "asset");
				auto it = assetRemap.find(rawAsset);
				if (it == assetRemap.end() || it->second.empty())
					continue; // asset unavailable in clipboard/target
				assetIn = it->second;
			}
			json_t* args = json_object();
			json_object_set_new(args, "kind", json_string(kind.c_str()));
			json_object_set_new(args, "name", json_string(newName.c_str()));
			json_object_set_new(args, "view", json_string(viewName.c_str()));
			setStrFrom(args, "label", cJ);
			if (!json_object_get(args, "label"))
				json_object_set_new(args, "label", json_string(""));
			json_object_set_new(args, "x", json_real(getNum(cJ, "x", 0.0) + offsetX));
			json_object_set_new(args, "y", json_real(getNum(cJ, "y", 0.0) + offsetY));
			const char* nums[] = {"w", "h", "fontSize", "value", "opacity", "smoothing", "tilt", "calDb", "waveformSpeed"};
			for (const char* key : nums) {
				json_t* v = json_object_get(cJ, key);
				if (v && json_is_number(v))
					json_object_set_new(args, key, json_real(json_number_value(v)));
			}
			const char* bools[] = {"horizontal", "visible", "enabled", "locked", "invert", "peakHistory", "waveformLoop"};
			for (const char* key : bools) {
				json_t* v = json_object_get(cJ, key);
				if (v && json_is_boolean(v))
					json_object_set_new(args, key, json_boolean(json_is_true(v)));
			}
			const char* strs[] = {"color", "background", "behavior", "fit", "source", "scale", "displayMode", "trigger", "colorMode", "orientation", "overlay"};
			for (const char* key : strs) {
				json_t* v = json_object_get(cJ, key);
				if (v && json_is_string(v))
					json_object_set_new(args, key, json_incref(v));
			}
			const char* ints[] = {"frames", "columns", "rows", "fftSize", "cycles", "historyColumns"};
			for (const char* key : ints) {
				json_t* v = json_object_get(cJ, key);
				if (v && json_is_integer(v))
					json_object_set_new(args, key, json_integer(json_integer_value(v)));
				else if (v && json_is_number(v))
					json_object_set_new(args, key, json_integer((json_int_t) std::lround(json_number_value(v))));
			}
			if (isAudioKindStr(kind)) {
				// Preserve the referenced audio tap when pasting into a design that does not declare it yet.
				json_t* srcName = json_object_get(args, "source");
				std::string sn = srcName && json_is_string(srcName) ? std::string(json_string_value(srcName), json_string_length(srcName)) : "";
				json_t* foundSrc = NULL;
				if (!sn.empty()) {
					auto tit = targetAudio.find(sn);
					if (tit != targetAudio.end()) {
						foundSrc = tit->second;
					}
					else if (!addedAudioNames.count(sn)) {
						auto cit = clipAudioByName.find(sn);
						if (cit != clipAudioByName.end()) {
							json_t* cs = cit->second;
							json_t* addSrc = json_object();
							json_object_set_new(addSrc, "name", json_string(sn.c_str()));
							setStrFrom(addSrc, "label", cs);
							if (!json_object_get(addSrc, "label"))
								json_object_set_new(addSrc, "label", json_string(""));
							json_object_set_new(addSrc, "moduleId", json_integer((json_int_t) getNum(cs, "moduleId", 0.0)));
							json_object_set_new(addSrc, "portId", json_integer((json_int_t) getNum(cs, "portId", 0.0)));
							setStrFrom(addSrc, "portName", cs);
							if (!json_object_get(addSrc, "portName"))
								json_object_set_new(addSrc, "portName", json_string(""));
							size_t cmlen = 0;
							const char* cmPtr = jsonStrPtr(cs, "channelMode", &cmlen);
							json_object_set_new(addSrc, "channelMode", json_stringn(cmPtr && cmlen ? cmPtr : "mono", cmPtr && cmlen ? cmlen : 4));
							ops.push_back({"addAudioSource", addSrc});
							addedAudioNames.insert(sn);
							foundSrc = cs;
						}
					}
					else {
						auto tit2 = targetAudio.find(sn);
						if (tit2 != targetAudio.end())
							foundSrc = tit2->second;
					}
				}
				if (foundSrc) {
					json_object_set_new(args, "moduleId", json_integer((json_int_t) getNum(foundSrc, "moduleId", 0.0)));
					json_object_set_new(args, "portId", json_integer((json_int_t) getNum(foundSrc, "portId", 0.0)));
					json_object_set_new(args, "channelMode", json_string(getStr(foundSrc, "channelMode", "mono").c_str()));
				}
			}
			if (!assetIn.empty())
				json_object_set_new(args, "asset", json_string(assetIn.c_str()));
			std::string macroName = getStr(cJ, "macro");
			if (!macroName.empty() && designHasMacroNamed(macroName))
				json_object_set_new(args, "macro", json_string(macroName.c_str()));
			std::string viewTarget = getStr(cJ, "viewTarget");
			if (!viewTarget.empty() && designHasViewNamed(viewTarget))
				json_object_set_new(args, "viewTarget", json_string(viewTarget.c_str()));
			ops.push_back({"addComponent", args});
			json_t* bindings = json_object_get(cJ, "bindings");
			if (bindings && json_is_array(bindings)) {
				size_t bi;
				json_t* b;
				json_array_foreach(bindings, bi, b) {
					if (!json_is_object(b))
						continue;
					json_t* ba = json_object();
					json_object_set_new(ba, "target", json_string("component"));
					json_object_set_new(ba, "name", json_string(newName.c_str()));
					setStrFrom(ba, "module", b);
					if (!json_object_get(ba, "module"))
						json_object_set_new(ba, "module", json_string(""));
					json_object_set_new(ba, "moduleId", json_integer((json_int_t) std::llround(getNum(b, "moduleId", 0.0))));
					setStrFrom(ba, "param", b);
					if (!json_object_get(ba, "param"))
						json_object_set_new(ba, "param", json_string(""));
					json_object_set_new(ba, "min", json_real(getNum(b, "min", 0.0)));
					json_object_set_new(ba, "max", json_real(getNum(b, "max", 1.0)));
					ops.push_back({"addBinding", ba});
				}
			}
			newNames.push_back(newName);
		}
		if (newNames.empty()) {
			discardOps();
			lastError = tr("Designer.error.nothingToPaste");
			pendingRebuild = true;
			return false;
		}
		bool ok = runBatch(ops);
		if (ok) {
			clearSelection();
			for (const std::string& n : newNames)
				selectAdd(n);
			inspectorTab = 0;
			inspectorScroll = 0.f;
			pendingRebuild = true;
		}
		return ok;
	}

	bool pasteClipboard(bool inPlace) {
		Scene* scene = currentScene();
		if (!scene)
			return false;
		loadPersistedDesignClipboard(scene);
		syncDesignClipboardWithSystem(scene);
		ClipboardSnapshot snap = snapshotClipboard(scene);
		if (!design || snap.clipboard.empty()) {
			if (design) {
				lastError = tr("Designer.error.clipboardEmpty");
				pendingRebuild = true;
			}
			return false;
		}
		json_t* root = parseDesignClipboardRoot(snap.clipboard);
		if (!root) {
			lastError = tr("Designer.error.clipboardEmpty");
			pendingRebuild = true;
			return false;
		}
		json_t* comps = json_object_get(root, "components");
		json_t* assets = json_object_get(root, "assets");
		json_t* audio = json_object_get(root, "audioSources");
		double step = (double) std::max(2, settings::designerGridSize) * 2.0;
		bool sameTarget = (snap.doc == (const void*) currentDoc()) && snap.panel == !presentation &&
		                  snap.target == (presentation ? 0 : (int) subpatchId);
		int index = snap.pasteSerial;
		if (!inPlace && sameTarget && snap.view == currentViewName())
			index += 1;
		double offset = inPlace ? 0.0 : step * (double) index;
		bool ok = pasteSnapshot(comps, assets, audio, offset, offset);
		json_decref(root);
		if (ok && !inPlace) {
			DesignerTables& tables = designerTables();
			std::lock_guard<std::mutex> lock(tables.mutex);
			auto it = tables.clipboard.find(scene);
			if (it != tables.clipboard.end() && it->second.clipboard == snap.clipboard)
				it->second.pasteSerial++;
		}
		return ok;
	}

	bool cutSelection() {
		if (editableSelectionCount() == 0) {
			lastError = tr("Designer.error.selectionLocked");
			pendingRebuild = true;
			return false;
		}
		if (!copySelection())
			return false;
		deleteSelection();
		return true;
	}

	bool duplicateSelection() {
		json_t* comps = NULL;
		json_t* assets = NULL;
		json_t* audio = NULL;
		if (!buildSelectionSnapshot(&comps, &assets, &audio))
			return false;
		double step = (double) std::max(2, settings::designerGridSize) * 2.0;
		bool ok = pasteSnapshot(comps, assets, audio, step, step);
		json_decref(comps);
		json_decref(assets);
		json_decref(audio);
		return ok;
	}

	void selectAllComponents() {
		normalizeSelection();
		clearSelection();
		json_t* comps = currentComponents();
		if (comps && json_is_array(comps)) {
			size_t i;
			json_t* c;
			json_array_foreach(comps, i, c) {
				if (!json_is_object(c) || getBoolVal(c, "locked", false) || !getBoolVal(c, "visible", true))
					continue;
				selectAdd(getStr(c, "name"));
			}
		}
		inspectorTab = 0;
		inspectorScroll = 0.f;
		pendingRebuild = true;
	}

	void refocusDesigner() {
		if (APP && APP->event)
			APP->event->setSelectedWidget(this);
	}

	void openEditMenu() {
		if (!design)
			return;
		Scene* scene = currentScene();
		if (scene) {
			loadPersistedDesignClipboard(scene);
			syncDesignClipboardWithSystem(scene);
		}
		normalizeSelection();
		int editable = editableSelectionCount();
		bool noSel = selectedComps.empty();
		bool noClip = snapshotClipboard(scene).clipboard.empty();
		ui::Menu* menu = createMenu();
		auto run = [this](std::function<void()> fn) {
			return [this, fn]() {
				fn();
				refocusDesigner();
			};
		};
		menu->addChild(createMenuItem(tr("Designer.cut"), widget::getKeyCommandName(GLFW_KEY_X, RACK_MOD_CTRL), run([this]() { cutSelection(); }), editable == 0));
		menu->addChild(createMenuItem(tr("Designer.copy"), widget::getKeyCommandName(GLFW_KEY_C, RACK_MOD_CTRL), run([this]() { copySelection(); }), noSel));
		menu->addChild(createMenuItem(tr("Designer.paste"), widget::getKeyCommandName(GLFW_KEY_V, RACK_MOD_CTRL), run([this]() { pasteClipboard(false); }), noClip));
		menu->addChild(createMenuItem(tr("Designer.pasteInPlace"), widget::getKeyCommandName(GLFW_KEY_V, RACK_MOD_CTRL | GLFW_MOD_SHIFT), run([this]() { pasteClipboard(true); }), noClip));
		menu->addChild(createMenuItem(tr("Designer.duplicate"), widget::getKeyCommandName(GLFW_KEY_D, RACK_MOD_CTRL), run([this]() { duplicateSelection(); }), noSel));
		menu->addChild(createMenuItem(tr("Designer.deleteSelection"), widget::getKeyCommandName(GLFW_KEY_DELETE), run([this]() { deleteSelection(); }), editable == 0));
		menu->addChild(new ui::MenuSeparator);
		menu->addChild(createMenuItem(tr("Designer.selectAll"), widget::getKeyCommandName(GLFW_KEY_A, RACK_MOD_CTRL), run([this]() { selectAllComponents(); }), false));
	}

	void openContextMenu(math::Vec pos) {
		if (!design)
			return;
		normalizeSelection();
		int mods = (APP && APP->window) ? APP->window->getMods() : 0;
		bool multiMod = (mods & (GLFW_MOD_SHIFT | RACK_MOD_CTRL)) != 0;
		if (viewportRect.contains(pos) && !overviewMode) {
			math::Vec logical = localToLogical(pos);
			json_t* comp = componentAtLogical(logical.x, logical.y);
			if (comp) {
				std::string nm = getStr(comp, "name");
				if (multiMod) {
					if (!isSelected(nm))
						selectAdd(nm);
					else
						selectedComp = nm;
				}
				else if (!isSelected(nm)) {
					selectOnly(nm);
				}
				else {
					selectedComp = nm;
				}
				inspectorTab = 0;
				inspectorScroll = 0.f;
				pendingRebuild = true;
			}
			openEditMenu();
			return;
		}
		for (int i = (int) sourceRows.size() - 1; i >= 0; i--) {
			if (!sourceRows[i].rect.contains(pos))
				continue;
			const SourceRow row = sourceRows[i];
			if (row.kind == 2) {
				if (multiMod)
					selectToggle(row.layerName);
				else if (!isSelected(row.layerName))
					selectOnly(row.layerName);
				else
					selectedComp = row.layerName;
				inspectorTab = 0;
				inspectorScroll = 0.f;
				pendingRebuild = true;
			}
			break;
		}
		openEditMenu();
	}

	void openParamPicker(const std::string& target, const std::string& ownerName, int index, bool addNew) {
		std::shared_ptr<const std::vector<ModuleOption>> mods = getModuleOptions();
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(tr("Designer.pickParam")));
		if (mods->empty()) {
			menu->addChild(createMenuItem(tr("Designer.noModules"), "", []() {}, true));
			return;
		}
		for (size_t mi = 0; mi < mods->size(); mi++) {
			const ModuleOption& mo = (*mods)[mi];
			menu->addChild(createSubmenuItem(mo.fullName, "", [this, mods, mi, target, ownerName, index, addNew](ui::Menu* sub) {
				const ModuleOption& mopt = (*mods)[mi];
				if (mopt.params.empty()) {
					sub->addChild(createMenuItem(tr("Designer.noParams"), "", []() {}, true));
					return;
				}
				for (size_t pi = 0; pi < mopt.params.size(); pi++) {
					const ModuleOption::ParamOption& po = mopt.params[pi];
					sub->addChild(createMenuItem(po.label + "  [" + po.name + "]", po.display,
						[this, mods, mi, pi, target, ownerName, index, addNew]() {
							const ModuleOption& mo2 = (*mods)[mi];
							const ModuleOption::ParamOption& po2 = mo2.params[pi];
							json_t* args = json_object();
							json_object_set_new(args, "target", json_string(target.c_str()));
							json_object_set_new(args, "name", json_string(ownerName.c_str()));
							if (addNew) {
								json_object_set_new(args, "module", json_string(mo2.query.c_str()));
								json_object_set_new(args, "moduleId", json_integer(mo2.id));
								json_object_set_new(args, "param", json_string(po2.name.c_str()));
								json_object_set_new(args, "min", json_real(0.0));
								json_object_set_new(args, "max", json_real(1.0));
								runOp("addBinding", args);
							}
							else {
								json_object_set_new(args, "index", json_integer(index));
								json_object_set_new(args, "module", json_string(mo2.query.c_str()));
								json_object_set_new(args, "moduleId", json_integer(mo2.id));
								json_object_set_new(args, "param", json_string(po2.name.c_str()));
								runOp("updateBinding", args);
							}
							json_decref(args);
							pendingRebuild = true;
						}));
				}
			}));
		}
	}

	void openAudioSourcePicker(const std::string& compName) {
		json_t* comp = componentByName(compName);
		if (!comp || !design)
			return;
		std::string srcName = getStr(comp, "source");
		int64_t curMod = 0;
		int curPort = -1;
		json_t* audioSources = json_object_get(design, "audioSources");
		if (audioSources && json_is_array(audioSources)) {
			size_t i; json_t* a;
			json_array_foreach(audioSources, i, a) {
				if (json_is_object(a) && getStr(a, "name") == srcName) {
					curMod = (int64_t) getNum(a, "moduleId", 0.0);
					curPort = (int) getNum(a, "portId", 0.0);
					break;
				}
			}
		}
		std::string kind = getStr(comp, "kind");
		std::string channelMode = kind == "stereometer" ? "stereo" : "mono";
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(tr("Designer.audio.audioSource")));
		if (!APP || !APP->scene || !APP->scene->rack) {
			menu->addChild(createMenuItem(tr("Designer.audio.noModules"), "", []() {}, true));
			return;
		}
		bool any = false;
		for (ModuleWidget* mw : APP->scene->rack->getModules()) {
			if (!mw || !mw->module)
				continue;
			engine::Module* m = mw->module;
			std::string modName = m->model ? m->model->getFullName() : ("Module " + std::to_string((long long) m->id));
			menu->addChild(createSubmenuItem(modName, "", [this, compName, srcName, channelMode, m, modName, curMod, curPort](ui::Menu* sub) {
				for (int portId = 0; portId < (int) m->outputs.size(); portId++) {
					std::string portName = (portId < (int) m->outputInfos.size() && m->outputInfos[portId])
						? m->outputInfos[portId]->getName()
						: ("Output " + std::to_string(portId));
					bool selected = (curMod == m->id && curPort == portId);
					sub->addChild(createMenuItem((selected ? "✓ " : "   ") + portName, "", [this, srcName, m, portId, portName, modName, channelMode]() {
						json_t* args = json_object();
						json_object_set_new(args, "name", json_string(srcName.c_str()));
						json_object_set_new(args, "label", json_string((modName + " · " + portName).c_str()));
						json_object_set_new(args, "moduleId", json_integer(m->id));
						json_object_set_new(args, "portId", json_integer(portId));
						json_object_set_new(args, "portName", json_string(portName.c_str()));
						json_object_set_new(args, "channelMode", json_string(channelMode.c_str()));
						runOp("updateAudioSource", args);
						json_decref(args);
						pendingRebuild = true;
					}));
				}
				if (m->outputs.empty())
					sub->addChild(createMenuItem(tr("Designer.audio.noOutputs"), "", []() {}, true));
			}));
			any = true;
		}
		if (!any)
			menu->addChild(createMenuItem(tr("Designer.audio.noModulesPatch"), "", []() {}, true));
	}

	void openMacroPicker(const std::string& compName) {
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(tr("Designer.macro")));
		menu->addChild(createMenuItem(tr("Designer.none"), "", [this, compName]() {
			json_t* args = json_object();
			json_object_set_new(args, "name", json_string(compName.c_str()));
			json_object_set_new(args, "macro", json_string(""));
			runOp("updateComponent", args);
			json_decref(args);
			pendingRebuild = true;
		}));
		json_t* macros = design ? json_object_get(design, "macros") : NULL;
		json_t* selComp = selectedCompJson();
		std::string currentMacro = selComp ? getStr(selComp, "macro") : "";
		if (macros && json_is_array(macros)) {
			size_t i;
			json_t* m;
			json_array_foreach(macros, i, m) {
				if (!json_is_object(m))
					continue;
				std::string name = getStr(m, "name");
				if (name.empty())
					continue;
				bool selected = currentMacro == name;
				menu->addChild(createMenuItem((selected ? "✓ " : "   ") + name, "", [this, compName, name]() {
					json_t* args = json_object();
					json_object_set_new(args, "name", json_string(compName.c_str()));
					json_object_set_new(args, "macro", json_string(name.c_str()));
					runOp("updateComponent", args);
					json_decref(args);
					pendingRebuild = true;
				}));
			}
		}
		menu->addChild(new ui::MenuSeparator);
		menu->addChild(createMenuItem(tr("Designer.newMacro") + "…", "", [this, compName]() {
			std::string newName = uniqueMacroName();
			json_t* addArgs = json_object();
			json_object_set_new(addArgs, "name", json_string(newName.c_str()));
			json_object_set_new(addArgs, "value", json_real(0.5));
			json_t* updArgs = json_object();
			json_object_set_new(updArgs, "name", json_string(compName.c_str()));
			json_object_set_new(updArgs, "macro", json_string(newName.c_str()));
			runBatch({{"addMacro", addArgs}, {"updateComponent", updArgs}});
			pendingRebuild = true;
		}));
	}

	void openViewTargetPicker(const std::string& compName) {
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(tr("Designer.viewTarget")));
		menu->addChild(createMenuItem(tr("Designer.none"), "", [this, compName]() {
			json_t* args = json_object();
			json_object_set_new(args, "name", json_string(compName.c_str()));
			json_object_set_new(args, "viewTarget", json_string(""));
			runOp("updateComponent", args);
			json_decref(args);
			pendingRebuild = true;
		}));
		json_t* views = design ? json_object_get(design, "views") : NULL;
		json_t* selComp = selectedCompJson();
		std::string current = selComp ? getStr(selComp, "viewTarget") : "";
		if (views && json_is_array(views)) {
			size_t i;
			json_t* v;
			json_array_foreach(views, i, v) {
				if (!json_is_object(v))
					continue;
				std::string name = getStr(v, "name");
				if (name.empty())
					continue;
				bool selected = current == name;
				menu->addChild(createMenuItem((selected ? "✓ " : "   ") + name, "", [this, compName, name]() {
					json_t* args = json_object();
					json_object_set_new(args, "name", json_string(compName.c_str()));
					json_object_set_new(args, "viewTarget", json_string(name.c_str()));
					runOp("updateComponent", args);
					json_decref(args);
					pendingRebuild = true;
				}));
			}
		}
	}

	void openColorPicker(bool panelMeta, const std::string& key, const std::string& compName) {
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(tr("Designer.color")));
		struct Swatch { const char* key; const char* hex; };
		static const Swatch swatches[] = {
			{"Designer.color.accent", "#4f8cff"}, {"Designer.color.blue", "#3b82f6"}, {"Designer.color.cyan", "#22d3ee"}, {"Designer.color.green", "#22c55e"},
			{"Designer.color.yellow", "#eab308"}, {"Designer.color.orange", "#f97316"}, {"Designer.color.red", "#ef4444"}, {"Designer.color.pink", "#ec4899"},
			{"Designer.color.purple", "#a855f7"}, {"Designer.color.white", "#ffffff"}, {"Designer.color.gray", "#9ca3af"}, {"Designer.color.dark", "#1b1e26"},
			{"Designer.color.black", "#000000"},
		};
		menu->addChild(createMenuItem(tr("Designer.default"), "", [this, panelMeta, key, compName]() {
			json_t* args = json_object();
			if (panelMeta) {
				json_object_set_new(args, key.c_str(), json_string(""));
				runOp("update", args);
			}
			else {
				json_object_set_new(args, "name", json_string(compName.c_str()));
				json_object_set_new(args, key.c_str(), json_string(""));
				runOp("updateComponent", args);
			}
			json_decref(args);
			pendingRebuild = true;
		}));
		for (const Swatch& sw : swatches) {
			std::string label = tr(sw.key) + "  " + sw.hex;
			std::string hex = sw.hex;
			menu->addChild(createMenuItem(label, "", [this, panelMeta, key, compName, hex]() {
				json_t* args = json_object();
				if (panelMeta) {
					json_object_set_new(args, key.c_str(), json_string(hex.c_str()));
					runOp("update", args);
				}
				else {
					json_object_set_new(args, "name", json_string(compName.c_str()));
					json_object_set_new(args, key.c_str(), json_string(hex.c_str()));
					runOp("updateComponent", args);
				}
				json_decref(args);
				pendingRebuild = true;
			}));
		}
	}

	void openMultiColorPicker(const std::string& key, const std::vector<std::string>& compNames) {
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(tr("Designer.color")));
		struct Swatch { const char* key; const char* hex; };
		static const Swatch swatches[] = {
			{"Designer.color.accent", "#4f8cff"}, {"Designer.color.blue", "#3b82f6"}, {"Designer.color.cyan", "#22d3ee"}, {"Designer.color.green", "#22c55e"},
			{"Designer.color.yellow", "#eab308"}, {"Designer.color.orange", "#f97316"}, {"Designer.color.red", "#ef4444"}, {"Designer.color.pink", "#ec4899"},
			{"Designer.color.purple", "#a855f7"}, {"Designer.color.white", "#ffffff"}, {"Designer.color.gray", "#9ca3af"}, {"Designer.color.dark", "#1b1e26"},
			{"Designer.color.black", "#000000"},
		};
		auto applyColor = [this, key, compNames](const std::string& hex) {
			std::vector<std::pair<std::string, json_t*>> ops;
			for (const std::string& n : compNames) {
				if (!componentByName(n))
					continue;
				json_t* a = json_object();
				json_object_set_new(a, "name", json_string(n.c_str()));
				json_object_set_new(a, key.c_str(), json_string(hex.c_str()));
				ops.push_back({"updateComponent", a});
			}
			if (!ops.empty()) {
				runBatch(ops);
				pendingRebuild = true;
			}
		};
		menu->addChild(createMenuItem(tr("Designer.default"), "", [applyColor]() { applyColor(""); }));
		for (const Swatch& sw : swatches) {
			std::string label = tr(sw.key) + "  " + sw.hex;
			std::string hex = sw.hex;
			menu->addChild(createMenuItem(label, "", [applyColor, hex]() { applyColor(hex); }));
		}
	}

	void openRangePicker(const std::string& target, const std::string& ownerName, int index, double minV, double maxV) {
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(tr("Designer.range")));
		struct Preset { const char* key; double mn, mx; };
		Preset presets[] = {{"0–100%", 0.0, 1.0}, {"0–50%", 0.0, 0.5}, {"50–100%", 0.5, 1.0}, {"0–75%", 0.0, 0.75}, {"25–100%", 0.25, 1.0}};
		for (const Preset& p : presets) {
			bool active = std::fabs(minV - p.mn) < 0.001 && std::fabs(maxV - p.mx) < 0.001;
			menu->addChild(createMenuItem((active ? "✓ " : "   ") + std::string(p.key), "", [this, target, ownerName, index, p]() {
				json_t* args = json_object();
				json_object_set_new(args, "target", json_string(target.c_str()));
				json_object_set_new(args, "name", json_string(ownerName.c_str()));
				json_object_set_new(args, "index", json_integer(index));
				json_object_set_new(args, "min", json_real(p.mn));
				json_object_set_new(args, "max", json_real(p.mx));
				runOp("updateBinding", args);
				json_decref(args);
				pendingRebuild = true;
			}));
		}
		menu->addChild(new ui::MenuSeparator);
		menu->addChild(createMenuItem(tr("Designer.invertRange"), "", [this, target, ownerName, index, minV, maxV]() {
			json_t* args = json_object();
			json_object_set_new(args, "target", json_string(target.c_str()));
			json_object_set_new(args, "name", json_string(ownerName.c_str()));
			json_object_set_new(args, "index", json_integer(index));
			json_object_set_new(args, "min", json_real(maxV));
			json_object_set_new(args, "max", json_real(minV));
			runOp("updateBinding", args);
			json_decref(args);
			pendingRebuild = true;
		}));
	}

	void openChoicePicker(const char* labelKey, const std::vector<std::pair<std::string, std::string>>& choices,
	                      const std::string& current, std::function<void(const std::string&)> onPick) {
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(tr(labelKey)));
		for (const auto& ch : choices) {
			bool active = ch.second == current;
			menu->addChild(createMenuItem((active ? "✓ " : "   ") + ch.first, "", [onPick, ch]() {
				onPick(ch.second);
			}));
		}
	}

	void openFitPicker(const std::string& compName, const std::string& current) {
		openChoicePicker("Designer.fit", {{tr("Designer.fit.stretch"), "stretch"}, {tr("Designer.fit.contain"), "contain"}, {tr("Designer.fit.cover"), "cover"}}, current,
			[this, compName](const std::string& value) {
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(compName.c_str()));
				json_object_set_new(args, "fit", json_string(value.c_str()));
				runOp("updateComponent", args);
				json_decref(args);
				pendingRebuild = true;
			});
	}

	void openBehaviorPicker(const std::string& compName, const std::string& current) {
		openChoicePicker("Designer.behavior",
			{{tr("Designer.behavior.static"), "static"}, {tr("Designer.kind.knob"), "knob"}, {tr("Designer.kind.slider"), "slider"}, {tr("Designer.kind.toggle"), "toggle"}, {tr("Designer.kind.button"), "button"}},
			current, [this, compName](const std::string& value) {
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(compName.c_str()));
				json_object_set_new(args, "behavior", json_string(value.c_str()));
				runOp("updateComponent", args);
				json_decref(args);
				pendingRebuild = true;
			});
	}

	void openAssetPicker(const std::string& compName) {
		std::vector<std::pair<std::string, std::string>> choices;
		if (design) {
			json_t* assets = json_object_get(design, "assets");
			if (assets && json_is_array(assets)) {
				size_t i;
				json_t* a;
				json_array_foreach(assets, i, a) {
					if (!json_is_object(a))
						continue;
					std::string id = getStr(a, "id");
					std::string name = getStr(a, "name", id);
					if (!id.empty())
						choices.push_back({name + " (" + id + ")", id});
				}
			}
		}
		if (choices.empty())
			choices.push_back({tr("Designer.none"), ""});
		openChoicePicker("Designer.asset", choices, "", [this, compName](const std::string& id) {
			if (id.empty())
				return;
			json_t* args = json_object();
			json_object_set_new(args, "name", json_string(compName.c_str()));
			json_object_set_new(args, "asset", json_string(id.c_str()));
			runOp("updateComponent", args);
			json_decref(args);
			pendingRebuild = true;
		});
	}

	void openMoveViewPicker(const std::string& compName) {
		std::vector<std::pair<std::string, std::string>> choices;
		if (design) {
			json_t* views = json_object_get(design, "views");
			if (views && json_is_array(views)) {
				size_t i;
				json_t* v;
				json_array_foreach(views, i, v) {
					if (json_is_object(v))
						choices.push_back({getStr(v, "name"), getStr(v, "name")});
				}
			}
		}
		openChoicePicker("Designer.moveToView", choices, "", [this, compName](const std::string& viewName) {
			json_t* args = json_object();
			json_object_set_new(args, "name", json_string(compName.c_str()));
			json_object_set_new(args, "view", json_string(viewName.c_str()));
			runOp("moveComponent", args);
			json_decref(args);
			pendingRebuild = true;
		});
	}

	void openGridSizeMenu() {
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(tr("Designer.gridSize")));
		int sizes[] = {4, 8, 10, 16, 32};
		for (int size : sizes) {
			bool active = settings::designerGridSize == size;
			menu->addChild(createMenuItem((active ? "✓ " : "   ") + std::to_string(size) + " px", "", [size]() {
				settings::designerGridSize = size;
				settings::save();
			}));
		}
	}

	void openImportImageMenu(const std::string& fileName, const std::vector<uint8_t>& bytes,
	                         const std::string& format, int width, int height) {
		std::vector<uint8_t> data = bytes;
		std::string encoded = panelassets::base64Encode(data.data(), data.size());
		std::string assetId = uniqueAssetId();
		int frames = 1;
		if (height > 0 && width > height && width % height == 0) {
			int n = width / height;
			if (n >= 2 && n <= 256)
				frames = n;
		}
		auto createWith = [this, assetId, fileName, format, width, height, encoded, frames](const std::string& kind,
		                                                                                   const std::string& behavior) {
			json_t* addAssetArgs = json_object();
			json_object_set_new(addAssetArgs, "id", json_string(assetId.c_str()));
			json_object_set_new(addAssetArgs, "name", json_string(fileName.c_str()));
			json_object_set_new(addAssetArgs, "format", json_string(format.c_str()));
			json_object_set_new(addAssetArgs, "width", json_real(width));
			json_object_set_new(addAssetArgs, "height", json_real(height));
			json_object_set_new(addAssetArgs, "data", json_string(encoded.c_str()));
			double cw = presentation ? getNum(design, "canvasWidth", 1024.0) : getNum(design, "hp", 12) * 15.0;
			double ch = presentation ? getNum(design, "canvasHeight", 720.0) : 340.0;
			double w = kind == "filmstrip" ? std::min(64.0, std::max(24.0, cw * 0.1)) : std::min(160.0, cw * 0.3);
			double h = kind == "filmstrip" ? w : w * (double) height / std::max(1, width);
			double x = gridSnap((cw - w) * 0.5);
			double y = gridSnap((ch - h) * 0.5);
			std::string name = uniqueComponentName(kind == "filmstrip" ? "strip" : "image");
			json_t* addCompArgs = json_object();
			json_object_set_new(addCompArgs, "kind", json_string(kind.c_str()));
			json_object_set_new(addCompArgs, "name", json_string(name.c_str()));
			json_object_set_new(addCompArgs, "view", json_string(currentViewName().c_str()));
			json_object_set_new(addCompArgs, "x", json_real(x));
			json_object_set_new(addCompArgs, "y", json_real(y));
			json_object_set_new(addCompArgs, "w", json_real(w));
			json_object_set_new(addCompArgs, "h", json_real(h));
			json_object_set_new(addCompArgs, "asset", json_string(assetId.c_str()));
			if (kind == "filmstrip") {
				json_object_set_new(addCompArgs, "label", json_string(behavior == "knob" ? tr("Designer.kind.knob").c_str() : (behavior == "slider" ? tr("Designer.kind.slider").c_str() : (behavior == "toggle" ? tr("Designer.kind.toggle").c_str() : ""))));
				json_object_set_new(addCompArgs, "frames", json_integer(frames));
				json_object_set_new(addCompArgs, "columns", json_integer(frames));
				json_object_set_new(addCompArgs, "rows", json_integer(1));
				json_object_set_new(addCompArgs, "behavior", json_string(behavior.c_str()));
			}
			if (runBatch({{"addAsset", addAssetArgs}, {"addComponent", addCompArgs}})) {
				selectOnly(name);
				inspectorTab = 0;
			}
			pendingRebuild = true;
		};
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(fileName));
		menu->addChild(createMenuItem(tr("Designer.importStatic"), "", [createWith]() { createWith("image", "static"); }));
		if (frames > 1) {
			std::string f = std::to_string(frames);
			menu->addChild(createMenuItem(tr("Designer.importKnob") + " (" + f + ")", "", [createWith]() { createWith("filmstrip", "knob"); }));
			menu->addChild(createMenuItem(tr("Designer.importSlider") + " (" + f + ")", "", [createWith]() { createWith("filmstrip", "slider"); }));
			menu->addChild(createMenuItem(tr("Designer.importToggle") + " (" + f + ")", "", [createWith]() { createWith("filmstrip", "toggle"); }));
		}
		else {
			menu->addChild(createMenuItem(tr("Designer.importFilmstrip") + " (1)", "", [createWith]() { createWith("filmstrip", "static"); }));
		}
	}

	void openImportImageDialog() {
		static const char FILTERS[] = "Images (.png .jpg .jpeg .bmp .gif):png;jpg;jpeg;bmp;gif";
		osdialog_filters* filters = osdialog_filters_parse(FILTERS);
		char* pathC = osdialog_file(OSDIALOG_OPEN, asset::user("").c_str(), NULL, filters);
		if (filters)
			osdialog_filters_free(filters);
		if (!pathC)
			return;
		std::string path = pathC;
		std::free(pathC);
		if (system::getFileSize(path) > 2u * 1024u * 1024u) {
			lastError = tr("Designer.error.imageEmpty");
			pendingRebuild = true;
			return;
		}
		std::vector<uint8_t> bytes;
		try {
			bytes = system::readFile(path);
		}
		catch (Exception& e) {
			lastError = e.what();
			pendingRebuild = true;
			return;
		}
		if (bytes.empty() || bytes.size() > 2 * 1024 * 1024) {
			lastError = tr("Designer.error.imageEmpty");
			pendingRebuild = true;
			return;
		}
		std::string format;
		int width = 0, height = 0;
		if (!panelassets::imageInfo(bytes, &format, &width, &height) || width <= 0 || height <= 0 || width > 4096 || height > 4096) {
			lastError = tr("Designer.error.imageFormat");
			pendingRebuild = true;
			return;
		}
		std::string fileName = system::getFilename(path);
		openImportImageMenu(fileName, bytes, format, width, height);
	}

	// Compact Design-like value field with −/+ segments (no free typing of numbers).
	void addStepField(float x, float y, float w, float h, const std::string& prefix, double value,
	                  double step, double minV, double maxV, std::function<void(double)> onSet, bool stepper = true,
	                  const std::string& display = "") {
		UiButton val;
		val.rect = math::Rect(x, y, w, h);
		val.style = stepper ? 10 : 11;
		val.prefix = prefix;
		val.text = display.empty() ? fmtNum(value) : display;
		addButton(std::move(val));
		if (!stepper)
			return;
		UiButton minus;
		minus.rect = math::Rect(x + w - 44.f, y + 2.f, 20.f, h - 4.f);
		minus.text = "−";
		minus.style = 9;
		minus.tooltip = "";
		minus.onClick = [value, step, minV, maxV, onSet]() {
			onSet(std::max(minV, std::min(maxV, value - step)));
		};
		addButton(std::move(minus));
		UiButton plus;
		plus.rect = math::Rect(x + w - 22.f, y + 2.f, 20.f, h - 4.f);
		plus.text = "+";
		plus.style = 9;
		plus.onClick = [value, step, minV, maxV, onSet]() {
			onSet(std::max(minV, std::min(maxV, value + step)));
		};
		addButton(std::move(plus));
	}

	void addStepperRow(float labelX, float y, float labelW, float fieldW, const char* labelKey, double value,
	                   double step, double minV, double maxV, std::function<void(double)> onSet,
	                   const std::string& display = "") {
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		std::string lbl = vg ? ellipsizeText(vg, tr(labelKey), 10.f, labelW - 6.f, 0) : tr(labelKey);
		addLabel(lbl, labelX, y + 12.f, 10.f, 1, 0, 0);
		addStepField(labelX + labelW, y, fieldW, 24.f, "", value, step, minV, maxV, onSet, true, display);
	}

	void addStepperPair(float x, float y, float totalW, const std::string& prefixA, double valA, double stepA,
	                    double minA, double maxA, std::function<void(double)> setA, const std::string& prefixB,
	                    double valB, double stepB, double minB, double maxB, std::function<void(double)> setB) {
		float gap = 6.f;
		float w = (totalW - gap) * 0.5f;
		addStepField(x, y, w, 24.f, prefixA, valA, stepA, minA, maxA, setA, true);
		addStepField(x + w + gap, y, w, 24.f, prefixB, valB, stepB, minB, maxB, setB, true);
	}

	void addDisplayPair(float x, float y, float totalW, const std::string& prefixA, const std::string& textA,
	                    const std::string& prefixB, const std::string& textB) {
		float gap = 6.f;
		float w = (totalW - gap) * 0.5f;
		UiButton a;
		a.rect = math::Rect(x, y, w, 24.f);
		a.style = 11;
		a.prefix = prefixA;
		a.text = textA;
		addButton(std::move(a));
		UiButton b;
		b.rect = math::Rect(x + w + gap, y, w, 24.f);
		b.style = 11;
		b.prefix = prefixB;
		b.text = textB;
		addButton(std::move(b));
	}

	void addColorRow(float labelX, float y, float labelW, float fieldW, const char* labelKey, const std::string& value,
	                 std::function<void()> onClick, const std::string& display = "") {
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		std::string lbl = vg ? ellipsizeText(vg, tr(labelKey), 10.f, labelW - 6.f, 0) : tr(labelKey);
		addLabel(lbl, labelX, y + 12.f, 10.f, 1, 0, 0);
		UiButton b;
		b.rect = math::Rect(labelX + labelW, y, fieldW, 24.f);
		b.text = !display.empty() ? display : (value.empty() ? tr("Designer.default") : value);
		b.swatchColor = value;
		b.onClick = onClick;
		addButton(std::move(b));
	}

	void addPickerRow(float labelX, float y, float labelW, float fieldW, const char* labelKey, const std::string& text,
	                  std::function<void()> onClick, const std::string& icon = "") {
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		std::string lbl = vg ? ellipsizeText(vg, tr(labelKey), 10.f, labelW - 6.f, 0) : tr(labelKey);
		addLabel(lbl, labelX, y + 12.f, 10.f, 1, 0, 0);
		UiButton b;
		b.rect = math::Rect(labelX + labelW, y, fieldW, 24.f);
		b.text = text;
		b.icon = icon;
		b.onClick = onClick;
		addButton(std::move(b));
	}

	json_t* componentAtLogical(double lx, double ly) {
		ensureComponentCache();
		for (int i = (int) viewComponents.size() - 1; i >= 0; i--) {
			json_t* c = viewComponents[(size_t) i];
			if (!c || getBoolVal(c, "locked", false) || !getBoolVal(c, "visible", true))
				continue;
			double cx, cy, cw, ch;
			componentBoundsCached(c, &cx, &cy, &cw, &ch);
			if (lx >= cx && ly >= cy && lx <= cx + cw && ly <= cy + ch)
				return c;
		}
		return NULL;
	}

	bool viewCardAt(math::Vec pos, int* indexOut, bool overview) {
		std::vector<ViewCard>& cards = overview ? overviewCards : viewCards;
		for (const ViewCard& vc : cards) {
			if (vc.rect.contains(pos)) {
				if (indexOut)
					*indexOut = vc.index;
				return true;
			}
		}
		return false;
	}

	DropZone* dropZoneAt(math::Vec pos) {
		for (size_t i = 0; i < dropZones.size(); i++) {
			if (dropZones[i].rect.contains(pos))
				return &dropZones[i];
		}
		return NULL;
	}

	SourceRow* layerRowAt(math::Vec pos) {
		for (size_t i = 0; i < sourceRows.size(); i++) {
			if (sourceRows[i].kind == 2 && sourceRows[i].rect.contains(pos))
				return &sourceRows[i];
		}
		return NULL;
	}

	bool beginSourceDragFromButton(const UiButton& b, math::Vec pos) {
		if (b.dragType.empty())
			return false;
		sourceDragCandidate = true;
		sourceDragActive = false;
		sourceDragStart = pos;
		sourceDragPos = pos;
		if (b.dragType == "component") {
			sourceDragKind = 1;
			srcCompKind = b.dragValue;
		}
		else if (b.dragType == "macro") {
			sourceDragKind = 3;
			srcMacroName = b.dragValue;
		}
		return true;
	}

	bool beginSourceDragFromRow(const SourceRow& row, math::Vec pos) {
		sourceDragCandidate = true;
		sourceDragActive = false;
		sourceDragStart = pos;
		sourceDragPos = pos;
		if (row.kind == 1) {
			sourceDragKind = 2;
			srcModuleId = row.moduleId;
			srcModuleQuery = row.moduleQuery;
			srcParamName = row.paramName;
			srcParamLabel = row.paramLabel;
		}
		else if (row.kind == 2) {
			sourceDragKind = 5;
			srcLayerName = row.layerName;
			srcIndex = row.index;
		}
		return true;
	}

	bool createParamKnobInView(const std::string& viewName, double x, double y) {
		std::string base = sanitizeName(srcParamLabel.empty() ? srcParamName : srcParamLabel, "knob");
		std::string name = uniqueComponentName(base);
		json_t* addArgs = json_object();
		json_object_set_new(addArgs, "kind", json_string("knob"));
		json_object_set_new(addArgs, "name", json_string(name.c_str()));
		json_object_set_new(addArgs, "label", json_string((srcParamLabel.empty() ? srcParamName : srcParamLabel).c_str()));
		json_object_set_new(addArgs, "view", json_string(viewName.c_str()));
		json_object_set_new(addArgs, "x", json_real(gridSnap(x)));
		json_object_set_new(addArgs, "y", json_real(gridSnap(y)));
		json_object_set_new(addArgs, "w", json_real(56));
		json_object_set_new(addArgs, "h", json_real(56));
		json_object_set_new(addArgs, "radius", json_real(28));
		json_t* bindArgs = json_object();
		json_object_set_new(bindArgs, "target", json_string("component"));
		json_object_set_new(bindArgs, "name", json_string(name.c_str()));
		json_object_set_new(bindArgs, "module", json_string(srcModuleQuery.c_str()));
		json_object_set_new(bindArgs, "moduleId", json_integer(srcModuleId));
		json_object_set_new(bindArgs, "param", json_string(srcParamName.c_str()));
		json_object_set_new(bindArgs, "min", json_real(0.0));
		json_object_set_new(bindArgs, "max", json_real(1.0));
		if (!runBatch({{"addComponent", addArgs}, {"addBinding", bindArgs}}))
			return false;
		selectOnly(name);
		inspectorTab = 0;
		return true;
	}

	bool createComponentAt(const std::string& viewName, double x, double y) {
		std::string kind = srcCompKind.empty() ? "knob" : srcCompKind;
		std::string name = uniqueComponentName(kind);
		json_t* args = json_object();
		json_object_set_new(args, "kind", json_string(kind.c_str()));
		json_object_set_new(args, "name", json_string(name.c_str()));
		json_object_set_new(args, "view", json_string(viewName.c_str()));
		json_object_set_new(args, "x", json_real(gridSnap(x)));
		json_object_set_new(args, "y", json_real(gridSnap(y)));
		if (kind == "knob") {
			json_object_set_new(args, "w", json_real(48));
			json_object_set_new(args, "h", json_real(48));
			json_object_set_new(args, "radius", json_real(24));
		}
		else if (kind == "led") {
			json_object_set_new(args, "w", json_real(16));
			json_object_set_new(args, "h", json_real(16));
		}
		else if (kind == "label") {
			json_object_set_new(args, "label", json_string(tr("Designer.kind.label").c_str()));
			json_object_set_new(args, "fontSize", json_real(16));
		}
		else if (kind == "slider") {
			json_object_set_new(args, "w", json_real(24));
			json_object_set_new(args, "h", json_real(100));
		}
		else if (kind == "button" || kind == "toggle") {
			json_object_set_new(args, "w", json_real(90));
			json_object_set_new(args, "h", json_real(28));
			json_object_set_new(args, "label", json_string(kind == "button" ? tr("Designer.kind.button").c_str() : tr("Designer.kind.toggle").c_str()));
		}
		else if (kind == "meter") {
			json_object_set_new(args, "w", json_real(18));
			json_object_set_new(args, "h", json_real(90));
		}
		else if (kind == "display") {
			json_object_set_new(args, "w", json_real(120));
			json_object_set_new(args, "h", json_real(30));
		}
		else if (kind == "custom") {
			json_object_set_new(args, "w", json_real(140));
			json_object_set_new(args, "h", json_real(80));
		}
		else if (kind == "oscilloscope" || kind == "waveform" || kind == "spectrum" || kind == "spectrogram") {
			json_object_set_new(args, "w", json_real(240));
			json_object_set_new(args, "h", json_real(140));
		}
		else if (kind == "loudness") {
			json_object_set_new(args, "w", json_real(220));
			json_object_set_new(args, "h", json_real(100));
		}
		else if (kind == "vu") {
			json_object_set_new(args, "w", json_real(180));
			json_object_set_new(args, "h", json_real(110));
		}
		else if (kind == "stereometer") {
			json_object_set_new(args, "w", json_real(200));
			json_object_set_new(args, "h", json_real(200));
		}
		bool ok = runOp("addComponent", args);
		json_decref(args);
		if (ok) {
			selectOnly(name);
			inspectorTab = 0;
		}
		return ok;
	}

	bool createNavButtonAt(double x, double y) {
		std::string name = uniqueComponentName("nav");
		json_t* args = json_object();
		json_object_set_new(args, "kind", json_string("button"));
		json_object_set_new(args, "name", json_string(name.c_str()));
		json_object_set_new(args, "label", json_string(srcViewName.c_str()));
		json_object_set_new(args, "view", json_string(currentViewName().c_str()));
		json_object_set_new(args, "viewTarget", json_string(srcViewName.c_str()));
		json_object_set_new(args, "x", json_real(gridSnap(x)));
		json_object_set_new(args, "y", json_real(gridSnap(y)));
		json_object_set_new(args, "w", json_real(110));
		json_object_set_new(args, "h", json_real(30));
		bool ok = runOp("addComponent", args);
		json_decref(args);
		if (!ok)
			return false;
		selectOnly(name);
		inspectorTab = 0;
		return true;
	}

	bool executeDrop(math::Vec pos) {
		if (!design)
			return false;
		int viewIndex = -1;
		bool onViewCard = viewCardAt(pos, &viewIndex, false) || viewCardAt(pos, &viewIndex, true);
		std::string targetViewName;
		if (onViewCard) {
			json_t* views = json_object_get(design, "views");
			if (views && json_is_array(views) && viewIndex >= 0 && viewIndex < (int) json_array_size(views))
				targetViewName = getStr(json_array_get(views, (size_t) viewIndex), "name");
		}
		DropZone* dz = onViewCard ? NULL : dropZoneAt(pos);
		SourceRow* layerRow = (sourceDragKind == 5) ? layerRowAt(pos) : NULL;
		json_t* targetComp = NULL;
		double lx = 0.0, ly = 0.0;
		bool onCanvas = viewportRect.contains(pos) && !overviewMode;
		if (onCanvas) {
			math::Vec logical = localToLogical(pos);
			lx = logical.x;
			ly = logical.y;
			targetComp = componentAtLogical(lx, ly);
		}
		bool ok = false;
		if (sourceDragKind == 1) {
			std::string vn = onViewCard ? targetViewName : currentViewName();
			double cx = onCanvas ? lx : designW * 0.5 - 24.0;
			double cy = onCanvas ? ly : designH * 0.5 - 24.0;
			if (onCanvas || onViewCard)
				ok = createComponentAt(vn, cx, cy);
		}
		else if (sourceDragKind == 2) {
			if (dz) {
				if (dz->kind == 2) {
					std::string macroName = uniqueMacroName();
					json_t* addMacroArgs = json_object();
					json_object_set_new(addMacroArgs, "name", json_string(macroName.c_str()));
					json_object_set_new(addMacroArgs, "value", json_real(0.5));
					json_t* bindArgs = json_object();
					json_object_set_new(bindArgs, "target", json_string("macro"));
					json_object_set_new(bindArgs, "name", json_string(macroName.c_str()));
					json_object_set_new(bindArgs, "module", json_string(srcModuleQuery.c_str()));
					json_object_set_new(bindArgs, "moduleId", json_integer(srcModuleId));
					json_object_set_new(bindArgs, "param", json_string(srcParamName.c_str()));
					json_object_set_new(bindArgs, "min", json_real(0.0));
					json_object_set_new(bindArgs, "max", json_real(1.0));
					ok = runBatch({{"addMacro", addMacroArgs}, {"addBinding", bindArgs}});
				}
				else if (dz->kind == 1) {
					json_t* args = json_object();
					json_object_set_new(args, "target", json_string("macro"));
					json_object_set_new(args, "name", json_string(dz->name.c_str()));
					json_object_set_new(args, "module", json_string(srcModuleQuery.c_str()));
					json_object_set_new(args, "moduleId", json_integer(srcModuleId));
					json_object_set_new(args, "param", json_string(srcParamName.c_str()));
					json_object_set_new(args, "min", json_real(0.0));
					json_object_set_new(args, "max", json_real(1.0));
					ok = runOp("addBinding", args);
					json_decref(args);
				}
			}
			else if (targetComp && onCanvas) {
				std::string compName = getStr(targetComp, "name");
				json_t* args = json_object();
				json_object_set_new(args, "target", json_string("component"));
				json_object_set_new(args, "name", json_string(compName.c_str()));
				json_object_set_new(args, "module", json_string(srcModuleQuery.c_str()));
				json_object_set_new(args, "moduleId", json_integer(srcModuleId));
				json_object_set_new(args, "param", json_string(srcParamName.c_str()));
				json_object_set_new(args, "min", json_real(0.0));
				json_object_set_new(args, "max", json_real(1.0));
				ok = runOp("addBinding", args);
				json_decref(args);
				if (ok) {
					selectOnly(compName);
					inspectorTab = 0;
				}
			}
			else if (onCanvas || onViewCard) {
				std::string vn = onViewCard ? targetViewName : currentViewName();
				double cx = onCanvas ? lx - 28.0 : designW * 0.5 - 28.0;
				double cy = onCanvas ? ly - 28.0 : designH * 0.5 - 28.0;
				ok = createParamKnobInView(vn, cx, cy);
			}
		}
		else if (sourceDragKind == 3) {
			if (targetComp) {
				std::string compName = getStr(targetComp, "name");
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(compName.c_str()));
				json_object_set_new(args, "macro", json_string(srcMacroName.c_str()));
				ok = runOp("updateComponent", args);
				json_decref(args);
				if (ok) {
					selectOnly(compName);
					inspectorTab = 0;
				}
			}
		}
		else if (sourceDragKind == 4) {
			if (targetComp) {
				std::string kind = getStr(targetComp, "kind");
				if (kind == "button" || kind == "toggle" || (kind == "filmstrip" && (getStr(targetComp, "behavior") == "button" || getStr(targetComp, "behavior") == "toggle"))) {
					std::string compName = getStr(targetComp, "name");
					json_t* args = json_object();
					json_object_set_new(args, "name", json_string(compName.c_str()));
					json_object_set_new(args, "viewTarget", json_string(srcViewName.c_str()));
					ok = runOp("updateComponent", args);
					json_decref(args);
					if (ok) {
						selectOnly(compName);
						inspectorTab = 0;
					}
				}
			}
			else if (onCanvas) {
				ok = createNavButtonAt(lx - 55.0, ly - 15.0);
			}
		}
		else if (sourceDragKind == 5) {
			if (layerRow) {
				int count = currentComponents() && json_is_array(currentComponents()) ? (int) json_array_size(currentComponents()) : 0;
				int targetArrayIndex = std::max(0, std::min(count - 1, count - 1 - layerRow->index));
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(srcLayerName.c_str()));
				json_object_set_new(args, "view", json_string(currentViewName().c_str()));
				json_object_set_new(args, "index", json_integer(targetArrayIndex));
				ok = runOp("moveLayer", args);
				json_decref(args);
			}
		}
		return ok;
	}

	void finishSourceDrag() {
		if (!sourceDragActive) {
			sourceDragCandidate = false;
			sourceDragKind = 0;
			return;
		}
		bool ok = executeDrop(sourceDragPos);
		if (!ok)
			lastError = tr("Designer.dropNoTarget");
		pendingRebuild = true;
		sourceDragActive = false;
		sourceDragCandidate = false;
		sourceDragKind = 0;
		pressedButton = -1;
		pressedSourceRow = -1;
	}

	void computeToolbarRect(math::Rect* out) const {
		const float btnS = 26.f, gap = 2.f, pad = 6.f, grip = 12.f, sep = 7.f, tbH = 36.f;
		const int kindCount = (int) (sizeof(kKinds) / sizeof(kKinds[0]));
		float tbW = pad * 2.f + grip + kindCount * (btnS + gap) + sep + btnS;
		float tbX = viewportRect.pos.x + (viewportRect.size.x - tbW) * 0.5f + toolbarDx;
		float tbY = viewportRect.pos.y + viewportRect.size.y - tbH - 12.f + toolbarDy;
		tbX = std::max(viewportRect.pos.x + 4.f, std::min(viewportRect.pos.x + viewportRect.size.x - tbW - 4.f, tbX));
		tbY = std::max(viewportRect.pos.y + 4.f, std::min(viewportRect.pos.y + viewportRect.size.y - tbH - 4.f, tbY));
		*out = math::Rect(tbX, tbY, tbW, tbH);
	}

	void updateToolbarLayout() {
		math::Rect newRect;
		computeToolbarRect(&newRect);
		float dx = newRect.pos.x - toolbarLayoutRect.pos.x;
		float dy = newRect.pos.y - toolbarLayoutRect.pos.y;
		toolbarRect = newRect;
		toolbarLayoutRect = newRect;
		if (dx == 0.f && dy == 0.f)
			return;
		for (size_t i = toolbarButtonStart; i < toolbarButtonStart + toolbarButtonCount && i < buttons.size(); i++) {
			buttons[i].rect.pos.x += dx;
			buttons[i].rect.pos.y += dy;
		}
	}

	void rebuildUi() {
		// Preserve/commit focus before widgets are recreated.
		DesignField* oldFocused = NULL;
		size_t oldFocusedIndex = 0;
		size_t oldFieldCount = fields.size();
		std::string oldFocusedText, oldFocusedCommitted, oldFocusedPlaceholder;
		int oldFocusedCursor = 0, oldFocusedSelection = 0;
		bool oldFocusedWasFocused = false;
		std::string oldContext;
		if (APP && APP->event && APP->event->selectedWidget) {
			for (size_t i = 0; i < fields.size(); i++) {
				if (fields[i] == APP->event->selectedWidget) {
					oldFocused = fields[i];
					oldFocusedIndex = i;
					oldFocusedText = oldFocused->text;
					oldFocusedCommitted = oldFocused->committed;
					oldFocusedPlaceholder = oldFocused->placeholder;
					oldFocusedCursor = oldFocused->cursor;
					oldFocusedSelection = oldFocused->selection;
					oldFocusedWasFocused = true;
					break;
				}
			}
		}
		auto inspectorContext = [&]() -> std::string {
			std::string ctx = std::to_string(inspectorTab) + "|" + std::to_string(selectedMacro) + "|" +
			                  std::to_string(editView) + "|" + selectedComp + "|" + currentViewName();
			for (const std::string& n : selectedComps)
				ctx += "|" + n;
			return ctx;
		};
		oldContext = inspectorContext();
		bool committedFocus = false;
		if (oldFocused && oldFocusedText != oldFocusedCommitted && design && design == lastBuiltDesign) {
			// Commit uncommitted text before dropping the field (unless it can be preserved below).
			oldFocused->commit();
			committedFocus = true;
		}
		clearUi();
		if (!APP || !APP->window || !APP->window->vg)
			return;
		normalizeSelection();
		NVGcontext* vg = APP->window->vg;
		float W = box.size.x, H = box.size.y;
		lastBoxW = W;
		lastBoxH = H;
		// Design-like chrome: full-height left sidebar (Pages + Layers/Patch), full-height right inspector, center canvas.
		paletteRect = math::Rect(0.f, topH, paletteW, std::max(60.f, H - topH));
		inspectorRect = math::Rect(W - inspectorW, topH, inspectorW, std::max(60.f, H - topH));
		float centerX = paletteW;
		float centerW = std::max(120.f, W - paletteW - inspectorW);
		viewportRect = math::Rect(centerX + 10.f, topH + 10.f, std::max(60.f, centerW - 20.f),
			std::max(60.f, H - topH - 10.f - hintH - 8.f));

		// Top bar buttons (right to left): Close, Preview, Redo, Undo
		if (!promptReplace) {
			float bx = W - 8.f;
			auto addTop = [&](const char* key, const char* icon, std::function<void()> fn, int style = 0, bool iconOnly = false) {
				std::string label = tr(key);
				float tw = measureText(vg, label, 11.f, 1);
				float bw = iconOnly ? 28.f : std::max(52.f, tw + (icon && *icon ? 34.f : 18.f));
				bx -= bw;
				UiButton b;
				b.rect = math::Rect(bx, 7.f, bw, 26.f);
				b.text = iconOnly ? "" : label;
				b.icon = icon ? icon : "";
				b.style = style;
				b.onClick = fn;
				if (iconOnly)
					b.tooltip = label;
				addButton(std::move(b));
				bx -= 4.f;
			};
			addTop("Designer.close", "x", [this]() { closeSelf(); }, 5, true);
			addTop("Designer.preview", "play", [this]() {
				if (design && !applyLocalDesign())
					return;
				if (presentation) {
					panelDesignerClose();
					presentationSetActive(true);
				}
				else {
					panelDesignerClose();
				}
			}, 1);
			addTop("Designer.redo", "redo-2", []() {
				if (APP && APP->history)
					APP->history->redo();
			}, 5, true);
			addTop("Designer.undo", "undo-2", []() {
				if (APP && APP->history)
					APP->history->undo();
			}, 5, true);
			if (APP && APP->window) {
				std::string editLabel = tr("Designer.editMenu");
				float ew = std::max(52.f, measureText(APP->window->vg, editLabel, 11.f, 1) + 28.f);
				bx -= ew;
				UiButton editBtn;
				editBtn.rect = math::Rect(bx, 7.f, ew, 26.f);
				editBtn.text = editLabel;
				editBtn.style = 0;
				editBtn.tooltip = tr("Designer.editMenu");
				editBtn.onClick = [this]() { openEditMenu(); };
				addButton(std::move(editBtn));
				bx -= 4.f;
			}
		}

		if (promptReplace) {
			float cw = std::min(560.f, W - 80.f);
			float ch = 190.f;
			float cx = (W - cw) * 0.5f;
			float cy = std::max(topH + 20.f, (H - ch) * 0.5f - 20.f);
			addLabel(tr("Designer.scriptTitle"), W * 0.5f, cy + 30.f, 16.f, 4, 1, 2);
			addLabel(tr("Designer.scriptBody"), W * 0.5f, cy + 78.f, 11.f, 1, 1, 1);
			UiButton replace;
			replace.rect = math::Rect(cx + cw * 0.5f - 176.f, cy + ch - 48.f, 180.f, 28.f);
			replace.text = tr("Designer.replaceWithDesign");
			replace.style = 1;
			replace.onClick = [this]() {
				subpatch::Info* info = targetInfo();
				if (!info)
					return;
				double cw2 = 1024.0, ch2 = 720.0;
				if (presentation && APP && APP->scene) {
					cw2 = std::max(160.0, (double) APP->scene->box.size.x);
					ch2 = std::max(120.0, (double) APP->scene->box.size.y);
				}
				int hp = info->panelHp > 0 ? info->panelHp : 12;
				json_t* d = paneldesign::createDefault(presentation, hp, cw2, ch2);
				destroyDesign();
				design = d;
				scriptAuthored = false;
				promptReplace = false;
				clearSelection();
				selectedMacro = -1;
				editView = 0;
				applyLocalDesign(true);
				pendingRebuild = true;
			};
			addButton(std::move(replace));
			UiButton cancel;
			cancel.rect = math::Rect(cx + cw * 0.5f + 14.f, cy + ch - 48.f, 120.f, 28.f);
			cancel.text = tr("Designer.cancel");
			cancel.style = 0;
			cancel.onClick = [this]() { closeSelf(); };
			addButton(std::move(cancel));
			return;
		}

		// Pages panel (top of left sidebar, Design-style)
		json_t* viewsJ = design ? json_object_get(design, "views") : NULL;
		int viewCount = viewsJ && json_is_array(viewsJ) ? (int) json_array_size(viewsJ) : 0;
		float pagesMax = std::max(86.f, std::min(340.f, H * 0.38f));
		float pageRowH = 26.f;
		if (viewCount > 0)
			pageRowH = std::max(20.f, std::min(28.f, (pagesMax - 36.f) / viewCount - 2.f));
		float pagesH = 36.f + std::max(1, viewCount) * (pageRowH + 2.f) + 2.f;
		viewsRect = math::Rect(0.f, topH, paletteW, pagesH);

		UiButton plusV;
		plusV.rect = math::Rect(paletteW - 30.f, topH + 6.f, 22.f, 22.f);
		plusV.icon = "plus";
		plusV.style = 5;
		plusV.tooltip = tr("Designer.addView");
		plusV.onClick = [this]() {
			std::string name = uniqueViewName();
			json_t* args = json_object();
			json_object_set_new(args, "name", json_string(name.c_str()));
			json_t* res = NULL;
			if (runOp("addView", args, &res, true)) {
				json_t* views = design ? json_object_get(design, "views") : NULL;
				if (views && json_is_array(views))
					editView = (int) json_array_size(views) - 1;
				clearSelection();
			}
			if (res) json_decref(res);
			json_decref(args);
			pendingRebuild = true;
		};
		addButton(std::move(plusV));
		UiButton ovBtn;
		ovBtn.rect = math::Rect(plusV.rect.pos.x - 26.f, topH + 6.f, 22.f, 22.f);
		ovBtn.icon = "layout-grid";
		ovBtn.style = 5;
		ovBtn.active = overviewMode;
		ovBtn.tooltip = tr("Designer.tab.views");
		ovBtn.onClick = [this]() { overviewMode = !overviewMode; pendingRebuild = true; };
		addButton(std::move(ovBtn));
		if (viewCount > 0) {
			for (int i = 0; i < viewCount; i++) {
				json_t* vJ = json_array_get(viewsJ, (size_t) i);
				ViewCard vc;
				vc.rect = math::Rect(8.f, topH + 34.f + i * (pageRowH + 2.f), paletteW - 16.f, pageRowH);
				vc.index = i;
				vc.name = getStr(vJ, "name");
				viewCards.push_back(vc);
			}
		}

		// Left sidebar tabs: Layers / Patch (components live in the floating toolbar)
		float px = 12.f;
		float pw = paletteW - 24.f;
		float ty = viewsRect.pos.y + viewsRect.size.y + 4.f;
		const int leftTabs[2] = {2, 1};
		const char* leftKeys[2] = {"Designer.tabLayers", "Designer.tabPatch"};
		float ltabW = pw * 0.5f;
		for (int i = 0; i < 2; i++) {
			UiButton b;
			b.rect = math::Rect(px + i * ltabW, ty, ltabW, 26.f);
			b.text = tr(leftKeys[i]);
			b.style = 4;
			b.active = leftTab == leftTabs[i];
			int tabIndex = leftTabs[i];
			b.onClick = [this, tabIndex]() { leftTab = tabIndex; patchScroll = 0; pendingRebuild = true; };
			addButton(std::move(b));
		}
		float contentY = ty + 32.f;
		float contentBottom = paletteRect.pos.y + paletteRect.size.y - 8.f;
		float viewH = std::max(1.f, contentBottom - contentY);
		if (leftTab == 1) {
			std::shared_ptr<const std::vector<ModuleOption>> mods = getModuleOptions();
			// Clamp scrolling BEFORE laying out rows so the last overscrolled frame never renders empty.
			float totalH = 0.f;
			for (const ModuleOption& mo : *mods)
				totalH += 22.f + (float) mo.params.size() * 24.f + 6.f;
			int maxScroll = (int) std::ceil(std::max(0.f, totalH + 8.f - viewH));
			patchScroll = std::max(0, std::min(patchScroll, maxScroll));
			float y = contentY - (float) patchScroll;
			if (mods->empty()) {
				addLabel(tr("Designer.noModules"), paletteRect.pos.x + paletteRect.size.x * 0.5f, contentY + 20.f, 10.f, 1, 1, 1);
			}
			for (const ModuleOption& mo : *mods) {
				if (y + 18.f >= contentY - 10.f && y <= contentBottom + 10.f)
					addLabel(ellipsizeText(vg, mo.fullName, 10.f, pw, 1), px, y + 10.f, 10.f, 0, 0, 2);
				y += 22.f;
				for (const ModuleOption::ParamOption& po : mo.params) {
					if (y + 22.f >= contentY - 4.f && y <= contentBottom + 4.f) {
						SourceRow row;
						row.kind = 1;
						row.rect = math::Rect(px, y, pw, 22.f);
						row.text = po.label;
						row.subtext = po.display;
						row.moduleId = mo.id;
						row.moduleQuery = mo.query;
						row.moduleName = mo.fullName;
						row.paramName = po.name;
						row.paramLabel = po.label;
						sourceRows.push_back(row);
					}
					y += 24.f;
				}
				y += 6.f;
			}
		}
		else {
			// Layers list (topmost first)
			json_t* comps = currentComponents();
			int n = comps && json_is_array(comps) ? (int) json_array_size(comps) : 0;
			int maxScroll = (int) std::ceil(std::max(0.f, (float) n * 26.f + 8.f - viewH));
			patchScroll = std::max(0, std::min(patchScroll, maxScroll));
			float y = contentY - (float) patchScroll;
			if (n == 0) {
				addLabel(tr("Designer.noSelection"), paletteRect.pos.x + paletteRect.size.x * 0.5f, contentY + 20.f, 10.f, 1, 1, 1);
			}
			int topIndex = 0;
			for (int i = n - 1; i >= 0; i--, topIndex++) {
				json_t* c = json_array_get(comps, (size_t) i);
				if (!json_is_object(c))
					continue;
				if (y + 24.f >= contentY - 4.f && y <= contentBottom + 4.f) {
					SourceRow row;
					row.kind = 2;
					row.rect = math::Rect(px, y, pw - 44.f, 24.f);
					std::string nm = getStr(c, "name");
					std::string lb = getStr(c, "label");
					row.text = lb.empty() ? nm : lb;
					row.subtext = getStr(c, "kind");
					row.layerName = nm;
					row.index = topIndex;
					sourceRows.push_back(row);
					bool visible = getBoolVal(c, "visible", true);
					bool locked = getBoolVal(c, "locked", false);
					UiButton eye;
					eye.rect = math::Rect(px + pw - 40.f, y + 2.f, 18.f, 20.f);
					eye.icon = visible ? "eye" : "eye";
					eye.style = 5;
					eye.active = !visible;
					eye.onClick = [this, nm, visible]() {
						json_t* args = json_object();
						json_object_set_new(args, "name", json_string(nm.c_str()));
						json_object_set_new(args, "visible", json_boolean(!visible));
						runOp("updateComponent", args, NULL, true);
						json_decref(args);
						pendingRebuild = true;
					};
					addButton(std::move(eye));
					UiButton lock;
					lock.rect = math::Rect(px + pw - 20.f, y + 2.f, 18.f, 20.f);
					lock.icon = "lock";
					lock.style = 5;
					lock.active = locked;
					lock.onClick = [this, nm, locked]() {
						json_t* args = json_object();
						json_object_set_new(args, "name", json_string(nm.c_str()));
						json_object_set_new(args, "locked", json_boolean(!locked));
						runOp("updateComponent", args, NULL, true);
						json_decref(args);
						pendingRebuild = true;
					};
					addButton(std::move(lock));
				}
				y += 26.f;
			}
		}

		// Floating component toolbar (bottom-center of canvas, draggable by grip/background)
		{
			const float btnS = 26.f, gap = 2.f, pad = 6.f, grip = 12.f, sep = 7.f, tbH = 36.f;
			const int kindCount = (int) (sizeof(kKinds) / sizeof(kKinds[0]));
			computeToolbarRect(&toolbarRect);
			toolbarLayoutRect = toolbarRect;
			toolbarButtonStart = buttons.size();
			float tbX = toolbarRect.pos.x;
			float tbY = toolbarRect.pos.y;
			float bx0 = tbX + pad + grip;
			for (int i = 0; i < kindCount; i++) {
				std::string kind = kKinds[i];
				UiButton b;
				b.rect = math::Rect(bx0 + i * (btnS + gap), tbY + (tbH - btnS) * 0.5f, btnS, btnS);
				b.style = 5;
				b.glyph = kind;
				b.tooltip = tr(kKindKeys[i]);
				b.dragType = "component";
				b.dragValue = kind;
				b.onClick = [this, kind]() {
					if (kind == "image" || kind == "filmstrip") {
						openImportImageDialog();
						return;
					}
					srcCompKind = kind;
					double cx = designW * 0.5 - 24.0;
					double cy = designH * 0.5 - 24.0;
					createComponentAt(currentViewName(), cx, cy);
					srcCompKind.clear();
					pendingRebuild = true;
				};
				addButton(std::move(b));
			}
			UiButton imp;
			imp.rect = math::Rect(bx0 + kindCount * (btnS + gap) + sep, tbY + (tbH - btnS) * 0.5f, btnS, btnS);
			imp.style = 5;
			imp.icon = "image";
			imp.tooltip = tr("Designer.importImage");
			imp.onClick = [this]() { openImportImageDialog(); };
			addButton(std::move(imp));
			toolbarButtonCount = buttons.size() - toolbarButtonStart;
		}

		// Grid / snap chips (floating top-left of canvas)
		{
			float by = viewportRect.pos.y + 8.f;
			float bx = viewportRect.pos.x + 8.f;
			UiButton gb;
			gb.rect = math::Rect(bx, by, 46.f, 22.f);
			gb.text = tr("Designer.grid");
			gb.style = 7;
			gb.active = settings::designerShowGrid;
			gb.onClick = [this]() {
				settings::designerShowGrid = !settings::designerShowGrid;
				settings::save();
				pendingRebuild = true;
			};
			addButton(std::move(gb));
			UiButton sb;
			sb.rect = math::Rect(bx + 50.f, by, 46.f, 22.f);
			sb.text = tr("Designer.snap");
			sb.style = 7;
			sb.active = settings::designerSnapGrid;
			sb.onClick = [this]() {
				settings::designerSnapGrid = !settings::designerSnapGrid;
				settings::save();
				pendingRebuild = true;
			};
			addButton(std::move(sb));
			UiButton gz;
			gz.rect = math::Rect(bx + 100.f, by, 40.f, 22.f);
			gz.text = std::to_string(settings::designerGridSize) + "px";
			gz.style = 7;
			gz.onClick = [this]() { openGridSizeMenu(); };
			addButton(std::move(gz));
		}

		// Inspector tabs (underline tabs)
		float ix = inspectorRect.pos.x;
		float iy = inspectorRect.pos.y;
		float labelInset = 14.f;
		float labelW = 88.f;
		float fieldX = ix + labelInset + labelW;
		float fieldW = inspectorRect.size.x - labelInset * 2.f - labelW;
		float contentW = inspectorRect.size.x - labelInset * 2.f;
		float contentTop = iy + 44.f - inspectorScroll;
		float tabW = inspectorRect.size.x / 3.f;
		const char* tabKeys[3] = {"Designer.tab.component", "Designer.tab.macros", "Designer.tab.views"};
		for (int i = 0; i < 3; i++) {
			UiButton b;
			b.rect = math::Rect(ix + i * tabW, iy + 2.f, tabW, 30.f);
			b.text = tr(tabKeys[i]);
			b.style = 4;
			b.active = inspectorTab == i;
			b.onClick = [this, i]() {
				inspectorTab = i;
				inspectorScroll = 0.f;
				pendingRebuild = true;
			};
			addButton(std::move(b));
		}

		auto addCompCheckAt = [&](float lx, float ly, float lw, const char* labelKey, const char* key, bool checked, const std::string& compName) {
			UiButton b;
			float tw = measureText(vg, tr(labelKey), 10.5f, 0);
			b.rect = math::Rect(lx, ly, std::min(lw, tw + 23.f), 20.f);
			b.text = tr(labelKey);
			b.style = 2;
			b.checked = checked;
			std::string compNameCopy = compName;
			std::string keyCopy = key;
			b.onClick = [this, compNameCopy, keyCopy, checked]() {
				if (!design) return;
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(compNameCopy.c_str()));
				json_object_set_new(args, keyCopy.c_str(), json_boolean(!checked));
				runOp("updateComponent", args, NULL, true);
				json_decref(args);
			};
			addButton(std::move(b));
		};
		auto addCompCheck = [&](float& yy, float lx, float lw, const char* labelKey, const char* key, bool checked, const std::string& compName) {
			addCompCheckAt(lx, yy, lw, labelKey, key, checked, compName);
			yy += 23.f;
		};
		auto addMetaStr = [&](float& yy, const char* labelKey, const char* key, const std::string& value) {
			addLabel(ellipsizeText(vg, tr(labelKey), 10.f, labelW - 6.f, 0), ix + labelInset, yy + 12.f, 10.f, 1, 0, 0);
			std::string keyCopy = key;
			addFieldAt(math::Rect(fieldX, yy, fieldW, 24.f), value, "",
			           [this, keyCopy](const std::string& text) {
				           json_t* args = json_object();
				           json_object_set_new(args, keyCopy.c_str(), json_string(text.c_str()));
				           runOp("update", args);
				           json_decref(args);
			           });
			yy += 28.f;
		};
		auto setCompNum = [this](const std::string& compName, const char* key, double v) {
			json_t* args = json_object();
			json_object_set_new(args, "name", json_string(compName.c_str()));
			if (std::strcmp(key, "radius") == 0)
				json_object_set_new(args, "radius", json_real(v));
			else if (std::strcmp(key, "value") == 0)
				json_object_set_new(args, "value", json_real(std::max(0.0, std::min(1.0, v))));
			else if (std::strcmp(key, "opacity") == 0)
				json_object_set_new(args, "opacity", json_real(std::max(0.0, std::min(1.0, v))));
			else
				json_object_set_new(args, key, json_real(v));
			runOp("updateComponent", args, NULL, true);
			json_decref(args);
			pendingRebuild = true;
		};
		auto setMacroVal = [this](const std::string& macroName, double v) {
			json_t* args = json_object();
			json_object_set_new(args, "name", json_string(macroName.c_str()));
			json_object_set_new(args, "value", json_real(std::max(0.0, std::min(1.0, v))));
			runOp("updateMacro", args);
			json_decref(args);
			pendingRebuild = true;
		};

		auto addSection = [&](float& yy, const char* key) {
			if (yy > contentTop)
				yy += 8.f;
			addRule(ix + labelInset, yy, contentW);
			addLabel(tr(key), ix + labelInset, yy + 14.f, 11.f, 6, 0, 2);
			yy += 30.f;
		};
		auto addAlignToolbar = [&](float& yy) {
			float btnW = 28.f, btnH = 26.f, gap = 3.f;
			int count = 0;
			for (const std::string& n : selectedComps) {
				json_t* c = componentByName(n);
				if (c && !getBoolVal(c, "locked", false))
					count++;
			}
			static const char* alignGlyphs[6] = {"align-left", "align-hcenter", "align-right", "align-top", "align-vcenter", "align-bottom"};
			static const char* alignKeys[6] = {"Designer.alignLeft", "Designer.alignCenterH", "Designer.alignRight", "Designer.alignTop", "Designer.alignCenterV", "Designer.alignBottom"};
			float x0 = ix + (inspectorRect.size.x - (8.f * btnW + 7.f * gap)) * 0.5f;
			for (int i = 0; i < 6; i++) {
				UiButton b;
				b.rect = math::Rect(x0 + i * (btnW + gap), yy, btnW, btnH);
				b.style = 5;
				b.glyph = alignGlyphs[i];
				b.tooltip = tr(alignKeys[i]);
				b.enabled = count > 0;
				b.onClick = [this, i]() {
					alignSelection(i);
					pendingRebuild = true;
				};
				addButton(std::move(b));
			}
			float sepX = x0 + 6.f * (btnW + gap) - gap * 0.5f;
			addRule(sepX, yy + 4.f, 1.f, btnH - 8.f);
			for (int i = 0; i < 2; i++) {
				UiButton b;
				b.rect = math::Rect(x0 + (6 + i) * (btnW + gap), yy, btnW, btnH);
				b.style = 5;
				b.glyph = i == 0 ? "dist-h" : "dist-v";
				b.tooltip = tr(i == 0 ? "Designer.distributeH" : "Designer.distributeV");
				b.enabled = count >= 3;
				b.onClick = [this, i]() {
					distributeSelection(i == 0);
					pendingRebuild = true;
				};
				addButton(std::move(b));
			}
			yy += btnH + 4.f;
			float obW = 28.f, oGap = 3.f;
			float oTotal = 4.f * obW + 3.f * oGap;
			float ox0 = ix + (inspectorRect.size.x - oTotal) * 0.5f;
			static const char* orderGlyphs[4] = {"order-front", "order-forward", "order-backward", "order-back"};
			static const char* orderKeys[4] = {"Designer.bringToFront", "Designer.bringForward", "Designer.sendBackward", "Designer.sendToBack"};
			for (int i = 0; i < 4; i++) {
				UiButton b;
				b.rect = math::Rect(ox0 + i * (obW + oGap), yy, obW, 24.f);
				b.style = 5;
				b.glyph = orderGlyphs[i];
				b.tooltip = tr(orderKeys[i]);
				b.enabled = count > 0;
				b.onClick = [this, i]() {
					arrangeSelection(i);
					pendingRebuild = true;
				};
				addButton(std::move(b));
			}
			yy += 28.f;
		};

		auto buildInspectorBody = [&]() {
		if (inspectorTab == 0) {
			normalizeSelection();
			json_t* comp = selectedCompJson();
			int selCount = (int) selectedComps.size();
			auto kindDisplayName = [&](const std::string& kind) -> std::string {
				for (size_t i = 0; i < sizeof(kKinds) / sizeof(kKinds[0]); i++) {
					if (kind == kKinds[i])
						return tr(kKindKeys[i]);
				}
				return kind;
			};
			if (selCount == 0 || !comp) {
				float my = contentTop;
				addSection(my, "Designer.secLayout");
				addMetaStr(my, "Designer.panelTitle", "title", getStr(design, "title"));
				addColorRow(ix + labelInset, my, labelW, fieldW, "Designer.background", getStr(design, "background"),
					[this]() { openColorPicker(true, "background", ""); });
				my += 28.f;
				addColorRow(ix + labelInset, my, labelW, fieldW, "Designer.accent", getStr(design, "accent"),
					[this]() { openColorPicker(true, "accent", ""); });
				my += 28.f;
				if (presentation) {
					double cw = getNum(design, "canvasWidth", 1024.0);
					double ch = getNum(design, "canvasHeight", 720.0);
					auto setCanvasW = [this](double v) {
						json_t* args = json_object();
						json_object_set_new(args, "canvasWidth", json_real(v));
						runOp("update", args, NULL, true);
						json_decref(args);
						pendingRebuild = true;
					};
					auto setCanvasH = [this](double v) {
						json_t* args = json_object();
						json_object_set_new(args, "canvasHeight", json_real(v));
						runOp("update", args, NULL, true);
						json_decref(args);
						pendingRebuild = true;
					};
					addStepperPair(ix + labelInset, my, contentW, "W", cw, 16.0, 160.0, 8192.0, setCanvasW, "H", ch, 16.0, 120.0, 8192.0, setCanvasH);
					my += 28.f;
				}
				else {
					addStepperRow(ix + labelInset, my, labelW, fieldW, "Designer.hpWidth", getNum(design, "hp", 12), 1.0, 1.0, 128.0,
						[this](double v) {
							json_t* args = json_object();
							json_object_set_new(args, "hp", json_integer((json_int_t) std::lround(v)));
							runOp("update", args, NULL, true);
							json_decref(args);
							pendingRebuild = true;
						});
					my += 28.f;
				}
				addLabel(tr("Designer.noSelection"), ix + inspectorRect.size.x * 0.5f, my + 22.f, 10.f, 1, 1, 1);
				return;
			}

			float y = contentTop;
			if (selCount > 1) {
				// Multi-selection inspector: summary, align/distribute/arrange, selection bounds.
				addLabel(string::f(tr("Designer.multiSelection").c_str(), selCount), ix + labelInset, y + 11.f, 11.f, 6, 0, 2);
				y += 24.f;
				addAlignToolbar(y);
				addSection(y, "Designer.secLayout");
				double ux = 0.0, uy = 0.0, uw = 0.0, uh = 0.0;
				selectionBounds(&ux, &uy, &uw, &uh);
				auto setSelX = [this, uy](double v) { moveSelectionTo(v, uy); };
				auto setSelY = [this, ux](double v) { moveSelectionTo(ux, v); };
				addStepperPair(ix + labelInset, y, contentW, "X", ux, 1.0, -100000.0, 100000.0, setSelX, "Y", uy, 1.0, -100000.0, 100000.0, setSelY);
				y += 28.f;
				auto setSelW = [this, uh](double v) { resizeSelectionTo(v, uh); };
				auto setSelH = [this, uw](double v) { resizeSelectionTo(uw, v); };
				addStepperPair(ix + labelInset, y, contentW, "W", uw, 1.0, 1.0, 100000.0, setSelW, "H", uh, 1.0, 1.0, 100000.0, setSelH);
				y += 28.f;
				addLabel(ellipsizeText(vg, tr("Designer.multiHint"), 9.5f, contentW, 0), ix + labelInset, y + 14.f, 9.5f, 1, 0, 0);
				y += 24.f;

				std::vector<std::string> allNames;
				std::vector<std::string> editableNames;
				for (const std::string& n : selectedComps) {
					json_t* c = componentByName(n);
					if (!c)
						continue;
					allNames.push_back(n);
					if (!getBoolVal(c, "locked", false))
						editableNames.push_back(n);
				}
				int editableCount = (int) editableNames.size();
				auto namesFor = [&](std::function<bool(const std::string&)> pred) {
					std::vector<std::string> out;
					for (const std::string& n : editableNames) {
						json_t* c = componentByName(n);
						if (c && pred(getStr(c, "kind")))
							out.push_back(n);
					}
					return out;
				};
				auto applyMultiNum = [this](const std::vector<std::string>& names, const char* key, double v) {
					std::vector<std::pair<std::string, json_t*>> ops;
					for (const std::string& n : names) {
						if (!componentByName(n))
							continue;
						json_t* a = json_object();
						json_object_set_new(a, "name", json_string(n.c_str()));
						json_object_set_new(a, key, json_real(v));
						ops.push_back({"updateComponent", a});
					}
					if (!ops.empty())
						runBatch(ops);
					pendingRebuild = true;
				};
				auto commonNum = [&](const std::vector<std::string>& names, const char* key, double fallback, double* valOut) {
					bool any = false, mixed = false;
					double first = fallback;
					for (const std::string& n : names) {
						json_t* c = componentByName(n);
						if (!c)
							continue;
						double v = getNum(c, key, fallback);
						if (!any) {
							first = v;
							any = true;
						}
						else if (std::fabs(v - first) > 1e-9)
							mixed = true;
					}
					*valOut = first;
					return any && !mixed;
				};
				auto commonStr = [&](const std::vector<std::string>& names, const char* key, std::string* out) {
					bool any = false, mixed = false;
					std::string first;
					for (const std::string& n : names) {
						json_t* c = componentByName(n);
						if (!c)
							continue;
						std::string v = getStr(c, key);
						if (!any) {
							first = v;
							any = true;
						}
						else if (v != first)
							mixed = true;
					}
					*out = first;
					return any && !mixed;
				};
				auto addMultiCheckAt = [&](float lx, float ly, float lw, const char* labelKey, const char* key,
				                           const std::vector<std::string>& names, bool defVal) {
					bool allTrue = true, allFalse = true;
					bool any = false;
					for (const std::string& n : names) {
						json_t* c = componentByName(n);
						if (!c)
							continue;
						any = true;
						bool v = getBoolVal(c, key, defVal);
						if (v) allFalse = false;
						else allTrue = false;
					}
					UiButton b;
					float tw = measureText(vg, tr(labelKey), 10.5f, 0);
					b.rect = math::Rect(lx, ly, std::min(lw, tw + 23.f), 20.f);
					b.text = tr(labelKey);
					b.style = 2;
					b.checked = any && allTrue;
					b.mixed = any && !allTrue && !allFalse;
					std::vector<std::string> namesCopy = names;
					std::string keyCopy = key;
					bool allTrueCopy = any && allTrue;
					b.onClick = [this, namesCopy, keyCopy, allTrueCopy]() {
						if (!design)
							return;
						bool target = !allTrueCopy;
						std::vector<std::pair<std::string, json_t*>> ops;
						for (const std::string& n : namesCopy) {
							if (!componentByName(n))
								continue;
							json_t* a = json_object();
							json_object_set_new(a, "name", json_string(n.c_str()));
							json_object_set_new(a, keyCopy.c_str(), json_boolean(target));
							ops.push_back({"updateComponent", a});
						}
						if (!ops.empty())
							runBatch(ops);
						pendingRebuild = true;
					};
					addButton(std::move(b));
				};

				std::vector<std::string> valueNames = namesFor([](const std::string& k) { return k != "label" && k != "image"; });
				std::vector<std::string> colorNames = namesFor([](const std::string& k) { return k != "image" && k != "filmstrip"; });
				std::vector<std::string> bgNames = colorNames;
				std::vector<std::string> opacityNames = namesFor([](const std::string& k) { return k == "image" || k == "filmstrip"; });
				if (!valueNames.empty() || !colorNames.empty() || !opacityNames.empty()) {
					addSection(y, "Designer.secAppearance");
					if (!valueNames.empty()) {
						double base = 0.5;
						bool same = commonNum(valueNames, "value", 0.5, &base);
						addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.value", base, 0.05, 0.0, 1.0,
							[applyMultiNum, valueNames](double v) { applyMultiNum(valueNames, "value", v); }, same ? "" : "—");
						y += 28.f;
					}
					if (!colorNames.empty()) {
						std::string base;
						bool same = commonStr(colorNames, "color", &base);
						addColorRow(ix + labelInset, y, labelW, fieldW, "Designer.color", same ? base : "",
							[this, colorNames]() { openMultiColorPicker("color", colorNames); }, same ? "" : "—");
						y += 28.f;
					}
					if (!bgNames.empty()) {
						std::string base;
						bool same = commonStr(bgNames, "background", &base);
						addColorRow(ix + labelInset, y, labelW, fieldW, "Designer.background", same ? base : "",
							[this, bgNames]() { openMultiColorPicker("background", bgNames); }, same ? "" : "—");
						y += 28.f;
					}
					if (!opacityNames.empty()) {
						double base = 1.0;
						bool same = commonNum(opacityNames, "opacity", 1.0, &base);
						addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.opacity", base, 0.1, 0.0, 1.0,
							[applyMultiNum, opacityNames](double v) { applyMultiNum(opacityNames, "opacity", v); }, same ? "" : "—");
						y += 28.f;
					}
				}

				std::vector<std::string> sliderNames = namesFor([](const std::string& k) { return k == "slider"; });
				std::vector<std::string> imageNames = opacityNames;
				addSection(y, "Designer.secInteraction");
				{
					struct MFlag {
						const char* labelKey;
						const char* key;
						std::vector<std::string> names;
						bool defVal;
					};
					std::vector<MFlag> flags;
					if (!editableNames.empty()) {
						flags.push_back({"Designer.visible", "visible", editableNames, true});
						flags.push_back({"Designer.enabled", "enabled", editableNames, true});
					}
					if (!allNames.empty())
						flags.push_back({"Designer.locked", "locked", allNames, false});
					if (!sliderNames.empty())
						flags.push_back({"Designer.horizontal", "horizontal", sliderNames, false});
					if (!imageNames.empty())
						flags.push_back({"Designer.invert", "invert", imageNames, false});
					float colW = contentW * 0.5f;
					int drawn = 0;
					for (const MFlag& f : flags) {
						float fx = ix + labelInset + (float) (drawn % 2) * colW;
						float fy = y + (float) (drawn / 2) * 23.f;
						addMultiCheckAt(fx, fy, colW, f.labelKey, f.key, f.names, f.defVal);
						drawn++;
					}
					y += (float) ((drawn + 1) / 2) * 23.f + 6.f;
				}

				bool prevCull = cullingInspector;
				cullingInspector = false;
				float delY = inspectorRect.pos.y + inspectorRect.size.y - 40.f;
				UiButton del;
				del.rect = math::Rect(ix + labelInset, delY, contentW, 26.f);
				del.text = string::f(tr("Designer.deleteSelectionCount").c_str(), editableCount);
				del.style = 3;
				del.enabled = editableCount > 0;
				del.onClick = [this]() { deleteSelection(); };
				addButton(std::move(del));
				cullingInspector = prevCull;
				return;
			}

			// Single-selection inspector
			std::string compName = getStr(comp, "name");
			std::string kind = getStr(comp, "kind");
			addLabel(kindDisplayName(kind), ix + labelInset, y + 11.f, 11.f, 6, 0, 2);
			addLabel(ellipsizeText(vg, compName, 10.f, 120.f, 0), ix + inspectorRect.size.x - labelInset, y + 11.f, 10.f, 1, 2, 0);
			y += 24.f;
			addAlignToolbar(y);

			// Layout section: label, X/Y pair, size fields
			addSection(y, "Designer.secLayout");
			addLabel(tr("Designer.label"), ix + labelInset, y + 12.f, 10.f, 1, 0, 0);
			addFieldAt(math::Rect(fieldX, y, fieldW, 24.f), getStr(comp, "label"), "",
			           [this, compName](const std::string& text) {
				           if (!design) return;
				           json_t* args = json_object();
				           json_object_set_new(args, "name", json_string(compName.c_str()));
				           json_object_set_new(args, "label", json_string(text.c_str()));
				           runOp("updateComponent", args);
				           json_decref(args);
				           });
			y += 28.f;
			auto setCompX = [setCompNum, compName](double v) { setCompNum(compName, "x", v); };
			auto setCompY = [setCompNum, compName](double v) { setCompNum(compName, "y", v); };
			addStepperPair(ix + labelInset, y, contentW, "X", getNum(comp, "x", 0.0), 1.0, -100000.0, 100000.0, setCompX,
				"Y", getNum(comp, "y", 0.0), 1.0, -100000.0, 100000.0, setCompY);
			y += 28.f;
			if (kind == "knob" || kind == "led") {
				double r = std::min(getNum(comp, "w", 20.0), getNum(comp, "h", 20.0)) * 0.5;
				addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.radius", r, 1.0, kind == "knob" ? 3.0 : 2.0, kind == "knob" ? 200.0 : 100.0,
					[setCompNum, compName](double v) { setCompNum(compName, "radius", v); });
				y += 28.f;
			}
			else if (kind == "label") {
				addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.fontSize", getNum(comp, "fontSize", 11.0), 1.0, 4.0, 128.0,
					[setCompNum, compName](double v) { setCompNum(compName, "fontSize", v); });
				y += 28.f;
			}
			else {
				auto setCompW = [setCompNum, compName](double v) { setCompNum(compName, "w", v); };
				auto setCompH = [setCompNum, compName](double v) { setCompNum(compName, "h", v); };
				addStepperPair(ix + labelInset, y, contentW, "W", getNum(comp, "w", 20.0), 1.0, 1.0, 4096.0, setCompW,
					"H", getNum(comp, "h", 20.0), 1.0, 1.0, 4096.0, setCompH);
				y += 28.f;
			}

			if (isAudioKindStr(kind)) {
				addSection(y, "Designer.secAudio");
				std::string srcName = getStr(comp, "source");
				std::string srcDisplay = srcName.empty() ? tr("Designer.none") : srcName;
				json_t* audioSources = json_object_get(design, "audioSources");
				if (audioSources && json_is_array(audioSources)) {
					size_t i; json_t* a;
					json_array_foreach(audioSources, i, a) {
						if (json_is_object(a) && getStr(a, "name") == srcName) {
							std::string pl = getStr(a, "portName");
							if (!pl.empty())
								srcDisplay = srcName + " · " + pl;
							if (getNum(a, "moduleId", 0.0) <= 0.0)
								srcDisplay += " (" + tr("Designer.audio.unbound") + ")";
							break;
						}
					}
				}
				addPickerRow(ix + labelInset, y, labelW, fieldW, "Designer.audio.source", srcDisplay,
					[this, compName]() { openAudioSourcePicker(compName); }, "chevron-down");
				y += 28.f;
				if (kind == "spectrum" || kind == "spectrogram") {
					addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.audio.fft", getNum(comp, "fftSize", 2048), 1.0, 1024.0, 16384.0,
						[setCompNum, compName](double v) { setCompNum(compName, "fftSize", v); });
					y += 28.f;
					addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.audio.smoothing", getNum(comp, "smoothing", 0.5), 0.05, 0.0, 0.95,
						[setCompNum, compName](double v) { setCompNum(compName, "smoothing", v); });
					y += 28.f;
				}
				if (kind == "spectrum") {
					addLabel(tr("Designer.audio.scale"), ix + labelInset, y + 12.f, 10.f, 1, 0, 0);
					addFieldAt(math::Rect(fieldX, y, fieldW, 24.f), getStr(comp, "scale", "log"), "",
					           [this, compName](const std::string& text) {
						           json_t* args = json_object();
						           json_object_set_new(args, "name", json_string(compName.c_str()));
						           json_object_set_new(args, "scale", json_string(text.c_str()));
						           runOp("updateComponent", args);
						           json_decref(args);
						           });
					y += 28.f;
				}
				if (kind == "oscilloscope" || kind == "waveform") {
					addLabel(tr("Designer.audio.trigger"), ix + labelInset, y + 12.f, 10.f, 1, 0, 0);
					addFieldAt(math::Rect(fieldX, y, fieldW, 24.f), getStr(comp, "trigger", "free"), "",
					           [this, compName](const std::string& text) {
						           json_t* args = json_object();
						           json_object_set_new(args, "name", json_string(compName.c_str()));
						           json_object_set_new(args, "trigger", json_string(text.c_str()));
						           runOp("updateComponent", args);
						           json_decref(args);
						           });
					y += 28.f;
				}
				if (kind == "oscilloscope") {
					addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.audio.cycles", getNum(comp, "cycles", 2), 1.0, 1.0, 8.0,
						[setCompNum, compName](double v) { setCompNum(compName, "cycles", v); });
					y += 28.f;
				}
				if (kind == "spectrogram") {
					addLabel(tr("Designer.audio.orientation"), ix + labelInset, y + 12.f, 10.f, 1, 0, 0);
					addFieldAt(math::Rect(fieldX, y, fieldW, 24.f), getStr(comp, "orientation", "horizontal"), "",
					           [this, compName](const std::string& text) {
						           json_t* args = json_object();
						           json_object_set_new(args, "name", json_string(compName.c_str()));
						           json_object_set_new(args, "orientation", json_string(text.c_str()));
						           runOp("updateComponent", args);
						           json_decref(args);
						           });
					y += 28.f;
					addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.audio.columns", getNum(comp, "historyColumns", 128), 8.0, 16.0, 256.0,
						[setCompNum, compName](double v) { setCompNum(compName, "historyColumns", v); });
					y += 28.f;
				}
				if (kind == "vu") {
					addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.audio.calDb", getNum(comp, "calDb", 0), 1.0, -60.0, 24.0,
						[setCompNum, compName](double v) { setCompNum(compName, "calDb", v); });
					y += 28.f;
				}
			}

			// Appearance section: value, colors, image/filmstrip fields
			if (kind != "label") {
				addSection(y, "Designer.secAppearance");
				if (kind != "image" && !isAudioKindStr(kind)) {
					addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.value", getNum(comp, "value", 0.5), 0.05, 0.0, 1.0,
						[setCompNum, compName](double v) { setCompNum(compName, "value", v); });
					y += 28.f;
				}
				if (kind != "meter" && kind != "led" && kind != "image" && kind != "filmstrip") {
					addColorRow(ix + labelInset, y, labelW, fieldW, "Designer.color", getStr(comp, "color"),
						[this, compName]() { openColorPicker(false, "color", compName); });
					y += 28.f;
				}
				if (kind != "led" && kind != "image" && kind != "filmstrip") {
					addColorRow(ix + labelInset, y, labelW, fieldW, "Designer.background", getStr(comp, "background"),
						[this, compName]() { openColorPicker(false, "background", compName); });
					y += 28.f;
				}
				if (kind == "image" || kind == "filmstrip") {
					addPickerRow(ix + labelInset, y, labelW, fieldW, "Designer.asset", getStr(comp, "asset"),
						[this, compName]() { openAssetPicker(compName); }, "image");
					y += 28.f;
					std::string fitStr = getStr(comp, "fit", "stretch");
					addPickerRow(ix + labelInset, y, labelW, fieldW, "Designer.fit", fitStr,
						[this, compName, fitStr]() { openFitPicker(compName, fitStr); }, "chevron-down");
					y += 28.f;
					addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.opacity", getNum(comp, "opacity", 1.0), 0.1, 0.0, 1.0,
						[setCompNum, compName](double v) { setCompNum(compName, "opacity", v); });
					y += 28.f;
					if (kind == "filmstrip") {
						std::string behavior = getStr(comp, "behavior", "static");
						addPickerRow(ix + labelInset, y, labelW, fieldW, "Designer.behavior", behavior,
							[this, compName, behavior]() { openBehaviorPicker(compName, behavior); }, "chevron-down");
						y += 28.f;
						addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.frames", getNum(comp, "frames", 1), 1.0, 1.0, 256.0,
							[setCompNum, compName](double v) { setCompNum(compName, "frames", v); });
						y += 28.f;
						addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.columns", getNum(comp, "columns", 1), 1.0, 1.0, 256.0,
							[setCompNum, compName](double v) { setCompNum(compName, "columns", v); });
						y += 28.f;
						addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.rows", getNum(comp, "rows", 1), 1.0, 1.0, 256.0,
							[setCompNum, compName](double v) { setCompNum(compName, "rows", v); });
						y += 28.f;
						addCompCheck(y, ix + labelInset, contentW, "Designer.invert", "invert", getBoolVal(comp, "invert", false), compName);
					}
				}
			}

			// Interaction section: visibility/flags in a 2-column grid, then targets
			addSection(y, "Designer.secInteraction");
			{
				struct Flag {
					const char* key;
					const char* label;
					bool checked;
				};
				std::vector<Flag> flags;
				if (kind == "image" || kind == "filmstrip") {
					flags.push_back({"visible", "Designer.visible", getBoolVal(comp, "visible", true)});
					flags.push_back({"locked", "Designer.locked", getBoolVal(comp, "locked", false)});
				}
				else {
					flags.push_back({"visible", "Designer.visible", getBoolVal(comp, "visible", true)});
					flags.push_back({"enabled", "Designer.enabled", getBoolVal(comp, "enabled", true)});
					flags.push_back({"locked", "Designer.locked", getBoolVal(comp, "locked", false)});
					if (kind == "slider")
						flags.push_back({"horizontal", "Designer.horizontal", getBoolVal(comp, "horizontal", false)});
				}
				float colW = contentW * 0.5f;
				for (size_t i = 0; i < flags.size(); i++) {
					float fx = ix + labelInset + (float) (i % 2) * colW;
					float fy = y + (float) (i / 2) * 23.f;
					addCompCheckAt(fx, fy, colW, flags[i].label, flags[i].key, flags[i].checked, compName);
				}
				y += (float) ((flags.size() + 1) / 2) * 23.f + 6.f;
			}
			if (kind != "label" && kind != "custom" && kind != "image" && !isAudioKindStr(kind)) {
				addPickerRow(ix + labelInset, y, labelW, fieldW, "Designer.macro", getStr(comp, "macro").empty() ? tr("Designer.none") : getStr(comp, "macro"),
					[this, compName]() { openMacroPicker(compName); }, "chevron-down");
				y += 28.f;
			}
			if (kind == "button" || kind == "toggle" || (kind == "filmstrip" && (getStr(comp, "behavior") == "button" || getStr(comp, "behavior") == "toggle"))) {
				addPickerRow(ix + labelInset, y, labelW, fieldW, "Designer.viewTarget", getStr(comp, "viewTarget").empty() ? tr("Designer.none") : getStr(comp, "viewTarget"),
					[this, compName]() { openViewTargetPicker(compName); }, "chevron-down");
				y += 28.f;
			}
			if (kind != "label" && kind != "custom" && kind != "image" && !isAudioKindStr(kind)) {
				addPickerRow(ix + labelInset, y, labelW, fieldW, "Designer.moveToView", currentViewName(),
					[this, compName]() { openMoveViewPicker(compName); }, "chevron-down");
				y += 28.f;
			}

			// Bindings section
			if (kind != "label" && kind != "custom" && kind != "image" && !isAudioKindStr(kind)) {
				addSection(y, "Designer.secBindings");
				addBindingRows(ix + labelInset, y, contentW, "component", compName, comp, true, false);
			}
			// Delete component button pinned at bottom (not culled)
			bool prevCull = cullingInspector;
			cullingInspector = false;
			float delY = inspectorRect.pos.y + inspectorRect.size.y - 40.f;
			UiButton del;
			del.rect = math::Rect(ix + labelInset, delY, contentW, 26.f);
			del.text = tr("Designer.deleteComponent");
			del.style = 3;
			del.onClick = [this, compName]() {
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(compName.c_str()));
				runOp("removeComponent", args, NULL, true);
				json_decref(args);
				clearSelection();
			};
			addButton(std::move(del));
			cullingInspector = prevCull;
			return;
		}

		if (inspectorTab == 1) {
			json_t* macros = macrosArray();
			float y = contentTop;
			UiButton addM;
			addM.rect = math::Rect(ix + labelInset, y, inspectorRect.size.x - 24.f, 24.f);
			addM.text = tr("Designer.addMacro");
			addM.style = 1;
			addM.onClick = [this]() {
				json_t* args = json_object();
				json_t* res = NULL;
				if (runOp("addMacro", args, &res, true)) {
					json_t* macros2 = macrosArray();
					if (macros2)
						selectedMacro = (int) json_array_size(macros2) - 1;
				}
				if (res) json_decref(res);
				json_decref(args);
				pendingRebuild = true;
			};
			addButton(addM);
			DropZone dzNew;
			dzNew.kind = 2;
			dzNew.rect = addM.rect;
			dropZones.push_back(dzNew);
			y += 30.f;
			int count = macros && json_is_array(macros) ? (int) json_array_size(macros) : 0;
			if (count == 0) {
				addLabel(tr("Designer.dropNewMacro"), ix + inspectorRect.size.x * 0.5f, y + 14.f, 9.5f, 1, 1, 1);
				y += 28.f;
			}
			for (int i = 0; i < count; i++) {
				json_t* m = json_array_get(macros, (size_t) i);
				if (!json_is_object(m))
					continue;
				std::string name = getStr(m, "name");
				UiButton b;
				b.rect = math::Rect(ix + labelInset, y, inspectorRect.size.x - 24.f, 22.f);
				b.text = name + "   " + fmtNum(getNum(m, "value", 0.5));
				b.style = 8;
				b.active = selectedMacro == i;
				b.dragType = "macro";
				b.dragValue = name;
				b.onClick = [this, i]() { selectedMacro = i; pendingRebuild = true; };
				addButton(std::move(b));
				DropZone dz;
				dz.kind = 1;
				dz.rect = math::Rect(ix + labelInset, y, inspectorRect.size.x - 24.f, 22.f);
				dz.name = name;
				dropZones.push_back(dz);
				y += 25.f;
			}
			if (selectedMacro >= count)
				selectedMacro = count - 1;
			json_t* m = selectedMacroJson();
			if (!m)
				return;
			std::string macroName = getStr(m, "name");
			y += 4.f;
			addLabel(tr("Designer.macroName"), ix + labelInset, y + 11.f, 9.5f, 1, 0, 1);
			addFieldAt(math::Rect(fieldX, y, fieldW, 22.f), macroName, tr("Designer.macroName"),
			           [this, macroName](const std::string& text) {
				           if (!design || text.empty()) return;
				           json_t* args = json_object();
				           json_object_set_new(args, "name", json_string(macroName.c_str()));
				           json_object_set_new(args, "newName", json_string(text.c_str()));
				           runOp("updateMacro", args, NULL, true);
				           json_decref(args);
			           });
			y += 28.f;
			addStepperRow(ix + labelInset, y, labelW, fieldW, "Designer.macroValue", getNum(m, "value", 0.5), 0.05, 0.0, 1.0,
				[setMacroVal, macroName](double v) { setMacroVal(macroName, v); });
			y += 28.f;
			addBindingRows(ix + labelInset, y, inspectorRect.size.x - 24.f, "macro", macroName, m, true);
			bool prevCull = cullingInspector;
			cullingInspector = false;
			float delY = inspectorRect.pos.y + inspectorRect.size.y - 40.f;
			UiButton del;
			del.rect = math::Rect(ix + labelInset, delY, inspectorRect.size.x - 28.f, 26.f);
			del.text = tr("Designer.deleteMacro");
			del.style = 3;
			del.onClick = [this, macroName]() {
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(macroName.c_str()));
				runOp("removeMacro", args, NULL, true);
				selectedMacro = -1;
				json_decref(args);
			};
			addButton(std::move(del));
			cullingInspector = prevCull;
			return;
		}

		// Views tab
		{
			float y = contentTop;
			UiButton addV;
			addV.rect = math::Rect(ix + labelInset, y, inspectorRect.size.x - 24.f, 24.f);
			addV.text = tr("Designer.addView");
			addV.style = 1;
			addV.onClick = [this]() {
				std::string name = uniqueViewName();
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(name.c_str()));
				json_t* res = NULL;
				if (runOp("addView", args, &res, true)) {
					json_t* views = design ? json_object_get(design, "views") : NULL;
					if (views && json_is_array(views))
						editView = (int) json_array_size(views) - 1;
					clearSelection();
				}
				if (res) json_decref(res);
				json_decref(args);
				pendingRebuild = true;
			};
			addButton(std::move(addV));
			y += 30.f;
			json_t* views = design ? json_object_get(design, "views") : NULL;
			int vcount = views && json_is_array(views) ? (int) json_array_size(views) : 0;
			for (int i = 0; i < vcount; i++) {
				json_t* v = json_array_get(views, (size_t) i);
				UiButton b;
				b.rect = math::Rect(ix + labelInset, y, inspectorRect.size.x - 24.f, 22.f);
				b.text = getStr(v, "name");
				b.style = 8;
				b.active = editView == i;
				b.onClick = [this, i]() {
					editView = i;
					clearSelection();
					pendingRebuild = true;
				};
				addButton(std::move(b));
				y += 25.f;
			}
			json_t* v = currentView();
			if (v) {
				std::string viewName = getStr(v, "name");
				y += 4.f;
				addLabel(tr("Designer.viewName"), ix + labelInset, y + 11.f, 9.5f, 1, 0, 1);
				addFieldAt(math::Rect(fieldX, y, fieldW, 22.f), viewName, tr("Designer.viewName"),
				           [this, viewName](const std::string& text) {
					           if (!design || text.empty()) return;
					           json_t* args = json_object();
					           json_object_set_new(args, "name", json_string(viewName.c_str()));
					           json_object_set_new(args, "newName", json_string(text.c_str()));
					           runOp("renameView", args, NULL, true);
					           json_decref(args);
				           });
				y += 28.f;
				UiButton dup;
				dup.rect = math::Rect(ix + labelInset, y, (inspectorRect.size.x - 28.f) * 0.5f, 24.f);
				dup.text = tr("Designer.duplicateView");
				dup.style = 1;
				dup.onClick = [this, viewName]() {
					json_t* args = json_object();
					json_object_set_new(args, "name", json_string(viewName.c_str()));
					json_t* res = NULL;
					if (runOp("duplicateView", args, &res, true)) {
						json_t* views2 = design ? json_object_get(design, "views") : NULL;
						if (views2 && json_is_array(views2))
							editView = (int) json_array_size(views2) - 1;
						clearSelection();
					}
					if (res) json_decref(res);
					json_decref(args);
					pendingRebuild = true;
				};
				addButton(std::move(dup));
				UiButton up;
				up.rect = math::Rect(dup.rect.pos.x + dup.rect.size.x + 4.f, y, (inspectorRect.size.x - 28.f) * 0.25f, 24.f);
				up.icon = "chevron-down";
				up.style = 5;
				up.text = "";
				up.onClick = [this, viewName]() {
					json_t* views2 = design ? json_object_get(design, "views") : NULL;
					int idx = editView;
					if (!views2 || !json_is_array(views2) || idx <= 0)
						return;
					json_t* args = json_object();
					json_object_set_new(args, "name", json_string(viewName.c_str()));
					json_object_set_new(args, "index", json_integer(idx - 1));
					runOp("moveView", args, NULL, true);
					json_decref(args);
					editView = idx - 1;
					pendingRebuild = true;
				};
				addButton(std::move(up));
				UiButton down;
				down.rect = math::Rect(up.rect.pos.x + up.rect.size.x + 4.f, y, (inspectorRect.size.x - 28.f) * 0.25f, 24.f);
				down.icon = "chevron-right";
				down.style = 5;
				down.text = "";
				down.onClick = [this, viewName]() {
					json_t* views2 = design ? json_object_get(design, "views") : NULL;
					int idx = editView;
					if (!views2 || !json_is_array(views2) || idx < 0 || idx + 1 >= (int) json_array_size(views2))
						return;
					json_t* args = json_object();
					json_object_set_new(args, "name", json_string(viewName.c_str()));
					json_object_set_new(args, "index", json_integer(idx + 1));
					runOp("moveView", args, NULL, true);
					json_decref(args);
					editView = idx + 1;
					pendingRebuild = true;
				};
				addButton(std::move(down));
				y += 30.f;
			}
			bool prevCull = cullingInspector;
			cullingInspector = false;
			float delY = inspectorRect.pos.y + inspectorRect.size.y - 40.f;
			UiButton del;
			del.rect = math::Rect(ix + labelInset, delY, inspectorRect.size.x - 28.f, 26.f);
			del.text = tr("Designer.deleteView");
			del.style = 3;
			del.enabled = vcount > 1;
			del.onClick = [this]() {
				std::string vn = currentViewName();
				if (vn.empty())
					return;
				json_t* args = json_object();
				json_object_set_new(args, "name", json_string(vn.c_str()));
				if (runOp("removeView", args, NULL, true)) {
					json_t* views2 = design ? json_object_get(design, "views") : NULL;
					if (views2 && json_is_array(views2)) {
						editView = std::max(0, std::min(editView, (int) json_array_size(views2) - 1));
					}
					clearSelection();
				}
				json_decref(args);
				pendingRebuild = true;
			};
			addButton(std::move(del));
			cullingInspector = prevCull;
		}
		};

		// One-pass inspector layout: build all content once (tagged for clipping/scroll),
		// measure total height, then shift it to the clamped scroll offset.
		float desiredScroll = inspectorScroll;
		contentTop = iy + 44.f;
		cullingInspector = true;
		inspectorContentMaxY = contentTop;
		buildInspectorBody();
		float contentBottomY = inspectorContentMaxY;
		float viewBottom = inspectorRect.pos.y + inspectorRect.size.y - 50.f;
		inspectorMaxScroll = std::max(0.f, contentBottomY + 8.f - viewBottom);
		inspectorScroll = std::max(0.f, std::min(desiredScroll, inspectorMaxScroll));
		cullingInspector = false;
		cullTop = iy + 34.f;
		cullBottom = viewBottom;
		if (inspectorScroll > 0.f)
			shiftInspectorContent(-inspectorScroll);
		updateFieldVisibility();

		// Restore focus/text if the same field still exists in the same context.
		std::string newContext = inspectorContext();
		if (oldFocusedWasFocused && oldContext == newContext && oldFieldCount == fields.size() &&
		    oldFocusedIndex < fields.size()) {
			DesignField* nf = fields[oldFocusedIndex];
			bool sameValue = nf && (committedFocus ? (nf->text == oldFocusedText)
			                                       : (nf->committed == oldFocusedCommitted));
			if (nf && sameValue && nf->placeholder == oldFocusedPlaceholder) {
				if (!committedFocus) {
					nf->text = oldFocusedText;
					nf->committed = oldFocusedCommitted;
				}
				int textLen = (int) nf->text.size();
				nf->cursor = std::max(0, std::min(textLen, oldFocusedCursor));
				nf->selection = std::max(0, std::min(textLen, oldFocusedSelection));
				if (APP && APP->event)
					APP->event->setSelectedWidget(nf);
				updateFieldVisibility();
			}
		}
		lastBuiltDesign = design;
		if (committedFocus && lastError.empty())
			pendingRebuild = false;
	}

	void step() override {
		flushDesignClipboardPersist(currentScene());
		if (!designerActiveForWidget(this))
			return;
		if (APP && APP->event && !APP->event->selectedWidget)
			APP->event->setSelectedWidget(this);
		if (!targetInfo()) {
			panelDesignerClose();
			return;
		}
		syncFromStored();
		if (pendingScriptRedirect) {
			pendingScriptRedirect = false;
			bool pres = presentation;
			int64_t id = subpatchId;
			panelDesignerClose();
			scriptPanelOpenPanelSource(pres, id);
			return;
		}
		if (std::fabs(box.size.x - lastBoxW) > 0.5f || std::fabs(box.size.y - lastBoxH) > 0.5f)
			pendingRebuild = true;
		if (pendingRebuild && box.size.x > 0.f && box.size.y > 0.f) {
			pendingRebuild = false;
			rebuildUi();
		}
		// Update field positions? rebuild handles all layout changes.
		Widget::step();
	}

	void drawButton(NVGcontext* vg, const UiButton& b, bool hovered) {
		float x = b.rect.pos.x, y = b.rect.pos.y, w = b.rect.size.x, h = b.rect.size.y;
		float r = 5.f;
		NVGcolor fg = figma::text;
		NVGcolor bg = figma::field;
		NVGcolor stroke = nvgRGBA(0, 0, 0, 0);
		float strokeW = 0.f;
		bool drawBg = true;
		int align = 0; // 0 center, 1 left
		int textWeight = 0;
		auto fitted = [&](float maxW, float size, int weight) -> const std::string& {
			if (b.fittedMaxW != maxW || b.fittedSize != size || b.fittedWeight != weight) {
				b.fittedText = ellipsizeText(vg, b.text, size, maxW, weight);
				b.fittedMaxW = maxW;
				b.fittedSize = size;
				b.fittedWeight = weight;
			}
			return b.fittedText;
		};
		if (!b.enabled)
			fg = alpha(figma::muted, 0.45f);
		if (b.style == 1) {
			bg = !b.enabled ? alpha(figma::accent, 0.35f) : (hovered ? figma::accentHover : figma::accent);
			fg = b.enabled ? figma::accentText : alpha(figma::accentText, 0.55f);
			textWeight = 1;
		}
		else if (b.style == 2) {
			fg = b.enabled ? figma::text : alpha(figma::muted, 0.5f);
			drawRoundRect(vg, x + 1.f, y + h * 0.5f - 6.f, 12.f, 12.f, 3.f,
				b.checked ? figma::accent : (hovered ? figma::fieldHover : figma::field),
				b.checked || b.mixed ? figma::accent : figma::border, 1.f);
			if (b.checked)
				ui::drawIcon(vg, "check", math::Vec(x + 2.5f, y + h * 0.5f - 4.5f), 9.f, figma::accentText);
			else if (b.mixed)
				drawRoundRect(vg, x + 4.f, y + h * 0.5f - 1.f, 6.f, 2.f, 1.f, figma::accent);
			drawText(vg, fitted(w - 20.f, 10.5f, 0), x + 19.f, y + h * 0.5f + 0.5f, 10.5f, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0);
			return;
		}
		else if (b.style == 3) {
			bg = hovered ? alpha(figma::danger, 0.22f) : figma::field;
			fg = b.enabled ? figma::danger : alpha(figma::danger, 0.45f);
		}
		else if (b.style == 4) {
			// Underline tab (Design style)
			fg = b.active ? figma::text : (hovered ? figma::text : figma::secondary);
			if (hovered && !b.active)
				drawRoundRect(vg, x + 2.f, y + 2.f, w - 4.f, h - 4.f, 4.f, alpha(figma::field, 0.55f));
			if (b.active)
				drawRoundRect(vg, x + w * 0.5f - std::min(28.f, w * 0.35f), y + h - 2.5f, std::min(56.f, w * 0.7f), 2.f, 1.f, figma::text);
			drawText(vg, fitted(w - 8.f, 10.5f, b.active ? 1 : 0), x + w * 0.5f, y + h * 0.5f + 0.5f, 10.5f, fg,
				NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, b.active ? 1 : 0);
			return;
		}
		else if (b.style == 5) {
			if (b.active || hovered)
				drawRoundRect(vg, x, y, w, h, r, b.active ? alpha(figma::accent, 0.22f) : alpha(figma::field, hovered ? 0.9f : 0.5f));
			fg = !b.enabled ? alpha(figma::muted, 0.4f) : (b.active ? figma::accent : figma::text);
			if (!b.glyph.empty()) {
				drawKindGlyph(vg, b.glyph, math::Vec(x + w * 0.5f, y + h * 0.5f), std::min(w, h) * 0.74f, fg);
				return;
			}
			if (!b.icon.empty()) {
				if (b.text.empty()) {
					float isz = std::min(16.f, std::min(w, h) - 8.f);
					ui::drawIcon(vg, b.icon, math::Vec(x + (w - isz) * 0.5f, y + (h - isz) * 0.5f), isz, fg);
					return;
				}
			}
			else {
				drawText(vg, fitted(w - 4.f, 10.5f, 1), x + w * 0.5f, y + h * 0.5f + 0.5f, 10.5f, fg,
					NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
				return;
			}
		}
		else if (b.style == 7) {
			bg = b.active ? figma::accent : (hovered ? figma::fieldHover : alpha(figma::panel, 0.92f));
			fg = b.active ? figma::accentText : figma::secondary;
			if (!b.active) {
				stroke = figma::border;
				strokeW = 1.f;
			}
		}
		else if (b.style == 8) {
			bg = b.active ? alpha(figma::accent, 0.22f) : (hovered ? alpha(figma::field, 0.8f) : nvgRGBA(0, 0, 0, 0));
			fg = (b.active || hovered) ? figma::text : figma::secondary;
			align = 1;
			textWeight = b.active ? 1 : 0;
		}
		else if (b.style == 9) {
			// stepper +/- segment: transparent until hovered
			if (hovered)
				drawRoundRect(vg, x, y, w, h, 3.f, figma::fieldHover);
			fg = !b.enabled ? alpha(figma::muted, 0.35f) : (hovered ? figma::text : figma::secondary);
			drawText(vg, b.text, x + w * 0.5f, y + h * 0.5f + 0.5f, 12.f, fg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
			return;
		}
		else if (b.style == 10 || b.style == 11) {
			// value field: prefix left, value right (style 10 reserves room for +/- segments)
			bool stepper = (b.style == 10);
			if (stepper)
				bg = !b.enabled ? alpha(figma::field, 0.4f) : (hovered ? figma::fieldHover : figma::field);
			else
				bg = alpha(figma::field, 0.65f);
			drawRoundRect(vg, x, y, w, h, 4.f, bg);
			if (!b.prefix.empty())
				drawText(vg, b.prefix, x + 8.f, y + h * 0.5f + 0.5f, 9.5f, figma::muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			NVGcolor valueColor = stepper ? fg : figma::secondary;
			if (stepper && !b.prefix.empty()) {
				drawText(vg, fitted(w - 62.f, 10.5f, 1), x + w - 44.f, y + h * 0.5f + 0.5f, 10.5f, valueColor, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, 1);
			}
			else if (stepper) {
				drawText(vg, fitted(w - 54.f, 10.5f, 1), x + 8.f, y + h * 0.5f + 0.5f, 10.5f, valueColor, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			}
			else {
				drawText(vg, fitted(w - (b.prefix.empty() ? 16.f : 36.f), 10.5f, 1), x + w - 8.f, y + h * 0.5f + 0.5f, 10.5f, valueColor, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, 1);
			}
			return;
		}
		else {
			bg = !b.enabled ? alpha(figma::field, 0.4f) : (hovered ? figma::fieldHover : figma::field);
		}
		if (drawBg)
			drawRoundRect(vg, x, y, w, h, r, bg, stroke, strokeW);
		if (!b.swatchColor.empty()) {
			NVGcolor sw = nvgRGB(128, 128, 128);
			if (b.swatchColor[0] == '#')
				sw = color::fromHexString(b.swatchColor);
			drawRoundRect(vg, x + 5.f, y + (h - 14.f) * 0.5f, 14.f, 14.f, 3.f, sw, figma::border, 1.f);
			drawText(vg, fitted(w - 30.f, 10.f, 1), x + 25.f, y + h * 0.5f + 0.5f, 10.f, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			return;
		}
		if (!b.icon.empty()) {
			if (b.text.empty()) {
				float isz = std::min(16.f, std::min(w, h) - 8.f);
				ui::drawIcon(vg, b.icon, math::Vec(x + (w - isz) * 0.5f, y + (h - isz) * 0.5f), isz, fg);
				return;
			}
			if (b.icon == "chevron-down" || b.icon == "chevron-right") {
				drawText(vg, fitted(w - 30.f, 10.f, 1), x + 9.f, y + h * 0.5f + 0.5f, 10.f, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				ui::drawIcon(vg, b.icon, math::Vec(x + w - 18.f, y + (h - 10.f) * 0.5f), 10.f, figma::muted);
				return;
			}
			float tw = measureText(vg, b.text, 10.5f, 1);
			float combo = 12.f + 5.f + tw;
			float sx = x + std::max(6.f, (w - combo) * 0.5f);
			ui::drawIcon(vg, b.icon, math::Vec(sx, y + (h - 12.f) * 0.5f), 12.f, fg);
			drawText(vg, b.text, sx + 17.f, y + h * 0.5f + 0.5f, 10.5f, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			return;
		}
		if (align == 1)
			drawText(vg, fitted(w - 14.f, 10.5f, textWeight), x + 8.f, y + h * 0.5f + 0.5f, 10.5f, fg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, textWeight);
		else
			drawText(vg, fitted(w - 8.f, 10.5f, textWeight), x + w * 0.5f, y + h * 0.5f + 0.5f, 10.5f, fg, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, textWeight);
	}

	const std::vector<PreviewShape>& ensurePreviewShapes(int viewIndex, json_t* view, double cw, double ch) {
		if (viewIndex < 0)
			viewIndex = 0;
		if ((int) previewCaches.size() <= viewIndex)
			previewCaches.resize(viewIndex + 1);
		ViewPreviewCache& cache = previewCaches[viewIndex];
		if (cache.revision == designRevision && cache.cw == cw && cache.ch == ch)
			return cache.shapes;
		cache.revision = designRevision;
		cache.cw = cw;
		cache.ch = ch;
		cache.shapes.clear();
		if (!view || !json_is_object(view))
			return cache.shapes;
		json_t* comps = json_object_get(view, "components");
		if (!comps || !json_is_array(comps))
			return cache.shapes;
		size_t n = json_array_size(comps);
		cache.shapes.reserve(n);
		size_t i;
		json_t* c;
		json_array_foreach(comps, i, c) {
			if (!json_is_object(c) || !getBoolVal(c, "visible", true))
				continue;
			PreviewShape sh;
			sh.x = (float) getNum(c, "x", 0.0);
			sh.y = (float) getNum(c, "y", 0.0);
			sh.w = (float) getNum(c, "w", 0.0);
			sh.h = (float) getNum(c, "h", 0.0);
			if (jsonStrEquals(c, "kind", "label")) {
				sh.type = 1;
				double fs = getNum(c, "fontSize", 10.0);
				json_t* labelJ = json_object_get(c, "label");
				size_t labelLen = (labelJ && json_is_string(labelJ)) ? json_string_length(labelJ) : 0;
				sh.w = (float) (labelLen * fs * 0.5);
				sh.h = (float) (fs * 0.6);
			}
			else if (jsonStrEquals(c, "kind", "knob") || jsonStrEquals(c, "kind", "led")) {
				sh.type = 2;
			}
			else if (jsonStrEquals(c, "kind", "button") || jsonStrEquals(c, "kind", "toggle")) {
				sh.type = 3;
			}
			else if (jsonStrEquals(c, "kind", "image") || jsonStrEquals(c, "kind", "filmstrip")) {
				sh.type = jsonStrEquals(c, "kind", "image") ? 4 : 5;
			}
			else {
				sh.type = 0;
			}
			cache.shapes.push_back(sh);
		}
		return cache.shapes;
	}

	void drawViewPreview(NVGcontext* vg, math::Rect r, json_t* view, bool active, int viewIndex = 0) {
		drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 3.f, figma::canvas, active ? figma::accent : figma::border, active ? 1.5f : 1.f);
		if (!view || !json_is_object(view) || !design)
			return;
		double cw = presentation ? getNum(design, "canvasWidth", 1024.0) : std::max(1.0, getNum(design, "hp", 12) * 15.0);
		double ch = presentation ? getNum(design, "canvasHeight", 720.0) : 340.0;
		double pad = 3.0;
		double sc = std::min((r.size.x - pad * 2.0) / cw, (r.size.y - pad * 2.0) / ch);
		if (sc <= 0.0)
			return;
		double ox = r.pos.x + (r.size.x - cw * sc) * 0.5;
		double oy = r.pos.y + (r.size.y - ch * sc) * 0.5;
		nvgSave(vg);
		nvgIntersectScissor(vg, r.pos.x + 1.f, r.pos.y + 1.f, std::max(1.f, r.size.x - 2.f), std::max(1.f, r.size.y - 2.f));
		const std::vector<PreviewShape>& shapes = ensurePreviewShapes(viewIndex, view, cw, ch);
		for (const PreviewShape& sh : shapes) {
			double x = ox + sh.x * sc;
			double y = oy + sh.y * sc;
			double w = sh.w * sc;
			double h = sh.h * sc;
			if (sh.type == 1) {
				drawRoundRect(vg, x, y, std::max(4.0, w), std::max(1.5, h), 1.f, alpha(figma::secondary, 0.7f));
			}
			else if (sh.type == 2) {
				double rad = std::max(1.5, std::min(w, h) * 0.5);
				nvgBeginPath(vg);
				nvgCircle(vg, x + rad, y + rad, rad);
				nvgFillColor(vg, alpha(figma::accent, 0.85f));
				nvgFill(vg);
			}
			else if (sh.type == 3) {
				drawRoundRect(vg, x, y, std::max(2.0, w), std::max(2.0, h), 1.5f, alpha(figma::fieldHover, 0.9f), alpha(figma::border, 0.9f), 1.f);
			}
			else if (sh.type == 4 || sh.type == 5) {
				drawRoundRect(vg, x, y, std::max(2.0, w), std::max(2.0, h), 1.f,
					alpha(figma::secondary, sh.type == 4 ? 0.35f : 0.55f));
			}
			else {
				drawRoundRect(vg, x, y, std::max(2.0, w), std::max(2.0, h), 1.f, alpha(figma::field, 0.9f), alpha(figma::border, 0.9f), 1.f);
			}
		}
		nvgRestore(vg);
	}

	void drawViewsStrip(NVGcontext* vg) {
		// Pages panel in the left sidebar (Design-style page list with thumbnails)
		drawText(vg, tr("Designer.pages"), 12.f, viewsRect.pos.y + 17.f, 10.5f, figma::secondary, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 2);
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.f, viewsRect.pos.y + viewsRect.size.y + 1.f);
		nvgLineTo(vg, paletteW, viewsRect.pos.y + viewsRect.size.y + 1.f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, figma::separator);
		nvgStroke(vg);
		json_t* views = design ? json_object_get(design, "views") : NULL;
		math::Vec mouse = (APP && APP->scene) ? APP->scene->getMousePos() : math::Vec(-1.f, -1.f);
		for (const ViewCard& vc : viewCards) {
			json_t* vJ = (views && json_is_array(views) && vc.index < (int) json_array_size(views)) ? json_array_get(views, (size_t) vc.index) : NULL;
			bool active = editView == vc.index;
			bool hovered = vc.rect.contains(mouse);
			math::Rect r = vc.rect;
			if (active || hovered)
				drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 4.f, active ? alpha(figma::accent, 0.20f) : alpha(figma::field, 0.55f));
			float th = std::max(8.f, r.size.y - 8.f);
			float tw = std::max(12.f, std::min(r.size.x * 0.42f, th * 1.35f));
			math::Rect pr(r.pos.x + 4.f, r.pos.y + (r.size.y - th) * 0.5f, tw, th);
			drawViewPreview(vg, pr, vJ, active, vc.index);
			float nmMaxW = r.size.x - tw - 14.f;
			int nmWeight = active ? 1 : 0;
			if (vc.fittedMaxW != nmMaxW || vc.fittedWeight != nmWeight) {
				vc.fittedName = ellipsizeText(vg, vc.name, 10.5f, nmMaxW, nmWeight);
				vc.fittedMaxW = nmMaxW;
				vc.fittedWeight = nmWeight;
			}
			drawText(vg, vc.fittedName, pr.pos.x + pr.size.x + 6.f, r.pos.y + r.size.y * 0.5f + 0.5f, 10.5f,
				active ? figma::accent : figma::secondary, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, nmWeight);
		}
	}

	void drawOverview(NVGcontext* vg) {
		drawRoundRect(vg, viewportRect.pos.x, viewportRect.pos.y, viewportRect.size.x, viewportRect.size.y, 8.f, figma::canvas, nvgRGB(0x2e, 0x2e, 0x2e), 1.f);
		json_t* views = design ? json_object_get(design, "views") : NULL;
		int count = views && json_is_array(views) ? (int) json_array_size(views) : 0;
		if (count == 0) {
			overviewCards.clear();
			overviewLayoutCount = 0;
			return;
		}
		float gap = 10.f;
		int cols = std::max(1, (int) std::floor(viewportRect.size.x / 200.f));
		cols = std::min(cols, count);
		int rows = (count + cols - 1) / cols;
		float cardW = (viewportRect.size.x - gap * (cols + 1)) / cols;
		float cardH = std::min(175.f, (viewportRect.size.y - gap * (rows + 1)) / std::max(1, rows));
		cardH = std::max(84.f, cardH);
		bool layoutChanged = overviewLayoutRevision != designRevision || overviewLayoutCount != count ||
		                     overviewLayoutViewport.pos.x != viewportRect.pos.x || overviewLayoutViewport.pos.y != viewportRect.pos.y ||
		                     overviewLayoutViewport.size.x != viewportRect.size.x || overviewLayoutViewport.size.y != viewportRect.size.y;
		if (layoutChanged) {
			overviewLayoutRevision = designRevision;
			overviewLayoutCount = count;
			overviewLayoutViewport = viewportRect;
			overviewCards.clear();
			overviewCards.reserve(count);
			for (int i = 0; i < count; i++) {
				int col = i % cols;
				int row = i / cols;
				ViewCard vc;
				vc.rect = math::Rect(viewportRect.pos.x + gap + col * (cardW + gap), viewportRect.pos.y + gap + row * (cardH + gap), cardW, cardH);
				vc.index = i;
				vc.name = getStr(json_array_get(views, (size_t) i), "name");
				overviewCards.push_back(vc);
			}
		}
		nvgSave(vg);
		nvgIntersectScissor(vg, viewportRect.pos.x, viewportRect.pos.y, viewportRect.size.x, viewportRect.size.y);
		math::Vec mouse = (APP && APP->scene) ? APP->scene->getMousePos() : math::Vec(-1.f, -1.f);
		for (int i = 0; i < count && i < (int) overviewCards.size(); i++) {
			const ViewCard& vc = overviewCards[i];
			math::Rect r = vc.rect;
			bool active = editView == i;
			bool hovered = r.contains(mouse);
			drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 6.f, hovered ? figma::field : figma::panel,
				active ? figma::accent : figma::border, active ? 1.5f : 1.f);
			math::Rect preview(r.pos.x + 6.f, r.pos.y + 6.f, r.size.x - 12.f, r.size.y - 28.f);
			json_t* vJ = json_array_get(views, (size_t) i);
			drawViewPreview(vg, preview, vJ, active, i);
			float ovMaxW = r.size.x - 34.f;
			if (vc.fittedMaxW != ovMaxW || vc.fittedWeight != 1) {
				vc.fittedName = ellipsizeText(vg, vc.name, 10.5f, ovMaxW, 1);
				vc.fittedMaxW = ovMaxW;
				vc.fittedWeight = 1;
			}
			drawText(vg, vc.fittedName, r.pos.x + 7.f, r.pos.y + r.size.y - 12.f, 10.5f,
				active ? figma::accent : figma::text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			int ccount = 0;
			json_t* comps = json_object_get(vJ, "components");
			if (comps && json_is_array(comps))
				ccount = (int) json_array_size(comps);
			drawText(vg, std::to_string(ccount), r.pos.x + r.size.x - 7.f, r.pos.y + r.size.y - 12.f, 9.f, figma::muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, 0);
		}
		nvgRestore(vg);
	}

	void drawSourceRows(NVGcontext* vg) {
		for (const SourceRow& row : sourceRows) {
			bool selected = row.kind == 2 && isSelected(row.layerName);
			bool dropTarget = sourceDragKind == 2 && row.kind == 1 && row.rect.contains(sourceDragPos);
			float x = row.rect.pos.x, y = row.rect.pos.y, w = row.rect.size.x, h = row.rect.size.y;
			if (row.kind == 1) {
				drawRoundRect(vg, x, y, w, h, 4.f, dropTarget ? alpha(figma::accent, 0.20f) : alpha(figma::field, 0.55f),
					dropTarget ? figma::accent : nvgRGBA(0, 0, 0, 0), dropTarget ? 1.f : 0.f);
				float textW = w - 12.f;
				drawText(vg, ellipsizeText(vg, row.text, 10.f, textW, 1), x + 7.f, y + 8.f, 10.f, figma::text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				drawText(vg, ellipsizeText(vg, row.subtext, 8.f, textW, 0), x + 7.f, y + 17.f, 8.f, figma::muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0);
			}
			else {
				if (selected || dropTarget)
					drawRoundRect(vg, x - 4.f, y, w + 44.f, h, 4.f, selected ? alpha(figma::accent, 0.22f) : alpha(figma::accent, 0.12f));
				// layer kind glyph + name
				drawKindGlyph(vg, row.subtext, math::Vec(x + 9.f, y + h * 0.5f), 15.f, selected ? figma::accent : figma::secondary);
				drawText(vg, ellipsizeText(vg, row.text, 10.5f, std::max(20.f, w - 22.f), selected ? 1 : 0), x + 22.f, y + h * 0.5f + 0.5f, 10.5f,
					selected ? figma::text : figma::secondary, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, selected ? 1 : 0);
			}
		}
	}

	void drawGridOverlay(NVGcontext* vg) {
		if (!settings::designerShowGrid || !design || promptReplace || scriptAuthored)
			return;
		double g = std::max(2, settings::designerGridSize);
		double localStep = g * ds * viewScale;
		int mult = 1;
		while (localStep * mult < 5.0 && mult < 1024)
			mult *= 2;
		double step = g * mult;
		nvgSave(vg);
		nvgIntersectScissor(vg, viewportRect.pos.x, viewportRect.pos.y, viewportRect.size.x, viewportRect.size.y);
		// Batch grid lines into four paths (vertical/horizontal, major/minor).
		for (int orientation = 0; orientation < 2; orientation++) {
			for (int majorPass = 0; majorPass < 2; majorPass++) {
				bool any = false;
				nvgBeginPath(vg);
				if (orientation == 0) {
					for (double x = 0.0; x <= designW + 0.001; x += step) {
						bool major = ((int) std::lround(x / g)) % 4 == 0;
						if (major != (majorPass == 1))
							continue;
						math::Vec a = logicalToLocal(x, 0.0);
						math::Vec b = logicalToLocal(x, designH);
						nvgMoveTo(vg, a.x, a.y);
						nvgLineTo(vg, b.x, b.y);
						any = true;
					}
				}
				else {
					for (double y = 0.0; y <= designH + 0.001; y += step) {
						bool major = ((int) std::lround(y / g)) % 4 == 0;
						if (major != (majorPass == 1))
							continue;
						math::Vec a = logicalToLocal(0.0, y);
						math::Vec b = logicalToLocal(designW, y);
						nvgMoveTo(vg, a.x, a.y);
						nvgLineTo(vg, b.x, b.y);
						any = true;
					}
				}
				if (!any)
					continue;
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, majorPass == 1 ? nvgRGBAf(1.f, 1.f, 1.f, 0.09f) : nvgRGBAf(1.f, 1.f, 1.f, 0.04f));
				nvgStroke(vg);
			}
		}
		nvgRestore(vg);
	}

	void drawDragGhost(NVGcontext* vg) {
		if (!sourceDragActive)
			return;
		// Highlight target
		bool hasRect = false;
		math::Rect hr;
		int vIdx = -1;
		if (viewCardAt(sourceDragPos, &vIdx, false)) {
			for (const ViewCard& vc : viewCards) {
				if (vc.index == vIdx) {
					hr = vc.rect;
					hasRect = true;
					break;
				}
			}
		}
		else if (viewCardAt(sourceDragPos, &vIdx, true)) {
			for (const ViewCard& vc : overviewCards) {
				if (vc.index == vIdx) {
					hr = vc.rect;
					hasRect = true;
					break;
				}
			}
		}
		else if (DropZone* dz = dropZoneAt(sourceDragPos)) {
			hr = dz->rect;
			hasRect = true;
		}
		else if (viewportRect.contains(sourceDragPos) && !overviewMode) {
			math::Vec logical = localToLogical(sourceDragPos);
			if (json_t* comp = componentAtLogical(logical.x, logical.y)) {
				double cx, cy, cw, ch;
				componentBounds(comp, &cx, &cy, &cw, &ch);
				hr = logicalRectToLocal(cx, cy, cw, ch);
				hasRect = true;
			}
		}
		if (hasRect) {
			drawRoundRect(vg, hr.pos.x - 2.f, hr.pos.y - 2.f, hr.size.x + 4.f, hr.size.y + 4.f, 4.f, alpha(figma::accent, 0.12f), figma::accent, 2.f);
		}
		std::string ghost = "";
		if (sourceDragKind == 1) ghost = srcCompKind;
		else if (sourceDragKind == 2) ghost = srcParamLabel.empty() ? srcParamName : srcParamLabel;
		else if (sourceDragKind == 3) ghost = string::f(tr("Designer.drag.macro").c_str(), srcMacroName.c_str());
		else if (sourceDragKind == 4) ghost = string::f(tr("Designer.drag.page").c_str(), srcViewName.c_str());
		else if (sourceDragKind == 5) ghost = string::f(tr("Designer.drag.layer").c_str(), srcLayerName.c_str());
		if (!ghost.empty()) {
			float tw = measureText(vg, ghost, 10.5f, 1);
			float w = std::min(220.f, tw + 20.f);
			float x = std::min(viewportRect.pos.x + viewportRect.size.x - w - 4.f, std::max(4.f, sourceDragPos.x + 12.f));
			float y = std::min(box.size.y - 30.f, std::max(topH + 4.f, sourceDragPos.y + 12.f));
			drawRoundRect(vg, x, y, w, 24.f, 5.f, figma::accent, nvgRGBA(0, 0, 0, 0), 0.f);
			drawText(vg, ellipsizeText(vg, ghost, 10.5f, w - 12.f, 1), x + 9.f, y + 12.5f, 10.5f, figma::accentText, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		}
	}

	void drawCanvas(NVGcontext* vg) {
		drawRoundRect(vg, viewportRect.pos.x, viewportRect.pos.y, viewportRect.size.x, viewportRect.size.y, 8.f,
			figma::canvas, nvgRGB(0x2e, 0x2e, 0x2e), 1.f);
		updateMapping();
		// Keep runtime preview on the edit view.
		panel::Manager* pm = panelManager();
		std::string viewName = currentViewName();
		if (pm && design && !viewName.empty()) {
			if (panel::Panel* p = pm->panel(presentation ? 0 : subpatchId)) {
				if (p->hasView(viewName) && p->activeView != viewName)
					pm->setView(presentation ? 0 : subpatchId, viewName);
			}
		}
		// Soft Design-like drop shadow behind the artboard
		if (design) {
			math::Vec a = logicalToLocal(0.0, 0.0);
			math::Vec b = logicalToLocal(designW, designH);
			for (int i = 4; i >= 1; i--) {
				float e = (float) i * 3.f;
				drawRoundRect(vg, a.x - e, a.y - e + 3.f, (b.x - a.x) + e * 2.f, (b.y - a.y) + e * 2.f, 4.f, nvgRGBA(0, 0, 0, 16));
			}
		}
		nvgSave(vg);
		nvgIntersectScissor(vg, viewportRect.pos.x, viewportRect.pos.y, viewportRect.size.x, viewportRect.size.y);
		nvgTranslate(vg, (float) viewOffX, (float) viewOffY);
		nvgScale(vg, (float) viewScale, (float) viewScale);
		bool built = pm && pm->drawPanel(presentation ? 0 : subpatchId, vg, math::Rect(0.f, 0.f, (float) targetW, (float) targetH), 1.f);
		if (!built) {
			nvgBeginPath(vg);
			nvgRect(vg, 0.f, 0.f, (float) targetW, (float) targetH);
			nvgFillColor(vg, figma::panel);
			nvgFill(vg);
		}
		nvgRestore(vg);
		// Design logical bounds outline for presentation letterboxing
		if (design && !promptReplace) {
			math::Vec a = logicalToLocal(0.0, 0.0);
			math::Vec b = logicalToLocal(designW, designH);
			nvgBeginPath(vg);
			nvgRect(vg, a.x, a.y, b.x - a.x, b.y - a.y);
			nvgStrokeWidth(vg, 1.f);
			nvgStrokeColor(vg, nvgRGBAf(1.f, 1.f, 1.f, 0.08f));
			nvgStroke(vg);
		}
		drawGridOverlay(vg);
		if (!built && !promptReplace && !scriptAuthored) {
			std::string err = pm ? pm->panelError(presentation ? 0 : subpatchId) : "";
			if (!err.empty())
				drawText(vg, ellipsizeText(vg, err, 10.f, viewportRect.size.x - 24.f, 1), viewportRect.pos.x + 12.f, viewportRect.pos.y + 16.f, 10.f, figma::danger, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		}
		// Selection / hover / marquee / guide overlay
		if (!promptReplace && !scriptAuthored && design) {
			math::Vec mouse = (APP && APP->scene) ? APP->scene->getMousePos() : math::Vec(-1.f, -1.f);
			int selCount = 0;
			ensureComponentCache();
			for (const std::string& n : selectedComps) {
				if (componentIndex.count(n))
					selCount++;
			}
			json_t* comp = selCount == 1 ? selectedCompJson() : NULL;
			json_t* hoverComp = NULL;
			if (!dragging && !sourceDragActive && !marqueeActive && selCount == 0 && viewportRect.contains(mouse) && !overviewMode) {
				math::Vec l = localToLogical(mouse);
				hoverComp = componentAtLogical(l.x, l.y);
			}
			else if (!dragging && !sourceDragActive && !marqueeActive && selCount > 0 && viewportRect.contains(mouse) && !overviewMode) {
				math::Vec l = localToLogical(mouse);
				json_t* hc = componentAtLogical(l.x, l.y);
				if (hc && !isJsonSelected(hc))
					hoverComp = hc;
			}
			if (hoverComp) {
				double hx, hy, hw, hh;
				componentBounds(hoverComp, &hx, &hy, &hw, &hh);
				math::Rect hr = logicalRectToLocal(hx, hy, hw, hh);
				drawRoundRect(vg, hr.pos.x, hr.pos.y, hr.size.x, hr.size.y, 1.f, nvgRGBA(0, 0, 0, 0), alpha(figma::accent, 0.85f), 1.f);
			}
			if (selCount == 1 && comp) {
				double cx, cy, cw, ch;
				componentBounds(comp, &cx, &cy, &cw, &ch);
				math::Rect sel = logicalRectToLocal(cx, cy, cw, ch);
				drawRoundRect(vg, sel.pos.x, sel.pos.y, sel.size.x, sel.size.y, 0.f, alpha(figma::accent, 0.06f));
				nvgBeginPath(vg);
				nvgRect(vg, sel.pos.x, sel.pos.y, sel.size.x, sel.size.y);
				nvgStrokeWidth(vg, 1.5f);
				nvgStrokeColor(vg, figma::accent);
				nvgStroke(vg);
				if (!jsonStrEquals(comp, "kind", "label")) {
					float hs = 3.5f;
					math::Vec corners[4] = {
						math::Vec(sel.pos.x, sel.pos.y),
						math::Vec(sel.pos.x + sel.size.x, sel.pos.y),
						math::Vec(sel.pos.x, sel.pos.y + sel.size.y),
						math::Vec(sel.pos.x + sel.size.x, sel.pos.y + sel.size.y),
					};
					for (int i = 0; i < 4; i++) {
						drawRoundRect(vg, corners[i].x - hs, corners[i].y - hs, hs * 2.f, hs * 2.f, 2.f, figma::text, figma::accent, 1.5f);
					}
				}
				size_t nmLen = 0;
				const char* nmPtr = jsonStrPtr(comp, "name", &nmLen);
				std::string nm = nmPtr ? std::string(nmPtr, nmLen) : "";
				if (!nm.empty()) {
					std::string nmTxt = ellipsizeText(vg, nm, 9.f, 140.f, 1);
					float tw = measureText(vg, nmTxt, 9.f, 1);
					float tx = std::max(viewportRect.pos.x + 3.f, sel.pos.x);
					float ty = std::max(viewportRect.pos.y + 3.f, sel.pos.y - 19.f);
					drawRoundRect(vg, tx, ty, tw + 10.f, 16.f, 3.f, figma::accent);
					drawText(vg, nmTxt, tx + 5.f, ty + 8.5f, 9.f, figma::accentText, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				}
				{
					std::string dimTxt = fmtNum(cw) + " × " + fmtNum(ch);
					float tw = measureText(vg, dimTxt, 9.f, 1);
					float tx = sel.pos.x + (sel.size.x - (tw + 10.f)) * 0.5f;
					tx = std::max(viewportRect.pos.x + 3.f, std::min(viewportRect.pos.x + viewportRect.size.x - tw - 13.f, tx));
					float ty = std::min(viewportRect.pos.y + viewportRect.size.y - 19.f, sel.pos.y + sel.size.y + 5.f);
					drawRoundRect(vg, tx, ty, tw + 10.f, 16.f, 3.f, figma::accent);
					drawText(vg, dimTxt, tx + 5.f, ty + 8.5f, 9.f, figma::accentText, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				}
			}
			else if (selCount > 1) {
				// Individual selected outlines
				for (const std::string& n : selectedComps) {
					json_t* c = componentByName(n);
					if (!c)
						continue;
					double cx, cy, cw, ch;
					componentBounds(c, &cx, &cy, &cw, &ch);
					math::Rect r = logicalRectToLocal(cx, cy, cw, ch);
					drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 0.f, alpha(figma::accent, 0.04f), alpha(figma::accent, 0.55f), 1.f);
				}
				// Union bounding box + tags
				double ux, uy, uw, uh;
				if (selectionBounds(&ux, &uy, &uw, &uh)) {
					math::Rect sel = logicalRectToLocal(ux, uy, uw, uh);
					nvgBeginPath(vg);
					nvgRect(vg, sel.pos.x, sel.pos.y, sel.size.x, sel.size.y);
					nvgStrokeWidth(vg, 1.5f);
					nvgStrokeColor(vg, figma::accent);
					nvgStroke(vg);
					std::string label = string::f(tr("Designer.multiSelection").c_str(), selCount);
					float tw = measureText(vg, label, 9.f, 1);
					float tx = std::max(viewportRect.pos.x + 3.f, sel.pos.x);
					float ty = std::max(viewportRect.pos.y + 3.f, sel.pos.y - 19.f);
					drawRoundRect(vg, tx, ty, tw + 10.f, 16.f, 3.f, figma::accent);
					drawText(vg, label, tx + 5.f, ty + 8.5f, 9.f, figma::accentText, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
					std::string dimTxt = fmtNum(uw) + " × " + fmtNum(uh);
					float dw = measureText(vg, dimTxt, 9.f, 1);
					float dx = sel.pos.x + (sel.size.x - (dw + 10.f)) * 0.5f;
					dx = std::max(viewportRect.pos.x + 3.f, std::min(viewportRect.pos.x + viewportRect.size.x - dw - 13.f, dx));
					float dy = std::min(viewportRect.pos.y + viewportRect.size.y - 19.f, sel.pos.y + sel.size.y + 5.f);
					drawRoundRect(vg, dx, dy, dw + 10.f, 16.f, 3.f, figma::accent);
					drawText(vg, dimTxt, dx + 5.f, dy + 8.5f, 9.f, figma::accentText, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
					float hs = 3.5f;
					math::Vec corners[4] = {
						math::Vec(sel.pos.x, sel.pos.y),
						math::Vec(sel.pos.x + sel.size.x, sel.pos.y),
						math::Vec(sel.pos.x, sel.pos.y + sel.size.y),
						math::Vec(sel.pos.x + sel.size.x, sel.pos.y + sel.size.y),
					};
					for (int i = 0; i < 4; i++) {
						drawRoundRect(vg, corners[i].x - hs, corners[i].y - hs, hs * 2.f, hs * 2.f, 2.f, figma::text, figma::accent, 1.5f);
					}
				}
			}
			// Marquee rubber band
			if (marqueeActive) {
				math::Rect mr(
					std::min(marqueeStart.x, marqueeCurrent.x), std::min(marqueeStart.y, marqueeCurrent.y),
					std::fabs(marqueeCurrent.x - marqueeStart.x), std::fabs(marqueeCurrent.y - marqueeStart.y));
				drawRoundRect(vg, mr.pos.x, mr.pos.y, mr.size.x, mr.size.y, 0.f, alpha(figma::accent, 0.12f), figma::accent, 1.f);
			}
			// Smart alignment guides while moving or resizing
			if (dragging && (guideV || guideH)) {
				nvgSave(vg);
				nvgIntersectScissor(vg, viewportRect.pos.x, viewportRect.pos.y, viewportRect.size.x, viewportRect.size.y);
				NVGcolor gc = nvgRGB(0xff, 0x4d, 0x8d);
				if (guideV) {
					float gx = logicalToLocal(guideX, 0.0).x;
					nvgBeginPath(vg);
					nvgMoveTo(vg, gx, viewportRect.pos.y);
					nvgLineTo(vg, gx, viewportRect.pos.y + viewportRect.size.y);
					nvgStrokeWidth(vg, 1.f);
					nvgStrokeColor(vg, gc);
					nvgStroke(vg);
				}
				if (guideH) {
					float gy = logicalToLocal(0.0, guideY).y;
					nvgBeginPath(vg);
					nvgMoveTo(vg, viewportRect.pos.x, gy);
					nvgLineTo(vg, viewportRect.pos.x + viewportRect.size.x, gy);
					nvgStrokeWidth(vg, 1.f);
					nvgStrokeColor(vg, gc);
					nvgStroke(vg);
				}
				nvgRestore(vg);
			}
		}
	}

	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		float W = box.size.x, H = box.size.y;
		// Backdrop
		drawRoundRect(vg, 0.f, 0.f, W, H, 0.f, figma::canvas);
		// Top bar
		drawRoundRect(vg, 0.f, 0.f, W, topH, 0.f, figma::panel);
		drawRoundRect(vg, 0.f, topH - 1.f, W, 1.f, 0.f, figma::separator);
		ui::drawIcon(vg, "pencil", math::Vec(14.f, 12.f), 15.f, figma::accent);
		drawText(vg, tr("Designer.title"), 35.f, topH * 0.5f + 0.5f, 12.5f, figma::text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 2);
		float titleW = measureText(vg, tr("Designer.title"), 12.5f, 2);
		std::string targetText = presentation ? tr("Designer.targetPresentation") : string::f(tr("Designer.targetGroup").c_str(), panelName.empty() ? std::to_string((long long) subpatchId).c_str() : panelName.c_str());
		{
			std::string tgt = ellipsizeText(vg, targetText, 10.f, 300.f, 1);
			float tw = measureText(vg, tgt, 10.f, 1);
			float tx = 35.f + titleW + 14.f;
			drawRoundRect(vg, tx, 10.f, tw + 18.f, 20.f, 5.f, figma::field);
			drawText(vg, tgt, tx + 9.f, topH * 0.5f + 0.5f, 10.f, figma::secondary, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		}
		// Left sidebar + right inspector (full height, neutral Design chrome)
		drawRoundRect(vg, 0.f, topH, paletteW, H - topH, 0.f, figma::panel);
		drawRoundRect(vg, paletteW - 1.f, topH, 1.f, H - topH, 0.f, figma::separator);
		drawRoundRect(vg, W - inspectorW, topH, inspectorW, H - topH, 0.f, figma::panel);
		drawRoundRect(vg, W - inspectorW, topH, 1.f, H - topH, 0.f, figma::separator);
		if (!promptReplace) {
			drawViewsStrip(vg);
			// Inspector separators (under tabs, above pinned footer)
			drawRoundRect(vg, W - inspectorW, topH + 34.f, inspectorW, 1.f, 0.f, figma::separator);
			drawRoundRect(vg, W - inspectorW, H - 48.f, inspectorW, 1.f, 0.f, figma::separator);
		}
		// Canvas area
		if (!promptReplace && design && !scriptAuthored) {
			if (overviewMode)
				drawOverview(vg);
			else
				drawCanvas(vg);
		}
		else if (scriptAuthored) {
			panel::Manager* pm = panelManager();
			updateMapping();
			nvgSave(vg);
			nvgIntersectScissor(vg, viewportRect.pos.x, viewportRect.pos.y, viewportRect.size.x, viewportRect.size.y);
			nvgTranslate(vg, (float) viewOffX, (float) viewOffY);
			nvgScale(vg, (float) viewScale, (float) viewScale);
			if (pm)
				pm->drawPanel(presentation ? 0 : subpatchId, vg, math::Rect(0.f, 0.f, (float) targetW, (float) targetH), 0.35f);
			nvgRestore(vg);
		}
		if (promptReplace) {
			drawRoundRect(vg, 0.f, topH, W, H - topH, 0.f, nvgRGBA(0, 0, 0, 120));
			float cw = std::min(560.f, W - 80.f);
			float ch = 190.f;
			float cx = (W - cw) * 0.5f;
			float cy = std::max(topH + 20.f, (H - ch) * 0.5f - 20.f);
			drawRoundRect(vg, cx, cy, cw, ch, 10.f, figma::panel, figma::border, 1.f);
		}
		// Floating component toolbar
		if (!promptReplace && toolbarRect.size.x > 0.f) {
			drawRoundRect(vg, toolbarRect.pos.x, toolbarRect.pos.y + 2.f, toolbarRect.size.x, toolbarRect.size.y, 8.f, nvgRGBA(0, 0, 0, 70));
			drawRoundRect(vg, toolbarRect.pos.x, toolbarRect.pos.y, toolbarRect.size.x, toolbarRect.size.y, 8.f, figma::panel, figma::border, 1.f);
			// grip dots
			float gx = toolbarRect.pos.x + 12.f;
			float gy = toolbarRect.pos.y + toolbarRect.size.y * 0.5f;
			for (int col = 0; col < 2; col++)
				for (int row = -1; row <= 1; row++)
					drawRoundRect(vg, gx + col * 4.f - 1.f, gy + row * 4.f - 1.f, 2.f, 2.f, 1.f, figma::muted);
			// separator before import glyph (last button)
			for (const UiButton& b : buttons) {
				if (b.style == 5 && b.icon == "image" && !b.glyph.empty() == false && b.tooltip == tr("Designer.importImage")) {
					drawRoundRect(vg, b.rect.pos.x - 5.f, toolbarRect.pos.y + 9.f, 1.f, toolbarRect.size.y - 18.f, 0.f, figma::separator);
					break;
				}
			}
		}
		drawSourceRows(vg);
		auto drawLabelItem = [&](const UiLabel& l) {
			NVGcolor color = figma::text;
			int weight = l.weight;
			if (l.style == 1) color = figma::secondary;
			else if (l.style == 2) color = figma::accent;
			else if (l.style == 3) color = figma::danger;
			else if (l.style == 4) color = figma::text;
			else if (l.style == 5) color = figma::warning;
			else if (l.style == 6) { color = figma::text; weight = 2; }
			int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE;
			if (l.align == 1) align = NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE;
			else if (l.align == 2) align = NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE;
			drawText(vg, l.text, l.x, l.y, l.size, color, align, weight);
		};
		for (const UiLabel& l : labels) {
			if (!l.inspector)
				drawLabelItem(l);
		}
		math::Vec mouse = (APP && APP->scene) ? APP->scene->getMousePos() : math::Vec(-1.f, -1.f);
		std::string tooltipText;
		math::Rect tooltipAnchor;
		for (const UiButton& b : buttons) {
			if (b.inspector)
				continue;
			bool hov = b.enabled && b.rect.contains(mouse);
			drawButton(vg, b, hov);
			if (hov && !b.tooltip.empty() && !sourceDragActive && !dragging) {
				tooltipText = b.tooltip;
				tooltipAnchor = b.rect;
			}
		}
		if (cullBottom > cullTop) {
			nvgSave(vg);
			nvgScissor(vg, inspectorRect.pos.x, cullTop, inspectorRect.size.x, std::max(1.f, cullBottom - cullTop));
			for (const math::Rect& r : rules) {
				if (r.size.y <= 1.5f)
					drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 0.f, figma::separator);
				else
					drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 0.f, figma::separator);
			}
			for (const UiLabel& l : labels) {
				if (l.inspector)
					drawLabelItem(l);
			}
			for (const UiButton& b : buttons) {
				if (!b.inspector)
					continue;
				bool hov = b.enabled && b.rect.contains(mouse);
				drawButton(vg, b, hov);
				if (hov && !b.tooltip.empty() && tooltipText.empty()) {
					tooltipText = b.tooltip;
					tooltipAnchor = b.rect;
				}
			}
			nvgRestore(vg);
		}
		if (!tooltipText.empty()) {
			float tw = measureText(vg, tooltipText, 10.f, 1);
			float w = tw + 16.f, h = 22.f;
			float x = tooltipAnchor.pos.x + (tooltipAnchor.size.x - w) * 0.5f;
			x = std::max(4.f, std::min(W - w - 4.f, x));
			float y = tooltipAnchor.pos.y - h - 7.f;
			if (y < topH + 2.f)
				y = tooltipAnchor.pos.y + tooltipAnchor.size.y + 7.f;
			drawRoundRect(vg, x, y, w, h, 5.f, nvgRGB(0x10, 0x10, 0x10), figma::border, 1.f);
			drawText(vg, tooltipText, x + w * 0.5f, y + h * 0.5f + 0.5f, 10.f, figma::text, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
		}
		// Bottom hint / status (centered under the canvas)
		{
			float hintX = paletteW + 16.f;
			float hintW = std::max(40.f, W - inspectorW - paletteW - 32.f);
			float hintY = H - hintH * 0.5f;
			std::string hint = tr("Designer.hint");
			if (!lastError.empty())
				drawText(vg, ellipsizeText(vg, lastError, 9.f, hintW, 1), hintX + hintW * 0.5f, hintY, 9.f, figma::danger, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
			else if (design && !synced && !scriptAuthored)
				drawText(vg, ellipsizeText(vg, tr("Designer.scriptModified"), 9.f, hintW, 1), hintX + hintW * 0.5f, hintY, 9.f, figma::warning, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
			else
				drawText(vg, ellipsizeText(vg, hint, 9.f, hintW, 0), hintX + hintW * 0.5f, hintY, 9.f, figma::muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 0);
		}
		drawDragGhost(vg);
		if (!fields.empty() && cullBottom > cullTop) {
			nvgSave(vg);
			nvgIntersectScissor(vg, inspectorRect.pos.x, cullTop, inspectorRect.size.x, std::max(1.f, cullBottom - cullTop));
			Widget::draw(args);
			nvgRestore(vg);
		}
		else {
			Widget::draw(args);
		}
	}

	// ---- interactions ----
	void invokeButton(UiButton* b) {
		if (!b || !b->enabled)
			return;
		std::function<void()> fn = b->onClick;
		if (fn)
			fn();
	}

	void updateRuntimeDragPreview() {
		if (!dragging || !design)
			return;
		double now = system::getTime();
		if (now - dragLastPreviewTime < 0.05)
			return;
		dragLastPreviewTime = now;
		panel::Manager* pm = panelManager();
		if (!pm)
			return;
		panel::Panel* p = pm->panel(presentation ? 0 : subpatchId);
		if (!p)
			return;
		double scale = 1.0, ox = 0.0, oy = 0.0;
		if (presentation) {
			double dw = std::max(1.0, getNum(design, "canvasWidth", 1024.0));
			double dh = std::max(1.0, getNum(design, "canvasHeight", 720.0));
			double pw = std::max(1.0, (double) p->presentationWidth);
			double ph = std::max(1.0, (double) p->presentationHeight);
			scale = std::min(pw / dw, ph / dh);
			ox = (pw - dw * scale) * 0.5;
			oy = (ph - dh * scale) * 0.5;
		}
		auto previewComp = [&](json_t* c) {
			if (!c)
				return;
			std::string name = getStr(c, "name");
			if (name.empty())
				return;
			panel::Component* rc = p->findComponent(name);
			if (!rc)
				return;
			double x = getNum(c, "x", 0.0), y = getNum(c, "y", 0.0);
			double w = getNum(c, "w", 0.0), h = getNum(c, "h", 0.0);
			if (jsonStrEquals(c, "kind", "label")) {
				double fs = getNum(c, "fontSize", 11.0);
				if (presentation)
					fs = std::max(4.0, std::min(128.0, fs * scale));
				rc->x = (float) (ox + x * scale);
				rc->y = (float) (oy + y * scale);
				rc->fontSize = (float) fs;
				return;
			}
			bool round = jsonStrEquals(c, "kind", "knob") || jsonStrEquals(c, "kind", "led");
			if (round) {
				bool knob = jsonStrEquals(c, "kind", "knob");
				double r = std::min(w, h) * 0.5;
				if (presentation)
					r = std::max(knob ? 3.0 : 2.0, std::min(knob ? 200.0 : 100.0, r * scale));
				rc->x = (float) (ox + x * scale);
				rc->y = (float) (oy + y * scale);
				rc->w = rc->h = (float) (r * 2.0);
				rc->radius = (float) r;
				return;
			}
			rc->x = (float) (ox + x * scale);
			rc->y = (float) (oy + y * scale);
			rc->w = (float) std::max(0.01, std::min(4096.0, w * scale));
			rc->h = (float) std::max(0.01, std::min(4096.0, h * scale));
		};
		if (dragMode != 0 && dragGroup) {
			for (const DragItem& it : dragItems)
				previewComp(it.comp);
		}
		else if (dragMode != 0) {
			previewComp(dragResizeComp);
		}
		else {
			for (const DragItem& it : dragItems)
				previewComp(it.comp);
		}
	}

	void beginDrag(int mode, math::Vec logical, json_t* comp) {
		dragging = true;
		dragChanged = false;
		dragMode = mode;
		dragStartLogical = logical;
		dragCompName = getStr(comp, "name");
		dragItems.clear();
		dragResizeComp = NULL;
		dragGroup = false;
		dragLastPreviewTime = 0.0;
		guideV = guideH = false;
		if (mode == 0) {
			normalizeSelection();
			if (!isSelected(dragCompName))
				selectOnly(dragCompName);
			snapshotSelectionForResize();
			snapshotGuideLines();
			return;
		}
		if (selectedComps.size() > 1) {
			// Multi-selection resize: transform all unlocked components around the union box.
			dragGroup = true;
			normalizeSelection();
			snapshotSelectionForResize();
			snapshotGuideLines();
			return;
		}
		dragResizeComp = comp;
		double x, y, w, h;
		componentBounds(comp, &x, &y, &w, &h);
		dragOrigX = x;
		dragOrigY = y;
		dragOrigW = w;
		dragOrigH = h;
		bool isLabel = jsonStrEquals(comp, "kind", "label");
		bool isRound = jsonStrEquals(comp, "kind", "knob") || jsonStrEquals(comp, "kind", "led");
		dragResizeLabel = isLabel;
		dragResizeSquare = isRound;
		if (!isLabel) {
			dragOrigX = getNum(comp, "x", 0.0);
			dragOrigY = getNum(comp, "y", 0.0);
			dragOrigW = getNum(comp, "w", w);
			dragOrigH = getNum(comp, "h", h);
			if (isRound) {
				double side = std::min(dragOrigW, dragOrigH);
				dragOrigX += (dragOrigW - side) * 0.5;
				dragOrigY += (dragOrigH - side) * 0.5;
				dragOrigW = side;
				dragOrigH = side;
			}
		}
		snapshotGuideLines();
		dragStartLogical = logical;
	}

	void updateGroupResize(double dx, double dy, int mods) {
		if (dragItems.empty() || dragSelW <= 0.0 || dragSelH <= 0.0)
			return;
		double x1 = dragSelX, y1 = dragSelY;
		double x2 = dragSelX + dragSelW, y2 = dragSelY + dragSelH;
		bool left = (dragMode == 1 || dragMode == 3);
		bool top = (dragMode == 1 || dragMode == 2);
		if (left) x1 += dx;
		else x2 += dx;
		if (top) y1 += dy;
		else y2 += dy;
		bool shift = (mods & GLFW_MOD_SHIFT) != 0;
		bool freeResize = (mods & GLFW_MOD_ALT) != 0;
		guideV = guideH = false;
		if (shift) {
			// Uniform scale anchored at the opposite corner.
			double sx = (x2 - x1) / dragSelW;
			double sy = (y2 - y1) / dragSelH;
			double s = std::max(0.01, std::max(sx, sy));
			if (left) x1 = x2 - dragSelW * s;
			else x2 = x1 + dragSelW * s;
			if (top) y1 = y2 - dragSelH * s;
			else y2 = y1 + dragSelH * s;
		}
		else {
			if (!freeResize) {
				if (left) {
					if (snapEdgeToGuide(&x1, true, &guideX)) guideV = true;
				}
				else {
					if (snapEdgeToGuide(&x2, true, &guideX)) guideV = true;
				}
				if (top) {
					if (snapEdgeToGuide(&y1, false, &guideY)) guideH = true;
				}
				else {
					if (snapEdgeToGuide(&y2, false, &guideY)) guideH = true;
				}
			}
			double minSize = 4.0;
			if (x2 - x1 < minSize) {
				if (left) x1 = x2 - minSize;
				else x2 = x1 + minSize;
			}
			if (y2 - y1 < minSize) {
				if (top) y1 = y2 - minSize;
				else y2 = y1 + minSize;
			}
			if (!guideV) {
				if (left) x1 = gridSnap(x1, mods);
				else x2 = gridSnap(x2, mods);
				if (x2 - x1 < minSize) {
					if (left) x1 = x2 - minSize;
					else x2 = x1 + minSize;
				}
			}
			if (!guideH) {
				if (top) y1 = gridSnap(y1, mods);
				else y2 = gridSnap(y2, mods);
				if (y2 - y1 < minSize) {
					if (top) y1 = y2 - minSize;
					else y2 = y1 + minSize;
				}
			}
		}
		double nw = std::max(1.0, x2 - x1);
		double nh = std::max(1.0, y2 - y1);
		double sx = nw / dragSelW;
		double sy = nh / dragSelH;
		computeTransformGeometry(x1, y1, sx, sy, dragGeoms);
		bool changed = false;
		for (const GeometryValue& g : dragGeoms) {
			if (applyGeometryToComponent(g)) {
				dragChanged = true;
				changed = true;
			}
		}
		if (changed)
			updateRuntimeDragPreview();
	}

	void updateDrag(math::Vec logical) {
		if (!dragging || !design)
			return;
		double dx = (double) logical.x - dragStartLogical.x;
		double dy = (double) logical.y - dragStartLogical.y;
		int mods = (APP && APP->window) ? APP->window->getMods() : 0;
		if (dragMode != 0 && dragGroup) {
			updateGroupResize(dx, dy, mods);
			return;
		}
		if (dragMode == 0) {
			if (dragItems.empty())
				return;
			bool freeMove = (mods & GLFW_MOD_ALT) != 0;
			double adjX = 0.0, adjY = 0.0;
			guideV = guideH = false;
			if (!freeMove) {
				// 1) Smart alignment guides (edges/centres of other components + artboard).
				computeSmartGuides(dx, dy, &adjX, &adjY, &guideV, &guideX, &guideH, &guideY);
				// 2) Fallback to grid snap on axes without a guide.
				if (!guideV && settings::designerSnapGrid) {
					const DragItem* primary = &dragItems.front();
					for (const DragItem& it : dragItems) {
						if (it.name == dragCompName) {
							primary = &it;
							break;
						}
					}
					double target = gridSnap(primary->origX + dx, mods);
					adjX = target - (primary->origX + dx);
				}
				if (!guideH && settings::designerSnapGrid) {
					const DragItem* primary = &dragItems.front();
					for (const DragItem& it : dragItems) {
						if (it.name == dragCompName) {
							primary = &it;
							break;
						}
					}
					double target = gridSnap(primary->origY + dy, mods);
					adjY = target - (primary->origY + dy);
				}
			}
			double ax = dx + adjX, ay = dy + adjY;
			bool changed = false;
			for (const DragItem& it : dragItems) {
				json_t* c = it.comp;
				if (!c)
					continue;
				double nx = it.origX + ax;
				double ny = it.origY + ay;
				if (nx != getNum(c, "x", 0.0) || ny != getNum(c, "y", 0.0)) {
					json_object_set_new(c, "x", json_real(nx));
					json_object_set_new(c, "y", json_real(ny));
					dragChanged = true;
					changed = true;
				}
			}
			if (changed)
				updateRuntimeDragPreview();
			return;
		}
		json_t* comp = dragResizeComp;
		if (!comp)
			return;
		auto snap = [&](double v) { return gridSnap(v, mods); };
		if (dragResizeLabel)
			return;
		bool square = dragResizeSquare;
		bool isKnob = jsonStrEquals(comp, "kind", "knob");
		bool isLed = jsonStrEquals(comp, "kind", "led");
		double minSize = isKnob ? 6.0 : (isLed ? 4.0 : 12.0);
		double x1 = dragOrigX, y1 = dragOrigY;
		double x2 = dragOrigX + dragOrigW, y2 = dragOrigY + dragOrigH;
		if (dragMode == 1) { x1 = dragOrigX + dx; y1 = dragOrigY + dy; }
		else if (dragMode == 2) { x2 = dragOrigX + dragOrigW + dx; y1 = dragOrigY + dy; }
		else if (dragMode == 3) { x1 = dragOrigX + dx; y2 = dragOrigY + dragOrigH + dy; }
		else if (dragMode == 4) { x2 = dragOrigX + dragOrigW + dx; y2 = dragOrigY + dragOrigH + dy; }
		guideV = guideH = false;
		bool freeResize = (mods & GLFW_MOD_ALT) != 0;
		if (!freeResize) {
			if (dragMode == 1 || dragMode == 3) {
				if (snapEdgeToGuide(&x1, true, &guideX)) guideV = true;
			}
			else {
				if (snapEdgeToGuide(&x2, true, &guideX)) guideV = true;
			}
			if (dragMode == 1 || dragMode == 2) {
				if (snapEdgeToGuide(&y1, false, &guideY)) guideH = true;
			}
			else {
				if (snapEdgeToGuide(&y2, false, &guideY)) guideH = true;
			}
		}
		if (!square) {
			if (!guideV) {
				if (dragMode == 1 || dragMode == 3) x1 = snap(x1);
				else x2 = snap(x2);
			}
			if (!guideH) {
				if (dragMode == 1 || dragMode == 2) y1 = snap(y1);
				else y2 = snap(y2);
			}
			if (x2 - x1 < minSize) {
				if (dragMode == 1 || dragMode == 3) x1 = x2 - minSize;
				else x2 = x1 + minSize;
			}
			if (y2 - y1 < minSize) {
				if (dragMode == 1 || dragMode == 2) y1 = y2 - minSize;
				else y2 = y1 + minSize;
			}
		}
		else {
			double size = std::max(minSize, std::max(std::fabs(x2 - x1), std::fabs(y2 - y1)));
			if (!guideV && !guideH)
				size = std::max(minSize, snap(size));
			if (dragMode == 1) {
				x2 = dragOrigX + dragOrigW; y2 = dragOrigY + dragOrigH;
				x1 = x2 - size; y1 = y2 - size;
			}
			else if (dragMode == 2) {
				x1 = dragOrigX; y2 = dragOrigY + dragOrigH;
				x2 = x1 + size; y1 = y2 - size;
			}
			else if (dragMode == 3) {
				x2 = dragOrigX + dragOrigW; y1 = dragOrigY;
				x1 = x2 - size; y2 = y1 + size;
			}
			else {
				x1 = dragOrigX; y1 = dragOrigY;
				x2 = x1 + size; y2 = y1 + size;
			}
		}
		double nw = std::max(minSize, x2 - x1);
		double nh = std::max(minSize, y2 - y1);
		if (square) {
			double side = std::max(minSize, std::max(nw, nh));
			nw = nh = side;
		}
		if (x1 != getNum(comp, "x", 0.0) || y1 != getNum(comp, "y", 0.0) ||
		    nw != getNum(comp, "w", 0.0) || nh != getNum(comp, "h", 0.0)) {
			json_object_set_new(comp, "x", json_real(x1));
			json_object_set_new(comp, "y", json_real(y1));
			json_object_set_new(comp, "w", json_real(nw));
			json_object_set_new(comp, "h", json_real(nh));
			dragChanged = true;
			updateRuntimeDragPreview();
		}
	}

	void finishDrag() {
		if (!dragging)
			return;
		dragging = false;
		guideV = guideH = false;
		bool changed = dragChanged;
		dragChanged = false;
		dragResizeComp = NULL;
		if (changed) {
			if (!applyLocalDesign(true))
				pendingRebuild = true;
		}
	}

	void finishMarquee() {
		if (!marqueeCandidate && !marqueeActive)
			return;
		bool active = marqueeActive;
		math::Vec start = marqueeStart;
		math::Vec end = marqueeActive ? marqueeCurrent : marqueeStart;
		marqueeCandidate = false;
		marqueeActive = false;
		if (!active)
			return;
		math::Vec la = localToLogical(start);
		math::Vec lb = localToLogical(end);
		double x1 = std::min((double) la.x, (double) lb.x);
		double y1 = std::min((double) la.y, (double) lb.y);
		double x2 = std::max((double) la.x, (double) lb.x);
		double y2 = std::max((double) la.y, (double) lb.y);
		if (x2 - x1 < 3.0 && y2 - y1 < 3.0)
			return;
		ensureComponentCache();
		if (viewComponents.empty()) {
			pendingRebuild = true;
			return;
		}
		for (json_t* c : viewComponents) {
			if (!c || !getBoolVal(c, "visible", true) || getBoolVal(c, "locked", false))
				continue;
			double cx, cy, cw, ch;
			componentBounds(c, &cx, &cy, &cw, &ch);
			if (cx < x2 && cx + cw > x1 && cy < y2 && cy + ch > y1)
				selectAdd(getStr(c, "name"));
		}
		inspectorTab = 0;
		inspectorScroll = 0.f;
		pendingRebuild = true;
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_RIGHT && panRightPending) {
			bool moved = panRightMoved;
			panRightPending = false;
			panRightMoved = false;
			panningCanvas = false;
			panButton = 0;
			e.consume(this);
			if (!moved)
				openContextMenu(e.pos);
			return;
		}
		if (e.action == GLFW_PRESS && panningCanvas && e.button != panButton) {
			e.consume(this);
			return;
		}
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
			if (nav::getSettings().panRightDrag && canvasHoveredAt(e.pos)) {
				panningCanvas = true;
				panButton = GLFW_MOUSE_BUTTON_RIGHT;
				panRightPending = true;
				panRightMoved = false;
				panRightAccum = math::Vec(0.f, 0.f);
				e.consume(this);
				return;
			}
			if (!promptReplace && !scriptAuthored && design) {
				bool overField = false;
				for (DesignField* f : fields) {
					if (f && f->box.contains(e.pos)) {
						overField = true;
						break;
					}
				}
				if (!overField) {
					openContextMenu(e.pos);
					e.consume(this);
					return;
				}
			}
		}
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_MIDDLE) {
			if (nav::getSettings().panMiddleDrag && canvasHoveredAt(e.pos)) {
				panningCanvas = true;
				panButton = GLFW_MOUSE_BUTTON_MIDDLE;
				panRightPending = false;
				panRightMoved = false;
			}
			e.consume(this);
			return;
		}
		if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_MIDDLE) {
			e.consume(this);
			return;
		}
		if (e.action == GLFW_PRESS && (e.button == GLFW_MOUSE_BUTTON_4 || e.button == GLFW_MOUSE_BUTTON_5)) {
			if (nav::getSettings().shortcutsRack && canvasHoveredAt(e.pos)) {
				float factor = (e.button == GLFW_MOUSE_BUTTON_4) ? std::pow(2.f, -0.5f) : std::pow(2.f, 0.5f);
				zoomCanvasBy(factor, canvasZoomPivot(e.pos));
			}
			e.consume(this);
			return;
		}
		if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_LEFT && panningCanvas && panButton != GLFW_MOUSE_BUTTON_LEFT) {
			e.consume(this);
			return;
		}
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			if (APP && APP->event)
				APP->event->setSelectedWidget(this);
			pressedButton = -1;
			pressedSourceRow = -1;
			pressedViewCardIndex = -1;
			for (int i = (int) buttons.size() - 1; i >= 0; i--) {
				const UiButton& b = buttons[i];
				if (b.enabled && b.rect.contains(e.pos)) {
					if (!b.dragType.empty())
						beginSourceDragFromButton(b, e.pos);
					pressedButton = i;
					e.consume(this);
					return;
				}
			}
			if (!promptReplace && toolbarRect.contains(e.pos)) {
				// Drag anywhere on the floating toolbar (grip/background) to move it.
				toolbarDragging = true;
				toolbarDragStart = e.pos;
				toolbarDragDx0 = toolbarDx;
				toolbarDragDy0 = toolbarDy;
				e.consume(this);
				return;
			}
			if (promptReplace || scriptAuthored || !design) {
				e.consume(this);
				return;
			}
			// View strip cards (draggable view chips)
			int viewIndex = -1;
			bool inStrip = viewCardAt(e.pos, &viewIndex, false);
			bool inOverview = !inStrip && overviewMode && viewCardAt(e.pos, &viewIndex, true);
			if (inStrip || inOverview) {
				json_t* views = design ? json_object_get(design, "views") : NULL;
				if (views && json_is_array(views) && viewIndex >= 0 && viewIndex < (int) json_array_size(views)) {
					sourceDragCandidate = true;
					sourceDragActive = false;
					sourceDragStart = sourceDragPos = e.pos;
					sourceDragKind = 4;
					srcViewName = getStr(json_array_get(views, (size_t) viewIndex), "name");
					pressedViewCardIndex = viewIndex;
					e.consume(this);
					return;
				}
			}
			// Patch parameter rows / layer rows
			int pressMods = (APP && APP->window) ? APP->window->getMods() : 0;
			bool pressMulti = (pressMods & (GLFW_MOD_SHIFT | RACK_MOD_CTRL)) != 0;
			sourceDragMulti = false;
			for (int i = (int) sourceRows.size() - 1; i >= 0; i--) {
				if (sourceRows[i].rect.contains(e.pos)) {
					sourceDragMulti = pressMulti && sourceRows[i].kind == 2;
					beginSourceDragFromRow(sourceRows[i], e.pos);
					pressedSourceRow = i;
					e.consume(this);
					return;
				}
			}
			if (overviewMode) {
				e.consume(this);
				return;
			}
			if (viewportRect.contains(e.pos)) {
				if (nav::getSettings().shortcutsDesign && APP && APP->scene && APP->scene->isZoomToolHeld()) {
					int dir = (e.mods & GLFW_MOD_ALT) ? -1 : 1;
					updateMapping();
					zoomCanvasStep(dir, e.pos);
					e.consume(this);
					return;
				}
				if (canvasSpacePanActive()) {
					panningCanvas = true;
					panButton = GLFW_MOUSE_BUTTON_LEFT;
					panRightPending = false;
					panRightMoved = false;
					e.consume(this);
					return;
				}
				math::Vec logical = localToLogical(e.pos);
				normalizeSelection();
				int mods = (APP && APP->window) ? APP->window->getMods() : 0;
				bool multiMod = (mods & (GLFW_MOD_SHIFT | RACK_MOD_CTRL)) != 0;
				json_t* comp = selectedCompJson();
				// Check resize handles first (single non-label or multi-selection union box)
				{
					math::Rect r;
					bool hasHandles = false;
					if (comp && selectedComps.size() == 1 && !getBoolVal(comp, "locked", false)) {
						double x, y, w, h;
						componentBounds(comp, &x, &y, &w, &h);
						if (!jsonStrEquals(comp, "kind", "label")) {
							r = logicalRectToLocal(getNum(comp, "x", 0.0), getNum(comp, "y", 0.0), getNum(comp, "w", 0.0), getNum(comp, "h", 0.0));
							if (jsonStrEquals(comp, "kind", "knob") || jsonStrEquals(comp, "kind", "led")) {
								double side = std::min(getNum(comp, "w", 0.0), getNum(comp, "h", 0.0));
								r = logicalRectToLocal(x, y, side, side);
							}
							hasHandles = true;
						}
					}
					else if (selectedComps.size() > 1) {
						double ux, uy, uw, uh;
						if (selectionBounds(&ux, &uy, &uw, &uh)) {
							r = logicalRectToLocal(ux, uy, uw, uh);
							hasHandles = true;
						}
					}
					if (hasHandles && comp) {
						math::Vec corners[4] = {
							math::Vec(r.pos.x, r.pos.y),
							math::Vec(r.pos.x + r.size.x, r.pos.y),
							math::Vec(r.pos.x, r.pos.y + r.size.y),
							math::Vec(r.pos.x + r.size.x, r.pos.y + r.size.y),
						};
						for (int i = 0; i < 4; i++) {
							math::Rect hr(corners[i].x - 7.f, corners[i].y - 7.f, 14.f, 14.f);
							if (hr.contains(e.pos)) {
								beginDrag(i + 1, logical, comp);
								e.consume(this);
								return;
							}
						}
					}
				}
				// Hit test components in current view (topmost last, skipping hidden/locked)
				if (json_t* c = componentAtLogical(logical.x, logical.y)) {
					std::string hitName = getStr(c, "name");
					if (multiMod) {
						selectToggle(hitName);
						inspectorTab = 0;
						inspectorScroll = 0.f;
						pendingRebuild = true;
						e.consume(this);
						return;
					}
					if (!isSelected(hitName))
						selectOnly(hitName);
					else
						selectedComp = hitName;
					inspectorTab = 0;
					inspectorScroll = 0.f;
					pendingRebuild = true;
					beginDrag(0, logical, c);
					e.consume(this);
					return;
				}
				// Empty canvas: start a marquee (rubber-band) selection.
				if (!multiMod)
					clearSelection();
				marqueeCandidate = true;
				marqueeActive = false;
				marqueeStart = marqueeCurrent = e.pos;
				pendingRebuild = true;
				e.consume(this);
				return;
			}
		}
		else if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			toolbarDragging = false;
			if (sourceDragActive) {
				// Release is delivered before DragEnd; execute the drop here from the last drag position.
				finishSourceDrag();
				e.consume(this);
				return;
			}
			bool clickedSource = sourceDragCandidate;
			sourceDragCandidate = false;
			if (clickedSource) {
				int buttonIdx = pressedButton;
				int viewIdx = pressedViewCardIndex;
				int rowIdx = pressedSourceRow;
				int dragKind = sourceDragKind;
				pressedButton = -1;
				pressedSourceRow = -1;
				pressedViewCardIndex = -1;
				sourceDragKind = 0;
				if (buttonIdx >= 0 && buttonIdx < (int) buttons.size() && buttons[buttonIdx].enabled) {
					std::function<void()> fn = buttons[buttonIdx].onClick;
					if (fn) fn();
				}
				else if (viewIdx >= 0) {
					editView = viewIdx;
					if (overviewMode)
						overviewMode = false;
					clearSelection();
					pendingRebuild = true;
				}
				else if (rowIdx >= 0 && rowIdx < (int) sourceRows.size() && dragKind != 5) {
					const SourceRow row = sourceRows[rowIdx];
					if (row.kind == 1) {
						srcModuleId = row.moduleId;
						srcModuleQuery = row.moduleQuery;
						srcParamName = row.paramName;
						srcParamLabel = row.paramLabel;
						createParamKnobInView(currentViewName(), designW * 0.5 - 28.0, designH * 0.5 - 28.0);
					}
					else if (row.kind == 2) {
						if (sourceDragMulti)
							selectToggle(row.layerName);
						else
							selectOnly(row.layerName);
						inspectorTab = 0;
						inspectorScroll = 0.f;
						pendingRebuild = true;
					}
				}
				else if (rowIdx >= 0 && rowIdx < (int) sourceRows.size() && dragKind == 5) {
					if (sourceDragMulti)
						selectToggle(sourceRows[rowIdx].layerName);
					else
						selectOnly(sourceRows[rowIdx].layerName);
					inspectorTab = 0;
					pendingRebuild = true;
				}
				sourceDragMulti = false;
				e.consume(this);
				return;
			}
			int idx = pressedButton;
			pressedButton = -1;
			pressedSourceRow = -1;
			pressedViewCardIndex = -1;
			if (idx >= 0) {
				if (idx < (int) buttons.size() && buttons[idx].enabled) {
					std::function<void()> fn = buttons[idx].onClick;
					if (fn) fn();
				}
				e.consume(this);
				return;
			}
			if (panningCanvas && panButton == GLFW_MOUSE_BUTTON_LEFT) {
				panningCanvas = false;
				panButton = 0;
				panRightPending = false;
				panRightMoved = false;
				e.consume(this);
				return;
			}
			if (dragging)
				finishDrag();
			if (marqueeCandidate || marqueeActive)
				finishMarquee();
		}
		OpaqueWidget::onButton(e);
	}

	void onHover(const HoverEvent& e) override {
		e.consume(this);
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		math::Vec pos = e.pos;
		if (inspectorRect.contains(pos)) {
			setInspectorScroll(inspectorScroll - (float) e.scrollDelta.y * 28.f);
			e.consume(this);
			return;
		}
		float leftContentY = viewsRect.pos.y + viewsRect.size.y + 38.f;
		if (paletteRect.contains(pos) && pos.y >= leftContentY) {
			patchScroll = std::max(0, patchScroll - (int) std::lround(e.scrollDelta.y * 28.0));
			pendingRebuild = true;
			e.consume(this);
			return;
		}
		if (canvasHoveredAt(pos)) {
			if (dragging || marqueeCandidate || marqueeActive || sourceDragCandidate || sourceDragActive || toolbarDragging || panningCanvas) {
				// Do not move the camera while a drag/marquee owns screen-space coordinates.
				e.consume(this);
				return;
			}
			int mods = APP->window->getMods();
			bool doZoom = nav::wheelZooms(nav::getSettings(), (mods & RACK_MOD_CTRL) != 0);
			if (doZoom) {
				float factor = nav::scrollZoomFactor(nav::getSettings(), e.scrollDelta.y);
				zoomCanvasBy(factor, canvasZoomPivot(pos));
			}
			else {
				math::Vec delta = e.scrollDelta;
#if !defined ARCH_MAC
				if ((mods & RACK_MOD_MASK) & GLFW_MOD_SHIFT)
					delta = delta.flip();
#endif
				panCanvasBy(delta);
			}
			e.consume(this);
			return;
		}
		e.consume(this);
	}

	void onDragStart(const DragStartEvent& e) override {
		if (panningCanvas || dragging || sourceDragCandidate || sourceDragActive || marqueeCandidate || marqueeActive)
			e.consume(this);
	}

	void onDragHover(const DragHoverEvent& e) override {
		if (panningCanvas) {
			if (panRightPending) {
				if (!panRightMoved) {
					panRightAccum = panRightAccum.plus(e.mouseDelta);
					if (panRightAccum.norm() <= 4.f) {
						e.consume(this);
						return;
					}
					panRightMoved = true;
					math::Vec delta = panRightAccum;
					panRightAccum = math::Vec(0.f, 0.f);
					panCanvasBy(delta);
				}
				else {
					panCanvasBy(e.mouseDelta);
				}
			}
			else {
				panCanvasBy(e.mouseDelta);
			}
			e.consume(this);
			return;
		}
		if (marqueeCandidate) {
			marqueeCurrent = e.pos;
			float dx = e.pos.x - marqueeStart.x;
			float dy = e.pos.y - marqueeStart.y;
			if (dx * dx + dy * dy > 16.f)
				marqueeActive = true;
			e.consume(this);
			return;
		}
		if (toolbarDragging) {
			toolbarDx = toolbarDragDx0 + (e.pos.x - toolbarDragStart.x);
			toolbarDy = toolbarDragDy0 + (e.pos.y - toolbarDragStart.y);
			updateToolbarLayout();
			e.consume(this);
			return;
		}
		if (sourceDragCandidate) {
			sourceDragPos = e.pos;
			if (!sourceDragActive) {
				float dx = e.pos.x - sourceDragStart.x;
				float dy = e.pos.y - sourceDragStart.y;
				if (dx * dx + dy * dy > 16.f)
					sourceDragActive = true;
			}
			e.consume(this);
			return;
		}
		if (dragging) {
			updateDrag(localToLogical(e.pos));
			e.consume(this);
			return;
		}
		OpaqueWidget::onDragHover(e);
	}

	void onDragEnd(const DragEndEvent& e) override {
		if (panningCanvas) {
			panningCanvas = false;
			panButton = 0;
			panRightPending = false;
			panRightMoved = false;
			e.consume(this);
			return;
		}
		if (marqueeCandidate || marqueeActive) {
			finishMarquee();
			e.consume(this);
			return;
		}
		if (toolbarDragging) {
			toolbarDragging = false;
			e.consume(this);
			return;
		}
		if (sourceDragActive) {
			finishSourceDrag();
			e.consume(this);
			return;
		}
		if (sourceDragCandidate) {
			sourceDragCandidate = false;
			sourceDragKind = 0;
			e.consume(this);
			return;
		}
		if (dragging) {
			finishDrag();
			e.consume(this);
			return;
		}
		OpaqueWidget::onDragEnd(e);
	}

	void nudgeSelected(double dx, double dy) {
		nudgeSelection(dx, dy);
	}


	void onSelectKey(const SelectKeyEvent& e) override {
		if (e.action != GLFW_PRESS && e.action != GLFW_REPEAT)
			return;
		bool pressed = (e.action == GLFW_PRESS);
		if (pressed && e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL)) {
			if (APP && APP->history)
				APP->history->undo();
			e.consume(this);
			return;
		}
		if (pressed && (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT) || e.isKeyCommand(GLFW_KEY_Y, RACK_MOD_CTRL))) {
			if (APP && APP->history)
				APP->history->redo();
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_F6)) {
			closeSelf();
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_ESCAPE) && (promptReplace || scriptAuthored || !design)) {
			closeSelf();
			e.consume(this);
			return;
		}
		if (promptReplace || scriptAuthored || !design) {
			e.consume(this);
			return;
		}
		if (pressed && nav::getSettings().handTool && e.isKeyCommand(GLFW_KEY_H, 0)) {
			if (APP && APP->scene)
				APP->scene->toggleHandMode();
			e.consume(this);
			return;
		}
		// Canvas navigation shortcuts (shared Rack/Design profiles)
		{
			bool navRack = nav::getSettings().shortcutsRack;
			bool navDesign = nav::getSettings().shortcutsDesign;
			bool navZoomOut = false;
			bool navZoomIn = false;
			bool navZoom100 = false;
			bool navFitAll = false;
			bool navFitSelection = false;
			if (navRack) {
				navZoomOut |= e.isKeyCommand(GLFW_KEY_MINUS, RACK_MOD_CTRL) || e.isKeyCommand(GLFW_KEY_KP_SUBTRACT, RACK_MOD_CTRL);
				navZoomIn |= e.isKeyCommand(GLFW_KEY_EQUAL, RACK_MOD_CTRL)
					|| e.isKeyCommand(GLFW_KEY_EQUAL, RACK_MOD_CTRL | GLFW_MOD_SHIFT)
					|| e.isKeyCommand(GLFW_KEY_KP_ADD, RACK_MOD_CTRL)
					|| e.isKeyCommand('+', RACK_MOD_CTRL);
				navZoom100 |= e.isKeyCommand(GLFW_KEY_0, RACK_MOD_CTRL) || e.isKeyCommand(GLFW_KEY_KP_0, RACK_MOD_CTRL);
				navFitAll |= e.isKeyCommand(GLFW_KEY_F4);
			}
			if (navDesign) {
				navZoomOut |= e.isKeyCommand(GLFW_KEY_MINUS, GLFW_MOD_SHIFT) || e.isKeyCommand(GLFW_KEY_KP_SUBTRACT, GLFW_MOD_SHIFT);
				navZoomIn |= e.isKeyCommand(GLFW_KEY_EQUAL, GLFW_MOD_SHIFT) || e.isKeyCommand('+', GLFW_MOD_SHIFT) || e.isKeyCommand(GLFW_KEY_KP_ADD, GLFW_MOD_SHIFT);
				navZoom100 |= e.isKeyCommand(GLFW_KEY_0, GLFW_MOD_SHIFT);
				navFitAll |= e.isKeyCommand(GLFW_KEY_1, GLFW_MOD_SHIFT);
				navFitSelection |= e.isKeyCommand(GLFW_KEY_2, GLFW_MOD_SHIFT);
			}
			if (navZoomOut) {
				zoomCanvasStep(-1, viewportRect.getCenter());
				e.consume(this);
				return;
			}
			if (navZoomIn) {
				zoomCanvasStep(1, viewportRect.getCenter());
				e.consume(this);
				return;
			}
			if (navZoom100) {
				zoomCanvas100();
				e.consume(this);
				return;
			}
			if (navFitAll) {
				fitCanvasAll();
				e.consume(this);
				return;
			}
			if (navFitSelection) {
				fitCanvasSelection();
				e.consume(this);
				return;
			}
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_F5)) {
			// Preview directly instead of forwarding a fake event
			if (!applyLocalDesign()) {
				e.consume(this);
				return;
			}
			if (presentation) {
				panelDesignerClose();
				presentationSetActive(true);
			}
			else {
				panelDesignerClose();
			}
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL)) {
			copySelection();
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_X, RACK_MOD_CTRL)) {
			cutSelection();
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_V, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			pasteClipboard(true);
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_V, RACK_MOD_CTRL)) {
			pasteClipboard(false);
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_D, RACK_MOD_CTRL)) {
			duplicateSelection();
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_A, RACK_MOD_CTRL)) {
			selectAllComponents();
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_DELETE) || e.isKeyCommand(GLFW_KEY_BACKSPACE)) {
			if (!selectedComps.empty())
				deleteSelection();
			e.consume(this);
			return;
		}
		if (pressed && e.isKeyCommand(GLFW_KEY_G)) {
			settings::designerShowGrid = !settings::designerShowGrid;
			settings::save();
			pendingRebuild = true;
			e.consume(this);
			return;
		}
		auto nudgeStep = [&]() {
			if (e.mods & (RACK_MOD_CTRL | GLFW_MOD_CONTROL))
				return (double) std::max(2, settings::designerGridSize);
			if (e.mods & GLFW_MOD_SHIFT)
				return 8.0;
			return 1.0;
		};
		bool arrowsAllowed = (e.mods & GLFW_MOD_ALT) == 0;
		if (selectedComps.empty() && nav::getSettings().arrowPan && arrowsAllowed) {
			float step = 32.f;
			if (e.mods & GLFW_MOD_SHIFT)
				step *= 4.f;
			if (e.mods & RACK_MOD_CTRL)
				step /= 4.f;
			if (e.key == GLFW_KEY_LEFT) { panCanvasViewDelta(math::Vec(-step, 0.f)); e.consume(this); return; }
			if (e.key == GLFW_KEY_RIGHT) { panCanvasViewDelta(math::Vec(step, 0.f)); e.consume(this); return; }
			if (e.key == GLFW_KEY_UP) { panCanvasViewDelta(math::Vec(0.f, -step)); e.consume(this); return; }
			if (e.key == GLFW_KEY_DOWN) { panCanvasViewDelta(math::Vec(0.f, step)); e.consume(this); return; }
		}
		double ns = nudgeStep();
		if (e.isKeyCommand(GLFW_KEY_LEFT)) { nudgeSelected(-ns, 0.0); e.consume(this); return; }
		if (e.isKeyCommand(GLFW_KEY_RIGHT)) { nudgeSelected(ns, 0.0); e.consume(this); return; }
		if (e.isKeyCommand(GLFW_KEY_UP)) { nudgeSelected(0.0, -ns); e.consume(this); return; }
		if (e.isKeyCommand(GLFW_KEY_DOWN)) { nudgeSelected(0.0, ns); e.consume(this); return; }
		if (pressed && e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			if (APP && APP->scene && APP->scene->isHandMode()) {
				APP->scene->toggleHandMode();
				e.consume(this);
				return;
			}
			if (!selectedComps.empty()) {
				clearSelection();
				pendingRebuild = true;
			}
			else {
				panelDesignerClose();
			}
			e.consume(this);
			return;
		}
		e.consume(this);
	}
};


} // anonymous namespace


widget::Widget* createPanelDesignerView() {
	return new DesignerWidget;
}


void bindDesignerScene(Scene* scene, widget::Widget* view) {
	if (!scene)
		return;
	DesignerTables& tables = designerTables();
	{
		std::lock_guard<std::mutex> lock(tables.mutex);
		auto old = tables.clipboard.find(scene);
		if (old != tables.clipboard.end())
			tables.clipboard.erase(old);
		auto existed = tables.designer.find(scene);
		if (existed != tables.designer.end() && existed->second.view) {
			if (DesignerWidget* oldWidget = dynamic_cast<DesignerWidget*>(existed->second.view)) {
				if (oldWidget->ownerScene == scene)
					oldWidget->ownerScene = NULL;
			}
		}
		DesignerState state;
		state.view = view;
		tables.designer[scene] = state;
		ensureClipboardLocked(tables, scene);
	}
	if (DesignerWidget* w = dynamic_cast<DesignerWidget*>(view))
		w->ownerScene = scene;
}


void unbindDesignerScene(Scene* scene) {
	if (!scene)
		return;
	// Flush pending clipboard persistence before dropping the per-scene state.
	flushDesignClipboardPersist(scene, true);
	DesignerTables& tables = designerTables();
	std::lock_guard<std::mutex> lock(tables.mutex);
	auto dit = tables.designer.find(scene);
	if (dit != tables.designer.end()) {
		if (DesignerWidget* w = dynamic_cast<DesignerWidget*>(dit->second.view)) {
			if (w->ownerScene == scene)
				w->ownerScene = NULL;
		}
		tables.designer.erase(dit);
	}
	auto cit = tables.clipboard.find(scene);
	if (cit != tables.clipboard.end())
		tables.clipboard.erase(cit);
}


bool panelDesignerIsActive() {
	Scene* scene = currentScene();
	if (!scene)
		return false;
	DesignerTables& tables = designerTables();
	std::lock_guard<std::mutex> lock(tables.mutex);
	auto it = tables.designer.find(scene);
	return it != tables.designer.end() && it->second.active && it->second.view != NULL;
}


bool panelDesignerGetTarget(bool* presentationOut, int64_t* subpatchIdOut) {
	Scene* scene = currentScene();
	if (!scene)
		return false;
	widget::Widget* view = NULL;
	{
		DesignerTables& tables = designerTables();
		std::lock_guard<std::mutex> lock(tables.mutex);
		auto it = tables.designer.find(scene);
		if (it == tables.designer.end() || !it->second.active || !it->second.view)
			return false;
		view = it->second.view;
	}
	DesignerWidget* w = dynamic_cast<DesignerWidget*>(view);
	if (!w)
		return false;
	if (presentationOut)
		*presentationOut = w->presentation;
	if (subpatchIdOut)
		*subpatchIdOut = w->subpatchId;
	return true;
}


static bool panelTargetIsScriptAuthored(bool presentation, int64_t subpatchId) {
	doc::Document* doc = (APP && APP->scene) ? APP->scene->getDocument() : NULL;
	if (!doc)
		return false;
	std::string source, design;
	if (presentation) {
		subpatch::Info* info = doc->presentationInfo();
		if (!info)
			return false;
		source = info->panelSource;
		design = info->panelDesign;
	}
	else {
		subpatch::Manager& sm = subpatch::get();
		auto it = sm.subpatches.find(subpatchId);
		if (it == sm.subpatches.end())
			return false;
		source = it->second.panelSource;
		design = it->second.panelDesign;
	}
	return !source.empty() && design.empty();
}


void panelDesignerOpen(bool presentation, int64_t subpatchId) {
	Scene* scene = currentScene();
	if (!scene)
		return;
	widget::Widget* view = NULL;
	{
		DesignerTables& tables = designerTables();
		std::lock_guard<std::mutex> lock(tables.mutex);
		auto it = tables.designer.find(scene);
		if (it == tables.designer.end() || !it->second.view)
			return;
		view = it->second.view;
	}
	flushDesignClipboardPersist(scene, true);
	presentationSetActive(false);
	DesignerWidget* w = dynamic_cast<DesignerWidget*>(view);
	if (!w)
		return;
	if (!presentation) {
		subpatch::Manager& sm = subpatch::get();
		if (subpatchId <= 0 || !sm.subpatches.count(subpatchId))
			return;
	}
	// Panels defined by AngelScript without a design model are not editable in the
	// WYSIWYG designer: open the script editor on the panel source instead.
	if (panelTargetIsScriptAuthored(presentation, subpatchId)) {
		if (panelDesignerIsActive())
			panelDesignerClose();
		scriptPanelOpenPanelSource(presentation, subpatchId);
		return;
	}
	w->presentation = presentation;
	w->subpatchId = presentation ? 0 : subpatchId;
	w->editView = 0;
	w->clearSelection();
	w->selectedMacro = -1;
	w->inspectorTab = 0;
	w->leftTab = 2;
	w->overviewMode = false;
	w->toolbarDx = 0.f;
	w->toolbarDy = 0.f;
	w->toolbarDragging = false;
	w->viewUserZoom = 1.0;
	w->viewUserPanX = 0.0;
	w->viewUserPanY = 0.0;
	w->panningCanvas = false;
	w->panButton = 0;
	w->panRightPending = false;
	w->panRightMoved = false;
	w->inspectorScroll = 0.f;
	w->patchScroll = 0;
	w->lastError.clear();
	w->dragging = false;
	w->dragChanged = false;
	w->marqueeCandidate = false;
	w->marqueeActive = false;
	w->sourceDragCandidate = false;
	w->sourceDragActive = false;
	w->sourceDragKind = 0;
	w->pressedButton = -1;
	w->pressedSourceRow = -1;
	w->pressedViewCardIndex = -1;
	{
		DesignerTables& tables = designerTables();
		std::lock_guard<std::mutex> lock(tables.mutex);
		auto it = tables.designer.find(scene);
		if (it == tables.designer.end() || it->second.view != w)
			return;
		it->second.active = true;
	}
	w->show();
	w->loadFromStored();
	if (APP && APP->event)
		APP->event->setSelectedWidget(w);
}


void panelDesignerClose() {
	Scene* scene = currentScene();
	if (!scene)
		return;
	flushDesignClipboardPersist(scene, true);
	widget::Widget* view = NULL;
	{
		DesignerTables& tables = designerTables();
		std::lock_guard<std::mutex> lock(tables.mutex);
		auto it = tables.designer.find(scene);
		if (it != tables.designer.end()) {
			view = it->second.view;
			it->second.active = false;
		}
	}
	if (view) {
		if (DesignerWidget* w = dynamic_cast<DesignerWidget*>(view)) {
			w->clearUi();
			w->destroyDesign();
		}
		view->hide();
	}
	if (APP && APP->event)
		APP->event->setSelectedWidget(NULL);
}


} // namespace app
} // namespace rack
