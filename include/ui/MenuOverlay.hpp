#pragma once
#include <widget/OpaqueWidget.hpp>
#include <ui/common.hpp>


namespace rack {
namespace ui {


/** Deletes itself from parent when clicked */
struct MenuOverlay : widget::OpaqueWidget {
	NVGcolor bgColor;

	MenuOverlay();
	void draw(const DrawArgs& args) override;
	void step() override;
	void onButton(const ButtonEvent& e) override;
	void onHoverKey(const HoverKeyEvent& e) override;
	void onAction(const ActionEvent& e) override;
	/** Returns false for docked, non-modal overlays (like a pinned browser). */
	virtual bool isModal() const {
		return true;
	}
	/** Called on Left/Right when the focused menu has no submenu to leave.
	Subclasses (like the menu bar overlay) can switch top-level menus.
	*/
	virtual bool onMenuKeySwitch(int key) {
		return false;
	}
};


} // namespace ui
} // namespace rack
