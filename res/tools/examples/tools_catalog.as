// Tools catalog — inspect My Tools, examples and metadata from AngelScript.
//
// Run from the Tools manager, with :run tools_catalog.as, or with the MCP tool
// rack_run_tool({name:"tools_catalog.as"}). The script is read-only.

void main() {
    auto tools = scripts.list();
    println("My Tools: " + tools.length());
    for (uint i = 0; i < tools.length(); i++) {
        auto t = tools[i];
        string flags = "";
        if (t.favorite)
            flags += " [favorite]";
        if (t.inPatch)
            flags += " [in patch]";
        println("  " + t.name + flags + " — " + t.description);
        if (t.tags.length() > 0)
            println("      tags: " + t.tags);
    }

    auto examples = scripts.examples();
    println("Examples: " + examples.length());
    for (uint i = 0; i < examples.length(); i++) {
        auto e = examples[i];
        println("  " + e.name + " — " + e.description);
    }

    auto favs = scripts.favorites();
    println("Favorites: " + favs.length());
    auto recent = scripts.recent();
    println("Recent: " + recent.length());
    for (uint i = 0; i < recent.length(); i++)
        println("  " + recent[i]);

    auto attached = scripts.attached();
    println("Attached to patch: " + attached.length());
    for (uint i = 0; i < attached.length(); i++) {
        auto a = attached[i];
        println("  " + a.name + (a.enabled ? " enabled" : " disabled") +
                (a.autorun ? " autorun" : "") +
                (a.sourceDiffers ? " (differs from file)" : ""));
    }

    // Management calls (require a privileged run such as the console):
    // string copy = scripts.duplicate("hello.as", false);
    // scripts.setFavorite(copy, true);
    // scripts.setMetadata(copy, "My tool", "demo, utility", true);
    // string created = scripts.writeNew("my_tool", "void main() { println(\"hi\"); }");
    // string imported = scripts.importTool("/absolute/path/to/tool.as");
    // scripts.syncAttached("on_tick.as");
    // string saved = scripts.saveAttachedAsTool("on_tick.as", "my_tick.as");
    // string json = scripts.metadataJson();
    println(scripts.metadataJson());
}
