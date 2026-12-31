#include "audio_driver.h"
#include "vst3_ids.h"

#include <context.hpp>
#include <system.hpp>

#include <map>
#include <mutex>

namespace rackvst3 {

namespace {

std::mutex gDriverMutex;
std::map<rack::Context*, VstAudioDevice*> gDevices;

VstAudioDevice* findDevice(rack::Context* context) {
	if (!context)
		return nullptr;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	auto it = gDevices.find(context);
	return it == gDevices.end() ? nullptr : it->second;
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
		VstAudioDevice* device = findDevice(rack::contextGet());
		return device ? device->getNumInputs() : 0;
	}

	int getDeviceNumOutputs(int deviceId) override {
		VstAudioDevice* device = findDevice(rack::contextGet());
		return device ? device->getNumOutputs() : 0;
	}

	rack::audio::Device* subscribe(int deviceId, rack::audio::Port* port) override {
		if (deviceId != kVst3DeviceId || !port)
			return nullptr;
		VstAudioDevice* device = findDevice(port->context);
		if (!device)
			return nullptr;
		device->subscribe(port);
		return device;
	}

	void unsubscribe(int deviceId, rack::audio::Port* port) override {
		if (deviceId != kVst3DeviceId || !port)
			return;
		VstAudioDevice* device = findDevice(port->context);
		if (!device)
			return;
		device->unsubscribe(port);
	}
};

} // namespace

VstAudioDevice::VstAudioDevice() = default;
VstAudioDevice::~VstAudioDevice() = default;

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

bool VstAudioDevice::hasSubscribers() {
	std::lock_guard<std::mutex> lock(processMutex);
	return !subscribed.empty();
}

void VstAudioDevice::processFromHost(const float* input, float* output, int frames) {
	processBuffer(input, kVst3DeviceInputs, output, kVst3DeviceOutputs, frames);
}

void registerVstAudioDriver() {
	static bool registered = false;
	std::lock_guard<std::mutex> lock(gDriverMutex);
	if (registered)
		return;
	registered = true;
	rack::audio::addDriver(kVst3AudioDriverId, new VstAudioDriver);
}

void registerVstAudioDevice(rack::Context* context, VstAudioDevice* device) {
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
