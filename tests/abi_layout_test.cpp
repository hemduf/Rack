// Public plugin ABI layout oracle. Baseline values were captured from Rack
// 2.6.6 (061ccf63) and verified byte-identical with the current headers.
#include <rack.hpp>
#include <app/Scene.hpp>
#include <app/CableWidget.hpp>
#include <app/RackWidget.hpp>
#include <app/RackScrollWidget.hpp>
#include <ui/TextField.hpp>
#include <settings.hpp>
#include <library.hpp>
#include <history.hpp>
#include <cstddef>
#include <cstdio>

using namespace rack;

struct VtableTextField : ui::TextField {
	int derivedInsertCalls = 0;
	void insertText(std::string text) {
		derivedInsertCalls++;
		ui::TextField::insertText(text);
	}
};

static int failures = 0;

static void expectSize(const char* name, size_t actual, size_t expected) {
	if (actual != expected) {
		std::fprintf(stderr, "FAIL: sizeof(%s)=%zu expected %zu\n", name, actual, expected);
		failures++;
	}
}

static void expectOffset(const char* name, size_t actual, size_t expected) {
	if (actual != expected) {
		std::fprintf(stderr, "FAIL: offsetof(%s)=%zu expected %zu\n", name, actual, expected);
		failures++;
	}
}

int main() {
	expectSize("Context", sizeof(Context), 56);
	expectSize("plugin::Plugin", sizeof(plugin::Plugin), 400);
	expectSize("plugin::Model", sizeof(plugin::Model), 168);
	expectSize("engine::Engine", sizeof(engine::Engine), 8);
	expectSize("engine::Module", sizeof(engine::Module), 328);
	expectSize("engine::ParamQuantity", sizeof(engine::ParamQuantity), 128);
	expectSize("engine::Param", sizeof(engine::Param), 4);
	expectSize("engine::Port", sizeof(engine::Port), 80);
	expectSize("widget::Widget", sizeof(widget::Widget), 72);
	expectSize("window::Window", sizeof(window::Window), 56);
	expectSize("window::Font", sizeof(window::Font), 16);
	expectSize("window::Image", sizeof(window::Image), 16);
	expectSize("audio::Device", sizeof(audio::Device), 96);
	expectSize("midi::Device", sizeof(midi::Device), 8);
	expectSize("midi::Input", sizeof(midi::Input), 56);
	expectSize("settings::LibraryProvider", sizeof(settings::LibraryProvider), 104);
	expectSize("settings::ModuleInfo", sizeof(settings::ModuleInfo), 16);
	expectSize("library::UpdateInfo", sizeof(library::UpdateInfo), 104);
	expectSize("library::UpdateRecord", sizeof(library::UpdateRecord), 152);
	expectSize("app::Scene", sizeof(app::Scene), 120);
	expectSize("app::CableWidget", sizeof(app::CableWidget), 152);
	expectSize("app::RackWidget", sizeof(app::RackWidget), 88);
	expectSize("app::RackScrollWidget", sizeof(app::RackScrollWidget), 160);
	expectSize("ui::TextField", sizeof(ui::TextField), 152);
	expectSize("ui::PasswordField", sizeof(ui::PasswordField), 152);
	expectSize("history::CableAdd", sizeof(history::CableAdd), 88);
	expectSize("history::CableRemove", sizeof(history::CableRemove), 88);
	expectSize("history::State", sizeof(history::State), 64);
	// Menu/MenuOverlay are instantiated and subclassed by third-party plugins.
	expectSize("ui::Menu", sizeof(ui::Menu), 104);
	expectSize("ui::MenuOverlay", sizeof(ui::MenuOverlay), 88);
	expectSize("ui::MenuItem", sizeof(ui::MenuItem), 128);
	expectOffset("Menu::parentMenu", offsetof(ui::Menu, parentMenu), 72);
	expectOffset("Menu::childMenu", offsetof(ui::Menu, childMenu), 80);
	expectOffset("Menu::activeEntry", offsetof(ui::Menu, activeEntry), 88);
	expectOffset("Menu::cornerFlags", offsetof(ui::Menu, cornerFlags), 96);
	expectOffset("MenuOverlay::bgColor", offsetof(ui::MenuOverlay, bgColor), 68);
	expectOffset("Context::engine", offsetof(Context, engine), 16);
	expectOffset("Context::scene", offsetof(Context, scene), 8);
	expectOffset("Context::event", offsetof(Context, event), 0);
	expectOffset("Context::window", offsetof(Context, window), 24);
	expectOffset("Widget::box", offsetof(widget::Widget, box), 16);
	expectOffset("Widget::parent", offsetof(widget::Widget, parent), 32);
	expectOffset("Widget::children", offsetof(widget::Widget, children), 40);
	expectOffset("Param::value", offsetof(engine::Param, value), 0);
	expectOffset("Window::vg", offsetof(window::Window, vg), 16);
	expectOffset("Window::fbVg", offsetof(window::Window, fbVg), 24);
	expectOffset("Scene::rackScroll", offsetof(app::Scene, rackScroll), 80);
	expectOffset("Scene::rack", offsetof(app::Scene, rack), 88);
	expectOffset("Scene::menuBar", offsetof(app::Scene, menuBar), 96);
	expectOffset("Scene::browser", offsetof(app::Scene, browser), 104);
	expectOffset("Scene::mousePos", offsetof(app::Scene, mousePos), 112);
	expectOffset("CableWidget::cable", offsetof(app::CableWidget, cable), 80);
	expectOffset("CableWidget::color", offsetof(app::CableWidget, color), 88);
	expectOffset("CableWidget::inputPlug", offsetof(app::CableWidget, inputPlug), 104);
	expectOffset("CableWidget::outputPlug", offsetof(app::CableWidget, outputPlug), 112);
	expectOffset("CableWidget::inputPort", offsetof(app::CableWidget, inputPort), 120);
	expectOffset("CableWidget::outputPort", offsetof(app::CableWidget, outputPort), 128);
	expectOffset("CableWidget::hoveredInputPort", offsetof(app::CableWidget, hoveredInputPort), 136);
	expectOffset("CableWidget::hoveredOutputPort", offsetof(app::CableWidget, hoveredOutputPort), 144);
	expectOffset("TextField::text", offsetof(ui::TextField, text), 72);
	expectOffset("TextField::placeholder", offsetof(ui::TextField, placeholder), 96);
	expectOffset("TextField::cursor", offsetof(ui::TextField, cursor), 124);
	expectOffset("TextField::selection", offsetof(ui::TextField, selection), 128);
	expectOffset("TextField::prevField", offsetof(ui::TextField, prevField), 136);
	expectOffset("TextField::nextField", offsetof(ui::TextField, nextField), 144);
	expectOffset("ModuleInfo::enabled", offsetof(settings::ModuleInfo, enabled), 0);
	expectOffset("ModuleInfo::favorite", offsetof(settings::ModuleInfo, favorite), 1);
	expectOffset("ModuleInfo::added", offsetof(settings::ModuleInfo, added), 4);
	expectOffset("ModuleInfo::lastAdded", offsetof(settings::ModuleInfo, lastAdded), 8);
	expectOffset("UpdateInfo::name", offsetof(library::UpdateInfo, name), 0);
	expectOffset("UpdateInfo::version", offsetof(library::UpdateInfo, version), 24);
	expectOffset("UpdateInfo::changelogUrl", offsetof(library::UpdateInfo, changelogUrl), 48);
	expectOffset("UpdateInfo::minRackVersion", offsetof(library::UpdateInfo, minRackVersion), 72);
	expectOffset("UpdateInfo::downloaded", offsetof(library::UpdateInfo, downloaded), 96);
	expectOffset("UpdateRecord::providerId", offsetof(library::UpdateRecord, providerId), 0);
	expectOffset("UpdateRecord::slug", offsetof(library::UpdateRecord, slug), 24);
	expectOffset("UpdateRecord::name", offsetof(library::UpdateRecord, name), 48);
	expectOffset("UpdateRecord::downloaded", offsetof(library::UpdateRecord, downloaded), 144);
	expectOffset("CableAdd::cableId", offsetof(history::CableAdd, cableId), 32);
	expectOffset("CableAdd::inputModuleId", offsetof(history::CableAdd, inputModuleId), 40);
	expectOffset("CableAdd::inputId", offsetof(history::CableAdd, inputId), 48);
	expectOffset("CableAdd::outputModuleId", offsetof(history::CableAdd, outputModuleId), 56);
	expectOffset("CableAdd::outputId", offsetof(history::CableAdd, outputId), 64);
	expectOffset("CableAdd::color", offsetof(history::CableAdd, color), 68);
	// ui::TextField::insertText must stay non-virtual: calling it through the
	// base type must not dispatch to a same-named derived method.
	{
		VtableTextField field;
		ui::TextField* base = &field;
		base->insertText("ab");
		if (field.derivedInsertCalls != 0 || field.text != "ab") {
			std::fprintf(stderr, "FAIL: ui::TextField::insertText is virtual or did not insert text\n");
			failures++;
		}
	}
	if (failures) {
		std::fprintf(stderr, "%d ABI layout check(s) failed\n", failures);
		return 1;
	}
	std::printf("ABI layout checks passed\n");
	return 0;
}
