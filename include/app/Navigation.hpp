#pragma once
#include <math.hpp>


namespace rack {
namespace app {
namespace nav {


/** User-facing navigation profiles. */
enum Preset {
	PRESET_RACK = 0,
	PRESET_MODERN = 1,
	PRESET_CUSTOM = 2,
};


/** How the unmodified mouse wheel behaves. */
enum WheelMode {
	/** Wheel scrolls/pans, Command/Ctrl + wheel zooms. */
	WHEEL_PAN = 0,
	/** Wheel zooms, Command/Ctrl + wheel scrolls/pans. */
	WHEEL_ZOOM = 1,
};


/** Point of the view kept fixed while zooming with the wheel/buttons. */
enum ZoomPivot {
	PIVOT_POINTER = 0,
	PIVOT_CENTER = 1,
};


/** All persisted canvas navigation preferences. */
struct Settings {
	int preset = PRESET_RACK;
	int wheelMode = WHEEL_PAN;
	bool invertZoom = false;
	int zoomPivot = PIVOT_POINTER;
	bool panMiddleDrag = true;
	bool panRightDrag = false;
	bool panSpaceDrag = false;
	bool handTool = false;
	bool arrowPan = true;
	bool shortcutsRack = true;
	bool shortcutsModern = false;
	bool zoomRangeWide = false;
};


/** Returns the built-in profile settings. */
PRIVATE Settings presetSettings(int preset);
/** Replaces `settings` with a built-in profile, or only marks it custom. */
PRIVATE void applyPreset(Settings& settings, int preset);
PRIVATE void markCustom(Settings& settings);

PRIVATE float minZoom(const Settings& settings);
PRIVATE float maxZoom(const Settings& settings);

/** Returns true when the wheel should zoom for the given Command/Ctrl state. */
PRIVATE bool wheelZooms(const Settings& settings, bool commandHeld);

/** Returns the multiplicative zoom factor for a wheel/trackpad scroll delta. */
PRIVATE float scrollZoomFactor(const Settings& settings, float scrollDeltaY);

/** Returns the next zoom on Rack's sqrt(2) ladder. `direction > 0` zooms in. */
PRIVATE float steppedZoom(float zoom, int direction);

/** Camera transform where `screen = world * zoom + pan`. */
struct Camera {
	float zoom = 1.f;
	math::Vec pan = math::Vec(0.f, 0.f);

	math::Vec toScreen(math::Vec world) const;
	math::Vec toWorld(math::Vec screen) const;
	/** Pans by a screen-space delta. */
	void panBy(math::Vec screenDelta);
	/** Multiplies zoom while keeping `pivot` (screen space) fixed. */
	void zoomAt(float factor, math::Vec pivot, float minZoom, float maxZoom);
	/** Sets zoom while keeping `pivot` (screen space) fixed. */
	void setZoomAt(float newZoom, math::Vec pivot, float minZoom, float maxZoom);
	/** Fits `bounds` (world space) inside `viewport` (screen space). */
	void fitBounds(math::Rect bounds, math::Rect viewport, float padding, float minZoom, float maxZoom);
	/** Centers `world` in `viewport` without changing zoom. */
	void centerOn(math::Vec world, math::Rect viewport);
};


} // namespace nav
} // namespace app
} // namespace rack
