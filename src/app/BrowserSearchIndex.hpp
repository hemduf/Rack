#pragma once
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>


namespace rack {
namespace app {
namespace browser {


/** Fields indexed for each module, ordered by default scoring priority. */
enum SearchField {
	SEARCH_FIELD_BRAND = 0,
	SEARCH_FIELD_PLUGIN = 1,
	SEARCH_FIELD_NAME = 2,
	SEARCH_FIELD_DESCRIPTION = 3,
	SEARCH_FIELD_TAGS = 4,
	SEARCH_FIELD_KEYWORDS = 5,
	SEARCH_FIELD_COUNT = 6,
};


struct SearchHit {
	uint32_t id = 0;
	uint32_t slot = 0;
	float score = 0.f;
};


struct SearchIndexStats {
	uint32_t entries = 0;
	uint32_t terms = 0;
	uint64_t postings = 0;
	uint64_t occurrences = 0;
	uint64_t memoryBytes = 0;
	uint64_t trigramKeys = 0;
	uint64_t trigramRefs = 0;
	uint64_t keywordTerms = 0;
};


/** Pure in-memory search index for the module browser.

Design:
- entries are flat (one vector of Entry, dead slots are never reused during a session)
- token strings live in a sorted vocabulary; postings are indexed by stable termId
- postings store (entry slot, field, term frequency, first token position)
- prefix queries binary-search the sorted vocabulary
- a trigram map narrows typo candidates before bounded edit distance
- an exact keyword table maps normalized keyword termIds to entry slots
- UTF-8 tokenizer folds common Latin accents to ASCII and splits CJK/kana/hangul
  into per-codepoint tokens so non-ASCII keywords remain searchable

Search hot path is allocation-free once scratch buffers have warmed up.
Not thread-safe: search() mutates reusable scratch buffers and must be called
from the UI thread (or externally synchronized).
*/
class SearchIndex {
public:
	SearchIndex();
	~SearchIndex();

	void clear();

	/** Reserve capacity before a bulk build. */
	void beginBatch(size_t expectedEntries = 0, size_t expectedTerms = 16384);
	/** Sorts vocabulary and builds the trigram index after a bulk build. */
	void endBatch();

	/** Adds or replaces an entry's fields. */
	void setEntry(uint32_t id, const std::string* fields);
	/** Incrementally updates a single field (keywords, tags, etc.) without rebuilding. */
	bool updateField(uint32_t id, SearchField field, const std::string& text);
	/** Removes an entry and its postings (plugin/model removal). */
	bool removeEntry(uint32_t id);
	bool hasEntry(uint32_t id) const;
	size_t entryCount() const;

	/** Searches entries. Results are sorted by score descending then slot ascending.
	`out` should be reserved by the caller for steady-state zero allocations.
	Query text is bounded to the 2048-byte scratch buffer and 256 tokens. */
	void search(const std::string& query, std::vector<SearchHit>* out) const;

	SearchIndexStats stats() const;

	/** Returns the normalized ASCII-folded/tokenized string (debug, tests, fixtures). */
	static std::string normalizeForTest(const std::string& text);

private:
	struct Posting {
		uint32_t entry = 0;
		uint32_t position = 0;
		uint16_t tf = 1;
		uint8_t field = 0;
		uint8_t pad = 0;
	};

	struct EntryToken {
		uint32_t termId = 0;
		uint32_t position = 0;
		uint16_t tf = 1;
		uint8_t field = 0;
		uint8_t pad = 0;
	};

	struct Entry {
		uint32_t id = 0;
		bool alive = false;
		uint16_t fieldTokenCount[SEARCH_FIELD_COUNT] = {};
		std::vector<EntryToken> tokens;
	};

	struct TokenSpan {
		uint32_t offset = 0;
		uint32_t length = 0;
	};

	// Construction / mutation helpers
	uint32_t createSlot(uint32_t id);
	void removeSlotTokens(uint32_t slot, int onlyField = -1);
	void addFieldTokens(uint32_t slot, int field, const std::string& text);
	void addPosting(uint32_t termId, const Posting& p, bool appendedInOrder);
	void removePosting(uint32_t termId, uint32_t slot, uint8_t field);
	uint32_t getOrCreateTerm(const char* text, size_t length);
	int findTermId(const char* text, size_t length) const;
	uint32_t lowerBoundTerm(const char* text, size_t length) const;
	void indexTermTrigrams(uint32_t termId, const std::string& text);
	void addKeywordExact(uint32_t termId, uint32_t slot);
	void removeKeywordExact(uint32_t termId, uint32_t slot);
	void finishBuild();

	// Tokenization / normalization
	void tokenizeInto(const std::string& input, std::string* buffer, std::vector<TokenSpan>* spans) const;
	static void appendNormalizedToken(const std::string& input, size_t begin, size_t end, std::string* buffer);
	static uint32_t decodeUtf8(const std::string& s, size_t* index);
	static bool foldCodepoint(uint32_t cp, char* out, size_t* outLength);
	static bool isCjk(uint32_t cp);

	// Search helpers
	void prepareSearchScratch() const;
	void applyPostings(uint32_t termId, float quality, uint32_t stamp) const;
	void updateTokenBest(uint32_t slot, float score, uint32_t stamp) const;
	bool findKeywordExact(uint32_t termId, const std::vector<uint32_t>** slots) const;
	static int boundedEditDistance(const char* a, size_t aLen, const char* b, size_t bLen, int maxDistance);

	struct TypoRank {
		int dist = 0;
		int overlap = 0;
		int lenDiff = 0;
		uint32_t termId = 0;
	};

	void compactTerms();
	void maybeCompactTerms();

	std::vector<Entry> entries_;
	std::unordered_map<uint32_t, uint32_t> idToSlot_;
	std::vector<uint32_t> vocab_; // termIds sorted by termText_[termId] after finishBuild()
	std::vector<std::string> termText_; // indexed by termId (stable across vocab reorders)
	std::vector<uint64_t> termMask_; // letter-presence bitmask per termId (typo fallback filter)
	std::vector<uint8_t> termLive_; // posting list non-empty / live vocabulary term
	std::vector<std::vector<Posting>> postings_; // indexed by termId
	std::unordered_map<std::string, uint32_t> termIdMap_; // only during batch build
	std::unordered_map<uint32_t, std::vector<uint32_t>> trigramTerms_;
	std::unordered_map<uint32_t, std::vector<uint32_t>> keywordExact_; // termId -> slots

	uint32_t activeEntries_ = 0;
	uint32_t deadTermCount_ = 0;
	bool batching_ = false;
	bool vocabSorted_ = true;

	// Build-time scratch
	mutable std::string fieldBuffer_;
	mutable std::vector<TokenSpan> fieldSpans_;
	mutable std::string tokenScratch_;
	mutable std::vector<EntryToken> fieldAgg_;

	// Search-time scratch (mutable for const search())
	mutable std::string normalizedQuery_;
	mutable std::vector<TokenSpan> querySpans_;
	mutable std::vector<float> tokenBest_;
	mutable std::vector<uint32_t> tokenStamp_;
	mutable std::vector<uint32_t> tokenTouched_;
	mutable std::vector<float> entryScore_;
	mutable std::vector<uint32_t> entryCovered_;
	mutable std::vector<uint32_t> entryStamp_;
	mutable std::vector<uint32_t> touchedEntries_;
	mutable uint32_t stampCounter_ = 0;
	mutable uint32_t queryStampCounter_ = 0;
	mutable std::vector<uint32_t> trigramMark_;
	mutable std::vector<uint32_t> trigramStamp_;
	mutable std::vector<uint32_t> typoTermIds_;
	mutable std::vector<TypoRank> typoRanked_;
	mutable uint32_t trigramStampCounter_ = 0;
};


} // namespace browser
} // namespace app
} // namespace rack
