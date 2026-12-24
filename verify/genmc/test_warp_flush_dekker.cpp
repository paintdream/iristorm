// GenMC weak-memory verification (RC11 / ARMv8) for real iris_warp_t:
// Dekker Pair 1 (push + flush leading fence vs execute_internal store(executing) + fence).
// Pre-queues task 1 so queueing starts in 'pending', then races:
//   - Thread 1: worker.poll_one() (execute_internal: queueing = executing -> Fsc -> drain q_head)
//   - Thread 2: queue_routine_post(task 2) (q_head CAS -> flush(): Fsc -> load(queueing) != pending)
// Without flush()'s leading atomic_thread_fence(seq_cst), Thread 2 can read stale 'pending',
// skip exchange(), and strand task 2 forever!

#include "mock_worker.h"

using iris_genmc::mock_worker_t;
using iris_genmc::test_warp_t;

struct ctx_t {
	mock_worker_t worker;
	test_warp_t warp;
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
	ctx->worker.poll_one();
	return nullptr;
}

static void* thread2_fn(void* arg) {
	ctx_t* ctx = static_cast<ctx_t*>(arg);
	ctx->warp.queue_routine_post(add_bit_task_t<2>{ ctx });
	return nullptr;
}

int main() {
	ctx_t ctx;
	// Task 1 puts queueing = pending and queues 1 execute_t into worker
	ctx.warp.queue_routine_post(add_bit_task_t<1>{ &ctx });

	auto t1 = iris_genmc::spawn(thread1_fn, &ctx);
	auto t2 = iris_genmc::spawn(thread2_fn, &ctx);
	iris_genmc::join(t1);
	iris_genmc::join(t2);

	ctx.worker.drain_single_threaded();

	GENMC_ASSERT(ctx.warp_state == 3);
	GENMC_ASSERT(ctx.warp.empty());
	return 0;
}
