#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <nanovg.h>
#include <zstd.h>

#if defined ARCH_WIN
	#include <process.h>
#else
	#include <unistd.h>
#endif
#include <window/Window.hpp>
#include <asset.hpp>

#include <app/Browser.hpp>
#include <app/ModuleWidget.hpp>
#include <context.hpp>
#include <helpers.hpp>
#include <plugin/Model.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <system.hpp>
#include <widget/FramebufferWidget.hpp>

#include "BrowserInternal.hpp"


namespace rack {
namespace app {
namespace browser {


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

	bool pollScan(uint64_t id, std::shared_ptr<PreviewScanResult>* out) {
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
				std::shared_ptr<PreviewScanResult> result = std::make_shared<PreviewScanResult>();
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
	std::unordered_map<uint64_t, std::shared_ptr<PreviewScanResult>> scanResults_;
	std::unordered_map<uint64_t, std::shared_ptr<PreviewCacheResult>> loadResults_;
	std::unordered_set<uint64_t> cancelled_;
	bool stop_ = false;
	std::atomic<uint64_t> nextId_{1};
	std::vector<std::thread> workers_;
};

/** Effective pixel ratio used by FramebufferWidget::render() for preview rasters. */
float previewPixelRatio() {
	if (!APP || !APP->window)
		return 1.f;
	return previewEffectivePixelRatio(APP->window->pixelRatio);
}


static uint64_t previewCacheHash(const std::string& key) {
	uint64_t hash = 1469598103934665603ull;
	for (unsigned char c : key) {
		hash ^= c;
		hash *= 1099511628211ull;
	}
	return hash;
}

std::string previewCachePathForModel(plugin::Model* model) {
	if (!model || !model->plugin)
		return "";
	float dpr = previewPixelRatio();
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
		float dpr = previewPixelRatio();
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

	bool step(int maxRenders) {
		pollLoads();
		pruneRenderQueue();
		if (maxRenders <= 0 || renderPaused_)
			return false;
		if (maxRenders > 1)
			maxRenders = 1;
		double frameTime = (APP && APP->window) ? APP->window->getFrameTime() : std::numeric_limits<double>::quiet_NaN();
		if (std::isfinite(frameTime) && lastRenderFrameTime_ == frameTime)
			return false;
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
		return attempted > 0;
	}

	void setRenderPaused(bool paused) {
		renderPaused_ = paused;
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
	bool renderPaused_ = false;
};


bool getModulePreviewPixels(plugin::Model* model, int* width, int* height, std::vector<uint8_t>* pixels) {
	if (!model || !model->plugin || !width || !height || !pixels)
		return false;
	if (!APP || !APP->window || !APP->window->vg)
		return false;
	float zoom = std::pow(2.f, settings::browserZoom);
	float dpr = previewPixelRatio();
	std::string path = previewCachePathForModel(model);

	std::shared_ptr<PreviewCacheResult> cached = PreviewCache::get().loadSync(path);
	if (cached && cached->hit && cached->pixels && previewCacheHeightValid(cached->height, zoom, dpr)) {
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


uint64_t previewRequestCacheScan(const std::vector<std::string>& paths) {
	return PreviewCache::get().requestScan(paths);
}


bool previewPollCacheScan(uint64_t id, std::shared_ptr<PreviewScanResult>* out) {
	return PreviewCache::get().pollScan(id, out);
}


void previewCancelCacheScan(uint64_t id) {
	PreviewCache::get().cancel(id);
}


uint64_t previewRequest(plugin::Model* model) {
	return PreviewService::get().request(model);
}


bool previewPoll(uint64_t id, ModulePreviewResult* result) {
	return PreviewService::get().poll(id, result);
}


void previewCancel(uint64_t id) {
	PreviewService::get().cancel(id);
}


bool previewStep(int maxRenders) {
	return PreviewService::get().step(maxRenders);
}


void previewSetRenderPaused(bool paused) {
	PreviewService::get().setRenderPaused(paused);
}


} // namespace browser
} // namespace app
} // namespace rack
