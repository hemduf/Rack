#include "editor.h"

namespace rackvst3 {

Steinberg::IPlugView* createEditorView(EditorHost* host) {
	(void) host;
	return nullptr;
}

void detachEditorView(Steinberg::IPlugView* view) {
	(void) view;
}

void requestEditorViewSize(Steinberg::IPlugView* view, int width, int height) {
	(void) view;
	(void) width;
	(void) height;
}

void destroyEditorResources(RackInstance* instance) {
	(void) instance;
}

} // namespace rackvst3
