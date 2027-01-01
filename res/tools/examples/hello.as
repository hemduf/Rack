// Hello world — AngelScript console example.
// Run with :run hello.as or the Run button in the Library tab.

void main() {
    println("Hello from AngelScript!");
    auto models = rack.findModels("tag:oscillator");
    println("Oscillator models available: " + models.length());
    for (uint i = 0; i < models.length() && i < 5; i++)
        println("  " + models[i].plugin + ":" + models[i].slug + " — " + models[i].fullName);
}
