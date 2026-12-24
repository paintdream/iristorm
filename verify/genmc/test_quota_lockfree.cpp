// GenMC weak-memory verification (RC11 / ARMv8) for REAL iris::iris_quota_t<size_t, 2>
// (src/iris_common.h lines 3249-3341):
//   - Initial quota: { 3, 2 }
//   - 3 concurrent threads attempt overlapping multi-dimensional acquire() calls
//     ({2, 1}, {2, 2}, {1, 2}) that force partial-acquisition rollback on dim 0 when dim 1 fails!
// Verifies:
//   1. Conservation & no oversubscription: at every instant, sum of held quotas <= { 3, 2 }
//      and quota.get() never underflows
//   2. Zero lost quota after rollback and release: final quota.get() == { 3, 2 }

#include "mock_worker.h"

using test_quota_t = iris::iris_quota_t<size_t, 2>;

struct quota_ctx_t {
	test_quota_t quota;
	std::atomic<size_t> held0{ 0 };
	std::atomic<size_t> held1{ 0 };

	quota_ctx_t() noexcept : quota({ 3u, 2u }) {}
};

static void try_acquire_and_release(quota_ctx_t* c, size_t a0, size_t a1) noexcept {
	if (c->quota.acquire({ a0, a1 })) {
		size_t h0 = c->held0.fetch_add(a0, std::memory_order_acq_rel) + a0;
		size_t h1 = c->held1.fetch_add(a1, std::memory_order_acq_rel) + a1;
		// No oversubscription!
		GENMC_ASSERT(h0 <= 3u);
		GENMC_ASSERT(h1 <= 2u);
		c->held0.fetch_sub(a0, std::memory_order_acq_rel);
		c->held1.fetch_sub(a1, std::memory_order_acq_rel);
		c->quota.release({ a0, a1 });
	}
}

static void* t1_fn(void* arg) {
	try_acquire_and_release(static_cast<quota_ctx_t*>(arg), 2u, 1u);
	return nullptr;
}

static void* t2_fn(void* arg) {
	try_acquire_and_release(static_cast<quota_ctx_t*>(arg), 2u, 2u);
	return nullptr;
}

static void* t3_fn(void* arg) {
	try_acquire_and_release(static_cast<quota_ctx_t*>(arg), 1u, 2u);
	return nullptr;
}

int main() {
	quota_ctx_t c;

	auto a = iris_genmc::spawn(t1_fn, &c);
	auto b = iris_genmc::spawn(t2_fn, &c);
	auto d = iris_genmc::spawn(t3_fn, &c);
	iris_genmc::join(a);
	iris_genmc::join(b);
	iris_genmc::join(d);

	auto final_q = c.quota.get();
	GENMC_ASSERT(final_q[0] == 3u);
	GENMC_ASSERT(final_q[1] == 2u);
	GENMC_ASSERT(c.held0.load(std::memory_order_acquire) == 0u);
	GENMC_ASSERT(c.held1.load(std::memory_order_acquire) == 0u);
	return 0;
}
