#include <map>
#include <memory>
#include <mutex>

#include <keyboard.hpp>
#include <midi.hpp>
#include "midi_internal.hpp"
#include "internal_hooks.hpp"
#include <window/Window.hpp>


namespace rack {
namespace keyboard {


struct Driver;


static const int DRIVER = -11;
static Driver* driver = NULL;
static const int MOUSE_DEVICE_ID = 1000;

enum {
	CMD_OCTAVE_DOWN = -1,
	CMD_OCTAVE_UP = -2,
};

struct DeviceInfo {
	std::string name;
	std::map<int, int> keyMap;
};

static const int deviceCount = 2;

static const std::vector<DeviceInfo> deviceInfos = {
	{
		"QWERTY keyboard (US)",
		{
			{GLFW_KEY_GRAVE_ACCENT, CMD_OCTAVE_DOWN},
			{GLFW_KEY_1, CMD_OCTAVE_UP},

			{GLFW_KEY_Z, 0},
			{GLFW_KEY_S, 1},
			{GLFW_KEY_X, 2},
			{GLFW_KEY_D, 3},
			{GLFW_KEY_C, 4},
			{GLFW_KEY_V, 5},
			{GLFW_KEY_G, 6},
			{GLFW_KEY_B, 7},
			{GLFW_KEY_H, 8},
			{GLFW_KEY_N, 9},
			{GLFW_KEY_J, 10},
			{GLFW_KEY_M, 11},
			{GLFW_KEY_COMMA, 12},
			{GLFW_KEY_L, 13},
			{GLFW_KEY_PERIOD, 14},
			{GLFW_KEY_SEMICOLON, 15},
			{GLFW_KEY_SLASH, 16},

			{GLFW_KEY_Q, 12},
			{GLFW_KEY_2, 13},
			{GLFW_KEY_W, 14},
			{GLFW_KEY_3, 15},
			{GLFW_KEY_E, 16},
			{GLFW_KEY_R, 17},
			{GLFW_KEY_5, 18},
			{GLFW_KEY_T, 19},
			{GLFW_KEY_6, 20},
			{GLFW_KEY_Y, 21},
			{GLFW_KEY_7, 22},
			{GLFW_KEY_U, 23},
			{GLFW_KEY_I, 24},
			{GLFW_KEY_9, 25},
			{GLFW_KEY_O, 26},
			{GLFW_KEY_0, 27},
			{GLFW_KEY_P, 28},
			{GLFW_KEY_LEFT_BRACKET, 29},
			{GLFW_KEY_EQUAL, 30},
			{GLFW_KEY_RIGHT_BRACKET, 31},
		},
	},
	{
		"Numpad keyboard (US)",
		{
			{GLFW_KEY_KP_DIVIDE, CMD_OCTAVE_DOWN},
			{GLFW_KEY_KP_MULTIPLY, CMD_OCTAVE_UP},

			{GLFW_KEY_KP_0, 0},
			{GLFW_KEY_KP_DECIMAL, 2},
			{GLFW_KEY_KP_ENTER, 3},

			{GLFW_KEY_KP_1, 4},
			{GLFW_KEY_KP_2, 5},
			{GLFW_KEY_KP_3, 6},

			{GLFW_KEY_KP_4, 8},
			{GLFW_KEY_KP_5, 9},
			{GLFW_KEY_KP_6, 10},
			{GLFW_KEY_KP_ADD, 11},

			{GLFW_KEY_KP_7, 12},
			{GLFW_KEY_KP_8, 13},
			{GLFW_KEY_KP_9, 14},
		},
	}
};


/** Per-context keyboard/mouse state. Stored in a synchronized side table
keyed by Context* so exported keyboard/mouse device layouts stay unchanged. */
struct ContextState {
	struct DeviceState {
		int octave = 5;
		std::map<int, int> pressedNotes;
	};
	DeviceState devices[deviceCount];
	int16_t mouseLastValues[2] = {};
};


static std::mutex gStateMutex;
static std::map<Context*, std::shared_ptr<ContextState>> gStates;


static std::shared_ptr<ContextState> getState(Context* context) {
	// Never create a NULL-keyed state entry: standalone callers without a live
	// Context/APP must no-op instead of sharing/polluting a fallback entry.
	if (!context)
		return NULL;
	std::lock_guard<std::mutex> lock(gStateMutex);
	std::shared_ptr<ContextState>& state = gStates[context];
	if (!state) {
		state = std::make_shared<ContextState>();
		// Default lowest key of numpad is C1.
		for (int deviceId = 0; deviceId < deviceCount; deviceId++)
			state->devices[deviceId].octave = (deviceId == 1) ? 3 : 5;
	}
	return state;
}


static void releaseContextState(Context* context) {
	if (!context)
		return;
	std::lock_guard<std::mutex> lock(gStateMutex);
	gStates.erase(context);
}


struct InputDevice : midi::InputDevice {
	int deviceId = 0;

	void setDeviceId(int deviceId) {
		this->deviceId = deviceId;
	}

	std::string getName() override {
		return deviceInfos[deviceId].name;
	}

	bool hasSubscriberForContext(Context* context) {
		return midi::internal::hasSubscribedInputForContext(this, context);
	}

	void onKeyPress(Context* context, int key, const std::shared_ptr<ContextState>& state) {
		// Do nothing without a live Context/state or subscribed ports
		if (!context || !state)
			return;
		if (!hasSubscriberForContext(context))
			return;
		const auto& keyMap = deviceInfos[deviceId].keyMap;
		auto it = keyMap.find(key);
		if (it == keyMap.end())
			return;
		int note = it->second;

		int noteToSend = -1;
		{
			std::lock_guard<std::mutex> stateLock(gStateMutex);
			ContextState::DeviceState& deviceState = state->devices[deviceId];
			if (note < 0) {
				if (note == CMD_OCTAVE_DOWN)
					deviceState.octave--;
				else if (note == CMD_OCTAVE_UP)
					deviceState.octave++;
				deviceState.octave = math::clamp(deviceState.octave, 0, 9);
				return;
			}

			note += 12 * deviceState.octave;
			if (note > 127)
				return;
			deviceState.pressedNotes[key] = note;
			noteToSend = note;
		}

		// MIDI note on, filtered to subscribers in this context.
		midi::Message msg;
		msg.setStatus(0x9);
		msg.setNote(noteToSend);
		msg.setValue(127);
		midi::internal::DeliveryContextScope delivery(context);
		onMessage(msg);
	}

	void onKeyRelease(Context* context, int key, const std::shared_ptr<ContextState>& state) {
		// Do nothing without a live Context/state or subscribed ports
		if (!context || !state)
			return;
		if (!hasSubscriberForContext(context))
			return;
		int note = -1;
		{
			std::lock_guard<std::mutex> stateLock(gStateMutex);
			ContextState::DeviceState& deviceState = state->devices[deviceId];
			auto it = deviceState.pressedNotes.find(key);
			if (it == deviceState.pressedNotes.end())
				return;
			note = it->second;
			deviceState.pressedNotes.erase(it);
		}
		// MIDI note off
		midi::Message msg;
		msg.setStatus(0x8);
		msg.setNote(note);
		msg.setValue(127);
		midi::internal::DeliveryContextScope delivery(context);
		onMessage(msg);
	}
};


struct MouseInputDevice : midi::InputDevice {
	std::string getName() override {
		return "Mouse";
	}

	void onMouseMove(Context* context, math::Vec pos, const std::shared_ptr<ContextState>& state) {
		if (!context || !state)
			return;
		int16_t values[2];
		values[0] = math::clamp((int) std::round(pos.x * 0x3f80), 0, 0x3f80);
		// Flip Y values
		values[1] = math::clamp((int) std::round((1.f - pos.y) * 0x3f80), 0, 0x3f80);

		std::vector<midi::Message> messages;
		{
			std::lock_guard<std::mutex> stateLock(gStateMutex);
			for (int id = 0; id < 2; id++) {
				if (values[id] != state->mouseLastValues[id]) {
					// Continuous controller MSB
					midi::Message m;
					m.setStatus(0xb);
					m.setNote(id);
					m.setValue(values[id] >> 7);
					messages.push_back(m);
					// Continuous controller LSB
					midi::Message m2;
					m2.setStatus(0xb);
					m2.setNote(id + 32);
					m2.setValue(values[id] & 0x7f);
					messages.push_back(m2);
					state->mouseLastValues[id] = values[id];
				}
			}
		}
		midi::internal::DeliveryContextScope delivery(context);
		for (const midi::Message& m : messages)
			onMessage(m);
	}
};


struct Driver : midi::Driver {
	InputDevice devices[deviceCount];
	MouseInputDevice mouseDevice;

	Driver() {
		for (int deviceId = 0; deviceId < deviceCount; deviceId++) {
			devices[deviceId].setDeviceId(deviceId);
		}
	}

	std::string getName() override {
		return "Computer keyboard/mouse";
	}

	std::vector<int> getInputDeviceIds() override {
		std::vector<int> deviceIds;
		for (int deviceId = 0; deviceId < deviceCount; deviceId++) {
			deviceIds.push_back(deviceId);
		}
		deviceIds.push_back(MOUSE_DEVICE_ID);
		return deviceIds;
	}

	int getDefaultInputDeviceId() override {
		// QWERTY keyboard device
		return 0;
	}

	midi::InputDevice* getInputDevice(int deviceId) {
		if (deviceId == MOUSE_DEVICE_ID)
			return &mouseDevice;
		if (0 <= deviceId && deviceId < deviceCount)
			return &devices[deviceId];
		return NULL;
	}

	std::string getInputDeviceName(int deviceId) override {
		midi::InputDevice* inputDevice = getInputDevice(deviceId);
		if (!inputDevice)
			return "";
		return inputDevice->getName();
	}

	midi::InputDevice* subscribeInput(int deviceId, midi::Input* input) override {
		midi::InputDevice* inputDevice = getInputDevice(deviceId);
		if (!inputDevice)
			return NULL;
		inputDevice->subscribe(input);
		return inputDevice;
	}

	void unsubscribeInput(int deviceId, midi::Input* input) override {
		midi::InputDevice* inputDevice = getInputDevice(deviceId);
		if (!inputDevice)
			return;
		inputDevice->unsubscribe(input);
	}

	// Events that forward to InputDevices

	void onKeyPress(Context* context, int key) {
		if (!context)
			return;
		std::shared_ptr<ContextState> state = getState(context);
		if (!state)
			return;
		for (int deviceId = 0; deviceId < deviceCount; deviceId++) {
			devices[deviceId].onKeyPress(context, key, state);
		}
	}

	void onKeyRelease(Context* context, int key) {
		if (!context)
			return;
		std::shared_ptr<ContextState> state = getState(context);
		if (!state)
			return;
		for (int deviceId = 0; deviceId < deviceCount; deviceId++) {
			devices[deviceId].onKeyRelease(context, key, state);
		}
	}

	void onMouseMove(Context* context, math::Vec pos) {
		if (!context)
			return;
		std::shared_ptr<ContextState> state = getState(context);
		if (!state)
			return;
		mouseDevice.onMouseMove(context, pos, state);
	}
};


void init() {
	driver = new Driver;
	midi::addDriver(DRIVER, driver);
}

void press(int key) {
	if (!driver)
		return;
	Context* context = contextGet();
	if (!context)
		return;
	driver->onKeyPress(context, key);
}

void release(int key) {
	if (!driver)
		return;
	Context* context = contextGet();
	if (!context)
		return;
	driver->onKeyRelease(context, key);
}


void mouseMove(math::Vec pos) {
	if (!driver)
		return;
	Context* context = contextGet();
	if (!context)
		return;
	driver->onMouseMove(context, pos);
}


} // namespace keyboard


namespace internal_hooks {


void releaseKeyboardContext(Context* context) {
	keyboard::releaseContextState(context);
}


} // namespace internal_hooks
} // namespace rack
