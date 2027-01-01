#include "BrowserSearchIndex.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <new>
#include <string>
#include <vector>

using namespace rack::app::browser;

// Global allocation counter for the zero-allocation steady-state assertion.
static bool gCountAllocations = false;
static size_t gAllocationCount = 0;

void* operator new(size_t size) {
	if (gCountAllocations)
		gAllocationCount++;
	void* p = std::malloc(size ? size : 1);
	if (!p)
		throw std::bad_alloc();
	return p;
}

void* operator new[](size_t size) {
	if (gCountAllocations)
		gAllocationCount++;
	void* p = std::malloc(size ? size : 1);
	if (!p)
		throw std::bad_alloc();
	return p;
}

void operator delete(void* p) noexcept {
	std::free(p);
}

void operator delete[](void* p) noexcept {
	std::free(p);
}

static int failures = 0;

static void check(bool condition, const char* message) {
	if (!condition) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		failures++;
	}
}

struct CorpusEntry {
	std::string brand;
	std::string plugin;
	std::string slug;
	std::string name;
	std::string description;
	std::string tags;
	std::string keywords;
};

static std::vector<std::string> splitTabs(const std::string& line) {
	std::vector<std::string> cols;
	size_t start = 0;
	while (true) {
		size_t tab = line.find('\t', start);
		if (tab == std::string::npos) {
			cols.push_back(line.substr(start));
			break;
		}
		cols.push_back(line.substr(start, tab - start));
		start = tab + 1;
	}
	while (cols.size() < 7)
		cols.push_back("");
	return cols;
}

static bool loadCorpus(const char* path, std::vector<CorpusEntry>* entries) {
	std::ifstream in(path);
	if (!in)
		return false;
	std::string line;
	while (std::getline(in, line)) {
		if (line.empty())
			continue;
		std::vector<std::string> cols = splitTabs(line);
		CorpusEntry e;
		e.brand = cols[0];
		e.plugin = cols[1];
		e.slug = cols[2];
		e.name = cols[3];
		e.description = cols[4];
		e.tags = cols[5];
		e.keywords = cols[6];
		entries->push_back(e);
	}
	return true;
}

static double percentile(std::vector<double> values, double p) {
	if (values.empty())
		return 0.0;
	std::sort(values.begin(), values.end());
	size_t index = static_cast<size_t>(std::ceil(p * values.size())) - 1;
	if (index >= values.size())
		index = values.size() - 1;
	return values[index];
}

int main(int argc, char** argv) {
	const char* corpusPath = argc > 1 ? argv[1] : "tests/data/browser_models.tsv";
	std::vector<CorpusEntry> entries;
	if (!loadCorpus(corpusPath, &entries)) {
		std::fprintf(stderr, "Could not load corpus %s\n", corpusPath);
		return 2;
	}
	check(entries.size() >= 4700, "real corpus contains ~4760 models");

	SearchIndex index;
	std::string fields[SEARCH_FIELD_COUNT];

	auto buildStart = std::chrono::steady_clock::now();
	index.beginBatch(entries.size(), 32768);
	for (size_t i = 0; i < entries.size(); i++) {
		const CorpusEntry& e = entries[i];
		fields[SEARCH_FIELD_BRAND] = e.brand;
		fields[SEARCH_FIELD_PLUGIN] = e.plugin;
		fields[SEARCH_FIELD_NAME] = e.name;
		fields[SEARCH_FIELD_DESCRIPTION] = e.description;
		fields[SEARCH_FIELD_TAGS] = e.tags;
		fields[SEARCH_FIELD_KEYWORDS] = e.keywords;
		index.setEntry(static_cast<uint32_t>(i), fields);
	}
	index.endBatch();
	auto buildEnd = std::chrono::steady_clock::now();
	double buildMs = std::chrono::duration<double, std::milli>(buildEnd - buildStart).count();

	SearchIndexStats stats = index.stats();
	double memoryMB = static_cast<double>(stats.memoryBytes) / (1024.0 * 1024.0);

	std::printf("corpus: %zu models\n", entries.size());
	std::printf("cold build: %.2f ms (threshold < 35 ms; hard budget < 50 ms)\n", buildMs);
	std::printf("index: entries=%u terms=%u postings=%llu occurrences=%llu trigramKeys=%llu trigramRefs=%llu keywordTerms=%llu\n",
		stats.entries, stats.terms, static_cast<unsigned long long>(stats.postings),
		static_cast<unsigned long long>(stats.occurrences),
		static_cast<unsigned long long>(stats.trigramKeys),
		static_cast<unsigned long long>(stats.trigramRefs),
		static_cast<unsigned long long>(stats.keywordTerms));
	std::printf("memory: %.2f MB (budget < 7 MB; hard cap 8 MB)\n", memoryMB);

	const char* queryStrings[] = {
		"vco", "sequencer", "dual sample", "wobble", "reverb", "delay", "clock divider",
		"low pass filter", "shape master", "random", "sampler", "envelope", "octave",
		"polyphonic", "osc", "filt", "drfit", "sequencr", "woble", "generator",
		"a", "pol", "dual sample polyphonic sequencer envelope generator filter delay reverb random lfo clock",
	};
	const size_t queryCount = sizeof(queryStrings) / sizeof(queryStrings[0]);
	std::vector<std::string> queries;
	queries.reserve(queryCount + 1);
	for (size_t i = 0; i < queryCount; i++)
		queries.push_back(queryStrings[i]);
	// Long pasted query (> 2048 bytes, > 256 tokens) must stay allocation-free too.
	std::string longQuery;
	longQuery.reserve(3600);
	for (int i = 0; i < 300; i++)
		longQuery += "sequencer ";
	queries.push_back(longQuery);

	// Warm-up: tokenize longest query and reserve result capacity once.
	std::vector<SearchHit> hits;
	hits.reserve(entries.size());
	for (size_t i = 0; i < queries.size(); i++)
		index.search(queries[i], &hits);

	std::vector<double> allTimes;
	allTimes.reserve(queries.size() * 40);
	size_t zeroAllocFailures = 0;
	size_t totalHits = 0;
	const int iterations = 40;
	for (size_t qi = 0; qi < queries.size(); qi++) {
		std::vector<double> times;
		times.reserve(iterations);
		for (int it = 0; it < iterations; it++) {
			std::string q = queries[qi];
			gAllocationCount = 0;
			gCountAllocations = true;
			auto t0 = std::chrono::steady_clock::now();
			index.search(q, &hits);
			auto t1 = std::chrono::steady_clock::now();
			gCountAllocations = false;
			if (gAllocationCount != 0)
				zeroAllocFailures++;
			double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
			times.push_back(ms);
			allTimes.push_back(ms);
			totalHits += hits.size();
		}
		double p50 = percentile(times, 0.50);
		double p99 = percentile(times, 0.99);
		const char* label = qi < queryCount ? queryStrings[qi] : "long-pasted-query";
		std::printf("  %-16s hits=%4zu p50=%.4f ms p99=%.4f ms\n", label, hits.size(), p50, p99);
	}

	double p50 = percentile(allTimes, 0.50);
	double p95 = percentile(allTimes, 0.95);
	double p99 = percentile(allTimes, 0.99);
	double maxMs = percentile(allTimes, 1.0);
	double avg = 0.0;
	for (double t : allTimes)
		avg += t;
	avg /= allTimes.size();
	std::printf("search (%d queries x %d iters): avg=%.4f ms p50=%.4f ms p95=%.4f ms p99=%.4f ms max=%.4f ms\n",
		static_cast<int>(queries.size()), iterations, avg, p50, p95, p99, maxMs);
	std::printf("allocations during search: %zu (budget 0)\n", zeroAllocFailures);
	std::printf("total hits counted: %zu\n", totalHits);

	check(buildMs < 35.0, "cold build under 35 ms (hard budget 50 ms)");
	check(memoryMB < 7.0, "index memory under 7 MB (hard cap 8 MB)");
	check(p99 <= 0.5, "search p99 <= 0.5 ms (hard budget 2 ms)");
	check(maxMs <= 1.0, "search worst case <= 1 ms (hard budget 5 ms)");
	check(zeroAllocFailures == 0, "steady-state search performs zero allocations including long query");
	{
		std::string compound("shape master");
		index.search(compound, &hits);
		check(!hits.empty() && hits[0].id < entries.size() && entries[hits[0].id].name == "ShapeMaster",
			"compound query 'shape master' resolves ShapeMaster");
	}

	// Reference query results on the real corpus (used as parity/sanity baseline).
	struct ExpectedTop {
		const char* query;
		const char* name;
	};
	const ExpectedTop reference[] = {
		{"shapemaster", "ShapeMaster"},
		{"metafugue", "MetaFugue"},
		{"fugue", "Fugue"},
	};
	for (const ExpectedTop& ref : reference) {
		std::string q(ref.query);
		index.search(q, &hits);
		std::string topName;
		if (!hits.empty()) {
			uint32_t id = hits[0].id;
			if (id < entries.size())
				topName = entries[id].name;
		}
		std::printf("  reference %-14s -> top=%s hits=%zu\n", ref.query, topName.empty() ? "(none)" : topName.c_str(), hits.size());
		check(topName == ref.name, "reference query top result matches expected module");
	}

	if (failures > 0) {
		std::fprintf(stderr, "%d browser search bench check(s) failed\n", failures);
		return 1;
	}
	std::printf("browser search bench passed\n");
	return 0;
}
