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
#include <FuzzySearchDatabase.hpp>
#include <componentlibrary.hpp>

#include "BrowserInternal.hpp"


namespace rack {
namespace app {
namespace browser {


static fuzzysearch::Database<plugin::Model*> modelDb;
/** Incremented by browserInit() so open browsers rebuild their model boxes. */
static int modelDbGeneration = 0;
/** Incremented when only search fields or filters change (e.g. custom keywords, favorites). */
static int modelDbRevision = 0;

constexpr float kResizeGutter = 9.f;


static void modelDbInit() {
	plugin::PluginLock pluginLock;
	modelDb = fuzzysearch::Database<plugin::Model*>();
	modelDb.setWeights({0.9f, 0.75f, 1.0f, 0.8f, 0.9f, 1.0f});
	modelDb.setThreshold(0.5f);

	// Iterate plugins
	for (plugin::Plugin* plugin : plugin::plugins) {
		// Iterate model in plugin
		for (plugin::Model* model : plugin->models) {
			// Get search fields for model
			std::string tagStr;
			for (int tagId : model->tagIds) {
				// If non-English, add translation of tag before English tags
				if (settings::language != "en") {
					tagStr += string::translate("tag." + tag::getTag(tagId), settings::language);
					tagStr += " ";
				}
				// Add all aliases of a tag
				for (const std::string& tagAlias : tag::tagAliases[tagId]) {
					tagStr += tagAlias;
					tagStr += " ";
				}
			}
			const settings::ModuleInfo* mi = settings::getModuleInfo(model->plugin->slug, model->slug);
			std::string keywords = mi ? mi->keywords : "";
			std::vector<std::string> fields = {
				model->plugin->brand,
				model->plugin->name,
				model->name,
				model->description,
				tagStr,
				keywords,
			};
			modelDb.addEntry(model, fields);
		}
	}
}


static ModuleWidget* chooseModel(plugin::Model* model, bool keepBrowser = false, bool addAtCenter = false) {
	// Record usage
	settings::ModuleInfo& mi = settings::moduleInfos[model->plugin->slug][model->slug];
	mi.added++;
	mi.lastAdded = system::getUnixTime();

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
		const BNDtheme* theme = bndGetTheme();
		NVGcolor bg = theme->menuTheme.innerColor;
		NVGcolor fg = theme->menuItemTheme.textColor;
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

	void step() override {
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

struct ModelBox : widget::OpaqueWidget {
	Browser* browser = NULL;
	plugin::Model* model = NULL;
	std::list<Widget*>::iterator childIt;
	int modelIndex = 0;
	float searchScore = 0.f;
	uint64_t randomKey = 0;
	/** Actual module width at zoom 1, once known. Kept when the preview is evicted. */
	float realWidth = 0.f;
	/** Cached settings::getModuleInfo() pointer, updated by Browser::refresh(). */
	const settings::ModuleInfo* moduleInfo = NULL;
	bool favorite = false;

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
	bool inActivePreviews = false;
	bool previewSaved = false;
	bool cacheCounted = false;
	bool previewFailed = false;
	uint64_t previewRequestId = 0;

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
		if (model) {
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
			bool pinned = settings::browserPinned;
			ModuleWidget* mw = chooseModel(model, pinned, pinned);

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

		menu->addChild(createMenuLabel(model->name));
		menu->addChild(createMenuLabel(model->plugin->brand));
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


/** Preview cache progress chip shown in the header. */
struct CacheStatusWidget : widget::OpaqueWidget {
	Browser* browser = NULL;
	bool compact = false;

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

	std::string label();
	float preferredWidth(NVGcontext* vg);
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


struct ZoomButton : HeaderChoiceButton {
	Browser* browser = NULL;
	bool compact = false;

	void onAction(const ActionEvent& e) override;

	void step() override {
		float zoom = std::pow(2.f, settings::browserZoom);
		if (compact) {
			text = string::f("%.0f%%", zoom * 100.f);
		}
		else {
			text = string::translate("Browser.zoom");
			text += string::f("%.0f%%", zoom * 100.f);
		}
		HeaderChoiceButton::step();
	}
};


struct UrlButton : AutoButton {
	std::string url;
	void onAction(const ActionEvent& e) override {
		system::openBrowser(url);
	}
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
		ui::SequentialLayout::step();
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
	BrowserSearchField* searchField;
	int modelDbGeneration_ = -1;
	BrandButton* brandButton;
	TagButton* tagButton;
	SortButton* sortButton;
	ZoomButton* zoomButton;
	UrlButton* libraryButton;
	FavoriteButton* favoriteButton;
	PinButton* pinButton;
	CloseButton* closeButton;
	ClearButton* clearButton;
	CountLabel* countLabel;
	CacheStatusWidget* cacheWidget;
	float headerHeight = 0.f;
	bool headerCompact = true;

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
	bool searchDebounceActive = false;
	double searchDebounceDeadline = 0.0;
	std::string brand;
	std::set<int> tagIds = {};
	bool favorite = false;
	bool favoriteQuery = false;
	bool lastPreferDarkPanels = false;
	int modelDbRevision_ = -1;
	bool searchFocusRequested = false;
	bool wasVisible = false;
	bool wasPinned = false;

	std::string countText;
	int resultCount = 0;
	int favoriteCount = 0;
	ModelBox* selectedBox = NULL;
	float modelFitWidth = 0.f;
	int visiblePreviewTotal = 0;
	int visiblePreviewReady = 0;

	// Preview cache: only keep textures near the viewport to bound GPU memory.
	std::vector<ModelBox*> activePreviews;
	std::vector<ModelBox*> visibleOrder;
	std::set<std::string> visibleBrands;
	std::unordered_map<std::string, int> visibleBrandCounts;
	std::set<int> visibleTags;
	float lastModelContainerWidth = 0.f;

	// Cached fuzzy search results for the current query.
	std::string cachedSearchQuery;
	bool searchCacheValid = false;
	std::unordered_map<plugin::Model*, float> cachedSearchScores;

	Browser() {
		const float margin = 10;

		// Header (laid out manually in layoutHeader() for responsive rows).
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

		sortButton = new SortButton;
		ui::setIcon(sortButton, "arrow-up-down");
		sortButton->browser = this;
		headerLayout->addChild(sortButton);

		clearButton = new ClearButton;
		ui::setIcon(clearButton, "rotate-ccw");
		clearButton->browser = this;
		headerLayout->addChild(clearButton);

		countLabel = new CountLabel;
		countLabel->browser = this;
		headerLayout->addChild(countLabel);

		zoomButton = new ZoomButton;
		ui::setIcon(zoomButton, "zoom-in");
		zoomButton->browser = this;
		headerLayout->addChild(zoomButton);

		libraryButton = new UrlButton;
		ui::setIcon(libraryButton, "external-link");
		libraryButton->url = "https://library.vcvrack.com/";
		headerLayout->addChild(libraryButton);

		cacheWidget = new CacheStatusWidget;
		cacheWidget->browser = this;
		headerLayout->addChild(cacheWidget);

		// Model container
		modelScroll = new ui::ScrollWidget;
		modelScroll->verticalScrollbar->box.size.x = 18.f;
		addChild(modelScroll);

		modelMargin = new widget::Widget;
		modelScroll->container->addChild(modelMargin);

		modelContainer = new ModelContainer;
		modelContainer->visibleOrder = &visibleOrder;
		// Small top padding; horizontal margins are handled by SequentialLayout.
		modelContainer->margin = math::Vec(margin, 4);
		modelContainer->spacing = math::Vec(12, 12);
		modelMargin->addChild(modelContainer);

		resetModelBoxes();
		clear();
		modelDbGeneration_ = modelDbGeneration;
		modelDbRevision_ = modelDbRevision;
	}

	~Browser() {
		if (cacheScanId != 0) {
			previewCancelCacheScan(cacheScanId);
			cacheScanId = 0;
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
			paths.push_back(previewCachePathForModel(mb->model));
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
		float dpr = previewPixelRatio();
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
		float dpr = previewPixelRatio();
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

	void resetModelBoxes() {
		if (cacheScanId != 0) {
			previewCancelCacheScan(cacheScanId);
			cacheScanId = 0;
		}
		cacheWarmBoxes.clear();
		cacheWarmTotal = 0;
		cacheWarmReady = 0;
		modelContainer->clearChildren();
		activePreviews.clear();
		visibleOrder.clear();
		searchCacheValid = false;
		cachedSearchScores.clear();
		modelContainer->markDirty();
		plugin::PluginLock pluginLock;
		for (plugin::Plugin* plugin : plugin::plugins) {
			int modelIndex = 0;
			for (plugin::Model* model : plugin->models) {
				ModelBox* modelBox = new ModelBox;
				modelBox->browser = this;
				modelBox->setModel(model);
				modelBox->updateZoom();
				modelBox->modelIndex = modelIndex;
				modelContainer->addChild(modelBox);
				modelBox->childIt = std::prev(modelContainer->children.end());
				modelIndex++;
			}
		}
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
	and requests cache loads. Cache misses are rendered by PreviewService::step()
	at most once per frame, so the UI never stalls on a burst of renders.
	*/
	void prepareVisiblePreviews() {
		if (visibleOrder.empty() || modelScroll->box.size.y <= 0.f) {
			for (ModelBox* mb : activePreviews) {
				if (mb->inActivePreviews)
					mb->releasePreview();
			}
			activePreviews.clear();
			visiblePreviewTotal = 0;
			visiblePreviewReady = 0;
			return;
		}
		float margin = 10.f;
		float viewTop = modelScroll->offset.y;
		float viewBottom = viewTop + modelScroll->box.size.y;
		float keepTop = viewTop - modelScroll->box.size.y * 0.5f;
		float keepBottom = viewBottom + modelScroll->box.size.y * 0.5f;

		for (int iter = 0; iter < 8; iter++) {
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
			int previewTotal = 0;
			int previewReady = 0;
			for (size_t i = lo; i < boxes.size(); i++) {
				ModelBox* mb = boxes[i];
				if (mb->box.pos.y > viewBottom)
					break;
				if (!mb->isVisible())
					continue;
				if (mb->box.getBottom() < viewTop)
					continue;
				math::Vec oldSize = mb->box.size;
				mb->preparePreview(true);
				if (mb->box.size.x != oldSize.x || mb->box.size.y != oldSize.y)
					layoutChanged = true;
				previewTotal++;
				if (mb->imageHandle >= 0 || mb->previewFailed)
					previewReady++;
			}
			visiblePreviewTotal = previewTotal;
			visiblePreviewReady = previewReady;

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

	bool shouldShowCacheChip() const {
		if (visiblePreviewTotal <= 0 || visiblePreviewReady >= visiblePreviewTotal)
			return false;
		bool pinned = settings::browserPinned;
		float contentW = std::max(0.f, box.size.x - (pinned ? kResizeGutter : 0.f));
		bool tight = contentW < 340.f;
		float margin = tight ? 8.f : 10.f;
		float innerW = std::max(0.f, contentW - margin * 2.f);
		return innerW >= 200.f;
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

		// Row 1: search + favorites + pin + close
		const float row1H = 30.f;
		float iconBtnW = tight ? 28.f : 30.f;
		favoriteButton->box.size.y = row1H;
		pinButton->box.size.y = row1H;
		closeButton->box.size.y = row1H;
		pinButton->box.size.x = iconBtnW;
		closeButton->box.size.x = iconBtnW;

		float favW = favoriteButton->preferredWidth(vg);
		favW = math::clamp(favW, 64.f, headerCompact ? 126.f : 160.f);
		if (tight)
			favW = math::clamp(innerW * 0.34f, 56.f, 96.f);
		else if (innerW < 360.f)
			favW = math::clamp(innerW * 0.40f, 58.f, 110.f);
		float maxFavW = std::max(48.f, innerW - 60.f - iconBtnW * 2.f - gapX * 3.f);
		favW = std::min(favW, maxFavW);
		float searchW = std::max(60.f, innerW - favW - iconBtnW * 2.f - gapX * 3.f);
		float x = x0;
		searchField->box.pos = math::Vec(x, y);
		searchField->box.size = math::Vec(searchW, row1H);
		x += searchW + gapX;
		favoriteButton->box.pos = math::Vec(x, y);
		favoriteButton->box.size = math::Vec(favW, row1H);
		x += favW + gapX;
		pinButton->box.pos = math::Vec(x, y);
		x += iconBtnW + gapX;
		closeButton->box.pos = math::Vec(x, y);
		y += row1H + gapY;

		// Row 2: brand + tags + sort
		const float row2H = 28.f;
		float choiceW = std::floor((innerW - gapX * 2.f) / 3.f);
		if (!headerCompact)
			choiceW = std::min(choiceW, 300.f);
		brandButton->box = math::Rect(x0, y, choiceW, row2H);
		tagButton->box = math::Rect(x0 + choiceW + gapX, y, choiceW, row2H);
		sortButton->box = math::Rect(x0 + (choiceW + gapX) * 2.f, y, choiceW, row2H);
		y += row2H + gapY;

		// Row 3: count + secondary actions + cache status
		const float row3H = 28.f;
		clearButton->text = headerCompact ? "" : string::translate("Browser.resetFilters");
		clearButton->tooltipText = string::translate("Browser.resetFilters");
		libraryButton->text = headerCompact ? "" : string::translate("Browser.browseLibrary");
		libraryButton->tooltipText = string::translate("Browser.browseLibrary");
		zoomButton->compact = headerCompact;
		brandButton->compact = headerCompact;
		tagButton->compact = headerCompact;
		sortButton->compact = headerCompact;

		bool showCache = shouldShowCacheChip();
		cacheWidget->compact = headerCompact;

		float wClear = headerCompact ? iconBtnW : (browserMeasure(vg, clearButton->text, 11.5f, B_FONT_MEDIUM) + 20.f + 14.f + 6.f);
		float wLibrary = headerCompact ? iconBtnW : (browserMeasure(vg, libraryButton->text, 11.5f, B_FONT_MEDIUM) + 20.f + 14.f + 6.f);
		float wZoom;
		if (headerCompact) {
			wZoom = tight ? 78.f : 88.f;
		}
		else {
			std::string zoomLabel = string::translate("Browser.zoom") + string::f("%.0f%%", std::pow(2.f, settings::browserZoom) * 100.f);
			wZoom = std::max(96.f, browserMeasure(vg, zoomLabel, 11.5f, B_FONT_MEDIUM) + 64.f);
		}
		float wCache = headerCompact ? (tight ? 50.f : 56.f) : 136.f;
		if (showCache && innerW < 200.f)
			showCache = false;
		if (cacheWidget->isVisible() != showCache)
			cacheWidget->setVisible(showCache);

		float rx = x0 + innerW;
		auto placeRight = [&](widget::Widget* w, float width) {
			rx -= width;
			w->box.pos = math::Vec(std::max(x0, rx), y);
			w->box.size = math::Vec(width, row3H);
			rx -= gapX;
		};
		if (showCache)
			placeRight(cacheWidget, wCache);
		placeRight(libraryButton, wLibrary);
		placeRight(zoomButton, wZoom);
		placeRight(clearButton, wClear);
		float countW = std::max(0.f, rx + gapX - x0);
		countLabel->box.pos = math::Vec(x0, y);
		countLabel->box.size = math::Vec(countW, row3H);
		y += row3H + margin;

		headerHeight = y;
		headerLayout->box.pos = math::Vec(0, 0);
		headerLayout->box.size = math::Vec(contentW, headerHeight);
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
		visiblePreviewTotal = 0;
		visiblePreviewReady = 0;
	}

	void clearTooltips() {
		hideBrowserTooltip(&favoriteButton->tooltip);
		hideBrowserTooltip(&pinButton->tooltip);
		hideBrowserTooltip(&closeButton->tooltip);
		hideBrowserTooltip(&clearButton->tooltip);
		hideBrowserTooltip(&libraryButton->tooltip);
		if (modelContainer) {
			for (Widget* w : modelContainer->children) {
				ModelBox* mb = reinterpret_cast<ModelBox*>(w);
				if (mb)
					mb->setTooltip(NULL);
			}
		}
	}

	void clearSearch() {
		searchField->setText("");
		search.clear();
		pendingSearch.clear();
		searchDebounceActive = false;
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
		chooseModel(mb->model, pinned, pinned);
	}

	void step() override {
		bool pinned = settings::browserPinned;
		bool visibleNow = isVisible() && parent && parent->isVisible();
		if (visibleNow && (!wasVisible || (pinned && !wasPinned)))
			searchFocusRequested = true;
		wasVisible = visibleNow;
		wasPinned = pinned;

		// Plugins may finish loading in the background after this browser was
		// created (e.g. Rack VST3). Rebuild the model boxes when the global
		// model database changes.
		if (modelDbGeneration_ != modelDbGeneration) {
			modelDbGeneration_ = modelDbGeneration;
			modelDbRevision_ = modelDbRevision;
			resetModelBoxes();
			refresh();
		}
		else if (modelDbRevision_ != modelDbRevision) {
			modelDbRevision_ = modelDbRevision;
			searchCacheValid = false;
			cachedSearchQuery.clear();
			refresh(true);
		}
		if (searchDebounceActive && system::getTime() >= searchDebounceDeadline)
			flushPendingSearch();

		if (parent)
			box = pinned ? parent->box.zeroPos() : parent->box.zeroPos().grow(math::Vec(-40, -40));

		updateCacheWarmup();
		layoutHeader();

		const float margin = 10.f;
		float contentW = std::max(0.f, box.size.x - (pinned ? kResizeGutter : 0.f));
		modelScroll->box.pos = math::Vec(0.f, headerHeight);
		modelScroll->box.size = math::Vec(contentW, std::max(0.f, box.size.y - headerHeight));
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

		// Check if preferDarkPanels has changed
		if (settings::preferDarkPanels != lastPreferDarkPanels) {
			lastPreferDarkPanels = settings::preferDarkPanels;
			// Request module framebuffers to re-render
			Widget::DirtyEvent eDirty;
			modelContainer->onDirty(eDirty);
		}

		// Poll worker cache loads and render at most one cache miss this frame.
		previewStep(1);
		prepareVisiblePreviews();
		bool desiredCacheChip = shouldShowCacheChip();
		if (cacheWidget && cacheWidget->isVisible() != desiredCacheChip)
			layoutHeader();
		OpaqueWidget::step();
	}

	void onContextDestroy(const widget::Widget::ContextDestroyEvent& e) override {
		cancelPreviewRequests();
		releaseAllPreviews();
		resetBrowserFonts();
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
		Widget::draw(args);
		if (resultCount == 0)
			drawEmptyState(args, contentW);
	}

	bool isModelVisible(plugin::Model* model, const std::string& brand, std::set<int> tagIds, bool favorite) {
		// Filter hidden
		if (model->hidden)
			return false;

		// Filter moduleInfo setting if enabled is false
		settings::ModuleInfo* mi = settings::getModuleInfo(model->plugin->slug, model->slug);
		if (mi && !mi->enabled)
			return false;

		// Filter if not whitelisted by library
		if (!settings::isModuleWhitelisted(model->plugin->slug, model->slug))
			return false;

		// Filter favorites
		if (favorite) {
			if (!mi || !mi->favorite)
				return false;
		}

		// Filter brand
		if (!brand.empty()) {
			if (model->plugin->brand != brand)
				return false;
		}

		// Filter tag
		for (int tagId : tagIds) {
			auto it = std::find(model->tagIds.begin(), model->tagIds.end(), tagId);
			if (it == model->tagIds.end())
				return false;
		}

		return true;
	};

	void scheduleSearch(const std::string& value) {
		pendingSearch = value;
		searchDebounceActive = true;
		searchDebounceDeadline = system::getTime() + 0.12;
	}

	void flushPendingSearch() {
		if (!searchDebounceActive)
			return;
		searchDebounceActive = false;
		if (pendingSearch != search) {
			search = pendingSearch;
			refresh();
		}
	}

	void clearFavoriteQuery() {
		std::string query;
		if (parseFavoriteQuery(searchField->text, &query)) {
			searchField->setText(query);
			search = query;
			pendingSearch = query;
			searchDebounceActive = false;
		}
		else {
			flushPendingSearch();
		}
		favoriteQuery = false;
		refresh();
	}

	void refresh(bool preserveView = false) {
		// Apply any pending debounced query so filter actions use current text.
		if (searchDebounceActive) {
			search = pendingSearch;
			searchDebounceActive = false;
		}
		math::Vec oldOffset = modelScroll->offset;
		ModelBox* oldSelected = selectedBox;
		// Reset scroll position unless this is a non-filter revision refresh
		// (e.g. Ctrl-click favorite or keyword edit).
		if (!preserveView)
			modelScroll->offset = math::Vec();

		std::string query;
		bool queryFavorites = parseFavoriteQuery(search, &query);
		favoriteQuery = queryFavorites;
		bool favoriteFilter = favorite || queryFavorites;
		bool hasSearch = !query.empty();
		if (hasSearch) {
			if (!searchCacheValid || cachedSearchQuery != query) {
				cachedSearchScores.clear();
				auto results = modelDb.search(query);
				cachedSearchScores.reserve(results.size() * 2 + 16);
				for (auto& result : results)
					cachedSearchScores[result.key] = result.score;
				cachedSearchQuery = query;
				searchCacheValid = true;
			}
		}

		visibleBrands.clear();
		visibleBrandCounts.clear();
		visibleTags.clear();
		visibleOrder.clear();
		visibleOrder.reserve(modelContainer->children.size());
		int count = 0;
		favoriteCount = 0;

		for (Widget* w : modelContainer->children) {
			ModelBox* m = reinterpret_cast<ModelBox*>(w);
			plugin::Model* model = m->model;
			const settings::ModuleInfo* mi = settings::getModuleInfo(model->plugin->slug, model->slug);
			m->moduleInfo = mi;
			m->favorite = mi && mi->favorite;
			m->sortAdded = mi ? mi->added : 0;
			m->sortLastUsed = (mi && std::isfinite(mi->lastAdded)) ? mi->lastAdded : -INFINITY;
			bool baseVisible = !model->hidden && (!mi || mi->enabled) &&
			                   settings::isModuleWhitelisted(model->plugin->slug, model->slug);
			if (baseVisible && mi && mi->favorite)
				favoriteCount++;
			float score = 0.f;
			bool searchMatch = true;
			if (hasSearch) {
				auto it = cachedSearchScores.find(model);
				if (it == cachedSearchScores.end())
					searchMatch = false;
				else
					score = it->second;
				if (mi && !mi->keywords.empty() && keywordsMatchQuery(mi->keywords, query)) {
					if (!searchMatch) {
						searchMatch = true;
						score = 1.5f;
					}
					if (keywordsContainExact(mi->keywords, query))
						score += 2.f; // exact custom-keyword matches rank first
				}
			}
			bool favoriteOk = !favoriteFilter || (mi && mi->favorite);
			bool tagMatch = true;
			for (int tagId : tagIds) {
				if (std::find(model->tagIds.begin(), model->tagIds.end(), tagId) == model->tagIds.end()) {
					tagMatch = false;
					break;
				}
			}
			bool brandMatch = brand.empty() || model->plugin->brand == brand;
			bool visible = baseVisible && searchMatch && favoriteOk && tagMatch && brandMatch;
			m->searchScore = score;
			m->setVisible(visible);

			if (baseVisible && searchMatch && favoriteOk) {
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
		}

		// Sort only the visible boxes. Hidden boxes are kept at the end of the
		// container and skipped by SequentialLayout.
		if (hasSearch) {
			std::stable_sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
				return a->searchScore > b->searchScore;
			});
		}
		else {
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

		// Reorder modelContainer's children by splicing existing list nodes:
		// visible sorted boxes first, then hidden boxes. No allocations and
		// no sorting of thousands of hidden boxes.
		std::list<Widget*> ordered;
		for (ModelBox* m : visibleOrder)
			ordered.splice(ordered.end(), modelContainer->children, m->childIt);
		ordered.splice(ordered.end(), modelContainer->children);
		modelContainer->children.swap(ordered);

		modelContainer->markDirty();

		if (preserveView) {
			modelScroll->offset = oldOffset;
			selectedBox = NULL;
			if (oldSelected) {
				for (ModelBox* m : visibleOrder) {
					if (m == oldSelected) {
						selectedBox = oldSelected;
						break;
					}
				}
			}
		}
		else {
			selectedBox = NULL;
		}
		resultCount = count;
		countText = (count == 1) ? string::translate("Browser.modulesOne") : string::f(string::translate("Browser.modulesMany"), count);
	}

	void clear() {
		search = "";
		pendingSearch.clear();
		searchDebounceActive = false;
		searchField->setText("");
		search = "";
		pendingSearch.clear();
		searchDebounceActive = false;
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
					chooseModel(mb->model, pinned, pinned);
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


inline void ModelBox::updateZoom() {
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
		}
	}
	MenuOverlay::onHide(e);
}


inline ModelBox::~ModelBox() {
	cancelPreviewLoad();
	if (imageHandle >= 0) {
		if (APP && APP->window && APP->window->vg)
			nvgDeleteImage(APP->window->vg, imageHandle);
		imageHandle = -1;
	}
}

inline std::string ModelBox::previewCachePath() const {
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
		previewCancel(previewRequestId);
		previewRequestId = 0;
	}
}

inline void ModelBox::onContextDestroy(const widget::Widget::ContextDestroyEvent& e) {
	cancelPreviewLoad();
	if (imageHandle >= 0) {
		if (APP && APP->window && APP->window->vg)
			nvgDeleteImage(APP->window->vg, imageHandle);
		imageHandle = -1;
	}
	if (browser)
		browser->removeActivePreview(this);
	imageWidth = 0;
	imageHeight = 0;
	inActivePreviews = false;
	OpaqueWidget::onContextDestroy(e);
}

inline bool ModelBox::preparePreview(bool allowRender) {
	// Rendering cache misses is time-sliced by PreviewService::step(), not here.
	(void) allowRender;
	if (imageHandle >= 0 || previewFailed || !model || !model->plugin)
		return false;
	if (!APP || !APP->window || !APP->window->vg)
		return false;

	if (previewRequestId == 0) {
		previewRequestId = previewRequest(model);
		if (previewRequestId == 0)
			return false;
		// Track pending requests alongside active textures so requests for boxes
		// scrolled out of view are canceled and never exhaust PreviewService.
		addActivePreview();
	}

	ModulePreviewResult result;
	if (!previewPoll(previewRequestId, &result))
		return false;
	previewRequestId = 0;
	if (!result.ready || !result.pixels || result.width <= 0 || result.height <= 0) {
		releasePreview();
		previewFailed = true;
		return false;
	}

	int handle = nvgCreateImageRGBA(APP->window->vg, result.width, result.height, NVG_IMAGE_PREMULTIPLIED, result.pixels->data());
	if (handle <= 0) {
		releasePreview();
		previewFailed = true;
		return false;
	}

	float zoom = std::pow(2.f, settings::browserZoom);
	float dpr = previewPixelRatio();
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
	if (imageHandle >= 0) {
		if (APP && APP->window && APP->window->vg)
			nvgDeleteImage(APP->window->vg, imageHandle);
		imageHandle = -1;
	}
	imageWidth = 0;
	imageHeight = 0;
	inActivePreviews = false;
}

inline void ModelBox::draw(const DrawArgs& args) {
	const theme::Palette& p = theme::palette();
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
			float nameSize = math::clamp(box.size.x * 0.105f, 8.f, 11.5f);
			float maxTextW = std::max(0.f, box.size.x - 10.f);
			std::string name = browserEllipsize(args.vg, model->name, nameSize, B_FONT_MEDIUM, maxTextW);
			browserText(args.vg, name, box.size.x * 0.5f, box.size.y * 0.5f, nameSize, B_FONT_MEDIUM, color::alpha(p.text, 0.72f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			if (box.size.x >= 42.f && model->plugin) {
				float brandSize = math::clamp(box.size.x * 0.082f, 7.f, 9.5f);
				std::string brand = browserEllipsize(args.vg, model->plugin->brand, brandSize, B_FONT_REGULAR, maxTextW);
				browserText(args.vg, brand, box.size.x * 0.5f, box.size.y * 0.5f + nameSize + 4.f, brandSize, B_FONT_REGULAR, color::alpha(p.muted, 0.65f), NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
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

	// Adaptive circular favorite badge (keeps narrow modules readable).
	if (favorite) {
		float r = math::clamp(std::min(box.size.x * 0.22f, box.size.y * 0.16f), 6.f, 11.f);
		float cx = box.size.x - r - 3.f;
		float cy = r + 3.f;
		if (cx > r) {
			nvgBeginPath(args.vg);
			nvgCircle(args.vg, cx, cy, r);
			nvgFillColor(args.vg, color::alpha(p.panel, 0.92f));
			nvgFill(args.vg);
			nvgStrokeWidth(args.vg, 1.2f);
			nvgStrokeColor(args.vg, color::alpha(componentlibrary::SCHEME_YELLOW, 0.8f));
			nvgStroke(args.vg);
			float starSize = r * 1.35f;
			ui::drawIcon(args.vg, "star-filled", math::Vec(cx - starSize * 0.5f, cy - starSize * 0.5f), starSize, componentlibrary::SCHEME_YELLOW);
		}
	}

	// Discreet badge when the module has custom search keywords.
	if (moduleInfo && !moduleInfo->keywords.empty() && box.size.x >= 30.f) {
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


inline void CacheStatusWidget::draw(const DrawArgs& args) {
	if (!browser)
		return;
	int total = browser->visiblePreviewTotal;
	int ready = browser->visiblePreviewReady;
	if (total <= 0 || ready >= total)
		return;
	const theme::Palette& p = theme::palette();
	float pct = math::clamp(static_cast<float>(ready) / static_cast<float>(total), 0.f, 1.f);
	int percentInt = (int) std::lround(pct * 100.f);
	std::string text = compact ? string::f("%d%%", percentInt) : string::f(string::translate("Browser.cachePercent"), percentInt);
	NVGcolor textColor = color::alpha(p.muted, 0.95f);
	float cy = box.size.y * 0.5f - 2.f;
	ui::drawIcon(args.vg, "database", math::Vec(0.f, cy - 6.5f), 13.f, textColor);
	float x = 17.f;
	std::string label = browserEllipsize(args.vg, text, 10.8f, B_FONT_MEDIUM, std::max(0.f, box.size.x - x));
	browserText(args.vg, label, x, cy, 10.8f, B_FONT_MEDIUM, textColor);
	float barY = box.size.y - 5.f;
	float barW = box.size.x;
	nvgBeginPath(args.vg);
	nvgRoundedRect(args.vg, 0.f, barY, barW, 3.f, 1.5f);
	nvgFillColor(args.vg, color::alpha(p.text, 0.12f));
	nvgFill(args.vg);
	nvgBeginPath(args.vg);
	nvgRoundedRect(args.vg, 0.f, barY, std::max(3.f, barW * pct), 3.f, 1.5f);
	nvgFillColor(args.vg, color::alpha(p.accent, 0.85f));
	nvgFill(args.vg);
}

inline std::string FavoriteButton::label() {
	std::string label = string::translate("Browser.favorites");
	if (browser && browser->favoriteCount > 0)
		label += string::f(" (%d)", browser->favoriteCount);
	return label;
}


inline float FavoriteButton::preferredWidth(NVGcontext* vg) {
	std::string text = label();
	float w = browserMeasure(vg, text, 11.5f, B_FONT_MEDIUM) + 20.f + 14.f + 6.f;
	return std::max(72.f, w);
}


inline void FavoriteButton::draw(const DrawArgs& args) {
	bool active = browser && (browser->favorite || browser->favoriteQuery);
	bool hover = APP->event->getHoveredWidget() == this;
	bool pressed = APP->event->getDraggedWidget() == this;
	drawBrowserControl(args.vg, math::Rect(math::Vec(), box.size), label(), active ? "star-filled" : "star",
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

inline void ZoomButton::onAction(const ActionEvent& e) {
	ui::Menu* menu = createMenu();
	menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y));
	menu->box.size.x = box.size.x;

	for (float zoom = 1.f; zoom >= -2.f; zoom -= 0.5f) {
		menu->addChild(createCheckMenuItem(string::f("%.0f%%", std::pow(2.f, zoom) * 100.f), "",
			[=]() {return settings::browserZoom == zoom;},
			[=]() {
				if (zoom == settings::browserZoom)
					return;
				settings::browserZoom = zoom;
				browser->updateZoom();
			}
		));
	}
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
	browser::previewStep(maxRenders);
}


void browserInit() {
	browser::modelDbInit();
	browser::modelDbGeneration++;
	browser::modelDbRevision++;
}


void browserKeywordsChanged() {
	browser::modelDbInit();
	browser::modelDbRevision++;
}


void browserFavoritesChanged() {
	browser::modelDbRevision++;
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
