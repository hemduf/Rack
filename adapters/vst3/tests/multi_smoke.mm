// Multi-instance VST3 smoke test (macOS host).
//
// Creates three Rack VST3 components in one host process with distinct
// parameter/editor state, two attached native editors, interleaved audio/MIDI/
// automation, concurrent off-main + main setState/getState, MCP start/stop in
// a private RACK_USER_DIR, and verifies plugin teardown does not write settings.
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

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <dirent.h>
#include <unistd.h>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

constexpr uint32_t kStateMagic = 0x33564B52; // "RKV3"

struct HostComponent {
	IPtr<IComponent> component;
	IPtr<IEditController> controller;
	IPtr<IAudioProcessor> processor;
	IPlugView* view = nullptr;
	int editorWidth = 0;
	int editorHeight = 0;

	static constexpr int kFrames = 256;
	static constexpr int kMainIn = 8;
	static constexpr int kAuxIn = 2;
	static constexpr int kMainOut = 8;
	std::vector<std::vector<float>> inMain;
	std::vector<std::vector<float>> inAux;
	std::vector<std::vector<float>> outMain;
	std::vector<float*> inMainPtrs;
	std::vector<float*> inAuxPtrs;
	std::vector<float*> outMainPtrs;
	AudioBusBuffers inputs[2]{};
	AudioBusBuffers output{};

	bool allocateBuffers() {
		inMain.assign(kMainIn, std::vector<float>(kFrames, 0.f));
		inAux.assign(kAuxIn, std::vector<float>(kFrames, 0.f));
		outMain.assign(kMainOut, std::vector<float>(kFrames, 0.f));
		inMainPtrs.resize(kMainIn);
		inAuxPtrs.resize(kAuxIn);
		outMainPtrs.resize(kMainOut);
		for (int i = 0; i < kMainIn; i++) inMainPtrs[i] = inMain[i].data();
		for (int i = 0; i < kAuxIn; i++) inAuxPtrs[i] = inAux[i].data();
		for (int i = 0; i < kMainOut; i++) outMainPtrs[i] = outMain[i].data();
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
		// Drain AppKit events so NSWindow occlusion state updates (needed for
		// the editor tick's visibility check), then run the run loop to service
		// NSTimers and dispatch_get_main_queue() blocks from worker threads.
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

void pumpRunLoop(double seconds) {
	NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:seconds];
	while ([deadline timeIntervalSinceNow] > 0)
		pumpOnce(0.003);
}

bool pumpUntil(const std::function<bool()>& predicate, double timeoutSeconds) {
	NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:timeoutSeconds];
	while ([deadline timeIntervalSinceNow] > 0) {
		if (predicate())
			return true;
		pumpOnce(0.003);
	}
	return predicate();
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

bool parseStateHeader(const std::vector<uint8_t>& bytes, uint32_t* version, bool* hasSize,
                      uint32_t* width, uint32_t* height) {
	if (bytes.size() < 16)
		return false;
	auto readU32 = [&](size_t off) -> uint32_t {
		return static_cast<uint32_t>(bytes[off]) |
		       (static_cast<uint32_t>(bytes[off + 1]) << 8) |
		       (static_cast<uint32_t>(bytes[off + 2]) << 16) |
		       (static_cast<uint32_t>(bytes[off + 3]) << 24);
	};
	if (readU32(0) != kStateMagic)
		return false;
	uint32_t v = readU32(4);
	if (version)
		*version = v;
	if (v >= 3) {
		if (bytes.size() < 16 + 20)
			return false;
		if (hasSize)
			*hasSize = readU32(12) != 0;
		if (width)
			*width = readU32(16);
		if (height)
			*height = readU32(20);
	}
	return true;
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

bool setupComponent(HostComponent& hc, int sampleRate, int frames) {
	ProcessSetup setup{};
	setup.processMode = kRealtime;
	setup.symbolicSampleSize = kSample32;
	setup.maxSamplesPerBlock = frames;
	setup.sampleRate = sampleRate;
	if (!hc.processor || hc.processor->setupProcessing(setup) != kResultOk)
		return false;
	if (!hc.component || hc.component->setActive(true) != kResultOk)
		return false;
	if (hc.processor->setProcessing(true) != kResultOk)
		return false;
	return hc.allocateBuffers();
}

bool processBlock(HostComponent& hc, int blockIndex, int slot, double slotValue, int notePitch) {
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
	ParameterChanges changes(2);
	int queueIndex = 0;
	if (slot >= 0) {
		if (IParamValueQueue* q = changes.addParameterData(static_cast<ParamID>(slot), queueIndex)) {
			int pointIndex = 0;
			q->addPoint(0, slotValue, pointIndex);
		}
	}
	if (queueIndex < 2) {
		int dummy = 1;
		if (IParamValueQueue* q = changes.addParameterData(0x10000, dummy)) {
			int pointIndex = 0;
			double cc = (blockIndex % 2 == 0) ? 0.3 : 0.7;
			q->addPoint(0, cc, pointIndex);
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
	for (int c = 0; c < HostComponent::kMainOut; c++) {
		for (int i = 0; i < HostComponent::kFrames; i++) {
			if (!std::isfinite(hc.outMain[c][i]))
				return false;
		}
	}
	return true;
}

int countMcpDiscoveryFiles(const std::string& dir) {
	int count = 0;
	DIR* d = opendir(dir.c_str());
	if (!d)
		return 0;
	struct dirent* entry;
	while ((entry = readdir(d)) != nullptr) {
		std::string name = entry->d_name;
		if (name.rfind("mcp", 0) == 0) {
			if (name.size() >= 5 && name.substr(name.size() - 5) == ".json")
				count++;
		}
	}
	closedir(d);
	return count;
}

bool readFile(const std::string& path, std::string* out) {
	std::ifstream file(path, std::ios::binary);
	if (!file)
		return false;
	out->assign((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	return true;
}

} // namespace

int main(int argc, char** argv) {
	if (argc < 2) {
		std::fprintf(stderr, "usage: %s <RackVST3.vst3>\n", argv[0]);
		return 2;
	}
	@autoreleasepool {
		[NSApplication sharedApplication];
		[NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
		[NSApp finishLaunching];
		[NSApp activateIgnoringOtherApps:YES];

		char tempTemplate[] = "/tmp/rack-vst3-multi-XXXXXX";
		char* tempDirC = mkdtemp(tempTemplate);
		if (!tempDirC) {
			std::fprintf(stderr, "mkdtemp failed\n");
			return 1;
		}
		std::string tempDir = tempDirC;
		setenv("RACK_USER_DIR", tempDir.c_str(), 1);
		unsetenv("RACK_MCP");
		unsetenv("RACK_MCP_PORT");

		// Sentinel user settings: plugin mode must not persist its overrides
		// (sampleRate/threadCount/headless/autosave/etc.) back to this file.
		std::string settingsPath = tempDir + "/settings.json";
		std::string sentinel =
		    "{\"uiTheme\":\"light\",\"sampleRate\":44100.0,\"threadCount\":4,"
		    "\"mcpEnabled\":true,\"autoCheckUpdates\":true}\n";
		{
			std::ofstream out(settingsPath, std::ios::binary);
			out.write(sentinel.data(), static_cast<std::streamsize>(sentinel.size()));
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
			std::fprintf(stderr, "Rack VST3 class not found\n");
			return 1;
		}
		IPtr<HostApplication> host = owned(new HostApplication());

		constexpr int kInstances = 3;
		std::vector<HostComponent> comps(kInstances);
		int slot = -1;
		for (int i = 0; i < kInstances; i++) {
			comps[i].component = factory.createInstance<IComponent>(selected.ID());
			if (!comps[i].component || comps[i].component->initialize(host) != kResultOk) {
				std::fprintf(stderr, "component %d initialize failed\n", i);
				return 1;
			}
			comps[i].component->queryInterface(IEditController::iid, (void**)&comps[i].controller);
			comps[i].component->queryInterface(IAudioProcessor::iid, (void**)&comps[i].processor);
			if (!comps[i].controller || !comps[i].processor) {
				std::fprintf(stderr, "component %d missing controller/processor\n", i);
				return 1;
			}
			if (!setupComponent(comps[i], 48000, HostComponent::kFrames)) {
				std::fprintf(stderr, "component %d audio setup failed\n", i);
				return 1;
			}
			if (slot < 0)
				slot = findActiveSlot(comps[i].controller);
		}
		if (slot < 0) {
			std::fprintf(stderr, "no active automation slot found\n");
			return 1;
		}
		std::printf("created %d components (automation slot %d)\n", kInstances, slot);

		// Two attached native editors with distinct sizes.
		NSMutableArray* windows = [NSMutableArray array];
		const int sizes[2][2] = {{1280, 800}, {960, 640}};
		for (int i = 0; i < 2; i++) {
			NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(40 + i * 60, 40 + i * 40, sizes[i][0], sizes[i][1])
			                                               styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable)
			                                                 backing:NSBackingStoreBuffered
			                                                   defer:NO];
			NSView* content = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, sizes[i][0], sizes[i][1])];
			window.contentView = content;
			window.level = NSFloatingWindowLevel;
			window.hidesOnDeactivate = NO;
			[windows addObject:window];
			comps[i].view = comps[i].controller->createView(ViewType::kEditor);
			if (!comps[i].view || comps[i].view->isPlatformTypeSupported(kPlatformTypeNSView) != kResultOk) {
				std::fprintf(stderr, "component %d createView failed\n", i);
				return 1;
			}
			ViewRect rect(0, 0, sizes[i][0], sizes[i][1]);
			comps[i].view->setFrame(nullptr);
			comps[i].view->onSize(&rect);
			if (comps[i].view->attached((__bridge void*) content, kPlatformTypeNSView) != kResultOk) {
				std::fprintf(stderr, "component %d editor attach failed\n", i);
				return 1;
			}
			[window makeKeyAndOrderFront:nil];
			[window orderFrontRegardless];
			comps[i].editorWidth = sizes[i][0];
			comps[i].editorHeight = sizes[i][1];
		}
		pumpRunLoop(0.25);
		std::printf("attached 2 editors\n");

		// Distinct parameter values + distinct saved states/editor sizes.
		comps[0].controller->setParamNormalized(slot, 0.2);
		comps[1].controller->setParamNormalized(slot, 0.8);
		comps[2].controller->setParamNormalized(slot, 0.5);
		pumpRunLoop(0.1);

		std::vector<uint8_t> state0, state1;
		if (!getComponentState(comps[0], &state0) || !getComponentState(comps[1], &state1)) {
			std::fprintf(stderr, "initial getState failed\n");
			return 1;
		}
		if (state0 == state1) {
			std::fprintf(stderr, "distinct instances produced identical states\n");
			return 1;
		}
		uint32_t version0 = 0, version1 = 0, width0 = 0, height0 = 0, width1 = 0, height1 = 0;
		bool hasSize0 = false, hasSize1 = false;
		if (!parseStateHeader(state0, &version0, &hasSize0, &width0, &height0) ||
		    !parseStateHeader(state1, &version1, &hasSize1, &width1, &height1) ||
		    version0 != 3 || version1 != 3 || !hasSize0 || !hasSize1 ||
		    width0 != 1280 || height0 != 800 || width1 != 960 || height1 != 640) {
			std::fprintf(stderr, "state header mismatch: v0=%u %ux%u v1=%u %ux%u\n",
			             version0, width0, height0, version1, width1, height1);
			return 1;
		}
		std::printf("states distinct (v3 sizes %ux%u / %ux%u)\n", width0, height0, width1, height1);

		// Cross-load component 0's state into headless component 2 and verify
		// its parameter and stored editor size without affecting component 1.
		{
			if (!setComponentState(comps[2], state0)) {
				std::fprintf(stderr, "cross setState failed\n");
				return 1;
			}
			double restored = comps[2].controller->getParamNormalized(slot);
			if (!std::isfinite(restored) || std::fabs(restored - 0.2) > 0.05) {
				std::fprintf(stderr, "cross-loaded parameter mismatch: %f\n", restored);
				return 1;
			}
			IPlugView* view2 = comps[2].controller->createView(ViewType::kEditor);
			ViewRect size2{};
			if (view2)
				view2->getSize(&size2);
			if (!view2 || size2.getWidth() != 1280 || size2.getHeight() != 800) {
				std::fprintf(stderr, "restored size mismatch: %dx%d\n", size2.getWidth(), size2.getHeight());
				if (view2) view2->release();
				return 1;
			}
			view2->release();
			ViewRect sizeComp1{};
			comps[1].view->getSize(&sizeComp1);
			if (sizeComp1.getWidth() != 960 || sizeComp1.getHeight() != 640) {
				std::fprintf(stderr, "component 1 editor size cross-talk: %dx%d\n",
				             sizeComp1.getWidth(), sizeComp1.getHeight());
				return 1;
			}
		}

		// Off-main setState must marshal its commit and editor resize to main
		// thread without blocking the main thread; the resize must not be lost.
		{
			ViewRect shrink(0, 0, 1024, 720);
			comps[0].view->onSize(&shrink);
			pumpRunLoop(0.05);
			std::atomic<bool> workerDone{false};
			std::atomic<bool> workerOk{false};
			std::thread worker([&]() {
				workerOk.store(setComponentState(comps[0], state0), std::memory_order_release);
				workerDone.store(true, std::memory_order_release);
			});
			bool done = pumpUntil([&]() { return workerDone.load(std::memory_order_acquire); }, 5.0);
			if (!done) {
				std::fprintf(stderr, "off-main setState timed out\n");
				std::_Exit(1);
			}
			worker.join();
			if (!workerOk.load()) {
				std::fprintf(stderr, "off-main setState failed\n");
				return 1;
			}
			// requestEditorViewSize is deferred asynchronously on the main loop.
			pumpRunLoop(0.25);
			ViewRect restoredSize{};
			comps[0].view->getSize(&restoredSize);
			if (restoredSize.getWidth() != 1280 || restoredSize.getHeight() != 800) {
				std::fprintf(stderr, "off-main restored editor size lost: %dx%d\n",
				             restoredSize.getWidth(), restoredSize.getHeight());
				return 1;
			}
			std::printf("off-main setState restored editor size %dx%d\n",
			            restoredSize.getWidth(), restoredSize.getHeight());
		}

		// Deterministic off-main + main setState concurrency: the off-main
		// worker stages and queues its main-thread commit while the main thread
		// (not pumping the run loop yet) calls setState itself. The previous
		// implementation held the stage lock across dispatch_sync(main) and
		// deadlocked here.
		{
			std::atomic<bool> workerDone{false};
			std::atomic<bool> workerOk{false};
			std::thread worker([&]() {
				workerOk.store(setComponentState(comps[2], state0), std::memory_order_release);
				workerDone.store(true, std::memory_order_release);
			});
			usleep(20000);
			bool mainOk = setComponentState(comps[2], state1);
			bool workerFinished = pumpUntil([&]() {
				return workerDone.load(std::memory_order_acquire);
			}, 5.0);
			if (!workerFinished) {
				std::fprintf(stderr, "off-main + main setState deadlocked\n");
				std::_Exit(1);
			}
			worker.join();
			if (!mainOk || !workerOk.load()) {
				std::fprintf(stderr, "off-main + main setState failed (main=%d worker=%d)\n",
				             (int) mainOk, (int) workerOk.load());
				return 1;
			}
			pumpRunLoop(0.05);
			std::printf("concurrent off-main + main setState OK\n");
		}

		// Concurrent stress:
		//  - audio thread processes all 3 instances with MIDI notes/CC and
		//    per-instance slot automation;
		//  - state thread does off-main getState/setState + parameter queries;
		//  - main thread pumps the run loop (editors + dispatch queue) and also
		//    calls getState/setState/parameter APIs concurrently.
		{
			std::atomic<bool> stateDone{false};
			std::atomic<bool> audioDone{false};
			std::atomic<int> errorCode{0};
			auto setError = [&](int code) {
				int expected = 0;
				errorCode.compare_exchange_strong(expected, code);
			};
			auto hasError = [&]() { return errorCode.load(std::memory_order_acquire) != 0; };
			std::atomic<int> stateOps{0};
			std::atomic<int> audioBlocks{0};
			const int stateIterations = 40;
			const int audioIterations = 180;
			std::thread stateThread([&]() {
				for (int i = 0; i < stateIterations && !hasError(); i++) {
					HostComponent& target = comps[2];
					const std::vector<uint8_t>& blob = (i % 2 == 0) ? state0 : state1;
					if (!setComponentState(target, blob)) {
						setError(1);
						break;
					}
					std::vector<uint8_t> out;
					if (!getComponentState(comps[1], &out) || out.empty()) {
						setError(2);
						break;
					}
					double v = comps[1].controller->getParamNormalized(slot);
					if (!std::isfinite(v)) {
						setError(3);
						break;
					}
					comps[1].controller->setParamNormalized(slot, (i % 5) * 0.2);
					stateOps.fetch_add(1, std::memory_order_relaxed);
				}
				stateDone.store(true, std::memory_order_release);
			});
			std::thread audioThread([&]() {
				for (int block = 0; block < audioIterations && !hasError(); block++) {
					for (int i = 0; i < kInstances; i++) {
						double value = (i == 0) ? 0.2 : (i == 1 ? 0.8 : 0.5);
						if (!processBlock(comps[i], block, slot, value, 60 + i * 4)) {
							setError(100 + i);
							break;
						}
					}
					audioBlocks.fetch_add(1, std::memory_order_relaxed);
				}
				audioDone.store(true, std::memory_order_release);
			});

			std::atomic<int> mainOps{0};
			NSDate* deadline = [NSDate dateWithTimeIntervalSinceNow:20.0];
			while ((!stateDone.load(std::memory_order_acquire) ||
			        !audioDone.load(std::memory_order_acquire)) &&
			       [deadline timeIntervalSinceNow] > 0) {
				pumpOnce(0.003);
				std::vector<uint8_t> out;
				if (!getComponentState(comps[0], &out) || out.empty()) {
					setError(10);
					break;
				}
				// Main-thread setState concurrent with the off-main setState.
				if (mainOps.load() % 3 == 0) {
					if (!setComponentState(comps[2], (mainOps.load() % 2 == 0) ? state1 : state0)) {
						setError(11);
						break;
					}
				}
				comps[0].controller->getParamNormalized(slot);
				String128 text{};
				comps[0].controller->getParamStringByValue(slot, 0.5, text);
				mainOps.fetch_add(1, std::memory_order_relaxed);
			}
			if (!stateDone.load() || !audioDone.load()) {
				std::fprintf(stderr, "concurrent stress timed out (state=%d audio=%d)\n",
				             (int) stateDone.load(), (int) audioDone.load());
				std::_Exit(1);
			}
			// Keep pumping so any queued main-thread dispatch tasks drain.
			pumpRunLoop(0.2);
			stateThread.join();
			audioThread.join();
			if (hasError()) {
				std::fprintf(stderr, "concurrent stress reported an error (code=%d)\n", errorCode.load());
				return 1;
			}
			if (stateOps.load() == 0 || audioBlocks.load() == 0 || mainOps.load() == 0) {
				std::fprintf(stderr, "concurrent stress did not make progress\n");
				return 1;
			}
			std::printf("concurrent stress OK (stateOps=%d audioBlocks=%d mainOps=%d)\n",
			            stateOps.load(), audioBlocks.load(), mainOps.load());
		}

		// MCP: disabled by default in plugin mode even though settings.json had
		// mcpEnabled=true; opt-in via RACK_MCP starts listeners in RACK_USER_DIR
		// and stopping removes discovery.
		{
			pumpRunLoop(0.5);
			int defaultFiles = countMcpDiscoveryFiles(tempDir);
			if (defaultFiles != 0) {
				std::fprintf(stderr, "MCP started by default in plugin mode (%d files)\n", defaultFiles);
				return 1;
			}
			setenv("RACK_MCP", "1", 1);
			setenv("RACK_MCP_PORT", "0", 1);
			bool started = pumpUntil([&]() { return countMcpDiscoveryFiles(tempDir) > 0; }, 5.0);
			if (!started) {
				std::fprintf(stderr, "MCP did not start with RACK_MCP=1\n");
				return 1;
			}
			int startedFiles = countMcpDiscoveryFiles(tempDir);
			setenv("RACK_MCP", "0", 1);
			bool stopped = pumpUntil([&]() { return countMcpDiscoveryFiles(tempDir) == 0; }, 5.0);
			if (!stopped) {
				std::fprintf(stderr, "MCP discovery was not removed after RACK_MCP=0 (%d left)\n",
				             countMcpDiscoveryFiles(tempDir));
				return 1;
			}
			unsetenv("RACK_MCP");
			unsetenv("RACK_MCP_PORT");
			std::printf("MCP default-off/start/stop OK (%d discovery file(s) while enabled)\n", startedFiles);
		}

		// Tear down editors/components; last instance release must not write
		// plugin-owned overrides into the user's settings.json.
		for (int i = 0; i < 2; i++) {
			if (comps[i].view) {
				comps[i].view->removed();
				comps[i].view->release();
				comps[i].view = nullptr;
			}
		}
		pumpRunLoop(0.25);
		for (int i = 0; i < kInstances; i++) {
			if (comps[i].processor)
				comps[i].processor->setProcessing(false);
			if (comps[i].component)
				comps[i].component->setActive(false);
		}
		for (int i = 0; i < kInstances; i++) {
			if (comps[i].component)
				comps[i].component->terminate();
			comps[i].processor = nullptr;
			comps[i].controller = nullptr;
			comps[i].component = nullptr;
		}
		pumpRunLoop(0.2);
		for (NSWindow* window in windows)
			[window orderOut:nil];

		std::string afterSettings;
		if (!readFile(settingsPath, &afterSettings)) {
			std::fprintf(stderr, "settings.json disappeared after teardown\n");
			return 1;
		}
		if (afterSettings != sentinel) {
			std::fprintf(stderr, "plugin teardown modified user settings.json\n");
			return 1;
		}
		std::filesystem::remove_all(tempDir);
		std::printf("multi smoke test OK\n");
	}
	return 0;
}
