#include <thread>
#include <utility>
#include <algorithm>

#include <osdialog.h>

#include <app/MenuBar.hpp>
#include <app/SettingsWindow.hpp>
#include <app/NodalView.hpp>
#include <app/ScriptPanel.hpp>
#include <app/ToolsUI.hpp>
#include <app/ScriptRepository.hpp>
#include <app/PresentationView.hpp>
#include <app/PanelDesigner.hpp>
#include <app/Theme.hpp>
#include <app/CableColors.hpp>
#include <app/TipWindow.hpp>
#include <widget/OpaqueWidget.hpp>
#include <ui/Button.hpp>
#include <ui/Icon.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuSeparator.hpp>
#include <ui/SequentialLayout.hpp>
#include <ui/Slider.hpp>
#include <ui/Style.hpp>
#include <engine/Engine.hpp>
#include <window/Window.hpp>
#include <asset.hpp>
#include <context.hpp>
#include <settings.hpp>
#include <helpers.hpp>
#include <system.hpp>
#include <patch.hpp>
#include <library.hpp>


namespace rack {
namespace app {
namespace menuBar {


struct MenuButton;
struct MenuBar;

static MenuButton* menuBarButtonAt(MenuButton* owner, math::Vec pos);
static bool isActiveMenuButton(MenuButton* owner);
static void setActiveMenuButton(MenuButton* owner);
static void clearActiveMenuButton(MenuButton* owner);
static bool switchMenuBarButton(struct MenuBarOverlay* overlay, int key);


struct MenuButton : ui::Button {
	MenuBar* menuBar = NULL;

	MenuButton() {
		box.size.y = 28.f;
	}

	void step() override {
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		float mediumW = ui::style::measureText(vg, text, 12.5f, ui::style::FONT_MEDIUM);
		float semiBoldW = ui::style::measureText(vg, text, 12.5f, ui::style::FONT_SEMIBOLD);
		box.size.x = std::max(32.f, std::max(mediumW, semiBoldW) + 20.f);
		box.size.y = 28.f;
		Widget::step();
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette p = theme::palette();
		bool hover = APP->event->hoveredWidget == this;
		bool pressed = APP->event->draggedWidget == this;
		bool active = isActiveMenuButton(this);

		if (active || hover || pressed) {
			NVGcolor bg = active ? p.accentSoft
				: (pressed ? color::lerp(p.controlHover, p.text, 0.08f) : p.controlHover);
			nvgBeginPath(args.vg);
			nvgRoundedRect(args.vg, 0.f, 0.f, box.size.x, box.size.y, 5.f);
			nvgFillColor(args.vg, bg);
			nvgFill(args.vg);
		}

		int weight = active ? ui::style::FONT_SEMIBOLD : ui::style::FONT_MEDIUM;
		NVGcolor color = (active || hover) ? p.text : color::alpha(p.text, 0.88f);
		ui::style::drawText(args.vg, text, box.size.x * 0.5f, box.size.y * 0.5f, 12.5f, weight, color,
			NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		Widget::draw(args);
	}
};


/** Full-screen overlay for a menu-bar dropdown.
While open, hovering another menu-bar button switches to its menu without clicking.
*/
struct MenuBarOverlay : ui::MenuOverlay {
	MenuButton* owner = NULL;

	~MenuBarOverlay() override {
		clearActiveMenuButton(owner);
	}

	void step() override {
		ui::MenuOverlay::step();
		if (!owner || !APP || !APP->scene)
			return;
		math::Vec mouse = APP->scene->getMousePos();
		MenuButton* hovered = menuBarButtonAt(owner, mouse);
		if (hovered && hovered != owner) {
			// Detach before deleting this overlay so we don't clear the new active button.
			owner = NULL;
			requestDelete();
			hovered->onAction(ActionEvent());
		}
	}

	bool onMenuKeySwitch(int key) override {
		return switchMenuBarButton(this, key);
	}
};


template <class TMenu = ui::Menu>
static TMenu* createBarMenu(MenuButton* owner) {
	TMenu* menu = new TMenu;
	menu->box.pos = APP->scene->mousePos;
	MenuBarOverlay* overlay = new MenuBarOverlay;
	overlay->owner = owner;
	overlay->addChild(menu);
	APP->scene->addChild(overlay);
	setActiveMenuButton(owner);
	return menu;
}


template <class T>
static T* withIcon(T* item, const std::string& icon) {
	ui::setIcon(item, icon);
	return item;
}


struct NotificationIcon : widget::Widget {
	int count = 0;

	NotificationIcon() {
		box.size = math::Vec(14.f, 14.f);
	}

	void draw(const DrawArgs& args) override {
		if (count <= 0)
			return;
		const theme::Palette p = theme::palette();
		std::string label = count > 9 ? "9+" : string::f("%d", count);
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 0.f, 0.f, box.size.x, 14.f, 7.f);
		nvgFillColor(args.vg, p.danger);
		nvgFill(args.vg);
		ui::style::drawText(args.vg, label, box.size.x * 0.5f, 7.f, 9.f, ui::style::FONT_SEMIBOLD, nvgRGB(0xff, 0xff, 0xff),
			NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	}
};


////////////////////
// File
////////////////////


struct FileButton : MenuButton {
	void onAction(const ActionEvent& e) override {
		ui::Menu* menu = createBarMenu(this);
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y + 4.f));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.file.new"), widget::getKeyCommandName(GLFW_KEY_N, RACK_MOD_CTRL), []() {
			APP->patch->loadTemplateDialog();
		}), "file-plus"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.file.open"), widget::getKeyCommandName(GLFW_KEY_O, RACK_MOD_CTRL), []() {
			APP->patch->loadDialog();
		}), "folder-open"));

		menu->addChild(withIcon(createSubmenuItem(string::translate("MenuBar.file.openRecent"), "", [](ui::Menu* menu) {
			for (const std::string& path : settings::recentPatchPaths) {
				std::string name = system::getStem(path);
				menu->addChild(createMenuItem(name, "", [=]() {
					APP->patch->loadPathDialog(path);
				}));
			}
		}, settings::recentPatchPaths.empty()), "folder-open"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.file.save"), widget::getKeyCommandName(GLFW_KEY_S, RACK_MOD_CTRL), []() {
			APP->patch->saveDialog();
		}), "save"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.file.saveAs"), widget::getKeyCommandName(GLFW_KEY_S, RACK_MOD_CTRL | GLFW_MOD_SHIFT), []() {
			APP->patch->saveAsDialog();
		}), "save-all"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.file.saveCopy"), "", []() {
			APP->patch->saveAsDialog(false);
		}), "copy"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.file.revert"), widget::getKeyCommandName(GLFW_KEY_O, RACK_MOD_CTRL | GLFW_MOD_SHIFT), []() {
			APP->patch->revertDialog();
		}, APP->patch->path == ""), "rotate-ccw"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.file.overwriteTemplate"), "", []() {
			APP->patch->saveTemplateDialog();
		}), "save"));

		menu->addChild(new ui::MenuSeparator);

		// Load selection
		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.file.importSelection"), "", [=]() {
			APP->scene->rack->loadSelectionDialog();
		}, false, true), "download"));

		menu->addChild(new ui::MenuSeparator);

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.file.quit"), widget::getKeyCommandName(GLFW_KEY_Q, RACK_MOD_CTRL), []() {
			if (scriptPanelConfirmQuit())
				APP->window->close();
		}), "log-out"));
	}
};


////////////////////
// Edit
////////////////////


struct EditButton : MenuButton {
	void onAction(const ActionEvent& e) override {
		ui::Menu* menu = createBarMenu(this);
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y + 4.f));

		struct UndoItem : ui::MenuItem {
			void step() override {
				bool canUndo = APP->history->canUndo();
				text = canUndo ? string::f(string::translate("MenuBar.edit.undoAction"), APP->history->getUndoName()) : string::translate("MenuBar.edit.undo");
				disabled = !canUndo;
				MenuItem::step();
			}
			void onAction(const ActionEvent& e) override {
				APP->history->undo();
			}
		};
		menu->addChild(withIcon(createMenuItem<UndoItem>("", widget::getKeyCommandName(GLFW_KEY_Z, RACK_MOD_CTRL)), "undo-2"));

		struct RedoItem : ui::MenuItem {
			void step() override {
				bool canRedo = APP->history->canRedo();
				text = canRedo ? string::f(string::translate("MenuBar.edit.redoAction"), APP->history->getRedoName()) : string::translate("MenuBar.edit.redo");
				disabled = !canRedo;
				MenuItem::step();
			}
			void onAction(const ActionEvent& e) override {
				APP->history->redo();
			}
		};
		menu->addChild(withIcon(createMenuItem<RedoItem>("", widget::getKeyCommandName(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT)), "redo-2"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.edit.clearCables"), "", [=]() {
			APP->patch->disconnectDialog();
		}), "unplug"));

		menu->addChild(new ui::MenuSeparator);

		APP->scene->rack->appendSelectionContextMenu(menu);

		menu->addChild(new ui::MenuSeparator);

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.edit.settings"), widget::getKeyCommandName(GLFW_KEY_COMMA, RACK_MOD_CTRL), []() {
			openSettingsWindow(0);
		}), "settings"));
	}
};


////////////////////
// View
////////////////////


struct ZoomQuantity : Quantity {
	void setValue(float value) override {
		APP->scene->rackScroll->setZoom(std::pow(2.f, value));
	}
	float getValue() override {
		return std::log2(APP->scene->rackScroll->getZoom());
	}
	float getMinValue() override {
		return std::log2(nav::minZoom(settings::navigation));
	}
	float getMaxValue() override {
		return std::log2(nav::maxZoom(settings::navigation));
	}
	float getDefaultValue() override {
		return 0.0;
	}
	float getDisplayValue() override {
		return std::round(std::pow(2.f, getValue()) * 100);
	}
	void setDisplayValue(float displayValue) override {
		setValue(std::log2(displayValue / 100));
	}
	std::string getLabel() override {
		return string::translate("MenuBar.view.zoom");
	}
	std::string getUnit() override {
		return "%";
	}
};
struct ZoomSlider : ui::Slider {
	ZoomSlider() {
		quantity = new ZoomQuantity;
	}
	~ZoomSlider() {
		delete quantity;
	}
};


struct CableOpacityQuantity : Quantity {
	void setValue(float value) override {
		settings::cableOpacity = math::clamp(value, getMinValue(), getMaxValue());
	}
	float getValue() override {
		return settings::cableOpacity;
	}
	float getDefaultValue() override {
		return 0.5;
	}
	float getDisplayValue() override {
		return getValue() * 100;
	}
	void setDisplayValue(float displayValue) override {
		setValue(displayValue / 100);
	}
	std::string getLabel() override {
		return string::translate("MenuBar.view.cableOpacity");
	}
	std::string getUnit() override {
		return "%";
	}
};
struct CableOpacitySlider : ui::Slider {
	CableOpacitySlider() {
		quantity = new CableOpacityQuantity;
	}
	~CableOpacitySlider() {
		delete quantity;
	}
};


struct CableTensionQuantity : Quantity {
	void setValue(float value) override {
		settings::cableTension = math::clamp(value, getMinValue(), getMaxValue());
	}
	float getValue() override {
		return settings::cableTension;
	}
	float getDefaultValue() override {
		return 0.5;
	}
	float getDisplayValue() override {
		return getValue() * 100;
	}
	void setDisplayValue(float displayValue) override {
		setValue(displayValue / 100);
	}
	std::string getLabel() override {
		return string::translate("MenuBar.view.cableTension");
	}
	std::string getUnit() override {
		return "%";
	}
};
struct CableTensionSlider : ui::Slider {
	CableTensionSlider() {
		quantity = new CableTensionQuantity;
	}
	~CableTensionSlider() {
		delete quantity;
	}
};


struct RackBrightnessQuantity : Quantity {
	void setValue(float value) override {
		settings::rackBrightness = math::clamp(value, getMinValue(), getMaxValue());
	}
	float getValue() override {
		return settings::rackBrightness;
	}
	float getDefaultValue() override {
		return 1.0;
	}
	float getDisplayValue() override {
		return getValue() * 100;
	}
	void setDisplayValue(float displayValue) override {
		setValue(displayValue / 100);
	}
	std::string getUnit() override {
		return "%";
	}
	std::string getLabel() override {
		return string::translate("MenuBar.view.roomBrightness");
	}
	int getDisplayPrecision() override {
		return 3;
	}
};
struct RackBrightnessSlider : ui::Slider {
	RackBrightnessSlider() {
		quantity = new RackBrightnessQuantity;
	}
	~RackBrightnessSlider() {
		delete quantity;
	}
};


struct HaloBrightnessQuantity : Quantity {
	void setValue(float value) override {
		settings::haloBrightness = math::clamp(value, getMinValue(), getMaxValue());
	}
	float getValue() override {
		return settings::haloBrightness;
	}
	float getDefaultValue() override {
		return 0.25;
	}
	float getDisplayValue() override {
		return getValue() * 100;
	}
	void setDisplayValue(float displayValue) override {
		setValue(displayValue / 100);
	}
	std::string getUnit() override {
		return "%";
	}
	std::string getLabel() override {
		return string::translate("MenuBar.view.lightBloom");
	}
	int getDisplayPrecision() override {
		return 3;
	}
};
struct HaloBrightnessSlider : ui::Slider {
	HaloBrightnessSlider() {
		quantity = new HaloBrightnessQuantity;
	}
	~HaloBrightnessSlider() {
		delete quantity;
	}
};


struct KnobScrollSensitivityQuantity : Quantity {
	void setValue(float value) override {
		value = math::clamp(value, getMinValue(), getMaxValue());
		settings::knobScrollSensitivity = std::pow(2.f, value);
	}
	float getValue() override {
		return std::log2(settings::knobScrollSensitivity);
	}
	float getMinValue() override {
		return std::log2(1e-4f);
	}
	float getMaxValue() override {
		return std::log2(1e-2f);
	}
	float getDefaultValue() override {
		return std::log2(1e-3f);
	}
	float getDisplayValue() override {
		return std::pow(2.f, getValue() - getDefaultValue());
	}
	void setDisplayValue(float displayValue) override {
		setValue(std::log2(displayValue) + getDefaultValue());
	}
	std::string getLabel() override {
		return string::translate("MenuBar.view.wheelSensitivity");
	}
	int getDisplayPrecision() override {
		return 2;
	}
};
struct KnobScrollSensitivitySlider : ui::Slider {
	KnobScrollSensitivitySlider() {
		quantity = new KnobScrollSensitivityQuantity;
	}
	~KnobScrollSensitivitySlider() {
		delete quantity;
	}
};


struct ViewButton : MenuButton {
	void onAction(const ActionEvent& e) override {
		ui::Menu* menu = createBarMenu(this);
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y + 4.f));

		menu->addChild(createMenuLabel(string::translate("MenuBar.view.window")));

		bool fullscreen = APP->window->isFullScreen();
		std::string fullscreenText = widget::getKeyCommandName(GLFW_KEY_F11, 0);
		if (fullscreen)
			fullscreenText += " " CHECKMARK_STRING;
		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.view.fullscreen"), fullscreenText, [=]() {
			APP->window->setFullScreen(!fullscreen);
		}), fullscreen ? "minimize" : "maximize"));

		menu->addChild(new ui::MenuSeparator);

		std::string viewShortcut = widget::getKeyCommandName(GLFW_KEY_V, RACK_MOD_CTRL | GLFW_MOD_SHIFT);
		menu->addChild(withIcon(createCheckMenuItem(string::translate("MenuBar.view.eurorack"), viewShortcut,
			[]() { return getNodalViewMode() == 0; },
			[]() { setNodalViewMode(0); }
		), "layout-grid"));
		menu->addChild(withIcon(createCheckMenuItem(string::translate("MenuBar.view.nodal"), viewShortcut,
			[]() { return getNodalViewMode() == 1; },
			[]() { setNodalViewMode(1); }
		), "nodes"));
		menu->addChild(withIcon(createCheckMenuItem(string::translate("MenuBar.view.split"), "",
			[]() { return getNodalViewMode() == 2; },
			[]() { setNodalViewMode(2); }
		), "rows-2"));

		std::string scriptShortcut = widget::getKeyCommandName(GLFW_KEY_J, RACK_MOD_CTRL | GLFW_MOD_SHIFT);
		menu->addChild(withIcon(createCheckMenuItem(string::translate("Script.console"), scriptShortcut,
			[]() { return scriptPanelIsVisible(); },
			[]() { scriptPanelToggle(); }
		), "terminal"));

		menu->addChild(withIcon(createCheckMenuItem(string::translate("Presentation.mode"), widget::getKeyCommandName(GLFW_KEY_F5),
			[]() { return presentationIsActive(); },
			[]() { presentationToggle(); }
		), "presentation"));

		menu->addChild(withIcon(createCheckMenuItem(string::translate("Designer.title"), widget::getKeyCommandName(GLFW_KEY_F6),
			[]() { return panelDesignerIsActive(); },
			[]() {
				if (panelDesignerIsActive())
					panelDesignerClose();
				else {
					presentationSetActive(false);
					panelDesignerOpen(true, 0);
				}
			}
		), "pencil"));

		std::string commandPaletteShortcut = widget::getKeyCommandName(GLFW_KEY_P, RACK_MOD_CTRL | GLFW_MOD_SHIFT);
		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.view.commandPalette"), commandPaletteShortcut, []() {
			toolLauncherOpen();
		}), "search"));

		menu->addChild(new ui::MenuSeparator);

		ZoomSlider* zoomSlider = new ZoomSlider;
		zoomSlider->box.size.x = 250.0;
		menu->addChild(zoomSlider);

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.view.zoomFit"), widget::getKeyCommandName(GLFW_KEY_F4, 0), [=]() {
			if (getNodalViewMode() != 0)
				nodalViewZoomFit();
			else
				APP->scene->rackScroll->zoomToModules();
		}), "scan"));

		// Cable colors
		menu->addChild(createSubmenuItem(string::translate("MenuBar.view.cableColors"), "", [](ui::Menu* menu) {
			appendCableColorQuickMenu(menu);
		}, false));
	}
};


struct ToolsButton : MenuButton {
	void onAction(const ActionEvent& e) override {
		ui::Menu* menu = createBarMenu(this);
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y + 4.f));

		std::string manageShortcut = widget::getKeyCommandName(GLFW_KEY_T, RACK_MOD_CTRL | GLFW_MOD_SHIFT);
		menu->addChild(withIcon(createMenuItem(string::translate("Tools.menu.manage"), manageShortcut, []() {
			toolsManagerOpen(0);
		}), "boxes"));

		menu->addChild(withIcon(createMenuItem(string::translate("Tools.sidebar.patch"), "", []() {
			toolsManagerOpen(2);
		}), "workflow"));

		menu->addChild(new ui::MenuSeparator);

		std::vector<toolsui::ToolSummary> all = toolsui::listTools();
		std::vector<std::string> favorites;
		for (const toolsui::ToolSummary& t : all) {
			if (!t.builtin && t.favorite)
				favorites.push_back(t.name);
		}
		std::sort(favorites.begin(), favorites.end());
		menu->addChild(withIcon(createSubmenuItem(string::translate("Tools.menu.favorites"), "", [favorites](ui::Menu* menu) {
			if (favorites.empty()) {
				menu->addChild(createMenuLabel(string::translate("Tools.menu.noFavorites")));
				return;
			}
			for (int i = 0; i < (int) favorites.size(); i++) {
				std::string right = i < 9 ? widget::getKeyCommandName(GLFW_KEY_1 + i, RACK_MOD_CTRL | GLFW_MOD_ALT) : "";
				menu->addChild(createMenuItem(favorites[i], right, [i]() {
					toolRunFavorite(i);
				}));
			}
		}), "star"));

		std::vector<std::string> recent = toolsui::recentTools();
		std::vector<std::string> existingRecent;
		for (const std::string& name : recent) {
			for (const toolsui::ToolSummary& t : all) {
				if (!t.builtin && t.name == name) {
					existingRecent.push_back(name);
					break;
				}
			}
			if (existingRecent.size() >= 8)
				break;
		}
		menu->addChild(withIcon(createSubmenuItem(string::translate("Tools.menu.recent"), "", [existingRecent](ui::Menu* menu) {
			if (existingRecent.empty()) {
				menu->addChild(createMenuLabel(string::translate("Tools.menu.noRecent")));
				return;
			}
			for (const std::string& name : existingRecent) {
				menu->addChild(createMenuItem(name, "", [name]() {
					toolRunByName(name, false);
				}));
			}
		}), "rotate-ccw"));

		menu->addChild(new ui::MenuSeparator);

		menu->addChild(withIcon(createMenuItem(string::translate("Script.toolsNew"), "", []() {
			scriptPanelNewTool();
		}), "file-plus"));

		menu->addChild(withIcon(createMenuItem(string::translate("Script.toolsImport"), "", []() {
			toolsImportDialog();
		}), "download"));

		menu->addChild(withIcon(createMenuItem(string::translate("Tools.action.browseExamples"), "", []() {
			toolsManagerOpen(1);
		}), "file-text"));

		menu->addChild(withIcon(createMenuItem(string::translate("Tools.menu.folder"), "", []() {
			system::openDirectory(scriptrepo::userDir());
		}), "folder-open"));
	}
};


////////////////////
// Engine
////////////////////


struct SampleRateItem : ui::MenuItem {
	void step() override {
		text = string::translate("MenuBar.engine.sampleRate");
		std::string value;
		if (settings::sampleRate == 0) {
			float sampleRate = APP->engine->getSampleRate();
			value = string::translate("MenuBar.engine.sampleRate.auto") + string::f(" (%g kHz)", sampleRate / 1000.f);
		}
		else {
			value = string::f("%g kHz", settings::sampleRate / 1000.f);
		}
		rightText = value + "  " + RIGHT_ARROW;
		MenuItem::step();
	}

	ui::Menu* createChildMenu() override {
		ui::Menu* menu = new ui::Menu;

		// Auto sample rate
		std::string rightText;
		if (settings::sampleRate == 0) {
			float sampleRate = APP->engine->getSampleRate();
			rightText += string::f("(%g kHz) ", sampleRate / 1000.f);
		}
		menu->addChild(createCheckMenuItem(string::translate("MenuBar.engine.sampleRate.auto"), rightText,
			[=]() {return settings::sampleRate == 0;},
			[=]() {settings::sampleRate = 0;}
		));

		// Power-of-2 oversample times 44.1kHz or 48kHz
		for (int i = -2; i <= 4; i++) {
			for (int j = 0; j < 2; j++) {
				float oversample = std::pow(2.f, i);
				float sampleRate = (j == 0) ? 44100.f : 48000.f;
				sampleRate *= oversample;

				std::string text = string::f("%g kHz", sampleRate / 1000.f);
				std::string rightText;
				if (oversample > 1.f) {
					rightText += string::f("(%.0fx)", oversample);
				}
				else if (oversample < 1.f) {
					rightText += string::f("(1/%.0fx)", 1.f / oversample);
				}
				menu->addChild(createCheckMenuItem(text, rightText,
					[=]() {return settings::sampleRate == sampleRate;},
					[=]() {settings::sampleRate = sampleRate;}
				));
			}
		}
		return menu;
	}
};


struct EngineButton : MenuButton {
	void onAction(const ActionEvent& e) override {
		ui::Menu* menu = createBarMenu(this);
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y + 4.f));

		SampleRateItem* sampleRate = new SampleRateItem;
		ui::setIcon(sampleRate, "sliders-horizontal");
		menu->addChild(sampleRate);

		std::string cpuMeterText = widget::getKeyCommandName(GLFW_KEY_F3, 0);
		if (settings::cpuMeter)
			cpuMeterText += " " CHECKMARK_STRING;
		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.engine.cpuMeter"), cpuMeterText, [=]() {
			settings::cpuMeter ^= true;
		}), "cpu"));

		menu->addChild(new ui::MenuSeparator);

		menu->addChild(withIcon(createMenuItem(string::translate("Settings.engine"), "", []() {
			openSettingsWindow(3);
		}), "settings"));
	}
};


////////////////////
// Help
////////////////////


struct LibraryUpdatesItem : ui::MenuItem {
	void step() override {
		int pendingCount = 0;
		int downloadedCount = 0;
		for (const library::UpdateInfo& update : library::getUpdates()) {
			if (update.downloaded)
				downloadedCount++;
			else if (update.minRackVersion.empty())
				pendingCount++;
		}
		bool syncing = library::isSyncing();
		bool hasState = pendingCount > 0 || downloadedCount > 0 || syncing;
		if (hasState) {
			text = string::translate("MenuBar.help.libraryUpdates");
			std::string status;
			if (syncing) {
				status = string::translate("MenuBar.library.updating");
			}
			else if (pendingCount == 1) {
				status = string::translate("Settings.library.statusUpdatesOne");
			}
			else if (pendingCount > 1) {
				status = string::f(string::translate("Settings.library.statusUpdatesMany"), pendingCount);
			}
			if (downloadedCount > 0) {
				if (!status.empty())
					status += "  ·  ";
				status += string::translate("Settings.library.downloaded");
			}
			rightText = status;
		}
		else {
			text = string::translate("MenuBar.help.checkLibraryUpdates");
			rightText = "";
		}
		MenuItem::step();
	}

	void onAction(const ActionEvent& e) override {
		openSettingsWindow(5);
		e.consume(this);
	}
};

struct HelpButton : MenuButton {
	NotificationIcon* notification;

	HelpButton() {
		notification = new NotificationIcon;
		addChild(notification);
	}

	void onAction(const ActionEvent& e) override {
		ui::Menu* menu = createBarMenu(this);
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y + 4.f));

		menu->addChild(createMenuLabel(string::translate("MenuBar.help.resources")));

		menu->addChild(withIcon(createSubmenuItem(string::translate("MenuBar.help.language"), "", [=](ui::Menu* menu) {
			appendLanguageMenu(menu);
		}), "globe"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.help.tips"), "", [=]() {
			APP->scene->addChild(tipWindowCreate());
		}), "circle-help"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.help.manual"), widget::getKeyCommandName(GLFW_KEY_F1, 0), [=]() {
			system::openBrowser("https://vcvrack.com/manual");
		}), "book-open"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.help.support"), "", [=]() {
			system::openBrowser("https://vcvrack.com/support");
		}), "message-circle"));

		menu->addChild(withIcon(createMenuItem("VCVRack.com", "", [=]() {
			system::openBrowser("https://vcvrack.com/");
		}), "external-link"));

		menu->addChild(new ui::MenuSeparator);

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.help.userFolder"), "", [=]() {
			system::openDirectory(asset::user(""));
		}), "folder-open"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.help.changelog"), "", [=]() {
			system::openBrowser("https://github.com/VCVRack/Rack/blob/v2/CHANGELOG.md");
		}), "file-text"));

		menu->addChild(withIcon(createMenuItem(string::translate("MenuBar.help.licenses"), "", [=]() {
			system::openBrowser(asset::system("res/THIRD_PARTY_NOTICES.txt"));
		}), "book-open"));

		menu->addChild(new ui::MenuSeparator);
		menu->addChild(createMenuLabel(string::translate("MenuBar.help.updates")));

		LibraryUpdatesItem* libraryUpdatesItem = new LibraryUpdatesItem;
		ui::setIcon(libraryUpdatesItem, "library");
		menu->addChild(libraryUpdatesItem);

		if (library::isAppUpdateAvailable()) {
			std::string appDownloadUrl = library::getAppDownloadUrl();
			menu->addChild(withIcon(createMenuItem(string::f(string::translate("MenuBar.help.update"), APP_NAME), APP_VERSION + " → " + library::getAppVersion(), [=]() {
				system::openBrowser(appDownloadUrl);
			}), "download"));
		}
		else if (!settings::autoCheckUpdates && !settings::devMode) {
			menu->addChild(withIcon(createMenuItem(string::f(string::translate("MenuBar.help.checkUpdate"), APP_NAME), "", []() {
				std::thread t([]() {
					library::checkAppUpdate();
				});
				t.detach();
			}, false, true), "refresh-cw"));
		}
	}

	void step() override {
		int attention = 0;
		for (const library::UpdateInfo& update : library::getUpdates()) {
			if (update.downloaded || update.minRackVersion.empty())
				attention++;
		}
		if (library::isAppUpdateAvailable())
			attention++;
		notification->count = attention;
		notification->box.size = math::Vec(attention > 9 ? 20.f : 14.f, 14.f);
		notification->visible = attention > 0;
		MenuButton::step();
		notification->box.pos = math::Vec(box.size.x - notification->box.size.x, 0.f);
	}
};


////////////////////
// MenuBar
////////////////////


struct InfoLabel : widget::Widget {
	std::string text;
	int frameCount = 0;
	double frameDurationTotal = 0.0;
	double frameDurationAvg = NAN;

	void step() override {
		// Compute frame rate
		double frameDuration = APP->window->getLastFrameDuration();
		if (std::isfinite(frameDuration)) {
			frameDurationTotal += frameDuration;
			frameCount++;
		}
		if (frameDurationTotal >= 1.0) {
			frameDurationAvg = frameDurationTotal / frameCount;
			frameDurationTotal = 0.0;
			frameCount = 0;
		}

		text = "";

		if (box.size.x >= 460) {
			double fps = std::isfinite(frameDurationAvg) ? 1.0 / frameDurationAvg : 0.0;
			double meterAverage = APP->engine->getMeterAverage();
			double meterMax = APP->engine->getMeterMax();
			text += string::f(string::translate("MenuBar.infoLabel"), fps, meterAverage * 100, meterMax * 100);
			text += "     ";
		}

		text += APP_NAME + " " + APP_EDITION_NAME + " " + APP_VERSION + " " + APP_OS_NAME + " " + APP_CPU_NAME;

		Widget::step();
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette p = theme::palette();
		std::string display = ui::style::ellipsize(args.vg, text, 11.f, ui::style::FONT_REGULAR, box.size.x);
		ui::style::drawText(args.vg, display, box.size.x, box.size.y * 0.5f, 11.f, ui::style::FONT_REGULAR, p.muted,
			NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		Widget::draw(args);
	}
};


struct Footer : widget::OpaqueWidget {
	InfoLabel* infoLabel;

	Footer() {
		box.size.y = 28.f;
		infoLabel = new InfoLabel;
		addChild(infoLabel);
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette p = theme::palette();
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(args.vg, p.panel);
		nvgFill(args.vg);
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, 0.f, 0.5f);
		nvgLineTo(args.vg, box.size.x, 0.5f);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, p.separator);
		nvgStroke(args.vg);
		Widget::draw(args);
	}

	void step() override {
		infoLabel->box.pos = math::Vec(0.f, 0.f);
		infoLabel->box.size = math::Vec(box.size.x - 12.f, box.size.y);
		Widget::step();
	}
};


struct MenuBar : widget::OpaqueWidget {
	MenuButton* activeButton = NULL;
	std::vector<MenuButton*> buttons;

	MenuBar() {
		box.size.y = 36.f;

		ui::SequentialLayout* layout = new ui::SequentialLayout;
		layout->margin = math::Vec(8.f, 4.f);
		layout->spacing = math::Vec(2.f, 0.f);
		addChild(layout);

		auto addButton = [&](MenuButton* button, const char* labelKey) {
			button->text = string::translate(labelKey);
			button->menuBar = this;
			buttons.push_back(button);
			layout->addChild(button);
		};

		addButton(new FileButton, "MenuBar.file");
		addButton(new EditButton, "MenuBar.edit");
		addButton(new ViewButton, "MenuBar.view");
		addButton(new ToolsButton, "MenuBar.tools");
		addButton(new EngineButton, "MenuBar.engine");
		addButton(new HelpButton, "MenuBar.help");
	}

	MenuButton* buttonAt(math::Vec pos) {
		for (MenuButton* button : buttons) {
			if (!button || !button->isVisible())
				continue;
			math::Rect r(button->getAbsoluteOffset(math::Vec(0, 0)), button->box.size);
			if (r.contains(pos))
				return button;
		}
		return NULL;
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette p = theme::palette();
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		nvgFillColor(args.vg, p.panel);
		nvgFill(args.vg);
		nvgBeginPath(args.vg);
		nvgMoveTo(args.vg, 0.f, box.size.y - 0.5f);
		nvgLineTo(args.vg, box.size.x, box.size.y - 0.5f);
		nvgStrokeWidth(args.vg, 1.f);
		nvgStrokeColor(args.vg, p.separator);
		nvgStroke(args.vg);

		Widget::draw(args);
	}

};


static MenuButton* menuBarButtonAt(MenuButton* owner, math::Vec pos) {
	if (!owner || !owner->menuBar)
		return NULL;
	return owner->menuBar->buttonAt(pos);
}


static bool isActiveMenuButton(MenuButton* owner) {
	return owner && owner->menuBar && owner->menuBar->activeButton == owner;
}


static void setActiveMenuButton(MenuButton* owner) {
	if (owner && owner->menuBar)
		owner->menuBar->activeButton = owner;
}


static void clearActiveMenuButton(MenuButton* owner) {
	if (owner && owner->menuBar && owner->menuBar->activeButton == owner)
		owner->menuBar->activeButton = NULL;
}


static bool switchMenuBarButton(MenuBarOverlay* overlay, int key) {
	if (!overlay || !overlay->owner || !overlay->owner->menuBar)
		return false;
	MenuBar* menuBar = overlay->owner->menuBar;
	int count = (int) menuBar->buttons.size();
	if (count <= 0)
		return false;
	int current = -1;
	for (int i = 0; i < count; i++) {
		if (menuBar->buttons[i] == overlay->owner) {
			current = i;
			break;
		}
	}
	if (current < 0)
		return false;
	int delta = key == GLFW_KEY_RIGHT ? 1 : -1;
	int next = (current + delta + count) % count;
	MenuButton* target = menuBar->buttons[next];
	if (!target || target == overlay->owner)
		return false;
	overlay->owner = NULL;
	overlay->requestDelete();
	widget::Widget::ActionEvent e;
	target->onAction(e);
	return true;
}


bool menuBarHandleKey(widget::Widget* menuBarWidget, int key, int mods) {
	MenuBar* menuBar = dynamic_cast<MenuBar*>(menuBarWidget);
	if (!menuBar || !APP || !APP->scene)
		return false;

	// Don't steal keys while any modal overlay is open.
	for (widget::Widget* child : APP->scene->children) {
		ui::MenuOverlay* overlay = dynamic_cast<ui::MenuOverlay*>(child);
		if (overlay && overlay->isModal() && child->isVisible() && !child->requestedDelete)
			return false;
	}

	int index = -1;
	if (key == GLFW_KEY_F10 && mods == 0) {
		index = 0;
	}
	else if ((mods & GLFW_MOD_ALT) && !(mods & (GLFW_MOD_CONTROL | GLFW_MOD_SUPER | GLFW_MOD_SHIFT))) {
		switch (key) {
			case GLFW_KEY_F: index = 0; break;
			case GLFW_KEY_E: index = 1; break;
			case GLFW_KEY_V: index = 2; break;
			case GLFW_KEY_N: index = 3; break;
			case GLFW_KEY_H: index = 4; break;
			default: break;
		}
	}
	if (index < 0 || index >= (int) menuBar->buttons.size())
		return false;
	MenuButton* button = menuBar->buttons[index];
	if (!button || !button->isVisible())
		return false;
	widget::Widget::ActionEvent e;
	button->onAction(e);
	return true;
}


} // namespace menuBar


bool menuBarHandleKey(widget::Widget* menuBar, int key, int mods) {
	return menuBar::menuBarHandleKey(menuBar, key, mods);
}


widget::Widget* createMenuBar() {
	menuBar::MenuBar* menuBar = new menuBar::MenuBar;
	return menuBar;
}


widget::Widget* createFooter() {
	menuBar::Footer* footer = new menuBar::Footer;
	return footer;
}


void appendLanguageMenu(ui::Menu* menu) {
	for (const std::string& language : string::getLanguages()) {
		menu->addChild(createCheckMenuItem(string::translate("language", language), "", [=]() {
			return settings::language == language;
		}, [=]() {
			if (settings::language == language)
				return;
			std::string oldLang = settings::language;
			settings::language = language;
			// Request restart
			std::string msg = string::f(string::translate("MenuBar.help.language.restart"), string::translate("language"));
			if (osdialog_message(OSDIALOG_INFO, OSDIALOG_OK_CANCEL, msg.c_str())) {
				APP->window->close();
				settings::restart = true;
			}
			else {
				settings::language = oldLang;
			}
		}));
	}
}


} // namespace app
} // namespace rack
