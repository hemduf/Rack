#include "plugin.h"
#include "editor.h"
#include "instance.h"
#include "parameter_surface.h"
#include "runtime.h"
#include "vst3_ids.h"

#include <app/Browser.hpp>
#include <plugin.hpp>

#include "base/source/fstreamer.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/keycodes.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/vstspeaker.h"

#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <engine/ParamQuantity.hpp>
#include <math.hpp>
#include <system.hpp>
#include <string.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

namespace rackvst3 {

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

constexpr ParamID kMidiParamBase = 0x10000;
constexpr int kMidiParamControllers = 130; // 128 CC + aftertouch + pitch bend
constexpr int kMidiParamChannels = 16;
constexpr int kMidiParamCount = kMidiParamChannels * kMidiParamControllers;

bool isMidiParam(ParamID tag) {
	return tag >= kMidiParamBase && tag < kMidiParamBase + static_cast<ParamID>(kMidiParamCount);
}

double clampNormalized(double value) {
	if (!std::isfinite(value))
		return 0.0;
	return std::clamp(value, 0.0, 1.0);
}

ParamID makeMidiParam(int channel, int controller) {
	return kMidiParamBase + static_cast<ParamID>(channel * kMidiParamControllers + controller);
}

/** Writes the MIDI bytes for an IMidiMapping controller value without allocating.
 * Returns the number of bytes written (0, 2, or 3).
 */
size_t midiParamMessageBytes(ParamID tag, double normalized, uint8_t* out) {
	if (!out || !isMidiParam(tag))
		return 0;
	int index = static_cast<int>(tag - kMidiParamBase);
	int channel = index / kMidiParamControllers;
	int controller = index % kMidiParamControllers;
	float value = static_cast<float>(std::clamp(normalized, 0.0, 1.0));
	if (controller < 128) {
		out[0] = static_cast<uint8_t>(0xB0 | (channel & 0x0f));
		out[1] = static_cast<uint8_t>(controller);
		out[2] = static_cast<uint8_t>(std::lround(value * 127.f));
		return 3;
	}
	if (controller == 128) { // channel aftertouch
		out[0] = static_cast<uint8_t>(0xD0 | (channel & 0x0f));
		out[1] = static_cast<uint8_t>(std::lround(value * 127.f));
		return 2;
	}
	if (controller == 129) { // pitch bend
		int bend = static_cast<int>(std::lround(value * 16383.f));
		bend = std::clamp(bend, 0, 16383);
		out[0] = static_cast<uint8_t>(0xE0 | (channel & 0x0f));
		out[1] = static_cast<uint8_t>(bend & 0x7f);
		out[2] = static_cast<uint8_t>((bend >> 7) & 0x7f);
		return 3;
	}
	return 0;
}

/** Converts a VST3 event into fixed-size MIDI bytes (no heap allocation). */
size_t eventToMidiBytes(const Event& event, uint8_t* out, size_t capacity) {
	if (!out || capacity < 3)
		return 0;
	switch (event.type) {
		case Event::kNoteOnEvent: {
			int channel = event.noteOn.channel & 0x0f;
			int pitch = std::clamp<int>(event.noteOn.pitch, 0, 127);
			int velocity = std::clamp<int>(static_cast<int>(std::lround(event.noteOn.velocity * 127.f)), 0, 127);
			if (velocity == 0) {
				out[0] = static_cast<uint8_t>(0x80 | channel);
				out[1] = static_cast<uint8_t>(pitch);
				out[2] = 0;
			}
			else {
				out[0] = static_cast<uint8_t>(0x90 | channel);
				out[1] = static_cast<uint8_t>(pitch);
				out[2] = static_cast<uint8_t>(velocity);
			}
			return 3;
		}
		case Event::kNoteOffEvent: {
			int channel = event.noteOff.channel & 0x0f;
			int pitch = std::clamp<int>(event.noteOff.pitch, 0, 127);
			int velocity = std::clamp<int>(static_cast<int>(std::lround(event.noteOff.velocity * 127.f)), 0, 127);
			out[0] = static_cast<uint8_t>(0x80 | channel);
			out[1] = static_cast<uint8_t>(pitch);
			out[2] = static_cast<uint8_t>(velocity);
			return 3;
		}
		case Event::kPolyPressureEvent: {
			int channel = event.polyPressure.channel & 0x0f;
			int pitch = std::clamp<int>(event.polyPressure.pitch, 0, 127);
			int pressure = std::clamp<int>(static_cast<int>(std::lround(event.polyPressure.pressure * 127.f)), 0, 127);
			out[0] = static_cast<uint8_t>(0xA0 | channel);
			out[1] = static_cast<uint8_t>(pitch);
			out[2] = static_cast<uint8_t>(pressure);
			return 3;
		}
		case Event::kDataEvent: {
			if (event.data.type != DataEvent::kMidiSysEx || !event.data.bytes || event.data.size == 0)
				return 0;
			size_t size = std::min<size_t>(event.data.size, capacity);
			std::memcpy(out, event.data.bytes, size);
			return size;
		}
		case Event::kLegacyMIDICCOutEvent: {
			int channel = event.midiCCOut.channel & 0x0f;
			int ctrl = event.midiCCOut.controlNumber;
			int value = event.midiCCOut.value & 0x7f;
			int value2 = event.midiCCOut.value2 & 0x7f;
			if (ctrl < 128) {
				out[0] = static_cast<uint8_t>(0xB0 | channel);
				out[1] = static_cast<uint8_t>(ctrl);
				out[2] = static_cast<uint8_t>(value);
				return 3;
			}
			if (ctrl == kAfterTouch) {
				out[0] = static_cast<uint8_t>(0xD0 | channel);
				out[1] = static_cast<uint8_t>(value);
				return 2;
			}
			if (ctrl == kPitchBend) {
				out[0] = static_cast<uint8_t>(0xE0 | channel);
				out[1] = static_cast<uint8_t>(value);
				out[2] = static_cast<uint8_t>(value2);
				return 3;
			}
			return 0;
		}
		default:
			return 0;
	}
}

/** Runs a host operation that mutates Rack's process-global UI state.
 *
 * If a native editor is attached, marshal the operation to the main thread so
 * it serializes with main-thread editor ticks/draws (editor_mac.mm's
 * attach/detach also synchronize on globalUiMutex). If no editor is attached,
 * run inline while holding globalUiMutex across the hasAttachedEditors check
 * and the whole operation, so an editor attach cannot start rendering in the
 * middle of a background host call. This also avoids dispatching to a main
 * thread that may not be pumping a run loop in headless hosts.
 */
void runGlobalUiTask(const std::function<void()>& task) {
	if (!task)
		return;
	bool marshalToMain = false;
	{
		// Hold globalUiMutex across the attached-editor check and the inline
		// operation so attach/detach (which also take it) cannot interleave.
		std::lock_guard<std::recursive_mutex> checkLock(Runtime::get().globalUiMutex());
		if (Runtime::get().hasAttachedEditors())
			marshalToMain = true;
		else
			task();
	}
	if (marshalToMain) {
		// Acquire globalUiMutex outside the inner locks on the main thread so
		// the lock order is always globalUiMutex -> task locks. This avoids a
		// lock-order inversion with an inline task that already holds the
		// global lock while waiting for controlLock_.
		Runtime::runOnMainThread([task]() {
			std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
			task();
		});
	}
}

bool midiToEvent(const MidiOutputEvent& source, Event* event) {
	if (!event || source.size == 0)
		return false;
	const uint8_t* bytes = source.bytes;
	uint8_t status = bytes[0];
	uint8_t type = status & 0xf0;
	int channel = status & 0x0f;
	*event = Event{};
	if (type == 0x80 && source.size >= 3) {
		event->type = Event::kNoteOffEvent;
		event->noteOff.channel = static_cast<int16>(channel);
		event->noteOff.pitch = static_cast<int16>(bytes[1] & 0x7f);
		event->noteOff.velocity = (bytes[2] & 0x7f) / 127.f;
		event->noteOff.noteId = -1;
		return true;
	}
	if (type == 0x90 && source.size >= 3) {
		int velocity = bytes[2] & 0x7f;
		if (velocity == 0) {
			event->type = Event::kNoteOffEvent;
			event->noteOff.channel = static_cast<int16>(channel);
			event->noteOff.pitch = static_cast<int16>(bytes[1] & 0x7f);
			event->noteOff.velocity = 0.f;
			event->noteOff.noteId = -1;
		}
		else {
			event->type = Event::kNoteOnEvent;
			event->noteOn.channel = static_cast<int16>(channel);
			event->noteOn.pitch = static_cast<int16>(bytes[1] & 0x7f);
			event->noteOn.velocity = velocity / 127.f;
			event->noteOn.noteId = -1;
		}
		return true;
	}
	if (type == 0xA0 && source.size >= 3) {
		event->type = Event::kPolyPressureEvent;
		event->polyPressure.channel = static_cast<int16>(channel);
		event->polyPressure.pitch = static_cast<int16>(bytes[1] & 0x7f);
		event->polyPressure.pressure = (bytes[2] & 0x7f) / 127.f;
		event->polyPressure.noteId = -1;
		return true;
	}
	if (type == 0xB0 && source.size >= 3) {
		event->type = Event::kLegacyMIDICCOutEvent;
		event->midiCCOut.controlNumber = bytes[1] & 0x7f;
		event->midiCCOut.channel = static_cast<int8>(channel);
		event->midiCCOut.value = static_cast<int8>(bytes[2] & 0x7f);
		event->midiCCOut.value2 = 0;
		return true;
	}
	if (type == 0xD0 && source.size >= 2) {
		event->type = Event::kLegacyMIDICCOutEvent;
		event->midiCCOut.controlNumber = static_cast<uint8>(kAfterTouch);
		event->midiCCOut.channel = static_cast<int8>(channel);
		event->midiCCOut.value = static_cast<int8>(bytes[1] & 0x7f);
		event->midiCCOut.value2 = 0;
		return true;
	}
	if (type == 0xE0 && source.size >= 3) {
		event->type = Event::kLegacyMIDICCOutEvent;
		event->midiCCOut.controlNumber = static_cast<uint8>(kPitchBend);
		event->midiCCOut.channel = static_cast<int8>(channel);
		event->midiCCOut.value = static_cast<int8>(bytes[1] & 0x7f);
		event->midiCCOut.value2 = static_cast<int8>(bytes[2] & 0x7f);
		return true;
	}
	if (status == 0xF0 || status == 0xF7) {
		event->type = Event::kDataEvent;
		event->data.type = DataEvent::kMidiSysEx;
		event->data.size = static_cast<uint32>(source.size);
		event->data.bytes = bytes;
		return true;
	}
	return false;
}

std::string formatParamValue(rack::engine::ParamQuantity* pq, float plainValue) {
	if (!pq)
		return "";
	if (rack::engine::SwitchQuantity* sq = dynamic_cast<rack::engine::SwitchQuantity*>(pq)) {
		int index = static_cast<int>(std::floor(plainValue - sq->getMinValue()));
		if (0 <= index && index < static_cast<int>(sq->labels.size()))
			return sq->labels[index];
	}
	float displayValue = plainValue;
	if (pq->displayBase < 0.f) {
		if (displayValue > 0.f)
			displayValue = std::log(displayValue) / std::log(-pq->displayBase);
	}
	else if (pq->displayBase > 0.f) {
		displayValue = std::pow(pq->displayBase, displayValue);
	}
	displayValue = displayValue * pq->displayMultiplier + pq->displayOffset;
	std::string text = rack::string::f("%.*g", pq->getDisplayPrecision(), rack::math::normalizeZero(displayValue));
	return text + pq->getUnit();
}

bool parseParamDisplayValue(rack::engine::ParamQuantity* pq, const std::string& input, float* plainOut) {
	if (!pq || !plainOut)
		return false;
	std::string text = input;
	size_t start = text.find_first_not_of(" \t\r\n");
	if (start == std::string::npos)
		return false;
	size_t end = text.find_last_not_of(" \t\r\n");
	text = text.substr(start, end - start + 1);
	if (auto sq = dynamic_cast<rack::engine::SwitchQuantity*>(pq)) {
		for (size_t i = 0; i < sq->labels.size(); i++) {
			std::string label = sq->labels[i];
			if (label == text) {
				*plainOut = sq->getMinValue() + static_cast<float>(i);
				return true;
			}
		}
	}
	std::string unit = pq->getUnit();
	size_t unitPos = !unit.empty() ? text.rfind(unit) : std::string::npos;
	if (unitPos != std::string::npos && unitPos > 0)
		text = text.substr(0, unitPos);
	char* parseEnd = nullptr;
	double displayValue = std::strtod(text.c_str(), &parseEnd);
	if (parseEnd == text.c_str() || !std::isfinite(displayValue))
		return false;
	double multiplier = pq->displayMultiplier != 0.f ? pq->displayMultiplier : 1.0;
	double baseDisplayed = (displayValue - pq->displayOffset) / multiplier;
	double plain = baseDisplayed;
	if (pq->displayBase < 0.f) {
		if (baseDisplayed < -1000.0 || baseDisplayed > 1000.0)
			return false;
		plain = std::pow(static_cast<double>(-pq->displayBase), baseDisplayed);
	}
	else if (pq->displayBase > 0.f) {
		if (baseDisplayed <= 0.0)
			return false;
		plain = std::log(baseDisplayed) / std::log(static_cast<double>(pq->displayBase));
	}
	if (!std::isfinite(plain))
		return false;
	*plainOut = static_cast<float>(plain);
	return true;
}

std::vector<uint8_t> readStream(IBStream* stream) {
	std::vector<uint8_t> data;
	if (!stream)
		return data;
	uint8_t chunk[4096];
	while (true) {
		int32 bytesRead = 0;
		tresult result = stream->read(chunk, sizeof(chunk), &bytesRead);
		if (bytesRead > 0)
			data.insert(data.end(), chunk, chunk + bytesRead);
		if (result != kResultOk || bytesRead <= 0)
			break;
	}
	return data;
}

bool writeStream(IBStream* stream, const std::vector<uint8_t>& data) {
	if (!stream)
		return false;
	size_t offset = 0;
	while (offset < data.size()) {
		int32 chunk = static_cast<int32>(std::min<size_t>(data.size() - offset, 1 << 20));
		int32 written = 0;
		if (stream->write(const_cast<uint8_t*>(data.data() + offset), chunk, &written) != kResultOk)
			return false;
		if (written <= 0)
			return false;
		offset += static_cast<size_t>(written);
	}
	return true;
}

} // namespace

static void silenceProcessOutputs(ProcessData& data) {
	if (!data.outputs || data.numSamples <= 0)
		return;
	for (int32 b = 0; b < data.numOutputs; b++) {
		AudioBusBuffers& bus = data.outputs[b];
		if (bus.channelBuffers32) {
			for (int32 c = 0; c < bus.numChannels; c++) {
				if (bus.channelBuffers32[c])
					std::memset(bus.channelBuffers32[c], 0, sizeof(float) * static_cast<size_t>(data.numSamples));
			}
		}
		bus.silenceFlags = 0;
	}
}

class RackVst3Processor : public SingleComponentEffect,
                          public IMidiMapping,
                          public EditorHost {
public:
	explicit RackVst3Processor(bool instrument) : instrument_(instrument) {}
	~RackVst3Processor() override {
		terminate();
	}

	static FUnknown* createFx(void*) {
		return static_cast<IAudioProcessor*>(new RackVst3Processor(false));
	}

	static FUnknown* createInstrument(void*) {
		return static_cast<IAudioProcessor*>(new RackVst3Processor(true));
	}

	//--- IPluginBase / IComponent / IAudioProcessor
	tresult PLUGIN_API initialize(FUnknown* context) override {
		tresult result = SingleComponentEffect::initialize(context);
		if (result != kResultOk)
			return result;

		if (!Runtime::get().init())
			return kResultFalse;
		// Reserve the instance before initialization starts so a concurrent
		// last-instance release cannot stop shared services underneath us.
		Runtime::get().retainInstance();
		instanceRetained_ = true;

		// Main audio I/O defaults to 7.1 (8 channels). Hosts may negotiate other
		// standard arrangements through setBusArrangements().
		addAudioInput(STR16("Main In"), SpeakerArr::k71Music);
		addAudioInput(STR16("Sidechain"), SpeakerArr::kStereo, kAux, 0);
		addAudioOutput(STR16("Main Out"), SpeakerArr::k71Music);
		addEventInput(STR16("MIDI In"), 16);
		addEventOutput(STR16("MIDI Out"), 16);

		mainInputChannels_ = 8;
		auxInputChannels_ = 2;
		mainOutputChannels_ = 8;

		// Fixed pool of 1024 automation slots (like Rack Pro's automation
		// targets). Slots are hidden/read-only while unassigned, and become
		// automatable when a module parameter is assigned to them.
		for (int i = 0; i < kAutomationSlotCount; i++) {
			String128 title;
			std::string name = "Unused";
			StringConvert::convert(name, title);
			parameters.addParameter(title, nullptr, 0, 0.0,
			                        ParameterInfo::kIsHidden | ParameterInfo::kIsReadOnly,
			                        static_cast<ParamID>(i), kRootUnitId, title);
		}
		// Hidden MIDI-controller bank used only by IMidiMapping: hosts convert
		// incoming MIDI CC, channel aftertouch and pitch bend into parameter
		// changes carrying these IDs.
		for (int channel = 0; channel < kMidiParamChannels; channel++) {
			for (int controller = 0; controller < kMidiParamControllers; controller++) {
				String128 title;
				std::string name;
				if (controller < 128)
					name = "MIDI Ch " + std::to_string(channel + 1) + " CC " + std::to_string(controller);
				else if (controller == 128)
					name = "MIDI Ch " + std::to_string(channel + 1) + " Aftertouch";
				else
					name = "MIDI Ch " + std::to_string(channel + 1) + " Pitch Bend";
				StringConvert::convert(name, title);
				parameters.addParameter(title, nullptr, 0, 0.0, ParameterInfo::kIsHidden,
				                        makeMidiParam(channel, controller), kRootUnitId, title);
			}
		}

		// Scene/ModuleWidget construction touches Rack's process-global UI
		// caches (SVG/icon tables, fonts). Marshal it to the main thread so it
		// is serialized with editor rendering without holding a global lock
		// across the frame. globalUiMutex is retained for non-macOS hosts (no
		// native editor) and as a guard for any off-main paths.
		bool initialized = false;
		auto initializeTask = [&]() {
			std::unique_lock<std::shared_mutex> controlLock(controlLock_);
			std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
			try {
				Runtime::enforcePluginSettings();
				instance_ = std::make_unique<RackInstance>(Runtime::get().allocateInstanceId());
				if (instance_->initialize()) {
					instanceAtomic_.store(instance_.get(), std::memory_order_release);
					initialized = true;
				}
				else {
					instance_.reset();
				}
			}
			catch (const std::exception& e) {
				WARN("Could not create Rack instance: %s", e.what());
				instanceAtomic_.store(nullptr, std::memory_order_release);
				instance_.reset();
			}
			catch (...) {
				WARN("Could not create Rack instance: unknown exception");
				instanceAtomic_.store(nullptr, std::memory_order_release);
				instance_.reset();
			}
		};
		runGlobalUiTask(initializeTask);
		if (!initialized) {
			if (instanceRetained_) {
				instanceRetained_ = false;
				Runtime::get().releaseInstance();
			}
			return kResultFalse;
		}
		stateLoaded_.store(false, std::memory_order_release);
		syncParametersFromRack(false, true);
		notifyParameterMetadataChanged(false);
		Runtime::get().startBackgroundPluginLoading();
		return kResultOk;
	}

	tresult PLUGIN_API terminate() override {
		std::vector<IPlugView*> views;
		{
			std::lock_guard<std::mutex> lock(editorViewsMutex_);
			views.assign(activeEditorViews_.begin(), activeEditorViews_.end());
			for (IPlugView* view : views)
				view->addRef();
			activeEditorViews_.clear();
		}
		for (IPlugView* view : views) {
			detachEditorView(view);
			view->release();
		}
		// Destroy persistent editor resources on the main thread while the
		// Rack context is still alive. Do this without holding control/global
		// locks so dispatch_sync(main) cannot deadlock a main-thread host call.
		RackInstance* instanceForDestroy = instanceAtomic_.load(std::memory_order_acquire);
		if (instanceForDestroy)
			destroyEditorResources(instanceForDestroy);
		bool hadInstance = false;
		auto shutdownTask = [&]() {
			std::unique_lock<std::shared_mutex> controlLock(controlLock_);
			if (instance_) {
				ExclusiveAudioGuard gate(this);
				{
					// Scene/widget destruction mutates global icon/SVG caches;
					// on macOS runOnMainThread serializes it with editor draws.
					std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
					hadInstance = true;
					instanceAtomic_.store(nullptr, std::memory_order_release);
					instance_->shutdown();
					instance_.reset();
				}
			}
		};
		runGlobalUiTask(shutdownTask);
		if (instanceRetained_) {
			instanceRetained_ = false;
			Runtime::get().releaseInstance();
		}
		(void) hadInstance;
		return SingleComponentEffect::terminate();
	}

	tresult PLUGIN_API setActive(TBool state) override {
		{
			std::unique_lock<std::shared_mutex> controlLock(controlLock_);
			ExclusiveAudioGuard gate(this);
			if (instance_)
				instance_->setActive(state != 0);
		}
		return SingleComponentEffect::setActive(state);
	}

	tresult PLUGIN_API setProcessing(TBool state) override {
		processing_ = state != 0;
		return kResultOk;
	}

	tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
		tresult result = SingleComponentEffect::setupProcessing(setup);
		if (result != kResultOk)
			return result;
		std::unique_lock<std::shared_mutex> controlLock(controlLock_);
		ExclusiveAudioGuard gate(this);
		sampleRate_ = setup.sampleRate;
		maxBlockSize_ = setup.maxSamplesPerBlock;
		if (instance_)
			instance_->prepare(setup.sampleRate, setup.maxSamplesPerBlock);
		return kResultOk;
	}

	tresult PLUGIN_API canProcessSampleSize(int32 symbolicSampleSize) override {
		return symbolicSampleSize == kSample32 ? kResultTrue : kResultFalse;
	}

	tresult PLUGIN_API setBusArrangements(SpeakerArrangement* inputs, int32 numIns,
	                                      SpeakerArrangement* outputs, int32 numOuts) override {
		if (!inputs || !outputs || numOuts != 1 || numIns < 1 || numIns > 2)
			return kResultFalse;
		int mainIn = SpeakerArr::getChannelCount(inputs[0]);
		int mainOut = SpeakerArr::getChannelCount(outputs[0]);
		if (mainIn < 1 || mainIn > kRackMaxChannels || mainOut < 1 || mainOut > kRackMaxChannels)
			return kResultFalse;
		int aux = 0;
		if (numIns == 2) {
			aux = SpeakerArr::getChannelCount(inputs[1]);
			if (aux < 0 || aux > kSidechainMaxChannels)
				return kResultFalse;
		}
		std::unique_lock<std::shared_mutex> controlLock(controlLock_);
		ExclusiveAudioGuard gate(this);
		tresult result = SingleComponentEffect::setBusArrangements(inputs, numIns, outputs, numOuts);
		if (result != kResultOk)
			return result;
		mainInputChannels_ = mainIn;
		auxInputChannels_ = aux;
		mainOutputChannels_ = mainOut;
		return kResultOk;
	}

	uint32 PLUGIN_API getLatencySamples() override {
		return 0;
	}

	uint32 PLUGIN_API getTailSamples() override {
		return 0;
	}

	tresult PLUGIN_API process(ProcessData& data) override {
		// Audio-thread gate: no blocking lock. Exclusive control operations set
		// exclusivePending_, pause audio for the duration of the mutation, and
		// wait for activeAudio_ to reach zero. Seq_cst ordering guarantees that
		// a process block either runs before the mutation or sees the pending flag.
		if (exclusivePending_.load(std::memory_order_seq_cst)) {
			silenceProcessOutputs(data);
			return kResultOk;
		}
		activeAudio_.fetch_add(1, std::memory_order_seq_cst);
		struct AudioExitGuard {
			std::atomic<int>& count;
			~AudioExitGuard() { count.fetch_sub(1, std::memory_order_seq_cst); }
		} audioExit{activeAudio_};

		if (exclusivePending_.load(std::memory_order_seq_cst) || !instance_ || !instance_->context() ||
		    !processing_.load(std::memory_order_acquire) || !instance_->isActive()) {
			silenceProcessOutputs(data);
			return kResultOk;
		}

		RackInstance* instance = instance_.get();
		ContextGuard guard(instance->context());
		uint32_t fpuFlags = rack::system::getFpuFlags();
		int hostFrames = data.numSamples;
		if (hostFrames <= 0) {
			rack::system::setFpuFlags(fpuFlags);
			return kResultOk;
		}
		int frames = std::min(hostFrames, instance->bufferCapacity());
		if (frames <= 0) {
			silenceProcessOutputs(data);
			rack::system::setFpuFlags(fpuFlags);
			return kResultOk;
		}
		instance->prepareBlock(frames);

		int maxOffset = std::max(0, frames - 1);
		// Collect sample-accurate automation, MIDI-controller and MIDI events
		// into fixed POD block buffers (no heap allocation, no Message vectors).
		if (IParameterChanges* changes = data.inputParameterChanges) {
			int32 count = changes->getParameterCount();
			for (int32 i = 0; i < count; i++) {
				IParamValueQueue* queue = changes->getParameterData(i);
				if (!queue)
					continue;
				ParamID tag = queue->getParameterId();
				int32 points = queue->getPointCount();
				if (points <= 0)
					continue;
				if (tag < static_cast<ParamID>(kAutomationSlotCount)) {
					for (int32 p = 0; p < points; p++) {
						int32 offset = 0;
						ParamValue value = 0.0;
						if (queue->getPoint(p, offset, value) != kResultTrue)
							continue;
						instance->addAutomationEvent(std::clamp(offset, 0, maxOffset),
						                             static_cast<uint32_t>(tag), value);
					}
				}
				else if (isMidiParam(tag)) {
					for (int32 p = 0; p < points; p++) {
						int32 offset = 0;
						ParamValue value = 0.0;
						if (queue->getPoint(p, offset, value) != kResultTrue)
							continue;
						uint8_t bytes[3];
						size_t size = midiParamMessageBytes(tag, value, bytes);
						if (size > 0) {
							instance->addMidiEvent(std::clamp(offset, 0, maxOffset), bytes, size);
						}
					}
				}
			}
		}

		// Host MIDI events.
		if (IEventList* eventsList = data.inputEvents) {
			int32 count = eventsList->getEventCount();
			for (int32 i = 0; i < count; i++) {
				Event event{};
				if (eventsList->getEvent(i, event) != kResultOk || event.busIndex != 0)
					continue;
				uint8_t bytes[BlockMidiEvent::kMaxBytes];
				size_t size = eventToMidiBytes(event, bytes, sizeof(bytes));
				if (size > 0) {
					int offset = std::clamp(static_cast<int>(event.sampleOffset), 0, maxOffset);
					instance->addMidiEvent(offset, bytes, size);
				}
			}
		}

		// Audio buses: copy planar host channels into the interleaved Rack input.
		instance->clearInputs();
		if (data.numInputs > 0 && data.inputs) {
			AudioBusBuffers& bus = data.inputs[0];
			int channels = std::clamp(std::min(static_cast<int>(bus.numChannels), mainInputChannels_),
			                          0, kRackMaxChannels);
			if (bus.channelBuffers32 && channels > 0) {
				float* ptrs[kRackMaxChannels];
				for (int c = 0; c < channels; c++)
					ptrs[c] = bus.channelBuffers32[c];
				instance->setInputChannels(0, ptrs, channels, frames);
			}
		}
		if (data.numInputs > 1 && data.inputs) {
			AudioBusBuffers& bus = data.inputs[1];
			int channels = std::clamp(std::min(static_cast<int>(bus.numChannels), auxInputChannels_),
			                          0, kSidechainMaxChannels);
			if (bus.channelBuffers32 && channels > 0) {
				float* ptrs[kSidechainMaxChannels];
				for (int c = 0; c < channels; c++)
					ptrs[c] = bus.channelBuffers32[c];
				instance->setInputChannels(kSidechainChannelOffset, ptrs, channels, frames);
			}
		}

		// Sort events and inject MIDI once per host block with timestamps.
		// MIDI modules (InputQueue) honor the frame timestamp during engine
		// stepping, so MIDI events no longer split the audio block.
		instance->sortBlockEvents();
		instance->injectBlockMidi();

		// Render, splitting only at automation sample offsets (bounded).
		int cursor = 0;
		int automationCount = instance->automationEventCount();
		for (int i = 0; i < automationCount; i++) {
			const BlockAutomationEvent& event = instance->sortedAutomationEvent(i);
			int offset = std::clamp(static_cast<int>(event.sampleOffset), 0, maxOffset);
			if (offset > cursor) {
				instance->runAudioRange(cursor, offset - cursor);
				cursor = offset;
			}
			int tag = static_cast<int>(event.tag);
			// Audio thread: update only the lock-free normalized mirror and
			// Rack's parameter surface. Never touch the VST3 SDK Parameter
			// objects here; control/editor threads sync them under
			// parameterMutex_ from the mirror.
			storeSlotNormalized(tag, event.value);
			instance->surface().setNormalized(tag, event.value);
		}
		if (cursor < frames)
			instance->runAudioRange(cursor, frames - cursor);

		// Audio outputs: copy planar Rack outputs; zero unprocessed/clamped tails.
		if (data.numOutputs > 0 && data.outputs) {
			AudioBusBuffers& bus = data.outputs[0];
			int busChannels = std::max(0, static_cast<int>(bus.numChannels));
			int channels = std::clamp(std::min(busChannels, mainOutputChannels_), 0, kRackMaxChannels);
			if (bus.channelBuffers32) {
				float* ptrs[kRackMaxChannels];
				for (int c = 0; c < channels; c++)
					ptrs[c] = bus.channelBuffers32[c];
				if (channels > 0)
					instance->getOutputChannels(0, ptrs, channels, frames);
				if (frames < hostFrames) {
					for (int c = 0; c < channels; c++) {
						if (bus.channelBuffers32[c])
							std::memset(bus.channelBuffers32[c] + frames, 0,
							            sizeof(float) * static_cast<size_t>(hostFrames - frames));
					}
				}
				for (int c = channels; c < busChannels; c++) {
					if (bus.channelBuffers32[c])
						std::memset(bus.channelBuffers32[c], 0, sizeof(float) * static_cast<size_t>(hostFrames));
				}
			}
			bus.silenceFlags = 0;
			for (int b = 1; b < data.numOutputs; b++) {
				AudioBusBuffers& extra = data.outputs[b];
				if (extra.channelBuffers32) {
					for (int c = 0; c < extra.numChannels; c++) {
						if (extra.channelBuffers32[c])
							std::memset(extra.channelBuffers32[c], 0, sizeof(float) * static_cast<size_t>(hostFrames));
					}
				}
				extra.silenceFlags = 0;
			}
		}

		// MIDI output events: drain the lock-free ring.
		if (data.outputEvents) {
			MidiOutputEvent output;
			while (instance->popMidiOutput(&output)) {
				Event event{};
				if (!midiToEvent(output, &event))
					continue;
				event.busIndex = 0;
				event.sampleOffset = output.sampleOffset;
				data.outputEvents->addEvent(event);
			}
		}

		rack::system::setFpuFlags(fpuFlags);
		return kResultOk;
	}

	//--- IComponent state
	tresult PLUGIN_API setState(IBStream* state) override {
		if (!state)
			return kResultFalse;
		std::vector<uint8_t> data = readStream(state);
		if (data.empty())
			return kResultOk;

		StagedRackState staged;
		{
			// Stage disk extraction, JSON parse and plugin loading while
			// holding only a shared control lock: audio keeps processing and
			// staging never blocks on the main thread. Each stage has a unique
			// per-instance directory, so concurrent setState calls cannot
			// overwrite each other's staged files; no stage mutex is held
			// across the main-thread dispatch below.
			std::shared_lock<std::shared_mutex> controlLock(controlLock_);
			if (!instance_)
				return kResultFalse;
			if (!instance_->stageState(data, &staged))
				return kResultFalse;
		}
		// Patch clear/build creates and destroys ModuleWidgets, which touches
		// Rack's process-global SVG/icon caches. Run the commit and parameter
		// sync on the main thread so they serialize with editor draws. Do not
		// hold stateMutex_ or any other blocking lock across runGlobalUiTask:
		// a main-thread setState/getState can run concurrently with this
		// off-main caller without lock-order inversion.
		bool commitOk = false;
		auto commitTask = [&]() {
			// Serialize commits/saves per instance; acquired inside the main
			// task so it is never held across a dispatch to another thread.
			std::lock_guard<std::mutex> stateLock(stateMutex_);
			std::unique_lock<std::shared_mutex> controlLock(controlLock_);
			if (!instance_)
				return;
			RackInstance* instance = instance_.get();
			{
				ExclusiveAudioGuard gate(this);
				std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
				std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
				if (!instance->commitStagedState(&staged))
					return;
				stateLoaded_.store(true, std::memory_order_release);
			}
			// Parameter object sync outside audio/global locks, but under
			// the per-instance UI lock so editor edits cannot race it.
			{
				std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
				syncParametersFromRack(false, true);
			}
			commitOk = true;
		};
		runGlobalUiTask(commitTask);
		if (!commitOk)
			return kResultFalse;
		// Host callbacks outside all locks (including stateMutex_).
		flushPendingHostActions();
		notifyParameterMetadataChanged(true);
		bool hasSize = false;
		int width = 0;
		int height = 0;
		{
			std::shared_lock<std::shared_mutex> controlLock(controlLock_);
			if (instance_ && instance_->hasEditorSize()) {
				hasSize = true;
				width = instance_->editorWidth();
				height = instance_->editorHeight();
			}
		}
		if (hasSize) {
			std::vector<IPlugView*> views;
			{
				std::lock_guard<std::mutex> lock(editorViewsMutex_);
				views.assign(activeEditorViews_.begin(), activeEditorViews_.end());
				for (IPlugView* view : views)
					view->addRef();
			}
			for (IPlugView* view : views) {
				requestEditorViewSize(view, width, height);
				view->release();
			}
		}
		return kResultOk;
	}

	tresult PLUGIN_API getState(IBStream* state) override {
		if (!state)
			return kResultFalse;
		std::vector<uint8_t> data;
		{
			std::lock_guard<std::mutex> stateLock(stateMutex_);
			std::shared_lock<std::shared_mutex> controlLock(controlLock_);
			if (!instance_)
				return kResultFalse;
			RackInstance* instance = instance_.get();
			StateSaveCapture capture;
			{
				// Pause process() for the capture itself (module onSave/JSON
				// serialization mutates module state) and take the per-instance
				// UI lock. The audio gate is released before archive compression.
				ExclusiveAudioGuard gate(this);
				std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
				if (!instance->captureStateForSave(&capture))
					return kResultFalse;
			}
			// Archive compression runs without UI/global/audio-exclusive locks;
			// the shared control lock keeps the instance alive for teardown.
			if (!instance->finishStateSave(capture, &data))
				return kResultFalse;
		}
		return writeStream(state, data) ? kResultOk : kResultFalse;
	}

	//--- IEditController state (single component)
	tresult PLUGIN_API setEditorState(IBStream* state) override {
		if (!stateLoaded_.load(std::memory_order_acquire))
			return setState(state);
		return kResultOk;
	}

	tresult PLUGIN_API getEditorState(IBStream* state) override {
		return getState(state);
	}

	tresult PLUGIN_API setComponentState(IBStream* state) override {
		if (!stateLoaded_.load(std::memory_order_acquire))
			return setState(state);
		return kResultOk;
	}

	//--- IEditController parameters
	tresult PLUGIN_API getParameterInfo(int32 paramIndex, ParameterInfo& info) override {
		tresult result = SingleComponentEffect::getParameterInfo(paramIndex, info);
		if (result != kResultTrue)
			return result;
		if (info.id >= static_cast<ParamID>(kAutomationSlotCount))
			return result;
		std::shared_ptr<const ParameterSnapshot> snap;
		{
			std::shared_lock<std::shared_mutex> controlLock(controlLock_);
			if (instance_)
				snap = instance_->surface().snapshot();
		}
		const ParameterSlotInfo* slot =
		    (snap && info.id < static_cast<ParamID>(ParameterSurface::kSlotCount))
		        ? &snap->slots[static_cast<int>(info.id)]
		        : nullptr;
		if (!slot || !slot->active) {
			StringConvert::convert("Unused", info.title);
			StringConvert::convert("Unused", info.shortTitle);
			StringConvert::convert("", info.units);
			info.stepCount = 0;
			info.defaultNormalizedValue = 0.0;
			info.flags = ParameterInfo::kIsHidden | ParameterInfo::kIsReadOnly;
			info.unitId = kRootUnitId;
			return result;
		}
		StringConvert::convert(slot->title, info.title);
		StringConvert::convert(slot->title, info.shortTitle);
		StringConvert::convert(slot->unit, info.units);
		float range = slot->maxValue - slot->minValue;
		if (slot->snap && range >= 1.f)
			info.stepCount = std::max(1, static_cast<int>(std::lround(range)));
		else
			info.stepCount = kStepCountContinuous;
		if (range > 0.f)
			info.defaultNormalizedValue = std::clamp(static_cast<double>(slot->defaultValue - slot->minValue) / range, 0.0, 1.0);
		else
			info.defaultNormalizedValue = 0.0;
		info.flags = ParameterInfo::kCanAutomate;
		info.unitId = kRootUnitId;
		return result;
	}

	tresult PLUGIN_API getParamStringByValue(ParamID tag, ParamValue valueNormalized, String128 string) override {
		if (tag < static_cast<ParamID>(kAutomationSlotCount)) {
			std::shared_lock<std::shared_mutex> controlLock(controlLock_);
			RackInstance* instance = instance_.get();
			if (instance) {
				std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
				std::shared_ptr<const ParameterSnapshot> snap = instance->surface().snapshot();
				if (snap) {
					const ParameterSlotInfo& slot = snap->slots[static_cast<int>(tag)];
					if (!slot.active) {
						StringConvert::convert("Unused", string);
						return kResultOk;
					}
					if (instance->context()) {
						ContextGuard guard(instance->context());
						rack::engine::Module* module =
						    instance->engine() ? instance->engine()->getModule(slot.moduleId) : nullptr;
						if (module && slot.paramId >= 0 && slot.paramId < static_cast<int>(module->paramQuantities.size())) {
							rack::engine::ParamQuantity* pq = module->paramQuantities[slot.paramId];
							if (pq) {
								float plain = slot.minValue + static_cast<float>(valueNormalized) * (slot.maxValue - slot.minValue);
								if (pq->snapEnabled)
									plain = std::round(plain);
								std::string text = formatParamValue(pq, plain);
								StringConvert::convert(text, string);
								return kResultOk;
							}
						}
					}
				}
			}
		}
		std::lock_guard<std::mutex> paramLock(parameterMutex_);
		return SingleComponentEffect::getParamStringByValue(tag, valueNormalized, string);
	}

	tresult PLUGIN_API getParamValueByString(ParamID tag, TChar* string, ParamValue& valueNormalized) override {
		if (tag < static_cast<ParamID>(kAutomationSlotCount)) {
			std::shared_lock<std::shared_mutex> controlLock(controlLock_);
			RackInstance* instance = instance_.get();
			if (instance) {
				std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
				std::shared_ptr<const ParameterSnapshot> snap = instance->surface().snapshot();
				if (!snap)
					return kResultFalse;
				const ParameterSlotInfo& slot = snap->slots[static_cast<int>(tag)];
				if (slot.active) {
					std::string text = StringConvert::convert(string);
					float plain = 0.f;
					bool parsed = false;
					if (instance->context()) {
						ContextGuard guard(instance->context());
						rack::engine::Module* module =
						    instance->engine() ? instance->engine()->getModule(slot.moduleId) : nullptr;
						if (module && slot.paramId >= 0 && slot.paramId < static_cast<int>(module->paramQuantities.size())) {
							rack::engine::ParamQuantity* pq = module->paramQuantities[slot.paramId];
							parsed = parseParamDisplayValue(pq, text, &plain);
						}
					}
					if (!parsed) {
						char* end = nullptr;
						double numeric = std::strtod(text.c_str(), &end);
						if (end == text.c_str())
							return kResultFalse;
						plain = static_cast<float>(numeric);
					}
					double range = static_cast<double>(slot.maxValue) - slot.minValue;
					valueNormalized = range > 0.0
					                      ? std::clamp((static_cast<double>(plain) - slot.minValue) / range, 0.0, 1.0)
					                      : 0.0;
					return kResultOk;
				}
				return kResultFalse;
			}
		}
		std::lock_guard<std::mutex> paramLock(parameterMutex_);
		return SingleComponentEffect::getParamValueByString(tag, string, valueNormalized);
	}

	ParamValue PLUGIN_API normalizedParamToPlain(ParamID tag, ParamValue valueNormalized) override {
		if (tag < static_cast<ParamID>(kAutomationSlotCount)) {
			std::shared_lock<std::shared_mutex> controlLock(controlLock_);
			if (instance_) {
				std::shared_ptr<const ParameterSnapshot> snap = instance_->surface().snapshot();
				if (snap) {
					const ParameterSlotInfo& slot = snap->slots[static_cast<int>(tag)];
					if (slot.active)
						return slot.minValue + valueNormalized * (slot.maxValue - slot.minValue);
				}
			}
		}
		return SingleComponentEffect::normalizedParamToPlain(tag, valueNormalized);
	}

	ParamValue PLUGIN_API plainParamToNormalized(ParamID tag, ParamValue plainValue) override {
		if (tag < static_cast<ParamID>(kAutomationSlotCount)) {
			std::shared_lock<std::shared_mutex> controlLock(controlLock_);
			if (instance_) {
				std::shared_ptr<const ParameterSnapshot> snap = instance_->surface().snapshot();
				if (snap) {
					const ParameterSlotInfo& slot = snap->slots[static_cast<int>(tag)];
					if (slot.active) {
						double range = static_cast<double>(slot.maxValue) - slot.minValue;
						return range > 0.0
						           ? std::clamp((plainValue - slot.minValue) / range, 0.0, 1.0)
						           : 0.0;
					}
				}
			}
		}
		return SingleComponentEffect::plainParamToNormalized(tag, plainValue);
	}

	tresult PLUGIN_API setParamNormalized(ParamID tag, ParamValue value) override {
		if (isMidiParam(tag)) {
			int index = static_cast<int>(tag - kMidiParamBase);
			if (index >= 0 && index < kMidiParamCount)
				midiParamValues_[index].store(value, std::memory_order_release);
			return kResultOk;
		}
		double clamped = clampNormalized(value);
		tresult result = kResultFalse;
		{
			// VST3 SDK Parameter objects are not thread-safe. Control/editor
			// threads serialize access here; the audio thread only touches the
			// atomic mirror and Rack's parameter surface.
			std::lock_guard<std::mutex> paramLock(parameterMutex_);
			result = SingleComponentEffect::setParamNormalized(tag, clamped);
		}
		if (result == kResultOk && tag < static_cast<ParamID>(kAutomationSlotCount)) {
			int slot = static_cast<int>(tag);
			storeSlotNormalized(slot, clamped, false);
			std::shared_lock<std::shared_mutex> controlLock(controlLock_);
			RackInstance* instance = instanceAtomic_.load(std::memory_order_acquire);
			if (instance && instance->context()) {
				ContextGuard guard(instance->context());
				instance->surface().setNormalized(slot, clamped);
			}
		}
		return result;
	}

	ParamValue PLUGIN_API getParamNormalized(ParamID tag) override {
		if (isMidiParam(tag)) {
			int index = static_cast<int>(tag - kMidiParamBase);
			if (index >= 0 && index < kMidiParamCount)
				return midiParamValues_[index].load(std::memory_order_acquire);
			return 0.0;
		}
		if (tag < static_cast<ParamID>(kAutomationSlotCount))
			return slotNormalized_[tag].load(std::memory_order_acquire);
		std::lock_guard<std::mutex> paramLock(parameterMutex_);
		return SingleComponentEffect::getParamNormalized(tag);
	}

	//--- IMidiMapping
	tresult PLUGIN_API getMidiControllerAssignment(int32 busIndex, int16 channel,
	                                               CtrlNumber midiControllerNumber,
	                                               ParamID& id) override {
		if (busIndex != 0 || channel < 0 || channel >= kMidiParamChannels)
			return kResultFalse;
		int controller = static_cast<int>(midiControllerNumber);
		if (controller < 0 || controller > 129)
			return kResultFalse;
		id = makeMidiParam(channel, controller);
		return kResultTrue;
	}

	//--- IPlugView creation / EditorHost
	IPlugView* PLUGIN_API createView(FIDString name) override {
		if (!name || std::strcmp(name, ViewType::kEditor) != 0)
			return nullptr;
		std::shared_lock<std::shared_mutex> controlLock(controlLock_);
		if (!instance_)
			return nullptr;
		return createEditorView(this);
	}

	RackInstance* editorInstance() override {
		return instanceAtomic_.load(std::memory_order_acquire);
	}

	void editorRefreshParameters() override {
		flushPendingHostActions();
		syncParametersFromRack(true, false);
		notifyParameterMetadataChanged(false);
	}

	void editorAddRef() override {
		addRef();
	}

	void editorRelease() override {
		release();
	}

	void editorViewOpened(IPlugView* view) override {
		std::lock_guard<std::mutex> lock(editorViewsMutex_);
		activeEditorViews_.insert(view);
	}

	void editorViewClosed(IPlugView* view) override {
		std::lock_guard<std::mutex> lock(editorViewsMutex_);
		activeEditorViews_.erase(view);
	}

	//--- Interface
	OBJ_METHODS(RackVst3Processor, SingleComponentEffect)
	tresult PLUGIN_API queryInterface(const TUID _iid, void** obj) override {
		DEF_INTERFACE(IMidiMapping)
		return SingleComponentEffect::queryInterface(_iid, obj);
	}
	REFCOUNT_METHODS(SingleComponentEffect)

private:
	void storeSlotNormalized(int slot, double value, bool markSdkPending = true) {
		if (slot < 0 || slot >= kAutomationSlotCount)
			return;
		slotNormalized_[slot].store(clampNormalized(value), std::memory_order_release);
		if (markSdkPending)
			sdkSyncPending_.store(true, std::memory_order_release);
	}

	struct HostAction {
		enum Type { kBeginEdit, kPerformEdit, kEndEdit };
		Type type = kBeginEdit;
		int slot = 0;
		double value = 0.0;
	};

	void beginExclusiveAudio() {
		exclusivePending_.store(true, std::memory_order_seq_cst);
		while (activeAudio_.load(std::memory_order_seq_cst) != 0)
			std::this_thread::yield();
	}

	void endExclusiveAudio() {
		exclusivePending_.store(false, std::memory_order_seq_cst);
	}

	struct ExclusiveAudioGuard {
		RackVst3Processor* owner;
		explicit ExclusiveAudioGuard(RackVst3Processor* processor) : owner(processor) {
			owner->beginExclusiveAudio();
		}
		~ExclusiveAudioGuard() {
			owner->endExclusiveAudio();
		}
	};

	void notifyParameterMetadataChanged(bool force) {
		IComponentHandler* handler = nullptr;
		{
			std::lock_guard<std::mutex> lock(notifyMutex_);
			if (!force && !metadataNotifyPending_.load(std::memory_order_acquire))
				return;
			double now = rack::system::getTime();
			if (!force && now - lastNotifyTime_ < 0.1)
				return;
			metadataNotifyPending_.store(false, std::memory_order_release);
			lastNotifyTime_ = now;
			handler = getComponentHandler();
		}
		if (handler)
			handler->restartComponent(kParamValuesChanged | kParamTitlesChanged); // kParamTitlesChanged also covers ParameterFlags in VST3 3.8.1
	}

	void removeEditingSlot(int slot) {
		for (size_t i = 0; i < editingSlotList_.size(); i++) {
			if (editingSlotList_[i] == slot) {
				editingSlotList_[i] = editingSlotList_.back();
				editingSlotList_.pop_back();
				return;
			}
		}
	}

	void scheduleEndEditing(int slot, std::vector<HostAction>* actions) {
		if (slot < 0 || slot >= kAutomationSlotCount)
			return;
		if (!editingSlots_[slot])
			return;
		editingSlots_[slot] = false;
		removeEditingSlot(slot);
		HostAction action;
		action.type = HostAction::kEndEdit;
		action.slot = slot;
		actions->push_back(action);
	}

	void applyHostActions(const std::vector<HostAction>& actions) {
		std::lock_guard<std::recursive_mutex> hostLock(hostCallbackMutex_);
		for (const HostAction& action : actions) {
			switch (action.type) {
				case HostAction::kBeginEdit:
					beginEdit(static_cast<ParamID>(action.slot));
					break;
				case HostAction::kPerformEdit:
					performEdit(static_cast<ParamID>(action.slot), action.value);
					break;
				case HostAction::kEndEdit:
					endEdit(static_cast<ParamID>(action.slot));
					break;
			}
		}
	}

	void deferHostActions(const std::vector<HostAction>& actions) {
		if (actions.empty())
			return;
		std::lock_guard<std::mutex> lock(pendingActionsMutex_);
		pendingHostActions_.insert(pendingHostActions_.end(), actions.begin(), actions.end());
	}

	void flushPendingHostActions() {
		std::vector<HostAction> actions;
		{
			std::lock_guard<std::mutex> lock(pendingActionsMutex_);
			if (pendingHostActions_.empty())
				return;
			actions.swap(pendingHostActions_);
		}
		applyHostActions(actions);
	}

	void syncParametersFromRack(bool notifyHost, bool forceMetadata) {
		if (!instance_ || !instance_->context())
			return;
		// Plugin registry/browser refresh runs without the per-instance sync
		// mutex. browserInit still uses the global UI mutex briefly.
		if (rack::plugin::commitStagedPlugins() > 0)
			browserDirty_.store(true, std::memory_order_release);
		int revision = rack::plugin::getPluginsRevision();
		if (revision != pluginsRevision_.load(std::memory_order_acquire)) {
			pluginsRevision_.store(revision, std::memory_order_release);
			browserDirty_.store(true, std::memory_order_release);
		}
		// browserInit rebuilds Rack's process-global model database; keep the
		// narrow global lock (called from the main-thread editor tick / state
		// commit, so it is uncontended in normal operation).
		if (notifyHost && browserDirty_.exchange(false, std::memory_order_acq_rel)) {
			std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
			rack::app::browserInit();
		}

		std::vector<HostAction> actions;
		{
			std::lock_guard<std::recursive_mutex> syncLock(syncMutex_);
			RackInstance* instance = instanceAtomic_.load(std::memory_order_acquire);
			if (!instance || !instance->context() || !instance->engine())
				return;
			ContextGuard guard(instance->context());
			double now = rack::system::getTime();

			// Metadata refresh only on explicit requests, module-count changes,
			// or a throttled dirty check (not every editor frame).
			bool doRefresh = forceMetadata || now >= nextMetadataRefreshTime_ ||
			                 instance->engine()->getNumModules() != lastModuleCount_;
			bool metadataChanged = false;
			if (doRefresh) {
				metadataChanged = instance->surface().refresh(instance->engine());
				lastModuleCount_ = instance->engine()->getNumModules();
				nextMetadataRefreshTime_ = now + 1.0;
			}

			std::shared_ptr<const ParameterSnapshot> snap = instance->surface().snapshot();
			if (!snap)
				snap = std::make_shared<ParameterSnapshot>();

			// Audio automation/write paths update only the atomic mirror and
			// set sdkSyncPending_. Push those updates into the SDK Parameter
			// objects here on a control/editor thread.
			bool sdkPending = sdkSyncPending_.exchange(false, std::memory_order_acq_rel);
			std::vector<std::pair<int, double>> sdkUpdates;
			if (metadataChanged)
				sdkPending = true;

			if (metadataChanged) {
				metadataNotifyPending_.store(true, std::memory_order_release);
				// Only on metadata changes: reset freed slots and refresh values.
				for (int slot = 0; slot < kAutomationSlotCount; slot++) {
					const ParameterSlotInfo& info = snap->slots[slot];
					if (!info.active) {
						if (slotNormalized_[slot].load(std::memory_order_relaxed) != 0.0)
							storeSlotNormalized(slot, 0.0, false);
						sdkUpdates.emplace_back(slot, 0.0);
						scheduleEndEditing(slot, &actions);
					}
					else {
						double normalized = 0.0;
						if (instance->surface().getNormalized(slot, &normalized)) {
							storeSlotNormalized(slot, normalized, false);
							sdkUpdates.emplace_back(slot, normalized);
						}
					}
				}
			}
			else if (sdkPending) {
				for (uint16_t slotValue : snap->activeSlots) {
					int slot = slotValue;
					sdkUpdates.emplace_back(slot, slotNormalized_[slot].load(std::memory_order_relaxed));
				}
			}

			// Value sync iterates only active slots (no full 1024 scan).
			const double nowEdits = now;
			for (uint16_t slotValue : snap->activeSlots) {
				int slot = slotValue;
				double normalized = 0.0;
				if (!instance->surface().getNormalized(slot, &normalized))
					continue;
				double current = slotNormalized_[slot].load(std::memory_order_relaxed);
				if (std::fabs(current - normalized) > 1e-4) {
					storeSlotNormalized(slot, normalized, false);
					sdkUpdates.emplace_back(slot, normalized);
					if (notifyHost) {
						if (!editingSlots_[slot]) {
							editingSlots_[slot] = true;
							editingSlotList_.push_back(slot);
							HostAction begin;
							begin.type = HostAction::kBeginEdit;
							begin.slot = slot;
							begin.value = normalized;
							actions.push_back(begin);
						}
						HostAction perform;
						perform.type = HostAction::kPerformEdit;
						perform.slot = slot;
						perform.value = normalized;
						actions.push_back(perform);
						lastEditTime_[slot] = nowEdits;
					}
				}
			}

			// Apply SDK Parameter updates under parameterMutex_ (never on the
			// audio thread). Coalesce duplicate slots by simply setting the
			// latest value; Parameter::setNormalized is idempotent.
			if (!sdkUpdates.empty()) {
				std::lock_guard<std::mutex> paramLock(parameterMutex_);
				for (const auto& update : sdkUpdates) {
					if (Parameter* parameter = getParameterObject(static_cast<ParamID>(update.first)))
						parameter->setNormalized(update.second);
				}
			}

			if (notifyHost) {
				for (size_t i = 0; i < editingSlotList_.size();) {
					int slot = editingSlotList_[i];
					if (!editingSlots_[slot]) {
						editingSlotList_[i] = editingSlotList_.back();
						editingSlotList_.pop_back();
						continue;
					}
					if (nowEdits - lastEditTime_[slot] > 0.25) {
						editingSlots_[slot] = false;
						HostAction end;
						end.type = HostAction::kEndEdit;
						end.slot = slot;
						actions.push_back(end);
						editingSlotList_[i] = editingSlotList_.back();
						editingSlotList_.pop_back();
						continue;
					}
					i++;
				}
			}
		}
		// Host callbacks execute outside all state locks. State-load sync
		// (notifyHost == false) cannot invoke host callbacks while the caller
		// holds the exclusive control lock, so defer them.
		if (!actions.empty()) {
			if (notifyHost)
				applyHostActions(actions);
			else
				deferHostActions(actions);
		}
	}

	bool instrument_ = false;
	bool instanceRetained_ = false;
	std::unique_ptr<RackInstance> instance_;
	std::atomic<RackInstance*> instanceAtomic_{nullptr};
	// Control-plane lifecycle lock (never taken on the audio thread).
	mutable std::shared_mutex controlLock_;
	std::mutex stateMutex_;
	std::recursive_mutex syncMutex_;
	std::mutex parameterMutex_;
	std::mutex notifyMutex_;
	std::recursive_mutex hostCallbackMutex_;
	std::mutex pendingActionsMutex_;
	std::vector<HostAction> pendingHostActions_;
	std::atomic<int> activeAudio_{0};
	std::atomic<bool> exclusivePending_{false};
	std::mutex editorViewsMutex_;
	std::set<IPlugView*> activeEditorViews_;
	std::atomic<bool> processing_{false};
	std::atomic<bool> stateLoaded_{false};
	std::atomic<int> pluginsRevision_{0};
	std::atomic<bool> browserDirty_{false};
	std::atomic<bool> metadataNotifyPending_{false};
	std::atomic<bool> sdkSyncPending_{false};
	double lastNotifyTime_ = 0.0;
	double nextMetadataRefreshTime_ = 0.0;
	size_t lastModuleCount_ = 0;
	std::vector<int> editingSlotList_;
	std::atomic<double> slotNormalized_[kAutomationSlotCount] = {};
	std::atomic<double> midiParamValues_[kMidiParamCount] = {};
	bool editingSlots_[kAutomationSlotCount] = {};
	double lastEditTime_[kAutomationSlotCount] = {};
	int mainInputChannels_ = 8;
	int auxInputChannels_ = 2;
	int mainOutputChannels_ = 8;
	double sampleRate_ = 44100.0;
	int32 maxBlockSize_ = 256;
};

FUnknown* createFxInstance(void* context) {
	return RackVst3Processor::createFx(context);
}

FUnknown* createInstrumentInstance(void* context) {
	return RackVst3Processor::createInstrument(context);
}

} // namespace rackvst3
