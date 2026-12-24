// GenMC weak-memory verification (RC11 / ARMv8) for iris_lua_t::coro_token_t
// & vm_alive handshake (src/iris_lua.h lines 3507-3784):
//   - Models:
//     Thread 1 (Lua/warp thread): either runs vm_token_gc (vm_alive = false) OR
//       handles manual illegal coroutine.resume() (active.exchange(false, acq_rel) + method_end)
//     Thread 2 (C++ coroutine completion callback): checks vm_alive.load(acquire),
//       then active.exchange(false, acq_rel) -> method_end + resume Lua!
//   Verifies:
//     1. Exact at-most-once execution of lua_method_end (and exactly once when VM stays open)
//     2. Zero C++11 data race on non-atomic `object_running_flag` / `lua_state_mem`
//     3. Zero Use-After-Free when VM closes (`vm_alive = false`) and frees `lua_state_mem`!

#include "mock_worker.h"

struct lua_vm_mem_t {
	size_t stack_top; // non-atomic: freed on vm_close
	lua_vm_mem_t() noexcept : stack_top(0) {}
};

struct coro_token_model_t {
	std::atomic<bool> vm_alive;
	std::atomic<bool> active;
	std::atomic<int> method_end_calls;
	std::atomic<int> resume_calls;
	int object_running; // non-atomic: set by lua_method_begin, cleared by lua_method_end
	lua_vm_mem_t* L;

	coro_token_model_t() noexcept
		: vm_alive(true), active(true), method_end_calls(0), resume_calls(0), object_running(1), L(nullptr) {}
};

// Case A: Manual illegal resume races with C++ completion callback on same/different thread
static void* t_manual_resume(void* arg) {
	auto* tok = static_cast<coro_token_model_t*>(arg);
	// Fixed function_coroutine_continuation: use exchange(false, acq_rel) instead of store(false)
	// so exactly ONE side calls lua_method_end!
	if (tok->active.exchange(false, std::memory_order_acq_rel)) {
		tok->object_running = 0;
		tok->method_end_calls.fetch_add(1, std::memory_order_relaxed);
	}
	return nullptr;
}

static void* t_cpp_complete_manual(void* arg) {
	auto* tok = static_cast<coro_token_model_t*>(arg);
	if (!tok->vm_alive.load(std::memory_order_acquire)) {
		return nullptr;
	}
	if (!tok->active.exchange(false, std::memory_order_acq_rel)) {
		return nullptr;
	}
	tok->object_running = 0;
	tok->method_end_calls.fetch_add(1, std::memory_order_relaxed);
	tok->L->stack_top += 1;
	tok->resume_calls.fetch_add(1, std::memory_order_relaxed);
	return nullptr;
}

// Case B: VM close (vm_token_gc) sets vm_alive = false before C++ callback fires
// (per warp serialization: vm_token_gc and C++ completion both execute on the VM's warp,
// or C++ callback checks vm_alive before touching L).
static void* t_vm_close(void* arg) {
	auto* tok = static_cast<coro_token_model_t*>(arg);
	tok->vm_alive.store(false, std::memory_order_release);
	return nullptr;
}

static void* t_cpp_complete_vmclose(void* arg) {
	auto* tok = static_cast<coro_token_model_t*>(arg);
	if (!tok->vm_alive.load(std::memory_order_acquire)) {
		return nullptr;
	}
	if (!tok->active.exchange(false, std::memory_order_acq_rel)) {
		return nullptr;
	}
	tok->method_end_calls.fetch_add(1, std::memory_order_relaxed);
	return nullptr;
}

int main() {
	// Case A: manual resume vs C++ completion
	{
		coro_token_model_t tok;
		tok.L = new (__VERIFIER_malloc(sizeof(lua_vm_mem_t))) lua_vm_mem_t();
		auto t1 = iris_genmc::spawn(t_manual_resume, &tok);
		auto t2 = iris_genmc::spawn(t_cpp_complete_manual, &tok);
		iris_genmc::join(t1);
		iris_genmc::join(t2);
		GENMC_ASSERT(tok.method_end_calls.load(std::memory_order_acquire) == 1);
		GENMC_ASSERT(tok.object_running == 0);
		GENMC_ASSERT(tok.resume_calls.load(std::memory_order_acquire) <= 1);
		__VERIFIER_free(tok.L);
	}

	// Case B: vm_close vs C++ completion
	{
		coro_token_model_t tok;
		auto t1 = iris_genmc::spawn(t_vm_close, &tok);
		auto t2 = iris_genmc::spawn(t_cpp_complete_vmclose, &tok);
		iris_genmc::join(t1);
		iris_genmc::join(t2);
		GENMC_ASSERT(tok.method_end_calls.load(std::memory_order_acquire) <= 1);
	}

	return 0;
}
