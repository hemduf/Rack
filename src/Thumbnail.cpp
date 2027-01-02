#include "thumbnail_internal.hpp"
#include "system_internal.hpp"
#include "window_internal.hpp"
#include "UiCaches.hpp"
#include "app/AtomicFile.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <stb_image_write.h>


// Implemented in src/dep.cpp (STB_IMAGE_WRITE_IMPLEMENTATION).
unsigned char *stbi_write_png_to_mem(unsigned char *pixels, int stride_bytes, int x, int y, int n, int *out_len);


#include <app/CableWidget.hpp>
#include <app/ModuleWidget.hpp>
#include <app/RackWidget.hpp>
#include <app/Scene.hpp>
#include <app/Subpatch.hpp>
#include <app/Theme.hpp>
#include <context.hpp>
#include <engine/Cable.hpp>
#include <engine/Engine.hpp>
#include <settings.hpp>
#include <system.hpp>
#include <ui/common.hpp>
#include <widget/Widget.hpp>
#include <window/Window.hpp>
#include <logger.hpp>


namespace rack {
namespace thumbnail {


namespace {


const char* const PATCH_THUMBNAIL_ENTRY = "thumbnail.png";
const char* const LEGACY_PATCH_THUMBNAIL_ENTRY = "screenshot.png";
const char* const SELECTION_THUMBNAIL_KEY = "thumbnail";
const float CONTENT_PADDING = 12.f;
// Old full-window screenshots may be larger than content thumbnails (Retina).
constexpr size_t LEGACY_SCREENSHOT_MAX_BYTES = 2 * 1024 * 1024;
constexpr int LEGACY_SCREENSHOT_MAX_WIDTH = 2048;
constexpr int LEGACY_SCREENSHOT_MAX_HEIGHT = 2048;
constexpr size_t LEGACY_SCREENSHOT_MAX_PIXELS = 4 * 1024 * 1024;


uint32_t readU32BE(const uint8_t* p) {
	return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}


bool pngSignatureMatches(const std::vector<uint8_t>& data) {
	static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
	return data.size() >= sizeof(sig) && std::memcmp(data.data(), sig, sizeof(sig)) == 0;
}


void flipBitmap(uint8_t* pixels, int width, int height, int depth) {
	size_t rowBytes = (size_t) width * (size_t) depth;
	std::vector<uint8_t> tmp(rowBytes);
	for (int y = 0; y < height / 2; y++) {
		int flipY = height - y - 1;
		uint8_t* top = pixels + (size_t) y * rowBytes;
		uint8_t* bottom = pixels + (size_t) flipY * rowBytes;
		std::memcpy(tmp.data(), top, rowBytes);
		std::memcpy(top, bottom, rowBytes);
		std::memcpy(bottom, tmp.data(), rowBytes);
	}
}


void setError(std::string* error, const std::string& message) {
	if (error)
		*error = message;
}


std::string base64Encode(const std::vector<uint8_t>& data) {
	static const char chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	std::string out;
	out.reserve(((data.size() + 2) / 3) * 4);
	for (size_t i = 0; i < data.size(); i += 3) {
		uint32_t v = (uint32_t) data[i] << 16;
		if (i + 1 < data.size())
			v |= (uint32_t) data[i + 1] << 8;
		if (i + 2 < data.size())
			v |= (uint32_t) data[i + 2];
		out.push_back(chars[(v >> 18) & 63]);
		out.push_back(chars[(v >> 12) & 63]);
		out.push_back(i + 1 < data.size() ? chars[(v >> 6) & 63] : '=');
		out.push_back(i + 2 < data.size() ? chars[v & 63] : '=');
	}
	return out;
}


int base64Value(unsigned char c) {
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	if (c == '+')
		return 62;
	if (c == '/')
		return 63;
	return -1;
}


bool base64Decode(const std::string& text, size_t maxDecodedBytes, std::vector<uint8_t>* out) {
	if (!out)
		return false;
	out->clear();
	if (text.empty())
		return false;
	std::string s;
	s.reserve(text.size());
	for (unsigned char c : text) {
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
			continue;
		s.push_back((char) c);
	}
	if (s.empty() || s.size() % 4 != 0)
		return false;
	size_t pad = 0;
	if (s[s.size() - 1] == '=') {
		pad++;
		if (s[s.size() - 2] == '=')
			pad++;
	}
	size_t decodedLen = (s.size() / 4) * 3 - pad;
	if (decodedLen == 0 || decodedLen > maxDecodedBytes)
		return false;
	out->reserve(decodedLen);
	for (size_t i = 0; i < s.size(); i += 4) {
		unsigned char c0 = s[i], c1 = s[i + 1], c2 = s[i + 2], c3 = s[i + 3];
		int v0 = base64Value(c0), v1 = base64Value(c1);
		if (v0 < 0 || v1 < 0)
			return false;
		bool last = (i + 4 == s.size());
		int v2 = 0, v3 = 0;
		if (c2 == '=') {
			if (!last || c3 != '=')
				return false;
		}
		else {
			v2 = base64Value(c2);
			if (v2 < 0)
				return false;
			if (c3 == '=') {
				if (!last)
					return false;
			}
			else {
				v3 = base64Value(c3);
				if (v3 < 0)
					return false;
			}
		}
		uint32_t v = ((uint32_t) v0 << 18) | ((uint32_t) v1 << 12) | ((uint32_t) v2 << 6) | (uint32_t) v3;
		out->push_back((uint8_t) ((v >> 16) & 0xff));
		if (c2 != '=')
			out->push_back((uint8_t) ((v >> 8) & 0xff));
		if (c3 != '=')
			out->push_back((uint8_t) (v & 0xff));
	}
	return out->size() == decodedLen;
}


bool validatePngRing(const std::vector<uint8_t>& data, int* widthOut, int* heightOut,
                     size_t maxBytes, int maxWidth, int maxHeight, size_t maxPixels, std::string* error) {
	if (data.size() > maxBytes)
		return false;
	// Minimum PNG: 8-byte signature + 25-byte IHDR chunk + 12-byte IEND chunk.
	if (data.size() < 45)
		return false;
	if (!pngSignatureMatches(data))
		return false;
	// First chunk must be IHDR with length 13.
	if (readU32BE(data.data() + 8) != 13 || std::memcmp(data.data() + 12, "IHDR", 4) != 0)
		return false;
	uint32_t width = readU32BE(data.data() + 16);
	uint32_t height = readU32BE(data.data() + 20);
	if (width == 0 || height == 0)
		return false;
	if (width > (uint32_t) maxWidth || height > (uint32_t) maxHeight)
		return false;
	if ((uint64_t) width * (uint64_t) height > (uint64_t) maxPixels)
		return false;
	// Last chunk must be an empty IEND chunk.
	size_t tail = data.size() - 12;
	if (readU32BE(data.data() + tail) != 0 || std::memcmp(data.data() + tail + 4, "IEND", 4) != 0)
		return false;
	if (widthOut)
		*widthOut = (int) width;
	if (heightOut)
		*heightOut = (int) height;
	return true;
}


struct RenderPlan {
	std::vector<app::ModuleWidget*> modules;
	std::vector<app::CableWidget*> cables;
	math::Rect bounds;
	bool hasBounds = false;
	bool hasCables = false;
};


std::set<app::ModuleWidget*> selectionModuleWidgets(app::RackWidget* rack) {
	std::set<app::ModuleWidget*> selected;
	for (app::ModuleWidget* mw : rack->getSelected()) {
		if (mw)
			selected.insert(mw);
	}
	if (!APP || !APP->engine)
		return selected;

	app::subpatch::Manager& sm = app::subpatch::get();
	std::set<int64_t> selectedSubSet;
	for (int64_t id : sm.selectedSubpatches) {
		if (!sm.subpatches.count(id))
			continue;
		bool nested = false;
		for (int64_t other : sm.selectedSubpatches) {
			if (other != id && app::subpatch::isSubpatchInSubtree(sm, id, other)) {
				nested = true;
				break;
			}
		}
		if (nested)
			continue;
		for (int64_t sid : app::subpatch::subtreeSubpatches(sm, id))
			selectedSubSet.insert(sid);
	}
	for (int64_t sid : selectedSubSet) {
		for (int64_t moduleId : app::subpatch::subtreeModules(sm, sid)) {
			app::ModuleWidget* mw = rack->getModule(moduleId);
			if (mw)
				selected.insert(mw);
		}
	}
	return selected;
}


RenderPlan buildRenderPlan(app::RackWidget* rack, bool selectionOnly) {
	RenderPlan plan;
	std::set<app::ModuleWidget*> selected;
	if (selectionOnly)
		selected = selectionModuleWidgets(rack);

	math::Vec minPt(INFINITY, INFINITY);
	math::Vec maxPt(-INFINITY, -INFINITY);
	auto includePoint = [&](const math::Vec& p) {
		if (!p.isFinite())
			return;
		minPt = minPt.min(p);
		maxPt = maxPt.max(p);
		plan.hasBounds = true;
	};
	auto includeRect = [&](const math::Rect& r) {
		if (!r.pos.isFinite() || !r.size.isFinite())
			return;
		if (r.size.x <= 0.f || r.size.y <= 0.f)
			return;
		includePoint(r.pos);
		includePoint(r.pos.plus(r.size));
	};

	std::set<engine::Module*> moduleSet;
	for (app::ModuleWidget* mw : rack->getModules()) {
		if (!mw)
			continue;
		if (selectionOnly && !selected.count(mw))
			continue;
		includeRect(mw->box);
		plan.modules.push_back(mw);
		if (mw->module)
			moduleSet.insert(mw->module);
	}

	for (app::CableWidget* cw : rack->getCompleteCables()) {
		if (!cw || !cw->cable || !cw->cable->inputModule || !cw->cable->outputModule)
			continue;
		if (!cw->isVisible())
			continue;
		if (selectionOnly && (!moduleSet.count(cw->cable->inputModule) || !moduleSet.count(cw->cable->outputModule)))
			continue;
		plan.cables.push_back(cw);
		plan.hasCables = true;
		math::Vec outPos = cw->getOutputPos();
		math::Vec inPos = cw->getInputPos();
		includePoint(outPos);
		includePoint(inPos);
		if (outPos.isFinite() && inPos.isFinite()) {
			float dist = outPos.minus(inPos).norm();
			math::Vec mid = outPos.plus(inPos).div(2.f);
			// Apex of the quadratic cable curve (see CableWidget::getSlumpPos).
			mid.y += 0.5f * (1.f - settings::cableTension) * (150.f + dist);
			includePoint(mid);
		}
	}

	if (!plan.hasBounds || plan.modules.empty())
		return plan;

	math::Rect bounds = math::Rect::fromMinMax(minPt, maxPt);
	bounds = bounds.grow(math::Vec(CONTENT_PADDING, CONTENT_PADDING));
	if (plan.hasCables) {
		// Leave room for cable shadows/sag below the module row.
		bounds.pos.y -= 4.f;
		bounds.size.y += 10.f;
	}
	if (!bounds.pos.isFinite() || !bounds.size.isFinite() || bounds.size.x <= 0.f || bounds.size.y <= 0.f)
		return RenderPlan();
	plan.bounds = bounds;
	return plan;
}


void drawRackContent(NVGcontext* vg, app::RackWidget* rack, const RenderPlan& plan, const math::Rect& bounds) {
	widget::Widget::DrawArgs args;
	args.vg = vg;
	args.clipBox = bounds;
	args.fb = NULL;

	widget::Widget* moduleContainer = rack->getModuleContainer();
	widget::Widget* plugContainer = rack->getPlugContainer();
	widget::Widget* cableContainer = rack->getCableContainer();

	// Module shadows, then panels/controls, then lights (RackWidget layers).
	for (app::ModuleWidget* mw : plan.modules) {
		if (mw)
			moduleContainer->drawChild(mw, args, -1);
	}
	for (app::ModuleWidget* mw : plan.modules) {
		if (mw)
			moduleContainer->drawChild(mw, args);
	}
	for (app::ModuleWidget* mw : plan.modules) {
		if (mw)
			moduleContainer->drawChild(mw, args, 1);
	}

	// Plugs (RackWidget layer 2): child draws, then plug lights layer 1.
	for (app::CableWidget* cw : plan.cables) {
		app::PlugWidget* plugs[2] = {cw ? cw->outputPlug : NULL, cw ? cw->inputPlug : NULL};
		for (app::PlugWidget* plug : plugs) {
			if (plug && plug->isVisible())
				plugContainer->drawChild(plug, args);
		}
	}
	for (app::CableWidget* cw : plan.cables) {
		app::PlugWidget* plugs[2] = {cw ? cw->outputPlug : NULL, cw ? cw->inputPlug : NULL};
		for (app::PlugWidget* plug : plugs) {
			if (plug && plug->isVisible())
				plugContainer->drawChild(plug, args, 1);
		}
	}

	// Cable shadows and cables (RackWidget layer 3).
	for (app::CableWidget* cw : plan.cables) {
		if (cw)
			cableContainer->drawChild(cw, args, -1);
	}
	for (app::CableWidget* cw : plan.cables) {
		if (cw)
			cableContainer->drawChild(cw, args);
	}
}


RenderStatus renderContent(app::RackWidget* rack, bool selectionOnly, std::vector<uint8_t>* pngOut,
                           int* widthOut, int* heightOut, std::string* error) {
	if (!pngOut)
		return RenderStatus::Unavailable;
	pngOut->clear();
	if (!rack) {
		setError(error, "No rack to render");
		return RenderStatus::Unavailable;
	}
	if (!APP || !APP->window || !APP->scene || !APP->event || !APP->engine || APP->scene->rack != rack) {
		setError(error, "Rack window is unavailable");
		return RenderStatus::Unavailable;
	}
	if (selectionOnly && !rack->hasSelection() && app::subpatch::get().selectedSubpatches.empty()) {
		setError(error, "No modules selected");
		return RenderStatus::Empty;
	}

	RenderPlan plan = buildRenderPlan(rack, selectionOnly);
	if (!plan.hasBounds || plan.modules.empty()) {
		setError(error, "No modules to render");
		return RenderStatus::Empty;
	}

	double boundsW = (double) plan.bounds.size.x;
	double boundsH = (double) plan.bounds.size.y;
	if (!(boundsW > 0.0) || !(boundsH > 0.0) || !std::isfinite(boundsW) || !std::isfinite(boundsH)) {
		setError(error, "Invalid thumbnail bounds");
		return RenderStatus::Empty;
	}
	double scaleD = std::min((double) THUMBNAIL_MAX_WIDTH / boundsW, (double) THUMBNAIL_MAX_HEIGHT / boundsH);
	if (!(scaleD > 0.0) || !std::isfinite(scaleD)) {
		setError(error, "Invalid thumbnail scale");
		return RenderStatus::Empty;
	}
	int width = (int) std::ceil(boundsW * scaleD);
	int height = (int) std::ceil(boundsH * scaleD);
	width = (int) math::clamp((float) width, 1.f, (float) THUMBNAIL_MAX_WIDTH);
	height = (int) math::clamp((float) height, 1.f, (float) THUMBNAIL_MAX_HEIGHT);
	if (width <= 0 || height <= 0) {
		setError(error, "Invalid thumbnail size");
		return RenderStatus::Empty;
	}
	float scale = (float) scaleD;

	window::Window* window = APP->window;
	NVGcontext* vg = window->vg;

	GLFWwindow* prevContext = NULL;
	std::string contextError;
	if (!window::internal::enterOffscreenCapture(window, &prevContext, &contextError)) {
		setError(error, contextError);
		return RenderStatus::Unavailable;
	}
	struct ContextGuard {
		window::Window* window;
		GLFWwindow* prev;
		~ContextGuard() {
			window::internal::leaveOffscreenCapture(window, prev);
		}
	} contextGuard = {window, prevContext};

	// Save GL state that NanoVG and nested FramebufferWidget renders modify.
	GLint prevFbo = 0;
	GLint prevViewport[4] = {0, 0, 0, 0};
	GLfloat prevClearColor[4] = {0.f, 0.f, 0.f, 0.f};
	GLint prevPackAlignment = 4;
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
	glGetIntegerv(GL_VIEWPORT, prevViewport);
	glGetFloatv(GL_COLOR_CLEAR_VALUE, prevClearColor);
	glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlignment);
	NVGLUframebuffer* fb = NULL;
	struct GlStateGuard {
		GLint* fbo;
		GLint* viewport;
		GLfloat* clearColor;
		GLint* packAlignment;
		NVGLUframebuffer** fb;
		~GlStateGuard() {
			if (*fb)
				nvgluDeleteFramebuffer(*fb);
			glBindFramebuffer(GL_FRAMEBUFFER, (GLuint) *fbo);
			if (viewport[2] > 0 && viewport[3] > 0)
				glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
			glClearColor(clearColor[0], clearColor[1], clearColor[2], clearColor[3]);
			glPixelStorei(GL_PACK_ALIGNMENT, *packAlignment);
		}
	} glStateGuard = {&prevFbo, prevViewport, prevClearColor, &prevPackAlignment, &fb};

	// Suppress selection highlight and hover effects without changing selection.
	widget::Widget* prevHovered = APP->event->hoveredWidget;
	APP->event->hoveredWidget = NULL;
	struct HoverGuard {
		widget::Widget** slot;
		widget::Widget* prev;
		~HoverGuard() {
			*slot = prev;
		}
	} hoverGuard = {&APP->event->hoveredWidget, prevHovered};

	setSelectionOverlaySuppressed(rack, true);
	struct SelectionGuard {
		app::RackWidget* rack;
		~SelectionGuard() {
			setSelectionOverlaySuppressed(rack, false);
		}
	} selectionGuard = {rack};

	window::internal::setOffscreenThumbnailRender(window, true);
	struct ThumbnailRenderGuard {
		window::Window* window;
		~ThumbnailRenderGuard() {
			window::internal::setOffscreenThumbnailRender(window, false);
		}
	} thumbnailRenderGuard = {window};

	fb = nvgluCreateFramebuffer(vg, width, height, 0);
	if (!fb) {
		setError(error, "Could not create thumbnail framebuffer");
		return RenderStatus::Unavailable;
	}

	nvgluBindFramebuffer(fb);
	glViewport(0, 0, width, height);
	NVGcolor bg = app::theme::palette().bg;
	glDisable(GL_SCISSOR_TEST);
	glClearColor(bg.r, bg.g, bg.b, 1.f);
	glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
	while (glGetError() != GL_NO_ERROR) {
	}

	{
		ui::blendish::ContextLock blendishLock(vg, window->uiFont ? window->uiFont->handle : -1);
		nvgBeginFrame(vg, (float) width, (float) height, 1.f);

		// Clean opaque background matching the active UI theme.
		nvgBeginPath(vg);
		nvgRect(vg, 0.f, 0.f, (float) width, (float) height);
		nvgFillColor(vg, nvgRGBAf(bg.r, bg.g, bg.b, 1.f));
		nvgFill(vg);

		nvgTranslate(vg, -plan.bounds.pos.x * scale, -plan.bounds.pos.y * scale);
		nvgScale(vg, scale, scale);
		drawRackContent(vg, rack, plan, plan.bounds);

		// Nested FramebufferWidget renders change the GL viewport; restore it
		// before NanoVG flushes the offscreen frame.
		glViewport(0, 0, width, height);
		nvgEndFrame(vg);
		nvgReset(vg);
	}

	std::vector<uint8_t> pixels((size_t) width * (size_t) height * 4);
	while (glGetError() != GL_NO_ERROR) {
	}
	glPixelStorei(GL_PACK_ALIGNMENT, 1);
	glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
	GLenum glErr = glGetError();
	if (glErr != GL_NO_ERROR) {
		setError(error, "Could not read thumbnail framebuffer (OpenGL error " + std::to_string((int) glErr) + ")");
		return RenderStatus::Unavailable;
	}

	flipBitmap(pixels.data(), width, height, 4);

	int pngLen = 0;
	unsigned char* png = stbi_write_png_to_mem(pixels.data(), width * 4, width, height, 4, &pngLen);
	if (!png || pngLen <= 0) {
		if (png)
			std::free(png);
		setError(error, "Could not encode thumbnail as PNG");
		return RenderStatus::Unavailable;
	}
	if ((size_t) pngLen > THUMBNAIL_MAX_BYTES) {
		std::free(png);
		setError(error, "Encoded thumbnail exceeds maximum size");
		return RenderStatus::Unavailable;
	}
	pngOut->assign(png, png + pngLen);
	std::free(png);

	if (widthOut)
		*widthOut = width;
	if (heightOut)
		*heightOut = height;
	return RenderStatus::Ok;
}


} // namespace


bool validatePng(const std::vector<uint8_t>& data, int* width, int* height, std::string* error) {
	int w = 0, h = 0;
	if (validatePngRing(data, &w, &h, THUMBNAIL_MAX_BYTES, THUMBNAIL_VALID_MAX_WIDTH,
	                     THUMBNAIL_VALID_MAX_HEIGHT, THUMBNAIL_VALID_MAX_PIXELS, error)) {
		if (width)
			*width = w;
		if (height)
			*height = h;
		return true;
	}
	setError(error, "Invalid PNG thumbnail (signature, dimensions or size out of bounds)");
	return false;
}


RenderStatus renderPatchThumbnail(app::RackWidget* rack, std::vector<uint8_t>* pngOut,
                                  int* widthOut, int* heightOut, std::string* error) {
	return renderContent(rack, false, pngOut, widthOut, heightOut, error);
}


RenderStatus renderSelectionThumbnail(app::RackWidget* rack, std::vector<uint8_t>* pngOut,
                                      int* widthOut, int* heightOut, std::string* error) {
	return renderContent(rack, true, pngOut, widthOut, heightOut, error);
}


bool writePatchThumbnailToDir(const std::string& dir, const std::vector<uint8_t>& png, std::string* error) {
	if (dir.empty()) {
		setError(error, "Empty autosave directory");
		return false;
	}
	if (!validatePng(png, NULL, NULL, error))
		return false;
	system::createDirectories(dir);
	std::string path = system::join(dir, PATCH_THUMBNAIL_ENTRY);
	std::string data((const char*) png.data(), png.size());
	std::string writeError;
	if (!app::atomicfile::writeFileAtomic(path, data, &writeError)) {
		setError(error, writeError.empty() ? "Could not write thumbnail file" : writeError);
		return false;
	}
	return true;
}


bool clearPatchThumbnailInDir(const std::string& dir) {
	if (dir.empty())
		return false;
	bool changed = false;
	const char* names[2] = {PATCH_THUMBNAIL_ENTRY, LEGACY_PATCH_THUMBNAIL_ENTRY};
	for (const char* name : names) {
		std::string path = system::join(dir, name);
		if (system::isFile(path) && system::remove(path))
			changed = true;
	}
	return changed;
}


bool savePatchThumbnail(app::RackWidget* rack, const std::string& autosavePath) {
	try {
		if (autosavePath.empty())
			return false;
		std::vector<uint8_t> png;
		int width = 0, height = 0;
		std::string error;
		RenderStatus status = renderPatchThumbnail(rack, &png, &width, &height, &error);
		if (status == RenderStatus::Ok) {
			if (!writePatchThumbnailToDir(autosavePath, png, &error)) {
				WARN("Could not save patch thumbnail: %s", error.c_str());
				return false;
			}
			// Drop a legacy full-window screenshot once a content thumbnail exists.
			std::string legacyPath = system::join(autosavePath, LEGACY_PATCH_THUMBNAIL_ENTRY);
			if (system::isFile(legacyPath))
				system::remove(legacyPath);
			return true;
		}
		if (status == RenderStatus::Empty) {
			return clearPatchThumbnailInDir(autosavePath);
		}
		// Unavailable: preserve any thumbnail extracted from the loaded patch.
		return false;
	}
	catch (Exception& e) {
		WARN("Could not capture patch thumbnail: %s", e.what());
		return false;
	}
	catch (const std::exception& e) {
		WARN("Could not capture patch thumbnail: %s", e.what());
		return false;
	}
	catch (...) {
		WARN("Could not capture patch thumbnail: unknown error");
		return false;
	}
}


static bool readPatchThumbnailEntry(bool fromData, const std::string& patchPath, const std::vector<uint8_t>* archiveData,
                                    const std::string& entryName, std::vector<uint8_t>* out, std::string* error) {
	bool legacy = (entryName == LEGACY_PATCH_THUMBNAIL_ENTRY);
	size_t maxBytes = legacy ? LEGACY_SCREENSHOT_MAX_BYTES : THUMBNAIL_MAX_BYTES;
	int maxWidth = legacy ? LEGACY_SCREENSHOT_MAX_WIDTH : THUMBNAIL_VALID_MAX_WIDTH;
	int maxHeight = legacy ? LEGACY_SCREENSHOT_MAX_HEIGHT : THUMBNAIL_VALID_MAX_HEIGHT;
	size_t maxPixels = legacy ? LEGACY_SCREENSHOT_MAX_PIXELS : THUMBNAIL_VALID_MAX_PIXELS;
	std::vector<uint8_t> data;
	std::string extractError;
	bool found = false;
	if (fromData)
		found = system::extractArchiveEntry(*archiveData, entryName, &data, maxBytes, &extractError);
	else
		found = system::extractArchiveEntry(patchPath, entryName, &data, maxBytes, &extractError);
	if (!found) {
		setError(error, extractError);
		return false;
	}
	if (!validatePngRing(data, NULL, NULL, maxBytes, maxWidth, maxHeight, maxPixels, &extractError)) {
		setError(error, extractError);
		return false;
	}
	*out = std::move(data);
	return true;
}


static bool readPatchThumbnailImpl(bool fromData, const std::string& patchPath, const std::vector<uint8_t>* archiveData,
                                   std::vector<uint8_t>* out, std::string* error) {
	if (!out) {
		setError(error, "No output buffer for thumbnail");
		return false;
	}
	out->clear();
	if (!fromData && !system::isFile(patchPath)) {
		setError(error, "Patch file does not exist: " + patchPath);
		return false;
	}
	if (fromData && (!archiveData || archiveData->empty())) {
		setError(error, "Empty patch archive");
		return false;
	}
	std::string firstError;
	if (readPatchThumbnailEntry(fromData, patchPath, archiveData, PATCH_THUMBNAIL_ENTRY, out, &firstError))
		return true;
	// Legacy patches may contain a full-window screenshot.png instead.
	std::string legacyError;
	if (readPatchThumbnailEntry(fromData, patchPath, archiveData, LEGACY_PATCH_THUMBNAIL_ENTRY, out, &legacyError))
		return true;
	setError(error, firstError.empty() ? legacyError : firstError);
	return false;
}


bool readPatchThumbnail(const std::string& patchPath, std::vector<uint8_t>* out, std::string* error) {
	return readPatchThumbnailImpl(false, patchPath, NULL, out, error);
}


bool readPatchThumbnailFromArchive(const std::vector<uint8_t>& archiveData, std::vector<uint8_t>* out, std::string* error) {
	return readPatchThumbnailImpl(true, "", &archiveData, out, error);
}


bool embedSelectionThumbnail(json_t* rootJ, const std::vector<uint8_t>& png, std::string* error) {
	if (!rootJ || !json_is_object(rootJ)) {
		setError(error, "Selection root is not a JSON object");
		return false;
	}
	int width = 0, height = 0;
	if (!validatePng(png, &width, &height, error))
		return false;
	std::string b64 = base64Encode(png);
	json_t* thumbJ = json_object();
	json_object_set_new(thumbJ, "format", json_string("png"));
	json_object_set_new(thumbJ, "encoding", json_string("base64"));
	json_object_set_new(thumbJ, "width", json_integer(width));
	json_object_set_new(thumbJ, "height", json_integer(height));
	json_object_set_new(thumbJ, "data", json_stringn(b64.data(), b64.size()));
	json_object_set_new(rootJ, SELECTION_THUMBNAIL_KEY, thumbJ);
	return true;
}


bool readSelectionThumbnailFromJson(json_t* rootJ, std::vector<uint8_t>* out, std::string* error) {
	if (!out) {
		setError(error, "No output buffer for thumbnail");
		return false;
	}
	out->clear();
	if (!rootJ || !json_is_object(rootJ)) {
		setError(error, "Selection root is not a JSON object");
		return false;
	}
	json_t* thumbJ = json_object_get(rootJ, SELECTION_THUMBNAIL_KEY);
	if (!thumbJ) {
		setError(error, "Selection has no thumbnail");
		return false;
	}

	const char* dataPtr = NULL;
	size_t dataLen = 0;
	json_t* widthJ = NULL;
	json_t* heightJ = NULL;
	if (json_is_string(thumbJ)) {
		dataPtr = json_string_value(thumbJ);
		dataLen = json_string_length(thumbJ);
	}
	else if (json_is_object(thumbJ)) {
		json_t* formatJ = json_object_get(thumbJ, "format");
		if (!formatJ || !json_is_string(formatJ) || std::string(json_string_value(formatJ)) != "png") {
			setError(error, "Unsupported thumbnail format");
			return false;
		}
		json_t* encodingJ = json_object_get(thumbJ, "encoding");
		if (!encodingJ || !json_is_string(encodingJ) || std::string(json_string_value(encodingJ)) != "base64") {
			setError(error, "Unsupported thumbnail encoding");
			return false;
		}
		json_t* dataJ = json_object_get(thumbJ, "data");
		if (!dataJ || !json_is_string(dataJ)) {
			setError(error, "Thumbnail data is missing");
			return false;
		}
		dataPtr = json_string_value(dataJ);
		dataLen = json_string_length(dataJ);
		widthJ = json_object_get(thumbJ, "width");
		heightJ = json_object_get(thumbJ, "height");
	}
	else {
		setError(error, "Invalid thumbnail object");
		return false;
	}
	if (!dataPtr || dataLen == 0) {
		setError(error, "Thumbnail data is empty");
		return false;
	}
	if (dataLen > THUMBNAIL_MAX_BYTES * 2) {
		setError(error, "Thumbnail data is too large");
		return false;
	}
	std::string text(dataPtr, dataLen);
	std::vector<uint8_t> png;
	if (!base64Decode(text, THUMBNAIL_MAX_BYTES, &png)) {
		setError(error, "Thumbnail base64 data is invalid or too large");
		return false;
	}
	int width = 0, height = 0;
	if (!validatePng(png, &width, &height, error))
		return false;
	if (widthJ && json_is_integer(widthJ) && json_integer_value(widthJ) != width) {
		setError(error, "Thumbnail width does not match PNG data");
		return false;
	}
	if (heightJ && json_is_integer(heightJ) && json_integer_value(heightJ) != height) {
		setError(error, "Thumbnail height does not match PNG data");
		return false;
	}
	*out = std::move(png);
	return true;
}


bool readSelectionThumbnailFromJsonString(const std::string& jsonText, std::vector<uint8_t>* out, std::string* error) {
	if (!out) {
		setError(error, "No output buffer for thumbnail");
		return false;
	}
	out->clear();
	try {
		if (jsonText.empty()) {
			setError(error, "Selection JSON is empty");
			return false;
		}
		if (jsonText.size() > SELECTION_FILE_MAX_BYTES) {
			setError(error, "Selection JSON is too large");
			return false;
		}
		json_error_t jsonError;
		json_t* rootJ = json_loadb(jsonText.data(), jsonText.size(), 0, &jsonError);
		if (!rootJ) {
			setError(error, std::string("Invalid selection JSON: ") + jsonError.text);
			return false;
		}
		DEFER({json_decref(rootJ);});
		return readSelectionThumbnailFromJson(rootJ, out, error);
	}
	catch (Exception& e) {
		setError(error, e.what());
		return false;
	}
	catch (const std::exception& e) {
		setError(error, e.what());
		return false;
	}
	catch (...) {
		setError(error, "Could not parse selection thumbnail");
		return false;
	}
}


bool readSelectionThumbnail(const std::string& selectionPath, std::vector<uint8_t>* out, std::string* error) {
	if (!out) {
		setError(error, "No output buffer for thumbnail");
		return false;
	}
	out->clear();
	try {
		if (!system::isFile(selectionPath)) {
			setError(error, "Selection file does not exist: " + selectionPath);
			return false;
		}
		uint64_t size = system::getFileSize(selectionPath);
		if (size > (uint64_t) SELECTION_FILE_MAX_BYTES) {
			setError(error, "Selection file is too large");
			return false;
		}
		std::vector<uint8_t> data = system::readFile(selectionPath);
		if (data.size() > SELECTION_FILE_MAX_BYTES) {
			setError(error, "Selection file is too large");
			return false;
		}
		if (data.empty()) {
			setError(error, "Selection file is empty");
			return false;
		}
		std::string text((const char*) data.data(), data.size());
		return readSelectionThumbnailFromJsonString(text, out, error);
	}
	catch (Exception& e) {
		setError(error, e.what());
		return false;
	}
	catch (const std::exception& e) {
		setError(error, e.what());
		return false;
	}
	catch (...) {
		setError(error, "Could not read selection thumbnail");
		return false;
	}
}


} // namespace thumbnail
} // namespace rack
