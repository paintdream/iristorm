// GenMC weak-memory verification (RC11 / ARMv8) for iris_pipe_t
// (src/iris_coroutine.h lines 908-1021):
//   - Fast-path / slow-path dual-counter synchronization (prepared_count, waiting_count)
//     with mutex fallback (handle_lock) closing the lost-wakeup window between
//     await_suspend() and emplace().
//   - Concurrent 2 producers (emplace) x 2 consumers (await_suspend + await_resume)
//     checking:
//       1. Zero lost wakeups (both consumers resumed & receive distinct elements)
//       2. Zero C++11 data races on non-atomic element & waiter queues
//       3. Zero double-resume or out-of-bounds pop

#include "mock_worker.h"

extern "C" {
typedef struct { int __private; } __VERIFIER_mutex_t;
extern int __VERIFIER_mutex_init(__VERIFIER_mutex_t*, const long*) noexcept;
extern int __VERIFIER_mutex_lock(__VERIFIER_mutex_t*) noexcept;
extern int __VERIFIER_mutex_unlock(__VERIFIER_mutex_t*) noexcept;
}

struct genmc_mutex_t {
	__VERIFIER_mutex_t m;
	genmc_mutex_t() noexcept { __VERIFIER_mutex_init(&m, nullptr); }
	void lock() noexcept { __VERIFIER_mutex_lock(&m); }
	void unlock() noexcept { __VERIFIER_mutex_unlock(&m); }
};

struct lock_guard_t {
	genmc_mutex_t& mtx;
	bool locked;
	explicit lock_guard_t(genmc_mutex_t& m) noexcept : mtx(m), locked(true) { mtx.lock(); }
	void unlock() noexcept {
		if (locked) {
			locked = false;
			mtx.unlock();
		}
	}
	~lock_guard_t() noexcept { unlock(); }
};

struct pipe_waiter_t {
	int received = 0;
	std::atomic<int> resumed{ 0 };
};

// Mirrors iris_pipe_t (L908-1021) with exact atomic orderings and mutex discipline.
struct model_pipe_t {
	static constexpr size_t cap = 4;
	std::atomic<size_t> prepared_count{ 0 };
	std::atomic<size_t> waiting_count{ 0 };
	genmc_mutex_t handle_lock;
	genmc_mutex_t data_lock; // protects ring of elements

	pipe_waiter_t* handles[cap] = {};
	size_t h_head = 0;
	size_t h_tail = 0;

	int elements[cap] = {};
	size_t e_head = 0;
	size_t e_tail = 0;

	bool flush_prepared() noexcept {
		size_t prepared = prepared_count.load(std::memory_order_acquire);
		while (prepared != 0) {
			if (prepared_count.compare_exchange_strong(prepared, prepared - 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
				return true;
			}
		}
		return false;
	}

	bool flush_waiting() noexcept {
		size_t waiting = waiting_count.load(std::memory_order_acquire);
		while (waiting != 0) {
			if (waiting_count.compare_exchange_strong(waiting, waiting - 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
				return true;
			}
		}
		return false;
	}

	int await_resume() noexcept {
		lock_guard_t guard(data_lock);
		GENMC_ASSERT(e_head < e_tail);
		return elements[e_head++];
	}

	void dispatch(pipe_waiter_t* w) noexcept {
		int prev = w->resumed.fetch_add(1, std::memory_order_relaxed);
		GENMC_ASSERT(prev == 0);
		w->received = await_resume();
	}

	// Exact mirror of iris_pipe_t::await_suspend() (L918-940)
	void await_suspend(pipe_waiter_t* w) noexcept {
		if (flush_prepared()) {
			dispatch(w);
			return;
		}
		lock_guard_t guard(handle_lock);
		if (flush_prepared()) {
			guard.unlock();
			dispatch(w);
			return;
		}
		handles[h_tail++] = w;
		waiting_count.fetch_add(1, std::memory_order_release);
	}

	// Exact mirror of iris_pipe_t::emplace() (L951-984)
	void emplace(int elem) noexcept {
		{
			lock_guard_t guard(data_lock);
			elements[e_tail++] = elem;
		}
		if (flush_waiting()) {
			pipe_waiter_t* w = nullptr;
			{
				lock_guard_t guard(handle_lock);
				GENMC_ASSERT(h_head < h_tail);
				w = handles[h_head++];
			}
			dispatch(w);
			return;
		}
		lock_guard_t guard(handle_lock);
		if (flush_waiting()) {
			GENMC_ASSERT(h_head < h_tail);
			pipe_waiter_t* w = handles[h_head++];
			guard.unlock();
			dispatch(w);
			return;
		}
		prepared_count.fetch_add(1, std::memory_order_release);
	}
};

struct pipe_ctx_t {
	model_pipe_t pipe;
	pipe_waiter_t w1;
	pipe_waiter_t w2;
};

static void* t1_fn(void* arg) {
	auto* c = static_cast<pipe_ctx_t*>(arg);
	c->pipe.emplace(10);
	c->pipe.await_suspend(&c->w1);
	return nullptr;
}

static void* t2_fn(void* arg) {
	auto* c = static_cast<pipe_ctx_t*>(arg);
	c->pipe.await_suspend(&c->w2);
	c->pipe.emplace(20);
	return nullptr;
}

int main() {
	pipe_ctx_t c;

	auto a = iris_genmc::spawn(t1_fn, &c);
	auto b = iris_genmc::spawn(t2_fn, &c);
	iris_genmc::join(a);
	iris_genmc::join(b);

	GENMC_ASSERT(c.w1.resumed.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.w2.resumed.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(c.w1.received + c.w2.received == 30);
	GENMC_ASSERT(c.pipe.prepared_count.load(std::memory_order_acquire) == 0);
	GENMC_ASSERT(c.pipe.waiting_count.load(std::memory_order_acquire) == 0);
	return 0;
}
