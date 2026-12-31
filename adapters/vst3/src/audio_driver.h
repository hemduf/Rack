#pragma once

#include <set>
#include <string>
#include <vector>

#include <audio.hpp>

namespace rackvst3 {

/** Virtual Rack audio device backed by the VST3 audio buses.
 *
 * One device exists per Rack Context (one per VST3 instance). The driver
 * resolves the device through the current Rack context, so all instances can
 * use the same stable driver ID and device ID without sharing audio streams.
 *
 * Channel layout exposed to Rack:
 *   0..15  main input bus
 *   16..17 sidechain/aux input bus
 *   0..15  main output bus
 */
class VstAudioDevice : public rack::audio::Device {
public:
	VstAudioDevice();
	~VstAudioDevice() override;

	void setFormat(double sampleRate, int maxBlockSize);
	void reset();

	std::string getName() override;
	int getNumInputs() override;
	int getNumOutputs() override;
	std::set<float> getSampleRates() override;
	float getSampleRate() override;
	void setSampleRate(float sampleRate) override;
	std::set<int> getBlockSizes() override;
	int getBlockSize() override;
	void setBlockSize(int blockSize) override;

	bool hasSubscribers();

	/** Processes one interleaved block from the VST3 host.
	 * `input` and `output` are interleaved with kVst3DeviceInputs and
	 * kVst3DeviceOutputs channels respectively.
	 */
	void processFromHost(const float* input, float* output, int frames);

private:
	float sampleRate_ = 44100.f;
	int blockSize_ = 256;
};

/** Registers the VST3 audio driver once (process-wide). */
void registerVstAudioDriver();

/** Associates a device with a Rack Context. Called by RackInstance. */
void registerVstAudioDevice(rack::Context* context, VstAudioDevice* device);
void unregisterVstAudioDevice(rack::Context* context);

} // namespace rackvst3
