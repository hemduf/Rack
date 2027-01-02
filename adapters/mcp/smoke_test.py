#!/usr/bin/env python3
"""Reproducible smoke test for the Rack MCP server and stdio bridge.

Requires a running Rack standalone/VST3 instance with MCP enabled (default).
Performs read-only checks, a UI navigation round-trip (restoring the initial
interface), an app-window screenshot check and a side-effect-free AngelScript
run, first over direct authenticated TCP and then through `rack-mcp` stdio.

Usage:
  python3 adapters/mcp/smoke_test.py [--discovery PATH] [--bridge PATH]
                                     [--wait SECONDS] [--skip-bridge]
"""
import argparse
import base64
import json
import os
import socket
import subprocess
import sys
import time
from pathlib import Path


def default_discovery():
    env = os.environ.get("RACK_MCP_DISCOVERY")
    if env:
        return Path(env)
    user = os.environ.get("RACK_USER_DIR")
    if user:
        return Path(user) / "mcp.json"
    if sys.platform == "darwin":
        return Path.home() / "Library/Application Support/Rack2/mcp.json"
    if os.name == "nt":
        return Path(os.environ.get("LOCALAPPDATA", ".")) / "Rack2/mcp.json"
    base = os.environ.get("XDG_DATA_HOME") or str(Path.home() / ".local/share")
    return Path(base) / "Rack2/mcp.json"


def wait_for_discovery(path, timeout):
    deadline = time.time() + timeout
    last_error = None
    while time.time() < deadline:
        try:
            return json.loads(path.read_text())
        except Exception as error:  # not written yet, or being replaced
            last_error = error
            time.sleep(0.1)
    raise RuntimeError(f"No MCP discovery at {path} after {timeout:.1f}s ({last_error})")


class DirectClient:
    def __init__(self, host, port, token, timeout=10):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.settimeout(timeout)
        self.file = self.sock.makefile("rwb", buffering=0)
        self.file.write((json.dumps({"rackAuth": token}) + "\n").encode())
        reply = self.file.readline().decode().strip()
        if reply != '{"rackAuth":"ok"}':
            raise RuntimeError(f"MCP authentication failed: {reply!r}")
        self.next_id = 0

    def send(self, message):
        self.file.write((json.dumps(message) + "\n").encode())

    def recv(self):
        line = self.file.readline()
        if not line:
            raise RuntimeError("MCP connection closed")
        return json.loads(line.decode())

    def rpc(self, method, params=None, notify=False):
        request = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            request["params"] = params
        if notify:
            self.send(request)
            return None
        self.next_id += 1
        request["id"] = self.next_id
        self.send(request)
        reply = self.recv()
        if reply.get("id") != self.next_id:
            raise RuntimeError(f"Unexpected MCP response id: {reply.get('id')}")
        if "error" in reply:
            raise RuntimeError(f"{method} failed: {reply['error']}")
        return reply["result"]

    def call(self, name, arguments=None):
        result = self.rpc("tools/call", {"name": name, "arguments": arguments or {}})
        text = result["content"][0]["text"]
        if result.get("isError"):
            raise RuntimeError(f"{name} error: {text}")
        return result, text

    def close(self):
        try:
            self.file.close()
        finally:
            self.sock.close()


def check(condition, message):
    if not condition:
        raise AssertionError(message)
    print(f"  ok  {message}")


def test_direct(discovery, wait):
    print("Direct TCP:")
    disc = wait_for_discovery(discovery, wait)
    check(disc.get("transport") == "tcp" and disc.get("host") == "127.0.0.1", "discovery uses loopback TCP")
    check(len(disc.get("token", "")) >= 16, "discovery contains a token")

    # Wrong token must be rejected.
    denied = socket.create_connection(("127.0.0.1", disc["port"]), timeout=5)
    denied.sendall((json.dumps({"rackAuth": "wrong-token"}) + "\n").encode())
    reply = denied.recv(256).decode()
    denied.close()
    check('"denied"' in reply, "bad token is rejected")

    client = DirectClient(disc["host"], disc["port"], disc["token"], timeout=30)
    try:
        init = client.rpc("initialize", {
            "protocolVersion": "2025-06-18",
            "capabilities": {},
            "clientInfo": {"name": "rack-smoke-test", "version": "1.0"},
        })
        check(init["serverInfo"]["name"] == "Rack MCP", "initialize returns Rack MCP server info")
        check("tools" in init["capabilities"] and "resources" in init["capabilities"], "capabilities include tools/resources")
        client.rpc("notifications/initialized", notify=True)
        check(client.rpc("ping") == {}, "ping returns empty object")

        tools = client.rpc("tools/list")["tools"]
        names = {tool["name"] for tool in tools}
        check(len(tools) == 130, f"tools/list returns 130 tools (got {len(tools)})")
        check(all(name.startswith("rack_") for name in names), "all tools are rack_*")
        check({"rack_get_patch", "rack_add_module", "rack_run_script", "rack_set_panel",
               "rack_get_panel_design", "rack_create_panel_design", "rack_design_add_component",
               "rack_design_add_macro", "rack_design_add_binding", "rack_design_add_view",
               "rack_set_panel_view", "rack_open_panel_designer", "rack_close_panel_designer",
               "rack_design_add_asset", "rack_design_move_layer", "rack_design_duplicate_view",
               "rack_select_all", "rack_get_selection", "rack_set_presentation_open_on_load", "rack_update_attached_script",
               "rack_editor_debug", "rack_editor_save", "rack_list_audio_sources", "rack_audio_source", "rack_audio_snapshot",
               "rack_design_add_audio_source", "rack_design_update_audio_source",
               "rack_design_remove_audio_source",
               "rack_get_interface", "rack_list_interfaces", "rack_navigate", "rack_screenshot",
               "rack_list_tools", "rack_set_tool_metadata", "rack_duplicate_tool", "rack_write_new_tool",
               "rack_import_tool", "rack_use_tool", "rack_sync_attached_script", "rack_save_attached_as_tool",
               "rack_run_tool", "rack_get_patch_thumbnail", "rack_get_selection_thumbnail",
               "rack_monad_list", "rack_monad_get", "rack_monad_create", "rack_monad_create_from_selection", "rack_monad_join",
               "rack_monad_rename", "rack_monad_unlink", "rack_monad_set_shared_params",
               "rack_monad_set_param_shared", "rack_monad_set_sync_outputs"} <= names,
              "expected core, audio, debug, panel designer, tools, thumbnail and monad tools are present")

        resources = {r["uri"] for r in client.rpc("resources/list")["resources"]}
        check({"rack://patch", "rack://api", "rack://scripts", "rack://tools", "rack://guide", "rack://status"} <= resources, "resources/list exposes expected URIs")
        templates = client.rpc("resources/templates/list")["resourceTemplates"]
        check(any(t["uriTemplate"] == "rack://script/{name}" for t in templates), "script resource template is registered")

        prompts = client.rpc("prompts/list")["prompts"]
        check({p["name"] for p in prompts} == {"rack_build_patch", "rack_debug_patch"}, "prompts/list exposes build/debug prompts")

        guide = client.rpc("resources/read", {"uri": "rack://guide"})["contents"][0]["text"]
        check(guide.startswith("# Rack MCP"), "rack://guide returns markdown guide")
        status = json.loads(client.rpc("resources/read", {"uri": "rack://status"})["contents"][0]["text"])
        check(status.get("running") is True and status.get("port") == disc["port"], "rack://status reports running endpoint")
        api = json.loads(client.rpc("resources/read", {"uri": "rack://api"})["contents"][0]["text"])
        check(len(api) == 713, f"rack://api manifest has 713 entries (got {len(api)})")
        check(all(e.get("category") and e.get("name") and e.get("signature") for e in api), "manifest entries have category/name/signature")
        api_names = {(e["category"], e["name"]) for e in api}
        check({("Panel", "createImage"), ("CanvasImage", "invalidate"), ("Canvas", "drawImage"),
               ("Path", "addPolyline"), ("Canvas", "strokePath"), ("Panel", "get_drawMs"),
               ("Canvas", "textSpaced"), ("Canvas", "drawImageRegion"), ("CanvasImage", "resize")} <= api_names,
              "manifest exposes CanvasImage cache, Path batching, text spacing and perf metrics APIs")
        check({("Rack", "get_interface"), ("Rack", "get_currentInterface"), ("Rack", "interfaces"),
               ("Rack", "navigate"), ("Rack", "setInterface"), ("Rack", "nextInterface"),
               ("Rack", "prevInterface"), ("Rack", "screenshot")} <= api_names,
              "manifest exposes interface navigation and app-window screenshot APIs")
        check({("Rack", "getPresentationView"), ("Rack", "presentationViews"), ("Rack", "getPanelView"),
               ("Rack", "panelViews"), ("Rack", "getPresentationOpenOnLoad"), ("Rack", "setPresentationOpenOnLoad"),
               ("Rack", "reloadPanels"), ("Rack", "reloadPresentation"), ("Rack", "get_focusSubpatchId"),
               ("Rack", "createPanelDesign"), ("Rack", "designOp"),
               ("Subpatch", "get_panelView"), ("Subpatch", "panelViews"), ("Subpatch", "setPanelView"),
               ("Panel", "renameView"), ("Panel", "removeView"), ("Panel", "moveView"), ("Panel", "duplicateView"),
               ("Scripts", "duplicate"), ("Scripts", "writeNew"), ("Scripts", "importTool"),
               ("Scripts", "metadataJson"), ("Scripts", "setMetadata"), ("Scripts", "setFavorite"),
               ("Scripts", "recent"), ("Scripts", "favorites"), ("Scripts", "syncAttached"),
               ("Scripts", "saveAttachedAsTool"), ("ScriptInfo", "get_description"), ("ScriptInfo", "get_favorite"),
               ("Rack", "patchThumbnail"), ("Rack", "selectionThumbnail"),
               ("Rack", "listMonadGroups"), ("Rack", "createMonad"), ("Rack", "joinMonad"),
               ("Rack", "unlinkMonad"), ("Rack", "setMonadParamShared"), ("Rack", "setMonadSyncOutputs"),
               ("Rack", "monadInfo"), ("Rack", "renameMonad"), ("Rack", "createMonadFromSelection"), ("Rack", "createMonadFromModules"), ("Module", "monadIsLinked"),
               ("Module", "monadName"), ("Module", "monadSetName"), ("Module", "monadSharedParams"),
               ("Module", "monadSetParamShared"), ("Module", "monadCreate"), ("Module", "monadJoin")} <= api_names,
              "manifest exposes views, presentation lifecycle and Tools/Scripts APIs")

        result, text = client.call("rack_get_patch")
        patch = json.loads(text)
        check("structuredContent" in result and all(k in patch for k in ("info", "modules", "cables", "subpatches")), "rack_get_patch returns document snapshot")
        _, text = client.call("rack_get_selection")
        selection = json.loads(text)
        check(isinstance(selection, dict) and
              all(k in selection for k in ("moduleIds", "subpatchIds", "modules", "subpatches",
                                           "moduleCount", "subpatchCount", "count", "hasSelection")) and
              selection.get("moduleCount") == len(selection.get("moduleIds", [])) and
              selection.get("subpatchCount") == len(selection.get("subpatchIds", [])),
              "rack_get_selection returns selected modules and subpatches")
        _, text = client.call("rack_get_selection", {"detailed": False})
        brief_selection = json.loads(text)
        check(isinstance(brief_selection, dict) and "moduleIds" in brief_selection and "modules" not in brief_selection,
              "rack_get_selection detailed:false returns ids only")
        _, text = client.call("rack_list_models", {"query": "tag:oscillator", "limit": 3})
        models = json.loads(text)
        check(isinstance(models, list) and len(models) <= 3, "rack_list_models filters and limits results")
        _, text = client.call("rack_get_presentation")
        presentation = json.loads(text)
        check(isinstance(presentation, dict) and
              all(k in presentation for k in ("has", "built", "activeView", "views", "viewCount", "openOnLoad")),
              "rack_get_presentation returns presentation state and views")
        _, text = client.call("rack_list_tools")
        tool_catalog = json.loads(text)
        check(isinstance(tool_catalog, dict) and
              all(k in tool_catalog for k in ("tools", "examples", "metadata", "recent", "attached")) and
              len(tool_catalog.get("examples", [])) >= 9 and
              any(e.get("name") == "tools_catalog.as" for e in tool_catalog.get("examples", [])) and
              all("source" not in a for a in tool_catalog.get("attached", [])),
              "rack_list_tools returns tools, examples, metadata, recent and attached state")
        _, text = client.call("rack_run_tool", {"name": "tools_catalog.as", "builtin": True})
        tool_run = json.loads(text)
        check(tool_run.get("ok") is True and "My Tools:" in tool_run.get("output", "") and
              "Examples:" in tool_run.get("output", "") and tool_run.get("builtin") is True,
              "rack_run_tool executes a bundled tool and returns its output")
        _, text = client.call("rack_run_script", {
            "source": 'void main() { println(rack.presentationViews().length()); println(rack.get_focusSubpatchId()); println(scripts.favorites().length()); println(scripts.metadataJson().length() > 1); }',
        })
        tool_script = json.loads(text)
        tool_lines = tool_script.get("output", "").strip().splitlines()
        check(tool_script.get("ok") is True and len(tool_lines) == 4 and tool_lines[1] == "0" and tool_lines[3] == "true",
              "script API exposes views, focus, favorites and metadata")
        _, text = client.call("rack_get_panel_design", {"target": "presentation"})
        design = json.loads(text)
        check(isinstance(design, dict) and all(k in design for k in ("hasDesign", "design", "synced", "built", "designerActive")),
              "rack_get_panel_design returns design state")
        _, text = client.call("rack_get_interface")
        interface_state = json.loads(text)
        check(isinstance(interface_state, dict) and interface_state.get("interface") in
              {e.get("id") for e in interface_state.get("interfaces", [])} and
              "browserVisible" in interface_state and "browserPinned" in interface_state,
              "rack_get_interface returns current interface state")
        _, text = client.call("rack_list_interfaces")
        interfaces = json.loads(text)
        interface_ids = {e.get("id") for e in interfaces.get("interfaces", [])}
        check(interfaces.get("count") == len(interfaces.get("interfaces", [])) and
              {"rack", "nodal", "split", "presentation", "presentation-split",
               "designer", "browser", "script", "settings", "tips"} <= interface_ids,
              "rack_list_interfaces lists all canonical interfaces")

        initial_interface = interface_state
        target_interface = "nodal" if initial_interface.get("interface") == "rack" else "rack"
        _, text = client.call("rack_navigate", {"target": target_interface})
        nav = json.loads(text)
        check(nav.get("ok") is True and nav.get("interface") == target_interface and nav.get("fallback") is False and
              "browserVisible" in nav and "browserPinned" in nav,
              f"rack_navigate switches to {target_interface} via the target alias")

        _, text = client.call("rack_run_script", {
            "source": 'void main() { println(rack.navigate("script", "editor")); println(rack.get_interface()); println(rack.navigate("rack")); }',
        })
        nav_script = json.loads(text)
        nav_lines = nav_script.get("output", "").strip().splitlines()
        check(nav_script.get("ok") is True and nav_lines == ["true", "script", "true"],
              "script rack.navigate supports interface and tab options")

        _, text = client.call("rack_navigate", {"interface": "tools"})
        nav = json.loads(text)
        check(nav.get("ok") is True and nav.get("interface") == "tools" and
              nav.get("toolsManagerOpen") is True and nav.get("toolsManagerPage") == 0,
              "rack_navigate opens the Tools manager")
        _, text = client.call("rack_navigate", {"interface": "launcher"})
        nav = json.loads(text)
        check(nav.get("ok") is True and nav.get("interface") == "launcher" and
              nav.get("toolLauncherOpen") is True and nav.get("toolsManagerOpen") is False,
              "rack_navigate opens the Tool launcher")
        _, text = client.call("rack_navigate", {"interface": "script", "tab": "patch"})
        nav = json.loads(text)
        check(nav.get("ok") is True and nav.get("interface") == "tools" and
              nav.get("toolsManagerOpen") is True and nav.get("toolsManagerPage") == 2,
              "legacy patch tab alias opens In This Patch")
        _, text = client.call("rack_navigate", {"interface": "script", "tab": "library"})
        nav = json.loads(text)
        check(nav.get("ok") is True and nav.get("interface") == "tools" and
              nav.get("toolsManagerOpen") is True,
              "legacy library tab alias opens Tools manager")

        _, text = client.call("rack_editor_state")
        editor_state = json.loads(text)
        check(editor_state.get("context") in ("tool", "interface", "new") and
              editor_state.get("sourceOfTruth") in ("file", "patch", "patch-copy"),
              "rack_editor_state exposes the editing context and source of truth")

        _, text = client.call("rack_navigate", {"interface": "settings", "page": "library"})
        nav = json.loads(text)
        check(nav.get("ok") is True and nav.get("interface") == "settings" and
              nav.get("settingsPage") == "library" and nav.get("settingsPageIndex") == 5,
              "rack_navigate opens the Settings Library page")
        _, text = client.call("rack_navigate", {"interface": "settings", "page": "modules"})
        nav = json.loads(text)
        check(nav.get("ok") is True and nav.get("interface") == "settings" and
              nav.get("settingsPage") == "modules" and nav.get("settingsPageIndex") == 4,
              "rack_navigate switches between Settings pages")
        _, text = client.call("rack_navigate", {"interface": "settings", "page": "navigation"})
        nav = json.loads(text)
        check(nav.get("ok") is True and nav.get("interface") == "settings" and
              nav.get("settingsPage") == "navigation" and nav.get("settingsPageIndex") == 2,
              "rack_navigate opens the Settings Navigation page")
        _, text = client.call("rack_navigate", {"interface": "settings", "page": "library"})
        nav = json.loads(text)
        check(nav.get("ok") is True and nav.get("interface") == "settings" and
              nav.get("settingsPage") == "library" and nav.get("settingsPageIndex") == 5,
              "rack_navigate returns to the Settings Library page")

        restore_args = {"interface": initial_interface.get("interface")}
        if initial_interface.get("interface") in ("script", "presentation-split"):
            restore_args["tab"] = initial_interface.get("scriptTab", "editor")
        if initial_interface.get("interface") in ("presentation", "presentation-split") and initial_interface.get("presentationView"):
            restore_args["view"] = initial_interface["presentationView"]
        if initial_interface.get("interface") == "designer":
            restore_args["designerTarget"] = initial_interface.get("designerTarget") or "presentation"
            if initial_interface.get("designerSubpatchId"):
                restore_args["subpatchId"] = initial_interface["designerSubpatchId"]
        if initial_interface.get("interface") == "settings" and initial_interface.get("settingsPage"):
            restore_args["page"] = initial_interface["settingsPage"]
        _, text = client.call("rack_navigate", restore_args)
        restored = json.loads(text)
        check(restored.get("ok") is True and restored.get("interface") == initial_interface.get("interface"),
              "rack_navigate restores the initial interface")

        result, text = client.call("rack_screenshot")
        shot = json.loads(text)
        content = result.get("content", [])
        image = next((item for item in content if item.get("type") == "image"), None)
        png = base64.b64decode(image["data"]) if image and image.get("data") else b""
        check(shot.get("ok") is True and shot.get("source") == "rack-window" and
              shot.get("mimeType") == "image/png" and
              [item.get("type") for item in content[:2]] == ["text", "image"] and
              image is not None and image.get("mimeType") == "image/png" and
              png[:8] == b"\x89PNG\r\n\x1a\n" and
              shot.get("width", 0) > 0 and shot.get("height", 0) > 0 and
              shot.get("interface") == restored.get("interface") and
              isinstance(result.get("structuredContent"), dict),
              "rack_screenshot returns Rack-window PNG image content and metadata")
        check(any(e.get("name") == "getPanelDesign" and e.get("category") == "Rack" for e in api),
              "api manifest exposes designer methods")
        _, text = client.call("rack_list_script_api", {"query": "addModule", "limit": 5})
        entries = json.loads(text)
        check(isinstance(entries, list) and len(entries) >= 1, "rack_list_script_api filters the manifest")

        result, text = client.call("rack_run_script", {"source": 'void main() { println("smoke-ok"); }'})
        script = json.loads(text)
        check(script.get("ok") is True and "smoke-ok" in script.get("output", ""), "rack_run_script executes and returns output")
        check(json.loads(text).get("ok") is True, "script result parses as JSON")
        _, text = client.call("rack_run_script", {"source": 'void main() { println(rack.get_interface()); println(rack.currentInterface); }'})
        script = json.loads(text)
        lines = script.get("output", "").strip().splitlines()
        check(script.get("ok") is True and len(lines) == 2 and lines[0] == interface_state.get("interface") and lines[1] == lines[0],
              "rack_run_script reads the current interface via script API")
        _, text = client.call("rack_run_script", {"source": 'void main() { auto ids = rack.selected(); auto mods = rack.selectedModules(); auto spids = rack.selectedSubpatchIds(); auto sps = rack.selectedSubpatches(); assert(ids.length() == mods.length()); assert(spids.length() == sps.length()); println(ids.length() + ":" + spids.length()); }'})
        script = json.loads(text)
        check(script.get("ok") is True and len(script.get("output", "").strip().split(":")) == 2,
              "rack_run_script reads selected modules and subpatches")

        client.next_id += 1
        client.send({"jsonrpc": "2.0", "id": client.next_id, "method": "tools/call",
                     "params": {"name": "rack_does_not_exist", "arguments": {}}})
        reply = client.recv()
        check("error" in reply or reply.get("result", {}).get("isError") is True,
              "unknown tool returns an error")
    finally:
        client.close()


def test_bridge(bridge, discovery, wait):
    print("Stdio bridge:")
    env = os.environ.copy()
    env["RACK_MCP_DISCOVERY"] = str(discovery)
    env["RACK_MCP_WAIT_MS"] = str(int(max(1.0, wait) * 1000))
    proc = subprocess.Popen([bridge], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, env=env, text=True, bufsize=1)
    next_id = 0

    def rpc(method, params=None, notify=False):
        nonlocal next_id
        message = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            message["params"] = params
        if notify:
            proc.stdin.write(json.dumps(message) + "\n")
            proc.stdin.flush()
            return None
        next_id += 1
        message["id"] = next_id
        proc.stdin.write(json.dumps(message) + "\n")
        proc.stdin.flush()
        line = proc.stdout.readline()
        if not line:
            raise RuntimeError("Bridge closed stdout: " + proc.stderr.read())
        reply = json.loads(line)
        if "error" in reply:
            raise RuntimeError(f"Bridge {method} failed: {reply['error']}")
        return reply["result"]

    try:
        init = rpc("initialize", {"protocolVersion": "2025-06-18", "capabilities": {},
                                  "clientInfo": {"name": "rack-bridge-smoke", "version": "1.0"}})
        check(init["serverInfo"]["name"] == "Rack MCP", "bridge initialize succeeds")
        rpc("notifications/initialized", notify=True)
        tools = rpc("tools/list")["tools"]
        check(len(tools) == 130, "bridge tools/list returns 130 tools")
        result = rpc("tools/call", {"name": "rack_get_patch", "arguments": {}})
        check(not result.get("isError") and json.loads(result["content"][0]["text"])["info"] is not None, "bridge tools/call works")
        guide = rpc("resources/read", {"uri": "rack://guide"})["contents"][0]["text"]
        check(guide.startswith("# Rack MCP"), "bridge resources/read works")
        prompt = rpc("prompts/get", {"name": "rack_build_patch", "arguments": {"goal": "test"}})
        check(len(prompt.get("messages", [])) >= 1, "bridge prompts/get works")
    finally:
        proc.stdin.close()
        try:
            code = proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            code = proc.wait()
        stderr = proc.stderr.read().strip()
    check(code == 0, f"bridge exits cleanly on stdin EOF (code {code}){': ' + stderr if stderr else ''}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--discovery", type=Path, default=default_discovery())
    parser.add_argument("--bridge", default=str(Path(__file__).resolve().parents[2] / "rack-mcp"))
    parser.add_argument("--wait", type=float, default=8.0)
    parser.add_argument("--skip-bridge", action="store_true")
    args = parser.parse_args()

    try:
        test_direct(args.discovery, args.wait)
        if not args.skip_bridge:
            test_bridge(args.bridge, args.discovery, args.wait)
    except Exception as error:
        print(f"SMOKE TEST FAILED: {error}", file=sys.stderr)
        return 1
    print("SMOKE TEST PASSED")
    return 0


if __name__ == "__main__":
    sys.exit(main())
