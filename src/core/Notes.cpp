#include "plugin.hpp"
#include "NodalViews.hpp"


namespace rack {
namespace core {


struct NotesModule : Module {
	std::string text;
	bool dirty = false;

	void onReset() override {
		text = "";
		dirty = true;
	}

	void fromJson(json_t* rootJ) override {
		Module::fromJson(rootJ);
		// In <1.0, module used "text" property at root level.
		json_t* textJ = json_object_get(rootJ, "text");
		if (textJ)
			text = json_string_value(textJ);
		dirty = true;
	}

	json_t* dataToJson() override {
		json_t* rootJ = json_object();
		json_object_set_new(rootJ, "text", json_stringn(text.c_str(), text.size()));
		return rootJ;
	}

	void dataFromJson(json_t* rootJ) override {
		json_t* textJ = json_object_get(rootJ, "text");
		if (textJ)
			text = json_string_value(textJ);
		dirty = true;
	}
};


struct NotesTextField : LedDisplayTextField {
	NotesModule* module;

	void step() override {
		LedDisplayTextField::step();
		if (module && module->dirty) {
			setText(module->text);
			module->dirty = false;
		}
	}

	void onChange(const ChangeEvent& e) override {
		if (module)
			module->text = getText();
	}
};


struct NotesDisplay : LedDisplay {
	void setModule(NotesModule* module) {
		NotesTextField* textField = createWidget<NotesTextField>(Vec(0, 0));
		textField->box.size = box.size;
		textField->multiline = true;
		textField->module = module;
		addChild(textField);
	}
};


struct NotesWidget : ModuleWidget {
	NotesWidget(NotesModule* module) {
		setModule(module);
		setPanel(createPanel(asset::system("res/Core/Notes.svg"), asset::system("res/Core/Notes-dark.svg")));

		addChild(createWidget<ThemedScrew>(Vec(RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ThemedScrew>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ThemedScrew>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
		addChild(createWidget<ThemedScrew>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

		NotesDisplay* notesDisplay = createWidget<NotesDisplay>(mm2px(Vec(0.0, 12.869)));
		notesDisplay->box.size = mm2px(Vec(81.28, 105.059));
		notesDisplay->setModule(module);
		addChild(notesDisplay);
	}
};


namespace nodal {


static size_t utf8CodepointLength(unsigned char c) {
	if (c < 0x80)
		return 1;
	if ((c & 0xE0) == 0xC0)
		return 2;
	if ((c & 0xF0) == 0xE0)
		return 3;
	if ((c & 0xF8) == 0xF0)
		return 4;
	return 1;
}


static void drawNotesMini(NVGcontext* vg, float w, float h, NotesModule* m) {
	nvgSave(vg);
	nvgIntersectScissor(vg, 0.f, 0.f, w, h);
	const MiniPalette p = palette();

	lcdPanel(vg, 0.f, 0.f, w, h, 3.f);

	const float pad = 8.f;
	float fs = math::clamp(std::min(w, h) * 0.042f, 10.f, 14.f);
	float lineH = fs * 1.34f;
	float maxW = w - pad * 2.f;
	float charW = measure(vg, "M", fs, true);
	if (charW < 1.f)
		charW = fs * 0.55f;
	int maxChars = std::max(1, (int) std::floor(maxW / charW));
	int maxLines = std::max(1, (int) std::floor((h - pad * 2.f) / lineH));

	std::string raw = m ? m->text : "";
	if (raw.empty()) {
		text(vg, "No notes", w * 0.5f, h * 0.5f, fs, alpha(lcdTextDim(), 0.65f),
			NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE);
		nvgRestore(vg);
		return;
	}

	std::vector<std::string> lines;
	size_t pos = 0;
	while (pos <= raw.size() && (int) lines.size() <= maxLines + 1) {
		size_t nl = raw.find('\n', pos);
		std::string line = (nl == std::string::npos) ? raw.substr(pos) : raw.substr(pos, nl - pos);
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (line.empty()) {
			lines.push_back("");
		}
		else {
			int count = 0;
			std::string chunk;
			size_t i = 0;
			while (i < line.size()) {
				size_t len = std::min(utf8CodepointLength((unsigned char) line[i]), line.size() - i);
				if (count >= maxChars) {
					lines.push_back(chunk);
					chunk.clear();
					count = 0;
					if ((int) lines.size() > maxLines + 1)
						break;
				}
				chunk.append(line, i, len);
				i += len;
				count++;
			}
			if (!chunk.empty())
				lines.push_back(chunk);
		}
		if (nl == std::string::npos)
			break;
		pos = nl + 1;
	}

	bool overflow = (int) lines.size() > maxLines;
	int drawLines = std::min((int) lines.size(), maxLines);
	for (int i = 0; i < drawLines; i++) {
		float y = pad + i * lineH + lineH * 0.5f;
		std::string s = lines[i];
		if (overflow && i == drawLines - 1) {
			int limit = std::max(1, maxChars - 1);
			if ((int) s.size() > limit)
				s = s.substr(0, limit);
			s += "\u2026";
		}
		text(vg, s, pad, y, fs, p.yellow, NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE, true);
	}
	if (overflow) {
		float bx = w - 14.f;
		float by = h - 12.f;
		nvgBeginPath(vg);
		nvgMoveTo(vg, bx, by);
		nvgLineTo(vg, bx + 8.f, by);
		nvgLineTo(vg, bx + 4.f, by + 5.f);
		nvgClosePath(vg);
		nvgFillColor(vg, p.yellow);
		nvgFill(vg);
	}

	nvgRestore(vg);
}


static void notesMiniView(NVGcontext* vg, float w, float h, engine::Module* module, void* data) {
	(void) data;
	drawNotesMini(vg, w, h, static_cast<NotesModule*>(module));
}


} // namespace nodal


void registerNotesNodalView() {
	static const int size[2] = {8, 6};
	nodal::registerView("Notes", size, nodal::notesMiniView);
}


Model* modelNotes = createModel<NotesModule, NotesWidget>("Notes");


} // namespace core
} // namespace rack
