#pragma once

#include <pluginterfaces/gui/iplugview.h>
#include "ipc.h"

namespace rackvst3 {

/** Interface between the remote VST3 editor view in the DAW process and the
 * process-isolated proxy host (shared memory frames + control RPC).
 */
class ProxyEditorHost {
public:
	virtual ~ProxyEditorHost() {}
	virtual bool proxyAlive() const = 0;
	virtual ipc::SharedMapping* proxyShm() = 0;
	virtual bool proxyIsRestarting() const = 0;
	virtual bool proxySendEditorInput(const ipc::EditorInputRequest& request) = 0;
	virtual bool proxyEditorOpened(int width, int height, float contentScale) = 0;
	virtual void proxyEditorClosed() = 0;
	virtual bool proxyEditorResized(int width, int height, float contentScale) = 0;
	virtual void proxyEditorAddRef() = 0;
	virtual void proxyEditorRelease() = 0;
	virtual void proxyEditorViewOpened(Steinberg::IPlugView* view) = 0;
	virtual void proxyEditorViewClosed(Steinberg::IPlugView* view) = 0;
};

Steinberg::IPlugView* createProxyEditorView(ProxyEditorHost* host, int initialWidth, int initialHeight);
void detachProxyEditorView(Steinberg::IPlugView* view);
void requestProxyEditorViewSize(Steinberg::IPlugView* view, int width, int height);

} // namespace rackvst3
