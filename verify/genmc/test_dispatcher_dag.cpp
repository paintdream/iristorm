// GenMC weak-memory verification (RC11 / ARMv8) for REAL iris::iris_dispatcher_t:
//   1. Diamond DAG (A -> {B, C} -> D) with non-atomic payload writes in A, B, C
//      read in D (verifies lock_count acq_rel synchronization across edges).
//   2. Junction overflow fan-out (A -> 5 children, exercising is_junction node creation).
//   3. Concurrent defer() + async dispatch() racing with execute()'s in-flight lock_count
//      decrement (verifies zero UAF and exact single dispatcher_complete() invocation).

#include "mock_worker.h"

using iris_genmc::mock_worker_t;
using iris_genmc::test_warp_t;

// Lightweight move-only callable wrapper (avoids std::function / memcpy in GenMC IR).
template <typename Sig>
struct small_fn_t;

template <typename R, typename Arg>
struct small_fn_t<R(Arg)> {
	using invoke_t = R (*)(void*, Arg);
	invoke_t fn = nullptr;
	void* ctx = nullptr;

	small_fn_t() noexcept = default;
	small_fn_t(invoke_t f, void* c) noexcept : fn(f), ctx(c) {}
	small_fn_t(const small_fn_t& rhs) noexcept : fn(rhs.fn), ctx(rhs.ctx) {}
	small_fn_t(small_fn_t&& rhs) noexcept : fn(rhs.fn), ctx(rhs.ctx) {
		rhs.fn = nullptr;
		rhs.ctx = nullptr;
	}
	small_fn_t& operator=(const small_fn_t& rhs) noexcept {
		fn = rhs.fn;
		ctx = rhs.ctx;
		return *this;
	}
	small_fn_t& operator=(small_fn_t&& rhs) noexcept {
		fn = rhs.fn;
		ctx = rhs.ctx;
		rhs.fn = nullptr;
		rhs.ctx = nullptr;
		return *this;
	}
	explicit operator bool() const noexcept { return fn != nullptr; }
	R operator()(Arg a) const { return fn(ctx, a); }
};

struct test_disp_t : iris::iris_dispatcher_t<test_warp_t, test_disp_t, small_fn_t> {
	using base_t = iris::iris_dispatcher_t<test_warp_t, test_disp_t, small_fn_t>;
	using routine_handle_t = typename base_t::routine_handle_t;

	explicit test_disp_t(mock_worker_t& w) noexcept : base_t(w) {}
	void dispatcher_complete() noexcept {
		complete_count.fetch_add(1, std::memory_order_release);
	}
	void dispatcher_enter_execute(const routine_handle_t&) noexcept {}
	void dispatcher_leave_execute(const routine_handle_t&) noexcept {}

	std::atomic<int> complete_count{ 0 };
};

struct dag_ctx_t {
	mock_worker_t worker;
	test_disp_t disp;
	// Non-atomic payloads passed along DAG edges (GenMC flags ANY missing happens-before as data race!)
	int val_a = 0;
	int val_b = 0;
	int val_c = 0;
	int val_d = 0;
	std::atomic<void*> deferred_raw{ nullptr };
	std::atomic<int> extra_count{ 0 };

	dag_ctx_t() noexcept : worker(), disp(worker) {}
};

using rh_t = const test_disp_t::routine_handle_t&;

static void task_a(void* p, rh_t h) {
	auto* c = static_cast<dag_ctx_t*>(p);
	c->val_a = 10;
	// Defer A's completion to another thread so execute() races with external dispatch()!
	auto d = c->disp.defer(h);
	void* raw = d.move();
	c->deferred_raw.store(raw, std::memory_order_release);
}

static void task_b(void* p, rh_t) {
	auto* c = static_cast<dag_ctx_t*>(p);
	GENMC_ASSERT(c->val_a == 10);
	c->val_b = c->val_a + 1;
}

static void task_c(void* p, rh_t) {
	auto* c = static_cast<dag_ctx_t*>(p);
	GENMC_ASSERT(c->val_a == 10);
	c->val_c = c->val_a + 2;
}

static void task_extra(void* p, rh_t) {
	auto* c = static_cast<dag_ctx_t*>(p);
	GENMC_ASSERT(c->val_a == 10);
	c->extra_count.fetch_add(1, std::memory_order_relaxed);
}

static void task_d(void* p, rh_t) {
	auto* c = static_cast<dag_ctx_t*>(p);
	GENMC_ASSERT(c->val_b == 11);
	GENMC_ASSERT(c->val_c == 12);
	c->val_d = c->val_b + c->val_c;
}

static void* worker1_fn(void* arg) {
	auto* c = static_cast<dag_ctx_t*>(arg);
	c->worker.poll_one();
	c->worker.poll_one();
	return nullptr;
}

static void* worker2_fn(void* arg) {
	auto* c = static_cast<dag_ctx_t*>(arg);
	// Release A's deferred handle concurrently with task_a returning in execute()!
	void* raw = c->deferred_raw.exchange(nullptr, std::memory_order_acq_rel);
	if (raw != nullptr) {
		test_disp_t::routine_handle_t h(reinterpret_cast<test_disp_t::routine_t*>(raw));
		c->disp.dispatch(std::move(h));
	}
	c->worker.poll_one();
	return nullptr;
}

int main() {
	dag_ctx_t c;

	// Build DAG with 5 outgoing edges from A (exercises is_junction overflow node!)
	auto a = c.disp.allocate(nullptr, test_disp_t::function_t(&task_a, &c));
	auto b = c.disp.allocate(nullptr, test_disp_t::function_t(&task_b, &c));
	auto cc = c.disp.allocate(nullptr, test_disp_t::function_t(&task_c, &c));
	auto e1 = c.disp.allocate(nullptr, test_disp_t::function_t(&task_extra, &c));
	auto e2 = c.disp.allocate(nullptr, test_disp_t::function_t(&task_extra, &c));
	auto e3 = c.disp.allocate(nullptr, test_disp_t::function_t(&task_extra, &c));
	auto d = c.disp.allocate(nullptr, test_disp_t::function_t(&task_d, &c));

	c.disp.order(a, b);
	c.disp.order(a, cc);
	c.disp.order(a, e1);
	c.disp.order(a, e2);
	c.disp.order(a, e3); // 5th child triggers is_junction node creation!
	c.disp.order(b, d);
	c.disp.order(cc, d);

	c.disp.dispatch(std::move(a));
	c.disp.dispatch(std::move(b));
	c.disp.dispatch(std::move(cc));
	c.disp.dispatch(std::move(e1));
	c.disp.dispatch(std::move(e2));
	c.disp.dispatch(std::move(e3));
	c.disp.dispatch(std::move(d));

	auto t1 = iris_genmc::spawn(worker1_fn, &c);
	auto t2 = iris_genmc::spawn(worker2_fn, &c);
	iris_genmc::join(t1);
	iris_genmc::join(t2);

	// If worker2 ran before task_a published deferred_raw, release it now
	void* raw = c.deferred_raw.exchange(nullptr, std::memory_order_acq_rel);
	if (raw != nullptr) {
		test_disp_t::routine_handle_t h(reinterpret_cast<test_disp_t::routine_t*>(raw));
		c.disp.dispatch(std::move(h));
	}

	c.worker.drain_single_threaded();

	GENMC_ASSERT(c.val_d == 23);
	GENMC_ASSERT(c.extra_count.load(std::memory_order_relaxed) == 3);
	GENMC_ASSERT(c.disp.get_pending_count() == 0);
	GENMC_ASSERT(c.disp.complete_count.load(std::memory_order_acquire) == 1);
	return 0;
}
