// rack-vst3-host: one headless Rack + libRack helper process per VST3 instance.
//
// The VST3 proxy in the DAW communicates over a local socket (control/state/
// parameters/editor RPC) and shared memory (audio/MIDI/automation blocks,
// parameter mirror and remote editor framebuffer). No Rack/libRack code is
// loaded in the DAW process in isolated mode.

#include "instance.h"
#include "ipc.h"
#include "parameter_surface.h"
#include "runtime.h"
#include "vst3_ids.h"

#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <engine/ParamQuantity.hpp>
#include <math.hpp>
#include <string.hpp>
#include <system.hpp>

#if defined(__APPLE__)
// Window.hpp pulls GLEW/GLFW first; keep it before system OpenGL/CGL headers.
#include <window/Window.hpp>
#include <widget/event.hpp>
#include <OpenGL/OpenGL.h>
#include <OpenGL/gl3.h>
#include <sandbox.h>
#include <Accelerate/Accelerate.h>
#else
#include <window/Window.hpp>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(__APPLE__)
	#include <crt_externs.h>
#endif

#if !defined(_WIN32)
	#include <unistd.h>
	#include <poll.h>
	#include <sys/socket.h>
#endif

namespace rackvst3 {
namespace {

uint32_t currentPid32() {
#if defined(_WIN32)
	return static_cast<uint32_t>(GetCurrentProcessId());
#else
	return static_cast<uint32_t>(getpid());
#endif
}

uint64_t doubleBits(double value) {
	uint64_t bits = 0;
	std::memcpy(&bits, &value, sizeof(bits));
	return bits;
}

double bitsDouble(uint64_t bits) {
	double value = 0.0;
	std::memcpy(&value, &bits, sizeof(value));
	return value;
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
			if (sq->labels[i] == text) {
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

struct HostContext {
	ipc::SharedMapping shm;
	std::string shmPath;
	std::string socketPath;
	std::string instanceDir;
	int instanceId = 0;

	std::unique_ptr<RackInstance> instance;
	// Serializes all Rack UI/scene/surface/state/editor operations across the
	// control and render threads. Audio uses RackInstance directly and is
	// paused around state mutations via pauseRequested_/inProcess_.
	std::recursive_mutex uiMutex;

	std::atomic<bool> running{true};
	std::atomic<bool> pauseRequested{false};
	std::atomic<int> inProcess{0};
	std::atomic<bool> metadataDirty{false};
	std::atomic<bool> shutdownRequested{false};

	// Editor state.
	std::mutex editorMutex;
	std::atomic<bool> editorOpen{false};
	std::atomic<bool> editorVisible{true};
	std::atomic<uint32_t> editorWidth{1024};
	std::atomic<uint32_t> editorHeight{720};
	std::atomic<float> editorScale{1.0f};
	std::atomic<uint32_t> editorRequests{0};
	std::atomic<bool> editorCloseRequested{false};
	std::mutex editorInputMutex;
	std::vector<ipc::EditorInputRequest> editorInputQueue;

	// Scratch buffer for audio channel copies (audio thread only).
	float scratch[ipc::kMaxBlockFrames];

	// Render thread state (owned by renderThread).
	std::thread audioThread;
	std::thread controlThread;
	std::thread renderThread;
	std::thread mainRenderThread; // alias for render thread
};

static HostContext* gHost = nullptr;

void updateHeartbeat(HostContext& host) {
	if (host.shm.valid()) {
		uint32_t tick = host.shm.header()->heartbeat.load(std::memory_order_relaxed) + 1;
		host.shm.header()->heartbeat.store(tick, std::memory_order_release);
	}
}

void pauseAudio(HostContext& host) {
	host.pauseRequested.store(true, std::memory_order_seq_cst);
	while (host.inProcess.load(std::memory_order_seq_cst) != 0)
		std::this_thread::yield();
}

void resumeAudio(HostContext& host) {
	host.pauseRequested.store(false, std::memory_order_seq_cst);
}

void waitAudioPausedOrContinue(HostContext& host) {
	while (host.running.load(std::memory_order_acquire) && host.pauseRequested.load(std::memory_order_seq_cst))
		std::this_thread::yield();
}

void refreshSurfaceAndMirror(HostContext& host, bool forceMetadataRevision) {
	if (!host.instance || !host.instance->context() || !host.instance->engine() || !host.shm.valid())
		return;
	ContextGuard guard(host.instance->context());
	bool changed = host.instance->surface().refresh(host.instance->engine());
	if (changed || forceMetadataRevision) {
		host.shm.header()->metadataRevision.fetch_add(1, std::memory_order_release);
		host.metadataDirty.store(false, std::memory_order_release);
	}
	std::shared_ptr<const ParameterSnapshot> snap = host.instance->surface().snapshot();
	if (!snap)
		return;
	ipc::ShmHeader* h = host.shm.header();
	for (uint16_t slotValue : snap->activeSlots) {
		double normalized = 0.0;
		if (host.instance->surface().getNormalized(slotValue, &normalized))
			h->paramMirror[slotValue].store(doubleBits(normalized), std::memory_order_release);
	}
	h->paramMirrorSeq.fetch_add(1, std::memory_order_release);
}

void buildMetadata(HostContext& host, ipc::MetadataWire* out) {
	if (!out)
		return;
	std::memset(out, 0, sizeof(*out));
	out->revision = host.shm.valid() ? host.shm.header()->metadataRevision.load(std::memory_order_acquire) : 0;
	if (!host.instance || !host.instance->context() || !host.instance->engine())
		return;
	ContextGuard guard(host.instance->context());
	refreshSurfaceAndMirror(host, false);
	std::shared_ptr<const ParameterSnapshot> snap = host.instance->surface().snapshot();
	if (!snap)
		return;
	out->revision = host.shm.header()->metadataRevision.load(std::memory_order_acquire);
	uint32_t count = 0;
	for (int i = 0; i < ipc::kAutomationSlots; i++) {
		const ParameterSlotInfo& info = snap->slots[i];
		ipc::ParamSlotWire& wire = out->slots[i];
		wire.active = info.active ? 1u : 0u;
		if (!info.active)
			continue;
		count++;
		wire.moduleId = info.moduleId;
		wire.paramId = info.paramId;
		wire.minValue = info.minValue;
		wire.maxValue = info.maxValue;
		wire.defaultValue = info.defaultValue;
		wire.snap = info.snap ? 1u : 0u;
		std::strncpy(wire.title, info.title.c_str(), sizeof(wire.title) - 1);
		std::strncpy(wire.unit, info.unit.c_str(), sizeof(wire.unit) - 1);
	}
	out->activeCount = count;
}

rack::engine::ParamQuantity* findParamQuantity(HostContext& host, const ParameterSlotInfo& slot) {
	if (!host.instance || !host.instance->engine())
		return nullptr;
	rack::engine::Module* module = host.instance->engine()->getModule(slot.moduleId);
	if (!module || slot.paramId < 0 || slot.paramId >= static_cast<int>(module->paramQuantities.size()))
		return nullptr;
	return module->paramQuantities[slot.paramId];
}

void processAudioBlock(HostContext& host, uint32_t seq) {
	ipc::ShmHeader* header = host.shm.header();
	ipc::ShmBlock* block = host.shm.block(seq & 1u);
	if (!block || block->owner.load(std::memory_order_acquire) != 1u) {
		header->doneSeq.store(seq, std::memory_order_release);
		return;
	}

	RackInstance* instance = host.instance.get();
	if (!instance || !instance->context() || !header->active.load(std::memory_order_acquire)) {
		block->resultStatus = 2;
		block->outputs = 0;
		block->midiOutCount = 0;
		header->doneSeq.store(seq, std::memory_order_release);
		block->owner.store(0, std::memory_order_release);
		return;
	}

	int frames = std::min<int>(static_cast<int>(block->frames), ipc::kMaxBlockFrames);
	int capacity = instance->bufferCapacity();
	int clamped = std::min(frames, capacity);
	block->resultStatus = 0;
	block->midiOutCount = 0;
	if (clamped <= 0) {
		header->doneSeq.store(seq, std::memory_order_release);
		block->owner.store(0, std::memory_order_release);
		return;
	}

	ContextGuard guard(instance->context());
	uint32_t fpuFlags = rack::system::getFpuFlags();
	instance->prepareBlock(clamped);

	int maxOffset = std::max(0, clamped - 1);
	uint32_t automationCount = std::min<uint32_t>(block->automationCount, ipc::kMaxAutomationEvents);
	for (uint32_t i = 0; i < automationCount; i++) {
		const ipc::ShmAutomationEvent& e = block->automation[i];
		int offset = std::clamp(e.sampleOffset, 0, maxOffset);
		if (!instance->addAutomationEvent(offset, e.tag, e.value))
			header->droppedAutomationCount.fetch_add(1, std::memory_order_relaxed);
	}
	uint32_t midiInCount = std::min<uint32_t>(block->midiInCount, ipc::kMaxMidiInEvents);
	for (uint32_t i = 0; i < midiInCount; i++) {
		const ipc::ShmMidiEvent& e = block->midiIn[i];
		if (e.size == 0)
			continue;
		size_t size = std::min<size_t>(e.size, ipc::kMaxMidiBytes);
		int offset = std::clamp(e.sampleOffset, 0, maxOffset);
		if (!instance->addMidiEvent(offset, e.bytes, size))
			header->droppedMidiCount.fetch_add(1, std::memory_order_relaxed);
	}

	instance->clearInputs();
	int mainIn = std::clamp<int>(static_cast<int>(block->mainInputs), 0, kVst3DeviceInputs);
	mainIn = std::min(mainIn, static_cast<int>(ipc::kMaxInChannels));
	if (mainIn > 0) {
		float* ptrs[ipc::kMaxInChannels];
		for (int c = 0; c < mainIn; c++)
			ptrs[c] = block->input[c];
		instance->setInputChannels(0, ptrs, mainIn, clamped);
	}
	int auxIn = std::min<int>(static_cast<int>(block->auxInputs), kSidechainMaxChannels);
	int maxAux = std::max(0, std::min(ipc::kMaxInChannels, kVst3DeviceInputs) - kSidechainChannelOffset);
	auxIn = std::min(auxIn, maxAux);
	if (auxIn > 0) {
		float* ptrs[kSidechainMaxChannels];
		for (int c = 0; c < auxIn; c++)
			ptrs[c] = block->input[kSidechainChannelOffset + c];
		instance->setInputChannels(kSidechainChannelOffset, ptrs, auxIn, clamped);
	}

	instance->sortBlockEvents();
	instance->injectBlockMidi();

	int cursor = 0;
	int automationApplied = instance->automationEventCount();
	for (int i = 0; i < automationApplied; i++) {
		const BlockAutomationEvent& event = instance->sortedAutomationEvent(i);
		int offset = std::clamp<int>(event.sampleOffset, 0, maxOffset);
		if (offset > cursor) {
			instance->runAudioRange(cursor, offset - cursor);
			cursor = offset;
		}
		int tag = static_cast<int>(event.tag);
		if (tag >= 0 && tag < ipc::kAutomationSlots) {
			instance->surface().setNormalized(tag, event.value);
			header->paramMirror[tag].store(doubleBits(event.value), std::memory_order_release);
		}
	}
	if (cursor < clamped)
		instance->runAudioRange(cursor, clamped - cursor);

	int outputs = std::min<int>(static_cast<int>(block->outputs), ipc::kMaxOutChannels);
	outputs = std::min(outputs, kVst3DeviceOutputs);
	for (int c = 0; c < outputs; c++) {
		instance->getOutputChannel(c, host.scratch, clamped);
		std::memcpy(block->output[c], host.scratch, sizeof(float) * static_cast<size_t>(clamped));
		if (clamped < frames)
			std::memset(block->output[c] + clamped, 0, sizeof(float) * static_cast<size_t>(frames - clamped));
	}

	uint32_t midiOutCount = 0;
	MidiOutputEvent midiOut;
	while (midiOutCount < ipc::kMaxMidiOutEvents && instance->popMidiOutput(&midiOut)) {
		ipc::ShmMidiEvent& dst = block->midiOut[midiOutCount++];
		dst.sampleOffset = midiOut.sampleOffset;
		dst.size = midiOut.size;
		if (midiOut.size > 0)
			std::memcpy(dst.bytes, midiOut.bytes, std::min<size_t>(midiOut.size, ipc::kMaxMidiBytes));
	}
	block->midiOutCount = midiOutCount;

	// Publish module-side parameter changes for the proxy mirror.
	std::shared_ptr<const ParameterSnapshot> snap = instance->surface().snapshot();
	uint32_t changed = 0;
	if (snap) {
		for (uint16_t slotValue : snap->activeSlots) {
			double normalized = 0.0;
			if (!instance->surface().getNormalized(slotValue, &normalized))
				continue;
			uint64_t oldBits = header->paramMirror[slotValue].load(std::memory_order_relaxed);
			uint64_t newBits = doubleBits(normalized);
			if (oldBits != newBits) {
				header->paramMirror[slotValue].store(newBits, std::memory_order_release);
				if (changed < ipc::kAutomationSlots) {
					block->changedParams[changed].slot = slotValue;
					block->changedParams[changed].value = normalized;
					changed++;
				}
			}
		}
	}
	block->changedParamCount = changed;
	if (changed > 0) {
		header->paramMirrorSeq.fetch_add(1, std::memory_order_release);
		header->paramChangeCount.fetch_add(changed, std::memory_order_relaxed);
	}

	rack::system::setFpuFlags(fpuFlags);
	updateHeartbeat(host);
	header->doneSeq.store(seq, std::memory_order_release);
	block->owner.store(0, std::memory_order_release);
}

void audioThreadMain(HostContext& host) {
	uint64_t lastHeartbeatMs = 0;
	while (host.running.load(std::memory_order_acquire)) {
		uint64_t nowMs = static_cast<uint64_t>(
		    std::chrono::duration_cast<std::chrono::milliseconds>(
		        std::chrono::steady_clock::now().time_since_epoch())
		        .count());
		if (nowMs != lastHeartbeatMs) {
			lastHeartbeatMs = nowMs;
			updateHeartbeat(host);
		}
		if (host.pauseRequested.load(std::memory_order_seq_cst)) {
			std::this_thread::sleep_for(std::chrono::microseconds(200));
			continue;
		}
		if (!host.shm.valid()) {
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
			continue;
		}
		ipc::ShmHeader* header = host.shm.header();
		uint32_t req = header->requestSeq.load(std::memory_order_acquire);
		uint32_t done = header->doneSeq.load(std::memory_order_relaxed);
		if (req == done) {
			// Avoid burning a core while idle: 100 us polling latency is far
			// below the audio block deadline and keeps scheduling jitter low.
			std::this_thread::sleep_for(std::chrono::microseconds(100));
			continue;
		}
		host.inProcess.fetch_add(1, std::memory_order_seq_cst);
		if (host.pauseRequested.load(std::memory_order_seq_cst)) {
			host.inProcess.fetch_sub(1, std::memory_order_seq_cst);
			continue;
		}
		processAudioBlock(host, req);
		host.inProcess.fetch_sub(1, std::memory_order_seq_cst);
	}
}

#if defined(__APPLE__)
class RemoteHostBackend : public rack::window::Window::Backend {
public:
	explicit RemoteHostBackend(HostContext* host) : host_(host) {}
	~RemoteHostBackend() override = default;

	rack::math::Vec getSize() override {
		return rack::math::Vec(static_cast<float>(width_), static_cast<float>(height_));
	}
	void setSize(rack::math::Vec size) override {
		int w = std::clamp(static_cast<int>(std::lround(size.x)), 1, ipc::kEditorMaxWidth);
		int h = std::clamp(static_cast<int>(std::lround(size.y)), 1, ipc::kEditorMaxHeight);
		if (w != width_ || h != height_)
			pendingResize_ = true;
		width_ = w;
		height_ = h;
	}
	void getFramebufferSize(int* width, int* height) override {
		if (width)
			*width = framebufferWidth();
		if (height)
			*height = framebufferHeight();
	}
	float getContentScale() override { return scale_; }
	void setScale(float scale) {
		scale = std::clamp(scale > 0.f ? scale : 1.f, 1.f, ipc::kEditorMaxScale);
		if (std::fabs(scale - scale_) > 1e-4f) {
			scale_ = scale;
			pendingResize_ = true;
		}
	}
	int framebufferWidth() const {
		return std::clamp(static_cast<int>(std::lround(width_ * scale_)), 1, ipc::kEditorMaxPixelWidth);
	}
	int framebufferHeight() const {
		return std::clamp(static_cast<int>(std::lround(height_ * scale_)), 1, ipc::kEditorMaxPixelHeight);
	}
	int getMods() override { return mods_; }
	bool isFullScreen() override { return false; }
	void setFullScreen(bool) override {}
	void cursorLock() override { cursorLocked_ = true; }
	void cursorUnlock() override { cursorLocked_ = false; }
	bool isCursorLocked() override { return cursorLocked_; }
	std::string getClipboardString() override { return clipboard_; }
	void setClipboardString(const std::string& str) override { clipboard_ = str; }
	void swapBuffers() override { publishFrame(); }
	bool isVisible() override { return host_ && host_->editorOpen.load(std::memory_order_acquire) && host_->editorVisible.load(std::memory_order_acquire); }
	double getMonitorRefreshRate() override { return 60.0; }
	void close() override {}

	void setDimensions(int width, int height) {
		width_ = std::clamp(width, 1, ipc::kEditorMaxWidth);
		height_ = std::clamp(height, 1, ipc::kEditorMaxHeight);
		pendingResize_ = true;
	}
	bool consumeResize(int* width, int* height) {
		if (!pendingResize_)
			return false;
		pendingResize_ = false;
		if (width)
			*width = framebufferWidth();
		if (height)
			*height = framebufferHeight();
		return true;
	}

private:
	void publishFrame() {
		if (!host_ || !host_->shm.valid())
			return;
		ipc::ShmHeader* header = host_->shm.header();
		int w = framebufferWidth();
		int h = framebufferHeight();
		if (pixels_.size() < static_cast<size_t>(w) * h * 4u)
			pixels_.resize(static_cast<size_t>(w) * h * 4u);
		glPixelStorei(GL_PACK_ALIGNMENT, 1);
		glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels_.data());
		uint32_t* dst = host_->shm.editorPixels();
		uint32_t seq = header->editorSeq.load(std::memory_order_relaxed);
		header->editorSeq.store(seq + 1u, std::memory_order_release);
		header->editorWidth.store(static_cast<uint32_t>(w), std::memory_order_release);
		header->editorHeight.store(static_cast<uint32_t>(h), std::memory_order_release);
		header->editorFormat.store(1u, std::memory_order_release);
		// glReadPixels origin is bottom-left; publish top-down RGBA. Use
		// Accelerate for a vectorized row flip instead of a row-by-row memcpy.
		vImage_Buffer srcBuf;
		srcBuf.data = pixels_.data();
		srcBuf.height = static_cast<vImagePixelCount>(h);
		srcBuf.width = static_cast<vImagePixelCount>(w);
		srcBuf.rowBytes = static_cast<size_t>(w) * 4u;
		vImage_Buffer dstBuf;
		dstBuf.data = dst;
		dstBuf.height = static_cast<vImagePixelCount>(h);
		dstBuf.width = static_cast<vImagePixelCount>(w);
		dstBuf.rowBytes = static_cast<size_t>(w) * 4u;
		vImageVerticalReflect_ARGB8888(&srcBuf, &dstBuf, kvImageNoFlags);
		header->editorSeq.store(seq + 2u, std::memory_order_release);
		header->editorFrameCount.fetch_add(1, std::memory_order_release);
	}

	HostContext* host_ = nullptr;
	int width_ = 1024;
	int height_ = 720;
	float scale_ = 1.0f;
	int mods_ = 0;
	bool cursorLocked_ = false;
	bool pendingResize_ = false;
	std::string clipboard_;
	std::vector<uint32_t> pixels_;
};

struct RenderThreadState {
	HostContext* host = nullptr;
	CGLContextObj cgl = nullptr;
	GLuint fbo = 0;
	GLuint texture = 0;
	int fboWidth = 0;
	int fboHeight = 0;
	std::unique_ptr<RemoteHostBackend> backend;
	rack::window::Window* window = nullptr;
	bool windowInitialized = false;
	rack::math::Vec lastMousePos;
	std::vector<ipc::EditorInputRequest> inputs;
};

bool setupCgl(RenderThreadState& state) {
	if (state.cgl)
		return true;
	CGLPixelFormatAttribute attrs[] = {
		kCGLPFAOpenGLProfile, static_cast<CGLPixelFormatAttribute>(kCGLOGLPVersion_Legacy),
		kCGLPFAColorSize, static_cast<CGLPixelFormatAttribute>(24),
		kCGLPFAAlphaSize, static_cast<CGLPixelFormatAttribute>(8),
		kCGLPFADepthSize, static_cast<CGLPixelFormatAttribute>(24),
		static_cast<CGLPixelFormatAttribute>(0)
	};
	CGLPixelFormatObj pixelFormat = nullptr;
	GLint count = 0;
	CGLError err = CGLChoosePixelFormat(attrs, &pixelFormat, &count);
	if (err != kCGLNoError || !pixelFormat) {
		std::fprintf(stderr, "rack-vst3-host: CGLChoosePixelFormat failed (%d)\n", static_cast<int>(err));
		return false;
	}
	err = CGLCreateContext(pixelFormat, nullptr, &state.cgl);
	CGLDestroyPixelFormat(pixelFormat);
	if (err != kCGLNoError || !state.cgl) {
		std::fprintf(stderr, "rack-vst3-host: CGLCreateContext failed (%d)\n", static_cast<int>(err));
		return false;
	}
	CGLSetCurrentContext(state.cgl);
	return true;
}

void destroyFbo(RenderThreadState& state) {
	if (state.texture) {
		glDeleteTextures(1, &state.texture);
		state.texture = 0;
	}
	if (state.fbo) {
		glDeleteFramebuffersEXT(1, &state.fbo);
		state.fbo = 0;
	}
	state.fboWidth = 0;
	state.fboHeight = 0;
}

bool ensureFbo(RenderThreadState& state, int width, int height) {
	width = std::clamp(width, 1, ipc::kEditorMaxPixelWidth);
	height = std::clamp(height, 1, ipc::kEditorMaxPixelHeight);
	if (state.fbo && state.fboWidth == width && state.fboHeight == height)
		return true;
	destroyFbo(state);
	glGenFramebuffersEXT(1, &state.fbo);
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, state.fbo);
	glGenTextures(1, &state.texture);
	glBindTexture(GL_TEXTURE_2D, state.texture);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
	glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, GL_TEXTURE_2D, state.texture, 0);
	GLenum status = glCheckFramebufferStatusEXT(GL_FRAMEBUFFER);
	if (status != GL_FRAMEBUFFER_COMPLETE_EXT) {
		std::fprintf(stderr, "rack-vst3-host: offscreen FBO incomplete (0x%x)\n", status);
		destroyFbo(state);
		return false;
	}
	state.fboWidth = width;
	state.fboHeight = height;
	glViewport(0, 0, width, height);
	return true;
}

void destroyRemoteWindow(RenderThreadState& state) {
	if (!state.window)
		return;
	HostContext* host = state.host;
	std::lock_guard<std::recursive_mutex> uiLock(host->uiMutex);
	rack::Context* context = host->instance ? host->instance->context() : nullptr;
	if (context) {
		ContextGuard guard(context);
		CGLSetCurrentContext(state.cgl);
		rack::window::Window* dying = state.window;
		state.window = nullptr;
		delete dying;
		if (APP && APP->window == dying)
			APP->window = nullptr;
		if (context->window == dying)
			context->window = nullptr;
	}
	else {
		state.window = nullptr;
	}
	state.windowInitialized = false;
	destroyFbo(state);
}

void applyEditorInput(HostContext& host, RenderThreadState& state, const ipc::EditorInputRequest& request) {
	if (!host.instance || !host.instance->context() || !state.window)
		return;
	std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
	ContextGuard guard(host.instance->context());
	CGLSetCurrentContext(state.cgl);
	rack::math::Vec pos(request.x, request.y);
	if (request.type == ipc::kEditorInputMouseMove || request.type == ipc::kEditorInputMouseButton) {
		rack::math::Vec delta = pos.minus(state.lastMousePos);
		state.lastMousePos = pos;
		if (APP && APP->event) {
			APP->event->handleHover(pos, delta);
			if (request.type == ipc::kEditorInputMouseButton)
				APP->event->handleButton(pos, request.button, request.action, request.mods);
		}
	}
	else if (request.type == ipc::kEditorInputScroll) {
		state.lastMousePos = pos;
		if (APP && APP->event)
			APP->event->handleScroll(pos, rack::math::Vec(request.dx, request.dy));
	}
	else if (request.type == ipc::kEditorInputKeyDown || request.type == ipc::kEditorInputKeyUp) {
		if (APP && APP->event) {
			int action = request.type == ipc::kEditorInputKeyDown ? GLFW_PRESS : GLFW_RELEASE;
			if (request.action == 2 && request.type == ipc::kEditorInputKeyDown)
				action = GLFW_REPEAT;
			bool handled = APP->event->handleKey(state.lastMousePos, static_cast<int>(request.keyCode), 0, action, request.mods);
			if (!handled && request.type == ipc::kEditorInputKeyDown &&
			    (request.mods & (GLFW_MOD_CONTROL | GLFW_MOD_SUPER)) == 0 &&
			    request.codepoint >= 0x20 && request.codepoint != 0x7f)
				APP->event->handleText(state.lastMousePos, request.codepoint);
		}
	}
	else if (request.type == ipc::kEditorInputChar) {
		if (APP && APP->event && request.codepoint >= 0x20 && request.codepoint != 0x7f)
			APP->event->handleText(state.lastMousePos, request.codepoint);
	}
	else if (request.type == ipc::kEditorInputLeave) {
		if (APP && APP->event)
			APP->event->handleLeave();
	}
}

void renderThreadMain(HostContext& host) {
	RenderThreadState state;
	state.host = &host;
	while (host.running.load(std::memory_order_acquire)) {
		bool open = host.editorOpen.load(std::memory_order_acquire);
		if (!open) {
			if (state.window) {
				std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
				destroyRemoteWindow(state);
			}
			// Drain editor inputs while closed.
			{
				std::lock_guard<std::mutex> lock(host.editorInputMutex);
				host.editorInputQueue.clear();
			}
			host.editorWidth.store(state.backend ? static_cast<uint32_t>(state.backend->getSize().x) : 1024u);
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			continue;
		}
		if (!host.instance || !host.instance->context()) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
			continue;
		}
		{
			std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
			ContextGuard guard(host.instance->context());
			if (!setupCgl(state)) {
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
				continue;
			}
			CGLSetCurrentContext(state.cgl);
			int width = std::clamp<int>(static_cast<int>(host.editorWidth.load(std::memory_order_acquire)), 1, ipc::kEditorMaxWidth);
			int height = std::clamp<int>(static_cast<int>(host.editorHeight.load(std::memory_order_acquire)), 1, ipc::kEditorMaxHeight);
			float scale = std::clamp(host.editorScale.load(std::memory_order_acquire), 1.f, ipc::kEditorMaxScale);
			if (!state.backend) {
				state.backend = std::make_unique<RemoteHostBackend>(&host);
				state.backend->setScale(scale);
				state.backend->setDimensions(width, height);
			}
			else {
				state.backend->setScale(scale);
				rack::math::Vec current = state.backend->getSize();
				if (static_cast<int>(std::lround(current.x)) != width ||
				    static_cast<int>(std::lround(current.y)) != height)
					state.backend->setDimensions(width, height);
			}
			if (state.window && state.backend) {
				int rw = 0, rh = 0;
				if (state.backend->consumeResize(&rw, &rh) && rw > 0 && rh > 0)
					ensureFbo(state, rw, rh);
			}
			if (!state.window) {
				try {
					// Window initialization calls glewInit/nvg creation, so it must
					// happen before any GL extension entry point (FBO) is used.
					state.window = new rack::window::Window(state.backend.get());
					host.instance->context()->window = state.window;
					state.windowInitialized = true;
				}
				catch (const std::exception& e) {
					std::fprintf(stderr, "rack-vst3-host: window init failed: %s\n", e.what());
					state.window = nullptr;
					std::this_thread::sleep_for(std::chrono::milliseconds(50));
					continue;
				}
			}
			int fbW = state.backend ? state.backend->framebufferWidth() : width;
			int fbH = state.backend ? state.backend->framebufferHeight() : height;
			if (!ensureFbo(state, fbW, fbH)) {
				std::this_thread::sleep_for(std::chrono::milliseconds(20));
				continue;
			}
			// Apply queued editor input on the UI thread.
			{
				std::lock_guard<std::mutex> lock(host.editorInputMutex);
				state.inputs.swap(host.editorInputQueue);
			}
			for (const auto& input : state.inputs)
				applyEditorInput(host, state, input);
			state.inputs.clear();

			RackInstance* instance = host.instance.get();
			std::shared_ptr<const ParameterSnapshot> before = instance->surface().snapshot();
			bool metadataChanged = instance->surface().refresh(instance->engine());
			if (metadataChanged) {
				host.shm.header()->metadataRevision.fetch_add(1, std::memory_order_release);
			}
			host.metadataDirty.store(false, std::memory_order_release);
			Runtime::enforcePluginSettings();
			CGLSetCurrentContext(state.cgl);
			glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, state.fbo);
			glViewport(0, 0, state.fboWidth, state.fboHeight);
			try {
				state.window->step();
			}
			catch (const std::exception& e) {
				std::fprintf(stderr, "rack-vst3-host: render step failed: %s\n", e.what());
			}
			Runtime::enforcePluginSettings();
			updateHeartbeat(host);
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(16));
	}
	if (state.window)
		destroyRemoteWindow(state);
	if (state.backend)
		state.backend.reset();
	if (state.cgl) {
		CGLSetCurrentContext(nullptr);
		CGLDestroyContext(state.cgl);
		state.cgl = nullptr;
	}
}
#else
struct RenderThreadState {
	rack::math::Vec lastMousePos;
};
void renderThreadMain(HostContext& host) {
	while (host.running.load(std::memory_order_acquire))
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
void applyEditorInput(HostContext&, RenderThreadState&, const ipc::EditorInputRequest&) {}
#endif

void sendResponse(int fd, uint16_t type, uint32_t requestId, const std::vector<uint8_t>& payload = {}) {
	ipc::Frame response;
	response.type = type;
	response.requestId = requestId;
	response.payload = payload;
	ipc::writeFrame(fd, response, 5000);
}

void handleControlRequest(HostContext& host, int client, const ipc::Frame& frame) {
	switch (frame.type) {
		case ipc::kReqHello: {
			ipc::Frame response;
			response.type = ipc::kRspOk;
			response.requestId = frame.requestId;
			ipc::writeFrame(client, response, 2000);
			break;
		}
		case ipc::kReqPing: {
			std::vector<uint8_t> pong(4);
			pong[0] = 1;
			sendResponse(client, ipc::kRspPong, frame.requestId, pong);
			break;
		}
		case ipc::kReqShutdown: {
			sendResponse(client, ipc::kRspOk, frame.requestId);
			host.shutdownRequested.store(true, std::memory_order_release);
			break;
		}
		case ipc::kReqPrepare: {
			ipc::PrepareRequest req;
			if (!ipc::unpackPod(frame.payload, &req)) {
				sendResponse(client, ipc::kRspError, frame.requestId);
				break;
			}
			pauseAudio(host);
			bool ok = false;
			if (host.instance) {
				std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
				ContextGuard guard(host.instance->context());
				double sr = req.sampleRate > 0.0 ? req.sampleRate : 44100.0;
				uint32_t block = std::clamp<uint32_t>(req.maxBlockSize, 1, ipc::kMaxBlockFrames);
				host.instance->prepare(sr, static_cast<int>(block));
				Runtime::enforcePluginSettings();
				host.shm.header()->sampleRateBits.store(static_cast<uint32_t>(sr), std::memory_order_release);
				host.shm.header()->maxBlockSize.store(block, std::memory_order_release);
				ok = true;
			}
			resumeAudio(host);
			sendResponse(client, ok ? ipc::kRspOk : ipc::kRspError, frame.requestId);
			break;
		}
		case ipc::kReqSetActive: {
			uint32_t active = 0;
			if (!frame.payload.empty() && frame.payload.size() >= 4)
				std::memcpy(&active, frame.payload.data(), 4);
			pauseAudio(host);
			bool ok = false;
			if (host.instance) {
				std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
				host.instance->setActive(active != 0);
				host.shm.header()->active.store(active != 0 ? 1u : 0u, std::memory_order_release);
				ok = true;
			}
			resumeAudio(host);
			sendResponse(client, ok ? ipc::kRspOk : ipc::kRspError, frame.requestId);
			break;
		}
		case ipc::kReqSetProcessing: {
			uint32_t processing = 0;
			if (frame.payload.size() >= 4)
				std::memcpy(&processing, frame.payload.data(), 4);
			host.shm.header()->processing.store(processing != 0 ? 1u : 0u, std::memory_order_release);
			sendResponse(client, ipc::kRspOk, frame.requestId);
			break;
		}
		case ipc::kReqGetState: {
			std::vector<uint8_t> out;
			bool ok = false;
			if (host.instance) {
				StateSaveCapture capture;
				pauseAudio(host);
				{
					std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
					ContextGuard guard(host.instance->context());
					std::lock_guard<std::recursive_mutex> instanceUi(host.instance->uiMutex());
					ok = host.instance->captureStateForSave(&capture);
				}
				resumeAudio(host);
				if (ok) {
					// Archive compression runs outside audio/UI pause; control is serialized.
					ok = host.instance->finishStateSave(capture, &out);
				}
			}
			if (ok)
				sendResponse(client, ipc::kRspData, frame.requestId, out);
			else
				sendResponse(client, ipc::kRspError, frame.requestId);
			break;
		}
		case ipc::kReqSetState: {
			bool ok = false;
			if (host.instance && !frame.payload.empty()) {
				StagedRackState staged;
				ok = host.instance->stageState(frame.payload, &staged);
				if (ok) {
					pauseAudio(host);
					{
						std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
						ContextGuard guard(host.instance->context());
						std::lock_guard<std::recursive_mutex> instanceUi(host.instance->uiMutex());
						ok = host.instance->commitStagedState(&staged);
						if (ok)
							refreshSurfaceAndMirror(host, true);
					}
					resumeAudio(host);
				}
			}
			else if (frame.payload.empty()) {
				ok = true;
			}
			sendResponse(client, ok ? ipc::kRspOk : ipc::kRspError, frame.requestId);
			break;
		}
		case ipc::kReqGetMetadata: {
			ipc::MetadataWire wire;
			{
				std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
				buildMetadata(host, &wire);
			}
			std::vector<uint8_t> data(sizeof(wire));
			std::memcpy(data.data(), &wire, sizeof(wire));
			sendResponse(client, ipc::kRspData, frame.requestId, data);
			break;
		}
		case ipc::kReqSetParam: {
			ipc::SetParamRequest req;
			bool ok = false;
			if (ipc::unpackPod(frame.payload, &req) && req.slot < ipc::kAutomationSlots && host.instance) {
				std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
				ContextGuard guard(host.instance->context());
				ok = host.instance->surface().setNormalized(static_cast<int>(req.slot), req.value);
				if (ok) {
					host.shm.header()->paramMirror[req.slot].store(doubleBits(req.value), std::memory_order_release);
					host.shm.header()->paramMirrorSeq.fetch_add(1, std::memory_order_release);
				}
			}
			sendResponse(client, ok ? ipc::kRspOk : ipc::kRspError, frame.requestId);
			break;
		}
		case ipc::kReqFormatParam: {
			ipc::FormatParamRequest req;
			std::string text;
			bool ok = false;
			if (ipc::unpackPod(frame.payload, &req) && req.slot < ipc::kAutomationSlots && host.instance) {
				std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
				ContextGuard guard(host.instance->context());
				std::shared_ptr<const ParameterSnapshot> snap = host.instance->surface().snapshot();
				if (snap) {
					const ParameterSlotInfo& slot = snap->slots[req.slot];
					if (slot.active) {
						if (rack::engine::ParamQuantity* pq = findParamQuantity(host, slot)) {
							double normalized = std::clamp(req.value, 0.0, 1.0);
							float plain = slot.minValue + static_cast<float>(normalized) * (slot.maxValue - slot.minValue);
							if (pq->snapEnabled)
								plain = std::round(plain);
							text = formatParamValue(pq, plain);
							ok = true;
						}
					}
				}
			}
			if (ok) {
				std::vector<uint8_t> data(text.begin(), text.end());
				sendResponse(client, ipc::kRspData, frame.requestId, data);
			}
			else {
				sendResponse(client, ipc::kRspError, frame.requestId);
			}
			break;
		}
		case ipc::kReqParseParam: {
			ipc::ParseParamRequest req;
			double normalized = 0.0;
			bool ok = false;
			if (ipc::unpackPod(frame.payload, &req) && req.slot < ipc::kAutomationSlots && host.instance) {
				std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
				ContextGuard guard(host.instance->context());
				std::shared_ptr<const ParameterSnapshot> snap = host.instance->surface().snapshot();
				if (snap) {
					const ParameterSlotInfo& slot = snap->slots[req.slot];
					if (slot.active) {
						req.text[sizeof(req.text) - 1] = '\0';
						std::string input(req.text);
						float plain = 0.f;
						bool parsed = false;
						if (rack::engine::ParamQuantity* pq = findParamQuantity(host, slot))
							parsed = parseParamDisplayValue(pq, input, &plain);
						if (!parsed) {
							char* end = nullptr;
							double numeric = std::strtod(input.c_str(), &end);
							if (end != input.c_str()) {
								plain = static_cast<float>(numeric);
								parsed = true;
							}
						}
						if (parsed) {
							double range = static_cast<double>(slot.maxValue) - slot.minValue;
							normalized = range > 0.0
							                 ? std::clamp((static_cast<double>(plain) - slot.minValue) / range, 0.0, 1.0)
							                 : 0.0;
							ok = true;
						}
					}
				}
			}
			if (ok) {
				std::vector<uint8_t> data(8);
				std::memcpy(data.data(), &normalized, 8);
				sendResponse(client, ipc::kRspData, frame.requestId, data);
			}
			else {
				sendResponse(client, ipc::kRspError, frame.requestId);
			}
			break;
		}
		case ipc::kReqEditorOpen: {
			ipc::EditorSizeRequest req;
			bool ok = false;
			if (ipc::unpackPod(frame.payload, &req) && host.instance) {
				int width = std::clamp<int>(static_cast<int>(req.width), 1, ipc::kEditorMaxWidth);
				int height = std::clamp<int>(static_cast<int>(req.height), 1, ipc::kEditorMaxHeight);
				host.editorWidth.store(static_cast<uint32_t>(width), std::memory_order_release);
				host.editorHeight.store(static_cast<uint32_t>(height), std::memory_order_release);
				host.editorScale.store(std::clamp(req.contentScale > 0.f ? req.contentScale : 1.f, 1.f, ipc::kEditorMaxScale), std::memory_order_release);
				if (host.instance) {
					std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
					host.instance->setEditorSize(width, height);
				}
				host.editorOpen.store(true, std::memory_order_release);
				host.editorVisible.store(true, std::memory_order_release);
				ok = true;
			}
			sendResponse(client, ok ? ipc::kRspOk : ipc::kRspError, frame.requestId);
			break;
		}
		case ipc::kReqEditorClose: {
			host.editorOpen.store(false, std::memory_order_release);
			host.editorVisible.store(false, std::memory_order_release);
			if (host.shm.valid()) {
				ipc::ShmHeader* h = host.shm.header();
				uint32_t seq = h->editorSeq.load(std::memory_order_relaxed);
				h->editorSeq.store(seq + 1u, std::memory_order_release);
				h->editorFormat.store(0u, std::memory_order_release);
				h->editorSeq.store(seq + 2u, std::memory_order_release);
			}
			sendResponse(client, ipc::kRspOk, frame.requestId);
			break;
		}
		case ipc::kReqEditorResize: {
			ipc::EditorSizeRequest req;
			bool ok = false;
			if (ipc::unpackPod(frame.payload, &req) && host.instance) {
				int width = std::clamp<int>(static_cast<int>(req.width), 1, ipc::kEditorMaxWidth);
				int height = std::clamp<int>(static_cast<int>(req.height), 1, ipc::kEditorMaxHeight);
				host.editorWidth.store(static_cast<uint32_t>(width), std::memory_order_release);
				host.editorHeight.store(static_cast<uint32_t>(height), std::memory_order_release);
				host.editorScale.store(std::clamp(req.contentScale > 0.f ? req.contentScale : 1.f, 1.f, ipc::kEditorMaxScale), std::memory_order_release);
				if (host.instance) {
					std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
					host.instance->setEditorSize(width, height);
				}
				ok = true;
			}
			sendResponse(client, ok ? ipc::kRspOk : ipc::kRspError, frame.requestId);
			break;
		}
		case ipc::kReqEditorInput: {
			ipc::EditorInputRequest req;
			bool ok = ipc::unpackPod(frame.payload, &req);
			if (ok) {
				std::lock_guard<std::mutex> lock(host.editorInputMutex);
				if (host.editorInputQueue.size() > 512)
					host.editorInputQueue.erase(host.editorInputQueue.begin());
				host.editorInputQueue.push_back(req);
			}
			sendResponse(client, ok ? ipc::kRspOk : ipc::kRspError, frame.requestId);
			break;
		}
		case ipc::kReqGetDiagnostics: {
			ipc::DiagnosticsWire wire;
			if (host.shm.valid()) {
				ipc::ShmHeader* h = host.shm.header();
				wire.hostPid = currentPid32();
				wire.heartbeat = h->heartbeat.load(std::memory_order_acquire);
				wire.requestSeq = h->requestSeq.load(std::memory_order_acquire);
				wire.doneSeq = h->doneSeq.load(std::memory_order_acquire);
				wire.xrunCount = h->xrunCount.load(std::memory_order_acquire);
				wire.droppedMidiCount = h->droppedMidiCount.load(std::memory_order_acquire);
				wire.droppedAutomationCount = h->droppedAutomationCount.load(std::memory_order_acquire);
				wire.droppedParamChanges = h->droppedParamChanges.load(std::memory_order_acquire);
				wire.helperRestarts = h->helperRestarts.load(std::memory_order_acquire);
				wire.active = h->active.load(std::memory_order_acquire);
				wire.processing = h->processing.load(std::memory_order_acquire);
				wire.protocolError = h->protocolError.load(std::memory_order_acquire);
				wire.editorFrameCount = h->editorFrameCount.load(std::memory_order_acquire);
				wire.paramChangeCount = h->paramChangeCount.load(std::memory_order_acquire);
				wire.sandboxed = h->sandboxed.load(std::memory_order_acquire);
			}
			std::vector<uint8_t> data(sizeof(wire));
			std::memcpy(data.data(), &wire, sizeof(wire));
			sendResponse(client, ipc::kRspData, frame.requestId, data);
			break;
		}
		default:
			sendResponse(client, ipc::kRspError, frame.requestId);
			break;
	}
}

void controlThreadMain(HostContext& host, int listenFd) {
	int client = -1;
	while (host.running.load(std::memory_order_acquire) && !host.shutdownRequested.load(std::memory_order_acquire)) {
		updateHeartbeat(host);
		if (client < 0) {
			client = ipc::acceptUnixSocket(listenFd, 100);
			if (client < 0)
				continue;
		}
		struct pollfd pfd;
		pfd.fd = client;
		pfd.events = POLLIN;
		pfd.revents = 0;
		int pollResult = ::poll(&pfd, 1, 100);
		if (pollResult == 0)
			continue;
		if (pollResult < 0) {
			if (errno == EINTR)
				continue;
			::shutdown(client, SHUT_RDWR);
			::close(client);
			client = -1;
			continue;
		}
		ipc::Frame frame;
		if (!ipc::readFrame(client, &frame, 2000)) {
			// The proxy closed the control socket or died: this helper has no
			// owner anymore, so exit instead of lingering (parent-death cleanup).
			::shutdown(client, SHUT_RDWR);
			::close(client);
			client = -1;
			host.running.store(false, std::memory_order_release);
			host.shutdownRequested.store(true, std::memory_order_release);
			break;
		}
		handleControlRequest(host, client, frame);
		if (host.shutdownRequested.load(std::memory_order_acquire))
			break;
	}
	if (client >= 0) {
		::close(client);
		client = -1;
	}
	host.running.store(false, std::memory_order_release);
}

std::string sbplEscape(const std::string& value) {
	std::string out;
	for (char c : value) {
		if (c == '\\' || c == '"')
			out += '\\';
		out += c;
	}
	return out;
}

/** Optional macOS seatbelt confinement (Phase 3 / MI-14). Enabled by default
 * in the isolated helper; set RACK_VST3_SANDBOX=0 to disable. The profile
 * allows read access for dyld/resources/plugins, writes only to the helper
 * temp/user directories, and localhost networking (MCP); arbitrary outbound
 * network requires RACK_VST3_SANDBOX_ALLOW_NETWORK=1. */
bool applyOptionalSandbox(const std::string& instanceDir, const std::string& resourcesDir) {
#if defined(__APPLE__)
	const char* env = std::getenv("RACK_VST3_SANDBOX");
	if (env && *env && std::strcmp(env, "0") == 0)
		return true;
	std::string userDir;
	if (const char* ud = std::getenv("RACK_USER_DIR"); ud && *ud)
		userDir = ud;
	else if (const char* home = std::getenv("HOME"); home && *home)
		userDir = std::string(home) + "/Library/Application Support/Rack2";
	auto canonicalPath = [](const std::string& path) -> std::string {
		if (path.empty())
			return "";
#if defined(__APPLE__)
		char resolved[PATH_MAX];
		if (::realpath(path.c_str(), resolved))
			return resolved;
#endif
		return path;
	};
	std::string userDirReal = canonicalPath(userDir);
	std::string resourceReal = canonicalPath(resourcesDir);
	std::string instanceReal = canonicalPath(instanceDir);
	std::string tempDir;
	if (const char* td = std::getenv("TMPDIR"); td && *td)
		tempDir = canonicalPath(td);
	const bool allowAllNetwork = []() {
		const char* n = std::getenv("RACK_VST3_SANDBOX_ALLOW_NETWORK");
		return n && *n && std::strcmp(n, "0") != 0;
	}();
	std::string profile;
	profile += "(version 1)\n(deny default)\n";
	profile += "(allow process*)\n(allow signal (target self))\n(allow sysctl-read)\n(allow mach-lookup)\n(allow iokit-open)\n(allow file-read*)\n";
	profile += "(allow file-write* (subpath \"/tmp\") (subpath \"/private/tmp\") (subpath \"/private/var/folders\") (subpath \"/dev\")";
	if (!userDir.empty())
		profile += " (subpath \"" + sbplEscape(userDir) + "\")";
	if (!userDirReal.empty() && userDirReal != userDir)
		profile += " (subpath \"" + sbplEscape(userDirReal) + "\")";
	if (!resourceReal.empty())
		profile += " (subpath \"" + sbplEscape(resourceReal) + "\")";
	if (!instanceReal.empty())
		profile += " (subpath \"" + sbplEscape(instanceReal) + "\")";
	if (!tempDir.empty())
		profile += " (subpath \"" + sbplEscape(tempDir) + "\")";
	profile += ")\n";
	if (allowAllNetwork) {
		profile += "(allow network*)\n";
	}
	else {
		profile += "(allow network-bind (local ip \"localhost:*\"))\n";
		profile += "(allow network-outbound (remote ip \"localhost:*\"))\n";
	}
	char* err = nullptr;
	int rc = sandbox_init(profile.c_str(), 0, &err);
	if (rc != 0) {
		std::fprintf(stderr, "rack-vst3-host: sandbox_init failed: %s\n", err ? err : "unknown");
		if (err)
			sandbox_free_error(err);
		return false;
	}
	if (err)
		sandbox_free_error(err);
	return true;
#else
	(void) instanceDir;
	(void) resourcesDir;
	return true;
#endif
}

std::string argValue(const std::vector<std::string>& args, const std::string& name, const std::string& fallback = "") {
	for (size_t i = 0; i + 1 < args.size(); i++) {
		if (args[i] == name)
			return args[i + 1];
	}
	return fallback;
}

} // namespace

int hostMain(int argc, char** argv) {
	std::vector<std::string> args;
	for (int i = 0; i < argc; i++)
		args.push_back(argv[i]);
	HostContext host;
	host.instanceId = std::atoi(argValue(args, "--instance", "1").c_str());
	if (host.instanceId <= 0)
		host.instanceId = 1;
	host.instanceDir = argValue(args, "--dir", "");
	host.shmPath = argValue(args, "--shm", host.instanceDir.empty() ? "" : host.instanceDir + "/shm");
	host.socketPath = argValue(args, "--socket", host.instanceDir.empty() ? "" : host.instanceDir + "/control.sock");
	std::string resources = argValue(args, "--resources", "");
	if (!resources.empty())
		setenv("RACK_VST3_RESOURCES", resources.c_str(), 1);
	std::string label = argValue(args, "--label", std::to_string(host.instanceId));
	setenv("RACK_VST3_INSTANCE_ID", label.c_str(), 1);

	gHost = &host;

	if (!host.shm.open(host.shmPath)) {
		std::fprintf(stderr, "rack-vst3-host: could not map shared memory %s\n", host.shmPath.c_str());
		return 1;
	}
	int listenFd = ipc::listenUnixSocket(host.socketPath, 0600);
	if (listenFd < 0) {
		std::fprintf(stderr, "rack-vst3-host: could not listen on %s\n", host.socketPath.c_str());
		return 1;
	}
	if (!applyOptionalSandbox(host.instanceDir, resources)) {
		::close(listenFd);
		return 1;
	}
#if defined(__APPLE__)
	{
		const char* sbEnv = std::getenv("RACK_VST3_SANDBOX");
		bool enabled = !(sbEnv && *sbEnv && std::strcmp(sbEnv, "0") == 0);
		host.shm.header()->sandboxed.store(enabled ? 1u : 0u, std::memory_order_release);
	}
#endif

	if (!Runtime::get().init()) {
		std::fprintf(stderr, "rack-vst3-host: Runtime::init failed\n");
		::close(listenFd);
		return 1;
	}
	Runtime::get().retainInstance();
	host.instance = std::make_unique<RackInstance>(host.instanceId);
	if (!host.instance->initialize()) {
		std::fprintf(stderr, "rack-vst3-host: RackInstance::initialize failed\n");
		host.instance.reset();
		Runtime::get().releaseInstance();
		::close(listenFd);
		return 1;
	}
	refreshSurfaceAndMirror(host, true);
	ipc::ShmHeader* header = host.shm.header();
	header->hostPid.store(currentPid32(), std::memory_order_release);
	header->hostState.store(1u, std::memory_order_release);

	host.audioThread = std::thread([&]() { audioThreadMain(host); });
	host.renderThread = std::thread([&]() { renderThreadMain(host); });
	host.controlThread = std::thread([&]() { controlThreadMain(host, listenFd); });

	while (host.running.load(std::memory_order_acquire) &&
	       !host.shutdownRequested.load(std::memory_order_acquire)) {
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	}
	// Stop threads before tearing down the Rack instance.
	host.shutdownRequested.store(true, std::memory_order_release);
	host.running.store(false, std::memory_order_release);
	host.pauseRequested.store(false, std::memory_order_relaxed);
	if (host.controlThread.joinable())
		host.controlThread.join();
	if (host.audioThread.joinable())
		host.audioThread.join();
	if (host.renderThread.joinable())
		host.renderThread.join();
	::close(listenFd);
	::unlink(host.socketPath.c_str());

	header->hostState.store(2u, std::memory_order_release);
	if (host.instance) {
		{
			std::lock_guard<std::recursive_mutex> uiLock(host.uiMutex);
			ContextGuard guard(host.instance->context());
			host.instance->shutdown();
			host.instance.reset();
		}
	}
	Runtime::get().releaseInstance();
	header->hostState.store(3u, std::memory_order_release);
	gHost = nullptr;
	return 0;
}

} // namespace rackvst3

int main(int argc, char** argv) {
	return rackvst3::hostMain(argc, argv);
}
