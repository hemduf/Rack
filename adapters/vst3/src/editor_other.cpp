#include "editor.h"

namespace rackvst3 {

Steinberg::IPlugView* createEditorView(EditorHost* host) {
	(void) host;
	return nullptr;
}

void detachEditorView(Steinberg::IPlugView* view) {
	(void) view;
}

} // namespace rackvst3
