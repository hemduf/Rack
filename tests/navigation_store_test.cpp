#include <context.hpp>
#include <app/Navigation.hpp>
#include "NavigationStore.hpp"

#include <cstdint>
#include <cstdio>


using namespace rack;
using namespace rack::app::nav;


// Minimal contextGet() implementation for this standalone test binary.
namespace rack {

static thread_local Context* gTestContext = NULL;

Context* contextGet() {
	return gTestContext;
}

} // namespace rack


static int failures = 0;


static void check(bool cond, const char* what) {
	if (!cond) {
		std::fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}


static Context* fakeContext(uintptr_t id) {
	return reinterpret_cast<Context*>(id);
}


int main() {
	Context* ctxA = fakeContext(0x1000);
	Context* ctxB = fakeContext(0x2000);

	setDefaultSettings(presetSettings(PRESET_RACK));
	check(getDefaultSettings().preset == PRESET_RACK, "defaults start as Rack");

	// A new context inherits defaults.
	check(getContextSettings(ctxA).preset == PRESET_RACK, "context A starts with Rack");
	check(getContextSettings(ctxB).preset == PRESET_RACK, "context B starts with Rack");

	// Changing A must not affect B.
	setContextSettings(ctxA, presetSettings(PRESET_DESIGN));
	check(getContextSettings(ctxA).preset == PRESET_DESIGN, "context A uses Design");
	check(getContextSettings(ctxB).preset == PRESET_RACK, "context B unchanged by A");

	// Active APP context selects the right store.
	gTestContext = ctxA;
	check(getSettings().preset == PRESET_DESIGN, "APP context A reads its own settings");
	gTestContext = ctxB;
	check(getSettings().preset == PRESET_RACK, "APP context B reads its own settings");

	// Mutating through APP in B must not change A.
	Settings b = getSettings();
	b.wheelMode = WHEEL_ZOOM;
	b.zoomRangeWide = true;
	b.handTool = false;
	setSettings(b);
	check(getContextSettings(ctxB).wheelMode == WHEEL_ZOOM, "context B updated");
	check(getContextSettings(ctxB).zoomRangeWide, "context B zoomRangeWide updated");
	check(!getContextSettings(ctxB).handTool, "context B handTool updated");
	check(getContextSettings(ctxA).wheelMode == WHEEL_PAN, "context A wheelMode unchanged by B");
	check(!getContextSettings(ctxA).zoomRangeWide, "context A zoomRangeWide unchanged by B");
	check(getContextSettings(ctxA).handTool, "context A handTool unchanged by B");

	// Releasing a context promotes its settings to the fallback used by context-less saves.
	releaseContext(ctxA);
	gTestContext = NULL;
	check(getSettings().preset == PRESET_DESIGN, "released context settings become fallback");
	check(getSettings().shortcutsDesign, "fallback keeps released context shortcuts");

	// A new context re-inherits startup defaults (isolated from transient A changes).
	gTestContext = ctxA;
	check(getSettings().preset == PRESET_RACK, "released context recreates with defaults");
	check(getSettings().wheelMode == WHEEL_PAN, "recreated context wheel mode resets");

	// No APP context reads the last active fallback without mutating stores.
	gTestContext = NULL;
	setDefaultSettings(presetSettings(PRESET_DESIGN));
	check(getSettings().preset == PRESET_DESIGN, "no context reads defaults");
	check(getContextSettings(ctxB).wheelMode == WHEEL_ZOOM, "context B survives default change");

	releaseContext(ctxB);
	if (failures) {
		std::fprintf(stderr, "%d navigation store test(s) failed\n", failures);
		return 1;
	}
	std::printf("navigation store tests passed\n");
	return 0;
}
