// Fakes for the backend and for the engine types that the tested functions use.
// test_pipeline_status.py replaces the marker comments with the real code.
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

/**** ENGINE TYPES ****/

#define memnew(m_class) new m_class
#define memdelete(m_ptr) delete m_ptr
#define DEV_ASSERT(m_cond) assert(m_cond)
#define ERR_PRINT(m_msg) (void)(m_msg)
#define ERR_FAIL_NULL(m_ptr) if (!(m_ptr)) return
#define ERR_FAIL_NULL_MSG(m_ptr, m_msg) if (!(m_ptr)) return
#define ERR_FAIL_NULL_V(m_ptr, m_ret) if (!(m_ptr)) return m_ret
#define ERR_FAIL_COND(m_cond) if (m_cond) return
#define ERR_FAIL_COND_MSG(m_cond, m_msg) if (m_cond) return

struct CharString {
	std::string data;
	const char *get_data() const { return data.c_str(); }
	int length() const { return int(data.size()); }
};

struct String : std::string {
	String() {}
	String(const char *p_text) :
			std::string(p_text) {}
	String(const std::string &p_text) :
			std::string(p_text) {}
	static String utf8(const char *p_text) { return String(p_text); }
	static String utf8(const char *p_text, int p_length) { return String(std::string(p_text, size_t(p_length))); }
	CharString utf8() const { return CharString{ *this }; }
};

template <typename... Args>
static String vformat(const char *p_format, const Args &...) {
	return String(p_format);
}

template <typename T>
struct LocalVector : std::vector<T> {
	using std::vector<T>::vector;
	const T *ptr() const { return this->data(); }
	T *ptr() { return this->data(); }
	bool is_empty() const { return this->empty(); }
	void erase(const T &p_value) {
		auto it = std::find(this->begin(), this->end(), p_value);
		if (it != this->end()) {
			std::vector<T>::erase(it);
		}
	}
	void remove_at(size_t p_index) { std::vector<T>::erase(this->begin() + ptrdiff_t(p_index)); }
};
template <typename T>
using Vector = LocalVector<T>;

template <typename F, typename S>
struct Pair {
	F first;
	S second;
};

template <typename K, typename V>
struct KeyValue {
	const K key;
	V value;
};

template <typename K, typename V>
struct FakeMap {
	struct Element {
		KeyValue<K, V> pair;
		V &value() { return pair.value; }
	};
	struct Iterator {
		typename std::map<K, Element>::iterator it;
		KeyValue<K, V> &operator*() const { return it->second.pair; }
		KeyValue<K, V> *operator->() const { return &it->second.pair; }
		Iterator &operator++() {
			++it;
			return *this;
		}
		bool operator!=(const Iterator &p_other) const { return it != p_other.it; }
	};
	std::map<K, Element> elements;

	Iterator begin() { return Iterator{ elements.begin() }; }
	Iterator end() { return Iterator{ elements.end() }; }
	void clear() { elements.clear(); }
	V &operator[](const K &p_key) {
		auto it = elements.find(p_key);
		if (it == elements.end()) {
			it = elements.emplace(p_key, Element{ KeyValue<K, V>{ p_key, V() } }).first;
		}
		return it->second.pair.value;
	}
};

template <typename K, typename V>
struct RBMap : FakeMap<K, V> {
	using Element = typename FakeMap<K, V>::Element;
	Element *find(const K &p_key) {
		auto it = this->elements.find(p_key);
		return it == this->elements.end() ? nullptr : &it->second;
	}
};

template <typename K, typename V>
struct HashMap : FakeMap<K, V> {
	using Iterator = typename FakeMap<K, V>::Iterator;
	Iterator find(const K &p_key) { return Iterator{ this->elements.find(p_key) }; }
	void insert(const K &p_key, const V &p_value) { (*this)[p_key] = p_value; }
	void remove(const Iterator &p_it) { this->elements.erase(p_it.it); }
};

template <typename T>
struct RBSet : std::set<T> {
	bool has(const T &p_value) const { return this->count(p_value) != 0; }
};

struct Mutex {
	void lock() {}
	void unlock() {}
};
struct MutexLock {
	explicit MutexLock(Mutex &) {}
};

struct RID {
	uint64_t id = 0;
	bool is_valid() const { return id != 0; }
	bool is_null() const { return id == 0; }
	bool operator==(const RID &p_other) const { return id == p_other.id; }
};

// Tasks run when the test says so, or when something waits for them.
struct WorkerThreadPool {
	using TaskID = int64_t;
	static constexpr TaskID INVALID_TASK_ID = -1;
	std::map<TaskID, std::function<void()>> tasks;
	TaskID last_id = 0;

	static WorkerThreadPool *get_singleton() {
		static WorkerThreadPool pool;
		return &pool;
	}
	template <typename C, typename M, typename U>
	TaskID add_template_task(C *p_object, M p_method, U p_userdata, bool, const char *) {
		tasks[++last_id] = [=] { (p_object->*p_method)(p_userdata); };
		return last_id;
	}
	void wait_for_task_completion(TaskID p_id) {
		auto it = tasks.find(p_id);
		if (it != tasks.end()) {
			std::function<void()> task = it->second;
			tasks.erase(it);
			task();
		}
	}
	void run_all() {
		while (!tasks.empty()) {
			wait_for_task_completion(tasks.begin()->first);
		}
	}
};

static uint32_t hash_murmur3_one_64(uint64_t p_in, uint32_t p_seed = 1) {
	return p_seed * 31 + uint32_t(p_in) + uint32_t(p_in >> 32);
}
static uint32_t hash_murmur3_one_32(uint32_t p_in, uint32_t p_seed) {
	return p_seed * 31 + p_in;
}
static uint32_t hash_fmix32(uint32_t p_hash) {
	return p_hash;
}

/**** WEBGPU ****/

struct FakeRenderPipeline {};
struct FakeComputePipeline {};
struct FakeModule {};
struct FakeLayout {};
using WGPURenderPipeline = FakeRenderPipeline *;
using WGPUComputePipeline = FakeComputePipeline *;
using WGPUShaderModule = FakeModule *;
using WGPUPipelineLayout = FakeLayout *;
using WGPUDevice = void *;
using WGPUQueue = void *;

enum WGPUIndexFormat { WGPUIndexFormat_Undefined, WGPUIndexFormat_Uint16, WGPUIndexFormat_Uint32 };
enum WGPUVertexStepMode { WGPUVertexStepMode_Undefined };
enum WGPUPrimitiveTopology { WGPUPrimitiveTopology_TriangleList };
enum WGPUFrontFace { WGPUFrontFace_CW };
enum WGPUCullMode { WGPUCullMode_None };
enum WGPUErrorFilter { WGPUErrorFilter_Validation };
enum WGPUCallbackMode { WGPUCallbackMode_AllowSpontaneous };
enum WGPUCreatePipelineAsyncStatus { WGPUCreatePipelineAsyncStatus_Success, WGPUCreatePipelineAsyncStatus_ValidationError };

#define WGPU_STRLEN SIZE_MAX
struct WGPUStringView {
	const char *data;
	size_t length;
};
struct WGPUVertexAttribute {};
struct WGPUVertexBufferLayout {
	WGPUVertexStepMode stepMode;
	uint64_t arrayStride;
	size_t attributeCount;
	const WGPUVertexAttribute *attributes;
};
struct WGPUConstantEntry {
	WGPUStringView key;
	double value;
};
struct WGPUBlendState {};
struct WGPUColorTargetState {
	const WGPUBlendState *blend;
};
struct WGPUDepthStencilState {};
struct WGPUFragmentState {
	WGPUShaderModule module;
	WGPUStringView entryPoint;
	size_t constantCount;
	const WGPUConstantEntry *constants;
	size_t targetCount;
	const WGPUColorTargetState *targets;
};
struct WGPURenderPipelineDescriptor {
	WGPUStringView label;
	WGPUPipelineLayout layout;
	struct {
		WGPUShaderModule module;
		WGPUStringView entryPoint;
		size_t constantCount;
		const WGPUConstantEntry *constants;
		size_t bufferCount;
		const WGPUVertexBufferLayout *buffers;
	} vertex;
	struct {
		WGPUPrimitiveTopology topology;
		WGPUIndexFormat stripIndexFormat;
		WGPUFrontFace frontFace;
		WGPUCullMode cullMode;
		bool unclippedDepth;
	} primitive;
	const WGPUDepthStencilState *depthStencil;
	struct {
		uint32_t count;
		uint32_t mask;
		bool alphaToCoverageEnabled;
	} multisample;
	const WGPUFragmentState *fragment;
};
struct WGPUChainedStruct {};
struct WGPUShaderSourceWGSL {
	WGPUChainedStruct chain;
	WGPUStringView code;
};
struct WGPUShaderModuleDescriptor {
	const WGPUChainedStruct *nextInChain;
};
struct WGPUCreateRenderPipelineAsyncCallbackInfo {
	WGPUCallbackMode mode;
	void (*callback)(WGPUCreatePipelineAsyncStatus, WGPURenderPipeline, WGPUStringView, void *, void *);
	void *userdata1;
	void *userdata2;
};
#define WGPU_STRING_VIEW_INIT WGPUStringView{}
#define WGPU_VERTEX_BUFFER_LAYOUT_INIT WGPUVertexBufferLayout{}
#define WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT WGPURenderPipelineDescriptor{}
#define WGPU_FRAGMENT_STATE_INIT WGPUFragmentState{}
#define WGPU_SHADER_SOURCE_WGSL_INIT WGPUShaderSourceWGSL{}
#define WGPU_SHADER_MODULE_DESCRIPTOR_INIT WGPUShaderModuleDescriptor{}
#define WGPU_CREATE_RENDER_PIPELINE_ASYNC_CALLBACK_INFO_INIT WGPUCreateRenderPipelineAsyncCallbackInfo{}

struct ErrorScope {
	void (*on_done)(bool, void *);
	void *userdata;
};

static bool can_suspend = true;
static bool sync_creation_returns_null = false;
static std::vector<WGPUCreateRenderPipelineAsyncCallbackInfo> async_requests; // Not answered yet.
static std::vector<ErrorScope> error_scopes; // Same.
static uint32_t async_creations = 0;
static uint32_t sync_creations = 0;
static uint32_t released_pipelines = 0; // Handles that no pipeline ever owned.
static uint32_t retired_pipelines = 0; // Handles that a pipeline gave up.

static int godot_js_webgpu_can_suspend() { return can_suspend; }
static void godot_js_webgpu_resume() {}
static void wgpuQueueSubmit(WGPUQueue, size_t, const void *) {}
static void wgpuDevicePushErrorScope(WGPUDevice, WGPUErrorFilter) {}
static WGPUShaderModule wgpuDeviceCreateShaderModule(WGPUDevice, const WGPUShaderModuleDescriptor *) { return new FakeModule; }
static void wgpuShaderModuleAddRef(WGPUShaderModule) {}
static void wgpuShaderModuleRelease(WGPUShaderModule) {}
static void wgpuPipelineLayoutAddRef(WGPUPipelineLayout) {}
static void wgpuPipelineLayoutRelease(WGPUPipelineLayout) {}
static void wgpuRenderPipelineRelease(WGPURenderPipeline) { released_pipelines++; }
static void wgpuComputePipelineRelease(WGPUComputePipeline) {}
static WGPURenderPipeline wgpuDeviceCreateRenderPipeline(WGPUDevice, const WGPURenderPipelineDescriptor *) {
	sync_creations++;
	return sync_creation_returns_null ? nullptr : new FakeRenderPipeline;
}
static void wgpuDeviceCreateRenderPipelineAsync(WGPUDevice, const WGPURenderPipelineDescriptor *, WGPUCreateRenderPipelineAsyncCallbackInfo p_info) {
	async_creations++;
	async_requests.push_back(p_info);
}
static void _webgpu_pop_error_scope(WGPUDevice, const String &, void (*p_on_done)(bool, void *), void *p_userdata) {
	error_scopes.push_back(ErrorScope{ p_on_done, p_userdata });
}
template <typename... Args>
static void _build_stage_constants(Args &&...) {}

// Answers the oldest request.
static void answer(WGPUCreatePipelineAsyncStatus p_status, WGPURenderPipeline p_handle) {
	assert(!async_requests.empty());
	const WGPUCreateRenderPipelineAsyncCallbackInfo info = async_requests.front();
	async_requests.erase(async_requests.begin());
	info.callback(p_status, p_handle, WGPUStringView{ nullptr, 0 }, info.userdata1, info.userdata2);
}
static void accept() {
	answer(WGPUCreatePipelineAsyncStatus_Success, new FakeRenderPipeline);
}
static void reject() {
	answer(WGPUCreatePipelineAsyncStatus_ValidationError, nullptr);
}
static void finish_error_scope(bool p_failed) {
	assert(!error_scopes.empty());
	const ErrorScope scope = error_scopes.front();
	error_scopes.erase(error_scopes.begin());
	scope.on_done(p_failed, scope.userdata);
}

/**** DRIVER ****/

struct FakeID {
	uint64_t id = 0;
	FakeID() {}
	explicit FakeID(const void *p_ptr) :
			id(uint64_t(uintptr_t(p_ptr))) {}
};

struct RenderingDeviceDriver {
	struct PipelineID : FakeID {
		using FakeID::FakeID;
	};
	struct ShaderID : FakeID {
		using FakeID::FakeID;
	};
	enum ShaderStage { SHADER_STAGE_VERTEX, SHADER_STAGE_FRAGMENT, SHADER_STAGE_MAX };
	enum ShaderStageBits { SHADER_STAGE_VERTEX_BIT = 1, SHADER_STAGE_FRAGMENT_BIT = 2 };
	struct PipelineSpecializationConstant {
		uint32_t constant_id = 0;
		int32_t int_value = 0;
	};
	struct ShaderSpecializationConstant {};

	virtual ~RenderingDeviceDriver() {}
	virtual void pipeline_free(PipelineID) {}

// DRIVER_DEFAULTS
};
using RDD = RenderingDeviceDriver;

struct RetiredResource {
	enum Kind { KIND_RENDER_PIPELINE, KIND_COMPUTE_PIPELINE };
};

struct FakeContext {
	WGPUQueue wgpu_queue() { return nullptr; }
};

struct RenderingDeviceDriverWebGPU : RenderingDeviceDriver {
	struct DeviceScope {
		explicit DeviceScope(RenderingDeviceDriverWebGPU *, bool = true) {}
	};
	struct VertexFormat {
		struct Binding {
			uint32_t binding = 0;
			uint32_t stride = 0;
			WGPUVertexStepMode step_mode = WGPUVertexStepMode_Undefined;
			LocalVector<WGPUVertexAttribute> attributes;
		};
	};
	struct Shader {
		String name = "shader";
		WGPUPipelineLayout pipeline_layout = new FakeLayout;
		WGPUShaderModule modules[SHADER_STAGE_MAX] = { new FakeModule, new FakeModule };
		LocalVector<uint32_t> unsigned_constant_ids;
	};
	struct Pipeline {
		bool is_compute = false;
		bool is_strip = false;
		Shader *shader = nullptr;
		WGPUComputePipeline compute_pipeline = nullptr;
		WGPURenderPipeline render_pipeline_undefined = nullptr;
		bool render_pipeline_failed = false;
		WGPURenderPipeline render_pipeline_u16 = nullptr;
		WGPURenderPipeline render_pipeline_u32 = nullptr;
		bool u16_requested = false;
		bool u32_requested = false;
		struct RenderDesc {
			WGPUShaderModule vert_module = nullptr;
			WGPUShaderModule frag_module = nullptr;
			WGPUPipelineLayout pipeline_layout = nullptr;
			WGPUPrimitiveTopology topology = WGPUPrimitiveTopology_TriangleList;
			WGPUFrontFace front_face = WGPUFrontFace_CW;
			WGPUCullMode cull_mode = WGPUCullMode_None;
			bool unclipped_depth = false;
			uint32_t sample_count = 1;
			uint32_t sample_mask = 0xFFFFFFFFU;
			bool alpha_to_coverage = false;
			bool has_depth_stencil = false;
			WGPUDepthStencilState depth_stencil;
			LocalVector<VertexFormat::Binding> vertex_bindings;
			LocalVector<WGPUColorTargetState> color_targets;
			LocalVector<WGPUBlendState> blend_states;
			LocalVector<bool> color_target_has_blend;
			LocalVector<PipelineSpecializationConstant> spec_constants;
			LocalVector<ShaderSpecializationConstant> shader_spec_constants;
			LocalVector<uint32_t> unsigned_constant_ids;
		};
		RenderDesc *render_desc = nullptr;
		Pipeline *next_view = nullptr;
		struct StorageVariant {
			Pipeline *pipeline = nullptr;
		};
		LocalVector<StorageVariant> storage_variants;
		uint64_t last_use_generation = 0;
	};
	struct PipelineJob {
		RenderingDeviceDriverWebGPU *driver = nullptr;
		Pipeline *pipeline = nullptr;
		WGPURenderPipeline *render_slot = nullptr;
		WGPUIndexFormat strip_index_format = WGPUIndexFormat_Undefined;
		String label;
		uint32_t program_hash = 0;
		bool started = false;
		bool awaited = false;
	};
	struct SyncPipelineScope {
		RenderingDeviceDriverWebGPU *driver = nullptr;
		Pipeline *pipeline = nullptr;
		WGPURenderPipeline *render_slot = nullptr;
		WGPURenderPipeline render_handle = nullptr;
		WGPUComputePipeline compute_handle = nullptr;
	};

	FakeContext context;
	FakeContext *context_driver = &context;
	WGPUDevice device = nullptr;
	WGPUShaderModule empty_fragment = nullptr;
	LocalVector<PipelineJob *> pipeline_jobs;
	LocalVector<SyncPipelineScope *> sync_pipeline_scopes;
	uint32_t awaited_pipeline_jobs = 0;
	uint32_t started_pipeline_jobs = 0;
	uint32_t max_background_pipeline_jobs = 8;

	void _pipeline_job_queue(Pipeline *p_pipeline, const String &p_label, WGPURenderPipeline *p_render_slot = nullptr, WGPUIndexFormat p_strip_index_format = WGPUIndexFormat_Undefined);
	void _pipeline_requests_flush();
	bool _pipeline_job_program_in_flight(const PipelineJob *p_job) const;
	void _pipeline_jobs_pump();
	void _pipeline_job_start(PipelineJob *p_job);
	static void _pipeline_job_finish(PipelineJob *p_job, WGPURenderPipeline p_render, WGPUComputePipeline p_compute, WGPUCreatePipelineAsyncStatus p_status, WGPUStringView p_message);
	static void _sync_pipeline_scope_done(bool p_failed, void *p_userdata);
	void _pipeline_await(const Pipeline *p_pipeline);
	void _render_pipeline_job_start(PipelineJob *p_job, bool p_synchronous = false);
	WGPURenderPipeline _render_pipeline_get_variant(Pipeline *p_pipeline, WGPUIndexFormat p_strip_index_format);
	static void _render_desc_free(Pipeline *p_pipeline);
	void _pipeline_free(PipelineID p_pipeline);
	void pipeline_free(PipelineID p_pipeline) override;
	bool render_pipeline_is_ready(PipelineID p_pipeline) override;
#ifdef HAS_STATUS
	RenderPipelineStatus render_pipeline_get_status(PipelineID p_pipeline) override;
#endif

	void _compute_pipeline_job_start(PipelineJob *, bool = false) { assert(false); }
	void _shader_free(ShaderID) {}
	void _retire_resource(RetiredResource::Kind, void *, uint64_t) { retired_pipelines++; }
	WGPUPipelineLayout _shader_get_pipeline_layout(Shader *p_shader) { return p_shader->pipeline_layout; }
	WGPUShaderModule _shader_get_module(Shader *p_shader, ShaderStage p_stage) { return p_shader->modules[p_stage]; }
	template <typename F>
	void _on_device(F &&p_op) { p_op(); }

	void _create_on_device(Shader *shader, Pipeline *pipe, Pipeline::RenderDesc *rd, bool has_fragment, bool needs_empty_fragment) {
// CREATE_ON_DEVICE
	}

	// As on a thread other than the main one: the pipeline is returned even if this fails.
	Pipeline *create() { return create(new Shader); }
	Pipeline *create(Shader *p_shader, bool p_is_strip = false) {
		Pipeline *pipe = new Pipeline;
		pipe->shader = p_shader;
		pipe->is_strip = p_is_strip;
		pipe->render_desc = new Pipeline::RenderDesc;
		_create_on_device(p_shader, pipe, pipe->render_desc, true, false);
		return pipe;
	}
};

// DRIVER_METHODS

/**** RENDERING DEVICE AND HASH MAP ****/

struct RenderingDevice {
	struct RenderPipeline {
		RDD::PipelineID driver_id;
	};
	struct Owner {
		std::map<uint64_t, RenderPipeline> pipelines;
		RenderPipeline *get_or_null(RID p_rid) {
			auto it = pipelines.find(p_rid.id);
			return it == pipelines.end() ? nullptr : &it->second;
		}
	};
	Owner render_pipeline_owner;
	RDD *driver = nullptr;
	uint64_t last_id = 0;
	std::map<uint64_t, uint32_t> frees;

	static RenderingDevice *get_singleton() {
		static RenderingDevice device;
		return &device;
	}
	RID add(RDD::PipelineID p_id) {
		render_pipeline_owner.pipelines[++last_id].driver_id = p_id;
		return RID{ last_id };
	}
	void free_rid(RID p_rid) {
		frees[p_rid.id]++;
		if (RenderPipeline *pipeline = render_pipeline_owner.get_or_null(p_rid)) {
			driver->pipeline_free(pipeline->driver_id);
			render_pipeline_owner.pipelines.erase(p_rid.id);
		}
	}
	bool render_pipeline_is_ready(RID p_pipeline);
#ifdef HAS_STATUS
	RDD::RenderPipelineStatus render_pipeline_get_status(RID p_pipeline);
#endif
};
using RD = RenderingDevice;

// DEVICE_METHODS

namespace RSE {
enum PipelineSource { PIPELINE_SOURCE_CANVAS, PIPELINE_SOURCE_MESH, PIPELINE_SOURCE_SURFACE, PIPELINE_SOURCE_DRAW, PIPELINE_SOURCE_SPECIALIZATION };
}
#define PRINT_PIPELINE_COMPILATION_KEYS 0

// HASH_MAP

/**** TESTS ****/

using Driver = RenderingDeviceDriverWebGPU;
using Pipeline = Driver::Pipeline;

static std::string current_case;
static bool case_failed = false;

static void check(bool p_ok, const char *p_what) {
	std::cout << (p_ok ? "PASS " : "FAIL ") << current_case << ": " << p_what << '\n';
	case_failed = case_failed || !p_ok;
}

enum Status { PENDING, READY, FAILED };

// The same question for sources with and without the tri-state status.
template <typename Owner, typename Handle>
static Status query(Owner *p_owner, Handle p_pipeline) {
#ifdef HAS_STATUS
	switch (p_owner->render_pipeline_get_status(p_pipeline)) {
		case RDD::RENDER_PIPELINE_STATUS_PENDING:
			return PENDING;
		case RDD::RENDER_PIPELINE_STATUS_READY:
			return READY;
		case RDD::RENDER_PIPELINE_STATUS_FAILED:
			return FAILED;
	}
	assert(false);
	return FAILED;
#else
	return p_owner->render_pipeline_is_ready(p_pipeline) ? READY : PENDING;
#endif
}

static Status status(Driver &p_driver, const Pipeline *p_pipeline) {
	const RDD::PipelineID id(p_pipeline);
	const Status result = query(static_cast<RDD *>(&p_driver), id);
	if (p_driver.render_pipeline_is_ready(id) != (result == READY)) {
		check(false, "render_pipeline_is_ready() agrees with the status");
	}
	return result;
}

// A renderer's shader: one hash map whose keys stand for pipeline variants.
struct Renderer {
	enum Answer { LEAVE_PENDING, ACCEPT, REJECT };
	using Map = PipelineHashMapRD<int, Renderer, void (Renderer::*)(int)>;

	std::function<RID(int)> create;
	std::map<int, Answer> answers;
	std::map<int, uint32_t> compilations;
	Map map;

	explicit Renderer(RDD *p_driver) {
		RD::get_singleton()->driver = p_driver;
		map.set_creation_object_and_function(this, &Renderer::compile);
	}
	explicit Renderer(Driver *p_driver) :
			Renderer(static_cast<RDD *>(p_driver)) {
		create = [=](int) { return RD::get_singleton()->add(RDD::PipelineID(p_driver->create())); };
	}
	void compile(int p_key) {
		compilations[p_key]++;
		const RID pipeline = create(p_key);
		if (answers[p_key] == ACCEPT) {
			accept();
		} else if (answers[p_key] == REJECT) {
			reject();
		}
		map.add_compiled_pipeline(uint32_t(p_key), pipeline);
	}
	RID get(int p_key, bool p_wait) {
		return map.get_pipeline(p_key, uint32_t(p_key), p_wait, RSE::PIPELINE_SOURCE_DRAW);
	}
	uint32_t owned() const { return uint32_t(RD::get_singleton()->render_pipeline_owner.pipelines.size()); }
	static uint32_t frees(RID p_rid) { return RD::get_singleton()->frees[p_rid.id]; }
};

static void test_async_success() {
	Driver driver;
	Pipeline *pipe = driver.create();
	check(async_requests.size() == 1, "the creation is requested once");
	check(status(driver, pipe) == PENDING, "pending before the callback");
	accept();
	check(status(driver, pipe) == READY, "ready after the callback");
}

static void test_async_rejection() {
	Driver driver;
	Pipeline *pipe = driver.create();
	check(status(driver, pipe) == PENDING, "pending before the callback");
	reject();
	check(status(driver, pipe) == FAILED, "failed after a rejection");
}

static void test_async_null() {
	Driver driver;
	Pipeline *pipe = driver.create();
	answer(WGPUCreatePipelineAsyncStatus_Success, nullptr);
	check(status(driver, pipe) == FAILED, "failed after success without a handle");
}

static void test_missing_module() {
	Driver driver;
	Driver::Shader *no_layout = new Driver::Shader;
	no_layout->pipeline_layout = nullptr;
	check(status(driver, driver.create(no_layout)) == FAILED, "failed without a pipeline layout");
	Driver::Shader *no_vertex = new Driver::Shader;
	no_vertex->modules[RDD::SHADER_STAGE_VERTEX] = nullptr;
	check(status(driver, driver.create(no_vertex)) == FAILED, "failed without a vertex module");
	Driver::Shader *no_fragment = new Driver::Shader;
	no_fragment->modules[RDD::SHADER_STAGE_FRAGMENT] = nullptr;
	check(status(driver, driver.create(no_fragment)) == FAILED, "failed without a fragment module");
	check(async_creations == 0, "nothing is requested");
}

static void test_sync_null() {
	Driver driver;
	can_suspend = false;
	sync_creation_returns_null = true;
	Pipeline *pipe = driver.create();
	driver._pipeline_await(pipe);
	check(sync_creations == 1, "a frame that can't wait creates it synchronously");
	check(status(driver, pipe) == FAILED, "failed after a null handle");
	finish_error_scope(true);
	check(status(driver, pipe) == FAILED, "still failed after its error scope");
	check(retired_pipelines == 0, "no null handle is retired");
	accept();
	check(released_pipelines == 1, "the late asynchronous handle is released");
	check(status(driver, pipe) == FAILED, "the late callback doesn't change the status");
}

static void test_late_validation_success() {
	Driver driver;
	can_suspend = false;
	Pipeline *pipe = driver.create();
	driver._pipeline_await(pipe);
	check(status(driver, pipe) == READY, "ready with a synchronous handle");
	finish_error_scope(false);
	check(status(driver, pipe) == READY, "ready after a clean error scope");
	check(retired_pipelines == 0, "the handle is kept");
}

static void test_late_validation_failure() {
	Driver driver;
	can_suspend = false;
	Pipeline *pipe = driver.create();
	driver._pipeline_await(pipe);
	check(status(driver, pipe) == READY, "ready until the error scope reports");
	finish_error_scope(true);
	check(status(driver, pipe) == FAILED, "failed after the validation error");
	check(retired_pipelines == 1, "the invalid handle is retired once");
}

static void test_stale_callbacks() {
	Driver driver;
	can_suspend = false;

	Pipeline *replaced = driver.create();
	driver._pipeline_await(replaced);
	reject();
	check(status(driver, replaced) == READY, "a rejection of the replaced request is ignored");
	FakeRenderPipeline newer;
	replaced->render_pipeline_undefined = &newer;
	finish_error_scope(true);
	check(status(driver, replaced) == READY, "an error of a replaced handle is ignored");
	check(replaced->render_pipeline_undefined == &newer, "the newer handle is kept");

	Pipeline *freed = driver.create();
	driver.pipeline_free(RDD::PipelineID(freed));
	Pipeline *other = driver.create();
	reject();
	check(status(driver, other) == PENDING, "a rejection for a freed pipeline doesn't reach another one");
	accept();
	check(status(driver, other) == READY, "the other pipeline becomes ready");

	Pipeline *freed_in_scope = driver.create();
	driver._pipeline_await(freed_in_scope);
	const uint32_t retired_before = retired_pipelines;
	driver.pipeline_free(RDD::PipelineID(freed_in_scope));
	finish_error_scope(true);
	check(retired_pipelines == retired_before + 1, "an error after the free doesn't retire the handle again");
	accept();
	check(released_pipelines == 1, "a handle that arrives after the free is released");
	check(driver.pipeline_jobs.is_empty() && driver.sync_pipeline_scopes.is_empty(), "no job or scope is left");
}

static Pipeline *create_views(Driver &p_driver) {
	Pipeline *views = p_driver.create();
	views->next_view = p_driver.create();
	views->next_view->next_view = p_driver.create();
	return views;
}

static void test_views_ready() {
	Driver driver;
	Pipeline *views = create_views(driver);
	check(status(driver, views) == PENDING, "pending while no view is ready");
	accept();
	accept();
	check(status(driver, views) == PENDING, "pending while the last view is");
	accept();
	check(status(driver, views) == READY, "ready when all views are");
}

static void test_views_failed() {
	Driver driver;
	Pipeline *views = create_views(driver);
	accept();
	reject();
	check(status(driver, views) == FAILED, "ready + failed + pending is failed");
	accept();
	check(status(driver, views) == FAILED, "ready + failed + ready is failed");

	Pipeline *pending_first = create_views(driver);
	std::rotate(async_requests.begin(), async_requests.begin() + 2, async_requests.end());
	reject();
	check(status(driver, pending_first) == FAILED, "pending + pending + failed is failed");
}

static void test_strip_variants() {
	Driver driver;
	Pipeline *strip = driver.create(new Driver::Shader, true);
	accept();
	check(!driver._render_pipeline_get_variant(strip, WGPUIndexFormat_Uint16) && async_requests.size() == 1, "the u16 variant is requested on first use");
	check(status(driver, strip) == READY, "a pending variant leaves the pipeline ready");
	reject();
	check(!strip->render_pipeline_u16 && status(driver, strip) == READY, "a rejected variant leaves the pipeline ready");
	can_suspend = false;
	driver._render_pipeline_get_variant(strip, WGPUIndexFormat_Uint32);
	driver._pipeline_await(strip);
	check(strip->render_pipeline_u32 != nullptr, "the u32 variant is created synchronously");
	finish_error_scope(true);
	check(!strip->render_pipeline_u32 && status(driver, strip) == READY, "a late error of a variant leaves the pipeline ready");

	sync_creation_returns_null = true;
	Pipeline *other = driver.create(new Driver::Shader, true);
	accept();
	driver._render_pipeline_get_variant(other, WGPUIndexFormat_Uint16);
	driver._pipeline_await(other);
	finish_error_scope(true);
	check(status(driver, other) == READY, "a null variant leaves the pipeline ready");
}

static void test_strip_default_failed() {
	Driver driver;
	Pipeline *strip = driver.create(new Driver::Shader, true);
	reject();
	driver._render_pipeline_get_variant(strip, WGPUIndexFormat_Uint32);
	accept();
	check(strip->render_pipeline_u32 != nullptr, "the u32 variant is created");
	check(status(driver, strip) == FAILED, "a variant doesn't hide the failed default pipeline");
}

static void test_map_pending() {
	Driver driver;
	Renderer renderer(&driver);
	check(renderer.get(1, false).is_null(), "no wait: empty while the task is queued");
	WorkerThreadPool::get_singleton()->run_all();
	check(renderer.get(1, false).is_null(), "no wait: empty while the driver compiles");
	const RID pending = renderer.get(1, true);
	check(pending.is_valid(), "wait: the pending pipeline is returned, the driver waits for it");
	check(renderer.get(2, true).is_valid(), "wait: a new pipeline is returned while it's pending");
	accept();
	check(renderer.get(1, false) == pending, "no wait: returned once it's ready");
	check(renderer.get(1, true) == pending, "wait: returned once it's ready");
	check(renderer.compilations[1] == 1 && renderer.compilations[2] == 1, "each is compiled once");
	renderer.map.clear_pipelines();
	check(Renderer::frees(pending) == 1 && renderer.owned() == 0, "clearing frees each pipeline once");
}

static void check_map_failed(bool p_wait) {
	Driver driver;
	Renderer renderer(&driver);
	renderer.answers[1] = Renderer::REJECT;
	check(renderer.get(1, p_wait).is_null(), "the first request returns an empty RID");
	WorkerThreadPool::get_singleton()->run_all();
	check(renderer.get(1, p_wait).is_null(), "the cached failure returns an empty RID");
	check(renderer.get(1, p_wait).is_null(), "and does so again");
	check(renderer.compilations[1] == 1 && async_creations == 1, "it isn't compiled again");
	const RID failed{ RD::get_singleton()->last_id };
	check(renderer.owned() == 1 && Renderer::frees(failed) == 0, "the map still owns it");

	renderer.map.clear_pipelines();
	check(renderer.owned() == 0 && Renderer::frees(failed) == 1, "clearing frees it once");
	renderer.map.clear_pipelines();
	check(Renderer::frees(failed) == 1, "clearing again doesn't free it again");

	renderer.answers[1] = Renderer::ACCEPT;
	renderer.get(1, p_wait);
	WorkerThreadPool::get_singleton()->run_all();
	const RID retried = renderer.get(1, p_wait);
	check(retried.is_valid() && !(retried == failed), "after clearing it's compiled again and returned");
	check(renderer.compilations[1] == 2, "with one more compilation");
}

static void test_map_failed_no_wait() {
	check_map_failed(false);
}

static void test_map_failed_wait() {
	check_map_failed(true);
}

static void test_map_failed_after_wait() {
	Driver driver;
	Renderer renderer(&driver);
	const RID pending = renderer.get(1, true);
	check(pending.is_valid(), "wait: returned while it's pending");
	reject();
	check(renderer.get(1, true).is_null(), "wait: empty after the rejection");
	check(renderer.get(1, false).is_null(), "no wait: empty after the rejection");
	check(renderer.compilations[1] == 1, "it isn't compiled again");
	renderer.map.clear_pipelines();
	check(Renderer::frees(pending) == 1, "clearing frees it once");
}

static void test_map_null_rid() {
	Driver driver;
	Renderer renderer(&driver);
	renderer.create = [](int) { return RID(); };
	check(renderer.get(1, true).is_null(), "wait: empty if the creation returned no pipeline");
	check(renderer.get(1, true).is_null() && renderer.get(1, false).is_null(), "both modes stay empty");
	check(renderer.compilations[1] == 1, "it isn't compiled again");
}

static const int SPECIALIZED = 1;
static const int UBERSHADER = 2;

static void test_map_fallback() {
	Driver driver;
	Renderer renderer(&driver);
	renderer.answers[SPECIALIZED] = Renderer::REJECT;
	renderer.answers[UBERSHADER] = Renderer::ACCEPT;
	renderer.get(SPECIALIZED, false);
	WorkerThreadPool::get_singleton()->run_all();
	for (int frame = 0; frame < 2; frame++) {
		check(renderer.get(SPECIALIZED, false).is_null(), "the failed specialized pipeline is skipped");
		check(renderer.get(UBERSHADER, true).is_valid(), "the ubershader replaces it");
	}
	check(renderer.compilations[SPECIALIZED] == 1 && renderer.compilations[UBERSHADER] == 1, "each is compiled once");
}

static void test_map_fallback_failed() {
	Driver driver;
	Renderer renderer(&driver);
	renderer.answers[UBERSHADER] = Renderer::REJECT;
	check(renderer.get(SPECIALIZED, false).is_null(), "the specialized pipeline is still compiling");
	check(renderer.get(UBERSHADER, true).is_null(), "the failed ubershader is not drawn with");
	check(renderer.get(SPECIALIZED, true).is_valid(), "waiting for the specialized pipeline works");
	check(renderer.compilations[SPECIALIZED] == 1 && renderer.compilations[UBERSHADER] == 1, "each is compiled once");
}

static void test_legacy_drivers() {
	struct AsyncDriver : RenderingDeviceDriver {
		bool ready = false;
		bool render_pipeline_is_ready(PipelineID) override { return ready; }
	};
	const RDD::PipelineID id(&current_case); // Any address.
	RD *rd = RD::get_singleton();

	RenderingDeviceDriver plain;
	Renderer renderer(&plain);
	renderer.create = [=](int) { return rd->add(id); };
	check(query(&plain, id) == READY, "a driver without overrides reports ready");
	const RID pipeline = renderer.get(1, true);
	check(pipeline.is_valid() && query(rd, pipeline) == READY, "RenderingDevice forwards it");
	check(renderer.get(1, false) == pipeline, "both modes return the pipeline");

	AsyncDriver async_driver;
	rd->driver = &async_driver;
	check(query(rd, pipeline) == PENDING, "a driver with only the boolean reports pending");
	check(renderer.get(1, false).is_null() && renderer.get(1, true) == pipeline, "only the waiting mode returns it");
	async_driver.ready = true;
	check(query(rd, pipeline) == READY, "and then ready");
	check(renderer.get(1, false) == pipeline, "so that both modes return it");
	renderer.map.clear_pipelines(); // While the drivers still exist.
}

int main(int argc, char **argv) {
	const std::map<std::string, void (*)()> cases = {
		{ "async_success", test_async_success },
		{ "async_rejection", test_async_rejection },
		{ "async_null", test_async_null },
		{ "missing_module", test_missing_module },
		{ "sync_null", test_sync_null },
		{ "late_validation_success", test_late_validation_success },
		{ "late_validation_failure", test_late_validation_failure },
		{ "stale_callbacks", test_stale_callbacks },
		{ "views_ready", test_views_ready },
		{ "views_failed", test_views_failed },
		{ "strip_variants", test_strip_variants },
		{ "strip_default_failed", test_strip_default_failed },
		{ "map_pending", test_map_pending },
		{ "map_failed_no_wait", test_map_failed_no_wait },
		{ "map_failed_wait", test_map_failed_wait },
		{ "map_failed_after_wait", test_map_failed_after_wait },
		{ "map_null_rid", test_map_null_rid },
		{ "map_fallback", test_map_fallback },
		{ "map_fallback_failed", test_map_fallback_failed },
		{ "legacy_drivers", test_legacy_drivers },
	};
	if (argc != 2 || !cases.count(argv[1])) {
		return 2;
	}
	current_case = argv[1];
	cases.at(current_case)();
	return case_failed ? 1 : 0;
}
