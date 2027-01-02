#pragma once
#include <string>
#include <vector>


namespace rack {
namespace app {
namespace monadpanel {


/** Parameter table filter for the monad panel. */
enum ParamFilter {
	FILTER_ALL = 0,
	FILTER_SHARED,
	FILTER_UNSHARED,
	FILTER_DIFFERENT,
};


/** Lightweight per-parameter summary used by the panel table and tests. */
struct ParamSummary {
	int paramId = -1;
	std::string label;
	bool shared = false;
	bool allEqual = true;
	int distinctValueCount = 1;

	ParamSummary() {}
	ParamSummary(int paramId, const std::string& label, bool shared, bool allEqual, int distinctValueCount)
		: paramId(paramId), label(label), shared(shared), allEqual(allEqual), distinctValueCount(distinctValueCount) {}
};


/** Selection eligibility for "create monad from selection". */
enum SelectionInvalidReason {
	SELECTION_OK = 0,
	SELECTION_EMPTY,
	SELECTION_MIXED_MODELS,
};


struct SelectionSummary {
	int count = 0;
	SelectionInvalidReason reason = SELECTION_EMPTY;
	bool canCreate = false;
};


/** Compares normalized monad parameter values with a small tolerance (smoothing
and float round-trips can differ in the last bits on some hosts/plugins).
*/
bool monadValuesEqual(float a, float b);


/** Case-insensitive query match on a parameter label and fallback name. */
bool paramMatchesQuery(const ParamSummary& param, const std::string& query);
bool paramMatchesFilter(const ParamSummary& param, ParamFilter filter);

/** Returns indices into `params` matching the filter and query, preserving order. */
std::vector<int> filterParams(const std::vector<ParamSummary>& params, ParamFilter filter, const std::string& query);


/** Eligible when at least one module is selected and all selected modules share
the same model key (plugin slug + "/" + model slug). */
SelectionSummary summarizeSelection(const std::vector<std::string>& modelKeys);


/** Human-readable member label, e.g. "Branches #1" (1-based index). */
std::string memberLabel(const std::string& modelName, int index);


} // namespace monadpanel
} // namespace app
} // namespace rack
