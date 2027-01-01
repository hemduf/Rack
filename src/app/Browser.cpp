#include <set>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <iterator>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include <window/Window.hpp>
#include <asset.hpp>
#include <zstd.h>

#if defined ARCH_WIN
	#include <process.h>
#else
	#include <unistd.h>
#endif

#include <app/Browser.hpp>
#include <app/Theme.hpp>
#include <widget/OpaqueWidget.hpp>
#include <widget/TransparentWidget.hpp>
#include <widget/ZoomWidget.hpp>
#include <ui/MenuOverlay.hpp>
#include <ui/ScrollWidget.hpp>
#include <ui/SequentialLayout.hpp>
#include <ui/Label.hpp>
#include <ui/Slider.hpp>
#include <ui/TextField.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuSeparator.hpp>
#include <ui/Button.hpp>
#include <ui/ChoiceButton.hpp>
#include <ui/RadioButton.hpp>
#include <ui/Icon.hpp>
#include <ui/OptionButton.hpp>
#include <ui/ProgressBar.hpp>
#include <ui/Tooltip.hpp>
#include <app/ModuleWidget.hpp>
#include <app/Scene.hpp>
#include <plugin.hpp>
#include <context.hpp>
#include <engine/Engine.hpp>
#include <plugin/Model.hpp>
#include <string.hpp>
#include <history.hpp>
#include <settings.hpp>
#include <system.hpp>
#include <tag.hpp>
#include <helpers.hpp>
#include <FuzzySearchDatabase.hpp>
#include <componentlibrary.hpp>


namespace rack {
namespace app {
namespace browser {


static fuzzysearch::Database<plugin::Model*> modelDb;
/** Incremented by browserInit() so open browsers rebuild their model boxes. */
static int modelDbGeneration = 0;


// Persistent module-preview cache.
//
// Previews are expensive to construct and render (ModuleWidget + SVG + NanoVG),
// so rendered framebuffers are saved to disk compressed with zstd and loaded
// asynchronously on later sessions. All disk I/O and compression run on a
// dedicated worker thread; the UI thread only uploads finished textures within
// its per-frame preview budget.

constexpr uint32_t kPreviewCacheMagic = 0x31504B52; // "RKP1"
constexpr uint32_t kPreviewCacheFormatVersion = 2;
constexpr size_t kPreviewCacheMaxPixels = 2048ull * 2048ull;
constexpr size_t kPreviewCacheMaxCompressed = 64ull * 1024ull * 1024ull;
constexpr size_t kPreviewCacheMaxQueuedSaveBytes = 96ull * 1024ull * 1024ull;
constexpr size_t kPreviewCacheMaxQueuedSaves = 512;

struct PreviewCacheResult {
	bool hit = false;
	int width = 0;
	int height = 0;
	std::shared_ptr<std::vector<uint8_t>> pixels;
};

struct PreviewCacheScanResult {
	std::vector<uint8_t> exists;
	std::vector<int> widths;
	std::vector<int> heights;
};

class PreviewCache {
	struct PreviewCacheJob {
		enum Type {
			SAVE,
			SCAN,
			LOAD,
		};
		Type type = SAVE;
		uint64_t id = 0;
		std::string path;
		int width = 0;
		int height = 0;
		std::shared_ptr<std::vector<uint8_t>> pixels;
		std::vector<std::string> paths;
	};

public:
	static PreviewCache& get() {
		static PreviewCache cache;
		return cache;
	}

	struct ThreadDctx {
		ZSTD_DCtx* ctx = NULL;
		ThreadDctx() { ctx = ZSTD_createDCtx(); }
		~ThreadDctx() {
			if (ctx)
				ZSTD_freeDCtx(ctx);
		}
	};

	/** Loads a cached preview synchronously on the calling thread. */
	std::shared_ptr<PreviewCacheResult> loadSync(const std::string& path) {
		static thread_local ThreadDctx threadCtx;
		return loadFile(path, threadCtx.ctx);
	}

	uint64_t requestLoad(const std::string& path) {
		uint64_t id = nextId_.fetch_add(1, std::memory_order_relaxed);
		PreviewCacheJob job;
		job.type = PreviewCacheJob::LOAD;
		job.id = id;
		job.path = path;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			loads_.push_back(std::move(job));
		}
		cv_.notify_one();
		return id;
	}

	bool pollLoad(uint64_t id, std::shared_ptr<PreviewCacheResult>* out) {
		std::lock_guard<std::mutex> lock(mutex_);
		auto it = loadResults_.find(id);
		if (it == loadResults_.end())
			return false;
		if (out)
			*out = std::move(it->second);
		loadResults_.erase(it);
		return true;
	}

	uint64_t requestScan(const std::vector<std::string>& paths) {
		uint64_t id = nextId_.fetch_add(1, std::memory_order_relaxed);
		PreviewCacheJob job;
		job.type = PreviewCacheJob::SCAN;
		job.id = id;
		job.paths = paths;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			scans_.push_back(std::move(job));
		}
		cv_.notify_one();
		return id;
	}

	bool pollScan(uint64_t id, std::shared_ptr<PreviewCacheScanResult>* out) {
		std::lock_guard<std::mutex> lock(mutex_);
		auto it = scanResults_.find(id);
		if (it == scanResults_.end())
			return false;
		if (out)
			*out = std::move(it->second);
		scanResults_.erase(it);
		return true;
	}

	void enqueueSave(const std::string& path, int width, int height, std::shared_ptr<std::vector<uint8_t>>&& pixels) {
		PreviewCacheJob job;
		job.type = PreviewCacheJob::SAVE;
		job.id = nextId_.fetch_add(1, std::memory_order_relaxed);
		job.path = path;
		job.width = width;
		job.height = height;
		job.pixels = std::move(pixels);
		size_t bytes = job.pixels ? job.pixels->size() : 0;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			if (saves_.size() >= kPreviewCacheMaxQueuedSaves || queuedSaveBytes_ + bytes > kPreviewCacheMaxQueuedSaveBytes)
				return;
			queuedSaveBytes_ += bytes;
			saves_.push_back(std::move(job));
		}
		cv_.notify_one();
	}

	void cancel(uint64_t id) {
		std::lock_guard<std::mutex> lock(mutex_);
		auto scanIt = scanResults_.find(id);
		if (scanIt != scanResults_.end()) {
			scanResults_.erase(scanIt);
			return;
		}
		auto loadIt = loadResults_.find(id);
		if (loadIt != loadResults_.end()) {
			loadResults_.erase(loadIt);
			return;
		}
		cancelled_.insert(id);
	}

	// Statistics for diagnostics/benchmarks.
	std::atomic<int> saves{0};

private:
	PreviewCache() {
		// Two workers hide external-disk latency for batch prefetches while
		// keeping compression/decompression off the UI thread.
		for (int i = 0; i < 2; i++)
			workers_.emplace_back([this]() { run(); });
	}

	~PreviewCache() {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			stop_ = true;
		}
		cv_.notify_all();
		for (std::thread& worker : workers_) {
			if (worker.joinable())
				worker.join();
		}
	}

	PreviewCache(const PreviewCache&) = delete;
	PreviewCache& operator=(const PreviewCache&) = delete;

	static std::shared_ptr<PreviewCacheResult> loadFile(const std::string& path, ZSTD_DCtx* dctx) {
		std::ifstream in(path, std::ios::binary);
		if (!in)
			return NULL;
		uint32_t header[4] = {};
		if (!in.read(reinterpret_cast<char*>(header), sizeof(header)))
			return NULL;
		if (header[0] != kPreviewCacheMagic)
			return NULL;
		int width = static_cast<int>(header[1]);
		int height = static_cast<int>(header[2]);
		if (width <= 0 || height <= 0)
			return NULL;
		size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
		if (pixelCount == 0 || pixelCount > kPreviewCacheMaxPixels)
			return NULL;
		size_t pixelBytes = pixelCount * 4;
		in.seekg(0, std::ios::end);
		std::streamoff end = in.tellg();
		if (end <= static_cast<std::streamoff>(sizeof(header)))
			return NULL;
		size_t compressedSize = static_cast<size_t>(end) - sizeof(header);
		if (compressedSize > kPreviewCacheMaxCompressed)
			return NULL;
		in.seekg(sizeof(header), std::ios::beg);
		std::vector<uint8_t> compressed(compressedSize);
		if (!in.read(reinterpret_cast<char*>(compressed.data()), static_cast<std::streamsize>(compressedSize)))
			return NULL;

		if (!dctx)
			return NULL;
		std::shared_ptr<PreviewCacheResult> result = std::make_shared<PreviewCacheResult>();
		result->width = width;
		result->height = height;
		result->pixels = std::make_shared<std::vector<uint8_t>>(pixelBytes);
		size_t decompressedSize = ZSTD_decompressDCtx(dctx, result->pixels->data(), pixelBytes, compressed.data(), compressedSize);
		if (ZSTD_isError(decompressedSize) || decompressedSize != pixelBytes)
			return NULL;
		result->hit = true;
		return result;
	}

	static void saveFile(const PreviewCacheJob& job, ZSTD_CCtx* cctx) {
		if (job.width <= 0 || job.height <= 0 || !job.pixels)
			return;
		size_t pixelBytes = static_cast<size_t>(job.width) * static_cast<size_t>(job.height) * 4;
		if (job.pixels->size() != pixelBytes || pixelBytes == 0)
			return;
		size_t bound = ZSTD_compressBound(pixelBytes);
		std::vector<uint8_t> compressed(bound);
		size_t compressedSize = ZSTD_compressCCtx(cctx, compressed.data(), compressed.size(), job.pixels->data(), pixelBytes, 1);
		if (ZSTD_isError(compressedSize))
			return;

		std::string dir = system::getDirectory(job.path);
		system::createDirectories(dir);
#if defined ARCH_WIN
		int pid = _getpid();
#else
		int pid = static_cast<int>(getpid());
#endif
		std::string tmpPath = job.path + string::f(".tmp-%d-%llu", pid, static_cast<unsigned long long>(job.id));
		std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
		if (!out)
			return;
		uint32_t header[4] = {
			kPreviewCacheMagic,
			static_cast<uint32_t>(job.width),
			static_cast<uint32_t>(job.height),
			0,
		};
		out.write(reinterpret_cast<const char*>(header), sizeof(header));
		out.write(reinterpret_cast<const char*>(compressed.data()), static_cast<std::streamsize>(compressedSize));
		out.close();
		if (!out) {
			std::remove(tmpPath.c_str());
			return;
		}
		if (!system::rename(tmpPath, job.path)) {
			std::remove(job.path.c_str());
			if (!system::rename(tmpPath, job.path))
				std::remove(tmpPath.c_str());
		}
	}

	void popSaveLocked(PreviewCacheJob* out) {
		*out = std::move(saves_.front());
		saves_.pop_front();
		size_t bytes = out->pixels ? out->pixels->size() : 0;
		if (queuedSaveBytes_ >= bytes)
			queuedSaveBytes_ -= bytes;
		else
			queuedSaveBytes_ = 0;
	}

	void run() {
		system::setThreadName("Rack preview cache");
		ZSTD_CCtx* cctx = ZSTD_createCCtx();
		ZSTD_DCtx* dctx = ZSTD_createDCtx();
		while (true) {
			PreviewCacheJob job;
			{
				std::unique_lock<std::mutex> lock(mutex_);
				cv_.wait(lock, [&]() { return stop_ || !scans_.empty() || !loads_.empty() || !saves_.empty(); });
				if (stop_) {
					// Flush pending cache saves on shutdown, drop scans/loads.
					if (saves_.empty())
						break;
					popSaveLocked(&job);
				}
				else if (!scans_.empty()) {
					job = std::move(scans_.front());
					scans_.pop_front();
				}
				else if (!loads_.empty()) {
					job = std::move(loads_.front());
					loads_.pop_front();
				}
				else {
					popSaveLocked(&job);
				}
			}
			if (job.type == PreviewCacheJob::SCAN) {
				{
					std::lock_guard<std::mutex> lock(mutex_);
					if (cancelled_.erase(job.id))
						continue;
				}
				std::shared_ptr<PreviewCacheScanResult> result = std::make_shared<PreviewCacheScanResult>();
				result->exists.assign(job.paths.size(), 0);
				result->widths.assign(job.paths.size(), 0);
				result->heights.assign(job.paths.size(), 0);
				bool aborted = false;
				for (size_t i = 0; i < job.paths.size(); i++) {
					if ((i & 63) == 0) {
						std::lock_guard<std::mutex> lock(mutex_);
						if (cancelled_.count(job.id)) {
							aborted = true;
							break;
						}
					}
					// Only read the 16-byte header. Full validation happens on load.
					std::ifstream in(job.paths[i], std::ios::binary);
					if (!in)
						continue;
					uint32_t header[4] = {};
					if (!in.read(reinterpret_cast<char*>(header), sizeof(header)))
						continue;
					if (header[0] != kPreviewCacheMagic)
						continue;
					int width = static_cast<int>(header[1]);
					int height = static_cast<int>(header[2]);
					if (width <= 0 || height <= 0)
						continue;
					size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
					if (pixelCount == 0 || pixelCount > kPreviewCacheMaxPixels)
						continue;
					result->exists[i] = 1;
					result->widths[i] = width;
					result->heights[i] = height;
				}
				{
					std::lock_guard<std::mutex> lock(mutex_);
					if (aborted || cancelled_.erase(job.id))
						continue;
					scanResults_[job.id] = std::move(result);
				}
			}
			else if (job.type == PreviewCacheJob::LOAD) {
				{
					std::lock_guard<std::mutex> lock(mutex_);
					if (cancelled_.erase(job.id))
						continue;
				}
				std::shared_ptr<PreviewCacheResult> result = loadFile(job.path, dctx);
				{
					std::lock_guard<std::mutex> lock(mutex_);
					if (cancelled_.erase(job.id))
						continue;
					loadResults_[job.id] = std::move(result);
				}
			}
			else {
				saves.fetch_add(1, std::memory_order_relaxed);
				saveFile(job, cctx);
			}
		}
		if (cctx)
			ZSTD_freeCCtx(cctx);
		if (dctx)
			ZSTD_freeDCtx(dctx);
	}

	std::mutex mutex_;
	std::condition_variable cv_;
	std::deque<PreviewCacheJob> scans_;
	std::deque<PreviewCacheJob> loads_;
	std::deque<PreviewCacheJob> saves_;
	size_t queuedSaveBytes_ = 0;
	std::unordered_map<uint64_t, std::shared_ptr<PreviewCacheScanResult>> scanResults_;
	std::unordered_map<uint64_t, std::shared_ptr<PreviewCacheResult>> loadResults_;
	std::unordered_set<uint64_t> cancelled_;
	bool stop_ = false;
	std::atomic<uint64_t> nextId_{1};
	std::vector<std::thread> workers_;
};

static uint64_t previewCacheHash(const std::string& key) {
	uint64_t hash = 1469598103934665603ull;
	for (unsigned char c : key) {
		hash ^= c;
		hash *= 1099511628211ull;
	}
	return hash;
}

static std::string previewCachePathForModel(plugin::Model* model) {
	if (!model || !model->plugin)
		return "";
	float dpr = (APP && APP->window) ? APP->window->pixelRatio : 1.f;
	std::string key = string::f("%u|%s|%s|%s|%s|%.6f|%d|%.4f|%.4f|%s",
		kPreviewCacheFormatVersion,
		APP_VERSION,
		model->plugin->slug.c_str(),
		model->slug.c_str(),
		model->plugin->version.c_str(),
		model->plugin->modifiedTimestamp,
		settings::preferDarkPanels ? 1 : 0,
		settings::browserZoom,
		dpr,
		"en"); // Module previews are language-independent; keep the cache shared across UI languages.
	uint64_t hash = previewCacheHash(key);
	return system::join(asset::user("browser-cache"), "v1", model->plugin->slug,
		string::f("%s-%016llx.rkp", model->slug.c_str(), static_cast<unsigned long long>(hash)));
}


static void modelDbInit() {
	plugin::PluginLock pluginLock;
	modelDb = fuzzysearch::Database<plugin::Model*>();
	modelDb.setWeights({0.9f, 0.75f, 1.0f, 0.8f, 0.9f});
	modelDb.setThreshold(0.5f);

	// Iterate plugins
	for (plugin::Plugin* plugin : plugin::plugins) {
		// Iterate model in plugin
		for (plugin::Model* model : plugin->models) {
			// Get search fields for model
			std::string tagStr;
			for (int tagId : model->tagIds) {
				// If non-English, add translation of tag before English tags
				if (settings::language != "en") {
					tagStr += string::translate("tag." + tag::getTag(tagId), settings::language);
					tagStr += " ";
				}
				// Add all aliases of a tag
				for (const std::string& tagAlias : tag::tagAliases[tagId]) {
					tagStr += tagAlias;
					tagStr += " ";
				}
			}
			std::vector<std::string> fields = {
				model->plugin->brand,
				model->plugin->name,
				model->name,
				model->description,
				tagStr,
			};
			// DEBUG("%s; %s; %s; %s; %s", fields[0].c_str(), fields[1].c_str(), fields[2].c_str(), fields[3].c_str(), fields[4].c_str());
			modelDb.addEntry(model, fields);
		}
	}
}


static ModuleWidget* chooseModel(plugin::Model* model) {
	// Record usage
	settings::ModuleInfo& mi = settings::moduleInfos[model->plugin->slug][model->slug];
	mi.added++;
	mi.lastAdded = system::getUnixTime();

	history::ComplexAction* h = new history::ComplexAction;
	h->name = string::translate("Browser.history.addModule");

	// Create Module and ModuleWidget
	INFO("Creating module %s", model->getFullName().c_str());
	engine::Module* module = model->createModule();
	APP->engine->addModule(module);

	INFO("Creating module widget %s", model->getFullName().c_str());
	ModuleWidget* moduleWidget = model->createModuleWidget(module);

	APP->scene->rack->deselectAll();
	APP->scene->rack->updateModuleOldPositions();
	APP->scene->rack->addModuleAtMouse(moduleWidget);
	h->push(APP->scene->rack->getModuleDragAction());

	// Load template preset
	moduleWidget->loadTemplate();

	// history::ModuleAdd
	history::ModuleAdd* ha = new history::ModuleAdd;
	// This serializes the module so redoing returns to the current state.
	ha->setModule(moduleWidget);
	h->push(ha);

	APP->history->push(h);

	// Hide Module Browser
	APP->scene->browser->hide();

	return moduleWidget;
}


// Widgets


struct Browser;


struct BrowserOverlay : ui::MenuOverlay {
	void step() override {
		// Only step if visible, since there are potentially thousands of descendants that don't need to be stepped.
		if (isVisible())
			MenuOverlay::step();
	}

	void onHide(const HideEvent& e) override;

	void onAction(const ActionEvent& e) override {
		// Hide instead of requestDelete()
		hide();
	}
};


struct ModuleWidgetContainer : widget::Widget {
	void draw(const DrawArgs& args) override {
		Widget::draw(args);
		Widget::drawLayer(args, 1);
	}
};


struct RenderedPreview {
	int width = 0;
	int height = 0;
	std::shared_ptr<std::vector<uint8_t>> pixels;
};

/** Renders one module preview to an offscreen framebuffer on the UI thread. */
static bool renderPreviewPixels(plugin::Model* model, RenderedPreview* out) {
	if (!model || !APP || !APP->window || !APP->window->vg || !APP->window->fbVg)
		return false;
	widget::FramebufferWidget* fb = new widget::FramebufferWidget;
	fb->dirtyOnSubpixelChange = false;
	if (APP->window->pixelRatio < 2.0)
		fb->oversample = 2.0;
	ModuleWidgetContainer* mwc = new ModuleWidgetContainer;
	fb->addChild(mwc);
	ModuleWidget* mw = model->createModuleWidget(NULL);
	if (!mw) {
		delete fb;
		return false;
	}
	mwc->box.size = mw->box.size;
	fb->box.size = mw->box.size;
	mwc->addChild(mw);
	fb->step();

	float zoom = std::pow(2.f, settings::browserZoom);
	// FramebufferWidget::render() applies the window pixel ratio itself.
	fb->render(math::Vec(zoom, zoom));
	NVGLUframebuffer* framebuffer = fb->getFramebuffer();
	if (!framebuffer) {
		delete fb;
		return false;
	}
	math::Vec sizeF = fb->getFramebufferSize();
	int width = static_cast<int>(std::lround(sizeF.x));
	int height = static_cast<int>(std::lround(sizeF.y));
	if (width <= 0 || height <= 0) {
		delete fb;
		return false;
	}
	std::shared_ptr<std::vector<uint8_t>> pixels = std::make_shared<std::vector<uint8_t>>(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
	nvgluBindFramebuffer(framebuffer);
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels->data());
	nvgluBindFramebuffer(NULL);

	// Flip rows to top-down order (same convention as NanoVG images).
	std::vector<uint8_t> row(static_cast<size_t>(width) * 4);
	for (int y = 0; y < height / 2; y++) {
		uint8_t* top = pixels->data() + static_cast<size_t>(y) * width * 4;
		uint8_t* bottom = pixels->data() + static_cast<size_t>(height - 1 - y) * width * 4;
		std::memcpy(row.data(), top, row.size());
		std::memcpy(top, bottom, row.size());
		std::memcpy(bottom, row.data(), row.size());
	}

	delete fb;
	out->width = width;
	out->height = height;
	out->pixels = std::move(pixels);
	return true;
}


/** Asynchronous module preview coordinator shared by Browser and NodalView.
All methods are called on the UI thread. Disk/zstd loading runs on PreviewCache
worker threads; cache-miss framebuffer rendering is time-sliced to at most one
render per frame on the UI thread.
*/
class PreviewService {
public:
	enum {
		kMaxRequests = 256,
		kMaxReadyEntries = 512,
		kMaxReadyBytes = 48 * 1024 * 1024,
	};

	struct Entry {
		enum State {
			LOADING,
			MISS,
			READY,
			FAILED,
		};
		std::string path;
		plugin::Model* model = NULL;
		float expectedHeight = 0.f;
		uint64_t cacheLoadId = 0;
		State state = LOADING;
		int width = 0;
		int height = 0;
		std::shared_ptr<std::vector<uint8_t>> pixels;
		bool fromCache = false;
		bool queuedForRender = false;
		std::unordered_set<uint64_t> requests;
	};

	struct ReadyItem {
		int width = 0;
		int height = 0;
		std::shared_ptr<std::vector<uint8_t>> pixels;
	};
	typedef std::pair<std::string, ReadyItem> ReadyEntry;
	typedef std::list<ReadyEntry> ReadyList;

	static PreviewService& get() {
		static PreviewService service;
		return service;
	}

	uint64_t request(plugin::Model* model) {
		if (!model || !model->plugin)
			return 0;
		if (!APP || !APP->window || !APP->window->vg)
			return 0;
		if (requests_.size() >= static_cast<size_t>(kMaxRequests))
			return 0;
		std::string path = previewCachePathForModel(model);
		if (path.empty())
			return 0;
		float zoom = std::pow(2.f, settings::browserZoom);
		float dpr = std::fmax(1.f, APP->window->pixelRatio);
		float expectedHeight = RACK_GRID_HEIGHT * zoom * dpr;

		// Serve a recent ready result (shared pixel buffer, no disk or GL work).
		auto readyIt = readyMap_.find(path);
		if (readyIt != readyMap_.end()) {
			ReadyItem& item = readyIt->second->second;
			if (item.pixels && item.width > 0 && item.height > 0 &&
			    std::fabs(static_cast<float>(item.height) - expectedHeight) <= 2.f) {
				readyLru_.splice(readyLru_.begin(), readyLru_, readyIt->second);
				std::shared_ptr<Entry> entry = std::make_shared<Entry>();
				entry->path = path;
				entry->model = model;
				entry->state = Entry::READY;
				entry->width = item.width;
				entry->height = item.height;
				entry->pixels = item.pixels;
				entry->fromCache = true;
				return addRequest(std::move(entry));
			}
			removeReady(readyIt);
		}

		std::shared_ptr<Entry> entry;
		auto pendingIt = pendingByPath_.find(path);
		if (pendingIt != pendingByPath_.end()) {
			// Coalesce requests for the same preview.
			entry = pendingIt->second;
		}
		else {
			entry = std::make_shared<Entry>();
			entry->path = path;
			entry->model = model;
			entry->expectedHeight = expectedHeight;
			entry->state = Entry::LOADING;
			entry->cacheLoadId = PreviewCache::get().requestLoad(path);
			pendingByPath_[path] = entry;
		}
		return addRequest(std::move(entry));
	}

	bool poll(uint64_t id, ModulePreviewResult* out) {
		if (out)
			*out = ModulePreviewResult();
		if (id == 0)
			return false;
		auto it = requests_.find(id);
		if (it == requests_.end()) {
			if (out)
				out->failed = true;
			return true;
		}
		std::shared_ptr<Entry> entry = it->second;
		if (entry->state == Entry::LOADING || entry->state == Entry::MISS)
			return false;
		requests_.erase(it);
		entry->requests.erase(id);
		if (out) {
			if (entry->state == Entry::READY && entry->pixels &&
			    entry->width > 0 && entry->height > 0) {
				out->ready = true;
				out->fromCache = entry->fromCache;
				out->width = entry->width;
				out->height = entry->height;
				out->pixels = entry->pixels;
			}
			else {
				out->failed = true;
			}
		}
		return true;
	}

	void cancel(uint64_t id) {
		if (id == 0)
			return;
		auto it = requests_.find(id);
		if (it == requests_.end())
			return;
		std::shared_ptr<Entry> entry = it->second;
		requests_.erase(it);
		entry->requests.erase(id);
		if (!entry->requests.empty())
			return;
		if (entry->state == Entry::LOADING) {
			if (entry->cacheLoadId != 0) {
				PreviewCache::get().cancel(entry->cacheLoadId);
				entry->cacheLoadId = 0;
			}
			detachPending(entry);
		}
		else if (entry->state == Entry::MISS) {
			detachPending(entry);
		}
	}

	void step(int maxRenders) {
		pollLoads();
		pruneRenderQueue();
		if (maxRenders <= 0)
			return;
		if (maxRenders > 1)
			maxRenders = 1;
		double frameTime = (APP && APP->window) ? APP->window->getFrameTime() : std::numeric_limits<double>::quiet_NaN();
		if (std::isfinite(frameTime) && lastRenderFrameTime_ == frameTime)
			return;
		int attempted = 0;
		while (attempted < maxRenders) {
			std::shared_ptr<Entry> entry = nextRenderable();
			if (!entry)
				break;
			if (std::isfinite(frameTime))
				lastRenderFrameTime_ = frameTime;
			renderEntry(entry);
			attempted++;
		}
	}

private:
	PreviewService() {}
	PreviewService(const PreviewService&) = delete;
	PreviewService& operator=(const PreviewService&) = delete;

	uint64_t addRequest(std::shared_ptr<Entry> entry) {
		uint64_t id = nextRequestId_++;
		if (id == 0)
			id = nextRequestId_++;
		entry->requests.insert(id);
		requests_[id] = std::move(entry);
		return id;
	}

	void detachPending(const std::shared_ptr<Entry>& entry) {
		auto it = pendingByPath_.find(entry->path);
		if (it != pendingByPath_.end() && it->second == entry)
			pendingByPath_.erase(it);
	}

	void removeReady(std::unordered_map<std::string, ReadyList::iterator>::iterator it) {
		ReadyList::iterator listIt = it->second;
		size_t bytes = (listIt->second.pixels && !listIt->second.pixels->empty()) ? listIt->second.pixels->size() : 0;
		if (readyBytes_ >= bytes)
			readyBytes_ -= bytes;
		else
			readyBytes_ = 0;
		readyMap_.erase(it);
		readyLru_.erase(listIt);
	}

	void insertReady(const std::string& path, int width, int height,
		const std::shared_ptr<std::vector<uint8_t>>& pixels) {
		if (!pixels || width <= 0 || height <= 0)
			return;
		size_t bytes = pixels->size();
		if (bytes == 0 || bytes > static_cast<size_t>(kMaxReadyBytes))
			return;
		auto it = readyMap_.find(path);
		if (it != readyMap_.end())
			removeReady(it);
		ReadyItem item;
		item.width = width;
		item.height = height;
		item.pixels = pixels;
		readyLru_.push_front(ReadyEntry(path, item));
		readyMap_[path] = readyLru_.begin();
		readyBytes_ += bytes;
		while ((readyBytes_ > static_cast<size_t>(kMaxReadyBytes) ||
		        readyLru_.size() > static_cast<size_t>(kMaxReadyEntries)) &&
		       !readyLru_.empty()) {
			ReadyList::iterator back = std::prev(readyLru_.end());
			size_t backBytes = back->second.pixels ? back->second.pixels->size() : 0;
			if (readyBytes_ >= backBytes)
				readyBytes_ -= backBytes;
			else
				readyBytes_ = 0;
			readyMap_.erase(back->first);
			readyLru_.erase(back);
		}
	}

	void pollLoads() {
		for (auto it = pendingByPath_.begin(); it != pendingByPath_.end(); ) {
			std::shared_ptr<Entry> entry = it->second;
			if (!entry || entry->state != Entry::LOADING || entry->cacheLoadId == 0) {
				++it;
				continue;
			}
			std::shared_ptr<PreviewCacheResult> result;
			if (!PreviewCache::get().pollLoad(entry->cacheLoadId, &result)) {
				++it;
				continue;
			}
			entry->cacheLoadId = 0;
			bool valid = result && result->hit && result->pixels &&
				result->width > 0 && result->height > 0 &&
				std::fabs(static_cast<float>(result->height) - entry->expectedHeight) <= 2.f;
			if (valid) {
				entry->state = Entry::READY;
				entry->width = result->width;
				entry->height = result->height;
				entry->pixels = result->pixels;
				entry->fromCache = true;
				insertReady(entry->path, entry->width, entry->height, entry->pixels);
				it = pendingByPath_.erase(it);
			}
			else {
				entry->state = Entry::MISS;
				if (!entry->queuedForRender) {
					entry->queuedForRender = true;
					renderQueue_.push_back(entry);
				}
				++it;
			}
		}
	}

	void pruneRenderQueue() {
		if (renderQueue_.size() <= static_cast<size_t>(kMaxRequests * 2))
			return;
		std::deque<std::weak_ptr<Entry>> kept;
		for (const std::weak_ptr<Entry>& weak : renderQueue_) {
			std::shared_ptr<Entry> entry = weak.lock();
			if (!entry || !entry->queuedForRender || entry->state != Entry::MISS || entry->requests.empty())
				continue;
			kept.push_back(weak);
		}
		renderQueue_.swap(kept);
	}

	std::shared_ptr<Entry> nextRenderable() {
		while (!renderQueue_.empty()) {
			std::shared_ptr<Entry> entry = renderQueue_.front().lock();
			renderQueue_.pop_front();
			if (!entry)
				continue;
			entry->queuedForRender = false;
			if (entry->state != Entry::MISS || entry->requests.empty())
				continue;
			auto it = pendingByPath_.find(entry->path);
			if (it == pendingByPath_.end() || it->second != entry)
				continue;
			return entry;
		}
		return NULL;
	}

	void renderEntry(const std::shared_ptr<Entry>& entry) {
		if (!entry->model || !entry->model->plugin ||
		    previewCachePathForModel(entry->model) != entry->path) {
			entry->state = Entry::FAILED;
			detachPending(entry);
			return;
		}
		INFO("Creating module widget %s", entry->model->getFullName().c_str());
		RenderedPreview rendered;
		if (!renderPreviewPixels(entry->model, &rendered) ||
		    !rendered.pixels || rendered.width <= 0 || rendered.height <= 0) {
			entry->state = Entry::FAILED;
			detachPending(entry);
			return;
		}
		entry->state = Entry::READY;
		entry->width = rendered.width;
		entry->height = rendered.height;
		entry->pixels = rendered.pixels;
		entry->fromCache = false;
		insertReady(entry->path, entry->width, entry->height, entry->pixels);
		std::shared_ptr<std::vector<uint8_t>> savePixels = entry->pixels;
		PreviewCache::get().enqueueSave(entry->path, entry->width, entry->height, std::move(savePixels));
		detachPending(entry);
	}

	std::unordered_map<uint64_t, std::shared_ptr<Entry>> requests_;
	std::unordered_map<std::string, std::shared_ptr<Entry>> pendingByPath_;
	std::deque<std::weak_ptr<Entry>> renderQueue_;
	ReadyList readyLru_;
	std::unordered_map<std::string, ReadyList::iterator> readyMap_;
	size_t readyBytes_ = 0;
	uint64_t nextRequestId_ = 1;
	double lastRenderFrameTime_ = std::numeric_limits<double>::quiet_NaN();
};


bool getModulePreviewPixels(plugin::Model* model, int* width, int* height, std::vector<uint8_t>* pixels) {
	if (!model || !model->plugin || !width || !height || !pixels)
		return false;
	if (!APP || !APP->window || !APP->window->vg)
		return false;
	float zoom = std::pow(2.f, settings::browserZoom);
	float dpr = std::fmax(1.f, APP->window->pixelRatio);
	float expectedHeight = RACK_GRID_HEIGHT * zoom * dpr;
	std::string path = previewCachePathForModel(model);

	std::shared_ptr<PreviewCacheResult> cached = PreviewCache::get().loadSync(path);
	if (cached && cached->hit && cached->pixels && std::fabs(static_cast<float>(cached->height) - expectedHeight) <= 2.f) {
		*width = cached->width;
		*height = cached->height;
		*pixels = std::move(*cached->pixels);
		return true;
	}

	RenderedPreview rendered;
	if (!renderPreviewPixels(model, &rendered) || !rendered.pixels)
		return false;
	*width = rendered.width;
	*height = rendered.height;
	*pixels = *rendered.pixels;
	PreviewCache::get().enqueueSave(path, *width, *height, std::move(rendered.pixels));
	return true;
}


struct ModelBox : widget::OpaqueWidget {
	Browser* browser = NULL;
	plugin::Model* model = NULL;
	std::list<Widget*>::iterator childIt;
	int modelIndex = 0;
	float searchScore = 0.f;
	uint64_t randomKey = 0;
	/** Actual module width at zoom 1, once known. Kept when the preview is evicted. */
	float realWidth = 0.f;
	/** Cached settings::getModuleInfo() pointer, updated by Browser::refresh(). */
	const settings::ModuleInfo* moduleInfo = NULL;

	// Precomputed sort keys (avoid tuple/string copies in sort comparators).
	std::string sortBrand;
	std::string sortPluginName;
	std::string sortModelName;
	double sortModified = 0.0;
	int sortAdded = 0;
	double sortLastUsed = -INFINITY;

	ui::Tooltip* tooltip = NULL;

	// Preview texture (loaded asynchronously from disk cache or rendered on demand)
	int imageHandle = -1;
	int imageWidth = 0;
	int imageHeight = 0;
	bool inActivePreviews = false;
	bool previewSaved = false;
	bool cacheCounted = false;
	bool previewFailed = false;
	uint64_t previewRequestId = 0;

	ModelBox() {
		updateZoom();
	}
	~ModelBox() override;

	std::string previewCachePath() const;
	void addActivePreview();
	void cancelPreviewLoad();
	void onContextDestroy(const widget::Widget::ContextDestroyEvent& e) override;

	void setModel(plugin::Model* model) {
		this->model = model;
		if (model) {
			sortBrand = model->plugin ? model->plugin->brand : "";
			sortPluginName = model->plugin ? model->plugin->name : "";
			sortModelName = model->name;
			sortModified = (model->plugin && std::isfinite(model->plugin->modifiedTimestamp)) ? model->plugin->modifiedTimestamp : -INFINITY;
		}
		else {
			sortBrand.clear();
			sortPluginName.clear();
			sortModelName.clear();
			sortModified = -INFINITY;
		}
	}

	void updateZoom() {
		float zoom = std::pow(2.f, settings::browserZoom);
		if (realWidth > 0.f) {
			box.size.x = realWidth * zoom;
		}
		else {
			// Approximate size as 12HP before we know the actual size.
			box.size.x = 12 * RACK_GRID_WIDTH * zoom;
		}
		box.size.y = RACK_GRID_HEIGHT * zoom;
		box.size = box.size.ceil();
	}

	bool preparePreview(bool allowRender);
	void releasePreview();
	void draw(const DrawArgs& args) override;

	/** Previews are static images; never step children. */
	void step() override {}

	void setTooltip(ui::Tooltip* tooltip) {
		if (this->tooltip) {
			this->tooltip->requestDelete();
			this->tooltip = NULL;
		}

		if (tooltip) {
			APP->scene->addChild(tooltip);
			this->tooltip = tooltip;
		}
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && (e.mods & RACK_MOD_MASK) == 0) {
			ModuleWidget* mw = chooseModel(model);

			// Pretend the moduleWidget was clicked so it can be dragged in the RackWidget
			e.consume(mw);

			// Set the drag position at the center of the module
			mw->dragOffset() = mw->box.size.div(2);
			// Disable dragging temporarily until the mouse has moved a bit.
			mw->dragEnabled() = false;
		}

		// Toggle favorite
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT && (e.mods & RACK_MOD_MASK) == RACK_MOD_CTRL) {
			model->setFavorite(!model->isFavorite());
			e.consume(this);
		}

		// Open context menu on right-click
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
			createContextMenu();
			e.consume(this);
		}
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			if (e.isKeyCommand(GLFW_KEY_F1, RACK_MOD_CTRL)) {
				system::openBrowser(model->getManualUrl());
				e.consume(this);
			}
		}

		if (e.isConsumed())
			return;
		OpaqueWidget::onHoverKey(e);
	}

	ui::Tooltip* createTooltip() {
		std::string text;
		text += model->name;
		text += "\n";
		text += model->plugin->brand;
		// Description
		if (model->description != "") {
			text += "\n" + model->description;
		}
		// Tags
		text += "\n\n";
		text += string::translate("Browser.tooltipTags");
		std::vector<std::string> tags;
		for (int tagId : model->tagIds) {
			std::string tag = string::translate("tag." + tag::getTag(tagId));
			tags.push_back(tag);
		}
		text += string::join(tags, ", ");
		ui::Tooltip* tooltip = new ui::Tooltip;
		tooltip->text = text;
		return tooltip;
	}

	void onEnter(const EnterEvent& e) override {
		setTooltip(createTooltip());
	}

	void onLeave(const LeaveEvent& e) override {
		setTooltip(NULL);
	}

	void onHide(const HideEvent& e) override {
		// Hide tooltip
		setTooltip(NULL);
		OpaqueWidget::onHide(e);
	}

	void createContextMenu() {
		ui::Menu* menu = createMenu();

		menu->addChild(createMenuLabel(model->name));
		menu->addChild(createMenuLabel(model->plugin->brand));
		model->appendContextMenu(menu, true);
	}
};


/** Button that sizes itself to its icon + label. */
struct AutoButton : ui::Button {
	float paddingX = 12.f;

	void fitWidth(const std::string& label) {
		float width = paddingX * 2.f + bndLabelWidth(APP->window->vg, -1, label.c_str());
		ui::IconSpec icon = ui::getIcon(this);
		if (!icon.name.empty())
			width += icon.size + icon.gap;
		box.size.x = width;
	}

	void step() override {
		std::string label = text;
		if (label.empty() && quantity)
			label = quantity->getLabel();
		fitWidth(label);
		Widget::step();
	}
};


/** Label that sizes itself to its text. */
struct AutoLabel : ui::Label {
	void step() override {
		box.size.x = bndLabelWidth(APP->window->vg, -1, text.c_str()) + 16.f;
		Widget::step();
	}
};


/** Choice button with a clean single chevron and a width fitted to its content.
Replaces Blendish's up/down arrow and avoids oversized fixed-width dropdowns.
*/
struct HeaderChoiceButton : ui::ChoiceButton {
	void step() override {
		std::string label = text;
		if (label.empty() && quantity)
			label = quantity->getLabel();
		float width = 10.f + bndLabelWidth(APP->window->vg, -1, label.c_str()) + 6.f + 12.f + 10.f;
		ui::IconSpec icon = ui::getIcon(this);
		if (!icon.name.empty())
			width += icon.size + icon.gap;
		box.size.x = std::max(44.f, width);
		Widget::step();
	}

	void draw(const DrawArgs& args) override {
		BNDwidgetState state = BND_DEFAULT;
		if (APP->event->getHoveredWidget() == this)
			state = BND_HOVER;
		if (APP->event->getDraggedWidget() == this)
			state = BND_ACTIVE;

		std::string label = this->text;
		if (label.empty() && quantity)
			label = quantity->getLabel();

		const BNDtheme* theme = bndGetTheme();
		float cr[4];
		bndSelectCorners(cr, BND_OPTION_RADIUS, BND_CORNER_NONE);
		bndBevelInset(args.vg, 0.f, 0.f, box.size.x, box.size.y, cr[2], cr[3]);
		NVGcolor shade_top, shade_down;
		bndInnerColors(&shade_top, &shade_down, &theme->choiceTheme, state, 1);
		bndInnerBox(args.vg, 0.f, 0.f, box.size.x, box.size.y, cr[0], cr[1], cr[2], cr[3], shade_top, shade_down);
		bndOutlineBox(args.vg, 0.f, 0.f, box.size.x, box.size.y, cr[0], cr[1], cr[2], cr[3],
			bndTransparent(theme->choiceTheme.outlineColor));

		NVGcolor color = bndTextColor(&theme->choiceTheme, state);
		ui::IconSpec icon = ui::getIcon(this);
		ui::drawIconLabelLeft(args.vg, icon.name, label, math::Rect(math::Vec(), box.size), icon.size, icon.gap, 10.f, color);

		NVGcolor arrowColor = color;
		arrowColor.a *= 0.65f;
		ui::drawIcon(args.vg, "chevron-down", math::Vec(box.size.x - 10.f - 12.f, (box.size.y - 12.f) * 0.5f), 12.f, arrowColor);
		Widget::draw(args);
	}
};


struct FavoriteButton : ui::Button {
	Browser* browser = NULL;
	ui::Tooltip* tooltip = NULL;

	void draw(const DrawArgs& args) override;
	void onAction(const ActionEvent& e) override;
	void onEnter(const EnterEvent& e) override;
	void onLeave(const LeaveEvent& e) override;
	void onHide(const HideEvent& e) override;
};


struct BrowserSearchField : ui::TextField {
	Browser* browser;

	void step() override {
		// Steal focus when step is called
		APP->event->setSelectedWidget(this);
		TextField::step();
	}

	void onSelectKey(const SelectKeyEvent& e) override;
	void onChange(const ChangeEvent& e) override;
	void onAction(const ActionEvent& e) override;

	void onHide(const HideEvent& e) override {
		APP->event->setSelectedWidget(NULL);
		ui::TextField::onHide(e);
	}

	void onShow(const ShowEvent& e) override {
		selectAll();
		TextField::onShow(e);
	}
};


struct CacheProgressQuantity : Quantity {
	Browser* browser;
	float getValue() override;
	float getMaxValue() override { return 1.f; }
	std::string getString() override;
};


struct ClearButton : AutoButton {
	Browser* browser;
	void onAction(const ActionEvent& e) override;
};


struct BrandItem : ui::MenuItem {
	Browser* browser;
	std::string brand;
	void onAction(const ActionEvent& e) override;
	void step() override;
};


struct BrandButton : HeaderChoiceButton {
	Browser* browser;

	void onAction(const ActionEvent& e) override;
	void step() override;
};


struct TagItem : ui::MenuItem {
	Browser* browser;
	int tagId;
	void onAction(const ActionEvent& e) override;
	void step() override;
};


struct TagButton : HeaderChoiceButton {
	Browser* browser;

	void onAction(const ActionEvent& e) override;
	void step() override;
};


static std::vector<std::string> getSortNames() {
	return {
		string::translate("Browser.sort.lastUpdated"),
		string::translate("Browser.sort.lastUsed"),
		string::translate("Browser.sort.mostUsed"),
		string::translate("Browser.sort.brand"),
		string::translate("Browser.sort.moduleName"),
		string::translate("Browser.sort.random"),
	};
};


struct SortButton : HeaderChoiceButton {
	Browser* browser;

	void onAction(const ActionEvent& e) override;

	void step() override {
		text = string::translate("Browser.sort");
		text += getSortNames()[settings::browserSort];
		text = string::ellipsize(text, 20);
		HeaderChoiceButton::step();
	}
};


struct ZoomButton : HeaderChoiceButton {
	Browser* browser;

	void onAction(const ActionEvent& e) override;

	void step() override {
		text = string::translate("Browser.zoom");
		text += string::f("%.0f%%", std::pow(2.f, settings::browserZoom) * 100.f);
		HeaderChoiceButton::step();
	}
};


struct UrlButton : AutoButton {
	std::string url;
	void onAction(const ActionEvent& e) override {
		system::openBrowser(url);
	}
};


struct ModelContainer : ui::SequentialLayout {
	bool layoutDirty = true;
	/** Visible boxes in layout order (row-major, monotonically increasing y). */
	const std::vector<ModelBox*>* visibleOrder = NULL;

	void markDirty() {
		layoutDirty = true;
	}

	void step() override {
		if (!layoutDirty)
			return;
		layoutDirty = false;
		ui::SequentialLayout::step();
	}

	void draw(const DrawArgs& args) override {
		if (!visibleOrder) {
			ui::SequentialLayout::draw(args);
			return;
		}
		const std::vector<ModelBox*>& boxes = *visibleOrder;
		float clipTop = args.clipBox.pos.y;
		float clipBottom = args.clipBox.getBottom();
		// Rows are monotonic in y: binary-search the first row that intersects.
		size_t lo = 0, hi = boxes.size();
		while (lo < hi) {
			size_t mid = lo + (hi - lo) / 2;
			if (boxes[mid]->box.getBottom() < clipTop)
				lo = mid + 1;
			else
				hi = mid;
		}
		for (size_t i = lo; i < boxes.size(); i++) {
			ModelBox* child = boxes[i];
			if (child->box.pos.y > clipBottom)
				break;
			if (!child->isVisible())
				continue;
			if (!args.clipBox.intersects(child->box))
				continue;
			drawChild(child, args);
		}
	}
};


struct Browser : widget::OpaqueWidget {
	ui::SequentialLayout* headerLayout;
	BrowserSearchField* searchField;
	int modelDbGeneration_ = -1;
	BrandButton* brandButton;
	TagButton* tagButton;
	FavoriteButton* favoriteButton;
	ClearButton* clearButton;
	AutoLabel* countLabel;
	CacheProgressQuantity* cacheProgressQuantity = NULL;
	ui::ProgressBar* cacheProgressBar = NULL;

	// Persistent preview cache scan state (coverage + real module widths).
	uint64_t cacheScanId = 0;
	std::vector<ModelBox*> cacheWarmBoxes;
	int cacheWarmTotal = 0;
	int cacheWarmReady = 0;
	bool cacheWarmKeyValid = false;
	bool cacheWarmKeyDark = false;
	float cacheWarmKeyZoom = 0.f;
	float cacheWarmKeyDpr = 0.f;
	int cacheWarmKeyGeneration = -1;
	int cacheWarmKeyPluginsRevision = -1;
	bool cacheProgressIconInit = false;
	bool cacheProgressIconReady = false;

	ui::ScrollWidget* modelScroll;
	widget::Widget* modelMargin;
	ModelContainer* modelContainer;

	std::string search;
	std::string pendingSearch;
	bool searchDebounceActive = false;
	double searchDebounceDeadline = 0.0;
	std::string brand;
	std::set<int> tagIds = {};
	bool favorite = false;
	bool lastPreferDarkPanels = false;

	// Preview cache: only keep textures near the viewport to bound GPU memory.
	std::vector<ModelBox*> activePreviews;
	std::vector<ModelBox*> visibleOrder;
	std::set<std::string> visibleBrands;
	std::set<int> visibleTags;
	float lastModelContainerWidth = 0.f;

	// Cached fuzzy search results for the current query.
	std::string cachedSearchQuery;
	bool searchCacheValid = false;
	std::unordered_map<plugin::Model*, float> cachedSearchScores;

	Browser() {
		const float margin = 10;

		// Header
		headerLayout = new ui::SequentialLayout;
		headerLayout->box.pos = math::Vec(0, 0);
		headerLayout->box.size.y = 0;
		headerLayout->margin = math::Vec(margin, margin);
		headerLayout->spacing = math::Vec(6, 6);
		addChild(headerLayout);

		searchField = new BrowserSearchField;
		searchField->box.size.x = 210;
		searchField->placeholder = string::translate("Browser.searchModules");
		ui::setIcon(searchField, "search");
		ui::setIconPadding(searchField, 24.f);
		searchField->browser = this;
		headerLayout->addChild(searchField);

		brandButton = new BrandButton;
		ui::setIcon(brandButton, "sliders-horizontal");
		brandButton->browser = this;
		headerLayout->addChild(brandButton);

		tagButton = new TagButton;
		ui::setIcon(tagButton, "tags");
		tagButton->browser = this;
		headerLayout->addChild(tagButton);

		favoriteButton = new FavoriteButton;
		favoriteButton->browser = this;
		favoriteButton->box.size.x = 32;
		headerLayout->addChild(favoriteButton);

		clearButton = new ClearButton;
		clearButton->text = string::translate("Browser.resetFilters");
		ui::setIcon(clearButton, "rotate-ccw");
		clearButton->browser = this;
		headerLayout->addChild(clearButton);

		countLabel = new AutoLabel;
		headerLayout->addChild(countLabel);

		SortButton* sortButton = new SortButton;
		ui::setIcon(sortButton, "arrow-up-down");
		sortButton->browser = this;
		headerLayout->addChild(sortButton);

		ZoomButton* zoomButton = new ZoomButton;
		ui::setIcon(zoomButton, "zoom-in");
		zoomButton->browser = this;
		headerLayout->addChild(zoomButton);

		UrlButton* libraryButton = new UrlButton;
		libraryButton->text = string::translate("Browser.browseLibrary");
		ui::setIcon(libraryButton, "external-link");
		libraryButton->url = "https://library.vcvrack.com/";
		headerLayout->addChild(libraryButton);

		cacheProgressQuantity = new CacheProgressQuantity;
		cacheProgressQuantity->browser = this;
		cacheProgressBar = new ui::ProgressBar;
		cacheProgressBar->box.size.x = 140;
		ui::setIcon(cacheProgressBar, "database");
		cacheProgressBar->quantity = cacheProgressQuantity;
		headerLayout->addChild(cacheProgressBar);

		// Model container
		modelScroll = new ui::ScrollWidget;
		modelScroll->box.pos.y = BND_WIDGET_HEIGHT;
		addChild(modelScroll);

		modelMargin = new widget::Widget;
		modelScroll->container->addChild(modelMargin);

		modelContainer = new ModelContainer;
		modelContainer->visibleOrder = &visibleOrder;
		// Add 2 pixels for favorites border
		modelContainer->margin = math::Vec(margin, 2);
		modelContainer->spacing = math::Vec(margin, margin);
		modelMargin->addChild(modelContainer);

		resetModelBoxes();
		clear();
		modelDbGeneration_ = modelDbGeneration;
	}

	~Browser() {
		if (cacheScanId != 0) {
			PreviewCache::get().cancel(cacheScanId);
			cacheScanId = 0;
		}
		delete cacheProgressQuantity;
	}

	void resetCacheWarmup() {
		if (cacheScanId != 0) {
			PreviewCache::get().cancel(cacheScanId);
			cacheScanId = 0;
		}
		cacheWarmBoxes.clear();
		cacheWarmTotal = 0;
		cacheWarmReady = 0;
		std::vector<std::string> paths;
		paths.reserve(modelContainer->children.size());
		for (Widget* w : modelContainer->children) {
			ModelBox* mb = reinterpret_cast<ModelBox*>(w);
			if (!mb || !mb->model || !mb->model->plugin)
				continue;
			mb->releasePreview();
			mb->previewSaved = false;
			mb->cacheCounted = false;
			mb->previewFailed = false;
			cacheWarmBoxes.push_back(mb);
			paths.push_back(previewCachePathForModel(mb->model));
		}
		activePreviews.clear();
		if (cacheWarmBoxes.empty())
			return;
		cacheScanId = PreviewCache::get().requestScan(paths);
	}

	void applyScanResult(const std::shared_ptr<PreviewCacheScanResult>& result) {
		cacheWarmTotal = static_cast<int>(cacheWarmBoxes.size());
		cacheWarmReady = 0;
		if (!result || result->exists.size() != cacheWarmBoxes.size()) {
			for (ModelBox* mb : cacheWarmBoxes) {
				if (!mb)
					continue;
				mb->cacheCounted = false;
			}
			return;
		}
		float zoom = std::pow(2.f, settings::browserZoom);
		float dpr = (APP && APP->window) ? std::fmax(1.f, APP->window->pixelRatio) : 1.f;
		float expectedHeight = RACK_GRID_HEIGHT * zoom * dpr;
		bool widthChanged = false;
		for (size_t i = 0; i < cacheWarmBoxes.size(); i++) {
			ModelBox* mb = cacheWarmBoxes[i];
			if (!mb)
				continue;
			bool valid = result->exists[i] &&
				result->widths[i] > 0 &&
				std::fabs(static_cast<float>(result->heights[i]) - expectedHeight) <= 2.f;
			if (valid) {
				mb->previewSaved = true;
				float rw = static_cast<float>(result->widths[i]) / (zoom * dpr);
				if (rw > 0.f && std::fabs(mb->realWidth - rw) > 0.25f) {
					mb->realWidth = rw;
					mb->updateZoom();
					widthChanged = true;
				}
			}
			bool have = valid || mb->previewSaved;
			mb->cacheCounted = have;
			if (have)
				cacheWarmReady++;
		}
		if (widthChanged)
			markLayoutDirty();
	}

	void notePreviewCached(ModelBox* mb) {
		if (!mb || !mb->model || !mb->model->plugin)
			return;
		mb->previewSaved = true;
		if (cacheScanId != 0 || cacheWarmTotal <= 0)
			return;
		if (!mb->cacheCounted) {
			mb->cacheCounted = true;
			if (cacheWarmReady < cacheWarmTotal)
				cacheWarmReady++;
		}
	}

	void updateCacheWarmup() {
		if (cacheProgressBar) {
			bool ready = cacheWarmTotal > 0 && cacheWarmReady >= cacheWarmTotal;
			if (!cacheProgressIconInit || cacheProgressIconReady != ready) {
				ui::setIcon(cacheProgressBar, ready ? "circle-check" : "database");
				cacheProgressIconInit = true;
				cacheProgressIconReady = ready;
			}
		}
		float dpr = (APP && APP->window) ? APP->window->pixelRatio : 1.f;
		int gen = modelDbGeneration_;
		int rev = plugin::getPluginsRevision();
		bool keyChanged = !cacheWarmKeyValid ||
		                  cacheWarmKeyDark != settings::preferDarkPanels ||
		                  cacheWarmKeyZoom != settings::browserZoom ||
		                  std::fabs(cacheWarmKeyDpr - dpr) > 1e-4f ||
		                  cacheWarmKeyGeneration != gen ||
		                  cacheWarmKeyPluginsRevision != rev;
		if (keyChanged) {
			cacheWarmKeyValid = true;
			cacheWarmKeyDark = settings::preferDarkPanels;
			cacheWarmKeyZoom = settings::browserZoom;
			cacheWarmKeyDpr = dpr;
			cacheWarmKeyGeneration = gen;
			cacheWarmKeyPluginsRevision = rev;
			resetCacheWarmup();
		}
		if (cacheScanId != 0) {
			std::shared_ptr<PreviewCacheScanResult> result;
			if (PreviewCache::get().pollScan(cacheScanId, &result)) {
				cacheScanId = 0;
				applyScanResult(result);
			}
		}
	}

	void markLayoutDirty() {
		if (modelContainer)
			modelContainer->markDirty();
	}

	void cancelPreviewRequests() {
		if (!modelContainer)
			return;
		for (Widget* w : modelContainer->children) {
			ModelBox* mb = reinterpret_cast<ModelBox*>(w);
			if (mb)
				mb->cancelPreviewLoad();
		}
	}

	void resetModelBoxes() {
		if (cacheScanId != 0) {
			PreviewCache::get().cancel(cacheScanId);
			cacheScanId = 0;
		}
		cacheWarmBoxes.clear();
		cacheWarmTotal = 0;
		cacheWarmReady = 0;
		modelContainer->clearChildren();
		activePreviews.clear();
		visibleOrder.clear();
		searchCacheValid = false;
		cachedSearchScores.clear();
		modelContainer->markDirty();
		plugin::PluginLock pluginLock;
		for (plugin::Plugin* plugin : plugin::plugins) {
			int modelIndex = 0;
			for (plugin::Model* model : plugin->models) {
				ModelBox* modelBox = new ModelBox;
				modelBox->browser = this;
				modelBox->setModel(model);
				modelBox->modelIndex = modelIndex;
				modelContainer->addChild(modelBox);
				modelBox->childIt = std::prev(modelContainer->children.end());
				modelIndex++;
			}
		}
	}

	void updateZoom() {
		modelScroll->offset = math::Vec();
		for (ModelBox* mb : activePreviews)
			mb->releasePreview();
		activePreviews.clear();
		for (Widget* w : modelContainer->children) {
			ModelBox* mb = reinterpret_cast<ModelBox*>(w);
			assert(mb);
			mb->cancelPreviewLoad();
			mb->updateZoom();
		}
		modelContainer->markDirty();
	}

	/** Polls asynchronous preview results for every box intersecting the viewport
	and requests cache loads. Cache misses are rendered by PreviewService::step()
	at most once per frame, so the UI never stalls on a burst of renders.
	*/
	void prepareVisiblePreviews() {
		if (visibleOrder.empty() || modelScroll->box.size.y <= 0.f)
			return;
		float margin = 10.f;
		float viewTop = modelScroll->offset.y;
		float viewBottom = viewTop + modelScroll->box.size.y;
		float keepTop = viewTop - modelScroll->box.size.y * 0.5f;
		float keepBottom = viewBottom + modelScroll->box.size.y * 0.5f;

		for (int iter = 0; iter < 8; iter++) {
			bool layoutChanged = false;
			const std::vector<ModelBox*>& boxes = visibleOrder;
			size_t lo = 0, hi = boxes.size();
			while (lo < hi) {
				size_t mid = lo + (hi - lo) / 2;
				if (boxes[mid]->box.getBottom() < viewTop)
					lo = mid + 1;
				else
					hi = mid;
			}
			for (size_t i = lo; i < boxes.size(); i++) {
				ModelBox* mb = boxes[i];
				if (mb->box.pos.y > viewBottom)
					break;
				if (!mb->isVisible())
					continue;
				if (mb->box.getBottom() < viewTop)
					continue;
				float oldWidth = mb->box.size.x;
				mb->preparePreview(true);
				if (mb->box.size.x != oldWidth)
					layoutChanged = true;
			}

			// Release textures far outside the viewport to bound GPU memory.
			size_t out = 0;
			for (ModelBox* mb : activePreviews) {
				if (!mb->inActivePreviews)
					continue;
				bool keep = mb->isVisible() && mb->box.getBottom() >= keepTop && mb->box.pos.y <= keepBottom;
				if (!keep) {
					mb->releasePreview();
					continue;
				}
				activePreviews[out++] = mb;
			}
			activePreviews.resize(out);

			if (!layoutChanged)
				break;
			modelContainer->markDirty();
			modelContainer->step();
			modelMargin->box.size.y = modelContainer->box.size.y + margin;
		}
	}

	void step() override {
		// Plugins may finish loading in the background after this browser was
		// created (e.g. Rack VST3). Rebuild the model boxes when the global
		// model database changes.
		if (modelDbGeneration_ != modelDbGeneration) {
			modelDbGeneration_ = modelDbGeneration;
			resetModelBoxes();
			refresh();
		}
		if (searchDebounceActive && system::getTime() >= searchDebounceDeadline)
			flushPendingSearch();

		box = parent->box.zeroPos().grow(math::Vec(-40, -40));

		headerLayout->box.size.x = box.size.x;

		const float margin = 10;
		modelScroll->box.pos = headerLayout->box.getBottomLeft();
		modelScroll->box.size = box.size.minus(modelScroll->box.pos);
		modelMargin->box.size.x = modelScroll->box.size.x;
		float containerWidth = modelMargin->box.size.x - margin;
		if (containerWidth != lastModelContainerWidth) {
			lastModelContainerWidth = containerWidth;
			modelContainer->box.size.x = containerWidth;
			modelContainer->markDirty();
		}
		if (modelContainer->layoutDirty) {
			modelContainer->step();
		}
		modelMargin->box.size.y = modelContainer->box.size.y + margin;

		updateCacheWarmup();
		if (modelContainer->layoutDirty) {
			modelContainer->step();
			modelMargin->box.size.y = modelContainer->box.size.y + margin;
		}

		// Check if preferDarkPanels has changed
		if (settings::preferDarkPanels != lastPreferDarkPanels) {
			lastPreferDarkPanels = settings::preferDarkPanels;
			// Request module framebuffers to re-render
			Widget::DirtyEvent eDirty;
			modelContainer->onDirty(eDirty);
		}

		// Poll worker cache loads and render at most one cache miss this frame.
		PreviewService::get().step(1);
		prepareVisiblePreviews();
		OpaqueWidget::step();
	}

	void draw(const DrawArgs& args) override {
		bndMenuBackground(args.vg, 0.0, 0.0, box.size.x, box.size.y, 0);
		Widget::draw(args);
	}

	bool isModelVisible(plugin::Model* model, const std::string& brand, std::set<int> tagIds, bool favorite) {
		// Filter hidden
		if (model->hidden)
			return false;

		// Filter moduleInfo setting if enabled is false
		settings::ModuleInfo* mi = settings::getModuleInfo(model->plugin->slug, model->slug);
		if (mi && !mi->enabled)
			return false;

		// Filter if not whitelisted by library
		if (!settings::isModuleWhitelisted(model->plugin->slug, model->slug))
			return false;

		// Filter favorites
		if (favorite) {
			if (!mi || !mi->favorite)
				return false;
		}

		// Filter brand
		if (!brand.empty()) {
			if (model->plugin->brand != brand)
				return false;
		}

		// Filter tag
		for (int tagId : tagIds) {
			auto it = std::find(model->tagIds.begin(), model->tagIds.end(), tagId);
			if (it == model->tagIds.end())
				return false;
		}

		return true;
	};

	void scheduleSearch(const std::string& value) {
		pendingSearch = value;
		searchDebounceActive = true;
		searchDebounceDeadline = system::getTime() + 0.12;
	}

	void flushPendingSearch() {
		if (!searchDebounceActive)
			return;
		searchDebounceActive = false;
		if (pendingSearch != search) {
			search = pendingSearch;
			refresh();
		}
	}

	void refresh() {
		// Apply any pending debounced query so filter actions use current text.
		if (searchDebounceActive) {
			search = pendingSearch;
			searchDebounceActive = false;
		}
		// Reset scroll position
		modelScroll->offset = math::Vec();

		bool hasSearch = !search.empty();
		if (hasSearch) {
			if (!searchCacheValid || cachedSearchQuery != search) {
				cachedSearchScores.clear();
				auto results = modelDb.search(search);
				cachedSearchScores.reserve(results.size() * 2 + 16);
				for (auto& result : results)
					cachedSearchScores[result.key] = result.score;
				cachedSearchQuery = search;
				searchCacheValid = true;
			}
		}

		visibleBrands.clear();
		visibleTags.clear();
		visibleOrder.clear();
		visibleOrder.reserve(modelContainer->children.size());
		int count = 0;

		for (Widget* w : modelContainer->children) {
			ModelBox* m = reinterpret_cast<ModelBox*>(w);
			plugin::Model* model = m->model;
			const settings::ModuleInfo* mi = settings::getModuleInfo(model->plugin->slug, model->slug);
			m->moduleInfo = mi;
			m->sortAdded = mi ? mi->added : 0;
			m->sortLastUsed = (mi && std::isfinite(mi->lastAdded)) ? mi->lastAdded : -INFINITY;
			bool baseVisible = !model->hidden && (!mi || mi->enabled) &&
			                   settings::isModuleWhitelisted(model->plugin->slug, model->slug);
			float score = 0.f;
			bool searchMatch = true;
			if (hasSearch) {
				auto it = cachedSearchScores.find(model);
				if (it == cachedSearchScores.end())
					searchMatch = false;
				else
					score = it->second;
			}
			bool favoriteOk = !favorite || (mi && mi->favorite);
			bool tagMatch = true;
			for (int tagId : tagIds) {
				if (std::find(model->tagIds.begin(), model->tagIds.end(), tagId) == model->tagIds.end()) {
					tagMatch = false;
					break;
				}
			}
			bool brandMatch = brand.empty() || model->plugin->brand == brand;
			bool visible = baseVisible && searchMatch && favoriteOk && tagMatch && brandMatch;
			m->searchScore = score;
			m->setVisible(visible);

			if (baseVisible && searchMatch && favoriteOk) {
				if (tagMatch)
					visibleBrands.insert(model->plugin->brand);
				if (brandMatch) {
					for (int tagId : model->tagIds)
						visibleTags.insert(tagId);
				}
			}

			if (visible) {
				visibleOrder.push_back(m);
				count++;
			}
		}

		// Sort only the visible boxes. Hidden boxes are kept at the end of the
		// container and skipped by SequentialLayout.
		if (hasSearch) {
			std::stable_sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
				return a->searchScore > b->searchScore;
			});
		}
		else {
			switch (settings::browserSort) {
				case settings::BROWSER_SORT_UPDATED:
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						if (a->sortModified != b->sortModified)
							return a->sortModified > b->sortModified;
						int c = a->sortBrand.compare(b->sortBrand);
						if (c != 0)
							return c < 0;
						c = a->sortPluginName.compare(b->sortPluginName);
						if (c != 0)
							return c < 0;
						return a->modelIndex < b->modelIndex;
					});
					break;
				case settings::BROWSER_SORT_LAST_USED:
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						if (a->sortLastUsed != b->sortLastUsed)
							return a->sortLastUsed > b->sortLastUsed;
						if (a->sortModified != b->sortModified)
							return a->sortModified > b->sortModified;
						int c = a->sortBrand.compare(b->sortBrand);
						if (c != 0)
							return c < 0;
						c = a->sortPluginName.compare(b->sortPluginName);
						if (c != 0)
							return c < 0;
						return a->modelIndex < b->modelIndex;
					});
					break;
				case settings::BROWSER_SORT_MOST_USED:
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						if (a->sortAdded != b->sortAdded)
							return a->sortAdded > b->sortAdded;
						if (a->sortLastUsed != b->sortLastUsed)
							return a->sortLastUsed > b->sortLastUsed;
						if (a->sortModified != b->sortModified)
							return a->sortModified > b->sortModified;
						int c = a->sortBrand.compare(b->sortBrand);
						if (c != 0)
							return c < 0;
						c = a->sortPluginName.compare(b->sortPluginName);
						if (c != 0)
							return c < 0;
						return a->modelIndex < b->modelIndex;
					});
					break;
				case settings::BROWSER_SORT_BRAND:
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						int c = a->sortBrand.compare(b->sortBrand);
						if (c != 0)
							return c < 0;
						c = a->sortPluginName.compare(b->sortPluginName);
						if (c != 0)
							return c < 0;
						return a->modelIndex < b->modelIndex;
					});
					break;
				case settings::BROWSER_SORT_NAME:
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						int c = a->sortModelName.compare(b->sortModelName);
						if (c != 0)
							return c < 0;
						c = a->sortBrand.compare(b->sortBrand);
						if (c != 0)
							return c < 0;
						return a->modelIndex < b->modelIndex;
					});
					break;
				case settings::BROWSER_SORT_RANDOM:
					for (ModelBox* m : visibleOrder)
						m->randomKey = random::u64();
					std::sort(visibleOrder.begin(), visibleOrder.end(), [](ModelBox* a, ModelBox* b) {
						return a->randomKey < b->randomKey;
					});
					break;
			}
		}

		// Reorder modelContainer's children by splicing existing list nodes:
		// visible sorted boxes first, then hidden boxes. No allocations and
		// no sorting of thousands of hidden boxes.
		std::list<Widget*> ordered;
		for (ModelBox* m : visibleOrder)
			ordered.splice(ordered.end(), modelContainer->children, m->childIt);
		ordered.splice(ordered.end(), modelContainer->children);
		modelContainer->children.swap(ordered);

		modelContainer->markDirty();

		countLabel->text = (count == 1) ? string::translate("Browser.modulesOne") : string::f(string::translate("Browser.modulesMany"), count);
	}

	void clear() {
		search = "";
		pendingSearch.clear();
		searchDebounceActive = false;
		searchField->setText("");
		search = "";
		pendingSearch.clear();
		searchDebounceActive = false;
		brand = "";
		tagIds = {};
		favorite = false;
		refresh();
	}

	void onButton(const ButtonEvent& e) override {
		Widget::onButton(e);
		e.stopPropagating();
		// Consume all mouse buttons
		if (!e.isConsumed())
			e.consume(this);
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		if (e.action == GLFW_PRESS) {
			// Secret key command to dump all visible modules into rack
			if (e.isKeyCommand(GLFW_KEY_F2, RACK_MOD_CTRL | GLFW_MOD_SHIFT | GLFW_MOD_ALT)) {
				int count = 0;
				for (widget::Widget* w : modelContainer->children) {
					ModelBox* mb = dynamic_cast<ModelBox*>(w);
					if (!mb)
						continue;
					if (!mb->visible)
						continue;
					count++;
					DEBUG("Dumping into rack (%d): %s/%s", count, mb->model->plugin->slug.c_str(), mb->model->slug.c_str());
					chooseModel(mb->model);
				}
				e.consume(this);
			}
		}

		if (e.isConsumed())
			return;
		OpaqueWidget::onHoverKey(e);
	}
};


// Implementations to resolve dependencies


inline void BrowserOverlay::onHide(const HideEvent& e) {
	for (Widget* child : children) {
		Browser* browser = dynamic_cast<Browser*>(child);
		if (browser)
			browser->cancelPreviewRequests();
	}
	MenuOverlay::onHide(e);
}


inline ModelBox::~ModelBox() {
	cancelPreviewLoad();
	if (imageHandle >= 0) {
		if (APP && APP->window && APP->window->vg)
			nvgDeleteImage(APP->window->vg, imageHandle);
		imageHandle = -1;
	}
}

inline std::string ModelBox::previewCachePath() const {
	return previewCachePathForModel(model);
}

inline void ModelBox::addActivePreview() {
	if (inActivePreviews || !browser)
		return;
	inActivePreviews = true;
	browser->activePreviews.push_back(this);
}

inline void ModelBox::cancelPreviewLoad() {
	if (previewRequestId != 0) {
		PreviewService::get().cancel(previewRequestId);
		previewRequestId = 0;
	}
}

inline void ModelBox::onContextDestroy(const widget::Widget::ContextDestroyEvent& e) {
	cancelPreviewLoad();
	if (imageHandle >= 0) {
		if (APP && APP->window && APP->window->vg)
			nvgDeleteImage(APP->window->vg, imageHandle);
		imageHandle = -1;
	}
	imageWidth = 0;
	imageHeight = 0;
	inActivePreviews = false;
	OpaqueWidget::onContextDestroy(e);
}

inline bool ModelBox::preparePreview(bool allowRender) {
	// Rendering cache misses is time-sliced by PreviewService::step(), not here.
	(void) allowRender;
	if (imageHandle >= 0 || previewFailed || !model || !model->plugin)
		return false;
	if (!APP || !APP->window || !APP->window->vg)
		return false;

	if (previewRequestId == 0) {
		previewRequestId = PreviewService::get().request(model);
		if (previewRequestId == 0)
			return false;
	}

	ModulePreviewResult result;
	if (!PreviewService::get().poll(previewRequestId, &result))
		return false;
	previewRequestId = 0;
	if (!result.ready || !result.pixels || result.width <= 0 || result.height <= 0) {
		previewFailed = true;
		return false;
	}

	int handle = nvgCreateImageRGBA(APP->window->vg, result.width, result.height, NVG_IMAGE_PREMULTIPLIED, result.pixels->data());
	if (handle <= 0) {
		previewFailed = true;
		return false;
	}

	float zoom = std::pow(2.f, settings::browserZoom);
	float dpr = std::fmax(1.f, APP->window->pixelRatio);
	imageHandle = handle;
	imageWidth = result.width;
	imageHeight = result.height;
	realWidth = static_cast<float>(result.width) / (zoom * dpr);
	updateZoom();
	addActivePreview();

	if (browser)
		browser->notePreviewCached(this);
	return true;
}

inline void ModelBox::releasePreview() {
	cancelPreviewLoad();
	if (imageHandle >= 0) {
		if (APP && APP->window && APP->window->vg)
			nvgDeleteImage(APP->window->vg, imageHandle);
		imageHandle = -1;
	}
	imageWidth = 0;
	imageHeight = 0;
	inActivePreviews = false;
}

inline void ModelBox::draw(const DrawArgs& args) {
	// Draw shadow
	nvgBeginPath(args.vg);
	float r = 10; // Blur radius
	float c = 5; // Corner radius
	math::Rect shadowBox = box.zeroPos().grow(math::Vec(r, r));
	nvgRect(args.vg, RECT_ARGS(shadowBox));
	NVGcolor shadowColor = nvgRGBAf(0, 0, 0, 0.5);
	nvgFillPaint(args.vg, nvgBoxGradient(args.vg, 0, 0, box.size.x, box.size.y, c, r, shadowColor, color::BLACK_TRANSPARENT));
	nvgFill(args.vg);

	if (imageHandle >= 0) {
		float b = math::clamp(settings::rackBrightness + 0.2f, 0.f, 1.f);
		nvgGlobalTint(args.vg, nvgRGBAf(b, b, b, 1));
		nvgBeginPath(args.vg);
		nvgRect(args.vg, 0.f, 0.f, box.size.x, box.size.y);
		NVGpaint paint = nvgImagePattern(args.vg, 0.f, 0.f, box.size.x, box.size.y, 0.f, imageHandle, 1.f);
		nvgFillPaint(args.vg, paint);
		nvgFill(args.vg);
	}
	else {
		// Only shown if a module preview failed to render.
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 2.f, 2.f, std::max(0.f, box.size.x - 4.f), std::max(0.f, box.size.y - 4.f), 4.f);
		nvgFillColor(args.vg, theme::palette().panelAlt);
		nvgFill(args.vg);
	}

	// Draw favorite border and star icon
	if (model->isFavorite()) {
		nvgBeginPath(args.vg);
		math::Rect borderBox = box.zeroPos();
		nvgRect(args.vg, RECT_ARGS(borderBox));
		nvgStrokeWidth(args.vg, 2);
		nvgStrokeColor(args.vg, componentlibrary::SCHEME_YELLOW);
		nvgStroke(args.vg);
		ui::drawIcon(args.vg, "star", math::Vec(std::max(4.f, box.size.x - 20.f), 5.f), 14.f, componentlibrary::SCHEME_YELLOW);
	}
}


inline float CacheProgressQuantity::getValue() {
	if (!browser || browser->cacheWarmTotal <= 0)
		return 0.f;
	float progress = static_cast<float>(browser->cacheWarmReady) / static_cast<float>(browser->cacheWarmTotal);
	return std::max(0.f, std::min(1.f, progress));
}

inline std::string CacheProgressQuantity::getString() {
	if (!browser || browser->cacheWarmTotal <= 0)
		return "Cache...";
	if (browser->cacheWarmReady >= browser->cacheWarmTotal)
		return "Cache ready";
	float percent = 100.f * static_cast<float>(browser->cacheWarmReady) / static_cast<float>(browser->cacheWarmTotal);
	return string::f("Cache %.0f%%", percent);
}

inline void FavoriteButton::draw(const DrawArgs& args) {
	bool active = browser && browser->favorite;
	BNDwidgetState state = BND_DEFAULT;
	if (APP->event->getHoveredWidget() == this)
		state = BND_HOVER;
	if (APP->event->getDraggedWidget() == this)
		state = BND_ACTIVE;
	if (active)
		state = BND_ACTIVE;

	bndToolButton(args.vg, 0.f, 0.f, box.size.x, box.size.y, BND_CORNER_NONE, state, -1, "");
	NVGcolor color = active ? componentlibrary::SCHEME_YELLOW : bndTextColor(&bndGetTheme()->toolTheme, state);
	const float iconSize = 16.f;
	ui::drawIcon(args.vg, active ? "star-filled" : "star",
		math::Vec((box.size.x - iconSize) * 0.5f, (box.size.y - iconSize) * 0.5f),
		iconSize, color);
}

inline void FavoriteButton::onAction(const ActionEvent& e) {
	if (!browser)
		return;
	browser->favorite = !browser->favorite;
	browser->refresh();
}

inline void FavoriteButton::onEnter(const EnterEvent& e) {
	if (tooltip) {
		tooltip->requestDelete();
		tooltip = NULL;
	}
	tooltip = new ui::Tooltip;
	tooltip->text = string::translate("Browser.favorites");
	APP->scene->addChild(tooltip);
}

inline void FavoriteButton::onLeave(const LeaveEvent& e) {
	if (tooltip) {
		tooltip->requestDelete();
		tooltip = NULL;
	}
}

inline void FavoriteButton::onHide(const HideEvent& e) {
	if (tooltip) {
		tooltip->requestDelete();
		tooltip = NULL;
	}
	OpaqueWidget::onHide(e);
}

inline void ClearButton::onAction(const ActionEvent& e) {
	browser->clear();
}

inline void BrowserSearchField::onSelectKey(const SelectKeyEvent& e) {
	if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
		// Backspace when the field is empty to clear filters.
		if (e.isKeyCommand(GLFW_KEY_BACKSPACE) || e.isKeyCommand(GLFW_KEY_BACKSPACE, RACK_MOD_CTRL)) {
			if (text == "") {
				browser->clear();
				e.consume(this);
			}
		}
	}

	if (!e.getTarget())
		ui::TextField::onSelectKey(e);
}

inline void BrowserSearchField::onChange(const ChangeEvent& e) {
	browser->scheduleSearch(string::trim(text));
}

inline void BrowserSearchField::onAction(const ActionEvent& e) {
	browser->flushPendingSearch();
	// Get first ModelBox
	ModelBox* mb = NULL;
	for (Widget* w : browser->modelContainer->children) {
		if (w->isVisible()) {
			mb = reinterpret_cast<ModelBox*>(w);
			break;
		}
	}

	if (mb) {
		chooseModel(mb->model);
	}
}

inline void BrandItem::onAction(const ActionEvent& e) {
	if (browser->brand == brand)
		browser->brand = "";
	else
		browser->brand = brand;
	browser->refresh();
}

inline void BrandItem::step() {
	rightText = CHECKMARK(browser->brand == brand);
	MenuItem::step();
}

inline void BrandButton::onAction(const ActionEvent& e) {
	ui::Menu* menu = createMenu();
	menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y));
	menu->box.size.x = box.size.x;

	BrandItem* noneItem = new BrandItem;
	noneItem->text = string::translate("Browser.allBrands");
	noneItem->brand = "";
	noneItem->browser = browser;
	menu->addChild(noneItem);

	menu->addChild(new ui::MenuSeparator);

	// Collect brands from all plugins
	std::set<std::string, string::CaseInsensitiveCompare> brands;
	plugin::PluginLock pluginLock;
	for (plugin::Plugin* plugin : plugin::plugins) {
		brands.insert(plugin->brand);
	}

	for (const std::string& brand : brands) {
		BrandItem* brandItem = new BrandItem;
		brandItem->text = brand;
		brandItem->brand = brand;
		brandItem->browser = browser;
		brandItem->disabled = browser->visibleBrands.find(brand) == browser->visibleBrands.end();
		menu->addChild(brandItem);
	}
}

inline void BrandButton::step() {
	text = string::translate("Browser.brand");
	if (!browser->brand.empty()) {
		text += ": ";
		text += browser->brand;
	}
	text = string::ellipsize(text, 20);
	HeaderChoiceButton::step();
}

inline void TagItem::onAction(const ActionEvent& e) {
	auto it = browser->tagIds.find(tagId);
	bool isSelected = (it != browser->tagIds.end());

	if (tagId >= 0) {
		// Specific tag
		if (!e.isConsumed()) {
			// Multi select
			if (isSelected)
				browser->tagIds.erase(tagId);
			else
				browser->tagIds.insert(tagId);
			e.unconsume();
		}
		else {
			// Single select
			if (isSelected)
				browser->tagIds = {};
			else {
				browser->tagIds = {tagId};
			}
		}
	}
	else {
		// All tags
		browser->tagIds = {};
	}

	browser->refresh();
}

inline void TagItem::step() {
	// TODO Disable tags with no modules
	if (tagId >= 0) {
		auto it = browser->tagIds.find(tagId);
		bool isSelected = (it != browser->tagIds.end());
		rightText = CHECKMARK(isSelected);
	}
	else {
		rightText = CHECKMARK(browser->tagIds.empty());
	}
	MenuItem::step();
}

inline void TagButton::onAction(const ActionEvent& e) {
	ui::Menu* menu = createMenu();
	menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y));
	menu->box.size.x = box.size.x;

	TagItem* noneItem = new TagItem;
	noneItem->text = string::translate("Browser.allTags");
	noneItem->tagId = -1;
	noneItem->browser = browser;
	menu->addChild(noneItem);

	menu->addChild(createMenuLabel(widget::getKeyCommandName(0, RACK_MOD_CTRL) + string::translate("key.click") + string::translate("Browser.tagsSelectMultiple")));
	menu->addChild(new ui::MenuSeparator);

	// Sort tag IDs by translation string
	std::vector<int> tagIds(tag::tagAliases.size());
	std::iota(tagIds.begin(), tagIds.end(), 0);
	std::sort(tagIds.begin(), tagIds.end(), [](int a, int b) {
		return string::translate("tag." + tag::getTag(a)) < string::translate("tag." + tag::getTag(b));
	});

	for (int tagId : tagIds) {
		TagItem* tagItem = new TagItem;
		std::string tag = string::translate("tag." + tag::getTag(tagId));
		tagItem->text = tag;
		tagItem->tagId = tagId;
		tagItem->browser = browser;
		tagItem->disabled = browser->visibleTags.find(tagId) == browser->visibleTags.end();
		menu->addChild(tagItem);
	}
}

inline void TagButton::step() {
	text = string::translate("Browser.tags");
	if (!browser->tagIds.empty()) {
		text += ": ";
		bool firstTag = true;
		for (int tagId : browser->tagIds) {
			std::string tag = string::translate("tag." + tag::getTag(tagId));
			if (!firstTag)
				text += ", ";
			text += tag;
			firstTag = false;
		}
	}
	text = string::ellipsize(text, 20);
	HeaderChoiceButton::step();
}

inline void SortButton::onAction(const ActionEvent& e) {
	ui::Menu* menu = createMenu();
	menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y));
	menu->box.size.x = box.size.x;

	for (int sortId = 0; sortId <= settings::BROWSER_SORT_RANDOM; sortId++) {
		menu->addChild(createCheckMenuItem(getSortNames()[sortId], "",
			[=]() {return settings::browserSort == sortId;},
			[=]() {
				settings::browserSort = (settings::BrowserSort) sortId;
				browser->refresh();
			}
		));
	}
}

inline void ZoomButton::onAction(const ActionEvent& e) {
	ui::Menu* menu = createMenu();
	menu->box.pos = getAbsoluteOffset(math::Vec(0, box.size.y));
	menu->box.size.x = box.size.x;

	for (float zoom = 1.f; zoom >= -2.f; zoom -= 0.5f) {
		menu->addChild(createCheckMenuItem(string::f("%.0f%%", std::pow(2.f, zoom) * 100.f), "",
			[=]() {return settings::browserZoom == zoom;},
			[=]() {
				if (zoom == settings::browserZoom)
					return;
				settings::browserZoom = zoom;
				browser->updateZoom();
			}
		));
	}
}


} // namespace browser


bool getModulePreviewPixels(plugin::Model* model, int* width, int* height, std::vector<uint8_t>* pixels) {
	return browser::getModulePreviewPixels(model, width, height, pixels);
}


uint64_t requestModulePreview(plugin::Model* model) {
	return browser::PreviewService::get().request(model);
}


bool pollModulePreview(uint64_t requestId, ModulePreviewResult* result) {
	return browser::PreviewService::get().poll(requestId, result);
}


void cancelModulePreview(uint64_t requestId) {
	browser::PreviewService::get().cancel(requestId);
}


void stepModulePreviews(int maxRenders) {
	browser::PreviewService::get().step(maxRenders);
}


void browserInit() {
	browser::modelDbInit();
	browser::modelDbGeneration++;
}


widget::Widget* browserCreate() {
	browser::BrowserOverlay* overlay = new browser::BrowserOverlay;
	overlay->bgColor = nvgRGBAf(0, 0, 0, 0.33);

	browser::Browser* browser = new browser::Browser;
	overlay->addChild(browser);

	return overlay;
}


} // namespace app
} // namespace rack
