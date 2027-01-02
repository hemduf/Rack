#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <nanovg.h>
#include <math.hpp>


namespace rack {
struct Context;
namespace widget {
struct Widget;
}
namespace ui {
struct Menu;
struct TextField;
struct Tooltip;
}
namespace plugin {
struct Model;
}
namespace app {
struct ModulePreviewResult;


namespace browser {


////////////////////
// Search (BrowserSearch.cpp)
////////////////////


bool parseFavoriteQuery(const std::string& raw, std::string* queryOut);
bool keywordsContainExact(const std::string& keywords, const std::string& query);
bool keywordsMatchQuery(const std::string& keywords, const std::string& query);
bool brandMatchesFilter(const std::string& brand, const std::string& filter);
float previewEffectivePixelRatio(float windowPixelRatio);
bool previewCacheHeightValid(int height, float zoom, float effectiveDpr);


////////////////////
// Chrome (BrowserChrome.cpp)
////////////////////


enum BrowserFontWeight {
	B_FONT_REGULAR = 0,
	B_FONT_MEDIUM = 1,
	B_FONT_SEMIBOLD = 2,
};

void ensureBrowserFonts(NVGcontext* vg);
/** Invalidates cached NanoVG font handles after a context destruction. */
void resetBrowserFonts();
/** Invalidates cached NanoVG font handles only for the destroyed context. */
void resetBrowserFontsForContext(NVGcontext* vg);
int browserFontId(int weight);
void browserText(NVGcontext* vg, const std::string& text, float x, float y, float size, int weight, NVGcolor color,
                 int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
float browserMeasure(NVGcontext* vg, const std::string& text, float size, int weight);
std::string browserEllipsize(NVGcontext* vg, const std::string& text, float size, int weight, float maxWidth);
void browserParagraph(NVGcontext* vg, const std::string& text, float cx, float y, float width, float size, int weight, NVGcolor color);
int chromeTextFieldPos(const ui::TextField& field, math::Vec mousePos, const math::Rect& box, float iconPadding, float rightPadding);
void drawChromeTextField(NVGcontext* vg, const math::Rect& r, const ui::TextField& field, const std::string& icon,
                         float iconPadding, float rightPadding, bool selected, bool hover, bool showClear, bool clearHover);
void drawBrowserControl(NVGcontext* vg, const math::Rect& r, const std::string& label, const std::string& icon,
                        bool hover, bool pressed, bool active, bool disabled, bool choiceArrow, NVGcolor activeColor);
void showBrowserTooltip(ui::Tooltip** tooltip, const std::string& text);
void hideBrowserTooltip(ui::Tooltip** tooltip);


////////////////////
// Preview cache/service (BrowserPreview.cpp)
////////////////////


struct PreviewScanResult {
	std::vector<uint8_t> exists;
	std::vector<int> widths;
	std::vector<int> heights;
};

float previewPixelRatio();
float previewPixelRatioForContext(Context* context);
std::string previewCachePathForModel(plugin::Model* model);
std::string previewCachePathForModelForContext(Context* context, plugin::Model* model);
uint64_t previewRequestCacheScan(const std::vector<std::string>& paths);
bool previewPollCacheScan(uint64_t id, std::shared_ptr<PreviewScanResult>* out);
void previewCancelCacheScan(uint64_t id);
uint64_t previewRequest(plugin::Model* model);
bool previewPoll(uint64_t id, ModulePreviewResult* result);
void previewCancel(uint64_t id);
bool previewStep(int maxRenders);
void previewSetRenderPaused(bool paused);
bool getModulePreviewPixels(plugin::Model* model, int* width, int* height, std::vector<uint8_t>* pixels);

// Owner-context aware preview service API (internal, UI thread).
uint64_t previewRequestForContext(Context* context, plugin::Model* model);
bool previewPollForContext(Context* context, uint64_t id, ModulePreviewResult* result);
void previewCancelForContext(Context* context, uint64_t id);
bool previewStepForContext(Context* context, int maxRenders);
void previewSetRenderPausedForContext(Context* context, bool paused);
void previewReleaseContext(Context* context);
void previewShutdownAll();
/** Registers a live Browser widget so preview workers stop with the last one. */
void previewRegisterBrowser();
void previewUnregisterBrowser();

// Background preview cache indexing service and per-plugin invalidation.
void pluginsChanged();
void previewWarmServiceUpdate(uint64_t clientId, bool active, const std::vector<plugin::Model*>& priorityModels, bool interactive);
void previewWarmServiceTick();
void previewWarmServiceUnregister(uint64_t clientId);
void previewWarmServiceShutdown();
bool previewWorkerRun();


////////////////////
// Brand menu (BrowserBrandMenu.cpp)
////////////////////


struct BrandMenuEntry {
	std::string name;
	int count = 0;
	bool enabled = true;
};

ui::Menu* createBrandMenu(const std::vector<BrandMenuEntry>& entries, const std::string& currentBrand, math::Vec pos,
                          float menuWidth, float listHeight, const std::function<void(const std::string&)>& onSelect);


} // namespace browser
} // namespace app
} // namespace rack
