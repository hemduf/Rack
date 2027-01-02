#include "MonadPanelModel.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace rack::app::monadpanel;


static int failures = 0;


static void check(bool condition, const char* message) {
	if (!condition) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		failures++;
	}
}


int main() {
	// Value comparison with float tolerance and NaN handling.
	check(monadValuesEqual(0.5f, 0.5f), "equal values match");
	check(monadValuesEqual(0.5f, 0.5000001f), "tiny float noise still equal");
	check(!monadValuesEqual(0.5f, 0.6f), "different values differ");
	check(!monadValuesEqual(NAN, NAN), "NaN values never compare equal");

	// Member labels are readable one-based labels and never expose raw module IDs.
	check(memberLabel("Branches", 0) == "Branches #1", "member label is one-based");
	check(memberLabel("Branches", 2) == "Branches #3", "member label reflects index");

	// Selection eligibility: empty, mixed models, same model.
	SelectionSummary empty = summarizeSelection({});
	check(empty.count == 0 && !empty.canCreate && empty.reason == SELECTION_EMPTY, "empty selection disabled");
	SelectionSummary mixed = summarizeSelection({"audible/branches", "audible/branches", "audible/veils"});
	check(mixed.count == 3 && !mixed.canCreate && mixed.reason == SELECTION_MIXED_MODELS, "mixed model selection disabled");
	SelectionSummary one = summarizeSelection({"audible/branches"});
	check(one.count == 1 && one.canCreate && one.reason == SELECTION_OK, "single module selection allowed");
	SelectionSummary many = summarizeSelection({"audible/branches", "audible/branches", "audible/branches"});
	check(many.count == 3 && many.canCreate && many.reason == SELECTION_OK, "same model selection allowed");

	// Parameter table filters and query.
	std::vector<ParamSummary> params;
	params.push_back({0, "Probability 1", true, true, 1});
	params.push_back({1, "Probability 2", false, false, 2});
	params.push_back({2, "Mode 1", false, true, 1});
	params.push_back({3, "Spread", true, true, 1});

	std::vector<int> all = filterParams(params, FILTER_ALL, "");
	check(all.size() == 4, "all filter returns every parameter");
	std::vector<int> shared = filterParams(params, FILTER_SHARED, "");
	check(shared.size() == 2 && shared[0] == 0 && shared[1] == 3, "shared filter returns shared parameters");
	std::vector<int> unshared = filterParams(params, FILTER_UNSHARED, "");
	check(unshared.size() == 2 && unshared[0] == 1 && unshared[1] == 2, "unshared filter returns independent parameters");
	std::vector<int> different = filterParams(params, FILTER_DIFFERENT, "");
	check(different.size() == 1 && different[0] == 1, "different filter returns only differing values");
	std::vector<int> query = filterParams(params, FILTER_ALL, "  probability  ");
	check(query.size() == 2 && query[0] == 0 && query[1] == 1, "query matches labels case-insensitively");
	std::vector<int> combined = filterParams(params, FILTER_UNSHARED, "prob");
	check(combined.size() == 1 && combined[0] == 1, "query and filter combine");
	check(filterParams(params, FILTER_ALL, "missing").empty(), "unmatched query returns empty list");

	if (failures) {
		std::fprintf(stderr, "%d monad panel model test(s) failed\n", failures);
		return 1;
	}
	std::printf("monad panel model tests passed\n");
	return 0;
}
