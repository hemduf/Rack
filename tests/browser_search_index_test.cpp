#include "BrowserSearchIndex.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace rack::app::browser;

static int failures = 0;

static void expect(bool condition, const char* message) {
	if (!condition) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		failures++;
	}
}

static std::string fields[SEARCH_FIELD_COUNT];

static void setEntry(SearchIndex& idx, uint32_t id, const char* brand, const char* plugin, const char* name,
                     const char* desc, const char* tags, const char* keywords) {
	fields[SEARCH_FIELD_BRAND] = brand;
	fields[SEARCH_FIELD_PLUGIN] = plugin;
	fields[SEARCH_FIELD_NAME] = name;
	fields[SEARCH_FIELD_DESCRIPTION] = desc;
	fields[SEARCH_FIELD_TAGS] = tags;
	fields[SEARCH_FIELD_KEYWORDS] = keywords;
	idx.setEntry(id, fields);
}

static void searchIds(const SearchIndex& idx, const char* query, std::vector<SearchHit>* hits) {
	std::string q(query);
	idx.search(q, hits);
}

static std::string formatInt(const char* fmt, int value) {
	char buffer[64];
	std::snprintf(buffer, sizeof(buffer), fmt, value);
	return std::string(buffer);
}

static bool containsId(const std::vector<SearchHit>& hits, uint32_t id) {
	for (const SearchHit& h : hits) {
		if (h.id == id)
			return true;
	}
	return false;
}

static int indexOfId(const std::vector<SearchHit>& hits, uint32_t id) {
	for (size_t i = 0; i < hits.size(); i++) {
		if (hits[i].id == id)
			return static_cast<int>(i);
	}
	return -1;
}

int main() {
	// UTF-8 normalization and tokenization.
	expect(SearchIndex::normalizeForTest("Fréquente") == "frequente", "accent folding and lowercase");
	expect(SearchIndex::normalizeForTest("  DRIFT-1  ") == "drift 1", "punctuation splits tokens");
	expect(SearchIndex::normalizeForTest("ベース") == "ベ ー ス", "CJK/kana split per codepoint");
	expect(SearchIndex::normalizeForTest("Łódź") == "lodz", "Latin Extended-A folds to ASCII");
	expect(SearchIndex::normalizeForTest("Привет") == "привет", "Cyrillic uppercase folds to lowercase");
	expect(SearchIndex::normalizeForTest("ΑΒΓ") == "αβγ", "Greek uppercase folds to lowercase");
	expect(SearchIndex::normalizeForTest("") == "", "empty normalization");

	SearchIndex idx;
	idx.beginBatch(8, 128);
	setEntry(idx, 0, "SignalFunctionSet", "Signal Function Set", "Drift",
		"Four phase-shifted LFO with chaos", "Oscillator Random", "wobble, basse fréquente, ベース");
	setEntry(idx, 1, "SignalFunctionSet", "Signal Function Set", "GSX",
		"Dual sample player", "Sampler", "");
	setEntry(idx, 2, "Boutique", "Boutique", "Filtre",
		"Low pass filter with resonance", "Filter", "");
	setEntry(idx, 3, "MindMeld Modular", "MindMeld Modular", "ShapeMaster",
		"Multi-stage envelope generator with shape", "Envelope Function generator", "");
	setEntry(idx, 4, "Boutique", "Boutique", "Delay",
		"Tape delay with wobble modulation", "Delay", "");
	setEntry(idx, 5, "SignalFunctionSet", "Signal Function Set", "Fugue",
		"Dual sample looper polyphonic", "Sampler Sequencer", "");
	setEntry(idx, 6, "Boutique", "Boutique", "Tape Echo",
		"delay delay delay", "Delay", "");
	setEntry(idx, 7, "Boutique", "Boutique", "ベース",
		"Bass tone generator", "Oscillator", "");
	idx.endBatch();

	std::vector<SearchHit> hits;
	hits.reserve(32);

	// Exact name and field priority.
	searchIds(idx, "drift", &hits);
	expect(!hits.empty() && hits[0].id == 0, "exact module name ranks first");
	searchIds(idx, "delay", &hits);
	expect(!hits.empty() && hits[0].id == 4, "name field outranks description repetition");
	expect(indexOfId(hits, 6) > indexOfId(hits, 4), "repeated description still ranks below name");

	// Prefix matching via sorted vocabulary.
	searchIds(idx, "sha", &hits);
	expect(!hits.empty() && hits[0].id == 3, "prefix matches ShapeMaster");
	searchIds(idx, "shape master", &hits);
	expect(!hits.empty() && hits[0].id == 3, "compound name split query matches ShapeMaster");
	searchIds(idx, "envel", &hits);
	expect(containsId(hits, 3), "prefix matches envelope");
	searchIds(idx, "sequenc", &hits);
	expect(containsId(hits, 5), "prefix matches sequencer tag");

	// Custom keyword exact table and boost.
	searchIds(idx, "wobble", &hits);
	expect(!hits.empty() && hits[0].id == 0, "exact custom keyword ranks above description mention");
	expect(containsId(hits, 4), "description mention still matches");
	searchIds(idx, "basse frequente", &hits);
	expect(hits.size() == 1 && hits[0].id == 0, "accent-folded multi-token keyword match");
	searchIds(idx, "obb", &hits);
	expect(containsId(hits, 0), "substring keyword fragment matches wobble");
	searchIds(idx, "équ", &hits);
	expect(containsId(hits, 0), "accent-folded keyword substring matches");
	searchIds(idx, "FREQUENTE", &hits);
	expect(hits.size() == 1 && hits[0].id == 0, "uppercase accent query matches folded keyword");

	// Non-ASCII keyword/name matching.
	searchIds(idx, "ベース", &hits);
	expect(containsId(hits, 0), "CJK keyword matches custom keyword");
	expect(containsId(hits, 7), "CJK module name matches");
	expect(!hits.empty() && hits[0].id == 0, "exact custom keyword outranks CJK name match");

	// Multi-token coverage requires all tokens.
	searchIds(idx, "dual sample", &hits);
	expect(containsId(hits, 1) && containsId(hits, 5), "multi-token matches entries with both words");
	expect(!containsId(hits, 0) && !containsId(hits, 3), "multi-token excludes partial matches");
	searchIds(idx, "dual sample looper", &hits);
	expect(hits.size() == 1 && hits[0].id == 5, "three-token coverage narrows to Fugue");

	// Typo tolerance (trigram candidates and transposition fallback).
	searchIds(idx, "drfit", &hits);
	expect(containsId(hits, 0), "transposition typo matches Drift");
	searchIds(idx, "woble", &hits);
	expect(containsId(hits, 0) && containsId(hits, 4), "deletion typo matches wobble");
	searchIds(idx, "sequencr", &hits);
	expect(containsId(hits, 5), "missing-letter typo matches sequencer");

	// Empty / punctuation queries.
	searchIds(idx, "", &hits);
	expect(hits.empty(), "empty query returns no hits");
	searchIds(idx, "   --- ", &hits);
	expect(hits.empty(), "punctuation-only query returns no hits");

	// Golden reference query set (parity baseline for the mini corpus).
	struct ReferenceQuery {
		const char* query;
		uint32_t expectedTop;
	};
	const ReferenceQuery references[] = {
		{"drift", 0},
		{"sha", 3},
		{"shape", 3},
		{"filter", 2},
		{"filtre", 2},
		{"wobble", 0},
		{"generator", 3},
		{"tone", 7},
		{"tape", 6},
		{"bass", 0},
		{"sampler", 1},
		{"looper", 5},
		{"delay", 4},
	};
	for (const ReferenceQuery& ref : references) {
		searchIds(idx, ref.query, &hits);
		if (hits.empty() || hits[0].id != ref.expectedTop) {
			std::fprintf(stderr, "FAIL reference query \"%s\": top=%u expected=%u\n",
				ref.query, hits.empty() ? 999999u : hits[0].id, ref.expectedTop);
			failures++;
		}
	}


	// Incremental keyword update (no full rebuild).
	expect(idx.updateField(1, SEARCH_FIELD_KEYWORDS, "bassline, 低音"), "keyword field update succeeds");
	searchIds(idx, "bassline", &hits);
	expect(containsId(hits, 1), "updated keyword becomes searchable");
	searchIds(idx, "低音", &hits);
	expect(containsId(hits, 1), "updated CJK keyword becomes searchable");
	expect(idx.updateField(1, SEARCH_FIELD_KEYWORDS, "otheralias"), "second keyword update succeeds");
	searchIds(idx, "bassline", &hits);
	expect(!containsId(hits, 1), "removed keyword no longer matches");
	searchIds(idx, "otheralias", &hits);
	expect(containsId(hits, 1), "replacement keyword matches");

	// Incremental tag/language update.
	setEntry(idx, 3, "MindMeld Modular", "MindMeld Modular", "ShapeMaster",
		"Multi-stage envelope generator with shape", "Envelope Function generator", "");
	expect(idx.updateField(3, SEARCH_FIELD_TAGS, "EtiquetaUnica"), "tag field update succeeds");
	searchIds(idx, "etiquetaunica", &hits);
	expect(hits.size() == 1 && hits[0].id == 3, "updated tag matches");
	searchIds(idx, "function", &hits);
	expect(!containsId(hits, 3), "old tag token removed from postings");

	// Add new entry after build without rebuilding everything.
	setEntry(idx, 20, "NewBrand", "NewPlugin", "Nouveau", "Brand new module with tokx", "Utility", "aliasx");
	searchIds(idx, "tokx", &hits);
	expect(hits.size() == 1 && hits[0].id == 20, "new entry is searchable after build");
	searchIds(idx, "aliasx", &hits);
	expect(hits.size() == 1 && hits[0].id == 20, "new entry keyword is searchable");

	// Unicode case fold and CJK punctuation tokenization.
	setEntry(idx, 21, "BrandCyr", "PluginCyr", "Привет", "Polish Łódź synth", "Ключ", "");
	searchIds(idx, "привет", &hits);
	expect(hits.size() == 1 && hits[0].id == 21, "Cyrillic uppercase module matches lowercase query");
	searchIds(idx, "ключ", &hits);
	expect(hits.size() == 1 && hits[0].id == 21, "Cyrillic uppercase keyword folds");
	searchIds(idx, "lodz", &hits);
	expect(containsId(hits, 21), "Latin Extended-A folded to ASCII");

	// Repeated keyword updates should compact dead vocabulary instead of leaking.
	for (int i = 0; i < 200; i++) {
		idx.updateField(1, SEARCH_FIELD_KEYWORDS, formatInt("aliascompact%d", i));
	}
	searchIds(idx, "aliascompact199", &hits);
	expect(hits.size() == 1 && hits[0].id == 1, "latest incremental keyword matches after compaction");
	searchIds(idx, "aliascompact0", &hits);
	expect(!containsId(hits, 1), "old incremental keyword removed after compaction");
	SearchIndexStats liveStats = idx.stats();
	expect(liveStats.terms < 200, "dead vocabulary terms are compacted");

	// Removing an entry also clears its exact keyword table entries.
	setEntry(idx, 22, "TempBrand", "TempPlugin", "Temporary", "temporary module", "Utility", "ephemeralkeyword");
	searchIds(idx, "ephemeralkeyword", &hits);
	expect(hits.size() == 1 && hits[0].id == 22, "temporary keyword matches before removal");
	expect(idx.removeEntry(22), "temporary entry removed");
	searchIds(idx, "ephemeralkeyword", &hits);
	expect(hits.empty(), "removed entry's exact keyword no longer matches");

	// Remove entry (plugin removal simulation).
	expect(idx.hasEntry(5), "entry exists before removal");
	expect(idx.removeEntry(5), "removeEntry reports success");
	expect(!idx.hasEntry(5), "entry absent after removal");
	expect(idx.entryCount() == 9, "entry count decremented after removal");
	searchIds(idx, "fugue", &hits);
	expect(!containsId(hits, 5), "removed entry disappears from results");

	SearchIndexStats stats = idx.stats();
	expect(stats.entries == 9, "stats report active entries");
	expect(stats.postings > 0 && stats.terms > 0, "stats report postings and terms");

	// Broad prefix queries must not truncate matches after an arbitrary term cap.
	{
		SearchIndex wide;
		wide.beginBatch(130, 512);
		for (int i = 0; i < 130; i++) {
			std::string unique = formatInt("prefcommon%03d", i);
			setEntry(wide, static_cast<uint32_t>(i), "Brand", "Plugin", unique.c_str(), "common prefix module", "Utility", "");
		}
		wide.endBatch();
		searchIds(wide, "pref", &hits);
		expect(hits.size() == 130, "broad prefix returns all matching entries beyond 96 terms");
	}

	if (failures > 0) {
		std::fprintf(stderr, "%d browser search index test(s) failed\n", failures);
		return 1;
	}
	std::printf("browser search index tests passed\n");
	return 0;
}
