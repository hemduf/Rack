// ABI/state round-trip fixture for the Rack VST3 adapter.
//
// Verifies the stable VST3 class UIDs, parameter/MIDI-mapping contract,
// RKV3 v1/v2/v3 backward-compatible decoding, v3 view-state round-trip and
// rejection of corrupt state without destroying the live patch.
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/common/memorystream.h"

#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

constexpr uint32_t kStateMagic = 0x33564B52; // "RKV3"

struct Binding {
	uint32_t slot = 0;
	uint64_t moduleId = 0;
	uint32_t paramId = 0;
	bool operator==(const Binding& other) const {
		return slot == other.slot && moduleId == other.moduleId && paramId == other.paramId;
	}
	bool operator!=(const Binding& other) const { return !(*this == other); }
};

struct ParsedState {
	uint32_t version = 0;
	bool hasSize = false;
	uint32_t width = 1024;
	uint32_t height = 720;
	double zoom = 1.0;
	double scrollX = 0.0;
	double scrollY = 0.0;
	std::vector<Binding> bindings;
	std::vector<uint8_t> archive;
};

bool readU32(const std::vector<uint8_t>& data, size_t* offset, uint32_t* value) {
	if (*offset + 4 > data.size())
		return false;
	const uint8_t* p = data.data() + *offset;
	*value = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
	         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
	*offset += 4;
	return true;
}

bool readU64(const std::vector<uint8_t>& data, size_t* offset, uint64_t* value) {
	if (*offset + 8 > data.size())
		return false;
	const uint8_t* p = data.data() + *offset;
	uint64_t result = 0;
	for (int i = 0; i < 8; i++)
		result |= static_cast<uint64_t>(p[i]) << (8 * i);
	*offset += 8;
	*value = result;
	return true;
}

bool readF64(const std::vector<uint8_t>& data, size_t* offset, double* value) {
	uint64_t bits = 0;
	if (!readU64(data, offset, &bits))
		return false;
	std::memcpy(value, &bits, sizeof(*value));
	return true;
}

void writeU32(std::vector<uint8_t>* out, uint32_t value) {
	out->push_back(static_cast<uint8_t>(value & 0xff));
	out->push_back(static_cast<uint8_t>((value >> 8) & 0xff));
	out->push_back(static_cast<uint8_t>((value >> 16) & 0xff));
	out->push_back(static_cast<uint8_t>((value >> 24) & 0xff));
}

void writeU64(std::vector<uint8_t>* out, uint64_t value) {
	for (int i = 0; i < 8; i++)
		out->push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xff));
}

void writeF64(std::vector<uint8_t>* out, double value) {
	uint64_t bits = 0;
	std::memcpy(&bits, &value, sizeof(bits));
	writeU64(out, bits);
}

bool parseState(const std::vector<uint8_t>& data, ParsedState* out) {
	if (!out)
		return false;
	*out = ParsedState();
	size_t offset = 0;
	uint32_t magic = 0, version = 0, archiveSize = 0;
	if (!readU32(data, &offset, &magic) || !readU32(data, &offset, &version) ||
	    !readU32(data, &offset, &archiveSize))
		return false;
	if (magic != kStateMagic || version < 1 || version > 3)
		return false;
	out->version = version;
	if (version >= 3) {
		uint32_t hasSize = 0;
		if (!readU32(data, &offset, &hasSize) || !readU32(data, &offset, &out->width) ||
		    !readU32(data, &offset, &out->height) || !readF64(data, &offset, &out->zoom) ||
		    !readF64(data, &offset, &out->scrollX) || !readF64(data, &offset, &out->scrollY))
			return false;
		out->hasSize = hasSize != 0;
	}
	if (version >= 2) {
		uint32_t count = 0;
		if (!readU32(data, &offset, &count) || count > 4096)
			return false;
		out->bindings.reserve(count);
		for (uint32_t i = 0; i < count; i++) {
			uint32_t slot = 0, paramId = 0, reserved = 0;
			uint64_t moduleId = 0;
			if (!readU32(data, &offset, &slot) || !readU64(data, &offset, &moduleId) ||
			    !readU32(data, &offset, &paramId) || !readU32(data, &offset, &reserved))
				return false;
			Binding b;
			b.slot = slot;
			b.moduleId = moduleId;
			b.paramId = paramId;
			out->bindings.push_back(b);
		}
	}
	if (offset + archiveSize > data.size())
		return false;
	out->archive.assign(data.begin() + offset, data.begin() + offset + archiveSize);
	return true;
}

std::vector<uint8_t> buildState(const ParsedState& state, uint32_t version) {
	std::vector<uint8_t> out;
	out.reserve(64 + state.bindings.size() * 20 + state.archive.size());
	writeU32(&out, kStateMagic);
	writeU32(&out, version);
	writeU32(&out, static_cast<uint32_t>(state.archive.size()));
	if (version >= 3) {
		writeU32(&out, state.hasSize ? 1u : 0u);
		writeU32(&out, state.width);
		writeU32(&out, state.height);
		writeF64(&out, state.zoom);
		writeF64(&out, state.scrollX);
		writeF64(&out, state.scrollY);
	}
	if (version >= 2) {
		writeU32(&out, static_cast<uint32_t>(state.bindings.size()));
		for (const Binding& b : state.bindings) {
			writeU32(&out, b.slot);
			writeU64(&out, b.moduleId);
			writeU32(&out, b.paramId);
			writeU32(&out, 0);
		}
	}
	out.insert(out.end(), state.archive.begin(), state.archive.end());
	return out;
}

bool writeState(IComponent* component, MemoryStream* stream, std::vector<uint8_t>* bytes) {
	if (component->getState(stream) != kResultOk || stream->getSize() <= 0)
		return false;
	const uint8_t* data = reinterpret_cast<const uint8_t*>(stream->getData());
	bytes->assign(data, data + stream->getSize());
	return true;
}

bool loadState(IComponent* component, const std::vector<uint8_t>& bytes) {
	MemoryStream stream;
	int32 written = 0;
	if (!bytes.empty())
		stream.write(const_cast<uint8_t*>(bytes.data()), static_cast<int32>(bytes.size()), &written);
	stream.seek(0, IBStream::kIBSeekSet, nullptr);
	return component->setState(&stream) == kResultOk;
}

int findActiveSlot(IEditController* controller) {
	for (int slot = 0; slot < 1024; slot++) {
		ParameterInfo info{};
		if (controller->getParameterInfo(slot, info) == kResultOk &&
		    info.id == static_cast<ParamID>(slot) && (info.flags & ParameterInfo::kCanAutomate))
			return slot;
	}
	return -1;
}

bool nearValue(double a, double b, double tolerance = 1e-2) {
	return std::isfinite(a) && std::fabs(a - b) <= tolerance;
}

} // namespace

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

	// Stable class IDs and names/categories are part of the VST3 contract.
	const FUID expectedFx(0x7B2F4A91, 0x1C3D4E5F, 0x9A6B7C8D, 0x0E1F2A3B);
	const FUID expectedInstrument(0x5D8E2B73, 0x4F6A1C90, 0x8B2D3E4F, 0x5A6C7D8E);
	bool foundFx = false, foundInstrument = false;
	for (const auto& info : factory.classInfos()) {
		FUID id = FUID::fromTUID(info.ID().data());
		if (info.name() == "Rack VST3" && info.subCategoriesString() == "Fx") {
			if (id != expectedFx) {
				std::fprintf(stderr, "Rack VST3 (Fx) UID changed\n");
				return 1;
			}
			foundFx = true;
		}
		if (info.name() == "Rack VST3 Instrument" && info.subCategoriesString() == "Instrument|Synth") {
			if (id != expectedInstrument) {
				std::fprintf(stderr, "Rack VST3 Instrument UID changed\n");
				return 1;
			}
			foundInstrument = true;
		}
	}
	if (!foundFx || !foundInstrument) {
		std::fprintf(stderr, "expected Rack VST3 classes not found\n");
		return 1;
	}

	VST3::Hosting::ClassInfo selected;
	for (const auto& info : factory.classInfos()) {
		if (info.name() == "Rack VST3") {
			selected = info;
			break;
		}
	}
	IPtr<HostApplication> host = owned(new HostApplication());
	auto makeInstance = [&](IPtr<IComponent>* componentOut, IPtr<IEditController>* controllerOut) -> bool {
		IPtr<IComponent> component = factory.createInstance<IComponent>(selected.ID());
		if (!component || component->initialize(host) != kResultOk)
			return false;
		IPtr<IEditController> controller;
		component->queryInterface(IEditController::iid, (void**)&controller);
		if (!controller)
			return false;
		*componentOut = component;
		*controllerOut = controller;
		return true;
	};

	IPtr<IComponent> component;
	IPtr<IEditController> controller;
	if (!makeInstance(&component, &controller)) {
		std::fprintf(stderr, "component initialize failed\n");
		return 1;
	}

	// Parameter contract: 1024 automation slots + hidden MIDI bank, and
	// IMidiMapping controller addressing.
	if (controller->getParameterCount() != 1024 + 16 * 130) {
		std::fprintf(stderr, "unexpected parameter count: %d\n", controller->getParameterCount());
		component->terminate();
		return 1;
	}
	ParamID midiId = 0;
	IPtr<IMidiMapping> midiMapping;
	component->queryInterface(IMidiMapping::iid, (void**)&midiMapping);
	if (!midiMapping || midiMapping->getMidiControllerAssignment(0, 0, 7, midiId) != kResultTrue ||
	    midiId != 0x10000 + 7) {
		std::fprintf(stderr, "unexpected MIDI controller mapping\n");
		component->terminate();
		return 1;
	}
	controller->setParamNormalized(0x10000 + 7, 0.5);
	if (!nearValue(controller->getParamNormalized(0x10000 + 7), 0.5, 1e-6)) {
		std::fprintf(stderr, "MIDI parameter mirror did not update\n");
		component->terminate();
		return 1;
	}

	int activeSlot = findActiveSlot(controller);
	if (activeSlot < 0) {
		std::fprintf(stderr, "no active automatable parameter slot (is Fundamental packaged?)\n");
		component->terminate();
		return 1;
	}
	controller->setParamNormalized(activeSlot, 0.25);
	if (!nearValue(controller->getParamNormalized(activeSlot), 0.25, 1e-6)) {
		std::fprintf(stderr, "slot parameter mirror did not update\n");
		component->terminate();
		return 1;
	}

	MemoryStream stream;
	std::vector<uint8_t> stateV3;
	if (!writeState(component, &stream, &stateV3)) {
		std::fprintf(stderr, "getState failed\n");
		component->terminate();
		return 1;
	}
	ParsedState parsed;
	if (!parseState(stateV3, &parsed)) {
		std::fprintf(stderr, "saved state is not valid RKV3 v3\n");
		component->terminate();
		return 1;
	}
	if (parsed.version != 3 || parsed.archive.empty() || parsed.bindings.empty()) {
		std::fprintf(stderr, "unexpected state header (version=%u archive=%zu bindings=%zu)\n",
		             parsed.version, parsed.archive.size(), parsed.bindings.size());
		component->terminate();
		return 1;
	}
	std::printf("state v3: %zu bytes, %zu bindings, %zu archive bytes\n",
	            stateV3.size(), parsed.bindings.size(), parsed.archive.size());

	// v1/v2 backward compatibility (both contain the same patch archive/mapping).
	{
		std::vector<uint8_t> v1 = buildState(parsed, 1);
		std::vector<uint8_t> v2 = buildState(parsed, 2);
		for (int testVersion = 1; testVersion <= 2; testVersion++) {
			IPtr<IComponent> c;
			IPtr<IEditController> ctl;
			if (!makeInstance(&c, &ctl)) {
				std::fprintf(stderr, "v%d instance init failed\n", testVersion);
				return 1;
			}
			const std::vector<uint8_t>& blob = testVersion == 1 ? v1 : v2;
			if (!loadState(c, blob)) {
				std::fprintf(stderr, "setState rejected RKV3 v%d fixture\n", testVersion);
				c->terminate();
				return 1;
			}
			if (!nearValue(ctl->getParamNormalized(activeSlot), 0.25, 0.03)) {
				std::fprintf(stderr, "v%d fixture lost parameter value (%f)\n",
				             testVersion, ctl->getParamNormalized(activeSlot));
				c->terminate();
				return 1;
			}
			MemoryStream outStream;
			std::vector<uint8_t> out;
			ParsedState outParsed;
			if (!writeState(c, &outStream, &out) || !parseState(out, &outParsed) ||
			    outParsed.version != 3 || outParsed.archive.empty()) {
				std::fprintf(stderr, "v%d fixture did not round-trip to v3\n", testVersion);
				c->terminate();
				return 1;
			}
			if (testVersion == 2 && !(outParsed.bindings == parsed.bindings)) {
				std::fprintf(stderr, "v2 fixture did not preserve slot bindings\n");
				c->terminate();
				return 1;
			}
			c->terminate();
		}
	}

	// v3 view-state round-trip.
	{
		ParsedState viewState = parsed;
		viewState.hasSize = true;
		viewState.width = 1280;
		viewState.height = 800;
		viewState.zoom = 1.5;
		viewState.scrollX = 12.5;
		viewState.scrollY = -3.0;
		std::vector<uint8_t> blob = buildState(viewState, 3);
		IPtr<IComponent> c;
		IPtr<IEditController> ctl;
		if (!makeInstance(&c, &ctl) || !loadState(c, blob)) {
			std::fprintf(stderr, "v3 view-state fixture load failed\n");
			return 1;
		}
		MemoryStream outStream;
		std::vector<uint8_t> out;
		ParsedState outParsed;
		if (!writeState(c, &outStream, &out) || !parseState(out, &outParsed)) {
			std::fprintf(stderr, "v3 view-state getState failed\n");
			c->terminate();
			return 1;
		}
		if (!outParsed.hasSize || outParsed.width != 1280 || outParsed.height != 800 ||
		    !nearValue(outParsed.zoom, 1.5, 1e-3) ||
		    !nearValue(outParsed.scrollX, 12.5, 1e-3) ||
		    !nearValue(outParsed.scrollY, -3.0, 1e-3)) {
			std::fprintf(stderr, "v3 view state not preserved (size=%ux%u zoom=%f scroll=%f,%f)\n",
			             outParsed.width, outParsed.height, outParsed.zoom,
			             outParsed.scrollX, outParsed.scrollY);
			c->terminate();
			return 1;
		}
		c->terminate();
	}

	// Corrupt state must be rejected atomically and keep the live patch.
	{
		IPtr<IComponent> c;
		IPtr<IEditController> ctl;
		if (!makeInstance(&c, &ctl)) {
			std::fprintf(stderr, "corrupt-state instance init failed\n");
			return 1;
		}
		ctl->setParamNormalized(activeSlot, 0.4);
		std::vector<std::vector<uint8_t>> badBlobs;
		badBlobs.push_back(std::vector<uint8_t>({0, 1, 2, 3}));
		badBlobs.push_back(std::vector<uint8_t>(stateV3.begin(), stateV3.begin() + 8));
		{
			std::vector<uint8_t> badMagic = buildState(parsed, 3);
			badMagic[0] ^= 0xff;
			badBlobs.push_back(badMagic);
		}
		{
			// Corrupt archive payload (header still valid, archive invalid).
			ParsedState bad = parsed;
			for (size_t i = 0; i < bad.archive.size(); i++)
				bad.archive[i] = static_cast<uint8_t>(bad.archive[i] ^ 0xa5);
			badBlobs.push_back(buildState(bad, 3));
		}
		for (const std::vector<uint8_t>& bad : badBlobs) {
			if (loadState(c, bad)) {
				std::fprintf(stderr, "corrupt state unexpectedly accepted\n");
				c->terminate();
				return 1;
			}
		}
		if (!nearValue(ctl->getParamNormalized(activeSlot), 0.4, 0.03)) {
			std::fprintf(stderr, "corrupt state modified the live patch (%f)\n",
			             ctl->getParamNormalized(activeSlot));
			c->terminate();
			return 1;
		}
		MemoryStream outStream;
		std::vector<uint8_t> out;
		if (!writeState(c, &outStream, &out)) {
			std::fprintf(stderr, "live state broken after rejected corrupt state\n");
			c->terminate();
			return 1;
		}
		c->terminate();
	}

	component->terminate();
	std::printf("ABI/state round-trip fixture OK\n");
	return 0;
}
