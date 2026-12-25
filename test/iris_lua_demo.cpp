#include "../src/iris_lua.h"
#include "../src/iris_common.inl"
#include <map>
#include <chrono>
#include <cstdio>
#include <queue>
#include <string>
#include <vector>

#if USE_LUA_COROUTINE
#include "../src/iris_coroutine.h"
#endif
using namespace iris;

#if USE_LUA_COROUTINE
using worker_t = iris_async_worker_t<std::thread, std::function<void()>>;
using warp_t = iris_warp_t<worker_t>;

static warp_t* warpptr = nullptr;
static warp_t* warpptr2 = nullptr;
static worker_t* workerptr = nullptr;
#else
using warp_t = void;
#endif

using lua_t = iris_lua_t;

static void test_overload_cast(lua_t lua);
static void test_registry_types(lua_t lua);
static void test_functions(lua_t lua);
static void test_cross_vm(lua_t lua);
static void test_encode(lua_t lua);
static void test_bindings(lua_t lua);
static void test_coroutines(lua_t lua);
static void test_proxy_views(lua_t lua);
static void test_queue_faces(lua_t lua);
static void test_shared_elements(lua_t lua);
static void test_lua_p0_p1_regressions(lua_t lua);
static void test_enum_binding(lua_t lua);
static void test_multi_vm_concurrency();

struct vector3 {
	float x, y, z;
};

template <>
struct iris::iris_lua_traits_t<vector3> : std::true_type {
	using type = iris::iris_lua_traits_t<vector3>;

	static int lua_tostack(lua_State* L, vector3&& v) noexcept {
		lua_newtable(L);
		lua_pushnumber(L, v.z);
		lua_pushnumber(L, v.y);
		lua_pushnumber(L, v.x);
		lua_rawseti(L, -4, 1);
		lua_rawseti(L, -3, 2);
		lua_rawseti(L, -2, 3);
		return 1;
	}

	static vector3 lua_fromstack(lua_State* L, int index) noexcept {
		lua_pushvalue(L, index);
		lua_rawgeti(L, -1, 1);
		lua_rawgeti(L, -2, 2);
		lua_rawgeti(L, -3, 3);
		float x = (float)lua_tonumber(L, -3);
		float y = (float)lua_tonumber(L, -2);
		float z = (float)lua_tonumber(L, -1);
		lua_pop(L, 4);
		return vector3{ x, y, z };
	}
};

struct number_t {
	virtual ~number_t() {}
};

struct complex_t : number_t {
	double real = 0;
	double image = 0;
};

template <>
struct iris::iris_lua_traits_t<complex_t> : lua_t::traits_trivial_t<complex_t> {};

template <typename type_t>
struct crtp_t {
	void crtp_foo() {
		printf("CRTP foo()!\n");
	}

	int crtp_member = 5;
};

struct example_base_t : crtp_t<example_base_t> {
	template <typename traits_t>
	static void lua_registar(lua_t lua, traits_t) {
		lua.set_current<&example_base_t::crtp_foo, example_base_t>("crtp_foo");
		lua.set_current<&example_base_t::crtp_member, example_base_t>("crtp_member");
		lua.set_current<&example_base_t::base_value>("base_value");
		lua.set_current<&example_base_t::base_func>("base_func");
		lua.set_current<&example_base_t::base_bind_static>("base_bind_static", 1.0);
		lua.set_current<&example_base_t::base_bind>("base_bind", 1.0);
	}

	void base_bind(double value) {
		printf("base bind\n");
	}

	static void base_bind_static(double value) {
		printf("base bind static\n");
	}

	void base_func() {
		printf("base func\n");
	}

	static constexpr const char* lua_typename() noexcept {
		return "example_base_t";
	}

	static void lua_view_initialize(lua_t lua, int index, void* t) {
		example_base_t** p = (example_base_t**)t;
		p[1] = p[0];
		p[0] = (example_base_t*)(size_t)0x1234;
		printf("view initialize\n");
	}

	static void lua_view_finalize(lua_t lua, int index, void* p) {
		printf("view join\n");
	}

	static size_t lua_view_payload(lua_t lua, void* p) {
		printf("view payload\n");
		return sizeof(size_t);
	}

	static example_base_t* lua_view_extract(lua_t lua, int index, void* t) {
		example_base_t** p = (example_base_t**)t;
		printf("view extractor\n");
		return ((example_base_t**)p)[1];
	}

	int base_value = 2222;
};

static std::atomic<int> ref_count = 0;
struct example_t : example_base_t {
	example_t(float f, int v) noexcept {
		printf("custom constructor %f %d\n", f, v);
	}

	static void lua_registar(lua_t lua, std::nullptr_t) {
		lua.set_current_new<&lua_t::place_new_object<example_t, float, int>>("new", 1.4f);
		//lua.set_current_new<&lua_t::trivial_object_creator>("new_org", 1.4f);
		lua.set_current("lambda", [lua](int v) mutable {
			IRIS_ASSERT(v == 4);
			return 4;
		});
		lua.set_current<&example_t::value>("value");
		lua.set_current<iris_add_member_const(&example_t::value_as_const)> ("value_as_const");
		lua.set_current<&example_t::const_value>("const_value");
		lua.set_current<&example_t::accum_value>("accum_value");
		lua.set_current<&example_t::join_value>("join_value");
		lua.set_current<&example_t::join_value_by_value>("join_value_by_value");
		lua.set_current<&example_t::join_value_by_const_value>("join_value_by_const_value");
		lua.set_current<&example_t::join_value_by_const_ref>("join_value_by_const_ref");
		lua.set_current<&example_t::join_value_by_rvalue_ref>("join_value_by_rvalue_ref");
		lua.set_current<&example_t::join_value_required>("join_value_required");
		lua.set_current<&example_t::join_value_refptr>("join_value_refptr");
		lua.set_current<&example_t::join_value_required_refptr>("join_value_required_refptr");
		lua.set_current<&example_t::var>("var");
		lua.set_current<&example_t::get_value>("get_value");
		lua.set_current<&example_t::get_value_raw>("get_value_raw");
		lua.set_current<&example_t::get_value_raw_lambda>("get_value_raw_lambda");
		lua.set_current<&example_t::call>("call");
		lua.set_current<&example_t::forward_pair>("forward_pair");
		lua.set_current<&example_t::forward_tuple>("forward_tuple");
		lua.set_current<&example_t::forward_tuple_raw>("forward_tuple_raw");
		lua.set_current<&example_t::forward_map>("forward_map");
		lua.set_current<&example_t::forward_vector>("forward_vector");
		lua.set_current<&example_t::prime>("prime");
		lua.set_current<&example_t::get_vector3>("get_vector3");
		lua.set_current<&example_t::native_call>("native_call");
		lua.set_current<&example_t::native_call_noexcept>("native_call_noexcept");
		lua.set_current_overload<iris_overload_cast<int>(&example_t::overload_func)>("overload_func");
		lua.set_current_overload<iris_overload_cast<int, int>(&example_t::overload_func)>("overload_func");
		lua.set_current_prop<&example_t::get_prop_value, &example_t::set_prop_value>("prop_value");
#if USE_LUA_COROUTINE
		lua.set_current_overload<iris_overload_cast<iris::iris_coroutine_t<int>, const std::string&>(&example_t::coro_get_int)>("coro_get_int");
		lua.set_current_overload<iris_overload_cast<iris::iris_coroutine_t<int>, const std::string&, int>(&example_t::coro_get_int)>("coro_get_int");
		lua.set_current<&example_t::coro_get_none>("coro_get_none");
		lua.set_current<&example_t::mem_coro_get_int>("mem_coro_get_int");
		lua.set_current<&example_t::mem_coro_get_int_raw>("mem_coro_get_int_raw");
		lua.set_current<&example_t::mem_coro_temporaries>("mem_coro_temporaries");
#endif
	}

	static void lua_method_begin(lua_t lua, example_t* self, bool is_coroutine) {
		printf("lua_method_begin %d\n", is_coroutine);
	}

	static void lua_method_end(lua_t lua, example_t* self, bool is_coroutine) {
		printf("lua_coroutine_end %d\n", is_coroutine);
	}

	example_t() noexcept {}
	example_t(const example_t& rhs) noexcept {
		printf("copy construct!!\n");
		value = rhs.value;
	}
	example_t(example_t&& rhs) noexcept {
		printf("move construct!!\n");
		value = rhs.value;
	}

	static constexpr const char* lua_typename() noexcept {
		return "example_t";
	}

	template <typename init_t>
	static size_t lua_sizeof(init_t&& i) noexcept {
		return sizeof(example_t) + sizeof(void*);
	}

	int call(lua_t lua, lua_t::ref_t&& r, int value) {
		printf("call type %d\n", r.get_type(lua));
		auto result = lua.call<int>(r, value);
		lua.deref(std::move(r));

		return result.value_or(0);
	}

	static int native_call(lua_State* L) {
		printf("native call!\n");
		return 0;
	}

	static int native_call_noexcept(lua_State* L) noexcept {
		printf("native call noexcept!\n");
		return 0;
	}

	static void lua_initialize(lua_t lua, int index, example_t* p) {
		ref_count.fetch_add(1, std::memory_order_acquire);
		printf("initialize!\n");
	}

	static void lua_finalize(lua_State* L, int index, example_t* p) noexcept {
		printf("join!\n");
		ref_count.fetch_sub(1, std::memory_order_release);
	}

	int get_value() noexcept {
		return value;
	}

	int overload_func() {
		printf("overload 1\n");
		return 1;
	}

	int overload_func(int) {
		printf("overload 2\n");
		return 2;
	}

	static int get_value_raw(lua_State* L) {
		return lua_t::forward(L, &example_t::get_value);
	}

	static int get_value_raw_lambda(lua_State* L) {
		return lua_t::forward(L, [L](lua_t lua, example_t* t) {
			bool same = L == lua.get_state();
			IRIS_ASSERT(same);
			return t->get_value();
		});
	}

	void join_value(const example_t* rhs) noexcept {
		if (rhs != nullptr) {
			value += rhs->value;
		}
	}

	// verify cast_arg_type_t handles registered types uniformly across every
	// parameter form: by value, const by value, const reference, and rvalue ref.
	void join_value_by_value(example_t rhs) noexcept {
		value += rhs.value;
	}

	void join_value_by_const_value(const example_t rhs) noexcept {
		value += rhs.value;
	}

	void join_value_by_const_ref(const example_t& rhs) noexcept {
		value += rhs.value;
	}

	void join_value_by_rvalue_ref(example_t&& rhs) noexcept {
		value += rhs.value;
	}

	static lua_t::native_variadic_t var(lua_t lua, lua_t::native_variadic_t&& params) {
		printf("Variadic param count: %d, index: %d\n", params.get_count(), params.get_index());
		lua.native_push_variable(params.get_count());
		lua.native_push_variable(params.get_index());
		return lua_t::native_variadic_t(0);
	}

	void join_value_required(lua_t::required_t<example_t*>&& rhs) noexcept {
		printf("Required!\n");
		value += rhs.get()->value;
	}

	void join_value_required_refptr(lua_t&& lua, lua_t::required_t<lua_t::refptr_t<example_t>>&& rhs) noexcept {
		printf("Required ptr! \n");
		value += rhs.get().get()->value;
		lua.deref(std::move(rhs.get()));
	}

	void join_value_refptr(lua_t&& lua, lua_t::refptr_t<example_t>&& rhs) noexcept {
		auto guard = lua.ref_guard(rhs);
		if (rhs) {
			value += rhs->value;
		}
	}

	vector3 get_vector3(const vector3& input) noexcept {
		return input;
	}

	int accum_value(int init) noexcept {
		return value += init;
	}

	static std::tuple<int, std::string> forward_tuple(std::tuple<int, std::string>&& v) {
		std::get<0>(v) = std::get<0>(v) + 1;
		return v;
	}

	static int forward_tuple_raw(lua_State* L) {
		return lua_t::forward(L, &example_t::forward_tuple);
	}

	static std::pair<int, std::string> forward_pair(std::pair<int, std::string>&& v) {
		v.first += 1;
		return v;
	}

	std::map<std::string, int> forward_map(std::map<std::string, int>&& v) {
		v["abc"] = 123;
		return v;
	}

	std::vector<std::string> forward_vector(std::vector<std::string>&& v) {
		v.emplace_back("str");
		return std::move(v);
	}

	lua_t::ref_t prime(lua_t lua) {
		return lua.make_table([](lua_t lua) noexcept {
			lua.set_current("name", "prime");
			lua.set_current(1, 2);
			lua.set_current(2, 3);
			lua.set_current(3, 5);
		});
	}

#if USE_LUA_COROUTINE
	static iris::iris_coroutine_t<int> coro_get_int(const std::string& s) noexcept {
		co_return 1;
	}

	static iris::iris_coroutine_t<int> coro_get_int(const std::string& s, int) noexcept {
		co_return 2;
	}

	static iris::iris_coroutine_t<> coro_get_none() noexcept {
		workerptr->terminate();
		co_return;
	}

	iris::iris_coroutine_t<lua_t::optional_result_t<int>> mem_coro_get_int(iris_lua_t&& t, std::string&& s) noexcept {
		// co_return lua_t::result_error_t("test error 1");
		iris_lua_t tt = t;
		co_await iris::iris_switch(warpptr2);
		co_await iris::iris_switch(warpptr);
		tt.native_push_variable(1);
		// co_return lua_t::result_error_t("test error 2");
		co_return 2;
	}

	static int mem_coro_get_int_raw(lua_State* L) {
		return lua_t::forward(L, &example_t::mem_coro_get_int);
	}
		// Regression (2026-11-26): a coroutine method may push TEMPORARIES onto the
		// Lua stack before its first suspension (PaintsNow's LockStep::StepFrame
		// pushes the frame number and the input table for a nested bridge call).
		// The yield context used to be lua_gettop(L) AT YIELD TIME - too large by
		// the temporaries - so the resumed continuation computed a negative result
		// count, the VM raised "table overflow" and the caller received nothing.
		iris::iris_coroutine_t<lua_t::optional_result_t<int>> mem_coro_temporaries(iris_lua_t&& t) noexcept {
			lua_State* L = t.get_state();
			int top = lua_gettop(L);
			t.native_push_variable(101); // the temporaries, as a nested call's arguments would be
			t.native_push_variable(102);
			co_await iris::iris_switch(warpptr2);
			co_await iris::iris_switch(warpptr);
			lua_settop(L, top); // consumed before the method returns
			co_return 7;
		}
#endif

	std::string_view get_prop_value() const {
		return prop_value;
	}

	void set_prop_value(std::string&& value) {
		prop_value = std::move(value);
	}

	int value = 10;
	const int const_value = 0;
	int value_as_const = 2;
	std::string prop_value = "base prop value";
};

struct shared_data_t : std::enable_shared_from_this<shared_data_t> {
	static constexpr const char* lua_typename() noexcept {
		return "shared_data_t";
	}

	std::string data = "shared data";
};

template <typename type_t>
struct iris::iris_lua_traits_t<type_t, std::enable_if_t<std::is_base_of_v<std::enable_shared_from_this<type_t>, type_t>>> {
	using type = iris::iris_lua_traits_t<type_t>;
	static constexpr int lua_uservalue_count = 0;
	static_assert(alignof(std::weak_ptr<type_t>) <= alignof(type_t*), "Unexpected alignment.");

	static void lua_view_initialize(lua_t lua, int index, void* t) {
		type_t** p = reinterpret_cast<type_t**>(t);
		new (p + 1) std::weak_ptr<type_t>((*p)->weak_from_this());
	}

	static void lua_view_finalize(lua_t lua, int index, void* t) {
		type_t** p = reinterpret_cast<type_t**>(t);
		reinterpret_cast<std::weak_ptr<type_t>*>(p + 1)->~weak_ptr();
	}

	static size_t lua_view_payload(lua_t lua, void* p) {
		return sizeof(std::weak_ptr<type_t>);
	}

	static type_t* lua_view_extract(lua_t lua, int index, void* t) {
		type_t** p = reinterpret_cast<type_t**>(t);
		auto* ptr = reinterpret_cast<std::weak_ptr<type_t>*>(p + 1);
		return ptr->expired() ? nullptr : *p;
	}
};

static int error_handler(lua_State* L) {
	return lua_t::forward(L, [](std::string_view message) {
		printf("ERROR_HANDLER %s\n", message.data());
	});
}

static void use_expired(shared_data_t* t, shared_data_t* s) {
	printf("expired object: %p\nhold object: %p\n", t, s);
}

static void env_test(std::string title, std::string hi) {
	printf("env_test %s - %s\n", title.c_str(), hi.c_str());
}

struct shared_object_example_t : lua_t::shared_local_object_t<shared_object_example_t> {
	static void lua_registar(lua_t lua, std::nullptr_t) {
		lua.set_current<&shared_object_example_t::foo, shared_object_example_t>("foo");
		lua.set_current<&shared_object_example_t::other, shared_object_example_t>("other");
		lua.set_current_new<&lua_t::shared_new_object<shared_object_example_t, int>>("make", 2);
	}

	shared_object_example_t() : index(0) {}
	shared_object_example_t(int i) : index(i) {}

	~shared_object_example_t() {
		printf("shared_object_example_t destruct %d %p\n", index, this);
	}

	shared_object_example_t* foo(lua_t::shared_ref_t<shared_object_example_t> ptr, lua_t::required_t<lua_t::shared_ref_t<shared_object_example_t>> req, shared_object_example_t* ptr2) {
		printf("foo: %p\n", other.get());
		return this;
	}

	static constexpr const char* lua_typename() noexcept {
		return "shared_object_example_t";
	}

	lua_t::shared_ref_t<shared_object_example_t> other;
	int index;
};

struct shared_object_example_sub_t : shared_object_example_t {
	static constexpr const char* lua_typename() noexcept {
		return "shared_object_example_sub_t";
	}
};

struct test_overload_t {
	void foo() const {}
	void foo(int) const {}
	static void bar() noexcept {}
	static void bar(int) noexcept {}
};

static void test_overload_cast(lua_t lua) {
	constexpr auto castfoo = iris_overload_cast<void, int>(&test_overload_t::foo);
	constexpr auto castfoo2 = iris_overload_cast<void>(&test_overload_t::foo);
	//constexpr auto q = iris_overload_cast<void>(&test_overload_t::foo);
	static_assert(!std::is_same_v<decltype(castfoo), decltype(castfoo2)>);

	constexpr auto castbar = iris_overload_cast<void, int>(&test_overload_t::bar);
	constexpr auto castbar2 = iris_overload_cast<void>(&test_overload_t::bar);
	//constexpr auto q = iris_overload_cast<void>(&test_overload_t::bar);
	static_assert(!std::is_same_v<decltype(castbar), decltype(castbar2)>);
}

struct test_refl {
	int operator () (int a, double b) noexcept { return 1; }
};

static void test_registry_types(lua_t lua) {
	complex_t cpx;
	cpx.image = 1.0;
	cpx.real = 2.0;
	auto complex_type = lua.make_registry_type<complex_t>();
	auto get_type = lua.get_registry_type<complex_t>();
	lua.deref(std::move(get_type));
	lua.deref(std::move(complex_type));
	lua.set_global("test_complex", cpx);
	auto cpxget = lua.get_global<complex_t>("test_complex");
	lua.set_global("test_complex_view", lua.make_registry_object_view((number_t*)&cpx));

	test_refl functor;
	auto r1 = lua.set_global("test_reflection", functor);
	auto r2 = lua.set_global<&example_t::accum_value>("test_reflection2");

	auto print_table = lua.load("for i, v in pairs(...) do print(v) end");
	lua.call<void>(print_table, lua.call<lua_t::ref_t>(r1));
	lua.call<void>(print_table, lua.call<lua_t::ref_t>(r2));
	lua.deref(std::move(*print_table));

	auto shared_object_example_type = lua.make_registry_type<shared_object_example_t>();
	auto shared_ptr_instance = lua_t::shared_ref_t<shared_object_example_t>::make(1);
	lua.set_global("shared_ptrinstance", std::move(shared_ptr_instance));
	lua.call<void>(lua.load("function make_instance(type) return type.make() end"));
	auto from_make = lua.call<lua_t::shared_ref_t<shared_object_example_t>>(lua.get_global<lua_t::ref_t>("make_instance"), shared_object_example_type);
	IRIS_ASSERT(from_make.value());
	{
		auto instance_copy1 = lua.get_global<lua_t::shared_ref_t<shared_object_example_t>>("shared_ptrinstance").value();
		shared_object_example_t& ref_instance = *instance_copy1;
		printf("ref_instance %p\n", &ref_instance);

		auto casted = instance_copy1.cast_static<shared_object_example_sub_t>();
		auto instance_copy2 = instance_copy1;
		lua.set_global("shared_deref_auto", std::move(instance_copy1));

		auto instance_construct = lua_t::shared_ref_t<shared_object_example_t>::make(2);
		instance_construct->foo(nullptr, nullptr, nullptr);

		auto instance_offline = lua_t::shared_ref_t<shared_object_example_t>::make(3);
		lua.set_global("registry_instance", std::move(instance_offline));
		IRIS_ASSERT(lua.get_global<shared_object_example_t*>("registry_instance").value() != nullptr);
	
		{
			auto instance_offline2 = lua_t::shared_ref_t<shared_object_example_t>::make(4);
			lua.set_global("success_instance", lua.make_object_view(shared_object_example_type, instance_offline2.get()));
			IRIS_ASSERT(lua.get_global<shared_object_example_t*>("success_instance").value() != nullptr);
		}
	}

	lua.deref(std::move(shared_object_example_type));
	lua.set_global<&env_test>("env_test", "lua_env");
	lua.call<void>(lua.get_global<lua_t::ref_t>("env_test"), "extra");
	lua.set_global<&use_expired>("use_expired");
	std::shared_ptr<shared_data_t> expired_object = std::make_shared<shared_data_t>();
	std::shared_ptr<shared_data_t> hold_object = std::make_shared<shared_data_t>();
	auto shared_data_type = lua.make_type<shared_data_t>();
	lua.set_global("expired_instance", lua.make_object_view(shared_data_type, expired_object.get()));
	lua.set_global("hold_instance", lua.make_object_view(shared_data_type, hold_object.get()));
	lua.deref(std::move(shared_data_type));
	expired_object = nullptr;
	lua.call<void>(lua.load("use_expired(expired_instance, hold_instance)"));

	lua.deref(iris_lua_t::ref_t().once(lua, [](iris_lua_t lua) -> iris_lua_t::ref_t {
		return lua.make_table([](iris_lua_t lua) { lua.set_current("once", 1); });
	}).with(lua, [](iris_lua_t lua) {
		printf("once value = %d\n", lua.get_current<int>("once"));
	}));

	auto example_base_type = lua.make_type<example_base_t>();
	auto example_type = lua.make_registry_type<example_t>(std::move(example_base_type));
	// lua.cast_type(std::move(example_base_type), example_type);
	lua.set_global("example_t", std::move(example_type));
	lua.set_global("refstr", "shared_string_object");
	auto p = lua.get_global<lua_t::refview_t<std::string_view>>("refstr").value();
	std::map<int, lua_t::refview_t<std::string_view>> vv;
	vv[1234] = std::move(p);
	for (auto&& v : vv) {
		lua.deref(std::move(v.second));
	}
}

static void test_functions(lua_t lua) {
	struct lambda {
		lambda() {
			printf("lambda constructor!\n");
		}

		lambda(lambda&& l) noexcept {
			printf("lambda move constructor!\n");
		}
		
		lambda(const lambda&) = delete;

		~lambda() {
			printf("lambda destructor!\n");
		}

		int operator () () {
			return 3;
		}
	};

	auto result = lua.call<void>(lua.load("local function error_entry() error('must be error') end; local function error_entry2() error_entry() end; error_entry2()"));
	IRIS_ASSERT(!result);
	printf("Error with stack: %s\n", result.message.data());

	lua.set_global("fmt_string", lua.make_string("hello %s", "world!"));
	IRIS_ASSERT(lua.get_global<std::string>("fmt_string") == "hello world!");

	lua.set_global("fmt_string_lambda", lua.make_string([](auto&& buff) {
		buff << "hello world!";
	}));

	IRIS_ASSERT(lua.get_global<std::string>("fmt_string_lambda") == "hello world!");

	int capture = 2;
	lua.set_global("functor", [capture]() mutable noexcept {
		return capture;
	});
	int retcapture = lua.call<int>(lua.get_global<iris_lua_t::ref_t>("functor")).value();
	IRIS_ASSERT(retcapture == capture);

	lua.set_global("functor2", lambda());
	int retcapture2 = lua.call<int>(lua.get_global<iris_lua_t::ref_t>("functor2")).value();
	IRIS_ASSERT(retcapture2 == 3);
}

static void test_cross_vm(lua_t lua) {
	lua_State* T = luaL_newstate();
	luaL_openlibs(T);
	lua_t target(T);

	lua.native_push_variable([T](const char* text) mutable noexcept {
		printf("No metatable %s\n", text);
		return "no metatable";
	});

	lua.native_cross_transfer_variable<true>(target, -1);
	auto f = target.native_get_variable<lua_t::ref_t>(-1);
	target.native_pop_variable(1);
	target.call<void>(std::move(f), "transferred!");

	lua.native_push_variable(lua.load("print('transfer function')"));
	lua.native_cross_transfer_variable<true>(target, -1);
	auto ft = target.native_get_variable<lua_t::ref_t>(-1);
	target.native_pop_variable(1);
	target.call<void>(std::move(ft));

	auto call_result = target.call<void>(target.load("\n\
function test(a, b, c) \n\
	print('cross value ' .. b.value) \n\
	b:base_func() \n\
	b:base_bind() \n\
	b.base_bind_static() \n\
	b.prop_value = 'new prop value' \n\
	print('prop value: ' .. b.prop_value) \n\
	assert(b.prop_value == 'new prop value') \n\
	b:crtp_foo() \n\
	print('equal value ======== ' .. tostring(b == c)) \n\
	print('base value ======== ' .. tostring(b.base_value)) \n\
	print('cross ' .. tostring(a)) \n\
	print('lambda value ' .. b.lambda(4)) \n\
	print('cross value ' .. c.value) \n\
	c.value = 3333 \n\
	print('cross value ' .. c.value) \n\
	return a \n\
end\n\
function test2() \n\
	local a = { b = {}, text = 'text' } \n\
	a.b.self = a\n\
	return a \n\
end\n\
").value());
	if (!call_result) {
		fprintf(stderr, "Lua code error: %s\n", call_result.message.c_str());
		IRIS_ASSERT(false);
	}

	lua_t::ref_t test = target.get_global<lua_t::ref_t>("test").value();
	example_t existing_object;
	existing_object.value = 2222;
	auto temp_type = target.make_registry_type<example_t>();
	{
		temp_type.make_cast(target, target.make_type<example_base_t>());
	}

	auto call_result_property = target.call<void>(test, "existing", target.make_registry_object_view<example_t>(&existing_object), target.make_object_view<example_t>(temp_type, &existing_object));
	if (!call_result_property) {
		fprintf(stderr, "Lua code error: %s\n", call_result_property.message.c_str());
		IRIS_ASSERT(false);
	}

	target.deref(std::move(temp_type));
	IRIS_ASSERT(existing_object.value == 3333);
	existing_object.value = 2222;

	lua.native_push_variable(1234);
	lua.native_push_variable(lua.make_registry_object<example_t>());
	lua.native_push_variable(lua.make_object_view<example_t>(lua.make_type<example_t>(), &existing_object));
	lua.native_cross_transfer_variable<true>(target, -3);
	lua.native_cross_transfer_variable<true>(target, -2);
	lua.native_cross_transfer_variable<false>(target, -1);
	auto* g = target.native_get_variable<example_t*>(-1);
	lua.native_pop_variable(3);
	target.clear_registry_type<example_t>();

	int result = target.native_call(std::move(test), 3).value();
	IRIS_ASSERT(existing_object.value == 3333);
	int ret_val = target.native_get_variable<int>(-1);
	IRIS_ASSERT(ret_val == 1234);
	target.native_pop_variable(1);

	auto test2 = target.get_global<lua_t::ref_t>("test2");
	int result2 = target.native_call(std::move(test2), 0).value();
	target.native_cross_transfer_variable<true>(lua, -1);
	target.native_pop_variable(1);

	// a cycle through function upvalues must terminate at the depth guard
	// (nil on the target plus a systrap report) instead of exhausting the native stack
	{
		auto call_result_cycle = lua.call<void>(lua.load("\n\
	function make_cycle() \n\
		local a, b \n\
		a = function() return b end \n\
		b = function() return a end \n\
		return { a = a, b = b } \n\
	end\n").value());
		if (!call_result_cycle) {
			fprintf(stderr, "Lua code error: %s\n", call_result_cycle.message.c_str());
			IRIS_ASSERT(false);
		}

		// count the expected depth guard report instead of spilling it to stderr
		int systrap_hits = 0;
		lua_State* L = lua.get_state();
		lua_pushliteral(L, "__iris_systrap__");
		lua_pushlightuserdata(L, &systrap_hits);
		lua_pushcclosure(L, [](lua_State* S) -> int {
			++*static_cast<int*>(lua_touserdata(S, lua_upvalueindex(1)));
			return 0;
		}, 1);
		lua_rawset(L, LUA_REGISTRYINDEX);

		auto make_cycle = lua.get_global<lua_t::ref_t>("make_cycle");
		auto result_cycle = lua.native_call(std::move(make_cycle), 0);
		IRIS_ASSERT(result_cycle);
		lua.native_cross_transfer_variable<true>(target, -1);
		IRIS_ASSERT(lua_type(T, -1) == LUA_TTABLE);
		IRIS_ASSERT(systrap_hits > 0);
		target.native_pop_variable(1);
		lua.native_pop_variable(1);

		// drop the temporary systrap hook
		lua_pushliteral(L, "__iris_systrap__");
		lua_pushnil(L);
		lua_rawset(L, LUA_REGISTRYINDEX);
	}
	lua_close(T);

	auto call_result2 = lua.call<void>(lua.load("\n\
	function print2(a) \n\
		print(a.text) \n\
		assert(a.b.self == a) \n\
	end\n").value());

	if (!call_result2) {
		fprintf(stderr, "Lua code error: %s\n", call_result2.message.c_str());
		IRIS_ASSERT(false);
	}
}

static void test_encode(lua_t lua) {
	auto encode_text = lua.encode<std::string>("haha");
	auto decode_text = lua.decode<iris_lua_t::ref_t>(std::move(encode_text)).value();
	auto decode_textview = decode_text.as<std::string_view>(lua);
	IRIS_ASSERT(decode_textview == "haha");
	lua.deref(std::move(decode_text));

	auto complex = lua.make_table([](lua_t lua) {
		lua.set_current("key", "value");
		lua.set_current("recursion", "recursion");
		lua.set_current(1, true);
		lua.set_current(2, 2);
		lua.set_current("tab", lua.make_table([](lua_t lua) {
			lua.set_current("key2", lua.make_table([](lua_t) {}));
			lua.set_current(1, 6.0);
			lua.set_current(2, &error_handler);
			lua.set_current(3, lua.call<iris_lua_t::ref_t>(lua.load("local b = 1 return function () return tostring(b + 1) end")));
		}));
	});

	auto recursive_tab = complex.get<lua_t::ref_t>(lua, "tab");
	recursive_tab->set(lua, "recursive", recursive_tab);
	lua.deref(std::move(recursive_tab.value()));

	auto encode_complex = lua.encode<std::string>(std::move(complex), [](iris_lua_t lua, iris_queue_list_t<uint8_t>& bytes, int index, int type) {
		if (type == LUA_TFUNCTION) {
			if (lua_iscfunction(lua.get_state(), index)) {
				void* p = (void*)&error_handler;
				bytes.push(0);
				bytes.push(reinterpret_cast<const char*>(&p), reinterpret_cast<const char*>(&p) + sizeof(p));
				return true;
			} else {
				bytes.push(1);
				return false;
			}
		}

		return false;
	}, iris_queue_list_t<uint8_t>());

	auto decode_complex = std::move(lua.decode<iris_lua_t::ref_t>(std::move(encode_complex), [](iris_lua_t lua, const char*& from, const char* to, int type) {
		if (type == LUA_TFUNCTION) {
			if (*from++ == 0) {
				void* p = nullptr;
				memcpy(&p, from, sizeof(p));
				lua_pushcclosure(lua.get_state(), (lua_CFunction)p, 0);
				from += sizeof(p);
				return true;
			} else {
				return false;
			}
		} else {
			return false;
		}
	}).value());

	IRIS_ASSERT(decode_complex.get<std::string_view>(lua, "key") == "value");
	IRIS_ASSERT(decode_complex.get<bool>(lua, 1));
	IRIS_ASSERT(decode_complex.get<int>(lua, 2) == 2);
	auto decode_tab = decode_complex.get<lua_t::ref_t>(lua, "tab");
	IRIS_ASSERT(decode_tab->get<double>(lua, 1) == 6.0);
	auto decode_tab2 = decode_tab->get<lua_t::ref_t>(lua, "key2");
	IRIS_ASSERT(decode_tab2->get_type(lua) == LUA_TTABLE);

	lua.native_push_variable(decode_tab->get<lua_t::ref_t>(lua, 2));
	void* pfunc = (void*)lua_tocfunction(lua.get_state(), -1);
	IRIS_ASSERT(pfunc == error_handler);
	lua.native_pop_variable(1);

	IRIS_ASSERT(lua.call<std::string>(decode_tab->get<lua_t::ref_t>(lua, 3)).value() == "2");
	recursive_tab = decode_tab->get<lua_t::ref_t>(lua, "recursive");
	IRIS_ASSERT(recursive_tab->get_type(lua) == LUA_TTABLE);
	lua.native_push_variable(recursive_tab->get<lua_t::ref_t>(lua, "recursive"));
	lua.native_push_variable(std::move(recursive_tab.value()));
	IRIS_ASSERT(lua_rawequal(lua.get_state(), -1, -2));
	lua.native_pop_variable(2);

	lua.deref(std::move(decode_tab2.value()));
	lua.deref(std::move(decode_tab.value()));
	lua.deref(std::move(decode_complex));

	auto print2 = lua.get_global<lua_t::ref_t>("print2");
	lua.native_call(std::move(print2), 1);

	lua.native_push_variable(1234);
	int v = lua.native_get_variable<int>(-1);
	lua.native_pop_variable(1);
	IRIS_ASSERT(v == 1234);
}

static void test_bindings(lua_t lua) {
	lua_t::refptr_t<example_t> example = lua.make_object<example_t>(lua.get_global<lua_t::ref_t>("example_t"), example_t());
	example->value = 5;
	lua.deref(std::move(example));
	auto temp_tab = lua.make_table([](lua_t lua) {
		lua.set_current("first", 1);
	});

	lua.with(temp_tab, [](lua_t lua) {
		lua.set_current("second", 2);
	});

	lua.set_global("test_tab", std::move(temp_tab));

	auto call_result3 = lua.call<void>(lua.load("\
		print(_VERSION)\n\
		example_t.native_call() \n\
		example_t.native_call_noexcept() \n\
		local a = example_t.new(2)\n\
		local b = example_t.new(3)\n\
		b:overload_func() \n\
		b:overload_func(1) \n\
		b:base_func() \n\
		print('base value ' .. tostring(b.base_value)) \n\
		b:join_value_required(a)\n\
		--b:join_value_required()\n\
		b:join_value_required_refptr(a)\n\
		--b:join_value_required_refptr()\n\
		print(a.const_value)\n\
		local count, base = a.var(1, 2, 3)\n\
		print('lua base ' .. base .. ', count ' .. count)\n\
		b.value = 1\n\
		assert(b.value == 1)\n\
		assert(b:get_value_raw() == 1)\n\
		assert(b:get_value_raw_lambda() == 1)\n\
		local base2 = b.value\n\
		print(base2)\n\
		b:accum_value(1000)\n\
		local sum = 0\n\
		for i = 1, 10 do\n\
			sum = sum + a:accum_value(i)\n\
		end\n\
		b:join_value(a)\n\
		b:join_value_refptr(a)\n\
		b:join_value_by_value(a)\n\
		b:join_value_by_const_value(a)\n\
		b:join_value_by_const_ref(a)\n\
		b:join_value_by_rvalue_ref(a)\n\
		local p = a:call(function (v) return v + 1 end, 1)\n\
		print(p) \n\
		print(a:get_value())\n\
		print(b:get_value())\n\
		print(sum)\n\
		print(a.forward_tuple({1, 'tuple'})[1])\n\
		print(a.forward_tuple_raw({1, 'tuple'})[1])\n\
		print(a.forward_pair({2, 'pair'})[1])\n\
		print(a:forward_map({ type = 'map'})['abc'])\n\
		print(a:forward_vector({ '3', 4, '5' })[4])\n\
		local prime = a:prime()\n\
		print(prime.name)\n\
		for i = 1, #prime do\n\
			print(prime[i])\n\
		end\n\
		local t = a:get_vector3({11, 22, 33 })\n\
		for i = 1, #t do\n\
			print(t[i])\n\
		end\n").value());
	if (!call_result3) {
		fprintf(stderr, "Lua code error: %s\n", call_result3.message.c_str());
		IRIS_ASSERT(false);
	}

	auto tab = lua.make_table([](lua_t&& lua) {
		lua.set_current("key", "value");
		lua.set_current(1, "number");
		lua.set_current(2, 2);
	});

	tab.set(lua, "set", "newvalue");
	IRIS_ASSERT(*tab.get<int>(lua, 2) == 2);
	auto r = tab.get<lua_t::ref_t>(lua, 2);
	IRIS_ASSERT(r);
	IRIS_ASSERT((*r).as<int>(lua) == 2);
	IRIS_ASSERT(tab.size(lua) == 2);
	lua.deref(std::move(*r));

	tab.for_each<std::string_view, std::string_view>(lua, [](auto key, auto value) {
		printf("key = %s, value = %s\n", key.data(), value.data());
		return false;
	});
	lua.deref(std::move(tab));

	lua.set_global<&lua_error>("other_error");
	lua.set_registry<&lua_error>("other_error");
	// lua.native_push_variable<&lua_error>();
	// lua.load("a").set<&lua_error>(lua, "test");
	IRIS_ASSERT(!lua.load("err"));
	printf("Error message: %s\n", lua.load("err").message.c_str());
}

static void test_coroutines(lua_t lua) {
#if USE_LUA_COROUTINE
	worker_t worker(1);
	warp_t warp(worker);
	warp_t warp2(worker);

	workerptr = &worker;
	warpptr = &warp;
	warpptr2 = &warp2;
	worker.start();
	warp_t::preempt_guard_t preempt_guard(warp, 0);

#if LUA_VERSION_NUM <= 501
	// lua 5.1 do not accept yield from pcall
	auto call_result4 = lua.call<void>(lua.load("\n\
		local a = example_t.new(4)\n\
		local coro = coroutine.create(function() \n\
			print('coro get ' .. a.coro_get_int('hello')) \n\
			print('coro get ' .. a.coro_get_int('hello', 1)) \n\
			local x1, x2 = a:mem_coro_get_int('world') \n\
			print('memcoro get ' .. x1 .. ', ' .. x2) \n\
			print('memcoro get second ' .. a:mem_coro_get_int('world')) \n\
			print('memcoro get second ' .. a:mem_coro_get_int_raw('world')) \n\
			local r1, r2 = a:mem_coro_temporaries() \n\
			tempcoro_r1, tempcoro_r2 = r1, r2 print('tempcoro r1', r1, 'r2', r2) \n\
			a.coro_get_none()\n\
			print('coro finished')\n\
		end)\n\
		coroutine.resume(coro)\n").value());
#else
	auto call_result4 = lua.call<void>(lua.load("\n\
		local a = example_t.new(5)\n\
		local coro = coroutine.create(function() \n\
			local status, message = pcall(function() \n\
			print('coro get ' .. a.coro_get_int('hello')) \n\
			print('coro get ' .. a.coro_get_int('hello', 1)) \n\
			local x1, x2 = a:mem_coro_get_int('world') \n\
			print('memcoro get ' .. x1 .. ', ' .. x2) \n\
			print('memcoro get second ' .. a:mem_coro_get_int('world')) \n\
			print('memcoro get second ' .. a:mem_coro_get_int_raw('world')) \n\
			local r1, r2 = a:mem_coro_temporaries() \n\
			tempcoro_r1, tempcoro_r2 = r1, r2 print('tempcoro r1', r1, 'r2', r2) \n\
			end) \n\
			print(status, message) \n\
			a.coro_get_none()\n\
			print('coro finished')\n\
		end)\n\
		coroutine.resume(coro)\n").value());
#endif

	if (!call_result4) {
		fprintf(stderr, "Lua code error: %s\n", call_result4.message.c_str());
		IRIS_ASSERT(false);
	}

	warp.yield();
	worker.join();

	auto waiter = []() {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		return false;
	};

	while (warp_t::poll({ std::ref(warp), std::ref(warp2) })) {
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}

	// Regression: the temporaries pushed before the first suspension must not
	// cost the caller its return values (the yield context is the proxy's ENTRY
	// stack top, not the top at yield time)
	auto tempcoro_r1 = lua.get_global<int>("tempcoro_r1");
	auto tempcoro_r2 = lua.get_global<int>("tempcoro_r2");
	IRIS_ASSERT(tempcoro_r1 && tempcoro_r1.value() == 7);
	IRIS_ASSERT(!tempcoro_r2); // exactly one result: the continuation reports the real count
	preempt_guard.cleanup();
#endif
}

int main(void) {
	setvbuf(stdout, nullptr, _IONBF, 0);
	lua_State* L = luaL_newstate();
	luaL_openlibs(L);
	lua_t lua(L);

	test_overload_cast(lua);
	test_registry_types(lua);
	test_functions(lua);
	test_cross_vm(lua);
	test_encode(lua);
	test_bindings(lua);
	test_coroutines(lua);
	test_proxy_views(lua);
	test_queue_faces(lua);
	test_shared_elements(lua);
	test_lua_p0_p1_regressions(lua);
	test_enum_binding(lua);

	lua_close(L);
	IRIS_ASSERT(ref_count.load(std::memory_order_acquire) == 0);

	test_multi_vm_concurrency();
	return 0;
}

// proxy views: in-place member container binding
namespace proxy_test {

	struct account_t {
		std::vector<int> numbers;
		std::map<std::string, int> scores;
		const std::vector<std::string> tags = { "alpha", "beta", "gamma" };

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current_proxy<&account_t::numbers>("numbers");
			lua.set_current_proxy<&account_t::scores>("scores");
			lua.set_current_proxy<&account_t::tags>("tags"); // const member: read-only proxy
		}
	};

	// custom sequence container with an STL-shaped surface
	template <typename T>
	class my_array_t {
	public:
		using value_type = T;

		my_array_t() = default;

		size_t size() const { return data.size(); }
		bool empty() const { return data.empty(); }
		void clear() { data.clear(); }
		void resize(size_t n) { data.resize(n); }
		T& operator [] (size_t i) { return data[i]; }
		const T& operator [] (size_t i) const { return data[i]; }
		void push_back(const T& v) { data.push_back(v); }
		void pop_back() { data.pop_back(); }
		template <typename... args_t>
		void emplace_back(args_t&&... args) { data.emplace_back(std::forward<args_t>(args)...); }
		typename std::vector<T>::iterator begin() { return data.begin(); }
		typename std::vector<T>::iterator end() { return data.end(); }
		void erase(typename std::vector<T>::iterator it) { data.erase(it); }
		void insert(typename std::vector<T>::iterator it, const T& v) { data.insert(it, v); }

	private:
		std::vector<T> data;
	};

	// custom map-like container with key_type/mapped_type
	template <typename K, typename V>
	class my_dict_t {
	public:
		using key_type = K;
		using mapped_type = V;

		V& operator [] (const K& k) { return slots[k]; }
		typename std::map<K, V>::iterator find(const K& k) { return slots.find(k); }
		size_t count(const K& k) const { return slots.count(k); }
		size_t erase(const K& k) { return slots.erase(k); }
		size_t size() const { return slots.size(); }
		bool empty() const { return slots.empty(); }
		void clear() { slots.clear(); }
		typename std::map<K, V>::iterator begin() { return slots.begin(); }
		typename std::map<K, V>::iterator end() { return slots.end(); }

	private:
		std::map<K, V> slots;
	};

	struct holder_t {
		my_array_t<int> values;
		my_dict_t<std::string, int> lookup;

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current_proxy<&holder_t::values>("values");
			lua.set_current_proxy<&holder_t::lookup>("lookup");
		}
	};

	struct engine_t {
		int speed = 0;
		std::string name = "idle";
		int doubled_reads = 0;

		int get_speed() const noexcept { return speed; }
		void set_speed(int v) { speed = v; }

		std::string get_label() const { return name + "@" + std::to_string(speed); }

		int get_doubled() { ++doubled_reads; return speed * 2; }

		static void lua_registar(lua_t lua, std::nullptr_t) {
			// custom property: member function getter/setter pair
			lua.set_current_prop<&engine_t::get_speed, &engine_t::set_speed>("speed_rw");
			// read-only via member function (getter only)
			lua.set_current_prop<&engine_t::get_label>("label");
			// getter with side effects
			lua.set_current_prop<&engine_t::get_doubled, &engine_t::set_speed>("doubled");
			// free function getter/setter pair (first arg is the owner)
			lua.set_current_prop<&engine_t::free_get, &engine_t::free_set>("free_rw");

			// stateful functor getter/setter pair (captures scale)
			int scale = 3;
			lua.set_current_prop("scaled",
				[scale](const engine_t* e) { return e->speed * scale; },
				[scale](engine_t* e, int v) { e->set_speed(v / scale); });

			// read-only functor getter
			lua.set_current_prop("readonly_functor", [scale](engine_t* e) { return e->speed + scale; });
		}

		static std::string free_get(engine_t* e) { return e->name; }
		static void free_set(engine_t* e, std::string&& v) { e->name = std::move(v); }
	};

	static const char* proxy_lua_code = R"lua(
local m = getmetatable(a.numbers)

-- in-place element write: a.numbers[i] = v
a.numbers[1] = 5
a.numbers[2] = 7
assert(a.numbers[1] == 5 and a.numbers[2] == 7)
assert(#a.numbers == 3 and a.numbers[3] == 3)

-- negative index (from the end, lua convention)
assert(a.numbers[-1] == 3)
a.numbers[-1] = 33
assert(a.numbers[3] == 33)

-- methods via metatable only, data keys are never shadowed
m.push_back(a.numbers, 9)
assert(#a.numbers == 4 and a.numbers[4] == 9)
assert(a.numbers.push_back == nil) -- method not in data key space

m.insert(a.numbers, 1, 100)
assert(a.numbers[1] == 100 and #a.numbers == 5)
m.erase(a.numbers, 1)
assert(a.numbers[1] == 5 and #a.numbers == 4)
assert(m.size(a.numbers) == 4 and m.at(a.numbers, 2) == 7)
assert(m.empty(a.numbers) == false)

-- iteration without any iterator protocol
local sum = 0
for i = 1, #a.numbers do
	sum = sum + a.numbers[i]
end
assert(sum == 5 + 7 + 33 + 9)

-- clone: independent owned copy, still an operable proxy
local c = m.clone(a.numbers)
local cm = getmetatable(c)
assert(cm == m) -- same metatable / same lua face
m.push_back(c, 11)
assert(#c == 5 and #a.numbers == 4) -- owner unaffected
c[1] = 500
assert(a.numbers[1] == 5)

-- whole-container assignment: proxy payload -> member
a.numbers = c
assert(#a.numbers == 5 and a.numbers[1] == 500 and a.numbers[5] == 11)

-- whole-container assignment: lua table -> member
a.numbers = { 1, 2, 3 }
assert(#a.numbers == 3 and a.numbers[2] == 2)

-- map face
local sm = getmetatable(a.scores)
a.scores["alice"] = 10
a.scores["bob"] = 20
assert(a.scores["alice"] == 10 and #a.scores == 2)
assert(a.scores["carol"] == nil)
assert(sm.count(a.scores, "bob") == 1)

sm.insert(a.scores, "carol", 30)
assert(a.scores["carol"] == 30)

-- snapshot iteration (keys/values/items)
local keys = sm.keys(a.scores)
assert(#keys == 3 and keys[1] == "alice" and keys[3] == "carol")

local total = 0
for i, entry in ipairs(sm.items(a.scores)) do
	total = total + entry[2]
end
assert(total == 60)

sm.erase(a.scores, "bob")
assert(sm.count(a.scores, "bob") == 0 and #a.scores == 2)

-- data keys are never shadowed: store entries named like methods
a.scores["keys"] = 99
assert(a.scores["keys"] == 99) -- still data, not the method
assert(sm.count(a.scores, "keys") == 1)

-- const member: read-only proxy
local tm = getmetatable(a.tags)
assert(#a.tags == 3 and a.tags[2] == "beta")
local cloned = tm.clone(a.tags) -- clone of a const view is an owned copy
assert(#cloned == 3 and cloned[1] == "alpha")

local ok, err = pcall(function()
	a.tags[1] = "x" -- __newindex must not exist on a const proxy
end)
assert(not ok)

local ok2 = pcall(function()
	return a.numbers[100] -- out of range
end)
assert(not ok2)

-- custom containers with an STL-shaped surface behave like std containers here
local vm = getmetatable(h.values)
h.values[1] = 10
h.values[2] = 20
vm.push_back(h.values, 30)
assert(#h.values == 4 and h.values[1] == 10 and h.values[4] == 30)
vm.insert(h.values, 1, 5)
assert(h.values[1] == 5 and #h.values == 5)
vm.erase(h.values, 1)
assert(h.values[1] == 10 and #h.values == 4)
local cc = vm.clone(h.values)
vm.push_back(cc, 99)
assert(#cc == 5 and #h.values == 4)

local dm = getmetatable(h.lookup)
h.lookup["a"] = 1
h.lookup["b"] = 2
assert(#h.lookup == 2 and h.lookup["a"] == 1)
assert(dm.count(h.lookup, "b") == 1)
local ckeys = dm.keys(h.lookup)
assert(#ckeys == 2 and ckeys[1] == "a" and ckeys[2] == "b")

-- custom properties: member getter/setter pair
assert(e.speed_rw == 0)
e.speed_rw = 7
assert(e.speed_rw == 7 and e.label == "idle@7")

-- read-only property: assignment must fail
local pok = pcall(function() e.label = "x" end)
assert(not pok)

-- getter with side effects, sharing the setter
assert(e.doubled == 14)
e.doubled = 10
assert(e.doubled == 20 and e.speed_rw == 10)

-- free function getter/setter
assert(e.free_rw == "idle")
e.free_rw = "renamed"
assert(e.free_rw == "renamed" and e.label == "renamed@10")

-- wrong value type must error, not corrupt
local pok2 = pcall(function() e.speed_rw = {} end)
assert(not pok2)

-- stateful functor getter/setter (scale = 3)
assert(e.scaled == 30)
e.scaled = 36
assert(e.speed_rw == 12 and e.scaled == 36)

-- read-only functor getter
assert(e.readonly_functor == 15)
local pok3 = pcall(function() e.readonly_functor = 1 end)
assert(not pok3)

print("proxy demo passed")
)lua";

}

static void test_proxy_views(lua_t lua) {
	using namespace proxy_test;

	auto account_type = lua.make_registry_type<account_t>();
	auto holder_type = lua.make_registry_type<holder_t>();
	auto engine_type = lua.make_registry_type<engine_t>();

	// lua-owned host
	lua.set_global("a", lua.make_object<account_t>(account_type, account_t()));
	{
		auto a = lua.get_global<account_t*>("a").value();
		a->numbers = { 1, 2, 3 };
		a->scores["pre"] = 1;
		a->scores.erase("pre");
	}

	// custom-container host, pre-filled with 3 elements
	lua.set_global("h", lua.make_object<holder_t>(holder_type, holder_t()));
	{
		auto h = lua.get_global<holder_t*>("h").value();
		h->values.push_back(1);
		h->values.push_back(2);
		h->values.push_back(3);
	}

	// custom-property host
	lua.set_global("e", lua.make_object<engine_t>(engine_type, engine_t()));

	auto result = lua.call<void>(lua.load(proxy_lua_code));
	if (!result) {
		fprintf(stderr, "Lua code error: %s\n", result.message.c_str());
		IRIS_ASSERT(false);
	}

	// verify C++ side sees the mutations
	{
		auto a = lua.get_global<account_t*>("a").value();
		IRIS_ASSERT(a->numbers.size() == 3);
		IRIS_ASSERT(a->numbers[0] == 1 && a->numbers[1] == 2 && a->numbers[2] == 3);
		IRIS_ASSERT(a->scores.at("alice") == 10 && a->scores.at("carol") == 30);
		IRIS_ASSERT(a->scores.at("keys") == 99);
		IRIS_ASSERT(a->scores.size() == 3);

		auto h = lua.get_global<holder_t*>("h").value();
		IRIS_ASSERT(h->values.size() == 4 && (*h->values.begin()) == 10);
		IRIS_ASSERT(h->lookup["a"] == 1 && h->lookup["b"] == 2);

		auto e = lua.get_global<engine_t*>("e").value();
		IRIS_ASSERT(e->speed == 12 && e->doubled_reads == 2 && e->name == "renamed");
	}

	// C++-side owned host through a view
	{
		account_t host;
		host.numbers = { 7 };
		lua.set_global("b", lua.make_object_view(account_type, &host));
		auto result2 = lua.call<void>(lua.load("\n\
			b.numbers[1] = 8\n\
			getmetatable(b.numbers).push_back(b.numbers, 9)\n\
			assert(#b.numbers == 2 and b.numbers[1] == 8)\n"));
		if (!result2) {
			fprintf(stderr, "Lua code error: %s\n", result2.message.c_str());
			IRIS_ASSERT(false);
		}
		IRIS_ASSERT(host.numbers.size() == 2 && host.numbers[0] == 8 && host.numbers[1] == 9);
	}

	// force a full GC cycle: proxies must not crash and must release their anchors
	lua.call<void>(lua.load("collectgarbage('collect') collectgarbage('collect')"));

	lua.deref(std::move(engine_type));
	lua.deref(std::move(holder_type));
	lua.deref(std::move(account_type));
}

// queue/heap container faces
namespace queue_test {

	// host with the three queue-family members:
	// - std::queue: queue face with front/back/push/pop
	// - std::priority_queue: heap face with top/push/pop
	// - iris_queue_list_t: queue face (front == top, no back), move-only
	struct host_t {
		std::queue<int> fifo;
		std::priority_queue<int> heap;
		iris_queue_list_t<int> streaming;
		const std::queue<std::string> labels = std::queue<std::string>(std::deque<std::string>{ "alpha", "beta" });

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current_proxy<&host_t::fifo>("fifo");
			lua.set_current_proxy<&host_t::heap>("heap");
			lua.set_current_proxy<&host_t::streaming>("streaming");
			lua.set_current_proxy<&host_t::labels>("labels"); // const member: read-only proxy
		}
	};

	// minimal host holding a single move-only queue_list, for the cross-state test
	struct stream_host_t {
		iris_queue_list_t<int> stream;

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current_proxy<&stream_host_t::stream>("stream");
		}
	};

	static const char* queue_lua_code = R"lua(
local fm = getmetatable(a.fifo)
local hm = getmetatable(a.heap)
local sm = getmetatable(a.streaming)

-- std::queue face: push/front/back/pop/size/empty
fm.push(a.fifo, 10)
fm.push(a.fifo, 20)
fm.push(a.fifo, 30)
assert(#a.fifo == 3)
assert(fm.size(a.fifo) == 3 and fm.empty(a.fifo) == false)
assert(fm.front(a.fifo) == 10 and fm.back(a.fifo) == 30)

-- __len works; __index has no data keys for queue faces
assert(a.fifo[1] == nil)
assert(a.fifo.push == nil) -- methods are metatable-only

fm.pop(a.fifo)
assert(#a.fifo == 2 and fm.front(a.fifo) == 20)

-- clone: independent owned copy, same lua face
local fc = fm.clone(a.fifo)
fm.push(fc, 99)
assert(#fc == 3 and #a.fifo == 2) -- owner unaffected

-- whole-container assignment: lua table -> std::queue member (clear + push)
a.fifo = { 1, 2, 3, 4 }
assert(#a.fifo == 4 and fm.front(a.fifo) == 1 and fm.back(a.fifo) == 4)

-- whole-container assignment: proxy payload -> std::queue member
a.fifo = fc
assert(#a.fifo == 3 and fm.back(a.fifo) == 99)

-- element assignment must error on queue faces
local ok = pcall(function() a.fifo[1] = 5 end)
assert(not ok)

-- std::priority_queue face: push/top/pop
hm.push(a.heap, 5)
hm.push(a.heap, 9)
hm.push(a.heap, 2)
assert(#a.heap == 3)
assert(hm.top(a.heap) == 9)
assert(a.heap[1] == nil)
assert(hm.back == nil) -- heap face has no back

hm.pop(a.heap)
assert(hm.top(a.heap) == 5)

-- heap table assignment keeps heap order
a.heap = { 3, 1, 2 }
assert(hm.top(a.heap) == 3 and #a.heap == 3)

-- heap clone
local hc = hm.clone(a.heap)
hm.pop(hc)
assert(#hc == 2 and #a.heap == 3)

-- clear (drain loop for std containers)
hm.clear(a.heap)
assert(hm.empty(a.heap) == true and #a.heap == 0)

-- pop/front/top on empty must error
local ok2 = pcall(function() return hm.pop(a.heap) end)
assert(not ok2)
local ok3 = pcall(function() return hm.top(a.heap) end)
assert(not ok3)

fm.clear(a.fifo)
local ok4 = pcall(function() return fm.front(a.fifo) end)
assert(not ok4)

-- iris_queue_list_t face: front (== top), push, pop, no back
sm.push(a.streaming, 100)
sm.push(a.streaming, 200)
assert(#a.streaming == 2)
assert(sm.front(a.streaming) == 100)
assert(sm.back == nil)     -- queue_list has no back
assert(sm.clone == nil)    -- move-only container: clone entry is not registered

sm.pop(a.streaming)
assert(#a.streaming == 1 and sm.front(a.streaming) == 200)

-- clear is native on queue_list
sm.clear(a.streaming)
assert(sm.empty(a.streaming) == true)

local ok5 = pcall(function() return sm.front(a.streaming) end)
assert(not ok5)

-- data keys never shadow: queue face has no data key space at all
assert(a.streaming.foo == nil)

-- move-only: __set is not registered, a table write no-ops on the default __newindex
a.streaming = { 7, 8, 9 }
assert(sm.empty(a.streaming) == true and #a.streaming == 0)

-- element assignment must error on queue faces
local ok6 = pcall(function() a.streaming[1] = 5 end)
assert(not ok6)

-- multi-node: block_size / sizeof(int) = 256 elements per node, cross a node boundary
local big = 256 * 2 + 17
for i = 1, big do
	sm.push(a.streaming, i)
end
assert(#a.streaming == big)
assert(sm.size(a.streaming) == big)
assert(sm.front(a.streaming) == 1) -- FIFO head
for i = 1, big do
	assert(sm.front(a.streaming) == i)
	sm.pop(a.streaming)
end
assert(sm.empty(a.streaming) == true)

-- const member: read-only queue proxy (labels = {"alpha", "beta"})
local lm = getmetatable(a.labels)
assert(#a.labels == 2)
assert(lm.front(a.labels) == "alpha")
assert(lm.back(a.labels) == "beta")
assert(lm.push == nil and lm.pop == nil) -- not registered on const views

local ok7 = pcall(function() return lm.pop(a.labels) end)
assert(not ok7 or lm.pop == nil)

-- clone of a const view is an owned mutable copy of the payload
local lc = lm.clone(a.labels)
assert(#lc == 2 and getmetatable(lc).front(lc) == "alpha")

print("queue demo passed")
)lua";

}

static void test_queue_faces(lua_t lua) {
	using namespace queue_test;

	auto host_type = lua.make_registry_type<host_t>();

	lua.set_global("a", lua.make_object<host_t>(host_type, host_t()));

	auto result = lua.call<void>(lua.load(queue_lua_code));
	if (!result) {
		fprintf(stderr, "Lua code error: %s\n", result.message.c_str());
		IRIS_ASSERT(false);
	}

	// verify the C++ side sees the mutations
	{
		auto a = lua.get_global<host_t*>("a").value();
		// fifo was cleared by the empty-front test
		IRIS_ASSERT(a->fifo.empty());
		// heap was cleared
		IRIS_ASSERT(a->heap.empty());
		// streaming was cleared
		IRIS_ASSERT(a->streaming.empty());
	}

	// C++-side owned host through a view
	{
		host_t host;
		host.fifo.push(7);
		lua.set_global("b", lua.make_object_view(host_type, &host));
		auto result2 = lua.call<void>(lua.load("\n\
			local m = getmetatable(b.fifo)\n\
			m.push(b.fifo, 8)\n\
			assert(#b.fifo == 2 and m.front(b.fifo) == 7)\n\
			m.pop(b.fifo)\n\
			assert(#b.fifo == 1 and m.front(b.fifo) == 8)\n"));
		if (!result2) {
			fprintf(stderr, "Lua code error: %s\n", result2.message.c_str());
			IRIS_ASSERT(false);
		}
		IRIS_ASSERT(host.fifo.size() == 1 && host.fifo.front() == 8);
	}

	// C++-side view onto a move-only iris_queue_list_t: the proxy must address the
	// host's container in place, and front()/top() must agree (front() forwards top())
	{
		host_t host;
		lua.set_global("c", lua.make_object_view(host_type, &host));
		auto result3 = lua.call<void>(lua.load("\n\
			local m = getmetatable(c.streaming)\n\
			for i = 1, 5 do m.push(c.streaming, i * 10) end\n\
			assert(#c.streaming == 5)\n\
			assert(m.front(c.streaming) == 10)\n\
			m.pop(c.streaming)\n\
			assert(m.front(c.streaming) == 20 and #c.streaming == 4)\n"));
		if (!result3) {
			fprintf(stderr, "Lua code error: %s\n", result3.message.c_str());
			IRIS_ASSERT(false);
		}

		IRIS_ASSERT(host.streaming.size() == 4);
		// C++-side reads see exactly what Lua pushed, in FIFO order
		IRIS_ASSERT(host.streaming.front() == 20);
		IRIS_ASSERT(host.streaming.top() == 20); // front() forwards top()
		size_t expected = 20;
		for (auto&& v : host.streaming) {
			IRIS_ASSERT(v == static_cast<int>(expected));
			expected += 10;
		}
		IRIS_ASSERT(expected == 60);

		// Lua pushes again through the same view, then C++ drains it
		auto result4 = lua.call<void>(lua.load("\n\
			local m = getmetatable(c.streaming)\n\
			m.push(c.streaming, 99)\n\
			assert(m.front(c.streaming) == 20) -- FIFO head unchanged by the tail push\n\
			assert(#c.streaming == 5)\n"));
		if (!result4) {
			fprintf(stderr, "Lua code error: %s\n", result4.message.c_str());
			IRIS_ASSERT(false);
		}

		int drained[4] = { 0 };
		host.streaming.pop(drained, drained + 4);
		IRIS_ASSERT(drained[0] == 20 && drained[1] == 30 && drained[2] == 40 && drained[3] == 50);
		IRIS_ASSERT(host.streaming.front() == 99 && host.streaming.size() == 1);
	}

	// two lua states holding proxy views into the same C++ container:
	// the documented cross-warp shape (one side pushes, the other pops)
	{
		stream_host_t shared;

		lua_State* L2 = luaL_newstate();
		luaL_openlibs(L2);
		lua_t lua2(L2);
		auto stream_type = lua.make_registry_type<stream_host_t>();
		auto stream_type2 = lua2.make_registry_type<stream_host_t>();

		lua.set_global("p", lua.make_object_view(stream_type, &shared));
		lua2.set_global("q", lua2.make_object_view(stream_type2, &shared));

		// producer side: state 1 pushes
		auto r1 = lua.call<void>(lua.load("\n\
			local m = getmetatable(p.stream)\n\
			m.push(p.stream, 42)\n\
			m.push(p.stream, 43)"));
		IRIS_ASSERT(!!r1);

		// consumer side: state 2 observes the same container and pops
		auto r2 = lua2.call<void>(lua2.load("\n\
			local m = getmetatable(q.stream)\n\
			assert(#q.stream == 2 and m.front(q.stream) == 42)\n\
			m.pop(q.stream)\n\
			assert(#q.stream == 1 and m.front(q.stream) == 43)"));
		IRIS_ASSERT(!!r2);
		IRIS_ASSERT(shared.stream.size() == 1 && shared.stream.front() == 43);

		lua2.deref(std::move(stream_type2));
		lua.deref(std::move(stream_type));
		lua_close(L2);
	}

	// force a full GC cycle: proxies (incl. move-only queue_list views) must not crash
	lua.call<void>(lua.load("collectgarbage('collect') collectgarbage('collect')"));

	lua.deref(std::move(host_type));
}

// shared elements
namespace shared_element_test {

	struct node_t : lua_t::shared_local_object_t<node_t> {
		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current<&node_t::value>("value");
			lua.set_current<&node_t::bump>("bump");
		}

		void bump() { ++value; }

		int value = 0;
	};

	struct graph_t {
		std::vector<lua_t::shared_ref_t<node_t>> nodes;

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current_proxy<&graph_t::nodes>("nodes");
		}
	};

}

// verify vector<shared_ref_t<T>> elements nest correctly through a proxy:
// reads yield shared-object views, writes go through to the heap objects
static void test_shared_elements(lua_t lua) {
	using namespace shared_element_test;

	auto node_type = lua.make_registry_type<node_t>();
	auto graph_type = lua.make_registry_type<graph_t>();
	lua.set_global("g", lua.make_object<graph_t>(graph_type, graph_t()));
	{
		auto g = lua.get_global<graph_t*>("g").value();
		g->nodes.push_back(lua_t::shared_ref_t<node_t>::make());
		g->nodes[0]->value = 10;
	}

	auto result = lua.call<void>(lua.load(R"lua(
local m = getmetatable(g.nodes)
local n = g.nodes[1] -- shared view of the heap object
assert(n.value == 10)
n.value = 20 -- writes through, no copy
assert(g.nodes[1].value == 20)
n:bump()
assert(g.nodes[1].value == 21)

-- the view survives element copies and vector growth
m.push_back(g.nodes, n)
assert(#g.nodes == 2 and g.nodes[2].value == 21)
m.push_back(g.nodes, g.nodes[1])
assert(#g.nodes == 3 and g.nodes[3].value == 21)

-- whole-object assignment through the proxy
g.nodes[2] = g.nodes[1]
print("shared element demo passed")
)lua"));
	if (!result) {
		fprintf(stderr, "Lua code error: %s\n", result.message.c_str());
		IRIS_ASSERT(false);
	}

	{
		auto g = lua.get_global<graph_t*>("g").value();
		IRIS_ASSERT(g->nodes.size() == 3);
		IRIS_ASSERT(g->nodes[0]->value == 21 && g->nodes[2]->value == 21);
		IRIS_ASSERT(g->nodes[0].get() != nullptr);
	}

	// views collected: refcounts must return to the vector-held references
	lua.call<void>(lua.load("collectgarbage('collect') collectgarbage('collect')"));

	lua.deref(std::move(graph_type));
	lua.deref(std::move(node_type));
}

namespace lua_p0_regression_test {
	struct tracked_obj_t {
		int value = 0;
		bool moved_from = false;
		static inline int move_ctor_count = 0;
		static inline int copy_ctor_count = 0;
		static inline int dtor_count = 0;

		explicit tracked_obj_t(int v = 0) : value(v) {}
		tracked_obj_t(const tracked_obj_t& rhs) : value(rhs.value) { ++copy_ctor_count; }
		tracked_obj_t(tracked_obj_t&& rhs) noexcept : value(rhs.value) {
			rhs.moved_from = true;
			rhs.value = -1;
			++move_ctor_count;
		}
		~tracked_obj_t() { ++dtor_count; }

		int read_const_ref(const tracked_obj_t& rhs) const { return value + rhs.value; }
		int take_by_value(tracked_obj_t rhs) const { return value + rhs.value; }
		int take_by_rvalue(tracked_obj_t&& rhs) const { return value + rhs.value; }
		int ptr_arg(tracked_obj_t* rhs) const { return rhs ? rhs->value : -99; }

		int ov3() { return 0; }
		int ov3(int a) { return a; }
		int ov3(int a, int b) { return a + b; }
		int ov3(const std::string& s) { return static_cast<int>(s.size()); }

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current_new<&lua_t::place_new_object<tracked_obj_t, int>>("new");
			lua.set_current_new<&lua_t::place_new_object<tracked_obj_t, const tracked_obj_t&>>("from_ref");
			lua.set_current<&tracked_obj_t::value>("value");
			lua.set_current<&tracked_obj_t::moved_from>("moved_from");
			lua.set_current<&tracked_obj_t::read_const_ref>("read_const_ref");
			lua.set_current<&tracked_obj_t::take_by_value>("take_by_value");
			lua.set_current<&tracked_obj_t::take_by_rvalue>("take_by_rvalue");
			lua.set_current<&tracked_obj_t::ptr_arg>("ptr_arg");
			lua.set_current_overload<static_cast<int (tracked_obj_t::*)()>(&tracked_obj_t::ov3)>("ov3");
			lua.set_current_overload<static_cast<int (tracked_obj_t::*)(int)>(&tracked_obj_t::ov3)>("ov3");
			lua.set_current_overload<static_cast<int (tracked_obj_t::*)(int, int)>(&tracked_obj_t::ov3)>("ov3");
			lua.set_current_overload<static_cast<int (tracked_obj_t::*)(const std::string&)>(&tracked_obj_t::ov3)>("ov3");
		}
	};

	struct gc_shared_local_t : lua_t::shared_local_object_t<gc_shared_local_t> {
		static inline int live_count = 0;
		gc_shared_local_t() { ++live_count; }
		~gc_shared_local_t() { --live_count; }
		int id = 42;

		static lua_t::shared_ref_t<gc_shared_local_t> make_null(lua_t, gc_shared_local_t*) {
			return nullptr;
		}

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current<&gc_shared_local_t::id>("id");
			lua.set_current_new<&gc_shared_local_t::make_null>("make_null");
		}
	};

	struct base_cross_t {
		int base_tag() const { return 123; }
		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current<&base_cross_t::base_tag>("base_tag");
		}
	};

	struct derived_cross_t : base_cross_t {
		int extra = 456;
		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current<&derived_cross_t::extra>("extra");
		}
	};

#if USE_LUA_COROUTINE && LUA_VERSION_NUM >= 503
	struct coro_balance_obj_t {
		static inline std::atomic<int> begin_count = 0;
		static inline std::atomic<int> end_count = 0;
		static inline std::atomic<int> finished_count = 0;
		static inline warp_t* test_lua_warp = nullptr;
		static inline warp_t* test_bg_warp = nullptr;
		static inline worker_t* test_worker = nullptr;
		static inline int expected_finishes = 0;

		static void lua_method_begin(lua_t, coro_balance_obj_t*, bool is_coroutine) {
			if (is_coroutine) {
				begin_count.fetch_add(1, std::memory_order_relaxed);
			}
		}

		static void lua_method_end(lua_t, coro_balance_obj_t*, bool is_coroutine) noexcept {
			if (is_coroutine) {
				end_count.fetch_add(1, std::memory_order_relaxed);
			}
		}

		iris::iris_coroutine_t<int> async_op() noexcept {
			co_await iris::iris_switch(test_bg_warp);
			co_await iris::iris_switch(test_lua_warp);
			if (finished_count.fetch_add(1, std::memory_order_acq_rel) + 1 == expected_finishes) {
				test_lua_warp->queue_routine([]() {
					test_worker->terminate();
				});
			}
			co_return 42;
		}

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current_new<&lua_t::place_new_object<coro_balance_obj_t>>("new");
			lua.set_current<&coro_balance_obj_t::async_op>("async_op");
		}
	};
#endif

	static const char* return_null_cstr() { return nullptr; }
}

static void test_lua_p0_p1_regressions(lua_t lua) {
	using namespace lua_p0_regression_test;

	// 1. const T& must NOT move out of Lua object; by-value/T&& must check non-nil & non-view;
	//    3+ overloads must dispatch without infinite recursion; manual __gc must not double-destroy
	{
		tracked_obj_t::move_ctor_count = 0;
		tracked_obj_t::copy_ctor_count = 0;
		tracked_obj_t::dtor_count = 0;

		auto t_type = lua.make_registry_type<tracked_obj_t>();
		lua.set_global("tracked_obj_t", t_type);

		tracked_obj_t host_obj(55);
		lua.set_global("host_view", lua.make_object_view(t_type, &host_obj));

		auto r = lua.call<void>(lua.load(R"lua(
local a = tracked_obj_t.new(10)
local b = tracked_obj_t.new(20)

-- const T& must borrow by reference without moving
assert(a:read_const_ref(b) == 30)
assert(b.value == 20 and b.moved_from == false)

-- constructor taking const T& must also borrow and validate
local c = tracked_obj_t.from_ref(b)
assert(c.value == 20 and b.value == 20 and b.moved_from == false)
assert(not pcall(function() tracked_obj_t.from_ref(nil) end))
assert(not pcall(function() tracked_obj_t.from_ref(123) end))

-- passing nil / wrong type to by-value T, T&&, T*, const T& must error cleanly (no null deref)
assert(not pcall(function() a:take_by_value(nil) end))
assert(not pcall(function() a:take_by_value("bad") end))
assert(not pcall(function() a:take_by_rvalue(nil) end))
assert(not pcall(function() a:read_const_ref(nil) end))
assert(not pcall(function() a:ptr_arg("not_a_userdata") end))
assert(a:ptr_arg(nil) == -99)
assert(a:ptr_arg(b) == 20)

-- moving out of a C++ view must be rejected, while const T& on view succeeds
assert(a:read_const_ref(host_view) == 65)
assert(not pcall(function() a:take_by_value(host_view) end))
assert(not pcall(function() a:take_by_rvalue(host_view) end))

-- 4 overloads via set_current_overload (tests >= 3 overloads + string vs int disambiguation)
assert(a:ov3() == 0)
assert(a:ov3(7) == 7)
assert(a:ov3(7, 8) == 15)
assert(a:ov3("hello") == 5)
assert(not pcall(function() a.ov3(true) end)) -- invalid self rejected across all 4 overloads

-- by-value T and T&& move-construct from owned Lua userdata
assert(a:take_by_value(b) == 30)
assert(b.moved_from == true)
assert(a:take_by_rvalue(c) == 30)
assert(c.moved_from == true)

-- manual __gc(obj) must not double-destroy when Lua GC runs later
local d = tracked_obj_t.new(99)
getmetatable(d).__gc(d)
getmetatable(a).__gc(123) -- non-userdata safely ignored
d = nil
)lua").value());
		if (!r) {
			fprintf(stderr, "Lua p0 regression error: %s\n", r.message.c_str());
			IRIS_ASSERT(false);
		}
		IRIS_ASSERT(tracked_obj_t::move_ctor_count == 3); // take_by_value (2 moves) + take_by_rvalue (1 move); 0 moves for read_const_ref!
		IRIS_ASSERT(tracked_obj_t::copy_ctor_count == 1); // from_ref only

		int dtors_before_gc = tracked_obj_t::dtor_count;
		lua.set_global("host_view", nullptr);
		lua.call<void>(lua.load("collectgarbage('collect') collectgarbage('collect')").value());
		// d was already destroyed once manually, so collecting a,b,c adds 3 (not 4!)
		// Verify no crash and dtor_count is exact (a,b,c,d + 3 moved temporaries = 7)
		IRIS_ASSERT(tracked_obj_t::dtor_count == 7 && dtors_before_gc <= tracked_obj_t::dtor_count);

		lua.clear_registry_type<tracked_obj_t>();
		lua.deref(std::move(t_type));
	}

	// 2. Non-trivial capturing lambda must run __gc destructor
	{
		struct non_trivial_cap_t {
			int* counter;
			explicit non_trivial_cap_t(int* c) : counter(c) {}
			non_trivial_cap_t(const non_trivial_cap_t& rhs) : counter(rhs.counter) {}
			non_trivial_cap_t(non_trivial_cap_t&& rhs) noexcept : counter(rhs.counter) { rhs.counter = nullptr; }
			~non_trivial_cap_t() { if (counter) { ++(*counter); } }
		};

		int destroyed = 0;
		{
			non_trivial_cap_t cap(&destroyed);
			lua.set_global("gc_lambda", [c = std::move(cap)](int x) { return x + 1; });
		}
		IRIS_ASSERT(destroyed == 0);
		auto res = lua.call<int>(lua.get_global<lua_t::ref_t>("gc_lambda").value(), 41);
		IRIS_ASSERT(res && res.value() == 42);
		lua.set_global("gc_lambda", nullptr);
		lua.call<void>(lua.load("collectgarbage('collect') collectgarbage('collect')").value());
		IRIS_ASSERT(destroyed == 1);
	}

	// 3. Non-string Lua error object (and non-string __tostring) must not trigger lua_atpanic
	{
		auto r1 = lua.call<void>(lua.load("error({ code = 42 })").value());
		IRIS_ASSERT(!r1 && !r1.message.empty());

		auto r2 = lua.call<void>(lua.load("local t = setmetatable({}, { __tostring = function() return 12345 end }); error(t)").value());
		IRIS_ASSERT(!r2 && !r2.message.empty());
	}

	// 4. encode/decode Lua function capturing _ENV + corrupted/truncated decode stream rejection
	{
		auto fn = lua.call<lua_t::ref_t>(lua.load("local k = 7 return function(x) return tostring(x + k) end").value()).value();
		auto enc = lua.encode<std::string>(std::move(fn));
		IRIS_ASSERT(enc);
		auto dec = lua.decode<lua_t::ref_t>(enc.value());
		IRIS_ASSERT(dec);
		auto call_res = lua.call<std::string>(dec.value(), 35);
		IRIS_ASSERT(call_res && call_res.value() == "42");
		lua.deref(std::move(dec.value()));

		// Corrupted LUA_TFUNCTION length out of bounds -> clean error (no OOB read)
		std::string bad_func;
		bad_func.push_back(static_cast<char>(LUA_TFUNCTION));
		lua_Integer huge_len = 0x7FFFFFFF;
		bad_func.append(reinterpret_cast<const char*>(&huge_len), sizeof(huge_len));
		auto bad_res = lua.decode<lua_t::ref_t>(bad_func);
		IRIS_ASSERT(!bad_res);

		// Unknown tag -> clean error
		std::string bad_tag(1, static_cast<char>(0x7E));
		auto bad_tag_res = lua.decode<lua_t::ref_t>(bad_tag);
		IRIS_ASSERT(!bad_tag_res);
	}

	// 5. ref_t::for_each early break stack balance + rvalue overload + non-table safety; refvalue_t::operator==; null const char*
	{
		auto t = lua.make_table([](lua_t lua) {
			lua.set_current("a", 1);
			lua.set_current("b", 2);
			lua.set_current("c", 3);
		});
		int visited = 0;
		t.for_each<int, std::string_view>(lua, [&visited](std::string_view, int) {
			++visited;
			return true; // early break must pop both key and value
		});
		IRIS_ASSERT(visited == 1);

		// rvalue for_each compiles and runs
		int visited2 = 0;
		std::move(t).for_each<int, std::string_view>(lua, [&visited2](std::string_view, int) {
			++visited2;
			return false;
		}).deref(lua);
		IRIS_ASSERT(visited2 == 3);

		// refvalue_t::operator==
		lua_t::refvalue_t<int> rv1(LUA_REFNIL, 10);
		lua_t::refvalue_t<int> rv2(LUA_REFNIL, 10);
		lua_t::refvalue_t<int> rv3(LUA_REFNIL, 20);
		IRIS_ASSERT(rv1 == rv1 && rv1 == rv2 && !(rv1 == rv3));

		// null const char* -> nil
		lua.set_global<&return_null_cstr>("return_null_cstr");
		auto null_r = lua.call<void>(lua.load("assert(return_null_cstr() == nil)").value());
		IRIS_ASSERT(null_r);
	}

	// 6. shared_local_object_t actually collects on GC (no registry leak) + null shared_ref_t factory
	{
		gc_shared_local_t::live_count = 0;
		auto st = lua.make_registry_type<gc_shared_local_t>();
		lua.set_global("gc_shared_local_t", st);
		{
			auto obj = lua_t::shared_ref_t<gc_shared_local_t>::make();
			lua.set_global("sl_a", obj);
			lua.set_global("sl_b", obj);
		}
		IRIS_ASSERT(gc_shared_local_t::live_count == 1);
		auto eq_r = lua.call<void>(lua.load(R"lua(
assert(rawequal(sl_a, sl_b))
assert(sl_a.id == 42)
assert(not pcall(function() gc_shared_local_t.make_null() end))
sl_a = nil
sl_b = nil
collectgarbage('collect')
collectgarbage('collect')
)lua").value());
		if (!eq_r) {
			fprintf(stderr, "shared_local_object_t regression error: %s\n", eq_r.message.c_str());
			IRIS_ASSERT(false);
		}
		IRIS_ASSERT(gc_shared_local_t::live_count == 0);
		lua.clear_registry_type<gc_shared_local_t>();
		lua.deref(std::move(st));
	}

	// 7. proxy_view_t: wrong map key returns nil (no error); resize(3.5) rejected (does not wipe to 0)
	{
		auto acct_type = lua.make_registry_type<proxy_test::account_t>();
		lua.set_global("p0_acct", lua.make_object<proxy_test::account_t>(acct_type, proxy_test::account_t()));
		auto r = lua.call<void>(lua.load(R"lua(
local m = getmetatable(p0_acct.numbers)
m.clear(p0_acct.numbers)
m.push_back(p0_acct.numbers, 1)
m.push_back(p0_acct.numbers, 2)
m.push_back(p0_acct.numbers, 3)
assert(p0_acct.scores[999] == nil) -- non-string key on map<string,int> must return nil, not error
assert(not pcall(function() m.resize(p0_acct.numbers, 3.5) end))
assert(#p0_acct.numbers == 3)
)lua").value());
		if (!r) {
			fprintf(stderr, "proxy_view_t regression error: %s\n", r.message.c_str());
			IRIS_ASSERT(false);
		}
		lua.set_global("p0_acct", nullptr);
		lua.deref(std::move(acct_type));
	}

	// 8. cross_transfer_variable: cast_type base metatable chain preserved + copy vs move stub correctness
	{
		lua_State* T = luaL_newstate();
		luaL_openlibs(T);
		lua_t target(T);

		auto base_t = lua.make_registry_type<base_cross_t>();
		auto derived_t = lua.make_registry_type<derived_cross_t>(base_t);
		auto obj_ref = lua.make_object<derived_cross_t>(derived_t);

		lua.native_push_variable(obj_ref);
		lua.native_cross_transfer_variable<false>(target, -1); // copy transfer
		lua.native_pop_variable(1);
		target.set_global("x_derived", target.native_get_variable<lua_t::ref_t>(-1));
		target.native_pop_variable(1);

		auto xr = target.call<void>(target.load("assert(x_derived.extra == 456 and x_derived:base_tag() == 123)").value());
		if (!xr) {
			fprintf(stderr, "cross_transfer base chain error: %s\n", xr.message.c_str());
			IRIS_ASSERT(false);
		}

		lua.deref(std::move(obj_ref));
		lua.clear_registry_type<derived_cross_t>();
		lua.clear_registry_type<base_cross_t>();
		lua.deref(std::move(derived_t));
		lua.deref(std::move(base_t));
		lua_close(T);
	}

#if USE_LUA_COROUTINE && LUA_VERSION_NUM >= 503
	// 9. Calling a C++ coroutine method from non-yieldable Lua main thread must fail cleanly
	{
		auto r = lua.call<void>(lua.load("local a = example_t.new(1); a.coro_get_int('hi')").value());
		IRIS_ASSERT(!r && r.message.find("not yieldable") != std::string::npos);
	}
#endif

	// 10. shared_local_object_t: manual __gc must evict weak cache entry so re-pushing does not return a finalized zombie userdata
	{
		gc_shared_local_t::live_count = 0;
		auto st = lua.make_registry_type<gc_shared_local_t>();
		lua.set_global("gc_shared_local_t", st);
		{
			auto obj = lua_t::shared_ref_t<gc_shared_local_t>::make();
			lua.set_global("sl_a", obj);
			auto r1 = lua.call<void>(lua.load(R"lua(
assert(sl_a.id == 42)
getmetatable(sl_a).__gc(sl_a)
assert(getmetatable(sl_a) == nil)
)lua").value());
			if (!r1) {
				fprintf(stderr, "shared_local_object_t manual __gc error: %s\n", r1.message.c_str());
				IRIS_ASSERT(false);
			}
			// Re-pushing while finalized sl_a is still strongly referenced must allocate a fresh live view
			lua.set_global("sl_b", obj);
			lua.set_global("sl_c", obj);
			auto r2 = lua.call<void>(lua.load(R"lua(
assert(not rawequal(sl_a, sl_b))
assert(rawequal(sl_b, sl_c))
assert(getmetatable(sl_b) ~= nil and sl_b.id == 42)
sl_a = nil
sl_b = nil
sl_c = nil
collectgarbage('collect')
collectgarbage('collect')
)lua").value());
			if (!r2) {
				fprintf(stderr, "shared_local_object_t re-push after manual __gc error: %s\n", r2.message.c_str());
				IRIS_ASSERT(false);
			}
		}
		IRIS_ASSERT(gc_shared_local_t::live_count == 0);
		lua.clear_registry_type<gc_shared_local_t>();
		lua.deref(std::move(st));
	}

#if USE_LUA_COROUTINE && LUA_VERSION_NUM >= 503
	// 11. coro_token_t: lua_method_begin / lua_method_end must stay strictly balanced across
	//     normal async completion, illegal manual coroutine.resume, and external coroutine.close
	{
		coro_balance_obj_t::begin_count.store(0, std::memory_order_relaxed);
		coro_balance_obj_t::end_count.store(0, std::memory_order_relaxed);
		coro_balance_obj_t::finished_count.store(0, std::memory_order_relaxed);

		worker_t worker(1);
		warp_t lua_warp(worker);
		warp_t bg_warp(worker);
		coro_balance_obj_t::test_lua_warp = &lua_warp;
		coro_balance_obj_t::test_bg_warp = &bg_warp;
		coro_balance_obj_t::test_worker = &worker;
#if LUA_VERSION_NUM >= 504
		coro_balance_obj_t::expected_finishes = 3;
#else
		coro_balance_obj_t::expected_finishes = 2;
#endif
		worker.start();
		warp_t::preempt_guard_t preempt_guard(lua_warp, 0);

		auto cb_type = lua.make_registry_type<coro_balance_obj_t>();
		lua.set_global("coro_balance_obj_t", cb_type);

		auto r = lua.call<void>(lua.load(R"lua(
local obj = coro_balance_obj_t.new()
coro_balance_result = 0

-- Case A: normal async completion
local co_ok = coroutine.create(function()
	coro_balance_result = obj:async_op()
end)
assert(coroutine.resume(co_ok))

-- Case B: illegal manual coroutine.resume while suspended in yieldk
local co_manual = coroutine.create(function()
	obj:async_op()
end)
assert(coroutine.resume(co_manual))
local ok_m, err_m = coroutine.resume(co_manual)
assert(not ok_m and tostring(err_m):find("Cannot manually resume", 1, true) ~= nil)

-- Case C (Lua 5.4+): external coroutine.close while suspended in yieldk
if coroutine.close then
	local co_closed = coroutine.create(function()
		obj:async_op()
	end)
	assert(coroutine.resume(co_closed))
	local ok_c = coroutine.close(co_closed)
	assert(ok_c)
end
)lua").value());
		if (!r) {
			fprintf(stderr, "coro_token_t balance regression error: %s\n", r.message.c_str());
			IRIS_ASSERT(false);
		}

		lua_warp.yield();
		worker.join();
		while (warp_t::poll({ std::ref(lua_warp), std::ref(bg_warp) })) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		preempt_guard.cleanup();

		IRIS_ASSERT(lua.get_global<int>("coro_balance_result").value_or(0) == 42);
		IRIS_ASSERT(coro_balance_obj_t::finished_count.load(std::memory_order_acquire) == coro_balance_obj_t::expected_finishes);
		IRIS_ASSERT(coro_balance_obj_t::begin_count.load(std::memory_order_acquire) == coro_balance_obj_t::expected_finishes);
		IRIS_ASSERT(coro_balance_obj_t::end_count.load(std::memory_order_acquire) == coro_balance_obj_t::expected_finishes);

		lua.set_global("coro_balance_result", nullptr);
		lua.set_global("coro_balance_obj_t", nullptr);
		lua.clear_registry_type<coro_balance_obj_t>();
		lua.deref(std::move(cb_type));
		coro_balance_obj_t::test_lua_warp = nullptr;
		coro_balance_obj_t::test_bg_warp = nullptr;
		coro_balance_obj_t::test_worker = nullptr;
	}
#endif

	printf("lua p0/p1 regressions passed!\n");
}

// multi-VM concurrency demo: N independent Lua VMs on N warps running in parallel across M worker threads,
// sharing an atomic shared_object_t and performing lock-free cross-VM RPC via encode()/decode() + C++20 coroutines
namespace lua_multi_vm_demo {
#if USE_LUA_COROUTINE && LUA_VERSION_NUM >= 503
	struct shared_counter_t : lua_t::shared_object_t<shared_counter_t> {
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

		static constexpr const char* lua_typename() noexcept {
			return "multi_vm_shared_counter_t";
		}

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current<&shared_counter_t::add>("add");
			lua.set_current<&shared_counter_t::get>("get");
		}
	};

	std::atomic<int> shared_counter_t::live_count{ 0 };

	struct cluster_t;

	struct vm_slot_t {
		cluster_t* cluster = nullptr;
		int id = 0;
		lua_State* L = nullptr;
		lua_t::ref_t on_rpc;
		int local_handled = 0; // non-atomic: protected strictly by warps[id]
	};

	struct vm_node_t {
		vm_slot_t* slot = nullptr;

		static constexpr const char* lua_typename() noexcept {
			return "multi_vm_node_t";
		}

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current<&vm_node_t::get_id>("get_id");
			lua.set_current<&vm_node_t::rpc>("rpc");
			lua.set_current<&vm_node_t::finish>("finish");
		}

		int get_id() const noexcept {
			return slot->id;
		}

		iris_coroutine_t<lua_t::optional_result_t<lua_t::ref_t>> rpc(int target_id, lua_t::ref_t payload);
		void finish();
	};

	struct cluster_t {
		static constexpr int vm_count = 4;
		static constexpr int coros_per_vm = 8;
		static constexpr int rounds_per_coro = 4;

		worker_t worker;
		std::vector<warp_t> warps;
		std::vector<vm_slot_t> vms;
		lua_t::shared_ref_t<shared_counter_t> shared_counter;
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
			shared_counter = lua_t::shared_ref_t<shared_counter_t>::make();
		}

		void schedule_shutdown() {
			for (int i = 0; i < vm_count; ++i) {
				// queue_routine_post guarantees teardown never runs inline inside node:finish()
				warps[i].queue_routine_post([this, i]() {
					vm_slot_t& vm = vms[i];
					if (vm.L != nullptr) {
						lua_t lua(vm.L);
						lua.deref(std::move(vm.on_rpc));
						lua_close(vm.L);
						vm.L = nullptr;
					}
					if (destroyed_vms.fetch_add(1, std::memory_order_acq_rel) + 1 == vm_count) {
						worker.terminate();
					}
				});
			}
		}
	};

	iris_coroutine_t<lua_t::optional_result_t<lua_t::ref_t>> vm_node_t::rpc(int target_id, lua_t::ref_t payload) {
		vm_slot_t* caller = slot;
		cluster_t* cluster = caller->cluster;
		IRIS_ASSERT(target_id >= 0 && target_id < cluster_t::vm_count);

		// 1. On caller VM's warp: serialize payload into lock-free bytes and release caller ref before switching
		lua_t caller_lua(caller->L);
		auto encoded_req = caller_lua.encode<std::string>(payload);
		caller_lua.deref(std::move(payload));
		if (!encoded_req) {
			co_return lua_t::result_error_t(std::move(encoded_req.message));
		}
		std::string req_bytes = std::move(encoded_req.value());

		// 2. Switch to target VM's warp (mutually exclusive with all other tasks on target VM)
		warp_t* caller_warp = co_await iris_switch(&cluster->warps[target_id]);

		vm_slot_t& target = cluster->vms[target_id];
		target.local_handled++; // SAFE: serialized by warps[target_id]
		lua_t target_lua(target.L);
		auto decoded_req = target_lua.decode<lua_t::ref_t>(req_bytes);
		if (!decoded_req) {
			co_await iris_switch(caller_warp);
			co_return lua_t::result_error_t(std::move(decoded_req.message));
		}

		// Invoke non-yielding Lua handler on target VM
		auto reply = target_lua.call<lua_t::ref_t>(target.on_rpc, std::move(decoded_req.value()));
		if (!reply) {
			co_await iris_switch(caller_warp);
			co_return lua_t::result_error_t(std::move(reply.message));
		}

		auto encoded_reply = target_lua.encode<std::string>(reply.value());
		target_lua.deref(std::move(reply.value()));
		if (!encoded_reply) {
			co_await iris_switch(caller_warp);
			co_return lua_t::result_error_t(std::move(encoded_reply.message));
		}
		std::string reply_bytes = std::move(encoded_reply.value());

		// 3. Switch back to caller VM's warp and decode reply inside caller VM
		co_await iris_switch(caller_warp);
		auto decoded_reply = lua_t(caller->L).decode<lua_t::ref_t>(reply_bytes);
		if (!decoded_reply) {
			co_return lua_t::result_error_t(std::move(decoded_reply.message));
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
#endif
}

static void test_multi_vm_concurrency() {
#if USE_LUA_COROUTINE && LUA_VERSION_NUM >= 503
	using namespace lua_multi_vm_demo;
	shared_counter_t::live_count.store(0, std::memory_order_relaxed);

	{
		cluster_t cluster;
		cluster.worker.start();

		for (int i = 0; i < cluster_t::vm_count; ++i) {
			cluster.warps[i].queue_routine([&cluster, i]() {
				vm_slot_t& vm = cluster.vms[i];
				vm.L = luaL_newstate();
				luaL_openlibs(vm.L);
				lua_t lua(vm.L);

				auto counter_type = lua.make_registry_type<shared_counter_t>();
				auto node_type = lua.make_registry_type<vm_node_t>();
				lua.set_global("shared_counter", cluster.shared_counter);
				auto node_ref = lua.make_registry_object<vm_node_t>();
				node_ref.get()->slot = &vm;
				lua.set_global("node", std::move(node_ref));
				lua.set_global("VM_ID", i);
				lua.set_global("VM_COUNT", cluster_t::vm_count);
				lua.set_global("COROS_PER_VM", cluster_t::coros_per_vm);
				lua.set_global("ROUNDS_PER_CORO", cluster_t::rounds_per_coro);
				lua.deref(std::move(counter_type));
				lua.deref(std::move(node_type));

				auto init_res = lua.call<void>(lua.load(R"lua(
					local_seq = 0
					function on_rpc(msg)
						local_seq = local_seq + 1
						shared_counter:add(1)
						local s = 0
						for idx = 1, #msg.items do
							s = s + msg.items[idx]
						end
						return {
							handled_by = VM_ID,
							from = msg.from,
							seq = msg.seq,
							sum = s,
							echo = msg.tag .. ":ok"
						}
					end
				)lua").value());
				IRIS_ASSERT(init_res);
				vm.on_rpc = lua.get_global<lua_t::ref_t>("on_rpc").value();

				// Phase 2: once all VMs are initialized, launch concurrent cross-VM RPCs on all warps
				if (cluster.ready_vms.fetch_add(1, std::memory_order_acq_rel) + 1 == cluster_t::vm_count) {
					for (int j = 0; j < cluster_t::vm_count; ++j) {
						cluster.warps[j].queue_routine_post([&cluster, j]() {
							lua_t vm_lua(cluster.vms[j].L);
							auto run_res = vm_lua.call<void>(vm_lua.load(R"lua(
								local done = 0
								for c = 1, COROS_PER_VM do
									coroutine.wrap(function()
										for r = 1, ROUNDS_PER_CORO do
											local target = (VM_ID + c + r) % VM_COUNT
											local seq = c * 100 + r
											shared_counter:add(2)
											local reply = node:rpc(target, {
												from = VM_ID,
												seq = seq,
												tag = "ping",
												items = { 1, 2, seq }
											})
											assert(reply.handled_by == target)
											assert(reply.from == VM_ID)
											assert(reply.seq == seq)
											assert(reply.sum == seq + 3)
											assert(reply.echo == "ping:ok")
											if r == 2 then
												collectgarbage("step", 10)
											end
										end
										done = done + 1
										if done == COROS_PER_VM then
											node:finish()
										end
									end)()
								end
							)lua").value());
							if (!run_res) {
								fprintf(stderr, "lua multi-VM error on VM %d: %s\n", j, run_res.message.c_str());
								IRIS_ASSERT(false);
							}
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

		constexpr int expected_rpcs = cluster_t::vm_count * cluster_t::coros_per_vm * cluster_t::rounds_per_coro;
		IRIS_ASSERT(cluster.destroyed_vms.load(std::memory_order_acquire) == cluster_t::vm_count);
		IRIS_ASSERT(cluster.total_replies.load(std::memory_order_acquire) == expected_rpcs);
		// Each RPC adds 2 on caller + 1 on target = 3
		IRIS_ASSERT(cluster.shared_counter->get() == expected_rpcs * 3);

		int total_handled = 0;
		for (int i = 0; i < cluster_t::vm_count; ++i) {
			IRIS_ASSERT(cluster.vms[i].L == nullptr);
			IRIS_ASSERT(cluster.vms[i].local_handled > 0);
			total_handled += cluster.vms[i].local_handled;
		}
		IRIS_ASSERT(total_handled == expected_rpcs);
	}

	IRIS_ASSERT(shared_counter_t::live_count.load(std::memory_order_acquire) == 0);
	printf("lua multi-VM concurrency demo passed!\n");
#endif
}

namespace enum_test {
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

		static void lua_registar(lua_t lua, std::nullptr_t) {
			lua.set_current<&holder_t::color>("color");
			lua.set_current<&holder_t::perm>("perm");
			lua.set_current_proxy<&holder_t::color_scores>("color_scores");
			lua.set_current_proxy<&holder_t::perm_scores>("perm_scores");
			lua.set_current_proxy<&holder_t::palette>("palette");
		}
	};
}

namespace iris {
	template <>
	struct iris_enum_traits_t<enum_test::raw_flags_t> {
		static constexpr bool is_flags = true;
	};

	template <>
	struct iris_enum_traits_t<enum_test::sparse_code_t> {
		static constexpr int min = 1000;
		static constexpr int max = 1025;
	};

	template <>
	struct iris_enum_traits_t<enum_test::int_enum_t> {
		static constexpr bool is_string = false;
	};
}

static void test_enum_binding(lua_t lua) {
	using namespace enum_test;

	lua.set_global("echo_color", [](color_t c) -> color_t { return c; });
	lua.set_global("invalid_color", []() -> color_t { return static_cast<color_t>(99); });
	lua.set_global("echo_legacy", [](legacy_mode_t m) -> legacy_mode_t { return m; });
	lua.set_global("echo_plain", [](unscoped_plain_t p) -> unscoped_plain_t { return p; });
	lua.set_global("echo_perm", [](perm_t p) -> perm_t { return p; });
	lua.set_global("invalid_perm", []() -> perm_t { return static_cast<perm_t>(1u << 10); });
	lua.set_global("echo_big64", [](big_flags_t f) -> big_flags_t { return f; });
	lua.set_global("echo_raw_flags", [](raw_flags_t f) -> raw_flags_t { return f; });
	lua.set_global("echo_sparse", [](sparse_code_t s) -> sparse_code_t { return s; });
	lua.set_global("echo_int_enum", [](int_enum_t e) -> int_enum_t { return e; });

	lua.set_global("sum_color_map", [](std::map<color_t, int> m) -> std::map<color_t, int> {
		for (auto& kv : m) {
			kv.second += 1;
		}
		return m;
	});
	lua.set_global("echo_perm_map", [](std::map<perm_t, std::string> m) -> std::map<perm_t, std::string> {
		return m;
	});
	lua.set_global("echo_color_vec", [](std::vector<color_t> v) -> std::vector<color_t> {
		return v;
	});
	lua.set_global("echo_perm_vec", [](std::vector<perm_t> v) -> std::vector<perm_t> {
		return v;
	});
	lua.set_global("echo_enum_tuple", [](std::tuple<color_t, perm_t> t) -> std::tuple<color_t, perm_t> {
		return t;
	});

	auto holder_type = lua.make_type<holder_t>();
	auto holder = lua.make_object<holder_t>(holder_type);
	holder->color_scores[color_t::Red] = 10;
	holder->perm_scores[perm_t::Read | perm_t::Write] = 77;
	holder->palette = { color_t::Red, color_t::Blue };
	lua.set_global("enum_holder", holder);
	lua.set_global("Color", lua.make_enum<color_t>());
	lua.set_global("ColorList", lua.make_enum_list<color_t>());
	lua.set_global("Perm", lua.make_enum<perm_t>());
	lua.set_global("PermList", lua.make_enum_list<perm_t>());
	lua.set_global("IntEnum", lua.make_enum<int_enum_t>());
	lua.set_global("IntEnumList", lua.make_enum_list<int_enum_t>());

	// C++ ref_t get/set with enum keys
	auto tbl = lua.make_table([](lua_t) {});
	tbl.set(lua, color_t::Green, 42);
	tbl.set(lua, perm_t::Read | perm_t::Admin, "ok");
	IRIS_ASSERT(tbl.get<int>(lua, color_t::Green).value() == 42);
	IRIS_ASSERT(tbl.get<int>(lua, "Green").value() == 42);
	IRIS_ASSERT(tbl.get<std::string>(lua, perm_t::Read | perm_t::Admin).value() == "ok");
	IRIS_ASSERT(tbl.get<std::string>(lua, "Read|Admin").value() == "ok");
	lua.deref(std::move(tbl));

	auto res = lua.call<void>(lua.load(R"lua(
		-- 1. Basic scoped enum: strict string round-trip
		assert(echo_color("Red") == "Red")
		assert(echo_color("Green") == "Green")
		assert(echo_color("Blue") == "Blue")
		assert(invalid_color() == nil)

		-- Strict rejection: case mismatch, spaces, unknown, numbers, tables, nil
		assert(not pcall(echo_color, "red"))
		assert(not pcall(echo_color, "RED"))
		assert(not pcall(echo_color, " Red"))
		assert(not pcall(echo_color, "Red "))
		assert(not pcall(echo_color, "Yellow"))
		assert(not pcall(echo_color, ""))
		assert(not pcall(echo_color, 0))
		assert(not pcall(echo_color, 1))
		assert(not pcall(echo_color, true))
		assert(not pcall(echo_color, { "Red" }))
		assert(not pcall(echo_color, nil))

		-- 2. Unscoped enums (negative and non-fixed)
		assert(echo_legacy("LegacyNeg") == "LegacyNeg")
		assert(echo_legacy("LegacyZero") == "LegacyZero")
		assert(echo_legacy("LegacyPos") == "LegacyPos")
		assert(not pcall(echo_legacy, -3))
		assert(not pcall(echo_legacy, "legacyneg"))

		assert(echo_plain("PlainA") == "PlainA")
		assert(echo_plain("PlainC") == "PlainC")
		assert(not pcall(echo_plain, 0))
		assert(not pcall(echo_plain, "PlainD"))

		-- 3. Bitmask enum (Option C: "A | B" string + string array table)
		assert(echo_perm("None") == "None")
		assert(echo_perm("") == "None")
		assert(echo_perm({}) == "None")
		assert(echo_perm("Read") == "Read")
		assert(echo_perm("Read|Write") == "Read|Write")
		assert(echo_perm(" Write | Read ") == "Read|Write")
		assert(echo_perm("ReadWrite | Exec | Admin | HighBit") == "Read|Write|Exec|Admin|HighBit")
		assert(echo_perm({ "HighBit", "Read", "Admin" }) == "Read|Admin|HighBit")
		assert(echo_perm({ "Read | Write", "Exec" }) == "Read|Write|Exec")
		assert(invalid_perm() == nil)

		-- Bitmask strict rejections
		assert(not pcall(echo_perm, 0))
		assert(not pcall(echo_perm, 1))
		assert(not pcall(echo_perm, "read"))
		assert(not pcall(echo_perm, "Read|Unknown"))
		assert(not pcall(echo_perm, "|"))
		assert(not pcall(echo_perm, "Read|"))
		assert(not pcall(echo_perm, "|Write"))
		assert(not pcall(echo_perm, "Read||Write"))
		assert(not pcall(echo_perm, "Read | | Write"))
		assert(not pcall(echo_perm, "   "))
		assert(not pcall(echo_perm, { "Read", "bad" }))
		assert(not pcall(echo_perm, { "Read", 1 }))
		assert(not pcall(echo_perm, { "Read", "" }))
		assert(not pcall(echo_perm, { a = "Read" }))
		assert(not pcall(echo_perm, { [1] = "Read", [3] = "Write" }))

		-- 4. 64-bit bitmask without 0 enumerator
		assert(echo_big64("") == "")
		assert(echo_big64({}) == "")
		assert(echo_big64("Low | Top63") == "Low|Top63")
		assert(echo_big64({ "Top63", "Low" }) == "Low|Top63")
		assert(not pcall(echo_big64, "None"))
		assert(not pcall(echo_big64, 1))

		-- 5. Explicit traits: is_flags, custom min/max, is_string=false opt-out
		assert(echo_raw_flags("RawB | RawA") == "RawA|RawB")
		assert(echo_raw_flags({ "RawA", "RawB" }) == "RawA|RawB")
		assert(echo_sparse("CodeA") == "CodeA")
		assert(echo_sparse("CodeB") == "CodeB")
		assert(not pcall(echo_sparse, 1000))
		assert(echo_int_enum(10) == 10)
		assert(echo_int_enum(20) == 20)
		assert(not pcall(echo_int_enum, "First"))

		-- 6. Maps, vectors, tuples with enum keys & values
		local m = sum_color_map({ Red = 1, Blue = 5 })
		assert(m.Red == 2 and m.Blue == 6)
		assert(not pcall(sum_color_map, { Red = 1, InvalidColor = 2 }))
		assert(not pcall(sum_color_map, { [0] = 1 }))

		local pm = echo_perm_map({ ["Write | Read"] = "rw", Admin = "adm" })
		assert(pm["Read|Write"] == "rw" and pm["Admin"] == "adm")
		assert(not pcall(echo_perm_map, { ["Read|Bad"] = "x" }))

		local cv = echo_color_vec({ "Red", "Green", "Blue" })
		assert(#cv == 3 and cv[1] == "Red" and cv[2] == "Green" and cv[3] == "Blue")
		assert(not pcall(echo_color_vec, { "Red", "Bad" }))
		assert(not pcall(echo_color_vec, { "Red", 1 }))

		local pv = echo_perm_vec({ "Read | Write", { "Exec", "Admin" } })
		assert(#pv == 2 and pv[1] == "Read|Write" and pv[2] == "Exec|Admin")
		assert(not pcall(echo_perm_vec, { "Read", "Bad" }))

		local tup = echo_enum_tuple({ "Green", { "Read", "Exec" } })
		assert(tup[1] == "Green" and tup[2] == "Read|Exec")
		assert(not pcall(echo_enum_tuple, { "Bad", "Read" }))
		assert(not pcall(echo_enum_tuple, { "Green", "Bad" }))

		-- 7. Object properties & proxy_view_t with enum keys & values
		assert(enum_holder.color == "Red")
		enum_holder.color = "Blue"
		assert(enum_holder.color == "Blue")
		assert(not pcall(function() enum_holder.color = "Bad" end))
		assert(not pcall(function() enum_holder.color = 0 end))
		assert(enum_holder.color == "Blue")

		enum_holder.perm = { "Read", "HighBit" }
		assert(enum_holder.perm == "Read|HighBit")
		enum_holder.perm = "Exec | Write"
		assert(enum_holder.perm == "Write|Exec")
		assert(not pcall(function() enum_holder.perm = "Write|Bad" end))
		assert(enum_holder.perm == "Write|Exec")

		-- Map proxy with enum key
		assert(enum_holder.color_scores["Red"] == 10)
		assert(enum_holder.color_scores["Green"] == nil)
		assert(enum_holder.color_scores["InvalidKey"] == nil)
		enum_holder.color_scores["Green"] = 25
		assert(enum_holder.color_scores["Green"] == 25)
		assert(not pcall(function() enum_holder.color_scores["InvalidKey"] = 5 end))
		assert(not pcall(function() enum_holder.color_scores[0] = 5 end))

		-- Map proxy with bitmask enum key
		assert(enum_holder.perm_scores["Read|Write"] == 77)
		assert(enum_holder.perm_scores[" Write | Read "] == 77)
		enum_holder.perm_scores["Admin | Exec"] = 99
		assert(enum_holder.perm_scores["Exec|Admin"] == 99)
		assert(not pcall(function() enum_holder.perm_scores["Read|Bad"] = 1 end))

		-- Whole-container property assignment validates enum keys/values
		enum_holder.color_scores = { Blue = 88 }
		assert(enum_holder.color_scores["Blue"] == 88 and enum_holder.color_scores["Red"] == nil)
		assert(not pcall(function() enum_holder.color_scores = { Bad = 1 } end))
		assert(enum_holder.color_scores["Blue"] == 88)

		-- Sequence proxy with enum elements
		assert(enum_holder.palette[1] == "Red" and enum_holder.palette[2] == "Blue")
		enum_holder.palette[2] = "Green"
		assert(enum_holder.palette[2] == "Green")
		assert(not pcall(function() enum_holder.palette[2] = "Bad" end))
		getmetatable(enum_holder.palette).push_back(enum_holder.palette, "Blue")
		assert(#enum_holder.palette == 3 and enum_holder.palette[3] == "Blue")
		assert(not pcall(function() getmetatable(enum_holder.palette).push_back(enum_holder.palette, "Bad") end))

		-- 8. make_enum and make_enum_list (read-only lookup table and ordered list)
		assert(Color.Red == "Red" and Color.Green == "Green" and Color.Blue == "Blue")
		assert(Color.NonExistent == nil)
		assert(echo_color(Color.Green) == Color.Green)
		local seen = {}
		local count = 0
		for k, v in pairs(Color) do
			seen[k] = v
			count = count + 1
		end
		assert(count == 3 and seen.Red == "Red" and seen.Green == "Green" and seen.Blue == "Blue")
		assert(not pcall(function() Color.Red = "Hacked" end))
		assert(not pcall(function() Color.Yellow = "Yellow" end))
		assert(Color.Red == "Red" and Color.Yellow == nil)

		assert(#ColorList == 3)
		assert(ColorList[1] == "Red" and ColorList[2] == "Green" and ColorList[3] == "Blue")
		local collected = {}
		for i, v in ipairs(ColorList) do
			collected[i] = v
		end
		assert(#collected == 3 and collected[1] == "Red" and collected[2] == "Green" and collected[3] == "Blue")
		assert(not pcall(function() ColorList[1] = "Hacked" end))
		assert(not pcall(function() ColorList[4] = "Yellow" end))
		assert(#ColorList == 3 and ColorList[1] == "Red")

		assert(Perm.None == "None" and Perm.Read == "Read" and Perm.HighBit == "HighBit")
		assert(Perm.ReadWrite == "Read|Write")
		assert(echo_perm(Perm.ReadWrite) == Perm.ReadWrite)
		assert(#PermList == 7 and PermList[1] == "None" and PermList[2] == "Read")
		assert(not pcall(function() Perm.Read = "X" end))

		assert(IntEnum.First == 10 and IntEnum.Second == 20)
		assert(#IntEnumList == 2 and IntEnumList[1] == 10 and IntEnumList[2] == 20)
		assert(not pcall(function() IntEnum.First = 99 end))
	)lua").value());
	if (!res) {
		fprintf(stderr, "test_enum_binding error: %s\n", res.message.c_str());
		IRIS_ASSERT(false);
	}

	lua.set_global("enum_holder", nullptr);
	lua.deref(std::move(holder));
	lua.deref(std::move(holder_type));
	printf("lua enum binding demo passed!\n");
}
