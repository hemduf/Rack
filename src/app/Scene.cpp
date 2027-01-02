#include <app/Navigation.hpp>
#include "NavigationStore.hpp"
#include <thread>

#include <osdialog.h>

#include <app/Scene.hpp>
#include <app/Browser.hpp>
#include <app/SettingsWindow.hpp>
#include <app/TipWindow.hpp>
#include <app/MenuBar.hpp>
#include <ui/MenuOverlay.hpp>
#include <app/Toolbar.hpp>
#include <app/NodalView.hpp>
#include <app/ScriptPanel.hpp>
#include <app/MonadPanel.hpp>
#include <app/Toast.hpp>
#include <app/ToolsUI.hpp>
#include <app/PresentationView.hpp>
#include <app/PanelDesigner.hpp>
#include "SceneUiState.hpp"
#include <app/Document.hpp>
#include <app/PanelRuntime.hpp>
#include <app/Subpatch.hpp>
#include <app/SubpatchUI.hpp>
#include <app/Theme.hpp>
#include <ui/common.hpp>
#include <context.hpp>
#include <system.hpp>
#include <network.hpp>
#include <history.hpp>
#include <settings.hpp>
#include <library.hpp>
#include <patch.hpp>
#include <asset.hpp>


namespace rack {
namespace app {


struct ResizeHandle : widget::OpaqueWidget {
	math::Vec size;

	void draw(const DrawArgs& args) override {
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, box.size.x, box.size.y);
		nvgLineTo(args.vg, 0, box.size.y);
		nvgLineTo(args.vg, box.size.x, 0);
		nvgClosePath(args.vg);
		nvgFillColor(args.vg, nvgRGBAf(1, 1, 1, 0.15));
		nvgFill(args.vg);
	}

	void onDragStart(const DragStartEvent& e) override {
		size = APP->window->getSize();
	}

	void onDragMove(const DragMoveEvent& e) override {
		size = size.plus(e.mouseDelta);
		APP->window->setSize(size.round());
	}
};


struct ViewSplitter : widget::OpaqueWidget {
	float* ratio = NULL;
	float contentTop = 0.f;
	float contentHeight = 1.f;

	ViewSplitter() {
		box.size.y = 9.f;
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette p = theme::palette();
		bool active = APP->event->getHoveredWidget() == this || APP->event->getDraggedWidget() == this;

		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(args.vg, p.bg);
		nvgFill(args.vg);

		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, 0.f, 0.5f);
		nvgLineTo(args.vg, box.size.x, 0.5f);
		nvgMoveTo(args.vg, 0.f, box.size.y - 0.5f);
		nvgLineTo(args.vg, box.size.x, box.size.y - 0.5f);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, p.separator);
		nvgStroke(args.vg);

		NVGcolor handle = active ? p.accent : color::alpha(p.muted, 0.45f);
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, box.size.x * 0.5f - 24.f, box.size.y * 0.5f - 2.f, 48.f, 4.f, 2.f);
		nvgFillColor(args.vg, handle);
		nvgFill(args.vg);
	}

	void onDragMove(const DragMoveEvent& e) override {
		if (!ratio || !APP || !APP->scene)
			return;
		float usable = std::max(1.f, contentHeight - box.size.y);
		float y = APP->scene->getMousePos().y;
		*ratio = math::clamp((y - contentTop - box.size.y * 0.5f) / usable, 0.15f, 0.85f);
	}

	void onDoubleClick(const DoubleClickEvent& e) override {
		if (ratio)
			*ratio = 0.5f;
	}
};


struct Scene::Internal {
	ResizeHandle* resizeHandle;
	widget::Widget* toolbar;
	widget::Widget* footer;
	widget::Widget* nodalView;
	widget::Widget* subpatchNav;
	widget::Widget* presentationView;
	widget::Widget* designerView;
	ViewSplitter* splitter;
	float splitRatio = 0.5f;
	math::Rect contentBox;

	double lastAutosaveTime = 0.0;

	bool heldArrowKeys[4] = {};
	bool handMode = false;
};


Scene::Scene() {
	internal = new Internal;

	rackScroll = new RackScrollWidget;
	addChild(rackScroll);

	internal->nodalView = createNodalView();
	internal->nodalView->hide();
	addChild(internal->nodalView);

	internal->splitter = new ViewSplitter;
	internal->splitter->ratio = &internal->splitRatio;
	internal->splitter->hide();
	addChild(internal->splitter);

	internal->subpatchNav = createSubpatchNavBar();
	addChild(internal->subpatchNav);

	rack = rackScroll->rackWidget;

	document = new doc::Document;

	menuBar = createMenuBar();
	addChild(menuBar);

	internal->toolbar = createToolbar();
	addChild(internal->toolbar);

	internal->footer = createFooter();
	addChild(internal->footer);

	browser = browserCreate();
	browser->hide();
	addChild(browser);

	scriptPanel = createScriptPanel();
	scriptPanel->hide();
	addChild(scriptPanel);

	monadPanel = createMonadPanel();
	monadPanel->hide();
	addChild(monadPanel);

	if (settings::showTipsOnLaunch) {
		addChild(tipWindowCreate());
	}

	internal->resizeHandle = new ResizeHandle;
	internal->resizeHandle->box.size = math::Vec(15, 15);
	internal->resizeHandle->hide();
	addChild(internal->resizeHandle);

	internal->presentationView = createPresentationView();
	internal->presentationView->hide();
	addChild(internal->presentationView);

	internal->designerView = createPanelDesignerView();
	internal->designerView->hide();
	addChild(internal->designerView);

	toast = createToastWidget();
	addChild(toast);

	// State is registered with the explicit Scene pointer because APP->scene is
	// not assigned yet while the Scene is being constructed.
	bindPresentationScene(this, internal->presentationView);
	bindDesignerScene(this, internal->designerView);
}


Scene::~Scene() {
	unbindPresentationScene(this);
	unbindDesignerScene(this);
	delete document;
	document = NULL;
	delete internal;
}


math::Rect Scene::getContentBox() {
	if (internal)
		return internal->contentBox;
	return box.zeroPos();
}


math::Vec Scene::getMousePos() {
	return mousePos;
}


bool Scene::isNodalActivePane() {
	int mode = getNodalViewMode();
	if (mode == 1)
		return true;
	if (mode == 2 && internal->nodalView)
		return internal->nodalView->box.contains(getMousePos());
	return false;
}


bool Scene::isSpaceHeld() const {
	if (!APP || !APP->event)
		return false;
	return APP->event->heldKeys.count(GLFW_KEY_SPACE) > 0;
}


bool Scene::isHandMode() const {
	return nav::getSettings().handTool && internal->handMode;
}


void Scene::toggleHandMode() {
	internal->handMode = !internal->handMode;
}


void Scene::clearHeldNavigationKeys() {
	for (int i = 0; i < 4; i++)
		internal->heldArrowKeys[i] = false;
}


bool Scene::isZoomToolHeld() const {
	if (!APP || !APP->event)
		return false;
	if (!APP->event->heldKeys.count(GLFW_KEY_Z))
		return false;
	int mods = APP->window ? APP->window->getMods() : 0;
	return (mods & RACK_MOD_CTRL) == 0;
}


void Scene::panActiveView(math::Vec viewDelta) {
	if (isNodalActivePane())
		nodalViewPanBy(viewDelta);
	else
		rackScroll->panViewBy(viewDelta);
}


void Scene::zoomActiveViewStep(int direction) {
	if (isNodalActivePane()) {
		nodalViewZoomStep(direction);
	}
	else {
		float zoom = nav::steppedZoom(rackScroll->getZoom(), direction);
		rackScroll->setZoom(zoom);
	}
}


void Scene::resetActiveViewZoom() {
	if (isNodalActivePane())
		nodalViewResetZoom();
	else
		rackScroll->setZoom(1.f);
}


void Scene::fitActiveViewAll() {
	if (isNodalActivePane())
		nodalViewZoomFit();
	else
		rackScroll->zoomToModules();
}


void Scene::fitActiveViewSelection() {
	if (isNodalActivePane())
		nodalViewFitSelection();
	else
		rackScroll->zoomToSelection();
}


void Scene::updateLayout() {
	if (!internal || !APP || !APP->window)
		return;
	if (internal->presentationView) {
		if (presentationIsActive())
			internal->presentationView->show();
		else
			internal->presentationView->hide();
	}
	if (internal->designerView) {
		internal->designerView->box = math::Rect(0.f, 0.f, box.size.x, box.size.y);
		if (panelDesignerIsActive())
			internal->designerView->show();
		else
			internal->designerView->hide();
	}
	bool fullscreen = APP->window->isFullScreen();
	if (fullscreen) {
		// Auto-reveal the menu bar and toolbar when the pointer is near the top edge.
		float topRevealH = menuBar->box.size.y + internal->toolbar->box.size.y;
		if (mousePos.y < topRevealH) {
			menuBar->show();
			internal->toolbar->show();
		}
		else {
			menuBar->hide();
			internal->toolbar->hide();
		}
	}
	else {
		// Always show MenuBar and toolbar if not fullscreen
		menuBar->show();
		internal->toolbar->show();
	}

	internal->resizeHandle->box.pos = box.size.minus(internal->resizeHandle->box.size);

	// Resize owned descendants
	menuBar->box.size.x = box.size.x;
	internal->toolbar->box.size.x = box.size.x;
	internal->toolbar->box.pos = math::Vec(0.f, menuBar->box.size.y);
	internal->footer->box.size.x = box.size.x;
	internal->footer->box.pos = math::Vec(0.f, box.size.y - internal->footer->box.size.y);

	float contentTop = fullscreen ? 0.f : (menuBar->box.size.y + internal->toolbar->box.size.y);
	float footerTop = box.size.y - internal->footer->box.size.y;
	float panelH = 0.f;
	if (scriptPanel && scriptPanel->isVisible()) {
		float maxH = std::max(170.f, (footerTop - contentTop) * 0.72f);
		panelH = math::clamp(scriptPanelHeight(), 170.f, maxH);
		scriptPanelSetHeight(panelH);
		scriptPanel->box = math::Rect(0.f, footerTop - panelH, box.size.x, panelH);
	}
	float contentBottom = footerTop - panelH;
	float contentHeight = std::max(0.f, contentBottom - contentTop);

	// Reserve a docked column when the module browser is pinned.
	float contentX = 0.f;
	float contentWidth = box.size.x;
	if (settings::browserPinned && browser && browser->isVisible()) {
		float sidebarTop = contentTop;
		if (fullscreen) {
			// Keep the docked sidebar below the auto-revealed top chrome.
			sidebarTop = 0.f;
			if (menuBar->isVisible())
				sidebarTop += menuBar->box.size.y;
			if (internal->toolbar->isVisible())
				sidebarTop += internal->toolbar->box.size.y;
		}
		float sidebarWidth = browserSidebarWidth(box.size.x);
		float sidebarHeight = std::max(0.f, contentBottom - sidebarTop);
		browser->box = math::Rect(0.f, sidebarTop, sidebarWidth, sidebarHeight);
		contentX = sidebarWidth;
		contentWidth = std::max(0.f, box.size.x - sidebarWidth);
	}

	// Reserve a docked column on the right for the modeless Monades panel.
	if (monadPanel) {
		bool show = settings::monadPanelOpen && !presentationIsActive() && !panelDesignerIsActive();
		if (show) {
			monadPanel->show();
			float panelWidth = monadPanelSidebarWidth(box.size.x, contentWidth);
			monadPanel->box = math::Rect(std::max(0.f, box.size.x - panelWidth), contentTop, panelWidth, contentHeight);
			contentWidth = std::max(0.f, contentWidth - panelWidth);
		}
		else {
			monadPanel->hide();
		}
	}

	int viewMode = getNodalViewMode();
	internal->splitter->contentTop = contentTop;
	internal->splitter->contentHeight = contentHeight;
	internal->subpatchNav->box.pos = math::Vec(contentX + 12.f, contentTop + 12.f);
	internal->subpatchNav->show();

	if (viewMode == 1) {
		rackScroll->hide();
		internal->nodalView->box = math::Rect(contentX, contentTop, contentWidth, contentHeight);
		internal->nodalView->show();
		internal->splitter->hide();
	}
	else if (viewMode == 2) {
		float splitterH = internal->splitter->box.size.y;
		float usable = std::max(0.f, contentHeight - splitterH);
		float topH = usable * internal->splitRatio;
		rackScroll->box = math::Rect(contentX, contentTop, contentWidth, topH);
		internal->nodalView->box = math::Rect(contentX, contentTop + topH + splitterH, contentWidth, usable - topH);
		internal->splitter->box = math::Rect(contentX, contentTop + topH, contentWidth, splitterH);
		rackScroll->show();
		internal->nodalView->show();
		internal->splitter->show();
	}
	else {
		rackScroll->box = math::Rect(contentX, contentTop, contentWidth, contentHeight);
		rackScroll->show();
		internal->nodalView->hide();
		internal->splitter->hide();
	}

	internal->contentBox = math::Rect(contentX, contentTop, contentWidth, contentHeight);

	// Presentation mode fills the window unless split view with the Script
	// panel is active, in which case the presentation occupies the top area.
	if (internal->presentationView) {
		float presH = box.size.y;
		if (presentationSplitActive() && scriptPanel && scriptPanel->isVisible())
			presH = std::max(48.f, contentBottom);
		internal->presentationView->box = math::Rect(0.f, 0.f, box.size.x, presH);
		if (presentationIsActive() && APP && APP->event) {
			widget::Widget* sel = APP->event->selectedWidget;
			if (!sel || (scriptPanel && !scriptPanel->isVisible() && sel == scriptPanel))
				APP->event->setSelectedWidget(internal->presentationView);
		}
	}

}


void Scene::step() {
	updateLayout();

	// Drop the persistent hand mode when the setting that enables it is disabled.
	if (!nav::getSettings().handTool)
		internal->handMode = false;

	// Autosave periodically
	if (settings::autosaveInterval > 0.0) {
		double time = system::getTime();
		if (time - internal->lastAutosaveTime >= settings::autosaveInterval) {
			internal->lastAutosaveTime = time;
			APP->patch->saveAutosave();
			settings::save();
		}
	}

	// Pan the active canvas view with arrow keys
	math::Vec arrowDelta;
	if (internal->heldArrowKeys[0]) {
		arrowDelta.x -= 1;
	}
	if (internal->heldArrowKeys[1]) {
		arrowDelta.x += 1;
	}
	if (internal->heldArrowKeys[2]) {
		arrowDelta.y -= 1;
	}
	if (internal->heldArrowKeys[3]) {
		arrowDelta.y += 1;
	}

	if (!arrowDelta.isZero() && nav::getSettings().arrowPan && !panelDesignerIsActive() && !presentationIsActive()) {
		int mods = APP->window->getMods();
		float arrowSpeed = 32.f;
		if ((mods & RACK_MOD_MASK) == RACK_MOD_CTRL)
			arrowSpeed /= 4.f;
		if ((mods & RACK_MOD_MASK) == GLFW_MOD_SHIFT)
			arrowSpeed *= 4.f;
		if ((mods & RACK_MOD_MASK) == (RACK_MOD_CTRL | GLFW_MOD_SHIFT))
			arrowSpeed /= 16.f;

		panActiveView(arrowDelta * arrowSpeed);
	}

	if (document)
		document->step();

	browserPreviewWarmTick();

	// Popup when library updates finish downloading.
	if (library::consumeRestartRequested()) {
		if (settings::isPlugin) {
			// A plugin cannot restart the host. Downloaded packages are
			// extracted the next time standalone Rack starts.
			INFO("Plugin updates downloaded; they will be applied on next Rack standalone launch");
		}
		else if (osdialog_message(OSDIALOG_INFO, OSDIALOG_OK_CANCEL, string::translate("MenuBar.library.restart").c_str())) {
			APP->window->close();
			settings::restart = true;
		}
	}

	Widget::step();
}


void Scene::draw(const DrawArgs& args) {
	Widget::draw(args);
}


void Scene::onHover(const HoverEvent& e) {
	mousePos = e.pos;
	if (APP->window->isFullScreen()) {
		float topRevealH = menuBar->box.size.y + internal->toolbar->box.size.y;
		if (mousePos.y < topRevealH) {
			menuBar->show();
			internal->toolbar->show();
		}
	}
	OpaqueWidget::onHover(e);
}


void Scene::onDragHover(const DragHoverEvent& e) {
	mousePos = e.pos;
	OpaqueWidget::onDragHover(e);
}


void Scene::onHoverKey(const HoverKeyEvent& e) {
	// Key commands that override children
	if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
		// DEBUG("key %d '%c' scancode %d keyName '%s' mods %02x", e.key, e.key, e.scancode, e.keyName.c_str(), e.mods);
		if (e.action == GLFW_PRESS && menuBarHandleKey(menuBar, e.key, e.mods)) {
			e.consume(this);
			return;
		}
		if (e.action == GLFW_PRESS && e.isKeyCommand(GLFW_KEY_P, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			if (toolLauncherIsOpen())
				toolLauncherClose();
			else
				toolLauncherOpen();
			e.consume(this);
			return;
		}
		if (e.action == GLFW_PRESS && e.isKeyCommand(GLFW_KEY_T, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			if (toolsManagerIsOpen())
				toolsManagerClose();
			else
				toolsManagerOpen(0);
			e.consume(this);
			return;
		}
		if (e.action == GLFW_PRESS && e.isKeyCommand(GLFW_KEY_F5)) {
			if (panelDesignerIsActive())
				panelDesignerClose();
			presentationToggle();
			e.consume(this);
			return;
		}
		if (e.action == GLFW_PRESS && e.isKeyCommand(GLFW_KEY_F6)) {
			if (panelDesignerIsActive())
				panelDesignerClose();
			else {
				presentationSetActive(false);
				panelDesignerOpen(true, 0);
			}
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_P, RACK_MOD_CTRL | GLFW_MOD_SHIFT) || e.isKeyCommand(GLFW_KEY_T, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_F5) || e.isKeyCommand(GLFW_KEY_F6)) {
			e.consume(this);
			return;
		}
		if (presentationIsActive()) {
			e.consume(this);
			return;
		}
		if (panelDesignerIsActive()) {
			// The panel designer owns all other shortcuts while open.
			e.consume(this);
			return;
		}
		if (nav::getSettings().handTool && e.isKeyCommand(GLFW_KEY_H, 0)) {
			toggleHandMode();
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_J, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			scriptPanelToggle();
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_M, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			monadPanelToggle();
			e.consume(this);
			return;
		}
		for (int i = 0; i < 9; i++) {
			if (e.isKeyCommand(GLFW_KEY_1 + i, RACK_MOD_CTRL | GLFW_MOD_ALT)) {
				if (toolRunFavorite(i)) {
					e.consume(this);
					return;
				}
			}
		}
		if (scriptPanelIsVisible()) {
			if (e.isKeyCommand(GLFW_KEY_GRAVE_ACCENT, RACK_MOD_CTRL)) { scriptPanelToggleSplitConsole(); e.consume(this); return; }
			if (e.isKeyCommand(GLFW_KEY_1, RACK_MOD_CTRL)) { scriptPanelShowTab(0); e.consume(this); return; }
			if (e.isKeyCommand(GLFW_KEY_2, RACK_MOD_CTRL)) { scriptPanelShowTab(1); e.consume(this); return; }
		}
		if (e.isKeyCommand(GLFW_KEY_N, RACK_MOD_CTRL)) {
			APP->patch->loadTemplateDialog();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_Q, RACK_MOD_CTRL)) {
			if (scriptPanelConfirmQuit())
				APP->window->close();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_O, RACK_MOD_CTRL)) {
			APP->patch->loadDialog();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_O, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			APP->patch->revertDialog();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_S, RACK_MOD_CTRL)) {
			APP->patch->saveDialog();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_S, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			APP->patch->saveAsDialog();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL)) {
			APP->history->undo();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			APP->history->redo();
			e.consume(this);
		}
		// Subpatch grouping
		if (e.isKeyCommand(GLFW_KEY_G, RACK_MOD_CTRL)) {
			subpatch::Manager& sm = subpatch::get();
			if (rack->hasSelection() || !sm.selectedSubpatches.empty()) {
				subpatch::groupSelectionAction(rack);
				e.consume(this);
			}
		}
		if (e.isKeyCommand(GLFW_KEY_G, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			subpatch::Manager& sm = subpatch::get();
			if (!sm.selectedSubpatches.empty()) {
				std::vector<int64_t> ids(sm.selectedSubpatches.begin(), sm.selectedSubpatches.end());
				for (int64_t id : ids)
					subpatch::ungroupSubpatchAction(rack, id);
				e.consume(this);
			}
		}
		// Subpatch navigation
		if ((e.mods & GLFW_MOD_ALT) && !(e.mods & RACK_MOD_MASK) && e.key == GLFW_KEY_LEFT) {
			subpatch::navigateBack(subpatch::get());
			subpatchNotifyFocusChanged();
			e.consume(this);
		}
		if ((e.mods & GLFW_MOD_ALT) && !(e.mods & RACK_MOD_MASK) && e.key == GLFW_KEY_RIGHT) {
			subpatch::navigateForward(subpatch::get());
			subpatchNotifyFocusChanged();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_UP, RACK_MOD_CTRL)) {
			subpatch::navigateUp(subpatch::get());
			subpatchNotifyFocusChanged();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_DOWN, RACK_MOD_CTRL) || e.isKeyCommand(GLFW_KEY_ENTER, RACK_MOD_CTRL)) {
			subpatch::Manager& sm = subpatch::get();
			if (!sm.selectedSubpatches.empty()) {
				int64_t id = *sm.selectedSubpatches.begin();
				subpatch::navigateTo(sm, id, true);
				subpatchNotifyFocusChanged();
				e.consume(this);
			}
		}
		bool navRack = nav::getSettings().shortcutsRack;
		bool navDesign = nav::getSettings().shortcutsDesign;
		bool navZoomOut = false;
		bool navZoomIn = false;
		bool navZoom100 = false;
		bool navFitAll = false;
		bool navFitSelection = false;
		if (navRack) {
			navZoomOut |= e.isKeyCommand(GLFW_KEY_MINUS, RACK_MOD_CTRL) || e.isKeyCommand(GLFW_KEY_KP_SUBTRACT, RACK_MOD_CTRL);
			navZoomIn |= e.isKeyCommand(GLFW_KEY_EQUAL, RACK_MOD_CTRL)
				// The user might hold shift to access the + character
				|| e.isKeyCommand(GLFW_KEY_EQUAL, RACK_MOD_CTRL | GLFW_MOD_SHIFT)
				// Numpad + key
				|| e.isKeyCommand(GLFW_KEY_KP_ADD, RACK_MOD_CTRL)
				// Some layouts (e.g. QWERTZ) have a + key, but GLFW doesn't have a macro for it
				|| e.isKeyCommand('+', RACK_MOD_CTRL);
			navZoom100 |= e.isKeyCommand(GLFW_KEY_0, RACK_MOD_CTRL) || e.isKeyCommand(GLFW_KEY_KP_0, RACK_MOD_CTRL);
			navFitAll |= e.isKeyCommand(GLFW_KEY_F4);
		}
		if (navDesign) {
			navZoomOut |= e.isKeyCommand(GLFW_KEY_MINUS, GLFW_MOD_SHIFT) || e.isKeyCommand(GLFW_KEY_KP_SUBTRACT, GLFW_MOD_SHIFT);
			navZoomIn |= e.isKeyCommand(GLFW_KEY_EQUAL, GLFW_MOD_SHIFT) || e.isKeyCommand('+', GLFW_MOD_SHIFT) || e.isKeyCommand(GLFW_KEY_KP_ADD, GLFW_MOD_SHIFT);
			navZoom100 |= e.isKeyCommand(GLFW_KEY_0, GLFW_MOD_SHIFT);
			navFitAll |= e.isKeyCommand(GLFW_KEY_1, GLFW_MOD_SHIFT);
			navFitSelection |= e.isKeyCommand(GLFW_KEY_2, GLFW_MOD_SHIFT);
		}
		if (navZoomOut) {
			zoomActiveViewStep(-1);
			e.consume(this);
		}
		if (navZoomIn) {
			zoomActiveViewStep(1);
			e.consume(this);
		}
		if (navZoom100) {
			resetActiveViewZoom();
			e.consume(this);
		}
		if (navFitAll) {
			fitActiveViewAll();
			e.consume(this);
		}
		if (navFitSelection) {
			fitActiveViewSelection();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_COMMA, RACK_MOD_CTRL)) {
			openSettingsWindow(0);
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_F1)) {
			system::openBrowser("https://vcvrack.com/manual/");
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_F3)) {
			settings::cpuMeter ^= true;
			e.consume(this);
		}

		if (e.isKeyCommand(GLFW_KEY_F11)) {
			APP->window->setFullScreen(!APP->window->isFullScreen());
			// The MenuBar will be hidden when the mouse moves over the RackScrollWidget.
			// menuBar->hide();
			e.consume(this);
		}

		// Module selections
		if (e.isKeyCommand(GLFW_KEY_A, RACK_MOD_CTRL)) {
			rack->selectAll();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_A, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			rack->deselectAll();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_C, RACK_MOD_CTRL)) {
			if (rack->hasSelection() || !subpatch::get().selectedSubpatches.empty()) {
				rack->copyClipboardSelection();
				e.consume(this);
			}
		}
		if (e.isKeyCommand(GLFW_KEY_I, RACK_MOD_CTRL)) {
			if (rack->hasSelection()) {
				rack->resetSelectionAction();
				e.consume(this);
			}
		}
		if (e.isKeyCommand(GLFW_KEY_R, RACK_MOD_CTRL)) {
			if (rack->hasSelection()) {
				rack->randomizeSelectionAction();
				e.consume(this);
			}
		}
		if (e.isKeyCommand(GLFW_KEY_U, RACK_MOD_CTRL)) {
			if (rack->hasSelection()) {
				rack->disconnectSelectionAction();
				e.consume(this);
			}
		}
		if (e.isKeyCommand(GLFW_KEY_E, RACK_MOD_CTRL)) {
			if (rack->hasSelection()) {
				rack->bypassSelectionAction(!rack->isSelectionBypassed());
				e.consume(this);
			}
		}
		if (e.isKeyCommand(GLFW_KEY_D, RACK_MOD_CTRL)) {
			if (rack->hasSelection() || !subpatch::get().selectedSubpatches.empty()) {
				rack->cloneSelectionAction(false);
				e.consume(this);
			}
		}
		if (e.isKeyCommand(GLFW_KEY_D, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			if (rack->hasSelection() || !subpatch::get().selectedSubpatches.empty()) {
				rack->cloneSelectionAction(true);
				e.consume(this);
			}
		}
		if (e.isKeyCommand(GLFW_KEY_DELETE) || e.isKeyCommand(GLFW_KEY_BACKSPACE)) {
			if (rack->hasSelection() || !subpatch::get().selectedSubpatches.empty()) {
				rack->deleteSelectionAction();
				e.consume(this);
			}
		}
	}

	// Give a focused custom panel the first chance to consume arrow keys.
	if ((e.action == GLFW_PRESS || e.action == GLFW_RELEASE) &&
	    (e.key == GLFW_KEY_LEFT || e.key == GLFW_KEY_RIGHT || e.key == GLFW_KEY_UP || e.key == GLFW_KEY_DOWN)) {
		panel::Manager* pm = (document) ? document->panels() : NULL;
		if (pm && pm->focusedPanel() != 0) {
			OpaqueWidget::onHoverKey(e);
			if (e.isConsumed())
				return;
		}
	}

	// Scroll RackScrollWidget with arrow keys, unless a menu/overlay owns keyboard navigation.
	bool menuOverlayOpen = false;
	for (widget::Widget* child : children) {
		ui::MenuOverlay* overlay = dynamic_cast<ui::MenuOverlay*>(child);
		if (overlay && overlay->isModal() && child->isVisible() && !child->requestedDelete) {
			menuOverlayOpen = true;
			break;
		}
	}
	if (!menuOverlayOpen && (e.action == GLFW_PRESS || e.action == GLFW_RELEASE)) {
		if (e.key == GLFW_KEY_LEFT) {
			internal->heldArrowKeys[0] = (e.action == GLFW_PRESS);
			e.consume(this);
		}
		if (e.key == GLFW_KEY_RIGHT) {
			internal->heldArrowKeys[1] = (e.action == GLFW_PRESS);
			e.consume(this);
		}
		if (e.key == GLFW_KEY_UP) {
			internal->heldArrowKeys[2] = (e.action == GLFW_PRESS);
			e.consume(this);
		}
		if (e.key == GLFW_KEY_DOWN) {
			internal->heldArrowKeys[3] = (e.action == GLFW_PRESS);
			e.consume(this);
		}
	}

	if (e.isConsumed())
		return;
	OpaqueWidget::onHoverKey(e);
	if (e.isConsumed())
		return;

	// Key commands that can be overridden by children
	if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
		// Alternative key command for exiting fullscreen, since F11 doesn't work reliably on Mac due to "Show desktop" OS binding.
		if (e.isKeyCommand(GLFW_KEY_ESCAPE, 0)) {
			if (internal->handMode) {
				internal->handMode = false;
				e.consume(this);
			}
			else if (APP->window->isFullScreen()) {
				APP->window->setFullScreen(false);
				e.consume(this);
			}
			else if (subpatch::get().focus != 0) {
				subpatch::navigateUp(subpatch::get());
				subpatchNotifyFocusChanged();
				e.consume(this);
			}
		}
		if (e.isKeyCommand(GLFW_KEY_ENTER, 0) || e.isKeyCommand(GLFW_KEY_KP_ENTER, 0)) {
			subpatch::Manager& sm = subpatch::get();
			if (!sm.selectedSubpatches.empty()) {
				int64_t id = *sm.selectedSubpatches.begin();
				subpatch::navigateTo(sm, id, true);
				subpatchNotifyFocusChanged();
				e.consume(this);
			}
		}
		// Cycle through sibling modules and subpatches
		if ((e.key == GLFW_KEY_TAB || e.key == GLFW_KEY_RIGHT_BRACKET) && e.action == GLFW_PRESS) {
			subpatch::Manager& sm = subpatch::get();
			int64_t focus = sm.subpatches.count(sm.focus) ? sm.focus : 0;
			struct Sibling { int64_t subId = 0; ModuleWidget* mw = NULL; math::Vec pos; };
			std::vector<Sibling> siblings;
			for (int64_t mid : subpatch::childModules(sm, focus)) {
				ModuleWidget* mw = rack->getModule(mid);
				if (!mw)
					continue;
				Sibling s;
				s.mw = mw;
				rack->getNodalPos(mw, &s.pos);
				siblings.push_back(s);
			}
			for (int64_t sid : subpatch::childSubpatches(sm, focus)) {
				Sibling s;
				s.subId = sid;
				s.pos = sm.subpatches[sid].nodalPos;
				siblings.push_back(s);
			}
			if (!siblings.empty()) {
				std::sort(siblings.begin(), siblings.end(), [](const Sibling& a, const Sibling& b) {
					if (a.pos.x != b.pos.x)
						return a.pos.x < b.pos.x;
					return a.pos.y < b.pos.y;
				});
				int cur = -1;
				for (int i = 0; i < (int) siblings.size(); i++) {
					if ((siblings[i].mw && rack->isSelected(siblings[i].mw)) ||
					    (siblings[i].subId && sm.selectedSubpatches.count(siblings[i].subId)))
						cur = i;
				}
				int dir = (e.mods & GLFW_MOD_SHIFT) ? -1 : 1;
				int next = cur < 0 ? 0 : (cur + dir + (int) siblings.size()) % (int) siblings.size();
				rack->deselectAll();
				sm.selectedSubpatches.clear();
				if (siblings[next].mw)
					rack->select(siblings[next].mw, true);
				else
					subpatch::selectSubpatch(sm, siblings[next].subId, true);
				e.consume(this);
			}
		}
		if (e.isKeyCommand(GLFW_KEY_V, RACK_MOD_CTRL | GLFW_MOD_SHIFT)) {
			toggleNodalView();
			e.consume(this);
		}
		if (e.isKeyCommand(GLFW_KEY_V, RACK_MOD_CTRL)) {
			rack->pasteClipboardAction();
			e.consume(this);
		}
		if (!e.isConsumed() && (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER))) {
			browser->show();
			e.consume(this);
		}
	}
}


void Scene::onPathDrop(const PathDropEvent& e) {
	if (e.paths.size() >= 1) {
		const std::string& path = e.paths[0];
		std::string extension = system::getExtension(path);

		if (extension == ".vcv") {
			APP->patch->loadPathDialog(path);
			e.consume(this);
			return;
		}
		if (extension == ".vcvs") {
			APP->scene->rack->loadSelection(path);
			e.consume(this);
			return;
		}
	}

	OpaqueWidget::onPathDrop(e);
}


} // namespace app
} // namespace rack
