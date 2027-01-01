// Root patch presentation interface (AngelScript).
//
// Presentation mode gives a patch a dedicated full-surface interface built with
// the same Panel/Component/Macro/Canvas API as custom group panels.
//
// Attach it from the console with:
//   :presentation set presentation.as
// or from AngelScript:
//   rack.setPresentation("presentation.as");
// Then press F5 (or click Presentation mode in the toolbar/menu) to enter.
//
// Unlike group panels, buildPanel does NOT set p.hp: p.width and p.height are
// the current full window surface size, and the panel is rebuilt on resize.

// Fixed theme-independent colors are formatted once during buildPanel instead
// of allocating a new rgba() string in every frame callback.
string gScopeRidge;
CanvasImage@ gScopeBg;

int scopeMode = 0;

void buildPanel(Panel@ p) {
    p.background = "#0b0e14";
    p.accent = "#4f8cff";
    p.title = "Rack Presentation";
    gScopeRidge = rgba(255, 255, 255, 18);
    gScopeModeLabel = "";
    gScopeModeCached = -1;

    double W = p.width;
    double H = p.height;

    // Header
    p.addLabel("RACK PRESENTATION", 24, 24, 18, themeColor("text"));
    p.addLabel("F5 / Cmd+Shift+P toggles presentation mode", 24, 46, 9, themeColor("muted"));

    // Master macro that drives the first module exposing a Level parameter.
    Macro@ master = p.addMacro("Master", 0.5);
    master.onChange = "onMasterChange";
    master.bindParam("Level", 0.0, 1.0);

    double knobR = (W < 520 || H < 340) ? 22.0 : 34.0;
    Component@ masterKnob = p.addKnob("Master", W * 0.5 - knobR, H * 0.42 - knobR, knobR);
    masterKnob.bindMacro(master);
    masterKnob.onChange = "onMasterChange";

    // Direct parameter binding to a named module in the patch.
    double sliderX = W - 64.0;
    if (sliderX < W * 0.5 + knobR + 40.0)
        sliderX = W * 0.5 + knobR + 24.0;
    Component@ level = p.addSlider("Level", sliderX, 86, 16, (H > 260 ? H - 190 : 80), false);
    level.bindParam("Level", 0.0, 1.0);

    // Responsive custom scope component.
    double scopeW = W - 180.0;
    if (scopeW < 120.0)
        scopeW = 120.0;
    if (scopeW > 560.0)
        scopeW = 560.0;
    double scopeH = (H < 360) ? 64.0 : 110.0;
    double scopeX = 96.0;
    if (scopeX + scopeW > sliderX - 24.0)
        scopeW = sliderX - 24.0 - scopeX;
    if (scopeW < 60.0)
        scopeW = 60.0;
    double scopeY = H - scopeH - 36.0;
    if (scopeY < 70.0)
        scopeY = 70.0;
    Component@ scope = p.addCustom("scope", scopeX, scopeY, scopeW, scopeH);
    scope.onDraw = "drawScope";
    scope.onWheel = "onScopeWheel";
    scope.value = master.value;

    // Offscreen image cache: cache the theme-independent scope card background
    // and grid. The panel rebuilds on resize, which automatically recreates the
    // image at the new size; call p.image("scopeBg").invalidate() to force a redraw.
    @gScopeBg = p.createImage("scopeBg", scopeW, scopeH, "drawScopeBackground");
    @gWavePath = Path();
    @gWavePoints = array<double>(65 * 2);

    // Read-only value display bound to the macro.
    Component@ display = p.addDisplay("Master", 24, H - 28.0, 140, 18);
    display.bindMacro(master);
}

void onMasterChange(Panel@ p, Component@ w, double value) {
    Component@ scope = p.component("scope");
    if (scope !is null)
        scope.value = value;
}

Path@ gWavePath;
array<double>@ gWavePoints;
string gScopeModeLabel = "";
int gScopeModeCached = -1;

void drawScopeCard(Canvas@ c) {
    c.fillRoundRect(0, 0, c.width, c.height, 6, "#10131a");
    c.setStroke(gScopeRidge);
    c.setStrokeWidth(1);
    for (int i = 1; i < 4; i++)
        c.line(0, c.height * i / 4.0, c.width, c.height * i / 4.0);
}

void drawScopeBackground(Panel@ p, Canvas@ c) {
    drawScopeCard(c);
}

void drawScope(Panel@ p, Canvas@ c, Component@ w) {
    // First frame renders the static card into the framebuffer; later frames
    // only sample the cached texture. Theme-dependent border stays dynamic.
    CanvasImage@ bg = gScopeBg;
    if (bg is null)
        @bg = p.image("scopeBg");
    bool cached = false;
    if (bg !is null) {
        c.drawImage(bg, 0, 0, c.width, c.height);
        cached = bg.valid;
    }
    if (!cached)
        drawScopeCard(c);
    c.strokeRoundRect(0.5, 0.5, c.width - 1, c.height - 1, 6, themeColor("border"), 1);
    float mid = float(c.height * 0.5);
    float amp = float(c.height * 0.28) * (0.35 + 0.65 * float(w.value));
    int n = 64;
    if (gWavePoints !is null && int(gWavePoints.length()) >= (n + 1) * 2) {
        for (int i = 0; i <= n; i++) {
            float t = float(i) / float(n);
            float y = mid + sin(t * 6.28318 * (scopeMode + 1)) * amp;
            gWavePoints[i * 2] = double(t * float(c.width));
            gWavePoints[i * 2 + 1] = double(y);
        }
        if (gWavePath is null)
            @gWavePath = Path();
        gWavePath.reset();
        gWavePath.addPolyline(gWavePoints, false);
        c.strokePath(gWavePath, w.pressed ? themeColor("accent") : "#36c98f", 1.5);
    }
    if (gScopeModeCached != scopeMode) {
        gScopeModeCached = scopeMode;
        gScopeModeLabel = "scope mode " + (scopeMode + 1);
    }
    c.text(gScopeModeLabel, 8, 10, 8, themeColor("muted"), 0);
}

bool onScopeWheel(Panel@ p, Component@ w, MouseEvent@ e) {
    int dir = e.scrollY >= 0 ? 1 : -1;
    scopeMode = (scopeMode + dir + 4) % 4;
    return true;
}

void main() {
    println("Presentation example. Attach it to the root patch:");
    println("  rack.setPresentation(\"presentation.as\");");
    println("  rack.presentationActive = true;  // or press F5");
}
