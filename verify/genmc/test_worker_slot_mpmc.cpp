// GenMC weak-memory verification (RC11 / ARMv8) for REAL iris_async_worker_t::task_head_slot_t:
//   1. Bounded Vyukov MPMC ring buffer (try_push_ring / try_pop_ring)
//   2. Lock-free overflow stack (push_overflow / try_pop_overflow, including its
//      exchange(nullptr) + re-publish + re-push loop!)
// Verifies across concurrent producers & consumers:
//   - No C++11 data race on non-atomic task payloads
//   - No lost nodes, no duplicate pops, no linked-list cycles

#include "mock_worker.h"

using worker_slot_t = iris::iris_async_worker_t<>::task_head_slot_t;
using task_base_t   = iris::iris_async_worker_t<>::task_base_t;

struct payload_task_t : task_base_t {
	int value;
	explicit payload_task_t(int v) noexcept : task_base_t(nullptr, nullptr, 0), value(v) {}
};

struct slot_ctx_t {
	worker_slot_t slot;
	payload_task_t t1{ 1 };
	payload_task_t t2{ 2 };
	payload_task_t t3{ 4 };
	std::atomic<int> consumed_mask{ 0 };
};

static void consume_one(slot_ctx_t* c, task_base_t* p) {
	if (p != nullptr) {
		auto* pt = static_cast<payload_task_t*>(p);
		int v = pt->value; // non-atomic read: data race if synchronization is missing!
		int prev = c->consumed_mask.fetch_or(v, std::memory_order_relaxed);
		GENMC_ASSERT((prev & v) == 0); // must never pop the same task twice!
	}
}

static void* prod_cons_1(void* arg) {
	auto* c = static_cast<slot_ctx_t*>(arg);
	// Mix ring path (t1) and overflow path (t2) concurrently!
	c->t1.value = 1;
	GENMC_ASSERT(c->slot.try_push_ring(&c->t1));
	c->t2.value = 2;
	c->slot.push_overflow(&c->t2);
	consume_one(c, c->slot.try_pop());
	return nullptr;
}

static void* prod_cons_2(void* arg) {
	auto* c = static_cast<slot_ctx_t*>(arg);
	c->t3.value = 4;
	c->slot.push_overflow(&c->t3);
	consume_one(c, c->slot.try_pop_overflow());
	consume_one(c, c->slot.try_pop());
	return nullptr;
}

int main() {
	slot_ctx_t c;

	auto th1 = iris_genmc::spawn(prod_cons_1, &c);
	auto th2 = iris_genmc::spawn(prod_cons_2, &c);
	iris_genmc::join(th1);
	iris_genmc::join(th2);

	// Drain any remaining items single-threaded
	while (task_base_t* p = c.slot.try_pop()) {
		consume_one(&c, p);
	}

	GENMC_ASSERT(c.consumed_mask.load(std::memory_order_relaxed) == 7);
	GENMC_ASSERT(!c.slot.has_task());
	return 0;
}
