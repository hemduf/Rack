#include <app/ScriptPanel.hpp>
#include <ui/Style.hpp>
#include <app/Scene.hpp>
#include <app/Document.hpp>
#include <app/McpServer.hpp>
#include <app/ScriptRuntime.hpp>
#include <app/ScriptRepository.hpp>
#include <app/Theme.hpp>
#include <app/Subpatch.hpp>
#include <app/PanelRuntime.hpp>
#include <app/RackWidget.hpp>
#include <app/CodeEditorModel.hpp>
#include <app/PanelDesigner.hpp>
#include <app/PresentationView.hpp>
#include <osdialog.h>
#include <ui/TextField.hpp>
#include <ui/Icon.hpp>
#include <helpers.hpp>
#include <context.hpp>
#include <history.hpp>
#include <patch.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <system.hpp>
#include <asset.hpp>
#include <window/Window.hpp>
#include <color.hpp>
#include <componentlibrary.hpp>
#include <window/Window.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>


namespace rack {
namespace app {


using doc::Document;
using doc::ScriptAttachment;


namespace {


// Console panel top splitter: identical metrics/rendering to Scene::ViewSplitter.
static const float kScriptSplitterH = 9.f;
static const float kScriptHeaderH = 40.f;
static const float kScriptTopH = kScriptSplitterH + kScriptHeaderH;
static const float kEditorContextH = 30.f;
static const float kEditorContextTop = kScriptTopH + 8.f;
static const float kEditorToolbarTop = kEditorContextTop + kEditorContextH + 8.f;


static const char* getString(json_t* obj, const char* key, const char* fallback = "") {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_string(v)) ? json_string_value(v) : fallback;
}

static int64_t getInt(json_t* obj, const char* key, int64_t fallback = 0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v) return fallback;
	if (json_is_integer(v)) return json_integer_value(v);
	if (json_is_real(v)) return (int64_t) json_number_value(v);
	if (json_is_boolean(v)) return json_is_true(v) ? 1 : 0;
	return fallback;
}

static double getNumber(json_t* obj, const char* key, double fallback = 0.0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_number(v)) ? json_number_value(v) : fallback;
}

static bool getBool(json_t* obj, const char* key, bool fallback = false) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v) return fallback;
	if (json_is_boolean(v)) return json_is_true(v);
	if (json_is_number(v)) return json_number_value(v) != 0.0;
	return fallback;
}



struct ScriptPalette {
	NVGcolor bg;
	NVGcolor panel;
	NVGcolor header;
	NVGcolor control;
	NVGcolor controlHover;
	NVGcolor border;
	NVGcolor borderStrong;
	NVGcolor separator;
	NVGcolor text;
	NVGcolor muted;
	NVGcolor accent;
	NVGcolor accentSoft;
	NVGcolor danger;
	NVGcolor warning;
	NVGcolor success;
	NVGcolor lcd;
};


static ScriptPalette scriptPalette() {
	const theme::Palette t = theme::palette();
	bool light = settings::uiTheme == "light";
	ScriptPalette p;
	p.bg = t.bg;
	p.panel = t.panel;
	p.header = t.bg;
	p.control = t.controlBg;
	p.controlHover = t.controlHover;
	p.border = t.border;
	p.borderStrong = t.borderStrong;
	p.separator = t.separator;
	p.text = t.text;
	p.muted = t.muted;
	p.accent = t.accent;
	p.accentSoft = t.accentSoft;
	p.danger = t.danger;
	p.warning = light ? nvgRGB(0xa8, 0x60, 0x00) : nvgRGB(0xff, 0xd7, 0x14);
	p.success = light ? nvgRGB(0x2f, 0x8a, 0x3f) : nvgRGB(0x90, 0xc7, 0x3e);
	p.lcd = t.panelAlt;
	return p;
}


static NVGcontext* gFontVg = NULL;
static int gFontRegular = -1;
static int gFontMedium = -1;
static int gFontSemiBold = -1;
static int gFontMono = -1;
static std::shared_ptr<window::Font> gFontMonoPtr;


static void ensureFonts(NVGcontext* vg) {
	if (!vg || !APP || !APP->window)
		return;
	if (gFontVg == vg && gFontRegular >= 0)
		return;
	gFontVg = vg;
	gFontRegular = ui::style::fontId(vg, ui::style::FONT_REGULAR);
	gFontMedium = ui::style::fontId(vg, ui::style::FONT_MEDIUM);
	gFontSemiBold = ui::style::fontId(vg, ui::style::FONT_SEMIBOLD);
	gFontMonoPtr = APP->window->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
	gFontMono = gFontMonoPtr ? gFontMonoPtr->handle : -1;
	if (gFontMono < 0)
		gFontMono = gFontRegular;
}


static int fontHandle(int weight, bool mono) {
	if (mono)
		return gFontMono;
	if (weight == 2)
		return gFontSemiBold;
	if (weight == 1)
		return gFontMedium;
	return gFontRegular;
}


static void drawText(NVGcontext* vg, const std::string& text, float x, float y, float size, NVGcolor color,
                     int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, int weight = 0, bool mono = false) {
	if (text.empty())
		return;
	ensureFonts(vg);
	int font = fontHandle(weight, mono);
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, text.c_str(), NULL);
}


static float measureText(NVGcontext* vg, const std::string& text, float size, int weight = 0, bool mono = false) {
	if (text.empty())
		return 0.f;
	ensureFonts(vg);
	int font = fontHandle(weight, mono);
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
}


static int utf8SeqLen(unsigned char c);


static std::string ellipsizeText(NVGcontext* vg, const std::string& text, float size, float maxW, int weight = 0, bool mono = false) {
	if (text.empty() || maxW <= 0.f)
		return "";
	if (measureText(vg, text, size, weight, mono) <= maxW)
		return text;
	static const std::string ellipsis = "…";
	std::vector<int> offsets;
	offsets.reserve(text.size() + 1);
	offsets.push_back(0);
	for (size_t i = 0; i < text.size();) {
		int step = utf8SeqLen((unsigned char) text[i]);
		if (step <= 0)
			step = 1;
		if (i + (size_t) step > text.size())
			step = (int) (text.size() - i);
		i += (size_t) step;
		offsets.push_back((int) i);
	}
	int cpCount = (int) offsets.size() - 1;
	int lo = 0, hi = cpCount;
	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;
		std::string candidate = text.substr(0, offsets[mid]);
		candidate += ellipsis;
		if (measureText(vg, candidate, size, weight, mono) <= maxW)
			lo = mid;
		else
			hi = mid - 1;
	}
	if (lo == 0)
		return ellipsis;
	std::string out = text.substr(0, offsets[lo]);
	out += ellipsis;
	return out;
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


static void drawLine(NVGcontext* vg, float x1, float y1, float x2, float y2, NVGcolor color, float width = 1.f) {
	nvgBeginPath(vg);
	nvgMoveTo(vg, x1, y1);
	nvgLineTo(vg, x2, y2);
	nvgStrokeWidth(vg, width);
	nvgStrokeColor(vg, color);
	nvgStroke(vg);
}


static NVGcolor alpha(NVGcolor c, float a) {
	c.a *= a;
	return c;
}


static std::string trim(const std::string& s) {
	size_t a = s.find_first_not_of(" \t\r\n");
	if (a == std::string::npos)
		return "";
	size_t b = s.find_last_not_of(" \t\r\n");
	return s.substr(a, b - a + 1);
}


static std::string lowerStr(const std::string& s) {
	std::string r = s;
	std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c) { return (char) std::tolower(c); });
	return r;
}


static const std::string& tr(const char* id) {
	static std::map<std::string, std::string> cache;
	auto it = cache.find(id);
	if (it != cache.end())
		return it->second;
	return cache.emplace(id, string::translate(id)).first->second;
}




static double nowSeconds() {
	using clock = std::chrono::steady_clock;
	static const clock::time_point start = clock::now();
	return std::chrono::duration<double>(clock::now() - start).count();
}


static bool sourceHasOnTick(const std::string& source) {
	return source.find("onTick") != std::string::npos;
}


static bool sourceHasBuildPanel(const std::string& source) {
	return source.find("buildPanel") != std::string::npos;
}


static std::string firstLineComment(const std::string& source) {
	size_t start = 0;
	int lines = 0;
	while (start < source.size() && lines < 12) {
		size_t end = source.find('\n', start);
		if (end == std::string::npos)
			end = source.size();
		std::string line = trim(source.substr(start, end - start));
		if (line.size() >= 2 && line[0] == '/' && line[1] == '/') {
			std::string text = trim(line.substr(2));
			if (!text.empty())
				return text;
		}
		else if (!line.empty()) {
			// Stop at the first non-comment statement so only header comments are used.
			break;
		}
		start = end + 1;
		lines++;
	}
	return "";
}


static std::string editorDraftPath() {
	return asset::user("script-editor-draft.json");
}


static std::string editorPrefsPath() {
	return asset::user("script-editor-prefs.json");
}


struct EditorPrefs {
	float fontSize = 12.5f;
	bool splitConsole = true;
	float splitRatio = 0.62f;
};


static EditorPrefs loadEditorPrefs() {
	EditorPrefs prefs;
	if (!system::isFile(editorPrefsPath()))
		return prefs;
	if (system::getFileSize(editorPrefsPath()) > 64u * 1024u)
		return prefs;
	try {
		std::vector<uint8_t> data = system::readFile(editorPrefsPath());
		if (data.empty())
			return prefs;
		std::string text(data.begin(), data.end());
		json_error_t jerr;
		json_t* root = json_loads(text.c_str(), 0, &jerr);
		if (!root || !json_is_object(root)) {
			if (root)
				json_decref(root);
			return prefs;
		}
		prefs.fontSize = (float) getNumber(root, "fontSize", 12.5);
		prefs.splitConsole = getBool(root, "splitConsole", true);
		prefs.splitRatio = (float) getNumber(root, "splitRatio", 0.62);
		json_decref(root);
		if (prefs.fontSize < 8.f || prefs.fontSize > 32.f)
			prefs.fontSize = 12.5f;
		prefs.splitRatio = math::clamp(prefs.splitRatio, 0.30f, 0.80f);
		return prefs;
	}
	catch (...) {
		return prefs;
	}
}


static void saveEditorPrefs(float fontSize, bool splitConsole, float splitRatio) {
	json_t* root = json_object();
	json_object_set_new(root, "fontSize", json_real(fontSize));
	json_object_set_new(root, "splitConsole", json_boolean(splitConsole));
	json_object_set_new(root, "splitRatio", json_real(splitRatio));
	char* dumped = json_dumps(root, JSON_COMPACT);
	json_decref(root);
	if (dumped) {
		try {
			std::string text(dumped);
			std::vector<uint8_t> data(text.begin(), text.end());
			system::writeFile(editorPrefsPath(), data);
		}
		catch (...) {
		}
		free(dumped);
	}
}


static std::string diagnosticText(const editor::Diagnostic& d) {
	if (d.line > 0) {
		std::string loc = string::f(tr("Script.lineCol").c_str(), d.line, d.column);
		return d.message.empty() ? loc : loc + ": " + d.message;
	}
	return d.message;
}


// UTF-8 helpers: Rack text cursors are byte offsets, while editor/console
// columns are counted in Unicode codepoints.
static int utf8SeqLen(unsigned char c) {
	if ((c & 0x80) == 0)
		return 1;
	if ((c & 0xE0) == 0xC0)
		return 2;
	if ((c & 0xF0) == 0xE0)
		return 3;
	if ((c & 0xF8) == 0xF0)
		return 4;
	return 1;
}


static int utf8ColumnOfByte(const std::string& s, int bytePos) {
	bytePos = std::max(0, std::min(bytePos, (int) s.size()));
	int col = 0;
	for (int i = 0; i < bytePos;) {
		unsigned char c = (unsigned char) s[i];
		int step = std::max(1, std::min(utf8SeqLen(c), bytePos - i));
		i += step;
		col++;
	}
	return col;
}


static int utf8ByteOfColumn(const std::string& s, int col) {
	if (col <= 0)
		return 0;
	int n = (int) s.size();
	int i = 0;
	for (int c = 0; c < col && i < n; c++) {
		unsigned char ch = (unsigned char) s[i];
		int step = std::max(1, std::min(utf8SeqLen(ch), n - i));
		i += step;
	}
	return i;
}


////////////////////
// Mono text field
////////////////////


struct MonoTextField : ui::TextField {
	float fontSize = 12.f;
	float padding = 6.f;
	std::function<void()> onChanged;
	NVGcolor textColor = nvgRGB(0xe4, 0xe8, 0xee);
	NVGcolor bgColor = nvgRGB(13, 15, 18);
	NVGcolor borderColor = nvgRGBAf(1.f, 1.f, 1.f, 0.10f);
	float rightPad = 0.f;
	bool drawBackground = true;

	MonoTextField() {
		box.size.y = 30.f;
	}

	void onChange(const ChangeEvent& e) override {
		if (onChanged)
			onChanged();
	}

	int scrollColumnFor(NVGcontext* vg, float contentW) const {
		float charW = measureText(vg, "M", fontSize, 0, true);
		if (charW < 1.f)
			charW = fontSize * 0.55f;
		int visibleCols = std::max(1, (int) std::floor(contentW / charW));
		int cursorCol = utf8ColumnOfByte(text, (int) math::clamp((float) cursor, 0.f, (float) text.size()));
		return cursorCol >= visibleCols ? cursorCol - visibleCols + 1 : 0;
	}

	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		const ScriptPalette p = scriptPalette();
		bool focused = APP && APP->event && APP->event->selectedWidget == this;
		bool hover = APP && APP->event && APP->event->hoveredWidget == this;
		if (drawBackground) {
			NVGcolor bg = p.control;
			NVGcolor border = focused ? p.accent : (hover ? p.muted : p.border);
			drawRoundRect(vg, 0.5f, 0.5f, std::max(0.f, box.size.x - 1.f), std::max(0.f, box.size.y - 1.f), 5.f, bg, border, focused ? 1.4f : 1.f);
		}
		ensureFonts(vg);
		int font = gFontMono >= 0 ? gFontMono : gFontRegular;
		if (font < 0)
			return;
		float charW = measureText(vg, "M", fontSize, 0, true);
		if (charW < 1.f)
			charW = fontSize * 0.55f;
		float contentW = std::max(0.f, box.size.x - padding * 2.f - rightPad);
		int scrollCol = scrollColumnFor(vg, contentW);
		float textX = padding - scrollCol * charW;
		float textY = box.size.y * 0.5f;
		int begin = std::min(cursor, selection);
		int end = std::max(cursor, selection);
		begin = (int) math::clamp((float) begin, 0.f, (float) text.size());
		end = (int) math::clamp((float) end, 0.f, (float) text.size());
		nvgSave(vg);
		nvgScissor(vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFontFaceId(vg, font);
		nvgFontSize(vg, fontSize);
		nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		if (text.empty()) {
			if (!placeholder.empty()) {
				nvgFillColor(vg, alpha(p.muted, 0.78f));
				nvgText(vg, textX, textY, placeholder.c_str(), NULL);
			}
		}
		else {
			if (focused && end > begin) {
				int beginCol = utf8ColumnOfByte(text, begin);
				int endCol = utf8ColumnOfByte(text, end);
				float sx = textX + beginCol * charW;
				float sw = std::max(1.f, (endCol - beginCol) * charW);
				nvgBeginPath(vg);
				nvgRect(vg, sx, 5.f, sw, std::max(1.f, box.size.y - 10.f));
				nvgFillColor(vg, alpha(p.accent, 0.26f));
				nvgFill(vg);
			}
			nvgFillColor(vg, p.text);
			nvgText(vg, textX, textY, text.c_str(), NULL);
			if (focused) {
				double t = std::fmod(system::getTime(), 1.0);
				if (t < 0.55) {
					int cursorCol = utf8ColumnOfByte(text, (int) math::clamp((float) cursor, 0.f, (float) text.size()));
					float cx = textX + cursorCol * charW;
					nvgBeginPath(vg);
					nvgRect(vg, cx, 6.f, 1.5f, std::max(1.f, box.size.y - 12.f));
					nvgFillColor(vg, p.accent);
					nvgFill(vg);
				}
			}
		}
		nvgRestore(vg);
	}

	int getTextPosition(math::Vec mousePos) override {
		NVGcontext* vg = APP->window->vg;
		ensureFonts(vg);
		float charW = measureText(vg, "M", fontSize, 0, true);
		if (charW < 1.f)
			charW = fontSize * 0.55f;
		float contentW = std::max(0.f, box.size.x - padding * 2.f - rightPad);
		int scrollCol = scrollColumnFor(vg, contentW);
		float x = mousePos.x - padding + scrollCol * charW;
		int maxCol = utf8ColumnOfByte(text, (int) text.size());
		int col = (int) std::round(x / charW);
		col = (int) math::clamp((float) col, 0.f, (float) maxCol);
		return utf8ByteOfColumn(text, col);
	}
};


struct SearchField : MonoTextField {
	std::function<bool(const SelectKeyEvent&)> onSpecialKey;

	void onSelectKey(const SelectKeyEvent& e) override {
		if ((e.action == GLFW_PRESS || e.action == GLFW_REPEAT) && onSpecialKey && onSpecialKey(e)) {
			e.consume(this);
			return;
		}
		MonoTextField::onSelectKey(e);
	}
};


struct ConsoleInput : MonoTextField {
	std::function<void()> onSubmit;
	std::function<void(int)> onHistory;
	std::function<void()> onComplete;
	std::function<void(int)> onScroll;
	std::function<bool()> onCopyOutputSelection;
	std::function<void()> onCopyOutput;

	ConsoleInput() {
		fontSize = 12.5f;
		padding = 7.f;
		placeholder = tr("Script.placeholder");
	}

	void onAction(const ActionEvent& e) override {
		if (onSubmit)
			onSubmit();
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			if (e.isKeyCommand(GLFW_KEY_UP)) {
				if (onHistory)
					onHistory(-1);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_DOWN)) {
				if (onHistory)
					onHistory(1);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_TAB)) {
				if (onComplete)
					onComplete();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_PAGE_UP)) {
				if (onScroll)
					onScroll(1);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_PAGE_DOWN)) {
				if (onScroll)
					onScroll(-1);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
				if (onCopyOutput)
					onCopyOutput();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL) && cursor == selection) {
				if (onCopyOutputSelection && onCopyOutputSelection()) {
					e.consume(this);
					return;
				}
			}
		}
		MonoTextField::onSelectKey(e);
	}
};


////////////////////
// Code editor
////////////////////


struct CodeEditor : MonoTextField {
	float lineH = 17.f;
	int scrollLine = 0;
	int scrollCol = 0;
	/** Fractional wheel delta accumulator, in ScrollWidget's pixel units. */
	float scrollAccum = 0.f;
	std::function<void()> onRun;
	std::function<void()> onSave;
	std::function<void()> onCheck;
	std::function<void()> onFind;
	std::function<void()> onReplace;
	std::function<void()> onGoToLine;
	std::function<void()> onPalette;
	std::function<void()> onFormat;
	std::function<void(float)> onFontSizeChanged;
	std::function<void()> onDebugStart;
	std::function<void()> onDebugStop;
	std::function<void()> onDebugStepOver;
	std::function<void()> onDebugStepInto;
	std::function<void()> onDebugStepOut;
	std::function<void()> onChangeCallback;
	std::function<std::vector<editor::CompletionItem>(const editor::CompletionContext&)> completionProvider;
	std::function<std::string(const std::string&)> hoverDocProvider;
	std::function<std::string(const std::string&, int)> signatureProvider;

	editor::UndoHistory history;
	std::vector<editor::Diagnostic> diagnostics;
	editor::LineCache lineCache;
	bool lineCacheDirty = true;

	struct LineDiagnosticInfo {
		bool has = false;
		bool warning = false;
		int column = 0;
	};
	std::unordered_map<int, LineDiagnosticInfo> diagnosticsByLine;
	unsigned long long diagnosticsRevision = 0;

	NVGcontext* cachedCharWVg = NULL;
	float cachedCharWSize = -1.f;
	float cachedCharWValue = 0.f;

	int cursorLineCacheLine = 0;
	int cursorLineCacheCol = 0;
	int cursorLineCacheCursor = -1;
	unsigned long long cursorLineCacheRevision = 0;
	bool cursorLineCacheValid = false;

	// Cached search state (keyed by query/options/text revision).
	std::string searchCachedQuery;
	editor::SearchOptions searchCachedOptions;
	unsigned long long searchCachedRevision = 0;
	bool searchCacheValid = false;

	// Cached document symbols for completion/go-to-definition.
	std::vector<editor::SymbolInfo> symbolCache;
	unsigned long long symbolCacheRevision = 0;
	bool symbolCacheValid = false;

	// Signature help result cache keyed by function name and argument index.
	std::string signatureCacheName;
	int signatureCacheArgIndex = -1;
	std::string signatureCacheResult;
	bool signatureCacheValid = false;

	/** Only scroll to reveal the cursor after an edit/move, not every frame. */
	bool cursorVisiblePending = true;
	/** When a key event mutates text, TextField may move cursor before calling insertText.
	Process the key from the state the user actually had before pressing the key. */
	bool keyEditContext = false;
	int keyCursorBefore = 0;
	int keySelectionBefore = 0;

	// Search / replace
	std::string searchQuery;
	editor::SearchOptions searchOptions;
	std::vector<editor::TextMatch> searchMatches;
	int activeSearchIndex = -1;

	// Completion popup
	bool completionVisible = false;
	std::vector<editor::CompletionItem> completionItems;
	int completionIndex = 0;
	int completionReplaceStart = 0;
	bool completionAfterDot = false;
	std::string completionQualifier;

	// Hover documentation
	std::string hoverWord;
	int hoverWordStart = -1;
	std::string hoverText;
	math::Vec hoverMousePos;
	// Signature help
	std::string signatureText;
	bool signatureVisible = false;
	bool signatureDirty = true;

	// Breakpoints (1-based lines)
	std::set<int> breakpoints;
	int debugLine = 0;
	int bracketMatchA = -1;
	int bracketMatchB = -1;
	int bracketCacheCursor = -1;
	bool bracketCacheDirty = true;

	CodeEditor() {
		multiline = true;
		fontSize = 12.5f;
		lineH = 18.f;
		padding = 10.f;
	}

	void ensureLineCache() {
		if (lineCacheDirty || lineCache.lineCount() == 0) {
			lineCache.update(text);
			lineCacheDirty = false;
		}
	}

	void setBufferText(const std::string& source) {
		text = source;
		lineCacheDirty = true;
		ensureLineCache();
		bracketCacheDirty = true;
		bracketCacheCursor = -1;
		bracketMatchA = -1;
		bracketMatchB = -1;
		signatureDirty = true;
		signatureCacheValid = false;
		symbolCacheValid = false;
	}

	void resetTransientCaches() {
		bracketCacheDirty = true;
		bracketCacheCursor = -1;
		bracketMatchA = -1;
		bracketMatchB = -1;
		signatureDirty = true;
		signatureCacheValid = false;
		symbolCacheValid = false;
	}

	const std::vector<editor::SymbolInfo>& symbolsCached() {
		ensureLineCache();
		if (!symbolCacheValid || symbolCacheRevision != lineCache.revision()) {
			symbolCache = editor::collectSymbols(lineCache);
			symbolCacheRevision = lineCache.revision();
			symbolCacheValid = true;
		}
		return symbolCache;
	}

	void cursorLineColumn(int* lineOut, int* colOut) {
		ensureLineCache();
		unsigned long long rev = lineCache.revision();
		if (!cursorLineCacheValid || cursorLineCacheCursor != cursor || cursorLineCacheRevision != rev) {
			int l = lineCache.lineAt(cursor);
			const std::string& lineText = lineCache.line(l);
			int start = lineCache.lineStart(l);
			cursorLineCacheLine = l;
			cursorLineCacheCol = editor::displayColumnOfByte(lineText, cursor - start);
			cursorLineCacheCursor = cursor;
			cursorLineCacheRevision = rev;
			cursorLineCacheValid = true;
		}
		*lineOut = cursorLineCacheLine;
		*colOut = cursorLineCacheCol;
	}

	float charWidth(NVGcontext* vg) {
		if (vg && vg == cachedCharWVg && cachedCharWSize == fontSize && cachedCharWValue > 0.f)
			return cachedCharWValue;
		float w = measureText(vg, "M", fontSize, 0, true);
		if (w < 1.f)
			w = fontSize * 0.55f;
		cachedCharWVg = vg;
		cachedCharWSize = fontSize;
		cachedCharWValue = w;
		return w;
	}

	bool lineDiagnostic(int line, bool* warningOut, int* columnOut) const {
		auto it = diagnosticsByLine.find(line);
		if (it == diagnosticsByLine.end() || !it->second.has)
			return false;
		if (warningOut)
			*warningOut = it->second.warning;
		if (columnOut)
			*columnOut = it->second.column;
		return true;
	}

	void setFontSize(float size) {
		fontSize = math::clamp(size, 8.f, 32.f);
		lineH = fontSize * 1.44f;
		cachedCharWSize = -1.f;
		cursorVisiblePending = true;
	}

	void setDebugLine(int line) {
		debugLine = line;
		cursorVisiblePending = true;
	}

	void updateSignatureHelp() {
		signatureDirty = false;
		signatureVisible = false;
		signatureText.clear();
		if (!signatureProvider || completionVisible)
			return;
		editor::SignatureContext ctx = editor::signatureContext(text, cursor);
		if (!ctx.valid)
			return;
		if (!signatureCacheValid || ctx.name != signatureCacheName || ctx.argIndex != signatureCacheArgIndex) {
			signatureCacheResult = signatureProvider(ctx.name, ctx.argIndex);
			signatureCacheName = ctx.name;
			signatureCacheArgIndex = ctx.argIndex;
			signatureCacheValid = true;
		}
		if (!signatureCacheResult.empty()) {
			signatureText = signatureCacheResult;
			signatureVisible = true;
		}
	}

	bool goToDefinition() {
		int s = 0, e = 0;
		std::string w = editor::wordAt(text, cursor, &s, &e);
		if (w.empty() && cursor > 0)
			w = editor::wordAt(text, cursor - 1, &s, &e);
		if (w.empty())
			return false;
		for (const editor::SymbolInfo& sym : symbolsCached()) {
			if (sym.name == w) {
				goToLocation(sym.line, 1);
				return true;
			}
		}
		return false;
	}

	int renameSymbolAtCursor(const std::string& newName) {
		int s = 0, e = 0;
		std::string oldName = editor::wordAt(text, cursor, &s, &e);
		if (oldName.empty() && cursor > 0)
			oldName = editor::wordAt(text, cursor - 1, &s, &e);
		if (oldName.empty() || newName.empty())
			return 0;
		int count = 0;
		std::string result = editor::renameIdentifierText(text, oldName, newName, &count);
		if (count > 0) {
			int newCursor = std::max(0, std::min(cursor, (int) result.size()));
			int newSelection = std::max(0, std::min(selection, (int) result.size()));
			applyTextReplacement(result, newCursor, newSelection);
		}
		return count;
	}

	void onChange(const ChangeEvent& e) override {
		lineCache.update(text);
		lineCacheDirty = false;
		if (!searchQuery.empty())
			refreshSearch();
		if (onChangeCallback)
			onChangeCallback();
	}

	void resetHistory() {
		history.clear();
	}

	void resetView() {
		cursor = selection = 0;
		scrollLine = 0;
		scrollCol = 0;
		scrollAccum = 0.f;
		cursorVisiblePending = true;
		bracketCacheDirty = true;
		bracketCacheCursor = -1;
		bracketMatchA = -1;
		bracketMatchB = -1;
		signatureDirty = true;
		signatureCacheValid = false;
		cursorLineCacheValid = false;
		hideCompletion();
	}

	void setDiagnostics(const std::vector<editor::Diagnostic>& d) {
		diagnostics = d;
		diagnosticsRevision++;
		diagnosticsByLine.clear();
		for (const editor::Diagnostic& diag : diagnostics) {
			if (diag.line <= 0)
				continue;
			LineDiagnosticInfo& info = diagnosticsByLine[diag.line];
			bool isWarning = (diag.severity == editor::DiagnosticSeverity::Warning);
			if (!info.has || (info.warning && !isWarning)) {
				info.has = true;
				info.warning = isWarning;
			}
			int col = std::max(1, diag.column);
			if (info.column == 0 || col < info.column)
				info.column = col;
		}
	}

	bool canUndo() const {
		return history.canUndo();
	}

	bool canRedo() const {
		return history.canRedo();
	}

	void refreshSearch() {
		if (searchQuery.empty()) {
			searchMatches.clear();
			activeSearchIndex = -1;
			searchCacheValid = false;
			return;
		}
		ensureLineCache();
		unsigned long long rev = lineCache.revision();
		if (searchCacheValid && searchCachedRevision == rev &&
		    searchCachedQuery == searchQuery &&
		    searchCachedOptions.caseSensitive == searchOptions.caseSensitive &&
		    searchCachedOptions.wholeWord == searchOptions.wholeWord &&
		    searchCachedOptions.regex == searchOptions.regex) {
			if (activeSearchIndex >= (int) searchMatches.size())
				activeSearchIndex = searchMatches.empty() ? -1 : (int) searchMatches.size() - 1;
			return;
		}
		searchMatches = editor::findMatches(lineCache.source(), searchQuery, searchOptions);
		searchCachedQuery = searchQuery;
		searchCachedOptions = searchOptions;
		searchCachedRevision = rev;
		searchCacheValid = true;
		if (activeSearchIndex >= (int) searchMatches.size())
			activeSearchIndex = searchMatches.empty() ? -1 : (int) searchMatches.size() - 1;
	}

	void markChanged() {
		cursorVisiblePending = true;
		bracketCacheDirty = true;
		signatureDirty = true;
		ChangeEvent eChange;
		onChange(eChange);
		refreshSearch();
	}

	void undo() {
		if (!history.applyUndo(text, cursor, selection))
			return;
		hideCompletion();
		markChanged();
	}

	void redo() {
		if (!history.applyRedo(text, cursor, selection))
			return;
		hideCompletion();
		markChanged();
	}

	/** Replaces text as one undoable change, recording only the differing middle. */
	void applyTextReplacement(const std::string& newText, int newCursor, int newSelection) {
		if (newText == text) {
			cursor = std::max(0, std::min(newCursor, (int) text.size()));
			selection = std::max(0, std::min(newSelection, (int) text.size()));
			cursorVisiblePending = true;
			return;
		}
		int beforeCursor = cursor;
		int beforeSelection = selection;
		int oldLen = (int) text.size();
		int newLen = (int) newText.size();
		int prefix = 0;
		int maxPrefix = std::min(oldLen, newLen);
		while (prefix < maxPrefix && text[prefix] == newText[prefix])
			prefix++;
		int suffix = 0;
		int maxSuffix = maxPrefix - prefix;
		while (suffix < maxSuffix && text[oldLen - 1 - suffix] == newText[newLen - 1 - suffix])
			suffix++;
		editor::TextChange change;
		change.start = prefix;
		change.erased = text.substr(prefix, oldLen - prefix - suffix);
		change.inserted = newText.substr(prefix, newLen - prefix - suffix);
		text = newText;
		cursor = std::max(0, std::min(newCursor, (int) text.size()));
		selection = std::max(0, std::min(newSelection, (int) text.size()));
		change.cursorBefore = beforeCursor;
		change.selectionBefore = beforeSelection;
		change.cursorAfter = cursor;
		change.selectionAfter = selection;
		change.timestamp = nowSeconds();
		history.record(change, false);
		hideCompletion();
		markChanged();
	}

	void insertText(std::string newText) override {
		// Rack uses UNIX newlines. Match ui::TextField::insertText.
		newText.erase(std::remove(newText.begin(), newText.end(), '\r'), newText.end());

		int beforeCursor = keyEditContext ? keyCursorBefore : cursor;
		int beforeSelection = keyEditContext ? keySelectionBefore : selection;
		int start = std::min(cursor, selection);
		int end = std::max(cursor, selection);
		bool hadSelection = end > start;
		std::string erased = text.substr(start, end - start);

		if (!hadSelection && newText.empty())
			return;

		MonoTextField::insertText(newText);

		// If the insertion was a no-op, don't pollute the undo stack.
		if (hadSelection || erased != newText) {
			editor::TextChange change;
			change.start = start;
			change.erased = erased;
			change.inserted = newText;
			change.cursorBefore = beforeCursor;
			change.selectionBefore = beforeSelection;
			change.cursorAfter = cursor;
			change.selectionAfter = selection;
			change.timestamp = nowSeconds();
			history.record(change);
		}
		cursorVisiblePending = true;
		bracketCacheDirty = true;
		signatureDirty = true;
		ensureLineCache();
		refreshSearch();
	}

	void goToLocation(int line, int column) {
		int targetLine = std::max(0, line - 1);
		int targetCol = std::max(0, column - 1);
		ensureLineCache();
		int clampedLine = std::max(0, std::min(targetLine, lineCache.lineCount() - 1));
		int lineStart = lineCache.lineStart(clampedLine);
		const std::string& lineText = lineCache.line(clampedLine);
		int byteOffset = utf8ByteOfColumn(lineText, targetCol);
		int displayCol = editor::displayColumnOfByte(lineText, byteOffset);
		cursor = selection = std::min((int) text.size(), lineStart + byteOffset);
		bracketCacheDirty = true;
		signatureDirty = true;
		scrollLine = std::max(0, clampedLine - 2);
		scrollCol = std::max(0, displayCol - 8);
		cursorVisiblePending = true;
		hideCompletion();
	}

	void moveCursorByLines(int delta, bool select) {
		ensureLineCache();
		int line = 0, col = 0;
		cursorLineColumn(&line, &col);
		int targetLine = std::max(0, std::min(lineCache.lineCount() - 1, line + delta));
		const std::string& target = lineCache.line(targetLine);
		int byteOffset = editor::byteOfDisplayColumn(target, col);
		cursor = std::min((int) text.size(), lineCache.lineStart(targetLine) + byteOffset);
		if (!select)
			selection = cursor;
		bracketCacheDirty = true;
		signatureDirty = true;
		cursorVisiblePending = true;
	}

	void movePage(int direction, bool select) {
		int page = std::max(1, (int) std::floor((box.size.y - padding * 2.f - lineH) / lineH));
		moveCursorByLines(direction * page, select);
	}

	////////////////////////////////
	// Editing helpers
	////////////////////////////////

	void indentSelection() {
		int a = std::min(cursor, selection);
		int b = std::max(cursor, selection);
		int newA = a, newB = b;
		std::string result = editor::indentSelectionText(text, a, b, 2, &newA, &newB);
		applyTextReplacement(result, newB, newA);
	}

	void outdentSelection() {
		int a = std::min(cursor, selection);
		int b = std::max(cursor, selection);
		int newA = a, newB = b;
		std::string result = editor::outdentSelectionText(text, a, b, 2, &newA, &newB);
		applyTextReplacement(result, newB, newA);
	}

	void toggleComment() {
		int a = std::min(cursor, selection);
		int b = std::max(cursor, selection);
		int newA = a, newB = b;
		bool commented = false;
		std::string result = editor::toggleLineCommentText(text, a, b, 2, &newA, &newB, &commented);
		applyTextReplacement(result, newB, newA);
	}

	void formatDocument() {
		ensureLineCache();
		int line = lineCache.lineAt(cursor);
		int col = editor::displayColumnOfByte(lineCache.line(line), cursor - lineCache.lineStart(line));
		std::string result = editor::formatScriptText(text, 2);
		int pos = 0;
		int start = lineCache.lineStart(line);
		(void) start;
		// Preserve the logical line/column as closely as possible.
		int newStart = 0;
		for (int i = 0; i < line && i < lineCache.lineCount(); i++) {
			size_t nl = result.find('\n', (size_t) newStart);
			if (nl == std::string::npos) {
				newStart = (int) result.size();
				break;
			}
			newStart = (int) nl + 1;
		}
		size_t newEndPos = result.find('\n', (size_t) newStart);
		int newEnd = (newEndPos == std::string::npos) ? (int) result.size() : (int) newEndPos;
		std::string newLine = result.substr(newStart, newEnd - newStart);
		int byteOffset = editor::byteOfDisplayColumn(newLine, col);
		pos = std::min((int) result.size(), newStart + byteOffset);
		applyTextReplacement(result, pos, pos);
	}

	void autoIndentOnEnter() {
		std::string insertion = editor::autoIndentInsertion(text, cursor, 2);
		insertText(insertion);
	}

	////////////////////////////////
	// Completion
	////////////////////////////////

	void hideCompletion() {
		completionVisible = false;
		completionItems.clear();
		completionIndex = 0;
	}

	void requestCompletion(bool explicitTrigger) {
		if (!completionProvider) {
			hideCompletion();
			return;
		}
		editor::CompletionContext ctx = editor::completionContext(text, cursor);
		if (!explicitTrigger && !ctx.afterDot && ctx.prefix.empty()) {
			hideCompletion();
			return;
		}
		std::vector<editor::CompletionItem> items = completionProvider(ctx);
		editor::filterCompletionItems(items, ctx.prefix);
		if (items.empty()) {
			hideCompletion();
			return;
		}
		completionItems.swap(items);
		completionVisible = true;
		completionIndex = 0;
		completionReplaceStart = ctx.replaceStart;
		completionAfterDot = ctx.afterDot;
		completionQualifier = ctx.qualifier;
	}

	bool acceptCompletion() {
		if (!completionVisible || completionItems.empty())
			return false;
		if (completionIndex < 0 || completionIndex >= (int) completionItems.size())
			completionIndex = 0;
		editor::CompletionItem item = completionItems[completionIndex];
		std::string insert = item.insertText.empty() ? item.label : item.insertText;
		int marker = (int) insert.find("$0");
		std::string plainInsert = insert;
		if (marker >= 0)
			plainInsert.erase(marker, 2);
		int start = std::min(completionReplaceStart, cursor);
		int end = std::max(completionReplaceStart, cursor);
		// If the only suggestion just repeats what is already typed, close the
		// popup and let the key (Enter/Tab) behave normally.
		if (plainInsert == text.substr(start, end - start)) {
			hideCompletion();
			return false;
		}
		cursor = start;
		selection = end;
		insertText(plainInsert);
		if (marker >= 0) {
			cursor = selection = std::min((int) text.size(), start + marker);
		}
		hideCompletion();
		cursorVisiblePending = true;
		return true;
	}

	void insertSnippet(const std::string& snippet) {
		std::string insert = snippet;
		int marker = (int) insert.find("$0");
		if (marker >= 0)
			insert.erase(marker, 2);
		int start = std::min(cursor, selection);
		insertText(insert);
		if (marker >= 0)
			cursor = selection = std::min((int) text.size(), start + marker);
		cursorVisiblePending = true;
	}

	////////////////////////////////
	// Search / replace
	////////////////////////////////

	void setSearch(const std::string& query, const editor::SearchOptions& options) {
		searchQuery = query;
		searchOptions = options;
		refreshSearch();
	}

	void selectSearchMatch(int index) {
		if (index < 0 || index >= (int) searchMatches.size())
			return;
		activeSearchIndex = index;
		const editor::TextMatch& m = searchMatches[index];
		selection = m.start;
		cursor = m.start + m.length;
		cursorVisiblePending = true;
	}

	bool findNext(bool forward) {
		refreshSearch();
		if (searchMatches.empty())
			return false;
		int n = (int) searchMatches.size();
		int chosen = -1;
		if (forward) {
			for (int i = 0; i < n; i++) {
				if (searchMatches[i].start >= cursor) {
					chosen = i;
					break;
				}
			}
			if (chosen < 0)
				chosen = 0;
		}
		else {
			int limit = std::min(cursor, selection);
			for (int i = n - 1; i >= 0; i--) {
				if (searchMatches[i].start < limit) {
					chosen = i;
					break;
				}
			}
			if (chosen < 0)
				chosen = n - 1;
		}
		selectSearchMatch(chosen);
		return true;
	}

	bool replaceCurrent(const std::string& replacement) {
		refreshSearch();
		if (searchMatches.empty())
			return false;
		if (activeSearchIndex < 0 || activeSearchIndex >= (int) searchMatches.size())
			findNext(true);
		if (activeSearchIndex < 0 || activeSearchIndex >= (int) searchMatches.size())
			return false;
		const editor::TextMatch& m = searchMatches[activeSearchIndex];
		cursor = m.start + m.length;
		selection = m.start;
		insertText(replacement);
		findNext(true);
		return true;
	}

	int replaceAll(const std::string& replacement) {
		refreshSearch();
		int count = 0;
		std::string result = editor::replaceAllMatches(text, searchQuery, replacement, searchOptions, &count);
		if (count > 0) {
			int newCursor = std::min(cursor, (int) result.size());
			int newSelection = std::min(selection, (int) result.size());
			applyTextReplacement(result, newCursor, newSelection);
			refreshSearch();
		}
		return count;
	}

	////////////////////////////////
	// Mouse / events
	////////////////////////////////

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			hideCompletion();
			const float gutterW = 42.f;
			if (e.pos.x >= 0.f && e.pos.x < gutterW) {
				ensureLineCache();
				int line = scrollLine + (int) std::floor((e.pos.y - padding) / lineH);
				if (line >= 0 && line < std::max(1, lineCache.lineCount())) {
					int lineNum = line + 1;
					if (breakpoints.count(lineNum))
						breakpoints.erase(lineNum);
					else
						breakpoints.insert(lineNum);
				}
				e.consume(this);
				return;
			}
			if (e.mods & RACK_MOD_CTRL) {
				cursor = selection = getTextPosition(e.pos);
				bracketCacheDirty = true;
		signatureDirty = true;
				goToDefinition();
				e.consume(this);
				return;
			}
		}
		MonoTextField::onButton(e);
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT)
			bracketCacheDirty = true;
		signatureDirty = true;
	}

	void onDoubleClick(const DoubleClickEvent& e) override {
		if (!APP || !APP->scene)
			return;
		math::Vec pos = APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f)));
		int bytePos = getTextPosition(pos);
		int s = 0, end = 0;
		std::string w = editor::wordAt(text, bytePos, &s, &end);
		if (!w.empty()) {
			selection = s;
			cursor = end;
			bracketCacheDirty = true;
		signatureDirty = true;
			e.consume(this);
		}
	}

	void onHover(const HoverEvent& e) override {
		MonoTextField::onHover(e);
		hoverMousePos = e.pos;
		if (!hoverDocProvider) {
			hoverText.clear();
			hoverWordStart = -1;
			return;
		}
		int pos = getTextPosition(e.pos);
		int s = 0, end = 0;
		std::string w = editor::wordAt(text, pos, &s, &end);
		if (w.empty()) {
			hoverWord.clear();
			hoverWordStart = -1;
			hoverText.clear();
			return;
		}
		if (s != hoverWordStart || w != hoverWord) {
			hoverWord = w;
			hoverWordStart = s;
			hoverText = hoverDocProvider(w);
		}
	}

	void onSelectText(const SelectTextEvent& e) override {
		std::u32string s32(1, char32_t(e.codepoint));
		std::string s = string::UTF32toUTF8(s32);
		bool handled = false;
		if (s.size() == 1) {
			char c = s[0];
			auto closeFor = [](char ch) -> char {
				if (ch == '(')
					return ')';
				if (ch == '[')
					return ']';
				if (ch == '{')
					return '}';
				return 0;
			};
			char close = closeFor(c);
			bool quote = (c == '"' || c == '\'');
			if ((close || quote) && selection != cursor) {
				int start = std::min(cursor, selection);
				int end = std::max(cursor, selection);
				std::string selected = text.substr(start, end - start);
				std::string closing(1, quote ? c : close);
				std::string replacement = std::string(1, c) + selected + closing;
				applyTextReplacement(text.substr(0, start) + replacement + text.substr(end), start + 1, start + 1 + (int) selected.size());
				handled = true;
			}
			else if (close || quote) {
				char expected = quote ? c : close;
				if (cursor < (int) text.size() && text[cursor] == expected) {
					cursor++;
					selection = cursor;
				}
				else {
					insertText(std::string(1, c) + std::string(1, expected));
					cursor--;
					selection = cursor;
				}
				handled = true;
			}
			else if (c == ')' || c == ']' || c == '}') {
				if (cursor < (int) text.size() && text[cursor] == c) {
					cursor++;
					selection = cursor;
					handled = true;
				}
			}
		}
		if (!handled)
			insertText(s);
		e.consume(this);
		if (s == "." || (s.size() == 1 && (std::isalnum((unsigned char) s[0]) || s[0] == '_'))) {
			requestCompletion(false);
		}
		else if (!s.empty() && s != "@") {
			hideCompletion();
		}
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		bool pressed = (e.action == GLFW_PRESS || e.action == GLFW_REPEAT);
		if (pressed && completionVisible) {
			if (e.isKeyCommand(GLFW_KEY_UP)) {
				int n = (int) completionItems.size();
				if (n > 0)
					completionIndex = (completionIndex - 1 + n) % n;
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_DOWN)) {
				int n = (int) completionItems.size();
				if (n > 0)
					completionIndex = (completionIndex + 1) % n;
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER) || e.isKeyCommand(GLFW_KEY_TAB)) {
				if (acceptCompletion()) {
					e.consume(this);
					return;
				}
			}
			if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
				hideCompletion();
				e.consume(this);
				return;
			}
			// Any navigation/edit key invalidates the popup's replace range.
			if (e.isKeyCommand(GLFW_KEY_LEFT) || e.isKeyCommand(GLFW_KEY_RIGHT) ||
			    e.isKeyCommand(GLFW_KEY_HOME) || e.isKeyCommand(GLFW_KEY_END) ||
			    e.isKeyCommand(GLFW_KEY_UP) || e.isKeyCommand(GLFW_KEY_DOWN) ||
			    e.isKeyCommand(GLFW_KEY_BACKSPACE) || e.isKeyCommand(GLFW_KEY_DELETE) ||
			    e.isKeyCommand(GLFW_KEY_PAGE_UP) || e.isKeyCommand(GLFW_KEY_PAGE_DOWN)) {
				hideCompletion();
			}
		}
		if (pressed) {
			if (e.isKeyCommand(GLFW_KEY_SPACE, RACK_MOD_CTRL)) {
				requestCompletion(true);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_ENTER, RACK_MOD_CTRL) || e.isKeyCommand(GLFW_KEY_KP_ENTER, RACK_MOD_CTRL)) {
				if (onRun)
					onRun();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_S, RACK_MOD_CTRL)) {
				if (onSave)
					onSave();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL)) {
				undo();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
				redo();
				e.consume(this);
				return;
			}
#if !defined ARCH_MAC
			if (e.isKeyCommand(GLFW_KEY_Y, RACK_MOD_CTRL)) {
				redo();
				e.consume(this);
				return;
			}
#endif
			if (e.isKeyCommand(GLFW_KEY_F, RACK_MOD_CTRL)) {
				if (onFind)
					onFind();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_H, RACK_MOD_CTRL)) {
				if (onReplace)
					onReplace();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_G, RACK_MOD_CTRL)) {
				if (onGoToLine)
					onGoToLine();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_P, RACK_MOD_CTRL) || e.isKeyCommand(GLFW_KEY_P, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
				if (onPalette)
					onPalette();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_SLASH, RACK_MOD_CTRL)) {
				toggleComment();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
				if (onCheck)
					onCheck();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_F, GLFW_MOD_SHIFT | GLFW_MOD_ALT)) {
				if (onFormat)
					onFormat();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_F12)) {
				goToDefinition();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_F5)) {
				if (onDebugStart)
					onDebugStart();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_F5, GLFW_MOD_SHIFT)) {
				if (onDebugStop)
					onDebugStop();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_F10)) {
				if (onDebugStepOver)
					onDebugStepOver();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_F11)) {
				if (onDebugStepInto)
					onDebugStepInto();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_F11, GLFW_MOD_SHIFT)) {
				if (onDebugStepOut)
					onDebugStepOut();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_F9)) {
				ensureLineCache();
				int line = lineCache.lineAt(cursor) + 1;
				if (breakpoints.count(line))
					breakpoints.erase(line);
				else
					breakpoints.insert(line);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_EQUAL, RACK_MOD_CTRL) ||
			    e.isKeyCommand(GLFW_KEY_EQUAL, RACK_MOD_CTRL | GLFW_MOD_SHIFT) ||
			    e.isKeyCommand(GLFW_KEY_KP_ADD, RACK_MOD_CTRL)) {
				setFontSize(fontSize + 1.f);
				if (onFontSizeChanged)
					onFontSizeChanged(fontSize);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_MINUS, RACK_MOD_CTRL) || e.isKeyCommand(GLFW_KEY_KP_SUBTRACT, RACK_MOD_CTRL)) {
				setFontSize(fontSize - 1.f);
				if (onFontSizeChanged)
					onFontSizeChanged(fontSize);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_0, RACK_MOD_CTRL) || e.isKeyCommand(GLFW_KEY_KP_0, RACK_MOD_CTRL)) {
				setFontSize(12.5f);
				if (onFontSizeChanged)
					onFontSizeChanged(fontSize);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_TAB)) {
				if (selection != cursor)
					indentSelection();
				else
					insertText("  ");
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_TAB, GLFW_MOD_SHIFT)) {
				outdentSelection();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER)) {
				autoIndentOnEnter();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_PAGE_UP, GLFW_MOD_SHIFT)) {
				movePage(-1, true);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_PAGE_UP)) {
				movePage(-1, false);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_PAGE_DOWN, GLFW_MOD_SHIFT)) {
				movePage(1, true);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_PAGE_DOWN)) {
				movePage(1, false);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_UP, GLFW_MOD_SHIFT)) {
				moveCursorByLines(-1, true);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_DOWN, GLFW_MOD_SHIFT)) {
				moveCursorByLines(1, true);
				e.consume(this);
				return;
			}
		}

		// Let TextField handle ordinary editing keys, but remember the true
		// pre-key cursor/selection so undo restores it (backspace/delete move
		// the cursor before calling insertText).
		keyEditContext = true;
		keyCursorBefore = cursor;
		keySelectionBefore = selection;
		MonoTextField::onSelectKey(e);
		keyEditContext = false;

		if (e.isConsumed()) {
			cursorVisiblePending = true;
			bracketCacheDirty = true;
		signatureDirty = true;
			if (pressed) {
				// Editing via TextField (backspace/delete/paste) may change text.
				ensureLineCache();
				refreshSearch();
			}
			return;
		}

		if (!pressed)
			return;
		// Swallow application shortcuts while editing (undo patch, open patch,
		// new patch, quit, group...), except tab switching owned by the script panel.
		bool allowTabShortcut = false;
		for (int key = GLFW_KEY_1; key <= GLFW_KEY_3; key++) {
			if (e.isKeyCommand(key, RACK_MOD_CTRL))
				allowTabShortcut = true;
		}
		if (e.isKeyCommand(GLFW_KEY_J, RACK_MOD_CTRL | GLFW_MOD_SHIFT))
			allowTabShortcut = true;
		if (e.isKeyCommand(GLFW_KEY_GRAVE_ACCENT, RACK_MOD_CTRL))
			allowTabShortcut = true;
		if (!allowTabShortcut && (e.mods & RACK_MOD_CTRL))
			e.consume(this);
		else if (e.isKeyCommand(GLFW_KEY_F5) || e.isKeyCommand(GLFW_KEY_F6))
			e.consume(this);
	}

	void scrollByDelta(float deltaY) {
		if (deltaY == 0.f)
			return;
		// Follow ScrollWidget's wheel convention: the scroll offset moves by
		// -scrollDelta (pixel units, already normalized by Window), and positive
		// delta reveals earlier content.
		scrollAccum += deltaY;
		int lineDelta = (int) std::round(scrollAccum / std::max(1.f, lineH));
		if (lineDelta != 0) {
			scrollLine = std::max(0, scrollLine - lineDelta);
			scrollAccum -= lineDelta * lineH;
		}
		cursorVisiblePending = false;
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		scrollByDelta((float) e.scrollDelta.y);
		e.consume(this);
	}

	void ensureCursorVisible() {
		int line = 0;
		int col = 0;
		cursorLineColumn(&line, &col);
		int visible = std::max(1, (int) std::floor((box.size.y - padding * 2.f) / lineH));
		if (line < scrollLine)
			scrollLine = line;
		if (line >= scrollLine + visible)
			scrollLine = line - visible + 1;
		if (scrollLine < 0)
			scrollLine = 0;
		// horizontal scroll
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		int cols = std::max(1, (int) std::floor((box.size.x - padding * 2.f - 44.f) / std::max(1.f, charWidth(vg))));
		if (col < scrollCol)
			scrollCol = col;
		if (col >= scrollCol + cols)
			scrollCol = col - cols + 1;
		if (scrollCol < 0)
			scrollCol = 0;
	}

	static NVGcolor tokenColor(editor::TokenKind kind, const ScriptPalette& p) {
		bool hc = (settings::uiTheme == "hcdark");
		bool light = (settings::uiTheme == "light");
		if (light) {
			switch (kind) {
				case editor::TokenKind::Comment: return nvgRGB(0x6b, 0x73, 0x80);
				case editor::TokenKind::String: return nvgRGB(0x2e, 0x7d, 0x32);
				case editor::TokenKind::Keyword: return nvgRGB(0x8b, 0x3f, 0xa8);
				case editor::TokenKind::Type: return nvgRGB(0x1d, 0x6c, 0xa8);
				case editor::TokenKind::Builtin: return nvgRGB(0x9a, 0x62, 0x00);
				case editor::TokenKind::Number: return nvgRGB(0xa8, 0x54, 0x00);
				case editor::TokenKind::Preprocessor: return nvgRGB(0xa8, 0x2f, 0x5c);
				case editor::TokenKind::Punctuation: return nvgRGB(0x5f, 0x69, 0x78);
				default: return p.text;
			}
		}
		switch (kind) {
			case editor::TokenKind::Comment: return hc ? nvgRGB(0xc4, 0xd2, 0xe4) : nvgRGB(0x7d, 0x8a, 0x9e);
			case editor::TokenKind::String: return hc ? nvgRGB(0xb8, 0xff, 0x8a) : nvgRGB(0x9b, 0xd1, 0x7a);
			case editor::TokenKind::Keyword: return hc ? nvgRGB(0xff, 0xa6, 0xff) : nvgRGB(0xd5, 0x8c, 0xf0);
			case editor::TokenKind::Type: return hc ? nvgRGB(0x8c, 0xee, 0xff) : nvgRGB(0x6c, 0xc7, 0xf0);
			case editor::TokenKind::Builtin: return hc ? nvgRGB(0xff, 0xff, 0x66) : nvgRGB(0xff, 0xd7, 0x14);
			case editor::TokenKind::Number: return hc ? nvgRGB(0xff, 0xd8, 0x8a) : nvgRGB(0xf2, 0xb1, 0x20);
			case editor::TokenKind::Preprocessor: return hc ? nvgRGB(0xff, 0xc0, 0x80) : nvgRGB(0xf0, 0x8a, 0xa0);
			case editor::TokenKind::Punctuation: return hc ? nvgRGB(0xe6, 0xee, 0xf8) : nvgRGB(0x9a, 0xa6, 0xb8);
			default: return hc ? nvgRGB(0xff, 0xff, 0xff) : nvgRGB(0xdf, 0xe4, 0xec);
		}
	}

	void drawTooltip(NVGcontext* vg, float x, float y, float maxW, const std::string& text, const ScriptPalette& p) {
		if (text.empty())
			return;
		std::vector<std::string> lines;
		size_t start = 0;
		while (start <= text.size() && lines.size() < 5) {
			size_t nl = text.find('\n', start);
			if (nl == std::string::npos)
				nl = text.size();
			lines.push_back(text.substr(start, nl - start));
			if (nl == text.size())
				break;
			start = nl + 1;
		}
		float lineH2 = 15.5f;
		float w = maxW;
		float h = 10.f + lines.size() * lineH2;
		x = std::max(4.f, std::min(x, box.size.x - w - 4.f));
		if (y + h > box.size.y - 2.f)
			y = box.size.y - h - 2.f;
		if (y < 2.f)
			y = 2.f;
		drawRoundRect(vg, x, y, w, h, 5.f, p.panel, p.borderStrong, 1.f);
		for (size_t i = 0; i < lines.size(); i++) {
			drawText(vg, ellipsizeText(vg, lines[i], 10.5f, w - 16.f), x + 8.f, y + 5.f + i * lineH2 + lineH2 * 0.5f,
				10.5f, p.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		}
	}

	void drawCompletion(NVGcontext* vg, float charW, float textX, float topY, const ScriptPalette& p,
	                    int line, int col) {
		if (!completionVisible || completionItems.empty())
			return;
		int n = (int) completionItems.size();
		int maxRows = std::min(n, 8);
		int first = 0;
		if (completionIndex >= maxRows)
			first = completionIndex - maxRows + 1;
		float rowH = 20.f;
		float w = std::min(std::max(200.f, box.size.x - 24.f), 300.f);
		float cx = textX + col * charW;
		float cy = topY + (line - scrollLine) * lineH;
		float x = std::max(4.f, std::min(cx, box.size.x - w - 4.f));
		float h = maxRows * rowH + 8.f;
		float y = cy + lineH;
		if (y + h > box.size.y - 4.f)
			y = std::max(4.f, cy - h - 2.f);
		drawRoundRect(vg, x, y, w, h, 6.f, p.panel, p.borderStrong, 1.f);
		for (int r = 0; r < maxRows; r++) {
			int idx = first + r;
			const editor::CompletionItem& item = completionItems[idx];
			float rowY = y + 4.f + r * rowH + rowH * 0.5f;
			if (idx == completionIndex)
				drawRoundRect(vg, x + 3.f, rowY - rowH * 0.5f + 1.f, w - 6.f, rowH - 2.f, 4.f, p.accentSoft);
			NVGcolor color = p.text;
			if (item.kind == editor::CompletionKind::Keyword)
				color = tokenColor(editor::TokenKind::Keyword, p);
			else if (item.kind == editor::CompletionKind::Type)
				color = tokenColor(editor::TokenKind::Type, p);
			else if (item.kind == editor::CompletionKind::Function || item.kind == editor::CompletionKind::Method)
				color = tokenColor(editor::TokenKind::String, p);
			drawText(vg, ellipsizeText(vg, item.label, 11.5f, w - 20.f, 0, true), x + 10.f, rowY, 11.5f, color, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
			if (!item.detail.empty())
				drawText(vg, ellipsizeText(vg, item.detail, 10.f, w * 0.45f, 0, true), x + w - 10.f, rowY, 10.f, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, 0, true);
		}
		if (completionIndex >= 0 && completionIndex < n && !completionItems[completionIndex].documentation.empty()) {
			drawTooltip(vg, x, y + h + 2.f, w, completionItems[completionIndex].documentation, p);
		}
	}

	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		const ScriptPalette p = scriptPalette();
		drawRoundRect(vg, 0.5f, 0.5f, std::max(0.f, box.size.x - 1.f), std::max(0.f, box.size.y - 1.f), 6.f, p.lcd, p.separator, 1.f);
		ensureFonts(vg);
		int font = gFontMono >= 0 ? gFontMono : gFontRegular;
		if (font < 0)
			return;
		ensureLineCache();
		nvgSave(vg);
		nvgScissor(vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFontFaceId(vg, font);
		nvgFontSize(vg, fontSize);
		nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		float charW = charWidth(vg);
		float gutterW = 48.f;
		float textX = gutterW + padding - scrollCol * charW;
		float topY = padding;
		float contentH = box.size.y - padding * 2.f;
		int visibleLines = (int) std::floor(contentH / lineH) + 1;

		if (cursorVisiblePending) {
			ensureCursorVisible();
			cursorVisiblePending = false;
		}
		int totalLines = lineCache.lineCount();
		int maxScrollLine = std::max(0, totalLines - std::max(1, (int) std::floor(contentH / lineH)));
		scrollLine = math::clamp(scrollLine, 0, maxScrollLine);
		int maxCols = lineCache.maxColumns();
		int visibleCols = std::max(1, (int) std::floor((box.size.x - gutterW - padding) / charW));
		scrollCol = math::clamp(scrollCol, 0, std::max(0, maxCols - visibleCols + 2));

		int selBegin = std::min(cursor, selection);
		int selEnd = std::max(cursor, selection);
		bool hasSel = (this == APP->event->selectedWidget) && selEnd > selBegin;

		// gutter background
		drawRoundRect(vg, 1.f, 1.f, gutterW - 1.f, std::max(0.f, box.size.y - 2.f), 0.f, alpha(p.bg, 0.55f));
		drawLine(vg, gutterW, 1.f, gutterW, box.size.y - 1.f, p.separator);

		int firstLine = scrollLine;
		int lastLine = std::min(totalLines - 1, scrollLine + visibleLines);

		// Bracket matching (cached per cursor/text change).
		if (bracketCacheDirty || bracketCacheCursor != cursor) {
			bracketCacheDirty = false;
			bracketCacheCursor = cursor;
			bracketMatchA = -1;
			bracketMatchB = -1;
			if (cursor == selection) {
				int probe = -1;
				if (cursor < (int) text.size() && strchr("()[]{}", text[cursor]))
					probe = cursor;
				else if (cursor > 0 && strchr("()[]{}", text[cursor - 1]))
					probe = cursor - 1;
				if (probe >= 0) {
					int match = editor::findMatchingBracket(lineCache, probe);
					if (match >= 0) {
						bracketMatchA = probe;
						bracketMatchB = match;
					}
				}
			}
		}
		int currentLine = 0, currentCol = 0;
		cursorLineColumn(&currentLine, &currentCol);
		if (signatureDirty)
			updateSignatureHelp();
		int bracketPosA = bracketMatchA;
		int bracketPosB = bracketMatchB;

		int searchHint = 0;
		for (int li = firstLine; li <= lastLine; li++) {
			float lineTop = topY + (li - scrollLine) * lineH;
			float y = lineTop + lineH * 0.5f;
			const std::string& line = lineCache.line(li);
			int lineStart = lineCache.lineStart(li);

			bool lineDiagWarning = false;
			int lineDiagColumn = 0;
			bool lineHasDiag = lineDiagnostic(li + 1, &lineDiagWarning, &lineDiagColumn);
			if (li == currentLine && this == APP->event->selectedWidget) {
				nvgBeginPath(vg);
				nvgRect(vg, gutterW, lineTop + 1.f, box.size.x - gutterW, lineH - 1.f);
				nvgFillColor(vg, alpha(p.accent, 0.045f));
				nvgFill(vg);
			}
			if (debugLine == li + 1) {
				nvgBeginPath(vg);
				nvgRect(vg, gutterW, lineTop + 1.f, box.size.x - gutterW, lineH - 1.f);
				nvgFillColor(vg, alpha(p.warning, 0.20f));
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgMoveTo(vg, 10.f, lineTop + 3.5f);
				nvgLineTo(vg, 17.f, lineTop + lineH * 0.5f);
				nvgLineTo(vg, 10.f, lineTop + lineH - 3.5f);
				nvgClosePath(vg);
				nvgFillColor(vg, p.warning);
				nvgFill(vg);
			}
			if (lineHasDiag) {
				NVGcolor dc = lineDiagWarning ? p.warning : p.danger;
				nvgBeginPath(vg);
				nvgRect(vg, gutterW, lineTop + 1.f, box.size.x - gutterW, lineH - 1.f);
				nvgFillColor(vg, alpha(dc, 0.10f));
				nvgFill(vg);
			}
			// Search match highlights (matches are sorted by start offset).
			int lineStop = lineStart + (int) line.size();
			while (searchHint < (int) searchMatches.size() &&
			       searchMatches[searchHint].start + searchMatches[searchHint].length < lineStart)
				searchHint++;
			for (int mi = searchHint; mi < (int) searchMatches.size(); mi++) {
				const editor::TextMatch& m = searchMatches[mi];
				int mStart = m.start, mEnd = m.start + m.length;
				if (mStart > lineStop)
					break;
				int a = std::max(mStart, lineStart);
				int b = std::min(mEnd, lineStop);
				if (b <= a)
					continue;
				int colA = editor::displayColumnOfByte(line, a - lineStart);
				int colB = editor::displayColumnOfByte(line, b - lineStart);
				nvgBeginPath(vg);
				nvgRect(vg, textX + colA * charW, lineTop + 1.f, (colB - colA) * charW, lineH - 1.f);
				if (mi == activeSearchIndex)
					nvgFillColor(vg, alpha(p.warning, 0.42f));
				else
					nvgFillColor(vg, alpha(p.warning, 0.20f));
				nvgFill(vg);
			}

			// breakpoint dot in gutter
			if (breakpoints.count(li + 1)) {
				nvgBeginPath(vg);
				nvgCircle(vg, 8.f, y, 3.f);
				nvgFillColor(vg, p.danger);
				nvgFill(vg);
			}

			// line number
			NVGcolor numColor = lineHasDiag ? (lineDiagWarning ? p.warning : p.danger) : alpha(p.muted, 0.72f);
			nvgFillColor(vg, numColor);
			char numBuf[16];
			std::snprintf(numBuf, sizeof(numBuf), "%d", li + 1);
			nvgTextAlign(vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
			nvgText(vg, gutterW - 7.f, y, numBuf, NULL);

			// selection background
			if (hasSel) {
				int a = std::max(selBegin, lineStart);
				int b = std::min(selEnd, lineStart + (int) line.size());
				if (b > a) {
					int colA = editor::displayColumnOfByte(line, a - lineStart);
					int colB = editor::displayColumnOfByte(line, b - lineStart);
					float sx = textX + colA * charW;
					float sw = (colB - colA) * charW;
					nvgBeginPath(vg);
					nvgRect(vg, sx, lineTop + 1.f, sw, lineH - 1.f);
					nvgFillColor(vg, alpha(p.accent, 0.24f));
					nvgFill(vg);
				}
			}

			// bracket match highlight
			auto drawBracketHighlight = [&](int bytePos) {
				if (bytePos < lineStart || bytePos > lineStart + (int) line.size())
					return;
				int c = editor::displayColumnOfByte(line, bytePos - lineStart);
				nvgBeginPath(vg);
				nvgRect(vg, textX + c * charW - 1.f, lineTop + 1.f, charW + 2.f, lineH - 1.f);
				nvgFillColor(vg, alpha(p.accent, 0.22f));
				nvgFill(vg);
			};
			if (bracketPosA >= 0)
				drawBracketHighlight(bracketPosA);
			if (bracketPosB >= 0)
				drawBracketHighlight(bracketPosB);

			// Syntax-highlighted tokens from cache.
			nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
			const char* lineData = line.c_str();
			for (const editor::Token& tok : lineCache.lineTokens(li)) {
				int len = tok.end - tok.start;
				if (len <= 0)
					continue;
				// Whitespace tokens carry indentation (including tabs): nothing to draw.
				bool whitespaceOnly = true;
				for (int k = tok.start; k < tok.end; k++) {
					if (lineData[k] != ' ' && lineData[k] != '\t') {
						whitespaceOnly = false;
						break;
					}
				}
				if (whitespaceOnly)
					continue;
				std::string tokText = line.substr(tok.start, len);
				if (tokText.find('\t') != std::string::npos)
					tokText = editor::expandTabs(tokText, tok.startCol);
				nvgFillColor(vg, tokenColor(tok.kind, p));
				nvgText(vg, textX + tok.startCol * charW, y, tokText.c_str(), NULL);
			}
			if (lineHasDiag) {
				int cols = editor::displayColumns(line);
				int sourceCols = utf8ColumnOfByte(line, (int) line.size());
				int diagByte = utf8ByteOfColumn(line, math::clamp(lineDiagColumn - 1, 0, sourceCols));
				int startCol = math::clamp(editor::displayColumnOfByte(line, diagByte), 0, cols);
				float ux = textX + startCol * charW;
				float uw = std::max(charW, (cols - startCol) * charW);
				nvgBeginPath(vg);
				nvgRect(vg, ux, lineTop + lineH - 2.5f, uw, 1.5f);
				nvgFillColor(vg, alpha(lineDiagWarning ? p.warning : p.danger, 0.9f));
				nvgFill(vg);
			}
		}
		// caret
		if (this == APP->event->selectedWidget) {
			if (currentLine >= scrollLine && currentLine < scrollLine + visibleLines) {
				float cx = textX + currentCol * charW;
				float cy = topY + (currentLine - scrollLine) * lineH;
				nvgBeginPath(vg);
				nvgRect(vg, cx, cy + 1.f, 1.5f, lineH - 2.f);
				nvgFillColor(vg, p.accent);
				nvgFill(vg);
			}
		}
		nvgRestore(vg);

		// Popups are drawn unclipped within the widget box.
		if (completionVisible)
			drawCompletion(vg, charW, textX, topY, p, currentLine, currentCol);
		else if (signatureVisible && !signatureText.empty()) {
			float sx = textX + currentCol * charW;
			float sy = topY + (currentLine - scrollLine) * lineH + lineH + 2.f;
			drawTooltip(vg, sx, sy, std::min(360.f, std::max(140.f, box.size.x - 16.f)), signatureText, p);
		}
		else if (!hoverText.empty() && APP && APP->event && APP->event->hoveredWidget == this) {
			float tx = hoverMousePos.x + 12.f;
			float ty = hoverMousePos.y + 16.f;
			drawTooltip(vg, tx, ty, std::min(300.f, std::max(120.f, box.size.x - 16.f)), hoverText, p);
		}
	}

	int getTextPosition(math::Vec mousePos) override {
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		ensureFonts(vg);
		float charW = charWidth(vg);
		float gutterW = 48.f;
		float textX = gutterW + padding - scrollCol * charW;
		float topY = padding;
		int line = scrollLine + (int) std::floor((mousePos.y - topY) / lineH);
		if (line < 0)
			line = 0;
		int col = (int) std::round((mousePos.x - textX) / charW);
		if (col < 0)
			col = 0;
		ensureLineCache();
		if (line >= lineCache.lineCount())
			return (int) text.size();
		const std::string& lineText = lineCache.line(line);
		int lineStart = lineCache.lineStart(line);
		int byteOffset = editor::byteOfDisplayColumn(lineText, col);
		return std::min((int) text.size(), lineStart + byteOffset);
	}
};


////////////////////
// ScriptPanel
////////////////////


static bool isDangerColor(NVGcolor c) {
	const NVGcolor d = theme::palette().danger;
	return std::fabs(c.r - d.r) < 0.02f && std::fabs(c.g - d.g) < 0.02f && std::fabs(c.b - d.b) < 0.02f;
}


struct LogLine {
	std::string text;
	NVGcolor color;
	/** 1-based source location when this log line is clickable, 0 otherwise. */
	int line;
	int column;
	/** Monotonic sequence used by the console wrap cache to track trimming. */
	unsigned long long seq;

	LogLine() : line(0), column(0), seq(0) {}
	LogLine(const std::string& text, NVGcolor color) : text(text), color(color), line(0), column(0), seq(0) {}
};


struct ConsoleRow {
	std::string text;
	NVGcolor color;
	int linkLine = 0;
	int linkColumn = 0;
	unsigned long long entrySeq = 0;
};


/** Bounded console log: deque ring semantics with sequence numbers for incremental wrapping. */
struct ConsoleLog {
	std::deque<LogLine> lines;
	size_t totalBytes = 0;
	int errorCount = 0;
	unsigned long long nextSeq = 1;
	unsigned long long revision = 0;
	static const size_t kMaxEntries = 3000;
	static const size_t kMaxBytes = 512 * 1024;
	static const size_t kMaxEntryBytes = 32 * 1024;

	unsigned long long frontSeq() const {
		return lines.empty() ? nextSeq : lines.front().seq;
	}

	void push_back(const LogLine& line) {
		LogLine entry = line;
		append(std::move(entry));
	}

	void push_back(LogLine&& line) {
		append(std::move(line));
	}

	void append(LogLine entry) {
		if (entry.text.size() > kMaxEntryBytes) {
			size_t cut = kMaxEntryBytes - 3;
			while (cut > 0 && ((unsigned char) entry.text[cut] & 0xC0) == 0x80)
				cut--;
			entry.text.resize(cut);
			entry.text += "…";
		}
		entry.seq = nextSeq++;
		totalBytes += entry.text.size();
		if (isDangerColor(entry.color))
			errorCount++;
		lines.push_back(std::move(entry));
		while (lines.size() > kMaxEntries || (totalBytes > kMaxBytes && lines.size() > 1)) {
			totalBytes -= lines.front().text.size();
			if (isDangerColor(lines.front().color))
				errorCount = std::max(0, errorCount - 1);
			lines.pop_front();
		}
		revision++;
	}

	void clear() {
		lines.clear();
		totalBytes = 0;
		errorCount = 0;
		revision++;
	}

	size_t size() const { return lines.size(); }
	bool empty() const { return lines.empty(); }
	LogLine& operator[](size_t i) { return lines[i]; }
	const LogLine& operator[](size_t i) const { return lines[i]; }
};


enum class HitAction : unsigned char {
	None,
	Tab,
	ClosePanel,
	PaletteRow,
	ConsoleCopySelection,
	ConsoleClear,
	ConsoleFilterAll,
	ConsoleFilterErrors,
	EditorRun,
	EditorSave,
	EditorReload,
	EditorNew,
	EditorCopy,
	EditorPaste,
	EditorCheck,
	EditorToggleConsole,
	EditorOpenConsole,
	EditorContextBack,
	EditorWelcomeTools,
	EditorWelcomeNew,
	EditorSyncPatch,
	SwitchBuffer,
	CloseBuffer,
	NewBuffer,
	FindToggleCase,
	FindToggleWord,
	FindToggleRegex,
	FindPrev,
	FindNext,
	FindClose,
	FindReplace,
	FindReplaceAll,
	DiagnosticJumpCurrent,
	DiagnosticToggleProblems,
	DiagnosticJumpRow,
	DebugContinue,
	DebugStepOver,
	DebugStepInto,
	DebugStepOut,
	DebugStop,
	StatusJumpDiagnostic,
	ToolsOpen,
	ToolsRun,
	ToolsUse,
	ToolsToggleFavorite,
	ToolsMenuToggle,
	ToolsMenuClose,
	ToolsFilterFavorites,
	ToolsNew,
	ToolsImport,
	ToolsExport,
	ToolsRename,
	ToolsDuplicate,
	ToolsDelete,
	ToolsReveal,
	ToolsEditDescription,
	ToolsEditTags,
	ToolsUsePresentation,
	LibSelectRow,
	LibOpenRow,
	PatchToggleActive,
	PatchToggleAutorun,
	PatchSync,
	PatchOpenAttached,
	PatchSaveCopyAsTool,
	PatchDetach,
	PatchAddTool,
	PatchPresentationOpen,
	PatchPresentationToggle,
	PatchPresentationClear,
	PatchPresentationDesigner,
	PatchGroupOpen,
	PatchGroupClear,
	PatchGroupDesigner,
};


struct Hit {
	math::Rect rect;
	HitAction action = HitAction::None;
	HitAction doubleAction = HitAction::None;
	int arg = 0;
	int64_t data = 0;
	bool enabled = true;
};


struct LibItem {
	std::string name;
	std::string description;
	std::string tags;
	std::string userPath;
	bool builtin = false;
	bool attached = false;
	bool enabled = false;
	bool autorun = false;
	bool favorite = false;
	bool hasOnTick = false;
	bool hasBuildPanel = false;
	bool userFileExists = false;
	bool sourceDiffers = false;
	bool inPatch = false;
	bool patchEnabled = false;
	bool patchAutorun = false;
	double modified = 0.0;
};


struct LibRow {
	int item;
	bool header;
	std::string label;
};


static const float kToolbarMargin = 12.f;
static const float kToolbarGap = 6.f;


struct ToolbarButtonSpec {
	const char* key;
	const char* icon;
};


static float toolbarButtonWidth(NVGcontext* vg, const std::string& label, bool hasIcon) {
	return std::max(52.f, measureText(vg, label, 12.f, 1) + (hasIcon ? 40.f : 28.f));
}


/** Lays buttons out left-to-right, wrapping to a new row when the localized labels do not fit. */
static std::vector<math::Rect> layoutToolbarButtons(NVGcontext* vg, float panelWidth, float startX, float startY,
                                                     float buttonH, const ToolbarButtonSpec* specs, int count,
                                                     float* bottomOut) {
	panelWidth = std::max(panelWidth, 160.f);
	const float maxRight = panelWidth - kToolbarMargin;
	float rowStart = std::min(startX, maxRight);
	float x = rowStart;
	float y = startY;
	std::vector<math::Rect> rects;
	for (int i = 0; i < count; i++) {
		std::string label = tr(specs[i].key);
		bool hasIcon = specs[i].icon && *specs[i].icon;
		float w = toolbarButtonWidth(vg, label, hasIcon);
		float maxW = std::max(32.f, panelWidth - kToolbarMargin * 2.f);
		if (w > maxW)
			w = maxW;
		if (x + w > maxRight && x > kToolbarMargin + 0.5f) {
			rowStart = kToolbarMargin;
			x = rowStart;
			y += buttonH + kToolbarGap;
		}
		if (x + w > maxRight)
			w = std::max(24.f, maxRight - x);
		rects.push_back(math::Rect(x, y, w, buttonH));
		x += w + kToolbarGap;
	}
	if (bottomOut)
		*bottomOut = count > 0 ? (y + buttonH) : startY;
	return rects;
}


struct EditorToolbarLayout {
	std::vector<math::Rect> buttons;
	std::vector<HitAction> actions;
	math::Rect name;
	float bottom = 0.f;
};


static void editorToolbarSpecs(bool panelMode, std::vector<ToolbarButtonSpec>& specs, std::vector<HitAction>& actions) {
	specs.clear();
	actions.clear();
	specs.push_back({"Script.run", "play"});
	actions.push_back(HitAction::EditorRun);
	if (!panelMode) {
		specs.push_back({"Script.save", "save"});
		actions.push_back(HitAction::EditorSave);
	}
	specs.push_back({"Script.reload", "refresh-cw"});
	actions.push_back(HitAction::EditorReload);
	if (!panelMode) {
		specs.push_back({"Script.new", "file-plus"});
		actions.push_back(HitAction::EditorNew);
	}
	specs.push_back({"Script.copy", "copy"});
	actions.push_back(HitAction::EditorCopy);
	specs.push_back({"Script.paste", "clipboard-paste"});
	actions.push_back(HitAction::EditorPaste);
	specs.push_back({"Script.check", "check"});
	actions.push_back(HitAction::EditorCheck);
	specs.push_back({"Script.splitConsole", "terminal"});
	actions.push_back(HitAction::EditorToggleConsole);
	if (panelMode) {
		// Use the clearer "Apply panel script" label for the primary action.
		specs[0].key = "Script.applyPanel";
	}
}


static EditorToolbarLayout layoutEditorToolbar(NVGcontext* vg, float panelWidth, float startY, float buttonH,
                                                const std::vector<ToolbarButtonSpec>& specs,
                                                const std::vector<HitAction>& actions, bool panelMode) {
	panelWidth = std::max(panelWidth, 160.f);
	float bottom = startY;
	EditorToolbarLayout layout;
	layout.actions = actions;
	layout.buttons = layoutToolbarButtons(vg, panelWidth, kToolbarMargin, startY, buttonH,
		specs.empty() ? NULL : specs.data(), (int) specs.size(), &bottom);
	float firstRowRight = kToolbarMargin;
	for (const math::Rect& r : layout.buttons) {
		if (std::fabs(r.pos.y - startY) < 0.5f)
			firstRowRight = std::max(firstRowRight, r.pos.x + r.size.x);
	}
	layout.bottom = bottom;
	if (panelMode)
		return layout;
	float avail = panelWidth - kToolbarMargin - (firstRowRight + kToolbarGap);
	float maxNameW = std::min(220.f, std::max(120.f, panelWidth - kToolbarMargin * 2.f));
	if (avail >= 120.f) {
		float w = std::min(220.f, avail);
		layout.name = math::Rect(panelWidth - kToolbarMargin - w, startY, w, buttonH);
		layout.bottom = std::max(bottom, startY + buttonH);
	}
	else {
		float y = bottom + kToolbarGap;
		layout.name = math::Rect(panelWidth - kToolbarMargin - maxNameW, y, maxNameW, buttonH);
		layout.bottom = y + buttonH;
	}
	return layout;
}


struct FindBarLayout {
	math::Rect find;
	math::Rect replace;
	math::Rect toggleCase;
	math::Rect toggleWord;
	math::Rect toggleRegex;
	math::Rect prev;
	math::Rect next;
	math::Rect close;
	math::Rect replaceBtn;
	math::Rect replaceAllBtn;
	float top = 0.f;
	float bottom = 0.f;
};


static FindBarLayout layoutFindBar(float panelWidth, float top, bool replaceVisible) {
	FindBarLayout l;
	l.top = top;
	const float margin = 12.f;
	const float h = 30.f;
	const float gap = 6.f;
	const float btn = 30.f;
	const float rightBlock = btn * 6.f + gap * 5.f; // toggle x3 + prev/next + close
	float x = panelWidth - margin - rightBlock;
	float fieldW = std::max(40.f, x - margin - gap);
	l.find = math::Rect(margin, top, fieldW, h);
	float bx = x;
	l.toggleCase = math::Rect(bx, top, btn, h); bx += btn + gap;
	l.toggleWord = math::Rect(bx, top, btn, h); bx += btn + gap;
	l.toggleRegex = math::Rect(bx, top, btn, h); bx += btn + gap;
	l.prev = math::Rect(bx, top, btn, h); bx += btn + gap;
	l.next = math::Rect(bx, top, btn, h); bx += btn + gap;
	l.close = math::Rect(bx, top, btn, h);
	float bottom = top + h;
	if (replaceVisible) {
		float ry = top + h + gap;
		float replaceBtnW = 82.f;
		float replaceAllW = 98.f;
		float bx2 = panelWidth - margin - (replaceBtnW + gap + replaceAllW);
		float rw = std::max(40.f, bx2 - margin - gap);
		l.replace = math::Rect(margin, ry, rw, h);
		l.replaceBtn = math::Rect(bx2, ry, replaceBtnW, h);
		l.replaceAllBtn = math::Rect(bx2 + replaceBtnW + gap, ry, replaceAllW, h);
		bottom = ry + h;
	}
	l.bottom = bottom;
	return l;
}


struct BufferTabLayout {
	std::vector<math::Rect> tabs;
	std::vector<math::Rect> closes;
	math::Rect add;
	float top = 0.f;
	float bottom = 0.f;
};


static BufferTabLayout layoutBufferTabs(float panelWidth, float top, int count) {
	BufferTabLayout l;
	l.top = top;
	const float margin = 12.f;
	const float h = 28.f;
	const float gap = 6.f;
	const float addW = 30.f;
	float avail = std::max(60.f, panelWidth - margin * 2.f - addW - gap);
	if (count <= 0)
		count = 1;
	float totalGaps = gap * (count - 1);
	float w = std::min(180.f, std::max(56.f, (avail - totalGaps) / count));
	float totalW = w * count + totalGaps;
	if (totalW > avail) {
		w = std::max(30.f, (avail - totalGaps) / count);
		totalW = w * count + totalGaps;
	}
	float x = margin;
	for (int i = 0; i < count; i++) {
		math::Rect r(x, top, w, h);
		l.tabs.push_back(r);
		l.closes.push_back(math::Rect(x + w - 22.f, top + 4.f, 20.f, 20.f));
		x += w + gap;
	}
	l.add = math::Rect(panelWidth - margin - addW, top, addW, h);
	l.bottom = top + h;
	return l;
}


static math::Rect paletteFieldRect(float panelWidth, float headerH) {
	float w = std::min(520.f, std::max(200.f, panelWidth - 48.f));
	return math::Rect((panelWidth - w) * 0.5f, headerH + 16.f, w, 34.f);
}


struct ToolsPageLayout {
	math::Rect search;
	float toolbarTop = 0.f;
	float toolbarBottom = 0.f;
	float listTop = 0.f;
};


static ToolsPageLayout computeToolsPageLayout(float panelWidth, float headerH) {
	ToolsPageLayout l;
	const float margin = 12.f;
	const float rowH = 30.f;
	l.toolbarTop = headerH + 10.f;
	if (panelWidth >= 760.f) {
		l.search = math::Rect(panelWidth - margin - 220.f, l.toolbarTop, 220.f, rowH);
		l.toolbarBottom = l.toolbarTop + rowH;
	}
	else {
		l.toolbarBottom = l.toolbarTop + rowH + 8.f;
		l.search = math::Rect(margin, l.toolbarBottom, std::max(80.f, panelWidth - margin * 2.f), rowH);
		l.toolbarBottom += rowH;
	}
	l.listTop = l.toolbarBottom + 10.f;
	return l;
}


struct ConsolePaneLayout {
	math::Rect output;
	math::Rect input;
	float promptX = 0.f;
	float footerMidY = 0.f;
	float margin = 12.f;
	float inputH = 34.f;
	float padX = 12.f;
	float padY = 8.f;
};


static ConsolePaneLayout computeConsolePaneLayout(const math::Rect& pane, bool split) {
	ConsolePaneLayout l;
	l.margin = 12.f;
	l.inputH = 34.f;
	const float footerH = 22.f;
	const float topGap = 28.f;
	float inputY = pane.pos.y + pane.size.y - l.margin - footerH - 8.f - l.inputH;
	l.output = math::Rect(pane.pos.x + l.margin, pane.pos.y + topGap,
		std::max(0.f, pane.size.x - l.margin * 2.f), std::max(20.f, inputY - 12.f - (pane.pos.y + topGap)));
	l.input = math::Rect(pane.pos.x + l.margin + 24.f, inputY,
		std::max(40.f, pane.size.x - l.margin * 2.f - 24.f), l.inputH);
	l.promptX = pane.pos.x + l.margin + 6.f;
	l.footerMidY = pane.pos.y + pane.size.y - l.margin - footerH * 0.5f;
	return l;
}


struct EditorSplitLayout {
	bool active = false;
	bool horizontal = true;
	math::Rect editor;
	math::Rect console;
	math::Rect divider;
	float available = 0.f;
};


static EditorSplitLayout computeEditorSplitLayout(const math::Rect& body, bool split, float ratio) {
	EditorSplitLayout l;
	if (!split || body.size.x < 580.f || body.size.y < 110.f) {
		l.editor = body;
		return l;
	}
	l.active = true;
	l.horizontal = true;
	const float dividerW = 12.f;
	float usable = body.size.x - dividerW;
	const float minEditor = 320.f;
	const float minConsole = 240.f;
	if (usable < minEditor + minConsole) {
		l.editor = body;
		return l;
	}
	float editorW = math::clamp(usable * math::clamp(ratio, 0.30f, 0.80f), minEditor, usable - minConsole);
	l.editor = math::Rect(body.pos.x, body.pos.y, editorW, body.size.y);
	l.divider = math::Rect(body.pos.x + editorW, body.pos.y, dividerW, body.size.y);
	l.console = math::Rect(body.pos.x + editorW + dividerW, body.pos.y, usable - editorW, body.size.y);
	l.available = usable;
	return l;
}


} // anonymous namespace


struct PaletteRow {
	std::string label;
	std::string detail;
	std::function<void()> action;
};


struct ApiEntry {
	std::string kind;
	std::string category;
	std::string name;
	std::string signature;
	std::string description;
	std::string searchKey;
};


struct EditorBuffer {
	std::string editorName = "untitled.as";
	std::string nameField = "untitled.as";
	int panelEditKind = 0;
	int64_t panelEditSubpatchId = 0;
	std::string panelEditName;
	std::string baseline;
	std::string text;
	int cursor = 0;
	int selection = 0;
	int scrollLine = 0;
	int scrollCol = 0;
	editor::UndoHistory history;
	std::vector<editor::Diagnostic> diagnostics;
	std::set<int> breakpoints;
	bool dirty = false;
	double dirtyAt = 0.0;
	std::string status;
	bool statusError = false;
	unsigned long long cachedTextRevision = 0;
	unsigned long long cachedHistoryRevision = 0;
	unsigned long long cachedDiagnosticsRevision = 0;
	bool snapshotValid = false;
};


struct ScriptPanel::Internal {
	int tab = 0;
	std::vector<EditorBuffer> buffers;
	int activeBuffer = -1;
	ConsoleInput* consoleInput = NULL;
	CodeEditor* editor = NULL;
	MonoTextField* nameField = NULL;
	SearchField* findField = NULL;
	SearchField* replaceField = NULL;
	bool findVisible = false;
	bool replaceVisible = false;
	bool findCaseSensitive = false;
	bool findWholeWord = false;
	bool findRegex = false;
	SearchField* paletteField = NULL;
	bool paletteVisible = false;
	std::vector<PaletteRow> paletteRows;
	int paletteIndex = 0;
	bool problemsExpanded = false;
	bool debugActive = false;
	int debugLine = 0;
	std::string debugInfo;
	int debugInfoLines = 0;
	size_t debugOutputLen = 0;

	ConsoleLog log;
	bool consoleErrorsOnly = false;
	bool consoleRowsErrorsOnly = false;
	bool consoleAutoScrollError = false;
	int logScroll = 0;
	std::vector<std::string> history;
	int historyPos = -1;

	std::string editorName = "untitled.as";
	bool editorDirty = false;
	bool loadingEditor = false;
	std::string editorBaseline; // source last loaded/synced into the editor
	bool autoBindSuppressed = false; // user explicitly chose New: don't auto-load a script
	double lastSourceCheck = -1.0;
	// When non-zero, the editor edits an inline panel/presentation script instead of a repo file.
	int panelEditKind = 0; // 0 = script file, 1 = presentation, 2 = group panel
	int64_t panelEditSubpatchId = 0;
	std::string panelEditName;
	std::string status;
	bool statusError = false;

	std::vector<LibItem> lib;
	int libSel = -1;
	int libScroll = 0;
	int libVisibleRows = 8;
	bool ensureLibVisible = false;
	bool libLoaded = false;
	std::string libSearch;
	bool libFavoritesOnly = false;
	bool toolsMenuOpen = false;
	math::Rect toolsMenuAnchor;
	SearchField* libSearchField = NULL;
	int patchScroll = 0;
	int patchMaxScroll = 0;
	int patchVisibleRows = 8;

	std::vector<ApiEntry> apiEntries;
	std::unordered_map<std::string, std::vector<int>> apiByName;
	std::unordered_map<std::string, std::vector<int>> apiByCategory;
	std::vector<int> apiTypeEntries;
	std::vector<int> apiGlobalEntries;
	bool apiIndexLoaded = false;
	Document* apiIndexDoc = NULL;

	// Polling state for externally modified script files.
	double polledMtime = -1.0;
	long long polledSize = -1;
	std::string polledScriptName;
	bool wasVisible = false;

	int consolePageLines = 8;
	std::deque<ConsoleRow> consoleRows;
	unsigned long long consoleWrapRevision = (unsigned long long) -1;
	int consoleWrapColsCached = -1;
	unsigned long long consoleWrappedThroughSeq = 0;
	float consoleCharWCache = 0.f;
	float consoleCharWCacheSize = -1.f;
	NVGcontext* consoleCharWVg = NULL;
	std::vector<editor::Diagnostic> diagnostics;
	int diagnosticIndex = 0;
	double dirtyAt = 0.0;
	double draftSavedAt = -100.0;
	int consoleSelAnchorLine = -1;
	int consoleSelAnchorCol = 0;
	int consoleSelFocusLine = -1;
	int consoleSelFocusCol = 0;
	bool consoleSelecting = false;
	bool consoleMetricsValid = false;
	float consoleOutX = 0.f;
	float consoleOutY = 0.f;
	float consoleOutW = 0.f;
	float consoleOutH = 0.f;
	float consoleLineH = 15.5f;
	float consoleCharW = 7.f;
	int consoleFirstLine = 0;
	int consoleTotalLines = 0;
	math::Rect consolePaneRect;
	bool editorSplitConsole = true;
	float editorSplitRatio = 0.62f;
	math::Rect editorErrorStripRect;
	bool editorSplitHorizontal = true;
	math::Rect editorSplitDividerRect;
	float editorSplitAvailable = 0.f;
	bool draggingEditorSplit = false;
	math::Vec lastMousePos;
	math::Vec prevMousePos;
	int consoleWrapCols = -1;
	int consoleWrapTotal = -1;

	std::vector<Hit> hits;
	NVGcolor hoverColor;

	// Cached layouts shared between step() and draw().
	bool editorToolbarValid = false;
	NVGcontext* editorToolbarVg = NULL;
	float editorToolbarWidth = -1.f;
	float editorToolbarStartY = -1.f;
	float editorToolbarButtonH = -1.f;
	bool editorToolbarPanelMode = false;
	EditorToolbarLayout editorToolbar;
	bool findBarValid = false;
	float findBarWidth = -1.f;
	float findBarTop = -1.f;
	bool findBarReplace = false;
	FindBarLayout findBar;
	bool bufferTabsValid = false;
	float bufferTabsWidth = -1.f;
	float bufferTabsTop = -1.f;
	int bufferTabsCount = -1;
	BufferTabLayout bufferTabs;
	bool headerTabsValid = false;
	NVGcontext* headerTabsVg = NULL;
	float headerTabsWidth = -1.f;
	float headerTabWidths[4] = {0.f, 0.f, 0.f, 0.f};
	float headerShortcutW = 0.f;

	std::vector<LibRow> libraryRows() const {
		std::vector<LibRow> rows;
		std::string query = lowerStr(trim(libSearch));
		auto matches = [&](const LibItem& it) {
			if (libFavoritesOnly && !it.favorite)
				return false;
			if (query.empty())
				return true;
			std::string hay = lowerStr(it.name + " " + it.description + " " + it.tags);
			return hay.find(query) != std::string::npos;
		};
		std::vector<int> tools;
		std::vector<int> examples;
		for (int i = 0; i < (int) lib.size(); i++) {
			const LibItem& it = lib[i];
			if (it.attached || !matches(it))
				continue;
			if (it.builtin)
				examples.push_back(i);
			else
				tools.push_back(i);
		}
		std::stable_sort(tools.begin(), tools.end(), [&](int a, int b) {
			const LibItem& ia = lib[a];
			const LibItem& ib = lib[b];
			if (ia.favorite != ib.favorite)
				return ia.favorite > ib.favorite;
			return ia.name < ib.name;
		});
		rows.push_back({-1, true, tr("Script.lib.tools")});
		for (int idx : tools)
			rows.push_back({idx, false, ""});
		if (!libFavoritesOnly) {
			rows.push_back({-1, true, tr("Script.lib.examples")});
			for (int idx : examples)
				rows.push_back({idx, false, ""});
		}
		return rows;
	}
};


static const EditorToolbarLayout& cachedEditorToolbarLayout(ScriptPanel::Internal* internal, NVGcontext* vg,
                                                            float panelWidth, float startY, float buttonH, bool panelMode) {
	if (!internal->editorToolbarValid || internal->editorToolbarVg != vg ||
	    internal->editorToolbarWidth != panelWidth || internal->editorToolbarStartY != startY ||
	    internal->editorToolbarButtonH != buttonH || internal->editorToolbarPanelMode != panelMode) {
		std::vector<ToolbarButtonSpec> specs;
		std::vector<HitAction> actions;
		editorToolbarSpecs(panelMode, specs, actions);
		internal->editorToolbar = layoutEditorToolbar(vg, panelWidth, startY, buttonH, specs, actions, panelMode);
		internal->editorToolbarVg = vg;
		internal->editorToolbarWidth = panelWidth;
		internal->editorToolbarStartY = startY;
		internal->editorToolbarButtonH = buttonH;
		internal->editorToolbarPanelMode = panelMode;
		internal->editorToolbarValid = true;
	}
	return internal->editorToolbar;
}


static const FindBarLayout& cachedFindBarLayout(ScriptPanel::Internal* internal, float panelWidth, float top,
                                                bool replaceVisible) {
	if (!internal->findBarValid || internal->findBarWidth != panelWidth ||
	    internal->findBarTop != top || internal->findBarReplace != replaceVisible) {
		internal->findBar = layoutFindBar(panelWidth, top, replaceVisible);
		internal->findBarWidth = panelWidth;
		internal->findBarTop = top;
		internal->findBarReplace = replaceVisible;
		internal->findBarValid = true;
	}
	return internal->findBar;
}


static const BufferTabLayout& cachedBufferTabLayout(ScriptPanel::Internal* internal, float panelWidth, float top,
                                                    int count) {
	if (!internal->bufferTabsValid || internal->bufferTabsWidth != panelWidth ||
	    internal->bufferTabsTop != top || internal->bufferTabsCount != count) {
		internal->bufferTabs = layoutBufferTabs(panelWidth, top, count);
		internal->bufferTabsWidth = panelWidth;
		internal->bufferTabsTop = top;
		internal->bufferTabsCount = count;
		internal->bufferTabsValid = true;
	}
	return internal->bufferTabs;
}


static void clearApiIndex(ScriptPanel::Internal* internal) {
	internal->apiEntries.clear();
	internal->apiByName.clear();
	internal->apiByCategory.clear();
	internal->apiTypeEntries.clear();
	internal->apiGlobalEntries.clear();
	internal->apiIndexLoaded = false;
	internal->apiIndexDoc = NULL;
}


static void ensureApiIndex(ScriptPanel::Internal* internal, bool force) {
	Document* doc = (APP && APP->scene) ? APP->scene->document : NULL;
	if (!force && internal->apiIndexLoaded && internal->apiIndexDoc == doc)
		return;
	clearApiIndex(internal);
	if (!doc)
		return;
	json_t* manifest = doc->apiManifest();
	if (!manifest || !json_is_array(manifest)) {
		if (manifest)
			json_decref(manifest);
		return;
	}
	size_t n = json_array_size(manifest);
	internal->apiEntries.reserve(n);
	for (size_t i = 0; i < n; i++) {
		json_t* e = json_array_get(manifest, i);
		ApiEntry entry;
		entry.kind = getString(e, "kind", "");
		entry.category = getString(e, "category", "");
		entry.name = getString(e, "name", "");
		entry.signature = getString(e, "signature", "");
		entry.description = getString(e, "description", "");
		entry.searchKey = lowerStr(entry.signature + " " + entry.description + " " + entry.category);
		int idx = (int) internal->apiEntries.size();
		internal->apiEntries.push_back(std::move(entry));
		const ApiEntry& stored = internal->apiEntries.back();
		internal->apiByName[stored.name].push_back(idx);
		internal->apiByCategory[stored.category].push_back(idx);
		if (stored.kind == "type")
			internal->apiTypeEntries.push_back(idx);
		else if (stored.category == "Global")
			internal->apiGlobalEntries.push_back(idx);
	}
	json_decref(manifest);
	internal->apiIndexLoaded = true;
	internal->apiIndexDoc = doc;
}


static void wrapConsoleEntry(const LogLine& entry, int maxCols, std::deque<ConsoleRow>& rows) {
	size_t start = 0;
	while (start <= entry.text.size()) {
		size_t nl = entry.text.find('\n', start);
		size_t rawEnd = (nl == std::string::npos) ? entry.text.size() : nl;
		if (rawEnd == start) {
			ConsoleRow row;
			row.color = entry.color;
			row.linkLine = entry.line;
			row.linkColumn = entry.column;
			row.entrySeq = entry.seq;
			rows.push_back(std::move(row));
		}
		else {
			size_t pos = start;
			while (pos < rawEnd) {
				size_t end = pos;
				int cols = 0;
				while (end < rawEnd && cols < maxCols) {
					unsigned char ch = (unsigned char) entry.text[end];
					size_t step = (size_t) utf8SeqLen(ch);
					if (step > rawEnd - end)
						step = rawEnd - end;
					end += std::max<size_t>(1, step);
					cols++;
				}
				if (end <= pos)
					end = pos + 1;
				ConsoleRow row;
				row.text.assign(entry.text, pos, end - pos);
				row.color = entry.color;
				row.linkLine = entry.line;
				row.linkColumn = entry.column;
				row.entrySeq = entry.seq;
				rows.push_back(std::move(row));
				pos = end;
			}
		}
		if (nl == std::string::npos)
			break;
		start = nl + 1;
	}
}


static void syncConsoleRows(ScriptPanel::Internal* internal, int maxCols) {
	bool widthChanged = (internal->consoleWrapColsCached != maxCols);
	bool filterChanged = (internal->consoleRowsErrorsOnly != internal->consoleErrorsOnly);
	if (!widthChanged && !filterChanged && internal->consoleWrapRevision == internal->log.revision)
		return;
	if (widthChanged || filterChanged) {
		internal->consoleRows.clear();
		internal->consoleWrapColsCached = maxCols;
		internal->consoleWrappedThroughSeq = 0;
		internal->consoleRowsErrorsOnly = internal->consoleErrorsOnly;
		internal->consoleSelAnchorLine = -1;
		internal->consoleSelFocusLine = -1;
	}
	unsigned long long frontSeq = internal->log.frontSeq();
	size_t popped = 0;
	if (!widthChanged) {
		while (!internal->consoleRows.empty() && internal->consoleRows.front().entrySeq < frontSeq) {
			internal->consoleRows.pop_front();
			popped++;
		}
		if (popped > 0) {
			internal->consoleSelAnchorLine = -1;
			internal->consoleSelFocusLine = -1;
		}
	}
	if (internal->consoleWrappedThroughSeq < frontSeq - 1)
		internal->consoleWrappedThroughSeq = frontSeq - 1;
	unsigned long long firstWanted = internal->consoleWrappedThroughSeq + 1;
	size_t startIndex = 0;
	if (firstWanted > frontSeq)
		startIndex = (size_t) (firstWanted - frontSeq);
	for (size_t i = startIndex; i < internal->log.lines.size(); i++) {
		const LogLine& entry = internal->log.lines[i];
		if (entry.seq <= internal->consoleWrappedThroughSeq)
			continue;
		if (!internal->consoleErrorsOnly || isDangerColor(entry.color))
			wrapConsoleEntry(entry, maxCols, internal->consoleRows);
		internal->consoleWrappedThroughSeq = entry.seq;
	}
	static const size_t kMaxConsoleRows = 20000;
	if (internal->consoleRows.size() > kMaxConsoleRows) {
		while (internal->consoleRows.size() > kMaxConsoleRows)
			internal->consoleRows.pop_front();
		internal->consoleSelAnchorLine = -1;
		internal->consoleSelFocusLine = -1;
	}
	internal->consoleWrapRevision = internal->log.revision;
}


static void pushLogWithLocations(ScriptPanel::Internal* internal, const std::string& text, NVGcolor color) {
	std::vector<editor::Diagnostic> diags = editor::parseDiagnostics(text);
	if (diags.empty()) {
		LogLine l(trim(text), color);
		if (!l.text.empty())
			internal->log.push_back(l);
		return;
	}
	for (const editor::Diagnostic& d : diags) {
		LogLine l(d.raw.empty() ? d.message : d.raw, color);
		l.line = d.line;
		l.column = d.column;
		internal->log.push_back(l);
	}
}


static void setErrorDiagnostics(ScriptPanel::Internal* internal, const std::string& message) {
	internal->diagnostics = editor::parseDiagnostics(message);
	internal->diagnosticIndex = 0;
	internal->problemsExpanded = false;
	internal->editor->setDiagnostics(internal->diagnostics);
	if (internal->diagnostics.empty()) {
		internal->status = message;
	}
	else {
		internal->status = diagnosticText(editor::firstDiagnostic(internal->diagnostics));
	}
	internal->statusError = true;
}


static void clearErrorDiagnostics(ScriptPanel::Internal* internal) {
	internal->diagnostics.clear();
	internal->diagnosticIndex = 0;
	internal->problemsExpanded = false;
	internal->editor->setDiagnostics(internal->diagnostics);
}


static ScriptPanel* gPanelForCurrentContext = NULL;


ScriptPanel::ScriptPanel() {
	internal = new Internal;

	internal->consoleInput = new ConsoleInput;
	addChild(internal->consoleInput);
	internal->consoleInput->onSubmit = [this]() {
		std::string code = trim(internal->consoleInput->getText());
		if (code.empty())
			return;
		internal->consoleInput->setText("");
		internal->history.push_back(code);
		if (internal->history.size() > 200)
			internal->history.erase(internal->history.begin());
		internal->historyPos = -1;
		// Echo
		LogLine echo;
		echo.text = "> " + code;
		echo.color = theme::palette().muted;
		internal->log.push_back(echo);
		Document* doc = APP->scene ? APP->scene->document : NULL;
		if (!code.empty() && code[0] == ':') {
			// Meta command
			std::string cmdLine = code.substr(1);
			std::string cmd, arg;
			size_t sp = cmdLine.find(' ');
			if (sp == std::string::npos) {
				cmd = cmdLine;
			}
			else {
				cmd = cmdLine.substr(0, sp);
				arg = trim(cmdLine.substr(sp + 1));
			}
			std::string err, out;
			if (cmd == "help") {
				LogLine l; l.text = tr("Script.helpText"); l.color = theme::palette().text; internal->log.push_back(l);
			}
			else if (cmd == "clear") {
				internal->log.clear();
				internal->logScroll = 0;
				internal->consoleSelAnchorLine = -1;
				internal->consoleSelFocusLine = -1;
			}
			else if (cmd == "models") {
				if (doc) {
					json_t* args = json_object();
					json_object_set_new(args, "query", json_string(arg.c_str()));
					json_t* res = NULL;
					if (doc->dispatchCall("models.list", args, true, &res, &err) && res && json_is_array(res)) {
						size_t n = json_array_size(res);
						size_t limit = std::min<size_t>(n, 80);
						for (size_t i = 0; i < limit; i++) {
							json_t* m = json_array_get(res, i);
							std::string line = std::string(getString(m, "plugin", "")) + ":" + getString(m, "slug", "") + " — " + getString(m, "fullName", "");
							LogLine l; l.text = line; l.color = theme::palette().text; internal->log.push_back(l);
						}
						if (n > limit) {
							LogLine l; l.text = string::f(tr("Script.moreModels").c_str(), (int) (n - limit)); l.color = theme::palette().muted; internal->log.push_back(l);
						}
						if (n == 0) {
							LogLine l; l.text = tr("Script.noModel"); l.color = theme::palette().muted; internal->log.push_back(l);
						}
					}
					else if (!err.empty()) {
						LogLine l; l.text = err; l.color = theme::palette().danger; internal->log.push_back(l);
					}
					json_decref(args);
					if (res) json_decref(res);
				}
			}
			else if (cmd == "modules") {
				if (doc) {
					json_t* args = json_object();
					json_t* res = NULL;
					std::string method = arg.empty() ? "modules.list" : "modules.find";
					if (!arg.empty())
						json_object_set_new(args, "query", json_string(arg.c_str()));
					if (doc->dispatchCall(method, args, true, &res, &err) && res && json_is_array(res)) {
						size_t n = json_array_size(res);
						for (size_t i = 0; i < n && i < 100; i++) {
							json_t* m = json_array_get(res, i);
							std::string subName = getString(m, "subpatchName", "");
							if (subName.empty())
								subName = tr("Script.root");
							std::string line = string::f("%lld  %s  [%s]", (long long) getInt(m, "id", -1), getString(m, "fullName", ""), subName.c_str());
							LogLine l; l.text = line; l.color = theme::palette().text; internal->log.push_back(l);
						}
						if (n == 0) {
							LogLine l; l.text = tr("Script.noModule"); l.color = theme::palette().muted; internal->log.push_back(l);
						}
					}
					else if (!err.empty()) {
						LogLine l; l.text = err; l.color = theme::palette().danger; internal->log.push_back(l);
					}
					json_decref(args);
					if (res) json_decref(res);
				}
			}
			else if (cmd == "inspect") {
				if (doc && !arg.empty()) {
					json_t* args = json_object();
					json_object_set_new(args, "id", json_integer(std::atoll(arg.c_str())));
					json_t* res = NULL;
					if (doc->dispatchCall("modules.get", args, true, &res, &err) && res) {
						LogLine l;
						std::string subName = getString(res, "subpatchName", "");
						if (subName.empty())
							subName = tr("Script.root");
						l.text = string::f(tr("Script.inspectLine").c_str(), (long long) getInt(res, "id", -1), getString(res, "fullName", ""), getString(res, "plugin", ""), getString(res, "slug", ""), subName.c_str(), getBool(res, "bypassed", false) ? tr("Script.yes").c_str() : tr("Script.no").c_str());
						l.color = theme::palette().text; internal->log.push_back(l);
					}
					if (res) json_decref(res);
					res = NULL;
					if (doc->dispatchCall("modules.params", args, true, &res, &err) && res && json_is_array(res)) {
						size_t n = json_array_size(res);
						for (size_t i = 0; i < n; i++) {
							json_t* pj = json_array_get(res, i);
							std::string line = string::f("  [%d] %s = %s", (int) getInt(pj, "id", i), getString(pj, "name", ""), getString(pj, "displayValue", ""));
							LogLine l; l.text = line; l.color = theme::palette().muted; internal->log.push_back(l);
						}
					}
					if (res) json_decref(res);
					json_decref(args);
				}
				else {
					LogLine l; l.text = tr("Script.usageInspect"); l.color = theme::palette().muted; internal->log.push_back(l);
				}
			}
			else if (cmd == "scripts" || cmd == "examples" || cmd == "tools") {
				json_t* listJ = scriptrepo::list();
				auto printList = [&](const char* key) {
					json_t* arr = json_object_get(listJ, key);
					if (!arr || !json_is_array(arr))
						return;
					size_t n = json_array_size(arr);
					for (size_t i = 0; i < n; i++) {
						json_t* e = json_array_get(arr, i);
						LogLine l;
						l.text = std::string("  ") + getString(e, "name", "");
						if (std::strcmp(key, "examples") == 0)
							l.text += "  [" + tr("Script.example") + "]";
						l.color = theme::palette().text;
						internal->log.push_back(l);
					}
					if (n == 0) {
						LogLine l; l.text = std::string("  ") + tr("Script.empty"); l.color = theme::palette().muted; internal->log.push_back(l);
					}
				};
				if (cmd == "scripts") {
					if (doc && !doc->attachedScripts().empty()) {
						LogLine h; h.text = tr("Script.patchScripts"); h.color = theme::palette().muted; internal->log.push_back(h);
						for (ScriptAttachment& s : doc->attachedScripts()) {
							LogLine l;
							l.text = std::string("  ") + s.name + "  [" + (s.enabled ? tr("Script.patchActive") : tr("Script.patchInactive")) + "]" +
								(s.autorun ? "  [" + tr("Script.toolsEachTick") + "]" : "");
							l.color = theme::palette().text;
							internal->log.push_back(l);
						}
					}
				}
				if (cmd == "scripts" || cmd == "tools") {
					LogLine h; h.text = tr("Script.lib.tools"); h.color = theme::palette().muted; internal->log.push_back(h);
					printList("user");
				}
				if (cmd == "scripts" || cmd == "examples") {
					LogLine h2; h2.text = tr("Script.lib.examples"); h2.color = theme::palette().muted; internal->log.push_back(h2);
					printList("examples");
				}
				json_decref(listJ);
			}
			else if (cmd == "load") {
				if (arg.empty()) {
					LogLine l; l.text = tr("Script.usageLoad"); l.color = theme::palette().muted; internal->log.push_back(l);
				}
				else {
					openScript(arg, scriptrepo::exists(arg, true) && !scriptrepo::exists(arg, false));
				}
			}
			else if (cmd == "save") {
				saveEditor(arg);
			}
			else if (cmd == "run") {
				if (arg.empty()) {
					runEditor();
				}
				else {
					std::string source, rerr;
					bool builtin = !scriptrepo::exists(arg, false) && scriptrepo::exists(arg, true);
					bool ok = false;
					if (doc) {
						for (ScriptAttachment& s : doc->attachedScripts()) {
							if (s.name == arg) {
								source = s.source;
								ok = true;
								builtin = false;
								break;
							}
						}
					}
					if (!ok)
						ok = scriptrepo::read(arg, &source, builtin, &rerr);
					if (!ok) {
						LogLine l; l.text = rerr; l.color = theme::palette().danger; internal->log.push_back(l);
					}
					else if (doc) {
						std::string out, runErr;
						bool runOk = doc->runScript(source, scriptrepo::normalizeName(arg), "script", true, &out, &runErr, 1500);
						if (!out.empty()) {
							LogLine l; l.text = out; l.color = theme::palette().text; internal->log.push_back(l);
						}
						if (!runOk) {
							LogLine l; l.text = runErr; l.color = theme::palette().danger; internal->log.push_back(l);
						}
					}
				}
			}
			else if (cmd == "reload") {
				reloadActiveEditor();
			}
			else if (cmd == "use" || cmd == "attach") {
				if (doc && !arg.empty()) {
					std::string normalized = scriptrepo::normalizeName(arg);
					bool builtin = !scriptrepo::exists(normalized, false) && scriptrepo::exists(normalized, true);
					if (builtin) {
						std::string created, err;
						if (scriptrepo::copyExample(normalized, &created, &err)) {
							normalized = created;
							builtin = false;
						}
						else {
							LogLine l; l.text = err; l.color = theme::palette().danger; internal->log.push_back(l);
							normalized.clear();
						}
					}
					if (!normalized.empty() && useToolInPatch(normalized, false)) {
						LogLine l; l.text = string::f(tr("Script.attached").c_str(), normalized.c_str()); l.color = scriptPalette().success; internal->log.push_back(l);
					}
					else if (!normalized.empty()) {
						LogLine l; l.text = string::f(tr("Script.attachedNotFound").c_str(), arg.c_str()); l.color = theme::palette().danger; internal->log.push_back(l);
					}
				}
				else {
					LogLine l; l.text = tr("Script.usageAttach"); l.color = theme::palette().muted; internal->log.push_back(l);
				}
			}
			else if (cmd == "detach" || cmd == "remove") {
				if (doc && !arg.empty()) {
					if (doc->detachScript(scriptrepo::normalizeName(arg))) {
						refreshLibrary();
						LogLine l; l.text = string::f(tr("Script.detached").c_str(), arg.c_str()); l.color = scriptPalette().success; internal->log.push_back(l);
					}
					else {
						LogLine l; l.text = string::f(tr("Script.attachedNotFound").c_str(), arg.c_str()); l.color = theme::palette().danger; internal->log.push_back(l);
					}
				}
				else {
					LogLine l; l.text = tr("Script.usageDetach"); l.color = theme::palette().muted; internal->log.push_back(l);
				}
			}
			else if (cmd == "enable" || cmd == "disable") {
				if (doc && !arg.empty()) {
					int idx = -1;
					std::string normalized = scriptrepo::normalizeName(arg);
					for (int i = 0; i < (int) doc->attachedScripts().size(); i++) {
						if (doc->attachedScripts()[i].name == normalized || doc->attachedScripts()[i].name == arg) {
							idx = i;
							break;
						}
					}
					if (idx >= 0) {
						bool wantEnabled = (cmd == "enable");
						if (doc->attachedScripts()[idx].enabled != wantEnabled)
							toggleAttachmentEnabled(idx);
					}
					else {
						LogLine l; l.text = string::f(tr("Script.attachedNotFound").c_str(), arg.c_str()); l.color = theme::palette().danger; internal->log.push_back(l);
					}
				}
				else {
					LogLine l; l.text = tr("Script.usageEnable"); l.color = theme::palette().muted; internal->log.push_back(l);
				}
			}
			else if (cmd == "tick") {
				std::string nameArg = arg, stateArg;
				size_t sp4 = arg.find(' ');
				if (sp4 != std::string::npos) {
					nameArg = trim(arg.substr(0, sp4));
					stateArg = trim(arg.substr(sp4 + 1));
				}
				if (doc && !nameArg.empty()) {
					int idx = -1;
					std::string normalized = scriptrepo::normalizeName(nameArg);
					for (int i = 0; i < (int) doc->attachedScripts().size(); i++) {
						if (doc->attachedScripts()[i].name == normalized || doc->attachedScripts()[i].name == nameArg) {
							idx = i;
							break;
						}
					}
					if (idx >= 0) {
						ScriptAttachment& s = doc->attachedScripts()[idx];
						bool want = stateArg.empty() ? !s.autorun : (stateArg == "on" || stateArg == "true" || stateArg == "1");
						if (want && !sourceHasOnTick(s.source)) {
							LogLine l; l.text = tr("Script.attachmentNoOnTick"); l.color = theme::palette().danger; internal->log.push_back(l);
						}
						else if (want) {
							if (!s.enabled)
								toggleAttachmentEnabled(idx);
							if (idx < (int) doc->attachedScripts().size() && doc->attachedScripts()[idx].enabled) {
								doc->attachedScripts()[idx].autorun = true;
								refreshLibrary();
							}
						}
						else {
							s.autorun = false;
							refreshLibrary();
						}
					}
					else {
						LogLine l; l.text = string::f(tr("Script.attachedNotFound").c_str(), nameArg.c_str()); l.color = theme::palette().danger; internal->log.push_back(l);
					}
				}
				else {
					LogLine l; l.text = tr("Script.usageTick"); l.color = theme::palette().muted; internal->log.push_back(l);
				}
			}
			else if (cmd == "undo") {
				APP->history->undo();
				LogLine l; l.text = tr("Script.undo"); l.color = theme::palette().muted; internal->log.push_back(l);
			}
			else if (cmd == "redo") {
				APP->history->redo();
				LogLine l; l.text = tr("Script.redo"); l.color = theme::palette().muted; internal->log.push_back(l);
			}
			else if (cmd == "patch") {
				std::string sub, subarg;
				size_t sp2 = arg.find(' ');
				if (sp2 == std::string::npos) sub = arg; else { sub = arg.substr(0, sp2); subarg = trim(arg.substr(sp2 + 1)); }
				if (sub == "info" && doc) {
					json_t* res = NULL;
					if (doc->dispatchCall("patch.info", json_object(), true, &res, &err) && res) {
						LogLine l;
						std::string patchPath = getString(res, "path", "");
						if (patchPath.empty())
							patchPath = tr("Script.unsaved");
						l.text = string::f(tr("Script.patchInfo").c_str(), patchPath.c_str(),
							getBool(res, "dirty", false) ? tr("Script.yes").c_str() : tr("Script.no").c_str(),
							(int) getInt(res, "moduleCount", 0), (int) getInt(res, "cableCount", 0), (int) getInt(res, "subpatchCount", 0));
						l.color = theme::palette().text; internal->log.push_back(l);
					}
					if (res) json_decref(res);
				}
				else if (sub == "save" && doc) {
					std::string serr;
					if (doc->savePatch(subarg, &serr)) {
						LogLine l; l.text = tr("Script.saved") + (subarg.empty() ? "" : " " + subarg); l.color = scriptPalette().success; internal->log.push_back(l);
					}
					else {
						LogLine l; l.text = serr; l.color = theme::palette().danger; internal->log.push_back(l);
					}
				}
				else if (sub == "load" && doc) {
					std::string lerr;
					if (doc->loadPatch(subarg, &lerr)) {
						LogLine l; l.text = tr("Script.loaded") + " " + subarg; l.color = scriptPalette().success; internal->log.push_back(l);
						refreshLibrary();
					}
					else {
						LogLine l; l.text = lerr; l.color = theme::palette().danger; internal->log.push_back(l);
					}
				}
				else {
					LogLine l; l.text = tr("Script.usagePatch"); l.color = theme::palette().muted; internal->log.push_back(l);
				}
			}
			else if (cmd == "mcp") {
				if (arg == "on" || arg == "off") {
					settings::mcpEnabled = (arg == "on");
					settings::save();
					if (doc && doc->mcpServer())
						doc->mcpServer()->requestRestart();
					LogLine l; l.text = tr(settings::mcpEnabled ? "Script.mcpEnabled" : "Script.mcpDisabled"); l.color = scriptPalette().success; internal->log.push_back(l);
				}
				else if (arg == "restart") {
					if (doc && doc->mcpServer())
						doc->mcpServer()->requestRestart();
					LogLine l; l.text = tr("Script.mcpRestart"); l.color = theme::palette().muted; internal->log.push_back(l);
				}
				else if (doc && doc->mcpServer()) {
					json_t* st = doc->mcpServer()->statusJson();
					bool running = getBool(st, "running", false);
					LogLine l1;
					l1.text = string::f(tr("Script.mcpStatus").c_str(), running ? tr("Script.running").c_str() : tr("Script.stopped").c_str(), "127.0.0.1", (long long) getInt(st, "port", 0));
					l1.color = running ? scriptPalette().success : theme::palette().muted;
					internal->log.push_back(l1);
					LogLine l2; l2.text = string::f(tr("Script.mcpDiscovery").c_str(), getString(st, "discoveryPath", "")); l2.color = theme::palette().text; internal->log.push_back(l2);
					if (running) {
						LogLine l3; l3.text = string::f(tr("Script.mcpToken").c_str(), getString(st, "token", "")); l3.color = theme::palette().muted; internal->log.push_back(l3);
					}
					if (getString(st, "error", "")[0])
						{ LogLine le; le.text = string::f(tr("Script.mcpError").c_str(), getString(st, "error", "")); le.color = theme::palette().danger; internal->log.push_back(le); }
					json_decref(st);
				}
				else {
					LogLine l; l.text = tr("Script.mcpUnavailable"); l.color = theme::palette().muted; internal->log.push_back(l);
				}
			}
			else if (cmd == "presentation") {
				std::string sub = arg;
				std::string first, rest;
				size_t sp3 = sub.find(' ');
				if (sp3 == std::string::npos)
					first = sub;
				else {
					first = sub.substr(0, sp3);
					rest = trim(sub.substr(sp3 + 1));
				}
				auto appendLog = [&](const std::string& text, NVGcolor color) {
					LogLine l; l.text = text; l.color = color; internal->log.push_back(l);
				};
				auto dispatchPresentation = [&](const char* method, json_t* req, json_t** resOut) -> bool {
					*resOut = NULL;
					if (!doc)
						return false;
					return doc->dispatchCall(method, req, true, resOut, &err);
				};
				if (first == "on" || first == "off") {
					bool active = (first == "on");
					json_t* req = json_object();
					json_object_set_new(req, "active", json_boolean(active));
					json_t* res = NULL;
					bool ok = dispatchPresentation("presentation.setActive", req, &res);
					if (ok)
						appendLog(tr(active ? "Script.presentation.enabled" : "Script.presentation.disabled"), scriptPalette().success);
					else
						appendLog(err, theme::palette().danger);
					if (res) json_decref(res);
					json_decref(req);
				}
				else if (first == "use") {
					std::string name = internal->nameField ? trim(internal->nameField->getText()) : "";
					if (name.empty())
						name = internal->editorName.empty() ? "presentation.as" : internal->editorName;
					json_t* req = json_object();
					json_object_set_new(req, "name", json_string(name.c_str()));
					std::string source = internal->editor->getText();
					json_object_set_new(req, "source", json_stringn(source.data(), source.size()));
					json_t* res = NULL;
					bool ok = dispatchPresentation("presentation.set", req, &res);
					if (ok)
						appendLog(tr("Script.presentation.attached"), scriptPalette().success);
					else
						appendLog(err, theme::palette().danger);
					if (res) json_decref(res);
					json_decref(req);
				}
				else if (first == "set") {
					if (rest.empty()) {
						appendLog(tr("Script.presentation.usage"), theme::palette().muted);
					}
					else {
						json_t* req = json_object();
						json_object_set_new(req, "script", json_string(rest.c_str()));
						json_t* res = NULL;
						bool ok = dispatchPresentation("presentation.set", req, &res);
						if (ok)
							appendLog(tr("Script.presentation.attached"), scriptPalette().success);
						else
							appendLog(err, theme::palette().danger);
						if (res) json_decref(res);
						json_decref(req);
					}
				}
				else if (first == "clear") {
					json_t* req = json_object();
					json_t* res = NULL;
					bool ok = dispatchPresentation("presentation.clear", req, &res);
					if (ok)
						appendLog(tr("Script.presentation.cleared"), scriptPalette().success);
					else
						appendLog(err, theme::palette().danger);
					if (res) json_decref(res);
					json_decref(req);
				}
				else if (first == "reload") {
					json_t* req = json_object();
					json_t* res = NULL;
					bool ok = dispatchPresentation("presentation.reload", req, &res);
					if (ok)
						appendLog(tr("Script.presentation.reloaded"), scriptPalette().success);
					else
						appendLog(err, theme::palette().danger);
					if (res) json_decref(res);
					json_decref(req);
				}
				else if (!first.empty()) {
					appendLog(tr("Script.presentation.usage"), theme::palette().muted);
				}
				else {
					json_t* req = json_object();
					json_t* res = NULL;
					bool ok = dispatchPresentation("presentation.get", req, &res);
					if (ok && res) {
						bool has = getBool(res, "has", false);
						if (!has) {
							appendLog(tr("Script.presentation.none"), theme::palette().muted);
						}
						else {
							bool built = getBool(res, "built", false);
							bool active = getBool(res, "active", false);
							std::string name = getString(res, "name", "");
							std::string status = string::f(tr("Script.presentation.status").c_str(), name.c_str(),
								built ? tr("Script.yes").c_str() : tr("Script.no").c_str(),
								active ? tr("Script.yes").c_str() : tr("Script.no").c_str());
							appendLog(status, built ? scriptPalette().success : scriptPalette().warning);
							std::string perr = getString(res, "error", "");
							if (!perr.empty())
								appendLog("  " + perr, theme::palette().danger);
						}
					}
					else {
						appendLog(err, theme::palette().danger);
					}
					if (res) json_decref(res);
					json_decref(req);
				}
			}
			else if (cmd == "designer") {
				auto logLine = [&](const std::string& text, NVGcolor color) {
					LogLine l; l.text = text; l.color = color; internal->log.push_back(l);
				};
				std::string sub = lowerStr(arg);
				json_t* req = json_object();
				json_t* res = NULL;
				std::string derr;
				bool ok = false;
				if (sub.empty() || sub == "presentation" || sub == "open") {
					json_object_set_new(req, "target", json_string("presentation"));
					ok = doc && doc->dispatchCall("designer.open", req, true, &res, &derr);
					if (ok)
						logLine(tr("Script.designer.opened"), scriptPalette().success);
					else
						logLine(derr, theme::palette().danger);
				}
				else if (sub == "close" || sub == "off") {
					ok = doc && doc->dispatchCall("designer.close", req, true, &res, &derr);
					if (ok)
						logLine(tr("Script.designer.closed"), scriptPalette().success);
					else
						logLine(derr, theme::palette().danger);
				}
				else {
					bool numeric = !sub.empty();
					for (char c : sub)
						if (c < '0' || c > '9') { numeric = false; break; }
					if (numeric) {
						json_object_set_new(req, "target", json_string("panel"));
						json_object_set_new(req, "subpatchId", json_integer(std::atoll(sub.c_str())));
						ok = doc && doc->dispatchCall("designer.open", req, true, &res, &derr);
						if (ok)
							logLine(tr("Script.designer.opened"), scriptPalette().success);
						else
							logLine(derr, theme::palette().danger);
					}
					else {
						logLine(tr("Script.designer.usage"), theme::palette().muted);
					}
				}
				if (res) json_decref(res);
				json_decref(req);
			}
			else if (cmd == "limits") {
				LogLine l;
				l.text = tr("Script.limits");
				l.color = theme::palette().text; internal->log.push_back(l);
			}
			else {
				LogLine l; l.text = string::f(tr("Script.unknownCommand").c_str(), cmd.c_str()); l.color = theme::palette().danger; internal->log.push_back(l);
			}
		}
		else if (doc) {
			std::string out, err;
			auto t0 = std::chrono::steady_clock::now();
			bool ok = doc->runScript(code, "console", "console", true, &out, &err, 1500);
			auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
			if (!out.empty()) {
				LogLine l; l.text = out; l.color = theme::palette().text; internal->log.push_back(l);
			}
			if (!ok) {
				LogLine l; l.text = err; l.color = theme::palette().danger; internal->log.push_back(l);
			}
			else if (out.empty()) {
				LogLine l; l.text = string::f(tr("Script.okMs").c_str(), (long long) ms); l.color = theme::palette().muted; internal->log.push_back(l);
			}
		}
		internal->logScroll = 0;
		refreshLibrary();
	};

	internal->consoleInput->onHistory = [this](int dir) {
		if (internal->history.empty())
			return;
		if (dir < 0) {
			if (internal->historyPos < 0)
				internal->historyPos = (int) internal->history.size() - 1;
			else if (internal->historyPos > 0)
				internal->historyPos--;
		}
		else {
			if (internal->historyPos >= 0) {
				internal->historyPos++;
				if (internal->historyPos >= (int) internal->history.size())
					internal->historyPos = -1;
			}
		}
		if (internal->historyPos < 0)
			internal->consoleInput->setText("");
		else
			internal->consoleInput->setText(internal->history[internal->historyPos]);
	};

	internal->consoleInput->onComplete = [this]() {
		std::string text = internal->consoleInput->getText();
		int cur = internal->consoleInput->cursor;
		if (cur > (int) text.size())
			cur = (int) text.size();
		int start = cur;
		while (start > 0 && (std::isalnum((unsigned char) text[start - 1]) || text[start - 1] == '_'))
			start--;
		std::string token = text.substr(start, cur - start);
		std::vector<std::string> candidates;
		if (start == 0 && !text.empty() && text[0] == ':') {
			static const char* metas[] = {"help", "clear", "models", "modules", "inspect", "scripts", "examples", "load", "save", "run", "reload", "attach", "detach", "undo", "redo", "patch", "mcp", "presentation", "designer", "limits"};
			for (const char* m : metas) {
				if (std::strncmp(token.c_str(), m, token.size()) == 0)
					candidates.push_back(std::string(":") + m);
			}
		}
		else {
			// keywords + API names
			static const char* kws[] = {"rack", "scripts", "state", "print", "println", "help", "assert", "warn", "error", "auto", "int", "int64", "double", "bool", "string", "array", "dictionary", "void", "for", "while", "if", "else", "return", "true", "false", "null"};
			for (const char* kw : kws) {
				if (std::strncmp(token.c_str(), kw, token.size()) == 0)
					candidates.push_back(kw);
			}
			if (Document* doc = APP->scene ? APP->scene->document : NULL) {
				json_t* api = doc->apiManifest();
				if (api && json_is_array(api)) {
					size_t n = json_array_size(api);
					for (size_t i = 0; i < n; i++) {
						json_t* e = json_array_get(api, i);
						std::string nm = getString(e, "name", "");
						if (nm.size() > token.size() && std::strncmp(nm.c_str(), token.c_str(), token.size()) == 0)
							candidates.push_back(nm);
					}
				}
				if (api) json_decref(api);
			}
		}
		std::sort(candidates.begin(), candidates.end());
		candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
		if (candidates.empty())
			return;
		if (candidates.size() == 1) {
			std::string replacement = candidates[0];
			internal->consoleInput->cursor = start;
			internal->consoleInput->selection = start;
			// select token by moving cursor end and selection start
			internal->consoleInput->cursor = cur;
			internal->consoleInput->selection = start;
			internal->consoleInput->insertText(replacement);
			return;
		}
		// longest common prefix
		std::string common = candidates[0];
		for (size_t i = 1; i < candidates.size(); i++) {
			size_t j = 0;
			while (j < common.size() && j < candidates[i].size() && common[j] == candidates[i][j])
				j++;
			common.resize(j);
		}
		if (common.size() > token.size()) {
			internal->consoleInput->cursor = cur;
			internal->consoleInput->selection = start;
			internal->consoleInput->insertText(common);
		}
		std::string list;
		for (size_t i = 0; i < candidates.size() && i < 16; i++) {
			if (i) list += "  ";
			list += candidates[i];
		}
		if (candidates.size() > 16)
			list += "  …";
		LogLine l; l.text = list; l.color = theme::palette().muted; internal->log.push_back(l);
		internal->logScroll = 0;
	};

	internal->consoleInput->onScroll = [this](int dir) {
		internal->logScroll = std::max(0, internal->logScroll + dir * internal->consolePageLines);
	};
	internal->consoleInput->onCopyOutputSelection = [this]() {
		return copyConsoleOutput(false, false);
	};
	internal->consoleInput->onCopyOutput = [this]() {
		copyConsoleOutput(true, true);
	};

	internal->editor = new CodeEditor;
	addChild(internal->editor);
	internal->editor->onRun = [this]() {
		if (internal->panelEditKind != 0)
			applyPanelScript();
		else
			runEditor();
	};
	internal->editor->onSave = [this]() { saveEditor(); };
	internal->editor->onCheck = [this]() { checkEditor(); };
	internal->editor->onFind = [this]() { openFind(false); };
	internal->editor->onReplace = [this]() { openFind(true); };
	internal->editor->onGoToLine = [this]() { openGoToLine(); };
	internal->editor->onPalette = [this]() { openPalette(); };
	internal->editor->onFormat = [this]() { internal->editor->formatDocument(); };
	internal->editor->onDebugStart = [this]() { debugStartOrContinue(); };
	internal->editor->onDebugStop = [this]() { debugStop(); };
	internal->editor->onDebugStepOver = [this]() { debugResume(doc::DEBUG_STEP_OVER); };
	internal->editor->onDebugStepInto = [this]() { debugResume(doc::DEBUG_STEP_INTO); };
	internal->editor->onDebugStepOut = [this]() { debugResume(doc::DEBUG_STEP_OUT); };
	internal->editor->completionProvider = [this](const editor::CompletionContext& ctx) {
		return completionItemsFor(ctx);
	};
	internal->editor->hoverDocProvider = [this](const std::string& word) {
		return hoverDocFor(word);
	};
	internal->editor->signatureProvider = [this](const std::string& name, int argIndex) {
		return signatureHelpFor(name, argIndex);
	};
	{
		EditorPrefs prefs = loadEditorPrefs();
		internal->editorSplitConsole = prefs.splitConsole;
		internal->editorSplitRatio = prefs.splitRatio;
		internal->editor->setFontSize(prefs.fontSize);
	}
	internal->editor->onFontSizeChanged = [this](float size) {
		saveEditorPrefs(size, internal->editorSplitConsole, internal->editorSplitRatio);
	};
	internal->editor->onChangeCallback = [this]() {
		if (!internal->loadingEditor) {
			internal->editorDirty = true;
			internal->dirtyAt = nowSeconds();
		}
	};

	internal->nameField = new MonoTextField;
	internal->nameField->placeholder = "script.as";
	internal->nameField->fontSize = 12.f; internal->nameField->padding = 8.f;
	addChild(internal->nameField);

	internal->findField = new SearchField;
	internal->findField->placeholder = tr("Script.findPlaceholder");
	internal->findField->fontSize = 12.f; internal->findField->padding = 8.f;
	internal->findField->drawBackground = true;
	addChild(internal->findField);
	internal->findField->onChanged = [this]() { updateFindSearch(); };
	internal->findField->onSpecialKey = [this](const SelectKeyEvent& e) {
		if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			closeFind();
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER)) {
			internal->editor->findNext(true);
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_ENTER, GLFW_MOD_SHIFT) || e.isKeyCommand(GLFW_KEY_KP_ENTER, GLFW_MOD_SHIFT)) {
			internal->editor->findNext(false);
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_TAB) && internal->replaceVisible) {
			if (APP && APP->event)
				APP->event->setSelectedWidget(internal->replaceField);
			return true;
		}
		return false;
	};

	internal->replaceField = new SearchField;
	internal->replaceField->placeholder = tr("Script.replacePlaceholder");
	internal->replaceField->fontSize = 12.f; internal->replaceField->padding = 8.f;
	addChild(internal->replaceField);
	internal->replaceField->onSpecialKey = [this](const SelectKeyEvent& e) {
		if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			closeFind();
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER)) {
			internal->editor->replaceCurrent(internal->replaceField->getText());
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_TAB)) {
			if (APP && APP->event)
				APP->event->setSelectedWidget(internal->findField);
			return true;
		}
		return false;
	};

	internal->libSearchField = new SearchField;
	internal->libSearchField->placeholder = tr("Script.toolsSearchPlaceholder");
	internal->libSearchField->fontSize = 12.f; internal->libSearchField->padding = 8.f;
	addChild(internal->libSearchField);
	internal->libSearchField->onChanged = [this]() {
		internal->libSearch = trim(internal->libSearchField->getText());
		internal->libScroll = 0;
		internal->ensureLibVisible = true;
	};
	internal->libSearchField->onSpecialKey = [this](const SelectKeyEvent& e) {
		if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			internal->libSearchField->setText("");
			internal->libSearch.clear();
			internal->libScroll = 0;
			if (APP && APP->event)
				APP->event->setSelectedWidget(this);
			return true;
		}
		return false;
	};

	internal->paletteField = new SearchField;
	internal->paletteField->placeholder = tr("Script.palettePlaceholder");
	internal->paletteField->fontSize = 12.5f; internal->paletteField->padding = 9.f;
	addChild(internal->paletteField);
	internal->paletteField->onChanged = [this]() { rebuildPalette(); };
	internal->paletteField->onSpecialKey = [this](const SelectKeyEvent& e) {
		if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			closePalette();
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_UP)) {
			if (!internal->paletteRows.empty())
				internal->paletteIndex = (internal->paletteIndex - 1 + (int) internal->paletteRows.size()) % (int) internal->paletteRows.size();
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_DOWN)) {
			if (!internal->paletteRows.empty())
				internal->paletteIndex = (internal->paletteIndex + 1) % (int) internal->paletteRows.size();
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER)) {
			executePaletteRow(internal->paletteIndex);
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_TAB)) {
			return true;
		}
		return false;
	};

	internal->log.push_back(LogLine{tr("Script.ready"), theme::palette().muted});
	refreshLibrary();
	loadDraft();
	if (internal->buffers.empty())
		snapshotActiveBuffer();
}


ScriptPanel::~ScriptPanel() {
	if (internal->editor) {
		snapshotActiveBuffer();
		saveDraft();
	}
	delete internal;
}


void ScriptPanel::snapshotActiveBuffer(bool copyHistory) {
	if (!internal->editor)
		return;
	if (internal->activeBuffer < 0 || internal->activeBuffer >= (int) internal->buffers.size()) {
		internal->buffers.push_back(EditorBuffer());
		internal->activeBuffer = (int) internal->buffers.size() - 1;
	}
	EditorBuffer& b = internal->buffers[internal->activeBuffer];
	CodeEditor* ed = internal->editor;
	ed->ensureLineCache();
	unsigned long long textRev = ed->lineCache.revision();
	unsigned long long historyRev = ed->history.revision();
	unsigned long long diagnosticsRev = ed->diagnosticsRevision;
	bool first = !b.snapshotValid;
	b.editorName = internal->editorName;
	b.nameField = internal->nameField ? internal->nameField->getText() : internal->editorName;
	b.panelEditKind = internal->panelEditKind;
	b.panelEditSubpatchId = internal->panelEditSubpatchId;
	b.panelEditName = internal->panelEditName;
	if (first || b.baseline != internal->editorBaseline)
		b.baseline = internal->editorBaseline;
	if (first || b.cachedTextRevision != textRev) {
		b.text = ed->text;
		b.cachedTextRevision = textRev;
	}
	if (copyHistory && (first || b.cachedHistoryRevision != historyRev)) {
		b.history = ed->history;
		b.cachedHistoryRevision = historyRev;
	}
	if (first || b.cachedDiagnosticsRevision != diagnosticsRev) {
		b.diagnostics = internal->diagnostics;
		b.cachedDiagnosticsRevision = diagnosticsRev;
	}
	b.cursor = ed->cursor;
	b.selection = ed->selection;
	b.scrollLine = ed->scrollLine;
	b.scrollCol = ed->scrollCol;
	b.breakpoints = ed->breakpoints;
	b.dirty = internal->editorDirty;
	b.dirtyAt = internal->dirtyAt;
	if (b.status != internal->status)
		b.status = internal->status;
	b.statusError = internal->statusError;
	b.snapshotValid = true;
}


void ScriptPanel::restoreActiveBuffer() {
	if (internal->activeBuffer < 0 || internal->activeBuffer >= (int) internal->buffers.size())
		return;
	EditorBuffer& b = internal->buffers[internal->activeBuffer];
	internal->editorName = b.editorName;
	internal->panelEditKind = b.panelEditKind;
	internal->panelEditSubpatchId = b.panelEditSubpatchId;
	internal->panelEditName = b.panelEditName;
	internal->editorBaseline = b.baseline;
	internal->editor->setBufferText(b.text);
	internal->editor->cursor = b.cursor;
	internal->editor->selection = b.selection;
	internal->editor->scrollLine = b.scrollLine;
	internal->editor->scrollCol = b.scrollCol;
	internal->editor->history = b.history;
	internal->editor->breakpoints = b.breakpoints;
	internal->editor->cursorVisiblePending = false;
	internal->editor->hideCompletion();
	internal->editor->resetTransientCaches();
	internal->editor->hoverText.clear();
	internal->editor->hoverWord.clear();
	internal->editor->hoverWordStart = -1;
	internal->diagnostics = b.diagnostics;
	internal->diagnosticIndex = 0;
	internal->problemsExpanded = false;
	internal->editor->setDiagnostics(internal->diagnostics);
	internal->editorDirty = b.dirty;
	internal->dirtyAt = b.dirty ? nowSeconds() : 0.0;
	internal->status = b.status;
	internal->statusError = b.statusError;
	if (internal->nameField)
		internal->nameField->setText(b.nameField);
	if (internal->findVisible)
		updateFindSearch();
	else if (internal->editor)
		internal->editor->setSearch("", editor::SearchOptions());
	if (internal->editor) {
		b.cachedTextRevision = internal->editor->lineCache.revision();
		b.cachedHistoryRevision = internal->editor->history.revision();
		b.cachedDiagnosticsRevision = internal->editor->diagnosticsRevision;
		b.snapshotValid = true;
	}
}


void ScriptPanel::switchBuffer(int index) {
	if (index < 0 || index >= (int) internal->buffers.size())
		return;
	if (index == internal->activeBuffer)
		return;
	if (APP && APP->scene && APP->scene->document && APP->scene->document->debugActive())
		debugStop();
	snapshotActiveBuffer();
	internal->activeBuffer = index;
	restoreActiveBuffer();
	if (internal->tab != 1)
		showTab(1);
	syncDraft();
}


bool ScriptPanel::confirmDiscardBuffer(int index) {
	snapshotActiveBuffer();
	if (index < 0 || index >= (int) internal->buffers.size())
		return true;
	if (!internal->buffers[index].dirty)
		return true;
	EditorBuffer& b = internal->buffers[index];
	std::string name = b.panelEditKind != 0 ? b.panelEditName : b.editorName;
	if (name.empty())
		name = tr("Script.untitled");
	std::string msg = string::f(tr("Script.confirmDiscard").c_str(), name.c_str());
	if (!osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, msg.c_str()))
		return false;
	b.dirty = false;
	if (index == internal->activeBuffer)
		internal->editorDirty = false;
	return true;
}


void ScriptPanel::closeBuffer(int index) {
	if (index < 0 || index >= (int) internal->buffers.size())
		return;
	if (APP && APP->scene && APP->scene->document && APP->scene->document->debugActive())
		debugStop();
	snapshotActiveBuffer();
	if (!confirmDiscardBuffer(index))
		return;
	snapshotActiveBuffer();
	internal->buffers.erase(internal->buffers.begin() + index);
	if (internal->buffers.empty()) {
		internal->activeBuffer = -1;
		internal->editorName = "untitled.as";
		internal->panelEditKind = 0;
		internal->panelEditSubpatchId = 0;
		internal->panelEditName.clear();
		internal->autoBindSuppressed = false;
		internal->editor->setBufferText("");
		internal->editor->cursor = internal->editor->selection = 0;
		internal->editor->scrollLine = internal->editor->scrollCol = 0;
		internal->editor->history.clear();
		internal->editor->resetTransientCaches();
		internal->editor->refreshSearch();
		internal->editor->cursorVisiblePending = true;
		internal->editor->hideCompletion();
		clearErrorDiagnostics(internal);
		internal->editorDirty = false;
		internal->status.clear();
		internal->statusError = false;
		if (internal->nameField)
			internal->nameField->setText(internal->editorName);
		snapshotActiveBuffer();
	}
	else {
		if (internal->activeBuffer == index) {
			internal->activeBuffer = std::min(index, (int) internal->buffers.size() - 1);
			restoreActiveBuffer();
		}
		else if (internal->activeBuffer > index) {
			internal->activeBuffer--;
		}
	}
	syncDraft();
}


bool ScriptPanel::anyDirtyBuffers() {
	snapshotActiveBuffer(false);
	for (const EditorBuffer& b : internal->buffers) {
		if (b.dirty)
			return true;
	}
	return false;
}


bool ScriptPanel::confirmDiscardChanges() {
	if (!internal->editorDirty)
		return true;
	std::string name = internal->panelEditKind != 0 ? internal->panelEditName : internal->editorName;
	if (name.empty())
		name = tr("Script.untitled");
	std::string msg = string::f(tr("Script.confirmDiscard").c_str(), name.c_str());
	if (!osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, msg.c_str()))
		return false;
	internal->editorDirty = false;
	if (internal->activeBuffer >= 0 && internal->activeBuffer < (int) internal->buffers.size())
		internal->buffers[internal->activeBuffer].dirty = false;
	return true;
}


bool ScriptPanel::confirmQuit() {
	if (!anyDirtyBuffers())
		return true;
	int dirty = 0;
	for (const EditorBuffer& b : internal->buffers) {
		if (b.dirty)
			dirty++;
	}
	std::string msg = string::f(tr("Script.confirmQuit").c_str(), dirty);
	return osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, msg.c_str()) != 0;
}


void ScriptPanel::saveDraft() {
	if (!internal->editor)
		return;
	snapshotActiveBuffer(false);
	bool hasContent = internal->buffers.size() > 1;
	bool anyDirty = false;
	for (const EditorBuffer& b : internal->buffers) {
		if (b.dirty)
			anyDirty = true;
		if (!b.text.empty() || b.editorName != "untitled.as" || b.panelEditKind != 0 || (!b.nameField.empty() && b.nameField != "untitled.as"))
			hasContent = true;
	}
	if (!hasContent && !anyDirty) {
		clearDraft();
		return;
	}
	json_t* root = json_object();
	json_object_set_new(root, "version", json_integer(2));
	json_object_set_new(root, "active", json_integer(internal->activeBuffer));
	json_t* tabs = json_array();
	for (const EditorBuffer& b : internal->buffers) {
		json_t* tab = json_object();
		json_object_set_new(tab, "editorName", json_string(b.editorName.c_str()));
		json_object_set_new(tab, "nameField", json_string(b.nameField.c_str()));
		json_object_set_new(tab, "panelEditKind", json_integer(b.panelEditKind));
		json_object_set_new(tab, "panelEditSubpatchId", json_integer(b.panelEditSubpatchId));
		json_object_set_new(tab, "panelEditName", json_string(b.panelEditName.c_str()));
		json_object_set_new(tab, "source", json_stringn(b.text.data(), b.text.size()));
		json_object_set_new(tab, "cursor", json_integer(b.cursor));
		json_object_set_new(tab, "selection", json_integer(b.selection));
		json_object_set_new(tab, "scrollLine", json_integer(b.scrollLine));
		json_object_set_new(tab, "scrollCol", json_integer(b.scrollCol));
		json_object_set_new(tab, "dirty", json_boolean(b.dirty));
		json_object_set_new(tab, "status", json_string(b.status.c_str()));
		json_object_set_new(tab, "statusError", json_boolean(b.statusError));
		json_array_append_new(tabs, tab);
	}
	json_object_set_new(root, "tabs", tabs);
	char* dumped = json_dumps(root, JSON_COMPACT);
	json_decref(root);
	if (dumped) {
		try {
			std::string text(dumped);
			std::vector<uint8_t> data(text.begin(), text.end());
			std::string tmpPath = editorDraftPath() + ".tmp";
			system::writeFile(tmpPath, data);
			if (std::rename(tmpPath.c_str(), editorDraftPath().c_str()) != 0)
				system::writeFile(editorDraftPath(), data);
		}
		catch (...) {
		}
		free(dumped);
	}
	internal->draftSavedAt = nowSeconds();
}


void ScriptPanel::clearDraft() {
	system::remove(editorDraftPath());
	internal->draftSavedAt = -100.0;
}


void ScriptPanel::syncDraft() {
	if (!internal->editor)
		return;
	saveDraft();
}


void ScriptPanel::loadDraft() {
	if (!system::isFile(editorDraftPath()))
		return;
	if (system::getFileSize(editorDraftPath()) > 4u * 1024u * 1024u)
		return;
	std::vector<uint8_t> data;
	try {
		data = system::readFile(editorDraftPath());
	}
	catch (...) {
		return;
	}
	if (data.empty())
		return;
	std::string text(data.begin(), data.end());
	json_error_t jerr;
	json_t* root = json_loadb(text.data(), text.size(), 0, &jerr);
	if (!root || !json_is_object(root)) {
		if (root)
			json_decref(root);
		return;
	}
	internal->buffers.clear();
	internal->activeBuffer = -1;
	json_t* tabsJ = json_object_get(root, "tabs");
	if (tabsJ && json_is_array(tabsJ)) {
		size_t count = std::min<size_t>(json_array_size(tabsJ), 64u);
		for (size_t i = 0; i < count; i++) {
			json_t* tabJ = json_array_get(tabsJ, i);
			if (!tabJ || !json_is_object(tabJ))
				continue;
			json_t* sourceJ = json_object_get(tabJ, "source");
			if (!sourceJ || !json_is_string(sourceJ))
				continue;
			EditorBuffer b;
			b.text.assign(json_string_value(sourceJ), json_string_length(sourceJ));
			b.editorName = getString(tabJ, "editorName", "untitled.as");
			if (b.editorName.empty())
				b.editorName = "untitled.as";
			b.nameField = getString(tabJ, "nameField", b.editorName.c_str());
			b.panelEditKind = (int) getInt(tabJ, "panelEditKind", 0);
			b.panelEditSubpatchId = getInt(tabJ, "panelEditSubpatchId", 0);
			b.panelEditName = getString(tabJ, "panelEditName", "");
			b.cursor = (int) getInt(tabJ, "cursor", 0);
			b.selection = (int) getInt(tabJ, "selection", 0);
			b.scrollLine = (int) getInt(tabJ, "scrollLine", 0);
			b.scrollCol = (int) getInt(tabJ, "scrollCol", 0);
			b.dirty = getBool(tabJ, "dirty", false);
			b.status = getString(tabJ, "status", "");
			b.statusError = getBool(tabJ, "statusError", false);
			b.baseline = b.text;
			// Clean file buffers are reloaded from disk so external edits win over
			// the saved session snapshot.
			if (!b.dirty && b.panelEditKind == 0 && b.editorName != "untitled.as") {
				bool builtin = !scriptrepo::exists(b.editorName, false) && scriptrepo::exists(b.editorName, true);
				std::string fresh, readErr;
				if (scriptrepo::read(b.editorName, &fresh, builtin, &readErr))
					b.text = fresh;
			}
			int n = (int) b.text.size();
			b.cursor = std::max(0, std::min(b.cursor, n));
			b.selection = std::max(0, std::min(b.selection, n));
			internal->buffers.push_back(std::move(b));
		}
		int active = (int) getInt(root, "active", 0);
		json_decref(root);
		if (internal->buffers.empty())
			return;
		internal->activeBuffer = std::max(0, std::min(active, (int) internal->buffers.size() - 1));
		restoreActiveBuffer();
		bool anyDirty = false;
		for (const EditorBuffer& b : internal->buffers) {
			if (b.dirty)
				anyDirty = true;
		}
		if (anyDirty) {
			internal->status = string::f(tr("Script.draftRestored").c_str(),
				(internal->panelEditName.empty() ? internal->editorName : internal->panelEditName).c_str());
			internal->statusError = false;
		}
		else if (internal->buffers.size() > 1) {
			internal->status = string::f(tr("Script.sessionRestored").c_str(), (int) internal->buffers.size());
			internal->statusError = false;
		}
		internal->tab = 1;
		return;
	}
	// Legacy P0 single-buffer draft format.
	json_t* sourceJ = json_object_get(root, "source");
	if (!sourceJ || !json_is_string(sourceJ)) {
		json_decref(root);
		return;
	}
	EditorBuffer b;
	b.text.assign(json_string_value(sourceJ), json_string_length(sourceJ));
	b.editorName = getString(root, "editorName", "untitled.as");
	if (b.editorName.empty())
		b.editorName = "untitled.as";
	b.nameField = getString(root, "nameField", b.editorName.c_str());
	b.panelEditKind = (int) getInt(root, "panelEditKind", 0);
	b.panelEditSubpatchId = getInt(root, "panelEditSubpatchId", 0);
	b.panelEditName = getString(root, "panelEditName", "");
	b.baseline = b.text;
	b.dirty = true;
	json_decref(root);
	internal->buffers.push_back(std::move(b));
	internal->activeBuffer = 0;
	restoreActiveBuffer();
	internal->status = string::f(tr("Script.draftRestored").c_str(),
		(internal->panelEditName.empty() ? internal->editorName : internal->panelEditName).c_str());
	internal->statusError = false;
	internal->tab = 1;
}


void ScriptPanel::refreshLibrary() {
	std::string selectedName;
	if (internal->libSel >= 0 && internal->libSel < (int) internal->lib.size())
		selectedName = internal->lib[internal->libSel].name;
	internal->lib.clear();
	Document* doc = APP->scene ? APP->scene->document : NULL;
	json_t* metaJ = scriptrepo::metadata();
	auto metaFor = [&](const std::string& name) -> json_t* {
		json_t* obj = json_object_get(metaJ, name.c_str());
		return (obj && json_is_object(obj)) ? obj : NULL;
	};
	if (doc) {
		for (ScriptAttachment& s : doc->attachedScripts()) {
			LibItem it;
			it.name = s.name;
			it.builtin = s.builtin;
			it.attached = true;
			it.enabled = s.enabled;
			it.autorun = s.autorun;
			it.userPath = scriptrepo::userPathFor(s.name);
			it.userFileExists = scriptrepo::exists(s.name, false);
			if (it.userFileExists) {
				std::string fileSource, err;
				if (scriptrepo::read(s.name, &fileSource, false, &err))
					it.sourceDiffers = (fileSource != s.source);
			}
			it.hasOnTick = sourceHasOnTick(s.source) || s.hasOnTick;
			it.hasBuildPanel = sourceHasBuildPanel(s.source);
			std::string source = s.source;
			it.description = firstLineComment(source);
			if (json_t* meta = metaFor(s.name)) {
				std::string md = getString(meta, "description", "");
				if (!md.empty())
					it.description = md;
				it.tags = getString(meta, "tags", "");
				it.favorite = getBool(meta, "favorite", false);
			}
			internal->lib.push_back(it);
		}
	}
	json_t* listJ = scriptrepo::list();
	for (const char* key : {"user", "examples"}) {
		json_t* arr = json_object_get(listJ, key);
		if (!arr || !json_is_array(arr))
			continue;
		bool builtin = std::strcmp(key, "examples") == 0;
		size_t n = std::min<size_t>(json_array_size(arr), 512u);
		for (size_t i = 0; i < n; i++) {
			json_t* e = json_array_get(arr, i);
			LibItem it;
			it.name = getString(e, "name", "");
			it.builtin = builtin;
			it.modified = getNumber(e, "modified", 0.0);
			it.userPath = scriptrepo::pathForScript(it.name, builtin);
			if (!builtin) {
				if (json_t* meta = metaFor(it.name)) {
					it.description = getString(meta, "description", "");
					it.tags = getString(meta, "tags", "");
					it.favorite = getBool(meta, "favorite", false);
				}
			}
			std::string source, err;
			bool sourceOk = scriptrepo::read(it.name, &source, builtin, &err);
			if (sourceOk) {
				it.hasOnTick = sourceHasOnTick(source);
				it.hasBuildPanel = sourceHasBuildPanel(source);
				if (it.description.empty())
					it.description = firstLineComment(source);
			}
			if (!builtin && doc) {
				for (ScriptAttachment& s : doc->attachedScripts()) {
					if (s.name == it.name) {
						it.inPatch = true;
						it.patchEnabled = s.enabled;
						it.patchAutorun = s.autorun;
						if (sourceOk)
							it.sourceDiffers = (source != s.source);
						break;
					}
				}
			}
			internal->lib.push_back(it);
		}
	}
	json_decref(listJ);
	json_decref(metaJ);
	internal->libSel = -1;
	if (!selectedName.empty()) {
		for (int i = 0; i < (int) internal->lib.size(); i++) {
			if (internal->lib[i].name == selectedName) {
				internal->libSel = i;
				break;
			}
		}
	}
	if (internal->libSel < 0) {
		for (int i = 0; i < (int) internal->lib.size(); i++) {
			if (!internal->lib[i].attached) {
				internal->libSel = i;
				break;
			}
		}
	}
	internal->libLoaded = true;
}


void ScriptPanel::pushLog(const std::string& text, bool error, bool success) {
	if (text.empty())
		return;
	LogLine l;
	l.text = text;
	l.color = error ? theme::palette().danger : (success ? scriptPalette().success : theme::palette().text);
	internal->log.push_back(l);
	internal->logScroll = 0;
}


bool ScriptPanel::runToolByName(const std::string& name, bool builtin, bool revealConsole) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	std::string normalized = scriptrepo::normalizeName(name);
	if (!doc || normalized.empty())
		return false;
	std::string source, err;
	if (!scriptrepo::read(normalized, &source, builtin, &err)) {
		pushLog(err.empty() ? tr("Script.error.notFound") : err, true);
		return false;
	}
	auto t0 = std::chrono::steady_clock::now();
	std::string out, runErr;
	bool ok = doc->runScript(source, normalized, "script", true, &out, &runErr, 1500);
	auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	if (!out.empty())
		pushLog(out);
	if (!ok) {
		pushLog(runErr.empty() ? tr("Script.toolRunFailed") : runErr, true);
	}
	else {
		pushLog(string::f(tr("Script.executedIn").c_str(), (long long) ms), false, true);
	}
	if (revealConsole || !ok)
		showTab(0);
	return ok;
}


bool ScriptPanel::duplicateTool(const std::string& name, bool builtin, std::string* outName) {
	std::string created, err;
	if (!scriptrepo::duplicate(name, builtin, &created, &err)) {
		pushLog(err.empty() ? tr("Script.error.writeFailed") : err, true);
		return false;
	}
	refreshLibrary();
	selectLibraryItemByName(created);
	pushLog(string::f(tr("Script.toolsCreated").c_str(), created.c_str()), false, true);
	if (outName)
		*outName = created;
	return true;
}


bool ScriptPanel::useToolInPatch(const std::string& name, bool builtin) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return false;
	std::string toolName = scriptrepo::normalizeName(name);
	if (toolName.empty())
		return false;
	bool toolBuiltin = builtin;
	if (toolBuiltin) {
		std::string created;
		if (!duplicateTool(toolName, true, &created))
			return false;
		toolName = created;
		toolBuiltin = false;
		builtin = false;
	}
	else if (!scriptrepo::exists(toolName, false)) {
		// Allow re-activating a copy-only attached script.
		if (!doc->findAttachedScript(toolName)) {
			pushLog(tr("Script.error.notFound"), true);
			return false;
		}
	}
	int existing = -1;
	for (int i = 0; i < (int) doc->attachedScripts().size(); i++) {
		if (doc->attachedScripts()[i].name == toolName) {
			existing = i;
			break;
		}
	}
	if (existing >= 0) {
		if (!doc->attachedScripts()[existing].enabled)
			toggleAttachmentEnabled(existing);
		refreshLibrary();
		return true;
	}
	std::string source, err;
	if (!scriptrepo::read(toolName, &source, false, &err)) {
		pushLog(err.empty() ? tr("Script.error.notFound") : err, true);
		return false;
	}
	doc->attachScript(toolName, source, false, false);
	refreshLibrary();
	int index = -1;
	for (int i = 0; i < (int) doc->attachedScripts().size(); i++) {
		if (doc->attachedScripts()[i].name == toolName) {
			index = i;
			break;
		}
	}
	if (index < 0)
		return false;
	toggleAttachmentEnabled(index);
	return true;
}


void ScriptPanel::toggleAttachmentEnabled(int index) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc || index < 0 || index >= (int) doc->attachedScripts().size())
		return;
	ScriptAttachment& s = doc->attachedScripts()[index];
	if (s.enabled) {
		s.enabled = false;
		s.lastError.clear();
		pushLog(string::f(tr("Script.attachmentDisabled").c_str(), s.name.c_str()));
		refreshLibrary();
		return;
	}
	std::string out, err;
	bool ok = doc->runScript(s.source, s.name, "script", false, &out, &err, 1500);
	if (!out.empty())
		pushLog(out);
	if (!ok) {
		s.enabled = false;
		s.lastError = err.empty() ? tr("Script.toolRunFailed") : err;
		pushLog(s.lastError, true);
	}
	else {
		s.enabled = true;
		s.tickErrorCount = 0;
		s.lastError.clear();
		pushLog(string::f(tr("Script.attachmentEnabled").c_str(), s.name.c_str()), false, true);
	}
	refreshLibrary();
}


void ScriptPanel::toggleAttachmentAutorun(int index) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc || index < 0 || index >= (int) doc->attachedScripts().size())
		return;
	ScriptAttachment& s = doc->attachedScripts()[index];
	if (s.autorun) {
		s.autorun = false;
		refreshLibrary();
		return;
	}
	if (!sourceHasOnTick(s.source)) {
		pushLog(tr("Script.attachmentNoOnTick"), true);
		return;
	}
	if (!s.enabled) {
		toggleAttachmentEnabled(index);
		// toggleAttachmentEnabled may refresh the library but does not reallocate attachedScripts.
		if (index >= (int) doc->attachedScripts().size())
			return;
		if (!doc->attachedScripts()[index].enabled)
			return;
	}
	doc->attachedScripts()[index].autorun = true;
	doc->attachedScripts()[index].lastError.clear();
	refreshLibrary();
}


bool ScriptPanel::saveAttachedAsToolByName(const std::string& name, std::string* outName) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return false;
	ScriptAttachment* s = doc->findAttachedScript(name);
	if (!s) {
		std::string normalized = scriptrepo::normalizeName(name);
		s = doc->findAttachedScript(normalized);
	}
	if (!s)
		return false;
	std::string created, err;
	if (!scriptrepo::writeNewTool(s->name, s->source, &created, &err)) {
		pushLog(err.empty() ? tr("Script.error.writeFailed") : err, true);
		return false;
	}
	s->name = created;
	s->builtin = false;
	s->lastError.clear();
	refreshLibrary();
	selectLibraryItemByName(created);
	pushLog(string::f(tr("Script.patchCopiedToTool").c_str(), created.c_str()), false, true);
	if (outName)
		*outName = created;
	return true;
}


void ScriptPanel::saveAttachedAsTool(int index) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc || index < 0 || index >= (int) doc->attachedScripts().size())
		return;
	std::string sourceName = doc->attachedScripts()[index].name;
	std::string created;
	if (saveAttachedAsToolByName(sourceName, &created)) {
		openScript(created, false);
	}
}


void ScriptPanel::syncAttachmentFromTool(const std::string& name) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return;
	ScriptAttachment* s = doc->findAttachedScript(name);
	if (!s)
		return;
	std::string source, err;
	if (!scriptrepo::read(s->name, &source, false, &err)) {
		pushLog(err.empty() ? tr("Script.error.notFound") : err, true);
		return;
	}
	s->source = source;
	s->builtin = false;
	s->hasOnTick = sourceHasOnTick(source);
	s->tickErrorCount = 0;
	s->lastError.clear();
	refreshLibrary();
	pushLog(string::f(tr("Script.patchSyncDone").c_str(), s->name.c_str()), false, true);
}


bool ScriptPanel::runFavoriteTool(int index) {
	std::vector<std::string> favorites;
	for (const LibItem& it : internal->lib) {
		if (!it.attached && !it.builtin && it.favorite)
			favorites.push_back(it.name);
	}
	std::sort(favorites.begin(), favorites.end());
	if (index < 0 || index >= (int) favorites.size())
		return false;
	bool ok = runToolByName(favorites[index], false, false);
	show();
	showTab(0);
	return ok;
}


void ScriptPanel::selectLibraryItemByName(const std::string& name) {
	for (int i = 0; i < (int) internal->lib.size(); i++) {
		if (internal->lib[i].name == name) {
			internal->libSel = i;
			internal->ensureLibVisible = true;
			return;
		}
	}
}


void ScriptPanel::openScript(const std::string& name, bool builtin) {
	if (APP && APP->scene && APP->scene->document && APP->scene->document->debugActive())
		debugStop();
	std::string source, err;
	Document* doc = APP->scene ? APP->scene->document : NULL;
	bool ok = false;
	std::string normalized = scriptrepo::normalizeName(name);
	if (doc) {
		for (ScriptAttachment& s : doc->attachedScripts()) {
			if (s.name == normalized) {
				// A user tool file is the source of truth; attached copies are
				// patch snapshots. Fall back to the snapshot only when no file exists.
				if (!s.builtin && scriptrepo::exists(s.name, false)) {
					ok = scriptrepo::read(s.name, &source, false, &err);
					builtin = false;
				}
				else {
					source = s.source;
					ok = true;
					builtin = s.builtin;
				}
				break;
			}
		}
	}
	if (!ok)
		ok = scriptrepo::read(normalized, &source, builtin, &err);
	if (!ok) {
		LogLine l; l.text = err; l.color = theme::palette().danger; internal->log.push_back(l);
		return;
	}
	snapshotActiveBuffer();
	for (int i = 0; i < (int) internal->buffers.size(); i++) {
		EditorBuffer& b = internal->buffers[i];
		if (b.panelEditKind == 0 && b.editorName == normalized) {
			internal->activeBuffer = i;
			restoreActiveBuffer();
			showTab(1);
			return;
		}
	}
	bool reuse = false;
	if (internal->activeBuffer >= 0 && internal->activeBuffer < (int) internal->buffers.size()) {
		const EditorBuffer& cur = internal->buffers[internal->activeBuffer];
		reuse = (cur.panelEditKind == 0 && cur.editorName == "untitled.as" && cur.nameField == "untitled.as" &&
		         !cur.dirty && cur.text.empty());
	}
	EditorBuffer b;
	b.editorName = normalized;
	b.nameField = normalized;
	b.baseline = source;
	b.text = source;
	b.cursor = 0;
	b.selection = 0;
	b.dirty = false;
	if (reuse)
		internal->buffers[internal->activeBuffer] = b;
	else {
		internal->buffers.push_back(b);
		internal->activeBuffer = (int) internal->buffers.size() - 1;
	}
	internal->autoBindSuppressed = false;
	restoreActiveBuffer();
	internal->status.clear();
	internal->statusError = false;
	showTab(1);
	syncDraft();
}


void ScriptPanel::openPanelSource(bool presentation, int64_t subpatchId) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (doc && doc->debugActive())
		debugStop();
	if (!doc)
		return;
	std::string source, name;
	if (presentation) {
		subpatch::Info* info = doc->presentationInfo();
		if (!info)
			return;
		source = info->panelSource;
		name = info->panelName.empty() ? "presentation.as" : info->panelName;
	}
	else {
		subpatch::Manager& sm = subpatch::get();
		auto it = sm.subpatches.find(subpatchId);
		if (it == sm.subpatches.end())
			return;
		source = it->second.panelSource;
		name = it->second.panelName.empty() ? "panel.as" : it->second.panelName;
	}
	int kind = presentation ? 1 : 2;
	int64_t targetId = presentation ? 0 : subpatchId;
	snapshotActiveBuffer();
	for (int i = 0; i < (int) internal->buffers.size(); i++) {
		EditorBuffer& b = internal->buffers[i];
		if (b.panelEditKind == kind && b.panelEditSubpatchId == targetId) {
			internal->activeBuffer = i;
			restoreActiveBuffer();
			show();
			showTab(1);
			return;
		}
	}
	bool reuse = false;
	if (internal->activeBuffer >= 0 && internal->activeBuffer < (int) internal->buffers.size()) {
		const EditorBuffer& cur = internal->buffers[internal->activeBuffer];
		reuse = (cur.panelEditKind == 0 && cur.editorName == "untitled.as" && cur.nameField == "untitled.as" &&
		         !cur.dirty && cur.text.empty());
	}
	EditorBuffer b;
	b.panelEditKind = kind;
	b.panelEditSubpatchId = targetId;
	b.panelEditName = name;
	b.editorName = name;
	b.nameField = name;
	b.baseline = source;
	b.text = source;
	b.cursor = b.selection = 0;
	b.status = string::f(tr("Script.panelEditing").c_str(), name.c_str());
	b.statusError = false;
	if (reuse)
		internal->buffers[internal->activeBuffer] = b;
	else {
		internal->buffers.push_back(b);
		internal->activeBuffer = (int) internal->buffers.size() - 1;
	}
	restoreActiveBuffer();
	show();
	showTab(1);
	syncDraft();
}


void ScriptPanel::reloadActiveEditor() {
	if (APP && APP->scene && APP->scene->document && APP->scene->document->debugActive())
		debugStop();
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return;
	if (internal->panelEditKind != 0) {
		std::string source, name;
		if (internal->panelEditKind == 1) {
			subpatch::Info* info = doc->presentationInfo();
			if (!info)
				return;
			source = info->panelSource;
			name = info->panelName.empty() ? "presentation.as" : info->panelName;
		}
		else {
			subpatch::Manager& sm = subpatch::get();
			auto it = sm.subpatches.find(internal->panelEditSubpatchId);
			if (it == sm.subpatches.end()) {
				internal->status = tr("Script.error.notFound");
				internal->statusError = true;
				return;
			}
			source = it->second.panelSource;
			name = it->second.panelName.empty() ? "panel.as" : it->second.panelName;
		}
		if (!confirmDiscardChanges())
			return;
		internal->panelEditName = name;
		internal->editorName = name;
		if (internal->nameField)
			internal->nameField->setText(name);
		internal->loadingEditor = true;
		internal->editor->setText(source);
		internal->loadingEditor = false;
		internal->editor->resetHistory();
		internal->editor->resetView();
		clearErrorDiagnostics(internal);
		internal->editorDirty = false;
		internal->editorBaseline = source;
		internal->status = string::f(tr("Script.panelEditing").c_str(), name.c_str());
		internal->statusError = false;
		snapshotActiveBuffer();
		syncDraft();
		return;
	}
	std::string name = internal->editorName;
	std::string source, err;
	bool ok = false;
	bool builtin = false;
	for (ScriptAttachment& s : doc->attachedScripts()) {
		if (s.name == name) {
			if (!s.builtin && scriptrepo::exists(s.name, false)) {
				ok = scriptrepo::read(s.name, &source, false, &err);
				builtin = false;
			}
			else {
				source = s.source;
				ok = true;
				builtin = s.builtin;
			}
			break;
		}
	}
	if (!ok)
		ok = scriptrepo::read(name, &source, builtin, &err);
	if (!ok) {
		internal->status = err;
		internal->statusError = true;
		return;
	}
	if (!confirmDiscardChanges())
		return;
	internal->loadingEditor = true;
	internal->editor->setText(source);
	internal->loadingEditor = false;
	internal->editor->resetHistory();
	internal->editor->resetView();
	clearErrorDiagnostics(internal);
	internal->editorDirty = false;
	internal->editorBaseline = source;
	internal->editorName = name;
	internal->nameField->setText(name);
	internal->autoBindSuppressed = false;
	internal->status = tr("Script.loaded") + " " + name;
	internal->statusError = false;
	snapshotActiveBuffer();
	syncDraft();
}


bool ScriptPanel::applyPanelScript() {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc || internal->panelEditKind == 0)
		return false;
	std::string source = internal->editor->getText();
	if (source.empty()) {
		setErrorDiagnostics(internal, tr("Script.panelEmpty"));
		LogLine l; l.text = internal->status; l.color = theme::palette().danger; internal->log.push_back(l);
		return false;
	}
	json_t* req = json_object();
	json_object_set_new(req, "source", json_stringn(source.data(), source.size()));
	if (!internal->panelEditName.empty())
		json_object_set_new(req, "name", json_string(internal->panelEditName.c_str()));
	json_t* res = NULL;
	std::string err;
	bool ok = false;
	if (internal->panelEditKind == 1) {
		ok = doc->dispatchCall("presentation.set", req, true, &res, &err);
	}
	else {
		json_object_set_new(req, "id", json_integer(internal->panelEditSubpatchId));
		ok = doc->dispatchCall("subpatches.setPanel", req, true, &res, &err);
	}
	if (res)
		json_decref(res);
	json_decref(req);
	if (ok && doc->panels())
		doc->panels()->step();
	std::string perr;
	if (ok && doc->panels())
		perr = doc->panels()->panelError(internal->panelEditKind == 1 ? 0 : internal->panelEditSubpatchId);
	if (!ok) {
		std::string message = err.empty() ? "Could not apply panel script" : err;
		setErrorDiagnostics(internal, message);
		pushLogWithLocations(internal, message, theme::palette().danger);
		snapshotActiveBuffer();
		return false;
	}
	if (!perr.empty()) {
		setErrorDiagnostics(internal, perr);
		pushLogWithLocations(internal, perr, theme::palette().danger);
		snapshotActiveBuffer();
		return false;
	}
	clearErrorDiagnostics(internal);
	internal->editorDirty = false;
	internal->editorBaseline = source;
	internal->status = tr("Script.panelApplied");
	internal->statusError = false;
	LogLine l; l.text = internal->status; l.color = scriptPalette().success; internal->log.push_back(l);
	snapshotActiveBuffer();
	syncDraft();
	return true;
}


void ScriptPanel::syncEditorFromDocument(bool allowBind) {
	Document* doc = (APP && APP->scene) ? APP->scene->document : NULL;
	if (!doc || !internal || !internal->editor)
		return;
	auto applySource = [&](const std::string& source) {
		if (internal->editor->text != source) {
			internal->editor->setBufferText(source);
			int len = (int) source.size();
			internal->editor->cursor = std::max(0, std::min(internal->editor->cursor, len));
			internal->editor->selection = std::max(0, std::min(internal->editor->selection, len));
			internal->editor->history.clear();
			internal->editor->refreshSearch();
			internal->editor->hideCompletion();
			internal->editor->cursorVisiblePending = false;
		}
		internal->editorDirty = false;
		internal->editorBaseline = source;
	};
	auto persist = [&]() {
		snapshotActiveBuffer();
		saveDraft();
	};

	// Panel/presentation source scripts: live-synchronize with document/MCP edits.
	if (internal->panelEditKind == 1 || internal->panelEditKind == 2) {
		const std::string* sourcePtr = NULL;
		std::string name;
		bool exists = false;
		if (internal->panelEditKind == 1) {
			subpatch::Info* info = doc->presentationInfo();
			if (info) {
				exists = true;
				sourcePtr = &info->panelSource;
				name = info->panelName.empty() ? "presentation.as" : info->panelName;
			}
			else {
				name = "presentation.as";
			}
		}
		else {
			subpatch::Manager& sm = subpatch::get();
			auto it = sm.subpatches.find(internal->panelEditSubpatchId);
			if (it != sm.subpatches.end()) {
				exists = true;
				sourcePtr = &it->second.panelSource;
				name = it->second.panelName.empty() ? "panel.as" : it->second.panelName;
			}
			else {
				name = internal->panelEditName.empty() ? "panel.as" : internal->panelEditName;
			}
		}
		if (!exists || !sourcePtr || sourcePtr->empty()) {
			// Panel/presentation was cleared or removed: release the binding.
			if (!internal->editorDirty) {
				applySource("");
				internal->panelEditKind = 0;
				internal->panelEditSubpatchId = 0;
				internal->panelEditName.clear();
				internal->editorName = "untitled.as";
				internal->nameField->setText(internal->editorName);
				internal->status.clear();
				internal->statusError = false;
				internal->autoBindSuppressed = false;
				persist();
			}
			return;
		}
		if (*sourcePtr != internal->editorBaseline && !internal->editorDirty) {
			applySource(*sourcePtr);
			internal->editorName = name;
			internal->panelEditName = name;
			internal->nameField->setText(name);
			internal->status = string::f(tr("Script.panelEditing").c_str(), name.c_str());
			internal->statusError = false;
			persist();
		}
		return;
	}
	double now = system::getTime();
	bool checkFiles = allowBind || internal->lastSourceCheck < 0.0 || now - internal->lastSourceCheck >= 0.5;
	if (checkFiles)
		internal->lastSourceCheck = now;
	// Script tool currently open: refresh when changed on disk. If the script is
	// also attached to the patch, the user file remains the source of truth and
	// the attached snapshot is synchronized explicitly (Save / Sync patch).
	if (internal->editorName != "untitled.as") {
		if (checkFiles && !internal->editorDirty) {
			ScriptAttachment* attached = NULL;
			for (ScriptAttachment& s : doc->attachedScripts()) {
				if (s.name == internal->editorName) {
					attached = &s;
					break;
				}
			}
			if (attached && !scriptrepo::exists(internal->editorName, false)) {
				internal->polledScriptName.clear();
				if (attached->source != internal->editorBaseline) {
					applySource(attached->source);
					internal->status.clear();
					internal->statusError = false;
					persist();
				}
				return;
			}
			double mtime = -1.0;
			long long size = -1;
			bool builtin = false;
			bool statOk = scriptrepo::statScript(internal->editorName, false, &mtime, &size);
			if (!statOk) {
				builtin = true;
				statOk = scriptrepo::statScript(internal->editorName, true, &mtime, &size);
			}
			if (!statOk)
				return;
			if (internal->polledScriptName == internal->editorName &&
			    internal->polledMtime == mtime && internal->polledSize == size)
				return;
			std::string source, err;
			if (!scriptrepo::read(internal->editorName, &source, builtin, &err))
				return;
			internal->polledScriptName = internal->editorName;
			internal->polledMtime = mtime;
			internal->polledSize = size;
			if (source != internal->editorBaseline) {
				applySource(source);
				internal->status.clear();
				internal->statusError = false;
				persist();
			}
		}
		return;
	}
	return;
}


void ScriptPanel::runEditor() {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return;
	std::string name = internal->nameField ? trim(internal->nameField->getText()) : "";
	if (name.empty())
		name = internal->editorName.empty() ? "untitled.as" : internal->editorName;
	std::string out, err;
	auto t0 = std::chrono::steady_clock::now();
	bool ok = doc->runScript(internal->editor->getText(), scriptrepo::normalizeName(name), "script", true, &out, &err, 1500);
	auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
	if (!out.empty()) {
		LogLine l; l.text = out; l.color = theme::palette().text; internal->log.push_back(l);
	}
	if (!ok) {
		setErrorDiagnostics(internal, err);
		pushLogWithLocations(internal, err, theme::palette().danger);
		internal->consoleAutoScrollError = true;
		if (internal->editorSplitConsole)
			internal->consoleErrorsOnly = true;
	}
	else {
		clearErrorDiagnostics(internal);
		internal->status = string::f(tr("Script.executedIn").c_str(), (long long) ms);
		internal->statusError = false;
		internal->consoleAutoScrollError = true;
		internal->consoleErrorsOnly = false;
	}
	snapshotActiveBuffer();
	refreshLibrary();
}


void ScriptPanel::saveEditor(const std::string& name) {
	if (internal->panelEditKind != 0) {
		applyPanelScript();
		return;
	}
	std::string target = name;
	if (target.empty() && internal->nameField)
		target = trim(internal->nameField->getText());
	if (target.empty())
		target = internal->editorName;
	std::string normalized = scriptrepo::normalizeName(target);
	if (normalized.empty()) {
		internal->status = tr("Script.invalidName");
		internal->statusError = true;
		return;
	}
	std::string err;
	const std::string& source = internal->editor->text;
	if (!scriptrepo::write(normalized, source, &err)) {
		internal->status = err;
		internal->statusError = true;
		LogLine l; l.text = err; l.color = theme::palette().danger; internal->log.push_back(l);
		return;
	}
	// Keep a patch-attached copy in sync with the saved user script.
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (doc) {
		if (ScriptAttachment* attachment = doc->findAttachedScript(normalized)) {
			attachment->source = source;
			attachment->builtin = false;
			attachment->hasOnTick = sourceHasOnTick(source);
			attachment->tickErrorCount = 0;
			attachment->lastError.clear();
		}
	}
	internal->editorName = normalized;
	internal->editorDirty = false;
	internal->editorBaseline = source;
	if (internal->nameField)
		internal->nameField->setText(normalized);
	internal->status = string::f(tr("Script.savedStatus").c_str(), normalized.c_str());
	internal->statusError = false;
	snapshotActiveBuffer();
	syncDraft();
	refreshLibrary();
}


void ScriptPanel::jumpToLocation(int line, int col) {
	showTab(1);
	internal->editor->goToLocation(line, col);
	if (APP && APP->event)
		APP->event->setSelectedWidget(internal->editor);
}


void ScriptPanel::jumpToDiagnostic(int index) {
	if (internal->diagnostics.empty())
		return;
	int n = (int) internal->diagnostics.size();
	index = ((index % n) + n) % n;
	internal->diagnosticIndex = index;
	const editor::Diagnostic& d = internal->diagnostics[index];
	if (d.line > 0)
		jumpToLocation(d.line, d.column);
}


static std::string buildDebugInfo(Document* doc, int* linesOut) {
	if (linesOut)
		*linesOut = 0;
	if (!doc)
		return "";
	std::string stack = doc->debugStack();
	std::string vars = doc->debugVariables();
	std::string combined = stack;
	if (!vars.empty()) {
		if (!combined.empty())
			combined += "\n";
		combined += vars;
	}
	if (combined.empty())
		return "";
	std::string out;
	int lines = 0;
	size_t start = 0;
	while (start <= combined.size() && lines < 4) {
		size_t nl = combined.find('\n', start);
		if (nl == std::string::npos)
			nl = combined.size();
		std::string line = combined.substr(start, nl - start);
		if (!line.empty()) {
			if (lines > 0)
				out += "\n";
			out += line;
			lines++;
		}
		if (nl == combined.size())
			break;
		start = nl + 1;
	}
	if (linesOut)
		*linesOut = lines;
	return out;
}


void ScriptPanel::debugStartOrContinue() {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc || !internal->editor)
		return;
	if (doc->debugActive()) {
		debugResume(doc::DEBUG_CONTINUE);
		return;
	}
	if (internal->panelEditKind != 0) {
		internal->status = tr("Script.debugUnavailable");
		internal->statusError = true;
		return;
	}
	std::string name = internal->nameField ? trim(internal->nameField->getText()) : "";
	if (name.empty())
		name = internal->editorName.empty() ? "untitled.as" : internal->editorName;
	std::string out, err;
	bool paused = false;
	std::set<int> bps = internal->editor->breakpoints;
	bool ok = doc->debugStart(internal->editor->getText(), scriptrepo::normalizeName(name), bps, true, &out, &err, &paused);
	internal->debugOutputLen = 0;
	if (!out.empty()) {
		LogLine l(out, theme::palette().text);
		internal->log.push_back(l);
		internal->debugOutputLen = out.size();
	}
	if (!ok) {
		internal->debugActive = false;
		internal->debugInfo.clear();
		internal->debugInfoLines = 0;
		internal->editor->setDebugLine(0);
		setErrorDiagnostics(internal, err);
		pushLogWithLocations(internal, err, theme::palette().danger);
		snapshotActiveBuffer();
		return;
	}
	if (paused) {
		internal->debugActive = true;
		internal->debugLine = doc->debugLine();
		internal->editor->setDebugLine(internal->debugLine);
		internal->status = string::f(tr("Script.debugPaused").c_str(), internal->debugLine);
		internal->statusError = false;
		clearErrorDiagnostics(internal);
		internal->debugInfo = buildDebugInfo(doc, &internal->debugInfoLines);
		LogLine l(string::f(tr("Script.debugPaused").c_str(), internal->debugLine), scriptPalette().warning);
		internal->log.push_back(l);
		std::string stack = doc->debugStack();
		if (!stack.empty()) {
			LogLine sl(stack, theme::palette().muted);
			internal->log.push_back(sl);
		}
		std::string vars = doc->debugVariables();
		if (!vars.empty()) {
			LogLine vl(vars, theme::palette().text);
			internal->log.push_back(vl);
		}
		jumpToLocation(internal->debugLine, 1);
	}
	else {
		internal->debugActive = false;
		internal->debugInfo.clear();
		internal->debugInfoLines = 0;
		internal->editor->setDebugLine(0);
		clearErrorDiagnostics(internal);
		internal->status = tr("Script.debugFinished");
		internal->statusError = false;
	}
	snapshotActiveBuffer();
	refreshLibrary();
}


void ScriptPanel::debugResume(doc::DebugResumeMode mode) {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc || !doc->debugActive())
		return;
	std::string out, err;
	bool paused = false, finished = false;
	bool ok = doc->debugResume(mode, &out, &err, &paused, &finished);
	if (out.size() > internal->debugOutputLen) {
		std::string chunk = out.substr(internal->debugOutputLen);
		internal->debugOutputLen = out.size();
		if (!chunk.empty()) {
			LogLine l(chunk, theme::palette().text);
			internal->log.push_back(l);
		}
	}
	if (!ok) {
		internal->debugActive = false;
		internal->debugInfo.clear();
		internal->debugInfoLines = 0;
		internal->editor->setDebugLine(0);
		setErrorDiagnostics(internal, err);
		pushLogWithLocations(internal, err, theme::palette().danger);
		snapshotActiveBuffer();
		return;
	}
	if (paused) {
		internal->debugActive = true;
		internal->debugLine = doc->debugLine();
		internal->editor->setDebugLine(internal->debugLine);
		internal->status = string::f(tr("Script.debugPaused").c_str(), internal->debugLine);
		internal->statusError = false;
		clearErrorDiagnostics(internal);
		internal->debugInfo = buildDebugInfo(doc, &internal->debugInfoLines);
		LogLine l(string::f(tr("Script.debugPaused").c_str(), internal->debugLine), scriptPalette().warning);
		internal->log.push_back(l);
		std::string stack = doc->debugStack();
		if (!stack.empty()) {
			LogLine sl(stack, theme::palette().muted);
			internal->log.push_back(sl);
		}
		std::string vars = doc->debugVariables();
		if (!vars.empty()) {
			LogLine vl(vars, theme::palette().text);
			internal->log.push_back(vl);
		}
		jumpToLocation(internal->debugLine, 1);
	}
	else {
		internal->debugActive = false;
		internal->debugInfo.clear();
		internal->debugInfoLines = 0;
		internal->editor->setDebugLine(0);
		clearErrorDiagnostics(internal);
		internal->status = tr("Script.debugFinished");
		internal->statusError = false;
	}
	snapshotActiveBuffer();
}


void ScriptPanel::debugStop() {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (doc && doc->debugActive())
		doc->debugStop();
	internal->debugActive = false;
	internal->debugInfo.clear();
	internal->debugInfoLines = 0;
	if (internal->editor)
		internal->editor->setDebugLine(0);
	internal->status = tr("Script.debugStopped");
	internal->statusError = false;
	snapshotActiveBuffer();
}


void ScriptPanel::checkEditor() {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc || !internal->editor)
		return;
	std::string name = internal->nameField ? trim(internal->nameField->getText()) : "";
	if (name.empty())
		name = internal->editorName.empty() ? "untitled.as" : internal->editorName;
	std::string diagnostics, err;
	std::string mode = internal->panelEditKind != 0 ? "panel" : "script";
	bool ok = doc->checkScript(internal->editor->getText(), scriptrepo::normalizeName(name), mode, &diagnostics, &err);
	std::string text = ok ? diagnostics : (err.empty() ? diagnostics : err);
	internal->diagnostics = editor::parseDiagnostics(text);
	internal->diagnosticIndex = 0;
	internal->problemsExpanded = false;
	internal->editor->setDiagnostics(internal->diagnostics);
	if (ok) {
		if (internal->diagnostics.empty()) {
			internal->status = tr("Script.checkOk");
			internal->statusError = false;
		}
		else {
			int warnings = (int) internal->diagnostics.size();
			internal->status = string::f(tr("Script.checkWarnings").c_str(), warnings);
			internal->statusError = false;
			pushLogWithLocations(internal, diagnostics, scriptPalette().warning);
		}
	}
	else {
		internal->status = internal->diagnostics.empty() ? err : diagnosticText(editor::firstDiagnostic(internal->diagnostics));
		internal->statusError = true;
		pushLogWithLocations(internal, text, theme::palette().danger);
		internal->consoleAutoScrollError = true;
		if (internal->editorSplitConsole)
			internal->consoleErrorsOnly = true;
	}
	snapshotActiveBuffer();
}


void ScriptPanel::openFind(bool replaceMode) {
	show();
	if (internal->tab != 1)
		showTab(1);
	internal->findVisible = true;
	internal->replaceVisible = replaceMode;
	if (internal->editor && internal->findField) {
		std::string selected = internal->editor->getSelectedText();
		if (!selected.empty() && selected.size() < 200 && selected.find('\n') == std::string::npos)
			internal->findField->setText(selected);
	}
	updateFindSearch();
	if (APP && APP->event) {
		APP->event->setSelectedWidget(internal->findField);
		if (internal->findField)
			internal->findField->selectAll();
	}
}


void ScriptPanel::closeFind() {
	internal->findVisible = false;
	internal->replaceVisible = false;
	if (internal->editor) {
		editor::SearchOptions opts;
		opts.caseSensitive = internal->findCaseSensitive;
		opts.wholeWord = internal->findWholeWord;
		opts.regex = internal->findRegex;
		internal->editor->setSearch("", opts);
	}
	if (APP && APP->event)
		APP->event->setSelectedWidget(internal->editor);
}


void ScriptPanel::updateFindSearch() {
	if (!internal->editor)
		return;
	editor::SearchOptions opts;
	opts.caseSensitive = internal->findCaseSensitive;
	opts.wholeWord = internal->findWholeWord;
	opts.regex = internal->findRegex;
	internal->editor->setSearch(internal->findField ? internal->findField->getText() : "", opts);
}


void ScriptPanel::createNewEditor() {
	if (APP && APP->scene && APP->scene->document && APP->scene->document->debugActive())
		debugStop();
	snapshotActiveBuffer();
	internal->autoBindSuppressed = true;
	internal->editorBaseline.clear();
	bool reuse = false;
	if (internal->activeBuffer >= 0 && internal->activeBuffer < (int) internal->buffers.size()) {
		const EditorBuffer& cur = internal->buffers[internal->activeBuffer];
		reuse = (cur.panelEditKind == 0 && cur.editorName == "untitled.as" && cur.nameField == "untitled.as" &&
		         !cur.dirty && cur.text.empty());
	}
	EditorBuffer b;
	if (reuse)
		internal->buffers[internal->activeBuffer] = b;
	else {
		internal->buffers.push_back(b);
		internal->activeBuffer = (int) internal->buffers.size() - 1;
	}
	restoreActiveBuffer();
	internal->status.clear();
	internal->statusError = false;
	showTab(1);
	syncDraft();
}


void ScriptPanel::openGoToLine() {
	openPalette(":");
}


void ScriptPanel::openPalette(const std::string& initial) {
	show();
	internal->paletteVisible = true;
	if (internal->paletteField) {
		internal->paletteField->setText(initial);
		internal->paletteField->cursor = internal->paletteField->selection = (int) internal->paletteField->text.size();
	}
	refreshLibrary();
	rebuildPalette();
	if (APP && APP->event)
		APP->event->setSelectedWidget(internal->paletteField);
}


void ScriptPanel::closePalette() {
	internal->paletteVisible = false;
	internal->paletteRows.clear();
	internal->paletteIndex = 0;
	if (internal->paletteField)
		internal->paletteField->setText("");
	if (APP && APP->event) {
		if (internal->tab == 1)
			APP->event->setSelectedWidget(internal->editor);
		else if (internal->tab == 0)
			APP->event->setSelectedWidget(internal->consoleInput);
		else
			APP->event->setSelectedWidget(this);
	}
}


void ScriptPanel::executePaletteRow(int index) {
	if (index < 0 || index >= (int) internal->paletteRows.size())
		return;
	std::function<void()> action = internal->paletteRows[index].action;
	closePalette();
	if (action)
		action();
}


void ScriptPanel::rebuildPalette() {
	internal->paletteRows.clear();
	internal->paletteIndex = 0;
	if (!internal->paletteField || !internal->editor)
		return;
	std::string query = trim(internal->paletteField->getText());
	std::string lower = lowerStr(query);
	auto contains = [&](const std::string& s) {
		return lower.empty() || lowerStr(s).find(lower) != std::string::npos;
	};
	auto addRow = [&](const std::string& label, const std::string& detail, std::function<void()> action) {
		internal->paletteRows.push_back(PaletteRow{label, detail, action});
	};

	if (!query.empty() && query[0] == ':') {
		std::string rest = trim(query.substr(1));
		bool digits = !rest.empty();
		for (char c : rest) {
			if (c < '0' || c > '9') {
				digits = false;
				break;
			}
		}
		if (digits) {
			int line = std::max(1, atoi(rest.c_str()));
			std::string label = string::f(tr("Script.goToLineResult").c_str(), line);
			addRow(label, string::f(tr("Script.lineCol").c_str(), line, 1), [this, line]() {
				if (internal->editor)
					internal->editor->goToLocation(line, 1);
				showTab(1);
			});
		}
		return;
	}

	if (!query.empty() && query[0] == '@') {
		std::string symQuery = lowerStr(trim(query.substr(1)));
		const std::vector<editor::SymbolInfo>& symbols = internal->editor->symbolsCached();
		for (const editor::SymbolInfo& sym : symbols) {
			if (!symQuery.empty() && lowerStr(sym.name).find(symQuery) == std::string::npos)
				continue;
			addRow(sym.name, sym.kind + " · L" + std::to_string(sym.line), [this, sym]() {
				jumpToLocation(sym.line, 1);
			});
			if (internal->paletteRows.size() >= 80)
				break;
		}
		return;
	}

	auto addCommand = [&](const std::string& label, const std::string& detail, std::function<void()> fn) {
		if (contains(label) || contains(detail))
			addRow(label, detail, fn);
	};
	if (internal->panelEditKind != 0) {
		addCommand(tr("Script.applyPanel"), "Ctrl/Cmd+Enter", [this]() { applyPanelScript(); });
	}
	else {
		addCommand(tr("Script.run"), "Ctrl/Cmd+Enter", [this]() { runEditor(); });
	}
	addCommand(tr("Script.check"), "Ctrl/Cmd+Shift+C", [this]() { checkEditor(); });
	addCommand(tr("Script.save"), "Ctrl/Cmd+S", [this]() { saveEditor(); });
	addCommand(tr("Script.new"), "", [this]() { createNewEditor(); });
	addCommand(tr("Script.find"), "Ctrl/Cmd+F", [this]() { openFind(false); });
	addCommand(tr("Script.replace"), "Ctrl/Cmd+H", [this]() { openFind(true); });
	addCommand(tr("Script.format"), "Shift+Alt+F", [this]() { internal->editor->formatDocument(); });
	addCommand(tr("Script.toggleComment"), "Ctrl/Cmd+/", [this]() { internal->editor->toggleComment(); });
	addCommand(tr("Script.undoText"), "Ctrl/Cmd+Z", [this]() { internal->editor->undo(); });
	addCommand(tr("Script.redoText"), "Ctrl/Cmd+Shift+Z", [this]() { internal->editor->redo(); });
	addCommand(tr("Script.goToLine"), "Ctrl/Cmd+G", [this]() { openPalette(":"); });
	addCommand(tr("Script.reload"), "", [this]() { reloadActiveEditor(); });
	addCommand(tr("Script.goToDefinition"), "F12 / Cmd+Click", [this]() { internal->editor->goToDefinition(); });
	addCommand(tr("Script.renameSymbol"), "", [this]() {
		int s = 0, e = 0;
		std::string current = editor::wordAt(internal->editor->text, internal->editor->cursor, &s, &e);
		if (current.empty() && internal->editor->cursor > 0)
			current = editor::wordAt(internal->editor->text, internal->editor->cursor - 1, &s, &e);
		char* result = osdialog_prompt(OSDIALOG_INFO, tr("Script.renamePrompt").c_str(), current.c_str());
		if (!result)
			return;
		std::string newName = trim(result);
		free(result);
		if (newName.empty())
			return;
		int count = internal->editor->renameSymbolAtCursor(newName);
		internal->status = string::f(tr("Script.renamedCount").c_str(), count);
		internal->statusError = (count == 0);
		snapshotActiveBuffer();
	});
	auto zoomEditor = [this](float delta) {
		float newSize = delta == 0.f ? 12.5f : internal->editor->fontSize + delta;
		internal->editor->setFontSize(newSize);
		saveEditorPrefs(internal->editor->fontSize, internal->editorSplitConsole, internal->editorSplitRatio);
	};
	addCommand(tr("Script.zoomIn"), "Ctrl/Cmd+=", [zoomEditor]() mutable { zoomEditor(1.f); });
	addCommand(tr("Script.zoomOut"), "Ctrl/Cmd+-", [zoomEditor]() mutable { zoomEditor(-1.f); });
	addCommand(tr("Script.zoomReset"), "Ctrl/Cmd+0", [zoomEditor]() mutable { zoomEditor(0.f); });
	addCommand(tr("Script.debugContinue"), "F5", [this]() { debugStartOrContinue(); });
	addCommand(tr("Script.debugStop"), "Shift+F5", [this]() { debugStop(); });
	addCommand(tr("Script.debugOver"), "F10", [this]() { debugResume(doc::DEBUG_STEP_OVER); });
	addCommand(tr("Script.debugInto"), "F11", [this]() { debugResume(doc::DEBUG_STEP_INTO); });
	addCommand(tr("Script.debugOut"), "Shift+F11", [this]() { debugResume(doc::DEBUG_STEP_OUT); });
	// Snippets / templates.
	addCommand(tr("Script.snippet.for"), "", [this]() {
		internal->editor->insertSnippet("for (int i = 0; i < count; i++) {\n  $0\n}");
	});
	addCommand(tr("Script.snippet.if"), "", [this]() {
		internal->editor->insertSnippet("if () {\n  $0\n}");
	});
	addCommand(tr("Script.snippet.while"), "", [this]() {
		internal->editor->insertSnippet("while () {\n  $0\n}");
	});
	addCommand(tr("Script.snippet.function"), "", [this]() {
		internal->editor->insertSnippet("void name() {\n  $0\n}");
	});
	addCommand(tr("Script.snippet.onTick"), "", [this]() {
		internal->editor->insertSnippet("void onTick(double dt) {\n  $0\n}");
	});
	addCommand(tr("Script.snippet.buildPanel"), "", [this]() {
		internal->editor->insertSnippet("bool buildPanel(Panel@ p) {\n  $0\n  return true;\n}");
	});

	addCommand(tr("Script.paletteTools"), "", [this]() { showTab(2); });
	addCommand(tr("Script.palettePatch"), "", [this]() { showTab(3); });

	// Tools and examples: open or run directly from the command palette.
	for (const LibItem& it : internal->lib) {
		if (it.attached)
			continue;
		if (!contains(it.name) && !contains(it.description))
			continue;
		std::string detail = it.builtin ? tr("Script.example") : tr("Script.user");
		addRow(it.name, detail, [this, it]() {
			if (it.builtin) {
				std::string created;
				if (duplicateTool(it.name, true, &created))
					openScript(created, false);
			}
			else {
				openScript(it.name, false);
			}
		});
		if (!it.builtin) {
			std::string runLabel = string::f(tr("Script.paletteRunTool").c_str(), it.name.c_str());
			addRow(runLabel, tr("Script.run"), [this, it]() { runToolByName(it.name, false, true); });
		}
		if (internal->paletteRows.size() >= 80)
			break;
	}
}


static bool completionLabelHasPrefix(const std::string& label, const std::string& lowerPrefix) {
	if (lowerPrefix.empty())
		return true;
	if (label.size() < lowerPrefix.size())
		return false;
	for (size_t i = 0; i < lowerPrefix.size(); i++) {
		if ((char) std::tolower((unsigned char) label[i]) != lowerPrefix[i])
			return false;
	}
	return true;
}


std::string ScriptPanel::hoverDocFor(const std::string& word) {
	if (word.empty())
		return "";
	if (editor::LineCache::keywords().count(word))
		return tr("Script.keyword") + ": " + word;
	if (editor::LineCache::types().count(word))
		return tr("Script.type") + ": " + word;
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return "";
	ensureApiIndex(internal, false);
	auto it = internal->apiByName.find(word);
	if (it == internal->apiByName.end())
		return "";
	std::string result;
	std::string signatures;
	for (int idx : it->second) {
		if (idx < 0 || idx >= (int) internal->apiEntries.size())
			continue;
		const ApiEntry& entry = internal->apiEntries[idx];
		if (signatures.find(entry.signature) == std::string::npos) {
			if (!signatures.empty())
				signatures += "\n";
			signatures += entry.signature.empty() ? word : entry.signature;
		}
		if (!entry.description.empty() && result.find(entry.description) == std::string::npos) {
			if (!result.empty())
				result += "\n";
			result += entry.description;
		}
		if (signatures.size() > 400)
			break;
	}
	if (!signatures.empty())
		result = signatures + (result.empty() ? "" : "\n" + result);
	return result;
}


std::string ScriptPanel::signatureHelpFor(const std::string& name, int argIndex) {
	if (name.empty())
		return "";
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return "";
	ensureApiIndex(internal, false);
	auto it = internal->apiByName.find(name);
	if (it == internal->apiByName.end())
		return "";
	std::string result;
	for (int idx : it->second) {
		if (result.size() >= 360)
			break;
		if (idx < 0 || idx >= (int) internal->apiEntries.size())
			continue;
		const ApiEntry& entry = internal->apiEntries[idx];
		if (entry.kind != "function" && entry.kind != "method" && entry.kind != "type")
			continue;
		if (entry.signature.empty() || result.find(entry.signature) != std::string::npos)
			continue;
		if (!result.empty())
			result += "\n";
		result += entry.signature;
	}
	if (!result.empty())
		result += "\narg " + std::to_string(argIndex + 1);
	return result;
}


std::vector<editor::CompletionItem> ScriptPanel::completionItemsFor(const editor::CompletionContext& ctx) {
	std::vector<editor::CompletionItem> items;
	using editor::CompletionItem;
	using editor::CompletionKind;
	std::string lowerPrefix = lowerStr(ctx.prefix);
	for (const std::string& kw : editor::LineCache::keywords()) {
		if (editor::LineCache::types().count(kw))
			continue;
		if (!completionLabelHasPrefix(kw, lowerPrefix))
			continue;
		items.push_back(editor::makeCompletionItem(kw, "keyword", "", CompletionKind::Keyword));
	}
	for (const std::string& ty : editor::LineCache::types()) {
		if (!completionLabelHasPrefix(ty, lowerPrefix))
			continue;
		items.push_back(editor::makeCompletionItem(ty, "type", "", CompletionKind::Type));
	}
	static const char* builtinGlobals[] = {
		"rack", "scripts", "state", "panel", "canvas", "print", "println", "warn", "error", "help", "assert"
	};
	for (const char* b : builtinGlobals) {
		if (!completionLabelHasPrefix(b, lowerPrefix))
			continue;
		items.push_back(editor::makeCompletionItem(b, "global", "", CompletionKind::Variable));
	}
	static const char* snippetLabels[] = {"snippet: for loop", "snippet: if block", "snippet: while loop", "snippet: function", "snippet: onTick", "snippet: buildPanel"};
	static const char* snippetBodies[] = {
		"for (int i = 0; i < count; i++) {\n  $0\n}",
		"if () {\n  $0\n}",
		"while () {\n  $0\n}",
		"void name() {\n  $0\n}",
		"void onTick(double dt) {\n  $0\n}",
		"bool buildPanel(Panel@ p) {\n  $0\n  return true;\n}",
	};
	for (int i = 0; i < 6; i++) {
		if (!completionLabelHasPrefix(snippetLabels[i], lowerPrefix))
			continue;
		items.push_back(editor::makeCompletionItem(snippetLabels[i], "snippet", "", CompletionKind::Snippet, snippetBodies[i]));
	}

	for (const editor::SymbolInfo& sym : internal->editor->symbolsCached()) {
		if (!completionLabelHasPrefix(sym.name, lowerPrefix))
			continue;
		CompletionKind kind = sym.kind == "function" ? CompletionKind::Function :
		                      sym.kind == "type" ? CompletionKind::Type : CompletionKind::Variable;
		items.push_back(editor::makeCompletionItem(sym.name, sym.kind, "", kind));
	}

	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return items;
	ensureApiIndex(internal, false);

	if (ctx.afterDot) {
		std::string targetCategory;
		const std::string& qual = ctx.qualifier;
		if (qual == "rack")
			targetCategory = "Rack";
		else if (qual == "scripts")
			targetCategory = "Scripts";
		else if (qual == "panel")
			targetCategory = "Panel";
		else if (qual == "canvas")
			targetCategory = "Canvas";
		else if (qual == "audio")
			targetCategory = "AudioAPI";
		else {
			internal->editor->ensureLineCache();
			targetCategory = editor::inferVariableType(internal->editor->lineCache, qual);
			if (targetCategory.empty() && editor::LineCache::types().count(qual))
				targetCategory = qual;
		}
		auto it = internal->apiByCategory.find(targetCategory);
		if (it != internal->apiByCategory.end()) {
			for (int idx : it->second) {
				if (idx < 0 || idx >= (int) internal->apiEntries.size())
					continue;
				const ApiEntry& entry = internal->apiEntries[idx];
				if (entry.kind != "method" && entry.kind != "property" && entry.kind != "function")
					continue;
				if (!completionLabelHasPrefix(entry.name, lowerPrefix))
					continue;
				CompletionKind ck = entry.kind == "property" ? CompletionKind::Property : CompletionKind::Method;
				items.push_back(editor::makeCompletionItem(entry.name, entry.signature, entry.description, ck));
			}
		}
	}
	else {
		for (int idx : internal->apiTypeEntries) {
			if (idx < 0 || idx >= (int) internal->apiEntries.size())
				continue;
			const ApiEntry& entry = internal->apiEntries[idx];
			if (!completionLabelHasPrefix(entry.name, lowerPrefix))
				continue;
			items.push_back(editor::makeCompletionItem(entry.name, "type", "", CompletionKind::Type));
		}
		for (int idx : internal->apiGlobalEntries) {
			if (idx < 0 || idx >= (int) internal->apiEntries.size())
				continue;
			const ApiEntry& entry = internal->apiEntries[idx];
			if (!completionLabelHasPrefix(entry.name, lowerPrefix))
				continue;
			CompletionKind ck = entry.kind == "property" ? CompletionKind::Property : CompletionKind::Function;
			items.push_back(editor::makeCompletionItem(entry.name, entry.signature, entry.description, ck));
		}
	}
	return items;
}


void ScriptPanel::showTab(int tab) {
	internal->tab = math::clamp(tab, 0, 3);
	if (internal->tab != 2)
		internal->toolsMenuOpen = false;
	if (internal->tab == 1)
		syncEditorFromDocument(false);
	if (internal->tab == 2 || internal->tab == 3)
		refreshLibrary();
	if (internal->tab == 0) {
		if (APP && APP->event)
			APP->event->setSelectedWidget(internal->consoleInput);
	}
	else if (internal->tab == 1) {
		if (APP && APP->event)
			APP->event->setSelectedWidget(internal->editor);
	}
	else {
		if (APP && APP->event)
			APP->event->setSelectedWidget(this);
	}
}


void ScriptPanel::toggle() {
	if (isVisible()) {
		syncDraft();
		hide();
		if (APP && APP->event)
			APP->event->setSelectedWidget(NULL);
	}
	else {
		show();
		showTab(internal->tab);
	}
}


bool ScriptPanel::consolePosFromMouse(const math::Vec& pos, int* line, int* col) {
	if (!internal->consoleMetricsValid || internal->consoleRows.empty())
		return false;
	if (pos.x < internal->consoleOutX || pos.x > internal->consoleOutX + internal->consoleOutW)
		return false;
	if (pos.y < internal->consoleOutY || pos.y > internal->consoleOutY + internal->consoleOutH)
		return false;
	float relY = pos.y - (internal->consoleOutY + 8.f);
	int row = (int) std::floor(relY / std::max(1.f, internal->consoleLineH));
	int visible = std::max(1, internal->consolePageLines);
	if (row < 0 || row >= visible)
		return false;
	int idx = internal->consoleFirstLine + row;
	int total = (int) internal->consoleRows.size();
	if (idx < 0)
		idx = 0;
	if (idx >= total)
		idx = total - 1;
	if (idx < 0)
		return false;
	float relX = pos.x - (internal->consoleOutX + 12.f);
	int colIdx = (int) std::lround(relX / std::max(1.f, internal->consoleCharW));
	if (colIdx < 0)
		colIdx = 0;
	int byte = utf8ByteOfColumn(internal->consoleRows[idx].text, colIdx);
	*line = idx;
	*col = byte;
	return true;
}


bool ScriptPanel::copyConsoleOutput(bool all, bool fallbackToAll) {
	std::string out;
	if (all) {
		for (size_t i = 0; i < internal->log.size(); i++) {
			if (i)
				out += "\n";
			out += internal->log[i].text;
		}
	}
	else {
		int aL = internal->consoleSelAnchorLine;
		int aC = internal->consoleSelAnchorCol;
		int bL = internal->consoleSelFocusLine;
		int bC = internal->consoleSelFocusCol;
		int n = (int) internal->consoleRows.size();
		if (n == 0 || aL < 0 || bL < 0 || aL >= n || bL >= n)
			return fallbackToAll ? copyConsoleOutput(true, true) : false;
		auto clampCol = [&](int l, int c) {
			const std::string& rowText = internal->consoleRows[l].text;
			int len = (int) rowText.size();
			int clamped = math::clamp(c, 0, len);
			while (clamped > 0 && clamped < len && ((unsigned char) rowText[clamped] & 0xC0) == 0x80)
				clamped--;
			return clamped;
		};
		aC = clampCol(aL, aC);
		bC = clampCol(bL, bC);
		if (aL > bL || (aL == bL && aC > bC)) {
			std::swap(aL, bL);
			std::swap(aC, bC);
		}
		if (aL == bL && aC == bC) {
			if (!fallbackToAll)
				return false;
			return copyConsoleOutput(true, true);
		}
		for (int l = aL; l <= bL; l++) {
			const std::string& line = internal->consoleRows[l].text;
			int start = (l == aL) ? aC : 0;
			int end = (l == bL) ? bC : (int) line.size();
			if (end > start)
				out.append(line, start, end - start);
			if (l < bL)
				out += "\n";
		}
	}
	if (out.empty())
		return false;
	if (APP && APP->window)
		APP->window->setClipboardString(out);
	return true;
}


bool ScriptPanel::handleListKey(const SelectKeyEvent& e) {
	if (e.action != GLFW_PRESS && e.action != GLFW_REPEAT)
		return false;

	if (internal->tab == 2) {
		std::vector<LibRow> rows = internal->libraryRows();
		int currentRow = -1;
		int first = -1;
		int last = -1;
		for (int i = 0; i < (int) rows.size(); i++) {
			if (rows[i].header)
				continue;
			if (first < 0)
				first = i;
			last = i;
			if (rows[i].item == internal->libSel)
				currentRow = i;
		}
		if (first < 0)
			return false;
		auto selectRow = [&](int r) {
			if (r >= 0 && r < (int) rows.size() && !rows[r].header) {
				internal->libSel = rows[r].item;
				internal->ensureLibVisible = true;
				return true;
			}
			return false;
		};
		auto moveBy = [&](int delta) {
			if (currentRow < 0) {
				selectRow(delta > 0 ? first : last);
				return;
			}
			int dir = delta > 0 ? 1 : -1;
			int remaining = std::abs(delta);
			int r = currentRow;
			while (remaining > 0) {
				int next = r + dir;
				while (next >= 0 && next < (int) rows.size() && rows[next].header)
					next += dir;
				if (next < 0 || next >= (int) rows.size())
					break;
				r = next;
				remaining--;
			}
			selectRow(r);
		};
		if (e.isKeyCommand(GLFW_KEY_UP)) {
			if (currentRow < 0)
				selectRow(last);
			else
				moveBy(-1);
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_DOWN)) {
			if (currentRow < 0)
				selectRow(first);
			else
				moveBy(1);
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_HOME)) {
			selectRow(first);
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_END)) {
			selectRow(last);
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_PAGE_UP)) {
			moveBy(-std::max(1, internal->libVisibleRows - 1));
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_PAGE_DOWN)) {
			moveBy(std::max(1, internal->libVisibleRows - 1));
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER)) {
			if (internal->libSel >= 0 && internal->libSel < (int) internal->lib.size()) {
				LibItem it = internal->lib[internal->libSel];
				if (it.builtin) {
					std::string created;
					if (duplicateTool(it.name, true, &created))
						openScript(created, false);
				}
				else {
					openScript(it.name, it.builtin);
				}
				return true;
			}
		}
		return false;
	}

	return false;
}


void ScriptPanel::onSelectKey(const SelectKeyEvent& e) {
	if ((e.action == GLFW_PRESS || e.action == GLFW_REPEAT) && internal->tab != 1 &&
	    e.isKeyCommand(GLFW_KEY_P, RACK_MOD_CTRL)) {
		openPalette();
		e.consume(this);
		return;
	}
	bool consoleView = internal->tab == 0 || (internal->tab == 1 && internal->editorSplitConsole);
	if (consoleView && (e.action == GLFW_PRESS || e.action == GLFW_REPEAT)) {
		if (e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL)) {
			if (copyConsoleOutput(false, false)) {
				e.consume(this);
				return;
			}
		}
		if (e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			copyConsoleOutput(true, true);
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_A, RACK_MOD_CTRL)) {
			int total = (int) internal->consoleRows.size();
			if (total > 0) {
				internal->consoleSelAnchorLine = 0;
				internal->consoleSelAnchorCol = 0;
				internal->consoleSelFocusLine = total - 1;
				internal->consoleSelFocusCol = (int) internal->consoleRows[total - 1].text.size();
			}
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_PAGE_UP)) {
			internal->logScroll += internal->consolePageLines;
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_PAGE_DOWN)) {
			internal->logScroll = std::max(0, internal->logScroll - internal->consolePageLines);
			e.consume(this);
			return;
		}
	}
	if (handleListKey(e))
		e.consume(this);
}


void ScriptPanel::step() {
	bool visible = isVisible();
	if (visible) {
		if (!internal->wasVisible) {
			internal->wasVisible = true;
			syncEditorFromDocument(true);
		}
		else {
			syncEditorFromDocument(false);
		}
	}
	else {
		internal->wasVisible = false;
	}
	if (visible) {
		Document* doc = (APP && APP->scene) ? APP->scene->document : NULL;
		if (doc) {
			std::string msgs;
			if (doc->consumeEventMessages(&msgs) && !msgs.empty()) {
				// Split into lines for the console log.
				size_t start = 0;
				while (start < msgs.size()) {
					size_t end = msgs.find('\n', start);
					if (end == std::string::npos)
						end = msgs.size();
					std::string line = msgs.substr(start, end - start);
					if (!line.empty()) {
						LogLine l;
						l.text = line;
						l.color = scriptPalette().muted;
						std::vector<editor::Diagnostic> evDiags = editor::parseDiagnostics(line);
						if (!evDiags.empty()) {
							l.line = evDiags[0].line;
							l.column = evDiags[0].column;
						}
						internal->log.push_back(l);
					}
					start = end + 1;
				}
				internal->logScroll = 0;
			}
		}
	}
	{
		Document* doc = (APP && APP->scene) ? APP->scene->document : NULL;
		if (internal->debugActive && (!doc || !doc->debugActive())) {
			internal->debugActive = false;
			internal->debugInfo.clear();
			internal->debugInfoLines = 0;
			if (internal->editor)
				internal->editor->setDebugLine(0);
		}
	}
	// Debounced draft autosave so unsaved editor content survives crashes/restarts.
	if (internal->editorDirty) {
		double now = nowSeconds();
		double sinceEdit = now - internal->dirtyAt;
		double sinceDraft = now - internal->draftSavedAt;
		if ((sinceEdit >= 0.8 && sinceDraft >= 0.8) || sinceDraft >= 8.0)
			saveDraft();
	}
	// Layout child widgets according to tab and the measured width of localized labels
	const float headerH = kScriptTopH;
	const float margin = 12.f;
	float x = margin;
	float w = std::max(100.f, box.size.x - margin * 2.f);
	NVGcontext* layoutVg = (APP && APP->window) ? APP->window->vg : NULL;
	bool paletteMode = internal->paletteVisible;
	bool editorSplit = (internal->tab == 1 && internal->editorSplitConsole);
	bool editorWelcome = internal->tab == 1 && internal->panelEditKind == 0 && internal->editorName == "untitled.as" &&
	                     !internal->editorDirty && internal->editor->text.empty() && !internal->autoBindSuppressed;
	internal->consoleInput->visible = !paletteMode && (internal->tab == 0 || editorSplit);
	internal->editor->visible = !paletteMode && (internal->tab == 1) && !editorWelcome;
	internal->nameField->visible = !paletteMode && (internal->tab == 1 && internal->panelEditKind == 0) && !editorWelcome;
	internal->findField->visible = !paletteMode && (internal->tab == 1 && internal->findVisible);
	internal->replaceField->visible = !paletteMode && (internal->tab == 1 && internal->replaceVisible);
	internal->libSearchField->visible = !paletteMode && (internal->tab == 2);
	internal->paletteField->visible = paletteMode;
	if (paletteMode) {
		math::Rect pr = paletteFieldRect(box.size.x, headerH);
		internal->paletteField->box.pos = math::Vec(pr.pos.x, pr.pos.y);
		internal->paletteField->box.size = math::Vec(pr.size.x, pr.size.y);
	}
	else if (internal->tab == 2) {
		ToolsPageLayout tl = computeToolsPageLayout(box.size.x, headerH);
		internal->libSearchField->box.pos = math::Vec(tl.search.pos.x, tl.search.pos.y);
		internal->libSearchField->box.size = math::Vec(tl.search.size.x, tl.search.size.y);
	}
	else if (internal->tab == 0) {
		math::Rect pane(0.f, headerH, box.size.x, std::max(0.f, box.size.y - headerH));
		ConsolePaneLayout cl = computeConsolePaneLayout(pane, false);
		internal->consoleInput->box.pos = cl.input.pos;
		internal->consoleInput->box.size = cl.input.size;
	}
	else if (internal->tab == 1) {
		const EditorToolbarLayout& layout = cachedEditorToolbarLayout(internal, layoutVg, box.size.x, kEditorToolbarTop, 30.f,
			internal->panelEditKind != 0);
		internal->nameField->box.pos = math::Vec(layout.name.pos.x, layout.name.pos.y);
		internal->nameField->box.size = math::Vec(layout.name.size.x, layout.name.size.y);
		bool showTabs = internal->buffers.size() > 1;
		float afterToolbar = showTabs ? layout.bottom + 8.f + 28.f + 6.f : layout.bottom;
		float findTop = afterToolbar + 8.f;
		const FindBarLayout& fl = cachedFindBarLayout(internal, box.size.x, findTop, internal->replaceVisible);
		internal->findField->box.pos = math::Vec(fl.find.pos.x, fl.find.pos.y);
		internal->findField->box.size = math::Vec(fl.find.size.x, fl.find.size.y);
		internal->replaceField->box.pos = math::Vec(fl.replace.pos.x, fl.replace.pos.y);
		internal->replaceField->box.size = math::Vec(fl.replace.size.x, fl.replace.size.y);
		float editorY = internal->findVisible ? fl.bottom + 8.f : afterToolbar + 8.f;
		float diagListH = 0.f;
		if (!internal->diagnostics.empty() && internal->problemsExpanded && internal->diagnostics.size() > 1)
			diagListH = std::min<int>((int) internal->diagnostics.size(), 4) * 20.f;
		float diagH = internal->diagnostics.empty() ? 0.f : 24.f + diagListH;
		float debugH = internal->debugActive ? 28.f + internal->debugInfoLines * 15.f : 0.f;
		float bodyH = std::max(40.f, box.size.y - editorY - 30.f - diagH - debugH);
		math::Rect body(x, editorY, w, bodyH);
		EditorSplitLayout split = computeEditorSplitLayout(body, internal->editorSplitConsole, internal->editorSplitRatio);
		bool fallback = internal->editorSplitConsole && !split.active && bodyH >= 90.f;
		internal->editorErrorStripRect = math::Rect();
		if (fallback) {
			body.size.y = std::max(40.f, body.size.y - 34.f);
			internal->editorErrorStripRect = math::Rect(body.pos.x, body.pos.y + body.size.y + 4.f, body.size.x, 26.f);
			split = computeEditorSplitLayout(body, false, internal->editorSplitRatio);
		}
		internal->editorSplitHorizontal = split.horizontal;
		internal->editorSplitDividerRect = split.divider;
		internal->editorSplitAvailable = split.available;
		internal->editor->box.pos = split.editor.pos;
		internal->editor->box.size = split.editor.size;
		if (split.active) {
			ConsolePaneLayout cl = computeConsolePaneLayout(split.console, true);
			internal->consoleInput->box.pos = cl.input.pos;
			internal->consoleInput->box.size = cl.input.size;
		}
		else {
			internal->consoleInput->visible = false;
		}
	}
	Widget::step();
}


void ScriptPanel::draw(const DrawArgs& args) {
	NVGcontext* vg = args.vg;
	const ScriptPalette p = scriptPalette();
	const float layoutTop = kScriptSplitterH;
	const float headerH = kScriptTopH;
	const float margin = 12.f;
	math::Vec mouse = APP->scene ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);

	// Background
	drawRoundRect(vg, 0.f, 0.f, box.size.x, box.size.y, 0.f, p.panel);
	// Flat top splitter (same semantics as the rest of the chrome).
	{
		bool active = resizing || (mouse.y >= 0.f && mouse.y < layoutTop);
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, box.size.x, layoutTop);
		nvgFillColor(vg, p.bg);
		nvgFill(vg);
		drawLine(vg, 0.f, 0.5f, box.size.x, 0.5f, p.separator);
		drawLine(vg, 0.f, layoutTop - 0.5f, box.size.x, layoutTop - 0.5f, p.separator);
		NVGcolor handleColor = active ? p.accent : alpha(p.muted, 0.45f);
		drawRoundRect(vg, box.size.x * 0.5f - 24.f, layoutTop * 0.5f - 2.f, 48.f, 4.f, 2.f, handleColor);
	}
	// Header (below the splitter)
	drawRoundRect(vg, 0.f, layoutTop, box.size.x, kScriptHeaderH, 0.f, p.bg);
	drawLine(vg, 0.f, headerH - 0.5f, box.size.x, headerH - 0.5f, p.separator);

	internal->hits.clear();
	if (internal->hits.capacity() < 64)
		internal->hits.reserve(64);
	internal->consoleMetricsValid = false;

	auto addHit = [&](math::Rect r, HitAction action, int arg = 0, HitAction doubleAction = HitAction::None, int64_t data = 0) {
		Hit h;
		h.rect = r;
		h.action = action;
		h.doubleAction = doubleAction;
		h.arg = arg;
		h.data = data;
		h.enabled = true;
		internal->hits.push_back(h);
	};
	auto drawButton = [&](math::Rect r, const std::string& label, bool active, bool enabled, HitAction action,
	                      const char* icon = "", int arg = 0, bool ghost = false, int64_t data = 0) {
		bool hover = enabled && r.contains(mouse);
		NVGcolor fill, border, tc;
		if (ghost) {
			fill = hover ? p.controlHover : color::BLACK_TRANSPARENT;
			border = color::BLACK_TRANSPARENT;
			tc = !enabled ? alpha(p.muted, 0.45f) : (active ? p.accent : (hover ? p.text : p.muted));
		}
		else {
			fill = active ? p.accentSoft : (hover ? p.controlHover : p.control);
			border = active ? alpha(p.accent, 0.55f) : (hover ? alpha(p.muted, 0.75f) : p.border);
			tc = !enabled ? alpha(p.muted, 0.45f) : p.text;
		}
		if (fill.a > 0.f || border.a > 0.02f)
			drawRoundRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, std::max(0.f, r.size.x - 1.f), std::max(0.f, r.size.y - 1.f), 5.f, fill, border, 1.f);
		bool hasIcon = icon && *icon;
		float cy = r.pos.y + r.size.y * 0.5f;
		if (hasIcon) {
			float iconSize = 14.f;
			if (label.empty()) {
				ui::drawIcon(vg, std::string(icon), math::Vec(r.pos.x + (r.size.x - iconSize) * 0.5f, cy - iconSize * 0.5f), iconSize, tc);
			}
			else {
				ui::drawIcon(vg, std::string(icon), math::Vec(r.pos.x + 10.f, cy - iconSize * 0.5f), iconSize, tc);
				float labelMaxW = std::max(8.f, r.size.x - 34.f);
				std::string trimmedLabel = ellipsizeText(vg, label, 12.f, labelMaxW, 1);
				drawText(vg, trimmedLabel, r.pos.x + 30.f, cy, 12.f, tc, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			}
		}
		else {
			float labelMaxW = std::max(8.f, r.size.x - 14.f);
			std::string trimmedLabel = ellipsizeText(vg, label, 12.f, labelMaxW, 1);
			drawText(vg, trimmedLabel, r.pos.x + r.size.x * 0.5f, cy, 12.f, tc, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
		}
		if (enabled)
			addHit(r, action, arg, HitAction::None, data);
	};

	// Tabs: icons + localized labels, measured and shrunk only when the header width is tight.
	static const char* tabLabelIds[4] = {"Script.tab.console", "Script.tab.editor", "Script.tab.tools", "Script.tab.patch"};
	static const char* tabIcons[4] = {"terminal", "pen-line", "library", "boxes"};
	const std::string kShortcut = widget::getKeyCommandName(GLFW_KEY_J, RACK_MOD_CTRL | GLFW_MOD_SHIFT);
	if (!internal->headerTabsValid || internal->headerTabsVg != vg || internal->headerTabsWidth != box.size.x) {
		float tabTotal = 0.f;
		for (int i = 0; i < 4; i++) {
			internal->headerTabWidths[i] = std::max(88.f, measureText(vg, tr(tabLabelIds[i]), 12.5f, 1) + 52.f);
			tabTotal += internal->headerTabWidths[i];
		}
		internal->headerShortcutW = measureText(vg, kShortcut, 10.f, 0);
		float tabsRightLimit = std::max(margin + 180.f, box.size.x - 52.f - internal->headerShortcutW - margin);
		float tabsAvail = std::max(180.f, tabsRightLimit - margin);
		if (tabTotal > tabsAvail) {
			float scale = tabsAvail / tabTotal;
			for (int i = 0; i < 4; i++)
				internal->headerTabWidths[i] = std::max(44.f, internal->headerTabWidths[i] * scale);
		}
		internal->headerTabsVg = vg;
		internal->headerTabsWidth = box.size.x;
		internal->headerTabsValid = true;
	}
	float tabX = margin;
	for (int i = 0; i < 4; i++) {
		float tw = internal->headerTabWidths[i];
		math::Rect r(tabX, layoutTop + 5.f, tw, kScriptHeaderH - 10.f);
		bool active = internal->tab == i;
		bool hover = r.contains(mouse);
		if (active)
			drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 5.f, p.accentSoft);
		else if (hover)
			drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 5.f, p.controlHover);
		NVGcolor tabColor = !active && !hover ? alpha(p.text, 0.78f) : p.text;
		float tabMidY = r.pos.y + r.size.y * 0.5f;
		bool showIcon = r.size.x >= 70.f;
		if (showIcon)
			ui::drawIcon(vg, tabIcons[i], math::Vec(r.pos.x + 14.f, tabMidY - 7.f), 14.f, active ? p.accent : tabColor);
		float labelMaxW = std::max(12.f, r.size.x - (showIcon ? 38.f : 14.f));
		std::string tabLabel = ellipsizeText(vg, tr(tabLabelIds[i]), 12.5f, labelMaxW, 1);
		if (showIcon)
			drawText(vg, tabLabel, r.pos.x + 34.f, tabMidY, 12.5f, tabColor, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, active ? 2 : 1);
		else
			drawText(vg, tabLabel, r.pos.x + r.size.x * 0.5f, tabMidY, 12.5f, tabColor, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, active ? 2 : 1);
		addHit(r, HitAction::Tab, i);
		tabX += tw;
	}
	// Right side: shortcut hint + close button.
	math::Rect closeR(box.size.x - 40.f, layoutTop + 5.f, 30.f, kScriptHeaderH - 10.f);
	drawButton(closeR, "", false, true, HitAction::ClosePanel, "x", 0, true);
	drawText(vg, kShortcut, closeR.pos.x - 10.f, layoutTop + kScriptHeaderH * 0.5f, 10.f, alpha(p.muted, 0.72f), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);

	if (internal->paletteVisible) {
		math::Rect fr = paletteFieldRect(box.size.x, headerH);
		drawRoundRect(vg, 0.f, headerH, box.size.x, box.size.y - headerH, 0.f, p.bg);
		float listX = fr.pos.x;
		float listY = fr.pos.y + fr.size.y + 8.f;
		float listW = fr.size.x;
		float rowH = 24.f;
		int n = (int) internal->paletteRows.size();
		int maxRows = 10;
		if (n == 0) {
			drawRoundRect(vg, listX, listY, listW, 34.f, 6.f, p.lcd, p.separator);
			drawText(vg, ellipsizeText(vg, tr("Script.paletteEmpty"), 11.5f, listW - 20.f, 0, true),
				listX + 12.f, listY + 17.f, 11.5f, p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		}
		else {
			if (internal->paletteIndex < 0)
				internal->paletteIndex = 0;
			if (internal->paletteIndex >= n)
				internal->paletteIndex = n - 1;
			int first = 0;
			int visibleRows = std::min(n, maxRows);
			if (internal->paletteIndex >= visibleRows)
				first = internal->paletteIndex - visibleRows + 1;
			float listH = visibleRows * rowH + 8.f;
			drawRoundRect(vg, listX, listY, listW, listH, 6.f, p.lcd, p.separator);
			for (int r = 0; r < visibleRows; r++) {
				int idx = first + r;
				if (idx >= n)
					break;
				const PaletteRow& row = internal->paletteRows[idx];
				math::Rect rr(listX + 4.f, listY + 4.f + r * rowH, listW - 8.f, rowH);
				if (idx == internal->paletteIndex)
					drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 4.f, p.accentSoft);
				else if (rr.contains(mouse))
					drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 4.f, p.controlHover);
				const std::string& detail = row.detail;
				float detailW = detail.empty() ? 0.f : measureText(vg, detail, 10.f, 0, true);
				float labelMaxW = std::max(20.f, rr.size.x - 20.f - detailW - (detail.empty() ? 0.f : 12.f));
				drawText(vg, ellipsizeText(vg, row.label, 11.5f, labelMaxW, 0, true), rr.pos.x + 10.f,
					rr.pos.y + rowH * 0.5f, 11.5f, p.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
				if (!detail.empty())
					drawText(vg, ellipsizeText(vg, detail, 10.f, std::max(20.f, rr.size.x * 0.5f), 0, true),
						rr.pos.x + rr.size.x - 10.f, rr.pos.y + rowH * 0.5f, 10.f, p.muted,
						NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, 0, true);
				addHit(rr, HitAction::PaletteRow, idx);
			}
		}
		drawText(vg, tr("Script.paletteHint"), listX + 2.f, box.size.y - 16.f, 10.5f, alpha(p.muted, 0.78f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		Widget::draw(args);
		return;
	}

	auto drawConsolePane = [&](const math::Rect& pane, bool split) {
		ConsolePaneLayout cl = computeConsolePaneLayout(pane, split);
		internal->consolePaneRect = pane;
		{
			ui::drawIcon(vg, "terminal", math::Vec(cl.output.pos.x, pane.pos.y + 10.f), 14.f, p.muted);
			drawText(vg, tr("Script.tab.console"), cl.output.pos.x + 20.f, pane.pos.y + 17.f, 11.5f, p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			std::string allLabel = tr("Script.all");
			std::string errorsLabel = string::f(tr("Script.errors").c_str(), internal->log.errorCount);
			float allW = std::max(42.f, measureText(vg, allLabel, 11.f, 1) + 18.f);
			float errW = std::max(52.f, measureText(vg, errorsLabel, 11.f, 1) + 18.f);
			float bx = cl.output.pos.x + cl.output.size.x - allW - errW - 6.f;
			float by = pane.pos.y + 4.f;
			drawButton(math::Rect(bx, by, allW, 22.f), allLabel, !internal->consoleErrorsOnly, true, HitAction::ConsoleFilterAll, "", 0, true);
			drawButton(math::Rect(bx + allW + 6.f, by, errW, 22.f), errorsLabel, internal->consoleErrorsOnly, true, HitAction::ConsoleFilterErrors, "", 0, true);
		}
		float outX = cl.output.pos.x;
		float outY = cl.output.pos.y;
		float outW = cl.output.size.x;
		float outH = cl.output.size.y;
		drawRoundRect(vg, outX + 0.5f, outY + 0.5f, std::max(0.f, outW - 1.f), std::max(0.f, outH - 1.f), 6.f, p.lcd, p.separator, 1.f);
		ensureFonts(vg);
		float fs = 12.5f;
		float lineH = 17.f;
		float charW;
		if (internal->consoleCharWCache > 0.f && internal->consoleCharWVg == vg &&
		    internal->consoleCharWCacheSize == fs) {
			charW = internal->consoleCharWCache;
		}
		else {
			charW = measureText(vg, "M", fs, 0, true);
			if (charW < 1.f) charW = fs * 0.55f;
			internal->consoleCharWCache = charW;
			internal->consoleCharWCacheSize = fs;
			internal->consoleCharWVg = vg;
		}
		int maxCols = std::max(10, (int) std::floor((outW - cl.padX * 2.f) / charW));
		syncConsoleRows(internal, maxCols);
		int visible = std::max(1, (int) std::floor((outH - cl.padY * 2.f) / lineH));
		internal->consolePageLines = visible;
		int total = (int) internal->consoleRows.size();
		if (internal->consoleWrapCols != maxCols || internal->consoleWrapTotal != total) {
			internal->consoleWrapCols = maxCols;
			internal->consoleWrapTotal = total;
			internal->consoleSelAnchorLine = -1;
			internal->consoleSelFocusLine = -1;
		}
		if (internal->consoleSelAnchorLine >= total || internal->consoleSelFocusLine >= total) {
			internal->consoleSelAnchorLine = std::min(internal->consoleSelAnchorLine, total - 1);
			internal->consoleSelFocusLine = std::min(internal->consoleSelFocusLine, total - 1);
		}
		auto clampSelCol = [&](int line, int col) {
			if (line < 0 || line >= total)
				return 0;
			const std::string& rowText = internal->consoleRows[line].text;
			int len = (int) rowText.size();
			int clamped = math::clamp(col, 0, len);
			while (clamped > 0 && clamped < len && ((unsigned char) rowText[clamped] & 0xC0) == 0x80)
				clamped--;
			return clamped;
		};
		int selALine = internal->consoleSelAnchorLine;
		int selBLine = internal->consoleSelFocusLine;
		int selACol = clampSelCol(selALine, internal->consoleSelAnchorCol);
		int selBCol = clampSelCol(selBLine, internal->consoleSelFocusCol);
		bool hasSelection = selALine >= 0 && selBLine >= 0 && selALine < total && selBLine < total;
		if (hasSelection) {
			if (selALine > selBLine || (selALine == selBLine && selACol > selBCol)) {
				std::swap(selALine, selBLine);
				std::swap(selACol, selBCol);
			}
			if (selALine == selBLine && selACol == selBCol)
				hasSelection = false;
		}
		int maxScroll = std::max(0, total - visible);
		if (internal->consoleAutoScrollError) {
			internal->logScroll = 0;
			internal->consoleAutoScrollError = false;
		}
		internal->logScroll = math::clamp(internal->logScroll, 0, maxScroll);
		int first = std::max(0, total - visible - internal->logScroll);
		internal->consoleOutX = outX;
		internal->consoleOutY = outY;
		internal->consoleOutW = outW;
		internal->consoleOutH = outH;
		internal->consoleLineH = lineH;
		internal->consoleCharW = charW;
		internal->consoleFirstLine = first;
		internal->consoleTotalLines = total;
		internal->consoleMetricsValid = true;
		nvgSave(vg);
		nvgScissor(vg, outX, outY, outW, outH);
		if (hasSelection) {
			for (int i = 0; i < visible; i++) {
				int idx = first + i;
				if (idx >= total)
					break;
				if (idx < selALine || idx > selBLine)
					continue;
				const std::string& rowText = internal->consoleRows[idx].text;
				int sc = (idx == selALine) ? selACol : 0;
				int ec = (idx == selBLine) ? selBCol : (int) rowText.size();
				if (ec <= sc)
					continue;
				int colSc = utf8ColumnOfByte(rowText, sc);
				int colEc = utf8ColumnOfByte(rowText, ec);
				float sx = outX + cl.padX + colSc * charW;
				float sw = (colEc - colSc) * charW;
				float sy = outY + cl.padY + i * lineH + 1.f;
				nvgBeginPath(vg);
				nvgRect(vg, sx, sy, sw, lineH - 2.f);
				nvgFillColor(vg, alpha(p.accent, 0.24f));
				nvgFill(vg);
			}
		}
		for (int i = 0; i < visible; i++) {
			int idx = first + i;
			if (idx >= total)
				break;
			const ConsoleRow& row = internal->consoleRows[idx];
			float y = outY + cl.padY + i * lineH + lineH * 0.5f;
			drawText(vg, row.text, outX + cl.padX, y, fs, row.color, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
		}
		if (total == 0 && internal->consoleErrorsOnly && internal->log.errorCount == 0) {
			drawText(vg, tr("Script.noErrors"), outX + outW * 0.5f, outY + outH * 0.5f, 11.5f, p.muted,
				NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		}
		nvgRestore(vg);
		if (maxScroll > 0) {
			float trackH = outH - 16.f;
			float barH = std::max(20.f, trackH * visible / total);
			float t = maxScroll > 0 ? (float) (maxScroll - internal->logScroll) / maxScroll : 0.f;
			float barY = outY + 8.f + (trackH - barH) * t;
			drawRoundRect(vg, outX + outW - 8.f, barY, 4.f, barH, 2.f, alpha(p.muted, 0.40f));
		}
		drawText(vg, ">", cl.promptX, cl.input.pos.y + cl.input.size.y * 0.5f, 15.f, p.accent, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 2, true);
		float footerMidY = cl.footerMidY;
		const std::string& copyLabel = tr("Script.copy");
		const std::string& clearLabel = tr("Script.clear");
		float copyW = std::max(44.f, measureText(vg, copyLabel, 12.f, 1) + 24.f);
		float clearW = std::max(44.f, measureText(vg, clearLabel, 12.f, 1) + 24.f);
		float fx = pane.pos.x + cl.margin;
		drawButton(math::Rect(fx, footerMidY - 12.f, copyW, 24.f), copyLabel, false, true, HitAction::ConsoleCopySelection, "", 0, true);
		fx += copyW + 4.f;
		drawButton(math::Rect(fx, footerMidY - 12.f, clearW, 24.f), clearLabel, false, true, HitAction::ConsoleClear, "", 0, true);
		float hintLeft = fx + clearW + 12.f;
		float hintMaxW = std::max(30.f, pane.pos.x + pane.size.x - cl.margin - hintLeft);
		drawText(vg, ellipsizeText(vg, tr("Script.consoleHint"), 10.5f, hintMaxW), pane.pos.x + pane.size.x - cl.margin, footerMidY,
			10.5f, alpha(p.muted, 0.78f), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
	};

	if (internal->tab == 0) {
		math::Rect pane(0.f, headerH, box.size.x, std::max(0.f, box.size.y - headerH));
		drawConsolePane(pane, false);
		Widget::draw(args);
		return;
	}

	if (internal->tab == 1) {
		Document* doc = APP->scene ? APP->scene->document : NULL;
		bool interfaceCtx = internal->panelEditKind != 0;
		bool patchCopyCtx = false;
		if (!interfaceCtx && doc && internal->editorName != "untitled.as" &&
		    !scriptrepo::exists(internal->editorName, false))
			patchCopyCtx = (doc->findAttachedScript(internal->editorName) != NULL);
		bool objectCtx = interfaceCtx || patchCopyCtx;
		bool editorWelcome = internal->panelEditKind == 0 && internal->editorName == "untitled.as" &&
		                     !internal->editorDirty && internal->editor->text.empty() && !internal->autoBindSuppressed;
		// Context bar: always state what object is being edited and where it lives.
		{
			math::Rect ctx(margin, kEditorContextTop, std::max(40.f, box.size.x - margin * 2.f), kEditorContextH);
			NVGcolor ctxFill = objectCtx ? p.accentSoft : p.control;
			NVGcolor ctxBorder = objectCtx ? alpha(p.accent, 0.45f) : p.border;
			drawRoundRect(vg, ctx.pos.x + 0.5f, ctx.pos.y + 0.5f, std::max(0.f, ctx.size.x - 1.f), ctx.size.y - 1.f, 5.f, ctxFill, ctxBorder);
			addHit(ctx, HitAction::EditorContextBack);
			ui::drawIcon(vg, "arrow-left", math::Vec(ctx.pos.x + 10.f, ctx.pos.y + (ctx.size.y - 14.f) * 0.5f), 14.f, p.muted);
			float chipX = ctx.pos.x + ctx.size.x - 8.f;
			auto drawChip = [&](const std::string& label, NVGcolor color, HitAction action) {
				float w = measureText(vg, label, 10.5f, 1) + 16.f;
				math::Rect r(chipX - w, ctx.pos.y + 5.f, w, 20.f);
				drawRoundRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, r.size.x - 1.f, r.size.y - 1.f, 4.f,
					alpha(color, 0.14f), alpha(color, 0.38f));
				drawText(vg, label, r.pos.x + r.size.x * 0.5f, r.pos.y + r.size.y * 0.5f, 10.5f, color,
					NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
				if (action != HitAction::None)
					addHit(r, action);
				chipX = r.pos.x - 6.f;
			};
			if (internal->editorDirty)
				drawChip(tr("Script.contextModified"), p.warning, HitAction::None);
			else if (objectCtx)
				drawChip(tr("Script.contextStoredInPatch"), p.muted, HitAction::None);
			else
				drawChip(tr("Script.contextSaved"), p.muted, HitAction::None);
			if (!interfaceCtx && doc && internal->editorName != "untitled.as") {
				ScriptAttachment* attached = NULL;
				for (ScriptAttachment& s : doc->attachedScripts()) {
					if (s.name == internal->editorName) {
						attached = &s;
						break;
					}
				}
				if (attached) {
					if (!attached->lastError.empty())
						drawChip(tr("Script.contextPatchError"), p.danger, HitAction::None);
					if (attached->autorun)
						drawChip(tr("Script.toolsEachTick"), p.accent, HitAction::None);
					drawChip(attached->enabled ? tr("Script.patchActive") : tr("Script.patchInactive"),
						attached->enabled ? p.success : p.muted, HitAction::None);
					if (!internal->editorDirty && attached->source != internal->editorBaseline && scriptrepo::exists(attached->name, false))
						drawChip(tr("Script.contextSyncPatch"), p.warning, HitAction::EditorSyncPatch);
				}
			}
			std::string crumb;
			if (interfaceCtx) {
				if (internal->panelEditKind == 1)
					crumb = tr("Script.contextPatch") + " › " + tr("Script.contextInterface") + " › " + tr("Script.contextPresentation");
				else
					crumb = tr("Script.contextPatch") + " › " + tr("Script.contextInterface") + " › " +
					        (internal->panelEditName.empty() ? tr("Script.contextGroupPanel") : internal->panelEditName);
			}
			else if (patchCopyCtx) {
				crumb = tr("Script.contextPatch") + " › " + tr("Script.contextScripts") + " › " + internal->editorName;
			}
			else if (editorWelcome) {
				crumb = tr("Script.contextEditor") + " › " + tr("Script.contextNoTool");
			}
			else if (internal->editorName == "untitled.as") {
				crumb = tr("Script.tab.tools") + " › " + tr("Script.contextNewTool");
			}
			else {
				crumb = tr("Script.tab.tools") + " › " + internal->editorName;
			}
			float leftX = ctx.pos.x + 30.f;
			float maxW = std::max(20.f, chipX - leftX - 8.f);
			drawText(vg, ellipsizeText(vg, crumb, 12.f, maxW, 1), leftX, ctx.pos.y + ctx.size.y * 0.5f, 12.f,
				objectCtx ? p.accent : p.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		}
		// Editor toolbar: flow layout adapts to localized label widths.
		const float toolbarY = kEditorToolbarTop;
		const float bh = 30.f;
		bool panelMode = internal->panelEditKind != 0;
		const EditorToolbarLayout& layout = cachedEditorToolbarLayout(internal, vg, box.size.x, toolbarY, bh, panelMode);
		std::vector<ToolbarButtonSpec> specs;
		std::vector<HitAction> actions;
		editorToolbarSpecs(panelMode, specs, actions);
		for (size_t i = 0; i < layout.buttons.size() && i < specs.size() && i < layout.actions.size(); i++) {
			const math::Rect& r = layout.buttons[i];
			HitAction action = layout.actions[i];
			bool active = (action == HitAction::EditorToggleConsole) && internal->editorSplitConsole;
			drawButton(r, tr(specs[i].key), active, true, action, specs[i].icon);
			if (action == HitAction::EditorToggleConsole && internal->log.errorCount > 0) {
				std::string badge = internal->log.errorCount > 9 ? "9+" : string::f("%d", internal->log.errorCount);
				float bw = measureText(vg, badge, 9.f, 2) + 8.f;
				float bx = r.pos.x + r.size.x - bw + 2.f;
				float by = r.pos.y - 3.f;
				drawRoundRect(vg, bx, by, bw, 14.f, 7.f, p.danger);
				drawText(vg, badge, bx + bw * 0.5f, by + 7.f, 9.f, nvgRGB(0xff, 0xff, 0xff), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 2);
			}
		}
		bool showBufferTabs = internal->buffers.size() > 1;
		float afterToolbar = showBufferTabs ? layout.bottom + 8.f + 28.f + 6.f : layout.bottom;
		if (showBufferTabs) {
			const BufferTabLayout& tbl = cachedBufferTabLayout(internal, box.size.x, layout.bottom + 8.f, (int) internal->buffers.size());
			for (int i = 0; i < (int) internal->buffers.size() && i < (int) tbl.tabs.size(); i++) {
				const EditorBuffer& b = internal->buffers[i];
				const math::Rect& r = tbl.tabs[i];
				bool active = (i == internal->activeBuffer);
				bool hover = r.contains(mouse);
				NVGcolor fill = active ? p.accentSoft : (hover ? p.controlHover : p.control);
				NVGcolor border = active ? alpha(p.accent, 0.45f) : p.border;
				drawRoundRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, r.size.x - 1.f, r.size.y - 1.f, 5.f, fill, border);
				std::string title = b.panelEditKind != 0 ? b.panelEditName : b.editorName;
				if (title.empty())
					title = tr("Script.untitled");
				if (b.dirty)
					title = "● " + title;
				NVGcolor tc = active ? p.text : alpha(p.text, 0.82f);
				float maxW = std::max(10.f, r.size.x - 32.f);
				drawText(vg, ellipsizeText(vg, title, 11.5f, maxW, 1), r.pos.x + 10.f, r.pos.y + r.size.y * 0.5f,
					11.5f, tc, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, active ? 2 : 1);
				math::Rect closeR = tbl.closes[i];
				bool closeHover = closeR.contains(mouse);
				if (closeHover)
					drawRoundRect(vg, closeR.pos.x + 2.f, closeR.pos.y + 2.f, 16.f, 16.f, 4.f, p.controlHover);
				NVGcolor xc = closeHover ? p.text : alpha(p.muted, 0.85f);
				ui::drawIcon(vg, "x", math::Vec(closeR.pos.x + 4.f, closeR.pos.y + 4.f), 12.f, xc);
				addHit(math::Rect(r.pos.x, r.pos.y, r.size.x - 24.f, r.size.y), HitAction::SwitchBuffer, i);
				addHit(closeR, HitAction::CloseBuffer, i);
			}
			drawButton(tbl.add, "", false, true, HitAction::NewBuffer, "plus");
		}
		// Find / replace bar (fields are child widgets drawn by Widget::draw below).
		float editorY = afterToolbar + 8.f;
		if (internal->findVisible) {
			const FindBarLayout& fl = cachedFindBarLayout(internal, box.size.x, afterToolbar + 8.f, internal->replaceVisible);
			editorY = fl.bottom + 8.f;
			drawButton(fl.toggleCase, "Aa", internal->findCaseSensitive, true, HitAction::FindToggleCase);
			drawButton(fl.toggleWord, "W", internal->findWholeWord, true, HitAction::FindToggleWord);
			drawButton(fl.toggleRegex, ".*", internal->findRegex, true, HitAction::FindToggleRegex);
			drawButton(fl.prev, "", false, true, HitAction::FindPrev, "arrow-left");
			drawButton(fl.next, "", false, true, HitAction::FindNext, "arrow-right");
			drawButton(fl.close, "", false, true, HitAction::FindClose, "x");
			if (internal->replaceVisible) {
				drawButton(fl.replaceBtn, tr("Script.replace"), false, true, HitAction::FindReplace);
				drawButton(fl.replaceAllBtn, tr("Script.replaceAll"), false, true, HitAction::FindReplaceAll);
			}
		}
		// Diagnostics strip between the editor and the status bar. Clicking it jumps
		// to the current problem; the right side toggles the Problems list.
		float diagListH = 0.f;
		if (!internal->diagnostics.empty() && internal->problemsExpanded && internal->diagnostics.size() > 1)
			diagListH = std::min<int>((int) internal->diagnostics.size(), 4) * 20.f;
		float diagH = internal->diagnostics.empty() ? 0.f : 24.f + diagListH;
		float debugH = internal->debugActive ? 28.f + internal->debugInfoLines * 15.f : 0.f;
		// Editor + live console split.
		float bodyH = std::max(40.f, box.size.y - editorY - 30.f - diagH - debugH);
		math::Rect body(margin, editorY, std::max(40.f, box.size.x - margin * 2.f), bodyH);
		EditorSplitLayout split = computeEditorSplitLayout(body, internal->editorSplitConsole, internal->editorSplitRatio);
		bool fallback = internal->editorSplitConsole && !split.active && bodyH >= 90.f;
		if (fallback) {
			body.size.y = std::max(40.f, body.size.y - 34.f);
			split = computeEditorSplitLayout(body, false, internal->editorSplitRatio);
			math::Rect strip(body.pos.x, body.pos.y + body.size.y + 4.f, body.size.x, 26.f);
			bool hasErrors = internal->log.errorCount > 0 || !internal->diagnostics.empty();
			int errCount = internal->log.errorCount > 0 ? internal->log.errorCount : (int) internal->diagnostics.size();
			NVGcolor sc = hasErrors ? p.danger : p.muted;
			drawRoundRect(vg, strip.pos.x + 0.5f, strip.pos.y + 0.5f, strip.size.x - 1.f, strip.size.y - 1.f, 5.f,
				alpha(sc, 0.12f), alpha(sc, 0.35f));
			std::string msg = hasErrors ? string::f(tr("Script.errorStrip").c_str(), errCount) : tr("Script.splitUnavailable");
			drawText(vg, ellipsizeText(vg, msg, 11.f, strip.size.x - 20.f, 1), strip.pos.x + 10.f,
				strip.pos.y + strip.size.y * 0.5f, 11.f, sc, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			addHit(strip, HitAction::EditorOpenConsole);
		}
		if (split.active) {
			drawConsolePane(split.console, true);
			bool splitHover = split.divider.contains(mouse) || internal->draggingEditorSplit;
			if (split.horizontal) {
				float cx = split.divider.pos.x + split.divider.size.x * 0.5f;
				drawLine(vg, cx, split.divider.pos.y + 8.f, cx, split.divider.pos.y + split.divider.size.y - 8.f, p.separator);
				drawRoundRect(vg, cx - 2.f, split.divider.pos.y + split.divider.size.y * 0.5f - 18.f, 4.f, 36.f, 2.f,
					splitHover ? p.accent : alpha(p.muted, 0.45f));
			}
			else {
				float cy = split.divider.pos.y + split.divider.size.y * 0.5f;
				drawLine(vg, split.divider.pos.x + 8.f, cy, split.divider.pos.x + split.divider.size.x - 8.f, cy, p.separator);
				drawRoundRect(vg, split.divider.pos.x + split.divider.size.x * 0.5f - 18.f, cy - 2.f, 36.f, 4.f, 2.f,
					splitHover ? p.accent : alpha(p.muted, 0.45f));
			}
		}
		if (!internal->diagnostics.empty()) {
			int diagCount = (int) internal->diagnostics.size();
			if (internal->diagnosticIndex < 0 || internal->diagnosticIndex >= diagCount)
				internal->diagnosticIndex = 0;
			const editor::Diagnostic& d = internal->diagnostics[internal->diagnosticIndex];
			bool warn = (d.severity == editor::DiagnosticSeverity::Warning);
			NVGcolor dc = warn ? p.warning : p.danger;
			float barY = box.size.y - 30.f - debugH - diagH;
			math::Rect bar(12.f, barY + 2.f, box.size.x - 24.f, 22.f);
			drawRoundRect(vg, bar.pos.x, bar.pos.y, bar.size.x, bar.size.y, 5.f, alpha(dc, 0.12f), alpha(dc, 0.35f));
			std::string problemsLabel = tr("Script.problems");
			float problemsW = measureText(vg, problemsLabel, 11.f, 1);
			float toggleW = problemsW + 24.f;
			float textMaxW = std::max(20.f, bar.size.x - toggleW - 12.f);
			std::string label = diagnosticText(d);
			if (diagCount > 1)
				label = string::f("(%d/%d) ", internal->diagnosticIndex + 1, diagCount) + label;
			drawText(vg, ellipsizeText(vg, label, 11.f, textMaxW, 1),
				bar.pos.x + 8.f, bar.pos.y + bar.size.y * 0.5f, 11.f, dc,
				NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			math::Rect leftBar(bar.pos.x, bar.pos.y, std::max(10.f, bar.size.x - toggleW), bar.size.y);
			addHit(leftBar, HitAction::DiagnosticJumpCurrent);
			math::Rect toggle(bar.pos.x + bar.size.x - toggleW, bar.pos.y, toggleW, bar.size.y);
			if (toggle.contains(mouse))
				drawRoundRect(vg, toggle.pos.x, toggle.pos.y, toggle.size.x, toggle.size.y, 4.f, alpha(dc, 0.20f));
			drawText(vg, string::f("%s (%d)", problemsLabel.c_str(), diagCount), toggle.pos.x + toggle.size.x - 8.f,
				toggle.pos.y + toggle.size.y * 0.5f, 11.f, dc, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, 1);
			addHit(toggle, HitAction::DiagnosticToggleProblems);
			if (internal->problemsExpanded && diagCount > 1) {
				int shown = std::min(diagCount, 4);
				float listY = barY + 24.f;
				for (int i = 0; i < shown; i++) {
					const editor::Diagnostic& di = internal->diagnostics[i];
					math::Rect row(12.f, listY + i * 20.f, box.size.x - 24.f, 19.f);
					if (row.contains(mouse))
						drawRoundRect(vg, row.pos.x, row.pos.y, row.size.x, row.size.y, 4.f, p.controlHover);
					NVGcolor rowColor = di.severity == editor::DiagnosticSeverity::Warning ? p.warning : p.danger;
					std::string rlabel = diagnosticText(di);
					drawText(vg, ellipsizeText(vg, rlabel, 10.5f, row.size.x - 12.f, 0, true),
						row.pos.x + 6.f, row.pos.y + row.size.y * 0.5f, 10.5f, rowColor,
						NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
					addHit(row, HitAction::DiagnosticJumpRow, i);
				}
			}
		}
		if (internal->debugActive) {
			float debugBarY = box.size.y - 30.f - 28.f;
			float debugInfoTop = debugBarY - internal->debugInfoLines * 15.f;
			if (!internal->debugInfo.empty()) {
				size_t start = 0;
				for (int li = 0; li < internal->debugInfoLines && start <= internal->debugInfo.size(); li++) {
					size_t nl = internal->debugInfo.find('\n', start);
					if (nl == std::string::npos)
						nl = internal->debugInfo.size();
					drawText(vg, ellipsizeText(vg, internal->debugInfo.substr(start, nl - start), 10.5f, box.size.x - 28.f, 0, true),
						14.f, debugInfoTop + li * 15.f + 7.f, 10.5f, p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
					if (nl == internal->debugInfo.size())
						break;
					start = nl + 1;
				}
			}
			drawRoundRect(vg, 12.f, debugBarY + 2.f, box.size.x - 24.f, 24.f, 5.f,
				alpha(p.warning, 0.12f), alpha(p.warning, 0.40f));
			drawText(vg, string::f(tr("Script.debugPaused").c_str(), internal->debugLine), 18.f,
				debugBarY + 14.f, 11.f, p.warning, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			static const char* debugKeys[] = {"Script.debugContinue", "Script.debugOver", "Script.debugInto", "Script.debugOut", "Script.debugStop"};
			static const HitAction debugActions[5] = {
				HitAction::DebugContinue, HitAction::DebugStepOver, HitAction::DebugStepInto,
				HitAction::DebugStepOut, HitAction::DebugStop
			};
			float bx = box.size.x - 14.f;
			for (int i = 4; i >= 0; i--) {
				const std::string& label = tr(debugKeys[i]);
				float bw = std::max(46.f, measureText(vg, label, 11.f, 1) + 18.f);
				bx -= bw;
				math::Rect br(bx, debugBarY + 4.f, bw, 20.f);
				if (br.pos.x > 180.f) {
					drawButton(br, label, false, true, debugActions[i]);
				}
				bx -= 4.f;
			}
		}
		// status bar: reserve the measured width of the localized line/column label.
		float statusY = box.size.y - 15.f;
		drawLine(vg, 12.f, box.size.y - 30.f + 0.5f, box.size.x - 12.f, box.size.y - 30.f + 0.5f, p.separator);
		int cursorLine = 0, cursorCol = 0;
		internal->editor->cursorLineColumn(&cursorLine, &cursorCol);
		int line = cursorLine + 1;
		int col = cursorCol + 1;
		std::string lineColText = string::f(tr("Script.lineCol").c_str(), line, col);
		float lineColW = measureText(vg, lineColText, 10.5f, 0);
		float statusMaxW = std::max(40.f, box.size.x - 28.f - lineColW - 16.f);
		const std::string& statusBase = internal->status.empty() ? tr("Script.readyShortcut") : internal->status;
		std::string statusText = ellipsizeText(vg, statusBase, 10.5f, statusMaxW);
		drawText(vg, statusText, 14.f, statusY, 10.5f,
		         internal->statusError ? p.danger : p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		if (!internal->diagnostics.empty()) {
			float statusTextW = measureText(vg, statusText, 10.5f, 0);
			addHit(math::Rect(12.f, statusY - 9.f, statusTextW + 4.f, 18.f), HitAction::StatusJumpDiagnostic);
		}
		drawText(vg, lineColText, box.size.x - 14.f, statusY, 10.5f, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		Widget::draw(args);
		if (editorWelcome) {
			math::Rect wr = split.editor;
			drawRoundRect(vg, wr.pos.x + 0.5f, wr.pos.y + 0.5f, std::max(0.f, wr.size.x - 1.f), std::max(0.f, wr.size.y - 1.f), 6.f,
				p.lcd, p.separator, 1.f);
			float cx = wr.pos.x + wr.size.x * 0.5f;
			float cy = wr.pos.y + wr.size.y * 0.5f;
			if (wr.size.y >= 120.f) {
				ui::drawIcon(vg, "file-text", math::Vec(cx - 14.f, cy - 66.f), 28.f, p.muted);
				drawText(vg, tr("Script.editorWelcomeTitle"), cx, cy - 18.f, 15.f, p.text, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 2);
				drawText(vg, ellipsizeText(vg, tr("Script.editorWelcomeBody"), 11.5f, std::max(40.f, wr.size.x - 48.f)),
					cx, cy + 6.f, 11.5f, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
				std::string browse = tr("Script.editorWelcomeTools");
				std::string create = tr("Script.welcomeNew");
				float bw = std::max(96.f, measureText(vg, browse, 12.f, 1) + 32.f);
				float cw = std::max(96.f, measureText(vg, create, 12.f, 1) + 32.f);
				float total = bw + 8.f + cw;
				float bx = cx - total * 0.5f;
				drawButton(math::Rect(bx, cy + 30.f, bw, 30.f), browse, false, true, HitAction::EditorWelcomeTools, "library", 0, false);
				drawButton(math::Rect(bx + bw + 8.f, cy + 30.f, cw, 30.f), create, true, true, HitAction::EditorWelcomeNew, "file-plus", 0, false);
			}
			else {
				drawText(vg, tr("Script.contextNoTool"), cx, cy, 12.f, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			}
		}
		return;
	}

	if (internal->tab == 2) {
		ToolsPageLayout tl = computeToolsPageLayout(box.size.x, headerH);
		float margin = 12.f;
		float bh = 30.f;
		std::vector<LibRow> rows = internal->libraryRows();
		auto itemInRows = [&](int item) {
			for (const LibRow& r : rows) {
				if (!r.header && r.item == item)
					return true;
			}
			return false;
		};
		if (!itemInRows(internal->libSel)) {
			internal->libSel = -1;
			for (const LibRow& r : rows) {
				if (!r.header) {
					internal->libSel = r.item;
					break;
				}
			}
		}
		LibItem* sel = (internal->libSel >= 0 && internal->libSel < (int) internal->lib.size())
			? &internal->lib[internal->libSel] : NULL;
		if (sel && sel->attached)
			sel = NULL;
		float actionsRight = (box.size.x >= 760.f) ? (tl.search.pos.x - 8.f) : (box.size.x - margin);
		// Right-anchored fixed controls: overflow menu, favorites filter, favorite star.
		math::Rect menuR(actionsRight - 30.f, tl.toolbarTop, 30.f, bh);
		internal->toolsMenuAnchor = menuR;
		drawButton(menuR, "", false, true, HitAction::ToolsMenuToggle, "more-horizontal", 0, false);
		float right = menuR.pos.x - 6.f;
		bool showFavFilter = right - 110.f > margin + 180.f;
		if (showFavFilter) {
			std::string favLabel = tr("Script.toolsFavorites");
			float favW = std::max(48.f, measureText(vg, favLabel, 12.f, 1) + 36.f);
			math::Rect favR(right - favW, tl.toolbarTop, favW, bh);
			drawButton(favR, favLabel, internal->libFavoritesOnly, true, HitAction::ToolsFilterFavorites, "star", 0, false);
			right = favR.pos.x - 6.f;
		}
		if (sel && !sel->builtin) {
			math::Rect starR(right - 30.f, tl.toolbarTop, 30.f, bh);
			drawButton(starR, "", sel->favorite, true, HitAction::ToolsToggleFavorite,
				sel->favorite ? "star-filled" : "star", 0, false);
			right = starR.pos.x - 6.f;
		}
		float leftLimit = std::max(margin, right - 6.f);
		float bx = margin;
		auto drawLeft = [&](const std::string& label, const char* icon, bool active, HitAction action, const char* key) {
			float w = std::max(52.f, measureText(vg, label, 12.f, 1) + (icon && *icon ? 40.f : 28.f));
			if (bx + w > leftLimit)
				return;
			drawButton(math::Rect(bx, tl.toolbarTop, w, bh), label, active, true, action, icon, 0, false);
			bx += w + 6.f;
			(void) key;
		};
		drawLeft(tr("Script.toolsNew"), "file-plus", false, HitAction::ToolsNew, "Script.toolsNew");
		if (sel && sel->builtin) {
			drawLeft(tr("Script.toolsDuplicate"), "copy-plus", false, HitAction::ToolsDuplicate, "Script.toolsDuplicate");
			drawLeft(tr("Script.toolsTest"), "play", false, HitAction::ToolsRun, "Script.toolsTest");
		}
		else if (sel) {
			drawLeft(tr("Script.open"), "file-text", false, HitAction::ToolsOpen, "Script.open");
			drawLeft(tr("Script.run"), "play", false, HitAction::ToolsRun, "Script.run");
			if (sel->inPatch)
				drawLeft(tr("Script.toolsInPatch"), "", sel->patchEnabled, HitAction::ToolsUse, "Script.toolsInPatch");
			else
				drawLeft(tr("Script.toolsUse"), "", false, HitAction::ToolsUse, "Script.toolsUse");
		}

		// Detail strip reserve when a tool is selected.
		float footerH = 22.f;
		float detailH = sel ? 46.f : 0.f;
		float detailBottom = box.size.y - footerH - 4.f;
		float detailTop = detailBottom - detailH;
		float listX = margin;
		float listY = tl.listTop;
		float listW = std::max(40.f, box.size.x - margin * 2.f);
		float listBottom = sel ? detailTop - 8.f : box.size.y - footerH - 6.f;
		float listH = std::max(20.f, listBottom - listY);
		drawRoundRect(vg, listX + 0.5f, listY + 0.5f, std::max(0.f, listW - 1.f), std::max(0.f, listH - 1.f), 6.f, p.lcd, p.separator, 1.f);
		float rowH = 30.f;
		int visibleRows = std::max(1, (int) std::floor((listH - 8.f) / rowH));
		internal->libVisibleRows = visibleRows;
		if (internal->ensureLibVisible && internal->libSel >= 0) {
			for (int i = 0; i < (int) rows.size(); i++) {
				if (!rows[i].header && rows[i].item == internal->libSel) {
					if (i < internal->libScroll)
						internal->libScroll = i;
					else if (i >= internal->libScroll + visibleRows)
						internal->libScroll = i - visibleRows + 1;
					break;
				}
			}
			internal->ensureLibVisible = false;
		}
		int maxScroll = std::max(0, (int) rows.size() - visibleRows);
		internal->libScroll = math::clamp(internal->libScroll, 0, maxScroll);
		int itemCount = 0;
		for (const LibRow& r : rows) {
			if (!r.header)
				itemCount++;
		}
		nvgSave(vg);
		nvgScissor(vg, listX, listY, listW, listH);
		if (itemCount == 0) {
			std::string msg = !internal->libSearch.empty() ? tr("Script.toolsNoMatch") :
				(internal->libFavoritesOnly ? tr("Script.toolsFavoritesEmpty") : tr("Script.toolsEmpty"));
			drawText(vg, ellipsizeText(vg, msg, 12.f, listW - 32.f, 1), listX + listW * 0.5f,
				listY + listH * 0.5f - 8.f, 12.f, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
			drawText(vg, ellipsizeText(vg, tr("Script.toolsEmptyHint"), 10.5f, listW - 32.f), listX + listW * 0.5f,
				listY + listH * 0.5f + 12.f, 10.5f, alpha(p.muted, 0.8f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		}
		for (int r = 0; r < visibleRows; r++) {
			int ri = internal->libScroll + r;
			if (ri >= (int) rows.size())
				break;
			float y = listY + 4.f + r * rowH;
			const LibRow& row = rows[ri];
			if (row.header) {
				drawText(vg, ellipsizeText(vg, row.label, 10.5f, std::max(20.f, listW - 20.f), 1), listX + 12.f, y + rowH * 0.5f, 10.5f, p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				continue;
			}
			LibItem& it = internal->lib[row.item];
			math::Rect rr(listX + 4.f, y + 2.f, listW - 8.f, rowH - 4.f);
			if (row.item == internal->libSel)
				drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 4.f, p.accentSoft);
			else if (rr.contains(mouse))
				drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 4.f, p.controlHover);
			float nameX = listX + 34.f;
			if (!it.builtin) {
				ui::drawIcon(vg, it.favorite ? "star-filled" : "star", math::Vec(listX + 12.f, y + rowH * 0.5f - 7.f), 14.f,
					it.favorite ? p.warning : alpha(p.muted, 0.65f));
			}
			else {
				ui::drawIcon(vg, "file-text", math::Vec(listX + 12.f, y + rowH * 0.5f - 7.f), 14.f, alpha(p.muted, 0.65f));
			}
			std::string badges;
			if (it.builtin)
				badges = tr("Script.toolsExampleReadOnly");
			else if (it.inPatch) {
				badges = tr("Script.toolsUsedInPatch") + " · " +
					(it.patchEnabled ? tr("Script.patchActive") : tr("Script.patchInactive"));
				if (it.patchAutorun)
					badges += " · " + tr("Script.toolsEachTick");
			}
			else {
				badges = tr("Script.toolsGlobal");
			}
			if (it.hasOnTick)
				badges += " · onTick";
			if (it.hasBuildPanel)
				badges += " · UI";
			float badgeW = measureText(vg, badges, 10.f, 0);
			float nameMaxW = std::max(20.f, listX + listW - 14.f - badgeW - 10.f - nameX);
			NVGcolor nc = it.builtin ? alpha(p.text, 0.82f) : p.text;
			drawText(vg, ellipsizeText(vg, it.name, 12.5f, nameMaxW, 0, true), nameX, y + rowH * 0.5f, 12.5f, nc, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
			drawText(vg, badges, listX + listW - 14.f, y + rowH * 0.5f, 10.f, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		}
		nvgRestore(vg);
		for (int r = 0; r < visibleRows; r++) {
			int ri = internal->libScroll + r;
			if (ri >= (int) rows.size())
				break;
			if (rows[ri].header)
				continue;
			int itemIdx = rows[ri].item;
			math::Rect rr(listX + 4.f, listY + 4.f + r * rowH + 2.f, listW - 8.f, rowH - 4.f);
			addHit(rr, HitAction::LibSelectRow, itemIdx, HitAction::LibOpenRow);
		}
		if (sel) {
			math::Rect dr(listX, detailTop, listW, detailH);
			drawRoundRect(vg, dr.pos.x + 0.5f, dr.pos.y + 0.5f, dr.size.x - 1.f, dr.size.y - 1.f, 5.f, p.control, p.border);
			std::string meta;
			if (!sel->description.empty())
				meta = sel->description;
			if (!sel->tags.empty())
				meta += (meta.empty() ? "" : "  ·  ") + std::string("#") + sel->tags;
			if (meta.empty())
				meta = sel->builtin ? tr("Script.toolsExampleReadOnly") : tr("Script.toolsNoDescription");
			if (sel->favorite && !sel->builtin) {
				std::vector<std::string> favorites;
				for (const LibItem& li : internal->lib) {
					if (!li.attached && !li.builtin && li.favorite)
						favorites.push_back(li.name);
				}
				std::sort(favorites.begin(), favorites.end());
				for (int i = 0; i < (int) favorites.size() && i < 9; i++) {
					if (favorites[i] == sel->name) {
						std::string shortcut = widget::getKeyCommandName(GLFW_KEY_1 + i, RACK_MOD_CTRL | GLFW_MOD_ALT);
						meta += (meta.empty() ? "" : "  ·  ") + string::f(tr("Script.toolsFavoriteShortcut").c_str(), shortcut.c_str());
						break;
					}
				}
			}
			bool warnSync = sel->inPatch && sel->sourceDiffers;
			drawText(vg, ellipsizeText(vg, string::f(tr("Script.toolsPath").c_str(), sel->userPath.empty() ? "—" : sel->userPath.c_str()), 10.f, dr.size.x - 20.f),
				dr.pos.x + 10.f, dr.pos.y + 14.f, 10.f, warnSync ? p.warning : p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
			drawText(vg, ellipsizeText(vg, meta, 10.5f, dr.size.x - 20.f), dr.pos.x + 10.f, dr.pos.y + 31.f, 10.5f, p.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		}
		drawText(vg, ellipsizeText(vg, tr("Script.libHint"), 10.5f, std::max(20.f, listW - 4.f)), listX + 2.f, box.size.y - 14.f, 10.5f, alpha(p.muted, 0.78f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);

		// Overflow menu (drawn last so its hits take priority).
		if (internal->toolsMenuOpen) {
			addHit(math::Rect(0.f, 0.f, box.size.x, box.size.y), HitAction::ToolsMenuClose);
			struct MenuItem { const char* key; HitAction action; bool danger; };
			std::vector<MenuItem> items;
			if (sel && !sel->builtin) {
				items.push_back({"Script.toolsEditDescription", HitAction::ToolsEditDescription, false});
				items.push_back({"Script.toolsEditTags", HitAction::ToolsEditTags, false});
				items.push_back({"Script.toolsRename", HitAction::ToolsRename, false});
				items.push_back({"Script.toolsDuplicateShort", HitAction::ToolsDuplicate, false});
				items.push_back({"Script.toolsExport", HitAction::ToolsExport, false});
				if (sel->hasBuildPanel)
					items.push_back({"Script.toolsUsePresentation", HitAction::ToolsUsePresentation, false});
				items.push_back({"Script.toolsDelete", HitAction::ToolsDelete, true});
			}
			else if (sel && sel->builtin) {
				items.push_back({"Script.toolsTest", HitAction::ToolsRun, false});
				items.push_back({"Script.toolsExport", HitAction::ToolsExport, false});
				if (sel->hasBuildPanel)
					items.push_back({"Script.toolsUsePresentation", HitAction::ToolsUsePresentation, false});
			}
			items.push_back({"Script.toolsImport", HitAction::ToolsImport, false});
			items.push_back({"Script.toolsReveal", HitAction::ToolsReveal, false});
			float mw = 220.f;
			for (const MenuItem& mi : items)
				mw = std::max(mw, measureText(vg, tr(mi.key), 12.f, 0) + 28.f);
			mw = std::min(mw, box.size.x - margin * 2.f);
			float mh = 8.f + (float) items.size() * 26.f;
			float mx = std::min(internal->toolsMenuAnchor.pos.x + internal->toolsMenuAnchor.size.x - mw, box.size.x - margin - mw);
			mx = std::max(margin, mx);
			float my = internal->toolsMenuAnchor.pos.y + internal->toolsMenuAnchor.size.y + 4.f;
			if (my + mh > box.size.y - 6.f)
				my = std::max(headerH + 4.f, internal->toolsMenuAnchor.pos.y - mh - 4.f);
			drawRoundRect(vg, mx + 0.5f, my + 0.5f, mw - 1.f, mh - 1.f, 6.f, p.panel, p.borderStrong, 1.f);
			for (size_t i = 0; i < items.size(); i++) {
				math::Rect ir(mx + 4.f, my + 4.f + i * 26.f, mw - 8.f, 24.f);
				bool hover = ir.contains(mouse);
				if (hover)
					drawRoundRect(vg, ir.pos.x, ir.pos.y, ir.size.x, ir.size.y, 4.f, items[i].danger ? alpha(p.danger, 0.14f) : p.controlHover);
				drawText(vg, ellipsizeText(vg, tr(items[i].key), 12.f, ir.size.x - 16.f), ir.pos.x + 8.f,
					ir.pos.y + ir.size.y * 0.5f, 12.f, items[i].danger ? p.danger : p.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
				addHit(ir, items[i].action);
			}
		}
		Widget::draw(args);
		return;
	}

	if (internal->tab == 3) {
		Document* doc = APP->scene ? APP->scene->document : NULL;
		const float margin = 12.f;
		float top = headerH + 10.f;
		drawText(vg, tr("Script.patchTabHint"), margin, top + 15.f, 11.5f, p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		std::string addLabel = tr("Script.patchAddTool");
		float addW = std::max(96.f, measureText(vg, addLabel, 12.f, 1) + 38.f);
		math::Rect addR(box.size.x - margin - addW, top, addW, 30.f);
		drawButton(addR, addLabel, false, true, HitAction::PatchAddTool, "plus", 0, false);
		float listX = margin;
		float listY = top + 40.f;
		float listW = std::max(40.f, box.size.x - margin * 2.f);
		float listH = std::max(40.f, box.size.y - listY - 10.f);
		drawRoundRect(vg, listX + 0.5f, listY + 0.5f, listW - 1.f, listH - 1.f, 6.f, p.lcd, p.separator, 1.f);
		struct PatchRow {
			int kind; // 0 header, 1 script, 2 presentation, 3 group, 4 placeholder
			int index;
			int64_t id;
			std::string label;
		};
		std::vector<PatchRow> rows;
		rows.push_back(PatchRow{0, -1, 0, tr("Script.patchScriptsHeader")});
		size_t scriptCount = doc ? doc->attachedScripts().size() : 0;
		for (int i = 0; i < (int) scriptCount; i++)
			rows.push_back(PatchRow{1, i, 0, ""});
		if (scriptCount == 0)
			rows.push_back(PatchRow{4, -1, 0, tr("Script.patchNoScripts")});
		rows.push_back(PatchRow{0, -1, 0, tr("Script.patchInterfacesHeader")});
		subpatch::Info* pres = doc ? doc->presentationInfo() : NULL;
		bool hasPres = pres && (!pres->panelSource.empty() || pres->openOnLoad);
		int interfaceCount = 0;
		if (hasPres) {
			rows.push_back(PatchRow{2, 0, 0, ""});
			interfaceCount++;
		}
		subpatch::Manager& sm = subpatch::get();
		if (doc) {
			for (auto& pair : sm.subpatches) {
				if (pair.second.panelSource.empty())
					continue;
				rows.push_back(PatchRow{3, -1, pair.first, ""});
				interfaceCount++;
			}
		}
		if (interfaceCount == 0)
			rows.push_back(PatchRow{4, -1, 0, tr("Script.patchNoInterfaces")});
		auto rowHeight = [](int kind) { return kind == 0 ? 26.f : (kind == 4 ? 24.f : 44.f); };
		float totalH = 8.f;
		for (const PatchRow& r : rows)
			totalH += rowHeight(r.kind);
		totalH += 6.f;
		internal->patchMaxScroll = (int) std::max(0.f, totalH - listH);
		internal->patchScroll = math::clamp(internal->patchScroll, 0, internal->patchMaxScroll);
		nvgSave(vg);
		nvgScissor(vg, listX, listY + 1.f, listW - 2.f, listH - 2.f);
		float y = listY + 4.f - (float) internal->patchScroll;
		for (const PatchRow& row : rows) {
			float h = rowHeight(row.kind);
			float rowTop = y;
			float rowBottom = y + h;
			y = rowBottom;
			if (rowBottom < listY || rowTop > listY + listH)
				continue;
			if (row.kind == 0) {
				drawText(vg, row.label, listX + 12.f, rowTop + h * 0.5f, 10.5f, p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				continue;
			}
			if (row.kind == 4) {
				drawText(vg, ellipsizeText(vg, row.label, 11.f, listW - 32.f), listX + 16.f, rowTop + h * 0.5f, 11.f,
					alpha(p.muted, 0.85f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
				continue;
			}
			math::Rect hoverR(listX + 4.f, rowTop + 2.f, listW - 8.f, h - 4.f);
			if (hoverR.contains(mouse))
				drawRoundRect(vg, hoverR.pos.x, hoverR.pos.y, hoverR.size.x, hoverR.size.y, 4.f, p.controlHover);
			std::string name, sub, err;
			NVGcolor subColor = p.muted;
			auto flatten = [](const std::string& input) {
				std::string out;
				out.reserve(input.size());
				bool lastSpace = false;
				for (char c : input) {
					if (c == '\n' || c == '\r' || c == '\t')
						c = ' ';
					if (c == ' ') {
						if (lastSpace)
							continue;
						lastSpace = true;
					}
					else {
						lastSpace = false;
					}
					out.push_back(c);
				}
				return trim(out);
			};
			struct RowAction {
				std::string label;
				bool active;
				HitAction action;
				int arg;
				int64_t data;
			};
			std::vector<RowAction> rowActions;
			auto actionWidth = [&](const std::string& label) {
				return std::max(44.f, measureText(vg, label, 11.f, 1) + 20.f);
			};
			auto actionsLeft = [&]() {
				float total = 0.f;
				for (const RowAction& a : rowActions)
					total += actionWidth(a.label) + 5.f;
				if (!rowActions.empty())
					total -= 5.f;
				return listX + listW - 10.f - total;
			};
			auto drawRowActions = [&]() {
				float x = actionsLeft();
				for (const RowAction& a : rowActions) {
					float w = actionWidth(a.label);
					math::Rect br(x, rowTop + (h - 26.f) * 0.5f, w, 26.f);
					drawButton(br, a.label, a.active, true, a.action, "", a.arg, false, a.data);
					x += w + 5.f;
				}
			};
			if (row.kind == 1 && doc && row.index >= 0 && row.index < (int) doc->attachedScripts().size()) {
				ScriptAttachment& s = doc->attachedScripts()[row.index];
				name = s.name;
				bool userExists = scriptrepo::exists(s.name, false);
				if (!s.lastError.empty()) {
					sub = flatten(s.lastError);
					subColor = p.danger;
				}
				else if (s.tickErrorCount >= 3) {
					sub = tr("Script.patchDisabledErrors");
					subColor = p.danger;
				}
				else if (!userExists) {
					sub = s.builtin ? tr("Script.patchFromExample") : tr("Script.patchCopyOnly");
					subColor = s.builtin ? p.muted : p.warning;
				}
				bool differs = false;
				if (userExists) {
					for (const LibItem& li : internal->lib) {
						if (li.attached && li.name == s.name) {
							differs = li.sourceDiffers;
							break;
						}
					}
					if (differs) {
						sub = tr("Script.patchOutOfSync");
						subColor = p.warning;
					}
					else {
						sub = s.autorun ? tr("Script.patchRunningEachTick") : (s.enabled ? tr("Script.patchReady") : tr("Script.patchInactiveHint"));
					}
				}
				if (userExists) {
					rowActions.push_back({tr("Script.open"), false, HitAction::PatchOpenAttached, row.index, 0});
					if (differs)
						rowActions.push_back({tr("Script.contextSyncPatch"), false, HitAction::PatchSync, row.index, 0});
				}
				else {
					rowActions.push_back({tr("Script.patchSaveAsTool"), false, HitAction::PatchSaveCopyAsTool, row.index, 0});
				}
				if (sourceHasOnTick(s.source) || s.hasOnTick)
					rowActions.push_back({tr("Script.toolsEachTickShort"), s.autorun, HitAction::PatchToggleAutorun, row.index, 0});
				rowActions.push_back({s.enabled ? tr("Script.patchActive") : tr("Script.patchInactive"), s.enabled,
					HitAction::PatchToggleActive, row.index, 0});
				rowActions.push_back({tr("Script.patchRemove"), false, HitAction::PatchDetach, row.index, 0});
				float actionsStart = actionsLeft() - 8.f;
				std::string badges = s.enabled ? tr("Script.patchActive") : tr("Script.patchInactive");
				if (s.hasOnTick && s.autorun)
					badges += " · " + tr("Script.toolsEachTick");
				else if (s.hasOnTick)
					badges += " · onTick";
				float badgeW = measureText(vg, badges, 10.f, 1);
				float nameMax = std::max(40.f, actionsStart - (listX + 16.f) - badgeW - 12.f);
				std::string trimmedName = ellipsizeText(vg, name, 12.5f, nameMax, 1);
				drawText(vg, trimmedName, listX + 16.f, rowTop + 14.f, 12.5f,
					s.enabled ? p.text : alpha(p.text, 0.8f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				float badgeX = listX + 16.f + measureText(vg, trimmedName, 12.5f, 1) + 8.f;
				if (badgeX + badgeW < actionsStart)
					drawText(vg, badges, badgeX, rowTop + 14.f, 10.f, s.enabled ? p.success : p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				drawText(vg, ellipsizeText(vg, sub, 10.5f, std::max(40.f, actionsStart - listX - 24.f)),
					listX + 16.f, rowTop + 31.f, 10.5f, subColor, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
				drawRowActions();
			}
			else if (row.kind == 2 && pres) {
				name = pres->panelName.empty() ? tr("Script.contextPresentation") : pres->panelName;
				std::string perr = (doc && doc->panels()) ? doc->panels()->panelError(0) : "";
				if (!perr.empty()) {
					sub = flatten(perr);
					subColor = p.danger;
				}
				else if (pres->openOnLoad) {
					sub = tr("Script.patchPresentationOpenOnLoad");
				}
				else {
					sub = tr("Script.contextStoredInPatch");
				}
				bool active = presentationIsActive();
				rowActions.push_back({tr("Script.patchModify"), false, HitAction::PatchPresentationOpen, 0, 0});
				rowActions.push_back({tr("Script.patchDesigner"), false, HitAction::PatchPresentationDesigner, 0, 0});
				rowActions.push_back({active ? tr("Script.patchActive") : tr("Script.patchInactive"), active, HitAction::PatchPresentationToggle, 0, 0});
				rowActions.push_back({tr("Script.patchRemove"), false, HitAction::PatchPresentationClear, 0, 0});
				float actionsStart = actionsLeft() - 8.f;
				std::string badge = active ? tr("Script.patchActive") : tr("Script.patchInactive");
				float badgeW = measureText(vg, badge, 10.f, 1);
				float nameMax = std::max(40.f, actionsStart - (listX + 16.f) - badgeW - 12.f);
				std::string trimmedName = ellipsizeText(vg, name, 12.5f, nameMax, 1);
				drawText(vg, trimmedName, listX + 16.f, rowTop + 14.f, 12.5f, p.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				float badgeX = listX + 16.f + measureText(vg, trimmedName, 12.5f, 1) + 8.f;
				if (badgeX + badgeW < actionsStart)
					drawText(vg, badge, badgeX, rowTop + 14.f, 10.f, active ? p.success : p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				drawText(vg, ellipsizeText(vg, sub, 10.5f, std::max(40.f, actionsStart - listX - 24.f)),
					listX + 16.f, rowTop + 31.f, 10.5f, subColor, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
				drawRowActions();
			}
			else if (row.kind == 3) {
				auto it = sm.subpatches.find(row.id);
				if (it == sm.subpatches.end())
					continue;
				const subpatch::Info& info = it->second;
				name = info.panelName.empty() ? (info.name.empty() ? tr("Script.contextGroupPanel") : info.name) : info.panelName;
				std::string perr = (doc && doc->panels()) ? doc->panels()->panelError(info.id) : "";
				if (!perr.empty()) {
					sub = flatten(perr);
					subColor = p.danger;
				}
				else {
					sub = info.name.empty() ? tr("Script.patchGroupPanel") : string::f(tr("Script.patchGroup").c_str(), info.name.c_str());
				}
				rowActions.push_back({tr("Script.patchModify"), false, HitAction::PatchGroupOpen, 0, info.id});
				rowActions.push_back({tr("Script.patchDesigner"), false, HitAction::PatchGroupDesigner, 0, info.id});
				rowActions.push_back({tr("Script.patchRemove"), false, HitAction::PatchGroupClear, 0, info.id});
				float actionsStart = actionsLeft() - 8.f;
				drawText(vg, ellipsizeText(vg, name, 12.5f, std::max(40.f, actionsStart - listX - 24.f), 1),
					listX + 16.f, rowTop + 14.f, 12.5f, p.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				drawText(vg, ellipsizeText(vg, sub, 10.5f, std::max(40.f, actionsStart - listX - 24.f)),
					listX + 16.f, rowTop + 31.f, 10.5f, subColor, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
				drawRowActions();
			}
		}
		nvgRestore(vg);
		Widget::draw(args);
		return;
	}
	Widget::draw(args);
}


static void performScriptHit(ScriptPanel* panel, HitAction action, int arg, int64_t data = 0) {
	if (!panel || !panel->internal)
		return;
	ScriptPanel::Internal* internal = panel->internal;
	auto selectedLib = [&]() -> LibItem* {
		if (internal->libSel >= 0 && internal->libSel < (int) internal->lib.size()) {
			LibItem* it = &internal->lib[internal->libSel];
			if (!it->attached)
				return it;
		}
		return NULL;
	};
	switch (action) {
		case HitAction::Tab:
			panel->showTab(arg);
			break;
		case HitAction::ClosePanel:
			panel->toggle();
			break;
		case HitAction::PaletteRow:
			panel->executePaletteRow(arg);
			break;
		case HitAction::ConsoleCopySelection:
			panel->copyConsoleOutput(false, true);
			break;
		case HitAction::ConsoleClear:
			internal->log.clear();
			internal->logScroll = 0;
			internal->consoleSelAnchorLine = -1;
			internal->consoleSelFocusLine = -1;
			break;
		case HitAction::ConsoleFilterAll:
			internal->consoleErrorsOnly = false;
			internal->logScroll = 0;
			break;
		case HitAction::ConsoleFilterErrors:
			internal->consoleErrorsOnly = true;
			internal->logScroll = 0;
			break;
		case HitAction::EditorRun:
			if (internal->panelEditKind != 0)
				panel->applyPanelScript();
			else
				panel->runEditor();
			break;
		case HitAction::EditorSave:
			panel->saveEditor();
			break;
		case HitAction::EditorReload:
			panel->reloadActiveEditor();
			break;
		case HitAction::EditorNew:
			panel->createNewEditor();
			break;
		case HitAction::EditorCopy:
			if (internal->editor->cursor != internal->editor->selection)
				internal->editor->copyClipboard();
			else if (APP && APP->window)
				APP->window->setClipboardString(internal->editor->text);
			if (APP && APP->event)
				APP->event->setSelectedWidget(internal->editor);
			break;
		case HitAction::EditorPaste:
			internal->editor->pasteClipboard();
			if (APP && APP->event)
				APP->event->setSelectedWidget(internal->editor);
			break;
		case HitAction::EditorCheck:
			panel->checkEditor();
			break;
		case HitAction::EditorToggleConsole:
			internal->editorSplitConsole = !internal->editorSplitConsole;
			saveEditorPrefs(internal->editor->fontSize, internal->editorSplitConsole, internal->editorSplitRatio);
			if (APP && APP->event)
				APP->event->setSelectedWidget(internal->editor);
			break;
		case HitAction::EditorOpenConsole:
			internal->consoleAutoScrollError = true;
			if (internal->log.errorCount > 0)
				internal->consoleErrorsOnly = true;
			panel->showTab(0);
			break;
		case HitAction::EditorContextBack: {
			bool patchContext = internal->panelEditKind != 0;
			Document* doc = APP->scene ? APP->scene->document : NULL;
			if (!patchContext && doc && internal->editorName != "untitled.as" &&
			    !scriptrepo::exists(internal->editorName, false) && doc->findAttachedScript(internal->editorName))
				patchContext = true;
			panel->showTab(patchContext ? 3 : 2);
			break;
		}
		case HitAction::EditorWelcomeTools:
			panel->showTab(2);
			break;
		case HitAction::EditorWelcomeNew:
			panel->createNewEditor();
			break;
		case HitAction::EditorSyncPatch:
			panel->syncAttachmentFromTool(internal->editorName);
			break;
		case HitAction::SwitchBuffer:
			panel->switchBuffer(arg);
			break;
		case HitAction::CloseBuffer:
			panel->closeBuffer(arg);
			break;
		case HitAction::NewBuffer:
			panel->createNewEditor();
			break;
		case HitAction::FindToggleCase:
			internal->findCaseSensitive = !internal->findCaseSensitive;
			panel->updateFindSearch();
			break;
		case HitAction::FindToggleWord:
			internal->findWholeWord = !internal->findWholeWord;
			panel->updateFindSearch();
			break;
		case HitAction::FindToggleRegex:
			internal->findRegex = !internal->findRegex;
			panel->updateFindSearch();
			break;
		case HitAction::FindPrev:
			if (internal->editor)
				internal->editor->findNext(false);
			break;
		case HitAction::FindNext:
			if (internal->editor)
				internal->editor->findNext(true);
			break;
		case HitAction::FindClose:
			panel->closeFind();
			break;
		case HitAction::FindReplace:
			if (internal->editor)
				internal->editor->replaceCurrent(internal->replaceField ? internal->replaceField->getText() : "");
			break;
		case HitAction::FindReplaceAll: {
			int count = internal->editor ? internal->editor->replaceAll(internal->replaceField ? internal->replaceField->getText() : "") : 0;
			internal->status = string::f(tr("Script.replacedCount").c_str(), count);
			break;
		}
		case HitAction::DiagnosticJumpCurrent:
			if (internal->editorSplitConsole) {
				internal->consoleErrorsOnly = true;
				internal->consoleAutoScrollError = true;
			}
			panel->jumpToDiagnostic(internal->diagnosticIndex);
			break;
		case HitAction::DiagnosticToggleProblems:
			internal->problemsExpanded = !internal->problemsExpanded;
			break;
		case HitAction::DiagnosticJumpRow:
			panel->jumpToDiagnostic(arg);
			break;
		case HitAction::DebugContinue:
			panel->debugResume(doc::DEBUG_CONTINUE);
			break;
		case HitAction::DebugStepOver:
			panel->debugResume(doc::DEBUG_STEP_OVER);
			break;
		case HitAction::DebugStepInto:
			panel->debugResume(doc::DEBUG_STEP_INTO);
			break;
		case HitAction::DebugStepOut:
			panel->debugResume(doc::DEBUG_STEP_OUT);
			break;
		case HitAction::DebugStop:
			panel->debugStop();
			break;
		case HitAction::StatusJumpDiagnostic:
			if (internal->editorSplitConsole) {
				internal->consoleErrorsOnly = true;
				internal->consoleAutoScrollError = true;
			}
			panel->jumpToDiagnostic(internal->diagnosticIndex);
			break;
		case HitAction::ToolsOpen: {
			if (LibItem* it = selectedLib()) {
				if (it->builtin) {
					std::string created;
					if (panel->duplicateTool(it->name, true, &created))
						panel->openScript(created, false);
				}
				else {
					panel->openScript(it->name, false);
				}
			}
			break;
		}
		case HitAction::ToolsRun: {
			LibItem* it = selectedLib();
			if (!it)
				break;
			panel->runToolByName(it->name, it->builtin, true);
			break;
		}
		case HitAction::ToolsUse: {
			LibItem* it = selectedLib();
			if (!it)
				break;
			if (it->builtin) {
				std::string created;
				if (!panel->duplicateTool(it->name, true, &created))
					break;
				panel->useToolInPatch(created, false);
			}
			else if (it->inPatch) {
				Document* doc = APP->scene ? APP->scene->document : NULL;
				if (doc) {
					for (int i = 0; i < (int) doc->attachedScripts().size(); i++) {
						if (doc->attachedScripts()[i].name == it->name) {
							panel->toggleAttachmentEnabled(i);
							break;
						}
					}
				}
			}
			else {
				panel->useToolInPatch(it->name, false);
			}
			break;
		}
		case HitAction::ToolsToggleFavorite: {
			LibItem* it = selectedLib();
			if (!it || it->builtin)
				break;
			std::string err;
			if (!scriptrepo::setMetadata(it->name, it->description, it->tags, !it->favorite, &err))
				panel->pushLog(err.empty() ? tr("Script.toolsMetaSaved") : err, true);
			std::string keep = it->name;
			panel->refreshLibrary();
			panel->selectLibraryItemByName(keep);
			break;
		}
		case HitAction::ToolsMenuToggle:
			internal->toolsMenuOpen = !internal->toolsMenuOpen;
			break;
		case HitAction::ToolsMenuClose:
			internal->toolsMenuOpen = false;
			break;
		case HitAction::ToolsFilterFavorites:
			internal->libFavoritesOnly = !internal->libFavoritesOnly;
			internal->libScroll = 0;
			internal->ensureLibVisible = true;
			break;
		case HitAction::ToolsNew:
			panel->createNewEditor();
			break;
		case HitAction::ToolsImport: {
			internal->toolsMenuOpen = false;
			osdialog_filters* filters = osdialog_filters_parse("AngelScript (.as):as");
			char* pathC = osdialog_file(OSDIALOG_OPEN, scriptrepo::userDir().c_str(), NULL, filters);
			if (filters)
				osdialog_filters_free(filters);
			if (pathC) {
				std::string path = pathC;
				std::free(pathC);
				std::string created, err;
				if (scriptrepo::importTool(path, &created, &err)) {
					panel->refreshLibrary();
					panel->selectLibraryItemByName(created);
					panel->pushLog(string::f(tr("Script.toolsImported").c_str(), created.c_str()), false, true);
					panel->openScript(created, false);
				}
				else {
					panel->pushLog(string::f(tr("Script.toolsImportFailed").c_str(), err.c_str()), true);
				}
			}
			break;
		}
		case HitAction::ToolsExport: {
			internal->toolsMenuOpen = false;
			LibItem* it = selectedLib();
			if (!it)
				break;
			std::string source, err;
			if (!scriptrepo::read(it->name, &source, it->builtin, &err)) {
				panel->pushLog(err.empty() ? tr("Script.error.notFound") : err, true);
				break;
			}
			osdialog_filters* filters = osdialog_filters_parse("AngelScript (.as):as");
			char* pathC = osdialog_file(OSDIALOG_SAVE, scriptrepo::userDir().c_str(), it->name.c_str(), filters);
			if (filters)
				osdialog_filters_free(filters);
			if (!pathC)
				break;
			std::string path = pathC;
			std::free(pathC);
			if (system::getExtension(path) != ".as")
				path += ".as";
			try {
				std::vector<uint8_t> data(source.begin(), source.end());
				system::writeFile(path, data);
				panel->pushLog(string::f(tr("Script.toolsExported").c_str(), path.c_str()), false, true);
			}
			catch (...) {
				panel->pushLog(string::f(tr("Script.toolsExportFailed").c_str(), path.c_str()), true);
			}
			break;
		}
		case HitAction::ToolsRename: {
			internal->toolsMenuOpen = false;
			LibItem* it = selectedLib();
			if (!it || it->builtin)
				break;
			char* resultC = osdialog_prompt(OSDIALOG_INFO, tr("Script.renamePrompt").c_str(), it->name.c_str());
			if (!resultC)
				break;
			std::string newNameRaw = trim(resultC);
			std::free(resultC);
			std::string newName = scriptrepo::normalizeName(newNameRaw);
			if (newName.empty()) {
				panel->pushLog(tr("Script.invalidName"), true);
				break;
			}
			if (newName == it->name)
				break;
			std::string err;
			std::string oldName = it->name;
			if (!scriptrepo::rename(oldName, newName, &err)) {
				panel->pushLog(err.empty() ? tr("Script.error.renameFailed") : err, true);
				break;
			}
			Document* doc = APP->scene ? APP->scene->document : NULL;
			if (doc) {
				if (ScriptAttachment* s = doc->findAttachedScript(oldName))
					s->name = newName;
			}
			for (EditorBuffer& b : internal->buffers) {
				if (b.panelEditKind == 0 && b.editorName == oldName) {
					b.editorName = newName;
					b.nameField = newName;
				}
			}
			if (internal->panelEditKind == 0 && internal->editorName == oldName) {
				internal->editorName = newName;
				if (internal->nameField)
					internal->nameField->setText(newName);
			}
			panel->refreshLibrary();
			panel->selectLibraryItemByName(newName);
			panel->pushLog(string::f(tr("Script.toolsRenamed").c_str(), newName.c_str()), false, true);
			break;
		}
		case HitAction::ToolsDuplicate: {
			internal->toolsMenuOpen = false;
			LibItem* it = selectedLib();
			if (!it)
				break;
			bool wasBuiltin = it->builtin;
			std::string created;
			if (panel->duplicateTool(it->name, it->builtin, &created) && wasBuiltin)
				panel->openScript(created, false);
			break;
		}
		case HitAction::ToolsDelete: {
			internal->toolsMenuOpen = false;
			LibItem* it = selectedLib();
			if (!it || it->builtin)
				break;
			std::string msg = string::f(tr("Script.toolsConfirmDelete").c_str(), it->name.c_str());
			if (!osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, msg.c_str()))
				break;
			std::string name = it->name, err;
			if (!scriptrepo::remove(name, &err)) {
				panel->pushLog(err.empty() ? tr("Script.error.deleteFailed") : err, true);
				break;
			}
			panel->refreshLibrary();
			panel->pushLog(string::f(tr("Script.toolsDeleted").c_str(), name.c_str()), false, true);
			break;
		}
		case HitAction::ToolsReveal:
			internal->toolsMenuOpen = false;
			system::openDirectory(scriptrepo::userDir());
			break;
		case HitAction::ToolsEditDescription: {
			internal->toolsMenuOpen = false;
			LibItem* it = selectedLib();
			if (!it || it->builtin)
				break;
			char* resultC = osdialog_prompt(OSDIALOG_INFO, tr("Script.toolsDescriptionPrompt").c_str(), it->description.c_str());
			if (!resultC)
				break;
			std::string desc = trim(resultC);
			std::free(resultC);
			std::string err;
			if (!scriptrepo::setMetadata(it->name, desc, it->tags, it->favorite, &err))
				panel->pushLog(err.empty() ? tr("Script.toolsMetaSaved") : err, true);
			std::string keep = it->name;
			panel->refreshLibrary();
			panel->selectLibraryItemByName(keep);
			break;
		}
		case HitAction::ToolsEditTags: {
			internal->toolsMenuOpen = false;
			LibItem* it = selectedLib();
			if (!it || it->builtin)
				break;
			char* resultC = osdialog_prompt(OSDIALOG_INFO, tr("Script.toolsTagsPrompt").c_str(), it->tags.c_str());
			if (!resultC)
				break;
			std::string tags = trim(resultC);
			std::free(resultC);
			std::string err;
			if (!scriptrepo::setMetadata(it->name, it->description, tags, it->favorite, &err))
				panel->pushLog(err.empty() ? tr("Script.toolsMetaSaved") : err, true);
			std::string keep = it->name;
			panel->refreshLibrary();
			panel->selectLibraryItemByName(keep);
			break;
		}
		case HitAction::ToolsUsePresentation: {
			internal->toolsMenuOpen = false;
			LibItem* it = selectedLib();
			Document* doc = APP->scene ? APP->scene->document : NULL;
			if (!it || !doc)
				break;
			std::string toolName = it->name;
			if (it->builtin) {
				std::string created;
				if (!panel->duplicateTool(it->name, true, &created))
					break;
				toolName = created;
			}
			std::string source, err;
			if (!scriptrepo::read(toolName, &source, false, &err)) {
				panel->pushLog(err.empty() ? tr("Script.error.notFound") : err, true);
				break;
			}
			json_t* req = json_object();
			json_object_set_new(req, "name", json_string(toolName.c_str()));
			json_object_set_new(req, "source", json_stringn(source.data(), source.size()));
			json_t* res = NULL;
			bool ok = doc->dispatchCall("presentation.set", req, true, &res, &err);
			if (res)
				json_decref(res);
			json_decref(req);
			if (ok) {
				panel->pushLog(string::f(tr("Script.toolsPresentationSet").c_str(), toolName.c_str()), false, true);
				panel->refreshLibrary();
				panel->showTab(3);
			}
			else {
				panel->pushLog(err.empty() ? tr("Script.toolsPresentationFailed") : err, true);
			}
			break;
		}
		case HitAction::LibSelectRow:
			if (arg >= 0 && arg < (int) internal->lib.size())
				internal->libSel = arg;
			break;
		case HitAction::LibOpenRow:
			if (arg >= 0 && arg < (int) internal->lib.size()) {
				LibItem it = internal->lib[arg];
				if (it.builtin) {
					std::string created;
					if (panel->duplicateTool(it.name, true, &created))
						panel->openScript(created, false);
				}
				else {
					panel->openScript(it.name, it.builtin);
				}
			}
			break;
		case HitAction::PatchToggleActive:
			panel->toggleAttachmentEnabled(arg);
			break;
		case HitAction::PatchToggleAutorun:
			panel->toggleAttachmentAutorun(arg);
			break;
		case HitAction::PatchSync: {
			Document* doc = APP->scene ? APP->scene->document : NULL;
			if (doc && arg >= 0 && arg < (int) doc->attachedScripts().size())
				panel->syncAttachmentFromTool(doc->attachedScripts()[arg].name);
			break;
		}
		case HitAction::PatchOpenAttached: {
			Document* doc = APP->scene ? APP->scene->document : NULL;
			if (doc && arg >= 0 && arg < (int) doc->attachedScripts().size())
				panel->openScript(doc->attachedScripts()[arg].name, false);
			break;
		}
		case HitAction::PatchSaveCopyAsTool:
			panel->saveAttachedAsTool(arg);
			break;
		case HitAction::PatchDetach: {
			Document* doc = APP->scene ? APP->scene->document : NULL;
			if (!doc || arg < 0 || arg >= (int) doc->attachedScripts().size())
				break;
			std::string name = doc->attachedScripts()[arg].name;
			std::string msg = string::f(tr("Script.toolsConfirmRemovePatch").c_str(), name.c_str());
			if (!osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, msg.c_str()))
				break;
			doc->detachScript(name);
			panel->refreshLibrary();
			panel->pushLog(string::f(tr("Script.detached").c_str(), name.c_str()));
			break;
		}
		case HitAction::PatchAddTool:
			panel->showTab(2);
			break;
		case HitAction::PatchPresentationOpen:
			panel->openPanelSource(true, 0);
			break;
		case HitAction::PatchPresentationToggle: {
			Document* doc = APP->scene ? APP->scene->document : NULL;
			if (!doc)
				break;
			bool active = !presentationIsActive();
			json_t* req = json_object();
			json_object_set_new(req, "active", json_boolean(active));
			json_t* res = NULL;
			std::string err;
			bool ok = doc->dispatchCall("presentation.setActive", req, true, &res, &err);
			if (res)
				json_decref(res);
			json_decref(req);
			if (!ok && !err.empty())
				panel->pushLog(err, true);
			panel->refreshLibrary();
			break;
		}
		case HitAction::PatchPresentationClear: {
			Document* doc = APP->scene ? APP->scene->document : NULL;
			if (!doc)
				break;
			std::string msg = string::f(tr("Script.toolsConfirmRemovePatch").c_str(), tr("Script.contextPresentation").c_str());
			if (!osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, msg.c_str()))
				break;
			json_t* req = json_object();
			json_t* res = NULL;
			std::string err;
			bool ok = doc->dispatchCall("presentation.clear", req, true, &res, &err);
			if (res)
				json_decref(res);
			json_decref(req);
			if (!ok && !err.empty())
				panel->pushLog(err, true);
			panel->refreshLibrary();
			break;
		}
		case HitAction::PatchPresentationDesigner:
			panelDesignerOpen(true, 0);
			break;
		case HitAction::PatchGroupOpen:
			panel->openPanelSource(false, data);
			break;
		case HitAction::PatchGroupClear: {
			Document* doc = APP->scene ? APP->scene->document : NULL;
			if (!doc)
				break;
			subpatch::Manager& sm = subpatch::get();
			auto it = sm.subpatches.find(data);
			std::string label = it != sm.subpatches.end() && !it->second.name.empty() ? it->second.name : tr("Script.patchGroupPanel");
			std::string msg = string::f(tr("Script.toolsConfirmRemovePatch").c_str(), label.c_str());
			if (!osdialog_message(OSDIALOG_WARNING, OSDIALOG_OK_CANCEL, msg.c_str()))
				break;
			json_t* req = json_object();
			json_object_set_new(req, "id", json_integer(data));
			json_t* res = NULL;
			std::string err;
			bool ok = doc->dispatchCall("subpatches.clearPanel", req, true, &res, &err);
			if (res)
				json_decref(res);
			json_decref(req);
			if (!ok && !err.empty())
				panel->pushLog(err, true);
			panel->refreshLibrary();
			break;
		}
		case HitAction::PatchGroupDesigner:
			panelDesignerOpen(false, data);
			break;
		default:
			break;
	}
}

void ScriptPanel::onButton(const ButtonEvent& e) {
	if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
		internal->prevMousePos = internal->lastMousePos;
		internal->lastMousePos = e.pos;
	}
	if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
		if (e.pos.y >= 0.f && e.pos.y < kScriptSplitterH) {
			resizing = true;
			e.consume(this);
			return;
		}
		if (internal->tab == 1 && internal->editorSplitConsole &&
		    internal->editorSplitDividerRect.size.x > 0.f && internal->editorSplitDividerRect.contains(e.pos)) {
			internal->draggingEditorSplit = true;
			e.consume(this);
			return;
		}
		bool consoleView = internal->tab == 0 || (internal->tab == 1 && internal->editorSplitConsole);
		if (consoleView) {
			int line = 0, col = 0;
			if (consolePosFromMouse(e.pos, &line, &col)) {
				if (line >= 0 && line < (int) internal->consoleRows.size() && internal->consoleRows[line].linkLine > 0) {
					const ConsoleRow& row = internal->consoleRows[line];
					jumpToLocation(row.linkLine, row.linkColumn);
					e.consume(this);
					return;
				}
				internal->consoleSelAnchorLine = line;
				internal->consoleSelFocusLine = line;
				internal->consoleSelAnchorCol = col;
				internal->consoleSelFocusCol = col;
				internal->consoleSelecting = true;
				if (APP && APP->event)
					APP->event->setSelectedWidget(this);
				e.consume(this);
				return;
			}
		}
		for (auto it = internal->hits.rbegin(); it != internal->hits.rend(); ++it) {
			if (it->enabled && it->rect.contains(e.pos)) {
				performScriptHit(this, it->action, it->arg, it->data);
				widget::Widget* focus = (APP && APP->event && APP->event->selectedWidget) ? APP->event->selectedWidget : this;
				e.consume(focus);
				return;
			}
		}
	}
	OpaqueWidget::onButton(e);
}


void ScriptPanel::onDoubleClick(const DoubleClickEvent& e) {
	if (std::fabs(internal->lastMousePos.x - internal->prevMousePos.x) > 5.f ||
	    std::fabs(internal->lastMousePos.y - internal->prevMousePos.y) > 5.f)
		return;
	if (internal->lastMousePos.y >= 0.f && internal->lastMousePos.y < kScriptSplitterH) {
		panelHeight = 330.f;
		e.consume(this);
		return;
	}
	if (internal->tab == 1 && internal->editorSplitConsole &&
	    internal->editorSplitDividerRect.size.x > 0.f && internal->editorSplitDividerRect.contains(internal->lastMousePos)) {
		internal->editorSplitRatio = 0.62f;
		if (internal->editor)
			saveEditorPrefs(internal->editor->fontSize, internal->editorSplitConsole, internal->editorSplitRatio);
		e.consume(this);
		return;
	}
	for (auto it = internal->hits.rbegin(); it != internal->hits.rend(); ++it) {
		if (it->enabled && it->rect.contains(internal->lastMousePos) && it->doubleAction != HitAction::None) {
			performScriptHit(this, it->doubleAction, it->arg, it->data);
			e.consume(this);
			return;
		}
	}
}


void ScriptPanel::onDragStart(const DragStartEvent& e) {
	if (resizing || internal->consoleSelecting || internal->draggingEditorSplit)
		e.consume(this);
}


void ScriptPanel::onDragHover(const DragHoverEvent& e) {
	bool consoleView = internal->tab == 0 || (internal->tab == 1 && internal->editorSplitConsole);
	if (internal->consoleSelecting && consoleView) {
		int line = 0, col = 0;
		if (consolePosFromMouse(e.pos, &line, &col)) {
			internal->consoleSelFocusLine = line;
			internal->consoleSelFocusCol = col;
		}
		e.consume(this);
		return;
	}
	OpaqueWidget::onDragHover(e);
}


void ScriptPanel::onDragMove(const DragMoveEvent& e) {
	if (resizing) {
		panelHeight = math::clamp(panelHeight - e.mouseDelta.y, 160.f, 800.f);
		e.consume(this);
		return;
	}
	if (internal->draggingEditorSplit && internal->editorSplitAvailable > 1.f) {
		float delta = internal->editorSplitHorizontal ? e.mouseDelta.x : e.mouseDelta.y;
		internal->editorSplitRatio = math::clamp(internal->editorSplitRatio + delta / internal->editorSplitAvailable, 0.30f, 0.80f);
		e.consume(this);
	}
}


void ScriptPanel::onDragEnd(const DragEndEvent& e) {
	if (resizing || internal->consoleSelecting || internal->draggingEditorSplit) {
		if (internal->draggingEditorSplit && internal->editor)
			saveEditorPrefs(internal->editor->fontSize, internal->editorSplitConsole, internal->editorSplitRatio);
		resizing = false;
		internal->consoleSelecting = false;
		internal->draggingEditorSplit = false;
		e.consume(this);
	}
}


void ScriptPanel::onHoverScroll(const HoverScrollEvent& e) {
	// Let child widgets (code editor, find fields, palette field...) receive the
	// wheel first, matching normal OpaqueWidget dispatch in the rest of Rack.
	OpaqueWidget::onHoverScroll(e);
	if (e.isConsumed())
		return;
	if (internal->paletteVisible) {
		e.consume(this);
		return;
	}
	if (internal->tab == 0) {
		internal->logScroll += (int) std::round(e.scrollDelta.y * 3.f);
		e.consume(this);
	}
	else if (internal->tab == 1) {
		if (internal->editorSplitConsole && internal->consolePaneRect.size.x > 0.f && internal->consolePaneRect.contains(e.pos))
			internal->logScroll += (int) std::round(e.scrollDelta.y * 3.f);
		else if (internal->editor)
			internal->editor->scrollByDelta((float) e.scrollDelta.y);
		e.consume(this);
	}
	else if (internal->tab == 2) {
		internal->libScroll -= (int) std::round(e.scrollDelta.y * 2.f);
		if (internal->libScroll < 0) internal->libScroll = 0;
		e.consume(this);
	}
	else if (internal->tab == 3) {
		internal->patchScroll -= (int) std::round(e.scrollDelta.y * 28.f);
		if (internal->patchScroll < 0) internal->patchScroll = 0;
		if (internal->patchScroll > internal->patchMaxScroll) internal->patchScroll = internal->patchMaxScroll;
		e.consume(this);
	}
}


widget::Widget* createScriptPanel() {
	ScriptPanel* panel = new ScriptPanel;
	gPanelForCurrentContext = panel;
	return panel;
}


bool scriptPanelIsVisible() {
	if (!APP || !APP->scene)
		return false;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	return panel && panel->isVisible();
}


void scriptPanelToggle() {
	if (!APP || !APP->scene)
		return;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (panel)
		panel->toggle();
}


void scriptPanelShow() {
	if (!APP || !APP->scene)
		return;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (panel) {
		panel->show();
		panel->syncEditorFromDocument(true);
		panel->showTab(panel->internal->tab);
	}
}


void scriptPanelHide() {
	if (!APP || !APP->scene)
		return;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (panel && panel->isVisible())
		panel->toggle();
}


int scriptPanelTab() {
	if (!APP || !APP->scene)
		return 0;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	return panel ? panel->internal->tab : 0;
}


std::string scriptPanelTabName(int tab) {
	switch (tab) {
		case 0: return "console";
		case 1: return "editor";
		case 2: return "tools";
		case 3: return "patch";
		default: return "console";
	}
}


void scriptPanelShowTab(int tab) {
	if (!APP || !APP->scene)
		return;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (panel) {
		panel->show();
		panel->showTab(tab);
	}
}


float scriptPanelHeight() {
	if (!APP || !APP->scene)
		return 0.f;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (panel && panel->isVisible())
		return panel->panelHeight;
	return 0.f;
}


void scriptPanelSetHeight(float height) {
	if (!APP || !APP->scene)
		return;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (panel)
		panel->panelHeight = math::clamp(height, 160.f, 800.f);
}


void scriptPanelToggleSplitConsole() {
	if (!APP || !APP->scene)
		return;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (!panel || !panel->internal)
		return;
	panel->showTab(1);
	panel->internal->editorSplitConsole = !panel->internal->editorSplitConsole;
	if (panel->internal->editor) {
		saveEditorPrefs(panel->internal->editor->fontSize, panel->internal->editorSplitConsole, panel->internal->editorSplitRatio);
		if (APP->event)
			APP->event->setSelectedWidget(panel->internal->editor);
	}
}


void scriptPanelOpenScript(const std::string& name) {
	if (!APP || !APP->scene)
		return;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (panel) {
		panel->show();
		panel->openScript(name, !scriptrepo::exists(name, false) && scriptrepo::exists(name, true));
	}
}


bool scriptPanelRunFavorite(int index) {
	if (!APP || !APP->scene)
		return false;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (!panel || !panel->internal)
		return false;
	panel->refreshLibrary();
	return panel->runFavoriteTool(index);
}


void scriptPanelOpenPanelSource(bool presentation, int64_t subpatchId) {
	if (!APP || !APP->scene)
		return;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (panel)
		panel->openPanelSource(presentation, subpatchId);
}


bool scriptPanelConfirmQuit() {
	if (!APP || !APP->scene)
		return true;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (!panel)
		return true;
	return panel->confirmQuit();
}


json_t* scriptPanelEditorStateJson() {
	if (!APP || !APP->scene)
		return NULL;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (!panel || !panel->internal || !panel->internal->editor)
		return NULL;
	ScriptPanel::Internal* in = panel->internal;
	json_t* out = json_object();
	json_object_set_new(out, "active", json_integer(in->activeBuffer));
	json_object_set_new(out, "name", json_string(in->editorName.c_str()));
	json_object_set_new(out, "fileName", json_string((in->panelEditKind != 0 ? in->panelEditName : in->editorName).c_str()));
	json_object_set_new(out, "panelKind", json_integer(in->panelEditKind));
	json_object_set_new(out, "panelSubpatchId", json_integer(in->panelEditSubpatchId));
	const char* context = in->panelEditKind != 0 ? "interface" : (in->editorName == "untitled.as" ? "new" : "tool");
	json_object_set_new(out, "context", json_string(context));
	bool attached = false, attachedEnabled = false, attachedAutorun = false, outOfSync = false;
	bool fileExists = false;
	if (APP && APP->scene && APP->scene->document && in->panelEditKind == 0 && in->editorName != "untitled.as") {
		Document* doc = APP->scene->document;
		fileExists = scriptrepo::exists(in->editorName, false);
		for (ScriptAttachment& s : doc->attachedScripts()) {
			if (s.name == in->editorName) {
				attached = true;
				attachedEnabled = s.enabled;
				attachedAutorun = s.autorun;
				if (fileExists) {
					std::string fileSource, readErr;
					if (scriptrepo::read(in->editorName, &fileSource, false, &readErr))
						outOfSync = (fileSource != s.source);
				}
				break;
			}
		}
	}
	json_object_set_new(out, "sourceOfTruth", json_string(in->panelEditKind != 0 ? "patch" : ((attached && !fileExists) ? "patch-copy" : "file")));
	json_object_set_new(out, "attached", json_boolean(attached));
	json_object_set_new(out, "attachmentEnabled", json_boolean(attachedEnabled));
	json_object_set_new(out, "attachmentAutorun", json_boolean(attachedAutorun));
	json_object_set_new(out, "outOfSync", json_boolean(outOfSync));
	json_object_set_new(out, "dirty", json_boolean(in->editorDirty));
	json_object_set_new(out, "cursor", json_integer(in->editor->cursor));
	json_object_set_new(out, "selection", json_integer(in->editor->selection));
	json_object_set_new(out, "text", json_stringn(in->editor->text.data(), in->editor->text.size()));
	json_object_set_new(out, "status", json_string(in->status.c_str()));
	json_object_set_new(out, "statusError", json_boolean(in->statusError));
	bool dbgActive = in->debugActive;
	int dbgLine = in->debugLine;
	if (APP && APP->scene && APP->scene->document) {
		dbgActive = APP->scene->document->debugActive();
		dbgLine = dbgActive ? APP->scene->document->debugLine() : 0;
	}
	json_object_set_new(out, "debugActive", json_boolean(dbgActive));
	json_object_set_new(out, "debugLine", json_integer(dbgLine));
	json_t* bps = json_array();
	for (int bp : in->editor->breakpoints)
		json_array_append_new(bps, json_integer(bp));
	json_object_set_new(out, "breakpoints", bps);
	json_t* diags = json_array();
	for (const editor::Diagnostic& d : in->diagnostics) {
		json_t* dj = json_object();
		json_object_set_new(dj, "line", json_integer(d.line));
		json_object_set_new(dj, "column", json_integer(d.column));
		json_object_set_new(dj, "severity", json_string(d.severity == editor::DiagnosticSeverity::Warning ? "warning" : "error"));
		json_object_set_new(dj, "message", json_string(d.message.c_str()));
		json_object_set_new(dj, "raw", json_string(d.raw.c_str()));
		json_array_append_new(diags, dj);
	}
	json_object_set_new(out, "diagnostics", diags);
	json_t* tabs = json_array();
	for (int i = 0; i < (int) in->buffers.size(); i++) {
		const EditorBuffer& b = in->buffers[i];
		bool isActive = (i == in->activeBuffer);
		int panelKind = isActive ? in->panelEditKind : b.panelEditKind;
		int64_t subpatchId = isActive ? in->panelEditSubpatchId : b.panelEditSubpatchId;
		std::string name = isActive ? (in->panelEditKind != 0 ? in->panelEditName : in->editorName)
		                           : (b.panelEditKind != 0 ? b.panelEditName : b.editorName);
		bool dirty = isActive ? in->editorDirty : b.dirty;
		int64_t length = isActive ? (int64_t) in->editor->text.size() : (int64_t) b.text.size();
		json_t* tj = json_object();
		json_object_set_new(tj, "name", json_string(name.c_str()));
		json_object_set_new(tj, "panelKind", json_integer(panelKind));
		json_object_set_new(tj, "panelSubpatchId", json_integer(subpatchId));
		json_object_set_new(tj, "dirty", json_boolean(dirty));
		json_object_set_new(tj, "active", json_boolean(isActive));
		json_object_set_new(tj, "length", json_integer(length));
		json_array_append_new(tabs, tj);
	}
	json_object_set_new(out, "tabs", tabs);
	return out;
}


json_t* scriptPanelEditorDiagnosticsJson() {
	if (!APP || !APP->scene)
		return NULL;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (!panel || !panel->internal || !panel->internal->editor)
		return NULL;
	ScriptPanel::Internal* in = panel->internal;
	json_t* out = json_object();
	json_object_set_new(out, "name", json_string(in->editorName.c_str()));
	json_object_set_new(out, "fileName", json_string((in->panelEditKind != 0 ? in->panelEditName : in->editorName).c_str()));
	json_object_set_new(out, "panelKind", json_integer(in->panelEditKind));
	json_object_set_new(out, "panelSubpatchId", json_integer(in->panelEditSubpatchId));
	json_object_set_new(out, "dirty", json_boolean(in->editorDirty));
	json_object_set_new(out, "cursor", json_integer(in->editor->cursor));
	json_object_set_new(out, "selection", json_integer(in->editor->selection));
	int cursorLine = 0, cursorCol = 0;
	in->editor->cursorLineColumn(&cursorLine, &cursorCol);
	json_object_set_new(out, "line", json_integer(cursorLine + 1));
	json_object_set_new(out, "column", json_integer(cursorCol + 1));
	json_object_set_new(out, "length", json_integer((int64_t) in->editor->text.size()));
	json_object_set_new(out, "status", json_string(in->status.c_str()));
	json_object_set_new(out, "statusError", json_boolean(in->statusError));
	bool dbgActive = in->debugActive;
	int dbgLine = in->debugLine;
	if (APP && APP->scene && APP->scene->document) {
		dbgActive = APP->scene->document->debugActive();
		dbgLine = dbgActive ? APP->scene->document->debugLine() : 0;
	}
	json_object_set_new(out, "debugActive", json_boolean(dbgActive));
	json_object_set_new(out, "debugLine", json_integer(dbgLine));
	json_t* diags = json_array();
	for (const editor::Diagnostic& d : in->diagnostics) {
		json_t* dj = json_object();
		json_object_set_new(dj, "line", json_integer(d.line));
		json_object_set_new(dj, "column", json_integer(d.column));
		json_object_set_new(dj, "severity", json_string(d.severity == editor::DiagnosticSeverity::Warning ? "warning" : "error"));
		json_object_set_new(dj, "message", json_string(d.message.c_str()));
		json_object_set_new(dj, "raw", json_string(d.raw.c_str()));
		json_array_append_new(diags, dj);
	}
	json_object_set_new(out, "diagnostics", diags);
	return out;
}


bool scriptPanelEditorSource(std::string* source, std::string* filename, bool* panelOut) {
	if (!APP || !APP->scene)
		return false;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (!panel || !panel->internal || !panel->internal->editor)
		return false;
	ScriptPanel::Internal* in = panel->internal;
	if (source)
		*source = in->editor->text;
	if (filename)
		*filename = in->panelEditKind != 0 ? in->panelEditName : in->editorName;
	if (panelOut)
		*panelOut = in->panelEditKind != 0;
	return true;
}


bool scriptPanelEditorApplyText(const std::string& source) {
	if (!APP || !APP->scene)
		return false;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (!panel || !panel->internal || !panel->internal->editor)
		return false;
	ScriptPanel::Internal* in = panel->internal;
	int cursor = std::min(in->editor->cursor, (int) source.size());
	in->editor->applyTextReplacement(source, cursor, cursor);
	// Draft persistence is debounced by ScriptPanel::step(). Avoid an immediate
	// full snapshot + draft rewrite on every MCP edit.
	return true;
}


bool scriptPanelEditorSave(const std::string& name, std::string* statusOut, bool* errorOut) {
	if (!APP || !APP->scene)
		return false;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (!panel || !panel->internal || !panel->internal->editor)
		return false;
	ScriptPanel::Internal* in = panel->internal;
	bool ok = false;
	if (in->panelEditKind != 0) {
		ok = panel->applyPanelScript();
	}
	else {
		panel->saveEditor(name);
		ok = !in->statusError;
	}
	if (statusOut)
		*statusOut = in->status;
	if (errorOut)
		*errorOut = !ok;
	return ok;
}


} // namespace app
} // namespace rack
