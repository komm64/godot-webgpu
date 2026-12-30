// Mocks around the real ShaderRD methods, which test_placeholders.py pastes in
// below. Only the cache file, the compiler and the worker threads are simulated.
#include <cstdint>
#include <deque>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#define ENABLE_SHADER_CACHE 1
#define SNAME(m_name) m_name

// The tested paths must not hit any engine error, so count them all.
static int engine_errors = 0;
#define ERR_FAIL_COND(m_cond) if (m_cond) { engine_errors++; return; }
#define ERR_FAIL_NULL_V(m_ptr, m_ret) if (!(m_ptr)) { engine_errors++; return m_ret; }
#define ERR_FAIL_INDEX(m_index, m_size) if ((m_index) < 0 || (m_index) >= (m_size)) { engine_errors++; return; }

using String = std::string;
using Mutex = std::recursive_mutex;
using MutexLock = std::lock_guard<Mutex>;
template <typename T>
using LocalVector = std::vector<T>;
static String itos(int64_t p_value) { return std::to_string(p_value); }

template <typename T>
struct Vector {
	struct Write {
		std::deque<T> items; // Unlike std::vector, gives real references to bool.
		T &operator[](int64_t p_index) { return items.at(p_index); }
	} write;
	const T &operator[](int64_t p_index) const { return write.items.at(p_index); }
	int64_t size() const { return write.items.size(); }
	bool is_empty() const { return write.items.empty(); }
	void clear() { write.items.clear(); }
	void resize(int64_t p_size) { write.items.resize(p_size); }
	void resize_initialized(int64_t p_size) { resize(p_size); }
	void push_back(const T &p_item) { write.items.push_back(p_item); }
};

struct RID {
	uint64_t id = 0;
	bool is_valid() const { return id != 0; }
	bool is_null() const { return id == 0; }
	bool operator==(const RID &p_other) const { return id == p_other.id; }
};

enum ShaderState : uint8_t { PLACEHOLDER, COMPILED, CACHED };

static Vector<uint8_t> make_binary(ShaderState p_state) {
	Vector<uint8_t> binary;
	binary.push_back(p_state);
	return binary;
}

struct RenderingDevice {
	struct ShaderStageSPIRVData {};
	std::map<uint64_t, uint8_t> live; // RID to ShaderState.
	uint64_t last_id = 0;
	int bad_frees = 0;
	int bad_reuses = 0;

	static RenderingDevice *get_singleton() {
		static RenderingDevice device;
		return &device;
	}
	RID shader_create_placeholder() {
		live[++last_id] = PLACEHOLDER;
		return RID{ last_id };
	}
	RID shader_create_from_bytecode_with_samplers(const Vector<uint8_t> &p_binary, RID p_placeholder, const Vector<int> &) {
		if (p_binary.is_empty()) {
			engine_errors++;
			return RID();
		}
		RID rid = p_placeholder.is_null() ? shader_create_placeholder() : p_placeholder;
		auto it = live.find(rid.id);
		if (it == live.end() || it->second != PLACEHOLDER) {
			bad_reuses++; // Freed, or already holds a shader.
			return RID();
		}
		it->second = p_binary[0];
		return rid;
	}
	Vector<uint8_t> shader_compile_binary_from_spirv(const Vector<ShaderStageSPIRVData> &, const String &) {
		return make_binary(COMPILED);
	}
	void free_rid(RID p_rid) {
		if (!live.erase(p_rid.id)) {
			bad_frees++;
		}
	}
};
using RD = RenderingDevice;

// Runs a group when it is waited for, so nothing finishes early by accident.
struct WorkerThreadPool {
	using GroupID = int64_t;
	std::map<GroupID, std::function<void()>> pending;
	GroupID last_id = 0;

	static WorkerThreadPool *get_singleton() {
		static WorkerThreadPool pool;
		return &pool;
	}
	template <typename C, typename M, typename U>
	GroupID add_template_group_task(C *p_instance, M p_method, U p_userdata, uint32_t p_elements, int, bool, const char *) {
		pending[++last_id] = [=]() {
			for (uint32_t i = 0; i < p_elements; i++) {
				(p_instance->*p_method)(i, p_userdata);
			}
		};
		return last_id;
	}
	void wait_for_group_task_completion(GroupID p_group) {
		auto it = pending.find(p_group);
		if (it == pending.end()) {
			engine_errors++;
			return;
		}
		std::function<void()> task = std::move(it->second);
		pending.erase(it);
		task();
	}
};

struct ShaderRD {
	struct VariantDefine {
		int group = 0;
	};
	struct Version {
		Mutex *mutex = nullptr;
		Vector<WorkerThreadPool::GroupID> group_compilation_tasks;
		Vector<bool> group_loaded_from_cache;
		Vector<Vector<uint8_t>> variant_data;
		Vector<RID> variants;
		bool valid = false;
		bool dirty = true;
	};
	struct CompileData {
		Version *version = nullptr;
		int group = 0;
	};
	struct VersionOwner { // Holds a single version.
		Version version;
		Version *get_or_null(RID) { return &version; }
		std::vector<RID> get_owned_list() const { return { RID{ 1 } }; }
	};

	String name = "test";
	Vector<VariantDefine> variant_defines;
	Vector<bool> variants_enabled;
	std::map<int, LocalVector<int>> group_to_variant_map;
	Vector<bool> group_enabled;
	Vector<int> immutable_samplers;
	Vector<uint64_t> dynamic_buffers;
	VersionOwner version_owner;
	bool shader_cache_user_dir_valid = true;
	bool shader_cache_res_dir_valid = false;
	bool warm = false;

	void _initialize_version(Version *p_version);
	void _clear_version(Version *p_version);
	void _compile_variant(uint32_t p_variant, CompileData p_data);
	void _load_variant_from_cache(uint32_t p_variant, CompileData p_data);
	void _allocate_placeholders(Version *p_version, int p_group);
	void _compile_version_start(Version *p_version, int p_group);
	void _compile_version_end(Version *p_version, int p_group);
	void _compile_ensure_finished(Version *p_version);
	bool version_is_valid(RID p_version);
	void enable_group(int p_group);

	Vector<String> _build_variant_stage_sources(uint32_t, CompileData) { return Vector<String>(); }
	Vector<RD::ShaderStageSPIRVData> compile_stages(const Vector<String> &, const Vector<uint64_t> &) {
		Vector<RD::ShaderStageSPIRVData> stages;
		stages.push_back({});
		return stages;
	}
	void _save_to_cache(Version *, int) {}

	// Stands in for the file read: a hit fills the enabled variants' data and
	// dispatches the real per-variant callback over the whole group.
	bool _load_from_cache(Version *p_version, int p_group) {
		if (!warm) {
			return false;
		}
		const LocalVector<int> &variant_ids = group_to_variant_map[p_group];
		for (int id : variant_ids) {
			if (variants_enabled[id]) {
				p_version->variant_data.write[id] = make_binary(CACHED);
			}
		}
		CompileData data;
		data.version = p_version;
		data.group = p_group;
		p_version->group_loaded_from_cache.write[p_group] = true;
		p_version->group_compilation_tasks.write[p_group] = WorkerThreadPool::get_singleton()->add_template_group_task(this, &ShaderRD::_load_variant_from_cache, data, variant_ids.size(), -1, true, "LoadVariantFromCache");
		return true;
	}
};

// SHADER_RD_METHODS

enum GroupMode { ENABLED_INITIALLY, NEVER_ENABLED, ENABLED_LATER };

static bool run_case(bool p_warm, GroupMode p_mode, bool p_all_variants) {
	// Variant 0 is in the base group; 1 and 2 are in the optional group.
	const RID version_rid{ 1 };
	const int optional_group = 1;
	const int sibling = 1;
	const int maybe_disabled = 2;

	RD &rd = *RD::get_singleton();
	rd = RD();
	engine_errors = 0;
	bool passed = true;
	auto check = [&](bool p_ok, const char *p_message) {
		if (!p_ok) {
			std::cout << "    " << p_message << '\n';
			passed = false;
		}
	};

	Mutex mutex;
	ShaderRD shader;
	shader.warm = p_warm;
	for (int i = 0; i < 3; i++) {
		const int group = i == 0 ? 0 : optional_group;
		shader.variant_defines.push_back({ group });
		shader.variants_enabled.push_back(i != maybe_disabled || p_all_variants);
		shader.group_to_variant_map[group].push_back(i);
	}
	shader.group_enabled.push_back(true);
	shader.group_enabled.push_back(p_mode == ENABLED_INITIALLY);
	ShaderRD::Version &version = shader.version_owner.version;
	version.mutex = &mutex;

	// Every live RID must be held by exactly one variant, and the other way round.
	auto check_ownership = [&](const char *p_message) {
		std::set<uint64_t> held;
		bool ok = true;
		for (int i = 0; i < version.variants.size(); i++) {
			const RID rid = version.variants[i];
			if (rid.is_valid()) {
				ok = held.insert(rid.id).second && rd.live.count(rid.id) && ok;
			}
		}
		check(ok && held.size() == rd.live.size(), p_message);
	};
	auto has_state = [&](int p_variant, uint8_t p_state) {
		if (p_variant >= version.variants.size()) {
			return false;
		}
		auto it = rd.live.find(version.variants[p_variant].id);
		return it != rd.live.end() && it->second == p_state;
	};

	check(shader.version_is_valid(version_rid), "version is invalid after creation");
	check_ownership("orphaned or stale RID after creation");
	const Vector<RID> before = version.variants;

	if (p_mode == ENABLED_LATER) {
		check(has_state(sibling, PLACEHOLDER), "no placeholder before the group is enabled");
		shader.enable_group(optional_group);
		check(shader.version_is_valid(version_rid), "version is invalid after enabling the group");
		check_ownership("orphaned or stale RID after enabling the group");
		check(version.variants.size() == 3 && version.variants[sibling] == before[sibling], "enabled variant did not keep its placeholder RID");
		if (!p_warm && !p_all_variants) {
			check(version.variants.size() == 3 && version.variants[maybe_disabled] == before[maybe_disabled], "cold path dropped the disabled variant's placeholder");
		}
	}

	const uint8_t loaded = p_warm ? CACHED : COMPILED;
	const uint8_t optional_state = p_mode == NEVER_ENABLED ? uint8_t(PLACEHOLDER) : loaded;
	check(has_state(0, loaded), "base variant did not survive");
	check(has_state(sibling, optional_state), "enabled sibling did not survive");
	if (p_all_variants) {
		check(has_state(maybe_disabled, optional_state), "second enabled variant did not survive");
	}

	shader._clear_version(&version);
	check(rd.live.empty(), "RID leaked after cleanup");
	check(rd.bad_frees == 0, "RID freed twice");
	check(rd.bad_reuses == 0, "freed or occupied RID used as a placeholder");
	check(engine_errors == 0, "unexpected engine error");
	check(WorkerThreadPool::get_singleton()->pending.empty(), "group task never waited for");
	return passed;
}

int main() {
	const char *mode_names[] = { "enabled initially", "never enabled", "enabled later" };
	int failures = 0;
	for (bool all_variants : { false, true }) {
		for (GroupMode mode : { ENABLED_INITIALLY, NEVER_ENABLED, ENABLED_LATER }) {
			for (bool warm : { false, true }) {
				const bool passed = run_case(warm, mode, all_variants);
				failures += !passed;
				std::cout << (passed ? "PASS " : "FAIL ") << (warm ? "warm" : "cold") << ", group " << mode_names[mode] << ", " << (all_variants ? "all variants enabled" : "one variant disabled") << std::endl;
			}
		}
	}
	std::cout << failures << " failed" << std::endl;
	return failures ? 1 : 0;
}
