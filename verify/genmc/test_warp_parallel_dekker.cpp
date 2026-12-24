// GenMC weak-memory verification (RC11 / ARMv8) for real iris_warp_t:
// Concurrent normal task (writer) vs queue_routine_parallel_post() (reader).
// Verifies the Dekker pair between queue_routine_parallel_internal() and yield():
//   - Normal task writes non-atomic warp_state; parallel task reads non-atomic warp_state.
//     If they EVER overlap without happens-before, GenMC flags a C++11 Data Race!
//   - No lost parallel task or lost normal task when worker drains.

#include "mock_worker.h"

using iris_genmc::mock_worker_t;
using iris_genmc::test_warp_t;

struct ctx_t {
	mock_worker_t worker;
	test_warp_t warp;
	int warp_state = 0; // non-atomic: written by normal task, read by parallel task!
	std::atomic<int> par_ran{ 0 };

	ctx_t() : worker(), warp(worker) {}
};

struct normal_writer_t {
	ctx_t* ctx;
	void operator()() const noexcept {
		ctx->warp_state += 1;
	}
};

struct parallel_reader_t {
	ctx_t* ctx;
	explicit parallel_reader_t(ctx_t* c) noexcept : ctx(c) {}
	parallel_reader_t(const parallel_reader_t& rhs) noexcept : ctx(rhs.ctx) {}
	parallel_reader_t(parallel_reader_t&& rhs) noexcept : ctx(rhs.ctx) {}
	void operator()() const noexcept {
		int snapshot = ctx->warp_state; // non-atomic read: data race if overlapping normal_writer_t!
		GENMC_ASSERT(snapshot == 0 || snapshot == 1);
		ctx->par_ran.fetch_add(1, std::memory_order_relaxed);
	}
};

static void* thread1_fn(void* arg) {
	ctx_t* ctx = static_cast<ctx_t*>(arg);
	ctx->warp.queue_routine_post(normal_writer_t{ ctx });
	ctx->worker.poll_one();
	return nullptr;
}

static void* thread2_fn(void* arg) {
	ctx_t* ctx = static_cast<ctx_t*>(arg);
	ctx->warp.queue_routine_parallel_post(parallel_reader_t{ ctx });
	ctx->worker.poll_one();
	return nullptr;
}

int main() {
	ctx_t ctx;

	auto t1 = iris_genmc::spawn(thread1_fn, &ctx);
	auto t2 = iris_genmc::spawn(thread2_fn, &ctx);
	iris_genmc::join(t1);
	iris_genmc::join(t2);

	ctx.worker.drain_single_threaded();

	GENMC_ASSERT(ctx.warp_state == 1);
	GENMC_ASSERT(ctx.par_ran.load(std::memory_order_relaxed) == 1);
	GENMC_ASSERT(ctx.warp.empty());
	return 0;
}
