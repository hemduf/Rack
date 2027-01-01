#include <app/CodeEditorModel.hpp>

#include <cassert>
#include <cstdio>
#include <string>


using namespace rack::app::editor;


static int failures = 0;

#define CHECK(cond) do { \
	if (!(cond)) { \
		std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
		failures++; \
	} \
} while (0)


static TextChange makeChange(int start, const std::string& erased, const std::string& inserted,
                             int cursorBefore, int selectionBefore, int cursorAfter, int selectionAfter,
                             double timestamp) {
	TextChange c;
	c.start = start;
	c.erased = erased;
	c.inserted = inserted;
	c.cursorBefore = cursorBefore;
	c.selectionBefore = selectionBefore;
	c.cursorAfter = cursorAfter;
	c.selectionAfter = selectionAfter;
	c.timestamp = timestamp;
	return c;
}


static void testTypingCoalesces() {
	UndoHistory history;
	history.record(makeChange(0, "", "a", 0, 0, 1, 1, 0.0));
	history.record(makeChange(1, "", "b", 1, 1, 2, 2, 0.1));
	history.record(makeChange(2, "", "c", 2, 2, 3, 3, 0.2));
	CHECK(history.undoCount() == 1);

	TextChange change;
	CHECK(history.undo(&change));
	std::string text = "abc";
	int cursor = 3, selection = 3;
	CHECK(UndoHistory::apply(text, cursor, selection, change, false));
	CHECK(text == "");
	CHECK(cursor == 0 && selection == 0);

	CHECK(history.redo(&change));
	CHECK(UndoHistory::apply(text, cursor, selection, change, true));
	CHECK(text == "abc");
	CHECK(cursor == 3 && selection == 3);
}


static void testTypingBreaks() {
	UndoHistory history;
	history.record(makeChange(0, "", "a", 0, 0, 1, 1, 0.0));
	history.record(makeChange(1, "", "\n", 1, 1, 2, 2, 0.1));
	CHECK(history.undoCount() == 2);

	UndoHistory slow;
	slow.record(makeChange(0, "", "a", 0, 0, 1, 1, 0.0));
	slow.record(makeChange(1, "", "b", 1, 1, 2, 2, 1.0));
	CHECK(slow.undoCount() == 2);

	UndoHistory nonContiguous;
	nonContiguous.record(makeChange(0, "", "a", 0, 0, 1, 1, 0.0));
	nonContiguous.record(makeChange(2, "", "b", 2, 2, 3, 3, 0.1));
	CHECK(nonContiguous.undoCount() == 2);
}


static void testBackspaceCoalesces() {
	UndoHistory history;
	history.record(makeChange(3, "d", "", 4, 4, 3, 3, 0.0));
	history.record(makeChange(2, "c", "", 3, 3, 2, 2, 0.1));
	CHECK(history.undoCount() == 1);

	TextChange change;
	CHECK(history.undo(&change));
	std::string text = "ab";
	int cursor = 2, selection = 2;
	CHECK(UndoHistory::apply(text, cursor, selection, change, false));
	CHECK(text == "abcd");
	CHECK(cursor == 4 && selection == 4);

	CHECK(history.redo(&change));
	CHECK(UndoHistory::apply(text, cursor, selection, change, true));
	CHECK(text == "ab");
	CHECK(cursor == 2 && selection == 2);
}


static void testForwardDeleteCoalesces() {
	UndoHistory history;
	history.record(makeChange(1, "b", "", 1, 1, 1, 1, 0.0));
	history.record(makeChange(1, "c", "", 1, 1, 1, 1, 0.1));
	CHECK(history.undoCount() == 1);
	TextChange change;
	CHECK(history.undo(&change));
	std::string text = "ad";
	int cursor = 1, selection = 1;
	CHECK(UndoHistory::apply(text, cursor, selection, change, false));
	CHECK(text == "abcd");
}


static void testCoalesceDoesNotMixTypingAndDeleting() {
	// Typing followed by forward Delete must not merge into the typing run.
	UndoHistory typingDelete;
	typingDelete.record(makeChange(0, "", "a", 0, 0, 1, 1, 0.0));
	typingDelete.record(makeChange(1, "b", "", 1, 1, 1, 1, 0.1));
	CHECK(typingDelete.undoCount() == 2);
	TextChange change;
	CHECK(typingDelete.undo(&change));
	std::string text = "a";
	int cursor = 1, selection = 1;
	CHECK(UndoHistory::apply(text, cursor, selection, change, false));
	CHECK(text == "ab");

	// Backspace followed by typing must not merge into the deletion run.
	UndoHistory deleteTyping;
	deleteTyping.record(makeChange(0, "a", "", 1, 1, 0, 0, 0.0));
	deleteTyping.record(makeChange(0, "", "b", 0, 0, 1, 1, 0.1));
	CHECK(deleteTyping.undoCount() == 2);
	TextChange c2;
	CHECK(deleteTyping.undo(&c2));
	text = "b";
	cursor = 1;
	selection = 1;
	CHECK(UndoHistory::apply(text, cursor, selection, c2, false));
	CHECK(text == "");
	CHECK(cursor == 0 && selection == 0);
	CHECK(deleteTyping.undo(&c2));
	CHECK(UndoHistory::apply(text, cursor, selection, c2, false));
	CHECK(text == "a");
}


static void testRedoClearedByEdit() {
	UndoHistory history;
	history.record(makeChange(0, "", "a", 0, 0, 1, 1, 0.0));
	TextChange change;
	CHECK(history.undo(&change));
	CHECK(history.canRedo());
	history.record(makeChange(0, "", "x", 0, 0, 1, 1, 10.0));
	CHECK(!history.canRedo());
	CHECK(history.undoCount() == 1);
}


static void testApplyMismatch() {
	UndoHistory history;
	history.record(makeChange(0, "a", "b", 1, 1, 1, 1, 0.0));
	TextChange change;
	CHECK(history.undo(&change));
	std::string text = "zzz";
	int cursor = 0, selection = 0;
	CHECK(!UndoHistory::apply(text, cursor, selection, change, false));
	CHECK(text == "zzz");
}


static void testParseDiagnostics() {
	std::string text =
		"panel_1.as:12:5: Unexpected token ';'\n"
		"warning: foo.as:3:1: Unused variable 'x'\n"
		"script.as:7:3: Script exception\n"
		"  at void onLoad() (line 7)\n"
		"Entry function not found: main\n"
		"\n";
	std::vector<Diagnostic> diags = parseDiagnostics(text);
	CHECK(diags.size() == 5);
	if (diags.size() == 5) {
		CHECK(diags[0].line == 12 && diags[0].column == 5);
		CHECK(diags[0].severity == DiagnosticSeverity::Error);
		CHECK(diags[0].message == "Unexpected token ';'");
		CHECK(diags[1].line == 3 && diags[1].column == 1);
		CHECK(diags[1].severity == DiagnosticSeverity::Warning);
		CHECK(diags[1].message == "Unused variable 'x'");
		CHECK(diags[2].line == 7 && diags[2].column == 3);
		CHECK(diags[3].line == 7 && diags[3].column == 1);
		CHECK(diags[3].message.find("at void onLoad()") != std::string::npos);
		CHECK(diags[4].line == 0 && diags[4].message == "Entry function not found: main");
	}
	Diagnostic first = firstDiagnostic(diags);
	CHECK(first.line == 12 && first.column == 5);

	std::vector<Diagnostic> onlyGeneric = parseDiagnostics("Script execution timed out\n");
	CHECK(onlyGeneric.size() == 1);
	Diagnostic generic = firstDiagnostic(onlyGeneric);
	CHECK(generic.line == 0 && generic.message == "Script execution timed out");

	Diagnostic none = firstDiagnostic(parseDiagnostics(""));
	CHECK(none.line == 0 && none.message.empty());
}


static void testLineCache() {
	LineCache cache;
	cache.build("int x; /* start\nstill comment */ string s = \"hi\"; // end\n");
	CHECK(cache.lineCount() == 3);
	CHECK(cache.lineAt(0) == 0);
	CHECK(cache.lineAt(cache.lineStart(1)) == 1);
	CHECK(cache.lineAt(cache.lineStart(2)) == 2);
	bool sawComment = false, sawKeyword = false, sawString = false;
	std::string l1 = cache.line(1);
	for (const Token& t : cache.lineTokens(1)) {
		std::string text = l1.substr(t.start, t.end - t.start);
		if (text.find("string") != std::string::npos)
			sawComment = true; // line begins in block comment and includes a comment token
		if (text == "string")
			sawKeyword = true;
	}
	CHECK(sawComment);
	CHECK(sawKeyword);
	for (const Token& t : cache.lineTokens(1)) {
		if (t.kind == TokenKind::String)
			sawString = true;
	}
	CHECK(sawString);
	// Line 0 starts a block comment that continues to line 1.
	CHECK(!cache.lineTokens(0).empty());
	CHECK(cache.lineTokens(0).back().kind == TokenKind::Comment);
}


static void testSearchReplace() {
	std::string text = "Foo foo food\nfoo\n";
	SearchOptions opts;
	std::vector<TextMatch> matches = findMatches(text, "foo", opts);
	CHECK(matches.size() == 4);
	opts.caseSensitive = true;
	matches = findMatches(text, "foo", opts);
	CHECK(matches.size() == 3);
	opts.wholeWord = true;
	matches = findMatches(text, "foo", opts);
	CHECK(matches.size() == 2);
	opts = SearchOptions();
	opts.regex = true;
	matches = findMatches(text, "f[o]+", opts);
	CHECK(matches.size() == 4);
	int count = 0;
	std::string replaced = replaceAllMatches("a b a", "a", "x", SearchOptions(), &count);
	CHECK(count == 2);
	CHECK(replaced == "x b x");
}


static void testAutoIndent() {
	CHECK(autoIndentInsertion("void f() {", 10, 2) == "\n  ");
	CHECK(autoIndentInsertion("  if (x) {", 10, 2) == "\n    ");
	CHECK(autoIndentInsertion("  foo", 5, 2) == "\n  ");
	CHECK(autoIndentInsertion("foo(", 4, 2) == "\n  ");
}


static void testIndentOutdentComment() {
	std::string text = "a\nb\nc\n";
	std::string indented = indentSelectionText(text, 0, 3, 2);
	CHECK(indented == "  a\n  b\nc\n");
	std::string outdented = outdentSelectionText(indented, 0, 7, 2);
	CHECK(outdented == "a\nb\nc\n");

	std::string commented = toggleLineCommentText("  a\nb\n", 0, 6, 2);
	CHECK(commented == "  // a\n// b\n");
	std::string uncommented = toggleLineCommentText(commented, 0, 12, 2);
	CHECK(uncommented == "  a\nb\n");
}


static void testFormatter() {
	std::string ugly = "void f() {\nif (x) {\nfoo();\n}\n}\n";
	std::string pretty = formatScriptText(ugly, 2);
	CHECK(pretty == "void f() {\n  if (x) {\n    foo();\n  }\n}\n");
}


static void testBracketsAndWord() {
	std::string text = "f({a}) // (\n";
	CHECK(findMatchingBracket(text, 1) == 5);
	CHECK(findMatchingBracket(text, 5) == 1);
	CHECK(findMatchingBracket(text, 0) == -1);
	int s = 0, e = 0;
	CHECK(wordAt(text, 3, &s, &e) == "a");
	CHECK(s == 3 && e == 4);
	CHECK(wordAt(text, 2, &s, &e) == "");
}


static void testCompletionAndSymbols() {
	CompletionContext ctx = completionContext("rack.addM", 9);
	CHECK(ctx.afterDot);
	CHECK(ctx.qualifier == "rack");
	CHECK(ctx.prefix == "addM");
	CHECK(ctx.replaceStart == 5 && ctx.replaceEnd == 9);

	ctx = completionContext("rack.", 5);
	CHECK(ctx.afterDot);
	CHECK(ctx.qualifier == "rack");
	CHECK(ctx.prefix.empty());
	CHECK(ctx.replaceStart == 5 && ctx.replaceEnd == 5);

	ctx = completionContext("foo(bar", 7);
	CHECK(!ctx.afterDot);
	CHECK(ctx.prefix == "bar");

	std::vector<CompletionItem> items;
	items.push_back(makeCompletionItem("addModule", "", "", CompletionKind::Method));
	items.push_back(makeCompletionItem("addModuleAt", "", "", CompletionKind::Method));
	items.push_back(makeCompletionItem("auto", "", "", CompletionKind::Keyword));
	items.push_back(makeCompletionItem("Add", "", "", CompletionKind::Function));
	filterCompletionItems(items, "add");
	CHECK(items.size() == 3);
	CHECK(items[0].label == "addModule" || items[0].label == "Add");

	std::string src =
		"class Foo {\n"
		"}\n"
		"void onTick(double dt) {\n"
		"  int count = 0;\n"
		"  Module@ m = rack.module(1);\n"
		"}\n";
	std::vector<SymbolInfo> syms = collectSymbols(src);
	bool hasFoo = false, hasOnTick = false, hasCount = false, hasM = false;
	for (const SymbolInfo& sym : syms) {
		if (sym.name == "Foo" && sym.kind == "type" && sym.line == 1)
			hasFoo = true;
		if (sym.name == "onTick" && sym.kind == "function" && sym.line == 3)
			hasOnTick = true;
		if (sym.name == "count" && sym.kind == "variable" && sym.line == 4)
			hasCount = true;
		if (sym.name == "m" && sym.kind == "variable" && sym.line == 5)
			hasM = true;
	}
	CHECK(hasFoo);
	CHECK(hasOnTick);
	CHECK(hasCount);
	CHECK(hasM);
	CHECK(inferVariableType(src, "m") == "Module");
	CHECK(inferVariableType("Foo@ item = null;", "item") == "Foo");
	CHECK(inferVariableType("int total = 0;", "total") == "int");
}


static bool sameCache(const LineCache& a, const LineCache& b) {
	if (a.lineCount() != b.lineCount() || a.source() != b.source() || a.maxColumns() != b.maxColumns())
		return false;
	for (int i = 0; i < a.lineCount(); i++) {
		if (a.line(i) != b.line(i) || a.lineStart(i) != b.lineStart(i))
			return false;
		const std::vector<Token>& ta = a.lineTokens(i);
		const std::vector<Token>& tb = b.lineTokens(i);
		if (ta.size() != tb.size())
			return false;
		for (size_t j = 0; j < ta.size(); j++) {
			if (ta[j].start != tb[j].start || ta[j].end != tb[j].end || ta[j].kind != tb[j].kind)
				return false;
		}
	}
	return true;
}


static void checkIncremental(const std::string& source, LineCache& incremental, const char* label) {
	incremental.update(source);
	LineCache fresh;
	fresh.build(source);
	if (!sameCache(incremental, fresh)) {
		std::fprintf(stderr, "incremental cache mismatch after %s\n", label);
		failures++;
	}
}


static void testLineCacheIncremental() {
	std::string source = "int a = 1;\n/* comment\nstill */ int b = 2;\n";
	LineCache cache;
	cache.build(source);
	checkIncremental(source, cache, "initial");
	source += "void f() {\n  int c = 3;\n}\n";
	checkIncremental(source, cache, "append");
	source.insert(source.find("int b"), "/* inline */ ");
	checkIncremental(source, cache, "line insert");
	source.insert(0, "// head\n");
	checkIncremental(source, cache, "prefix insert");
	source.erase(source.find("void f"), 7);
	checkIncremental(source, cache, "mid erase");
	source += "/* open\n";
	checkIncremental(source, cache, "block comment open");
	source += "close */\nint d;\n";
	checkIncremental(source, cache, "block comment close");
	source = source.substr(0, source.find("int a"));
	checkIncremental(source, cache, "delete head");
	source.clear();
	checkIncremental(source, cache, "clear");
	source = "x";
	checkIncremental(source, cache, "recreate");
}


static void testSignatureAndRename() {
	SignatureContext ctx = signatureContext("foo(1, bar(2, 3), ", 20);
	CHECK(ctx.valid);
	CHECK(ctx.name == "foo");
	CHECK(ctx.argIndex == 2);
	ctx = signatureContext("foo(", 4);
	CHECK(ctx.valid && ctx.name == "foo" && ctx.argIndex == 0);
	ctx = signatureContext("int x = 1;", 10);
	CHECK(!ctx.valid);

	int count = 0;
	std::string src = "int count = 0; // count\nstring s = \"count\";\ncount++;\n";
	std::string renamed = renameIdentifierText(src, "count", "total", &count);
	CHECK(count == 2);
	CHECK(renamed == "int total = 0; // count\nstring s = \"count\";\ntotal++;\n");
	count = 0;
	renameIdentifierText(src, "count", "1bad", &count);
	CHECK(count == 0);
}


static void testRegexReplaceWholeWord() {
	SearchOptions opts;
	opts.regex = true;
	opts.wholeWord = true;
	opts.caseSensitive = true;
	int count = 0;
	std::string out = replaceAllMatches("foo foobar foo", "foo", "x", opts, &count);
	CHECK(count == 2);
	CHECK(out == "x foobar x");
}


static void testApplyUndoMismatchKeepsStack() {
	UndoHistory history;
	history.record(makeChange(0, "a", "b", 1, 1, 1, 1, 0.0));
	std::string text = "zzz";
	int cursor = 0, selection = 0;
	CHECK(!history.applyUndo(text, cursor, selection));
	CHECK(text == "zzz");
	CHECK(history.canUndo());
	CHECK(!history.canRedo());
	history.clear();
	history.record(makeChange(0, "a", "b", 1, 1, 1, 1, 0.0));
	text = "zzz";
	CHECK(!history.applyRedo(text, cursor, selection));
	text = "b";
	CHECK(history.applyUndo(text, cursor, selection));
	CHECK(text == "a");
	CHECK(history.canRedo());
}


static void testTabDisplayColumns() {
	CHECK(displayColumnOfByte("\tfoo", 0) == 0);
	CHECK(displayColumnOfByte("\tfoo", 1) == 2);
	CHECK(displayColumnOfByte("\tfoo", 4) == 5);
	CHECK(displayColumnOfByte("a\tb", 3) == 3);
	CHECK(displayColumnOfByte("\t\tx", 3) == 5);
	CHECK(displayColumns("\tif (x)") == 8);
	CHECK(byteOfDisplayColumn("\tfoo", 0) == 0);
	CHECK(byteOfDisplayColumn("\tfoo", 2) == 1);
	CHECK(byteOfDisplayColumn("\tfoo", 5) == 4);
	CHECK(byteOfDisplayColumn("a\tb", 4) == 3);
	CHECK(expandTabs("\ta\tb", 0, 2) == "  a b");
	CHECK(expandTabs("x\ty", 0, 2) == "x y");

	LineCache cache;
	cache.update("\tint x;\n\t\treturn x;\n");
	CHECK(cache.maxColumns() >= 12);
	const std::vector<Token>& toks = cache.lineTokens(1);
	CHECK(toks.size() >= 2);
	CHECK(toks[0].start == 0 && toks[0].end == 2);
	CHECK(toks[0].startCol == 0 && toks[0].endCol == 4);
	CHECK(toks[1].startCol == 4);
}


int main() {
	testTypingCoalesces();
	testTypingBreaks();
	testBackspaceCoalesces();
	testForwardDeleteCoalesces();
	testCoalesceDoesNotMixTypingAndDeleting();
	testRedoClearedByEdit();
	testApplyMismatch();
	testParseDiagnostics();
	testLineCache();
	testSearchReplace();
	testAutoIndent();
	testIndentOutdentComment();
	testFormatter();
	testBracketsAndWord();
	testCompletionAndSymbols();
	testLineCacheIncremental();
	testSignatureAndRename();
	testRegexReplaceWholeWord();
	testApplyUndoMismatchKeepsStack();
	testTabDisplayColumns();
	if (failures) {
		std::fprintf(stderr, "%d test(s) failed\n", failures);
		return 1;
	}
	std::printf("code editor model tests passed\n");
	return 0;
}
