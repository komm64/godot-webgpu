/**************************************************************************/
/*  test_shader_baker_dependencies.cpp                                    */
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

#include "tests/test_macros.h"

TEST_FORCE_LINK(test_shader_baker_dependencies)

#if defined(TOOLS_ENABLED) && defined(RD_ENABLED)

#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "editor/export/shader_baker_dependencies.h"
#include "tests/test_utils.h"

namespace TestShaderBakerDependencies {

TEST_CASE("[ShaderBaker] Incremental add, replace and delete match a clean manifest") {
	ShaderBakerDependencies cache;
	const String shared = "material/group/shared.webgpu.cache";
	const String obsolete = "material/group/old.webgpu.cache";
	const String replacement = "material/group/new.webgpu.cache";
	const String unchanged = "material/group/unchanged.webgpu.cache";
	const String embedded = "renderer/group/embedded.webgpu.cache";
	auto exists = [](const String &) { return true; };

	// Export 1: two owners, with a shared group encountered first in the one later deleted.
	CHECK(cache.record(embedded));
	cache.begin_file();
	CHECK(cache.record(shared));
	CHECK(cache.record(obsolete));
	const String first = cache.end_file("a");
	cache.begin_file();
	CHECK_FALSE(cache.record(shared));
	CHECK(cache.record(unchanged));
	const String second = cache.end_file("b").uri_encode().uri_decode();
	CHECK(cache.get_live().size() == 4);

	// Export 2: replace the first material and reuse the untouched owner.
	cache.clear();
	CHECK(cache.record(embedded));
	CHECK_FALSE(cache.can_reuse(first, "changed", "webgpu", exists));
	REQUIRE(cache.can_reuse(second, "b", "webgpu", exists));
	cache.reuse(second);
	cache.begin_file();
	CHECK(cache.record(shared));
	CHECK(cache.record(replacement));
	int packed = 0;
	cache.pack_reused([&](const String &p_path) {
		CHECK(p_path == unchanged);
		packed++;
		return true;
	});
	CHECK(packed == 1);
	CHECK(cache.get_live().size() == 4);
	CHECK_FALSE(cache.get_live().has(obsolete));
	CHECK(cache.get_live().has(replacement));

	// Export 3: the first material was deleted. Only the unaffected row is replayed.
	cache.clear();
	CHECK(cache.record(embedded));
	cache.reuse(second);
	cache.pack_reused(exists);
	ShaderBakerDependencies clean;
	CHECK(clean.record(embedded));
	clean.begin_file();
	CHECK(clean.record(shared));
	CHECK(clean.record(unchanged));
	CHECK(cache.get_live().size() == clean.get_live().size());
	for (const String &path : clean.get_live()) {
		CHECK(cache.get_live().has(path));
	}
}

TEST_CASE("[ShaderBaker] Empty rows are hits; legacy, incomplete and missing groups are misses") {
	ShaderBakerDependencies cache;
	auto exists = [](const String &) { return true; };
	cache.begin_file();
	const String empty = cache.end_file("source");
	CHECK(cache.can_reuse(empty, "source", "webgpu", exists));
	CHECK_FALSE(cache.can_reuse("", "source", "webgpu", exists));
	CHECK_FALSE(cache.can_reuse("source\n1", "source", "webgpu", exists));
	CHECK_FALSE(cache.can_reuse("source\n1\n../old.webgpu.cache", "source", "webgpu", exists));
	CHECK(cache.record("shader/group/key.webgpu.cache"));
	const String row = cache.end_file("source");
	CHECK_FALSE(cache.can_reuse(row, "source", "vulkan", exists));
	CHECK_FALSE(cache.can_reuse(row, "source", "webgpu", [](const String &) { return false; }));
}

TEST_CASE("[ShaderBaker] A nested shader include edit invalidates the owner even when its source is unchanged") {
	const String shader = TestUtils::get_temp_path("baker.gdshader");
	const String nested = TestUtils::get_temp_path("baker_nested.gdshaderinc");
	const String leaf = TestUtils::get_temp_path("baker_leaf.gdshaderinc");
	auto write = [](const String &p_path, const String &p_text) {
		Ref<FileAccess> file = FileAccess::open(p_path, FileAccess::WRITE);
		REQUIRE(file.is_valid());
		file->store_string(p_text);
	};
	write(shader, "shader_type canvas_item;\n#include \"baker_nested.gdshaderinc\"\nvoid fragment() { COLOR = vec4(tint); }\n");
	write(nested, "#include \"baker_leaf.gdshaderinc\"\n");
	write(leaf, "const float tint = 0.25;\n");

	ShaderBakerDependencies cache;
	auto exists = [](const String &) { return true; };
	auto fingerprint = [&]() { return ShaderBakerDependencies::shader_fingerprint(shader); };
	const String initial = fingerprint();
	REQUIRE_FALSE(initial.is_empty());
	cache.begin_file();
	cache.record("shader/old.webgpu.cache");
	const String row = cache.end_file(initial);
	REQUIRE(cache.can_reuse(row, fingerprint(), "webgpu", exists));

	// A same-size change to the leaf alone must not replay the old group.
	write(leaf, "const float tint = 0.50;\n");
	const String changed = fingerprint();
	REQUIRE_FALSE(changed.is_empty());
	CHECK_FALSE(cache.can_reuse(row, changed, "webgpu", exists));
	cache.clear();
	cache.begin_file();
	cache.record("shader/new.webgpu.cache");
	const String updated_row = cache.end_file(changed);
	CHECK(cache.can_reuse(updated_row, fingerprint(), "webgpu", exists));
	CHECK_FALSE(cache.get_live().has("shader/old.webgpu.cache"));

	REQUIRE(DirAccess::remove_absolute(leaf) == OK);
	CHECK(fingerprint().is_empty());
	CHECK_FALSE(cache.can_reuse(updated_row, fingerprint(), "webgpu", exists));
	CHECK(cache.end_file(fingerprint()).is_empty());
	CHECK(DirAccess::remove_absolute(nested) == OK);
	CHECK(DirAccess::remove_absolute(shader) == OK);
}

} // namespace TestShaderBakerDependencies

#endif // TOOLS_ENABLED && RD_ENABLED
