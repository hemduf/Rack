#include "plugin.hpp"
#include "NodalViews.hpp"


namespace rack {
namespace core {


static const int MAX_CHANNELS = 128;


struct MIDIMap : Module {
	enum ParamIds {
		NUM_PARAMS
	};
	enum InputIds {
		NUM_INPUTS
	};
	enum OutputIds {
		NUM_OUTPUTS
	};
	enum LightIds {
		NUM_LIGHTS
	};

	midi::InputQueue midiInput;

	bool smooth;
	/** Number of maps */
	int mapLen = 0;
	/** The mapped CC number of each channel */
	int ccs[MAX_CHANNELS];
	/** The mapped param handle of each channel */
	ParamHandle paramHandles[MAX_CHANNELS];

	/** Channel ID of the learning session */
	int learningId;
	/** Whether the CC has been set during the learning session */
	bool learnedCc;
	/** Whether the param has been set during the learning session */
	bool learnedParam;

	/** The value of each CC number */
	int8_t values[128];
	/** The smoothing processor (normalized between 0 and 1) of each channel */
	dsp::ExponentialFilter valueFilters[MAX_CHANNELS];
	bool filterInitialized[MAX_CHANNELS] = {};
	dsp::ClockDivider divider;

	MIDIMap() {
		config(NUM_PARAMS, NUM_INPUTS, NUM_OUTPUTS, NUM_LIGHTS);
		for (int id = 0; id < MAX_CHANNELS; id++) {
			paramHandles[id].color = nvgRGB(0xff, 0xff, 0x40);
			APP->engine->addParamHandle(&paramHandles[id]);
		}
		for (int i = 0; i < MAX_CHANNELS; i++) {
			valueFilters[i].setTau(1 / 30.f);
		}
		divider.setDivision(32);
		onReset();
	}

	~MIDIMap() {
		for (int id = 0; id < MAX_CHANNELS; id++) {
			APP->engine->removeParamHandle(&paramHandles[id]);
		}
	}

	void onReset() override {
		smooth = true;
		learningId = -1;
		learnedCc = false;
		learnedParam = false;
		// Use NoLock because we're already in an Engine write-lock if Engine::resetModule().
		// We also might be in the MIDIMap() constructor, which could cause problems, but when constructing, all ParamHandles will point to no Modules anyway.
		clearMaps_NoLock();
		mapLen = 1;
		for (int i = 0; i < 128; i++) {
			values[i] = -1;
		}
		midiInput.reset();
	}

	void process(const ProcessArgs& args) override {
		if (!divider.process())
			return;

		midi::Message msg;
		while (midiInput.tryPop(&msg, args.frame)) {
			processMessage(msg);
		}

		// Step channels
		for (int id = 0; id < mapLen; id++) {
			int cc = ccs[id];
			if (cc < 0)
				continue;
			// Get Module
			Module* module = paramHandles[id].module;
			if (!module)
				continue;
			// Get ParamQuantity from ParamHandle
			int paramId = paramHandles[id].paramId;
			ParamQuantity* paramQuantity = module->paramQuantities[paramId];
			if (!paramQuantity)
				continue;
			if (!paramQuantity->isBounded())
				continue;
			// Set filter from param value if filter is uninitialized
			if (!filterInitialized[id]) {
				valueFilters[id].out = paramQuantity->getScaledValue();
				filterInitialized[id] = true;
				continue;
			}
			// Check if CC has been set by the MIDI device
			if (values[cc] < 0)
				continue;
			float value = values[cc] / 127.f;

			// Detect MIDI CC buttons
			if (smooth && std::fabs(valueFilters[id].out - value) < 1.f) {
				// Smooth value with filter
				value = valueFilters[id].process(args.sampleTime * divider.getDivision(), value);
			}
			else {
				// Jump filter value, don't filter
				valueFilters[id].out = value;
			}

			// Scale and snap value based on ParamQuantity
			value = paramQuantity->fromScaled(value);
			if (paramQuantity->snapEnabled)
				value = std::round(value);
			// Set param value without Engine smoothing, since it is already filtered.
			APP->engine->setParamValue(module, paramId, value);
		}
	}

	void processMessage(const midi::Message& msg) {
		// DEBUG("MIDI: %01x %01x %02x %02x", msg.getStatus(), msg.getChannel(), msg.getNote(), msg.getValue());

		switch (msg.getStatus()) {
			// cc
			case 0xb: {
				processCC(msg);
			} break;
			default: break;
		}
	}

	void processCC(const midi::Message& msg) {
		uint8_t cc = msg.getNote();
		int8_t value = msg.getValue();
		// Learn
		if (0 <= learningId && values[cc] != value) {
			ccs[learningId] = cc;
			valueFilters[learningId].reset();
			learnedCc = true;
			commitLearn();
			updateMapLen();
			refreshParamHandleText(learningId);
		}
		// Ignore negative values generated using the nonstandard 8-bit MIDI extension from the gamepad driver
		if (value < 0)
			return;
		values[cc] = value;
	}

	void clearMap(int id) {
		learningId = -1;
		ccs[id] = -1;
		APP->engine->updateParamHandle(&paramHandles[id], -1, 0, true);
		valueFilters[id].reset();
		updateMapLen();
		refreshParamHandleText(id);
	}

	void clearMaps_NoLock() {
		learningId = -1;
		for (int id = 0; id < MAX_CHANNELS; id++) {
			ccs[id] = -1;
			APP->engine->updateParamHandle_NoLock(&paramHandles[id], -1, 0, true);
			valueFilters[id].reset();
			refreshParamHandleText(id);
		}
		mapLen = 0;
	}

	void updateMapLen() {
		// Find last nonempty map
		int id;
		for (id = MAX_CHANNELS - 1; id >= 0; id--) {
			if (ccs[id] >= 0 || paramHandles[id].moduleId >= 0)
				break;
		}
		mapLen = id + 1;
		// Add an empty "Mapping..." slot
		if (mapLen < MAX_CHANNELS)
			mapLen++;
	}

	void commitLearn() {
		if (learningId < 0)
			return;
		if (!learnedCc)
			return;
		if (!learnedParam)
			return;
		// Reset learned state
		learnedCc = false;
		learnedParam = false;
		// Find next incomplete map
		while (++learningId < MAX_CHANNELS) {
			if (ccs[learningId] < 0 || paramHandles[learningId].moduleId < 0)
				return;
		}
		learningId = -1;
	}

	void enableLearn(int id) {
		if (learningId != id) {
			learningId = id;
			learnedCc = false;
			learnedParam = false;
		}
	}

	void disableLearn(int id) {
		if (learningId == id) {
			learningId = -1;
		}
	}

	void learnParam(int id, int64_t moduleId, int paramId) {
		APP->engine->updateParamHandle(&paramHandles[id], moduleId, paramId, true);
		learnedParam = true;
		commitLearn();
		updateMapLen();
	}

	void refreshParamHandleText(int id) {
		std::string text;
		if (ccs[id] >= 0)
			text = string::f("CC%02d", ccs[id]);
		else
			text = "MIDI-Map";
		paramHandles[id].text = text;
	}

	json_t* dataToJson() override {
		json_t* rootJ = json_object();

		json_t* mapsJ = json_array();
		for (int id = 0; id < mapLen; id++) {
			json_t* mapJ = json_object();
			json_object_set_new(mapJ, "cc", json_integer(ccs[id]));
			json_object_set_new(mapJ, "moduleId", json_integer(paramHandles[id].moduleId));
			json_object_set_new(mapJ, "paramId", json_integer(paramHandles[id].paramId));
			json_array_append_new(mapsJ, mapJ);
		}
		json_object_set_new(rootJ, "maps", mapsJ);

		json_object_set_new(rootJ, "smooth", json_boolean(smooth));
		json_object_set_new(rootJ, "midi", midiInput.toJson());
		return rootJ;
	}

	void dataFromJson(json_t* rootJ) override {
		// Use NoLock because we're already in an Engine write-lock.
		clearMaps_NoLock();

		json_t* mapsJ = json_object_get(rootJ, "maps");
		if (mapsJ) {
			json_t* mapJ;
			size_t mapIndex;
			json_array_foreach(mapsJ, mapIndex, mapJ) {
				json_t* ccJ = json_object_get(mapJ, "cc");
				json_t* moduleIdJ = json_object_get(mapJ, "moduleId");
				json_t* paramIdJ = json_object_get(mapJ, "paramId");
				if (!(ccJ && moduleIdJ && paramIdJ))
					continue;
				if (mapIndex >= MAX_CHANNELS)
					continue;
				ccs[mapIndex] = json_integer_value(ccJ);
				APP->engine->updateParamHandle_NoLock(&paramHandles[mapIndex], json_integer_value(moduleIdJ), json_integer_value(paramIdJ), false);
				refreshParamHandleText(mapIndex);
			}
		}

		updateMapLen();

		json_t* smoothJ = json_object_get(rootJ, "smooth");
		if (smoothJ)
			smooth = json_boolean_value(smoothJ);

		json_t* midiJ = json_object_get(rootJ, "midi");
		if (midiJ)
			midiInput.fromJson(midiJ);
	}
};


struct MIDIMapChoice : LedDisplayChoice {
	MIDIMap* module;
	int id;
	int disableLearnFrames = -1;

	void setModule(MIDIMap* module) {
		this->module = module;
	}

	void onButton(const ButtonEvent& e) override {
		e.stopPropagating();
		if (!module)
			return;

		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_LEFT) {
			e.consume(this);
		}

		if (e.action == GLFW_PRESS && e.button == GLFW_MOUSE_BUTTON_RIGHT) {
			module->clearMap(id);
			e.consume(this);
		}
	}

	void onSelect(const SelectEvent& e) override {
		if (!module)
			return;

		ScrollWidget* scroll = getAncestorOfType<ScrollWidget>();
		scroll->scrollTo(box);

		// Reset touchedParam
		APP->scene->rack->touchedParam = NULL;
		module->enableLearn(id);
	}

	void onDeselect(const DeselectEvent& e) override {
		if (!module)
			return;
		// Check if a ParamWidget was touched
		ParamWidget* touchedParam = APP->scene->rack->touchedParam;
		if (touchedParam) {
			APP->scene->rack->touchedParam = NULL;
			int64_t moduleId = touchedParam->module->id;
			int paramId = touchedParam->paramId;
			module->learnParam(id, moduleId, paramId);
		}
		else {
			module->disableLearn(id);
		}
	}

	void step() override {
		if (!module)
			return;

		// Set bgColor and selected state
		if (module->learningId == id) {
			bgColor = color;
			bgColor.a = 0.15;

			// HACK
			if (APP->event->selectedWidget != this)
				APP->event->setSelectedWidget(this);
		}
		else {
			bgColor = nvgRGBA(0, 0, 0, 0);

			// HACK
			if (APP->event->selectedWidget == this)
				APP->event->setSelectedWidget(NULL);
		}

		// Set text
		text = "";
		if (module->ccs[id] >= 0) {
			text += string::f("CC%02d: ", module->ccs[id]);
		}
		if (module->paramHandles[id].moduleId >= 0) {
			text += getParamName();
		}
		if (module->ccs[id] < 0 && module->paramHandles[id].moduleId < 0) {
			if (module->learningId == id) {
				text = "Mapping...";
			}
			else {
				text = "Unmapped";
			}
		}

		// Set text color
		if ((module->ccs[id] >= 0 && module->paramHandles[id].moduleId >= 0) || module->learningId == id) {
			color.a = 1.0;
		}
		else {
			color.a = 0.5;
		}
	}

	std::string getParamName() {
		if (!module)
			return "";
		if (id >= module->mapLen)
			return "";
		ParamHandle* paramHandle = &module->paramHandles[id];
		if (paramHandle->moduleId < 0)
			return "";
		ModuleWidget* mw = APP->scene->rack->getModule(paramHandle->moduleId);
		if (!mw)
			return "";
		// Get the Module from the ModuleWidget instead of the ParamHandle.
		// I think this is more elegant since this method is called in the app world instead of the engine world.
		Module* m = mw->module;
		if (!m)
			return "";
		int paramId = paramHandle->paramId;
		if (paramId >= (int) m->params.size())
			return "";
		ParamQuantity* paramQuantity = m->paramQuantities[paramId];
		std::string s;
		s += paramQuantity->name;
		s += " (";
		s += mw->model->name;
		s += ")";
		return s;
	}
};


struct MIDIMapDisplay : MidiDisplay {
	MIDIMap* module;
	ScrollWidget* scroll;
	MIDIMapChoice* choices[MAX_CHANNELS];
	LedDisplaySeparator* separators[MAX_CHANNELS];

	void setModule(MIDIMap* module) {
		this->module = module;

		scroll = new ScrollWidget;
		scroll->box.pos = channelChoice->box.getBottomLeft();
		scroll->box.size.x = box.size.x;
		scroll->box.size.y = box.size.y - scroll->box.pos.y;
		addChild(scroll);

		LedDisplaySeparator* separator = createWidget<LedDisplaySeparator>(scroll->box.pos);
		separator->box.size.x = box.size.x;
		addChild(separator);
		separators[0] = separator;

		Vec pos;
		for (int id = 0; id < MAX_CHANNELS; id++) {
			if (id > 0) {
				LedDisplaySeparator* separator = createWidget<LedDisplaySeparator>(pos);
				separator->box.size.x = box.size.x;
				scroll->container->addChild(separator);
				separators[id] = separator;
			}

			MIDIMapChoice* choice = createWidget<MIDIMapChoice>(pos);
			choice->box.size.x = box.size.x;
			choice->id = id;
			choice->setModule(module);
			scroll->container->addChild(choice);
			choices[id] = choice;

			pos = choice->box.getBottomLeft();
		}
	}

	void step() override {
		if (module) {
			int mapLen = module->mapLen;
			for (int id = 0; id < MAX_CHANNELS; id++) {
				choices[id]->visible = (id < mapLen);
				separators[id]->visible = (id < mapLen);
			}
		}

		MidiDisplay::step();
	}
};


struct MIDIMapWidget : ModuleWidget {
	MIDIMapWidget(MIDIMap* module) {
		setModule(module);
		setPanel(createPanel(asset::system("res/Core/MIDIMap.svg"), asset::system("res/Core/MIDIMap-dark.svg")));

		addChild(createWidget<ThemedScrew>(Vec(RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ThemedScrew>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, 0)));
		addChild(createWidget<ThemedScrew>(Vec(RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));
		addChild(createWidget<ThemedScrew>(Vec(box.size.x - 2 * RACK_GRID_WIDTH, RACK_GRID_HEIGHT - RACK_GRID_WIDTH)));

		MIDIMapDisplay* display = createWidget<MIDIMapDisplay>(mm2px(Vec(0.0, 12.869)));
		display->box.size = mm2px(Vec(50.8, 105.059));
		display->setMidiPort(module ? &module->midiInput : NULL);
		display->setModule(module);
		addChild(display);
	}

	void appendContextMenu(Menu* menu) override {
		MIDIMap* module = dynamic_cast<MIDIMap*>(this->module);

		menu->addChild(new MenuSeparator);

		menu->addChild(createBoolPtrMenuItem("Smooth CC", "", &module->smooth));
	}
};


namespace nodal {


static void drawMidiMapMini(NVGcontext* vg, float w, float h, MIDIMap* m) {
	nvgSave(vg);
	nvgIntersectScissor(vg, 0.f, 0.f, w, h);
	const MiniPalette p = palette();

	const float topH = 22.f;
	int mapped = 0;
	for (int id = 0; id < m->mapLen; id++) {
		if (m->ccs[id] >= 0 && m->paramHandles[id].moduleId >= 0)
			mapped++;
	}
	drawHeaderStrip(vg, 0.f, 0.f, w, topH, "MIDI MAP", p.yellow,
		mapped > 0 ? p.yellow : lcdTextDim(), mapped > 0,
		mapped > 0 ? string::f("%d MAPPED", mapped) : "EMPTY", mapped > 0 ? p.yellow : lcdTextDim());

	const float rowH = 44.f;
	float listY = topH + 6.f;
	float avail = h - listY - 4.f;
	int rows = (int) std::floor(avail / rowH);
	if (rows < 1)
		rows = 1;
	bool overflow = m->mapLen > rows;
	if (overflow && rows > 1)
		rows--;
	float listH = rows * rowH;
	lcdPanel(vg, 0.f, listY, w, listH, 3.f);

	for (int id = 0; id < rows; id++) {
		float ry = listY + id * rowH;
		bool learn = m->learningId == id;
		bool hasCc = m->ccs[id] >= 0;
		ParamHandle& ph = m->paramHandles[id];
		bool hasParam = ph.moduleId >= 0;
		if (id > 0) {
			nvgBeginPath(vg);
			nvgMoveTo(vg, 6.f, ry + 0.5f);
			nvgLineTo(vg, w - 6.f, ry + 0.5f);
			nvgStrokeWidth(vg, 1.f);
			nvgStrokeColor(vg, nvgRGBAf(1.f, 1.f, 1.f, 0.06f));
			nvgStroke(vg);
		}
		if (learn)
			rect(vg, 3.f, ry + 2.f, w - 6.f, rowH - 4.f, 2.f, alpha(p.yellow, 0.10f), alpha(p.yellow, 0.65f), 1.f);

		// CC badge
		float badgeX = 7.f;
		float badgeY = ry + 7.f;
		float badgeW = 52.f;
		float badgeH = rowH - 14.f;
		rect(vg, badgeX, badgeY, badgeW, badgeH, 2.f, nvgRGBAf(1.f, 1.f, 1.f, 0.06f), nvgRGBAf(1.f, 1.f, 1.f, 0.08f), 1.f);
		std::string ccText;
		if (hasCc)
			ccText = string::f("CC %d", m->ccs[id]);
		else if (learn && !m->learnedCc)
			ccText = "CC ??";
		else
			ccText = "CC --";
		NVGcolor ccColor = hasCc ? p.yellow : (learn ? p.yellow : lcdTextDim());
		text(vg, ccText, badgeX + badgeW * 0.5f, badgeY + badgeH * 0.5f + 0.5f, 11.f, ccColor,
			NVG_ALIGN_CENTER | NVG_ALIGN_MIDDLE, true);

		// Parameter name and value
		std::string paramName;
		std::string valueText;
		float paramValue = 0.f;
		if (hasParam && APP && APP->scene && APP->scene->rack) {
			app::ModuleWidget* mw = APP->scene->rack->getModule(ph.moduleId);
			if (mw && mw->module && ph.paramId >= 0 && ph.paramId < (int) mw->module->paramQuantities.size()) {
				engine::ParamQuantity* pq = mw->module->paramQuantities[ph.paramId];
				if (pq) {
					std::string modelName = mw->model ? mw->model->name : "";
					paramName = pq->name;
					if (!modelName.empty())
						paramName += " (" + modelName + ")";
					paramValue = math::clamp(pq->getScaledValue(), 0.f, 1.f);
					valueText = pq->getDisplayValueString() + pq->getUnit();
				}
			}
		}

		float textX = badgeX + badgeW + 7.f;
		float textW = w - textX - 8.f;
		if (learn && !m->learnedParam) {
			text(vg, ellipsize(vg, "Learn: move CC / touch param", 9.f, textW), textX, ry + 15.f, 9.f, p.yellow,
				NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		}
		else if (hasParam && !paramName.empty()) {
			std::string val = ellipsize(vg, valueText, 8.5f, textW * 0.42f, true);
			float valW = val.empty() ? 0.f : measure(vg, val, 8.5f, true) + 6.f;
			text(vg, ellipsize(vg, paramName, 9.5f, textW - valW), textX, ry + 15.f, 9.5f, lcdTextBright(),
				NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
			if (!val.empty())
				text(vg, val, w - 8.f, ry + 15.f, 8.5f, lcdTextDim(), NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, true);
		}
		else if (learn) {
			text(vg, ellipsize(vg, "Waiting for mapping...", 9.f, textW), textX, ry + 15.f, 9.f, p.yellow,
				NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		}
		else {
			text(vg, "Unmapped", textX, ry + 15.f, 9.5f, lcdTextDim(),
				NVG_ALIGN_LEFT | NVG_ALIGN_MIDDLE);
		}

		// Value bar
		float barY = ry + rowH - 14.f;
		NVGcolor barColor = learn ? p.yellow : (hasParam ? p.yellow : alpha(lcdTextDim(), 0.35f));
		bar(vg, textX, barY, textW, 5.f, hasParam ? paramValue : 0.f, barColor, nvgRGBAf(1.f, 1.f, 1.f, 0.09f));

		// Activity LED from incoming CC value
		bool active = false;
		if (hasCc) {
			int8_t cv = m->values[m->ccs[id]];
			active = cv >= 0 && (learn || cv != 0);
		}
		ledDot(vg, w - 12.f, ry + 10.f, 2.2f, p.yellow, active || learn);
	}

	if (overflow) {
		text(vg, string::f("+%d more", m->mapLen - rows), w - 7.f, listY + listH + 9.f, 7.5f, lcdTextDim(),
			NVG_ALIGN_RIGHT | NVG_ALIGN_MIDDLE, true);
	}

	nvgRestore(vg);
}


static void midiMapMiniView(NVGcontext* vg, float w, float h, engine::Module* module, void* data) {
	(void) data;
	drawMidiMapMini(vg, w, h, static_cast<MIDIMap*>(module));
}


} // namespace nodal


void registerMIDIMapNodalView() {
	static const int size[2] = {8, 7};
	nodal::registerView("MIDI-Map", size, nodal::midiMapMiniView);
}


Model* modelMIDIMap = createModel<MIDIMap, MIDIMapWidget>("MIDI-Map");


} // namespace core
} // namespace rack
