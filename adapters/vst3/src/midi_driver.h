#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <midi.hpp>

namespace rackvst3 {

/** Sink receiving MIDI messages emitted by Rack modules during a process block. */
class MidiOutputSink {
public:
	virtual ~MidiOutputSink() {}
	virtual void onMidiOutput(const rack::midi::Message& message) = 0;
};

/** Virtual Rack MIDI device backed by the VST3 event buses.
 *
 * One device exists per Rack Context. Device ID 0 is stable across instances;
 * the driver resolves the concrete device through the current Rack context.
 *
 * Subscriber sets are published as immutable snapshots so the audio injection
 * path never iterates a set being mutated by UI/patch edits. Subscribe and
 * unsubscribe wait for any in-flight injection (bounded, audio never blocks)
 * before replacing the snapshot, preserving pointer lifetimes.
 */
class VstMidiDevice {
public:
	explicit VstMidiDevice(MidiOutputSink* sink);
	~VstMidiDevice();

	/** Injects one VST3 event into Rack's MIDI input device. */
	void injectMessage(const rack::midi::Message& message);
	/** Stops new injections/subscriptions and waits for any in-flight one.
	 * Called while unregistering before the Rack Context is destroyed.
	 */
	void quiesce();

	rack::midi::InputDevice* subscribeInput(rack::midi::Input* input);
	void unsubscribeInput(rack::midi::Input* input);
	rack::midi::OutputDevice* subscribeOutput(rack::midi::Output* output);
	void unsubscribeOutput(rack::midi::Output* output);

private:
	class InputDevice;
	class OutputDevice;
	struct InputSnapshot;

	void publishInputSnapshotLocked();
	void waitForInjections();

	MidiOutputSink* sink_;
	InputDevice* input_;
	OutputDevice* output_;

	std::mutex subscriberMutex_;
	std::unique_ptr<InputSnapshot> currentInputSnapshot_;
	std::atomic<const InputSnapshot*> inputSnapshot_;
	std::atomic<int> activeInjections_;
	std::atomic<bool> inputReconfig_;
	std::atomic<bool> disabled_;
};

/** Registers the VST3 MIDI driver once (process-wide). */
void registerVstMidiDriver();

void registerVstMidiDevice(rack::Context* context, const std::shared_ptr<VstMidiDevice>& device);
void unregisterVstMidiDevice(rack::Context* context);

} // namespace rackvst3
