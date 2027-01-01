#include <app/Navigation.hpp>

#include <cmath>
#include <cstdio>


using namespace rack;
using namespace rack::app::nav;


static int failures = 0;


static void check(bool cond, const char* what) {
	if (!cond) {
		std::fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}


static bool near(float a, float b, float eps = 1e-4f) {
	return std::fabs(a - b) <= eps;
}


static bool nearVec(math::Vec a, math::Vec b, float eps = 1e-4f) {
	return near(a.x, b.x, eps) && near(a.y, b.y, eps);
}


int main() {
	// Presets
	Settings rack = presetSettings(PRESET_RACK);
	check(rack.preset == PRESET_RACK, "rack preset id");
	check(rack.wheelMode == WHEEL_PAN, "rack wheel pans");
	check(rack.panMiddleDrag && !rack.panRightDrag && !rack.panSpaceDrag, "rack pan gestures");
	check(!rack.handTool && !rack.shortcutsDesign && rack.shortcutsRack, "rack shortcuts");
	check(rack.arrowPan, "rack arrows pan");

	Settings design = presetSettings(PRESET_DESIGN);
	check(design.preset == PRESET_DESIGN, "design preset id");
	check(design.panSpaceDrag && design.handTool && design.shortcutsDesign, "design features");
	check(design.wheelMode == WHEEL_PAN, "design wheel pans by default");

	Settings custom = presetSettings(PRESET_RACK);
	custom.panRightDrag = true;
	markCustom(custom);
	check(custom.preset == PRESET_CUSTOM && custom.panRightDrag, "mark custom keeps fields");
	applyPreset(custom, PRESET_DESIGN);
	check(custom.preset == PRESET_DESIGN && custom.panSpaceDrag, "apply design preset");
	applyPreset(custom, PRESET_CUSTOM);
	check(custom.preset == PRESET_CUSTOM && custom.panSpaceDrag, "apply custom only marks");

	// Zoom range
	Settings range = presetSettings(PRESET_RACK);
	check(near(minZoom(range), 0.25f) && near(maxZoom(range), 4.f), "standard zoom range");
	range.zoomRangeWide = true;
	check(near(minZoom(range), 0.1f) && near(maxZoom(range), 8.f), "wide zoom range");

	// Wheel modifiers (XOR semantics)
	Settings panMode = presetSettings(PRESET_RACK);
	check(!wheelZooms(panMode, false) && wheelZooms(panMode, true), "wheel pan mode");
	Settings zoomMode = presetSettings(PRESET_RACK);
	zoomMode.wheelMode = WHEEL_ZOOM;
	check(wheelZooms(zoomMode, false) && !wheelZooms(zoomMode, true), "wheel zoom mode");

	// Scroll zoom factor
	Settings zoomSettings = presetSettings(PRESET_RACK);
	check(near(scrollZoomFactor(zoomSettings, 0.f), 1.f), "zero scroll is neutral");
	check(scrollZoomFactor(zoomSettings, 100.f) > 1.f, "scroll up zooms in");
	zoomSettings.invertZoom = true;
	check(scrollZoomFactor(zoomSettings, 100.f) < 1.f, "invert reverses zoom");

	// Stepped zoom ladder (sqrt2)
	check(near(steppedZoom(1.f, 1), std::sqrt(2.f)), "step up from 1");
	check(near(steppedZoom(std::sqrt(2.f), 1), 2.f), "step up from sqrt2");
	check(near(steppedZoom(1.f, -1), 1.f / std::sqrt(2.f)), "step down from 1");
	check(near(steppedZoom(1.f / std::sqrt(2.f), -1), 0.5f), "step down from 1/sqrt2");

	// Camera
	Camera cam;
	cam.zoom = 2.f;
	cam.pan = math::Vec(10.f, 20.f);
	math::Vec world = math::Vec(30.f, 40.f);
	math::Vec screen = cam.toScreen(world);
	check(nearVec(screen, math::Vec(70.f, 100.f)), "world to screen");
	check(nearVec(cam.toWorld(screen), world), "roundtrip transform");

	cam.zoomAt(1.5f, math::Vec(50.f, 80.f), 0.25f, 4.f);
	check(nearVec(cam.toWorld(math::Vec(50.f, 80.f)), math::Vec(20.f, 30.f)), "zoom keeps pivot world point");

	// Clamp at bounds while keeping pivot valid
	math::Vec beforeClamp = cam.toWorld(math::Vec(50.f, 80.f));
	cam.setZoomAt(100.f, math::Vec(50.f, 80.f), 0.25f, 4.f);
	check(near(cam.zoom, 4.f), "zoom clamped to max");
	check(nearVec(cam.toWorld(math::Vec(50.f, 80.f)), beforeClamp), "pivot kept at max clamp");
	beforeClamp = cam.toWorld(math::Vec(50.f, 80.f));
	cam.setZoomAt(0.001f, math::Vec(50.f, 80.f), 0.25f, 4.f);
	check(near(cam.zoom, 0.25f), "zoom clamped to min");
	check(nearVec(cam.toWorld(math::Vec(50.f, 80.f)), beforeClamp), "pivot kept at min clamp");

	// Invalid inputs are ignored and unknown presets normalize
	check(near(presetSettings(42).preset, PRESET_RACK), "out-of-range preset normalized");
	check(near(presetSettings(PRESET_CUSTOM).preset, PRESET_CUSTOM), "custom preset tagged custom");
	check(presetSettings(PRESET_CUSTOM).wheelMode == WHEEL_PAN, "custom preset keeps rack defaults");
	Camera invalid;
	invalid.zoomAt(0.f, math::Vec(10.f, 10.f), 0.25f, 4.f);
	invalid.zoomAt(NAN, math::Vec(10.f, 10.f), 0.25f, 4.f);
	check(near(invalid.zoom, 1.f), "invalid zoom factors ignored");

	// Pan
	cam.zoom = 1.f;
	cam.pan = math::Vec(0.f, 0.f);
	cam.panBy(math::Vec(15.f, -5.f));
	check(nearVec(cam.pan, math::Vec(15.f, -5.f)), "pan by screen delta");

	// Fit bounds
	Camera fit;
	math::Rect bounds(0.f, 0.f, 200.f, 100.f);
	math::Rect viewport(0.f, 0.f, 400.f, 400.f);
	fit.fitBounds(bounds, viewport, 0.f, 0.25f, 4.f);
	check(near(fit.zoom, 2.f), "fit zoom");
	check(nearVec(fit.toScreen(bounds.getCenter()), viewport.getCenter()), "fit centers bounds");

	// Center on
	Camera centered;
	centered.zoom = 2.f;
	centered.centerOn(math::Vec(100.f, 50.f), viewport);
	check(nearVec(centered.toScreen(math::Vec(100.f, 50.f)), viewport.getCenter()), "center on world point");

	if (failures) {
		std::fprintf(stderr, "%d navigation test(s) failed\n", failures);
		return 1;
	}
	std::printf("navigation tests passed\n");
	return 0;
}
