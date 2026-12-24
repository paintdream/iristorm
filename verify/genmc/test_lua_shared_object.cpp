// GenMC weak-memory verification (RC11 / ARMv8) for iris_lua_t::shared_object_t
// & shared_ref_t reference counting protocol (src/iris_lua.h lines 851-910):
//   - Mirrors exact lua_shared_acquire (fetch_add(1, relaxed)) and
//     lua_shared_release (fetch_sub(1, release) == 1 -> fence(acquire) -> delete)
//   - Also models a Lua view holding 1 ref_count alongside 2 C++ threads mutating
//     non-atomic object fields before releasing their shared_ref_t, and the last
//     releaser inspecting the fields inside ~Object() and calling __VERIFIER_free!
// Verifies:
//   1. Zero C++11 data race between pre-release field writes and destructor reads
//   2. Zero Use-After-Free on shared_object_t
//   3. Exact single destruction (destruct_count == 1)

#include "mock_worker.h"

struct test_shared_obj_t {
	std::atomic<uint32_t> ref_count{ 0 };
	int field_a = 0; // non-atomic: written by thread 1 before release
	int field_b = 0; // non-atomic: written by thread 2 before release
	std::atomic<int>* destruct_count = nullptr;
	std::atomic<int>* final_sum = nullptr;

	// Exact mirror of iris_lua_t::shared_object_t::lua_shared_acquire (L853-857)
	static void acquire(test_shared_obj_t* obj) noexcept {
		GENMC_ASSERT(obj != nullptr);
		obj->ref_count.fetch_add(1, std::memory_order_relaxed);
	}

	// Exact mirror of iris_lua_t::shared_object_t::lua_shared_release (L859-865)
	static void release(test_shared_obj_t* obj) noexcept {
		if (obj->ref_count.fetch_sub(1, std::memory_order_release) == 1) {
			std::atomic_thread_fence(std::memory_order_acquire);
			// Destructor reads all non-atomic fields written by prior holders!
			int sum = obj->field_a + obj->field_b;
			obj->final_sum->store(sum, std::memory_order_release);
			int prev = obj->destruct_count->fetch_add(1, std::memory_order_acq_rel);
			GENMC_ASSERT(prev == 0);
			__VERIFIER_free(obj);
		}
	}
};

struct shared_ctx_t {
	test_shared_obj_t* obj = nullptr;
	std::atomic<int> destruct_count{ 0 };
	std::atomic<int> final_sum{ 0 };
};

static void* t1_cpp_holder(void* arg) {
	auto* c = static_cast<shared_ctx_t*>(arg);
	c->obj->field_a = 10;
	test_shared_obj_t::release(c->obj);
	return nullptr;
}

static void* t2_lua_view_gc(void* arg) {
	auto* c = static_cast<shared_ctx_t*>(arg);
	// Acquire a nested temporary shared_ref_t, write field_b, release both
	test_shared_obj_t::acquire(c->obj);
	c->obj->field_b = 32;
	test_shared_obj_t::release(c->obj);
	test_shared_obj_t::release(c->obj);
	return nullptr;
}

int main() {
	shared_ctx_t c;
	void* mem = __VERIFIER_malloc(sizeof(test_shared_obj_t));
	GENMC_ASSERT(mem != nullptr);
	c.obj = new (mem) test_shared_obj_t();
	c.obj->destruct_count = &c.destruct_count;
	c.obj->final_sum = &c.final_sum;

	// Initial 2 refs: one for C++ thread 1, one for Lua view on thread 2
	test_shared_obj_t::acquire(c.obj);
	test_shared_obj_t::acquire(c.obj);

	auto a = iris_genmc::spawn(t1_cpp_holder, &c);
	auto b = iris_genmc::spawn(t2_lua_view_gc, &c);
	iris_genmc::join(a);
	iris_genmc::join(b);

	GENMC_ASSERT(c.destruct_count.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.final_sum.load(std::memory_order_acquire) == 42);
	return 0;
}
