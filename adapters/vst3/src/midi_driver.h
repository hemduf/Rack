#pragma once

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
 */
class VstMidiDevice {
public:
	explicit VstMidiDevice(MidiOutputSink* sink);
	~VstMidiDevice();

	/** Injects one VST3 event into Rack's MIDI input device. */
	void injectMessage(const rack::midi::Message& message);

	rack::midi::InputDevice* subscribeInput(rack::midi::Input* input);
	void unsubscribeInput(rack::midi::Input* input);
	rack::midi::OutputDevice* subscribeOutput(rack::midi::Output* output);
	void unsubscribeOutput(rack::midi::Output* output);

private:
	class InputDevice;
	class OutputDevice;
	MidiOutputSink* sink_;
	InputDevice* input_;
	OutputDevice* output_;
};

/** Registers the VST3 MIDI driver once (process-wide). */
void registerVstMidiDriver();

void registerVstMidiDevice(rack::Context* context, VstMidiDevice* device);
void unregisterVstMidiDevice(rack::Context* context);

} // namespace rackvst3
