------------------------- MODULE iris_warp_2warp -------------------------
(*
 * TLA+ specification for 2-warp stacking (stack_next_warp) and multi-warp
 * poll({w1, w2}) in iris_warp_t (src/iris_dispatcher.h).
 *
 * Models two warps W = {"w1", "w2"} sharing an async_worker, with:
 *   1. Ordered 2-warp stacking: a task running on w1 calls w2.queue_routine(...)
 *      which preempts w2 on top of w1 (w2.stack_next_warp = w1, tls = w2),
 *      or falls back to w2.push() if w2 is busy/suspended.
 *   2. Hazards inside the stacked w2 task:
 *      - Normal completion -> ~preempt_guard(w2) calls w2.yield() restoring tls = w1
 *      - Explicit w2.yield() inside task -> restores tls = w1 early
 *      - Exception throw inside stacked w2 task -> ~preempt_guard(w2) restores w1,
 *        then w1's execute_internal_guard_t unwinds cleanly
 *      - Out-of-order w1.yield() while tls = w2 (must safely return false)
 *      - Re-entering w1 via w1.queue_routine() while holding w1 -> w2
 *        (preempt_guard(w1) fails because thread_warp[w1] != NONE; must fall
 *         back to w1.push() without forming a stack_next cycle!)
 *      - Cross-warp post (w1 task posts to w2, w2 task posts to w1)
 *   3. Multi-warp poll({w1, w2}) (lines 464-531):
 *      suspends w1 then w2, scans w1 then w2 to preempt & drain one non-empty
 *      warp (with poll_release_guard_t), resumes w1 then w2, loops while active.
 *   4. Independent push / execute / suspend / resume on both w1 and w2.
 *
 * Key invariants checked:
 *   - StackIntegrity: stack_next_warp is acyclic, matches thread_warp ownership,
 *     and tls_current[t] always heads the exact chain of warps owned by t.
 *   - MutualExclusionPerWarp: at most 1 thread executes inside each warp.
 *   - NoDuplicateExecution: tasks on each warp execute at most once.
 *   - EventuallyQuiescent: no deadlock, no livelock, no lost wakeup across
 *     both warps; all tasks finish and both warps return to clean idle state.
 *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Threads,           \* e.g., {"t1", "t2"}
    MaxPushesW1,       \* client pushes to w1
    MaxPushesW2,       \* client pushes to w2
    MaxStackedOps,     \* stacked w1 -> w2 calls (each creates 1 subtask on w2)
    MaxReenterW1,      \* w1 -> w2 -> w1 re-entry attempts (creates 1 task on w1)
    MaxSuspends,       \* client suspend/resume pairs (on either w1 or w2)
    MaxMultiPolls,     \* poll({w1, w2}) invocations
    EnableOutOfOrderYield, \* allow w1.yield() while stacked on w1 -> w2
    EnableStackedThrow,    \* allow stacked w2 task to throw exception
    EnableStackedYield,    \* allow stacked w2 task to call w2.yield()
    EnableMultiPoll        \* enable poll({w1, w2})

Warps == {"w1", "w2"}
NONE  == "NONE"
INF   == 999
QueueStates == {"idle", "pending", "executing"}

OtherWarp(w) == IF w = "w1" THEN "w2" ELSE "w1"

VARIABLES
    \* ---- Per-warp shared state [Warps -> ...] ----
    thread_warp,       \* [Warps -> Threads \cup {NONE}]
    stack_next,        \* [Warps -> Warps \cup {NONE}]
    suspend_count,     \* [Warps -> Nat]
    queueing,          \* [Warps -> QueueStates]
    q_head,            \* [Warps -> Nat]
    exec_head,         \* [Warps -> Nat]
    executing_depth,   \* [Warps -> Nat]
    worker_exec_q,     \* [Warps -> Nat]

    \* ---- Per-thread state [Threads -> ...] ----
    tls_current,       \* [Threads -> Warps \cup {NONE}]
    pc,                \* [Threads -> String]
    stack,             \* [Threads -> Seq(String)]
    loc_w,             \* [Threads -> Warps \cup {NONE}] target warp of current op
    loc_outer_w,       \* [Threads -> Warps \cup {NONE}] outer warp when stacked
    loc_level,         \* [Threads -> {0, INF}]
    loc_pg_state,      \* [Threads -> BOOLEAN]
    loc_pg_preempted,  \* [Threads -> BOOLEAN]
    loc_saved_pg_pre,  \* [Threads -> BOOLEAN] outer preempted saved across stacked w2
    loc_force,         \* [Threads -> BOOLEAN]
    loc_armed,         \* [Threads -> BOOLEAN]
    loc_yield_ret,     \* [Threads -> BOOLEAN]
    loc_unwound,       \* [Threads -> BOOLEAN]
    loc_poll_pend,     \* [Threads -> BOOLEAN]
    loc_poll_exec,     \* [Threads -> BOOLEAN]
    loc_in_task,       \* [Threads -> Warps \cup {NONE}] warp task body currently active

    \* ---- Ghost accounting ----
    normal_pushed,     \* [Warps -> Nat]
    normal_executed,   \* [Warps -> Nat]
    stacked_started,   \* Nat
    reenter_started,   \* Nat
    suspends_started,  \* Nat
    polls_started      \* Nat

vars == <<
    thread_warp, stack_next, suspend_count, queueing, q_head, exec_head,
    executing_depth, worker_exec_q,
    tls_current, pc, stack,
    loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
    loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret, loc_unwound,
    loc_poll_pend, loc_poll_exec, loc_in_task,
    normal_pushed, normal_executed, stacked_started, reenter_started,
    suspends_started, polls_started
>>

GoIdle(t) ==
    /\ pc'               = [pc EXCEPT ![t] = "idle"]
    /\ stack'            = [stack EXCEPT ![t] = <<>>]
    /\ loc_w'            = [loc_w EXCEPT ![t] = NONE]
    /\ loc_outer_w'      = [loc_outer_w EXCEPT ![t] = NONE]
    /\ loc_level'        = [loc_level EXCEPT ![t] = 0]
    /\ loc_pg_state'     = [loc_pg_state EXCEPT ![t] = FALSE]
    /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
    /\ loc_saved_pg_pre' = [loc_saved_pg_pre EXCEPT ![t] = FALSE]
    /\ loc_force'        = [loc_force EXCEPT ![t] = FALSE]
    /\ loc_armed'        = [loc_armed EXCEPT ![t] = FALSE]
    /\ loc_yield_ret'    = [loc_yield_ret EXCEPT ![t] = FALSE]
    /\ loc_unwound'      = [loc_unwound EXCEPT ![t] = FALSE]
    /\ loc_poll_pend'    = [loc_poll_pend EXCEPT ![t] = FALSE]
    /\ loc_poll_exec'    = [loc_poll_exec EXCEPT ![t] = FALSE]
    /\ loc_in_task'      = [loc_in_task EXCEPT ![t] = NONE]

Call(t, target, retPc) ==
    /\ pc' = [pc EXCEPT ![t] = target]
    /\ stack' = [stack EXCEPT ![t] = <<retPc>> \o @]

Return(t) ==
    /\ Len(stack[t]) > 0
    /\ IF Head(stack[t]) = "idle"
       THEN GoIdle(t)
       ELSE /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
            /\ stack' = [stack EXCEPT ![t] = Tail(@)]
            /\ UNCHANGED <<loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_pg_preempted, loc_saved_pg_pre, loc_force,
                           loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_in_task>>

StorageEmpty(w) == (exec_head[w] = 0 /\ q_head[w] = 0)

Init ==
    /\ thread_warp      = [w \in Warps |-> NONE]
    /\ stack_next       = [w \in Warps |-> NONE]
    /\ suspend_count    = [w \in Warps |-> 0]
    /\ queueing         = [w \in Warps |-> "idle"]
    /\ q_head           = [w \in Warps |-> 0]
    /\ exec_head        = [w \in Warps |-> 0]
    /\ executing_depth  = [w \in Warps |-> 0]
    /\ worker_exec_q    = [w \in Warps |-> 0]
    /\ tls_current      = [t \in Threads |-> NONE]
    /\ pc               = [t \in Threads |-> "idle"]
    /\ stack            = [t \in Threads |-> <<>>]
    /\ loc_w            = [t \in Threads |-> NONE]
    /\ loc_outer_w      = [t \in Threads |-> NONE]
    /\ loc_level        = [t \in Threads |-> 0]
    /\ loc_pg_state     = [t \in Threads |-> FALSE]
    /\ loc_pg_preempted = [t \in Threads |-> FALSE]
    /\ loc_saved_pg_pre = [t \in Threads |-> FALSE]
    /\ loc_force        = [t \in Threads |-> FALSE]
    /\ loc_armed        = [t \in Threads |-> FALSE]
    /\ loc_yield_ret    = [t \in Threads |-> FALSE]
    /\ loc_unwound      = [t \in Threads |-> FALSE]
    /\ loc_poll_pend    = [t \in Threads |-> FALSE]
    /\ loc_poll_exec    = [t \in Threads |-> FALSE]
    /\ loc_in_task      = [t \in Threads |-> NONE]
    /\ normal_pushed    = [w \in Warps |-> 0]
    /\ normal_executed  = [w \in Warps |-> 0]
    /\ stacked_started  = 0
    /\ reenter_started  = 0
    /\ suspends_started = 0
    /\ polls_started    = 0

\* =========================================================================
\* 1. CLIENT ENTRY POINTS
\* =========================================================================

ClientPush(t, w) ==
    /\ pc[t] = "idle"
    /\ IF w = "w1" THEN normal_pushed["w1"] < MaxPushesW1
                   ELSE normal_pushed["w2"] < MaxPushesW2
    /\ q_head' = [q_head EXCEPT ![w] = @ + 1]
    /\ normal_pushed' = [normal_pushed EXCEPT ![w] = @ + 1]
    /\ loc_w' = [loc_w EXCEPT ![t] = w]
    /\ Call(t, "flush_load", "idle")
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

ClientSuspend(t, w) ==
    /\ pc[t] = "idle"
    /\ suspends_started < MaxSuspends
    /\ suspend_count' = [suspend_count EXCEPT ![w] = @ + 1]
    /\ suspends_started' = suspends_started + 1
    /\ loc_w' = [loc_w EXCEPT ![t] = w]
    /\ pc' = [pc EXCEPT ![t] = "client_suspended"]
    /\ UNCHANGED <<thread_warp, stack_next, queueing, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current, stack,
                   loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, polls_started>>

ClientResume(t) ==
    /\ pc[t] = "client_suspended"
    /\ Call(t, "resume_sub", "idle")
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* Multi-warp poll({w1, w2}) (lines 464-531)
ClientMultiPoll(t) ==
    /\ EnableMultiPoll
    /\ pc[t] = "idle"
    /\ polls_started < MaxMultiPolls
    /\ polls_started' = polls_started + 1
    /\ pc' = [pc EXCEPT ![t] = "mp_susp_w1"]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current, stack,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started>>

\* =========================================================================
\* 2. WORKER DISPATCH
\* =========================================================================

WorkerPopExec(t, w) ==
    /\ pc[t] = "idle"
    /\ worker_exec_q[w] > 0
    /\ worker_exec_q' = [worker_exec_q EXCEPT ![w] = @ - 1]
    /\ loc_w' = [loc_w EXCEPT ![t] = w]
    /\ pc' = [pc EXCEPT ![t] = "exec_check_susp"]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, tls_current, stack,
                   loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* =========================================================================
\* 3. SUBROUTINES: flush(w), resume(w), preempt_guard(w, level), yield(w)
\*    All operate on w = loc_w[t]
\* =========================================================================

FlushLoad(t) ==
    /\ pc[t] = "flush_load"
    /\ LET w == loc_w[t] IN
       IF queueing[w] = "pending"
       THEN Return(t)
       ELSE /\ pc' = [pc EXCEPT ![t] = "flush_exch"]
            /\ UNCHANGED <<stack, loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_pg_preempted, loc_saved_pg_pre, loc_force,
                           loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_in_task>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

FlushExch(t) ==
    /\ pc[t] = "flush_exch"
    /\ LET w == loc_w[t] IN
       /\ queueing' = [queueing EXCEPT ![w] = "pending"]
       /\ worker_exec_q' = IF queueing[w] = "idle"
                           THEN [worker_exec_q EXCEPT ![w] = @ + 1]
                           ELSE worker_exec_q
    /\ Return(t)
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, q_head, exec_head,
                   executing_depth, tls_current, normal_pushed, normal_executed,
                   stacked_started, reenter_started, suspends_started,
                   polls_started>>

ResumeSub(t) ==
    /\ pc[t] = "resume_sub"
    /\ LET w == loc_w[t] IN
       /\ suspend_count[w] > 0
       /\ suspend_count' = [suspend_count EXCEPT ![w] = @ - 1]
       /\ IF suspend_count[w] = 1
          THEN /\ pc' = [pc EXCEPT ![t] = "resume_cas"]
               /\ UNCHANGED <<stack, loc_w, loc_outer_w, loc_level, loc_pg_state,
                              loc_pg_preempted, loc_saved_pg_pre, loc_force,
                              loc_armed, loc_yield_ret, loc_unwound,
                              loc_poll_pend, loc_poll_exec, loc_in_task>>
          ELSE Return(t)
    /\ UNCHANGED <<thread_warp, stack_next, queueing, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

ResumeCas(t) ==
    /\ pc[t] = "resume_cas"
    /\ LET w == loc_w[t] IN
       IF queueing[w] = "pending"
       THEN /\ queueing' = [queueing EXCEPT ![w] = "idle"]
            /\ pc' = [pc EXCEPT ![t] = "flush_load"]
            /\ UNCHANGED <<stack, loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_pg_preempted, loc_saved_pg_pre, loc_force,
                           loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_in_task>>
       ELSE /\ UNCHANGED queueing
            /\ Return(t)
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

PgLoad1(t) ==
    /\ pc[t] = "pg_load1"
    /\ LET w == loc_w[t] IN
       IF suspend_count[w] <= loc_level[t]
       THEN IF tls_current[t] = w
            THEN /\ loc_pg_state' = [loc_pg_state EXCEPT ![t] = TRUE]
                 /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
                 /\ loc_level' = [loc_level EXCEPT ![t] = 0]
                 /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
                 /\ stack' = [stack EXCEPT ![t] = Tail(@)]
            ELSE /\ pc' = [pc EXCEPT ![t] = "pg_cas"]
                 /\ UNCHANGED <<stack, loc_level, loc_pg_state, loc_pg_preempted>>
       ELSE /\ loc_pg_state' = [loc_pg_state EXCEPT ![t] = FALSE]
            /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ loc_level' = [loc_level EXCEPT ![t] = 0]
            /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
            /\ stack' = [stack EXCEPT ![t] = Tail(@)]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_w, loc_outer_w, loc_saved_pg_pre, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_in_task, normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* preempt(): saves previous tls_current[t] into stack_next[w] and sets tls_current[t] = w
PgCas(t) ==
    /\ pc[t] = "pg_cas"
    /\ LET w == loc_w[t] IN
       IF thread_warp[w] = NONE
       THEN /\ thread_warp' = [thread_warp EXCEPT ![w] = t]
            /\ stack_next'  = [stack_next EXCEPT ![w] = tls_current[t]]
            /\ tls_current' = [tls_current EXCEPT ![t] = w]
            /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = TRUE]
            /\ pc' = [pc EXCEPT ![t] = "pg_recheck"]
            /\ UNCHANGED <<stack, loc_level, loc_pg_state>>
       ELSE /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ loc_pg_state' = [loc_pg_state EXCEPT ![t] = FALSE]
            /\ loc_level' = [loc_level EXCEPT ![t] = 0]
            /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
            /\ stack' = [stack EXCEPT ![t] = Tail(@)]
            /\ UNCHANGED <<thread_warp, stack_next, tls_current>>
    /\ UNCHANGED <<suspend_count, queueing, q_head, exec_head, executing_depth,
                   worker_exec_q, loc_w, loc_outer_w, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

PgRecheck(t) ==
    /\ pc[t] = "pg_recheck"
    /\ LET w == loc_w[t] IN
       /\ loc_pg_state' = [loc_pg_state EXCEPT ![t] = (suspend_count[w] <= loc_level[t])]
       /\ loc_level' = [loc_level EXCEPT ![t] = 0]
       /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
       /\ stack' = [stack EXCEPT ![t] = Tail(@)]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_w, loc_outer_w, loc_pg_preempted, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

\* yield(w): checks *exp == w && thread_warp[w] == t; restores tls_current[t] = stack_next[w]!
YieldStart(t) ==
    /\ pc[t] = "yield_start"
    /\ LET w == loc_w[t] IN
       IF tls_current[t] = w /\ thread_warp[w] = t
       THEN /\ tls_current'     = [tls_current EXCEPT ![t] = stack_next[w]]
            /\ stack_next'      = [stack_next EXCEPT ![w] = NONE]
            /\ executing_depth' = [executing_depth EXCEPT ![w] = 0]
            /\ thread_warp'     = [thread_warp EXCEPT ![w] = NONE]
            /\ loc_yield_ret'   = [loc_yield_ret EXCEPT ![t] = TRUE]
            /\ pc' = [pc EXCEPT ![t] = "yield_exch_q"]
            /\ UNCHANGED <<stack, loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_pg_preempted, loc_saved_pg_pre, loc_force,
                           loc_armed, loc_unwound, loc_poll_pend,
                           loc_poll_exec, loc_in_task>>
       ELSE IF Head(stack[t]) = "idle"
       THEN /\ GoIdle(t)
            /\ UNCHANGED <<tls_current, stack_next, executing_depth, thread_warp>>
       ELSE /\ loc_yield_ret' = [loc_yield_ret EXCEPT ![t] = FALSE]
            /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
            /\ stack' = [stack EXCEPT ![t] = Tail(@)]
            /\ UNCHANGED <<tls_current, stack_next, executing_depth, thread_warp,
                           loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_pg_preempted, loc_saved_pg_pre, loc_force,
                           loc_armed, loc_unwound, loc_poll_pend,
                           loc_poll_exec, loc_in_task>>
    /\ UNCHANGED <<suspend_count, queueing, q_head, exec_head, worker_exec_q,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

YieldExchQ(t) ==
    /\ pc[t] = "yield_exch_q"
    /\ LET w == loc_w[t] IN
       /\ queueing' = [queueing EXCEPT ![w] = "idle"]
       /\ IF queueing[w] = "pending"
          THEN /\ pc' = [pc EXCEPT ![t] = "flush_load"] \* tail-call flush(w)
               /\ UNCHANGED <<stack, loc_w, loc_outer_w, loc_level, loc_pg_state,
                              loc_pg_preempted, loc_saved_pg_pre, loc_force,
                              loc_armed, loc_yield_ret, loc_unwound,
                              loc_poll_pend, loc_poll_exec, loc_in_task>>
          ELSE Return(t)
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* =========================================================================
\* 4. execute<true, false>() on w = loc_w[t]
\* =========================================================================

ExecCheckSusp(t) ==
    /\ pc[t] = "exec_check_susp"
    /\ LET w == loc_w[t] IN
       IF suspend_count[w] = 0
       THEN /\ loc_level' = [loc_level EXCEPT ![t] = 0]
            /\ Call(t, "pg_load1", "exec_after_pg")
            /\ UNCHANGED <<loc_w, loc_outer_w, loc_pg_state, loc_pg_preempted,
                           loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                           loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task>>
       ELSE GoIdle(t)
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

ExecAfterPg(t) ==
    /\ pc[t] = "exec_after_pg"
    /\ IF loc_pg_state[t]
       THEN /\ pc' = [pc EXCEPT ![t] = "exec_recheck_susp"]
            /\ UNCHANGED <<stack, loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_pg_preempted, loc_saved_pg_pre, loc_force,
                           loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_in_task>>
       ELSE IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "idle")
            /\ UNCHANGED <<loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                           loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task>>
       ELSE GoIdle(t)
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

ExecRecheckSusp(t) ==
    /\ pc[t] = "exec_recheck_susp"
    /\ LET w == loc_w[t] IN
       IF suspend_count[w] = 0
       THEN /\ loc_force' = [loc_force EXCEPT ![t] = FALSE]
            /\ Call(t, "ei_enter", "exec_cleanup")
            /\ UNCHANGED queueing
       ELSE /\ queueing' = [queueing EXCEPT ![w] = "pending"]
            /\ pc' = [pc EXCEPT ![t] = "exec_susp_else_check"]
            /\ UNCHANGED <<stack, loc_force>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

ExecSuspElseCheck(t) ==
    /\ pc[t] = "exec_susp_else_check"
    /\ LET w == loc_w[t] IN
       IF ~loc_pg_preempted[t] /\ suspend_count[w] = 0
       THEN IF queueing[w] = "pending"
            THEN /\ queueing' = [queueing EXCEPT ![w] = "idle"]
                 /\ Call(t, "flush_load", "idle")
                 /\ UNCHANGED <<loc_w, loc_outer_w, loc_level, loc_pg_state,
                                loc_pg_preempted, loc_saved_pg_pre, loc_force,
                                loc_armed, loc_yield_ret, loc_unwound,
                                loc_poll_pend, loc_poll_exec, loc_in_task>>
            ELSE /\ UNCHANGED queueing
                 /\ GoIdle(t)
       ELSE /\ UNCHANGED queueing
            /\ IF loc_pg_preempted[t]
               THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
                    /\ Call(t, "yield_start", "idle")
                    /\ UNCHANGED <<loc_w, loc_outer_w, loc_level, loc_pg_state,
                                   loc_saved_pg_pre, loc_force, loc_armed,
                                   loc_yield_ret, loc_unwound, loc_poll_pend,
                                   loc_poll_exec, loc_in_task>>
               ELSE GoIdle(t)
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

ExecCleanup(t) ==
    /\ pc[t] = "exec_cleanup"
    /\ LET w == loc_w[t] IN
       IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "exec_cleanup_after_yield")
            /\ UNCHANGED <<queueing, loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                           loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task>>
       ELSE IF tls_current[t] # w
       THEN /\ Call(t, "flush_load", "idle")
            /\ UNCHANGED <<queueing, loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_pg_preempted, loc_saved_pg_pre, loc_force,
                           loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_in_task>>
       ELSE IF executing_depth[w] = 0
       THEN /\ queueing' = [queueing EXCEPT ![w] = "idle"]
            /\ IF queueing[w] = "pending"
               THEN /\ Call(t, "flush_load", "idle")
                    /\ UNCHANGED <<loc_w, loc_outer_w, loc_level, loc_pg_state,
                                   loc_pg_preempted, loc_saved_pg_pre, loc_force,
                                   loc_armed, loc_yield_ret, loc_unwound,
                                   loc_poll_pend, loc_poll_exec, loc_in_task>>
               ELSE GoIdle(t)
       ELSE /\ UNCHANGED queueing
            /\ GoIdle(t)
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

ExecCleanupAfterYield(t) ==
    /\ pc[t] = "exec_cleanup_after_yield"
    /\ IF ~loc_yield_ret[t]
       THEN /\ loc_yield_ret' = [loc_yield_ret EXCEPT ![t] = FALSE]
            /\ Call(t, "flush_load", "idle")
            /\ UNCHANGED <<loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_pg_preempted, loc_saved_pg_pre, loc_force,
                           loc_armed, loc_unwound, loc_poll_pend,
                           loc_poll_exec, loc_in_task>>
       ELSE GoIdle(t)
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* =========================================================================
\* 5. execute_internal<true, force>() on w = loc_w[t]
\*    Includes 2-warp stacking (w1 -> w2), out-of-order yield, re-entry w1!
\* =========================================================================

EiEnter(t) ==
    /\ pc[t] = "ei_enter"
    /\ LET w == loc_w[t] IN
       /\ executing_depth' = [executing_depth EXCEPT ![w] = @ + 1]
       /\ queueing'        = [queueing EXCEPT ![w] = "executing"]
    /\ loc_armed'   = [loc_armed EXCEPT ![t] = TRUE]
    /\ loc_unwound' = [loc_unwound EXCEPT ![t] = FALSE]
    /\ pc'          = [pc EXCEPT ![t] = "ei_fetch"]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, q_head, exec_head,
                   worker_exec_q, tls_current, stack, loc_w, loc_outer_w,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_saved_pg_pre,
                   loc_force, loc_yield_ret, loc_poll_pend, loc_poll_exec,
                   loc_in_task, normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

EiFetch(t) ==
    /\ pc[t] = "ei_fetch"
    /\ LET w == loc_w[t] IN
       IF exec_head[w] = 0
       THEN /\ exec_head' = [exec_head EXCEPT ![w] = q_head[w]]
            /\ q_head'    = [q_head EXCEPT ![w] = 0]
            /\ IF q_head[w] = 0
               THEN /\ loc_armed' = [loc_armed EXCEPT ![t] = FALSE]
                    /\ pc' = [pc EXCEPT ![t] = "ei_guard_dtor"]
               ELSE /\ pc' = [pc EXCEPT ![t] = "ei_pop_task"]
                    /\ UNCHANGED loc_armed
       ELSE /\ pc' = [pc EXCEPT ![t] = "ei_pop_task"]
            /\ UNCHANGED <<exec_head, q_head, loc_armed>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing,
                   executing_depth, worker_exec_q, tls_current, stack,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

EiPopTask(t) ==
    /\ pc[t] = "ei_pop_task"
    /\ LET w == loc_w[t] IN
       /\ exec_head[w] > 0
       /\ exec_head' = [exec_head EXCEPT ![w] = @ - 1]
       /\ loc_in_task' = [loc_in_task EXCEPT ![t] = w]
       /\ pc' = [pc EXCEPT ![t] = "ei_run_task"]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   executing_depth, worker_exec_q, tls_current, stack,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

\* Normal task completion on w
EiTaskFinish(t) ==
    /\ pc[t] = "ei_run_task"
    /\ LET w == loc_w[t] IN
       /\ loc_in_task' = [loc_in_task EXCEPT ![t] = NONE]
       /\ normal_executed' = [normal_executed EXCEPT ![w] = @ + 1]
       /\ pc' = [pc EXCEPT ![t] = "ei_post_task"]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current, stack,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, normal_pushed,
                   stacked_started, reenter_started, suspends_started,
                   polls_started>>

\* Task running on w1 calls w2.queue_routine(subtask) -> ORDERED STACKING w1 -> w2!
EiTaskStackW2(t) ==
    /\ pc[t] = "ei_run_task"
    /\ loc_w[t] = "w1"
    /\ stacked_started < MaxStackedOps
    /\ stacked_started'  = stacked_started + 1
    /\ normal_pushed'    = [normal_pushed EXCEPT !["w2"] = @ + 1]
    /\ loc_outer_w'      = [loc_outer_w EXCEPT ![t] = "w1"]
    /\ loc_saved_pg_pre' = [loc_saved_pg_pre EXCEPT ![t] = loc_pg_preempted[t]]
    /\ loc_w'            = [loc_w EXCEPT ![t] = "w2"]
    /\ loc_level'        = [loc_level EXCEPT ![t] = 0]
    /\ loc_in_task'      = [loc_in_task EXCEPT ![t] = NONE]
    /\ Call(t, "pg_load1", "stk_w2_after_pg")
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   normal_executed, reenter_started, suspends_started,
                   polls_started>>

StkW2AfterPg(t) ==
    /\ pc[t] = "stk_w2_after_pg"
    /\ IF loc_pg_state[t]
       THEN \* Acquired w2 on top of w1! Now tls_current[t] = "w2", stack_next["w2"] = "w1"
            /\ loc_in_task' = [loc_in_task EXCEPT ![t] = "w2"]
            /\ pc' = [pc EXCEPT ![t] = "stk_w2_run"]
            /\ UNCHANGED <<stack, q_head, loc_pg_preempted>>
       ELSE IF loc_pg_preempted[t]
       THEN \* w2.preempt() succeeded then recheck failed -> yield(w2) restores tls = w1, then push(w2)
            /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "stk_w2_fallback_push")
            /\ UNCHANGED <<q_head, loc_in_task>>
       ELSE \* fallback to w2.push()
            /\ q_head' = [q_head EXCEPT !["w2"] = @ + 1]
            /\ Call(t, "flush_load", "stk_w2_done")
            /\ UNCHANGED <<loc_pg_preempted, loc_in_task>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, exec_head,
                   executing_depth, worker_exec_q, tls_current, loc_w,
                   loc_outer_w, loc_level, loc_pg_state, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, normal_pushed, normal_executed,
                   stacked_started, reenter_started, suspends_started,
                   polls_started>>

StkW2FallbackPush(t) ==
    /\ pc[t] = "stk_w2_fallback_push"
    /\ q_head' = [q_head EXCEPT !["w2"] = @ + 1]
    /\ Call(t, "flush_load", "stk_w2_done")
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, exec_head,
                   executing_depth, worker_exec_q, tls_current, loc_w,
                   loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* Inside stacked w2 task: finish normally -> ~preempt_guard(w2) calls w2.yield()
StkW2FinishNormal(t) ==
    /\ pc[t] = "stk_w2_run"
    /\ loc_in_task' = [loc_in_task EXCEPT ![t] = NONE]
    /\ normal_executed' = [normal_executed EXCEPT !["w2"] = @ + 1]
    /\ IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "stk_w2_done")
       ELSE /\ pc' = [pc EXCEPT ![t] = "stk_w2_done"]
            /\ UNCHANGED <<stack, loc_pg_preempted>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, normal_pushed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* Inside stacked w2 task: explicitly call w2.yield(), then return (~pg calls yield again -> false)
StkW2ExplicitYield(t) ==
    /\ EnableStackedYield
    /\ pc[t] = "stk_w2_run"
    /\ loc_in_task' = [loc_in_task EXCEPT ![t] = NONE]
    /\ normal_executed' = [normal_executed EXCEPT !["w2"] = @ + 1]
    /\ Call(t, "yield_start", "stk_w2_after_explicit_yield")
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, normal_pushed,
                   stacked_started, reenter_started, suspends_started,
                   polls_started>>

StkW2AfterExplicitYield(t) ==
    /\ pc[t] = "stk_w2_after_explicit_yield"
    /\ IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "stk_w2_done")
       ELSE /\ pc' = [pc EXCEPT ![t] = "stk_w2_done"]
            /\ UNCHANGED <<stack, loc_pg_preempted>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

\* Inside stacked w2 task: throw exception -> ~preempt_guard(w2) yields w2, then outer w1 unwinds!
StkW2Throw(t) ==
    /\ EnableStackedThrow
    /\ pc[t] = "stk_w2_run"
    /\ loc_in_task' = [loc_in_task EXCEPT ![t] = NONE]
    /\ normal_executed' = [normal_executed EXCEPT !["w2"] = @ + 1]
    /\ loc_unwound' = [loc_unwound EXCEPT ![t] = TRUE]
    /\ IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "stk_w2_done")
       ELSE /\ pc' = [pc EXCEPT ![t] = "stk_w2_done"]
            /\ UNCHANGED <<stack, loc_pg_preempted>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_poll_pend,
                   loc_poll_exec, normal_pushed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* Inside stacked w2 task: out-of-order w1.yield() attempt! Must return FALSE and leave stack intact
StkW2OutOfOrderYieldW1(t) ==
    /\ EnableOutOfOrderYield
    /\ pc[t] = "stk_w2_run"
    /\ loc_w' = [loc_w EXCEPT ![t] = "w1"]
    /\ Call(t, "yield_start", "stk_w2_after_oo_yield")
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

StkW2AfterOOYield(t) ==
    /\ pc[t] = "stk_w2_after_oo_yield"
    /\ ~loc_yield_ret[t] \* Assert: yielding non-top warp MUST return FALSE!
    /\ loc_w' = [loc_w EXCEPT ![t] = "w2"]
    /\ loc_yield_ret' = [loc_yield_ret EXCEPT ![t] = FALSE]
    /\ loc_in_task' = [loc_in_task EXCEPT ![t] = NONE]
    /\ normal_executed' = [normal_executed EXCEPT !["w2"] = @ + 1]
    /\ IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "stk_w2_done")
       ELSE /\ pc' = [pc EXCEPT ![t] = "stk_w2_done"]
            /\ UNCHANGED <<stack, loc_pg_preempted>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_outer_w, loc_level, loc_pg_state, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_unwound, loc_poll_pend,
                   loc_poll_exec, normal_pushed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* Inside stacked w2 task: attempt w1.queue_routine() (w1 -> w2 -> w1)!
\* Because tls_current[t] = "w2" != "w1" and thread_warp["w1"] = t != NONE,
\* preempt_guard("w1", 0) fails and falls back to w1.push() without cycle!
StkW2ReenterW1(t) ==
    /\ pc[t] = "stk_w2_run"
    /\ reenter_started < MaxReenterW1
    /\ reenter_started' = reenter_started + 1
    /\ normal_pushed'   = [normal_pushed EXCEPT !["w1"] = @ + 1]
    /\ loc_w'           = [loc_w EXCEPT ![t] = "w1"]
    /\ loc_level'       = [loc_level EXCEPT ![t] = 0]
    /\ pc'              = [pc EXCEPT ![t] = "stk_reenter_w1_check"]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current, stack,
                   loc_outer_w, loc_pg_state, loc_pg_preempted, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_executed,
                   stacked_started, suspends_started, polls_started>>

StkReenterW1Check(t) ==
    /\ pc[t] = "stk_reenter_w1_check"
    \* tls_current[t] = "w2" # "w1" AND thread_warp["w1"] = t # NONE => preempt MUST fail!
    /\ tls_current[t] # "w1"
    /\ thread_warp["w1"] = t
    /\ q_head' = [q_head EXCEPT !["w1"] = @ + 1]
    /\ Call(t, "flush_load", "stk_reenter_w1_done")
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, exec_head,
                   executing_depth, worker_exec_q, tls_current, loc_w,
                   loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

StkReenterW1Done(t) ==
    /\ pc[t] = "stk_reenter_w1_done"
    /\ loc_w' = [loc_w EXCEPT ![t] = "w2"]
    /\ loc_level' = [loc_level EXCEPT ![t] = 0]
    /\ pc' = [pc EXCEPT ![t] = "stk_w2_run"]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current, stack,
                   loc_outer_w, loc_pg_state, loc_pg_preempted, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

\* Return from stacked w2 call back to outer w1 task!
StkW2Done(t) ==
    /\ pc[t] = "stk_w2_done"
    /\ loc_w'            = [loc_w EXCEPT ![t] = loc_outer_w[t]]
    /\ loc_outer_w'      = [loc_outer_w EXCEPT ![t] = NONE]
    /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = loc_saved_pg_pre[t]]
    /\ loc_saved_pg_pre' = [loc_saved_pg_pre EXCEPT ![t] = FALSE]
    /\ loc_yield_ret'    = [loc_yield_ret EXCEPT ![t] = FALSE]
    /\ normal_executed'  = [normal_executed EXCEPT ![loc_outer_w[t]] = @ + 1]
    /\ IF loc_unwound[t]
       THEN pc' = [pc EXCEPT ![t] = "ei_guard_dtor"]
       ELSE pc' = [pc EXCEPT ![t] = "ei_post_task"]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_force, loc_armed, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   stacked_started, reenter_started, suspends_started,
                   polls_started>>

EiPostTask(t) ==
    /\ pc[t] = "ei_post_task"
    /\ LET w == loc_w[t] IN
       /\ loc_yield_ret' = [loc_yield_ret EXCEPT ![t] = FALSE]
       /\ IF tls_current[t] # w
          THEN /\ loc_armed' = [loc_armed EXCEPT ![t] = FALSE]
               /\ pc' = [pc EXCEPT ![t] = "ei_guard_dtor"]
               /\ UNCHANGED queueing
          ELSE IF ~loc_force[t] /\ suspend_count[w] # 0
          THEN /\ queueing' = [queueing EXCEPT ![w] = "pending"]
               /\ loc_armed' = [loc_armed EXCEPT ![t] = FALSE]
               /\ pc' = [pc EXCEPT ![t] = "ei_guard_dtor"]
          ELSE IF exec_head[w] > 0
          THEN /\ pc' = [pc EXCEPT ![t] = "ei_pop_task"]
               /\ UNCHANGED <<queueing, loc_armed>>
          ELSE /\ pc' = [pc EXCEPT ![t] = "ei_fetch"]
               /\ UNCHANGED <<queueing, loc_armed>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current, stack,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_unwound, loc_poll_pend,
                   loc_poll_exec, loc_in_task, normal_pushed, normal_executed,
                   stacked_started, reenter_started, suspends_started,
                   polls_started>>

EiGuardDtor(t) ==
    /\ pc[t] = "ei_guard_dtor"
    /\ LET w == loc_w[t] IN
       IF tls_current[t] = w
       THEN /\ executing_depth' = [executing_depth EXCEPT ![w] = @ - 1]
            /\ queueing' = IF loc_armed[t] /\ ~StorageEmpty(w)
                           THEN [queueing EXCEPT ![w] = "pending"]
                           ELSE queueing
       ELSE UNCHANGED <<executing_depth, queueing>>
    /\ loc_armed' = [loc_armed EXCEPT ![t] = FALSE]
    /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
    /\ stack' = [stack EXCEPT ![t] = Tail(@)]
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, q_head, exec_head,
                   worker_exec_q, tls_current, loc_w, loc_outer_w, loc_level,
                   loc_pg_state, loc_pg_preempted, loc_saved_pg_pre, loc_force,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_in_task, normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* =========================================================================
\* 6. MULTI-WARP poll({w1, w2}) (lines 464-531)
\* =========================================================================

MpSuspW1(t) ==
    /\ pc[t] = "mp_susp_w1"
    /\ suspend_count' = [suspend_count EXCEPT !["w1"] = @ + 1]
    /\ loc_poll_pend' = [loc_poll_pend EXCEPT ![t] = FALSE]
    /\ loc_poll_exec' = [loc_poll_exec EXCEPT ![t] = FALSE]
    /\ pc' = [pc EXCEPT ![t] = "mp_susp_w2"]
    /\ UNCHANGED <<thread_warp, stack_next, queueing, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current, stack,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_in_task, normal_pushed, normal_executed,
                   stacked_started, reenter_started, suspends_started,
                   polls_started>>

MpSuspW2(t) ==
    /\ pc[t] = "mp_susp_w2"
    /\ suspend_count' = [suspend_count EXCEPT !["w2"] = @ + 1]
    /\ loc_w' = [loc_w EXCEPT ![t] = "w1"]
    /\ loc_level' = [loc_level EXCEPT ![t] = INF]
    /\ Call(t, "pg_load1", "mp_after_pg")
    /\ UNCHANGED <<thread_warp, stack_next, queueing, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   loc_outer_w, loc_pg_state, loc_pg_preempted, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

MpAfterPg(t) ==
    /\ pc[t] = "mp_after_pg"
    /\ LET w == loc_w[t] IN
       IF loc_pg_state[t]
       THEN IF ~StorageEmpty(w)
            THEN /\ loc_poll_pend' = [loc_poll_pend EXCEPT ![t] = TRUE]
                 /\ loc_poll_exec' = [loc_poll_exec EXCEPT ![t] = TRUE]
                 /\ loc_force' = [loc_force EXCEPT ![t] = TRUE]
                 /\ Call(t, "ei_enter", "mp_release_guard")
            ELSE /\ pc' = [pc EXCEPT ![t] = "mp_pg_dtor"]
                 /\ UNCHANGED <<stack, loc_poll_pend, loc_poll_exec, loc_force>>
       ELSE /\ loc_poll_pend' = [loc_poll_pend EXCEPT ![t] = TRUE]
            /\ pc' = [pc EXCEPT ![t] = "mp_pg_dtor"]
            /\ UNCHANGED <<stack, loc_poll_exec, loc_force>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_armed, loc_yield_ret, loc_unwound,
                   loc_in_task, normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

MpReleaseGuard(t) ==
    /\ pc[t] = "mp_release_guard"
    /\ LET w == loc_w[t] IN
       IF tls_current[t] # w
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "flush_load", "mp_pg_dtor")
            /\ UNCHANGED queueing
       ELSE IF ~loc_pg_preempted[t] /\ executing_depth[w] = 0
       THEN /\ queueing' = IF queueing[w] = "executing"
                           THEN [queueing EXCEPT ![w] = "idle"]
                           ELSE queueing
            /\ pc' = [pc EXCEPT ![t] = "mp_pg_dtor"]
            /\ UNCHANGED <<stack, loc_pg_preempted>>
       ELSE /\ pc' = [pc EXCEPT ![t] = "mp_pg_dtor"]
            /\ UNCHANGED <<stack, loc_pg_preempted, queueing>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current, loc_w,
                   loc_outer_w, loc_level, loc_pg_state, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

MpPgDtor(t) ==
    /\ pc[t] = "mp_pg_dtor"
    /\ IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "mp_next_warp")
       ELSE /\ pc' = [pc EXCEPT ![t] = "mp_next_warp"]
            /\ UNCHANGED <<stack, loc_pg_preempted>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_w, loc_outer_w, loc_level, loc_pg_state, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

MpNextWarp(t) ==
    /\ pc[t] = "mp_next_warp"
    /\ IF ~loc_unwound[t] /\ ~loc_poll_exec[t] /\ loc_w[t] = "w1"
       THEN \* move on to scan w2
            /\ loc_w' = [loc_w EXCEPT ![t] = "w2"]
            /\ loc_level' = [loc_level EXCEPT ![t] = INF]
            /\ Call(t, "pg_load1", "mp_after_pg")
       ELSE \* broke out after executing w1, or finished scanning w2 -> resume w1 then w2
            /\ loc_w' = [loc_w EXCEPT ![t] = "w1"]
            /\ Call(t, "resume_sub", "mp_resume_w2")
            /\ UNCHANGED loc_level
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_outer_w, loc_pg_state, loc_pg_preempted, loc_saved_pg_pre,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_in_task, normal_pushed,
                   normal_executed, stacked_started, reenter_started,
                   suspends_started, polls_started>>

MpResumeW2(t) ==
    /\ pc[t] = "mp_resume_w2"
    /\ loc_w' = [loc_w EXCEPT ![t] = "w2"]
    /\ Call(t, "resume_sub", "mp_loop_end")
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   loc_outer_w, loc_level, loc_pg_state, loc_pg_preempted,
                   loc_saved_pg_pre, loc_force, loc_armed, loc_yield_ret,
                   loc_unwound, loc_poll_pend, loc_poll_exec, loc_in_task,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

MpLoopEnd(t) ==
    /\ pc[t] = "mp_loop_end"
    /\ IF loc_unwound[t] \/ ~loc_poll_pend[t] \/ ~loc_poll_exec[t]
       THEN GoIdle(t)
       ELSE /\ pc' = [pc EXCEPT ![t] = "mp_susp_w1"]
            /\ UNCHANGED <<stack, loc_w, loc_outer_w, loc_level, loc_pg_state,
                           loc_pg_preempted, loc_saved_pg_pre, loc_force,
                           loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_in_task>>
    /\ UNCHANGED <<thread_warp, stack_next, suspend_count, queueing, q_head,
                   exec_head, executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, stacked_started,
                   reenter_started, suspends_started, polls_started>>

\* =========================================================================
\* NEXT-STATE RELATION & FAIRNESS
\* =========================================================================

ClientAction(t) ==
    \/ \E w \in Warps : ClientPush(t, w)
    \/ \E w \in Warps : ClientSuspend(t, w)
    \/ ClientMultiPoll(t)

ProgressAction(t) ==
    \/ ClientResume(t)
    \/ \E w \in Warps : WorkerPopExec(t, w)
    \/ FlushLoad(t)
    \/ FlushExch(t)
    \/ ResumeSub(t)
    \/ ResumeCas(t)
    \/ PgLoad1(t)
    \/ PgCas(t)
    \/ PgRecheck(t)
    \/ YieldStart(t)
    \/ YieldExchQ(t)
    \/ ExecCheckSusp(t)
    \/ ExecAfterPg(t)
    \/ ExecRecheckSusp(t)
    \/ ExecSuspElseCheck(t)
    \/ ExecCleanup(t)
    \/ ExecCleanupAfterYield(t)
    \/ EiEnter(t)
    \/ EiFetch(t)
    \/ EiPopTask(t)
    \/ EiTaskFinish(t)
    \/ EiTaskStackW2(t)
    \/ StkW2AfterPg(t)
    \/ StkW2FallbackPush(t)
    \/ StkW2FinishNormal(t)
    \/ StkW2ExplicitYield(t)
    \/ StkW2AfterExplicitYield(t)
    \/ StkW2Throw(t)
    \/ StkW2OutOfOrderYieldW1(t)
    \/ StkW2AfterOOYield(t)
    \/ StkW2ReenterW1(t)
    \/ StkReenterW1Check(t)
    \/ StkReenterW1Done(t)
    \/ StkW2Done(t)
    \/ EiPostTask(t)
    \/ EiGuardDtor(t)
    \/ MpSuspW1(t)
    \/ MpSuspW2(t)
    \/ MpAfterPg(t)
    \/ MpReleaseGuard(t)
    \/ MpPgDtor(t)
    \/ MpNextWarp(t)
    \/ MpResumeW2(t)
    \/ MpLoopEnd(t)

Next ==
    \E t \in Threads : ClientAction(t) \/ ProgressAction(t)

Fairness ==
    \A t \in Threads : WF_vars(ProgressAction(t))

Spec == Init /\ [][Next]_vars /\ Fairness

\* =========================================================================
\* SAFETY INVARIANTS
\* =========================================================================

TypeOK ==
    /\ \A w \in Warps :
        /\ thread_warp[w] \in Threads \cup {NONE}
        /\ stack_next[w] \in Warps \cup {NONE}
        /\ suspend_count[w] \in Nat
        /\ queueing[w] \in QueueStates
        /\ q_head[w] \in Nat
        /\ exec_head[w] \in Nat
        /\ executing_depth[w] \in Nat
        /\ worker_exec_q[w] \in Nat
    /\ \A t \in Threads : tls_current[t] \in Warps \cup {NONE}

MutualExclusionPerWarp ==
    \A w \in Warps : Cardinality({t \in Threads : loc_in_task[t] = w}) <= 1

NoDuplicateExecution ==
    \A w \in Warps : normal_executed[w] <= normal_pushed[w]

\* Core 2-warp structural invariant: stack_next_warp is acyclic, owned consistently,
\* and tls_current[t] heads the exact chain of warps owned by t!
StackIntegrity ==
    /\ \A w \in Warps : stack_next[w] # w
    /\ ~(stack_next["w1"] = "w2" /\ stack_next["w2"] = "w1")
    /\ \A w \in Warps :
        stack_next[w] # NONE =>
            /\ thread_warp[w] # NONE
            /\ thread_warp[stack_next[w]] = thread_warp[w]
    /\ \A t \in Threads :
        IF tls_current[t] = NONE
        THEN \A w \in Warps : thread_warp[w] # t
        ELSE LET top == tls_current[t]
                 bot == OtherWarp(top)
             IN /\ thread_warp[top] = t
                /\ (thread_warp[bot] = t) <=> (stack_next[top] = bot)

\* =========================================================================
\* LIVENESS & DEADLOCK-FREEDOM
\* =========================================================================

Quiescent ==
    /\ \A w \in Warps :
        /\ q_head[w] = 0
        /\ exec_head[w] = 0
        /\ worker_exec_q[w] = 0
        /\ thread_warp[w] = NONE
        /\ stack_next[w] = NONE
        /\ suspend_count[w] = 0
        /\ queueing[w] = "idle"
        /\ executing_depth[w] = 0
        /\ normal_executed[w] = normal_pushed[w]
    /\ \A t \in Threads : pc[t] = "idle" /\ tls_current[t] = NONE

EventuallyQuiescent == <>[]Quiescent

=============================================================================
