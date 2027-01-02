#include "instance.h"
#include "audio_driver.h"
#include "editor.h"
#include "runtime.h"
#include "vst3_ids.h"

#include <jansson.h>

#if defined ARCH_WIN
	#include <process.h>
#else
	#include <unistd.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include <app/Scene.hpp>
#include <app/RackWidget.hpp>
#include <app/RackScrollWidget.hpp>
#include <app/Browser.hpp>
#include <asset.hpp>
#include <context.hpp>
#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <history.hpp>
#include <midiloopback.hpp>
#include <patch.hpp>
#include <plugin.hpp>
#include <settings.hpp>
#include <system.hpp>
#include <widget/event.hpp>
#include <thumbnail_internal.hpp>

namespace rackvst3 {

namespace {

constexpr uint32_t kStateMagic = 0x33564B52; // "RKV3" little-endian
constexpr uint32_t kStateVersion = 3;

constexpr int kEditorMinWidth = 640;
constexpr int kEditorMinHeight = 480;
constexpr int kEditorMaxWidth = 16384;
constexpr int kEditorMaxHeight = 16384;

struct JsonRef {
	json_t* value = nullptr;
	JsonRef() = default;
	explicit JsonRef(json_t* v) : value(v) {}
	~JsonRef() {
		if (value)
			json_decref(value);
	}
	JsonRef(const JsonRef&) = delete;
	JsonRef& operator=(const JsonRef&) = delete;
	json_t* release() {
		json_t* v = value;
		value = nullptr;
		return v;
	}
};

void writeU32(std::vector<uint8_t>* out, uint32_t value) {
	out->push_back(static_cast<uint8_t>(value & 0xff));
	out->push_back(static_cast<uint8_t>((value >> 8) & 0xff));
	out->push_back(static_cast<uint8_t>((value >> 16) & 0xff));
	out->push_back(static_cast<uint8_t>((value >> 24) & 0xff));
}

void writeU64(std::vector<uint8_t>* out, uint64_t value) {
	for (int i = 0; i < 8; i++)
		out->push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xff));
}

bool readU32(const std::vector<uint8_t>& data, size_t* offset, uint32_t* value) {
	if (*offset + 4 > data.size())
		return false;
	const uint8_t* p = data.data() + *offset;
	*value = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
	         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
	*offset += 4;
	return true;
}

bool readU64(const std::vector<uint8_t>& data, size_t* offset, uint64_t* value) {
	if (*offset + 8 > data.size())
		return false;
	const uint8_t* p = data.data() + *offset;
	uint64_t result = 0;
	for (int i = 0; i < 8; i++)
		result |= static_cast<uint64_t>(p[i]) << (8 * i);
	*value = result;
	*offset += 8;
	return true;
}

void writeF64(std::vector<uint8_t>* out, double value) {
	uint64_t bits = 0;
	std::memcpy(&bits, &value, sizeof(bits));
	writeU64(out, bits);
}

bool readF64(const std::vector<uint8_t>& data, size_t* offset, double* value) {
	uint64_t bits = 0;
	if (!readU64(data, offset, &bits))
		return false;
	std::memcpy(value, &bits, sizeof(*value));
	return true;
}

int currentPid() {
#if defined ARCH_WIN
	return _getpid();
#else
	return static_cast<int>(getpid());
#endif
}

} // namespace

////////////////////
// Lock-free MIDI output ring
////////////////////

MidiOutputRing::Cell::Cell() : sequence(0), event() {}

MidiOutputRing::MidiOutputRing()
	: enqueuePos_(0), dequeuePos_(0) {
	for (uint32_t i = 0; i < kCapacity; i++)
		cells_[i].sequence.store(i, std::memory_order_relaxed);
}

MidiOutputRing::~MidiOutputRing() = default;

bool MidiOutputRing::push(const uint8_t* bytes, size_t size, int32_t sampleOffset) {
	if (size > MidiOutputEvent::kMaxBytes)
		size = MidiOutputEvent::kMaxBytes;
	uint32_t pos = enqueuePos_.load(std::memory_order_relaxed);
	while (true) {
		Cell& cell = cells_[pos & kMask];
		uint32_t seq = cell.sequence.load(std::memory_order_acquire);
		int32_t dif = static_cast<int32_t>(seq - pos);
		if (dif == 0) {
			if (enqueuePos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
				cell.event.size = static_cast<uint16_t>(size);
				cell.event.sampleOffset = sampleOffset;
				if (size > 0 && bytes)
					std::memcpy(cell.event.bytes, bytes, size);
				cell.sequence.store(pos + 1, std::memory_order_release);
				return true;
			}
		}
		else if (dif < 0) {
			return false; // full
		}
		else {
			pos = enqueuePos_.load(std::memory_order_relaxed);
		}
	}
}

bool MidiOutputRing::pop(MidiOutputEvent* out) {
	if (!out)
		return false;
	uint32_t pos = dequeuePos_.load(std::memory_order_relaxed);
	while (true) {
		Cell& cell = cells_[pos & kMask];
		uint32_t seq = cell.sequence.load(std::memory_order_acquire);
		int32_t dif = static_cast<int32_t>(seq - (pos + 1));
		if (dif == 0) {
			if (dequeuePos_.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed)) {
				out->size = cell.event.size;
				out->sampleOffset = cell.event.sampleOffset;
				if (out->size > 0)
					std::memcpy(out->bytes, cell.event.bytes, out->size);
				cell.sequence.store(pos + kCapacity, std::memory_order_release);
				return true;
			}
		}
		else if (dif < 0) {
			return false; // empty
		}
		else {
			pos = dequeuePos_.load(std::memory_order_relaxed);
		}
	}
}

bool MidiOutputRing::peek(int index, MidiOutputEvent* out) const {
	if (!out || index < 0)
		return false;
	uint32_t head = dequeuePos_.load(std::memory_order_acquire);
	uint32_t tail = enqueuePos_.load(std::memory_order_acquire);
	int32_t available = static_cast<int32_t>(tail - head);
	if (index >= available || index >= static_cast<int>(kCapacity))
		return false;
	uint32_t pos = head + static_cast<uint32_t>(index);
	const Cell& cell = cells_[pos & kMask];
	uint32_t seq = cell.sequence.load(std::memory_order_acquire);
	if (seq != pos + 1)
		return false;
	out->size = cell.event.size;
	out->sampleOffset = cell.event.sampleOffset;
	if (out->size > 0)
		std::memcpy(out->bytes, cell.event.bytes, out->size);
	return true;
}

int MidiOutputRing::size() const {
	uint32_t head = dequeuePos_.load(std::memory_order_acquire);
	uint32_t tail = enqueuePos_.load(std::memory_order_acquire);
	int32_t diff = static_cast<int32_t>(tail - head);
	if (diff < 0)
		diff = 0;
	if (diff > static_cast<int32_t>(kCapacity))
		diff = static_cast<int32_t>(kCapacity);
	return static_cast<int>(diff);
}

void MidiOutputRing::clear() {
	MidiOutputEvent discard;
	while (pop(&discard)) {
	}
}

ContextGuard::ContextGuard(rack::Context* context) : previous_(rack::contextGet()) {
	rack::contextSet(context);
}

ContextGuard::~ContextGuard() {
	rack::contextSet(previous_);
}

StagedRackState::~StagedRackState() {
	if (rootJ) {
		json_decref(rootJ);
		rootJ = nullptr;
	}
	if (!stageDir.empty()) {
		rack::system::removeRecursively(stageDir);
		stageDir.clear();
	}
}

RackInstance::RackInstance(int instanceId) : instanceId_(instanceId) {
	midiInjectScratch_.bytes.reserve(MidiOutputEvent::kMaxBytes);
}

RackInstance::~RackInstance() {
	shutdown();
}

bool RackInstance::initialize() {
	if (context_)
		return true;

	tempDir_ = rack::system::join(
	    rack::system::getTempDirectory(),
	    "RackVST3-" + std::to_string(currentPid()) + "-" + std::to_string(instanceId_));
	rack::system::removeRecursively(tempDir_);
	rack::system::createDirectories(tempDir_);

	context_ = new rack::Context;
	ContextGuard guard(context_);

	try {
		// Mirror adapters/standalone.cpp creation order, but without GLFW/window.
		context_->midiLoopbackContext = new rack::midiloopback::Context;
		context_->engine = new rack::engine::Engine;
		context_->history = new rack::history::State;
		context_->event = new rack::widget::EventState;
		context_->scene = new rack::app::Scene;
		context_->event->rootWidget = context_->scene;
		context_->patch = new rack::patch::Manager;

		context_->patch->autosavePath = rack::system::join(tempDir_, "autosave");
		context_->patch->templatePath = rack::asset::user("template.vcv");
		context_->patch->factoryTemplatePath = rack::asset::system("template.vcv");

		audioDevice_ = std::make_shared<VstAudioDevice>();
		audioDevice_->setFormat(sampleRate_, maxBlockSize_);
		registerVstAudioDevice(context_, audioDevice_);

		midiDevice_ = std::make_shared<VstMidiDevice>(this);
		registerVstMidiDevice(context_, midiDevice_);

		prepare(sampleRate_, maxBlockSize_);
		loadDefaultPatch();
	}
	catch (const std::exception& e) {
		WARN("Could not initialize Rack instance: %s", e.what());
		shutdown();
		return false;
	}
	catch (...) {
		WARN("Could not initialize Rack instance: unknown exception");
		shutdown();
		return false;
	}
	return true;
}

void RackInstance::shutdown() {
	// Release any persistent editor Window/NSOpenGLView/fonts before deleting
	// the Rack context they reference.
	destroyEditorResources(this);

	rack::Context* oldContext = context_;
	if (oldContext) {
		// Unregister the per-context virtual devices before the Context (and
		// its audio/MIDI Ports) is deleted so driver lookups cannot hand out
		// devices belonging to a dying context.
		unregisterVstAudioDevice(oldContext);
		unregisterVstMidiDevice(oldContext);
		if (audioDevice_)
			audioDevice_->quiesce();
		if (midiDevice_)
			midiDevice_->quiesce();

		// The editor backend must have been detached by the plugin before this point.
		{
			ContextGuard guard(oldContext);
			if (oldContext->window) {
				delete oldContext->window;
				oldContext->window = nullptr;
			}
			delete oldContext;
		}
		context_ = nullptr;
	}
	audioDevice_.reset();
	midiDevice_.reset();
	if (!tempDir_.empty()) {
		rack::system::removeRecursively(tempDir_);
		tempDir_.clear();
	}
}

void RackInstance::prepare(double sampleRate, int maxBlockSize) {
	if (sampleRate > 0)
		sampleRate_ = static_cast<int>(std::lround(sampleRate));
	if (maxBlockSize > 0)
		maxBlockSize_ = maxBlockSize;

	// Allocate just the host block size (with a small floor) instead of a
	// fixed 16384-frame scratch buffer. Grows when maxBlockSize grows; larger
	// host requests are clamped and tails silenced by the plugin.
	int capacity = std::max(maxBlockSize_, 64);
	if (capacity > bufferCapacity_) {
		bufferCapacity_ = capacity;
		inputBuffer_.assign(static_cast<size_t>(bufferCapacity_) * kVst3DeviceInputs, 0.f);
		outputBuffer_.assign(static_cast<size_t>(bufferCapacity_) * kVst3DeviceOutputs, 0.f);
	}

	if (!context_)
		return;
	ContextGuard guard(context_);
	if (audioDevice_)
		audioDevice_->setFormat(sampleRate_, maxBlockSize_);
	if (context_->engine)
		context_->engine->setSampleRate(static_cast<float>(sampleRate_));
}

void RackInstance::setActive(bool active) {
	active_ = active;
	if (!active_) {
		blockFrames_.store(0, std::memory_order_release);
		midiOutRing_.clear();
	}
}

void RackInstance::prepareBlock(int frames) {
	blockStartFrame_.store(context_ && context_->engine ? context_->engine->getFrame() : 0,
	                       std::memory_order_release);
	int clamped = active_ ? std::min(std::max(0, frames), bufferCapacity_) : 0;
	blockFrames_.store(clamped, std::memory_order_release);
	automationEventCount_ = 0;
	midiEventCount_ = 0;
	// Discard any undrained events from a previous block.
	midiOutRing_.clear();
}

void RackInstance::clearInputs() {
	int frames = std::min(blockFrames_.load(std::memory_order_relaxed), bufferCapacity_);
	if (frames > 0)
		std::fill_n(inputBuffer_.data(), static_cast<size_t>(frames) * kVst3DeviceInputs, 0.f);
}

void RackInstance::setInputChannel(int channel, const float* data, int frames) {
	if (channel < 0 || channel >= kVst3DeviceInputs)
		return;
	int count = std::min({frames, blockFrames_.load(std::memory_order_relaxed), bufferCapacity_});
	if (count <= 0)
		return;
	for (int i = 0; i < count; i++)
		inputBuffer_[static_cast<size_t>(i) * kVst3DeviceInputs + channel] = data ? data[i] : 0.f;
}

void RackInstance::setInputChannels(int firstChannel, float* const* channels, int channelCount, int frames) {
	if (!channels || channelCount <= 0 || firstChannel < 0 || firstChannel >= kVst3DeviceInputs)
		return;
	int mapped = std::min(channelCount, kVst3DeviceInputs - firstChannel);
	int count = std::min({frames, blockFrames_.load(std::memory_order_relaxed), bufferCapacity_});
	if (count <= 0 || mapped <= 0)
		return;
	for (int i = 0; i < count; i++) {
		float* dst = inputBuffer_.data() + static_cast<size_t>(i) * kVst3DeviceInputs + firstChannel;
		for (int c = 0; c < mapped; c++)
			dst[c] = channels[c] ? channels[c][i] : 0.f;
	}
}

void RackInstance::runAudio(int frames) {
	runAudioRange(0, frames);
}

void RackInstance::runAudioRange(int start, int frames) {
	if (!context_ || !context_->engine)
		return;

	int total = std::min(blockFrames_.load(std::memory_order_relaxed), bufferCapacity_);
	if (total <= 0)
		return;
	start = std::clamp(start, 0, total);
	frames = std::min(frames, total - start);
	if (frames <= 0)
		return;

	ContextGuard guard(context_);
	float* out = outputBuffer_.data() + static_cast<size_t>(start) * kVst3DeviceOutputs;
	const float* in = inputBuffer_.data() + static_cast<size_t>(start) * kVst3DeviceInputs;

	uint32_t fpuFlags = rack::system::getFpuFlags();
	if (audioDevice_ && audioDevice_->hasSubscribers()) {
		// processFromHost overwrites (zeros) the full interleaved output once.
		audioDevice_->processFromHost(in, out, frames);
	}
	else {
		std::fill_n(out, static_cast<size_t>(frames) * kVst3DeviceOutputs, 0.f);
		// No Core Audio module in the patch: keep MIDI/clock/LFO modules running
		// even though no module consumes or produces host audio.
		if (context_->engine->getNumModules() > 0)
			context_->engine->stepBlock(frames);
	}
	rack::system::setFpuFlags(fpuFlags);
}

void RackInstance::getOutputChannel(int channel, float* data, int frames) const {
	if (!data)
		return;
	int count = std::min({frames, blockFrames_.load(std::memory_order_relaxed), bufferCapacity_});
	if (channel < 0 || channel >= kVst3DeviceOutputs) {
		if (count > 0)
			std::memset(data, 0, sizeof(float) * count);
		return;
	}
	for (int i = 0; i < count; i++)
		data[i] = outputBuffer_[static_cast<size_t>(i) * kVst3DeviceOutputs + channel];
}

void RackInstance::getOutputChannels(int firstChannel, float* const* channels, int channelCount, int frames) const {
	if (!channels || channelCount <= 0)
		return;
	int count = std::min({frames, blockFrames_.load(std::memory_order_relaxed), bufferCapacity_});
	if (count <= 0)
		return;
	if (firstChannel < 0 || firstChannel >= kVst3DeviceOutputs) {
		for (int c = 0; c < channelCount; c++) {
			if (channels[c])
				std::memset(channels[c], 0, sizeof(float) * count);
		}
		return;
	}
	int mapped = std::min(channelCount, kVst3DeviceOutputs - firstChannel);
	for (int i = 0; i < count; i++) {
		const float* src = outputBuffer_.data() + static_cast<size_t>(i) * kVst3DeviceOutputs + firstChannel;
		for (int c = 0; c < mapped; c++) {
			if (channels[c])
				channels[c][i] = src[c];
		}
	}
	for (int c = mapped; c < channelCount; c++) {
		if (channels[c])
			std::memset(channels[c], 0, sizeof(float) * count);
	}
}

void RackInstance::clearBlockEvents() {
	automationEventCount_ = 0;
	midiEventCount_ = 0;
}

bool RackInstance::addAutomationEvent(int sampleOffset, uint32_t tag, double value) {
	if (automationEventCount_ < kMaxBlockAutomationEvents) {
		BlockAutomationEvent& event = automationEvents_[automationEventCount_++];
		event.sampleOffset = sampleOffset;
		event.tag = tag;
		event.value = value;
		return true;
	}
	// Bounded/coalesced: once full, update the latest point for the same tag
	// (keeps the newest value/offset) or drop additional tags.
	for (int i = automationEventCount_ - 1; i >= 0; i--) {
		if (automationEvents_[i].tag == tag) {
			automationEvents_[i].sampleOffset = sampleOffset;
			automationEvents_[i].value = value;
			return true;
		}
	}
	return false;
}

bool RackInstance::addMidiEvent(int sampleOffset, const uint8_t* bytes, size_t size) {
	if (!bytes || size == 0)
		return false;
	if (midiEventCount_ >= kMaxBlockMidiEvents)
		return false;
	if (size > BlockMidiEvent::kMaxBytes)
		size = BlockMidiEvent::kMaxBytes;
	BlockMidiEvent& event = midiEvents_[midiEventCount_++];
	event.sampleOffset = sampleOffset;
	event.size = static_cast<uint16_t>(size);
	std::memcpy(event.bytes, bytes, size);
	return true;
}

void RackInstance::sortBlockEvents() {
	for (int i = 0; i < automationEventCount_; i++)
		automationOrder_[i] = static_cast<uint16_t>(i);
	for (int i = 1; i < automationEventCount_; i++) {
		uint16_t key = automationOrder_[i];
		int32_t keyOffset = automationEvents_[key].sampleOffset;
		int j = i - 1;
		while (j >= 0 && automationEvents_[automationOrder_[j]].sampleOffset > keyOffset) {
			automationOrder_[j + 1] = automationOrder_[j];
			j--;
		}
		automationOrder_[j + 1] = key;
	}
	for (int i = 0; i < midiEventCount_; i++)
		midiOrder_[i] = static_cast<uint16_t>(i);
	for (int i = 1; i < midiEventCount_; i++) {
		uint16_t key = midiOrder_[i];
		int32_t keyOffset = midiEvents_[key].sampleOffset;
		int j = i - 1;
		while (j >= 0 && midiEvents_[midiOrder_[j]].sampleOffset > keyOffset) {
			midiOrder_[j + 1] = midiOrder_[j];
			j--;
		}
		midiOrder_[j + 1] = key;
	}
}

const BlockAutomationEvent& RackInstance::sortedAutomationEvent(int index) const {
	static const BlockAutomationEvent empty;
	if (index < 0 || index >= automationEventCount_)
		return empty;
	return automationEvents_[automationOrder_[index]];
}

const BlockMidiEvent& RackInstance::sortedMidiEvent(int index) const {
	static const BlockMidiEvent empty;
	if (index < 0 || index >= midiEventCount_)
		return empty;
	return midiEvents_[midiOrder_[index]];
}

void RackInstance::injectBlockMidi() {
	if (!midiDevice_)
		return;
	int frames = blockFrames_.load(std::memory_order_relaxed);
	if (frames <= 0)
		return;
	int64_t startFrame = blockStartFrame_.load(std::memory_order_relaxed);
	int maxOffset = std::max(0, frames - 1);
	for (int i = 0; i < midiEventCount_; i++) {
		const BlockMidiEvent& event = sortedMidiEvent(i);
		if (event.size == 0)
			continue;
		midiInjectScratch_.bytes.resize(event.size);
		std::memcpy(midiInjectScratch_.bytes.data(), event.bytes, event.size);
		int offset = std::clamp(static_cast<int>(event.sampleOffset), 0, maxOffset);
		midiInjectScratch_.setFrame(startFrame + offset);
		midiDevice_->injectMessage(midiInjectScratch_);
	}
}

void RackInstance::injectMidi(const rack::midi::Message& message, int sampleOffset) {
	if (!midiDevice_)
		return;
	rack::midi::Message msg = message;
	int frames = blockFrames_.load(std::memory_order_relaxed);
	int maxOffset = std::max(0, frames - 1);
	int offset = std::clamp(sampleOffset, 0, maxOffset);
	msg.setFrame(blockStartFrame_.load(std::memory_order_relaxed) + offset);
	midiDevice_->injectMessage(msg);
}

int RackInstance::midiOutputCount() const {
	return midiOutRing_.size();
}

bool RackInstance::getMidiOutput(int index, MidiOutputEvent* event) const {
	return midiOutRing_.peek(index, event);
}

bool RackInstance::popMidiOutput(MidiOutputEvent* event) {
	return midiOutRing_.pop(event);
}

const MidiOutputEvent* RackInstance::midiOutputEvent(int index) const {
	return nullptr;
	(void) index;
}

void RackInstance::onMidiOutput(const rack::midi::Message& message) {
	int frames = blockFrames_.load(std::memory_order_acquire);
	if (frames <= 0)
		return;
	size_t size = std::min(message.bytes.size(), MidiOutputEvent::kMaxBytes);
	int64_t startFrame = blockStartFrame_.load(std::memory_order_acquire);
	int32_t offset = 0;
	if (message.getFrame() >= 0) {
		int64_t diff = message.getFrame() - startFrame;
		offset = static_cast<int32_t>(std::clamp<int64_t>(diff, 0, frames - 1));
	}
	midiOutRing_.push(message.bytes.data(), size, offset);
}

void RackInstance::applyPortRewrite(void* node) {
	json_t* j = static_cast<json_t*>(node);
	if (!j)
		return;
	if (json_is_object(j)) {
		json_t* driverJ = json_object_get(j, "driver");
		bool hasPortShape = driverJ && json_is_integer(driverJ) &&
		                    (json_object_get(j, "deviceName") || json_object_get(j, "channel") ||
		                     json_object_get(j, "sampleRate") || json_object_get(j, "inputOffset") ||
		                     json_object_get(j, "outputOffset") || json_object_get(j, "blockSize"));
		if (hasPortShape) {
			json_object_set_new(j, "driver", json_integer(kVst3AudioDriverId));
			json_object_set_new(j, "deviceName", json_string(kVst3DeviceName));
			if (json_object_get(j, "sampleRate"))
				json_object_set_new(j, "sampleRate", json_real(0.0));
			if (json_object_get(j, "blockSize"))
				json_object_set_new(j, "blockSize", json_integer(0));
			if (json_t* inputOffsetJ = json_object_get(j, "inputOffset")) {
				int64_t offset = json_integer_value(inputOffsetJ);
				if (offset < 0 || offset >= kVst3DeviceInputs)
					json_object_set_new(j, "inputOffset", json_integer(0));
			}
			if (json_t* outputOffsetJ = json_object_get(j, "outputOffset")) {
				int64_t offset = json_integer_value(outputOffsetJ);
				if (offset < 0 || offset >= kVst3DeviceOutputs)
					json_object_set_new(j, "outputOffset", json_integer(0));
			}
		}
		const char* key;
		json_t* value;
		json_object_foreach(j, key, value) {
			if (json_is_object(value) || json_is_array(value))
				applyPortRewrite(value);
		}
	}
	else if (json_is_array(j)) {
		size_t index;
		json_t* value;
		json_array_foreach(j, index, value) {
			if (json_is_object(value) || json_is_array(value))
				applyPortRewrite(value);
		}
	}
}

void RackInstance::sanitizePatchJson(void* rootJ) {
	json_t* root = static_cast<json_t*>(rootJ);
	if (!root)
		return;
	json_t* modulesJ = json_object_get(root, "modules");
	if (!modulesJ || !json_is_array(modulesJ))
		return;
	size_t index;
	json_t* moduleJ;
	json_array_foreach(modulesJ, index, moduleJ) {
		json_t* dataJ = json_object_get(moduleJ, "data");
		if (dataJ)
			applyPortRewrite(dataJ);
	}
}

void RackInstance::loadDefaultPatch() {
	if (!context_)
		return;
	ContextGuard guard(context_);
	std::string templatePath = rack::asset::system("template.vcv");
	if (!rack::system::isFile(templatePath))
		return;
	try {
		rack::system::removeRecursively(context_->patch->autosavePath);
		rack::system::createDirectories(context_->patch->autosavePath);
		rack::system::unarchiveToDirectory(templatePath, context_->patch->autosavePath);
		std::string patchPath = rack::system::join(context_->patch->autosavePath, "patch.json");
		FILE* file = std::fopen(patchPath.c_str(), "r");
		if (!file)
			return;
		json_error_t error;
		JsonRef root(json_loadf(file, 0, &error));
		std::fclose(file);
		if (!root.value)
			return;
		sanitizePatchJson(root.value);
		context_->patch->fromJson(root.value);
		context_->patch->path = "";
		if (context_->history)
			context_->history->setSaved();
		surface_.refresh(context_->engine);
	}
	catch (rack::Exception& e) {
		WARN("Could not load default template patch: %s", e.what());
	}
	catch (const std::exception& e) {
		WARN("Could not load default template patch: %s", e.what());
	}
	catch (...) {
		WARN("Could not load default template patch: unknown exception");
	}
}

void RackInstance::setEditorSize(int width, int height) {
	width = std::max(kEditorMinWidth, std::min(kEditorMaxWidth, width));
	height = std::max(kEditorMinHeight, std::min(kEditorMaxHeight, height));
	editorWidth_.store(width, std::memory_order_relaxed);
	editorHeight_.store(height, std::memory_order_relaxed);
	hasEditorSize_.store(true, std::memory_order_relaxed);
}

bool RackInstance::captureStateForSave(StateSaveCapture* capture) {
	if (!context_ || !capture)
		return false;
	ContextGuard guard(context_);

	// Capture the view state (zoom, scroll, editor size) for this instance.
	capture->viewZoom = 1.0;
	capture->viewScrollX = 0.0;
	capture->viewScrollY = 0.0;
	if (context_->scene && context_->scene->rackScroll) {
		capture->viewZoom = context_->scene->rackScroll->getZoom();
		rack::math::Vec gridOffset = context_->scene->rackScroll->getGridOffset();
		capture->viewScrollX = gridOffset.x;
		capture->viewScrollY = gridOffset.y;
	}
	capture->hasEditorSize = hasEditorSize();
	capture->editorWidth = editorWidth();
	capture->editorHeight = editorHeight();
	capture->bindings = surface_.exportMapping();
	capture->autosavePath = context_->patch->autosavePath;

	std::string lastPath = context_->patch->path;
	context_->patch->path = "";
	bool ok = false;
	try {
		context_->engine->prepareSave();
		context_->patch->saveAutosave();
		context_->patch->cleanAutosave();
		// Capture a patch thumbnail when a visible editor GL context is active
		// on this thread; otherwise preserve any thumbnail loaded from state.
		rack::thumbnail::savePatchThumbnail(context_->scene ? context_->scene->rack : nullptr,
		                                    context_->patch->autosavePath);
		ok = true;
	}
	catch (rack::Exception& e) {
		WARN("Could not serialize Rack patch: %s", e.what());
	}
	catch (const std::exception& e) {
		WARN("Could not serialize Rack patch: %s", e.what());
	}
	catch (...) {
		WARN("Could not serialize Rack patch: unknown exception");
	}
	context_->patch->path = lastPath;
	return ok;
}

bool RackInstance::finishStateSave(const StateSaveCapture& capture, std::vector<uint8_t>* out) {
	if (!out)
		return false;
	std::vector<uint8_t> archive;
	try {
		// Heavy compression reads the autosave directory outside process/UI/
		// audio locks; system::archiveDirectory serializes libarchive calls.
		archive = rack::system::archiveDirectory(capture.autosavePath, 1);
	}
	catch (rack::Exception& e) {
		WARN("Could not archive Rack patch: %s", e.what());
		return false;
	}
	catch (const std::exception& e) {
		WARN("Could not archive Rack patch: %s", e.what());
		return false;
	}
	catch (...) {
		WARN("Could not archive Rack patch: unknown exception");
		return false;
	}

	out->clear();
	out->reserve(48 + capture.bindings.size() * 16 + archive.size());
	writeU32(out, kStateMagic);
	writeU32(out, kStateVersion);
	writeU32(out, static_cast<uint32_t>(archive.size()));
	// Version 3: per-instance view state (editor size, zoom, scroll offset).
	writeU32(out, capture.hasEditorSize ? 1u : 0u);
	writeU32(out, static_cast<uint32_t>(capture.editorWidth));
	writeU32(out, static_cast<uint32_t>(capture.editorHeight));
	writeF64(out, capture.viewZoom);
	writeF64(out, capture.viewScrollX);
	writeF64(out, capture.viewScrollY);
	writeU32(out, static_cast<uint32_t>(capture.bindings.size()));
	for (const ParameterSlotBinding& binding : capture.bindings) {
		writeU32(out, binding.slot);
		writeU64(out, static_cast<uint64_t>(binding.moduleId));
		writeU32(out, static_cast<uint32_t>(binding.paramId));
		writeU32(out, 0);
	}
	out->insert(out->end(), archive.begin(), archive.end());
	return true;
}

bool RackInstance::saveState(std::vector<uint8_t>* out) {
	StateSaveCapture capture;
	if (!captureStateForSave(&capture))
		return false;
	return finishStateSave(capture, out);
}

bool RackInstance::stageState(const std::vector<uint8_t>& data, StagedRackState* out) {
	if (!context_ || !out)
		return false;

	size_t offset = 0;
	uint32_t magic = 0, version = 0, size = 0;
	if (!readU32(data, &offset, &magic) || !readU32(data, &offset, &version) ||
	    !readU32(data, &offset, &size))
		return false;
	if (magic != kStateMagic || version < 1 || version > kStateVersion)
		return false;

	if (out->rootJ) {
		json_decref(out->rootJ);
		out->rootJ = nullptr;
	}
	if (!out->stageDir.empty()) {
		rack::system::removeRecursively(out->stageDir);
		out->stageDir.clear();
	}
	out->bindings.clear();
	out->version = static_cast<int>(version);
	out->savedHasSize = false;
	out->savedWidth = 1024;
	out->savedHeight = 720;
	out->savedZoom = 1.0;
	out->savedScrollX = 0.0;
	out->savedScrollY = 0.0;
	if (version >= 3) {
		uint32_t hasSize = 0, width = 0, height = 0;
		if (!readU32(data, &offset, &hasSize) || !readU32(data, &offset, &width) ||
		    !readU32(data, &offset, &height) || !readF64(data, &offset, &out->savedZoom) ||
		    !readF64(data, &offset, &out->savedScrollX) || !readF64(data, &offset, &out->savedScrollY))
			return false;
		out->savedHasSize = hasSize != 0;
		out->savedWidth = static_cast<int>(width);
		out->savedHeight = static_cast<int>(height);
	}

	if (version >= 2) {
		uint32_t mappingCount = 0;
		if (!readU32(data, &offset, &mappingCount))
			return false;
		if (mappingCount > 4096)
			return false;
		out->bindings.reserve(mappingCount);
		for (uint32_t i = 0; i < mappingCount; i++) {
			uint32_t slot = 0, paramId = 0, reserved = 0;
			uint64_t moduleId = 0;
			if (!readU32(data, &offset, &slot) || !readU64(data, &offset, &moduleId) ||
			    !readU32(data, &offset, &paramId) || !readU32(data, &offset, &reserved))
				return false;
			ParameterSlotBinding binding;
			binding.slot = slot;
			binding.moduleId = static_cast<int64_t>(moduleId);
			binding.paramId = static_cast<int32_t>(paramId);
			out->bindings.push_back(binding);
		}
	}
	if (offset + size > data.size())
		return false;
	std::vector<uint8_t> archive(data.begin() + offset, data.begin() + offset + size);

	// Each staging operation gets its own directory so concurrent setState
	// calls for the same instance cannot race on restore-stage contents.
	uint64_t stageId = stageCounter_.fetch_add(1, std::memory_order_relaxed);
	out->stageDir = rack::system::join(tempDir_, "restore-stage-" + std::to_string(stageId));
	try {
		// Validate and extract the archive into a staging directory before
		// clearing the current patch, so corrupt state never destroys it.
		rack::system::removeRecursively(out->stageDir);
		rack::system::createDirectories(out->stageDir);
		rack::system::unarchiveToDirectory(archive, out->stageDir);
		std::string stagedPatchPath = rack::system::join(out->stageDir, "patch.json");
		FILE* stagedFile = std::fopen(stagedPatchPath.c_str(), "r");
		if (!stagedFile) {
			rack::system::removeRecursively(out->stageDir);
			out->stageDir.clear();
			return false;
		}
		json_error_t error;
		JsonRef root(json_loadf(stagedFile, 0, &error));
		std::fclose(stagedFile);
		if (!root.value) {
			rack::system::removeRecursively(out->stageDir);
			out->stageDir.clear();
			return false;
		}
		// Load only the user plugins referenced by this patch (promoting
		// background-staged plugins when possible) before taking the
		// exclusive audio/UI lock.
		rack::plugin::loadPluginsForJson(root.value);
		sanitizePatchJson(root.value);
		out->rootJ = root.release();
	}
	catch (rack::Exception& e) {
		rack::system::removeRecursively(out->stageDir);
		out->stageDir.clear();
		WARN("Could not stage Rack state: %s", e.what());
		return false;
	}
	catch (const std::exception& e) {
		rack::system::removeRecursively(out->stageDir);
		out->stageDir.clear();
		WARN("Could not stage Rack state: %s", e.what());
		return false;
	}
	catch (...) {
		rack::system::removeRecursively(out->stageDir);
		out->stageDir.clear();
		WARN("Could not stage Rack state: unknown exception");
		return false;
	}
	return true;
}

bool RackInstance::commitStagedState(StagedRackState* staged) {
	if (!context_ || !staged || !staged->rootJ)
		return false;
	ContextGuard guard(context_);
	JsonRef root(staged->rootJ);
	staged->rootJ = nullptr;

	try {
		context_->patch->clear();
		rack::system::removeRecursively(context_->patch->autosavePath);
		if (!staged->stageDir.empty()) {
			// Reuse the already-extracted staging directory instead of
			// extracting the archive a second time.
			if (!rack::system::rename(staged->stageDir, context_->patch->autosavePath)) {
				rack::system::createDirectories(context_->patch->autosavePath);
				rack::system::copy(staged->stageDir, context_->patch->autosavePath);
				rack::system::removeRecursively(staged->stageDir);
			}
			staged->stageDir.clear();
		}
		else {
			rack::system::createDirectories(context_->patch->autosavePath);
		}
		context_->patch->fromJson(root.value);
		context_->patch->path = "";
		if (context_->history)
			context_->history->setSaved();
		if (staged->version >= 2)
			surface_.importMapping(staged->bindings);
		if (staged->version >= 3) {
			if (context_->scene && context_->scene->rackScroll) {
				if (std::isfinite(staged->savedZoom) && staged->savedZoom >= 0.25 && staged->savedZoom <= 4.0) {
					context_->scene->rackScroll->setZoom(static_cast<float>(staged->savedZoom));
					if (std::isfinite(staged->savedScrollX) && std::isfinite(staged->savedScrollY))
						context_->scene->rackScroll->setGridOffset(rack::math::Vec(staged->savedScrollX, staged->savedScrollY));
				}
			}
			if (staged->savedHasSize && staged->savedWidth >= kEditorMinWidth && staged->savedWidth <= kEditorMaxWidth &&
			    staged->savedHeight >= kEditorMinHeight && staged->savedHeight <= kEditorMaxHeight) {
				setEditorSize(staged->savedWidth, staged->savedHeight);
			}
		}
		surface_.refresh(context_->engine);
	}
	catch (rack::Exception& e) {
		WARN("Could not restore Rack state: %s", e.what());
		return false;
	}
	catch (const std::exception& e) {
		WARN("Could not restore Rack state: %s", e.what());
		return false;
	}
	catch (...) {
		WARN("Could not restore Rack state: unknown exception");
		return false;
	}
	return true;
}

bool RackInstance::loadState(const std::vector<uint8_t>& data) {
	if (!context_)
		return false;
	StagedRackState staged;
	if (!stageState(data, &staged))
		return false;
	ContextGuard guard(context_);
	return commitStagedState(&staged);
}

} // namespace rackvst3
