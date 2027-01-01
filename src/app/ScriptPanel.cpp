#include <app/ScriptPanel.hpp>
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
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>


namespace rack {
namespace app {


using doc::Document;
using doc::ScriptAttachment;


namespace {


// Console panel top splitter: identical metrics/rendering to Scene::ViewSplitter.
static const float kScriptSplitterH = 9.f;
static const float kScriptHeaderH = 30.f;
static const float kScriptTopH = kScriptSplitterH + kScriptHeaderH;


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
	ScriptPalette p;
	p.bg = t.bg;
	p.panel = t.panel;
	p.header = t.header;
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
	p.warning = nvgRGB(0xff, 0xd7, 0x14);
	p.success = nvgRGB(0x90, 0xc7, 0x3e);
	p.lcd = nvgRGB(13, 15, 18);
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
	std::shared_ptr<window::Font> regular = APP->window->loadFont(asset::system("res/fonts/Inter-Regular.ttf"));
	std::shared_ptr<window::Font> medium = APP->window->loadFont(asset::system("res/fonts/Inter-Medium.ttf"));
	std::shared_ptr<window::Font> semibold = APP->window->loadFont(asset::system("res/fonts/Inter-SemiBold.ttf"));
	gFontMonoPtr = APP->window->loadFont(asset::system("res/fonts/ShareTechMono-Regular.ttf"));
	gFontRegular = regular ? regular->handle : -1;
	gFontMedium = medium ? medium->handle : -1;
	gFontSemiBold = semibold ? semibold->handle : -1;
	gFontMono = gFontMonoPtr ? gFontMonoPtr->handle : -1;
	if (gFontRegular < 0)
		gFontRegular = gFontMedium;
	if (gFontMedium < 0)
		gFontMedium = gFontRegular;
	if (gFontSemiBold < 0)
		gFontSemiBold = gFontMedium;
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


static std::string ellipsizeText(NVGcontext* vg, const std::string& text, float size, float maxW, int weight = 0, bool mono = false) {
	if (text.empty() || maxW <= 0.f)
		return "";
	if (measureText(vg, text, size, weight, mono) <= maxW)
		return text;
	std::string s = text;
	while (!s.empty() && measureText(vg, s + "…", size, weight, mono) > maxW) {
		while (!s.empty()) {
			unsigned char c = (unsigned char) s.back();
			s.pop_back();
			if ((c & 0xC0) != 0x80)
				break;
		}
	}
	return s + "…";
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


static std::string tr(const char* id) {
	return string::translate(id);
}




static double nowSeconds() {
	using clock = std::chrono::steady_clock;
	static const clock::time_point start = clock::now();
	return std::chrono::duration<double>(clock::now() - start).count();
}


static std::string editorDraftPath() {
	return asset::user("script-editor-draft.json");
}


static std::string editorPrefsPath() {
	return asset::user("script-editor-prefs.json");
}


static float loadEditorFontSize() {
	if (!system::isFile(editorPrefsPath()))
		return 12.5f;
	try {
		std::vector<uint8_t> data = system::readFile(editorPrefsPath());
		if (data.empty())
			return 12.5f;
		std::string text(data.begin(), data.end());
		json_error_t jerr;
		json_t* root = json_loads(text.c_str(), 0, &jerr);
		if (!root || !json_is_object(root)) {
			if (root)
				json_decref(root);
			return 12.5f;
		}
		float value = (float) getNumber(root, "fontSize", 12.5);
		json_decref(root);
		if (value < 8.f || value > 32.f)
			return 12.5f;
		return value;
	}
	catch (...) {
		return 12.5f;
	}
}


static void saveEditorFontSize(float size) {
	json_t* root = json_object();
	json_object_set_new(root, "fontSize", json_real(size));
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


static void utf8LineColumn(const std::string& s, int bytePos, int* lineOut, int* colOut) {
	bytePos = std::max(0, std::min(bytePos, (int) s.size()));
	int line = 0, col = 0;
	for (int i = 0; i < bytePos;) {
		unsigned char c = (unsigned char) s[i];
		if (c == '\n') {
			line++;
			col = 0;
			i++;
		}
		else {
			int step = std::max(1, std::min(utf8SeqLen(c), bytePos - i));
			i += step;
			col++;
		}
	}
	if (lineOut)
		*lineOut = line;
	if (colOut)
		*colOut = col;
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
		box.size.y = 28.f;
	}

	void onChange(const ChangeEvent& e) override {
		if (onChanged)
			onChanged();
	}

	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		if (drawBackground)
			drawRoundRect(vg, 0.f, 0.f, box.size.x, box.size.y, 3.f, bgColor, borderColor, 1.f);
		// Text + selection + caret via Blendish helper with the monospace font
		ensureFonts(vg);
		int font = gFontMono >= 0 ? gFontMono : gFontRegular;
		if (font < 0)
			return;
		nvgSave(vg);
		nvgScissor(vg, 0.f, 0.f, box.size.x, box.size.y);
		bndSetFont(font);
		int begin = std::min(cursor, selection);
		int end = (this == APP->event->selectedWidget) ? std::max(cursor, selection) : -1;
		NVGcolor hi = textColor;
		hi.a = 0.35f;
		float contentW = std::max(0.f, box.size.x - padding * 2.f - rightPad);
		bndIconLabelCaret(vg, padding, padding, contentW, box.size.y - padding * 2.f,
		                  -1, textColor, fontSize, text.c_str(), hi, begin, end);
		if (text.empty() && !placeholder.empty()) {
			NVGcolor ph = textColor;
			ph.a = 0.38f;
			bndIconLabelCaret(vg, padding, padding, contentW, box.size.y - padding * 2.f,
			                  -1, ph, fontSize, placeholder.c_str(), ph, 0, -1);
		}
		bndSetFont(APP->window->uiFont->handle);
		nvgRestore(vg);
	}

	int getTextPosition(math::Vec mousePos) override {
		NVGcontext* vg = APP->window->vg;
		ensureFonts(vg);
		int font = gFontMono >= 0 ? gFontMono : gFontRegular;
		if (font < 0)
			return 0;
		bndSetFont(font);
		float contentW = std::max(0.f, box.size.x - padding * 2.f - rightPad);
		int pos = bndIconLabelTextPosition(vg, padding, padding, contentW, box.size.y - padding * 2.f,
		                                   -1, fontSize, text.c_str(), mousePos.x, mousePos.y);
		bndSetFont(APP->window->uiFont->handle);
		if (pos < 0)
			pos = 0;
		if (pos > (int) text.size())
			pos = (int) text.size();
		return pos;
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


struct ApiSearchField : MonoTextField {
	std::function<bool(const SelectKeyEvent&)> onSpecialKey;

	ApiSearchField() {
		rightPad = 22.f;
	}

	void draw(const DrawArgs& args) override {
		MonoTextField::draw(args);
		if (!text.empty()) {
			NVGcolor c = textColor;
			c.a = 0.55f;
			ui::drawIcon(args.vg, "x", math::Vec(box.size.x - 18.f, (box.size.y - 11.f) * 0.5f), 11.f, c);
		}
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && !text.empty() && e.pos.x >= box.size.x - 22.f) {
			setText("");
			if (onChanged)
				onChanged();
			e.consume(this);
			return;
		}
		MonoTextField::onButton(e);
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			if (onSpecialKey && onSpecialKey(e)) {
				e.consume(this);
				return;
			}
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
		lineH = 17.f;
		padding = 8.f;
	}

	void setFontSize(float size) {
		fontSize = math::clamp(size, 8.f, 32.f);
		lineH = fontSize * 1.36f;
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
		std::string text = signatureProvider(ctx.name, ctx.argIndex);
		if (!text.empty()) {
			signatureText = text;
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
		for (const editor::SymbolInfo& sym : editor::collectSymbols(text)) {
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
		if (lineCache.source() != text)
			lineCache.update(text);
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
		signatureDirty = true;
		hideCompletion();
	}

	void setDiagnostics(const std::vector<editor::Diagnostic>& d) {
		diagnostics = d;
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
			return;
		}
		searchMatches = editor::findMatches(text, searchQuery, searchOptions);
		if (activeSearchIndex >= (int) searchMatches.size())
			activeSearchIndex = searchMatches.empty() ? -1 : (int) searchMatches.size() - 1;
	}

	void markChanged() {
		cursorVisiblePending = true;
		bracketCacheDirty = true;
		signatureDirty = true;
		refreshSearch();
		ChangeEvent eChange;
		onChange(eChange);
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

	/** Replaces the entire text as one undoable change (used by indent/format). */
	void applyTextReplacement(const std::string& newText, int newCursor, int newSelection) {
		if (newText == text) {
			cursor = std::max(0, std::min(newCursor, (int) text.size()));
			selection = std::max(0, std::min(newSelection, (int) text.size()));
			cursorVisiblePending = true;
			return;
		}
		int beforeCursor = cursor;
		int beforeSelection = selection;
		int start = 0;
		std::string erased = text;
		text = newText;
		cursor = std::max(0, std::min(newCursor, (int) text.size()));
		selection = std::max(0, std::min(newSelection, (int) text.size()));
		editor::TextChange change;
		change.start = start;
		change.erased = erased;
		change.inserted = newText;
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
		refreshSearch();
		if (lineCache.source() != text)
			lineCache.update(text);
	}

	void goToLocation(int line, int column) {
		int targetLine = std::max(0, line - 1);
		int targetCol = std::max(0, column - 1);
		if (lineCache.source() != text)
			lineCache.update(text);
		int clampedLine = std::max(0, std::min(targetLine, lineCache.lineCount() - 1));
		int lineStart = lineCache.lineStart(clampedLine);
		const std::string& lineText = lineCache.line(clampedLine);
		int byteOffset = utf8ByteOfColumn(lineText, targetCol);
		cursor = selection = std::min((int) text.size(), lineStart + byteOffset);
		bracketCacheDirty = true;
		signatureDirty = true;
		scrollLine = std::max(0, clampedLine - 2);
		scrollCol = std::max(0, targetCol - 8);
		cursorVisiblePending = true;
		hideCompletion();
	}

	void moveCursorByLines(int delta, bool select) {
		if (lineCache.source() != text)
			lineCache.update(text);
		string::Location loc = string::positionToLocation(text, cursor);
		int line = std::max(0, std::min(lineCache.lineCount() - 1, (int) loc.line + delta));
		loc.line = (size_t) line;
		cursor = (int) locationToPosition(text, loc);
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
		if (lineCache.source() != text)
			lineCache.update(text);
		int line = lineCache.lineAt(cursor);
		int col = utf8ColumnOfByte(lineCache.line(line), cursor - lineCache.lineStart(line));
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
		int byteOffset = utf8ByteOfColumn(newLine, col);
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
				if (lineCache.source() != text)
					lineCache.update(text);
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
				if (lineCache.source() != text)
					lineCache.update(text);
				refreshSearch();
			}
			return;
		}

		if (!pressed)
			return;
		// Swallow application shortcuts while editing (undo patch, open patch,
		// new patch, quit, group...), except tab switching owned by the script panel.
		bool allowTabShortcut = false;
		for (int key = GLFW_KEY_1; key <= GLFW_KEY_4; key++) {
			if (e.isKeyCommand(key, RACK_MOD_CTRL))
				allowTabShortcut = true;
		}
		if (e.isKeyCommand(GLFW_KEY_J, RACK_MOD_CTRL | GLFW_MOD_SHIFT))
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
		utf8LineColumn(text, cursor, &line, &col);
		int visible = std::max(1, (int) std::floor((box.size.y - padding * 2.f) / lineH));
		if (line < scrollLine)
			scrollLine = line;
		if (line >= scrollLine + visible)
			scrollLine = line - visible + 1;
		if (scrollLine < 0)
			scrollLine = 0;
		// horizontal scroll
		int cols = std::max(1, (int) std::floor((box.size.x - padding * 2.f - 44.f) / std::max(1.f, measureText(APP->window->vg, "M", fontSize, 0, true))));
		if (col < scrollCol)
			scrollCol = col;
		if (col >= scrollCol + cols)
			scrollCol = col - cols + 1;
		if (scrollCol < 0)
			scrollCol = 0;
	}

	static NVGcolor tokenColor(editor::TokenKind kind, const ScriptPalette& p) {
		bool hc = (settings::uiTheme == "hcdark");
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
		float lineH2 = 14.f;
		float w = maxW;
		float h = 8.f + lines.size() * lineH2;
		x = std::max(4.f, std::min(x, box.size.x - w - 4.f));
		if (y + h > box.size.y - 2.f)
			y = box.size.y - h - 2.f;
		if (y < 2.f)
			y = 2.f;
		drawRoundRect(vg, x, y, w, h, 3.f, alpha(p.header, 0.98f), alpha(p.borderStrong, 0.9f), 1.f);
		for (size_t i = 0; i < lines.size(); i++) {
			drawText(vg, ellipsizeText(vg, lines[i], 8.5f, w - 12.f), x + 6.f, y + 4.f + i * lineH2 + lineH2 * 0.5f,
				8.5f, p.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		}
	}

	void drawCompletion(NVGcontext* vg, float charW, float textX, float topY, const ScriptPalette& p) {
		if (!completionVisible || completionItems.empty())
			return;
		int n = (int) completionItems.size();
		int maxRows = std::min(n, 8);
		int first = 0;
		if (completionIndex >= maxRows)
			first = completionIndex - maxRows + 1;
		float rowH = 17.f;
		float w = std::min(std::max(180.f, box.size.x - 24.f), 260.f);
		int line = 0, col = 0;
		utf8LineColumn(text, cursor, &line, &col);
		float cx = textX + col * charW;
		float cy = topY + (line - scrollLine) * lineH;
		float x = std::max(4.f, std::min(cx, box.size.x - w - 4.f));
		float h = maxRows * rowH + 6.f;
		float y = cy + lineH;
		if (y + h > box.size.y - 4.f)
			y = std::max(4.f, cy - h - 2.f);
		drawRoundRect(vg, x, y, w, h, 3.f, alpha(p.header, 0.99f), alpha(p.borderStrong, 0.95f), 1.f);
		for (int r = 0; r < maxRows; r++) {
			int idx = first + r;
			const editor::CompletionItem& item = completionItems[idx];
			float rowY = y + 3.f + r * rowH + rowH * 0.5f;
			if (idx == completionIndex)
				drawRoundRect(vg, x + 2.f, rowY - rowH * 0.5f + 1.f, w - 4.f, rowH - 1.f, 2.f, alpha(p.accent, 0.18f));
			NVGcolor color = p.text;
			if (item.kind == editor::CompletionKind::Keyword)
				color = tokenColor(editor::TokenKind::Keyword, p);
			else if (item.kind == editor::CompletionKind::Type)
				color = tokenColor(editor::TokenKind::Type, p);
			else if (item.kind == editor::CompletionKind::Function || item.kind == editor::CompletionKind::Method)
				color = tokenColor(editor::TokenKind::String, p);
			drawText(vg, ellipsizeText(vg, item.label, 10.f, w - 16.f, 0, true), x + 8.f, rowY, 10.f, color, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
			if (!item.detail.empty())
				drawText(vg, ellipsizeText(vg, item.detail, 8.f, w * 0.45f, 0, true), x + w - 6.f, rowY, 8.f, alpha(p.muted, 0.9f), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, 0, true);
		}
		if (completionIndex >= 0 && completionIndex < n && !completionItems[completionIndex].documentation.empty()) {
			drawTooltip(vg, x, y + h + 2.f, w, completionItems[completionIndex].documentation, p);
		}
	}

	void draw(const DrawArgs& args) override {
		NVGcontext* vg = args.vg;
		const ScriptPalette p = scriptPalette();
		drawRoundRect(vg, 0.f, 0.f, box.size.x, box.size.y, 3.f, p.lcd, nvgRGBAf(1.f, 1.f, 1.f, 0.08f), 1.f);
		ensureFonts(vg);
		int font = gFontMono >= 0 ? gFontMono : gFontRegular;
		if (font < 0)
			return;
		if (lineCache.source() != text)
			lineCache.update(text);
		nvgSave(vg);
		nvgScissor(vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFontFaceId(vg, font);
		nvgFontSize(vg, fontSize);
		nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		float charW = measureText(vg, "M", fontSize, 0, true);
		if (charW < 1.f)
			charW = fontSize * 0.55f;
		float gutterW = 42.f;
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
		drawRoundRect(vg, 0.f, 0.f, gutterW, box.size.y, 0.f, nvgRGBAf(1.f, 1.f, 1.f, 0.025f));
		drawLine(vg, gutterW, 0.f, gutterW, box.size.y, nvgRGBAf(1.f, 1.f, 1.f, 0.06f));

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
		if (signatureDirty)
			updateSignatureHelp();
		int bracketPosA = bracketMatchA;
		int bracketPosB = bracketMatchB;
		int currentLine = 0;
		{
			int line0 = 0, col0 = 0;
			utf8LineColumn(text, cursor, &line0, &col0);
			currentLine = line0;
		}

		int searchHint = 0;
		for (int li = firstLine; li <= lastLine; li++) {
			float lineTop = topY + (li - scrollLine) * lineH;
			float y = lineTop + lineH * 0.5f;
			const std::string& line = lineCache.line(li);
			int lineStart = lineCache.lineStart(li);

			bool lineHasDiag = false;
			bool lineDiagWarning = false;
			int lineDiagColumn = 0;
			for (const editor::Diagnostic& d : diagnostics) {
				if (d.line != li + 1)
					continue;
				if (!lineHasDiag || (lineDiagWarning && d.severity != editor::DiagnosticSeverity::Warning)) {
					lineHasDiag = true;
					lineDiagWarning = (d.severity == editor::DiagnosticSeverity::Warning);
				}
				int col = std::max(1, d.column);
				if (lineDiagColumn == 0 || col < lineDiagColumn)
					lineDiagColumn = col;
			}
			if (li == currentLine && this == APP->event->selectedWidget) {
				nvgBeginPath(vg);
				nvgRect(vg, gutterW, lineTop + 1.f, box.size.x - gutterW, lineH - 1.f);
				nvgFillColor(vg, alpha(p.accent, 0.045f));
				nvgFill(vg);
			}
			if (debugLine == li + 1) {
				nvgBeginPath(vg);
				nvgRect(vg, gutterW, lineTop + 1.f, box.size.x - gutterW, lineH - 1.f);
				nvgFillColor(vg, nvgRGBAf(0.98f, 0.78f, 0.18f, 0.22f));
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgMoveTo(vg, 10.f, lineTop + 3.5f);
				nvgLineTo(vg, 17.f, lineTop + lineH * 0.5f);
				nvgLineTo(vg, 10.f, lineTop + lineH - 3.5f);
				nvgClosePath(vg);
				nvgFillColor(vg, nvgRGB(0xff, 0xd7, 0x14));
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
				int colA = utf8ColumnOfByte(line, a - lineStart);
				int colB = utf8ColumnOfByte(line, b - lineStart);
				nvgBeginPath(vg);
				nvgRect(vg, textX + colA * charW, lineTop + 1.f, (colB - colA) * charW, lineH - 1.f);
				if (mi == activeSearchIndex)
					nvgFillColor(vg, nvgRGBAf(0.98f, 0.62f, 0.18f, 0.45f));
				else
					nvgFillColor(vg, nvgRGBAf(0.95f, 0.82f, 0.25f, 0.18f));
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
			NVGcolor numColor = lineHasDiag ? (lineDiagWarning ? p.warning : p.danger) : alpha(p.muted, 0.55f);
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
					int colA = utf8ColumnOfByte(line, a - lineStart);
					int colB = utf8ColumnOfByte(line, b - lineStart);
					float sx = textX + colA * charW;
					float sw = (colB - colA) * charW;
					nvgBeginPath(vg);
					nvgRect(vg, sx, lineTop + 1.f, sw, lineH - 1.f);
					nvgFillColor(vg, nvgRGBAf(0.35f, 0.55f, 0.95f, 0.28f));
					nvgFill(vg);
				}
			}

			// bracket match highlight
			auto drawBracketHighlight = [&](int bytePos) {
				if (bytePos < lineStart || bytePos > lineStart + (int) line.size())
					return;
				int c = utf8ColumnOfByte(line, bytePos - lineStart);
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
			for (const editor::Token& tok : lineCache.lineTokens(li)) {
				int len = tok.end - tok.start;
				if (len <= 0)
					continue;
				std::string piece = line.substr(tok.start, len);
				int startCol = utf8ColumnOfByte(line, tok.start);
				nvgFillColor(vg, tokenColor(tok.kind, p));
				nvgText(vg, textX + startCol * charW, y, piece.c_str(), NULL);
			}
			if (lineHasDiag) {
				int cols = utf8ColumnOfByte(line, (int) line.size());
				int startCol = math::clamp(lineDiagColumn - 1, 0, cols);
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
			int line = 0, col = 0;
			utf8LineColumn(text, cursor, &line, &col);
			if (line >= scrollLine && line < scrollLine + visibleLines) {
				float cx = textX + col * charW;
				float cy = topY + (line - scrollLine) * lineH;
				nvgBeginPath(vg);
				nvgRect(vg, cx, cy + 1.f, 1.5f, lineH - 2.f);
				nvgFillColor(vg, nvgRGB(0xff, 0xd7, 0x14));
				nvgFill(vg);
			}
		}
		nvgRestore(vg);

		// Popups are drawn unclipped within the widget box.
		if (completionVisible)
			drawCompletion(vg, charW, textX, topY, p);
		else if (signatureVisible && !signatureText.empty()) {
			int sigLine = 0, sigCol = 0;
			utf8LineColumn(text, cursor, &sigLine, &sigCol);
			float sx = textX + sigCol * charW;
			float sy = topY + (sigLine - scrollLine) * lineH + lineH + 2.f;
			drawTooltip(vg, sx, sy, std::min(360.f, std::max(140.f, box.size.x - 16.f)), signatureText, p);
		}
		else if (!hoverText.empty() && APP && APP->event && APP->event->hoveredWidget == this) {
			float tx = hoverMousePos.x + 12.f;
			float ty = hoverMousePos.y + 16.f;
			drawTooltip(vg, tx, ty, std::min(300.f, std::max(120.f, box.size.x - 16.f)), hoverText, p);
		}
	}

	int getTextPosition(math::Vec mousePos) override {
		NVGcontext* vg = APP->window->vg;
		ensureFonts(vg);
		float charW = measureText(vg, "M", fontSize, 0, true);
		if (charW < 1.f)
			charW = fontSize * 0.55f;
		float gutterW = 42.f;
		float textX = gutterW + padding - scrollCol * charW;
		float topY = padding;
		int line = scrollLine + (int) std::floor((mousePos.y - topY) / lineH);
		if (line < 0)
			line = 0;
		int col = (int) std::round((mousePos.x - textX) / charW);
		if (col < 0)
			col = 0;
		// Clamp to lines
		int curLine = 0;
		int pos = 0;
		while (pos < (int) text.size() && curLine < line) {
			if (text[pos] == '\n')
				curLine++;
			pos++;
		}
		if (curLine < line)
			return (int) text.size();
		int lineEnd = pos;
		while (lineEnd < (int) text.size() && text[lineEnd] != '\n')
			lineEnd++;
		// Map requested display column to a UTF-8 byte offset without splitting codepoints.
		int byteOffset = 0;
		int curCol = 0;
		while (pos + byteOffset < lineEnd && curCol < col) {
			unsigned char c = (unsigned char) text[pos + byteOffset];
			(void) c;
			byteOffset++;
			while (pos + byteOffset < lineEnd && ((unsigned char) text[pos + byteOffset] & 0xC0) == 0x80)
				byteOffset++;
			curCol++;
		}
		return pos + byteOffset;
	}
};


////////////////////
// ScriptPanel
////////////////////


struct LogLine {
	std::string text;
	NVGcolor color;
	/** 1-based source location when this log line is clickable, 0 otherwise. */
	int line;
	int column;

	LogLine() : line(0), column(0) {}
	LogLine(const std::string& text, NVGcolor color) : text(text), color(color), line(0), column(0) {}
};


struct Hit {
	math::Rect rect;
	std::function<void()> action;
	std::function<void()> doubleAction;
	bool enabled = true;
};


struct LibItem {
	std::string name;
	bool builtin = false;
	bool attached = false;
	bool enabled = false;
	bool autorun = false;
	double modified = 0.0;
};


struct LibRow {
	int item;
	bool header;
	std::string label;
};


struct ApiItem {
	std::string kind;
	std::string category;
	std::string name;
	std::string signature;
	std::string description;
};


static const float kToolbarMargin = 8.f;
static const float kToolbarGap = 4.f;


struct ToolbarButtonSpec {
	const char* key;
	const char* icon;
};


static float toolbarButtonWidth(NVGcontext* vg, const std::string& label, bool hasIcon) {
	return std::max(44.f, measureText(vg, label, 10.5f, 1) + (hasIcon ? 36.f : 22.f));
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
	math::Rect name;
	float bottom = 0.f;
};


static EditorToolbarLayout layoutEditorToolbar(NVGcontext* vg, float panelWidth, float startY, float buttonH) {
	panelWidth = std::max(panelWidth, 160.f);
	static const ToolbarButtonSpec specs[] = {
		{"Script.run", "play"},
		{"Script.save", "save"},
		{"Script.reload", "refresh-cw"},
		{"Script.new", "file-plus"},
		{"Script.copy", "copy"},
		{"Script.paste", "clipboard-paste"},
		{"Script.check", "check"},
	};
	float bottom = startY;
	EditorToolbarLayout layout;
	layout.buttons = layoutToolbarButtons(vg, panelWidth, kToolbarMargin, startY, buttonH, specs, 7, &bottom);
	float firstRowRight = kToolbarMargin;
	for (const math::Rect& r : layout.buttons) {
		if (std::fabs(r.pos.y - startY) < 0.5f)
			firstRowRight = std::max(firstRowRight, r.pos.x + r.size.x);
	}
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
	const float margin = 8.f;
	const float h = 24.f;
	const float gap = 4.f;
	const float btn = 24.f;
	const float rightBlock = btn * 6.f + gap * 5.f; // 5 buttons + close, gaps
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
		float replaceBtnW = 64.f;
		float replaceAllW = 72.f;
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
	const float margin = 8.f;
	const float h = 22.f;
	const float gap = 3.f;
	const float addW = 24.f;
	float avail = std::max(60.f, panelWidth - margin * 2.f - addW - 6.f);
	if (count <= 0)
		count = 1;
	float totalGaps = gap * (count - 1);
	float w = std::min(160.f, std::max(48.f, (avail - totalGaps) / count));
	float totalW = w * count + totalGaps;
	if (totalW > avail) {
		w = std::max(24.f, (avail - totalGaps) / count);
		totalW = w * count + totalGaps;
	}
	float x = margin;
	for (int i = 0; i < count; i++) {
		math::Rect r(x, top, w, h);
		l.tabs.push_back(r);
		l.closes.push_back(math::Rect(x + w - 18.f, top + 3.f, 16.f, 16.f));
		x += w + gap;
	}
	l.add = math::Rect(panelWidth - margin - addW, top, addW, h);
	l.bottom = top + h;
	return l;
}


static math::Rect paletteFieldRect(float panelWidth, float headerH) {
	float w = std::min(460.f, std::max(160.f, panelWidth - 32.f));
	return math::Rect((panelWidth - w) * 0.5f, headerH + 14.f, w, 28.f);
}


static std::vector<math::Rect> layoutLibraryToolbar(NVGcontext* vg, float panelWidth, float startY, float buttonH, float* bottomOut) {
	static const ToolbarButtonSpec specs[] = {
		{"Script.open", "file-text"},
		{"Script.run", "play"},
		{"Script.attach", ""},
		{"Script.detach", ""},
		{"Script.enable", ""},
		{"Script.autorun", ""},
		{"Script.copy", ""},
		{"Script.delete", ""},
		{"Script.refresh", "refresh-cw"},
	};
	return layoutToolbarButtons(vg, panelWidth, kToolbarMargin, startY, buttonH, specs, 9, bottomOut);
}


static math::Rect apiSearchRect(float panelWidth, float headerH) {
	panelWidth = std::max(panelWidth, 160.f);
	float w = std::min(280.f, std::max(60.f, panelWidth - kToolbarMargin * 2.f));
	return math::Rect(kToolbarMargin, headerH + 7.f, w, 26.f);
}


static std::vector<math::Rect> layoutApiToolbar(NVGcontext* vg, float panelWidth, float headerH, float* bottomOut) {
	static const ToolbarButtonSpec specs[] = {
		{"Script.copy", "copy"},
		{"Script.insert", ""},
		{"Script.refresh", "refresh-cw"},
	};
	math::Rect search = apiSearchRect(panelWidth, headerH);
	float startX = search.pos.x + search.size.x + kToolbarMargin;
	return layoutToolbarButtons(vg, panelWidth, startX, headerH + 7.f, 26.f, specs, 3, bottomOut);
}


} // anonymous namespace


struct PaletteRow {
	std::string label;
	std::string detail;
	std::function<void()> action;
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
};


struct ScriptPanel::Internal {
	int tab = 0;
	std::vector<EditorBuffer> buffers;
	int activeBuffer = -1;
	ConsoleInput* consoleInput = NULL;
	CodeEditor* editor = NULL;
	ApiSearchField* apiSearch = NULL;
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

	std::vector<LogLine> log;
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

	std::vector<ApiItem> api;
	int apiSel = -1;
	int apiScroll = 0;
	int apiVisibleRows = 8;
	int apiTotal = 0;
	bool ensureApiVisible = false;
	bool apiLoaded = false;

	int consolePageLines = 8;
	std::vector<std::string> wrappedLog;
	std::vector<int> wrappedLogSource;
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
	math::Vec lastMousePos;
	math::Vec prevMousePos;
	int consoleWrapCols = -1;
	int consoleWrapTotal = -1;

	std::vector<Hit> hits;
	NVGcolor hoverColor;

	std::vector<LibRow> libraryRows() const {
		std::vector<LibRow> rows;
		rows.push_back({-1, true, tr("Script.lib.patchScripts")});
		for (int i = 0; i < (int) lib.size(); i++) {
			if (lib[i].attached)
				rows.push_back({i, false, ""});
		}
		rows.push_back({-1, true, tr("Script.lib.userScripts")});
		for (int i = 0; i < (int) lib.size(); i++) {
			if (!lib[i].attached && !lib[i].builtin)
				rows.push_back({i, false, ""});
		}
		rows.push_back({-1, true, tr("Script.lib.examples")});
		for (int i = 0; i < (int) lib.size(); i++) {
			if (!lib[i].attached && lib[i].builtin)
				rows.push_back({i, false, ""});
		}
		return rows;
	}
};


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
			else if (cmd == "scripts" || cmd == "examples") {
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
				if (cmd == "scripts" || cmd == "examples") {
					if (doc && !doc->attachedScripts().empty()) {
						LogLine h; h.text = tr("Script.patchScripts"); h.color = theme::palette().muted; internal->log.push_back(h);
						for (ScriptAttachment& s : doc->attachedScripts()) {
							LogLine l;
							l.text = std::string("  ") + s.name + "  [" + (s.enabled ? tr("Script.tag.enabled") : tr("Script.tag.disabled")) + "]" + (s.autorun ? "  [" + tr("Script.autorun") + "]" : "");
							l.color = theme::palette().text;
							internal->log.push_back(l);
						}
					}
					LogLine h; h.text = tr("Script.userScripts"); h.color = theme::palette().muted; internal->log.push_back(h);
					printList("user");
					LogLine h2; h2.text = tr("Script.examples"); h2.color = theme::palette().muted; internal->log.push_back(h2);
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
			else if (cmd == "attach") {
				if (doc && !arg.empty()) {
					std::string source, rerr;
					bool builtin = !scriptrepo::exists(arg, false) && scriptrepo::exists(arg, true);
					if (scriptrepo::read(arg, &source, builtin, &rerr)) {
						doc->attachScript(scriptrepo::normalizeName(arg), source, builtin, false);
						refreshLibrary();
						LogLine l; l.text = string::f(tr("Script.attached").c_str(), scriptrepo::normalizeName(arg).c_str()); l.color = scriptPalette().success; internal->log.push_back(l);
					}
					else {
						LogLine l; l.text = rerr; l.color = theme::palette().danger; internal->log.push_back(l);
					}
				}
				else {
					LogLine l; l.text = tr("Script.usageAttach"); l.color = theme::palette().muted; internal->log.push_back(l);
				}
			}
			else if (cmd == "detach") {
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
			else if (cmd == "api") {
				showTab(3);
				if (internal->apiSearch)
					internal->apiSearch->setText(arg);
				refreshApi();
				internal->apiScroll = 0;
				internal->apiSel = -1;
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
			static const char* metas[] = {"help", "clear", "models", "modules", "inspect", "scripts", "examples", "load", "save", "run", "reload", "attach", "detach", "api", "undo", "redo", "patch", "mcp", "presentation", "designer", "limits"};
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
	internal->editor->setFontSize(loadEditorFontSize());
	internal->editor->onFontSizeChanged = [](float size) {
		saveEditorFontSize(size);
	};
	internal->editor->onChangeCallback = [this]() {
		if (!internal->loadingEditor) {
			internal->editorDirty = true;
			internal->dirtyAt = nowSeconds();
		}
	};

	internal->apiSearch = new ApiSearchField;
	internal->apiSearch->placeholder = tr("Script.apiSearchPlaceholder");
	internal->apiSearch->fontSize = 12.f;
	addChild(internal->apiSearch);
	internal->apiSearch->onChanged = [this]() {
		refreshApi();
		internal->apiScroll = 0;
		internal->apiSel = -1;
	};
	internal->apiSearch->onSpecialKey = [this](const SelectKeyEvent& e) {
		return handleListKey(e);
	};

	internal->nameField = new MonoTextField;
	internal->nameField->placeholder = "script.as";
	internal->nameField->fontSize = 12.f;
	addChild(internal->nameField);

	internal->findField = new SearchField;
	internal->findField->placeholder = tr("Script.findPlaceholder");
	internal->findField->fontSize = 12.f;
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
	internal->replaceField->fontSize = 12.f;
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

	internal->paletteField = new SearchField;
	internal->paletteField->placeholder = tr("Script.palettePlaceholder");
	internal->paletteField->fontSize = 12.5f;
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


void ScriptPanel::snapshotActiveBuffer() {
	if (!internal->editor)
		return;
	if (internal->activeBuffer < 0 || internal->activeBuffer >= (int) internal->buffers.size()) {
		internal->buffers.push_back(EditorBuffer());
		internal->activeBuffer = (int) internal->buffers.size() - 1;
	}
	EditorBuffer& b = internal->buffers[internal->activeBuffer];
	b.editorName = internal->editorName;
	b.nameField = internal->nameField ? internal->nameField->getText() : internal->editorName;
	b.panelEditKind = internal->panelEditKind;
	b.panelEditSubpatchId = internal->panelEditSubpatchId;
	b.panelEditName = internal->panelEditName;
	b.baseline = internal->editorBaseline;
	b.text = internal->editor->text;
	b.cursor = internal->editor->cursor;
	b.selection = internal->editor->selection;
	b.scrollLine = internal->editor->scrollLine;
	b.scrollCol = internal->editor->scrollCol;
	b.history = internal->editor->history;
	b.breakpoints = internal->editor->breakpoints;
	b.diagnostics = internal->diagnostics;
	b.dirty = internal->editorDirty;
	b.dirtyAt = internal->dirtyAt;
	b.status = internal->status;
	b.statusError = internal->statusError;
}


void ScriptPanel::restoreActiveBuffer() {
	if (internal->activeBuffer < 0 || internal->activeBuffer >= (int) internal->buffers.size())
		return;
	const EditorBuffer& b = internal->buffers[internal->activeBuffer];
	internal->editorName = b.editorName;
	internal->panelEditKind = b.panelEditKind;
	internal->panelEditSubpatchId = b.panelEditSubpatchId;
	internal->panelEditName = b.panelEditName;
	internal->editorBaseline = b.baseline;
	internal->editor->text = b.text;
	internal->editor->cursor = b.cursor;
	internal->editor->selection = b.selection;
	internal->editor->scrollLine = b.scrollLine;
	internal->editor->scrollCol = b.scrollCol;
	internal->editor->history = b.history;
	internal->editor->breakpoints = b.breakpoints;
	internal->editor->cursorVisiblePending = false;
	internal->editor->hideCompletion();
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
		internal->editor->text.clear();
		internal->editor->cursor = internal->editor->selection = 0;
		internal->editor->scrollLine = internal->editor->scrollCol = 0;
		internal->editor->history.clear();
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
	snapshotActiveBuffer();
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
	snapshotActiveBuffer();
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
	snapshotActiveBuffer();
	saveDraft();
}


void ScriptPanel::loadDraft() {
	if (!system::isFile(editorDraftPath()))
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
	json_t* root = json_loads(text.c_str(), 0, &jerr);
	if (!root || !json_is_object(root)) {
		if (root)
			json_decref(root);
		return;
	}
	internal->buffers.clear();
	internal->activeBuffer = -1;
	json_t* tabsJ = json_object_get(root, "tabs");
	if (tabsJ && json_is_array(tabsJ)) {
		size_t count = json_array_size(tabsJ);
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
	internal->lib.clear();
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (doc) {
		for (ScriptAttachment& s : doc->attachedScripts()) {
			LibItem it;
			it.name = s.name;
			it.builtin = s.builtin;
			it.attached = true;
			it.enabled = s.enabled;
			it.autorun = s.autorun;
			internal->lib.push_back(it);
		}
	}
	json_t* listJ = scriptrepo::list();
	for (const char* key : {"user", "examples"}) {
		json_t* arr = json_object_get(listJ, key);
		if (!arr || !json_is_array(arr))
			continue;
		bool builtin = std::strcmp(key, "examples") == 0;
		size_t n = json_array_size(arr);
		for (size_t i = 0; i < n; i++) {
			json_t* e = json_array_get(arr, i);
			LibItem it;
			it.name = getString(e, "name", "");
			it.builtin = builtin;
			it.modified = getNumber(e, "modified", 0.0);
			internal->lib.push_back(it);
		}
	}
	json_decref(listJ);
	if (internal->libSel >= (int) internal->lib.size())
		internal->libSel = (int) internal->lib.size() - 1;
	internal->libLoaded = true;
}


void ScriptPanel::refreshApi() {
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return;
	json_t* manifest = doc->apiManifest();
	internal->api.clear();
	internal->apiTotal = 0;
	std::string filter = internal->apiSearch ? lowerStr(trim(internal->apiSearch->getText())) : "";
	if (manifest && json_is_array(manifest)) {
		size_t n = json_array_size(manifest);
		internal->apiTotal = (int) n;
		for (size_t i = 0; i < n; i++) {
			json_t* e = json_array_get(manifest, i);
			ApiItem it;
			it.kind = getString(e, "kind", "");
			it.category = getString(e, "category", "");
			it.name = getString(e, "name", "");
			it.signature = getString(e, "signature", "");
			it.description = getString(e, "description", "");
			if (!filter.empty()) {
				std::string hay = lowerStr(it.signature + " " + it.description + " " + it.category);
				if (hay.find(filter) == std::string::npos)
					continue;
			}
			internal->api.push_back(it);
		}
	}
	if (manifest) json_decref(manifest);
	auto catRank = [](const std::string& c) -> int {
		if (c == "Rack") return 0;
		if (c == "Module") return 1;
		if (c == "Param") return 2;
		if (c == "Port") return 3;
		if (c == "Cable") return 4;
		if (c == "Subpatch") return 5;
		if (c == "VirtualPort") return 6;
		if (c == "ModelInfo") return 7;
		if (c == "ScriptInfo") return 8;
		if (c == "Scripts") return 9;
		if (c == "Panel") return 10;
		if (c == "Component") return 11;
		if (c == "Macro") return 12;
		if (c == "CanvasImage") return 13;
		if (c == "Path") return 14;
		if (c == "Canvas") return 15;
		if (c == "MouseEvent") return 16;
		if (c == "KeyEvent") return 17;
		if (c == "TextEvent") return 18;
		if (c == "Global") return 19;
		return 20;
	};
	std::stable_sort(internal->api.begin(), internal->api.end(), [&](const ApiItem& a, const ApiItem& b) {
		int ra = catRank(a.category), rb = catRank(b.category);
		if (ra != rb)
			return ra < rb;
		if (a.kind != b.kind) {
			auto kindRank = [](const std::string& k) { return k == "type" ? 0 : (k == "property" ? 1 : (k == "function" ? 2 : 3)); };
			return kindRank(a.kind) < kindRank(b.kind);
		}
		if (a.name != b.name)
			return a.name < b.name;
		return a.signature < b.signature;
	});
	internal->apiLoaded = true;
	if (internal->apiSel >= (int) internal->api.size())
		internal->apiSel = (int) internal->api.size() - 1;
}


void ScriptPanel::openScript(const std::string& name, bool builtin) {
	if (APP && APP->scene && APP->scene->document && APP->scene->document->debugActive())
		debugStop();
	std::string source, err;
	Document* doc = APP->scene ? APP->scene->document : NULL;
	bool ok = false;
	if (doc) {
		for (ScriptAttachment& s : doc->attachedScripts()) {
			if (s.name == name) {
				source = s.source;
				ok = true;
				builtin = s.builtin;
				break;
			}
		}
	}
	if (!ok)
		ok = scriptrepo::read(name, &source, builtin, &err);
	if (!ok) {
		LogLine l; l.text = err; l.color = theme::palette().danger; internal->log.push_back(l);
		return;
	}
	std::string normalized = scriptrepo::normalizeName(name);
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
			source = s.source;
			ok = true;
			builtin = s.builtin;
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
	internal->status = string::f(tr("Script.panelEditing").c_str(), name.c_str());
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
			internal->editor->text = source;
			int len = (int) source.size();
			internal->editor->cursor = std::max(0, std::min(internal->editor->cursor, len));
			internal->editor->selection = std::max(0, std::min(internal->editor->selection, len));
			internal->editor->history.clear();
			internal->editor->lineCache.update(source);
			internal->editor->refreshSearch();
			internal->editor->hideCompletion();
			internal->editor->bracketCacheDirty = true;
			internal->editor->signatureDirty = true;
			internal->editor->cursorVisiblePending = false;
		}
		internal->editorDirty = false;
		internal->editorBaseline = source;
	};
	auto persist = [&]() {
		snapshotActiveBuffer();
		syncDraft();
	};

	// Panel/presentation source scripts: live-synchronize with document/MCP edits.
	if (internal->panelEditKind == 1 || internal->panelEditKind == 2) {
		std::string source, name;
		bool exists = false;
		if (internal->panelEditKind == 1) {
			subpatch::Info* info = doc->presentationInfo();
			if (info) {
				exists = true;
				source = info->panelSource;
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
				source = it->second.panelSource;
				name = it->second.panelName.empty() ? "panel.as" : it->second.panelName;
			}
			else {
				name = internal->panelEditName.empty() ? "panel.as" : internal->panelEditName;
			}
		}
		if (!exists || source.empty()) {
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
		if (source != internal->editorBaseline && !internal->editorDirty) {
			applySource(source);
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
	bool checkFiles = allowBind || internal->lastSourceCheck < 0.0 || now - internal->lastSourceCheck >= 0.2;
	if (checkFiles)
		internal->lastSourceCheck = now;
	// Script library/attached script currently open: refresh when changed on disk/patch.
	if (internal->editorName != "untitled.as") {
		if (checkFiles && !internal->editorDirty) {
			std::string source;
			bool found = false;
			for (ScriptAttachment& s : doc->attachedScripts()) {
				if (s.name == internal->editorName) {
					source = s.source;
					found = true;
					break;
				}
			}
			if (!found) {
				bool builtin = !scriptrepo::exists(internal->editorName, false) && scriptrepo::exists(internal->editorName, true);
				std::string err;
				found = scriptrepo::read(internal->editorName, &source, builtin, &err);
			}
			if (found && source != internal->editorBaseline) {
				applySource(source);
				internal->status.clear();
				internal->statusError = false;
				persist();
			}
		}
		return;
	}
	if (internal->autoBindSuppressed || internal->editorDirty || !internal->editor->getText().empty())
		return;
	// Untouched untitled editor: bind to the loaded presentation script, else the
	// first script attached to the patch.
	(void) allowBind;
	subpatch::Info* pres = doc->presentationInfo();
	if (pres && !pres->panelSource.empty()) {
		std::string name = pres->panelName.empty() ? "presentation.as" : pres->panelName;
		applySource(pres->panelSource);
		internal->panelEditKind = 1;
		internal->panelEditSubpatchId = 0;
		internal->panelEditName = name;
		internal->editorName = name;
		internal->nameField->setText(name);
		internal->status = string::f(tr("Script.panelEditing").c_str(), name.c_str());
		internal->statusError = false;
		persist();
		return;
	}
	for (ScriptAttachment& s : doc->attachedScripts()) {
		if (s.source.empty())
			continue;
		std::string name = scriptrepo::normalizeName(s.name);
		if (name.empty())
			continue;
		applySource(s.source);
		internal->panelEditKind = 0;
		internal->panelEditSubpatchId = 0;
		internal->panelEditName.clear();
		internal->editorName = name;
		internal->nameField->setText(name);
		internal->status.clear();
		internal->statusError = false;
		persist();
		return;
	}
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
	}
	else {
		clearErrorDiagnostics(internal);
		internal->status = string::f(tr("Script.executedIn").c_str(), (long long) ms);
		internal->statusError = false;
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
	if (!scriptrepo::write(normalized, internal->editor->getText(), &err)) {
		internal->status = err;
		internal->statusError = true;
		LogLine l; l.text = err; l.color = theme::palette().danger; internal->log.push_back(l);
		return;
	}
	// Keep a patch-attached copy in sync with the saved user script.
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (doc) {
		if (ScriptAttachment* attachment = doc->findAttachedScript(normalized)) {
			attachment->source = internal->editor->getText();
			attachment->builtin = false;
		}
	}
	internal->editorName = normalized;
	internal->editorDirty = false;
	internal->editorBaseline = internal->editor->getText();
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
		else if (internal->tab == 3)
			APP->event->setSelectedWidget(internal->apiSearch);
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
		std::vector<editor::SymbolInfo> symbols = editor::collectSymbols(internal->editor->getText());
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
		saveEditorFontSize(internal->editor->fontSize);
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

	// Script library entries.
	refreshLibrary();
	for (const LibItem& it : internal->lib) {
		if (!contains(it.name))
			continue;
		std::string detail = it.attached ? tr("Script.lib.patchScripts") : (it.builtin ? tr("Script.example") : tr("Script.user"));
		addRow(it.name, detail, [this, it]() { openScript(it.name, it.builtin); });
		if (internal->paletteRows.size() >= 80)
			break;
	}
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
	json_t* manifest = doc->apiManifest();
	std::string result;
	if (manifest && json_is_array(manifest)) {
		size_t n = json_array_size(manifest);
		std::string signatures;
		for (size_t i = 0; i < n; i++) {
			json_t* e = json_array_get(manifest, i);
			std::string name = getString(e, "name", "");
			if (name != word)
				continue;
			std::string sig = getString(e, "signature", "");
			std::string desc = getString(e, "description", "");
			if (signatures.find(sig) == std::string::npos) {
				if (!signatures.empty())
					signatures += "\n";
				signatures += sig.empty() ? word : sig;
			}
			if (!desc.empty() && result.find(desc) == std::string::npos) {
				if (!result.empty())
					result += "\n";
				result += desc;
			}
			if (signatures.size() > 400)
				break;
		}
		if (!signatures.empty())
			result = signatures + (result.empty() ? "" : "\n" + result);
	}
	if (manifest)
		json_decref(manifest);
	return result;
}


std::string ScriptPanel::signatureHelpFor(const std::string& name, int argIndex) {
	if (name.empty())
		return "";
	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return "";
	json_t* manifest = doc->apiManifest();
	std::string result;
	if (manifest && json_is_array(manifest)) {
		size_t n = json_array_size(manifest);
		for (size_t i = 0; i < n && result.size() < 360; i++) {
			json_t* e = json_array_get(manifest, i);
			std::string entryName = getString(e, "name", "");
			if (entryName != name)
				continue;
			std::string kind = getString(e, "kind", "");
			if (kind != "function" && kind != "method" && kind != "type")
				continue;
			std::string sig = getString(e, "signature", "");
			if (sig.empty() || result.find(sig) != std::string::npos)
				continue;
			if (!result.empty())
				result += "\n";
			result += sig;
		}
	}
	if (manifest)
		json_decref(manifest);
	if (!result.empty())
		result += "\narg " + std::to_string(argIndex + 1);
	return result;
}


std::vector<editor::CompletionItem> ScriptPanel::completionItemsFor(const editor::CompletionContext& ctx) {
	std::vector<editor::CompletionItem> items;
	using editor::CompletionItem;
	using editor::CompletionKind;
	for (const std::string& kw : editor::LineCache::keywords()) {
		if (editor::LineCache::types().count(kw))
			continue;
		items.push_back(editor::makeCompletionItem(kw, "keyword", "", CompletionKind::Keyword));
	}
	for (const std::string& ty : editor::LineCache::types())
		items.push_back(editor::makeCompletionItem(ty, "type", "", CompletionKind::Type));
	static const char* builtinGlobals[] = {
		"rack", "scripts", "state", "panel", "canvas", "print", "println", "warn", "error", "help", "assert"
	};
	for (const char* b : builtinGlobals)
		items.push_back(editor::makeCompletionItem(b, "global", "", CompletionKind::Variable));
	static const char* snippetLabels[] = {"snippet: for loop", "snippet: if block", "snippet: while loop", "snippet: function", "snippet: onTick", "snippet: buildPanel"};
	static const char* snippetBodies[] = {
		"for (int i = 0; i < count; i++) {\n  $0\n}",
		"if () {\n  $0\n}",
		"while () {\n  $0\n}",
		"void name() {\n  $0\n}",
		"void onTick(double dt) {\n  $0\n}",
		"bool buildPanel(Panel@ p) {\n  $0\n  return true;\n}",
	};
	for (int i = 0; i < 6; i++)
		items.push_back(editor::makeCompletionItem(snippetLabels[i], "snippet", "", CompletionKind::Snippet, snippetBodies[i]));

	std::string text = internal->editor->getText();
	for (const editor::SymbolInfo& sym : editor::collectSymbols(text)) {
		CompletionKind kind = sym.kind == "function" ? CompletionKind::Function :
		                      sym.kind == "type" ? CompletionKind::Type : CompletionKind::Variable;
		items.push_back(editor::makeCompletionItem(sym.name, sym.kind, "", kind));
	}

	Document* doc = APP->scene ? APP->scene->document : NULL;
	if (!doc)
		return items;
	json_t* manifest = doc->apiManifest();
	if (!manifest || !json_is_array(manifest)) {
		if (manifest)
			json_decref(manifest);
		return items;
	}

	std::string targetCategory;
	if (ctx.afterDot) {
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
			targetCategory = editor::inferVariableType(text, qual);
			if (targetCategory.empty() && editor::LineCache::types().count(qual))
				targetCategory = qual;
		}
		size_t n = json_array_size(manifest);
		for (size_t i = 0; i < n; i++) {
			json_t* e = json_array_get(manifest, i);
			std::string category = getString(e, "category", "");
			std::string kind = getString(e, "kind", "");
			if (category != targetCategory)
				continue;
			if (kind != "method" && kind != "property" && kind != "function")
				continue;
			CompletionKind ck = kind == "property" ? CompletionKind::Property : CompletionKind::Method;
			items.push_back(editor::makeCompletionItem(getString(e, "name", ""), getString(e, "signature", ""),
				getString(e, "description", ""), ck));
		}
	}
	else {
		size_t n = json_array_size(manifest);
		for (size_t i = 0; i < n; i++) {
			json_t* e = json_array_get(manifest, i);
			std::string category = getString(e, "category", "");
			std::string kind = getString(e, "kind", "");
			if (kind == "type") {
				items.push_back(editor::makeCompletionItem(getString(e, "name", ""), "type", "",
					CompletionKind::Type));
			}
			else if (category == "Global") {
				CompletionKind ck = kind == "property" ? CompletionKind::Property : CompletionKind::Function;
				items.push_back(editor::makeCompletionItem(getString(e, "name", ""), getString(e, "signature", ""),
					getString(e, "description", ""), ck));
			}
		}
	}
	json_decref(manifest);
	return items;
}


void ScriptPanel::showTab(int tab) {
	internal->tab = math::clamp(tab, 0, 3);
	if (internal->tab == 1)
		syncEditorFromDocument(true);
	if (internal->tab == 2) {
		refreshLibrary();
	}
	else if (internal->tab == 3) {
		if (!internal->apiLoaded)
			refreshApi();
	}
	if (internal->tab == 0) {
		if (APP && APP->event)
			APP->event->setSelectedWidget(internal->consoleInput);
	}
	else if (internal->tab == 1) {
		if (APP && APP->event)
			APP->event->setSelectedWidget(internal->editor);
	}
	else if (internal->tab == 2) {
		if (APP && APP->event)
			APP->event->setSelectedWidget(this);
	}
	else if (internal->tab == 3) {
		if (APP && APP->event)
			APP->event->setSelectedWidget(internal->apiSearch);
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
	if (!internal->consoleMetricsValid || internal->wrappedLog.empty())
		return false;
	if (pos.x < internal->consoleOutX || pos.x > internal->consoleOutX + internal->consoleOutW)
		return false;
	if (pos.y < internal->consoleOutY || pos.y > internal->consoleOutY + internal->consoleOutH)
		return false;
	float relY = pos.y - (internal->consoleOutY + 6.f);
	int row = (int) std::floor(relY / std::max(1.f, internal->consoleLineH));
	int visible = std::max(1, internal->consolePageLines);
	if (row < 0 || row >= visible)
		return false;
	int idx = internal->consoleFirstLine + row;
	int total = (int) internal->wrappedLog.size();
	if (idx < 0)
		idx = 0;
	if (idx >= total)
		idx = total - 1;
	if (idx < 0)
		return false;
	float relX = pos.x - (internal->consoleOutX + 8.f);
	int colIdx = (int) std::lround(relX / std::max(1.f, internal->consoleCharW));
	if (colIdx < 0)
		colIdx = 0;
	int byte = utf8ByteOfColumn(internal->wrappedLog[idx], colIdx);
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
		int n = (int) internal->wrappedLog.size();
		if (n == 0 || aL < 0 || bL < 0 || aL >= n || bL >= n)
			return fallbackToAll ? copyConsoleOutput(true, true) : false;
		auto clampCol = [&](int l, int c) {
			int len = (int) internal->wrappedLog[l].size();
			int clamped = math::clamp(c, 0, len);
			while (clamped > 0 && clamped < len && ((unsigned char) internal->wrappedLog[l][clamped] & 0xC0) == 0x80)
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
			std::string line = internal->wrappedLog[l];
			int start = (l == aL) ? aC : 0;
			int end = (l == bL) ? bC : (int) line.size();
			if (end > start)
				out += line.substr(start, end - start);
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


void ScriptPanel::insertApiSelection() {
	if (internal->apiSel < 0 || internal->apiSel >= (int) internal->api.size())
		return;
	const ApiItem& it = internal->api[internal->apiSel];
	showTab(1);
	internal->editor->insertText(it.name);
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
				LibItem& it = internal->lib[internal->libSel];
				openScript(it.name, it.builtin);
				return true;
			}
		}
		return false;
	}

	if (internal->tab == 3) {
		auto moveBy = [&](int delta) {
			int n = (int) internal->api.size();
			if (n <= 0)
				return;
			int sel = internal->apiSel;
			if (sel < 0 || sel >= n)
				sel = delta >= 0 ? 0 : n - 1;
			else
				sel = math::clamp(sel + delta, 0, n - 1);
			internal->apiSel = sel;
			internal->ensureApiVisible = true;
		};
		if (e.isKeyCommand(GLFW_KEY_UP)) {
			moveBy(-1);
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_DOWN)) {
			moveBy(1);
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_PAGE_UP)) {
			moveBy(-std::max(1, internal->apiVisibleRows - 1));
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_PAGE_DOWN)) {
			moveBy(std::max(1, internal->apiVisibleRows - 1));
			return true;
		}
		if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER)) {
			if (internal->apiSel >= 0 && internal->apiSel < (int) internal->api.size()) {
				insertApiSelection();
				return true;
			}
		}
		if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			if (internal->apiSearch && !internal->apiSearch->text.empty()) {
				internal->apiSearch->setText("");
				refreshApi();
				internal->apiScroll = 0;
				internal->apiSel = -1;
				return true;
			}
		}
	}
	return false;
}


void ScriptPanel::onSelectKey(const SelectKeyEvent& e) {
	if (internal->tab == 0 && (e.action == GLFW_PRESS || e.action == GLFW_REPEAT)) {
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
			int total = (int) internal->wrappedLog.size();
			if (total > 0) {
				internal->consoleSelAnchorLine = 0;
				internal->consoleSelAnchorCol = 0;
				internal->consoleSelFocusLine = total - 1;
				internal->consoleSelFocusCol = (int) internal->wrappedLog[total - 1].size();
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
	syncEditorFromDocument(false);
	if (isVisible()) {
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
		if ((sinceEdit >= 0.6 && sinceDraft >= 0.6) || sinceDraft >= 5.0)
			saveDraft();
	}
	// Layout child widgets according to tab and the measured width of localized labels
	const float headerH = kScriptTopH;
	float x = 8.f;
	float w = std::max(100.f, box.size.x - 16.f);
	NVGcontext* layoutVg = (APP && APP->window) ? APP->window->vg : NULL;
	bool paletteMode = internal->paletteVisible;
	internal->consoleInput->visible = !paletteMode && (internal->tab == 0);
	internal->editor->visible = !paletteMode && (internal->tab == 1);
	internal->nameField->visible = !paletteMode && (internal->tab == 1 && internal->panelEditKind == 0);
	internal->apiSearch->visible = !paletteMode && (internal->tab == 3);
	internal->findField->visible = !paletteMode && (internal->tab == 1 && internal->findVisible);
	internal->replaceField->visible = !paletteMode && (internal->tab == 1 && internal->replaceVisible);
	internal->paletteField->visible = paletteMode;
	if (paletteMode) {
		math::Rect pr = paletteFieldRect(box.size.x, headerH);
		internal->paletteField->box.pos = math::Vec(pr.pos.x, pr.pos.y);
		internal->paletteField->box.size = math::Vec(pr.size.x, pr.size.y);
	}
	else if (internal->tab == 0) {
		float inputH = 30.f;
		internal->consoleInput->box.pos = math::Vec(x + 16.f, box.size.y - inputH - 8.f);
		internal->consoleInput->box.size = math::Vec(w - 16.f, inputH);
	}
	else if (internal->tab == 1) {
		EditorToolbarLayout layout = layoutEditorToolbar(layoutVg, box.size.x, headerH + 7.f, 24.f);
		internal->nameField->box.pos = math::Vec(layout.name.pos.x, layout.name.pos.y);
		internal->nameField->box.size = math::Vec(layout.name.size.x, layout.name.size.y);
		bool showTabs = internal->buffers.size() > 1;
		float afterToolbar = showTabs ? layout.bottom + 5.f + 22.f + 5.f : layout.bottom;
		float findTop = afterToolbar + 6.f;
		FindBarLayout fl = layoutFindBar(box.size.x, findTop, internal->replaceVisible);
		internal->findField->box.pos = math::Vec(fl.find.pos.x, fl.find.pos.y);
		internal->findField->box.size = math::Vec(fl.find.size.x, fl.find.size.y);
		internal->replaceField->box.pos = math::Vec(fl.replace.pos.x, fl.replace.pos.y);
		internal->replaceField->box.size = math::Vec(fl.replace.size.x, fl.replace.size.y);
		float editorY = internal->findVisible ? fl.bottom + 6.f : afterToolbar + 7.f;
		float diagListH = 0.f;
		if (!internal->diagnostics.empty() && internal->problemsExpanded && internal->diagnostics.size() > 1)
			diagListH = std::min<int>((int) internal->diagnostics.size(), 4) * 16.f;
		float diagH = internal->diagnostics.empty() ? 0.f : 20.f + diagListH;
		float debugH = internal->debugActive ? 22.f + internal->debugInfoLines * 13.f : 0.f;
		internal->editor->box.pos = math::Vec(x, editorY);
		internal->editor->box.size = math::Vec(w, std::max(40.f, box.size.y - editorY - 24.f - diagH - debugH));
	}
	else if (internal->tab == 3) {
		math::Rect search = apiSearchRect(box.size.x, headerH);
		internal->apiSearch->box.pos = math::Vec(search.pos.x, search.pos.y);
		internal->apiSearch->box.size = math::Vec(search.size.x, search.size.y);
	}
	Widget::step();
}


void ScriptPanel::draw(const DrawArgs& args) {
	NVGcontext* vg = args.vg;
	const ScriptPalette p = scriptPalette();
	const float layoutTop = kScriptSplitterH;
	const float headerH = kScriptTopH;
	math::Vec mouse = APP->scene ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);

	// Background
	drawRoundRect(vg, 0.f, 0.f, box.size.x, box.size.y, 0.f, p.panel);
	// Top splitter: same size, colors, borders and handle as Scene::ViewSplitter.
	{
		const BNDtheme* theme = bndGetTheme();
		NVGcolor splitBg = theme->menuTheme.innerColor;
		NVGcolor splitFg = theme->menuItemTheme.textColor;
		bool active = resizing || (mouse.y >= 0.f && mouse.y < layoutTop);
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, box.size.x, layoutTop);
		nvgFillColor(vg, splitBg);
		nvgFill(vg);
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.f, 0.5f);
		nvgLineTo(vg, box.size.x, 0.5f);
		nvgMoveTo(vg, 0.f, layoutTop - 0.5f);
		nvgLineTo(vg, box.size.x, layoutTop - 0.5f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, alpha(splitFg, 0.10f));
		nvgStroke(vg);
		NVGcolor handleColor = active ? p.accent : alpha(splitFg, 0.28f);
		nvgBeginPath(vg);
		nvgRoundedRect(vg, box.size.x * 0.5f - 28.f, layoutTop * 0.5f - 2.f, 56.f, 4.f, 2.f);
		nvgFillColor(vg, handleColor);
		nvgFill(vg);
	}
	// Header (below the splitter)
	drawRoundRect(vg, 0.f, layoutTop, box.size.x, kScriptHeaderH, 0.f, p.header);
	drawLine(vg, 0.f, headerH - 0.5f, box.size.x, headerH - 0.5f, p.separator);

	internal->hits.clear();
	internal->consoleMetricsValid = false;

	auto addHit = [&](math::Rect r, std::function<void()> fn, std::function<void()> doubleFn = std::function<void()>()) {
		Hit h; h.rect = r; h.action = fn; h.doubleAction = doubleFn; h.enabled = true;
		internal->hits.push_back(h);
	};
	auto drawButton = [&](math::Rect r, const std::string& label, bool active, bool enabled, std::function<void()> fn, const std::string& icon = "") {
		bool hover = enabled && r.contains(mouse);
		NVGcolor fill = active ? alpha(p.accent, 0.16f) : (hover ? p.controlHover : alpha(p.control, 0.6f));
		NVGcolor border = active ? alpha(p.accent, 0.65f) : alpha(p.border, 0.9f);
		drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 3.f, fill, border, 1.f);
		NVGcolor tc = !enabled ? alpha(p.muted, 0.4f) : (active ? p.accent : p.text);
		float labelMaxW = std::max(8.f, r.size.x - (icon.empty() ? 10.f : 32.f));
		std::string trimmedLabel = ellipsizeText(vg, label, 10.5f, labelMaxW, 1);
		if (!icon.empty()) {
			float iconSize = 13.f;
			ui::drawIcon(vg, icon, math::Vec(r.pos.x + 7.f, r.pos.y + (r.size.y - iconSize) * 0.5f), iconSize, tc);
			drawText(vg, trimmedLabel, r.pos.x + 24.f, r.pos.y + r.size.y * 0.5f + 0.5f, 10.5f, tc, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		}
		else {
			drawText(vg, trimmedLabel, r.pos.x + r.size.x * 0.5f, r.pos.y + r.size.y * 0.5f + 0.5f, 10.5f, tc, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, 1);
		}
		if (enabled)
			addHit(r, fn);
	};

	// Tabs: icons + localized labels, measured and shrunk only when the header width is tight.
	std::string tabLabels[4] = {tr("Script.tab.console"), tr("Script.tab.editor"), tr("Script.tab.library"), tr("Script.tab.api")};
	const char* tabIcons[4] = {"terminal", "pen-line", "library", "book-open"};
	float tabWidths[4];
	float tabTotal = 0.f;
	for (int i = 0; i < 4; i++) {
		tabWidths[i] = std::max(76.f, measureText(vg, tabLabels[i], 11.5f, 1) + 40.f);
		tabTotal += tabWidths[i];
	}
	std::string shortcut = "⌘/Ctrl+Shift+J";
	float shortcutW = measureText(vg, shortcut, 9.f, 0);
	float tabsRightLimit = std::max(8.f + 160.f, box.size.x - 44.f - shortcutW - 8.f);
	float tabsAvail = std::max(160.f, tabsRightLimit - 8.f);
	if (tabTotal > tabsAvail) {
		float scale = tabsAvail / tabTotal;
		for (int i = 0; i < 4; i++)
			tabWidths[i] = std::max(40.f, tabWidths[i] * scale);
	}
	float tabX = 8.f;
	for (int i = 0; i < 4; i++) {
		float tw = tabWidths[i];
		math::Rect r(tabX, layoutTop, tw, kScriptHeaderH);
		bool active = internal->tab == i;
		bool hover = r.contains(mouse);
		float tabMidY = layoutTop + kScriptHeaderH * 0.5f;
		if (active) {
			drawRoundRect(vg, r.pos.x + 4.f, layoutTop + 6.f, r.size.x - 8.f, kScriptHeaderH - 6.f, 3.f, alpha(p.accent, 0.12f));
			drawLine(vg, r.pos.x + 8.f, headerH - 1.5f, r.pos.x + r.size.x - 8.f, headerH - 1.5f, p.accent, 2.f);
		}
		else if (hover) {
			drawRoundRect(vg, r.pos.x + 4.f, layoutTop + 6.f, r.size.x - 8.f, kScriptHeaderH - 6.f, 3.f, alpha(p.control, 0.5f));
		}
		NVGcolor tabColor = active ? p.accent : p.text;
		bool showIcon = r.size.x >= 66.f;
		if (showIcon)
			ui::drawIcon(vg, tabIcons[i], math::Vec(r.pos.x + 11.f, tabMidY - 6.f), 12.f, tabColor);
		float labelMaxW = std::max(12.f, r.size.x - (showIcon ? 34.f : 12.f));
		std::string tabLabel = ellipsizeText(vg, tabLabels[i], 11.5f, labelMaxW, 1);
		if (showIcon)
			drawText(vg, tabLabel, r.pos.x + 27.f, tabMidY + 0.5f, 11.5f, tabColor, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, active ? 2 : 1);
		else
			drawText(vg, tabLabel, r.pos.x + r.size.x * 0.5f, tabMidY + 0.5f, 11.5f, tabColor, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, active ? 2 : 1);
		addHit(r, [this, i]() { showTab(i); });
		tabX += tw;
	}
	// Right side: status/close
	math::Rect closeR(box.size.x - 34.f, layoutTop + 4.f, 26.f, 22.f);
	drawButton(closeR, "", false, true, [this]() { toggle(); }, "x");
	// shortcut hint
	drawText(vg, shortcut, box.size.x - 44.f, layoutTop + kScriptHeaderH * 0.5f + 0.5f, 9.f, alpha(p.muted, 0.65f), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);

	if (internal->paletteVisible) {
		math::Rect fr = paletteFieldRect(box.size.x, headerH);
		drawRoundRect(vg, 0.f, headerH, box.size.x, box.size.y - headerH, 0.f, alpha(p.bg, 0.985f));
		float listX = fr.pos.x;
		float listY = fr.pos.y + fr.size.y + 6.f;
		float listW = fr.size.x;
		float rowH = 20.f;
		int n = (int) internal->paletteRows.size();
		int maxRows = 10;
		if (n == 0) {
			drawRoundRect(vg, listX, listY, listW, 28.f, 3.f, p.lcd, p.border);
			drawText(vg, ellipsizeText(vg, tr("Script.paletteEmpty"), 9.5f, listW - 16.f, 0, true),
				listX + 8.f, listY + 14.f, 9.5f, p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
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
			float listH = visibleRows * rowH + 6.f;
			drawRoundRect(vg, listX, listY, listW, listH, 3.f, p.lcd, p.border);
			for (int r = 0; r < visibleRows; r++) {
				int idx = first + r;
				if (idx >= n)
					break;
				const PaletteRow& row = internal->paletteRows[idx];
				math::Rect rr(listX + 2.f, listY + 3.f + r * rowH, listW - 4.f, rowH);
				if (idx == internal->paletteIndex)
					drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 2.f, alpha(p.accent, 0.18f), alpha(p.accent, 0.45f));
				else if (rr.contains(mouse))
					drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 2.f, alpha(p.control, 0.45f));
				std::string detail = row.detail;
				float detailW = detail.empty() ? 0.f : measureText(vg, detail, 8.5f, 0, true);
				float labelMaxW = std::max(20.f, rr.size.x - 16.f - detailW - (detail.empty() ? 0.f : 10.f));
				drawText(vg, ellipsizeText(vg, row.label, 10.f, labelMaxW, 0, true), rr.pos.x + 8.f,
					rr.pos.y + rowH * 0.5f + 0.5f, 10.f, p.text, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
				if (!detail.empty())
					drawText(vg, ellipsizeText(vg, detail, 8.5f, std::max(20.f, rr.size.x * 0.5f), 0, true),
						rr.pos.x + rr.size.x - 8.f, rr.pos.y + rowH * 0.5f + 0.5f, 8.5f, p.muted,
						NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, 0, true);
				addHit(rr, [this, idx]() { executePaletteRow(idx); });
			}
		}
		drawText(vg, tr("Script.paletteHint"), listX, box.size.y - 14.f, 8.5f, alpha(p.muted, 0.75f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		Widget::draw(args);
		return;
	}

	if (internal->tab == 0) {
		// Console
		const float inputH = 30.f;
		float outX = 8.f;
		float outY = headerH + 6.f;
		float outW = box.size.x - 16.f;
		float inputY = box.size.y - inputH - 8.f;
		const float footerH = 14.f;
		float outH = std::max(20.f, inputY - footerH - 4.f - outY);
		drawRoundRect(vg, outX, outY, outW, outH, 3.f, p.lcd, nvgRGBAf(1.f, 1.f, 1.f, 0.07f));
		ensureFonts(vg);
		float fs = 11.5f;
		float lineH = 15.5f;
		float charW = measureText(vg, "M", fs, 0, true);
		if (charW < 1.f) charW = fs * 0.55f;
		int maxCols = std::max(10, (int) std::floor((outW - 16.f) / charW));
		// Wrap all log entries, remembering which source entry each visual row belongs to.
		std::vector<LogLine> wrapped;
		std::vector<int> wrappedSource;
		wrapped.reserve(internal->log.size() * 2);
		wrappedSource.reserve(internal->log.size() * 2);
		for (int entryIdx = 0; entryIdx < (int) internal->log.size(); entryIdx++) {
			const LogLine& entry = internal->log[entryIdx];
			// split on newlines first
			size_t start = 0;
			while (start <= entry.text.size()) {
				size_t nl = entry.text.find('\n', start);
				std::string raw = (nl == std::string::npos) ? entry.text.substr(start) : entry.text.substr(start, nl - start);
				if (raw.empty()) {
					wrapped.push_back(LogLine{"", entry.color});
					wrappedSource.push_back(entryIdx);
				}
				else {
					// Wrap by Unicode codepoints (columns), never splitting a UTF-8 sequence.
					size_t pos = 0;
					while (pos < raw.size()) {
						size_t end = pos;
						int cols = 0;
						while (end < raw.size() && cols < maxCols) {
							unsigned char ch = (unsigned char) raw[end];
							size_t step = (size_t) utf8SeqLen(ch);
							if (step > raw.size() - end)
								step = raw.size() - end;
							end += std::max<size_t>(1, step);
							cols++;
						}
						if (end <= pos)
							end = pos + 1;
						wrapped.push_back(LogLine{raw.substr(pos, end - pos), entry.color});
						wrappedSource.push_back(entryIdx);
						pos = end;
					}
				}
				if (nl == std::string::npos)
					break;
				start = nl + 1;
			}
		}
		int visible = std::max(1, (int) std::floor((outH - 10.f) / lineH));
		internal->consolePageLines = visible;
		int total = (int) wrapped.size();
		internal->wrappedLog.resize(total);
		internal->wrappedLogSource.resize(total);
		for (int i = 0; i < total; i++) {
			internal->wrappedLog[i] = wrapped[i].text;
			internal->wrappedLogSource[i] = wrappedSource[i];
		}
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
			int len = (int) wrapped[line].text.size();
			int clamped = math::clamp(col, 0, len);
			while (clamped > 0 && clamped < len && ((unsigned char) wrapped[line].text[clamped] & 0xC0) == 0x80)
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
				int sc = (idx == selALine) ? selACol : 0;
				int ec = (idx == selBLine) ? selBCol : (int) wrapped[idx].text.size();
				if (ec <= sc)
					continue;
				int colSc = utf8ColumnOfByte(wrapped[idx].text, sc);
				int colEc = utf8ColumnOfByte(wrapped[idx].text, ec);
				float sx = outX + 8.f + colSc * charW;
				float sw = (colEc - colSc) * charW;
				float sy = outY + 6.f + i * lineH + 1.f;
				nvgBeginPath(vg);
				nvgRect(vg, sx, sy, sw, lineH - 1.f);
				nvgFillColor(vg, nvgRGBAf(0.35f, 0.55f, 0.95f, 0.28f));
				nvgFill(vg);
			}
		}
		for (int i = 0; i < visible; i++) {
			int idx = first + i;
			if (idx >= total)
				break;
			float y = outY + 6.f + i * lineH + lineH * 0.5f;
			drawText(vg, wrapped[idx].text, outX + 8.f, y, fs, wrapped[idx].color, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
		}
		nvgRestore(vg);
		// scrollbar
		if (maxScroll > 0) {
			float trackH = outH - 12.f;
			float barH = std::max(18.f, trackH * visible / total);
			float t = maxScroll > 0 ? (float) (maxScroll - internal->logScroll) / maxScroll : 0.f;
			float barY = outY + 6.f + (trackH - barH) * t;
			drawRoundRect(vg, outX + outW - 6.f, barY, 3.f, barH, 1.5f, alpha(p.muted, 0.35f));
		}
		// Prompt
		drawText(vg, ">", 12.f, inputY + inputH * 0.5f, 13.f, p.accent, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 2, true);
		// Footer actions and hint
		float footerY = inputY - footerH * 0.5f - 1.f;
		std::string copyLabel = tr("Script.copy");
		std::string clearLabel = tr("Script.clear");
		float copyW = measureText(vg, copyLabel, 8.5f, 1);
		float clearW = measureText(vg, clearLabel, 8.5f, 1);
		float fx = outX + 2.f;
		drawText(vg, copyLabel, fx, footerY, 8.5f, alpha(p.accent, 0.9f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		addHit(math::Rect(fx - 4.f, footerY - 6.f, copyW + 8.f, 12.f), [this]() { copyConsoleOutput(false, true); });
		fx += copyW + 12.f;
		drawText(vg, clearLabel, fx, footerY, 8.5f, alpha(p.muted, 0.85f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		addHit(math::Rect(fx - 4.f, footerY - 6.f, clearW + 8.f, 12.f), [this]() {
			internal->log.clear();
			internal->logScroll = 0;
			internal->consoleSelAnchorLine = -1;
			internal->consoleSelFocusLine = -1;
		});
		float hintLeft = fx + clearW + 12.f;
		float hintMaxW = std::max(30.f, box.size.x - 12.f - hintLeft);
		std::string hint = tr("Script.consoleHint");
		drawText(vg, ellipsizeText(vg, hint, 7.5f, hintMaxW), box.size.x - 12.f, footerY, 7.5f, alpha(p.muted, 0.65f), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		Widget::draw(args);
		return;
	}

	if (internal->tab == 1) {
		// Editor toolbar: flow layout adapts to localized label widths.
		const float toolbarY = headerH + 7.f;
		const float bh = 24.f;
		EditorToolbarLayout layout = layoutEditorToolbar(vg, box.size.x, toolbarY, bh);
		static const ToolbarButtonSpec specs[] = {
			{"Script.run", "play"},
			{"Script.save", "save"},
			{"Script.reload", "refresh-cw"},
			{"Script.new", "file-plus"},
			{"Script.copy", "copy"},
			{"Script.paste", "clipboard-paste"},
			{"Script.check", "check"},
		};
		std::function<void()> actions[] = {
			[this]() {
				if (internal->panelEditKind != 0)
					applyPanelScript();
				else
					runEditor();
			},
			[this]() { saveEditor(); },
			[this]() { reloadActiveEditor(); },
			[this]() { createNewEditor(); },
			[this]() {
				if (internal->editor->cursor != internal->editor->selection)
					internal->editor->copyClipboard();
				else if (APP && APP->window)
					APP->window->setClipboardString(internal->editor->getText());
				if (APP && APP->event)
					APP->event->setSelectedWidget(internal->editor);
			},
			[this]() {
				internal->editor->pasteClipboard();
				if (APP && APP->event)
					APP->event->setSelectedWidget(internal->editor);
			},
			[this]() { checkEditor(); },
		};
		float firstRowRight = kToolbarMargin;
		for (size_t i = 0; i < layout.buttons.size() && i < 7; i++) {
			const math::Rect& r = layout.buttons[i];
			drawButton(r, tr(specs[i].key), false, true, actions[i], specs[i].icon);
			if (std::fabs(r.pos.y - toolbarY) < 0.5f)
				firstRowRight = std::max(firstRowRight, r.pos.x + r.size.x);
		}
		if (internal->editorDirty)
			drawText(vg, "●", firstRowRight + 6.f, toolbarY + bh * 0.5f, 10.f, p.warning, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		if (internal->panelEditKind != 0 && layout.name.size.x > 20.f) {
			drawRoundRect(vg, layout.name.pos.x, layout.name.pos.y, layout.name.size.x, layout.name.size.y, 3.f,
				alpha(p.accent, 0.14f), alpha(p.accent, 0.45f), 1.f);
			std::string label = string::f(tr("Script.panelEditing").c_str(), internal->panelEditName.c_str());
			drawText(vg, ellipsizeText(vg, label, 9.5f, std::max(10.f, layout.name.size.x - 14.f), 1),
				layout.name.pos.x + 7.f, layout.name.pos.y + layout.name.size.y * 0.5f + 0.5f, 9.5f, p.accent,
				NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
		}
		bool showBufferTabs = internal->buffers.size() > 1;
		float afterToolbar = showBufferTabs ? layout.bottom + 5.f + 22.f + 5.f : layout.bottom;
		if (showBufferTabs) {
			BufferTabLayout tbl = layoutBufferTabs(box.size.x, layout.bottom + 5.f, (int) internal->buffers.size());
			for (int i = 0; i < (int) internal->buffers.size() && i < (int) tbl.tabs.size(); i++) {
				const EditorBuffer& b = internal->buffers[i];
				const math::Rect& r = tbl.tabs[i];
				bool active = (i == internal->activeBuffer);
				bool hover = r.contains(mouse);
				NVGcolor fill = active ? alpha(p.accent, 0.16f) : (hover ? alpha(p.control, 0.9f) : alpha(p.control, 0.45f));
				NVGcolor border = active ? alpha(p.accent, 0.55f) : alpha(p.border, 0.9f);
				drawRoundRect(vg, r.pos.x, r.pos.y, r.size.x, r.size.y, 3.f, fill, border);
				std::string title = b.panelEditKind != 0 ? b.panelEditName : b.editorName;
				if (title.empty())
					title = tr("Script.untitled");
				if (b.dirty)
					title = "● " + title;
				NVGcolor tc = active ? p.accent : p.text;
				float maxW = std::max(10.f, r.size.x - 26.f);
				drawText(vg, ellipsizeText(vg, title, 9.5f, maxW, 1), r.pos.x + 6.f, r.pos.y + r.size.y * 0.5f + 0.5f,
					9.5f, tc, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, active ? 1 : 0);
				math::Rect closeR = tbl.closes[i];
				NVGcolor xc = closeR.contains(mouse) ? p.text : alpha(p.muted, 0.8f);
				ui::drawIcon(vg, "x", math::Vec(closeR.pos.x + 2.f, closeR.pos.y + 2.f), 12.f, xc);
				addHit(math::Rect(r.pos.x, r.pos.y, r.size.x - 20.f, r.size.y), [this, i]() { switchBuffer(i); });
				addHit(closeR, [this, i]() { closeBuffer(i); });
			}
			drawButton(tbl.add, "", false, true, [this]() { createNewEditor(); }, "plus");
		}
		// Find / replace bar (fields are child widgets drawn by Widget::draw below).
		if (internal->findVisible) {
			FindBarLayout fl = layoutFindBar(box.size.x, afterToolbar + 6.f, internal->replaceVisible);
			drawButton(fl.toggleCase, "Aa", internal->findCaseSensitive, true, [this]() {
				internal->findCaseSensitive = !internal->findCaseSensitive;
				updateFindSearch();
			});
			drawButton(fl.toggleWord, "W", internal->findWholeWord, true, [this]() {
				internal->findWholeWord = !internal->findWholeWord;
				updateFindSearch();
			});
			drawButton(fl.toggleRegex, ".*", internal->findRegex, true, [this]() {
				internal->findRegex = !internal->findRegex;
				updateFindSearch();
			});
			drawButton(fl.prev, "", false, true, [this]() { internal->editor->findNext(false); }, "arrow-left");
			drawButton(fl.next, "", false, true, [this]() { internal->editor->findNext(true); }, "arrow-right");
			drawButton(fl.close, "", false, true, [this]() { closeFind(); }, "x");
			if (internal->replaceVisible) {
				drawButton(fl.replaceBtn, tr("Script.replace"), false, true, [this]() {
					internal->editor->replaceCurrent(internal->replaceField ? internal->replaceField->getText() : "");
				});
				drawButton(fl.replaceAllBtn, tr("Script.replaceAll"), false, true, [this]() {
					int count = internal->editor->replaceAll(internal->replaceField ? internal->replaceField->getText() : "");
					internal->status = string::f(tr("Script.replacedCount").c_str(), count);
				});
			}
		}
		// Diagnostics strip between the editor and the status bar. Clicking it jumps
		// to the current problem; the right side toggles the Problems list.
		float diagListH = 0.f;
		if (!internal->diagnostics.empty() && internal->problemsExpanded && internal->diagnostics.size() > 1)
			diagListH = std::min<int>((int) internal->diagnostics.size(), 4) * 16.f;
		float diagH = internal->diagnostics.empty() ? 0.f : 20.f + diagListH;
		float debugH = internal->debugActive ? 22.f + internal->debugInfoLines * 13.f : 0.f;
		if (!internal->diagnostics.empty()) {
			int diagCount = (int) internal->diagnostics.size();
			if (internal->diagnosticIndex < 0 || internal->diagnosticIndex >= diagCount)
				internal->diagnosticIndex = 0;
			const editor::Diagnostic& d = internal->diagnostics[internal->diagnosticIndex];
			bool warn = (d.severity == editor::DiagnosticSeverity::Warning);
			NVGcolor dc = warn ? p.warning : p.danger;
			float barY = box.size.y - 24.f - debugH - diagH;
			math::Rect bar(8.f, barY + 1.f, box.size.x - 16.f, 18.f);
			drawRoundRect(vg, bar.pos.x, bar.pos.y, bar.size.x, bar.size.y, 3.f, alpha(dc, 0.12f), alpha(dc, 0.35f));
			std::string problemsLabel = tr("Script.problems");
			float problemsW = measureText(vg, problemsLabel, 8.5f, 1);
			float toggleW = problemsW + 22.f;
			float textMaxW = std::max(20.f, bar.size.x - toggleW - 12.f);
			std::string label = diagnosticText(d);
			if (diagCount > 1)
				label = string::f("(%d/%d) ", internal->diagnosticIndex + 1, diagCount) + label;
			drawText(vg, ellipsizeText(vg, label, 9.5f, textMaxW, 1),
				bar.pos.x + 6.f, bar.pos.y + bar.size.y * 0.5f + 0.5f, 9.5f, dc,
				NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			math::Rect leftBar(bar.pos.x, bar.pos.y, std::max(10.f, bar.size.x - toggleW), bar.size.y);
			addHit(leftBar, [this]() { jumpToDiagnostic(internal->diagnosticIndex); });
			math::Rect toggle(bar.pos.x + bar.size.x - toggleW, bar.pos.y, toggleW, bar.size.y);
			if (toggle.contains(mouse))
				drawRoundRect(vg, toggle.pos.x, toggle.pos.y, toggle.size.x, toggle.size.y, 2.f, alpha(dc, 0.20f));
			drawText(vg, string::f("%s (%d)", problemsLabel.c_str(), diagCount), toggle.pos.x + toggle.size.x - 6.f,
				toggle.pos.y + toggle.size.y * 0.5f + 0.5f, 8.5f, dc, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, 1);
			addHit(toggle, [this]() { internal->problemsExpanded = !internal->problemsExpanded; });
			if (internal->problemsExpanded && diagCount > 1) {
				int shown = std::min(diagCount, 4);
				float listY = barY + 21.f;
				for (int i = 0; i < shown; i++) {
					const editor::Diagnostic& di = internal->diagnostics[i];
					math::Rect row(8.f, listY + i * 16.f, box.size.x - 16.f, 15.f);
					if (row.contains(mouse))
						drawRoundRect(vg, row.pos.x, row.pos.y, row.size.x, row.size.y, 2.f, alpha(p.control, 0.5f));
					NVGcolor rowColor = di.severity == editor::DiagnosticSeverity::Warning ? p.warning : p.danger;
					std::string rlabel = diagnosticText(di);
					drawText(vg, ellipsizeText(vg, rlabel, 8.5f, row.size.x - 10.f, 0, true),
						row.pos.x + 4.f, row.pos.y + row.size.y * 0.5f + 0.5f, 8.5f, rowColor,
						NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
					addHit(row, [this, i]() { jumpToDiagnostic(i); });
				}
			}
		}
		if (internal->debugActive) {
			float debugBarY = box.size.y - 24.f - 22.f;
			float debugInfoTop = debugBarY - internal->debugInfoLines * 13.f;
			if (!internal->debugInfo.empty()) {
				size_t start = 0;
				for (int li = 0; li < internal->debugInfoLines && start <= internal->debugInfo.size(); li++) {
					size_t nl = internal->debugInfo.find('\n', start);
					if (nl == std::string::npos)
						nl = internal->debugInfo.size();
					drawText(vg, ellipsizeText(vg, internal->debugInfo.substr(start, nl - start), 8.f, box.size.x - 24.f, 0, true),
						12.f, debugInfoTop + li * 13.f + 6.5f, 8.f, p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
					if (nl == internal->debugInfo.size())
						break;
					start = nl + 1;
				}
			}
			drawRoundRect(vg, 8.f, debugBarY + 1.f, box.size.x - 16.f, 22.f - 3.f, 3.f,
				alpha(p.warning, 0.10f), alpha(p.warning, 0.35f));
			drawText(vg, string::f(tr("Script.debugPaused").c_str(), internal->debugLine), 14.f,
				debugBarY + 11.5f, 9.f, p.warning, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
			static const char* debugKeys[] = {"Script.debugContinue", "Script.debugOver", "Script.debugInto", "Script.debugOut", "Script.debugStop"};
			std::function<void()> debugActions[] = {
				[this]() { debugResume(doc::DEBUG_CONTINUE); },
				[this]() { debugResume(doc::DEBUG_STEP_OVER); },
				[this]() { debugResume(doc::DEBUG_STEP_INTO); },
				[this]() { debugResume(doc::DEBUG_STEP_OUT); },
				[this]() { debugStop(); },
			};
			float bx = box.size.x - 8.f;
			for (int i = 4; i >= 0; i--) {
				std::string label = tr(debugKeys[i]);
				float bw = std::max(34.f, measureText(vg, label, 8.f, 1) + 12.f);
				bx -= bw;
				math::Rect br(bx, debugBarY + 2.f, bw, 22.f - 5.f);
				if (br.pos.x > 150.f) {
					drawButton(br, label, false, true, debugActions[i]);
				}
				bx -= 3.f;
			}
		}
		// status bar: reserve the measured width of the localized line/column label.
		float statusY = box.size.y - 12.f;
		drawLine(vg, 8.f, statusY - 10.f, box.size.x - 8.f, statusY - 10.f, alpha(p.separator, 0.8f));
		int line = 1, col = 1;
		for (int i = 0; i < internal->editor->cursor && i < (int) internal->editor->text.size();) {
			if (internal->editor->text[i] == '\n') {
				line++;
				col = 1;
				i++;
			}
			else {
				int step = std::max(1, std::min(utf8SeqLen((unsigned char) internal->editor->text[i]), (int) internal->editor->text.size() - i));
				i += step;
				col++;
			}
		}
		std::string lineColText = string::f(tr("Script.lineCol").c_str(), line, col);
		float lineColW = measureText(vg, lineColText, 9.f, 0);
		float statusMaxW = std::max(40.f, box.size.x - 20.f - lineColW - 16.f);
		std::string statusText = internal->status.empty() ? tr("Script.readyShortcut") : internal->status;
		drawText(vg, ellipsizeText(vg, statusText, 9.f, statusMaxW), 10.f, statusY, 9.f,
		         internal->statusError ? p.danger : p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		if (!internal->diagnostics.empty()) {
			float statusTextW = measureText(vg, ellipsizeText(vg, statusText, 9.f, statusMaxW), 9.f, 0);
			addHit(math::Rect(8.f, statusY - 8.f, statusTextW + 4.f, 16.f),
				[this]() { jumpToDiagnostic(internal->diagnosticIndex); });
		}
		drawText(vg, lineColText, box.size.x - 10.f, statusY, 9.f, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		Widget::draw(args);
		return;
	}

	if (internal->tab == 2) {
		// Library toolbar
		float bh = 24.f;
		auto selected = [&]() -> LibItem* {
			if (internal->libSel >= 0 && internal->libSel < (int) internal->lib.size())
				return &internal->lib[internal->libSel];
			return NULL;
		};
		float toolbarBottom = headerH + 7.f + bh;
		std::vector<math::Rect> buttonRects = layoutLibraryToolbar(vg, box.size.x, headerH + 7.f, bh, &toolbarBottom);
		std::function<void()> actions[] = {
			[this, selected]() {
				if (LibItem* it = selected()) {
					openScript(it->name, it->builtin);
				}
			},
			[this, selected]() {
				LibItem* it = selected();
				if (!it) return;
				std::string source, err;
				bool ok = false;
				Document* doc = APP->scene ? APP->scene->document : NULL;
				if (it->attached && doc) {
					for (ScriptAttachment& s : doc->attachedScripts()) {
						if (s.name == it->name) { source = s.source; ok = true; break; }
					}
				}
				else {
					ok = scriptrepo::read(it->name, &source, it->builtin, &err);
				}
				if (!ok) {
					LogLine l; l.text = err; l.color = theme::palette().danger; internal->log.push_back(l);
					return;
				}
				if (doc) {
					std::string out, rerr;
					bool rok = doc->runScript(source, scriptrepo::normalizeName(it->name), "script", !it->attached, &out, &rerr, 1500);
					if (!out.empty()) { LogLine l; l.text = out; l.color = theme::palette().text; internal->log.push_back(l); }
					if (!rok) { LogLine l; l.text = rerr; l.color = theme::palette().danger; internal->log.push_back(l); }
				}
			},
			[this, selected]() {
				LibItem* it = selected();
				if (!it || it->attached) return;
				Document* doc = APP->scene ? APP->scene->document : NULL;
				if (!doc) return;
				std::string source, err;
				if (scriptrepo::read(it->name, &source, it->builtin, &err)) {
					doc->attachScript(scriptrepo::normalizeName(it->name), source, it->builtin, false);
					refreshLibrary();
				}
			},
			[this, selected]() {
				LibItem* it = selected();
				if (!it || !it->attached) return;
				Document* doc = APP->scene ? APP->scene->document : NULL;
				if (doc) {
					doc->detachScript(it->name);
					refreshLibrary();
				}
			},
			[this, selected]() {
				LibItem* it = selected();
				if (!it || !it->attached) return;
				Document* doc = APP->scene ? APP->scene->document : NULL;
				if (!doc) return;
				ScriptAttachment* s = doc->findAttachedScript(it->name);
				if (!s) return;
				s->enabled = !s->enabled;
				if (s->enabled) {
					std::string out, err;
					bool ok = doc->runScript(s->source, s->name, "script", false, &out, &err, 1500);
					if (!out.empty()) { LogLine l; l.text = out; l.color = theme::palette().text; internal->log.push_back(l); }
					if (!ok) {
						s->enabled = false;
						LogLine l; l.text = err; l.color = theme::palette().danger; internal->log.push_back(l);
					}
				}
				refreshLibrary();
			},
			[this, selected]() {
				LibItem* it = selected();
				if (!it || !it->attached) return;
				Document* doc = APP->scene ? APP->scene->document : NULL;
				if (!doc) return;
				if (ScriptAttachment* s = doc->findAttachedScript(it->name)) {
					s->autorun = !s->autorun;
					refreshLibrary();
				}
			},
			[this, selected]() {
				LibItem* it = selected();
				if (!it || !it->builtin || it->attached) return;
				std::string err;
				scriptrepo::copyExample(it->name, &err);
				refreshLibrary();
			},
			[this, selected]() {
				LibItem* it = selected();
				if (!it || it->builtin || it->attached) return;
				std::string err;
				scriptrepo::remove(it->name, &err);
				refreshLibrary();
			},
			[this]() { refreshLibrary(); },
		};
		static const ToolbarButtonSpec libSpecs[] = {
			{"Script.open", "file-text"},
			{"Script.run", "play"},
			{"Script.attach", ""},
			{"Script.detach", ""},
			{"Script.enable", ""},
			{"Script.autorun", ""},
			{"Script.copy", ""},
			{"Script.delete", ""},
			{"Script.refresh", "refresh-cw"},
		};
		for (size_t i = 0; i < buttonRects.size() && i < 9; i++)
			drawButton(buttonRects[i], tr(libSpecs[i].key), false, true, actions[i], libSpecs[i].icon);

		// List
		const float footerH = 16.f;
		float listX = 8.f;
		float listY = toolbarBottom + 7.f;
		float listW = box.size.x - 16.f;
		float listH = std::max(20.f, box.size.y - listY - footerH - 4.f);
		drawRoundRect(vg, listX, listY, listW, listH, 3.f, p.lcd, nvgRGBAf(1.f, 1.f, 1.f, 0.07f));
		const float rowH = 24.f;
		std::vector<LibRow> rows = internal->libraryRows();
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
		nvgSave(vg);
		nvgScissor(vg, listX, listY, listW, listH);
		for (int r = 0; r < visibleRows; r++) {
			int ri = internal->libScroll + r;
			if (ri >= (int) rows.size())
				break;
			float y = listY + 4.f + r * rowH;
			const LibRow& row = rows[ri];
			if (row.header) {
				drawText(vg, ellipsizeText(vg, row.label, 8.5f, std::max(20.f, listW - 16.f), 1), listX + 8.f, y + rowH * 0.5f, 8.5f, alpha(p.muted, 0.75f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 1);
				continue;
			}
			LibItem& it = internal->lib[row.item];
			math::Rect rr(listX + 3.f, y + 1.f, listW - 6.f, rowH - 2.f);
			if (row.item == internal->libSel)
				drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 2.f, alpha(p.accent, 0.16f), alpha(p.accent, 0.5f));
			else if (rr.contains(mouse))
				drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 2.f, alpha(p.control, 0.5f));
			NVGcolor nc = it.attached ? (it.enabled ? p.success : p.muted) : (it.builtin ? alpha(p.text, 0.8f) : p.text);
			std::string badges;
			if (it.attached) {
				badges = it.enabled ? tr("Script.active") : tr("Script.inactive");
				if (it.autorun) badges += " · " + tr("Script.autorun");
			}
			else if (it.builtin) {
				badges = tr("Script.example");
			}
			else {
				badges = tr("Script.user");
			}
			float badgeW = measureText(vg, badges, 8.5f, 0);
			float nameMaxW = std::max(20.f, listW - 12.f - 10.f - badgeW - 14.f);
			drawText(vg, ellipsizeText(vg, it.name, 10.5f, nameMaxW, 0, true), listX + 12.f, y + rowH * 0.5f, 10.5f, nc, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
			drawText(vg, badges, listX + listW - 10.f, y + rowH * 0.5f, 8.5f, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		}
		nvgRestore(vg);
		// Row hit areas for selection (use same scroll math)
		for (int r = 0; r < visibleRows; r++) {
			int ri = internal->libScroll + r;
			if (ri >= (int) rows.size())
				break;
			if (rows[ri].header)
				continue;
			int itemIdx = rows[ri].item;
			math::Rect rr(listX + 3.f, listY + 4.f + r * rowH + 1.f, listW - 6.f, rowH - 2.f);
			addHit(rr, [this, itemIdx]() { internal->libSel = itemIdx; }, [this, itemIdx]() {
				if (itemIdx >= 0 && itemIdx < (int) internal->lib.size()) {
					LibItem& it = internal->lib[itemIdx];
					openScript(it.name, it.builtin);
				}
			});
		}
		drawText(vg, ellipsizeText(vg, tr("Script.libHint"), 8.5f, std::max(20.f, listW - 4.f)), listX + 2.f, box.size.y - 10.f, 8.5f, alpha(p.muted, 0.75f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		Widget::draw(args);
		return;
	}

	if (internal->tab == 3) {
		// API tab toolbar flows after the search field and wraps if labels do not fit.
		float apiBottom = headerH + 7.f + 26.f;
		std::vector<math::Rect> apiRects = layoutApiToolbar(vg, box.size.x, headerH, &apiBottom);
		std::function<void()> apiActions[] = {
			[this]() {
				if (internal->apiSel >= 0 && internal->apiSel < (int) internal->api.size()) {
					APP->window->setClipboardString(internal->api[internal->apiSel].signature);
					internal->status = tr("Script.signatureCopied");
				}
			},
			[this]() {
				if (internal->apiSel >= 0 && internal->apiSel < (int) internal->api.size()) {
					const ApiItem& it = internal->api[internal->apiSel];
					std::string insert = it.name;
					if (it.kind == "type")
						insert = it.name;
					showTab(1);
					internal->editor->insertText(insert);
				}
			},
			[this]() { refreshApi(); },
		};
		static const ToolbarButtonSpec apiSpecs[] = {
			{"Script.copy", "copy"},
			{"Script.insert", ""},
			{"Script.refresh", "refresh-cw"},
		};
		for (size_t i = 0; i < apiRects.size() && i < 3; i++)
			drawButton(apiRects[i], tr(apiSpecs[i].key), false, true, apiActions[i], apiSpecs[i].icon);

		const float footerH = 16.f;
		float listX = 8.f;
		float listY = apiBottom + 7.f;
		float listW = box.size.x - 16.f;
		float listH = std::max(20.f, box.size.y - listY - footerH - 4.f);
		drawRoundRect(vg, listX, listY, listW, listH, 3.f, p.lcd, nvgRGBAf(1.f, 1.f, 1.f, 0.07f));
		const float rowH = 40.f;
		int visibleRows = std::max(1, (int) std::floor((listH - 8.f) / rowH));
		internal->apiVisibleRows = visibleRows;
		if (internal->ensureApiVisible) {
			if (internal->apiSel >= 0 && internal->apiSel < (int) internal->api.size()) {
				if (internal->apiSel < internal->apiScroll)
					internal->apiScroll = internal->apiSel;
				else if (internal->apiSel >= internal->apiScroll + visibleRows)
					internal->apiScroll = internal->apiSel - visibleRows + 1;
			}
			internal->ensureApiVisible = false;
		}
		int maxScroll = std::max(0, (int) internal->api.size() - visibleRows);
		internal->apiScroll = math::clamp(internal->apiScroll, 0, maxScroll);
		nvgSave(vg);
		nvgScissor(vg, listX, listY, listW, listH);
		for (int r = 0; r < visibleRows; r++) {
			int idx = internal->apiScroll + r;
			if (idx >= (int) internal->api.size())
				break;
			const ApiItem& it = internal->api[idx];
			float y = listY + 4.f + r * rowH;
			math::Rect rr(listX + 3.f, y + 1.f, listW - 6.f, rowH - 2.f);
			if (idx == internal->apiSel)
				drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 2.f, alpha(p.accent, 0.14f));
			else if (rr.contains(mouse))
				drawRoundRect(vg, rr.pos.x, rr.pos.y, rr.size.x, rr.size.y, 2.f, alpha(p.control, 0.4f));
			drawText(vg, ellipsizeText(vg, it.signature, 10.5f, listW - 20.f, 0, true), listX + 10.f, y + 13.f, 10.5f,
			         it.kind == "type" ? p.warning : nvgRGB(0x9b, 0xd1, 0x7a), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, 0, true);
			if (!it.description.empty())
				drawText(vg, ellipsizeText(vg, it.description, 9.5f, listW - 20.f), listX + 10.f, y + 28.f, 9.5f, p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
			addHit(rr, [this, idx]() { internal->apiSel = idx; }, [this, idx]() {
				internal->apiSel = idx;
				insertApiSelection();
			});
		}
		nvgRestore(vg);
		if (internal->api.empty())
			drawText(vg, ellipsizeText(vg, tr("Script.apiEmpty"), 11.f, std::max(20.f, listW - 20.f)), listX + listW * 0.5f, listY + listH * 0.5f, 11.f, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		std::string countText = string::f("%d / %d", (int) internal->api.size(), internal->apiTotal);
		float countW = measureText(vg, countText, 8.5f, 0);
		float hintMaxW = std::max(20.f, listW - countW - 18.f);
		drawText(vg, ellipsizeText(vg, tr("Script.apiHint"), 8.5f, hintMaxW), listX + 2.f, box.size.y - 10.f, 8.5f, alpha(p.muted, 0.75f), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		drawText(vg, countText, listX + listW - 2.f, box.size.y - 10.f, 8.5f, alpha(p.muted, 0.85f), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		Widget::draw(args);
		return;
	}

	Widget::draw(args);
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
		if (internal->tab == 0) {
			int line = 0, col = 0;
			if (consolePosFromMouse(e.pos, &line, &col)) {
				int sourceIdx = (line >= 0 && line < (int) internal->wrappedLogSource.size()) ? internal->wrappedLogSource[line] : -1;
				if (sourceIdx >= 0 && sourceIdx < (int) internal->log.size() && internal->log[sourceIdx].line > 0) {
					const LogLine& entry = internal->log[sourceIdx];
					jumpToLocation(entry.line, entry.column);
					e.consume(this);
					return;
				}
				internal->consoleSelAnchorLine = line;
				internal->consoleSelFocusLine = line;
				internal->consoleSelAnchorCol = col;
				internal->consoleSelFocusCol = col;
				internal->consoleSelecting = true;
				e.consume(this);
				return;
			}
		}
		for (auto it = internal->hits.rbegin(); it != internal->hits.rend(); ++it) {
			if (it->enabled && it->rect.contains(e.pos)) {
				auto action = it->action;
				if (action)
					action();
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
	for (auto it = internal->hits.rbegin(); it != internal->hits.rend(); ++it) {
		if (it->enabled && it->rect.contains(internal->lastMousePos) && it->doubleAction) {
			auto action = it->doubleAction;
			action();
			e.consume(this);
			return;
		}
	}
}


void ScriptPanel::onDragStart(const DragStartEvent& e) {
	if (resizing || internal->consoleSelecting)
		e.consume(this);
}


void ScriptPanel::onDragHover(const DragHoverEvent& e) {
	if (internal->consoleSelecting && internal->tab == 0) {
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
	}
}


void ScriptPanel::onDragEnd(const DragEndEvent& e) {
	if (resizing || internal->consoleSelecting) {
		resizing = false;
		internal->consoleSelecting = false;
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
		if (internal->editor)
			internal->editor->scrollByDelta((float) e.scrollDelta.y);
		e.consume(this);
	}
	else if (internal->tab == 2) {
		internal->libScroll -= (int) std::round(e.scrollDelta.y * 2.f);
		if (internal->libScroll < 0) internal->libScroll = 0;
		e.consume(this);
	}
	else if (internal->tab == 3) {
		internal->apiScroll -= (int) std::round(e.scrollDelta.y * 2.f);
		if (internal->apiScroll < 0) internal->apiScroll = 0;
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


void scriptPanelOpenScript(const std::string& name) {
	if (!APP || !APP->scene)
		return;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (panel) {
		panel->show();
		panel->openScript(name, !scriptrepo::exists(name, false) && scriptrepo::exists(name, true));
	}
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
	panel->snapshotActiveBuffer();
	json_t* out = json_object();
	json_object_set_new(out, "active", json_integer(in->activeBuffer));
	json_object_set_new(out, "name", json_string(in->editorName.c_str()));
	json_object_set_new(out, "fileName", json_string((in->panelEditKind != 0 ? in->panelEditName : in->editorName).c_str()));
	json_object_set_new(out, "panelKind", json_integer(in->panelEditKind));
	json_object_set_new(out, "panelSubpatchId", json_integer(in->panelEditSubpatchId));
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
		json_t* tj = json_object();
		json_object_set_new(tj, "name", json_string((b.panelEditKind != 0 ? b.panelEditName : b.editorName).c_str()));
		json_object_set_new(tj, "panelKind", json_integer(b.panelEditKind));
		json_object_set_new(tj, "panelSubpatchId", json_integer(b.panelEditSubpatchId));
		json_object_set_new(tj, "dirty", json_boolean(b.dirty));
		json_object_set_new(tj, "active", json_boolean(i == in->activeBuffer));
		json_object_set_new(tj, "length", json_integer((int64_t) b.text.size()));
		json_array_append_new(tabs, tj);
	}
	json_object_set_new(out, "tabs", tabs);
	return out;
}


bool scriptPanelEditorSource(std::string* source, std::string* filename, bool* panelOut) {
	if (!APP || !APP->scene)
		return false;
	ScriptPanel* panel = dynamic_cast<ScriptPanel*>(APP->scene->scriptPanel);
	if (!panel || !panel->internal || !panel->internal->editor)
		return false;
	ScriptPanel::Internal* in = panel->internal;
	panel->snapshotActiveBuffer();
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
	panel->snapshotActiveBuffer();
	panel->syncDraft();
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
