#include <context.hpp>
#include <keyboard.hpp>
#include <midi.hpp>
#include <GLFW/glfw3.h>
#include "../src/internal_hooks.hpp"

#include <cstdio>
#include <vector>


using namespace rack;


// Minimal contextGet()/contextSet() implementation for this standalone test binary.
// (When linked against libRack these symbols are provided by the library.)
#if defined(TEST_STANDALONE_CONTEXT)
namespace rack {

static thread_local Context* gTestContext = NULL;

Context* contextGet() {
	return gTestContext;
}

void contextSet(Context* context) {
	gTestContext = context;
}

} // namespace rack
#endif


static int failures = 0;


static void check(bool cond, const char* what) {
	if (!cond) {
		std::fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}


struct RecordingInput : midi::Input {
	std::vector<midi::Message> messages;
	std::vector<Context*> contextsSeen;
	bool mustSeeContext = true;

	RecordingInput() {
		channel = -1;
	}

	void onMessage(const midi::Message& message) override {
		messages.push_back(message);
		contextsSeen.push_back(contextGet());
	}

	std::vector<int> getDeviceIds() override { return {}; }
	int getDefaultDeviceId() override { return -1; }
	std::string getDeviceName(int) override { return ""; }
	std::vector<int> getChannels() override { return {}; }
};


static void clearMessages(RecordingInput& input) {
	input.messages.clear();
	input.contextsSeen.clear();
}


int main() {
	Context* ctxA = new Context();
	Context* ctxB = new Context();
	Context* ctxC = new Context();

	keyboard::init();

	// Two instances each subscribe to QWERTY (device 0) and the mouse (device 1000).
	contextSet(ctxA);
	RecordingInput inputA;
	inputA.setDriverId(-11);
	inputA.setDeviceId(0);
	RecordingInput mouseA;
	mouseA.setDriverId(-11);
	mouseA.setDeviceId(1000);

	contextSet(ctxB);
	RecordingInput inputB;
	inputB.setDriverId(-11);
	inputB.setDeviceId(0);
	RecordingInput mouseB;
	mouseB.setDriverId(-11);
	mouseB.setDeviceId(1000);

	// Key press in A produces a note only in A.
	contextSet(ctxA);
	clearMessages(inputA);
	clearMessages(inputB);
	keyboard::press(GLFW_KEY_Z);
	check(inputA.messages.size() == 1, "A receives note-on for Z");
	check(inputB.messages.empty(), "B receives no note-on when A types");
	if (!inputA.messages.empty()) {
		check(inputA.messages[0].getStatus() == 0x9, "A note-on status");
		check(inputA.messages[0].getNote() == 60, "A default octave note 60");
		check(!inputA.contextsSeen.empty() && inputA.contextsSeen[0] == ctxA, "A callback runs in context A");
	}
	check(contextGet() == ctxA, "keyboard::press restores caller APP context");

	// Per-context octave: octave down in A does not change B.
	keyboard::press(GLFW_KEY_GRAVE_ACCENT);
	contextSet(ctxB);
	clearMessages(inputA);
	clearMessages(inputB);
	keyboard::press(GLFW_KEY_Z);
	check(inputB.messages.size() == 1, "B receives its own note-on");
	if (!inputB.messages.empty())
		check(inputB.messages[0].getNote() == 60, "B octave remains 5 after A octave change");
	check(inputA.messages.empty(), "A receives no note-on when B types");
	keyboard::release(GLFW_KEY_Z);
	check(inputB.messages.size() == 2, "B receives note-off");
	if (inputB.messages.size() == 2) {
		check(inputB.messages[1].getStatus() == 0x8, "B note-off status");
		check(inputB.messages[1].getNote() == 60, "B note-off note 60");
	}

	// A's octave is now 4; pressing Z in A releases the note it pressed earlier (60).
	contextSet(ctxA);
	clearMessages(inputA);
	clearMessages(inputB);
	keyboard::release(GLFW_KEY_Z);
	check(inputA.messages.size() == 1, "A releases its earlier pressed note");
	if (!inputA.messages.empty()) {
		check(inputA.messages[0].getStatus() == 0x8, "A note-off status");
		check(inputA.messages[0].getNote() == 60, "A note-off uses its own pressed note");
	}
	check(inputB.messages.empty(), "B gets no release from A");

	// A's octave was decremented to 4.
	keyboard::press(GLFW_KEY_Z);
	check(inputA.messages.size() == 2, "A note-on after octave change");
	if (inputA.messages.size() == 2)
		check(inputA.messages[1].getNote() == 48, "A octave change applies only to A");

	// Mouse movement is isolated and per-context cached.
	contextSet(ctxA);
	clearMessages(mouseA);
	clearMessages(mouseB);
	keyboard::mouseMove(math::Vec(0.5f, 0.5f));
	check(!mouseA.messages.empty(), "mouse move in A delivers CCs to A");
	check(mouseB.messages.empty(), "mouse move in A delivers nothing to B");
	size_t aMouseCount = mouseA.messages.size();

	contextSet(ctxB);
	clearMessages(mouseA);
	clearMessages(mouseB);
	keyboard::mouseMove(math::Vec(0.5f, 0.5f));
	check(!mouseB.messages.empty(), "mouse move in B delivers CCs to B");
	check(mouseA.messages.empty(), "mouse move in B delivers nothing to A");

	contextSet(ctxA);
	clearMessages(mouseA);
	clearMessages(mouseB);
	keyboard::mouseMove(math::Vec(0.5f, 0.5f));
	check(mouseA.messages.empty(), "unchanged mouse position in A is cached per context");
	check(mouseA.messages.size() < aMouseCount + 1, "mouse cache sanity");

	// Generic MIDI InputDevice::onMessage restores the calling thread's APP for
	// every subscriber and leaves it unchanged afterward.
	contextSet(ctxA);
	RecordingInput genericA;
	contextSet(ctxB);
	RecordingInput genericB;
	midi::InputDevice hardwareDevice;
	hardwareDevice.subscribe(&genericA);
	hardwareDevice.subscribe(&genericB);
	contextSet(ctxC);
	midi::Message msg;
	msg.setStatus(0x9);
	msg.setNote(64);
	msg.setValue(100);
	msg.setFrame(0);
	hardwareDevice.onMessage(msg);
	check(contextGet() == ctxC, "hardware onMessage restores caller context");
	check(genericA.messages.size() == 1 && genericB.messages.size() == 1, "hardware delivers to all subscribers");
	check(genericA.contextsSeen.size() == 1 && genericA.contextsSeen[0] == ctxA, "hardware subscriber A sees its context");
	check(genericB.contextsSeen.size() == 1 && genericB.contextsSeen[0] == ctxB, "hardware subscriber B sees its context");

	// Context cleanup releases keyboard/mouse per-context state; recreating
	// resets octave to the default and drops stale pressed notes.
	internal_hooks::releaseKeyboardContext(ctxA);
	contextSet(ctxA);
	clearMessages(inputA);
	keyboard::release(GLFW_KEY_Z);
	check(inputA.messages.empty(), "cleanup drops pressed-note state");
	keyboard::press(GLFW_KEY_Z);
	check(inputA.messages.size() == 1, "keyboard works after context cleanup");
	if (!inputA.messages.empty())
		check(inputA.messages[0].getNote() == 60, "octave resets to default after cleanup");

	// APP == NULL must be a safe no-op for keyboard/mouse input (and must not
	// create a NULL-keyed side-table entry that filters all contexts).
	contextSet(ctxA);
	clearMessages(inputA);
	clearMessages(mouseA);
	contextSet(NULL);
	keyboard::press(GLFW_KEY_Z);
	keyboard::release(GLFW_KEY_Z);
	keyboard::mouseMove(math::Vec(0.25f, 0.75f));
	check(contextGet() == NULL, "NULL context remains NULL after input calls");
	contextSet(ctxA);
	keyboard::press(GLFW_KEY_Z);
	check(inputA.messages.size() == 1, "keyboard still works in A after NULL-context calls");
	check(inputA.messages.size() >= 1 && inputA.messages[0].getStatus() == 0x9,
	      "NULL-context keyboard press did not leak into A");
	keyboard::release(GLFW_KEY_Z);
	clearMessages(mouseA);

	// Unsubscribe so devices do not retain stack pointers during teardown.
	contextSet(ctxA);
	inputA.setDeviceId(-1);
	mouseA.setDeviceId(-1);
	contextSet(ctxB);
	inputB.setDeviceId(-1);
	mouseB.setDeviceId(-1);
	hardwareDevice.unsubscribe(&genericA);
	hardwareDevice.unsubscribe(&genericB);
	internal_hooks::releaseKeyboardContext(ctxA);
	internal_hooks::releaseKeyboardContext(ctxB);
	internal_hooks::releaseKeyboardContext(ctxC);

	delete ctxA;
	delete ctxB;
	delete ctxC;

	if (failures) {
		std::fprintf(stderr, "%d multi-instance input test(s) failed\n", failures);
		return 1;
	}
	std::printf("multi-instance input tests passed\n");
	return 0;
}
