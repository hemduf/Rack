#include <app/McpServer.hpp>
#include "AtomicFile.hpp"
#include <app/Document.hpp>
#include <app/ScriptRepository.hpp>
#include <app/ScriptPanel.hpp>
#include <app/ToolsUI.hpp>
#include <app/AudioAnalysis.hpp>
#include <app/CodeEditorModel.hpp>
#include <app/Subpatch.hpp>
#include <app/Scene.hpp>
#include <app/RackWidget.hpp>
#include <context.hpp>
#include <settings.hpp>
#include <asset.hpp>
#include <system.hpp>
#include <string.hpp>
#include <history.hpp>
#include <patch.hpp>
#include <engine/Engine.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined ARCH_WIN
	#define WIN32_LEAN_AND_MEAN
	#include <winsock2.h>
	#include <ws2tcpip.h>
	#include <process.h>
	typedef SOCKET McpSocket;
	static const McpSocket kInvalidMcpSocket = INVALID_SOCKET;
	static void mcpCloseSocket(McpSocket s) { if (s != INVALID_SOCKET) closesocket(s); }
	static int mcpGetPid() { return _getpid(); }
#else
	#include <sys/types.h>
	#include <sys/socket.h>
	#include <netinet/in.h>
	#include <arpa/inet.h>
	#include <sys/time.h>
	#include <sys/stat.h>
	#include <unistd.h>
	#include <errno.h>
	#include <fcntl.h>
	typedef int McpSocket;
	static const McpSocket kInvalidMcpSocket = -1;
	static void mcpCloseSocket(McpSocket s) { if (s >= 0) ::close(s); }
	static int mcpGetPid() { return (int) getpid(); }
#endif


namespace rack {
namespace app {
namespace doc {


static const char* kMcpProtocolVersion = "2025-06-18";
static const char* kMcpServerName = "Rack MCP";
static const size_t kMcpMaxRequestBytes = 32u * 1024u * 1024u;
static const size_t kMcpMaxAuthLineBytes = 4096;
static const size_t kMcpMaxBatchRequests = 64;
static const size_t kMcpMaxEditorBytes = 1024u * 1024u;
static const double kMcpUiJobTimeoutSeconds = 30.0;


////////////////////
// JSON helpers
////////////////////


static const char* jsonStr(json_t* obj, const char* key, const char* fallback = "") {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_string(v)) ? json_string_value(v) : fallback;
}


static int64_t jsonInt(json_t* obj, const char* key, int64_t fallback = 0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v)
		return fallback;
	if (json_is_integer(v))
		return json_integer_value(v);
	if (json_is_real(v))
		return (int64_t) json_number_value(v);
	if (json_is_boolean(v))
		return json_is_true(v) ? 1 : 0;
	return fallback;
}


static double jsonNum(json_t* obj, const char* key, double fallback = 0.0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return v && json_is_number(v) ? json_number_value(v) : fallback;
}


static bool jsonBool(json_t* obj, const char* key, bool fallback = false) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v)
		return fallback;
	if (json_is_boolean(v))
		return json_is_true(v);
	if (json_is_number(v))
		return json_number_value(v) != 0.0;
	return fallback;
}


static json_t* parseJsonText(const char* text, size_t length) {
	if (!text)
		return NULL;
	json_error_t error;
	return json_loadb(text, length, 0, &error);
}


static json_t* parseJsonLiteral(const char* text) {
	return text ? parseJsonText(text, std::strlen(text)) : NULL;
}


static bool secureEquals(const std::string& a, const std::string& b) {
	if (a.size() != b.size())
		return false;
	unsigned char diff = 0;
	for (size_t i = 0; i < a.size(); i++)
		diff |= (unsigned char) a[i] ^ (unsigned char) b[i];
	return diff == 0;
}


#if !defined ARCH_WIN
static bool mcpSetCloseOnExec(int fd) {
	int flags = fcntl(fd, F_GETFD);
	if (flags < 0)
		return false;
	return fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}
#endif


static std::string mcpTempPath(const std::string& path) {
	static std::atomic<unsigned> counter{0};
	unsigned n = counter.fetch_add(1, std::memory_order_relaxed);
	return path + ".tmp." + std::to_string(mcpGetPid()) + "." + std::to_string(n);
}


static std::string mcpInstanceKeyForDocument(Document* doc) {
	uintptr_t value = (uintptr_t) doc;
	char buf[32];
	std::snprintf(buf, sizeof(buf), "%llx", (unsigned long long) value);
	return std::string(buf);
}


static std::string mcpWithInstanceSuffix(const std::string& path, int pid, const std::string& instanceKey) {
	std::string suffix = "-" + std::to_string(pid) + "-" + instanceKey + ".json";
	const std::string ext = ".json";
	if (path.size() >= ext.size() &&
	    path.compare(path.size() - ext.size(), ext.size(), ext) == 0 &&
	    path.size() > ext.size()) {
		return path.substr(0, path.size() - ext.size()) + suffix;
	}
	return path + suffix;
}


/** Atomically writes a small file with owner-only permissions (POSIX). */
static bool writeDiscoveryFileSecure(const std::string& path, const std::string& data, std::string* error) {
#if !defined ARCH_WIN
	std::string tmp;
	int fd = -1;
	for (int attempt = 0; attempt < 16; attempt++) {
		tmp = mcpTempPath(path);
		fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (fd >= 0)
			break;
		if (errno != EEXIST)
			break;
	}
	if (fd < 0) {
		if (error)
			*error = "Could not write MCP discovery file: " + path;
		return false;
	}
	bool ok = true;
	size_t offset = 0;
	while (offset < data.size()) {
		ssize_t n = ::write(fd, data.data() + offset, data.size() - offset);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			ok = false;
			break;
		}
		if (n == 0) {
			ok = false;
			break;
		}
		offset += (size_t) n;
	}
	if (ok && ::fsync(fd) != 0)
		ok = false;
	if (::close(fd) != 0)
		ok = false;
	if (!ok) {
		::unlink(tmp.c_str());
		if (error)
			*error = "Could not write MCP discovery file: " + path;
		return false;
	}
	if (std::rename(tmp.c_str(), path.c_str()) != 0) {
		::unlink(tmp.c_str());
		if (error)
			*error = "Could not publish MCP discovery file: " + path;
		return false;
	}
	return true;
#else
	std::string tmp = mcpTempPath(path);
	{
		std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
		if (!out) {
			if (error)
				*error = "Could not write MCP discovery file: " + path;
			return false;
		}
		out.write(data.data(), (std::streamsize) data.size());
		if (!out.good()) {
			out.close();
			std::remove(tmp.c_str());
			if (error)
				*error = "Could not write MCP discovery file: " + path;
			return false;
		}
	}
	std::remove(path.c_str());
	if (std::rename(tmp.c_str(), path.c_str()) != 0) {
		std::remove(tmp.c_str());
		if (error)
			*error = "Could not publish MCP discovery file: " + path;
		return false;
	}
	return true;
#endif
}


/** Reads a regular file up to maxBytes without following symlinks on POSIX. */
static bool readSmallFile(const std::string& path, size_t maxBytes, std::string* out) {
#if !defined ARCH_WIN
	struct stat st;
	if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || (uint64_t) st.st_size > (uint64_t) maxBytes)
		return false;
	int fd = -1;
	do {
		fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	} while (fd < 0 && errno == EINTR);
	if (fd < 0)
		return false;
	std::string data;
	char buf[4096];
	bool ok = true;
	for (;;) {
		ssize_t n = ::read(fd, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			ok = false;
			break;
		}
		if (n == 0)
			break;
		if (data.size() + (size_t) n > maxBytes) {
			ok = false;
			break;
		}
		data.append(buf, (size_t) n);
	}
	::close(fd);
	if (!ok)
		return false;
	if (out)
		*out = std::move(data);
	return true;
#else
	std::ifstream in(path, std::ios::binary);
	if (!in)
		return false;
	std::string data;
	char buf[4096];
	while (in) {
		in.read(buf, sizeof(buf));
		std::streamsize n = in.gcount();
		if (n > 0) {
			if (data.size() + (size_t) n > maxBytes)
				return false;
			data.append(buf, (size_t) n);
		}
	}
	if (in.bad())
		return false;
	if (out)
		*out = std::move(data);
	return true;
#endif
}


static std::string dumpJson(json_t* value, int flags = JSON_COMPACT | JSON_REAL_PRECISION(9)) {
	if (!value)
		return "null";
	char* s = json_dumps(value, flags | JSON_ENCODE_ANY);
	if (!s)
		return "null";
	std::string out(s);
	std::free(s);
	return out;
}


static void copyArg(json_t* dst, json_t* src, const char* key, const char* dstKey = NULL) {
	json_t* v = src ? json_object_get(src, key) : NULL;
	if (!v)
		return;
	json_object_set_new(dst, dstKey ? dstKey : key, json_incref(v));
}


////////////////////
// Tool / resource schemas
////////////////////


static const char* kGuideText =
	"# Rack MCP\n"
	"\n"
	"You are connected to a live VCV Rack 2 patch through its Document model.\n"
	"All mutation tools are validated and undoable through Rack history.\n"
	"\n"
	"## Recommended workflow\n"
	"1. Call `rack_get_patch` to inspect the current patch (modules, cables, subpatches, panels, scripts, audioSources).\n"
	"2. Use `rack_list_models` or `rack_resolve_model` to find modules (queries support words, `tag:`, `plugin:`, `slug:`, `name:`).\n"
	"3. `rack_add_module` -> `rack_connect` -> `rack_set_param` to build and tune a patch.\n"
	"4. `rack_get_module` returns the module plus its parameters and ports. `rack_get_selection` returns selected modules/subpatches (ids and details).\n"
	"5. Use subpatch tools (`rack_group_modules`, `rack_add_virtual_port`, custom panels via `rack_set_panel`).\n"
	"6. For batch/procedural work use `rack_run_script` with AngelScript. Read the scripting API with\n"
	"   `rack_list_script_api` or resource `rack://api`; examples live in resource `rack://scripts`.\n"
	"7. Presentation mode: attach a full-surface root patch interface with `rack_set_presentation`\n"
	"   (script defines `buildPanel(Panel@ p)` using `p.width`/`p.height`; p.hp is not required),\n"
	"   inspect with `rack_get_presentation` (including `views`/`activeView`), control values with\n"
	"   `rack_set_presentation_value`, switch views with `rack_set_panel_view`, toggle the view with\n"
	"   `rack_set_presentation_active` (or F5 in Rack), and control automatic presentation mode on\n"
	"   patch load with `rack_set_presentation_open_on_load`. Build/edit interfaces visually with\n"
	"   the Panel Designer tools (`rack_get_panel_design`, `rack_create_panel_design`,\n"
	"   `rack_design_add_component`, `rack_design_add_macro`, `rack_design_add_audio_source`,\n"
	"   `rack_design_add_binding`, `rack_design_add_view`, `rack_open_panel_designer`).\n"
	"8. Audio analysis: list taps with `rack_list_audio_sources`, create/configure/release with\n"
	"   `rack_audio_source` (same API as `rack.audio`), and read measurements with `rack_audio_snapshot`.\n"
	"9. Debugging: `rack_editor_debug` starts/continues/steps/stops the AngelScript debugger on the\n"
	"   active editor buffer or a provided source and reports paused line, stack and variables.\n"
	"10. Tools and scripts: `rack_list_tools` lists user tools/examples with metadata, favorites,\n"
	"   recent usage and patch state; `rack_read_script`/`rack_write_script`/`rack_write_new_tool`/\n"
	"   `rack_duplicate_tool`/`rack_import_tool`/`rack_set_tool_metadata` manage My Tools;\n"
	"   `rack_use_tool` attaches and enables a tool in the patch, `rack_run_tool` runs it once;\n"
	"   `rack_sync_attached_script` refreshes a patch copy from its tool, `rack_save_attached_as_tool`\n"
	"   saves a patch script as a tool. `rack_editor_save` saves/applies the active editor buffer;\n"
	"   `rack_update_attached_script` enables/disables attached scripts or toggles autorun;\n"
	"   `rack_save_patch` persists the patch; `rack_undo`/`rack_redo` revert changes.\n"
	"11. Interfaces/screenshots: `rack_list_interfaces` / `rack_get_interface` inspect all UI\n"
	"   interfaces; `rack_navigate` switches between them (rack, nodal, split, presentation,\n"
	"   presentation-split, designer, browser, script, settings, tips; script tabs via tab);\n"
	"   `rack_screenshot` captures the VCV Rack window only (never the OS desktop).\n"
	"   `rack_get_patch_thumbnail` / `rack_get_selection_thumbnail` return bounded visual PNG thumbnails.\n"
	"\n"
	"## Safety\n"
	"- Prefer small, verifiable steps and inspect results with `rack_get_patch`/`rack_get_module`.\n"
	"- `rack_remove_module`, `rack_delete_script`, `rack_load_patch` and `rack_clear_panel` are destructive.\n"
	"- Panel scripts and patch-attached scripts are validated; errors are returned in tool results.\n"
	"- `rack_run_script` defaults to unprivileged mode; explicit script-file and save tools exist.\n"
	"\n"
	"## Other resources\n"
	"- `rack://patch`  current document snapshot JSON\n"
	"- `rack://api`    AngelScript API manifest JSON\n"
	"- `rack://scripts` user and example scripts\n"
	"- `rack://tools` tool catalog with metadata, recent and attached state\n"
	"- `rack://guide`  this document\n"
	"- `rack://script/{name}` source of a user/example script\n"
	"- `rack://status` MCP server status\n";


struct ToolSpec {
	const char* name;
	const char* title;
	const char* description;
	const char* schema;
	bool readOnly;
	bool destructive;
};


static const ToolSpec kTools[] = {
	{"rack_get_patch", "Get patch snapshot",
	 "Return the complete document snapshot: patch info, view state, modules, cables, subpatches, virtual ports, attached scripts, custom panel values and root presentation info.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_get_view", "Get view state", "Return current view mode, focus subpatch, selected module ids, selected subpatch ids and selection counts.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_get_selection", "Get selection", "Return the current selection: selected module ids and details, selected subpatch ids and details, counts and hasSelection.",
	 R"({"type":"object","properties":{"detailed":{"type":"boolean","default":true,"description":"Include full module and subpatch objects."}},"additionalProperties":false})", true, false},

	{"rack_get_interface", "Get current interface", "Return the current top-level interface, workspace/overlay state, presentation view and the list of available interfaces.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_list_interfaces", "List interfaces", "List all top-level interfaces (rack, nodal, split, presentation, presentation-split, designer, browser, script, tools, launcher, settings, tips) with availability, aliases and active state.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_navigate", "Navigate interface", "Switch the live UI to an interface by id or alias (e.g. rack, nodal, split, presentation, presentation-split, designer, browser, script, tools, launcher, settings, tips), or cycle with interface/name/target:'next'/'prev'. Optional tab for Scripting tabs (console/editor); legacy tools/library/patch tabs open the Tools manager. Optional view for a presentation page, page for Settings (appearance/interface/navigation/engine/modules/library or 0..5), and subpatchId/designerTarget for the Panel Designer. Navigating to designer on a script-authored panel falls back to the script editor (fallback:true in the result).",
	 R"({"type":"object","properties":{"interface":{"type":"string","description":"Interface id/alias, or next/prev to cycle."},"name":{"type":"string","description":"Alias for interface."},"target":{"type":"string","description":"Alias for interface when interface/name are omitted."},"tab":{"oneOf":[{"type":"string","enum":["console","editor","tools","patch","this-patch","library"]},{"type":"integer","minimum":0,"maximum":3}]},"view":{"type":"string","description":"Optional presentation view/page name."},"page":{"oneOf":[{"type":"string","enum":["appearance","interface","navigation","nav","camera","engine","audio","audio-engine","modules","library","libraries","providers","provider","plugins","updates"]},{"type":"integer","minimum":0,"maximum":5}]},"subpatchId":{"type":"integer","minimum":1,"description":"Optional group subpatch target for designer."},"designerTarget":{"type":"string","enum":["presentation","panel","subpatch","group"]}},"additionalProperties":false})", false, false},

	{"rack_screenshot", "Capture Rack screenshot", "Capture only the VCV Rack application window framebuffer as PNG (never the OS desktop). Returns MCP image content plus structured metadata/base64; optional path saves the PNG.",
	 R"({"type":"object","properties":{"path":{"type":"string","description":"Optional PNG file path to save the Rack window screenshot."},"includeData":{"type":"boolean","default":true,"description":"Include base64 PNG data in the result."}},"additionalProperties":false})", false, false},

	{"rack_get_patch_thumbnail", "Get patch thumbnail", "Return the saved or newly rendered visual thumbnail of the current patch (modules + cables, no UI chrome) as PNG. With path, read the thumbnail from a .vcv archive without loading the patch. Returns MCP image content plus metadata/base64 (no image when includeData:false).",
	 R"({"type":"object","properties":{"path":{"type":"string","description":"Optional .vcv patch path to read the archived thumbnail from."},"includeData":{"type":"boolean","default":true,"description":"Include base64 PNG data in the result."}},"additionalProperties":false})", true, false},

	{"rack_get_selection_thumbnail", "Get selection thumbnail", "Return a visual PNG thumbnail of the current module selection, a .vcvs selection file (source file), or selection JSON on the clipboard (source clipboard). Returns MCP image content plus metadata/base64.",
	 R"({"type":"object","properties":{"source":{"type":"string","enum":["current","file","clipboard"],"default":"current"},"path":{"type":"string","description":"Selection .vcvs path when source is file."},"includeData":{"type":"boolean","default":true,"description":"Include base64 PNG data in the result."}},"additionalProperties":false})", true, false},

	{"rack_monad_list", "List monad groups", "List monadic module groups in the current patch: id, model, member/leader ids, sharedParams mask and syncOutputs. Optional model query filters plugin/model/slug/name.",
	 R"({"type":"object","properties":{"model":{"type":"string","description":"Optional model/plugin/slug/name filter."}},"additionalProperties":false})", true, false},

	{"rack_monad_get", "Get module monad info", "Return a module's monad link status, group id, member ids/count, sharedParams and syncOutputs.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"}},"required":["moduleId"],"additionalProperties":false})", true, false},

	{"rack_monad_create", "Create monad", "Create a monad group for a module. The shared parameter mask is empty by default; pass sharedParams to share specific parameter indices.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"sharedParams":{"type":"array","items":{"type":"integer"},"description":"Optional parameter indices to share."}},"required":["moduleId"],"additionalProperties":false})", false, false},

	{"rack_monad_create_from_selection", "Create monad from selection", "Create a monad from the current rack selection (or optional moduleIds). All modules must share the same model; linked selected modules are moved into the new group as one undoable history action.",
	 R"({"type":"object","properties":{"moduleIds":{"type":"array","items":{"type":"integer"},"description":"Optional module ids; defaults to the current rack selection."}},"additionalProperties":false})", false, false},

	{"rack_monad_join", "Join monad", "Join a module to an existing same-model monad group id; only parameters in the group's shared mask are snapshotted from the leader.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"monadId":{"type":"string"}},"required":["moduleId","monadId"],"additionalProperties":false})", false, false},
	{"rack_monad_rename", "Rename monad", "Rename a module's monad group. Names are persisted on members and exposed in Document/JSON; an empty name resets the generated readable name.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"name":{"type":"string"}},"required":["moduleId","name"],"additionalProperties":false})", false, false},

	{"rack_monad_unlink", "Unlink monad", "Unlink a module from its monad group, leaving parameter values unchanged and removing the group if it becomes empty.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"}},"required":["moduleId"],"additionalProperties":false})", false, false},

	{"rack_monad_set_shared_params", "Set shared monad parameters", "Replace the monad group's shared-parameter mask with the given parameter indices. Newly shared parameters snapshot the leader value to all members; removed ones keep their values and become independent.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"sharedParams":{"type":"array","items":{"type":"integer"}}},"required":["moduleId","sharedParams"],"additionalProperties":false})", false, false},

	{"rack_monad_set_param_shared", "Share monad parameter", "Enable/disable sharing a single parameter. Sharing an unlinked module's parameter creates a monad; enabling snapshots the leader value, disabling stops propagation and keeps values.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"param":{"oneOf":[{"type":"string"},{"type":"integer"}],"description":"Parameter name, label or index."},"shared":{"type":"boolean"}},"required":["moduleId","param","shared"],"additionalProperties":false})", false, false},

	{"rack_monad_set_sync_outputs", "Sync monad outputs", "Enable/disable synchronized output mirroring for a module's monad group (leader output voltages copied to followers before cables transfer).",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"enabled":{"type":"boolean"}},"required":["moduleId","enabled"],"additionalProperties":false})", false, false},

	{"rack_set_view_mode", "Set view mode", "Switch between Eurorack (0), Nodal (1) and Split (2).",
	 R"({"type":"object","properties":{"mode":{"type":"integer","enum":[0,1,2],"description":"0 Eurorack, 1 Nodal, 2 Split"}},"required":["mode"],"additionalProperties":false})", false, false},

	{"rack_focus_subpatch", "Focus subpatch", "Navigate into a subpatch (0 returns to root).",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer","minimum":0}},"required":["subpatchId"],"additionalProperties":false})", false, false},

	{"rack_fit_view", "Fit view", "Zoom/fit the current view to the modules.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", false, false},

	{"rack_select_modules", "Select modules", "Replace selection with the given module ids.",
	 R"({"type":"object","properties":{"moduleIds":{"type":"array","items":{"type":"integer"}}},"required":["moduleIds"],"additionalProperties":false})", false, false},

	{"rack_deselect_all", "Deselect all", "Clear module and subpatch selection.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", false, false},

	{"rack_select_all", "Select all modules", "Select all root modules in the current view.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", false, false},

	{"rack_list_models", "Search models", "Search installed module models. Query supports words and filters plugin:, tag:, slug:, name:.",
	 R"({"type":"object","properties":{"query":{"type":"string","description":"Search query, e.g. 'VCO' or 'tag:oscillator'"},"limit":{"type":"integer","minimum":1,"maximum":500,"default":100}},"additionalProperties":false})", true, false},

	{"rack_resolve_model", "Resolve model", "Resolve one model query (e.g. 'Core:Notes' or 'VCO-1') and return its metadata.",
	 R"({"type":"object","properties":{"query":{"type":"string"}},"required":["query"],"additionalProperties":false})", true, false},

	{"rack_list_modules", "List modules", "List modules in the patch, optionally filtered by query, subpatch and deep subtree.",
	 R"({"type":"object","properties":{"query":{"type":"string"},"subpatchId":{"type":"integer"},"deep":{"type":"boolean","default":false}},"additionalProperties":false})", true, false},

	{"rack_get_module", "Get module", "Return one module with its full parameter and port details.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"}},"required":["moduleId"],"additionalProperties":false})", true, false},

	{"rack_add_module", "Add module", "Create a module from a model query (plugin:slug or model name) or explicit plugin+slug, optionally positioned and placed in a subpatch.",
	 R"({"type":"object","properties":{"model":{"type":"string","description":"Model query, e.g. 'Fundamental:VCO-1' or 'VCO-1'"},"plugin":{"type":"string"},"slug":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"nodalX":{"type":"number"},"nodalY":{"type":"number"},"subpatchId":{"type":"integer"}},"additionalProperties":false})", false, false},

	{"rack_remove_module", "Remove module", "Remove a module and disconnect its cables (undoable).",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"}},"required":["moduleId"],"additionalProperties":false})", false, true},

	{"rack_get_param", "Get parameter", "Get a module parameter by name, label or integer index.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"param":{"oneOf":[{"type":"string"},{"type":"integer"}]}},"required":["moduleId","param"],"additionalProperties":false})", true, false},

	{"rack_set_param", "Set parameter", "Set a module parameter by name/label/index. Provide either raw value or scaled 0..1 value.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"param":{"oneOf":[{"type":"string"},{"type":"integer"}]},"value":{"type":"number","description":"Raw parameter value"},"scaled":{"type":"number","minimum":0,"maximum":1,"description":"Normalized 0..1 value"}},"required":["moduleId","param"],"additionalProperties":false})", false, false},

	{"rack_list_params", "List parameters", "List all parameters of a module.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"}},"required":["moduleId"],"additionalProperties":false})", true, false},

	{"rack_set_module_bypass", "Bypass module", "Bypass or unbypass a module.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"bypassed":{"type":"boolean"}},"required":["moduleId","bypassed"],"additionalProperties":false})", false, false},

	{"rack_move_module", "Move module", "Move a module in the Eurorack view (x,y) and/or Nodal view (nodalX,nodalY).",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"x":{"type":"number"},"y":{"type":"number"},"nodalX":{"type":"number"},"nodalY":{"type":"number"}},"required":["moduleId"],"additionalProperties":false})", false, false},

	{"rack_list_cables", "List cables", "List all complete cables with endpoints and color.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_connect", "Connect cable", "Connect an output port to an input port. Ports can be names/labels or integer indices. By default replaces cables on the input.",
	 R"({"type":"object","properties":{"outputModuleId":{"type":"integer"},"outputPort":{"oneOf":[{"type":"string"},{"type":"integer"}]},"inputModuleId":{"type":"integer"},"inputPort":{"oneOf":[{"type":"string"},{"type":"integer"}]},"color":{"type":"string","description":"#RRGGBB or #RRGGBBAA"},"replace":{"type":"boolean","default":true}},"required":["outputModuleId","outputPort","inputModuleId","inputPort"],"additionalProperties":false})", false, false},

	{"rack_disconnect_cable", "Disconnect cable", "Remove a cable by cable id.",
	 R"({"type":"object","properties":{"cableId":{"type":"integer"}},"required":["cableId"],"additionalProperties":false})", false, true},

	{"rack_disconnect_port", "Disconnect port", "Disconnect all cables from one module port.",
	 R"({"type":"object","properties":{"moduleId":{"type":"integer"},"port":{"oneOf":[{"type":"string"},{"type":"integer"}]},"isInput":{"type":"boolean","default":true}},"required":["moduleId","port"],"additionalProperties":false})", false, true},

	{"rack_list_subpatches", "List subpatches", "List all groups/subpatches with counts, collapsed state, panel metadata and errors.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_get_subpatch", "Get subpatch", "Return one subpatch by id.",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"}},"required":["subpatchId"],"additionalProperties":false})", true, false},

	{"rack_group_modules", "Group modules", "Group module ids into a new subpatch/group.",
	 R"({"type":"object","properties":{"moduleIds":{"type":"array","items":{"type":"integer"}},"name":{"type":"string"},"parentId":{"type":"integer"}},"required":["moduleIds"],"additionalProperties":false})", false, false},

	{"rack_ungroup_subpatch", "Ungroup subpatch", "Ungroup a subpatch, returning its modules to its parent.",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"}},"required":["subpatchId"],"additionalProperties":false})", false, true},

	{"rack_update_subpatch", "Update subpatch", "Rename, recolor or collapse/expand a subpatch.",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"},"name":{"type":"string"},"color":{"type":"string","description":"#RRGGBB"},"collapsed":{"type":"boolean"}},"required":["subpatchId"],"additionalProperties":false})", false, false},

	{"rack_move_modules_to_subpatch", "Move modules to subpatch", "Move module ids into a subpatch (0 for root).",
	 R"({"type":"object","properties":{"moduleIds":{"type":"array","items":{"type":"integer"}},"subpatchId":{"type":"integer"}},"required":["moduleIds","subpatchId"],"additionalProperties":false})", false, false},

	{"rack_list_virtual_ports", "List virtual ports", "List virtual boundary ports, optionally for one subpatch.",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"}},"additionalProperties":false})", true, false},

	{"rack_add_virtual_port", "Add virtual port", "Expose a module port as a virtual port on a subpatch.",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"},"moduleId":{"type":"integer"},"port":{"oneOf":[{"type":"string"},{"type":"integer"}]},"isInput":{"type":"boolean","default":true},"name":{"type":"string"}},"required":["subpatchId","moduleId","port"],"additionalProperties":false})", false, false},

	{"rack_remove_virtual_port", "Remove virtual port", "Remove a virtual port and its targets.",
	 R"({"type":"object","properties":{"virtualPortId":{"type":"integer"}},"required":["virtualPortId"],"additionalProperties":false})", false, true},

	{"rack_rename_virtual_port", "Rename virtual port", "Rename a virtual port.",
	 R"({"type":"object","properties":{"virtualPortId":{"type":"integer"},"name":{"type":"string"}},"required":["virtualPortId","name"],"additionalProperties":false})", false, false},

	{"rack_add_virtual_port_target", "Add virtual port target", "Add a target module port to a virtual port.",
	 R"({"type":"object","properties":{"virtualPortId":{"type":"integer"},"moduleId":{"type":"integer"},"port":{"oneOf":[{"type":"string"},{"type":"integer"}]}},"required":["virtualPortId","moduleId","port"],"additionalProperties":false})", false, false},

	{"rack_remove_virtual_port_target", "Remove virtual port target", "Remove a target module port from a virtual port.",
	 R"({"type":"object","properties":{"virtualPortId":{"type":"integer"},"moduleId":{"type":"integer"},"port":{"oneOf":[{"type":"string"},{"type":"integer"}]}},"required":["virtualPortId","moduleId","port"],"additionalProperties":false})", false, false},

	{"rack_set_panel", "Set custom panel", "Attach an AngelScript custom panel to a group by repository script name or inline source. The script must set p.hp.",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"},"script":{"type":"string","description":"User or example script name, e.g. custom_panel.as"},"source":{"type":"string","description":"Inline AngelScript panel source"},"name":{"type":"string"},"hp":{"type":"integer","minimum":1,"maximum":128}},"required":["subpatchId"],"additionalProperties":false})", false, false},

	{"rack_get_panel", "Get custom panel", "Return a group's custom panel metadata, source, values and build error.",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"}},"required":["subpatchId"],"additionalProperties":false})", true, false},

	{"rack_clear_panel", "Clear custom panel", "Remove the custom panel from a group.",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"}},"required":["subpatchId"],"additionalProperties":false})", false, true},

	{"rack_set_panel_value", "Set panel value", "Set a panel macro/component value (0..1) by name.",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"},"name":{"type":"string"},"value":{"type":"number","minimum":0,"maximum":1}},"required":["subpatchId","name","value"],"additionalProperties":false})", false, false},

	{"rack_get_panel_value", "Get panel value", "Get a panel macro/component value by name.",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"},"name":{"type":"string"}},"required":["subpatchId","name"],"additionalProperties":false})", true, false},

	{"rack_set_panel_hp", "Set panel HP", "Set a group panel width in HP (the panel script also sets p.hp).",
	 R"({"type":"object","properties":{"subpatchId":{"type":"integer"},"hp":{"type":"integer","minimum":1,"maximum":128}},"required":["subpatchId","hp"],"additionalProperties":false})", false, false},

	{"rack_reload_panels", "Reload panels", "Rebuild all custom panel and root presentation instances.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", false, false},

	{"rack_get_presentation", "Get presentation panel", "Return the root patch presentation panel metadata, source, values, build state, error and active view state.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_set_presentation", "Set presentation panel", "Attach or update the full-surface root patch presentation interface from a repository script name or inline source. The script defines buildPanel(Panel@ p) and can use p.width/p.height (p.hp is not required).",
	 R"({"type":"object","properties":{"script":{"type":"string","description":"User or example script name, e.g. presentation.as"},"source":{"type":"string","description":"Inline AngelScript presentation source"},"name":{"type":"string"}},"additionalProperties":false})", false, false},

	{"rack_clear_presentation", "Clear presentation panel", "Remove the root patch presentation interface and exit presentation mode.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", false, true},

	{"rack_set_presentation_value", "Set presentation value", "Set a root presentation panel macro/component value (0..1) by name.",
	 R"({"type":"object","properties":{"name":{"type":"string"},"value":{"type":"number","minimum":0,"maximum":1}},"required":["name","value"],"additionalProperties":false})", false, false},

	{"rack_get_presentation_value", "Get presentation value", "Get a root presentation panel macro/component value by name.",
	 R"({"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", true, false},

	{"rack_set_presentation_active", "Toggle presentation mode", "Show or hide the full-surface presentation view for the current root patch.",
	 R"({"type":"object","properties":{"active":{"type":"boolean"}},"required":["active"],"additionalProperties":false})", false, false},

	{"rack_set_presentation_open_on_load", "Set presentation open on load", "Set the saved openOnLoad flag on the root presentation so loading this patch enters presentation mode automatically (undoable).",
	 R"({"type":"object","properties":{"openOnLoad":{"type":"boolean"}},"required":["openOnLoad"],"additionalProperties":false})", false, false},
	{"rack_get_panel_design", "Get panel design", "Return the WYSIWYG design model (JSON layout with views, components, macros and bindings) for the root presentation (default) or a group panel, together with generated source and build state.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"}},"additionalProperties":false})", true, false},

	{"rack_set_panel_design", "Set panel design", "Replace a panel/presentation design with a full design JSON object or string. Validates, generates the AngelScript buildPanel source, stores it in the patch (undoable) and reloads the panel.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"design":{"oneOf":[{"type":"object"},{"type":"string"}]}},"required":["design"],"additionalProperties":false})", false, false},

	{"rack_create_panel_design", "Create panel design", "Create a new empty editable design (default canvas size for presentation, panel HP for groups) and generate its script.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"}},"additionalProperties":false})", false, false},

	{"rack_design_add_component", "Add design component", "Add a component to the current design view. Kinds: knob, slider, button, toggle, label, led, meter, display, custom, audio monitors (oscilloscope, waveform, spectrum, spectrogram, loudness, vu, stereometer).",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"view":{"type":"string"},"kind":{"type":"string","enum":["knob","slider","button","toggle","label","led","meter","display","custom","image","filmstrip","oscilloscope","waveform","spectrum","spectrogram","loudness","vu","stereometer"]},"name":{"type":"string"},"label":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"w":{"type":"number"},"h":{"type":"number"},"radius":{"type":"number"},"fontSize":{"type":"number"},"value":{"type":"number"},"color":{"type":"string"},"background":{"type":"string"},"macro":{"type":"string"},"viewTarget":{"type":"string"},"horizontal":{"type":"boolean"},"visible":{"type":"boolean"},"enabled":{"type":"boolean"},"locked":{"type":"boolean"},"asset":{"type":"string"},"frames":{"type":"integer","minimum":1,"maximum":256},"columns":{"type":"integer","minimum":1,"maximum":256},"rows":{"type":"integer","minimum":1,"maximum":256},"behavior":{"type":"string","enum":["static","knob","slider","toggle","button"]},"fit":{"type":"string","enum":["stretch","contain","cover"]},"opacity":{"type":"number","minimum":0,"maximum":1},"invert":{"type":"boolean"},"source":{"type":"string"},"scale":{"type":"string","enum":["log","linear","mel"]},"fftSize":{"type":"integer","minimum":1024,"maximum":16384},"smoothing":{"type":"number","minimum":0,"maximum":0.999},"displayMode":{"type":"string"},"trigger":{"type":"string","enum":["free","zero-crossing","pitch-follow"]},"cycles":{"type":"integer","minimum":1,"maximum":8},"colorMode":{"type":"string","enum":["static","rgb","multiband"]},"orientation":{"type":"string","enum":["horizontal","vertical"]},"tilt":{"type":"number"},"historyColumns":{"type":"integer","minimum":16,"maximum":256},"calDb":{"type":"number"},"overlay":{"type":"string"},"peakHistory":{"type":"boolean"},"waveformLoop":{"type":"boolean"},"waveformSpeed":{"type":"number"},"moduleId":{"type":"integer"},"portId":{"type":"integer"},"channelMode":{"type":"string","enum":["mono","left","right","mid","side","stereo"]}},"required":["kind"],"additionalProperties":false})", false, false},

	{"rack_design_update_component", "Update design component", "Update fields of a component in the design (label, geometry, colors, value, macro binding, viewTarget, visible, enabled, horizontal); newName renames it.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"newName":{"type":"string"},"label":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"},"w":{"type":"number"},"h":{"type":"number"},"radius":{"type":"number"},"fontSize":{"type":"number"},"value":{"type":"number"},"color":{"type":"string"},"background":{"type":"string"},"macro":{"type":"string"},"viewTarget":{"type":"string"},"horizontal":{"type":"boolean"},"visible":{"type":"boolean"},"enabled":{"type":"boolean"},"locked":{"type":"boolean"},"asset":{"type":"string"},"frames":{"type":"integer","minimum":1,"maximum":256},"columns":{"type":"integer","minimum":1,"maximum":256},"rows":{"type":"integer","minimum":1,"maximum":256},"behavior":{"type":"string","enum":["static","knob","slider","toggle","button"]},"fit":{"type":"string","enum":["stretch","contain","cover"]},"opacity":{"type":"number","minimum":0,"maximum":1},"invert":{"type":"boolean"},"source":{"type":"string"},"scale":{"type":"string","enum":["log","linear","mel"]},"fftSize":{"type":"integer","minimum":1024,"maximum":16384},"smoothing":{"type":"number","minimum":0,"maximum":0.999},"displayMode":{"type":"string"},"trigger":{"type":"string","enum":["free","zero-crossing","pitch-follow"]},"cycles":{"type":"integer","minimum":1,"maximum":8},"colorMode":{"type":"string","enum":["static","rgb","multiband"]},"orientation":{"type":"string","enum":["horizontal","vertical"]},"tilt":{"type":"number"},"historyColumns":{"type":"integer","minimum":16,"maximum":256},"calDb":{"type":"number"},"overlay":{"type":"string"},"peakHistory":{"type":"boolean"},"waveformLoop":{"type":"boolean"},"waveformSpeed":{"type":"number"},"moduleId":{"type":"integer"},"portId":{"type":"integer"},"channelMode":{"type":"string","enum":["mono","left","right","mid","side","stereo"]}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_design_remove_component", "Remove design component", "Remove a component from the design by name.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, true},

	{"rack_design_add_macro", "Add design macro", "Add a panel-level macro (virtual 0..1 control) to the design.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"value":{"type":"number","minimum":0,"maximum":1}},"additionalProperties":false})", false, false},

	{"rack_design_update_macro", "Update design macro", "Update a macro name/value; newName renames it and updates component references.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"newName":{"type":"string"},"value":{"type":"number","minimum":0,"maximum":1}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_design_remove_macro", "Remove design macro", "Remove a macro and clear component bindings to it.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, true},

	{"rack_design_add_binding", "Add design binding", "Add a parameter binding to a component or macro. Empty module + param uses bindParam (first module in scope); module query uses bind; moduleId uses bindId.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"owner":{"type":"string","enum":["component","macro"],"default":"component"},"name":{"type":"string"},"module":{"type":"string"},"moduleId":{"type":"integer"},"param":{"type":"string"},"min":{"type":"number"},"max":{"type":"number"}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_design_update_binding", "Update design binding", "Update a binding by index on a component or macro.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"owner":{"type":"string","enum":["component","macro"],"default":"component"},"name":{"type":"string"},"index":{"type":"integer","minimum":0},"module":{"type":"string"},"moduleId":{"type":"integer"},"param":{"type":"string"},"min":{"type":"number"},"max":{"type":"number"}},"required":["name","index"],"additionalProperties":false})", false, false},

	{"rack_design_remove_binding", "Remove design binding", "Remove a binding by index from a component or macro.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"owner":{"type":"string","enum":["component","macro"],"default":"component"},"name":{"type":"string"},"index":{"type":"integer","minimum":0}},"required":["name","index"],"additionalProperties":false})", false, true},

	{"rack_design_add_view", "Add design view", "Add a named view/page to the design (max 16).",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"}},"additionalProperties":false})", false, false},

	{"rack_design_rename_view", "Rename design view", "Rename a view and update component viewTarget references.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"newName":{"type":"string"}},"required":["name","newName"],"additionalProperties":false})", false, false},

	{"rack_design_remove_view", "Remove design view", "Remove a view (and its components); at least one view must remain.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, true},

	{"rack_design_update", "Update design panel", "Update panel design metadata: title, background, accent, hp (group panels), canvasWidth/canvasHeight (presentation reference size).",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"title":{"type":"string"},"background":{"type":"string"},"accent":{"type":"string"},"hp":{"type":"integer","minimum":1,"maximum":128},"canvasWidth":{"type":"number"},"canvasHeight":{"type":"number"}},"additionalProperties":false})", false, false},

	{"rack_design_add_asset", "Add design asset", "Embed a base64 image asset (PNG/JPEG/BMP/GIF) in the design assets table.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"id":{"type":"string"},"name":{"type":"string"},"format":{"type":"string"},"width":{"type":"number"},"height":{"type":"number"},"data":{"type":"string"}},"required":["data","width","height"],"additionalProperties":false})", false, false},

	{"rack_design_remove_asset", "Remove design asset", "Remove an unused image asset from the design.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"id":{"type":"string"}},"required":["id"],"additionalProperties":false})", false, true},

	{"rack_design_move_layer", "Move design layer", "Move a component/layer within a view or into another view at an index.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"view":{"type":"string"},"index":{"type":"integer","minimum":0}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_design_move_component", "Move design component to view", "Move a component to another view.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"view":{"type":"string"}},"required":["name","view"],"additionalProperties":false})", false, false},

	{"rack_design_duplicate_component", "Duplicate design component", "Duplicate a component with a new unique name.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"newName":{"type":"string"},"view":{"type":"string"},"x":{"type":"number"},"y":{"type":"number"}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_design_duplicate_view", "Duplicate design view", "Duplicate a view and its components with unique names.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"newName":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_design_move_view", "Move design view", "Reorder a view in the view list.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"index":{"type":"integer","minimum":0}},"required":["name","index"],"additionalProperties":false})", false, false},

	{"rack_design_add_audio_source", "Add design audio source", "Add a named audio tap entry to the design audioSources[] table (max 16). Audio monitor components reference it by source name.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"label":{"type":"string"},"moduleId":{"type":"integer"},"portId":{"type":"integer"},"portName":{"type":"string"},"channelMode":{"type":"string","enum":["mono","left","right","mid","side","stereo"]}},"additionalProperties":false})", false, false},

	{"rack_design_update_audio_source", "Update design audio source", "Update a design audioSources[] entry: rename (updates component references), label, port binding or channel mode.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"},"newName":{"type":"string"},"label":{"type":"string"},"moduleId":{"type":"integer"},"portId":{"type":"integer"},"portName":{"type":"string"},"channelMode":{"type":"string","enum":["mono","left","right","mid","side","stereo"]}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_design_remove_audio_source", "Remove design audio source", "Remove an audio source entry from the design audioSources[] table.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, true},

	{"rack_set_panel_view", "Set panel view", "Switch the active view/page of the presentation (default) or a group panel.",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"},"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_open_panel_designer", "Open panel designer", "Open the WYSIWYG Panel Designer overlay for the presentation (default) or a group panel. Script-authored panels without a design model open in the script editor instead (scriptEditor:true).",
	 R"({"type":"object","properties":{"target":{"type":"string","enum":["presentation","panel"]},"subpatchId":{"type":"integer"}},"additionalProperties":false})", false, false},

	{"rack_close_panel_designer", "Close panel designer", "Close the Panel Designer overlay.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", false, false},

	{"rack_list_scripts", "List scripts", "List user tools, examples, and patch-attached scripts with metadata, favorites, recent state and patch status.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_list_tools", "List tools", "List the tool catalog: My Tools, bundled examples, metadata, recently used names, and attached patch scripts (without source).",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_set_tool_metadata", "Set tool metadata", "Update a tool's description, tags and/or favorite flag (privileged writes to .script-meta.json). Omitted fields are preserved.",
	 R"({"type":"object","properties":{"name":{"type":"string"},"description":{"type":"string"},"tags":{"type":"string"},"favorite":{"type":"boolean"}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_duplicate_tool", "Duplicate tool", "Duplicate a user tool or bundled example as a new unique user tool; returns the created tool name.",
	 R"({"type":"object","properties":{"name":{"type":"string"},"builtin":{"type":"boolean","default":false,"description":"True when duplicating a bundled example."}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_write_new_tool", "Write new tool", "Create a new user tool with a unique name derived from name (never overwrites); returns the created name.",
	 R"({"type":"object","properties":{"name":{"type":"string","description":"Preferred base name."},"source":{"type":"string"}},"required":["source"],"additionalProperties":false})", false, false},

	{"rack_import_tool", "Import tool", "Import an external .as file as a new unique user tool; returns the created name.",
	 R"({"type":"object","properties":{"path":{"type":"string"}},"required":["path"],"additionalProperties":false})", false, false},

	{"rack_use_tool", "Use tool in patch", "Activate a tool in the current patch: duplicates examples into My Tools, attaches the script, enables it (running once) and records recent usage.",
	 R"({"type":"object","properties":{"name":{"type":"string"},"builtin":{"type":"boolean","default":false},"autorun":{"type":"boolean","description":"Optional autorun flag for the attached script."}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_sync_attached_script", "Sync attached script", "Refresh an attached patch script's source from its user tool file on disk and clear its runtime error state.",
	 R"({"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_save_attached_as_tool", "Save attached script as tool", "Save an attached patch script's source as a new unique user tool and rename the attachment to the created tool name.",
	 R"({"type":"object","properties":{"name":{"type":"string"},"newName":{"type":"string","description":"Preferred base name for the new tool."}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_run_tool", "Run tool", "Run a saved user tool or bundled example once against the live document without attaching it. Records recent usage; privileged defaults to false.",
	 R"({"type":"object","properties":{"name":{"type":"string"},"builtin":{"type":"boolean","default":false},"privileged":{"type":"boolean","default":false},"timeoutMs":{"type":"integer","minimum":50,"maximum":10000,"default":1500}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_read_script", "Read script", "Read a user script or bundled example.",
	 R"({"type":"object","properties":{"name":{"type":"string"},"builtin":{"type":"boolean","default":false}},"required":["name"],"additionalProperties":false})", true, false},

	{"rack_write_script", "Write script", "Create or overwrite a user tool in My tools.",
	 R"({"type":"object","properties":{"name":{"type":"string"},"source":{"type":"string"}},"required":["name","source"],"additionalProperties":false})", false, false},

	{"rack_delete_script", "Delete script", "Delete a user script.",
	 R"({"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, true},

	{"rack_rename_script", "Rename script", "Rename a user script.",
	 R"({"type":"object","properties":{"oldName":{"type":"string"},"newName":{"type":"string"}},"required":["oldName","newName"],"additionalProperties":false})", false, false},

	{"rack_copy_example_script", "Copy example script", "Copy a bundled example into My tools under a unique non-overwriting name (returns the created name).",
	 R"({"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_list_attached_scripts", "List attached scripts", "List scripts attached to the current patch.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_attach_script", "Attach script", "Attach a tool or example to the current patch as a patch script (disabled until enabled).",
	 R"({"type":"object","properties":{"name":{"type":"string"},"autorun":{"type":"boolean","default":false},"builtin":{"type":"boolean","default":false}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_detach_script", "Detach script", "Detach a script from the current patch.",
	 R"({"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, true},

	{"rack_update_attached_script", "Update attached script", "Enable/disable or toggle autorun on a script attached to the current patch. Enabling validates and runs the script once (stays disabled on error).",
	 R"({"type":"object","properties":{"name":{"type":"string"},"enabled":{"type":"boolean"},"autorun":{"type":"boolean"}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_list_script_api", "List script API", "Return the AngelScript API manifest (types, methods, functions) with optional filter.",
	 R"({"type":"object","properties":{"query":{"type":"string"},"category":{"type":"string"},"limit":{"type":"integer","minimum":1,"maximum":1000,"default":200}},"additionalProperties":false})", true, false},

	{"rack_editor_state", "Read editor state", "Return the active Scripts & tools editor buffer (text, cursor, selection, diagnostics, tabs, dirty state, editing context and source of truth).",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_editor_diagnostics", "Read editor diagnostics", "Return the last diagnostics shown by the Script Panel editor for the active buffer.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_editor_check", "Check script buffer", "Compile the active editor buffer (or provided source) without executing it and return structured diagnostics.",
	 R"({"type":"object","properties":{"source":{"type":"string"},"filename":{"type":"string"},"mode":{"type":"string","enum":["script","panel"]}},"additionalProperties":false})", true, false},

	{"rack_editor_open", "Open script in editor", "Open a user tool or bundled example in a Scripts & tools editor tab.",
	 R"({"type":"object","properties":{"name":{"type":"string"}},"required":["name"],"additionalProperties":false})", false, false},

	{"rack_editor_apply_edit", "Edit active buffer", "Replace the active Script Panel editor buffer text, or replace a [start, length) byte range with text. The edit is undoable.",
	 R"({"type":"object","properties":{"source":{"type":"string"},"start":{"type":"integer","minimum":0},"length":{"type":"integer","minimum":0},"text":{"type":"string"}},"additionalProperties":false})", false, false},

	{"rack_editor_save", "Save editor buffer", "Save the active editor buffer to My tools (optional name) or apply it when editing a panel/presentation interface source.",
	 R"({"type":"object","properties":{"name":{"type":"string"}},"additionalProperties":false})", false, false},

	{"rack_editor_debug", "Debug script", "Control the AngelScript debugger: start (active editor buffer or source, optional breakpoints), continue, stepOver, stepInto, stepOut, stop, or read state (paused line, stack, variables).",
	 R"({"type":"object","properties":{"action":{"type":"string","enum":["start","continue","stepOver","stepInto","stepOut","stop","state"]},"source":{"type":"string"},"filename":{"type":"string"},"breakpoints":{"type":"array","items":{"type":"integer","minimum":1}},"privileged":{"type":"boolean","default":false}},"required":["action"],"additionalProperties":false})", false, false},

	{"rack_run_script", "Run AngelScript", "Run AngelScript against the live document. Modes: console (snippet or main/onLoad) or script (script file main/onLoad). Runs on the UI thread with timeout and rollback on error.",
	 R"({"type":"object","properties":{"source":{"type":"string"},"filename":{"type":"string","default":"mcp"},"mode":{"type":"string","enum":["console","script"],"default":"console"},"privileged":{"type":"boolean","default":false},"timeoutMs":{"type":"integer","minimum":50,"maximum":10000,"default":1500}},"required":["source"],"additionalProperties":false})", false, false},

	{"rack_list_audio_sources", "List audio sources", "List active audio analysis taps (name, moduleId, portId, channelMode, active/resolved state, dropped samples and discontinuity).",
	 R"({"type":"object","properties":{},"additionalProperties":false})", true, false},

	{"rack_audio_source", "Configure audio source", "Create, configure, release or reset a named audio analysis source. create needs moduleId+portId (channelMode default mono); configure enables waveform/levels/loudness/spectrum/spectrogram/stereo analysis; reset resets integrated loudness.",
	 R"({"type":"object","properties":{"action":{"type":"string","enum":["create","configure","release","reset"]},"name":{"type":"string"},"moduleId":{"type":"integer"},"portId":{"type":"integer"},"channelMode":{"type":"string","enum":["mono","left","right","mid","side","stereo"]},"waveformSamples":{"type":"integer","minimum":16,"maximum":16384},"levels":{"type":"boolean"},"loudness":{"type":"boolean"},"spectrumFftSize":{"type":"integer","enum":[1024,2048,4096,8192,16384]},"spectrumSmoothing":{"type":"number","minimum":0,"maximum":0.95},"spectrogramFftSize":{"type":"integer","enum":[1024,2048,4096,8192]},"spectrogramColumns":{"type":"integer","minimum":16,"maximum":256},"spectrogramRows":{"type":"integer","minimum":16,"maximum":512},"spectrogramSmoothing":{"type":"number","minimum":0,"maximum":0.95},"stereo":{"type":"boolean"}},"required":["action","name"],"additionalProperties":false})", false, false},

	{"rack_audio_snapshot", "Read audio snapshot", "Return the latest analysis snapshot for an audio source (identity, levels, loudness, waveform/spectrum/spectrogram/stereo summaries). Use include* flags to return downsampled arrays capped by maxPoints.",
	 R"({"type":"object","properties":{"name":{"type":"string"},"includeWaveform":{"type":"boolean","default":false},"includeSpectrum":{"type":"boolean","default":false},"includeSpectrogram":{"type":"boolean","default":false},"includeStereo":{"type":"boolean","default":false},"maxPoints":{"type":"integer","minimum":1,"maximum":131072,"default":2048}},"required":["name"],"additionalProperties":false})", true, false},

	{"rack_save_patch", "Save patch", "Save the current patch to its path or the given path.",
	 R"({"type":"object","properties":{"path":{"type":"string"}},"additionalProperties":false})", false, false},

	{"rack_load_patch", "Load patch", "Load a patch file from disk (destructive: replaces the current patch).",
	 R"({"type":"object","properties":{"path":{"type":"string"}},"required":["path"],"additionalProperties":false})", false, true},

	{"rack_undo", "Undo", "Undo the last document action.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", false, false},

	{"rack_redo", "Redo", "Redo the last undone document action.",
	 R"({"type":"object","properties":{},"additionalProperties":false})", false, false},
};


////////////////////
// Tool execution helpers
////////////////////


static json_t* makeToolResult(const std::string& text, json_t* structured, bool isError) {
	json_t* result = json_object();
	json_t* content = json_array();
	json_t* item = json_object();
	json_object_set_new(item, "type", json_string("text"));
	json_object_set_new(item, "text", json_stringn(text.data(), text.size()));
	json_array_append_new(content, item);
	json_object_set_new(result, "content", content);
	if (structured && json_is_object(structured))
		json_object_set_new(result, "structuredContent", json_incref(structured));
	if (isError)
		json_object_set_new(result, "isError", json_boolean(true));
	else
		json_object_set_new(result, "isError", json_boolean(false));
	return result;
}


static json_t* toolError(const std::string& message) {
	json_t* structured = json_object();
	json_object_set_new(structured, "error", json_string(message.c_str()));
	json_t* result = makeToolResult(message, structured, true);
	json_decref(structured);
	return result;
}


/** Consumes `payload` reference. */
static json_t* toolPayload(json_t* payload, bool isError = false) {
	if (!payload)
		payload = json_null();
	std::string text = dumpJson(payload);
	json_t* result = makeToolResult(text, payload, isError);
	json_decref(payload);
	return result;
}


static json_t* callDocument(Document* doc, const std::string& method, json_t* args, std::string* error) {
	if (!doc) {
		if (error)
			*error = "No active document";
		return NULL;
	}
	json_t* result = NULL;
	std::string err;
	if (!doc->dispatchCall(method, args, true, &result, &err)) {
		if (error)
			*error = err.empty() ? ("Document call failed: " + method) : err;
		if (result)
			json_decref(result);
		return NULL;
	}
	return result ? result : json_null();
}


static json_t* simpleDocCall(Document* doc, const std::string& method, json_t* args) {
	std::string err;
	json_t* res = callDocument(doc, method, args, &err);
	if (!res)
		return toolError(err);
	return toolPayload(res);
}


static json_t* simpleDocCallOwned(Document* doc, const std::string& method, json_t* args) {
	json_t* r = simpleDocCall(doc, method, args);
	if (args)
		json_decref(args);
	return r;
}


static json_t* panelDesignOpCall(Document* doc, json_t* args, const char* op, json_t* opArgs) {
	json_t* a = json_object();
	copyArg(a, args, "target");
	copyArg(a, args, "subpatchId");
	json_object_set_new(a, "op", json_string(op));
	json_object_set_new(a, "args", opArgs ? json_incref(opArgs) : json_object());
	json_t* r = simpleDocCall(doc, "design.op", a);
	json_decref(a);
	return r;
}


static json_t* buildPanelValuesForSubpatch(Document* doc, int64_t subpatchId) {
	json_t* args = json_object();
	json_object_set_new(args, "id", json_integer(subpatchId));
	json_object_set_new(args, "includeSource", json_boolean(false));
	std::string err;
	json_t* panel = callDocument(doc, "subpatches.getPanel", args, &err);
	json_decref(args);
	if (!panel)
		return NULL;
	json_t* out = json_object();
	json_object_set_new(out, "name", json_incref(json_object_get(panel, "name")));
	json_object_set_new(out, "hp", json_incref(json_object_get(panel, "hp")));
	json_object_set_new(out, "built", json_incref(json_object_get(panel, "built")));
	if (json_object_get(panel, "error"))
		json_object_set_new(out, "error", json_incref(json_object_get(panel, "error")));
	if (json_object_get(panel, "values"))
		json_object_set_new(out, "values", json_incref(json_object_get(panel, "values")));
	json_decref(panel);
	return out;
}


static json_t* audioSourcesListJson(AudioAnalysis* audio);


static json_t* attachedScriptsSummaryJson(Document* doc) {
	json_t* arr = json_array();
	if (!doc)
		return arr;
	for (const ScriptAttachment& s : doc->attachedScripts()) {
		json_t* obj = json_object();
		json_object_set_new(obj, "name", json_string(s.name.c_str()));
		json_object_set_new(obj, "enabled", json_boolean(s.enabled));
		json_object_set_new(obj, "autorun", json_boolean(s.autorun));
		json_object_set_new(obj, "builtin", json_boolean(s.builtin));
		json_object_set_new(obj, "sourceBytes", json_integer((json_int_t) s.source.size()));
		json_object_set_new(obj, "sourceIncluded", json_boolean(false));
		json_array_append_new(arr, obj);
	}
	return arr;
}


static json_t* buildDocumentSnapshot(Document* doc) {
	json_t* snapshot = json_object();
	if (!doc)
		return snapshot;
	std::string err;
	struct Part { const char* key; const char* method; };
	static const Part parts[] = {
		{"info", "patch.info"},
		{"view", "view.get"},
		{"modules", "modules.list"},
		{"cables", "cables.list"},
		{"subpatches", "subpatches.list"},
		{"virtualPorts", "virtualPorts.list"},
		{"presentation", "presentation.get"},
	};
	for (const Part& part : parts) {
		json_t* args = json_object();
		if (std::strcmp(part.method, "presentation.get") == 0) {
			json_object_set_new(args, "includeSource", json_boolean(false));
			json_object_set_new(args, "includeDesign", json_boolean(false));
		}
		json_t* res = callDocument(doc, part.method, args, &err);
		json_decref(args);
		if (res)
			json_object_set_new(snapshot, part.key, res);
		else {
			json_t* e = json_object();
			json_object_set_new(e, "error", json_string(err.c_str()));
			json_object_set_new(snapshot, part.key, e);
		}
	}
	json_object_set_new(snapshot, "attachedScripts", attachedScriptsSummaryJson(doc));
	if (AudioAnalysis* audio = doc->audioAnalysis())
		json_object_set_new(snapshot, "audioSources", audioSourcesListJson(audio));
	// Enrich subpatches with persisted panel values/errors (without huge sources).
	json_t* subs = json_object_get(snapshot, "subpatches");
	if (subs && json_is_array(subs)) {
		size_t n = json_array_size(subs);
		for (size_t i = 0; i < n; i++) {
			json_t* sub = json_array_get(subs, i);
			if (!sub || !json_is_object(sub))
				continue;
			json_t* hasPanelJ = json_object_get(sub, "hasPanel");
			if (!hasPanelJ || !json_is_true(hasPanelJ))
				continue;
			int64_t id = jsonInt(sub, "id", -1);
			json_t* panel = buildPanelValuesForSubpatch(doc, id);
			if (panel)
				json_object_set_new(sub, "panel", panel);
		}
	}
	return snapshot;
}


static json_t* buildToolsPayload(Document* doc) {
	json_t* out = json_object();
	json_t* emptyArgs = json_object();
	std::string err;
	json_t* list = callDocument(doc, "scripts.list", emptyArgs, &err);
	if (list && json_is_object(list)) {
		json_t* user = json_object_get(list, "user");
		json_t* examples = json_object_get(list, "examples");
		json_object_set_new(out, "tools", user ? json_incref(user) : json_array());
		json_object_set_new(out, "examples", examples ? json_incref(examples) : json_array());
		json_decref(list);
	}
	else {
		json_object_set_new(out, "tools", json_array());
		json_object_set_new(out, "examples", json_array());
		if (list)
			json_decref(list);
		if (!err.empty())
			json_object_set_new(out, "scriptsError", json_string(err.c_str()));
	}
	err.clear();
	json_t* recent = callDocument(doc, "scripts.recent", emptyArgs, &err);
	json_object_set_new(out, "recent", recent ? recent : json_array());
	if (!recent && !err.empty())
		json_object_set_new(out, "recentError", json_string(err.c_str()));
	err.clear();
	json_t* meta = callDocument(doc, "scripts.metadata", emptyArgs, &err);
	json_object_set_new(out, "metadata", meta ? meta : json_object());
	if (!meta && !err.empty())
		json_object_set_new(out, "metadataError", json_string(err.c_str()));
	err.clear();
	json_t* attached = callDocument(doc, "scripts.listAttached", emptyArgs, &err);
	if (!attached)
		attached = json_array();
	if (json_is_array(attached)) {
		size_t i;
		json_t* entry;
		json_array_foreach(attached, i, entry) {
			if (entry && json_is_object(entry))
				json_object_del(entry, "source");
		}
	}
	json_object_set_new(out, "attached", attached);
	if (!err.empty())
		json_object_set_new(out, "attachedError", json_string(err.c_str()));
	json_decref(emptyArgs);
	return out;
}


static json_t* resolvePortForTool(Document* doc, int64_t moduleId, json_t* portArg, bool isInput, int* portIdOut, std::string* errOut) {
	if (!portArg) {
		if (errOut)
			*errOut = "Missing port argument";
		return NULL;
	}
	if (json_is_integer(portArg)) {
		int64_t v = json_integer_value(portArg);
		if (v < 0 || v > 1000000) {
			if (errOut)
				*errOut = "Port index out of range";
			return NULL;
		}
		*portIdOut = (int) v;
		return json_boolean(true);
	}
	if (!json_is_string(portArg)) {
		if (errOut)
			*errOut = "Port must be a string name or integer index";
		return NULL;
	}
	json_t* args = json_object();
	json_object_set_new(args, "moduleId", json_integer(moduleId));
	json_object_set_new(args, "port", json_incref(portArg));
	json_object_set_new(args, "isInput", json_boolean(isInput));
	json_t* res = callDocument(doc, "ports.get", args, errOut);
	json_decref(args);
	if (!res)
		return NULL;
	*portIdOut = (int) jsonInt(res, "portId", -1);
	json_decref(res);
	if (*portIdOut < 0) {
		if (errOut)
			*errOut = "Port not found";
		return NULL;
	}
	return json_boolean(true);
}




static json_t* audioSourceInfoJson(const AudioSourceInfo& s) {
	json_t* o = json_object();
	json_object_set_new(o, "name", json_string(s.name.c_str()));
	json_object_set_new(o, "moduleId", json_integer(s.moduleId));
	json_object_set_new(o, "portId", json_integer(s.portId));
	json_object_set_new(o, "channelMode", json_string(s.channelMode.c_str()));
	json_object_set_new(o, "active", json_boolean(s.active));
	json_object_set_new(o, "resolved", json_boolean(s.resolved));
	json_object_set_new(o, "droppedSamples", json_real((double) s.droppedSamples));
	json_object_set_new(o, "discontinuity", json_real((double) s.discontinuity));
	return o;
}


static json_t* audioSourcesListJson(AudioAnalysis* audio) {
	json_t* arr = json_array();
	if (audio) {
		for (const AudioSourceInfo& s : audio->listSources())
			json_array_append_new(arr, audioSourceInfoJson(s));
	}
	return arr;
}


static json_t* audioSourceInfoByName(AudioAnalysis* audio, const std::string& name) {
	if (!audio)
		return NULL;
	for (const AudioSourceInfo& s : audio->listSources()) {
		if (s.name == name)
			return audioSourceInfoJson(s);
	}
	return NULL;
}


static int audioSampleStride(size_t total, int64_t maxPoints) {
	if (maxPoints < 1)
		maxPoints = 1;
	if ((int64_t) total <= maxPoints)
		return 1;
	size_t stride = (total + (size_t) maxPoints - 1) / (size_t) maxPoints;
	return stride < 1 ? 1 : (int) stride;
}


static json_t* audioFloatArrayJson(const AudioFloatBuffer& values, int64_t maxPoints) {
	json_t* arr = json_array();
	if (!values)
		return arr;
	int stride = audioSampleStride(values->size(), maxPoints);
	for (size_t i = 0; i < values->size(); i += (size_t) stride)
		json_array_append_new(arr, json_real((double) (*values)[i]));
	return arr;
}


static json_t* audioSnapshotJson(const AudioSnapshot& s, bool incWaveform, bool incSpectrum,
                                 bool incSpectrogram, bool incStereo, int64_t maxPoints,
                                 std::string* errOut) {
	double ageMs = (system::getTime() - s.publishedAt) * 1000.0;
	if (ageMs < 0.0)
		ageMs = 0.0;
	json_t* o = json_object();
	json_object_set_new(o, "sourceName", json_string(s.sourceName.c_str()));
	json_object_set_new(o, "valid", json_boolean(s.valid));
	json_object_set_new(o, "stale", json_boolean(ageMs > 500.0));
	json_object_set_new(o, "ageMs", json_real(ageMs));
	json_object_set_new(o, "sequence", json_real((double) s.sequence));
	json_object_set_new(o, "epoch", json_real((double) s.epoch));
	json_object_set_new(o, "engineFrame", json_real((double) s.engineFrame));
	json_object_set_new(o, "sampleRate", json_real((double) s.sampleRate));
	json_object_set_new(o, "channels", json_integer(s.channels));
	json_object_set_new(o, "droppedSamples", json_real((double) s.droppedSamples));
	json_object_set_new(o, "discontinuity", json_real((double) s.discontinuity));
	json_object_set_new(o, "error", json_string(s.error.c_str()));

	json_t* wf = json_object();
	json_object_set_new(wf, "available", json_boolean(s.hasWaveform));
	json_object_set_new(wf, "count", json_integer((json_int_t) s.waveformSize()));
	json_object_set_new(wf, "rms", json_real(s.waveformRms));
	json_object_set_new(wf, "min", json_real(s.waveformMin));
	json_object_set_new(wf, "max", json_real(s.waveformMax));
	json_object_set_new(wf, "frequencyHz", json_real(s.waveformFrequencyHz));
	json_object_set_new(wf, "triggerFound", json_boolean(s.waveformTriggerFound));
	if (incWaveform) {
		json_t* arr = audioFloatArrayJson(s.waveform, maxPoints);
		json_object_set_new(wf, "returned", json_integer((json_int_t) json_array_size(arr)));
		json_object_set_new(wf, "samples", arr);
	}
	json_object_set_new(o, "waveform", wf);

	json_t* lv = json_object();
	json_object_set_new(lv, "available", json_boolean(s.hasLevels));
	json_object_set_new(lv, "peak", json_real(s.peak));
	json_object_set_new(lv, "peakDb", json_real(s.peakDb));
	json_object_set_new(lv, "peakHoldDb", json_real(s.peakHoldDb));
	json_object_set_new(lv, "rmsFastDb", json_real(s.rmsFastDb));
	json_object_set_new(lv, "rmsSlowDb", json_real(s.rmsSlowDb));
	json_object_set_new(lv, "clipped", json_boolean(s.clipped));
	json_object_set_new(o, "levels", lv);

	json_t* ld = json_object();
	json_object_set_new(ld, "available", json_boolean(s.hasLoudness));
	json_object_set_new(ld, "momentaryLufs", json_real(s.momentaryLufs));
	json_object_set_new(ld, "shortTermLufs", json_real(s.shortTermLufs));
	json_object_set_new(ld, "integratedLufs", json_real(s.integratedLufs));
	json_object_set_new(ld, "integratedDurationMs", json_real(s.integratedDurationMs));
	json_object_set_new(ld, "integratedActiveBlocks", json_real((double) s.integratedActiveBlocks));
	json_object_set_new(ld, "integratedGatedBlocks", json_real((double) s.integratedGatedBlocks));
	json_object_set_new(ld, "lufsRmsFastDb", json_real(s.lufsRmsFastDb));
	json_object_set_new(ld, "lufsRmsSlowDb", json_real(s.lufsRmsSlowDb));
	json_object_set_new(ld, "lufsPeakDb", json_real(s.lufsPeakDb));
	json_object_set_new(ld, "lufsClipped", json_boolean(s.lufsClipped));
	json_object_set_new(o, "loudness", ld);

	json_t* sp = json_object();
	json_object_set_new(sp, "available", json_boolean(s.hasSpectrum));
	json_object_set_new(sp, "fftSize", json_integer(s.fftSize));
	json_object_set_new(sp, "binCount", json_integer((json_int_t) s.spectrumBinCount()));
	json_object_set_new(sp, "peakHz", json_real(s.peakHz));
	json_object_set_new(sp, "peakDb", json_real(s.spectrumPeakDb));
	json_object_set_new(sp, "peakNote", json_string(s.peakNote.c_str()));
	if (incSpectrum) {
		size_t binCount = s.spectrumBinCount();
		int stride = audioSampleStride(binCount, maxPoints);
		json_t* hz = json_array();
		json_t* db = json_array();
		for (size_t i = 0; i < binCount; i += (size_t) stride) {
			json_array_append_new(db, json_real((double) s.spectrumDbAt(i)));
			json_array_append_new(hz, json_real((double) s.spectrumHzAt(i)));
		}
		json_object_set_new(sp, "returned", json_integer((json_int_t) json_array_size(db)));
		json_object_set_new(sp, "hz", hz);
		json_object_set_new(sp, "db", db);
	}
	json_object_set_new(o, "spectrum", sp);

	json_t* sg = json_object();
	json_object_set_new(sg, "available", json_boolean(s.hasSpectrogram));
	json_object_set_new(sg, "fftSize", json_integer(s.spectrogramFftSize));
	json_object_set_new(sg, "columns", json_integer(s.spectrogramColumns));
	json_object_set_new(sg, "rows", json_integer(s.spectrogramRows));
	json_object_set_new(sg, "columnWrite", json_integer((json_int_t) s.spectrogramColumnWrite));
	json_object_set_new(sg, "frames", json_real((double) s.spectrogramFrames));
	if (incSpectrogram && s.hasSpectrogram) {
		int cols = std::max(0, s.spectrogramColumns);
		int rows = std::max(0, s.spectrogramRows);
		if ((int64_t) cols * (int64_t) rows > maxPoints) {
			if (errOut)
				*errOut = "Spectrogram cell count exceeds maxPoints (" + std::to_string((int64_t) cols * (int64_t) rows) + " > " + std::to_string(maxPoints) + "); increase maxPoints up to 131072";
			json_decref(sg);
			json_decref(o);
			return NULL;
		}
		json_t* cells = json_array();
		for (int col = 0; col < cols; col++) {
			json_t* colArr = json_array();
			for (int row = 0; row < rows; row++)
				json_array_append_new(colArr, json_real((double) s.spectrogramCell(col, row)));
			json_array_append_new(cells, colArr);
		}
		json_object_set_new(sg, "cells", cells);
	}
	json_object_set_new(o, "spectrogram", sg);

	json_t* st = json_object();
	json_object_set_new(st, "available", json_boolean(s.hasStereo));
	json_object_set_new(st, "stereoAvailable", json_boolean(s.stereoAvailable));
	json_object_set_new(st, "pointCount", json_integer(s.stereoPointCount));
	json_object_set_new(st, "correlation", json_real(s.correlation));
	json_object_set_new(st, "corrLow", json_real(s.correlationLow));
	json_object_set_new(st, "corrMid", json_real(s.correlationMid));
	json_object_set_new(st, "corrHigh", json_real(s.correlationHigh));
	json_object_set_new(st, "width", json_real(s.stereoWidth));
	json_object_set_new(st, "balance", json_real(s.stereoBalance));
	if (incStereo) {
		size_t count = s.stereoPointSize();
		int stride = audioSampleStride(count, maxPoints);
		json_t* xs = json_array();
		json_t* ys = json_array();
		for (size_t i = 0; i < count; i += (size_t) stride) {
			json_array_append_new(xs, json_real((double) s.stereoXAt(i)));
			json_array_append_new(ys, json_real((double) s.stereoYAt(i)));
		}
		json_object_set_new(st, "returned", json_integer((json_int_t) json_array_size(xs)));
		json_object_set_new(st, "x", xs);
		json_object_set_new(st, "y", ys);
	}
	json_object_set_new(o, "stereo", st);
	return o;
}


/** Builds an MCP tool result carrying the PNG as standard image content.
 * Consumes the payload reference (stores it as structuredContent). */
static json_t* screenshotToolResult(json_t* payload) {
	json_t* metadata = json_object();
	static const char* kMetaKeys[] = {"ok", "source", "mimeType", "format", "width", "height", "bytes", "interface", "path"};
	for (const char* key : kMetaKeys) {
		json_t* v = json_object_get(payload, key);
		if (v)
			json_object_set_new(metadata, key, json_incref(v));
	}
	json_t* result = json_object();
	json_t* content = json_array();
	json_t* textItem = json_object();
	json_object_set_new(textItem, "type", json_string("text"));
	std::string metaText = dumpJson(metadata);
	json_object_set_new(textItem, "text", json_stringn(metaText.data(), metaText.size()));
	json_array_append_new(content, textItem);
	json_decref(metadata);

	json_t* dataJ = json_object_get(payload, "data");
	if (dataJ && json_is_string(dataJ)) {
		json_t* imageItem = json_object();
		json_object_set_new(imageItem, "type", json_string("image"));
		json_object_set_new(imageItem, "mimeType", json_string(jsonStr(payload, "mimeType", "image/png")));
		json_object_set_new(imageItem, "data", json_incref(dataJ));
		json_array_append_new(content, imageItem);
	}
	json_object_set_new(result, "content", content);
	json_object_set_new(result, "structuredContent", payload);
	json_object_set_new(result, "isError", json_false());
	return result;
}


/** Runs a tool on the UI thread. Returns a new reference to the MCP tool result,
 * or NULL when the tool name is unknown. */
static json_t* callTool(Document* doc, const std::string& name, json_t* args) {
	if (!args || !json_is_object(args))
		args = NULL;

	if (name == "rack_get_patch") {
		return toolPayload(buildDocumentSnapshot(doc));
	}
	if (name == "rack_get_view") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "view.get", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_get_selection") {
		json_t* a = json_object();
		json_t* dj = args ? json_object_get(args, "detailed") : NULL;
		if (dj && json_is_boolean(dj))
			json_object_set_new(a, "detailed", json_incref(dj));
		return simpleDocCallOwned(doc, "selection.get", a);
	}
	if (name == "rack_get_interface") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "ui.get", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_list_interfaces") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "ui.list", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_navigate") {
		json_t* a = json_object();
		copyArg(a, args, "interface");
		copyArg(a, args, "name");
		copyArg(a, args, "tab");
		copyArg(a, args, "view");
		copyArg(a, args, "page");
		copyArg(a, args, "subpatchId");
		copyArg(a, args, "designerTarget");
		copyArg(a, args, "target");
		return simpleDocCallOwned(doc, "ui.navigate", a);
	}
	if (name == "rack_screenshot") {
		if (!doc)
			return toolError("No active document");
		json_t* a = json_object();
		copyArg(a, args, "path");
		json_t* incJ = args ? json_object_get(args, "includeData") : NULL;
		if (incJ && json_is_boolean(incJ))
			json_object_set_new(a, "includeData", json_incref(incJ));
		else
			json_object_set_new(a, "includeData", json_true());
		std::string err;
		json_t* payload = callDocument(doc, "ui.screenshot", a, &err);
		json_decref(a);
		if (!payload)
			return toolError(err);
		return screenshotToolResult(payload);
	}
	if (name == "rack_get_patch_thumbnail") {
		if (!doc)
			return toolError("No active document");
		json_t* a = json_object();
		copyArg(a, args, "path");
		json_t* incJ = args ? json_object_get(args, "includeData") : NULL;
		if (incJ && json_is_boolean(incJ))
			json_object_set_new(a, "includeData", json_incref(incJ));
		else
			json_object_set_new(a, "includeData", json_true());
		std::string err;
		json_t* payload = callDocument(doc, "thumbnail.patch", a, &err);
		json_decref(a);
		if (!payload)
			return toolError(err);
		return screenshotToolResult(payload);
	}
	if (name == "rack_get_selection_thumbnail") {
		if (!doc)
			return toolError("No active document");
		json_t* a = json_object();
		copyArg(a, args, "source");
		copyArg(a, args, "path");
		json_t* incJ = args ? json_object_get(args, "includeData") : NULL;
		if (incJ && json_is_boolean(incJ))
			json_object_set_new(a, "includeData", json_incref(incJ));
		else
			json_object_set_new(a, "includeData", json_true());
		std::string err;
		json_t* payload = callDocument(doc, "thumbnail.selection", a, &err);
		json_decref(a);
		if (!payload)
			return toolError(err);
		return screenshotToolResult(payload);
	}
	if (name == "rack_monad_list") {
		json_t* a = json_object();
		copyArg(a, args, "model");
		copyArg(a, args, "query");
		return simpleDocCallOwned(doc, "monads.list", a);
	}
	if (name == "rack_monad_get") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "moduleId", -1)));
		return simpleDocCallOwned(doc, "modules.monadGet", a);
	}
	if (name == "rack_monad_create") {
		json_t* a = json_object();
		json_object_set_new(a, "moduleId", json_integer(jsonInt(args, "moduleId", -1)));
		copyArg(a, args, "sharedParams");
		return simpleDocCallOwned(doc, "monads.create", a);
	}
	if (name == "rack_monad_create_from_selection") {
		json_t* a = json_object();
		copyArg(a, args, "moduleIds");
		return simpleDocCallOwned(doc, "monads.createFromSelection", a);
	}
	if (name == "rack_monad_join") {
		json_t* a = json_object();
		json_object_set_new(a, "moduleId", json_integer(jsonInt(args, "moduleId", -1)));
		copyArg(a, args, "monadId");
		return simpleDocCallOwned(doc, "monads.join", a);
	}
	if (name == "rack_monad_rename") {
		json_t* a = json_object();
		json_object_set_new(a, "moduleId", json_integer(jsonInt(args, "moduleId", -1)));
		json_t* nameJ = args ? json_object_get(args, "name") : NULL;
		if (!nameJ || !json_is_string(nameJ))
			return toolError("rack_monad_rename requires string name");
		json_object_set_new(a, "name", json_incref(nameJ));
		return simpleDocCallOwned(doc, "monads.rename", a);
	}
	if (name == "rack_monad_unlink") {
		json_t* a = json_object();
		json_object_set_new(a, "moduleId", json_integer(jsonInt(args, "moduleId", -1)));
		return simpleDocCallOwned(doc, "monads.unlink", a);
	}
	if (name == "rack_monad_set_shared_params") {
		json_t* a = json_object();
		json_object_set_new(a, "moduleId", json_integer(jsonInt(args, "moduleId", -1)));
		copyArg(a, args, "sharedParams");
		return simpleDocCallOwned(doc, "monads.setSharedParams", a);
	}
	if (name == "rack_monad_set_param_shared") {
		json_t* a = json_object();
		json_object_set_new(a, "moduleId", json_integer(jsonInt(args, "moduleId", -1)));
		copyArg(a, args, "param");
		copyArg(a, args, "paramId");
		copyArg(a, args, "shared");
		return simpleDocCallOwned(doc, "monads.setParamShared", a);
	}
	if (name == "rack_monad_set_sync_outputs") {
		json_t* a = json_object();
		json_object_set_new(a, "moduleId", json_integer(jsonInt(args, "moduleId", -1)));
		copyArg(a, args, "enabled");
		return simpleDocCallOwned(doc, "monads.setSyncOutputs", a);
	}
	if (name == "rack_set_view_mode") {
		json_t* a = json_object();
		copyArg(a, args, "mode");
		return simpleDocCallOwned(doc, "view.setMode", a);
	}
	if (name == "rack_focus_subpatch") {
		json_t* a = json_object();
		copyArg(a, args, "id", "id");
		json_t* v = args ? json_object_get(args, "subpatchId") : NULL;
		if (v)
			json_object_set_new(a, "id", json_incref(v));
		return simpleDocCallOwned(doc, "subpatches.focus", a);
	}
	if (name == "rack_fit_view") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "view.fit", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_select_modules") {
		json_t* a = json_object();
		copyArg(a, args, "moduleIds");
		return simpleDocCallOwned(doc, "view.select", a);
	}
	if (name == "rack_deselect_all") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "view.deselectAll", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_select_all") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "view.selectAll", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_list_models") {
		json_t* a = json_object();
		copyArg(a, args, "query");
		int64_t limit = jsonInt(args, "limit", 100);
		if (limit < 1)
			limit = 1;
		if (limit > 500)
			limit = 500;
		json_object_set_new(a, "limit", json_integer(limit));
		std::string err;
		json_t* res = callDocument(doc, "models.list", a, &err);
		json_decref(a);
		if (!res)
			return toolError(err);
		return toolPayload(res);
	}
	if (name == "rack_resolve_model") {
		json_t* a = json_object();
		copyArg(a, args, "query");
		return simpleDocCallOwned(doc, "models.resolve", a);
	}
	if (name == "rack_list_modules") {
		bool hasQuery = args && json_object_get(args, "query") && json_is_string(json_object_get(args, "query")) && *json_string_value(json_object_get(args, "query"));
		json_t* a = json_object();
		copyArg(a, args, "subpatchId");
		copyArg(a, args, "deep");
		if (hasQuery) {
			copyArg(a, args, "query");
			return simpleDocCallOwned(doc, "modules.find", a);
		}
		return simpleDocCallOwned(doc, "modules.list", a);
	}
	if (name == "rack_get_module") {
		int64_t moduleId = jsonInt(args, "moduleId", -1);
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(moduleId));
		std::string err;
		json_t* mod = callDocument(doc, "modules.get", a, &err);
		if (!mod) {
			json_decref(a);
			return toolError(err);
		}
		json_t* params = callDocument(doc, "modules.params", a, &err);
		json_t* ports = callDocument(doc, "ports.list", a, &err);
		json_decref(a);
		json_t* out = json_object();
		json_object_set_new(out, "module", mod);
		if (params)
			json_object_set_new(out, "params", params);
		else
			json_object_set_new(out, "paramsError", json_string(err.c_str()));
		if (ports)
			json_object_set_new(out, "ports", ports);
		else
			json_object_set_new(out, "portsError", json_string(err.c_str()));
		return toolPayload(out);
	}
	if (name == "rack_add_module") {
		json_t* a = json_object();
		copyArg(a, args, "model");
		copyArg(a, args, "plugin");
		copyArg(a, args, "slug");
		copyArg(a, args, "x");
		copyArg(a, args, "y");
		copyArg(a, args, "nodalX");
		copyArg(a, args, "nodalY");
		copyArg(a, args, "subpatchId");
		return simpleDocCallOwned(doc, "modules.add", a);
	}
	if (name == "rack_remove_module") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "moduleId", -1)));
		return simpleDocCallOwned(doc, "modules.remove", a);
	}
	if (name == "rack_get_param") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "moduleId", -1)));
		copyArg(a, args, "param");
		return simpleDocCallOwned(doc, "modules.getParam", a);
	}
	if (name == "rack_list_params") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "moduleId", -1)));
		return simpleDocCallOwned(doc, "modules.params", a);
	}
	if (name == "rack_set_param") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "moduleId", -1)));
		copyArg(a, args, "param");
		copyArg(a, args, "value");
		copyArg(a, args, "scaled");
		return simpleDocCallOwned(doc, "modules.setParam", a);
	}
	if (name == "rack_set_module_bypass") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "moduleId", -1)));
		copyArg(a, args, "bypassed");
		return simpleDocCallOwned(doc, "modules.setBypass", a);
	}
	if (name == "rack_move_module") {
		int64_t id = jsonInt(args, "moduleId", -1);
		json_t* out = json_object();
		bool moved = false;
		bool hasX = args && json_object_get(args, "x") && json_is_number(json_object_get(args, "x"));
		bool hasY = args && json_object_get(args, "y") && json_is_number(json_object_get(args, "y"));
		bool hasNX = args && json_object_get(args, "nodalX") && json_is_number(json_object_get(args, "nodalX"));
		bool hasNY = args && json_object_get(args, "nodalY") && json_is_number(json_object_get(args, "nodalY"));
		if (hasX && hasY) {
			json_t* a = json_object();
			json_object_set_new(a, "id", json_integer(id));
			copyArg(a, args, "x");
			copyArg(a, args, "y");
			std::string err;
			json_t* r = callDocument(doc, "modules.setPos", a, &err);
			json_decref(a);
			if (!r) {
				json_decref(out);
				return toolError(err);
			}
			json_object_set_new(out, "pos", r);
			moved = true;
		}
		if (hasNX && hasNY) {
			json_t* a = json_object();
			json_object_set_new(a, "id", json_integer(id));
			copyArg(a, args, "nodalX", "x");
			copyArg(a, args, "nodalY", "y");
			std::string err;
			json_t* r = callDocument(doc, "modules.setNodalPos", a, &err);
			json_decref(a);
			if (!r) {
				json_decref(out);
				return toolError(err);
			}
			json_object_set_new(out, "nodalPos", r);
			moved = true;
		}
		if (!moved) {
			json_decref(out);
			return toolError("Provide x+y and/or nodalX+nodalY");
		}
		return toolPayload(out);
	}
	if (name == "rack_list_cables") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "cables.list", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_connect") {
		int64_t outModId = jsonInt(args, "outputModuleId", -1);
		int64_t inModId = jsonInt(args, "inputModuleId", -1);
		int outPort = -1, inPort = -1;
		std::string err;
		if (!resolvePortForTool(doc, outModId, args ? json_object_get(args, "outputPort") : NULL, false, &outPort, &err))
			return toolError(err);
		if (!resolvePortForTool(doc, inModId, args ? json_object_get(args, "inputPort") : NULL, true, &inPort, &err))
			return toolError(err);
		json_t* a = json_object();
		json_object_set_new(a, "outputModuleId", json_integer(outModId));
		json_object_set_new(a, "outputId", json_integer(outPort));
		json_object_set_new(a, "inputModuleId", json_integer(inModId));
		json_object_set_new(a, "inputId", json_integer(inPort));
		copyArg(a, args, "color");
		copyArg(a, args, "replace");
		return simpleDocCallOwned(doc, "cables.connect", a);
	}
	if (name == "rack_disconnect_cable") {
		json_t* a = json_object();
		json_object_set_new(a, "cableId", json_integer(jsonInt(args, "cableId", -1)));
		return simpleDocCallOwned(doc, "cables.disconnect", a);
	}
	if (name == "rack_disconnect_port") {
		json_t* a = json_object();
		json_object_set_new(a, "moduleId", json_integer(jsonInt(args, "moduleId", -1)));
		copyArg(a, args, "port");
		if (args && json_object_get(args, "isInput"))
			copyArg(a, args, "isInput");
		else
			json_object_set_new(a, "isInput", json_boolean(true));
		return simpleDocCallOwned(doc, "cables.disconnectPort", a);
	}
	if (name == "rack_list_subpatches") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "subpatches.list", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_get_subpatch") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "subpatchId", -1)));
		return simpleDocCallOwned(doc, "subpatches.get", a);
	}
	if (name == "rack_group_modules") {
		json_t* a = json_object();
		copyArg(a, args, "moduleIds");
		copyArg(a, args, "name");
		copyArg(a, args, "parentId");
		return simpleDocCallOwned(doc, "subpatches.create", a);
	}
	if (name == "rack_ungroup_subpatch") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "subpatchId", -1)));
		return simpleDocCallOwned(doc, "subpatches.ungroup", a);
	}
	if (name == "rack_update_subpatch") {
		int64_t id = jsonInt(args, "subpatchId", -1);
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(id));
		if (args && json_object_get(args, "name")) {
			copyArg(a, args, "name");
			std::string err;
			json_t* r = callDocument(doc, "subpatches.rename", a, &err);
			json_decref(a);
			if (!r)
				return toolError(err);
			json_decref(r);
			a = json_object();
			json_object_set_new(a, "id", json_integer(id));
		}
		if (args && json_object_get(args, "color")) {
			copyArg(a, args, "color");
			std::string err;
			json_t* r = callDocument(doc, "subpatches.setColor", a, &err);
			json_decref(a);
			if (!r)
				return toolError(err);
			json_decref(r);
			a = json_object();
			json_object_set_new(a, "id", json_integer(id));
		}
		if (args && json_object_get(args, "collapsed")) {
			copyArg(a, args, "collapsed");
			std::string err;
			json_t* r = callDocument(doc, "subpatches.setCollapsed", a, &err);
			json_decref(a);
			if (!r)
				return toolError(err);
			json_decref(r);
			a = json_object();
		}
		json_decref(a);
		json_t* getArgs = json_object();
		json_object_set_new(getArgs, "id", json_integer(id));
		return simpleDocCallOwned(doc, "subpatches.get", getArgs);
	}
	if (name == "rack_move_modules_to_subpatch") {
		json_t* a = json_object();
		copyArg(a, args, "moduleIds");
		json_object_set_new(a, "subpatchId", json_integer(jsonInt(args, "subpatchId", 0)));
		return simpleDocCallOwned(doc, "subpatches.moveModules", a);
	}
	if (name == "rack_list_virtual_ports") {
		json_t* a = json_object();
		if (args && json_object_get(args, "subpatchId"))
			copyArg(a, args, "subpatchId");
		return simpleDocCallOwned(doc, "virtualPorts.list", a);
	}
	if (name == "rack_add_virtual_port") {
		json_t* a = json_object();
		copyArg(a, args, "subpatchId");
		copyArg(a, args, "moduleId");
		copyArg(a, args, "port");
		if (args && json_object_get(args, "isInput"))
			copyArg(a, args, "isInput");
		else
			json_object_set_new(a, "isInput", json_boolean(true));
		copyArg(a, args, "name");
		return simpleDocCallOwned(doc, "virtualPorts.add", a);
	}
	if (name == "rack_remove_virtual_port") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "virtualPortId", -1)));
		return simpleDocCallOwned(doc, "virtualPorts.remove", a);
	}
	if (name == "rack_rename_virtual_port") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "virtualPortId", -1)));
		copyArg(a, args, "name");
		return simpleDocCallOwned(doc, "virtualPorts.rename", a);
	}
	if (name == "rack_add_virtual_port_target" || name == "rack_remove_virtual_port_target") {
		json_t* a = json_object();
		json_object_set_new(a, "virtualPortId", json_integer(jsonInt(args, "virtualPortId", -1)));
		copyArg(a, args, "moduleId");
		copyArg(a, args, "port");
		return simpleDocCallOwned(doc, name == "rack_add_virtual_port_target" ? "virtualPorts.addTarget" : "virtualPorts.removeTarget", a);
	}
	if (name == "rack_set_panel") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "subpatchId", -1)));
		copyArg(a, args, "script");
		copyArg(a, args, "source");
		copyArg(a, args, "name");
		copyArg(a, args, "hp");
		return simpleDocCallOwned(doc, "subpatches.setPanel", a);
	}
	if (name == "rack_get_panel") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "subpatchId", -1)));
		return simpleDocCallOwned(doc, "subpatches.getPanel", a);
	}
	if (name == "rack_clear_panel") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "subpatchId", -1)));
		return simpleDocCallOwned(doc, "subpatches.clearPanel", a);
	}
	if (name == "rack_set_panel_value") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "subpatchId", -1)));
		copyArg(a, args, "name");
		copyArg(a, args, "value");
		return simpleDocCallOwned(doc, "subpatches.setPanelValue", a);
	}
	if (name == "rack_get_panel_value") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "subpatchId", -1)));
		copyArg(a, args, "name");
		return simpleDocCallOwned(doc, "subpatches.getPanelValue", a);
	}
	if (name == "rack_set_panel_hp") {
		json_t* a = json_object();
		json_object_set_new(a, "id", json_integer(jsonInt(args, "subpatchId", -1)));
		copyArg(a, args, "hp");
		return simpleDocCallOwned(doc, "subpatches.setPanelHp", a);
	}
	if (name == "rack_reload_panels") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "subpatches.reloadPanels", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_get_presentation") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "presentation.get", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_set_presentation") {
		json_t* a = json_object();
		copyArg(a, args, "script");
		copyArg(a, args, "source");
		copyArg(a, args, "name");
		json_t* r = simpleDocCall(doc, "presentation.set", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_clear_presentation") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "presentation.clear", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_set_presentation_value") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		copyArg(a, args, "value");
		json_t* r = simpleDocCall(doc, "presentation.setValue", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_get_presentation_value") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		json_t* r = simpleDocCall(doc, "presentation.getValue", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_set_presentation_active") {
		json_t* a = json_object();
		copyArg(a, args, "active");
		json_t* r = simpleDocCall(doc, "presentation.setActive", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_set_presentation_open_on_load") {
		if (!doc)
			return toolError("No active document");
		bool openOnLoad = jsonBool(args, "openOnLoad", false);
		doc->setPresentationOpenOnLoad(openOnLoad);
		json_t* payload = json_object();
		json_object_set_new(payload, "openOnLoad", json_boolean(doc->presentationOpenOnLoad()));
		return toolPayload(payload);
	}
	if (name == "rack_get_panel_design" || name == "rack_create_panel_design") {
		json_t* a = json_object();
		copyArg(a, args, "target");
		copyArg(a, args, "subpatchId");
		copyArg(a, args, "name");
		json_t* r = simpleDocCall(doc, name == "rack_get_panel_design" ? "design.get" : "design.create", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_set_panel_design") {
		json_t* a = json_object();
		copyArg(a, args, "target");
		copyArg(a, args, "subpatchId");
		copyArg(a, args, "name");
		copyArg(a, args, "design");
		json_t* r = simpleDocCall(doc, "design.set", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_design_add_component" || name == "rack_design_update_component" || name == "rack_design_remove_component" ||
	    name == "rack_design_add_macro" || name == "rack_design_update_macro" || name == "rack_design_remove_macro" ||
	    name == "rack_design_add_view" || name == "rack_design_rename_view" || name == "rack_design_remove_view" ||
	    name == "rack_design_update") {
		const char* op = "updateComponent";
		if (name == "rack_design_add_component") op = "addComponent";
		else if (name == "rack_design_remove_component") op = "removeComponent";
		else if (name == "rack_design_add_macro") op = "addMacro";
		else if (name == "rack_design_update_macro") op = "updateMacro";
		else if (name == "rack_design_remove_macro") op = "removeMacro";
		else if (name == "rack_design_add_view") op = "addView";
		else if (name == "rack_design_rename_view") op = "renameView";
		else if (name == "rack_design_remove_view") op = "removeView";
		else if (name == "rack_design_update") op = "update";
		json_t* opArgs = json_object();
		if (!args) args = NULL;
		const char* const fields[] = {
			"view", "kind", "name", "newName", "label", "x", "y", "w", "h", "radius", "fontSize", "value",
			"color", "background", "macro", "viewTarget", "horizontal", "visible", "enabled", "locked",
			"asset", "frames", "columns", "rows", "behavior", "fit", "opacity", "invert",
			"source", "scale", "fftSize", "smoothing", "displayMode", "trigger", "cycles", "colorMode",
			"orientation", "tilt", "historyColumns", "calDb", "overlay", "peakHistory", "waveformLoop",
			"waveformSpeed", "moduleId", "portId", "channelMode",
			"title", "accent", "hp", "canvasWidth", "canvasHeight"
		};
		for (const char* field : fields)
			copyArg(opArgs, args, field);
		json_t* r = panelDesignOpCall(doc, args, op, opArgs);
		json_decref(opArgs);
		return r;
	}
	if (name == "rack_design_add_binding" || name == "rack_design_update_binding" || name == "rack_design_remove_binding") {
		const char* op = name == "rack_design_add_binding" ? "addBinding" :
		                 (name == "rack_design_update_binding" ? "updateBinding" : "removeBinding");
		json_t* opArgs = json_object();
		std::string owner = args ? jsonStr(args, "owner", "component") : "component";
		if (owner != "macro")
			owner = "component";
		json_object_set_new(opArgs, "target", json_string(owner.c_str()));
		const char* const fields[] = {"name", "index", "module", "moduleId", "param", "min", "max"};
		for (const char* field : fields)
			copyArg(opArgs, args, field);
		json_t* r = panelDesignOpCall(doc, args, op, opArgs);
		json_decref(opArgs);
		return r;
	}
	if (name == "rack_design_add_asset" || name == "rack_design_remove_asset") {
		const char* op = name == "rack_design_add_asset" ? "addAsset" : "removeAsset";
		json_t* opArgs = json_object();
		const char* const fields[] = {"id", "name", "format", "width", "height", "data"};
		for (const char* field : fields)
			copyArg(opArgs, args, field);
		json_t* r = panelDesignOpCall(doc, args, op, opArgs);
		json_decref(opArgs);
		return r;
	}
	if (name == "rack_design_move_layer" || name == "rack_design_move_component" ||
	    name == "rack_design_duplicate_component" || name == "rack_design_duplicate_view" ||
	    name == "rack_design_move_view") {
		const char* op = name == "rack_design_move_layer" ? "moveLayer" :
		                 (name == "rack_design_move_component" ? "moveComponent" :
		                  (name == "rack_design_duplicate_component" ? "duplicateComponent" :
		                   (name == "rack_design_duplicate_view" ? "duplicateView" : "moveView")));
		json_t* opArgs = json_object();
		const char* const fields[] = {"name", "newName", "view", "index", "x", "y"};
		for (const char* field : fields)
			copyArg(opArgs, args, field);
		json_t* r = panelDesignOpCall(doc, args, op, opArgs);
		json_decref(opArgs);
		return r;
	}
	if (name == "rack_design_add_audio_source" || name == "rack_design_update_audio_source" ||
	    name == "rack_design_remove_audio_source") {
		const char* op = name == "rack_design_add_audio_source" ? "addAudioSource" :
		                 (name == "rack_design_update_audio_source" ? "updateAudioSource" : "removeAudioSource");
		json_t* opArgs = json_object();
		const char* const fields[] = {"name", "newName", "label", "moduleId", "portId", "portName", "channelMode"};
		for (const char* field : fields)
			copyArg(opArgs, args, field);
		json_t* r = panelDesignOpCall(doc, args, op, opArgs);
		json_decref(opArgs);
		return r;
	}
	if (name == "rack_set_panel_view") {
		json_t* a = json_object();
		copyArg(a, args, "target");
		copyArg(a, args, "subpatchId");
		copyArg(a, args, "name");
		json_t* r = simpleDocCall(doc, "panels.setView", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_open_panel_designer" || name == "rack_close_panel_designer") {
		json_t* a = json_object();
		if (name == "rack_open_panel_designer") {
			copyArg(a, args, "target");
			copyArg(a, args, "subpatchId");
		}
		json_t* r = simpleDocCall(doc, name == "rack_open_panel_designer" ? "designer.open" : "designer.close", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_list_scripts") {
		json_t* out = json_object();
		json_t* a = json_object();
		std::string err;
		json_t* list = callDocument(doc, "scripts.list", a, &err);
		if (list)
			json_object_set_new(out, "scripts", list);
		else
			json_object_set_new(out, "scriptsError", json_string(err.c_str()));
		json_t* attached = callDocument(doc, "scripts.listAttached", a, &err);
		json_decref(a);
		if (attached)
			json_object_set_new(out, "attached", attached);
		else
			json_object_set_new(out, "attachedError", json_string(err.c_str()));
		return toolPayload(out);
	}
	if (name == "rack_list_tools") {
		return toolPayload(buildToolsPayload(doc));
	}
	if (name == "rack_set_tool_metadata") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		copyArg(a, args, "description");
		copyArg(a, args, "tags");
		copyArg(a, args, "favorite");
		return simpleDocCallOwned(doc, "scripts.setMetadata", a);
	}
	if (name == "rack_duplicate_tool") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		copyArg(a, args, "builtin");
		return simpleDocCallOwned(doc, "scripts.duplicate", a);
	}
	if (name == "rack_write_new_tool") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		copyArg(a, args, "source");
		return simpleDocCallOwned(doc, "scripts.writeNew", a);
	}
	if (name == "rack_import_tool") {
		json_t* a = json_object();
		copyArg(a, args, "path");
		return simpleDocCallOwned(doc, "scripts.import", a);
	}
	if (name == "rack_use_tool") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		copyArg(a, args, "builtin");
		copyArg(a, args, "autorun");
		return simpleDocCallOwned(doc, "scripts.use", a);
	}
	if (name == "rack_sync_attached_script") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		return simpleDocCallOwned(doc, "scripts.syncAttached", a);
	}
	if (name == "rack_save_attached_as_tool") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		copyArg(a, args, "newName");
		return simpleDocCallOwned(doc, "scripts.saveAttachedAsTool", a);
	}
	if (name == "rack_run_tool") {
		if (!doc)
			return toolError("No active document");
		std::string reqName = jsonStr(args, "name", "");
		if (reqName.empty())
			return toolError("name is required");
		bool builtin = jsonBool(args, "builtin", false);
		json_t* readArgs = json_object();
		json_object_set_new(readArgs, "name", json_string(reqName.c_str()));
		json_object_set_new(readArgs, "builtin", json_boolean(builtin));
		std::string readErr;
		json_t* readRes = callDocument(doc, "scripts.read", readArgs, &readErr);
		json_decref(readArgs);
		if (!readRes)
			return toolError(readErr);
		std::string toolName = jsonStr(readRes, "name", reqName.c_str());
		std::string source = jsonStr(readRes, "source", "");
		json_decref(readRes);
		if (source.empty())
			return toolError("Tool source is empty: " + reqName);
		bool privileged = jsonBool(args, "privileged", false);
		int timeoutMs = (int) jsonInt(args, "timeoutMs", 1500);
		timeoutMs = (int) math::clamp((float) timeoutMs, 50.f, 10000.f);
		auto t0 = std::chrono::steady_clock::now();
		std::string out, runErr;
		bool ok = doc->runScript(source, toolName, "script", privileged, &out, &runErr, timeoutMs);
		long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
		if (ok)
			toolsui::recordRecentTool(toolName);
		json_t* payload = json_object();
		json_object_set_new(payload, "ok", json_boolean(ok));
		json_object_set_new(payload, "output", json_stringn(out.data(), out.size()));
		json_object_set_new(payload, "error", json_string(runErr.c_str()));
		json_object_set_new(payload, "name", json_string(toolName.c_str()));
		json_object_set_new(payload, "builtin", json_boolean(builtin));
		json_object_set_new(payload, "ms", json_integer(ms));
		return toolPayload(payload, !ok);
	}
	if (name == "rack_read_script") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		copyArg(a, args, "builtin");
		return simpleDocCallOwned(doc, "scripts.read", a);
	}
	if (name == "rack_write_script") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		copyArg(a, args, "source");
		return simpleDocCallOwned(doc, "scripts.write", a);
	}
	if (name == "rack_delete_script") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		return simpleDocCallOwned(doc, "scripts.remove", a);
	}
	if (name == "rack_rename_script") {
		json_t* a = json_object();
		copyArg(a, args, "oldName", "old");
		copyArg(a, args, "newName", "name");
		return simpleDocCallOwned(doc, "scripts.rename", a);
	}
	if (name == "rack_copy_example_script") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		return simpleDocCallOwned(doc, "scripts.copyExample", a);
	}
	if (name == "rack_list_attached_scripts") {
		json_t* a = json_object();
		json_t* r = simpleDocCall(doc, "scripts.listAttached", a);
		json_decref(a);
		return r;
	}
	if (name == "rack_attach_script") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		copyArg(a, args, "autorun");
		copyArg(a, args, "builtin");
		return simpleDocCallOwned(doc, "scripts.attach", a);
	}
	if (name == "rack_detach_script") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		return simpleDocCallOwned(doc, "scripts.detach", a);
	}
	if (name == "rack_update_attached_script") {
		json_t* a = json_object();
		copyArg(a, args, "name");
		copyArg(a, args, "enabled");
		copyArg(a, args, "autorun");
		return simpleDocCallOwned(doc, "scripts.updateAttached", a);
	}
	if (name == "rack_list_script_api") {
		if (!doc)
			return toolError("No active document");
		json_t* manifest = doc->apiManifest();
		if (!manifest)
			return toolError("Script runtime unavailable");
		std::string query = jsonStr(args, "query", "");
		std::string category = jsonStr(args, "category", "");
		std::string q = string::lowercase(query);
		std::string cat = string::lowercase(category);
		int64_t limit = jsonInt(args, "limit", 200);
		if (limit < 1)
			limit = 1;
		if (limit > 1000)
			limit = 1000;
		json_t* out = json_array();
		if (json_is_array(manifest)) {
			size_t n = json_array_size(manifest);
			for (size_t i = 0; i < n && (int64_t) json_array_size(out) < limit; i++) {
				json_t* e = json_array_get(manifest, i);
				if (!e || !json_is_object(e))
					continue;
				if (!cat.empty() && string::lowercase(jsonStr(e, "category", "")) != cat)
					continue;
				if (!q.empty()) {
					std::string hay = string::lowercase(std::string(jsonStr(e, "name", "")) + " " +
					                                    jsonStr(e, "signature", "") + " " + jsonStr(e, "description", "") + " " +
					                                    jsonStr(e, "category", ""));
					if (hay.find(q) == std::string::npos)
						continue;
				}
				json_array_append_new(out, json_incref(e));
			}
		}
		json_decref(manifest);
		return toolPayload(out);
	}
	if (name == "rack_editor_state") {
		json_t* state = scriptPanelEditorStateJson();
		if (!state)
			return toolError("Script panel editor unavailable");
		return toolPayload(state);
	}
	if (name == "rack_editor_diagnostics") {
		json_t* payload = scriptPanelEditorDiagnosticsJson();
		if (!payload)
			return toolError("Script panel editor unavailable");
		return toolPayload(payload);
	}
	if (name == "rack_editor_check") {
		if (!doc)
			return toolError("No active document");
		std::string source, filename;
		bool panel = false;
		if (!scriptPanelEditorSource(&source, &filename, &panel))
			return toolError("Script panel editor unavailable");
		json_t* sourceJ = json_object_get(args, "source");
		if (sourceJ && json_is_string(sourceJ))
			source.assign(json_string_value(sourceJ), json_string_length(sourceJ));
		std::string fname = jsonStr(args, "filename", filename.empty() ? "untitled.as" : filename.c_str());
		std::string mode = jsonStr(args, "mode", panel ? "panel" : "script");
		if (mode != "script" && mode != "panel")
			return toolError("mode must be 'script' or 'panel'");
		std::string diags, err;
		bool ok = doc->checkScript(source, fname, mode, &diags, &err);
		std::string text = ok ? diags : (err.empty() ? diags : err);
		json_t* diagArr = json_array();
		for (const editor::Diagnostic& d : editor::parseDiagnostics(text)) {
			json_t* dj = json_object();
			json_object_set_new(dj, "line", json_integer(d.line));
			json_object_set_new(dj, "column", json_integer(d.column));
			json_object_set_new(dj, "severity", json_string(d.severity == editor::DiagnosticSeverity::Warning ? "warning" : "error"));
			json_object_set_new(dj, "message", json_string(d.message.c_str()));
			json_array_append_new(diagArr, dj);
		}
		json_t* payload = json_object();
		json_object_set_new(payload, "ok", json_boolean(ok));
		json_object_set_new(payload, "raw", json_string(text.c_str()));
		json_object_set_new(payload, "error", json_string(err.c_str()));
		json_object_set_new(payload, "diagnostics", diagArr);
		return toolPayload(payload, !ok);
	}
	if (name == "rack_editor_open") {
		std::string scriptName = jsonStr(args, "name", "");
		if (scriptName.empty())
			return toolError("name is required");
		std::string normalized = scriptrepo::normalizeName(scriptName);
		bool exists = !normalized.empty() &&
		              (scriptrepo::exists(normalized, false) || scriptrepo::exists(normalized, true) ||
		               (doc && doc->findAttachedScript(normalized)));
		if (!exists)
			return toolError("Script not found: " + scriptName);
		scriptPanelOpenScript(normalized);
		json_t* state = scriptPanelEditorStateJson();
		if (!state)
			return toolError("Script panel editor unavailable");
		return toolPayload(state);
	}
	if (name == "rack_editor_apply_edit") {
		std::string source, filename;
		bool panel = false;
		if (!scriptPanelEditorSource(&source, &filename, &panel))
			return toolError("Script panel editor unavailable");
		std::string newText;
		json_t* sourceJ = json_object_get(args, "source");
		if (sourceJ && json_is_string(sourceJ)) {
			if (json_string_length(sourceJ) > kMcpMaxEditorBytes)
				return toolError("Editor buffer exceeds 1 MB limit");
			newText.assign(json_string_value(sourceJ), json_string_length(sourceJ));
		}
		else {
			json_t* startJ = json_object_get(args, "start");
			json_t* lengthJ = json_object_get(args, "length");
			json_t* textJ = json_object_get(args, "text");
			if (!startJ || !json_is_integer(startJ) || !lengthJ || !json_is_integer(lengthJ) || !textJ || !json_is_string(textJ))
				return toolError("Provide source, or start, length and text");
			int64_t start = json_integer_value(startJ);
			int64_t length = json_integer_value(lengthJ);
			int64_t sourceSize = (int64_t) source.size();
			if (start < 0 || length < 0 || start > sourceSize || length > sourceSize - start)
				return toolError("Edit range is out of bounds");
			int64_t textLen = (int64_t) json_string_length(textJ);
			if (textLen < 0 || sourceSize - length + textLen > (int64_t) kMcpMaxEditorBytes)
				return toolError("Editor buffer exceeds 1 MB limit");
			int64_t end = start + length;
			auto isContinuation = [&](int64_t offset) {
				return offset > 0 && offset < sourceSize && ((unsigned char) source[(size_t) offset] & 0xC0) == 0x80;
			};
			if (isContinuation(start) || isContinuation(end))
				return toolError("Edit range splits a UTF-8 character");
			newText = source.substr(0, (size_t) start) + std::string(json_string_value(textJ), json_string_length(textJ)) +
			          source.substr((size_t) end);
		}
		if (!scriptPanelEditorApplyText(newText))
			return toolError("Could not apply edit");
		json_t* state = scriptPanelEditorStateJson();
		if (!state)
			return toolError("Script panel editor unavailable");
		return toolPayload(state);
	}
	if (name == "rack_editor_save") {
		if (!APP || !APP->scene)
			return toolError("Script panel editor unavailable");
		std::string nameArg = jsonStr(args, "name", "");
		std::string status;
		bool statusError = false;
		bool ok = scriptPanelEditorSave(nameArg, &status, &statusError);
		if (!ok)
			return toolError(status.empty() ? "Could not save editor buffer" : status);
		json_t* state = scriptPanelEditorStateJson();
		if (!state)
			return toolError("Script panel editor unavailable");
		return toolPayload(state);
	}
	if (name == "rack_editor_debug") {
		if (!doc)
			return toolError("No active document");
		std::string action = jsonStr(args, "action", "");
		if (action.empty())
			return toolError("action is required");
		auto debugPayload = [&](bool ok, const std::string& out, const std::string& err, bool paused, bool finished) -> json_t* {
			json_t* payload = json_object();
			bool active = doc->debugActive();
			json_object_set_new(payload, "ok", json_boolean(ok));
			json_object_set_new(payload, "action", json_string(action.c_str()));
			json_object_set_new(payload, "active", json_boolean(active));
			json_object_set_new(payload, "paused", json_boolean(paused));
			json_object_set_new(payload, "finished", json_boolean(finished));
			json_object_set_new(payload, "line", json_integer(active ? doc->debugLine() : 0));
			json_object_set_new(payload, "stack", json_string(active ? doc->debugStack().c_str() : ""));
			json_object_set_new(payload, "variables", json_string(active ? doc->debugVariables().c_str() : ""));
			json_object_set_new(payload, "output", json_stringn(out.data(), out.size()));
			json_object_set_new(payload, "error", json_string(err.c_str()));
			return payload;
		};
		if (action == "start") {
			if (doc->debugActive())
				return toolError("A debug session is already active");
			std::string source = jsonStr(args, "source", "");
			std::string filename = jsonStr(args, "filename", "");
			if (source.empty()) {
				std::string edSource, edName;
				bool panel = false;
				if (!scriptPanelEditorSource(&edSource, &edName, &panel) || edSource.empty())
					return toolError("source is required (no active editor buffer)");
				if (panel)
					return toolError("Debugger unavailable while editing a panel script");
				source = edSource;
				if (filename.empty())
					filename = edName.empty() ? "untitled.as" : edName;
			}
			if (filename.empty())
				filename = "mcp-debug.as";
			std::set<int> breakpoints;
			json_t* bpJ = args ? json_object_get(args, "breakpoints") : NULL;
			if (bpJ && json_is_array(bpJ)) {
				size_t bpN = json_array_size(bpJ);
				for (size_t i = 0; i < bpN; i++) {
					json_t* b = json_array_get(bpJ, i);
					if (!json_is_integer(b) || json_integer_value(b) < 1)
						return toolError("breakpoints must be positive integers");
					breakpoints.insert((int) json_integer_value(b));
				}
			}
			bool privileged = jsonBool(args, "privileged", false);
			std::string out, err;
			bool paused = false;
			bool ok = doc->debugStart(source, filename, breakpoints, privileged, &out, &err, &paused);
			json_t* payload = debugPayload(ok, out, err, paused, ok && !paused);
			return toolPayload(payload, !ok);
		}
		if (action == "state") {
			bool active = doc->debugActive();
			json_t* payload = debugPayload(true, "", "", active, false);
			return toolPayload(payload);
		}
		if (action == "stop") {
			bool stopped = doc->debugActive();
			if (stopped)
				doc->debugStop();
			json_t* payload = debugPayload(true, "", "", false, true);
			json_object_set_new(payload, "stopped", json_boolean(stopped));
			return toolPayload(payload);
		}
		DebugResumeMode mode = DEBUG_CONTINUE;
		if (action == "continue")
			mode = DEBUG_CONTINUE;
		else if (action == "stepOver")
			mode = DEBUG_STEP_OVER;
		else if (action == "stepInto")
			mode = DEBUG_STEP_INTO;
		else if (action == "stepOut")
			mode = DEBUG_STEP_OUT;
		else
			return toolError("Unknown debug action: " + action + " (use start, continue, stepOver, stepInto, stepOut, stop, state)");
		if (!doc->debugActive())
			return toolError("No active debug session");
		std::string out, err;
		bool paused = false, finished = false;
		bool ok = doc->debugResume(mode, &out, &err, &paused, &finished);
		json_t* payload = debugPayload(ok, out, err, paused, finished);
		return toolPayload(payload, !ok);
	}
	if (name == "rack_run_script") {
		if (!doc)
			return toolError("No active document");
		std::string source = jsonStr(args, "source", "");
		if (source.empty())
			return toolError("source is required");
		std::string filename = jsonStr(args, "filename", "mcp");
		std::string mode = jsonStr(args, "mode", "console");
		if (mode != "console" && mode != "script")
			return toolError("mode must be 'console' or 'script'");
		bool privileged = jsonBool(args, "privileged", false);
		int timeoutMs = (int) jsonInt(args, "timeoutMs", 1500);
		timeoutMs = (int) math::clamp((float) timeoutMs, 50.f, 10000.f);
		std::string out, err;
		bool ok = doc->runScript(source, filename, mode, privileged, &out, &err, timeoutMs);
		json_t* payload = json_object();
		json_object_set_new(payload, "ok", json_boolean(ok));
		json_object_set_new(payload, "output", json_stringn(out.data(), out.size()));
		json_object_set_new(payload, "error", json_string(err.c_str()));
		return toolPayload(payload, !ok);
	}
	if (name == "rack_list_audio_sources") {
		if (!doc)
			return toolError("No active document");
		AudioAnalysis* audio = doc->audioAnalysis();
		if (!audio)
			return toolError("Audio analysis unavailable");
		json_t* payload = json_object();
		json_t* sources = audioSourcesListJson(audio);
		json_object_set_new(payload, "count", json_integer((json_int_t) json_array_size(sources)));
		json_object_set_new(payload, "sources", sources);
		return toolPayload(payload);
	}
	if (name == "rack_audio_source") {
		if (!doc)
			return toolError("No active document");
		AudioAnalysis* audio = doc->audioAnalysis();
		if (!audio)
			return toolError("Audio analysis unavailable");
		std::string action = jsonStr(args, "action", "");
		std::string sourceName = jsonStr(args, "name", "");
		if (sourceName.empty())
			return toolError("name is required");
		if (sourceName.size() > 64)
			return toolError("Audio source name must be 1..64 characters");
		auto applyConfig = [&](std::string* errOut) -> bool {
			bool any = false;
			if (args && json_object_get(args, "waveformSamples") && json_is_number(json_object_get(args, "waveformSamples"))) {
				int samples = (int) jsonInt(args, "waveformSamples", 0);
				if (samples < 16 || samples > 16384) {
					if (errOut) *errOut = "waveformSamples must be 16..16384";
					return false;
				}
				if (!audio->setWaveform(sourceName, samples)) {
					if (errOut) *errOut = "Failed to configure waveform analysis";
					return false;
				}
				any = true;
			}
			if (jsonBool(args, "levels", false)) {
				if (!audio->setLevels(sourceName)) {
					if (errOut) *errOut = "Failed to configure levels analysis";
					return false;
				}
				any = true;
			}
			if (jsonBool(args, "loudness", false)) {
				if (!audio->setLoudness(sourceName)) {
					if (errOut) *errOut = "Failed to configure loudness analysis";
					return false;
				}
				any = true;
			}
			bool hasSpecFft = args && json_object_get(args, "spectrumFftSize") && json_is_number(json_object_get(args, "spectrumFftSize"));
			bool hasSpecSmooth = args && json_object_get(args, "spectrumSmoothing") && json_is_number(json_object_get(args, "spectrumSmoothing"));
			if (hasSpecFft || hasSpecSmooth) {
				int fft = hasSpecFft ? (int) jsonInt(args, "spectrumFftSize", 2048) : 2048;
				double smoothing = hasSpecSmooth ? jsonNum(args, "spectrumSmoothing", 0.0) : 0.0;
				if (!audio->setSpectrum(sourceName, fft, smoothing)) {
					if (errOut) *errOut = "Failed to configure spectrum analysis";
					return false;
				}
				any = true;
			}
			bool hasSgFft = args && json_object_get(args, "spectrogramFftSize") && json_is_number(json_object_get(args, "spectrogramFftSize"));
			bool hasSgCols = args && json_object_get(args, "spectrogramColumns") && json_is_number(json_object_get(args, "spectrogramColumns"));
			bool hasSgRows = args && json_object_get(args, "spectrogramRows") && json_is_number(json_object_get(args, "spectrogramRows"));
			bool hasSgSmooth = args && json_object_get(args, "spectrogramSmoothing") && json_is_number(json_object_get(args, "spectrogramSmoothing"));
			if (hasSgFft || hasSgCols || hasSgRows || hasSgSmooth) {
				int fft = hasSgFft ? (int) jsonInt(args, "spectrogramFftSize", 2048) : 2048;
				int cols = hasSgCols ? (int) jsonInt(args, "spectrogramColumns", 128) : 128;
				int rows = hasSgRows ? (int) jsonInt(args, "spectrogramRows", 64) : 64;
				double smoothing = hasSgSmooth ? jsonNum(args, "spectrogramSmoothing", 0.0) : 0.0;
				if (!audio->setSpectrogram(sourceName, fft, cols, rows, smoothing)) {
					if (errOut) *errOut = "Failed to configure spectrogram analysis";
					return false;
				}
				any = true;
			}
			if (jsonBool(args, "stereo", false)) {
				if (!audio->setStereo(sourceName)) {
					if (errOut) *errOut = "Failed to configure stereo analysis";
					return false;
				}
				any = true;
			}
			if (!any) {
				if (errOut) *errOut = "Provide at least one configuration field (waveformSamples, levels, loudness, spectrumFftSize, spectrumSmoothing, spectrogramFftSize, spectrogramColumns, spectrogramRows, spectrogramSmoothing, stereo)";
				return false;
			}
			return true;
		};
		if (action == "create") {
			if (!args || !json_object_get(args, "moduleId") || !json_object_get(args, "portId"))
				return toolError("create requires moduleId and portId");
			int64_t moduleId = jsonInt(args, "moduleId", -1);
			int64_t portId = jsonInt(args, "portId", -1);
			if (moduleId < 0 || portId < 0)
				return toolError("create requires non-negative moduleId and portId");
			json_t* ma = json_object();
			json_object_set_new(ma, "id", json_integer(moduleId));
			std::string merr;
			json_t* mod = callDocument(doc, "modules.get", ma, &merr);
			json_decref(ma);
			if (!mod)
				return toolError("Module not found: " + merr);
			json_decref(mod);
			std::string channelMode = jsonStr(args, "channelMode", "mono");
			std::string err;
			if (!audio->createOrGetSource(sourceName, moduleId, (int) portId, channelMode, &err))
				return toolError(err.empty() ? "Could not create audio source" : err);
			bool hasConfig = false;
			if (args) {
				const char* cfgFields[] = {"waveformSamples", "levels", "loudness", "spectrumFftSize",
				                           "spectrumSmoothing", "spectrogramFftSize", "spectrogramColumns",
				                           "spectrogramRows", "spectrogramSmoothing", "stereo"};
				for (const char* field : cfgFields) {
					if (json_object_get(args, field))
						hasConfig = true;
				}
			}
			if (hasConfig) {
				std::string cfgErr;
				if (!applyConfig(&cfgErr)) {
					audio->releaseSource(sourceName);
					return toolError(cfgErr);
				}
			}
			json_t* payload = json_object();
			json_object_set_new(payload, "ok", json_boolean(true));
			json_object_set_new(payload, "created", json_boolean(true));
			if (json_t* info = audioSourceInfoByName(audio, sourceName))
				json_object_set_new(payload, "source", info);
			return toolPayload(payload);
		}
		if (action == "configure") {
			if (!audio->hasSource(sourceName))
				return toolError("Audio source not found: " + sourceName);
			std::string err;
			if (!applyConfig(&err))
				return toolError(err);
			json_t* payload = json_object();
			json_object_set_new(payload, "ok", json_boolean(true));
			if (json_t* info = audioSourceInfoByName(audio, sourceName))
				json_object_set_new(payload, "source", info);
			return toolPayload(payload);
		}
		if (action == "release") {
			if (!audio->releaseSource(sourceName))
				return toolError("Audio source not found: " + sourceName);
			json_t* payload = json_object();
			json_object_set_new(payload, "ok", json_boolean(true));
			json_object_set_new(payload, "released", json_boolean(true));
			json_object_set_new(payload, "name", json_string(sourceName.c_str()));
			return toolPayload(payload);
		}
		if (action == "reset") {
			if (!audio->resetIntegrated(sourceName))
				return toolError("Audio source not found: " + sourceName);
			json_t* payload = json_object();
			json_object_set_new(payload, "ok", json_boolean(true));
			json_object_set_new(payload, "resetIntegrated", json_boolean(true));
			json_object_set_new(payload, "name", json_string(sourceName.c_str()));
			return toolPayload(payload);
		}
		return toolError("Unknown audio action: " + action + " (use create, configure, release, reset)");
	}
	if (name == "rack_audio_snapshot") {
		if (!doc)
			return toolError("No active document");
		AudioAnalysis* audio = doc->audioAnalysis();
		if (!audio)
			return toolError("Audio analysis unavailable");
		std::string sourceName = jsonStr(args, "name", "");
		if (sourceName.empty())
			return toolError("name is required");
		if (!audio->hasSource(sourceName))
			return toolError("Audio source not found: " + sourceName);
		AudioSnapshotPtr snap = audio->latest(sourceName);
		json_t* payload = json_object();
		json_object_set_new(payload, "name", json_string(sourceName.c_str()));
		json_object_set_new(payload, "exists", json_boolean(true));
		if (!snap) {
			json_object_set_new(payload, "snapshotAvailable", json_boolean(false));
			return toolPayload(payload);
		}
		int64_t maxPoints = jsonInt(args, "maxPoints", 2048);
		maxPoints = (int64_t) math::clamp((float) maxPoints, 1.f, 131072.f);
		bool incWave = jsonBool(args, "includeWaveform", false);
		bool incSpec = jsonBool(args, "includeSpectrum", false);
		bool incSpecGram = jsonBool(args, "includeSpectrogram", false);
		bool incStereo = jsonBool(args, "includeStereo", false);
		std::string err;
		json_t* snapshot = audioSnapshotJson(*snap, incWave, incSpec, incSpecGram, incStereo, maxPoints, &err);
		if (!snapshot) {
			json_decref(payload);
			return toolError(err.empty() ? "Could not build audio snapshot" : err);
		}
		json_object_set_new(payload, "snapshotAvailable", json_boolean(true));
		json_t* merged = snapshot;
		json_object_set_new(merged, "name", json_string(sourceName.c_str()));
		json_object_set_new(merged, "exists", json_boolean(true));
		json_object_set_new(merged, "snapshotAvailable", json_boolean(true));
		json_decref(payload);
		return toolPayload(merged);
	}
	if (name == "rack_save_patch") {
		if (!doc)
			return toolError("No active document");
		std::string path = jsonStr(args, "path", "");
		std::string err;
		if (!doc->savePatch(path, &err))
			return toolError(err);
		json_t* payload = json_object();
		json_object_set_new(payload, "saved", json_boolean(true));
		json_object_set_new(payload, "path", json_string(path.c_str()));
		return toolPayload(payload);
	}
	if (name == "rack_load_patch") {
		if (!doc)
			return toolError("No active document");
		std::string path = jsonStr(args, "path", "");
		std::string err;
		if (!doc->loadPatch(path, &err))
			return toolError(err);
		json_t* payload = json_object();
		json_object_set_new(payload, "loaded", json_boolean(true));
		json_object_set_new(payload, "path", json_string(path.c_str()));
		return toolPayload(payload);
	}
	if (name == "rack_undo" || name == "rack_redo") {
		if (!APP || !APP->history)
			return toolError("No history state");
		if (name == "rack_undo")
			APP->history->undo();
		else
			APP->history->redo();
		json_t* payload = json_object();
		json_object_set_new(payload, "undoName", json_string(APP->history->getUndoName().c_str()));
		json_object_set_new(payload, "redoName", json_string(APP->history->getRedoName().c_str()));
		return toolPayload(payload);
	}
	return NULL;
}


////////////////////
// MCP JSON-RPC protocol
////////////////////


static json_t* rpcResult(json_t* id, json_t* resultJ) {
	json_t* resp = json_object();
	json_object_set_new(resp, "jsonrpc", json_string("2.0"));
	if (id)
		json_object_set_new(resp, "id", json_incref(id));
	else
		json_object_set_new(resp, "id", json_null());
	json_object_set_new(resp, "result", resultJ ? resultJ : json_null());
	return resp;
}


static json_t* rpcError(json_t* id, int code, const std::string& message, const std::string& data = "") {
	json_t* resp = json_object();
	json_object_set_new(resp, "jsonrpc", json_string("2.0"));
	if (id)
		json_object_set_new(resp, "id", json_incref(id));
	else
		json_object_set_new(resp, "id", json_null());
	json_t* err = json_object();
	json_object_set_new(err, "code", json_integer(code));
	json_object_set_new(err, "message", json_string(message.c_str()));
	if (!data.empty())
		json_object_set_new(err, "data", json_string(data.c_str()));
	json_object_set_new(resp, "error", err);
	return resp;
}


static std::string dumpErrorCompact(json_t* id, int code, const std::string& message) {
	json_t* err = rpcError(id, code, message);
	std::string out = dumpJson(err, JSON_COMPACT);
	json_decref(err);
	return out;
}


static json_t* buildToolsList() {
	json_t* arr = json_array();
	for (const ToolSpec& spec : kTools) {
		json_t* tool = json_object();
		json_object_set_new(tool, "name", json_string(spec.name));
		json_object_set_new(tool, "title", json_string(spec.title));
		json_object_set_new(tool, "description", json_string(spec.description));
		json_t* schema = parseJsonLiteral(spec.schema);
		if (!schema) {
			schema = json_object();
			json_object_set_new(schema, "type", json_string("object"));
		}
		json_object_set_new(tool, "inputSchema", schema);
		json_t* annotations = json_object();
		json_object_set_new(annotations, "readOnlyHint", json_boolean(spec.readOnly));
		json_object_set_new(annotations, "destructiveHint", json_boolean(spec.destructive));
		json_object_set_new(annotations, "idempotentHint", json_boolean(spec.readOnly));
		json_object_set_new(tool, "annotations", annotations);
		json_array_append_new(arr, tool);
	}
	return arr;
}


static json_t* buildResourcesList() {
	json_t* arr = json_array();
	auto add = [&](const char* uri, const char* name, const char* desc, const char* mime) {
		json_t* r = json_object();
		json_object_set_new(r, "uri", json_string(uri));
		json_object_set_new(r, "name", json_string(name));
		json_object_set_new(r, "description", json_string(desc));
		json_object_set_new(r, "mimeType", json_string(mime));
		json_array_append_new(arr, r);
	};
	add("rack://patch", "Current patch", "Complete document snapshot as JSON", "application/json");
	add("rack://api", "AngelScript API", "Scripting API manifest as JSON", "application/json");
	add("rack://scripts", "Scripts", "User tools, examples and attached scripts", "application/json");
	add("rack://tools", "Tools", "Tool catalog with metadata, recent usage and attached state", "application/json");
	add("rack://guide", "Rack MCP guide", "Workflow and safety guide for agents", "text/markdown");
	add("rack://status", "MCP status", "Server endpoint and discovery information", "application/json");
	return arr;
}


static json_t* buildPromptsList() {
	json_t* arr = json_array();
	auto add = [&](const char* name, const char* desc, const char* argName, const char* argDesc) {
		json_t* p = json_object();
		json_object_set_new(p, "name", json_string(name));
		json_object_set_new(p, "description", json_string(desc));
		json_t* args = json_array();
		json_t* a = json_object();
		json_object_set_new(a, "name", json_string(argName));
		json_object_set_new(a, "description", json_string(argDesc));
		json_object_set_new(a, "required", json_boolean(true));
		json_array_append_new(args, a);
		json_object_set_new(p, "arguments", args);
		json_array_append_new(arr, p);
	};
	add("rack_build_patch", "Plan and build a Rack patch from a musical/technical goal using the live document tools.", "goal", "What patch, sound or behavior to build");
	add("rack_debug_patch", "Inspect a live patch, diagnose problems and propose/apply fixes.", "problem", "Symptom or question to investigate");
	return arr;
}


////////////////////
// Server internals
////////////////////


static bool toolIsReadOnly(const std::string& name) {
	for (const ToolSpec& spec : kTools) {
		if (name == spec.name)
			return spec.readOnly;
	}
	return false;
}


static bool mcpJobAllowedDuringTransaction(json_t* request) {
	if (!json_is_object(request))
		return false;
	std::string method = jsonStr(request, "method", "");
	if (method == "tools/call") {
		json_t* params = json_object_get(request, "params");
		if (!params || !json_is_object(params))
			return false;
		std::string tool = jsonStr(params, "name", "");
		if (tool == "rack_editor_debug" || tool == "rack_editor_state" || tool == "rack_editor_diagnostics")
			return true;
		return toolIsReadOnly(tool);
	}
	// Read-only protocol and resource methods can proceed during a transaction.
	if (method == "initialize" || method == "ping" || method == "tools/list" ||
	    method == "resources/list" || method == "resources/templates/list" ||
	    method == "resources/read" || method == "prompts/list" || method == "prompts/get" ||
	    method == "logging/setLevel")
		return true;
	if (method.compare(0, 14, "notifications/") == 0)
		return true;
	return false;
}


struct UiJob {
	std::mutex mutex;
	std::condition_variable cv;
	bool done = false;
	bool hasResponse = true;
	bool cancelled = false;
	double deadline = 0.0;
	std::string response;
	json_t* request = NULL;
	json_t* requestId = NULL;
	std::string rawLine;

	~UiJob() {
		if (request)
			json_decref(request);
		if (requestId)
			json_decref(requestId);
	}
};


struct ConnectionThread {
	std::thread thread;
	std::shared_ptr<std::atomic<bool>> done;
};


struct McpServer::Internal {
	Document* document = NULL;
	std::string instanceKey;

	// Listener / connection state (network thread side)
	std::thread listenerThread;
	std::vector<ConnectionThread> connectionThreads;
	std::mutex connectionMutex;
	std::vector<McpSocket> activeSockets;
	std::atomic<bool> stop{false};
	std::atomic<bool> running{false};
	McpSocket listenSocket = kInvalidMcpSocket;
	int port = 0;
	int lastTriedPort = 0;
	int lastWantedPort = -1;
	double lastStartAttempt = 0.0;
	std::string token;
	std::string discoveryPath;
	std::string lastPatchPath;
	std::string lastError;
	std::mutex errorMutex;
	std::atomic<int> connectionCount{0};
	std::atomic<uint64_t> requestCount{0};

	// UI job queue
	std::mutex queueMutex;
	std::vector<std::shared_ptr<UiJob>> jobs;

	// Server-side config cache
	bool configInitialized = false;
	bool desiredEnabled = false;
	int desiredPort = 0;
	std::atomic<bool> restartRequested{false};
	std::atomic<bool> enabledSetting{true};
	std::atomic<int> portSetting{37492};
	std::atomic<bool> uiActive{true};

	~Internal() {
		stopServer();
	}

	void setError(const std::string& err) {
		std::lock_guard<std::mutex> lock(errorMutex);
		lastError = err;
	}

	std::string getError() {
		std::lock_guard<std::mutex> lock(errorMutex);
		return lastError;
	}

	void ensureToken() {
		if (!token.empty())
			return;
		std::random_device rd;
		char buf[33];
		uint64_t seed = (uint64_t) system::getTime() ^ ((uint64_t) mcpGetPid() << 32);
		for (int i = 0; i < 4; i++) {
			uint64_t v = ((uint64_t) (uint32_t) rd() << 32) ^ (uint64_t) (uint32_t) rd() ^ seed ^ (uint64_t) i;
			seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
			std::snprintf(buf + i * 8, 9, "%08x", (unsigned int) (v & 0xffffffffULL));
		}
		buf[32] = 0;
		token = buf;
	}

	static std::string readLineFromSocket(McpSocket s, std::string* buffer, std::atomic<bool>* stopFlag,
	                                      size_t* scanFrom, double deadline = 0.0,
	                                      size_t maxBytes = kMcpMaxRequestBytes) {
		if (!scanFrom)
			return "";
		while (!stopFlag->load()) {
			if (deadline > 0.0 && system::getTime() >= deadline)
				return "";
			if (*scanFrom > buffer->size())
				*scanFrom = 0;
			size_t nl = buffer->find('\n', *scanFrom);
			if (nl != std::string::npos) {
				if (nl > maxBytes)
					return "";
				std::string line = buffer->substr(0, nl);
				buffer->erase(0, nl + 1);
				if (!line.empty() && line.back() == '\r')
					line.pop_back();
				*scanFrom = 0;
				return line;
			}
			size_t scanned = buffer->size();
			char tmp[4096];
			int n = (int) recv(s, tmp, sizeof(tmp), 0);
			if (n > 0) {
				buffer->append(tmp, n);
				if (buffer->size() > maxBytes)
					return "";
				*scanFrom = scanned;
				continue;
			}
			if (n == 0)
				return "";
#if defined ARCH_WIN
			int err = WSAGetLastError();
			if (err == WSAEWOULDBLOCK || err == WSAETIMEDOUT) {
				if (deadline > 0.0 && system::getTime() >= deadline)
					return "";
				continue;
			}
			if (err == WSAEINTR)
				continue;
#else
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				if (deadline > 0.0 && system::getTime() >= deadline)
					return "";
				continue;
			}
			if (errno == EINTR)
				continue;
#endif
			return "";
		}
		return "";
	}

	static bool sendAll(McpSocket s, const std::string& data) {
		size_t offset = 0;
		double deadline = system::getTime() + 10.0;
		while (offset < data.size()) {
#if defined ARCH_LIN
			int flags = MSG_NOSIGNAL;
#else
			int flags = 0;
#endif
			int n = (int) send(s, data.data() + offset, (int) std::min<size_t>(data.size() - offset, 1 << 20), flags);
			if (n > 0) {
				offset += (size_t) n;
				continue;
			}
			bool retry = false;
			if (n < 0) {
#if defined ARCH_WIN
				int err = WSAGetLastError();
				retry = (err == WSAEWOULDBLOCK || err == WSAEINTR || err == WSAETIMEDOUT);
#else
				retry = (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
#endif
			}
			if (!retry)
				return false;
			if (system::getTime() >= deadline)
				return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return true;
	}

	static void setupClientSocket(McpSocket s) {
#if defined ARCH_MAC
		int one = 1;
		setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
#if defined ARCH_WIN
		DWORD timeout = 200;
		setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*) &timeout, sizeof(timeout));
		DWORD sendTimeout = 1000;
		setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*) &sendTimeout, sizeof(sendTimeout));
#else
		struct timeval tv;
		tv.tv_sec = 0;
		tv.tv_usec = 200000;
		setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		struct timeval stv;
		stv.tv_sec = 1;
		stv.tv_usec = 0;
		setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &stv, sizeof(stv));
#endif
	}

	void reapFinishedConnectionThreads() {
		std::vector<ConnectionThread> finished;
		{
			std::lock_guard<std::mutex> lock(connectionMutex);
			for (auto it = connectionThreads.begin(); it != connectionThreads.end();) {
				if (it->done && it->done->load()) {
					finished.push_back(std::move(*it));
					it = connectionThreads.erase(it);
				}
				else {
					++it;
				}
			}
		}
		for (auto& ct : finished) {
			if (ct.thread.joinable())
				ct.thread.join();
		}
	}

	void connectionLoop(McpSocket sock, std::shared_ptr<std::atomic<bool>> done) {
		connectionCount.fetch_add(1);
		setupClientSocket(sock);
		std::string buffer;
		size_t scanFrom = 0;
		bool authed = false;
		double authDeadline = system::getTime() + 5.0;
		while (!stop.load()) {
			std::string line = readLineFromSocket(sock, &buffer, &stop, &scanFrom,
			                                      authed ? 0.0 : authDeadline,
			                                      authed ? kMcpMaxRequestBytes : kMcpMaxAuthLineBytes);
			if (line.empty())
				break;
			if (!authed) {
				json_t* auth = parseJsonText(line.data(), line.size());
				bool ok = false;
				if (auth && json_is_object(auth)) {
					std::string t = jsonStr(auth, "rackAuth", "");
					ok = !token.empty() && !t.empty() && secureEquals(t, token);
				}
				if (auth)
					json_decref(auth);
				if (!ok) {
					sendAll(sock, "{\"rackAuth\":\"denied\"}\n");
					break;
				}
				authed = true;
				if (!sendAll(sock, "{\"rackAuth\":\"ok\"}\n"))
					break;
				continue;
			}
			requestCount.fetch_add(1, std::memory_order_relaxed);
			json_t* req = parseJsonText(line.data(), line.size());
			if (!req) {
				std::string err = dumpErrorCompact(NULL, -32700, "Parse error") + "\n";
				if (!sendAll(sock, err))
					break;
				continue;
			}
			std::shared_ptr<UiJob> job(new UiJob());
			job->request = req;
			if (json_t* idJ = json_object_get(req, "id"))
				job->requestId = json_incref(idJ);
			job->hasResponse = true;
			job->deadline = system::getTime() + kMcpUiJobTimeoutSeconds;
			{
				std::lock_guard<std::mutex> lock(queueMutex);
				jobs.push_back(job);
			}
			bool timedOut = false;
			{
				std::unique_lock<std::mutex> jl(job->mutex);
				while (!job->done && !stop.load()) {
					double remaining = job->deadline - system::getTime();
					if (remaining <= 0.0) {
						job->cancelled = true;
						timedOut = true;
						break;
					}
					int waitMs = (int) std::min(200.0, std::max(1.0, remaining * 1000.0));
					job->cv.wait_for(jl, std::chrono::milliseconds(waitMs), [&]() { return job->done || stop.load(); });
				}
			}
			if (timedOut) {
				std::string err = dumpErrorCompact(job->requestId, -32000, "Request timed out") + "\n";
				if (!sendAll(sock, err))
					break;
				continue;
			}
			if (!job->done)
				break;
			if (!job->hasResponse)
				continue;
			std::string out = job->response;
			if (out.empty())
				out = dumpErrorCompact(NULL, -32603, "Internal error");
			out += "\n";
			if (!sendAll(sock, out))
				break;
		}
		{
			std::lock_guard<std::mutex> lock(connectionMutex);
			for (auto it = activeSockets.begin(); it != activeSockets.end(); ++it) {
				if (*it == sock) {
					activeSockets.erase(it);
					break;
				}
			}
		}
		mcpCloseSocket(sock);
		connectionCount.fetch_sub(1);
		if (done)
			done->store(true);
	}

	void listenerLoop() {
		while (!stop.load()) {
			reapFinishedConnectionThreads();
#if defined ARCH_WIN
			fd_set rfds;
			FD_ZERO(&rfds);
			FD_SET(listenSocket, &rfds);
			struct timeval tv;
			tv.tv_sec = 0;
			tv.tv_usec = 200000;
			int sel = select(0, &rfds, NULL, NULL, &tv);
#else
			fd_set rfds;
			FD_ZERO(&rfds);
			FD_SET(listenSocket, &rfds);
			struct timeval tv;
			tv.tv_sec = 0;
			tv.tv_usec = 200000;
			int sel = select(listenSocket + 1, &rfds, NULL, NULL, &tv);
#endif
			if (stop.load())
				break;
			if (sel <= 0)
				continue;
			struct sockaddr_in clientAddr;
			socklen_t clientLen = sizeof(clientAddr);
			McpSocket client = accept(listenSocket, (struct sockaddr*) &clientAddr, &clientLen);
			if (client == kInvalidMcpSocket)
				continue;
#if !defined ARCH_WIN
			mcpSetCloseOnExec(client);
#endif
			bool accepted = false;
			{
				std::lock_guard<std::mutex> lock(connectionMutex);
				if (connectionCount.load() < 64 && connectionThreads.size() < 64) {
					activeSockets.push_back(client);
					std::shared_ptr<std::atomic<bool>> done(new std::atomic<bool>(false));
					ConnectionThread ct;
					ct.done = done;
					ct.thread = std::thread([this, client, done]() { connectionLoop(client, done); });
					connectionThreads.push_back(std::move(ct));
					accepted = true;
				}
			}
			if (!accepted)
				mcpCloseSocket(client);
		}
	}

	static McpSocket bindLoopback(int wantedPort, int* actualPortOut) {
#if defined ARCH_WIN
		static bool wsaInitialized = false;
		if (!wsaInitialized) {
			WSADATA data;
			WSAStartup(MAKEWORD(2, 2), &data);
			wsaInitialized = true;
		}
#endif
		int first = wantedPort > 0 ? wantedPort : 0;
		int attempts = wantedPort > 0 ? 32 : 1;
		for (int i = 0; i < attempts; i++) {
			int p = first == 0 ? 0 : first + i;
			if (p < 0 || p > 65535)
				break;
			McpSocket s = socket(AF_INET, SOCK_STREAM, 0);
			if (s == kInvalidMcpSocket)
				return kInvalidMcpSocket;
			int one = 1;
#if defined ARCH_WIN
			setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*) &one, sizeof(one));
#else
			setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*) &one, sizeof(one));
			mcpSetCloseOnExec(s);
#endif
			struct sockaddr_in addr;
			std::memset(&addr, 0, sizeof(addr));
			addr.sin_family = AF_INET;
			addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			addr.sin_port = htons((uint16_t) p);
			if (bind(s, (struct sockaddr*) &addr, sizeof(addr)) != 0) {
				mcpCloseSocket(s);
				continue;
			}
			if (listen(s, 8) != 0) {
				mcpCloseSocket(s);
				continue;
			}
			struct sockaddr_in bound;
			socklen_t boundLen = sizeof(bound);
			if (getsockname(s, (struct sockaddr*) &bound, &boundLen) != 0) {
				mcpCloseSocket(s);
				continue;
			}
			*actualPortOut = (int) ntohs(bound.sin_port);
			return s;
		}
		return kInvalidMcpSocket;
	}

	void stopServer() {
		if (!running.load() && !listenerThread.joinable())
			return;
		stop.store(true);
		{
			std::lock_guard<std::mutex> lock(connectionMutex);
			for (McpSocket s : activeSockets) {
#if defined ARCH_WIN
				shutdown(s, SD_BOTH);
#else
				shutdown(s, SHUT_RDWR);
#endif
			}
		}
		// Let the listener thread notice `stop` and exit before closing its
		// socket, so select() never races with a closed/invalid descriptor.
		if (listenerThread.joinable())
			listenerThread.join();
		if (listenSocket != kInvalidMcpSocket) {
#if defined ARCH_WIN
			closesocket(listenSocket);
#else
			::close(listenSocket);
#endif
			listenSocket = kInvalidMcpSocket;
		}
		// Wake any connection threads waiting on UI jobs.
		{
			std::lock_guard<std::mutex> lock(queueMutex);
			for (auto& job : jobs) {
				if (!job || job->done)
					continue;
				std::lock_guard<std::mutex> jl(job->mutex);
				job->hasResponse = true;
				job->response = dumpErrorCompact(job->requestId, -32000, "Server stopping");
				job->done = true;
				job->cv.notify_all();
			}
			for (auto& job : jobs) {
				if (job && job->request) {
					json_decref(job->request);
					job->request = NULL;
				}
			}
			jobs.clear();
		}
		std::vector<ConnectionThread> threads;
		{
			std::lock_guard<std::mutex> lock(connectionMutex);
			threads.swap(connectionThreads);
		}
		for (auto& ct : threads) {
			if (ct.thread.joinable())
				ct.thread.join();
		}
		running.store(false);
		port = 0;
		removeDiscovery();
	}

	std::string resolveDiscoveryPath() const {
		const char* env = std::getenv("RACK_MCP_DISCOVERY");
		bool pluginMode = settings::isPlugin;
		if (env && *env) {
			std::string overridePath = env;
			if (!pluginMode)
				return overridePath;
			return mcpWithInstanceSuffix(overridePath, mcpGetPid(), instanceKey);
		}
		if (!pluginMode)
			return asset::user("mcp.json");
		return asset::user("mcp-" + std::to_string(mcpGetPid()) + "-" + instanceKey + ".json");
	}

	void writeDiscovery() {
		if (!port)
			return;
		discoveryPath = resolveDiscoveryPath();
		json_t* root = json_object();
		json_object_set_new(root, "version", json_integer(1));
		json_object_set_new(root, "server", json_string(kMcpServerName));
		json_object_set_new(root, "transport", json_string("tcp"));
		json_object_set_new(root, "host", json_string("127.0.0.1"));
		json_object_set_new(root, "port", json_integer(port));
		json_object_set_new(root, "token", json_string(token.c_str()));
		json_object_set_new(root, "pid", json_integer(mcpGetPid()));
		json_object_set_new(root, "instanceId", json_string(instanceKey.c_str()));
		if (APP && APP->patch)
			json_object_set_new(root, "patchPath", json_string(APP->patch->path.c_str()));
		json_object_set_new(root, "startedAt", json_string(string::formatTimeISO(system::getUnixTime()).c_str()));
		std::string text = dumpJson(root);
		json_decref(root);
		atomicfile::FileLock lock;
		lock.lock(discoveryPath, NULL);
		std::string err;
		if (!writeDiscoveryFileSecure(discoveryPath, text, &err))
			setError(err.empty() ? ("Could not write MCP discovery file: " + discoveryPath) : err);
	}

	void removeDiscovery() {
		if (discoveryPath.empty())
			return;
		atomicfile::FileLock lock;
		lock.lock(discoveryPath, NULL);
		bool mine = false;
		std::string text;
		if (readSmallFile(discoveryPath, 64u * 1024u, &text)) {
			json_t* root = parseJsonText(text.data(), text.size());
			if (root && json_is_object(root)) {
				bool pidMatches = jsonInt(root, "pid", -1) == mcpGetPid();
				bool instanceMatches = jsonStr(root, "instanceId", "") == instanceKey;
				bool tokenMatches = !token.empty() && jsonStr(root, "token", "") == token;
				mine = pidMatches && instanceMatches && tokenMatches;
			}
			if (root)
				json_decref(root);
		}
		if (mine) {
#if !defined ARCH_WIN
			::unlink(discoveryPath.c_str());
#else
			std::remove(discoveryPath.c_str());
#endif
		}
	}

	bool startServer(int wantedPort) {
		stopServer();
		stop.store(false);
		token.clear();
		ensureToken();
		int actual = 0;
		McpSocket s = bindLoopback(wantedPort, &actual);
		if (s == kInvalidMcpSocket) {
			setError(string::f("Could not bind MCP server on 127.0.0.1:%d", wantedPort));
			return false;
		}
		listenSocket = s;
		port = actual;
		lastTriedPort = wantedPort;
		setError("");
		running.store(true);
		listenerThread = std::thread([this]() { listenerLoop(); });
		writeDiscovery();
		INFO("Rack MCP server listening on 127.0.0.1:%d (discovery: %s)", port, discoveryPath.c_str());
		return true;
	}

	bool computeDesired(bool* enabledOut, int* portOut) {
		const char* envEnabled = std::getenv("RACK_MCP");
		const char* envPort = std::getenv("RACK_MCP_PORT");
		bool instanceEnabled = enabledSetting.load(std::memory_order_acquire);
		int instancePort = portSetting.load(std::memory_order_acquire);
		bool enabled = instanceEnabled;
		int wantedPort = instancePort;
		bool envBoolSpecified = false;
		bool envBool = false;
		if (envEnabled && *envEnabled) {
			std::string v = string::lowercase(envEnabled);
			if (v == "0" || v == "false" || v == "off" || v == "no") {
				envBoolSpecified = true;
				envBool = false;
			}
			else if (v == "1" || v == "true" || v == "on" || v == "yes") {
				envBoolSpecified = true;
				envBool = true;
			}
		}
		bool envPortSpecified = false;
		if (envPort && *envPort) {
			int p = std::atoi(envPort);
			if (p >= 0 && p <= 65535) {
				wantedPort = p;
				envPortSpecified = true;
			}
		}
		if (settings::isPlugin) {
			// Plugin instances are opt-in so VST3 components do not start a
			// listener per instance (and port cascade) by default. The adapter
			// sets settings::mcpEnabled=false at runtime init; an explicit
			// Settings toggle or RACK_MCP/RACK_MCP_PORT opts in.
			if (envBoolSpecified)
				enabled = envBool;
			else if (envPortSpecified)
				enabled = true;
			else
				enabled = instanceEnabled;
		}
		else {
			if (envBoolSpecified)
				enabled = envBool;
			if (envPortSpecified && (!envBoolSpecified || envBool))
				enabled = true;
		}
		if (wantedPort < 0 || wantedPort > 65535)
			wantedPort = 0;
		*enabledOut = enabled;
		*portOut = wantedPort;
		return true;
	}

	// MCP method dispatch on UI thread. Returns true if a response object was produced.
	bool processSingle(json_t* req, json_t** responseOut) {
		if (responseOut)
			*responseOut = NULL;
		if (!req || !json_is_object(req)) {
			if (responseOut)
				*responseOut = rpcError(NULL, -32600, "Invalid Request");
			return true;
		}
		json_t* id = json_object_get(req, "id");
		const char* method = jsonStr(req, "method", NULL);
		json_t* params = json_object_get(req, "params");
		if (!method) {
			if (responseOut)
				*responseOut = rpcError(id, -32600, "Invalid Request");
			return true;
		}
		auto requireParams = [&]() -> bool {
			return params && json_is_object(params);
		};
		if (std::strcmp(method, "notifications/initialized") == 0 ||
		    std::strcmp(method, "notifications/cancelled") == 0 ||
		    std::strcmp(method, "initialized") == 0) {
			return false;
		}
		if (std::strcmp(method, "initialize") == 0) {
			std::string version = kMcpProtocolVersion;
			if (requireParams()) {
				const char* requested = jsonStr(params, "protocolVersion", "");
				if (requested && *requested)
					version = requested;
			}
			json_t* result = json_object();
			json_object_set_new(result, "protocolVersion", json_string(version.c_str()));
			json_t* caps = json_object();
			json_t* toolsCap = json_object();
			json_object_set_new(toolsCap, "listChanged", json_boolean(false));
			json_object_set_new(caps, "tools", toolsCap);
			json_t* resourcesCap = json_object();
			json_object_set_new(resourcesCap, "subscribe", json_boolean(false));
			json_object_set_new(resourcesCap, "listChanged", json_boolean(false));
			json_object_set_new(caps, "resources", resourcesCap);
			json_t* promptsCap = json_object();
			json_object_set_new(promptsCap, "listChanged", json_boolean(false));
			json_object_set_new(caps, "prompts", promptsCap);
			json_t* loggingCap = json_object();
			json_object_set_new(caps, "logging", loggingCap);
			json_object_set_new(result, "capabilities", caps);
			json_t* info = json_object();
			json_object_set_new(info, "name", json_string(kMcpServerName));
			json_object_set_new(info, "version", json_string(APP_VERSION.c_str()));
			json_object_set_new(result, "serverInfo", info);
			json_object_set_new(result, "instructions", json_string(kGuideText));
			if (responseOut && id)
				*responseOut = rpcResult(id, result);
			else
				json_decref(result);
			return id != NULL;
		}
		if (std::strcmp(method, "ping") == 0) {
			if (responseOut && id)
				*responseOut = rpcResult(id, json_object());
			return id != NULL;
		}
		if (std::strcmp(method, "tools/list") == 0) {
			json_t* result = json_object();
			json_object_set_new(result, "tools", buildToolsList());
			if (id && responseOut)
				*responseOut = rpcResult(id, result);
			else
				json_decref(result);
			return id != NULL;
		}
		if (std::strcmp(method, "tools/call") == 0) {
			if (!requireParams() || !json_object_get(params, "name")) {
				if (id && responseOut)
					*responseOut = rpcError(id, -32602, "Invalid params: name required");
				return id != NULL;
			}
			std::string toolName = jsonStr(params, "name", "");
			json_t* args = json_object_get(params, "arguments");
			json_t* result = callTool(document, toolName, args);
			if (!result) {
				if (id && responseOut)
					*responseOut = rpcError(id, -32602, "Unknown tool: " + toolName);
				return id != NULL;
			}
			if (id && responseOut)
				*responseOut = rpcResult(id, result);
			else
				json_decref(result);
			return id != NULL;
		}
		if (std::strcmp(method, "resources/list") == 0) {
			json_t* result = json_object();
			json_object_set_new(result, "resources", buildResourcesList());
			if (id && responseOut)
				*responseOut = rpcResult(id, result);
			else
				json_decref(result);
			return id != NULL;
		}
		if (std::strcmp(method, "resources/templates/list") == 0) {
			json_t* result = json_object();
			json_t* arr = json_array();
			json_t* t = json_object();
			json_object_set_new(t, "uriTemplate", json_string("rack://script/{name}"));
			json_object_set_new(t, "name", json_string("Script source"));
			json_object_set_new(t, "description", json_string("Read a user or example AngelScript file"));
			json_object_set_new(t, "mimeType", json_string("text/plain"));
			json_array_append_new(arr, t);
			json_object_set_new(result, "resourceTemplates", arr);
			if (id && responseOut)
				*responseOut = rpcResult(id, result);
			else
				json_decref(result);
			return id != NULL;
		}
		if (std::strcmp(method, "resources/read") == 0) {
			if (!requireParams() || !json_object_get(params, "uri")) {
				if (id && responseOut)
					*responseOut = rpcError(id, -32602, "Invalid params: uri required");
				return id != NULL;
			}
			std::string uri = jsonStr(params, "uri", "");
			json_t* contents = json_array();
			json_t* content = json_object();
			json_object_set_new(content, "uri", json_string(uri.c_str()));
			bool found = true;
			if (uri == "rack://patch") {
				json_object_set_new(content, "mimeType", json_string("application/json"));
				json_t* snap = buildDocumentSnapshot(document);
				json_object_set_new(content, "text", json_string(dumpJson(snap).c_str()));
				json_decref(snap);
			}
			else if (uri == "rack://api") {
				json_object_set_new(content, "mimeType", json_string("application/json"));
				json_t* manifest = document ? document->apiManifest() : NULL;
				json_object_set_new(content, "text", json_string(dumpJson(manifest).c_str()));
				if (manifest)
					json_decref(manifest);
			}
			else if (uri == "rack://scripts") {
				json_object_set_new(content, "mimeType", json_string("application/json"));
				json_t* out = json_object();
				json_object_set_new(out, "scripts", scriptrepo::list());
				json_object_set_new(out, "attached", document ? document->attachedScriptsJson() : json_array());
				json_object_set_new(content, "text", json_string(dumpJson(out).c_str()));
				json_decref(out);
			}
			else if (uri == "rack://tools") {
				json_object_set_new(content, "mimeType", json_string("application/json"));
				json_t* out = buildToolsPayload(document);
				json_object_set_new(content, "text", json_string(dumpJson(out).c_str()));
				json_decref(out);
			}
			else if (uri == "rack://guide") {
				json_object_set_new(content, "mimeType", json_string("text/markdown"));
				json_object_set_new(content, "text", json_string(kGuideText));
			}
			else if (uri == "rack://status") {
				json_object_set_new(content, "mimeType", json_string("application/json"));
				json_t* st = json_object();
				json_object_set_new(st, "running", json_boolean(running.load()));
				json_object_set_new(st, "port", json_integer(port));
				json_object_set_new(st, "host", json_string("127.0.0.1"));
				json_object_set_new(st, "pid", json_integer(mcpGetPid()));
				json_object_set_new(st, "instanceId", json_string(instanceKey.c_str()));
				json_object_set_new(st, "discoveryPath", json_string((discoveryPath.empty() ? resolveDiscoveryPath() : discoveryPath).c_str()));
				json_object_set_new(st, "patchPath", json_string((APP && APP->patch) ? APP->patch->path.c_str() : ""));
				json_object_set_new(content, "text", json_string(dumpJson(st).c_str()));
				json_decref(st);
			}
			else if (string::startsWith(uri, "rack://script/")) {
				std::string name = uri.substr(std::strlen("rack://script/"));
				std::string source, err;
				bool ok = scriptrepo::read(name, &source, false, &err);
				if (!ok)
					ok = scriptrepo::read(name, &source, true, &err);
				if (ok) {
					json_object_set_new(content, "mimeType", json_string("text/plain"));
					json_object_set_new(content, "text", json_stringn(source.data(), source.size()));
				}
				else {
					found = false;
				}
			}
			else {
				found = false;
			}
			if (!found) {
				json_decref(content);
				json_decref(contents);
				if (id && responseOut)
					*responseOut = rpcError(id, -32002, "Resource not found: " + uri);
				return id != NULL;
			}
			json_array_append_new(contents, content);
			json_t* result = json_object();
			json_object_set_new(result, "contents", contents);
			if (id && responseOut)
				*responseOut = rpcResult(id, result);
			else
				json_decref(result);
			return id != NULL;
		}
		if (std::strcmp(method, "prompts/list") == 0) {
			json_t* result = json_object();
			json_object_set_new(result, "prompts", buildPromptsList());
			if (id && responseOut)
				*responseOut = rpcResult(id, result);
			else
				json_decref(result);
			return id != NULL;
		}
		if (std::strcmp(method, "prompts/get") == 0) {
			if (!requireParams() || !json_object_get(params, "name")) {
				if (id && responseOut)
					*responseOut = rpcError(id, -32602, "Invalid params: name required");
				return id != NULL;
			}
			std::string prompt = jsonStr(params, "name", "");
			json_t* promptArgs = json_object_get(params, "arguments");
			json_t* result = json_object();
			json_t* messages = json_array();
			if (prompt == "rack_build_patch" || prompt == "rack_debug_patch") {
				std::string goal = jsonStr(promptArgs, prompt == "rack_build_patch" ? "goal" : "problem", "");
				std::string text;
				if (prompt == "rack_build_patch") {
					text = "Build this Rack patch in the live document: " + goal + "\n\n"
					       "Use the Rack MCP tools. Start with rack_get_patch, then search models with rack_list_models/rack_resolve_model, "
					       "add modules with rack_add_module, route with rack_connect, set controls with rack_set_param, and verify with rack_get_patch. "
					       "For procedural tasks use rack_run_script and read resource rack://api for AngelScript types/methods. "
					       "Prefer small undoable steps and save with rack_save_patch if requested.";
				}
				else {
					text = "Diagnose this Rack patch problem: " + goal + "\n\n"
					       "Inspect the live document with rack_get_patch and rack_get_module, check parameters/cables/subpatches/panels/scripts, "
					       "then propose and apply minimal fixes using the Rack MCP tools. Verify results with rack_get_patch and report what changed.";
				}
				json_object_set_new(result, "description", json_string(prompt == "rack_build_patch" ? "Build a Rack patch from a goal" : "Diagnose and fix a Rack patch"));
				json_t* msg = json_object();
				json_object_set_new(msg, "role", json_string("user"));
				json_t* content = json_object();
				json_object_set_new(content, "type", json_string("text"));
				json_object_set_new(content, "text", json_string(text.c_str()));
				json_object_set_new(msg, "content", content);
				json_array_append_new(messages, msg);
			}
			else {
				json_decref(messages);
				json_decref(result);
				if (id && responseOut)
					*responseOut = rpcError(id, -32602, "Unknown prompt: " + prompt);
				return id != NULL;
			}
			json_object_set_new(result, "messages", messages);
			if (id && responseOut)
				*responseOut = rpcResult(id, result);
			else
				json_decref(result);
			return id != NULL;
		}
		if (std::strcmp(method, "logging/setLevel") == 0) {
			if (id && responseOut)
				*responseOut = rpcResult(id, json_object());
			return id != NULL;
		}
		if (!id)
			return false;
		if (responseOut)
			*responseOut = rpcError(id, -32601, "Method not found: " + std::string(method));
		return true;
	}

	bool processRequestLine(json_t* parsed, std::string* responseOut) {
		if (!parsed) {
			if (responseOut)
				*responseOut = dumpErrorCompact(NULL, -32700, "Parse error");
			return true;
		}
		if (json_is_array(parsed)) {
			size_t n = json_array_size(parsed);
			if (n == 0) {
				if (responseOut)
					*responseOut = dumpErrorCompact(NULL, -32600, "Invalid Request");
				return true;
			}
			if (n > kMcpMaxBatchRequests) {
				if (responseOut)
					*responseOut = dumpErrorCompact(NULL, -32600, "Batch too large (max 64)");
				return true;
			}
			json_t* responses = json_array();
			for (size_t i = 0; i < n; i++) {
				json_t* req = json_array_get(parsed, i);
				json_t* resp = NULL;
				processSingle(req, &resp);
				if (resp)
					json_array_append_new(responses, resp);
			}
			if (json_array_size(responses) == 0) {
				json_decref(responses);
				return false;
			}
			if (responseOut)
				*responseOut = dumpJson(responses, JSON_COMPACT);
			json_decref(responses);
			return true;
		}
		json_t* resp = NULL;
		bool ok = processSingle(parsed, &resp);
		if (!ok || !resp) {
			if (resp)
				json_decref(resp);
			return false;
		}
		if (responseOut)
			*responseOut = dumpJson(resp, JSON_COMPACT);
		json_decref(resp);
		return true;
	}
};


McpServer::McpServer(Document* doc) {
	internal = new Internal();
	internal->document = doc;
	internal->instanceKey = mcpInstanceKeyForDocument(doc);
	internal->enabledSetting.store(settings::mcpEnabled, std::memory_order_release);
	internal->portSetting.store(settings::mcpPort, std::memory_order_release);
}


McpServer::~McpServer() {
	delete internal;
}


void McpServer::requestRestart() {
	if (internal)
		internal->restartRequested.store(true, std::memory_order_release);
}


bool McpServer::getEnabledSetting() const {
	return internal ? internal->enabledSetting.load(std::memory_order_acquire) : false;
}


void McpServer::setEnabledSetting(bool enabled) {
	if (!internal)
		return;
	internal->enabledSetting.store(enabled, std::memory_order_release);
	internal->restartRequested.store(true, std::memory_order_release);
}


int McpServer::getPortSetting() const {
	return internal ? internal->portSetting.load(std::memory_order_acquire) : 0;
}


void McpServer::setPortSetting(int port) {
	if (!internal)
		return;
	if (port < 0 || port > 65535)
		port = 0;
	internal->portSetting.store(port, std::memory_order_release);
	internal->restartRequested.store(true, std::memory_order_release);
}


bool McpServer::running() const {
	return internal && internal->running.load();
}


int McpServer::port() const {
	return internal ? internal->port : 0;
}


std::string McpServer::discoveryPath() const {
	return internal ? internal->discoveryPath : "";
}


json_t* McpServer::statusJson() const {
	json_t* st = json_object();
	if (!internal)
		return st;
	json_object_set_new(st, "enabled", json_boolean(internal->desiredEnabled));
	json_object_set_new(st, "running", json_boolean(internal->running.load()));
	json_object_set_new(st, "host", json_string("127.0.0.1"));
	json_object_set_new(st, "port", json_integer(internal->port));
	json_object_set_new(st, "token", json_string(internal->token.c_str()));
	std::string dp = internal->discoveryPath;
	if (dp.empty())
		dp = internal->resolveDiscoveryPath();
	json_object_set_new(st, "discoveryPath", json_string(dp.c_str()));
	json_object_set_new(st, "pid", json_integer(mcpGetPid()));
	json_object_set_new(st, "instanceId", json_string(internal->instanceKey.c_str()));
	json_object_set_new(st, "connections", json_integer(internal->connectionCount.load()));
	json_object_set_new(st, "requests", json_integer((json_int_t) internal->requestCount.load()));
	std::string err = internal->getError();
	if (!err.empty())
		json_object_set_new(st, "error", json_string(err.c_str()));
	json_object_set_new(st, "patchPath", json_string((APP && APP->patch) ? APP->patch->path.c_str() : ""));
	return st;
}


bool McpServer::handleRequestLine(const std::string& line, std::string* responseOut) {
	if (!internal)
		return false;
	if (responseOut)
		responseOut->clear();
	if (line.size() > kMcpMaxRequestBytes) {
		if (responseOut)
			*responseOut = dumpErrorCompact(NULL, -32600, "Request too large");
		return true;
	}
	json_t* parsed = parseJsonText(line.data(), line.size());
	bool ok = internal->processRequestLine(parsed, responseOut);
	if (parsed)
		json_decref(parsed);
	return ok;
}


void McpServer::setUiActive(bool active) {
	if (!internal)
		return;
	Internal& in = *internal;
	bool wasActive = in.uiActive.exchange(active, std::memory_order_acq_rel);
	if (active) {
		if (!wasActive)
			in.restartRequested.store(true, std::memory_order_release);
		return;
	}
	if (wasActive) {
		in.restartRequested.store(false, std::memory_order_release);
		in.stopServer();
	}
}


void McpServer::step() {
	if (!internal)
		return;
	Internal& in = *internal;
	if (!in.uiActive.load(std::memory_order_acquire)) {
		if (in.running.load(std::memory_order_acquire) || in.listenerThread.joinable())
			in.stopServer();
		return;
	}

	// Sync desired config (settings + env).
	bool enabled = false;
	int wantedPort = 0;
	in.computeDesired(&enabled, &wantedPort);
	in.desiredEnabled = enabled;
	in.desiredPort = wantedPort;
	int wantFixedPort = wantedPort;
	// Changing settings/env while running restarts only when needed.
	if (in.restartRequested.exchange(false, std::memory_order_acq_rel)) {
		in.stopServer();
		in.lastWantedPort = -1;
	}
	if (!enabled) {
		if (in.running.load() || in.listenerThread.joinable())
			in.stopServer();
		return;
	}
	if (!in.running.load() || in.lastWantedPort != wantFixedPort) {
		// Only restart when not running or the requested port changed since last start.
		double now = system::getTime();
		if (!in.running.load()) {
			bool due = in.lastWantedPort != wantFixedPort || now - in.lastStartAttempt >= 5.0;
			if (due) {
				in.lastWantedPort = wantFixedPort;
				in.lastStartAttempt = now;
				if (!in.startServer(wantFixedPort))
					WARN("Rack MCP: %s", in.getError().c_str());
			}
		}
		else if (in.lastWantedPort != wantFixedPort) {
			in.stopServer();
			in.lastWantedPort = wantFixedPort;
			in.lastStartAttempt = now;
			if (!in.startServer(wantFixedPort))
				WARN("Rack MCP: %s", in.getError().c_str());
		}
	}
	if (!in.running.load())
		return;

	// Keep discovery file fresh if patch path changed.
	std::string patchPath = (APP && APP->patch) ? APP->patch->path : "";
	if (patchPath != in.lastPatchPath && !in.discoveryPath.empty()) {
		in.lastPatchPath = patchPath;
		in.writeDiscovery();
	}

	// Never execute document mutations while Rack owns a history transaction
	// (e.g. user dragging a cable/knob); read-only tools and debugger/editor
	// control may still run. Process at most one job per UI frame so heavy or
	// queued requests cannot stall the frame indefinitely.
	bool txActive = APP && APP->history && APP->history->isTransactionActive();
	std::shared_ptr<UiJob> job;
	{
		std::lock_guard<std::mutex> lock(in.queueMutex);
		for (auto it = in.jobs.begin(); it != in.jobs.end();) {
			std::shared_ptr<UiJob> candidate = *it;
			if (!candidate) {
				it = in.jobs.erase(it);
				continue;
			}
			bool cancelled = false;
			{
				std::lock_guard<std::mutex> jl(candidate->mutex);
				cancelled = candidate->cancelled;
			}
			if (cancelled) {
				it = in.jobs.erase(it);
				continue;
			}
			if (txActive && !mcpJobAllowedDuringTransaction(candidate->request)) {
				++it;
				continue;
			}
			job = candidate;
			in.jobs.erase(it);
			break;
		}
	}
	if (!job)
		return;
	{
		std::lock_guard<std::mutex> jl(job->mutex);
		if (job->cancelled)
			return;
	}
	std::string response;
	json_t* req = job->request;
	// processRequestLine builds responses for requests/errors and skips notifications.
	bool hasResponse = in.processRequestLine(req, &response);
	{
		std::lock_guard<std::mutex> jl(job->mutex);
		if (job->request) {
			json_decref(job->request);
			job->request = NULL;
		}
		job->hasResponse = hasResponse;
		job->response = response;
		job->done = true;
	}
	job->cv.notify_all();
}


} // namespace doc
} // namespace app
} // namespace rack
