#pragma once
#include <app/common.hpp>
#include <jansson.h>
#include <string>


namespace rack {
namespace app {
namespace doc {


struct Document;


/** In-process MCP (Model Context Protocol) server bound to a Document.
 *
 * The server listens on 127.0.0.1 and speaks newline-delimited JSON-RPC 2.0.
 * Requests are marshaled to the UI thread through Document::step() so every
 * tool runs against the live Document model with the same validation and
 * transactional safety as console/editor scripts.
 */
class McpServer {
public:
	struct Internal;
	Internal* internal;

	explicit McpServer(Document* document);
	~McpServer();

	/** UI thread: sync enable/port settings, then execute queued MCP jobs. */
	void step();
	/** Suspends/resumes the listener when no UI pump is driving Document::step. */
	void setUiActive(bool active);
	/** Per-document enable/port settings (overrides process-global defaults). */
	bool getEnabledSetting() const;
	void setEnabledSetting(bool enabled);
	int getPortSetting() const;
	void setPortSetting(int port);

	/** Requests a restart of the listener on the next step(). */
	void requestRestart();

	/** True when the TCP listener is active. */
	bool running() const;
	/** Actual bound port, or 0 when stopped. */
	int port() const;
	/** Path of the discovery JSON written for rack-mcp. */
	std::string discoveryPath() const;

	/** Returns a new reference to a status object. */
	json_t* statusJson() const;

	/** Parses and executes one newline-delimited JSON-RPC request on the UI thread.
	 * Returns true and fills responseOut when a response must be sent.
	 * Exposed for tests and local integrations.
	 */
	bool handleRequestLine(const std::string& line, std::string* responseOut);
};


} // namespace doc
} // namespace app
} // namespace rack
