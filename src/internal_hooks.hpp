#pragma once


struct NVGcontext;


namespace rack {
struct Context;


/** Internal per-context cleanup hooks called from Context::~Context().
These are private libRack symbols (never exposed through public plugin headers).
*/
namespace internal_hooks {


void releaseKeyboardContext(Context* context);
void releaseGamepadContext(Context* context);
void releasePanelContext(Context* context);
void releaseBrowserPreviewContext(Context* context);

/** Releases per-NVGcontext render caches owned by UI/script modules. */
void releaseScriptPanelRenderCaches(NVGcontext* vg);
void releaseNodalViewRenderCaches(NVGcontext* vg);


} // namespace internal_hooks
} // namespace rack
