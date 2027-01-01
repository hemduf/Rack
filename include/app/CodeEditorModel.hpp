#pragma once
#include <deque>
#include <set>
#include <string>
#include <vector>


namespace rack {
namespace app {
namespace editor {


/** A single replacement in the editor text.
Positions are byte offsets in the UTF-8 text. Cursor and selection offsets are
also byte offsets, matching ui::TextField.
*/
struct TextChange {
	/** Byte offset where the replacement starts. */
	int start = 0;
	/** Text removed at `start`. */
	std::string erased;
	/** Text inserted at `start` in place of `erased`. */
	std::string inserted;
	int cursorBefore = 0;
	int selectionBefore = 0;
	int cursorAfter = 0;
	int selectionAfter = 0;
	/** Timestamp in seconds, used to coalesce consecutive typing/deleting. */
	double timestamp = 0.0;
	/** Set by UndoHistory::record when this change is a single codepoint typed/deleted. */
	bool coalescible = false;
};


/** Undo/redo stack for plain text edits, independent of the Rack patch history. */
class UndoHistory {
public:
	static const size_t kMaxSteps = 256;
	static const double kCoalesceSeconds;

	/** Records an edit that has already been applied to the text.
	Single-codepoint typing and deleting are grouped when they happen close in
	time and contiguous in the text.
	*/
	void record(const TextChange& change, bool allowCoalesce = true);
	bool canUndo() const;
	bool canRedo() const;
	/** Pops the top undo entry, pushes it on the redo stack, and returns it. */
	bool undo(TextChange* out);
	/** Pops the top redo entry, pushes it on the undo stack, and returns it. */
	bool redo(TextChange* out);
	/** Applies the top undo/redo change, moving it between stacks only if it applies cleanly. */
	bool applyUndo(std::string& text, int& cursor, int& selection);
	bool applyRedo(std::string& text, int& cursor, int& selection);
	void clear();
	size_t undoCount() const { return undoStack.size(); }
	size_t redoCount() const { return redoStack.size(); }
	/** Monotonic revision bumped whenever history content changes. */
	unsigned long long revision() const { return revisionValue; }

	/** Applies `change` forward (redo) or backward (undo) to a text/cursor/selection state.
	Returns false without modifying anything if the text no longer matches the change.
	*/
	static bool apply(std::string& text, int& cursor, int& selection, const TextChange& change, bool forward);

private:
	std::deque<TextChange> undoStack;
	std::deque<TextChange> redoStack;
	/** Backspace coalescing accumulates single-codepoint prepends here to avoid O(k^2) string moves. */
	std::string pendingDeletePrepend;
	bool pendingDeleteActive = false;
	unsigned long long revisionValue = 0;

	bool canCoalesce(const TextChange& previous, const TextChange& next) const;
	void mergeInto(TextChange& previous, const TextChange& next);
	void materializePendingDeletion();
};


enum class DiagnosticSeverity {
	Error,
	Warning,
	Info,
};


/** A compiler/runtime/panel error or warning mapped back to a source location. */
struct Diagnostic {
	/** 1-based line, or 0 when the message has no source location. */
	int line = 0;
	/** 1-based column, or 0 when unknown. */
	int column = 0;
	DiagnosticSeverity severity = DiagnosticSeverity::Error;
	std::string message;
	/** The original message line. */
	std::string raw;
};


/** Parses AngelScript compiler/runtime error text into structured diagnostics.
Recognizes `path:line:col: message`, optional `warning:` prefixes, and
`func (line N)` stack frames. Lines without a location are kept with line 0.
*/
std::vector<Diagnostic> parseDiagnostics(const std::string& text);

/** Returns the first located diagnostic, or the first diagnostic if none is located.
Returns a default diagnostic with line 0 and an empty message if there are none.
*/
Diagnostic firstDiagnostic(const std::vector<Diagnostic>& diagnostics);


////////////////////
// Syntax & line cache
////////////////////


enum class TokenKind {
	Plain,
	Identifier,
	Punctuation,
	Comment,
	String,
	Keyword,
	Type,
	Builtin,
	Number,
	Preprocessor,
};

struct Token {
	int start = 0;
	int end = 0;
	TokenKind kind = TokenKind::Plain;
	/** 0-based display columns (codepoints) of the token within its line. */
	int startCol = 0;
	int endCol = 0;
	Token() {}
	Token(int start, int end, TokenKind kind) : start(start), end(end), kind(kind) {}
};

/** Display column helpers: one column per Unicode codepoint, with tabs expanded
to the next multiple of `tabSize`. Cursors and selections stay in byte offsets. */
int displayColumnOfByte(const std::string& line, int bytePos, int tabSize = 2);
/** Byte offset of the byte nearest to a 0-based display column. */
int byteOfDisplayColumn(const std::string& line, int column, int tabSize = 2);
/** Number of display columns needed to render the whole line. */
int displayColumns(const std::string& line, int tabSize = 2);
/** Replaces tabs in `line` with spaces, starting at `startColumn` display columns. */
std::string expandTabs(const std::string& line, int startColumn = 0, int tabSize = 2);


/** Cached line split and color tokens. Rebuild only when source text changes. */
class LineCache {
public:
	void build(const std::string& source);
	/** Incrementally updates lines/tokens from the previous source when possible. */
	void update(const std::string& source);
	const std::string& source() const { return src; }
	int lineCount() const { return (int) lines.size(); }
	const std::string& line(int index) const { return lines[index]; }
	const std::vector<Token>& lineTokens(int index) const { return tokens[index]; }
	int lineStart(int index) const { return starts[index]; }
	int lineEnd(int index) const { return starts[index] + (int) lines[index].size(); }
	/** Returns 0-based line for a byte offset. */
	int lineAt(int bytePos) const;
	/** Maximum display columns over all lines (cached, updated with the cache). */
	int maxColumns() const { return maxColumnsValue; }
	/** Monotonic revision bumped whenever source lines/tokens change. */
	unsigned long long revision() const { return revisionValue; }
	/** Byte offsets of punctuation brackets in the source (cached lazily per revision). */
	const std::vector<int>& bracketPositions() const;

	static const std::set<std::string>& keywords();
	static const std::set<std::string>& types();

private:
	std::string src;
	std::vector<std::string> lines;
	std::vector<int> starts;
	std::vector<std::vector<Token>> tokens;
	std::vector<bool> blockAtStart;
	std::vector<bool> blockAtEnd;
	std::vector<int> columns;
	int maxColumnsValue = 0;
	int maxColumnsLine = -1;
	unsigned long long revisionValue = 0;
	mutable std::vector<int> bracketPositionsCache;
	mutable unsigned long long bracketCacheRevision = (unsigned long long) -1;
};


////////////////////
// Search / replace
////////////////////


struct SearchOptions {
	bool caseSensitive = false;
	bool wholeWord = false;
	bool regex = false;
};

struct TextMatch {
	int start = 0;
	int length = 0;
	TextMatch() {}
	TextMatch(int start, int length) : start(start), length(length) {}
};

std::vector<TextMatch> findMatches(const std::string& text, const std::string& query, const SearchOptions& options);
std::string replaceAllMatches(const std::string& text, const std::string& query, const std::string& replacement,
                              const SearchOptions& options, int* countOut = NULL);


////////////////////
// Editing operations
////////////////////


/** Byte offset of the start of the line containing `pos`. */
int lineStartOf(const std::string& text, int pos);
/** Byte offset just past the last byte of the line (before '\n'). */
int lineEndOf(const std::string& text, int pos);
/** 0-based line index containing `pos`. */
int lineIndexAt(const std::string& text, int pos);

/** Returns the text to insert for Enter at `cursor`: newline plus auto-indent. */
std::string autoIndentInsertion(const std::string& text, int cursor, int tabSize = 2);
/** Indents all lines touched by [selStart, selEnd). */
std::string indentSelectionText(const std::string& text, int selStart, int selEnd, int tabSize,
                                int* newSelStart = NULL, int* newSelEnd = NULL);
/** Outdents all lines touched by [selStart, selEnd). */
std::string outdentSelectionText(const std::string& text, int selStart, int selEnd, int tabSize,
                                 int* newSelStart = NULL, int* newSelEnd = NULL);
/** Toggles // comments on all lines touched by the selection. */
std::string toggleLineCommentText(const std::string& text, int selStart, int selEnd, int tabSize,
                                  int* newSelStart = NULL, int* newSelEnd = NULL, bool* commentedOut = NULL);

/** Simple brace-aware indentation formatter. */
std::string formatScriptText(const std::string& text, int tabSize = 2);
/** Returns matching bracket byte offset for a bracket at `pos`, or -1. */
int findMatchingBracket(const std::string& text, int pos);
int findMatchingBracket(const LineCache& cache, int pos);
/** Returns identifier under/adjacent to `pos`; start/end receive byte offsets. */
std::string wordAt(const std::string& text, int pos, int* startOut = NULL, int* endOut = NULL);
/** Renames identifier tokens only (not comments/strings). Returns the new text. */
std::string renameIdentifierText(const std::string& text, const std::string& oldName, const std::string& newName, int* countOut = NULL);


////////////////////
// Completion / symbols
////////////////////


struct CompletionContext {
	std::string prefix;
	std::string qualifier;
	int replaceStart = 0;
	int replaceEnd = 0;
	bool afterDot = false;
};

CompletionContext completionContext(const std::string& text, int cursor);

struct SignatureContext {
	bool valid = false;
	std::string name;
	int argIndex = 0;
	int openParenPos = -1;
};

/** Finds the function call and active argument index around the cursor. */
SignatureContext signatureContext(const std::string& text, int cursor);

enum class CompletionKind {
	Keyword,
	Type,
	Function,
	Method,
	Property,
	Variable,
	Snippet,
};

struct CompletionItem {
	std::string label;
	std::string insertText;
	std::string detail;
	std::string documentation;
	CompletionKind kind = CompletionKind::Keyword;
};

void filterCompletionItems(std::vector<CompletionItem>& items, const std::string& prefix);
CompletionItem makeCompletionItem(const std::string& label, const std::string& detail, const std::string& documentation,
                                  CompletionKind kind, const std::string& insertText = "");

struct SymbolInfo {
	std::string name;
	std::string kind;
	int line = 0; // 1-based
	SymbolInfo() {}
	SymbolInfo(const std::string& name, const std::string& kind, int line) : name(name), kind(kind), line(line) {}
};

std::vector<SymbolInfo> collectSymbols(const std::string& text);
/** Collects symbols from an existing line/token cache without rebuilding it. */
std::vector<SymbolInfo> collectSymbols(const LineCache& cache);
/** Best-effort local type inference for `name` in a declaration like `Type@ name`. */
std::string inferVariableType(const std::string& text, const std::string& name);
/** Same as above, reusing an existing line/token cache. */
std::string inferVariableType(const LineCache& cache, const std::string& name);


} // namespace editor
} // namespace app
} // namespace rack
