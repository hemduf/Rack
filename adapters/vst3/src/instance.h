#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <jansson.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <context.hpp>
#include <midi.hpp>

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

/** Fixed-size POD MIDI input event for the audio block (no heap allocation). */
struct BlockMidiEvent {
	static constexpr size_t kMaxBytes = MidiOutputEvent::kMaxBytes;
	int32_t sampleOffset = 0;
	uint16_t size = 0;
	uint8_t bytes[kMaxBytes] = {};
};

/** Fixed-size POD automation event for the audio block. */
struct BlockAutomationEvent {
	int32_t sampleOffset = 0;
	uint32_t tag = 0;
	double value = 0.0;
};

/** Bounded lock-free MPMC ring for MIDI output events produced by modules on
 * the audio thread (or occasionally UI/control paths) and drained by the
 * plugin process thread. Full buffers drop the newest event.
 */
class MidiOutputRing {
public:
	static constexpr uint32_t kCapacity = 1024;
	static constexpr uint32_t kMask = kCapacity - 1;

	MidiOutputRing();
	~MidiOutputRing();

	bool push(const uint8_t* bytes, size_t size, int32_t sampleOffset);
	bool pop(MidiOutputEvent* out);
	bool peek(int index, MidiOutputEvent* out) const;
	int size() const;
	void clear();

private:
	struct Cell {
		std::atomic<uint32_t> sequence;
		MidiOutputEvent event;
		Cell();
	};
	Cell cells_[kCapacity];
	alignas(64) std::atomic<uint32_t> enqueuePos_;
	alignas(64) std::atomic<uint32_t> dequeuePos_;
};

/** Captured state used to build a VST3 state blob without holding process/UI
 * locks during archive compression.
 */
struct StateSaveCapture {
	double viewZoom = 1.0;
	double viewScrollX = 0.0;
	double viewScrollY = 0.0;
	bool hasEditorSize = false;
	int editorWidth = 1024;
	int editorHeight = 720;
	std::vector<ParameterSlotBinding> bindings;
	std::string autosavePath;
};

/** State staged outside the process/audio lock (archive extraction, JSON parse,
 * plugin loading) and committed later under the exclusive audio gate.
 */
struct StagedRackState {
	int version = 0;
	bool savedHasSize = false;
	int savedWidth = 1024;
	int savedHeight = 720;
	double savedZoom = 1.0;
	double savedScrollX = 0.0;
	double savedScrollY = 0.0;
	std::vector<ParameterSlotBinding> bindings;
	std::string stageDir;
	json_t* rootJ = nullptr;

	StagedRackState() = default;
	~StagedRackState();
	StagedRackState(const StagedRackState&) = delete;
	StagedRackState& operator=(const StagedRackState&) = delete;
};

/** One VST3 component instance.
 *
 * Owns its own Rack Context (engine, scene, patch manager, history, MIDI
 * loopback context), its virtual audio/MIDI devices, per-instance autosave
 * directory, audio scratch buffers and mapped-parameter surface.
 */
class RackInstance : public MidiOutputSink {
public:
	static constexpr int kMaxBlockMidiEvents = 512;
	static constexpr int kMaxBlockAutomationEvents = 2048;

	explicit RackInstance(int instanceId);
	~RackInstance() override;

	bool initialize();
	void shutdown();

	void prepare(double sampleRate, int maxBlockSize);
	void setActive(bool active);
	bool isActive() const { return active_; }

	int bufferCapacity() const { return bufferCapacity_; }

	/** Starts a process block: resets MIDI output collection and records the engine frame. */
	void prepareBlock(int frames);

	/** Clears the interleaved input buffer. */
	void clearInputs();

	/** Copies one planar host input channel into the interleaved Rack device input. */
	void setInputChannel(int channel, const float* data, int frames);

	/** Copies several planar host input channels into the interleaved Rack input. */
	void setInputChannels(int firstChannel, float* const* channels, int channelCount, int frames);

	/** Runs Rack's virtual audio device (or the engine if no Audio module is subscribed). */
	void runAudio(int frames);

	/** Runs audio for a sub-range `[start, start + frames)` of the current host block.
	 * Used to apply sample-accurate automation events between sub-ranges.
	 */
	void runAudioRange(int start, int frames);

	/** Copies one interleaved Rack device output channel to a planar host output buffer. */
	void getOutputChannel(int channel, float* data, int frames) const;

	/** Copies several planar Rack output channels to host output buffers. */
	void getOutputChannels(int firstChannel, float* const* channels, int channelCount, int frames) const;

	/** Injects one MIDI event with a VST3 sample offset relative to the current block. */
	void injectMidi(const rack::midi::Message& message, int sampleOffset);

	/** Block event staging (audio thread, no heap allocation). */
	void clearBlockEvents();
	bool addAutomationEvent(int sampleOffset, uint32_t tag, double value);
	bool addMidiEvent(int sampleOffset, const uint8_t* bytes, size_t size);
	void sortBlockEvents();
	int automationEventCount() const { return automationEventCount_; }
	const BlockAutomationEvent& sortedAutomationEvent(int index) const;
	int midiEventCount() const { return midiEventCount_; }
	const BlockMidiEvent& sortedMidiEvent(int index) const;

	/** Injects all staged MIDI events once per host block with their sample timestamps. */
	void injectBlockMidi();

	int midiOutputCount() const;
	bool getMidiOutput(int index, MidiOutputEvent* event) const;
	bool popMidiOutput(MidiOutputEvent* event);
	const MidiOutputEvent* midiOutputEvent(int index) const;

	void onMidiOutput(const rack::midi::Message& message) override;

	/** Serializes the patch (including module storage files) into a VST3 state blob. */
	bool saveState(std::vector<uint8_t>* out);
	/** Two-phase save: capture serializes patch metadata/disk files under the
	 * caller's UI lock; finish archive compresses outside process/UI locks.
	 */
	bool captureStateForSave(StateSaveCapture* capture);
	bool finishStateSave(const StateSaveCapture& capture, std::vector<uint8_t>* out);
	/** Restores a VST3 state blob. */
	bool loadState(const std::vector<uint8_t>& data);
	/** Two-phase load: stage extracts/parses/loads plugins without locking
	 * audio; commit applies under the exclusive audio gate.
	 */
	bool stageState(const std::vector<uint8_t>& data, StagedRackState* out);
	bool commitStagedState(StagedRackState* staged);

	void loadDefaultPatch();

	/** Per-instance editor view size (remembered across editor close/reopen and state reload). */
	void setEditorSize(int width, int height);
	int editorWidth() const { return editorWidth_.load(std::memory_order_relaxed); }
	int editorHeight() const { return editorHeight_.load(std::memory_order_relaxed); }
	bool hasEditorSize() const { return hasEditorSize_.load(std::memory_order_relaxed); }

	rack::Context* context() const { return context_; }
	rack::engine::Engine* engine() const { return context_ ? context_->engine : nullptr; }
	ParameterSurface& surface() { return surface_; }

	/** Per-instance UI mutation lock (editor render/input/state commit). */
	std::recursive_mutex& uiMutex() { return uiMutex_; }

	/** Persistent editor backend pointer (owned by editor_mac.mm, released by
	 * destroyEditorResources during instance shutdown).
	 */
	void* editorBackend() const { return editorBackend_.load(std::memory_order_acquire); }
	void setEditorBackend(void* backend) { editorBackend_.store(backend, std::memory_order_release); }

	int instanceId() const { return instanceId_; }
	int sampleRate() const { return sampleRate_; }
	int maxBlockSize() const { return maxBlockSize_; }

private:
	void sanitizePatchJson(void* rootJ);
	void applyPortRewrite(void* node);

	int instanceId_;
	rack::Context* context_ = nullptr;
	std::shared_ptr<VstAudioDevice> audioDevice_;
	std::shared_ptr<VstMidiDevice> midiDevice_;
	std::atomic<uint64_t> stageCounter_{0};
	ParameterSurface surface_;
	std::recursive_mutex uiMutex_;
	std::atomic<void*> editorBackend_{nullptr};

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

	// Preallocated per-block event staging. Only the audio process thread
	// writes/reads these; no heap allocation happens in process().
	BlockAutomationEvent automationEvents_[kMaxBlockAutomationEvents];
	uint16_t automationOrder_[kMaxBlockAutomationEvents];
	int automationEventCount_ = 0;
	BlockMidiEvent midiEvents_[kMaxBlockMidiEvents];
	uint16_t midiOrder_[kMaxBlockMidiEvents];
	int midiEventCount_ = 0;

	// MIDI output collection (lock-free ring; audio/UI producers, process drains).
	MidiOutputRing midiOutRing_;
	rack::midi::Message midiInjectScratch_;
	std::atomic<int64_t> blockStartFrame_{0};
	std::atomic<int> blockFrames_{0};
};

} // namespace rackvst3
