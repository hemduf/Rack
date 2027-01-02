#include <app/Toast.hpp>
#include <app/Scene.hpp>
#include <app/Theme.hpp>
#include <ui/Style.hpp>
#include <widget/OpaqueWidget.hpp>
#include <context.hpp>
#include <history.hpp>
#include <string.hpp>
#include <system.hpp>
#include <window/Window.hpp>

#include <algorithm>


namespace rack {
namespace app {


struct ToastWidget : widget::OpaqueWidget {
	std::string message;
	const history::Action* undoAction = NULL;
	double shownAt = -1.0;

	void show(const std::string& text, const std::string& actionName) {
		message = text;
		undoAction = NULL;
		if (!actionName.empty() && APP && APP->history && APP->history->canUndo() && APP->history->actionIndex > 0) {
			history::Action* top = APP->history->actions[APP->history->actionIndex - 1];
			if (top && top->name == actionName)
				undoAction = top;
		}
		shownAt = system::getTime();
		Widget::show();
	}

	void dismiss() {
		message.clear();
		undoAction = NULL;
		shownAt = -1.0;
		hide();
	}

	bool canUndo() const {
		if (!undoAction || !APP || !APP->history || !APP->history->canUndo() || APP->history->actionIndex <= 0)
			return false;
		return APP->history->actions[APP->history->actionIndex - 1] == undoAction;
	}

	math::Rect undoButtonRect(NVGcontext* vg) const {
		if (!canUndo())
			return math::Rect();
		float w = std::max(72.f, ui::style::measureText(vg, string::translate("Monad.toast.undo"), 11.5f, ui::style::FONT_SEMIBOLD) + 20.f);
		return math::Rect(box.size.x - w - 10.f, 7.f, w, box.size.y - 14.f);
	}

	void step() override {
		if (shownAt >= 0.0) {
			bool hovered = APP && APP->event && APP->event->hoveredWidget == this;
			if (!hovered && system::getTime() - shownAt >= 6.0)
				dismiss();
		}
		if (!isVisible() || message.empty() || !APP || !APP->window || !APP->window->vg || !parent)
			return;
		NVGcontext* vg = APP->window->vg;
		bool undo = canUndo();
		float msgW = ui::style::measureText(vg, message, 12.f, ui::style::FONT_MEDIUM);
		float undoW = 0.f;
		if (undo)
			undoW = math::clamp(ui::style::measureText(vg, string::translate("Monad.toast.undo"), 11.5f, ui::style::FONT_SEMIBOLD) + 20.f, 72.f, 140.f) + 12.f;
		float width = std::min(640.f, std::max(180.f, msgW + undoW + 34.f));
		box.size = math::Vec(width, 42.f);
		math::Vec parentSize = parent->box.size;
		box.pos = math::Vec(std::max(8.f, (parentSize.x - box.size.x) * 0.5f), std::max(8.f, parentSize.y - box.size.y - 58.f));
	}

	void draw(const DrawArgs& args) override {
		if (message.empty())
			return;
		const theme::Palette p = theme::palette();
		NVGcontext* vg = args.vg;
		math::Rect r = math::Rect(math::Vec(), box.size);
		ui::style::drawShadow(vg, r, 8.f, p.shadow);
		ui::style::drawPanel(vg, math::Rect(0.5f, 0.5f, box.size.x - 1.f, box.size.y - 1.f), 8.f, p.panel, p.borderStrong);
		// Accent bar on the left.
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 2.f, 8.f, 3.f, box.size.y - 16.f, 1.5f);
		nvgFillColor(vg, p.accent);
		nvgFill(vg);

		math::Rect undoR = undoButtonRect(vg);
		float maxTextW = box.size.x - 28.f - (undoR.size.x > 0.f ? undoR.size.x + 12.f : 0.f);
		std::string label = ui::style::ellipsize(vg, message, 12.f, ui::style::FONT_MEDIUM, std::max(40.f, maxTextW));
		ui::style::drawText(vg, label, 14.f, box.size.y * 0.5f, 12.f, ui::style::FONT_MEDIUM, p.text);

		if (undoR.size.x > 0.f) {
			bool hover = undoR.contains(APP->scene ? APP->scene->getMousePos().minus(getAbsoluteOffset(math::Vec())) : math::Vec(-1.f, -1.f));
			nvgBeginPath(vg);
			nvgRoundedRect(vg, undoR.pos.x + 0.5f, undoR.pos.y + 0.5f, undoR.size.x - 1.f, undoR.size.y - 1.f, 5.f);
			nvgFillColor(vg, hover ? p.controlHover : p.controlBg);
			nvgFill(vg);
			nvgStrokeWidth(vg, 1.f);
			nvgStrokeColor(vg, hover ? p.borderStrong : p.border);
			nvgStroke(vg);
			ui::style::drawText(vg, string::translate("Monad.toast.undo"), undoR.pos.x + undoR.size.x * 0.5f, undoR.pos.y + undoR.size.y * 0.5f,
				11.5f, ui::style::FONT_SEMIBOLD, p.text, NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		}
	}

	void onButton(const ButtonEvent& e) override {
		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			if (APP && APP->window && APP->window->vg) {
				math::Rect undoR = undoButtonRect(APP->window->vg);
				if (undoR.size.x > 0.f && undoR.contains(e.pos)) {
					if (APP->history && canUndo())
						APP->history->undo();
					dismiss();
					e.consume(this);
					return;
				}
			}
			dismiss();
			e.consume(this);
			return;
		}
		OpaqueWidget::onButton(e);
	}
};


widget::Widget* createToastWidget() {
	ToastWidget* toast = new ToastWidget;
	toast->hide();
	return toast;
}


static ToastWidget* activeToast() {
	if (!APP || !APP->scene || !APP->scene->toast)
		return NULL;
	return dynamic_cast<ToastWidget*>(APP->scene->toast);
}


void toastShow(const std::string& message, const std::string& undoActionName) {
	ToastWidget* toast = activeToast();
	if (!toast)
		return;
	toast->show(message, undoActionName);
}


void toastDismiss() {
	ToastWidget* toast = activeToast();
	if (toast)
		toast->dismiss();
}


} // namespace app
} // namespace rack
