#pragma once

#include <mutex>
#include <nanovg.h>

namespace rack {
namespace ui {

namespace style {
/** Drops per-NVGcontext font handles when a Window/context is destroyed. */
void removeContext(NVGcontext* vg);
}

/** Drops the widget->icon map and parsed icon SVG cache. */
void clearIconCaches();

namespace blendish {

/** Serializes access to the vendored Blendish process-global font/theme state.
The oui-blendish submodule is not modified; callers that draw with bnd* APIs
hold this recursive mutex for the duration of the Blendish call and activate
the font appropriate for their NVGcontext.

Lock ordering: this mutex is a leaf lock. Never acquire preview lifecycle,
plugin registry or widget event/step locks while holding it, and never call
user event callbacks with it held. Window::step holds it only during the
scene draw phase, never during event polling, step(), swapBuffers or sleep.
*/
std::recursive_mutex& mutex();

/** Associates the default UI font handle with an NVGcontext and makes it the
active Blendish font. Takes mutex(). */
void setContextFont(NVGcontext* vg, int fontHandle);

/** Removes an NVGcontext association (Window destructor). Takes mutex(). */
void removeContext(NVGcontext* vg);

/** Makes the context's associated font the active Blendish font.
Must be called with mutex() held. If fontHint >= 0 it is stored first. If the
context is unknown, bnd_font is set to -1 rather than reusing a handle from a
different NanoVG context. */
void activateContext(NVGcontext* vg, int fontHint = -1);

/** RAII lock that also activates the Blendish font for the given context and
restores the previously active font on destruction.

If fontOverride >= 0 it is used instead of the context's associated font (e.g.
LedDisplayTextField measuring/rendering with its own font). The previous font
is always restored while the mutex is still held, so nested ContextLocks
compose correctly. Do not modify blendish's global font handle directly outside
a ContextLock. */
struct ContextLock {
	std::lock_guard<std::recursive_mutex> lock;
	int previousFont;
	explicit ContextLock(NVGcontext* vg, int fontHint = -1, int fontOverride = -1);
	~ContextLock();
	ContextLock(const ContextLock&) = delete;
	ContextLock& operator=(const ContextLock&) = delete;
};

} // namespace blendish

} // namespace ui

namespace app {
namespace browser {
/** Drops the BrowserChrome font cache entry for one NVGcontext. */
void resetBrowserFontsForContext(NVGcontext* vg);
}
} // namespace app
} // namespace rack
