#pragma once

#include <pluginterfaces/gui/iplugview.h>

namespace rackvst3 {

class RackInstance;

/** Callback surface between the VST3 editor view and its plugin instance. */
class EditorHost {
public:
	virtual ~EditorHost() {}
	/** Returns the live Rack instance, or null when torn down.
	 * Editor callbacks run on the main thread; instance destruction detaches
	 * all views on the main thread first. Per-instance mutations are guarded
	 * by RackInstance::uiMutex(); audio/control state uses its own locks.
	 */
	virtual RackInstance* editorInstance() = 0;
	/** Refreshes the mapped parameter surface and notifies the host of UI edits. */
	virtual void editorRefreshParameters() = 0;
	virtual void editorAddRef() = 0;
	virtual void editorRelease() = 0;
	virtual void editorViewOpened(Steinberg::IPlugView* view) = 0;
	virtual void editorViewClosed(Steinberg::IPlugView* view) = 0;
};

Steinberg::IPlugView* createEditorView(EditorHost* host);
void detachEditorView(Steinberg::IPlugView* view);
/** Asks an open editor view to resize its host window to the given size. */
void requestEditorViewSize(Steinberg::IPlugView* view, int width, int height);
/** Destroys persistent editor resources (Window/OpenGL context/fonts) for an
 * instance. Must be called before the Rack context is deleted; dispatches to
 * the main thread when needed.
 */
void destroyEditorResources(RackInstance* instance);

} // namespace rackvst3
