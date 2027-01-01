#include <app/Commands.hpp>
#include <ui/Icon.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuLabel.hpp>
#include <ui/MenuSeparator.hpp>
#include <context.hpp>
#include <string>

#include <algorithm>
#include <utility>


namespace rack {
namespace app {
namespace commands {


bool Command::isEnabled() const {
	return !enabled || enabled();
}


bool Command::isChecked() const {
	return checked && checked();
}


std::string Command::displayTitle() const {
	return dynamicTitle ? dynamicTitle() : title;
}


std::string Command::displayPaletteTitle() const {
	if (dynamicPaletteTitle)
		return dynamicPaletteTitle();
	if (!paletteTitle.empty())
		return paletteTitle;
	return displayTitle();
}


std::string Command::displayDetail() const {
	return dynamicDetail ? dynamicDetail() : detail;
}


std::string Command::displayIcon() const {
	return dynamicIcon ? dynamicIcon() : icon;
}


std::string Command::displayRightText() const {
	return dynamicRightText ? dynamicRightText() : shortcut;
}


bool Submenu::isEnabled() const {
	return !enabled || enabled();
}


std::string Submenu::displayTitle() const {
	return dynamicTitle ? dynamicTitle() : title;
}


std::string Submenu::displayRightText() const {
	return dynamicRightText ? dynamicRightText() : "";
}


namespace {


template <class Base>
struct CommandMenuItem : Base {
	Command command;
	std::string appliedIcon;

	void update() {
		this->text = command.displayTitle();
		std::string right = command.displayRightText();
		if (command.checkable && command.isChecked()) {
			if (!right.empty())
				right += "  ";
			right += CHECKMARK_STRING;
		}
		this->rightText = right;
		this->disabled = !command.isEnabled();
		std::string iconName = command.displayIcon();
		if (iconName != appliedIcon) {
			appliedIcon = iconName;
			if (!iconName.empty())
				ui::setIcon(this, iconName);
			else
				ui::removeIcon(this);
		}
	}

	void step() override {
		update();
		Base::step();
	}

	void onAction(const widget::Widget::ActionEvent& e) override {
		if (command.run && command.isEnabled())
			command.run();
		if (command.alwaysConsume)
			e.consume(this);
	}
};


struct SubmenuItem : ui::MenuItem {
	Submenu submenu;
	std::function<void(MenuSink&)> build;
	std::string appliedIcon;

	void update() {
		text = submenu.displayTitle();
		std::string right = submenu.displayRightText();
		rightText = right + (right.empty() ? "" : "  ") + RIGHT_ARROW;
		disabled = !submenu.isEnabled();
		if (submenu.icon != appliedIcon) {
			appliedIcon = submenu.icon;
			if (!appliedIcon.empty())
				ui::setIcon(this, appliedIcon);
			else
				ui::removeIcon(this);
		}
	}

	void step() override {
		update();
		ui::MenuItem::step();
	}

	ui::Menu* createChildMenu() override {
		ui::Menu* child = new ui::Menu;
		UiMenuSink sink(child);
		if (build)
			build(sink);
		return child;
	}
};


/** Flattens menu builders into palette commands while remembering the menu path. */
struct CommandCollector : MenuSink {
	std::vector<Command>& out;
	std::string category;

	CommandCollector(std::vector<Command>& out, std::string category)
		: out(out), category(std::move(category)) {}

	void addSeparator() override {}
	void addLabel(const std::string& text) override {}
	void addCustom(const std::function<void(ui::Menu*)>& addWidget) override {}

	void addCommand(const Command& command) override {
		Command copy = command;
		copy.category = category;
		out.push_back(std::move(copy));
	}

	void addSubmenu(const Submenu& submenu, const std::function<void(MenuSink&)>& build) override {
		std::string title = submenu.displayTitle();
		std::string next = category.empty() ? title : (category + " › " + title);
		CommandCollector child(out, next);
		if (build)
			build(child);
	}
};


std::vector<std::pair<std::string, Provider>>& providerList() {
	static std::vector<std::pair<std::string, Provider>> providers;
	return providers;
}


} // namespace


UiMenuSink::UiMenuSink(ui::Menu* menu) : menu(menu) {}


void UiMenuSink::addSeparator() {
	if (menu)
		menu->addChild(new ui::MenuSeparator);
}


void UiMenuSink::addLabel(const std::string& text) {
	if (!menu)
		return;
	ui::MenuLabel* label = new ui::MenuLabel;
	label->text = text;
	menu->addChild(label);
}


void UiMenuSink::addCommand(const Command& command) {
	if (!menu)
		return;
	ui::MenuItem* item = NULL;
	if (command.hasSwatch) {
		CommandMenuItem<ui::ColorDotMenuItem>* colorItem = new CommandMenuItem<ui::ColorDotMenuItem>();
		colorItem->color = command.swatch;
		colorItem->command = command;
		colorItem->update();
		item = colorItem;
	}
	else {
		CommandMenuItem<ui::MenuItem>* normalItem = new CommandMenuItem<ui::MenuItem>();
		normalItem->command = command;
		normalItem->update();
		item = normalItem;
	}
	menu->addChild(item);
}


void UiMenuSink::addSubmenu(const Submenu& submenu, const std::function<void(MenuSink&)>& build) {
	if (!menu)
		return;
	SubmenuItem* item = new SubmenuItem;
	item->submenu = submenu;
	item->build = build;
	item->update();
	menu->addChild(item);
}


void UiMenuSink::addCustom(const std::function<void(ui::Menu*)>& addWidget) {
	if (menu && addWidget)
		addWidget(menu);
}


void registerProvider(const std::string& id, Provider provider) {
	std::vector<std::pair<std::string, Provider>>& providers = providerList();
	for (auto& entry : providers) {
		if (entry.first == id) {
			entry.second = std::move(provider);
			return;
		}
	}
	providers.push_back({id, std::move(provider)});
}


std::vector<Command> collect() {
	std::vector<Command> out;
	std::vector<std::pair<std::string, Provider>>& providers = providerList();
	for (auto& entry : providers) {
		if (!entry.second)
			continue;
		CommandCollector collector(out, "");
		entry.second(collector);
	}
	return out;
}


} // namespace commands
} // namespace app
} // namespace rack
