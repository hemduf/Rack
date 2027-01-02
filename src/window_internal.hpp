#pragma once
#include <string>


struct GLFWwindow;


namespace rack {
namespace window {
struct Window;
namespace internal {


/** Returns whether the window is currently drawing an offscreen content
thumbnail. Per-window state; never process-wide.
*/
bool isOffscreenThumbnailRender(Window* window);
void setOffscreenThumbnailRender(Window* window, bool active);

/** Makes the window's OpenGL context current for an offscreen render.
Returns false (and sets `error`) when no capturable context is available,
for example in headless contexts, when an embedded editor is hidden, or when
an embedded editor is not being rendered on the calling thread.
On success, pass `prevContext` to leaveOffscreenCapture() when done.
*/
bool enterOffscreenCapture(Window* window, GLFWwindow** prevContext, std::string* error = NULL);
void leaveOffscreenCapture(Window* window, GLFWwindow* prevContext);


} // namespace internal
} // namespace window
} // namespace rack
