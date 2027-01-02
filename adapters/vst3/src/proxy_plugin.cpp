// Process-isolated VST3 proxy: owns only the VST3 interface/parameter/state
// mirror in the DAW process and delegates all Rack/libRack work, plugin code,
// browser, MCP, scripts and audio/MIDI processing to rack-vst3-host over IPC.
// This binary intentionally does not link or load libRack.dylib.

#include "editor_proxy.h"
#include "ipc.h"
#include "vst3_ids.h"

#include "base/source/fstreamer.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/keycodes.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/vstspeaker.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

namespace rackvst3 {

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

struct MidiOutputEvent {
	static constexpr size_t kMaxBytes = ipc::kMaxMidiBytes;
	uint8_t bytes[ipc::kMaxMidiBytes] = {};
	uint16_t size = 0;
	int32_t sampleOffset = 0;
};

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

int currentPid() {
	return static_cast<int>(getpid());
}

double bitsToDouble(uint64_t bits) {
	double value = 0.0;
	std::memcpy(&value, &bits, sizeof(value));
	return value;
}

uint64_t doubleToBits(double value) {
	uint64_t bits = 0;
	std::memcpy(&bits, &value, sizeof(bits));
	return bits;
}

bool parseStateEditorSize(const std::vector<uint8_t>& data, int* width, int* height) {
	if (!width || !height || data.size() < 28)
		return false;
	auto readU32 = [&](size_t off) -> uint32_t {
		return static_cast<uint32_t>(data[off]) |
		       (static_cast<uint32_t>(data[off + 1]) << 8) |
		       (static_cast<uint32_t>(data[off + 2]) << 16) |
		       (static_cast<uint32_t>(data[off + 3]) << 24);
	};
	if (readU32(0) != 0x33564B52 || readU32(4) < 3)
		return false;
	if (readU32(12) == 0)
		return false;
	uint32_t w = readU32(16), h = readU32(20);
	if (w < 1 || h < 1 || w > 16384 || h > 16384)
		return false;
	*width = static_cast<int>(w);
	*height = static_cast<int>(h);
	return true;
}

void proxyModuleAnchor() {}

std::string proxyModulePath() {
	Dl_info info = {};
	if (dladdr(reinterpret_cast<void*>(&proxyModuleAnchor), &info) && info.dli_fname)
		return info.dli_fname;
	return "";
}

std::string directoryOfPath(const std::string& path) {
	size_t pos = path.find_last_of("/\\");
	return pos == std::string::npos ? "" : path.substr(0, pos);
}

std::string parentOfPath(const std::string& path) {
	size_t end = path.find_last_of("/\\");
	if (end == std::string::npos)
		return "";
	end = path.find_last_of("/\\", end - 1);
	return end == std::string::npos ? "" : path.substr(0, end);
}

std::string resolveHostExecutable() {
	const char* env = std::getenv("RACK_VST3_HOST_PATH");
	if (env && *env)
		return env;
	std::string exe = proxyModulePath();
	std::string dir = directoryOfPath(exe);
	if (dir.empty())
		return "";
	return dir + "/rack-vst3-host";
}

std::string resolveResourcesDir() {
	const char* env = std::getenv("RACK_VST3_RESOURCES");
	if (env && *env)
		return env;
	std::string exe = proxyModulePath();
	std::string exeDir = directoryOfPath(exe);
	std::string contentsDir = directoryOfPath(exeDir);
	std::string resources = contentsDir.empty() ? exeDir + "/Resources" : contentsDir + "/Resources";
	return resources;
}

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

} // namespace

class ProxyProcessor;

class ProxyHost {
public:
	explicit ProxyHost(ProxyProcessor* owner) : owner_(owner) {}
	~ProxyHost() { stop(); }

	bool start();
	void stop();

	bool isAlive() const { return alive_.load(std::memory_order_acquire) && !restarting_.load(std::memory_order_acquire); }
	bool isRestarting() const { return restarting_.load(std::memory_order_acquire); }
	ipc::SharedMapping* mapping() { return &shm_; }

	bool prepare(double sampleRate, int maxBlockSize);
	bool setActive(bool active);
	bool setProcessing(bool processing);
	bool setState(const std::vector<uint8_t>& data);
	bool getState(std::vector<uint8_t>* out);
	bool setParam(uint32_t slot, double normalized);
	bool formatParam(uint32_t slot, double normalized, std::string* out);
	bool parseParam(uint32_t slot, const std::string& text, double* normalizedOut);
	bool fetchMetadata(bool notify);
	std::shared_ptr<const ipc::MetadataWire> metadataSnapshot() const;
	bool readMirror(uint32_t slot, double* normalized) const;

	bool editorOpen(int width, int height, float contentScale);
	void editorClose();
	bool editorResize(int width, int height, float contentScale);
	bool sendEditorInput(const ipc::EditorInputRequest& request);

	bool hasLastState() const;
	std::vector<uint8_t> lastStateCopy() const;

	std::function<void()> onMetadataUpdated;
	std::function<void()> onRecovered;

private:
	bool spawnAndConnectLocked();
	void cleanupLocked();
	bool requestLocked(uint16_t type, const std::vector<uint8_t>& payload, std::vector<uint8_t>* responseOut, uint16_t* responseTypeOut, int timeoutMs);
	bool request(uint16_t type, const std::vector<uint8_t>& payload, std::vector<uint8_t>* responseOut, uint16_t* responseTypeOut, int timeoutMs);
	void watchdogLoop();
	void pauseAudioForRestart();
	void resumeAudioAfterRestart();
	void syncMirrorFromShmLocked(const ipc::MetadataWire& wire);

	ProxyProcessor* owner_ = nullptr;
	std::string hostPath_;
	std::string resourcesDir_;
	int instanceId_ = 0;
	std::string label_;
	std::string instanceDir_;
	std::string shmPath_;
	std::string socketPath_;

	ipc::SharedMapping shm_;
	std::unique_ptr<ipc::SpawnedProcess> process_;
	std::recursive_mutex controlMutex_;
	int controlFd_ = -1;
	uint32_t nextRequestId_ = 1;

	mutable std::shared_mutex metaMutex_;
	std::shared_ptr<const ipc::MetadataWire> metadata_;

	mutable std::mutex lastStateMutex_;
	std::vector<uint8_t> lastState_;
	bool hasLastState_ = false;

	std::atomic<bool> started_{false};
	std::atomic<bool> stopping_{false};
	std::atomic<bool> alive_{false};
	std::atomic<bool> restarting_{false};
	std::atomic<bool> pauseForRestart_{false};
	std::atomic<int> inProcess_{0};
	std::atomic<bool> desiredActive_{false};
	std::atomic<bool> desiredProcessing_{false};
	double sampleRate_ = 44100.0;
	int maxBlockSize_ = 256;
	bool editorWanted_ = false;
	int editorWidth_ = 1024;
	int editorHeight_ = 720;
	float editorScale_ = 1.0f;

	std::thread watchdog_;
	std::mutex watchdogMutex_;
	std::condition_variable watchdogCv_;
	std::atomic<uint32_t> backoffIndex_{0};
	std::atomic<uint32_t> restartCount_{0};
	std::chrono::steady_clock::time_point lastStableStart_;
	uint32_t lastHeartbeat_ = 0;
	std::chrono::steady_clock::time_point lastHeartbeatChange_;
	uint32_t lastMetadataRevision_ = 0;

	friend class ProxyProcessor;
};

bool ProxyHost::requestLocked(uint16_t type, const std::vector<uint8_t>& payload, std::vector<uint8_t>* responseOut, uint16_t* responseTypeOut, int timeoutMs) {
	if (controlFd_ < 0)
		return false;
	ipc::Frame frame;
	frame.type = type;
	frame.requestId = nextRequestId_++;
	frame.payload = payload;
	if (!ipc::writeFrame(controlFd_, frame, std::min(timeoutMs, 2000)))
		return false;
	ipc::Frame response;
	if (!ipc::readFrame(controlFd_, &response, timeoutMs))
		return false;
	if (response.requestId != frame.requestId)
		return false;
	if (response.type != ipc::kRspOk && response.type != ipc::kRspData && response.type != ipc::kRspPong)
		return false;
	if (responseTypeOut)
		*responseTypeOut = response.type;
	if (responseOut)
		*responseOut = std::move(response.payload);
	return true;
}

bool ProxyHost::request(uint16_t type, const std::vector<uint8_t>& payload, std::vector<uint8_t>* responseOut, uint16_t* responseTypeOut, int timeoutMs) {
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (!alive_.load(std::memory_order_acquire) && type != ipc::kReqShutdown && type != ipc::kReqHello && type != ipc::kReqSetActive)
		return false;
	return requestLocked(type, payload, responseOut, responseTypeOut, timeoutMs);
}

void ProxyHost::cleanupLocked() {
	if (controlFd_ >= 0) {
		::close(controlFd_);
		controlFd_ = -1;
	}
	if (process_) {
		if (process_->pid > 0) {
			// Best effort graceful shutdown was already attempted by stop().
			process_->terminate(100);
		}
		process_.reset();
	}
	if (shm_.valid())
		shm_.close();
	if (!instanceDir_.empty()) {
		ipc::removeInstanceDir(instanceDir_);
		instanceDir_.clear();
	}
}

bool ProxyHost::spawnAndConnectLocked() {
	cleanupLocked();
	const char* baseEnv = std::getenv("RACK_VST3_IPC_DIR");
	if (baseEnv && *baseEnv) {
		std::error_code ec;
		std::filesystem::create_directories(baseEnv, ec);
		::chmod(baseEnv, 0700);
		instanceDir_ = std::string(baseEnv) + "/inst-" + std::to_string(currentPid()) + "-" + std::to_string(instanceId_) + "-" + std::to_string(restartCount_.load(std::memory_order_relaxed));
		std::filesystem::create_directories(instanceDir_, ec);
		::chmod(instanceDir_.c_str(), 0700);
	}
	else {
		if (!ipc::createInstanceDir(&instanceDir_))
			return false;
	}
	shmPath_ = instanceDir_ + "/shm";
	socketPath_ = instanceDir_ + "/control.sock";
	if (!shm_.create(shmPath_))
		return false;
	shm_.header()->helperRestarts.store(restartCount_.load(std::memory_order_relaxed), std::memory_order_release);

	process_ = std::make_unique<ipc::SpawnedProcess>();
	std::vector<std::string> args = {
		hostPath_,
		"--instance", std::to_string(instanceId_),
		"--label", label_,
		"--dir", instanceDir_,
		"--shm", shmPath_,
		"--socket", socketPath_,
		"--resources", resourcesDir_,
	};
	std::string spawnError;
	if (!process_->spawn(args, {}, &spawnError)) {
		process_.reset();
		return false;
	}
	// Record the helper PID in the private instance directory for diagnostics
	// and process-isolation tests.
	{
		std::string pidPath = instanceDir_ + "/host.pid";
		FILE* f = std::fopen(pidPath.c_str(), "w");
		if (f) {
			std::fprintf(f, "%d\n", process_->pid);
			std::fclose(f);
		}
	}

	controlFd_ = ipc::connectUnixSocket(socketPath_, 8000);
	if (controlFd_ < 0) {
		process_->terminate(100);
		process_.reset();
		return false;
	}
	ipc::Frame hello;
	hello.type = ipc::kReqHello;
	hello.requestId = nextRequestId_++;
	if (!ipc::writeFrame(controlFd_, hello, 2000)) {
		cleanupLocked();
		return false;
	}
	ipc::Frame helloResponse;
	if (!ipc::readFrame(controlFd_, &helloResponse, 20000) || helloResponse.type != ipc::kRspOk) {
		cleanupLocked();
		return false;
	}

	ipc::PrepareRequest prep;
	prep.sampleRate = sampleRate_;
	prep.maxBlockSize = static_cast<uint32_t>(std::clamp(maxBlockSize_, 1, ipc::kMaxBlockFrames));
	if (!requestLocked(ipc::kReqPrepare, ipc::packPod(prep), nullptr, nullptr, 5000)) {
		cleanupLocked();
		return false;
	}
	requestLocked(ipc::kReqSetActive, ipc::packPod<uint32_t>(desiredActive_.load() ? 1u : 0u), nullptr, nullptr, 2000);
	requestLocked(ipc::kReqSetProcessing, ipc::packPod<uint32_t>(desiredProcessing_.load() ? 1u : 0u), nullptr, nullptr, 2000);

	std::vector<uint8_t> stateToReplay;
	bool replay = false;
	{
		std::lock_guard<std::mutex> lock(lastStateMutex_);
		if (hasLastState_ && !lastState_.empty()) {
			stateToReplay = lastState_;
			replay = true;
		}
	}
	if (replay)
		requestLocked(ipc::kReqSetState, stateToReplay, nullptr, nullptr, 20000);
	if (editorWanted_)
	{
		ipc::EditorSizeRequest size;
		size.width = static_cast<uint32_t>(editorWidth_);
		size.height = static_cast<uint32_t>(editorHeight_);
		size.contentScale = editorScale_;
		requestLocked(ipc::kReqEditorOpen, ipc::packPod(size), nullptr, nullptr, 2000);
	}

	// Fetch metadata and mirror values from the helper.
	ipc::Frame metaResponse;
	ipc::Frame metaFrame;
	metaFrame.type = ipc::kReqGetMetadata;
	metaFrame.requestId = nextRequestId_++;
	if (ipc::writeFrame(controlFd_, metaFrame, 2000) && ipc::readFrame(controlFd_, &metaResponse, 5000) &&
	    metaResponse.type == ipc::kRspData && metaResponse.payload.size() == sizeof(ipc::MetadataWire)) {
		auto wire = std::make_shared<ipc::MetadataWire>();
		std::memcpy(wire.get(), metaResponse.payload.data(), sizeof(ipc::MetadataWire));
		{
			std::unique_lock<std::shared_mutex> lock(metaMutex_);
			metadata_ = wire;
		}
		syncMirrorFromShmLocked(*wire);
	}
	lastHeartbeat_ = shm_.header()->heartbeat.load(std::memory_order_acquire);
	lastMetadataRevision_ = shm_.header()->metadataRevision.load(std::memory_order_acquire);
	lastHeartbeatChange_ = std::chrono::steady_clock::now();
	lastStableStart_ = lastHeartbeatChange_;
	alive_.store(true, std::memory_order_release);
	if (onMetadataUpdated)
		onMetadataUpdated();
	return true;
}

void ProxyHost::syncMirrorFromShmLocked(const ipc::MetadataWire& wire) {
	// Mirror values are read by the processor through readMirror(); just bump
	// the shm sequence so tests can observe the snapshot generation.
	(void) wire;
	if (shm_.valid())
		shm_.header()->paramMirrorSeq.fetch_add(1, std::memory_order_release);
}

bool ProxyHost::start() {
	hostPath_ = resolveHostExecutable();
	resourcesDir_ = resolveResourcesDir();
	instanceId_ = static_cast<int>(getpid());
	// Unique per process instance: use an atomic id shared by factory-created
	// proxy components (service behavior is identical for every instance).
	static std::atomic<int> nextInstance{1};
	int id = nextInstance.fetch_add(1, std::memory_order_relaxed);
	instanceId_ = id;
	label_ = std::to_string(currentPid()) + "-" + std::to_string(id);
	if (hostPath_.empty() || !std::filesystem::exists(hostPath_)) {
		std::fprintf(stderr, "Rack VST3 isolated: helper executable not found (%s)\n", hostPath_.c_str());
		return false;
	}

	stopping_.store(false, std::memory_order_release);
	{
		std::lock_guard<std::recursive_mutex> lock(controlMutex_);
		if (!spawnAndConnectLocked()) {
			std::fprintf(stderr, "Rack VST3 isolated: could not start rack-vst3-host\n");
			return false;
		}
	}
	started_.store(true, std::memory_order_release);
	watchdog_ = std::thread([this]() { watchdogLoop(); });
	return true;
}

void ProxyHost::stop() {
	if (stopping_.exchange(true, std::memory_order_acq_rel))
		return;
	watchdogCv_.notify_all();
	if (watchdog_.joinable())
		watchdog_.join();
	pauseAudioForRestart();
	{
		std::lock_guard<std::recursive_mutex> lock(controlMutex_);
		alive_.store(false, std::memory_order_release);
		if (controlFd_ >= 0) {
			ipc::Frame frame;
			frame.type = ipc::kReqShutdown;
			frame.requestId = nextRequestId_++;
			if (ipc::writeFrame(controlFd_, frame, 500))
				ipc::Frame response;
			// Wait briefly for the helper to exit cooperatively.
			if (process_) {
				auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
				while (process_ && process_->running() && std::chrono::steady_clock::now() < deadline)
					std::this_thread::sleep_for(std::chrono::milliseconds(5));
			}
		}
		cleanupLocked();
	}
	resumeAudioAfterRestart();
	started_.store(false, std::memory_order_release);
}

void ProxyHost::pauseAudioForRestart() {
	pauseForRestart_.store(true, std::memory_order_seq_cst);
	while (inProcess_.load(std::memory_order_seq_cst) != 0)
		std::this_thread::yield();
}

void ProxyHost::resumeAudioAfterRestart() {
	pauseForRestart_.store(false, std::memory_order_seq_cst);
}

void ProxyHost::watchdogLoop() {
	while (!stopping_.load(std::memory_order_acquire)) {
		std::unique_lock<std::mutex> lock(watchdogMutex_);
		watchdogCv_.wait_for(lock, std::chrono::milliseconds(100), [this]() {
			return stopping_.load(std::memory_order_acquire);
		});
		lock.unlock();
		if (stopping_.load(std::memory_order_acquire))
			break;

		bool dead = false;
		if (alive_.load(std::memory_order_acquire)) {
			ipc::SpawnedProcess* proc = nullptr;
			{
				std::lock_guard<std::recursive_mutex> ctrl(controlMutex_);
				proc = process_.get();
			}
			if (!proc || !proc->running()) {
				dead = true;
			}
			else if (shm_.valid()) {
				uint32_t hb = shm_.header()->heartbeat.load(std::memory_order_acquire);
				auto now = std::chrono::steady_clock::now();
				if (hb != lastHeartbeat_) {
					lastHeartbeat_ = hb;
					lastHeartbeatChange_ = now;
				}
				else if (now - lastHeartbeatChange_ > std::chrono::seconds(3)) {
					dead = true;
				}
			}
		}

		if (dead) {
			alive_.store(false, std::memory_order_release);
			restarting_.store(true, std::memory_order_release);
			restartCount_.fetch_add(1, std::memory_order_relaxed);
			if (shm_.valid())
				shm_.header()->helperRestarts.fetch_add(1, std::memory_order_relaxed);
			pauseAudioForRestart();
		}

		bool needRestart = dead || (restarting_.load(std::memory_order_acquire) && !alive_.load(std::memory_order_acquire));
		if (needRestart && !stopping_.load(std::memory_order_acquire)) {
			bool ok = false;
			{
				std::lock_guard<std::recursive_mutex> lockCtl(controlMutex_);
				if (process_) {
					if (process_->pid > 0)
						process_->terminate(50);
				}
				ok = spawnAndConnectLocked();
				if (!ok) {
					cleanupLocked();
					restartCount_.fetch_add(1, std::memory_order_relaxed);
				}
			}
			if (ok) {
				backoffIndex_.store(0, std::memory_order_release);
				restarting_.store(false, std::memory_order_release);
				alive_.store(true, std::memory_order_release);
				lastStableStart_ = std::chrono::steady_clock::now();
				resumeAudioAfterRestart();
				if (onRecovered)
					onRecovered();
			}
			else {
				if (dead)
					resumeAudioAfterRestart();
				restarting_.store(true, std::memory_order_release);
				pauseAudioForRestart();
				static const uint32_t kBackoffMs[] = {500, 1000, 2000, 5000, 10000, 20000, 40000, 60000};
				uint32_t idx = std::min<uint32_t>(backoffIndex_.fetch_add(1, std::memory_order_relaxed), 7);
				uint32_t delayMs = kBackoffMs[idx];
				std::unique_lock<std::mutex> waitLock(watchdogMutex_);
				watchdogCv_.wait_for(waitLock, std::chrono::milliseconds(delayMs), [this]() {
					return stopping_.load(std::memory_order_acquire);
				});
			}
		}
		else if (dead) {
			resumeAudioAfterRestart();
			restarting_.store(false, std::memory_order_release);
		}
		if (alive_.load(std::memory_order_acquire) && !restarting_.load(std::memory_order_acquire) && shm_.valid()) {
			uint32_t rev = shm_.header()->metadataRevision.load(std::memory_order_acquire);
			if (rev != lastMetadataRevision_) {
				lastMetadataRevision_ = rev;
				fetchMetadata(true);
			}
		}
		// Reset backoff after a stable interval.
		if (alive_.load(std::memory_order_acquire) &&
		    std::chrono::steady_clock::now() - lastStableStart_ > std::chrono::seconds(5))
			backoffIndex_.store(0, std::memory_order_release);
	}
}

bool ProxyHost::prepare(double sampleRate, int maxBlockSize) {
	sampleRate_ = sampleRate > 0.0 ? sampleRate : 44100.0;
	maxBlockSize_ = std::clamp(maxBlockSize, 1, ipc::kMaxBlockFrames);
	ipc::PrepareRequest req;
	req.sampleRate = sampleRate_;
	req.maxBlockSize = static_cast<uint32_t>(maxBlockSize_);
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (!alive_.load(std::memory_order_acquire))
		return true;
	return requestLocked(ipc::kReqPrepare, ipc::packPod(req), nullptr, nullptr, 2000);
}

bool ProxyHost::setActive(bool active) {
	desiredActive_.store(active, std::memory_order_release);
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (!alive_.load(std::memory_order_acquire))
		return true;
	return requestLocked(ipc::kReqSetActive, ipc::packPod<uint32_t>(active ? 1u : 0u), nullptr, nullptr, 2000);
}

bool ProxyHost::setProcessing(bool processing) {
	desiredProcessing_.store(processing, std::memory_order_release);
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (!alive_.load(std::memory_order_acquire))
		return true;
	return requestLocked(ipc::kReqSetProcessing, ipc::packPod<uint32_t>(processing ? 1u : 0u), nullptr, nullptr, 2000);
}

bool ProxyHost::setState(const std::vector<uint8_t>& data) {
	if (data.empty())
		return true;
	bool ok = false;
	{
		std::lock_guard<std::mutex> stateLock(lastStateMutex_);
		lastState_ = data;
		hasLastState_ = true;
	}
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (alive_.load(std::memory_order_acquire)) {
		ok = requestLocked(ipc::kReqSetState, data, nullptr, nullptr, 30000);
		if (ok) {
			ipc::Frame response;
			ipc::Frame frame;
			frame.type = ipc::kReqGetMetadata;
			frame.requestId = nextRequestId_++;
			if (ipc::writeFrame(controlFd_, frame, 2000) && ipc::readFrame(controlFd_, &response, 5000) &&
			    response.type == ipc::kRspData && response.payload.size() == sizeof(ipc::MetadataWire)) {
				auto wire = std::make_shared<ipc::MetadataWire>();
				std::memcpy(wire.get(), response.payload.data(), sizeof(ipc::MetadataWire));
				{
					std::unique_lock<std::shared_mutex> metaLock(metaMutex_);
					metadata_ = wire;
				}
				syncMirrorFromShmLocked(*wire);
			}
			if (onMetadataUpdated)
				onMetadataUpdated();
		}
	}
	else {
		ok = true;
	}
	return ok;
}

bool ProxyHost::getState(std::vector<uint8_t>* out) {
	if (!out)
		return false;
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (alive_.load(std::memory_order_acquire)) {
		if (requestLocked(ipc::kReqGetState, {}, out, nullptr, 15000)) {
			// Cache the last-known good state so a helper crash/restart can
			// replay it into the new helper process.
			if (!out->empty()) {
				std::lock_guard<std::mutex> stateLock(lastStateMutex_);
				lastState_ = *out;
				hasLastState_ = true;
			}
			return true;
		}
	}
	std::lock_guard<std::mutex> stateLock(lastStateMutex_);
	if (hasLastState_) {
		*out = lastState_;
		return true;
	}
	return false;
}

bool ProxyHost::setParam(uint32_t slot, double normalized) {
	if (slot >= ipc::kAutomationSlots)
		return false;
	ipc::SetParamRequest req;
	req.slot = slot;
	req.value = normalized;
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (!alive_.load(std::memory_order_acquire))
		return false;
	return requestLocked(ipc::kReqSetParam, ipc::packPod(req), nullptr, nullptr, 200);
}

bool ProxyHost::formatParam(uint32_t slot, double normalized, std::string* out) {
	if (!out || slot >= ipc::kAutomationSlots)
		return false;
	ipc::FormatParamRequest req;
	req.slot = slot;
	req.value = normalized;
	std::vector<uint8_t> response;
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (!alive_.load(std::memory_order_acquire))
		return false;
	if (!requestLocked(ipc::kReqFormatParam, ipc::packPod(req), &response, nullptr, 100))
		return false;
	out->assign(response.begin(), response.end());
	return true;
}

bool ProxyHost::parseParam(uint32_t slot, const std::string& text, double* normalizedOut) {
	if (!normalizedOut || slot >= ipc::kAutomationSlots)
		return false;
	ipc::ParseParamRequest req;
	req.slot = slot;
	std::strncpy(req.text, text.c_str(), sizeof(req.text) - 1);
	std::vector<uint8_t> response;
	uint16_t responseType = 0;
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (!alive_.load(std::memory_order_acquire))
		return false;
	if (!requestLocked(ipc::kReqParseParam, ipc::packPod(req), &response, &responseType, 100))
		return false;
	if (response.size() != 8)
		return false;
	std::memcpy(normalizedOut, response.data(), 8);
	return true;
}

bool ProxyHost::fetchMetadata(bool notify) {
	ipc::MetadataWire wire;
	{
		std::vector<uint8_t> response;
		std::lock_guard<std::recursive_mutex> lock(controlMutex_);
		if (!alive_.load(std::memory_order_acquire))
			return false;
		if (!requestLocked(ipc::kReqGetMetadata, {}, &response, nullptr, 2000))
			return false;
		if (response.size() != sizeof(ipc::MetadataWire))
			return false;
		std::memcpy(&wire, response.data(), sizeof(wire));
	}
	auto shared = std::make_shared<ipc::MetadataWire>(wire);
	{
		std::unique_lock<std::shared_mutex> lock(metaMutex_);
		metadata_ = shared;
	}
	syncMirrorFromShmLocked(*shared);
	if (onMetadataUpdated)
		onMetadataUpdated();
	(void) notify;
	return true;
}

std::shared_ptr<const ipc::MetadataWire> ProxyHost::metadataSnapshot() const {
	std::shared_lock<std::shared_mutex> lock(metaMutex_);
	return metadata_;
}

bool ProxyHost::readMirror(uint32_t slot, double* normalized) const {
	if (!normalized || slot >= ipc::kAutomationSlots || !shm_.valid())
		return false;
	const ipc::ShmHeader* header = shm_.header();
	*normalized = bitsToDouble(header->paramMirror[slot].load(std::memory_order_acquire));
	return true;
}

bool ProxyHost::hasLastState() const {
	std::lock_guard<std::mutex> lock(lastStateMutex_);
	return hasLastState_;
}

std::vector<uint8_t> ProxyHost::lastStateCopy() const {
	std::lock_guard<std::mutex> lock(lastStateMutex_);
	return lastState_;
}

bool ProxyHost::editorOpen(int width, int height, float contentScale) {
	editorWanted_ = true;
	editorWidth_ = std::clamp(width, 1, ipc::kEditorMaxWidth);
	editorHeight_ = std::clamp(height, 1, ipc::kEditorMaxHeight);
	editorScale_ = std::clamp(contentScale > 0.f ? contentScale : 1.f, 1.f, ipc::kEditorMaxScale);
	ipc::EditorSizeRequest req;
	req.width = static_cast<uint32_t>(editorWidth_);
	req.height = static_cast<uint32_t>(editorHeight_);
	req.contentScale = editorScale_;
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (!alive_.load(std::memory_order_acquire))
		return false;
	return requestLocked(ipc::kReqEditorOpen, ipc::packPod(req), nullptr, nullptr, 1000);
}

void ProxyHost::editorClose() {
	editorWanted_ = false;
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (alive_.load(std::memory_order_acquire) && controlFd_ >= 0)
		requestLocked(ipc::kReqEditorClose, {}, nullptr, nullptr, 500);
}

bool ProxyHost::editorResize(int width, int height, float contentScale) {
	editorWidth_ = std::clamp(width, 1, ipc::kEditorMaxWidth);
	editorHeight_ = std::clamp(height, 1, ipc::kEditorMaxHeight);
	editorScale_ = std::clamp(contentScale > 0.f ? contentScale : 1.f, 1.f, ipc::kEditorMaxScale);
	ipc::EditorSizeRequest req;
	req.width = static_cast<uint32_t>(editorWidth_);
	req.height = static_cast<uint32_t>(editorHeight_);
	req.contentScale = editorScale_;
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (!alive_.load(std::memory_order_acquire))
		return false;
	return requestLocked(ipc::kReqEditorResize, ipc::packPod(req), nullptr, nullptr, 1000);
}

bool ProxyHost::sendEditorInput(const ipc::EditorInputRequest& request) {
	std::lock_guard<std::recursive_mutex> lock(controlMutex_);
	if (!alive_.load(std::memory_order_acquire))
		return false;
	return requestLocked(ipc::kReqEditorInput, ipc::packPod(request), nullptr, nullptr, 150);
}


class ProxyProcessor : public SingleComponentEffect,
                       public IMidiMapping,
                       public ProxyEditorHost {
public:
	explicit ProxyProcessor(bool instrument) : instrument_(instrument) {}
	~ProxyProcessor() override { terminate(); }

	static FUnknown* createFx(void*) {
		return static_cast<IAudioProcessor*>(new ProxyProcessor(false));
	}

	static FUnknown* createInstrument(void*) {
		return static_cast<IAudioProcessor*>(new ProxyProcessor(true));
	}

	tresult PLUGIN_API initialize(FUnknown* context) override {
		tresult result = SingleComponentEffect::initialize(context);
		if (result != kResultOk)
			return result;

		addAudioInput(STR16("Main In"), SpeakerArr::k71Music);
		addAudioInput(STR16("Sidechain"), SpeakerArr::kStereo, kAux, 0);
		addAudioOutput(STR16("Main Out"), SpeakerArr::k71Music);
		addEventInput(STR16("MIDI In"), 16);
		addEventOutput(STR16("MIDI Out"), 16);

		mainInputChannels_ = 8;
		auxInputChannels_ = 2;
		mainOutputChannels_ = 8;

		for (int i = 0; i < kAutomationSlotCount; i++) {
			String128 title;
			std::string name = "Unused";
			StringConvert::convert(name, title);
			parameters.addParameter(title, nullptr, 0, 0.0,
			                        ParameterInfo::kIsHidden | ParameterInfo::kIsReadOnly,
			                        static_cast<ParamID>(i), kRootUnitId, title);
		}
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

		host_ = std::make_unique<ProxyHost>(this);
		host_->onMetadataUpdated = [this]() { syncParametersFromMetadata(); };
		host_->onRecovered = [this]() {
			syncParametersFromMetadata();
			notifyParameterMetadataChanged(true);
		};
		if (!host_->start()) {
			host_.reset();
			return kResultFalse;
		}
		syncParametersFromMetadata();
		stateLoaded_.store(false, std::memory_order_release);
		return kResultOk;
	}

	tresult PLUGIN_API terminate() override {
		{
			std::vector<IPlugView*> views;
			{
				std::lock_guard<std::mutex> lock(editorViewsMutex_);
				views.assign(activeEditorViews_.begin(), activeEditorViews_.end());
				for (IPlugView* view : views)
					view->addRef();
				activeEditorViews_.clear();
			}
			for (IPlugView* view : views) {
				detachProxyEditorView(view);
				view->release();
			}
		}
		if (host_) {
			host_->onMetadataUpdated = nullptr;
			host_->onRecovered = nullptr;
			host_->stop();
		}
		return SingleComponentEffect::terminate();
	}

	tresult PLUGIN_API setActive(TBool state) override {
		active_.store(state != 0, std::memory_order_release);
		if (host_)
			host_->setActive(state != 0);
		return SingleComponentEffect::setActive(state);
	}

	tresult PLUGIN_API setProcessing(TBool state) override {
		processing_.store(state != 0, std::memory_order_release);
		if (host_)
			host_->setProcessing(state != 0);
		return kResultOk;
	}

	tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
		tresult result = SingleComponentEffect::setupProcessing(setup);
		if (result != kResultOk)
			return result;
		sampleRate_ = setup.sampleRate > 0.0 ? setup.sampleRate : 44100.0;
		maxBlockSize_ = std::clamp<int>(setup.maxSamplesPerBlock, 1, ipc::kMaxBlockFrames);
		if (host_)
			host_->prepare(sampleRate_, maxBlockSize_);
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

	uint32 PLUGIN_API getLatencySamples() override { return 0; }
	uint32 PLUGIN_API getTailSamples() override { return 0; }

	tresult PLUGIN_API process(ProcessData& data) override {
		ProxyHost* host = host_.get();
		if (!host || !host->isAlive() || host->isRestarting()) {
			silenceProcessOutputs(data);
			return kResultOk;
		}
		if (!processing_.load(std::memory_order_acquire) || !active_.load(std::memory_order_acquire)) {
			silenceProcessOutputs(data);
			return kResultOk;
		}
		if (host->pauseForRestart_.load(std::memory_order_seq_cst)) {
			silenceProcessOutputs(data);
			return kResultOk;
		}
		host->inProcess_.fetch_add(1, std::memory_order_seq_cst);
		struct AudioExitGuard {
			ProxyHost* host;
			~AudioExitGuard() { host->inProcess_.fetch_sub(1, std::memory_order_seq_cst); }
		} audioExit{host};
		if (host->pauseForRestart_.load(std::memory_order_seq_cst) ||
		    !host->alive_.load(std::memory_order_acquire) ||
		    host->restarting_.load(std::memory_order_acquire) ||
		    !host->shm_.valid()) {
			silenceProcessOutputs(data);
			return kResultOk;
		}

		int hostFrames = data.numSamples;
		if (hostFrames <= 0) {
			silenceProcessOutputs(data);
			return kResultOk;
		}
		ipc::ShmHeader* header = host->shm_.header();
		int frames = std::min<int>(hostFrames, ipc::kMaxBlockFrames);
		int maxOffset = std::max(0, frames - 1);

		uint32_t seq = header->requestSeq.load(std::memory_order_relaxed) + 1u;
		ipc::ShmBlock* block = host->shm_.block(seq & 1u);
		uint32_t expectedOwner = 0;
		if (!block || !block->owner.compare_exchange_strong(expectedOwner, 1u, std::memory_order_acq_rel)) {
			header->xrunCount.fetch_add(1, std::memory_order_relaxed);
			silenceProcessOutputs(data);
			return kResultOk;
		}

		block->frames = static_cast<uint32_t>(frames);
		block->mainInputs = static_cast<uint32_t>(std::min(mainInputChannels_, ipc::kMaxInChannels));
		block->auxInputs = static_cast<uint32_t>(std::min(auxInputChannels_, kSidechainMaxChannels));
		block->outputs = static_cast<uint32_t>(std::min(mainOutputChannels_, ipc::kMaxOutChannels));
		block->automationCount = 0;
		block->midiInCount = 0;
		block->midiOutCount = 0;
		block->changedParamCount = 0;
		block->resultStatus = 0;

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
						double clamped = clampNormalized(value);
						slotNormalized_[tag].store(clamped, std::memory_order_release);
						if (block->automationCount < ipc::kMaxAutomationEvents) {
							ipc::ShmAutomationEvent& e = block->automation[block->automationCount++];
							e.sampleOffset = std::clamp(offset, 0, maxOffset);
							e.tag = static_cast<uint32_t>(tag);
							e.value = clamped;
						}
						else {
							header->droppedAutomationCount.fetch_add(1, std::memory_order_relaxed);
						}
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
						if (size > 0 && block->midiInCount < ipc::kMaxMidiInEvents) {
							ipc::ShmMidiEvent& e = block->midiIn[block->midiInCount++];
							e.sampleOffset = std::clamp(offset, 0, maxOffset);
							e.size = static_cast<uint16_t>(size);
							std::memcpy(e.bytes, bytes, size);
						}
					}
				}
			}
		}
		if (IEventList* eventsList = data.inputEvents) {
			int32 count = eventsList->getEventCount();
			for (int32 i = 0; i < count; i++) {
				Event event{};
				if (eventsList->getEvent(i, event) != kResultOk || event.busIndex != 0)
					continue;
				uint8_t bytes[ipc::kMaxMidiBytes];
				size_t size = eventToMidiBytes(event, bytes, sizeof(bytes));
				if (size > 0 && block->midiInCount < ipc::kMaxMidiInEvents) {
					ipc::ShmMidiEvent& e = block->midiIn[block->midiInCount++];
					e.sampleOffset = std::clamp(static_cast<int>(event.sampleOffset), 0, maxOffset);
					e.size = static_cast<uint16_t>(std::min<size_t>(size, ipc::kMaxMidiBytes));
					std::memcpy(e.bytes, bytes, e.size);
				}
			}
		}

		if (data.numInputs > 0 && data.inputs) {
			AudioBusBuffers& bus = data.inputs[0];
			int channels = std::clamp(std::min(static_cast<int>(bus.numChannels), mainInputChannels_),
			                          0, std::min(ipc::kMaxInChannels, kRackMaxChannels));
			if (bus.channelBuffers32) {
				for (int c = 0; c < channels; c++) {
					if (bus.channelBuffers32[c])
						std::memcpy(block->input[c], bus.channelBuffers32[c], sizeof(float) * static_cast<size_t>(frames));
					else
						std::memset(block->input[c], 0, sizeof(float) * static_cast<size_t>(frames));
				}
			}
		}
		if (data.numInputs > 1 && data.inputs) {
			AudioBusBuffers& bus = data.inputs[1];
			int channels = std::clamp(std::min(static_cast<int>(bus.numChannels), auxInputChannels_),
			                          0, kSidechainMaxChannels);
			if (bus.channelBuffers32) {
				for (int c = 0; c < channels; c++) {
					int dst = kSidechainChannelOffset + c;
					if (dst < ipc::kMaxInChannels) {
						if (bus.channelBuffers32[c])
							std::memcpy(block->input[dst], bus.channelBuffers32[c], sizeof(float) * static_cast<size_t>(frames));
						else
							std::memset(block->input[dst], 0, sizeof(float) * static_cast<size_t>(frames));
					}
				}
			}
		}

		header->requestSeq.store(seq, std::memory_order_release);
		double sampleRate = sampleRate_ > 0.0 ? sampleRate_ : 44100.0;
		double blockUs = (static_cast<double>(frames) / sampleRate) * 1e6;
		double deadlineUs = std::clamp(blockUs * 0.75, 500.0, 50000.0);
		auto start = std::chrono::steady_clock::now();
		bool completed = false;
		while (true) {
			if (header->doneSeq.load(std::memory_order_acquire) >= seq) {
				completed = true;
				break;
			}
			if (!host->alive_.load(std::memory_order_acquire) || host->restarting_.load(std::memory_order_acquire) ||
			    host->pauseForRestart_.load(std::memory_order_acquire))
				break;
			double elapsed = std::chrono::duration<double, std::micro>(
			    std::chrono::steady_clock::now() - start).count();
			if (elapsed >= deadlineUs)
				break;
			std::this_thread::yield();
		}
		if (!completed) {
			header->xrunCount.fetch_add(1, std::memory_order_relaxed);
			silenceProcessOutputs(data);
			return kResultOk;
		}

		if (data.numOutputs > 0 && data.outputs) {
			AudioBusBuffers& bus = data.outputs[0];
			int busChannels = std::max(0, static_cast<int>(bus.numChannels));
			int channels = std::clamp(std::min(busChannels, mainOutputChannels_),
			                          0, std::min(ipc::kMaxOutChannels, kRackMaxChannels));
			if (bus.channelBuffers32) {
				for (int c = 0; c < channels; c++) {
					if (!bus.channelBuffers32[c])
						continue;
					std::memcpy(bus.channelBuffers32[c], block->output[c], sizeof(float) * static_cast<size_t>(frames));
					if (frames < hostFrames)
						std::memset(bus.channelBuffers32[c] + frames, 0,
						            sizeof(float) * static_cast<size_t>(hostFrames - frames));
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

		if (data.outputEvents) {
			uint32_t midiCount = std::min<uint32_t>(block->midiOutCount, ipc::kMaxMidiOutEvents);
			for (uint32_t i = 0; i < midiCount; i++) {
				MidiOutputEvent source;
				const ipc::ShmMidiEvent& src = block->midiOut[i];
				source.size = src.size;
				source.sampleOffset = src.sampleOffset;
				if (src.size > 0)
					std::memcpy(source.bytes, src.bytes, std::min<size_t>(src.size, MidiOutputEvent::kMaxBytes));
				Event event{};
				if (!midiToEvent(source, &event))
					continue;
				event.busIndex = 0;
				event.sampleOffset = source.sampleOffset;
				data.outputEvents->addEvent(event);
			}
		}

		uint32_t changedCount = std::min<uint32_t>(block->changedParamCount, ipc::kAutomationSlots);
		for (uint32_t i = 0; i < changedCount; i++) {
			const ipc::ShmChangedParam& changed = block->changedParams[i];
			if (changed.slot < ipc::kAutomationSlots)
				slotNormalized_[changed.slot].store(clampNormalized(changed.value), std::memory_order_release);
		}
		return kResultOk;
	}

	tresult PLUGIN_API setState(IBStream* state) override {
		if (!state)
			return kResultFalse;
		std::vector<uint8_t> data = readStream(state);
		if (data.empty())
			return kResultOk;
		std::lock_guard<std::mutex> stateLock(stateMutex_);
		if (!host_)
			return kResultFalse;
		bool ok = host_->setState(data);
		if (!ok)
			return kResultFalse;
		stateLoaded_.store(true, std::memory_order_release);
		syncParametersFromMetadata();
		int width = 0, height = 0;
		if (parseStateEditorSize(data, &width, &height)) {
			storedEditorWidth_ = width;
			storedEditorHeight_ = height;
			hasStoredEditorSize_ = true;
			std::vector<IPlugView*> views;
			{
				std::lock_guard<std::mutex> lock(editorViewsMutex_);
				views.assign(activeEditorViews_.begin(), activeEditorViews_.end());
				for (IPlugView* view : views)
					view->addRef();
			}
			for (IPlugView* view : views) {
				requestProxyEditorViewSize(view, width, height);
				view->release();
			}
		}
		notifyParameterMetadataChanged(true);
		return kResultOk;
	}

	tresult PLUGIN_API getState(IBStream* state) override {
		if (!state)
			return kResultFalse;
		std::lock_guard<std::mutex> stateLock(stateMutex_);
		std::vector<uint8_t> data;
		if (!host_)
			return kResultFalse;
		if (!host_->getState(&data) || data.empty()) {
			std::vector<uint8_t> cached = host_->lastStateCopy();
			if (cached.empty())
				return kResultFalse;
			data = std::move(cached);
		}
		return writeStream(state, data) ? kResultOk : kResultFalse;
	}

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

	tresult PLUGIN_API getParameterInfo(int32 paramIndex, ParameterInfo& info) override {
		tresult result;
		{
			std::lock_guard<std::mutex> paramLock(parameterMutex_);
			result = SingleComponentEffect::getParameterInfo(paramIndex, info);
		}
		if (result != kResultTrue)
			return result;
		if (info.id >= static_cast<ParamID>(kAutomationSlotCount))
			return result;
		auto meta = host_ ? host_->metadataSnapshot() : nullptr;
		const ipc::ParamSlotWire* slot =
		    (meta && info.id < static_cast<ParamID>(ipc::kAutomationSlots)) ? &meta->slots[info.id] : nullptr;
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
		StringConvert::convert(std::string(slot->title), info.title);
		StringConvert::convert(std::string(slot->title), info.shortTitle);
		StringConvert::convert(std::string(slot->unit), info.units);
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
			auto meta = host_ ? host_->metadataSnapshot() : nullptr;
			const ipc::ParamSlotWire* slot =
			    (meta && tag < static_cast<ParamID>(ipc::kAutomationSlots)) ? &meta->slots[tag] : nullptr;
			if (!slot || !slot->active) {
				StringConvert::convert("Unused", string);
				return kResultOk;
			}
			std::string text;
			double clamped = clampNormalized(valueNormalized);
			if (host_ && host_->formatParam(tag, clamped, &text)) {
				StringConvert::convert(text, string);
				return kResultOk;
			}
			// Numeric fallback with the mirrored metadata when the helper is busy/restarting.
			float plain = slot->minValue + static_cast<float>(clamped) * (slot->maxValue - slot->minValue);
			if (slot->snap)
				plain = std::round(plain);
			char buf[64];
			if (std::fabs(plain - std::round(plain)) < 1e-6f)
				std::snprintf(buf, sizeof(buf), "%.0f%s", static_cast<double>(plain), slot->unit);
			else
				std::snprintf(buf, sizeof(buf), "%.6g%s", static_cast<double>(plain), slot->unit);
			StringConvert::convert(buf, string);
			return kResultOk;
		}
		std::lock_guard<std::mutex> paramLock(parameterMutex_);
		return SingleComponentEffect::getParamStringByValue(tag, valueNormalized, string);
	}

	tresult PLUGIN_API getParamValueByString(ParamID tag, TChar* string, ParamValue& valueNormalized) override {
		if (tag < static_cast<ParamID>(kAutomationSlotCount)) {
			auto meta = host_ ? host_->metadataSnapshot() : nullptr;
			const ipc::ParamSlotWire* slot =
			    (meta && tag < static_cast<ParamID>(ipc::kAutomationSlots)) ? &meta->slots[tag] : nullptr;
			if (!slot || !slot->active)
				return kResultFalse;
			std::string text = StringConvert::convert(string);
			double normalized = 0.0;
			if (host_ && host_->parseParam(tag, text, &normalized)) {
				valueNormalized = clampNormalized(normalized);
				return kResultOk;
			}
			char* end = nullptr;
			double numeric = std::strtod(text.c_str(), &end);
			if (end == text.c_str())
				return kResultFalse;
			double range = static_cast<double>(slot->maxValue) - slot->minValue;
			valueNormalized = range > 0.0
			                      ? std::clamp((numeric - slot->minValue) / range, 0.0, 1.0)
			                      : 0.0;
			return kResultOk;
		}
		std::lock_guard<std::mutex> paramLock(parameterMutex_);
		return SingleComponentEffect::getParamValueByString(tag, string, valueNormalized);
	}

	ParamValue PLUGIN_API normalizedParamToPlain(ParamID tag, ParamValue valueNormalized) override {
		if (tag < static_cast<ParamID>(kAutomationSlotCount)) {
			auto meta = host_ ? host_->metadataSnapshot() : nullptr;
			const ipc::ParamSlotWire* slot =
			    (meta && tag < static_cast<ParamID>(ipc::kAutomationSlots)) ? &meta->slots[tag] : nullptr;
			if (slot && slot->active)
				return slot->minValue + valueNormalized * (slot->maxValue - slot->minValue);
		}
		std::lock_guard<std::mutex> paramLock(parameterMutex_);
		return SingleComponentEffect::normalizedParamToPlain(tag, valueNormalized);
	}

	ParamValue PLUGIN_API plainParamToNormalized(ParamID tag, ParamValue plainValue) override {
		if (tag < static_cast<ParamID>(kAutomationSlotCount)) {
			auto meta = host_ ? host_->metadataSnapshot() : nullptr;
			const ipc::ParamSlotWire* slot =
			    (meta && tag < static_cast<ParamID>(ipc::kAutomationSlots)) ? &meta->slots[tag] : nullptr;
			if (slot && slot->active) {
				double range = static_cast<double>(slot->maxValue) - slot->minValue;
				return range > 0.0 ? std::clamp((plainValue - slot->minValue) / range, 0.0, 1.0) : 0.0;
			}
		}
		std::lock_guard<std::mutex> paramLock(parameterMutex_);
		return SingleComponentEffect::plainParamToNormalized(tag, plainValue);
	}

	tresult PLUGIN_API setParamNormalized(ParamID tag, ParamValue value) override {
		if (isMidiParam(tag)) {
			int index = static_cast<int>(tag - makeMidiParam(0, 0));
			if (index >= 0 && index < kMidiParamCount)
				midiParamValues_[index].store(value, std::memory_order_release);
			return kResultOk;
		}
		double clamped = clampNormalized(value);
		tresult result = kResultFalse;
		{
			std::lock_guard<std::mutex> paramLock(parameterMutex_);
			result = SingleComponentEffect::setParamNormalized(tag, clamped);
		}
		if (result == kResultOk && tag < static_cast<ParamID>(kAutomationSlotCount)) {
			slotNormalized_[tag].store(clamped, std::memory_order_release);
			auto meta = host_ ? host_->metadataSnapshot() : nullptr;
			if (host_ && meta && tag < static_cast<ParamID>(ipc::kAutomationSlots) && meta->slots[tag].active)
				host_->setParam(tag, clamped);
		}
		return result;
	}

	ParamValue PLUGIN_API getParamNormalized(ParamID tag) override {
		if (isMidiParam(tag)) {
			int index = static_cast<int>(tag - makeMidiParam(0, 0));
			if (index >= 0 && index < kMidiParamCount)
				return midiParamValues_[index].load(std::memory_order_acquire);
			return 0.0;
		}
		if (tag < static_cast<ParamID>(kAutomationSlotCount))
			return slotNormalized_[tag].load(std::memory_order_acquire);
		std::lock_guard<std::mutex> paramLock(parameterMutex_);
		return SingleComponentEffect::getParamNormalized(tag);
	}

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

	IPlugView* PLUGIN_API createView(FIDString name) override {
		if (!name || std::strcmp(name, ViewType::kEditor) != 0)
			return nullptr;
		if (!host_)
			return nullptr;
		int width = hasStoredEditorSize_ ? storedEditorWidth_ : 1024;
		int height = hasStoredEditorSize_ ? storedEditorHeight_ : 720;
		return createProxyEditorView(this, width, height);
	}

	//--- ProxyEditorHost
	bool proxyAlive() const override { return host_ && host_->isAlive(); }
	ipc::SharedMapping* proxyShm() override { return host_ ? host_->mapping() : nullptr; }
	bool proxyIsRestarting() const override { return host_ && host_->isRestarting(); }

	bool proxySendEditorInput(const ipc::EditorInputRequest& request) override {
		return host_ && host_->sendEditorInput(request);
	}

	bool proxyEditorOpened(int width, int height, float contentScale) override {
		std::lock_guard<std::mutex> lock(editorViewsMutex_);
		editorAttachedCount_++;
		editorWidth_ = width;
		editorHeight_ = height;
		return host_ && host_->editorOpen(width, height, contentScale);
	}

	void proxyEditorClosed() override {
		bool closeHost = false;
		{
			std::lock_guard<std::mutex> lock(editorViewsMutex_);
			if (editorAttachedCount_ > 0)
				editorAttachedCount_--;
			closeHost = editorAttachedCount_ == 0;
		}
		if (closeHost && host_)
			host_->editorClose();
	}

	bool proxyEditorResized(int width, int height, float contentScale) override {
		{
			std::lock_guard<std::mutex> lock(editorViewsMutex_);
			editorWidth_ = width;
			editorHeight_ = height;
		}
		return host_ && host_->editorResize(width, height, contentScale);
	}

	void proxyEditorAddRef() override { addRef(); }
	void proxyEditorRelease() override { release(); }

	void proxyEditorViewOpened(IPlugView* view) override {
		std::lock_guard<std::mutex> lock(editorViewsMutex_);
		activeEditorViews_.insert(view);
	}

	void proxyEditorViewClosed(IPlugView* view) override {
		std::lock_guard<std::mutex> lock(editorViewsMutex_);
		activeEditorViews_.erase(view);
	}

	OBJ_METHODS(ProxyProcessor, SingleComponentEffect)
	tresult PLUGIN_API queryInterface(const TUID _iid, void** obj) override {
		DEF_INTERFACE(IMidiMapping)
		return SingleComponentEffect::queryInterface(_iid, obj);
	}
	REFCOUNT_METHODS(SingleComponentEffect)

private:
	void syncParametersFromMetadata() {
		auto meta = host_ ? host_->metadataSnapshot() : nullptr;
		if (!meta)
			return;
		for (int i = 0; i < ipc::kAutomationSlots; i++) {
			if (meta->slots[i].active) {
				double value = 0.0;
				if (host_ && host_->readMirror(i, &value))
					slotNormalized_[i].store(clampNormalized(value), std::memory_order_release);
			}
			else {
				slotNormalized_[i].store(0.0, std::memory_order_release);
			}
		}
	}

	void notifyParameterMetadataChanged(bool force) {
		IComponentHandler* handler = nullptr;
		{
			std::lock_guard<std::mutex> lock(notifyMutex_);
			if (!force && !metadataNotifyPending_.load(std::memory_order_acquire))
				return;
			double now = static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
			    std::chrono::steady_clock::now().time_since_epoch()).count()) / 1000.0;
			if (!force && now - lastNotifyTime_ < 0.1)
				return;
			metadataNotifyPending_.store(false, std::memory_order_release);
			lastNotifyTime_ = now;
			handler = getComponentHandler();
		}
		if (handler)
			handler->restartComponent(kParamValuesChanged | kParamTitlesChanged);
	}

	bool instrument_ = false;
	std::unique_ptr<ProxyHost> host_;
	std::atomic<bool> active_{false};
	std::atomic<bool> processing_{false};
	double sampleRate_ = 44100.0;
	int maxBlockSize_ = 256;
	int mainInputChannels_ = 8;
	int auxInputChannels_ = 2;
	int mainOutputChannels_ = 8;

	std::mutex stateMutex_;
	std::atomic<bool> stateLoaded_{false};
	std::mutex parameterMutex_;
	std::mutex notifyMutex_;
	double lastNotifyTime_ = 0.0;
	std::atomic<bool> metadataNotifyPending_{false};
	std::mutex editorViewsMutex_;
	std::set<IPlugView*> activeEditorViews_;
	int editorAttachedCount_ = 0;
	int editorWidth_ = 1024;
	int editorHeight_ = 720;
	int storedEditorWidth_ = 1024;
	int storedEditorHeight_ = 720;
	bool hasStoredEditorSize_ = false;

	std::atomic<double> slotNormalized_[kAutomationSlotCount] = {};
	std::atomic<double> midiParamValues_[kMidiParamCount] = {};
};

FUnknown* createFxInstance(void* context) {
	return ProxyProcessor::createFx(context);
}

FUnknown* createInstrumentInstance(void* context) {
	return ProxyProcessor::createInstrument(context);
}

} // namespace rackvst3
