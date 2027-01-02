#include <thumbnail_internal.hpp>
#include <system_internal.hpp>

#include <app/Browser.hpp>
#include <app/CableWidget.hpp>
#include <app/ModuleWidget.hpp>
#include <app/RackWidget.hpp>
#include <app/Scene.hpp>
#include <app/SvgPanel.hpp>
#include <app/Theme.hpp>
#include <asset.hpp>
#include <audio.hpp>
#include <context.hpp>
#include <engine/Cable.hpp>
#include <engine/Engine.hpp>
#include <engine/Module.hpp>
#include <history.hpp>
#include <logger.hpp>
#include <midi.hpp>
#include <midiloopback.hpp>
#include <patch.hpp>
#include <plugin.hpp>
#include <random.hpp>
#include <settings.hpp>
#include <string.hpp>
#include <system.hpp>
#include <ui/common.hpp>
#include <widget/FramebufferWidget.hpp>
#include <widget/event.hpp>
#include <window/Window.hpp>

#include <jansson.h>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>
#include <unistd.h>

using namespace rack;
using namespace rack::app;


static int failures = 0;


static void check(bool condition, const char* message) {
	if (!condition) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		failures++;
	}
}


struct DecodedPng {
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgba;
};


static bool decodePng(const std::vector<uint8_t>& data, DecodedPng* out) {
	int w = 0, h = 0, channels = 0;
	unsigned char* pixels = stbi_load_from_memory(data.data(), (int) data.size(), &w, &h, &channels, 4);
	if (!pixels)
		return false;
	out->width = w;
	out->height = h;
	out->rgba.assign(pixels, pixels + (size_t) w * (size_t) h * 4);
	stbi_image_free(pixels);
	return w > 0 && h > 0;
}


static size_t countUniqueColors(const DecodedPng& png) {
	std::set<uint32_t> colors;
	for (size_t i = 0; i + 3 < png.rgba.size(); i += 4) {
		uint32_t c = ((uint32_t) png.rgba[i] << 16) | ((uint32_t) png.rgba[i + 1] << 8) | png.rgba[i + 2];
		colors.insert(c);
		if (colors.size() > 4096)
			break;
	}
	return colors.size();
}


static size_t countNonBackgroundPixels(const DecodedPng& png, const NVGcolor& bg) {
	uint8_t br = (uint8_t) std::lround(bg.r * 255.f);
	uint8_t bgc = (uint8_t) std::lround(bg.g * 255.f);
	uint8_t bb = (uint8_t) std::lround(bg.b * 255.f);
	size_t count = 0;
	for (size_t i = 0; i + 3 < png.rgba.size(); i += 4) {
		int dr = std::abs((int) png.rgba[i] - (int) br);
		int dg = std::abs((int) png.rgba[i + 1] - (int) bgc);
		int db = std::abs((int) png.rgba[i + 2] - (int) bb);
		if (dr + dg + db > 12)
			count++;
	}
	return count;
}


static bool checkThumbnail(const std::vector<uint8_t>& png, const char* label, DecodedPng* decodedOut) {
	int w = 0, h = 0;
	std::string error;
	bool valid = thumbnail::validatePng(png, &w, &h, &error);
	if (!valid) {
		std::fprintf(stderr, "FAIL: %s is not a valid PNG: %s\n", label, error.c_str());
		failures++;
		return false;
	}
	check(w > 0 && h > 0, "thumbnail dimensions positive");
	check(w <= thumbnail::THUMBNAIL_MAX_WIDTH && h <= thumbnail::THUMBNAIL_MAX_HEIGHT,
	      "thumbnail within max dimensions");
	check(png.size() <= thumbnail::THUMBNAIL_MAX_BYTES, "thumbnail within byte limit");
	DecodedPng decoded;
	if (!decodePng(png, &decoded)) {
		std::fprintf(stderr, "FAIL: %s could not be decoded\n", label);
		failures++;
		return false;
	}
	check(decoded.width == w && decoded.height == h, "decoded PNG dimensions match header");
	NVGcolor bg = app::theme::palette().bg;
	size_t nonBg = countNonBackgroundPixels(decoded, bg);
	check(nonBg > 200, "thumbnail contains rendered content, not just background");
	check(countUniqueColors(decoded) > 8, "thumbnail contains varied rendered colors");
	// Corners should show the clean theme background (content has padding).
	auto cornerDiff = [&](size_t index) {
		uint8_t br = (uint8_t) std::lround(bg.r * 255.f);
		uint8_t bgc = (uint8_t) std::lround(bg.g * 255.f);
		uint8_t bb = (uint8_t) std::lround(bg.b * 255.f);
		int dr = std::abs((int) decoded.rgba[index] - (int) br);
		int dg = std::abs((int) decoded.rgba[index + 1] - (int) bgc);
		int db = std::abs((int) decoded.rgba[index + 2] - (int) bb);
		return dr + dg + db;
	};
	check(cornerDiff(0) <= 12, "top-left corner is clean background");
	size_t bottomRight = ((size_t) (decoded.height - 1) * (size_t) decoded.width + (size_t) (decoded.width - 1)) * 4;
	check(cornerDiff(bottomRight) <= 12, "bottom-right corner is clean background");
	if (decodedOut)
		*decodedOut = std::move(decoded);
	return true;
}


static std::string writeJsonFile(const std::string& path, json_t* rootJ) {
	char* dumped = json_dumps(rootJ, JSON_INDENT(2));
	if (!dumped)
		return "";
	std::string text(dumped);
	std::free(dumped);
	std::vector<uint8_t> bytes(text.begin(), text.end());
	system::writeFile(path, bytes);
	return path;
}


int main() {
	char templ[] = "/tmp/rack-thumbnail-render-XXXXXX";
	char* made = ::mkdtemp(templ);
	if (!made) {
		std::fprintf(stderr, "mkdtemp failed\n");
		return 1;
	}
	std::string tempRoot = made;
	std::string userDir = system::join(tempRoot, "user");
	std::string systemDir = system::getWorkingDirectory();
	system::createDirectories(userDir);

	// Keep the GLFW window hidden and never touch the real user directory.
	setenv("RACK_PREVIEW_WORKER", "1", 1);
	setenv("RACK_USER_DIR", userDir.c_str(), 1);
	setenv("RACK_SYSTEM_DIR", systemDir.c_str(), 1);
	asset::systemDir = systemDir;
	asset::userDir = userDir;

	settings::devMode = false;
	settings::headless = false;
	settings::isPlugin = false;
	settings::safeMode = false;
	settings::showTipsOnLaunch = false;
	settings::mcpEnabled = false;
	settings::autosaveInterval = 0.f;
	settings::cpuMeter = false;

	system::init();
	system::resetFpuFlags();
	asset::init();
	logger::logPath = system::join(userDir, "test-log.txt");
	logger::init();
	random::init();
	string::init();
	settings::init();
	try {
		settings::load();
	}
	catch (Exception&) {
	}
	audio::init();
	midi::init();
	midiloopback::init();
	plugin::initCore();
	app::browserInit();
	ui::init();
	bool windowInitOk = true;
	try {
		window::init();
	}
	catch (Exception& e) {
		windowInitOk = false;
		std::fprintf(stderr, "thumbnail render test skipped: no display/OpenGL (%s)\n", e.what());
	}
	if (!windowInitOk) {
		ui::destroy();
		midi::destroy();
		audio::destroy();
		plugin::destroy();
		settings::destroy();
		logger::destroy();
		system::removeRecursively(tempRoot);
		return 0;
	}

	contextSet(new Context);
	APP->midiLoopbackContext = new midiloopback::Context;
	APP->engine = new engine::Engine;
	APP->history = new history::State;
	APP->event = new widget::EventState;
	APP->scene = new app::Scene;
	APP->event->rootWidget = APP->scene;
	APP->patch = new patch::Manager;
	bool windowOk = true;
	try {
		APP->window = new window::Window;
	}
	catch (Exception& e) {
		windowOk = false;
		std::fprintf(stderr, "thumbnail render test skipped: no OpenGL window (%s)\n", e.what());
	}
	if (!windowOk) {
		delete APP;
		contextSet(NULL);
		window::destroy();
		ui::destroy();
		midi::destroy();
		audio::destroy();
		plugin::destroy();
		settings::destroy();
		logger::destroy();
		system::removeRecursively(tempRoot);
		return 0;
	}

	app::RackWidget* rack = APP->scene->rack;

	// Build a real two-module, one-cable patch using built-in Core modules.
	plugin::Model* outModel = plugin::getModel("Core", "MIDIToCVInterface");
	plugin::Model* inModel = plugin::getModel("Core", "CV-MIDI");
	check(outModel != NULL && inModel != NULL, "Core module models available");
	if (!outModel || !inModel) {
		delete APP;
		contextSet(NULL);
		window::destroy();
		ui::destroy();
		plugin::destroy();
		system::removeRecursively(tempRoot);
		return 1;
	}
	engine::Module* outModule = outModel->createModule();
	APP->engine->addModule(outModule);
	app::ModuleWidget* outWidget = outModel->createModuleWidget(outModule);
	outWidget->box.pos = RACK_OFFSET;
	rack->addModule(outWidget);

	engine::Module* inModule = inModel->createModule();
	APP->engine->addModule(inModule);
	app::ModuleWidget* inWidget = inModel->createModuleWidget(inModule);
	inWidget->box.pos = RACK_OFFSET.plus(math::Vec(outWidget->box.size.x, 0.f));
	rack->addModule(inWidget);

	engine::Cable* cable = new engine::Cable;
	cable->outputModule = outModule;
	cable->outputId = 0;
	cable->inputModule = inModule;
	cable->inputId = 0;
	APP->engine->addCable(cable);
	app::CableWidget* cableWidget = new app::CableWidget;
	cableWidget->color = nvgRGB(0xff, 0x50, 0x40);
	cableWidget->setCable(cable);
	rack->addCable(cableWidget);

	APP->scene->box.size = math::Vec(1280.f, 800.f);
	APP->scene->updateLayout();
	APP->scene->rackScroll->box.size = math::Vec(1280.f, 720.f);
	APP->scene->rackScroll->step();
	rack->step();

	// Warm the SvgPanel framebuffer caches at UI scale and remember them so we
	// can verify thumbnail capture reuses caches instead of invalidating them.
	std::vector<widget::FramebufferWidget*> panelFbs;
	std::vector<NVGLUframebuffer*> panelFbHandles;
	for (app::ModuleWidget* mw : rack->getModules()) {
		app::SvgPanel* panel = dynamic_cast<app::SvgPanel*>(mw->getPanel());
		if (!panel || !panel->fb)
			continue;
		panel->step();
		panel->fb->render(math::Vec(1.f, 1.f), math::Vec(0.f, 0.f), panel->box.zeroPos());
		panelFbs.push_back(panel->fb);
		panelFbHandles.push_back(panel->fb->getFramebuffer());
	}
	check(!panelFbs.empty(), "module panels warmed");
	for (size_t i = 0; i < panelFbs.size(); i++)
		check(panelFbHandles[i] != NULL, "panel framebuffer created");

	// --- Selection thumbnail + .vcvs save/load ---
	rack->select(outWidget, true);
	check(rack->getSelected().size() == 1, "one module selected");
	std::string selectionPath = system::join(tempRoot, "selection.vcvs");
	rack->saveSelection(selectionPath);
	check(rack->getSelected().size() == 1 && rack->isSelected(outWidget),
	      "selection preserved after saving selection thumbnail");

	std::vector<uint8_t> selPng;
	std::string error;
	check(thumbnail::readSelectionThumbnail(selectionPath, &selPng, &error),
	      "selection .vcvs contains retrievable thumbnail");
	DecodedPng selDecoded;
	if (!selPng.empty())
		checkThumbnail(selPng, "selection thumbnail", &selDecoded);

	json_t* selectionJson = json_load_file(selectionPath.c_str(), 0, NULL);
	check(selectionJson != NULL, "saved selection is valid JSON");
	if (selectionJson) {
		json_t* thumbJ = json_object_get(selectionJson, "thumbnail");
		check(thumbJ && json_is_object(thumbJ), "selection JSON has thumbnail object");
		json_t* modulesJ = json_object_get(selectionJson, "modules");
		json_t* cablesJ = json_object_get(selectionJson, "cables");
		check(modulesJ && json_array_size(modulesJ) == 1, "selection JSON preserves module");
		check(cablesJ && json_is_array(cablesJ), "selection JSON preserves cables array");
		json_decref(selectionJson);
	}
	json_t* selectionThumbJ = NULL;
	{
		json_t* parsed = json_load_file(selectionPath.c_str(), 0, NULL);
		if (parsed) {
			selectionThumbJ = json_object_get(parsed, "thumbnail");
			if (selectionThumbJ)
				json_incref(selectionThumbJ);
			json_decref(parsed);
		}
	}
	check(selectionThumbJ && json_object_get(selectionThumbJ, "format") &&
	      std::string(json_string_value(json_object_get(selectionThumbJ, "format"))) == "png",
	      "selection thumbnail format is png");
	check(selectionThumbJ && json_object_get(selectionThumbJ, "encoding") &&
	      std::string(json_string_value(json_object_get(selectionThumbJ, "encoding"))) == "base64",
	      "selection thumbnail encoding is base64");
	if (selectionThumbJ)
		json_decref(selectionThumbJ);
	check(system::getFileSize(selectionPath) < 900 * 1024, "selection file size bounded");

	// --- Patch thumbnail + .vcv save/load ---
	std::string patchPath = system::join(tempRoot, "patch.vcv");
	APP->patch->save(patchPath);
	std::vector<uint8_t> patchPng;
	error.clear();
	check(thumbnail::readPatchThumbnail(patchPath, &patchPng, &error),
	      "saved patch .vcv contains retrievable thumbnail");
	DecodedPng patchDecoded;
	if (!patchPng.empty())
		checkThumbnail(patchPng, "patch thumbnail", &patchDecoded);

	std::vector<uint8_t> archiveThumb;
	check(system::extractArchiveEntry(patchPath, "thumbnail.png", &archiveThumb, thumbnail::THUMBNAIL_MAX_BYTES, &error),
	      "patch archive has thumbnail.png entry");
	check(archiveThumb == patchPng, "archive thumbnail entry matches retrieval API");
	check(system::isFile(system::join(APP->patch->autosavePath, "thumbnail.png")),
	      "autosave directory keeps thumbnail.png");

	if (!selPng.empty() && !patchPng.empty()) {
		check(selPng != patchPng, "selection and patch thumbnails differ");
		check(patchDecoded.width > selDecoded.width, "patch thumbnail is wider than single-module selection");
		check(patchDecoded.height <= thumbnail::THUMBNAIL_MAX_HEIGHT &&
		      selDecoded.height <= thumbnail::THUMBNAIL_MAX_HEIGHT, "thumbnails bounded in height");
	}

	// Deterministic thumbnail bytes on repeated saves of unchanged content.
	std::string patchPath2 = system::join(tempRoot, "patch2.vcv");
	APP->patch->save(patchPath2);
	std::vector<uint8_t> patchPng2;
	check(thumbnail::readPatchThumbnail(patchPath2, &patchPng2, &error), "second patch save thumbnail retrievable");
	check(patchPng2 == patchPng, "repeated patch saves produce identical thumbnails");

	// Thumbnail capture must have reused existing panel framebuffer caches.
	for (size_t i = 0; i < panelFbs.size(); i++) {
		check(panelFbs[i]->getFramebuffer() == panelFbHandles[i],
		      "thumbnail capture reuses cached module panel framebuffer");
	}

	// Selection paste/load ignores the thumbnail and still creates the module.
	size_t moduleCountBefore = rack->getModules().size();
	rack->deselectAll();
	rack->loadSelection(selectionPath);
	check(rack->getModules().size() == moduleCountBefore + 1,
	      "loadSelection pastes module from file with thumbnail");
	check(rack->getSelected().size() == 1, "pasted selection selects new module");

	// Legacy selection file without a thumbnail still loads/pastes.
	json_t* legacyRoot = rack->selectionToJson();
	std::string legacyPath = writeJsonFile(system::join(tempRoot, "legacy.vcvs"), legacyRoot);
	json_decref(legacyRoot);
	check(!legacyPath.empty(), "legacy selection JSON written");
	size_t beforeLegacy = rack->getModules().size();
	rack->loadSelection(legacyPath);
	check(rack->getModules().size() == beforeLegacy + 1, "legacy selection loads without thumbnail");
	check(!thumbnail::readSelectionThumbnail(legacyPath, &selPng, &error),
	      "legacy selection reports no thumbnail");

	// Patch load restores modules/cables and preserves the extracted thumbnail.
	APP->patch->load(patchPath);
	check(rack->getModules().size() == 2, "patch load restores both modules");
	check(rack->getCompleteCables().size() == 1, "patch load restores cable");
	check(APP->patch->hasAutosave(), "patch load creates autosave");
	std::vector<uint8_t> loadedAutosaveThumb;
	check(system::isFile(system::join(APP->patch->autosavePath, "thumbnail.png")), "loaded autosave has thumbnail");
	if (system::isFile(system::join(APP->patch->autosavePath, "thumbnail.png")))
		loadedAutosaveThumb = system::readFile(system::join(APP->patch->autosavePath, "thumbnail.png"));
	check(loadedAutosaveThumb == patchPng, "loaded archive thumbnail extracted intact");

	// Headless save (no window) must preserve the existing thumbnail, not delete it,
	// and selection save must still write usable selection JSON without a thumbnail.
	window::Window* savedWindow = APP->window;
	APP->window = NULL;
	std::string headlessPath = system::join(tempRoot, "headless.vcv");
	bool headlessSaveOk = true;
	try {
		APP->patch->save(headlessPath);
	}
	catch (Exception& e) {
		headlessSaveOk = false;
		std::fprintf(stderr, "headless save threw: %s\n", e.what());
	}
	check(headlessSaveOk, "headless patch save succeeds");
	std::vector<uint8_t> headlessPng;
	error.clear();
	check(thumbnail::readPatchThumbnail(headlessPath, &headlessPng, &error),
	      "headless saved patch preserves prior thumbnail");
	check(headlessPng == patchPng, "headless save keeps exact prior thumbnail bytes");

	check(!rack->getModules().empty(), "modules available for headless selection save");
	rack->select(rack->getModules().front(), true);
	std::string headlessSelectionPath = system::join(tempRoot, "headless-selection.vcvs");
	rack->saveSelection(headlessSelectionPath);
	rack->deselectAll();
	APP->window = savedWindow;
	json_t* headlessSelectionJson = json_load_file(headlessSelectionPath.c_str(), 0, NULL);
	check(headlessSelectionJson != NULL, "headless selection save writes valid JSON");
	if (headlessSelectionJson) {
		check(json_object_get(headlessSelectionJson, "thumbnail") == NULL,
		      "headless selection save omits thumbnail");
		check(json_object_get(headlessSelectionJson, "modules") &&
		      json_array_size(json_object_get(headlessSelectionJson, "modules")) == 1,
		      "headless selection save keeps module JSON");
		json_decref(headlessSelectionJson);
	}
	rack->loadSelection(headlessSelectionPath);
	check(rack->getSelected().size() == 1, "headless selection file pastes normally later");

	// Empty patch save clears the stale thumbnail when rendering is available.
	rack->clear();
	std::string emptyPath = system::join(tempRoot, "empty.vcv");
	APP->patch->save(emptyPath);
	check(!thumbnail::readPatchThumbnail(emptyPath, &headlessPng, &error),
	      "empty patch save omits thumbnail");
	check(!system::isFile(system::join(APP->patch->autosavePath, "thumbnail.png")),
	      "empty patch save clears stale autosave thumbnail");

	app::browserPreviewShutdown();
	delete APP;
	contextSet(NULL);
	window::destroy();
	ui::destroy();
	midi::destroy();
	audio::destroy();
	plugin::destroy();
	settings::destroy();
	logger::destroy();

	system::removeRecursively(tempRoot);
	if (failures) {
		std::fprintf(stderr, "%d thumbnail render test(s) failed\n", failures);
		return 1;
	}
	std::printf("thumbnail render tests passed\n");
	return 0;
}
