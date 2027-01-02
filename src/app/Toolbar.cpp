#include <app/Toolbar.hpp>
#include <app/Scene.hpp>
#include <app/Browser.hpp>
#include <app/NodalView.hpp>
#include <app/ScriptPanel.hpp>
#include <app/MonadPanel.hpp>
#include <app/PresentationView.hpp>
#include <app/PanelDesigner.hpp>
#include <engine/Engine.hpp>
#include <app/Theme.hpp>
#include <app/Subpatch.hpp>
#include <app/CableColors.hpp>
#include <widget/OpaqueWidget.hpp>
#include <ui/Icon.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuSeparator.hpp>
#include <ui/Style.hpp>
#include <ui/Tooltip.hpp>
#include <ui/common.hpp>
#include <context.hpp>
#include <settings.hpp>
#include <history.hpp>
#include <string.hpp>
#include <patch.hpp>
#include <window/Window.hpp>
#include <helpers.hpp>

#include <algorithm>
#include <climits>
#include <cmath>
#include <functional>
#include <string>
#include <vector>


namespace rack {
namespace app {


static const float kToolbarHeight = 40.f;
static const float kToolButtonSize = 30.f;
static const float kToolButtonGap = 2.f;
static const float kToolbarMargin = 8.f;
static const float kGroupSeparatorWidth = 11.f;


struct ToolButton : widget::OpaqueWidget {
	std::string icon;
	/** Optional visible label (used by the primary "Add module" action). */
	std::string label;
	bool labeled = false;
	bool primary = false;
	bool segment = false;
	/** Selection-dependent actions disappear when disabled instead of lingering greyed out. */
	bool contextual = false;
	std::function<std::string()> getLabel;
	std::function<void()> onAction;
	std::function<bool()> isEnabled;
	std::function<bool()> isActive;
	ui::Tooltip* tooltip = NULL;

	ToolButton() {
		box.size = math::Vec(kToolButtonSize, kToolButtonSize);
	}

	bool enabled() const {
		return !isEnabled || isEnabled();
	}

	bool active() const {
		return isActive && isActive();
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette pal = theme::palette();
		bool en = enabled();
		bool act = active();
		bool hover = APP->event->getHoveredWidget() == this;
		bool pressed = APP->event->getDraggedWidget() == this;

		if (segment) {
			if (act) {
				nvgBeginPath(args.vg);
				nvgRoundedRect(args.vg, 1.5f, 2.5f, box.size.x - 3.f, box.size.y - 5.f, 4.5f);
				nvgFillColor(args.vg, pal.accent);
				nvgFill(args.vg);
			}
			else if (en && (hover || pressed)) {
				nvgBeginPath(args.vg);
				nvgRoundedRect(args.vg, 1.5f, 2.5f, box.size.x - 3.f, box.size.y - 5.f, 4.5f);
				nvgFillColor(args.vg, pressed ? color::lerp(pal.controlBg, pal.text, 0.12f) : pal.controlHover);
				nvgFill(args.vg);
			}
			NVGcolor color = !en ? color::alpha(pal.muted, 0.45f) : (act ? pal.accentText : (hover ? pal.text : pal.muted));
			const float iconSize = 16.f;
			ui::drawIcon(args.vg, icon, math::Vec((box.size.x - iconSize) * 0.5f, (box.size.y - iconSize) * 0.5f), iconSize, color);
			return;
		}

		if (primary) {
			NVGcolor bg = pal.accent;
			NVGcolor fg = pal.accentText;
			if (!en) {
				bg = color::alpha(pal.controlBg, 0.6f);
				fg = color::alpha(pal.muted, 0.55f);
			}
			else if (pressed)
				bg = color::lerp(pal.accent, pal.text, 0.20f);
			else if (hover)
				bg = color::lerp(pal.accent, pal.text, 0.14f);
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, 5.f);
			nvgFillColor(args.vg, bg);
			nvgFill(args.vg);

			const float iconSize = 16.f;
			const float gap = 6.f;
			NVGcontext* vg = args.vg;
			float textW = ui::style::measureText(vg, label, 12.5f, ui::style::FONT_MEDIUM);
			float iconW = icon.empty() ? 0.f : iconSize;
			float totalW = iconW + (iconW > 0.f && textW > 0.f ? gap : 0.f) + textW;
			float x = (box.size.x - totalW) * 0.5f;
			float cy = box.size.y * 0.5f;
			if (!icon.empty()) {
				ui::drawIcon(vg, icon, math::Vec(x, cy - iconSize * 0.5f), iconSize, fg);
				x += iconSize + (textW > 0.f ? gap : 0.f);
			}
			if (!label.empty())
				ui::style::drawText(vg, label, x, cy, 12.5f, ui::style::FONT_MEDIUM, fg);
			return;
		}

		if (act || (en && (hover || pressed))) {
			NVGcolor bg = act ? pal.accentSoft : pal.controlHover;
			if (!act && pressed)
				bg = color::lerp(pal.controlHover, pal.text, 0.08f);
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, 5.f);
			nvgFillColor(args.vg, bg);
			nvgFill(args.vg);
		}

		NVGcolor color;
		if (!en)
			color = color::alpha(pal.muted, 0.45f);
		else if (act)
			color = pal.accent;
		else
			color = hover ? pal.text : color::alpha(pal.text, 0.88f);

		const float iconSize = 16.f;
		ui::drawIcon(args.vg, icon, math::Vec((box.size.x - iconSize) * 0.5f, (box.size.y - iconSize) * 0.5f), iconSize, color);
	}

	void onDragDrop(const DragDropEvent& e) override {
		if (e.origin == this && enabled() && onAction)
			onAction();
	}

	void onEnter(const EnterEvent& e) override {
		if (tooltip) {
			tooltip->requestDelete();
			tooltip = NULL;
		}
		std::string text = getLabel ? getLabel() : "";
		if (!text.empty()) {
			tooltip = new ui::Tooltip;
			tooltip->text = text;
			APP->scene->addChild(tooltip);
		}
	}

	void onLeave(const LeaveEvent& e) override {
		if (tooltip) {
			tooltip->requestDelete();
			tooltip = NULL;
		}
	}

	void onHide(const HideEvent& e) override {
		if (tooltip) {
			tooltip->requestDelete();
			tooltip = NULL;
		}
		OpaqueWidget::onHide(e);
	}
};


static std::string withShortcut(const std::string& label, const std::string& shortcut) {
	if (shortcut.empty())
		return label;
	return label + "  (" + shortcut + ")";
}


static void splitShortcut(const std::string& raw, std::string& text, std::string& shortcut) {
	size_t pos = raw.rfind("  (");
	if (pos != std::string::npos && !raw.empty() && raw.back() == ')') {
		text = raw.substr(0, pos);
		shortcut = raw.substr(pos + 3, raw.size() - pos - 4);
	}
	else {
		text = raw;
		shortcut.clear();
	}
}


static int selectionCount() {
	if (!APP || !APP->scene || !APP->scene->rack)
		return 0;
	return (int) APP->scene->rack->getSelected().size();
}


static int totalSelectionCount() {
	if (!APP || !APP->scene || !APP->scene->rack)
		return 0;
	return selectionCount() + (int) subpatch::get().selectedSubpatches.size();
}


static int nextCableColorId() {
	if (!APP || !APP->scene || !APP->scene->rack || settings::cableColors.empty())
		return -1;
	int id = APP->scene->rack->getNextCableColorId();
	if (id < 0 || id >= (int) settings::cableColors.size())
		id = 0;
	return id;
}


/** Toolbar swatch showing the next cable color. Clicking opens the quick palette;
all editing lives in Settings > Appearance.
*/
struct CableColorButton : widget::OpaqueWidget {
	ui::Tooltip* tooltip = NULL;

	CableColorButton() {
		box.size = math::Vec(40.f, kToolButtonSize);
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette pal = theme::palette();
		bool hover = APP->event->getHoveredWidget() == this;
		bool pressed = APP->event->getDraggedWidget() == this;

		if (hover || pressed) {
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f, 5.f);
			nvgFillColor(args.vg, pressed ? color::lerp(pal.controlHover, pal.text, 0.08f) : pal.controlHover);
			nvgFill(args.vg);
		}

		int id = nextCableColorId();
		NVGcolor swatch = (id >= 0) ? settings::cableColors[id] : nvgRGB(0x80, 0x80, 0x80);
		float sw = 14.f;
		float sx = 6.f;
		float sy = (box.size.y - sw) * 0.5f;
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, sx, sy, sw, sw, 4.f);
		nvgFillColor(args.vg, swatch);
		nvgFill(args.vg);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, color::alpha(pal.text, 0.35f));
		nvgStroke(args.vg);

		NVGcolor arrowColor = (hover || pressed) ? pal.text : pal.muted;
		ui::drawIcon(args.vg, "chevron-down", math::Vec(box.size.x - 15.f, (box.size.y - 10.f) * 0.5f), 10.f, arrowColor);
	}

	void openMenu() {
		ui::Menu* menu = createMenu();
		menu->box.pos = getAbsoluteOffset(math::Vec(0.f, box.size.y + 4.f));
		menu->addChild(createMenuLabel(string::translate("Toolbar.nextCableColor")));
		appendCableColorQuickMenu(menu);
	}

	void onDragDrop(const DragDropEvent& e) override {
		if (e.origin == this)
			openMenu();
	}

	void onEnter(const EnterEvent& e) override {
		if (tooltip) {
			tooltip->requestDelete();
			tooltip = NULL;
		}
		int id = nextCableColorId();
		std::string text = string::translate("Toolbar.nextCableColor");
		if (id >= 0)
			text += " — " + cableColorLabel(id);
		tooltip = new ui::Tooltip;
		tooltip->text = text;
		APP->scene->addChild(tooltip);
	}

	void onLeave(const LeaveEvent& e) override {
		if (tooltip) {
			tooltip->requestDelete();
			tooltip = NULL;
		}
	}

	void onHide(const HideEvent& e) override {
		if (tooltip) {
			tooltip->requestDelete();
			tooltip = NULL;
		}
		OpaqueWidget::onHide(e);
	}
};


struct Toolbar : widget::OpaqueWidget {
	struct Entry {
		enum Type {
			BUTTON,
			COLOR,
		};
		Type type = BUTTON;
		ToolButton* button = NULL;
		CableColorButton* colorButton = NULL;
	};
	struct Group {
		int priority = 0;
		bool collapsed = false;
		std::vector<Entry> entries;
		Group(int priority = 0) : priority(priority) {}
	};

	std::vector<Group> groups;
	std::vector<ToolButton*> buttons;
	ToolButton* overflowButton = NULL;
	std::vector<float> separatorXs;
	bool hasSegmentRect = false;
	math::Rect segmentRect;
	float contentWidth = 0.f;

	Toolbar() {
		box.size.y = kToolbarHeight;

		auto beginGroup = [&](int priority) {
			groups.push_back(Group(priority));
		};

		auto add = [&](const std::string& icon, std::function<std::string()> label, std::function<void()> action,
		               std::function<bool()> enabled = std::function<bool()>(),
		               std::function<bool()> active = std::function<bool()>(),
		               const std::string& visibleLabel = "", bool primary = false, bool segment = false) -> ToolButton* {
			ToolButton* button = new ToolButton;
			button->icon = icon;
			button->getLabel = label;
			button->onAction = action;
			button->isEnabled = enabled;
			button->isActive = active;
			button->label = visibleLabel;
			button->labeled = !visibleLabel.empty();
			button->primary = primary;
			button->segment = segment;
			buttons.push_back(button);
			Entry entry;
			entry.type = Entry::BUTTON;
			entry.button = button;
			groups.back().entries.push_back(entry);
			addChild(button);
			return button;
		};

		// Primary action
		beginGroup(100);
		add("plus",
			[]() { return string::translate("Toolbar.addModule"); },
			[]() {
				if (getNodalViewMode() != 0)
					nodalViewPrepareAdd();
				APP->scene->browser->show();
			},
			std::function<bool()>(),
			std::function<bool()>(),
			string::translate("Toolbar.addModule"), true);

		// History
		beginGroup(95);
		add("undo-2",
			[]() {
				bool can = APP->history->canUndo();
				std::string label = can ? string::f(string::translate("MenuBar.edit.undoAction"), APP->history->getUndoName()) : string::translate("MenuBar.edit.undo");
				return withShortcut(label, widget::getKeyCommandName(GLFW_KEY_Z, RACK_MOD_CTRL));
			},
			[]() { APP->history->undo(); },
			[]() { return APP->history->canUndo(); });

		add("redo-2",
			[]() {
				bool can = APP->history->canRedo();
				std::string label = can ? string::f(string::translate("MenuBar.edit.redoAction"), APP->history->getRedoName()) : string::translate("MenuBar.edit.redo");
				return withShortcut(label, widget::getKeyCommandName(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT));
			},
			[]() { APP->history->redo(); },
			[]() { return APP->history->canRedo(); });

		// Selection / clipboard (contextual)
		beginGroup(55);
		ToolButton* copyButton = add("copy",
			[]() { return withShortcut(string::translate("RackWidget.copy"), widget::getKeyCommandName(GLFW_KEY_C, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->copyClipboardSelection(); },
			[]() { return totalSelectionCount() > 0; });
		copyButton->contextual = true;

		add("clipboard-paste",
			[]() { return withShortcut(string::translate("RackWidget.paste"), widget::getKeyCommandName(GLFW_KEY_V, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->pasteClipboardAction(); });

		ToolButton* duplicateButton = add("copy-plus",
			[]() { return withShortcut(string::translate("RackWidget.duplicate"), widget::getKeyCommandName(GLFW_KEY_D, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->cloneSelectionAction(false); },
			[]() { return totalSelectionCount() > 0; });
		duplicateButton->contextual = true;

		ToolButton* deleteButton = add("trash-2",
			[]() {
				std::string shortcut = widget::getKeyCommandName(GLFW_KEY_BACKSPACE, 0) + "/" + widget::getKeyCommandName(GLFW_KEY_DELETE, 0);
				return withShortcut(string::translate("RackWidget.delete"), shortcut);
			},
			[]() { APP->scene->rack->deleteSelectionAction(); },
			[]() { return totalSelectionCount() > 0; });
		deleteButton->contextual = true;

		// Subpatch grouping (contextual)
		beginGroup(50);
		ToolButton* groupButton = add("boxes",
			[]() { return withShortcut(string::translate("Subpatch.group"), widget::getKeyCommandName(GLFW_KEY_G, RACK_MOD_CTRL)); },
			[]() { subpatch::groupSelectionAction(APP->scene->rack); },
			[]() { return totalSelectionCount() > 0; });
		groupButton->contextual = true;

		ToolButton* ungroupButton = add("ungroup",
			[]() { return withShortcut(string::translate("Subpatch.ungroup"), widget::getKeyCommandName(GLFW_KEY_G, RACK_MOD_CTRL | GLFW_MOD_SHIFT)); },
			[]() {
				subpatch::Manager& m = subpatch::get();
				std::vector<int64_t> ids(m.selectedSubpatches.begin(), m.selectedSubpatches.end());
				for (int64_t id : ids)
					subpatch::ungroupSubpatchAction(APP->scene->rack, id);
			},
			[]() { return !subpatch::get().selectedSubpatches.empty(); });
		ungroupButton->contextual = true;

		// Selected modules (contextual)
		beginGroup(45);
		ToolButton* initializeButton = add("rotate-ccw",
			[]() { return withShortcut(string::translate("RackWidget.initialize"), widget::getKeyCommandName(GLFW_KEY_I, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->resetSelectionAction(); },
			[]() { return selectionCount() > 0; });
		initializeButton->contextual = true;

		ToolButton* randomizeButton = add("shuffle",
			[]() { return withShortcut(string::translate("RackWidget.randomize"), widget::getKeyCommandName(GLFW_KEY_R, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->randomizeSelectionAction(); },
			[]() { return selectionCount() > 0; });
		randomizeButton->contextual = true;

		ToolButton* bypassButton = add("power-off",
			[]() {
				bool bypassed = selectionCount() > 0 && APP->scene->rack->isSelectionBypassed();
				std::string label = bypassed ? string::translate("Toolbar.unbypass") : string::translate("RackWidget.bypass");
				return withShortcut(label, widget::getKeyCommandName(GLFW_KEY_E, RACK_MOD_CTRL));
			},
			[]() {
				int n = selectionCount();
				bool bypassed = (n > 0) && APP->scene->rack->isSelectionBypassed();
				APP->scene->rack->bypassSelectionAction(!bypassed);
			},
			[]() { return selectionCount() > 0; },
			[]() {
				int n = selectionCount();
				return n > 0 && APP->scene->rack->isSelectionBypassed();
			});
		bypassButton->contextual = true;

		ToolButton* disconnectButton = add("unplug",
			[]() { return withShortcut(string::translate("RackWidget.disconnectCables"), widget::getKeyCommandName(GLFW_KEY_U, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->disconnectSelectionAction(); },
			[]() { return selectionCount() > 0; });
		disconnectButton->contextual = true;

		// Rack
		beginGroup(75);
		add("scan",
			[]() { return withShortcut(string::translate("MenuBar.view.zoomFit"), widget::getKeyCommandName(GLFW_KEY_F4, 0)); },
			[]() {
				if (getNodalViewMode() != 0)
					nodalViewZoomFit();
				else
					APP->scene->rackScroll->zoomToModules();
			});

		add("lock",
			[]() { return string::translate("MenuBar.view.lockModules"); },
			[]() { settings::lockModules ^= true; settings::save(); },
			std::function<bool()>(),
			[]() { return settings::lockModules; });

		// Cables
		beginGroup(65);
		CableColorButton* colorButton = new CableColorButton;
		Entry colorEntry;
		colorEntry.type = Entry::COLOR;
		colorEntry.colorButton = colorButton;
		groups.back().entries.push_back(colorEntry);
		addChild(colorButton);

		add("scissors",
			[]() { return string::translate("MenuBar.edit.clearCables"); },
			[]() { APP->patch->disconnectDialog(); },
			[]() { return !APP->scene->rack->getCompleteCables().empty(); });

		// View modes (segmented)
		beginGroup(90);
		add("layout-grid",
			[]() {
				return withShortcut(string::translate("Toolbar.viewEurorack"),
					widget::getKeyCommandName(GLFW_KEY_V, RACK_MOD_CTRL | GLFW_MOD_SHIFT));
			},
			[]() { setNodalViewMode(0); },
			std::function<bool()>(),
			[]() { return getNodalViewMode() == 0; },
			"", false, true);

		add("nodes",
			[]() {
				return withShortcut(string::translate("Toolbar.viewNodal"),
					widget::getKeyCommandName(GLFW_KEY_V, RACK_MOD_CTRL | GLFW_MOD_SHIFT));
			},
			[]() { setNodalViewMode(1); },
			std::function<bool()>(),
			[]() { return getNodalViewMode() == 1; },
			"", false, true);

		add("rows-2",
			[]() { return string::translate("Toolbar.viewSplit"); },
			[]() { setNodalViewMode(2); },
			std::function<bool()>(),
			[]() { return getNodalViewMode() == 2; },
			"", false, true);

		// Workspace panels
		beginGroup(85);
		add("terminal",
			[]() { return withShortcut(string::translate("Script.console"), widget::getKeyCommandName(GLFW_KEY_J, RACK_MOD_CTRL | GLFW_MOD_SHIFT)); },
			[]() { scriptPanelToggle(); },
			std::function<bool()>(),
			[]() { return scriptPanelIsVisible(); });

		add("sliders-horizontal",
			[]() {
				int count = (APP && APP->engine) ? (int) APP->engine->monadGetGroupIds(NULL).size() : 0;
				return withShortcut(string::f(string::translate("Toolbar.monads"), count),
					widget::getKeyCommandName(GLFW_KEY_M, RACK_MOD_CTRL | GLFW_MOD_SHIFT));
			},
			[]() { monadPanelToggle(); },
			std::function<bool()>(),
			[]() { return monadPanelIsVisible(); });

		add("presentation",
			[]() { return withShortcut(string::translate("Presentation.mode"), widget::getKeyCommandName(GLFW_KEY_F5)); },
			[]() { presentationToggle(); },
			std::function<bool()>(),
			[]() { return presentationIsActive(); });

		overflowButton = new ToolButton;
		overflowButton->icon = "more-horizontal";
		overflowButton->getLabel = []() { return string::translate("Toolbar.more"); };
		overflowButton->onAction = [this]() { openOverflowMenu(); };
		overflowButton->box.size = math::Vec(kToolButtonSize, kToolButtonSize);
		overflowButton->hide();
		addChild(overflowButton);
	}

	bool entryAvailable(const Entry& entry) const {
		if (entry.type == Entry::BUTTON)
			return !(entry.button->contextual && !entry.button->enabled());
		return true;
	}

	float entryWidth(const Entry& entry) const {
		if (entry.type == Entry::COLOR)
			return entry.colorButton->box.size.x;
		return entry.button->box.size.x;
	}

	int groupVisibleCount(const Group& group) const {
		int count = 0;
		for (const Entry& entry : group.entries) {
			if (entryAvailable(entry))
				count++;
		}
		return count;
	}

	float groupWidth(const Group& group) const {
		float width = 0.f;
		int count = 0;
		for (const Entry& entry : group.entries) {
			if (!entryAvailable(entry))
				continue;
			if (count > 0)
				width += kToolButtonGap;
			width += entryWidth(entry);
			count++;
		}
		return width;
	}

	float totalWidth() const {
		float width = 0.f;
		int visibleGroups = 0;
		for (const Group& group : groups) {
			if (group.collapsed || groupVisibleCount(group) == 0)
				continue;
			if (visibleGroups > 0)
				width += kGroupSeparatorWidth;
			width += groupWidth(group);
			visibleGroups++;
		}
		return width;
	}

	void openOverflowMenu() {
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(string::translate("Toolbar.more")));
		bool firstGroup = true;
		for (Group& group : groups) {
			if (!group.collapsed || groupVisibleCount(group) == 0)
				continue;
			if (!firstGroup)
				menu->addChild(new ui::MenuSeparator);
			firstGroup = false;
			for (Entry& entry : group.entries) {
				if (!entryAvailable(entry))
					continue;
				if (entry.type == Entry::COLOR) {
					int id = nextCableColorId();
					std::string right = id >= 0 ? cableColorLabel(id) : "";
					ui::MenuItem* item = createSubmenuItem(string::translate("Toolbar.nextCableColor"), right, [](ui::Menu* sub) {
						appendCableColorQuickMenu(sub);
					});
					ui::setIcon(item, "palette");
					menu->addChild(item);
					continue;
				}
				ToolButton* button = entry.button;
				std::string raw = button->getLabel ? button->getLabel() : "";
				std::string text, shortcut;
				splitShortcut(raw, text, shortcut);
				ui::MenuItem* item;
				if (button->isActive) {
					item = createCheckMenuItem(text, shortcut,
						[button]() { return button->active(); },
						[button]() { if (button->onAction) button->onAction(); },
						!button->enabled());
				}
				else {
					item = createMenuItem(text, shortcut,
						[button]() { if (button->onAction) button->onAction(); },
						!button->enabled());
				}
				if (!button->icon.empty())
					ui::setIcon(item, button->icon);
				menu->addChild(item);
			}
		}
	}

	void relayout() {
		// Show or hide selection-dependent entries, then decide which groups
		// must collapse into the overflow menu for the current window width.
		auto setEntryVisible = [](Entry& entry, bool visible) {
			widget::Widget* widget = entry.type == Entry::BUTTON ? (widget::Widget*) entry.button : (widget::Widget*) entry.colorButton;
			if (visible)
				widget->show();
			else
				widget->hide();
		};
		for (Group& group : groups) {
			group.collapsed = false;
			for (Entry& entry : group.entries)
				setEntryVisible(entry, entryAvailable(entry));
		}

		float available = std::max(0.f, box.size.x - 2.f * kToolbarMargin);
		bool needOverflow = totalWidth() > available;
		overflowButton->hide();
		if (needOverflow) {
			float availableWithOverflow = std::max(0.f, available - kToolButtonSize - kToolButtonGap);
			while (totalWidth() > availableWithOverflow) {
				int best = -1;
				int bestPriority = INT_MAX;
				for (size_t i = 0; i < groups.size(); i++) {
					Group& group = groups[i];
					if (group.collapsed || groupVisibleCount(group) == 0)
						continue;
					if (group.priority < bestPriority) {
						bestPriority = group.priority;
						best = (int) i;
					}
				}
				if (best < 0)
					break;
				groups[best].collapsed = true;
				for (Entry& entry : groups[best].entries)
					setEntryVisible(entry, false);
			}
			overflowButton->box.size = math::Vec(kToolButtonSize, kToolButtonSize);
			overflowButton->box.pos = math::Vec(box.size.x - kToolbarMargin - kToolButtonSize, (box.size.y - kToolButtonSize) * 0.5f);
			overflowButton->show();
		}

		float x = kToolbarMargin;
		float buttonY = (box.size.y - kToolButtonSize) * 0.5f;
		separatorXs.clear();
		hasSegmentRect = false;
		bool firstVisibleGroup = true;

		for (Group& group : groups) {
			if (group.collapsed || groupVisibleCount(group) == 0)
				continue;
			if (!firstVisibleGroup) {
				separatorXs.push_back(x + kGroupSeparatorWidth * 0.5f);
				x += kGroupSeparatorWidth;
			}
			firstVisibleGroup = false;

			for (size_t i = 0; i < group.entries.size();) {
				Entry& entry = group.entries[i];
				if (!entryAvailable(entry)) {
					i++;
					continue;
				}
				if (entry.type == Entry::BUTTON && entry.button->segment) {
					size_t start = i;
					size_t count = 0;
					while (i < group.entries.size() && group.entries[i].type == Entry::BUTTON && group.entries[i].button->segment) {
						if (entryAvailable(group.entries[i]))
							count++;
						i++;
					}
					const float segW = 30.f;
					const float segH = 26.f;
					segmentRect = math::Rect(x, (box.size.y - 30.f) * 0.5f, count * segW + 4.f, 30.f);
					hasSegmentRect = true;
					size_t k = 0;
					for (size_t j = start; j < i; j++) {
						if (!entryAvailable(group.entries[j]))
							continue;
						ToolButton* seg = group.entries[j].button;
						seg->box.size = math::Vec(segW, segH);
						seg->box.pos = math::Vec(x + 2.f + k * segW, (box.size.y - segH) * 0.5f);
						k++;
					}
					x = segmentRect.pos.x + segmentRect.size.x + kToolButtonGap;
					continue;
				}
				if (entry.type == Entry::COLOR) {
					entry.colorButton->box.pos = math::Vec(x, buttonY);
					x += entry.colorButton->box.size.x + kToolButtonGap;
				}
				else {
					entry.button->box.pos = math::Vec(x, buttonY);
					x += entry.button->box.size.x + kToolButtonGap;
				}
				i++;
			}
		}
		contentWidth = firstVisibleGroup ? 0.f : std::max(0.f, x - kToolButtonGap);
	}

	void step() override {
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		for (ToolButton* button : buttons) {
			if (button->labeled) {
				float textW = ui::style::measureText(vg, button->label, 12.5f, ui::style::FONT_MEDIUM);
				float width = textW + 16.f + 6.f + 24.f;
				if (textW <= 0.f)
					width = 110.f;
				button->box.size = math::Vec(std::max(width, 96.f), kToolButtonSize);
			}
			else if (!button->segment) {
				button->box.size = math::Vec(kToolButtonSize, kToolButtonSize);
			}
		}
		relayout();
		Widget::step();
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette pal = theme::palette();
		NVGcontext* vg = args.vg;

		// Flat toolbar surface
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(vg, pal.panel);
		nvgFill(vg);

		// Bottom separator
		nvgBeginPath(vg);
		nvgMoveTo(vg, 0.f, box.size.y - 0.5f);
		nvgLineTo(vg, box.size.x, box.size.y - 0.5f);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, pal.separator);
		nvgStroke(vg);

		// Group separators
		for (float sx : separatorXs) {
			nvgBeginPath(vg);
			nvgMoveTo(vg, sx, 10.f);
			nvgLineTo(vg, sx, box.size.y - 10.f);
			nvgStrokeWidth(vg, 1.f);
			nvgStrokeColor(vg, pal.separator);
			nvgStroke(vg);
		}

		// Segmented view-mode container
		if (hasSegmentRect)
			ui::style::drawPanel(vg, segmentRect, 5.f, pal.controlBg, pal.border);

		Widget::draw(args);

		// Selection count chip, placed between the toolbar content and the overflow button.
		int n = totalSelectionCount();
		if (n > 0) {
			std::string text = (n == 1)
				? string::translate("RackWidget.selectedOne")
				: string::f(string::translate("RackWidget.selectedMany"), n);
			float textW = ui::style::measureText(vg, text, 11.5f, ui::style::FONT_MEDIUM);
			float chipW = textW + 18.f;
			float chipH = 22.f;
			float rightLimit = (overflowButton && overflowButton->visible) ? overflowButton->box.pos.x - 8.f : box.size.x;
			float chipX = rightLimit - 10.f - chipW;
			if (contentWidth + 14.f + chipW <= rightLimit && chipX > contentWidth + 4.f) {
				math::Rect chip(chipX, (box.size.y - chipH) * 0.5f, chipW, chipH);
				ui::style::drawPanel(vg, chip, chipH * 0.5f, pal.accentSoft, color::BLACK_TRANSPARENT);
				ui::style::drawText(vg, text, chip.pos.x + chipW * 0.5f, box.size.y * 0.5f, 11.5f, ui::style::FONT_MEDIUM, pal.text,
					NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			}
		}
	}
};


widget::Widget* createToolbar() {
	return new Toolbar;
}


} // namespace app
} // namespace rack
