#pragma once
#include <app/common.hpp>
#include <app/Subpatch.hpp>
#include <jansson.h>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <map>


struct NVGcontext;
struct NVGLUframebuffer;
struct asIScriptEngine;


namespace rack {
namespace app {
namespace doc {
struct Document;
}
namespace panel {


static const float kProxyHeaderHeight = 40.f;
static const int kMinHp = 1;
static const int kMaxHp = 128;
static const int kMaxComponents = 256;
static const int kMaxMacros = 64;
static const int kMaxBindings = 32;
static const int kMaxImages = 64;
static const double kMaxImageDimension = 4096.0;
/** Maximum logical pixel area per offscreen CanvasImage (4 Mpx). */
static const double kMaxImagePixels = 4.0 * 1024.0 * 1024.0;
/** Maximum combined logical pixel area of CanvasImages per panel (6 Mpx). */
static const double kMaxPanelImagePixels = 6.0 * 1024.0 * 1024.0;
static const int kMaxPathCommands = 32768;
static const int kMaxPathObjects = 4096;
static const size_t kMaxTotalPathCommands = 1024 * 1024;
static const int kMaxPanelSource = 256 * 1024;


enum class ComponentKind {
	Knob,
	Slider,
	Button,
	Toggle,
	Label,
	Led,
	Meter,
	Display,
	Custom,
	Image,
	Filmstrip,
	Oscilloscope,
	Waveform,
	Spectrum,
	Spectrogram,
	Loudness,
	Vu,
	Stereometer,
};


static inline bool isAudioComponentKind(ComponentKind kind) {
	return kind == ComponentKind::Oscilloscope || kind == ComponentKind::Waveform ||
	       kind == ComponentKind::Spectrum || kind == ComponentKind::Spectrogram ||
	       kind == ComponentKind::Loudness || kind == ComponentKind::Vu ||
	       kind == ComponentKind::Stereometer;
}


struct Binding {
	/** Module selector: full name, model name, slug, plugin:slug or numeric id. */
	std::string moduleQuery;
	/** Explicit module id when set by bindId(). */
	int64_t moduleId = 0;
	/** Parameter name, label or numeric index as string. */
	std::string param;
	/** Scaled parameter range mapped from the component/macro 0..1 value. */
	double min = 0.0;
	double max = 1.0;

	// Per-instance resolution cache (UI thread only). Invalidated when the
	// subpatch revision or module count changes, or if the module/param disappears.
	mutable std::string queryLowerCache;
	mutable std::string paramLowerCache;
	mutable int64_t resolvedModuleId = 0;
	mutable int resolvedParamId = -1;
	mutable void* resolvedModulePtr = nullptr;
	mutable uint64_t resolvedRevision = 0;
	mutable int resolvedModuleCount = -1;
	mutable bool resolvedValid = false;
};


struct Panel;
struct Component;
struct Macro;
class Manager;


/** Offscreen NanoVG image owned by a panel. Drawing is cached in an OpenGL
 * framebuffer/texture and re-rendered only when dirty. */
struct CanvasImage : public std::enable_shared_from_this<CanvasImage> {
	Panel* owner = nullptr;
	std::string name;
	double width = 0.0;
	double height = 0.0;
	std::string onDraw;
	bool dirty = true;
	bool valid = false;
	bool failed = false;
	bool rendering = false;
	int renderCount = 0;
	int blitCount = 0;
	double lastRenderMs = 0.0;
	// Runtime GL/NanoVG state, released when the panel instance is destroyed.
	NVGLUframebuffer* fb = nullptr;
	NVGcontext* fbCtx = nullptr;
	uint64_t fbGeneration = 0;
	int fbWidth = 0;
	int fbHeight = 0;
	// Cached desired framebuffer size (invalidated by logical size / DPR changes).
	int cachedDesiredW = 0;
	int cachedDesiredH = 0;
	float cachedDesiredScale = -1.f;
	double cachedDesiredLogicalW = -1.0;
	double cachedDesiredLogicalH = -1.0;
	int scriptRefCount = 0;
	std::shared_ptr<void> scriptKeepAlive;
	~CanvasImage();
};


/** Reusable NanoVG path geometry built once by script and submitted in one
 * call to Canvas fill/stroke. No GL resources are owned by a Path. */
struct PathCommand {
	enum Type : uint8_t {
		MoveTo,
		LineTo,
		QuadTo,
		CubicTo,
		Arc,
		Close,
		Rect,
		RoundRect,
		Circle,
	};
	uint8_t type = MoveTo;
	int8_t dir = 1;
	float a = 0.f;
	float b = 0.f;
	float c = 0.f;
	float d = 0.f;
	float e = 0.f;
	float f = 0.f;
};

struct Path : public std::enable_shared_from_this<Path> {
	std::vector<PathCommand> commands;
	int scriptRefCount = 0;
	std::shared_ptr<void> scriptKeepAlive;
	~Path();
};


struct Component : public std::enable_shared_from_this<Component> {
	Panel* owner = nullptr;
	int id = 0;
	std::string name;
	std::string label;
	ComponentKind kind = ComponentKind::Label;
	float x = 0.f;
	float y = 0.f;
	float w = 0.f;
	float h = 0.f;
	float radius = 0.f;
	float fontSize = 10.f;
	bool horizontal = false;
	bool visible = true;
	bool enabled = true;
	bool removed = false;
	/** Image/filmstrip asset id (design JSON assets table) and sprite layout. */
	std::string assetId;
	int frames = 1;
	int columns = 1;
	int rows = 1;
	std::string behavior = "static"; // static, knob, slider, toggle, button
	std::string fit = "stretch";     // stretch, contain, cover
	double opacity = 1.0;
	bool invert = false;
	double value = 0.0;
	double lastValue = 0.0;
	std::string color;
	std::string background;
	/** View/page assignment (empty when the panel has no views). */
	std::string view;
	/** Optional view to switch to when this component is clicked (button/toggle). */
	std::string viewTarget;
	std::string onDraw;
	std::string onMouse;
	std::string onKey;
	std::string onText;
	std::string onWheel;
	std::string onClick;
	std::string onChange;
	std::string macroName;
	mutable Macro* cachedMacro = nullptr;
	std::vector<Binding> bindings;
	// Audio monitor components
	std::string audioSource;
	int fftSize = 2048;
	std::string scale = "log";
	double smoothing = 0.5;
	std::string displayMode = "both";
	std::string trigger = "free";
	int cycles = 2;
	std::string colorMode = "static";
	std::string orientation = "horizontal";
	double tilt = 0.0;
	int historyColumns = 128;
	double calDb = 0.0;
	std::string overlay = "none";
	bool peakHistory = false;
	bool waveformLoop = true;
	double waveformSpeed = 1.0;
	// Runtime cache for lazy audio analysis configuration
	bool audioConfigured = false;
	std::string audioConfiguredSource;
	int audioConfiguredFft = 0;
	int audioConfiguredCols = 0;
	double audioConfiguredSmoothing = -1.0;

	// Runtime interaction state
	bool hovered = false;
	bool pressed = false;
	bool dragging = false;
	double dragStartValue = 0.0;
	float dragStartX = 0.f;
	float dragStartY = 0.f;
	bool changedDuringDrag = false;
	int scriptRefCount = 0;
	std::shared_ptr<void> scriptKeepAlive;
};


struct Macro : public std::enable_shared_from_this<Macro> {
	Panel* owner = nullptr;
	std::string name;
	double value = 0.5;
	double lastValue = 0.5;
	std::vector<Binding> bindings;
	std::string onChange;
	bool pressed = false;
	int scriptRefCount = 0;
	std::shared_ptr<void> scriptKeepAlive;
};


struct Panel : public std::enable_shared_from_this<Panel> {
	~Panel();
	int64_t subpatchId = 0;
	int hp = 0;
	/** True for the full-surface root patch presentation panel (subpatchId 0). */
	bool presentation = false;
	double presentationWidth = 320.0;
	double presentationHeight = 240.0;
	std::string title;
	std::string background;
	std::string accent;
	/** Optional callback names overriding onPanelDraw/onPanelMouse/onPanelKey/onPanelText. */
	std::string onDraw;
	std::string onMouse;
	std::string onKey;
	std::string onText;
	/** Optional named views/pages. Components added through the Panel API belong
	to the active view; legacy panels without views show every component. */
	std::vector<std::string> views;
	std::string activeView;
	std::vector<std::shared_ptr<Component>> components;
	std::vector<std::shared_ptr<Macro>> macros;
	std::vector<std::shared_ptr<CanvasImage>> images;
	std::unordered_map<std::string, CanvasImage*> imageLookup;
	int nextComponentId = 1;
	double lastDrawMs = 0.0;
	bool building = false;
	bool callbacksDisabled = false;
	int callbackErrors = 0;
	Manager* manager = nullptr;
	int scriptRefCount = 0;
	std::shared_ptr<void> scriptKeepAlive;

	Component* addComponent(ComponentKind kind, const std::string& name, const std::string& label,
	                         float x, float y, float w, float h);
	Component* findComponent(const std::string& name);
	Component* findComponentById(int id);
	Macro* addMacro(const std::string& name, double value);
	Macro* findMacro(const std::string& name);
	CanvasImage* findImage(const std::string& name);
	bool removeComponent(const std::string& name);
	bool hasView(const std::string& name) const;
	void clear();
};


/** Low-level NanoVG drawing context exposed to panel scripts. */
struct Canvas : public std::enable_shared_from_this<Canvas> {
	NVGcontext* vg = NULL;
	Panel* panel = nullptr;
	Manager* manager = nullptr;
	std::string imageName;
	float width = 0.f;
	float height = 0.f;
	NVGpaint fillPaint;
	NVGpaint strokePaint;
	NVGcolor fillColor = nvgRGB(0xf0, 0xf0, 0xf0);
	NVGcolor strokeColor = nvgRGB(0xf0, 0xf0, 0xf0);
	bool fillSolid = true;
	bool strokeSolid = true;
	float strokeWidth = 1.f;
	int textAlignH = 0; // 0 left, 1 center, 2 right
	int textAlignV = 1; // 0 top, 1 middle, 2 bottom
	int fontWeight = 0; // 0 regular, 1 semibold
	float fontSize = 10.f;
	int saveDepth = 0;
	int lineCap = 0;
	int lineJoin = 0;
	bool active = false;
	/** Set when an offscreen image callback attempted a nested dirty render. */
	bool nestedRenderSkipped = false;
	/** Transient owning panel::Manager::Impl::Instance* while drawing. */
	void* ownerInstance = nullptr;
	int scriptRefCount = 0;
	std::shared_ptr<void> scriptKeepAlive;
	bool valid() const { return vg != NULL && active; }
	void resetPaint();
};


struct PanelMouseEvent : public std::enable_shared_from_this<PanelMouseEvent> {
	double x = 0.0;
	double y = 0.0;
	double panelX = 0.0;
	double panelY = 0.0;
	double dx = 0.0;
	double dy = 0.0;
	double scrollX = 0.0;
	double scrollY = 0.0;
	int button = 0;
	int action = 0;
	int mods = 0;
	bool press = false;
	bool release = false;
	bool move = false;
	bool dragging = false;
	bool wheel = false;
	bool doubleClick = false;
	bool consumed = false;
	// Script handle keep-alive (UI thread only). Event callbacks receive a
	// handle into the instance's event object; retaining it in `state` must not
	// leave a dangling pointer after the panel instance is destroyed.
	bool valid = true;
	int scriptRefCount = 0;
	std::shared_ptr<void> scriptKeepAlive;
	PanelMouseEvent() = default;
	PanelMouseEvent(const PanelMouseEvent& other);
	PanelMouseEvent& operator=(const PanelMouseEvent& other);
};


struct PanelKeyEvent : public std::enable_shared_from_this<PanelKeyEvent> {
	int key = 0;
	int scancode = 0;
	int action = 0;
	int mods = 0;
	bool press = false;
	bool release = false;
	bool repeat = false;
	bool held = false;
	std::string keyName;
	bool consumed = false;
	bool valid = true;
	int scriptRefCount = 0;
	std::shared_ptr<void> scriptKeepAlive;
	PanelKeyEvent() = default;
	PanelKeyEvent(const PanelKeyEvent& other);
	PanelKeyEvent& operator=(const PanelKeyEvent& other);
};


struct PanelTextEvent : public std::enable_shared_from_this<PanelTextEvent> {
	uint32_t codepoint = 0;
	std::string text;
	bool consumed = false;
	bool valid = true;
	int scriptRefCount = 0;
	std::shared_ptr<void> scriptKeepAlive;
	PanelTextEvent() = default;
	PanelTextEvent(const PanelTextEvent& other);
	PanelTextEvent& operator=(const PanelTextEvent& other);
};


/** Registers Panel/Component/Macro/CanvasImage/Path/Canvas/event types and panel helper functions. */
void registerScriptApi(asIScriptEngine* engine);
const char* componentKindName(ComponentKind kind);
/** Releases all CanvasImage framebuffers bound to a NanoVG context (called before Window destroys it). */
void releaseRenderResourcesForContext(NVGcontext* vg);


/** Owns the panel instances for a Document and dispatches drawing/input. */
class Manager {
public:
	explicit Manager(doc::Document* document);
	~Manager();

	void step();
	void clear();

	/** Draws the custom panel body for a collapsed group proxy. */
	bool drawPanel(int64_t subpatchId, NVGcontext* vg, const math::Rect& bodyRect, float dimAlpha);

	/** Renders a CanvasImage to its offscreen framebuffer if dirty, then draws it onto target. */
	bool drawCanvasImage(Panel* panel, Canvas* target, CanvasImage* image, double x, double y,
	                     double w, double h, double alpha, const char* fit);
	/** Draws a source sub-rectangle of a cached CanvasImage into a target rectangle. */
	bool drawCanvasImageRegion(Panel* panel, Canvas* target, CanvasImage* image,
	                           double sx, double sy, double sw, double sh,
	                           double x, double y, double w, double h, double alpha);

	/** Built panel HP, or 0 when the panel is absent or failed to build. */
	int panelHp(int64_t subpatchId) const;
	bool hasPanel(int64_t subpatchId) const;
	std::string panelError(int64_t subpatchId) const;
	Panel* panel(int64_t subpatchId);

	// Input dispatch. Coordinates are relative to the panel body top-left.
	bool mousePress(int64_t subpatchId, math::Vec local, int button, int mods);
	bool mouseMove(int64_t subpatchId, math::Vec local, int mods, math::Vec delta);
	bool mouseRelease(int64_t subpatchId, math::Vec local, int mods);
	bool mouseWheel(int64_t subpatchId, math::Vec local, math::Vec delta, int mods);
	void mouseHover(int64_t subpatchId, math::Vec local, int mods, math::Vec delta);
	void leavePanel(int64_t subpatchId);
	bool keyEvent(int64_t subpatchId, int key, int scancode, int action, int mods, const std::string& keyName);
	bool textEvent(int64_t subpatchId, uint32_t codepoint);

	int64_t focusedPanel() const;
	void clearFocus();

	/** Switches the active view of a live panel (root presentation id 0 or group panel id). */
	bool setView(int64_t subpatchId, const std::string& view);

	/** External value access used by the subpatch RPC/API. */
	bool setExternalValue(int64_t subpatchId, const std::string& name, double value);
	bool getExternalValue(int64_t subpatchId, const std::string& name, double* value) const;

	/** Marks all panel scripts for rebuild on the next step. */
	void invalidateAll();

	/** Called by component/macro value setters. */
	void componentValueChanged(Panel* panel, Component* component, bool user);
	void macroValueChanged(Panel* panel, Macro* macro, bool user);

	/** Restores a panel value from an undo/redo action. */
	void applyHistoryValue(int64_t subpatchId, const std::string& name, double value);

	/** Requests a rebuild of a panel instance (safe during callbacks). */
	void reloadPanel(int64_t subpatchId);

private:
	struct Impl;
	Impl* internal;
};


} // namespace panel
} // namespace app
} // namespace rack
