#include <app/CableColors.hpp>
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


void appendCableColorQuickMenu(ui::Menu* menu) {
	if (!menu)
		return;

	int currentId = -1;
	if (APP && APP->scene && APP->scene->rack && !settings::cableColors.empty()) {
		currentId = APP->scene->rack->getNextCableColorId();
		if (currentId < 0 || currentId >= (int) settings::cableColors.size())
			currentId = 0;
	}

	for (size_t i = 0; i < settings::cableColors.size(); i++) {
		int index = (int) i;
		ui::ColorDotMenuItem* item = createMenuItem<ui::ColorDotMenuItem>(
			cableColorLabel(index),
			index == currentId ? CHECKMARK_STRING : "",
			[=]() {
				if (APP && APP->scene && APP->scene->rack)
					APP->scene->rack->setNextCableColorId(index);
			});
		item->color = settings::cableColors[i];
		menu->addChild(item);
	}

	menu->addChild(new ui::MenuSeparator);

	menu->addChild(createBoolMenuItem(string::translate("MenuBar.view.cableColors.autoRotate"), "",
		[]() { return settings::cableAutoRotate; },
		[](bool state) { settings::cableAutoRotate = state; }
	));

	menu->addChild(new ui::MenuSeparator);

	ui::MenuItem* editItem = createMenuItem(string::translate("Toolbar.manageCableColors"), "", []() {
		openSettingsWindow(0);
	});
	ui::setIcon(editItem, "settings");
	menu->addChild(editItem);
}


} // namespace app
} // namespace rack
