#include <arch.hpp>

#include <atomic>
#include <cstddef>
#include <map>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

#if defined ARCH_MAC
	// For CGAssociateMouseAndMouseCursorPosition
	#include <ApplicationServices/ApplicationServices.h>
#endif

#include <stb_image_write.h>
#include <osdialog.h>

#include <window/Window.hpp>
#if defined ARCH_MAC
	// For CGLGetCurrentContext() when validating embedded editor GL contexts.
	// Must be included after GLEW (window/Window.hpp).
	#include <OpenGL/OpenGL.h>
#endif
#include <window/Svg.hpp>
#include <asset.hpp>
#include <widget/Widget.hpp>
#include <app/Scene.hpp>
#include <app/Document.hpp>
#include <app/PanelRuntime.hpp>
#include <keyboard.hpp>
#include <gamepad.hpp>
#include <context.hpp>
#include <patch.hpp>
#include <settings.hpp>
#include <plugin.hpp> // used in Window::screenshot
#include <system.hpp> // used in Window::screenshot

#include "../UiCaches.hpp"

#if defined ARCH_LIN
	// For XkbGetState for directly getting mod keys
	#include <X11/XKBlib.h>
	// For glfwGetX11Display()
	#define GLFW_EXPOSE_NATIVE_X11
	#include <GLFW/glfw3native.h>
#endif


// Implemented in src/dep.cpp (STB_IMAGE_WRITE_IMPLEMENTATION).
unsigned char *stbi_write_png_to_mem(unsigned char *pixels, int stride_bytes, int x, int y, int n, int *out_len);


namespace rack {
namespace window {


// ABI guard: Rack plugins are compiled against the public Window layout.
// Keep these fields in this exact order and at these offsets. New plugin-only
// state must live in Window::Internal, never in the public struct.
static_assert(offsetof(Window, internal) == 0, "Window ABI: internal offset changed");
static_assert(offsetof(Window, win) == sizeof(void*), "Window ABI: win offset changed");
static_assert(offsetof(Window, vg) == 2 * sizeof(void*), "Window ABI: vg offset changed");
static_assert(offsetof(Window, fbVg) == 3 * sizeof(void*), "Window ABI: fbVg offset changed");
static_assert(offsetof(Window, pixelRatio) == 4 * sizeof(void*), "Window ABI: pixelRatio offset changed");
static_assert(offsetof(Window, windowRatio) == 4 * sizeof(void*) + sizeof(float), "Window ABI: windowRatio offset changed");
static_assert(offsetof(Window, uiFont) == 4 * sizeof(void*) + 2 * sizeof(float), "Window ABI: uiFont offset changed");
static_assert(sizeof(Window) == 4 * sizeof(void*) + 2 * sizeof(float) + sizeof(std::shared_ptr<Font>), "Window ABI: size changed");


static const math::Vec WINDOW_SIZE_MIN = math::Vec(640, 480);


/** The UI frame rate limit, boosted to at least 60 Hz while the module browser
 * is visible (and always in plugin editors) so interactive browsing stays fluid
 * even when the standalone frame rate limit is low.
 */
static float getEffectiveFrameRateLimit() {
	float limit = settings::frameRateLimit;
	if (limit > 0.f) {
		bool boost = settings::isPlugin;
		if (APP && APP->scene && APP->scene->browser && APP->scene->browser->isVisible())
			boost = true;
		if (boost && limit < 60.f)
			limit = 60.f;
	}
	return limit;
}


namespace {

/** Immutable font file bytes shared by every Window/NVGcontext in the process.
 * NanoVG stores the pointer without copying (freeData=0), so the static cache
 * keeps it alive for the process lifetime. This avoids re-reading and holding
 * duplicate ~14 MB Noto CJK/emoji buffers per VST3 editor/context while still
 * giving each context its own font handle/atlas.
 */
struct FontFileData {
	std::vector<uint8_t> bytes;
};

std::mutex sFontFileDataMutex;
std::map<std::string, std::shared_ptr<FontFileData>> sFontFileDataCache;

std::shared_ptr<FontFileData> loadSharedFontFileData(const std::string& filename) {
	std::lock_guard<std::mutex> lock(sFontFileDataMutex);
	auto it = sFontFileDataCache.find(filename);
	if (it != sFontFileDataCache.end())
		return it->second;
	std::shared_ptr<FontFileData> data = std::make_shared<FontFileData>();
	data->bytes = system::readFile(filename);
	sFontFileDataCache[filename] = data;
	return data;
}

} // namespace


Font::~Font() {
	// There is no NanoVG deleteFont() function yet, so do nothing
}


void Font::loadFile(const std::string& filename, NVGcontext* vg) {
	this->vg = vg;
	std::string name = system::getStem(filename);
	// Font file bytes are shared process-wide; NanoVG does not take ownership.
	std::shared_ptr<FontFileData> data = loadSharedFontFileData(filename);
	uint8_t* bytes = data->bytes.empty() ? NULL : data->bytes.data();
	// Don't use nvgCreateFont because it doesn't properly handle UTF-8 filenames on Windows.
	handle = nvgCreateFontMem(vg, name.c_str(), bytes, (int) data->bytes.size(), 0);
	if (handle < 0)
		throw Exception("Failed to load font %s", filename.c_str());
	INFO("Loaded font %s", filename.c_str());
}


std::shared_ptr<Font> Font::load(const std::string& filename) {
	return APP->window->loadFont(filename);
}


Image::~Image() {
	// TODO What if handle is invalid?
	if (handle >= 0)
		nvgDeleteImage(vg, handle);
}


void Image::loadFile(const std::string& filename, NVGcontext* vg) {
	this->vg = vg;
	std::vector<uint8_t> data = system::readFile(filename);
	// Don't use nvgCreateImage because it doesn't properly handle UTF-8 filenames on Windows.
	handle = nvgCreateImageMem(vg, NVG_IMAGE_REPEATX | NVG_IMAGE_REPEATY, data.data(), data.size());
	if (handle <= 0)
		throw Exception("Failed to load image %s", filename.c_str());
	INFO("Loaded image %s", filename.c_str());
}


std::shared_ptr<Image> Image::load(const std::string& filename) {
	return APP->window->loadImage(filename);
}


struct Window::Internal {
	Backend* backend = NULL;
	uint64_t renderGeneration = 0;
	std::string lastWindowTitle;

	int lastWindowX = 0;
	int lastWindowY = 0;
	int lastWindowWidth = 0;
	int lastWindowHeight = 0;

	int frame = 0;
	double monitorRefreshRate = 0.0;
	double frameTime = NAN;
	double lastFrameDuration = NAN;

	math::Vec lastMousePos;
	bool cursorLocked = false;
	double cursorLockedPosX = 0.0;
	double cursorLockedPosY = 0.0;

	std::map<std::string, std::shared_ptr<Font>> fontCache;
	std::map<std::string, std::shared_ptr<Image>> imageCache;

	// Heavy CJK/emoji fallback fonts are loaded lazily for embedded/plugin
	// windows. Base fonts loaded via loadFont() are attached once the fallbacks
	// exist.
	bool fallbackFontsLoaded = false;
	std::vector<int> fallbackBaseFontHandles;
	std::shared_ptr<Font> fallbackJpFont;
	std::shared_ptr<Font> fallbackScFont;
	std::shared_ptr<Font> fallbackEmojiFont;

	bool fbDirtyOnSubpixelChange = true;
	int fbCount = 0;

	/** Thread that last stepped this window. Embedded/plugin editors can only
	perform offscreen GL renders on this thread while their context is current.
	*/
	std::thread::id renderThreadId;
	/** OpenGL context current on renderThreadId during the last step (embedded
	windows only; used to avoid rendering on a host's unrelated context). */
	void* renderContextHandle = NULL;
	/** Set while rendering a patch/selection content thumbnail. */
	bool offscreenThumbnailRender = false;
};


static bool fallbackFontsNeededByLanguage() {
	// English UI stays on the light Inter + DejaVu symbol fallback path.
	// Non-English translations may contain CJK/emoji, so load the heavy
	// fallback fonts when the UI language changes away from English.
	return settings::language != "en";
}


static bool shouldDeferFallbackFonts(const Window* window) {
	// VST3/plugin editors (and any Window backed by an embedder) must not parse
	// ~14 MB of Noto CJK/emoji at startup/editor open unless needed. Standalone
	// keeps eager fallbacks to preserve existing CJK/emoji rendering behavior.
	return window->internal->backend != NULL || settings::isPlugin;
}


static void attachFallbackFonts(Window* window, int baseHandle) {
	if (baseHandle < 0)
		return;
	Window::Internal* internal = window->internal;
	if (internal->fallbackJpFont)
		nvgAddFallbackFontId(window->vg, baseHandle, internal->fallbackJpFont->handle);
	if (internal->fallbackScFont)
		nvgAddFallbackFontId(window->vg, baseHandle, internal->fallbackScFont->handle);
	if (internal->fallbackEmojiFont)
		nvgAddFallbackFontId(window->vg, baseHandle, internal->fallbackEmojiFont->handle);
}


static void loadFallbackFonts(Window* window) {
	Window::Internal* internal = window->internal;
	if (internal->fallbackFontsLoaded)
		return;
	internal->fallbackJpFont = window->loadFontWithoutFallbacks(asset::system("res/fonts/NotoSansJP-Medium.otf"));
	internal->fallbackScFont = window->loadFontWithoutFallbacks(asset::system("res/fonts/NotoSansSC-Medium.otf"));
	internal->fallbackEmojiFont = window->loadFontWithoutFallbacks(asset::system("res/fonts/NotoEmoji-Medium.ttf"));
	internal->fallbackFontsLoaded = true;
	for (int handle : internal->fallbackBaseFontHandles)
		attachFallbackFonts(window, handle);
	internal->fallbackBaseFontHandles.clear();
}


static void maybeLoadFallbackFonts(Window* window) {
	Window::Internal* internal = window->internal;
	if (internal->fallbackFontsLoaded)
		return;
	if (!shouldDeferFallbackFonts(window) || fallbackFontsNeededByLanguage())
		loadFallbackFonts(window);
}


static void windowPosCallback(GLFWwindow* win, int x, int y) {
	if (glfwGetWindowAttrib(win, GLFW_MAXIMIZED))
		return;
	if (glfwGetWindowAttrib(win, GLFW_ICONIFIED))
		return;
	if (glfwGetWindowMonitor(win))
		return;
	settings::windowPos = math::Vec(x, y);
	// DEBUG("windowPosCallback %d %d", x, y);
}


static void windowSizeCallback(GLFWwindow* win, int width, int height) {
	if (glfwGetWindowAttrib(win, GLFW_MAXIMIZED))
		return;
	if (glfwGetWindowAttrib(win, GLFW_ICONIFIED))
		return;
	if (glfwGetWindowMonitor(win))
		return;
	settings::windowSize = math::Vec(width, height);
	// DEBUG("windowSizeCallback %d %d", width, height);
}


static void windowMaximizeCallback(GLFWwindow* win, int maximized) {
	settings::windowMaximized = maximized;
	// DEBUG("windowMaximizeCallback %d", maximized);
}


static void mouseButtonCallback(GLFWwindow* win, int button, int action, int mods) {
	contextSet((Context*) glfwGetWindowUserPointer(win));
#if defined ARCH_MAC
	// Remap Ctrl-left click to right click on Mac
	if (button == GLFW_MOUSE_BUTTON_LEFT && (mods & RACK_MOD_MASK) == GLFW_MOD_CONTROL) {
		button = GLFW_MOUSE_BUTTON_RIGHT;
		mods &= ~GLFW_MOD_CONTROL;
	}
	// Remap Ctrl-shift-left click to middle click on Mac
	if (button == GLFW_MOUSE_BUTTON_LEFT && (mods & RACK_MOD_MASK) == (GLFW_MOD_CONTROL | GLFW_MOD_SHIFT)) {
		button = GLFW_MOUSE_BUTTON_MIDDLE;
		mods &= ~(GLFW_MOD_CONTROL | GLFW_MOD_SHIFT);
	}
#endif

	APP->event->handleButton(APP->window->internal->lastMousePos, button, action, mods);
}


static void cursorPosCallback(GLFWwindow* win, double xpos, double ypos) {
	contextSet((Context*) glfwGetWindowUserPointer(win));
	Window* window = APP->window;

	int width, height;
	glfwGetWindowSize(win, &width, &height);
	float ratio = window->pixelRatio / window->windowRatio;

	math::Vec mousePos;
	math::Vec mouseDelta;

	if (window->internal->cursorLocked) {
		mousePos = (math::Vec(window->internal->cursorLockedPosX, window->internal->cursorLockedPosY) / ratio).round();
		mouseDelta = math::Vec(xpos - width / 2, ypos - height / 2) / ratio;

		// Reset cursor to center of screen
		glfwSetCursorPos(win, width / 2, height / 2);
	}
	else {
		mousePos = (math::Vec(xpos, ypos) / ratio).round();
		mouseDelta = mousePos - window->internal->lastMousePos;

		window->internal->lastMousePos = mousePos;
	}

	APP->event->handleHover(mousePos, mouseDelta);

	if (!window->internal->cursorLocked) {
		// Keyboard/mouse MIDI driver
		math::Vec scaledPos(xpos / width, ypos / height);
		keyboard::mouseMove(scaledPos);
	}
}


static void cursorEnterCallback(GLFWwindow* win, int entered) {
	contextSet((Context*) glfwGetWindowUserPointer(win));
	if (!entered) {
		APP->event->handleLeave();
		if (APP->scene)
			APP->scene->clearHeldNavigationKeys();
	}
}


static void windowFocusCallback(GLFWwindow* win, int focused) {
	contextSet((Context*) glfwGetWindowUserPointer(win));
	if (!focused) {
		// Releases of held navigation keys may never arrive once focus is lost.
		APP->event->handleLeave();
		if (APP->scene)
			APP->scene->clearHeldNavigationKeys();
	}
}


static void scrollCallback(GLFWwindow* win, double x, double y) {
	contextSet((Context*) glfwGetWindowUserPointer(win));
	math::Vec scrollDelta = math::Vec(x, y);
#if defined ARCH_MAC
	scrollDelta = scrollDelta.mult(10.0);
#else
	scrollDelta = scrollDelta.mult(50.0);
#endif

	APP->event->handleScroll(APP->window->internal->lastMousePos, scrollDelta);
}


static void charCallback(GLFWwindow* win, unsigned int codepoint) {
	contextSet((Context*) glfwGetWindowUserPointer(win));
	if (APP->event->handleText(APP->window->internal->lastMousePos, codepoint))
		return;
}


static void keyCallback(GLFWwindow* win, int key, int scancode, int action, int mods) {
	contextSet((Context*) glfwGetWindowUserPointer(win));
	if (APP->event->handleKey(APP->window->internal->lastMousePos, key, scancode, action, mods))
		return;

	// Keyboard/mouse MIDI driver
	if (action == GLFW_PRESS && (mods & RACK_MOD_MASK) == 0) {
		keyboard::press(key);
	}
	if (action == GLFW_RELEASE) {
		keyboard::release(key);
	}
}


static void dropCallback(GLFWwindow* win, int count, const char** paths) {
	contextSet((Context*) glfwGetWindowUserPointer(win));
	std::vector<std::string> pathsVec;
	for (int i = 0; i < count; i++) {
		pathsVec.push_back(paths[i]);
	}
	APP->event->handleDrop(APP->window->internal->lastMousePos, pathsVec);
}


static void errorCallback(int error, const char* description) {
	WARN("GLFW error %d: %s", error, description);
}


static void initWindowGraphics(Window* window) {
	int err;

	// Set up GLEW
	glewExperimental = GL_TRUE;
	err = glewInit();
	if (err != GLEW_OK) {
		if (!settings::isPlugin)
			osdialog_message(OSDIALOG_ERROR, OSDIALOG_OK, "Could not initialize GLEW. Does your graphics card support OpenGL 2.0 or greater? If so, make sure you have the latest graphics drivers installed.");
		throw Exception("Could not initialize GLEW");
	}

	const GLubyte* vendor = glGetString(GL_VENDOR);
	const GLubyte* renderer = glGetString(GL_RENDERER);
	const GLubyte* version = glGetString(GL_VERSION);
	INFO("Renderer: %s %s", vendor, renderer);
	INFO("OpenGL: %s", version);

	// GLEW generates GL error because it calls glGetString(GL_EXTENSIONS), we'll consume it here.
	glGetError();

	// Set up NanoVG
	int nvgFlags = NVG_ANTIALIAS;
#if defined NANOVG_GL2
	window->vg = nvgCreateGL2(nvgFlags);
	window->fbVg = nvgCreateSharedGL2(window->vg, nvgFlags);
#elif defined NANOVG_GL3
	window->vg = nvgCreateGL3(nvgFlags);
#elif defined NANOVG_GLES2
	window->vg = nvgCreateGLES2(nvgFlags);
#endif
	if (!window->vg) {
		if (!settings::isPlugin)
			osdialog_message(OSDIALOG_ERROR, OSDIALOG_OK, "Could not initialize NanoVG. Does your graphics card support OpenGL 2.0 or greater? If so, make sure you have the latest graphics drivers installed.");
		throw Exception("Could not initialize NanoVG");
	}
	static std::atomic<uint64_t> nextRenderGeneration(1);
	window->internal->renderGeneration = nextRenderGeneration.fetch_add(1, std::memory_order_relaxed);

	// Load UI fonts (Inter, with DejaVu Sans fallback for symbols like ✔/→)
	window->uiFont = window->loadFont(asset::system("res/fonts/Inter-Medium.ttf"));
	if (window->uiFont) {
		std::shared_ptr<Font> symbolFont = window->loadFontWithoutFallbacks(asset::system("res/fonts/DejaVuSans.ttf"));
		if (symbolFont)
			nvgAddFallbackFontId(window->vg, window->uiFont->handle, symbolFont->handle);
	}
	else {
		window->uiFont = window->loadFont(asset::system("res/fonts/DejaVuSans.ttf"));
	}
	if (window->uiFont) {
		ui::blendish::setContextFont(window->vg, window->uiFont->handle);
		// fbVg is a shared NanoVG context (same font context/atlas), so the
		// same font handle is valid for offscreen framebuffer draws too.
		if (window->fbVg)
			ui::blendish::setContextFont(window->fbVg, window->uiFont->handle);
	}

	if (APP->scene) {
		widget::Widget::ContextCreateEvent e;
		e.vg = window->vg;
		APP->scene->onContextCreate(e);
	}
}


Window::Window() {
	internal = new Internal;

	// Set window hints
#if defined NANOVG_GL2
	glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
	glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 0);
#elif defined NANOVG_GL3
	glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 3);
	glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 2);
	glfwWindowHint(GLFW_OPENGL_FORWARD_COMPAT, GL_TRUE);
	glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
#endif
	glfwWindowHint(GLFW_DOUBLEBUFFER, GLFW_TRUE);
	glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);

#if defined ARCH_MAC
	glfwWindowHint(GLFW_COCOA_RETINA_FRAMEBUFFER, GLFW_TRUE);
#endif

	// Create window
	win = glfwCreateWindow(1024, 720, "", NULL, NULL);
	if (!win) {
		osdialog_message(OSDIALOG_ERROR, OSDIALOG_OK, "Could not open GLFW window. Does your graphics card support OpenGL 2.0 or greater? If so, make sure you have the latest graphics drivers installed.");
		throw Exception("Could not create Window");
	}

	float contentScale;
	glfwGetWindowContentScale(win, &contentScale, NULL);
	INFO("Window content scale: %f", contentScale);

	glfwSetWindowSizeLimits(win, WINDOW_SIZE_MIN.x, WINDOW_SIZE_MIN.y, GLFW_DONT_CARE, GLFW_DONT_CARE);
	if (settings::windowSize.x > 0 && settings::windowSize.y > 0) {
		glfwSetWindowSize(win, settings::windowSize.x, settings::windowSize.y);
	}
	if (settings::windowPos.x > -32000 && settings::windowPos.y > -32000) {
		glfwSetWindowPos(win, settings::windowPos.x, settings::windowPos.y);
	}
	if (settings::windowMaximized) {
		glfwMaximizeWindow(win);
	}
	const char* previewWorkerEnv = getenv("RACK_PREVIEW_WORKER");
	if (!(previewWorkerEnv && *previewWorkerEnv && strcmp(previewWorkerEnv, "0") != 0))
		glfwShowWindow(win);

	glfwSetWindowUserPointer(win, contextGet());
	glfwSetInputMode(win, GLFW_LOCK_KEY_MODS, 1);

	glfwMakeContextCurrent(win);
	glfwSwapInterval(0);
	const GLFWvidmode* monitorMode = glfwGetVideoMode(glfwGetPrimaryMonitor());
	if (monitorMode->refreshRate > 0) {
		internal->monitorRefreshRate = monitorMode->refreshRate;
	}
	else {
		// Some monitors report 0Hz refresh rate for some reason, so as a workaround, assume 60Hz.
		internal->monitorRefreshRate = 60;
	}

	// Set window callbacks
	glfwSetWindowPosCallback(win, windowPosCallback);
	glfwSetWindowSizeCallback(win, windowSizeCallback);
	glfwSetWindowMaximizeCallback(win, windowMaximizeCallback);
	glfwSetMouseButtonCallback(win, mouseButtonCallback);
	// Call this ourselves, but on every frame instead of only when the mouse moves
	// glfwSetCursorPosCallback(win, cursorPosCallback);
	glfwSetCursorEnterCallback(win, cursorEnterCallback);
	glfwSetWindowFocusCallback(win, windowFocusCallback);
	glfwSetScrollCallback(win, scrollCallback);
	glfwSetCharCallback(win, charCallback);
	glfwSetKeyCallback(win, keyCallback);
	glfwSetDropCallback(win, dropCallback);

	initWindowGraphics(this);
}


Window::Window(Backend* backend) {
	internal = new Internal;
	internal->backend = backend;
	initWindowGraphics(this);
}


Window::~Window() {
	if (APP->scene) {
		widget::Widget::ContextDestroyEvent e;
		e.vg = vg;
		APP->scene->onContextDestroy(e);
	}

	// Fonts and Images in the cache must be deleted before the NanoVG context is deleted
	internal->fallbackJpFont.reset();
	internal->fallbackScFont.reset();
	internal->fallbackEmojiFont.reset();
	internal->fallbackBaseFontHandles.clear();
	internal->fontCache.clear();
	internal->imageCache.clear();
	// Release panel CanvasImage framebuffers/textures while the old context is still valid.
	app::panel::releaseRenderResourcesForContext(vg);

	// Drop per-NVGcontext font/blendish cache entries so a reused context pointer
	// can never observe handles belonging to a destroyed context.
	ui::style::removeContext(vg);
	if (fbVg)
		ui::style::removeContext(fbVg);
	app::browser::resetBrowserFontsForContext(vg);
	if (fbVg)
		app::browser::resetBrowserFontsForContext(fbVg);
	ui::blendish::removeContext(vg);
	if (fbVg)
		ui::blendish::removeContext(fbVg);

	// nvgDeleteClone(fbVg);

#if defined NANOVG_GL2
	nvgDeleteGL2(vg);
	nvgDeleteGL2(fbVg);
#elif defined NANOVG_GL3
	nvgDeleteGL3(vg);
#elif defined NANOVG_GLES2
	nvgDeleteGLES2(vg);
#endif

	if (win)
		glfwDestroyWindow(win);
	delete internal;
}


uint64_t getRenderContextGeneration() {
	if (APP && APP->window && APP->window->internal)
		return APP->window->internal->renderGeneration;
	return 0;
}


namespace internal {


bool isOffscreenThumbnailRender(Window* window) {
	return window && window->internal && window->internal->offscreenThumbnailRender;
}


void setOffscreenThumbnailRender(Window* window, bool active) {
	if (window && window->internal)
		window->internal->offscreenThumbnailRender = active;
}


bool enterOffscreenCapture(Window* window, GLFWwindow** prevContext, std::string* error) {
	auto fail = [&](const std::string& msg) -> bool {
		if (error)
			*error = msg;
		return false;
	};
	if (prevContext)
		*prevContext = NULL;
	if (!window || !window->internal)
		return fail("Rack window is unavailable");
	if (!window->vg || !window->fbVg)
		return fail("Rack OpenGL context is unavailable");

	if (window->internal->backend) {
		// Embedded/plugin editor contexts are owned and made current by the
		// editor render thread (validated via Window::step()).
		if (!window->internal->backend->isVisible())
			return fail("Rack editor window is not visible");
		if (window->internal->renderThreadId != std::this_thread::get_id())
			return fail("Rack editor window is not active on this thread");
#if defined ARCH_MAC
		if (!window->internal->renderContextHandle ||
		    (void*) CGLGetCurrentContext() != window->internal->renderContextHandle)
			return fail("Rack editor OpenGL context is not current");
#endif
		return true;
	}

	if (!window->win)
		return fail("Rack window is unavailable");
	GLFWwindow* prev = glfwGetCurrentContext();
	if (prevContext)
		*prevContext = prev;
	if (prev != window->win)
		glfwMakeContextCurrent(window->win);
	return true;
}


void leaveOffscreenCapture(Window* window, GLFWwindow* prevContext) {
	if (!window || !window->internal || window->internal->backend)
		return;
	if (!window->win)
		return;
	if (prevContext != window->win)
		glfwMakeContextCurrent(prevContext);
}


} // namespace internal


math::Vec Window::getSize() {
	if (internal->backend)
		return internal->backend->getSize();
	int width, height;
	glfwGetWindowSize(win, &width, &height);
	return math::Vec(width, height);
}


void Window::setSize(math::Vec size) {
	size = size.max(WINDOW_SIZE_MIN);
	if (internal->backend) {
		internal->backend->setSize(size);
		return;
	}
	glfwSetWindowSize(win, size.x, size.y);
}


void Window::run() {
	if (internal->backend)
		return;
	internal->frame = 0;
	while (!glfwWindowShouldClose(win)) {
		step();
	}
}


void Window::step() {
	internal->renderThreadId = std::this_thread::get_id();
#if defined ARCH_MAC
	internal->renderContextHandle = (void*) CGLGetCurrentContext();
#else
	internal->renderContextHandle = NULL;
#endif
	double frameTime = system::getTime();
	if (std::isfinite(internal->frameTime)) {
		internal->lastFrameDuration = frameTime - internal->frameTime;
	}
	internal->frameTime = frameTime;
	internal->fbCount = 0;
	// double t1 = 0.0, t2 = 0.0, t3 = 0.0, t4 = 0.0, t5 = 0.0;

	// Heavy fallback fonts are loaded lazily for plugin/embedded windows; pick
	// them up here if the UI language changed to one that needs them.
	if (!internal->fallbackFontsLoaded)
		maybeLoadFallbackFonts(this);

	// Make event handlers and step() have a clean NanoVG context.
	// Event polling, step() callbacks and user event handlers below must NOT
	// hold the Blendish global mutex.
	nvgReset(vg);

	// Poll events
	// Save and restore context because event handler set their own context based on which window they originate from.
	Context* context = contextGet();
	if (!internal->backend) {
		glfwPollEvents();
		contextSet(context);

		// In case glfwPollEvents() sets another OpenGL context
		glfwMakeContextCurrent(win);

		// Call cursorPosCallback every frame, not just when the mouse moves
		{
			double xpos, ypos;
			glfwGetCursorPos(win, &xpos, &ypos);
			cursorPosCallback(win, xpos, ypos);
		}
		gamepad::step();

		// Set window title
		std::string windowTitle = APP_NAME + " " + APP_EDITION_NAME + " " + APP_VERSION;
		if (APP->patch->path != "") {
			windowTitle += " - ";
			if (!APP->history->isSaved())
				windowTitle += "*";
			windowTitle += system::getFilename(APP->patch->path);
		}
		if (windowTitle != internal->lastWindowTitle) {
			glfwSetWindowTitle(win, windowTitle.c_str());
			internal->lastWindowTitle = windowTitle;
		}
	}

	// Get desired pixel ratio
	float newPixelRatio;
	if (settings::pixelRatio > 0.0) {
		newPixelRatio = settings::pixelRatio;
	}
	else {
		if (internal->backend) {
			newPixelRatio = internal->backend->getContentScale();
		}
		else {
			glfwGetWindowContentScale(win, &newPixelRatio, NULL);
		}
		newPixelRatio = std::floor(newPixelRatio + 0.5);
	}
	if (newPixelRatio != pixelRatio) {
		pixelRatio = newPixelRatio;
		APP->event->handleDirty();
	}

	// Get framebuffer/window ratio
	int fbWidth, fbHeight;
	int winWidth, winHeight;
	if (internal->backend) {
		internal->backend->getFramebufferSize(&fbWidth, &fbHeight);
		math::Vec winSize = internal->backend->getSize();
		winWidth = winSize.x;
		winHeight = winSize.y;
	}
	else {
		glfwGetFramebufferSize(win, &fbWidth, &fbHeight);
		glfwGetWindowSize(win, &winWidth, &winHeight);
	}
	if (winWidth <= 0)
		winWidth = 1;
	windowRatio = (float)fbWidth / winWidth;
	// t1 = system::getTime();

	bool visible = internal->backend ? internal->backend->isVisible() : (glfwGetWindowAttrib(win, GLFW_VISIBLE) && !glfwGetWindowAttrib(win, GLFW_ICONIFIED));
	if (APP->scene) {
		// DEBUG("%f %f %d %d", pixelRatio, windowRatio, fbWidth, winWidth);
		// Resize scene
		APP->scene->box.size = math::Vec(fbWidth, fbHeight).div(pixelRatio);

		// Step scene. When hidden/iconified, skip the heavy widget/layout/render
		// work but keep the document ticking for MCP, onTick and audio setup.
		if (visible) {
			APP->scene->step();
		}
		else if (APP->scene->getDocument()) {
			APP->scene->getDocument()->step();
		}
		// t2 = system::getTime();

		// Render scene
		if (visible) {
			// Blendish keeps its font handle in a process-global static (vendored
			// dep/oui-blendish is not modified). Hold the recursive lock and this
			// window's font only during the draw phase, never across event polling,
			// step() callbacks, swapBuffers or sleep. Rack widgets that call bnd*
			// also take a nested ContextLock so offscreen draws are safe.
			ui::blendish::ContextLock blendishLock(vg, uiFont ? uiFont->handle : -1);

			// Update and render
			nvgBeginFrame(vg, fbWidth, fbHeight, pixelRatio);
			nvgScale(vg, pixelRatio, pixelRatio);

			// Draw scene
			widget::Widget::DrawArgs args;
			args.vg = vg;
			args.clipBox = APP->scene->box.zeroPos();
			APP->scene->draw(args);
			// t3 = system::getTime();

			glViewport(0, 0, fbWidth, fbHeight);
			glClearColor(0.0, 0.0, 0.0, 1.0);
			glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
			nvgEndFrame(vg);
		}
		// t4 = system::getTime();
	}

	if (visible) {
		if (internal->backend)
			internal->backend->swapBuffers();
		else
			glfwSwapBuffers(win);
	}

	// Limit frame rate
	if (!internal->backend && getEffectiveFrameRateLimit() > 0) {
		double remaining = getFrameDurationRemaining();
		if (remaining > 0.0) {
			system::sleep(remaining);
		}
	}

	// t5 = system::getTime();
	// DEBUG("pre-step %6.1f step %6.1f draw %6.1f nvgEndFrame %6.1f glfwSwapBuffers %6.1f total %6.1f",
	// 	(t1 - frameTime) * 1e3f,
	// 	(t2 - t1) * 1e3f,
	// 	(t3 - t2) * 1e3f,
	// 	(t4 - t3) * 1e3f,
	// 	(t5 - t4) * 1e3f,
	// 	(t5 - frameTime) * 1e3f
	// );
	internal->frame++;
}


static void flipBitmap(uint8_t* pixels, int width, int height, int depth) {
	size_t rowBytes = (size_t) width * (size_t) depth;
	std::vector<uint8_t> tmp(rowBytes);
	for (int y = 0; y < height / 2; y++) {
		int flipY = height - y - 1;
		uint8_t* top = pixels + (size_t) y * rowBytes;
		uint8_t* bottom = pixels + (size_t) flipY * rowBytes;
		std::memcpy(tmp.data(), top, rowBytes);
		std::memcpy(top, bottom, rowBytes);
		std::memcpy(bottom, tmp.data(), rowBytes);
	}
}


bool Window::capturePNG(std::vector<uint8_t>* out, int* widthOut, int* heightOut, std::string* error) {
	auto fail = [&](const std::string& msg) -> bool {
		if (error)
			*error = msg;
		return false;
	};
	if (!out)
		return fail("No output buffer for screenshot");
	if (!APP || !APP->window || !APP->scene || APP->window != this)
		return fail("Rack window is unavailable");
	if (!vg || !fbVg)
		return fail("Rack OpenGL context is unavailable");

	int width = 0, height = 0;
	if (internal->backend) {
		if (!internal->backend->isVisible())
			return fail("Rack editor window is not visible");
		internal->backend->getFramebufferSize(&width, &height);
	}
	else {
		if (!win)
			return fail("Rack window is unavailable");
		if (!glfwGetWindowAttrib(win, GLFW_VISIBLE) || glfwGetWindowAttrib(win, GLFW_ICONIFIED))
			return fail("Rack window is not visible");
		glfwGetFramebufferSize(win, &width, &height);
	}
	if (width <= 0 || height <= 0)
		return fail("Rack window has an invalid framebuffer size");

	// Bound memory use for unusually large / malformed surfaces (24 Mpx = ~96 MB RGBA).
	const uint64_t kMaxScreenshotPixels = 24ull * 1024ull * 1024ull;
	if ((uint64_t) width * (uint64_t) height > kMaxScreenshotPixels)
		return fail("Rack window is too large for a screenshot (max 24 megapixels)");

	// Standalone UI callbacks normally run with the Rack GL context current;
	// make it current defensively and restore the previous one on return.
	GLFWwindow* prevContext = NULL;
	if (!internal->backend) {
		prevContext = glfwGetCurrentContext();
		if (prevContext != win)
			glfwMakeContextCurrent(win);
	}
	auto restoreContext = [&]() {
		if (!internal->backend && prevContext != win)
			glfwMakeContextCurrent(prevContext);
	};

	// Save GL state we modify so the regular frame drawn after this function
	// (or the surrounding UI callback) sees a clean context.
	GLint prevFbo = 0;
	GLint prevViewport[4] = {0, 0, 0, 0};
	GLfloat prevClearColor[4] = {0.f, 0.f, 0.f, 0.f};
	GLint prevPackAlignment = 4;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
	glGetIntegerv(GL_VIEWPORT, prevViewport);
	glGetFloatv(GL_COLOR_CLEAR_VALUE, prevClearColor);
	glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);

	// Render the live Scene into a private offscreen framebuffer using the main
	// NanoVG context. This captures only Rack's own UI (never the OS desktop)
	// and reflects the state just after navigation without waiting a frame.
	NVGLUframebuffer* fb = nvgluCreateFramebuffer(vg, width, height, 0);
	if (!fb) {
		restoreContext();
		return fail("Could not create screenshot framebuffer");
	}

	nvgluBindFramebuffer(fb);
	{
		ui::blendish::ContextLock blendishLock(vg, uiFont ? uiFont->handle : -1);
		nvgBeginFrame(vg, (float) width, (float) height, pixelRatio);
		nvgScale(vg, pixelRatio, pixelRatio);
		widget::Widget::DrawArgs args;
		args.vg = vg;
		args.clipBox = APP->scene->box.zeroPos();
		APP->scene->draw(args);
		glViewport(0, 0, width, height);
		glClearColor(0.f, 0.f, 0.f, 1.f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
		nvgEndFrame(vg);
		nvgReset(vg);
	}

	std::vector<uint8_t> pixels((size_t) width * (size_t) height * 4);
	while (glGetError() != GL_NO_ERROR) {
	}
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	GLenum glErr = glGetError();
	glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlignment);

	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint) prevFbo);
	if (prevViewport[2] > 0 && prevViewport[3] > 0)
		glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
	glClearColor(prevClearColor[0], prevClearColor[1], prevClearColor[2], prevClearColor[3]);
	nvgluDeleteFramebuffer(fb);

	restoreContext();

	if (glErr != GL_NO_ERROR)
		return fail("Could not read Rack screenshot framebuffer (OpenGL error " + std::to_string((int) glErr) + ")");

	flipBitmap(pixels.data(), width, height, 4);

	int pngLen = 0;
	unsigned char* png = stbi_write_png_to_mem(pixels.data(), width * 4, width, height, 4, &pngLen);
	if (!png || pngLen <= 0) {
		if (png)
			std::free(png);
		return fail("Could not encode Rack screenshot as PNG");
	}
	out->assign(png, png + pngLen);
	std::free(png);
	if (widthOut)
		*widthOut = width;
	if (heightOut)
		*heightOut = height;
	return true;
}

void Window::screenshot(const std::string& screenshotPath) {
	std::vector<uint8_t> png;
	int width = 0, height = 0;
	std::string err;
	if (!capturePNG(&png, &width, &height, &err)) {
		WARN("%s", err.c_str());
		return;
	}
	try {
		system::writeFile(screenshotPath, png);
	}
	catch (const std::exception& e) {
		WARN("Could not save screenshot %s: %s", screenshotPath.c_str(), e.what());
	}
}


void Window::screenshotModules(const std::string& screenshotsDir, float zoom) {
	// Disable preferDarkPanels
	bool preferDarkPanels = settings::preferDarkPanels;
	settings::preferDarkPanels = false;
	DEFER({settings::preferDarkPanels = preferDarkPanels;});

	// Iterate plugins and create directories
	system::createDirectories(screenshotsDir);
	plugin::PluginLock pluginLock;
	for (plugin::Plugin* p : plugin::plugins) {
		std::string dir = system::join(screenshotsDir, p->slug);
		system::createDirectory(dir);
		for (plugin::Model* model : p->models) {
			std::string filename = system::join(dir, model->slug + ".png");

			// Skip model if screenshot already exists
			if (system::isFile(filename))
				continue;

			INFO("Screenshotting %s %s to %s", p->slug.c_str(), model->slug.c_str(), filename.c_str());

			// Create widgets
			widget::FramebufferWidget* fbw = new widget::FramebufferWidget;
			fbw->oversample = 2;

			struct ModuleWidgetContainer : widget::Widget {
				void draw(const DrawArgs& args) override {
					Widget::draw(args);
					Widget::drawLayer(args, 1);
				}
			};
			ModuleWidgetContainer* mwc = new ModuleWidgetContainer;
			fbw->addChild(mwc);

			app::ModuleWidget* mw = model->createModuleWidget(NULL);
			mwc->box.size = mw->box.size;
			fbw->box.size = mw->box.size;
			mwc->addChild(mw);

			// Step to allow the ModuleWidget state to set its default appearance.
			fbw->step();

			// Draw to framebuffer (Blendish lock only around the draw, not
			// around widget creation/step or pixel readback/PNG encoding).
			{
				NVGcontext* drawVg = fbVg ? fbVg : vg;
				ui::blendish::ContextLock blendishLock(drawVg, uiFont ? uiFont->handle : -1);
				fbw->render(math::Vec(zoom, zoom));
			}

			// Read pixels
			nvgluBindFramebuffer(fbw->getFramebuffer());
			int width, height;
			nvgImageSize(vg, fbw->getImageHandle(), &width, &height);
			uint8_t* pixels = new uint8_t[height * width * 4];
			glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);

			// Write pixels to PNG
			flipBitmap(pixels, width, height, 4);
			stbi_write_png(filename.c_str(), width, height, 4, pixels, width * 4);

			// Cleanup
			delete[] pixels;
			nvgluBindFramebuffer(NULL);
			delete fbw;
		}
	}
}


void Window::close() {
	if (internal->backend) {
		internal->backend->close();
		return;
	}
	glfwSetWindowShouldClose(win, GLFW_TRUE);
}


void Window::cursorLock() {
	if (!settings::allowCursorLock)
		return;
	if (internal->cursorLocked)
		return;

	if (internal->backend) {
		internal->cursorLocked = true;
		internal->backend->cursorLock();
		return;
	}

	// GLFW_CURSOR_DISABLED is buggy.
	// https://github.com/glfw/glfw/issues/2523
	// So instead, hide the cursor, move cursor to center of window, and reset mouse position every frame in cursorPosCallback().
	glfwGetCursorPos(win, &internal->cursorLockedPosX, &internal->cursorLockedPosY);
	internal->cursorLocked = true;
	glfwSetInputMode(win, GLFW_CURSOR, GLFW_CURSOR_HIDDEN);

	int width, height;
	glfwGetWindowSize(win, &width, &height);
	glfwSetCursorPos(win, width / 2, height / 2);
}


void Window::cursorUnlock() {
	if (!settings::allowCursorLock)
		return;
	if (!internal->cursorLocked)
		return;

	if (internal->backend) {
		internal->cursorLocked = false;
		internal->backend->cursorUnlock();
		return;
	}

	// Restore cursor position when locked
	glfwSetCursorPos(win, internal->cursorLockedPosX, internal->cursorLockedPosY);
	internal->cursorLocked = false;
	glfwSetInputMode(win, GLFW_CURSOR, GLFW_CURSOR_NORMAL);
}


bool Window::isCursorLocked() {
	if (internal->backend)
		return internal->backend->isCursorLocked();
	return internal->cursorLocked;
}


int Window::getMods() {
	if (internal->backend)
		return internal->backend->getMods();
	int mods = 0;
#if defined ARCH_LIN
	// On Linux X11, get mods directly from X11 display, to support X11 key remapping
	Display* display = glfwGetX11Display();
	XkbStateRec state;
	XkbGetState(display, XkbUseCoreKbd, &state);

	// Derived from GLFW's translateState() from x11_window.c
	if (state.mods & ShiftMask)
		mods |= GLFW_MOD_SHIFT;
	if (state.mods & ControlMask)
		mods |= GLFW_MOD_CONTROL;
	if (state.mods & Mod1Mask)
		mods |= GLFW_MOD_ALT;
	if (state.mods & Mod4Mask)
		mods |= GLFW_MOD_SUPER;
	if (state.mods & LockMask)
		mods |= GLFW_MOD_CAPS_LOCK;
	if (state.mods & Mod2Mask)
		mods |= GLFW_MOD_NUM_LOCK;
#else
	// Use GLFW key codes on other OS's
	if (glfwGetKey(win, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS || glfwGetKey(win, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS)
		mods |= GLFW_MOD_SHIFT;
	if (glfwGetKey(win, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS || glfwGetKey(win, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS)
		mods |= GLFW_MOD_CONTROL;
	if (glfwGetKey(win, GLFW_KEY_LEFT_ALT) == GLFW_PRESS || glfwGetKey(win, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS)
		mods |= GLFW_MOD_ALT;
	if (glfwGetKey(win, GLFW_KEY_LEFT_SUPER) == GLFW_PRESS || glfwGetKey(win, GLFW_KEY_RIGHT_SUPER) == GLFW_PRESS)
		mods |= GLFW_MOD_SUPER;
#endif
	return mods;
}


std::string Window::getClipboardString() {
	if (internal->backend)
		return internal->backend->getClipboardString();
	const char* str = glfwGetClipboardString(win);
	return str ? str : "";
}


void Window::setClipboardString(const std::string& str) {
	if (internal->backend) {
		internal->backend->setClipboardString(str);
		return;
	}
	glfwSetClipboardString(win, str.c_str());
}


void Window::setFullScreen(bool fullScreen) {
	if (internal->backend) {
		internal->backend->setFullScreen(fullScreen);
		return;
	}
	if (!fullScreen) {
		glfwSetWindowMonitor(win, NULL, internal->lastWindowX, internal->lastWindowY, internal->lastWindowWidth, internal->lastWindowHeight, GLFW_DONT_CARE);
	}
	else {
		glfwGetWindowPos(win, &internal->lastWindowX, &internal->lastWindowY);
		glfwGetWindowSize(win, &internal->lastWindowWidth, &internal->lastWindowHeight);
		GLFWmonitor* monitor = glfwGetPrimaryMonitor();
		const GLFWvidmode* mode = glfwGetVideoMode(monitor);
		glfwSetWindowMonitor(win, monitor, 0, 0, mode->width, mode->height, mode->refreshRate);
	}
}


bool Window::isFullScreen() {
	if (internal->backend)
		return internal->backend->isFullScreen();
	GLFWmonitor* monitor = glfwGetWindowMonitor(win);
	return monitor != NULL;
}


double Window::getMonitorRefreshRate() {
	if (internal->backend)
		return internal->backend->getMonitorRefreshRate();
	return internal->monitorRefreshRate;
}


double Window::getFrameTime() {
	return internal->frameTime;
}


double Window::getLastFrameDuration() {
	return internal->lastFrameDuration;
}


double Window::getFrameDurationRemaining() {
	float frameRateLimit = getEffectiveFrameRateLimit();
	if (frameRateLimit <= 0.f)
		return INFINITY;
	double frameDuration = 1.0 / frameRateLimit;
	return frameDuration - (system::getTime() - internal->frameTime);
}


std::shared_ptr<Font> Window::loadFont(const std::string& filename) {
	// If font is already cached, no need to add fallback fonts again.
	const auto& it = internal->fontCache.find(filename);
	if (it != internal->fontCache.end())
		return it->second;

	// This redundantly searches the font cache, but it's not a performance issue because it only happens when font is first loaded.
	std::shared_ptr<Font> font = loadFontWithoutFallbacks(filename);
	if (!font)
		return NULL;

	if (internal->fallbackFontsLoaded) {
		attachFallbackFonts(this, font->handle);
	}
	else {
		// Remember the base font so fallbacks can be attached later if this
		// window deferred the heavy Noto CJK/emoji fonts.
		internal->fallbackBaseFontHandles.push_back(font->handle);
		maybeLoadFallbackFonts(this);
	}

	return font;
}


std::shared_ptr<Font> Window::loadFontWithoutFallbacks(const std::string& filename) {
	// Return cached font, even if null
	const auto& it = internal->fontCache.find(filename);
	if (it != internal->fontCache.end())
		return it->second;

	// Load font
	std::shared_ptr<Font> font = std::make_shared<Font>();
	try {
		font->loadFile(filename, vg);
	}
	catch (Exception& e) {
		WARN("%s", e.what());
		font = NULL;
	}
	internal->fontCache[filename] = font;
	return font;
}


std::shared_ptr<Image> Window::loadImage(const std::string& filename) {
	const auto& it = internal->imageCache.find(filename);
	if (it != internal->imageCache.end())
		return it->second;

	// Load image
	std::shared_ptr<Image> image;
	try {
		image = std::make_shared<Image>();
		image->loadFile(filename, vg);
	}
	catch (Exception& e) {
		WARN("%s", e.what());
		image = NULL;
	}
	internal->imageCache[filename] = image;
	return image;
}


void Window::clearImageCache() {
	internal->imageCache.clear();
}


bool& Window::fbDirtyOnSubpixelChange() {
	return internal->fbDirtyOnSubpixelChange;
}


int& Window::fbCount() {
	return internal->fbCount;
}


void init() {
	int err;

	// Set up GLFW
#if defined ARCH_MAC
	glfwInitHint(GLFW_COCOA_CHDIR_RESOURCES, settings::isPlugin ? GLFW_FALSE : GLFW_TRUE);
	glfwInitHint(GLFW_COCOA_MENUBAR, GLFW_FALSE);
#endif

	glfwSetErrorCallback(errorCallback);
	err = glfwInit();
	if (err != GLFW_TRUE) {
		if (!settings::isPlugin)
			osdialog_message(OSDIALOG_ERROR, OSDIALOG_OK, "Could not initialize GLFW.");
		throw Exception("Could not initialize GLFW");
	}
}


void destroy() {
	glfwTerminate();
	clearSvgCache();
}


} // namespace window
} // namespace rack
