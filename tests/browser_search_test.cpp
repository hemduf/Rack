#include "BrowserSearch.hpp"

#include <cmath>
#include <cstdio>
#include <string>

using namespace rack::app::browser;

static int failures = 0;

static void expect(bool condition, const char* message) {
	if (!condition) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		failures++;
	}
}

static void expectEq(const std::string& actual, const std::string& expected, const char* message) {
	if (actual != expected) {
		std::fprintf(stderr, "FAIL: %s (got \"%s\", expected \"%s\")\n", message, actual.c_str(), expected.c_str());
		failures++;
	}
}

int main() {
	// Favorites-only query prefixes.
	{
		std::string q;
		expect(parseFavoriteQuery("fav: drift", &q), "fav: prefix detected");
		expectEq(q, "drift", "fav: query stripped");
		expect(parseFavoriteQuery("FAV:drift", &q), "fav: prefix case-insensitive");
		expectEq(q, "drift", "fav: without space stripped");
		expect(parseFavoriteQuery("favorite:  bass loop ", &q), "favorite: prefix detected");
		expectEq(q, "bass loop", "favorite: query trimmed");
		expect(parseFavoriteQuery("is:fav wobble", &q), "is:fav prefix detected");
		expectEq(q, "wobble", "is:fav query stripped");
		expect(parseFavoriteQuery("is:favorite", &q), "is:favorite bare prefix detected");
		expectEq(q, "", "is:favorite bare prefix leaves empty query");
		expect(!parseFavoriteQuery("is:favx wobble", &q), "is:fav boundary respected");
		expectEq(q, "is:favx wobble", "boundary fallback keeps query");
		expect(parseFavoriteQuery("  fav:   ", &q), "fav: whitespace only detected");
		expectEq(q, "", "fav: whitespace stripped");
		expect(!parseFavoriteQuery("drift wobble", &q), "plain query has no favorite prefix");
		expectEq(q, "drift wobble", "plain query trimmed");
		expect(!parseFavoriteQuery("", &q), "empty query is not favorites");
		expectEq(q, "", "empty query stays empty");
	}

	// Custom keyword exact matching.
	expect(keywordsContainExact("wobble, bass", "wobble"), "keyword exact matches first");
	expect(keywordsContainExact("wobble, bass", "BASS"), "keyword match is case-insensitive");
	expect(keywordsContainExact("  bassline ,  wobble  ", " bassline "), "keyword trims spaces");
	expect(!keywordsContainExact("wobble, bass", "wobble bass"), "keyword does not match substring");
	expect(!keywordsContainExact("wobble, bass", "wob"), "keyword requires exact token");
	expect(!keywordsContainExact("", "wobble"), "empty keywords never match");
	expect(!keywordsContainExact("wobble", ""), "empty query never matches");
	expect(keywordsMatchQuery("wobble, bass", "wob"), "keyword query fallback matches substring");
	expect(keywordsMatchQuery("wobble, basse fréquente, ベース", "fréquente"), "UTF-8 accented keyword fallback matches");
	expect(keywordsMatchQuery("wobble, basse fréquente, ベース", "ベース"), "CJK keyword fallback matches");
	expect(!keywordsMatchQuery("wobble, bass", "zzz"), "keyword fallback rejects non-match");
	expect(!keywordsMatchQuery("", "wobble"), "empty keywords fallback never matches");

	// Brand filter.
	expect(brandMatchesFilter("SignalFunctionSet", "signal"), "brand filter case-insensitive substring");
	expect(brandMatchesFilter("SignalFunctionSet", "Function"), "brand filter mixed case");
	expect(brandMatchesFilter("SignalFunctionSet", ""), "empty brand filter matches all");
	expect(brandMatchesFilter("SignalFunctionSet", "  "), "whitespace brand filter matches all");
	expect(!brandMatchesFilter("SignalFunctionSet", "xyz"), "brand filter rejects non-match");

	// Effective preview DPR and cache height validation (fractional DPI).
	expect(previewEffectivePixelRatio(1.0f) == 1.f, "1x DPR stays 1");
	expect(previewEffectivePixelRatio(1.25f) == 1.f, "1.25x DPR floors to 1");
	expect(previewEffectivePixelRatio(1.5f) == 1.f, "1.5x DPR floors to 1");
	expect(previewEffectivePixelRatio(1.99f) == 1.f, "1.99x DPR floors to 1");
	expect(previewEffectivePixelRatio(2.0f) == 2.f, "2x DPR stays 2");
	expect(previewEffectivePixelRatio(2.5f) == 2.f, "2.5x DPR floors to 2");
	expect(previewEffectivePixelRatio(3.0f) == 3.f, "3x DPR stays 3");
	expect(previewEffectivePixelRatio(0.5f) == 1.f, "sub-1 DPR clamped to 1");

	expect(previewCacheHeightValid(380, 0.5f, 2.f), "50% zoom @2x -> 380px valid");
	expect(!previewCacheHeightValid(760, 0.5f, 2.f), "stale preview height rejected");
	expect(previewCacheHeightValid(382, 0.5f, 2.f), "2px tolerance accepted");
	expect(!previewCacheHeightValid(383, 0.5f, 2.f), "beyond 2px tolerance rejected");
	expect(previewCacheHeightValid(760, 1.0f, 2.f), "100% zoom @2x -> 760px valid");
	expect(previewCacheHeightValid(190, 0.5f, 1.f), "50% zoom @1x -> 190px valid");
	expect(previewCacheHeightValid(190, 0.5f, previewEffectivePixelRatio(1.5f)), "1.5x DPR uses effective 1x height");

	if (failures > 0) {
		std::fprintf(stderr, "%d browser search test(s) failed\n", failures);
		return 1;
	}
	std::printf("browser search tests passed\n");
	return 0;
}
