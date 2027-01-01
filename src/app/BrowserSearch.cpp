#include "BrowserSearch.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>


namespace rack {
namespace app {
namespace browser {


static std::string lowerAscii(std::string s) {
	for (char& c : s)
		c = (char) std::tolower((unsigned char) c);
	return s;
}


static bool isSpaceAscii(char c) {
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
}


static std::string trimAscii(const std::string& s) {
	size_t begin = 0;
	while (begin < s.size() && isSpaceAscii(s[begin]))
		begin++;
	size_t end = s.size();
	while (end > begin && isSpaceAscii(s[end - 1]))
		end--;
	return s.substr(begin, end - begin);
}


bool parseFavoriteQuery(const std::string& raw, std::string* queryOut) {
	std::string trimmed = trimAscii(raw);
	std::string lower = lowerAscii(trimmed);
	struct Prefix {
		const char* text;
		bool boundary;
	};
	const Prefix prefixes[] = {
		{"favorite:", false},
		{"fav:", false},
		{"is:favorite", true},
		{"is:fav", true},
	};
	for (const Prefix& prefix : prefixes) {
		if (lower.compare(0, std::strlen(prefix.text), prefix.text) != 0)
			continue;
		size_t len = std::strlen(prefix.text);
		if (prefix.boundary && len < lower.size() && !std::isspace((unsigned char) lower[len]))
			continue;
		if (queryOut)
			*queryOut = trimAscii(trimmed.substr(len));
		return true;
	}
	if (queryOut)
		*queryOut = trimmed;
	return false;
}


bool keywordsContainExact(const std::string& keywords, const std::string& query) {
	std::string wanted = lowerAscii(trimAscii(query));
	if (wanted.empty() || keywords.empty())
		return false;
	size_t start = 0;
	while (start <= keywords.size()) {
		size_t comma = keywords.find(',', start);
		std::string token = keywords.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
		if (lowerAscii(trimAscii(token)) == wanted)
			return true;
		if (comma == std::string::npos)
			break;
		start = comma + 1;
	}
	return false;
}


bool keywordsMatchQuery(const std::string& keywords, const std::string& query) {
	std::string wanted = lowerAscii(trimAscii(query));
	if (wanted.empty() || keywords.empty())
		return false;
	size_t start = 0;
	while (start <= keywords.size()) {
		size_t comma = keywords.find(',', start);
		std::string token = keywords.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
		if (lowerAscii(trimAscii(token)).find(wanted) != std::string::npos)
			return true;
		if (comma == std::string::npos)
			break;
		start = comma + 1;
	}
	return false;
}


bool brandMatchesFilter(const std::string& brand, const std::string& filter) {
	std::string loweredFilter = lowerAscii(trimAscii(filter));
	if (loweredFilter.empty())
		return true;
	return lowerAscii(brand).find(loweredFilter) != std::string::npos;
}


float previewEffectivePixelRatio(float windowPixelRatio) {
	if (!(windowPixelRatio > 0.f))
		return 1.f;
	return std::fmax(1.f, std::floor(windowPixelRatio));
}


bool previewCacheHeightValid(int height, float zoom, float effectiveDpr) {
	const float gridHeight = 380.f;
	float expected = gridHeight * zoom * effectiveDpr;
	return std::fabs(static_cast<float>(height) - expected) <= 2.f;
}


} // namespace browser
} // namespace app
} // namespace rack
