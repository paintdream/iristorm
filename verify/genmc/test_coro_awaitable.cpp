// GenMC weak-memory verification (RC11 / ARMv8) for iris_awaitable_t
// (src/iris_coroutine.h lines 401-571):
//   Tests BOTH usage modes:
//     Case A (direct co_await): await_suspend() sets resume_handle/coro_identifier,
//       calls dispatch() (which posts work to another warp/thread), then
//       `status.fetch_or(status_mask_waited, acq_rel)`.
//     Case B (pre-dispatch + co_await): caller calls dispatch() FIRST so worker
//       runs concurrently while caller later enters await_suspend().
//   Verifies via __VERIFIER_malloc / __VERIFIER_free:
//     1. Zero C++11 data race on non-atomic `ret`, `resume_handle`, `coro_identifier`, `caller`
//     2. Zero Use-After-Free when the awaiting coroutine destroys `iris_awaitable_t`
//        immediately upon resumption (both inline return-false and async resume_one())
//     3. Exact single resumption (no lost wakeup, no double resume)

#include "mock_worker.h"

struct awaitable_obj_t {
	static constexpr size_t status_mask_dispatched = 1u;
	static constexpr size_t status_mask_waited     = 1u << 1u;
	static constexpr size_t status_mask_completed  = 1u << 2u;

	std::atomic<size_t> status{ 0u };
	int caller_warp = 0;         // non-atomic: written in dispatch() before posting
	int resume_handle = 0;       // non-atomic: written in await_suspend() before fetch_or(waited)
	int coro_identifier = 0;     // non-atomic: written in dispatch() & await_suspend()
	int ret = 0;                 // non-atomic: written by worker before fetch_or(completed)
	bool has_ret = false;

	std::atomic<int>* resume_count = nullptr;
	std::atomic<int>* observed_ret = nullptr;
	std::atomic<int>* worker_handoff_handle = nullptr;

	// Mirrors iris_awaitable_t::resume_one() (L532-560):
	// snapshots handle & fiber BEFORE posting back to caller warp/worker,
	// and never touches *this afterwards.
	void resume_one() noexcept {
		GENMC_ASSERT(resume_handle != 0);
		int h = resume_handle;
		resume_handle = 0;
		int f = coro_identifier;
		GENMC_ASSERT(f == 77);
		GENMC_ASSERT(caller_warp == 11);
		// Snapshot pointer to external handoff slot (in real code: caller->queue_routine_post)
		auto* handoff = worker_handoff_handle;
		// After this store, caller/main may immediately resume & destroy *this!
		handoff->store(h, std::memory_order_release);
	}

	// Mirrors worker callback posted by dispatch() (L482-492)
	void run_target_callback() noexcept {
		ret = 1234;
		has_ret = true;
		if (status.fetch_or(status_mask_completed, std::memory_order_acq_rel) & status_mask_waited) {
			resume_one();
		}
	}

	// Mirrors dispatch() for target != caller (L440-505)
	bool dispatch(std::atomic<awaitable_obj_t*>& target_slot) noexcept {
		if (status.fetch_or(status_mask_dispatched, std::memory_order_acq_rel) & status_mask_dispatched) {
			return false;
		}
		coro_identifier = 77;
		caller_warp = 11;
		// Publish callback to target thread
		target_slot.store(this, std::memory_order_release);
		return true;
	}

	// Mirrors await_suspend() (L507-522)
	bool await_suspend(int handle, std::atomic<awaitable_obj_t*>& target_slot) noexcept {
		coro_identifier = 77;
		resume_handle = handle;
		dispatch(target_slot);
		if (status.fetch_or(status_mask_waited, std::memory_order_acq_rel) & status_mask_completed) {
			resume_handle = 0;
			return false;
		}
		return true;
	}
};

struct case_ctx_t {
	bool pre_dispatch = false;
	std::atomic<awaitable_obj_t*> target_slot{ nullptr };
	std::atomic<int> resume_count{ 0 };
	std::atomic<int> observed_ret{ 0 };
	std::atomic<int> worker_handoff_handle{ 0 };
	awaitable_obj_t* obj = nullptr;
};

static void resume_and_destroy_awaitable(case_ctx_t* c, awaitable_obj_t* a) noexcept {
	int prev = c->resume_count.fetch_add(1, std::memory_order_relaxed);
	GENMC_ASSERT(prev == 0);
	GENMC_ASSERT(a->has_ret);
	int v = a->ret; // non-atomic read: catches missing acq_rel on status!
	c->observed_ret.store(v, std::memory_order_release);
	// Mirrors ~iris_awaitable_t() assertions (L419-422)
	GENMC_ASSERT((a->status.load(std::memory_order_acquire) & awaitable_obj_t::status_mask_completed) != 0);
	GENMC_ASSERT(a->resume_handle == 0);
	// Immediately free *a to catch any UAF from worker thread!
	__VERIFIER_free(a);
}

static void* caller_thread(void* arg) {
	auto* c = static_cast<case_ctx_t*>(arg);
	awaitable_obj_t* a = c->obj;

	if (c->pre_dispatch) {
		// Pre-dispatch BEFORE await_ready / await_suspend!
		bool ok = a->dispatch(c->target_slot);
		GENMC_ASSERT(ok);
	}

	// await_ready() fast path (L425-427)
	bool ready = (a->status.load(std::memory_order_acquire) & awaitable_obj_t::status_mask_completed) != 0;
	if (ready) {
		resume_and_destroy_awaitable(c, a);
		return nullptr;
	}

	bool suspended = a->await_suspend(99, c->target_slot);
	if (!suspended) {
		resume_and_destroy_awaitable(c, a);
	}
	return nullptr;
}

static void* target_thread(void* arg) {
	auto* c = static_cast<case_ctx_t*>(arg);
	awaitable_obj_t* a = c->target_slot.load(std::memory_order_acquire);
	if (a != nullptr && c->target_slot.compare_exchange_strong(a, nullptr, std::memory_order_acq_rel, std::memory_order_relaxed)) {
		a->run_target_callback();
	}
	return nullptr;
}

static void* resumer_thread(void* arg) {
	auto* c = static_cast<case_ctx_t*>(arg);
	int h = c->worker_handoff_handle.load(std::memory_order_acquire);
	if (h != 0 && c->worker_handoff_handle.compare_exchange_strong(h, 0, std::memory_order_acq_rel, std::memory_order_relaxed)) {
		GENMC_ASSERT(h == 99);
		resume_and_destroy_awaitable(c, c->obj);
	}
	return nullptr;
}

static void run_case(bool pre_dispatch) {
	case_ctx_t c;
	c.pre_dispatch = pre_dispatch;
	c.obj = new (__VERIFIER_malloc(sizeof(awaitable_obj_t))) awaitable_obj_t();
	c.obj->resume_count = &c.resume_count;
	c.obj->observed_ret = &c.observed_ret;
	c.obj->worker_handoff_handle = &c.worker_handoff_handle;

	auto t1 = iris_genmc::spawn(caller_thread, &c);
	auto t2 = iris_genmc::spawn(target_thread, &c);
	auto t3 = iris_genmc::spawn(resumer_thread, &c);
	iris_genmc::join(t1);
	iris_genmc::join(t2);
	iris_genmc::join(t3);

	// If target_thread ran before dispatch() published, execute callback now
	awaitable_obj_t* rem = c.target_slot.load(std::memory_order_acquire);
	if (rem != nullptr && c.target_slot.compare_exchange_strong(rem, nullptr, std::memory_order_acq_rel, std::memory_order_relaxed)) {
		rem->run_target_callback();
	}

	// If worker posted continuation after resumer_thread exited, resume & destroy now
	int h = c.worker_handoff_handle.load(std::memory_order_acquire);
	if (h != 0) {
		GENMC_ASSERT(h == 99);
		resume_and_destroy_awaitable(&c, c.obj);
	}

	GENMC_ASSERT(c.resume_count.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.observed_ret.load(std::memory_order_acquire) == 1234);
}

int main() {
	run_case(false); // Case A: direct co_await
	run_case(true);  // Case B: pre-dispatch + co_await
	return 0;
}
