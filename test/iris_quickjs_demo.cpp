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

// Multi-VM concurrency demo: N independent QuickJS runtimes on N warps running in parallel across M worker threads,
// sharing an atomic shared_object_t and performing lock-free cross-VM RPC via encode()/decode() + Promise/C++20 coroutines
namespace qjs_multi_vm_demo {
	struct shared_counter_t : js_t::shared_object_t<shared_counter_t> {
		static std::atomic<int> live_count;
		std::atomic<int> total{ 0 };

		shared_counter_t() noexcept {
			live_count.fetch_add(1, std::memory_order_relaxed);
		}
		~shared_counter_t() noexcept {
			live_count.fetch_sub(1, std::memory_order_relaxed);
		}

		int add(int delta) noexcept {
			return total.fetch_add(delta, std::memory_order_acq_rel) + delta;
		}

		int get() const noexcept {
			return total.load(std::memory_order_acquire);
		}

		static constexpr const char* js_name(std::nullptr_t) noexcept {
			return "MultiVmSharedCounter";
		}

		static void js_registar(js_t js, std::nullptr_t) {
			js.set_current<&shared_counter_t::add>("add");
			js.set_current<&shared_counter_t::get>("get");
		}
	};

	std::atomic<int> shared_counter_t::live_count{ 0 };

	struct cluster_t;

	struct vm_slot_t {
		cluster_t* cluster = nullptr;
		int id = 0;
		JSRuntime* rt = nullptr;
		JSContext* ctx = nullptr;
		js_t::ref_t on_rpc;
		int local_handled = 0; // non-atomic: protected strictly by warps[id]
	};

	struct vm_node_t {
		vm_slot_t* slot = nullptr;

		static constexpr const char* js_name(std::nullptr_t) noexcept {
			return "MultiVmNode";
		}

		static void js_registar(js_t js, std::nullptr_t) {
			js.set_current<&vm_node_t::get_id>("get_id");
			js.set_current<&vm_node_t::rpc>("rpc");
			js.set_current<&vm_node_t::run_gc>("run_gc");
			js.set_current<&vm_node_t::finish>("finish");
			js.set_current<&vm_node_t::fail>("fail");
		}

		int get_id() const noexcept {
			return slot->id;
		}

		void run_gc() noexcept {
			JS_RunGC(slot->rt);
		}

		void fail(std::string_view msg) {
			fprintf(stderr, "quickjs multi-VM async error on VM %d: %.*s\n", slot->id, static_cast<int>(msg.size()), msg.data());
			IRIS_ASSERT(false);
		}

		iris_coroutine_t<js_t::optional_result_t<js_t::ref_t>> rpc(int target_id, js_t::ref_t payload);
		void finish();
	};

	struct cluster_t {
		static constexpr int vm_count = 4;
		static constexpr int tasks_per_vm = 8;
		static constexpr int rounds_per_task = 4;

		worker_t worker;
		std::vector<warp_t> warps;
		std::vector<vm_slot_t> vms;
		js_t::shared_ref_t<shared_counter_t> shared_counter;
		std::atomic<int> ready_vms{ 0 };
		std::atomic<int> finished_vms{ 0 };
		std::atomic<int> destroyed_vms{ 0 };
		std::atomic<int> total_replies{ 0 };

		cluster_t() : worker(4), vms(vm_count) {
			warps.reserve(vm_count);
			for (int i = 0; i < vm_count; ++i) {
				warps.emplace_back(worker);
				vms[i].cluster = this;
				vms[i].id = i;
			}
			shared_counter = js_t::make_shared<shared_counter_t>();
		}

		void schedule_shutdown() {
			for (int i = 0; i < vm_count; ++i) {
				// queue_routine_post guarantees teardown never runs inline inside node.finish()
				warps[i].queue_routine_post([this, i]() {
					vm_slot_t& vm = vms[i];
					if (vm.ctx != nullptr) {
						JS_UpdateStackTop(vm.rt);
						js_t js(vm.ctx);
						js.deref(std::move(vm.on_rpc));
						JS_FreeContext(vm.ctx);
						JS_FreeRuntime(vm.rt);
						vm.ctx = nullptr;
						vm.rt = nullptr;
					}
					if (destroyed_vms.fetch_add(1, std::memory_order_acq_rel) + 1 == vm_count) {
						worker.terminate();
					}
				});
			}
		}
	};

	iris_coroutine_t<js_t::optional_result_t<js_t::ref_t>> vm_node_t::rpc(int target_id, js_t::ref_t payload) {
		vm_slot_t* caller = slot;
		cluster_t* cluster = caller->cluster;
		IRIS_ASSERT(target_id >= 0 && target_id < cluster_t::vm_count);

		// 1. On caller VM's warp: serialize JS object to bytes and release caller ref before switching
		js_t caller_js(caller->ctx);
		auto encoded_req = caller_js.encode(payload);
		caller_js.deref(std::move(payload));
		if (!encoded_req) {
			co_return js_t::result_error_t(std::move(encoded_req.message));
		}
		std::string req_bytes = std::move(encoded_req.value());

		// 2. Switch to target VM's warp (mutually exclusive with all other tasks on target VM)
		warp_t* caller_warp = co_await iris_switch(&cluster->warps[target_id]);

		vm_slot_t& target = cluster->vms[target_id];
		target.local_handled++; // SAFE: serialized by warps[target_id]
		js_t target_js(target.ctx);
		auto decoded_req = target_js.decode<js_t::ref_t>(req_bytes);
		if (!decoded_req) {
			co_await iris_switch(caller_warp);
			co_return js_t::result_error_t(std::move(decoded_req.message));
		}

		auto reply = target_js.call<js_t::ref_t>(target.on_rpc, std::move(decoded_req.value()));
		if (!reply) {
			co_await iris_switch(caller_warp);
			co_return js_t::result_error_t(std::move(reply.message));
		}

		auto encoded_reply = target_js.encode(reply.value());
		target_js.deref(std::move(reply.value()));
		if (!encoded_reply) {
			co_await iris_switch(caller_warp);
			co_return js_t::result_error_t(std::move(encoded_reply.message));
		}
		std::string reply_bytes = std::move(encoded_reply.value());

		// 3. Switch back to caller VM's warp and decode reply into caller runtime
		co_await iris_switch(caller_warp);
		auto decoded_reply = js_t(caller->ctx).decode<js_t::ref_t>(reply_bytes);
		if (!decoded_reply) {
			co_return js_t::result_error_t(std::move(decoded_reply.message));
		}

		cluster->total_replies.fetch_add(1, std::memory_order_relaxed);
		co_return std::move(decoded_reply.value());
	}

	void vm_node_t::finish() {
		cluster_t* cluster = slot->cluster;
		if (cluster->finished_vms.fetch_add(1, std::memory_order_acq_rel) + 1 == cluster_t::vm_count) {
			cluster->schedule_shutdown();
		}
	}
}

static void test_multi_vm_concurrency() {
	using namespace qjs_multi_vm_demo;
	shared_counter_t::live_count.store(0, std::memory_order_relaxed);

	{
		cluster_t cluster;
		cluster.worker.start();

		for (int i = 0; i < cluster_t::vm_count; ++i) {
			cluster.warps[i].queue_routine([&cluster, i]() {
				vm_slot_t& vm = cluster.vms[i];
				vm.rt = JS_NewRuntime();
				JS_SetDumpFlags(vm.rt, JS_ABORT_ON_LEAKS);
				vm.ctx = JS_NewContext(vm.rt);
				js_t js(vm.ctx);

				auto counter_type = js.make_registry_type<shared_counter_t>();
				auto node_type = js.make_registry_type<vm_node_t>();
				auto counter_view = js.make_registry_object_view(cluster.shared_counter.get());
				js.set_global("shared_counter", std::move(counter_view));
				auto node_ref = js.make_registry_object<vm_node_t>();
				node_ref.get()->slot = &vm;
				js.set_global("node", std::move(node_ref));
				js.set_global("VM_ID", i);
				js.set_global("VM_COUNT", cluster_t::vm_count);
				js.set_global("TASKS_PER_VM", cluster_t::tasks_per_vm);
				js.set_global("ROUNDS_PER_TASK", cluster_t::rounds_per_task);
				js.deref(std::move(counter_type));
				js.deref(std::move(node_type));

				auto init_res = js.eval<void>(R"(
					globalThis.local_seq = 0;
					globalThis.on_rpc = function(msg) {
						globalThis.local_seq += 1;
						shared_counter.add(1);
						let s = 0;
						for (let k = 0; k < msg.items.length; ++k) {
							s += msg.items[k];
						}
						return {
							handled_by: VM_ID,
							from: msg.from,
							seq: msg.seq,
							sum: s,
							echo: msg.tag + ":ok"
						};
					};
				)");
				IRIS_ASSERT(init_res);
				vm.on_rpc = js.get_global<js_t::ref_t>("on_rpc").value();

				// Phase 2: once all VMs are initialized, launch concurrent cross-VM RPCs on all warps
				if (cluster.ready_vms.fetch_add(1, std::memory_order_acq_rel) + 1 == cluster_t::vm_count) {
					for (int j = 0; j < cluster_t::vm_count; ++j) {
						cluster.warps[j].queue_routine_post([&cluster, j]() {
							js_t vm_js(cluster.vms[j].ctx);
							auto run_res = vm_js.eval<void>(R"(
								(async () => {
									const jobs = [];
									for (let t = 1; t <= TASKS_PER_VM; ++t) {
										jobs.push((async (taskId) => {
											for (let r = 1; r <= ROUNDS_PER_TASK; ++r) {
												const target = (VM_ID + taskId + r) % VM_COUNT;
												const seq = taskId * 100 + r;
												shared_counter.add(2);
												const reply = await node.rpc(target, {
													from: VM_ID,
													seq,
													tag: "ping",
													items: [1, 2, seq]
												});
												if (reply.handled_by !== target || reply.from !== VM_ID ||
													reply.seq !== seq || reply.sum !== seq + 3 || reply.echo !== "ping:ok") {
													throw new Error("rpc reply mismatch");
												}
												if (r === 2) {
													node.run_gc();
												}
											}
										})(t));
									}
									await Promise.all(jobs);
									node.finish();
								})().catch((e) => {
									node.fail(String(e && e.stack ? e.stack : e));
								});
							)");
							if (!run_res) {
								fprintf(stderr, "quickjs multi-VM error on VM %d: %s\n", j, run_res.message.c_str());
								IRIS_ASSERT(false);
							}
							vm_js.execute_pending_jobs();
						});
					}
				}
			});
		}

		cluster.worker.join();
		std::vector<std::reference_wrapper<warp_t>> warp_refs;
		for (int i = 0; i < cluster_t::vm_count; ++i) {
			warp_refs.emplace_back(cluster.warps[i]);
		}
		while (warp_t::poll(warp_refs.begin(), warp_refs.end())) {
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}

		constexpr int expected_rpcs = cluster_t::vm_count * cluster_t::tasks_per_vm * cluster_t::rounds_per_task;
		IRIS_ASSERT(cluster.destroyed_vms.load(std::memory_order_acquire) == cluster_t::vm_count);
		IRIS_ASSERT(cluster.total_replies.load(std::memory_order_acquire) == expected_rpcs);
		// Each RPC adds 2 on caller + 1 on target = 3
		IRIS_ASSERT(cluster.shared_counter->get() == expected_rpcs * 3);

		int total_handled = 0;
		for (int i = 0; i < cluster_t::vm_count; ++i) {
			IRIS_ASSERT(cluster.vms[i].ctx == nullptr && cluster.vms[i].rt == nullptr);
			IRIS_ASSERT(cluster.vms[i].local_handled > 0);
			total_handled += cluster.vms[i].local_handled;
		}
		IRIS_ASSERT(total_handled == expected_rpcs);
	}

	IRIS_ASSERT(shared_counter_t::live_count.load(std::memory_order_acquire) == 0);
	printf("[PASS] test_multi_vm_concurrency\n");
}
#endif

namespace qjs_enum_test {
	enum class color_t {
		Red = 0,
		Green = 1,
		Blue = 2
	};

	enum legacy_mode_t : int {
		LegacyNeg = -3,
		LegacyZero = 0,
		LegacyPos = 7
	};

	enum unscoped_plain_t {
		PlainA = 0,
		PlainB = 1,
		PlainC = 2
	};

	enum class perm_t : uint32_t {
		None = 0,
		Read = 1u << 0,
		Write = 1u << 1,
		Exec = 1u << 2,
		ReadWrite = Read | Write,
		Admin = 1u << 16,
		HighBit = 1u << 31
	};

	inline constexpr perm_t operator|(perm_t a, perm_t b) noexcept {
		return static_cast<perm_t>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
	}

	enum class big_flags_t : uint64_t {
		Low = 1ULL << 0,
		Top63 = 1ULL << 63
	};

	inline constexpr big_flags_t operator|(big_flags_t a, big_flags_t b) noexcept {
		return static_cast<big_flags_t>(static_cast<uint64_t>(a) | static_cast<uint64_t>(b));
	}

	enum raw_flags_t : uint32_t {
		RawA = 1u << 0,
		RawB = 1u << 3
	};

	enum class sparse_code_t {
		CodeA = 1000,
		CodeB = 1020
	};

	enum class int_enum_t {
		First = 10,
		Second = 20
	};

	struct holder_t {
		color_t color = color_t::Red;
		perm_t perm = perm_t::None;
		std::map<color_t, int> color_scores;
		std::map<perm_t, int> perm_scores;
		std::vector<color_t> palette;

		static void js_registar(js_t js, std::nullptr_t) {
			js.set_current<&holder_t::color>("color");
			js.set_current<&holder_t::perm>("perm");
			js.set_current_proxy<&holder_t::color_scores>("color_scores");
			js.set_current_proxy<&holder_t::perm_scores>("perm_scores");
			js.set_current_proxy<&holder_t::palette>("palette");
		}
	};
}

namespace iris {
	template <>
	struct iris_enum_traits_t<qjs_enum_test::raw_flags_t> {
		static constexpr bool is_flags = true;
	};

	template <>
	struct iris_enum_traits_t<qjs_enum_test::sparse_code_t> {
		static constexpr int min = 1000;
		static constexpr int max = 1025;
	};

	template <>
	struct iris_enum_traits_t<qjs_enum_test::int_enum_t> {
		static constexpr bool is_string = false;
	};
}

static void test_enum_binding(js_t js) {
	using namespace qjs_enum_test;

	js.set_global("echo_color", [](color_t c) -> color_t { return c; });
	js.set_global("invalid_color", []() -> color_t { return static_cast<color_t>(99); });
	js.set_global("echo_legacy", [](legacy_mode_t m) -> legacy_mode_t { return m; });
	js.set_global("echo_plain", [](unscoped_plain_t p) -> unscoped_plain_t { return p; });
	js.set_global("echo_perm", [](perm_t p) -> perm_t { return p; });
	js.set_global("invalid_perm", []() -> perm_t { return static_cast<perm_t>(1u << 10); });
	js.set_global("echo_big64", [](big_flags_t f) -> big_flags_t { return f; });
	js.set_global("echo_raw_flags", [](raw_flags_t f) -> raw_flags_t { return f; });
	js.set_global("echo_sparse", [](sparse_code_t s) -> sparse_code_t { return s; });
	js.set_global("echo_int_enum", [](int_enum_t e) -> int_enum_t { return e; });

	js.set_global("sum_color_map", [](std::map<color_t, int> m) -> std::map<color_t, int> {
		for (auto& kv : m) {
			kv.second += 1;
		}
		return m;
	});
	js.set_global("echo_perm_map", [](std::map<perm_t, std::string> m) -> std::map<perm_t, std::string> {
		return m;
	});
	js.set_global("echo_color_vec", [](std::vector<color_t> v) -> std::vector<color_t> {
		return v;
	});
	js.set_global("echo_perm_vec", [](std::vector<perm_t> v) -> std::vector<perm_t> {
		return v;
	});
	js.set_global("echo_enum_tuple", [](std::tuple<color_t, perm_t> t) -> std::tuple<color_t, perm_t> {
		return t;
	});

	auto holder_type = js.make_type<holder_t>();
	auto holder = js.make_object<holder_t>(holder_type);
	holder->color_scores[color_t::Red] = 10;
	holder->perm_scores[perm_t::Read | perm_t::Write] = 77;
	holder->palette = { color_t::Red, color_t::Blue };
	js.set_global("enum_holder", holder);
	js.set_global("Color", js.make_enum<color_t>());
	js.set_global("ColorList", js.make_enum_list<color_t>());
	js.set_global("Perm", js.make_enum<perm_t>());
	js.set_global("PermList", js.make_enum_list<perm_t>());
	js.set_global("IntEnum", js.make_enum<int_enum_t>());
	js.set_global("IntEnumList", js.make_enum_list<int_enum_t>());

	// C++ ref_t get/set with enum keys
	auto obj = js.make_table([](js_t) {});
	obj.set(js, color_t::Green, 42);
	obj.set(js, perm_t::Read | perm_t::Admin, "ok");
	IRIS_ASSERT(obj.get<int>(js, color_t::Green).value() == 42);
	IRIS_ASSERT(obj.get<int>(js, "Green").value() == 42);
	IRIS_ASSERT(obj.get<std::string>(js, perm_t::Read | perm_t::Admin).value() == "ok");
	IRIS_ASSERT(obj.get<std::string>(js, "Read|Admin").value() == "ok");

	auto res = js.eval<void>(R"js(
		function assertEq(a, b, msg) {
			if (a !== b) throw new Error((msg || "assertEq failed") + ": " + String(a) + " !== " + String(b));
		}
		function assertThrows(fn, msg) {
			let threw = false;
			try { fn(); } catch (e) { threw = true; }
			if (!threw) throw new Error(msg || "expected throw");
		}

		// 1. Basic scoped enum: strict string round-trip
		assertEq(echo_color("Red"), "Red");
		assertEq(echo_color("Green"), "Green");
		assertEq(echo_color("Blue"), "Blue");
		assertEq(invalid_color(), null);

		assertThrows(() => echo_color("red"));
		assertThrows(() => echo_color("RED"));
		assertThrows(() => echo_color(" Red"));
		assertThrows(() => echo_color("Red "));
		assertThrows(() => echo_color("Yellow"));
		assertThrows(() => echo_color(""));
		assertThrows(() => echo_color(0));
		assertThrows(() => echo_color(1));
		assertThrows(() => echo_color(true));
		assertThrows(() => echo_color(["Red"]));
		assertThrows(() => echo_color(null));

		// 2. Unscoped enums
		assertEq(echo_legacy("LegacyNeg"), "LegacyNeg");
		assertEq(echo_legacy("LegacyZero"), "LegacyZero");
		assertEq(echo_legacy("LegacyPos"), "LegacyPos");
		assertThrows(() => echo_legacy(-3));
		assertThrows(() => echo_legacy("legacyneg"));

		assertEq(echo_plain("PlainA"), "PlainA");
		assertEq(echo_plain("PlainC"), "PlainC");
		assertThrows(() => echo_plain(0));
		assertThrows(() => echo_plain("PlainD"));

		// 3. Bitmask enum (Option C: "A | B" string + string Array)
		assertEq(echo_perm("None"), "None");
		assertEq(echo_perm(""), "None");
		assertEq(echo_perm([]), "None");
		assertEq(echo_perm("Read"), "Read");
		assertEq(echo_perm("Read|Write"), "Read|Write");
		assertEq(echo_perm(" Write | Read "), "Read|Write");
		assertEq(echo_perm("ReadWrite | Exec | Admin | HighBit"), "Read|Write|Exec|Admin|HighBit");
		assertEq(echo_perm(["HighBit", "Read", "Admin"]), "Read|Admin|HighBit");
		assertEq(echo_perm(["Read | Write", "Exec"]), "Read|Write|Exec");
		assertEq(invalid_perm(), null);

		assertThrows(() => echo_perm(0));
		assertThrows(() => echo_perm(1));
		assertThrows(() => echo_perm("read"));
		assertThrows(() => echo_perm("Read|Unknown"));
		assertThrows(() => echo_perm("|"));
		assertThrows(() => echo_perm("Read|"));
		assertThrows(() => echo_perm("|Write"));
		assertThrows(() => echo_perm("Read||Write"));
		assertThrows(() => echo_perm("Read | | Write"));
		assertThrows(() => echo_perm("   "));
		assertThrows(() => echo_perm(["Read", "bad"]));
		assertThrows(() => echo_perm(["Read", 1]));
		assertThrows(() => echo_perm(["Read", ""]));
		assertThrows(() => echo_perm({ Read: true }));

		// 4. 64-bit bitmask without 0 enumerator
		assertEq(echo_big64(""), "");
		assertEq(echo_big64([]), "");
		assertEq(echo_big64("Low | Top63"), "Low|Top63");
		assertEq(echo_big64(["Top63", "Low"]), "Low|Top63");
		assertThrows(() => echo_big64("None"));
		assertThrows(() => echo_big64(1));

		// 5. Explicit traits: is_flags, custom min/max, is_string=false opt-out
		assertEq(echo_raw_flags("RawB | RawA"), "RawA|RawB");
		assertEq(echo_raw_flags(["RawA", "RawB"]), "RawA|RawB");
		assertEq(echo_sparse("CodeA"), "CodeA");
		assertEq(echo_sparse("CodeB"), "CodeB");
		assertThrows(() => echo_sparse(1000));
		assertEq(echo_int_enum(10), 10);
		assertEq(echo_int_enum(20), 20);
		assertThrows(() => echo_int_enum("First"));

		// 6. Maps, vectors, tuples with enum keys & values
		const m = sum_color_map({ Red: 1, Blue: 5 });
		assertEq(m.Red, 2);
		assertEq(m.Blue, 6);
		assertThrows(() => sum_color_map({ Red: 1, InvalidColor: 2 }));
		assertThrows(() => sum_color_map({ 0: 1 }));

		const pm = echo_perm_map({ "Write | Read": "rw", Admin: "adm" });
		assertEq(pm["Read|Write"], "rw");
		assertEq(pm["Admin"], "adm");
		assertThrows(() => echo_perm_map({ "Read|Bad": "x" }));

		const cv = echo_color_vec(["Red", "Green", "Blue"]);
		assertEq(cv.length, 3);
		assertEq(cv[0], "Red");
		assertEq(cv[1], "Green");
		assertEq(cv[2], "Blue");
		assertThrows(() => echo_color_vec(["Red", "Bad"]));
		assertThrows(() => echo_color_vec(["Red", 1]));

		const pv = echo_perm_vec(["Read | Write", ["Exec", "Admin"]]);
		assertEq(pv.length, 2);
		assertEq(pv[0], "Read|Write");
		assertEq(pv[1], "Exec|Admin");
		assertThrows(() => echo_perm_vec(["Read", "Bad"]));

		const tup = echo_enum_tuple(["Green", ["Read", "Exec"]]);
		assertEq(tup[0], "Green");
		assertEq(tup[1], "Read|Exec");
		assertThrows(() => echo_enum_tuple(["Bad", "Read"]));
		assertThrows(() => echo_enum_tuple(["Green", "Bad"]));

		// 7. Object properties & proxy_view_t with enum keys & values
		assertEq(enum_holder.color, "Red");
		enum_holder.color = "Blue";
		assertEq(enum_holder.color, "Blue");
		assertThrows(() => { enum_holder.color = "Bad"; });
		assertThrows(() => { enum_holder.color = 0; });
		assertEq(enum_holder.color, "Blue");

		enum_holder.perm = ["Read", "HighBit"];
		assertEq(enum_holder.perm, "Read|HighBit");
		enum_holder.perm = "Exec | Write";
		assertEq(enum_holder.perm, "Write|Exec");
		assertThrows(() => { enum_holder.perm = "Write|Bad"; });
		assertEq(enum_holder.perm, "Write|Exec");

		// Map proxy with enum key
		assertEq(enum_holder.color_scores.Red, 10);
		assertEq(enum_holder.color_scores.Green, undefined);
		assertEq(enum_holder.color_scores.InvalidKey, undefined);
		enum_holder.color_scores.Green = 25;
		assertEq(enum_holder.color_scores.Green, 25);
		assertEq(Object.keys(enum_holder.color_scores).join(","), "Red,Green");
		assertThrows(() => { enum_holder.color_scores.InvalidKey = 5; });
		assertThrows(() => { enum_holder.color_scores[0] = 5; });

		// Map proxy with bitmask enum key
		assertEq(enum_holder.perm_scores["Read|Write"], 77);
		assertEq(enum_holder.perm_scores[" Write | Read "], 77);
		enum_holder.perm_scores["Admin | Exec"] = 99;
		assertEq(enum_holder.perm_scores["Exec|Admin"], 99);
		assertThrows(() => { enum_holder.perm_scores["Read|Bad"] = 1; });

		// Whole-container property assignment validates enum keys/values
		enum_holder.color_scores = { Blue: 88 };
		assertEq(enum_holder.color_scores.Blue, 88);
		assertEq(enum_holder.color_scores.Red, undefined);
		assertThrows(() => { enum_holder.color_scores = { Bad: 1 }; });
		assertEq(enum_holder.color_scores.Blue, 88);

		// Sequence proxy with enum elements
		assertEq(enum_holder.palette[0], "Red");
		assertEq(enum_holder.palette[1], "Blue");
		enum_holder.palette[1] = "Green";
		assertEq(enum_holder.palette[1], "Green");
		assertThrows(() => { enum_holder.palette[1] = "Bad"; });
		enum_holder.palette.push_back("Blue");
		assertEq(enum_holder.palette.length, 3);
		assertEq(enum_holder.palette[2], "Blue");
		assertThrows(() => { enum_holder.palette.push_back("Bad"); });

		// 8. make_enum and make_enum_list (frozen lookup object and ordered array)
		assertEq(Color.Red, "Red");
		assertEq(Color.Green, "Green");
		assertEq(Color.Blue, "Blue");
		assertEq(Color.NonExistent, undefined);
		assertEq(echo_color(Color.Green), Color.Green);
		assertEq(Object.isFrozen(Color), true);
		assertEq(Object.keys(Color).join(","), "Red,Green,Blue");
		assertThrows(() => { "use strict"; Color.Red = "Hacked"; });
		assertThrows(() => { "use strict"; Color.Yellow = "Yellow"; });
		assertEq(Color.Red, "Red");
		assertEq(Color.Yellow, undefined);

		assertEq(Array.isArray(ColorList), true);
		assertEq(Object.isFrozen(ColorList), true);
		assertEq(ColorList.length, 3);
		assertEq(ColorList.join(","), "Red,Green,Blue");
		const collected = [];
		for (const v of ColorList) collected.push(v);
		assertEq(collected.join(","), "Red,Green,Blue");
		assertThrows(() => { "use strict"; ColorList[0] = "Hacked"; });
		assertThrows(() => { "use strict"; ColorList.push("Yellow"); });
		assertEq(ColorList.length, 3);

		assertEq(Perm.None, "None");
		assertEq(Perm.Read, "Read");
		assertEq(Perm.HighBit, "HighBit");
		assertEq(Perm.ReadWrite, "Read|Write");
		assertEq(echo_perm(Perm.ReadWrite), Perm.ReadWrite);
		assertEq(Object.isFrozen(Perm), true);
		assertEq(PermList.length, 7);
		assertEq(PermList[0], "None");
		assertEq(PermList[1], "Read");
		assertThrows(() => { "use strict"; Perm.Read = "X"; });

		assertEq(IntEnum.First, 10);
		assertEq(IntEnum.Second, 20);
		assertEq(IntEnumList.length, 2);
		assertEq(IntEnumList[0], 10);
		assertEq(IntEnumList[1], 20);
		assertThrows(() => { "use strict"; IntEnum.First = 99; });
	)js");
	if (!res) {
		fprintf(stderr, "quickjs test_enum_binding error: %s\n", res.message.c_str());
		IRIS_ASSERT(false);
	}

	js.set_global("enum_holder", nullptr);
	js.deref(std::move(obj));
	js.deref(std::move(holder));
	js.deref(std::move(holder_type));
	printf("[PASS] test_enum_binding\n");
}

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
			test_enum_binding(js);
		}
		JS_FreeContext(ctx);
		JS_FreeRuntime(rt);
		IRIS_ASSERT(g_example_live_count.load() == 0);
	}

#if USE_QUICKJS_COROUTINE
	test_coroutines_and_early_vm_shutdown();
	test_multi_vm_concurrency();
#endif

	printf("All QuickJS tests passed!\n");
	return 0;
}
