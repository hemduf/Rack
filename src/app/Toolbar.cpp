#include <app/Toolbar.hpp>
#include <app/Scene.hpp>
#include <app/Browser.hpp>
#include <app/NodalView.hpp>
#include <app/ScriptPanel.hpp>
#include <app/PresentationView.hpp>
#include <app/PanelDesigner.hpp>
#include <app/Theme.hpp>
#include <app/Subpatch.hpp>
#include <widget/OpaqueWidget.hpp>
#include <ui/Icon.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuSeparator.hpp>
#include <ui/Tooltip.hpp>
#include <ui/common.hpp>
#include <context.hpp>
#include <settings.hpp>
#include <history.hpp>
#include <string.hpp>
#include <patch.hpp>
#include <window/Window.hpp>
#include <helpers.hpp>

#include <osdialog.h>

#include <cmath>
#include <functional>
#include <string>
#include <vector>


namespace rack {
namespace app {



struct ToolButton : widget::OpaqueWidget {
	std::string icon;
	std::function<std::string()> getLabel;
	std::function<void()> onAction;
	std::function<bool()> isEnabled;
	std::function<bool()> isActive;
	ui::Tooltip* tooltip = NULL;

	ToolButton() {
		box.size = math::Vec(26.f, 24.f);
	}

	bool enabled() const {
		return !isEnabled || isEnabled();
	}

	bool active() const {
		return isActive && isActive();
	}

	void draw(const DrawArgs& args) override {
		bool en = enabled();
		bool act = active();
		bool hover = APP->event->getHoveredWidget() == this;
		bool pressed = APP->event->getDraggedWidget() == this;

		const BNDtheme* theme = bndGetTheme();
		NVGcolor textColor = theme->menuItemTheme.textColor;

		const theme::Palette pal = theme::palette();
		if (act) {
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 1.f, 1.f, box.size.x - 2.f, box.size.y - 2.f, 4.f);
			nvgFillColor(args.vg, pal.accentSoft);
			nvgFill(args.vg);
		}
		else if (en && (hover || pressed)) {
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 1.f, 1.f, box.size.x - 2.f, box.size.y - 2.f, 4.f);
			NVGcolor bg = color::alpha(textColor, pressed ? 0.14f : 0.08f);
			nvgFillColor(args.vg, bg);
			nvgFill(args.vg);
		}

		NVGcolor color;
		if (!en)
			color = color::alpha(textColor, 0.30f);
		else if (act)
			color = pal.accent;
		else
			color = textColor;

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


static std::string cableColorLabel(int index) {
	if (index >= 0 && index < (int) settings::cableLabels.size() && !settings::cableLabels[index].empty())
		return settings::cableLabels[index];
	return string::f("Color #%d", index + 1);
}


static bool pickColor(const NVGcolor& initial, NVGcolor* out) {
	osdialog_color c = {
		(uint8_t) std::lround(math::clamp(initial.r, 0.f, 1.f) * 255.f),
		(uint8_t) std::lround(math::clamp(initial.g, 0.f, 1.f) * 255.f),
		(uint8_t) std::lround(math::clamp(initial.b, 0.f, 1.f) * 255.f),
		(uint8_t) std::lround(math::clamp(initial.a, 0.f, 1.f) * 255.f),
	};
	if (!osdialog_color_picker(&c, false))
		return false;
	*out = nvgRGBA(c.r, c.g, c.b, c.a);
	return true;
}


/** Toolbar swatch showing the next cable color. Clicking opens the palette and
allows selecting or editing the next cable color.
*/
struct CableColorButton : widget::OpaqueWidget {
	ui::Tooltip* tooltip = NULL;

	CableColorButton() {
		box.size = math::Vec(34.f, 24.f);
	}

	void draw(const DrawArgs& args) override {
		bool hover = APP->event->getHoveredWidget() == this;
		bool pressed = APP->event->getDraggedWidget() == this;
		const BNDtheme* theme = bndGetTheme();
		NVGcolor textColor = theme->menuItemTheme.textColor;

		if (hover || pressed) {
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 1.f, 1.f, box.size.x - 2.f, box.size.y - 2.f, 4.f);
			nvgFillColor(args.vg, color::alpha(textColor, pressed ? 0.14f : 0.08f));
			nvgFill(args.vg);
		}

		int id = nextCableColorId();
		NVGcolor swatch = (id >= 0) ? settings::cableColors[id] : nvgRGB(0x80, 0x80, 0x80);
		float sw = 14.f;
		float sx = 4.f;
		float sy = (box.size.y - sw) * 0.5f;
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, sx, sy, sw, sw, 4.f);
		nvgFillColor(args.vg, swatch);
		nvgFill(args.vg);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, color::alpha(textColor, 0.35f));
		nvgStroke(args.vg);

		NVGcolor arrowColor = color::alpha(textColor, 0.65f);
		ui::drawIcon(args.vg, "chevron-down", math::Vec(box.size.x - 11.f, (box.size.y - 10.f) * 0.5f), 10.f, arrowColor);
	}

	void openMenu() {
		ui::Menu* menu = createMenu();
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0.f, box.size.y + 4.f));

		menu->addChild(createMenuLabel(string::translate("Toolbar.nextCableColor")));

		int currentId = nextCableColorId();
		for (size_t i = 0; i < settings::cableColors.size(); i++) {
			int index = (int) i;
			std::string label = cableColorLabel(index);
			std::string rightText = (index == currentId) ? CHECKMARK_STRING : "";
			ui::ColorDotMenuItem* item = createMenuItem<ui::ColorDotMenuItem>(label, rightText, [=]() {
				if (APP && APP->scene && APP->scene->rack)
					APP->scene->rack->setNextCableColorId(index);
			});
			item->color = settings::cableColors[i];
			menu->addChild(item);
		}

		menu->addChild(new ui::MenuSeparator);

		ui::MenuItem* editItem = createMenuItem(string::translate("Toolbar.editColor"), "", [=]() {
			int id = nextCableColorId();
			if (id < 0)
				return;
			NVGcolor newColor;
			if (!pickColor(settings::cableColors[id], &newColor))
				return;
			settings::cableColors[id] = newColor;
		}, currentId < 0);
		ui::setIcon(editItem, "palette");
		menu->addChild(editItem);

		ui::MenuItem* addItem = createMenuItem(string::translate("Toolbar.addColor"), "", [=]() {
			int id = nextCableColorId();
			NVGcolor initial = (id >= 0) ? settings::cableColors[id] : color::WHITE;
			NVGcolor newColor;
			if (!pickColor(initial, &newColor))
				return;
			settings::cableLabels.resize(settings::cableColors.size());
			settings::cableColors.push_back(newColor);
			settings::cableLabels.push_back("");
			if (APP && APP->scene && APP->scene->rack)
				APP->scene->rack->setNextCableColorId((int) settings::cableColors.size() - 1);
		});
		ui::setIcon(addItem, "plus");
		menu->addChild(addItem);

		menu->addChild(createBoolMenuItem(string::translate("MenuBar.view.cableColors.autoRotate"), "",
			[]() { return settings::cableAutoRotate; },
			[](bool state) { settings::cableAutoRotate = state; }
		));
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
	std::vector<ToolButton*> buttons;
	std::vector<float> separators;
	float contentWidth = 0.f;

	Toolbar() {
		box.size.y = 34.f;

		float x = 6.f;
		const float buttonW = 26.f;
		const float gap = 1.f;

		auto add = [&](const std::string& icon, std::function<std::string()> label, std::function<void()> action,
		               std::function<bool()> enabled = std::function<bool()>(),
		               std::function<bool()> active = std::function<bool()>()) {
			ToolButton* button = new ToolButton;
			button->icon = icon;
			button->getLabel = label;
			button->onAction = action;
			button->isEnabled = enabled;
			button->isActive = active;
			button->box.pos = math::Vec(x, (box.size.y - button->box.size.y) * 0.5f);
			buttons.push_back(button);
			addChild(button);
			x += buttonW + gap;
		};

		auto addSeparator = [&]() {
			x += 2.f;
			separators.push_back(x);
			x += 1.f + 2.f;
		};

		// History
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

		addSeparator();

		// Selection / clipboard
		add("copy",
			[]() { return withShortcut(string::translate("RackWidget.copy"), widget::getKeyCommandName(GLFW_KEY_C, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->copyClipboardSelection(); },
			[]() { return totalSelectionCount() > 0; });

		add("clipboard-paste",
			[]() { return withShortcut(string::translate("RackWidget.paste"), widget::getKeyCommandName(GLFW_KEY_V, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->pasteClipboardAction(); });

		add("copy-plus",
			[]() { return withShortcut(string::translate("RackWidget.duplicate"), widget::getKeyCommandName(GLFW_KEY_D, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->cloneSelectionAction(false); },
			[]() { return totalSelectionCount() > 0; });

		add("trash-2",
			[]() {
				std::string shortcut = widget::getKeyCommandName(GLFW_KEY_BACKSPACE, 0) + "/" + widget::getKeyCommandName(GLFW_KEY_DELETE, 0);
				return withShortcut(string::translate("RackWidget.delete"), shortcut);
			},
			[]() { APP->scene->rack->deleteSelectionAction(); },
			[]() { return totalSelectionCount() > 0; });

		addSeparator();

		// Subpatch grouping
		add("boxes",
			[]() { return withShortcut(string::translate("Subpatch.group"), widget::getKeyCommandName(GLFW_KEY_G, RACK_MOD_CTRL)); },
			[]() { subpatch::groupSelectionAction(APP->scene->rack); },
			[]() { return totalSelectionCount() > 0; });

		add("folder-open",
			[]() { return withShortcut(string::translate("Subpatch.ungroup"), widget::getKeyCommandName(GLFW_KEY_G, RACK_MOD_CTRL | GLFW_MOD_SHIFT)); },
			[]() {
				subpatch::Manager& m = subpatch::get();
				std::vector<int64_t> ids(m.selectedSubpatches.begin(), m.selectedSubpatches.end());
				for (int64_t id : ids)
					subpatch::ungroupSubpatchAction(APP->scene->rack, id);
			},
			[]() { return !subpatch::get().selectedSubpatches.empty(); });

		addSeparator();

		// Selected modules
		add("rotate-ccw",
			[]() { return withShortcut(string::translate("RackWidget.initialize"), widget::getKeyCommandName(GLFW_KEY_I, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->resetSelectionAction(); },
			[]() { return selectionCount() > 0; });

		add("refresh-cw",
			[]() { return withShortcut(string::translate("RackWidget.randomize"), widget::getKeyCommandName(GLFW_KEY_R, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->randomizeSelectionAction(); },
			[]() { return selectionCount() > 0; });

		add("power",
			[]() { return withShortcut(string::translate("RackWidget.bypass"), widget::getKeyCommandName(GLFW_KEY_E, RACK_MOD_CTRL)); },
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

		add("unplug",
			[]() { return withShortcut(string::translate("RackWidget.disconnectCables"), widget::getKeyCommandName(GLFW_KEY_U, RACK_MOD_CTRL)); },
			[]() { APP->scene->rack->disconnectSelectionAction(); },
			[]() { return selectionCount() > 0; });

		addSeparator();

		// Rack
		add("plus",
			[]() { return string::translate("Toolbar.addModule"); },
			[]() {
				if (getNodalViewMode() != 0)
					nodalViewPrepareAdd();
				APP->scene->browser->show();
			});

		add("maximize",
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

		addSeparator();

		// Cables
		CableColorButton* colorButton = new CableColorButton;
		colorButton->box.pos = math::Vec(x, (box.size.y - colorButton->box.size.y) * 0.5f);
		addChild(colorButton);
		x += colorButton->box.size.x + gap;

		add("scissors",
			[]() { return string::translate("MenuBar.edit.clearCables"); },
			[]() { APP->patch->disconnectDialog(); },
			[]() { return !APP->scene->rack->getCompleteCables().empty(); });

		addSeparator();

		// Patch view toggle
		add("layout-grid",
			[]() {
				return withShortcut(string::translate("Toolbar.viewEurorack"),
					widget::getKeyCommandName(GLFW_KEY_V, RACK_MOD_CTRL | GLFW_MOD_SHIFT));
			},
			[]() { setNodalViewMode(0); },
			std::function<bool()>(),
			[]() { return getNodalViewMode() == 0; });

		add("workflow",
			[]() {
				return withShortcut(string::translate("Toolbar.viewNodal"),
					widget::getKeyCommandName(GLFW_KEY_V, RACK_MOD_CTRL | GLFW_MOD_SHIFT));
			},
			[]() { setNodalViewMode(1); },
			std::function<bool()>(),
			[]() { return getNodalViewMode() == 1; });

		add("rows-2",
			[]() { return string::translate("Toolbar.viewSplit"); },
			[]() { setNodalViewMode(2); },
			std::function<bool()>(),
			[]() { return getNodalViewMode() == 2; });

		add("terminal",
			[]() { return withShortcut(string::translate("Script.console"), widget::getKeyCommandName(GLFW_KEY_J, RACK_MOD_CTRL | GLFW_MOD_SHIFT)); },
			[]() { scriptPanelToggle(); },
			std::function<bool()>(),
			[]() { return scriptPanelIsVisible(); });

		add("layout-template",
			[]() { return withShortcut(string::translate("Presentation.mode"), widget::getKeyCommandName(GLFW_KEY_F5)); },
			[]() { presentationToggle(); },
			std::function<bool()>(),
			[]() { return presentationIsActive(); });

		add("pencil",
			[]() { return withShortcut(string::translate("Designer.title"), widget::getKeyCommandName(GLFW_KEY_F6)); },
			[]() {
				if (panelDesignerIsActive())
					panelDesignerClose();
				else {
					presentationSetActive(false);
					panelDesignerOpen(true, 0);
				}
			},
			std::function<bool()>(),
			[]() { return panelDesignerIsActive(); });

		contentWidth = x;
	}

	void draw(const DrawArgs& args) override {
		bndMenuBackground(args.vg, 0.f, 0.f, box.size.x, box.size.y, BND_CORNER_NONE);

		const BNDtheme* theme = bndGetTheme();
		NVGcolor textColor = theme->menuItemTheme.textColor;

		// Bottom separator
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, 0.f, box.size.y - 0.5f);
		nvgLineTo(args.vg, box.size.x, box.size.y - 0.5f);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, color::alpha(textColor, 0.08f));
		nvgStroke(args.vg);

		// Group separators
		for (float sx : separators) {
			nvgBeginPath(args.vg);
			nvgMoveTo(args.vg, sx + 0.5f, 8.f);
			nvgLineTo(args.vg, sx + 0.5f, box.size.y - 8.f);
			nvgStrokeWidth(args.vg, 1.f);
			nvgStrokeColor(args.vg, color::alpha(textColor, 0.14f));
			nvgStroke(args.vg);
		}

		Widget::draw(args);

		// Selection count on the right
		int n = totalSelectionCount();
		if (n > 0) {
			std::string text = (n == 1)
				? string::translate("RackWidget.selectedOne")
				: string::f(string::translate("RackWidget.selectedMany"), n);
			if (APP && APP->window && APP->window->uiFont) {
				nvgFontFaceId(args.vg, APP->window->uiFont->handle);
				nvgFontSize(args.vg, 12.f);
				nvgTextAlign(args.vg, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				float textWidth = nvgTextBounds(args.vg, 0.f, 0.f, text.c_str(), NULL, NULL);
				if (contentWidth + 16.f + textWidth + 12.f <= box.size.x) {
					nvgFillColor(args.vg, color::alpha(textColor, 0.55f));
					nvgText(args.vg, box.size.x - 12.f, box.size.y * 0.5f, text.c_str(), NULL);
				}
			}
		}
	}
};


widget::Widget* createToolbar() {
	return new Toolbar;
}


} // namespace app
} // namespace rack
