// GenMC weak-memory verification (RC11 / ARMv8) for iris_switch_t dual-warp
// acquisition protocol (src/iris_coroutine.h lines 588-650) using REAL iris_warp_t:
//   - Coroutine A switches onto (w1 exclusive, w2 parallel/read-lock) -> writes w1_data, reads w2_data
//   - Coroutine B runs on w2 exclusive -> writes w2_data
// Verifies:
//   1. Zero C++11 data race between Coroutine A's parallel read of w2_data and Coroutine B's
//      exclusive write of w2_data (verifies other->suspend() + !other->running_seq_cst() Dekker!)
//   2. Both coroutines complete (no lost wakeup or stranded swap-retry)

#include "mock_worker.h"

using iris_genmc::mock_worker_t;
using iris_genmc::test_warp_t;

struct switch_ctx_t {
	mock_worker_t worker;
	test_warp_t w1;
	test_warp_t w2;
	int w1_data = 0; // non-atomic: protected by w1 exclusive
	int w2_data = 0; // non-atomic: written under w2 exclusive, read under w2 parallel!
	std::atomic<int> coro_a_done{ 0 };
	std::atomic<int> coro_b_done{ 0 };

	switch_ctx_t() noexcept : worker(), w1(worker), w2(worker) {}
};

// Mirrors iris_switch_t::handler() (src/iris_coroutine.h lines 610-650)
struct switch_state_t {
	switch_ctx_t* ctx;
	test_warp_t* target;
	test_warp_t* other;
	bool parallel_target;
	bool parallel_other;
};

struct switch_step_t {
	switch_state_t* st;
	void operator()() const noexcept {
		// Inside target (exclusive if !parallel_target, parallel if parallel_target)
		if (st->parallel_other) {
			st->other->suspend();
			test_warp_t::suspend_guard_t guard(st->other);
			if (!st->other->running_seq_cst()) {
				// Acquired BOTH warps! Access non-atomic w1_data (write) and w2_data (read)!
				st->ctx->w1_data += 1;
				int snap = st->ctx->w2_data;
				GENMC_ASSERT(snap == 0 || snap == 1);
				st->ctx->coro_a_done.fetch_add(1, std::memory_order_release);
				return;
			}
		} else {
			test_warp_t::preempt_guard_t guard(*st->other, 0);
			if (guard) {
				st->ctx->w1_data += 1;
				int snap = st->ctx->w2_data;
				GENMC_ASSERT(snap == 0 || snap == 1);
				st->ctx->coro_a_done.fetch_add(1, std::memory_order_release);
				return;
			}
		}

		// Failed to acquire other: swap and repost (L638-649)
		test_warp_t* tmp_w = st->other;
		st->other = st->target;
		st->target = tmp_w;
		bool tmp_p = st->parallel_other;
		st->parallel_other = st->parallel_target;
		st->parallel_target = tmp_p;

		if (st->parallel_target) {
			st->target->queue_routine_parallel_post(switch_step_t{ st });
		} else {
			st->target->queue_routine_post(switch_step_t{ st });
		}
	}
};

struct w2_writer_t {
	switch_ctx_t* ctx;
	void operator()() const noexcept {
		ctx->w2_data += 1;
		ctx->coro_b_done.fetch_add(1, std::memory_order_release);
	}
};

struct run_task_arg_t {
	mock_worker_t* worker;
	mock_worker_t::task_base_t* task;
};

static void* t1_switch_fn(void* arg) {
	auto* st = static_cast<switch_state_t*>(arg);
	// Coroutine A is currently executing inside w1 (exclusive) and tries to
	// acquire w2 (parallel/read-lock) via iris_switch_t::handler().
	{
		test_warp_t::preempt_guard_t w1_guard(st->ctx->w1, 0);
		GENMC_ASSERT(w1_guard);
		switch_step_t{ st }();
	}
	return nullptr;
}

static void* t2_w2_fn(void* arg) {
	auto* a = static_cast<run_task_arg_t*>(arg);
	a->worker->execute_task(a->task);
	return nullptr;
}

int main() {
	switch_ctx_t c;
	switch_state_t st{ &c, &c.w1, &c.w2, false, true };

	c.w2.queue_routine_post(w2_writer_t{ &c });
	auto* task_w2 = c.worker.pop_task();
	GENMC_ASSERT(task_w2 != nullptr);

	run_task_arg_t arg2{ &c.worker, task_w2 };
	auto a = iris_genmc::spawn(t1_switch_fn, &st);
	auto b = iris_genmc::spawn(t2_w2_fn, &arg2);
	iris_genmc::join(a);
	iris_genmc::join(b);

	c.worker.drain_single_threaded();

	GENMC_ASSERT(c.coro_a_done.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.coro_b_done.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.w1_data == 1);
	GENMC_ASSERT(c.w2_data == 1);
	GENMC_ASSERT(c.w1.empty());
	GENMC_ASSERT(c.w2.empty());
	return 0;
}
