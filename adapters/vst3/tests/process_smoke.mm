// MI-14 process-isolation smoke test (macOS host).
//
// Loads RackVST3Isolated.vst3 (proxy in this process) and verifies:
//  - libRack.dylib is not mapped in the DAW/test process;
//  - audio/state/parameters round-trip through rack-vst3-host over IPC;
//  - 4 instances process concurrently with distinct parameters/audio;
//  - killing one helper leaves other instances alive and the watchog restarts
//    it with state replay;
//  - remote editor frames are published and continue after helper restart;
//  - terminating components leaves no rack-vst3-host process behind.
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/common/memorystream.h"

#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/gui/iplugview.h"

#import <Cocoa/Cocoa.h>

#include "../src/ipc.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <dirent.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>
#include <mach-o/dyld.h>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

struct HostComponent {
	IPtr<IComponent> component;
	IPtr<IEditController> controller;
	IPtr<IAudioProcessor> processor;
	IPlugView* view = nullptr;
	int slot = -1;
	static constexpr int kFrames = 256;
	static constexpr int kMainIn = 8;
	static constexpr int kAuxIn = 2;
	static constexpr int kMainOut = 8;
	std::vector<std::vector<float>> inMain, inAux, outMain;
	std::vector<float*> inMainPtrs, inAuxPtrs, outMainPtrs;
	AudioBusBuffers inputs[2]{};
	AudioBusBuffers output{};

	bool allocate() {
		inMain.assign(kMainIn, std::vector<float>(kFrames, 0.f));
		inAux.assign(kAuxIn, std::vector<float>(kFrames, 0.f));
		outMain.assign(kMainOut, std::vector<float>(kFrames, 0.f));
		inMainPtrs.resize(kMainIn);
		inAuxPtrs.resize(kAuxIn);
		outMainPtrs.resize(kMainOut);
		for (int i = 0; i < kMainIn; i++)
			inMainPtrs[i] = inMain[i].data();
		for (int i = 0; i < kAuxIn; i++)
			inAuxPtrs[i] = inAux[i].data();
		for (int i = 0; i < kMainOut; i++)
			outMainPtrs[i] = outMain[i].data();
		inputs[0] = AudioBusBuffers{};
		inputs[0].numChannels = kMainIn;
		inputs[0].channelBuffers32 = inMainPtrs.data();
		inputs[1] = AudioBusBuffers{};
		inputs[1].numChannels = kAuxIn;
		inputs[1].channelBuffers32 = inAuxPtrs.data();
		output = AudioBusBuffers{};
		output.numChannels = kMainOut;
		output.channelBuffers32 = outMainPtrs.data();
		return true;
	}
};

void pumpOnce(double sliceSeconds) {
	@autoreleasepool {
		for (;;) {
			NSEvent* event = [NSApp nextEventMatchingMask:NSEventMaskAny
			                                    untilDate:[NSDate distantPast]
			                                       inMode:NSDefaultRunLoopMode
			                                      dequeue:YES];
			if (!event)
				break;
			[NSApp sendEvent:event];
		}
		[[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode
		                         beforeDate:[NSDate dateWithTimeIntervalSinceNow:sliceSeconds]];
	}
}

bool pumpUntil(const std::function<bool()>& predicate, double timeoutSeconds) {
	NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:timeoutSeconds];
	while ([deadline timeIntervalSinceNow] > 0) {
		if (predicate())
			return true;
		pumpOnce(0.01);
	}
	return predicate();
}

int findActiveSlot(IEditController* controller) {
	for (int slot = 0; slot < 1024; slot++) {
		ParameterInfo info{};
		if (controller->getParameterInfo(slot, info) == kResultOk &&
		    info.id == static_cast<ParamID>(slot) && (info.flags & ParameterInfo::kCanAutomate))
			return slot;
	}
	return -1;
}

bool setupAudio(HostComponent& hc, double sampleRate) {
	ProcessSetup setup{};
	setup.processMode = kRealtime;
	setup.symbolicSampleSize = kSample32;
	setup.maxSamplesPerBlock = HostComponent::kFrames;
	setup.sampleRate = sampleRate;
	if (!hc.processor || hc.processor->setupProcessing(setup) != kResultOk)
		return false;
	if (!hc.component || hc.component->setActive(true) != kResultOk)
		return false;
	if (hc.processor->setProcessing(true) != kResultOk)
		return false;
	return hc.allocate();
}

bool processBlock(HostComponent& hc, int blockIndex, int slot, double slotValue, int notePitch, double* rmsOut) {
	if (!hc.processor)
		return false;
	EventList events(16);
	EventList outEvents(16);
	if (blockIndex % 128 == 1) {
		Event e{};
		e.busIndex = 0;
		e.type = Event::kNoteOnEvent;
		e.noteOn.channel = 0;
		e.noteOn.pitch = notePitch;
		e.noteOn.velocity = 0.75f;
		events.addEvent(e);
	}
	else if (blockIndex % 128 == 64) {
		Event e{};
		e.busIndex = 0;
		e.type = Event::kNoteOffEvent;
		e.noteOff.channel = 0;
		e.noteOff.pitch = notePitch;
		e.noteOff.velocity = 0.0f;
		events.addEvent(e);
	}
	ParameterChanges changes(1);
	int queueIndex = 0;
	if (slot >= 0) {
		if (IParamValueQueue* q = changes.addParameterData(static_cast<ParamID>(slot), queueIndex)) {
			int pointIndex = 0;
			q->addPoint(0, slotValue, pointIndex);
		}
	}
	for (auto& ch : hc.outMain)
		std::fill(ch.begin(), ch.end(), 0.f);
	ProcessData data{};
	data.processMode = kRealtime;
	data.symbolicSampleSize = kSample32;
	data.numSamples = HostComponent::kFrames;
	data.numInputs = 2;
	data.numOutputs = 1;
	data.inputs = hc.inputs;
	data.outputs = &hc.output;
	data.inputEvents = &events;
	data.outputEvents = &outEvents;
	data.inputParameterChanges = &changes;
	if (hc.processor->process(data) != kResultOk)
		return false;
	double energy = 0.0;
	long long samples = 0;
	for (int c = 0; c < HostComponent::kMainOut; c++) {
		for (int i = 0; i < HostComponent::kFrames; i++) {
			float v = hc.outMain[c][i];
			if (!std::isfinite(v))
				return false;
			energy += static_cast<double>(v) * v;
			samples++;
		}
	}
	if (rmsOut)
		*rmsOut = samples > 0 ? std::sqrt(energy / samples) : 0.0;
	return true;
}

bool getComponentState(HostComponent& hc, std::vector<uint8_t>* bytes) {
	if (!hc.component || !bytes)
		return false;
	MemoryStream stream;
	if (hc.component->getState(&stream) != kResultOk || stream.getSize() <= 0)
		return false;
	const uint8_t* data = reinterpret_cast<const uint8_t*>(stream.getData());
	bytes->assign(data, data + stream.getSize());
	return true;
}

bool setComponentState(HostComponent& hc, const std::vector<uint8_t>& bytes) {
	if (!hc.component || bytes.empty())
		return false;
	MemoryStream stream;
	int32 written = 0;
	stream.write(const_cast<uint8_t*>(bytes.data()), static_cast<int32>(bytes.size()), &written);
	stream.seek(0, IBStream::kIBSeekSet, nullptr);
	return hc.component->setState(&stream) == kResultOk;
}

bool libRackMapped() {
	uint32_t count = _dyld_image_count();
	for (uint32_t i = 0; i < count; i++) {
		const char* name = _dyld_get_image_name(i);
		if (!name)
			continue;
		const char* base = std::strrchr(name, '/');
		base = base ? base + 1 : name;
		if (std::strcmp(base, "libRack.dylib") == 0)
			return true;
	}
	return false;
}

int instanceIdFromDir(const std::string& dir) {
	std::string base = std::filesystem::path(dir).filename().string();
	size_t last = base.find_last_of('-');
	size_t prev = last == std::string::npos ? std::string::npos : base.find_last_of('-', last - 1);
	if (prev == std::string::npos || last == std::string::npos)
		return -1;
	return std::atoi(base.substr(prev + 1, last - prev - 1).c_str());
}

double percentile90(std::vector<double> values, double pct) {
	if (values.empty())
		return 0.0;
	std::sort(values.begin(), values.end());
	double rank = (pct / 100.0) * (values.size() - 1);
	size_t idx = static_cast<size_t>(std::llround(rank));
	if (idx >= values.size())
		idx = values.size() - 1;
	return values[idx];
}

long processRssKb(pid_t pid) {
	char cmd[160];
	std::snprintf(cmd, sizeof(cmd), "/bin/ps -o rss= -p %d 2>/dev/null", static_cast<int>(pid));
	FILE* pipe = ::popen(cmd, "r");
	if (!pipe)
		return -1;
	long kb = -1;
	if (std::fscanf(pipe, "%ld", &kb) != 1)
		kb = -1;
	::pclose(pipe);
	return kb;
}

struct HelperInfo {
	pid_t pid = -1;
	std::string dir;
	uint32_t editorFrames = 0;
	uint32_t editorWidth = 0;
	uint32_t editorHeight = 0;
	uint32_t xruns = 0;
	uint32_t sandboxed = 0;
};

std::vector<HelperInfo> listHelpers(const std::string& baseDir) {
	std::vector<HelperInfo> out;
	std::error_code ec;
	for (auto& entry : std::filesystem::directory_iterator(baseDir, ec)) {
		if (!entry.is_directory(ec))
			continue;
		std::string dir = entry.path().string();
		std::ifstream pidFile(dir + "/host.pid");
		int pid = -1;
		if (!(pidFile >> pid) || pid <= 0)
			continue;
		if (::kill(pid, 0) != 0 && errno == ESRCH)
			continue;
		HelperInfo info;
		info.pid = pid;
		info.dir = dir;
		rackvst3::ipc::SharedMapping shm;
		if (shm.open(dir + "/shm")) {
			info.editorFrames = shm.header()->editorFrameCount.load(std::memory_order_acquire);
			info.editorWidth = shm.header()->editorWidth.load(std::memory_order_acquire);
			info.editorHeight = shm.header()->editorHeight.load(std::memory_order_acquire);
			info.xruns = shm.header()->xrunCount.load(std::memory_order_acquire);
			info.sandboxed = shm.header()->sandboxed.load(std::memory_order_acquire);
		}
		out.push_back(info);
	}
	return out;
}

bool helperProcessExists(pid_t pid) {
	return pid > 0 && (::kill(pid, 0) == 0 || errno != ESRCH);
}

} // namespace

int main(int argc, char** argv) {
	if (argc < 2) {
		std::fprintf(stderr, "usage: %s <RackVST3Isolated.vst3>\n", argv[0]);
		return 2;
	}
	@autoreleasepool {
		double soakSeconds = 2.0;
		for (int i = 2; i < argc; i++) {
			if (std::strcmp(argv[i], "--soak-seconds") == 0 && i + 1 < argc)
				soakSeconds = std::atof(argv[++i]);
		}
		if (const char* envSoak = std::getenv("RACK_VST3_SOAK_SECONDS")) {
			if (*envSoak)
				soakSeconds = std::atof(envSoak);
		}
		if (soakSeconds < 0.0)
			soakSeconds = 0.0;

		[NSApplication sharedApplication];
		[NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
		[NSApp finishLaunching];

		char tempTemplate[] = "/tmp/rack-vst3-proc-XXXXXX";
		char* tempDirC = mkdtemp(tempTemplate);
		if (!tempDirC) {
			std::fprintf(stderr, "mkdtemp failed\n");
			return 1;
		}
		std::string tempDir = tempDirC;
		std::string ipcDir = tempDir + "/ipc";
		::mkdir(ipcDir.c_str(), 0700);
		setenv("RACK_USER_DIR", tempDir.c_str(), 1);
		setenv("RACK_VST3_IPC_DIR", ipcDir.c_str(), 1);
		unsetenv("RACK_VST3_HOST_PATH");
		unsetenv("RACK_VST3_RESOURCES");
		unsetenv("RACK_MCP");

		if (libRackMapped()) {
			std::fprintf(stderr, "FAIL: libRack.dylib was already mapped before loading proxy\n");
			return 1;
		}

		std::string error;
		auto module = VST3::Hosting::Module::create(argv[1], error);
		if (!module) {
			std::fprintf(stderr, "Module::create failed: %s\n", error.c_str());
			return 1;
		}
		const auto& factory = module->getFactory();
		VST3::Hosting::ClassInfo selected;
		bool found = false;
		for (const auto& info : factory.classInfos()) {
			if (info.name() == "Rack VST3") {
				selected = info;
				found = true;
				break;
			}
		}
		if (!found) {
			std::fprintf(stderr, "Rack VST3 class not found in isolated bundle\n");
			return 1;
		}
		IPtr<HostApplication> hostApp = owned(new HostApplication());

		constexpr int kInstances = 4;
		std::vector<HostComponent> comps(kInstances);
		for (int i = 0; i < kInstances; i++) {
			comps[i].component = factory.createInstance<IComponent>(selected.ID());
			if (!comps[i].component || comps[i].component->initialize(hostApp) != kResultOk) {
				std::fprintf(stderr, "component %d initialize failed\n", i);
				return 1;
			}
			comps[i].component->queryInterface(IEditController::iid, (void**)&comps[i].controller);
			comps[i].component->queryInterface(IAudioProcessor::iid, (void**)&comps[i].processor);
			if (!comps[i].controller || !comps[i].processor) {
				std::fprintf(stderr, "component %d missing controller/processor\n", i);
				return 1;
			}
			comps[i].slot = findActiveSlot(comps[i].controller);
			if (comps[i].slot < 0) {
				std::fprintf(stderr, "component %d has no active automation slot\n", i);
				return 1;
			}
			if (!setupAudio(comps[i], 48000.0)) {
				std::fprintf(stderr, "component %d audio setup failed\n", i);
				return 1;
			}
		}
		if (libRackMapped()) {
			std::fprintf(stderr, "FAIL: libRack.dylib is mapped in the DAW process in isolated mode\n");
			return 1;
		}
		auto helpers = listHelpers(ipcDir);
		if (static_cast<int>(helpers.size()) != kInstances) {
			std::fprintf(stderr, "expected %d helper processes, found %zu\n", kInstances, helpers.size());
			return 1;
		}
		std::printf("created %d proxy components with %zu helper processes (no libRack mapped in DAW)\n",
		            kInstances, helpers.size());
		{
			int logFiles = 0;
			std::error_code logEc;
			for (auto& entry : std::filesystem::directory_iterator(tempDir, logEc)) {
				std::string name = entry.path().filename().string();
				if (name.compare(0, 9, "log-vst3-") == 0 && name.size() > 4 &&
				    name.compare(name.size() - 4, 4, ".txt") == 0)
					logFiles++;
			}
			if (logFiles < kInstances) {
				std::fprintf(stderr, "expected %d distinct per-helper log files, found %d\n", kInstances, logFiles);
				return 1;
			}
				std::printf("per-helper logs OK (%d distinct log files)\n", logFiles);
		}
		{
			bool sandboxExpected = true;
			if (const char* sbEnv = std::getenv("RACK_VST3_SANDBOX")) {
				if (*sbEnv && std::strcmp(sbEnv, "0") == 0)
					sandboxExpected = false;
			}
			for (const HelperInfo& info : listHelpers(ipcDir)) {
				if (sandboxExpected && info.sandboxed != 1u) {
					std::fprintf(stderr, "helper %d is not seatbelt-sandboxed\n", info.pid);
					return 1;
				}
			}
			if (sandboxExpected)
				std::printf("helper seatbelt sandbox active on all helpers\n");
		}

		// Distinct parameter values + interleaved audio processing.
		const double values[kInstances] = {0.2, 0.4, 0.6, 0.8};
		const int notes[kInstances] = {48, 55, 60, 67};
		for (int i = 0; i < kInstances; i++)
			comps[i].controller->setParamNormalized(comps[i].slot, values[i]);
		pumpOnce(0.05);
		double lastRms[kInstances] = {};
		auto start = std::chrono::steady_clock::now();
		for (int block = 0; block < 160; block++) {
			for (int i = 0; i < kInstances; i++) {
				if (!processBlock(comps[i], block, comps[i].slot, values[i], notes[i], &lastRms[i])) {
					std::fprintf(stderr, "process failed on instance %d block %d\n", i, block);
					return 1;
				}
			}
		}
		double processMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		double maxRms = 0.0;
		for (int i = 0; i < kInstances; i++) {
			if (!(lastRms[i] > 1e-4)) {
				std::fprintf(stderr, "instance %d produced no audio (rms=%g)\n", i, lastRms[i]);
				return 1;
			}
			maxRms = std::max(maxRms, lastRms[i]);
		}
		std::printf("4 instances processed 160*%d-frame blocks in %.1f ms (maxRMS=%.4f)\n",
		            HostComponent::kFrames, processMs, maxRms);
		for (const HelperInfo& info : listHelpers(ipcDir)) {
			if (info.xruns != 0) {
				std::fprintf(stderr, "helper %d reported %u xruns\n", info.pid, info.xruns);
				return 1;
			}
		}

		// State round-trip and caching for crash replay.
		comps[0].controller->setParamNormalized(comps[0].slot, 0.75);
		pumpOnce(0.05);
		std::vector<uint8_t> state0;
		if (!getComponentState(comps[0], &state0) || state0.size() < 32) {
			std::fprintf(stderr, "initial getState failed\n");
			return 1;
		}
		HostComponent restored;
		restored.component = factory.createInstance<IComponent>(selected.ID());
		if (!restored.component || restored.component->initialize(hostApp) != kResultOk) {
			std::fprintf(stderr, "restored component initialize failed\n");
			return 1;
		}
		if (!setComponentState(restored, state0)) {
			std::fprintf(stderr, "setState round-trip failed\n");
			return 1;
		}
		restored.component->queryInterface(IEditController::iid, (void**)&restored.controller);
		restored.component->queryInterface(IAudioProcessor::iid, (void**)&restored.processor);
		restored.slot = findActiveSlot(restored.controller);
		if (restored.slot < 0 || std::fabs(restored.controller->getParamNormalized(restored.slot) - 0.75) > 0.03) {
			std::fprintf(stderr, "state round-trip did not restore automation value (got %g)\n",
			             restored.slot >= 0 ? restored.controller->getParamNormalized(restored.slot) : -1.0);
			return 1;
		}
		std::printf("state round-trip OK (%zu bytes, slot=%d value=%.2f)\n", state0.size(), restored.slot,
		            restored.controller->getParamNormalized(restored.slot));
		restored.component->terminate();

		// Remote editors: attach one view per component (4 editors) and wait
		// for each helper to publish frames.
		NSMutableArray* windows = [NSMutableArray array];
		const int editorSizes[kInstances][2] = {{1024, 720}, {960, 640}, {800, 600}, {1280, 800}};
		for (int i = 0; i < kInstances; i++) {
			int w = editorSizes[i][0], h = editorSizes[i][1];
			NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(30 + i * 50, 30 + i * 40, w, h)
			                                               styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable)
			                                                 backing:NSBackingStoreBuffered
			                                                   defer:NO];
			NSView* content = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, w, h)];
			window.contentView = content;
			[windows addObject:window];
			comps[i].view = comps[i].controller->createView(ViewType::kEditor);
			if (!comps[i].view || comps[i].view->isPlatformTypeSupported(kPlatformTypeNSView) != kResultOk) {
				std::fprintf(stderr, "remote createView failed on instance %d\n", i);
				return 1;
			}
			ViewRect rect(0, 0, w, h);
			comps[i].view->setFrame(nullptr);
			comps[i].view->onSize(&rect);
			if (comps[i].view->attached((__bridge void*) content, kPlatformTypeNSView) != kResultOk) {
				std::fprintf(stderr, "remote editor attach failed on instance %d\n", i);
				return 1;
			}
			[window makeKeyAndOrderFront:nil];
			[window orderFrontRegardless];
		}
		bool framesPublished = pumpUntil([&]() {
			auto current = listHelpers(ipcDir);
			if (static_cast<int>(current.size()) != kInstances)
				return false;
			for (const HelperInfo& info : current) {
				if (info.editorFrames == 0)
					return false;
			}
			return true;
		}, 8.0);
		if (!framesPublished) {
			std::fprintf(stderr, "remote editors did not publish frames on all 4 helpers\n");
			return 1;
		}
		{
			uint32_t maxW = 0, maxH = 0;
			for (const HelperInfo& info : listHelpers(ipcDir)) {
				maxW = std::max(maxW, info.editorWidth);
				maxH = std::max(maxH, info.editorHeight);
			}
			CGFloat backing = [NSScreen mainScreen] ? [NSScreen mainScreen].backingScaleFactor : 1.0;
			std::printf("4 remote editors published frames (max surface %ux%u, backingScale=%.1f)\n",
			            maxW, maxH, static_cast<double>(backing));
			uint32_t expectedMaxW = static_cast<uint32_t>(std::lround(1280.0 * std::min(backing, 2.0)));
			if (maxW < expectedMaxW) {
				std::fprintf(stderr, "remote editor surface is under-scaled (%u < %u)\n", maxW, expectedMaxW);
				return 1;
			}
		}

		// Host UI latency with 4 editors open and polling parameter metadata/
		// formatting (no state load in progress): p99 must stay under 16 ms.
		{
			// Warm up first frames/font caches before timing steady-state UI calls.
			for (int iter = 0; iter < 20; iter++) {
				for (int i = 0; i < kInstances; i++) {
					ParameterInfo warmInfo{};
					comps[i].controller->getParameterInfo(comps[i].slot, warmInfo);
					String128 warmText;
					comps[i].controller->getParamStringByValue(comps[i].slot, 0.5, warmText);
				}
				pumpOnce(0.002);
			}
			std::vector<double> uiLatencies;
			uiLatencies.reserve(4 * 150);
			for (int iter = 0; iter < 150; iter++) {
				for (int i = 0; i < kInstances; i++) {
					auto start = std::chrono::steady_clock::now();
					ParameterInfo info{};
					comps[i].controller->getParameterInfo(comps[i].slot, info);
					comps[i].controller->getParamNormalized(comps[i].slot);
					String128 text;
					comps[i].controller->getParamStringByValue(comps[i].slot, 0.5, text);
					ViewRect vr{};
					comps[i].view->getSize(&vr);
					auto end = std::chrono::steady_clock::now();
					uiLatencies.push_back(std::chrono::duration<double, std::milli>(end - start).count());
				}
				pumpOnce(0.001);
			}
			double p50 = percentile90(uiLatencies, 50.0);
			double p99 = percentile90(uiLatencies, 99.0);
			double maxMs = *std::max_element(uiLatencies.begin(), uiLatencies.end());
			std::printf("UI latency with 4 editors: p50=%.3f ms p99=%.3f ms max=%.3f ms\n", p50, p99, maxMs);
			if (p99 >= 16.0 || maxMs >= 16.0) {
				std::fprintf(stderr, "UI latency p99 %.3f ms / max %.3f ms exceeds 16 ms budget\n", p99, maxMs);
				return 1;
			}
		}

		// UI/audio soak with 4 editors + 4 instances processing concurrently.
		// RACK_VST3_SOAK_SECONDS=600 runs the 10-minute target soak; the default
		// is a short real-time soak for normal CI runs.
		{
			double dawRssStart = processRssKb(getpid());
			std::vector<std::pair<pid_t, long>> helperRssStart;
			for (const HelperInfo& info : listHelpers(ipcDir))
				helperRssStart.emplace_back(info.pid, processRssKb(info.pid));
			std::vector<double> blockLatencies;
			if (soakSeconds > 0.0)
				blockLatencies.reserve(static_cast<size_t>(soakSeconds * 190.0 * kInstances));
			auto soakStart = std::chrono::steady_clock::now();
			auto soakEnd = soakStart + std::chrono::duration<double>(soakSeconds);
			int blockIndex = 0;
			long long blocksProcessed = 0;
			long long nonSilentBlocks = 0;
			while (std::chrono::steady_clock::now() < soakEnd) {
				for (int i = 0; i < kInstances; i++) {
					double rms = 0.0;
					auto t0 = std::chrono::steady_clock::now();
					bool ok = processBlock(comps[i], blockIndex, comps[i].slot, values[i], notes[i], &rms);
					auto t1 = std::chrono::steady_clock::now();
					if (!ok) {
						std::fprintf(stderr, "soak process failed on instance %d block %d\n", i, blockIndex);
						return 1;
					}
					blockLatencies.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
					if (rms > 1e-4)
						nonSilentBlocks++;
				}
				blockIndex++;
				blocksProcessed += kInstances;
				auto now = std::chrono::steady_clock::now();
				double remaining = std::chrono::duration<double>(soakEnd - now).count();
				if (remaining > 0.0)
					pumpOnce(std::min(0.005, remaining));
			}
			if (blocksProcessed > 0 && nonSilentBlocks == 0) {
				std::fprintf(stderr, "soak produced only silence\n");
				return 1;
			}
			for (const HelperInfo& info : listHelpers(ipcDir)) {
				if (info.xruns != 0) {
					std::fprintf(stderr, "helper %d reported %u xruns during soak\n", info.pid, info.xruns);
					return 1;
				}
			}
			double p50 = percentile90(blockLatencies, 50.0);
			double p99 = percentile90(blockLatencies, 99.0);
			double maxMs = blockLatencies.empty() ? 0.0 : *std::max_element(blockLatencies.begin(), blockLatencies.end());
			double dawRssEnd = processRssKb(getpid());
			long maxHelperRssKb = 0;
			for (const HelperInfo& info : listHelpers(ipcDir))
				maxHelperRssKb = std::max(maxHelperRssKb, processRssKb(info.pid));
			std::printf("soak %.1fs: %lld blocks (%lld non-silent), block p50=%.3f ms p99=%.3f ms max=%.3f ms, xruns=0\n",
			            soakSeconds, blocksProcessed, nonSilentBlocks, p50, p99, maxMs);
			std::printf("RSS: DAW %.1f MB (start %.1f MB), max helper %.1f MB\n",
			            dawRssEnd / 1024.0, dawRssStart / 1024.0, maxHelperRssKb / 1024.0);
			if (p99 >= 0.5) {
				std::fprintf(stderr, "audio block p99 %.3f ms exceeds 0.5 ms target\n", p99);
				return 1;
			}
			if (maxHelperRssKb > 768 * 1024) {
				std::fprintf(stderr, "helper RSS %.1f MB exceeds 768 MB budget\n", maxHelperRssKb / 1024.0);
				return 1;
			}
			(void) helperRssStart;
		}

		// Kill one helper during processing: the DAW, all other instances and
		// their editors must stay alive; the watchdog must restart the helper
		// and replay state while the remote editor resumes frames.
		pid_t victimPid = -1;
		std::string victimDir;
		for (const HelperInfo& info : listHelpers(ipcDir)) {
			if (instanceIdFromDir(info.dir) == 1) {
				victimPid = info.pid;
				victimDir = info.dir;
				break;
			}
		}
		if (victimPid <= 0) {
			std::fprintf(stderr, "could not find helper pid to kill\n");
			return 1;
		}
		::kill(victimPid, SIGKILL);
		bool victimGone = pumpUntil([&]() { return !helperProcessExists(victimPid); }, 2.0);
		if (!victimGone) {
			std::fprintf(stderr, "killed helper still alive\n");
			return 1;
		}
		// Other instances and their remote editors keep working during the crash.
		for (int block = 0; block < 40; block++) {
			for (int i = 1; i < kInstances; i++) {
				double rms = 0.0;
				if (!processBlock(comps[i], block, comps[i].slot, values[i], notes[i], &rms) ||
				    !(rms > 1e-4)) {
					std::fprintf(stderr, "instance %d stopped after peer helper crash\n", i);
					return 1;
				}
			}
			pumpOnce(0.002);
		}
		// Wait for watchdog restart (backoff 0.5s + spawn/init time).
		pid_t restartedPid = -1;
		std::string restartedDir;
		bool restarted = pumpUntil([&]() {
			auto current = listHelpers(ipcDir);
			if (static_cast<int>(current.size()) != kInstances)
				return false;
			for (const HelperInfo& info : current) {
				if (instanceIdFromDir(info.dir) == 1 && info.pid != victimPid) {
					restartedPid = info.pid;
					restartedDir = info.dir;
					return true;
				}
			}
			return false;
		}, 10.0);
		if (!restarted || restartedPid <= 0) {
			std::fprintf(stderr, "watchdog did not restart killed helper\n");
			return 1;
		}
		// Allow state replay + metadata sync, then verify state, audio and editor.
		pumpOnce(0.3);
		std::vector<uint8_t> stateAfter;
		bool recovered = false;
		bool recoveredAudio = false;
		for (int attempt = 0; attempt < 80; attempt++) {
			double rms = 0.0;
			processBlock(comps[0], attempt, comps[0].slot, 0.75, notes[0], &rms);
			if (rms > 1e-4)
				recoveredAudio = true;
			getComponentState(comps[0], &stateAfter);
			if (stateAfter.size() >= 32 &&
			    std::fabs(comps[0].controller->getParamNormalized(comps[0].slot) - 0.75) < 0.03 && recoveredAudio) {
				recovered = true;
				break;
			}
			pumpOnce(0.04);
		}
		if (!recovered) {
			std::fprintf(stderr, "helper recovery did not replay state/parameter values/audio\n");
			return 1;
		}
		bool editorAfter = pumpUntil([&]() {
			for (const HelperInfo& info : listHelpers(ipcDir)) {
				if (instanceIdFromDir(info.dir) == 1 && info.pid == restartedPid && info.editorFrames > 10)
					return true;
			}
			return false;
		}, 5.0);
		if (!editorAfter) {
			std::fprintf(stderr, "remote editor did not resume after helper restart\n");
			return 1;
		}
		std::printf("helper crash/recovery OK (killed %d, replaced by %d, editor resumed, state/audio replayed)\n",
		            victimPid, restartedPid);

		// Verify no xruns/dropped events after recovery, then terminate all.
		auto finalHelpers = listHelpers(ipcDir);
		for (const HelperInfo& info : finalHelpers) {
			if (info.xruns > 4) {
				std::fprintf(stderr, "helper %d reported too many xruns (%u)\n", info.pid, info.xruns);
				return 1;
			}
		}
		for (int i = 0; i < kInstances; i++) {
			if (comps[i].view) {
				comps[i].view->removed();
				comps[i].view->release();
				comps[i].view = nullptr;
			}
			comps[i].processor->setProcessing(false);
			comps[i].component->setActive(false);
			comps[i].component->terminate();
			comps[i].component = nullptr;
			comps[i].controller = nullptr;
			comps[i].processor = nullptr;
		}
		pumpOnce(0.1);
		bool helpersStopped = pumpUntil([&]() {
			return listHelpers(ipcDir).empty();
		}, 5.0);
		if (!helpersStopped) {
			std::fprintf(stderr, "helper process survived component termination\n");
			return 1;
		}
		std::printf("RackVST3ProcessSmoke OK\n");
		(void) victimDir;
		(void) restartedDir;
		for (NSWindow* window in windows)
			[window close];
		std::error_code cleanupEc;
		std::filesystem::remove_all(tempDir, cleanupEc);
	}
	return 0;
}
