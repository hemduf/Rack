#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include <context.hpp>
#include <helpers.hpp>
#include <string.hpp>

#include <app/Theme.hpp>
#include <ui/Icon.hpp>
#include <ui/Menu.hpp>
#include <ui/MenuItem.hpp>
#include <ui/MenuOverlay.hpp>
#include <ui/ScrollWidget.hpp>
#include <ui/TextField.hpp>
#include <widget/Widget.hpp>

#include "BrowserInternal.hpp"


namespace rack {
namespace app {
namespace browser {


struct BrandListWidget;


struct BrandMenuField : ui::TextField {
	BrandListWidget* list = NULL;

	BrandMenuField() {
		box.size.y = 30.f;
	}

	int getTextPosition(math::Vec mousePos) override;
	void draw(const DrawArgs& args) override;
	void onChange(const ChangeEvent& e) override;
	void onSelectKey(const SelectKeyEvent& e) override;
	void onHide(const HideEvent& e) override;
};


struct BrandItem : ui::MenuItem {
	BrandListWidget* list = NULL;
	std::string brand;
	float fixedWidth = 0.f;
	bool keyboardSelected = false;
	bool currentBrand = false;

	void draw(const DrawArgs& args) override;
	void onAction(const ActionEvent& e) override;
	void step() override;
};


struct BrandListWidget : widget::OpaqueWidget {
	BrandMenuField* field = NULL;
	ui::ScrollWidget* scroll = NULL;
	widget::Widget* content = NULL;
	BrandItem* allBrandsItem = NULL;
	std::vector<BrandItem*> brandItems;
	std::vector<BrandItem*> visibleItems;
	std::string filter;
	int selectedIndex = -1;
	float itemWidth = 0.f;
	std::function<void(const std::string&)> onSelect;

	BrandListWidget(const std::vector<BrandMenuEntry>& entries, const std::string& currentBrand, float width, float listHeight,
	                const std::function<void(const std::string&)>& onSelect);
	void applyFilter(const std::string& query);
	void moveSelection(int delta);
	void activateSelection();
	void clearKeyboardSelection();
	void chooseBrand(const std::string& brand);
};


BrandListWidget::BrandListWidget(const std::vector<BrandMenuEntry>& entries, const std::string& currentBrand, float width, float listHeight,
                                 const std::function<void(const std::string&)>& onSelect) {
	this->onSelect = onSelect;
	box.size = math::Vec(width, 44.f + listHeight);
	const float margin = 8.f;
	field = new BrandMenuField;
	field->list = this;
	field->placeholder = string::translate("Browser.searchBrands");
	field->box.pos = math::Vec(margin, margin);
	field->box.size = math::Vec(std::max(40.f, width - margin * 2.f), 30.f);
	addChild(field);

	scroll = new ui::ScrollWidget;
	scroll->box.pos = math::Vec(0.f, 44.f);
	scroll->box.size = math::Vec(width, listHeight);
	scroll->verticalScrollbar->box.size.x = 18.f;
	addChild(scroll);

	content = new widget::Widget;
	scroll->container->addChild(content);

	itemWidth = std::max(80.f, width - scroll->verticalScrollbar->box.size.x);
	float y = 4.f;
	auto addItem = [&](const std::string& label, const std::string& brand) -> BrandItem* {
		BrandItem* item = new BrandItem;
		item->list = this;
		item->brand = brand;
		item->text = label;
		item->currentBrand = (brand.empty() && currentBrand.empty()) || (!brand.empty() && brand == currentBrand);
		item->fixedWidth = itemWidth;
		item->box.pos = math::Vec(0.f, y);
		item->box.size = math::Vec(itemWidth, BND_WIDGET_HEIGHT);
		content->addChild(item);
		y += BND_WIDGET_HEIGHT;
		return item;
	};
	allBrandsItem = addItem(string::translate("Browser.allBrands"), "");
	for (const BrandMenuEntry& entry : entries) {
		BrandItem* item = addItem(string::f("%s (%d)", entry.name.c_str(), entry.count), entry.name);
		item->disabled = !entry.enabled;
		brandItems.push_back(item);
	}
	applyFilter("");
}


void BrandListWidget::clearKeyboardSelection() {
	for (BrandItem* item : visibleItems)
		item->keyboardSelected = false;
	selectedIndex = -1;
}


void BrandListWidget::applyFilter(const std::string& query) {
	filter = string::trim(query);
	clearKeyboardSelection();
	visibleItems.clear();
	float y = 4.f;
	if (allBrandsItem) {
		allBrandsItem->box.pos = math::Vec(0.f, y);
		allBrandsItem->show();
		if (filter.empty())
			visibleItems.push_back(allBrandsItem);
		y += BND_WIDGET_HEIGHT;
	}
	for (BrandItem* item : brandItems) {
		bool match = brandMatchesFilter(item->brand, filter);
		if (match) {
			item->box.pos = math::Vec(0.f, y);
			item->show();
			visibleItems.push_back(item);
			y += BND_WIDGET_HEIGHT;
		}
		else {
			item->hide();
		}
	}
	if (content)
		content->box.size = math::Vec(itemWidth, y + 4.f);
	selectedIndex = -1;
	if (scroll)
		scroll->offset = math::Vec();
}


void BrandListWidget::moveSelection(int delta) {
	if (visibleItems.empty())
		return;
	if (selectedIndex >= 0) {
		if (selectedIndex < (int) visibleItems.size())
			visibleItems[selectedIndex]->keyboardSelected = false;
	}
	if (selectedIndex < 0)
		selectedIndex = delta > 0 ? 0 : (int) visibleItems.size() - 1;
	else
		selectedIndex = math::clamp(selectedIndex + delta, 0, (int) visibleItems.size() - 1);
	BrandItem* item = visibleItems[selectedIndex];
	item->keyboardSelected = true;
	if (scroll)
		scroll->scrollTo(item->box);
}


void BrandListWidget::activateSelection() {
	BrandItem* target = NULL;
	if (selectedIndex >= 0 && selectedIndex < (int) visibleItems.size())
		target = visibleItems[selectedIndex];
	if (!target && !filter.empty()) {
		for (BrandItem* item : visibleItems) {
			if (!item->brand.empty() && !item->disabled) {
				target = item;
				break;
			}
		}
	}
	if (!target && !visibleItems.empty())
		target = visibleItems.front();
	if (!target && !filter.empty())
		target = allBrandsItem;
	if (target && !target->disabled)
		target->doAction(true);
}


void BrandListWidget::chooseBrand(const std::string& brand) {
	if (onSelect)
		onSelect(brand);
}


int BrandMenuField::getTextPosition(math::Vec mousePos) {
	return chromeTextFieldPos(*this, mousePos, box, 30.f, 10.f);
}


void BrandMenuField::draw(const DrawArgs& args) {
	bool selected = APP && APP->event && APP->event->getSelectedWidget() == this;
	bool hover = APP && APP->event && APP->event->getHoveredWidget() == this;
	drawChromeTextField(args.vg, math::Rect(math::Vec(), box.size), *this, "search", 30.f, 10.f, selected, hover, false, false);
}


void BrandMenuField::onChange(const ChangeEvent& e) {
	if (list)
		list->applyFilter(text);
}


void BrandMenuField::onSelectKey(const SelectKeyEvent& e) {
	if (e.action == GLFW_PRESS || e.action == GLFW_REPEAT) {
		if (e.isKeyCommand(GLFW_KEY_ESCAPE)) {
			ui::MenuOverlay* overlay = getAncestorOfType<ui::MenuOverlay>();
			if (overlay)
				overlay->requestDelete();
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_DOWN)) {
			if (list)
				list->moveSelection(1);
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_UP)) {
			if (list)
				list->moveSelection(-1);
			e.consume(this);
			return;
		}
		if (e.isKeyCommand(GLFW_KEY_ENTER) || e.isKeyCommand(GLFW_KEY_KP_ENTER)) {
			if (list)
				list->activateSelection();
			e.consume(this);
			return;
		}
	}
	if (!e.getTarget())
		ui::TextField::onSelectKey(e);
}


void BrandMenuField::onHide(const HideEvent& e) {
	if (APP && APP->event && APP->event->getSelectedWidget() == this)
		APP->event->setSelectedWidget(NULL);
	ui::TextField::onHide(e);
}


void BrandItem::draw(const DrawArgs& args) {
	const theme::Palette& p = theme::palette();
	bool hover = APP && APP->event && APP->event->getHoveredWidget() == this;
	bool activeRow = keyboardSelected || hover;
	if (activeRow) {
		nvgBeginPath(args.vg);
		nvgRoundedRect(args.vg, 3.f, 1.f, std::max(0.f, box.size.x - 6.f), std::max(0.f, box.size.y - 2.f), 5.f);
		nvgFillColor(args.vg, hover ? p.controlHover : p.accentSoft);
		nvgFill(args.vg);
	}
	NVGcolor textColor = disabled ? color::alpha(p.muted, 0.45f) : p.text;
	float checkW = 20.f;
	float maxW = std::max(0.f, box.size.x - 20.f - checkW);
	int weight = disabled ? B_FONT_REGULAR : B_FONT_MEDIUM;
	std::string label = browserEllipsize(args.vg, text, 11.5f, weight, maxW);
	browserText(args.vg, label, 10.f, box.size.y * 0.5f, 11.5f, weight, textColor);
	if (currentBrand) {
		ui::drawIcon(args.vg, "check", math::Vec(std::max(10.f, box.size.x - 20.f), (box.size.y - 12.f) * 0.5f), 12.f,
			disabled ? color::alpha(p.muted, 0.45f) : p.accent);
	}
}


void BrandItem::onAction(const ActionEvent& e) {
	// Close the brand menu even when Ctrl/Cmd is held so the menu never keeps
	// stale checkmarks/counts after the browser filters refresh.
	e.consume(this);
	if (list)
		list->chooseBrand(brand);
}


void BrandItem::step() {
	if (fixedWidth > 0.f) {
		box.size.x = fixedWidth;
		box.size.y = BND_WIDGET_HEIGHT;
	}
	Widget::step();
}


ui::Menu* createBrandMenu(const std::vector<BrandMenuEntry>& entries, const std::string& currentBrand, math::Vec pos,
                          float menuWidth, float listHeight, const std::function<void(const std::string&)>& onSelect) {
	ui::Menu* menu = createMenu();
	menu->box.pos = pos;
	menu->box.size.x = menuWidth;
	BrandListWidget* list = new BrandListWidget(entries, currentBrand, menuWidth, listHeight, onSelect);
	menu->addChild(list);
	if (APP && APP->event && list->field)
		APP->event->setSelectedWidget(list->field);
	return menu;
}


} // namespace browser
} // namespace app
} // namespace rack
