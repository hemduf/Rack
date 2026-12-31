#include "midi_driver.h"
#include "vst3_ids.h"

#include <context.hpp>

#include <map>
#include <mutex>

namespace rackvst3 {

class VstMidiDevice::InputDevice : public rack::midi::InputDevice {
public:
	std::string getName() override {
		return kVst3DeviceName;
	}
};

class VstMidiDevice::OutputDevice : public rack::midi::OutputDevice {
public:
	explicit OutputDevice(MidiOutputSink* sink) : sink_(sink) {}

	std::string getName() override {
		return kVst3DeviceName;
	}

	void sendMessage(const rack::midi::Message& message) override {
		if (sink_)
			sink_->onMidiOutput(message);
	}

private:
	MidiOutputSink* sink_;
};

VstMidiDevice::VstMidiDevice(MidiOutputSink* sink)
	: sink_(sink), input_(new InputDevice), output_(new OutputDevice(sink)) {}

VstMidiDevice::~VstMidiDevice() {
	delete input_;
	delete output_;
}

void VstMidiDevice::injectMessage(const rack::midi::Message& message) {
	input_->onMessage(message);
}

rack::midi::InputDevice* VstMidiDevice::subscribeInput(rack::midi::Input* input) {
	input_->subscribe(input);
	return input_;
}

void VstMidiDevice::unsubscribeInput(rack::midi::Input* input) {
	input_->unsubscribe(input);
}

rack::midi::OutputDevice* VstMidiDevice::subscribeOutput(rack::midi::Output* output) {
	output_->subscribe(output);
	return output_;
}

void VstMidiDevice::unsubscribeOutput(rack::midi::Output* output) {
	output_->unsubscribe(output);
}

namespace {

std::mutex gDriverMutex;
std::map<rack::Context*, VstMidiDevice*> gDevices;

VstMidiDevice* findDevice(rack::Context* context) {
	if (!context)
		return nullptr;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	auto it = gDevices.find(context);
	return it == gDevices.end() ? nullptr : it->second;
}

class VstMidiDriver : public rack::midi::Driver {
public:
	std::string getName() override {
		return kVst3DriverName;
	}

	std::vector<int> getInputDeviceIds() override {
		return findDevice(rack::contextGet()) ? std::vector<int>{kVst3DeviceId} : std::vector<int>{};
	}

	int getDefaultInputDeviceId() override {
		return findDevice(rack::contextGet()) ? kVst3DeviceId : -1;
	}

	std::string getInputDeviceName(int deviceId) override {
		return deviceId == kVst3DeviceId ? kVst3DeviceName : "";
	}

	rack::midi::InputDevice* subscribeInput(int deviceId, rack::midi::Input* input) override {
		if (deviceId != kVst3DeviceId || !input)
			return nullptr;
		VstMidiDevice* device = findDevice(input->context);
		if (!device)
			return nullptr;
		return device->subscribeInput(input);
	}

	void unsubscribeInput(int deviceId, rack::midi::Input* input) override {
		if (deviceId != kVst3DeviceId || !input)
			return;
		VstMidiDevice* device = findDevice(input->context);
		if (device)
			device->unsubscribeInput(input);
	}

	std::vector<int> getOutputDeviceIds() override {
		return findDevice(rack::contextGet()) ? std::vector<int>{kVst3DeviceId} : std::vector<int>{};
	}

	int getDefaultOutputDeviceId() override {
		return findDevice(rack::contextGet()) ? kVst3DeviceId : -1;
	}

	std::string getOutputDeviceName(int deviceId) override {
		return deviceId == kVst3DeviceId ? kVst3DeviceName : "";
	}

	rack::midi::OutputDevice* subscribeOutput(int deviceId, rack::midi::Output* output) override {
		if (deviceId != kVst3DeviceId || !output)
			return nullptr;
		VstMidiDevice* device = findDevice(output->context);
		if (!device)
			return nullptr;
		return device->subscribeOutput(output);
	}

	void unsubscribeOutput(int deviceId, rack::midi::Output* output) override {
		if (deviceId != kVst3DeviceId || !output)
			return;
		VstMidiDevice* device = findDevice(output->context);
		if (device)
			device->unsubscribeOutput(output);
	}
};

} // namespace

void registerVstMidiDriver() {
	static bool registered = false;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	if (registered)
		return;
	registered = true;
	rack::midi::addDriver(kVst3MidiDriverId, new VstMidiDriver);
}

void registerVstMidiDevice(rack::Context* context, VstMidiDevice* device) {
	if (!context || !device)
		return;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	gDevices[context] = device;
}

void unregisterVstMidiDevice(rack::Context* context) {
	if (!context)
		return;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	gDevices.erase(context);
}

} // namespace rackvst3
