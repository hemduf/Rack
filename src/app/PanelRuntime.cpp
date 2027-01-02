#include <app/PanelRuntime.hpp>
#include "../internal_hooks.hpp"
#include <ui/Style.hpp>
#include <app/AudioAnalysis.hpp>
#include <app/PanelAssets.hpp>
#include <app/Document.hpp>
#include <app/ScriptRuntime.hpp>
#include <app/Subpatch.hpp>
#include <app/Theme.hpp>
#include <app/Scene.hpp>
#include <app/PresentationView.hpp>
#include <app/RackWidget.hpp>
#include <app/ModuleWidget.hpp>
#include <context.hpp>
#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <engine/ParamQuantity.hpp>
#include <history.hpp>
#include <system.hpp>
#include <color.hpp>
#include <string.hpp>
#include <asset.hpp>
#include <settings.hpp>
#include <ui/Icon.hpp>
#include <ui/common.hpp>
#include <window/Window.hpp>

#include "../UiCaches.hpp"

#include <angelscript.h>
#include <scriptarray/scriptarray.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>


namespace rack {
namespace app {
namespace panel {


////////////////////
// Helpers
////////////////////


static void scriptError(const std::string& msg) {
	asIScriptContext* ctx = asGetActiveContext();
	if (ctx)
		ctx->SetException(msg.c_str(), false);
}


static bool checkBuilding(Panel* panel, const char* what) {
	if (!panel)
		return false;
	if (!panel->building) {
		scriptError(std::string(what) + " can only be called from buildPanel(Panel@ p)");
		return false;
	}
	return true;
}


static bool finiteNumber(double v) {
	return std::isfinite(v);
}


static double clamp01(double v) {
	if (!(v > 0.0)) return 0.0;
	if (v > 1.0) return 1.0;
	return v;
}


static bool checkFinite(double v, const char* what) {
	if (!finiteNumber(v)) {
		scriptError(std::string(what) + " must be a finite number");
		return false;
	}
	return true;
}


static std::string lowerStr(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char) std::tolower(c); });
	return s;
}


static inline int hexNibble(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}


static inline bool colorNameEq(const char* s, size_t len, const char* lit) {
	size_t i = 0;
	for (; i < len && lit[i]; i++) {
		char c = s[i];
		if (c >= 'A' && c <= 'Z') c = (char) (c - 'A' + 'a');
		if (c != lit[i]) return false;
	}
	return i == len && lit[i] == '\0';
}


static bool parseColorRaw(const std::string& input, NVGcolor* out) {
	const char* raw = input.c_str();
	size_t len = input.size();
	size_t start = 0;
	while (start < len && std::isspace((unsigned char) raw[start])) start++;
	while (len > start && std::isspace((unsigned char) raw[len - 1])) len--;
	if (start >= len) return false;
	const char* p = raw + start;
	size_t n = len - start;
	if (p[0] == '#') {
		if (n == 4) {
			int r = hexNibble(p[1]); int g = hexNibble(p[2]); int b = hexNibble(p[3]);
			if (r < 0 || g < 0 || b < 0) return false;
			*out = nvgRGBA((unsigned char) (r * 17), (unsigned char) (g * 17), (unsigned char) (b * 17), 255);
			return true;
		}
		if (n == 7 || n == 9) {
			int r1 = hexNibble(p[1]); int r0 = hexNibble(p[2]);
			int g1 = hexNibble(p[3]); int g0 = hexNibble(p[4]);
			int b1 = hexNibble(p[5]); int b0 = hexNibble(p[6]);
			if (r1 < 0 || r0 < 0 || g1 < 0 || g0 < 0 || b1 < 0 || b0 < 0) return false;
			int al = 255;
			if (n == 9) {
				int a1 = hexNibble(p[7]); int a0 = hexNibble(p[8]);
				if (a1 < 0 || a0 < 0) return false;
				al = a1 * 16 + a0;
			}
			*out = nvgRGBA((unsigned char) (r1 * 16 + r0), (unsigned char) (g1 * 16 + g0), (unsigned char) (b1 * 16 + b0), (unsigned char) al);
			return true;
		}
		return false;
	}
	if (colorNameEq(p, n, "transparent") || colorNameEq(p, n, "none")) { *out = nvgRGBA(0, 0, 0, 0); return true; }
	if (colorNameEq(p, n, "white")) { *out = nvgRGB(0xff, 0xff, 0xff); return true; }
	if (colorNameEq(p, n, "black")) { *out = nvgRGB(0x00, 0x00, 0x00); return true; }
	if (colorNameEq(p, n, "red")) { *out = nvgRGB(0xff, 0x00, 0x00); return true; }
	if (colorNameEq(p, n, "green")) { *out = nvgRGB(0x00, 0xff, 0x00); return true; }
	if (colorNameEq(p, n, "blue")) { *out = nvgRGB(0x00, 0x00, 0xff); return true; }
	if (colorNameEq(p, n, "yellow")) { *out = nvgRGB(0xff, 0xff, 0x00); return true; }
	if (colorNameEq(p, n, "orange")) { *out = nvgRGB(0xff, 0xa5, 0x00); return true; }
	if (colorNameEq(p, n, "cyan")) { *out = nvgRGB(0x00, 0xff, 0xff); return true; }
	if (colorNameEq(p, n, "magenta")) { *out = nvgRGB(0xff, 0x00, 0xff); return true; }
	if (colorNameEq(p, n, "gray") || colorNameEq(p, n, "grey")) { *out = nvgRGB(0x80, 0x80, 0x80); return true; }
	return false;
}

static NVGcolor parseColor(const std::string& input, NVGcolor fallback) {
	NVGcolor parsed;
	return parseColorRaw(input, &parsed) ? parsed : fallback;
}


static std::string hexColor(NVGcolor c) {
	return color::toHexString(c);
}


static std::string rgbaString(int r, int g, int b, int a) {
	if (r < 0) r = 0; else if (r > 255) r = 255;
	if (g < 0) g = 0; else if (g > 255) g = 255;
	if (b < 0) b = 0; else if (b > 255) b = 255;
	if (a < 0) a = 0; else if (a > 255) a = 255;
	static const char hex[] = "0123456789abcdef";
	char buf[9];
	buf[0] = '#';
	buf[1] = hex[(r >> 4) & 15]; buf[2] = hex[r & 15];
	buf[3] = hex[(g >> 4) & 15]; buf[4] = hex[g & 15];
	buf[5] = hex[(b >> 4) & 15]; buf[6] = hex[b & 15];
	buf[7] = hex[(a >> 4) & 15]; buf[8] = hex[a & 15];
	return std::string(buf, 9);
}


struct PanelFontHandles {
	int regular = -1;
	int semi = -1;
};

struct PanelFontEntry {
	window::Window* window = NULL;
	uint64_t generation = 0;
	int regular = -1;
	int semi = -1;
	bool valid = false;
};

static std::mutex gPanelFontsMutex;
static std::map<NVGcontext*, PanelFontEntry> gPanelFontEntries;

// Fast-path POD thread-local cache keyed by context/window/generation.
static thread_local NVGcontext* tPanelFontVg = NULL;
static thread_local window::Window* tPanelFontWin = NULL;
static thread_local uint64_t tPanelFontGen = 0;
static thread_local int tPanelFontRegular = -1;
static thread_local int tPanelFontSemi = -1;
static thread_local bool tPanelFontValid = false;


static uint64_t panelFontGeneration(window::Window* window, NVGcontext* vg) {
	if (!window)
		return 0;
	if (vg == window->vg || vg == window->fbVg)
		return window::getRenderContextGeneration();
	return 0;
}


static PanelFontHandles panelFontsFor(NVGcontext* vg) {
	PanelFontHandles result;
	if (!vg)
		return result;
	window::Window* win = (APP && APP->window) ? APP->window : NULL;
	uint64_t gen = panelFontGeneration(win, vg);
	if (tPanelFontValid && tPanelFontVg == vg && tPanelFontWin == win && tPanelFontGen == gen) {
		result.regular = tPanelFontRegular;
		result.semi = tPanelFontSemi;
		return result;
	}
	std::lock_guard<std::mutex> lock(gPanelFontsMutex);
	PanelFontEntry& entry = gPanelFontEntries[vg];
	if (!win) {
		if (entry.valid) {
			result.regular = entry.regular;
			result.semi = entry.semi;
			return result;
		}
		return result;
	}
	if (!entry.valid || entry.window != win || entry.generation != gen) {
		entry.window = win;
		entry.generation = gen;
		entry.regular = ui::style::fontId(vg, ui::style::FONT_REGULAR);
		entry.semi = ui::style::fontId(vg, ui::style::FONT_SEMIBOLD);
		if (entry.regular < 0 && win->uiFont)
			entry.regular = win->uiFont->handle;
		if (entry.semi < 0)
			entry.semi = entry.regular;
		if (entry.regular < 0)
			entry.regular = entry.semi;
		entry.valid = true;
	}
	tPanelFontVg = vg;
	tPanelFontWin = win;
	tPanelFontGen = gen;
	tPanelFontRegular = entry.regular;
	tPanelFontSemi = entry.semi;
	tPanelFontValid = true;
	result.regular = entry.regular;
	result.semi = entry.semi;
	return result;
}


static void clearPanelFontCache(NVGcontext* vg) {
	{
		std::lock_guard<std::mutex> lock(gPanelFontsMutex);
		gPanelFontEntries.erase(vg);
	}
	if (tPanelFontVg == vg) {
		tPanelFontValid = false;
		tPanelFontVg = NULL;
		tPanelFontWin = NULL;
		tPanelFontGen = 0;
		tPanelFontRegular = -1;
		tPanelFontSemi = -1;
	}
}


static void panelText(NVGcontext* vg, const std::string& text, float x, float y, float size, bool bold,
                      NVGcolor color, int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE) {
	if (text.empty() || !vg)
		return;
	PanelFontHandles fonts = panelFontsFor(vg);
	int font = bold ? fonts.semi : fonts.regular;
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, text.c_str(), NULL);
}


static float panelMeasureText(NVGcontext* vg, const std::string& text, float size, bool bold) {
	if (text.empty() || !vg)
		return 0.f;
	PanelFontHandles fonts = panelFontsFor(vg);
	int font = bold ? fonts.semi : fonts.regular;
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
}


static float panelMeasureTextSpaced(NVGcontext* vg, const std::string& text, float size, bool bold, float spacing) {
	if (text.empty() || !vg)
		return 0.f;
	PanelFontHandles fonts = panelFontsFor(vg);
	int font = bold ? fonts.semi : fonts.regular;
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextLetterSpacing(vg, spacing);
	float w = nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
	nvgTextLetterSpacing(vg, 0.f);
	return w;
}


static void panelSpacedText(NVGcontext* vg, const std::string& text, float x, float y, float size, bool bold,
                            NVGcolor color, int align, float spacing) {
	if (text.empty() || !vg)
		return;
	PanelFontHandles fonts = panelFontsFor(vg);
	int font = bold ? fonts.semi : fonts.regular;
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgTextLetterSpacing(vg, spacing);
	nvgText(vg, x, y, text.c_str(), NULL);
	nvgTextLetterSpacing(vg, 0.f);
}


struct EllipsizeCacheEntry {
	char key[96];
	uint8_t keyLen;
	char out[96];
	uint8_t outLen;
	float size;
	float maxWidth;
	bool bold;
	int fontRegular;
	int fontSemi;
	NVGcontext* vg;
	uint64_t generation;
	bool valid;
};
static thread_local EllipsizeCacheEntry gEllipsizeCache[128];

static size_t utf8CodepointOffset(const std::string& s, size_t codepoints) {
	size_t count = 0;
	size_t i = 0;
	while (i < s.size() && count < codepoints) {
		i++;
		while (i < s.size() && (((unsigned char) s[i]) & 0xC0) == 0x80)
			i++;
		count++;
	}
	return i;
}

static std::string ellipsizeText(NVGcontext* vg, const std::string& text, float size, bool bold, float maxWidth) {
	if (text.empty() || maxWidth <= 0.f)
		return "";
	PanelFontHandles fonts = panelFontsFor(vg);
	uint64_t generation = panelFontGeneration((APP && APP->window) ? APP->window : NULL, vg);
	if (panelMeasureText(vg, text, size, bold) <= maxWidth)
		return text;
	bool cacheable = text.size() < sizeof(gEllipsizeCache[0].key);
	EllipsizeCacheEntry* entry = NULL;
	if (cacheable) {
		uint32_t h = 2166136261u;
		for (size_t i = 0; i < text.size(); i++) {
			h ^= (uint8_t) text[i];
			h *= 16777619u;
		}
		uint32_t bits = 0;
		std::memcpy(&bits, &size, sizeof(bits));
		h ^= bits; h *= 16777619u;
		std::memcpy(&bits, &maxWidth, sizeof(bits));
		h ^= bits; h *= 16777619u;
		h ^= bold ? 0x9e3779b9u : 0u;
		entry = &gEllipsizeCache[h & 127u];
		if (entry->valid && entry->keyLen == text.size() && entry->size == size &&
		    entry->maxWidth == maxWidth && entry->bold == bold &&
		    entry->vg == vg && entry->generation == generation &&
		    entry->fontRegular == fonts.regular && entry->fontSemi == fonts.semi &&
		    std::memcmp(entry->key, text.data(), text.size()) == 0) {
			return std::string(entry->out, entry->outLen);
		}
	}
	size_t cpCount = 0;
	for (size_t i = 0; i < text.size(); i++) {
		if ((((unsigned char) text[i]) & 0xC0) != 0x80)
			cpCount++;
	}
	size_t lo = 0;
	size_t hi = cpCount;
	std::string candidate;
	candidate.reserve(text.size() + 3);
	while (lo < hi) {
		size_t mid = lo + (hi - lo + 1) / 2;
		size_t off = utf8CodepointOffset(text, mid);
		candidate.assign(text, 0, off);
		candidate.append("…");
		if (panelMeasureText(vg, candidate, size, bold) <= maxWidth)
			lo = mid;
		else
			hi = mid - 1;
	}
	size_t off = utf8CodepointOffset(text, lo);
	std::string result(text, 0, off);
	result.append("…");
	if (entry && result.size() < sizeof(entry->out)) {
		std::memcpy(entry->key, text.data(), text.size());
		entry->keyLen = (uint8_t) text.size();
		std::memcpy(entry->out, result.data(), result.size());
		entry->outLen = (uint8_t) result.size();
		entry->size = size;
		entry->maxWidth = maxWidth;
		entry->bold = bold;
		entry->fontRegular = fonts.regular;
		entry->fontSemi = fonts.semi;
		entry->vg = vg;
		entry->generation = generation;
		entry->valid = true;
	}
	return result;
}


static void applyFill(Canvas* c) {
	if (!c || !c->vg)
		return;
	if (c->fillSolid)
		nvgFillColor(c->vg, c->fillColor);
	else
		nvgFillPaint(c->vg, c->fillPaint);
}


static void applyStroke(Canvas* c, const std::string& color, double width) {
	if (!c || !c->vg)
		return;
	if (!color.empty())
		nvgStrokeColor(c->vg, parseColor(color, c->strokeColor));
	else if (c->strokeSolid)
		nvgStrokeColor(c->vg, c->strokeColor);
	else
		nvgStrokePaint(c->vg, c->strokePaint);
	nvgStrokeWidth(c->vg, width > 0.0 ? (float) width : c->strokeWidth);
}


void Canvas::resetPaint() {
	NVGcolor fg = nvgRGB(0xf0, 0xf0, 0xf0);
	{
		std::lock_guard<std::recursive_mutex> lock(ui::blendish::mutex());
		const BNDtheme* t = bndGetTheme();
		if (t)
			fg = t->regularTheme.textColor;
	}
	fillColor = fg;
	strokeColor = fg;
	fillSolid = true;
	strokeSolid = true;
	strokeWidth = 1.f;
	textAlignH = 0;
	textAlignV = 1;
	fontWeight = 0;
	fontSize = 10.f;
	saveDepth = 0;
	lineCap = 0;
	lineJoin = 0;
	nestedRenderSkipped = false;
	if (vg) {
		nvgLineCap(vg, 0);
		nvgLineJoin(vg, 0);
	}
}


const char* componentKindName(ComponentKind kind) {
	switch (kind) {
		case ComponentKind::Knob: return "knob";
		case ComponentKind::Slider: return "slider";
		case ComponentKind::Button: return "button";
		case ComponentKind::Toggle: return "toggle";
		case ComponentKind::Label: return "label";
		case ComponentKind::Led: return "led";
		case ComponentKind::Meter: return "meter";
		case ComponentKind::Display: return "display";
		case ComponentKind::Custom: return "custom";
		case ComponentKind::Image: return "image";
		case ComponentKind::Filmstrip: return "filmstrip";
		case ComponentKind::Oscilloscope: return "oscilloscope";
		case ComponentKind::Waveform: return "waveform";
		case ComponentKind::Spectrum: return "spectrum";
		case ComponentKind::Spectrogram: return "spectrogram";
		case ComponentKind::Loudness: return "loudness";
		case ComponentKind::Vu: return "vu";
		case ComponentKind::Stereometer: return "stereometer";
	}
	return "component";
}


static bool componentIsContinuous(const Component* c) {
	if (!c)
		return false;
	if (c->kind == ComponentKind::Knob || c->kind == ComponentKind::Slider)
		return true;
	return c->kind == ComponentKind::Filmstrip && (c->behavior == "knob" || c->behavior == "slider");
}
static bool componentIsButton(const Component* c) {
	if (!c)
		return false;
	if (c->kind == ComponentKind::Button)
		return true;
	return c->kind == ComponentKind::Filmstrip && c->behavior == "button";
}
static bool componentIsToggle(const Component* c) {
	if (!c)
		return false;
	if (c->kind == ComponentKind::Toggle)
		return true;
	return c->kind == ComponentKind::Filmstrip && c->behavior == "toggle";
}
static bool componentIsClickable(const Component* c) {
	return componentIsButton(c) || componentIsToggle(c);
}
static bool componentIsStaticImage(const Component* c) {
	if (!c)
		return true;
	if (c->kind == ComponentKind::Image)
		return true;
	return c->kind == ComponentKind::Filmstrip && c->behavior == "static";
}


static const char* kindPrefix(ComponentKind kind) {
	switch (kind) {
		case ComponentKind::Knob: return "knob";
		case ComponentKind::Slider: return "slider";
		case ComponentKind::Button: return "button";
		case ComponentKind::Toggle: return "toggle";
		case ComponentKind::Label: return "label";
		case ComponentKind::Led: return "led";
		case ComponentKind::Meter: return "meter";
		case ComponentKind::Display: return "display";
		case ComponentKind::Custom: return "custom";
		case ComponentKind::Image: return "image";
		case ComponentKind::Filmstrip: return "filmstrip";
		case ComponentKind::Oscilloscope: return "scope";
		case ComponentKind::Waveform: return "waveform";
		case ComponentKind::Spectrum: return "spectrum";
		case ComponentKind::Spectrogram: return "spectrogram";
		case ComponentKind::Loudness: return "loudness";
		case ComponentKind::Vu: return "vu";
		case ComponentKind::Stereometer: return "stereometer";
	}
	return "component";
}


// Script handle keep-alive stored directly on the object (UI thread only, no global map/mutex).
template <class T>
static T* retainScriptHandle(T* obj) {
	if (!obj)
		return NULL;
	if (obj->scriptRefCount == 0) {
		try {
			obj->scriptKeepAlive = obj->shared_from_this();
		}
		catch (const std::bad_weak_ptr&) {
			// Not owned by a shared_ptr (rare test/stack object): no keep-alive needed.
		}
	}
	obj->scriptRefCount++;
	return obj;
}

template <class T>
static void releaseScriptHandle(T* obj) {
	if (!obj || obj->scriptRefCount <= 0)
		return;
	if (--obj->scriptRefCount == 0)
		obj->scriptKeepAlive.reset();
}

static void Panel_scriptAddRef(Panel* self) { retainScriptHandle(self); }
static void Panel_scriptRelease(Panel* self) { releaseScriptHandle(self); }
static void Component_scriptAddRef(Component* self) { retainScriptHandle(self); }
static void Component_scriptRelease(Component* self) { releaseScriptHandle(self); }
static void Macro_scriptAddRef(Macro* self) { retainScriptHandle(self); }
static void Macro_scriptRelease(Macro* self) { releaseScriptHandle(self); }
static void CanvasImage_scriptAddRef(CanvasImage* self) { retainScriptHandle(self); }
static void CanvasImage_scriptRelease(CanvasImage* self) { releaseScriptHandle(self); }
static void Path_scriptAddRef(Path* self) { retainScriptHandle(self); }
static void Path_scriptRelease(Path* self) { releaseScriptHandle(self); }
static void Canvas_scriptAddRef(Canvas* self) { retainScriptHandle(self); }
static void Canvas_scriptRelease(Canvas* self) { releaseScriptHandle(self); }
static void MouseEvent_scriptAddRef(PanelMouseEvent* self) { retainScriptHandle(self); }
static void MouseEvent_scriptRelease(PanelMouseEvent* self) { releaseScriptHandle(self); }
static void KeyEvent_scriptAddRef(PanelKeyEvent* self) { retainScriptHandle(self); }
static void KeyEvent_scriptRelease(PanelKeyEvent* self) { releaseScriptHandle(self); }
static void TextEvent_scriptAddRef(PanelTextEvent* self) { retainScriptHandle(self); }
static void TextEvent_scriptRelease(PanelTextEvent* self) { releaseScriptHandle(self); }


/** Per-Document/Context panel resource accounting. Kept in a synchronized
side table keyed by Document* (or Context* when no Document is available) so
each instance gets independent CanvasImage registries and Path budgets. */
struct PathQuota {
	int objects = 0;
	size_t commands = 0;
};

struct PanelOwnerState {
	doc::Document* doc = nullptr;
	Context* context = nullptr;
	std::shared_ptr<PathQuota> pathQuota;
	std::set<CanvasImage*> images;

	PanelOwnerState() : pathQuota(std::make_shared<PathQuota>()) {}
};

struct CanvasImageOwnerRecord {
	std::shared_ptr<PanelOwnerState> owner;
	std::weak_ptr<CanvasImage> image;
};


static std::mutex gPanelOwnerMutex;
static std::map<void*, std::shared_ptr<PanelOwnerState>> gPanelOwners;
static std::map<const Path*, std::shared_ptr<PathQuota>> gPathOwners;
static std::map<CanvasImage*, CanvasImageOwnerRecord> gCanvasImageOwners;


static void* currentPanelOwnerKey(doc::Document** docOut, Context** contextOut) {
	Context* context = contextGet();
	doc::Document* doc = doc::get();
	if (docOut)
		*docOut = doc;
	if (contextOut)
		*contextOut = context;
	return doc ? (void*) doc : (void*) context;
}


static std::shared_ptr<PanelOwnerState> getCurrentPanelOwnerState() {
	doc::Document* doc = NULL;
	Context* context = NULL;
	void* key = currentPanelOwnerKey(&doc, &context);
	if (!key) {
		// Never insert a NULL-keyed entry into gPanelOwners. Ownerless scripts
		// still get a valid quota/registry bucket that lives outside the map.
		static std::shared_ptr<PanelOwnerState> fallback = std::make_shared<PanelOwnerState>();
		return fallback;
	}
	std::lock_guard<std::mutex> lock(gPanelOwnerMutex);
	std::shared_ptr<PanelOwnerState>& shared = gPanelOwners[key];
	if (!shared) {
		shared = std::make_shared<PanelOwnerState>();
		shared->doc = doc;
		shared->context = context;
	}
	else {
		if (!shared->doc && doc)
			shared->doc = doc;
		if (!shared->context && context)
			shared->context = context;
	}
	return shared;
}


CanvasImage::~CanvasImage() {
	std::lock_guard<std::mutex> lock(gPanelOwnerMutex);
	auto it = gCanvasImageOwners.find(this);
	if (it != gCanvasImageOwners.end()) {
		if (it->second.owner)
			it->second.owner->images.erase(this);
		gCanvasImageOwners.erase(it);
	}
}


static void releaseCanvasImageFramebuffer(CanvasImage* img, NVGcontext* explicitContext = nullptr) {
	if (!img)
		return;
	if (img->fb) {
		bool canDelete = false;
		if (explicitContext) {
			canDelete = (img->fbCtx == explicitContext);
		}
		else if (APP && APP->window && img->fbCtx == APP->window->vg) {
			uint64_t gen = window::getRenderContextGeneration();
			canDelete = (gen != 0 && img->fbGeneration == gen);
		}
		if (canDelete)
			nvgluDeleteFramebuffer(img->fb);
		else
			std::free(img->fb);
		img->fb = nullptr;
	}
	img->fbCtx = nullptr;
	img->fbGeneration = 0;
	img->fbWidth = 0;
	img->fbHeight = 0;
	img->valid = false;
	img->dirty = true;
	img->failed = false;
	img->rendering = false;
}


static void releasePanelOwnersMatching(doc::Document* doc, Context* context) {
	std::vector<std::shared_ptr<CanvasImage>> imagesToRelease;
	{
		std::lock_guard<std::mutex> lock(gPanelOwnerMutex);
		auto collectOwnerImages = [&](const std::shared_ptr<PanelOwnerState>& state) {
			if (!state)
				return;
			for (CanvasImage* img : state->images) {
				auto rit = gCanvasImageOwners.find(img);
				if (rit != gCanvasImageOwners.end()) {
					// Pin the CanvasImage before unlocking so a concurrent
					// destruction cannot invalidate the release below.
					if (std::shared_ptr<CanvasImage> pinned = rit->second.image.lock())
						imagesToRelease.push_back(std::move(pinned));
					gCanvasImageOwners.erase(rit);
				}
			}
			state->images.clear();
		};
		for (auto it = gPanelOwners.begin(); it != gPanelOwners.end();) {
			std::shared_ptr<PanelOwnerState> state = it->second;
			bool match = false;
			if (doc && it->first == (void*) doc)
				match = true;
			if (context && (it->first == (void*) context || (state && state->context == context)))
				match = true;
			if (!match) {
				++it;
				continue;
			}
			collectOwnerImages(state);
			it = gPanelOwners.erase(it);
		}
		// Also clean up records whose owner state was already detached from the
		// owner map (e.g. registration raced with teardown).
		for (auto it = gCanvasImageOwners.begin(); it != gCanvasImageOwners.end();) {
			std::shared_ptr<PanelOwnerState> state = it->second.owner;
			bool match = false;
			if (doc && state && state->doc == doc)
				match = true;
			if (context && state && state->context == context)
				match = true;
			if (!match) {
				++it;
				continue;
			}
			if (std::shared_ptr<CanvasImage> pinned = it->second.image.lock())
				imagesToRelease.push_back(std::move(pinned));
			it = gCanvasImageOwners.erase(it);
		}
	}
	// Release GL resources only after ownership entries are removed, and
	// without holding gPanelOwnerMutex because cleanup can re-enter.
	for (auto& img : imagesToRelease) {
		if (img)
			releaseCanvasImageFramebuffer(img.get());
	}
}


void releaseRenderResourcesForContext(NVGcontext* vg) {
	if (!vg)
		return;
	std::vector<std::shared_ptr<CanvasImage>> snapshot;
	{
		std::lock_guard<std::mutex> lock(gPanelOwnerMutex);
		snapshot.reserve(gCanvasImageOwners.size());
		for (auto& pair : gCanvasImageOwners) {
			if (std::shared_ptr<CanvasImage> pinned = pair.second.image.lock())
				snapshot.push_back(std::move(pinned));
		}
	}
	NVGcontext* fbVg = NULL;
	if (APP && APP->window && APP->window->vg == vg)
		fbVg = APP->window->fbVg;
	for (auto& img : snapshot) {
		if (!img)
			continue;
		if (img->fbCtx == vg)
			releaseCanvasImageFramebuffer(img.get(), vg);
		else if (fbVg && img->fbCtx == fbVg)
			releaseCanvasImageFramebuffer(img.get(), fbVg);
	}
	auto releaseCaches = [&](NVGcontext* ctx) {
		if (!ctx)
			return;
		clearPanelFontCache(ctx);
		internal_hooks::releaseScriptPanelRenderCaches(ctx);
		internal_hooks::releaseNodalViewRenderCaches(ctx);
	};
	releaseCaches(vg);
	if (fbVg && fbVg != vg)
		releaseCaches(fbVg);
}


////////////////////
// Path objects
////////////////////


Path::~Path() {
	size_t n = commands.capacity();
	std::lock_guard<std::mutex> lock(gPanelOwnerMutex);
	auto it = gPathOwners.find(this);
	if (it == gPathOwners.end())
		return;
	std::shared_ptr<PathQuota> quota = it->second;
	gPathOwners.erase(it);
	if (!quota)
		return;
	if (n > 0) {
		if (quota->commands >= n)
			quota->commands -= n;
		else
			quota->commands = 0;
	}
	if (quota->objects > 0)
		quota->objects--;
}


static Path* Path_factory() {
	std::shared_ptr<PanelOwnerState> state = getCurrentPanelOwnerState();
	std::shared_ptr<Path> path = std::make_shared<Path>();
	bool limitReached = false;
	{
		std::lock_guard<std::mutex> lock(gPanelOwnerMutex);
		if (state->pathQuota->objects >= kMaxPathObjects) {
			limitReached = true;
		}
		else {
			state->pathQuota->objects++;
			gPathOwners[path.get()] = state->pathQuota;
		}
	}
	if (limitReached) {
		scriptError("Path object limit reached (4096)");
		return NULL;
	}
	return retainScriptHandle(path.get());
}


static bool Path_checkCapacity(Path* self, size_t add) {
	if (!self)
		return false;
	if (add > (size_t) kMaxPathCommands || self->commands.size() + add > (size_t) kMaxPathCommands) {
		scriptError("Path command limit reached (32768)");
		return false;
	}
	size_t needed = self->commands.size() + add;
	size_t oldCap = self->commands.capacity();
	if (needed <= oldCap)
		return true;
	size_t newCap = needed;
	if (oldCap > 0 && oldCap * 2 > newCap)
		newCap = std::min<size_t>((size_t) kMaxPathCommands, oldCap * 2);
	else if (oldCap == 0 && newCap < 16)
		newCap = std::min<size_t>((size_t) kMaxPathCommands, 16);
	bool memoryLimit = false;
	{
		std::lock_guard<std::mutex> lock(gPanelOwnerMutex);
		std::shared_ptr<PathQuota> quota;
		auto it = gPathOwners.find(self);
		if (it != gPathOwners.end())
			quota = it->second;
		size_t delta = newCap - oldCap;
		if (quota && quota->commands + delta > kMaxTotalPathCommands) {
			newCap = needed;
			delta = newCap - oldCap;
			if (quota->commands + delta > kMaxTotalPathCommands) {
				memoryLimit = true;
			}
		}
		if (!memoryLimit) {
			self->commands.reserve(newCap);
			size_t actual = self->commands.capacity();
			if (quota && actual > oldCap)
				quota->commands += actual - oldCap;
		}
	}
	if (memoryLimit) {
		scriptError("Path command memory limit reached");
		return false;
	}
	return true;
}


static void Path_pushCommand(Path* self, const PathCommand& cmd) {
	self->commands.push_back(cmd);
}


static void Path_reset(Path* self) {
	if (!self)
		return;
	// Keep reserved storage for reuse; retained capacity remains charged against
	// this document/context Path memory budget until the Path is destroyed.
	self->commands.clear();
}
static int Path_getCommandCount(const Path* self) { return self ? (int) self->commands.size() : 0; }
static bool Path_getEmpty(const Path* self) { return !self || self->commands.empty(); }


static void Path_moveTo(Path* self, double x, double y) {
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !Path_checkCapacity(self, 1))
		return;
	PathCommand cmd;
	cmd.type = PathCommand::MoveTo;
	cmd.a = (float) x;
	cmd.b = (float) y;
	Path_pushCommand(self, cmd);
}
static void Path_lineTo(Path* self, double x, double y) {
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !Path_checkCapacity(self, 1))
		return;
	PathCommand cmd;
	cmd.type = PathCommand::LineTo;
	cmd.a = (float) x;
	cmd.b = (float) y;
	Path_pushCommand(self, cmd);
}
static void Path_quadTo(Path* self, double cx, double cy, double x, double y) {
	if (!checkFinite(cx, "cx") || !checkFinite(cy, "cy") || !checkFinite(x, "x") || !checkFinite(y, "y") ||
	    !Path_checkCapacity(self, 1))
		return;
	PathCommand cmd;
	cmd.type = PathCommand::QuadTo;
	cmd.a = (float) cx;
	cmd.b = (float) cy;
	cmd.c = (float) x;
	cmd.d = (float) y;
	Path_pushCommand(self, cmd);
}
static void Path_cubicTo(Path* self, double c1x, double c1y, double c2x, double c2y, double x, double y) {
	if (!checkFinite(c1x, "c1x") || !checkFinite(c1y, "c1y") || !checkFinite(c2x, "c2x") || !checkFinite(c2y, "c2y") ||
	    !checkFinite(x, "x") || !checkFinite(y, "y") || !Path_checkCapacity(self, 1))
		return;
	PathCommand cmd;
	cmd.type = PathCommand::CubicTo;
	cmd.a = (float) c1x;
	cmd.b = (float) c1y;
	cmd.c = (float) c2x;
	cmd.d = (float) c2y;
	cmd.e = (float) x;
	cmd.f = (float) y;
	Path_pushCommand(self, cmd);
}
static void Path_arc(Path* self, double cx, double cy, double r, double a0, double a1, int dir) {
	if (!checkFinite(cx, "cx") || !checkFinite(cy, "cy") || !checkFinite(r, "r") || !checkFinite(a0, "a0") ||
	    !checkFinite(a1, "a1") || !Path_checkCapacity(self, 1))
		return;
	PathCommand cmd;
	cmd.type = PathCommand::Arc;
	cmd.a = (float) cx;
	cmd.b = (float) cy;
	cmd.c = (float) std::max(0.0, r);
	cmd.d = (float) a0;
	cmd.e = (float) a1;
	cmd.dir = dir >= 0 ? 1 : -1;
	Path_pushCommand(self, cmd);
}
static void Path_closePath(Path* self) {
	if (!Path_checkCapacity(self, 1))
		return;
	PathCommand cmd;
	cmd.type = PathCommand::Close;
	Path_pushCommand(self, cmd);
}
static void Path_line(Path* self, double x1, double y1, double x2, double y2) {
	if (!checkFinite(x1, "x1") || !checkFinite(y1, "y1") || !checkFinite(x2, "x2") || !checkFinite(y2, "y2") ||
	    !Path_checkCapacity(self, 2))
		return;
	PathCommand cmd;
	cmd.type = PathCommand::MoveTo;
	cmd.a = (float) x1;
	cmd.b = (float) y1;
	Path_pushCommand(self, cmd);
	cmd.type = PathCommand::LineTo;
	cmd.a = (float) x2;
	cmd.b = (float) y2;
	Path_pushCommand(self, cmd);
}
static void Path_rect(Path* self, double x, double y, double w, double h) {
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "w") || !checkFinite(h, "h") ||
	    !Path_checkCapacity(self, 1))
		return;
	PathCommand cmd;
	cmd.type = PathCommand::Rect;
	cmd.a = (float) x;
	cmd.b = (float) y;
	cmd.c = (float) w;
	cmd.d = (float) h;
	Path_pushCommand(self, cmd);
}
static void Path_roundRect(Path* self, double x, double y, double w, double h, double r) {
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "w") || !checkFinite(h, "h") ||
	    !checkFinite(r, "r") || !Path_checkCapacity(self, 1))
		return;
	PathCommand cmd;
	cmd.type = PathCommand::RoundRect;
	cmd.a = (float) x;
	cmd.b = (float) y;
	cmd.c = (float) w;
	cmd.d = (float) h;
	cmd.e = (float) std::max(0.0, r);
	Path_pushCommand(self, cmd);
}
static void Path_circle(Path* self, double cx, double cy, double r) {
	if (!checkFinite(cx, "cx") || !checkFinite(cy, "cy") || !checkFinite(r, "r") || !Path_checkCapacity(self, 1))
		return;
	PathCommand cmd;
	cmd.type = PathCommand::Circle;
	cmd.a = (float) cx;
	cmd.b = (float) cy;
	cmd.c = (float) std::max(0.0, r);
	Path_pushCommand(self, cmd);
}


static inline const double* pathArrayData(CScriptArray* points, asUINT* nOut) {
	if (!points) {
		scriptError("Path method requires an array of coordinates");
		* nOut = 0;
		return NULL;
	}
	* nOut = points->GetSize();
	if (*nOut == 0)
		return NULL;
	if (points->GetElementTypeId() != asTYPEID_DOUBLE) {
		scriptError("Path method requires an array<double>");
		* nOut = 0;
		return NULL;
	}
	return (const double*) points->GetBuffer();
}


static void Path_addPolyline(Path* self, CScriptArray* points, bool closed) {
	if (!self)
		return;
	asUINT n = 0;
	const double* vals = pathArrayData(points, &n);
	if (n == 0)
		return;
	if (n % 2 != 0) {
		scriptError("Path.addPolyline() requires x,y coordinate pairs");
		return;
	}
	if (n < 4) {
		scriptError("Path.addPolyline() requires at least two points");
		return;
	}
	size_t pts = n / 2;
	size_t needed = pts + (closed ? 1 : 0);
	if (!Path_checkCapacity(self, needed))
		return;
	size_t oldSize = self->commands.size();
	PathCommand cmd;
	cmd.type = PathCommand::MoveTo;
	cmd.a = (float) vals[0];
	cmd.b = (float) vals[1];
	self->commands.push_back(cmd);
	for (size_t i = 1; i < pts; i++) {
		double x = vals[i * 2];
		double y = vals[i * 2 + 1];
		if (!std::isfinite(x) || !std::isfinite(y)) {
			self->commands.resize(oldSize);
			scriptError("Path coordinates must be finite");
			return;
		}
		cmd = PathCommand();
		cmd.type = PathCommand::LineTo;
		cmd.a = (float) x;
		cmd.b = (float) y;
		self->commands.push_back(cmd);
	}
	if (!std::isfinite(vals[0]) || !std::isfinite(vals[1])) {
		self->commands.resize(oldSize);
		scriptError("Path coordinates must be finite");
		return;
	}
	if (closed) {
		cmd = PathCommand();
		cmd.type = PathCommand::Close;
		self->commands.push_back(cmd);
	}
}


static void Path_addLines(Path* self, CScriptArray* points) {
	if (!self)
		return;
	asUINT n = 0;
	const double* vals = pathArrayData(points, &n);
	if (n == 0)
		return;
	if (n % 4 != 0) {
		scriptError("Path.addLines() requires 4 numbers per line (x1,y1,x2,y2)");
		return;
	}
	size_t segments = n / 4;
	size_t needed = segments * 2;
	if (!Path_checkCapacity(self, needed))
		return;
	size_t oldSize = self->commands.size();
	PathCommand cmd;
	for (size_t i = 0; i < segments; i++) {
		double x1 = vals[i * 4];
		double y1 = vals[i * 4 + 1];
		double x2 = vals[i * 4 + 2];
		double y2 = vals[i * 4 + 3];
		if (!std::isfinite(x1) || !std::isfinite(y1) || !std::isfinite(x2) || !std::isfinite(y2)) {
			self->commands.resize(oldSize);
			scriptError("Path coordinates must be finite");
			return;
		}
		cmd = PathCommand();
		cmd.type = PathCommand::MoveTo;
		cmd.a = (float) x1;
		cmd.b = (float) y1;
		self->commands.push_back(cmd);
		cmd = PathCommand();
		cmd.type = PathCommand::LineTo;
		cmd.a = (float) x2;
		cmd.b = (float) y2;
		self->commands.push_back(cmd);
	}
}


////////////////////
// Panel model
////////////////////


Panel::~Panel() {
	// Scripts may retain handles to components/macros after the panel is gone;
	// clear their back-pointer so methods cannot touch a destroyed owner.
	for (auto& c : components) {
		if (c)
			c->owner = NULL;
	}
	for (auto& m : macros) {
		if (m)
			m->owner = NULL;
	}
	for (auto& img : images) {
		if (img) {
			releaseCanvasImageFramebuffer(img.get());
			img->owner = NULL;
		}
	}
}


Component* Panel::findComponent(const std::string& componentName) {
	for (auto& c : components) {
		if (c && !c->removed && c->name == componentName)
			return c.get();
	}
	return NULL;
}


Component* Panel::findComponentById(int id) {
	for (auto& c : components) {
		if (c && !c->removed && c->id == id)
			return c.get();
	}
	return NULL;
}


Macro* Panel::findMacro(const std::string& macroName) {
	for (auto& m : macros) {
		if (m && m->name == macroName)
			return m.get();
	}
	return NULL;
}


Component* Panel::addComponent(ComponentKind kind, const std::string& requestedName, const std::string& label,
                               float x, float y, float w, float h) {
	if (!building)
		return NULL;
	if (components.size() >= (size_t) kMaxComponents) {
		scriptError("Panel component limit reached (" + std::to_string(kMaxComponents) + ")");
		return NULL;
	}
	std::string name = requestedName;
	if (name.empty()) {
		for (int i = nextComponentId; i < nextComponentId + 10000; i++) {
			std::string candidate = std::string(kindPrefix(kind)) + std::to_string(i);
			if (!findComponent(candidate)) {
				name = candidate;
				break;
			}
		}
	}
	if (name.empty() || name.size() > 64) {
		scriptError("Component name must be 1..64 characters");
		return NULL;
	}
	if (findComponent(name)) {
		scriptError("Duplicate component name: " + name);
		return NULL;
	}
	if (!finiteNumber(x) || !finiteNumber(y) || !finiteNumber(w) || !finiteNumber(h)) {
		scriptError("Component geometry must be finite");
		return NULL;
	}
	std::shared_ptr<Component> c = std::make_shared<Component>();
	c->owner = this;
	c->id = nextComponentId++;
	c->name = name;
	c->view = activeView;
	c->kind = kind;
	c->label = label.size() > 256 ? label.substr(0, 256) : label;
	c->x = (float) x;
	c->y = (float) y;
	c->w = (float) w;
	c->h = (float) h;
	Component* ptr = c.get();
	components.push_back(std::move(c));
	return ptr;
}


Macro* Panel::addMacro(const std::string& macroName, double value) {
	if (!building)
		return NULL;
	if (macros.size() >= (size_t) kMaxMacros) {
		scriptError("Panel macro limit reached (" + std::to_string(kMaxMacros) + ")");
		return NULL;
	}
	if (macroName.empty() || macroName.size() > 64) {
		scriptError("Macro name must be 1..64 characters");
		return NULL;
	}
	if (findMacro(macroName)) {
		scriptError("Duplicate macro name: " + macroName);
		return NULL;
	}
	if (!checkFinite(value, "Macro value"))
		return NULL;
	std::shared_ptr<Macro> m = std::make_shared<Macro>();
	m->owner = this;
	m->name = macroName;
	m->value = clamp01(value);
	m->lastValue = m->value;
	Macro* ptr = m.get();
	macros.push_back(std::move(m));
	return ptr;
}


bool Panel::removeComponent(const std::string& componentName) {
	if (!building)
		return false;
	for (auto& c : components) {
		if (c && !c->removed && c->name == componentName) {
			// Keep the object alive so script handles obtained in buildPanel
			// cannot dangle; all runtime paths ignore removed components.
			c->removed = true;
			c->visible = false;
			c->enabled = false;
			return true;
		}
	}
	return false;
}


CanvasImage* Panel::findImage(const std::string& imageName) {
	auto it = imageLookup.find(imageName);
	if (it != imageLookup.end())
		return it->second;
	return NULL;
}


bool Panel::hasView(const std::string& viewName) const {
	if (viewName.empty())
		return false;
	for (const std::string& v : views) {
		if (v == viewName)
			return true;
	}
	return false;
}


void Panel::clear() {
	for (auto& img : images) {
		if (!img)
			continue;
		releaseCanvasImageFramebuffer(img.get());
		img->owner = NULL;
	}
	components.clear();
	macros.clear();
	images.clear();
	imageLookup.clear();
	views.clear();
	activeView.clear();
	nextComponentId = 1;
	hp = 0;
	presentation = false;
	presentationWidth = 320.0;
	presentationHeight = 240.0;
	title.clear();
	background.clear();
	accent.clear();
	onDraw.clear();
	onMouse.clear();
	onKey.clear();
	onText.clear();
}


////////////////////
// Panel bindings
////////////////////


static Component* Panel_addKnob(Panel* self, const std::string& label, double x, double y, double radius) {
	if (!checkBuilding(self, "addKnob()"))
		return NULL;
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(radius, "radius"))
		return NULL;
	if (radius < 3.0 || radius > 200.0) {
		scriptError("Knob radius must be between 3 and 200");
		return NULL;
	}
	Component* c = self->addComponent(ComponentKind::Knob, "", label, (float) x, (float) y, (float) (radius * 2.0), (float) (radius * 2.0));
	if (c) {
		c->radius = (float) radius;
		c->fontSize = 8.5f;
		c->value = 0.5;
	}
	return retainScriptHandle(c);
}


static Component* Panel_addSlider(Panel* self, const std::string& label, double x, double y, double w, double h, bool horizontal) {
	if (!checkBuilding(self, "addSlider()"))
		return NULL;
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height"))
		return NULL;
	if (w <= 0.0 || h <= 0.0 || w > 4096.0 || h > 4096.0) {
		scriptError("Slider size must be positive and at most 4096");
		return NULL;
	}
	Component* c = self->addComponent(ComponentKind::Slider, "", label, (float) x, (float) y, (float) w, (float) h);
	if (c) {
		c->horizontal = horizontal;
		c->value = 0.5;
		c->fontSize = 8.5f;
	}
	return retainScriptHandle(c);
}


static Component* Panel_addButton(Panel* self, const std::string& label, double x, double y, double w, double h) {
	if (!checkBuilding(self, "addButton()"))
		return NULL;
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height"))
		return NULL;
	if (w <= 0.0 || h <= 0.0 || w > 4096.0 || h > 4096.0) {
		scriptError("Button size must be positive and at most 4096");
		return NULL;
	}
	Component* c = self->addComponent(ComponentKind::Button, "", label, (float) x, (float) y, (float) w, (float) h);
	if (c) {
		c->fontSize = 9.f;
		c->value = 0.0;
	}
	return retainScriptHandle(c);
}


static Component* Panel_addToggle(Panel* self, const std::string& label, double x, double y, double w, double h) {
	if (!checkBuilding(self, "addToggle()"))
		return NULL;
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height"))
		return NULL;
	if (w <= 0.0 || h <= 0.0 || w > 4096.0 || h > 4096.0) {
		scriptError("Toggle size must be positive and at most 4096");
		return NULL;
	}
	Component* c = self->addComponent(ComponentKind::Toggle, "", label, (float) x, (float) y, (float) w, (float) h);
	if (c) {
		c->fontSize = 9.f;
		c->value = 0.0;
	}
	return retainScriptHandle(c);
}


static Component* Panel_addLabel(Panel* self, const std::string& text, double x, double y, double size, const std::string& color) {
	if (!checkBuilding(self, "addLabel()"))
		return NULL;
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(size, "size"))
		return NULL;
	if (size < 4.0 || size > 128.0) {
		scriptError("Label size must be between 4 and 128");
		return NULL;
	}
	Component* c = self->addComponent(ComponentKind::Label, "", text, (float) x, (float) y, 0.f, 0.f);
	if (c) {
		c->fontSize = (float) size;
		c->color = color;
	}
	return retainScriptHandle(c);
}


static Component* Panel_addLed(Panel* self, const std::string& label, double x, double y, double radius, const std::string& color) {
	if (!checkBuilding(self, "addLed()"))
		return NULL;
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(radius, "radius"))
		return NULL;
	if (radius < 2.0 || radius > 100.0) {
		scriptError("LED radius must be between 2 and 100");
		return NULL;
	}
	Component* c = self->addComponent(ComponentKind::Led, "", label, (float) x, (float) y, (float) (radius * 2.0), (float) (radius * 2.0));
	if (c) {
		c->radius = (float) radius;
		c->color = color;
		c->fontSize = 8.f;
		c->value = 0.0;
	}
	return retainScriptHandle(c);
}


static Component* Panel_addMeter(Panel* self, const std::string& label, double x, double y, double w, double h, const std::string& color) {
	if (!checkBuilding(self, "addMeter()"))
		return NULL;
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height"))
		return NULL;
	if (w <= 0.0 || h <= 0.0 || w > 4096.0 || h > 4096.0) {
		scriptError("Meter size must be positive and at most 4096");
		return NULL;
	}
	Component* c = self->addComponent(ComponentKind::Meter, "", label, (float) x, (float) y, (float) w, (float) h);
	if (c) {
		c->color = color;
		c->fontSize = 8.f;
		c->value = 0.0;
	}
	return retainScriptHandle(c);
}


static Component* Panel_addDisplay(Panel* self, const std::string& label, double x, double y, double w, double h) {
	if (!checkBuilding(self, "addDisplay()"))
		return NULL;
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height"))
		return NULL;
	if (w <= 0.0 || h <= 0.0 || w > 4096.0 || h > 4096.0) {
		scriptError("Display size must be positive and at most 4096");
		return NULL;
	}
	Component* c = self->addComponent(ComponentKind::Display, "", label, (float) x, (float) y, (float) w, (float) h);
	if (c) {
		c->fontSize = 9.f;
		c->value = 0.0;
	}
	return retainScriptHandle(c);
}


static Component* Panel_addCustom(Panel* self, const std::string& name, double x, double y, double w, double h) {
	if (!checkBuilding(self, "addCustom()"))
		return NULL;
	if (name.empty() || name.size() > 64) {
		scriptError("Custom component name must be 1..64 characters");
		return NULL;
	}
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height"))
		return NULL;
	if (w <= 0.0 || h <= 0.0 || w > 4096.0 || h > 4096.0) {
		scriptError("Custom component size must be positive and at most 4096");
		return NULL;
	}
	return retainScriptHandle(self->addComponent(ComponentKind::Custom, name, "", (float) x, (float) y, (float) w, (float) h));
}

static Component* Panel_addImage(Panel* self, const std::string& name, double x, double y, double w, double h,
                                  const std::string& assetId) {
	if (!checkBuilding(self, "addImage()"))
		return NULL;
	if (name.empty() || name.size() > 64) {
		scriptError("Image component name must be 1..64 characters");
		return NULL;
	}
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height"))
		return NULL;
	if (w <= 0.0 || h <= 0.0 || w > 4096.0 || h > 4096.0) {
		scriptError("Image size must be positive and at most 4096");
		return NULL;
	}
	Component* c = self->addComponent(ComponentKind::Image, name, "", (float) x, (float) y, (float) w, (float) h);
	if (c) {
		c->assetId = assetId.substr(0, 64);
		c->enabled = false;
		c->fit = "stretch";
		c->opacity = 1.0;
	}
	return retainScriptHandle(c);
}

static Component* Panel_addFilmstrip(Panel* self, const std::string& name, const std::string& label,
                                      double x, double y, double w, double h, const std::string& assetId,
                                      int frames, int columns, int rows, const std::string& behavior) {
	if (!checkBuilding(self, "addFilmstrip()"))
		return NULL;
	if (name.empty() || name.size() > 64) {
		scriptError("Filmstrip component name must be 1..64 characters");
		return NULL;
	}
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height"))
		return NULL;
	if (w <= 0.0 || h <= 0.0 || w > 4096.0 || h > 4096.0) {
		scriptError("Filmstrip size must be positive and at most 4096");
		return NULL;
	}
	if (frames < 1 || frames > 256 || columns < 1 || columns > 256 || rows < 1 || rows > 256 || frames > columns * rows) {
		scriptError("Invalid filmstrip frame layout");
		return NULL;
	}
	if (behavior != "static" && behavior != "knob" && behavior != "slider" && behavior != "toggle" && behavior != "button") {
		scriptError("Invalid filmstrip behavior: " + behavior);
		return NULL;
	}
	Component* c = self->addComponent(ComponentKind::Filmstrip, name, label, (float) x, (float) y, (float) w, (float) h);
	if (c) {
		c->assetId = assetId.substr(0, 64);
		c->frames = frames;
		c->columns = columns;
		c->rows = rows;
		c->behavior = behavior;
		c->fit = "stretch";
		c->opacity = 1.0;
		c->fontSize = 8.5f;
		c->value = (behavior == "toggle" || behavior == "button") ? 0.0 : 0.5;
	}
	return retainScriptHandle(c);
}


static bool audioKindFromName(const std::string& kind, ComponentKind* out) {
	if (kind == "oscilloscope") { *out = ComponentKind::Oscilloscope; return true; }
	if (kind == "waveform") { *out = ComponentKind::Waveform; return true; }
	if (kind == "spectrum") { *out = ComponentKind::Spectrum; return true; }
	if (kind == "spectrogram") { *out = ComponentKind::Spectrogram; return true; }
	if (kind == "loudness") { *out = ComponentKind::Loudness; return true; }
	if (kind == "vu") { *out = ComponentKind::Vu; return true; }
	if (kind == "stereometer") { *out = ComponentKind::Stereometer; return true; }
	return false;
}


static Component* Panel_addAudioView(Panel* self, const std::string& kind, const std::string& name,
                                     double x, double y, double w, double h, const std::string& source) {
	if (!checkBuilding(self, "addAudioView()"))
		return NULL;
	ComponentKind ck;
	if (!audioKindFromName(kind, &ck)) {
		scriptError("Unknown audio view kind: " + kind);
		return NULL;
	}
	if (name.empty() || name.size() > 64) {
		scriptError("Audio view name must be 1..64 characters");
		return NULL;
	}
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height"))
		return NULL;
	if (w <= 0.0 || h <= 0.0 || w > 4096.0 || h > 4096.0) {
		scriptError("Audio view size must be positive and at most 4096");
		return NULL;
	}
	Component* c = self->addComponent(ck, name, "", (float) x, (float) y, (float) w, (float) h);
	if (c) {
		c->audioSource = source.substr(0, 64);
		c->enabled = false;
	}
	return retainScriptHandle(c);
}


static void Panel_addView(Panel* self, const std::string& name) {
	if (!checkBuilding(self, "addView()"))
		return;
	if (name.empty() || name.size() > 64) {
		scriptError("View name must be 1..64 characters");
		return;
	}
	if (self->views.size() >= 16) {
		scriptError("Panel view limit reached (16)");
		return;
	}
	if (self->hasView(name)) {
		scriptError("Duplicate view name: " + name);
		return;
	}
	self->views.push_back(name);
	if (self->activeView.empty())
		self->activeView = name;
}
static bool Panel_setView(Panel* self, const std::string& name) {
	if (self->views.empty()) {
		if (self->building)
			scriptError("setView() requires addView() first");
		return false;
	}
	if (!self->hasView(name)) {
		scriptError("Unknown panel view: " + name);
		return false;
	}
	if (!self->building && self->manager)
		return self->manager->setView(self->subpatchId, name);
	self->activeView = name;
	return true;
}
static std::string Panel_getView(const Panel* self) { return self->activeView; }
static int Panel_getViewCount(const Panel* self) { return (int) self->views.size(); }
static std::string Panel_viewAt(const Panel* self, int index) {
	if (index < 0 || index >= (int) self->views.size())
		return "";
	return self->views[index];
}
static bool Panel_hasView(const Panel* self, const std::string& name) { return self->hasView(name); }
static int Panel_viewIndex(const Panel* self, const std::string& name) {
	for (int i = 0; i < (int) self->views.size(); i++)
		if (self->views[i] == name)
			return i;
	return -1;
}
static bool Panel_renameView(Panel* self, const std::string& oldName, const std::string& newName) {
	if (!checkBuilding(self, "renameView()"))
		return false;
	int idx = Panel_viewIndex(self, oldName);
	if (idx < 0) {
		scriptError("Unknown panel view: " + oldName);
		return false;
	}
	if (newName.empty() || newName.size() > 64) {
		scriptError("View name must be 1..64 characters");
		return false;
	}
	if (newName != oldName && self->hasView(newName)) {
		scriptError("Duplicate view name: " + newName);
		return false;
	}
	self->views[idx] = newName;
	for (auto& cp : self->components) {
		Component* c = cp.get();
		if (!c)
			continue;
		if (c->view == oldName)
			c->view = newName;
		if (c->viewTarget == oldName)
			c->viewTarget = newName;
	}
	if (self->activeView == oldName)
		self->activeView = newName;
	return true;
}
static bool Panel_removeView(Panel* self, const std::string& name) {
	if (!checkBuilding(self, "removeView()"))
		return false;
	int idx = Panel_viewIndex(self, name);
	if (idx < 0) {
		scriptError("Unknown panel view: " + name);
		return false;
	}
	if (self->views.size() <= 1) {
		scriptError("Cannot remove the last view");
		return false;
	}
	std::vector<std::string> toRemove;
	for (auto& cp : self->components) {
		Component* c = cp.get();
		if (!c || c->removed)
			continue;
		if (c->view == name)
			toRemove.push_back(c->name);
		if (c->viewTarget == name)
			c->viewTarget.clear();
	}
	for (const std::string& componentName : toRemove)
		self->removeComponent(componentName);
	self->views.erase(self->views.begin() + idx);
	if (self->activeView == name)
		self->activeView = self->views.empty() ? "" : self->views.front();
	return true;
}
static bool Panel_moveView(Panel* self, const std::string& name, int index) {
	if (!checkBuilding(self, "moveView()"))
		return false;
	int idx = Panel_viewIndex(self, name);
	if (idx < 0) {
		scriptError("Unknown panel view: " + name);
		return false;
	}
	if (index < 0 || index >= (int) self->views.size()) {
		scriptError("View index out of range");
		return false;
	}
	if (idx == index)
		return true;
	std::string viewName = self->views[idx];
	self->views.erase(self->views.begin() + idx);
	self->views.insert(self->views.begin() + index, viewName);
	return true;
}
static void copyComponentConfig(const Component* src, Component* dst) {
	if (!src || !dst)
		return;
	dst->radius = src->radius;
	dst->fontSize = src->fontSize;
	dst->horizontal = src->horizontal;
	dst->visible = src->visible;
	dst->enabled = src->enabled;
	dst->assetId = src->assetId;
	dst->frames = src->frames;
	dst->columns = src->columns;
	dst->rows = src->rows;
	dst->behavior = src->behavior;
	dst->fit = src->fit;
	dst->opacity = src->opacity;
	dst->invert = src->invert;
	dst->value = src->value;
	dst->lastValue = src->value;
	dst->color = src->color;
	dst->background = src->background;
	dst->view = src->view;
	dst->viewTarget = src->viewTarget;
	dst->onDraw = src->onDraw;
	dst->onMouse = src->onMouse;
	dst->onKey = src->onKey;
	dst->onText = src->onText;
	dst->onWheel = src->onWheel;
	dst->onClick = src->onClick;
	dst->onChange = src->onChange;
	dst->macroName = src->macroName;
	dst->bindings = src->bindings;
	for (Binding& binding : dst->bindings) {
		binding.queryLowerCache.clear();
		binding.paramLowerCache.clear();
		binding.resolvedModuleId = 0;
		binding.resolvedParamId = -1;
		binding.resolvedModulePtr = nullptr;
		binding.resolvedRevision = 0;
		binding.resolvedModuleCount = -1;
		binding.resolvedValid = false;
	}
	dst->audioSource = src->audioSource;
	dst->fftSize = src->fftSize;
	dst->scale = src->scale;
	dst->smoothing = src->smoothing;
	dst->displayMode = src->displayMode;
	dst->trigger = src->trigger;
	dst->cycles = src->cycles;
	dst->colorMode = src->colorMode;
	dst->orientation = src->orientation;
	dst->tilt = src->tilt;
	dst->historyColumns = src->historyColumns;
	dst->calDb = src->calDb;
	dst->overlay = src->overlay;
	dst->peakHistory = src->peakHistory;
	dst->waveformLoop = src->waveformLoop;
	dst->waveformSpeed = src->waveformSpeed;
	dst->audioConfigured = false;
	dst->cachedMacro = NULL;
}
static std::string uniqueViewCopyName(const Panel* panel, const std::string& base) {
	for (int i = 2; i < 10000; i++) {
		std::string suffix = " " + std::to_string(i);
		std::string stem = base;
		if (stem.size() + suffix.size() > 64)
			stem.resize(64 - suffix.size());
		std::string candidate = stem + suffix;
		if (!panel->hasView(candidate))
			return candidate;
	}
	return "";
}
static std::string uniqueComponentCopyName(Panel* panel, const std::string& base) {
	for (int i = 2; i < 10000; i++) {
		std::string suffix = "_" + std::to_string(i);
		std::string stem = base;
		if (stem.size() + suffix.size() > 64)
			stem.resize(64 - suffix.size());
		std::string candidate = stem + suffix;
		if (!panel->findComponent(candidate))
			return candidate;
	}
	return "";
}
static std::string Panel_duplicateView(Panel* self, const std::string& name, const std::string& newName) {
	if (!checkBuilding(self, "duplicateView()"))
		return "";
	int idx = Panel_viewIndex(self, name);
	if (idx < 0) {
		scriptError("Unknown panel view: " + name);
		return "";
	}
	if (self->views.size() >= 16) {
		scriptError("Panel view limit reached (16)");
		return "";
	}
	std::string targetName = newName;
	if (targetName.empty())
		targetName = uniqueViewCopyName(self, name);
	if (targetName.empty() || targetName.size() > 64) {
		scriptError("View name must be 1..64 characters");
		return "";
	}
	if (self->hasView(targetName)) {
		scriptError("Duplicate view name: " + targetName);
		return "";
	}
	size_t existingCount = self->components.size();
	std::vector<Component*> sourceComponents;
	std::vector<std::string> copyNames;
	for (size_t i = 0; i < existingCount; i++) {
		Component* src = self->components[i].get();
		if (!src || src->removed || src->view != name)
			continue;
		sourceComponents.push_back(src);
	}
	if (self->components.size() + sourceComponents.size() > (size_t) kMaxComponents) {
		scriptError("Panel component limit reached (" + std::to_string(kMaxComponents) + ")");
		return "";
	}
	for (Component* src : sourceComponents) {
		std::string copyName = uniqueComponentCopyName(self, src->name);
		if (copyName.empty()) {
			scriptError("Could not generate a unique component name");
			return "";
		}
		copyNames.push_back(copyName);
	}
	self->views.insert(self->views.begin() + idx + 1, targetName);
	std::vector<Component*> added;
	for (size_t i = 0; i < sourceComponents.size(); i++) {
		Component* src = sourceComponents[i];
		Component* dst = self->addComponent(src->kind, copyNames[i], src->label, src->x, src->y, src->w, src->h);
		if (!dst) {
			for (Component* addedComponent : added)
				self->removeComponent(addedComponent->name);
			self->views.erase(self->views.begin() + idx + 1);
			return "";
		}
		added.push_back(dst);
		copyComponentConfig(src, dst);
		dst->view = targetName;
	}
	return targetName;
}
static int Panel_getHp(const Panel* self) { return self->hp; }
static void Panel_setHp(Panel* self, int hp) {
	if (!checkBuilding(self, "Panel.hp"))
		return;
	if (hp < kMinHp || hp > kMaxHp) {
		scriptError("Panel HP must be between " + std::to_string(kMinHp) + " and " + std::to_string(kMaxHp));
		return;
	}
	self->hp = hp;
}
static bool Panel_isPresentation(const Panel* self) { return self->presentation; }
static int64_t Panel_getSubpatchId(const Panel* self) { return self->subpatchId; }
static double Panel_getWidth(const Panel* self) {
	if (self->presentation)
		return std::max(1.0, self->presentationWidth);
	return (double) self->hp * RACK_GRID_WIDTH;
}
static double Panel_getHeight(const Panel* self) {
	if (self->presentation)
		return std::max(1.0, self->presentationHeight);
	return (double) (RACK_GRID_HEIGHT - kProxyHeaderHeight);
}
static std::string Panel_getTitle(const Panel* self) { return self->title; }
static void Panel_setTitle(Panel* self, const std::string& title) { self->title = title.substr(0, 256); }
static std::string Panel_getBackground(const Panel* self) { return self->background; }
static void Panel_setBackground(Panel* self, const std::string& color) { self->background = color.substr(0, 64); }
static std::string Panel_getAccent(const Panel* self) { return self->accent; }
static void Panel_setAccent(Panel* self, const std::string& color) { self->accent = color.substr(0, 64); }
static std::string Panel_getOnDraw(const Panel* self) { return self->onDraw; }
static void Panel_setOnDraw(Panel* self, const std::string& name) { self->onDraw = name.substr(0, 128); }
static std::string Panel_getOnMouse(const Panel* self) { return self->onMouse; }
static void Panel_setOnMouse(Panel* self, const std::string& name) { self->onMouse = name.substr(0, 128); }
static std::string Panel_getOnKey(const Panel* self) { return self->onKey; }
static void Panel_setOnKey(Panel* self, const std::string& name) { self->onKey = name.substr(0, 128); }
static std::string Panel_getOnText(const Panel* self) { return self->onText; }
static void Panel_setOnText(Panel* self, const std::string& name) { self->onText = name.substr(0, 128); }
static CanvasImage* Panel_createImage(Panel* self, const std::string& name, double width, double height,
                                      const std::string& drawCallback) {
	if (!checkBuilding(self, "createImage()"))
		return NULL;
	if (name.empty() || name.size() > 64) {
		scriptError("Image name must be 1..64 characters");
		return NULL;
	}
	if (!checkFinite(width, "width") || !checkFinite(height, "height"))
		return NULL;
	if (width <= 0.0 || height <= 0.0 || width > kMaxImageDimension || height > kMaxImageDimension) {
		scriptError("Image size must be positive and at most 4096");
		return NULL;
	}
	if (self->findImage(name)) {
		scriptError("Duplicate image name: " + name);
		return NULL;
	}
	if (self->images.size() >= (size_t) kMaxImages) {
		scriptError("Panel image limit reached (64)");
		return NULL;
	}
	double area = width * height;
	if (area > kMaxImagePixels) {
		scriptError("Image pixel area limit exceeded (4 Mpx)");
		return NULL;
	}
	double total = area;
	for (auto& im : self->images) {
		if (im)
			total += im->width * im->height;
	}
	if (total > kMaxPanelImagePixels) {
		scriptError("Combined panel image area limit exceeded (6 Mpx)");
		return NULL;
	}
	auto entry = std::make_shared<CanvasImage>();
	entry->owner = self;
	entry->name = name;
	entry->width = width;
	entry->height = height;
	entry->onDraw = drawCallback.substr(0, 128);
	entry->dirty = true;
	CanvasImage* img = entry.get();
	std::shared_ptr<CanvasImage> registryRef = entry;
	self->images.push_back(std::move(entry));
	self->imageLookup[name] = img;
	{
		std::shared_ptr<PanelOwnerState> state = getCurrentPanelOwnerState();
		std::lock_guard<std::mutex> lock(gPanelOwnerMutex);
		CanvasImageOwnerRecord record;
		record.owner = state;
		record.image = registryRef;
		gCanvasImageOwners[img] = std::move(record);
		state->images.insert(img);
	}
	return retainScriptHandle(img);
}
static CanvasImage* Panel_getImage(Panel* self, const std::string& name) { return retainScriptHandle(self->findImage(name)); }
static CanvasImage* Panel_imageAt(Panel* self, int index) {
	if (index < 0 || index >= (int) self->images.size())
		return NULL;
	CanvasImage* img = self->images[(size_t) index].get();
	if (!img)
		return NULL;
	return retainScriptHandle(img);
}
static int Panel_getImageCount(const Panel* self) { return (int) self->images.size(); }
static std::string CanvasImage_getName(const CanvasImage* self) { return self->name; }
static double CanvasImage_getWidth(const CanvasImage* self) { return self->width; }
static double CanvasImage_getHeight(const CanvasImage* self) { return self->height; }
static std::string CanvasImage_getOnDraw(const CanvasImage* self) { return self->onDraw; }
static void CanvasImage_setOnDraw(CanvasImage* self, const std::string& n) {
	std::string next = n.substr(0, 128);
	if (self->onDraw != next) {
		self->onDraw = next;
		self->dirty = true;
		self->failed = false;
	}
}
static bool CanvasImage_getDirty(const CanvasImage* self) { return self->dirty; }
static void CanvasImage_setDirty(CanvasImage* self, bool v) {
	self->dirty = v;
	if (v)
		self->failed = false;
}
static void CanvasImage_invalidate(CanvasImage* self) {
	self->dirty = true;
	self->failed = false;
}
static bool CanvasImage_getValid(const CanvasImage* self) { return self->valid && self->fb != NULL; }
static int CanvasImage_getRenderCount(const CanvasImage* self) { return self->renderCount; }
static int CanvasImage_getBlitCount(const CanvasImage* self) { return self->blitCount; }
static double CanvasImage_getLastRenderMs(const CanvasImage* self) { return self->lastRenderMs; }
static void CanvasImage_resize(CanvasImage* self, double width, double height) {
	if (!self)
		return;
	if (!checkFinite(width, "width") || !checkFinite(height, "height"))
		return;
	if (width <= 0.0 || height <= 0.0 || width > kMaxImageDimension || height > kMaxImageDimension) {
		scriptError("Image size must be positive and at most 4096");
		return;
	}
	double area = width * height;
	if (area > kMaxImagePixels) {
		scriptError("Image pixel area limit exceeded (4 Mpx)");
		return;
	}
	if (self->owner) {
		double total = area;
		for (auto& im : self->owner->images) {
			if (im && im.get() != self)
				total += im->width * im->height;
		}
		if (total > kMaxPanelImagePixels) {
			scriptError("Combined panel image area limit exceeded (6 Mpx)");
			return;
		}
	}
	if (self->rendering) {
		scriptError("Cannot resize a CanvasImage while its draw callback is rendering");
		return;
	}
	self->width = width;
	self->height = height;
	self->valid = false;
	self->dirty = true;
	self->failed = false;
}
static double Panel_getDrawMs(const Panel* self) { return self ? self->lastDrawMs : 0.0; }
static Component* Panel_getComponent(Panel* self, const std::string& name) { return retainScriptHandle(self->findComponent(name)); }
static Component* Panel_componentAt(Panel* self, int index) {
	if (index < 0 || index >= (int) self->components.size())
		return NULL;
	return retainScriptHandle(self->components[index].get());
}
static int Panel_getComponentCount(const Panel* self) {
	int count = 0;
	for (auto& c : self->components)
		if (c && !c->removed)
			count++;
	return count;
}
static bool Panel_removeComponent(Panel* self, const std::string& name) {
	if (!checkBuilding(self, "removeComponent()"))
		return false;
	return self->removeComponent(name);
}
static Macro* Panel_getMacro(Panel* self, const std::string& name) { return retainScriptHandle(self->findMacro(name)); }
static Macro* Panel_macroAt(Panel* self, int index) {
	if (index < 0 || index >= (int) self->macros.size())
		return NULL;
	return retainScriptHandle(self->macros[index].get());
}
static int Panel_getMacroCount(const Panel* self) { return (int) self->macros.size(); }
static Macro* Panel_addMacro(Panel* self, const std::string& name, double value) {
	if (!checkBuilding(self, "addMacro()"))
		return NULL;
	return retainScriptHandle(self->addMacro(name, value));
}


////////////////////
// Component bindings
////////////////////


static bool addBindingInternal(Panel* owner, std::vector<Binding>& list, const std::string& query, int64_t moduleId,
                               const std::string& param, double min, double max) {
	if (!owner || !checkBuilding(owner, "bind()"))
		return false;
	if (list.size() >= (size_t) kMaxBindings) {
		scriptError("Binding limit reached (" + std::to_string(kMaxBindings) + " per control)");
		return false;
	}
	if (param.empty() || param.size() > 128) {
		scriptError("Binding parameter name must be 1..128 characters");
		return false;
	}
	if (!checkFinite(min, "min") || !checkFinite(max, "max"))
		return false;
	if (min < 0.0 || max > 1.0) {
		scriptError("Binding range must be within 0..1 (scaled parameter range)");
		return false;
	}
	Binding b;
	b.moduleQuery = query.substr(0, 128);
	b.moduleId = moduleId;
	b.param = param;
	b.min = min;
	b.max = max;
	list.push_back(b);
	return true;
}


static bool bindModuleInternal(Panel* owner, std::vector<Binding>& list, int64_t moduleId, const std::string& param, double min, double max) {
	if (moduleId <= 0) {
		scriptError("bind() requires a valid module");
		return false;
	}
	return addBindingInternal(owner, list, "", moduleId, param, min, max);
}


static int Component_getId(const Component* self) { return self->id; }
static std::string Component_getName(const Component* self) { return self->name; }
static void Component_setName(Component* self, const std::string& name) {
	if (!self->owner || !checkBuilding(self->owner, "Component.name"))
		return;
	if (name.empty() || name.size() > 64) {
		scriptError("Component name must be 1..64 characters");
		return;
	}
	if (name != self->name && self->owner->findComponent(name)) {
		scriptError("Duplicate component name: " + name);
		return;
	}
	self->name = name;
}
static std::string Component_getKind(const Component* self) { return componentKindName(self->kind); }
static std::string Component_getLabel(const Component* self) { return self->label; }
static void Component_setLabel(Component* self, const std::string& label) { self->label = label.substr(0, 256); }
static std::string Component_getView(const Component* self) { return self->view; }
static void Component_setView(Component* self, const std::string& v) {
	if (!self->owner || !checkBuilding(self->owner, "Component.view"))
		return;
	if (!v.empty() && !self->owner->hasView(v)) {
		scriptError("Unknown panel view: " + v);
		return;
	}
	self->view = v.substr(0, 64);
}
static std::string Component_getViewTarget(const Component* self) { return self->viewTarget; }
static void Component_setViewTarget(Component* self, const std::string& v) { self->viewTarget = v.substr(0, 64); }
static double Component_getX(const Component* self) { return self->x; }
static void Component_setX(Component* self, double v) { if (checkFinite(v, "x")) self->x = (float) v; }
static double Component_getY(const Component* self) { return self->y; }
static void Component_setY(Component* self, double v) { if (checkFinite(v, "y")) self->y = (float) v; }
static double Component_getWidth(const Component* self) { return self->w; }
static void Component_setWidth(Component* self, double v) { if (checkFinite(v, "width")) self->w = (float) std::max(0.0, v); }
static double Component_getHeight(const Component* self) { return self->h; }
static void Component_setHeight(Component* self, double v) { if (checkFinite(v, "height")) self->h = (float) std::max(0.0, v); }
static double Component_getValue(const Component* self) { return self->value; }
static void Component_setValue(Component* self, double value) {
	if (!checkFinite(value, "value"))
		return;
	value = clamp01(value);
	if (self->value == value)
		return;
	self->value = value;
	if (self->owner && !self->owner->building && self->owner->manager)
		self->owner->manager->componentValueChanged(self->owner, self, true);
}
static bool Component_getVisible(const Component* self) { return self->visible; }
static void Component_setVisible(Component* self, bool v) { self->visible = v; }
static bool Component_getEnabled(const Component* self) { return self->enabled; }
static void Component_setEnabled(Component* self, bool v) { self->enabled = v; }
static std::string Component_getColor(const Component* self) { return self->color; }
static void Component_setColor(Component* self, const std::string& c) { self->color = c.substr(0, 64); }
static std::string Component_getBackground(const Component* self) { return self->background; }
static void Component_setBackground(Component* self, const std::string& c) { self->background = c.substr(0, 64); }
static std::string Component_getOnDraw(const Component* self) { return self->onDraw; }
static void Component_setOnDraw(Component* self, const std::string& n) { self->onDraw = n.substr(0, 128); }
static std::string Component_getOnMouse(const Component* self) { return self->onMouse; }
static void Component_setOnMouse(Component* self, const std::string& n) { self->onMouse = n.substr(0, 128); }
static std::string Component_getOnKey(const Component* self) { return self->onKey; }
static void Component_setOnKey(Component* self, const std::string& n) { self->onKey = n.substr(0, 128); }
static std::string Component_getOnText(const Component* self) { return self->onText; }
static void Component_setOnText(Component* self, const std::string& n) { self->onText = n.substr(0, 128); }
static std::string Component_getOnWheel(const Component* self) { return self->onWheel; }
static void Component_setOnWheel(Component* self, const std::string& n) { self->onWheel = n.substr(0, 128); }
static std::string Component_getOnClick(const Component* self) { return self->onClick; }
static void Component_setOnClick(Component* self, const std::string& n) { self->onClick = n.substr(0, 128); }
static std::string Component_getOnChange(const Component* self) { return self->onChange; }
static void Component_setOnChange(Component* self, const std::string& n) { self->onChange = n.substr(0, 128); }
static bool Component_getHovered(const Component* self) { return self->hovered; }
static bool Component_getPressed(const Component* self) { return self->pressed; }
static bool Component_getDragging(const Component* self) { return self->dragging; }
static std::string Component_getMacro(const Component* self) { return self->macroName; }
static std::string Component_getAsset(const Component* self) { return self->assetId; }
static void Component_setAsset(Component* self, const std::string& id) { self->assetId = id.substr(0, 64); }
static int Component_getFrames(const Component* self) { return self->frames; }
static void Component_setFrames(Component* self, int v) { self->frames = std::max(1, std::min(256, v)); }
static int Component_getColumns(const Component* self) { return self->columns; }
static void Component_setColumns(Component* self, int v) { self->columns = std::max(1, std::min(256, v)); }
static int Component_getRows(const Component* self) { return self->rows; }
static void Component_setRows(Component* self, int v) { self->rows = std::max(1, std::min(256, v)); }
static std::string Component_getBehavior(const Component* self) { return self->behavior; }
static void Component_setBehavior(Component* self, const std::string& b) {
	if (b == "static" || b == "knob" || b == "slider" || b == "toggle" || b == "button")
		self->behavior = b;
}
static std::string Component_getFit(const Component* self) { return self->fit; }
static void Component_setFit(Component* self, const std::string& f) {
	if (f == "stretch" || f == "contain" || f == "cover")
		self->fit = f;
}
static double Component_getOpacity(const Component* self) { return self->opacity; }
static void Component_setOpacity(Component* self, double v) { self->opacity = clamp01(v); }
static bool Component_getInvert(const Component* self) { return self->invert; }
static void Component_setInvert(Component* self, bool v) { self->invert = v; }

static void Component_bindModule(Component* self, const doc::ScriptModule& m, const std::string& param, double min, double max) {
	if (m.id <= 0) {
		scriptError("bind() requires a valid module");
		return;
	}
	bindModuleInternal(self->owner, self->bindings, m.id, param, min, max);
}
static void Component_bindQuery(Component* self, const std::string& query, const std::string& param, double min, double max) {
	addBindingInternal(self->owner, self->bindings, query, 0, param, min, max);
}
static void Component_bindId(Component* self, int64_t moduleId, const std::string& param, double min, double max) {
	bindModuleInternal(self->owner, self->bindings, moduleId, param, min, max);
}
static void Component_bindParam(Component* self, const std::string& param, double min, double max) {
	addBindingInternal(self->owner, self->bindings, "", 0, param, min, max);
}
static void Component_bindMacro(Component* self, Macro* m) {
	if (!self->owner || !checkBuilding(self->owner, "bindMacro()"))
		return;
	if (!m) {
		scriptError("bindMacro() requires a macro");
		return;
	}
	if (m->owner != self->owner || !self->owner->findMacro(m->name)) {
		scriptError("bindMacro() macro does not belong to this panel");
		return;
	}
	self->macroName = m->name;
}
static void Component_clearBindings(Component* self) {
	if (!self->owner || !checkBuilding(self->owner, "clearBindings()"))
		return;
	self->bindings.clear();
	self->macroName.clear();
}
static int Component_getBindingCount(const Component* self) { return (int) self->bindings.size(); }

static std::string Component_getAudioSource(const Component* self) { return self->audioSource; }
static void Component_setAudioSource(Component* self, const std::string& v) { self->audioSource = v.substr(0, 64); }
static int Component_getFftSize(const Component* self) { return self->fftSize; }
static void Component_setFftSize(Component* self, int v) { self->fftSize = std::max(256, std::min(16384, v)); }
static std::string Component_getScale(const Component* self) { return self->scale; }
static void Component_setScale(Component* self, const std::string& v) { self->scale = v.substr(0, 32); }
static double Component_getSmoothing(const Component* self) { return self->smoothing; }
static void Component_setSmoothing(Component* self, double v) { if (checkFinite(v, "smoothing")) self->smoothing = clamp01(v); }
static std::string Component_getDisplayMode(const Component* self) { return self->displayMode; }
static void Component_setDisplayMode(Component* self, const std::string& v) { self->displayMode = v.substr(0, 32); }
static std::string Component_getTrigger(const Component* self) { return self->trigger; }
static void Component_setTrigger(Component* self, const std::string& v) { self->trigger = v.substr(0, 32); }
static int Component_getCycles(const Component* self) { return self->cycles; }
static void Component_setCycles(Component* self, int v) { self->cycles = std::max(1, std::min(8, v)); }
static std::string Component_getColorMode(const Component* self) { return self->colorMode; }
static void Component_setColorMode(Component* self, const std::string& v) { self->colorMode = v.substr(0, 32); }
static std::string Component_getOrientation(const Component* self) { return self->orientation; }
static void Component_setOrientation(Component* self, const std::string& v) { self->orientation = v.substr(0, 32); }
static double Component_getTilt(const Component* self) { return self->tilt; }
static void Component_setTilt(Component* self, double v) { if (checkFinite(v, "tilt")) self->tilt = std::max(-24.0, std::min(24.0, v)); }
static int Component_getHistoryColumns(const Component* self) { return self->historyColumns; }
static void Component_setHistoryColumns(Component* self, int v) { self->historyColumns = std::max(16, std::min(256, v)); }
static double Component_getCalDb(const Component* self) { return self->calDb; }
static void Component_setCalDb(Component* self, double v) { if (checkFinite(v, "calDb")) self->calDb = std::max(-60.0, std::min(24.0, v)); }
static std::string Component_getOverlay(const Component* self) { return self->overlay; }
static void Component_setOverlay(Component* self, const std::string& v) { self->overlay = v.substr(0, 32); }
static bool Component_getPeakHistory(const Component* self) { return self->peakHistory; }
static void Component_setPeakHistory(Component* self, bool v) { self->peakHistory = v; }
static bool Component_getWaveformLoop(const Component* self) { return self->waveformLoop; }
static void Component_setWaveformLoop(Component* self, bool v) { self->waveformLoop = v; }
static double Component_getWaveformSpeed(const Component* self) { return self->waveformSpeed; }
static void Component_setWaveformSpeed(Component* self, double v) { if (checkFinite(v, "waveformSpeed")) self->waveformSpeed = std::max(0.1, std::min(4.0, v)); }


////////////////////
// Macro bindings
////////////////////


static std::string Macro_getName(const Macro* self) { return self->name; }
static double Macro_getValue(const Macro* self) { return self->value; }
static void Macro_setValue(Macro* self, double value) {
	if (!checkFinite(value, "value"))
		return;
	value = clamp01(value);
	if (self->value == value)
		return;
	self->value = value;
	if (self->owner && !self->owner->building && self->owner->manager)
		self->owner->manager->macroValueChanged(self->owner, self, true);
}
static bool Macro_getPressed(const Macro* self) { return self->pressed; }
static std::string Macro_getOnChange(const Macro* self) { return self->onChange; }
static void Macro_setOnChange(Macro* self, const std::string& n) { self->onChange = n.substr(0, 128); }
static void Macro_bindModule(Macro* self, const doc::ScriptModule& m, const std::string& param, double min, double max) {
	if (m.id <= 0) {
		scriptError("bind() requires a valid module");
		return;
	}
	bindModuleInternal(self->owner, self->bindings, m.id, param, min, max);
}
static void Macro_bindQuery(Macro* self, const std::string& query, const std::string& param, double min, double max) {
	addBindingInternal(self->owner, self->bindings, query, 0, param, min, max);
}
static void Macro_bindId(Macro* self, int64_t moduleId, const std::string& param, double min, double max) {
	bindModuleInternal(self->owner, self->bindings, moduleId, param, min, max);
}
static void Macro_bindParam(Macro* self, const std::string& param, double min, double max) {
	addBindingInternal(self->owner, self->bindings, "", 0, param, min, max);
}
static void Macro_clearBindings(Macro* self) {
	if (!self->owner || !checkBuilding(self->owner, "clearBindings()"))
		return;
	self->bindings.clear();
}
static int Macro_getBindingCount(const Macro* self) { return (int) self->bindings.size(); }


////////////////////
// Canvas bindings
////////////////////


static double Canvas_getWidth(const Canvas* self) { return self->width; }
static double Canvas_getHeight(const Canvas* self) { return self->height; }
static std::string Canvas_getImageName(const Canvas* self) { return self->imageName; }

static void Canvas_drawImageHandle(Canvas* self, CanvasImage* img, double x, double y, double w, double h,
                                   double alpha, const std::string& fit) {
	if (!self->valid())
		return;
	if (!img) {
		scriptError("drawImage() requires a CanvasImage");
		return;
	}
	if (!self->panel || !self->manager)
		return;
	if (!checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height") ||
	    !checkFinite(alpha, "alpha"))
		return;
	if (w <= 0.0 && h <= 0.0) {
		w = img->width;
		h = img->height;
	}
	else if (w <= 0.0) {
		w = h * (img->width / img->height);
	}
	else if (h <= 0.0) {
		h = w * (img->height / img->width);
	}
	if (w <= 0.0 || h <= 0.0)
		return;
	const char* fitMode = fit.empty() ? "stretch" : fit.c_str();
	if (std::strcmp(fitMode, "stretch") != 0 && std::strcmp(fitMode, "contain") != 0 && std::strcmp(fitMode, "cover") != 0) {
		scriptError("Image fit must be stretch, contain or cover");
		return;
	}
	self->manager->drawCanvasImage(self->panel, self, img, x, y, w, h, clamp01(alpha), fitMode);
}
static void Canvas_drawImage(Canvas* self, CanvasImage* img, double x, double y, double w, double h,
                             double alpha, const std::string& fit) {
	Canvas_drawImageHandle(self, img, x, y, w, h, alpha, fit);
}
static void Canvas_drawImageName(Canvas* self, const std::string& name, double x, double y, double w, double h,
                                 double alpha, const std::string& fit) {
	if (!self->valid())
		return;
	if (!self->panel || !self->manager)
		return;
	CanvasImage* img = self->panel->findImage(name);
	if (!img) {
		scriptError("Unknown canvas image: " + name);
		return;
	}
	Canvas_drawImageHandle(self, img, x, y, w, h, alpha, fit);
}
static void Canvas_drawImageRegion(Canvas* self, CanvasImage* img, double sx, double sy, double sw, double sh,
                                   double x, double y, double w, double h, double alpha) {
	if (!self->valid())
		return;
	if (!img) {
		scriptError("drawImageRegion() requires a CanvasImage");
		return;
	}
	if (!self->panel || !self->manager)
		return;
	if (!checkFinite(sx, "sx") || !checkFinite(sy, "sy") || !checkFinite(sw, "sw") || !checkFinite(sh, "sh") ||
	    !checkFinite(x, "x") || !checkFinite(y, "y") || !checkFinite(w, "width") || !checkFinite(h, "height") ||
	    !checkFinite(alpha, "alpha"))
		return;
	if (sw <= 0.0 || sh <= 0.0 || w <= 0.0 || h <= 0.0 || sx < 0.0 || sy < 0.0 ||
	    sx + sw > img->width + 1e-6 || sy + sh > img->height + 1e-6) {
		scriptError("drawImageRegion() source/target rectangle is invalid or outside the image");
		return;
	}
	self->manager->drawCanvasImageRegion(self->panel, self, img, sx, sy, sw, sh, x, y, w, h, clamp01(alpha));
}
static void Canvas_save(Canvas* self) {
	if (!self->valid())
		return;
	if (self->saveDepth >= 16) {
		scriptError("Canvas save stack limit reached (16)");
		return;
	}
	nvgSave(self->vg);
	self->saveDepth++;
}
static void Canvas_restore(Canvas* self) {
	if (!self->valid() || self->saveDepth <= 0)
		return;
	nvgRestore(self->vg);
	self->saveDepth--;
}
static void Canvas_translate(Canvas* self, double x, double y) {
	if (self->valid())
		nvgTranslate(self->vg, (float) x, (float) y);
}
static void Canvas_rotate(Canvas* self, double rad) {
	if (self->valid())
		nvgRotate(self->vg, (float) rad);
}
static void Canvas_scale(Canvas* self, double sx, double sy) {
	if (self->valid())
		nvgScale(self->vg, (float) sx, (float) sy);
}
static void Canvas_alpha(Canvas* self, double a) {
	if (self->valid())
		nvgGlobalAlpha(self->vg, (float) clamp01(a));
}
static void Canvas_clipRect(Canvas* self, double x, double y, double w, double h) {
	if (!self->valid())
		return;
	nvgIntersectScissor(self->vg, (float) x, (float) y, (float) std::max(0.0, w), (float) std::max(0.0, h));
}
static void Canvas_setFill(Canvas* self, const std::string& color) {
	self->fillColor = parseColor(color, self->fillColor);
	self->fillSolid = true;
}
static void Canvas_setStroke(Canvas* self, const std::string& color) {
	self->strokeColor = parseColor(color, self->strokeColor);
	self->strokeSolid = true;
}
static void Canvas_setStrokeWidth(Canvas* self, double w) {
	if (checkFinite(w, "strokeWidth"))
		self->strokeWidth = (float) std::max(0.0, w);
}
static void Canvas_setLineCap(Canvas* self, int cap) {
	self->lineCap = cap;
	if (self->valid())
		nvgLineCap(self->vg, cap);
}
static void Canvas_setLineJoin(Canvas* self, int join) {
	self->lineJoin = join;
	if (self->valid())
		nvgLineJoin(self->vg, join);
}
static void Canvas_setFillLinear(Canvas* self, double x0, double y0, double x1, double y1,
                                 const std::string& c0, const std::string& c1) {
	if (!self->valid())
		return;
	self->fillPaint = nvgLinearGradient(self->vg, (float) x0, (float) y0, (float) x1, (float) y1,
	                                    parseColor(c0, self->fillColor), parseColor(c1, self->fillColor));
	self->fillSolid = false;
}
static void Canvas_setStrokeLinear(Canvas* self, double x0, double y0, double x1, double y1,
                                   const std::string& c0, const std::string& c1) {
	if (!self->valid())
		return;
	self->strokePaint = nvgLinearGradient(self->vg, (float) x0, (float) y0, (float) x1, (float) y1,
	                                      parseColor(c0, self->strokeColor), parseColor(c1, self->strokeColor));
	self->strokeSolid = false;
}
static void Canvas_setFillRadial(Canvas* self, double cx, double cy, double r0, double r1,
                                 const std::string& c0, const std::string& c1) {
	if (!self->valid())
		return;
	self->fillPaint = nvgRadialGradient(self->vg, (float) cx, (float) cy, (float) r0, (float) r1,
	                                    parseColor(c0, self->fillColor), parseColor(c1, self->fillColor));
	self->fillSolid = false;
}
static void Canvas_setStrokeRadial(Canvas* self, double cx, double cy, double r0, double r1,
                                   const std::string& c0, const std::string& c1) {
	if (!self->valid())
		return;
	self->strokePaint = nvgRadialGradient(self->vg, (float) cx, (float) cy, (float) r0, (float) r1,
	                                      parseColor(c0, self->strokeColor), parseColor(c1, self->strokeColor));
	self->strokeSolid = false;
}
static void Canvas_fillRect(Canvas* self, double x, double y, double w, double h, const std::string& color) {
	if (!self->valid())
		return;
	nvgBeginPath(self->vg);
	nvgRect(self->vg, (float) x, (float) y, (float) w, (float) h);
	if (!color.empty()) {
		nvgFillColor(self->vg, parseColor(color, self->fillColor));
		nvgFill(self->vg);
	}
	else {
		applyFill(self);
		nvgFill(self->vg);
	}
}
static void Canvas_strokeRect(Canvas* self, double x, double y, double w, double h, const std::string& color, double width) {
	if (!self->valid())
		return;
	nvgBeginPath(self->vg);
	nvgRect(self->vg, (float) x, (float) y, (float) w, (float) h);
	applyStroke(self, color, width);
	nvgStroke(self->vg);
}
static void Canvas_fillRoundRect(Canvas* self, double x, double y, double w, double h, double r, const std::string& color) {
	if (!self->valid())
		return;
	nvgBeginPath(self->vg);
	nvgRoundedRect(self->vg, (float) x, (float) y, (float) w, (float) h, (float) std::max(0.0, r));
	if (!color.empty()) {
		nvgFillColor(self->vg, parseColor(color, self->fillColor));
		nvgFill(self->vg);
	}
	else {
		applyFill(self);
		nvgFill(self->vg);
	}
}
static void Canvas_strokeRoundRect(Canvas* self, double x, double y, double w, double h, double r,
                                   const std::string& color, double width) {
	if (!self->valid())
		return;
	nvgBeginPath(self->vg);
	nvgRoundedRect(self->vg, (float) x, (float) y, (float) w, (float) h, (float) std::max(0.0, r));
	applyStroke(self, color, width);
	nvgStroke(self->vg);
}
static inline void panelCirclePath(NVGcontext* vg, float cx, float cy, float r) {
	// A bounded polygon avoids NanoVG's recursive Bezier tessellation for the
	// many small circles used by knobs, LEDs and plots.
	int seg = (int) (r * 0.8f) + 8;
	if (seg < 8) seg = 8;
	if (seg > 28) seg = 28;
	const float step = 6.28318530718f / (float) seg;
	nvgMoveTo(vg, cx + r, cy);
	for (int i = 1; i < seg; i++) {
		float a = step * (float) i;
		nvgLineTo(vg, cx + cosf(a) * r, cy + sinf(a) * r);
	}
	nvgClosePath(vg);
}


static void replayPath(NVGcontext* vg, const Path* path) {
	for (const PathCommand& cmd : path->commands) {
		switch (cmd.type) {
			case PathCommand::MoveTo:
				nvgMoveTo(vg, cmd.a, cmd.b);
				break;
			case PathCommand::LineTo:
				nvgLineTo(vg, cmd.a, cmd.b);
				break;
			case PathCommand::QuadTo:
				nvgQuadTo(vg, cmd.a, cmd.b, cmd.c, cmd.d);
				break;
			case PathCommand::CubicTo:
				nvgBezierTo(vg, cmd.a, cmd.b, cmd.c, cmd.d, cmd.e, cmd.f);
				break;
			case PathCommand::Arc:
				nvgArc(vg, cmd.a, cmd.b, cmd.c, cmd.d, cmd.e, cmd.dir >= 0 ? NVG_CW : NVG_CCW);
				break;
			case PathCommand::Close:
				nvgClosePath(vg);
				break;
			case PathCommand::Rect:
				nvgRect(vg, cmd.a, cmd.b, cmd.c, cmd.d);
				break;
			case PathCommand::RoundRect:
				nvgRoundedRect(vg, cmd.a, cmd.b, cmd.c, cmd.d, cmd.e);
				break;
			case PathCommand::Circle:
				panelCirclePath(vg, cmd.a, cmd.b, cmd.c);
				break;
		}
	}
}


static void Canvas_fillPath(Canvas* self, Path* path, const std::string& color) {
	if (!self->valid())
		return;
	if (!path) {
		scriptError("fillPath() requires a Path");
		return;
	}
	if (path->commands.empty())
		return;
	nvgBeginPath(self->vg);
	replayPath(self->vg, path);
	if (!color.empty())
		nvgFillColor(self->vg, parseColor(color, self->fillColor));
	else
		applyFill(self);
	nvgFill(self->vg);
}


static void Canvas_strokePath(Canvas* self, Path* path, const std::string& color, double width) {
	if (!self->valid())
		return;
	if (!path) {
		scriptError("strokePath() requires a Path");
		return;
	}
	if (path->commands.empty())
		return;
	nvgBeginPath(self->vg);
	replayPath(self->vg, path);
	applyStroke(self, color, width);
	nvgStroke(self->vg);
}


static void Canvas_drawPath(Canvas* self, Path* path, const std::string& fillColor, const std::string& strokeColor, double width) {
	if (!self->valid())
		return;
	if (!path) {
		scriptError("drawPath() requires a Path");
		return;
	}
	if (path->commands.empty())
		return;
	nvgBeginPath(self->vg);
	replayPath(self->vg, path);
	if (!fillColor.empty())
		nvgFillColor(self->vg, parseColor(fillColor, self->fillColor));
	else
		applyFill(self);
	nvgFill(self->vg);
	applyStroke(self, strokeColor, width);
	nvgStroke(self->vg);
}


static void Canvas_fillCircle(Canvas* self, double cx, double cy, double r, const std::string& color) {
	if (!self->valid())
		return;
	nvgBeginPath(self->vg);
	panelCirclePath(self->vg, (float) cx, (float) cy, (float) std::max(0.0, r));
	if (!color.empty()) {
		nvgFillColor(self->vg, parseColor(color, self->fillColor));
		nvgFill(self->vg);
	}
	else {
		applyFill(self);
		nvgFill(self->vg);
	}
}
static void Canvas_strokeCircle(Canvas* self, double cx, double cy, double r, const std::string& color, double width) {
	if (!self->valid())
		return;
	nvgBeginPath(self->vg);
	panelCirclePath(self->vg, (float) cx, (float) cy, (float) std::max(0.0, r));
	applyStroke(self, color, width);
	nvgStroke(self->vg);
}
static void Canvas_line(Canvas* self, double x1, double y1, double x2, double y2, const std::string& color, double width) {
	if (!self->valid())
		return;
	// Axis-aligned butt-capped lines are exactly filled rectangles; skipping
	// nvgStroke's path expansion makes grid/table lines much cheaper.
	if (!color.empty() && self->lineCap == 0 && (x1 == x2 || y1 == y2)) {
		float w = width > 0.0 ? (float) width : self->strokeWidth;
		if (w <= 0.f)
			return;
		NVGcolor col = parseColor(color, self->strokeColor);
		nvgBeginPath(self->vg);
		if (x1 == x2) {
			float x = (float) x1 - w * 0.5f;
			float y = (float) std::min(y1, y2);
			nvgRect(self->vg, x, y, w, (float) std::fabs(y2 - y1));
		}
		else {
			float x = (float) std::min(x1, x2);
			float y = (float) y1 - w * 0.5f;
			nvgRect(self->vg, x, y, (float) std::fabs(x2 - x1), w);
		}
		nvgFillColor(self->vg, col);
		nvgFill(self->vg);
		return;
	}
	nvgBeginPath(self->vg);
	nvgMoveTo(self->vg, (float) x1, (float) y1);
	nvgLineTo(self->vg, (float) x2, (float) y2);
	applyStroke(self, color, width);
	nvgStroke(self->vg);
}
static void Canvas_beginPath(Canvas* self) {
	if (self->valid())
		nvgBeginPath(self->vg);
}
static void Canvas_moveTo(Canvas* self, double x, double y) {
	if (self->valid())
		nvgMoveTo(self->vg, (float) x, (float) y);
}
static void Canvas_lineTo(Canvas* self, double x, double y) {
	if (self->valid())
		nvgLineTo(self->vg, (float) x, (float) y);
}
static void Canvas_quadTo(Canvas* self, double cx, double cy, double x, double y) {
	if (self->valid())
		nvgQuadTo(self->vg, (float) cx, (float) cy, (float) x, (float) y);
}
static void Canvas_cubicTo(Canvas* self, double c1x, double c1y, double c2x, double c2y, double x, double y) {
	if (self->valid())
		nvgBezierTo(self->vg, (float) c1x, (float) c1y, (float) c2x, (float) c2y, (float) x, (float) y);
}
static void Canvas_arc(Canvas* self, double cx, double cy, double r, double a0, double a1, int dir) {
	if (self->valid())
		nvgArc(self->vg, (float) cx, (float) cy, (float) std::max(0.0, r), (float) a0, (float) a1,
		       dir >= 0 ? NVG_CW : NVG_CCW);
}
static void Canvas_closePath(Canvas* self) {
	if (self->valid())
		nvgClosePath(self->vg);
}
static void Canvas_fill(Canvas* self, const std::string& color) {
	if (!self->valid())
		return;
	if (!color.empty()) {
		nvgFillColor(self->vg, parseColor(color, self->fillColor));
		nvgFill(self->vg);
	}
	else {
		applyFill(self);
		nvgFill(self->vg);
	}
}
static void Canvas_stroke(Canvas* self, const std::string& color, double width) {
	if (!self->valid())
		return;
	applyStroke(self, color, width);
	nvgStroke(self->vg);
}
static void Canvas_setTextAlign(Canvas* self, int h, int v) {
	self->textAlignH = (int) math::clamp((float) h, 0.f, 2.f);
	self->textAlignV = (int) math::clamp((float) v, 0.f, 2.f);
}
static void Canvas_setFontWeight(Canvas* self, int weight) {
	self->fontWeight = weight >= 600 ? 1 : 0;
}
static void Canvas_text(Canvas* self, const std::string& text, double x, double y, double size,
                        const std::string& color, int align) {
	if (!self->valid())
		return;
	float fs = (float) (size > 0.0 ? size : self->fontSize);
	int hAlign = align >= 0 ? (int) math::clamp((float) align, 0.f, 2.f) : self->textAlignH;
	int vAlign = align >= 0 ? 1 : self->textAlignV;
	int alignFlags = NVG_ALIGN_LEFT;
	if (hAlign == 1) alignFlags = NVG_ALIGN_CENTER;
	else if (hAlign == 2) alignFlags = NVG_ALIGN_RIGHT;
	if (vAlign == 0) alignFlags |= NVG_ALIGN_TOP;
	else if (vAlign == 2) alignFlags |= NVG_ALIGN_BOTTOM;
	else alignFlags |= NVG_ALIGN_MIDDLE;
	NVGcolor c = color.empty() ? self->fillColor : parseColor(color, self->fillColor);
	panelText(self->vg, text, (float) x, (float) y, fs, self->fontWeight != 0, c, alignFlags);
}
static void Canvas_textSpaced(Canvas* self, const std::string& text, double x, double y, double size,
                              double spacing, const std::string& color, int align) {
	if (!self->valid())
		return;
	float fs = (float) (size > 0.0 ? size : self->fontSize);
	int hAlign = align >= 0 ? (int) math::clamp((float) align, 0.f, 2.f) : self->textAlignH;
	int vAlign = align >= 0 ? 1 : self->textAlignV;
	int alignFlags = NVG_ALIGN_LEFT;
	if (hAlign == 1) alignFlags = NVG_ALIGN_CENTER;
	else if (hAlign == 2) alignFlags = NVG_ALIGN_RIGHT;
	if (vAlign == 0) alignFlags |= NVG_ALIGN_TOP;
	else if (vAlign == 2) alignFlags |= NVG_ALIGN_BOTTOM;
	else alignFlags |= NVG_ALIGN_MIDDLE;
	NVGcolor c = color.empty() ? self->fillColor : parseColor(color, self->fillColor);
	panelSpacedText(self->vg, text, (float) x, (float) y, fs, self->fontWeight != 0, c, alignFlags, (float) spacing);
}
// POD thread-local cache: no non-trivial TLS destructor in the shared library,
// which keeps VST3 host plugin unload/thread-exit safe.
struct TextWidthCacheEntry {
	char text[64];
	uint8_t length;
	float size;
	float spacing;
	bool bold;
	int fontRegular;
	int fontSemi;
	NVGcontext* vg;
	uint64_t generation;
	float width;
};
static thread_local TextWidthCacheEntry gTextWidthCache[256];

static double canvasTextWidthInternal(Canvas* self, const std::string& text, double size, double spacing) {
	if (!self->valid())
		return 0.0;
	float fs = (float) (size > 0.0 ? size : self->fontSize);
	float sp = (float) spacing;
	bool bold = self->fontWeight != 0;
	PanelFontHandles fonts = panelFontsFor(self->vg);
	uint64_t generation = panelFontGeneration((APP && APP->window) ? APP->window : NULL, self->vg);
	bool cacheable = text.size() < 64u;
	// Small direct-mapped cache: static labels are measured every frame otherwise.
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < text.size(); i++) {
		h ^= (uint8_t) text[i];
		h *= 16777619u;
	}
	uint32_t szbits = 0;
	std::memcpy(&szbits, &fs, sizeof(szbits));
	h ^= szbits; h *= 16777619u;
	uint32_t spbits = 0;
	std::memcpy(&spbits, &sp, sizeof(spbits));
	h ^= spbits; h *= 16777619u;
	h ^= bold ? 0x9e3779b9u : 0u;
	TextWidthCacheEntry& e = gTextWidthCache[h & 255u];
	if (cacheable && e.length == text.size() && e.vg == self->vg &&
	    e.generation == generation && e.fontRegular == fonts.regular &&
	    e.fontSemi == fonts.semi && e.size == fs && e.spacing == sp && e.bold == bold &&
	    std::memcmp(e.text, text.data(), text.size()) == 0) {
		return (double) e.width;
	}
	float w = sp != 0.f ? panelMeasureTextSpaced(self->vg, text, fs, bold, sp)
	                    : panelMeasureText(self->vg, text, fs, bold);
	if (cacheable) {
		std::memcpy(e.text, text.data(), text.size());
		e.length = (uint8_t) text.size();
		e.size = fs;
		e.spacing = sp;
		e.bold = bold;
		e.fontRegular = fonts.regular;
		e.fontSemi = fonts.semi;
		e.vg = self->vg;
		e.generation = generation;
		e.width = w;
	}
	return (double) w;
}
static double Canvas_textWidth(Canvas* self, const std::string& text, double size) {
	return canvasTextWidthInternal(self, text, size, 0.0);
}
static double Canvas_textWidthSpaced(Canvas* self, const std::string& text, double size, double spacing) {
	return canvasTextWidthInternal(self, text, size, spacing);
}
static double Canvas_textHeight(Canvas* self, double size) {
	float fs = (float) (size > 0.0 ? size : self->fontSize);
	return (double) (fs * 1.25f);
}
static void Canvas_icon(Canvas* self, const std::string& name, double x, double y, double size, const std::string& color) {
	if (!self->valid())
		return;
	NVGcolor c = color.empty() ? self->fillColor : parseColor(color, self->fillColor);
	ui::drawIcon(self->vg, name, math::Vec((float) x, (float) y), (float) size, c);
}
static void Canvas_reset(Canvas* self) {
	if (!self->valid())
		return;
	while (self->saveDepth > 0) {
		nvgRestore(self->vg);
		self->saveDepth--;
	}
	self->resetPaint();
}


////////////////////
// Event bindings
////////////////////


PanelMouseEvent::PanelMouseEvent(const PanelMouseEvent& other)
	: x(other.x), y(other.y), panelX(other.panelX), panelY(other.panelY),
	  dx(other.dx), dy(other.dy), scrollX(other.scrollX), scrollY(other.scrollY),
	  button(other.button), action(other.action), mods(other.mods),
	  press(other.press), release(other.release), move(other.move),
	  dragging(other.dragging), wheel(other.wheel), doubleClick(other.doubleClick),
	  consumed(other.consumed), valid(other.valid) {
}

PanelMouseEvent& PanelMouseEvent::operator=(const PanelMouseEvent& other) {
	if (this == &other)
		return *this;
	x = other.x;
	y = other.y;
	panelX = other.panelX;
	panelY = other.panelY;
	dx = other.dx;
	dy = other.dy;
	scrollX = other.scrollX;
	scrollY = other.scrollY;
	button = other.button;
	action = other.action;
	mods = other.mods;
	press = other.press;
	release = other.release;
	move = other.move;
	dragging = other.dragging;
	wheel = other.wheel;
	doubleClick = other.doubleClick;
	consumed = other.consumed;
	valid = true;
	return *this;
}

PanelKeyEvent::PanelKeyEvent(const PanelKeyEvent& other)
	: key(other.key), scancode(other.scancode), action(other.action), mods(other.mods),
	  press(other.press), release(other.release), repeat(other.repeat), held(other.held),
	  keyName(other.keyName), consumed(other.consumed), valid(other.valid) {
}

PanelKeyEvent& PanelKeyEvent::operator=(const PanelKeyEvent& other) {
	if (this == &other)
		return *this;
	key = other.key;
	scancode = other.scancode;
	action = other.action;
	mods = other.mods;
	press = other.press;
	release = other.release;
	repeat = other.repeat;
	held = other.held;
	keyName = other.keyName;
	consumed = other.consumed;
	valid = true;
	return *this;
}

PanelTextEvent::PanelTextEvent(const PanelTextEvent& other)
	: codepoint(other.codepoint), text(other.text), consumed(other.consumed), valid(other.valid) {
}

PanelTextEvent& PanelTextEvent::operator=(const PanelTextEvent& other) {
	if (this == &other)
		return *this;
	codepoint = other.codepoint;
	text = other.text;
	consumed = other.consumed;
	valid = true;
	return *this;
}

static bool mouseValid(const PanelMouseEvent* self) { return self && self->valid; }
static bool keyValid(const PanelKeyEvent* self) { return self && self->valid; }
static bool textValid(const PanelTextEvent* self) { return self && self->valid; }

static double Mouse_getX(const PanelMouseEvent* self) { return mouseValid(self) ? self->x : 0.0; }
static double Mouse_getY(const PanelMouseEvent* self) { return mouseValid(self) ? self->y : 0.0; }
static double Mouse_getPanelX(const PanelMouseEvent* self) { return mouseValid(self) ? self->panelX : 0.0; }
static double Mouse_getPanelY(const PanelMouseEvent* self) { return mouseValid(self) ? self->panelY : 0.0; }
static double Mouse_getDx(const PanelMouseEvent* self) { return mouseValid(self) ? self->dx : 0.0; }
static double Mouse_getDy(const PanelMouseEvent* self) { return mouseValid(self) ? self->dy : 0.0; }
static double Mouse_getScrollX(const PanelMouseEvent* self) { return mouseValid(self) ? self->scrollX : 0.0; }
static double Mouse_getScrollY(const PanelMouseEvent* self) { return mouseValid(self) ? self->scrollY : 0.0; }
static int Mouse_getButton(const PanelMouseEvent* self) { return mouseValid(self) ? self->button : 0; }
static int Mouse_getAction(const PanelMouseEvent* self) { return mouseValid(self) ? self->action : 0; }
static int Mouse_getMods(const PanelMouseEvent* self) { return mouseValid(self) ? self->mods : 0; }
static bool Mouse_getPress(const PanelMouseEvent* self) { return mouseValid(self) && self->press; }
static bool Mouse_getRelease(const PanelMouseEvent* self) { return mouseValid(self) && self->release; }
static bool Mouse_getMove(const PanelMouseEvent* self) { return mouseValid(self) && self->move; }
static bool Mouse_getDragging(const PanelMouseEvent* self) { return mouseValid(self) && self->dragging; }
static bool Mouse_getWheel(const PanelMouseEvent* self) { return mouseValid(self) && self->wheel; }
static bool Mouse_getDoubleClick(const PanelMouseEvent* self) { return mouseValid(self) && self->doubleClick; }
static bool Mouse_getConsumed(const PanelMouseEvent* self) { return mouseValid(self) && self->consumed; }
static void Mouse_setConsumed(PanelMouseEvent* self, bool v) { if (mouseValid(self)) self->consumed = v; }

static int Key_getKey(const PanelKeyEvent* self) { return keyValid(self) ? self->key : 0; }
static int Key_getScancode(const PanelKeyEvent* self) { return keyValid(self) ? self->scancode : 0; }
static int Key_getAction(const PanelKeyEvent* self) { return keyValid(self) ? self->action : 0; }
static int Key_getMods(const PanelKeyEvent* self) { return keyValid(self) ? self->mods : 0; }
static std::string Key_getKeyName(const PanelKeyEvent* self) { return keyValid(self) ? self->keyName : ""; }
static bool Key_getPress(const PanelKeyEvent* self) { return keyValid(self) && self->press; }
static bool Key_getRelease(const PanelKeyEvent* self) { return keyValid(self) && self->release; }
static bool Key_getRepeat(const PanelKeyEvent* self) { return keyValid(self) && self->repeat; }
static bool Key_getHeld(const PanelKeyEvent* self) { return keyValid(self) && self->held; }
static bool Key_getConsumed(const PanelKeyEvent* self) { return keyValid(self) && self->consumed; }
static void Key_setConsumed(PanelKeyEvent* self, bool v) { if (keyValid(self)) self->consumed = v; }

static uint32_t Text_getCodepoint(const PanelTextEvent* self) { return textValid(self) ? self->codepoint : 0; }
static std::string Text_getText(const PanelTextEvent* self) { return textValid(self) ? self->text : ""; }
static bool Text_getConsumed(const PanelTextEvent* self) { return textValid(self) && self->consumed; }
static void Text_setConsumed(PanelTextEvent* self, bool v) { if (textValid(self)) self->consumed = v; }

////////////////////
// Global panel functions
////////////////////


static std::string asRgba(int r, int g, int b, int a) {
	return rgbaString(r, g, b, a);
}
static std::string asRgba3(int r, int g, int b) {
	return rgbaString(r, g, b, 255);
}
static std::string asThemeColor(const std::string& name) {
	const theme::Palette p = theme::palette();
	std::string n = lowerStr(name);
	if (n == "bg" || n == "background") return hexColor(p.bg);
	if (n == "panel") return hexColor(p.panel);
	if (n == "panelalt" || n == "panel-alt") return hexColor(p.panelAlt);
	if (n == "header") return hexColor(p.header);
	if (n == "control" || n == "controlbg") return hexColor(p.controlBg);
	if (n == "controlhover") return hexColor(p.controlHover);
	if (n == "border") return hexColor(p.border);
	if (n == "borderstrong") return hexColor(p.borderStrong);
	if (n == "separator") return hexColor(p.separator);
	if (n == "text") return hexColor(p.text);
	if (n == "muted") return hexColor(p.muted);
	if (n == "accent") return hexColor(p.accent);
	if (n == "accenttext") return hexColor(p.accentText);
	if (n == "accentsoft") return hexColor(p.accentSoft);
	if (n == "danger") return hexColor(p.danger);
	if (n == "grid") return hexColor(p.grid);
	return "#000000";
}
static int asKeyCode(const std::string& input) {
	std::string n = lowerStr(input);
	if (n.size() == 1) {
		char c = n[0];
		if (c >= 'a' && c <= 'z') return GLFW_KEY_A + (c - 'a');
		if (c >= '0' && c <= '9') return GLFW_KEY_0 + (c - '0');
		if (c == ' ') return GLFW_KEY_SPACE;
		if (c == '-') return GLFW_KEY_MINUS;
		if (c == '=') return GLFW_KEY_EQUAL;
		if (c == '[') return GLFW_KEY_LEFT_BRACKET;
		if (c == ']') return GLFW_KEY_RIGHT_BRACKET;
		if (c == ';') return GLFW_KEY_SEMICOLON;
		if (c == '\'') return GLFW_KEY_APOSTROPHE;
		if (c == ',') return GLFW_KEY_COMMA;
		if (c == '.') return GLFW_KEY_PERIOD;
		if (c == '/') return GLFW_KEY_SLASH;
		if (c == '\\') return GLFW_KEY_BACKSLASH;
	}
	if (n == "space") return GLFW_KEY_SPACE;
	if (n == "enter" || n == "return") return GLFW_KEY_ENTER;
	if (n == "escape" || n == "esc") return GLFW_KEY_ESCAPE;
	if (n == "tab") return GLFW_KEY_TAB;
	if (n == "backspace") return GLFW_KEY_BACKSPACE;
	if (n == "delete" || n == "del") return GLFW_KEY_DELETE;
	if (n == "insert") return GLFW_KEY_INSERT;
	if (n == "left") return GLFW_KEY_LEFT;
	if (n == "right") return GLFW_KEY_RIGHT;
	if (n == "up") return GLFW_KEY_UP;
	if (n == "down") return GLFW_KEY_DOWN;
	if (n == "home") return GLFW_KEY_HOME;
	if (n == "end") return GLFW_KEY_END;
	if (n == "pageup") return GLFW_KEY_PAGE_UP;
	if (n == "pagedown") return GLFW_KEY_PAGE_DOWN;
	if (n == "shift") return GLFW_KEY_LEFT_SHIFT;
	if (n == "ctrl" || n == "control") return GLFW_KEY_LEFT_CONTROL;
	if (n == "alt" || n == "option") return GLFW_KEY_LEFT_ALT;
	if (n == "cmd" || n == "command" || n == "super") return GLFW_KEY_LEFT_SUPER;
	if (n.size() >= 2 && n[0] == 'f') {
		int num = std::atoi(n.c_str() + 1);
		if (num >= 1 && num <= 25)
			return GLFW_KEY_F1 + (num - 1);
	}
	return 0;
}
static bool asHasShift(int mods) { return (mods & GLFW_MOD_SHIFT) != 0; }
static bool asHasCtrl(int mods) { return (mods & RACK_MOD_CTRL) != 0; }
static bool asHasAlt(int mods) { return (mods & GLFW_MOD_ALT) != 0; }


////////////////////
// Registration
////////////////////


static void checkReg(int r, const char* what) {
	if (r < 0) {
		std::fprintf(stderr, "rack: panel API registration failed (%s): %d\n", what, r);
		std::exit(2);
	}
}


#define PREG(T, DECL, FN) checkReg(engine->RegisterObjectMethod(T, DECL, asFUNCTION(FN), asCALL_CDECL_OBJFIRST), DECL)


void registerScriptApi(asIScriptEngine* engine) {
	auto regRefType = [&](const char* name, asSFuncPtr addRefFn, asSFuncPtr releaseFn) {
		checkReg(engine->RegisterObjectType(name, 0, asOBJ_REF), name);
		checkReg(engine->RegisterObjectBehaviour(name, asBEHAVE_ADDREF, "void f()", addRefFn, asCALL_CDECL_OBJFIRST), name);
		checkReg(engine->RegisterObjectBehaviour(name, asBEHAVE_RELEASE, "void f()", releaseFn, asCALL_CDECL_OBJFIRST), name);
	};
	regRefType("Panel", asFUNCTION(Panel_scriptAddRef), asFUNCTION(Panel_scriptRelease));
	regRefType("Component", asFUNCTION(Component_scriptAddRef), asFUNCTION(Component_scriptRelease));
	regRefType("Macro", asFUNCTION(Macro_scriptAddRef), asFUNCTION(Macro_scriptRelease));
	regRefType("CanvasImage", asFUNCTION(CanvasImage_scriptAddRef), asFUNCTION(CanvasImage_scriptRelease));
	regRefType("Path", asFUNCTION(Path_scriptAddRef), asFUNCTION(Path_scriptRelease));
	checkReg(engine->RegisterObjectBehaviour("Path", asBEHAVE_FACTORY, "Path@ f()", asFUNCTION(Path_factory), asCALL_CDECL), "Path");
	regRefType("Canvas", asFUNCTION(Canvas_scriptAddRef), asFUNCTION(Canvas_scriptRelease));
	regRefType("MouseEvent", asFUNCTION(MouseEvent_scriptAddRef), asFUNCTION(MouseEvent_scriptRelease));
	regRefType("KeyEvent", asFUNCTION(KeyEvent_scriptAddRef), asFUNCTION(KeyEvent_scriptRelease));
	regRefType("TextEvent", asFUNCTION(TextEvent_scriptAddRef), asFUNCTION(TextEvent_scriptRelease));

	// Panel
	PREG("Panel", "int get_hp() const", Panel_getHp);
	PREG("Panel", "void set_hp(int hp)", Panel_setHp);
	PREG("Panel", "void addView(const string &in name)", Panel_addView);
	PREG("Panel", "bool setView(const string &in name)", Panel_setView);
	PREG("Panel", "string get_view() const", Panel_getView);
	PREG("Panel", "int get_viewCount() const", Panel_getViewCount);
	PREG("Panel", "string viewAt(int index) const", Panel_viewAt);
	PREG("Panel", "bool hasView(const string &in name) const", Panel_hasView);
	PREG("Panel", "bool renameView(const string &in oldName, const string &in newName)", Panel_renameView);
	PREG("Panel", "bool removeView(const string &in name)", Panel_removeView);
	PREG("Panel", "bool moveView(const string &in name, int index)", Panel_moveView);
	PREG("Panel", "string duplicateView(const string &in name, const string &in newName = \"\")", Panel_duplicateView);
	PREG("Panel", "bool get_isPresentation() const", Panel_isPresentation);
	PREG("Panel", "int64 get_subpatchId() const", Panel_getSubpatchId);
	PREG("Panel", "double get_width() const", Panel_getWidth);
	PREG("Panel", "double get_height() const", Panel_getHeight);
	PREG("Panel", "string get_title() const", Panel_getTitle);
	PREG("Panel", "void set_title(const string &in title)", Panel_setTitle);
	PREG("Panel", "string get_background() const", Panel_getBackground);
	PREG("Panel", "void set_background(const string &in color)", Panel_setBackground);
	PREG("Panel", "string get_accent() const", Panel_getAccent);
	PREG("Panel", "void set_accent(const string &in color)", Panel_setAccent);
	PREG("Panel", "string get_onDraw() const", Panel_getOnDraw);
	PREG("Panel", "void set_onDraw(const string &in name)", Panel_setOnDraw);
	PREG("Panel", "string get_onMouse() const", Panel_getOnMouse);
	PREG("Panel", "void set_onMouse(const string &in name)", Panel_setOnMouse);
	PREG("Panel", "string get_onKey() const", Panel_getOnKey);
	PREG("Panel", "void set_onKey(const string &in name)", Panel_setOnKey);
	PREG("Panel", "string get_onText() const", Panel_getOnText);
	PREG("Panel", "void set_onText(const string &in name)", Panel_setOnText);
	PREG("Panel", "Component@ addKnob(const string &in label, double x, double y, double radius = 14.0)", Panel_addKnob);
	PREG("Panel", "Component@ addSlider(const string &in label, double x, double y, double w, double h, bool horizontal = false)", Panel_addSlider);
	PREG("Panel", "Component@ addButton(const string &in label, double x, double y, double w, double h)", Panel_addButton);
	PREG("Panel", "Component@ addToggle(const string &in label, double x, double y, double w, double h)", Panel_addToggle);
	PREG("Panel", "Component@ addLabel(const string &in text, double x, double y, double size = 10.0, const string &in color = \"\")", Panel_addLabel);
	PREG("Panel", "Component@ addLed(const string &in label, double x, double y, double radius = 5.0, const string &in color = \"\")", Panel_addLed);
	PREG("Panel", "Component@ addMeter(const string &in label, double x, double y, double w, double h, const string &in color = \"\")", Panel_addMeter);
	PREG("Panel", "Component@ addDisplay(const string &in label, double x, double y, double w, double h)", Panel_addDisplay);
	PREG("Panel", "Component@ addCustom(const string &in name, double x, double y, double w, double h)", Panel_addCustom);
	PREG("Panel", "Component@ addImage(const string &in name, double x, double y, double w, double h, const string &in asset)", Panel_addImage);
	PREG("Panel", "CanvasImage@ createImage(const string &in name, double width, double height, const string &in drawCallback = \"\")", Panel_createImage);
	PREG("Panel", "CanvasImage@ image(const string &in name) const", Panel_getImage);
	PREG("Panel", "CanvasImage@ imageAt(int index) const", Panel_imageAt);
	PREG("Panel", "int get_imageCount() const", Panel_getImageCount);
	PREG("Panel", "double get_drawMs() const", Panel_getDrawMs);
	PREG("Panel", "Component@ addFilmstrip(const string &in name, const string &in label, double x, double y, double w, double h, const string &in asset, int frames = 1, int columns = 1, int rows = 1, const string &in behavior = \"static\")", Panel_addFilmstrip);
	PREG("Panel", "Component@ addAudioView(const string &in kind, const string &in name, double x, double y, double w, double h, const string &in source)", Panel_addAudioView);
	PREG("Panel", "Component@ component(const string &in name) const", Panel_getComponent);
	PREG("Panel", "Component@ componentAt(int index) const", Panel_componentAt);
	PREG("Panel", "int get_componentCount() const", Panel_getComponentCount);
	PREG("Panel", "bool removeComponent(const string &in name)", Panel_removeComponent);
	PREG("Panel", "Macro@ addMacro(const string &in name, double value = 0.5)", Panel_addMacro);
	PREG("Panel", "Macro@ macro(const string &in name) const", Panel_getMacro);
	PREG("Panel", "Macro@ macroAt(int index) const", Panel_macroAt);
	PREG("Panel", "int get_macroCount() const", Panel_getMacroCount);

	// Component
	PREG("Component", "int get_id() const", Component_getId);
	PREG("Component", "string get_name() const", Component_getName);
	PREG("Component", "void set_name(const string &in name)", Component_setName);
	PREG("Component", "string get_kind() const", Component_getKind);
	PREG("Component", "string get_label() const", Component_getLabel);
	PREG("Component", "void set_label(const string &in label)", Component_setLabel);
	PREG("Component", "string get_view() const", Component_getView);
	PREG("Component", "void set_view(const string &in name)", Component_setView);
	PREG("Component", "string get_viewTarget() const", Component_getViewTarget);
	PREG("Component", "void set_viewTarget(const string &in name)", Component_setViewTarget);
	PREG("Component", "double get_x() const", Component_getX);
	PREG("Component", "void set_x(double x)", Component_setX);
	PREG("Component", "double get_y() const", Component_getY);
	PREG("Component", "void set_y(double y)", Component_setY);
	PREG("Component", "double get_width() const", Component_getWidth);
	PREG("Component", "void set_width(double w)", Component_setWidth);
	PREG("Component", "double get_height() const", Component_getHeight);
	PREG("Component", "void set_height(double h)", Component_setHeight);
	PREG("Component", "double get_value() const", Component_getValue);
	PREG("Component", "void set_value(double value)", Component_setValue);
	PREG("Component", "bool get_visible() const", Component_getVisible);
	PREG("Component", "void set_visible(bool v)", Component_setVisible);
	PREG("Component", "bool get_enabled() const", Component_getEnabled);
	PREG("Component", "void set_enabled(bool v)", Component_setEnabled);
	PREG("Component", "string get_color() const", Component_getColor);
	PREG("Component", "void set_color(const string &in color)", Component_setColor);
	PREG("Component", "string get_background() const", Component_getBackground);
	PREG("Component", "void set_background(const string &in color)", Component_setBackground);
	PREG("Component", "string get_onDraw() const", Component_getOnDraw);
	PREG("Component", "void set_onDraw(const string &in name)", Component_setOnDraw);
	PREG("Component", "string get_onMouse() const", Component_getOnMouse);
	PREG("Component", "void set_onMouse(const string &in name)", Component_setOnMouse);
	PREG("Component", "string get_onKey() const", Component_getOnKey);
	PREG("Component", "void set_onKey(const string &in name)", Component_setOnKey);
	PREG("Component", "string get_onText() const", Component_getOnText);
	PREG("Component", "void set_onText(const string &in name)", Component_setOnText);
	PREG("Component", "string get_onWheel() const", Component_getOnWheel);
	PREG("Component", "void set_onWheel(const string &in name)", Component_setOnWheel);
	PREG("Component", "string get_onClick() const", Component_getOnClick);
	PREG("Component", "void set_onClick(const string &in name)", Component_setOnClick);
	PREG("Component", "string get_onChange() const", Component_getOnChange);
	PREG("Component", "void set_onChange(const string &in name)", Component_setOnChange);
	PREG("Component", "bool get_hovered() const", Component_getHovered);
	PREG("Component", "bool get_pressed() const", Component_getPressed);
	PREG("Component", "bool get_dragging() const", Component_getDragging);
	PREG("Component", "string get_macro() const", Component_getMacro);
	PREG("Component", "string get_asset() const", Component_getAsset);
	PREG("Component", "void set_asset(const string &in id)", Component_setAsset);
	PREG("Component", "int get_frames() const", Component_getFrames);
	PREG("Component", "void set_frames(int frames)", Component_setFrames);
	PREG("Component", "int get_columns() const", Component_getColumns);
	PREG("Component", "void set_columns(int columns)", Component_setColumns);
	PREG("Component", "int get_rows() const", Component_getRows);
	PREG("Component", "void set_rows(int rows)", Component_setRows);
	PREG("Component", "string get_behavior() const", Component_getBehavior);
	PREG("Component", "void set_behavior(const string &in behavior)", Component_setBehavior);
	PREG("Component", "string get_fit() const", Component_getFit);
	PREG("Component", "void set_fit(const string &in fit)", Component_setFit);
	PREG("Component", "double get_opacity() const", Component_getOpacity);
	PREG("Component", "void set_opacity(double opacity)", Component_setOpacity);
	PREG("Component", "bool get_invert() const", Component_getInvert);
	PREG("Component", "void set_invert(bool invert)", Component_setInvert);
	PREG("Component", "void bind(const Module &in m, const string &in param, double min = 0.0, double max = 1.0)", Component_bindModule);
	PREG("Component", "void bind(const string &in moduleQuery, const string &in param, double min = 0.0, double max = 1.0)", Component_bindQuery);
	PREG("Component", "void bindId(int64 moduleId, const string &in param, double min = 0.0, double max = 1.0)", Component_bindId);
	PREG("Component", "void bindParam(const string &in param, double min = 0.0, double max = 1.0)", Component_bindParam);
	PREG("Component", "void bindMacro(Macro@ m)", Component_bindMacro);
	PREG("Component", "void clearBindings()", Component_clearBindings);
	PREG("Component", "int get_bindingCount() const", Component_getBindingCount);
	PREG("Component", "string get_audioSource() const", Component_getAudioSource);
	PREG("Component", "void set_audioSource(const string &in v)", Component_setAudioSource);
	PREG("Component", "int get_fftSize() const", Component_getFftSize);
	PREG("Component", "void set_fftSize(int v)", Component_setFftSize);
	PREG("Component", "string get_scale() const", Component_getScale);
	PREG("Component", "void set_scale(const string &in v)", Component_setScale);
	PREG("Component", "double get_smoothing() const", Component_getSmoothing);
	PREG("Component", "void set_smoothing(double v)", Component_setSmoothing);
	PREG("Component", "string get_displayMode() const", Component_getDisplayMode);
	PREG("Component", "void set_displayMode(const string &in v)", Component_setDisplayMode);
	PREG("Component", "string get_trigger() const", Component_getTrigger);
	PREG("Component", "void set_trigger(const string &in v)", Component_setTrigger);
	PREG("Component", "int get_cycles() const", Component_getCycles);
	PREG("Component", "void set_cycles(int v)", Component_setCycles);
	PREG("Component", "string get_colorMode() const", Component_getColorMode);
	PREG("Component", "void set_colorMode(const string &in v)", Component_setColorMode);
	PREG("Component", "string get_orientation() const", Component_getOrientation);
	PREG("Component", "void set_orientation(const string &in v)", Component_setOrientation);
	PREG("Component", "double get_tilt() const", Component_getTilt);
	PREG("Component", "void set_tilt(double v)", Component_setTilt);
	PREG("Component", "int get_historyColumns() const", Component_getHistoryColumns);
	PREG("Component", "void set_historyColumns(int v)", Component_setHistoryColumns);
	PREG("Component", "double get_calDb() const", Component_getCalDb);
	PREG("Component", "void set_calDb(double v)", Component_setCalDb);
	PREG("Component", "string get_overlay() const", Component_getOverlay);
	PREG("Component", "void set_overlay(const string &in v)", Component_setOverlay);
	PREG("Component", "bool get_peakHistory() const", Component_getPeakHistory);
	PREG("Component", "void set_peakHistory(bool v)", Component_setPeakHistory);
	PREG("Component", "bool get_waveformLoop() const", Component_getWaveformLoop);
	PREG("Component", "void set_waveformLoop(bool v)", Component_setWaveformLoop);
	PREG("Component", "double get_waveformSpeed() const", Component_getWaveformSpeed);
	PREG("Component", "void set_waveformSpeed(double v)", Component_setWaveformSpeed);

	// Macro
	PREG("Macro", "string get_name() const", Macro_getName);
	PREG("Macro", "double get_value() const", Macro_getValue);
	PREG("Macro", "void set_value(double value)", Macro_setValue);
	PREG("Macro", "bool get_pressed() const", Macro_getPressed);
	PREG("Macro", "string get_onChange() const", Macro_getOnChange);
	PREG("Macro", "void set_onChange(const string &in name)", Macro_setOnChange);
	PREG("Macro", "void bind(const Module &in m, const string &in param, double min = 0.0, double max = 1.0)", Macro_bindModule);
	PREG("Macro", "void bind(const string &in moduleQuery, const string &in param, double min = 0.0, double max = 1.0)", Macro_bindQuery);
	PREG("Macro", "void bindId(int64 moduleId, const string &in param, double min = 0.0, double max = 1.0)", Macro_bindId);
	PREG("Macro", "void bindParam(const string &in param, double min = 0.0, double max = 1.0)", Macro_bindParam);
	PREG("Macro", "void clearBindings()", Macro_clearBindings);
	PREG("Macro", "int get_bindingCount() const", Macro_getBindingCount);

	// CanvasImage
	PREG("CanvasImage", "string get_name() const", CanvasImage_getName);
	PREG("CanvasImage", "double get_width() const", CanvasImage_getWidth);
	PREG("CanvasImage", "double get_height() const", CanvasImage_getHeight);
	PREG("CanvasImage", "string get_onDraw() const", CanvasImage_getOnDraw);
	PREG("CanvasImage", "void set_onDraw(const string &in name)", CanvasImage_setOnDraw);
	PREG("CanvasImage", "bool get_dirty() const", CanvasImage_getDirty);
	PREG("CanvasImage", "void set_dirty(bool dirty)", CanvasImage_setDirty);
	PREG("CanvasImage", "bool get_valid() const", CanvasImage_getValid);
	PREG("CanvasImage", "int get_renderCount() const", CanvasImage_getRenderCount);
	PREG("CanvasImage", "int get_blitCount() const", CanvasImage_getBlitCount);
	PREG("CanvasImage", "double get_lastRenderMs() const", CanvasImage_getLastRenderMs);
	PREG("CanvasImage", "void invalidate()", CanvasImage_invalidate);
	PREG("CanvasImage", "void resize(double width, double height)", CanvasImage_resize);

	// Path
	PREG("Path", "void reset()", Path_reset);
	PREG("Path", "int get_commandCount() const", Path_getCommandCount);
	PREG("Path", "bool get_empty() const", Path_getEmpty);
	PREG("Path", "void moveTo(double x, double y)", Path_moveTo);
	PREG("Path", "void lineTo(double x, double y)", Path_lineTo);
	PREG("Path", "void quadTo(double cx, double cy, double x, double y)", Path_quadTo);
	PREG("Path", "void cubicTo(double c1x, double c1y, double c2x, double c2y, double x, double y)", Path_cubicTo);
	PREG("Path", "void arc(double cx, double cy, double r, double a0, double a1, int dir = 1)", Path_arc);
	PREG("Path", "void closePath()", Path_closePath);
	PREG("Path", "void line(double x1, double y1, double x2, double y2)", Path_line);
	PREG("Path", "void rect(double x, double y, double w, double h)", Path_rect);
	PREG("Path", "void roundRect(double x, double y, double w, double h, double r)", Path_roundRect);
	PREG("Path", "void circle(double cx, double cy, double r)", Path_circle);
	PREG("Path", "void addPolyline(array<double>@ points, bool closed = false)", Path_addPolyline);
	PREG("Path", "void addLines(array<double>@ points)", Path_addLines);

	// Canvas
	PREG("Canvas", "double get_width() const", Canvas_getWidth);
	PREG("Canvas", "double get_height() const", Canvas_getHeight);
	PREG("Canvas", "string get_imageName() const", Canvas_getImageName);
	PREG("Canvas", "void drawImage(CanvasImage@ image, double x, double y, double w = -1.0, double h = -1.0, double alpha = 1.0, const string &in fit = \"stretch\")", Canvas_drawImage);
	PREG("Canvas", "void drawImage(const string &in name, double x, double y, double w = -1.0, double h = -1.0, double alpha = 1.0, const string &in fit = \"stretch\")", Canvas_drawImageName);
	PREG("Canvas", "void drawImageRegion(CanvasImage@ image, double sx, double sy, double sw, double sh, double x, double y, double w, double h, double alpha = 1.0)", Canvas_drawImageRegion);
	PREG("Canvas", "void fillPath(Path@ path, const string &in color = \"\")", Canvas_fillPath);
	PREG("Canvas", "void strokePath(Path@ path, const string &in color = \"\", double width = 0.0)", Canvas_strokePath);
	PREG("Canvas", "void drawPath(Path@ path, const string &in fillColor = \"\", const string &in strokeColor = \"\", double width = 0.0)", Canvas_drawPath);
	PREG("Canvas", "void save()", Canvas_save);
	PREG("Canvas", "void restore()", Canvas_restore);
	PREG("Canvas", "void translate(double x, double y)", Canvas_translate);
	PREG("Canvas", "void rotate(double radians)", Canvas_rotate);
	PREG("Canvas", "void scale(double sx, double sy)", Canvas_scale);
	PREG("Canvas", "void alpha(double a)", Canvas_alpha);
	PREG("Canvas", "void clipRect(double x, double y, double w, double h)", Canvas_clipRect);
	PREG("Canvas", "void setFill(const string &in color)", Canvas_setFill);
	PREG("Canvas", "void setStroke(const string &in color)", Canvas_setStroke);
	PREG("Canvas", "void setStrokeWidth(double width)", Canvas_setStrokeWidth);
	PREG("Canvas", "void setLineCap(int cap)", Canvas_setLineCap);
	PREG("Canvas", "void setLineJoin(int join)", Canvas_setLineJoin);
	PREG("Canvas", "void setFillLinear(double x0, double y0, double x1, double y1, const string &in color0, const string &in color1)", Canvas_setFillLinear);
	PREG("Canvas", "void setStrokeLinear(double x0, double y0, double x1, double y1, const string &in color0, const string &in color1)", Canvas_setStrokeLinear);
	PREG("Canvas", "void setFillRadial(double cx, double cy, double r0, double r1, const string &in color0, const string &in color1)", Canvas_setFillRadial);
	PREG("Canvas", "void setStrokeRadial(double cx, double cy, double r0, double r1, const string &in color0, const string &in color1)", Canvas_setStrokeRadial);
	PREG("Canvas", "void fillRect(double x, double y, double w, double h, const string &in color = \"\")", Canvas_fillRect);
	PREG("Canvas", "void strokeRect(double x, double y, double w, double h, const string &in color = \"\", double width = 0.0)", Canvas_strokeRect);
	PREG("Canvas", "void fillRoundRect(double x, double y, double w, double h, double r, const string &in color = \"\")", Canvas_fillRoundRect);
	PREG("Canvas", "void strokeRoundRect(double x, double y, double w, double h, double r, const string &in color = \"\", double width = 0.0)", Canvas_strokeRoundRect);
	PREG("Canvas", "void fillCircle(double cx, double cy, double r, const string &in color = \"\")", Canvas_fillCircle);
	PREG("Canvas", "void strokeCircle(double cx, double cy, double r, const string &in color = \"\", double width = 0.0)", Canvas_strokeCircle);
	PREG("Canvas", "void line(double x1, double y1, double x2, double y2, const string &in color = \"\", double width = 0.0)", Canvas_line);
	PREG("Canvas", "void beginPath()", Canvas_beginPath);
	PREG("Canvas", "void moveTo(double x, double y)", Canvas_moveTo);
	PREG("Canvas", "void lineTo(double x, double y)", Canvas_lineTo);
	PREG("Canvas", "void quadTo(double cx, double cy, double x, double y)", Canvas_quadTo);
	PREG("Canvas", "void cubicTo(double c1x, double c1y, double c2x, double c2y, double x, double y)", Canvas_cubicTo);
	PREG("Canvas", "void arc(double cx, double cy, double r, double a0, double a1, int dir = 1)", Canvas_arc);
	PREG("Canvas", "void closePath()", Canvas_closePath);
	PREG("Canvas", "void fill(const string &in color = \"\")", Canvas_fill);
	PREG("Canvas", "void stroke(const string &in color = \"\", double width = 0.0)", Canvas_stroke);
	PREG("Canvas", "void setTextAlign(int horizontal, int vertical)", Canvas_setTextAlign);
	PREG("Canvas", "void setFontWeight(int weight)", Canvas_setFontWeight);
	PREG("Canvas", "void text(const string &in text, double x, double y, double size = 10.0, const string &in color = \"\", int align = -1)", Canvas_text);
	PREG("Canvas", "void textSpaced(const string &in text, double x, double y, double size, double spacing, const string &in color = \"\", int align = -1)", Canvas_textSpaced);
	PREG("Canvas", "double textWidth(const string &in text, double size = 10.0)", Canvas_textWidth);
	PREG("Canvas", "double textWidthSpaced(const string &in text, double size, double spacing)", Canvas_textWidthSpaced);
	PREG("Canvas", "double textHeight(double size = 10.0)", Canvas_textHeight);
	PREG("Canvas", "void icon(const string &in name, double x, double y, double size, const string &in color = \"\")", Canvas_icon);
	PREG("Canvas", "void reset()", Canvas_reset);

	// MouseEvent
	PREG("MouseEvent", "double get_x() const", Mouse_getX);
	PREG("MouseEvent", "double get_y() const", Mouse_getY);
	PREG("MouseEvent", "double get_panelX() const", Mouse_getPanelX);
	PREG("MouseEvent", "double get_panelY() const", Mouse_getPanelY);
	PREG("MouseEvent", "double get_dx() const", Mouse_getDx);
	PREG("MouseEvent", "double get_dy() const", Mouse_getDy);
	PREG("MouseEvent", "double get_scrollX() const", Mouse_getScrollX);
	PREG("MouseEvent", "double get_scrollY() const", Mouse_getScrollY);
	PREG("MouseEvent", "int get_button() const", Mouse_getButton);
	PREG("MouseEvent", "int get_action() const", Mouse_getAction);
	PREG("MouseEvent", "int get_mods() const", Mouse_getMods);
	PREG("MouseEvent", "bool get_press() const", Mouse_getPress);
	PREG("MouseEvent", "bool get_release() const", Mouse_getRelease);
	PREG("MouseEvent", "bool get_move() const", Mouse_getMove);
	PREG("MouseEvent", "bool get_dragging() const", Mouse_getDragging);
	PREG("MouseEvent", "bool get_wheel() const", Mouse_getWheel);
	PREG("MouseEvent", "bool get_doubleClick() const", Mouse_getDoubleClick);
	PREG("MouseEvent", "bool get_consumed() const", Mouse_getConsumed);
	PREG("MouseEvent", "void set_consumed(bool consumed)", Mouse_setConsumed);

	// KeyEvent
	PREG("KeyEvent", "int get_key() const", Key_getKey);
	PREG("KeyEvent", "int get_scancode() const", Key_getScancode);
	PREG("KeyEvent", "int get_action() const", Key_getAction);
	PREG("KeyEvent", "int get_mods() const", Key_getMods);
	PREG("KeyEvent", "string get_keyName() const", Key_getKeyName);
	PREG("KeyEvent", "bool get_press() const", Key_getPress);
	PREG("KeyEvent", "bool get_release() const", Key_getRelease);
	PREG("KeyEvent", "bool get_repeat() const", Key_getRepeat);
	PREG("KeyEvent", "bool get_held() const", Key_getHeld);
	PREG("KeyEvent", "bool get_consumed() const", Key_getConsumed);
	PREG("KeyEvent", "void set_consumed(bool consumed)", Key_setConsumed);

	// TextEvent
	PREG("TextEvent", "uint get_codepoint() const", Text_getCodepoint);
	PREG("TextEvent", "string get_text() const", Text_getText);
	PREG("TextEvent", "bool get_consumed() const", Text_getConsumed);
	PREG("TextEvent", "void set_consumed(bool consumed)", Text_setConsumed);

	// Global functions
	checkReg(engine->RegisterGlobalFunction("string rgba(int r, int g, int b, int a = 255)", asFUNCTION(asRgba), asCALL_CDECL), "rgba");
	checkReg(engine->RegisterGlobalFunction("string rgba(int r, int g, int b)", asFUNCTION(asRgba3), asCALL_CDECL), "rgba");
	checkReg(engine->RegisterGlobalFunction("string themeColor(const string &in name)", asFUNCTION(asThemeColor), asCALL_CDECL), "themeColor");
	checkReg(engine->RegisterGlobalFunction("int keyCode(const string &in name)", asFUNCTION(asKeyCode), asCALL_CDECL), "keyCode");
	checkReg(engine->RegisterGlobalFunction("bool hasShift(int mods)", asFUNCTION(asHasShift), asCALL_CDECL), "hasShift");
	checkReg(engine->RegisterGlobalFunction("bool hasCtrl(int mods)", asFUNCTION(asHasCtrl), asCALL_CDECL), "hasCtrl");
	checkReg(engine->RegisterGlobalFunction("bool hasAlt(int mods)", asFUNCTION(asHasAlt), asCALL_CDECL), "hasAlt");
}


struct PanelValueAction : history::Action {
	Manager* manager = NULL;
	int64_t subpatchId = 0;
	std::string valueName;
	double oldValue = 0.0;
	double newValue = 0.0;

	PanelValueAction(Manager* m, int64_t id, const std::string& valueName_, double oldV, double newV)
		: manager(m), subpatchId(id), valueName(valueName_), oldValue(oldV), newValue(newV) {
		name = "panel control";
	}
	void undo() override {
		if (manager)
			manager->applyHistoryValue(subpatchId, valueName, oldValue);
	}
	void redo() override {
		if (manager)
			manager->applyHistoryValue(subpatchId, valueName, newValue);
	}
};


////////////////////
// Manager
////////////////////


static uint64_t panelHashSource(const std::string& s) {
	uint64_t h = 1469598103934665603ull;
	for (unsigned char c : s) {
		h ^= c;
		h *= 1099511628211ull;
	}
	return h;
}


static std::string formatPanelNumber(double v) {
	char buf[48];
	std::snprintf(buf, sizeof(buf), "%.3g", v);
	return buf;
}


static bool componentInView(const Panel* p, const Component* c) {
	if (!p || !c)
		return false;
	if (p->views.empty() || c->view.empty())
		return true;
	return c->view == p->activeView;
}


static AudioSnapshotPtr audioSnapshotFor(const Component* c) {
	if (!c || c->audioSource.empty())
		return nullptr;
	doc::Document* d = doc::get();
	if (!d)
		return nullptr;
	AudioAnalysis* an = d->audioAnalysis();
	if (!an)
		return nullptr;
	return an->latest(c->audioSource);
}


static void configureAudioComponent(Component* c, AudioAnalysis* an) {
	if (!c || !an || c->audioSource.empty())
		return;
	bool changedSource = (c->audioConfiguredSource != c->audioSource);
	if (c->audioConfigured && !changedSource) {
		if (c->kind == ComponentKind::Spectrum) {
			if (c->audioConfiguredFft == c->fftSize && std::fabs(c->audioConfiguredSmoothing - c->smoothing) < 1e-6)
				return;
		}
		else if (c->kind == ComponentKind::Spectrogram) {
			if (c->audioConfiguredFft == c->fftSize && c->audioConfiguredCols == c->historyColumns && std::fabs(c->audioConfiguredSmoothing - c->smoothing) < 1e-6)
				return;
		}
		else {
			return;
		}
	}
	switch (c->kind) {
		case ComponentKind::Oscilloscope:
		case ComponentKind::Waveform:
			an->setWaveform(c->audioSource, 4096);
			break;
		case ComponentKind::Spectrum: {
			int sz = c->fftSize;
			static const int allowed[] = {1024, 2048, 4096, 8192, 16384};
			bool ok = false;
			for (int s : allowed) if (s == sz) ok = true;
			if (!ok) sz = 2048;
			an->setSpectrum(c->audioSource, sz, c->smoothing);
			break;
		}
		case ComponentKind::Spectrogram: {
			int sz = c->fftSize;
			static const int allowed[] = {1024, 2048, 4096, 8192};
			bool ok = false;
			for (int s : allowed) if (s == sz) ok = true;
			if (!ok) sz = 2048;
			an->setSpectrogram(c->audioSource, sz, c->historyColumns, 64, c->smoothing);
			break;
		}
		case ComponentKind::Loudness:
			an->setLoudness(c->audioSource);
			an->setLevels(c->audioSource);
			break;
		case ComponentKind::Vu:
			an->setLevels(c->audioSource);
			an->setLoudness(c->audioSource);
			break;
		case ComponentKind::Stereometer:
			an->setStereo(c->audioSource);
			break;
		default:
			break;
	}
	c->audioConfigured = true;
	c->audioConfiguredSource = c->audioSource;
	c->audioConfiguredFft = c->fftSize;
	c->audioConfiguredCols = c->historyColumns;
	c->audioConfiguredSmoothing = c->smoothing;
}


static NVGcolor audioHeatColor(double t) {
	t = std::fmax(0.0, std::fmin(1.0, t));
	// dark blue -> cyan -> magenta -> warm yellow
	double r, g, b;
	if (t < 0.33) {
		double u = t / 0.33;
		r = 8 + 40 * u;
		g = 14 + 200 * u;
		b = 40 + 215 * u;
	}
	else if (t < 0.66) {
		double u = (t - 0.33) / 0.33;
		r = 48 + 180 * u;
		g = 214 - 100 * u;
		b = 255;
	}
	else {
		double u = (t - 0.66) / 0.34;
		r = 228 + 27 * u;
		g = 114 + 130 * u;
		b = 255 - 180 * u;
	}
	return nvgRGBA((int) r, (int) g, (int) b, 255);
}


static void drawAudioComponent(NVGcontext* vg, Panel* panel, Component* c, const theme::Palette& pal) {
	if (!vg || !c)
		return;
	NVGcolor accent = c->color.empty() ? pal.accent : parseColor(c->color, pal.accent);
	NVGcolor bg = c->background.empty() ? color::lerp(pal.bg, pal.panel, 0.45f) : parseColor(c->background, pal.bg);
	NVGcolor text = pal.text;
	NVGcolor muted = pal.muted;
	float x = c->x, y = c->y, w = c->w, h = c->h;

	nvgSave(vg);
	nvgIntersectScissor(vg, x, y, w, h);
	// Card background
	nvgBeginPath(vg);
	nvgRoundedRect(vg, x, y, w, h, 6.f);
	nvgFillColor(vg, bg);
	nvgFill(vg);
	nvgStrokeWidth(vg, 1.f);
	nvgStrokeColor(vg, pal.border);
	nvgStroke(vg);

	AudioSnapshotPtr snap = audioSnapshotFor(c);
	const AudioSnapshot* s = snap.get();

	// Label overlay
	float titleH = 0.f;
	if (!c->label.empty()) {
		titleH = 14.f;
		panelText(vg, ellipsizeText(vg, c->label, 8.5f, true, std::max(10.f, w - 12.f)), x + 7.f, y + 9.f, 8.5f, true, color::alpha(text, 0.75f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
	}
	float px = x + 7.f;
	float py = y + 5.f + titleH;
	float pw = std::max(4.f, w - 14.f);
	float ph = std::max(4.f, h - 10.f - titleH);

	if (!s) {
		panelText(vg, c->audioSource.empty() ? "NO AUDIO SOURCE" : "WAITING FOR AUDIO...", x + w * 0.5f, y + h * 0.5f, 8.5f, false, color::alpha(muted, 0.8f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgRestore(vg);
		return;
	}
	if (!s->valid) {
		std::string msg = s->error.empty() ? "NO SIGNAL" : s->error;
		panelText(vg, ellipsizeText(vg, msg, 8.5f, false, std::max(10.f, w - 14.f)), x + w * 0.5f, y + h * 0.5f, 8.5f, false, color::alpha(muted, 0.85f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgRestore(vg);
		return;
	}

	switch (c->kind) {
		case ComponentKind::Oscilloscope:
		case ComponentKind::Waveform: {
			if (!s->hasWaveform || !s->waveform || s->waveform->size() < 2) {
				panelText(vg, "WAVEFORM OFF", x + w * 0.5f, y + h * 0.5f, 8.5f, false, color::alpha(muted, 0.8f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				break;
			}
			const std::vector<float>& wf = *s->waveform;
			int n = (int) wf.size();
			int start = 0;
			int count = n;
			// Grid
			nvgStrokeWidth(vg, 0.5f);
			nvgStrokeColor(vg, color::alpha(muted, 0.16f));
			for (int i = 1; i < 4; i++) {
				nvgBeginPath(vg);
				nvgMoveTo(vg, px, py + ph * i / 4.f);
				nvgLineTo(vg, px + pw, py + ph * i / 4.f);
				nvgStroke(vg);
			}
			nvgBeginPath(vg);
			nvgMoveTo(vg, px, py + ph * 0.5f);
			nvgLineTo(vg, px + pw, py + ph * 0.5f);
			nvgStroke(vg);

			if (c->trigger != "free") {
				// Rising zero crossing trigger
				int cross = -1;
				for (int i = 1; i < n; i++) {
					if (wf[(size_t) i - 1] < 0.f && wf[(size_t) i] >= 0.f) {
						cross = i;
						break;
					}
				}
				if (cross >= 0) {
					start = cross;
					double periodSamples = 0.0;
					if (s->waveformFrequencyHz > 0.0 && s->sampleRate > 0.f)
						periodSamples = s->sampleRate / s->waveformFrequencyHz;
					if (periodSamples > 1.0) {
						int cycles = std::max(1, std::min(8, c->cycles));
						count = (int) std::min<double>(n - start, periodSamples * cycles);
					}
					else {
						count = n - start;
					}
					if (count < 2)
						count = std::min(n, 64);
				}
			}
			float cy = py + ph * 0.5f;
			float amp = ph * 0.42f;
			nvgBeginPath(vg);
			for (int i = 0; i < count; i++) {
				float t = count > 1 ? (float) i / (float) (count - 1) : 0.f;
				float v = wf[(size_t) (start + i)] / 10.f;
				float xx = px + pw * t;
				float yy = cy - v * amp;
				if (i == 0) nvgMoveTo(vg, xx, yy);
				else nvgLineTo(vg, xx, yy);
			}
			nvgLineCap(vg, NVG_ROUND);
			nvgLineJoin(vg, NVG_ROUND);
			nvgStrokeWidth(vg, 5.f);
			nvgStrokeColor(vg, color::alpha(accent, 0.16f));
			nvgStroke(vg);
			nvgStrokeWidth(vg, 1.8f);
			nvgStrokeColor(vg, accent);
			nvgStroke(vg);
			if (c->peakHistory && s->hasLevels) {
				float hh = ph * (float) std::fmax(0.0, std::fmin(1.0, (s->peakDb + 60.0) / 60.0));
				nvgBeginPath(vg);
				nvgRect(vg, px, py + ph - hh, pw, hh);
				nvgFillColor(vg, color::alpha(accent, 0.08f));
				nvgFill(vg);
			}
			break;
		}
		case ComponentKind::Spectrum: {
			if (!s->hasSpectrum || !s->spectrumDb || s->spectrumDb->empty()) {
				panelText(vg, "SPECTRUM OFF", x + w * 0.5f, y + h * 0.5f, 8.5f, false, color::alpha(muted, 0.8f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				break;
			}
			const std::vector<float>& db = *s->spectrumDb;
			int bins = (int) db.size();
			float sr = s->sampleRate > 1.f ? s->sampleRate : 48000.f;
			float fMax = std::min(20000.f, sr * 0.5f);
			float fMin = 20.f;
			double minDb = -90.0;
			double maxDb = 0.0;
			int cols = std::max(8, std::min(256, (int) pw));
			auto sampleDb = [&](float t) -> double {
				double freq;
				if (c->scale == "linear")
					freq = (double) t * (sr * 0.5);
				else if (c->scale == "mel") {
					double mel = (double) t * (2595.0 * (std::log10(1.0 + fMax / 700.0)));
					freq = 700.0 * (std::pow(10.0, mel / 2595.0) - 1.0);
				}
				else
					freq = (double) fMin * std::pow((double) fMax / fMin, (double) t);
				int k = (int) std::llround(freq * s->fftSize / (double) sr);
				if (k < 0) k = 0;
				if (k >= bins) k = bins - 1;
				double v = db[(size_t) k] + c->tilt * std::log2(std::max(20.0, freq) / 1000.0);
				return v;
			};
			// Computed curves for line and bars
			std::vector<double> values((size_t) cols);
			for (int i = 0; i < cols; i++) {
				float t = (float) i / (float) std::max(1, cols - 1);
				values[(size_t) i] = sampleDb(t);
			}
			if (c->displayMode != "line") {
				float bw = pw / (float) cols;
				for (int i = 0; i < cols; i++) {
					double v = (values[(size_t) i] - minDb) / (maxDb - minDb);
					v = std::fmax(0.0, std::fmin(1.0, v));
					float bh = ph * (float) v;
					if (bh < 0.5f) continue;
					nvgBeginPath(vg);
					nvgRect(vg, px + bw * i, py + ph - bh, std::max(1.f, bw - 1.f), bh);
					nvgFillColor(vg, color::alpha(accent, 0.55f + 0.35f * (float) v));
					nvgFill(vg);
				}
			}
			if (c->displayMode != "bars") {
				nvgBeginPath(vg);
				for (int i = 0; i < cols; i++) {
					double v = (values[(size_t) i] - minDb) / (maxDb - minDb);
					v = std::fmax(0.0, std::fmin(1.0, v));
					float xx = px + pw * (float) i / (float) std::max(1, cols - 1);
					float yy = py + ph - ph * (float) v;
					if (i == 0) nvgMoveTo(vg, xx, yy);
					else nvgLineTo(vg, xx, yy);
				}
				nvgStrokeWidth(vg, 1.6f);
				nvgStrokeColor(vg, accent);
				nvgStroke(vg);
			}
			if (c->overlay != "none" && c->overlay != "") {
				std::string ot;
				if (c->overlay == "note")
					ot = s->peakNote.empty() ? "—" : s->peakNote;
				else if (c->overlay == "freq" || c->overlay == "peak")
					ot = std::to_string((int) std::llround(s->peakHz)) + " Hz";
				else if (c->overlay == "dbhznote")
					ot = (s->peakNote.empty() ? "—" : s->peakNote) + "  " + std::to_string((int) std::llround(s->peakHz)) + " Hz  " + formatPanelNumber(s->peakDb) + " dB";
				if (!ot.empty()) {
					float mx = px + pw * 0.5f;
					if (s->peakHz > 0.0 && c->scale == "linear")
						mx = px + pw * (float) std::fmin(1.0, s->peakHz / (sr * 0.5));
					else if (s->peakHz > 0.0 && c->scale != "mel")
						mx = px + pw * (float) (std::log(std::max(20.0, (double) s->peakHz) / fMin) / std::log((double) fMax / fMin));
					nvgBeginPath(vg);
					nvgMoveTo(vg, mx, py);
					nvgLineTo(vg, mx, py + ph);
					nvgStrokeWidth(vg, 0.8f);
					nvgStrokeColor(vg, color::alpha(text, 0.35f));
					nvgStroke(vg);
					panelText(vg, ellipsizeText(vg, ot, 8.f, true, std::max(10.f, w - 14.f)), x + w - 7.f, y + 9.f, 8.f, true, accent, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				}
			}
			break;
		}
		case ComponentKind::Spectrogram: {
			if (!s->hasSpectrogram || s->spectrogramColumns <= 0 || s->spectrogramRows <= 0 || !s->hasSpectrogramData()) {
				panelText(vg, "SPECTROGRAM OFF", x + w * 0.5f, y + h * 0.5f, 8.5f, false, color::alpha(muted, 0.8f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				break;
			}
			int cols = s->spectrogramColumns;
			int rows = s->spectrogramRows;
			int visCols = std::min(cols, 64);
			int visRows = std::min(rows, 36);
			double minDb = -100.0;
			double maxDb = 0.0;
			bool vertical = (c->orientation == "vertical");
			float cellW = pw / (float) visCols;
			float cellH = ph / (float) visRows;
			double rowTilt[64];
			int rowIndex[64];
			int boundedRows = std::min(visRows, 64);
			for (int ri = 0; ri < boundedRows; ri++) {
				int row = (int) ((double) ri * (rows - 1) / std::max(1, visRows - 1));
				rowIndex[ri] = row;
				// Rows are log-spaced 20 Hz .. 20 kHz (top = high frequency)
				double rowT = (double) (rows - 1 - row) / (double) std::max(1, rows - 1);
				double rowFreq = 20.0 * std::pow(1000.0, rowT);
				rowTilt[ri] = c->tilt * std::log2(std::max(20.0, rowFreq) / 1000.0);
			}
			// Batch cells by quantized heat color: one path/fill per bucket
			// (<=32 draw calls instead of up to 2304 individual rect fills).
			static const int kHeatBuckets = 32;
			uint8_t buckets[64 * 36];
			std::memset(buckets, 0, (size_t) (visCols * boundedRows));
			for (int ci = 0; ci < visCols; ci++) {
				int col = (int) s->spectrogramColumnWrite - visCols + ci;
				col %= cols;
				if (col < 0) col += cols;
				if ((uint64_t) col >= s->spectrogramFrames && s->spectrogramFrames < (uint64_t) cols)
					continue;
				for (int ri = 0; ri < boundedRows; ri++) {
					double db = s->spectrogramCell(col, rowIndex[ri]) + rowTilt[ri];
					double t = (db - minDb) / (maxDb - minDb);
					if (t <= 0.02)
						continue;
					if (t > 1.0)
						t = 1.0;
					int bucket = (int) (t * (kHeatBuckets - 1) + 0.5);
					if (bucket < 0)
						bucket = 0;
					if (bucket >= kHeatBuckets)
						bucket = kHeatBuckets - 1;
					buckets[ci * boundedRows + ri] = (uint8_t) (bucket + 1);
				}
			}
			for (int bucket = 0; bucket < kHeatBuckets; bucket++) {
				uint8_t wanted = (uint8_t) (bucket + 1);
				bool any = false;
				for (int ci = 0; ci < visCols && !any; ci++) {
					for (int ri = 0; ri < boundedRows; ri++) {
						if (buckets[ci * boundedRows + ri] == wanted) {
							any = true;
							break;
						}
					}
				}
				if (!any)
					continue;
				nvgBeginPath(vg);
				for (int ci = 0; ci < visCols; ci++) {
					for (int ri = 0; ri < boundedRows; ri++) {
						if (buckets[ci * boundedRows + ri] != wanted)
							continue;
						if (!vertical) {
							float rx = px + ci * cellW;
							float ry = py + (visRows - 1 - ri) * cellH;
							nvgRect(vg, rx, ry, cellW + 0.5f, cellH + 0.5f);
						}
						else {
							float rx = px + ri * cellW;
							float ry = py + ci * cellH;
							nvgRect(vg, rx, ry, cellW + 0.5f, cellH + 0.5f);
						}
					}
				}
				nvgFillColor(vg, audioHeatColor((double) bucket / (double) (kHeatBuckets - 1)));
				nvgFill(vg);
			}
			break;
		}
		case ComponentKind::Loudness: {
			if (!s->hasLoudness) {
				panelText(vg, "LOUDNESS OFF", x + w * 0.5f, y + h * 0.5f, 8.5f, false, color::alpha(muted, 0.8f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				break;
			}
			std::string mainLabel = "I";
			double mainVal = s->integratedLufs;
			if (c->displayMode == "momentary") { mainLabel = "M"; mainVal = s->momentaryLufs; }
			else if (c->displayMode == "short-term") { mainLabel = "S"; mainVal = s->shortTermLufs; }
			else if (c->displayMode == "rms-fast") { mainLabel = "RMS"; mainVal = s->lufsRmsFastDb; }
			else if (c->displayMode == "rms-slow") { mainLabel = "RMS"; mainVal = s->lufsRmsSlowDb; }
			float big = std::max(10.f, std::min(32.f, ph * 0.42f));
			std::string bigText = formatPanelNumber(mainVal) + (c->displayMode == "rms-fast" || c->displayMode == "rms-slow" ? " dB" : " LUFS");
			panelText(vg, bigText, x + w * 0.5f, py + ph * 0.42f, big, true, accent, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			std::string sub = "M " + formatPanelNumber(s->momentaryLufs) + "  S " + formatPanelNumber(s->shortTermLufs) + "  I " + formatPanelNumber(s->integratedLufs);
			panelText(vg, "LUFS " + sub, x + w * 0.5f, py + ph * 0.72f, std::max(7.f, std::min(10.f, big * 0.36f)), false, color::alpha(text, 0.78f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			std::string sub2 = "PEAK " + formatPanelNumber(s->lufsPeakDb) + " dBFS  RMS fast " + formatPanelNumber(s->lufsRmsFastDb) + "  slow " + formatPanelNumber(s->lufsRmsSlowDb);
			panelText(vg, ellipsizeText(vg, sub2, 7.5f, false, std::max(10.f, w - 14.f)), x + w * 0.5f, py + ph * 0.88f, 7.5f, false, color::alpha(muted, 0.9f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			if (s->lufsClipped) {
				nvgBeginPath(vg);
				nvgCircle(vg, x + w - 12.f, y + h - 12.f, 3.f);
				nvgFillColor(vg, nvgRGB(0xff, 0x55, 0x55));
				nvgFill(vg);
			}
			break;
		}
		case ComponentKind::Vu: {
			double db = s->hasLevels ? s->rmsFastDb : s->lufsRmsFastDb;
			db += c->calDb;
			double peakDb = (s->hasLevels ? s->peakDb : s->lufsPeakDb) + c->calDb;
			double minDb = -60.0, maxDb = 3.0;
			double t = (db - minDb) / (maxDb - minDb);
			t = std::fmax(0.0, std::fmin(1.0, t));
			float barH = std::min(14.f, ph * 0.35f);
			float barY = py + ph * 0.42f;
			nvgBeginPath(vg);
			nvgRoundedRect(vg, px, barY, pw, barH, 3.f);
			nvgFillColor(vg, color::alpha(pal.bg, 0.85f));
			nvgFill(vg);
			nvgStrokeWidth(vg, 0.8f);
			nvgStrokeColor(vg, color::alpha(muted, 0.35f));
			nvgStroke(vg);
			if (t > 0.002) {
				nvgBeginPath(vg);
				nvgRoundedRect(vg, px + 1.5f, barY + 1.5f, std::max(1.f, (pw - 3.f) * (float) t), barH - 3.f, 2.f);
				nvgFillColor(vg, t > 0.92 ? nvgRGB(0xff, 0x55, 0x55) : (t > 0.75 ? nvgRGB(0xff, 0xc0, 0x4d) : accent));
				nvgFill(vg);
			}
			// Tick marks -60, -36, -18, -12, -6, 0
			static const double ticks[] = {-60, -36, -18, -12, -6, 0};
			for (double tick : ticks) {
				float tx = px + pw * (float) ((tick - minDb) / (maxDb - minDb));
				nvgBeginPath(vg);
				nvgMoveTo(vg, tx, barY + barH + 2.f);
				nvgLineTo(vg, tx, barY + barH + 6.f);
				nvgStrokeWidth(vg, 0.8f);
				nvgStrokeColor(vg, color::alpha(muted, 0.6f));
				nvgStroke(vg);
			}
			// Peak marker
			if (peakDb > minDb) {
				float tp = (float) std::fmin(1.0, std::fmax(0.0, (peakDb - minDb) / (maxDb - minDb)));
				float tx = px + pw * tp;
				nvgBeginPath(vg);
				nvgMoveTo(vg, tx, barY - 2.f);
				nvgLineTo(vg, tx, barY + barH + 2.f);
				nvgStrokeWidth(vg, 1.6f);
				nvgStrokeColor(vg, s->clipped || peakDb >= 0.0 ? nvgRGB(0xff, 0x55, 0x55) : text);
				nvgStroke(vg);
			}
			panelText(vg, formatPanelNumber(db + 60.0) + " dB", px, py + 2.f, 8.5f, true, accent, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
			if (s->clipped) {
				nvgBeginPath(vg);
				nvgCircle(vg, x + w - 12.f, y + h - 12.f, 3.f);
				nvgFillColor(vg, nvgRGB(0xff, 0x55, 0x55));
				nvgFill(vg);
			}
			break;
		}
		case ComponentKind::Stereometer: {
			if (!s->hasStereo) {
				panelText(vg, "STEREO OFF", x + w * 0.5f, y + h * 0.5f, 8.5f, false, color::alpha(muted, 0.8f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				break;
			}
			if (!s->stereoAvailable) {
				panelText(vg, "STEREO SOURCE REQUIRED", x + w * 0.5f, y + h * 0.5f, 8.5f, false, color::alpha(muted, 0.8f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				break;
			}
			float side = std::min(pw, ph);
			float cx = px + pw * 0.5f;
			float cy = py + ph * 0.46f;
			float rad = side * 0.44f;
			nvgBeginPath(vg);
			nvgCircle(vg, cx, cy, rad);
			nvgStrokeWidth(vg, 1.f);
			nvgStrokeColor(vg, color::alpha(muted, 0.28f));
			nvgStroke(vg);
			nvgBeginPath(vg);
			nvgMoveTo(vg, cx - rad, cy);
			nvgLineTo(vg, cx + rad, cy);
			nvgMoveTo(vg, cx, cy - rad);
			nvgLineTo(vg, cx, cy + rad);
			nvgStroke(vg);
			double scale = rad / 10.0 * 0.70710678;
			int n = s->stereoPointCount;
			int limit = std::min(n, 2048);
			if (limit > 512)
				limit = 512;
			if (limit > 0) {
				nvgBeginPath(vg);
				for (int i = 0; i < limit; i++) {
					double L = s->stereoXAt((size_t) i);
					double R = s->stereoYAt((size_t) i);
					float xx = cx + (float) ((R - L) * scale);
					float yy = cy - (float) ((L + R) * scale);
					nvgCircle(vg, xx, yy, 1.3f);
				}
				nvgFillColor(vg, color::alpha(accent, 0.65f));
				nvgFill(vg);
			}
			// Correlation bar
			float cbarY = y + h - 14.f;
			float cbarX = px;
			float cbarW = pw;
			nvgBeginPath(vg);
			nvgRoundedRect(vg, cbarX, cbarY, cbarW, 4.f, 2.f);
			nvgFillColor(vg, color::alpha(pal.bg, 0.85f));
			nvgFill(vg);
			float ct = (float) ((std::fmax(-1.0, std::fmin(1.0, s->correlation)) + 1.0) * 0.5);
			nvgBeginPath(vg);
			nvgCircle(vg, cbarX + cbarW * ct, cbarY + 2.f, 3.f);
			nvgFillColor(vg, s->correlation < 0.0 ? nvgRGB(0xff, 0x99, 0x55) : accent);
			nvgFill(vg);
			panelText(vg, "CORR " + formatPanelNumber(s->correlation), px, py + 2.f, 8.f, true, color::alpha(text, 0.8f), NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
			break;
		}
		default:
			break;
	}
	nvgRestore(vg);
}


static const double kMaxImagePhysicalPixels = 8.0 * 1024.0 * 1024.0;


static double imageDeviceScale() {
	float pr = (APP && APP->window) ? APP->window->pixelRatio : 1.f;
	if (!std::isfinite(pr) || pr <= 0.f)
		pr = 1.f;
	// Match the exact UI pixel ratio (settings offer 1.5/2/2.5/3) instead of
	// rounding+clamping to 2x, which blurred caches on high-DPI displays and
	// wasted pixels at 1.5x. Snap to 0.25 steps and cap at 3x.
	double scale = std::floor((double) pr * 4.0 + 0.5) / 4.0;
	if (scale < 1.0)
		scale = 1.0;
	if (scale > 3.0)
		scale = 3.0;
	return scale;
}


static void desiredImageSize(const CanvasImage* img, int* outW, int* outH) {
	double vw = std::max(1.0, img->width);
	double vh = std::max(1.0, img->height);
	double area = vw * vh;
	double scale = imageDeviceScale();
	if (area * scale * scale > kMaxImagePhysicalPixels)
		scale = std::sqrt(kMaxImagePhysicalPixels / area);
	if (scale < 1.0)
		scale = 1.0;
	const double maxDim = 8192.0;
	if (vw * scale > maxDim)
		scale = maxDim / vw;
	if (vh * scale > maxDim)
		scale = maxDim / vh;
	int pw = std::max(1, (int) std::floor(vw * scale));
	int ph = std::max(1, (int) std::floor(vh * scale));
	*outW = pw;
	*outH = ph;
}


struct Manager::Impl {
	struct Instance {
		Instance() {
			canvas = std::make_shared<Canvas>();
			componentCanvas = std::make_shared<Canvas>();
			imageCanvas = std::make_shared<Canvas>();
			mouseEvent = std::make_shared<PanelMouseEvent>();
			keyEvent = std::make_shared<PanelKeyEvent>();
			textEvent = std::make_shared<PanelTextEvent>();
		}
		int64_t subpatchId = 0;
		float surfaceWidth = 0.f;
		float surfaceHeight = 0.f;
		std::string source;
		std::string moduleName;
		std::shared_ptr<Panel> panel;
		bool built = false;
		std::string error;
		int errorCount = 0;
		int hoveredId = -1;
		int pressedId = -1;
		int dragId = -1;
		int focusedComponentId = -1;
		bool dragging = false;
		bool ownTransaction = false;
		int dragButton = 0;
		math::Vec lastMouse;
		bool hasLastMouse = false;
		double lastClickTime = -INFINITY;
		int lastClickId = -1;
		std::shared_ptr<Canvas> canvas;
		std::shared_ptr<Canvas> componentCanvas;
		std::shared_ptr<Canvas> imageCanvas;
		std::shared_ptr<PanelMouseEvent> mouseEvent;
		std::shared_ptr<PanelKeyEvent> keyEvent;
		std::shared_ptr<PanelTextEvent> textEvent;

		struct AssetData {
			int width = 0;
			int height = 0;
			std::vector<uint8_t> bytes;
		};
		struct TextureEntry {
			NVGcontext* vg = nullptr;
			uint64_t generation = 0;
			int handle = -1;
		};
		std::map<std::string, AssetData> assets;
		std::map<std::string, TextureEntry> textures;
		// Designer-declared audio source names referenced by this panel instance.
		std::vector<std::string> audioSourceNames;
	};

	doc::Document* doc = NULL;
	Manager* manager = NULL;
	std::map<int64_t, std::unique_ptr<Instance>> instances;
	int64_t focusedPanelId = 0;
	float presentationWidth = 320.f;
	float presentationHeight = 240.f;
	bool interactionActive = false;
	bool interactionHadError = false;
	int callbackDepth = 0;
	int imageRenderDepth = 0;
	std::set<int64_t> pendingReload;
	std::map<int64_t, std::string> pendingViews;
	std::vector<int64_t> panelIds;
	// Designer audio source ownership: shared names persist while any panel
	// instance references them; only panel-created sources are auto-released.
	std::map<std::string, int> panelAudioSourceRefs;
	std::set<std::string> panelCreatedAudioSources;
	uint64_t lastThemeGeneration = 0;
	float targetPresentationWidth = 320.f;
	float targetPresentationHeight = 240.f;
	double presentationSizeChangeTime = 0.0;
	bool hasPresentationSize = false;

	Instance* findInstance(int64_t id) {
		auto it = instances.find(id);
		return it == instances.end() ? NULL : it->second.get();
	}

	void restoreView(int64_t id, const std::string& view) {
		if (view.empty())
			return;
		Instance* inst = findBuilt(id);
		if (inst && inst->panel && inst->panel->hasView(view))
			inst->panel->activeView = view;
	}

	Instance* findBuilt(int64_t id) {
		Instance* inst = findInstance(id);
		if (!inst || !inst->built || !inst->panel)
			return NULL;
		return inst;
	}

	subpatch::Info* findInfo(int64_t id) {
		if (id == 0)
			return doc ? doc->presentationInfo() : NULL;
		subpatch::Manager& sm = subpatch::get();
		auto it = sm.subpatches.find(id);
		return it == sm.subpatches.end() ? NULL : &it->second;
	}

	void recordError(Instance& inst, const std::string& msg) {
		if (msg.empty())
			return;
		if (interactionActive)
			interactionHadError = true;
		inst.errorCount++;
		bool timeout = msg.find("timed out") != std::string::npos;
		if (timeout)
			inst.panel->callbacksDisabled = true;
		if (inst.errorCount >= 3)
			inst.panel->callbacksDisabled = true;
		if (inst.errorCount == 1 || timeout || inst.panel->callbacksDisabled) {
			std::string name = "presentation";
			if (inst.subpatchId != 0) {
				name.clear();
				if (subpatch::Info* info = findInfo(inst.subpatchId))
					name = info->name;
			}
			std::string text = (inst.subpatchId == 0 ? "[presentation] " : ("[panel " + name + "] ")) + msg;
			if (doc)
				doc->pushEventMessage(text + "\n");
			WARN("%s", text.c_str());
		}
	}

	void destroyImages(Instance& inst) {
		if (!inst.panel)
			return;
		for (auto& ip : inst.panel->images) {
			CanvasImage* img = ip.get();
			if (!img)
				continue;
			releaseCanvasImageFramebuffer(img);
			img->owner = nullptr;
		}
	}

	void destroyTextures(Instance& inst) {
		uint64_t currentGen = window::getRenderContextGeneration();
		for (auto& pair : inst.textures) {
			Instance::TextureEntry& te = pair.second;
			// Only delete through a context that still belongs to the current
			// render generation; a stale NanoVG context pointer is invalid.
			if (te.handle >= 0 && te.vg && te.generation != 0 && te.generation == currentGen)
				nvgDeleteImage(te.vg, te.handle);
			te.handle = -1;
			te.vg = nullptr;
			te.generation = 0;
		}
		inst.textures.clear();
	}

	void releasePanelAudioSources(Instance& inst) {
		AudioAnalysis* analysis = doc ? doc->audioAnalysis() : NULL;
		for (const std::string& name : inst.audioSourceNames) {
			auto it = panelAudioSourceRefs.find(name);
			if (it == panelAudioSourceRefs.end())
				continue;
			if (--it->second <= 0) {
				panelAudioSourceRefs.erase(it);
				if (panelCreatedAudioSources.erase(name) > 0 && analysis)
					analysis->releaseSource(name);
			}
		}
		inst.audioSourceNames.clear();
	}

	void destroyInstance(Instance& inst) {
		if (inst.ownTransaction) {
			inst.ownTransaction = false;
			if (APP && APP->history && APP->history->isTransactionActive())
				APP->history->abortTransaction();
		}
		releasePanelAudioSources(inst);
		destroyImages(inst);
		destroyTextures(inst);
		if (doc && doc->scriptRuntime() && !inst.moduleName.empty())
			doc->scriptRuntime()->unloadModule(inst.moduleName);
		if (inst.panel) {
			// Script handles retained through `state` or other live objects may keep
			// this panel alive after reload; sever every runtime link first.
			inst.panel->manager = nullptr;
			inst.panel->callbacksDisabled = true;
			inst.panel->building = false;
		}
		if (inst.canvas) {
			inst.canvas->vg = nullptr;
			inst.canvas->panel = nullptr;
			inst.canvas->manager = nullptr;
			inst.canvas->ownerInstance = nullptr;
			inst.canvas->active = false;
		}
		if (inst.componentCanvas) {
			inst.componentCanvas->vg = nullptr;
			inst.componentCanvas->panel = nullptr;
			inst.componentCanvas->manager = nullptr;
			inst.componentCanvas->ownerInstance = nullptr;
			inst.componentCanvas->active = false;
		}
		if (inst.imageCanvas) {
			inst.imageCanvas->vg = nullptr;
			inst.imageCanvas->panel = nullptr;
			inst.imageCanvas->manager = nullptr;
			inst.imageCanvas->ownerInstance = nullptr;
			inst.imageCanvas->active = false;
			inst.imageCanvas->imageName.clear();
		}
		// Invalidate event handles that scripts may have retained in `state`,
		// then drop the instance's ownership; any retained handle keeps the
		// event object alive safely and all accessors become no-ops.
		if (inst.mouseEvent)
			inst.mouseEvent->valid = false;
		if (inst.keyEvent)
			inst.keyEvent->valid = false;
		if (inst.textEvent)
			inst.textEvent->valid = false;
		inst.mouseEvent.reset();
		inst.keyEvent.reset();
		inst.textEvent.reset();
		if (focusedPanelId == inst.subpatchId)
			focusedPanelId = 0;
	}

	void ensureOwnTransaction(Instance& inst) {
		if (!APP || !APP->history)
			return;
		if (APP->history->isTransactionActive())
			return;
		APP->history->beginTransaction("panel control");
		inst.ownTransaction = true;
	}

	// Binding resolution
	static bool asciiEqualsIgnoreCase(const std::string& hay, const std::string& lowerNeedle) {
		if (hay.size() != lowerNeedle.size())
			return false;
		for (size_t i = 0; i < hay.size(); i++) {
			char c = hay[i];
			if (c >= 'A' && c <= 'Z')
				c = (char) (c - 'A' + 'a');
			if (c != lowerNeedle[i])
				return false;
		}
		return true;
	}

	static bool asciiContainsIgnoreCase(const std::string& hay, const std::string& lowerNeedle) {
		if (lowerNeedle.empty())
			return true;
		if (hay.size() < lowerNeedle.size())
			return false;
		char first = lowerNeedle[0];
		for (size_t start = 0; start + lowerNeedle.size() <= hay.size(); start++) {
			char c0 = hay[start];
			if (c0 >= 'A' && c0 <= 'Z')
				c0 = (char) (c0 - 'A' + 'a');
			if (c0 != first)
				continue;
			bool match = true;
			for (size_t j = 1; j < lowerNeedle.size(); j++) {
				char c = hay[start + j];
				if (c >= 'A' && c <= 'Z')
					c = (char) (c - 'A' + 'a');
				if (c != lowerNeedle[j]) {
					match = false;
					break;
				}
			}
			if (match)
				return true;
		}
		return false;
	}

	static int moduleMatchScore(engine::Module* m, const std::string& queryLower) {
		if (!m || !m->model || queryLower.empty())
			return 0;
		const std::string& name = m->model->name;
		const std::string& slug = m->model->slug;
		const std::string plugin = m->model->plugin ? m->model->plugin->slug : std::string();
		std::string full = m->model->getFullName();
		std::string pluginSlug = plugin + ":" + slug;
		if (asciiEqualsIgnoreCase(full, queryLower) || asciiEqualsIgnoreCase(name, queryLower) ||
		    asciiEqualsIgnoreCase(slug, queryLower) || asciiEqualsIgnoreCase(pluginSlug, queryLower))
			return 2;
		if (asciiEqualsIgnoreCase(plugin, queryLower))
			return 1;
		if (asciiContainsIgnoreCase(full, queryLower) || asciiContainsIgnoreCase(name, queryLower) ||
		    asciiContainsIgnoreCase(slug, queryLower) || asciiContainsIgnoreCase(pluginSlug, queryLower))
			return 1;
		return 0;
	}

	static int findParamIndex(engine::Module* m, const std::string& paramLower) {
		if (!m)
			return -1;
		const std::string& q = paramLower;
		if (q.empty())
			return -1;
		bool numeric = true;
		for (char c : q) {
			if (!std::isdigit((unsigned char) c)) {
				numeric = false;
				break;
			}
		}
		if (numeric) {
			int idx = std::atoi(q.c_str());
			if (idx >= 0 && idx < (int) m->paramQuantities.size())
				return idx;
		}
		for (size_t i = 0; i < m->paramQuantities.size(); i++) {
			engine::ParamQuantity* pq = m->paramQuantities[i];
			if (!pq)
				continue;
			if (asciiEqualsIgnoreCase(pq->name, q) || asciiEqualsIgnoreCase(pq->getLabel(), q))
				return (int) i;
		}
		for (size_t i = 0; i < m->paramQuantities.size(); i++) {
			engine::ParamQuantity* pq = m->paramQuantities[i];
			if (!pq)
				continue;
			if (asciiContainsIgnoreCase(pq->name, q) || asciiContainsIgnoreCase(pq->getLabel(), q))
				return (int) i;
		}
		return -1;
	}

	std::vector<engine::Module*> groupModules(int64_t subpatchId) {
		std::vector<engine::Module*> out;
		if (!APP || !APP->engine || !APP->scene || !APP->scene->rack)
			return out;
		subpatch::Manager& sm = subpatch::get();
		std::vector<int64_t> ids = subpatch::subtreeModules(sm, subpatchId);
		std::sort(ids.begin(), ids.end());
		for (int64_t id : ids) {
			ModuleWidget* mw = APP->scene->rack->getModule(id);
			if (mw && mw->module)
				out.push_back(mw->module);
		}
		return out;
	}

	bool resolveBinding(Panel* p, const Binding& b, engine::Module** modOut, int* paramOut) {
		if (!APP || !APP->engine || !APP->scene || !APP->scene->rack || !p)
			return false;
		subpatch::Manager& sm = subpatch::get();
		int moduleCount = (int) APP->engine->getNumModules();
		if (b.resolvedValid && b.resolvedRevision == sm.revision && b.resolvedModuleCount == moduleCount) {
			engine::Module* cached = APP->engine->getModule_NoLock(b.resolvedModuleId);
			if (cached && cached == (engine::Module*) b.resolvedModulePtr &&
			    b.resolvedParamId >= 0 && b.resolvedParamId < (int) cached->paramQuantities.size() &&
			    cached->paramQuantities[b.resolvedParamId]) {
				*modOut = cached;
				*paramOut = b.resolvedParamId;
				return true;
			}
			b.resolvedValid = false;
		}
		if (b.paramLowerCache.empty() && !b.param.empty())
			b.paramLowerCache = lowerStr(b.param);
		if (b.queryLowerCache.empty() && !b.moduleQuery.empty())
			b.queryLowerCache = lowerStr(b.moduleQuery);
		auto store = [&](engine::Module* m, int pid) -> bool {
			b.resolvedValid = true;
			b.resolvedModuleId = m->id;
			b.resolvedParamId = pid;
			b.resolvedModulePtr = m;
			b.resolvedRevision = sm.revision;
			b.resolvedModuleCount = moduleCount;
			*modOut = m;
			*paramOut = pid;
			return true;
		};
		if (b.moduleId > 0) {
			engine::Module* m = APP->engine->getModule_NoLock(b.moduleId);
			if (!m)
				return false;
			int pid = findParamIndex(m, b.paramLowerCache);
			if (pid < 0)
				return false;
			return store(m, pid);
		}
		const std::string& q = b.queryLowerCache;
		std::vector<engine::Module*> mods = groupModules(p->subpatchId);
		engine::Module* partial = NULL;
		int partialParam = -1;
		for (engine::Module* m : mods) {
			int score = moduleMatchScore(m, q);
			if (!q.empty() && score == 0)
				continue;
			int pid = findParamIndex(m, b.paramLowerCache);
			if (pid < 0)
				continue;
			if (q.empty() || score >= 2)
				return store(m, pid);
			if (!partial) {
				partial = m;
				partialParam = pid;
			}
		}
		if (partial)
			return store(partial, partialParam);
		return false;
	}

	bool readBinding(Panel* p, const Binding& b, double* valueOut) {
		engine::Module* m = NULL;
		int pid = -1;
		if (!resolveBinding(p, b, &m, &pid) || !m || pid < 0 || pid >= (int) m->paramQuantities.size())
			return false;
		engine::ParamQuantity* pq = m->paramQuantities[pid];
		if (!pq)
			return false;
		double scaled = pq->getScaledValue();
		double range = b.max - b.min;
		double v = std::fabs(range) < 1e-9 ? 0.0 : (scaled - b.min) / range;
		*valueOut = clamp01(v);
		return true;
	}

	bool applyBinding(Panel* p, const Binding& b, double value, bool withHistory) {
		engine::Module* m = NULL;
		int pid = -1;
		if (!resolveBinding(p, b, &m, &pid) || !m || pid < 0 || pid >= (int) m->paramQuantities.size())
			return false;
		engine::ParamQuantity* pq = m->paramQuantities[pid];
		if (!pq)
			return false;
		double scaled = clamp01(b.min + (b.max - b.min) * clamp01(value));
		double raw = pq->fromScaled((float) scaled);
		raw = math::clampSafe(raw, pq->getMinValue(), pq->getMaxValue());
		if (pq->snapEnabled)
			raw = std::round(raw);
		raw = math::clampSafe(raw, pq->getMinValue(), pq->getMaxValue());
		float newValue = (float) raw;
		float oldValue = pq->getValue();
		if (std::fabs(newValue - oldValue) < 1e-7f)
			return true;
		if (withHistory && APP && APP->history && APP->engine) {
			history::ParamChange* h = new history::ParamChange;
			h->moduleId = m->id;
			h->paramId = pid;
			h->oldValue = oldValue;
			h->newValue = newValue;
			APP->engine->setParamValue(m, pid, newValue);
			APP->history->push(h);
			return true;
		}
		if (APP && APP->engine)
			APP->engine->setParamValue(m, pid, newValue);
		return true;
	}

	void syncValues(Instance& inst) {
		if (!inst.built || !inst.panel)
			return;
		Panel* p = inst.panel.get();
		subpatch::Info* info = findInfo(p->subpatchId);
		// Bound macros follow their first bound parameter so external changes,
		// undo/redo and rollbacks stay reflected in the panel state.
		for (auto& mp : p->macros) {
			Macro* m = mp.get();
			if (!m || m->bindings.empty())
				continue;
			if (inst.dragging || inst.pressedId >= 0)
				continue;
			double v = 0.0;
			if (readBinding(p, m->bindings.front(), &v) && std::fabs(m->value - v) > 1e-6) {
				m->value = v;
				m->lastValue = v;
				if (info && !inst.dragging)
					info->panelValues[m->name] = v;
				for (auto& cp : p->components) {
					Component* c = cp.get();
					if (c && !c->removed && c->macroName == m->name) {
						c->value = v;
						c->lastValue = v;
						if (info)
							info->panelValues[c->name] = v;
					}
				}
			}
		}
		for (auto& cp : p->components) {
			Component* c = cp.get();
			if (!c || c->removed)
				continue;
			if (!c->macroName.empty()) {
				Macro* m = c->cachedMacro;
				if (!m || m->owner != p || m->name != c->macroName) {
					m = p->findMacro(c->macroName);
					c->cachedMacro = m;
				}
				if (m && c->value != m->value) {
					c->value = m->value;
					c->lastValue = m->value;
				}
				continue;
			}
			if (!c->bindings.empty() && !c->dragging && !c->pressed) {
				double v = 0.0;
				if (readBinding(p, c->bindings.front(), &v) && std::fabs(c->value - v) > 1e-6) {
					c->value = v;
					c->lastValue = v;
					if (info)
						info->panelValues[c->name] = v;
				}
			}
		}
	}

	void buildInstance(subpatch::Info info) {
		int64_t id = info.id;
		bool isPresentation = (id == 0);
		std::unique_ptr<Instance> inst(new Instance());
		inst->subpatchId = id;
		if (isPresentation) {
			inst->surfaceWidth = presentationWidth;
			inst->surfaceHeight = presentationHeight;
		}
		inst->source = info.panelSource;
		std::vector<std::string> designAudioSources;
		if (!info.panelDesign.empty() && info.panelDesign.size() <= 16u * 1024u * 1024u) {
			json_error_t jerr;
			json_t* designJ = json_loadb(info.panelDesign.data(), info.panelDesign.size(), 0, &jerr);
			if (designJ && json_is_object(designJ)) {
				json_t* audioSourcesJ = json_object_get(designJ, "audioSources");
				if (audioSourcesJ && json_is_array(audioSourcesJ)) {
					size_t si;
					json_t* sJ;
					json_array_foreach(audioSourcesJ, si, sJ) {
						if (designAudioSources.size() >= 16)
							break;
						if (!sJ || !json_is_object(sJ))
							continue;
						json_t* nameJ = json_object_get(sJ, "name");
						if (!nameJ || !json_is_string(nameJ))
							continue;
						size_t len = json_string_length(nameJ);
						if (len == 0 || len > 64)
							continue;
						designAudioSources.push_back(std::string(json_string_value(nameJ), len));
					}
				}
				json_t* assetsJ = json_object_get(designJ, "assets");
				if (assetsJ && json_is_array(assetsJ)) {
					static const size_t kRuntimeMaxAssetBytes = 2u * 1024u * 1024u;
					static const size_t kRuntimeMaxTotalAssetBytes = 8u * 1024u * 1024u;
					static const size_t kRuntimeMaxBase64 = ((kRuntimeMaxAssetBytes + 2u) / 3u) * 4u + 4u;
					const size_t maxAssets = 32;
					size_t totalBytes = 0;
					size_t ai;
					json_t* aJ;
					json_array_foreach(assetsJ, ai, aJ) {
						if (ai >= maxAssets || totalBytes >= kRuntimeMaxTotalAssetBytes)
							break;
						if (!aJ || !json_is_object(aJ))
							continue;
						json_t* idJ = json_object_get(aJ, "id");
						json_t* dataJ = json_object_get(aJ, "data");
						if (!idJ || !json_is_string(idJ) || !dataJ || !json_is_string(dataJ))
							continue;
						size_t idLen = json_string_length(idJ);
						const char* idPtr = json_string_value(idJ);
						if (idLen == 0 || idLen > 64 || !idPtr)
							continue;
						bool idValid = true;
						for (size_t i = 0; i < idLen; i++) {
							unsigned char ch = (unsigned char) idPtr[i];
							if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-')) {
								idValid = false;
								break;
							}
						}
						if (!idValid)
							continue;
						size_t dataLen = json_string_length(dataJ);
						if (dataLen == 0 || dataLen > kRuntimeMaxBase64)
							continue;
						double aw = json_number_value(json_object_get(aJ, "width"));
						double ah = json_number_value(json_object_get(aJ, "height"));
						if (!std::isfinite(aw) || !std::isfinite(ah) || aw < 1.0 || ah < 1.0 || aw > 4096.0 || ah > 4096.0)
							continue;
						std::vector<uint8_t> bytes;
						if (!panelassets::base64Decode(std::string(json_string_value(dataJ), dataLen), bytes) || bytes.empty())
							continue;
						if (bytes.size() > kRuntimeMaxAssetBytes || totalBytes + bytes.size() > kRuntimeMaxTotalAssetBytes)
							continue;
						totalBytes += bytes.size();
						std::string id(idPtr, idLen);
						Instance::AssetData ad;
						ad.width = (int) std::lround(aw);
						ad.height = (int) std::lround(ah);
						ad.bytes = std::move(bytes);
						inst->assets[id] = std::move(ad);
					}
				}
			}
			if (designJ)
				json_decref(designJ);
		}
		std::string err;
		if (!doc) {
			inst->error = "No document";
			instances[id] = std::move(inst);
			return;
		}
		std::string ensureErr;
		if (!doc->ensureRuntime(&ensureErr)) {
			inst->error = ensureErr.empty() ? "Script runtime unavailable" : ensureErr;
			instances[id] = std::move(inst);
			return;
		}
		doc::ScriptRuntime* rt = doc->scriptRuntime();
		if (!rt) {
			inst->error = "Script runtime unavailable";
			instances[id] = std::move(inst);
			return;
		}
		AudioAnalysis* analysis = doc->audioAnalysis();
		std::set<std::string> audioSourcesExistedBefore;
		if (analysis) {
			for (const std::string& name : designAudioSources) {
				if (analysis->hasSource(name))
					audioSourcesExistedBefore.insert(name);
			}
		}
		uint64_t h = panelHashSource(inst->source) ^ ((uint64_t) id * 0x9e3779b97f4a7c15ull);
		inst->moduleName = "panel_" + std::to_string(id) + "_" + string::f("%llx", (unsigned long long) (h & 0x7fffffffffffffffULL));
		std::string filename = info.panelName.empty() ? (isPresentation ? "presentation.as" : ("panel_" + std::to_string(id) + ".as")) : info.panelName;
		std::shared_ptr<Panel> panel = std::make_shared<Panel>();
		panel->subpatchId = id;
		panel->presentation = isPresentation;
		if (isPresentation) {
			panel->presentationWidth = std::max(1.0, (double) presentationWidth);
			panel->presentationHeight = std::max(1.0, (double) presentationHeight);
		}
		panel->manager = manager;
		panel->building = true;
		bool ok = rt->compilePanel(inst->source, filename, inst->moduleName, &err);
		if (ok) {
			bool ownTx = false;
			if (APP && APP->history && !APP->history->isTransactionActive()) {
				APP->history->beginTransaction("panel build");
				ownTx = true;
			}
			ok = rt->callPanelBuild(doc, inst->moduleName, panel.get(), &err, 500);
			if (ownTx) {
				if (ok)
					APP->history->commitTransaction();
				else
					APP->history->abortTransaction();
			}
		}
		panel->building = false;
		if (ok && !isPresentation && (panel->hp < kMinHp || panel->hp > kMaxHp)) {
			err = "Panel must specify its HP width with p.hp = N (1..128)";
			ok = false;
		}
		if (!ok) {
			rt->unloadModule(inst->moduleName);
			inst->moduleName.clear();
			inst->error = err.empty() ? "Panel build failed" : err;
			inst->built = false;
			// Do not leak designer-declared audio sources created by a failed build.
			if (analysis) {
				for (const std::string& name : designAudioSources) {
					if (!audioSourcesExistedBefore.count(name) && !panelAudioSourceRefs.count(name) &&
					    !panelCreatedAudioSources.count(name) && analysis->hasSource(name))
						analysis->releaseSource(name);
				}
			}
			std::string text = (isPresentation ? std::string("[presentation] ") : ("[panel " + info.name + "] ")) + inst->error;
			doc->pushEventMessage(text + "\n");
			WARN("%s", text.c_str());
			instances[id] = std::move(inst);
			return;
		}
		// Track designer-declared audio sources so retarget/rename/removal and
		// panel rebuilds release stale sources instead of leaking slots.
		if (!designAudioSources.empty()) {
			inst->audioSourceNames = designAudioSources;
			if (analysis) {
				for (const std::string& name : designAudioSources) {
					if (!audioSourcesExistedBefore.count(name) && analysis->hasSource(name))
						panelCreatedAudioSources.insert(name);
					panelAudioSourceRefs[name]++;
				}
			}
		}
		// Restore persisted macro/component values
		std::vector<Macro*> savedMacros;
		for (auto& mp : panel->macros) {
			Macro* m = mp.get();
			if (!m)
				continue;
			auto vit = info.panelValues.find(m->name);
			if (vit != info.panelValues.end()) {
				m->value = clamp01(vit->second);
				savedMacros.push_back(m);
			}
			else if (!m->bindings.empty()) {
				// Initialize an unsaved macro from the first bound parameter.
				double v = 0.0;
				if (readBinding(panel.get(), m->bindings.front(), &v))
					m->value = v;
			}
		}
		for (auto& cp : panel->components) {
			Component* c = cp.get();
			if (!c)
				continue;
			auto vit = info.panelValues.find(c->name);
			if (vit != info.panelValues.end())
				c->value = clamp01(vit->second);
		}
		inst->built = true;
		inst->panel = std::move(panel);
		// Apply restored macros to their bound parameters without pushing history.
		for (Macro* m : savedMacros) {
			for (const Binding& b : m->bindings)
				applyBinding(inst->panel.get(), b, m->value, false);
		}
		// Keep persisted component values in sync for macro-bound components.
		for (auto& cp : inst->panel->components) {
			Component* c = cp.get();
			if (c && !c->removed && !c->macroName.empty()) {
				Macro* m = inst->panel->findMacro(c->macroName);
				c->cachedMacro = m;
				if (m)
					c->value = m->value;
			}
		}
		for (auto& mp : inst->panel->macros) {
			if (mp)
				mp->lastValue = mp->value;
		}
		for (auto& cp : inst->panel->components) {
			if (cp)
				cp->lastValue = cp->value;
		}
		if (!isPresentation) {
			if (subpatch::Info* liveInfo = findInfo(id)) {
				if (liveInfo->panelHp != inst->panel->hp) {
					liveInfo->panelHp = inst->panel->hp;
					subpatch::touch(subpatch::get());
				}
			}
		}
		instances[id] = std::move(inst);
	}

	bool componentContains(const Component* c, math::Vec local) const {
		if (!c)
			return false;
		float px = (float) local.x - c->x;
		float py = (float) local.y - c->y;
		if (px < 0.f || py < 0.f || px > c->w || py > c->h)
			return false;
		if (c->kind == ComponentKind::Knob && c->radius > 0.f) {
			float dx = px - c->radius;
			float dy = py - c->radius;
			return dx * dx + dy * dy <= (c->radius + 2.f) * (c->radius + 2.f);
		}
		return true;
	}

	Component* componentAt(Instance& inst, math::Vec local) {
		if (!inst.panel)
			return NULL;
		for (auto it = inst.panel->components.rbegin(); it != inst.panel->components.rend(); ++it) {
			Component* c = it->get();
			if (!c || c->removed || !c->visible || !componentInView(inst.panel.get(), c) || componentIsStaticImage(c))
				continue;
			if (componentContains(c, local))
				return c;
		}
		return NULL;
	}

	PanelMouseEvent makeMouseEvent(math::Vec local, int button, int action, int mods) {
		PanelMouseEvent ev;
		ev.panelX = local.x;
		ev.panelY = local.y;
		ev.x = local.x;
		ev.y = local.y;
		ev.button = button;
		ev.action = action;
		ev.mods = mods;
		ev.press = (action == GLFW_PRESS);
		ev.release = (action == GLFW_RELEASE);
		return ev;
	}

	bool callComponentMouse(Instance& inst, Component* comp, const std::string& cb, PanelMouseEvent& ev, bool optional) {
		if (!inst.panel || inst.panel->callbacksDisabled || cb.empty() || !doc)
			return false;
		doc::ScriptRuntime* rt = doc->scriptRuntime();
		if (!rt)
			return false;
		bool found = false;
		bool consumed = false;
		std::string err;
		callbackDepth++;
		bool ok = rt->callPanelMouse(doc, inst.moduleName, inst.panel.get(), comp, cb, &ev, &found, &consumed, &err, 30);
		callbackDepth--;
		if (!err.empty()) {
			recordError(inst, err);
			return false;
		}
		if (!found) {
			if (!optional)
				recordError(inst, "Mouse callback not found: " + cb);
			return false;
		}
		return ok && found && (consumed || ev.consumed);
	}

	bool callPanelMouse(Instance& inst, const std::string& cb, PanelMouseEvent& ev, bool optional) {
		return callComponentMouse(inst, NULL, cb, ev, optional);
	}

	bool callComponentKey(Instance& inst, Component* comp, const std::string& cb, PanelKeyEvent& ev, bool optional) {
		if (!inst.panel || inst.panel->callbacksDisabled || cb.empty() || !doc)
			return false;
		doc::ScriptRuntime* rt = doc->scriptRuntime();
		if (!rt)
			return false;
		bool found = false;
		bool consumed = false;
		std::string err;
		callbackDepth++;
		bool ok = rt->callPanelKey(doc, inst.moduleName, inst.panel.get(), comp, cb, &ev, &found, &consumed, &err, 30);
		callbackDepth--;
		if (!err.empty()) {
			recordError(inst, err);
			return false;
		}
		if (!found) {
			if (!optional)
				recordError(inst, "Key callback not found: " + cb);
			return false;
		}
		return ok && found && (consumed || ev.consumed);
	}

	bool callComponentText(Instance& inst, Component* comp, const std::string& cb, PanelTextEvent& ev, bool optional) {
		if (!inst.panel || inst.panel->callbacksDisabled || cb.empty() || !doc)
			return false;
		doc::ScriptRuntime* rt = doc->scriptRuntime();
		if (!rt)
			return false;
		bool found = false;
		bool consumed = false;
		std::string err;
		callbackDepth++;
		bool ok = rt->callPanelText(doc, inst.moduleName, inst.panel.get(), comp, cb, &ev, &found, &consumed, &err, 30);
		callbackDepth--;
		if (!err.empty()) {
			recordError(inst, err);
			return false;
		}
		if (!found) {
			if (!optional)
				recordError(inst, "Text callback not found: " + cb);
			return false;
		}
		return ok && found && (consumed || ev.consumed);
	}

	bool callChange(Instance& inst, Component* comp, const std::string& cb, double value, bool optional) {
		if (!inst.panel || inst.panel->callbacksDisabled || cb.empty() || !doc)
			return false;
		doc::ScriptRuntime* rt = doc->scriptRuntime();
		if (!rt)
			return false;
		bool found = false;
		std::string err;
		callbackDepth++;
		bool ok = rt->callPanelChange(doc, inst.moduleName, inst.panel.get(), comp, cb, value, &found, &err, 30);
		callbackDepth--;
		if (!err.empty()) {
			recordError(inst, err);
			return false;
		}
		if (!found && !optional) {
			recordError(inst, "Change callback not found: " + cb);
			return false;
		}
		return ok && found;
	}

	bool switchView(Instance& inst, const std::string& view) {
		Panel* p = inst.panel.get();
		if (!p || !p->hasView(view))
			return false;
		p->activeView = view;
		inst.hoveredId = -1;
		inst.focusedComponentId = -1;
		inst.pressedId = -1;
		inst.dragId = -1;
		inst.dragging = false;
		inst.hasLastMouse = false;
		for (auto& cp : p->components) {
			Component* c = cp.get();
			if (c) {
				c->hovered = false;
				c->pressed = false;
				c->dragging = false;
			}
		}
		return true;
	}

	void fireClick(Instance& inst, Component* comp) {
		if (!comp)
			return;
		if (!comp->onClick.empty()) {
			if (!callChange(inst, comp, comp->onClick, comp->value, false))
				return;
		}
		if (interactionHadError)
			return;
		if (!comp->viewTarget.empty())
			switchView(inst, comp->viewTarget);
	}

	bool drawComponentCallback(Instance& inst, Component* comp, Canvas& canvas) {
		if (!inst.panel || inst.panel->callbacksDisabled || comp->onDraw.empty() || !doc)
			return false;
		doc::ScriptRuntime* rt = doc->scriptRuntime();
		if (!rt)
			return false;
		bool found = false;
		std::string err;
		callbackDepth++;
		bool ok = rt->callPanelDraw(doc, inst.moduleName, inst.panel.get(), &canvas, comp->onDraw, comp, &found, &err, 12);
		callbackDepth--;
		if (!err.empty()) {
			recordError(inst, err);
			return false;
		}
		if (!found) {
			recordError(inst, "Draw callback not found: " + comp->onDraw);
			return false;
		}
		return ok;
	}

	int getAssetTexture(Instance& inst, const std::string& assetId, NVGcontext* vg) {
		auto ait = inst.assets.find(assetId);
		if (ait == inst.assets.end() || !vg)
			return -1;
		Instance::TextureEntry& te = inst.textures[assetId];
		uint64_t gen = window::getRenderContextGeneration();
		if (te.vg != vg || te.generation != gen) {
			if (te.handle >= 0 && te.vg && te.generation != 0 && te.generation == gen)
				nvgDeleteImage(te.vg, te.handle);
			te.vg = vg;
			te.generation = gen;
			te.handle = -1;
		}
		if (te.handle < 0) {
			Instance::AssetData& ad = ait->second;
			te.handle = nvgCreateImageMem(vg, 0, ad.bytes.data(), (int) ad.bytes.size());
			if (te.handle <= 0)
				te.handle = -1;
		}
		return te.handle;
	}

	void drawImageComponent(Instance& inst, Component* c, NVGcontext* vg, const theme::Palette& pal) {
		auto ait = inst.assets.find(c->assetId);
		if (ait == inst.assets.end())
			return;
		Instance::AssetData& ad = ait->second;
		int handle = getAssetTexture(inst, c->assetId, vg);
		if (handle < 0) {
			nvgBeginPath(vg);
			nvgRoundedRect(vg, (float) c->x, (float) c->y, (float) c->w, (float) c->h, 3.f);
			nvgStrokeWidth(vg, 1.f);
			nvgStrokeColor(vg, nvgRGBAf(1.f, 0.f, 0.f, 0.5f));
			nvgStroke(vg);
			return;
		}
		double sx = 0.0, sy = 0.0, sw = (double) ad.width, sh = (double) ad.height;
		if (c->kind == ComponentKind::Filmstrip) {
			double fw = (double) ad.width / std::max(1, c->columns);
			double fh = (double) ad.height / std::max(1, c->rows);
			int frames = std::max(1, c->frames);
			int idx = std::min(frames - 1, (int) std::floor(clamp01(c->value) * (double) frames));
			if (c->invert)
				idx = frames - 1 - idx;
			idx = std::max(0, std::min(frames - 1, idx));
			int col = idx % std::max(1, c->columns);
			int row = idx / std::max(1, c->columns);
			if (row >= std::max(1, c->rows)) {
				row = std::max(1, c->rows) - 1;
				col = 0;
			}
			sx = col * fw;
			sy = row * fh;
			sw = fw;
			sh = fh;
		}
		if (sw <= 0.0 || sh <= 0.0)
			return;
		double x = c->x, y = c->y, w = c->w, h = c->h;
		std::string fit = c->fit.empty() ? "stretch" : c->fit;
		double scale = 1.0;
		double dx = x, dy = y, dw = w, dh = h;
		if (fit == "contain") {
			scale = std::min(w / sw, h / sh);
			dw = sw * scale;
			dh = sh * scale;
			dx = x + (w - dw) * 0.5;
			dy = y + (h - dh) * 0.5;
		}
		else if (fit == "cover") {
			scale = std::max(w / sw, h / sh);
			dw = sw * scale;
			dh = sh * scale;
			dx = x + (w - dw) * 0.5;
			dy = y + (h - dh) * 0.5;
		}
		else {
			scale = std::min(w / sw, h / sh);
			dw = w;
			dh = h;
		}
		float alpha = (float) std::max(0.0, std::min(1.0, c->opacity));
		nvgSave(vg);
		nvgIntersectScissor(vg, (float) c->x, (float) c->y, (float) c->w, (float) c->h);
		nvgTranslate(vg, (float) (dx - sx * scale), (float) (dy - sy * scale));
		nvgScale(vg, (float) scale, (float) scale);
		NVGpaint paint = nvgImagePattern(vg, 0.f, 0.f, (float) ad.width, (float) ad.height, 0.f, handle, alpha);
		nvgBeginPath(vg);
		nvgRect(vg, (float) sx, (float) sy, (float) sw, (float) sh);
		nvgFillPaint(vg, paint);
		nvgFill(vg);
		nvgRestore(vg);
	}

	void drawBuiltinComponent(Canvas& canvas, Panel* p, Component* c, const theme::Palette& pal) {
		NVGcontext* vg = canvas.vg;
		if (!vg)
			return;
		NVGcolor accent = c->color.empty() ? pal.accent : parseColor(c->color, pal.accent);
		NVGcolor bg = c->background.empty() ? pal.controlBg : parseColor(c->background, pal.controlBg);
		NVGcolor text = pal.text;
		NVGcolor muted = pal.muted;
		float x = c->x, y = c->y, w = c->w, h = c->h;
		switch (c->kind) {
			case ComponentKind::Knob: {
				float r = c->radius > 0.f ? c->radius : std::min(w, h) * 0.5f;
				float cx = x + w * 0.5f;
				float cy = y + h * 0.5f;
				float start = 2.35619449f;
				float span = 4.71238898f;
				nvgBeginPath(vg);
				nvgCircle(vg, cx, cy + 1.f, r + 1.5f);
				nvgFillColor(vg, nvgRGBAf(0.f, 0.f, 0.f, 0.20f));
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgCircle(vg, cx, cy, r * 0.72f);
				nvgFillColor(vg, c->dragging ? pal.controlHover : (c->hovered ? pal.controlHover : bg));
				nvgFill(vg);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, (c->hovered || c->dragging) ? accent : pal.borderStrong);
				nvgStroke(vg);
				nvgLineCap(vg, NVG_ROUND);
				nvgBeginPath(vg);
				nvgArc(vg, cx, cy, r * 0.86f, start, start + span, NVG_CW);
				nvgStrokeWidth(vg, 2.f);
				nvgStrokeColor(vg, pal.border);
				nvgStroke(vg);
				if (c->value > 0.001) {
					nvgBeginPath(vg);
					nvgArc(vg, cx, cy, r * 0.86f, start, start + span * (float) c->value, NVG_CW);
					nvgStrokeWidth(vg, 2.2f);
					nvgStrokeColor(vg, accent);
					nvgStroke(vg);
				}
				float ang = start + span * (float) c->value;
				nvgBeginPath(vg);
				nvgMoveTo(vg, cx + std::cos(ang) * r * 0.24f, cy + std::sin(ang) * r * 0.24f);
				nvgLineTo(vg, cx + std::cos(ang) * r * 0.60f, cy + std::sin(ang) * r * 0.60f);
				nvgStrokeWidth(vg, 2.f);
				nvgStrokeColor(vg, c->hovered || c->dragging ? text : accent);
				nvgStroke(vg);
				if (!c->label.empty()) {
					std::string label = ellipsizeText(vg, c->label, c->fontSize, false, std::max(w + 24.f, 30.f));
					panelText(vg, label, cx, y + h + 8.f, c->fontSize, false, muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				}
				break;
			}
			case ComponentKind::Slider: {
				float trackR = std::min(w, h) * 0.25f;
				nvgBeginPath(vg);
				nvgRoundedRect(vg, x, y, w, h, trackR);
				nvgFillColor(vg, pal.bg);
				nvgFill(vg);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, pal.border);
				nvgStroke(vg);
				if (c->horizontal) {
					float fw = std::max(0.f, (w - 4.f) * (float) c->value);
					if (fw > 0.5f) {
						nvgBeginPath(vg);
						nvgRoundedRect(vg, x + 2.f, y + 2.f, fw, std::max(0.f, h - 4.f), std::max(0.f, trackR - 1.f));
						nvgFillColor(vg, accent);
						nvgFill(vg);
					}
					float tx = x + 3.f + std::max(0.f, w - 6.f) * (float) c->value;
					nvgBeginPath(vg);
					nvgCircle(vg, tx, y + h * 0.5f, std::max(2.f, h * 0.32f));
					nvgFillColor(vg, c->hovered || c->dragging ? text : pal.panel);
					nvgFill(vg);
					nvgStrokeWidth(vg, 1.f);
					nvgStrokeColor(vg, accent);
					nvgStroke(vg);
				}
				else {
					float fh = std::max(0.f, (h - 4.f) * (float) c->value);
					if (fh > 0.5f) {
						nvgBeginPath(vg);
						nvgRoundedRect(vg, x + 2.f, y + h - 2.f - fh, std::max(0.f, w - 4.f), fh, std::max(0.f, trackR - 1.f));
						nvgFillColor(vg, accent);
						nvgFill(vg);
					}
					float ty = y + h - 3.f - std::max(0.f, h - 6.f) * (float) c->value;
					nvgBeginPath(vg);
					nvgCircle(vg, x + w * 0.5f, ty, std::max(2.f, w * 0.32f));
					nvgFillColor(vg, c->hovered || c->dragging ? text : pal.panel);
					nvgFill(vg);
					nvgStrokeWidth(vg, 1.f);
					nvgStrokeColor(vg, accent);
					nvgStroke(vg);
				}
				if (!c->label.empty()) {
					std::string label = ellipsizeText(vg, c->label, c->fontSize, false, std::max(w + 20.f, 30.f));
					panelText(vg, label, x + w * 0.5f, y + h + 8.f, c->fontSize, false, muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				}
				break;
			}
			case ComponentKind::Button:
			case ComponentKind::Toggle: {
				bool on = c->value > 0.5;
				bool active = c->kind == ComponentKind::Button ? (c->pressed || on) : on;
				NVGcolor fill = active ? color::alpha(accent, 0.85f) : (c->hovered ? pal.controlHover : bg);
				NVGcolor border = active ? accent : (c->hovered ? pal.borderStrong : pal.border);
				float r = std::min(4.f, std::min(w, h) * 0.25f);
				nvgBeginPath(vg);
				nvgRoundedRect(vg, x, y, w, h, r);
				nvgFillColor(vg, fill);
				nvgFill(vg);
				nvgStrokeWidth(vg, c->hovered || active ? 1.3f : 1.f);
				nvgStrokeColor(vg, border);
				nvgStroke(vg);
				if (!c->label.empty()) {
					std::string label = ellipsizeText(vg, c->label, c->fontSize, true, std::max(4.f, w - 6.f));
					NVGcolor tc = active ? pal.accentText : text;
					panelText(vg, label, x + w * 0.5f, y + h * 0.5f + 0.5f, c->fontSize, true, tc, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				}
				break;
			}
			case ComponentKind::Label: {
				NVGcolor col = c->color.empty() ? text : parseColor(c->color, text);
				panelText(vg, c->label, x, y, c->fontSize, false, col, NVG_ALIGN_LEFT | NVG_ALIGN_TOP);
				break;
			}
			case ComponentKind::Led: {
				float r = c->radius > 0.f ? c->radius : std::min(w, h) * 0.5f;
				float cx = x + w * 0.5f;
				float cy = y + h * 0.5f;
				nvgBeginPath(vg);
				nvgCircle(vg, cx, cy, r);
				nvgFillColor(vg, pal.bg);
				nvgFill(vg);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, pal.border);
				nvgStroke(vg);
				if (c->value > 0.005) {
					nvgBeginPath(vg);
					nvgCircle(vg, cx, cy, r * 0.72f);
					nvgFillColor(vg, color::alpha(accent, (float) clamp01(c->value)));
					nvgFill(vg);
					nvgBeginPath(vg);
					nvgCircle(vg, cx, cy, r + 2.f);
					nvgStrokeWidth(vg, 1.5f);
					nvgStrokeColor(vg, color::alpha(accent, 0.35f * (float) c->value));
					nvgStroke(vg);
				}
				if (!c->label.empty()) {
					std::string label = ellipsizeText(vg, c->label, c->fontSize, false, 60.f);
					panelText(vg, label, cx, y + h + 7.f, c->fontSize, false, muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				}
				break;
			}
			case ComponentKind::Meter: {
				float r = std::min(3.f, std::min(w, h) * 0.2f);
				nvgBeginPath(vg);
				nvgRoundedRect(vg, x, y, w, h, r);
				nvgFillColor(vg, pal.bg);
				nvgFill(vg);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, pal.border);
				nvgStroke(vg);
				float fh = std::max(0.f, (h - 4.f) * (float) clamp01(c->value));
				if (fh > 0.5f) {
					nvgBeginPath(vg);
					nvgRoundedRect(vg, x + 2.f, y + h - 2.f - fh, std::max(0.f, w - 4.f), fh, std::max(0.f, r - 1.f));
					nvgFillColor(vg, accent);
					nvgFill(vg);
				}
				if (!c->label.empty()) {
					std::string label = ellipsizeText(vg, c->label, c->fontSize, false, std::max(w + 20.f, 30.f));
					panelText(vg, label, x + w * 0.5f, y + h + 7.f, c->fontSize, false, muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				}
				break;
			}
			case ComponentKind::Display: {
				float r = std::min(4.f, std::min(w, h) * 0.25f);
				nvgBeginPath(vg);
				nvgRoundedRect(vg, x, y, w, h, r);
				nvgFillColor(vg, color::lerp(pal.bg, pal.text, 0.04f));
				nvgFill(vg);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, pal.border);
				nvgStroke(vg);
				std::string valueText;
				if (!c->bindings.empty()) {
					engine::Module* m = NULL;
					int pid = -1;
					if (resolveBinding(p, c->bindings.front(), &m, &pid) && m && pid >= 0 && pid < (int) m->paramQuantities.size() && m->paramQuantities[pid]) {
						engine::ParamQuantity* pq = m->paramQuantities[pid];
						valueText = pq->getDisplayValueString() + pq->getUnit();
					}
				}
				if (valueText.empty())
					valueText = formatPanelNumber(c->value);
				if (!c->label.empty()) {
					panelText(vg, c->label, x + 5.f, y + 7.f, std::max(6.5f, c->fontSize - 2.f), false, muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
					valueText = ellipsizeText(vg, valueText, c->fontSize + 1.f, true, std::max(4.f, w - 10.f));
					panelText(vg, valueText, x + w - 5.f, y + h * 0.58f, c->fontSize + 1.f, true, accent, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				}
				else {
					valueText = ellipsizeText(vg, valueText, c->fontSize + 1.f, true, std::max(4.f, w - 10.f));
					panelText(vg, valueText, x + w * 0.5f, y + h * 0.5f + 0.5f, c->fontSize + 1.f, true, accent, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				}
				break;
			}
			case ComponentKind::Image:
			case ComponentKind::Filmstrip:
				break;
			case ComponentKind::Custom: {
				nvgBeginPath(vg);
				nvgRoundedRect(vg, x, y, w, h, 3.f);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, color::alpha(muted, 0.45f));
				nvgStroke(vg);
				if (!c->name.empty())
					panelText(vg, c->name, x + w * 0.5f, y + h * 0.5f, 8.f, false, color::alpha(muted, 0.7f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				break;
			}
			default:
				break;
		}
	}

	bool drawCanvasImage(Instance& inst, Canvas* target, CanvasImage* img, double x, double y,
	                     double w, double h, double alpha, const char* fit,
	                     double sx = 0.0, double sy = 0.0, double sw = 0.0, double sh = 0.0) {
		Panel* p = inst.panel.get();
		if (!p || !inst.built || !target || !target->valid() || !img)
			return false;
		if (img->owner != p || img->rendering)
			return false;
		if (!APP || !APP->window || !APP->window->vg || !APP->window->fbVg)
			return false;
		NVGcontext* hostVg = APP->window->vg;
		NVGcontext* fbVg = APP->window->fbVg;
		if (target->vg != hostVg && target->vg != fbVg)
			return false;
		uint64_t generation = window::getRenderContextGeneration();
		if (generation == 0)
			return false;
		int pw = 1;
		int ph = 1;
		double currentScale = imageDeviceScale();
		if (img->cachedDesiredW > 0 && img->cachedDesiredH > 0 &&
		    img->cachedDesiredScale == (float) currentScale &&
		    img->cachedDesiredLogicalW == img->width && img->cachedDesiredLogicalH == img->height) {
			pw = img->cachedDesiredW;
			ph = img->cachedDesiredH;
		}
		else {
			desiredImageSize(img, &pw, &ph);
			img->cachedDesiredW = pw;
			img->cachedDesiredH = ph;
			img->cachedDesiredScale = (float) currentScale;
			img->cachedDesiredLogicalW = img->width;
			img->cachedDesiredLogicalH = img->height;
		}
		if (img->fb && (img->fbCtx != hostVg || img->fbGeneration != generation || img->fbWidth != pw || img->fbHeight != ph)) {
			releaseCanvasImageFramebuffer(img);
			img->dirty = true;
			img->failed = false;
		}
		bool needsRender = img->dirty || !img->valid || !img->fb;
		if (needsRender) {
			if (img->failed && !img->dirty)
				return false;
			bool canRender = !p->callbacksDisabled || img->onDraw.empty();
			if (canRender) {
				// Never begin an offscreen fbVg frame while the target itself is fbVg:
				// that would reset/flush the enclosing NanoVG frame. In that case only
				// already-cached textures may be blitted (cached layer sampling).
				if (imageRenderDepth > 0 || target->vg == fbVg) {
					target->nestedRenderSkipped = true;
					return false;
				}
				if (!img->fb) {
					img->fb = nvgluCreateFramebuffer(hostVg, pw, ph, 0);
					if (!img->fb) {
						img->valid = false;
						img->failed = true;
						img->dirty = false;
						WARN("CanvasImage \"%s\": could not create %dx%d framebuffer", img->name.c_str(), pw, ph);
						return false;
					}
					img->fbCtx = hostVg;
					img->fbGeneration = generation;
					img->fbWidth = pw;
					img->fbHeight = ph;
					img->valid = false;
					img->dirty = true;
				}
				bool okRender = true;
				double renderStart = system::getTime();
				img->dirty = false;
				img->failed = false;
				imageRenderDepth++;
				img->rendering = true;
				GLint prevFbo = 0;
				GLint prevViewport[4] = {0, 0, 0, 0};
				GLfloat prevClearColor[4] = {0.f, 0.f, 0.f, 0.f};
				glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
				glGetIntegerv(GL_VIEWPORT, prevViewport);
				glGetFloatv(GL_COLOR_CLEAR_VALUE, prevClearColor);
				nvgluBindFramebuffer(img->fb);
				float pxScale = (float) img->fbWidth / (float) std::max(1.0, img->width);
				nvgBeginFrame(fbVg, (float) img->width, (float) img->height, pxScale);
				Canvas& lc = *inst.imageCanvas;
				lc.vg = fbVg;
				lc.panel = p;
				lc.manager = manager;
				lc.ownerInstance = &inst;
				lc.imageName = img->name;
				lc.width = (float) img->width;
				lc.height = (float) img->height;
				lc.resetPaint();
				lc.active = true;
				if (!img->onDraw.empty()) {
					if (!doc || !doc->scriptRuntime()) {
						okRender = false;
						recordError(inst, "Script runtime unavailable for image draw callback: " + img->onDraw);
					}
					else {
						bool found = false;
						std::string err;
						callbackDepth++;
						bool ok = doc->scriptRuntime()->callPanelDraw(doc, inst.moduleName, p, &lc, img->onDraw, NULL, &found, &err, 12);
						callbackDepth--;
						if (!err.empty()) {
							recordError(inst, err);
							okRender = false;
						}
						else if (!found) {
							recordError(inst, "Image draw callback not found: " + img->onDraw);
							okRender = false;
						}
						else if (!ok) {
							recordError(inst, "Image draw callback failed: " + img->onDraw);
							okRender = false;
						}
					}
				}
				lc.active = false;
				while (lc.saveDepth > 0) {
					nvgRestore(fbVg);
					lc.saveDepth--;
				}
				if (lc.nestedRenderSkipped)
					okRender = false;
				glViewport(0, 0, img->fbWidth, img->fbHeight);
				glClearColor(0.f, 0.f, 0.f, 0.f);
				glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
				nvgEndFrame(fbVg);
				nvgReset(fbVg);
				nvgluBindFramebuffer(NULL);
				glBindFramebuffer(GL_FRAMEBUFFER, (GLuint) prevFbo);
				if (prevViewport[2] > 0 && prevViewport[3] > 0)
					glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
				glClearColor(prevClearColor[0], prevClearColor[1], prevClearColor[2], prevClearColor[3]);
				img->lastRenderMs = (system::getTime() - renderStart) * 1000.0;
				bool nestedSkipped = lc.nestedRenderSkipped;
				lc.vg = nullptr;
				lc.panel = nullptr;
				lc.manager = nullptr;
				lc.ownerInstance = nullptr;
				lc.imageName.clear();
				lc.resetPaint();
				if (okRender) {
					img->valid = true;
					img->failed = false;
					img->renderCount++;
				}
				else {
					img->valid = false;
					img->failed = true;
					img->dirty = false;
				}
				if (nestedSkipped && img->onDraw.size())
					recordError(inst, "CanvasImage draw callback attempted a nested dirty render: " + img->name);
				img->rendering = false;
				imageRenderDepth--;
				if (!okRender)
					return false;
			}
		}
		if (!img->fb || !img->valid)
			return false;
		NVGcontext* vg = target->vg;
		double iw = img->width;
		double ih = img->height;
		if (!vg || iw <= 0.0 || ih <= 0.0 || w <= 0.0 || h <= 0.0)
			return false;
		bool coversTarget = (x <= 0.0 && y <= 0.0 && x + w >= (double) target->width && y + h >= (double) target->height);
		if (sw > 0.0 && sh > 0.0) {
			double scaleX = w / sw;
			double scaleY = h / sh;
			double ox = x - sx * scaleX;
			double oy = y - sy * scaleY;
			double pw2 = iw * scaleX;
			double ph2 = ih * scaleY;
			if (!coversTarget) {
				nvgSave(vg);
				nvgIntersectScissor(vg, (float) x, (float) y, (float) w, (float) h);
			}
			nvgBeginPath(vg);
			nvgRect(vg, (float) x, (float) y, (float) w, (float) h);
			NVGpaint paint = nvgImagePattern(vg, (float) ox, (float) oy, (float) pw2, (float) ph2, 0.f,
			                                 img->fb->image, (float) alpha);
			nvgFillPaint(vg, paint);
			nvgFill(vg);
			if (!coversTarget)
				nvgRestore(vg);
			img->blitCount++;
			return true;
		}
		double dx = x;
		double dy = y;
		double dw = w;
		double dh = h;
		if (fit && std::strcmp(fit, "contain") == 0) {
			double s = std::min(dw / iw, dh / ih);
			double nw = iw * s;
			double nh = ih * s;
			dx = x + (dw - nw) * 0.5;
			dy = y + (dh - nh) * 0.5;
			dw = nw;
			dh = nh;
		}
		else if (fit && std::strcmp(fit, "cover") == 0) {
			double s = std::max(dw / iw, dh / ih);
			double nw = iw * s;
			double nh = ih * s;
			dx = x + (dw - nw) * 0.5;
			dy = y + (dh - nh) * 0.5;
			dw = nw;
			dh = nh;
		}
		if (!coversTarget) {
			nvgSave(vg);
			nvgIntersectScissor(vg, (float) x, (float) y, (float) w, (float) h);
		}
		nvgBeginPath(vg);
		nvgRect(vg, (float) dx, (float) dy, (float) dw, (float) dh);
		NVGpaint paint = nvgImagePattern(vg, (float) dx, (float) dy, (float) dw, (float) dh, 0.f,
		                                 img->fb->image, (float) alpha);
		nvgFillPaint(vg, paint);
		nvgFill(vg);
		if (!coversTarget)
			nvgRestore(vg);
		img->blitCount++;
		return true;
	}

	void drawPanel(Instance& inst, NVGcontext* vg, const math::Rect& bodyRect, float dimAlpha) {
		Panel* p = inst.panel.get();
		if (!p || !vg)
			return;
		double drawStart = system::getTime();
		const theme::Palette pal = theme::palette();
		Canvas& canvas = *inst.canvas;
		canvas.vg = vg;
		canvas.panel = p;
		canvas.manager = manager;
		canvas.ownerInstance = &inst;
		canvas.width = bodyRect.size.x;
		canvas.height = bodyRect.size.y;
		canvas.resetPaint();
		nvgSave(vg);
		nvgTranslate(vg, bodyRect.pos.x, bodyRect.pos.y);
		nvgIntersectScissor(vg, 0.f, 0.f, bodyRect.size.x, bodyRect.size.y);
		// Default panel background
		NVGcolor bg = p->background.empty() ? pal.panel : parseColor(p->background, pal.panel);
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, bodyRect.size.x, bodyRect.size.y);
		nvgFillColor(vg, bg);
		nvgFill(vg);
		// Optional panel-level background/extra drawing
		if (!p->callbacksDisabled && doc && doc->scriptRuntime()) {
			// Isolate the panel callback's NanoVG state (transform, alpha, scissor)
			// so unbalanced script state cannot leak into C++-drawn components.
			nvgSave(vg);
			std::string cb = p->onDraw.empty() ? "onPanelDraw" : p->onDraw;
			bool optional = p->onDraw.empty();
			bool found = false;
			std::string err;
			callbackDepth++;
			canvas.active = true;
			bool ok = doc->scriptRuntime()->callPanelDraw(doc, inst.moduleName, p, &canvas, cb, NULL, &found, &err, 10);
			canvas.active = false;
			callbackDepth--;
			if (!err.empty())
				recordError(inst, err);
			else if (!found && !optional)
				recordError(inst, "Draw callback not found: " + cb);
			(void) ok;
			while (canvas.saveDepth > 0) {
				nvgRestore(vg);
				canvas.saveDepth--;
			}
			nvgRestore(vg);
		}
		// Components
		for (auto& cp : p->components) {
			Component* c = cp.get();
			if (!c || c->removed || !c->visible || !componentInView(p, c))
				continue;
			bool drawn = false;
			if (!c->onDraw.empty()) {
				Canvas& cc = *inst.componentCanvas;
				cc.vg = vg;
				cc.panel = p;
				cc.manager = manager;
				cc.ownerInstance = &inst;
				cc.width = c->w;
				cc.height = c->h;
				cc.resetPaint();
				// Draw callback coordinates are relative to the component box.
				nvgSave(vg);
				nvgTranslate(vg, c->x, c->y);
				nvgIntersectScissor(vg, 0.f, 0.f, std::max(1.f, c->w), std::max(1.f, c->h));
				cc.active = true;
				drawn = drawComponentCallback(inst, c, cc);
				cc.active = false;
				while (cc.saveDepth > 0) {
					nvgRestore(vg);
					cc.saveDepth--;
				}
				nvgRestore(vg);
			}
			if (!drawn) {
				if (isAudioComponentKind(c->kind))
					drawAudioComponent(vg, p, c, pal);
				else if (c->kind == ComponentKind::Image || c->kind == ComponentKind::Filmstrip)
					drawImageComponent(inst, c, vg, pal);
				else
					drawBuiltinComponent(canvas, p, c, pal);
			}
		}
		nvgRestore(vg);
		// Canvas handles saved by scripts are only valid during draw callbacks.
		canvas.vg = nullptr;
		canvas.panel = nullptr;
		canvas.manager = nullptr;
		canvas.active = false;
		canvas.ownerInstance = nullptr;
		if (inst.componentCanvas) {
			inst.componentCanvas->vg = nullptr;
			inst.componentCanvas->panel = nullptr;
			inst.componentCanvas->manager = nullptr;
			inst.componentCanvas->active = false;
			inst.componentCanvas->ownerInstance = nullptr;
			inst.componentCanvas->imageName.clear();
		}
		p->lastDrawMs = (system::getTime() - drawStart) * 1000.0;
	}

};


Manager::Manager(doc::Document* document) {
	internal = new Impl;
	internal->doc = document;
	internal->manager = this;
}


Manager::~Manager() {
	doc::Document* document = internal ? internal->doc : NULL;
	clear();
	if (document)
		releasePanelOwnersMatching(document, NULL);
	delete internal;
}


void Manager::clear() {
	if (!internal)
		return;
	for (auto& pair : internal->instances)
		internal->destroyInstance(*pair.second);
	internal->instances.clear();
	internal->panelAudioSourceRefs.clear();
	internal->panelCreatedAudioSources.clear();
	internal->pendingReload.clear();
	internal->pendingViews.clear();
	internal->focusedPanelId = 0;
	internal->interactionActive = false;
	internal->interactionHadError = false;
	internal->callbackDepth = 0;
	internal->imageRenderDepth = 0;
}


void Manager::invalidateAll() {
	clear();
}


void Manager::step() {
	if (!internal || !internal->doc || !APP)
		return;
	uint64_t themeGen = ui::themeGeneration();
	if (internal->lastThemeGeneration == 0)
		internal->lastThemeGeneration = themeGen;
	else if (themeGen != internal->lastThemeGeneration) {
		internal->lastThemeGeneration = themeGen;
		for (auto& ip : internal->instances) {
			Impl::Instance* ist = ip.second.get();
			if (!ist || !ist->panel)
				continue;
			for (auto& img : ist->panel->images) {
				if (img) {
					img->dirty = true;
					img->failed = false;
				}
			}
		}
	}
	subpatch::Manager& sm = subpatch::get();
	subpatch::Info* pres = internal->doc->presentationInfo();
	if (APP->scene) {
		// The presentation overlay can be smaller than the window (split view with
		// the Script panel): use its actual surface so responsive panels reflow.
		math::Vec surface = presentationSurfaceSize();
		if (surface.x <= 0.f || surface.y <= 0.f)
			surface = APP->scene->box.size;
		float sw = (float) std::max(1.0, (double) surface.x);
		float sh = (float) std::max(1.0, (double) surface.y);
		double now = system::getTime();
		if (!internal->hasPresentationSize) {
			internal->hasPresentationSize = true;
			internal->presentationWidth = internal->targetPresentationWidth = sw;
			internal->presentationHeight = internal->targetPresentationHeight = sh;
		}
		else if (presentationIsActive() && (sw != internal->targetPresentationWidth || sh != internal->targetPresentationHeight)) {
			internal->targetPresentationWidth = sw;
			internal->targetPresentationHeight = sh;
			internal->presentationSizeChangeTime = now;
		}
		// Coalesce resize storms (window/split drags): rebuild once the surface is stable.
		if (presentationIsActive() &&
		    now - internal->presentationSizeChangeTime >= 0.08 &&
		    (internal->presentationWidth != internal->targetPresentationWidth ||
		     internal->presentationHeight != internal->targetPresentationHeight)) {
			internal->presentationWidth = internal->targetPresentationWidth;
			internal->presentationHeight = internal->targetPresentationHeight;
		}
	}
	// Remove the root presentation instance when no presentation script is attached.
	auto presIt = internal->instances.find(0);
	if (presIt != internal->instances.end() && (!pres || pres->panelSource.empty())) {
		internal->destroyInstance(*presIt->second);
		internal->instances.erase(presIt);
	}
	// Remove instances for deleted groups or groups without a panel script.
	for (auto it = internal->instances.begin(); it != internal->instances.end();) {
		if (it->first == 0) {
			++it;
			continue;
		}
		auto sit = sm.subpatches.find(it->first);
		if (sit == sm.subpatches.end() || sit->second.panelSource.empty()) {
			internal->destroyInstance(*it->second);
			it = internal->instances.erase(it);
		}
		else {
			++it;
		}
	}
	// Build/rebuild the root presentation panel, including on surface resize.
	if (pres && !pres->panelSource.empty()) {
		Impl::Instance* inst = internal->findInstance(0);
		bool pending = internal->pendingReload.count(0) > 0;
		bool sizeChanged = !inst || inst->surfaceWidth != internal->presentationWidth || inst->surfaceHeight != internal->presentationHeight;
		if (!inst || inst->source != pres->panelSource || pending || sizeChanged) {
			internal->pendingReload.erase(0);
			std::string prevView;
			if (inst && inst->panel)
				prevView = inst->panel->activeView;
			auto pvit = internal->pendingViews.find(0);
			if (pvit != internal->pendingViews.end()) {
				if (prevView.empty())
					prevView = pvit->second;
				internal->pendingViews.erase(pvit);
			}
			if (inst) {
				internal->destroyInstance(*inst);
				internal->instances.erase(0);
			}
			internal->buildInstance(*pres);
			internal->restoreView(0, prevView);
		}
	}
	// Build new or changed group panels. Collect ids first so a panel callback
	// cannot invalidate the subpatch map while we iterate it.
	internal->panelIds.clear();
	for (auto& pair : sm.subpatches) {
		if (!pair.second.panelSource.empty())
			internal->panelIds.push_back(pair.first);
	}
	for (int64_t pid : internal->panelIds) {
		auto sit = sm.subpatches.find(pid);
		if (sit == sm.subpatches.end() || sit->second.panelSource.empty())
			continue;
		Impl::Instance* inst = internal->findInstance(pid);
		bool pending = internal->pendingReload.count(pid) > 0;
		if (!inst || inst->source != sit->second.panelSource || pending) {
			// Copy only on the rebuild path: callbacks may invalidate the map.
			subpatch::Info infoCopy = sit->second;
			internal->pendingReload.erase(pid);
			std::string prevView;
			if (inst && inst->panel)
				prevView = inst->panel->activeView;
			auto pvit = internal->pendingViews.find(pid);
			if (pvit != internal->pendingViews.end()) {
				if (prevView.empty())
					prevView = pvit->second;
				internal->pendingViews.erase(pvit);
			}
			if (inst) {
				internal->destroyInstance(*inst);
				internal->instances.erase(pid);
			}
			internal->buildInstance(infoCopy);
			internal->restoreView(pid, prevView);
		}
	}
	// Configure audio monitor components outside the draw path so hidden views
	// do not configure lazily and draw order cannot reset analysis state.
	AudioAnalysis* analysis = internal->doc->audioAnalysis();
	if (analysis) {
		for (auto& pair : internal->instances) {
			Impl::Instance* inst = pair.second.get();
			if (!inst || !inst->built || !inst->panel)
				continue;
			Panel* p = inst->panel.get();
			for (auto& cp : p->components) {
				Component* c = cp.get();
				if (!c || c->removed || !c->visible || !componentInView(p, c))
					continue;
				if (!isAudioComponentKind(c->kind) || c->audioSource.empty())
					continue;
				configureAudioComponent(c, analysis);
			}
		}
	}
	// Keep bound values in sync with live parameters.
	for (auto& pair : internal->instances) {
		if (pair.second->built)
			internal->syncValues(*pair.second);
	}
	if (internal->focusedPanelId != 0 && !internal->findBuilt(internal->focusedPanelId))
		internal->focusedPanelId = 0;
}


bool Manager::drawPanel(int64_t subpatchId, NVGcontext* vg, const math::Rect& bodyRect, float dimAlpha) {
	if (!internal || !vg)
		return false;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	if (!inst)
		return false;
	nvgSave(vg);
	nvgGlobalAlpha(vg, dimAlpha);
	internal->drawPanel(*inst, vg, bodyRect, dimAlpha);
	nvgRestore(vg);
	return true;
}


bool Manager::drawCanvasImage(Panel* panel, Canvas* target, CanvasImage* image, double x, double y,
                              double w, double h, double alpha, const char* fit) {
	if (!internal || !panel || !target || !image || !panel->manager || panel->manager != this)
		return false;
	Impl::Instance* inst = target->ownerInstance ? (Impl::Instance*) target->ownerInstance : internal->findBuilt(panel->subpatchId);
	if (!inst || !inst->built || inst->panel.get() != panel)
		return false;
	return internal->drawCanvasImage(*inst, target, image, x, y, w, h, alpha, fit);
}


bool Manager::drawCanvasImageRegion(Panel* panel, Canvas* target, CanvasImage* image,
                                    double sx, double sy, double sw, double sh,
                                    double x, double y, double w, double h, double alpha) {
	if (!internal || !panel || !target || !image || !panel->manager || panel->manager != this)
		return false;
	Impl::Instance* inst = target->ownerInstance ? (Impl::Instance*) target->ownerInstance : internal->findBuilt(panel->subpatchId);
	if (!inst || !inst->built || inst->panel.get() != panel)
		return false;
	return internal->drawCanvasImage(*inst, target, image, x, y, w, h, alpha, "stretch", sx, sy, sw, sh);
}


int Manager::panelHp(int64_t subpatchId) const {
	if (!internal)
		return 0;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	return inst && inst->panel ? inst->panel->hp : 0;
}


bool Manager::hasPanel(int64_t subpatchId) const {
	if (!internal)
		return false;
	return internal->findBuilt(subpatchId) != NULL;
}


std::string Manager::panelError(int64_t subpatchId) const {
	if (!internal)
		return "";
	Impl::Instance* inst = internal->findInstance(subpatchId);
	return inst ? inst->error : "";
}


Panel* Manager::panel(int64_t subpatchId) {
	if (!internal)
		return NULL;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	return inst ? inst->panel.get() : NULL;
}


bool Manager::mousePress(int64_t subpatchId, math::Vec local, int button, int mods) {
	if (!internal)
		return false;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	if (!inst || !inst->panel)
		return false;
	Panel* p = inst->panel.get();
	internal->interactionActive = true;
	internal->interactionHadError = false;
	internal->ensureOwnTransaction(*inst);
	Component* comp = internal->componentAt(*inst, local);
	int compId = comp ? comp->id : -1;
	if (comp && componentIsContinuous(comp) && button == GLFW_MOUSE_BUTTON_LEFT) {
		comp->dragStartValue = comp->value;
		comp->dragStartX = (float) local.x;
		comp->dragStartY = (float) local.y;
		comp->changedDuringDrag = false;
	}
	bool handled = false;
	bool handledByPanel = false;
	bool doubleClickReset = false;
	PanelMouseEvent& ev = *inst->mouseEvent;
	ev = internal->makeMouseEvent(local, button, GLFW_PRESS, mods);
	ev.press = true;
	double now = system::getTime();
	bool doubleClick = (button == GLFW_MOUSE_BUTTON_LEFT && comp && compId == inst->lastClickId &&
	                    now - inst->lastClickTime < 0.35);
	if (button == GLFW_MOUSE_BUTTON_LEFT) {
		inst->lastClickTime = now;
		inst->lastClickId = compId;
	}
	ev.doubleClick = doubleClick;
	if (comp && !comp->onMouse.empty()) {
		ev.x = local.x - comp->x;
		ev.y = local.y - comp->y;
		if (internal->callComponentMouse(*inst, comp, comp->onMouse, ev, false))
			handled = true;
	}
	if (!handled && comp && comp->enabled && comp->visible && button == GLFW_MOUSE_BUTTON_LEFT) {
		if (doubleClick && componentIsContinuous(comp)) {
			comp->value = 0.5;
			componentValueChanged(p, comp, true);
			handled = true;
			doubleClickReset = true;
		}
		else if (componentIsContinuous(comp)) {
			comp->pressed = true;
			comp->dragging = true;
			inst->pressedId = comp->id;
			inst->dragId = comp->id;
			inst->dragging = true;
			inst->dragButton = button;
			inst->lastMouse = local;
			inst->hasLastMouse = true;
			handled = true;
		}
		else if (componentIsButton(comp) || componentIsToggle(comp)) {
			comp->pressed = true;
			inst->pressedId = comp->id;
			inst->dragId = comp->id;
			inst->dragging = true;
			inst->dragButton = button;
			inst->lastMouse = local;
			inst->hasLastMouse = true;
			if (componentIsButton(comp))
				comp->value = 1.0;
			handled = true;
		}
	}
	if (!handled) {
		ev.x = local.x;
		ev.y = local.y;
		std::string cb = p->onMouse.empty() ? "onPanelMouse" : p->onMouse;
		if (internal->callPanelMouse(*inst, cb, ev, p->onMouse.empty())) {
			handled = true;
			handledByPanel = true;
		}
	}
	if (!handled || internal->interactionHadError) {
		bool own = inst->ownTransaction;
		inst->ownTransaction = false;
		if (comp) {
			comp->pressed = false;
			comp->dragging = false;
		}
		inst->pressedId = -1;
		inst->dragId = -1;
		inst->dragging = false;
		inst->hasLastMouse = false;
		internal->interactionActive = false;
		internal->interactionHadError = false;
		if (own && APP && APP->history)
			APP->history->abortTransaction();
		return false;
	}
	internal->focusedPanelId = subpatchId;
	inst->focusedComponentId = compId;
	if (handledByPanel) {
		inst->pressedId = -1;
		inst->dragId = -1;
		inst->dragging = true;
		inst->dragButton = button;
		inst->lastMouse = local;
		inst->hasLastMouse = true;
	}
	else if (comp && compId >= 0) {
		if (doubleClickReset) {
			comp->pressed = true;
			inst->pressedId = compId;
			inst->dragId = compId;
			inst->dragging = false;
			inst->hasLastMouse = false;
		}
		else if (inst->pressedId < 0 || inst->dragId < 0) {
			comp->pressed = true;
			inst->pressedId = compId;
			inst->dragId = compId;
			inst->dragging = true;
			inst->dragButton = button;
			inst->lastMouse = local;
			inst->hasLastMouse = true;
		}
	}
	else {
		inst->pressedId = -1;
		inst->dragId = -1;
		inst->dragging = true;
		inst->dragButton = button;
		inst->lastMouse = local;
		inst->hasLastMouse = true;
	}
	return true;
}


bool Manager::mouseMove(int64_t subpatchId, math::Vec local, int mods, math::Vec delta) {
	if (!internal)
		return false;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	if (!inst || !inst->panel || !inst->dragging)
		return false;
	Panel* p = inst->panel.get();
	Component* comp = p->findComponentById(inst->dragId);
	math::Vec d = delta;
	if (inst->hasLastMouse)
		d = local.minus(inst->lastMouse);
	inst->lastMouse = local;
	inst->hasLastMouse = true;
	PanelMouseEvent& ev = *inst->mouseEvent;
	ev = internal->makeMouseEvent(local, inst->dragButton, RACK_HELD, mods);
	ev.move = true;
	ev.dragging = true;
	ev.dx = d.x;
	ev.dy = d.y;
	bool handled = false;
	if (comp) {
		if (!comp->onMouse.empty()) {
			ev.x = local.x - comp->x;
			ev.y = local.y - comp->y;
			if (internal->callComponentMouse(*inst, comp, comp->onMouse, ev, false))
				handled = true;
		}
		if (!handled && comp->enabled && componentIsContinuous(comp)) {
			double factor = (mods & GLFW_MOD_SHIFT) ? 0.2 : 1.0;
			double newVal = comp->value;
			if (comp->kind == ComponentKind::Knob || comp->behavior == "knob") {
				newVal = comp->dragStartValue + ((comp->dragStartY - local.y) / 150.0) * factor;
			}
			else if (comp->horizontal) {
				newVal = comp->dragStartValue + ((local.x - comp->dragStartX) / std::max(1.f, comp->w)) * factor;
			}
			else {
				newVal = comp->dragStartValue + ((comp->dragStartY - local.y) / std::max(1.f, comp->h)) * factor;
			}
			newVal = clamp01(newVal);
			if (newVal != comp->value) {
				comp->value = newVal;
				componentValueChanged(p, comp, true);
			}
			handled = true;
		}
		else if (!handled && (componentIsButton(comp) || componentIsToggle(comp))) {
			handled = true;
		}
	}
	if (!handled) {
		ev.x = local.x;
		ev.y = local.y;
		std::string cb = p->onMouse.empty() ? "onPanelMouse" : p->onMouse;
		if (internal->callPanelMouse(*inst, cb, ev, p->onMouse.empty()))
			handled = true;
	}
	return handled;
}


bool Manager::mouseRelease(int64_t subpatchId, math::Vec local, int mods) {
	if (!internal)
		return false;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	if (!inst || !inst->panel)
		return false;
	Panel* p = inst->panel.get();
	bool hadCapture = inst->dragging || inst->pressedId >= 0 || inst->dragId >= 0;
	Component* comp = p->findComponentById(inst->pressedId >= 0 ? inst->pressedId : inst->dragId);
	PanelMouseEvent& ev = *inst->mouseEvent;
	ev = internal->makeMouseEvent(local, inst->dragButton, GLFW_RELEASE, mods);
	ev.release = true;
	bool handled = false;
	if (comp) {
		if (!comp->onMouse.empty()) {
			ev.x = local.x - comp->x;
			ev.y = local.y - comp->y;
			if (internal->callComponentMouse(*inst, comp, comp->onMouse, ev, false))
				handled = true;
		}
		if (!handled && componentIsButton(comp) && comp->pressed) {
			bool inside = internal->componentContains(comp, local);
			if (inside)
				internal->fireClick(*inst, comp);
			comp->value = 0.0;
			handled = true;
		}
		else if (!handled && componentIsToggle(comp) && comp->pressed) {
			bool inside = internal->componentContains(comp, local);
			if (inside) {
				comp->value = comp->value > 0.5 ? 0.0 : 1.0;
				componentValueChanged(p, comp, true);
				if (!internal->interactionHadError)
					internal->fireClick(*inst, comp);
			}
			handled = true;
		}
		else if (componentIsContinuous(comp)) {
			if (comp->pressed)
				handled = true;
		}
		comp->pressed = false;
		comp->dragging = false;
	}
	if (!handled) {
		ev.x = local.x;
		ev.y = local.y;
		std::string cb = p->onMouse.empty() ? "onPanelMouse" : p->onMouse;
		if (internal->callPanelMouse(*inst, cb, ev, p->onMouse.empty()))
			handled = true;
	}
	bool failed = internal->interactionHadError;
	bool own = inst->ownTransaction;
	inst->ownTransaction = false;
	inst->pressedId = -1;
	inst->dragId = -1;
	inst->dragging = false;
	inst->hasLastMouse = false;
	internal->interactionActive = false;
	internal->interactionHadError = false;
	if (own && APP && APP->history) {
		if (failed)
			APP->history->abortTransaction();
		else
			APP->history->commitTransaction();
	}
	return handled || hadCapture;
}


bool Manager::mouseWheel(int64_t subpatchId, math::Vec local, math::Vec delta, int mods) {
	if (!internal)
		return false;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	if (!inst || !inst->panel)
		return false;
	Panel* p = inst->panel.get();
	Component* comp = internal->componentAt(*inst, local);
	PanelMouseEvent& ev = *inst->mouseEvent;
	ev = internal->makeMouseEvent(local, -1, RACK_HELD, mods);
	ev.wheel = true;
	ev.scrollX = delta.x;
	ev.scrollY = delta.y;
	bool handled = false;
	bool prevInteraction = internal->interactionActive;
	bool prevOwn = inst->ownTransaction;
	internal->interactionActive = true;
	internal->interactionHadError = false;
	internal->ensureOwnTransaction(*inst);
	bool startedTransaction = !prevOwn && inst->ownTransaction;
	if (comp) {
		std::string cb = !comp->onWheel.empty() ? comp->onWheel : comp->onMouse;
		if (!cb.empty()) {
			ev.x = local.x - comp->x;
			ev.y = local.y - comp->y;
			if (internal->callComponentMouse(*inst, comp, cb, ev, false))
				handled = true;
		}
		if (!handled && comp->enabled && componentIsContinuous(comp)) {
			double d = delta.y != 0.0 ? delta.y : delta.x;
			double step = d * 0.03 * ((mods & GLFW_MOD_SHIFT) ? 0.2 : 1.0);
			double newVal = clamp01(comp->value + step);
			if (newVal != comp->value) {
				comp->value = newVal;
				componentValueChanged(p, comp, true);
			}
			handled = true;
		}
	}
	if (!handled) {
		ev.x = local.x;
		ev.y = local.y;
		std::string cb = p->onMouse.empty() ? "onPanelMouse" : p->onMouse;
		if (internal->callPanelMouse(*inst, cb, ev, p->onMouse.empty()))
			handled = true;
	}
	bool failed = internal->interactionHadError;
	bool own = inst->ownTransaction && startedTransaction;
	if (startedTransaction)
		inst->ownTransaction = false;
	internal->interactionActive = prevInteraction;
	internal->interactionHadError = false;
	if (own && APP && APP->history) {
		if (failed || !handled)
			APP->history->abortTransaction();
		else
			APP->history->commitTransaction();
	}
	return handled;
}


void Manager::mouseHover(int64_t subpatchId, math::Vec local, int mods, math::Vec delta) {
	if (!internal)
		return;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	if (!inst || !inst->panel || inst->dragging)
		return;
	Panel* p = inst->panel.get();
	Component* comp = internal->componentAt(*inst, local);
	int newHover = comp ? comp->id : -1;
	if (newHover != inst->hoveredId) {
		if (Component* old = p->findComponentById(inst->hoveredId))
			old->hovered = false;
		inst->hoveredId = newHover;
		if (comp)
			comp->hovered = true;
	}
	if (!comp && inst->hoveredId >= 0)
		inst->hoveredId = -1;
	PanelMouseEvent& ev = *inst->mouseEvent;
	ev = internal->makeMouseEvent(local, -1, RACK_HELD, mods);
	ev.move = true;
	ev.dx = delta.x;
	ev.dy = delta.y;
	// Hover callbacks may change values/history like other mouse callbacks; keep them transactional.
	bool handled = false;
	bool prevInteraction = internal->interactionActive;
	bool prevOwn = inst->ownTransaction;
	internal->interactionActive = true;
	internal->interactionHadError = false;
	internal->ensureOwnTransaction(*inst);
	bool startedTransaction = !prevOwn && inst->ownTransaction;
	if (comp && !comp->onMouse.empty()) {
		ev.x = local.x - comp->x;
		ev.y = local.y - comp->y;
		if (internal->callComponentMouse(*inst, comp, comp->onMouse, ev, false))
			handled = true;
	}
	if (!handled) {
		ev.x = local.x;
		ev.y = local.y;
		std::string cb = p->onMouse.empty() ? "onPanelMouse" : p->onMouse;
		if (internal->callPanelMouse(*inst, cb, ev, p->onMouse.empty()))
			handled = true;
	}
	bool failed = internal->interactionHadError;
	bool own = inst->ownTransaction && startedTransaction;
	if (startedTransaction)
		inst->ownTransaction = false;
	internal->interactionActive = prevInteraction;
	internal->interactionHadError = false;
	if (own && APP && APP->history) {
		if (failed || !handled)
			APP->history->abortTransaction();
		else
			APP->history->commitTransaction();
	}
}


void Manager::leavePanel(int64_t subpatchId) {
	if (!internal)
		return;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	if (!inst || !inst->panel)
		return;
	if (Component* old = inst->panel->findComponentById(inst->hoveredId))
		old->hovered = false;
	inst->hoveredId = -1;
}


bool Manager::keyEvent(int64_t subpatchId, int key, int scancode, int action, int mods, const std::string& keyName) {
	if (!internal)
		return false;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	if (!inst || !inst->panel)
		return false;
	Panel* p = inst->panel.get();
	PanelKeyEvent& ev = *inst->keyEvent;
	ev = PanelKeyEvent();
	ev.key = key;
	ev.scancode = scancode;
	ev.action = action;
	ev.mods = mods;
	ev.keyName = keyName;
	ev.press = action == GLFW_PRESS;
	ev.release = action == GLFW_RELEASE;
	ev.repeat = action == GLFW_REPEAT;
	ev.held = action == RACK_HELD;
	bool handled = false;
	bool prevInteraction = internal->interactionActive;
	bool prevOwn = inst->ownTransaction;
	internal->interactionActive = true;
	internal->interactionHadError = false;
	internal->ensureOwnTransaction(*inst);
	bool startedTransaction = !prevOwn && inst->ownTransaction;
	Component* comp = p->findComponentById(inst->focusedComponentId);
	if (comp && !componentInView(p, comp))
		comp = NULL;
	if (comp && !comp->onKey.empty()) {
		if (internal->callComponentKey(*inst, comp, comp->onKey, ev, false))
			handled = true;
	}
	if (!handled) {
		std::string cb = p->onKey.empty() ? "onPanelKey" : p->onKey;
		if (internal->callComponentKey(*inst, NULL, cb, ev, p->onKey.empty()))
			handled = true;
	}
	if (!handled && comp && comp->enabled) {
		if (componentIsContinuous(comp) &&
		    (action == GLFW_PRESS || action == GLFW_REPEAT)) {
			double d = 0.0;
			if (key == GLFW_KEY_LEFT || key == GLFW_KEY_DOWN) d = -0.02;
			else if (key == GLFW_KEY_RIGHT || key == GLFW_KEY_UP) d = 0.02;
			if (d != 0.0) {
				double factor = (mods & GLFW_MOD_SHIFT) ? 0.2 : 1.0;
				double nv = clamp01(comp->value + d * factor);
				if (nv != comp->value) {
					comp->value = nv;
					componentValueChanged(p, comp, true);
				}
				handled = true;
			}
		}
		else if ((componentIsButton(comp) || componentIsToggle(comp)) &&
		         (key == GLFW_KEY_SPACE || key == GLFW_KEY_ENTER) && action == GLFW_PRESS) {
			if (componentIsToggle(comp)) {
				comp->value = comp->value > 0.5 ? 0.0 : 1.0;
				componentValueChanged(p, comp, true);
			}
			internal->fireClick(*inst, comp);
			handled = true;
		}
	}
	bool failed = internal->interactionHadError;
	bool own = inst->ownTransaction && startedTransaction;
	if (startedTransaction)
		inst->ownTransaction = false;
	internal->interactionActive = prevInteraction;
	internal->interactionHadError = false;
	if (own && APP && APP->history) {
		if (failed || !handled)
			APP->history->abortTransaction();
		else
			APP->history->commitTransaction();
	}
	return handled;
}


static std::string utf8FromCodepoint(uint32_t cp) {
	std::string out;
	if (cp <= 0x7F) {
		out.push_back((char) cp);
	}
	else if (cp <= 0x7FF) {
		out.push_back((char) (0xC0 | (cp >> 6)));
		out.push_back((char) (0x80 | (cp & 0x3F)));
	}
	else if (cp <= 0xFFFF) {
		out.push_back((char) (0xE0 | (cp >> 12)));
		out.push_back((char) (0x80 | ((cp >> 6) & 0x3F)));
		out.push_back((char) (0x80 | (cp & 0x3F)));
	}
	else if (cp <= 0x10FFFF) {
		out.push_back((char) (0xF0 | (cp >> 18)));
		out.push_back((char) (0x80 | ((cp >> 12) & 0x3F)));
		out.push_back((char) (0x80 | ((cp >> 6) & 0x3F)));
		out.push_back((char) (0x80 | (cp & 0x3F)));
	}
	return out;
}


bool Manager::textEvent(int64_t subpatchId, uint32_t codepoint) {
	if (!internal)
		return false;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	if (!inst || !inst->panel)
		return false;
	Panel* p = inst->panel.get();
	PanelTextEvent& ev = *inst->textEvent;
	ev = PanelTextEvent();
	ev.codepoint = codepoint;
	ev.text = utf8FromCodepoint(codepoint);
	bool handled = false;
	bool prevInteraction = internal->interactionActive;
	bool prevOwn = inst->ownTransaction;
	internal->interactionActive = true;
	internal->interactionHadError = false;
	internal->ensureOwnTransaction(*inst);
	bool startedTransaction = !prevOwn && inst->ownTransaction;
	Component* comp = p->findComponentById(inst->focusedComponentId);
	if (comp && !componentInView(p, comp))
		comp = NULL;
	if (comp && !comp->onText.empty()) {
		if (internal->callComponentText(*inst, comp, comp->onText, ev, false))
			handled = true;
	}
	if (!handled) {
		std::string cb = p->onText.empty() ? "onPanelText" : p->onText;
		if (internal->callComponentText(*inst, NULL, cb, ev, p->onText.empty()))
			handled = true;
	}
	bool failed = internal->interactionHadError;
	bool own = inst->ownTransaction && startedTransaction;
	if (startedTransaction)
		inst->ownTransaction = false;
	internal->interactionActive = prevInteraction;
	internal->interactionHadError = false;
	if (own && APP && APP->history) {
		if (failed || !handled)
			APP->history->abortTransaction();
		else
			APP->history->commitTransaction();
	}
	return handled;
}


int64_t Manager::focusedPanel() const {
	return internal ? internal->focusedPanelId : 0;
}


void Manager::clearFocus() {
	if (!internal)
		return;
	internal->focusedPanelId = 0;
	bool ownTransaction = false;
	for (auto& pair : internal->instances) {
		Impl::Instance* inst = pair.second.get();
		if (!inst)
			continue;
		inst->focusedComponentId = -1;
		inst->pressedId = -1;
		inst->dragId = -1;
		inst->dragging = false;
		inst->hasLastMouse = false;
		if (inst->panel) {
			for (auto& cp : inst->panel->components) {
				Component* c = cp.get();
				if (!c)
					continue;
				c->pressed = false;
				c->dragging = false;
				c->hovered = false;
			}
		}
		if (inst->ownTransaction) {
			inst->ownTransaction = false;
			ownTransaction = true;
		}
	}
	internal->interactionActive = false;
	internal->interactionHadError = false;
	if (ownTransaction && APP && APP->history && APP->history->isTransactionActive())
		APP->history->abortTransaction();
}


bool Manager::setView(int64_t subpatchId, const std::string& view) {
	if (!internal)
		return false;
	Impl::Instance* inst = internal->findBuilt(subpatchId);
	if (!inst)
		return false;
	return internal->switchView(*inst, view);
}


bool Manager::setExternalValue(int64_t subpatchId, const std::string& name, double value) {
	if (!internal || !std::isfinite(value))
		return false;
	subpatch::Info* info = internal->findInfo(subpatchId);
	if (!info)
		return false;
	value = clamp01(value);
	if (Impl::Instance* inst = internal->findBuilt(subpatchId)) {
		Panel* p = inst->panel.get();
		if (Macro* m = p->findMacro(name)) {
			m->value = value;
			macroValueChanged(p, m, false);
			return true;
		}
		if (Component* c = p->findComponent(name)) {
			c->value = value;
			componentValueChanged(p, c, false);
			return true;
		}
	}
	double oldValue = value;
	bool hadOld = false;
	auto vit = info->panelValues.find(name);
	if (vit != info->panelValues.end()) {
		oldValue = vit->second;
		hadOld = true;
	}
	if (hadOld && oldValue != value && APP && APP->history && APP->history->isTransactionActive()) {
		history::Action* act = new PanelValueAction(this, subpatchId, name, oldValue, value);
		APP->history->push(act);
	}
	info->panelValues[name] = value;
	return true;
}


bool Manager::getExternalValue(int64_t subpatchId, const std::string& name, double* valueOut) const {
	if (!internal)
		return false;
	if (Impl::Instance* inst = internal->findBuilt(subpatchId)) {
		Panel* p = inst->panel.get();
		if (Macro* m = p->findMacro(name)) {
			if (valueOut) *valueOut = m->value;
			return true;
		}
		if (Component* c = p->findComponent(name)) {
			if (valueOut) *valueOut = c->value;
			return true;
		}
	}
	if (subpatch::Info* info = internal->findInfo(subpatchId)) {
		auto vit = info->panelValues.find(name);
		if (vit != info->panelValues.end()) {
			if (valueOut) *valueOut = vit->second;
			return true;
		}
	}
	return false;
}


void Manager::componentValueChanged(Panel* p, Component* c, bool user) {
	if (!internal || !p || !c)
		return;
	Impl::Instance* inst = internal->findInstance(p->subpatchId);
	if (!inst || !inst->built || inst->panel.get() != p)
		return;
	double v = clamp01(c->value);
	c->value = v;
	double oldValue = c->lastValue;
	c->lastValue = v;
	bool withHistory = internal->interactionActive || (APP && APP->history && APP->history->isTransactionActive());
	if (withHistory) {
		internal->ensureOwnTransaction(*inst);
		if (APP && APP->history && oldValue != v) {
			history::Action* act = new PanelValueAction(this, p->subpatchId, c->name, oldValue, v);
			APP->history->push(act);
		}
	}
	if (!c->macroName.empty()) {
		if (Macro* m = p->findMacro(c->macroName)) {
			if (m->value != v) {
				m->value = v;
				macroValueChanged(p, m, user);
			}
		}
	}
	for (const Binding& b : c->bindings)
		internal->applyBinding(p, b, v, withHistory);
	if (subpatch::Info* info = internal->findInfo(p->subpatchId))
		info->panelValues[c->name] = v;
	if (user && !p->building && internal->callbackDepth == 0 && !c->onChange.empty())
		internal->callChange(*inst, c, c->onChange, v, false);
}


void Manager::macroValueChanged(Panel* p, Macro* m, bool user) {
	if (!internal || !p || !m)
		return;
	Impl::Instance* inst = internal->findInstance(p->subpatchId);
	if (!inst || !inst->built || inst->panel.get() != p)
		return;
	double v = clamp01(m->value);
	m->value = v;
	double oldValue = m->lastValue;
	m->lastValue = v;
	bool withHistory = internal->interactionActive || (APP && APP->history && APP->history->isTransactionActive());
	if (withHistory) {
		internal->ensureOwnTransaction(*inst);
		if (APP && APP->history && oldValue != v) {
			history::Action* act = new PanelValueAction(this, p->subpatchId, m->name, oldValue, v);
			APP->history->push(act);
		}
	}
	for (const Binding& b : m->bindings)
		internal->applyBinding(p, b, v, withHistory);
	subpatch::Info* info = internal->findInfo(p->subpatchId);
	for (auto& cp : p->components) {
		Component* c = cp.get();
		if (c && !c->removed && c->macroName == m->name) {
			c->value = v;
			c->lastValue = v;
			if (info)
				info->panelValues[c->name] = v;
		}
	}
	if (info)
		info->panelValues[m->name] = v;
	if (user && !p->building && internal->callbackDepth == 0 && !m->onChange.empty())
		internal->callChange(*inst, NULL, m->onChange, v, false);
}


void Manager::applyHistoryValue(int64_t subpatchId, const std::string& name, double value) {
	if (!internal)
		return;
	value = clamp01(value);
	if (Impl::Instance* inst = internal->findBuilt(subpatchId)) {
		Panel* p = inst->panel.get();
		if (Macro* m = p->findMacro(name)) {
			m->value = value;
			m->lastValue = value;
			subpatch::Info* info = internal->findInfo(subpatchId);
			for (auto& cp : p->components) {
				Component* c = cp.get();
				if (c && !c->removed && c->macroName == m->name) {
					c->value = value;
					c->lastValue = value;
					if (info)
						info->panelValues[c->name] = value;
				}
			}
		}
		else if (Component* c = p->findComponent(name)) {
			c->value = value;
			c->lastValue = value;
		}
	}
	if (subpatch::Info* info = internal->findInfo(subpatchId))
		info->panelValues[name] = value;
}


void Manager::reloadPanel(int64_t subpatchId) {
	if (!internal)
		return;
	if (internal->callbackDepth > 0 || internal->interactionActive) {
		internal->pendingReload.insert(subpatchId);
		return;
	}
	Impl::Instance* inst = internal->findInstance(subpatchId);
	if (inst) {
		if (inst->panel && !inst->panel->activeView.empty())
			internal->pendingViews[subpatchId] = inst->panel->activeView;
		internal->destroyInstance(*inst);
		internal->instances.erase(subpatchId);
	}
}

} // namespace panel
} // namespace app
} // namespace rack


namespace rack {
namespace internal_hooks {


void releasePanelContext(Context* context) {
	if (!context)
		return;
	app::panel::releasePanelOwnersMatching(NULL, context);
}


} // namespace internal_hooks
} // namespace rack
