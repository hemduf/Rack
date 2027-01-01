#pragma once
#include <app/common.hpp>
#include <color.hpp>
#include <functional>
#include <string>
#include <utility>
#include <vector>


namespace rack {
namespace ui {
struct Menu;
}
namespace app {
namespace commands {


/** A runnable command exposed both as a menu entry and in the Command Palette.
Dynamic callbacks let a single definition keep menu state and palette results
in sync (titles, check state, availability, right-side status/shortcut).
*/
struct Command {
	std::string id;
	std::string category;
	std::string title;
	/** Optional cleaner title for the Command Palette (e.g. without menu tree glyphs). */
	std::string paletteTitle;
	std::string detail;
	std::string icon;
	std::string shortcut;
	bool checkable = false;
	/** Force-consume the menu action even with modifier keys held. */
	bool alwaysConsume = false;
	/** Draw a cable-color dot for this entry when rendered as a menu item. */
	bool hasSwatch = false;
	NVGcolor swatch = color::BLACK_TRANSPARENT;
	std::function<bool()> enabled;
	std::function<bool()> checked;
	std::function<std::string()> dynamicTitle;
	std::function<std::string()> dynamicPaletteTitle;
	std::function<std::string()> dynamicDetail;
	std::function<std::string()> dynamicIcon;
	std::function<std::string()> dynamicRightText;
	std::function<void()> run;

	bool isEnabled() const;
	bool isChecked() const;
	std::string displayTitle() const;
	std::string displayPaletteTitle() const;
	std::string displayDetail() const;
	std::string displayIcon() const;
	std::string displayRightText() const;
};


struct Submenu {
	std::string title;
	std::string detail;
	std::string icon;
	std::string shortcut;
	std::function<bool()> enabled;
	std::function<std::string()> dynamicTitle;
	std::function<std::string()> dynamicRightText;

	bool isEnabled() const;
	std::string displayTitle() const;
	std::string displayRightText() const;
};


/** Sink abstraction for menus. Implementations render a live ui::Menu or
collect flattened leaf commands for the Command Palette from the same menu
definitions, so menu entries never need to be duplicated.
*/
class MenuSink {
public:
	virtual ~MenuSink() {}
	virtual void addSeparator() = 0;
	virtual void addLabel(const std::string& text) = 0;
	virtual void addCommand(const Command& command) = 0;
	virtual void addSubmenu(const Submenu& submenu, const std::function<void(MenuSink&)>& build) = 0;
	/** UI-only controls (sliders, custom rows); ignored by command collection. */
	virtual void addCustom(const std::function<void(ui::Menu*)>& addWidget) = 0;
};


/** Adapter rendering MenuSink entries into a live ui::Menu. */
class UiMenuSink : public MenuSink {
public:
	explicit UiMenuSink(ui::Menu* menu);
	void addSeparator() override;
	void addLabel(const std::string& text) override;
	void addCommand(const Command& command) override;
	void addSubmenu(const Submenu& submenu, const std::function<void(MenuSink&)>& build) override;
	void addCustom(const std::function<void(ui::Menu*)>& addWidget) override;

private:
	ui::Menu* menu;
};


using Provider = std::function<void(MenuSink&)>;

/** Registers (or replaces) a command provider by id. Providers may emit
dynamic commands each time the Command Palette is rebuilt.
*/
void registerProvider(const std::string& id, Provider provider);
/** Collect all commands from all registered providers. */
std::vector<Command> collect();


inline Command makeCommand(std::string id, std::string title, std::function<void()> run) {
	Command command;
	command.id = std::move(id);
	command.title = std::move(title);
	command.run = std::move(run);
	return command;
}


} // namespace commands
} // namespace app
} // namespace rack
