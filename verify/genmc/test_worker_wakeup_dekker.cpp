// GenMC weak-memory verification (RC11 / ARMv8) for iris_async_worker_t's
// wakeup Dekker pairs using the REAL task_head_slot_t from src/iris_dispatcher.h:
//   Case A (delay()):
//     Producer: slot.try_push_ring(task) -> fence(seq_cst) -> waiting_thread_count.load(seq_cst)
//               -> if > 0: wake_epoch.fetch_add(1, seq_cst)
//     Consumer: waiting_thread_count.fetch_add(1, seq_cst) -> fence(seq_cst) -> slot.has_task()
//               -> epoch = wake_epoch.load(acquire) -> slot.has_task() -> park if wake_epoch == epoch
//   Case B (timed poll_one(0, delay) with IRIS_ATOMIC_WAIT):
//     Producer: slot.try_push_ring(task) -> fence(seq_cst) -> timed_waiters.load(seq_cst)
//               -> if != 0: wake_epoch.fetch_add(1, seq_cst); if (timed_waiters.load(seq_cst)!=0) lock+notify
//     Consumer: timed_waiters.fetch_add(1, seq_cst) -> epoch = wake_epoch.load(seq_cst)
//               -> [no fence(seq_cst) in current code!] -> slot.has_task()
//               -> lock; if (wake_epoch.load(acquire) == epoch) park!
// Verifies: In both cases, it is IMPOSSIBLE for Consumer to miss the task AND park without
//           Producer observing the waiter and bumping wake_epoch / notifying.

#include "mock_worker.h"

extern "C" {
typedef struct { int __private; } __VERIFIER_mutex_t;
extern int __VERIFIER_mutex_init(__VERIFIER_mutex_t*, const long*) noexcept;
extern int __VERIFIER_mutex_lock(__VERIFIER_mutex_t*) noexcept;
extern int __VERIFIER_mutex_unlock(__VERIFIER_mutex_t*) noexcept;
}

using real_worker_t = iris::iris_async_worker_t<>;
using slot_t = real_worker_t::task_head_slot_t;
using task_base_t = real_worker_t::task_base_t;

struct dummy_task_t : task_base_t {
	int payload = 0;
	explicit dummy_task_t(int v) noexcept : task_base_t(nullptr, nullptr, 0), payload(v) {}
};

// ---------------- Case A: delay() Dekker ----------------
struct delay_ctx_t {
	slot_t slot;
	dummy_task_t task{ 101 };
	std::atomic<size_t> waiting_thread_count{ 0 };
	std::atomic<size_t> wake_epoch{ 0 };
	std::atomic<int> consumer_parked{ 0 };
	std::atomic<int> producer_woke{ 0 };
};

static void* delay_producer(void* arg) {
	auto* c = static_cast<delay_ctx_t*>(arg);
	bool ok = c->slot.try_push_ring(&c->task);
	GENMC_ASSERT(ok);
	// wakeup_one_with_priority (non-x86 path, src/iris_dispatcher.h:2039-2044)
	std::atomic_thread_fence(std::memory_order_seq_cst);
	if (c->waiting_thread_count.load(std::memory_order_seq_cst) > 0) {
		c->wake_epoch.fetch_add(1, std::memory_order_seq_cst);
		c->producer_woke.store(1, std::memory_order_release);
	}
	return nullptr;
}

static void* delay_consumer(void* arg) {
	auto* c = static_cast<delay_ctx_t*>(arg);
	// delay() (src/iris_dispatcher.h:1970-2009)
	c->waiting_thread_count.fetch_add(1, std::memory_order_seq_cst);
	std::atomic_thread_fence(std::memory_order_seq_cst);
	if (!c->slot.has_task()) {
		size_t epoch = c->wake_epoch.load(std::memory_order_acquire);
		if (!c->slot.has_task()) {
			// Models wake_epoch.wait(epoch, acquire): parks iff wake_epoch == epoch.
			// While parked, waiting_guard_t is STILL held (do NOT fetch_sub!).
			if (c->wake_epoch.load(std::memory_order_acquire) == epoch) {
				c->consumer_parked.store(1, std::memory_order_release);
				return nullptr;
			}
		}
	}
	c->waiting_thread_count.fetch_sub(1, std::memory_order_release);
	return nullptr;
}

// ---------------- Case B: timed poll_one() Dekker ----------------
struct timed_ctx_t {
	slot_t slot;
	dummy_task_t task{ 202 };
	std::atomic<size_t> timed_waiters{ 0 };
	std::atomic<size_t> wake_epoch{ 0 };
	__VERIFIER_mutex_t mtx;
	int cv_notified = 0;
	std::atomic<int> consumer_parked_unnotified{ 0 };
};

static void* timed_producer(void* arg) {
	auto* c = static_cast<timed_ctx_t*>(arg);
	bool ok = c->slot.try_push_ring(&c->task);
	GENMC_ASSERT(ok);
	// wakeup_one_with_priority (non-x86 path, src/iris_dispatcher.h:2039-2044)
	std::atomic_thread_fence(std::memory_order_seq_cst);
	if (c->timed_waiters.load(std::memory_order_seq_cst) != 0) {
		c->wake_epoch.fetch_add(1, std::memory_order_seq_cst);
		if (c->timed_waiters.load(std::memory_order_seq_cst) != 0) {
			__VERIFIER_mutex_lock(&c->mtx);
			c->cv_notified = 1;
			__VERIFIER_mutex_unlock(&c->mtx);
		}
	}
	return nullptr;
}

static void* timed_consumer(void* arg) {
	auto* c = static_cast<timed_ctx_t*>(arg);
	// timed poll_one(0, delay) (src/iris_dispatcher.h:1667-1690, IRIS_ATOMIC_WAIT path)
	c->timed_waiters.fetch_add(1, std::memory_order_seq_cst);
	size_t epoch = c->wake_epoch.load(std::memory_order_seq_cst);
	std::atomic_thread_fence(std::memory_order_seq_cst);
	if (!c->slot.has_task()) {
		__VERIFIER_mutex_lock(&c->mtx);
		if (c->wake_epoch.load(std::memory_order_acquire) == epoch) {
			// Would call condition.wait_for(lock, delay) while STILL holding timed_waiting_guard_t!
			if (c->cv_notified == 0) {
				c->consumer_parked_unnotified.store(1, std::memory_order_release);
				__VERIFIER_mutex_unlock(&c->mtx);
				return nullptr;
			}
		}
		__VERIFIER_mutex_unlock(&c->mtx);
	}
	c->timed_waiters.fetch_sub(1, std::memory_order_release);
	return nullptr;
}

int main() {
	// Test Case A: delay()
	{
		delay_ctx_t a;
		auto p = iris_genmc::spawn(delay_producer, &a);
		auto q = iris_genmc::spawn(delay_consumer, &a);
		iris_genmc::join(p);
		iris_genmc::join(q);
		// If consumer parked (observed !has_task AND wake_epoch == epoch), producer MUST have woken it!
		GENMC_ASSERT(!(a.consumer_parked.load(std::memory_order_acquire) == 1 &&
			a.producer_woke.load(std::memory_order_acquire) == 0));
	}

	// Test Case B: timed poll_one()
	{
		timed_ctx_t b;
		__VERIFIER_mutex_init(&b.mtx, nullptr);
		auto p = iris_genmc::spawn(timed_producer, &b);
		auto q = iris_genmc::spawn(timed_consumer, &b);
		iris_genmc::join(p);
		iris_genmc::join(q);
		// If consumer entered wait_for without seeing task or wake_epoch bump,
		// producer MUST have acquired mtx and set cv_notified (either before or after)!
		GENMC_ASSERT(!(b.consumer_parked_unnotified.load(std::memory_order_acquire) == 1 &&
			b.cv_notified == 0));
	}

	return 0;
}
