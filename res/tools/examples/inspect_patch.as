// Inspect the current patch.

void main() {
    println("Patch: " + rack.moduleCount + " modules, " + rack.cableCount + " cables");
    auto mods = rack.modules();
    for (uint i = 0; i < mods.length(); i++) {
        auto m = mods[i];
        println("  #" + m.id + " " + m.fullName + " [" + m.subpatchName + "]");
        for (uint p = 0; p < m.paramCount; p++) {
            auto param = m.param(p);
            println("      " + param.name + " = " + param.displayValue);
        }
    }
}
