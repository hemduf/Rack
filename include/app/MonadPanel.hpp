#pragma once
#include <app/common.hpp>
#include <cstdint>
#include <nanovg.h>
#include <string>
#include <widget/Widget.hpp>


namespace rack {
namespace app {


/** Creates the modeless right-docked Monades panel owned by Scene. */
PRIVATE widget::Widget* createMonadPanel();
PRIVATE bool monadPanelIsVisible();
PRIVATE void monadPanelShow();
PRIVATE void monadPanelHide();
PRIVATE void monadPanelToggle();
/** Opens the panel on a specific monad group. */
PRIVATE void monadPanelOpenGroup(const std::string& groupId);
/** Opens the panel on the group of a module (or opens the panel if unlinked). */
PRIVATE void monadPanelOpenModule(int64_t moduleId);
/** Clamped docked width for a scene width and the width available after left sidebars. */
PRIVATE float monadPanelSidebarWidth(float sceneWidth, float availableWidth = -1.f);
/** Draws group outlines and name badges in RackWidget local coordinates. */
PRIVATE void monadPanelDrawRackOverlay(NVGcontext* vg);


} // namespace app
} // namespace rack
