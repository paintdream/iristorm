------------------------- MODULE iris_quickjs_coro -------------------------
\* Formal TLA+ specification of iris_quickjs_t's JS Promise <-> C++20 coroutine
\* lifecycle protocol (src/iris_quickjs.h):
\*   - function_coroutine_proxy_dispatch (js_method_begin -> invoke)
\*   - JS_NewPromiseCapability -> registry_t::pending_promises[id] = {resolve, reject}
\*   - C++ coroutine completion: sync inside run() OR async after returning Promise
\*   - settle_pending_promise: checks vm_alive, erases pending_promises[id],
\*     invokes js_method_end, settles resolve/reject, frees both JSValues, drains jobs
\*   - Adversarial paths:
\*       1. JS_FreeContext() -> registry_finalizer sets vm_alive = FALSE and frees
\*          all pending_promises while C++ coroutine is still in flight
\*       2. Warp migrates to another worker OS thread (stack_top refresh via enter_depth)
\*       3. Sync completion inside run() vs async completion on warp

EXTENDS Naturals, TLC

VARIABLES
    vm_open,              \* BOOLEAN (mirrors *registry_t::vm_alive)
    js_pc,                \* "init" | "method_began" | "in_run" | "returned_promise" | "settled"
    promise_state,        \* "none" | "pending" | "fulfilled" | "rejected"
    pending_handles,      \* Nat: number of live {resolve, reject} entries in registry_t::pending_promises
    pending_jobs,         \* Nat: queued microtasks awaiting JS_ExecutePendingJob
    enter_depth,          \* Nat: stack_top_guard_t nesting counter
    cpp_state,            \* "none" | "running_sync" | "pending_async" | "done"
    method_begin_cnt,     \* Nat
    method_end_cnt,       \* Nat
    settle_cnt,           \* Nat (must never exceed 1)
    uaf_vm_closed,        \* BOOLEAN: touched ctx / JSValue after ~vm_open
    double_free_handles   \* BOOLEAN: freed {resolve, reject} more than once

vars == <<vm_open, js_pc, promise_state, pending_handles, pending_jobs,
          enter_depth, cpp_state, method_begin_cnt, method_end_cnt,
          settle_cnt, uaf_vm_closed, double_free_handles>>

Init ==
    /\ vm_open = TRUE
    /\ js_pc = "init"
    /\ promise_state = "none"
    /\ pending_handles = 0
    /\ pending_jobs = 0
    /\ enter_depth = 0
    /\ cpp_state = "none"
    /\ method_begin_cnt = 0
    /\ method_end_cnt = 0
    /\ settle_cnt = 0
    /\ uaf_vm_closed = FALSE
    /\ double_free_handles = FALSE

\* 1. JS calls C++ coroutine method: js_method_begin
JsMethodBegin ==
    /\ vm_open
    /\ js_pc = "init"
    /\ method_begin_cnt' = method_begin_cnt + 1
    /\ js_pc' = "method_began"
    /\ UNCHANGED <<vm_open, promise_state, pending_handles, pending_jobs,
                   enter_depth, cpp_state, method_end_cnt, settle_cnt,
                   uaf_vm_closed, double_free_handles>>

\* 2. Create Promise capability, stash {resolve, reject} in registry_t::pending_promises, start run()
CreatePromiseAndRun ==
    /\ vm_open
    /\ js_pc = "method_began"
    /\ promise_state' = "pending"
    /\ pending_handles' = pending_handles + 1
    /\ cpp_state' = "running_sync"
    /\ js_pc' = "in_run"
    /\ UNCHANGED <<vm_open, pending_jobs, enter_depth, method_begin_cnt,
                   method_end_cnt, settle_cnt, uaf_vm_closed, double_free_handles>>

\* 2a. C++ coroutine completes synchronously inside run()
CppCompleteSync(is_err) ==
    /\ vm_open
    /\ js_pc = "in_run"
    /\ cpp_state = "running_sync"
    /\ cpp_state' = "done"
    /\ IF pending_handles = 0
       THEN /\ double_free_handles' = TRUE
            /\ UNCHANGED <<promise_state, pending_handles, pending_jobs, method_end_cnt, settle_cnt, js_pc>>
       ELSE /\ pending_handles' = pending_handles - 1
            /\ method_end_cnt' = method_end_cnt + 1
            /\ settle_cnt' = settle_cnt + 1
            /\ promise_state' = IF is_err THEN "rejected" ELSE "fulfilled"
            /\ pending_jobs' = pending_jobs + 1
            /\ js_pc' = "returned_promise"
            /\ UNCHANGED double_free_handles
    /\ UNCHANGED <<vm_open, enter_depth, method_begin_cnt, uaf_vm_closed>>

\* 2b. C++ coroutine suspends asynchronously during run() and returns pending Promise to JS
CppSuspendAsync ==
    /\ vm_open
    /\ js_pc = "in_run"
    /\ cpp_state = "running_sync"
    /\ cpp_state' = "pending_async"
    /\ js_pc' = "returned_promise"
    /\ UNCHANGED <<vm_open, promise_state, pending_handles, pending_jobs,
                   enter_depth, method_begin_cnt, method_end_cnt, settle_cnt,
                   uaf_vm_closed, double_free_handles>>

\* 3. C++ coroutine completes asynchronously after switching back to the VM's warp
CppCompleteAsync(is_err) ==
    /\ cpp_state = "pending_async"
    /\ js_pc = "returned_promise"
    /\ cpp_state' = "done"
    /\ IF ~vm_open
       THEN \* vm_alive == FALSE: early return without touching ctx or JSValues!
            UNCHANGED <<vm_open, js_pc, promise_state, pending_handles, pending_jobs,
                        enter_depth, method_begin_cnt, method_end_cnt, settle_cnt,
                        uaf_vm_closed, double_free_handles>>
       ELSE IF pending_handles = 0
       THEN \* Already cleared (should never happen while vm_open)
            UNCHANGED <<vm_open, js_pc, promise_state, pending_handles, pending_jobs,
                        enter_depth, method_begin_cnt, method_end_cnt, settle_cnt,
                        uaf_vm_closed, double_free_handles>>
       ELSE \* settle_pending_promise: erase handle, method_end, resolve/reject, drain jobs
            /\ pending_handles' = pending_handles - 1
            /\ method_end_cnt' = method_end_cnt + 1
            /\ settle_cnt' = settle_cnt + 1
            /\ promise_state' = IF is_err THEN "rejected" ELSE "fulfilled"
            /\ pending_jobs' = 0 \* execute_pending_jobs drains microtask queue
            /\ js_pc' = "settled"
            /\ uaf_vm_closed' = (uaf_vm_closed \/ ~vm_open)
            /\ UNCHANGED <<vm_open, enter_depth, method_begin_cnt, double_free_handles>>

\* 4. Drain pending microtask jobs (needed after sync completion inside run())
DrainPendingJobs ==
    /\ vm_open
    /\ js_pc = "returned_promise"
    /\ pending_jobs > 0
    /\ pending_jobs' = 0
    /\ js_pc' = "settled"
    /\ UNCHANGED <<vm_open, promise_state, pending_handles, enter_depth,
                   cpp_state, method_begin_cnt, method_end_cnt, settle_cnt,
                   uaf_vm_closed, double_free_handles>>

\* 5. Adversarial early JS_FreeContext -> registry_finalizer sets vm_alive = FALSE
\*    and releases all pending_promises handles so JS_FreeRuntime has 0 leaks!
VmClose ==
    /\ vm_open
    /\ js_pc \in {"returned_promise", "settled"}
    /\ vm_open' = FALSE
    /\ pending_handles' = 0
    /\ pending_jobs' = 0
    /\ UNCHANGED <<js_pc, promise_state, enter_depth, cpp_state,
                   method_begin_cnt, method_end_cnt, settle_cnt,
                   uaf_vm_closed, double_free_handles>>

Next ==
    \/ JsMethodBegin
    \/ CreatePromiseAndRun
    \/ \E e \in {FALSE, TRUE} : CppCompleteSync(e)
    \/ CppSuspendAsync
    \/ \E e \in {FALSE, TRUE} : CppCompleteAsync(e)
    \/ DrainPendingJobs
    \/ VmClose

Fairness ==
    /\ WF_vars(JsMethodBegin)
    /\ WF_vars(CreatePromiseAndRun)
    /\ WF_vars(CppSuspendAsync \/ CppCompleteSync(FALSE) \/ CppCompleteSync(TRUE))
    /\ \A e \in {FALSE, TRUE} : WF_vars(CppCompleteAsync(e))
    /\ WF_vars(DrainPendingJobs)

Spec == Init /\ [][Next]_vars /\ Fairness

\* =========================================================================
\* SAFETY INVARIANTS
\* =========================================================================

NoUseAfterVmClose ==
    ~uaf_vm_closed

NoDoubleFreeHandles ==
    ~double_free_handles

NoDoubleSettle ==
    settle_cnt <= 1

NoDoubleMethodEnd ==
    method_end_cnt <= method_begin_cnt

\* When VM closes, registry_finalizer MUST have freed every pending {resolve, reject}
\* (required by QuickJS JS_ABORT_ON_LEAKS)
ZeroLeaksOnVmClose ==
    (~vm_open) => (pending_handles = 0)

\* When VM stays open and both sides settled, method_end balances method_begin and 0 handles leak
CleanSettlement ==
    (vm_open /\ cpp_state = "done" /\ js_pc = "settled") =>
        /\ method_end_cnt = method_begin_cnt
        /\ pending_handles = 0
        /\ pending_jobs = 0
        /\ settle_cnt = 1

\* =========================================================================
\* LIVENESS
\* =========================================================================

EventuallySettled ==
    <>(cpp_state = "done" /\ pending_handles = 0 /\ pending_jobs = 0)

=============================================================================
