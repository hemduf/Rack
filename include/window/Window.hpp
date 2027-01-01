#pragma once

#include <cstdint>
#include <memory>
#include <map>
#include <string>
#include <vector>

#include <common.hpp>
#include <math.hpp>
#include <window/Svg.hpp>

#define GLEW_STATIC
#define GLEW_NO_GLU
#include <GL/glew.h>
#include <GLFW/glfw3.h>
#include <nanovg.h>
#define NANOVG_GL2
#include <nanovg_gl.h>
#include <nanovg_gl_utils.h>


namespace rack {
/** Handles OS windowing, OpenGL, and NanoVG
*/
namespace window {


// Constructing these directly will load from the disk each time. Use the load() functions to load from disk and cache them as long as the shared_ptr is held.

/** Text font loaded in a particular Window context. */
struct Font {
	NVGcontext* vg;
	int handle = -1;

	~Font();
	/** Don't call this directly but instead use `APP->window->loadFont()` */
	void loadFile(const std::string& filename, NVGcontext* vg);
	/** Use `APP->window->loadFont()` instead. */
	DEPRECATED static std::shared_ptr<Font> load(const std::string& filename);
};


/** Bitmap/raster image loaded in a particular Window context. */
struct Image {
	NVGcontext* vg;
	int handle = -1;

	~Image();
	/** Don't call this directly but instead use `APP->window->loadImage()` */
	void loadFile(const std::string& filename, NVGcontext* vg);
	/** Use `APP->window->loadImage()` instead. */
	DEPRECATED static std::shared_ptr<Image> load(const std::string& filename);
};


/** OS window with OpenGL context. */
struct Window {
	struct Internal;
	Internal* internal;

	GLFWwindow* win = NULL;
	NVGcontext* vg = NULL;
	NVGcontext* fbVg = NULL;
	/** UI scaling ratio */
	float pixelRatio = 1.f;
	/** Ratio between the framebuffer size and the window size reported by the OS.
	This is not equal to pixelRatio in general.
	*/
	float windowRatio = 1.f;
	std::shared_ptr<Font> uiFont;

	/** Optional platform backend for windows embedded in another application (e.g. a plugin editor).
	When set, GLFW is not used and the owner drives rendering and input events.
	The backend pointer is stored in Window::Internal so the public Window layout
	remains byte-for-byte ABI-compatible with precompiled Rack plugins.
	*/
	struct Backend {
		virtual ~Backend() {}
		virtual math::Vec getSize() = 0;
		virtual void setSize(math::Vec size) = 0;
		virtual void getFramebufferSize(int* width, int* height) = 0;
		virtual float getContentScale() = 0;
		virtual int getMods() = 0;
		virtual bool isFullScreen() = 0;
		virtual void setFullScreen(bool fullScreen) = 0;
		virtual void cursorLock() = 0;
		virtual void cursorUnlock() = 0;
		virtual bool isCursorLocked() = 0;
		virtual std::string getClipboardString() = 0;
		virtual void setClipboardString(const std::string& str) = 0;
		virtual void swapBuffers() = 0;
		virtual bool isVisible() = 0;
		virtual double getMonitorRefreshRate() = 0;
		virtual void close() = 0;
	};

	PRIVATE Window();
	/** Creates a Window that renders into an existing OpenGL context owned by `backend`.
	The OpenGL context must be current when this constructor is called.
	*/
	Window(Backend* backend);
	PRIVATE ~Window();
	math::Vec getSize();
	void setSize(math::Vec size);
	PRIVATE void run();
	PRIVATE void step();
	/** Takes a screenshot of the screen and saves it to a PNG file. */
	PRIVATE void screenshot(const std::string& screenshotPath);
	/** Captures only this Rack window's framebuffer (never the OS desktop)
	as a top-down PNG in `out`. Works for visible standalone and embedded/plugin
	windows; the standalone window context is made current defensively and the
	previous context/FBO/viewport state is restored.
	*/
	bool capturePNG(std::vector<uint8_t>* out, int* width = NULL, int* height = NULL, std::string* error = NULL);
	/** Saves a PNG image of all modules to `screenshotsDir/<plugin slug>/<module slug>.png`.
	Skips screenshot if the file already exists.
	*/
	PRIVATE void screenshotModules(const std::string& screenshotsDir, float zoom = 1.f);
	/** Request Window to be closed after rendering the current frame. */
	void close();
	void cursorLock();
	void cursorUnlock();
	bool isCursorLocked();
	/** Gets the current keyboard mod state
	Don't call this from a Key event. Simply use `e.mods` instead.
	*/
	int getMods();
	std::string getClipboardString();
	void setClipboardString(const std::string& str);
	void setFullScreen(bool fullScreen);
	bool isFullScreen();
	/** Returns the primary monitor's refresh rate in Hz. */
	double getMonitorRefreshRate();
	/** Returns the timestamp of the beginning of the current frame render process.
	Returns NAN if no frames have begun rendering.
	*/
	double getFrameTime();
	/** Returns the total time in seconds spent rendering the last frame.
	Returns NAN if no frames have ended rendering.
	*/
	double getLastFrameDuration();
	/** Returns the current time remaining in seconds until the frame deadline, according to the frame rate limit. */
	double getFrameDurationRemaining();

	/** Loads and caches a Font from a file path.
	Do not store this reference across screen frames, as the Window may have changed, invalidating the Font.
	Automatically adds fallback fonts such as Japanese, Chinese, and emoji. In plugin/embedded
	windows those heavy fallback fonts are loaded lazily (on first use of a non-English language)
	while standalone windows keep them eagerly loaded; font file data is shared process-wide.
	*/
	std::shared_ptr<Font> loadFont(const std::string& filename);
	/** Loads and caches a Font without adding fallback fonts. */
	std::shared_ptr<Font> loadFontWithoutFallbacks(const std::string& filename);
	/** Loads and caches an Image from a file path.
	Do not store this reference across screen frames, as the Window may have changed, invalidating the Image.
	*/
	std::shared_ptr<Image> loadImage(const std::string& filename);
	/** Drops cached GL images. Call only while this window's context is current. */
	void clearImageCache();
	/** Loads and caches an Svg from a file path.
	Alias for `Svg::load()`.
	*/
	std::shared_ptr<Svg> loadSvg(const std::string& filename) {
		return Svg::load(filename);
	}

	PRIVATE bool& fbDirtyOnSubpixelChange();
	PRIVATE int& fbCount();
};


PRIVATE void init();
PRIVATE void destroy();
/** Returns a non-reused generation token identifying the current Window's NanoVG/OpenGL context. */
uint64_t getRenderContextGeneration();


} // namespace window
} // namespace rack
