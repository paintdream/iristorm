// GenMC weak-memory verification (RC11 / ARMv8) for iris_coroutine_t parent-child
// suspension & destruction handshake (src/iris_coroutine.h lines 157-338):
//   - Parent's awaiter_t::await_suspend() sets continuation + handshake + result ptr,
//     resumes child (which switches to another thread and finishes concurrently), then
//     does `return !await_handshake.exchange(true, acq_rel)`.
//   - Child's final_awaiter_t::await_suspend() copies fields, destroys child frame
//     BEFORE exchanging `handshake->exchange(true, acq_rel)` and resuming parent.
// Verifies via __VERIFIER_malloc / __VERIFIER_free:
//   1. Zero Use-After-Free on child frame or parent frame (await_handshake / await_result)
//   2. Zero C++11 data race on non-atomic await_result
//   3. Exact single parent resume (no double-resume, no lost-resume)
//   4. Child frame is always destroyed BEFORE parent resumes

#include "mock_worker.h"

struct child_frame_t;

struct parent_frame_t {
	// Mirrors iris_coroutine_t::awaiter_t living inside parent coroutine frame
	std::atomic<bool> await_handshake{ false };
	int await_result = 0; // non-atomic: written by child, read by parent after handshake!
	bool has_result = false;
	std::atomic<int> resume_count{ 0 };
};

struct child_frame_t {
	parent_frame_t* continuation = nullptr;
	std::atomic<bool>* continuation_handshake = nullptr;
	int* continuation_result = nullptr;
	bool* continuation_has_result = nullptr;
};

struct coro_ctx_t {
	std::atomic<child_frame_t*> handoff_child{ nullptr };
	std::atomic<int> child_destroyed{ 0 };
	std::atomic<int> final_value{ 0 };
};

static void resume_and_destroy_parent(coro_ctx_t* ctx, parent_frame_t* parent) {
	// Child MUST have destroyed its own frame before parent resumes!
	GENMC_ASSERT(ctx->child_destroyed.load(std::memory_order_acquire) == 1);
	int prev = parent->resume_count.fetch_add(1, std::memory_order_relaxed);
	GENMC_ASSERT(prev == 0); // never double-resumed
	GENMC_ASSERT(parent->has_result);
	int val = parent->await_result; // non-atomic read: data race if handshake lacks acq_rel!
	ctx->final_value.store(val, std::memory_order_release);
	// Destroy parent frame immediately upon completion (catches any UAF on await_handshake!)
	__VERIFIER_free(parent);
}

// Mirrors iris_coroutine_t::promise_type::final_awaiter_t::await_suspend (L160-182)
static void child_complete_on_worker(coro_ctx_t* ctx, child_frame_t* child) {
	// return_value(42) writes into parent's await_result before final_suspend
	*child->continuation_result = 42;
	*child->continuation_has_result = true;

	// final_awaiter_t::await_suspend: snapshot fields, destroy self FIRST, then handshake
	parent_frame_t* next = child->continuation;
	std::atomic<bool>* handshake = child->continuation_handshake;

	ctx->child_destroyed.store(1, std::memory_order_release);
	__VERIFIER_free(child);

	if (next != nullptr && handshake->exchange(true, std::memory_order_acq_rel)) {
		resume_and_destroy_parent(ctx, next);
	}
}

static void* parent_thread_fn(void* arg) {
	auto* ctx = static_cast<coro_ctx_t*>(arg);
	auto* parent = new (__VERIFIER_malloc(sizeof(parent_frame_t))) parent_frame_t();
	auto* child  = new (__VERIFIER_malloc(sizeof(child_frame_t))) child_frame_t();

	// awaiter_t::await_suspend (L310-330)
	child->continuation = parent;
	child->continuation_handshake = &parent->await_handshake;
	child->continuation_result = &parent->await_result;
	child->continuation_has_result = &parent->has_result;

	// child.resume() dispatches child's continuation onto worker thread 2!
	ctx->handoff_child.store(child, std::memory_order_release);

	// Returning false means parent resumes inline; returning true means child will resume parent
	bool suspended = !parent->await_handshake.exchange(true, std::memory_order_acq_rel);
	if (!suspended) {
		resume_and_destroy_parent(ctx, parent);
	}
	return nullptr;
}

static void* worker_thread_fn(void* arg) {
	auto* ctx = static_cast<coro_ctx_t*>(arg);
	child_frame_t* child = ctx->handoff_child.load(std::memory_order_acquire);
	if (child != nullptr && ctx->handoff_child.compare_exchange_strong(child, nullptr, std::memory_order_acq_rel, std::memory_order_relaxed)) {
		child_complete_on_worker(ctx, child);
	}
	return nullptr;
}

int main() {
	coro_ctx_t ctx;

	auto t1 = iris_genmc::spawn(parent_thread_fn, &ctx);
	auto t2 = iris_genmc::spawn(worker_thread_fn, &ctx);
	iris_genmc::join(t1);
	iris_genmc::join(t2);

	// If worker ran before handoff_child was published, run child now
	child_frame_t* rem = ctx.handoff_child.exchange(nullptr, std::memory_order_acq_rel);
	if (rem != nullptr) {
		child_complete_on_worker(&ctx, rem);
	}

	GENMC_ASSERT(ctx.child_destroyed.load(std::memory_order_acquire) == 1);
	GENMC_ASSERT(ctx.final_value.load(std::memory_order_acquire) == 42);
	return 0;
}
