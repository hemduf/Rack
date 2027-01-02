// Public plugin ABI layout oracle. Values were captured from the baseline
// commit 6668e562 (and verified byte-identical with the current headers).
#include <rack.hpp>
#include <cstddef>
#include <cstdio>

using namespace rack;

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
	if (failures) {
		std::fprintf(stderr, "%d ABI layout check(s) failed\n", failures);
		return 1;
	}
	std::printf("ABI layout checks passed\n");
	return 0;
}
