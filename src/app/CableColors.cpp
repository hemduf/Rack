#include <app/CableColors.hpp>
#include <app/Commands.hpp>
#include <app/Scene.hpp>
#include <app/SettingsWindow.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuSeparator.hpp>
#include <ui/Icon.hpp>
#include <context.hpp>
#include <helpers.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <osdialog.h>

#include <cmath>


namespace rack {
namespace app {


std::string cableColorLabel(int index) {
	if (index >= 0 && index < (int) settings::cableLabels.size() && !settings::cableLabels[index].empty())
		return settings::cableLabels[index];
	return string::f("Color #%d", index + 1);
}


bool pickCableColor(const NVGcolor& initial, NVGcolor* out) {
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


static int currentCableColorId() {
	if (!APP || !APP->scene || !APP->scene->rack || settings::cableColors.empty())
		return -1;
	int id = APP->scene->rack->getNextCableColorId();
	if (id < 0 || id >= (int) settings::cableColors.size())
		id = 0;
	return id;
}


void appendCableColorMenu(commands::MenuSink& menu) {
	for (size_t i = 0; i < settings::cableColors.size(); i++) {
		int index = (int) i;
		commands::Command command = commands::makeCommand(
			"cableColors.color." + std::to_string(index),
			cableColorLabel(index),
			[=]() {
				if (APP && APP->scene && APP->scene->rack)
					APP->scene->rack->setNextCableColorId(index);
			});
		command.hasSwatch = true;
		command.swatch = settings::cableColors[i];
		command.checkable = true;
		command.checked = [=]() { return currentCableColorId() == index; };
		menu.addCommand(command);
	}

	menu.addSeparator();

	commands::Command autoRotate = commands::makeCommand(
		"cableColors.autoRotate",
		string::translate("MenuBar.view.cableColors.autoRotate"),
		[]() { settings::cableAutoRotate = !settings::cableAutoRotate; });
	autoRotate.checkable = true;
	autoRotate.checked = []() { return settings::cableAutoRotate; };
	menu.addCommand(autoRotate);

	menu.addSeparator();

	commands::Command edit = commands::makeCommand(
		"cableColors.manage",
		string::translate("Toolbar.manageCableColors"),
		[]() { openSettingsWindow(0); });
	edit.icon = "settings";
	menu.addCommand(edit);
}


void appendCableColorQuickMenu(ui::Menu* menu) {
	if (!menu)
		return;
	commands::UiMenuSink sink(menu);
	appendCableColorMenu(sink);
}


} // namespace app
} // namespace rack
