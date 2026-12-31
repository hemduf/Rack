#pragma once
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
	void clear();
	size_t undoCount() const { return undoStack.size(); }
	size_t redoCount() const { return redoStack.size(); }

	/** Applies `change` forward (redo) or backward (undo) to a text/cursor/selection state.
	Returns false without modifying anything if the text no longer matches the change.
	*/
	static bool apply(std::string& text, int& cursor, int& selection, const TextChange& change, bool forward);

private:
	std::vector<TextChange> undoStack;
	std::vector<TextChange> redoStack;

	bool canCoalesce(const TextChange& previous, const TextChange& next) const;
	void mergeInto(TextChange& previous, const TextChange& next);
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


} // namespace editor
} // namespace app
} // namespace rack
