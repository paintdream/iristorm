// GenMC weak-memory verification (RC11 / ARMv8) for iris_quickjs_t::shared_object_t
// & shared_local_object_t reference counting protocol (src/iris_quickjs.h):
//   - Mirrors js_shared_acquire (fetch_add(1, relaxed)) and
//     js_shared_release (fetch_sub(1, release) == 1 -> fence(acquire) -> delete)
//   - Models cross-Runtime / multi-thread sharing of a single C++ shared_object_t
//     (e.g., after cross_transfer_variable creates a view in a second JSRuntime)
// Verifies:
//   1. Zero C++11 data race between pre-release field writes and destructor reads
//   2. Zero Use-After-Free on shared_object_t
//   3. Exact single destruction (destruct_count == 1)

#include "mock_worker.h"

struct qjs_shared_obj_t {
	std::atomic<uint32_t> ref_count{ 0 };
	int field_rt1 = 0; // non-atomic: written on Runtime 1 before view finalizer releases
	int field_rt2 = 0; // non-atomic: written on Runtime 2 before view finalizer releases
	std::atomic<int>* destruct_count = nullptr;
	std::atomic<int>* final_sum = nullptr;

	static void acquire(qjs_shared_obj_t* obj) noexcept {
		GENMC_ASSERT(obj != nullptr);
		obj->ref_count.fetch_add(1, std::memory_order_relaxed);
	}

	static void release(qjs_shared_obj_t* obj) noexcept {
		if (obj->ref_count.fetch_sub(1, std::memory_order_release) == 1) {
			std::atomic_thread_fence(std::memory_order_acquire);
			int sum = obj->field_rt1 + obj->field_rt2;
			obj->final_sum->store(sum, std::memory_order_release);
			int prev = obj->destruct_count->fetch_add(1, std::memory_order_acq_rel);
			GENMC_ASSERT(prev == 0);
			__VERIFIER_free(obj);
		}
	}
};

struct qjs_shared_ctx_t {
	qjs_shared_obj_t* obj = nullptr;
	std::atomic<int> destruct_count{ 0 };
	std::atomic<int> final_sum{ 0 };
};

static void* t1_runtime1_view(void* arg) {
	auto* c = static_cast<qjs_shared_ctx_t*>(arg);
	c->obj->field_rt1 = 100;
	qjs_shared_obj_t::release(c->obj);
	return nullptr;
}

static void* t2_runtime2_view(void* arg) {
	auto* c = static_cast<qjs_shared_ctx_t*>(arg);
	qjs_shared_obj_t::acquire(c->obj);
	c->obj->field_rt2 = 221;
	qjs_shared_obj_t::release(c->obj);
	qjs_shared_obj_t::release(c->obj);
	return nullptr;
}

int main() {
	qjs_shared_ctx_t c;
	void* mem = __VERIFIER_malloc(sizeof(qjs_shared_obj_t));
	GENMC_ASSERT(mem != nullptr);
	c.obj = new (mem) qjs_shared_obj_t();
	c.obj->destruct_count = &c.destruct_count;
	c.obj->final_sum = &c.final_sum;

	// Two views across two independent JSRuntimes
	qjs_shared_obj_t::acquire(c.obj);
	qjs_shared_obj_t::acquire(c.obj);

	auto a = iris_genmc::spawn(t1_runtime1_view, &c);
	auto b = iris_genmc::spawn(t2_runtime2_view, &c);
	iris_genmc::join(a);
	iris_genmc::join(b);

	GENMC_ASSERT(c.destruct_count.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.final_sum.load(std::memory_order_acquire) == 321);
	return 0;
}
