#pragma once
#include <string>


namespace rack {
namespace app {
namespace browser {


/** Parses the favorites-only query prefixes (`fav:`, `favorite:`, `is:fav`, `is:favorite`).
Returns true if the raw query starts with a favorites prefix, and writes the remaining
search text (trimmed) to `queryOut`. */
bool parseFavoriteQuery(const std::string& raw, std::string* queryOut);

/** Returns true if `keywords` (comma-separated user aliases) contains a token exactly
matching `query` (case-insensitive, surrounding whitespace ignored). */
bool keywordsContainExact(const std::string& keywords, const std::string& query);

/** Substring keyword fallback (works for non-ASCII keywords that the ASCII-only
fuzzy tokenizer ignores, e.g. accented or CJK aliases). */
bool keywordsMatchQuery(const std::string& keywords, const std::string& query);

/** Case-insensitive substring match used by the brand filter field. */
bool brandMatchesFilter(const std::string& brand, const std::string& filter);

/** FramebufferWidget renders previews with floor(window pixel ratio), clamped to >= 1.
This keeps cached previews aligned with the actual render target on fractional-DPI screens. */
float previewEffectivePixelRatio(float windowPixelRatio);

/** Checks that a cached preview height matches the expected zoom * DPR height (within 2 px). */
bool previewCacheHeightValid(int height, float zoom, float effectiveDpr);


} // namespace browser
} // namespace app
} // namespace rack
