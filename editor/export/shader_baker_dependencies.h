/**************************************************************************/
/*  shader_baker_dependencies.h                                           */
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

#pragma once

#include "core/string/ustring.h"
#include "core/templates/rb_set.h"

// The resource export cache owns the persistent rows. No path is live just because
// it was packed by an earlier export. Shared groups must be recorded for every owner.
class ShaderBakerDependencies {
	RBSet<String> current;
	RBSet<String> reused;
	RBSet<String> live;

public:
	// Empty means the input cannot be tracked reliably, never a reusable hash.
	static String shader_fingerprint(const String &p_path);

	void begin_file() { current.clear(); }

	bool record(const String &p_path) {
		current.insert(p_path);
		if (live.has(p_path)) {
			return false;
		}
		live.insert(p_path);
		return true;
	}

	String end_file(const String &p_fingerprint) const {
		if (p_fingerprint.is_empty()) {
			return String();
		}
		String data = p_fingerprint + "\n" + itos(current.size());
		for (const String &path : current) {
			data += "\n" + path;
		}
		return data;
	}

	template <typename CheckFile>
	static bool can_reuse(const String &p_data, const String &p_fingerprint, const String &p_driver, CheckFile p_exists) {
		const Vector<String> fields = p_data.split("\n");
		if (p_fingerprint.is_empty() || fields.size() < 2 || fields[0] != p_fingerprint || fields[1] != itos(fields.size() - 2)) {
			return false;
		}
		for (int i = 2; i < fields.size(); i++) {
			const String &path = fields[i];
			if (!path.is_relative_path() || path.contains(":") || path.contains("\\") || path.contains("..") ||
					!path.ends_with("." + p_driver + ".cache") || !p_exists(path)) {
				return false;
			}
		}
		return true;
	}

	void reuse(const String &p_data) {
		const Vector<String> fields = p_data.split("\n");
		for (int i = 2; i < fields.size(); i++) {
			reused.insert(fields[i]);
		}
	}

	template <typename PackFile>
	void pack_reused(PackFile p_pack) {
		for (const String &path : reused) {
			if (!live.has(path) && p_pack(path)) {
				live.insert(path);
			}
		}
	}

	const RBSet<String> &get_live() const { return live; }

	void clear() {
		current.clear();
		reused.clear();
		live.clear();
	}
};
