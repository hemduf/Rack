#include "instance.h"
#include "audio_driver.h"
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

namespace rackvst3 {

namespace {

constexpr uint32_t kStateMagic = 0x33564B52; // "RKV3" little-endian
constexpr uint32_t kStateVersion = 3;

constexpr int kEditorMinWidth = 640;
constexpr int kEditorMinHeight = 480;
constexpr int kEditorMaxWidth = 16384;
constexpr int kEditorMaxHeight = 16384;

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

ContextGuard::ContextGuard(rack::Context* context) : previous_(rack::contextGet()) {
	rack::contextSet(context);
}

ContextGuard::~ContextGuard() {
	rack::contextSet(previous_);
}

RackInstance::RackInstance(int instanceId) : instanceId_(instanceId) {}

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

	audioDevice_ = new VstAudioDevice;
	audioDevice_->setFormat(sampleRate_, maxBlockSize_);
	registerVstAudioDevice(context_, audioDevice_);

	midiDevice_ = new VstMidiDevice(this);
	registerVstMidiDevice(context_, midiDevice_);

	prepare(sampleRate_, maxBlockSize_);
	loadDefaultPatch();
	return true;
}

void RackInstance::shutdown() {
	if (!context_)
		return;

	rack::Context* oldContext = context_;

	// The editor backend must have been detached by the plugin before this point.
	{
		ContextGuard guard(context_);
		if (context_->window) {
			delete context_->window;
			context_->window = nullptr;
		}
		delete context_;
		context_ = nullptr;
	}

	unregisterVstAudioDevice(oldContext);
	unregisterVstMidiDevice(oldContext);
	delete audioDevice_;
	audioDevice_ = nullptr;
	delete midiDevice_;
	midiDevice_ = nullptr;
	rack::system::removeRecursively(tempDir_);
}

void RackInstance::prepare(double sampleRate, int maxBlockSize) {
	if (sampleRate > 0)
		sampleRate_ = static_cast<int>(std::lround(sampleRate));
	if (maxBlockSize > 0)
		maxBlockSize_ = maxBlockSize;

	int capacity = std::max(maxBlockSize_, 16384);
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
		std::lock_guard<std::mutex> lock(midiOutMutex_);
		blockFrames_ = 0;
		midiOutCount_.store(0);
	}
}

void RackInstance::prepareBlock(int frames) {
	std::lock_guard<std::mutex> lock(midiOutMutex_);
	blockStartFrame_ = context_ && context_->engine ? context_->engine->getFrame() : 0;
	blockFrames_ = active_ ? std::max(0, frames) : 0;
	midiOutCount_.store(0);
}

void RackInstance::clearInputs() {
	int frames = std::min(blockFrames_, bufferCapacity_);
	if (frames > 0)
		std::fill_n(inputBuffer_.data(), static_cast<size_t>(frames) * kVst3DeviceInputs, 0.f);
}

void RackInstance::setInputChannel(int channel, const float* data, int frames) {
	if (channel < 0 || channel >= kVst3DeviceInputs)
		return;
	int count = std::min({frames, blockFrames_, bufferCapacity_});
	if (count <= 0)
		return;
	for (int i = 0; i < count; i++) {
		inputBuffer_[static_cast<size_t>(i) * kVst3DeviceInputs + channel] = data ? data[i] : 0.f;
	}
}

void RackInstance::runAudio(int frames) {
	runAudioRange(0, frames);
}

void RackInstance::runAudioRange(int start, int frames) {
	if (!context_ || !context_->engine)
		return;
	int total = std::min(blockFrames_, bufferCapacity_);
	if (total <= 0)
		return;
	start = std::clamp(start, 0, total);
	frames = std::min(frames, total - start);
	if (frames <= 0)
		return;

	ContextGuard guard(context_);
	float* out = outputBuffer_.data() + static_cast<size_t>(start) * kVst3DeviceOutputs;
	const float* in = inputBuffer_.data() + static_cast<size_t>(start) * kVst3DeviceInputs;
	std::fill_n(out, static_cast<size_t>(frames) * kVst3DeviceOutputs, 0.f);

	uint32_t fpuFlags = rack::system::getFpuFlags();
	if (audioDevice_ && audioDevice_->hasSubscribers()) {
		audioDevice_->processFromHost(in, out, frames);
	}
	else {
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
	int count = std::min({frames, blockFrames_, bufferCapacity_});
	if (channel < 0 || channel >= kVst3DeviceOutputs) {
		if (count > 0)
			std::memset(data, 0, sizeof(float) * count);
		return;
	}
	for (int i = 0; i < count; i++) {
		data[i] = outputBuffer_[static_cast<size_t>(i) * kVst3DeviceOutputs + channel];
	}
}

void RackInstance::injectMidi(const rack::midi::Message& message, int sampleOffset) {
	if (!midiDevice_)
		return;
	rack::midi::Message msg = message;
	int maxOffset = std::max(0, blockFrames_ - 1);
	int offset = std::clamp(sampleOffset, 0, maxOffset);
	msg.setFrame(blockStartFrame_ + offset);
	midiDevice_->injectMessage(msg);
}

int RackInstance::midiOutputCount() const {
	return std::min(midiOutCount_.load(std::memory_order_acquire), kMaxMidiOutEvents);
}

bool RackInstance::getMidiOutput(int index, MidiOutputEvent* event) const {
	if (!event || index < 0)
		return false;
	std::lock_guard<std::mutex> lock(midiOutMutex_);
	int count = std::min(midiOutCount_.load(), kMaxMidiOutEvents);
	if (index >= count)
		return false;
	*event = midiOutEvents_[index];
	return true;
}

const MidiOutputEvent* RackInstance::midiOutputEvent(int index) const {
	return nullptr;
	(void) index;
}

void RackInstance::onMidiOutput(const rack::midi::Message& message) {
	std::lock_guard<std::mutex> lock(midiOutMutex_);
	if (blockFrames_ <= 0)
		return;
	int index = midiOutCount_.fetch_add(1, std::memory_order_acq_rel);
	if (index < 0 || index >= kMaxMidiOutEvents)
		return;
	MidiOutputEvent& event = midiOutEvents_[index];
	event.size = static_cast<uint16_t>(std::min<size_t>(message.bytes.size(), MidiOutputEvent::kMaxBytes));
	if (event.size > 0)
		std::memcpy(event.bytes, message.bytes.data(), event.size);
	if (message.getFrame() >= 0) {
		int64_t offset = message.getFrame() - blockStartFrame_;
		event.sampleOffset = static_cast<int32_t>(std::clamp<int64_t>(offset, 0, blockFrames_ - 1));
	}
	else {
		event.sampleOffset = 0;
	}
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
		json_t* rootJ = json_loadf(file, 0, &error);
		std::fclose(file);
		if (!rootJ)
			return;
		sanitizePatchJson(rootJ);
		context_->patch->fromJson(rootJ);
		context_->patch->path = "";
		if (context_->history)
			context_->history->setSaved();
		json_decref(rootJ);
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

bool RackInstance::saveState(std::vector<uint8_t>* out) {
	if (!context_ || !out)
		return false;
	ContextGuard guard(context_);

	// Capture the view state (zoom, scroll, editor size) for this instance.
	double viewZoom = 1.0;
	double viewScrollX = 0.0;
	double viewScrollY = 0.0;
	if (context_->scene && context_->scene->rackScroll) {
		viewZoom = context_->scene->rackScroll->getZoom();
		rack::math::Vec gridOffset = context_->scene->rackScroll->getGridOffset();
		viewScrollX = gridOffset.x;
		viewScrollY = gridOffset.y;
	}
	bool hasSize = hasEditorSize();
	int width = editorWidth();
	int height = editorHeight();

	std::vector<uint8_t> archive;
	std::string lastPath = context_->patch->path;
	context_->patch->path = "";
	try {
		context_->engine->prepareSave();
		context_->patch->saveAutosave();
		context_->patch->cleanAutosave();
		archive = rack::system::archiveDirectory(context_->patch->autosavePath, 1);
	}
	catch (rack::Exception& e) {
		context_->patch->path = lastPath;
		WARN("Could not serialize Rack patch: %s", e.what());
		return false;
	}
	catch (const std::exception& e) {
		context_->patch->path = lastPath;
		WARN("Could not serialize Rack patch: %s", e.what());
		return false;
	}
	catch (...) {
		context_->patch->path = lastPath;
		WARN("Could not serialize Rack patch: unknown exception");
		return false;
	}
	context_->patch->path = lastPath;

	std::vector<ParameterSlotBinding> bindings = surface_.exportMapping();
	out->clear();
	out->reserve(48 + bindings.size() * 16 + archive.size());
	writeU32(out, kStateMagic);
	writeU32(out, kStateVersion);
	writeU32(out, static_cast<uint32_t>(archive.size()));
	// Version 3: per-instance view state (editor size, zoom, scroll offset).
	writeU32(out, hasSize ? 1u : 0u);
	writeU32(out, static_cast<uint32_t>(width));
	writeU32(out, static_cast<uint32_t>(height));
	writeF64(out, viewZoom);
	writeF64(out, viewScrollX);
	writeF64(out, viewScrollY);
	writeU32(out, static_cast<uint32_t>(bindings.size()));
	for (const ParameterSlotBinding& binding : bindings) {
		writeU32(out, binding.slot);
		writeU64(out, static_cast<uint64_t>(binding.moduleId));
		writeU32(out, static_cast<uint32_t>(binding.paramId));
		writeU32(out, 0);
	}
	out->insert(out->end(), archive.begin(), archive.end());
	return true;
}

bool RackInstance::loadState(const std::vector<uint8_t>& data) {
	if (!context_)
		return false;
	size_t offset = 0;
	uint32_t magic = 0, version = 0, size = 0;
	if (!readU32(data, &offset, &magic) || !readU32(data, &offset, &version) ||
	    !readU32(data, &offset, &size))
		return false;
	if (magic != kStateMagic || version < 1 || version > kStateVersion)
		return false;

	bool savedHasSize = false;
	int savedWidth = 1024;
	int savedHeight = 720;
	double savedZoom = 1.0;
	double savedScrollX = 0.0;
	double savedScrollY = 0.0;
	if (version >= 3) {
		uint32_t hasSize = 0, width = 0, height = 0;
		if (!readU32(data, &offset, &hasSize) || !readU32(data, &offset, &width) ||
		    !readU32(data, &offset, &height) || !readF64(data, &offset, &savedZoom) ||
		    !readF64(data, &offset, &savedScrollX) || !readF64(data, &offset, &savedScrollY))
			return false;
		savedHasSize = hasSize != 0;
		savedWidth = static_cast<int>(width);
		savedHeight = static_cast<int>(height);
	}

	std::vector<ParameterSlotBinding> bindings;
	if (version >= 2) {
		uint32_t mappingCount = 0;
		if (!readU32(data, &offset, &mappingCount))
			return false;
		if (mappingCount > 4096)
			return false;
		bindings.reserve(mappingCount);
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
			bindings.push_back(binding);
		}
	}
	if (offset + size > data.size())
		return false;
	std::vector<uint8_t> archive(data.begin() + offset, data.begin() + offset + size);

	std::string stageDir = rack::system::join(tempDir_, "restore-stage");
	try {
		// Validate and extract the archive into a staging directory before
		// clearing the current patch, so corrupt state never destroys it.
		rack::system::removeRecursively(stageDir);
		rack::system::createDirectories(stageDir);
		rack::system::unarchiveToDirectory(archive, stageDir);
		std::string stagedPatchPath = rack::system::join(stageDir, "patch.json");
		FILE* stagedFile = std::fopen(stagedPatchPath.c_str(), "r");
		if (!stagedFile) {
			rack::system::removeRecursively(stageDir);
			return false;
		}
		json_error_t error;
		json_t* rootJ = json_loadf(stagedFile, 0, &error);
		std::fclose(stagedFile);
		if (!rootJ) {
			rack::system::removeRecursively(stageDir);
			return false;
		}
		// Load only the user plugins referenced by this patch (promoting
		// background-staged plugins when possible) before instantiating modules.
		// The browser model database is refreshed later on the UI thread.
		rack::plugin::loadPluginsForJson(rootJ);
		sanitizePatchJson(rootJ);

		ContextGuard guard(context_);
		context_->patch->clear();
		rack::system::removeRecursively(context_->patch->autosavePath);
		rack::system::createDirectories(context_->patch->autosavePath);
		rack::system::unarchiveToDirectory(archive, context_->patch->autosavePath);
		context_->patch->fromJson(rootJ);
		json_decref(rootJ);
		rack::system::removeRecursively(stageDir);
		context_->patch->path = "";
		if (context_->history)
			context_->history->setSaved();
		if (version >= 2)
			surface_.importMapping(bindings);
		if (version >= 3) {
			if (context_->scene && context_->scene->rackScroll) {
				if (std::isfinite(savedZoom) && savedZoom >= 0.25 && savedZoom <= 4.0) {
					context_->scene->rackScroll->setZoom(static_cast<float>(savedZoom));
					if (std::isfinite(savedScrollX) && std::isfinite(savedScrollY))
						context_->scene->rackScroll->setGridOffset(rack::math::Vec(savedScrollX, savedScrollY));
				}
			}
			if (savedHasSize && savedWidth >= kEditorMinWidth && savedWidth <= kEditorMaxWidth &&
			    savedHeight >= kEditorMinHeight && savedHeight <= kEditorMaxHeight) {
				setEditorSize(savedWidth, savedHeight);
			}
		}
		surface_.refresh(context_->engine);
	}
	catch (rack::Exception& e) {
		rack::system::removeRecursively(rack::system::join(tempDir_, "restore-stage"));
		WARN("Could not restore Rack state: %s", e.what());
		return false;
	}
	catch (const std::exception& e) {
		rack::system::removeRecursively(rack::system::join(tempDir_, "restore-stage"));
		WARN("Could not restore Rack state: %s", e.what());
		return false;
	}
	catch (...) {
		rack::system::removeRecursively(rack::system::join(tempDir_, "restore-stage"));
		WARN("Could not restore Rack state: unknown exception");
		return false;
	}
	return true;
}

} // namespace rackvst3
