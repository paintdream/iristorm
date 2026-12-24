#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <type_traits>
#include <utility>

// Official GenMC runtime intrinsics (from genmc_internal.h).
// Calling these directly lets us compile unmodified C++17 headers (src/iris_dispatcher.h)
// via clang++ -emit-llvm without glibc/libstdc++ pthread.h header collisions.
extern "C" {
typedef long __VERIFIER_thread_t;
extern int __VERIFIER_thread_create(const void* attr, void* (*start_routine)(void*), void* arg) noexcept;
extern void* __VERIFIER_thread_join(__VERIFIER_thread_t th) noexcept;
extern __VERIFIER_thread_t __VERIFIER_thread_self(void) noexcept;
extern void __VERIFIER_assert_fail(const char* expr, const char* file, int line) noexcept;
extern void* __VERIFIER_malloc(size_t size) noexcept;
extern void __VERIFIER_free(void* ptr) noexcept;
}

#define GENMC_ASSERT(e) ((void)((e) ? ((void)0) : __VERIFIER_assert_fail(#e, __FILE__, __LINE__)))
#define IRIS_ASSERT(e) GENMC_ASSERT(e)

// Keep iris_common.h / iris_dispatcher.h lean for GenMC (no atomic_wait / debug fences).
#define IRIS_NO_ATOMIC_WAIT 1
#define IRIS_DEBUG 0

#include "iris_dispatcher.h"

namespace iris_genmc {

inline __VERIFIER_thread_t spawn(void* (*fn)(void*), void* arg) noexcept {
	return static_cast<__VERIFIER_thread_t>(__VERIFIER_thread_create(nullptr, fn, arg));
}

inline void join(__VERIFIER_thread_t th) noexcept {
	__VERIFIER_thread_join(th);
}

// Ultra-lean, zero-mutex, zero-type-punning mock async_worker for GenMC model checking
// of the real iris::iris_warp_t<mock_worker_t, true> implementation.
// Uses typed heap nodes (malloc/free) so GenMC avoids mixed-size access false positives
// AND automatically checks for use-after-free / double-free on task objects!
struct mock_worker_t {
	static constexpr size_t max_queue = 12;

	struct task_base_t {
		task_base_t* next = nullptr;
		void (*invoker)(task_base_t*) = nullptr;
		void* fn_ptr = nullptr;
	};

	using normal_task_t = task_base_t;

	template <typename T>
	struct general_allocator_t {
		T* allocate(size_t n) noexcept {
			void* mem = __VERIFIER_malloc(sizeof(T) * n);
			GENMC_ASSERT(mem != nullptr);
			return static_cast<T*>(mem);
		}
		void deallocate(T* p, size_t /*n*/) noexcept {
			__VERIFIER_free(p);
		}
	};

	mock_worker_t() noexcept : enq_pos(0) {
		for (size_t i = 0; i < max_queue; ++i) {
			queue_slots[i].store(nullptr, std::memory_order_relaxed);
		}
	}

	size_t get_thread_count() const noexcept {
		return 2;
	}

	size_t get_current_thread_index() const noexcept {
		return static_cast<size_t>(__VERIFIER_thread_self());
	}

	template <typename callable_t>
	task_base_t* new_task(callable_t&& func) noexcept {
		using decayed_t = typename std::decay<callable_t>::type;
		void* base_mem = __VERIFIER_malloc(sizeof(task_base_t));
		void* fn_mem = __VERIFIER_malloc(sizeof(decayed_t));
		GENMC_ASSERT(base_mem != nullptr && fn_mem != nullptr);
		auto* fn = new (fn_mem) decayed_t(std::forward<callable_t>(func));
		auto* base = new (base_mem) task_base_t();
		base->next = nullptr;
		base->fn_ptr = fn;
		base->invoker = [](task_base_t* self) {
			auto* f = static_cast<decayed_t*>(self->fn_ptr);
			(*f)();
			f->~decayed_t();
			__VERIFIER_free(f);
			__VERIFIER_free(self);
		};
		return base;
	}

	void execute_task(task_base_t* p) {
		p->invoker(p);
	}

	void queue_task(task_base_t* p, size_t /*priority*/ = 0) noexcept {
		size_t idx = enq_pos.fetch_add(1, std::memory_order_relaxed);
		GENMC_ASSERT(idx < max_queue);
		queue_slots[idx].store(p, std::memory_order_release);
	}

	template <typename callable_t>
	void queue(callable_t&& func, size_t priority = 0) noexcept {
		queue_task(new_task(std::forward<callable_t>(func)), priority);
	}

	// Claim at most one queued task without executing it.
	task_base_t* pop_task() noexcept {
		size_t limit = enq_pos.load(std::memory_order_acquire);
		GENMC_ASSERT(limit <= max_queue);
		for (size_t i = 0; i < limit; ++i) {
			task_base_t* p = queue_slots[i].load(std::memory_order_acquire);
			if (p != nullptr) {
				if (queue_slots[i].compare_exchange_strong(p, nullptr, std::memory_order_acq_rel, std::memory_order_relaxed)) {
					return p;
				}
			}
		}
		return nullptr;
	}

	// Claim and execute at most one queued task without spin loops.
	bool poll_one() {
		task_base_t* p = pop_task();
		if (p != nullptr) {
			execute_task(p);
			return true;
		}
		return false;
	}

	bool poll() {
		return poll_one();
	}

	bool empty() const noexcept {
		size_t limit = enq_pos.load(std::memory_order_acquire);
		GENMC_ASSERT(limit <= max_queue);
		for (size_t i = 0; i < limit; ++i) {
			if (queue_slots[i].load(std::memory_order_acquire) != nullptr) {
				return false;
			}
		}
		return true;
	}

	void drain_single_threaded() {
		while (poll_one()) {}
	}

	std::atomic<task_base_t*> queue_slots[max_queue];
	std::atomic<size_t> enq_pos;
};

using test_warp_t = iris::iris_warp_t<mock_worker_t, true>;

inline test_warp_t* g_tls_warp_slots[8] = {};

} // namespace iris_genmc

namespace iris {
template <>
struct iris_static_instance_t<iris_genmc::test_warp_t*> {
	static iris_genmc::test_warp_t*& get_thread_local() noexcept {
		__VERIFIER_thread_t tid = __VERIFIER_thread_self();
		GENMC_ASSERT(tid >= 0 && tid < 8);
		return iris_genmc::g_tls_warp_slots[tid];
	}
};
} // namespace iris
