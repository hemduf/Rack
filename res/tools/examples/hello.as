// Hello world — AngelScript console example.
// Run with :run hello.as, the Tools manager (Ctrl/Cmd+Shift+T) or the Run action.

void main() {
    println("Hello from AngelScript!");
    auto models = rack.findModels("tag:oscillator");
    println("Oscillator models available: " + models.length());
    for (uint i = 0; i < models.length() && i < 5; i++)
        println("  " + models[i].plugin + ":" + models[i].slug + " — " + models[i].fullName);
}
