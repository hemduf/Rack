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
#include <cmath>
#include <cstring>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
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

ParamID makeMidiParam(int channel, int controller) {
	return kMidiParamBase + static_cast<ParamID>(channel * kMidiParamControllers + controller);
}

void midiParamMessage(ParamID tag, double normalized, rack::midi::Message* message) {
	if (!message || !isMidiParam(tag))
		return;
	int index = static_cast<int>(tag - kMidiParamBase);
	int channel = index / kMidiParamControllers;
	int controller = index % kMidiParamControllers;
	float value = static_cast<float>(std::clamp(normalized, 0.0, 1.0));
	message->bytes.clear();
	if (controller < 128) {
		message->bytes.resize(3);
		message->bytes[0] = static_cast<uint8_t>(0xB0 | (channel & 0x0f));
		message->bytes[1] = static_cast<uint8_t>(controller);
		message->bytes[2] = static_cast<uint8_t>(std::lround(value * 127.f));
	}
	else if (controller == 128) { // channel aftertouch
		message->bytes.resize(2);
		message->bytes[0] = static_cast<uint8_t>(0xD0 | (channel & 0x0f));
		message->bytes[1] = static_cast<uint8_t>(std::lround(value * 127.f));
	}
	else if (controller == 129) { // pitch bend
		int bend = static_cast<int>(std::lround(value * 16383.f));
		bend = std::clamp(bend, 0, 16383);
		message->bytes.resize(3);
		message->bytes[0] = static_cast<uint8_t>(0xE0 | (channel & 0x0f));
		message->bytes[1] = static_cast<uint8_t>(bend & 0x7f);
		message->bytes[2] = static_cast<uint8_t>((bend >> 7) & 0x7f);
	}
}

bool eventToMidi(const Event& event, rack::midi::Message* message) {
	if (!message)
		return false;
	auto setBytes = [&](std::initializer_list<uint8_t> bytes) {
		message->bytes.assign(bytes.begin(), bytes.end());
		return true;
	};
	switch (event.type) {
		case Event::kNoteOnEvent: {
			int channel = event.noteOn.channel & 0x0f;
			int pitch = std::clamp<int>(event.noteOn.pitch, 0, 127);
			int velocity = std::clamp<int>(static_cast<int>(std::lround(event.noteOn.velocity * 127.f)), 0, 127);
			if (velocity == 0)
				return setBytes({static_cast<uint8_t>(0x80 | channel), static_cast<uint8_t>(pitch), 0});
			return setBytes({static_cast<uint8_t>(0x90 | channel), static_cast<uint8_t>(pitch), static_cast<uint8_t>(velocity)});
		}
		case Event::kNoteOffEvent: {
			int channel = event.noteOff.channel & 0x0f;
			int pitch = std::clamp<int>(event.noteOff.pitch, 0, 127);
			int velocity = std::clamp<int>(static_cast<int>(std::lround(event.noteOff.velocity * 127.f)), 0, 127);
			return setBytes({static_cast<uint8_t>(0x80 | channel), static_cast<uint8_t>(pitch), static_cast<uint8_t>(velocity)});
		}
		case Event::kPolyPressureEvent: {
			int channel = event.polyPressure.channel & 0x0f;
			int pitch = std::clamp<int>(event.polyPressure.pitch, 0, 127);
			int pressure = std::clamp<int>(static_cast<int>(std::lround(event.polyPressure.pressure * 127.f)), 0, 127);
			return setBytes({static_cast<uint8_t>(0xA0 | channel), static_cast<uint8_t>(pitch), static_cast<uint8_t>(pressure)});
		}
		case Event::kDataEvent: {
			if (event.data.type != DataEvent::kMidiSysEx || !event.data.bytes || event.data.size == 0)
				return false;
			message->bytes.assign(event.data.bytes, event.data.bytes + event.data.size);
			return true;
		}
		case Event::kLegacyMIDICCOutEvent: {
			int channel = event.midiCCOut.channel & 0x0f;
			int ctrl = event.midiCCOut.controlNumber;
			int value = event.midiCCOut.value & 0x7f;
			int value2 = event.midiCCOut.value2 & 0x7f;
			if (ctrl < 128)
				return setBytes({static_cast<uint8_t>(0xB0 | channel), static_cast<uint8_t>(ctrl), static_cast<uint8_t>(value)});
			if (ctrl == kAfterTouch)
				return setBytes({static_cast<uint8_t>(0xD0 | channel), static_cast<uint8_t>(value)});
			if (ctrl == kPitchBend)
				return setBytes({static_cast<uint8_t>(0xE0 | channel), static_cast<uint8_t>(value), static_cast<uint8_t>(value2)});
			return false;
		}
		default:
			return false;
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

		{
			std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
			instance_ = std::make_unique<RackInstance>(Runtime::get().allocateInstanceId());
			if (!instance_->initialize()) {
				instance_.reset();
				return kResultFalse;
			}
		}
		syncParametersFromRack(false);
		Runtime::get().retainInstance();
		Runtime::get().startBackgroundPluginLoading();

		stateLoaded_ = false;
		return kResultOk;
	}

	tresult PLUGIN_API terminate() override {
		std::vector<IPlugView*> views;
		{
			std::lock_guard<std::mutex> lock(editorViewsMutex_);
			views.assign(activeEditorViews_.begin(), activeEditorViews_.end());
			activeEditorViews_.clear();
		}
		for (IPlugView* view : views)
			detachEditorView(view);
		bool hadInstance = false;
		{
			std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
			std::unique_lock<std::shared_mutex> lock(processLock_);
			if (instance_) {
				hadInstance = true;
				instance_->shutdown();
				instance_.reset();
			}
		}
		if (hadInstance)
			Runtime::get().releaseInstance();
		return SingleComponentEffect::terminate();
	}

	tresult PLUGIN_API setActive(TBool state) override {
		std::unique_lock<std::shared_mutex> lock(processLock_);
		if (instance_)
			instance_->setActive(state != 0);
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
		std::unique_lock<std::shared_mutex> lock(processLock_);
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
		std::shared_lock<std::shared_mutex> lock(processLock_);
		if (!instance_ || !instance_->context() || !processing_.load(std::memory_order_acquire) || !instance_->isActive()) {
			silenceProcessOutputs(data);
			return kResultOk;
		}
		ContextGuard guard(instance_->context());
		uint32_t fpuFlags = rack::system::getFpuFlags();
		int frames = data.numSamples;
		if (frames <= 0) {
			rack::system::setFpuFlags(fpuFlags);
			return kResultOk;
		}
		instance_->prepareBlock(frames);

		// Collect sample-accurate automation, MIDI-controller and MIDI events.
		struct ScheduledEvent {
			int offset = 0;
			int kind = 0; // 0 = automation slot, 1 = MIDI message
			ParamID tag = 0;
			double value = 0.0;
			rack::midi::Message message;
		};
		std::vector<ScheduledEvent> events;
		int maxOffset = std::max(0, frames - 1);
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
						ScheduledEvent ev;
						ev.offset = std::clamp(offset, 0, maxOffset);
						ev.kind = 0;
						ev.tag = tag;
						ev.value = value;
						events.push_back(std::move(ev));
					}
				}
				else if (isMidiParam(tag)) {
					for (int32 p = 0; p < points; p++) {
						int32 offset = 0;
						ParamValue value = 0.0;
						if (queue->getPoint(p, offset, value) != kResultTrue)
							continue;
						ScheduledEvent ev;
						ev.offset = std::clamp(offset, 0, maxOffset);
						ev.kind = 1;
						ev.tag = tag;
						ev.value = value;
						midiParamMessage(tag, value, &ev.message);
						if (!ev.message.bytes.empty())
							events.push_back(std::move(ev));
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
				rack::midi::Message message;
				if (!eventToMidi(event, &message))
					continue;
				ScheduledEvent ev;
				ev.offset = std::clamp(static_cast<int>(event.sampleOffset), 0, maxOffset);
				ev.kind = 1;
				ev.message = std::move(message);
				events.push_back(std::move(ev));
			}
		}

		// Audio buses.
		instance_->clearInputs();
		if (data.numInputs > 0) {
			AudioBusBuffers& bus = data.inputs[0];
			int channels = std::min({static_cast<int>(bus.numChannels), mainInputChannels_, kRackMaxChannels});
			if (bus.channelBuffers32) {
				for (int c = 0; c < channels; c++)
					instance_->setInputChannel(c, bus.channelBuffers32[c], frames);
			}
		}
		if (data.numInputs > 1) {
			AudioBusBuffers& bus = data.inputs[1];
			int channels = std::min({static_cast<int>(bus.numChannels), auxInputChannels_, kSidechainMaxChannels});
			if (bus.channelBuffers32) {
				for (int c = 0; c < channels; c++)
					instance_->setInputChannel(kSidechainChannelOffset + c, bus.channelBuffers32[c], frames);
			}
		}

		// Render the block in sub-ranges so automation and MIDI land on their exact sample offset.
		std::stable_sort(events.begin(), events.end(), [](const ScheduledEvent& a, const ScheduledEvent& b) {
			return a.offset < b.offset;
		});
		auto applyEvent = [&](const ScheduledEvent& ev) {
			if (ev.kind == 0) {
				if (Parameter* parameter = getParameterObject(ev.tag))
					parameter->setNormalized(ev.value);
				instance_->surface().setNormalized(static_cast<int>(ev.tag), ev.value);
			}
			else if (!ev.message.bytes.empty()) {
				instance_->injectMidi(ev.message, ev.offset);
			}
		};
		int cursor = 0;
		size_t ei = 0;
		while (ei < events.size()) {
			int offset = events[ei].offset;
			if (offset > cursor) {
				instance_->runAudioRange(cursor, offset - cursor);
				cursor = offset;
			}
			while (ei < events.size() && events[ei].offset == offset) {
				applyEvent(events[ei]);
				ei++;
			}
		}
		if (cursor < frames)
			instance_->runAudioRange(cursor, frames - cursor);

		if (data.numOutputs > 0 && data.outputs) {
			AudioBusBuffers& bus = data.outputs[0];
			int busChannels = std::max(0, static_cast<int>(bus.numChannels));
			int channels = std::min({busChannels, mainOutputChannels_, kRackMaxChannels});
			if (bus.channelBuffers32) {
				for (int c = 0; c < channels; c++)
					instance_->getOutputChannel(c, bus.channelBuffers32[c], frames);
				for (int c = channels; c < busChannels; c++) {
					if (bus.channelBuffers32[c])
						std::memset(bus.channelBuffers32[c], 0, sizeof(float) * static_cast<size_t>(frames));
				}
			}
			bus.silenceFlags = 0;
			for (int b = 1; b < data.numOutputs; b++) {
				AudioBusBuffers& extra = data.outputs[b];
				if (extra.channelBuffers32) {
					for (int c = 0; c < extra.numChannels; c++) {
						if (extra.channelBuffers32[c])
							std::memset(extra.channelBuffers32[c], 0, sizeof(float) * static_cast<size_t>(frames));
					}
				}
				extra.silenceFlags = 0;
			}
		}

		// MIDI output events.
		if (data.outputEvents) {
			int count = instance_->midiOutputCount();
			for (int i = 0; i < count; i++) {
				MidiOutputEvent output{};
				if (!instance_->getMidiOutput(i, &output))
					continue;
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
		{
			std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
			std::unique_lock<std::shared_mutex> lock(processLock_);
			if (!instance_ || !instance_->loadState(data))
				return kResultFalse;
			stateLoaded_ = true;
			syncParametersFromRack(false);
		}
		notifyParameterMetadataChanged();
		if (instance_ && instance_->hasEditorSize()) {
			int width = instance_->editorWidth();
			int height = instance_->editorHeight();
			std::lock_guard<std::mutex> lock(editorViewsMutex_);
			for (IPlugView* view : activeEditorViews_)
				requestEditorViewSize(view, width, height);
		}
		return kResultOk;
	}

	tresult PLUGIN_API getState(IBStream* state) override {
		if (!state)
			return kResultFalse;
		std::vector<uint8_t> data;
		{
			std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
			std::unique_lock<std::shared_mutex> lock(processLock_);
			if (!instance_ || !instance_->saveState(&data))
				return kResultFalse;
		}
		return writeStream(state, data) ? kResultOk : kResultFalse;
	}

	//--- IEditController state (single component)
	tresult PLUGIN_API setEditorState(IBStream* state) override {
		if (!stateLoaded_)
			return setState(state);
		return kResultOk;
	}

	tresult PLUGIN_API getEditorState(IBStream* state) override {
		return getState(state);
	}

	tresult PLUGIN_API setComponentState(IBStream* state) override {
		if (!stateLoaded_)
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
		std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
		ParameterSlotInfo slot = instance_ ? instance_->surface().info(static_cast<int>(info.id)) : ParameterSlotInfo{};
		if (!slot.active) {
			StringConvert::convert("Unused", info.title);
			StringConvert::convert("Unused", info.shortTitle);
			StringConvert::convert("", info.units);
			info.stepCount = 0;
			info.defaultNormalizedValue = 0.0;
			info.flags = ParameterInfo::kIsHidden | ParameterInfo::kIsReadOnly;
			info.unitId = kRootUnitId;
			return result;
		}
		StringConvert::convert(slot.title, info.title);
		StringConvert::convert(slot.title, info.shortTitle);
		StringConvert::convert(slot.unit, info.units);
		float range = slot.maxValue - slot.minValue;
		if (slot.snap && range >= 1.f)
			info.stepCount = std::max(1, static_cast<int>(std::lround(range)));
		else
			info.stepCount = kStepCountContinuous;
		if (range > 0.f)
			info.defaultNormalizedValue = std::clamp(static_cast<double>(slot.defaultValue - slot.minValue) / range, 0.0, 1.0);
		else
			info.defaultNormalizedValue = 0.0;
		info.flags = ParameterInfo::kCanAutomate;
		info.unitId = kRootUnitId;
		return result;
	}

	tresult PLUGIN_API getParamStringByValue(ParamID tag, ParamValue valueNormalized, String128 string) override {
		std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
		if (tag < static_cast<ParamID>(kAutomationSlotCount) && instance_) {
			ParameterSlotInfo slot = instance_->surface().info(static_cast<int>(tag));
			if (!slot.active) {
				StringConvert::convert("Unused", string);
				return kResultOk;
			}
			ContextGuard guard(instance_->context());
			rack::engine::Module* module = instance_->engine() ? instance_->engine()->getModule(slot.moduleId) : nullptr;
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
		return SingleComponentEffect::getParamStringByValue(tag, valueNormalized, string);
	}

	tresult PLUGIN_API getParamValueByString(ParamID tag, TChar* string, ParamValue& valueNormalized) override {
		std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
		if (tag < static_cast<ParamID>(kAutomationSlotCount) && instance_) {
			ParameterSlotInfo slot = instance_->surface().info(static_cast<int>(tag));
			if (slot.active) {
				std::string text = StringConvert::convert(string);
				float plain = 0.f;
				bool parsed = false;
				if (instance_->context()) {
					ContextGuard guard(instance_->context());
					rack::engine::Module* module = instance_->engine() ? instance_->engine()->getModule(slot.moduleId) : nullptr;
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
				valueNormalized = range > 0.0 ? std::clamp((static_cast<double>(plain) - slot.minValue) / range, 0.0, 1.0) : 0.0;
				return kResultOk;
			}
			return kResultFalse;
		}
		return SingleComponentEffect::getParamValueByString(tag, string, valueNormalized);
	}

	ParamValue PLUGIN_API normalizedParamToPlain(ParamID tag, ParamValue valueNormalized) override {
		std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
		if (tag < static_cast<ParamID>(kAutomationSlotCount) && instance_) {
			ParameterSlotInfo slot = instance_->surface().info(static_cast<int>(tag));
			if (slot.active)
				return slot.minValue + valueNormalized * (slot.maxValue - slot.minValue);
		}
		return SingleComponentEffect::normalizedParamToPlain(tag, valueNormalized);
	}

	ParamValue PLUGIN_API plainParamToNormalized(ParamID tag, ParamValue plainValue) override {
		std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
		if (tag < static_cast<ParamID>(kAutomationSlotCount) && instance_) {
			ParameterSlotInfo slot = instance_->surface().info(static_cast<int>(tag));
			if (slot.active) {
				double range = static_cast<double>(slot.maxValue) - slot.minValue;
				return range > 0.0 ? std::clamp((plainValue - slot.minValue) / range, 0.0, 1.0) : 0.0;
			}
		}
		return SingleComponentEffect::plainParamToNormalized(tag, plainValue);
	}

	tresult PLUGIN_API setParamNormalized(ParamID tag, ParamValue value) override {
		if (isMidiParam(tag)) {
			int index = static_cast<int>(tag - kMidiParamBase);
			if (index >= 0 && index < kMidiParamCount)
				midiParamValues_[index] = value;
			return kResultOk;
		}
		tresult result = SingleComponentEffect::setParamNormalized(tag, value);
		if (result == kResultOk && tag < static_cast<ParamID>(kAutomationSlotCount)) {
			std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
			if (instance_) {
				ContextGuard guard(instance_->context());
				instance_->surface().setNormalized(static_cast<int>(tag), value);
			}
		}
		return result;
	}

	ParamValue PLUGIN_API getParamNormalized(ParamID tag) override {
		if (isMidiParam(tag)) {
			int index = static_cast<int>(tag - kMidiParamBase);
			if (index >= 0 && index < kMidiParamCount)
				return midiParamValues_[index];
			return 0.0;
		}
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
		std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
		if (!instance_)
			return nullptr;
		return createEditorView(this);
	}

	RackInstance* editorInstance() override {
		return instance_.get();
	}

	void editorRefreshParameters() override {
		syncParametersFromRack(true);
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
	void notifyParameterMetadataChanged() {
		if (IComponentHandler* handler = getComponentHandler()) {
			handler->restartComponent(kParamValuesChanged | kParamTitlesChanged); // kParamTitlesChanged also covers ParameterFlags in VST3 3.8.1
		}
	}

	void endEditingSlot(int slot) {
		if (slot < 0 || slot >= kAutomationSlotCount)
			return;
		if (!editingSlots_[slot])
			return;
		editingSlots_[slot] = false;
		endEdit(static_cast<ParamID>(slot));
	}

	void syncParametersFromRack(bool notifyHost) {
		if (!instance_ || !instance_->context())
			return;
		// Commit background-loaded plugins and defer rebuilding the browser
		// model database to the editor/UI thread (notifyHost == true).
		if (rack::plugin::commitStagedPlugins() > 0)
			browserDirty_.store(true, std::memory_order_release);
		int revision = rack::plugin::getPluginsRevision();
		if (revision != pluginsRevision_.load(std::memory_order_acquire)) {
			pluginsRevision_.store(revision, std::memory_order_release);
			browserDirty_.store(true, std::memory_order_release);
		}
		if (notifyHost && browserDirty_.exchange(false, std::memory_order_acq_rel))
			rack::app::browserInit();
		ContextGuard guard(instance_->context());
		double now = rack::system::getTime();

		bool changed = instance_->surface().refresh(instance_->engine());
		if (changed) {
			for (int slot = 0; slot < kAutomationSlotCount; slot++) {
				Parameter* parameter = getParameterObject(static_cast<ParamID>(slot));
				if (!parameter)
					continue;
				ParameterSlotInfo info = instance_->surface().info(slot);
				if (info.active) {
					double normalized = 0.0;
					if (instance_->surface().getNormalized(slot, &normalized))
						parameter->setNormalized(normalized);
				}
				else {
					parameter->setNormalized(0.0);
					endEditingSlot(slot);
				}
			}
			notifyParameterMetadataChanged();
		}

		for (int slot = 0; slot < kAutomationSlotCount; slot++) {
			ParameterSlotInfo info = instance_->surface().info(slot);
			Parameter* parameter = getParameterObject(static_cast<ParamID>(slot));
			if (!info.active) {
				if (parameter && parameter->getNormalized() != 0.0)
					parameter->setNormalized(0.0);
				continue;
			}
			double normalized = 0.0;
			if (!instance_->surface().getNormalized(slot, &normalized))
				continue;
			if (!parameter)
				continue;
			double current = parameter->getNormalized();
			if (std::fabs(current - normalized) > 1e-4) {
				parameter->setNormalized(normalized);
				if (notifyHost) {
					if (!editingSlots_[slot]) {
						beginEdit(static_cast<ParamID>(slot));
						editingSlots_[slot] = true;
					}
					performEdit(static_cast<ParamID>(slot), normalized);
					lastEditTime_[slot] = now;
				}
			}
		}

		if (notifyHost) {
			for (int slot = 0; slot < kAutomationSlotCount; slot++) {
				if (editingSlots_[slot] && now - lastEditTime_[slot] > 0.25)
					endEditingSlot(slot);
			}
		}
	}

	bool instrument_ = false;
	std::unique_ptr<RackInstance> instance_;
	mutable std::shared_mutex processLock_;
	std::mutex editorViewsMutex_;
	std::set<IPlugView*> activeEditorViews_;
	std::atomic<bool> processing_{false};
	std::atomic<bool> stateLoaded_{false};
	std::atomic<int> pluginsRevision_{0};
	std::atomic<bool> browserDirty_{false};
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
