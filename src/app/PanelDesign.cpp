#include <app/PanelDesign.hpp>
#include <app/PanelAssets.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <vector>


namespace rack {
namespace app {
namespace paneldesign {


static const int kDesignVersion = 2;
static const int kMaxAssets = 32;
static const size_t kMaxAssetBytes = 2 * 1024 * 1024;
static const size_t kMaxTotalAssetBytes = 8 * 1024 * 1024;
static const int kMaxViews = 16;
static const int kMaxComponents = 256;
static const int kMaxMacros = 64;
static const int kMaxBindings = 32;
static const int kMaxSource = 256 * 1024;


static bool isValidKind(const std::string& kind);
static bool isAudioKind(const std::string& kind);

static std::string getStr(json_t* obj, const char* key, const std::string& fallback = "") {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_string(v)) ? std::string(json_string_value(v), json_string_length(v)) : fallback;
}

static const char* getJsonString(json_t* obj, const char* key, size_t* lenOut = NULL) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v || !json_is_string(v)) {
		if (lenOut)
			*lenOut = 0;
		return NULL;
	}
	if (lenOut)
		*lenOut = json_string_length(v);
	return json_string_value(v);
}

static bool jsonStrEq(json_t* obj, const char* key, const char* value) {
	size_t len = 0;
	const char* s = getJsonString(obj, key, &len);
	return s && std::strlen(value) == len && (len == 0 || std::memcmp(s, value, len) == 0);
}

static bool jsonStrEquals(json_t* obj, const char* key, const std::string& value) {
	size_t len = 0;
	const char* s = getJsonString(obj, key, &len);
	return s && len == value.size() && (len == 0 || std::memcmp(s, value.data(), len) == 0);
}

static bool base64LooksValidPtr(const char* text, size_t len, size_t maxDecodedLen) {
	size_t nonPad = 0;
	size_t pad = 0;
	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char) text[i];
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
			continue;
		if (c == '=') {
			pad++;
			continue;
		}
		if (pad || panelassets::base64Value(c) < 0)
			return false;
		nonPad++;
	}
	if (nonPad == 0 || pad > 2)
		return false;
	size_t decoded = (nonPad * 3) / 4;
	return decoded <= maxDecodedLen;
}

static size_t quoteCost(const char* s, size_t len) {
	// Upper bound of asQuote(s): quotes plus escaped bytes.
	size_t cost = 2;
	for (size_t i = 0; i < len; i++) {
		unsigned char c = (unsigned char) s[i];
		if (c == '\\' || c == '"' || c == '\n' || c == '\r' || c == '\t')
			cost += 2;
		else if (c < 0x20)
			cost += 4;
		else
			cost += 1;
	}
	return cost;
}

static size_t quoteCost(json_t* obj, const char* key) {
	size_t len = 0;
	const char* s = getJsonString(obj, key, &len);
	return s ? quoteCost(s, len) : 0;
}

static size_t countBindings(json_t* owner) {
	json_t* bindings = owner ? json_object_get(owner, "bindings") : NULL;
	return (bindings && json_is_array(bindings)) ? json_array_size(bindings) : 0;
}

// Conservative upper bound of generateScript() output size. If the bound
// exceeds the guard limit we fall back to generating to avoid false rejects.
static size_t estimateScriptSize(json_t* design, bool presentation) {
	if (!design || !json_is_object(design))
		return 0;
	size_t total = 512;
	if (presentation)
		total += 700;
	total += quoteCost(design, "title") + 24;
	total += quoteCost(design, "background") + 28;
	total += quoteCost(design, "accent") + 28;
	json_t* macros = json_object_get(design, "macros");
	if (macros && json_is_array(macros)) {
		size_t i;
		json_t* m;
		json_array_foreach(macros, i, m) {
			if (!json_is_object(m))
				continue;
			total += 120 + quoteCost(m, "name");
			json_t* bindings = json_object_get(m, "bindings");
			if (bindings && json_is_array(bindings)) {
				size_t bi;
				json_t* b;
				json_array_foreach(bindings, bi, b) {
					if (!json_is_object(b))
						continue;
					total += 180 + quoteCost(b, "module") + quoteCost(b, "param");
				}
			}
		}
	}
	json_t* audioSources = json_object_get(design, "audioSources");
	if (audioSources && json_is_array(audioSources)) {
		size_t ai;
		json_t* a;
		json_array_foreach(audioSources, ai, a) {
			if (!json_is_object(a))
				continue;
			total += 160 + quoteCost(a, "name") + quoteCost(a, "channelMode");
		}
	}
	json_t* views = json_object_get(design, "views");
	if (views && json_is_array(views)) {
		size_t vi;
		json_t* v;
		json_array_foreach(views, vi, v) {
			if (!json_is_object(v))
				continue;
			size_t vnCost = quoteCost(v, "name");
			total += 120 + vnCost * 3;
			json_t* comps = json_object_get(v, "components");
			if (!comps || !json_is_array(comps))
				continue;
			size_t ci;
			json_t* c;
			json_array_foreach(comps, ci, c) {
				if (!json_is_object(c))
					continue;
				size_t kindLen = 0;
				const char* kind = getJsonString(c, "kind", &kindLen);
				std::string kindStr = kind ? std::string(kind, kindLen) : "";
				if (!isValidKind(kindStr))
					continue;
				// Per-component fixed overhead: declaration, null check, flags, etc.
				// Presentation coordinates are longer because of ox/oy/scale wrappers.
				total += presentation ? 900 : 650;
				total += quoteCost(c, "name") * 3;
				total += quoteCost(c, "label");
				total += quoteCost(c, "color") * 2;
				total += quoteCost(c, "background") * 2;
				total += quoteCost(c, "viewTarget") * 2;
				total += quoteCost(c, "macro") * 2;
				total += quoteCost(c, "asset") * 2;
				total += quoteCost(c, "behavior") * 2;
				total += quoteCost(c, "fit") * 2;
				if (isAudioKind(kindStr)) {
					total += 1100;
					total += quoteCost(c, "source") * 2;
					total += quoteCost(c, "scale") * 2;
					total += quoteCost(c, "displayMode") * 2;
					total += quoteCost(c, "trigger") * 2;
					total += quoteCost(c, "colorMode") * 2;
					total += quoteCost(c, "orientation") * 2;
					total += quoteCost(c, "overlay") * 2;
				}
				size_t bindingCount = countBindings(c);
				if (kindStr != "image") {
					total += bindingCount * 200;
					json_t* bindings = json_object_get(c, "bindings");
					if (bindings && json_is_array(bindings)) {
						size_t bi;
						json_t* b;
						json_array_foreach(bindings, bi, b) {
							if (!json_is_object(b))
								continue;
							total += quoteCost(b, "module") + quoteCost(b, "param");
						}
					}
				}
			}
		}
	}
	return total;
}

static double getNum(json_t* obj, const char* key, double fallback = 0.0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	return (v && json_is_number(v)) ? json_number_value(v) : fallback;
}

static bool getBoolVal(json_t* obj, const char* key, bool fallback = false) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v)
		return fallback;
	if (json_is_boolean(v))
		return json_is_true(v);
	if (json_is_number(v))
		return json_number_value(v) != 0.0;
	return fallback;
}

static bool finiteNum(json_t* obj, const char* key, double* out, double fallback = 0.0) {
	json_t* v = obj ? json_object_get(obj, key) : NULL;
	if (!v)
		return false;
	if (!json_is_number(v))
		return false;
	double d = json_number_value(v);
	if (!std::isfinite(d))
		return false;
	if (out)
		*out = d;
	return true;
}

struct JsonHolder {
	json_t* p;
	JsonHolder(json_t* value = NULL) : p(value) {}
	~JsonHolder() {
		if (p)
			json_decref(p);
	}
	json_t* get() const { return p; }
	json_t* release() {
		json_t* result = p;
		p = NULL;
		return result;
	}
};

static bool hasControlChar(const std::string& s) {
	for (unsigned char c : s) {
		if (c < 0x20 || c == 0x7F)
			return true;
	}
	return false;
}

static std::string fmtNum(double v) {
	if (!std::isfinite(v))
		v = 0.0;
	char buf[48];
	std::snprintf(buf, sizeof(buf), "%.6g", v);
	std::string s = buf;
	if (s == "-0")
		s = "0";
	return s;
}

static std::string asQuote(const std::string& s) {
	std::string out = "\"";
	for (unsigned char c : s) {
		switch (c) {
			case '\\': out += "\\\\"; break;
			case '"': out += "\\\""; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20) {
					char buf[8];
					std::snprintf(buf, sizeof(buf), "\\x%02x", (unsigned int) c);
					out += buf;
				}
				else {
					out.push_back((char) c);
				}
		}
	}
	out += "\"";
	return out;
}

static bool isValidKind(const std::string& kind) {
	return kind == "knob" || kind == "slider" || kind == "button" || kind == "toggle" ||
	       kind == "label" || kind == "led" || kind == "meter" || kind == "display" || kind == "custom" ||
	       kind == "image" || kind == "filmstrip" ||
	       kind == "oscilloscope" || kind == "waveform" || kind == "spectrum" || kind == "spectrogram" ||
	       kind == "loudness" || kind == "vu" || kind == "stereometer";
}

static bool isAudioKind(const std::string& kind) {
	return kind == "oscilloscope" || kind == "waveform" || kind == "spectrum" || kind == "spectrogram" ||
	       kind == "loudness" || kind == "vu" || kind == "stereometer";
}

static bool isValidAssetId(const std::string& id) {
	if (id.empty() || id.size() > 64)
		return false;
	for (unsigned char c : id) {
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
			return false;
	}
	return true;
}

static json_t* findAsset(json_t* design, const std::string& id) {
	if (!design || id.empty())
		return NULL;
	json_t* assets = json_object_get(design, "assets");
	if (!assets || !json_is_array(assets))
		return NULL;
	size_t i;
	json_t* a;
	json_array_foreach(assets, i, a) {
		if (json_is_object(a) && jsonStrEquals(a, "id", id))
			return a;
	}
	return NULL;
}

static bool isSquareKind(const std::string& kind) {
	return kind == "knob" || kind == "led";
}

static json_t* makeBinding(const std::string& module, int64_t moduleId, const std::string& param, double min, double max) {
	json_t* b = json_object();
	json_object_set_new(b, "module", json_string(module.c_str()));
	json_object_set_new(b, "moduleId", json_integer(moduleId));
	json_object_set_new(b, "param", json_string(param.c_str()));
	json_object_set_new(b, "min", json_real(min));
	json_object_set_new(b, "max", json_real(max));
	return b;
}

static json_t* makeComponent(const std::string& kind, const std::string& name, const std::string& label,
                             double x, double y, double w, double h) {
	json_t* c = json_object();
	json_object_set_new(c, "name", json_string(name.c_str()));
	json_object_set_new(c, "kind", json_string(kind.c_str()));
	json_object_set_new(c, "label", json_string(label.c_str()));
	json_object_set_new(c, "x", json_real(x));
	json_object_set_new(c, "y", json_real(y));
	json_object_set_new(c, "w", json_real(w));
	json_object_set_new(c, "h", json_real(h));
	json_object_set_new(c, "horizontal", json_boolean(false));
	json_object_set_new(c, "fontSize", json_real(kind == "label" ? 11.0 : 9.0));
	json_object_set_new(c, "value", json_real((kind == "button" || kind == "toggle" || kind == "label") ? 0.0 : 0.5));
	json_object_set_new(c, "visible", json_boolean(true));
	json_object_set_new(c, "enabled", json_boolean(true));
	json_object_set_new(c, "color", json_string(""));
	json_object_set_new(c, "background", json_string(""));
	json_object_set_new(c, "macro", json_string(""));
	json_object_set_new(c, "viewTarget", json_string(""));
	json_object_set_new(c, "bindings", json_array());
	return c;
}


json_t* createDefault(bool presentation, int hp, double canvasWidth, double canvasHeight) {
	json_t* d = json_object();
	json_object_set_new(d, "version", json_integer(kDesignVersion));
	json_object_set_new(d, "assets", json_array());
	json_object_set_new(d, "title", json_string(""));
	json_object_set_new(d, "background", json_string(""));
	json_object_set_new(d, "accent", json_string(""));
	json_object_set_new(d, "hp", json_integer(std::max(1, std::min(128, hp))));
	json_object_set_new(d, "canvasWidth", json_real(std::max(160.0, std::min(8192.0, canvasWidth))));
	json_object_set_new(d, "canvasHeight", json_real(std::max(120.0, std::min(8192.0, canvasHeight))));
	json_object_set_new(d, "macros", json_array());
	json_object_set_new(d, "audioSources", json_array());
	json_t* views = json_array();
	json_t* v = json_object();
	json_object_set_new(v, "name", json_string("Main"));
	json_object_set_new(v, "components", json_array());
	json_array_append_new(views, v);
	json_object_set_new(d, "views", views);
	(void) presentation;
	return d;
}


json_t* findComponent(json_t* design, const std::string& name, int* viewIndexOut, int* componentIndexOut) {
	if (!design || !json_is_object(design) || name.empty())
		return NULL;
	json_t* views = json_object_get(design, "views");
	if (!views || !json_is_array(views))
		return NULL;
	size_t vi;
	json_t* viewJ;
	json_array_foreach(views, vi, viewJ) {
		json_t* comps = json_object_get(viewJ, "components");
		if (!comps || !json_is_array(comps))
			continue;
		size_t ci;
		json_t* cJ;
		json_array_foreach(comps, ci, cJ) {
			if (jsonStrEquals(cJ, "name", name)) {
				if (viewIndexOut)
					*viewIndexOut = (int) vi;
				if (componentIndexOut)
					*componentIndexOut = (int) ci;
				return cJ;
			}
		}
	}
	return NULL;
}


json_t* findMacro(json_t* design, const std::string& name, int* indexOut) {
	if (!design || !json_is_object(design) || name.empty())
		return NULL;
	json_t* macros = json_object_get(design, "macros");
	if (!macros || !json_is_array(macros))
		return NULL;
	size_t i;
	json_t* m;
	json_array_foreach(macros, i, m) {
		if (jsonStrEquals(m, "name", name)) {
			if (indexOut)
				*indexOut = (int) i;
			return m;
		}
	}
	return NULL;
}


static json_t* findView(json_t* design, const std::string& name, int* indexOut = NULL) {
	if (!design || !json_is_object(design))
		return NULL;
	json_t* views = json_object_get(design, "views");
	if (!views || !json_is_array(views))
		return NULL;
	size_t i;
	json_t* v;
	json_array_foreach(views, i, v) {
		if (jsonStrEquals(v, "name", name)) {
			if (indexOut)
				*indexOut = (int) i;
			return v;
		}
	}
	return NULL;
}


static int countComponents(json_t* design) {
	int count = 0;
	json_t* views = design ? json_object_get(design, "views") : NULL;
	if (!views || !json_is_array(views))
		return 0;
	size_t i;
	json_t* v;
	json_array_foreach(views, i, v) {
		json_t* comps = json_object_get(v, "components");
		if (comps && json_is_array(comps))
			count += (int) json_array_size(comps);
	}
	return count;
}


static bool validateBindings(json_t* array, const std::string& owner, std::string* error) {
	if (!array)
		return true;
	if (!json_is_array(array)) {
		if (error)
			*error = owner + ": bindings must be an array";
		return false;
	}
	if (json_array_size(array) > (size_t) kMaxBindings) {
		if (error)
			*error = owner + ": too many bindings (max 32)";
		return false;
	}
	size_t i;
	json_t* b;
	json_array_foreach(array, i, b) {
		if (!b || !json_is_object(b)) {
			if (error)
				*error = owner + ": binding must be an object";
			return false;
		}
		std::string module = getStr(b, "module");
		std::string param = getStr(b, "param");
		if (module.size() > 128 || param.size() > 128) {
			if (error)
				*error = owner + ": binding module/param too long";
			return false;
		}
		json_t* minJ = json_object_get(b, "min");
		if (minJ) {
			if (!json_is_number(minJ) || !std::isfinite(json_number_value(minJ)) ||
			    json_number_value(minJ) < 0.0 || json_number_value(minJ) > 1.0) {
				if (error)
					*error = owner + ": binding min must be 0..1";
				return false;
			}
		}
		json_t* maxJ = json_object_get(b, "max");
		if (maxJ) {
			if (!json_is_number(maxJ) || !std::isfinite(json_number_value(maxJ)) ||
			    json_number_value(maxJ) < 0.0 || json_number_value(maxJ) > 1.0) {
				if (error)
					*error = owner + ": binding max must be 0..1";
				return false;
			}
		}
		json_t* midJ = json_object_get(b, "moduleId");
		if (midJ && !json_is_integer(midJ)) {
			if (error)
				*error = owner + ": binding moduleId must be an integer";
			return false;
		}
	}
	return true;
}


bool validate(json_t* design, bool presentation, int hpFallback, std::string* error) {
	auto fail = [&](const std::string& msg) -> bool {
		if (error)
			*error = msg;
		return false;
	};
	if (!design || !json_is_object(design))
		return fail("Design must be a JSON object");
	json_t* versionJ = json_object_get(design, "version");
	if (versionJ) {
		if (!json_is_integer(versionJ))
			return fail("Unsupported design version");
		int64_t ver = json_integer_value(versionJ);
		if (ver != 1 && ver != kDesignVersion)
			return fail("Unsupported design version");
	}
	// Assets table (images / filmstrips embedded in the design)
	json_t* assets = json_object_get(design, "assets");
	if (assets) {
		if (!json_is_array(assets))
			return fail("assets must be an array");
		if (json_array_size(assets) > (size_t) kMaxAssets)
			return fail("Too many assets (max 32)");
		std::set<std::string> assetIds;
		size_t totalBytes = 0;
		size_t ai;
		json_t* a;
		json_array_foreach(assets, ai, a) {
			if (!a || !json_is_object(a))
				return fail("Asset must be an object");
			size_t idLen = 0;
			const char* idPtr = getJsonString(a, "id", &idLen);
			if (!idPtr)
				return fail("Asset id must be 1..64 characters [A-Za-z0-9_-]");
			// Reuse a small string for ids only (asset data itself is never copied).
			std::string id(idPtr, idLen);
			if (!isValidAssetId(id))
				return fail("Asset id must be 1..64 characters [A-Za-z0-9_-]");
			if (assetIds.count(id))
				return fail("Duplicate asset id: " + id);
			assetIds.insert(id);
			size_t nameLen = 0, formatLen = 0;
			getJsonString(a, "name", &nameLen);
			getJsonString(a, "format", &formatLen);
			if (nameLen > 128 || formatLen > 16)
				return fail("Asset " + id + ": name/format too long");
			double w = getNum(a, "width", 0.0);
			double h = getNum(a, "height", 0.0);
			if (!std::isfinite(w) || !std::isfinite(h) || w < 1.0 || h < 1.0 || w > 4096.0 || h > 4096.0)
				return fail("Asset " + id + ": invalid dimensions");
			json_t* dataJ = json_object_get(a, "data");
			if (!dataJ || !json_is_string(dataJ) || json_string_length(dataJ) == 0)
				return fail("Asset " + id + ": missing image data");
			const char* dataPtr = json_string_value(dataJ);
			size_t dataLen = json_string_length(dataJ);
			if (!base64LooksValidPtr(dataPtr, dataLen, kMaxAssetBytes))
				return fail("Asset " + id + ": invalid or oversized base64 data (max 2 MB)");
			totalBytes += (dataLen * 3) / 4;
			if (totalBytes > kMaxTotalAssetBytes)
				return fail("Total embedded asset size exceeds 8 MB");
		}
	}
	size_t titleLen = 0, bgLen = 0, accentLen = 0;
	getJsonString(design, "title", &titleLen);
	getJsonString(design, "background", &bgLen);
	getJsonString(design, "accent", &accentLen);
	if (titleLen > 128)
		return fail("Panel title is too long");
	if (bgLen > 64 || accentLen > 64)
		return fail("Panel color is too long");
	int hp = (int) getNum(design, "hp", hpFallback);
	if (hp < 1 || hp > 128)
		return fail("Panel hp must be between 1 and 128");
	if (presentation) {
		double cw = getNum(design, "canvasWidth", 1024.0);
		double ch = getNum(design, "canvasHeight", 720.0);
		if (!std::isfinite(cw) || !std::isfinite(ch) || cw < 160.0 || ch < 120.0 || cw > 8192.0 || ch > 8192.0)
			return fail("Presentation canvas size must be 160..8192 x 120..8192");
	}
	// Audio sources (named taps used by audio monitor components)
	std::set<std::string> audioSourceNames;
	json_t* audioSources = json_object_get(design, "audioSources");
	if (audioSources) {
		if (!json_is_array(audioSources))
			return fail("audioSources must be an array");
		if (json_array_size(audioSources) > 16)
			return fail("Too many audio sources (max 16)");
		size_t ai;
		json_t* a;
		json_array_foreach(audioSources, ai, a) {
			if (!a || !json_is_object(a))
				return fail("Audio source must be an object");
			std::string an = getStr(a, "name");
			if (an.empty() || an.size() > 64 || hasControlChar(an))
				return fail("Audio source name must be 1..64 characters");
			if (audioSourceNames.count(an))
				return fail("Duplicate audio source name: " + an);
			audioSourceNames.insert(an);
			json_t* mid = json_object_get(a, "moduleId");
			json_t* pid = json_object_get(a, "portId");
			if (mid && (!json_is_integer(mid) || json_integer_value(mid) < 0))
				return fail("Audio source " + an + ": moduleId must be a non-negative integer");
			if (pid && (!json_is_integer(pid) || json_integer_value(pid) < 0))
				return fail("Audio source " + an + ": portId must be a non-negative integer");
			std::string cm = getStr(a, "channelMode", "mono");
			if (cm != "mono" && cm != "left" && cm != "right" && cm != "mid" && cm != "side" && cm != "stereo")
				return fail("Audio source " + an + ": invalid channelMode '" + cm + "'");
			if (getStr(a, "portName").size() > 128 || getStr(a, "label").size() > 128)
				return fail("Audio source " + an + ": text too long");
		}
	}
	// Macros
	std::set<std::string> macroNames;
	json_t* macros = json_object_get(design, "macros");
	if (macros) {
		if (!json_is_array(macros))
			return fail("macros must be an array");
		if (json_array_size(macros) > (size_t) kMaxMacros)
			return fail("Too many macros (max 64)");
		size_t i;
		json_t* m;
		json_array_foreach(macros, i, m) {
			if (!m || !json_is_object(m))
				return fail("Macro must be an object");
			std::string name = getStr(m, "name");
			if (name.empty() || name.size() > 64 || hasControlChar(name))
				return fail("Macro name must be 1..64 characters");
			if (macroNames.count(name))
				return fail("Duplicate macro name: " + name);
			macroNames.insert(name);
			double value = 0.0;
			if (finiteNum(m, "value", &value) && (value < 0.0 || value > 1.0))
				return fail("Macro " + name + ": value must be 0..1");
			std::string err;
			if (!validateBindings(json_object_get(m, "bindings"), "Macro " + name, &err))
				return fail(err);
		}
	}
	// Views: validate structure/names first so viewTarget references can be checked.
	json_t* views = json_object_get(design, "views");
	if (!views || !json_is_array(views) || json_array_size(views) == 0)
		return fail("Design needs at least one view");
	if (json_array_size(views) > (size_t) kMaxViews)
		return fail("Too many views (max 16)");
	std::set<std::string> viewNames;
	size_t vi;
	json_t* v;
	json_array_foreach(views, vi, v) {
		if (!v || !json_is_object(v))
			return fail("View must be an object");
		std::string viewName = getStr(v, "name");
		if (viewName.empty() || viewName.size() > 64 || hasControlChar(viewName))
			return fail("View name must be 1..64 characters");
		if (viewNames.count(viewName))
			return fail("Duplicate view name: " + viewName);
		viewNames.insert(viewName);
		json_t* comps = json_object_get(v, "components");
		if (comps && !json_is_array(comps))
			return fail("View " + viewName + ": components must be an array");
	}
	// Components
	std::set<std::string> componentNames;
	int total = 0;
	json_array_foreach(views, vi, v) {
		std::string viewName = getStr(v, "name");
		json_t* comps = json_object_get(v, "components");
		if (!comps)
			continue;
		size_t ci;
		json_t* c;
		json_array_foreach(comps, ci, c) {
			if (!c || !json_is_object(c))
				return fail("Component must be an object");
			total++;
			if (total > kMaxComponents)
				return fail("Too many components (max 256)");
			std::string name = getStr(c, "name");
			if (name.empty() || name.size() > 64 || hasControlChar(name))
				return fail("Component name must be 1..64 characters");
			if (componentNames.count(name))
				return fail("Duplicate component name: " + name);
			componentNames.insert(name);
			std::string kind = getStr(c, "kind");
			if (!isValidKind(kind))
				return fail("Component " + name + ": invalid kind '" + kind + "'");
			if (getStr(c, "label").size() > 256 || getStr(c, "color").size() > 64 || getStr(c, "background").size() > 64)
				return fail("Component " + name + ": text/color too long");
			json_t* lockedJ = json_object_get(c, "locked");
			if (lockedJ && !json_is_boolean(lockedJ))
				return fail("Component " + name + ": locked must be boolean");
			if (kind == "image" || kind == "filmstrip") {
				std::string assetId = getStr(c, "asset");
				if (assetId.empty() || !findAsset(design, assetId))
					return fail("Component " + name + ": unknown or missing asset '" + assetId + "'");
				std::string fit = getStr(c, "fit", "stretch");
				if (fit != "stretch" && fit != "contain" && fit != "cover")
					return fail("Component " + name + ": invalid fit '" + fit + "'");
				double opacity = getNum(c, "opacity", 1.0);
				if (!std::isfinite(opacity) || opacity < 0.0 || opacity > 1.0)
					return fail("Component " + name + ": opacity must be 0..1");
				if (json_object_get(c, "invert") && !json_is_boolean(json_object_get(c, "invert")))
					return fail("Component " + name + ": invert must be boolean");
				if (kind == "filmstrip") {
					std::string behavior = getStr(c, "behavior", "static");
					if (behavior != "static" && behavior != "knob" && behavior != "slider" && behavior != "toggle" && behavior != "button")
						return fail("Component " + name + ": invalid filmstrip behavior '" + behavior + "'");
					double frames = getNum(c, "frames", 1.0);
					double cols = getNum(c, "columns", 1.0);
					double rows = getNum(c, "rows", 1.0);
					if (!std::isfinite(frames) || !std::isfinite(cols) || !std::isfinite(rows) ||
					    frames < 1.0 || frames > 256.0 || cols < 1.0 || cols > 256.0 || rows < 1.0 || rows > 256.0)
						return fail("Component " + name + ": invalid filmstrip frame layout");
					if (frames > cols * rows)
						return fail("Component " + name + ": frames exceed columns*rows");
				}
			}
			std::string macroName = getStr(c, "macro");
			if (macroName.size() > 64 || hasControlChar(macroName))
				return fail("Component " + name + ": macro reference too long");
			if (!macroName.empty() && !macroNames.count(macroName))
				return fail("Component " + name + ": unknown macro '" + macroName + "'");
			if (isAudioKind(kind)) {
				std::string src = getStr(c, "source");
				if (src.empty() || !audioSourceNames.count(src))
					return fail("Component " + name + ": unknown or missing audio source '" + src + "'");
				std::string scale = getStr(c, "scale", "log");
				if (scale != "log" && scale != "linear" && scale != "mel")
					return fail("Component " + name + ": invalid scale '" + scale + "'");
				std::string dm = getStr(c, "displayMode", "both");
				if (dm != "both" && dm != "bars" && dm != "line" && dm != "integrated" && dm != "momentary" && dm != "short-term" && dm != "rms-fast" && dm != "rms-slow" && dm != "all")
					return fail("Component " + name + ": invalid displayMode '" + dm + "'");
				std::string trig = getStr(c, "trigger", "free");
				if (trig != "free" && trig != "zero-crossing" && trig != "pitch-follow")
					return fail("Component " + name + ": invalid trigger '" + trig + "'");
				std::string orient = getStr(c, "orientation", "horizontal");
				if (orient != "horizontal" && orient != "vertical")
					return fail("Component " + name + ": invalid orientation '" + orient + "'");
				std::string cm = getStr(c, "colorMode", "static");
				if (cm != "static" && cm != "rgb" && cm != "multiband")
					return fail("Component " + name + ": invalid colorMode '" + cm + "'");
				std::string ov = getStr(c, "overlay", "none");
				if (ov != "none" && ov != "peak" && ov != "note" && ov != "freq" && ov != "dbhznote")
					return fail("Component " + name + ": invalid overlay '" + ov + "'");
				double fft = getNum(c, "fftSize", 2048.0);
				if (!std::isfinite(fft) || fft < 1024.0 || fft > 16384.0)
					return fail("Component " + name + ": fftSize must be 1024..16384");
				double sm = getNum(c, "smoothing", 0.5);
				if (!std::isfinite(sm) || sm < 0.0 || sm >= 1.0)
					return fail("Component " + name + ": smoothing must be 0..1");
				double cyc = getNum(c, "cycles", 2.0);
				if (!std::isfinite(cyc) || cyc < 1.0 || cyc > 8.0)
					return fail("Component " + name + ": cycles must be 1..8");
				double hc = getNum(c, "historyColumns", 128.0);
				if (!std::isfinite(hc) || hc < 16.0 || hc > 256.0)
					return fail("Component " + name + ": historyColumns must be 16..256");
			}
			std::string viewTarget = getStr(c, "viewTarget");
			if (viewTarget.size() > 64 || hasControlChar(viewTarget))
				return fail("Component " + name + ": view target too long");
			if (!viewTarget.empty() && !viewNames.count(viewTarget))
				return fail("Component " + name + ": unknown view target '" + viewTarget + "'");
			double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
			if (!std::isfinite(getNum(c, "x", 0.0)) || !std::isfinite(getNum(c, "y", 0.0)) ||
			    !std::isfinite(getNum(c, "w", 0.0)) || !std::isfinite(getNum(c, "h", 0.0)))
				return fail("Component " + name + ": invalid geometry");
			x = getNum(c, "x", 0.0);
			y = getNum(c, "y", 0.0);
			w = getNum(c, "w", 0.0);
			h = getNum(c, "h", 0.0);
			if (std::fabs(x) > 100000.0 || std::fabs(y) > 100000.0)
				return fail("Component " + name + ": position out of range");
			if (kind == "knob") {
				if (w < 6.0 || h < 6.0 || std::min(w, h) * 0.5 < 3.0 || std::min(w, h) * 0.5 > 200.0)
					return fail("Component " + name + ": knob radius must be 3..200");
			}
			else if (kind == "led") {
				if (w < 4.0 || h < 4.0 || std::min(w, h) * 0.5 < 2.0 || std::min(w, h) * 0.5 > 100.0)
					return fail("Component " + name + ": LED radius must be 2..100");
			}
			else if (kind == "label") {
				double fs = getNum(c, "fontSize", 10.0);
				if (!std::isfinite(fs) || fs < 4.0 || fs > 128.0)
					return fail("Component " + name + ": label size must be 4..128");
			}
			else {
				if (w <= 0.0 || h <= 0.0 || w > 4096.0 || h > 4096.0)
					return fail("Component " + name + ": size must be positive and at most 4096");
			}
			double value = getNum(c, "value", 0.0);
			if (!std::isfinite(value))
				return fail("Component " + name + ": invalid value");
			std::string err;
			if (!validateBindings(json_object_get(c, "bindings"), "Component " + name, &err))
				return fail(err);
			json_t* visJ = json_object_get(c, "visible");
			if (visJ && !json_is_boolean(visJ) && !json_is_number(visJ))
				return fail("Component " + name + ": visible must be boolean");
		}
	}
	if (!presentation) {
		// hp must be within bounds; real runtime validation happens at build.
		(void) hpFallback;
	}
	// Generator source size guard. Estimate first (no string allocation) and only
	// generate when the upper bound is near/over the limit.
	if (estimateScriptSize(design, presentation) > (size_t) kMaxSource) {
		std::string script = generateScript(design, presentation);
		if (script.size() > (size_t) kMaxSource)
			return fail("Generated panel script is too large (limit 256 KB)");
	}
	return true;
}


static std::string bindCalls(const std::string& var, json_t* bindings, const std::string& macroVar) {
	std::string out;
	if (bindings && json_is_array(bindings)) {
		size_t i;
		json_t* b;
		json_array_foreach(bindings, i, b) {
			if (!b || !json_is_object(b))
				continue;
			std::string param = getStr(b, "param");
			if (param.empty())
				continue;
			double mn = getNum(b, "min", 0.0);
			double mx = getNum(b, "max", 1.0);
			int64_t mid = 0;
			json_t* midJ = json_object_get(b, "moduleId");
			if (midJ && json_is_integer(midJ))
				mid = json_integer_value(midJ);
			std::string module = getStr(b, "module");
			char tail[96];
			std::snprintf(tail, sizeof(tail), ", %s, %s", fmtNum(mn).c_str(), fmtNum(mx).c_str());
			if (mid > 0)
				out += "    " + var + ".bindId(" + std::to_string((long long) mid) + ", " + asQuote(param) + tail + ");\n";
			else if (module.empty())
				out += "    " + var + ".bindParam(" + asQuote(param) + tail + ");\n";
			else
				out += "    " + var + ".bind(" + asQuote(module) + ", " + asQuote(param) + tail + ");\n";
		}
	}
	if (!macroVar.empty())
		out += "    " + var + ".bindMacro(" + macroVar + ");\n";
	return out;
}


std::string generateScript(json_t* design, bool presentation) {
	if (!design || !json_is_object(design))
		return "";
	std::string out = "// Generated by Rack panel designer. Edit visually in the Panel Designer;\n";
	out += "// the design JSON is stored in the patch and regenerates this script.\n\n";
	out += "void buildPanel(Panel@ p) {\n";
	std::string title = getStr(design, "title");
	std::string bg = getStr(design, "background");
	std::string accent = getStr(design, "accent");
	if (!title.empty())
		out += "    p.title = " + asQuote(title) + ";\n";
	if (!bg.empty())
		out += "    p.background = " + asQuote(bg) + ";\n";
	if (!accent.empty())
		out += "    p.accent = " + asQuote(accent) + ";\n";
	if (!presentation) {
		int hp = (int) std::lround(getNum(design, "hp", 12.0));
		hp = std::max(1, std::min(128, hp));
		out += "    p.hp = " + std::to_string(hp) + ";\n";
	}
	if (presentation) {
		double cw = getNum(design, "canvasWidth", 1024.0);
		double ch = getNum(design, "canvasHeight", 720.0);
		out = "// Generated by Rack panel designer. Edit visually in the Panel Designer;\n";
		out += "// the design JSON is stored in the patch and regenerates this script.\n\n";
		out += "double __rackPanelClamp(double v, double lo, double hi) {\n";
		out += "    if (v < lo) return lo;\n";
		out += "    if (v > hi) return hi;\n";
		out += "    return v;\n";
		out += "}\n\n";
		out += "void buildPanel(Panel@ p) {\n";
		if (!title.empty())
			out += "    p.title = " + asQuote(title) + ";\n";
		if (!bg.empty())
			out += "    p.background = " + asQuote(bg) + ";\n";
		if (!accent.empty())
			out += "    p.accent = " + asQuote(accent) + ";\n";
		out += "    // Uniform scale from the design canvas to the presentation surface.\n";
		out += "    double designW = " + fmtNum(cw) + ";\n";
		out += "    double designH = " + fmtNum(ch) + ";\n";
		out += "    double scale = 1.0;\n";
		out += "    double ox = 0.0;\n";
		out += "    double oy = 0.0;\n";
		out += "    if (p.width > 0.0 && p.height > 0.0 && designW > 0.0 && designH > 0.0) {\n";
		out += "        double sx = p.width / designW;\n";
		out += "        double sy = p.height / designH;\n";
		out += "        scale = sx < sy ? sx : sy;\n";
		out += "        ox = (p.width - designW * scale) * 0.5;\n";
		out += "        oy = (p.height - designH * scale) * 0.5;\n";
		out += "    }\n";
	}
	auto X = [&](double x) { return presentation ? ("ox + " + fmtNum(x) + " * scale") : fmtNum(x); };
	auto Y = [&](double y) { return presentation ? ("oy + " + fmtNum(y) + " * scale") : fmtNum(y); };
	auto L = [&](double v) { return presentation ? ("(" + fmtNum(v) + " * scale)") : fmtNum(v); };
	auto LClamp = [&](double v, double lo, double hi) {
		if (!presentation)
			return fmtNum(v);
		return std::string("__rackPanelClamp(") + fmtNum(v) + " * scale, " + fmtNum(lo) + ", " + fmtNum(hi) + ")";
	};

	out += "\n    // Macros\n";
	std::map<std::string, std::string> macroVars;
	json_t* macros = json_object_get(design, "macros");
	if (macros && json_is_array(macros)) {
		int mi = 0;
		size_t i;
		json_t* m;
		json_array_foreach(macros, i, m) {
			std::string name = getStr(m, "name");
			if (name.empty())
				continue;
			std::string var = "macro" + std::to_string(mi++);
			macroVars[name] = var;
			double value = getNum(m, "value", 0.5);
			value = std::max(0.0, std::min(1.0, value));
			out += "    Macro@ " + var + " = p.addMacro(" + asQuote(name) + ", " + fmtNum(value) + ");\n";
			out += bindCalls(var, json_object_get(m, "bindings"), "");
		}
	}

	out += "\n    // Audio sources\n";
	json_t* audioSources = json_object_get(design, "audioSources");
	if (audioSources && json_is_array(audioSources)) {
		size_t ai;
		json_t* a;
		json_array_foreach(audioSources, ai, a) {
			if (!a || !json_is_object(a))
				continue;
			std::string an = getStr(a, "name");
			if (an.empty())
				continue;
			int64_t mid = (int64_t) getNum(a, "moduleId", 0.0);
			int pid = (int) getNum(a, "portId", 0.0);
			std::string cm = getStr(a, "channelMode", "mono");
			out += "    rack.audio.source(" + asQuote(an) + ", " + std::to_string((long long) mid) + ", " + std::to_string(pid) + ", " + asQuote(cm) + ");\n";
		}
	}

	out += "\n    // Views\n";
	json_t* views = json_object_get(design, "views");
	std::vector<std::string> viewNames;
	if (views && json_is_array(views)) {
		size_t i;
		json_t* v;
		json_array_foreach(views, i, v) {
			std::string name = getStr(v, "name");
			if (name.empty())
				continue;
			viewNames.push_back(name);
			out += "    p.addView(" + asQuote(name) + ");\n";
		}
	}

	int ciCounter = 0;
	if (views && json_is_array(views)) {
		size_t vi;
		json_t* v;
		json_array_foreach(views, vi, v) {
			std::string viewName = getStr(v, "name");
			if (viewName.empty())
				continue;
			std::string commentName = viewName;
			for (char& ch : commentName) {
				if ((unsigned char) ch < 0x20 || ch == 0x7F)
					ch = ' ';
			}
			out += "\n    // View: " + commentName + "\n";
			out += "    p.setView(" + asQuote(viewName) + ");\n";
			json_t* comps = json_object_get(v, "components");
			if (!comps || !json_is_array(comps))
				continue;
			size_t ci;
			json_t* c;
			json_array_foreach(comps, ci, c) {
				if (!c || !json_is_object(c))
					continue;
				std::string kind = getStr(c, "kind");
				if (!isValidKind(kind))
					continue;
				std::string name = getStr(c, "name");
				std::string label = getStr(c, "label");
				double x = getNum(c, "x", 0.0);
				double y = getNum(c, "y", 0.0);
				double w = getNum(c, "w", 10.0);
				double h = getNum(c, "h", 10.0);
				double value = getNum(c, "value", 0.5);
				value = std::max(0.0, std::min(1.0, value));
				double fontSize = getNum(c, "fontSize", 9.0);
				std::string var = "c" + std::to_string(ciCounter++);
				if (kind == "knob") {
					double r = std::max(3.0, std::min(200.0, std::min(w, h) * 0.5));
					out += "    Component@ " + var + " = p.addKnob(" + asQuote(label) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(r, 3.0, 200.0) + ");\n";
				}
				else if (kind == "led") {
					double r = std::max(2.0, std::min(100.0, std::min(w, h) * 0.5));
					out += "    Component@ " + var + " = p.addLed(" + asQuote(label) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(r, 2.0, 100.0) + ");\n";
				}
				else if (kind == "slider") {
					out += "    Component@ " + var + " = p.addSlider(" + asQuote(label) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(w, 0.01, 4096.0) + ", " + LClamp(h, 0.01, 4096.0) + ", " + (getBoolVal(c, "horizontal") ? "true" : "false") + ");\n";
				}
				else if (kind == "button") {
					out += "    Component@ " + var + " = p.addButton(" + asQuote(label) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(w, 0.01, 4096.0) + ", " + LClamp(h, 0.01, 4096.0) + ");\n";
				}
				else if (kind == "toggle") {
					out += "    Component@ " + var + " = p.addToggle(" + asQuote(label) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(w, 0.01, 4096.0) + ", " + LClamp(h, 0.01, 4096.0) + ");\n";
				}
				else if (kind == "label") {
					out += "    Component@ " + var + " = p.addLabel(" + asQuote(label) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(fontSize, 4.0, 128.0) + ", " + asQuote(getStr(c, "color")) + ");\n";
				}
				else if (kind == "meter") {
					out += "    Component@ " + var + " = p.addMeter(" + asQuote(label) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(w, 0.01, 4096.0) + ", " + LClamp(h, 0.01, 4096.0) + ", " + asQuote(getStr(c, "color")) + ");\n";
				}
				else if (kind == "display") {
					out += "    Component@ " + var + " = p.addDisplay(" + asQuote(label) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(w, 0.01, 4096.0) + ", " + LClamp(h, 0.01, 4096.0) + ");\n";
				}
				else if (kind == "image") {
					out += "    Component@ " + var + " = p.addImage(" + asQuote(name) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(w, 0.01, 4096.0) + ", " + LClamp(h, 0.01, 4096.0) + ", " + asQuote(getStr(c, "asset")) + ");\n";
				}
				else if (kind == "filmstrip") {
					int frames = std::max(1, (int) std::lround(getNum(c, "frames", 1.0)));
					int cols = std::max(1, (int) std::lround(getNum(c, "columns", 1.0)));
					int rows = std::max(1, (int) std::lround(getNum(c, "rows", 1.0)));
					std::string behavior = getStr(c, "behavior", "static");
					out += "    Component@ " + var + " = p.addFilmstrip(" + asQuote(name) + ", " + asQuote(label) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(w, 0.01, 4096.0) + ", " + LClamp(h, 0.01, 4096.0) + ", " + asQuote(getStr(c, "asset")) + ", " + std::to_string(frames) + ", " + std::to_string(cols) + ", " + std::to_string(rows) + ", " + asQuote(behavior) + ");\n";
				}
				else if (isAudioKind(kind)) {
					out += "    Component@ " + var + " = p.addAudioView(" + asQuote(kind) + ", " + asQuote(name) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(w, 0.01, 4096.0) + ", " + LClamp(h, 0.01, 4096.0) + ", " + asQuote(getStr(c, "source")) + ");\n";
				}
				else {
					out += "    Component@ " + var + " = p.addCustom(" + asQuote(name) + ", " + X(x) + ", " + Y(y) + ", " + LClamp(w, 0.01, 4096.0) + ", " + LClamp(h, 0.01, 4096.0) + ");\n";
				}
				out += "    if (" + var + " !is null) {\n";
				out += "        " + var + ".name = " + asQuote(name) + ";\n";
				if (kind != "label" && kind != "image" && !isAudioKind(kind)) {
					out += "        " + var + ".value = " + fmtNum(value) + ";\n";
				}
				out += "        " + var + ".visible = " + (getBoolVal(c, "visible", true) ? "true" : "false") + ";\n";
				out += "        " + var + ".enabled = " + (getBoolVal(c, "enabled", true) ? "true" : "false") + ";\n";
				if (isAudioKind(kind)) {
					int fft = (int) std::lround(getNum(c, "fftSize", 2048.0));
					fft = std::max(1024, std::min(16384, fft));
					out += "        " + var + ".fftSize = " + std::to_string(fft) + ";\n";
					out += "        " + var + ".scale = " + asQuote(getStr(c, "scale", "log")) + ";\n";
					out += "        " + var + ".smoothing = " + fmtNum(getNum(c, "smoothing", 0.5)) + ";\n";
					out += "        " + var + ".displayMode = " + asQuote(getStr(c, "displayMode", "both")) + ";\n";
					out += "        " + var + ".trigger = " + asQuote(getStr(c, "trigger", "free")) + ";\n";
					out += "        " + var + ".cycles = " + std::to_string(std::max(1, std::min(8, (int) std::lround(getNum(c, "cycles", 2.0))))) + ";\n";
					out += "        " + var + ".colorMode = " + asQuote(getStr(c, "colorMode", "static")) + ";\n";
					out += "        " + var + ".orientation = " + asQuote(getStr(c, "orientation", "horizontal")) + ";\n";
					out += "        " + var + ".tilt = " + fmtNum(getNum(c, "tilt", 0.0)) + ";\n";
					out += "        " + var + ".historyColumns = " + std::to_string(std::max(16, std::min(256, (int) std::lround(getNum(c, "historyColumns", 128.0))))) + ";\n";
					out += "        " + var + ".calDb = " + fmtNum(getNum(c, "calDb", 0.0)) + ";\n";
					out += "        " + var + ".overlay = " + asQuote(getStr(c, "overlay", "none")) + ";\n";
					out += "        " + var + ".peakHistory = " + (getBoolVal(c, "peakHistory", false) ? "true" : "false") + ";\n";
					out += "        " + var + ".waveformLoop = " + (getBoolVal(c, "waveformLoop", true) ? "true" : "false") + ";\n";
					out += "        " + var + ".waveformSpeed = " + fmtNum(getNum(c, "waveformSpeed", 1.0)) + ";\n";
				}
				if (kind == "image" || kind == "filmstrip") {
					out += "        " + var + ".fit = " + asQuote(getStr(c, "fit", "stretch")) + ";\n";
					out += "        " + var + ".opacity = " + fmtNum(getNum(c, "opacity", 1.0)) + ";\n";
					if (getBoolVal(c, "invert", false))
						out += "        " + var + ".invert = true;\n";
				}
				std::string color = getStr(c, "color");
				std::string bgColor = getStr(c, "background");
				if (!color.empty() && kind != "label" && kind != "meter" && kind != "image" && kind != "filmstrip")
					out += "        " + var + ".color = " + asQuote(color) + ";\n";
				if (!bgColor.empty() && kind != "image" && kind != "filmstrip")
					out += "        " + var + ".background = " + asQuote(bgColor) + ";\n";
				std::string vt = getStr(c, "viewTarget");
				if (!vt.empty() && kind != "image")
					out += "        " + var + ".viewTarget = " + asQuote(vt) + ";\n";
				std::string macroVar;
				std::string macroName = getStr(c, "macro");
				if (!macroName.empty() && kind != "image") {
					auto mit = macroVars.find(macroName);
					if (mit != macroVars.end())
						macroVar = mit->second;
				}
				std::string calls = kind == "image" ? "" : bindCalls(var, json_object_get(c, "bindings"), macroVar);
				if (!calls.empty()) {
					// bindCalls lines are indented for top-level; re-indent inside the null check.
					size_t start = 0;
					while (start < calls.size()) {
						size_t nl = calls.find('\n', start);
						std::string line = (nl == std::string::npos) ? calls.substr(start) : calls.substr(start, nl - start);
						if (!line.empty()) {
							if (line.rfind("    ", 0) == 0)
								line = "    " + line;
							out += line + "\n";
						}
						if (nl == std::string::npos)
							break;
						start = nl + 1;
					}
				}
				out += "    }\n";
			}
		}
	}
	if (!viewNames.empty())
		out += "\n    p.setView(" + asQuote(viewNames.front()) + ");\n";
	out += "}\n";
	return out;
}


std::string serialize(json_t* design) {
	if (!design)
		return "";
	char* s = json_dumps(design, JSON_COMPACT | JSON_ENCODE_ANY | JSON_REAL_PRECISION(9));
	if (!s)
		return "";
	std::string out(s);
	std::free(s);
	return out;
}


static std::string uniqueName(json_t* design, const std::string& prefix) {
	for (int i = 1; i < 10000; i++) {
		std::string candidate = prefix + std::to_string(i);
		if (!findComponent(design, candidate))
			return candidate;
	}
	return prefix + "x";
}


static std::string uniqueDerivedName(json_t* design, const std::string& base, const std::string& fallbackPrefix) {
	std::string safe = base;
	if (safe.size() > 48)
		safe.resize(48);
	if (safe.empty())
		safe = fallbackPrefix;
	for (int i = 1; i < 10000; i++) {
		std::string suffix = "_" + std::to_string(i);
		std::string candidate = safe;
		if (candidate.size() + suffix.size() > 64)
			candidate.resize(64 - suffix.size());
		candidate += suffix;
		if (!findComponent(design, candidate))
			return candidate;
	}
	return uniqueName(design, fallbackPrefix);
}

static std::string uniqueViewName(json_t* design, const std::string& base) {
	std::string safe = base.empty() ? "View" : base;
	if (safe.size() > 48)
		safe.resize(48);
	json_t* views = design ? json_object_get(design, "views") : NULL;
	auto exists = [&](const std::string& name) {
		if (!views || !json_is_array(views))
			return false;
		size_t i;
		json_t* v;
		json_array_foreach(views, i, v) {
			if (json_is_object(v) && getStr(v, "name") == name)
				return true;
		}
		return false;
	};
	if (!exists(safe))
		return safe;
	for (int i = 1; i < 10000; i++) {
		std::string suffix = "_" + std::to_string(i);
		std::string candidate = safe;
		if (candidate.size() + suffix.size() > 64)
			candidate.resize(64 - suffix.size());
		candidate += suffix;
		if (!exists(candidate))
			return candidate;
	}
	return "View";
}


static json_t* makeView(const std::string& name) {
	json_t* v = json_object();
	json_object_set_new(v, "name", json_string(name.c_str()));
	json_object_set_new(v, "components", json_array());
	return v;
}


static json_t* cloneJson(json_t* value) {
	if (!value)
		return NULL;
	return json_deep_copy(value);
}


static void updateComponentField(json_t* c, json_t* args) {
	auto has = [&](const char* key) { return args && json_object_get(args, key); };
	if (has("label")) {
		json_t* v = json_object_get(args, "label");
		if (json_is_string(v))
			json_object_set_new(c, "label", json_string(json_string_value(v)));
	}
	if (has("kind")) {
		json_t* v = json_object_get(args, "kind");
		if (json_is_string(v))
			json_object_set_new(c, "kind", json_string(json_string_value(v)));
	}
	const char* nums[] = {"x", "y", "w", "h", "fontSize"};
	for (const char* key : nums) {
		if (has(key) && json_is_number(json_object_get(args, key)))
			json_object_set_new(c, key, json_real(json_number_value(json_object_get(args, key))));
	}
	if (has("radius") && json_is_number(json_object_get(args, "radius"))) {
		double r = json_number_value(json_object_get(args, "radius"));
		json_object_set_new(c, "w", json_real(r * 2.0));
		json_object_set_new(c, "h", json_real(r * 2.0));
	}
	if (has("value") && json_is_number(json_object_get(args, "value")))
		json_object_set_new(c, "value", json_real(std::max(0.0, std::min(1.0, json_number_value(json_object_get(args, "value"))))));
	const char* bools[] = {"horizontal", "visible", "enabled", "locked", "invert"};
	for (const char* key : bools) {
		if (has(key)) {
			json_t* v = json_object_get(args, key);
			if (json_is_boolean(v))
				json_object_set_new(c, key, json_boolean(json_is_true(v)));
			else if (json_is_number(v))
				json_object_set_new(c, key, json_boolean(json_number_value(v) != 0.0));
		}
	}
	const char* strs[] = {"color", "background", "macro", "viewTarget", "asset", "behavior", "fit",
	                      "source", "scale", "displayMode", "trigger", "colorMode", "orientation", "overlay"};
	for (const char* key : strs) {
		if (has(key) && json_is_string(json_object_get(args, key)))
			json_object_set_new(c, key, json_string(json_string_value(json_object_get(args, key))));
	}
	const char* ints[] = {"frames", "columns", "rows", "fftSize", "cycles", "historyColumns"};
	for (const char* key : ints) {
		if (!has(key))
			continue;
		json_t* v = json_object_get(args, key);
		if (json_is_integer(v))
			json_object_set_new(c, key, json_integer(json_integer_value(v)));
		else if (json_is_number(v))
			json_object_set_new(c, key, json_integer((json_int_t) std::lround(json_number_value(v))));
	}
	const char* audioNums[] = {"smoothing", "tilt", "calDb", "waveformSpeed"};
	for (const char* key : audioNums) {
		if (has(key) && json_is_number(json_object_get(args, key)))
			json_object_set_new(c, key, json_real(json_number_value(json_object_get(args, key))));
	}
	const char* audioBools[] = {"peakHistory", "waveformLoop"};
	for (const char* key : audioBools) {
		if (!has(key))
			continue;
		json_t* v = json_object_get(args, key);
		if (json_is_boolean(v))
			json_object_set_new(c, key, json_boolean(json_is_true(v)));
		else if (json_is_number(v))
			json_object_set_new(c, key, json_boolean(json_number_value(v) != 0.0));
	}
	if (has("opacity")) {
		json_t* v = json_object_get(args, "opacity");
		if (json_is_number(v))
			json_object_set_new(c, "opacity", json_real(std::max(0.0, std::min(1.0, json_number_value(v)))));
	}
}


static void updateMacroField(json_t* m, json_t* args) {
	if (!args || !json_is_object(args))
		return;
	if (json_t* v = json_object_get(args, "name")) {
		if (json_is_string(v))
			json_object_set_new(m, "name", json_string(json_string_value(v)));
	}
	if (json_t* v = json_object_get(args, "value")) {
		if (json_is_number(v))
			json_object_set_new(m, "value", json_real(std::max(0.0, std::min(1.0, json_number_value(v)))));
	}
}


static void updateBindingField(json_t* b, json_t* args) {
	if (!b || !json_is_object(b) || !args || !json_is_object(args))
		return;
	if (json_t* v = json_object_get(args, "module")) {
		if (json_is_string(v))
			json_object_set_new(b, "module", json_string(json_string_value(v)));
	}
	if (json_t* v = json_object_get(args, "moduleId")) {
		if (json_is_integer(v))
			json_object_set_new(b, "moduleId", json_integer(json_integer_value(v)));
		else if (json_is_number(v))
			json_object_set_new(b, "moduleId", json_integer((json_int_t) json_number_value(v)));
	}
	if (json_t* v = json_object_get(args, "param")) {
		if (json_is_string(v))
			json_object_set_new(b, "param", json_string(json_string_value(v)));
	}
	if (json_t* v = json_object_get(args, "min")) {
		if (json_is_number(v))
			json_object_set_new(b, "min", json_real(json_number_value(v)));
	}
	if (json_t* v = json_object_get(args, "max")) {
		if (json_is_number(v))
			json_object_set_new(b, "max", json_real(json_number_value(v)));
	}
}


static bool applyOperationInternal(json_t* design, bool presentation, int hpFallback, const std::string& op, json_t* args,
                                   json_t** resultOut, bool validateAfter, bool makeBackup, bool wantResult,
                                   std::string* error) {
	if (resultOut)
		*resultOut = NULL;
	if (!design || !json_is_object(design)) {
		if (error)
			*error = "Design is not available";
		return false;
	}
	if (!args || !json_is_object(args))
		args = NULL;
	// Save a copy for rollback only when this call is responsible for atomicity.
	JsonHolder backup;
	if (makeBackup)
		backup.p = cloneJson(design);
	bool rolledBack = false;
	auto rollback = [&]() {
		if (!backup.get() || rolledBack)
			return;
		rolledBack = true;
		json_object_clear(design);
		const char* key;
		json_t* value;
		json_object_foreach(backup.get(), key, value)
			json_object_set(design, key, value);
	};
	auto fail = [&](const std::string& msg) -> bool {
		rollback();
		if (error)
			*error = msg;
		return false;
	};
	auto argStr = [&](const char* key, const char* fallback = "") -> std::string {
		return getStr(args, key, fallback);
	};
	auto argNum = [&](const char* key, bool* has) -> double {
		json_t* v = args ? json_object_get(args, key) : NULL;
		if (v && json_is_number(v) && std::isfinite(json_number_value(v))) {
			if (has)
				*has = true;
			return json_number_value(v);
		}
		if (has)
			*has = false;
		return 0.0;
	};
	auto finish = [&](json_t* result, bool validateThis = true) -> bool {
		if (validateAfter && validateThis) {
			std::string verr;
			if (!validate(design, presentation, hpFallback, &verr)) {
				rollback();
				if (result)
					json_decref(result);
				return fail(verr.empty() ? "Invalid panel design" : verr);
			}
		}
		if (resultOut && wantResult) {
			*resultOut = result;
		}
		else if (result) {
			json_decref(result);
		}
		return true;
	};

	if (op == "addAudioSource" || op == "audioSource.add") {
		json_t* audioSources = json_object_get(design, "audioSources");
		if (!audioSources || !json_is_array(audioSources)) {
			audioSources = json_array();
			json_object_set_new(design, "audioSources", audioSources);
		}
		if (json_array_size(audioSources) >= 16)
			return fail("Too many audio sources (max 16)");
		std::string name = argStr("name");
		if (name.empty()) {
			for (int i = 1; i < 10000; i++) {
				std::string candidate = "audio" + std::to_string(i);
				bool exists = false;
				size_t i2; json_t* a2;
				json_array_foreach(audioSources, i2, a2) {
					if (json_is_object(a2) && getStr(a2, "name") == candidate) exists = true;
				}
				if (!exists) { name = candidate; break; }
			}
		}
		if (name.empty() || name.size() > 64 || hasControlChar(name))
			return fail("Invalid audio source name");
		size_t i2; json_t* a2;
		json_array_foreach(audioSources, i2, a2) {
			if (json_is_object(a2) && getStr(a2, "name") == name)
				return fail("Duplicate audio source name: " + name);
		}
		std::string cm = argStr("channelMode", "mono");
		if (cm != "mono" && cm != "left" && cm != "right" && cm != "mid" && cm != "side" && cm != "stereo")
			return fail("Invalid channelMode: " + cm);
		json_t* a = json_object();
		json_object_set_new(a, "name", json_string(name.c_str()));
		json_object_set_new(a, "label", json_string(argStr("label").c_str()));
		json_object_set_new(a, "moduleId", json_integer((json_int_t) argNum("moduleId", NULL)));
		json_object_set_new(a, "portId", json_integer((json_int_t) argNum("portId", NULL)));
		json_object_set_new(a, "portName", json_string(argStr("portName").c_str()));
		json_object_set_new(a, "channelMode", json_string(cm.c_str()));
		json_array_append_new(audioSources, a);
		json_t* result = json_object();
		json_object_set_new(result, "audioSource", json_incref(a));
		return finish(result);
	}
	if (op == "updateAudioSource" || op == "audioSource.update") {
		json_t* audioSources = json_object_get(design, "audioSources");
		std::string name = argStr("name");
		json_t* a = NULL;
		if (audioSources && json_is_array(audioSources)) {
			size_t i2; json_t* a2;
			json_array_foreach(audioSources, i2, a2) {
				if (json_is_object(a2) && getStr(a2, "name") == name) {
					a = a2;
					break;
				}
			}
		}
		if (!a)
			return fail("Audio source not found: " + name);
		std::string newName = argStr("newName");
		if (!newName.empty() && newName != name) {
			if (newName.size() > 64 || hasControlChar(newName))
				return fail("Invalid audio source name");
			json_object_set_new(a, "name", json_string(newName.c_str()));
			json_t* views = json_object_get(design, "views");
			if (views && json_is_array(views)) {
				size_t vi, ci; json_t* vJ; json_t* cJ;
				json_array_foreach(views, vi, vJ) {
					json_t* comps = json_object_get(vJ, "components");
					if (comps && json_is_array(comps)) {
						json_array_foreach(comps, ci, cJ) {
							if (getStr(cJ, "source") == name)
								json_object_set_new(cJ, "source", json_string(newName.c_str()));
						}
					}
				}
			}
		}
		if (args && json_object_get(args, "label") && json_is_string(json_object_get(args, "label")))
			json_object_set_new(a, "label", json_incref(json_object_get(args, "label")));
		if (args && json_object_get(args, "portName") && json_is_string(json_object_get(args, "portName")))
			json_object_set_new(a, "portName", json_incref(json_object_get(args, "portName")));
		if (args && json_object_get(args, "moduleId") && json_is_number(json_object_get(args, "moduleId")))
			json_object_set_new(a, "moduleId", json_integer((json_int_t) json_number_value(json_object_get(args, "moduleId"))));
		if (args && json_object_get(args, "portId") && json_is_number(json_object_get(args, "portId")))
			json_object_set_new(a, "portId", json_integer((json_int_t) json_number_value(json_object_get(args, "portId"))));
		std::string cm = argStr("channelMode");
		if (!cm.empty()) {
			if (cm != "mono" && cm != "left" && cm != "right" && cm != "mid" && cm != "side" && cm != "stereo")
				return fail("Invalid channelMode: " + cm);
			json_object_set_new(a, "channelMode", json_string(cm.c_str()));
		}
		json_t* result = json_object();
		json_object_set_new(result, "audioSource", json_incref(a));
		return finish(result);
	}
	if (op == "removeAudioSource" || op == "audioSource.remove") {
		json_t* audioSources = json_object_get(design, "audioSources");
		std::string name = argStr("name");
		if (!audioSources || !json_is_array(audioSources))
			return fail("Audio source not found: " + name);
		size_t i2; json_t* a2;
		bool removed = false;
		json_array_foreach(audioSources, i2, a2) {
			if (json_is_object(a2) && getStr(a2, "name") == name) {
				json_array_remove(audioSources, i2);
				removed = true;
				break;
			}
		}
		if (!removed)
			return fail("Audio source not found: " + name);
		return finish(json_boolean(true));
	}
	if (op == "addComponent" || op == "component.add") {
		json_t* views = json_object_get(design, "views");
		if (!views || !json_is_array(views))
			return fail("Design has no views");
		int capacity = presentation ? 12 : ((int) getNum(design, "hp", hpFallback) * 15);
		double cw = presentation ? getNum(design, "canvasWidth", 1024.0) : (double) capacity;
		double ch = presentation ? getNum(design, "canvasHeight", 720.0) : 340.0;
		std::string viewName = argStr("view", getStr((json_t*) json_array_get(views, 0), "name").c_str());
		json_t* viewJ = findView(design, viewName);
		if (!viewJ)
			return fail("View not found: " + viewName);
		std::string kind = argStr("kind", "knob");
		if (!isValidKind(kind))
			return fail("Invalid component kind: " + kind);
		std::string name = argStr("name");
		if (name.empty())
			name = uniqueName(design, kind);
		if (findComponent(design, name))
			return fail("Duplicate component name: " + name);
		if (countComponents(design) >= kMaxComponents)
			return fail("Too many components (max 256)");
		double w = 44, h = 44, x = 0, y = 0;
		std::string label = argStr("label");
		if (kind == "knob") { w = 44; h = 44; if (label.empty()) label = name; }
		else if (kind == "led") { w = 16; h = 16; }
		else if (kind == "slider") { w = 22; h = 96; if (label.empty()) label = name; }
		else if (kind == "button" || kind == "toggle") { w = 84; h = 26; if (label.empty()) label = name; }
		else if (kind == "label") { w = 0; h = 0; if (label.empty()) label = "Label"; }
		else if (kind == "meter") { w = 18; h = 84; if (label.empty()) label = name; }
		else if (kind == "display") { w = 120; h = 30; }
		else if (kind == "image") { w = 140; h = 100; }
		else if (kind == "filmstrip") { w = 64; h = 64; }
		else if (kind == "custom") { w = 140; h = 80; }
		else if (kind == "oscilloscope" || kind == "waveform" || kind == "spectrum" || kind == "spectrogram") { w = 240; h = 140; }
		else if (kind == "loudness") { w = 220; h = 100; }
		else if (kind == "vu") { w = 180; h = 110; }
		else if (kind == "stereometer") { w = 200; h = 200; }
		json_t* comps = json_object_get(viewJ, "components");
		size_t count = comps && json_is_array(comps) ? json_array_size(comps) : 0;
		x = cw * 0.5 - w * 0.5 + (double) (count % 8) * 12.0;
		y = ch * 0.5 - h * 0.5 + (double) (count % 8) * 12.0;
		bool has = false;
		double v = argNum("x", &has); if (has) x = v;
		v = argNum("y", &has); if (has) y = v;
		v = argNum("w", &has); if (has) w = v;
		v = argNum("h", &has); if (has) h = v;
		v = argNum("radius", &has);
		if (has && (kind == "knob" || kind == "led")) { w = v * 2.0; h = v * 2.0; }
		if (kind == "label" && label.empty())
			label = "Label";
		json_t* c = makeComponent(kind, name, label, x, y, w, h);
		updateComponentField(c, args);
		if (isAudioKind(kind)) {
			json_t* audioSources = json_object_get(design, "audioSources");
			if (!audioSources || !json_is_array(audioSources)) {
				audioSources = json_array();
				json_object_set_new(design, "audioSources", audioSources);
			}
			std::string src = getStr(c, "source");
			auto findSource = [&](const std::string& s) -> json_t* {
				size_t i; json_t* a;
				json_array_foreach(audioSources, i, a) {
					if (json_is_object(a) && getStr(a, "name") == s)
						return a;
				}
				return NULL;
			};
			if (src.empty()) {
				if (json_array_size(audioSources) > 0 && findSource("audio1") == NULL) {
					// Pick the first declared source
					json_t* first = json_array_get(audioSources, 0);
					if (first && json_is_object(first))
						src = getStr(first, "name");
				}
				if (src.empty()) {
					for (int i = 1; i < 10000; i++) {
						std::string candidate = "audio" + std::to_string(i);
						if (!findSource(candidate)) { src = candidate; break; }
					}
					json_t* a = json_object();
					json_object_set_new(a, "name", json_string(src.c_str()));
					json_object_set_new(a, "label", json_string(""));
					double mid = getNum(args, "moduleId", 0.0);
					double pid = getNum(args, "portId", 0.0);
					json_object_set_new(a, "moduleId", json_integer((json_int_t) mid));
					json_object_set_new(a, "portId", json_integer((json_int_t) pid));
					json_object_set_new(a, "portName", json_string(""));
					std::string cm = getStr(args, "channelMode", "mono");
					if (cm != "mono" && cm != "left" && cm != "right" && cm != "mid" && cm != "side" && cm != "stereo")
						cm = "mono";
					json_object_set_new(a, "channelMode", json_string(cm.c_str()));
					json_array_append_new(audioSources, a);
				}
				json_object_set_new(c, "source", json_string(src.c_str()));
			}
			else if (!findSource(src)) {
				json_t* a = json_object();
				json_object_set_new(a, "name", json_string(src.c_str()));
				json_object_set_new(a, "label", json_string(""));
				double mid = getNum(args, "moduleId", 0.0);
				double pid = getNum(args, "portId", 0.0);
				json_object_set_new(a, "moduleId", json_integer((json_int_t) mid));
				json_object_set_new(a, "portId", json_integer((json_int_t) pid));
				json_object_set_new(a, "portName", json_string(""));
				std::string cm = getStr(args, "channelMode", "mono");
				if (cm != "mono" && cm != "left" && cm != "right" && cm != "mid" && cm != "side" && cm != "stereo")
					cm = "mono";
				json_object_set_new(a, "channelMode", json_string(cm.c_str()));
				json_array_append_new(audioSources, a);
			}
		}
		if (args) {
			if (json_t* m = json_object_get(args, "macro"))
				if (json_is_string(m))
					json_object_set_new(c, "macro", json_incref(m));
		}
		if (!comps || !json_is_array(comps)) {
			comps = json_array();
			json_object_set_new(viewJ, "components", comps);
		}
		json_array_append_new(comps, c);
		json_t* result = json_object();
		json_object_set_new(result, "component", json_incref(c));
		json_object_set_new(result, "view", json_string(viewName.c_str()));
		return finish(result);
	}
	if (op == "updateComponent" || op == "component.update") {
		std::string name = argStr("name");
		if (name.empty())
			return fail("updateComponent requires name");
		json_t* c = findComponent(design, name);
		if (!c)
			return fail("Component not found: " + name);
		std::string newName = argStr("newName");
		if (!newName.empty() && newName != name) {
			// Reject duplicates before renaming; update macro references to components? none.
			if (findComponent(design, newName))
				return fail("Duplicate component name: " + newName);
			json_object_set_new(c, "name", json_string(newName.c_str()));
		}
		updateComponentField(c, args);
		json_t* result = json_object();
		json_object_set_new(result, "component", json_incref(c));
		return finish(result);
	}
	if (op == "removeComponent" || op == "component.remove") {
		std::string name = argStr("name");
		int vi = -1, ci = -1;
		if (!findComponent(design, name, &vi, &ci))
			return fail("Component not found: " + name);
		json_t* views = json_object_get(design, "views");
		json_t* viewJ = json_array_get(views, (size_t) vi);
		json_t* comps = json_object_get(viewJ, "components");
		json_array_remove(comps, (size_t) ci);
		return finish(json_boolean(true));
	}
	if (op == "addMacro" || op == "macro.add") {
		json_t* macros = json_object_get(design, "macros");
		if (!macros || !json_is_array(macros)) {
			macros = json_array();
			json_object_set_new(design, "macros", macros);
		}
		if (json_array_size(macros) >= (size_t) kMaxMacros)
			return fail("Too many macros (max 64)");
		std::string name = argStr("name");
		if (name.empty()) {
			for (int i = 1; i < 10000; i++) {
				std::string candidate = "Macro" + std::to_string(i);
				if (!findMacro(design, candidate)) { name = candidate; break; }
			}
		}
		if (findMacro(design, name))
			return fail("Duplicate macro name: " + name);
		double val = argNum("value", NULL);
		if (val < 0.0) val = 0.0;
		if (val > 1.0) val = 1.0;
		if (!args || !json_object_get(args, "value"))
			val = 0.5;
		json_t* m = json_object();
		json_object_set_new(m, "name", json_string(name.c_str()));
		json_object_set_new(m, "value", json_real(val));
		json_object_set_new(m, "bindings", json_array());
		json_array_append_new(macros, m);
		json_t* result = json_object();
		json_object_set_new(result, "macro", json_incref(m));
		return finish(result);
	}
	if (op == "updateMacro" || op == "macro.update") {
		std::string name = argStr("name");
		json_t* m = findMacro(design, name);
		if (!m)
			return fail("Macro not found: " + name);
		std::string newName = argStr("newName");
		if (!newName.empty() && newName != name) {
			if (findMacro(design, newName))
				return fail("Duplicate macro name: " + newName);
			json_object_set_new(m, "name", json_string(newName.c_str()));
			// Rename component macro references
			json_t* views = json_object_get(design, "views");
			if (views && json_is_array(views)) {
				size_t vi, ci;
				json_t* vJ; json_t* cJ;
				json_array_foreach(views, vi, vJ) {
					json_t* comps = json_object_get(vJ, "components");
					if (comps && json_is_array(comps)) {
						json_array_foreach(comps, ci, cJ) {
							if (getStr(cJ, "macro") == name)
								json_object_set_new(cJ, "macro", json_string(newName.c_str()));
						}
					}
				}
			}
		}
		updateMacroField(m, args);
		if (args && json_is_string(json_object_get(args, "newName")))
			json_object_set_new(m, "name", json_incref(json_object_get(args, "newName")));
		json_t* result = json_object();
		json_object_set_new(result, "macro", json_incref(m));
		return finish(result);
	}
	if (op == "removeMacro" || op == "macro.remove") {
		std::string name = argStr("name");
		int mi = -1;
		if (!findMacro(design, name, &mi))
			return fail("Macro not found: " + name);
		json_t* macros = json_object_get(design, "macros");
		json_array_remove(macros, (size_t) mi);
		json_t* views = json_object_get(design, "views");
		if (views && json_is_array(views)) {
			size_t vi, ci;
			json_t* vJ; json_t* cJ;
			json_array_foreach(views, vi, vJ) {
				json_t* comps = json_object_get(vJ, "components");
				if (comps && json_is_array(comps)) {
					json_array_foreach(comps, ci, cJ) {
						if (getStr(cJ, "macro") == name)
							json_object_set_new(cJ, "macro", json_string(""));
					}
				}
			}
		}
		return finish(json_boolean(true));
	}
	if (op == "addBinding" || op == "binding.add") {
		std::string target = argStr("target", "component");
		std::string name = argStr("name");
		json_t* owner = NULL;
		if (target == "macro")
			owner = findMacro(design, name);
		else
			owner = findComponent(design, name);
		if (!owner)
			return fail("Binding target not found: " + name);
		json_t* bindings = json_object_get(owner, "bindings");
		if (!bindings || !json_is_array(bindings)) {
			bindings = json_array();
			json_object_set_new(owner, "bindings", bindings);
		}
		if (json_array_size(bindings) >= (size_t) kMaxBindings)
			return fail("Too many bindings (max 32)");
		int64_t mid = 0;
		json_t* midJ = args ? json_object_get(args, "moduleId") : NULL;
		if (midJ && json_is_integer(midJ))
			mid = json_integer_value(midJ);
		double mn = 0.0, mx = 1.0;
		bool has = false;
		double v = argNum("min", &has); if (has) mn = v;
		v = argNum("max", &has); if (has) mx = v;
		json_t* b = makeBinding(argStr("module"), mid, argStr("param"), mn, mx);
		json_array_append_new(bindings, b);
		json_t* result = json_object();
		json_object_set_new(result, "binding", json_incref(b));
		json_object_set_new(result, "index", json_integer((json_int_t) (json_array_size(bindings) - 1)));
		return finish(result);
	}
	if (op == "updateBinding" || op == "binding.update") {
		std::string target = argStr("target", "component");
		std::string name = argStr("name");
		json_t* owner = target == "macro" ? findMacro(design, name) : findComponent(design, name);
		if (!owner)
			return fail("Binding target not found: " + name);
		json_t* bindings = json_object_get(owner, "bindings");
		int64_t index = 0;
		json_t* idxJ = args ? json_object_get(args, "index") : NULL;
		if (!idxJ || !json_is_integer(idxJ))
			return fail("updateBinding requires index");
		index = json_integer_value(idxJ);
		if (!bindings || !json_is_array(bindings) || index < 0 || index >= (int64_t) json_array_size(bindings))
			return fail("Binding index out of range");
		json_t* b = json_array_get(bindings, (size_t) index);
		updateBindingField(b, args);
		json_t* result = json_object();
		json_object_set_new(result, "binding", json_incref(b));
		return finish(result);
	}
	if (op == "removeBinding" || op == "binding.remove") {
		std::string target = argStr("target", "component");
		std::string name = argStr("name");
		json_t* owner = target == "macro" ? findMacro(design, name) : findComponent(design, name);
		if (!owner)
			return fail("Binding target not found: " + name);
		json_t* bindings = json_object_get(owner, "bindings");
		json_t* idxJ = args ? json_object_get(args, "index") : NULL;
		if (!idxJ || !json_is_integer(idxJ))
			return fail("removeBinding requires index");
		int64_t index = json_integer_value(idxJ);
		if (!bindings || !json_is_array(bindings) || index < 0 || index >= (int64_t) json_array_size(bindings))
			return fail("Binding index out of range");
		json_array_remove(bindings, (size_t) index);
		return finish(json_boolean(true));
	}
	if (op == "addView" || op == "view.add") {
		json_t* views = json_object_get(design, "views");
		if (!views || !json_is_array(views)) {
			views = json_array();
			json_object_set_new(design, "views", views);
		}
		if (json_array_size(views) >= (size_t) kMaxViews)
			return fail("Too many views (max 16)");
		std::string name = argStr("name");
		if (name.empty()) {
			for (int i = 1; i < 10000; i++) {
				std::string candidate = "View" + std::to_string(i);
				if (!findView(design, candidate)) { name = candidate; break; }
			}
		}
		if (findView(design, name))
			return fail("Duplicate view name: " + name);
		json_t* v = makeView(name);
		json_array_append_new(views, v);
		json_t* result = json_object();
		json_object_set_new(result, "view", json_incref(v));
		return finish(result);
	}
	if (op == "renameView" || op == "view.rename") {
		std::string name = argStr("name");
		std::string newName = argStr("newName", argStr("new_name").c_str());
		json_t* v = findView(design, name);
		if (!v)
			return fail("View not found: " + name);
		if (newName.empty() || newName == name)
			return fail("renameView requires a new view name");
		if (findView(design, newName))
			return fail("Duplicate view name: " + newName);
		json_object_set_new(v, "name", json_string(newName.c_str()));
		// Update viewTarget references
		json_t* views = json_object_get(design, "views");
		if (views && json_is_array(views)) {
			size_t vi, ci; json_t* vJ; json_t* cJ;
			json_array_foreach(views, vi, vJ) {
				json_t* comps = json_object_get(vJ, "components");
				if (comps && json_is_array(comps)) {
					json_array_foreach(comps, ci, cJ) {
						if (getStr(cJ, "viewTarget") == name)
							json_object_set_new(cJ, "viewTarget", json_string(newName.c_str()));
					}
				}
			}
		}
		json_t* result = json_object();
		json_object_set_new(result, "view", json_incref(v));
		return finish(result);
	}
	if (op == "removeView" || op == "view.remove") {
		std::string name = argStr("name");
		int vi = -1;
		json_t* v = findView(design, name, &vi);
		if (!v)
			return fail("View not found: " + name);
		json_t* views = json_object_get(design, "views");
		if (json_array_size(views) <= 1)
			return fail("Cannot remove the last view");
		json_array_remove(views, (size_t) vi);
		// Clear viewTarget references to removed view
		size_t i, ci; json_t* vJ; json_t* cJ;
		json_array_foreach(views, i, vJ) {
			json_t* comps = json_object_get(vJ, "components");
			if (comps && json_is_array(comps)) {
				json_array_foreach(comps, ci, cJ) {
					if (getStr(cJ, "viewTarget") == name)
						json_object_set_new(cJ, "viewTarget", json_string(""));
				}
			}
		}
		return finish(json_boolean(true));
	}
	if (op == "addAsset" || op == "asset.add") {
		json_t* assets = json_object_get(design, "assets");
		if (!assets || !json_is_array(assets)) {
			assets = json_array();
			json_object_set_new(design, "assets", assets);
		}
		if (json_array_size(assets) >= (size_t) kMaxAssets)
			return fail("Too many assets (max 32)");
		std::string id = argStr("id");
		if (id.empty()) {
			for (int i = 1; i < 10000; i++) {
				std::string candidate = "asset" + std::to_string(i);
				if (!findAsset(design, candidate)) {
					id = candidate;
					break;
				}
			}
		}
		if (id.empty() || !isValidAssetId(id))
			return fail("Invalid asset id");
		if (findAsset(design, id))
			return fail("Duplicate asset id: " + id);
		json_t* dataJ = args ? json_object_get(args, "data") : NULL;
		if (!dataJ || !json_is_string(dataJ))
			return fail("addAsset requires base64 data");
		json_t* a = json_object();
		json_object_set_new(a, "id", json_string(id.c_str()));
		json_object_set_new(a, "name", json_string(argStr("name", "image.png").c_str()));
		json_object_set_new(a, "format", json_string(argStr("format", "png").c_str()));
		double w = 1.0, h = 1.0;
		bool has = false;
		double v = argNum("width", &has);
		if (has) w = v;
		v = argNum("height", &has);
		if (has) h = v;
		json_object_set_new(a, "width", json_real(w));
		json_object_set_new(a, "height", json_real(h));
		json_object_set_new(a, "data", json_incref(dataJ));
		json_array_append_new(assets, a);
		json_t* result = json_object();
		json_object_set_new(result, "asset", json_incref(a));
		return finish(result);
	}
	if (op == "removeAsset" || op == "asset.remove") {
		std::string id = argStr("id");
		if (id.empty())
			id = argStr("asset");
		json_t* assets = json_object_get(design, "assets");
		if (!assets || !json_is_array(assets))
			return fail("No assets");
		int ai = -1;
		size_t i;
		json_t* a;
		json_array_foreach(assets, i, a) {
			if (json_is_object(a) && getStr(a, "id") == id) {
				ai = (int) i;
				break;
			}
		}
		if (ai < 0)
			return fail("Asset not found: " + id);
		// Reject if referenced by a component.
		json_t* views = json_object_get(design, "views");
		if (views && json_is_array(views)) {
			size_t vi, ci;
			json_t* v;
			json_t* c;
			json_array_foreach(views, vi, v) {
				json_t* comps = json_is_object(v) ? json_object_get(v, "components") : NULL;
				if (!comps || !json_is_array(comps))
					continue;
				json_array_foreach(comps, ci, c) {
					if (json_is_object(c) && getStr(c, "asset") == id)
						return fail("Asset is still used by component " + getStr(c, "name"));
				}
			}
		}
		json_array_remove(assets, (size_t) ai);
		return finish(json_boolean(true));
	}
	if (op == "moveLayer" || op == "reorderComponent" || op == "component.moveLayer") {
		std::string name = argStr("name");
		int vi = -1, ci = -1;
		json_t* comp = findComponent(design, name, &vi, &ci);
		if (!comp)
			return fail("Component not found: " + name);
		json_t* views = json_object_get(design, "views");
		json_t* srcView = json_array_get(views, (size_t) vi);
		std::string srcViewName = getStr(srcView, "name");
		std::string targetViewName = argStr("view", srcViewName.c_str());
		json_t* targetView = findView(design, targetViewName);
		if (!targetView)
			return fail("View not found: " + targetViewName);
		json_t* srcComps = json_object_get(srcView, "components");
		json_t* dstComps = json_object_get(targetView, "components");
		if (!dstComps || !json_is_array(dstComps)) {
			dstComps = json_array();
			json_object_set_new(targetView, "components", dstComps);
		}
		bool hasIndex = false;
		double idxVal = argNum("index", &hasIndex);
		json_incref(comp);
		json_array_remove(srcComps, (size_t) ci);
		size_t dstSize = json_array_size(dstComps);
		size_t insertAt = dstSize;
		if (hasIndex && std::isfinite(idxVal)) {
			long long iv = (long long) std::llround(idxVal);
			if (iv < 0) iv = 0;
			if ((size_t) iv < dstSize) insertAt = (size_t) iv;
		}
		json_array_insert_new(dstComps, insertAt, comp);
		json_t* result = json_object();
		json_object_set_new(result, "component", json_incref(comp));
		json_object_set_new(result, "view", json_string(targetViewName.c_str()));
		json_object_set_new(result, "index", json_integer((json_int_t) insertAt));
		return finish(result);
	}
	if (op == "moveComponent" || op == "component.moveToView") {
		std::string name = argStr("name");
		std::string viewName = argStr("view");
		if (viewName.empty())
			return fail("moveComponent requires view");
		int vi = -1, ci = -1;
		json_t* comp = findComponent(design, name, &vi, &ci);
		if (!comp)
			return fail("Component not found: " + name);
		json_t* views = json_object_get(design, "views");
		json_t* srcView = json_array_get(views, (size_t) vi);
		if (getStr(srcView, "name") == viewName) {
			json_t* result = json_object();
			json_object_set_new(result, "component", json_incref(comp));
			json_object_set_new(result, "view", json_string(viewName.c_str()));
			return finish(result);
		}
		json_t* targetView = findView(design, viewName);
		if (!targetView)
			return fail("View not found: " + viewName);
		json_t* dstComps = json_object_get(targetView, "components");
		if (!dstComps || !json_is_array(dstComps)) {
			dstComps = json_array();
			json_object_set_new(targetView, "components", dstComps);
		}
		json_t* srcComps = json_object_get(srcView, "components");
		json_incref(comp);
		json_array_remove(srcComps, (size_t) ci);
		json_array_append_new(dstComps, comp);
		json_t* result = json_object();
		json_object_set_new(result, "component", json_incref(comp));
		json_object_set_new(result, "view", json_string(viewName.c_str()));
		return finish(result);
	}
	if (op == "duplicateComponent" || op == "component.duplicate") {
		std::string name = argStr("name");
		int vi = -1, ci = -1;
		json_t* comp = findComponent(design, name, &vi, &ci);
		if (!comp)
			return fail("Component not found: " + name);
		json_t* copy = json_deep_copy(comp);
		std::string newName = argStr("newName");
		if (newName.empty()) {
			newName = uniqueDerivedName(design, name, getStr(comp, "kind", "comp"));
		}
		else if (newName.size() > 64 || hasControlChar(newName)) {
			json_decref(copy);
			return fail("Component name must be 1..64 characters");
		}
		else if (findComponent(design, newName)) {
			json_decref(copy);
			return fail("Duplicate component name: " + newName);
		}
		json_object_set_new(copy, "name", json_string(newName.c_str()));
		bool has = false;
		double v = argNum("x", &has);
		if (has)
			json_object_set_new(copy, "x", json_real(v));
		else
			json_object_set_new(copy, "x", json_real(getNum(comp, "x", 0.0) + 10.0));
		v = argNum("y", &has);
		if (has)
			json_object_set_new(copy, "y", json_real(v));
		else
			json_object_set_new(copy, "y", json_real(getNum(comp, "y", 0.0) + 10.0));
		json_t* views = json_object_get(design, "views");
		std::string srcViewName = getStr(json_array_get(views, (size_t) vi), "name");
		std::string viewName = argStr("view", srcViewName.c_str());
		json_t* targetView = findView(design, viewName);
		if (!targetView) {
			json_decref(copy);
			return fail("View not found: " + viewName);
		}
		json_t* dstComps = json_object_get(targetView, "components");
		if (!dstComps || !json_is_array(dstComps)) {
			dstComps = json_array();
			json_object_set_new(targetView, "components", dstComps);
		}
		json_array_append_new(dstComps, copy);
		json_t* result = json_object();
		json_object_set_new(result, "component", json_incref(copy));
		json_object_set_new(result, "view", json_string(viewName.c_str()));
		return finish(result);
	}
	if (op == "duplicateView" || op == "view.duplicate") {
		std::string name = argStr("name");
		json_t* views = json_object_get(design, "views");
		if (!views || !json_is_array(views))
			return fail("Design has no views");
		size_t vi;
		json_t* v;
		json_t* src = NULL;
		json_array_foreach(views, vi, v) {
			if (json_is_object(v) && getStr(v, "name") == name) {
				src = v;
				break;
			}
		}
		if (!src)
			return fail("View not found: " + name);
		if (json_array_size(views) >= (size_t) kMaxViews)
			return fail("Too many views (max 16)");
		json_t* copy = json_deep_copy(src);
		std::string newName = argStr("newName");
		if (newName.empty())
			newName = uniqueViewName(design, name + " copy");
		if (newName.size() > 64 || hasControlChar(newName)) {
			json_decref(copy);
			return fail("View name must be 1..64 characters");
		}
		if (findView(design, newName)) {
			json_decref(copy);
			return fail("Duplicate view name: " + newName);
		}
		json_object_set_new(copy, "name", json_string(newName.c_str()));
		json_t* comps = json_object_get(copy, "components");
		if (comps && json_is_array(comps)) {
			std::set<std::string> used;
			json_t* allViews = json_object_get(design, "views");
			if (allViews && json_is_array(allViews)) {
				size_t avi, aci;
				json_t* av;
				json_t* ac;
				json_array_foreach(allViews, avi, av) {
					json_t* acs = json_is_object(av) ? json_object_get(av, "components") : NULL;
					if (!acs || !json_is_array(acs))
						continue;
					json_array_foreach(acs, aci, ac) {
						if (json_is_object(ac))
							used.insert(getStr(ac, "name"));
					}
				}
			}
			size_t ci;
			json_t* c;
			json_array_foreach(comps, ci, c) {
				if (!json_is_object(c))
					continue;
				std::string base = getStr(c, "name");
				if (base.size() > 48)
					base.resize(48);
				if (base.empty())
					base = "comp";
				std::string cn = base + "_copy";
				for (int i = 2; used.count(cn) && i < 10000; i++)
					cn = base + "_copy" + std::to_string(i);
				if (cn.size() > 64)
					cn.resize(64);
				used.insert(cn);
				json_object_set_new(c, "name", json_string(cn.c_str()));
			}
		}
		json_array_append_new(views, copy);
		json_t* result = json_object();
		json_object_set_new(result, "view", json_incref(copy));
		return finish(result);
	}
	if (op == "moveView" || op == "view.move") {
		std::string name = argStr("name");
		json_t* views = json_object_get(design, "views");
		if (!views || !json_is_array(views))
			return fail("Design has no views");
		int vi = -1;
		size_t i;
		json_t* v;
		json_array_foreach(views, i, v) {
			if (json_is_object(v) && getStr(v, "name") == name) {
				vi = (int) i;
				break;
			}
		}
		if (vi < 0)
			return fail("View not found: " + name);
		bool has = false;
		double idxVal = argNum("index", &has);
		if (!has)
			return fail("moveView requires index");
		json_t* viewJ = json_array_get(views, (size_t) vi);
		json_incref(viewJ);
		json_array_remove(views, (size_t) vi);
		size_t dstSize = json_array_size(views);
		long long iv = (long long) std::llround(idxVal);
		size_t insertAt = dstSize;
		if (iv < 0) iv = 0;
		if ((size_t) iv < dstSize) insertAt = (size_t) iv;
		json_array_insert_new(views, insertAt, viewJ);
		json_t* result = json_object();
		json_object_set_new(result, "view", json_incref(viewJ));
		json_object_set_new(result, "index", json_integer((json_int_t) insertAt));
		return finish(result);
	}
	if (op == "update" || op == "panel.update") {
		const char* strs[] = {"title", "background", "accent"};
		for (const char* key : strs) {
			if (args && json_is_string(json_object_get(args, key)))
				json_object_set_new(design, key, json_incref(json_object_get(args, key)));
		}
		bool has = false;
		double val = argNum("hp", &has);
		if (has)
			json_object_set_new(design, "hp", json_integer((json_int_t) std::lround(val)));
		val = argNum("canvasWidth", &has);
		if (has)
			json_object_set_new(design, "canvasWidth", json_real(val));
		val = argNum("canvasHeight", &has);
		if (has)
			json_object_set_new(design, "canvasHeight", json_real(val));
		json_t* result = (resultOut && wantResult) ? json_deep_copy(design) : NULL;
		return finish(result);
	}
	return fail("Unknown design operation: " + op);
}


bool applyOperation(json_t* design, bool presentation, int hpFallback, const std::string& op, json_t* args,
                    json_t** resultOut, std::string* error, bool validateAfter) {
	if (resultOut)
		*resultOut = NULL;
	bool wantResult = resultOut != NULL;
	return applyOperationInternal(design, presentation, hpFallback, op, args, resultOut, validateAfter, true, wantResult, error);
}


bool applyOperations(json_t* design, bool presentation, int hpFallback,
                     const std::vector<std::pair<std::string, json_t*>>& ops,
                     std::vector<json_t*>* resultsOut, std::string* error, bool validateAfter) {
	if (resultsOut)
		resultsOut->clear();
	if (!design || !json_is_object(design)) {
		if (error)
			*error = "Design is not available";
		return false;
	}
	// One backup snapshot for the whole batch.
	JsonHolder backup(cloneJson(design));
	auto rollback = [&]() {
		if (!backup.get())
			return;
		json_object_clear(design);
		const char* key;
		json_t* value;
		json_object_foreach(backup.get(), key, value)
			json_object_set(design, key, value);
	};
	auto discardResults = [&]() {
		if (!resultsOut)
			return;
		for (json_t* r : *resultsOut) {
			if (r)
				json_decref(r);
		}
		resultsOut->clear();
	};
	std::string err;
	for (const auto& op : ops) {
		json_t* res = NULL;
		bool wantResult = resultsOut != NULL;
		if (!applyOperationInternal(design, presentation, hpFallback, op.first, op.second,
		                            wantResult ? &res : NULL, false, false, wantResult, &err)) {
			rollback();
			if (res)
				json_decref(res);
			discardResults();
			if (error)
				*error = err.empty() ? "Invalid design operation" : err;
			return false;
		}
		if (resultsOut)
			resultsOut->push_back(res);
	}
	if (validateAfter) {
		std::string verr;
		if (!validate(design, presentation, hpFallback, &verr)) {
			rollback();
			discardResults();
			if (error)
				*error = verr.empty() ? "Invalid panel design" : verr;
			return false;
		}
	}
	return true;
}


} // namespace paneldesign
} // namespace app
} // namespace rack
