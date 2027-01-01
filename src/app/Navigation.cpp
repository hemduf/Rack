#include <app/Navigation.hpp>

#include <algorithm>
#include <cmath>


namespace rack {
namespace app {
namespace nav {


Settings presetSettings(int preset) {
	int normalized = (preset == PRESET_DESIGN) ? PRESET_DESIGN : ((preset == PRESET_CUSTOM) ? PRESET_CUSTOM : PRESET_RACK);
	Settings s;
	s.preset = normalized;
	if (normalized == PRESET_DESIGN) {
		s.wheelMode = WHEEL_PAN;
		s.invertZoom = false;
		s.zoomPivot = PIVOT_POINTER;
		s.panMiddleDrag = true;
		s.panRightDrag = false;
		s.panSpaceDrag = true;
		s.handTool = true;
		s.arrowPan = true;
		s.shortcutsRack = true;
		s.shortcutsDesign = true;
		s.zoomRangeWide = false;
	}
	else {
		s.wheelMode = WHEEL_PAN;
		s.invertZoom = false;
		s.zoomPivot = PIVOT_POINTER;
		s.panMiddleDrag = true;
		s.panRightDrag = false;
		s.panSpaceDrag = false;
		s.handTool = false;
		s.arrowPan = true;
		s.shortcutsRack = true;
		s.shortcutsDesign = false;
		s.zoomRangeWide = false;
	}
	return s;
}


void applyPreset(Settings& settings, int preset) {
	if (preset == PRESET_RACK || preset == PRESET_DESIGN) {
		settings = presetSettings(preset);
	}
	else {
		settings.preset = PRESET_CUSTOM;
	}
}


void markCustom(Settings& settings) {
	settings.preset = PRESET_CUSTOM;
}


float minZoom(const Settings& settings) {
	return settings.zoomRangeWide ? 0.1f : 0.25f;
}


float maxZoom(const Settings& settings) {
	return settings.zoomRangeWide ? 8.f : 4.f;
}


bool wheelZooms(const Settings& settings, bool commandHeld) {
	bool doZoom = commandHeld;
	if (settings.wheelMode == WHEEL_ZOOM)
		doZoom = !doZoom;
	return doZoom;
}


float scrollZoomFactor(const Settings& settings, float scrollDeltaY) {
	if (!std::isfinite(scrollDeltaY))
		return 1.f;
	float zoomDelta = scrollDeltaY / 50.f / 4.f;
	if (settings.invertZoom)
		zoomDelta *= -1.f;
	return std::pow(2.f, zoomDelta);
}


float steppedZoom(float zoom, int direction) {
	if (!(zoom > 0.f) || !std::isfinite(zoom))
		zoom = 1.f;
	float l = std::log2(zoom);
	if (direction > 0)
		l = (std::floor(l * 2.f + 0.01f) + 1.f) / 2.f;
	else
		l = (std::ceil(l * 2.f - 0.01f) - 1.f) / 2.f;
	return std::pow(2.f, l);
}


math::Vec Camera::toScreen(math::Vec world) const {
	return world.mult(zoom).plus(pan);
}


math::Vec Camera::toWorld(math::Vec screen) const {
	float safeZoom = (zoom > 0.f && std::isfinite(zoom)) ? zoom : 1.f;
	return screen.minus(pan).div(safeZoom);
}


void Camera::panBy(math::Vec screenDelta) {
	pan = pan.plus(screenDelta);
}


void Camera::zoomAt(float factor, math::Vec pivot, float minZoomValue, float maxZoomValue) {
	if (!(factor > 0.f) || !std::isfinite(factor))
		return;
	setZoomAt(zoom * factor, pivot, minZoomValue, maxZoomValue);
}


void Camera::setZoomAt(float newZoom, math::Vec pivot, float minZoomValue, float maxZoomValue) {
	if (!(newZoom > 0.f) || !std::isfinite(newZoom))
		return;
	newZoom = math::clamp(newZoom, minZoomValue, maxZoomValue);
	math::Vec world = toWorld(pivot);
	zoom = newZoom;
	pan = pivot.minus(world.mult(zoom));
}


void Camera::fitBounds(math::Rect bounds, math::Rect viewport, float padding, float minZoomValue, float maxZoomValue) {
	if (!bounds.pos.isFinite() || !bounds.size.isFinite())
		return;
	if (!(viewport.size.x > 0.f) || !(viewport.size.y > 0.f))
		return;
	bounds = bounds.grow(math::Vec(padding, padding));
	float sx = bounds.size.x > 0.f ? viewport.size.x / bounds.size.x : maxZoomValue;
	float sy = bounds.size.y > 0.f ? viewport.size.y / bounds.size.y : maxZoomValue;
	zoom = math::clamp(std::min(sx, sy), minZoomValue, maxZoomValue);
	pan = viewport.getCenter().minus(bounds.getCenter().mult(zoom));
}


void Camera::centerOn(math::Vec world, math::Rect viewport) {
	pan = viewport.getCenter().minus(world.mult(zoom));
}


} // namespace nav
} // namespace app
} // namespace rack
