#pragma once
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>


namespace rack {
namespace app {
namespace panelassets {


static inline const char* base64Chars() {
	return "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
}


static inline std::string base64Encode(const uint8_t* data, size_t len) {
	std::string out;
	out.reserve(((len + 2) / 3) * 4);
	for (size_t i = 0; i < len; i += 3) {
		uint32_t v = (uint32_t) data[i] << 16;
		if (i + 1 < len)
			v |= (uint32_t) data[i + 1] << 8;
		if (i + 2 < len)
			v |= (uint32_t) data[i + 2];
		out.push_back(base64Chars()[(v >> 18) & 63]);
		out.push_back(base64Chars()[(v >> 12) & 63]);
		out.push_back(i + 1 < len ? base64Chars()[(v >> 6) & 63] : '=');
		out.push_back(i + 2 < len ? base64Chars()[v & 63] : '=');
	}
	return out;
}


static inline int base64Value(unsigned char c) {
	if (c >= 'A' && c <= 'Z')
		return c - 'A';
	if (c >= 'a' && c <= 'z')
		return c - 'a' + 26;
	if (c >= '0' && c <= '9')
		return c - '0' + 52;
	if (c == '+')
		return 62;
	if (c == '/')
		return 63;
	return -1;
}


static inline bool base64Decode(const std::string& text, std::vector<uint8_t>& out) {
	out.clear();
	uint32_t acc = 0;
	int bits = 0;
	for (unsigned char c : text) {
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
			continue;
		if (c == '=') {
			if (bits != 2 && bits != 4)
				return false;
			bits = 0;
			continue;
		}
		int v = base64Value(c);
		if (v < 0)
			return false;
		acc = (acc << 6) | (uint32_t) v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out.push_back((uint8_t) ((acc >> bits) & 0xff));
		}
	}
	return true;
}


static inline bool base64LooksValid(const std::string& text, size_t maxDecodedLen) {
	size_t nonPad = 0;
	size_t pad = 0;
	for (unsigned char c : text) {
		if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
			continue;
		if (c == '=') {
			pad++;
			continue;
		}
		if (pad || base64Value(c) < 0)
			return false;
		nonPad++;
	}
	if (nonPad == 0 || pad > 2)
		return false;
	size_t decoded = (nonPad * 3) / 4;
	return decoded <= maxDecodedLen;
}


static inline uint32_t readU32BE(const uint8_t* p) {
	return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | (uint32_t) p[3];
}
static inline uint32_t readU32LE(const uint8_t* p) {
	return (uint32_t) p[0] | ((uint32_t) p[1] << 8) | ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}
static inline uint16_t readU16LE(const uint8_t* p) {
	return (uint16_t) ((uint16_t) p[0] | ((uint16_t) p[1] << 8));
}


/** Returns image format and dimensions for PNG/JPEG/BMP/GIF. */
static inline bool imageInfo(const std::vector<uint8_t>& data, std::string* formatOut, int* widthOut, int* heightOut) {
	const uint8_t* d = data.data();
	size_t n = data.size();
	if (n >= 24 && d[0] == 0x89 && d[1] == 'P' && d[2] == 'N' && d[3] == 'G') {
		uint32_t w = readU32BE(d + 16);
		uint32_t h = readU32BE(d + 20);
		if (formatOut) *formatOut = "png";
		if (widthOut) *widthOut = (int) w;
		if (heightOut) *heightOut = (int) h;
		return true;
	}
	if (n >= 10 && d[0] == 0xFF && d[1] == 0xD8) {
		size_t i = 2;
		while (i + 3 < n) {
			if (d[i] != 0xFF) {
				i++;
				continue;
			}
			uint8_t marker = d[i + 1];
			i += 2;
			if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7))
				continue;
			if (marker == 0xD9 || marker == 0xDA)
				break;
			if (i + 1 >= n)
				break;
			uint16_t segLen = (uint16_t) (((uint16_t) d[i] << 8) | d[i + 1]);
			if (segLen < 2 || i + segLen > n)
				break;
			if ((marker >= 0xC0 && marker <= 0xC3) || (marker >= 0xC5 && marker <= 0xC7) ||
			    (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF)) {
				if (segLen >= 7) {
					uint32_t h = ((uint32_t) d[i + 3] << 8) | d[i + 4];
					uint32_t w = ((uint32_t) d[i + 5] << 8) | d[i + 6];
					if (formatOut) *formatOut = "jpg";
					if (widthOut) *widthOut = (int) w;
					if (heightOut) *heightOut = (int) h;
					return true;
				}
			}
			i += segLen;
		}
		return false;
	}
	if (n >= 26 && d[0] == 'B' && d[1] == 'M') {
		int32_t w = (int32_t) readU32LE(d + 18);
		int32_t h = (int32_t) readU32LE(d + 22);
		if (h < 0) h = -h;
		if (formatOut) *formatOut = "bmp";
		if (widthOut) *widthOut = w;
		if (heightOut) *heightOut = h;
		return w > 0 && h > 0;
	}
	if (n >= 10 && d[0] == 'G' && d[1] == 'I' && d[2] == 'F') {
		uint16_t w = readU16LE(d + 6);
		uint16_t h = readU16LE(d + 8);
		if (formatOut) *formatOut = "gif";
		if (widthOut) *widthOut = w;
		if (heightOut) *heightOut = h;
		return w > 0 && h > 0;
	}
	return false;
}


static inline std::string sanitizeAssetId(const std::string& raw, int fallbackIndex) {
	std::string out;
	for (unsigned char c : raw) {
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')
			out.push_back((char) c);
		if (out.size() >= 40)
			break;
	}
	if (out.empty())
		out = "asset" + std::to_string(fallbackIndex);
	return out;
}


} // namespace panelassets
} // namespace app
} // namespace rack
