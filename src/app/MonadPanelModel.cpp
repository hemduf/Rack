#include "MonadPanelModel.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>


namespace rack {
namespace app {
namespace monadpanel {


static std::string lowerAscii(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
		return (char) std::tolower(c);
	});
	return s;
}


static std::string trimAscii(const std::string& s) {
	size_t first = s.find_first_not_of(" \t\r\n");
	if (first == std::string::npos)
		return "";
	size_t last = s.find_last_not_of(" \t\r\n");
	return s.substr(first, last - first + 1);
}


bool monadValuesEqual(float a, float b) {
	if (std::isnan(a) || std::isnan(b))
		return false;
	return std::fabs(a - b) <= 1e-6f;
}


bool paramMatchesQuery(const ParamSummary& param, const std::string& query) {
	std::string q = lowerAscii(trimAscii(query));
	if (q.empty())
		return true;
	std::string hay = lowerAscii(param.label);
	return hay.find(q) != std::string::npos;
}


bool paramMatchesFilter(const ParamSummary& param, ParamFilter filter) {
	switch (filter) {
		case FILTER_SHARED:
			return param.shared;
		case FILTER_UNSHARED:
			return !param.shared;
		case FILTER_DIFFERENT:
			return !param.allEqual && param.distinctValueCount > 1;
		case FILTER_ALL:
		default:
			return true;
	}
}


std::vector<int> filterParams(const std::vector<ParamSummary>& params, ParamFilter filter, const std::string& query) {
	std::vector<int> out;
	for (size_t i = 0; i < params.size(); i++) {
		if (!paramMatchesFilter(params[i], filter))
			continue;
		if (!paramMatchesQuery(params[i], query))
			continue;
		out.push_back((int) i);
	}
	return out;
}


SelectionSummary summarizeSelection(const std::vector<std::string>& modelKeys) {
	SelectionSummary info;
	info.count = (int) modelKeys.size();
	if (modelKeys.empty()) {
		info.reason = SELECTION_EMPTY;
		info.canCreate = false;
		return info;
	}
	for (size_t i = 1; i < modelKeys.size(); i++) {
		if (modelKeys[i] != modelKeys[0]) {
			info.reason = SELECTION_MIXED_MODELS;
			info.canCreate = false;
			return info;
		}
	}
	info.reason = SELECTION_OK;
	info.canCreate = true;
	return info;
}


std::string memberLabel(const std::string& modelName, int index) {
	if (index < 0)
		index = 0;
	return modelName + " #" + std::to_string(index + 1);
}


} // namespace monadpanel
} // namespace app
} // namespace rack
