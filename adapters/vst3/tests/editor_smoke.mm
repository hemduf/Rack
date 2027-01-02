#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/common/memorystream.h"

#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/gui/iplugview.h"

#import <Cocoa/Cocoa.h>

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

int main(int argc, char** argv) {
	if (argc < 2) {
		std::fprintf(stderr, "usage: %s <RackVST3.vst3>\n", argv[0]);
		return 2;
	}
	@autoreleasepool {
		[NSApplication sharedApplication];
		[NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
		NSWindow* window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 1024, 720)
		                                               styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable)
		                                                 backing:NSBackingStoreBuffered
		                                                   defer:NO];
		NSView* content = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1024, 720)];
		window.contentView = content;
		window.level = NSFloatingWindowLevel;
		window.hidesOnDeactivate = NO;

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
			}
		}
		if (!found) {
			std::fprintf(stderr, "Rack VST3 class not found\n");
			return 1;
		}
		auto component = factory.createInstance<IComponent>(selected.ID());
		if (!component) {
			std::fprintf(stderr, "createInstance failed\n");
			return 1;
		}
		IPtr<HostApplication> host = owned(new HostApplication());
		if (component->initialize(host) != kResultOk) {
			std::fprintf(stderr, "initialize failed\n");
			return 1;
		}
		IPtr<IEditController> controller;
		if (component->queryInterface(IEditController::iid, (void**)&controller) != kResultOk || !controller) {
			std::fprintf(stderr, "no controller\n");
			return 1;
		}
		if (argc >= 3) {
			std::ifstream file(argv[2], std::ios::binary);
			std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
			if (bytes.empty()) {
				std::fprintf(stderr, "could not read state file %s\n", argv[2]);
				component->terminate();
				return 1;
			}
			MemoryStream stream;
			int32 written = 0;
			stream.write(bytes.data(), static_cast<int32>(bytes.size()), &written);
			stream.seek(0, IBStream::kIBSeekSet, nullptr);
			if (component->setState(&stream) != kResultOk) {
				std::fprintf(stderr, "setState failed\n");
				component->terminate();
				return 1;
			}
			std::printf("loaded state file: %zu bytes\n", bytes.size());
		}
		IPlugView* view = controller->createView(ViewType::kEditor);
		if (!view) {
			std::fprintf(stderr, "createView failed\n");
			return 1;
		}
		if (view->isPlatformTypeSupported(kPlatformTypeNSView) != kResultOk) {
			std::fprintf(stderr, "NSView platform not supported\n");
			view->release();
			return 1;
		}
		ViewRect rect(0, 0, 1024, 720);
		view->setFrame(nullptr);
		view->onSize(&rect);
		if (view->attached((__bridge void*) content, kPlatformTypeNSView) != kResultOk) {
			std::fprintf(stderr, "attached failed\n");
			view->release();
			return 1;
		}
		for (int i = 0; i < 10; i++) {
			@autoreleasepool {
				[[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
			}
		}
		ViewRect size{};
		view->getSize(&size);
		std::printf("editor attached, size=%dx%d\n", size.getWidth(), size.getHeight());

		// Per-instance editor size must survive editor close and state reload.
		ViewRect resized(0, 0, 1280, 800);
		view->onSize(&resized);
		MemoryStream stateStream;
		if (component->getState(&stateStream) != kResultOk || stateStream.getSize() == 0) {
			std::fprintf(stderr, "getState failed\n");
			view->removed();
			view->release();
			component->terminate();
			return 1;
		}
		auto component2 = factory.createInstance<IComponent>(selected.ID());
		if (!component2 || component2->initialize(host) != kResultOk) {
			std::fprintf(stderr, "second instance init failed\n");
			view->removed();
			view->release();
			component->terminate();
			return 1;
		}
		stateStream.seek(0, IBStream::kIBSeekSet, nullptr);
		if (component2->setState(&stateStream) != kResultOk) {
			std::fprintf(stderr, "second instance setState failed\n");
			component2->terminate();
			view->removed();
			view->release();
			component->terminate();
			return 1;
		}
		IPtr<IEditController> controller2;
		component2->queryInterface(IEditController::iid, (void**)&controller2);
		IPlugView* view2 = controller2 ? controller2->createView(ViewType::kEditor) : nullptr;
		ViewRect size2{};
		if (view2)
			view2->getSize(&size2);
		std::printf("restored editor size=%dx%d\n", size2.getWidth(), size2.getHeight());
		if (!view2 || size2.getWidth() != 1280 || size2.getHeight() != 800) {
			std::fprintf(stderr, "editor size was not restored\n");
			if (view2)
				view2->release();
			component2->terminate();
			view->removed();
			view->release();
			component->terminate();
			return 1;
		}
		// Attach both editors concurrently (previously view2 was only created,
		// never attached) and verify each retains its own view size.
		NSWindow* window2 = [[NSWindow alloc] initWithContentRect:NSMakeRect(80, 80, 1280, 800)
		                                                styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable)
		                                                  backing:NSBackingStoreBuffered
		                                                    defer:NO];
		NSView* content2 = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, 1280, 800)];
		window2.contentView = content2;
		view2->setFrame(nullptr);
		if (view2->isPlatformTypeSupported(kPlatformTypeNSView) != kResultOk ||
		    view2->attached((__bridge void*) content2, kPlatformTypeNSView) != kResultOk) {
			std::fprintf(stderr, "second editor attach failed\n");
			view2->release();
			component2->terminate();
			view->removed();
			view->release();
			component->terminate();
			return 1;
		}
		for (int i = 0; i < 6; i++) {
			@autoreleasepool {
				[[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.05]];
			}
		}
		ViewRect size1After{}, size2After{};
		view->getSize(&size1After);
		view2->getSize(&size2After);
		std::printf("both editors attached: view1=%dx%d view2=%dx%d\n",
		            size1After.getWidth(), size1After.getHeight(),
		            size2After.getWidth(), size2After.getHeight());
		if (size2After.getWidth() != 1280 || size2After.getHeight() != 800) {
			std::fprintf(stderr, "second editor size changed while attached concurrently\n");
			view2->removed();
			view2->release();
			component2->terminate();
			view->removed();
			view->release();
			component->terminate();
			return 1;
		}
		view2->removed();
		view2->release();
		component2->terminate();

		view->removed();
		view->release();
		component->terminate();
		std::printf("editor smoke test OK\n");
	}
	return 0;
}
