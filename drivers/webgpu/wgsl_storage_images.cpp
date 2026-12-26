/**************************************************************************/
/*  wgsl_storage_images.cpp                                               */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "wgsl_storage_images.h"

#include <string_view>
#include <vector>

namespace {
using std::string;
using std::string_view;
using std::to_string;

struct Format {
	string_view name;
	char channel;
	unsigned bytes;
};

#define STORAGE_FORMAT(m_enum, m_name, m_channel, m_bytes) { m_name, m_channel, m_bytes }
constexpr Format formats[] = {
	WEBGPU_WGSL_STORAGE_FORMATS(STORAGE_FORMAT)
};
#undef STORAGE_FORMAT

struct Image {
	string name;
	const Format &format;
	bool load = false;
	bool store = false;

	string conversion(bool p_store) const {
		const string_view f = format.name;
		const string type = string("vec4") + format.channel;
		const string channels = "xyzw";
		const unsigned count = f.substr(0, 5) == "rgb10" ? 4 : unsigned(f.find_first_of("813"));
		const string suffix = string(".") + channels.substr(0, count);
		if (f.find("32") != string_view::npos) {
			const string width = count == 1 ? "u32" : "vec" + to_string(count) + "u";
			if (p_store) {
				return "bitcast<" + width + ">(gdValue" + suffix + ")";
			}
			return "bitcast<" + type + ">(" + (count == 4 ? string("gdBits") : "vec4u(gdBits, " + string(count == 1 ? "0u, " : "") + "0u, " + (format.channel == 'f' ? "0x3f800000u" : "1u") + ")") + ")";
		}
		if (f == "rg11b10ufloat") {
			if (p_store) {
				return "((pack2x16float(max(gdValue.xy, vec2f(0))) >> 4u) & 2047u) | "
					   "(((pack2x16float(max(gdValue.xy, vec2f(0))) >> 20u) & 2047u) << 11u) | "
					   "((pack2x16float(vec2f(max(gdValue.z, 0.0), 0.0)) >> 5u) << 22u)";
			}
			return "vec4f(unpack2x16float(((gdBits & 2047u) << 4u) | (((gdBits >> 11u) & 2047u) << 20u)), unpack2x16float((gdBits >> 22u) << 5u).x, 1.0)";
		}
		if (f.find("16float") != string_view::npos) {
			if (p_store) {
				return count == 4 ? "vec2u(pack2x16float(gdValue.xy), pack2x16float(gdValue.zw))" : "pack2x16float(gdValue.xy)";
			}
			if (count == 4) {
				return "vec4f(unpack2x16float(gdBits.x), unpack2x16float(gdBits.y))";
			}
			return count == 2 ? "vec4f(unpack2x16float(gdBits), 0.0, 1.0)" : "vec4f(unpack2x16float(gdBits).x, 0.0, 0.0, 1.0)";
		}
		if (f.find("8unorm") != string_view::npos || f.find("8snorm") != string_view::npos) {
			const string pack = f.find("snorm") != string_view::npos ? "pack4x8snorm" : "pack4x8unorm";
			const string swizzle = f == "bgra8unorm" ? ".bgra" : "";
			if (p_store) {
				return pack + "(gdValue" + swizzle + ")";
			}
			const string value = "un" + pack + "(gdBits)" + swizzle;
			return count == 4 ? value : "vec4f(" + value + suffix + (count == 1 ? ", 0.0" : "") + ", 0.0, 1.0)";
		}

		// Integer channels and RGB10A2. Pack each word independently.
		string result = p_store ? (format.bytes == 8 ? "vec2u(" : "") : type + "(";
		unsigned offset = 0;
		for (unsigned i = 0; i < count; i++) {
			const unsigned bits = f.substr(0, 5) == "rgb10" ? (i == 3 ? 2 : 10) : format.bytes * 8 / count;
			const string mask = to_string((1u << bits) - 1) + "u";
			const string shift = to_string(offset % 32) + "u";
			if (i) {
				result += p_store && offset % 32 ? " | " : ", ";
			}
			if (p_store) {
				string v = string("gdValue.") + channels[i];
				if (format.channel == 'i') {
					const int limit = 1 << (bits - 1);
					v = "(u32(clamp(" + v + ", -" + to_string(limit) + ", " + to_string(limit - 1) + ")) & " + mask + ")";
				} else if (format.channel == 'f') {
					v = "u32(floor(clamp(" + v + ", 0.0, 1.0) * f32(" + mask + ") + 0.5))";
				} else {
					v = "min(" + v + ", " + mask + ")";
				}
				result += "(" + v + " << " + shift + ")";
			} else {
				const string word = format.bytes == 8 ? (offset < 32 ? "gdBits.x" : "gdBits.y") : "gdBits";
				const string v = "extractBits(" + (format.channel == 'i' ? "i32(" + word + ")" : word) + ", " + shift + ", " + to_string(bits) + "u)";
				result += format.channel == 'f' ? "f32(" + v + ") / f32(" + mask + ")" : v;
			}
			offset += bits;
		}
		if (!p_store && count < 4) {
			result += count == 1 ? ", 0, 0, 1" : ", 0, 1";
		}
		return result + (!p_store || format.bytes == 8 ? ")" : "");
	}

	string helper(bool p_store) const {
		const string type = string("vec4") + format.channel;
		string code = "fn " + string(p_store ? "gdStore_" : "gdLoad_") + name + "(gdCoord: vec3u" + (p_store ? ", gdValue: " + type + ")" : ") -> " + type) + " {\n";
		code += "  let gdSize = " + name + ".size;\n  if (any(gdCoord >= gdSize.xyz)) { return" + (p_store ? string() : " " + type + "(0)") + "; }\n";
		code += "  let gdIndex = (gdCoord.z * gdSize.y + gdCoord.y) * gdSize.w + gdCoord.x;\n";
		const unsigned bytes = format.bytes;
		// The first 16 bytes hold size. Copies begin at WEBGPU_BUFFER_IMAGE_TEXEL_OFFSET.
		string index = to_string((512 - 16) / (bytes < 4 ? 4 : bytes)) + "u + gdIndex";
		if (bytes < 4) {
			const string per_word = to_string(4 / bytes) + "u";
			index += " / " + per_word;
			code += "  let gdShift = (gdIndex % " + per_word + ") * " + to_string(bytes * 8) + "u;\n";
		}
		const string slot = name + ".texels[" + index + "]";
		const string mask = bytes == 1 ? "255u" : "65535u";
		if (p_store) {
			code += "  let gdBits = " + conversion(true) + ";\n";
			if (bytes < 4) {
				code += "  atomicAnd(&" + slot + ", ~(" + mask + " << gdShift));\n  atomicOr(&" + slot + ", (gdBits & " + mask + ") << gdShift);\n";
			} else {
				code += "  " + slot + " = gdBits;\n";
			}
		} else {
			code += "  let gdBits = " + (bytes < 4 ? "(atomicLoad(&" + slot + ") >> gdShift) & " + mask : slot) + ";\n  return " + conversion(false) + ";\n";
		}
		return code + "}\n";
	}
};

// Keep source spans so that edits inside another call's arguments compose.
struct Token {
	size_t begin;
	string_view text;
	string replacement;
	size_t skip = 0;
};

std::vector<Token> tokenize(string_view p_code) {
	std::vector<Token> tokens;
	constexpr string_view identifiers = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
	size_t i = 0;
	while ((i = p_code.find_first_not_of(" \t\r\n", i)) != string_view::npos) {
		if (p_code.substr(i, 2) == "//") {
			i = p_code.find('\n', i);
			continue;
		}
		if (p_code.substr(i, 2) == "/*") {
			i += 2;
			for (int depth = 1; depth && i < p_code.size();) {
				if (p_code.substr(i, 2) == "/*") {
					depth++;
					i += 2;
				} else if (p_code.substr(i, 2) == "*/") {
					depth--;
					i += 2;
				} else {
					i++;
				}
			}
			continue;
		}
		size_t begin = i++;
		if (identifiers.find(p_code[begin]) != string_view::npos) {
			while (i < p_code.size() && identifiers.find(p_code[i]) != string_view::npos) {
				i++;
			}
		}
		tokens.push_back({ begin, p_code.substr(begin, i - begin), {} });
	}
	return tokens;
}
} // namespace

bool webgpu_wgsl_storage_texture_to_buffer(std::string &r_wgsl, uint32_t p_group, uint32_t p_binding, std::string &r_error) {
	r_error.clear();
	auto tokens = tokenize(r_wgsl);
	const size_t n = tokens.size();
	auto at = [&](size_t i) { return i < n ? tokens[i].text : string_view(); };
	const string group = to_string(p_group);
	const string binding = to_string(p_binding);
	size_t d = 0;
	for (; d < n; d++) {
		if (at(d) == "@" && at(d + 1) == "group" && at(d + 2) == "(" && at(d + 3) == group && at(d + 4) == ")" &&
				at(d + 5) == "@" && at(d + 6) == "binding" && at(d + 7) == "(" && at(d + 8) == binding && at(d + 9) == ")") {
			break;
		}
	}
	if (d == n) {
		return true;
	}
	d += 10;
	const string_view dim = at(d + 3).substr(0, 16) == "texture_storage_" ? at(d + 3).substr(16) : string_view();
	const bool array = dim == "2d_array";
	if (at(d) != "var" || at(d + 2) != ":" || (!array && dim != "1d" && dim != "2d" && dim != "3d") ||
			at(d + 4) != "<" || at(d + 6) != "," || (at(d + 7) != "write" && at(d + 7) != "read" && at(d + 7) != "read_write") || at(d + 8) != ">" || at(d + 9) != ";") {
		r_error = "Unsupported storage declaration at group " + group + " binding " + binding;
		return false;
	}
	const Format *format = nullptr;
	for (const Format &candidate : formats) {
		if (candidate.name == at(d + 5)) {
			format = &candidate;
			break;
		}
	}
	if (!format) {
		r_error = "Unknown storage format " + string(at(d + 5));
		return false;
	}
	Image image{ string(at(d + 1)), *format };
	const string &name = image.name;
	// Texel coordinates become a vec3u whatever the dimension.
	const string size_swizzle = dim == "1d" ? "x" : (dim == "3d" ? "xyz" : "xy");
	const string coord_begin = dim == "1d" ? "u32(" : (dim == "3d" ? "" : "vec2u(");
	const string coord_end = dim == "1d" ? "), 0u, 0u)" : (dim == "3d" ? ")" : "), 0u)");
	for (size_t i = 0; i < n; i++) {
		if (i == d + 1 || at(i) != name) {
			continue;
		}
		const string_view op = at(i - 2);
		const bool store = op == "textureStore";
		const bool layers = op == "textureNumLayers";
		const bool size = layers || op == "textureDimensions";
		if (i < 2 || at(i - 1) != "(" || (!size && !store && op != "textureLoad") || (layers && !array)) {
			r_error = "Unsupported use of storage image " + name;
			return false;
		}
		// Record the comma or closing parenthesis after each argument.
		std::vector<size_t> ends;
		int depth = 0;
		for (size_t j = i; j < n; j++) {
			if (!depth && (at(j) == "," || at(j) == ")")) {
				if (!ends.empty() && ends.back() + 1 == j) {
					break;
				}
				ends.push_back(j);
				if (at(j) == ")") {
					break;
				}
			} else if (at(j) == "(" || at(j) == "[") {
				depth++;
			} else if (at(j) == ")" || at(j) == "]") {
				depth--;
			}
		}
		if (ends.size() != (size ? 1u : 2u + array + store) || ends[0] != i + 1 || at(ends.back()) != ")") {
			r_error = "Invalid arguments to " + string(op) + " on " + name;
			return false;
		}
		Token &call = tokens[i - 2];
		call.skip = 3;
		if (size) {
			call.replacement = name + ".size." + (layers ? "z" : size_swizzle);
			continue;
		}
		image.load |= !store;
		image.store |= store;
		call.replacement = string(store ? "gdStore_" : "gdLoad_") + name + "(vec3u(" + coord_begin;
		const string tail = store ? ", " : ")";
		if (array) {
			tokens[ends[1]].replacement = "), u32(";
			tokens[ends[2]].replacement = "))" + tail;
		} else {
			tokens[ends[1]].replacement = coord_end + tail;
		}
	}

	const unsigned bytes = format->bytes;
	const string layout = "gdStorageImage" + to_string(bytes < 4 ? 0 : bytes);
	const string structure = "struct " + layout + " {";
	if (r_wgsl.find(structure) == string::npos) {
		const string element = bytes < 4 ? "atomic<u32>" : (bytes == 4 ? "u32" : (bytes == 8 ? "vec2u" : "vec4u"));
		// Keep module directives before the first declaration.
		tokens[d - 10].replacement = structure + " size: vec4u, texels: array<" + element + "> }\n@";
	}

	string result;
	size_t start = 0;
	tokens[d].replacement = "var<storage, read_write> " + name + " : " + layout + ";";
	tokens[d].skip = 9;
	for (size_t i = 0; i < n; i++) {
		const Token &t = tokens[i];
		if (!t.replacement.empty()) {
			result.append(r_wgsl, start, t.begin - start);
			result += t.replacement;
			i += t.skip;
			start = tokens[i].begin + tokens[i].text.size();
		}
	}
	result.append(r_wgsl, start);
	if (image.load) {
		result += "\n" + image.helper(false);
	}
	if (image.store) {
		result += "\n" + image.helper(true);
	}
	r_wgsl.swap(result);
	return true;
}
