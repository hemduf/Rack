#pragma once
#include <app/common.hpp>
#include <string>
#include <vector>


namespace rack {
namespace app {
namespace toolsui {


/** Lightweight summary for menus and launchers. */
struct ToolSummary {
	std::string name;
	std::string description;
	bool builtin = false;
	bool favorite = false;
	bool inPatch = false;
	bool patchEnabled = false;
};


/** Lists user tools and examples (examples have builtin=true). */
std::vector<ToolSummary> listTools();
/** Most recently run/used tool names, newest first. */
std::vector<std::string> recentTools();
/** Record a tool as recently used (moves it to the front, persists prefs). */
void recordRecentTool(const std::string& name);


} // namespace toolsui


/** Opens the Tools manager overlay on a section:
0 = My Tools, 1 = Examples, 2 = In This Patch. */
PRIVATE void toolsManagerOpen(int page = 0);
PRIVATE bool toolsManagerIsOpen();
PRIVATE int toolsManagerPage();
PRIVATE void toolsManagerClose();

/** Opens the global tool/command launcher overlay. */
PRIVATE void toolLauncherOpen(const std::string& initialQuery = "");
PRIVATE bool toolLauncherIsOpen();
PRIVATE void toolLauncherClose();

/** Runs a tool by name and shows result feedback. */
PRIVATE bool toolRunByName(const std::string& name, bool builtin = false);
/** Runs the Nth favorite tool (sorted by name) used by the global shortcut. */
PRIVATE bool toolRunFavorite(int index);
/** Opens the import tool file dialog. */
PRIVATE void toolsImportDialog();


} // namespace app
} // namespace rack
