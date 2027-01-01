#include <app/CodeEditorModel.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <map>
#include <regex>
#include <utility>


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
		// Deletion run. Only another single-character deletion may merge.
		if (!next.inserted.empty() || next.erased.empty())
			return false;
		// Backspace: each deletion ends where the previous one started.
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
		// Typing run. Only another single-character insertion may merge.
		if (!next.erased.empty() || next.inserted.empty())
			return false;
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


bool UndoHistory::applyUndo(std::string& text, int& cursor, int& selection) {
	if (undoStack.empty())
		return false;
	const TextChange& change = undoStack.back();
	if (!apply(text, cursor, selection, change, false))
		return false;
	redoStack.push_back(change);
	undoStack.pop_back();
	return true;
}


bool UndoHistory::applyRedo(std::string& text, int& cursor, int& selection) {
	if (redoStack.empty())
		return false;
	const TextChange& change = redoStack.back();
	if (!apply(text, cursor, selection, change, true))
		return false;
	redoStack.pop_back();
	if (undoStack.size() >= kMaxSteps)
		undoStack.erase(undoStack.begin());
	undoStack.push_back(change);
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


////////////////////
// Syntax & line cache
////////////////////


static bool isIdentifierStart(unsigned char c) {
	return std::isalpha(c) || c == '_' || c >= 0x80;
}

static bool isIdentifierChar(unsigned char c) {
	return std::isalnum(c) || c == '_' || c >= 0x80;
}

static bool isWordChar(unsigned char c) {
	return std::isalnum(c) || c == '_' || c >= 0x80;
}


const std::set<std::string>& LineCache::keywords() {
	static const std::set<std::string> kws = {
		"abstract", "and", "as", "auto", "bool", "break", "case", "cast", "catch", "class",
		"const", "continue", "default", "do", "double", "else", "enum", "explicit", "external",
		"false", "final", "float", "for", "from", "funcdef", "function", "get", "if", "import",
		"in", "inout", "int", "int8", "int16", "int32", "int64", "interface", "is", "mixin",
		"namespace", "not", "null", "nullptr", "or", "out", "override", "private", "protected",
		"property", "return", "set", "shared", "string", "switch", "true", "try", "throw",
		"uint", "uint8", "uint16", "uint32", "uint64", "void", "while", "wstring", "xor",
	};
	return kws;
}


const std::set<std::string>& LineCache::types() {
	static const std::set<std::string> ts = {
		"void", "bool", "int", "int8", "int16", "int32", "int64", "uint", "uint8", "uint16",
		"uint32", "uint64", "float", "double", "string", "wstring", "auto",
		"array", "dictionary", "Module", "Param", "Port", "Cable", "Subpatch", "VirtualPort",
		"ModelInfo", "ScriptInfo", "Rack", "Scripts", "Panel", "Component", "Macro",
		"CanvasImage", "Path", "Canvas", "MouseEvent", "KeyEvent", "TextEvent",
		"AudioAPI", "AudioSource", "AudioSnapshot",
	};
	return ts;
}


static const std::set<std::string>& builtinNames() {
	static const std::set<std::string> names = {
		"rack", "scripts", "state", "panel", "canvas", "print", "println", "warn", "error",
		"help", "assert", "rgba", "themeColor", "keyCode", "hasShift", "hasCtrl", "hasAlt",
	};
	return names;
}


static void pushToken(std::vector<Token>& out, int start, int end, TokenKind kind) {
	if (end <= start)
		return;
	if (!out.empty() && out.back().kind == kind && out.back().end == start) {
		out.back().end = end;
		return;
	}
	out.push_back(Token{start, end, kind});
}


static void tokenizeLine(const std::string& line, bool& inBlockComment, std::vector<Token>& out) {
	out.clear();
	int n = (int) line.size();
	if (!inBlockComment) {
		int first = 0;
		while (first < n && (line[first] == ' ' || line[first] == '\t'))
			first++;
		if (first < n && line[first] == '#') {
			if (first > 0)
				pushToken(out, 0, first, TokenKind::Plain);
			pushToken(out, first, n, TokenKind::Preprocessor);
			return;
		}
	}
	int i = 0;
	const std::set<std::string>& kws = LineCache::keywords();
	const std::set<std::string>& types = LineCache::types();
	const std::set<std::string>& builtins = builtinNames();
	while (i < n) {
		if (inBlockComment) {
			int start = i;
			size_t close = line.find("*/", (size_t) i);
			if (close == std::string::npos) {
				pushToken(out, start, n, TokenKind::Comment);
				i = n;
			}
			else {
				i = (int) close + 2;
				pushToken(out, start, i, TokenKind::Comment);
				inBlockComment = false;
			}
			continue;
		}
		if (line[i] == '/' && i + 1 < n && line[i + 1] == '/') {
			pushToken(out, i, n, TokenKind::Comment);
			break;
		}
		if (line[i] == '/' && i + 1 < n && line[i + 1] == '*') {
			int start = i;
			size_t close = line.find("*/", (size_t) i + 2);
			if (close == std::string::npos) {
				pushToken(out, start, n, TokenKind::Comment);
				inBlockComment = true;
				i = n;
			}
			else {
				i = (int) close + 2;
				pushToken(out, start, i, TokenKind::Comment);
			}
			continue;
		}
		char c = line[i];
		if (c == '"' || c == '\'') {
			int start = i;
			char quote = c;
			i++;
			while (i < n) {
				if (line[i] == '\\' && i + 1 < n) {
					i += 2;
					continue;
				}
				if (line[i] == quote) {
					i++;
					break;
				}
				i++;
			}
			pushToken(out, start, i, TokenKind::String);
			continue;
		}
		if (isIdentifierStart((unsigned char) c)) {
			int start = i;
			i++;
			while (i < n && isIdentifierChar((unsigned char) line[i]))
				i++;
			std::string word = line.substr(start, i - start);
			TokenKind kind = TokenKind::Identifier;
			if (types.count(word))
				kind = TokenKind::Type;
			else if (kws.count(word))
				kind = TokenKind::Keyword;
			else if (builtins.count(word))
				kind = TokenKind::Builtin;
			pushToken(out, start, i, kind);
			continue;
		}
		if (std::isdigit((unsigned char) c)) {
			int start = i;
			i++;
			while (i < n) {
				unsigned char ch = (unsigned char) line[i];
				if (std::isalnum(ch) || ch == '.' || ch == '_')
					i++;
				else
					break;
			}
			pushToken(out, start, i, TokenKind::Number);
			continue;
		}
		if (c == ' ' || c == '\t') {
			int start = i;
			while (i < n && (line[i] == ' ' || line[i] == '\t'))
				i++;
			pushToken(out, start, i, TokenKind::Plain);
			continue;
		}
		// Punctuation / operators.
		pushToken(out, i, i + 1, TokenKind::Punctuation);
		i++;
	}
}


static int columnsForLine(const std::string& line) {
	int columns = 0;
	for (unsigned char c : line) {
		if ((c & 0xC0) != 0x80)
			columns++;
	}
	return columns;
}


static void splitLineRange(const std::string& source, size_t start, size_t end, bool includeTrailingEmpty,
                           std::vector<std::string>& outLines, std::vector<int>& outStarts) {
	outLines.clear();
	outStarts.clear();
	if (start < end) {
		size_t lineStart = start;
		for (size_t i = start; i < end; i++) {
			if (source[i] == '\n') {
				outStarts.push_back((int) lineStart);
				outLines.push_back(source.substr(lineStart, i - lineStart));
				lineStart = i + 1;
			}
		}
		if (lineStart < end) {
			outStarts.push_back((int) lineStart);
			outLines.push_back(source.substr(lineStart, end - lineStart));
		}
	}
	if (includeTrailingEmpty && (start == end || source[end - 1] == '\n')) {
		outStarts.push_back((int) end);
		outLines.push_back("");
	}
}


void LineCache::build(const std::string& source) {
	src = source;
	lines.clear();
	starts.clear();
	tokens.clear();
	blockAtStart.clear();
	blockAtEnd.clear();
	int start = 0;
	for (int i = 0; i <= (int) source.size(); i++) {
		if (i == (int) source.size() || source[i] == '\n') {
			starts.push_back(start);
			lines.push_back(source.substr(start, i - start));
			start = i + 1;
		}
	}
	tokens.resize(lines.size());
	bool inBlock = false;
	maxColumnsValue = 0;
	for (size_t i = 0; i < lines.size(); i++) {
		blockAtStart.push_back(inBlock);
		tokenizeLine(lines[i], inBlock, tokens[i]);
		blockAtEnd.push_back(inBlock);
		maxColumnsValue = std::max(maxColumnsValue, columnsForLine(lines[i]));
	}
}


void LineCache::update(const std::string& newSource) {
	if (newSource == src)
		return;
	if (src.empty() || lines.empty()) {
		build(newSource);
		return;
	}
	int oldSize = (int) src.size();
	int newSize = (int) newSource.size();
	int maxPrefix = std::min(oldSize, newSize);
	int prefix = 0;
	while (prefix < maxPrefix && src[prefix] == newSource[prefix])
		prefix++;
	int maxSuffix = std::min(oldSize, newSize) - prefix;
	int suffix = 0;
	while (suffix < maxSuffix && src[oldSize - 1 - suffix] == newSource[newSize - 1 - suffix])
		suffix++;

	int oldSuffixStart = oldSize - suffix;
	int newSuffixStart = newSize - suffix;
	bool oldSuffixAtLineStart = (oldSuffixStart == 0 || src[oldSuffixStart - 1] == '\n');
	bool newSuffixAtLineStart = (newSuffixStart == 0 || newSource[newSuffixStart - 1] == '\n');
	int oldStartLine = lineAt(prefix);
	int oldEndLineExclusive;
	if (suffix > 0 && oldSuffixAtLineStart && newSuffixAtLineStart)
		oldEndLineExclusive = lineAt(oldSuffixStart);
	else
		oldEndLineExclusive = lineAt(oldSuffixStart) + 1;
	oldEndLineExclusive = std::max(oldStartLine, std::min(oldEndLineExclusive, (int) lines.size()));
	int newStartByte = starts[oldStartLine];
	int oldEndByte = oldEndLineExclusive < (int) starts.size() ? starts[oldEndLineExclusive] : oldSize;
	int newEndByte = newSize - (oldSize - oldEndByte);
	if (newStartByte > newEndByte || newEndByte > newSize) {
		build(newSource);
		return;
	}

	std::vector<std::string> middleLines;
	std::vector<int> middleStarts;
	splitLineRange(newSource, (size_t) newStartByte, (size_t) newEndByte, newEndByte == newSize, middleLines, middleStarts);

	bool inBlock = oldStartLine > 0 ? blockAtEnd[oldStartLine - 1] : false;
	std::vector<std::vector<Token>> middleTokens(middleLines.size());
	std::vector<bool> middleBlockStart;
	std::vector<bool> middleBlockEnd;
	middleBlockStart.reserve(middleLines.size());
	middleBlockEnd.reserve(middleLines.size());
	for (size_t i = 0; i < middleLines.size(); i++) {
		middleBlockStart.push_back(inBlock);
		tokenizeLine(middleLines[i], inBlock, middleTokens[i]);
		middleBlockEnd.push_back(inBlock);
	}
	if (oldEndLineExclusive < (int) lines.size() && blockAtStart[oldEndLineExclusive] != inBlock) {
		// Block-comment state diverged; fall back to a full rebuild.
		build(newSource);
		return;
	}

	int oldCount = oldEndLineExclusive - oldStartLine;
	lines.erase(lines.begin() + oldStartLine, lines.begin() + oldEndLineExclusive);
	lines.insert(lines.begin() + oldStartLine, middleLines.begin(), middleLines.end());
	tokens.erase(tokens.begin() + oldStartLine, tokens.begin() + oldEndLineExclusive);
	tokens.insert(tokens.begin() + oldStartLine, middleTokens.begin(), middleTokens.end());
	blockAtStart.erase(blockAtStart.begin() + oldStartLine, blockAtStart.begin() + oldEndLineExclusive);
	blockAtStart.insert(blockAtStart.begin() + oldStartLine, middleBlockStart.begin(), middleBlockStart.end());
	blockAtEnd.erase(blockAtEnd.begin() + oldStartLine, blockAtEnd.begin() + oldEndLineExclusive);
	blockAtEnd.insert(blockAtEnd.begin() + oldStartLine, middleBlockEnd.begin(), middleBlockEnd.end());
	starts.erase(starts.begin() + oldStartLine, starts.begin() + oldEndLineExclusive);
	starts.insert(starts.begin() + oldStartLine, middleStarts.begin(), middleStarts.end());
	int delta = newSize - oldSize;
	int newTailStart = oldStartLine + (int) middleLines.size();
	for (int i = newTailStart; i < (int) starts.size() && delta != 0; i++)
		starts[i] += delta;
	(void) oldCount;
	if (lines.empty()) {
		lines.push_back("");
		starts.push_back(0);
		tokens.push_back(std::vector<Token>());
		blockAtStart.push_back(false);
		blockAtEnd.push_back(false);
	}
	src = newSource;
	maxColumnsValue = 0;
	for (const std::string& line : lines)
		maxColumnsValue = std::max(maxColumnsValue, columnsForLine(line));
}


int LineCache::lineAt(int bytePos) const {
	if (starts.empty())
		return 0;
	if (bytePos < 0)
		bytePos = 0;
	int lo = 0, hi = (int) starts.size() - 1;
	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;
		if (starts[mid] <= bytePos)
			lo = mid;
		else
			hi = mid - 1;
	}
	return lo;
}


////////////////////
// Search / replace
////////////////////


static bool wordBoundaryOk(const std::string& text, int start, int end) {
	if (start > 0 && isWordChar((unsigned char) text[start - 1]))
		return false;
	if (end < (int) text.size() && isWordChar((unsigned char) text[end]))
		return false;
	return true;
}


std::vector<TextMatch> findMatches(const std::string& text, const std::string& query, const SearchOptions& options) {
	std::vector<TextMatch> out;
	if (query.empty() || text.empty())
		return out;
	if (options.regex) {
		try {
			std::regex_constants::syntax_option_type flags = std::regex_constants::ECMAScript;
			if (!options.caseSensitive)
				flags |= std::regex_constants::icase;
			std::regex re(query, flags);
			for (std::sregex_iterator it(text.begin(), text.end(), re), end; it != end; ++it) {
				if (it->length() == 0)
					continue;
				int start = (int) it->position();
				int len = (int) it->length();
				if (options.wholeWord && !wordBoundaryOk(text, start, start + len))
					continue;
				out.push_back(TextMatch{start, len});
			}
		}
		catch (...) {
			out.clear();
		}
		return out;
	}
	std::string hay = text;
	std::string needle = query;
	if (!options.caseSensitive) {
		for (char& c : hay)
			c = (char) std::tolower((unsigned char) c);
		for (char& c : needle)
			c = (char) std::tolower((unsigned char) c);
	}
	size_t pos = 0;
	while (pos <= hay.size()) {
		size_t found = hay.find(needle, pos);
		if (found == std::string::npos)
			break;
		int start = (int) found;
		int end = start + (int) needle.size();
		if (!options.wholeWord || wordBoundaryOk(text, start, end))
			out.push_back(TextMatch{start, (int) needle.size()});
		pos = found + std::max<size_t>(1, needle.size());
	}
	return out;
}


std::string replaceAllMatches(const std::string& text, const std::string& query, const std::string& replacement,
                              const SearchOptions& options, int* countOut) {
	std::vector<TextMatch> matches = findMatches(text, query, options);
	if (countOut)
		*countOut = (int) matches.size();
	if (matches.empty())
		return text;
	std::string out;
	size_t last = 0;
	if (options.regex) {
		std::regex_constants::syntax_option_type flags = std::regex_constants::ECMAScript;
		if (!options.caseSensitive)
			flags |= std::regex_constants::icase;
		try {
			std::regex re(query, flags);
			for (const TextMatch& m : matches) {
				out.append(text, last, (size_t) m.start - last);
				std::string matched = text.substr((size_t) m.start, (size_t) m.length);
				out += std::regex_replace(matched, re, replacement);
				last = (size_t) m.start + (size_t) m.length;
			}
			out.append(text, last, std::string::npos);
			return out;
		}
		catch (...) {
			return text;
		}
	}
	for (const TextMatch& m : matches) {
		out.append(text, last, (size_t) m.start - last);
		out += replacement;
		last = (size_t) m.start + (size_t) m.length;
	}
	out.append(text, last, std::string::npos);
	return out;
}


////////////////////
// Editing operations
////////////////////


int lineStartOf(const std::string& text, int pos) {
	pos = std::max(0, std::min(pos, (int) text.size()));
	size_t found = text.rfind('\n', (size_t) (pos > 0 ? pos - 1 : 0));
	if (pos == 0 || found == std::string::npos)
		return 0;
	return (int) found + 1;
}


int lineEndOf(const std::string& text, int pos) {
	pos = std::max(0, std::min(pos, (int) text.size()));
	size_t found = text.find('\n', (size_t) pos);
	if (found == std::string::npos)
		return (int) text.size();
	return (int) found;
}


int lineIndexAt(const std::string& text, int pos) {
	pos = std::max(0, std::min(pos, (int) text.size()));
	int line = 0;
	for (int i = 0; i < pos; i++) {
		if (text[i] == '\n')
			line++;
	}
	return line;
}


std::string autoIndentInsertion(const std::string& text, int cursor, int tabSize) {
	cursor = std::max(0, std::min(cursor, (int) text.size()));
	int start = lineStartOf(text, cursor);
	std::string line = text.substr(start, cursor - start);
	int indentLen = 0;
	while (indentLen < (int) line.size() && (line[indentLen] == ' ' || line[indentLen] == '\t'))
		indentLen++;
	std::string indent = line.substr(0, indentLen);
	int last = (int) line.size() - 1;
	while (last >= indentLen && (line[last] == ' ' || line[last] == '\t'))
		last--;
	std::string result = "\n" + indent;
	if (last >= indentLen) {
		char c = line[last];
		if (c == '{' || c == '(' || c == '[')
			result += std::string(std::max(0, tabSize), ' ');
	}
	return result;
}


/** Applies a per-line text transformation and shifts selection endpoints.
`lineOps` contains (lineStart, removedLength, insertedText) in original coordinates.
*/
typedef std::vector<std::pair<int, std::pair<int, std::string>>> LineOps;

static std::string applyLineOps(const std::string& text, const LineOps& ops,
                                int selStart, int selEnd, int* newSelStart, int* newSelEnd) {
	if (ops.empty()) {
		if (newSelStart)
			*newSelStart = selStart;
		if (newSelEnd)
			*newSelEnd = selEnd;
		return text;
	}
	std::string out;
	int last = 0;
	auto mapOffset = [&](int offset) {
		int result = offset;
		for (const auto& op : ops) {
			int pos = op.first;
			int removed = op.second.first;
			int inserted = (int) op.second.second.size();
			if (pos >= offset)
				break;
			if (pos + removed <= offset) {
				result += inserted - removed;
			}
			else if (pos <= offset) {
				// Offset falls inside a removed region: clamp to insertion start.
				result += inserted - (offset - pos);
				offset = pos;
			}
		}
		return result;
	};
	int mappedStart = mapOffset(selStart);
	int mappedEnd = mapOffset(selEnd);
	for (const auto& op : ops) {
		int pos = op.first;
		int removed = op.second.first;
		if (pos > last)
			out.append(text, last, (size_t) (pos - last));
		out += op.second.second;
		last = pos + removed;
	}
	if (last < (int) text.size())
		out.append(text, last, std::string::npos);
	if (newSelStart)
		*newSelStart = std::max(0, std::min(mappedStart, (int) out.size()));
	if (newSelEnd)
		*newSelEnd = std::max(0, std::min(mappedEnd, (int) out.size()));
	return out;
}


std::string indentSelectionText(const std::string& text, int selStart, int selEnd, int tabSize,
                                int* newSelStart, int* newSelEnd) {
	selStart = std::max(0, std::min(selStart, (int) text.size()));
	selEnd = std::max(selStart, std::min(selEnd, (int) text.size()));
	if (tabSize <= 0)
		tabSize = 2;
	int firstStart = lineStartOf(text, selStart);
	int lastStart = lineStartOf(text, selEnd > selStart ? selEnd - 1 : selEnd);
	LineOps ops;
	int pos = firstStart;
	while (true) {
		ops.push_back({pos, {0, std::string(tabSize, ' ')}});
		if (pos >= lastStart)
			break;
		size_t nextPos = text.find('\n', (size_t) pos);
		if (nextPos == std::string::npos)
			break;
		pos = (int) nextPos + 1;
	}
	LineOps sorted = ops;
	std::sort(sorted.begin(), sorted.end(), [](const std::pair<int, std::pair<int, std::string>>& a,
	                                          const std::pair<int, std::pair<int, std::string>>& b) {
		return a.first < b.first;
	});
	return applyLineOps(text, sorted, selStart, selEnd, newSelStart, newSelEnd);
}


std::string outdentSelectionText(const std::string& text, int selStart, int selEnd, int tabSize,
                                 int* newSelStart, int* newSelEnd) {
	selStart = std::max(0, std::min(selStart, (int) text.size()));
	selEnd = std::max(selStart, std::min(selEnd, (int) text.size()));
	if (tabSize <= 0)
		tabSize = 2;
	int firstStart = lineStartOf(text, selStart);
	int lastStart = lineStartOf(text, selEnd > selStart ? selEnd - 1 : selEnd);
	LineOps ops;
	int pos = firstStart;
	while (true) {
		int end = lineEndOf(text, pos);
		int removeLen = 0;
		if (pos < end && text[pos] == '\t')
			removeLen = 1;
		else {
			while (pos + removeLen < end && removeLen < tabSize && text[pos + removeLen] == ' ')
				removeLen++;
		}
		if (removeLen > 0)
			ops.push_back({pos, {removeLen, ""}});
		if (pos >= lastStart)
			break;
		size_t nextPos = text.find('\n', (size_t) pos);
		if (nextPos == std::string::npos)
			break;
		pos = (int) nextPos + 1;
	}
	return applyLineOps(text, ops, selStart, selEnd, newSelStart, newSelEnd);
}


std::string toggleLineCommentText(const std::string& text, int selStart, int selEnd, int tabSize,
                                  int* newSelStart, int* newSelEnd, bool* commentedOut) {
	(void) tabSize;
	selStart = std::max(0, std::min(selStart, (int) text.size()));
	selEnd = std::max(selStart, std::min(selEnd, (int) text.size()));
	int firstStart = lineStartOf(text, selStart);
	int lastStart = lineStartOf(text, selEnd > selStart ? selEnd - 1 : selEnd);
	std::vector<std::pair<int, int>> lines; // start, end
	int pos = firstStart;
	while (true) {
		int end = lineEndOf(text, pos);
		bool nonEmpty = false;
		for (int i = pos; i < end; i++) {
			if (text[i] != ' ' && text[i] != '\t') {
				nonEmpty = true;
				break;
			}
		}
		if (nonEmpty)
			lines.push_back({pos, end});
		if (pos >= lastStart)
			break;
		size_t nextPos = text.find('\n', (size_t) pos);
		if (nextPos == std::string::npos)
			break;
		pos = (int) nextPos + 1;
	}
	bool allCommented = !lines.empty();
	for (const auto& l : lines) {
		int i = l.first;
		while (i < l.second && (text[i] == ' ' || text[i] == '\t'))
			i++;
		if (!(i + 1 < l.second && text[i] == '/' && text[i + 1] == '/')) {
			allCommented = false;
			break;
		}
	}
	LineOps ops;
	for (const auto& l : lines) {
		int i = l.first;
		while (i < l.second && (text[i] == ' ' || text[i] == '\t'))
			i++;
		if (allCommented) {
			int removeLen = 2;
			if (i + 2 < l.second && text[i + 2] == ' ')
				removeLen = 3;
			ops.push_back({i, {removeLen, ""}});
		}
		else {
			ops.push_back({i, {0, "// "}});
		}
	}
	if (commentedOut)
		*commentedOut = !allCommented;
	return applyLineOps(text, ops, selStart, selEnd, newSelStart, newSelEnd);
}


std::string formatScriptText(const std::string& text, int tabSize) {
	if (tabSize <= 0)
		tabSize = 2;
	LineCache cache;
	cache.build(text);
	std::string out;
	int depth = 0;
	bool firstLine = true;
	for (int li = 0; li < cache.lineCount(); li++) {
		const std::string& raw = cache.line(li);
		std::string trimmed = raw;
		while (!trimmed.empty() && std::isspace((unsigned char) trimmed.front()))
			trimmed.erase(trimmed.begin());
		while (!trimmed.empty() && std::isspace((unsigned char) trimmed.back()))
			trimmed.pop_back();
		int opens = 0, closes = 0;
		bool preprocessor = false;
		int firstNonSpace = -1;
		for (int i = 0; i < (int) raw.size(); i++) {
			if (raw[i] != ' ' && raw[i] != '\t') {
				firstNonSpace = i;
				break;
			}
		}
		for (const Token& tok : cache.lineTokens(li)) {
			if (tok.kind == TokenKind::Preprocessor) {
				preprocessor = true;
				continue;
			}
			if (tok.kind != TokenKind::Punctuation)
				continue;
			for (int i = tok.start; i < tok.end; i++) {
				if (raw[i] == '{')
					opens++;
				else if (raw[i] == '}')
					closes++;
			}
		}
		std::string formatted;
		if (trimmed.empty()) {
			formatted = "";
		}
		else if (preprocessor) {
			formatted = trimmed;
		}
		else {
			int lineDepth = depth;
			if (firstNonSpace >= 0 && raw[firstNonSpace] == '}')
				lineDepth = std::max(0, lineDepth - 1);
			if (trimmed.compare(0, 5, "case ") == 0 || trimmed.compare(0, 8, "default:") == 0)
				lineDepth = std::max(0, lineDepth - 1);
			formatted = std::string((size_t) lineDepth * tabSize, ' ') + trimmed;
		}
		depth = std::max(0, depth + opens - closes);
		if (!firstLine)
			out += "\n";
		firstLine = false;
		out += formatted;
	}
	return out;
}


struct BracketPos {
	char ch;
	int pos;
};


static std::vector<BracketPos> collectBrackets(const LineCache& cache) {
	std::vector<BracketPos> out;
	for (int li = 0; li < cache.lineCount(); li++) {
		for (const Token& tok : cache.lineTokens(li)) {
			if (tok.kind != TokenKind::Punctuation)
				continue;
			const std::string& line = cache.line(li);
			for (int i = tok.start; i < tok.end; i++) {
				char c = line[i];
				if (c == '(' || c == ')' || c == '{' || c == '}' || c == '[' || c == ']')
					out.push_back(BracketPos{c, cache.lineStart(li) + i});
			}
		}
	}
	return out;
}


int findMatchingBracket(const LineCache& cache, int pos) {
	const std::string& text = cache.source();
	if (pos < 0 || pos >= (int) text.size())
		return -1;
	char target = text[pos];
	auto openFor = [](char c) -> char {
		if (c == ')')
			return '(';
		if (c == '}')
			return '{';
		if (c == ']')
			return '[';
		return 0;
	};
	auto closeFor = [](char c) -> char {
		if (c == '(')
			return ')';
		if (c == '{')
			return '}';
		if (c == '[')
			return ']';
		return 0;
	};
	char match = closeFor(target);
	bool forward = (match != 0);
	char wanted = forward ? match : openFor(target);
	if (wanted == 0)
		return -1;
	std::vector<BracketPos> brackets = collectBrackets(cache);
	int index = -1;
	for (int i = 0; i < (int) brackets.size(); i++) {
		if (brackets[i].pos == pos) {
			index = i;
			break;
		}
	}
	if (index < 0)
		return -1;
	int depth = 0;
	if (forward) {
		for (int i = index; i < (int) brackets.size(); i++) {
			if (brackets[i].ch == target)
				depth++;
			else if (brackets[i].ch == wanted) {
				depth--;
				if (depth == 0)
					return brackets[i].pos;
			}
		}
	}
	else {
		for (int i = index; i >= 0; i--) {
			if (brackets[i].ch == target)
				depth++;
			else if (brackets[i].ch == wanted) {
				depth--;
				if (depth == 0)
					return brackets[i].pos;
			}
		}
	}
	return -1;
}


int findMatchingBracket(const std::string& text, int pos) {
	LineCache cache;
	cache.build(text);
	return findMatchingBracket(cache, pos);
}


std::string wordAt(const std::string& text, int pos, int* startOut, int* endOut) {
	pos = std::max(0, std::min(pos, (int) text.size()));
	int start = pos;
	while (start > 0 && isWordChar((unsigned char) text[start - 1]))
		start--;
	int end = pos;
	while (end < (int) text.size() && isWordChar((unsigned char) text[end]))
		end++;
	if (start == end) {
		if (startOut)
			*startOut = start;
		if (endOut)
			*endOut = end;
		return "";
	}
	if (startOut)
		*startOut = start;
	if (endOut)
		*endOut = end;
	return text.substr(start, end - start);
}


////////////////////
// Completion / symbols
////////////////////


CompletionContext completionContext(const std::string& text, int cursor) {
	CompletionContext ctx;
	cursor = std::max(0, std::min(cursor, (int) text.size()));
	int start = cursor;
	while (start > 0 && isWordChar((unsigned char) text[start - 1]))
		start--;
	ctx.prefix = text.substr(start, cursor - start);
	ctx.replaceStart = start;
	ctx.replaceEnd = cursor;
	if (start > 0 && text[start - 1] == '.') {
		ctx.afterDot = true;
		int qEnd = start - 1;
		int qStart = qEnd;
		while (qStart > 0 && isWordChar((unsigned char) text[qStart - 1]))
			qStart--;
		ctx.qualifier = text.substr(qStart, qEnd - qStart);
	}
	return ctx;
}


SignatureContext signatureContext(const std::string& text, int cursor) {
	SignatureContext ctx;
	cursor = std::max(0, std::min(cursor, (int) text.size()));
	int parenDepth = 0, bracketDepth = 0, braceDepth = 0;
	int open = -1;
	int limit = std::max(0, cursor - 4000);
	for (int i = cursor - 1; i >= limit; i--) {
		char c = text[i];
		if (c == ')' ) {
			parenDepth++;
		}
		else if (c == ']') {
			bracketDepth++;
		}
		else if (c == '}') {
			braceDepth++;
		}
		else if (c == '(') {
			if (parenDepth == 0 && bracketDepth == 0 && braceDepth == 0) {
				open = i;
				break;
			}
			if (parenDepth > 0)
				parenDepth--;
			else
				break;
		}
		else if (c == '[') {
			if (bracketDepth > 0)
				bracketDepth--;
			else
				break;
		}
		else if (c == '{') {
			if (braceDepth > 0)
				braceDepth--;
			else
				break;
		}
		else if (c == ';' && parenDepth == 0 && bracketDepth == 0 && braceDepth == 0) {
			break;
		}
	}
	if (open < 0)
		return ctx;
	int nameEnd = open;
	while (nameEnd > 0 && std::isspace((unsigned char) text[nameEnd - 1]))
		nameEnd--;
	int nameStart = nameEnd;
	while (nameStart > 0 && isWordChar((unsigned char) text[nameStart - 1]))
		nameStart--;
	if (nameStart == nameEnd)
		return ctx;
	ctx.name = text.substr(nameStart, nameEnd - nameStart);
	if (ctx.name.empty() || std::isdigit((unsigned char) ctx.name[0]))
		return ctx;
	// Count top-level commas between the opening parenthesis and the cursor.
	int depthParen = 0, depthBracket = 0, depthBrace = 0;
	int commas = 0;
	char quote = 0;
	for (int i = open + 1; i < cursor; i++) {
		char c = text[i];
		if (quote) {
			if (c == '\\' && i + 1 < cursor) {
				i++;
				continue;
			}
			if (c == quote)
				quote = 0;
			continue;
		}
		if (c == '"' || c == '\'') {
			quote = c;
			continue;
		}
		if (c == '/' && i + 1 < cursor && text[i + 1] == '/') {
			while (i < cursor && text[i] != '\n')
				i++;
			continue;
		}
		if (c == '(') {
			depthParen++;
		}
		else if (c == ')') {
			if (depthParen > 0)
				depthParen--;
		}
		else if (c == '[') {
			depthBracket++;
		}
		else if (c == ']') {
			if (depthBracket > 0)
				depthBracket--;
		}
		else if (c == '{') {
			depthBrace++;
		}
		else if (c == '}') {
			if (depthBrace > 0)
				depthBrace--;
		}
		else if (c == ',' && depthParen == 0 && depthBracket == 0 && depthBrace == 0) {
			commas++;
		}
	}
	ctx.valid = true;
	ctx.argIndex = commas;
	ctx.openParenPos = open;
	return ctx;
}


CompletionItem makeCompletionItem(const std::string& label, const std::string& detail, const std::string& documentation,
                                  CompletionKind kind, const std::string& insertText) {
	CompletionItem item;
	item.label = label;
	item.insertText = insertText.empty() ? label : insertText;
	item.detail = detail;
	item.documentation = documentation;
	item.kind = kind;
	return item;
}


static int completionKindRank(CompletionKind kind) {
	switch (kind) {
		case CompletionKind::Variable: return 0;
		case CompletionKind::Snippet: return 1;
		case CompletionKind::Method: return 2;
		case CompletionKind::Property: return 3;
		case CompletionKind::Function: return 4;
		case CompletionKind::Type: return 5;
		default: return 6;
	}
}


static std::string lowerCopy(const std::string& s) {
	std::string out = s;
	for (char& c : out)
		c = (char) std::tolower((unsigned char) c);
	return out;
}


void filterCompletionItems(std::vector<CompletionItem>& items, const std::string& prefix) {
	std::string lowerPrefix = lowerCopy(prefix);
	std::vector<CompletionItem> filtered;
	filtered.reserve(items.size());
	for (const CompletionItem& item : items) {
		if (lowerPrefix.empty() || lowerCopy(item.label).compare(0, lowerPrefix.size(), lowerPrefix) == 0)
			filtered.push_back(item);
	}
	std::stable_sort(filtered.begin(), filtered.end(), [](const CompletionItem& a, const CompletionItem& b) {
		int ra = completionKindRank(a.kind), rb = completionKindRank(b.kind);
		if (ra != rb)
			return ra < rb;
		return lowerCopy(a.label) < lowerCopy(b.label);
	});
	// Remove duplicate labels (keep best-ranked occurrence).
	std::vector<CompletionItem> unique;
	for (const CompletionItem& item : filtered) {
		bool duplicate = false;
		for (const CompletionItem& existing : unique) {
			if (existing.label == item.label) {
				duplicate = true;
				break;
			}
		}
		if (!duplicate)
			unique.push_back(item);
	}
	items.swap(unique);
}


static bool isWhitespaceTokenText(const std::string& s) {
	return s.find_first_not_of(" \t") == std::string::npos;
}


static bool isTypeKeyword(const std::string& word) {
	static const std::set<std::string> typeKeywords = {
		"void", "int", "int8", "int16", "int32", "int64", "uint", "uint8", "uint16",
		"uint32", "uint64", "float", "double", "bool", "string", "wstring", "auto",
		"array", "dictionary", "const", "shared",
	};
	return typeKeywords.count(word) > 0 || LineCache::types().count(word) > 0;
}


static bool isTypeToken(const std::string& line, const std::vector<Token>& toks, int index, std::string* wordOut) {
	if (index < 0 || index >= (int) toks.size())
		return false;
	const Token& t = toks[index];
	if (t.kind != TokenKind::Identifier && t.kind != TokenKind::Keyword && t.kind != TokenKind::Type)
		return false;
	std::string w = line.substr(t.start, t.end - t.start);
	if (t.kind == TokenKind::Keyword && !isTypeKeyword(w))
		return false;
	if (t.kind == TokenKind::Type && !isTypeKeyword(w))
		return false;
	if (t.kind == TokenKind::Identifier && (LineCache::keywords().count(w) || builtinNames().count(w)))
		return false;
	if (wordOut)
		*wordOut = w;
	return true;
}


static void skipWhitespace(const std::string& line, const std::vector<Token>& toks, int* index, int dir) {
	int i = *index;
	while (i >= 0 && i < (int) toks.size()) {
		const Token& t = toks[i];
		if (t.kind != TokenKind::Plain || !isWhitespaceTokenText(line.substr(t.start, t.end - t.start)))
			break;
		i += dir;
	}
	*index = i;
}


std::vector<SymbolInfo> collectSymbols(const std::string& text) {
	std::vector<SymbolInfo> symbols;
	LineCache cache;
	cache.build(text);
	std::set<std::pair<std::string, int>> seen;
	auto add = [&](const std::string& name, const std::string& kind, int line) {
		auto key = std::make_pair(name + ":" + kind, line);
		if (seen.insert(key).second)
			symbols.push_back(SymbolInfo{name, kind, line});
	};
	for (int li = 0; li < cache.lineCount(); li++) {
		const std::string& line = cache.line(li);
		const std::vector<Token>& toks = cache.lineTokens(li);
		for (int j = 0; j < (int) toks.size(); j++) {
			const Token& tok = toks[j];
			if (tok.kind == TokenKind::Comment || tok.kind == TokenKind::String)
				continue;
			std::string word = line.substr(tok.start, tok.end - tok.start);
			if (tok.kind == TokenKind::Keyword &&
			    (word == "class" || word == "namespace" || word == "interface" || word == "enum" || word == "mixin")) {
				int k = j + 1;
				skipWhitespace(line, toks, &k, 1);
				if (k < (int) toks.size() && toks[k].kind == TokenKind::Identifier) {
					std::string name = line.substr(toks[k].start, toks[k].end - toks[k].start);
					if (!isWhitespaceTokenText(name))
						add(name, "type", li + 1);
				}
				continue;
			}
			if (tok.kind != TokenKind::Identifier)
				continue;
			if (isWhitespaceTokenText(word))
				continue;
			if (LineCache::keywords().count(word) || LineCache::types().count(word) || builtinNames().count(word))
				continue;
			// Find the type immediately before the name (skipping @ / & sigils).
			int prev = j - 1;
			skipWhitespace(line, toks, &prev, -1);
			if (prev < 0)
				continue;
			std::string prevText = line.substr(toks[prev].start, toks[prev].end - toks[prev].start);
			if (prevText == "@" || prevText == "&" || prevText == "+" || prevText == "-") {
				prev--;
				skipWhitespace(line, toks, &prev, -1);
			}
			if (!isTypeToken(line, toks, prev, NULL))
				continue;
			int next = j + 1;
			skipWhitespace(line, toks, &next, 1);
			bool isFunction = false;
			if (next < (int) toks.size()) {
				std::string nextText = line.substr(toks[next].start, toks[next].end - toks[next].start);
				isFunction = (!nextText.empty() && nextText[0] == '(');
			}
			add(word, isFunction ? "function" : "variable", li + 1);
		}
	}
	return symbols;
}


static bool isValidIdentifier(const std::string& name) {
	if (name.empty())
		return false;
	if (!isIdentifierStart((unsigned char) name[0]))
		return false;
	for (size_t i = 1; i < name.size(); i++) {
		if (!isIdentifierChar((unsigned char) name[i]))
			return false;
	}
	return true;
}


std::string renameIdentifierText(const std::string& text, const std::string& oldName, const std::string& newName, int* countOut) {
	if (countOut)
		*countOut = 0;
	if (!isValidIdentifier(oldName) || !isValidIdentifier(newName) || oldName == newName)
		return text;
	LineCache cache;
	cache.build(text);
	std::vector<std::pair<int, int>> ranges;
	for (int li = 0; li < cache.lineCount(); li++) {
		const std::string& line = cache.line(li);
		for (const Token& tok : cache.lineTokens(li)) {
			if (tok.kind != TokenKind::Identifier)
				continue;
			int len = tok.end - tok.start;
			if (len != (int) oldName.size())
				continue;
			if (line.compare(tok.start, len, oldName) != 0)
				continue;
			ranges.push_back({cache.lineStart(li) + tok.start, cache.lineStart(li) + tok.end});
		}
	}
	if (ranges.empty())
		return text;
	std::string out;
	size_t last = 0;
	for (const auto& r : ranges) {
		out.append(text, last, (size_t) r.first - last);
		out += newName;
		last = (size_t) r.second;
	}
	out.append(text, last, std::string::npos);
	if (countOut)
		*countOut = (int) ranges.size();
	return out;
}


std::string inferVariableType(const std::string& text, const std::string& name) {
	if (name.empty())
		return "";
	LineCache cache;
	cache.build(text);
	for (int li = 0; li < cache.lineCount(); li++) {
		const std::string& line = cache.line(li);
		const std::vector<Token>& toks = cache.lineTokens(li);
		for (int j = 0; j < (int) toks.size(); j++) {
			const Token& tok = toks[j];
			if (tok.kind != TokenKind::Identifier)
				continue;
			if (line.compare(tok.start, tok.end - tok.start, name) != 0)
				continue;
			int prev = j - 1;
			skipWhitespace(line, toks, &prev, -1);
			if (prev < 0)
				continue;
			std::string prevText = line.substr(toks[prev].start, toks[prev].end - toks[prev].start);
			if (prevText == "@" || prevText == "&") {
				prev--;
				skipWhitespace(line, toks, &prev, -1);
			}
			std::string typeWord;
			if (isTypeToken(line, toks, prev, &typeWord))
				return typeWord;
		}
	}
	return "";
}


} // namespace editor
} // namespace app
} // namespace rack
