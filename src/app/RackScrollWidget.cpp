#include <app/Navigation.hpp>
#include "NavigationStore.hpp"
#include <app/RackScrollWidget.hpp>
#include <app/Scene.hpp>
#include <app/Subpatch.hpp>
#include <widget/event.hpp>
#include <app/RackWidget.hpp>
#include <app/ModuleWidget.hpp>
#include <app/PortWidget.hpp>
#include <window/Window.hpp>
#include <context.hpp>
#include <settings.hpp>


namespace rack {
namespace app {


struct RackScrollWidget::Internal {
	/** For viewport expanding */
	float oldZoom = 0.f;
	math::Vec oldOffset;
	/** Guided pan drag state */
	bool panGesture = false;
	bool rightPanPending = false;
	bool rightPanMoved = false;
	math::Vec rightPanAccum;
	bool syntheticRightClick = false;
};


static math::Vec rackScrollPivot(RackScrollWidget* widget, math::Vec pointer) {
	if (nav::getSettings().zoomPivot == nav::PIVOT_CENTER)
		return widget->getSize().div(2.f);
	return pointer;
}


static bool rackScrollSpacePanActive() {
	if (!APP || !APP->scene)
		return false;
	if (APP->scene->isHandMode())
		return true;
	return nav::getSettings().panSpaceDrag && APP->scene->isSpaceHeld();
}


RackScrollWidget::RackScrollWidget() {
	internal = new Internal;

	zoomWidget = new widget::ZoomWidget;
	container->addChild(zoomWidget);

	rackWidget = new RackWidget;
	rackWidget->box.size = RACK_OFFSET.mult(2);
	zoomWidget->addChild(rackWidget);

	reset();
}


RackScrollWidget::~RackScrollWidget() {
	delete internal;
}


void RackScrollWidget::reset() {
	offset = RACK_OFFSET * zoomWidget->getZoom() - math::Vec(30, 30);
}


math::Vec RackScrollWidget::getGridOffset() {
	return (offset / zoomWidget->getZoom() - RACK_OFFSET) / RACK_GRID_SIZE;
}


void RackScrollWidget::setGridOffset(math::Vec gridOffset) {
	offset = (gridOffset * RACK_GRID_SIZE + RACK_OFFSET) * zoomWidget->getZoom();
}


float RackScrollWidget::getZoom() {
	return zoomWidget->getZoom();
}


void RackScrollWidget::panViewBy(math::Vec viewDelta) {
	offset = offset.plus(viewDelta);
}


void RackScrollWidget::zoomToSelection() {
	bool found = false;
	math::Rect bound;
	auto addModule = [&](ModuleWidget* mw) {
		if (!mw)
			return;
		bound = found ? bound.expand(mw->box) : mw->box;
		found = true;
	};
	for (ModuleWidget* mw : rackWidget->getSelected())
		addModule(mw);
	// Also include modules inside selected subpatches.
	subpatch::Manager& sm = subpatch::get();
	for (int64_t sid : sm.selectedSubpatches) {
		for (int64_t mid : subpatch::subtreeModules(sm, sid))
			addModule(rackWidget->getModule(mid));
	}
	if (!found) {
		zoomToModules();
		return;
	}
	zoomToBound(bound);
}


void RackScrollWidget::setZoom(float zoom) {
	setZoom(zoom, getSize().div(2));
}


void RackScrollWidget::setZoom(float zoom, math::Vec pivot) {
	zoom = math::clamp(zoom, nav::minZoom(nav::getSettings()), nav::maxZoom(nav::getSettings()));

	offset = (offset + pivot) * (zoom / zoomWidget->getZoom()) - pivot;
	zoomWidget->setZoom(zoom);
}


void RackScrollWidget::zoomToModules() {
	widget::Widget* moduleContainer = rackWidget->getModuleContainer();
	math::Rect bound = moduleContainer->getChildrenBoundingBox();
	zoomToBound(bound);
}


void RackScrollWidget::zoomToBound(math::Rect bound) {
	if (!bound.pos.isFinite())
		return;
	bound = bound.grow(math::Vec(24, 24));
	math::Vec size = getSize();
	float zoom = std::min(size.x / bound.size.x, size.y / bound.size.y);
	zoom = math::clamp(zoom, nav::minZoom(nav::getSettings()), nav::maxZoom(nav::getSettings()));
	offset = bound.getCenter() * zoom - size / 2;
	zoomWidget->setZoom(zoom);
}


void RackScrollWidget::step() {
	float zoom = getZoom();

	// Compute module bounding box
	math::Rect moduleBox = rackWidget->getModuleContainer()->getChildrenBoundingBox();
	if (!moduleBox.size.isFinite())
		moduleBox = math::Rect(RACK_OFFSET, math::Vec(0, 0));

	// Expand moduleBox by a screen size
	math::Rect scrollBox = moduleBox;
	scrollBox.pos = scrollBox.pos.mult(zoom);
	scrollBox.size = scrollBox.size.mult(zoom);
	scrollBox = scrollBox.grow(box.size.mult(0.9));

	// Expand to the current viewport box so that moving modules (and thus changing the module bounding box) doesn't clamp the scroll offset.
	if (zoom == internal->oldZoom) {
		math::Rect viewportBox;
		viewportBox.pos = internal->oldOffset;
		viewportBox.size = box.size;
		scrollBox = scrollBox.expand(viewportBox);
	}

	// Reposition widgets
	zoomWidget->box = scrollBox;
	rackWidget->box.pos = scrollBox.pos.div(zoom).neg();

	// Scroll rack if dragging certain widgets near the edge of the screen
	math::Vec pos = APP->scene->mousePos - box.pos;
	math::Rect viewport = getViewport(box.zeroPos());
	widget::Widget* dw = APP->event->getDraggedWidget();
	bool overPinnedSidebar = false;
	if (settings::browserPinned && APP->scene && APP->scene->browser && APP->scene->browser->isVisible())
		overPinnedSidebar = APP->scene->browser->box.contains(APP->scene->mousePos);
	if (APP->scene && APP->scene->monadPanel && APP->scene->monadPanel->isVisible() &&
	    APP->scene->monadPanel->box.contains(APP->scene->mousePos))
		overPinnedSidebar = true;
	if (!overPinnedSidebar && dw && APP->event->dragButton == GLFW_MOUSE_BUTTON_LEFT &&
		(dynamic_cast<RackWidget*>(dw) || dynamic_cast<ModuleWidget*>(dw) || dynamic_cast<PortWidget*>(dw))) {
		float margin = 1.0;
		float speed = 15.0;
		if (pos.x <= viewport.pos.x + margin)
			offset.x -= speed;
		if (pos.x >= viewport.pos.x + viewport.size.x - margin)
			offset.x += speed;
		if (pos.y <= viewport.pos.y + margin)
			offset.y -= speed;
		if (pos.y >= viewport.pos.y + viewport.size.y - margin)
			offset.y += speed;
	}

	// Hide scrollbars if fullscreen
	hideScrollbars = APP->window->isFullScreen();

	ScrollWidget::step();

	internal->oldOffset = offset;
	internal->oldZoom = zoom;
}


void RackScrollWidget::draw(const DrawArgs& args) {
	ScrollWidget::draw(args);
}


void RackScrollWidget::onHoverKey(const HoverKeyEvent& e) {
	ScrollWidget::onHoverKey(e);
}


void RackScrollWidget::onHoverScroll(const HoverScrollEvent& e) {
	int mods = APP->window->getMods();
	bool doZoom = nav::wheelZooms(nav::getSettings(), (mods & RACK_MOD_CTRL) != 0);

	if (doZoom) {
		// Dispatch to children first and zoom only if they don't consume
		OpaqueWidget::onHoverScroll(e);
		if (e.isConsumed())
			return;
		// Increase zoom
		float zoom = getZoom() * nav::scrollZoomFactor(nav::getSettings(), e.scrollDelta.y);
		setZoom(zoom, rackScrollPivot(this, e.pos));
		e.consume(this);
		return;
	}

	ScrollWidget::onHoverScroll(e);
}


void RackScrollWidget::onHover(const HoverEvent& e) {
	ScrollWidget::onHover(e);

	// Hide menu bar if fullscreen and moving mouse over the RackScrollWidget
	if (APP->window->isFullScreen()) {
		APP->scene->menuBar->hide();
	}
}


void RackScrollWidget::onButton(const ButtonEvent& e) {
	if (internal->syntheticRightClick) {
		ScrollWidget::onButton(e);
		return;
	}

	if (e.action == GLFW_PRESS) {
		// Design Z+click zoom tool
		if (nav::getSettings().shortcutsDesign && APP->scene && APP->scene->isZoomToolHeld() && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			int dir = (e.mods & GLFW_MOD_ALT) ? -1 : 1;
			setZoom(nav::steppedZoom(getZoom(), dir), e.pos);
			e.consume(this);
			return;
		}
		// Hand tool / Space-drag pan intercepts left clicks before modules
		if (e.button == GLFW_MOUSE_BUTTON_LEFT && rackScrollSpacePanActive()) {
			internal->panGesture = true;
			e.consume(this);
			return;
		}
		// Middle-drag pan
		if (e.button == GLFW_MOUSE_BUTTON_MIDDLE) {
			if (nav::getSettings().panMiddleDrag) {
				internal->panGesture = true;
			}
			e.consume(this);
			return;
		}
		// Right-drag pan, synthesized right click when not dragged
		if (e.button == GLFW_MOUSE_BUTTON_RIGHT && nav::getSettings().panRightDrag) {
			internal->panGesture = true;
			internal->rightPanPending = true;
			internal->rightPanMoved = false;
			internal->rightPanAccum = math::Vec(0.f, 0.f);
			e.consume(this);
			return;
		}
		// Zoom in/out with extra mouse buttons
		if (nav::getSettings().shortcutsRack && e.button == GLFW_MOUSE_BUTTON_4) {
			float zoom = getZoom() * std::pow(2.f, -0.5f);
			setZoom(zoom, rackScrollPivot(this, e.pos));
			e.consume(this);
			return;
		}
		if (nav::getSettings().shortcutsRack && e.button == GLFW_MOUSE_BUTTON_5) {
			float zoom = getZoom() * std::pow(2.f, 0.5f);
			setZoom(zoom, rackScrollPivot(this, e.pos));
			e.consume(this);
			return;
		}
	}
	else if (e.action == GLFW_RELEASE) {
		if (internal->rightPanPending && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
			bool moved = internal->rightPanMoved;
			internal->rightPanPending = false;
			internal->rightPanMoved = false;
			internal->panGesture = false;
			e.consume(this);
			if (!moved) {
				// Replay the right click now that we know it was not a pan.
				internal->syntheticRightClick = true;
				widget::EventContext cPress;
				ButtonEvent press = e;
				press.context = &cPress;
				press.action = GLFW_PRESS;
				ScrollWidget::onButton(press);
				widget::EventContext cRelease;
				ButtonEvent release = e;
				release.context = &cRelease;
				release.action = GLFW_RELEASE;
				ScrollWidget::onButton(release);
				internal->syntheticRightClick = false;
			}
			return;
		}
	}

	ScrollWidget::onButton(e);
}


void RackScrollWidget::onDragStart(const DragStartEvent& e) {
	// Pan drags are tracked from onButton().
	if (internal->panGesture)
		return;
	ScrollWidget::onDragStart(e);
}


void RackScrollWidget::onDragMove(const DragMoveEvent& e) {
	if (!internal->panGesture)
		return;
	if (internal->rightPanPending) {
		if (!internal->rightPanMoved) {
			internal->rightPanAccum = internal->rightPanAccum.plus(e.mouseDelta);
			if (internal->rightPanAccum.norm() <= 4.f)
				return;
			internal->rightPanMoved = true;
			math::Vec delta = internal->rightPanAccum;
			internal->rightPanAccum = math::Vec(0.f, 0.f);
			offset = offset.minus(delta);
			return;
		}
	}
	offset = offset.minus(e.mouseDelta);
}


void RackScrollWidget::onDragEnd(const DragEndEvent& e) {
	if (internal->panGesture) {
		internal->panGesture = false;
		internal->rightPanPending = false;
		internal->rightPanMoved = false;
	}
}


} // namespace app
} // namespace rack
