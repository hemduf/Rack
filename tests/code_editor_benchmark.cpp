#include <app/CodeEditorModel.hpp>

#include <chrono>
#include <cstdio>
#include <string>


using namespace rack::app::editor;


static double msSince(std::chrono::steady_clock::time_point start) {
	return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}


int main() {
	std::string source;
	source.reserve(300000);
	for (int i = 0; i < 5000; i++) {
		source += "void f" + std::to_string(i) + "(double dt) {\n";
		source += "  int count = 0; // comment " + std::to_string(i) + "\n";
		source += "  string label = \"value\";\n";
		source += "  /* block comment */ count += " + std::to_string(i) + ";\n";
		source += "}\n";
	}
	auto t0 = std::chrono::steady_clock::now();
	LineCache cache;
	cache.build(source);
	double cacheMs = msSince(t0);
	int lines = cache.lineCount();
	int tokens = 0;
	for (int i = 0; i < lines; i++)
		tokens += (int) cache.lineTokens(i).size();

	t0 = std::chrono::steady_clock::now();
	SearchOptions opts;
	std::vector<TextMatch> matches = findMatches(source, "count", opts);
	double findMs = msSince(t0);

	t0 = std::chrono::steady_clock::now();
	std::vector<SymbolInfo> symbols = collectSymbols(source);
	double symbolsMs = msSince(t0);

	t0 = std::chrono::steady_clock::now();
	std::string formatted = formatScriptText(source, 2);
	double formatMs = msSince(t0);

	t0 = std::chrono::steady_clock::now();
	int replaced = 0;
	std::string replacedText = replaceAllMatches(source, "count", "total", opts, &replaced);
	double replaceMs = msSince(t0);
	(void) formatted;
	(void) replacedText;

	std::printf("lines=%d tokens=%d matches=%d symbols=%d replaced=%d\n",
		lines, tokens, (int) matches.size(), (int) symbols.size(), replaced);
	std::printf("LineCache.build=%.2fms findMatches=%.2fms collectSymbols=%.2fms format=%.2fms replaceAll=%.2fms\n",
		cacheMs, findMs, symbolsMs, formatMs, replaceMs);

	bool ok = lines == 25001 && tokens >= 200000 && matches.size() == 10000 &&
	          symbols.size() >= 10000 && cacheMs < 2000.0 && formatMs < 3000.0;
	if (!ok) {
		std::fprintf(stderr, "benchmark sanity check failed\n");
		return 1;
	}
	std::printf("code editor model benchmark passed\n");
	return 0;
}
