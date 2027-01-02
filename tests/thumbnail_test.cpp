#include <thumbnail_internal.hpp>
#include <system_internal.hpp>
#include <app/PanelAssets.hpp>
#include <context.hpp>
#include <system.hpp>

#include <jansson.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

using namespace rack;
using namespace rack::thumbnail;


static int failures = 0;


static void check(bool condition, const char* message) {
	if (!condition) {
		std::fprintf(stderr, "FAIL: %s\n", message);
		failures++;
	}
}


/** Valid 2x2 RGBA PNG (one red, green, blue, yellow pixel). */
static std::vector<uint8_t> fixturePng() {
	static const uint8_t bytes[] = {
		0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a,
		0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
		0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
		0x08, 0x06, 0x00, 0x00, 0x00, 0x72, 0xb6, 0x0d,
		0x24, 0x00, 0x00, 0x00, 0x16, 0x49, 0x44, 0x41,
		0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0,
		0x1f, 0x0c, 0x19, 0xfe, 0x03, 0x01, 0x94, 0x85,
		0x2c, 0x00, 0x00, 0x20, 0x10, 0x11, 0xef, 0x42,
		0x7b, 0x2c, 0xe5, 0x00, 0x00, 0x00, 0x00, 0x49,
		0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
	};
	return std::vector<uint8_t>(bytes, bytes + sizeof(bytes));
}


static void writeTextFile(const std::string& path, const std::string& text) {
	std::vector<uint8_t> data(text.begin(), text.end());
	system::writeFile(path, data);
}


static json_t* makeSelectionJson() {
	json_t* root = json_object();
	json_t* modules = json_array();
	json_t* moduleJ = json_object();
	json_object_set_new(moduleJ, "plugin", json_string("Fundamental"));
	json_object_set_new(moduleJ, "model", json_string("VCO"));
	json_object_set_new(moduleJ, "pos", json_pack("[i, i]", 2, 3));
	json_object_set_new(moduleJ, "params", json_pack("[f, f]", 0.25, 0.75));
	json_array_append_new(modules, moduleJ);
	json_object_set_new(root, "modules", modules);
	json_object_set_new(root, "cables", json_array());
	return root;
}


static void testPngValidation() {
	std::vector<uint8_t> png = fixturePng();
	int w = 0, h = 0;
	std::string error;
	check(validatePng(png, &w, &h, &error), "valid fixture PNG accepted");
	check(w == 2 && h == 2, "fixture PNG dimensions parsed");

	std::vector<uint8_t> badSig = png;
	badSig[1] = 'X';
	check(!validatePng(badSig, &w, &h, &error) && !error.empty(), "bad PNG signature rejected");

	std::vector<uint8_t> badDim = png;
	badDim[16] = 0x00;
	badDim[17] = 0x00;
	badDim[18] = 0x08;
	badDim[19] = 0x00; // 2048 wide
	check(!validatePng(badDim, &w, &h, &error), "oversized PNG dimensions rejected");

	std::vector<uint8_t> truncated = png;
	truncated.resize(png.size() - 12);
	check(!validatePng(truncated, &w, &h, &error), "PNG without IEND rejected");

	std::vector<uint8_t> tooBig(THUMBNAIL_MAX_BYTES + 1, 0);
	std::memcpy(tooBig.data(), png.data(), png.size());
	check(!validatePng(tooBig, &w, &h, &error), "PNG over byte limit rejected");

	std::vector<uint8_t> empty;
	check(!validatePng(empty, &w, &h, &error), "empty PNG rejected");
}


static void testSelectionJson(const std::string& dir) {
	std::vector<uint8_t> png = fixturePng();
	json_t* root = makeSelectionJson();
	DEFER({json_decref(root);});

	std::string error;
	check(embedSelectionThumbnail(root, png, &error), "embed selection thumbnail");
	json_t* thumbJ = json_object_get(root, "thumbnail");
	check(thumbJ && json_is_object(thumbJ), "thumbnail root object created");
	check(json_object_get(root, "modules") && json_array_size(json_object_get(root, "modules")) == 1,
	      "modules preserved after thumbnail embed");
	check(json_object_get(root, "cables") && json_is_array(json_object_get(root, "cables")),
	      "cables preserved after thumbnail embed");

	std::vector<uint8_t> extracted;
	check(readSelectionThumbnailFromJson(root, &extracted, &error), "read selection thumbnail from JSON");
	check(extracted == png, "selection thumbnail round-trips bytes");
	int w = 0, h = 0;
	check(validatePng(extracted, &w, &h, &error) && w == 2 && h == 2, "extracted selection PNG valid");

	// JSON string/clipboard round-trip.
	std::vector<uint8_t> fromText;
	char* compact = json_dumps(root, 0);
	DEFER({std::free(compact);});
	check(compact && readSelectionThumbnailFromJsonString(compact, &fromText, &error),
	      "read selection thumbnail from JSON text");
	check(fromText == png, "selection JSON text thumbnail bytes match");

	// JSON file round-trip.
	std::string selectionPath = system::join(dir, "selection.vcvs");
	char* dumped = json_dumps(root, JSON_INDENT(2));
	DEFER({std::free(dumped);});
	writeTextFile(selectionPath, dumped);
	extracted.clear();
	check(readSelectionThumbnail(selectionPath, &extracted, &error), "read selection thumbnail from .vcvs");
	check(extracted == png, "selection .vcvs thumbnail bytes match");

	// Legacy selection file without thumbnail still parses and reports no thumbnail.
	std::string legacyPath = system::join(dir, "legacy.vcvs");
	json_t* legacyRoot = makeSelectionJson();
	DEFER({json_decref(legacyRoot);});
	char* legacyDumped = json_dumps(legacyRoot, JSON_INDENT(2));
	DEFER({std::free(legacyDumped);});
	writeTextFile(legacyPath, legacyDumped);
	extracted.clear();
	error.clear();
	check(!readSelectionThumbnail(legacyPath, &extracted, &error) && !error.empty(),
	      "legacy selection without thumbnail returns false safely");

	// A selection with an embedded thumbnail must still be readable as plain
	// selection JSON (modules/cables structure untouched by old loaders).
	json_t* parsed = json_loads(dumped, 0, NULL);
	check(parsed != NULL, "selection with thumbnail is valid JSON");
	if (parsed) {
		json_t* modulesJ = json_object_get(parsed, "modules");
		json_t* moduleJ = modulesJ ? json_array_get(modulesJ, 0) : NULL;
		json_t* posJ = moduleJ ? json_object_get(moduleJ, "pos") : NULL;
		int x = -1, y = -1;
		check(moduleJ && posJ && json_unpack(posJ, "[i, i]", &x, &y) == 0 && x == 2 && y == 3,
		      "module position preserved for paste");
		json_decref(parsed);
	}

	// Invalid inputs are rejected.
	json_t* invalidRoot = json_object();
	DEFER({json_decref(invalidRoot);});
	check(!embedSelectionThumbnail(invalidRoot, std::vector<uint8_t>{1, 2, 3}, &error),
	      "embed rejects non-PNG bytes");
	json_object_set_new(invalidRoot, "thumbnail", json_pack("{s:s, s:s, s:s}",
		"format", "png", "encoding", "base64", "data", "!!!notbase64!!!"));
	check(!readSelectionThumbnailFromJson(invalidRoot, &extracted, &error),
	      "invalid base64 rejected");
	json_t* wrongDimRoot = json_object();
	json_t* wrongThumb = json_object();
	std::string b64 = app::panelassets::base64Encode(png.data(), png.size());
	json_object_set_new(wrongThumb, "format", json_string("png"));
	json_object_set_new(wrongThumb, "encoding", json_string("base64"));
	json_object_set_new(wrongThumb, "width", json_integer(99));
	json_object_set_new(wrongThumb, "height", json_integer(2));
	json_object_set_new(wrongThumb, "data", json_string(b64.c_str()));
	json_object_set_new(wrongDimRoot, "thumbnail", wrongThumb);
	check(!readSelectionThumbnailFromJson(wrongDimRoot, &extracted, &error),
	      "mismatched thumbnail dimensions rejected");
	json_decref(wrongDimRoot);

	error.clear();
	check(!readSelectionThumbnail(system::join(dir, "missing.vcvs"), &extracted, &error) && !error.empty(),
	      "missing selection file returns false safely");
}


static void testPatchArchive(const std::string& dir) {
	std::vector<uint8_t> png = fixturePng();
	std::string patchDir = system::join(dir, "patchdir");
	system::createDirectories(patchDir);
	writeTextFile(system::join(patchDir, "patch.json"), "{\"modules\":[]}");

	std::string error;
	check(!writePatchThumbnailToDir(patchDir, std::vector<uint8_t>{1, 2, 3}, &error),
	      "writePatchThumbnailToDir rejects invalid PNG");
	check(!system::isFile(system::join(patchDir, "thumbnail.png")),
	      "invalid thumbnail write leaves no partial file");

	check(writePatchThumbnailToDir(patchDir, png, &error), "write patch thumbnail file");
	check(system::isFile(system::join(patchDir, "thumbnail.png")), "thumbnail.png exists");
	std::vector<uint8_t> onDisk = system::readFile(system::join(patchDir, "thumbnail.png"));
	check(onDisk == png, "thumbnail.png bytes match");

	std::vector<uint8_t> archive = system::archiveDirectory(patchDir, 1);
	check(!archive.empty(), "patch archive created");
	std::string patchPath = system::join(dir, "patch.vcv");
	system::writeFile(patchPath, archive);

	std::vector<uint8_t> thumb;
	check(readPatchThumbnail(patchPath, &thumb, &error), "readPatchThumbnail(.vcv)");
	check(thumb == png, "patch thumbnail bytes round-trip from .vcv");
	thumb.clear();
	check(readPatchThumbnailFromArchive(archive, &thumb, &error), "readPatchThumbnailFromArchive");
	check(thumb == png, "patch thumbnail bytes round-trip from archive bytes");

	// Archive without thumbnail.
	std::string noThumbDir = system::join(dir, "nothumb");
	system::createDirectories(noThumbDir);
	writeTextFile(system::join(noThumbDir, "patch.json"), "{\"modules\":[]}");
	std::string noThumbPath = system::join(dir, "nothumb.vcv");
	system::writeFile(noThumbPath, system::archiveDirectory(noThumbDir, 1));
	error.clear();
	check(!readPatchThumbnail(noThumbPath, &thumb, &error) && !error.empty(),
	      "archive without thumbnail returns false safely");

	// Legacy full-window screenshot.png fallback.
	std::string legacyDir = system::join(dir, "legacypatch");
	system::createDirectories(legacyDir);
	writeTextFile(system::join(legacyDir, "patch.json"), "{\"modules\":[]}");
	system::writeFile(system::join(legacyDir, "screenshot.png"), png);
	std::string legacyPath = system::join(dir, "legacy.vcv");
	system::writeFile(legacyPath, system::archiveDirectory(legacyDir, 1));
	thumb.clear();
	check(readPatchThumbnail(legacyPath, &thumb, &error), "legacy screenshot.png fallback");
	check(thumb == png, "legacy screenshot bytes returned");

	// Legacy screenshot.png accepts larger full-window dimensions up to its
	// relaxed limit, while thumbnail.png remains strictly bounded.
	std::string legacyBigDir = system::join(dir, "legacybig");
	system::createDirectories(legacyBigDir);
	writeTextFile(system::join(legacyBigDir, "patch.json"), "{\"modules\":[]}");
	{
		std::vector<uint8_t> bigPng = png;
		// IHDR width/height -> 2048x1440 (synthetic valid PNG envelope).
		bigPng[16] = 0x00; bigPng[17] = 0x00; bigPng[18] = 0x08; bigPng[19] = 0x00;
		bigPng[20] = 0x00; bigPng[21] = 0x00; bigPng[22] = 0x05; bigPng[23] = 0xa0;
		system::writeFile(system::join(legacyBigDir, "screenshot.png"), bigPng);
		std::string legacyBigPath = system::join(dir, "legacybig.vcv");
		system::writeFile(legacyBigPath, system::archiveDirectory(legacyBigDir, 1));
		thumb.clear();
		check(readPatchThumbnail(legacyBigPath, &thumb, &error), "legacy larger screenshot.png accepted");
		// Same dimensions in thumbnail.png must be rejected.
		std::string asThumbDir = system::join(dir, "asthumbbig");
		system::createDirectories(asThumbDir);
		writeTextFile(system::join(asThumbDir, "patch.json"), "{\"modules\":[]}");
		system::writeFile(system::join(asThumbDir, "thumbnail.png"), bigPng);
		std::string asThumbPath = system::join(dir, "asthumbbig.vcv");
		system::writeFile(asThumbPath, system::archiveDirectory(asThumbDir, 1));
		thumb.clear();
		error.clear();
		check(!readPatchThumbnail(asThumbPath, &thumb, &error), "oversized thumbnail.png dimensions rejected");
	}

	// Corrupt thumbnail entry is rejected.
	std::string corruptDir = system::join(dir, "corrupt");
	system::createDirectories(corruptDir);
	writeTextFile(system::join(corruptDir, "patch.json"), "{\"modules\":[]}");
	writeTextFile(system::join(corruptDir, "thumbnail.png"), "not a png");
	std::string corruptPath = system::join(dir, "corrupt.vcv");
	system::writeFile(corruptPath, system::archiveDirectory(corruptDir, 1));
	error.clear();
	check(!readPatchThumbnail(corruptPath, &thumb, &error) && !error.empty(),
	      "corrupt thumbnail entry rejected");

	// Oversized entry is rejected before reading.
	std::string bigDir = system::join(dir, "big");
	system::createDirectories(bigDir);
	writeTextFile(system::join(bigDir, "patch.json"), "{\"modules\":[]}");
	std::vector<uint8_t> big(THUMBNAIL_MAX_BYTES + 16, 0);
	std::memcpy(big.data(), png.data(), png.size());
	system::writeFile(system::join(bigDir, "thumbnail.png"), big);
	std::string bigPath = system::join(dir, "big.vcv");
	system::writeFile(bigPath, system::archiveDirectory(bigDir, 1));
	error.clear();
	check(!readPatchThumbnail(bigPath, &thumb, &error) && !error.empty(),
	      "oversized thumbnail entry rejected");

	// Legacy v1 patch (plain JSON, not an archive) returns false without crashing.
	std::string v1Path = system::join(dir, "legacy-v1.vcv");
	writeTextFile(v1Path, "{\"version\":\"0.6\",\"modules\":[]}");
	error.clear();
	check(!readPatchThumbnail(v1Path, &thumb, &error) && !error.empty(),
	      "legacy plain-JSON patch has no thumbnail and fails safely");

	error.clear();
	check(!readPatchThumbnail(system::join(dir, "missing.vcv"), &thumb, &error) && !error.empty(),
	      "missing patch file fails safely");

	// Clearing thumbnails removes generated and legacy files.
	check(clearPatchThumbnailInDir(patchDir), "clearPatchThumbnailInDir removes thumbnail");
	check(!system::isFile(system::join(patchDir, "thumbnail.png")), "thumbnail removed");
	check(!clearPatchThumbnailInDir(noThumbDir), "clearing without thumbnail reports no change");
}


static void testHeadless() {
	// No context/window: rendering is unavailable and never throws.
	std::vector<uint8_t> png;
	int w = 0, h = 0;
	std::string error;
	contextSet(NULL);
	check(renderPatchThumbnail(NULL, &png, &w, &h, &error) == RenderStatus::Unavailable,
	      "headless patch render returns Unavailable");
	check(renderSelectionThumbnail(NULL, &png, &w, &h, &error) == RenderStatus::Unavailable,
	      "headless selection render returns Unavailable");

	// A context without a window also returns Unavailable safely.
	Context ctx;
	contextSet(&ctx);
	error.clear();
	check(renderPatchThumbnail(NULL, &png, &w, &h, &error) == RenderStatus::Unavailable,
	      "windowless context render returns Unavailable");
	contextSet(NULL);

	// Saving in headless mode preserves an existing thumbnail.
	char templ[] = "/tmp/rack-thumb-headless-XXXXXX";
	char* made = ::mkdtemp(templ);
	if (!made) {
		check(false, "mkdtemp failed for headless test");
		return;
	}
	std::string dir = made;
	std::vector<uint8_t> fixture = fixturePng();
	std::string writeError;
	check(writePatchThumbnailToDir(dir, fixture, &writeError), "seed headless thumbnail");
	check(!savePatchThumbnail(NULL, dir), "headless savePatchThumbnail reports no update");
	std::vector<uint8_t> onDisk = system::readFile(system::join(dir, "thumbnail.png"));
	check(onDisk == fixture, "headless save preserves existing thumbnail");
	system::removeRecursively(dir);
}


int main() {
	char templ[] = "/tmp/rack-thumbnail-test-XXXXXX";
	char* made = ::mkdtemp(templ);
	if (!made) {
		std::fprintf(stderr, "mkdtemp failed\n");
		return 1;
	}
	std::string dir = made;

	testPngValidation();
	testSelectionJson(dir);
	testPatchArchive(dir);
	testHeadless();

	system::removeRecursively(dir);
	if (failures) {
		std::fprintf(stderr, "%d thumbnail test(s) failed\n", failures);
		return 1;
	}
	std::printf("thumbnail storage tests passed\n");
	return 0;
}
