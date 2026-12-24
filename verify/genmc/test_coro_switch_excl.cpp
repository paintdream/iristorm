// GenMC weak-memory verification (RC11 / ARMv8) for iris_switch_t's
// Exclusive + Exclusive bidirectional dual-warp acquisition protocol
// (src/iris_coroutine.h lines 625-650) using REAL iris_warp_t:
//   - Coroutine A starts on w1 exclusive and runs Switch(w1, w2) (both exclusive)
//   - Coroutine B starts on w2 exclusive and runs Switch(w2, w1) (both exclusive)
//   (Matches PaintsNowNext's Database.cpp & LuaBridge.cpp `co_await Switch(currentWarp, warp)`!)
// Verifies:
//   1. Zero C++11 data race on non-atomic w1_data and w2_data (both coroutines mutate BOTH!)
//   2. Zero deadlock and zero lost swap-repost: both coroutines complete exactly once
//   3. Both warps are clean and empty afterwards

#include "mock_worker.h"

using iris_genmc::mock_worker_t;
using iris_genmc::test_warp_t;

struct excl_switch_ctx_t {
	mock_worker_t worker;
	test_warp_t w1;
	test_warp_t w2;
	int w1_data = 0; // non-atomic: protected by w1 exclusive
	int w2_data = 0; // non-atomic: protected by w2 exclusive
	std::atomic<int> coro_a_done{ 0 };
	std::atomic<int> coro_b_done{ 0 };

	excl_switch_ctx_t() noexcept : worker(), w1(worker), w2(worker) {}
};

struct excl_switch_state_t {
	excl_switch_ctx_t* ctx;
	test_warp_t* target;
	test_warp_t* other;
	std::atomic<int>* done_flag;
	int delta;
};

// Mirrors iris_switch_t::handler() for parallel_target=false, parallel_other=false (L625-650)
struct excl_switch_step_t {
	excl_switch_state_t* st;
	void operator()() const noexcept {
		{
			test_warp_t::preempt_guard_t guard(*st->other, 0);
			if (guard) {
				// Acquired BOTH warps exclusively! Mutate non-atomic w1_data AND w2_data!
				st->ctx->w1_data += st->delta;
				st->ctx->w2_data += st->delta;
				st->done_flag->fetch_add(1, std::memory_order_release);
				return;
			}
		}

		// Failed to acquire other: swap and repost onto other (L638-649)
		test_warp_t* tmp = st->other;
		st->other = st->target;
		st->target = tmp;
		st->target->queue_routine_post(excl_switch_step_t{ st });
	}
};

static void* t1_coro_a(void* arg) {
	auto* st = static_cast<excl_switch_state_t*>(arg);
	{
		test_warp_t::preempt_guard_t g(st->ctx->w1, 0);
		if (g) {
			excl_switch_step_t{ st }();
			return nullptr;
		}
	}
	// If w1 was already held, post onto w1
	st->ctx->w1.queue_routine_post(excl_switch_step_t{ st });
	return nullptr;
}

static void* t2_coro_b(void* arg) {
	auto* st = static_cast<excl_switch_state_t*>(arg);
	{
		test_warp_t::preempt_guard_t g(st->ctx->w2, 0);
		if (g) {
			excl_switch_step_t{ st }();
			return nullptr;
		}
	}
	// If w2 was already held, post onto w2
	st->ctx->w2.queue_routine_post(excl_switch_step_t{ st });
	return nullptr;
}

int main() {
	excl_switch_ctx_t c;
	excl_switch_state_t st_a{ &c, &c.w1, &c.w2, &c.coro_a_done, 1 };
	excl_switch_state_t st_b{ &c, &c.w2, &c.w1, &c.coro_b_done, 10 };

	auto a = iris_genmc::spawn(t1_coro_a, &st_a);
	auto b = iris_genmc::spawn(t2_coro_b, &st_b);
	iris_genmc::join(a);
	iris_genmc::join(b);

	c.worker.drain_single_threaded();

	GENMC_ASSERT(c.coro_a_done.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.coro_b_done.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.w1_data == 11);
	GENMC_ASSERT(c.w2_data == 11);
	GENMC_ASSERT(c.w1.empty());
	GENMC_ASSERT(c.w2.empty());
	return 0;
}
