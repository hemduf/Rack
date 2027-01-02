#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <sys/types.h>

namespace rackvst3 {
namespace ipc {

// Versioned IPC used between the VST3 proxy in the DAW process and one
// rack-vst3-host helper process per component instance (MI-14).
constexpr uint32_t kShmMagic = 0x52564950; // "RVIP"
constexpr uint32_t kShmVersion = 3;
constexpr uint32_t kFrameMagic = 0x52435633; // "RCV3"
constexpr uint16_t kProtocolVersion = 2;

constexpr int kAutomationSlots = 1024;
constexpr int kMidiParamControllers = 130;
constexpr int kMidiParamChannels = 16;
constexpr int kMidiParamCount = kMidiParamChannels * kMidiParamControllers;
constexpr int kMidiParamBase = 0x10000;
constexpr int kMaxMidiBytes = 256;
constexpr int kMaxInChannels = 22; // 16 Rack + sidechain (matches adapter device)
constexpr int kMaxOutChannels = 16;
constexpr int kMaxBlockFrames = 4096;
constexpr int kMaxAutomationEvents = 2048;
constexpr int kMaxMidiInEvents = 512;
constexpr int kMaxMidiOutEvents = 1024;
constexpr int kEditorMaxWidth = 2048;       // logical editor surface max
constexpr int kEditorMaxHeight = 1536;
constexpr int kEditorMaxPixelWidth = 4096;  // max rendered pixel surface (2x content scale)
constexpr int kEditorMaxPixelHeight = 3072;
constexpr float kEditorMaxScale = 2.0f;

struct ShmAutomationEvent {
	int32_t sampleOffset = 0;
	uint32_t tag = 0;
	double value = 0.0;
};

struct ShmMidiEvent {
	int32_t sampleOffset = 0;
	uint16_t size = 0;
	uint8_t reserved[2] = {};
	uint8_t bytes[kMaxMidiBytes] = {};
};

struct ShmChangedParam {
	uint32_t slot = 0;
	uint32_t reserved = 0;
	double value = 0.0;
};

/** One double-buffered audio/MIDI/automation block in shared memory. */
struct ShmBlock {
	// 0 = free, 1 = claimed by proxy (being written/processed), released by
	// host after doneSeq publication. Never spins in the audio path.
	std::atomic<uint32_t> owner{0};
	uint32_t frames = 0;
	uint32_t mainInputs = 0;
	uint32_t auxInputs = 0;
	uint32_t outputs = 0;
	uint32_t automationCount = 0;
	uint32_t midiInCount = 0;
	uint32_t midiOutCount = 0;
	uint32_t changedParamCount = 0;
	uint32_t resultStatus = 0;
	uint32_t reserved = 0;

	float input[kMaxInChannels][kMaxBlockFrames];
	float output[kMaxOutChannels][kMaxBlockFrames];

	ShmAutomationEvent automation[kMaxAutomationEvents];
	ShmMidiEvent midiIn[kMaxMidiInEvents];
	ShmMidiEvent midiOut[kMaxMidiOutEvents];
	ShmChangedParam changedParams[kAutomationSlots];
};

struct ShmHeader {
	uint32_t magic = 0;
	uint32_t version = 0;
	uint64_t totalSize = 0;

	// Audio block handshake: proxy publishes requestSeq (release) after filling
	// the selected ShmBlock, host processes and publishes doneSeq (release).
	std::atomic<uint32_t> requestSeq{0};
	std::atomic<uint32_t> doneSeq{0};
	std::atomic<uint32_t> xrunCount{0};
	std::atomic<uint32_t> droppedMidiCount{0};
	std::atomic<uint32_t> droppedAutomationCount{0};

	// Host liveness / diagnostics.
	std::atomic<uint32_t> hostPid{0};
	std::atomic<uint32_t> hostState{0}; // 0 starting, 1 ready, 2 shutting down, 3 crashed
	std::atomic<uint32_t> heartbeat{0};
	std::atomic<uint32_t> active{0};
	std::atomic<uint32_t> processing{0};
	std::atomic<uint32_t> sampleRateBits{0};
	std::atomic<uint32_t> maxBlockSize{0};
	std::atomic<uint32_t> restartCount{0};
	std::atomic<uint32_t> protocolError{0};
	std::atomic<uint32_t> sandboxed{0};

	// Host -> proxy normalized automation value mirror. Proxy also updates its
	// own mirror optimistically for getParamNormalized().
	std::atomic<uint64_t> paramMirror[kAutomationSlots];
	std::atomic<uint32_t> paramMirrorSeq{0};
	std::atomic<uint32_t> metadataRevision{0};

	// Remote editor framebuffer (RGBA8888 top-down). Host increments editorSeq
	// twice around each frame (odd while writing, even when complete).
	std::atomic<uint32_t> editorSeq{0};
	std::atomic<uint32_t> editorWidth{0};
	std::atomic<uint32_t> editorHeight{0};
	std::atomic<uint32_t> editorFormat{0}; // 0 none, 1 RGBA8888 top-down
	std::atomic<uint32_t> editorFrameCount{0};

	// Counters/status from host diagnostics.
	std::atomic<uint32_t> droppedParamChanges{0};
	std::atomic<uint32_t> helperRestarts{0};
	std::atomic<uint32_t> paramChangeCount{0};
};

inline size_t alignUp(size_t value, size_t alignment = 64) {
	return (value + alignment - 1) & ~(alignment - 1);
}

constexpr size_t kShmBlocksOffset = 16384;
constexpr size_t kShmBlockStride = 2u * 1024u * 1024u; // 2 MiB per block (>= sizeof(ShmBlock))
constexpr size_t kShmEditorOffset = kShmBlocksOffset + 2 * kShmBlockStride;
constexpr size_t kShmEditorBytes = static_cast<size_t>(kEditorMaxPixelWidth) * kEditorMaxPixelHeight * 4u;
constexpr size_t kShmTotalSize = kShmEditorOffset + kShmEditorBytes;

static_assert(sizeof(ShmBlock) <= kShmBlockStride, "ShmBlock exceeds reserved shared-memory slot");
static_assert(sizeof(ShmHeader) <= kShmBlocksOffset, "ShmHeader exceeds shared-memory header slot");
static_assert(std::atomic<uint64_t>::is_always_lock_free, "IPC shared-memory atomics must be lock-free");

struct SharedMapping {
	void* base = nullptr;
	size_t size = 0;
	std::string path;

	SharedMapping() = default;
	~SharedMapping();
	SharedMapping(const SharedMapping&) = delete;
	SharedMapping& operator=(const SharedMapping&) = delete;

	bool create(const std::string& path, std::string* error = nullptr);
	bool open(const std::string& path, std::string* error = nullptr);
	void close();
	bool valid() const { return base != nullptr; }

	ShmHeader* header() const { return static_cast<ShmHeader*>(base); }
	ShmBlock* block(int index) const {
		return reinterpret_cast<ShmBlock*>(static_cast<uint8_t*>(base) + kShmBlocksOffset + static_cast<size_t>(index) * kShmBlockStride);
	}
	uint32_t* editorPixels() const {
		return reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(base) + kShmEditorOffset);
	}
};

/** Length-prefixed control frame over a local stream socket. */
struct Frame {
	uint16_t type = 0;
	uint32_t requestId = 0;
	std::vector<uint8_t> payload;
};

enum ControlType : uint16_t {
	kReqHello = 1,
	kReqPing = 2,
	kReqShutdown = 3,
	kReqGetState = 4,
	kReqSetState = 5,
	kReqPrepare = 6,
	kReqSetActive = 7,
	kReqSetProcessing = 8,
	kReqGetMetadata = 9,
	kReqSetParam = 10,
	kReqFormatParam = 11,
	kReqParseParam = 12,
	kReqEditorOpen = 13,
	kReqEditorClose = 14,
	kReqEditorResize = 15,
	kReqEditorInput = 16,
	kReqEditorRefreshMeta = 17,
	kReqGetDiagnostics = 18,
	kRspOk = 100,
	kRspError = 101,
	kRspData = 102,
	kRspPong = 103,
};

struct PrepareRequest {
	double sampleRate = 44100.0;
	uint32_t maxBlockSize = 256;
};

struct SetParamRequest {
	uint32_t slot = 0;
	double value = 0.0;
};

struct FormatParamRequest {
	uint32_t slot = 0;
	double value = 0.0;
};

struct ParseParamRequest {
	uint32_t slot = 0;
	char text[256] = {};
};

struct EditorSizeRequest {
	uint32_t width = 0;
	uint32_t height = 0;
	float contentScale = 1.0f;
	uint32_t reserved = 0;
};

enum EditorInputType : uint32_t {
	kEditorInputMouseMove = 1,
	kEditorInputMouseButton = 2,
	kEditorInputScroll = 3,
	kEditorInputKeyDown = 4,
	kEditorInputKeyUp = 5,
	kEditorInputChar = 6,
	kEditorInputLeave = 7,
	kEditorInputFocus = 8,
};

struct EditorInputRequest {
	uint32_t type = 0;
	float x = 0.f;
	float y = 0.f;
	float dx = 0.f;
	float dy = 0.f;
	int32_t mods = 0;
	int32_t button = 0;
	int32_t action = 0;
	uint32_t keyCode = 0;
	uint32_t codepoint = 0;
	uint32_t focus = 0;
	char text[64] = {};
};

struct DiagnosticsWire {
	uint32_t hostPid = 0;
	uint32_t heartbeat = 0;
	uint32_t requestSeq = 0;
	uint32_t doneSeq = 0;
	uint32_t xrunCount = 0;
	uint32_t droppedMidiCount = 0;
	uint32_t droppedAutomationCount = 0;
	uint32_t droppedParamChanges = 0;
	uint32_t helperRestarts = 0;
	uint32_t active = 0;
	uint32_t processing = 0;
	uint32_t protocolError = 0;
	uint32_t editorFrameCount = 0;
	uint32_t paramChangeCount = 0;
	uint32_t sandboxed = 0;
};

constexpr int kMaxTitleLength = 160;
constexpr int kMaxUnitLength = 32;

struct ParamSlotWire {
	uint32_t active = 0;
	uint32_t snap = 0;
	int64_t moduleId = -1;
	int32_t paramId = 0;
	float minValue = 0.f;
	float maxValue = 1.f;
	float defaultValue = 0.f;
	char title[kMaxTitleLength] = {};
	char unit[kMaxUnitLength] = {};
};

struct MetadataWire {
	uint32_t revision = 0;
	uint32_t activeCount = 0;
	ParamSlotWire slots[kAutomationSlots];
};

// Framing/control helpers.
bool writeFrame(int fd, const Frame& frame, int timeoutMs = 2000);
bool readFrame(int fd, Frame* frame, int timeoutMs = 2000);
int connectUnixSocket(const std::string& path, int timeoutMs = 3000);
int listenUnixSocket(const std::string& path, mode_t mode = 0600);
int acceptUnixSocket(int listenFd, int timeoutMs = 3000);

// Shared memory helpers.
bool createInstanceDir(std::string* dirOut, std::string* error = nullptr);
void removeInstanceDir(const std::string& dir);

// Helper process management.
struct SpawnedProcess {
	int pid = -1;
	int stdoutFd = -1;
	std::string executable;
	std::string error;

	bool spawn(const std::vector<std::string>& args, const std::vector<std::string>& env = {}, std::string* error = nullptr);
	bool running();
	int waitExit(bool block = false);
	void terminate(int graceMs = 200);
	bool kill(int signal = 9);
};

// Utility serialization for simple POD messages.
template <typename T>
std::vector<uint8_t> packPod(const T& value) {
	std::vector<uint8_t> out(sizeof(T));
	std::memcpy(out.data(), &value, sizeof(T));
	return out;
}

template <typename T>
bool unpackPod(const std::vector<uint8_t>& data, T* value) {
	if (!value || data.size() != sizeof(T))
		return false;
	std::memcpy(value, data.data(), sizeof(T));
	return true;
}

} // namespace ipc
} // namespace rackvst3
