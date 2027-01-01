#include "BrowserSearchIndex.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>


namespace rack {
namespace app {
namespace browser {


namespace {


static const float kFieldWeights[SEARCH_FIELD_COUNT] = {
	4.6f, // brand
	3.8f, // plugin
	7.2f, // module name
	1.15f, // description
	3.2f, // tags
	8.0f, // custom keywords
};


static uint64_t byteMask(const char* text, size_t length) {
	uint64_t mask = 0;
	for (size_t i = 0; i < length; i++) {
		unsigned char c = static_cast<unsigned char>(text[i]);
		if (c < 64)
			mask |= 1ull << (c & 63);
	}
	return mask;
}


static bool postingLess(const SearchHit& a, const SearchHit& b) {
	if (a.score != b.score)
		return a.score > b.score;
	return a.slot < b.slot;
}


} // namespace


SearchIndex::SearchIndex() {
	normalizedQuery_.reserve(2048);
	querySpans_.reserve(256);
	fieldBuffer_.reserve(256);
	fieldSpans_.reserve(32);
	fieldAgg_.reserve(16);
	tokenScratch_.reserve(64);
	trigramMark_.reserve(1024);
	trigramStamp_.reserve(1024);
	typoTermIds_.reserve(512);
	typoRanked_.reserve(512);
}


SearchIndex::~SearchIndex() {}


void SearchIndex::clear() {
	entries_.clear();
	idToSlot_.clear();
	vocab_.clear();
	termText_.clear();
	termMask_.clear();
	termLive_.clear();
	postings_.clear();
	termIdMap_.clear();
	trigramTerms_.clear();
	keywordExact_.clear();
	activeEntries_ = 0;
	deadTermCount_ = 0;
	batching_ = false;
	vocabSorted_ = true;
	stampCounter_ = 0;
	queryStampCounter_ = 0;
	trigramStampCounter_ = 0;
	tokenBest_.clear();
	tokenStamp_.clear();
	tokenTouched_.clear();
	entryScore_.clear();
	entryCovered_.clear();
	entryStamp_.clear();
	touchedEntries_.clear();
	trigramMark_.clear();
	trigramStamp_.clear();
}


void SearchIndex::beginBatch(size_t expectedEntries, size_t expectedTerms) {
	batching_ = true;
	vocabSorted_ = false;
	entries_.reserve(expectedEntries);
	idToSlot_.reserve(expectedEntries * 2 + 1);
	vocab_.reserve(expectedTerms);
	termText_.reserve(expectedTerms);
	termMask_.reserve(expectedTerms);
	termLive_.reserve(expectedTerms);
	postings_.reserve(expectedTerms);
	termIdMap_.reserve(expectedTerms * 2 + 1);
}


void SearchIndex::endBatch() {
	finishBuild();
	batching_ = false;
}


void SearchIndex::finishBuild() {
	vocab_.clear();
	vocab_.reserve(termText_.size());
	for (uint32_t termId = 0; termId < termText_.size(); termId++)
		vocab_.push_back(termId);
	const std::vector<std::string>& texts = termText_;
	std::sort(vocab_.begin(), vocab_.end(), [&texts](uint32_t a, uint32_t b) {
		return texts[a] < texts[b];
	});
	vocabSorted_ = true;
	termIdMap_.clear();
	termIdMap_.rehash(0);
	termLive_.resize(termText_.size(), 1);
	deadTermCount_ = 0;
	trigramTerms_.clear();
	trigramTerms_.reserve(termText_.size() * 2 + 16);
	for (uint32_t termId = 0; termId < termText_.size(); termId++)
		indexTermTrigrams(termId, termText_[termId]);
	// Resize scratch arrays after vocabulary growth.
	prepareSearchScratch();
}


uint32_t SearchIndex::createSlot(uint32_t id) {
	uint32_t slot = static_cast<uint32_t>(entries_.size());
	entries_.emplace_back();
	Entry& e = entries_.back();
	e.id = id;
	e.alive = true;
	idToSlot_.emplace(id, slot);
	activeEntries_++;
	// Keep search scratch arrays sized.
	if (entries_.size() > tokenBest_.size()) {
		size_t capacity = std::max<size_t>(entries_.size(), 64);
		tokenBest_.reserve(capacity);
		tokenStamp_.resize(capacity, 0);
		entryScore_.reserve(capacity);
		entryCovered_.reserve(capacity);
		entryStamp_.resize(capacity, 0);
	}
	return slot;
}


uint32_t SearchIndex::lowerBoundTerm(const char* text, size_t length) const {
	size_t lo = 0;
	size_t hi = vocab_.size();
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		const std::string& term = termText_[vocab_[mid]];
		size_t common = std::min(term.size(), length);
		int cmp = common ? std::memcmp(term.data(), text, common) : 0;
		if (cmp == 0) {
			if (term.size() < length)
				cmp = -1;
			else if (term.size() > length)
				cmp = 1;
		}
		if (cmp < 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	return static_cast<uint32_t>(lo);
}


int SearchIndex::findTermId(const char* text, size_t length) const {
	if (!vocabSorted_ || vocab_.empty())
		return -1;
	uint32_t pos = lowerBoundTerm(text, length);
	if (pos >= vocab_.size())
		return -1;
	uint32_t termId = vocab_[pos];
	const std::string& term = termText_[termId];
	if (term.size() == length && (length == 0 || std::memcmp(term.data(), text, length) == 0))
		return static_cast<int>(termId);
	return -1;
}


uint32_t SearchIndex::getOrCreateTerm(const char* text, size_t length) {
	if (batching_) {
		tokenScratch_.assign(text, length);
		auto it = termIdMap_.find(tokenScratch_);
		if (it != termIdMap_.end())
			return it->second;
		uint32_t termId = static_cast<uint32_t>(postings_.size());
		termIdMap_.emplace(tokenScratch_, termId);
		termText_.push_back(tokenScratch_);
		termMask_.push_back(byteMask(tokenScratch_.data(), tokenScratch_.size()));
		termLive_.push_back(1);
		postings_.emplace_back();
		return termId;
	}
	int existing = findTermId(text, length);
	if (existing >= 0)
		return static_cast<uint32_t>(existing);
	uint32_t termId = static_cast<uint32_t>(postings_.size());
	uint32_t pos = lowerBoundTerm(text, length);
	termText_.push_back(std::string(text, length));
	termMask_.push_back(byteMask(termText_.back().data(), termText_.back().size()));
	termLive_.push_back(1);
	postings_.emplace_back();
	vocab_.insert(vocab_.begin() + pos, termId);
	vocabSorted_ = true;
	indexTermTrigrams(termId, termText_[termId]);
	prepareSearchScratch();
	return termId;
}


static uint32_t trigramKeyFromBytes(const char* p) {
	return static_cast<uint32_t>(static_cast<uint8_t>(p[0])) |
	       (static_cast<uint32_t>(static_cast<uint8_t>(p[1])) << 8) |
	       (static_cast<uint32_t>(static_cast<uint8_t>(p[2])) << 16);
}


void SearchIndex::indexTermTrigrams(uint32_t termId, const std::string& text) {
	if (text.size() < 3 || text.size() > 63)
		return;
	uint32_t lastKey = 0xFFFFFFFFu;
	for (size_t i = 0; i + 2 < text.size(); i++) {
		uint32_t key = trigramKeyFromBytes(text.data() + i);
		if (key == lastKey)
			continue;
		lastKey = key;
		trigramTerms_[key].push_back(termId);
	}
}


void SearchIndex::addKeywordExact(uint32_t termId, uint32_t slot) {
	std::vector<uint32_t>& slots = keywordExact_[termId];
	auto it = std::lower_bound(slots.begin(), slots.end(), slot);
	if (it == slots.end() || *it != slot)
		slots.insert(it, slot);
}


void SearchIndex::removeKeywordExact(uint32_t termId, uint32_t slot) {
	auto mapIt = keywordExact_.find(termId);
	if (mapIt == keywordExact_.end())
		return;
	std::vector<uint32_t>& slots = mapIt->second;
	auto it = std::lower_bound(slots.begin(), slots.end(), slot);
	if (it != slots.end() && *it == slot)
		slots.erase(it);
	if (slots.empty())
		keywordExact_.erase(mapIt);
}


bool SearchIndex::findKeywordExact(uint32_t termId, const std::vector<uint32_t>** slots) const {
	auto it = keywordExact_.find(termId);
	if (it == keywordExact_.end())
		return false;
	if (slots)
		*slots = &it->second;
	return true;
}


void SearchIndex::addPosting(uint32_t termId, const Posting& p, bool) {
	std::vector<Posting>& list = postings_[termId];
	if (list.empty() && termId < termLive_.size() && !termLive_[termId]) {
		termLive_[termId] = 1;
		if (deadTermCount_ > 0)
			deadTermCount_--;
	}
	bool after = list.empty() ||
	             list.back().entry < p.entry ||
	             (list.back().entry == p.entry && list.back().field < p.field);
	if (after) {
		list.push_back(p);
		return;
	}
	auto it = std::lower_bound(list.begin(), list.end(), p, [](const Posting& a, const Posting& b) {
		if (a.entry != b.entry)
			return a.entry < b.entry;
		return a.field < b.field;
	});
	if (it != list.end() && it->entry == p.entry && it->field == p.field) {
		// Replace existing (should only happen on malformed double add).
		*it = p;
		return;
	}
	list.insert(it, p);
}


void SearchIndex::removePosting(uint32_t termId, uint32_t slot, uint8_t field) {
	if (termId >= postings_.size())
		return;
	std::vector<Posting>& list = postings_[termId];
	auto it = std::lower_bound(list.begin(), list.end(), std::make_pair(slot, field), [](const Posting& a, const std::pair<uint32_t, uint8_t>& key) {
		if (a.entry != key.first)
			return a.entry < key.first;
		return a.field < key.second;
	});
	if (it != list.end() && it->entry == slot && it->field == field)
		list.erase(it);
	if (list.empty() && termId < termLive_.size() && termLive_[termId]) {
		termLive_[termId] = 0;
		deadTermCount_++;
	}
}


void SearchIndex::removeSlotTokens(uint32_t slot, int onlyField) {
	Entry& entry = entries_[slot];
	size_t out = 0;
	for (size_t i = 0; i < entry.tokens.size(); i++) {
		const EntryToken token = entry.tokens[i];
		if (onlyField >= 0 && token.field != onlyField) {
			entry.tokens[out++] = token;
			continue;
		}
		removePosting(token.termId, slot, token.field);
		if (token.field == SEARCH_FIELD_KEYWORDS)
			removeKeywordExact(token.termId, slot);
	}
	entry.tokens.resize(out);
	if (onlyField < 0) {
		for (int f = 0; f < SEARCH_FIELD_COUNT; f++)
			entry.fieldTokenCount[f] = 0;
	}
	else if (onlyField < SEARCH_FIELD_COUNT) {
		entry.fieldTokenCount[onlyField] = 0;
	}
}


void SearchIndex::addFieldTokens(uint32_t slot, int field, const std::string& text) {
	if (field < 0 || field >= SEARCH_FIELD_COUNT)
		return;
	Entry& entry = entries_[slot];
	fieldAgg_.clear();
	if (fieldBuffer_.capacity() < text.size() * 2 + 32)
		fieldBuffer_.reserve(text.size() * 2 + 32);
	if (fieldSpans_.capacity() < text.size() + 16)
		fieldSpans_.reserve(text.size() + 16);
	tokenizeInto(text, &fieldBuffer_, &fieldSpans_);
	uint32_t tokenCount = static_cast<uint32_t>(fieldSpans_.size());
	entry.fieldTokenCount[field] = static_cast<uint16_t>(std::min<uint32_t>(tokenCount, 65535u));
	for (uint32_t pos = 0; pos < tokenCount; pos++) {
		const TokenSpan& span = fieldSpans_[pos];
		uint32_t termId = getOrCreateTerm(fieldBuffer_.data() + span.offset, span.length);
		bool found = false;
		for (EntryToken& t : fieldAgg_) {
			if (t.termId == termId) {
				if (t.tf < 65535)
					t.tf++;
				found = true;
				break;
			}
		}
		if (!found) {
			EntryToken t;
			t.termId = termId;
			t.position = pos;
			t.tf = 1;
			t.field = static_cast<uint8_t>(field);
			fieldAgg_.push_back(t);
		}
	}
	for (const EntryToken& token : fieldAgg_) {
		entry.tokens.push_back(token);
		Posting p;
		p.entry = slot;
		p.field = token.field;
		p.tf = token.tf;
		p.position = token.position;
		addPosting(token.termId, p, batching_);
		if (field == SEARCH_FIELD_KEYWORDS)
			addKeywordExact(token.termId, slot);
	}
}


bool SearchIndex::hasEntry(uint32_t id) const {
	return idToSlot_.find(id) != idToSlot_.end();
}


size_t SearchIndex::entryCount() const {
	return activeEntries_;
}


void SearchIndex::setEntry(uint32_t id, const std::string* fields) {
	auto it = idToSlot_.find(id);
	uint32_t slot;
	if (it == idToSlot_.end()) {
		slot = createSlot(id);
	}
	else {
		slot = it->second;
		removeSlotTokens(slot, -1);
		entries_[slot].tokens.clear();
	}
	if (!fields)
		return;
	for (int f = 0; f < SEARCH_FIELD_COUNT; f++)
		addFieldTokens(slot, f, fields[f]);
	if (!batching_)
		maybeCompactTerms();
}


bool SearchIndex::updateField(uint32_t id, SearchField field, const std::string& text) {
	auto it = idToSlot_.find(id);
	if (it == idToSlot_.end() || field < 0 || field >= SEARCH_FIELD_COUNT)
		return false;
	uint32_t slot = it->second;
	removeSlotTokens(slot, field);
	addFieldTokens(slot, field, text);
	if (!batching_)
		maybeCompactTerms();
	return true;
}


bool SearchIndex::removeEntry(uint32_t id) {
	auto it = idToSlot_.find(id);
	if (it == idToSlot_.end())
		return false;
	uint32_t slot = it->second;
	removeSlotTokens(slot, -1);
	entries_[slot].tokens.clear();
	entries_[slot].alive = false;
	idToSlot_.erase(it);
	if (activeEntries_ > 0)
		activeEntries_--;
	if (!batching_)
		maybeCompactTerms();
	return true;
}


void SearchIndex::maybeCompactTerms() {
	if (deadTermCount_ < 64)
		return;
	if (static_cast<uint64_t>(deadTermCount_) * 4 <= vocab_.size())
		return;
	compactTerms();
}


void SearchIndex::compactTerms() {
	if (deadTermCount_ == 0)
		return;
	std::vector<int32_t> remap(postings_.size(), -1);
	std::vector<std::string> newText;
	std::vector<uint64_t> newMask;
	std::vector<std::vector<Posting>> newPostings;
	size_t liveReserve = postings_.size() > deadTermCount_ ? postings_.size() - deadTermCount_ : 0;
	newText.reserve(liveReserve);
	newMask.reserve(liveReserve);
	newPostings.reserve(liveReserve);
	for (uint32_t termId = 0; termId < postings_.size(); termId++) {
		if (termId < termLive_.size() && !termLive_[termId])
			continue;
		if (postings_[termId].empty())
			continue;
		remap[termId] = static_cast<int32_t>(newText.size());
		newText.push_back(std::move(termText_[termId]));
		newMask.push_back(termMask_[termId]);
		newPostings.push_back(std::move(postings_[termId]));
	}
	for (Entry& entry : entries_) {
		if (!entry.alive) {
			entry.tokens.clear();
			continue;
		}
		size_t out = 0;
		for (const EntryToken& token : entry.tokens) {
			int32_t mapped = token.termId < remap.size() ? remap[token.termId] : -1;
			if (mapped < 0)
				continue;
			EntryToken copy = token;
			copy.termId = static_cast<uint32_t>(mapped);
			entry.tokens[out++] = copy;
		}
		entry.tokens.resize(out);
	}
	std::unordered_map<uint32_t, std::vector<uint32_t>> newKeywordExact;
	newKeywordExact.reserve(keywordExact_.size());
	for (auto& kv : keywordExact_) {
		if (kv.first >= remap.size() || remap[kv.first] < 0 || kv.second.empty())
			continue;
		newKeywordExact.emplace(static_cast<uint32_t>(remap[kv.first]), std::move(kv.second));
	}
	std::vector<uint32_t> newVocab;
	newVocab.reserve(newText.size());
	for (uint32_t id = 0; id < newText.size(); id++)
		newVocab.push_back(id);
	const std::vector<std::string>& newTexts = newText;
	std::sort(newVocab.begin(), newVocab.end(), [&newTexts](uint32_t a, uint32_t b) {
		return newTexts[a] < newTexts[b];
	});
	postings_ = std::move(newPostings);
	termText_ = std::move(newText);
	termMask_ = std::move(newMask);
	termLive_.assign(termText_.size(), 1);
	deadTermCount_ = 0;
	vocab_ = std::move(newVocab);
	keywordExact_ = std::move(newKeywordExact);
	trigramTerms_.clear();
	trigramTerms_.reserve(termText_.size() * 2 + 16);
	for (uint32_t termId = 0; termId < termText_.size(); termId++)
		indexTermTrigrams(termId, termText_[termId]);
	prepareSearchScratch();
}


uint32_t SearchIndex::decodeUtf8(const std::string& s, size_t* index) {
	size_t i = *index;
	if (i >= s.size())
		return 0;
	const uint8_t* b = reinterpret_cast<const uint8_t*>(s.data());
	uint8_t c = b[i];
	if (c < 0x80) {
		*index = i + 1;
		return c;
	}
	if ((c & 0xE0) == 0xC0 && i + 1 < s.size() && (b[i + 1] & 0xC0) == 0x80) {
		*index = i + 2;
		return ((c & 0x1F) << 6) | (b[i + 1] & 0x3F);
	}
	if ((c & 0xF0) == 0xE0 && i + 2 < s.size() && (b[i + 1] & 0xC0) == 0x80 && (b[i + 2] & 0xC0) == 0x80) {
		*index = i + 3;
		return ((c & 0x0F) << 12) | ((b[i + 1] & 0x3F) << 6) | (b[i + 2] & 0x3F);
	}
	if ((c & 0xF8) == 0xF0 && i + 3 < s.size() && (b[i + 1] & 0xC0) == 0x80 && (b[i + 2] & 0xC0) == 0x80 && (b[i + 3] & 0xC0) == 0x80) {
		*index = i + 4;
		return ((c & 0x07) << 18) | ((b[i + 1] & 0x3F) << 12) | ((b[i + 2] & 0x3F) << 6) | (b[i + 3] & 0x3F);
	}
	*index = i + 1;
	return 0xFFFD;
}


bool SearchIndex::isCjk(uint32_t cp) {
	if (cp == 0x30FB) // katakana middle dot is punctuation, not a token
		return false;
	return (cp >= 0x2E80 && cp <= 0x9FFF) ||
	       (cp >= 0xAC00 && cp <= 0xD7AF) ||
	       (cp >= 0xF900 && cp <= 0xFAFF) ||
	       (cp >= 0x3040 && cp <= 0x30FF) ||
	       (cp >= 0x31F0 && cp <= 0x31FF);
}


static void encodeUtf8(uint32_t cp, char* out, size_t* outLength) {
	if (cp < 0x80) {
		out[0] = static_cast<char>(cp);
		*outLength = 1;
	}
	else if (cp < 0x800) {
		out[0] = static_cast<char>(0xC0 | (cp >> 6));
		out[1] = static_cast<char>(0x80 | (cp & 0x3F));
		*outLength = 2;
	}
	else if (cp < 0x10000) {
		out[0] = static_cast<char>(0xE0 | (cp >> 12));
		out[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		out[2] = static_cast<char>(0x80 | (cp & 0x3F));
		*outLength = 3;
	}
	else {
		out[0] = static_cast<char>(0xF0 | (cp >> 18));
		out[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
		out[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
		out[3] = static_cast<char>(0x80 | (cp & 0x3F));
		*outLength = 4;
	}
}


bool SearchIndex::foldCodepoint(uint32_t cp, char* out, size_t* outLength) {
	if ((cp >= 'a' && cp <= 'z') || (cp >= '0' && cp <= '9')) {
		out[0] = static_cast<char>(cp);
		*outLength = 1;
		return true;
	}
	if (cp >= 'A' && cp <= 'Z') {
		out[0] = static_cast<char>(cp - 'A' + 'a');
		*outLength = 1;
		return true;
	}
	if (cp < 0x80) {
		*outLength = 0;
		return false;
	}
	// Cyrillic and Greek simple uppercase -> lowercase preservation in UTF-8.
	if (cp >= 0x0400 && cp <= 0x040F) {
		encodeUtf8(cp + 0x50, out, outLength);
		return true;
	}
	if (cp >= 0x0410 && cp <= 0x042F) {
		encodeUtf8(cp + 0x20, out, outLength);
		return true;
	}
	if (cp >= 0x0391 && cp <= 0x03A9 && cp != 0x03A2) {
		encodeUtf8(cp + 0x20, out, outLength);
		return true;
	}
	// Latin-1 Supplement and Latin Extended-A foldings to ASCII.
	uint32_t folded = 0;
	switch (cp) {
		case 0x00C0: case 0x00C1: case 0x00C2: case 0x00C3: case 0x00C4: case 0x00C5:
		case 0x00E0: case 0x00E1: case 0x00E2: case 0x00E3: case 0x00E4: case 0x00E5:
		case 0x0100: case 0x0101: case 0x0102: case 0x0103: case 0x0104: case 0x0105:
		case 0x01CD: case 0x01CE: case 0x01DE: case 0x01DF: case 0x01E0: case 0x01E1:
		case 0x0200: case 0x0201: case 0x0202: case 0x0203:
			folded = 'a'; break;
		case 0x00C7: case 0x00E7: case 0x0106: case 0x0107: case 0x0108: case 0x0109:
		case 0x010A: case 0x010B: case 0x010C: case 0x010D: case 0x01E6: case 0x01E7:
			folded = 'c'; break;
		case 0x010E: case 0x010F: case 0x0110: case 0x0111: case 0x00D0: case 0x00F0:
			folded = 'd'; break;
		case 0x00C8: case 0x00C9: case 0x00CA: case 0x00CB:
		case 0x00E8: case 0x00E9: case 0x00EA: case 0x00EB:
		case 0x0112: case 0x0113: case 0x0114: case 0x0115: case 0x0116: case 0x0117:
		case 0x0118: case 0x0119: case 0x011A: case 0x011B: case 0x0228: case 0x0229:
			folded = 'e'; break;
		case 0x011C: case 0x011D: case 0x011E: case 0x011F: case 0x0120: case 0x0121:
		case 0x0122: case 0x0123: case 0x01E4: case 0x01E5:
			folded = 'g'; break;
		case 0x0124: case 0x0125: case 0x0126: case 0x0127: case 0x021E: case 0x021F:
			folded = 'h'; break;
		case 0x00CC: case 0x00CD: case 0x00CE: case 0x00CF:
		case 0x00EC: case 0x00ED: case 0x00EE: case 0x00EF:
		case 0x0128: case 0x0129: case 0x012A: case 0x012B: case 0x012C: case 0x012D:
		case 0x012E: case 0x012F: case 0x0130: case 0x01CF: case 0x01D0:
			folded = 'i'; break;
		case 0x0134: case 0x0135: folded = 'j'; break;
		case 0x0136: case 0x0137: case 0x01E8: case 0x01E9: folded = 'k'; break;
		case 0x0139: case 0x013A: case 0x013B: case 0x013C: case 0x013D: case 0x013E:
		case 0x013F: case 0x0140: case 0x0141: case 0x0142:
			folded = 'l'; break;
		case 0x00D1: case 0x00F1: case 0x0143: case 0x0144: case 0x0145: case 0x0146:
		case 0x0147: case 0x0148: case 0x0149: case 0x01F8: case 0x01F9:
			folded = 'n'; break;
		case 0x00D2: case 0x00D3: case 0x00D4: case 0x00D5: case 0x00D6: case 0x00D8:
		case 0x00F2: case 0x00F3: case 0x00F4: case 0x00F5: case 0x00F6: case 0x00F8:
		case 0x014C: case 0x014D: case 0x014E: case 0x014F: case 0x0150: case 0x0151:
		case 0x01D1: case 0x01D2: case 0x01EA: case 0x01EB: case 0x022C: case 0x022D:
			folded = 'o'; break;
		case 0x0154: case 0x0155: case 0x0156: case 0x0157: case 0x0158: case 0x0159:
			folded = 'r'; break;
		case 0x015A: case 0x015B: case 0x015C: case 0x015D: case 0x015E: case 0x015F:
		case 0x0160: case 0x0161: case 0x0218: case 0x0219:
			folded = 's'; break;
		case 0x0162: case 0x0163: case 0x0164: case 0x0165: case 0x0166: case 0x0167:
		case 0x021A: case 0x021B:
			folded = 't'; break;
		case 0x00D9: case 0x00DA: case 0x00DB: case 0x00DC:
		case 0x00F9: case 0x00FA: case 0x00FB: case 0x00FC:
		case 0x0168: case 0x0169: case 0x016A: case 0x016B: case 0x016C: case 0x016D:
		case 0x016E: case 0x016F: case 0x0170: case 0x0171: case 0x0172: case 0x0173:
		case 0x01AF: case 0x01B0:
			folded = 'u'; break;
		case 0x0174: case 0x0175: folded = 'w'; break;
		case 0x00DD: case 0x00FD: case 0x00FF: case 0x0176: case 0x0177: case 0x0178:
		case 0x01B3: case 0x01B4:
			folded = 'y'; break;
		case 0x0179: case 0x017A: case 0x017B: case 0x017C: case 0x017D: case 0x017E:
			folded = 'z'; break;
		case 0x00DE: case 0x00FE:
			out[0] = 't'; out[1] = 'h'; *outLength = 2; return true;
		case 0x00DF: case 0x1E9E:
			out[0] = 's'; out[1] = 's'; *outLength = 2; return true;
		case 0x0152: case 0x0153:
			out[0] = 'o'; out[1] = 'e'; *outLength = 2; return true;
		case 0x00C6: case 0x00E6:
			out[0] = 'a'; out[1] = 'e'; *outLength = 2; return true;
		default:
			break;
	}
	if (folded) {
		out[0] = static_cast<char>(folded);
		*outLength = 1;
		return true;
	}
	out[0] = 0;
	*outLength = 0;
	return false;
}

void SearchIndex::appendNormalizedToken(const std::string& input, size_t begin, size_t end, std::string* buffer) {
	// Not used directly; kept for interface symmetry.
	if (end > begin)
		buffer->append(input.data() + begin, end - begin);
}


static bool isUnicodeDelimiter(uint32_t cp) {
	if (cp == 0x30FB) // katakana middle dot
		return true;
	if (cp == 0x00D7 || cp == 0x00F7)
		return true;
	if (cp >= 0x00A0 && cp <= 0x00BF)
		return true;
	if (cp >= 0x2000 && cp <= 0x206F)
		return true;
	if (cp >= 0x3000 && cp <= 0x303F)
		return true;
	return false;
}


void SearchIndex::tokenizeInto(const std::string& input, std::string* buffer, std::vector<TokenSpan>* spans) const {
	buffer->clear();
	spans->clear();
	size_t tokenStart = 0;
	bool inToken = false;
	auto flushToken = [&]() -> bool {
		if (inToken && buffer->size() > tokenStart) {
			if (spans->size() >= spans->capacity()) {
				inToken = false;
				return false;
			}
			TokenSpan span;
			span.offset = static_cast<uint32_t>(tokenStart);
			span.length = static_cast<uint32_t>(buffer->size() - tokenStart);
			spans->push_back(span);
		}
		inToken = false;
		tokenStart = buffer->size();
		return true;
	};
	auto appendBytes = [&](const char* data, size_t length) -> bool {
		if (length > buffer->capacity() - buffer->size())
			return false;
		buffer->append(data, length);
		return true;
	};
	size_t i = 0;
	bool truncated = false;
	while (i < input.size()) {
		size_t before = i;
		uint32_t cp = decodeUtf8(input, &i);
		if (cp == 0xFFFD) {
			if (!flushToken()) { truncated = true; break; }
			continue;
		}
		char folded[4];
		size_t foldedLen = 0;
		if (foldCodepoint(cp, folded, &foldedLen)) {
			if (!inToken) {
				tokenStart = buffer->size();
				inToken = true;
			}
			if (!appendBytes(folded, foldedLen)) { truncated = true; break; }
		}
		else if (isCjk(cp)) {
			if (!flushToken()) { truncated = true; break; }
			tokenStart = buffer->size();
			if (!appendBytes(input.data() + before, i - before)) { truncated = true; break; }
			inToken = true;
			if (!flushToken()) { truncated = true; break; }
		}
		else if (cp >= 0x80 && !isUnicodeDelimiter(cp)) {
			if (!inToken) {
				tokenStart = buffer->size();
				inToken = true;
			}
			if (!appendBytes(input.data() + before, i - before)) { truncated = true; break; }
		}
		else {
			if (!flushToken()) { truncated = true; break; }
		}
	}
	if (!truncated)
		flushToken();
}


std::string SearchIndex::normalizeForTest(const std::string& text) {
	SearchIndex index;
	std::string buffer;
	buffer.reserve(text.size() * 2 + 32);
	std::vector<TokenSpan> spans;
	spans.reserve(text.size() + 16);
	index.tokenizeInto(text, &buffer, &spans);
	std::string out;
	for (size_t i = 0; i < spans.size(); i++) {
		if (i)
			out += ' ';
		out.append(buffer.data() + spans[i].offset, spans[i].length);
	}
	return out;
}

void SearchIndex::prepareSearchScratch() const {
	size_t entryCapacity = std::max<size_t>(entries_.size(), tokenBest_.size());
	if (tokenStamp_.size() < entryCapacity) {
		tokenBest_.resize(entryCapacity, 0.f);
		tokenStamp_.resize(entryCapacity, 0);
		entryScore_.resize(entryCapacity, 0.f);
		entryCovered_.resize(entryCapacity, 0);
		entryStamp_.resize(entryCapacity, 0);
	}
	else {
		tokenBest_.resize(entries_.size(), 0.f);
		entryScore_.resize(entries_.size(), 0.f);
		entryCovered_.resize(entries_.size(), 0);
	}
	if (tokenTouched_.capacity() < entries_.size())
		tokenTouched_.reserve(entries_.size());
	if (touchedEntries_.capacity() < entries_.size())
		touchedEntries_.reserve(entries_.size());
	size_t vocabSize = std::max<size_t>(vocab_.size(), 1);
	if (trigramMark_.size() < vocabSize) {
		trigramMark_.resize(vocabSize, 0);
		trigramStamp_.resize(vocabSize, 0);
	}
	if (querySpans_.capacity() < 256)
		querySpans_.reserve(256);
	if (normalizedQuery_.capacity() < 2048)
		normalizedQuery_.reserve(2048);
	size_t typoCap = std::max<size_t>(vocab_.size(), 1);
	if (typoTermIds_.capacity() < typoCap)
		typoTermIds_.reserve(std::max(typoCap, typoTermIds_.capacity() * 2 + 64));
	if (typoRanked_.capacity() < typoCap)
		typoRanked_.reserve(std::max(typoCap, typoRanked_.capacity() * 2 + 64));
}


void SearchIndex::updateTokenBest(uint32_t slot, float score, uint32_t stamp) const {
	if (slot >= tokenStamp_.size())
		return;
	if (tokenStamp_[slot] != stamp) {
		tokenStamp_[slot] = stamp;
		tokenBest_[slot] = score;
		tokenTouched_.push_back(slot);
	}
	else if (score > tokenBest_[slot]) {
		tokenBest_[slot] = score;
	}
}


void SearchIndex::applyPostings(uint32_t termId, float quality, uint32_t stamp) const {
	if (termId >= postings_.size())
		return;
	const std::vector<Posting>& list = postings_[termId];
	for (const Posting& p : list) {
		const Entry& entry = entries_[p.entry];
		if (!entry.alive || p.field >= SEARCH_FIELD_COUNT)
			continue;
		float lengthNorm = 1.f / std::sqrt(1.f + 0.035f * static_cast<float>(entry.fieldTokenCount[p.field]));
		float tfBoost = 1.f + 0.08f * std::log(1.f + static_cast<float>(p.tf));
		float score = kFieldWeights[p.field] * quality * tfBoost * lengthNorm;
		updateTokenBest(p.entry, score, stamp);
	}
}


int SearchIndex::boundedEditDistance(const char* a, size_t aLen, const char* b, size_t bLen, int maxDistance) {
	if (aLen > 63 || bLen > 63)
		return maxDistance + 1;
	if (aLen > bLen + static_cast<size_t>(maxDistance) || bLen > aLen + static_cast<size_t>(maxDistance))
		return maxDistance + 1;
	int prev[64];
	int cur[64];
	for (size_t j = 0; j <= bLen; j++)
		prev[j] = static_cast<int>(j);
	for (size_t i = 1; i <= aLen; i++) {
		cur[0] = static_cast<int>(i);
		int rowMin = cur[0];
		for (size_t j = 1; j <= bLen; j++) {
			int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
			int v = std::min(prev[j] + 1, std::min(cur[j - 1] + 1, prev[j - 1] + cost));
			cur[j] = v;
			if (v < rowMin)
				rowMin = v;
		}
		if (rowMin > maxDistance)
			return maxDistance + 1;
		std::memcpy(prev, cur, (bLen + 1) * sizeof(int));
	}
	return prev[bLen];
}




void SearchIndex::search(const std::string& query, std::vector<SearchHit>* out) const {
	if (out)
		out->clear();
	if (!out)
		return;
	tokenizeInto(query, &normalizedQuery_, &querySpans_);
	if (querySpans_.empty())
		return;
	prepareSearchScratch();
	// Deduplicate repeated query tokens.
	size_t uniqueCount = 0;
	for (size_t i = 0; i < querySpans_.size(); i++) {
		const TokenSpan& s = querySpans_[i];
		const char* p = normalizedQuery_.data() + s.offset;
		bool dup = false;
		for (size_t j = 0; j < uniqueCount; j++) {
			const TokenSpan& prev = querySpans_[j];
			if (prev.length == s.length && std::memcmp(normalizedQuery_.data() + prev.offset, p, s.length) == 0) {
				dup = true;
				break;
			}
		}
		if (!dup) {
			if (uniqueCount != i)
				querySpans_[uniqueCount] = s;
			uniqueCount++;
		}
	}
	querySpans_.resize(uniqueCount);

	queryStampCounter_++;
	if (queryStampCounter_ == 0) {
		std::fill(entryStamp_.begin(), entryStamp_.end(), 0);
		queryStampCounter_ = 1;
	}
	uint32_t qStamp = queryStampCounter_;
	touchedEntries_.clear();

	auto gatherTrigramTerms = [&](const char* token, size_t tokenLen) {
		trigramStampCounter_++;
		if (trigramStampCounter_ == 0) {
			std::fill(trigramStamp_.begin(), trigramStamp_.end(), 0);
			trigramStampCounter_ = 1;
		}
		uint32_t tstamp = trigramStampCounter_;
		typoTermIds_.clear();
		uint32_t lastKey = 0xFFFFFFFFu;
		for (size_t i = 0; i + 2 < tokenLen; i++) {
			uint32_t key = trigramKeyFromBytes(token + i);
			if (key == lastKey)
				continue;
			lastKey = key;
			auto triIt = trigramTerms_.find(key);
			if (triIt == trigramTerms_.end())
				continue;
			for (uint32_t termId : triIt->second) {
				if (termId >= trigramStamp_.size() || termId >= postings_.size())
					continue;
				if (postings_[termId].empty())
					continue;
				if (trigramStamp_[termId] != tstamp) {
					trigramStamp_[termId] = tstamp;
					trigramMark_[termId] = 1;
					typoTermIds_.push_back(termId);
				}
				else {
					trigramMark_[termId]++;
				}
			}
		}
	};

	auto processToken = [&](const char* token, size_t tokenLen) {
		stampCounter_++;
		if (stampCounter_ == 0) {
			std::fill(tokenStamp_.begin(), tokenStamp_.end(), 0);
			stampCounter_ = 1;
		}
		uint32_t stamp = stampCounter_;
		tokenTouched_.clear();

		int exactTermId = findTermId(token, tokenLen);
		if (exactTermId >= 0 && static_cast<uint32_t>(exactTermId) < postings_.size() && !postings_[exactTermId].empty()) {
			applyPostings(static_cast<uint32_t>(exactTermId), 1.0f, stamp);
			const std::vector<uint32_t>* keywordSlots = NULL;
			if (findKeywordExact(static_cast<uint32_t>(exactTermId), &keywordSlots)) {
				for (uint32_t slot : *keywordSlots) {
					if (slot < entries_.size() && entries_[slot].alive)
						updateTokenBest(slot, kFieldWeights[SEARCH_FIELD_KEYWORDS] * 1.6f, stamp);
				}
			}
		}

		// Prefix range on sorted vocabulary (complete range, live terms only).
		uint32_t pos = lowerBoundTerm(token, tokenLen);
		for (; pos < vocab_.size(); pos++) {
			uint32_t termId = vocab_[pos];
			const std::string& term = termText_[termId];
			if (term.size() < tokenLen || std::memcmp(term.data(), token, tokenLen) != 0)
				break;
			if (term.size() == tokenLen)
				continue; // exact term already applied
			if (termId >= postings_.size() || postings_[termId].empty())
				continue;
			float lengthRatio = static_cast<float>(tokenLen) / static_cast<float>(term.size());
			float quality = 0.72f + 0.18f * lengthRatio;
			applyPostings(termId, quality, stamp);
		}

		// Typo tolerance when exact/prefix produced no live matches for this token.
		if (tokenTouched_.empty() && tokenLen >= 4 && tokenLen <= 63) {
			gatherTrigramTerms(token, tokenLen);
			int maxDist = tokenLen <= 4 ? 1 : 2;
			typoRanked_.clear();
			for (uint32_t termId : typoTermIds_) {
				if (termId >= termText_.size())
					continue;
				const std::string& term = termText_[termId];
				if (term.size() > tokenLen + static_cast<size_t>(maxDist) || tokenLen > term.size() + static_cast<size_t>(maxDist))
					continue;
				int dist = boundedEditDistance(token, tokenLen, term.data(), term.size(), maxDist);
				if (dist > maxDist)
					continue;
				TypoRank entry;
				entry.dist = dist;
				entry.overlap = static_cast<int>(trigramMark_[termId]);
				entry.lenDiff = std::abs(static_cast<int>(term.size()) - static_cast<int>(tokenLen));
				entry.termId = termId;
				typoRanked_.push_back(entry);
			}
			if (typoRanked_.empty()) {
				// Transpositions can share no trigram (e.g. drfit/drift). Fall back
				// to a cheap letter-mask + length scan over live vocabulary.
				uint64_t qMask = byteMask(token, tokenLen);
				uint64_t qBits = static_cast<uint64_t>(__builtin_popcountll(qMask));
				for (uint32_t termId = 0; termId < termText_.size(); termId++) {
					if (termId >= postings_.size() || postings_[termId].empty())
						continue;
					const std::string& term = termText_[termId];
					if (term.size() > tokenLen + static_cast<size_t>(maxDist) || tokenLen > term.size() + static_cast<size_t>(maxDist))
						continue;
					uint64_t tMask = termId < termMask_.size() ? termMask_[termId] : 0;
					uint64_t shared = static_cast<uint64_t>(__builtin_popcountll(qMask & tMask));
					uint64_t minBits = std::min(qBits, static_cast<uint64_t>(__builtin_popcountll(tMask)));
					if (minBits > shared + static_cast<uint64_t>(maxDist))
						continue;
					int dist = boundedEditDistance(token, tokenLen, term.data(), term.size(), maxDist);
					if (dist > maxDist)
						continue;
					TypoRank entry;
					entry.dist = dist;
					entry.overlap = 0;
					entry.lenDiff = std::abs(static_cast<int>(term.size()) - static_cast<int>(tokenLen));
					entry.termId = termId;
					typoRanked_.push_back(entry);
				}
			}
			if (!typoRanked_.empty()) {
				std::sort(typoRanked_.begin(), typoRanked_.end(), [](const TypoRank& a, const TypoRank& b) {
					if (a.dist != b.dist)
						return a.dist < b.dist;
					if (a.overlap != b.overlap)
						return a.overlap > b.overlap;
					if (a.lenDiff != b.lenDiff)
						return a.lenDiff < b.lenDiff;
					return a.termId < b.termId;
				});
				size_t limit = std::min<size_t>(typoRanked_.size(), 24);
				for (size_t i = 0; i < limit; i++) {
					const TypoRank& entry = typoRanked_[i];
					float quality = entry.dist <= 0 ? 0.85f : (entry.dist == 1 ? 0.58f : 0.38f);
					applyPostings(entry.termId, quality, stamp);
				}
			}
		}

		// Keyword/term substring fallback for short non-prefix query fragments
		// ("obb" in "wobble", "equ" in "frequente").
		if (tokenTouched_.empty() && tokenLen >= 3 && tokenLen <= 63) {
			gatherTrigramTerms(token, tokenLen);
			typoRanked_.clear();
			const char* tokenEnd = token + tokenLen;
			for (uint32_t termId : typoTermIds_) {
				if (termId >= termText_.size() || termId >= postings_.size() || postings_[termId].empty())
					continue;
				const std::string& term = termText_[termId];
				if (term.size() < tokenLen)
					continue;
				if (std::search(term.begin(), term.end(), token, tokenEnd) == term.end())
					continue;
				TypoRank entry;
				entry.dist = 0;
				entry.overlap = 0;
				entry.lenDiff = static_cast<int>(term.size() - tokenLen);
				entry.termId = termId;
				typoRanked_.push_back(entry);
			}
			if (!typoRanked_.empty()) {
				std::sort(typoRanked_.begin(), typoRanked_.end(), [](const TypoRank& a, const TypoRank& b) {
					if (a.lenDiff != b.lenDiff)
						return a.lenDiff < b.lenDiff;
					return a.termId < b.termId;
				});
				size_t limit = std::min<size_t>(typoRanked_.size(), 32);
				for (size_t i = 0; i < limit; i++) {
					const TypoRank& entry = typoRanked_[i];
					float ratio = tokenLen / static_cast<float>(tokenLen + entry.lenDiff);
					applyPostings(entry.termId, 0.32f + 0.16f * ratio, stamp);
				}
			}
		}

		for (uint32_t slot : tokenTouched_) {
			if (slot >= entries_.size() || !entries_[slot].alive)
				continue;
			if (entryStamp_[slot] != qStamp) {
				entryStamp_[slot] = qStamp;
				entryScore_[slot] = 0.f;
				entryCovered_[slot] = 0;
				touchedEntries_.push_back(slot);
			}
			entryScore_[slot] += tokenBest_[slot];
			if (entryCovered_[slot] < 0xFFFFFFFFu)
				entryCovered_[slot]++;
		}
	};

	auto collectHits = [&](size_t needed) {
		out->clear();
		for (uint32_t slot : touchedEntries_) {
			if (static_cast<size_t>(entryCovered_[slot]) != needed)
				continue;
			SearchHit hit;
			hit.id = entries_[slot].id;
			hit.slot = slot;
			hit.score = entryScore_[slot];
			out->push_back(hit);
		}
		std::sort(out->begin(), out->end(), postingLess);
	};

	for (size_t ti = 0; ti < querySpans_.size(); ti++) {
		const TokenSpan& span = querySpans_[ti];
		processToken(normalizedQuery_.data() + span.offset, span.length);
	}
	collectHits(querySpans_.size());

	// Compound names ("ShapeMaster") fallback: when a multi-token query finds
	// nothing, retry as a single concatenated token ("shape master" -> shapemaster).
	if (out->empty() && querySpans_.size() > 1 && normalizedQuery_.size() <= 63) {
		queryStampCounter_++;
		if (queryStampCounter_ == 0) {
			std::fill(entryStamp_.begin(), entryStamp_.end(), 0);
			queryStampCounter_ = 1;
		}
		qStamp = queryStampCounter_;
		touchedEntries_.clear();
		processToken(normalizedQuery_.data(), normalizedQuery_.size());
		collectHits(1);
	}
}

SearchIndexStats SearchIndex::stats() const {
	SearchIndexStats s;
	s.entries = activeEntries_;
	s.terms = vocab_.size() >= deadTermCount_ ? static_cast<uint32_t>(vocab_.size() - deadTermCount_) : 0;
	uint64_t mem = 0;
	mem += entries_.capacity() * sizeof(Entry);
	for (const Entry& e : entries_) {
		s.occurrences += e.tokens.size();
		mem += e.tokens.capacity() * sizeof(EntryToken);
	}
	mem += vocab_.capacity() * sizeof(uint32_t);
	mem += termText_.capacity() * sizeof(std::string);
	for (const std::string& t : termText_)
		mem += t.capacity() + 1;
	mem += termMask_.capacity() * sizeof(uint64_t);
	mem += termLive_.capacity() * sizeof(uint8_t);
	mem += idToSlot_.bucket_count() * sizeof(void*) + idToSlot_.size() * (sizeof(std::pair<const uint32_t, uint32_t>) + 16);
	mem += postings_.capacity() * sizeof(std::vector<Posting>);
	for (const auto& list : postings_) {
		s.postings += list.size();
		mem += list.capacity() * sizeof(Posting);
	}
	mem += trigramTerms_.bucket_count() * sizeof(void*);
	for (const auto& kv : trigramTerms_) {
		s.trigramKeys++;
		s.trigramRefs += kv.second.size();
		mem += sizeof(uint32_t) + sizeof(std::vector<uint32_t>) + 16 + kv.second.capacity() * sizeof(uint32_t);
	}
	mem += keywordExact_.bucket_count() * sizeof(void*);
	for (const auto& kv : keywordExact_) {
		s.keywordTerms++;
		mem += sizeof(uint32_t) + sizeof(std::vector<uint32_t>) + 16 + kv.second.capacity() * sizeof(uint32_t);
	}
	mem += normalizedQuery_.capacity();
	mem += querySpans_.capacity() * sizeof(TokenSpan);
	mem += fieldBuffer_.capacity();
	mem += fieldSpans_.capacity() * sizeof(TokenSpan);
	mem += tokenScratch_.capacity();
	mem += fieldAgg_.capacity() * sizeof(EntryToken);
	mem += tokenBest_.capacity() * sizeof(float);
	mem += tokenStamp_.capacity() * sizeof(uint32_t);
	mem += tokenTouched_.capacity() * sizeof(uint32_t);
	mem += entryScore_.capacity() * sizeof(float);
	mem += entryCovered_.capacity() * sizeof(uint32_t);
	mem += entryStamp_.capacity() * sizeof(uint32_t);
	mem += touchedEntries_.capacity() * sizeof(uint32_t);
	mem += trigramMark_.capacity() * sizeof(uint32_t);
	mem += trigramStamp_.capacity() * sizeof(uint32_t);
	mem += typoTermIds_.capacity() * sizeof(uint32_t);
	mem += typoRanked_.capacity() * sizeof(TypoRank);
	s.memoryBytes = mem;
	return s;
}

} // namespace browser
} // namespace app
} // namespace rack
