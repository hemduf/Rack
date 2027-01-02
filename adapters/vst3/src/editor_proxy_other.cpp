#include "editor_proxy.h"

namespace rackvst3 {

Steinberg::IPlugView* createProxyEditorView(ProxyEditorHost* host, int initialWidth, int initialHeight) {
	(void) host;
	(void) initialWidth;
	(void) initialHeight;
	return nullptr;
}

void detachProxyEditorView(Steinberg::IPlugView* view) {
	(void) view;
}

void requestProxyEditorViewSize(Steinberg::IPlugView* view, int width, int height) {
	(void) view;
	(void) width;
	(void) height;
}

} // namespace rackvst3
