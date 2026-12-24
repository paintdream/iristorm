// GenMC weak-memory verification (RC11 / ARMv8) for real iris_warp_t:
// Two queued tasks (task 1 calls warp.yield() and returns normally) raced between
// Thread 1 (worker.poll_one()) and Thread 2 (warp.poll<false>()).
// Directly verifies the poll_release_guard_t fix and yield()/poll()/flush() memory ordering!

#include "mock_worker.h"

using iris_genmc::mock_worker_t;
using iris_genmc::test_warp_t;

struct ctx_t {
	mock_worker_t worker;
	test_warp_t warp;
	int warp_state = 0;

	ctx_t() : worker(), warp(worker) {}
};

struct yielding_task_t {
	ctx_t* ctx;
	void operator()() const noexcept {
		ctx->warp_state += 1;
		ctx->warp.yield();
	}
};

struct follow_task_t {
	ctx_t* ctx;
	void operator()() const noexcept {
		ctx->warp_state += 2;
	}
};

static void* thread1_fn(void* arg) {
	ctx_t* ctx = static_cast<ctx_t*>(arg);
	ctx->worker.poll_one();
	return nullptr;
}

static void* thread2_fn(void* arg) {
	ctx_t* ctx = static_cast<ctx_t*>(arg);
	ctx->warp.template poll<false>();
	return nullptr;
}

int main() {
	ctx_t ctx;
	ctx.warp.queue_routine_post(yielding_task_t{ &ctx });
	ctx.warp.queue_routine_post(follow_task_t{ &ctx });

	auto t1 = iris_genmc::spawn(thread1_fn, &ctx);
	auto t2 = iris_genmc::spawn(thread2_fn, &ctx);
	iris_genmc::join(t1);
	iris_genmc::join(t2);

	// Drain worker ONLY (no extra warp.poll()): if poll_release_guard_t lost the wakeup
	// after yielding_task_t called yield(), follow_task_t stays stranded and warp_state != 3!
	ctx.worker.drain_single_threaded();

	GENMC_ASSERT(ctx.warp_state == 3);
	GENMC_ASSERT(ctx.warp.empty());
	return 0;
}
