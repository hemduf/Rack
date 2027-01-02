#include "editor.h"
#include "instance.h"
#include "runtime.h"

#if defined(__APPLE__)

// Rack's Window.hpp pulls in GLEW before the system OpenGL headers; keep this
// include first to avoid gltypes.h being seen before glew.h.
#include <window/Window.hpp>
#include <app/Scene.hpp>
#include <app/Document.hpp>
#include <app/McpServer.hpp>
#include <context.hpp>
#include <engine/Engine.hpp>
#include <keyboard.hpp>
#include <settings.hpp>
#include <system.hpp>
#include <widget/event.hpp>

#import <Cocoa/Cocoa.h>
#import <OpenGL/OpenGL.h>
#import <dispatch/dispatch.h>

#include <pluginterfaces/base/keycodes.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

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

} // namespace
} // namespace rackvst3

using namespace rackvst3;

namespace rackvst3 {
class RackEditorView;
} // namespace rackvst3

class MacEditorBackend;

@interface RackEditorOpenGLView : NSOpenGLView
@property (nonatomic, assign) MacEditorBackend* rackBackend;
@end

/** Persistent per-instance editor backend.
 *
 * Window, NSOpenGLView, OpenGL context and the Window font cache are kept
 * alive across editor close/reopen and destroyed when the RackInstance shuts
 * down (on the main thread). Only the timer/subview attachment changes when
 * the host closes/recreates the editor view.
 */
class MacEditorBackend : public rack::window::Window::Backend {
public:
	MacEditorBackend(EditorHost* host, Steinberg::IPlugView* plugView)
		: host_(host), plugView_(plugView) {}

	~MacEditorBackend() override {
		destroy();
	}

	bool attachView(RackEditorView* view, EditorHost* host, void* parent,
	                const Steinberg::ViewRect& rect, Steinberg::IPlugFrame* frame) {
		if (!view || !host || !parent)
			return false;
		host_ = host;
		owner_ = host->editorInstance();
		currentView_ = view;
		plugView_ = static_cast<void*>(view);
		plugFrame_ = frame;
		rect_ = rect;
		if (rect_.getWidth() <= 0 || rect_.getHeight() <= 0)
			rect_ = Steinberg::ViewRect(0, 0, 1024, 720);

		if (!view_) {
			NSOpenGLPixelFormatAttribute attrs[] = {
				NSOpenGLPFAOpenGLProfile, NSOpenGLProfileVersionLegacy,
				NSOpenGLPFAColorSize, 24,
				NSOpenGLPFAAlphaSize, 8,
				NSOpenGLPFADepthSize, 24,
				NSOpenGLPFADoubleBuffer,
				NSOpenGLPFAAccelerated,
				0
			};
			NSOpenGLPixelFormat* pixelFormat = [[NSOpenGLPixelFormat alloc] initWithAttributes:attrs];
			if (!pixelFormat)
				return false;
			NSRect frame = NSMakeRect(0, 0, rect_.getWidth(), rect_.getHeight());
			view_ = [[RackEditorOpenGLView alloc] initWithFrame:frame pixelFormat:pixelFormat];
			if (!view_)
				return false;
			view_.wantsBestResolutionOpenGLSurface = YES;
		}
		view_.rackBackend = this;
		[view_ setFrameSize:NSMakeSize(std::max(1, rect_.getWidth()), std::max(1, rect_.getHeight()))];

		NSView* parentView = (__bridge NSView*) parent;
		if (view_.superview != parentView) {
			[view_ removeFromSuperview];
			[parentView addSubview:view_];
		}
		[parentView.window setAcceptsMouseMovedEvents:YES];

		// Creating the persistent Window loads fonts/SVGs (global Rack caches).
		// Serialize with off-main state tasks that run inline when no editor
		// is attached yet, then mark the editor attached so future state tasks
		// are marshaled to the main thread.
		bool windowReady = false;
		{
			std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
			windowReady = ensureWindow();
			if (windowReady)
				Runtime::get().editorAttached();
		}
		if (!windowReady) {
			detachView(view);
			return false;
		}
		// The editor drives Scene/Document/MCP UI stepping; resume MCP only
		// while a UI pump is attached.
		if (RackInstance* instance = owner_) {
			if (instance->context() && instance->context()->scene && instance->context()->scene->getDocument()) {
				ContextGuard mcpGuard(instance->context());
				if (rack::app::doc::McpServer* mcp = instance->context()->scene->getDocument()->mcpServer())
					mcp->setUiActive(true);
			}
		}
		attached_ = true;

		if (timer_) {
			[timer_ invalidate];
			timer_ = nil;
		}
		timer_ = [NSTimer scheduledTimerWithTimeInterval:1.0 / 60.0
		                                          target:view_
		                                        selector:@selector(onTimer:)
		                                        userInfo:nil
		                                         repeats:YES];
		[[NSRunLoop mainRunLoop] addTimer:timer_ forMode:NSRunLoopCommonModes];
		tick(false);
		return true;
	}

	/** Detaches the host view but keeps the Window/OpenGL context/fonts alive. */
	void detachView(RackEditorView* view) {
		if (view && currentView_ && view != currentView_)
			return;
		if (timer_) {
			[timer_ invalidate];
			timer_ = nil;
		}
		if (view_) {
			view_.rackBackend = nullptr;
			[view_ removeFromSuperview];
		}
		bool wasAttached = attached_;
		attached_ = false;
		if (wasAttached) {
			if (RackInstance* instance = owner_) {
				if (instance->context() && instance->context()->scene && instance->context()->scene->getDocument()) {
					ContextGuard mcpGuard(instance->context());
					if (rack::app::doc::McpServer* mcp = instance->context()->scene->getDocument()->mcpServer())
						mcp->setUiActive(false);
				}
			}
			std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
			Runtime::get().editorDetached();
		}
		rendering_ = false;
		currentView_ = nullptr;
		plugView_ = nullptr;
	}

	void destroy() {
		detachView(nullptr);
		if (cursorLocked_) {
			cursorLocked_ = false;
			[NSCursor unhide];
		}
		destroyWindow();
		if (view_) {
			view_.rackBackend = nullptr;
			[view_ removeFromSuperview];
			view_ = nil;
		}
		currentView_ = nullptr;
		plugView_ = nullptr;
		host_ = nullptr;
		owner_ = nullptr;
		attached_ = false;
	}

	RackEditorView* currentView() const { return currentView_; }

	void setPlugFrame(Steinberg::IPlugFrame* frame) {
		plugFrame_ = frame;
	}

	void applyViewRect(const Steinberg::ViewRect& rect) {
		rect_ = rect;
		if (view_)
			[view_ setFrameSize:NSMakeSize(std::max(1, rect_.getWidth()), std::max(1, rect_.getHeight()))];
	}

	void tick(bool fromDrawRect = false) {
		if (![NSThread isMainThread])
			return;
		if (!attached_ || !view_ || !currentView_ || rendering_)
			return;
		NSWindow* win = view_.window;
		if (!win || ![win isVisible] || [win isMiniaturized] || view_.hidden || [view_ isHiddenOrHasHiddenAncestor])
			return;
		if (@available(macOS 10.9, *)) {
			if (([win occlusionState] & NSWindowOcclusionStateVisible) == 0)
				return;
		}
		if (view_.bounds.size.width <= 0 || view_.bounds.size.height <= 0)
			return;
		double now = rack::system::getTime();
		// Timer and drawRect can both fire in one AppKit cycle; render at most
		// once per ~120 Hz window to avoid duplicate ticks/render work.
		if (now - lastTickTime_ < 0.008)
			return;
		EditorHost* host = host_;
		if (!host)
			return;
		RackInstance* instance = host->editorInstance();
		if (!instance || !instance->context())
			return;
		rendering_ = true;
		struct RenderingGuard {
			bool& rendering;
			~RenderingGuard() { rendering = false; }
		} renderingGuard{rendering_};
		lastTickTime_ = now;
		// Editor ticks/draws run only on the main thread, so main-thread
		// serialization protects Rack's process-global UI caches (SVG,
		// icon, Blendish/theme, translation tables) between editors and
		// with state/initialize/terminate (which are also marshaled to the
		// main thread by plugin.cpp). Take the per-instance UI lock and Rack
		// context before refreshing parameters so host callbacks/editor
		// refresh see a consistent APP and cannot race an instance UI call.
		// globalUiMutex is intentionally not held while rendering so host
		// parameter/state calls never wait behind a frame.
		std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
		ContextGuard guard(instance->context());
		@autoreleasepool {
			host->editorRefreshParameters();
			Runtime::enforcePluginSettings();
		}
		if (!ensureWindow())
			return;
		makeCurrent();
		window_->step();
		Runtime::enforcePluginSettings();
	}

	void onResize() {
		if (![NSThread isMainThread])
			return;
		if (!view_)
			return;
		NSRect bounds = view_.bounds;
		rect_ = Steinberg::ViewRect(0, 0, std::max(1, (int) std::lround(bounds.size.width)),
		                            std::max(1, (int) std::lround(bounds.size.height)));
		if (host_) {
			if (RackInstance* instance = host_->editorInstance())
				instance->setEditorSize(rect_.getWidth(), rect_.getHeight());
		}
	}

	void handleMouse(NSEvent* event, int button, int action) {
		if (![NSThread isMainThread])
			return;
		EditorHost* host = host_;
		if (!host || !view_ || !attached_ || !currentView_)
			return;
		RackInstance* instance = host->editorInstance();
		if (!instance || !instance->context() || !window_)
			return;
		std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
		@autoreleasepool {
			ContextGuard guard(instance->context());
			makeCurrent();
			rack::math::Vec pos = mousePos(event);
			rack::math::Vec delta = pos.minus(lastMousePos_);
			lastMousePos_ = pos;
			int mods = glfwModsFromEvent(event);
			if (button == GLFW_MOUSE_BUTTON_LEFT && (mods & RACK_MOD_MASK) == GLFW_MOD_CONTROL) {
				button = GLFW_MOUSE_BUTTON_RIGHT;
				mods &= ~GLFW_MOD_CONTROL;
			}
			if (APP && APP->event) {
				APP->event->handleHover(pos, delta);
				APP->event->handleButton(pos, button, action, mods);
			}
			Runtime::enforcePluginSettings();
		}
	}

	void handleMouseMove(NSEvent* event) {
		if (![NSThread isMainThread])
			return;
		EditorHost* host = host_;
		if (!host || !view_ || !attached_ || !currentView_)
			return;
		RackInstance* instance = host->editorInstance();
		if (!instance || !instance->context() || !window_)
			return;
		std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
		@autoreleasepool {
			ContextGuard guard(instance->context());
			makeCurrent();
			rack::math::Vec pos = mousePos(event);
			rack::math::Vec delta = pos.minus(lastMousePos_);
			lastMousePos_ = pos;
			if (APP && APP->event)
				APP->event->handleHover(pos, delta);
		}
	}

	void handleMouseExited() {
		if (![NSThread isMainThread])
			return;
		EditorHost* host = host_;
		if (!host || !view_ || !attached_ || !currentView_)
			return;
		RackInstance* instance = host->editorInstance();
		if (!instance || !instance->context())
			return;
		std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
		ContextGuard guard(instance->context());
		if (APP && APP->event)
			APP->event->handleLeave();
	}

	void handleScroll(NSEvent* event) {
		if (![NSThread isMainThread])
			return;
		EditorHost* host = host_;
		if (!host || !view_ || !attached_ || !currentView_)
			return;
		RackInstance* instance = host->editorInstance();
		if (!instance || !instance->context() || !window_)
			return;
		std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
		@autoreleasepool {
			ContextGuard guard(instance->context());
			makeCurrent();
			rack::math::Vec pos = mousePos(event);
			lastMousePos_ = pos;
			rack::math::Vec scrollDelta([event scrollingDeltaX] * 10.0, [event scrollingDeltaY] * 10.0);
			if (APP && APP->event)
				APP->event->handleScroll(pos, scrollDelta);
		}
	}

	void handleKey(NSEvent* event, bool down) {
		if (![NSThread isMainThread])
			return;
		EditorHost* host = host_;
		if (!host || !view_ || !attached_ || !currentView_)
			return;
		RackInstance* instance = host->editorInstance();
		if (!instance || !instance->context() || !window_)
			return;
		std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
		@autoreleasepool {
			ContextGuard guard(instance->context());
			makeCurrent();
			int mods = glfwModsFromEvent(event);
			int key = glfwKeyFromMacKeyCode([event keyCode], [event charactersIgnoringModifiers]);
			int action = down ? ([event isARepeat] ? GLFW_REPEAT : GLFW_PRESS) : GLFW_RELEASE;
			rack::math::Vec pos = lastMousePos_;
			bool handled = false;
			if (APP && APP->event) {
				handled = APP->event->handleKey(pos, key, 0, action, mods);
				if (!handled && down && !(mods & (GLFW_MOD_CONTROL | GLFW_MOD_SUPER))) {
					NSString* chars = [event characters];
					for (NSUInteger i = 0; i < [chars length]; i++) {
						unichar c = [chars characterAtIndex:i];
						if (c >= 0x20 && c != 0x7f && !(c >= 0xF700 && c <= 0xF8FF))
							APP->event->handleText(pos, c);
					}
				}
				if (!handled && (mods & RACK_MOD_MASK) == 0 && key != GLFW_KEY_UNKNOWN) {
					if (down && ![event isARepeat])
						rack::keyboard::press(key);
					else if (!down)
						rack::keyboard::release(key);
				}
			}
			Runtime::enforcePluginSettings();
		}
	}

	void handleVstKey(Steinberg::char16 keyChar, Steinberg::int16 keyCode, Steinberg::int16 modifiers, bool down) {
		if (![NSThread isMainThread])
			return;
		EditorHost* host = host_;
		if (!host || !view_ || !attached_ || !currentView_)
			return;
		RackInstance* instance = host->editorInstance();
		if (!instance || !instance->context() || !window_)
			return;
		std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
		@autoreleasepool {
			ContextGuard guard(instance->context());
			makeCurrent();
			int key = glfwKeyFromVst(keyChar, keyCode);
			int mods = glfwModsFromVst(modifiers);
			int action = down ? GLFW_PRESS : GLFW_RELEASE;
			if (APP && APP->event) {
				bool handled = APP->event->handleKey(lastMousePos_, key, 0, action, mods);
				if (!handled && down && keyChar >= 0x20 && keyChar != 0x7f &&
				    !(keyChar >= 0xF700 && keyChar <= 0xF8FF) &&
				    !(mods & (GLFW_MOD_CONTROL | GLFW_MOD_SUPER)))
					APP->event->handleText(lastMousePos_, keyChar);
			}
			Runtime::enforcePluginSettings();
		}
	}

	// Window::Backend implementation
	rack::math::Vec getSize() override {
		if (view_) {
			NSRect bounds = view_.bounds;
			return rack::math::Vec(bounds.size.width, bounds.size.height);
		}
		return rack::math::Vec(rect_.getWidth(), rect_.getHeight());
	}

	void setSize(rack::math::Vec size) override {
		if (!view_)
			return;
		Steinberg::ViewRect newRect(rect_.left, rect_.top, rect_.left + (Steinberg::int32) std::lround(size.x),
		                            rect_.top + (Steinberg::int32) std::lround(size.y));
		if (plugFrame_ && plugView_) {
			if (plugFrame_->resizeView(static_cast<Steinberg::IPlugView*>(plugView_), &newRect) == Steinberg::kResultOk) {
				rect_ = newRect;
				if (host_) {
					if (RackInstance* instance = host_->editorInstance())
						instance->setEditorSize(newRect.getWidth(), newRect.getHeight());
				}
				return;
			}
		}
		rect_ = newRect;
		[view_ setFrameSize:NSMakeSize(newRect.getWidth(), newRect.getHeight())];
		if (host_) {
			if (RackInstance* instance = host_->editorInstance())
				instance->setEditorSize(newRect.getWidth(), newRect.getHeight());
		}
	}

	void getFramebufferSize(int* width, int* height) override {
		int w = 1, h = 1;
		if (view_) {
			NSRect backing = [view_ convertRectToBacking:view_.bounds];
			w = std::max(1, (int) std::lround(backing.size.width));
			h = std::max(1, (int) std::lround(backing.size.height));
		}
		if (width)
			*width = w;
		if (height)
			*height = h;
	}

	float getContentScale() override {
		if (view_ && view_.window)
			return static_cast<float>(view_.window.backingScaleFactor);
		return 1.f;
	}

	int getMods() override {
		return glfwModsFromEvent([NSApp currentEvent]) | mods_;
	}

	bool isFullScreen() override { return false; }
	void setFullScreen(bool) override {}

	void cursorLock() override {
		if (cursorLocked_)
			return;
		cursorLocked_ = true;
		[NSCursor hide];
	}

	void cursorUnlock() override {
		if (!cursorLocked_)
			return;
		cursorLocked_ = false;
		[NSCursor unhide];
	}

	bool isCursorLocked() override { return cursorLocked_; }

	std::string getClipboardString() override {
		NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
		NSString* string = [pasteboard stringForType:NSPasteboardTypeString];
		if (!string)
			return "";
		const char* utf8 = [string UTF8String];
		return utf8 ? utf8 : "";
	}

	void setClipboardString(const std::string& str) override {
		NSPasteboard* pasteboard = [NSPasteboard generalPasteboard];
		[pasteboard clearContents];
		NSString* string = [NSString stringWithUTF8String:str.c_str()];
		if (string)
			[pasteboard setString:string forType:NSPasteboardTypeString];
	}

	void swapBuffers() override {
		if (view_ && view_.openGLContext)
			[view_.openGLContext flushBuffer];
	}

	bool isVisible() override {
		if (!attached_ || !view_ || !view_.window || view_.hidden)
			return false;
		if (@available(macOS 10.9, *)) {
			if (([view_.window occlusionState] & NSWindowOcclusionStateVisible) == 0)
				return false;
		}
		return true;
	}

	double getMonitorRefreshRate() override {
		if (view_ && view_.window && view_.window.screen) {
			if (@available(macOS 10.15, *))
				return std::max(1.0, (double) view_.window.screen.maximumFramesPerSecond);
		}
		return 60.0;
	}

	void close() override {
		// The plugin editor must not close the DAW window.
	}

private:
	rack::math::Vec mousePos(NSEvent* event) {
		NSPoint p = [view_ convertPoint:[event locationInWindow] fromView:nil];
		float ratio = 1.f;
		if (window_ && window_->pixelRatio > 0.f && window_->windowRatio > 0.f)
			ratio = window_->windowRatio / window_->pixelRatio;
		return rack::math::Vec(p.x * ratio, p.y * ratio);
	}

	void makeCurrent() {
		if (view_ && view_.openGLContext) {
			if ([NSOpenGLContext currentContext] != view_.openGLContext)
				[view_.openGLContext makeCurrentContext];
		}
	}

	bool ensureWindow() {
		if (!view_)
			return false;
		EditorHost* host = host_;
		if (!host)
			return false;
		RackInstance* instance = host->editorInstance();
		if (!instance || !instance->context())
			return false;
		// Main-thread only (view attach/tick); per-instance lock protects
		// against host state/parameter calls on other threads. Rack global
		// font/SVG caches are serialized by the main thread, not globalUiMutex.
		std::lock_guard<std::recursive_mutex> instanceUi(instance->uiMutex());
		rack::Context* context = instance->context();
		if (window_) {
			if (context->window != window_)
				context->window = window_;
			context_ = context;
			return true;
		}
		ContextGuard guard(context);
		makeCurrent();
		if (!view_.openGLContext)
			return false;
		try {
			window_ = new rack::window::Window(this);
			context_ = context;
			context->window = window_;
		}
		catch (const std::exception& e) {
			WARN("Could not create Rack editor window: %s", e.what());
			window_ = nullptr;
			return false;
		}
		return window_ != nullptr;
	}

	void destroyWindow() {
		if (!window_)
			return;
		RackInstance* instance = owner_;
		if (!instance && host_)
			instance = host_->editorInstance();
		rack::Context* context = instance ? instance->context() : context_;
		if (!context) {
			// The Rack context (and its owned window) is already gone; drop
			// the stale pointer instead of leaking or double-deleting it.
			window_ = nullptr;
			context_ = nullptr;
			return;
		}
		// Main-thread only (destroy dispatches to main in editor_mac.mm).
		// Window destruction touches Rack's global font/panel resource caches;
		// once the last editor detaches, off-main state tasks run inline under
		// globalUiMutex, so take it here to stay exclusive with them.
		std::lock_guard<std::recursive_mutex> uiLock(Runtime::get().globalUiMutex());
		ContextGuard guard(context);
		makeCurrent();
		// Window::~Window() dispatches ContextDestroyEvent so widgets can
		// delete their OpenGL resources; APP->window must stay valid until
		// the destructor has finished.
		rack::window::Window* dying = window_;
		window_ = nullptr;
		delete dying;
		if (APP && APP->window == dying)
			APP->window = nullptr;
		if (context->window == dying)
			context->window = nullptr;
		context_ = nullptr;
	}

	EditorHost* host_ = nullptr;
	RackInstance* owner_ = nullptr;
	void* plugView_ = nullptr;
	Steinberg::IPlugFrame* plugFrame_ = nullptr;
	RackEditorOpenGLView* view_ = nil;
	NSTimer* timer_ = nil;
	rack::window::Window* window_ = nullptr;
	rack::Context* context_ = nullptr;
	RackEditorView* currentView_ = nullptr;
	Steinberg::ViewRect rect_{0, 0, 1024, 720};
	rack::math::Vec lastMousePos_;
	int mods_ = 0;
	bool cursorLocked_ = false;
	bool attached_ = false;
	bool rendering_ = false;
	double lastTickTime_ = 0.0;
};

@implementation RackEditorOpenGLView

- (BOOL)isFlipped {
	return YES;
}

- (BOOL)acceptsFirstResponder {
	return YES;
}

- (BOOL)acceptsFirstMouse:(NSEvent*)event {
	return YES;
}

- (void)prepareOpenGL {
	[super prepareOpenGL];
	GLint swap = 0;
	[[self openGLContext] setValues:&swap forParameter:NSOpenGLContextParameterSwapInterval];
}

- (void)reshape {
	[super reshape];
	if (self.rackBackend)
		self.rackBackend->onResize();
}

- (void)drawRect:(NSRect)dirtyRect {
	if (self.rackBackend)
		self.rackBackend->tick(true);
}

- (void)viewDidMoveToWindow {
	[super viewDidMoveToWindow];
	self.window.acceptsMouseMovedEvents = YES;
	[self updateTrackingAreas];
}

- (void)updateTrackingAreas {
	[super updateTrackingAreas];
	for (NSTrackingArea* area in [self trackingAreas])
		[self removeTrackingArea:area];
	NSTrackingArea* area = [[NSTrackingArea alloc] initWithRect:self.bounds
	                                                    options:(NSTrackingMouseMoved |
	                                                             NSTrackingMouseEnteredAndExited |
	                                                             NSTrackingActiveInKeyWindow |
	                                                             NSTrackingInVisibleRect)
	                                                      owner:self
	                                                   userInfo:nil];
	[self addTrackingArea:area];
}

- (void)onTimer:(NSTimer*)timer {
	if (self.rackBackend)
		self.rackBackend->tick(false);
}

- (void)mouseDown:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouse(event, GLFW_MOUSE_BUTTON_LEFT, GLFW_PRESS);
}

- (void)mouseUp:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouse(event, GLFW_MOUSE_BUTTON_LEFT, GLFW_RELEASE);
}

- (void)mouseDragged:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouseMove(event);
}

- (void)rightMouseDown:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouse(event, GLFW_MOUSE_BUTTON_RIGHT, GLFW_PRESS);
}

- (void)rightMouseUp:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouse(event, GLFW_MOUSE_BUTTON_RIGHT, GLFW_RELEASE);
}

- (void)rightMouseDragged:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouseMove(event);
}

- (void)otherMouseDown:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouse(event, GLFW_MOUSE_BUTTON_MIDDLE, GLFW_PRESS);
}

- (void)otherMouseUp:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouse(event, GLFW_MOUSE_BUTTON_MIDDLE, GLFW_RELEASE);
}

- (void)otherMouseDragged:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouseMove(event);
}

- (void)mouseMoved:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouseMove(event);
}

- (void)mouseExited:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleMouseExited();
}

- (void)scrollWheel:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleScroll(event);
}

- (void)keyDown:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleKey(event, true);
}

- (void)keyUp:(NSEvent*)event {
	if (self.rackBackend)
		self.rackBackend->handleKey(event, false);
}

- (void)flagsChanged:(NSEvent*)event {
	// Modifier state is queried from the current NSEvent when needed.
}

@end

namespace rackvst3 {

class RackEditorView : public Steinberg::IPlugView {
public:
	explicit RackEditorView(EditorHost* host) : host_(host) {
		if (host_) {
			if (RackInstance* instance = host_->editorInstance()) {
				if (instance->hasEditorSize()) {
					int width = std::max(640, instance->editorWidth());
					int height = std::max(480, instance->editorHeight());
					rect_ = Steinberg::ViewRect(0, 0, width, height);
					enforceStoredSize_ = true;
				}
			}
			host_->editorAddRef();
			host_->editorViewOpened(this);
		}
	}

	~RackEditorView() {
		if (backend_) {
			if (![NSThread isMainThread]) {
				RackEditorView* self = this;
				dispatch_sync(dispatch_get_main_queue(), ^{
					self->detachBackend();
				});
			}
			else {
				detachBackend();
			}
		}
		if (host_) {
			host_->editorViewClosed(this);
			host_->editorRelease();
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
		detachBackend();
		RackInstance* instance = host_->editorInstance();
		if (!instance || !instance->context())
			return Steinberg::kResultFalse;
		MacEditorBackend* backend = static_cast<MacEditorBackend*>(instance->editorBackend());
		if (!backend) {
			backend = new MacEditorBackend(host_, this);
			instance->setEditorBackend(backend);
		}
		backend->setPlugFrame(frame_);
		Steinberg::ViewRect initialRect;
		{
			std::lock_guard<std::mutex> lock(rectMutex_);
			initialRect = rect_;
		}
		if (!backend->attachView(this, host_, parent, initialRect, frame_)) {
			if (instance->editorBackend() == backend) {
				instance->setEditorBackend(nullptr);
				backend->destroy();
				delete backend;
			}
			return Steinberg::kResultFalse;
		}
		backend_ = backend;
		// Restore the per-instance window size on the host side when possible.
		if (enforceStoredSize_ && frame_) {
			Steinberg::ViewRect sizeToRestore;
			{
				std::lock_guard<std::mutex> lock(rectMutex_);
				sizeToRestore = rect_;
			}
			frame_->resizeView(this, &sizeToRestore);
			enforceStoredSize_ = false;
		}
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API removed() override {
		if (![NSThread isMainThread])
			return Steinberg::kResultFalse;
		detachBackend();
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API onWheel(float distance) override {
		return Steinberg::kResultFalse;
	}

	Steinberg::tresult PLUGIN_API onKeyDown(Steinberg::char16 key, Steinberg::int16 keyCode, Steinberg::int16 modifiers) override {
		if (![NSThread isMainThread])
			return Steinberg::kResultFalse;
		if (backend_ && backend_->currentView() == this) {
			backend_->handleVstKey(key, keyCode, modifiers, true);
			return Steinberg::kResultTrue;
		}
		return Steinberg::kResultFalse;
	}

	Steinberg::tresult PLUGIN_API onKeyUp(Steinberg::char16 key, Steinberg::int16 keyCode, Steinberg::int16 modifiers) override {
		if (![NSThread isMainThread])
			return Steinberg::kResultFalse;
		if (backend_ && backend_->currentView() == this) {
			backend_->handleVstKey(key, keyCode, modifiers, false);
			return Steinberg::kResultTrue;
		}
		return Steinberg::kResultFalse;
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
		if (backend_ && backend_->currentView() == this)
			backend_->applyViewRect(*newSize);
		if (host_) {
			if (RackInstance* instance = host_->editorInstance())
				instance->setEditorSize(newSize->getWidth(), newSize->getHeight());
		}
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API onFocus(Steinberg::TBool state) override {
		return Steinberg::kResultOk;
	}

	Steinberg::tresult PLUGIN_API setFrame(Steinberg::IPlugFrame* frame) override {
		frame_ = frame;
		if (backend_)
			backend_->setPlugFrame(frame);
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

	void detachBackend() {
		if (backend_) {
			MacEditorBackend* backend = backend_;
			backend_ = nullptr;
			// The backend is persistent for the instance lifetime; only detach
			// this view and keep Window/OpenGL context/fonts cached.
			backend->detachView(this);
		}
	}

	void clearBackendPointer() {
		backend_ = nullptr;
	}

	/** Requests a new view size from the host (used when restoring state). */
	void requestSize(int width, int height) {
		if (width <= 0 || height <= 0)
			return;
		if (![NSThread isMainThread])
			return;
		Steinberg::ViewRect newRect;
		{
			std::lock_guard<std::mutex> lock(rectMutex_);
			newRect = Steinberg::ViewRect(rect_.left, rect_.top, rect_.left + width, rect_.top + height);
		}
		checkSizeConstraint(&newRect);
		if (frame_) {
			if (frame_->resizeView(this, &newRect) == Steinberg::kResultOk) {
				std::lock_guard<std::mutex> lock(rectMutex_);
				rect_ = newRect;
				return;
			}
		}
		onSize(&newRect);
	}

private:
	std::atomic<Steinberg::uint32> refCount_{1};
	std::mutex rectMutex_;
	EditorHost* host_ = nullptr;
	MacEditorBackend* backend_ = nullptr;
	Steinberg::IPlugFrame* frame_ = nullptr;
	Steinberg::ViewRect rect_{0, 0, 1024, 720};
	bool enforceStoredSize_ = false;
};

Steinberg::IPlugView* createEditorView(EditorHost* host) {
	if (!host)
		return nullptr;
	return new RackEditorView(host);
}

void detachEditorView(Steinberg::IPlugView* view) {
	if (!view)
		return;
	// Only our own views are tracked by the plugin; queryInterface would add a reference.
	// Use a static cast through the IPlugView pointer (RackEditorView is the only implementation).
	RackEditorView* rackView = static_cast<RackEditorView*>(view);
	if (![NSThread isMainThread]) {
		// AppKit/OpenGL teardown must happen on the main thread; block until done
		// so terminate() cannot destroy the Rack context while the view still ticks.
		dispatch_sync(dispatch_get_main_queue(), ^{
			rackView->detachBackend();
		});
		return;
	}
	rackView->detachBackend();
}

void requestEditorViewSize(Steinberg::IPlugView* view, int width, int height) {
	if (!view || width <= 0 || height <= 0)
		return;
	RackEditorView* rackView = static_cast<RackEditorView*>(view);
	if (![NSThread isMainThread]) {
		// Host state loads often run on a worker thread. Defer the resize to
		// the main run loop and hold our own reference so a host releasing the
		// view in the meantime cannot leave a dangling pointer.
		rackView->addRef();
		dispatch_async(dispatch_get_main_queue(), ^{
			rackView->requestSize(width, height);
			rackView->release();
		});
		return;
	}
	rackView->requestSize(width, height);
}

void destroyEditorResources(RackInstance* instance) {
	if (!instance)
		return;
	MacEditorBackend* backend = static_cast<MacEditorBackend*>(instance->editorBackend());
	if (!backend)
		return;
	void (^destroyBlock)(void) = ^{
		if (instance->editorBackend() != backend)
			return;
		instance->setEditorBackend(nullptr);
		if (RackEditorView* view = backend->currentView())
			view->clearBackendPointer();
		backend->destroy();
		delete backend;
	};
	if ([NSThread isMainThread]) {
		destroyBlock();
	}
	else {
		dispatch_sync(dispatch_get_main_queue(), destroyBlock);
	}
}

} // namespace rackvst3

#else

namespace rackvst3 {

Steinberg::IPlugView* createEditorView(EditorHost* host) {
	return nullptr;
}

void detachEditorView(Steinberg::IPlugView* view) {
}

void requestEditorViewSize(Steinberg::IPlugView* view, int width, int height) {
}

void destroyEditorResources(RackInstance* instance) {
}

} // namespace rackvst3

#endif
