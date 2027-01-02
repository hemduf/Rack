#include "midi_driver.h"
#include "vst3_ids.h"

#include <cmath>
#include <map>
#include <mutex>
#include <thread>

#include <context.hpp>
#include <engine/Engine.hpp>
#include <system.hpp>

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

struct VstMidiDevice::InputSnapshot {
	std::vector<rack::midi::Input*> inputs;
};

VstMidiDevice::VstMidiDevice(MidiOutputSink* sink)
	: sink_(sink),
	  input_(new InputDevice),
	  output_(new OutputDevice(sink)),
	  inputSnapshot_(nullptr),
	  activeInjections_(0),
	  inputReconfig_(false),
	  disabled_(false) {}

VstMidiDevice::~VstMidiDevice() {
	disabled_.store(true, std::memory_order_seq_cst);
	waitForInjections();
	delete input_;
	delete output_;
}

void VstMidiDevice::publishInputSnapshotLocked() {
	std::unique_ptr<InputSnapshot> snapshot(new InputSnapshot);
	snapshot->inputs.reserve(input_->subscribed.size());
	for (rack::midi::Input* input : input_->subscribed) {
		if (input)
			snapshot->inputs.push_back(input);
	}
	const InputSnapshot* raw = snapshot.get();
	// Caller waited for activeInjections_ == 0 with inputReconfig_ set, so the
	// previous snapshot cannot be in use. Retain only the latest (bounded).
	InputSnapshot* old = currentInputSnapshot_.release();
	currentInputSnapshot_ = std::move(snapshot);
	inputSnapshot_.store(raw, std::memory_order_release);
	delete old;
}

void VstMidiDevice::quiesce() {
	disabled_.store(true, std::memory_order_seq_cst);
	std::lock_guard<std::mutex> lock(subscriberMutex_);
	inputReconfig_.store(true, std::memory_order_seq_cst);
	waitForInjections();
	InputSnapshot* old = currentInputSnapshot_.release();
	inputSnapshot_.store(nullptr, std::memory_order_release);
	delete old;
	input_->subscribed.clear();
	output_->subscribed.clear();
}

void VstMidiDevice::waitForInjections() {
	// The audio injection path never blocks: if it observes inputReconfig_
	// it returns immediately without dereferencing the old snapshot. Wait for
	// an already-entered injection to finish before swapping/freeing pointers.
	while (activeInjections_.load(std::memory_order_seq_cst) != 0)
		std::this_thread::yield();
}

void VstMidiDevice::injectMessage(const rack::midi::Message& message) {
	// Match Rack's InputDevice::onMessage behavior using an immutable
	// subscriber snapshot without touching the mutable std::set.
	if (disabled_.load(std::memory_order_seq_cst))
		return;
	struct ActiveGuard {
		std::atomic<int>& counter;
		explicit ActiveGuard(std::atomic<int>& c) : counter(c) {
			counter.fetch_add(1, std::memory_order_seq_cst);
		}
		~ActiveGuard() {
			counter.fetch_sub(1, std::memory_order_seq_cst);
		}
	} activeGuard(activeInjections_);
	if (disabled_.load(std::memory_order_seq_cst) ||
	    inputReconfig_.load(std::memory_order_seq_cst))
		return;
	const InputSnapshot* snapshot = inputSnapshot_.load(std::memory_order_acquire);
	if (!snapshot)
		return;
	for (rack::midi::Input* input : snapshot->inputs) {
		if (!input)
			continue;
		if (message.getStatus() != 0xf && input->channel >= 0 && message.getChannel() != input->channel)
			continue;
		rack::Context* previousContext = rack::contextGet();
		rack::contextSet(input->context);
		if (message.getFrame() < 0) {
			rack::Context* context = input->context;
			rack::engine::Engine* engine = context ? context->engine : nullptr;
			if (engine) {
				rack::midi::Message msg = message;
				double deltaTime = rack::system::getTime() - engine->getBlockTime();
				int64_t deltaFrames = static_cast<int64_t>(std::floor(deltaTime * engine->getSampleRate()));
				deltaFrames += engine->getBlockFrames();
				msg.setFrame(engine->getBlockFrame() + deltaFrames);
				input->onMessage(msg);
			}
		}
		else {
			input->onMessage(message);
		}
		rack::contextSet(previousContext);
	}
}

rack::midi::InputDevice* VstMidiDevice::subscribeInput(rack::midi::Input* input) {
	if (disabled_.load(std::memory_order_seq_cst))
		return nullptr;
	std::lock_guard<std::mutex> lock(subscriberMutex_);
	if (disabled_.load(std::memory_order_seq_cst))
		return nullptr;
	inputReconfig_.store(true, std::memory_order_seq_cst);
	waitForInjections();
	input_->subscribe(input);
	publishInputSnapshotLocked();
	inputReconfig_.store(false, std::memory_order_seq_cst);
	return input_;
}

void VstMidiDevice::unsubscribeInput(rack::midi::Input* input) {
	if (disabled_.load(std::memory_order_seq_cst))
		return;
	std::lock_guard<std::mutex> lock(subscriberMutex_);
	if (disabled_.load(std::memory_order_seq_cst))
		return;
	inputReconfig_.store(true, std::memory_order_seq_cst);
	waitForInjections();
	input_->unsubscribe(input);
	publishInputSnapshotLocked();
	inputReconfig_.store(false, std::memory_order_seq_cst);
}

rack::midi::OutputDevice* VstMidiDevice::subscribeOutput(rack::midi::Output* output) {
	if (disabled_.load(std::memory_order_seq_cst))
		return nullptr;
	std::lock_guard<std::mutex> lock(subscriberMutex_);
	if (disabled_.load(std::memory_order_seq_cst))
		return nullptr;
	output_->subscribe(output);
	return output_;
}

void VstMidiDevice::unsubscribeOutput(rack::midi::Output* output) {
	if (disabled_.load(std::memory_order_seq_cst))
		return;
	std::lock_guard<std::mutex> lock(subscriberMutex_);
	if (disabled_.load(std::memory_order_seq_cst))
		return;
	output_->unsubscribe(output);
}

namespace {

std::mutex gDriverMutex;
std::map<rack::Context*, std::weak_ptr<VstMidiDevice>> gDevices;

std::shared_ptr<VstMidiDevice> findDevice(rack::Context* context) {
	if (!context)
		return nullptr;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	auto it = gDevices.find(context);
	if (it == gDevices.end())
		return nullptr;
	std::shared_ptr<VstMidiDevice> device = it->second.lock();
	if (!device)
		gDevices.erase(it);
	return device;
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
		std::shared_ptr<VstMidiDevice> device = findDevice(input->context);
		if (!device)
			return nullptr;
		return device->subscribeInput(input);
	}

	void unsubscribeInput(int deviceId, rack::midi::Input* input) override {
		if (deviceId != kVst3DeviceId || !input)
			return;
		std::shared_ptr<VstMidiDevice> device = findDevice(input->context);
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
		std::shared_ptr<VstMidiDevice> device = findDevice(output->context);
		if (!device)
			return nullptr;
		return device->subscribeOutput(output);
	}

	void unsubscribeOutput(int deviceId, rack::midi::Output* output) override {
		if (deviceId != kVst3DeviceId || !output)
			return;
		std::shared_ptr<VstMidiDevice> device = findDevice(output->context);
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

void registerVstMidiDevice(rack::Context* context, const std::shared_ptr<VstMidiDevice>& device) {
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
