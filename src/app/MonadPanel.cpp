#include <app/MonadPanel.hpp>
#include <app/MonadActions.hpp>
#include "MonadPanelModel.hpp"
#include <app/ModuleWidget.hpp>
#include <app/RackScrollWidget.hpp>
#include <app/RackWidget.hpp>
#include <app/Scene.hpp>
#include <app/Theme.hpp>
#include <ui/Icon.hpp>
#include <ui/Style.hpp>
#include <ui/TextField.hpp>
#include <widget/OpaqueWidget.hpp>
#include <context.hpp>
#include <engine/Engine.hpp>
#include <engine/ParamQuantity.hpp>
#include <history.hpp>
#include <plugin/Model.hpp>
#include <plugin/Plugin.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <system.hpp>
#include <window/Window.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <vector>


namespace rack {
namespace app {


////////////////////
// Helpers
////////////////////


static std::string lowerCopy(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
		return (char) std::tolower(c);
	});
	return s;
}


static std::string trimCopy(const std::string& s) {
	size_t first = s.find_first_not_of(" \t\r\n");
	if (first == std::string::npos)
		return "";
	size_t last = s.find_last_not_of(" \t\r\n");
	return s.substr(first, last - first + 1);
}


static NVGcolor monadGroupColor(const std::string& id) {
	static const NVGcolor colors[] = {
		nvgRGB(0x2f, 0xb3, 0xa3),
		nvgRGB(0xe0, 0xa2, 0x3a),
		nvgRGB(0x9a, 0x7a, 0xd6),
		nvgRGB(0x4c, 0x8f, 0xd9),
		nvgRGB(0xd9, 0x6b, 0x8a),
		nvgRGB(0x62, 0xb8, 0x5a),
		nvgRGB(0xe0, 0x7b, 0x39),
		nvgRGB(0x4b, 0xb7, 0xd6),
	};
	uint32_t h = 2166136261u;
	for (unsigned char c : id) {
		h ^= c;
		h *= 16777619u;
	}
	return colors[h % (sizeof(colors) / sizeof(colors[0]))];
}


static NVGcolor contrastTextColor(NVGcolor bg) {
	float l = 0.299f * bg.r + 0.587f * bg.g + 0.114f * bg.b;
	return l > 0.62f ? nvgRGB(20, 20, 20) : nvgRGB(255, 255, 255);
}


static NVGcolor warningColor(const theme::Palette& p) {
	bool light = settings::uiTheme == "light";
	return light ? nvgRGB(0x9a, 0x5b, 0x00) : nvgRGB(0xf0, 0xa8, 0x3a);
}


static void drawRoundRect(NVGcontext* vg, float x, float y, float w, float h, float radius, NVGcolor fill) {
	nvgBeginPath(vg);
	nvgRoundedRect(vg, x, y, std::max(0.f, w), std::max(0.f, h), radius);
	nvgFillColor(vg, fill);
	nvgFill(vg);
}


static void drawRoundRect(NVGcontext* vg, float x, float y, float w, float h, float radius, NVGcolor fill, NVGcolor stroke, float strokeWidth = 1.f) {
	nvgBeginPath(vg);
	nvgRoundedRect(vg, x, y, std::max(0.f, w), std::max(0.f, h), radius);
	nvgFillColor(vg, fill);
	nvgFill(vg);
	if (strokeWidth > 0.f) {
		nvgStrokeWidth(vg, strokeWidth);
		nvgStrokeColor(vg, stroke);
		nvgStroke(vg);
	}
}


static void drawLine(NVGcontext* vg, float x1, float y1, float x2, float y2, NVGcolor color) {
	nvgBeginPath(vg);
	nvgMoveTo(vg, x1, y1);
	nvgLineTo(vg, x2, y2);
	nvgStrokeWidth(vg, 1.f);
	nvgStrokeColor(vg, color);
	nvgStroke(vg);
}


enum class ButtonStyle {
	Primary,
	Secondary,
	Active,
	Ghost,
	Danger,
};


static float buttonTextWidth(NVGcontext* vg, const std::string& label, const std::string& icon) {
	float w = ui::style::measureText(vg, label, 11.5f, ui::style::FONT_MEDIUM);
	if (!icon.empty())
		w += 15.f + 5.f;
	return w;
}


static void drawPanelButton(NVGcontext* vg, const math::Rect& r, const std::string& label, const std::string& icon,
                            ButtonStyle style, bool hover, bool enabled, const theme::Palette& p) {
	NVGcolor bg = p.controlBg;
	NVGcolor border = p.border;
	NVGcolor fg = p.text;
	if (!enabled) {
		bg = color::alpha(p.controlBg, 0.45f);
		border = color::alpha(p.border, 0.5f);
		fg = color::alpha(p.muted, 0.55f);
	}
	else if (style == ButtonStyle::Primary) {
		bg = hover ? color::lerp(p.accent, p.text, 0.14f) : p.accent;
		border = p.accent;
		fg = p.accentText;
	}
	else if (style == ButtonStyle::Active) {
		bg = p.accentSoft;
		border = color::alpha(p.accent, 0.55f);
		fg = p.text;
	}
	else if (style == ButtonStyle::Danger) {
		bg = hover ? color::alpha(p.danger, 0.16f) : color::alpha(p.danger, 0.f);
		border = color::alpha(p.danger, hover ? 0.5f : 0.25f);
		fg = p.danger;
	}
	else if (style == ButtonStyle::Ghost) {
		bg = hover ? color::alpha(p.text, 0.10f) : color::alpha(p.text, 0.f);
		border = color::alpha(p.text, 0.f);
		fg = hover ? p.text : p.muted;
	}
	else {
		bg = hover ? p.controlHover : p.controlBg;
		border = hover ? color::alpha(p.muted, 0.85f) : p.border;
	}
	drawRoundRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, std::max(0.f, r.size.x - 1.f), std::max(0.f, r.size.y - 1.f), 5.f, bg, border);
	float textW = ui::style::measureText(vg, label, 11.5f, ui::style::FONT_MEDIUM);
	float iconW = icon.empty() ? 0.f : 14.f;
	float gap = icon.empty() ? 0.f : 5.f;
	float totalW = iconW + gap + textW;
	float x = r.pos.x + std::max(5.f, (r.size.x - totalW) * 0.5f);
	float cy = r.pos.y + r.size.y * 0.5f;
	if (!icon.empty()) {
		ui::drawIcon(vg, icon, math::Vec(x, cy - 7.f), 14.f, fg);
		x += iconW + gap;
	}
	if (!label.empty())
		ui::style::drawText(vg, ui::style::ellipsize(vg, label, 11.5f, ui::style::FONT_MEDIUM, std::max(0.f, r.pos.x + r.size.x - 5.f - x)),
			x, cy, 11.5f, ui::style::FONT_MEDIUM, fg);
}


static void drawCheckbox(NVGcontext* vg, const math::Rect& r, bool checked, const theme::Palette& p) {
	NVGcolor bg = checked ? p.accent : color::alpha(p.controlBg, 0.7f);
	NVGcolor border = checked ? p.accent : color::alpha(p.muted, 0.8f);
	drawRoundRect(vg, r.pos.x + 0.5f, r.pos.y + 0.5f, r.size.x - 1.f, r.size.y - 1.f, 3.5f, bg, border);
	if (checked)
		ui::drawIcon(vg, "check", math::Vec(r.pos.x + (r.size.x - 12.f) * 0.5f, r.pos.y + (r.size.y - 12.f) * 0.5f), 12.f, p.accentText);
}


/** Flat text field styled like the docked panels. */
struct MonadTextField : ui::TextField {
	std::function<void()> onChanged;
	/** Return true when the special key was handled. */
	std::function<bool(const SelectKeyEvent&)> onSpecialKey;
	float fontSize = 12.f;

	MonadTextField() {
		box.size.y = 30.f;
	}

	int getTextPosition(math::Vec mousePos) override {
		if (!APP || !APP->window)
			return 0;
		NVGcontext* vg = APP->window->vg;
		float visibleW = std::max(0.f, box.size.x - 20.f);
		int cursorDisplay = (int) math::clamp((float) cursor, 0.f, (float) text.size());
		float cursorX = ui::style::measureText(vg, text.substr(0, cursorDisplay), fontSize, ui::style::FONT_MEDIUM);
		float shift = std::max(0.f, cursorX - visibleW);
		float x = mousePos.x - 10.f + shift;
		int bestPos = 0;
		float bestDist = std::fabs(x);
		size_t bytePos = 0;
		while (bytePos < text.size()) {
			size_t next = string::UTF8NextCodepoint(text, bytePos);
			if (next <= bytePos)
				break;
			float w = ui::style::measureText(vg, text.substr(0, std::min(next, text.size())), fontSize, ui::style::FONT_MEDIUM);
			float dist = std::fabs(x - w);
			if (dist < bestDist) {
				bestDist = dist;
				bestPos = (int) next;
			}
			bytePos = next;
		}
		return bestPos;
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette p = theme::palette();
		NVGcontext* vg = args.vg;
		bool selected = APP && APP->event && APP->event->selectedWidget == this;
		bool hover = APP && APP->event && APP->event->hoveredWidget == this;
		NVGcolor border = selected ? p.accent : (hover ? color::alpha(p.muted, 0.85f) : p.border);
		drawRoundRect(vg, 0.5f, 0.5f, std::max(0.f, box.size.x - 1.f), std::max(0.f, box.size.y - 1.f), 5.f,
			p.controlBg, border, selected ? 1.4f : 1.f);
		float innerX = 10.f;
		float visibleW = std::max(0.f, box.size.x - 20.f);
		float textY = box.size.y * 0.5f;
		int cursorDisplay = (int) math::clamp((float) cursor, 0.f, (float) text.size());
		int begin = (int) math::clamp((float) std::min(cursor, selection), 0.f, (float) text.size());
		int end = (int) math::clamp((float) std::max(cursor, selection), 0.f, (float) text.size());
		float cursorX = ui::style::measureText(vg, text.substr(0, cursorDisplay), fontSize, ui::style::FONT_MEDIUM);
		float shift = std::max(0.f, cursorX - visibleW);
		nvgSave(vg);
		nvgScissor(vg, 2.f, 1.f, std::max(0.f, box.size.x - 4.f), std::max(0.f, box.size.y - 2.f));
		if (text.empty()) {
			ui::style::drawText(vg, ui::style::ellipsize(vg, placeholder, fontSize, ui::style::FONT_REGULAR, visibleW),
				innerX, textY, fontSize, ui::style::FONT_REGULAR, color::alpha(p.muted, 0.85f));
		}
		else {
			if (end > begin) {
				float sx0 = innerX + ui::style::measureText(vg, text.substr(0, begin), fontSize, ui::style::FONT_MEDIUM) - shift;
				float sx1 = innerX + ui::style::measureText(vg, text.substr(0, end), fontSize, ui::style::FONT_MEDIUM) - shift;
				drawRoundRect(vg, sx0, 5.f, std::max(1.f, sx1 - sx0), box.size.y - 10.f, 2.f, color::alpha(p.accent, 0.30f));
			}
			int font = ui::style::fontId(vg, ui::style::FONT_MEDIUM);
			if (font >= 0) {
				nvgFontFaceId(vg, font);
				nvgFontSize(vg, fontSize);
				nvgTextAlign(vg, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
				nvgFillColor(vg, p.text);
				nvgText(vg, innerX - shift, textY, text.c_str(), NULL);
			}
			if (selected) {
				double t = std::fmod(system::getTime(), 1.0);
				if (t < 0.55) {
					float cx = innerX + cursorX - shift;
					drawRoundRect(vg, cx, 6.f, 1.5f, box.size.y - 12.f, 0.f, p.accent);
				}
			}
		}
		nvgRestore(vg);
	}

	void onChange(const ChangeEvent& e) override {
		ui::TextField::onChange(e);
		if (onChanged)
			onChanged();
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			if (onSpecialKey && onSpecialKey(e)) {
				e.consume(this);
				return;
			}
		}
		ui::TextField::onSelectKey(e);
	}
};


struct MonadPanelResizeHandle : widget::OpaqueWidget {
	void draw(const DrawArgs& args) override {
		const theme::Palette p = theme::palette();
		bool active = APP && APP->event && (APP->event->getHoveredWidget() == this || APP->event->getDraggedWidget() == this);
		drawLine(args.vg, 0.5f, 0.f, 0.5f, box.size.y, p.separator);
		NVGcolor handle = active ? p.accent : color::alpha(p.muted, 0.35f);
		drawRoundRect(args.vg, box.size.x * 0.5f - 1.5f, box.size.y * 0.5f - 24.f, 3.f, 48.f, 1.5f, handle);
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			e.consume(this);
			return;
		}
		OpaqueWidget::onButton(e);
	}

	void onDragStart(const DragStartEvent& e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT)
			e.consume(this);
	}

	void onDragMove(const DragMoveEvent& e) override {
		if (e.button != GLFW_MOUSE_BUTTON_LEFT)
			return;
		float delta = e.mouseDelta.x / getAbsoluteZoom();
		float maxW = 680.f;
		float minW = 380.f;
		if (APP && APP->scene) {
			float sceneWidth = APP->scene->box.size.x;
			float available = sceneWidth;
			if (settings::browserPinned && APP->scene->browser && APP->scene->browser->isVisible())
				available = std::max(1.f, available - APP->scene->browser->box.size.x);
			maxW = monadPanelSidebarWidth(sceneWidth, available);
			minW = std::min(minW, maxW);
		}
		settings::monadPanelWidth = math::clamp(settings::monadPanelWidth - delta, minW, maxW);
		e.consume(this);
	}

	void onDragEnd(const DragEndEvent& e) override {
		if (e.button == GLFW_MOUSE_BUTTON_LEFT) {
			settings::save();
			e.consume(this);
		}
	}

	void onDoubleClick(const DoubleClickEvent& e) override {
		settings::monadPanelWidth = 500.f;
		settings::save();
		e.consume(this);
	}
};


////////////////////
// Panel widget
////////////////////


enum class HitKind {
	None,
	Close,
	Create,
	GroupSelect,
	MemberLocate,
	MemberRemove,
	ToggleChooser,
	AddCandidate,
	ConfirmMove,
	CancelMove,
	ToggleSync,
	Dissolve,
	RenameStart,
	Filter,
	ParamToggle,
	ParamExpand,
	ChooserClose,
};


struct Hit {
	math::Rect r;
	HitKind kind = HitKind::None;
	std::string sarg;
	int64_t iarg = 0;
	int iarg2 = 0;
	int focusId = -1;
	bool focusable = false;
	int area = 0;
};


struct MemberChipLayout {
	math::Rect chip;
	math::Rect remove;
	int64_t moduleId = -1;
	bool leader = false;
	std::string label;
};


struct PanelLayout {
	float headerH = 44.f;
	math::Rect header;
	math::Rect newBtn;
	math::Rect search;
	math::Rect hint;
	math::Rect body;
	math::Rect list;
	math::Rect detail;
	math::Rect title;
	math::Rect renameBtn;
	math::Rect renameField;
	math::Rect subtitle;
	math::Rect meta;
	math::Rect membersLabel;
	std::vector<MemberChipLayout> chips;
	math::Rect addMemberBtn;
	math::Rect singleHint;
	math::Rect syncRow;
	math::Rect dissolveBtn;
	math::Rect referenceNote;
	math::Rect chooserClip;
	math::Rect paramArea;
	math::Rect paramsTitle;
	math::Rect paramSearch;
	math::Rect tableHeader;
	math::Rect tableClip;
	math::Rect tableNote;
	math::Rect filterRects[4];
	int filterCount = 0;
	bool hasGroups = false;
	bool chooserOpen = false;
};


struct PanelMemberValue {
	int64_t moduleId = -1;
	std::string label;
	std::string display;
	float value = 0.f;
	bool leader = false;
};


struct PanelParam {
	int paramId = -1;
	std::string label;
	std::string leaderDisplay;
	float leaderValue = 0.f;
	bool shared = false;
	bool allEqual = true;
	int distinctCount = 1;
	std::string otherDisplay;
	std::vector<PanelMemberValue> values;
};


struct PanelMember {
	int64_t moduleId = -1;
	std::string label;
	bool leader = false;
};


struct PanelCandidate {
	int64_t moduleId = -1;
	std::string label;
	std::string right;
	std::string sourceGroupId;
	std::string sourceGroupName;
	math::Vec pos;
};


struct PanelGroup {
	std::string id;
	std::string name;
	std::string brand;
	std::string pluginName;
	std::string modelName;
	std::string fullName;
	plugin::Model* model = NULL;
	int memberCount = 0;
	int sharedCount = 0;
	int paramCount = 0;
	int64_t leaderId = -1;
	bool syncOutputs = false;
	std::vector<int64_t> memberIds;
	std::vector<PanelMember> members;
	std::vector<PanelParam> params;
};


struct MonadPanel : widget::OpaqueWidget {
	MonadTextField* searchField = NULL;
	MonadTextField* paramSearchField = NULL;
	MonadTextField* renameField = NULL;
	MonadPanelResizeHandle* resizeHandle = NULL;

	std::vector<PanelGroup> groups;
	std::vector<PanelCandidate> candidates;
	std::string selectedGroupId;
	std::string searchText;
	std::string paramSearchText;

	monadpanel::ParamFilter paramFilter = monadpanel::FILTER_ALL;
	int expandedParamId = -1;
	int expandedGroupParamId = -1;

	bool chooserOpen = false;
	int64_t confirmMoveModuleId = -1;
	float groupScroll = 0.f;
	float chooserScroll = 0.f;
	float detailScroll = 0.f;
	float groupScrollMax = 0.f;
	float chooserScrollMax = 0.f;
	float detailScrollMax = 0.f;

	std::string renameGroupId;

	std::vector<Hit> hits;
	int focusCount = 0;
	int focusIndex = 0;
	bool focusActive = false;
	bool ensureFocusVisible = false;
	double lastSnapshot = -1e9;
	bool snapshotDirty = true;

	std::string hoveredGroupId;
	int64_t hoveredModuleId = -1;
	math::Vec lastClickPos;
	bool hasLastClick = false;

	PanelLayout layout;

	MonadPanel() {
		searchField = new MonadTextField;
		searchField->placeholder = string::translate("Monad.searchGroups");
		searchField->onChanged = [this]() {
			searchText = searchField->getText();
			groupScroll = 0.f;
			ensureFocusVisible = false;
		};
		searchField->onSpecialKey = [this](const SelectKeyEvent& e) -> bool {
			if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
				handleEscape();
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_TAB, 0)) {
				focusFromField(false);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_TAB, GLFW_MOD_SHIFT)) {
				focusFromField(true);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_DOWN)) {
				focusFromField(false);
				return true;
			}
			return false;
		};
		addChild(searchField);

		paramSearchField = new MonadTextField;
		paramSearchField->placeholder = string::translate("Monad.searchParams");
		paramSearchField->box.size.y = 28.f;
		paramSearchField->fontSize = 11.5f;
		paramSearchField->onChanged = [this]() {
			paramSearchText = paramSearchField->getText();
			detailScroll = 0.f;
			ensureFocusVisible = false;
		};
		paramSearchField->onSpecialKey = [this](const SelectKeyEvent& e) -> bool {
			if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
				if (!paramSearchText.empty()) {
					paramSearchField->setText("");
					paramSearchText.clear();
				}
				else {
					handleEscape();
				}
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_TAB, 0)) {
				focusFromField(false);
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_TAB, GLFW_MOD_SHIFT)) {
				focusFromField(true);
				return true;
			}
			return false;
		};
		addChild(paramSearchField);

		renameField = new MonadTextField;
		renameField->placeholder = string::translate("Monad.renamePlaceholder");
		renameField->box.size.y = 28.f;
		renameField->onSpecialKey = [this](const SelectKeyEvent& e) -> bool {
			if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
				cancelRename();
				return true;
			}
			if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER) ||
			    e.isKeyCommand(GLFW_KEY_TAB, 0) || e.isKeyCommand(GLFW_KEY_TAB, GLFW_MOD_SHIFT)) {
				commitRename();
				return true;
			}
			return false;
		};
		renameField->hide();
		addChild(renameField);

		resizeHandle = new MonadPanelResizeHandle;
		addChild(resizeHandle);
	}

	const PanelGroup* selectedGroup() const {
		for (const PanelGroup& g : groups) {
			if (g.id == selectedGroupId)
				return &g;
		}
		return NULL;
	}

	void markDirty() {
		snapshotDirty = true;
	}

	void resetGroupTransientState() {
		expandedParamId = -1;
		expandedGroupParamId = -1;
		detailScroll = 0.f;
		chooserScroll = 0.f;
		confirmMoveModuleId = -1;
	}

	void clearHover() {
		hoveredGroupId.clear();
		hoveredModuleId = -1;
	}

	void focusFromField(bool backward) {
		focusActive = true;
		if (focusCount <= 0) {
			focusIndex = 0;
			return;
		}
		focusIndex = backward ? focusCount - 1 : 0;
		ensureFocusVisible = true;
		if (APP && APP->event)
			APP->event->setSelectedWidget(this);
	}

	void handleEscape() {
		if (!renameGroupId.empty()) {
			cancelRename();
			return;
		}
		if (confirmMoveModuleId >= 0) {
			confirmMoveModuleId = -1;
			return;
		}
		if (chooserOpen) {
			chooserOpen = false;
			chooserScroll = 0.f;
			return;
		}
		monadPanelHide();
	}

	void startRename(const PanelGroup* g) {
		if (!g || !renameField)
			return;
		renameGroupId = g->id;
		renameField->setText(g->name);
		renameField->selectAll();
		renameField->show();
		ensureFocusVisible = false;
		if (APP && APP->event)
			APP->event->setSelectedWidget(renameField);
	}

	void cancelRename() {
		renameGroupId.clear();
		if (renameField)
			renameField->hide();
		if (APP && APP->event)
			APP->event->setSelectedWidget(this);
	}

	void commitRename() {
		if (renameGroupId.empty())
			return;
		std::string groupId = renameGroupId;
		std::string newName = renameField ? renameField->getText() : "";
		renameGroupId.clear();
		if (renameField)
			renameField->hide();
		if (APP && APP->engine) {
			std::vector<int64_t> ids = APP->engine->monadGetGroupMemberIds(groupId);
			if (!ids.empty()) {
				engine::Module* leader = APP->engine->getModule(ids.front());
				if (leader)
					monadRename(leader, newName);
			}
		}
		snapshotDirty = true;
		if (APP && APP->event)
			APP->event->setSelectedWidget(this);
	}

	void selectGroupModules(const std::string& groupId) {
		if (!APP || !APP->scene || !APP->scene->rack || !APP->engine)
			return;
		std::vector<int64_t> ids = APP->engine->monadGetGroupMemberIds(groupId);
		if (ids.empty())
			return;
		RackWidget* rack = APP->scene->rack;
		rack->deselectAll();
		bool any = false;
		for (int64_t id : ids) {
			ModuleWidget* mw = rack->getModule(id);
			if (mw) {
				rack->select(mw);
				any = true;
			}
		}
		if (any && APP->scene->rackScroll)
			APP->scene->rackScroll->zoomToSelection();
	}

	void locateModule(int64_t moduleId) {
		if (!APP || !APP->scene || !APP->scene->rack)
			return;
		ModuleWidget* mw = APP->scene->rack->getModule(moduleId);
		if (!mw)
			return;
		APP->scene->rack->deselectAll();
		APP->scene->rack->select(mw);
		if (APP->scene->rackScroll)
			APP->scene->rackScroll->zoomToSelection();
	}

	void applyHit(const Hit& hit) {
		if (!APP || !APP->engine)
			return;
		engine::Engine* engine = APP->engine;
		switch (hit.kind) {
			case HitKind::Close:
				monadPanelHide();
				break;
			case HitKind::Create:
				monadCreateFromSelection();
				markDirty();
				ensureFocusVisible = false;
				break;
			case HitKind::GroupSelect:
				if (!hit.sarg.empty()) {
					selectedGroupId = hit.sarg;
					resetGroupTransientState();
					groupScroll = 0.f;
					selectGroupModules(selectedGroupId);
					ensureFocusVisible = false;
				}
				break;
			case HitKind::MemberLocate:
				locateModule(hit.iarg);
				break;
			case HitKind::MemberRemove: {
				engine::Module* m = engine->getModule(hit.iarg);
				monadUnlink(m);
				markDirty();
				break;
			}
			case HitKind::ToggleChooser:
				chooserOpen = !chooserOpen;
				confirmMoveModuleId = -1;
				chooserScroll = 0.f;
				ensureFocusVisible = false;
				break;
			case HitKind::ChooserClose:
				chooserOpen = false;
				chooserScroll = 0.f;
				break;
			case HitKind::AddCandidate: {
				engine::Module* m = engine->getModule(hit.iarg);
				if (!m)
					break;
				bool linked = engine->monadIsLinked(m);
				if (linked) {
					confirmMoveModuleId = hit.iarg;
				}
				else {
					monadJoin(m, selectedGroupId);
					markDirty();
				}
				break;
			}
			case HitKind::ConfirmMove: {
				int64_t id = confirmMoveModuleId;
				confirmMoveModuleId = -1;
				engine::Module* m = engine->getModule(id);
				if (m) {
					monadJoin(m, selectedGroupId);
					markDirty();
				}
				break;
			}
			case HitKind::CancelMove:
				confirmMoveModuleId = -1;
				break;
			case HitKind::ToggleSync: {
				const PanelGroup* g = selectedGroup();
				if (g) {
					engine::Module* leader = engine->getModule(g->leaderId);
					if (leader)
						monadSetSyncOutputs(leader, !g->syncOutputs);
					markDirty();
				}
				break;
			}
			case HitKind::Dissolve: {
				std::string gid = selectedGroupId;
				monadDissolve(gid);
				selectedGroupId.clear();
				snapshotDirty = true;
				rebuildSnapshot();
				resetGroupTransientState();
				ensureFocusVisible = false;
				break;
			}
			case HitKind::RenameStart: {
				const PanelGroup* g = selectedGroup();
				if (g)
					startRename(g);
				break;
			}
			case HitKind::Filter:
				paramFilter = (monadpanel::ParamFilter) math::clamp((float) hit.iarg, 0.f, 3.f);
				detailScroll = 0.f;
				ensureFocusVisible = false;
				break;
			case HitKind::ParamToggle: {
				const PanelGroup* g = selectedGroup();
				if (!g)
					break;
				int paramId = (int) hit.iarg;
				engine::Module* leader = engine->getModule(g->leaderId);
				if (leader) {
					bool shared = engine->monadIsParamShared(leader, paramId);
					monadSetParamShared(leader, paramId, !shared);
					markDirty();
				}
				break;
			}
			case HitKind::ParamExpand:
				expandedParamId = expandedParamId == (int) hit.iarg ? -1 : (int) hit.iarg;
				break;
			default:
				break;
		}
	}

	int findFocusableHit(int focusId) const {
		for (const Hit& h : hits) {
			if (h.focusable && h.focusId == focusId)
				return (int) (&h - hits.data());
		}
		return -1;
	}

	void activateFocus(bool enter) {
		int idx = findFocusableHit(focusIndex);
		if (idx < 0)
			return;
		Hit hit = hits[idx];
		(void) enter;
		applyHit(hit);
	}

	void moveFocus(int delta) {
		if (focusCount <= 0)
			return;
		if (!focusActive) {
			focusActive = true;
			focusIndex = delta >= 0 ? 0 : focusCount - 1;
		}
		else {
			focusIndex = (focusIndex + delta + focusCount) % focusCount;
		}
		ensureFocusVisible = true;
		if (APP && APP->event)
			APP->event->setSelectedWidget(this);
	}

	void ensureFocusVisibleNow() {
		if (!ensureFocusVisible || !focusActive)
			return;
		int idx = findFocusableHit(focusIndex);
		if (idx < 0)
			return;
		const Hit& h = hits[idx];
		if (h.area == 1) {
			float top = h.r.pos.y - layout.list.pos.y + groupScroll;
			float bottom = top + h.r.size.y;
			float viewH = layout.list.size.y;
			if (top < groupScroll)
				groupScroll = std::max(0.f, top - 4.f);
			else if (bottom > groupScroll + viewH - 4.f)
				groupScroll = bottom - viewH + 4.f;
			groupScroll = math::clamp(groupScroll, 0.f, groupScrollMax);
		}
		else if (h.area == 2) {
			float top = h.r.pos.y - layout.tableClip.pos.y + detailScroll;
			float bottom = top + h.r.size.y;
			float viewH = layout.tableClip.size.y;
			if (top < detailScroll)
				detailScroll = std::max(0.f, top - 4.f);
			else if (bottom > detailScroll + viewH - 4.f)
				detailScroll = bottom - viewH + 4.f;
			detailScroll = math::clamp(detailScroll, 0.f, detailScrollMax);
		}
		else if (h.area == 3) {
			float top = h.r.pos.y - layout.chooserClip.pos.y + chooserScroll;
			float bottom = top + h.r.size.y;
			float viewH = layout.chooserClip.size.y;
			if (top < chooserScroll)
				chooserScroll = std::max(0.f, top - 4.f);
			else if (bottom > chooserScroll + viewH - 4.f)
				chooserScroll = bottom - viewH + 4.f;
			chooserScroll = math::clamp(chooserScroll, 0.f, chooserScrollMax);
		}
		ensureFocusVisible = false;
	}

	void rebuildSnapshot() {
		if (!APP || !APP->engine)
			return;
		double now = system::getTime();
		if (!snapshotDirty && now - lastSnapshot < 0.12)
			return;
		snapshotDirty = false;
		lastSnapshot = now;
		engine::Engine* engine = APP->engine;
		std::string previousSelected = selectedGroupId;
		groups.clear();
		candidates.clear();

		std::vector<std::string> ids = engine->monadGetGroupIds(NULL);
		for (const std::string& id : ids) {
			std::vector<int64_t> memberIds = engine->monadGetGroupMemberIds(id);
			if (memberIds.empty())
				continue;
			engine::Module* leader = engine->getModule(memberIds.front());
			if (!leader || !leader->model)
				continue;
			PanelGroup g;
			g.id = id;
			g.name = engine->monadGetName(leader);
			g.model = leader->model;
			g.modelName = leader->model->name.empty() ? leader->model->slug : leader->model->name;
			plugin::Plugin* plugin = leader->model->plugin;
			g.pluginName = plugin ? plugin->name : "";
			g.brand = plugin ? plugin->getBrand() : "";
			g.fullName = leader->model->getFullName();
			int count = 0;
			bool sync = false;
			std::string infoId;
			if (!engine->monadGetInfo(leader, &infoId, &count, &sync))
				continue;
			g.memberCount = (int) memberIds.size();
			g.leaderId = memberIds.front();
			g.syncOutputs = sync;
			g.memberIds = memberIds;
			for (size_t i = 0; i < memberIds.size(); i++) {
				PanelMember m;
				m.moduleId = memberIds[i];
				m.label = monadpanel::memberLabel(g.modelName, (int) i);
				m.leader = (i == 0);
				g.members.push_back(m);
			}
			std::vector<int> shared = engine->monadGetSharedParamIds(leader);
			std::set<int> sharedSet(shared.begin(), shared.end());
			g.sharedCount = (int) shared.size();
			int paramCount = (int) std::min(leader->paramQuantities.size(), leader->params.size());
			g.paramCount = paramCount;
			for (int paramId = 0; paramId < paramCount; paramId++) {
				engine::ParamQuantity* leaderPq = leader->paramQuantities[paramId];
				if (!leaderPq)
					continue;
				PanelParam row;
				row.paramId = paramId;
				row.label = leaderPq->getLabel();
				row.shared = sharedSet.count(paramId) != 0;
				row.leaderValue = leader->params[paramId].getValue();
				row.leaderDisplay = leaderPq->getDisplayValueString() + leaderPq->getUnit();
				std::vector<float> distinct;
				for (size_t mi = 0; mi < memberIds.size(); mi++) {
					engine::Module* m = engine->getModule(memberIds[mi]);
					if (!m || (size_t) paramId >= m->params.size())
						continue;
					PanelMemberValue v;
					v.moduleId = memberIds[mi];
					v.label = g.members[mi].label;
					v.leader = (mi == 0);
					v.value = m->params[paramId].getValue();
					engine::ParamQuantity* pq = (size_t) paramId < m->paramQuantities.size() ? m->paramQuantities[paramId] : NULL;
					v.display = pq ? (pq->getDisplayValueString() + pq->getUnit()) : string::f("%.2f", v.value);
					row.values.push_back(v);
					bool seen = false;
					for (float d : distinct) {
						if (monadpanel::monadValuesEqual(d, v.value)) {
							seen = true;
							break;
						}
					}
					if (!seen)
						distinct.push_back(v.value);
				}
				if (row.shared) {
					row.allEqual = true;
					row.distinctCount = 1;
				}
				else {
					row.distinctCount = std::max(1, (int) distinct.size());
					row.allEqual = row.distinctCount <= 1;
				}
				if (!row.allEqual) {
					row.otherDisplay.clear();
					for (const PanelMemberValue& v : row.values) {
						if (!monadpanel::monadValuesEqual(v.value, row.leaderValue)) {
							row.otherDisplay = v.display;
							break;
						}
					}
					if (row.otherDisplay.empty()) {
						for (const PanelMemberValue& v : row.values) {
							if (v.display != row.leaderDisplay) {
								row.otherDisplay = v.display;
								break;
							}
						}
					}
					if (row.otherDisplay.empty() && !row.values.empty())
						row.otherDisplay = row.values.front().display;
				}
				g.params.push_back(row);
			}
			groups.push_back(g);
		}
		std::sort(groups.begin(), groups.end(), [](const PanelGroup& a, const PanelGroup& b) {
			std::string la = lowerCopy(a.name);
			std::string lb = lowerCopy(b.name);
			if (la != lb)
				return la < lb;
			la = lowerCopy(a.fullName);
			lb = lowerCopy(b.fullName);
			if (la != lb)
				return la < lb;
			return a.id < b.id;
		});

		// Resolve selected group.
		bool found = false;
		for (const PanelGroup& g : groups) {
			if (g.id == selectedGroupId) {
				found = true;
				break;
			}
		}
		if (!found) {
			selectedGroupId.clear();
			bool restored = false;
			if (!previousSelected.empty()) {
				for (const PanelGroup& g : groups) {
					if (g.id == previousSelected) {
						selectedGroupId = previousSelected;
						restored = true;
						break;
					}
				}
			}
			if (!restored && !groups.empty()) {
				selectedGroupId = groups.front().id;
				resetGroupTransientState();
			}
			if (groups.empty())
				resetGroupTransientState();
		}

		const PanelGroup* sel = selectedGroup();
		if (!sel)
			return;
		engine::Module* selLeader = engine->getModule(sel->leaderId);
		std::vector<int> selShared = selLeader ? engine->monadGetSharedParamIds(selLeader) : std::vector<int>();

		// Build add-module candidates sorted visually left to right, top to bottom.
		if (APP->scene && APP->scene->rack && sel->model) {
			std::set<int64_t> inGroup(sel->memberIds.begin(), sel->memberIds.end());
			for (ModuleWidget* mw : APP->scene->rack->getModules()) {
				if (!mw || !mw->module || mw->module->model != sel->model)
					continue;
				if (inGroup.count(mw->module->id))
					continue;
				PanelCandidate c;
				c.moduleId = mw->module->id;
				c.pos = mw->box.pos;
				math::Vec grid = mw->getGridPosition();
				c.label = string::f("%s @ %d,%d", sel->modelName.c_str(), (int) std::lround(grid.x), (int) std::lround(grid.y));
				std::string otherId;
				int cnt = 0;
				bool sync = false;
				if (engine->monadGetInfo(mw->module, &otherId, &cnt, &sync) && !otherId.empty()) {
					c.sourceGroupId = otherId;
					c.sourceGroupName = monadGroupName(engine, otherId);
					c.right = c.sourceGroupName.empty() ? string::translate("Monad.alreadyInMonad")
						: string::f(string::translate("Monad.alreadyIn"), c.sourceGroupName.c_str());
				}
				else {
					// Preview current values for shared params (or first params if none shared).
					std::vector<int> paramsToShow = selShared;
					if (paramsToShow.empty()) {
						for (int p = 0; p < (int) mw->module->paramQuantities.size() && p < 2; p++)
							paramsToShow.push_back(p);
					}
					std::string preview;
					for (size_t i = 0; i < paramsToShow.size() && i < 2; i++) {
						int p = paramsToShow[i];
						if (p < 0 || (size_t) p >= mw->module->paramQuantities.size())
							continue;
						engine::ParamQuantity* pq = mw->module->paramQuantities[p];
						if (!pq)
							continue;
						if (!preview.empty())
							preview += " · ";
						preview += pq->getLabel() + " " + pq->getDisplayValueString() + pq->getUnit();
					}
					c.right = preview;
				}
				candidates.push_back(c);
			}
			std::sort(candidates.begin(), candidates.end(), [](const PanelCandidate& a, const PanelCandidate& b) {
				if (a.pos.x != b.pos.x)
					return a.pos.x < b.pos.x;
				if (a.pos.y != b.pos.y)
					return a.pos.y < b.pos.y;
				return a.moduleId < b.moduleId;
			});
		}
	}

	std::string newButtonLabel() const {
		MonadSelectionSummary summary = monadSelectionSummary();
		if (summary.count > 0)
			return string::f(string::translate("Monad.newFromSelectionCount"), summary.count);
		return string::translate("Monad.newFromSelection");
	}

	std::string selectionReason() const {
		MonadSelectionSummary summary = monadSelectionSummary();
		if (summary.canCreate)
			return "";
		if (summary.empty)
			return string::translate("Monad.selection.empty");
		return string::translate("Monad.selection.mixed");
	}

	void computeLayout(NVGcontext* vg) {
		PanelLayout l;
		float w = box.size.x;
		float h = box.size.y;
		l.header = math::Rect(0.f, 0.f, w, l.headerH);
		float margin = 12.f;
		MonadSelectionSummary summary = monadSelectionSummary();
		std::string newLabel = newButtonLabel();
		float newW = std::min(std::max(96.f, w - 2.f * margin - 100.f), buttonTextWidth(vg, newLabel, "plus") + 24.f);
		float btnY = l.headerH + 8.f;
		l.newBtn = math::Rect(margin, btnY, newW, 30.f);
		float searchX = margin + newW + 8.f;
		l.search = math::Rect(searchX, btnY, std::max(60.f, w - margin - searchX), 30.f);
		bool showHint = !summary.canCreate;
		float hintH = showHint ? 16.f : 0.f;
		l.hint = math::Rect(margin, btnY + 34.f, w - 2.f * margin, hintH);
		float toolbarH = 46.f + hintH;
		l.body = math::Rect(0.f, l.headerH + toolbarH, w, std::max(0.f, h - l.headerH - toolbarH));
		l.hasGroups = !groups.empty();
		l.chooserOpen = chooserOpen;
		if (l.hasGroups) {
			float listW = math::clamp(w * 0.30f, 132.f, 190.f);
			l.list = math::Rect(0.f, l.body.pos.y, listW, l.body.size.y);
			l.detail = math::Rect(listW, l.body.pos.y, std::max(0.f, w - listW), l.body.size.y);
		}
		const PanelGroup* g = selectedGroup();
		if (l.hasGroups && g) {
			float pad = 12.f;
			float x = l.detail.pos.x + pad;
			float innerW = std::max(40.f, l.detail.size.x - 2.f * pad);
			float y = l.detail.pos.y + 10.f;
			l.title = math::Rect(x, y, std::max(20.f, innerW - 30.f), 24.f);
			l.renameBtn = math::Rect(x + innerW - 26.f, y, 26.f, 24.f);
			l.renameField = math::Rect(x, y - 1.f, std::max(20.f, innerW - 30.f), 28.f);
			y += 25.f;
			l.subtitle = math::Rect(x, y, innerW, 14.f);
			y += 15.f;
			l.meta = math::Rect(x, y, innerW, 14.f);
			y += 19.f;
			l.membersLabel = math::Rect(x, y, innerW, 16.f);
			y += 18.f;
			// Member chips wrap by available width.
			float chipX = x;
			float chipY = y;
			float chipH = 26.f;
			float gap = 6.f;
			for (const PanelMember& m : g->members) {
				std::string label = m.label;
				float starW = m.leader ? 15.f : 0.f;
				float textW = ui::style::measureText(vg, label, 11.5f, ui::style::FONT_MEDIUM);
				float chipW = 8.f + starW + textW + 6.f + 18.f;
				if (chipX > x && chipX + chipW > x + innerW) {
					chipX = x;
					chipY += chipH + gap;
				}
				MemberChipLayout c;
				c.chip = math::Rect(chipX, chipY, chipW, chipH);
				c.remove = math::Rect(chipX + chipW - 20.f, chipY + 4.f, 18.f, 18.f);
				c.moduleId = m.moduleId;
				c.leader = m.leader;
				c.label = label;
				l.chips.push_back(c);
				chipX += chipW + gap;
			}
			y = chipY + chipH + 7.f;
			std::string addLabel = string::translate("Monad.addMember");
			float addW = std::min(innerW, buttonTextWidth(vg, addLabel, "plus") + 22.f);
			l.addMemberBtn = math::Rect(x, y, addW, 26.f);
			y += 30.f;
			if (g->memberCount <= 1) {
				l.singleHint = math::Rect(x, y, innerW, 30.f);
				y += 35.f;
			}
			std::string dissolveLabel = string::translate("Monad.dissolve");
			float dissolveW = std::min(innerW * 0.55f, buttonTextWidth(vg, dissolveLabel, "trash-2") + 24.f);
			l.dissolveBtn = math::Rect(x + innerW - dissolveW, y + 7.f, dissolveW, 26.f);
			l.syncRow = math::Rect(x, y, std::max(40.f, innerW - dissolveW - 8.f), 42.f);
			y += 48.f;
			float bodyBottom = l.detail.pos.y + l.detail.size.y;
			if (chooserOpen) {
				l.chooserClip = math::Rect(x, y, innerW, std::max(60.f, bodyBottom - y - 10.f));
			}
			else {
				l.paramArea = math::Rect(x, y, innerW, std::max(60.f, bodyBottom - y - 10.f));
				float py = l.paramArea.pos.y;
				l.paramsTitle = math::Rect(x, py, innerW, 16.f);
				py += 20.f;
				static const char* filterKeys[4] = {"Monad.filter.all", "Monad.filter.shared", "Monad.filter.unshared", "Monad.filter.different"};
				float fx = x;
				float fy = py;
				float btnH = 22.f;
				float gap = 5.f;
				for (int i = 0; i < 4; i++) {
					std::string flabel = string::translate(filterKeys[i]);
					float bw = ui::style::measureText(vg, flabel, 11.5f, ui::style::FONT_MEDIUM) + 16.f;
					if (fx > x && fx + bw > x + innerW) {
						fx = x;
						fy += btnH + gap;
					}
					l.filterRects[i] = math::Rect(fx, fy, bw, btnH);
					l.filterCount = i + 1;
					fx += bw + gap;
				}
				py = fy + btnH + 7.f;
				l.paramSearch = math::Rect(x, py, innerW, 28.f);
				py += 33.f;
				l.tableHeader = math::Rect(x, py, innerW, 16.f);
				py += 18.f;
				float noteH = 26.f;
				l.tableNote = math::Rect(x, bodyBottom - 10.f - noteH, innerW, noteH);
				l.tableClip = math::Rect(x, py, innerW, std::max(24.f, l.tableNote.pos.y - 6.f - py));
			}
		}
		layout = l;
	}

	void step() override {
		if (!APP || !APP->window || !isVisible())
			return;
		NVGcontext* vg = APP->window->vg;
		rebuildSnapshot();
		computeLayout(vg);

		searchField->box = layout.search;
		searchField->visible = layout.hasGroups;
		paramSearchField->box = layout.paramSearch;
		paramSearchField->visible = layout.hasGroups && selectedGroup() && !chooserOpen;
		renameField->visible = !renameGroupId.empty();
		renameField->box = layout.renameField;
		resizeHandle->box = math::Rect(0.f, 0.f, 8.f, box.size.y);

		if (!renameGroupId.empty()) {
			bool renameValid = false;
			for (const PanelGroup& g : groups) {
				if (g.id == renameGroupId) {
					renameValid = true;
					break;
				}
			}
			if (!renameValid) {
				renameGroupId.clear();
				renameField->hide();
			}
		}

		// Drop focus on controls that disappeared.
		if (focusActive && focusCount <= 0) {
			focusActive = false;
			focusIndex = 0;
		}
		if (focusActive && focusCount > 0)
			focusIndex = math::clamp(focusIndex, 0, focusCount - 1);
		ensureFocusVisibleNow();
		Widget::step();
	}

	void addHit(const math::Rect& r, HitKind kind, const std::string& sarg = "", int64_t iarg = -1, bool focusable = false, int area = 0) {
		Hit h;
		h.r = r;
		h.kind = kind;
		h.sarg = sarg;
		h.iarg = iarg;
		h.focusable = focusable;
		h.area = area;
		if (focusable)
			h.focusId = focusCount++;
		hits.push_back(h);
	}

	void draw(const DrawArgs& args) override {
		const theme::Palette p = theme::palette();
		NVGcontext* vg = args.vg;
		math::Vec mouse = APP && APP->scene ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec(0.f, 0.f))) : math::Vec(-1.f, -1.f);
		hits.clear();
		focusCount = 0;
		clearHover();

		// Panel background.
		drawRoundRect(vg, 0.f, 0.f, box.size.x, box.size.y, 0.f, p.panelAlt);
		drawLine(vg, 0.5f, 0.f, 0.5f, box.size.y, p.separator);

		// Header.
		std::string title = string::f(string::translate("Monad.title"), (int) groups.size());
		ui::style::drawText(vg, ui::style::ellipsize(vg, title, 14.f, ui::style::FONT_SEMIBOLD, box.size.x - 76.f),
			14.f, layout.header.size.y * 0.5f, 14.f, ui::style::FONT_SEMIBOLD, p.text);
		math::Rect closeR(box.size.x - 38.f, 8.f, 28.f, 28.f);
		bool closeHover = closeR.contains(mouse);
		if (closeHover)
			drawRoundRect(vg, closeR.pos.x, closeR.pos.y, closeR.size.x, closeR.size.y, 6.f, p.controlHover);
		ui::drawIcon(vg, "x", math::Vec(closeR.pos.x + 7.f, closeR.pos.y + 7.f), 14.f, closeHover ? p.text : p.muted);
		addHit(closeR, HitKind::Close);
		drawLine(vg, 0.f, layout.headerH - 0.5f, box.size.x, layout.headerH - 0.5f, p.separator);

		// Toolbar: new from selection + search.
		MonadSelectionSummary summary = monadSelectionSummary();
		bool createHover = layout.newBtn.contains(mouse) && summary.canCreate;
		drawPanelButton(vg, layout.newBtn, newButtonLabel(), "plus", ButtonStyle::Primary, createHover, summary.canCreate, p);
		if (summary.canCreate)
			addHit(layout.newBtn, HitKind::Create, "", -1, true);
		if (!selectionReason().empty()) {
			ui::style::drawText(vg, ui::style::ellipsize(vg, selectionReason(), 10.f, ui::style::FONT_REGULAR, layout.hint.size.x),
				layout.hint.pos.x, layout.hint.pos.y + 8.f, 10.f, ui::style::FONT_REGULAR, p.muted);
		}

		if (!layout.hasGroups) {
			drawEmptyState(vg, p);
		}
		else {
			drawGroupList(vg, p, mouse);
			drawDetail(vg, p, mouse);
		}

		// Keyboard focus ring.
		if (focusActive) {
			for (const Hit& h : hits) {
				if (h.focusable && h.focusId == focusIndex) {
					nvgBeginPath(vg);
					nvgRoundedRect(vg, h.r.pos.x - 1.f, h.r.pos.y - 1.f, h.r.size.x + 2.f, h.r.size.y + 2.f, 5.f);
					nvgStrokeWidth(vg, 1.6f);
					nvgStrokeColor(vg, p.accent);
					nvgStroke(vg);
					break;
				}
			}
		}

		// Child widgets (text fields, resize handle) draw last.
		Widget::draw(args);
	}

	void drawEmptyState(NVGcontext* vg, const theme::Palette& p) {
		float cx = box.size.x * 0.5f;
		float y = layout.body.pos.y + 36.f;
		drawRoundRect(vg, cx - 24.f, y, 48.f, 48.f, 12.f, p.accentSoft);
		ui::drawIcon(vg, "sliders-horizontal", math::Vec(cx - 13.f, y + 11.f), 26.f, p.accent);
		y += 66.f;
		std::string title = string::translate("Monad.emptyTitle");
		ui::style::drawText(vg, title, cx, y, 14.f, ui::style::FONT_SEMIBOLD, p.text, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		y += 24.f;
		std::string body = string::translate("Monad.emptyNoMonads");
		// Two-line simple wrap by words.
		const float maxW = std::max(120.f, box.size.x - 56.f);
		std::string line;
		std::vector<std::string> lines;
		size_t pos = 0;
		while (pos <= body.size()) {
			size_t sp = body.find(' ', pos);
			std::string word = body.substr(pos, sp == std::string::npos ? std::string::npos : sp - pos);
			std::string next = line.empty() ? word : line + " " + word;
			if (!line.empty() && ui::style::measureText(vg, next, 11.5f, ui::style::FONT_REGULAR) > maxW) {
				lines.push_back(line);
				line = word;
			}
			else {
				line = next;
			}
			if (sp == std::string::npos)
				break;
			pos = sp + 1;
		}
		if (!line.empty())
			lines.push_back(line);
		for (const std::string& ln : lines) {
			ui::style::drawText(vg, ln, cx, y, 11.5f, ui::style::FONT_REGULAR, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
			y += 17.f;
		}
		y += 8.f;
		std::string steps = string::translate("Monad.emptySteps");
		ui::style::drawText(vg, ui::style::ellipsize(vg, steps, 10.5f, ui::style::FONT_MEDIUM, maxW),
			cx, y, 10.5f, ui::style::FONT_MEDIUM, p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
	}

	void drawGroupList(NVGcontext* vg, const theme::Palette& p, math::Vec mouse) {
		math::Rect list = layout.list;
		drawLine(vg, list.pos.x + list.size.x - 0.5f, list.pos.y, list.pos.x + list.size.x - 0.5f, list.pos.y + list.size.y, p.separator);
		std::string q = lowerCopy(trimCopy(searchText));
		std::vector<const PanelGroup*> visible;
		for (const PanelGroup& g : groups) {
			if (!q.empty()) {
				std::string hay = lowerCopy(g.name + " " + g.fullName + " " + g.modelName + " " + g.pluginName + " " + g.brand);
				if (hay.find(q) == std::string::npos)
					continue;
			}
			visible.push_back(&g);
		}
		const float itemH = 58.f;
		float totalH = 8.f + (float) visible.size() * itemH;
		groupScrollMax = std::max(0.f, totalH - list.size.y + 4.f);
		groupScroll = math::clamp(groupScroll, 0.f, groupScrollMax);

		nvgSave(vg);
		nvgScissor(vg, list.pos.x, list.pos.y, list.size.x - 1.f, list.size.y);
		if (visible.empty()) {
			ui::style::drawText(vg, string::translate("Monad.searchNoMatch"), list.pos.x + 12.f, list.pos.y + 26.f, 11.f, ui::style::FONT_REGULAR, p.muted);
		}
		float y = list.pos.y + 4.f - groupScroll;
		for (const PanelGroup* g : visible) {
			math::Rect item(list.pos.x + 6.f, y + 2.f, list.size.x - 13.f, itemH - 4.f);
			if (item.pos.y + item.size.y > list.pos.y && item.pos.y < list.pos.y + list.size.y) {
				bool selected = g->id == selectedGroupId;
				bool hover = item.contains(mouse);
				if (selected)
					drawRoundRect(vg, item.pos.x, item.pos.y, item.size.x, item.size.y, 6.f, p.accentSoft);
				else if (hover)
					drawRoundRect(vg, item.pos.x, item.pos.y, item.size.x, item.size.y, 6.f, p.controlHover);
				if (selected)
					drawRoundRect(vg, item.pos.x, item.pos.y + 9.f, 3.f, item.size.y - 18.f, 1.5f, monadGroupColor(g->id));
				NVGcolor dot = monadGroupColor(g->id);
				drawRoundRect(vg, item.pos.x + 12.f, item.pos.y + 12.f, 8.f, 8.f, 4.f, dot);
				std::string countText = string::f("%d", g->memberCount);
				float countW = ui::style::measureText(vg, countText, 10.5f, ui::style::FONT_MEDIUM);
				float nameX = item.pos.x + 26.f;
				float nameMax = std::max(20.f, item.pos.x + item.size.x - 10.f - countW - nameX);
				ui::style::drawText(vg, ui::style::ellipsize(vg, g->name, 12.f, ui::style::FONT_SEMIBOLD, nameMax),
					nameX, item.pos.y + 18.f, 12.f, ui::style::FONT_SEMIBOLD, p.text);
				ui::style::drawText(vg, countText, item.pos.x + item.size.x - 10.f, item.pos.y + 18.f, 10.5f, ui::style::FONT_MEDIUM, p.muted,
					NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				std::string line2 = string::f(string::translate("Monad.groupSummary"), g->modelName.c_str(), g->sharedCount, g->paramCount);
				ui::style::drawText(vg, ui::style::ellipsize(vg, line2, 10.f, ui::style::FONT_REGULAR, item.size.x - 20.f),
					item.pos.x + 10.f, item.pos.y + 37.f, 10.f, ui::style::FONT_REGULAR, p.muted);
				std::string line3 = string::f(string::translate("Monad.groupSub"),
					g->brand.empty() ? g->pluginName.c_str() : g->brand.c_str(), g->memberCount);
				ui::style::drawText(vg, ui::style::ellipsize(vg, line3, 9.5f, ui::style::FONT_REGULAR, item.size.x - 20.f),
					item.pos.x + 10.f, item.pos.y + 50.f, 9.5f, ui::style::FONT_REGULAR, color::alpha(p.muted, 0.8f));
				if (hover)
					hoveredGroupId = g->id;
				math::Rect clipped = item;
				clipped.pos.y = std::max(clipped.pos.y, list.pos.y);
				clipped.size.y = std::min(item.pos.y + item.size.y, list.pos.y + list.size.y) - clipped.pos.y;
				if (clipped.size.y > 0.f)
					addHit(clipped, HitKind::GroupSelect, g->id, -1, true, 1);
			}
			y += itemH;
		}
		nvgRestore(vg);
		if (groupScrollMax > 0.f) {
			float trackX = list.pos.x + list.size.x - 5.f;
			float trackH = list.size.y - 10.f;
			float thumbH = std::max(18.f, trackH * list.size.y / (list.size.y + groupScrollMax));
			float thumbY = list.pos.y + 5.f + (trackH - thumbH) * (groupScrollMax > 0.f ? groupScroll / groupScrollMax : 0.f);
			drawRoundRect(vg, trackX, thumbY, 3.f, thumbH, 1.5f, color::alpha(p.muted, 0.5f));
		}
	}

	void drawDetail(NVGcontext* vg, const theme::Palette& p, math::Vec mouse) {
		math::Rect d = layout.detail;
		const PanelGroup* g = selectedGroup();
		if (!g) {
			ui::style::drawText(vg, string::translate("Monad.noGroups"), d.pos.x + 14.f, d.pos.y + 26.f, 11.5f, ui::style::FONT_REGULAR, p.muted);
			return;
		}
		NVGcolor groupColor = monadGroupColor(g->id);

		// Title / rename.
		if (renameGroupId == g->id) {
			// renameField child draws itself in this area.
		}
		else {
			nvgBeginPath(vg);
			nvgCircle(vg, layout.title.pos.x + 5.f, layout.title.pos.y + layout.title.size.y * 0.5f, 4.f);
			nvgFillColor(vg, groupColor);
			nvgFill(vg);
			std::string name = ui::style::ellipsize(vg, g->name, 17.f, ui::style::FONT_SEMIBOLD, std::max(20.f, layout.title.size.x - 16.f));
			ui::style::drawText(vg, name, layout.title.pos.x + 16.f, layout.title.pos.y + layout.title.size.y * 0.5f,
				17.f, ui::style::FONT_SEMIBOLD, p.text);
		}
		bool renameHover = layout.renameBtn.contains(mouse);
		if (renameHover)
			drawRoundRect(vg, layout.renameBtn.pos.x, layout.renameBtn.pos.y, layout.renameBtn.size.x, layout.renameBtn.size.y, 5.f, p.controlHover);
		ui::drawIcon(vg, "pencil", math::Vec(layout.renameBtn.pos.x + 6.f, layout.renameBtn.pos.y + 5.f), 14.f, renameHover ? p.text : p.muted);
		addHit(layout.renameBtn, HitKind::RenameStart, "", -1, true);

		std::string subtitle = g->brand.empty() ? g->modelName : (g->brand + " · " + g->modelName);
		ui::style::drawText(vg, ui::style::ellipsize(vg, subtitle, 11.f, ui::style::FONT_MEDIUM, layout.subtitle.size.x),
			layout.subtitle.pos.x, layout.subtitle.pos.y + 7.f, 11.f, ui::style::FONT_MEDIUM, p.muted);
		std::string meta = g->syncOutputs
			? string::f(string::translate("Monad.metaSynced"), g->memberCount, g->sharedCount, g->paramCount)
			: string::f(string::translate("Monad.meta"), g->memberCount, g->sharedCount, g->paramCount);
		ui::style::drawText(vg, ui::style::ellipsize(vg, meta, 10.5f, ui::style::FONT_REGULAR, layout.meta.size.x),
			layout.meta.pos.x, layout.meta.pos.y + 7.f, 10.5f, ui::style::FONT_REGULAR, p.muted);
		ui::style::drawText(vg, string::translate("Monad.members"), layout.membersLabel.pos.x, layout.membersLabel.pos.y + 8.f,
			10.f, ui::style::FONT_SEMIBOLD, p.muted);
		{
			std::string leaderLabel = g->members.empty() ? "?" : g->members.front().label;
			std::string ref = string::f(string::translate("Monad.reference"), leaderLabel.c_str());
			ui::style::drawText(vg, ui::style::ellipsize(vg, ref, 10.f, ui::style::FONT_MEDIUM, layout.membersLabel.size.x * 0.62f),
				layout.membersLabel.pos.x + layout.membersLabel.size.x, layout.membersLabel.pos.y + 8.f, 10.f,
				ui::style::FONT_MEDIUM, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		}

		// Member chips.
		for (const MemberChipLayout& c : layout.chips) {
			bool hover = c.chip.contains(mouse);
			bool removeHover = c.remove.contains(mouse);
			drawRoundRect(vg, c.chip.pos.x + 0.5f, c.chip.pos.y + 0.5f, c.chip.size.x - 1.f, c.chip.size.y - 1.f, 13.f,
				hover ? p.controlHover : p.controlBg, c.leader ? color::alpha(groupColor, 0.85f) : p.border, c.leader ? 1.3f : 1.f);
			float tx = c.chip.pos.x + 8.f;
			if (c.leader) {
				ui::drawIcon(vg, "star-filled", math::Vec(tx, c.chip.pos.y + 7.f), 12.f, groupColor);
				tx += 15.f;
			}
			float removeX = c.remove.pos.x;
			float labelMax = std::max(10.f, removeX - 2.f - tx);
			ui::style::drawText(vg, ui::style::ellipsize(vg, c.label, 11.5f, ui::style::FONT_MEDIUM, labelMax),
				tx, c.chip.pos.y + c.chip.size.y * 0.5f, 11.5f, ui::style::FONT_MEDIUM, p.text);
			if (removeHover)
				drawRoundRect(vg, c.remove.pos.x, c.remove.pos.y, c.remove.size.x, c.remove.size.y, 4.f, p.controlHover);
			ui::drawIcon(vg, "x", math::Vec(c.remove.pos.x + 4.f, c.remove.pos.y + 4.f), 10.f, removeHover ? p.text : color::alpha(p.muted, 0.8f));
			if (hover) {
				hoveredGroupId = g->id;
				hoveredModuleId = c.moduleId;
			}
			addHit(c.chip, HitKind::MemberLocate, "", c.moduleId, true);
			// Remove hit is pushed after so it wins over the chip body.
			addHit(c.remove, HitKind::MemberRemove, "", c.moduleId, true);
		}

		// Add member button.
		{
			bool hover = layout.addMemberBtn.contains(mouse);
			drawPanelButton(vg, layout.addMemberBtn, string::translate("Monad.addMember"), "plus",
				chooserOpen ? ButtonStyle::Active : ButtonStyle::Secondary, hover, true, p);
			addHit(layout.addMemberBtn, HitKind::ToggleChooser, "", -1, true);
		}

		if (layout.singleHint.size.y > 0.f) {
			drawRoundRect(vg, layout.singleHint.pos.x, layout.singleHint.pos.y, layout.singleHint.size.x, layout.singleHint.size.y, 5.f,
				p.accentSoft, color::alpha(p.border, 0.6f));
			ui::style::drawText(vg, ui::style::ellipsize(vg, string::translate("Monad.singleMemberHint"), 10.5f, ui::style::FONT_REGULAR,
				layout.singleHint.size.x - 16.f), layout.singleHint.pos.x + 8.f, layout.singleHint.pos.y + layout.singleHint.size.y * 0.5f,
				10.5f, ui::style::FONT_REGULAR, p.muted);
		}

		// Sync output row.
		{
			bool hover = layout.syncRow.contains(mouse);
			if (hover)
				drawRoundRect(vg, layout.syncRow.pos.x, layout.syncRow.pos.y, layout.syncRow.size.x, layout.syncRow.size.y, 5.f, p.controlHover);
			math::Rect cb(layout.syncRow.pos.x + 2.f, layout.syncRow.pos.y + 3.f, 16.f, 16.f);
			drawCheckbox(vg, cb, g->syncOutputs, p);
			ui::style::drawText(vg, string::translate("Monad.syncOutputs"), cb.pos.x + 24.f, layout.syncRow.pos.y + 11.f,
				11.5f, ui::style::FONT_MEDIUM, p.text);
			ui::style::drawText(vg, ui::style::ellipsize(vg, string::translate("Monad.syncExplanation"), 10.f, ui::style::FONT_REGULAR,
				layout.syncRow.size.x - 28.f), cb.pos.x + 24.f, layout.syncRow.pos.y + 29.f, 10.f, ui::style::FONT_REGULAR, p.muted);
			addHit(layout.syncRow, HitKind::ToggleSync, "", -1, true);
		}

		// Dissolve button.
		{
			bool hover = layout.dissolveBtn.contains(mouse);
			drawPanelButton(vg, layout.dissolveBtn, string::translate("Monad.dissolve"), "trash-2", ButtonStyle::Danger, hover, true, p);
			addHit(layout.dissolveBtn, HitKind::Dissolve, "", -1, true);
		}

		if (chooserOpen)
			drawChooser(vg, p, mouse, g);
		else
			drawParameterTable(vg, p, mouse, g);
	}

	void drawChooser(NVGcontext* vg, const theme::Palette& p, math::Vec mouse, const PanelGroup* g) {
		math::Rect clip = layout.chooserClip;
		drawRoundRect(vg, clip.pos.x + 0.5f, clip.pos.y + 0.5f, clip.size.x - 1.f, clip.size.y - 1.f, 6.f,
			color::alpha(p.panel, 0.5f), p.border);
		float headerH = 28.f;
		// Header with close link.
		ui::style::drawText(vg, string::translate("Monad.addModuleTitle"), clip.pos.x + 8.f, clip.pos.y + 15.f, 10.5f, ui::style::FONT_SEMIBOLD, p.muted);
		std::string closeLabel = string::translate("Monad.close");
		float closeW = ui::style::measureText(vg, closeLabel, 10.5f, ui::style::FONT_MEDIUM) + 12.f;
		math::Rect closeR(clip.pos.x + clip.size.x - closeW - 4.f, clip.pos.y + 4.f, closeW, 20.f);
		bool closeHover = closeR.contains(mouse);
		if (closeHover)
			drawRoundRect(vg, closeR.pos.x, closeR.pos.y, closeR.size.x, closeR.size.y, 4.f, p.controlHover);
		ui::style::drawText(vg, closeLabel, closeR.pos.x + closeR.size.x * 0.5f, closeR.pos.y + closeR.size.y * 0.5f,
			10.5f, ui::style::FONT_MEDIUM, closeHover ? p.text : p.muted, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		addHit(closeR, HitKind::ChooserClose);

		math::Rect listClip(clip.pos.x, clip.pos.y + headerH, clip.size.x, std::max(10.f, clip.size.y - headerH));
		nvgSave(vg);
		nvgScissor(vg, listClip.pos.x, listClip.pos.y, listClip.size.x, listClip.size.y);
		float y = listClip.pos.y + 2.f - chooserScroll;
		float confirmH = 0.f;
		if (confirmMoveModuleId >= 0) {
			confirmH = 54.f;
			math::Rect cr(clip.pos.x + 6.f, y, clip.size.x - 12.f, confirmH - 4.f);
			drawRoundRect(vg, cr.pos.x, cr.pos.y, cr.size.x, cr.size.y, 5.f, p.accentSoft, color::alpha(p.accent, 0.5f));
			const PanelCandidate* target = NULL;
			for (const PanelCandidate& c : candidates) {
				if (c.moduleId == confirmMoveModuleId) {
					target = &c;
					break;
				}
			}
			std::string sourceName = target ? target->sourceGroupName : "";
			std::string msg = string::f(string::translate("Monad.moveConfirm"),
				target ? target->label.c_str() : "?", sourceName.c_str(), g->name.c_str());
			ui::style::drawText(vg, ui::style::ellipsize(vg, msg, 10.5f, ui::style::FONT_MEDIUM, cr.size.x - 12.f),
				cr.pos.x + 6.f, cr.pos.y + 14.f, 10.5f, ui::style::FONT_MEDIUM, p.text);
			std::string moveLabel = string::translate("Monad.move");
			std::string cancelLabel = string::translate("Monad.cancel");
			float mw = std::max(52.f, ui::style::measureText(vg, moveLabel, 10.5f, ui::style::FONT_MEDIUM) + 16.f);
			float cw = std::max(52.f, ui::style::measureText(vg, cancelLabel, 10.5f, ui::style::FONT_MEDIUM) + 16.f);
			math::Rect moveR(cr.pos.x + 6.f, cr.pos.y + 24.f, mw, 22.f);
			math::Rect cancelR(moveR.pos.x + mw + 6.f, cr.pos.y + 24.f, cw, 22.f);
			drawPanelButton(vg, moveR, moveLabel, "", ButtonStyle::Primary, moveR.contains(mouse), true, p);
			drawPanelButton(vg, cancelR, cancelLabel, "", ButtonStyle::Secondary, cancelR.contains(mouse), true, p);
			addHit(moveR, HitKind::ConfirmMove, "", confirmMoveModuleId, true, 3);
			addHit(cancelR, HitKind::CancelMove, "", -1, true, 3);
			y += confirmH;
		}
		if (candidates.empty()) {
			ui::style::drawText(vg, string::translate("Monad.noOtherModules"), clip.pos.x + 8.f, y + 18.f, 11.f, ui::style::FONT_REGULAR, p.muted);
		}
		const float rowH = 38.f;
		for (const PanelCandidate& c : candidates) {
			math::Rect row(listClip.pos.x + 4.f, y, listClip.size.x - 8.f, rowH - 3.f);
			if (row.pos.y + row.size.y > listClip.pos.y && row.pos.y < listClip.pos.y + listClip.size.y) {
				bool hover = row.contains(mouse);
				if (hover)
					drawRoundRect(vg, row.pos.x, row.pos.y, row.size.x, row.size.y, 5.f, p.controlHover);
				float rightW = std::min(row.size.x * 0.48f, ui::style::measureText(vg, c.right, 10.f, ui::style::FONT_REGULAR) + 4.f);
				float leftMax = std::max(30.f, row.size.x - rightW - 16.f);
				ui::style::drawText(vg, ui::style::ellipsize(vg, c.label, 11.5f, ui::style::FONT_MEDIUM, leftMax),
					row.pos.x + 6.f, row.pos.y + row.size.y * 0.5f, 11.5f, ui::style::FONT_MEDIUM, p.text);
				if (!c.right.empty()) {
					ui::style::drawText(vg, ui::style::ellipsize(vg, c.right, 10.f, ui::style::FONT_REGULAR, rightW),
						row.pos.x + row.size.x - 6.f, row.pos.y + row.size.y * 0.5f, 10.f, ui::style::FONT_REGULAR,
						c.sourceGroupId.empty() ? p.muted : warningColor(p), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				}
				if (hover) {
					hoveredGroupId = c.sourceGroupId;
					hoveredModuleId = c.moduleId;
				}
				math::Rect clipped = row;
				math::Rect inter = clipped.intersect(listClip);
				if (inter.size.x > 0.f && inter.size.y > 0.f)
					addHit(inter, HitKind::AddCandidate, "", c.moduleId, true, 3);
			}
			y += rowH;
		}
		nvgRestore(vg);
		chooserScrollMax = std::max(0.f, (y - (listClip.pos.y + 2.f)) + chooserScroll - listClip.size.y + 4.f);
		chooserScroll = math::clamp(chooserScroll, 0.f, chooserScrollMax);
		if (chooserScrollMax > 0.f) {
			float trackX = clip.pos.x + clip.size.x - 5.f;
			float trackY = listClip.pos.y + 2.f;
			float trackH = listClip.size.y - 4.f;
			float thumbH = std::max(16.f, trackH * listClip.size.y / (listClip.size.y + chooserScrollMax));
			float thumbY = trackY + (trackH - thumbH) * (chooserScrollMax > 0.f ? chooserScroll / chooserScrollMax : 0.f);
			drawRoundRect(vg, trackX, thumbY, 3.f, thumbH, 1.5f, color::alpha(p.muted, 0.5f));
		}
	}

	void drawParameterTable(NVGcontext* vg, const theme::Palette& p, math::Vec mouse, const PanelGroup* g) {
		ui::style::drawText(vg, string::translate("Monad.params"), layout.paramsTitle.pos.x, layout.paramsTitle.pos.y + 8.f,
			10.5f, ui::style::FONT_SEMIBOLD, p.muted);
		std::string countText = string::f(string::translate("Monad.sharedCount"), g->sharedCount, g->paramCount);
		ui::style::drawText(vg, countText, layout.paramsTitle.pos.x + layout.paramsTitle.size.x - 2.f,
			layout.paramsTitle.pos.y + 8.f, 10.f, ui::style::FONT_REGULAR, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);

		static const char* filterKeys[4] = {"Monad.filter.all", "Monad.filter.shared", "Monad.filter.unshared", "Monad.filter.different"};
		for (int i = 0; i < layout.filterCount; i++) {
			math::Rect r = layout.filterRects[i];
			bool active = (int) paramFilter == i;
			bool hover = r.contains(mouse);
			drawPanelButton(vg, r, string::translate(filterKeys[i]), "", active ? ButtonStyle::Active : ButtonStyle::Secondary, hover, true, p);
			addHit(r, HitKind::Filter, "", i, true);
		}

		// Column headers.
		math::Rect th = layout.tableHeader;
		float summaryW = math::clamp(layout.tableClip.size.x * 0.38f, 86.f, 142.f);
		float valueW = math::clamp(layout.tableClip.size.x * 0.22f, 52.f, 88.f);
		float labelX = layout.tableClip.pos.x + 24.f;
		float valueRight = layout.tableClip.pos.x + layout.tableClip.size.x - summaryW - 6.f;
		float summaryRight = layout.tableClip.pos.x + layout.tableClip.size.x - 2.f;
		ui::style::drawText(vg, string::translate("Monad.colParam"), labelX, th.pos.y + 8.f, 9.5f, ui::style::FONT_MEDIUM, p.muted);
		ui::style::drawText(vg, string::translate("Monad.colLeader"), valueRight, th.pos.y + 8.f, 9.5f, ui::style::FONT_MEDIUM, p.muted,
			NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
		ui::style::drawText(vg, string::translate("Monad.colOthers"), summaryRight, th.pos.y + 8.f, 9.5f, ui::style::FONT_MEDIUM, p.muted,
			NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);

		// Filter rows.
		std::vector<monadpanel::ParamSummary> summaries;
		summaries.reserve(g->params.size());
		for (const PanelParam& row : g->params) {
			monadpanel::ParamSummary s;
			s.paramId = row.paramId;
			s.label = row.label;
			s.shared = row.shared;
			s.allEqual = row.allEqual;
			s.distinctValueCount = row.distinctCount;
			summaries.push_back(s);
		}
		std::vector<int> filtered = monadpanel::filterParams(summaries, paramFilter, paramSearchText);
		float totalH = 0.f;
		for (int idx : filtered) {
			const PanelParam& row = g->params[idx];
			totalH += 28.f;
			if (expandedParamId == row.paramId && !row.allEqual)
				totalH += (float) row.values.size() * 18.f + 4.f;
		}
		detailScrollMax = std::max(0.f, totalH - layout.tableClip.size.y + 4.f);
		if (detailScroll > detailScrollMax)
			detailScroll = detailScrollMax;
		detailScroll = math::clamp(detailScroll, 0.f, detailScrollMax);

		math::Rect clip = layout.tableClip;
		nvgSave(vg);
		nvgScissor(vg, clip.pos.x, clip.pos.y, clip.size.x, clip.size.y);
		if (filtered.empty()) {
			ui::style::drawText(vg, string::translate("Monad.noParamsMatch"), clip.pos.x + 8.f, clip.pos.y + 20.f,
				11.f, ui::style::FONT_REGULAR, p.muted);
		}
		float y = clip.pos.y + 2.f - detailScroll;
		float rowW = clip.size.x;
		for (int idx : filtered) {
			const PanelParam& row = g->params[idx];
			bool expanded = expandedParamId == row.paramId && !row.allEqual;
			float rh = 28.f;
			math::Rect rowR(clip.pos.x, y, rowW, rh);
			bool visible = rowR.pos.y + rowR.size.y > clip.pos.y && rowR.pos.y < clip.pos.y + clip.size.y;
			if (visible) {
				bool hover = rowR.contains(mouse);
				if (hover)
					drawRoundRect(vg, rowR.pos.x, rowR.pos.y, rowR.size.x, rowR.size.y, 4.f, p.controlHover);
				math::Rect cb(rowR.pos.x + 3.f, rowR.pos.y + 6.f, 16.f, 16.f);
				drawCheckbox(vg, cb, row.shared, p);
				float labelMax = std::max(20.f, valueRight - 8.f - labelX);
				ui::style::drawText(vg, ui::style::ellipsize(vg, row.label, 11.5f, ui::style::FONT_MEDIUM, labelMax),
					labelX, rowR.pos.y + rh * 0.5f, 11.5f, ui::style::FONT_MEDIUM, row.shared ? p.text : color::alpha(p.text, 0.9f));
				ui::style::drawText(vg, ui::style::ellipsize(vg, row.leaderDisplay, 10.5f, ui::style::FONT_REGULAR, valueW),
					valueRight, rowR.pos.y + rh * 0.5f, 10.5f, ui::style::FONT_REGULAR, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				std::string summary;
				if (row.allEqual) {
					summary = string::f(string::translate("Monad.valueEqual"), row.leaderDisplay.c_str());
				}
				else if (row.distinctCount == 2) {
					summary = string::f(string::translate("Monad.valueDifferent2"), row.otherDisplay.c_str(), row.distinctCount);
				}
				else {
					summary = string::f(string::translate("Monad.valueDifferentN"), row.distinctCount);
				}
				math::Rect summaryR(clip.pos.x + clip.size.x - summaryW, rowR.pos.y, summaryW, rh);
				bool summaryClickable = !row.allEqual;
				if (summaryClickable && summaryR.contains(mouse))
					drawRoundRect(vg, summaryR.pos.x, summaryR.pos.y + 3.f, summaryR.size.x, summaryR.size.y - 6.f, 4.f, p.controlHover);
				ui::style::drawText(vg, ui::style::ellipsize(vg, summary, 10.5f, ui::style::FONT_MEDIUM, summaryW - 8.f),
					summaryRight, rowR.pos.y + rh * 0.5f, 10.5f, ui::style::FONT_MEDIUM, row.allEqual ? p.muted : warningColor(p),
					NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
				if (summaryClickable) {
					ui::drawIcon(vg, expanded ? "chevron-down" : "chevron-right",
						math::Vec(summaryR.pos.x - 12.f, rowR.pos.y + (rh - 12.f) * 0.5f), 11.f, warningColor(p));
				}
				// Focusable toggle hit on the row excluding the summary cell.
				math::Rect toggleR(rowR.pos.x, rowR.pos.y, std::max(20.f, summaryR.pos.x - rowR.pos.x), rh);
				math::Rect clippedToggle = toggleR.intersect(clip);
				if (clippedToggle.size.y > 0.f)
					addHit(clippedToggle, HitKind::ParamToggle, "", row.paramId, true, 2);
				if (summaryClickable) {
					math::Rect clippedSummary = summaryR.intersect(clip);
					if (clippedSummary.size.y > 0.f)
						addHit(clippedSummary, HitKind::ParamExpand, "", row.paramId, true, 2);
				}
			}
			y += rh;
			if (expanded) {
				float detailY = y;
				for (const PanelMemberValue& v : row.values) {
					math::Rect lineR(clip.pos.x + 22.f, detailY, clip.size.x - 24.f, 18.f);
					if (lineR.pos.y + lineR.size.y > clip.pos.y && lineR.pos.y < clip.pos.y + clip.size.y) {
						std::string left = v.label + (v.leader ? " ★" : "");
						ui::style::drawText(vg, ui::style::ellipsize(vg, left, 10.f, ui::style::FONT_REGULAR, lineR.size.x * 0.6f),
							lineR.pos.x, detailY + 9.f, 10.f, ui::style::FONT_REGULAR, v.leader ? p.text : p.muted);
						ui::style::drawText(vg, ui::style::ellipsize(vg, v.display, 10.f, ui::style::FONT_REGULAR, lineR.size.x * 0.4f),
							lineR.pos.x + lineR.size.x, detailY + 9.f, 10.f, ui::style::FONT_REGULAR, p.muted, NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);
					}
					detailY += 18.f;
				}
				y += (float) row.values.size() * 18.f + 4.f;
			}
		}
		nvgRestore(vg);
		if (detailScrollMax > 0.f) {
			float trackX = clip.pos.x + clip.size.x - 2.f;
			float trackH = clip.size.y - 4.f;
			float thumbH = std::max(16.f, trackH * clip.size.y / (clip.size.y + detailScrollMax));
			float thumbY = clip.pos.y + 2.f + (trackH - thumbH) * (detailScrollMax > 0.f ? detailScroll / detailScrollMax : 0.f);
			drawRoundRect(vg, trackX, thumbY, 3.f, thumbH, 1.5f, color::alpha(p.muted, 0.5f));
		}

		// Info note under table.
		std::string leaderLabel = g->members.empty() ? "?" : g->members.front().label;
		std::string note = string::f(string::translate("Monad.leaderExplanation"), leaderLabel.c_str());
		ui::style::drawText(vg, ui::style::ellipsize(vg, note, 9.5f, ui::style::FONT_REGULAR, layout.tableNote.size.x),
			layout.tableNote.pos.x, layout.tableNote.pos.y + 10.f, 9.5f, ui::style::FONT_REGULAR, p.muted);
	}

	void onButton(const ButtonEvent& e) override {
		// Let child widgets (text fields, resize handle) handle clicks first.
		Widget::onButton(e);
		if (e.isConsumed()) {
			e.stopPropagating();
			return;
		}
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			if (!renameGroupId.empty()) {
				// Clicking outside the rename field commits the edit.
				commitRename();
			}
			lastClickPos = e.pos;
			hasLastClick = true;
			for (auto it = hits.rbegin(); it != hits.rend(); ++it) {
				if (it->r.contains(e.pos)) {
					Hit h = *it;
					if (h.focusable && h.focusId >= 0) {
						focusActive = true;
						focusIndex = h.focusId;
					}
					applyHit(h);
					e.consume(this);
					e.stopPropagating();
					return;
				}
			}
			// Clicked panel background: it takes keyboard focus for Tab navigation.
			focusActive = false;
			if (APP && APP->event)
				APP->event->setSelectedWidget(this);
			e.consume(this);
			e.stopPropagating();
			return;
		}
		e.stopPropagating();
	}

	void onDoubleClick(const DoubleClickEvent& e) override {
		if (hasLastClick && renameGroupId.empty() && layout.title.contains(lastClickPos)) {
			const PanelGroup* g = selectedGroup();
			if (g)
				startRename(g);
			e.consume(this);
			return;
		}
		OpaqueWidget::onDoubleClick(e);
	}

	void onHoverScroll(const HoverScrollEvent& e) override {
		if (layout.hasGroups && layout.list.contains(e.pos)) {
			groupScroll = math::clamp(groupScroll - (float) e.scrollDelta.y * 42.f, 0.f, groupScrollMax);
			e.consume(this);
			return;
		}
		if (chooserOpen && layout.chooserClip.contains(e.pos)) {
			chooserScroll = math::clamp(chooserScroll - (float) e.scrollDelta.y * 42.f, 0.f, chooserScrollMax);
			e.consume(this);
			return;
		}
		if (layout.tableClip.contains(e.pos)) {
			detailScroll = math::clamp(detailScroll - (float) e.scrollDelta.y * 42.f, 0.f, detailScrollMax);
			e.consume(this);
			return;
		}
		OpaqueWidget::onHoverScroll(e);
	}

	void onSelectKey(const SelectKeyEvent& e) override {
		if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
			if (e.isKeyCommand(GLFW_KEY_TAB, 0)) {
				moveFocus(1);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_TAB, GLFW_MOD_SHIFT)) {
				moveFocus(-1);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
				handleEscape();
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_UP)) {
				moveFocus(-1);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_DOWN)) {
				moveFocus(1);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_SPACE)) {
				if (focusActive)
					activateFocus(false);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER)) {
				if (focusActive)
					activateFocus(true);
				e.consume(this);
				return;
			}
			if (e.isKeyCommand(GLFW_KEY_BACKSPACE) || e.isKeyCommand(GLFW_KEY_DELETE)) {
				// Keyboard removal of the focused member, when applicable.
				if (focusActive) {
					int idx = findFocusableHit(focusIndex);
					if (idx >= 0 && (hits[idx].kind == HitKind::MemberLocate || hits[idx].kind == HitKind::MemberRemove)) {
						Hit h = hits[idx];
						h.kind = HitKind::MemberRemove;
						applyHit(h);
					}
				}
				e.consume(this);
				return;
			}
		}
		// Cmd/Ctrl+Z, Cmd/Ctrl+Shift+Z and all other shortcuts fall through to Scene.
	}


	void onDragHover(const DragHoverEvent& e) override {
		OpaqueWidget::onDragHover(e);
	}
};


PRIVATE float monadPanelSidebarWidth(float sceneWidth, float availableWidth) {
	if (availableWidth < 0.f)
		availableWidth = sceneWidth;
	availableWidth = std::max(1.f, availableWidth);
	float maxByScene = std::min(680.f, std::max(280.f, sceneWidth * 0.56f));
	// Leave a strip of visible rack when the scene has room; never overlap the
	// pinned browser sidebar or exceed the available column.
	float cap = std::max(240.f, availableWidth - 140.f);
	float maxW = std::min(maxByScene, cap);
	maxW = std::min(maxW, availableWidth);
	float minW = std::min(380.f, maxW);
	return math::clamp(settings::monadPanelWidth, minW, maxW);
}


PRIVATE widget::Widget* createMonadPanel() {
	MonadPanel* panel = new MonadPanel;
	return panel;
}


PRIVATE bool monadPanelIsVisible() {
	return APP && APP->scene && APP->scene->monadPanel && APP->scene->monadPanel->isVisible();
}


static MonadPanel* activeMonadPanel() {
	if (!APP || !APP->scene)
		return NULL;
	return dynamic_cast<MonadPanel*>(APP->scene->monadPanel);
}


PRIVATE void monadPanelShow() {
	settings::monadPanelOpen = true;
	if (APP && APP->scene) {
		if (APP->scene->monadPanel)
			APP->scene->monadPanel->show();
		APP->scene->updateLayout();
		MonadPanel* panel = activeMonadPanel();
		if (panel) {
			panel->snapshotDirty = true;
			panel->rebuildSnapshot();
			if (APP->event) {
				if (panel->searchField && !panel->groups.empty())
					APP->event->setSelectedWidget(panel->searchField);
				else
					APP->event->setSelectedWidget(panel);
			}
		}
		settings::save();
	}
}


PRIVATE void monadPanelHide() {
	settings::monadPanelOpen = false;
	MonadPanel* panel = activeMonadPanel();
	if (panel) {
		panel->cancelRename();
		if (APP && APP->event) {
			widget::Widget* sel = APP->event->selectedWidget;
			if (sel == panel || (sel && sel->isDescendantOf(panel)))
				APP->event->setSelectedWidget(NULL);
		}
	}
	if (APP && APP->scene) {
		if (APP->scene->monadPanel)
			APP->scene->monadPanel->hide();
		APP->scene->updateLayout();
	}
	settings::save();
}


PRIVATE void monadPanelToggle() {
	if (monadPanelIsVisible())
		monadPanelHide();
	else
		monadPanelShow();
}


PRIVATE void monadPanelOpenGroup(const std::string& groupId) {
	if (!APP || !APP->scene || !APP->engine)
		return;
	if (!APP->scene->monadPanel)
		return;
	settings::monadPanelOpen = true;
	if (!APP->scene->monadPanel->isVisible())
		APP->scene->monadPanel->show();
	APP->scene->updateLayout();
	MonadPanel* panel = activeMonadPanel();
	if (panel) {
		if (!groupId.empty() && !APP->engine->monadGetGroupMemberIds(groupId).empty())
			panel->selectedGroupId = groupId;
		panel->snapshotDirty = true;
		panel->rebuildSnapshot();
		if (panel->selectedGroupId == groupId || groupId.empty()) {
			panel->resetGroupTransientState();
		}
		if (APP->event)
			APP->event->setSelectedWidget(panel);
	}
	settings::save();
}


PRIVATE void monadPanelOpenModule(int64_t moduleId) {
	if (!APP || !APP->engine)
		return;
	engine::Module* m = APP->engine->getModule(moduleId);
	if (!m) {
		monadPanelShow();
		return;
	}
	std::string id;
	int count = 0;
	bool sync = false;
	if (APP->engine->monadGetInfo(m, &id, &count, &sync))
		monadPanelOpenGroup(id);
	else
		monadPanelShow();
}


////////////////////
// Rack overlay
////////////////////


PRIVATE void monadPanelDrawRackOverlay(NVGcontext* vg) {
	if (!APP || !APP->engine || !APP->scene || !APP->scene->rack)
		return;
	MonadPanel* panel = activeMonadPanel();
	bool panelVisible = panel && panel->isVisible();
	if (!panelVisible && !settings::monadBadgesAlways)
		return;
	engine::Engine* engine = APP->engine;
	std::string selectedId = panel ? panel->selectedGroupId : "";
	std::string hoveredGroup = panel ? panel->hoveredGroupId : "";
	int64_t hoveredModule = panel ? panel->hoveredModuleId : -1;
	nvgSave(vg);
	nvgGlobalTint(vg, nvgRGBAf(1.f, 1.f, 1.f, 1.f));
	for (ModuleWidget* mw : APP->scene->rack->getModules()) {
		if (!mw || !mw->module)
			continue;
		std::string groupId;
		int memberCount = 0;
		bool sync = false;
		bool linked = engine->monadGetInfo(mw->module, &groupId, &memberCount, &sync) && !groupId.empty();
		bool isHoveredModule = panelVisible && hoveredModule == mw->module->id;
		if (!linked) {
			if (isHoveredModule) {
				NVGcolor color = monadGroupColor(selectedId);
				math::Rect box = mw->box;
				nvgBeginPath(vg);
				nvgRoundedRect(vg, box.pos.x - 5.f, box.pos.y - 5.f, box.size.x + 10.f, box.size.y + 10.f, 7.f);
				nvgStrokeWidth(vg, 2.5f);
				nvgStrokeColor(vg, color::alpha(color, 0.9f));
				nvgStroke(vg);
			}
			continue;
		}
		bool isSelected = panelVisible && groupId == selectedId;
		bool isHoveredGroup = panelVisible && !hoveredGroup.empty() && groupId == hoveredGroup && groupId != selectedId;
		bool alwaysBadge = !panelVisible && settings::monadBadgesAlways;
		if (!isSelected && !isHoveredGroup && !isHoveredModule && !alwaysBadge)
			continue;
		std::string name = engine->monadGetName(mw->module);
		NVGcolor color = monadGroupColor(groupId);
		float alpha = (isHoveredGroup || (isSelected && !isHoveredModule)) ? 0.85f : 1.f;
		if (!isSelected && !isHoveredGroup && !isHoveredModule && alwaysBadge)
			alpha = 0.7f;
		math::Rect box = mw->box;
		float grow = isHoveredModule ? 5.f : 3.f;
		nvgBeginPath(vg);
		nvgRoundedRect(vg, box.pos.x - grow, box.pos.y - grow, box.size.x + grow * 2.f, box.size.y + grow * 2.f, 7.f);
		nvgStrokeWidth(vg, isHoveredModule ? 3.f : 2.f);
		nvgStrokeColor(vg, color::alpha(color, alpha));
		nvgStroke(vg);
		if (isSelected || isHoveredGroup || isHoveredModule || alwaysBadge) {
			std::vector<int64_t> ids = engine->monadGetGroupMemberIds(groupId);
			bool leader = !ids.empty() && ids.front() == mw->module->id;
			std::string text = name;
			if (leader)
				text += " ★";
			float maxBadgeW = std::max(34.f, box.size.x - 4.f);
			std::string ellipsized = ui::style::ellipsize(vg, text, 9.f, ui::style::FONT_SEMIBOLD, maxBadgeW - 10.f);
			float textW = ui::style::measureText(vg, ellipsized, 9.f, ui::style::FONT_SEMIBOLD);
			float bw = std::min(maxBadgeW, textW + 10.f);
			float bh = 15.f;
			float bx = box.pos.x + 2.f;
			float by = box.pos.y + 2.f;
			drawRoundRect(vg, bx, by, bw, bh, 4.f, color::alpha(color, alpha));
			ui::style::drawText(vg, ellipsized, bx + 5.f, by + bh * 0.5f, 9.f, ui::style::FONT_SEMIBOLD,
				color::alpha(contrastTextColor(color), alpha), NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		}
	}
	nvgRestore(vg);
}


} // namespace app
} // namespace rack
