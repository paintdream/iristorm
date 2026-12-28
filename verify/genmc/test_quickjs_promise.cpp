// GenMC weak-memory verification (RC11 / ARMv8) for iris_quickjs_t's
// pending_promises + vm_alive handshake (src/iris_quickjs.h):
//   - Precondition in iris_quickjs.h: JS_FreeContext() and coroutine completion
//     callbacks MUST be serialized on the VM's warp (AGENTS.md Rule 5); vm_alive
//     provides the acquire/release visibility fence when a coroutine finishes
//     after an early VM teardown on that warp.
//   - Models:
//     Case A (vm_alive visibility + single-free protocol):
//       Thread 1 (VM warp): registry_finalizer stores vm_alive=false (release)
//         and releases pending {resolve, reject, self_obj} handles.
//       Thread 2 (C++ coroutine completion): loads vm_alive (acquire); if false,
//         exits without touching ctx or handles; otherwise settles exactly once.
//     Case B (serialized warp settlement ordering: write value -> switch warp ->
//       check vm_alive -> claim promise slot -> method_end + resolve/reject).
//   Verifies:
//     1. Zero C++11 data race under RC11 and ARMv8
//     2. Zero double-free of {resolve, reject} handles (JS_ABORT_ON_LEAKS safety)
//     3. Zero Use-After-Free after VM close

#include "mock_worker.h"

struct qjs_promise_state_t {
	std::atomic<bool> vm_alive{ true };
	std::atomic<bool> slot_present{ true };
	std::atomic<int> settle_calls{ 0 };
	std::atomic<int> handle_frees{ 0 };
	std::atomic<int> method_end_calls{ 0 };
	int payload_result = 0; // non-atomic: written by worker before release-handoff
	std::atomic<bool> worker_done{ false };
};

// Case A: VM closes concurrently while C++ coroutine checks vm_alive (e.g. if callback runs
// on worker or observes vm_alive before touching JSContext*)
static void* t_vm_registry_finalizer(void* arg) {
	auto* s = static_cast<qjs_promise_state_t*>(arg);
	s->vm_alive.store(false, std::memory_order_release);
	if (s->slot_present.exchange(false, std::memory_order_acq_rel)) {
		s->handle_frees.fetch_add(1, std::memory_order_relaxed);
	}
	return nullptr;
}

static void* t_cpp_coro_complete_race(void* arg) {
	auto* s = static_cast<qjs_promise_state_t*>(arg);
	if (!s->vm_alive.load(std::memory_order_acquire)) {
		return nullptr;
	}
	if (s->slot_present.exchange(false, std::memory_order_acq_rel)) {
		s->method_end_calls.fetch_add(1, std::memory_order_relaxed);
		s->settle_calls.fetch_add(1, std::memory_order_relaxed);
		s->handle_frees.fetch_add(1, std::memory_order_relaxed);
	}
	return nullptr;
}

// Case B: Cross-warp handoff (worker computes result -> release -> VM warp acquires & settles)
static void* t_worker_coro(void* arg) {
	auto* s = static_cast<qjs_promise_state_t*>(arg);
	s->payload_result = 42;
	s->worker_done.store(true, std::memory_order_release);
	return nullptr;
}

static void* t_warp_settle(void* arg) {
	auto* s = static_cast<qjs_promise_state_t*>(arg);
	if (s->worker_done.load(std::memory_order_acquire)) {
		if (s->vm_alive.load(std::memory_order_acquire)) {
			if (s->slot_present.exchange(false, std::memory_order_acq_rel)) {
				int v = s->payload_result;
				GENMC_ASSERT(v == 42);
				s->method_end_calls.fetch_add(1, std::memory_order_relaxed);
				s->settle_calls.fetch_add(1, std::memory_order_relaxed);
				s->handle_frees.fetch_add(1, std::memory_order_relaxed);
			}
		}
	}
	return nullptr;
}

int main() {
	// Case A: VM close vs coroutine completion
	{
		qjs_promise_state_t s;
		auto t1 = iris_genmc::spawn(t_vm_registry_finalizer, &s);
		auto t2 = iris_genmc::spawn(t_cpp_coro_complete_race, &s);
		iris_genmc::join(t1);
		iris_genmc::join(t2);
		// Handles are freed EXACTLY once (never leaked, never double-freed)
		GENMC_ASSERT(s.handle_frees.load(std::memory_order_acquire) == 1);
		GENMC_ASSERT(s.settle_calls.load(std::memory_order_acquire) <= 1);
		GENMC_ASSERT(s.method_end_calls.load(std::memory_order_acquire) <= 1);
	}

	// Case B: Worker computation -> warp settlement visibility
	{
		qjs_promise_state_t s;
		auto t1 = iris_genmc::spawn(t_worker_coro, &s);
		auto t2 = iris_genmc::spawn(t_warp_settle, &s);
		iris_genmc::join(t1);
		iris_genmc::join(t2);
		// If warp observed worker_done, it settled; otherwise clean up on teardown
		if (s.slot_present.exchange(false, std::memory_order_acq_rel)) {
			s.handle_frees.fetch_add(1, std::memory_order_relaxed);
		}
		GENMC_ASSERT(s.handle_frees.load(std::memory_order_acquire) == 1);
	}

	return 0;
}
