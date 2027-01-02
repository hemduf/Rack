#include <context.hpp>
#include "app/NavigationStore.hpp"
#include "internal_hooks.hpp"
#include <window/Window.hpp>
#include <patch.hpp>
#include <engine/Engine.hpp>
#include <app/Scene.hpp>
#include <history.hpp>
#include <midiloopback.hpp>


namespace rack {


Context::~Context() {
	// Deleting NULL is safe in C++.

	// Set pointers to NULL so other objects will segfault when attempting to access them

	INFO("Deleting window");
	delete window;
	window = NULL;

	INFO("Deleting patch manager");
	delete patch;
	patch = NULL;

	INFO("Deleting scene");
	delete scene;
	scene = NULL;

	INFO("Deleting event state");
	delete event;
	event = NULL;

	INFO("Deleting history state");
	delete history;
	history = NULL;

	INFO("Deleting engine");
	delete engine;
	engine = NULL;

	INFO("Deleting MIDI loopback");
	delete midiLoopbackContext;
	midiLoopbackContext = NULL;

	// Release per-context input/script side tables (keyboard/mouse/gamepad/panel quotas).
	internal_hooks::releaseKeyboardContext(this);
	internal_hooks::releaseGamepadContext(this);
	internal_hooks::releasePanelContext(this);
	internal_hooks::releaseBrowserPreviewContext(this);

	// Release per-context navigation preferences last so teardown saves can read them.
	app::nav::releaseContext(this);
}


static thread_local Context* threadContext = NULL;

Context* contextGet() {
	return threadContext;
}

// Apple's clang incorrectly compiles this function when -O2 or higher is enabled.
#ifdef ARCH_MAC
__attribute__((optnone))
#endif
void contextSet(Context* context) {
	threadContext = context;
}


} // namespace rack
