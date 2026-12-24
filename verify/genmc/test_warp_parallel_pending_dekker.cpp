// GenMC weak-memory verification (RC11 / ARMv8) for real iris_warp_t:
// Dekker Pair 3 (yield() thread_warp.store(nullptr, seq_cst) -> has_parallel_task(seq_cst)
// vs queue_routine_parallel_internal() parallel_task_head.CAS(seq_cst) -> thread_warp.load(seq_cst)).
// Pre-sets queueing = pending while suspended (draining stale execute_t) so flush() is a no-op,
// isolating Dekker Pair 3 as the sole guard against stranding the parallel task!

#include "mock_worker.h"

using iris_genmc::mock_worker_t;
using iris_genmc::test_warp_t;

struct ctx_t {
	mock_worker_t worker;
	test_warp_t warp;
	std::atomic<int> par_ran{ 0 };
	std::atomic<int> ready{ 0 };

	ctx_t() : worker(), warp(worker) {}
};

struct dummy_task_t {
	void operator()() const noexcept {}
};

struct parallel_task_t {
	ctx_t* ctx;
	explicit parallel_task_t(ctx_t* c) noexcept : ctx(c) {}
	parallel_task_t(const parallel_task_t& rhs) noexcept : ctx(rhs.ctx) {}
	parallel_task_t(parallel_task_t&& rhs) noexcept : ctx(rhs.ctx) {}
	void operator()() const noexcept {
		ctx->par_ran.fetch_add(1, std::memory_order_relaxed);
	}
};

static void* thread1_fn(void* arg) {
	ctx_t* ctx = static_cast<ctx_t*>(arg);
	{
		test_warp_t::preempt_guard_t guard(ctx->warp, ~size_t(0));
		GENMC_ASSERT(static_cast<bool>(guard));
		ctx->ready.store(1, std::memory_order_release);
		// ~preempt_guard_t() calls yield()!
	}
	return nullptr;
}

static void* thread2_fn(void* arg) {
	ctx_t* ctx = static_cast<ctx_t*>(arg);
	if (ctx->ready.load(std::memory_order_acquire) != 0) {
		ctx->warp.queue_routine_parallel_post(parallel_task_t{ ctx });
	} else {
		ctx->par_ran.fetch_add(1, std::memory_order_relaxed);
	}
	return nullptr;
}

int main() {
	ctx_t ctx;
	// Leave warp suspended with queueing == pending and worker empty!
	ctx.warp.suspend();
	ctx.warp.queue_routine_post(dummy_task_t{});
	ctx.worker.drain_single_threaded(); // stale execute_t exits immediately while suspended

	auto t1 = iris_genmc::spawn(thread1_fn, &ctx);
	auto t2 = iris_genmc::spawn(thread2_fn, &ctx);
	iris_genmc::join(t1);
	iris_genmc::join(t2);

	// Drain worker ONLY: parallel task must have been queued into worker (not stranded in parallel_task_head)!
	ctx.worker.drain_single_threaded();
	GENMC_ASSERT(ctx.par_ran.load(std::memory_order_relaxed) == 1);

	// Clean up suspended dummy task so ~iris_warp_t assertions stay clean
	ctx.warp.resume();
	ctx.worker.drain_single_threaded();
	GENMC_ASSERT(ctx.warp.empty());
	return 0;
}
