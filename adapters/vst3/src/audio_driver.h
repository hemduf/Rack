#pragma once

#include <atomic>
#include <memory>
#include <mutex>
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
 *
 * Subscribers are published as immutable snapshots so the audio thread never
 * takes the audio::Device processMutex. Subscribe/unsubscribe wait for any
 * in-flight audio processing (bounded to one block) before freeing pointers.
 */
class VstAudioDevice : public rack::audio::Device {
public:
	VstAudioDevice();
	~VstAudioDevice() override;

	void setFormat(double sampleRate, int maxBlockSize);
	void reset();
	/** Stops new host processing/subscriptions and waits for any in-flight
	 * processFromHost() call. Called while unregistering the device before its
	 * Rack Context is destroyed.
	 */
	void quiesce();

	std::string getName() override;
	int getNumInputs() override;
	int getNumOutputs() override;
	std::set<float> getSampleRates() override;
	float getSampleRate() override;
	void setSampleRate(float sampleRate) override;
	std::set<int> getBlockSizes() override;
	int getBlockSize() override;
	void setBlockSize(int blockSize) override;

	void subscribe(rack::audio::Port* port) override;
	void unsubscribe(rack::audio::Port* port) override;

	bool hasSubscribers() const;

	/** Processes one interleaved block from the VST3 host.
	 * `input` and `output` are interleaved with kVst3DeviceInputs and
	 * kVst3DeviceOutputs channels respectively.
	 */
	void processFromHost(const float* input, float* output, int frames);

private:
	struct PortSnapshot;

	void publishSnapshotLocked();
	void waitForProcessing();

	float sampleRate_ = 44100.f;
	int blockSize_ = 256;
	std::mutex subscriberMutex_;
	// Only the latest immutable snapshot is retained. Subscribe/unsubscribe
	// waits for active processing before replacing and deleting the old one.
	std::unique_ptr<PortSnapshot> currentSnapshot_;
	std::atomic<const PortSnapshot*> snapshot_;
	std::atomic<int> activeProcessing_;
	std::atomic<bool> reconfigPending_;
	std::atomic<bool> disabled_;
	std::atomic<bool> hasSubscribers_;
};

/** Registers the VST3 audio driver once (process-wide). */
void registerVstAudioDriver();

/** Associates a device with a Rack Context. Called by RackInstance. The map
 * holds a weak reference; the instance owns the shared_ptr.
 */
void registerVstAudioDevice(rack::Context* context, const std::shared_ptr<VstAudioDevice>& device);
void unregisterVstAudioDevice(rack::Context* context);

} // namespace rackvst3
