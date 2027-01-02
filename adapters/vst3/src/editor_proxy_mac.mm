// Remote VST3 editor view for the process-isolated proxy: displays the RGBA
// framebuffer published by rack-vst3-host in shared memory and forwards
// AppKit input as IPC requests. No Rack/libRack code is linked here.

#include "editor_proxy.h"
#include <pluginterfaces/base/keycodes.h>

#include <Cocoa/Cocoa.h>
#include <QuartzCore/QuartzCore.h>
#import <CoreGraphics/CoreGraphics.h>
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace rackvst3 {
namespace {

int glfwModsFromEvent(NSEvent* event) {
	NSEventModifierFlags flags = [event modifierFlags];
	int mods = 0;
	if (flags & NSEventModifierFlagShift)
		mods |= GLFW_MOD_SHIFT;
	if (flags & NSEventModifierFlagControl)
		mods |= GLFW_MOD_CONTROL;
	if (flags & NSEventModifierFlagOption)
		mods |= GLFW_MOD_ALT;
	if (flags & NSEventModifierFlagCommand)
		mods |= GLFW_MOD_SUPER;
	if (flags & NSEventModifierFlagCapsLock)
		mods |= GLFW_MOD_CAPS_LOCK;
	return mods;
}

int glfwKeyFromMacKeyCode(unsigned short keyCode, NSString* characters) {
	switch (keyCode) {
		case 0x00: return GLFW_KEY_A;
		case 0x01: return GLFW_KEY_S;
		case 0x02: return GLFW_KEY_D;
		case 0x03: return GLFW_KEY_F;
		case 0x04: return GLFW_KEY_H;
		case 0x05: return GLFW_KEY_G;
		case 0x06: return GLFW_KEY_Z;
		case 0x07: return GLFW_KEY_X;
		case 0x08: return GLFW_KEY_C;
		case 0x09: return GLFW_KEY_V;
		case 0x0B: return GLFW_KEY_B;
		case 0x0C: return GLFW_KEY_Q;
		case 0x0D: return GLFW_KEY_W;
		case 0x0E: return GLFW_KEY_E;
		case 0x0F: return GLFW_KEY_R;
		case 0x10: return GLFW_KEY_Y;
		case 0x11: return GLFW_KEY_T;
		case 0x12: return GLFW_KEY_1;
		case 0x13: return GLFW_KEY_2;
		case 0x14: return GLFW_KEY_3;
		case 0x15: return GLFW_KEY_4;
		case 0x16: return GLFW_KEY_6;
		case 0x17: return GLFW_KEY_5;
		case 0x18: return GLFW_KEY_EQUAL;
		case 0x19: return GLFW_KEY_9;
		case 0x1A: return GLFW_KEY_7;
		case 0x1B: return GLFW_KEY_MINUS;
		case 0x1C: return GLFW_KEY_8;
		case 0x1D: return GLFW_KEY_0;
		case 0x1E: return GLFW_KEY_RIGHT_BRACKET;
		case 0x1F: return GLFW_KEY_O;
		case 0x20: return GLFW_KEY_U;
		case 0x21: return GLFW_KEY_LEFT_BRACKET;
		case 0x22: return GLFW_KEY_I;
		case 0x23: return GLFW_KEY_P;
		case 0x24: return GLFW_KEY_ENTER;
		case 0x25: return GLFW_KEY_L;
		case 0x26: return GLFW_KEY_J;
		case 0x27: return GLFW_KEY_APOSTROPHE;
		case 0x28: return GLFW_KEY_K;
		case 0x29: return GLFW_KEY_SEMICOLON;
		case 0x2A: return GLFW_KEY_BACKSLASH;
		case 0x2B: return GLFW_KEY_COMMA;
		case 0x2C: return GLFW_KEY_SLASH;
		case 0x2D: return GLFW_KEY_N;
		case 0x2E: return GLFW_KEY_M;
		case 0x2F: return GLFW_KEY_PERIOD;
		case 0x30: return GLFW_KEY_TAB;
		case 0x31: return GLFW_KEY_SPACE;
		case 0x32: return GLFW_KEY_GRAVE_ACCENT;
		case 0x33: return GLFW_KEY_BACKSPACE;
		case 0x35: return GLFW_KEY_ESCAPE;
		case 0x36: return GLFW_KEY_RIGHT_SUPER;
		case 0x37: return GLFW_KEY_LEFT_SUPER;
		case 0x38: return GLFW_KEY_LEFT_SHIFT;
		case 0x39: return GLFW_KEY_CAPS_LOCK;
		case 0x3A: return GLFW_KEY_LEFT_ALT;
		case 0x3B: return GLFW_KEY_LEFT_CONTROL;
		case 0x3C: return GLFW_KEY_RIGHT_SHIFT;
		case 0x3D: return GLFW_KEY_RIGHT_ALT;
		case 0x3E: return GLFW_KEY_RIGHT_CONTROL;
		case 0x43: return GLFW_KEY_KP_MULTIPLY;
		case 0x45: return GLFW_KEY_KP_ADD;
		case 0x4B: return GLFW_KEY_KP_DIVIDE;
		case 0x4C: return GLFW_KEY_KP_ENTER;
		case 0x4E: return GLFW_KEY_KP_SUBTRACT;
		case 0x52: return GLFW_KEY_KP_0;
		case 0x53: return GLFW_KEY_KP_1;
		case 0x54: return GLFW_KEY_KP_2;
		case 0x55: return GLFW_KEY_KP_3;
		case 0x56: return GLFW_KEY_KP_4;
		case 0x57: return GLFW_KEY_KP_5;
		case 0x58: return GLFW_KEY_KP_6;
		case 0x59: return GLFW_KEY_KP_7;
		case 0x5B: return GLFW_KEY_KP_8;
		case 0x5C: return GLFW_KEY_KP_9;
		case 0x60: return GLFW_KEY_F5;
		case 0x61: return GLFW_KEY_F6;
		case 0x62: return GLFW_KEY_F7;
		case 0x63: return GLFW_KEY_F3;
		case 0x64: return GLFW_KEY_F8;
		case 0x65: return GLFW_KEY_F9;
		case 0x67: return GLFW_KEY_F11;
		case 0x69: return GLFW_KEY_F13;
		case 0x6A: return GLFW_KEY_F16;
		case 0x6B: return GLFW_KEY_F14;
		case 0x6D: return GLFW_KEY_F10;
		case 0x6F: return GLFW_KEY_F12;
		case 0x71: return GLFW_KEY_F15;
		case 0x72: return GLFW_KEY_INSERT;
		case 0x73: return GLFW_KEY_HOME;
		case 0x74: return GLFW_KEY_PAGE_UP;
		case 0x75: return GLFW_KEY_DELETE;
		case 0x76: return GLFW_KEY_F4;
		case 0x77: return GLFW_KEY_END;
		case 0x78: return GLFW_KEY_F2;
		case 0x79: return GLFW_KEY_PAGE_DOWN;
		case 0x7A: return GLFW_KEY_F1;
		case 0x7B: return GLFW_KEY_LEFT;
		case 0x7C: return GLFW_KEY_RIGHT;
		case 0x7D: return GLFW_KEY_DOWN;
		case 0x7E: return GLFW_KEY_UP;
		default: break;
	}
	if (characters && [characters length] > 0) {
		unichar c = [[characters uppercaseString] characterAtIndex:0];
		if (c >= 32 && c < 128)
			return static_cast<int>(c);
	}
	return GLFW_KEY_UNKNOWN;
}


int glfwKeyFromVst(Steinberg::char16 key, Steinberg::int16 keyCode) {
	switch (keyCode) {
		case Steinberg::KEY_BACK: return GLFW_KEY_BACKSPACE;
		case Steinberg::KEY_TAB: return GLFW_KEY_TAB;
		case Steinberg::KEY_RETURN: return GLFW_KEY_ENTER;
		case Steinberg::KEY_ESCAPE: return GLFW_KEY_ESCAPE;
		case Steinberg::KEY_SPACE: return GLFW_KEY_SPACE;
		case Steinberg::KEY_END: return GLFW_KEY_END;
		case Steinberg::KEY_HOME: return GLFW_KEY_HOME;
		case Steinberg::KEY_LEFT: return GLFW_KEY_LEFT;
		case Steinberg::KEY_UP: return GLFW_KEY_UP;
		case Steinberg::KEY_RIGHT: return GLFW_KEY_RIGHT;
		case Steinberg::KEY_DOWN: return GLFW_KEY_DOWN;
		case Steinberg::KEY_PAGEUP: return GLFW_KEY_PAGE_UP;
		case Steinberg::KEY_PAGEDOWN: return GLFW_KEY_PAGE_DOWN;
		case Steinberg::KEY_INSERT: return GLFW_KEY_INSERT;
		case Steinberg::KEY_DELETE: return GLFW_KEY_DELETE;
		case Steinberg::KEY_F1: return GLFW_KEY_F1;
		case Steinberg::KEY_F2: return GLFW_KEY_F2;
		case Steinberg::KEY_F3: return GLFW_KEY_F3;
		case Steinberg::KEY_F4: return GLFW_KEY_F4;
		case Steinberg::KEY_F5: return GLFW_KEY_F5;
		case Steinberg::KEY_F6: return GLFW_KEY_F6;
		case Steinberg::KEY_F7: return GLFW_KEY_F7;
		case Steinberg::KEY_F8: return GLFW_KEY_F8;
		case Steinberg::KEY_F9: return GLFW_KEY_F9;
		case Steinberg::KEY_F10: return GLFW_KEY_F10;
		case Steinberg::KEY_F11: return GLFW_KEY_F11;
		case Steinberg::KEY_F12: return GLFW_KEY_F12;
		default: break;
	}
	if (key >= 32 && key < 128) {
		if (key >= 'a' && key <= 'z')
			return key - 'a' + 'A';
		return key;
	}
	return GLFW_KEY_UNKNOWN;
}

int glfwModsFromVst(Steinberg::int16 modifiers) {
	int mods = 0;
	if (modifiers & Steinberg::kShiftKey)
		mods |= GLFW_MOD_SHIFT;
	if (modifiers & Steinberg::kAlternateKey)
		mods |= GLFW_MOD_ALT;
	if (modifiers & Steinberg::kCommandKey)
		mods |= GLFW_MOD_SUPER;
	if (modifiers & Steinberg::kControlKey)
		mods |= GLFW_MOD_CONTROL;
	return mods;
}


uint8_t clampByte(float v) {
	return static_cast<uint8_t>(std::clamp(v, 0.f, 255.f));
}

float displayScaleForView(NSView* view) {
	CGFloat scale = 0.0;
	if (view && view.window)
		scale = view.window.backingScaleFactor;
	else if (NSApp && NSApp.mainWindow)
		scale = NSApp.mainWindow.backingScaleFactor;
	else if ([NSScreen mainScreen])
		scale = [NSScreen mainScreen].backingScaleFactor;
	if (scale <= 0.0)
		scale = 1.0;
	return std::clamp(static_cast<float>(scale), 1.f, ipc::kEditorMaxScale);
}

} // namespace
} // namespace rackvst3

namespace rackvst3 {
class ProxyEditorView;
}

using namespace rackvst3;

@interface RackProxyView : NSView
@property (nonatomic, assign) rackvst3::ProxyEditorView* proxyView;
@end

namespace rackvst3 {

class ProxyEditorView : public Steinberg::IPlugView {
public:
	ProxyEditorView(ProxyEditorHost* host, int width, int height)
		: host_(host), rect_(0, 0, std::max(1, width), std::max(1, height)) {
		if (host_) {
			host_->proxyEditorAddRef();
			Steinberg::ViewRect size = rect_;
			checkSizeConstraint(&size);
			rect_ = size;
			host_->proxyEditorViewOpened(this);
		}
	}

	~ProxyEditorView() {
		detachView();
		if (host_) {
			host_->proxyEditorViewClosed(this);
			host_->proxyEditorRelease();
			host_ = nullptr;
		}
	}

	Steinberg::tresult PLUGIN_API queryInterface(const Steinberg::TUID iid, void** obj) override {
		if (!obj)
			return Steinberg::kInvalidArgument;
		if (Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::IPlugView::iid) ||
		    Steinberg::FUnknownPrivate::iidEqual(iid, Steinberg::FUnknown::iid)) {
			*obj = static_cast<Steinberg::IPlugView*>(this);
			addRef();
			return Steinberg::kResultOk;
		}
		*obj = nullptr;
		return Steinberg::kNoInterface;
	}

	Steinberg::uint32 PLUGIN_API addRef() override {
		return ++refCount_;
	}

	Steinberg::uint32 PLUGIN_API release() override {
		Steinberg::uint32 count = --refCount_;
		if (count == 0)
			delete this;
		return count;
	}

	Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) override {
		if (!type)
			return Steinberg::kResultFalse;
		return std::strcmp(type, Steinberg::kPlatformTypeNSView) == 0 ? Steinberg::kResultTrue : Steinberg::kResultFalse;
	}

	Steinberg::tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) override {
		if (!host_ || !parent || !type || std::strcmp(type, Steinberg::kPlatformTypeNSView) != 0)
			return Steinberg::kResultFalse;
		if (![NSThread isMainThread])
			return Steinberg::kResultFalse;
		detachView();
		NSView* parentView = (__bridge NSView*) parent;
		RackProxyView* view = [[RackProxyView alloc] initWithFrame:NSMakeRect(0, 0, rect_.getWidth(), rect_.getHeight())];
		view.proxyView = this;
		view.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
		[parentView addSubview:view];
		if (parentView.window)
			parentView.window.acceptsMouseMovedEvents = YES;
		view_ = view;
		attached_ = true;
		timer_ = [NSTimer scheduledTimerWithTimeInterval:1.0 / 60.0
		                                          target:view
		                                        selector:@selector(onTimer:)
		                                        userInfo:nil
		                                         repeats:YES];
		[[NSRunLoop mainRunLoop] addTimer:timer_ forMode:NSRunLoopCommonModes];
		if (host_)
			host_->proxyEditorOpened(rect_.getWidth(), rect_.getHeight(), displayScaleForView(view));
		[view setNeedsDisplay:YES];
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API removed() override {
		detachView();
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API onWheel(float distance) override {
		(void) distance;
		return Steinberg::kResultFalse;
	}

	Steinberg::tresult PLUGIN_API onKeyDown(Steinberg::char16 key, Steinberg::int16 keyCode, Steinberg::int16 modifiers) override {
		if (![NSThread isMainThread])
			return Steinberg::kResultFalse;
		ipc::EditorInputRequest request;
		request.type = ipc::kEditorInputKeyDown;
		request.keyCode = static_cast<uint32_t>(glfwKeyFromVst(key, keyCode));
		request.codepoint = key;
		request.mods = glfwModsFromVst(modifiers);
		return sendInput(request);
	}

	Steinberg::tresult PLUGIN_API onKeyUp(Steinberg::char16 key, Steinberg::int16 keyCode, Steinberg::int16 modifiers) override {
		if (![NSThread isMainThread])
			return Steinberg::kResultFalse;
		ipc::EditorInputRequest request;
		request.type = ipc::kEditorInputKeyUp;
		request.keyCode = static_cast<uint32_t>(glfwKeyFromVst(key, keyCode));
		request.codepoint = key;
		request.mods = glfwModsFromVst(modifiers);
		return sendInput(request);
	}

	Steinberg::tresult PLUGIN_API getSize(Steinberg::ViewRect* size) override {
		if (!size)
			return Steinberg::kInvalidArgument;
		std::lock_guard<std::mutex> lock(rectMutex_);
		*size = rect_;
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API onSize(Steinberg::ViewRect* newSize) override {
		if (!newSize)
			return Steinberg::kInvalidArgument;
		if (![NSThread isMainThread]) {
			const Steinberg::ViewRect copy = *newSize;
			addRef();
			dispatch_async(dispatch_get_main_queue(), ^{
				Steinberg::ViewRect sizeCopy = copy;
				this->onSize(&sizeCopy);
				this->release();
			});
			return Steinberg::kResultOk;
		}
		{
			std::lock_guard<std::mutex> lock(rectMutex_);
			rect_ = *newSize;
		}
		if (view_)
			view_.frame = NSMakeRect(0, 0, rect_.getWidth(), rect_.getHeight());
		if (host_)
			host_->proxyEditorResized(rect_.getWidth(), rect_.getHeight(), displayScaleForView(view_));
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API onFocus(Steinberg::TBool state) override {
		(void) state;
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API setFrame(Steinberg::IPlugFrame* frame) override {
		frame_ = frame;
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API canResize() override {
		return Steinberg::kResultTrue;
	}

	Steinberg::tresult PLUGIN_API checkSizeConstraint(Steinberg::ViewRect* rect) override {
		if (!rect)
			return Steinberg::kInvalidArgument;
		const int minW = 640;
		const int minH = 480;
		if (rect->getWidth() < minW)
			rect->right = rect->left + minW;
		if (rect->getHeight() < minH)
			rect->bottom = rect->top + minH;
		return Steinberg::kResultOk;
	}

	void detachView() {
		if (timer_) {
			[timer_ invalidate];
			timer_ = nil;
		}
		if (view_) {
			view_.proxyView = nullptr;
			[view_ removeFromSuperview];
			view_ = nil;
		}
		if (attached_) {
			attached_ = false;
			if (host_)
				host_->proxyEditorClosed();
		}
	}

	void handleMouse(NSEvent* event, int button, int action) {
		if (![NSThread isMainThread] || !view_ || !host_)
			return;
		NSPoint p = [view_ convertPoint:[event locationInWindow] fromView:nil];
		ipc::EditorInputRequest request;
		request.type = ipc::kEditorInputMouseButton;
		request.x = static_cast<float>(p.x);
		request.y = static_cast<float>(p.y);
		request.button = button;
		request.action = action;
		request.mods = glfwModsFromEvent(event);
		sendInput(request);
	}

	void handleMouseMove(NSEvent* event) {
		if (![NSThread isMainThread] || !view_ || !host_)
			return;
		NSPoint p = [view_ convertPoint:[event locationInWindow] fromView:nil];
		ipc::EditorInputRequest request;
		request.type = ipc::kEditorInputMouseMove;
		request.x = static_cast<float>(p.x);
		request.y = static_cast<float>(p.y);
		request.mods = glfwModsFromEvent(event);
		sendInput(request);
	}

	void handleLeave() {
		ipc::EditorInputRequest request;
		request.type = ipc::kEditorInputLeave;
		sendInput(request);
	}

	void handleScroll(NSEvent* event) {
		if (![NSThread isMainThread] || !view_ || !host_)
			return;
		NSPoint p = [view_ convertPoint:[event locationInWindow] fromView:nil];
		ipc::EditorInputRequest request;
		request.type = ipc::kEditorInputScroll;
		request.x = static_cast<float>(p.x);
		request.y = static_cast<float>(p.y);
		request.dx = static_cast<float>([event scrollingDeltaX] * 10.0);
		request.dy = static_cast<float>([event scrollingDeltaY] * 10.0);
		request.mods = glfwModsFromEvent(event);
		sendInput(request);
	}

	void handleKey(NSEvent* event, bool down) {
		if (![NSThread isMainThread] || !view_ || !host_)
			return;
		ipc::EditorInputRequest request;
		request.type = down ? ipc::kEditorInputKeyDown : ipc::kEditorInputKeyUp;
		request.keyCode = static_cast<uint32_t>(glfwKeyFromMacKeyCode([event keyCode], [event charactersIgnoringModifiers]));
		request.mods = glfwModsFromEvent(event);
		if (down) {
			request.action = [event isARepeat] ? 2 : 1;
			NSString* chars = [event characters];
			if ([chars length] > 0)
				request.codepoint = [chars characterAtIndex:0];
		}
		sendInput(request);
	}

	void displayScaleChanged() {
		if (!host_ || !view_ || !attached_)
			return;
		host_->proxyEditorResized(rect_.getWidth(), rect_.getHeight(), displayScaleForView(view_));
	}

	void drawInView(NSView* view) {
		NSRect bounds = view.bounds;
		CGContextRef ctx = [[NSGraphicsContext currentContext] CGContext];
		if (!ctx)
			return;
		if (!host_) {
			CGContextSetRGBFillColor(ctx, 0.08, 0.08, 0.10, 1.0);
			CGContextFillRect(ctx, bounds);
			drawMessage(view, @"Rack editor unavailable");
			return;
		}
		bool alive = host_->proxyAlive();
		bool restarting = host_->proxyIsRestarting();
		ipc::SharedMapping* shm = host_->proxyShm();
		ipc::ShmHeader* header = (shm && shm->valid()) ? shm->header() : nullptr;
		if (header && static_cast<const void*>(shm->base) != lastShmBase_) {
			// New helper process/mapping after a restart: discard the old cache.
			lastShmBase_ = static_cast<const void*>(shm->base);
			lastEditorSeq_ = 0;
			haveFrame_ = false;
			framePixels_.clear();
		}
		if (alive && header && !restarting) {
			uint32_t seq = header->editorSeq.load(std::memory_order_acquire);
			if (!(seq & 1u) && (!haveFrame_ || seq != lastEditorSeq_)) {
				uint32_t format = header->editorFormat.load(std::memory_order_acquire);
				uint32_t w = header->editorWidth.load(std::memory_order_acquire);
				uint32_t h = header->editorHeight.load(std::memory_order_acquire);
				if (format == 1u && w > 0 && h > 0 &&
				    w <= ipc::kEditorMaxPixelWidth && h <= ipc::kEditorMaxPixelHeight &&
				    static_cast<uint64_t>(w) * h <= static_cast<uint64_t>(ipc::kEditorMaxPixelWidth) * ipc::kEditorMaxPixelHeight) {
					size_t bytes = static_cast<size_t>(w) * h * 4u;
					if (framePixels_.size() != bytes)
						framePixels_.resize(bytes);
					std::memcpy(framePixels_.data(), shm->editorPixels(), bytes);
					uint32_t seq2 = header->editorSeq.load(std::memory_order_acquire);
					if (seq == seq2) {
						frameWidth_ = static_cast<int>(w);
						frameHeight_ = static_cast<int>(h);
						lastEditorSeq_ = seq;
						haveFrame_ = true;
					}
				}
			}
		}
		// Keep showing the last complete frame while a new one is being
		// written or the helper is restarting: never flash a placeholder/black.
		if (!haveFrame_) {
			CGContextSetRGBFillColor(ctx, 0.08, 0.08, 0.10, 1.0);
			CGContextFillRect(ctx, bounds);
			if (!alive)
				drawMessage(view, restarting ? @"Rack helper process restarted. Restoring patch and editor..." : @"Rack helper process stopped. Waiting to recover...");
			else if (!header)
				drawMessage(view, @"Rack helper process not ready");
			else
				drawMessage(view, @"Waiting for Rack editor frame...");
			return;
		}
		CGDataProviderRef provider = CGDataProviderCreateWithData(
		    nullptr, framePixels_.data(), framePixels_.size(), nullptr);
		if (!provider)
			return;
		CGColorSpaceRef colorSpace = CGColorSpaceCreateDeviceRGB();
		CGImageRef image = CGImageCreate(static_cast<size_t>(frameWidth_), static_cast<size_t>(frameHeight_), 8, 32,
		                                 static_cast<size_t>(frameWidth_) * 4, colorSpace,
		                                 kCGImageAlphaNoneSkipLast | kCGBitmapByteOrderDefault,
		                                 provider, nullptr, false, kCGRenderingIntentDefault);
		CGColorSpaceRelease(colorSpace);
		CGDataProviderRelease(provider);
		if (!image)
			return;
		CGFloat bw = bounds.size.width;
		CGFloat bh = bounds.size.height;
		CGFloat scale = std::min(bw / frameWidth_, bh / frameHeight_);
		CGRect dst = CGRectMake((bw - frameWidth_ * scale) * 0.5, (bh - frameHeight_ * scale) * 0.5,
		                        frameWidth_ * scale, frameHeight_ * scale);
		CGContextSaveGState(ctx);
		// NSView is flipped (top-left origin); flip image vertical axis.
		CGContextTranslateCTM(ctx, 0, bounds.size.height);
		CGContextScaleCTM(ctx, 1, -1);
		CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
		CGContextDrawImage(ctx, dst, image);
		CGContextRestoreGState(ctx);
		CGImageRelease(image);
		if (restarting)
			drawMessage(view, @"Recovering Rack helper...");
	}

private:
	void drawMessage(NSView* view, NSString* message) {
		NSDictionary* attrs = @{
			NSFontAttributeName : [NSFont systemFontOfSize:16.0],
			NSForegroundColorAttributeName : [NSColor colorWithCalibratedWhite:0.9 alpha:1.0]
		};
		NSSize size = [message sizeWithAttributes:attrs];
		NSRect bounds = view.bounds;
		NSRect textRect = NSMakeRect(std::max(12.0, (bounds.size.width - size.width) * 0.5),
		                             std::max(12.0, (bounds.size.height - size.height) * 0.5),
		                             std::min(size.width, bounds.size.width - 24.0), size.height + 4.0);
		[message drawInRect:textRect withAttributes:attrs];
	}

	Steinberg::tresult sendInput(const ipc::EditorInputRequest& request) {
		if (!host_)
			return Steinberg::kResultFalse;
		return host_->proxySendEditorInput(request) ? Steinberg::kResultTrue : Steinberg::kResultFalse;
	}

public:
	friend void detachProxyEditorView(Steinberg::IPlugView* view);
	friend void requestProxyEditorViewSize(Steinberg::IPlugView* view, int width, int height);

private:
	std::atomic<Steinberg::uint32> refCount_{1};
	std::mutex rectMutex_;
	ProxyEditorHost* host_ = nullptr;
	Steinberg::IPlugFrame* frame_ = nullptr;
	Steinberg::ViewRect rect_{0, 0, 1024, 720};
	RackProxyView* view_ = nil;
	NSTimer* timer_ = nil;
	bool attached_ = false;
	std::vector<uint8_t> framePixels_;
	int frameWidth_ = 0;
	int frameHeight_ = 0;
	uint32_t lastEditorSeq_ = 0;
	const void* lastShmBase_ = nullptr;
	bool haveFrame_ = false;
	float backgroundColor_[4] = {};
};

} // namespace rackvst3

@implementation RackProxyView

- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstResponder { return YES; }
- (BOOL)becomeFirstResponder { return YES; }

- (void)updateTrackingAreas {
	[super updateTrackingAreas];
	for (NSTrackingArea* area in [self trackingAreas])
		[self removeTrackingArea:area];
	NSTrackingAreaOptions options = NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
	                                NSTrackingActiveInKeyWindow | NSTrackingInVisibleRect;
	NSTrackingArea* area = [[NSTrackingArea alloc] initWithRect:self.bounds options:options owner:self userInfo:nil];
	[self addTrackingArea:area];
}

- (void)viewDidMoveToWindow {
	[super viewDidMoveToWindow];
	if (self.window)
		self.window.acceptsMouseMovedEvents = YES;
}

- (void)viewDidChangeBackingProperties {
	[super viewDidChangeBackingProperties];
	if (self.proxyView)
		self.proxyView->displayScaleChanged();
}

- (void)drawRect:(NSRect)dirtyRect {
	(void) dirtyRect;
	if (self.proxyView)
		self.proxyView->drawInView(self);
}

- (void)onTimer:(NSTimer*)timer {
	(void) timer;
	[self setNeedsDisplay:YES];
}

- (void)mouseMoved:(NSEvent*)event {
	if (self.proxyView)
		self.proxyView->handleMouseMove(event);
}

- (void)mouseDragged:(NSEvent*)event {
	if (self.proxyView)
		self.proxyView->handleMouseMove(event);
}

- (void)mouseEntered:(NSEvent*)event {
	if (self.proxyView)
		self.proxyView->handleMouseMove(event);
}

- (void)mouseExited:(NSEvent*)event {
	(void) event;
	if (self.proxyView)
		self.proxyView->handleLeave();
}

- (void)mouseDown:(NSEvent*)event {
	[self.window makeFirstResponder:self];
	if (self.proxyView)
		self.proxyView->handleMouse(event, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS);
}

- (void)mouseUp:(NSEvent*)event {
	if (self.proxyView)
		self.proxyView->handleMouse(event, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE);
}

- (void)rightMouseDown:(NSEvent*)event {
	[self.window makeFirstResponder:self];
	if (self.proxyView)
		self.proxyView->handleMouse(event, GLFW_MOUSE_BUTTON_RIGHT, GLFW_PRESS);
}

- (void)rightMouseUp:(NSEvent*)event {
	if (self.proxyView)
		self.proxyView->handleMouse(event, GLFW_MOUSE_BUTTON_RIGHT, GLFW_RELEASE);
}

- (void)otherMouseDown:(NSEvent*)event {
	if (self.proxyView)
		self.proxyView->handleMouse(event, GLFW_MOUSE_BUTTON_MIDDLE, GLFW_PRESS);
}

- (void)otherMouseUp:(NSEvent*)event {
	if (self.proxyView)
		self.proxyView->handleMouse(event, GLFW_MOUSE_BUTTON_MIDDLE, GLFW_RELEASE);
}

- (void)scrollWheel:(NSEvent*)event {
	if (self.proxyView)
		self.proxyView->handleScroll(event);
}

- (void)keyDown:(NSEvent*)event {
	if (self.proxyView)
		self.proxyView->handleKey(event, true);
}

- (void)keyUp:(NSEvent*)event {
	if (self.proxyView)
		self.proxyView->handleKey(event, false);
}

@end

namespace rackvst3 {

Steinberg::IPlugView* createProxyEditorView(ProxyEditorHost* host, int initialWidth, int initialHeight) {
	if (!host)
		return nullptr;
	return new ProxyEditorView(host, initialWidth, initialHeight);
}

void detachProxyEditorView(Steinberg::IPlugView* view) {
	if (!view)
		return;
	ProxyEditorView* proxyView = static_cast<ProxyEditorView*>(view);
	if (![NSThread isMainThread]) {
		dispatch_sync(dispatch_get_main_queue(), ^{
			proxyView->detachView();
		});
		return;
	}
	proxyView->detachView();
}

void requestProxyEditorViewSize(Steinberg::IPlugView* view, int width, int height) {
	if (!view || width <= 0 || height <= 0)
		return;
	ProxyEditorView* proxyView = static_cast<ProxyEditorView*>(view);
	if (![NSThread isMainThread]) {
		proxyView->addRef();
		dispatch_async(dispatch_get_main_queue(), ^{
			Steinberg::ViewRect rect(0, 0, width, height);
			proxyView->checkSizeConstraint(&rect);
			if (proxyView->frame_) {
				if (proxyView->frame_->resizeView(proxyView, &rect) == Steinberg::kResultOk) {
					proxyView->onSize(&rect);
					proxyView->release();
					return;
				}
			}
			proxyView->onSize(&rect);
			proxyView->release();
		});
		return;
	}
	Steinberg::ViewRect rect(0, 0, width, height);
	proxyView->checkSizeConstraint(&rect);
	if (proxyView->frame_ && proxyView->frame_->resizeView(view, &rect) == Steinberg::kResultOk) {
		proxyView->onSize(&rect);
		return;
	}
	proxyView->onSize(&rect);
}

} // namespace rackvst3
