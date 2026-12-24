// GenMC weak-memory verification (RC11/IMM/ARMv8) for real iris_warp_t:
// Concurrent push() + flush() + execute() across 2 threads.
// Checks:
//   1. No C++11 data race on non-atomic warp_state (mutual exclusion & happens-before)
//   2. No lost wakeup (both tasks execute when worker drains)
//   3. No duplicate execution (warp_state == 3 exactly)

#include "mock_worker.h"

using iris_genmc::mock_worker_t;
using iris_genmc::test_warp_t;

struct ctx_t {
	mock_worker_t worker;
	test_warp_t warp;
	// Non-atomic shared state owned by the warp: ANY concurrent unsynchronized
	// access or missing release-acquire edge is immediately caught by GenMC as a data race!
	int warp_state = 0;

	ctx_t() : worker(), warp(worker) {}
};

template <int Bit>
struct add_bit_task_t {
	ctx_t* ctx;
	void operator()() const noexcept {
		ctx->warp_state += Bit;
	}
};

static void* thread1_fn(void* arg) {
	ctx_t* ctx = static_cast<ctx_t*>(arg);
	ctx->warp.queue_routine_post(add_bit_task_t<1>{ ctx });
	ctx->worker.poll_one();
	return nullptr;
}

static void* thread2_fn(void* arg) {
	ctx_t* ctx = static_cast<ctx_t*>(arg);
	ctx->warp.queue_routine_post(add_bit_task_t<2>{ ctx });
	ctx->worker.poll_one();
	return nullptr;
}

int main() {
	ctx_t ctx;

	auto t1 = iris_genmc::spawn(thread1_fn, &ctx);
	auto t2 = iris_genmc::spawn(thread2_fn, &ctx);
	iris_genmc::join(t1);
	iris_genmc::join(t2);

	// Drain any execute_t that was flushed to the worker while the other thread was exiting.
	// If a lost wakeup occurred (task left in warp with no execute_t in worker), this will NOT run it!
	ctx.worker.drain_single_threaded();

	GENMC_ASSERT(ctx.warp_state == 3);
	GENMC_ASSERT(ctx.warp.empty());
	return 0;
}
