#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/common/memorystream.h"

#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstevents.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

static bool processWithNote(IPtr<IComponent>& component, IPtr<IAudioProcessor>& processor, bool sendNote, double* rmsOut) {
	IAudioProcessor* audio = processor;
	const int frames = 256;
	const int sampleRate = 48000;

	ProcessSetup setup;
	setup.processMode = kRealtime;
	setup.symbolicSampleSize = kSample32;
	setup.maxSamplesPerBlock = frames;
	setup.sampleRate = sampleRate;
	if (audio->setupProcessing(setup) != kResultOk)
		return false;
	if (component->setActive(true) != kResultOk)
		return false;
	if (audio->setProcessing(true) != kResultOk)
		return false;

	const int mainIn = 8, auxIn = 2, mainOut = 8;
	std::vector<std::vector<float>> inMain(mainIn, std::vector<float>(frames, 0.f));
	std::vector<std::vector<float>> inAux(auxIn, std::vector<float>(frames, 0.f));
	std::vector<std::vector<float>> outMain(mainOut, std::vector<float>(frames, 0.f));
	std::vector<float*> inMainPtrs(mainIn), inAuxPtrs(auxIn), outMainPtrs(mainOut);
	for (int i = 0; i < mainIn; i++) inMainPtrs[i] = inMain[i].data();
	for (int i = 0; i < auxIn; i++) inAuxPtrs[i] = inAux[i].data();
	for (int i = 0; i < mainOut; i++) outMainPtrs[i] = outMain[i].data();

	AudioBusBuffers inputs[2];
	inputs[0].numChannels = mainIn;
	inputs[0].silenceFlags = 0;
	inputs[0].channelBuffers32 = inMainPtrs.data();
	inputs[1].numChannels = auxIn;
	inputs[1].silenceFlags = 0;
	inputs[1].channelBuffers32 = inAuxPtrs.data();
	AudioBusBuffers output;
	output.numChannels = mainOut;
	output.silenceFlags = 0;
	output.channelBuffers32 = outMainPtrs.data();

	EventList events(16);
	EventList outEvents(16);

	double energy = 0.0;
	long long samples = 0;
	for (int block = 0; block < 200; block++) {
		events.clear();
		outEvents.clear();
		if (sendNote && block == 1) {
			Event e{};
			e.busIndex = 0;
			e.sampleOffset = 0;
			e.type = Event::kNoteOnEvent;
			e.noteOn.channel = 0;
			e.noteOn.pitch = 60;
			e.noteOn.velocity = 0.8f;
			events.addEvent(e);
		}
		if (sendNote && block == 120) {
			Event e{};
			e.busIndex = 0;
			e.sampleOffset = 0;
			e.type = Event::kNoteOffEvent;
			e.noteOff.channel = 0;
			e.noteOff.pitch = 60;
			e.noteOff.velocity = 0.0f;
			events.addEvent(e);
		}
		for (auto& ch : outMain)
			std::fill(ch.begin(), ch.end(), 0.f);
		ProcessData data{};
		data.processMode = kRealtime;
		data.symbolicSampleSize = kSample32;
		data.numSamples = frames;
		data.numInputs = 2;
		data.numOutputs = 1;
		data.inputs = inputs;
		data.outputs = &output;
		data.inputEvents = &events;
		data.outputEvents = &outEvents;
		if (audio->process(data) != kResultOk)
			return false;
		for (int i = 0; i < frames; i++) {
			for (int c = 0; c < mainOut; c++) {
				double v = outMain[c][i];
				energy += v * v;
				samples++;
			}
		}
	}
	if (rmsOut)
		*rmsOut = samples > 0 ? std::sqrt(energy / samples) : 0.0;

	audio->setProcessing(false);
	component->setActive(false);
	return true;
}

static bool processWithMidiCC(IPtr<IComponent>& component, IPtr<IAudioProcessor>& processor, ParamID tag,
                              double value, double* rmsOut) {
	IAudioProcessor* audio = processor;
	const int frames = 256;
	ProcessSetup setup;
	setup.processMode = kRealtime;
	setup.symbolicSampleSize = kSample32;
	setup.maxSamplesPerBlock = frames;
	setup.sampleRate = 48000;
	if (audio->setupProcessing(setup) != kResultOk)
		return false;
	if (component->setActive(true) != kResultOk)
		return false;
	if (audio->setProcessing(true) != kResultOk)
		return false;

	const int mainIn = 8, auxIn = 2, mainOut = 8;
	std::vector<std::vector<float>> inMain(mainIn, std::vector<float>(frames, 0.f));
	std::vector<std::vector<float>> inAux(auxIn, std::vector<float>(frames, 0.f));
	std::vector<std::vector<float>> outMain(mainOut, std::vector<float>(frames, 0.f));
	std::vector<float*> inMainPtrs(mainIn), inAuxPtrs(auxIn), outMainPtrs(mainOut);
	for (int i = 0; i < mainIn; i++) inMainPtrs[i] = inMain[i].data();
	for (int i = 0; i < auxIn; i++) inAuxPtrs[i] = inAux[i].data();
	for (int i = 0; i < mainOut; i++) outMainPtrs[i] = outMain[i].data();

	AudioBusBuffers inputs[2];
	inputs[0].numChannels = mainIn;
	inputs[0].channelBuffers32 = inMainPtrs.data();
	inputs[1].numChannels = auxIn;
	inputs[1].channelBuffers32 = inAuxPtrs.data();
	AudioBusBuffers output;
	output.numChannels = mainOut;
	output.channelBuffers32 = outMainPtrs.data();

	EventList events(16);
	EventList outEvents(16);
	double energy = 0.0;
	long long samples = 0;
	for (int block = 0; block < 200; block++) {
		events.clear();
		outEvents.clear();
		if (block == 1) {
			Event e{};
			e.type = Event::kNoteOnEvent;
			e.busIndex = 0;
			e.noteOn.channel = 0;
			e.noteOn.pitch = 60;
			e.noteOn.velocity = 0.8f;
			events.addEvent(e);
		}
		ParameterChanges changes(1);
		int queueIndex = 0;
		if (IParamValueQueue* queue = changes.addParameterData(tag, queueIndex)) {
			int pointIndex = 0;
			queue->addPoint(0, value, pointIndex);
		}
		ProcessData data{};
		data.processMode = kRealtime;
		data.symbolicSampleSize = kSample32;
		data.numSamples = frames;
		data.numInputs = 2;
		data.numOutputs = 1;
		data.inputs = inputs;
		data.outputs = &output;
		data.inputEvents = &events;
		data.outputEvents = &outEvents;
		data.inputParameterChanges = &changes;
		if (audio->process(data) != kResultOk)
			return false;
		for (int i = 0; i < frames; i++) {
			for (int c = 0; c < mainOut; c++) {
				double v = outMain[c][i];
				energy += v * v;
				samples++;
			}
		}
	}
	if (rmsOut)
		*rmsOut = samples > 0 ? std::sqrt(energy / samples) : 0.0;
	audio->setProcessing(false);
	component->setActive(false);
	return true;
}

int main(int argc, char** argv) {
	if (argc < 2) {
		std::fprintf(stderr, "usage: %s <RackVST3.vst3>\n", argv[0]);
		return 2;
	}
	std::string error;
	auto module = VST3::Hosting::Module::create(argv[1], error);
	if (!module) {
		std::fprintf(stderr, "Module::create failed: %s\n", error.c_str());
		return 1;
	}
	const auto& factory = module->getFactory();
	VST3::Hosting::ClassInfo selected;
	bool found = false;
	for (const auto& info : factory.classInfos()) {
		std::printf("class: %s category=%s sub=%s\n", info.name().c_str(), info.category().c_str(),
		            info.subCategoriesString().c_str());
		if (info.name() == "Rack VST3") {
			selected = info;
			found = true;
		}
	}
	if (!found) {
		std::fprintf(stderr, "Rack VST3 class not found\n");
		return 1;
	}
	auto component = factory.createInstance<IComponent>(selected.ID());
	if (!component) {
		std::fprintf(stderr, "createInstance failed\n");
		return 1;
	}
	IPtr<HostApplication> host = owned(new HostApplication());
	if (component->initialize(host) != kResultOk) {
		std::fprintf(stderr, "initialize failed\n");
		return 1;
	}
	IPtr<IEditController> controller;
	component->queryInterface(IEditController::iid, (void**)&controller);
	IPtr<IAudioProcessor> processor;
	component->queryInterface(IAudioProcessor::iid, (void**)&processor);
	if (!controller || !processor) {
		std::fprintf(stderr, "missing controller or processor\n");
		return 1;
	}
	if (argc >= 3) {
		std::ifstream file(argv[2], std::ios::binary);
		std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		if (bytes.empty()) {
			std::fprintf(stderr, "could not read state file %s\n", argv[2]);
			return 1;
		}
		MemoryStream stream;
		int32 written = 0;
		stream.write(bytes.data(), static_cast<int32>(bytes.size()), &written);
		stream.seek(0, IBStream::kIBSeekSet, nullptr);
		if (component->setState(&stream) != kResultOk) {
			std::fprintf(stderr, "setState(file) failed\n");
			return 1;
		}
		std::printf("loaded state file: %zu bytes\n", bytes.size());
	}
	std::printf("parameters: %d\n", controller->getParameterCount());
	auto printParam = [&](int index) {
		ParameterInfo info{};
		if (controller->getParameterInfo(index, info) == kResultOk) {
			std::string title;
			for (int i = 0; i < 127 && info.title[i]; i++)
				title.push_back(static_cast<char>(info.title[i]));
			String128 text{};
			controller->getParamStringByValue(info.id, 0.5, text);
			std::string value;
			for (int i = 0; i < 127 && text[i]; i++)
				value.push_back(static_cast<char>(text[i]));
			std::printf("param%d id=%u title='%s' value@0.5='%s'\n", index, (unsigned)info.id, title.c_str(), value.c_str());
		}
	};
	printParam(0);
	if (argc >= 3) {
		// Exercise mapped automation through the VST3 parameter path.
		controller->setParamNormalized(0, 0.75);
		printParam(0);
	}

	double rmsSilence = 0.0, rmsNote = 0.0;
	if (!processWithNote(component, processor, false, &rmsSilence)) {
		std::fprintf(stderr, "silent process failed\n");
		return 1;
	}
	if (!processWithNote(component, processor, true, &rmsNote)) {
		std::fprintf(stderr, "note process failed\n");
		return 1;
	}
	std::printf("rms silence=%f note=%f\n", rmsSilence, rmsNote);
	{
		double rmsSlotLow = 0.0, rmsSlotHigh = 0.0;
		if (!processWithMidiCC(component, processor, 0, 0.0, &rmsSlotLow) ||
		    !processWithMidiCC(component, processor, 0, 1.0, &rmsSlotHigh)) {
			std::fprintf(stderr, "slot automation process failed\n");
			return 1;
		}
		std::printf("rms slot0=0:%f slot0=1:%f\n", rmsSlotLow, rmsSlotHigh);
	}
	if (argc >= 3) {
		double rmsCcLow = 0.0, rmsCcHigh = 0.0;
		if (!processWithMidiCC(component, processor, 0x10000, 0.0, &rmsCcLow) ||
		    !processWithMidiCC(component, processor, 0x10000, 1.0, &rmsCcHigh)) {
			std::fprintf(stderr, "MIDI CC process failed\n");
			return 1;
		}
		std::printf("rms CC0=0:%f CC0=127:%f\n", rmsCcLow, rmsCcHigh);
	}

	// State round-trip.
	MemoryStream stream;
	if (component->getState(&stream) != kResultOk || stream.getSize() == 0) {
		std::fprintf(stderr, "getState failed (size=%lld)\n", (long long)stream.getSize());
		return 1;
	}
	std::printf("state size: %lld\n", (long long)stream.getSize());
	if (const char* stateOut = std::getenv("RACK_VST3_STATE_OUT")) {
		std::ofstream out(stateOut, std::ios::binary);
		out.write(stream.getData(), static_cast<std::streamsize>(stream.getSize()));
		if (!out)
			std::fprintf(stderr, "could not write state file %s\n", stateOut);
	}
	stream.seek(0, IBStream::kIBSeekSet, nullptr);
	auto component2 = factory.createInstance<IComponent>(selected.ID());
	if (!component2 || component2->initialize(host) != kResultOk) {
		std::fprintf(stderr, "second instance init failed\n");
		return 1;
	}
	if (component2->setState(&stream) != kResultOk) {
		std::fprintf(stderr, "setState failed\n");
		return 1;
	}
	MemoryStream stream2;
	if (component2->getState(&stream2) != kResultOk || stream2.getSize() == 0) {
		std::fprintf(stderr, "second getState failed\n");
		return 1;
	}
	std::printf("state2 size: %lld\n", (long long)stream2.getSize());
	component2->terminate();
	component->terminate();
	std::printf("smoke test OK\n");
	return 0;
}
