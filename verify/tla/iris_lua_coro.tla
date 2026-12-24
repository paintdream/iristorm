--------------------------- MODULE iris_lua_coro ---------------------------
\* Formal TLA+ specification of iris_lua_t's Lua <-> C++ coroutine yieldk
\* lifecycle protocol (src/iris_lua.h lines 3550-3853):
\*   - function_coroutine_proxy_dispatch (lua_method_begin -> invoke -> yieldk)
\*   - coro_token_t (vm_alive, active, in_invoke, completed_sync, resumed_by_iris)
\*   - Registry pinning: REGISTRY[address] = L (GC pin), REGISTRY[L] = token
\*   - C++ coroutine completion: sync inside run() OR async after yieldk (on same warp)
\*   - Adversarial paths:
\*       1. User script illegally calls coroutine.resume(co) while C++ op is pending
\*       2. Lua thread becomes non-yielded before async completion arrives
\*       3. lua_close() destroys VM while C++ op is still pending (vm_alive -> FALSE)
\*
\* Toggle `FixMethodEndOnAbort`:
\*   FALSE = current src/iris_lua.h (manual resume & non-yield completion skip
\*           lua_method_end, leaking OBJECT_RUNNING permanently!)
\*   TRUE  = fixed src/iris_lua.h (token stores method_end cleanup hook invoked
\*           exactly once on normal completion, manual-resume abort, or non-yield cleanup)

EXTENDS Naturals, TLC

CONSTANTS
    FixMethodEndOnAbort \* BOOLEAN: FALSE models pre-fix bug, TRUE models fix

VARIABLES
    \* VM & Lua coroutine L state
    vm_open,            \* BOOLEAN (mirrors *token->vm_alive)
    lua_pc,             \* "init" | "method_began" | "pinned" | "in_run" |
                        \* "after_run" | "yielded" | "in_cont" | "done" | "errored"
    lua_status,         \* "ok" | "yield" | "dead"
    reg_pin_addr,       \* BOOLEAN: REGISTRY[address] = L (prevents GC of L)
    reg_token,          \* BOOLEAN: REGISTRY[L] = token

    \* coro_token_t fields
    tok_active,         \* BOOLEAN (atomic<bool> active)
    tok_in_invoke,      \* BOOLEAN
    tok_completed_sync, \* BOOLEAN
    tok_completed_err,  \* BOOLEAN
    tok_resumed_by_iris,\* BOOLEAN

    \* C++ coroutine state
    cpp_state,          \* "none" | "running_sync" | "pending_async" | "done"

    \* Accounting & fault latches
    method_begin_cnt,   \* Nat (number of lua_method_begin calls)
    method_end_cnt,     \* Nat (number of lua_method_end calls)
    resume_cnt,         \* Nat (number of lua_resume calls by iris)
    uaf_vm_closed,      \* BOOLEAN: touched L after ~vm_open!
    gc_collected_live_L \* BOOLEAN: Lua GC collected L while C++ still held raw L!

vars == <<vm_open, lua_pc, lua_status, reg_pin_addr, reg_token,
          tok_active, tok_in_invoke, tok_completed_sync, tok_completed_err,
          tok_resumed_by_iris, cpp_state, method_begin_cnt, method_end_cnt,
          resume_cnt, uaf_vm_closed, gc_collected_live_L>>

Init ==
    /\ vm_open = TRUE
    /\ lua_pc = "init"
    /\ lua_status = "ok"
    /\ reg_pin_addr = FALSE
    /\ reg_token = FALSE
    /\ tok_active = TRUE
    /\ tok_in_invoke = TRUE
    /\ tok_completed_sync = FALSE
    /\ tok_completed_err = FALSE
    /\ tok_resumed_by_iris = FALSE
    /\ cpp_state = "none"
    /\ method_begin_cnt = 0
    /\ method_end_cnt = 0
    /\ resume_cnt = 0
    /\ uaf_vm_closed = FALSE
    /\ gc_collected_live_L = FALSE

\* -------------------------------------------------------------------------
\* 1. function_coroutine_proxy_dispatch: lua_method_begin (L3826-3828)
\* -------------------------------------------------------------------------
LuaMethodBegin ==
    /\ vm_open
    /\ lua_pc = "init"
    /\ method_begin_cnt' = method_begin_cnt + 1
    /\ lua_pc' = "method_began"
    /\ UNCHANGED <<vm_open, lua_status, reg_pin_addr, reg_token, tok_active,
                   tok_in_invoke, tok_completed_sync, tok_completed_err,
                   tok_resumed_by_iris, cpp_state, method_end_cnt, resume_cnt,
                   uaf_vm_closed, gc_collected_live_L>>

\* -------------------------------------------------------------------------
\* 2. function_coroutine_invoke: pin L & token in REGISTRY, start run() (L3580-3686)
\* -------------------------------------------------------------------------
LuaPinAndStartRun ==
    /\ vm_open
    /\ lua_pc = "method_began"
    /\ reg_pin_addr' = TRUE
    /\ reg_token' = TRUE
    /\ cpp_state' = "running_sync"
    /\ lua_pc' = "in_run"
    /\ UNCHANGED <<vm_open, lua_status, tok_active, tok_in_invoke,
                   tok_completed_sync, tok_completed_err, tok_resumed_by_iris,
                   method_begin_cnt, method_end_cnt, resume_cnt, uaf_vm_closed,
                   gc_collected_live_L>>

\* Path 2a: C++ coroutine completes SYNCHRONOUSLY inside run() (ok or error)
CppCompleteSync(is_err) ==
    /\ vm_open
    /\ lua_pc = "in_run"
    /\ cpp_state = "running_sync"
    /\ tok_active = TRUE
    /\ tok_active' = FALSE
    /\ tok_completed_sync' = TRUE
    /\ tok_completed_err' = is_err
    /\ method_end_cnt' = method_end_cnt + 1
    /\ cpp_state' = "done"
    /\ lua_pc' = "after_run"
    /\ UNCHANGED <<vm_open, lua_status, reg_pin_addr, reg_token, tok_in_invoke,
                   tok_resumed_by_iris, method_begin_cnt, resume_cnt,
                   uaf_vm_closed, gc_collected_live_L>>

\* Path 2b: C++ coroutine suspends asynchronously during run() (switches to worker)
CppSuspendAsync ==
    /\ vm_open
    /\ lua_pc = "in_run"
    /\ cpp_state = "running_sync"
    /\ cpp_state' = "pending_async"
    /\ lua_pc' = "after_run"
    /\ UNCHANGED <<vm_open, lua_status, reg_pin_addr, reg_token, tok_active,
                   tok_in_invoke, tok_completed_sync, tok_completed_err,
                   tok_resumed_by_iris, method_begin_cnt, method_end_cnt,
                   resume_cnt, uaf_vm_closed, gc_collected_live_L>>

\* -------------------------------------------------------------------------
\* 3. function_coroutine_invoke returns (L3689-3701) & proxy yields (L3833-3851)
\* -------------------------------------------------------------------------
LuaFinishInvoke ==
    /\ vm_open
    /\ lua_pc = "after_run"
    /\ tok_in_invoke' = FALSE
    /\ IF tok_completed_sync
       THEN \* Sync completion: cleanup registry & return/error directly to Lua
            /\ reg_pin_addr' = FALSE
            /\ reg_token' = FALSE
            /\ lua_pc' = IF tok_completed_err THEN "errored" ELSE "done"
            /\ UNCHANGED lua_status
       ELSE \* Async: enter lua_yieldk -> L is now LUA_YIELD!
            /\ lua_status' = "yield"
            /\ lua_pc' = "yielded"
            /\ UNCHANGED <<reg_pin_addr, reg_token>>
    /\ UNCHANGED <<vm_open, tok_active, tok_completed_sync, tok_completed_err,
                   tok_resumed_by_iris, cpp_state, method_begin_cnt, method_end_cnt,
                   resume_cnt, uaf_vm_closed, gc_collected_live_L>>

\* -------------------------------------------------------------------------
\* 4. C++ coroutine completes ASYNCHRONOUSLY on original warp (L3599-3686)
\*    Note: per AGENTS.md Rule 5, C++ coroutine switches back to the original
\*    warp before completing, so it runs only after LuaFinishInvoke yielded.
\* -------------------------------------------------------------------------
CppCompleteAsync(is_err) ==
    /\ cpp_state = "pending_async"
    /\ lua_pc \in {"yielded", "errored", "done"} \* warp released after yieldk (or after manual resume)
    /\ cpp_state' = "done"
    /\ IF ~vm_open
       THEN \* vm_alive == FALSE: early return without touching L! (L3601)
            UNCHANGED <<vm_open, lua_pc, lua_status, reg_pin_addr, reg_token,
                        tok_active, tok_in_invoke, tok_completed_sync,
                        tok_completed_err, tok_resumed_by_iris, method_begin_cnt,
                        method_end_cnt, resume_cnt, uaf_vm_closed, gc_collected_live_L>>
       ELSE IF ~tok_active
       THEN \* active.exchange(false) returned false (already aborted by manual resume) (L3604)
            UNCHANGED <<vm_open, lua_pc, lua_status, reg_pin_addr, reg_token,
                        tok_active, tok_in_invoke, tok_completed_sync,
                        tok_completed_err, tok_resumed_by_iris, method_begin_cnt,
                        method_end_cnt, resume_cnt, uaf_vm_closed, gc_collected_live_L>>
       ELSE \* Won active.exchange(false)!
            /\ tok_active' = FALSE
            /\ IF lua_status # "yield"
               THEN \* L is no longer LUA_YIELD (e.g. closed/dead): cleanup without resume (L3608)
                    /\ reg_pin_addr' = FALSE
                    /\ reg_token' = FALSE
                    /\ method_end_cnt' = IF FixMethodEndOnAbort THEN method_end_cnt + 1 ELSE method_end_cnt
                    /\ UNCHANGED <<vm_open, lua_pc, lua_status, tok_in_invoke,
                                   tok_completed_sync, tok_completed_err,
                                   tok_resumed_by_iris, method_begin_cnt,
                                   resume_cnt, uaf_vm_closed, gc_collected_live_L>>
               ELSE \* Normal async completion: lua_method_end + coroutine_continuation (L3613-3652)
                    /\ method_end_cnt' = method_end_cnt + 1
                    /\ tok_resumed_by_iris' = TRUE
                    /\ tok_completed_err' = is_err
                    /\ resume_cnt' = resume_cnt + 1
                    /\ lua_status' = "ok"
                    \* Inside function_coroutine_continuation + coroutine_cleanup:
                    /\ reg_token' = FALSE
                    /\ reg_pin_addr' = FALSE
                    /\ lua_pc' = IF is_err THEN "errored" ELSE "done"
                    /\ uaf_vm_closed' = (uaf_vm_closed \/ ~vm_open)
                    /\ UNCHANGED <<vm_open, tok_in_invoke, tok_completed_sync,
                                   method_begin_cnt, gc_collected_live_L>>

\* -------------------------------------------------------------------------
\* 5. Adversarial Lua actions while yielded
\* -------------------------------------------------------------------------

\* 5a. User script illegally calls coroutine.resume(co) while C++ op is in flight!
\*     Enters function_coroutine_continuation (L3755-3768) with resumed_by_iris = FALSE.
LuaIllegalManualResume ==
    /\ vm_open
    /\ lua_pc = "yielded"
    /\ lua_status = "yield"
    /\ ~tok_resumed_by_iris
    /\ lua_status' = "dead"
    /\ lua_pc' = "errored"
    /\ IF reg_token
       THEN \* Found token in REGISTRY[L]: deactivate & cleanup (L3763-3766)
            /\ tok_active' = FALSE
            /\ reg_pin_addr' = FALSE
            /\ reg_token' = FALSE
            /\ method_end_cnt' = IF FixMethodEndOnAbort /\ tok_active
                                 THEN method_end_cnt + 1
                                 ELSE method_end_cnt
       ELSE UNCHANGED <<tok_active, reg_pin_addr, reg_token, method_end_cnt>>
    /\ UNCHANGED <<vm_open, tok_in_invoke, tok_completed_sync, tok_completed_err,
                   tok_resumed_by_iris, cpp_state, method_begin_cnt, resume_cnt,
                   uaf_vm_closed, gc_collected_live_L>>

\* 5b. Lua 5.4 coroutine.close(co) marks yielded thread dead without resuming it!
LuaExternalCloseThread ==
    /\ vm_open
    /\ lua_pc = "yielded"
    /\ lua_status = "yield"
    /\ lua_status' = "dead"
    /\ lua_pc' = "errored"
    /\ UNCHANGED <<vm_open, reg_pin_addr, reg_token, tok_active, tok_in_invoke,
                   tok_completed_sync, tok_completed_err, tok_resumed_by_iris,
                   cpp_state, method_begin_cnt, method_end_cnt, resume_cnt,
                   uaf_vm_closed, gc_collected_live_L>>

\* 5c. Lua GC tries to collect L: succeeds ONLY if L is yielded and NOT pinned!
LuaGCTryCollectL ==
    /\ vm_open
    /\ lua_pc = "yielded"
    /\ ~reg_pin_addr
    /\ gc_collected_live_L' = TRUE
    /\ UNCHANGED <<vm_open, lua_pc, lua_status, reg_pin_addr, reg_token,
                   tok_active, tok_in_invoke, tok_completed_sync, tok_completed_err,
                   tok_resumed_by_iris, cpp_state, method_begin_cnt, method_end_cnt,
                   resume_cnt, uaf_vm_closed>>

\* 5d. lua_close() runs vm_token_gc -> sets vm_alive = FALSE!
VmClose ==
    /\ vm_open
    /\ lua_pc \in {"yielded", "done", "errored"}
    /\ vm_open' = FALSE
    /\ reg_pin_addr' = FALSE
    /\ reg_token' = FALSE
    /\ UNCHANGED <<lua_pc, lua_status, tok_active, tok_in_invoke,
                   tok_completed_sync, tok_completed_err, tok_resumed_by_iris,
                   cpp_state, method_begin_cnt, method_end_cnt, resume_cnt,
                   uaf_vm_closed, gc_collected_live_L>>

Next ==
    \/ LuaMethodBegin
    \/ LuaPinAndStartRun
    \/ \E e \in {FALSE, TRUE} : CppCompleteSync(e)
    \/ CppSuspendAsync
    \/ LuaFinishInvoke
    \/ \E e \in {FALSE, TRUE} : CppCompleteAsync(e)
    \/ LuaIllegalManualResume
    \/ LuaExternalCloseThread
    \/ LuaGCTryCollectL
    \/ VmClose

Fairness ==
    /\ WF_vars(LuaMethodBegin)
    /\ WF_vars(LuaPinAndStartRun)
    /\ WF_vars(CppSuspendAsync \/ CppCompleteSync(FALSE) \/ CppCompleteSync(TRUE))
    /\ WF_vars(LuaFinishInvoke)
    /\ \A e \in {FALSE, TRUE} : WF_vars(CppCompleteAsync(e))

Spec == Init /\ [][Next]_vars /\ Fairness

\* =========================================================================
\* SAFETY INVARIANTS
\* =========================================================================

NoUseAfterVmClose ==
    ~uaf_vm_closed

NoPrematureGC ==
    ~gc_collected_live_L

NoDoubleResume ==
    resume_cnt <= 1

NoDoubleMethodEnd ==
    method_end_cnt <= method_begin_cnt

\* Once both Lua and C++ sides have settled (while VM is still open),
\* lua_method_end MUST have balanced lua_method_begin (no leaked OBJECT_RUNNING!)
\* and REGISTRY must have zero leaked entries!
CleanSettlement ==
    (vm_open /\ cpp_state = "done" /\ lua_pc \in {"done", "errored"}) =>
        /\ method_end_cnt = method_begin_cnt
        /\ ~reg_pin_addr
        /\ ~reg_token

\* =========================================================================
\* LIVENESS
\* =========================================================================

EventuallySettled ==
    <> (cpp_state \in {"none", "done"} /\ (lua_pc \in {"done", "errored"} \/ ~vm_open))

=============================================================================
