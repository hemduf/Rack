#include <ui/Slider.hpp>
#include <ui/Menu.hpp>
#include <ui/Style.hpp>
#include <app/Theme.hpp>

#include <algorithm>


namespace rack {
namespace ui {


static const float SENSITIVITY = 0.001f;


Slider::Slider() {
	box.size.y = 40.f;
}

void Slider::draw(const DrawArgs& args) {
	const app::theme::Palette p = app::theme::palette();
	NVGcontext* vg = args.vg;
	bool hover = APP->event->hoveredWidget == this;
	bool active = APP->event->draggedWidget == this;

	if (hover || active) {
		nvgBeginPath(vg);
		nvgRoundedRect(vg, 1.5f, 1.f, std::max(0.f, box.size.x - 3.f), std::max(0.f, box.size.y - 2.f), 4.f);
		nvgFillColor(vg, p.controlHover);
		nvgFill(vg);
	}

	float progress = quantity ? quantity->getScaledValue() : 0.f;
	std::string label = quantity ? quantity->getLabel() : "";
	std::string value = quantity ? (quantity->getDisplayValueString() + quantity->getUnit()) : "";

	float trackX = 12.f;
	float trackW = std::max(0.f, box.size.x - 24.f);
	float trackY = box.size.y - 11.f;

	if (!label.empty())
		style::drawText(vg, label, trackX, trackY - 11.f, 11.5f, style::FONT_MEDIUM, p.text);
	if (!value.empty())
		style::drawText(vg, value, box.size.x - trackX, trackY - 11.f, 11.5f, style::FONT_MEDIUM, p.muted,
			NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE);

	nvgBeginPath(vg);
	nvgRoundedRect(vg, trackX, trackY - 2.f, trackW, 4.f, 2.f);
	nvgFillColor(vg, p.controlBg);
	nvgFill(vg);

	progress = math::clamp(progress, 0.f, 1.f);
	float fillW = std::max(4.f, trackW * progress);
	nvgBeginPath(vg);
	nvgRoundedRect(vg, trackX, trackY - 2.f, std::min(trackW, fillW), 4.f, 2.f);
	nvgFillColor(vg, p.accent);
	nvgFill(vg);

	float knobX = trackX + math::clamp(trackW * progress, 5.f, trackW - 5.f);
	nvgBeginPath(vg);
	nvgCircle(vg, knobX, trackY, active ? 7.f : 6.5f);
	nvgFillColor(vg, p.text);
	nvgFill(vg);
}

void Slider::onDragStart(const DragStartEvent& e) {
	if (e.button != GLFW_MOUSE_BUTTON_LEFT)
		return;

	APP->window->cursorLock();
}

void Slider::onDragMove(const DragMoveEvent& e) {
	if (quantity) {
		quantity->moveScaledValue(SENSITIVITY * e.mouseDelta.x);
	}
}

void Slider::onDragEnd(const DragEndEvent& e) {
	APP->window->cursorUnlock();
}

void Slider::onDoubleClick(const DoubleClickEvent& e) {
	if (quantity)
		quantity->reset();
}


} // namespace ui
} // namespace rack
