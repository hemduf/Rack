#pragma once
#include <app/common.hpp>
#include <widget/OpaqueWidget.hpp>
#include <app/RackScrollWidget.hpp>
#include <app/RackWidget.hpp>


namespace rack {
namespace app {

namespace doc {
struct Document;
}


struct Scene : widget::OpaqueWidget {
	struct Internal;
	Internal* internal;

	// Convenience variables for accessing important widgets
	RackScrollWidget* rackScroll;
	RackWidget* rack;
	widget::Widget* menuBar;
	widget::Widget* browser;

	/** The last mouse position in the Scene.
	DEPRECATED. Use getMousePos() instead.
	*/
	math::Vec mousePos;

	PRIVATE Scene();
	PRIVATE ~Scene();
	/** Script console panel owned by the scene (stored internally to keep Scene layout stable). */
	widget::Widget* getScriptPanel() const;
	/** Document owned by the scene (stored internally to keep Scene layout stable). */
	doc::Document* getDocument() const;
	/** Recomputes workspace/overlay layout and visibility from current interface state. */
	void updateLayout();
	/** Visible workspace rectangle (excludes menu/toolbar, footer, script console and pinned sidebar). */
	math::Rect getContentBox();
	math::Vec getMousePos();
	/** Returns true when keyboard/pointer navigation should target the Nodal view. */
	bool isNodalActivePane();
	/** Navigation modifier/key state shared by all canvas views. */
	bool isSpaceHeld() const;
	bool isHandMode() const;
	/** Drops held-key pan state (called when the window loses focus/pointer). */
	void clearHeldNavigationKeys();
	void toggleHandMode();
	bool isZoomToolHeld() const;
	/** Applies navigation commands to the active canvas view (Eurorack or Nodal). */
	void panActiveView(math::Vec viewDelta);
	void zoomActiveViewStep(int direction);
	void resetActiveViewZoom();
	void fitActiveViewAll();
	void fitActiveViewSelection();
	void step() override;
	void draw(const DrawArgs& args) override;
	void onHover(const HoverEvent& e) override;
	void onDragHover(const DragHoverEvent& e) override;
	void onHoverKey(const HoverKeyEvent& e) override;
	void onPathDrop(const PathDropEvent& e) override;
};


} // namespace app
} // namespace rack
