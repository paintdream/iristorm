#include "../src/iris_quickjs.h"
#include "../src/iris_common.inl"
#include <atomic>
#include <cstdio>
#include <map>
#include <queue>
#include <string>
#include <vector>

#if USE_QUICKJS_COROUTINE
#include "../src/iris_coroutine.h"
#endif

using namespace iris;
using js_t = iris_quickjs_t;

#if USE_QUICKJS_COROUTINE
using worker_t = iris_async_worker_t<std::thread, std::function<void()>>;
using warp_t = iris_warp_t<worker_t>;

static warp_t* warpptr = nullptr;
static warp_t* warpptr2 = nullptr;
static worker_t* workerptr = nullptr;
#endif

struct vec3_t {
	float x, y, z;
};

template <>
struct iris::iris_quickjs_traits_t<vec3_t> : std::true_type {
	using type = iris::iris_quickjs_traits_t<vec3_t>;

	static JSValue js_from_cpp(iris_quickjs_t js, vec3_t&& v) {
		JSContext* ctx = js.get_context();
		JSValue arr = JS_NewArray(ctx);
		JS_SetPropertyUint32(ctx, arr, 0, JS_NewFloat64(ctx, v.x));
		JS_SetPropertyUint32(ctx, arr, 1, JS_NewFloat64(ctx, v.y));
		JS_SetPropertyUint32(ctx, arr, 2, JS_NewFloat64(ctx, v.z));
		return arr;
	}

	static vec3_t js_to_cpp(iris_quickjs_t js, JSValueConst val) {
		JSContext* ctx = js.get_context();
		vec3_t out{ 0.0f, 0.0f, 0.0f };
		JSValue vx = JS_GetPropertyUint32(ctx, val, 0);
		JSValue vy = JS_GetPropertyUint32(ctx, val, 1);
		JSValue vz = JS_GetPropertyUint32(ctx, val, 2);
		double dx = 0, dy = 0, dz = 0;
		JS_ToFloat64(ctx, &dx, vx);
		JS_ToFloat64(ctx, &dy, vy);
		JS_ToFloat64(ctx, &dz, vz);
		JS_FreeValue(ctx, vx);
		JS_FreeValue(ctx, vy);
		JS_FreeValue(ctx, vz);
		out.x = static_cast<float>(dx);
		out.y = static_cast<float>(dy);
		out.z = static_cast<float>(dz);
		return out;
	}
};

struct qjs_base_t {
	static void js_registar(js_t js, std::nullptr_t) {
		js.set_current<&qjs_base_t::base_value>("base_value");
		js.set_current<&qjs_base_t::base_func>("base_func");
		js.set_current<&qjs_base_t::base_bind>("base_bind", 5);
		js.set_current<&qjs_base_t::base_static>("base_static", 10);
	}

	static constexpr const char* js_name(std::nullptr_t) noexcept {
		return "QjsBase";
	}

	int base_func() const noexcept {
		return base_value;
	}

	int base_bind(int env_val, int extra) const noexcept {
		return base_value + env_val + extra;
	}

	static int base_static(int env_val, int extra) noexcept {
		return env_val + extra;
	}

	int base_value = 100;
};

static std::atomic<int> g_example_live_count{ 0 };

struct qjs_example_t : qjs_base_t {
	qjs_example_t() noexcept {}
	qjs_example_t(int env_init, int v) noexcept : value(env_init + v) {}
	qjs_example_t(qjs_example_t&& rhs) noexcept : qjs_base_t(rhs), value(rhs.value), prop_value(std::move(rhs.prop_value)) {
		rhs.value = -1;
	}
	qjs_example_t(const qjs_example_t&) = delete;

	static constexpr const char* js_name(std::nullptr_t) noexcept {
		return "QjsExample";
	}

	static void js_initialize(js_t, JSValueConst, qjs_example_t*) {
		g_example_live_count.fetch_add(1, std::memory_order_relaxed);
	}

	static void js_finalize(JSRuntime*, JSValueConst, qjs_example_t*) noexcept {
		g_example_live_count.fetch_sub(1, std::memory_order_relaxed);
	}

	static void js_method_begin(js_t, qjs_example_t* self, bool is_coro) {
		self->begin_count += is_coro ? 10 : 1;
	}

	static void js_method_end(js_t, qjs_example_t* self, bool is_coro) {
		self->end_count += is_coro ? 10 : 1;
	}

	static void js_registar(js_t js, std::nullptr_t) {
		js.set_current_new<&js_t::place_new_object<qjs_example_t, int, int>>("create", 2);
		js.set_current<&qjs_example_t::value>("value");
		js.set_current<&qjs_example_t::const_value>("const_value");
		js.set_current<iris_add_member_const(&qjs_example_t::value_as_const)>("value_as_const");
		js.set_current<&qjs_example_t::accum>("accum");
		js.set_current<&qjs_example_t::take_by_value>("take_by_value");
		js.set_current<&qjs_example_t::take_by_const_ref>("take_by_const_ref");
		js.set_current<&qjs_example_t::take_by_rvalue>("take_by_rvalue");
		js.set_current<&qjs_example_t::take_ptr>("take_ptr");
		js.set_current<&qjs_example_t::take_required>("take_required");
		js.set_current<&qjs_example_t::echo_vec3>("echo_vec3");
		js.set_current<&qjs_example_t::echo_string_view>("echo_string_view");
		js.set_current<&qjs_example_t::sum_bytes>("sum_bytes");
		js.set_current<&qjs_example_t::forward_vector>("forward_vector");
		js.set_current<&qjs_example_t::forward_map>("forward_map");
		js.set_current<&qjs_example_t::forward_tuple>("forward_tuple");
		js.set_current<&qjs_example_t::variadic_sum>("variadic_sum");
		js.set_current_method<&qjs_example_t::raw_forward>("raw_forward");
		js.set_current_prop<&qjs_example_t::get_prop, &qjs_example_t::set_prop>("prop");
		js.set_current_prop<&qjs_example_t::get_prop>("readonly_prop");
		js.set_current_prop("lambda_prop",
			[](const qjs_example_t& self) { return self.value * 2; },
			[](qjs_example_t& self, int v) { self.value = v / 2; });
		js.set_current_overload<iris_overload_cast<int>(&qjs_example_t::overloaded)>("overloaded");
		js.set_current_overload<iris_overload_cast<int, int>(&qjs_example_t::overloaded)>("overloaded");
		js.set_current_overload<iris_overload_cast<int, const std::string&>(&qjs_example_t::overloaded)>("overloaded");
		js.set_current("static_lambda", [](int x) { return x * 3; });
#if USE_QUICKJS_COROUTINE
		js.set_current<&qjs_example_t::coro_add>("coro_add");
		js.set_current<&qjs_example_t::coro_fail>("coro_fail");
		js.set_current<&qjs_example_t::coro_void>("coro_void");
		js.set_current<&qjs_example_t::coro_detached>("coro_detached");
#endif
	}

	int accum(int d) noexcept { return value += d; }
	int take_by_value(qjs_example_t rhs) noexcept { return value += rhs.value; }
	int take_by_const_ref(const qjs_example_t& rhs) noexcept { return value += rhs.value; }
	int take_by_rvalue(qjs_example_t&& rhs) noexcept { return value += rhs.value; }
	int take_ptr(qjs_example_t* rhs) noexcept { return rhs != nullptr ? rhs->value : -1; }
	int take_required(js_t::required_t<qjs_example_t*> rhs) noexcept { return rhs.get()->value; }
	vec3_t echo_vec3(vec3_t v) noexcept { return vec3_t{ v.x + 1.0f, v.y + 2.0f, v.z + 3.0f }; }
	std::string echo_string_view(std::string_view sv) { return std::string("hi:") + std::string(sv); }

	int sum_bytes(js_t::bytes_view_t bv) noexcept {
		int s = 0;
		for (size_t i = 0; i < bv.size; i++) {
			s += bv.data[i];
		}
		return s;
	}

	std::vector<std::string> forward_vector(std::vector<std::string>&& v) {
		v.emplace_back("cpp");
		return std::move(v);
	}

	std::map<std::string, int> forward_map(std::map<std::string, int>&& m) {
		m["cpp"] = 42;
		return std::move(m);
	}

	std::tuple<int, std::string> forward_tuple(std::tuple<int, std::string>&& t) {
		std::get<0>(t) += 10;
		return std::move(t);
	}

	static int variadic_sum(js_t js, js_t::native_variadic_t args) {
		int s = 0;
		for (int i = 0; i < args.get_count(); i++) {
			s += args.get<int>(js, i);
		}
		return s;
	}

	static JSValue raw_forward(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) {
		return js_t::forward(ctx, this_val, argc, argv, &qjs_example_t::accum);
	}

	int overloaded() noexcept { return 1; }
	int overloaded(int x) noexcept { return 10 + x; }
	int overloaded(const std::string& s) noexcept { return 100 + static_cast<int>(s.size()); }

	std::string_view get_prop() const noexcept { return prop_value; }
	void set_prop(std::string&& s) { prop_value = std::move(s); }

#if USE_QUICKJS_COROUTINE
	iris_coroutine_t<js_t::optional_result_t<int>> coro_add(int a, int b) noexcept {
		co_await iris_switch(warpptr2);
		co_await iris_switch(warpptr);
		co_return a + b + value;
	}

	iris_coroutine_t<js_t::optional_result_t<int>> coro_fail(std::string msg) noexcept {
		co_await iris_switch(warpptr2);
		co_await iris_switch(warpptr);
		co_return js_t::result_error_t(std::move(msg));
	}

	iris_coroutine_t<> coro_void() noexcept {
		co_await iris_switch(warpptr2);
		co_await iris_switch(warpptr);
		value += 1000;
		co_return;
	}

	static iris_coroutine_t<int> coro_detached(int a, int b) noexcept {
		co_await iris_switch(warpptr2);
		co_await iris_switch(warpptr);
		co_return a + b;
	}
#endif

	int value = 10;
	const int const_value = 77;
	int value_as_const = 88;
	int begin_count = 0;
	int end_count = 0;
	std::string prop_value = "init";
};

// Cycle-GC test: C++ object holding a JS ref_t that may reference back to this C++ object
static std::atomic<int> g_cycle_node_live{ 0 };

struct cycle_node_t {
	cycle_node_t() { g_cycle_node_live.fetch_add(1, std::memory_order_relaxed); }
	~cycle_node_t() {
		// js_finalize already deref'd callback
		g_cycle_node_live.fetch_sub(1, std::memory_order_relaxed);
	}

	static constexpr const char* js_name(std::nullptr_t) noexcept { return "CycleNode"; }

	static void js_registar(js_t js, std::nullptr_t) {
		js.set_current_new<&js_t::place_new_object<cycle_node_t>>("create");
		js.set_current<&cycle_node_t::set_callback>("set_callback");
	}

	static void js_gc_mark(JSRuntime* rt, cycle_node_t* self, JS_MarkFunc* mark_func) {
		self->callback.mark(rt, mark_func);
	}

	static void js_finalize(JSRuntime* rt, JSValueConst, cycle_node_t* self) noexcept {
		if (self->callback.is_valid()) {
			JS_FreeValueRT(rt, self->callback.release());
		}
	}

	void set_callback(js_t js, js_t::ref_t&& fn) {
		if (callback.is_valid()) {
			js.deref(std::move(callback));
		}
		callback = std::move(fn);
	}

	js_t::ref_t callback;
};

static std::atomic<int> g_shared_live{ 0 };

struct proxy_owner_t {
	std::vector<int> vec = { 10, 20, 30 };
	const std::vector<int> const_vec = { 1, 2, 3 };
	std::map<std::string, int> dict = { { "a", 1 }, { "b", 2 } };
	std::queue<int> q;
	std::priority_queue<int> pq;

	proxy_owner_t() {
		q.push(100);
		q.push(200);
		pq.push(5);
		pq.push(15);
		pq.push(10);
	}

	static constexpr const char* js_name(std::nullptr_t) noexcept { return "ProxyOwner"; }

	static void js_registar(js_t js, std::nullptr_t) {
		js.set_current_new<&js_t::place_new_object<proxy_owner_t>>("create");
		js.set_current_proxy<&proxy_owner_t::vec>("vec");
		js.set_current_proxy<&proxy_owner_t::const_vec>("const_vec");
		js.set_current_proxy<&proxy_owner_t::dict>("dict");
		js.set_current_proxy<&proxy_owner_t::q>("q");
		js.set_current_proxy<&proxy_owner_t::pq>("pq");
	}
};

struct transfer_box_t {
	int id = 0;
	std::string label;

	transfer_box_t() = default;
	transfer_box_t(int i, std::string l) : id(i), label(std::move(l)) {}
	transfer_box_t(const transfer_box_t&) = default;
	transfer_box_t(transfer_box_t&& rhs) noexcept : id(rhs.id), label(std::move(rhs.label)) { rhs.id = -99; }

	static constexpr const char* js_name(std::nullptr_t) noexcept { return "TransferBox"; }

	static void js_registar(js_t js, std::nullptr_t) {
		js.set_current_new<&js_t::place_new_object<transfer_box_t, int, std::string>>("create");
		js.set_current<&transfer_box_t::id>("id");
		js.set_current<&transfer_box_t::label>("label");
	}
};

struct shared_item_t : js_t::shared_local_object_t<shared_item_t> {
	shared_item_t(int i = 0) : id(i) { g_shared_live.fetch_add(1, std::memory_order_relaxed); }
	~shared_item_t() { g_shared_live.fetch_sub(1, std::memory_order_relaxed); }

	static constexpr const char* js_name(std::nullptr_t) noexcept { return "SharedItem"; }

	static void js_registar(js_t js, std::nullptr_t) {
		js.set_current_new<&js_t::shared_new_object<shared_item_t, int>>("make", 7);
		js.set_current<&shared_item_t::id>("id");
		js.set_current<&shared_item_t::self_ptr>("self_ptr");
		js.set_current<&shared_item_t::take_shared>("take_shared");
	}

	shared_item_t* self_ptr() noexcept { return this; }
	int take_shared(js_t::shared_ref_t<shared_item_t> other) noexcept {
		return other ? other->id : -1;
	}

	int id = 0;
};

static void test_non_intrusive_and_basics(js_t js) {
	// Verify host opaque pointers remain untouched (non-intrusive guarantee)
	int host_ctx_sentinel = 12345;
	int host_rt_sentinel = 67890;
	JS_SetContextOpaque(js.get_context(), &host_ctx_sentinel);
	JS_SetRuntimeOpaque(js.get_runtime(), &host_rt_sentinel);

	// Re-wrap raw JSContext* on the fly
	js_t js2(js.get_context());
	js2.set_global("g_num", 42);
	js2.set_global("g_str", js2.make_string("hello %s", "quickjs"));
	js2.set_global("g_buf", js2.make_string([](auto& buf) { buf << "stream_" << "ok"; }));

	IRIS_ASSERT(js.get_global<int>("g_num").value() == 42);
	IRIS_ASSERT(js.get_global<std::string>("g_str").value() == "hello quickjs");
	IRIS_ASSERT(js.get_global<std::string>("g_buf").value() == "stream_ok");

	// Hidden registry is invisible to JS globalThis enumeration
	js.set_registry("secret_key", 999);
	IRIS_ASSERT(js.get_registry<int>("secret_key") == 999);
	auto enum_check = js.eval<bool>("Object.keys(globalThis).indexOf('__iris_quickjs_registry__') === -1");
	IRIS_ASSERT(enum_check && enum_check.value());

	// Table, array, with, once, for_each
	auto tbl = js.make_table([](js_t scoped) {
		scoped.set_current("a", 10);
		scoped.set_current("b", 20);
	});
	auto guard = js.ref_guard(tbl);
	IRIS_ASSERT(tbl.get<int>(js, "a").value() == 10);
	tbl.set(js, "c", 30);
	int sum = 0;
	tbl.for_each<int, std::string>(js, [&](const std::string&, int v) {
		sum += v;
		return false;
	});
	IRIS_ASSERT(sum == 60);

	// Host opaques still intact
	IRIS_ASSERT(JS_GetContextOpaque(js.get_context()) == &host_ctx_sentinel);
	IRIS_ASSERT(JS_GetRuntimeOpaque(js.get_runtime()) == &host_rt_sentinel);
	JS_SetContextOpaque(js.get_context(), nullptr);
	JS_SetRuntimeOpaque(js.get_runtime(), nullptr);
	printf("[PASS] test_non_intrusive_and_basics\n");
}

static void test_types_methods_properties_overloads(js_t js) {
	auto base_type = js.make_type<qjs_base_t>();
	auto ex_type = js.make_registry_type<qjs_example_t>(std::move(base_type));
	js.set_global("QjsExample", std::move(ex_type));

	auto compiled = js.load(R"(
		const a = new QjsExample(8); // env=2 + 8 = 10
		if (a.value !== 10) throw new Error("ctor failed: " + a.value);
		if (a.accum(5) !== 15) throw new Error("accum failed");
		if (a.base_value !== 100) throw new Error("base prop failed");
		if (a.base_func() !== 100) throw new Error("base method failed");
		if (a.base_bind(7) !== 112) throw new Error("base env bind failed");
		if (QjsExample.base_static(3) !== 13) throw new Error("base static env failed");
		if (QjsExample.static_lambda(4) !== 12) throw new Error("static lambda failed");

		// Properties & const enforcement
		a.prop = "updated";
		if (a.prop !== "updated") throw new Error("prop failed");
		let readonlyFailed = false;
		try { a.readonly_prop = "x"; } catch (e) { readonlyFailed = true; }
		if (!readonlyFailed) throw new Error("readonly_prop should throw");
		let constFailed = false;
		try { a.const_value = 1; } catch (e) { constFailed = true; }
		if (!constFailed) throw new Error("const_value should throw");
		let constWrapFailed = false;
		try { a.value_as_const = 1; } catch (e) { constWrapFailed = true; }
		if (!constWrapFailed) throw new Error("value_as_const should throw");

		// Lambda prop
		if (a.lambda_prop !== 30) throw new Error("lambda_prop get failed");
		a.lambda_prop = 40;
		if (a.value !== 20) throw new Error("lambda_prop set failed");

		// Overloads
		if (a.overloaded() !== 1) throw new Error("overload 0 failed");
		if (a.overloaded(5) !== 15) throw new Error("overload int failed");
		if (a.overloaded("abcd") !== 104) throw new Error("overload str failed");

		// Parameter passing forms (const ref, by value move, rvalue move, ptr, required)
		const b = QjsExample.create(3); // 2 + 3 = 5
		if (a.take_by_const_ref(b) !== 25) throw new Error("const_ref failed");
		if (b.value !== 5) throw new Error("const_ref should not move b");
		if (a.take_by_value(b) !== 30) throw new Error("by_value failed");
		if (b.value !== -1) throw new Error("by_value should move b");
		const c = new QjsExample(4); // 6
		if (a.take_by_rvalue(c) !== 36) throw new Error("rvalue failed");
		if (c.value !== -1) throw new Error("rvalue should move c");
		if (a.take_ptr(null) !== -1) throw new Error("null ptr failed");
		if (a.take_required(a) !== 36) throw new Error("required failed");
		let reqFailed = false;
		try { a.take_required(null); } catch (e) { reqFailed = true; }
		if (!reqFailed) throw new Error("required(null) should throw");

		// Traits, string_view, bytes_view, STL containers, variadic, raw_forward
		const v = a.echo_vec3([1, 2, 3]);
		if (v[0] !== 2 || v[1] !== 4 || v[2] !== 6) throw new Error("vec3 failed");
		if (a.echo_string_view("qjs") !== "hi:qjs") throw new Error("string_view failed");
		const u8 = new Uint8Array([1, 2, 3, 4]);
		if (a.sum_bytes(u8) !== 10) throw new Error("bytes_view failed");
		const fv = a.forward_vector(["a", "b"]);
		if (fv.length !== 3 || fv[2] !== "cpp") throw new Error("vector failed");
		const fm = a.forward_map({ x: 1 });
		if (fm.x !== 1 || fm.cpp !== 42) throw new Error("map failed");
		const ft = a.forward_tuple([5, "ok"]);
		if (ft[0] !== 15 || ft[1] !== "ok") throw new Error("tuple failed");
		if (QjsExample.variadic_sum(1, 2, 3, 4) !== 10) throw new Error("variadic failed");
		if (a.raw_forward(4) !== 40) throw new Error("raw_forward failed");
		if (!(a instanceof QjsExample)) throw new Error("instanceof failed");
		a.value;
	)");
	IRIS_ASSERT(compiled);
	auto res = js.call<int>(std::move(*compiled));
	if (!res) {
		fprintf(stderr, "JS error: %s\n", res.message.c_str());
	}
	IRIS_ASSERT(res && res.value() == 40);

	// Verify call_method with explicit `this`
	auto obj = js.make_registry_object<qjs_example_t>(10, 5);
	auto guard = js.ref_guard(obj);
	auto mres = js.call_method<int>(obj, "accum", 7);
	IRIS_ASSERT(mres && mres.value() == 22);
	IRIS_ASSERT(obj.get()->begin_count == 1 && obj.get()->end_count == 1);

	printf("[PASS] test_types_methods_properties_overloads\n");
}

static void test_gc_cycles_and_shared_objects(js_t js) {
	// 1. Cross-boundary cycle GC via js_gc_mark
	{
		auto node_type = js.make_type<cycle_node_t>();
		js.set_global("CycleNode", std::move(node_type));
		auto r = js.eval<void>(R"(
			(() => {
				const n = new CycleNode();
				n.set_callback(() => n); // cycle: JSObject(n) -> C++ ref_t -> closure -> JSObject(n)
			})();
		)");
		IRIS_ASSERT(r);
		JS_RunGC(js.get_runtime());
		IRIS_ASSERT(g_cycle_node_live.load() == 0);
	}

	// 2. shared_local_object_t identity preservation (===) & atomic refcount teardown
	{
		auto stype = js.make_registry_type<shared_item_t>();
		js.set_global("SharedItem", std::move(stype));

		auto s1 = js_t::make_shared<shared_item_t>(42);
		js.set_global("g_shared", s1);
		auto r = js.eval<bool>(R"(
			(() => {
				const a = g_shared;
				const b = a.self_ptr();
				const same = (a === b);
				const created = new SharedItem(); // env=7
				const ok = same && (a.take_shared(created) === 7) && (created.id === 7);
				g_shared = null;
				return ok;
			})();
		)");
		if (!r) {
			fprintf(stderr, "shared error: %s\n", r.message.c_str());
		}
		IRIS_ASSERT(r && r.value());
		s1 = nullptr;
		JS_RunGC(js.get_runtime());
		IRIS_ASSERT(g_shared_live.load() == 0);
	}

	printf("[PASS] test_gc_cycles_and_shared_objects\n");
}

static void test_proxy_views(js_t js) {
	auto ptype = js.make_registry_type<proxy_owner_t>();
	js.set_global("ProxyOwner", std::move(ptype));

	auto res = js.eval<bool>(R"(
		(() => {
			const o = new ProxyOwner();

			// Sequence proxy: 0-based index, negative index, length, for..of, spread, push/pop/insert/erase/resize/clone
			if (o.vec.length !== 3 || o.vec.size() !== 3) throw new Error("vec size");
			if (o.vec[0] !== 10 || o.vec[-1] !== 30 || o.vec.at(-2) !== 20) throw new Error("vec index");
			o.vec[1] = 25;
			o.vec.push_back(40);
			if (o.vec.length !== 4 || o.vec[3] !== 40) throw new Error("vec push_back");
			o.vec.insert(1, 15);
			o.vec.erase(2); // removes 25 -> [10, 15, 30, 40]
			const spread = [...o.vec];
			if (spread.length !== 4 || spread[0] !== 10 || spread[1] !== 15 || spread[2] !== 30 || spread[3] !== 40)
				throw new Error("vec spread: " + JSON.stringify(spread));
			let iterSum = 0;
			for (const x of o.vec) iterSum += x;
			if (iterSum !== 95) throw new Error("vec for..of sum");

			// Clone is independent owned copy
			const cloned = o.vec.clone();
			cloned.pop_back();
			if (cloned.length !== 3 || o.vec.length !== 4) throw new Error("vec clone independence");

			// Whole-container assignment from JS array and from proxy
			o.vec = [7, 8];
			if (o.vec.length !== 2 || o.vec[0] !== 7 || o.vec[1] !== 8) throw new Error("vec array assign");
			o.vec = cloned;
			if (o.vec.length !== 3 || o.vec[2] !== 30) throw new Error("vec proxy assign");

			// Const sequence proxy rejects mutation
			let constVecFailed = false;
			try { o.const_vec[0] = 99; } catch (e) { constVecFailed = true; }
			if (!constVecFailed) throw new Error("const_vec should reject write");
			if (o.const_vec[1] !== 2) throw new Error("const_vec read");

			// Map proxy: bracket read/write, delete, Object.keys, count/keys/values/items/insert/erase/clear
			if (o.dict["a"] !== 1 || o.dict.b !== 2 || o.dict.size() !== 2) throw new Error("dict read");
			o.dict["c"] = 3;
			if (o.dict.count("c") !== 1 || o.dict["c"] !== 3) throw new Error("dict write");
			const keys = Object.keys(o.dict);
			if (keys.length !== 3 || !keys.includes("c")) throw new Error("dict Object.keys");
			delete o.dict["a"];
			if (o.dict.count("a") !== 0 || o.dict.size() !== 2) throw new Error("dict delete");
			o.dict.insert("d", 4);
			o.dict.erase("b");
			if (o.dict.size() !== 2 || o.dict["d"] !== 4) throw new Error("dict insert/erase");
			o.dict = { k1: 11, k2: 22 };
			if (o.dict.size() !== 2 || o.dict["k2"] !== 22) throw new Error("dict whole assign");

			// Queue & heap proxies
			if (o.q.front() !== 100 || o.q.back() !== 200 || o.q.size() !== 2) throw new Error("queue read");
			o.q.push(300);
			o.q.pop();
			if (o.q.front() !== 200 || o.q.back() !== 300) throw new Error("queue push/pop");
			o.q = [5, 6];
			if (o.q.front() !== 5 || o.q.back() !== 6) throw new Error("queue assign");

			if (o.pq.top() !== 15 || o.pq.size() !== 3) throw new Error("heap read");
			o.pq.push(50);
			if (o.pq.top() !== 50) throw new Error("heap push");
			o.pq.pop();
			if (o.pq.top() !== 15) throw new Error("heap pop");

			// Owner GC anchoring: dropping `o` while keeping `o.vec` alive must remain valid
			let dangling = (() => {
				const temp = new ProxyOwner();
				temp.vec.push_back(999);
				return temp.vec;
			})();
			return dangling.at(-1) === 999;
		})();
	)");
	if (!res) {
		fprintf(stderr, "proxy error: %s\n", res.message.c_str());
	}
	IRIS_ASSERT(res && res.value());
	JS_RunGC(js.get_runtime());
	printf("[PASS] test_proxy_views\n");
}

static void test_encode_decode_and_cross_vm(js_t js) {
	// 1. encode / decode object with cycle
	{
		auto obj_ref = js.eval<js_t::ref_t>(R"(
			(() => {
				const root = { name: "cyclic", nums: [1, 2, 3] };
				root.self = root;
				return root;
			})();
		)");
		IRIS_ASSERT(obj_ref);
		auto guard = js.ref_guard(*obj_ref);
		auto encoded = js.encode(*obj_ref);
		IRIS_ASSERT(encoded && !encoded->empty());

		auto decoded = js.decode<js_t::ref_t>(*encoded);
		IRIS_ASSERT(decoded);
		js.set_global("__decoded", std::move(*decoded));
		auto ok = js.eval<bool>(R"(
			(() => {
				const r = __decoded;
				const pass = (r.name === "cyclic" && r.nums[2] === 3 && r.self === r);
				__decoded = null;
				return pass;
			})();
		)");
		IRIS_ASSERT(ok && ok.value());
	}

	// 2. Cross-Runtime transfer: cyclic JS graph, Uint8Array, C++ owned copy/move, shared_object_t view
	{
		JSRuntime* rt2 = JS_NewRuntime();
		JS_SetDumpFlags(rt2, JS_ABORT_ON_LEAKS);
		JSContext* ctx2 = JS_NewContext(rt2);
		{
			js_t js2(ctx2);

			auto t1 = js.make_registry_type<transfer_box_t>();
			js.set_global("TransferBox", std::move(t1));
			auto t2 = js2.make_registry_type<transfer_box_t>();
			js2.set_global("TransferBox", std::move(t2));

			auto s2 = js2.make_registry_type<shared_item_t>();
			js2.set_global("SharedItem", std::move(s2));

			// Cyclic JS object + Uint8Array + C++ owned box + shared view
			auto src_graph = js.eval<js_t::ref_t>(R"(
				(() => {
					const g = { text: "from_rt1", bytes: new Uint8Array([9, 8, 7]), box: new TransferBox(55, "hello") };
					g.loop = g;
					return g;
				})();
			)");
			IRIS_ASSERT(src_graph);
			auto guard1 = js.ref_guard(*src_graph);

			// Copy transfer
			auto copied = js.cross_transfer_variable<false>(js2, *src_graph);
			js2.set_global("__copied", std::move(copied));
			auto check_copy = js2.eval<bool>(R"(
				(() => {
					const g = __copied;
					const ok = (g.text === "from_rt1" && g.loop === g && g.bytes[0] === 9 && g.bytes[2] === 7 && g.box.id === 55 && g.box.label === "hello");
					__copied = null;
					return ok;
				})();
			)");
			IRIS_ASSERT(check_copy && check_copy.value());

			// Move transfer of owned C++ box
			auto moved_box = js.eval<js_t::ref_t>("new TransferBox(77, 'moved_str')");
			IRIS_ASSERT(moved_box);
			auto guard2 = js.ref_guard(*moved_box);
			auto dst_box = js.cross_transfer_variable<true>(js2, *moved_box);
			IRIS_ASSERT(moved_box->as<transfer_box_t*>(js)->id == -99); // moved-from in src VM
			IRIS_ASSERT(dst_box.as<transfer_box_t*>(js2)->id == 77);
			IRIS_ASSERT(dst_box.as<transfer_box_t*>(js2)->label == "moved_str");
			js2.deref(std::move(dst_box));

			// Cross-VM shared_object_t view (same underlying C++ object, refcount shared across runtimes!)
			auto shared = js_t::make_shared<shared_item_t>(321);
			auto src_shared = js.make_registry_object_view(shared.get());
			auto guard3 = js.ref_guard(src_shared);
			auto dst_shared = js.cross_transfer_variable<false>(js2, src_shared);
			IRIS_ASSERT(dst_shared.as<shared_item_t*>(js2) == shared.get());
			IRIS_ASSERT(dst_shared.as<shared_item_t*>(js2)->id == 321);
			js2.deref(std::move(dst_shared));
		}
		JS_FreeContext(ctx2);
		JS_FreeRuntime(rt2);
	}

	printf("[PASS] test_encode_decode_and_cross_vm\n");
}

#if USE_QUICKJS_COROUTINE
static void test_coroutines_and_early_vm_shutdown() {
	// Test 1: Full async/await + Promise.all + rejection + clean teardown
	{
		worker_t worker(2);
		workerptr = &worker;
		warp_t warp1(worker);
		warp_t warp2(worker);
		warpptr = &warp1;
		warpptr2 = &warp2;
		worker.start();

		JSRuntime* rt = nullptr;
		JSContext* ctx = nullptr;
		std::atomic<int> final_sum{ 0 };
		std::atomic<bool> caught_err{ false };
		std::atomic<int> final_val{ 0 };

		warp1.queue_routine([&]() {
			rt = JS_NewRuntime();
			JS_SetDumpFlags(rt, JS_ABORT_ON_LEAKS);
			ctx = JS_NewContext(rt);
			js_t js(ctx);

			auto base_type = js.make_type<qjs_base_t>();
			auto ex_type = js.make_registry_type<qjs_example_t>(std::move(base_type));
			js.set_global("QjsExample", std::move(ex_type));

			js.set_global("report_done", [&](int s, bool c, int v) {
				final_sum.store(s);
				caught_err.store(c);
				final_val.store(v);
				worker.terminate();
			});

			auto res = js.eval<void>(R"(
				(async () => {
					const ex = new QjsExample(8); // value = 10
					const [r1, r2] = await Promise.all([ex.coro_add(1, 2), ex.coro_add(3, 4)]);
					let caught = false;
					try {
						await ex.coro_fail("boom");
					} catch (e) {
						caught = String(e).includes("boom");
					}
					await ex.coro_void();
					report_done(r1 + r2, caught, ex.value);
				})();
			)");
			if (!res) {
				fprintf(stderr, "coro eval error: %s\n", res.message.c_str());
				IRIS_ASSERT(false);
			}
			js.execute_pending_jobs();
		});

		worker.join();
		JS_UpdateStackTop(rt);
		JS_FreeContext(ctx);
		JS_FreeRuntime(rt);

		IRIS_ASSERT(final_sum.load() == (13 + 17));
		IRIS_ASSERT(caught_err.load());
		IRIS_ASSERT(final_val.load() == 1010);
	}

	// Clean Test 2: Early VM shutdown while C++ coroutine is still in flight on warp2 (must not UAF or leak!)
	{
		worker_t worker(2);
		workerptr = &worker;
		warp_t warp1(worker);
		warp_t warp2(worker);
		warpptr = &warp1;
		warpptr2 = &warp2;
		worker.start();

		warp1.queue_routine([&]() {
			JSRuntime* rt = JS_NewRuntime();
			JS_SetDumpFlags(rt, JS_ABORT_ON_LEAKS);
			JSContext* ctx = JS_NewContext(rt);
			js_t js(ctx);

			auto base_type = js.make_type<qjs_base_t>();
			auto ex_type = js.make_registry_type<qjs_example_t>(std::move(base_type));
			js.set_global("QjsExample", std::move(ex_type));

			auto res = js.eval<void>(R"(
				(async () => {
					await QjsExample.coro_detached(1, 2);
				})();
			)");
			IRIS_ASSERT(res);
			// Immediately tear down VM while coro_detached is still switching on warp2!
			JS_FreeContext(ctx);
			JS_FreeRuntime(rt);
			worker.terminate();
		});

		worker.join();
	}

	printf("[PASS] test_coroutines_and_early_vm_shutdown\n");
}
#endif

int main(void) {
	setvbuf(stdout, nullptr, _IONBF, 0);
	{
		JSRuntime* rt = JS_NewRuntime();
		JS_SetDumpFlags(rt, JS_ABORT_ON_LEAKS);
		JSContext* ctx = JS_NewContext(rt);
		{
			js_t js(ctx);
			test_non_intrusive_and_basics(js);
			test_types_methods_properties_overloads(js);
			test_gc_cycles_and_shared_objects(js);
			test_proxy_views(js);
			test_encode_decode_and_cross_vm(js);
		}
		JS_FreeContext(ctx);
		JS_FreeRuntime(rt);
		IRIS_ASSERT(g_example_live_count.load() == 0);
	}

#if USE_QUICKJS_COROUTINE
	test_coroutines_and_early_vm_shutdown();
#endif

	printf("All QuickJS tests passed!\n");
	return 0;
}
