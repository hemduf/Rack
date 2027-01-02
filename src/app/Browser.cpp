#include <set>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cctype>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <window/Window.hpp>
#include <asset.hpp>
#include <zstd.h>

#if defined ARCH_WIN
	#include <process.h>
#else
	#include <unistd.h>
#endif

#include <app/Browser.hpp>
#include <app/Theme.hpp>
#include <widget/OpaqueWidget.hpp>
#include <widget/TransparentWidget.hpp>
#include <widget/ZoomWidget.hpp>
#include <ui/MenuOverlay.hpp>
#include <ui/MenuHeader.hpp>
#include <ui/ScrollWidget.hpp>
#include <ui/SequentialLayout.hpp>
#include <ui/Label.hpp>
#include <ui/Slider.hpp>
#include <ui/TextField.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuSeparator.hpp>
#include <ui/Button.hpp>
#include <ui/ChoiceButton.hpp>
#include <ui/RadioButton.hpp>
#include <ui/Icon.hpp>
#include <ui/OptionButton.hpp>
#include <ui/ProgressBar.hpp>
#include <ui/Tooltip.hpp>
#include <app/ModuleWidget.hpp>
#include <app/Scene.hpp>
#include <plugin.hpp>
#include <context.hpp>
#include <engine/Engine.hpp>
#include <plugin/Model.hpp>
#include <string.hpp>
#include <history.hpp>
#include <settings.hpp>
#include <system.hpp>
#include <tag.hpp>
#include <helpers.hpp>
#include "BrowserSearchIndex.hpp"
#include <componentlibrary.hpp>

#include "../UiCaches.hpp"
#include "../ui/MenuState.hpp"
#include "BrowserInternal.hpp"


namespace rack {
namespace app {
namespace browser {


struct Browser;
static std::mutex openBrowsersMutex;
static std::vector<Browser*> openBrowsers;
static std::atomic<uint64_t> nextWarmClientId{1};

/** Stable priority keys (plugin slug, model slug) for the background preview
cache service. Defined in BrowserPreview.cpp; kept out of BrowserInternal.hpp
to avoid exposing a raw plugin::Model* across asynchronous work. */
void previewWarmServiceUpdateKeys(uint64_t clientId, bool active,
	const std::vector<std::pair<std::string, std::string>>& priorityKeys, bool interactive);

/** Caller holds plugin::PluginLock. Pointer comparison only, so a stale Model*
cannot be dereferenced. */
static bool modelRegisteredLocked(plugin::Model* model) {
	if (!model)
		return false;
	for (plugin::Plugin* plugin : plugin::plugins) {
		if (!plugin)
			continue;
		for (plugin::Model* candidate : plugin->models) {
			if (candidate == model)
				return true;
		}
	}
	return false;
}

constexpr float kResizeGutter = 9.f;


static void registerOpenBrowser(Browser* browser) {
	if (!browser)
		return;
	std::lock_guard<std::mutex> lock(openBrowsersMutex);
	openBrowsers.push_back(browser);
}


static void unregisterOpenBrowser(Browser* browser) {
	if (!browser)
		return;
	std::lock_guard<std::mutex> lock(openBrowsersMutex);
	openBrowsers.erase(std::remove(openBrowsers.begin(), openBrowsers.end(), browser), openBrowsers.end());
}


static void buildModelSearchFields(plugin::Model* model, std::string fields[SEARCH_FIELD_COUNT]) {
	std::string tagStr;
	for (int tagId : model->tagIds) {
		if (settings::language != "en") {
			tagStr += string::translate("tag." + tag::getTag(tagId), settings::language);
			tagStr += " ";
		}
		for (const std::string& tagAlias : tag::tagAliases[tagId]) {
			tagStr += tagAlias;
			tagStr += " ";
		}
	}
	const settings::ModuleInfo* mi = settings::getModuleInfo(model->plugin->slug, model->slug);
	fields[SEARCH_FIELD_BRAND] = model->plugin->brand;
	fields[SEARCH_FIELD_PLUGIN] = model->plugin->name;
	fields[SEARCH_FIELD_NAME] = model->name;
	fields[SEARCH_FIELD_DESCRIPTION] = model->description;
	fields[SEARCH_FIELD_TAGS] = tagStr;
	fields[SEARCH_FIELD_KEYWORDS] = mi ? mi->keywords : "";
}


static void markBrowserMetadataChanged(Browser* browser);


static ModuleWidget* chooseModel(plugin::Model* model, Browser* ownerBrowser, bool keepBrowser = false, bool addAtCenter = false) {
	// Record usage
	settings::ModuleInfo& mi = settings::moduleInfos[model->plugin->slug][model->slug];
	mi.added++;
	mi.lastAdded = system::getUnixTime();
	markBrowserMetadataChanged(ownerBrowser);

	history::ComplexAction* h = new history::ComplexAction;
	h->name = string::translate("Browser.history.addModule");

	// Create Module and ModuleWidget
	INFO("Creating module %s", model->getFullName().c_str());
	engine::Module* module = model->createModule();
	APP->engine->addModule(module);

	INFO("Creating module widget %s", model->getFullName().c_str());
	ModuleWidget* moduleWidget = model->createModuleWidget(module);

	APP->scene->rack->deselectAll();
	APP->scene->rack->updateModuleOldPositions();
	if (addAtCenter)
		APP->scene->rack->addModuleAtCenter(moduleWidget);
	else
		APP->scene->rack->addModuleAtMouse(moduleWidget);
	h->push(APP->scene->rack->getModuleDragAction());

	// Load template preset
	moduleWidget->loadTemplate();

	// history::ModuleAdd
	history::ModuleAdd* ha = new history::ModuleAdd;
	// This serializes the module so redoing returns to the current state.
	ha->setModule(moduleWidget);
	h->push(ha);

	APP->history->push(h);

	// Hide the modal Module Browser; keep a pinned sidebar open.
	if (!keepBrowser)
		APP->scene->browser->hide();

	return moduleWidget;
}


// Widgets


struct Browser;


struct BrowserSidebarResize : widget::OpaqueWidget {
	void draw(const DrawArgs& args) override {
		// Same rendering as Scene::ViewSplitter and the Script console splitter,
		// rotated for a vertical docked sidebar.
		NVGcolor bg, fg;
		{
			ui::blendish::ContextLock blendishLock(args.vg);
			const BNDtheme* theme = bndGetTheme();
			bg = theme->menuTheme.innerColor;
			fg = theme->menuItemTheme.textColor;
		}
		bool active = APP && APP->event && (APP->event->getHoveredWidget() == this || APP->event->getDraggedWidget() == this);

		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(args.vg, bg);
		nvgFill(args.vg);

		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, 0.5f, 0.f);
		nvgLineTo(args.vg, 0.5f, box.size.y);
		nvgMoveTo(args.vg, box.size.x - 0.5f, 0.f);
		nvgLineTo(args.vg, box.size.x - 0.5f, box.size.y);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, color::alpha(fg, 0.10f));
		nvgStroke(args.vg);

		NVGcolor handle = active ? theme::palette().accent : color::alpha(fg, 0.28f);
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, box.size.x * 0.5f - 2.f, box.size.y * 0.5f - 28.f, 4.f, 56.f, 2.f);
		nvgFillColor(args.vg, handle);
		nvgFill(args.vg);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			e.consume(this);
			return;
		}
		OpaqueWidget::onButton(e);
	}

	void onDragStart(const DragStartEvent& e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT)
			e.consume(this);
	}

	void onDragMove(const DragMoveEvent& e) override {
		if (e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		float delta = e.mouseDelta.x / getAbsoluteZoom();
		float maxWidth = 720.f;
		if (APP && APP->scene)
			maxWidth = browserSidebarMaxWidth(APP->scene->box.size.x);
		float minWidth = std::min(280.f, maxWidth);
		settings::browserSidebarWidth = math::clamp(settings::browserSidebarWidth + delta, minWidth, maxWidth);
		e.consume(this);
	}

	void onDragEnd(const DragEndEvent& e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT) {
			settings::save();
			e.consume(this);
		}
	}

	void onDoubleClick(const DoubleClickEvent& e) override {
		settings::browserSidebarWidth = 380.f;
		settings::save();
		e.consume(this);
	}
};


struct BrowserOverlay : ui::MenuOverlay {
	BrowserSidebarResize* resizeHandle = NULL;

	BrowserOverlay() {
		setMenuOverlayModal(this, !settings::browserPinned);
	}

	void step() override {
		setMenuOverlayModal(this, !settings::browserPinned);
		if (!isVisible()) {
			if (resizeHandle)
				resizeHandle->hide();
			return;
		}
		if (settings::browserPinned) {
			if (resizeHandle) {
				resizeHandle->box = math::Rect(std::max(0.f, box.size.x - kResizeGutter), 0.f, kResizeGutter, box.size.y);
				resizeHandle->show();
			}
			Widget::step();
		}
		else {
			if (resizeHandle)
				resizeHandle->hide();
			MenuOverlay::step();
		}
	}

	void draw(const DrawArgs& args) override {
		if (settings::browserPinned) {
			Widget::draw(args);
			return;
		}
		MenuOverlay::draw(args);
	}

	void onButton(const ButtonEvent& e) override {
		if (settings::browserPinned) {
			OpaqueWidget::onButton(e);
			return;
		}
		MenuOverlay::onButton(e);
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		if (!settings::browserPinned) {
			MenuOverlay::onHoverKey(e);
			return;
		}
		Widget::onHoverKey(e);
		if (!e.isConsumed() && e.action == GLFW_PRESS && e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			hide();
			e.consume(this);
		}
	}

	void onHide(const HideEvent& e) override;

	void onAction(const ActionEvent& e) override {
		// Hide instead of requestDelete()
		hide();
	}
};

/** Shared GPU texture for a rendered preview. Kept alive by the browser's
texture LRU cache so scrolling away and back reattaches it without any disk,
CPU decode or GPU upload work.
*/
struct PreviewTexture {
	int handle = -1;
	int width = 0;
	int height = 0;
	size_t bytes = 0;
	std::string path;
	uint64_t contextGeneration = 0;

	~PreviewTexture() {
		if (handle >= 0 && APP && APP->window && APP->window->vg &&
		    contextGeneration == window::getRenderContextGeneration())
			nvgDeleteImage(APP->window->vg, handle);
	}
};


struct ModelBox : widget::OpaqueWidget {
	Browser* browser = NULL;
	plugin::Model* model = NULL;
	/** Stable identifiers used for selection preservation and preview warm
	requests without retaining raw Model* across registry mutations. */
	std::string pluginSlug;
	std::string modelSlug;
	std::list<Widget*>::iterator childIt;
	int modelIndex = 0;
	float searchScore = 0.f;
	uint64_t randomKey = 0;
	/** Actual module width at zoom 1, once known. Kept when the preview is evicted. */
	float realWidth = 0.f;
	bool favorite = false;
	bool hasKeywords = false;
	/** Stable SearchIndex entry id and cached base visibility. */
	uint32_t searchId = 0;
	bool baseVisible = false;

	// Precomputed sort keys (avoid tuple/string copies in sort comparators).
	std::string sortBrand;
	std::string sortPluginName;
	std::string sortModelName;
	double sortModified = 0.0;
	int sortAdded = 0;
	double sortLastUsed = -INFINITY;

	ui::Tooltip* tooltip = NULL;

	// Preview texture (loaded asynchronously from disk cache or rendered on demand)
	int imageHandle = -1;
	int imageWidth = 0;
	int imageHeight = 0;
	std::shared_ptr<PreviewTexture> previewTexture;
	bool inActivePreviews = false;
	bool previewSaved = false;
	bool cacheCounted = false;
	bool previewFailed = false;
	uint64_t previewRequestId = 0;

	// Cached placeholder labels (ellipsizing every frame while scrolling is costly).
	float placeholderWidth = -1.f;
	std::string placeholderName;
	std::string placeholderBrand;
	float placeholderNameSize = 0.f;
	float placeholderBrandSize = 0.f;

	ModelBox() {
		updateZoom();
	}
	~ModelBox() override;

	std::string previewCachePath() const;
	void addActivePreview();
	void cancelPreviewLoad();
	void onContextDestroy(const widget::Widget::ContextDestroyEvent& e) override;

	void setModel(plugin::Model* model) {
		this->model = model;
		placeholderWidth = -1.f;
		pluginSlug.clear();
		modelSlug.clear();
		if (model) {
			pluginSlug = model->plugin ? model->plugin->slug : "";
			modelSlug = model->slug;
			sortBrand = model->plugin ? model->plugin->brand : "";
			sortPluginName = model->plugin ? model->plugin->name : "";
			sortModelName = model->name;
			sortModified = (model->plugin && std::isfinite(model->plugin->modifiedTimestamp)) ? model->plugin->modifiedTimestamp : -INFINITY;
		}
		else {
			sortBrand.clear();
			sortPluginName.clear();
			sortModelName.clear();
			sortModified = -INFINITY;
		}
	}

	void updateZoom();

	bool preparePreview(bool allowRender);
	void releasePreview();
	void draw(const DrawArgs& args) override;

	/** Computes the adaptive favorite badge geometry inside the preview. */
	bool favoriteBadgeGeometry(float* cxOut, float* cyOut, float* rOut) const {
		if (!model || box.size.x <= 0.f || box.size.y <= 0.f)
			return false;
		float r = math::clamp(std::min(box.size.x * 0.22f, box.size.y * 0.16f), 6.f, 11.f);
		float cx = box.size.x - r - 3.f;
		float cy = r + 3.f;
		if (cx <= r)
			return false;
		if (cxOut)
			*cxOut = cx;
		if (cyOut)
			*cyOut = cy;
		if (rOut)
			*rOut = r;
		return true;
	}

	math::Rect favoriteBadgeRect() const {
		float cx, cy, r;
		if (!favoriteBadgeGeometry(&cx, &cy, &r))
			return math::Rect();
		float half = std::max(r + 2.f, 9.f);
		return math::Rect(cx - half, cy - half, half * 2.f, half * 2.f);
	}

	/** Previews are static images; never step children. */
	void step() override {}

	void setTooltip(ui::Tooltip* tooltip) {
		if (this->tooltip) {
			this->tooltip->requestDelete();
			this->tooltip = NULL;
		}

		if (tooltip) {
			APP->scene->addChild(tooltip);
			this->tooltip = tooltip;
		}
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && (e.mods & RACK_MOD_MASK) == 0) {
			math::Rect badge = favoriteBadgeRect();
			if (badge.size.x > 0.f && badge.contains(e.pos)) {
				if (model)
					model->setFavorite(!model->isFavorite());
				e.consume(this);
				return;
			}

			bool pinned = settings::browserPinned;
			ModuleWidget* mw = chooseModel(model, browser, pinned, pinned);

			// Pretend the moduleWidget was clicked so it can be dragged in the RackWidget
			e.consume(mw);

			// Set the drag position at the center of the module
			mw->dragOffset() = mw->box.size.div(2);
			// Disable dragging temporarily until the mouse has moved a bit.
			mw->dragEnabled() = false;
		}

		// Toggle favorite
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && (e.mods & RACK_MOD_MASK) == RACK_MOD_CTRL) {
			model->setFavorite(!model->isFavorite());
			e.consume(this);
		}

		// Open context menu on right-click
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
			createContextMenu();
			e.consume(this);
		}
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			if (e.isKeyCommand(GLFW_KEY_F1, RACK_MOD_CTRL)) {
				system::openBrowser(model->getManualUrl());
				e.consume(this);
			}
		}

		if (e.isConsumed())
			return;
		OpaqueWidget::onHoverKey(e);
	}

	ui::Tooltip* createTooltip() {
		std::string text;
		text += model->name;
		text += "\n";
		text += model->plugin->brand;
		// Description
		if (model->description != "") {
			text += "\n" + model->description;
		}
		// Custom keywords/aliases
		std::string keywords = model->getKeywords();
		if (!keywords.empty()) {
			text += "\n";
			text += string::translate("Browser.tooltipKeywords");
			text += keywords;
		}
		// Tags
		text += "\n\n";
		text += string::translate("Browser.tooltipTags");
		std::vector<std::string> tags;
		for (int tagId : model->tagIds) {
			std::string tag = string::translate("tag." + tag::getTag(tagId));
			tags.push_back(tag);
		}
		text += string::join(tags, ", ");
		ui::Tooltip* tooltip = new ui::Tooltip;
		tooltip->text = text;
		return tooltip;
	}

	void onEnter(const EnterEvent& e) override {
		setTooltip(createTooltip());
	}

	void onLeave(const LeaveEvent& e) override {
		setTooltip(NULL);
	}

	void onHide(const HideEvent& e) override {
		// Hide tooltip
		setTooltip(NULL);
		OpaqueWidget::onHide(e);
	}

	void createContextMenu() {
		ui::Menu* menu = createMenu();

		ui::MenuHeader* header = new ui::MenuHeader;
		header->title = model->name;
		header->subtitle = model->plugin->brand;
		menu->addChild(header);
		model->appendContextMenu(menu, true);
	}
};


/** Button drawn with the shared browser chrome style. */
struct AutoButton : ui::Button {
	std::string tooltipText;
	ui::Tooltip* tooltip = NULL;

	virtual bool isActive() const { return false; }

	void draw(const DrawArgs& args) override {
		const theme::Palette& p = theme::palette();
		bool hover = APP->event->getHoveredWidget() == this;
		bool pressed = APP->event->getDraggedWidget() == this;
		ui::IconSpec icon = ui::getIcon(this);
		drawBrowserControl(args.vg, math::Rect(math::Vec(), box.size), text, icon.name, hover, pressed, isActive(), false, false, p.accent);
	}

	void onEnter(const EnterEvent& e) override {
		if (!tooltipText.empty())
			showBrowserTooltip(&tooltip, tooltipText);
	}
	void onLeave(const LeaveEvent& e) override {
		hideBrowserTooltip(&tooltip);
	}
	void onHide(const HideEvent& e) override {
		hideBrowserTooltip(&tooltip);
		OpaqueWidget::onHide(e);
	}
};


/** Label showing the number of modules matching the current filters. */
struct CountLabel : widget::OpaqueWidget {
	Browser* browser = NULL;

	void draw(const DrawArgs& args) override;
};


/** Choice button styled like the rest of the browser chrome. */
struct HeaderChoiceButton : ui::ChoiceButton {
	void step() override {
		Widget::step();
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette& p = theme::palette();
		bool hover = APP->event->getHoveredWidget() == this;
		bool pressed = APP->event->getDraggedWidget() == this;
		std::string label = text;
		if (label.empty() && quantity)
			label = quantity->getLabel();
		ui::IconSpec icon = ui::getIcon(this);
		drawBrowserControl(args.vg, math::Rect(math::Vec(), box.size), label, icon.name, hover, pressed, false, false, true, p.accent);
		Widget::draw(args);
	}
};


struct FavoriteButton : ui::Button {
	Browser* browser = NULL;
	ui::Tooltip* tooltip = NULL;

	void draw(const DrawArgs& args) override;
	void onAction(const ActionEvent& e) override;
	void onEnter(const EnterEvent& e) override;
	void onLeave(const LeaveEvent& e) override;
	void onHide(const HideEvent& e) override;
};


struct PinButton : ui::Button {
	Browser* browser = NULL;
	ui::Tooltip* tooltip = NULL;

	void draw(const DrawArgs& args) override;
	void onAction(const ActionEvent& e) override;
	void onEnter(const EnterEvent& e) override;
	void onLeave(const LeaveEvent& e) override;
	void onHide(const HideEvent& e) override;
};


struct CloseButton : ui::Button {
	ui::Tooltip* tooltip = NULL;

	void draw(const DrawArgs& args) override;
	void onAction(const ActionEvent& e) override;
	void onEnter(const EnterEvent& e) override;
	void onLeave(const LeaveEvent& e) override;
	void onHide(const HideEvent& e) override;
};


struct BrowserSearchField : ui::TextField {
	Browser* browser = NULL;
	bool clearHover = false;

	float iconPadding() const { return box.size.x < 130.f ? 26.f : 32.f; }
	float rightPadding() const {
		if (box.size.x < 130.f)
			return text.empty() ? 8.f : 26.f;
		return text.empty() ? 12.f : 30.f;
	}

	BrowserSearchField() {
		box.size.y = 30.f;
	}

	void step() override;
	void draw(const DrawArgs& args) override;
	int getTextPosition(math::Vec mousePos) override;
	void onHover(const HoverEvent& e) override;
	void onLeave(const LeaveEvent& e) override;
	void onButton(const ButtonEvent& e) override;
	void onSelectKey(const SelectKeyEvent& e) override;
	void onChange(const ChangeEvent& e) override;
	void onAction(const ActionEvent& e) override;

	void onHide(const HideEvent& e) override {
		if (APP && APP->event && APP->event->getSelectedWidget() == this)
			APP->event->setSelectedWidget(NULL);
		ui::TextField::onHide(e);
	}

	void onShow(const ShowEvent& e) override {
		selectAll();
		TextField::onShow(e);
	}
};


struct ClearButton : AutoButton {
	Browser* browser = NULL;
	void onAction(const ActionEvent& e) override;
};


struct BrandButton : HeaderChoiceButton {
	Browser* browser = NULL;
	bool compact = false;

	void onAction(const ActionEvent& e) override;
	void step() override;
};


struct TagItem : ui::MenuItem {
	Browser* browser = NULL;
	int tagId = -1;
	void onAction(const ActionEvent& e) override;
	void step() override;
};


struct TagButton : HeaderChoiceButton {
	Browser* browser = NULL;
	bool compact = false;

	void onAction(const ActionEvent& e) override;
	void step() override;
};


static std::vector<std::string> getSortNames() {
	return {
		string::translate("Browser.sort.lastUpdated"),
		string::translate("Browser.sort.lastUsed"),
		string::translate("Browser.sort.mostUsed"),
		string::translate("Browser.sort.brand"),
		string::translate("Browser.sort.moduleName"),
		string::translate("Browser.sort.random"),
	};
}


struct SortButton : HeaderChoiceButton {
	Browser* browser = NULL;
	bool compact = false;
	bool iconCompactApplied = false;
	bool iconCompactState = false;

	void onAction(const ActionEvent& e) override;

	void step() override {
		int sortId = math::clamp((int) settings::browserSort, 0, (int) settings::BROWSER_SORT_RANDOM);
		text = compact ? getSortNames()[sortId] : (string::translate("Browser.sort") + getSortNames()[sortId]);
		if (!iconCompactApplied || iconCompactState != compact) {
			iconCompactApplied = true;
			iconCompactState = compact;
			ui::setIcon(this, compact ? "" : "arrow-up-down");
		}
		HeaderChoiceButton::step();
	}
};


struct MoreButton : AutoButton {
	Browser* browser = NULL;

	void onAction(const ActionEvent& e) override;
};


struct ModelContainer : ui::SequentialLayout {
	bool layoutDirty = true;
	/** Visible boxes in layout order (row-major, monotonically increasing y). */
	const std::vector<ModelBox*>* visibleOrder = NULL;

	void markDirty() {
		layoutDirty = true;
	}

	void step() override {
		if (!layoutDirty)
			return;
		layoutDirty = false;
		if (!visibleOrder || alignment != LEFT_ALIGNMENT || orientation != HORIZONTAL_ORIENTATION) {
			ui::SequentialLayout::step();
			return;
		}
		const std::vector<ModelBox*>& boxes = *visibleOrder;
		float boundWidth = std::max(0.f, box.size.x - 2.f * margin.x);
		float x = margin.x;
		float y = margin.y;
		float rowHeight = 0.f;
		bool rowEmpty = true;
		for (ModelBox* child : boxes) {
			if (!child || !child->isVisible())
				continue;
			float w = child->box.size.x;
			if (!rowEmpty && x + w > margin.x + boundWidth) {
				x = margin.x;
				y += rowHeight + spacing.y;
				rowHeight = 0.f;
				rowEmpty = true;
			}
			child->box.pos = math::Vec(x, y);
			x += w + spacing.x;
			if (child->box.size.y > rowHeight)
				rowHeight = child->box.size.y;
			rowEmpty = false;
		}
		box.size.y = boxes.empty() ? margin.y : (y + rowHeight + margin.y);
	}

	void draw(const DrawArgs& args) override {
		if (!visibleOrder) {
			ui::SequentialLayout::draw(args);
			return;
		}
		const std::vector<ModelBox*>& boxes = *visibleOrder;
		float clipTop = args.clipBox.pos.y;
		float clipBottom = args.clipBox.getBottom();
		// Rows are monotonic in y: binary-search the first row that intersects.
		size_t lo = 0, hi = boxes.size();
		while (lo < hi) {
			size_t mid = lo + (hi - lo) / 2;
			if (boxes[mid]->box.getBottom() < clipTop)
				lo = mid + 1;
			else
				hi = mid;
		}
		for (size_t i = lo; i < boxes.size(); i++) {
			ModelBox* child = boxes[i];
			if (child->box.pos.y > clipBottom)
				break;
			if (!child->isVisible())
				continue;
			if (!args.clipBox.intersects(child->box))
				continue;
			drawChild(child, args);
		}
	}
};


struct Browser : widget::OpaqueWidget {
	widget::OpaqueWidget* headerLayout;
	widget::OpaqueWidget* footerLayout;
	BrowserSearchField* searchField;

	// Per-browser model database snapshot. Each Browser owns its own lookup
	// tables/search index, rebuilt under PluginLock when the plugin registry
	// revision changes; other browsers are never invalidated by it.
	SearchIndex searchIndex_;
	std::vector<plugin::Model*> modelById;
	std::unordered_map<plugin::Model*, uint32_t> modelIdByPtr;
	std::vector<std::string> searchKeywords_;
	int modelDbGeneration_ = 0;
	int modelDbRevision_ = 0;
	int appliedDbRevision_ = 0;
	int seenPluginsRevision_ = -1;
	std::string indexLanguage_;
	std::atomic<uint64_t> keywordRevision_{0};
	std::atomic<uint64_t> favoriteRevision_{0};
	uint64_t seenKeywordRevision_ = 0;
	uint64_t seenFavoriteRevision_ = 0;
	std::atomic<Context*> ownerContext_{NULL};

	BrandButton* brandButton;
	TagButton* tagButton;
	SortButton* sortButton;
	MoreButton* moreButton;
	FavoriteButton* favoriteButton;
	PinButton* pinButton;
	CloseButton* closeButton;
	ClearButton* clearButton;
	CountLabel* countLabel;
	float headerHeight = 0.f;
	float footerHeight = 30.f;
	bool headerCompact = true;
	int settingsModuleRevision_ = -1;

	// Persistent preview cache scan state (coverage + real module widths).
	uint64_t cacheScanId = 0;
	std::vector<ModelBox*> cacheWarmBoxes;
	int cacheWarmTotal = 0;
	int cacheWarmReady = 0;
	bool cacheWarmKeyValid = false;
	bool cacheWarmKeyDark = false;
	float cacheWarmKeyZoom = 0.f;
	float cacheWarmKeyDpr = 0.f;
	int cacheWarmKeyGeneration = -1;
	int cacheWarmKeyPluginsRevision = -1;

	ui::ScrollWidget* modelScroll;
	widget::Widget* modelMargin;
	ModelContainer* modelContainer;

	std::string search;
	std::string pendingSearch;
	std::string brand;
	std::set<int> tagIds = {};
	bool favorite = false;
	bool favoriteQuery = false;
	bool lastPreferDarkPanels = false;
	bool searchFocusRequested = false;
	bool wasVisible = false;
	bool wasPinned = false;
	uint64_t warmClientId = 0;
	std::vector<std::pair<std::string, std::string>> warmPriorityKeys;
	/** Detached ModelBoxes awaiting deferred destruction outside tree callbacks. */
	std::vector<ModelBox*> pendingDeleteBoxes;

	std::string countText;
	int resultCount = 0;
	ModelBox* selectedBox = NULL;
	float modelFitWidth = 0.f;

	// Preview cache: only keep textures near the viewport to bound GPU memory.
	std::vector<ModelBox*> activePreviews;

	// Bounded LRU cache of GPU preview textures, independent of scroll position.
	struct PreviewTextureCacheEntry {
		std::string path;
		std::shared_ptr<PreviewTexture> texture;
	};
	static const size_t kPreviewTextureBudgetBytes = 256ull * 1024ull * 1024ull;
	std::list<PreviewTextureCacheEntry> previewTextureLru;
	std::unordered_map<std::string, std::list<PreviewTextureCacheEntry>::iterator> previewTextureIndex;
	size_t previewTextureBytes = 0;

	Context* previewContext() const {
		Context* context = ownerContext_.load(std::memory_order_acquire);
		return context ? context : contextGet();
	}

	float previewDpr() const {
		return previewPixelRatioForContext(previewContext());
	}

	std::string modelCachePath(plugin::Model* model) const {
		return previewCachePathForModelForContext(previewContext(), model);
	}

	std::shared_ptr<PreviewTexture> acquirePreviewTexture(const std::string& path) {
		auto it = previewTextureIndex.find(path);
		if (it == previewTextureIndex.end())
			return NULL;
		if (it->second->texture->contextGeneration != window::getRenderContextGeneration()) {
			size_t bytes = it->second->texture->bytes;
			previewTextureBytes = previewTextureBytes >= bytes ? previewTextureBytes - bytes : 0;
			previewTextureLru.erase(it->second);
			previewTextureIndex.erase(it);
			return NULL;
		}
		previewTextureLru.splice(previewTextureLru.begin(), previewTextureLru, it->second);
		return it->second->texture;
	}

	void storePreviewTexture(const std::string& path, const std::shared_ptr<PreviewTexture>& texture) {
		if (!texture || texture->handle < 0 || path.empty())
			return;
		auto it = previewTextureIndex.find(path);
		if (it != previewTextureIndex.end()) {
			size_t bytes = it->second->texture->bytes;
			previewTextureBytes = previewTextureBytes >= bytes ? previewTextureBytes - bytes : 0;
			previewTextureLru.erase(it->second);
			previewTextureIndex.erase(it);
		}
		PreviewTextureCacheEntry entry;
		entry.path = path;
		entry.texture = texture;
		previewTextureLru.push_front(std::move(entry));
		previewTextureIndex[path] = previewTextureLru.begin();
		previewTextureBytes += texture->bytes;
		while (previewTextureBytes > kPreviewTextureBudgetBytes && !previewTextureLru.empty()) {
			auto last = std::prev(previewTextureLru.end());
			size_t bytes = last->texture->bytes;
			previewTextureBytes = previewTextureBytes >= bytes ? previewTextureBytes - bytes : 0;
			previewTextureIndex.erase(last->path);
			previewTextureLru.erase(last);
		}
	}

	void clearPreviewTextureCache() {
		previewTextureIndex.clear();
		previewTextureLru.clear();
		previewTextureBytes = 0;
	}
	std::vector<ModelBox*> visibleOrder;
	std::set<std::string> visibleBrands;
	std::unordered_map<std::string, int> visibleBrandCounts;
	std::set<int> visibleTags;
	float lastModelContainerWidth = 0.f;

	// Flat per-revision filter metadata indexed by SearchIndex entry id.
	struct SearchMeta {
		ModelBox* box = NULL;
		uint8_t baseVisible = 0;
		uint8_t favorite = 0;
	};
	std::vector<SearchMeta> metaBySearchId;
	std::vector<SearchHit> searchHits;
	bool scrollToSelectionPending = false;
	bool searchPending = false;
	bool searchTrace = false;
	double searchInputTime = 0.0;
	bool searchAppliedThisStep = false;
	double previewResumeTime = 0.0;
	double lastStepTime = 0.0;
	double maxTypingFrameMs = 0.0;
	double lastStepWorkMs = 0.0;
	double lastDrawMs = 0.0;
	bool typingWindowActive = false;
	int previewUploadBudget = 0;
	double previewUploadBudgetMs = 0.0;

	// Scroll-aware preview scheduling and optional trace instrumentation.
	bool scrollTrace = false;
	math::Vec lastStepScrollOffset;
	bool prevScrollMoved = false;
	double scrollActiveUntil = 0.0;
	double nextPreviewRenderTime = 0.0;
	double scrollTraceWindowUntil = 0.0;
	int scrollTraceFrames = 0;
	int scrollTraceUploads = 0;
	int scrollTraceRenders = 0;
	int scrollTraceCacheHits = 0;
	double scrollTraceMaxFrameMs = 0.0;
	double scrollTraceMaxStepMs = 0.0;
	double scrollTraceMaxDrawMs = 0.0;
	double scrollTraceMaxUploadMs = 0.0;
	double scrollTraceMaxRenderMs = 0.0;
	int scrollTraceResumeFrames = 0;
	int scrollTraceResumeUploads = 0;
	int scrollTraceResumeRenders = 0;
	int scrollTraceResumeCacheHits = 0;
	double scrollTraceResumeMaxFrameMs = 0.0;
	int lastStepUploads = 0;
	double lastStepUploadMs = 0.0;
	int lastStepRenders = 0;
	double lastStepRenderMs = 0.0;
	int lastStepCacheHits = 0;

	Browser() {
		ownerContext_.store(contextGet(), std::memory_order_release);
		const char* traceEnv = std::getenv("RACK_BROWSER_SEARCH_TRACE");
		searchTrace = traceEnv && *traceEnv && std::strcmp(traceEnv, "0") != 0;
		const char* scrollTraceEnv = std::getenv("RACK_BROWSER_SCROLL_TRACE");
		scrollTrace = scrollTraceEnv && *scrollTraceEnv && std::strcmp(scrollTraceEnv, "0") != 0;
		warmClientId = nextWarmClientId.fetch_add(1, std::memory_order_relaxed);
		if (warmClientId == 0)
			warmClientId = nextWarmClientId.fetch_add(1, std::memory_order_relaxed);
		warmPriorityKeys.reserve(128);
		const float margin = 10;

		// Header: search + favorites/pin/close, then brand/tags (+ contextual reset).
		headerLayout = new widget::OpaqueWidget;
		headerLayout->box.pos = math::Vec(0, 0);
		headerLayout->box.size = math::Vec(0, 0);
		addChild(headerLayout);

		searchField = new BrowserSearchField;
		searchField->placeholder = string::translate("Browser.searchModules");
		searchField->browser = this;
		headerLayout->addChild(searchField);

		favoriteButton = new FavoriteButton;
		favoriteButton->browser = this;
		headerLayout->addChild(favoriteButton);

		pinButton = new PinButton;
		pinButton->browser = this;
		headerLayout->addChild(pinButton);

		closeButton = new CloseButton;
		headerLayout->addChild(closeButton);

		brandButton = new BrandButton;
		ui::setIcon(brandButton, "sliders-horizontal");
		brandButton->browser = this;
		headerLayout->addChild(brandButton);

		tagButton = new TagButton;
		ui::setIcon(tagButton, "tags");
		tagButton->browser = this;
		headerLayout->addChild(tagButton);

		clearButton = new ClearButton;
		ui::setIcon(clearButton, "rotate-ccw");
		clearButton->browser = this;
		clearButton->tooltipText = string::translate("Browser.resetFilters");
		clearButton->hide();
		headerLayout->addChild(clearButton);

		// Model container
		modelScroll = new ui::ScrollWidget;
		addChild(modelScroll);

		modelMargin = new widget::Widget;
		modelScroll->container->addChild(modelMargin);

		modelContainer = new ModelContainer;
		modelContainer->visibleOrder = &visibleOrder;
		// Small top padding; horizontal margins are handled by SequentialLayout.
		modelContainer->margin = math::Vec(margin, 4);
		modelContainer->spacing = math::Vec(12, 12);
		modelMargin->addChild(modelContainer);

		// Footer: count + sort + overflow actions.
		footerLayout = new widget::OpaqueWidget;
		footerLayout->box.pos = math::Vec(0, 0);
		footerLayout->box.size = math::Vec(0, footerHeight);
		addChild(footerLayout);

		countLabel = new CountLabel;
		countLabel->browser = this;
		footerLayout->addChild(countLabel);

		sortButton = new SortButton;
		ui::setIcon(sortButton, "arrow-up-down");
		sortButton->browser = this;
		footerLayout->addChild(sortButton);

		moreButton = new MoreButton;
		ui::setIcon(moreButton, "more-horizontal");
		moreButton->browser = this;
		moreButton->tooltipText = string::translate("Browser.moreActions");
		footerLayout->addChild(moreButton);

		settingsModuleRevision_ = settings::moduleRevision;
		resetModelBoxes();
		refreshMetadata();
		clear();
		seenKeywordRevision_ = keywordRevision_.load(std::memory_order_acquire);
		seenFavoriteRevision_ = favoriteRevision_.load(std::memory_order_acquire);
		appliedDbRevision_ = modelDbRevision_;
		registerOpenBrowser(this);
		previewRegisterBrowser();
	}

	~Browser() {
		unregisterOpenBrowser(this);
		if (cacheScanId != 0) {
			previewCancelCacheScan(cacheScanId);
			cacheScanId = 0;
		}
		cancelPreviewRequests();
		releaseAllPreviews();
		clearPreviewTextureCache();
		drainPendingModelBoxDeletes();
		Context* context = ownerContext_.load(std::memory_order_acquire);
		if (!context)
			context = contextGet();
		previewWarmServiceUnregister(warmClientId);
		previewReleaseContext(context);
		previewUnregisterBrowser();
		// Widget::~Widget clears modelContainer's children after Browser's
		// members have been destroyed; detach them now so their destructors
		// never dereference a half-destroyed Browser.
		if (modelContainer) {
			for (Widget* w : modelContainer->children) {
				ModelBox* mb = reinterpret_cast<ModelBox*>(w);
				if (mb)
					mb->browser = NULL;
			}
		}
	}

	void resetCacheWarmup() {
		if (cacheScanId != 0) {
			previewCancelCacheScan(cacheScanId);
			cacheScanId = 0;
		}
		cacheWarmBoxes.clear();
		cacheWarmTotal = 0;
		cacheWarmReady = 0;
		std::vector<std::string> paths;
		paths.reserve(modelContainer->children.size());
		for (Widget* w : modelContainer->children) {
			ModelBox* mb = reinterpret_cast<ModelBox*>(w);
			if (!mb || !mb->model || !mb->model->plugin)
				continue;
			mb->releasePreview();
			mb->previewSaved = false;
			mb->cacheCounted = false;
			mb->previewFailed = false;
			cacheWarmBoxes.push_back(mb);
			paths.push_back(modelCachePath(mb->model));
		}
		activePreviews.clear();
		if (cacheWarmBoxes.empty())
			return;
		cacheScanId = previewRequestCacheScan(paths);
	}

	void applyScanResult(const std::shared_ptr<PreviewScanResult>& result) {
		cacheWarmTotal = static_cast<int>(cacheWarmBoxes.size());
		cacheWarmReady = 0;
		if (!result || result->exists.size() != cacheWarmBoxes.size()) {
			for (ModelBox* mb : cacheWarmBoxes) {
				if (!mb)
					continue;
				mb->cacheCounted = false;
			}
			return;
		}
		float zoom = std::pow(2.f, settings::browserZoom);
		float dpr = previewDpr();
		float expectedHeight = RACK_GRID_HEIGHT * zoom * dpr;
		bool widthChanged = false;
		for (size_t i = 0; i < cacheWarmBoxes.size(); i++) {
			ModelBox* mb = cacheWarmBoxes[i];
			if (!mb)
				continue;
			bool valid = result->exists[i] &&
				result->widths[i] > 0 &&
				std::fabs(static_cast<float>(result->heights[i]) - expectedHeight) <= 2.f;
			if (valid) {
				mb->previewSaved = true;
				float rw = static_cast<float>(result->widths[i]) / (zoom * dpr);
				if (rw > 0.f && std::fabs(mb->realWidth - rw) > 0.25f) {
					mb->realWidth = rw;
					mb->updateZoom();
					widthChanged = true;
				}
			}
			bool have = valid || mb->previewSaved;
			mb->cacheCounted = have;
			if (have)
				cacheWarmReady++;
		}
		if (widthChanged)
			markLayoutDirty();
	}

	void notePreviewCached(ModelBox* mb) {
		if (!mb || !mb->model || !mb->model->plugin)
			return;
		mb->previewSaved = true;
		if (cacheScanId != 0 || cacheWarmTotal <= 0)
			return;
		if (!mb->cacheCounted) {
			mb->cacheCounted = true;
			if (cacheWarmReady < cacheWarmTotal)
				cacheWarmReady++;
		}
	}

	void updateCacheWarmup() {
		float dpr = previewDpr();
		int gen = modelDbGeneration_;
		int rev = plugin::getPluginsRevision();
		bool keyChanged = !cacheWarmKeyValid ||
		                  cacheWarmKeyDark != settings::preferDarkPanels ||
		                  cacheWarmKeyZoom != settings::browserZoom ||
		                  std::fabs(cacheWarmKeyDpr - dpr) > 1e-4f ||
		                  cacheWarmKeyGeneration != gen ||
		                  cacheWarmKeyPluginsRevision != rev;
		if (keyChanged) {
			cacheWarmKeyValid = true;
			cacheWarmKeyDark = settings::preferDarkPanels;
			cacheWarmKeyZoom = settings::browserZoom;
			cacheWarmKeyDpr = dpr;
			cacheWarmKeyGeneration = gen;
			cacheWarmKeyPluginsRevision = rev;
			resetCacheWarmup();
		}
		if (cacheScanId != 0) {
			std::shared_ptr<PreviewScanResult> result;
			if (previewPollCacheScan(cacheScanId, &result)) {
				cacheScanId = 0;
				applyScanResult(result);
			}
		}
	}

	void markLayoutDirty() {
		if (modelContainer)
			modelContainer->markDirty();
	}

	void cancelPreviewRequests() {
		if (!modelContainer)
			return;
		for (Widget* w : modelContainer->children) {
			ModelBox* mb = reinterpret_cast<ModelBox*>(w);
			if (mb)
				mb->cancelPreviewLoad();
		}
	}

	void drainPendingModelBoxDeletes() {
		while (!pendingDeleteBoxes.empty()) {
			std::vector<ModelBox*> boxes;
			boxes.swap(pendingDeleteBoxes);
			for (ModelBox* mb : boxes) {
				if (mb)
					delete mb;
			}
		}
	}

	void resetModelBoxes() {
		if (cacheScanId != 0) {
			previewCancelCacheScan(cacheScanId);
			cacheScanId = 0;
		}
		// selectedBox is a raw ModelBox*; clear it before the old boxes are
		// detached and destroyed. Remember the stable model identity so the
		// selection can be restored after rebuilding if the model still exists.
		std::string preservedPluginSlug;
		std::string preservedModelSlug;
		if (selectedBox) {
			preservedPluginSlug = selectedBox->pluginSlug;
			preservedModelSlug = selectedBox->modelSlug;
		}
		selectedBox = NULL;
		scrollToSelectionPending = false;
		cacheWarmBoxes.clear();
		cacheWarmTotal = 0;
		cacheWarmReady = 0;
		releaseAllPreviews();
		clearPreviewTextureCache();
		// Cancel preview work and detach old boxes from the tree/list without
		// deleting them while callbacks or layout code may still hold pointers.
		std::vector<ModelBox*> oldBoxes;
		oldBoxes.reserve(modelContainer->children.size());
		for (Widget* w : modelContainer->children) {
			ModelBox* mb = reinterpret_cast<ModelBox*>(w);
			if (mb)
				oldBoxes.push_back(mb);
		}
		for (ModelBox* mb : oldBoxes) {
			mb->setTooltip(NULL);
			mb->releasePreview();
			mb->cancelPreviewLoad();
		}
		for (ModelBox* mb : oldBoxes) {
			if (mb->parent == modelContainer) {
				modelContainer->removeChild(mb);
				mb->browser = NULL;
				pendingDeleteBoxes.push_back(mb);
			}
		}
		activePreviews.clear();
		visibleOrder.clear();
		visibleBrands.clear();
		visibleBrandCounts.clear();
		visibleTags.clear();
		metaBySearchId.clear();
		warmPriorityKeys.clear();
		searchIndex_.clear();
		modelById.clear();
		modelIdByPtr.clear();
		searchKeywords_.clear();
		searchHits.clear();
		modelContainer->markDirty();
		{
			plugin::PluginLock pluginLock;
			size_t totalModels = 0;
			for (plugin::Plugin* plugin : plugin::plugins) {
				if (plugin)
					totalModels += plugin->models.size();
			}
			modelById.reserve(totalModels);
			modelIdByPtr.reserve(totalModels * 2 + 1);
			searchKeywords_.reserve(totalModels);
			searchHits.reserve(totalModels);
			searchIndex_.beginBatch(totalModels, 16384);
			uint32_t id = 0;
			for (plugin::Plugin* plugin : plugin::plugins) {
				if (!plugin)
					continue;
				int pluginModelIndex = 0;
				for (plugin::Model* model : plugin->models) {
					if (!model)
						continue;
					std::string fields[SEARCH_FIELD_COUNT];
					buildModelSearchFields(model, fields);
					searchIndex_.setEntry(id, fields);
					modelById.push_back(model);
					modelIdByPtr[model] = id;
					searchKeywords_.push_back(fields[SEARCH_FIELD_KEYWORDS]);
					ModelBox* modelBox = new ModelBox;
					modelBox->browser = this;
					modelBox->setModel(model);
					modelBox->updateZoom();
					modelBox->modelIndex = pluginModelIndex++;
					modelBox->searchId = id;
					modelContainer->addChild(modelBox);
					modelBox->setVisible(false);
					modelBox->childIt = std::prev(modelContainer->children.end());
					id++;
				}
			}
			searchIndex_.endBatch();
			seenPluginsRevision_ = plugin::getPluginsRevision();
			indexLanguage_ = settings::language;
		}
		if (!preservedModelSlug.empty()) {
			for (Widget* w : modelContainer->children) {
				ModelBox* mb = reinterpret_cast<ModelBox*>(w);
				if (mb && mb->pluginSlug == preservedPluginSlug && mb->modelSlug == preservedModelSlug) {
					selectedBox = mb;
					break;
				}
			}
		}
		modelDbGeneration_++;
		modelDbRevision_++;
	}

	/** Rebuilds only the search fields (same entry ids / boxes), e.g. after a
	language change. Returns false if the plugin registry changed meanwhile. */
	bool rebuildSearchIndexFields() {
		plugin::PluginLock pluginLock;
		if (plugin::getPluginsRevision() != seenPluginsRevision_) {
			seenPluginsRevision_ = -1;
			return false;
		}
		searchIndex_.clear();
		searchKeywords_.clear();
		searchKeywords_.reserve(modelById.size());
		searchIndex_.beginBatch(modelById.size(), 16384);
		for (size_t i = 0; i < modelById.size(); i++) {
			plugin::Model* model = modelById[i];
			std::string fields[SEARCH_FIELD_COUNT] = {};
			if (model)
				buildModelSearchFields(model, fields);
			searchIndex_.setEntry(static_cast<uint32_t>(i), fields);
			searchKeywords_.push_back(fields[SEARCH_FIELD_KEYWORDS]);
		}
		searchIndex_.endBatch();
		indexLanguage_ = settings::language;
		return true;
	}

	/** Incrementally updates this browser's keyword fields from settings.
	Returns false if the plugin registry changed meanwhile. */
	bool updateKeywordIndex() {
		plugin::PluginLock pluginLock;
		if (plugin::getPluginsRevision() != seenPluginsRevision_) {
			seenPluginsRevision_ = -1;
			return false;
		}
		for (size_t i = 0; i < modelById.size(); i++) {
			plugin::Model* model = modelById[i];
			if (!model || !model->plugin)
				continue;
			std::string keywords = model->getKeywords();
			if (i < searchKeywords_.size() && keywords == searchKeywords_[i])
				continue;
			searchIndex_.updateField(static_cast<uint32_t>(i), SEARCH_FIELD_KEYWORDS, keywords);
			if (i >= searchKeywords_.size())
				searchKeywords_.resize(i + 1);
			searchKeywords_[i] = keywords;
		}
		return true;
	}

	void applyPluginRevisionRebuild() {
		resetModelBoxes();
		// Plugin registry changed: drop this browser's stale priority set so the
		// background service cannot keep warming models from the old generation.
		warmPriorityKeys.clear();
		previewWarmServiceUpdateKeys(warmClientId, false, warmPriorityKeys, false);
		refreshMetadata();
		refresh();
		appliedDbRevision_ = modelDbRevision_;
		seenKeywordRevision_ = keywordRevision_.load(std::memory_order_acquire);
		seenFavoriteRevision_ = favoriteRevision_.load(std::memory_order_acquire);
	}

	void refreshMetadata() {
		size_t count = std::max<size_t>(modelById.size(), 1);
		metaBySearchId.assign(count, SearchMeta());
		plugin::PluginLock pluginLock;
		for (Widget* w : modelContainer->children) {
			ModelBox* m = reinterpret_cast<ModelBox*>(w);
			if (!m || !m->model || !m->model->plugin)
				continue;
			plugin::Model* model = m->model;
			const settings::ModuleInfo* mi = settings::getModuleInfo(model->plugin->slug, model->slug);
			m->favorite = mi && mi->favorite;
			m->hasKeywords = !model->getKeywords().empty();
			m->sortAdded = mi ? mi->added : 0;
			m->sortLastUsed = (mi && std::isfinite(mi->lastAdded)) ? mi->lastAdded : -INFINITY;
			m->baseVisible = !model->hidden && (!mi || mi->enabled) &&
			                 settings::isModuleWhitelisted(model->plugin->slug, model->slug);
			if (m->searchId >= metaBySearchId.size())
				metaBySearchId.resize(m->searchId + 1, SearchMeta());
			SearchMeta& meta = metaBySearchId[m->searchId];
			meta.box = m;
			meta.favorite = m->favorite ? 1 : 0;
			meta.baseVisible = m->baseVisible ? 1 : 0;
		}
		modelContainer->markDirty();
	}

	void updateZoom() {
		modelScroll->offset = math::Vec();
		for (ModelBox* mb : activePreviews)
			mb->releasePreview();
		activePreviews.clear();
		for (Widget* w : modelContainer->children) {
			ModelBox* mb = reinterpret_cast<ModelBox*>(w);
			assert(mb);
			mb->cancelPreviewLoad();
			mb->updateZoom();
		}
		modelContainer->markDirty();
	}

	/** Polls asynchronous preview results for every box intersecting the viewport
	and requests cache loads. During active scrolling only CPU/disk cache loads
	are started; texture uploads and cache-miss renders resume once scrolling
	settles, keeping scroll frames free of preview stalls.
	*/
	void prepareVisiblePreviews(bool allowUploads) {
		if (visibleOrder.empty() || modelScroll->box.size.y <= 0.f) {
			for (ModelBox* mb : activePreviews) {
				if (mb->inActivePreviews)
					mb->releasePreview();
			}
			activePreviews.clear();
			return;
		}
		float margin = 10.f;
		float viewTop = modelScroll->offset.y;
		float viewBottom = viewTop + modelScroll->box.size.y;
		// Only boxes currently in the viewport hold a live reference/request.
		// Offscreen textures remain in the browser's GPU LRU cache, so keeping
		// an offscreen keep band would only pin pixel buffers and FIFO renders.
		float keepTop = viewTop;
		float keepBottom = viewBottom;

		int maxIters = allowUploads ? 8 : 1;
		for (int iter = 0; iter < maxIters; iter++) {
			bool layoutChanged = false;
			const std::vector<ModelBox*>& boxes = visibleOrder;
			size_t lo = 0, hi = boxes.size();
			while (lo < hi) {
				size_t mid = lo + (hi - lo) / 2;
				if (boxes[mid]->box.getBottom() < viewTop)
					lo = mid + 1;
				else
					hi = mid;
			}
			for (size_t i = lo; i < boxes.size(); i++) {
				ModelBox* mb = boxes[i];
				if (mb->box.pos.y > viewBottom)
					break;
				if (!mb->isVisible())
					continue;
				if (mb->box.getBottom() < viewTop)
					continue;
				math::Vec oldSize = mb->box.size;
				mb->preparePreview(allowUploads);
				if (mb->box.size.x != oldSize.x || mb->box.size.y != oldSize.y)
					layoutChanged = true;
			}

			// Release textures far outside the viewport to bound GPU memory.
			size_t out = 0;
			for (ModelBox* mb : activePreviews) {
				if (!mb->inActivePreviews)
					continue;
				bool keep = mb->isVisible() && mb->box.getBottom() >= keepTop && mb->box.pos.y <= keepBottom;
				if (!keep) {
					mb->releasePreview();
					continue;
				}
				activePreviews[out++] = mb;
			}
			activePreviews.resize(out);

			if (!layoutChanged)
				break;
			modelContainer->markDirty();
			modelContainer->step();
			modelMargin->box.size.y = modelContainer->box.size.y + margin;
		}
	}

	void layoutHeader() {
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		bool pinned = settings::browserPinned;
		float contentW = std::max(0.f, box.size.x - (pinned ? kResizeGutter : 0.f));
		headerCompact = pinned || contentW < 760.f;
		bool tight = contentW < 340.f;
		float margin = tight ? 8.f : 10.f;
		float gapX = tight ? 4.f : 6.f;
		float gapY = 6.f;
		float innerW = std::max(0.f, contentW - margin * 2.f);
		float x0 = margin;
		float y = margin;

		// Row 1: search (flex) + favorites + pin + close.
		const float row1H = 30.f;
		float iconBtnW = tight ? 28.f : 30.f;
		favoriteButton->box.size = math::Vec(iconBtnW, row1H);
		pinButton->box.size = math::Vec(iconBtnW, row1H);
		closeButton->box.size = math::Vec(iconBtnW, row1H);
		float searchW = std::max(80.f, innerW - iconBtnW * 3.f - gapX * 3.f);
		searchField->box.pos = math::Vec(x0, y);
		searchField->box.size = math::Vec(searchW, row1H);
		float x = x0 + searchW + gapX;
		favoriteButton->box.pos = math::Vec(x, y);
		x += iconBtnW + gapX;
		pinButton->box.pos = math::Vec(x, y);
		x += iconBtnW + gapX;
		closeButton->box.pos = math::Vec(x, y);
		y += row1H + gapY;

		// Row 2: brand + tags (+ contextual reset when a filter is active).
		const float row2H = 28.f;
		brandButton->compact = headerCompact;
		tagButton->compact = headerCompact;
		bool showClear = !brand.empty() || !tagIds.empty() || favorite || favoriteQuery;
		if (clearButton->isVisible() != showClear)
			clearButton->setVisible(showClear);
		float clearW = showClear ? iconBtnW : 0.f;
		float gapCount = showClear ? 2.f : 1.f;
		float choiceW = std::floor(std::max(0.f, innerW - clearW - gapX * gapCount) / 2.f);
		if (!headerCompact)
			choiceW = std::min(choiceW, 300.f);
		brandButton->box = math::Rect(x0, y, choiceW, row2H);
		tagButton->box = math::Rect(x0 + choiceW + gapX, y, choiceW, row2H);
		if (showClear)
			clearButton->box = math::Rect(x0 + (choiceW + gapX) * 2.f, y, clearW, row2H);
		y += row2H + margin;

		headerHeight = y;
		headerLayout->box.pos = math::Vec(0, 0);
		headerLayout->box.size = math::Vec(contentW, headerHeight);
		(void) vg;
	}

	void layoutFooter(float contentW) {
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		bool pinned = settings::browserPinned;
		bool compact = pinned || contentW < 760.f;
		bool tight = contentW < 340.f;
		float margin = tight ? 8.f : 10.f;
		float gapX = tight ? 4.f : 6.f;
		float innerW = std::max(0.f, contentW - margin * 2.f);
		footerLayout->box.pos = math::Vec(0.f, std::max(0.f, box.size.y - footerHeight));
		footerLayout->box.size = math::Vec(contentW, footerHeight);

		const float btnH = 24.f;
		float y = (footerHeight - btnH) * 0.5f;
		float moreW = tight ? 26.f : 28.f;
		moreButton->box.pos = math::Vec(margin + innerW - moreW, y);
		moreButton->box.size = math::Vec(moreW, btnH);

		sortButton->compact = compact;
		int sortId = math::clamp((int) settings::browserSort, 0, (int) settings::BROWSER_SORT_RANDOM);
		std::string sortLabel = compact ? getSortNames()[sortId] : (string::translate("Browser.sort") + getSortNames()[sortId]);
		float sortNeeded = browserMeasure(vg, sortLabel, 11.5f, B_FONT_MEDIUM) + (compact ? 46.f : 66.f);
		float sortMax = std::max(60.f, innerW - moreW - gapX - 44.f);
		float sortW = math::clamp(sortNeeded, 60.f, sortMax);
		sortButton->box.pos = math::Vec(margin + innerW - moreW - gapX - sortW, y);
		sortButton->box.size = math::Vec(sortW, btnH);

		float countW = std::max(0.f, innerW - moreW - gapX - sortW - gapX);
		countLabel->box.pos = math::Vec(margin, 0.f);
		countLabel->box.size = math::Vec(countW, footerHeight);
	}

	void removeActivePreview(ModelBox* mb) {
		if (!mb)
			return;
		activePreviews.erase(std::remove(activePreviews.begin(), activePreviews.end(), mb), activePreviews.end());
	}

	void releaseAllPreviews() {
		for (ModelBox* mb : activePreviews) {
			if (mb && mb->inActivePreviews)
				mb->releasePreview();
		}
		activePreviews.clear();
	}

	void clearTooltips() {
		hideBrowserTooltip(&favoriteButton->tooltip);
		hideBrowserTooltip(&pinButton->tooltip);
		hideBrowserTooltip(&closeButton->tooltip);
		hideBrowserTooltip(&clearButton->tooltip);
		hideBrowserTooltip(&moreButton->tooltip);
		if (modelContainer) {
			for (Widget* w : modelContainer->children) {
				ModelBox* mb = reinterpret_cast<ModelBox*>(w);
				if (mb)
					mb->setTooltip(NULL);
			}
		}
	}

	bool hasActiveFilters() const {
		return !brand.empty() || !tagIds.empty() || favorite || favoriteQuery || !search.empty();
	}

	void clearSearch() {
		searchField->setText("");
		search.clear();
		pendingSearch.clear();
		searchPending = false;
		selectedBox = NULL;
		refresh();
	}

	void handleEscape() {
		flushPendingSearch();
		if (!searchField->text.empty() || !search.empty()) {
			clearSearch();
			return;
		}
		if (APP && APP->scene && APP->scene->browser)
			APP->scene->browser->hide();
	}

	void moveKeyboardSelection(int delta) {
		flushPendingSearch();
		if (visibleOrder.empty()) {
			selectedBox = NULL;
			return;
		}
		int n = (int) visibleOrder.size();
		int idx = -1;
		if (selectedBox) {
			for (int i = 0; i < n; i++) {
				if (visibleOrder[i] == selectedBox) {
					idx = i;
					break;
				}
			}
		}
		if (idx < 0)
			idx = delta > 0 ? 0 : n - 1;
		else
			idx = math::clamp(idx + delta, 0, n - 1);
		selectedBox = visibleOrder[idx];
		if (modelScroll && selectedBox)
			modelScroll->scrollTo(selectedBox->box);
	}

	void activateKeyboardSelection() {
		flushPendingSearch();
		ModelBox* mb = selectedBox;
		if (mb) {
			bool stillVisible = false;
			for (ModelBox* m : visibleOrder) {
				if (m == mb) {
					stillVisible = true;
					break;
				}
			}
			if (!stillVisible)
				mb = NULL;
		}
		if (!mb && !visibleOrder.empty())
			mb = visibleOrder[0];
		if (!mb || !mb->model)
			return;
		bool pinned = settings::browserPinned;
		chooseModel(mb->model, this, pinned, pinned);
	}

	void step() override {
		// Drain boxes detached by a previous rebuild outside widget/event callbacks.
		drainPendingModelBoxDeletes();
		double stepNow = system::getTime();
		double frameMs = lastStepTime > 0.0 ? (stepNow - lastStepTime) * 1000.0 : 0.0;
		lastStepTime = stepNow;

		// Scrolling is input-driven: detect offset changes before preview work.
		bool offsetMoved = false;
		if (modelScroll) {
			math::Vec cur = modelScroll->offset;
			if (cur.x != lastStepScrollOffset.x || cur.y != lastStepScrollOffset.y) {
				offsetMoved = true;
				lastStepScrollOffset = cur;
			}
		}
		if (offsetMoved)
			scrollActiveUntil = stepNow + 0.10;
		bool scrollActive = stepNow < scrollActiveUntil;

		if (scrollTrace) {
			// Ignore huge occluded/gap frames in max metrics.
			double sampleFrameMs = (frameMs > 0.0 && frameMs < 2000.0) ? frameMs : 0.0;
			if (scrollTraceWindowUntil > 0.0 && prevScrollMoved) {
				scrollTraceFrames++;
				scrollTraceMaxFrameMs = std::max(scrollTraceMaxFrameMs, sampleFrameMs);
				scrollTraceMaxStepMs = std::max(scrollTraceMaxStepMs, lastStepWorkMs);
				scrollTraceMaxDrawMs = std::max(scrollTraceMaxDrawMs, lastDrawMs);
				scrollTraceUploads += lastStepUploads;
				scrollTraceMaxUploadMs = std::max(scrollTraceMaxUploadMs, lastStepUploadMs);
				scrollTraceRenders += lastStepRenders;
				scrollTraceMaxRenderMs = std::max(scrollTraceMaxRenderMs, lastStepRenderMs);
				scrollTraceCacheHits += lastStepCacheHits;
				if (frameMs > 32.0 && frameMs < 2000.0)
					INFO("BROWSER_SCROLL_SPIKE frame=%.3f step=%.3f draw=%.3f uploads=%d uploadMs=%.3f renders=%d renderMs=%.3f hits=%d",
					     frameMs, lastStepWorkMs, lastDrawMs, lastStepUploads, lastStepUploadMs, lastStepRenders, lastStepRenderMs, lastStepCacheHits);
			}
			else if (scrollTraceWindowUntil > 0.0 && scrollTraceFrames > 0) {
				// Post-scroll catch-up frames until the trace window closes.
				scrollTraceResumeFrames++;
				scrollTraceResumeMaxFrameMs = std::max(scrollTraceResumeMaxFrameMs, sampleFrameMs);
				scrollTraceResumeUploads += lastStepUploads;
				scrollTraceResumeRenders += lastStepRenders;
				scrollTraceResumeCacheHits += lastStepCacheHits;
			}
			if (scrollTraceWindowUntil > 0.0 && stepNow > scrollTraceWindowUntil) {
				if (scrollTraceFrames > 0) {
					INFO("BROWSER_SCROLL_SUMMARY frames=%d maxFrame=%.3f maxStep=%.3f maxDraw=%.3f uploads=%d maxUploadMs=%.3f renders=%d maxRenderMs=%.3f cacheHits=%d",
					     scrollTraceFrames, scrollTraceMaxFrameMs, scrollTraceMaxStepMs, scrollTraceMaxDrawMs,
					     scrollTraceUploads, scrollTraceMaxUploadMs, scrollTraceRenders, scrollTraceMaxRenderMs, scrollTraceCacheHits);
					INFO("BROWSER_SCROLL_RESUME frames=%d maxFrame=%.3f uploads=%d renders=%d cacheHits=%d",
					     scrollTraceResumeFrames, scrollTraceResumeMaxFrameMs,
					     scrollTraceResumeUploads, scrollTraceResumeRenders, scrollTraceResumeCacheHits);
				}
				scrollTraceWindowUntil = 0.0;
				scrollTraceFrames = 0;
				scrollTraceUploads = 0;
				scrollTraceRenders = 0;
				scrollTraceCacheHits = 0;
				scrollTraceMaxFrameMs = 0.0;
				scrollTraceMaxStepMs = 0.0;
				scrollTraceMaxDrawMs = 0.0;
				scrollTraceMaxUploadMs = 0.0;
				scrollTraceMaxRenderMs = 0.0;
				scrollTraceResumeFrames = 0;
				scrollTraceResumeUploads = 0;
				scrollTraceResumeRenders = 0;
				scrollTraceResumeCacheHits = 0;
				scrollTraceResumeMaxFrameMs = 0.0;
			}
			if (offsetMoved) {
				if (scrollTraceWindowUntil <= 0.0) {
					scrollTraceFrames = 0;
					scrollTraceUploads = 0;
					scrollTraceRenders = 0;
					scrollTraceCacheHits = 0;
					scrollTraceMaxFrameMs = 0.0;
					scrollTraceMaxStepMs = 0.0;
					scrollTraceMaxDrawMs = 0.0;
					scrollTraceMaxUploadMs = 0.0;
					scrollTraceMaxRenderMs = 0.0;
					scrollTraceResumeFrames = 0;
					scrollTraceResumeUploads = 0;
					scrollTraceResumeRenders = 0;
					scrollTraceResumeCacheHits = 0;
					scrollTraceResumeMaxFrameMs = 0.0;
				}
				scrollTraceWindowUntil = stepNow + 0.5;
			}
		}

		bool typingActive = stepNow < previewResumeTime;
		if (typingActive) {
			if (searchTrace && frameMs > 32.0 && frameMs < 2000.0)
				INFO("BROWSER_TYPING_SPIKE frame=%.3f step=%.3f draw=%.3f query=%s", frameMs, lastStepWorkMs, lastDrawMs, search.c_str());
			if (frameMs > 0.0 && frameMs < 2000.0 && frameMs > maxTypingFrameMs)
				maxTypingFrameMs = frameMs;
			typingWindowActive = true;
		}
		else if (typingWindowActive) {
			if (searchTrace)
				INFO("BROWSER_TYPING_SUMMARY %.3f", maxTypingFrameMs);
			maxTypingFrameMs = 0.0;
			typingWindowActive = false;
		}
		bool pinned = settings::browserPinned;
		bool visibleNow = isVisible() && parent && parent->isVisible();
		if (visibleNow && (!wasVisible || (pinned && !wasPinned)))
			searchFocusRequested = true;
		wasVisible = visibleNow;
		wasPinned = pinned;

		searchAppliedThisStep = false;
		if (!ownerContext_.load(std::memory_order_acquire))
			ownerContext_.store(contextGet(), std::memory_order_release);
		// Each browser owns its model index and revision. Only rebuild this
		// browser's snapshot when the plugin registry revision actually changes.
		if (seenPluginsRevision_ != plugin::getPluginsRevision()) {
			applyPluginRevisionRebuild();
		}
		else {
			bool metadataChanged = false;
			if (settingsModuleRevision_ != settings::moduleRevision) {
				settingsModuleRevision_ = settings::moduleRevision;
				if (updateKeywordIndex())
					metadataChanged = true;
			}
			if (indexLanguage_ != settings::language) {
				if (rebuildSearchIndexFields())
					metadataChanged = true;
			}
			uint64_t kwRevision = keywordRevision_.load(std::memory_order_acquire);
			if (kwRevision != seenKeywordRevision_) {
				seenKeywordRevision_ = kwRevision;
				if (updateKeywordIndex())
					metadataChanged = true;
			}
			uint64_t favRevision = favoriteRevision_.load(std::memory_order_acquire);
			if (favRevision != seenFavoriteRevision_) {
				seenFavoriteRevision_ = favRevision;
				metadataChanged = true;
			}
			if (seenPluginsRevision_ == -1) {
				applyPluginRevisionRebuild();
			}
			else if (metadataChanged) {
				modelDbRevision_++;
				appliedDbRevision_ = modelDbRevision_;
				refreshMetadata();
				refresh(true);
			}
			else if (appliedDbRevision_ != modelDbRevision_) {
				appliedDbRevision_ = modelDbRevision_;
				refreshMetadata();
				refresh(true);
			}
		}
		flushPendingSearch();

		if (parent) {
			if (pinned) {
				box = parent->box.zeroPos();
			}
			else {
				// Keep the modal browser inside the visible workspace so the script
				// console/footer never clip its panel or hide its footer.
				math::Rect workspace = (APP && APP->scene) ? APP->scene->getContentBox() : parent->box.zeroPos();
				float margin = std::min(24.f, std::max(8.f, std::min(workspace.size.x, workspace.size.y) * 0.04f));
				box = workspace.grow(math::Vec(-margin, -margin));
				box.size = math::Vec(std::max(0.f, box.size.x), std::max(0.f, box.size.y));
			}
		}

		updateCacheWarmup();
		layoutHeader();

		const float margin = 10.f;
		float contentW = std::max(0.f, box.size.x - (pinned ? kResizeGutter : 0.f));
		layoutFooter(contentW);
		modelScroll->box.pos = math::Vec(0.f, headerHeight);
		modelScroll->box.size = math::Vec(contentW, std::max(0.f, box.size.y - headerHeight - footerHeight));
		float scrollbarW = modelScroll->verticalScrollbar->box.size.x;
		float containerWidth = std::max(0.f, modelScroll->box.size.x - scrollbarW);
		modelMargin->box.size.x = containerWidth + margin;
		if (containerWidth != lastModelContainerWidth) {
			lastModelContainerWidth = containerWidth;
			modelContainer->box.size.x = containerWidth;
			modelContainer->markDirty();
		}
		float fitWidth = std::max(0.f, containerWidth - 2.f * margin);
		if (fitWidth != modelFitWidth) {
			modelFitWidth = fitWidth;
			for (Widget* w : modelContainer->children) {
				ModelBox* mb = reinterpret_cast<ModelBox*>(w);
				if (mb)
					mb->updateZoom();
			}
			modelContainer->markDirty();
		}
		if (modelContainer->layoutDirty) {
			modelContainer->step();
		}
		modelMargin->box.size.y = modelContainer->box.size.y + margin;
		if (modelContainer->layoutDirty) {
			modelContainer->step();
			modelMargin->box.size.y = modelContainer->box.size.y + margin;
		}
		if (scrollToSelectionPending) {
			scrollToSelectionPending = false;
			if (selectedBox)
				modelScroll->scrollTo(selectedBox->box);
		}

		// Check if preferDarkPanels has changed
		if (settings::preferDarkPanels != lastPreferDarkPanels) {
			lastPreferDarkPanels = settings::preferDarkPanels;
			// Request module framebuffers to re-render
			Widget::DirtyEvent eDirty;
			modelContainer->onDirty(eDirty);
		}

		// Refresh/selection/layout may move the scroll offset after the initial
		// check; treat that as scroll activity too so no preview work leaks into
		// a frame that jumped to a new viewport.
		if (modelScroll) {
			math::Vec cur = modelScroll->offset;
			if (cur.x != lastStepScrollOffset.x || cur.y != lastStepScrollOffset.y) {
				lastStepScrollOffset = cur;
				offsetMoved = true;
				scrollActiveUntil = stepNow + 0.10;
				scrollActive = true;
			}
		}

		// Keep search/typing and scrolling frames free of preview renders and
		// GPU texture uploads. Scrolling still starts asynchronous cache loads so
		// previews are ready as soon as the scroll settles.
		bool typingSuspended = searchAppliedThisStep || searchPending || stepNow < previewResumeTime;
		bool interactionSuspended = !visibleNow || typingSuspended || scrollActive;
		// Also pause shared PreviewService renders for other views (e.g. NodalView)
		// while the browser interaction would otherwise trigger a render.
		previewSetRenderPausedForContext(previewContext(), interactionSuspended);
		previewUploadBudget = interactionSuspended ? 0 : 4;
		previewUploadBudgetMs = interactionSuspended ? 0.0 : 2.0;
		lastStepUploads = 0;
		lastStepUploadMs = 0.0;
		lastStepRenders = 0;
		lastStepRenderMs = 0.0;
		lastStepCacheHits = 0;
		if (!interactionSuspended && stepNow >= nextPreviewRenderTime) {
			double renderStart = system::getTime();
			bool rendered = previewStepForContext(previewContext(), 1);
			if (rendered) {
				double renderMs = (system::getTime() - renderStart) * 1000.0;
				lastStepRenders = 1;
				lastStepRenderMs = renderMs;
				// One cache-miss render per frame for fast catch-up. Only genuinely
				// expensive renders are throttled so frames keep 60 fps headroom.
				double cooldown = 0.0;
				if (renderMs > 12.0)
					cooldown = std::min(0.20, (renderMs - 12.0) * 0.004);
				nextPreviewRenderTime = stepNow + cooldown;
			}
		}
		else {
			// Harvest finished disk cache loads without starting a render.
			previewStepForContext(previewContext(), 0);
		}
		if (visibleNow && !typingSuspended)
			prepareVisiblePreviews(!scrollActive);

		// Feed the background cache indexing service with the models currently
		// near the viewport so it prioritizes them over the rest of the library.
		// Stable slug pairs are used instead of raw Model* pointers, and the
		// service validates them under PluginLock when it uses them.
		if (visibleNow) {
			warmPriorityKeys.clear();
			if (modelScroll && !visibleOrder.empty() && modelScroll->box.size.y > 0.f) {
				float viewTop = modelScroll->offset.y;
				const std::vector<ModelBox*>& boxes = visibleOrder;
				size_t lo = 0, hi = boxes.size();
				while (lo < hi) {
					size_t mid = lo + (hi - lo) / 2;
					if (boxes[mid]->box.getBottom() < viewTop)
						lo = mid + 1;
					else
						hi = mid;
				}
				size_t end = std::min(boxes.size(), lo + 96);
				for (size_t i = lo; i < end; i++) {
					ModelBox* mb = boxes[i];
					if (mb && !mb->pluginSlug.empty() && !mb->modelSlug.empty())
						warmPriorityKeys.emplace_back(mb->pluginSlug, mb->modelSlug);
				}
			}
			previewWarmServiceUpdateKeys(warmClientId, true, warmPriorityKeys, scrollActive || typingSuspended);
		}
		else {
			previewWarmServiceUpdateKeys(warmClientId, false, warmPriorityKeys, false);
		}
		prevScrollMoved = offsetMoved;
		OpaqueWidget::step();
		if (searchInputTime > 0.0) {
			double latencyMs = (system::getTime() - searchInputTime) * 1000.0;
			searchInputTime = 0.0;
			if (searchTrace)
				INFO("BROWSER_SEARCH_LATENCY %.3f", latencyMs);
		}
		lastStepWorkMs = (system::getTime() - stepNow) * 1000.0;
	}

	void onContextDestroy(const widget::Widget::ContextDestroyEvent& e) override {
		cancelPreviewRequests();
		releaseAllPreviews();
		clearPreviewTextureCache();
		previewWarmServiceUpdateKeys(warmClientId, false, warmPriorityKeys, false);
		previewSetRenderPausedForContext(previewContext(), false);
		previewReleaseContext(previewContext());
		resetBrowserFontsForContext(e.vg);
		OpaqueWidget::onContextDestroy(e);
	}

	void drawEmptyState(const DrawArgs& args, float contentW) {
		if (!modelScroll || modelContainer->children.empty())
			return;
		math::Rect area = modelScroll->box;
		if (area.size.y < 90.f || contentW < 100.f)
			return;
		const theme::Palette& p = theme::palette();
		float cx = area.pos.x + contentW * 0.5f;
		float cy = area.pos.y + std::min(area.size.y * 0.30f, 140.f);
		float iconSize = 36.f;
		ui::drawIcon(args.vg, "search", math::Vec(cx - iconSize * 0.5f, cy), iconSize, color::alpha(p.muted, 0.45f));
		std::string title = string::translate("Browser.noModulesTitle");
		float titleY = cy + iconSize + 22.f;
		browserText(args.vg, browserEllipsize(args.vg, title, 15.f, B_FONT_SEMIBOLD, std::max(60.f, contentW - 60.f)), cx, titleY, 15.f, B_FONT_SEMIBOLD, color::alpha(p.text, 0.85f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		std::string hint = string::translate("Browser.noModulesHint");
		browserParagraph(args.vg, hint, cx, titleY + 16.f, math::clamp(contentW - 64.f, 140.f, 360.f), 12.f, B_FONT_REGULAR, color::alpha(p.muted, 0.9f));
	}

	void draw(const DrawArgs& args) override {
		double drawStart = system::getTime();
		const theme::Palette& p = theme::palette();
		bool pinned = settings::browserPinned;
		float w = box.size.x;
		float h = box.size.y;
		float contentW = std::max(0.f, w - (pinned ? kResizeGutter : 0.f));
		if (pinned) {
			nvgBeginPath(args.vg);
			nvgRect(args.vg, 0.f, 0.f, w, h);
			nvgFillColor(args.vg, p.panel);
			nvgFill(args.vg);
		}
		else {
			float radius = 10.f;
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 0.5f, 0.5f, std::max(0.f, w - 1.f), std::max(0.f, h - 1.f), radius);
			nvgFillColor(args.vg, p.panel);
			nvgFill(args.vg);
			nvgStrokeWidth(args.vg, 1.f);
			nvgStrokeColor(args.vg, color::alpha(p.borderStrong, 0.9f));
			nvgStroke(args.vg);
		}
		if (headerHeight > 0.f) {
			float radius = pinned ? 0.f : 10.f;
			nvgBeginPath(args.vg);
			if (radius > 0.f)
				nvgRoundedRectVarying(args.vg, 0.5f, 0.5f, std::max(0.f, contentW - 1.f), headerHeight, radius, radius, 0.f, 0.f);
			else
				nvgRect(args.vg, 0.f, 0.f, contentW, headerHeight);
			nvgFillColor(args.vg, p.header);
			nvgFill(args.vg);
			nvgBeginPath(args.vg);
			nvgMoveTo(args.vg, radius > 0.f ? 1.f : 0.f, headerHeight - 0.5f);
			nvgLineTo(args.vg, contentW, headerHeight - 0.5f);
			nvgStrokeWidth(args.vg, 1.f);
			nvgStrokeColor(args.vg, p.separator);
			nvgStroke(args.vg);
		}
		if (footerHeight > 0.f && box.size.y > footerHeight) {
			float footerTop = box.size.y - footerHeight;
			nvgBeginPath(args.vg);
			nvgMoveTo(args.vg, pinned ? 0.f : 1.f, footerTop + 0.5f);
			nvgLineTo(args.vg, contentW, footerTop + 0.5f);
			nvgStrokeWidth(args.vg, 1.f);
			nvgStrokeColor(args.vg, p.separator);
			nvgStroke(args.vg);
		}
		Widget::draw(args);
		if (resultCount == 0)
			drawEmptyState(args, contentW);
		lastDrawMs = (system::getTime() - drawStart) * 1000.0;
	}

	void scheduleSearch(const std::string& value) {
		double now = system::getTime();
		bool newTypingBurst = now >= previewResumeTime;
		if (!searchPending)
			searchInputTime = now;
		if (newTypingBurst) {
			// Do not charge the frame preceding the first keystroke to the typing window.
			maxTypingFrameMs = 0.0;
			lastStepTime = 0.0;
		}
		// Suspend expensive preview renders/uploads while the user is typing.
		previewResumeTime = now + 0.35;
		pendingSearch = value;
		searchPending = true;
	}

	void flushPendingSearch() {
		if (!searchPending)
			return;
		bool changed = pendingSearch != search;
		searchPending = false;
		if (!changed)
			return;
		search = pendingSearch;
		refresh();
		searchAppliedThisStep = true;
	}

	void clearFavoriteQuery() {
		std::string query;
		if (parseFavoriteQuery(searchField->text, &query)) {
			searchField->setText(query);
			search = query;
			pendingSearch = query;
			searchPending = false;
		}
		else {
			flushPendingSearch();
		}
		favoriteQuery = false;
		refresh();
	}

	void refresh(bool preserveView = false) {
		if (searchPending) {
			searchPending = false;
			search = pendingSearch;
			if (searchInputTime <= 0.0)
				searchInputTime = system::getTime();
		}
		math::Vec oldOffset = modelScroll->offset;
		ModelBox* oldSelected = selectedBox;
		if (!preserveView)
			modelScroll->offset = math::Vec();

		std::string query;
		bool queryFavorites = parseFavoriteQuery(search, &query);
		favoriteQuery = queryFavorites;
		bool favoriteFilter = favorite || queryFavorites;
		bool hasSearch = !query.empty();

		// Hide only boxes from the previous visible result set.
		for (ModelBox* m : visibleOrder)
			m->setVisible(false);
		visibleBrands.clear();
		visibleBrandCounts.clear();
		visibleTags.clear();
		visibleOrder.clear();
		int count = 0;

		auto consider = [&](const SearchMeta& meta, float score) {
			ModelBox* m = meta.box;
			if (!m || !m->model || !m->model->plugin)
				return;
			plugin::Model* model = m->model;
			bool baseVisible = meta.baseVisible != 0;
			bool favoriteOk = !favoriteFilter || meta.favorite != 0;
			bool tagMatch = true;
			for (int tagId : tagIds) {
				if (std::find(model->tagIds.begin(), model->tagIds.end(), tagId) == model->tagIds.end()) {
					tagMatch = false;
					break;
				}
			}
			bool brandMatch = brand.empty() || model->plugin->brand == brand;
			bool visible = baseVisible && favoriteOk && tagMatch && brandMatch;
			m->searchScore = score;
			m->setVisible(visible);

			if (baseVisible && favoriteOk) {
				if (tagMatch) {
					visibleBrands.insert(model->plugin->brand);
					visibleBrandCounts[model->plugin->brand]++;
				}
				if (brandMatch) {
					for (int tagId : model->tagIds)
						visibleTags.insert(tagId);
				}
			}

			if (visible) {
				visibleOrder.push_back(m);
				count++;
			}
		};

		if (hasSearch) {
			searchHits.clear();
			searchIndex_.search(query, &searchHits);
			for (const SearchHit& hit : searchHits) {
				if (hit.id >= metaBySearchId.size())
					continue;
				const SearchMeta& meta = metaBySearchId[hit.id];
				if (!meta.box || !meta.baseVisible)
					continue;
				consider(meta, hit.score);
			}
			// SearchIndex returns hits sorted by score, so filtering preserves order.
		}
		else {
			for (const SearchMeta& meta : metaBySearchId)
				consider(meta, 0.f);

			switch (settings::browserSort) {
				case settings::BROWSER_SORT_UPDATED:
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						if (a->sortModified != b->sortModified)
							return a->sortModified > b->sortModified;
						int c = a->sortBrand.compare(b->sortBrand);
						if (c != 0)
							return c < 0;
						c = a->sortPluginName.compare(b->sortPluginName);
						if (c != 0)
							return c < 0;
						return a->modelIndex < b->modelIndex;
					});
					break;
				case settings::BROWSER_SORT_LAST_USED:
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						if (a->sortLastUsed != b->sortLastUsed)
							return a->sortLastUsed > b->sortLastUsed;
						if (a->sortModified != b->sortModified)
							return a->sortModified > b->sortModified;
						int c = a->sortBrand.compare(b->sortBrand);
						if (c != 0)
							return c < 0;
						c = a->sortPluginName.compare(b->sortPluginName);
						if (c != 0)
							return c < 0;
						return a->modelIndex < b->modelIndex;
					});
					break;
				case settings::BROWSER_SORT_MOST_USED:
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						if (a->sortAdded != b->sortAdded)
							return a->sortAdded > b->sortAdded;
						if (a->sortLastUsed != b->sortLastUsed)
							return a->sortLastUsed > b->sortLastUsed;
						if (a->sortModified != b->sortModified)
							return a->sortModified > b->sortModified;
						int c = a->sortBrand.compare(b->sortBrand);
						if (c != 0)
							return c < 0;
						c = a->sortPluginName.compare(b->sortPluginName);
						if (c != 0)
							return c < 0;
						return a->modelIndex < b->modelIndex;
					});
					break;
				case settings::BROWSER_SORT_BRAND:
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						int c = a->sortBrand.compare(b->sortBrand);
						if (c != 0)
							return c < 0;
						c = a->sortPluginName.compare(b->sortPluginName);
						if (c != 0)
							return c < 0;
						return a->modelIndex < b->modelIndex;
					});
					break;
				case settings::BROWSER_SORT_NAME:
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						int c = a->sortModelName.compare(b->sortModelName);
						if (c != 0)
							return c < 0;
						c = a->sortBrand.compare(b->sortBrand);
						if (c != 0)
							return c < 0;
						return a->modelIndex < b->modelIndex;
					});
					break;
				case settings::BROWSER_SORT_RANDOM:
					for (ModelBox* m : visibleOrder)
						m->randomKey = random::u64();
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						return a->randomKey < b->randomKey;
					});
					break;
			}
		}

		modelContainer->markDirty();

		bool selectedStillVisible = false;
		if (oldSelected) {
			for (ModelBox* m : visibleOrder) {
				if (m == oldSelected) {
					selectedStillVisible = true;
					break;
				}
			}
		}
		if (preserveView) {
			modelScroll->offset = oldOffset;
			selectedBox = selectedStillVisible ? oldSelected : NULL;
		}
		else if (selectedStillVisible && oldSelected) {
			selectedBox = oldSelected;
			// Keep the preserved keyboard selection in view without reusing a
			// stale raw scroll offset from a different result set.
			scrollToSelectionPending = true;
		}
		else {
			selectedBox = NULL;
			modelScroll->offset = math::Vec();
			scrollToSelectionPending = false;
		}
		resultCount = count;
		countText = (count == 1) ? string::translate("Browser.modulesOne") : string::f(string::translate("Browser.modulesMany"), count);
	}

	void clear() {
		search = "";
		pendingSearch.clear();
		searchPending = false;
		searchField->setText("");
		search = "";
		pendingSearch.clear();
		searchPending = false;
		searchInputTime = 0.0;
		brand = "";
		tagIds = {};
		favorite = false;
		favoriteQuery = false;
		selectedBox = NULL;
		refresh();
	}

	void onButton(const ButtonEvent& e) override {
		Widget::onButton(e);
		e.stopPropagating();
		// Consume all mouse buttons
		if (!e.isConsumed())
			e.consume(this);
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			if (e.isKeyCommand(GLFW_KEY_DOWN)) {
				moveKeyboardSelection(1);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_UP)) {
				moveKeyboardSelection(-1);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER)) {
				activateKeyboardSelection();
				e.consume(this);
				return;
			}
		}
		if (e.action == GLFW_PRESS) {
			// Secret key command to dump all visible modules into rack
			if (e.isKeyCommand(GLFW_KEY_F2, RACK_MOD_CTRL | GLFW_MOD_SHIFT | GLFW_MOD_ALT)) {
				int count = 0;
				for (widget::Widget* w : modelContainer->children) {
					ModelBox* mb = dynamic_cast<ModelBox*>(w);
					if (!mb)
						continue;
					if (!mb->visible)
						continue;
					count++;
					DEBUG("Dumping into rack (%d): %s/%s", count, mb->model->plugin->slug.c_str(), mb->model->slug.c_str());
					bool pinned = settings::browserPinned;
					chooseModel(mb->model, this, pinned, pinned);
				}
				e.consume(this);
			}
		}

		if (e.isConsumed())
			return;
		OpaqueWidget::onHoverKey(e);
	}
};


// Implementations to resolve dependencies


static void markBrowserMetadataChanged(Browser* browser) {
	if (browser)
		browser->modelDbRevision_++;
}


inline void ModelBox::updateZoom() {
	placeholderWidth = -1.f;
	float zoom = std::pow(2.f, settings::browserZoom);
	float width = (realWidth > 0.f ? realWidth : 12.f * RACK_GRID_WIDTH) * zoom;
	float height = RACK_GRID_HEIGHT * zoom;
	// In pinned mode, fit oversized modules inside the docked column so the
	// list never needs horizontal scrolling. Aspect ratio is preserved.
	if (settings::browserPinned && browser && browser->modelFitWidth > 0.f && width > browser->modelFitWidth) {
		float scale = browser->modelFitWidth / width;
		width = browser->modelFitWidth;
		height *= scale;
	}
	box.size = math::Vec(width, height).ceil();
}


inline void BrowserOverlay::onHide(const HideEvent& e) {
	// Do not leave keyboard focus on a hidden descendant of the browser.
	if (APP && APP->event) {
		widget::Widget* selected = APP->event->getSelectedWidget();
		for (widget::Widget* w = selected; w; w = w->parent) {
			if (w == this) {
				APP->event->setSelectedWidget(NULL);
				break;
			}
		}
	}
	for (Widget* child : children) {
		Browser* browser = dynamic_cast<Browser*>(child);
		if (browser) {
			browser->cancelPreviewRequests();
			browser->releaseAllPreviews();
			browser->clearTooltips();
			browser->wasVisible = false;
			browser->searchFocusRequested = true;
			// Keep the background cache client alive but drop any interactive
			// pause/yield state that would otherwise persist while hidden.
			previewWarmServiceUpdateKeys(browser->warmClientId, false, browser->warmPriorityKeys, false);
			previewSetRenderPausedForContext(browser->previewContext(), false);
		}
	}
	MenuOverlay::onHide(e);
}


inline ModelBox::~ModelBox() {
	cancelPreviewLoad();
	previewTexture.reset();
	imageHandle = -1;
	if (browser) {
		browser->removeActivePreview(this);
		if (browser->selectedBox == this)
			browser->selectedBox = NULL;
		std::vector<ModelBox*>& warm = browser->cacheWarmBoxes;
		warm.erase(std::remove(warm.begin(), warm.end(), this), warm.end());
	}
}

inline std::string ModelBox::previewCachePath() const {
	if (browser)
		return browser->modelCachePath(model);
	return previewCachePathForModel(model);
}

inline void ModelBox::addActivePreview() {
	if (inActivePreviews || !browser)
		return;
	inActivePreviews = true;
	browser->activePreviews.push_back(this);
}

inline void ModelBox::cancelPreviewLoad() {
	if (previewRequestId != 0) {
		Context* context = browser ? browser->previewContext() : contextGet();
		previewCancelForContext(context, previewRequestId);
		previewRequestId = 0;
	}
}

inline void ModelBox::onContextDestroy(const widget::Widget::ContextDestroyEvent& e) {
	cancelPreviewLoad();
	previewTexture.reset();
	imageHandle = -1;
	if (browser)
		browser->removeActivePreview(this);
	imageWidth = 0;
	imageHeight = 0;
	placeholderWidth = -1.f;
	inActivePreviews = false;
	OpaqueWidget::onContextDestroy(e);
}

inline bool ModelBox::preparePreview(bool allowUpload) {
	// Rendering cache misses is time-sliced by PreviewService::step(), not here.
	if (imageHandle >= 0 && (!previewTexture ||
	    previewTexture->contextGeneration != window::getRenderContextGeneration())) {
		previewTexture.reset();
		imageHandle = -1;
		imageWidth = 0;
		imageHeight = 0;
	}
	if (imageHandle >= 0 || previewFailed || !model || !model->plugin)
		return false;
	if (!APP || !APP->window || !APP->window->vg)
		return false;

	// Reattach a cached GPU texture instantly, even while scrolling: no request,
	// decode or upload is needed for a preview seen earlier in the session.
	std::string cachePath;
	if (browser) {
		cachePath = previewCachePath();
		std::shared_ptr<PreviewTexture> cached = browser->acquirePreviewTexture(cachePath);
		if (cached) {
			if (previewRequestId != 0)
				cancelPreviewLoad();
			previewTexture = cached;
			imageHandle = cached->handle;
			imageWidth = cached->width;
			imageHeight = cached->height;
			float zoom = std::pow(2.f, settings::browserZoom);
			float dpr = browser ? browser->previewDpr() : previewPixelRatio();
			realWidth = static_cast<float>(cached->width) / (zoom * dpr);
			updateZoom();
			addActivePreview();
			browser->lastStepCacheHits++;
			browser->notePreviewCached(this);
			return true;
		}
	}

	if (previewRequestId == 0) {
		Context* context = browser ? browser->previewContext() : contextGet();
		previewRequestId = previewRequestForContext(context, model);
		if (previewRequestId == 0)
			return false;
		// Track pending requests alongside active textures so requests for boxes
		// scrolled out of view are canceled and never exhaust PreviewService.
		addActivePreview();
	}

	// During active scrolling/search, only warm the CPU/disk cache: never upload
	// a texture or block the UI frame. Bound uploads per idle frame by count and
	// a small time budget so large previews do not pile up in one frame.
	if (!allowUpload || (browser && (browser->previewUploadBudget <= 0 || browser->previewUploadBudgetMs <= 0.0)))
		return false;

	ModulePreviewResult result;
	Context* requestContext = browser ? browser->previewContext() : contextGet();
	if (!previewPollForContext(requestContext, previewRequestId, &result))
		return false;
	previewRequestId = 0;
	if (!result.ready || !result.pixels || result.width <= 0 || result.height <= 0) {
		releasePreview();
		previewFailed = true;
		return false;
	}

	double uploadStart = system::getTime();
	int handle = nvgCreateImageRGBA(APP->window->vg, result.width, result.height, NVG_IMAGE_PREMULTIPLIED, result.pixels->data());
	double uploadMs = (system::getTime() - uploadStart) * 1000.0;
	if (handle <= 0) {
		releasePreview();
		previewFailed = true;
		return false;
	}

	std::shared_ptr<PreviewTexture> texture = std::make_shared<PreviewTexture>();
	texture->handle = handle;
	texture->width = result.width;
	texture->height = result.height;
	texture->bytes = static_cast<size_t>(result.width) * static_cast<size_t>(result.height) * 4ull;
	texture->path = cachePath;
	texture->contextGeneration = window::getRenderContextGeneration();

	if (browser) {
		if (browser->previewUploadBudget > 0)
			browser->previewUploadBudget--;
		browser->previewUploadBudgetMs -= uploadMs;
		browser->lastStepUploads++;
		browser->lastStepUploadMs += uploadMs;
		if (!cachePath.empty())
			browser->storePreviewTexture(cachePath, texture);
	}
	float zoom = std::pow(2.f, settings::browserZoom);
	float dpr = browser ? browser->previewDpr() : previewPixelRatio();
	previewTexture = texture;
	imageHandle = handle;
	imageWidth = result.width;
	imageHeight = result.height;
	realWidth = static_cast<float>(result.width) / (zoom * dpr);
	updateZoom();
	addActivePreview();

	if (browser)
		browser->notePreviewCached(this);
	return true;
}

inline void ModelBox::releasePreview() {
	cancelPreviewLoad();
	// The texture (if any) stays in the browser's GPU LRU cache for instant reuse.
	previewTexture.reset();
	imageHandle = -1;
	imageWidth = 0;
	imageHeight = 0;
	inActivePreviews = false;
}

inline void ModelBox::draw(const DrawArgs& args) {
	const theme::Palette& p = theme::palette();
	if (imageHandle >= 0 && (!previewTexture ||
	    previewTexture->contextGeneration != window::getRenderContextGeneration())) {
		previewTexture.reset();
		imageHandle = -1;
		imageWidth = 0;
		imageHeight = 0;
	}
	bool hovered = APP && APP->event && APP->event->getHoveredWidget() == this;
	bool selected = browser && browser->selectedBox == this;

	// Soft drop shadow instead of the heavy uniform halo.
	{
		const float blur = 8.f;
		const float corner = 4.f;
		math::Rect shadowBox = box.zeroPos().grow(math::Vec(blur, blur));
		nvgBeginPath(args.vg);
		nvgRect(args.vg, RECT_ARGS(shadowBox));
		NVGcolor shadowColor = p.shadow;
		shadowColor.a *= 0.85f;
		nvgFillPaint(args.vg, nvgBoxGradient(args.vg, 0, 0, box.size.x, box.size.y, corner, blur, shadowColor, color::BLACK_TRANSPARENT));
		nvgFill(args.vg);
	}

	if (imageHandle >= 0) {
		float b = math::clamp(settings::rackBrightness + 0.2f, 0.f, 1.f);
		nvgGlobalTint(args.vg, nvgRGBAf(b, b, b, 1));
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		NVGpaint paint = nvgImagePattern(args.vg, 0.f, 0.f, box.size.x, box.size.y, 0.f, imageHandle, 1.f);
		nvgFillPaint(args.vg, paint);
		nvgFill(args.vg);
		nvgGlobalTint(args.vg, nvgRGBAf(1, 1, 1, 1));
	}
	else {
		// Loading / failed preview placeholder: a panel silhouette with the module name.
		float radius = std::min(4.f, box.size.x * 0.08f);
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 1.f, 1.f, std::max(0.f, box.size.x - 2.f), std::max(0.f, box.size.y - 2.f), radius);
		nvgFillColor(args.vg, p.panelAlt);
		nvgFill(args.vg);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, color::alpha(p.border, 0.8f));
		nvgStroke(args.vg);

		// Header strip + knob decoration.
		float stripH = math::clamp(box.size.y * 0.045f, 10.f, 22.f);
		if (box.size.y > 70.f) {
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 1.f, 1.f, std::max(0.f, box.size.x - 2.f), stripH, radius);
			nvgFillColor(args.vg, color::alpha(p.header, 0.85f));
			nvgFill(args.vg);
			float knobR = math::clamp(box.size.x * 0.11f, 4.f, 12.f);
			float cols = box.size.x > 56.f ? 2.f : 1.f;
			float areaTop = stripH + 14.f;
			float areaH = std::max(10.f, box.size.y - areaTop - 22.f);
			int rows = (int) math::clamp(std::floor(areaH / (knobR * 3.4f)), 1.f, 4.f);
			for (int r = 0; r < rows; r++) {
				for (int c = 0; c < (int) cols; c++) {
					float kx = box.size.x * (c + 0.5f) / cols;
					float ky = areaTop + knobR + r * (knobR * 3.2f);
					if (ky + knobR > box.size.y - 18.f)
						continue;
					nvgBeginPath(args.vg);
					nvgCircle(args.vg, kx, ky, knobR);
					nvgFillColor(args.vg, color::alpha(p.muted, 0.10f));
					nvgFill(args.vg);
					nvgStrokeWidth(args.vg, 1.f);
					nvgStrokeColor(args.vg, color::alpha(p.muted, 0.16f));
					nvgStroke(args.vg);
				}
			}
		}

		if (model && box.size.x >= 26.f) {
			if (placeholderWidth != box.size.x) {
				placeholderWidth = box.size.x;
				float maxTextW = std::max(0.f, box.size.x - 10.f);
				placeholderNameSize = math::clamp(box.size.x * 0.105f, 8.f, 11.5f);
				placeholderName = browserEllipsize(args.vg, model->name, placeholderNameSize, B_FONT_MEDIUM, maxTextW);
				if (box.size.x >= 42.f && model->plugin) {
					placeholderBrandSize = math::clamp(box.size.x * 0.082f, 7.f, 9.5f);
					placeholderBrand = browserEllipsize(args.vg, model->plugin->brand, placeholderBrandSize, B_FONT_REGULAR, maxTextW);
				}
				else {
					placeholderBrand.clear();
				}
			}
			browserText(args.vg, placeholderName, box.size.x * 0.5f, box.size.y * 0.5f, placeholderNameSize, B_FONT_MEDIUM, color::alpha(p.text, 0.72f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			if (!placeholderBrand.empty()) {
				browserText(args.vg, placeholderBrand, box.size.x * 0.5f, box.size.y * 0.5f + placeholderNameSize + 4.f, placeholderBrandSize, B_FONT_REGULAR, color::alpha(p.muted, 0.65f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			}
		}
	}

	// Hover / keyboard focus ring.
	if (hovered || selected) {
		math::Rect ring = box.zeroPos().grow(math::Vec(2.f, 2.f));
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, ring.pos.x, ring.pos.y, ring.size.x, ring.size.y, 5.f);
		nvgStrokeWidth(args.vg, selected ? 2.f : 1.5f);
		nvgStrokeColor(args.vg, color::alpha(p.accent, selected ? 0.95f : 0.55f));
		nvgStroke(args.vg);
	}

	// Adaptive favorite badge overlaid on the preview. Favorites are always
	// visible; hovering any preview reveals an outline star as a direct toggle.
	float badgeCx, badgeCy, badgeR;
	if ((favorite || hovered || selected) && favoriteBadgeGeometry(&badgeCx, &badgeCy, &badgeR)) {
		math::Vec mouse = (APP && APP->scene) ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);
		bool badgeHover = favoriteBadgeRect().contains(mouse);
		NVGcolor favoriteColor = componentlibrary::SCHEME_YELLOW;
		nvgBeginPath(args.vg);
		nvgCircle(args.vg, badgeCx, badgeCy, badgeR);
		nvgFillColor(args.vg, color::alpha(p.panel, badgeHover ? 0.98f : 0.90f));
		nvgFill(args.vg);
		nvgStrokeWidth(args.vg, badgeHover ? 1.5f : 1.2f);
		NVGcolor strokeColor = favorite
			? color::alpha(favoriteColor, badgeHover ? 1.f : 0.8f)
			: (badgeHover ? color::alpha(p.accent, 0.95f) : color::alpha(p.borderStrong, 0.9f));
		nvgStrokeColor(args.vg, strokeColor);
		nvgStroke(args.vg);
		float starSize = badgeR * (badgeHover ? 1.45f : 1.35f);
		NVGcolor starColor = favorite
			? favoriteColor
			: (badgeHover ? p.text : color::alpha(p.muted, 0.95f));
		ui::drawIcon(args.vg, favorite ? "star-filled" : "star",
			math::Vec(badgeCx - starSize * 0.5f, badgeCy - starSize * 0.5f), starSize, starColor);
	}

	// Discreet badge when the module has custom search keywords.
	if (hasKeywords && box.size.x >= 30.f) {
		float r = 7.f;
		float cx = r + 3.f;
		float cy = box.size.y - r - 3.f;
		nvgBeginPath(args.vg);
		nvgCircle(args.vg, cx, cy, r);
		nvgFillColor(args.vg, color::alpha(p.panel, 0.88f));
		nvgFill(args.vg);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, color::alpha(p.borderStrong, 0.9f));
		nvgStroke(args.vg);
		ui::drawIcon(args.vg, "tags", math::Vec(cx - 4.5f, cy - 4.5f), 9.f, color::alpha(p.muted, 0.95f));
	}
}

inline void CountLabel::draw(const DrawArgs& args) {
	if (!browser || browser->countText.empty())
		return;
	const theme::Palette& p = theme::palette();
	std::string label = browserEllipsize(args.vg, browser->countText, 11.5f, B_FONT_REGULAR, box.size.x);
	browserText(args.vg, label, 0.f, box.size.y * 0.5f, 11.5f, B_FONT_REGULAR, p.muted, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
}


inline void FavoriteButton::draw(const DrawArgs& args) {
	bool active = browser && (browser->favorite || browser->favoriteQuery);
	bool hover = APP->event->getHoveredWidget() == this;
	bool pressed = APP->event->getDraggedWidget() == this;
	drawBrowserControl(args.vg, math::Rect(math::Vec(), box.size), "", active ? "star-filled" : "star",
		hover, pressed, active, false, false, componentlibrary::SCHEME_YELLOW);
}


inline void FavoriteButton::onAction(const ActionEvent& e) {
	if (!browser)
		return;
	browser->flushPendingSearch();
	if (browser->favorite || browser->favoriteQuery) {
		browser->favorite = false;
		if (browser->favoriteQuery)
			browser->clearFavoriteQuery();
		else
			browser->refresh();
		return;
	}
	browser->favorite = true;
	browser->refresh();
}


inline void FavoriteButton::onEnter(const EnterEvent& e) {
	showBrowserTooltip(&tooltip, string::translate("Browser.favoritesFilterHint"));
}


inline void FavoriteButton::onLeave(const LeaveEvent& e) {
	hideBrowserTooltip(&tooltip);
}


inline void FavoriteButton::onHide(const HideEvent& e) {
	hideBrowserTooltip(&tooltip);
	OpaqueWidget::onHide(e);
}


inline void PinButton::draw(const DrawArgs& args) {
	const theme::Palette& p = theme::palette();
	bool active = settings::browserPinned;
	bool hover = APP->event->getHoveredWidget() == this;
	bool pressed = APP->event->getDraggedWidget() == this;
	drawBrowserControl(args.vg, math::Rect(math::Vec(), box.size), "", "pin", hover, pressed, active, false, false, p.accent);
}


inline void PinButton::onAction(const ActionEvent& e) {
	settings::browserPinned = !settings::browserPinned;
	settings::save();
	if (browser)
		browser->searchFocusRequested = true;
}


inline void PinButton::onEnter(const EnterEvent& e) {
	showBrowserTooltip(&tooltip, string::translate(settings::browserPinned ? "Browser.unpin" : "Browser.pin"));
}


inline void PinButton::onLeave(const LeaveEvent& e) {
	hideBrowserTooltip(&tooltip);
}


inline void PinButton::onHide(const HideEvent& e) {
	hideBrowserTooltip(&tooltip);
	OpaqueWidget::onHide(e);
}


inline void CloseButton::draw(const DrawArgs& args) {
	const theme::Palette& p = theme::palette();
	bool hover = APP->event->getHoveredWidget() == this;
	bool pressed = APP->event->getDraggedWidget() == this;
	drawBrowserControl(args.vg, math::Rect(math::Vec(), box.size), "", "x", hover, pressed, false, false, false, p.danger);
}


inline void CloseButton::onAction(const ActionEvent& e) {
	if (APP && APP->scene && APP->scene->browser)
		APP->scene->browser->hide();
}


inline void CloseButton::onEnter(const EnterEvent& e) {
	showBrowserTooltip(&tooltip, string::translate("Browser.close"));
}


inline void CloseButton::onLeave(const LeaveEvent& e) {
	hideBrowserTooltip(&tooltip);
}


inline void CloseButton::onHide(const HideEvent& e) {
	hideBrowserTooltip(&tooltip);
	OpaqueWidget::onHide(e);
}


inline void ClearButton::onAction(const ActionEvent& e) {
	if (browser)
		browser->clear();
}


inline void BrowserSearchField::draw(const DrawArgs& args) {
	bool selected = APP && APP->event && APP->event->getSelectedWidget() == this;
	bool hover = APP && APP->event && APP->event->getHoveredWidget() == this;
	drawChromeTextField(args.vg, math::Rect(math::Vec(), box.size), *this, "search", iconPadding(), rightPadding(), selected, hover, !text.empty(), clearHover);
}


inline int BrowserSearchField::getTextPosition(math::Vec mousePos) {
	return chromeTextFieldPos(*this, mousePos, box, iconPadding(), rightPadding());
}


inline void BrowserSearchField::onHover(const HoverEvent& e) {
	clearHover = !text.empty() && e.pos.x >= box.size.x - rightPadding();
	ui::TextField::onHover(e);
}


inline void BrowserSearchField::onLeave(const LeaveEvent& e) {
	clearHover = false;
	ui::TextField::onLeave(e);
}


inline void BrowserSearchField::onButton(const ButtonEvent& e) {
	if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && !text.empty() && e.pos.x >= box.size.x - rightPadding()) {
		if (browser)
			browser->clearSearch();
		e.consume(this);
		return;
	}
	ui::TextField::onButton(e);
}


/** True if a newer modal/context MenuOverlay is stacked above the browser overlay. */
static bool hasMenuOverlayAbove(widget::Widget* widget) {
	if (!APP || !APP->scene)
		return false;
	widget::Widget* overlay = widget;
	while (overlay && overlay->parent != APP->scene)
		overlay = overlay->parent;
	if (!overlay)
		return false;
	bool after = false;
	for (widget::Widget* child : APP->scene->children) {
		if (child == overlay) {
			after = true;
			continue;
		}
		if (after && child->isVisible() && dynamic_cast<ui::MenuOverlay*>(child))
			return true;
	}
	return false;
}


static bool isWidgetDescendant(widget::Widget* widget, widget::Widget* ancestor) {
	for (widget::Widget* w = widget; w; w = w->parent) {
		if (w == ancestor)
			return true;
	}
	return false;
}


inline void BrowserSearchField::step() {
	// The modal overlay keeps the search focused; a pinned sidebar only
	// focuses it when opened or pinned so the rack keeps keyboard input.
	if (browser && APP && APP->event) {
		bool pinned = settings::browserPinned;
		widget::Widget* selected = APP->event->getSelectedWidget();
		if (browser->searchFocusRequested) {
			browser->searchFocusRequested = false;
			if (selected != this)
				APP->event->setSelectedWidget(this);
		}
		else if (!pinned) {
			// Do not steal focus from another overlay's text field (brand menu).
			widget::Widget* overlay = browser->parent;
			bool focusInBrowser = !selected || (overlay && isWidgetDescendant(selected, overlay));
			if (focusInBrowser && selected != this)
				APP->event->setSelectedWidget(this);
		}
	}
	TextField::step();
}


inline void BrowserSearchField::onSelectKey(const SelectKeyEvent& e) {
	if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
		if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			// Let a stacked context/brand menu close first.
			if (hasMenuOverlayAbove(this))
				return;
			if (browser)
				browser->handleEscape();
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_DOWN)) {
			if (browser)
				browser->moveKeyboardSelection(1);
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_UP)) {
			if (browser)
				browser->moveKeyboardSelection(-1);
			e.consume(this);
			return;
		}
		// Backspace when the field is empty to clear filters.
		if (e.isKeyCommand(GLFW_KEY_BACKSPACE) || e.isKeyCommand(GLFW_KEY_BACKSPACE, RACK_MOD_CTRL)) {
			if (text == "") {
				if (browser)
					browser->clear();
				e.consume(this);
				return;
			}
		}
	}
	if (!e.getTarget())
		ui::TextField::onSelectKey(e);
}


inline void BrowserSearchField::onChange(const ChangeEvent& e) {
	if (browser)
		browser->scheduleSearch(string::trim(text));
}


inline void BrowserSearchField::onAction(const ActionEvent& e) {
	if (browser)
		browser->activateKeyboardSelection();
}


inline void BrandButton::onAction(const ActionEvent& e) {
	std::set<std::string, string::CaseInsensitiveCompare> brands;
	{
		plugin::PluginLock pluginLock;
		for (plugin::Plugin* plugin : plugin::plugins)
			brands.insert(plugin->brand);
	}

	NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
	float maxLabelWidth = browserMeasure(vg, string::translate("Browser.allBrands"), 11.5f, B_FONT_MEDIUM);
	std::vector<BrandMenuEntry> entries;
	entries.reserve(brands.size());
	for (const std::string& brand : brands) {
		BrandMenuEntry entry;
		entry.name = brand;
		auto countIt = browser->visibleBrandCounts.find(brand);
		entry.count = countIt != browser->visibleBrandCounts.end() ? countIt->second : 0;
		entry.enabled = browser->visibleBrands.find(brand) != browser->visibleBrands.end();
		maxLabelWidth = std::max(maxLabelWidth, browserMeasure(vg, string::f("%s (%d)", brand.c_str(), entry.count), 11.5f, B_FONT_MEDIUM));
		entries.push_back(entry);
	}
	float menuWidth = math::clamp(maxLabelWidth + 54.f, 220.f, 420.f);
	float sceneH = (APP && APP->scene) ? APP->scene->box.size.y : 700.f;
	float maxMenuHeight = math::clamp(sceneH - 140.f, 180.f, 480.f);
	float desiredList = ((float) entries.size() + 1.f) * BND_WIDGET_HEIGHT + 8.f;
	float listHeight = std::min(desiredList, std::max(80.f, maxMenuHeight - 44.f));
	Browser* b = browser;
	createBrandMenu(entries, browser->brand, getAbsoluteOffset(math::Vec(0, box.size.y + 4.f)), menuWidth, listHeight,
		[b](const std::string& brand) {
			if (brand.empty() || b->brand == brand)
				b->brand = "";
			else
				b->brand = brand;
			b->refresh();
		});
}


inline void BrandButton::step() {
	if (browser->brand.empty()) {
		text = string::translate("Browser.brand");
	}
	else if (compact) {
		text = browser->brand;
	}
	else {
		text = string::translate("Browser.brand") + ": " + browser->brand;
	}
	HeaderChoiceButton::step();
}

inline void TagItem::onAction(const ActionEvent& e) {
	auto it = browser->tagIds.find(tagId);
	bool isSelected = (it != browser->tagIds.end());

	if (tagId >= 0) {
		// Specific tag
		if (!e.isConsumed()) {
			// Multi select
			if (isSelected)
				browser->tagIds.erase(tagId);
			else
				browser->tagIds.insert(tagId);
			e.unconsume();
		}
		else {
			// Single select
			if (isSelected)
				browser->tagIds = {};
			else {
				browser->tagIds = {tagId};
			}
		}
	}
	else {
		// All tags
		browser->tagIds = {};
	}

	browser->refresh();
}

inline void TagItem::step() {
	// TODO Disable tags with no modules
	if (tagId >= 0) {
		auto it = browser->tagIds.find(tagId);
		bool isSelected = (it != browser->tagIds.end());
		rightText = CHECKMARK(isSelected);
	}
	else {
		rightText = CHECKMARK(browser->tagIds.empty());
	}
	MenuItem::step();
}

inline void TagButton::onAction(const ActionEvent& e) {
	ui::Menu* menu = createMenu();
	menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y));
	menu->box.size.x = box.size.x;

	TagItem* noneItem = new TagItem;
	noneItem->text = string::translate("Browser.allTags");
	noneItem->tagId = -1;
	noneItem->browser = browser;
	menu->addChild(noneItem);

	menu->addChild(createMenuLabel(widget::getKeyCommandName(0, RACK_MOD_CTRL) + string::translate("key.click") + string::translate("Browser.tagsSelectMultiple")));
	menu->addChild(new ui::MenuSeparator);

	// Sort tag IDs by translation string
	std::vector<int> tagIds(tag::tagAliases.size());
	std::iota(tagIds.begin(), tagIds.end(), 0);
	std::sort(tagIds.begin(), tagIds.end(), [](int a, int b) {
		return string::translate("tag." + tag::getTag(a)) < string::translate("tag." + tag::getTag(b));
	});

	for (int tagId : tagIds) {
		TagItem* tagItem = new TagItem;
		std::string tag = string::translate("tag." + tag::getTag(tagId));
		tagItem->text = tag;
		tagItem->tagId = tagId;
		tagItem->browser = browser;
		tagItem->disabled = browser->visibleTags.find(tagId) == browser->visibleTags.end();
		menu->addChild(tagItem);
	}
}

inline void TagButton::step() {
	if (browser->tagIds.empty()) {
		text = string::translate("Browser.tags");
	}
	else {
		std::string names;
		bool firstTag = true;
		for (int tagId : browser->tagIds) {
			std::string tag = string::translate("tag." + tag::getTag(tagId));
			if (!firstTag)
				names += ", ";
			names += tag;
			firstTag = false;
		}
		text = compact ? names : (string::translate("Browser.tags") + ": " + names);
	}
	HeaderChoiceButton::step();
}

inline void SortButton::onAction(const ActionEvent& e) {
	ui::Menu* menu = createMenu();
	menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y));
	menu->box.size.x = box.size.x;

	for (int sortId = 0; sortId <= settings::BROWSER_SORT_RANDOM; sortId++) {
		menu->addChild(createCheckMenuItem(getSortNames()[sortId], "",
			[=]() {return settings::browserSort == sortId;},
			[=]() {
				settings::browserSort = (settings::BrowserSort) sortId;
				browser->refresh();
			}
		));
	}
}

inline void MoreButton::onAction(const ActionEvent& e) {
	if (!browser)
		return;
	ui::Menu* menu = createMenu();
	menu->box.pos = getAbsoluteOffset(math::Vec(0.f, 0.f));
	Browser* b = browser;

	std::string zoomLabel = string::translate("Browser.zoom") + string::f("%.0f%%", std::pow(2.f, settings::browserZoom) * 100.f);
	menu->addChild(createSubmenuItem(zoomLabel, "", [b](ui::Menu* sub) {
		for (float zoom = 1.f; zoom >= -2.f; zoom -= 0.5f) {
			sub->addChild(createCheckMenuItem(string::f("%.0f%%", std::pow(2.f, zoom) * 100.f), "",
				[=]() { return settings::browserZoom == zoom; },
				[=]() {
					if (zoom == settings::browserZoom)
						return;
					settings::browserZoom = zoom;
					b->updateZoom();
				}
			));
		}
	}));
	menu->addChild(createMenuItem(string::translate("Browser.browseLibrary"), "", []() {
		system::openBrowser("https://library.vcvrack.com/");
	}));
	menu->addChild(new ui::MenuSeparator);
	menu->addChild(createMenuItem(string::translate("Browser.resetFilters"), "", [b]() {
		b->clear();
	}, !browser->hasActiveFilters()));
}


} // namespace browser


bool getModulePreviewPixels(plugin::Model* model, int* width, int* height, std::vector<uint8_t>* pixels) {
	return browser::getModulePreviewPixels(model, width, height, pixels);
}


uint64_t requestModulePreview(plugin::Model* model) {
	return browser::previewRequest(model);
}


bool pollModulePreview(uint64_t requestId, ModulePreviewResult* result) {
	return browser::previewPoll(requestId, result);
}


void cancelModulePreview(uint64_t requestId) {
	browser::previewCancel(requestId);
}


void stepModulePreviews(int maxRenders) {
	(void) browser::previewStep(maxRenders);
}


bool browserPreviewWorkerRun() {
	return browser::previewWorkerRun();
}


void browserPreviewWarmTick() {
	browser::previewWarmServiceTick();
}


void browserPreviewShutdown() {
	browser::previewShutdownAll();
}


void browserInit() {
	// Open browsers compare plugin::getPluginsRevision() themselves and rebuild
	// only their own snapshot under PluginLock, so this no longer rebuilds or
	// invalidates any process-global model database.
	browser::pluginsChanged();
}


void browserKeywordsChanged(plugin::Model* model) {
	// Validate the model under PluginLock without dereferencing a possibly
	// stale pointer from a concurrent plugin unload.
	{
		plugin::PluginLock pluginLock;
		if (!browser::modelRegisteredLocked(model))
			return;
	}
	Context* originContext = contextGet();
	std::lock_guard<std::mutex> lock(browser::openBrowsersMutex);
	for (browser::Browser* openBrowser : browser::openBrowsers) {
		if (!openBrowser)
			continue;
		// Settings keyword storage remains process-global, but only the
		// initiating instance's browser is refreshed synchronously. Other
		// instances observe the change on their own rebuild/settings refresh.
		if (openBrowser->ownerContext_.load(std::memory_order_acquire) != originContext)
			continue;
		openBrowser->keywordRevision_.fetch_add(1, std::memory_order_acq_rel);
	}
}


void browserFavoritesChanged() {
	Context* originContext = contextGet();
	std::lock_guard<std::mutex> lock(browser::openBrowsersMutex);
	for (browser::Browser* openBrowser : browser::openBrowsers) {
		if (!openBrowser)
			continue;
		// Favorites stay persisted in process-global settings; scope the
		// synchronous UI revision bump to the instance that made the edit.
		if (openBrowser->ownerContext_.load(std::memory_order_acquire) != originContext)
			continue;
		openBrowser->favoriteRevision_.fetch_add(1, std::memory_order_acq_rel);
	}
}


float browserSidebarMaxWidth(float sceneWidth) {
	return math::clamp(sceneWidth - 220.f, 200.f, 720.f);
}


float browserSidebarWidth(float sceneWidth) {
	float maxWidth = browserSidebarMaxWidth(sceneWidth);
	float minWidth = std::min(280.f, maxWidth);
	return math::clamp(settings::browserSidebarWidth, minWidth, maxWidth);
}


widget::Widget* browserCreate() {
	browser::BrowserOverlay* overlay = new browser::BrowserOverlay;
	overlay->bgColor = nvgRGBAf(0, 0, 0, 0.33);

	browser::Browser* browser = new browser::Browser;
	overlay->addChild(browser);

	browser::BrowserSidebarResize* resizeHandle = new browser::BrowserSidebarResize;
	resizeHandle->hide();
	overlay->addChild(resizeHandle);
	overlay->resizeHandle = resizeHandle;

	return overlay;
}


} // namespace app
} // namespace rack
