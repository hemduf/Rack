#include <app/CodeEditorModel.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>


namespace rack {
namespace app {
namespace editor {


const double UndoHistory::kCoalesceSeconds = 0.75;

static int codepointCount(const std::string& s) {
	int count = 0;
	for (unsigned char c : s) {
		if ((c & 0xC0) != 0x80)
			count++;
	}
	return count;
}

static bool isSingleCodepoint(const std::string& s) {
	return !s.empty() && codepointCount(s) == 1;
}

static bool isSingleTyping(const TextChange& c) {
	return c.erased.empty() && isSingleCodepoint(c.inserted) &&
	       c.inserted.find_first_of("\r\n") == std::string::npos;
}

static bool isSingleDeleting(const TextChange& c) {
	return c.inserted.empty() && isSingleCodepoint(c.erased) &&
	       c.erased.find_first_of("\r\n") == std::string::npos;
}


void UndoHistory::record(const TextChange& change, bool allowCoalesce) {
	if (change.erased.empty() && change.inserted.empty())
		return;
	redoStack.clear();
	TextChange incoming = change;
	incoming.coalescible = allowCoalesce && (isSingleTyping(incoming) || isSingleDeleting(incoming));
	if (incoming.coalescible && !undoStack.empty()) {
		TextChange& previous = undoStack.back();
		if (canCoalesce(previous, incoming)) {
			mergeInto(previous, incoming);
			return;
		}
	}
	if (undoStack.size() >= kMaxSteps)
		undoStack.erase(undoStack.begin());
	undoStack.push_back(incoming);
}


bool UndoHistory::canCoalesce(const TextChange& previous, const TextChange& next) const {
	if (!previous.coalescible || !next.coalescible)
		return false;
	if (next.timestamp - previous.timestamp > kCoalesceSeconds || next.timestamp < previous.timestamp)
		return false;

	if (!previous.erased.empty() && previous.inserted.empty()) {
		// Deletion run. Backspace: each deletion ends where the previous one started.
		bool backspace = next.start + (int) next.erased.size() == previous.start;
		// Delete key: repeated deletions happen at the same offset.
		bool forwardDelete = next.start == previous.start;
		if (!backspace && !forwardDelete)
			return false;
		if (next.selectionBefore != next.cursorBefore)
			return false;
		return true;
	}
	if (!previous.inserted.empty() && previous.erased.empty()) {
		// Typing run.
		if (previous.start + (int) previous.inserted.size() != next.start)
			return false;
		if (next.selectionBefore != next.cursorBefore)
			return false;
		return true;
	}
	return false;
}


void UndoHistory::mergeInto(TextChange& previous, const TextChange& next) {
	if (!next.inserted.empty() && previous.erased.empty()) {
		previous.inserted += next.inserted;
	}
	else if (!next.erased.empty() && previous.inserted.empty()) {
		if (next.start + (int) next.erased.size() == previous.start) {
			previous.start = next.start;
			previous.erased = next.erased + previous.erased;
		}
		else if (next.start == previous.start) {
			previous.erased += next.erased;
		}
	}
	previous.cursorAfter = next.cursorAfter;
	previous.selectionAfter = next.selectionAfter;
	previous.timestamp = next.timestamp;
}


bool UndoHistory::canUndo() const {
	return !undoStack.empty();
}


bool UndoHistory::canRedo() const {
	return !redoStack.empty();
}


bool UndoHistory::undo(TextChange* out) {
	if (undoStack.empty())
		return false;
	TextChange change = undoStack.back();
	undoStack.pop_back();
	redoStack.push_back(change);
	if (out)
		*out = change;
	return true;
}


bool UndoHistory::redo(TextChange* out) {
	if (redoStack.empty())
		return false;
	TextChange change = redoStack.back();
	redoStack.pop_back();
	if (undoStack.size() >= kMaxSteps)
		undoStack.erase(undoStack.begin());
	undoStack.push_back(change);
	if (out)
		*out = change;
	return true;
}


void UndoHistory::clear() {
	undoStack.clear();
	redoStack.clear();
}


bool UndoHistory::apply(std::string& text, int& cursor, int& selection, const TextChange& change, bool forward) {
	if (change.start < 0 || change.start > (int) text.size())
		return false;
	const std::string& expected = forward ? change.erased : change.inserted;
	const std::string& replacement = forward ? change.inserted : change.erased;
	if (change.start + (int) expected.size() > (int) text.size())
		return false;
	if (text.compare(change.start, expected.size(), expected) != 0)
		return false;
	text.replace(change.start, expected.size(), replacement);
	cursor = forward ? change.cursorAfter : change.cursorBefore;
	selection = forward ? change.selectionAfter : change.selectionBefore;
	int n = (int) text.size();
	cursor = std::max(0, std::min(cursor, n));
	selection = std::max(0, std::min(selection, n));
	return true;
}


static std::string trimChars(const std::string& s) {
	size_t a = 0;
	while (a < s.size() && std::isspace((unsigned char) s[a]))
		a++;
	size_t b = s.size();
	while (b > a && std::isspace((unsigned char) s[b - 1]))
		b--;
	return s.substr(a, b - a);
}


static bool parseDigits(const std::string& line, size_t start, size_t* endOut, int* valueOut) {
	size_t i = start;
	size_t n = line.size();
	while (i < n && std::isdigit((unsigned char) line[i]) && i - start < 7)
		i++;
	if (i == start)
		return false;
	long value = std::strtol(line.substr(start, i - start).c_str(), NULL, 10);
	if (value <= 0 || value > 10000000)
		return false;
	*endOut = i;
	*valueOut = (int) value;
	return true;
}


/** Finds a `:line:col:` pattern. Returns true and fills indexes of the colons. */
static bool findLineCol(const std::string& line, size_t* lineNumStart, size_t* lineNumEnd,
                        size_t* colNumStart, size_t* colNumEnd, int* lineOut, int* colOut) {
	size_t n = line.size();
	for (size_t i = 0; i < n; i++) {
		if (line[i] != ':')
			continue;
		size_t lEnd = 0, cEnd = 0;
		int l = 0, c = 0;
		if (!parseDigits(line, i + 1, &lEnd, &l))
			continue;
		if (lEnd >= n || line[lEnd] != ':')
			continue;
		if (!parseDigits(line, lEnd + 1, &cEnd, &c))
			continue;
		if (cEnd >= n || line[cEnd] != ':')
			continue;
		*lineNumStart = i + 1;
		*lineNumEnd = lEnd;
		*colNumStart = lEnd + 1;
		*colNumEnd = cEnd;
		*lineOut = l;
		*colOut = c;
		return true;
	}
	return false;
}


/** Finds a `(line N)` stack frame. */
static bool findLineReference(const std::string& line, int* lineOut) {
	size_t pos = 0;
	while ((pos = line.find("(line ", pos)) != std::string::npos) {
		size_t start = pos + 6;
		size_t end = start;
		while (end < line.size() && std::isdigit((unsigned char) line[end]))
			end++;
		if (end > start && end < line.size() && line[end] == ')') {
			long value = std::strtol(line.substr(start, end - start).c_str(), NULL, 10);
			if (value > 0 && value <= 10000000) {
				*lineOut = (int) value;
				return true;
			}
		}
		pos = end;
	}
	return false;
}


std::vector<Diagnostic> parseDiagnostics(const std::string& text) {
	std::vector<Diagnostic> out;
	size_t start = 0;
	while (start <= text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string::npos)
			end = text.size();
		std::string raw = text.substr(start, end - start);
		if (!raw.empty() && raw.back() == '\r')
			raw.pop_back();
		std::string trimmed = trimChars(raw);
		if (!trimmed.empty()) {
			Diagnostic d;
			d.raw = trimmed;
			std::string lower = trimmed;
			std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return (char) std::tolower(c); });
			bool warning = lower.find("warning:") != std::string::npos;
			d.severity = warning ? DiagnosticSeverity::Warning : DiagnosticSeverity::Error;

			size_t lStart, lEnd, cStart, cEnd;
			int line = 0, col = 0;
			if (findLineCol(trimmed, &lStart, &lEnd, &cStart, &cEnd, &line, &col)) {
				d.line = line;
				d.column = col;
				// Message starts after the colon that follows the column.
				std::string message = trimmed.substr(cEnd + 1);
				message = trimChars(message);
				// Strip redundant severity prefixes from the displayed message.
				while (true) {
					std::string mlower = message;
					std::transform(mlower.begin(), mlower.end(), mlower.begin(), [](unsigned char c) { return (char) std::tolower(c); });
					if (mlower.compare(0, 8, "warning:") == 0) {
						message = trimChars(message.substr(8));
						continue;
					}
					if (mlower.compare(0, 6, "error:") == 0) {
						message = trimChars(message.substr(6));
						continue;
					}
					break;
				}
				d.message = message.empty() ? trimmed : message;
			}
			else if (findLineReference(trimmed, &line)) {
				d.line = line;
				d.column = 1;
				d.message = trimmed;
			}
			else {
				d.message = trimmed;
			}
			out.push_back(d);
		}
		if (end == text.size())
			break;
		start = end + 1;
	}
	return out;
}


Diagnostic firstDiagnostic(const std::vector<Diagnostic>& diagnostics) {
	for (const Diagnostic& d : diagnostics) {
		if (d.line > 0)
			return d;
	}
	if (!diagnostics.empty())
		return diagnostics.front();
	return Diagnostic();
}


} // namespace editor
} // namespace app
} // namespace rack
