#include <app/SubpatchUI.hpp>
#include <app/Subpatch.hpp>
#include <app/Scene.hpp>
#include <app/NodalView.hpp>
#include <widget/OpaqueWidget.hpp>
#include <ui/Icon.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuSeparator.hpp>
#include <ui/Tooltip.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <helpers.hpp>
#include <color.hpp>
#include <context.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <window/Window.hpp>
#include <asset.hpp>

#include <cmath>
#include <vector>


namespace rack {
namespace app {


struct NavPalette {
	NVGcolor bg;
	NVGcolor border;
	NVGcolor text;
	NVGcolor muted;
	NVGcolor hover;
	NVGcolor accent;
	NVGcolor accentSoft;
};


static NavPalette navPalette() {
	NavPalette p;
	p.accent = nvgRGB(0x4f, 0x8c, 0xff);
	if (settings::uiTheme == "light") {
		p.bg = nvgRGB(0xff, 0xff, 0xff);
		p.border = nvgRGBAf(0.f, 0.f, 0.f, 0.14f);
		p.text = nvgRGB(0x1b, 0x1e, 0x24);
		p.muted = nvgRGB(0x6b, 0x72, 0x80);
		p.hover = nvgRGB(0xed, 0xf0, 0xf4);
		p.accentSoft = nvgRGBAf(0x4f / 255.f, 0x8c / 255.f, 1.f, 0.14f);
	}
	else if (settings::uiTheme == "hcdark") {
		p.bg = nvgRGB(0x0d, 0x0d, 0x0d);
		p.border = nvgRGBAf(1.f, 1.f, 1.f, 0.40f);
		p.text = nvgRGB(0xff, 0xff, 0xff);
		p.muted = nvgRGB(0xbb, 0xbb, 0xbb);
		p.hover = nvgRGB(0x22, 0x22, 0x22);
		p.accentSoft = nvgRGBAf(0x4f / 255.f, 0x8c / 255.f, 1.f, 0.30f);
	}
	else {
		p.bg = nvgRGB(0x1e, 0x22, 0x29);
		p.border = nvgRGBAf(1.f, 1.f, 1.f, 0.14f);
		p.text = nvgRGB(0xf0, 0xf2, 0xf5);
		p.muted = nvgRGB(0x96, 0x9e, 0xab);
		p.hover = nvgRGB(0x2c, 0x32, 0x3d);
		p.accentSoft = nvgRGBAf(0x4f / 255.f, 0x8c / 255.f, 1.f, 0.18f);
	}
	return p;
}


static NVGcontext* gNavFontVg = NULL;
static int gNavFontRegular = -1;
static int gNavFontSemiBold = -1;


static void ensureNavFonts(NVGcontext* vg) {
	if (!vg || !APP || !APP->window)
		return;
	if (vg == gNavFontVg && gNavFontRegular >= 0)
		return;
	gNavFontVg = vg;
	std::shared_ptr<window::Font> regular = APP->window->loadFont(asset::system("res/fonts/Inter-Regular.ttf"));
	std::shared_ptr<window::Font> semiBold = APP->window->loadFont(asset::system("res/fonts/Inter-SemiBold.ttf"));
	gNavFontRegular = regular ? regular->handle : -1;
	gNavFontSemiBold = semiBold ? semiBold->handle : -1;
	if (gNavFontSemiBold < 0)
		gNavFontSemiBold = gNavFontRegular;
}


static float navMeasure(NVGcontext* vg, const std::string& text, float size, bool bold) {
	if (text.empty())
		return 0.f;
	ensureNavFonts(vg);
	int font = bold ? gNavFontSemiBold : gNavFontRegular;
	if (font < 0)
		return 0.f;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	return nvgTextBounds(vg, 0.f, 0.f, text.c_str(), NULL, NULL);
}


static void navText(NVGcontext* vg, const std::string& text, float x, float y, float size, bool bold, NVGcolor color,
                    int align = NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE) {
	if (text.empty())
		return;
	ensureNavFonts(vg);
	int font = bold ? gNavFontSemiBold : gNavFontRegular;
	if (font < 0)
		return;
	nvgFontFaceId(vg, font);
	nvgFontSize(vg, size);
	nvgTextAlign(vg, align);
	nvgFillColor(vg, color);
	nvgText(vg, x, y, text.c_str(), NULL);
}


static NVGcolor navContrastText(NVGcolor bg) {
	float lum = 0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b;
	return lum > 0.64f ? nvgRGB(0x1b, 0x1e, 0x24) : nvgRGB(0xff, 0xff, 0xff);
}


struct NavItem {
	enum Type {
		BUTTON,
		SEGMENT,
		ELLIPSIS,
		SEPARATOR,
	};
	Type type = BUTTON;
	std::string icon;
	std::string label;
	int64_t id = 0;
	math::Rect rect;
	bool enabled = true;
	bool active = false;
	bool hasColor = false;
	NVGcolor color = color::WHITE;
	std::string tooltip;
	std::vector<int64_t> hiddenIds;
};


struct SubpatchNavBar : widget::OpaqueWidget {
	std::vector<NavItem> items;
	int hoverIndex = -1;
	ui::Tooltip* tooltip = NULL;
	uint64_t lastRevision = 0;
	uint64_t lastFocus = 0;

	SubpatchNavBar() {
		box.size = math::Vec(100.f, 38.f);
	}

	~SubpatchNavBar() {
		hideTooltip();
	}

	void hideTooltip() {
		if (tooltip) {
			tooltip->requestDelete();
			tooltip = NULL;
		}
	}

	void updateLayout(NVGcontext* vg) {
		items.clear();
		subpatch::Manager& m = subpatch::get();
		if (!vg)
			return;
		const float h = 38.f;
		const float btn = 28.f;
		float x = 8.f;

		auto addButton = [&](const std::string& icon, const std::string& tip, bool enabled) {
			NavItem item;
			item.type = NavItem::BUTTON;
			item.icon = icon;
			item.tooltip = tip;
			item.enabled = enabled;
			item.rect = math::Rect(x, 5.f, btn, btn);
			items.push_back(item);
			x += btn + 2.f;
		};

		addButton("house", string::translate("Subpatch.overview"), true);
		addButton("arrow-left", string::translate("Subpatch.back"), !m.backStack.empty());
		addButton("arrow-right", string::translate("Subpatch.forward"), !m.forwardStack.empty());
		addButton("arrow-up", string::translate("Subpatch.up"), m.focus != 0);

		NavItem sep;
		sep.type = NavItem::SEPARATOR;
		sep.rect = math::Rect(x + 3.f, 8.f, 1.f, h - 16.f);
		items.push_back(sep);
		x += 11.f;

		struct Crumb {
			int64_t id;
			std::string name;
			bool hasColor;
			NVGcolor color;
		};
		std::vector<Crumb> crumbs;
		crumbs.push_back({0, string::translate("Subpatch.root"), false, color::WHITE});
		for (int64_t id : subpatch::pathToRoot(m, m.focus)) {
			auto it = m.subpatches.find(id);
			if (it != m.subpatches.end())
				crumbs.push_back({id, it->second.name, true, it->second.color});
		}

		auto crumbWidth = [&](const Crumb& c, bool active) {
			float w = navMeasure(vg, c.name, active ? 13.f : 12.5f, active) + 20.f;
			if (c.hasColor)
				w += 14.f;
			return w;
		};

		// Collapse middle crumbs when the path is too long
		const float maxPathWidth = 560.f;
		auto totalWidth = [&](const std::vector<Crumb>& c) {
			float w = 0.f;
			for (size_t i = 0; i < c.size(); i++) {
				w += crumbWidth(c[i], c[i].id == m.focus);
				if (i > 0)
					w += 18.f;
			}
			return w;
		};
		std::vector<int64_t> hidden;
		if (crumbs.size() > 4 && totalWidth(crumbs) > maxPathWidth) {
			while (crumbs.size() > 3 && totalWidth(crumbs) > maxPathWidth) {
				hidden.push_back(crumbs[1].id);
				crumbs.erase(crumbs.begin() + 1);
			}
		}

		for (size_t i = 0; i < crumbs.size(); i++) {
			if (i > 0) {
				NavItem chev;
				chev.type = NavItem::SEPARATOR;
				chev.icon = "chevron-right";
				chev.rect = math::Rect(x + 2.f, 11.f, 14.f, 16.f);
				items.push_back(chev);
				x += 18.f;
			}
			if (i == 1 && !hidden.empty()) {
				NavItem ell;
				ell.type = NavItem::ELLIPSIS;
				ell.label = "…";
				ell.hiddenIds = hidden;
				ell.rect = math::Rect(x, 6.f, 28.f, 26.f);
				items.push_back(ell);
				x += 28.f;
				NavItem chev;
				chev.type = NavItem::SEPARATOR;
				chev.icon = "chevron-right";
				chev.rect = math::Rect(x + 2.f, 11.f, 14.f, 16.f);
				items.push_back(chev);
				x += 18.f;
			}
			const Crumb& c = crumbs[i];
			bool active = (c.id == m.focus);
			NavItem item;
			item.type = NavItem::SEGMENT;
			item.id = c.id;
			item.label = c.name;
			item.active = active;
			item.hasColor = c.hasColor;
			item.color = c.color;
			item.rect = math::Rect(x, 6.f, crumbWidth(c, active), 26.f);
			items.push_back(item);
			x += item.rect.size.x;
		}
		box.size = math::Vec(x + 8.f, h);
	}

	void step() override {
		subpatch::Manager& m = subpatch::get();
		NVGcontext* vg = (APP && APP->window) ? APP->window->vg : NULL;
		if (m.revision != lastRevision || m.focus != lastFocus || items.empty()) {
			lastRevision = m.revision;
			lastFocus = m.focus;
			updateLayout(vg);
		}
		math::Vec mouse = APP->scene ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);
		int newHover = -1;
		if (box.contains(mouse)) {
			for (int i = 0; i < (int) items.size(); i++) {
				if (items[i].type != NavItem::SEPARATOR && items[i].rect.contains(mouse)) {
					newHover = i;
					break;
				}
			}
		}
		if (newHover != hoverIndex) {
			hoverIndex = newHover;
			hideTooltip();
			if (hoverIndex >= 0 && !items[hoverIndex].tooltip.empty()) {
				tooltip = new ui::Tooltip;
				tooltip->text = items[hoverIndex].tooltip;
				APP->scene->addChild(tooltip);
			}
		}
		OpaqueWidget::step();
	}

	void draw(const DrawArgs& args) override {
		const NavPalette p = navPalette();
		NVGcontext* vg = args.vg;
		updateLayout(vg);
		subpatch::Manager& m = subpatch::get();

		// Soft shadow
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 0.f, 2.f, box.size.x, box.size.y, 12.f);
		nvgFillColor(vg, nvgRGBAf(0.f, 0.f, 0.f, 0.22f));
		nvgFill(vg);

		// Bar background
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 0.f, 0.f, box.size.x, box.size.y, 12.f);
		nvgFillColor(vg, p.bg);
		nvgFill(vg);
		nvgStrokeWidth(vg, 1.f);
		nvgStrokeColor(vg, p.border);
		nvgStroke(vg);

		// Focus color accent stripe
		if (m.focus != 0) {
			auto fit = m.subpatches.find(m.focus);
			if (fit != m.subpatches.end()) {
				nvgBeginPath(vg);
				nvgRoundedRect(vg, 4.f, 9.f, 3.f, box.size.y - 18.f, 1.5f);
				nvgFillColor(vg, fit->second.color);
				nvgFill(vg);
			}
		}

		for (int i = 0; i < (int) items.size(); i++) {
			const NavItem& item = items[i];
			bool hover = (i == hoverIndex);
			if (item.type == NavItem::SEPARATOR) {
				if (!item.icon.empty()) {
					ui::drawIcon(vg, item.icon, math::Vec(item.rect.pos.x + 2.f, item.rect.pos.y + 2.f), 12.f, color::alpha(p.muted, 0.75f));
				}
				else {
					nvgBeginPath(vg);
					nvgRect(vg, item.rect.pos.x, item.rect.pos.y, item.rect.size.x, item.rect.size.y);
					nvgFillColor(vg, p.border);
					nvgFill(vg);
				}
				continue;
			}
			if (item.type == NavItem::BUTTON) {
				if (hover && item.enabled) {
					nvgBeginPath(vg);
					nvgRoundedRect(vg, item.rect.pos.x, item.rect.pos.y, item.rect.size.x, item.rect.size.y, 7.f);
					nvgFillColor(vg, p.hover);
					nvgFill(vg);
				}
				NVGcolor c = item.enabled ? p.text : color::alpha(p.muted, 0.30f);
				ui::drawIcon(vg, item.icon, math::Vec(item.rect.pos.x + 6.f, item.rect.pos.y + 6.f), 16.f, c);
			}
			else if (item.type == NavItem::ELLIPSIS) {
				if (hover) {
					nvgBeginPath(vg);
					nvgRoundedRect(vg, item.rect.pos.x, item.rect.pos.y, item.rect.size.x, item.rect.size.y, 7.f);
					nvgFillColor(vg, p.hover);
					nvgFill(vg);
				}
				navText(vg, item.label, item.rect.pos.x + item.rect.size.x * 0.5f, item.rect.pos.y + item.rect.size.y * 0.5f, 13.f, true, p.text, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			}
			else if (item.type == NavItem::SEGMENT) {
				math::Rect r = item.rect;
				if (item.active) {
					NVGcolor bg = item.hasColor ? item.color : p.accent;
					nvgBeginPath(vg);
					nvgRoundedRect(vg, RECT_ARGS(r), 7.f);
					nvgFillColor(vg, bg);
					nvgFill(vg);
					NVGcolor fg = navContrastText(bg);
					float textX = r.pos.x + 10.f;
					if (item.hasColor) {
						nvgBeginPath(vg);
						nvgCircle(vg, r.pos.x + 14.f, r.pos.y + r.size.y * 0.5f, 4.f);
						nvgFillColor(vg, color::alpha(fg, 0.9f));
						nvgFill(vg);
						textX = r.pos.x + 24.f;
					}
					navText(vg, item.label, textX, r.pos.y + r.size.y * 0.5f, 13.f, true, fg);
				}
				else {
					if (hover) {
						nvgBeginPath(vg);
						nvgRoundedRect(vg, RECT_ARGS(r), 7.f);
						nvgFillColor(vg, p.hover);
						nvgFill(vg);
					}
					float textX = r.pos.x + 10.f;
					if (item.hasColor) {
						nvgBeginPath(vg);
						nvgCircle(vg, r.pos.x + 14.f, r.pos.y + r.size.y * 0.5f, 4.f);
						nvgFillColor(vg, item.color);
						nvgFill(vg);
						textX = r.pos.x + 24.f;
					}
					navText(vg, item.label, textX, r.pos.y + r.size.y * 0.5f, 12.5f, false, hover ? p.text : color::alpha(p.text, 0.78f));
				}
			}
		}
	}

	void onButton(const ButtonEvent& e) override {
		if (e.button != GLFW_MOUSE_BUTTON_LEFT || e.action != GLFW_PRESS)
			return;
		subpatch::Manager& m = subpatch::get();
		for (int i = 0; i < (int) items.size(); i++) {
			const NavItem& item = items[i];
			if (!item.rect.contains(e.pos))
				continue;
			e.consume(this);
			if (item.type == NavItem::BUTTON) {
				if (!item.enabled)
					return;
				if (item.icon == "house") {
					subpatch::navigateTo(m, 0, true);
				}
				else if (item.icon == "arrow-left") {
					subpatch::navigateBack(m);
				}
				else if (item.icon == "arrow-right") {
					subpatch::navigateForward(m);
				}
				else if (item.icon == "arrow-up") {
					subpatch::navigateUp(m);
				}
				subpatchNotifyFocusChanged();
			}
			else if (item.type == NavItem::SEGMENT) {
				if (item.id != m.focus) {
					subpatch::navigateTo(m, item.id, true);
					subpatchNotifyFocusChanged();
				}
			}
			else if (item.type == NavItem::ELLIPSIS) {
				ui::Menu* menu = createMenu();
				for (int64_t id : item.hiddenIds) {
					auto it = m.subpatches.find(id);
					if (it == m.subpatches.end())
						continue;
					std::string name = it->second.name;
					menu->addChild(createMenuItem(name, "", [id]() {
						subpatch::Manager& mm = subpatch::get();
						subpatch::navigateTo(mm, id, true);
						subpatchNotifyFocusChanged();
					}));
				}
			}
			return;
		}
	}

	void onLeave(const LeaveEvent& e) override {
		hoverIndex = -1;
		hideTooltip();
		OpaqueWidget::onLeave(e);
	}

	void onHide(const HideEvent& e) override {
		hideTooltip();
		OpaqueWidget::onHide(e);
	}
};


void appendVirtualPortMenu(ui::Menu* menu, int64_t subpatchId, int64_t moduleId, int portId, bool isInput) {
	if (subpatchId == 0)
		return;
	subpatch::Manager& sm = subpatch::get();
	subpatch::VirtualPort* existing = subpatch::findVirtualPort(sm, subpatchId, moduleId, portId, isInput);
	if (existing) {
		int64_t vpId = existing->id;
		std::string name = existing->name;
		menu->addChild(createMenuItem(string::f(string::translate("Subpatch.removeFromPort"), name.c_str()), "", [vpId, moduleId, portId]() {
			subpatch::removeVirtualPortTargetAction(vpId, moduleId, portId);
		}));
		return;
	}
	menu->addChild(createSubmenuItem(string::translate("Subpatch.exposePort"), "", [subpatchId, moduleId, portId, isInput](ui::Menu* submenu) {
		submenu->addChild(createMenuItem(string::translate("Subpatch.newVirtualPort"), "", [subpatchId, moduleId, portId, isInput]() {
			subpatch::addVirtualPortAction(subpatchId, moduleId, portId, isInput);
		}));
		subpatch::Manager& m = subpatch::get();
		std::vector<const subpatch::VirtualPort*> vps = subpatch::virtualPortsFor(m, subpatchId, isInput);
		for (const subpatch::VirtualPort* vp : vps) {
			if (subpatch::virtualPortContains(*vp, moduleId, portId))
				continue;
			int64_t vpId = vp->id;
			std::string name = vp->name;
			submenu->addChild(createMenuItem(name, "", [vpId, moduleId, portId]() {
				subpatch::addVirtualPortTargetAction(vpId, moduleId, portId);
			}));
		}
	}));
}


widget::Widget* createSubpatchNavBar() {
	return new SubpatchNavBar;
}


} // namespace app
} // namespace rack
