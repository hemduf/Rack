#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <context.hpp>

#include "parameter_surface.h"
#include "midi_driver.h"

namespace rack {
namespace engine {
struct Engine;
}
} // namespace rack

namespace rackvst3 {

class VstAudioDevice;

/** RAII helper setting the thread-local Rack context for an adapter entry point. */
class ContextGuard {
public:
	explicit ContextGuard(rack::Context* context);
	~ContextGuard();

private:
	rack::Context* previous_;
};

struct MidiOutputEvent {
	static constexpr size_t kMaxBytes = 256;
	uint8_t bytes[kMaxBytes] = {};
	uint16_t size = 0;
	int32_t sampleOffset = 0;
};

/** One VST3 component instance.
 *
 * Owns its own Rack Context (engine, scene, patch manager, history, MIDI
 * loopback context), its virtual audio/MIDI devices, per-instance autosave
 * directory, audio scratch buffers and mapped-parameter surface.
 */
class RackInstance : public MidiOutputSink {
public:
	explicit RackInstance(int instanceId);
	~RackInstance() override;

	bool initialize();
	void shutdown();

	void prepare(double sampleRate, int maxBlockSize);
	void setActive(bool active);
	bool isActive() const { return active_; }

	/** Starts a process block: resets MIDI output collection and records the engine frame. */
	void prepareBlock(int frames);

	/** Clears the interleaved input buffer. */
	void clearInputs();

	/** Copies one planar host input channel into the interleaved Rack device input. */
	void setInputChannel(int channel, const float* data, int frames);

	/** Runs Rack's virtual audio device (or the engine if no Audio module is subscribed). */
	void runAudio(int frames);

	/** Runs audio for a sub-range `[start, start + frames)` of the current host block.
	 * Used to apply sample-accurate automation/MIDI events between sub-ranges.
	 */
	void runAudioRange(int start, int frames);

	/** Copies one interleaved Rack device output channel to a planar host output buffer. */
	void getOutputChannel(int channel, float* data, int frames) const;

	/** Injects one MIDI event with a VST3 sample offset relative to the current block. */
	void injectMidi(const rack::midi::Message& message, int sampleOffset);

	int midiOutputCount() const;
	bool getMidiOutput(int index, MidiOutputEvent* event) const;
	const MidiOutputEvent* midiOutputEvent(int index) const;

	void onMidiOutput(const rack::midi::Message& message) override;

	/** Serializes the patch (including module storage files) into a VST3 state blob. */
	bool saveState(std::vector<uint8_t>* out);
	/** Restores a VST3 state blob. */
	bool loadState(const std::vector<uint8_t>& data);

	void loadDefaultPatch();

	/** Per-instance editor view size (remembered across editor close/reopen and state reload). */
	void setEditorSize(int width, int height);
	int editorWidth() const { return editorWidth_.load(std::memory_order_relaxed); }
	int editorHeight() const { return editorHeight_.load(std::memory_order_relaxed); }
	bool hasEditorSize() const { return hasEditorSize_.load(std::memory_order_relaxed); }

	rack::Context* context() const { return context_; }
	rack::engine::Engine* engine() const { return context_ ? context_->engine : nullptr; }
	ParameterSurface& surface() { return surface_; }

	int instanceId() const { return instanceId_; }
	int sampleRate() const { return sampleRate_; }
	int maxBlockSize() const { return maxBlockSize_; }

private:
	void sanitizePatchJson(void* rootJ);
	void applyPortRewrite(void* node);

	int instanceId_;
	rack::Context* context_ = nullptr;
	VstAudioDevice* audioDevice_ = nullptr;
	VstMidiDevice* midiDevice_ = nullptr;
	ParameterSurface surface_;

	std::string tempDir_;
	std::atomic<int> editorWidth_{1024};
	std::atomic<int> editorHeight_{720};
	std::atomic<bool> hasEditorSize_{false};
	int sampleRate_ = 44100;
	int maxBlockSize_ = 256;
	bool active_ = false;
	int bufferCapacity_ = 0;
	std::vector<float> inputBuffer_;
	std::vector<float> outputBuffer_;

	// MIDI output collection (single audio producer in Rack's engine, but
	// modules can emit from UI/control paths too; keep it lock-free-ish).
	mutable std::mutex midiOutMutex_;
	std::atomic<int> midiOutCount_{0};
	static constexpr int kMaxMidiOutEvents = 1024;
	MidiOutputEvent midiOutEvents_[kMaxMidiOutEvents];
	int64_t blockStartFrame_ = 0;
	int blockFrames_ = 0;
};

} // namespace rackvst3
