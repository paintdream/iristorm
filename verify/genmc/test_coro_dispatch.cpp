// GenMC weak-memory verification (RC11 / ARMv8) for iris_coroutine_dispatch_t
// (src/iris_coroutine.h lines 1191-1244) using REAL iris::iris_dispatcher_t:
//   - Constructor allocates `routine` capturing `[this]` awaiter, orders `first -> routine`,
//     and immediately dispatches `first` (so a worker thread can run & complete `first`
//     BEFORE the caller reaches `await_suspend`!).
//   - Caller then enters `await_suspend(handle)`: writes non-atomic `info_handle` and calls
//     `dispatcher.dispatch(std::move(routine))`.
//   - When `routine` fires, it dispatches `info_handle`, and the resumed coroutine immediately
//     destroys the awaiter (`__VERIFIER_free`).
// Verifies via __VERIFIER_malloc / __VERIFIER_free:
//   1. Zero C++11 data race on non-atomic `info_handle` and upstream `first_result`
//   2. Zero Use-After-Free when the awaiting coroutine destroys `iris_coroutine_dispatch_t`
//      immediately upon resumption
//   3. Exact single resumption (no lost wakeup, no double resume)

#include "mock_worker.h"

using iris_genmc::mock_worker_t;
using iris_genmc::test_warp_t;

template <typename Sig>
struct cd_small_fn_t;

template <typename R, typename Arg>
struct cd_small_fn_t<R(Arg)> {
	using invoke_t = R (*)(void*, Arg);
	invoke_t fn = nullptr;
	void* ctx = nullptr;

	cd_small_fn_t() noexcept = default;
	cd_small_fn_t(invoke_t f, void* c) noexcept : fn(f), ctx(c) {}
	cd_small_fn_t(const cd_small_fn_t& rhs) noexcept : fn(rhs.fn), ctx(rhs.ctx) {}
	cd_small_fn_t(cd_small_fn_t&& rhs) noexcept : fn(rhs.fn), ctx(rhs.ctx) {
		rhs.fn = nullptr;
		rhs.ctx = nullptr;
	}
	cd_small_fn_t& operator=(const cd_small_fn_t& rhs) noexcept {
		fn = rhs.fn;
		ctx = rhs.ctx;
		return *this;
	}
	cd_small_fn_t& operator=(cd_small_fn_t&& rhs) noexcept {
		fn = rhs.fn;
		ctx = rhs.ctx;
		rhs.fn = nullptr;
		rhs.ctx = nullptr;
		return *this;
	}
	explicit operator bool() const noexcept { return fn != nullptr; }
	R operator()(Arg a) const { return fn(ctx, a); }
};

struct cd_disp_t : iris::iris_dispatcher_t<test_warp_t, cd_disp_t, cd_small_fn_t> {
	using base_t = iris::iris_dispatcher_t<test_warp_t, cd_disp_t, cd_small_fn_t>;
	using routine_handle_t = typename base_t::routine_handle_t;
	explicit cd_disp_t(mock_worker_t& w) noexcept : base_t(w) {}
	void dispatcher_complete() noexcept {}
	void dispatcher_enter_execute(const routine_handle_t&) noexcept {}
	void dispatcher_leave_execute(const routine_handle_t&) noexcept {}
};

using routine_handle_t = cd_disp_t::routine_handle_t;
using fn_t = cd_small_fn_t<void(const routine_handle_t&)>;

struct coro_dispatch_awaiter_t;

struct cd_ctx_t {
	mock_worker_t worker;
	cd_disp_t disp;
	int first_result = 0; // non-atomic: written by `first`, read by resumed coroutine!
	std::atomic<int> resume_count{ 0 };
	std::atomic<int> observed_result{ 0 };
	std::atomic<int> resumed_handle{ 0 };
	coro_dispatch_awaiter_t* awaiter = nullptr;

	cd_ctx_t() noexcept : worker(), disp(worker) {}
};

// Mirrors iris_coroutine_dispatch_t (src/iris_coroutine.h lines 1192-1244)
struct coro_dispatch_awaiter_t {
	cd_ctx_t* ctx;
	routine_handle_t routine;
	int info_handle = 0; // non-atomic: written in await_suspend, read in routine callback!

	static void on_complete(void* p, const routine_handle_t&) noexcept {
		auto* self = static_cast<coro_dispatch_awaiter_t*>(p);
		if (self->info_handle != 0) {
			int h = self->info_handle;
			cd_ctx_t* c = self->ctx;
			// Mirrors dispatch(std::move(info)): after publishing h, resumer may
			// immediately resume and destroy *self!
			c->resumed_handle.store(h, std::memory_order_release);
		}
	}

	coro_dispatch_awaiter_t(cd_ctx_t* c, routine_handle_t&& first) noexcept : ctx(c) {
		routine = ctx->disp.allocate(nullptr, fn_t(&on_complete, this));
		ctx->disp.order(first, routine);
		ctx->disp.dispatch(std::move(first));
	}

	void await_suspend(int handle) noexcept {
		GENMC_ASSERT(info_handle == 0);
		info_handle = handle;
		ctx->disp.dispatch(std::move(routine));
	}
};

static void on_first_work(void* p, const routine_handle_t&) noexcept {
	auto* ctx = static_cast<cd_ctx_t*>(p);
	ctx->first_result = 777;
}

static void resume_and_destroy(cd_ctx_t* c, coro_dispatch_awaiter_t* aw) noexcept {
	int prev = c->resume_count.fetch_add(1, std::memory_order_relaxed);
	GENMC_ASSERT(prev == 0);
	int r = c->first_result; // non-atomic read: catches missing happens-before!
	c->observed_result.store(r, std::memory_order_release);
	GENMC_ASSERT(!aw->routine);
	aw->~coro_dispatch_awaiter_t();
	__VERIFIER_free(aw);
}

static void* worker_poll_fn(void* arg) {
	auto* c = static_cast<cd_ctx_t*>(arg);
	c->worker.poll_one();
	c->worker.poll_one();
	return nullptr;
}

static void* caller_suspend_fn(void* arg) {
	auto* c = static_cast<cd_ctx_t*>(arg);
	c->awaiter->await_suspend(42);
	return nullptr;
}

static void* resumer_fn(void* arg) {
	auto* c = static_cast<cd_ctx_t*>(arg);
	int h = c->resumed_handle.load(std::memory_order_acquire);
	if (h != 0 && c->resumed_handle.compare_exchange_strong(h, 0, std::memory_order_acq_rel, std::memory_order_relaxed)) {
		GENMC_ASSERT(h == 42);
		resume_and_destroy(c, c->awaiter);
	}
	return nullptr;
}

int main() {
	cd_ctx_t c;
	routine_handle_t first = c.disp.allocate(nullptr, fn_t(&on_first_work, &c));
	void* mem = __VERIFIER_malloc(sizeof(coro_dispatch_awaiter_t));
	GENMC_ASSERT(mem != nullptr);
	c.awaiter = new (mem) coro_dispatch_awaiter_t(&c, std::move(first));

	// Worker thread races to execute `first` BEFORE/DURING caller's `await_suspend`!
	auto tw = iris_genmc::spawn(worker_poll_fn, &c);
	auto tc = iris_genmc::spawn(caller_suspend_fn, &c);
	auto tr = iris_genmc::spawn(resumer_fn, &c);
	iris_genmc::join(tw);
	iris_genmc::join(tc);
	iris_genmc::join(tr);

	c.worker.drain_single_threaded();

	int h = c.resumed_handle.load(std::memory_order_acquire);
	if (h != 0) {
		GENMC_ASSERT(h == 42);
		resume_and_destroy(&c, c.awaiter);
	}

	GENMC_ASSERT(c.resume_count.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.observed_result.load(std::memory_order_acquire) == 777);
	GENMC_ASSERT(c.disp.get_pending_count() == 0);
	return 0;
}
