// Custom group panel example (AngelScript).
//
// A group can display a scripted front panel in the Rack view when it is collapsed.
// Attach it from the console with:
//   rack.subpatch(id).setPanel("custom_panel.as")
// or inline:
//   rack.subpatch(id).setPanelSource("panel.as", scriptSource);
//
// The panel script must define buildPanel(Panel@ p) and specify its width in HP:
//   p.hp = 12;   // 12 HP = 12 * 15 = 180 pixels wide, 3U tall.

// Fixed theme-independent colors are formatted once during buildPanel instead
// of allocating a new rgba() string in every frame callback.
string gScopeRidge;
string gScopeTextDim;

void buildPanel(Panel@ p) {
    p.hp = 12;
    p.title = "Mini Voice";
    p.background = "#1b1e26";
    p.accent = "#4f8cff";
    gScopeRidge = rgba(255, 255, 255, 18);
    gScopeTextDim = rgba(255, 255, 255, 100);
    gScopeLabel = "";
    gScopeLabelMode = -1;
    gScopeLabelKey = "";

    // Macros are panel-owned virtual controls that can drive several parameters.
    Macro@ brightness = p.addMacro("Brightness", 0.5);
    brightness.onChange = "onBrightnessChange";
    brightness.bind("VCO-1", "Frequency", 0.0, 1.0); // scaled parameter range 0..1

    // Knob bound directly to a module parameter and to a macro.
    Component@ level = p.addKnob("Level", 8, 14, 16);
    level.bind("VCO-1", "Frequency");
    level.bindMacro(brightness);
    level.onChange = "onLevelChange";

    // Vertical slider bound to the first module in the group exposing "Level".
    Component@ levelSlider = p.addSlider("Out", 48, 14, 12, 86, false);
    levelSlider.bindParam("Level");
    levelSlider.onChange = "onLevelChange";

    // Toggle and momentary button with click callbacks.
    Component@ mute = p.addToggle("Mute", 72, 14, 48, 18);
    mute.onClick = "onMute";
    Component@ reset = p.addButton("Reset", 72, 38, 48, 18);
    reset.onClick = "onReset";

    // Static label, LED and value display.
    p.addLabel("MINI VOICE", 72, 62, 9, themeColor("muted"));
    Component@ led = p.addLed("", 75, 84, 4, "#00b56e");
    led.bindMacro(brightness);
    Component@ display = p.addDisplay("Brightness", 88, 78, 82, 20);
    display.bindMacro(brightness);

    // Custom component: full low-level drawing + mouse / wheel / keyboard events.
    Component@ scope = p.addCustom("scope", 8, 118, 164, 72);
    scope.onDraw = "drawScope";
    scope.onMouse = "onScopeMouse";
    scope.onWheel = "onScopeWheel";
    scope.onKey = "onScopeKey";
    scope.onText = "onScopeText";

    // Offscreen image cache: the theme-independent scope card background and
    // grid are rendered once into a framebuffer. Each frame only blits that
    // texture, draws theme-dependent chrome and batches the animated waveform
    // into one Path submitted in a single strokePath call.
    @gScopeBg = p.createImage("scopeBg", 164, 72, "drawScopeBackground");
    @gWavePath = Path();
    @gWavePoints = array<double>(50 * 2);
}

int scopeMode = 0;
double scopeValue = 0.0;
string lastKey = "";
Path@ gWavePath;
array<double>@ gWavePoints;
CanvasImage@ gScopeBg;
string gScopeLabel = "";
int gScopeLabelMode = -1;
string gScopeLabelKey = "";

void drawScopeCard(Canvas@ c) {
    c.fillRoundRect(0, 0, c.width, c.height, 5, "#10131a");
    c.setStroke(gScopeRidge);
    c.setStrokeWidth(1);
    for (int i = 1; i < 4; i++)
        c.line(0, c.height * i / 4.0, c.width, c.height * i / 4.0);
}

void drawScopeBackground(Panel@ p, Canvas@ c) {
    drawScopeCard(c);
}

void drawScope(Panel@ p, Canvas@ c, Component@ w) {
    // Use the cached static card; theme-dependent chrome stays dynamic so
    // Appearance changes apply immediately.
    CanvasImage@ bg = gScopeBg;
    if (bg is null)
        @bg = p.image("scopeBg");
    bool cached = false;
    if (bg !is null) {
        c.drawImage(bg, 0, 0, w.width, w.height);
        cached = bg.valid;
    }
    if (!cached)
        drawScopeCard(c);
    c.strokeRoundRect(0.5, 0.5, c.width - 1, c.height - 1, 5, themeColor("border"), 1);
    // Waveform (dynamic): fill a flat coordinate array in one batch, then
    // submit the reusable Path to the C++ backend in a single strokePath call.
    int n = 48;
    if (gWavePoints !is null && int(gWavePoints.length()) >= (n + 1) * 2) {
        for (int i = 0; i <= n; i++) {
            double t = double(i) / double(n);
            double y = w.height * 0.5 + sin(t * 6.28318 * (scopeMode + 1)) * (w.height * 0.28) * (0.35 + 0.65 * w.value);
            gWavePoints[i * 2] = t * w.width;
            gWavePoints[i * 2 + 1] = y;
        }
        if (gWavePath is null)
            @gWavePath = Path();
        gWavePath.reset();
        gWavePath.addPolyline(gWavePoints, false);
        c.strokePath(gWavePath, w.pressed ? themeColor("accent") : "#36c98f", 1.5);
    }
    c.text("scope", 6, 10, 8, themeColor("muted"), 0);
    if (gScopeLabelMode != scopeMode || gScopeLabelKey != lastKey) {
        gScopeLabelMode = scopeMode;
        gScopeLabelKey = lastKey;
        gScopeLabel = "mode " + (scopeMode + 1) + (lastKey == "" ? "" : "  key " + lastKey);
    }
    c.text(gScopeLabel, w.width - 6, w.height - 8, 7, gScopeTextDim, 2);
    c.icon("scan", 8, w.height - 24, 14, themeColor("accent"));
}

bool onScopeMouse(Panel@ p, Component@ w, MouseEvent@ e) {
    if (e.press) {
        scopeValue = 1.0;
        w.value = 1.0;
        return true;
    }
    if (e.release) {
        scopeValue = 0.0;
        w.value = 0.0;
        return true;
    }
    if (e.move && e.dragging) {
        scopeValue = 0.5 + 0.5 * sin(e.x * 0.12 + e.y * 0.05);
        w.value = scopeValue;
        return true;
    }
    return false;
}

bool onScopeWheel(Panel@ p, Component@ w, MouseEvent@ e) {
    int dir = e.scrollY >= 0 ? 1 : -1;
    scopeMode = (scopeMode + dir + 8) % 4;
    return true;
}

bool onScopeKey(Panel@ p, Component@ w, KeyEvent@ e) {
    if (e.press && e.key == keyCode("space")) {
        scopeMode = (scopeMode + 1) % 4;
        lastKey = "space";
        return true;
    }
    if (e.press && e.key == keyCode("r")) {
        scopeMode = 0;
        w.value = 0.0;
        lastKey = "r";
        return true;
    }
    return false;
}

bool onScopeText(Panel@ p, Component@ w, TextEvent@ e) {
    lastKey = e.text;
    return true;
}

void onBrightnessChange(Panel@ p, double value) {
    // Called whenever the macro is changed by a component or Subpatch.setMacro().
}

void onLevelChange(Panel@ p, Component@ w, double value) {
}

void onMute(Panel@ p, Component@ w) {
    // w.value is 1 when the toggle is on.
}

void onReset(Panel@ p, Component@ w) {
    // Example: reset the first macro.
    if (p.macroCount > 0)
        p.macroAt(0).value = 0.5;
}

// Running this script from the Library or console prints usage instructions.
void main() {
    println("Custom panel script. Attach it to a group:");
    println("  rack.subpatch(id).setPanel(\"custom_panel.as\");");
    println("Or right-click a group in the Rack view and choose Custom Panel.");
}

// Optional panel-level callbacks (coordinates are panel-local, 0..width / 0..height):
// void onPanelDraw(Panel@ p, Canvas@ c) { }
// bool onPanelMouse(Panel@ p, MouseEvent@ e) { return false; }
// bool onPanelKey(Panel@ p, KeyEvent@ e) { return false; }
// bool onPanelText(Panel@ p, TextEvent@ e) { return false; }
