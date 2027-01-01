#pragma once
#include <ui/common.hpp>
#include <ui/MenuEntry.hpp>
#include <string>


namespace rack {
namespace ui {


/** Full-width tinted header band for menus, with title and optional subtitle. */
struct MenuHeader : MenuEntry {
	std::string title;
	std::string subtitle;

	void draw(const DrawArgs& args) override;
	void step() override;
};


} // namespace ui
} // namespace rack
