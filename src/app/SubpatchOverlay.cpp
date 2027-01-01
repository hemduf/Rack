#include <app/SubpatchUI.hpp>
#include <app/PanelDesigner.hpp>
#include <app/Document.hpp>
#include <app/PanelRuntime.hpp>
#include <app/ScriptRepository.hpp>
#include <app/Theme.hpp>
#include <app/Subpatch.hpp>
#include <app/Scene.hpp>
#include <app/RackWidget.hpp>
#include <app/RackScrollWidget.hpp>
#include <app/NodalView.hpp>
#include <app/ModuleWidget.hpp>
#include <app/PortWidget.hpp>
#include <app/CableWidget.hpp>
#include <widget/Widget.hpp>
#include <ui/Icon.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuSeparator.hpp>
#include <ui/Tooltip.hpp>
#include <context.hpp>
#include <history.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <system.hpp>
#include <window/Window.hpp>
#include <asset.hpp>
#include <osdialog.h>
#include <helpers.hpp>
#include <color.hpp>
#include <engine/Engine.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <utility>
#include <vector>


namespace rack {
namespace app {


struct OverlayPalette {
	NVGcolor text;
	NVGcolor muted;
	NVGcolor bg;
	NVGcolor controlBg;
	NVGcolor border;
	NVGcolor accent;
};


static OverlayPalette overlayPalette() {
	const theme::Palette t = theme::palette();
	OverlayPalette p;
	p.text = t.text;
	p.muted = t.muted;
	p.bg = t.panel;
	p.controlBg = t.controlBg;
	p.border = t.border;
	p.accent = t.accent;
	return p;
}


static NVGcontext* gOverlayFontVg = NULL;
static int gOverlayFontRegular = -1;
static int gOverlayFontSemiBold = -1;


static void ensureOverlayFonts(NVGcontext* vg) {
	if (!vg || !APP || !APP->window)
		return;
	if (vg == gOverlayFontVg && gOverlayFontRegular >= 0)
		return;
	gOverlayFontVg = vg;
	std::shared_ptr<window::Font> regular = APP->window->loadFont(asset::system("res/fonts/Inter-Regular.ttf"));
	std::shared_ptr<window::Font> semiBold = APP->window->loadFont(asset::system("res/fonts/Inter-SemiBold.ttf"));
	gOverlayFontRegular = regular ? regular->handle : -1;
	gOverlayFontSemiBold = semiBold ? semiBold->handle : -1;
	if (gOverlayFontSemiBold < 0)
		gOverlayFontSemiBold = gOverlayFontRegular;
}


static void overlayText(NVGcontext* vg, const std::string& text, float x, float y, float size, bool bold, NVGcolor color,
                        int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE) {
	if (text.empty())
		return;
	ensureOverlayFonts(vg);
	int font = bold ? gOverlayFontSemiBold : gOverlayFontRegular;
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, text.c_str(), NULL);
}


static float overlayMeasureText(NVGcontext* vg, const std::string& text, float size, bool bold) {
	if (text.empty() || !vg)
		return 0.f;
	ensureOverlayFonts(vg);
	int font = bold ? gOverlayFontSemiBold : gOverlayFontRegular;
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
}


static std::string overlayEllipsize(NVGcontext* vg, const std::string& text, float size, bool bold, float maxWidth) {
	if (text.empty() || maxWidth <= 0.f)
		return "";
	if (overlayMeasureText(vg, text, size, bold) <= maxWidth)
		return text;
	std::string s = text;
	while (!s.empty() && overlayMeasureText(vg, s + "…", size, bold) > maxWidth) {
		unsigned char ch = (unsigned char) s.back();
		s.pop_back();
		if ((ch & 0xC0) == 0x80) {
			while (!s.empty() && ((unsigned char) s.back() & 0xC0) == 0x80)
				s.pop_back();
		}
	}
	return s + "…";
}


static const float kFrameHeaderH = 28.f;
static const float kProxyHeaderH = 40.f;
static const float kFramePadX = 20.f;
static const float kFramePadBottom = 14.f;


struct EPort {
	int64_t vpId = 0;
	std::vector<PortWidget*> pws;
	std::vector<math::Vec> targetPos;
	std::vector<char> targetVisible;
	math::Vec pos;
	bool isInput = true;
	std::string name;
	float maxLabelW = 0.f;
	std::string label;
	float labelWidth = 0.f;
};


struct EFrame {
	int64_t id = 0;
	int64_t parent = 0;
	std::string name;
	NVGcolor color = nvgRGB(0x4f, 0x8c, 0xff);
	bool collapsed = false;
	math::Rect rect;
	math::Rect header;
	math::Rect collapseRect;
	int depth = 0;
	int moduleCount = 0;
	bool dimmed = false;
	bool proxy = false;
	bool hasPanel = false;
	std::string panelName;
	std::string headerLabel;
	std::string countText;
	std::vector<EPort> ports;
};


struct OverlayModuleSig {
	ModuleWidget* mw = NULL;
	int64_t moduleId = 0;
	math::Vec pos;
	math::Vec size;
	bool visible = false;
};


struct SubpatchOverlay : widget::Widget {
	RackWidget* rack = NULL;
	std::vector<EFrame> frames;
	bool framesDirty = true;
	bool framesInitialized = false;
	RackWidget* lastRack = NULL;
	uint64_t lastRevision = 0;
	int64_t lastFocus = 0;
	NVGcontext* lastFrameVg = NULL;
	panel::Manager* lastPanelManager = NULL;
	std::vector<std::pair<int64_t, int> > lastPanelSig;
	std::vector<OverlayModuleSig> lastModuleSig;
	std::string lastTheme;
	std::string lastLanguage;
	int hoveredJack = -1;
	int64_t hoveredFrame = 0;

	// Scripted custom panel interaction
	int64_t pressedPanel = 0;
	int64_t draggingPanel = 0;
	int64_t hoveredPanel = 0;
	math::Vec lastPanelMouse;
	int64_t lastPanelMouseId = 0;

	// Header drag
	int64_t pressedHeader = 0;
	int64_t draggingHeader = 0;
	math::Vec dragStartMouse;
	std::map<ModuleWidget*, math::Vec> dragStartPositions;
	bool headerMoved = false;
	double lastHeaderClickTime = -INFINITY;
	int64_t lastHeaderClicked = 0;

	// Jack cable drag
	int64_t pressedJack = 0;
	int64_t draggingJack = 0;
	math::Vec pressPos;
	CableWidget* jackCable = NULL;
	PortWidget* jackTarget = NULL;
	PortWidget* jackHoverPort = NULL;
	engine::Port::Type jackMissingType = engine::Port::INPUT;
	history::ComplexAction* jackHistory = NULL;
	bool jackDragStarted = false;
	std::vector<PortWidget*> jackOriginTargets;
	std::vector<PortWidget*> jackHoverGroup;
	int64_t jackOriginVpId = 0;
	bool jackForceNew = false;
	PortWidget* jackLinkTarget = NULL;
	int64_t dragHoverJackId = 0;
	history::ComplexAction* pendingHistory = NULL;

	SubpatchOverlay(RackWidget* rack) : rack(rack) {
		box.pos = math::Vec(0.f, 0.f);
	}

	~SubpatchOverlay() {
		draggingHeader = 0;
		pressedHeader = 0;
		headerMoved = false;
		dragStartPositions.clear();
		cancelJackDrag();
		if (pendingHistory) {
			delete pendingHistory;
			pendingHistory = NULL;
		}
	}

	void cancelJackDrag() {
		if (jackCable) {
			if (rack)
				rack->removeCable(jackCable);
			delete jackCable;
			jackCable = NULL;
		}
		if (jackHistory) {
			delete jackHistory;
			jackHistory = NULL;
		}
		jackDragStarted = false;
		draggingJack = 0;
		pressedJack = 0;
		jackTarget = NULL;
		jackHoverPort = NULL;
		jackOriginTargets.clear();
		jackHoverGroup.clear();
		jackOriginVpId = 0;
		jackForceNew = false;
		jackLinkTarget = NULL;
	}

	void onContextDestroy(const widget::Widget::ContextDestroyEvent& e) override {
		framesDirty = true;
		framesInitialized = false;
		lastFrameVg = NULL;
		gOverlayFontVg = NULL;
		gOverlayFontRegular = -1;
		gOverlayFontSemiBold = -1;
		Widget::onContextDestroy(e);
	}

	void captureModuleSignature(const std::vector<ModuleWidget*>& modules) {
		lastModuleSig.clear();
		lastModuleSig.reserve(modules.size());
		for (ModuleWidget* mw : modules) {
			if (!mw)
				continue;
			OverlayModuleSig sig;
			sig.mw = mw;
			sig.moduleId = mw->module ? mw->module->id : 0;
			sig.pos = mw->box.pos;
			sig.size = mw->box.size;
			sig.visible = mw->visible;
			lastModuleSig.push_back(sig);
		}
	}

	bool moduleSignatureMatches() {
		if (!rack)
			return lastModuleSig.empty();
		std::vector<ModuleWidget*> modules = rack->getModules();
		size_t count = 0;
		for (ModuleWidget* mw : modules) {
			if (mw)
				count++;
		}
		if (count != lastModuleSig.size())
			return false;
		size_t idx = 0;
		for (ModuleWidget* mw : modules) {
			if (!mw)
				continue;
			const OverlayModuleSig& sig = lastModuleSig[idx++];
			if (sig.mw != mw)
				return false;
			int64_t moduleId = mw->module ? mw->module->id : 0;
			if (sig.moduleId != moduleId || !sig.pos.equals(mw->box.pos) || !sig.size.equals(mw->box.size) || sig.visible != mw->visible)
				return false;
		}
		return true;
	}

	void capturePanelSignature(panel::Manager* pm) {
		lastPanelSig.clear();
		subpatch::Manager& m = subpatch::get();
		for (auto& pair : m.subpatches) {
			if (pair.second.panelSource.empty())
				continue;
			int value = 0;
			if (pm && pm->hasPanel(pair.first)) {
				int hp = pm->panelHp(pair.first);
				value = 1 | (hp << 1);
			}
			lastPanelSig.push_back(std::make_pair(pair.first, value));
		}
	}

	bool panelSignatureMatches(panel::Manager* pm) {
		if (pm != lastPanelManager)
			return false;
		subpatch::Manager& m = subpatch::get();
		size_t idx = 0;
		for (auto& pair : m.subpatches) {
			if (pair.second.panelSource.empty())
				continue;
			if (idx >= lastPanelSig.size())
				return false;
			int value = 0;
			if (pm && pm->hasPanel(pair.first)) {
				int hp = pm->panelHp(pair.first);
				value = 1 | (hp << 1);
			}
			if (lastPanelSig[idx].first != pair.first || lastPanelSig[idx].second != value)
				return false;
			idx++;
		}
		return idx == lastPanelSig.size();
	}

	bool framesNeedUpdate() {
		if (framesDirty || !framesInitialized)
			return true;
		if (!rack || rack != lastRack)
			return true;
		subpatch::Manager& m = subpatch::get();
		if (m.revision != lastRevision)
			return true;
		int64_t focus = m.subpatches.count(m.focus) ? m.focus : 0;
		if (focus != lastFocus)
			return true;
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		if (vg != lastFrameVg)
			return true;
		if (settings::uiTheme != lastTheme || settings::language != lastLanguage)
			return true;
		panel::Manager* pm = panelManager();
		if (!panelSignatureMatches(pm))
			return true;
		// Rack geometry only matters while the rack view is visible; when hidden,
		// the stale module signature will trigger one update on the next show.
		bool treeVisible = true;
		for (const widget::Widget* w = this; w; w = w->parent) {
			if (!w->visible) {
				treeVisible = false;
				break;
			}
		}
		if (!treeVisible)
			return false;
		if (!moduleSignatureMatches())
			return true;
		return false;
	}

	void step() override {
		if (pendingHistory) {
			if (!pendingHistory->isEmpty())
				APP->history->push(pendingHistory);
			else
				delete pendingHistory;
			pendingHistory = NULL;
		}
		if (parent)
			box.size = parent->box.size;
		if (framesNeedUpdate())
			updateFrames();
		Widget::step();
	}

	panel::Manager* panelManager() {
		doc::Document* doc = (APP && APP->scene) ? APP->scene->document : NULL;
		return doc ? doc->panels() : NULL;
	}

	math::Rect panelBodyRect(const EFrame& frame) {
		return math::Rect(frame.rect.pos.x, frame.rect.pos.y + kProxyHeaderH, frame.rect.size.x, frame.rect.size.y - kProxyHeaderH);
	}

	EFrame* findCustomPanelAt(math::Vec pos) {
		panel::Manager* pm = panelManager();
		if (!pm)
			return NULL;
		for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
			if (!it->proxy)
				continue;
			if (!pm->hasPanel(it->id))
				continue;
			if (panelBodyRect(*it).contains(pos))
				return &*it;
		}
		return NULL;
	}

	void updateFrames() {
		frames.clear();
		if (!rack || !APP || !APP->engine) {
			framesInitialized = false;
			return;
		}
		subpatch::Manager& m = subpatch::get();
		m.jackPositions.clear();
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		panel::Manager* pm = panelManager();

		int64_t focus = m.subpatches.count(m.focus) ? m.focus : 0;

		// Build hierarchy indices once per update.
		std::map<int64_t, std::vector<int64_t>> childrenByParent = subpatch::childSubpatchIndex(m);
		std::map<int64_t, int> depthById = subpatch::subpatchDepthIndex(m);

		std::vector<int64_t> allIds;
		allIds.reserve(m.subpatches.size());
		for (auto& pair : m.subpatches)
			allIds.push_back(pair.first);
		std::sort(allIds.begin(), allIds.end(), [&](int64_t a, int64_t b) {
			auto da = depthById.find(a);
			auto db = depthById.find(b);
			int wa = da == depthById.end() ? 0 : da->second;
			int wb = db == depthById.end() ? 0 : db->second;
			if (wa != wb)
				return wa < wb;
			return a < b;
		});
		// A subpatch is hidden when it or one of its ancestors is collapsed.
		std::map<int64_t, bool> hiddenSub;
		for (int64_t sid : allIds) {
			auto it = m.subpatches.find(sid);
			if (it == m.subpatches.end())
				continue;
			int64_t parent = it->second.parent;
			bool parentHidden = false;
			if (parent != 0) {
				auto hit = hiddenSub.find(parent);
				if (hit != hiddenSub.end())
					parentHidden = hit->second;
			}
			hiddenSub[sid] = it->second.collapsed || parentHidden;
		}
		auto isSubHidden = [&](int64_t sid) -> bool {
			if (sid == 0)
				return false;
			auto it = hiddenSub.find(sid);
			return it != hiddenSub.end() && it->second;
		};

		// Module lookup / child module bucket for this update.
		std::vector<ModuleWidget*> modules = rack->getModules();
		std::map<int64_t, ModuleWidget*> moduleById;
		std::map<int64_t, std::vector<ModuleWidget*>> modulesByParent;
		for (ModuleWidget* mw : modules) {
			if (!mw || !mw->module)
				continue;
			int64_t mid = mw->module->id;
			moduleById[mid] = mw;
			modulesByParent[subpatch::moduleParent(m, mid)].push_back(mw);
		}

		// Hide modules belonging to collapsed subpatches (engine keeps running)
		bool visibilityChanged = false;
		for (ModuleWidget* mw : modules) {
			if (!mw || !mw->module)
				continue;
			int64_t parent = subpatch::moduleParent(m, mw->module->id);
			bool vis = (focus != 0) ? (parent == focus) : !isSubHidden(parent);
			if (mw->visible != vis) {
				mw->visible = vis;
				visibilityChanged = true;
			}
		}
		if (visibilityChanged)
			rack->updateExpanders();

		// Path subtree module counts/bounds (from moduleParent, independent of visibility).
		std::map<int64_t, int> subtreeCount;
		std::map<int64_t, bool> subtreeAny;
		std::map<int64_t, math::Rect> subtreeBounds;
		for (auto& pair : m.moduleParent) {
			int64_t subId = pair.second;
			if (subId == 0 || !m.subpatches.count(subId))
				continue;
			subtreeCount[subId] += 1;
			auto mit = moduleById.find(pair.first);
			if (mit != moduleById.end() && mit->second) {
				math::Rect b = mit->second->box;
				if (subtreeAny[subId])
					subtreeBounds[subId] = subtreeBounds[subId].expand(b);
				else {
					subtreeBounds[subId] = b;
					subtreeAny[subId] = true;
				}
			}
		}
		// allIds is parent-before-child, so reverse order accumulates children first.
		for (auto rit = allIds.rbegin(); rit != allIds.rend(); ++rit) {
			int64_t sid = *rit;
			auto it = m.subpatches.find(sid);
			if (it == m.subpatches.end())
				continue;
			int64_t parent = it->second.parent;
			if (parent != 0 && m.subpatches.count(parent)) {
				subtreeCount[parent] += subtreeCount[sid];
				if (subtreeAny[sid]) {
					if (subtreeAny[parent])
						subtreeBounds[parent] = subtreeBounds[parent].expand(subtreeBounds[sid]);
					else {
						subtreeBounds[parent] = subtreeBounds[sid];
						subtreeAny[parent] = true;
					}
				}
			}
		}

		std::vector<int64_t> ids;
		for (auto& pair : m.subpatches) {
			if (focus != 0) {
				if (pair.first != focus && pair.second.parent != focus)
					continue;
			}
			else if (isSubHidden(pair.second.parent)) {
				continue;
			}
			ids.push_back(pair.first);
		}
		std::sort(ids.begin(), ids.end(), [&](int64_t a, int64_t b) {
			auto da = depthById.find(a);
			auto db = depthById.find(b);
			int wa = da == depthById.end() ? 0 : da->second;
			int wb = db == depthById.end() ? 0 : db->second;
			if (wa != wb)
				return wa > wb;
			return a < b;
		});

		// Bucket virtual ports once, preserving id order (map iteration order).
		std::map<int64_t, std::vector<const subpatch::VirtualPort*>> inVpsBySub;
		std::map<int64_t, std::vector<const subpatch::VirtualPort*>> outVpsBySub;
		for (auto& pair : m.virtualPorts) {
			const subpatch::VirtualPort& vp = pair.second;
			if (vp.isInput)
				inVpsBySub[vp.subpatchId].push_back(&vp);
			else
				outVpsBySub[vp.subpatchId].push_back(&vp);
		}
		const std::vector<const subpatch::VirtualPort*> emptyVps;

		if (frames.capacity() < ids.size())
			frames.reserve(ids.size());
		std::map<int64_t, size_t> frameIndex;
		for (int64_t id : ids) {
			auto it = m.subpatches.find(id);
			if (it == m.subpatches.end())
				continue;
			const subpatch::Info& info = it->second;
			EFrame frame;
			frame.id = id;
			frame.parent = info.parent;
			frame.name = info.name;
			frame.color = info.color;
			frame.collapsed = info.collapsed;
			frame.hasPanel = !info.panelSource.empty();
			frame.panelName = info.panelName;
			auto dit = depthById.find(id);
			frame.depth = dit == depthById.end() ? 0 : dit->second;
			auto cntIt = subtreeCount.find(id);
			frame.moduleCount = cntIt == subtreeCount.end() ? 0 : cntIt->second;
			frame.dimmed = false;
			bool collapsed = (focus != 0) ? (id != focus) : info.collapsed;
			frame.proxy = collapsed;

			auto inIt = inVpsBySub.find(id);
			const std::vector<const subpatch::VirtualPort*>& inVps = inIt == inVpsBySub.end() ? emptyVps : inIt->second;
			auto outIt = outVpsBySub.find(id);
			const std::vector<const subpatch::VirtualPort*>& outVps = outIt == outVpsBySub.end() ? emptyVps : outIt->second;
			float inMax = 0.f, outMax = 0.f;
			for (const subpatch::VirtualPort* vp : inVps)
				inMax = std::max(inMax, overlayMeasureText(vg, vp->name, 9.5f, false));
			for (const subpatch::VirtualPort* vp : outVps)
				outMax = std::max(outMax, overlayMeasureText(vg, vp->name, 9.5f, false));

			if (collapsed) {
				auto anyIt = subtreeAny.find(id);
				if (anyIt == subtreeAny.end() || !anyIt->second)
					continue;
				math::Rect bounds = subtreeBounds[id];
				int customHp = pm ? pm->panelHp(id) : 0;
				float w = customHp > 0
					? (float) customHp * RACK_GRID_WIDTH
					: math::clamp(inMax + outMax + 64.f, 8.f * RACK_GRID_WIDTH, 420.f);
				frame.rect = math::Rect(math::Vec(bounds.pos.x, bounds.pos.y), math::Vec(w, RACK_GRID_HEIGHT));
				frame.header = math::Rect(frame.rect.pos, math::Vec(frame.rect.size.x, kProxyHeaderH));
				frame.collapseRect = math::Rect(frame.rect.pos.x + std::max(0.f, frame.rect.size.x - 28.f), frame.rect.pos.y + 10.f, 20.f, 20.f);
			}
			else {
				math::Rect bounds;
				bool any = false;
				auto mit = modulesByParent.find(id);
				if (mit != modulesByParent.end()) {
					for (ModuleWidget* mw : mit->second) {
						if (!mw || !mw->module || !mw->visible)
							continue;
						bounds = any ? bounds.expand(mw->box) : mw->box;
						any = true;
					}
				}
				auto cit = childrenByParent.find(id);
				if (cit != childrenByParent.end()) {
					for (int64_t cid : cit->second) {
						auto fit = frameIndex.find(cid);
						if (fit == frameIndex.end())
							continue;
						const EFrame& child = frames[fit->second];
						bounds = any ? bounds.expand(child.rect) : child.rect;
						any = true;
					}
				}
				if (!any)
					continue;
				float padLeft = math::clamp(inMax + 34.f, kFramePadX, 240.f);
				float padRight = math::clamp(outMax + 34.f, kFramePadX, 240.f);
				frame.rect = math::Rect(
					math::Vec(bounds.pos.x - padLeft, bounds.pos.y - kFrameHeaderH - 10.f),
					math::Vec(std::max(bounds.size.x + padLeft + padRight, 150.f), bounds.size.y + kFrameHeaderH + 10.f + kFramePadBottom));
				frame.header = math::Rect(frame.rect.pos, math::Vec(frame.rect.size.x, kFrameHeaderH));
				frame.collapseRect = math::Rect(frame.rect.pos.x + frame.rect.size.x - 26.f, frame.rect.pos.y + 4.f, 20.f, 20.f);
			}

			// Virtual ports
			float top = collapsed ? frame.rect.pos.y + kProxyHeaderH + 14.f : frame.rect.pos.y + kFrameHeaderH + 16.f;
			float bottom = frame.rect.pos.y + frame.rect.size.y - (collapsed ? 18.f : 16.f);
			float avail = std::max(20.f, frame.rect.size.x - 64.f);
			float sum = inMax + outMax;
			float leftAvail = sum > 0.f ? std::max(24.f, avail * (inMax / sum)) : avail;
			float rightAvail = sum > 0.f ? std::max(24.f, avail - leftAvail) : avail;
			frame.ports.reserve(inVps.size() + outVps.size());
			auto layoutSide = [&](bool isInput) {
				const std::vector<const subpatch::VirtualPort*>& vps = isInput ? inVps : outVps;
				struct ValidPort {
					const subpatch::VirtualPort* vp = NULL;
					std::vector<PortWidget*> pws;
					std::vector<math::Vec> positions;
					std::vector<char> visible;
					float y = 0.f;
				};
				std::vector<ValidPort> valid;
				for (const subpatch::VirtualPort* vp : vps) {
					if (!vp)
						continue;
					ValidPort item;
					item.vp = vp;
					for (const subpatch::PortTarget& target : vp->targets) {
						auto mwit = moduleById.find(target.moduleId);
						if (mwit == moduleById.end())
							continue;
						ModuleWidget* mw = mwit->second;
						if (!mw)
							continue;
						PortWidget* pw = isInput ? mw->getInput(target.portId) : mw->getOutput(target.portId);
						if (!pw)
							continue;
						item.pws.push_back(pw);
						item.positions.push_back(targetPortPos(pw));
						item.visible.push_back(mw->visible ? 1 : 0);
					}
					if (item.pws.empty())
						continue;
					float sumY = 0.f;
					for (const math::Vec& p : item.positions)
						sumY += p.y;
					item.y = sumY / (float) item.pws.size();
					valid.push_back(std::move(item));
				}
				int n = (int) valid.size();
				if (n == 0)
					return;
				float x = isInput ? (collapsed ? frame.rect.pos.x + 16.f : frame.rect.pos.x)
					: (collapsed ? frame.rect.pos.x + frame.rect.size.x - 16.f : frame.rect.pos.x + frame.rect.size.x);
				if (collapsed || n == 1) {
					for (int i = 0; i < n; i++)
						valid[i].y = (n == 1) ? (top + bottom) * 0.5f : top + (bottom - top) * ((float) i / (float) (n - 1));
				}
				else {
					std::sort(valid.begin(), valid.end(), [](const ValidPort& a, const ValidPort& b) { return a.y < b.y; });
					float minSpacing = 22.f;
					if (bottom - top < minSpacing * (n - 1)) {
						for (int i = 0; i < n; i++)
							valid[i].y = top + (bottom - top) * ((float) i / (float) (n - 1));
					}
					else {
						for (int i = 0; i < n; i++)
							valid[i].y = math::clamp(valid[i].y, top, bottom);
						for (int i = 1; i < n; i++)
							valid[i].y = std::max(valid[i].y, valid[i - 1].y + minSpacing);
						for (int i = n - 2; i >= 0; i--)
							valid[i].y = std::min(valid[i].y, valid[i + 1].y - minSpacing);
					}
				}
				for (int i = 0; i < n; i++) {
					EPort port;
					port.vpId = valid[i].vp->id;
					port.pws = std::move(valid[i].pws);
					port.targetPos = std::move(valid[i].positions);
					port.targetVisible = std::move(valid[i].visible);
					port.isInput = isInput;
					port.name = valid[i].vp->name;
					port.maxLabelW = collapsed ? (isInput ? leftAvail : rightAvail) : 0.f;
					port.pos = math::Vec(x, valid[i].y);
					m.jackPositions[port.vpId] = port.pos;
					frame.ports.push_back(std::move(port));
				}
			};
			layoutSide(true);
			layoutSide(false);
			for (EPort& port : frame.ports) {
				if (collapsed && port.maxLabelW > 0.f)
					port.label = overlayEllipsize(vg, port.name, 9.5f, false, port.maxLabelW);
				else
					port.label = port.name;
				port.labelWidth = overlayMeasureText(vg, port.label, 9.5f, false);
			}
			frame.countText = string::f("%d", frame.moduleCount);
			if (collapsed) {
				bool narrow = frame.rect.size.x < 130.f;
				float nameMax = narrow ? std::max(8.f, frame.rect.size.x - 40.f) : std::max(16.f, frame.rect.size.x - 112.f);
				frame.headerLabel = overlayEllipsize(vg, frame.name, narrow ? 9.f : 12.f, true, nameMax);
			}
			else {
				float nameMax = std::max(20.f, frame.header.size.x - 112.f);
				frame.headerLabel = overlayEllipsize(vg, frame.name, 12.f, true, nameMax);
			}
			frameIndex[id] = frames.size();
			frames.push_back(std::move(frame));
		}

		// Sort outer first for drawing and hit priority on inner last.
		std::sort(frames.begin(), frames.end(), [](const EFrame& a, const EFrame& b) {
			if (a.depth != b.depth)
				return a.depth < b.depth;
			return a.id < b.id;
		});

		lastRack = rack;
		lastRevision = m.revision;
		lastFocus = focus;
		lastFrameVg = vg;
		lastPanelManager = pm;
		capturePanelSignature(pm);
		lastTheme = settings::uiTheme;
		lastLanguage = settings::language;
		captureModuleSignature(modules);
		framesDirty = false;
		framesInitialized = true;
	}

	EPort* findJack(math::Vec pos, float radius = 11.f) {
		for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
			for (EPort& port : it->ports) {
				math::Vec d = pos.minus(port.pos);
				if (std::fabs(d.x) <= radius && std::fabs(d.y) <= radius)
					return &port;
			}
		}
		return NULL;
	}

	EFrame* findHeader(math::Vec pos) {
		panel::Manager* pm = panelManager();
		for (auto it = frames.rbegin(); it != frames.rend(); ++it) {
			if (it->proxy) {
				bool custom = pm && pm->hasPanel(it->id);
				if (custom) {
					if (it->header.contains(pos))
						return &*it;
				}
				else if (it->rect.contains(pos)) {
					return &*it;
				}
			}
			else if (it->header.contains(pos)) {
				return &*it;
			}
		}
		return NULL;
	}

	EFrame* frameById(int64_t id) {
		for (EFrame& f : frames)
			if (f.id == id)
				return &f;
		return NULL;
	}

	math::Vec targetPortPos(PortWidget* pw) {
		if (!pw || !rack)
			return math::Vec(0.f, 0.f);
		return pw->getRelativeOffset(pw->box.zeroPos().getCenter(), rack);
	}

	EPort* findJackByVpId(int64_t vpId) {
		for (EFrame& f : frames)
			for (EPort& p : f.ports)
				if (p.vpId == vpId)
					return &p;
		return NULL;
	}

	static bool samePortSet(const std::vector<PortWidget*>& a, const std::vector<PortWidget*>& b) {
		if (a.size() != b.size())
			return false;
		for (PortWidget* p : a) {
			if (std::find(b.begin(), b.end(), p) == b.end())
				return false;
		}
		return true;
	}

	void addCablePair(history::ComplexAction* action, PortWidget* out, PortWidget* in, NVGcolor color) {
		if (!rack || !out || !in || out->type != engine::Port::OUTPUT || in->type != engine::Port::INPUT)
			return;
		if (rack->getCable(out, in))
			return;
		CableWidget* cw = new CableWidget;
		cw->color = color;
		cw->outputPort = out;
		cw->inputPort = in;
		rack->addCable(cw);
		cw->updateCable();
		history::CableAdd* h = new history::CableAdd;
		h->setCable(cw);
		action->push(h);
	}

	PortWidget* findLinkTarget(math::Vec pos, const subpatch::VirtualPort& vp) {
		if (!rack || !APP || !APP->engine)
			return NULL;
		subpatch::Manager& sm = subpatch::get();
		engine::Port::Type type = vp.isInput ? engine::Port::INPUT : engine::Port::OUTPUT;
		PortWidget* best = NULL;
		float bestDist = 20.f;
		for (ModuleWidget* mw : rack->getModules()) {
			if (!mw || !mw->module || !mw->visible)
				continue;
			if (!subpatch::isModuleInSubtree(sm, mw->module->id, vp.subpatchId))
				continue;
			for (PortWidget* pw : mw->getPorts()) {
				if (!pw || pw->type != type)
					continue;
				if (subpatch::virtualPortContains(vp, mw->module->id, pw->portId))
					continue;
				math::Vec center = targetPortPos(pw);
				float d = center.minus(pos).norm();
				if (d < bestDist) {
					bestDist = d;
					best = pw;
				}
			}
		}
		return best;
	}

	void drawInternalCable(NVGcontext* vg, math::Vec a, math::Vec b, NVGcolor color, float thickness, float alpha) {
		math::Vec slump = a.plus(b).div(2.f);
		slump.y += (1.f - settings::cableTension) * (150.f + a.minus(b).norm());
		NVGcolor outline = color::mult(color, 0.78f);
		outline.a = alpha * 0.95f;
		NVGcolor inner = color::mult(color, 0.98f);
		inner.a = alpha;
		nvgLineCap(vg, NVG_ROUND);
		nvgLineJoin(vg, NVG_ROUND);
		// Shadow
		nvgBeginPath(vg);
		nvgMoveTo(vg, VEC_ARGS(a.plus(math::Vec(0.f, 4.f))));
		nvgQuadTo(vg, VEC_ARGS(slump.plus(math::Vec(0.f, 6.f))), VEC_ARGS(b.plus(math::Vec(0.f, 4.f))));
		nvgStrokeWidth(vg, thickness + 2.f);
		nvgStrokeColor(vg, nvgRGBAf(0.f, 0.f, 0.f, 0.24f * alpha));
		nvgStroke(vg);
		// Cable outline
		nvgBeginPath(vg);
		nvgMoveTo(vg, VEC_ARGS(a));
		nvgQuadTo(vg, VEC_ARGS(slump), VEC_ARGS(b));
		nvgStrokeWidth(vg, thickness);
		nvgStrokeColor(vg, outline);
		nvgStroke(vg);
		// Cable body
		nvgBeginPath(vg);
		nvgMoveTo(vg, VEC_ARGS(a));
		nvgQuadTo(vg, VEC_ARGS(slump), VEC_ARGS(b));
		nvgStrokeWidth(vg, std::max(1.5f, thickness - 1.4f));
		nvgStrokeColor(vg, inner);
		nvgStroke(vg);
	}

	void drawPlugCap(NVGcontext* vg, math::Vec pos, NVGcolor color, float radius) {
		// Dark base ring
		nvgBeginPath(vg);
		nvgCircle(vg, pos.x, pos.y, radius + 2.5f);
		nvgFillColor(vg, nvgRGBAf(0.06f, 0.07f, 0.09f, 0.92f));
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.2f);
		nvgStrokeColor(vg, color::alpha(color, 0.55f));
		nvgStroke(vg);
		// Colored plug body
		nvgBeginPath(vg);
		nvgCircle(vg, pos.x, pos.y, radius);
		nvgFillColor(vg, color);
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.2f);
		nvgStrokeColor(vg, color::mult(color, 0.55f));
		nvgStroke(vg);
		// Small highlight
		nvgBeginPath(vg);
		nvgCircle(vg, pos.x - radius * 0.28f, pos.y - radius * 0.28f, radius * 0.28f);
		nvgFillColor(vg, nvgRGBAf(1.f, 1.f, 1.f, 0.30f));
		nvgFill(vg);
	}

	void draw(const DrawArgs& args) override {
		if (!rack || !APP || !APP->engine)
			return;
		NVGcontext* vg = args.vg;
		const OverlayPalette p = overlayPalette();
		subpatch::Manager& m = subpatch::get();
		panel::Manager* pm = panelManager();
		math::Rect viewport = args.clipBox;
		bool cull = viewport.size.x > 0.f && viewport.size.y > 0.f && viewport.pos.isFinite() && viewport.size.isFinite();

		// Pass 1: frame/panel backgrounds and headers
		for (const EFrame& frame : frames) {
			if (cull && !frame.rect.grow(math::Vec(24.f, 24.f)).intersects(viewport))
				continue;
			NVGcolor c = frame.color;
			bool selected = m.selectedSubpatches.count(frame.id) > 0;
			nvgSave(vg);
			nvgGlobalAlpha(vg, frame.dimmed ? 0.35f : 1.f);

			if (frame.proxy) {
				math::Rect r = frame.rect;
				nvgBeginPath(vg);
				nvgRoundedRect(vg, RECT_ARGS(r), 4.f);
				nvgFillColor(vg, p.bg);
				nvgFill(vg);
				if (pm && pm->hasPanel(frame.id)) {
					math::Rect body(frame.rect.pos.x, frame.rect.pos.y + kProxyHeaderH, frame.rect.size.x, frame.rect.size.y - kProxyHeaderH);
					pm->drawPanel(frame.id, vg, body, frame.dimmed ? 0.35f : 1.f);
				}
				nvgStrokeWidth(vg, selected ? 2.2f : 1.4f);
				nvgStrokeColor(vg, selected ? c : color::alpha(c, 0.75f));
				nvgStroke(vg);

				nvgBeginPath(vg);
				nvgRoundedRect(vg, r.pos.x, r.pos.y, r.size.x, 4.f, 2.f);
				nvgFillColor(vg, c);
				nvgFill(vg);

				nvgBeginPath(vg);
				nvgRoundedRect(vg, frame.header.pos.x, frame.header.pos.y, frame.header.size.x, frame.header.size.y, 4.f);
				nvgFillColor(vg, color::alpha(c, selected ? 0.28f : 0.18f));
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgRect(vg, frame.header.pos.x, frame.header.pos.y + frame.header.size.y - 8.f, frame.header.size.x, 8.f);
				nvgFillColor(vg, color::alpha(c, selected ? 0.28f : 0.18f));
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgMoveTo(vg, r.pos.x, frame.header.pos.y + frame.header.size.y + 0.5f);
				nvgLineTo(vg, r.pos.x + r.size.x, frame.header.pos.y + frame.header.size.y + 0.5f);
				nvgStrokeWidth(vg, 1.f);
				nvgStrokeColor(vg, p.border);
				nvgStroke(vg);

				bool narrow = r.size.x < 130.f;
				if (!narrow) {
					nvgBeginPath(vg);
					nvgCircle(vg, r.pos.x + 16.f, r.pos.y + kProxyHeaderH * 0.5f + 1.f, 4.5f);
					nvgFillColor(vg, c);
					nvgFill(vg);
					ui::drawIcon(vg, "folder-open", math::Vec(r.pos.x + 26.f, r.pos.y + kProxyHeaderH * 0.5f - 6.f), 14.f, color::alpha(p.text, 0.85f));
				}
				overlayText(vg, frame.headerLabel, narrow ? r.pos.x + 8.f : r.pos.x + 46.f, r.pos.y + kProxyHeaderH * 0.5f + 1.f, narrow ? 9.f : 12.f, true, p.text);
				if (!narrow) {
					overlayText(vg, frame.countText, r.pos.x + r.size.x - 34.f, r.pos.y + kProxyHeaderH * 0.5f + 1.f, 10.f, false, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				}
				ui::drawIcon(vg, "chevron-right", math::Vec(frame.collapseRect.pos.x + 3.f, frame.collapseRect.pos.y + 3.f), 14.f, p.muted);
			}
			else {
				math::Rect r = frame.rect;
				nvgBeginPath(vg);
				nvgRoundedRect(vg, RECT_ARGS(r), 5.f);
				nvgFillColor(vg, color::alpha(c, selected ? 0.10f : 0.055f));
				nvgFill(vg);
				nvgStrokeWidth(vg, selected ? 2.2f : 1.4f);
				nvgStrokeColor(vg, color::alpha(c, selected ? 0.95f : 0.65f));
				nvgStroke(vg);

				nvgBeginPath(vg);
				nvgRoundedRect(vg, frame.header.pos.x, frame.header.pos.y, frame.header.size.x, frame.header.size.y + 8.f, 4.f);
				nvgFillColor(vg, color::alpha(c, selected ? 0.28f : 0.17f));
				nvgFill(vg);
				nvgBeginPath(vg);
				nvgRect(vg, frame.header.pos.x, frame.header.pos.y + frame.header.size.y - 8.f, frame.header.size.x, 8.f);
				nvgFillColor(vg, color::alpha(c, selected ? 0.28f : 0.17f));
				nvgFill(vg);

				nvgBeginPath(vg);
				nvgCircle(vg, frame.header.pos.x + 15.f, frame.header.pos.y + frame.header.size.y * 0.5f, 4.5f);
				nvgFillColor(vg, c);
				nvgFill(vg);
				ui::drawIcon(vg, "folder-open", math::Vec(frame.header.pos.x + 24.f, frame.header.pos.y + 7.f), 14.f, color::alpha(p.text, 0.85f));
				overlayText(vg, frame.headerLabel, frame.header.pos.x + 44.f, frame.header.pos.y + frame.header.size.y * 0.5f, 12.f, true, p.text);
				overlayText(vg, frame.countText, frame.header.pos.x + frame.header.size.x - 34.f, frame.header.pos.y + frame.header.size.y * 0.5f, 10.f, false, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				ui::drawIcon(vg, "chevron-down", math::Vec(frame.collapseRect.pos.x + 3.f, frame.collapseRect.pos.y + 3.f), 14.f, p.muted);
			}
			nvgRestore(vg);
		}

		// Pass 2: internal virtual-port to physical-port cables (always visible)
		for (const EFrame& frame : frames) {
			if (frame.proxy)
				continue;
			NVGcolor c = frame.color;
			for (const EPort& port : frame.ports) {
				bool hover = (port.vpId == hoveredJack);
				float thickness = hover ? 7.0f : 5.5f;
				float alpha = hover ? 1.f : 0.88f;
				size_t count = std::min(port.pws.size(), port.targetPos.size());
				if (port.targetVisible.size() < count)
					count = port.targetVisible.size();
				for (size_t i = 0; i < count; i++) {
					if (!port.targetVisible[i])
						continue;
					const math::Vec& target = port.targetPos[i];
					if (cull) {
						float dist = target.minus(port.pos).norm();
						float bulge = (1.f - settings::cableTension) * (150.f + dist) * 0.55f + 12.f;
						math::Rect cableBounds = math::Rect::fromCorners(port.pos, target).grow(math::Vec(12.f, bulge));
						if (!cableBounds.intersects(viewport))
							continue;
					}
					drawInternalCable(vg, port.pos, target, c, thickness, alpha);
				}
			}
		}

		// Pass 3: virtual jacks, labels, plugs and target plugs
		for (const EFrame& frame : frames) {
			if (cull && !frame.rect.grow(math::Vec(420.f, 40.f)).intersects(viewport))
				continue;
			NVGcolor c = frame.color;
			nvgSave(vg);
			nvgGlobalAlpha(vg, frame.dimmed ? 0.35f : 1.f);
			for (const EPort& port : frame.ports) {
				bool hover = (port.vpId == hoveredJack);
				bool hasVisibleTarget = false;
				for (char visible : port.targetVisible) {
					if (visible) {
						hasVisibleTarget = true;
						break;
					}
				}
				// Draw target plugs first (under labels? at module jacks)
				if (!frame.proxy && hasVisibleTarget) {
					size_t count = std::min(port.targetPos.size(), port.targetVisible.size());
					for (size_t i = 0; i < count; i++) {
						if (!port.targetVisible[i])
							continue;
						if (cull && !math::Rect(port.targetPos[i], math::Vec()).grow(math::Vec(12.f, 12.f)).intersects(viewport))
							continue;
						drawPlugCap(vg, port.targetPos[i], c, hover ? 6.5f : 5.5f);
					}
				}

				nvgBeginPath(vg);
				nvgCircle(vg, port.pos.x, port.pos.y, hover ? 8.f : 6.5f);
				nvgFillColor(vg, p.controlBg);
				nvgFill(vg);
				nvgStrokeWidth(vg, hover ? 2.5f : 2.f);
				nvgStrokeColor(vg, hover ? p.text : c);
				nvgStroke(vg);
				nvgBeginPath(vg);
				nvgCircle(vg, port.pos.x, port.pos.y, 2.4f);
				nvgFillColor(vg, port.isInput ? p.muted : c);
				nvgFill(vg);

				// Internal cable plug on the virtual jack
				if (!frame.proxy && hasVisibleTarget)
					drawPlugCap(vg, port.pos, c, hover ? 6.5f : 5.5f);

				float labelX = port.isInput ? port.pos.x + 11.f : port.pos.x - 11.f;
				int align = port.isInput ? (NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE) : (NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				const std::string& label = port.label;
				float tw = port.labelWidth;
				float bx = port.isInput ? labelX - 3.f : labelX - tw - 3.f;
				nvgBeginPath(vg);
				nvgRoundedRect(vg, bx, port.pos.y - 8.f, tw + 6.f, 16.f, 3.f);
				nvgFillColor(vg, color::alpha(p.bg, 0.82f));
				nvgFill(vg);
				overlayText(vg, label, labelX, port.pos.y, 9.5f, false, color::alpha(p.text, 0.92f), align);
			}
			nvgRestore(vg);
		}

		if (jackLinkTarget && jackLinkTarget->module) {
			math::Vec target = targetPortPos(jackLinkTarget);
			NVGcolor c = p.accent;
			nvgBeginPath(vg);
			nvgCircle(vg, target.x, target.y, 12.f);
			nvgStrokeWidth(vg, 3.f);
			nvgStrokeColor(vg, c);
			nvgStroke(vg);
			nvgBeginPath(vg);
			nvgCircle(vg, target.x, target.y, 16.f);
			nvgStrokeWidth(vg, 1.5f);
			nvgStrokeColor(vg, color::alpha(c, 0.45f));
			nvgStroke(vg);
		}
	}

	void onHover(const HoverEvent& e) override {
		EPort* port = findJack(e.pos);
		hoveredJack = port ? (int) port->vpId : -1;
		panel::Manager* pm = panelManager();
		if (pm) {
			EFrame* pf = findCustomPanelAt(e.pos);
			int64_t pid = pf ? pf->id : 0;
			int64_t prevHover = hoveredPanel;
			if (pid != hoveredPanel) {
				if (hoveredPanel)
					pm->leavePanel(hoveredPanel);
				hoveredPanel = pid;
				lastPanelMouseId = pid;
				lastPanelMouse = e.pos;
			}
			if (pf) {
				math::Vec delta = (prevHover == pid && lastPanelMouseId == pid) ? e.pos.minus(lastPanelMouse) : math::Vec(0.f, 0.f);
				bool moved = (prevHover != pid) || !delta.isZero();
				lastPanelMouse = e.pos;
				lastPanelMouseId = pid;
				if (moved)
					pm->mouseHover(pid, e.pos.minus(panelBodyRect(*pf).pos), (APP && APP->window) ? APP->window->getMods() : 0, delta);
			}
		}
		// Do not consume: rack modules and cables need hover events
	}

	void onLeave(const LeaveEvent& e) override {
		hoveredJack = -1;
		if (hoveredPanel) {
			if (panel::Manager* pm = panelManager())
				pm->leavePanel(hoveredPanel);
			hoveredPanel = 0;
			lastPanelMouseId = 0;
		}
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		if (EFrame* pf = findCustomPanelAt(e.pos)) {
			panel::Manager* pm = panelManager();
			if (pm && pm->mouseWheel(pf->id, e.pos.minus(panelBodyRect(*pf).pos), e.scrollDelta,
			                         (APP && APP->window) ? APP->window->getMods() : 0)) {
				e.consume(this);
				return;
			}
		}
		Widget::onHoverScroll(e);
	}

	void onHoverKey(const HoverKeyEvent& e) override {
		panel::Manager* pm = panelManager();
		if (pm) {
			int64_t fid = pm->focusedPanel();
			if (fid != 0 && pm->keyEvent(fid, e.key, e.scancode, e.action, e.mods, e.keyName)) {
				e.consume(this);
				return;
			}
		}
		Widget::onHoverKey(e);
	}

	void onHoverText(const HoverTextEvent& e) override {
		panel::Manager* pm = panelManager();
		if (pm) {
			int64_t fid = pm->focusedPanel();
			if (fid != 0 && pm->textEvent(fid, e.codepoint)) {
				e.consume(this);
				return;
			}
		}
		Widget::onHoverText(e);
	}

	std::vector<PortWidget*> findPortTargets(math::Vec pos, engine::Port::Type type, CableWidget* excludeCable) {
		std::vector<PortWidget*> result;
		if (!rack)
			return result;
		// Prefer virtual jacks
		if (EPort* port = findJack(pos, 14.f)) {
			for (PortWidget* pw : port->pws) {
				if (pw && pw->type == type) {
					if (!excludeCable || !excludeCable->getPort(engine::Port::INPUT) || !excludeCable->getPort(engine::Port::OUTPUT)) {
						result.push_back(pw);
					}
				}
			}
			if (!result.empty())
				return result;
		}
		PortWidget* best = NULL;
		float bestDist = 18.f;
		for (ModuleWidget* mw : rack->getModules()) {
			if (!mw || !mw->visible)
				continue;
			for (PortWidget* pw : mw->getPorts()) {
				if (!pw || pw->type != type)
					continue;
				math::Vec center = targetPortPos(pw);
				float d = center.minus(pos).norm();
				if (d < bestDist) {
					bestDist = d;
					best = pw;
				}
			}
		}
		if (best)
			result.push_back(best);
		return result;
	}

	void beginJackDrag(EPort* port) {
		if (!port || !rack)
			return;
		std::vector<PortWidget*> targets;
		for (PortWidget* pw : port->pws) {
			if (pw)
				targets.push_back(pw);
		}
		if (targets.empty())
			return;
		PortWidget* firstPw = targets.front();
		jackHistory = new history::ComplexAction;
		jackHistory->name = string::translate("PortWidget.history.moveCable");
		jackTarget = firstPw;
		jackOriginTargets = targets;
		jackOriginVpId = port->vpId;
		jackLinkTarget = NULL;
		jackMissingType = (firstPw->type == engine::Port::INPUT) ? engine::Port::OUTPUT : engine::Port::INPUT;
		int mods = APP->window->getMods();
		jackForceNew = (mods & RACK_MOD_MASK) == RACK_MOD_CTRL;
		NVGcolor color = rack->getNextCableColor();
		if (!jackForceNew) {
			for (PortWidget* pw : targets) {
				for (CableWidget* cw : rack->getCompleteCablesOnPort(pw)) {
					if (cw) {
						color = cw->color;
						break;
					}
				}
				break;
			}
		}
		CableWidget* cw = new CableWidget;
		cw->color = color;
		cw->getPort(firstPw->type) = firstPw;
		rack->addCable(cw);
		jackCable = cw;
		jackDragStarted = true;
		jackHoverPort = NULL;
		jackHoverGroup.clear();
	}

	void pushJackHistory() {
		if (!jackHistory)
			return;
		if (jackHistory->isEmpty()) {
			delete jackHistory;
		}
		else if (jackHistory->actions.size() == 1) {
			APP->history->push(jackHistory->actions[0]);
			jackHistory->actions.clear();
			delete jackHistory;
		}
		else {
			APP->history->push(jackHistory);
		}
		jackHistory = NULL;
	}

	void finishJackDrag() {
		if (!jackDragStarted) {
			jackDragStarted = false;
			draggingJack = 0;
			jackHoverPort = NULL;
			jackHoverGroup.clear();
			jackOriginTargets.clear();
			jackTarget = NULL;
			jackLinkTarget = NULL;
			jackOriginVpId = 0;
			return;
		}
		if (jackLinkTarget && jackOriginVpId > 0) {
			if (jackCable) {
				rack->removeCable(jackCable);
				delete jackCable;
				jackCable = NULL;
			}
			pushJackHistory();
			int64_t vpId = jackOriginVpId;
			int64_t moduleId = jackLinkTarget->module ? jackLinkTarget->module->id : 0;
			int portId = jackLinkTarget->portId;
			jackDragStarted = false;
			draggingJack = 0;
			jackTarget = NULL;
			jackHoverPort = NULL;
			jackHoverGroup.clear();
			jackOriginTargets.clear();
			jackLinkTarget = NULL;
			jackOriginVpId = 0;
			if (moduleId != 0)
				subpatch::addVirtualPortTargetAction(vpId, moduleId, portId);
			return;
		}
		NVGcolor color = jackCable ? jackCable->color : rack->getNextCableColor();
		std::vector<PortWidget*> fixedPorts = jackOriginTargets;
		std::vector<PortWidget*> destPorts = jackHoverGroup;
		struct Pair {
			PortWidget* out;
			PortWidget* in;
		};
		std::vector<Pair> pairs;
		if (jackMissingType == engine::Port::INPUT) {
			for (PortWidget* out : fixedPorts) {
				for (PortWidget* in : destPorts) {
					if (out && in && out->type == engine::Port::OUTPUT && in->type == engine::Port::INPUT && !rack->getCable(out, in))
						pairs.push_back({out, in});
				}
			}
		}
		else {
			for (PortWidget* out : destPorts) {
				for (PortWidget* in : fixedPorts) {
					if (out && in && out->type == engine::Port::OUTPUT && in->type == engine::Port::INPUT && !rack->getCable(out, in))
						pairs.push_back({out, in});
				}
			}
		}
		// Default drag moves existing connections; Ctrl drag adds new connections
		if (!pairs.empty() && !jackForceNew) {
			std::vector<CableWidget*> oldCables;
			for (PortWidget* pw : fixedPorts) {
				for (CableWidget* cw : rack->getCompleteCablesOnPort(pw)) {
					if (cw && cw != jackCable && std::find(oldCables.begin(), oldCables.end(), cw) == oldCables.end())
						oldCables.push_back(cw);
				}
			}
			for (CableWidget* cw : oldCables) {
				history::CableRemove* h = new history::CableRemove;
				h->setCable(cw);
				jackHistory->push(h);
				rack->removeCable(cw);
				delete cw;
			}
		}
		if (jackCable) {
			rack->removeCable(jackCable);
			delete jackCable;
			jackCable = NULL;
		}
		for (const Pair& pair : pairs)
			addCablePair(jackHistory, pair.out, pair.in, color);
		pushJackHistory();
		jackDragStarted = false;
		draggingJack = 0;
		jackTarget = NULL;
		jackHoverPort = NULL;
		jackHoverGroup.clear();
		jackOriginTargets.clear();
		jackLinkTarget = NULL;
		jackOriginVpId = 0;
	}

	void openFrameMenu(EFrame* frame) {
		if (!frame)
			return;
		subpatch::Manager& m = subpatch::get();
		int64_t id = frame->id;
		ui::Menu* menu = createMenu();
		menu->addChild(createMenuLabel(frame->name));

		menu->addChild(createMenuItem(string::translate("Subpatch.enter"), "", [id]() {
			subpatch::Manager& mm = subpatch::get();
			subpatch::navigateTo(mm, id, true);
			subpatchNotifyFocusChanged();
		}));
		bool collapsed = frame->collapsed;
		menu->addChild(createMenuItem(collapsed ? string::translate("Subpatch.expand") : string::translate("Subpatch.collapse"), "", [id, collapsed]() {
			subpatch::setSubpatchCollapsedAction(id, !collapsed);
		}));
		menu->addChild(createMenuItem(string::translate("Subpatch.rename"), "", [id]() {
			auto it = subpatch::get().subpatches.find(id);
			if (it == subpatch::get().subpatches.end())
				return;
			char* s = osdialog_prompt(OSDIALOG_INFO, string::translate("Subpatch.rename").c_str(), it->second.name.c_str());
			if (s) {
				subpatch::renameSubpatchAction(id, s);
				std::free(s);
			}
		}));
		menu->addChild(createSubmenuItem(string::translate("Subpatch.color"), "", [id](ui::Menu* submenu) {
			for (NVGcolor c : subpatch::colorPalette()) {
				submenu->addChild(createMenuItem("     ", color::toHexString(c), [id, c]() {
					subpatch::setSubpatchColorAction(id, c);
				}));
			}
		}));
		bool hasPanel = frame->hasPanel;
		menu->addChild(createSubmenuItem("Custom Panel", hasPanel ? frame->panelName : "", [id](ui::Menu* submenu) {
			json_t* listJ = scriptrepo::list();
			auto addScripts = [&](const char* key, const char* label) {
				json_t* arr = listJ ? json_object_get(listJ, key) : NULL;
				if (!arr || !json_is_array(arr) || json_array_size(arr) == 0)
					return;
				submenu->addChild(createMenuLabel(label));
				size_t n = json_array_size(arr);
				for (size_t i = 0; i < n; i++) {
					json_t* e = json_array_get(arr, i);
					if (!e || !json_is_object(e))
						continue;
					json_t* nameJ = json_object_get(e, "name");
					if (!nameJ || !json_is_string(nameJ))
						continue;
					std::string name = json_string_value(nameJ);
					submenu->addChild(createMenuItem(name, "", [id, name]() {
						doc::Document* doc = (APP && APP->scene) ? APP->scene->document : NULL;
						if (!doc)
							return;
						json_t* args = json_object();
						json_object_set_new(args, "id", json_integer(id));
						json_object_set_new(args, "script", json_string(name.c_str()));
						json_t* res = NULL;
						std::string err;
						doc->dispatchCall("subpatches.setPanel", args, true, &res, &err);
						json_decref(args);
						if (res)
							json_decref(res);
					}));
				}
			};
			addScripts("user", "User scripts");
			addScripts("examples", "Examples");
			if (listJ)
				json_decref(listJ);
		}));
		menu->addChild(createMenuItem(string::translate("Designer.menuOpen"), "", [id]() {
			panelDesignerOpen(false, id);
		}));
		if (hasPanel) {
			menu->addChild(createMenuItem("Remove Custom Panel", "", [id]() {
				doc::Document* doc = (APP && APP->scene) ? APP->scene->document : NULL;
				if (!doc)
					return;
				json_t* args = json_object();
				json_object_set_new(args, "id", json_integer(id));
				json_t* res = NULL;
				std::string err;
				doc->dispatchCall("subpatches.clearPanel", args, true, &res, &err);
				json_decref(args);
				if (res)
					json_decref(res);
			}));
			menu->addChild(createMenuItem("Reload Panels", "", []() {
				doc::Document* doc = (APP && APP->scene) ? APP->scene->document : NULL;
				if (!doc)
					return;
				json_t* args = json_object();
				json_t* res = NULL;
				std::string err;
				doc->dispatchCall("subpatches.reloadPanels", args, true, &res, &err);
				json_decref(args);
				if (res)
					json_decref(res);
			}));
		}
		menu->addChild(new ui::MenuSeparator);
		menu->addChild(createMenuItem(string::translate("RackWidget.copy"), "", [id]() {
			subpatch::Manager& mm = subpatch::get();
			mm.selectedSubpatches.clear();
			if (APP->scene && APP->scene->rack)
				APP->scene->rack->deselectAll();
			subpatch::selectSubpatch(mm, id, true);
			if (APP->scene && APP->scene->rack)
				APP->scene->rack->copyClipboardSelection();
		}));
		menu->addChild(createMenuItem(string::translate("RackWidget.duplicate"), "", [id]() {
			subpatch::Manager& mm = subpatch::get();
			mm.selectedSubpatches.clear();
			if (APP->scene && APP->scene->rack)
				APP->scene->rack->deselectAll();
			subpatch::selectSubpatch(mm, id, true);
			if (APP->scene && APP->scene->rack)
				APP->scene->rack->cloneSelectionAction(false);
		}));
		menu->addChild(new ui::MenuSeparator);
		menu->addChild(createMenuItem(string::translate("Subpatch.ungroup"), "", [id]() {
			subpatch::ungroupSubpatchAction(NULL, id);
		}));
		menu->addChild(createMenuItem(string::translate("RackWidget.delete"), "", [id]() {
			subpatch::deleteSubpatchAction(NULL, id);
		}));
	}

	void onButton(const ButtonEvent& e) override {
		if (!rack || !APP || !APP->scene)
			return;
		math::Vec pos = e.pos;
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
			if (EPort* port = findJack(pos)) {
				e.consume(this);
				int64_t vpId = port->vpId;
				ui::Menu* menu = createMenu();
				menu->addChild(createMenuLabel(port->name));
				std::string portName = port->name;
				menu->addChild(createMenuItem(string::translate("Subpatch.renamePort"), "", [vpId, portName]() {
					char* s = osdialog_prompt(OSDIALOG_INFO, string::translate("Subpatch.renamePort").c_str(), portName.c_str());
					if (s) {
						subpatch::renameVirtualPortAction(vpId, s);
						std::free(s);
					}
				}));
				menu->addChild(createMenuItem(string::translate("Subpatch.removePort"), "", [vpId]() {
					subpatch::removeVirtualPortAction(vpId);
				}));
				return;
			}
			if (EFrame* pf = findCustomPanelAt(pos)) {
				e.consume(this);
				panel::Manager* pm = panelManager();
				if (pm && pm->mousePress(pf->id, pos.minus(panelBodyRect(*pf).pos), GLFW_MOUSE_BUTTON_RIGHT, e.mods)) {
					pressedPanel = pf->id;
					draggingPanel = 0;
				}
				else {
					openFrameMenu(pf);
				}
				return;
			}
			if (EFrame* frame = findHeader(pos)) {
				e.consume(this);
				openFrameMenu(frame);
				return;
			}
			return;
		}
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			if (EPort* port = findJack(pos)) {
				e.consume(this);
				pressedJack = port->vpId;
				draggingJack = port->vpId;
				pressPos = pos;
				jackDragStarted = false;
				return;
			}
			if (EFrame* pf = findCustomPanelAt(pos)) {
				panel::Manager* pm = panelManager();
				if (pm && pm->mousePress(pf->id, pos.minus(panelBodyRect(*pf).pos), GLFW_MOUSE_BUTTON_LEFT, e.mods)) {
					e.consume(this);
					pressedPanel = pf->id;
					draggingPanel = 0;
					return;
				}
			}
			if (panel::Manager* pm = panelManager())
				pm->clearFocus();
			if (EFrame* frame = findHeader(pos)) {
				e.consume(this);
				subpatch::Manager& m = subpatch::get();
				if (frame->collapseRect.contains(pos)) {
					subpatch::setSubpatchCollapsedAction(frame->id, !frame->collapsed);
					return;
				}
				rack->deselectAll();
				m.selectedSubpatches.clear();
				subpatch::selectSubpatch(m, frame->id, true);
				pressedHeader = frame->id;
				pressPos = pos;
				double now = system::getTime();
				if (now - lastHeaderClickTime < 0.35 && lastHeaderClicked == frame->id) {
					subpatch::navigateTo(m, frame->id, true);
					subpatchNotifyFocusChanged();
					lastHeaderClickTime = -INFINITY;
					lastHeaderClicked = 0;
				}
				else {
					lastHeaderClickTime = now;
					lastHeaderClicked = frame->id;
				}
				return;
			}
		}
		if (e.action == GLFW_RELEASE && pressedPanel) {
			e.consume(this);
			return;
		}
		if (e.action == GLFW_RELEASE && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			if (pressedHeader || pressedJack) {
				e.consume(this);
				pressedHeader = 0;
				if (!jackDragStarted)
					pressedJack = 0;
			}
			else if (findJack(pos)) {
				e.consume(this);
			}
		}
	}

	void onDragHover(const DragHoverEvent& e) override {
		if (!rack)
			return;
		if (dynamic_cast<PortWidget*>(e.origin)) {
			if (EPort* port = findJack(e.pos, 14.f)) {
				dragHoverJackId = port->vpId;
				e.consume(this);
				return;
			}
		}
		dragHoverJackId = 0;
	}

	void onDragLeave(const DragLeaveEvent& e) override {
		dragHoverJackId = 0;
	}

	void onDragDrop(const DragDropEvent& e) override {
		if (!rack || !dynamic_cast<PortWidget*>(e.origin))
			return;
		int64_t vpId = dragHoverJackId;
		if (vpId == 0) {
			if (EPort* port = findJack(rack->getMousePos(), 14.f))
				vpId = port->vpId;
		}
		dragHoverJackId = 0;
		EPort* port = findJackByVpId(vpId);
		if (!port)
			return;
		engine::Port::Type targetType = port->isInput ? engine::Port::INPUT : engine::Port::OUTPUT;
		std::vector<PortWidget*> targets;
		for (PortWidget* pw : port->pws) {
			if (pw && pw->type == targetType)
				targets.push_back(pw);
		}
		if (targets.empty())
			return;
		PortWidget* origin = dynamic_cast<PortWidget*>(e.origin);
		subpatch::VirtualPort* vp = subpatch::findVirtualPortById(subpatch::get(), vpId);
		if (origin && origin->module && vp && origin->type == targetType) {
			subpatch::Manager& sm = subpatch::get();
			if (subpatch::isModuleInSubtree(sm, origin->module->id, vp->subpatchId) && !subpatch::virtualPortContains(*vp, origin->module->id, origin->portId)) {
				std::vector<CableWidget*> incomplete = rack->getIncompleteCables();
				for (CableWidget* cw : incomplete) {
					if (!cw)
						continue;
					rack->removeCable(cw);
					delete cw;
				}
				subpatch::addVirtualPortTargetAction(vpId, origin->module->id, origin->portId);
				return;
			}
		}
		std::vector<CableWidget*> incomplete = rack->getIncompleteCables();
		if (incomplete.empty())
			return;
		history::ComplexAction* action = new history::ComplexAction;
		action->name = string::translate("PortWidget.history.moveCable");
		for (CableWidget* cw : incomplete) {
			if (!cw)
				continue;
			NVGcolor color = cw->color;
			if (cw->outputPort && !cw->inputPort && targetType == engine::Port::INPUT) {
				for (PortWidget* in : targets)
					addCablePair(action, cw->outputPort, in, color);
			}
			else if (cw->inputPort && !cw->outputPort && targetType == engine::Port::OUTPUT) {
				for (PortWidget* out : targets)
					addCablePair(action, out, cw->inputPort, color);
			}
		}
		for (CableWidget* cw : incomplete) {
			if (!cw)
				continue;
			rack->removeCable(cw);
			delete cw;
		}
		if (!action->isEmpty()) {
			if (!pendingHistory)
				pendingHistory = action;
			else {
				for (history::Action* a : action->actions)
					pendingHistory->push(a);
				action->actions.clear();
				delete action;
			}
		}
		else {
			delete action;
		}
	}

	void onDragStart(const DragStartEvent& e) override {
		if (pressedPanel) {
			draggingPanel = pressedPanel;
			return;
		}
		if (e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (pressedJack) {
			draggingJack = pressedJack;
			jackDragStarted = false;
			return;
		}
		if (pressedHeader) {
			if (settings::lockModules)
				return;
			draggingHeader = pressedHeader;
			dragStartMouse = rack ? rack->getMousePos() : pressPos;
			dragStartPositions.clear();
			subpatch::Manager& m = subpatch::get();
			for (int64_t mid : subpatch::subtreeModules(m, pressedHeader)) {
				ModuleWidget* mw = rack->getModule(mid);
				if (mw)
					dragStartPositions[mw] = mw->box.pos;
			}
			headerMoved = false;
		}
	}

	void onDragMove(const DragMoveEvent& e) override {
		if (!rack || !APP || !APP->scene)
			return;
		math::Vec local = rack->getMousePos();
		if (draggingPanel) {
			EFrame* f = frameById(draggingPanel);
			panel::Manager* pm = panelManager();
			if (f && pm) {
				math::Vec plocal = local.minus(panelBodyRect(*f).pos);
				pm->mouseMove(draggingPanel, plocal, (APP && APP->window) ? APP->window->getMods() : 0, math::Vec(0.f, 0.f));
			}
			return;
		}
		if (draggingHeader) {
			math::Vec delta = local.minus(dragStartMouse);
			math::Vec snapped(
				std::round(delta.x / RACK_GRID_WIDTH) * RACK_GRID_WIDTH,
				std::round(delta.y / RACK_GRID_HEIGHT) * RACK_GRID_HEIGHT);
			if (!snapped.isZero() || headerMoved) {
				if (!snapped.isZero())
					headerMoved = true;
				for (auto& pair : dragStartPositions) {
					if (pair.first)
						pair.first->box.pos = pair.second.plus(snapped);
				}
				rack->updateExpanders();
				framesDirty = true;
			}
			return;
		}
		if (draggingJack) {
			if (!jackDragStarted) {
				if (local.minus(pressPos).norm() <= 4.f)
					return;
				EPort* port = findJackByVpId(draggingJack);
				if (!port)
					return;
				beginJackDrag(port);
			}
			if (jackDragStarted && jackCable) {
				subpatch::VirtualPort* vp = subpatch::findVirtualPortById(subpatch::get(), jackOriginVpId);
				PortWidget* link = vp ? findLinkTarget(local, *vp) : NULL;
				if (link) {
					jackLinkTarget = link;
					jackHoverGroup.clear();
					jackHoverPort = NULL;
					jackCable->hoveredOutputPort = NULL;
					jackCable->hoveredInputPort = NULL;
					jackCable->visible = false;
					return;
				}
				if (jackLinkTarget) {
					jackLinkTarget = NULL;
					jackCable->visible = true;
				}
				std::vector<PortWidget*> hovered = findPortTargets(local, jackMissingType, jackCable);
				if (samePortSet(hovered, jackOriginTargets))
					hovered.clear();
				jackHoverGroup = hovered;
				PortWidget* preview = hovered.empty() ? NULL : hovered.front();
				if (preview) {
					if (jackMissingType == engine::Port::OUTPUT)
						jackCable->hoveredOutputPort = preview;
					else
						jackCable->hoveredInputPort = preview;
				}
				else {
					jackCable->hoveredOutputPort = NULL;
					jackCable->hoveredInputPort = NULL;
				}
				jackHoverPort = preview;
			}
		}
	}

	void onDragEnd(const DragEndEvent& e) override {
		if (draggingPanel || pressedPanel) {
			if (rack && APP && APP->scene) {
				int64_t pid = draggingPanel ? draggingPanel : pressedPanel;
				EFrame* f = frameById(pid);
				panel::Manager* pm = panelManager();
				if (pm) {
					math::Vec local = rack->getMousePos();
					math::Vec plocal = f ? local.minus(panelBodyRect(*f).pos) : math::Vec(0.f, 0.f);
					pm->mouseRelease(pid, plocal, (APP && APP->window) ? APP->window->getMods() : 0);
				}
			}
			draggingPanel = 0;
			pressedPanel = 0;
			return;
		}
		if (e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		if (!rack || !APP || !APP->scene) {
			draggingHeader = 0;
			pressedHeader = 0;
			headerMoved = false;
			dragStartPositions.clear();
			draggingJack = 0;
			pressedJack = 0;
			pressedPanel = 0;
			draggingPanel = 0;
			return;
		}
		if (draggingJack) {
			finishJackDrag();
			pressedJack = 0;
			return;
		}
		if (draggingHeader) {
			if (headerMoved) {
				math::Vec local = rack->getMousePos();
				math::Vec delta = local.minus(dragStartMouse);
				math::Vec snapped(
					std::round(delta.x / RACK_GRID_WIDTH) * RACK_GRID_WIDTH,
					std::round(delta.y / RACK_GRID_HEIGHT) * RACK_GRID_HEIGHT);
				history::ComplexAction* complexAction = new history::ComplexAction;
				complexAction->name = string::translate("Subpatch.history.move");
				for (auto& pair : dragStartPositions) {
					if (!pair.first || !pair.first->module)
						continue;
					math::Vec newPos = pair.second.plus(snapped);
					if (newPos.equals(pair.first->box.pos))
						continue;
					history::ModuleMove* mm = new history::ModuleMove;
					mm->moduleId = pair.first->module->id;
					mm->oldPos = pair.second;
					mm->newPos = newPos;
					complexAction->push(mm);
				}
				if (!complexAction->isEmpty())
					APP->history->push(complexAction);
				else
					delete complexAction;
			}
			draggingHeader = 0;
			pressedHeader = 0;
			headerMoved = false;
			dragStartPositions.clear();
		}
	}
};


widget::Widget* createSubpatchOverlay(RackWidget* rack) {
	return new SubpatchOverlay(rack);
}


void focusSubpatchInRack(int64_t subpatchId) {
	if (!APP || !APP->scene || !APP->scene->rack || !APP->scene->rackScroll)
		return;
	RackWidget* rack = APP->scene->rack;
	RackScrollWidget* rs = APP->scene->rackScroll;
	if (subpatchId == 0) {
		rs->zoomToModules();
		return;
	}
	subpatch::Manager& m = subpatch::get();
	if (!m.subpatches.count(subpatchId))
		return;
	math::Rect bounds;
	bool any = false;
	for (int64_t mid : subpatch::subtreeModules(m, subpatchId)) {
		ModuleWidget* mw = rack->getModule(mid);
		if (!mw)
			continue;
		if (!any) {
			bounds = mw->box;
			any = true;
		}
		else {
			bounds = bounds.expand(mw->box);
		}
	}
	if (!any)
		return;
	bounds = bounds.grow(math::Vec(40.f, 60.f));
	rs->zoomToBound(bounds);
}


void subpatchNotifyFocusChanged() {
	if (getNodalViewMode() != 1)
		focusSubpatchInRack(subpatch::get().focus);
}


} // namespace app
} // namespace rack
