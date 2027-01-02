#include <app/Navigation.hpp>
#include "NavigationStore.hpp"
#include <thread>
#include <cmath>
#include <utility>
#include <algorithm>

#include <osdialog.h>

#include <app/MenuBar.hpp>
#include <app/Commands.hpp>
#include <app/SettingsWindow.hpp>
#include <app/NodalView.hpp>
#include <app/ScriptPanel.hpp>
#include <app/MonadPanel.hpp>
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
// Menu command builders
////////////////////


using commands::Command;
using commands::MenuSink;
using commands::Submenu;

static ui::Slider* createZoomSlider();

static std::string shortcutText(int key, int mods) {
	return widget::getKeyCommandName(key, mods);
}

static Command makeMenuItem(const char* id, const char* titleKey, const char* icon, std::string shortcut, std::function<void()> run) {
	Command command = commands::makeCommand(id, string::translate(titleKey), std::move(run));
	if (icon && *icon)
		command.icon = icon;
	command.shortcut = std::move(shortcut);
	return command;
}


static void buildFileMenu(MenuSink& menu) {
	{
		Command cmd = makeMenuItem("file.new", "MenuBar.file.new", "file-plus", shortcutText(GLFW_KEY_N, RACK_MOD_CTRL), []() {
			APP->patch->loadTemplateDialog();
		});
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("file.open", "MenuBar.file.open", "folder-open", shortcutText(GLFW_KEY_O, RACK_MOD_CTRL), []() {
			APP->patch->loadDialog();
		});
		menu.addCommand(cmd);
	}
	{
		Submenu submenu;
		submenu.title = string::translate("MenuBar.file.openRecent");
		submenu.icon = "folder-open";
		submenu.enabled = []() { return !settings::recentPatchPaths.empty(); };
		menu.addSubmenu(submenu, [](MenuSink& sub) {
			int index = 0;
			for (const std::string& path : settings::recentPatchPaths) {
				std::string pathCopy = path;
				Command cmd = commands::makeCommand("file.recent." + std::to_string(index), system::getStem(pathCopy), [pathCopy]() {
					APP->patch->loadPathDialog(pathCopy);
				});
				cmd.detail = pathCopy;
				sub.addCommand(cmd);
				index++;
			}
		});
	}
	{
		Command cmd = makeMenuItem("file.save", "MenuBar.file.save", "save", shortcutText(GLFW_KEY_S, RACK_MOD_CTRL), []() {
			APP->patch->saveDialog();
		});
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("file.saveAs", "MenuBar.file.saveAs", "save-all", shortcutText(GLFW_KEY_S, RACK_MOD_CTRL | GLFW_MOD_SHIFT), []() {
			APP->patch->saveAsDialog();
		});
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("file.saveCopy", "MenuBar.file.saveCopy", "copy", "", []() {
			APP->patch->saveAsDialog(false);
		});
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("file.revert", "MenuBar.file.revert", "rotate-ccw", shortcutText(GLFW_KEY_O, RACK_MOD_CTRL | GLFW_MOD_SHIFT), []() {
			APP->patch->revertDialog();
		});
		cmd.enabled = []() { return APP && APP->patch && !APP->patch->path.empty(); };
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("file.overwriteTemplate", "MenuBar.file.overwriteTemplate", "save", "", []() {
			APP->patch->saveTemplateDialog();
		});
		menu.addCommand(cmd);
	}
	menu.addSeparator();
	{
		Command cmd = makeMenuItem("file.importSelection", "MenuBar.file.importSelection", "download", "", []() {
			APP->scene->rack->loadSelectionDialog();
		});
		cmd.alwaysConsume = true;
		menu.addCommand(cmd);
	}
	menu.addSeparator();
	{
		Command cmd = makeMenuItem("file.quit", "MenuBar.file.quit", "log-out", shortcutText(GLFW_KEY_Q, RACK_MOD_CTRL), []() {
			if (scriptPanelConfirmQuit())
				APP->window->close();
		});
		menu.addCommand(cmd);
	}
}


static void buildEditMenu(MenuSink& menu) {
	{
		Command cmd = makeMenuItem("edit.undo", "MenuBar.edit.undo", "undo-2", shortcutText(GLFW_KEY_Z, RACK_MOD_CTRL), []() {
			if (APP && APP->history)
				APP->history->undo();
		});
		cmd.dynamicTitle = []() {
			return (APP && APP->history && APP->history->canUndo())
				? string::f(string::translate("MenuBar.edit.undoAction"), APP->history->getUndoName())
				: string::translate("MenuBar.edit.undo");
		};
		cmd.enabled = []() { return APP && APP->history && APP->history->canUndo(); };
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("edit.redo", "MenuBar.edit.redo", "redo-2", shortcutText(GLFW_KEY_Z, RACK_MOD_CTRL | GLFW_MOD_SHIFT), []() {
			if (APP && APP->history)
				APP->history->redo();
		});
		cmd.dynamicTitle = []() {
			return (APP && APP->history && APP->history->canRedo())
				? string::f(string::translate("MenuBar.edit.redoAction"), APP->history->getRedoName())
				: string::translate("MenuBar.edit.redo");
		};
		cmd.enabled = []() { return APP && APP->history && APP->history->canRedo(); };
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("edit.clearCables", "MenuBar.edit.clearCables", "unplug", "", []() {
			APP->patch->disconnectDialog();
		});
		menu.addCommand(cmd);
	}
	menu.addSeparator();
	if (APP && APP->scene && APP->scene->rack)
		APP->scene->rack->appendSelectionMenu(menu);
	menu.addSeparator();
	{
		Command cmd = makeMenuItem("edit.settings", "MenuBar.edit.settings", "settings", shortcutText(GLFW_KEY_COMMA, RACK_MOD_CTRL), []() {
			openSettingsWindow(0);
		});
		cmd.detail = string::translate("Tools.cmd.settingsDetail");
		menu.addCommand(cmd);
	}
}


static void buildViewMenu(MenuSink& menu) {
	menu.addLabel(string::translate("MenuBar.view.window"));
	{
		Command cmd = makeMenuItem("view.fullscreen", "MenuBar.view.fullscreen", "maximize", shortcutText(GLFW_KEY_F11, 0), []() {
			if (APP && APP->window)
				APP->window->setFullScreen(!APP->window->isFullScreen());
		});
		cmd.checkable = true;
		cmd.checked = []() { return APP && APP->window && APP->window->isFullScreen(); };
		cmd.dynamicIcon = []() {
			return (APP && APP->window && APP->window->isFullScreen()) ? "minimize" : "maximize";
		};
		menu.addCommand(cmd);
	}
	menu.addSeparator();
	{
		std::string viewShortcut = shortcutText(GLFW_KEY_V, RACK_MOD_CTRL | GLFW_MOD_SHIFT);
		Command cmd = makeMenuItem("view.eurorack", "MenuBar.view.eurorack", "layout-grid", viewShortcut, []() {
			setNodalViewMode(0);
		});
		cmd.checkable = true;
		cmd.checked = []() { return getNodalViewMode() == 0; };
		menu.addCommand(cmd);
	}
	{
		std::string viewShortcut = shortcutText(GLFW_KEY_V, RACK_MOD_CTRL | GLFW_MOD_SHIFT);
		Command cmd = makeMenuItem("view.nodal", "MenuBar.view.nodal", "nodes", viewShortcut, []() {
			setNodalViewMode(1);
		});
		cmd.checkable = true;
		cmd.checked = []() { return getNodalViewMode() == 1; };
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("view.split", "MenuBar.view.split", "rows-2", "", []() {
			setNodalViewMode(2);
		});
		cmd.checkable = true;
		cmd.checked = []() { return getNodalViewMode() == 2; };
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("view.scripting", "Script.console", "terminal", shortcutText(GLFW_KEY_J, RACK_MOD_CTRL | GLFW_MOD_SHIFT), []() {
			scriptPanelToggle();
		});
		cmd.checkable = true;
		cmd.checked = []() { return scriptPanelIsVisible(); };
		cmd.detail = string::translate("Tools.cmd.consoleDetail");
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("view.monads", "MenuBar.view.monads", "sliders-horizontal", shortcutText(GLFW_KEY_M, RACK_MOD_CTRL | GLFW_MOD_SHIFT), []() {
			monadPanelToggle();
		});
		cmd.checkable = true;
		cmd.checked = []() { return monadPanelIsVisible(); };
		cmd.detail = string::translate("MenuBar.view.monadsDetail");
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("view.monadBadges", "MenuBar.view.monadBadges", "tags", "", []() {
			settings::monadBadgesAlways = !settings::monadBadgesAlways;
			settings::save();
		});
		cmd.checkable = true;
		cmd.checked = []() { return settings::monadBadgesAlways; };
		cmd.detail = string::translate("MenuBar.view.monadBadgesDetail");
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("view.presentation", "Presentation.mode", "presentation", shortcutText(GLFW_KEY_F5, 0), []() {
			presentationToggle();
		});
		cmd.checkable = true;
		cmd.checked = []() { return presentationIsActive(); };
		cmd.detail = string::translate("Tools.cmd.presentationDetail");
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("view.panelDesigner", "Designer.title", "pencil", shortcutText(GLFW_KEY_F6, 0), []() {
			if (panelDesignerIsActive())
				panelDesignerClose();
			else {
				presentationSetActive(false);
				panelDesignerOpen(true, 0);
			}
		});
		cmd.checkable = true;
		cmd.checked = []() { return panelDesignerIsActive(); };
		cmd.detail = string::translate("Tools.cmd.designerDetail");
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("view.commandPalette", "MenuBar.view.commandPalette", "search", shortcutText(GLFW_KEY_P, RACK_MOD_CTRL | GLFW_MOD_SHIFT), []() {
			toolLauncherOpen();
		});
		menu.addCommand(cmd);
	}
	menu.addSeparator();
	menu.addCustom([](ui::Menu* menu) {
		menu->addChild(createZoomSlider());
	});
	{
		Command cmd = makeMenuItem("view.zoomFit", "MenuBar.view.zoomFit", "scan", shortcutText(GLFW_KEY_F4, 0), []() {
			if (getNodalViewMode() != 0)
				nodalViewZoomFit();
			else
				APP->scene->rackScroll->zoomToModules();
		});
		menu.addCommand(cmd);
	}
	{
		Submenu submenu;
		submenu.title = string::translate("MenuBar.view.cableColors");
		menu.addSubmenu(submenu, [](MenuSink& sub) {
			appendCableColorMenu(sub);
		});
	}
}


static void buildToolsMenu(MenuSink& menu) {
	{
		Command cmd = makeMenuItem("tools.manage", "Tools.menu.manage", "boxes", shortcutText(GLFW_KEY_T, RACK_MOD_CTRL | GLFW_MOD_SHIFT), []() {
			toolsManagerOpen(0);
		});
		cmd.detail = string::translate("Tools.cmd.manageDetail");
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("tools.patch", "Tools.sidebar.patch", "workflow", "", []() {
			toolsManagerOpen(2);
		});
		cmd.detail = string::translate("Tools.cmd.patchDetail");
		menu.addCommand(cmd);
	}
	menu.addSeparator();

	std::vector<toolsui::ToolSummary> all = toolsui::listTools();
	std::vector<std::string> favorites;
	for (const toolsui::ToolSummary& t : all) {
		if (!t.builtin && t.favorite)
			favorites.push_back(t.name);
	}
	std::sort(favorites.begin(), favorites.end());
	{
		Submenu submenu;
		submenu.title = string::translate("Tools.menu.favorites");
		submenu.icon = "star";
		menu.addSubmenu(submenu, [favorites](MenuSink& sub) {
			if (favorites.empty()) {
				sub.addLabel(string::translate("Tools.menu.noFavorites"));
				return;
			}
			for (int i = 0; i < (int) favorites.size(); i++) {
				Command cmd = commands::makeCommand("tools.favorite." + favorites[i], favorites[i], [i]() {
					toolRunFavorite(i);
				});
				if (i < 9)
					cmd.shortcut = widget::getKeyCommandName(GLFW_KEY_1 + i, RACK_MOD_CTRL | GLFW_MOD_ALT);
				sub.addCommand(cmd);
			}
		});
	}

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
	{
		Submenu submenu;
		submenu.title = string::translate("Tools.menu.recent");
		submenu.icon = "rotate-ccw";
		menu.addSubmenu(submenu, [existingRecent](MenuSink& sub) {
			if (existingRecent.empty()) {
				sub.addLabel(string::translate("Tools.menu.noRecent"));
				return;
			}
			for (const std::string& name : existingRecent) {
				std::string nameCopy = name;
				Command cmd = commands::makeCommand("tools.recent." + nameCopy, nameCopy, [nameCopy]() {
					toolRunByName(nameCopy, false);
				});
				sub.addCommand(cmd);
			}
		});
	}
	menu.addSeparator();
	{
		Command cmd = makeMenuItem("tools.new", "Script.toolsNew", "file-plus", "", []() {
			scriptPanelNewTool();
		});
		cmd.detail = string::translate("Tools.cmd.newDetail");
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("tools.import", "Script.toolsImport", "download", "", []() {
			toolsImportDialog();
		});
		cmd.detail = string::translate("Tools.cmd.importDetail");
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("tools.examples", "Tools.action.browseExamples", "file-text", "", []() {
			toolsManagerOpen(1);
		});
		cmd.detail = string::translate("Tools.cmd.examplesDetail");
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("tools.folder", "Tools.menu.folder", "folder-open", "", []() {
			system::openDirectory(scriptrepo::userDir());
		});
		cmd.detail = string::translate("Tools.cmd.folderDetail");
		menu.addCommand(cmd);
	}
}


static void buildEngineMenu(MenuSink& menu) {
	{
		Submenu submenu;
		submenu.title = string::translate("MenuBar.engine.sampleRate");
		submenu.icon = "sliders-horizontal";
		submenu.dynamicRightText = []() {
			if (!APP || !APP->engine)
				return std::string();
			if (settings::sampleRate == 0) {
				float sampleRate = APP->engine->getSampleRate();
				return string::f("%g kHz", sampleRate / 1000.f);
			}
			return string::f("%g kHz", settings::sampleRate / 1000.f);
		};
		menu.addSubmenu(submenu, [](MenuSink& sub) {
			{
				Command cmd = commands::makeCommand("engine.sampleRate.auto", string::translate("MenuBar.engine.sampleRate.auto"), []() {
					settings::sampleRate = 0;
				});
				cmd.checkable = true;
				cmd.checked = []() { return settings::sampleRate == 0; };
				sub.addCommand(cmd);
			}
			for (int i = -2; i <= 4; i++) {
				for (int j = 0; j < 2; j++) {
					float oversample = std::pow(2.f, i);
					float sampleRate = (j == 0) ? 44100.f : 48000.f;
					sampleRate *= oversample;
					std::string text = string::f("%g kHz", sampleRate / 1000.f);
					std::string right;
					if (oversample > 1.f)
						right = string::f("(%.0fx)", oversample);
					else if (oversample < 1.f)
						right = string::f("(1/%.0fx)", 1.f / oversample);
					Command cmd = commands::makeCommand("engine.sampleRate." + std::to_string((int) std::lround(sampleRate)), text, [=]() {
						settings::sampleRate = sampleRate;
					});
					cmd.shortcut = right;
					cmd.checkable = true;
					cmd.checked = [=]() { return settings::sampleRate == sampleRate; };
					sub.addCommand(cmd);
				}
			}
		});
	}
	{
		Command cmd = makeMenuItem("engine.cpuMeter", "MenuBar.engine.cpuMeter", "cpu", shortcutText(GLFW_KEY_F3, 0), []() {
			settings::cpuMeter ^= true;
		});
		cmd.checkable = true;
		cmd.checked = []() { return settings::cpuMeter; };
		menu.addCommand(cmd);
	}
	menu.addSeparator();
	{
		Command cmd = makeMenuItem("engine.settings", "Settings.engine", "settings", "", []() {
			openSettingsWindow(3);
		});
		menu.addCommand(cmd);
	}
}


static void libraryUpdatesPresentation(std::string* titleOut, std::string* rightOut) {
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
	std::string title;
	std::string right;
	if (hasState) {
		title = string::translate("MenuBar.help.libraryUpdates");
		if (syncing) {
			right = string::translate("MenuBar.library.updating");
		}
		else if (pendingCount == 1) {
			right = string::translate("Settings.library.statusUpdatesOne");
		}
		else if (pendingCount > 1) {
			right = string::f(string::translate("Settings.library.statusUpdatesMany"), pendingCount);
		}
		if (downloadedCount > 0) {
			if (!right.empty())
				right += "  ·  ";
			right += string::translate("Settings.library.downloaded");
		}
	}
	else {
		title = string::translate("MenuBar.help.checkLibraryUpdates");
	}
	if (titleOut)
		*titleOut = title;
	if (rightOut)
		*rightOut = right;
}


static void buildHelpMenu(MenuSink& menu) {
	menu.addLabel(string::translate("MenuBar.help.resources"));
	{
		Submenu submenu;
		submenu.title = string::translate("MenuBar.help.language");
		submenu.icon = "globe";
		menu.addSubmenu(submenu, [](MenuSink& sub) {
			appendLanguageMenu(sub);
		});
	}
	{
		Command cmd = makeMenuItem("help.tips", "MenuBar.help.tips", "circle-help", "", []() {
			APP->scene->addChild(tipWindowCreate());
		});
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("help.manual", "MenuBar.help.manual", "book-open", shortcutText(GLFW_KEY_F1, 0), []() {
			system::openBrowser("https://vcvrack.com/manual");
		});
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("help.support", "MenuBar.help.support", "message-circle", "", []() {
			system::openBrowser("https://vcvrack.com/support");
		});
		menu.addCommand(cmd);
	}
	{
		Command cmd = commands::makeCommand("help.website", "VCVRack.com", []() {
			system::openBrowser("https://vcvrack.com/");
		});
		cmd.icon = "external-link";
		menu.addCommand(cmd);
	}
	menu.addSeparator();
	{
		Command cmd = makeMenuItem("help.userFolder", "MenuBar.help.userFolder", "folder-open", "", []() {
			system::openDirectory(asset::user(""));
		});
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("help.changelog", "MenuBar.help.changelog", "file-text", "", []() {
			system::openBrowser("https://github.com/VCVRack/Rack/blob/v2/CHANGELOG.md");
		});
		menu.addCommand(cmd);
	}
	{
		Command cmd = makeMenuItem("help.licenses", "MenuBar.help.licenses", "book-open", "", []() {
			system::openBrowser(asset::system("res/THIRD_PARTY_NOTICES.txt"));
		});
		menu.addCommand(cmd);
	}
	menu.addSeparator();
	menu.addLabel(string::translate("MenuBar.help.updates"));
	{
		Command cmd = makeMenuItem("help.libraryUpdates", "MenuBar.help.libraryUpdates", "library", "", []() {
			openSettingsWindow(5);
		});
		cmd.detail = string::translate("MenuBar.help.libraryUpdates");
		cmd.dynamicTitle = []() {
			std::string title;
			libraryUpdatesPresentation(&title, NULL);
			return title;
		};
		cmd.dynamicRightText = []() {
			std::string right;
			libraryUpdatesPresentation(NULL, &right);
			return right;
		};
		cmd.alwaysConsume = true;
		menu.addCommand(cmd);
	}
	if (library::isAppUpdateAvailable()) {
		std::string appDownloadUrl = library::getAppDownloadUrl();
		Command cmd = commands::makeCommand("help.update", string::f(string::translate("MenuBar.help.update"), APP_NAME), [=]() {
			system::openBrowser(appDownloadUrl);
		});
		cmd.icon = "download";
		cmd.shortcut = APP_VERSION + " → " + library::getAppVersion();
		menu.addCommand(cmd);
	}
	else if (!settings::autoCheckUpdates && !settings::devMode) {
		Command cmd = commands::makeCommand("help.checkUpdate", string::f(string::translate("MenuBar.help.checkUpdate"), APP_NAME), []() {
			std::thread t([]() {
				library::checkAppUpdate();
			});
			t.detach();
		});
		cmd.icon = "refresh-cw";
		cmd.alwaysConsume = true;
		menu.addCommand(cmd);
	}
}


void appendMenuCommands(MenuSink& sink) {
	auto addMenu = [&sink](const char* titleKey, const std::function<void(MenuSink&)>& build) {
		Submenu submenu;
		submenu.title = string::translate(titleKey);
		sink.addSubmenu(submenu, build);
	};
	addMenu("MenuBar.file", buildFileMenu);
	addMenu("MenuBar.edit", buildEditMenu);
	addMenu("MenuBar.view", buildViewMenu);
	addMenu("MenuBar.tools", buildToolsMenu);
	addMenu("MenuBar.engine", buildEngineMenu);
	addMenu("MenuBar.help", buildHelpMenu);
}


////////////////////
// File
////////////////////


struct FileButton : MenuButton {
	void onAction(const ActionEvent& e) override {
		ui::Menu* menu = createBarMenu(this);
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y + 4.f));
		commands::UiMenuSink sink(menu);
		buildFileMenu(sink);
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
		commands::UiMenuSink sink(menu);
		buildEditMenu(sink);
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
		return std::log2(nav::minZoom(nav::getSettings()));
	}
	float getMaxValue() override {
		return std::log2(nav::maxZoom(nav::getSettings()));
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


static ui::Slider* createZoomSlider() {
	ZoomSlider* zoomSlider = new ZoomSlider;
	zoomSlider->box.size.x = 250.0;
	return zoomSlider;
}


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
		commands::UiMenuSink sink(menu);
		buildViewMenu(sink);
	}
};


struct ToolsButton : MenuButton {
	void onAction(const ActionEvent& e) override {
		ui::Menu* menu = createBarMenu(this);
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y + 4.f));
		commands::UiMenuSink sink(menu);
		buildToolsMenu(sink);
	}
};


////////////////////
// Engine
////////////////////




struct EngineButton : MenuButton {
	void onAction(const ActionEvent& e) override {
		ui::Menu* menu = createBarMenu(this);
		menu->cornerFlags = BND_CORNER_TOP;
		menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y + 4.f));
		commands::UiMenuSink sink(menu);
		buildEngineMenu(sink);
	}
};


////////////////////
// Help
////////////////////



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
		commands::UiMenuSink sink(menu);
		buildHelpMenu(sink);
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


void appendLanguageMenu(commands::MenuSink& menu) {
	for (const std::string& language : string::getLanguages()) {
		std::string languageCopy = language;
		commands::Command cmd = commands::makeCommand(
			"help.language." + languageCopy,
			string::translate("language", languageCopy),
			[languageCopy]() {
				if (settings::language == languageCopy)
					return;
				std::string oldLang = settings::language;
				settings::language = languageCopy;
				// Request restart
				std::string msg = string::f(string::translate("MenuBar.help.language.restart"), string::translate("language", languageCopy));
				if (osdialog_message(OSDIALOG_INFO, OSDIALOG_OK_CANCEL, msg.c_str())) {
					APP->window->close();
					settings::restart = true;
				}
				else {
					settings::language = oldLang;
				}
			});
		cmd.checkable = true;
		cmd.checked = [languageCopy]() { return settings::language == languageCopy; };
		menu.addCommand(cmd);
	}
}


void appendLanguageMenu(ui::Menu* menu) {
	if (!menu)
		return;
	commands::UiMenuSink sink(menu);
	appendLanguageMenu(sink);
}


} // namespace app
} // namespace rack
