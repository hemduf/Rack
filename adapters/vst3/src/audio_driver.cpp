#include "audio_driver.h"
#include "vst3_ids.h"

#include <context.hpp>
#include <system.hpp>

#include <algorithm>
#include <map>
#include <mutex>
#include <thread>

namespace rackvst3 {

struct VstAudioDevice::PortSnapshot {
	std::vector<rack::audio::Port*> ports;
};

namespace {

std::mutex gDriverMutex;
std::map<rack::Context*, std::weak_ptr<VstAudioDevice>> gDevices;

std::shared_ptr<VstAudioDevice> findDevice(rack::Context* context) {
	if (!context)
		return nullptr;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	auto it = gDevices.find(context);
	if (it == gDevices.end())
		return nullptr;
	std::shared_ptr<VstAudioDevice> device = it->second.lock();
	if (!device)
		gDevices.erase(it);
	return device;
}

class VstAudioDriver : public rack::audio::Driver {
public:
	std::string getName() override {
		return kVst3DriverName;
	}

	std::vector<int> getDeviceIds() override {
		if (!findDevice(rack::contextGet()))
			return {};
		return {kVst3DeviceId};
	}

	int getDefaultDeviceId() override {
		return findDevice(rack::contextGet()) ? kVst3DeviceId : -1;
	}

	std::string getDeviceName(int deviceId) override {
		return deviceId == kVst3DeviceId ? kVst3DeviceName : "";
	}

	int getDeviceNumInputs(int deviceId) override {
		std::shared_ptr<VstAudioDevice> device = findDevice(rack::contextGet());
		return device ? device->getNumInputs() : 0;
	}

	int getDeviceNumOutputs(int deviceId) override {
		std::shared_ptr<VstAudioDevice> device = findDevice(rack::contextGet());
		return device ? device->getNumOutputs() : 0;
	}

	rack::audio::Device* subscribe(int deviceId, rack::audio::Port* port) override {
		if (deviceId != kVst3DeviceId || !port)
			return nullptr;
		std::shared_ptr<VstAudioDevice> device = findDevice(port->context);
		if (!device)
			return nullptr;
		device->subscribe(port);
		return device.get();
	}

	void unsubscribe(int deviceId, rack::audio::Port* port) override {
		if (deviceId != kVst3DeviceId || !port)
			return;
		std::shared_ptr<VstAudioDevice> device = findDevice(port->context);
		if (!device)
			return;
		device->unsubscribe(port);
	}
};

} // namespace

VstAudioDevice::VstAudioDevice()
	: snapshot_(nullptr),
	  activeProcessing_(0),
	  reconfigPending_(false),
	  disabled_(false),
	  hasSubscribers_(false) {}

VstAudioDevice::~VstAudioDevice() {
	disabled_.store(true, std::memory_order_seq_cst);
	waitForProcessing();
}

void VstAudioDevice::setFormat(double sampleRate, int maxBlockSize) {
	if (sampleRate > 0)
		sampleRate_ = static_cast<float>(sampleRate);
	if (maxBlockSize > 0)
		blockSize_ = maxBlockSize;
}

void VstAudioDevice::reset() {
	// Nothing to flush: Rack's Core Audio modules own their ring buffers and
	// receive SampleRateChangeEvent when Engine::setSampleRate() is called.
}

std::string VstAudioDevice::getName() {
	return kVst3DeviceName;
}

int VstAudioDevice::getNumInputs() {
	return kVst3DeviceInputs;
}

int VstAudioDevice::getNumOutputs() {
	return kVst3DeviceOutputs;
}

std::set<float> VstAudioDevice::getSampleRates() {
	return {sampleRate_};
}

float VstAudioDevice::getSampleRate() {
	return sampleRate_;
}

void VstAudioDevice::setSampleRate(float sampleRate) {
	if (sampleRate > 0)
		sampleRate_ = sampleRate;
}

std::set<int> VstAudioDevice::getBlockSizes() {
	return {blockSize_};
}

int VstAudioDevice::getBlockSize() {
	return blockSize_;
}

void VstAudioDevice::setBlockSize(int blockSize) {
	if (blockSize > 0)
		blockSize_ = blockSize;
}

void VstAudioDevice::publishSnapshotLocked() {
	std::unique_ptr<PortSnapshot> snapshot(new PortSnapshot);
	snapshot->ports.reserve(subscribed.size());
	for (rack::audio::Port* port : subscribed) {
		if (port)
			snapshot->ports.push_back(port);
	}
	const PortSnapshot* raw = snapshot.get();
	// Caller holds subscriberMutex_ and has waited for activeProcessing_ to
	// reach zero with reconfigPending_ set, so no callback can be using the old
	// snapshot. Publish the new one and release the old immediately (bounded
	// retention instead of a growing history).
	PortSnapshot* old = currentSnapshot_.release();
	currentSnapshot_ = std::move(snapshot);
	snapshot_.store(raw, std::memory_order_release);
	hasSubscribers_.store(!raw->ports.empty(), std::memory_order_release);
	delete old;
}

void VstAudioDevice::waitForProcessing() {
	while (activeProcessing_.load(std::memory_order_seq_cst) != 0)
		std::this_thread::yield();
}

void VstAudioDevice::quiesce() {
	disabled_.store(true, std::memory_order_seq_cst);
	std::lock_guard<std::mutex> lock(subscriberMutex_);
	reconfigPending_.store(true, std::memory_order_seq_cst);
	waitForProcessing();
	PortSnapshot* old = currentSnapshot_.release();
	snapshot_.store(nullptr, std::memory_order_release);
	hasSubscribers_.store(false, std::memory_order_release);
	delete old;
	subscribed.clear();
}

void VstAudioDevice::subscribe(rack::audio::Port* port) {
	if (!port || disabled_.load(std::memory_order_seq_cst))
		return;
	std::lock_guard<std::mutex> lock(subscriberMutex_);
	if (disabled_.load(std::memory_order_seq_cst))
		return;
	reconfigPending_.store(true, std::memory_order_seq_cst);
	waitForProcessing();
	// Update the base set for Rack compatibility, then publish our immutable
	// snapshot (the audio path only reads snapshot_).
	rack::audio::Device::subscribe(port);
	publishSnapshotLocked();
	reconfigPending_.store(false, std::memory_order_seq_cst);
}

void VstAudioDevice::unsubscribe(rack::audio::Port* port) {
	if (!port || disabled_.load(std::memory_order_seq_cst))
		return;
	std::lock_guard<std::mutex> lock(subscriberMutex_);
	if (disabled_.load(std::memory_order_seq_cst))
		return;
	reconfigPending_.store(true, std::memory_order_seq_cst);
	waitForProcessing();
	rack::audio::Device::unsubscribe(port);
	publishSnapshotLocked();
	reconfigPending_.store(false, std::memory_order_seq_cst);
}

bool VstAudioDevice::hasSubscribers() const {
	return hasSubscribers_.load(std::memory_order_acquire);
}

void VstAudioDevice::processFromHost(const float* input, float* output, int frames) {
	if (!output || frames <= 0)
		return;
	// audio::Device::processBuffer always overwrites the full interleaved
	// output; do it once here before iterating subscribers.
	std::fill_n(output, static_cast<size_t>(frames) * kVst3DeviceOutputs, 0.f);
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
	} activeGuard(activeProcessing_);
	if (disabled_.load(std::memory_order_seq_cst) ||
	    reconfigPending_.load(std::memory_order_seq_cst))
		return;
	const PortSnapshot* snapshot = snapshot_.load(std::memory_order_acquire);
	if (!snapshot || snapshot->ports.empty())
		return;
	for (rack::audio::Port* port : snapshot->ports) {
		rack::contextSet(port->context);
		port->processInput(input + port->inputOffset, kVst3DeviceInputs, frames);
	}
	for (rack::audio::Port* port : snapshot->ports) {
		rack::contextSet(port->context);
		port->processBuffer(input + port->inputOffset, kVst3DeviceInputs,
		                    output + port->outputOffset, kVst3DeviceOutputs, frames);
	}
	for (rack::audio::Port* port : snapshot->ports) {
		rack::contextSet(port->context);
		port->processOutput(output + port->outputOffset, kVst3DeviceOutputs, frames);
	}
}

void registerVstAudioDriver() {
	static bool registered = false;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	if (registered)
		return;
	registered = true;
	rack::audio::addDriver(kVst3AudioDriverId, new VstAudioDriver);
}

void registerVstAudioDevice(rack::Context* context, const std::shared_ptr<VstAudioDevice>& device) {
	if (!context || !device)
		return;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	gDevices[context] = device;
}

void unregisterVstAudioDevice(rack::Context* context) {
	if (!context)
		return;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	gDevices.erase(context);
}

} // namespace rackvst3
