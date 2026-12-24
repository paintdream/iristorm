// GenMC weak-memory verification (RC11 / ARMv8) for iris_barrier_t
// (src/iris_coroutine.h lines 1025-1182):
//   - Two concurrent await_suspend() participants + one concurrent release(1) participant
//     sharing slot_count (relaxed), commit_count (acq_rel), max_await_count (acquire/release),
//     release_await_count (relaxed), and non-atomic handles[]!
//   - Followed by a second generation (after max_await_count shrinks from 3 -> 2),
//     verifying zero data race on handles[], zero lost waiters, exact single complete() per gen,
//     and safe counter reset across generations.

#include "mock_worker.h"

struct barrier_waiter_t {
	int id = 0;
	int payload = 0; // non-atomic payload written before await_suspend, read by complete()
	std::atomic<int> resumed{ 0 };
};

// Mirrors iris_barrier_t (L1025-1182) with exact memory orderings and fixed-capacity array
// (replacing std::vector so GenMC focuses 100% on the barrier's atomic synchronization).
struct model_barrier_t {
	static constexpr size_t max_cap = 4;

	std::atomic<size_t> max_await_count;
	std::atomic<size_t> slot_count;
	std::atomic<size_t> commit_count;
	std::atomic<size_t> release_await_count;
	barrier_waiter_t* handles[max_cap];
	std::atomic<int> complete_count{ 0 };
	int gen_payload_sum = 0;

	explicit model_barrier_t(size_t init_max) noexcept
		: max_await_count(init_max), slot_count(0), commit_count(0), release_await_count(0) {
		for (size_t i = 0; i < max_cap; ++i) {
			handles[i] = nullptr;
		}
	}

	// Exact copy of iris_barrier_t::release() (L1072-1085)
	void release(size_t count = 1) noexcept {
		const size_t current_max = max_await_count.load(std::memory_order_acquire);
		release_await_count.fetch_add(count, std::memory_order_relaxed);
		size_t prev = commit_count.fetch_add(count, std::memory_order_acq_rel);
		if (prev + count == current_max) {
			complete(current_max);
		}
	}

	// Exact copy of iris_barrier_t::await_suspend() (L1087-1110)
	void await_suspend(barrier_waiter_t* w) noexcept {
		const size_t current_max = max_await_count.load(std::memory_order_acquire);
		size_t index = slot_count.fetch_add(1, std::memory_order_relaxed);
		GENMC_ASSERT(index < current_max);
		if (w != nullptr) {
			handles[index] = w;
		}
		size_t prev = commit_count.fetch_add(1, std::memory_order_acq_rel);
		if (prev + 1 == current_max) {
			complete(current_max);
		}
	}

	// Exact copy of iris_barrier_t::complete() (L1134-1167)
	void complete(size_t last_max_await_count) noexcept {
		barrier_waiter_t* local_snap[max_cap];
		size_t snap_n = 0;
		for (size_t i = 0; i < last_max_await_count; ++i) {
			if (handles[i] != nullptr) {
				local_snap[snap_n++] = handles[i];
				handles[i] = nullptr;
			}
		}

		size_t old = commit_count.exchange(0, std::memory_order_release);
		GENMC_ASSERT(old == last_max_await_count);
		slot_count.store(0, std::memory_order_relaxed);
		max_await_count.store(last_max_await_count - release_await_count.exchange(0, std::memory_order_relaxed), std::memory_order_release);

		complete_count.fetch_add(1, std::memory_order_release);

		for (size_t i = 0; i < snap_n; ++i) {
			// Read non-atomic payload written by each peer before await_suspend!
			gen_payload_sum += local_snap[i]->payload;
			local_snap[i]->resumed.fetch_add(1, std::memory_order_release);
		}
	}
};

struct barrier_ctx_t {
	model_barrier_t barrier{ 3 };
	barrier_waiter_t w1;
	barrier_waiter_t w2;
};

static void* t1_fn(void* arg) {
	auto* c = static_cast<barrier_ctx_t*>(arg);
	c->w1.id = 1;
	c->w1.payload = 10;
	c->barrier.await_suspend(&c->w1);
	return nullptr;
}

static void* t2_fn(void* arg) {
	auto* c = static_cast<barrier_ctx_t*>(arg);
	c->w2.id = 2;
	c->w2.payload = 20;
	c->barrier.await_suspend(&c->w2);
	return nullptr;
}

static void* t3_fn(void* arg) {
	auto* c = static_cast<barrier_ctx_t*>(arg);
	c->barrier.release(1);
	return nullptr;
}

int main() {
	barrier_ctx_t c;

	// Generation 1: 2 waiters + 1 release(1) (max_await_count: 3 -> 2)
	auto a = iris_genmc::spawn(t1_fn, &c);
	auto b = iris_genmc::spawn(t2_fn, &c);
	auto r = iris_genmc::spawn(t3_fn, &c);
	iris_genmc::join(a);
	iris_genmc::join(b);
	iris_genmc::join(r);

	GENMC_ASSERT(c.barrier.complete_count.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.barrier.max_await_count.load(std::memory_order_acquire) == 2);
	GENMC_ASSERT(c.w1.resumed.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.w2.resumed.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.barrier.gen_payload_sum == 30);

	// Generation 2: reuse barrier with shrunk max_await_count == 2!
	auto a2 = iris_genmc::spawn(t1_fn, &c);
	auto b2 = iris_genmc::spawn(t2_fn, &c);
	iris_genmc::join(a2);
	iris_genmc::join(b2);

	GENMC_ASSERT(c.barrier.complete_count.load(std::memory_order_acquire) == 2);
	GENMC_ASSERT(c.w1.resumed.load(std::memory_order_acquire) == 2);
	GENMC_ASSERT(c.w2.resumed.load(std::memory_order_acquire) == 2);
	GENMC_ASSERT(c.barrier.gen_payload_sum == 60);
	return 0;
}
