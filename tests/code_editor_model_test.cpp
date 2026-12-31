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


int main() {
	testTypingCoalesces();
	testTypingBreaks();
	testBackspaceCoalesces();
	testForwardDeleteCoalesces();
	testRedoClearedByEdit();
	testApplyMismatch();
	testParseDiagnostics();
	if (failures) {
		std::fprintf(stderr, "%d test(s) failed\n", failures);
		return 1;
	}
	std::printf("code editor model tests passed\n");
	return 0;
}
