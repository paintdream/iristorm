---------------------------- MODULE iris_warp ----------------------------
(*
 * Faithful TLA+ specification of iris_warp_t (strand = true) from
 * src/iris_dispatcher.h (commit 992a56af3).
 *
 * Each TLA+ action corresponds to a single atomic operation (or atomic
 * boundary) in the C++ implementation so TLC exhaustively explores all
 * interleavings across threads.
 *
 * Modeling discipline:
 *   - Every C++ stack local is reset to its default value when a thread
 *     returns to "idle" (when its C++ call frame no longer exists), avoiding
 *     spurious state explosion from dead local bits.
 *
 * Verified properties:
 *   Safety:
 *     - TypeOK: state domains stay well-formed
 *     - MutualExclusionNormal: at most 1 thread runs a normal warp task
 *     - NoNormalParallelOverlap: non-force normal tasks never overlap with
 *       parallel tasks (queue_routine_parallel)
 *     - NoDuplicateExecution: tasks never execute more than pushed
 *     - OwnerMatchesTLS: thread_warp and tls_current stay consistent
 *   Liveness (under weak fairness of worker + in-flight steps):
 *     - EventuallyQuiescent: no lost wakeups, no livelock, no stuck queueing
 *       state, every pushed normal & parallel task eventually completes.
 *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Threads,                \* e.g., {"t1", "t2"} or {"t1", "t2", "t3"}
    MaxNormalTasks,         \* bound on normal tasks submitted by clients
    MaxSuspends,            \* bound on client suspend/resume pairs
    MaxParTasks,            \* bound on parallel tasks (queue_routine_parallel_post)
    MaxPolls,               \* bound on poll() invocations
    EnableTaskYield,        \* allow a running task to call warp.yield()
    EnableTaskThrow,        \* allow a running task to throw an exception
    EnableDirectRoutine,    \* enable queue_routine() (preempt fast-path + push fallback)
    EnableParallel,         \* enable queue_routine_parallel_post()
    EnablePoll,             \* enable top-level poll()
    EnableNestedPoll        \* allow a running task to call poll() reentrantly

NONE == "NONE"
THIS == "THIS"
INF  == 999

QueueStates == {"idle", "pending", "executing"}

VARIABLES
    \* ---- Shared atomic / warp state (1-to-1 with iris_warp_t) ----
    thread_warp,      \* NONE or t \in Threads
    suspend_count,    \* Nat
    queueing,         \* "idle" | "pending" | "executing"
    q_head,           \* Nat: tasks in storage.queueing_head (atomic MPSC)
    exec_head,        \* Nat: tasks in storage.executing_head (non-atomic)
    parallel_head,    \* Nat: tasks in parallel_task_head (atomic MPSC)
    executing_depth,  \* Nat: reentrancy depth (non-atomic)

    \* ---- Worker queues (abstracted async_worker) ----
    worker_exec_q,    \* Nat: queued execute_t(*this) items
    worker_par_q,     \* Nat: queued suspend_t parallel tasks

    \* ---- Per-thread state ----
    tls_current,      \* [Threads -> {NONE, THIS}]
    pc,               \* [Threads -> String]
    stack,            \* [Threads -> Seq(String)] return continuation stack
    \* Per-thread stack locals (reset whenever thread returns to "idle")
    loc_level,        \* [Threads -> {0, INF}] preempt_guard suspend_level
    loc_pg_state,     \* [Threads -> BOOLEAN] preempt_guard.state
    loc_pg_preempted, \* [Threads -> BOOLEAN] preempt_guard.preempted
    loc_force,        \* [Threads -> BOOLEAN] execute_internal<strand, force>
    loc_armed,        \* [Threads -> BOOLEAN] execute_internal_guard_t.armed
    loc_yield_ret,    \* [Threads -> BOOLEAN] return value of yield()
    loc_unwound,      \* [Threads -> BOOLEAN] exception unwinding flag
    loc_poll_pend,    \* [Threads -> BOOLEAN] poll pending_count != 0
    loc_poll_exec,    \* [Threads -> BOOLEAN] poll executing_count != 0
    loc_par_in_task,  \* [Threads -> BOOLEAN] thread in parallel task body
    loc_norm_in_task, \* [Threads -> BOOLEAN] thread in non-force normal task body
    loc_saved_pg_pre, \* [Threads -> BOOLEAN] outer preempted saved across nested poll
    loc_saved_force,  \* [Threads -> BOOLEAN] outer force saved across nested poll
    loc_saved_armed,  \* [Threads -> BOOLEAN] outer armed saved across nested poll

    \* ---- Ghost accounting variables for Safety & Liveness ----
    normal_pushed,
    normal_executed,
    par_pushed,
    par_executed,
    suspends_started,
    polls_started

vars == <<
    thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
    executing_depth, worker_exec_q, worker_par_q,
    tls_current, pc, stack,
    loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
    loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
    loc_par_in_task, loc_norm_in_task,
    loc_saved_pg_pre, loc_saved_force, loc_saved_armed,
    normal_pushed, normal_executed, par_pushed, par_executed,
    suspends_started, polls_started
>>

\* Reset all dead C++ stack locals when a thread finishes a top-level call
GoIdle(t) ==
    /\ pc'               = [pc EXCEPT ![t] = "idle"]
    /\ stack'            = [stack EXCEPT ![t] = <<>>]
    /\ loc_level'        = [loc_level EXCEPT ![t] = 0]
    /\ loc_pg_state'     = [loc_pg_state EXCEPT ![t] = FALSE]
    /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
    /\ loc_force'        = [loc_force EXCEPT ![t] = FALSE]
    /\ loc_armed'        = [loc_armed EXCEPT ![t] = FALSE]
    /\ loc_yield_ret'    = [loc_yield_ret EXCEPT ![t] = FALSE]
    /\ loc_unwound'      = [loc_unwound EXCEPT ![t] = FALSE]
    /\ loc_poll_pend'    = [loc_poll_pend EXCEPT ![t] = FALSE]
    /\ loc_poll_exec'    = [loc_poll_exec EXCEPT ![t] = FALSE]
    /\ loc_par_in_task'  = [loc_par_in_task EXCEPT ![t] = FALSE]
    /\ loc_norm_in_task' = [loc_norm_in_task EXCEPT ![t] = FALSE]
    /\ loc_saved_pg_pre' = [loc_saved_pg_pre EXCEPT ![t] = FALSE]
    /\ loc_saved_force'  = [loc_saved_force EXCEPT ![t] = FALSE]
    /\ loc_saved_armed'  = [loc_saved_armed EXCEPT ![t] = FALSE]

\* Helpers for calling / returning from internal subroutines
Call(t, target, retPc) ==
    /\ pc' = [pc EXCEPT ![t] = target]
    /\ stack' = [stack EXCEPT ![t] = <<retPc>> \o @]

\* Return from subroutine; if returning to "idle", reset all locals cleanly
Return(t) ==
    /\ Len(stack[t]) > 0
    /\ IF Head(stack[t]) = "idle"
       THEN GoIdle(t)
       ELSE /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
            /\ stack' = [stack EXCEPT ![t] = Tail(@)]
            /\ UNCHANGED <<loc_level, loc_pg_state, loc_pg_preempted, loc_force,
                           loc_armed, loc_yield_ret, loc_unwound, loc_poll_pend,
                           loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                           loc_saved_pg_pre, loc_saved_force, loc_saved_armed>>

StorageEmpty == (exec_head = 0 /\ q_head = 0)

Init ==
    /\ thread_warp      = NONE
    /\ suspend_count    = 0
    /\ queueing         = "idle"
    /\ q_head           = 0
    /\ exec_head        = 0
    /\ parallel_head    = 0
    /\ executing_depth  = 0
    /\ worker_exec_q    = 0
    /\ worker_par_q     = 0
    /\ tls_current      = [t \in Threads |-> NONE]
    /\ pc               = [t \in Threads |-> "idle"]
    /\ stack            = [t \in Threads |-> <<>>]
    /\ loc_level        = [t \in Threads |-> 0]
    /\ loc_pg_state     = [t \in Threads |-> FALSE]
    /\ loc_pg_preempted = [t \in Threads |-> FALSE]
    /\ loc_force        = [t \in Threads |-> FALSE]
    /\ loc_armed        = [t \in Threads |-> FALSE]
    /\ loc_yield_ret    = [t \in Threads |-> FALSE]
    /\ loc_unwound      = [t \in Threads |-> FALSE]
    /\ loc_poll_pend    = [t \in Threads |-> FALSE]
    /\ loc_poll_exec    = [t \in Threads |-> FALSE]
    /\ loc_par_in_task  = [t \in Threads |-> FALSE]
    /\ loc_norm_in_task = [t \in Threads |-> FALSE]
    /\ loc_saved_pg_pre = [t \in Threads |-> FALSE]
    /\ loc_saved_force  = [t \in Threads |-> FALSE]
    /\ loc_saved_armed  = [t \in Threads |-> FALSE]
    /\ normal_pushed    = 0
    /\ normal_executed  = 0
    /\ par_pushed       = 0
    /\ par_executed     = 0
    /\ suspends_started = 0
    /\ polls_started    = 0

\* =========================================================================
\* 1. CLIENT ENTRY POINTS (no fairness needed; bounded by Max* constants)
\* =========================================================================

\* Client calls queue_routine_post() -> push<true>() (line 1020)
ClientPush(t) ==
    /\ pc[t] = "idle"
    /\ normal_pushed < MaxNormalTasks
    /\ q_head' = q_head + 1
    /\ normal_pushed' = normal_pushed + 1
    /\ Call(t, "flush_load", "idle")
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_executed, par_pushed,
                   par_executed, suspends_started, polls_started>>

\* Client calls queue_routine() (lines 416-427): try preempt_guard(0), else push()
ClientQueueRoutine(t) ==
    /\ EnableDirectRoutine
    /\ pc[t] = "idle"
    /\ normal_pushed < MaxNormalTasks
    /\ normal_pushed' = normal_pushed + 1
    /\ loc_level' = [loc_level EXCEPT ![t] = 0]
    /\ Call(t, "pg_load1", "qr_after_pg")
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_executed, par_pushed,
                   par_executed, suspends_started, polls_started>>

QrAfterPg(t) ==
    /\ pc[t] = "qr_after_pg"
    /\ IF loc_pg_state[t]
       THEN \* run func() inline
            /\ loc_norm_in_task' = [loc_norm_in_task EXCEPT ![t] = TRUE]
            /\ pc' = [pc EXCEPT ![t] = "qr_run_task"]
            /\ UNCHANGED <<stack, q_head, loc_pg_preempted, loc_level, loc_pg_state,
                           loc_force, loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_par_in_task,
                           loc_saved_pg_pre, loc_saved_force, loc_saved_armed>>
       ELSE IF loc_pg_preempted[t]
       THEN \* preempted succeeded, recheck failed -> ~preempt_guard() yields, then post!
            /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "qr_fallback_push")
            /\ UNCHANGED <<q_head, loc_level, loc_pg_state, loc_force, loc_armed,
                           loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                           loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                           loc_saved_force, loc_saved_armed>>
       ELSE \* fallback to queue_routine_post()
            /\ q_head' = q_head + 1
            /\ Call(t, "flush_load", "idle")
            /\ UNCHANGED <<loc_level, loc_pg_state, loc_pg_preempted, loc_force,
                           loc_armed, loc_yield_ret, loc_unwound, loc_poll_pend,
                           loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                           loc_saved_pg_pre, loc_saved_force, loc_saved_armed>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

QrFallbackPush(t) ==
    /\ pc[t] = "qr_fallback_push"
    /\ q_head' = q_head + 1
    /\ Call(t, "flush_load", "idle")
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

QrRunTaskFinish(t) ==
    /\ pc[t] = "qr_run_task"
    /\ loc_norm_in_task' = [loc_norm_in_task EXCEPT ![t] = FALSE]
    /\ normal_executed' = normal_executed + 1
    /\ IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "idle")
            /\ UNCHANGED <<loc_level, loc_pg_state, loc_force, loc_armed,
                           loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                           loc_par_in_task, loc_saved_pg_pre, loc_saved_force,
                           loc_saved_armed>>
       ELSE /\ pc' = [pc EXCEPT ![t] = "idle"]
            /\ stack' = [stack EXCEPT ![t] = <<>>]
            /\ loc_level' = [loc_level EXCEPT ![t] = 0]
            /\ loc_pg_state' = [loc_pg_state EXCEPT ![t] = FALSE]
            /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ loc_force' = [loc_force EXCEPT ![t] = FALSE]
            /\ loc_armed' = [loc_armed EXCEPT ![t] = FALSE]
            /\ loc_yield_ret' = [loc_yield_ret EXCEPT ![t] = FALSE]
            /\ loc_unwound' = [loc_unwound EXCEPT ![t] = FALSE]
            /\ loc_poll_pend' = [loc_poll_pend EXCEPT ![t] = FALSE]
            /\ loc_poll_exec' = [loc_poll_exec EXCEPT ![t] = FALSE]
            /\ loc_par_in_task' = [loc_par_in_task EXCEPT ![t] = FALSE]
            /\ loc_saved_pg_pre' = [loc_saved_pg_pre EXCEPT ![t] = FALSE]
            /\ loc_saved_force' = [loc_saved_force EXCEPT ![t] = FALSE]
            /\ loc_saved_armed' = [loc_saved_armed EXCEPT ![t] = FALSE]
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   normal_pushed, par_pushed, par_executed, suspends_started,
                   polls_started>>

\* Client calls suspend() (line 391), then later resumes
ClientSuspend(t) ==
    /\ pc[t] = "idle"
    /\ suspends_started < MaxSuspends
    /\ suspend_count' = suspend_count + 1
    /\ suspends_started' = suspends_started + 1
    /\ pc' = [pc EXCEPT ![t] = "client_suspended"]
    /\ UNCHANGED <<thread_warp, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, polls_started>>

\* Client matches its suspend() with resume() (FAIR so suspend never leaks)
ClientResume(t) ==
    /\ pc[t] = "client_suspended"
    /\ Call(t, "resume_sub", "idle")
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

\* Client calls queue_routine_parallel_post() (line 768, self_execute = false)
ClientParallelPost(t) ==
    /\ EnableParallel
    /\ pc[t] = "idle"
    /\ par_pushed < MaxParTasks
    /\ suspend_count' = suspend_count + 1
    /\ par_pushed' = par_pushed + 1
    /\ pc' = [pc EXCEPT ![t] = "par_check_tw"]
    /\ UNCHANGED <<thread_warp, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_executed, suspends_started, polls_started>>

\* Client calls poll() (line 464)
ClientPoll(t) ==
    /\ EnablePoll
    /\ pc[t] = "idle"
    /\ polls_started < MaxPolls
    /\ polls_started' = polls_started + 1
    /\ Call(t, "poll_loop_start", "idle")
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started>>

\* =========================================================================
\* 2. WORKER THREAD DISPATCH (FAIR)
\* =========================================================================

WorkerPopExec(t) ==
    /\ pc[t] = "idle"
    /\ worker_exec_q > 0
    /\ worker_exec_q' = worker_exec_q - 1
    /\ pc' = [pc EXCEPT ![t] = "exec_check_susp"]
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_par_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

WorkerPopPar(t) ==
    /\ pc[t] = "idle"
    /\ worker_par_q > 0
    /\ worker_par_q' = worker_par_q - 1
    /\ loc_par_in_task' = [loc_par_in_task EXCEPT ![t] = TRUE]
    /\ pc' = [pc EXCEPT ![t] = "par_task_finish"]
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_norm_in_task, loc_saved_pg_pre, loc_saved_force,
                   loc_saved_armed, normal_pushed, normal_executed, par_pushed,
                   par_executed, suspends_started, polls_started>>

ParTaskFinish(t) ==
    /\ pc[t] = "par_task_finish"
    /\ loc_par_in_task' = [loc_par_in_task EXCEPT ![t] = FALSE]
    /\ par_executed' = par_executed + 1
    /\ Call(t, "resume_sub", "idle")
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_norm_in_task, loc_saved_pg_pre, loc_saved_force,
                   loc_saved_armed, normal_pushed, normal_executed, par_pushed,
                   suspends_started, polls_started>>

\* =========================================================================
\* 3. SUBROUTINE: flush() (lines 1006-1016)
\* =========================================================================

FlushLoad(t) ==
    /\ pc[t] = "flush_load"
    /\ IF queueing = "pending"
       THEN Return(t)
       ELSE /\ pc' = [pc EXCEPT ![t] = "flush_exch"]
            /\ UNCHANGED <<stack, loc_level, loc_pg_state, loc_pg_preempted,
                           loc_force, loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_par_in_task,
                           loc_norm_in_task, loc_saved_pg_pre, loc_saved_force,
                           loc_saved_armed>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

FlushExch(t) ==
    /\ pc[t] = "flush_exch"
    /\ queueing' = "pending"
    /\ worker_exec_q' = IF queueing = "idle" THEN worker_exec_q + 1 ELSE worker_exec_q
    /\ Return(t)
    /\ UNCHANGED <<thread_warp, suspend_count, q_head, exec_head, parallel_head,
                   executing_depth, worker_par_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

\* =========================================================================
\* 4. SUBROUTINE: resume() (lines 399-412)
\* =========================================================================

ResumeSub(t) ==
    /\ pc[t] = "resume_sub"
    /\ suspend_count > 0
    /\ suspend_count' = suspend_count - 1
    /\ IF suspend_count = 1
       THEN /\ pc' = [pc EXCEPT ![t] = "resume_cas"]
            /\ UNCHANGED <<stack, loc_level, loc_pg_state, loc_pg_preempted,
                           loc_force, loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_par_in_task,
                           loc_norm_in_task, loc_saved_pg_pre, loc_saved_force,
                           loc_saved_armed>>
       ELSE Return(t)
    /\ UNCHANGED <<thread_warp, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

ResumeCas(t) ==
    /\ pc[t] = "resume_cas"
    /\ IF queueing = "pending"
       THEN /\ queueing' = "idle"
            /\ pc' = [pc EXCEPT ![t] = "flush_load"] \* tail-call flush()
            /\ UNCHANGED <<stack, loc_level, loc_pg_state, loc_pg_preempted,
                           loc_force, loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_par_in_task,
                           loc_norm_in_task, loc_saved_pg_pre, loc_saved_force,
                           loc_saved_armed>>
       ELSE /\ UNCHANGED queueing
            /\ Return(t)
    /\ UNCHANGED <<thread_warp, suspend_count, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

\* =========================================================================
\* 5. SUBROUTINE: preempt_guard_t constructor (lines 100-116)
\* =========================================================================

PgLoad1(t) ==
    /\ pc[t] = "pg_load1"
    /\ IF suspend_count <= loc_level[t]
       THEN IF tls_current[t] = THIS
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
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound, loc_poll_pend,
                   loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

PgCas(t) ==
    /\ pc[t] = "pg_cas"
    /\ IF thread_warp = NONE
       THEN /\ thread_warp' = t
            /\ tls_current' = [tls_current EXCEPT ![t] = THIS]
            /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = TRUE]
            /\ pc' = [pc EXCEPT ![t] = "pg_recheck"]
            /\ UNCHANGED <<stack, loc_level, loc_pg_state>>
       ELSE /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ loc_pg_state' = [loc_pg_state EXCEPT ![t] = FALSE]
            /\ loc_level' = [loc_level EXCEPT ![t] = 0]
            /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
            /\ stack' = [stack EXCEPT ![t] = Tail(@)]
            /\ UNCHANGED <<thread_warp, tls_current>>
    /\ UNCHANGED <<suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound, loc_poll_pend,
                   loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

PgRecheck(t) ==
    /\ pc[t] = "pg_recheck"
    /\ loc_pg_state' = [loc_pg_state EXCEPT ![t] = (suspend_count <= loc_level[t])]
    /\ loc_level' = [loc_level EXCEPT ![t] = 0]
    /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
    /\ stack' = [stack EXCEPT ![t] = Tail(@)]
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_pg_preempted, loc_force, loc_armed, loc_yield_ret, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

\* =========================================================================
\* 6. SUBROUTINE: yield() (lines 363-388)
\* =========================================================================

YieldCheckAndRelease(t) ==
    /\ pc[t] = "yield_start"
    /\ IF tls_current[t] = THIS /\ thread_warp = t
       THEN /\ tls_current' = [tls_current EXCEPT ![t] = NONE]
            /\ executing_depth' = 0
            /\ thread_warp' = NONE
            /\ loc_yield_ret' = [loc_yield_ret EXCEPT ![t] = TRUE]
            /\ pc' = [pc EXCEPT ![t] = "yield_exch_q"]
            /\ UNCHANGED <<stack, loc_level, loc_pg_state, loc_pg_preempted,
                           loc_force, loc_armed, loc_unwound, loc_poll_pend,
                           loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                           loc_saved_pg_pre, loc_saved_force, loc_saved_armed>>
       ELSE IF Head(stack[t]) = "idle"
       THEN /\ GoIdle(t)
            /\ UNCHANGED <<tls_current, executing_depth, thread_warp>>
       ELSE /\ loc_yield_ret' = [loc_yield_ret EXCEPT ![t] = FALSE]
            /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
            /\ stack' = [stack EXCEPT ![t] = Tail(@)]
            /\ UNCHANGED <<tls_current, executing_depth, thread_warp,
                           loc_level, loc_pg_state, loc_pg_preempted, loc_force,
                           loc_armed, loc_unwound, loc_poll_pend, loc_poll_exec,
                           loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                           loc_saved_force, loc_saved_armed>>
    /\ UNCHANGED <<suspend_count, queueing, q_head, exec_head, parallel_head,
                   worker_exec_q, worker_par_q, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

\* Line 373: if (queueing.exchange(idle, seq_cst) == pending) flush();
YieldExchQ(t) ==
    /\ pc[t] = "yield_exch_q"
    /\ queueing' = "idle"
    /\ IF queueing = "pending"
       THEN Call(t, "flush_load", "yield_check_par")
       ELSE /\ pc' = [pc EXCEPT ![t] = "yield_check_par"]
            /\ UNCHANGED stack
    /\ UNCHANGED <<thread_warp, suspend_count, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

\* Line 377: if (has_parallel_task()) { preempt_guard_t pg(*this, ~0); if (pg) execute_parallel(); }
YieldCheckPar(t) ==
    /\ pc[t] = "yield_check_par"
    /\ IF parallel_head > 0
       THEN /\ loc_level' = [loc_level EXCEPT ![t] = INF]
            /\ Call(t, "pg_load1", "yield_par_after_pg")
            /\ UNCHANGED <<loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                           loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                           loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                           loc_saved_force, loc_saved_armed>>
       ELSE Return(t)
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

YieldParAfterPg(t) ==
    /\ pc[t] = "yield_par_after_pg"
    /\ IF loc_pg_state[t]
       THEN /\ worker_par_q' = worker_par_q + parallel_head
            /\ parallel_head' = 0
       ELSE UNCHANGED <<worker_par_q, parallel_head>>
    /\ IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ pc' = [pc EXCEPT ![t] = "yield_start"]
            /\ UNCHANGED <<stack, loc_level, loc_pg_state, loc_force, loc_armed,
                           loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                           loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                           loc_saved_force, loc_saved_armed>>
       ELSE Return(t)
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

\* =========================================================================
\* 7. execute<strand=true, force=false>() (lines 954-988)
\* =========================================================================

ExecCheckSusp(t) ==
    /\ pc[t] = "exec_check_susp"
    /\ IF suspend_count = 0
       THEN /\ loc_level' = [loc_level EXCEPT ![t] = 0]
            /\ Call(t, "pg_load1", "exec_after_pg")
       ELSE /\ pc' = [pc EXCEPT ![t] = "exec_tail_par"]
            /\ UNCHANGED <<stack, loc_level>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

ExecAfterPg(t) ==
    /\ pc[t] = "exec_after_pg"
    /\ IF loc_pg_state[t]
       THEN /\ worker_par_q' = worker_par_q + parallel_head
            /\ parallel_head' = 0
            /\ pc' = [pc EXCEPT ![t] = "exec_recheck_susp"]
            /\ UNCHANGED <<stack, loc_pg_preempted>>
       ELSE /\ UNCHANGED <<worker_par_q, parallel_head>>
            /\ IF loc_pg_preempted[t]
               THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
                    /\ Call(t, "yield_start", "exec_tail_par")
               ELSE /\ pc' = [pc EXCEPT ![t] = "exec_tail_par"]
                    /\ UNCHANGED <<stack, loc_pg_preempted>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current, loc_level, loc_pg_state,
                   loc_force, loc_armed, loc_yield_ret, loc_unwound, loc_poll_pend,
                   loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

ExecRecheckSusp(t) ==
    /\ pc[t] = "exec_recheck_susp"
    /\ IF suspend_count = 0
       THEN /\ loc_force' = [loc_force EXCEPT ![t] = FALSE]
            /\ Call(t, "ei_enter", "exec_cleanup")
            /\ UNCHANGED queueing
       ELSE /\ queueing' = "pending"
            /\ pc' = [pc EXCEPT ![t] = "exec_susp_else_check"]
            /\ UNCHANGED <<stack, loc_force>>
    /\ UNCHANGED <<thread_warp, suspend_count, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

ExecSuspElseCheck(t) ==
    /\ pc[t] = "exec_susp_else_check"
    /\ IF ~loc_pg_preempted[t] /\ suspend_count = 0
       THEN IF queueing = "pending"
            THEN /\ queueing' = "idle"
                 /\ Call(t, "flush_load", "exec_tail_par")
                 /\ UNCHANGED loc_pg_preempted
            ELSE /\ pc' = [pc EXCEPT ![t] = "exec_tail_par"]
                 /\ UNCHANGED <<stack, queueing, loc_pg_preempted>>
       ELSE /\ UNCHANGED queueing
            /\ IF loc_pg_preempted[t]
               THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
                    /\ Call(t, "yield_start", "exec_tail_par")
               ELSE /\ pc' = [pc EXCEPT ![t] = "exec_tail_par"]
                    /\ UNCHANGED <<stack, loc_pg_preempted>>
    /\ UNCHANGED <<thread_warp, suspend_count, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

\* execute_cleanup_guard_t::cleanup() (lines 667-685)
ExecCleanup(t) ==
    /\ pc[t] = "exec_cleanup"
    /\ IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "exec_cleanup_after_yield")
            /\ UNCHANGED queueing
       ELSE IF tls_current[t] # THIS
       THEN /\ Call(t, "flush_load", "exec_after_cleanup")
            /\ UNCHANGED <<loc_pg_preempted, queueing>>
       ELSE IF executing_depth = 0
       THEN /\ queueing' = "idle"
            /\ IF queueing = "pending"
               THEN Call(t, "flush_load", "exec_after_cleanup")
               ELSE /\ pc' = [pc EXCEPT ![t] = "exec_after_cleanup"]
                    /\ UNCHANGED stack
            /\ UNCHANGED loc_pg_preempted
       ELSE /\ pc' = [pc EXCEPT ![t] = "exec_after_cleanup"]
            /\ UNCHANGED <<stack, loc_pg_preempted, queueing>>
    /\ UNCHANGED <<thread_warp, suspend_count, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

ExecCleanupAfterYield(t) ==
    /\ pc[t] = "exec_cleanup_after_yield"
    /\ loc_yield_ret' = [loc_yield_ret EXCEPT ![t] = FALSE]
    /\ IF ~loc_yield_ret[t]
       THEN Call(t, "flush_load", "exec_after_cleanup")
       ELSE /\ pc' = [pc EXCEPT ![t] = "exec_after_cleanup"]
            /\ UNCHANGED stack
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_unwound, loc_poll_pend, loc_poll_exec, loc_par_in_task,
                   loc_norm_in_task, loc_saved_pg_pre, loc_saved_force,
                   loc_saved_armed, normal_pushed, normal_executed, par_pushed,
                   par_executed, suspends_started, polls_started>>

ExecAfterCleanup(t) ==
    /\ pc[t] = "exec_after_cleanup"
    /\ IF loc_unwound[t]
       THEN GoIdle(t)
       ELSE /\ pc' = [pc EXCEPT ![t] = "exec_tail_par"]
            /\ UNCHANGED <<stack, loc_level, loc_pg_state, loc_pg_preempted,
                           loc_force, loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_par_in_task,
                           loc_norm_in_task, loc_saved_pg_pre, loc_saved_force,
                           loc_saved_armed>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

ExecTailPar(t) ==
    /\ pc[t] = "exec_tail_par"
    /\ IF parallel_head > 0
       THEN /\ loc_level' = [loc_level EXCEPT ![t] = INF]
            /\ Call(t, "pg_load1", "exec_tail_par_after_pg")
            /\ UNCHANGED <<loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                           loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                           loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                           loc_saved_force, loc_saved_armed>>
       ELSE GoIdle(t)
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

ExecTailParAfterPg(t) ==
    /\ pc[t] = "exec_tail_par_after_pg"
    /\ IF loc_pg_state[t]
       THEN /\ worker_par_q' = worker_par_q + parallel_head
            /\ parallel_head' = 0
       ELSE UNCHANGED <<worker_par_q, parallel_head>>
    /\ IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "idle")
            /\ UNCHANGED <<loc_level, loc_pg_state, loc_force, loc_armed,
                           loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                           loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                           loc_saved_force, loc_saved_armed>>
       ELSE GoIdle(t)
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

\* =========================================================================
\* 8. SUBROUTINE: execute_internal<strand=true, force>() (lines 827-884)
\* =========================================================================

EiEnter(t) ==
    /\ pc[t] = "ei_enter"
    /\ executing_depth' = executing_depth + 1
    /\ loc_armed' = [loc_armed EXCEPT ![t] = TRUE]
    /\ loc_unwound' = [loc_unwound EXCEPT ![t] = FALSE]
    /\ queueing' = "executing"
    /\ pc' = [pc EXCEPT ![t] = "ei_fetch"]
    /\ UNCHANGED <<thread_warp, suspend_count, q_head, exec_head, parallel_head,
                   worker_exec_q, worker_par_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force,
                   loc_yield_ret, loc_poll_pend, loc_poll_exec, loc_par_in_task,
                   loc_norm_in_task, loc_saved_pg_pre, loc_saved_force,
                   loc_saved_armed, normal_pushed, normal_executed, par_pushed,
                   par_executed, suspends_started, polls_started>>

EiFetch(t) ==
    /\ pc[t] = "ei_fetch"
    /\ IF exec_head = 0
       THEN /\ exec_head' = q_head
            /\ q_head' = 0
            /\ IF q_head = 0
               THEN /\ loc_armed' = [loc_armed EXCEPT ![t] = FALSE]
                    /\ pc' = [pc EXCEPT ![t] = "ei_guard_dtor"]
               ELSE /\ pc' = [pc EXCEPT ![t] = "ei_pop_task"]
                    /\ UNCHANGED loc_armed
       ELSE /\ pc' = [pc EXCEPT ![t] = "ei_pop_task"]
            /\ UNCHANGED <<exec_head, q_head, loc_armed>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

EiPopTask(t) ==
    /\ pc[t] = "ei_pop_task"
    /\ exec_head > 0
    /\ exec_head' = exec_head - 1
    /\ loc_norm_in_task' = [loc_norm_in_task EXCEPT ![t] = ~loc_force[t]]
    /\ pc' = [pc EXCEPT ![t] = "ei_run_task"]
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_saved_pg_pre, loc_saved_force,
                   loc_saved_armed, normal_pushed, normal_executed, par_pushed,
                   par_executed, suspends_started, polls_started>>

EiTaskFinishNormal(t) ==
    /\ pc[t] = "ei_run_task"
    /\ loc_norm_in_task' = [loc_norm_in_task EXCEPT ![t] = FALSE]
    /\ normal_executed' = normal_executed + 1
    /\ pc' = [pc EXCEPT ![t] = "ei_post_task"]
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_saved_pg_pre, loc_saved_force,
                   loc_saved_armed, normal_pushed, par_pushed, par_executed,
                   suspends_started, polls_started>>

EiTaskYield(t) ==
    /\ EnableTaskYield
    /\ pc[t] = "ei_run_task"
    /\ loc_norm_in_task' = [loc_norm_in_task EXCEPT ![t] = FALSE]
    /\ normal_executed' = normal_executed + 1
    /\ Call(t, "yield_start", "ei_post_task")
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_saved_pg_pre, loc_saved_force,
                   loc_saved_armed, normal_pushed, par_pushed, par_executed,
                   suspends_started, polls_started>>

EiTaskThrow(t) ==
    /\ EnableTaskThrow
    /\ pc[t] = "ei_run_task"
    /\ loc_norm_in_task' = [loc_norm_in_task EXCEPT ![t] = FALSE]
    /\ normal_executed' = normal_executed + 1
    /\ loc_unwound' = [loc_unwound EXCEPT ![t] = TRUE]
    /\ pc' = [pc EXCEPT ![t] = "ei_guard_dtor"]
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_poll_pend, loc_poll_exec, loc_par_in_task,
                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed,
                   normal_pushed, par_pushed, par_executed, suspends_started,
                   polls_started>>

\* Running task calls warp.poll() reentrantly (single nesting level: executing_depth = 1)
EiTaskNestedPoll(t) ==
    /\ EnableNestedPoll
    /\ pc[t] = "ei_run_task"
    /\ executing_depth = 1
    /\ polls_started < MaxPolls
    /\ polls_started' = polls_started + 1
    /\ loc_norm_in_task' = [loc_norm_in_task EXCEPT ![t] = FALSE]
    /\ loc_saved_pg_pre' = [loc_saved_pg_pre EXCEPT ![t] = loc_pg_preempted[t]]
    /\ loc_saved_force'  = [loc_saved_force EXCEPT ![t] = loc_force[t]]
    /\ loc_saved_armed'  = [loc_saved_armed EXCEPT ![t] = loc_armed[t]]
    /\ Call(t, "poll_loop_start", "ei_after_nested_poll")
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, normal_pushed, normal_executed, par_pushed,
                   par_executed, suspends_started>>

EiAfterNestedPoll(t) ==
    /\ pc[t] = "ei_after_nested_poll"
    /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = loc_saved_pg_pre[t]]
    /\ loc_force'        = [loc_force EXCEPT ![t] = loc_saved_force[t]]
    /\ loc_armed'        = [loc_armed EXCEPT ![t] = loc_saved_armed[t]]
    /\ loc_saved_pg_pre' = [loc_saved_pg_pre EXCEPT ![t] = FALSE]
    /\ loc_saved_force'  = [loc_saved_force EXCEPT ![t] = FALSE]
    /\ loc_saved_armed'  = [loc_saved_armed EXCEPT ![t] = FALSE]
    /\ normal_executed'  = normal_executed + 1
    /\ IF loc_unwound[t]
       THEN \* inner poll threw an exception -> unwind outer execute_internal!
            pc' = [pc EXCEPT ![t] = "ei_guard_dtor"]
       ELSE pc' = [pc EXCEPT ![t] = "ei_post_task"]
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_yield_ret, loc_unwound, loc_poll_pend,
                   loc_poll_exec, loc_par_in_task, loc_norm_in_task, normal_pushed,
                   par_pushed, par_executed, suspends_started, polls_started>>

EiPostTask(t) ==
    /\ pc[t] = "ei_post_task"
    /\ loc_yield_ret' = [loc_yield_ret EXCEPT ![t] = FALSE]
    /\ IF tls_current[t] # THIS
       THEN /\ loc_armed' = [loc_armed EXCEPT ![t] = FALSE]
            /\ pc' = [pc EXCEPT ![t] = "ei_guard_dtor"]
            /\ UNCHANGED queueing
       ELSE IF ~loc_force[t] /\ suspend_count # 0
       THEN /\ queueing' = "pending"
            /\ loc_armed' = [loc_armed EXCEPT ![t] = FALSE]
            /\ pc' = [pc EXCEPT ![t] = "ei_guard_dtor"]
       ELSE IF exec_head > 0
       THEN /\ pc' = [pc EXCEPT ![t] = "ei_pop_task"]
            /\ UNCHANGED <<queueing, loc_armed>>
       ELSE /\ pc' = [pc EXCEPT ![t] = "ei_fetch"]
            /\ UNCHANGED <<queueing, loc_armed>>
    /\ UNCHANGED <<thread_warp, suspend_count, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current, stack,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_unwound,
                   loc_poll_pend, loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

EiGuardDtor(t) ==
    /\ pc[t] = "ei_guard_dtor"
    /\ IF tls_current[t] = THIS
       THEN /\ executing_depth' = executing_depth - 1
            /\ queueing' = IF loc_armed[t] /\ ~StorageEmpty THEN "pending" ELSE queueing
       ELSE UNCHANGED <<executing_depth, queueing>>
    /\ loc_armed' = [loc_armed EXCEPT ![t] = FALSE]
    /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
    /\ stack' = [stack EXCEPT ![t] = Tail(@)]
    /\ UNCHANGED <<thread_warp, suspend_count, q_head, exec_head, parallel_head,
                   worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

\* =========================================================================
\* 9. queue_routine_parallel_internal<false>() (lines 768-807)
\* =========================================================================

ParCheckTw(t) ==
    /\ pc[t] = "par_check_tw"
    /\ IF thread_warp = NONE
       THEN /\ worker_par_q' = worker_par_q + 1
            /\ GoIdle(t)
            /\ UNCHANGED parallel_head
       ELSE /\ parallel_head' = parallel_head + 1
            /\ pc' = [pc EXCEPT ![t] = "par_dekker_tw"]
            /\ UNCHANGED <<worker_par_q, stack, loc_level, loc_pg_state,
                           loc_pg_preempted, loc_force, loc_armed, loc_yield_ret,
                           loc_unwound, loc_poll_pend, loc_poll_exec,
                           loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                           loc_saved_force, loc_saved_armed>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

ParDekkerTw(t) ==
    /\ pc[t] = "par_dekker_tw"
    /\ IF thread_warp = NONE
       THEN /\ loc_level' = [loc_level EXCEPT ![t] = INF]
            /\ Call(t, "pg_load1", "par_dekker_after_pg")
       ELSE /\ Call(t, "flush_load", "idle")
            /\ UNCHANGED loc_level
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

ParDekkerAfterPg(t) ==
    /\ pc[t] = "par_dekker_after_pg"
    /\ IF loc_pg_state[t]
       THEN /\ worker_par_q' = worker_par_q + parallel_head
            /\ parallel_head' = 0
            /\ IF loc_pg_preempted[t]
               THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
                    /\ Call(t, "yield_start", "idle")
                    /\ UNCHANGED <<loc_level, loc_pg_state, loc_force, loc_armed,
                                   loc_yield_ret, loc_unwound, loc_poll_pend,
                                   loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed>>
               ELSE GoIdle(t)
       ELSE /\ UNCHANGED <<worker_par_q, parallel_head>>
            /\ IF loc_pg_preempted[t]
               THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
                    /\ Call(t, "yield_start", "par_dekker_fallback_flush")
                    /\ UNCHANGED <<loc_level, loc_pg_state, loc_force, loc_armed,
                                   loc_yield_ret, loc_unwound, loc_poll_pend,
                                   loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed>>
               ELSE /\ Call(t, "flush_load", "idle")
                    /\ UNCHANGED <<loc_level, loc_pg_state, loc_pg_preempted, loc_force,
                                   loc_armed, loc_yield_ret, loc_unwound, loc_poll_pend,
                                   loc_poll_exec, loc_par_in_task, loc_norm_in_task,
                                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

ParDekkerFallbackFlush(t) ==
    /\ pc[t] = "par_dekker_fallback_flush"
    /\ Call(t, "flush_load", "idle")
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

\* =========================================================================
\* 10. poll<poll_async_worker=false>() (lines 464-531, single warp)
\* =========================================================================

PollLoopStart(t) ==
    /\ pc[t] = "poll_loop_start"
    /\ suspend_count' = suspend_count + 1
    /\ loc_poll_pend' = [loc_poll_pend EXCEPT ![t] = FALSE]
    /\ loc_poll_exec' = [loc_poll_exec EXCEPT ![t] = FALSE]
    /\ loc_level' = [loc_level EXCEPT ![t] = INF]
    /\ Call(t, "pg_load1", "poll_after_pg")
    /\ UNCHANGED <<thread_warp, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_par_in_task, loc_norm_in_task,
                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

PollAfterPg(t) ==
    /\ pc[t] = "poll_after_pg"
    /\ IF loc_pg_state[t]
       THEN IF ~StorageEmpty \/ parallel_head > 0
            THEN /\ loc_poll_pend' = [loc_poll_pend EXCEPT ![t] = TRUE]
                 /\ loc_poll_exec' = [loc_poll_exec EXCEPT ![t] = TRUE]
                 /\ worker_par_q' = worker_par_q + parallel_head
                 /\ parallel_head' = 0
                 /\ loc_force' = [loc_force EXCEPT ![t] = TRUE]
                 /\ Call(t, "ei_enter", "poll_release_guard")
            ELSE /\ pc' = [pc EXCEPT ![t] = "poll_pg_dtor"]
                 /\ UNCHANGED <<stack, loc_poll_pend, loc_poll_exec, worker_par_q,
                                parallel_head, loc_force>>
       ELSE /\ loc_poll_pend' = [loc_poll_pend EXCEPT ![t] = TRUE]
            /\ pc' = [pc EXCEPT ![t] = "poll_pg_dtor"]
            /\ UNCHANGED <<stack, loc_poll_exec, worker_par_q, parallel_head, loc_force>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head,
                   executing_depth, worker_exec_q, tls_current, loc_level, loc_pg_state,
                   loc_pg_preempted, loc_armed, loc_yield_ret, loc_unwound,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

PollReleaseGuard(t) ==
    /\ pc[t] = "poll_release_guard"
    /\ IF tls_current[t] # THIS
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "flush_load", "poll_pg_dtor")
            /\ UNCHANGED queueing
       ELSE IF ~loc_pg_preempted[t] /\ executing_depth = 0
       THEN /\ queueing' = IF queueing = "executing" THEN "idle" ELSE queueing
            /\ pc' = [pc EXCEPT ![t] = "poll_pg_dtor"]
            /\ UNCHANGED <<stack, loc_pg_preempted>>
       ELSE /\ pc' = [pc EXCEPT ![t] = "poll_pg_dtor"]
            /\ UNCHANGED <<stack, loc_pg_preempted, queueing>>
    /\ UNCHANGED <<thread_warp, suspend_count, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

PollPgDtor(t) ==
    /\ pc[t] = "poll_pg_dtor"
    /\ IF loc_pg_preempted[t]
       THEN /\ loc_pg_preempted' = [loc_pg_preempted EXCEPT ![t] = FALSE]
            /\ Call(t, "yield_start", "poll_resume")
       ELSE /\ pc' = [pc EXCEPT ![t] = "poll_resume"]
            /\ UNCHANGED <<stack, loc_pg_preempted>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

PollResume(t) ==
    /\ pc[t] = "poll_resume"
    /\ Call(t, "resume_sub", "poll_loop_end")
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   loc_level, loc_pg_state, loc_pg_preempted, loc_force, loc_armed,
                   loc_yield_ret, loc_unwound, loc_poll_pend, loc_poll_exec,
                   loc_par_in_task, loc_norm_in_task, loc_saved_pg_pre,
                   loc_saved_force, loc_saved_armed, normal_pushed, normal_executed,
                   par_pushed, par_executed, suspends_started, polls_started>>

PollLoopEnd(t) ==
    /\ pc[t] = "poll_loop_end"
    /\ IF loc_unwound[t] \/ ~loc_poll_pend[t] \/ ~loc_poll_exec[t]
       THEN /\ loc_poll_pend' = [loc_poll_pend EXCEPT ![t] = FALSE]
            /\ loc_poll_exec' = [loc_poll_exec EXCEPT ![t] = FALSE]
            /\ IF Head(stack[t]) = "idle"
               THEN GoIdle(t)
               ELSE /\ pc' = [pc EXCEPT ![t] = Head(stack[t])]
                    /\ stack' = [stack EXCEPT ![t] = Tail(@)]
                    /\ UNCHANGED <<loc_level, loc_pg_state, loc_pg_preempted,
                                   loc_force, loc_armed, loc_yield_ret, loc_unwound,
                                   loc_par_in_task, loc_norm_in_task,
                                   loc_saved_pg_pre, loc_saved_force, loc_saved_armed>>
       ELSE /\ pc' = [pc EXCEPT ![t] = "poll_loop_start"]
            /\ UNCHANGED <<stack, loc_level, loc_pg_state, loc_pg_preempted,
                           loc_force, loc_armed, loc_yield_ret, loc_unwound,
                           loc_poll_pend, loc_poll_exec, loc_par_in_task,
                           loc_norm_in_task, loc_saved_pg_pre, loc_saved_force,
                           loc_saved_armed>>
    /\ UNCHANGED <<thread_warp, suspend_count, queueing, q_head, exec_head, parallel_head,
                   executing_depth, worker_exec_q, worker_par_q, tls_current,
                   normal_pushed, normal_executed, par_pushed, par_executed,
                   suspends_started, polls_started>>

\* =========================================================================
\* NEXT-STATE RELATION & FAIRNESS
\* =========================================================================

ClientAction(t) ==
    \/ ClientPush(t)
    \/ ClientQueueRoutine(t)
    \/ ClientSuspend(t)
    \/ ClientParallelPost(t)
    \/ ClientPoll(t)

ProgressAction(t) ==
    \/ ClientResume(t)
    \/ QrAfterPg(t)
    \/ QrFallbackPush(t)
    \/ QrRunTaskFinish(t)
    \/ WorkerPopExec(t)
    \/ WorkerPopPar(t)
    \/ ParTaskFinish(t)
    \/ FlushLoad(t)
    \/ FlushExch(t)
    \/ ResumeSub(t)
    \/ ResumeCas(t)
    \/ PgLoad1(t)
    \/ PgCas(t)
    \/ PgRecheck(t)
    \/ YieldCheckAndRelease(t)
    \/ YieldExchQ(t)
    \/ YieldCheckPar(t)
    \/ YieldParAfterPg(t)
    \/ ExecCheckSusp(t)
    \/ ExecAfterPg(t)
    \/ ExecRecheckSusp(t)
    \/ ExecSuspElseCheck(t)
    \/ ExecCleanup(t)
    \/ ExecCleanupAfterYield(t)
    \/ ExecAfterCleanup(t)
    \/ ExecTailPar(t)
    \/ ExecTailParAfterPg(t)
    \/ EiEnter(t)
    \/ EiFetch(t)
    \/ EiPopTask(t)
    \/ EiTaskFinishNormal(t)
    \/ EiTaskYield(t)
    \/ EiTaskThrow(t)
    \/ EiTaskNestedPoll(t)
    \/ EiAfterNestedPoll(t)
    \/ EiPostTask(t)
    \/ EiGuardDtor(t)
    \/ ParCheckTw(t)
    \/ ParDekkerTw(t)
    \/ ParDekkerAfterPg(t)
    \/ ParDekkerFallbackFlush(t)
    \/ PollLoopStart(t)
    \/ PollAfterPg(t)
    \/ PollReleaseGuard(t)
    \/ PollPgDtor(t)
    \/ PollResume(t)
    \/ PollLoopEnd(t)

Next ==
    \E t \in Threads : ClientAction(t) \/ ProgressAction(t)

Fairness ==
    \A t \in Threads : WF_vars(ProgressAction(t))

Spec == Init /\ [][Next]_vars /\ Fairness

\* =========================================================================
\* SAFETY INVARIANTS
\* =========================================================================

TypeOK ==
    /\ thread_warp \in Threads \cup {NONE}
    /\ suspend_count \in Nat
    /\ queueing \in QueueStates
    /\ q_head \in Nat
    /\ exec_head \in Nat
    /\ parallel_head \in Nat
    /\ executing_depth \in Nat
    /\ worker_exec_q \in Nat
    /\ worker_par_q \in Nat

MutualExclusionNormal ==
    Cardinality({t \in Threads : loc_norm_in_task[t]}) <= 1

NoNormalParallelOverlap ==
    ~(\E t1, t2 \in Threads : loc_norm_in_task[t1] /\ loc_par_in_task[t2])

NoDuplicateExecution ==
    /\ normal_executed <= normal_pushed
    /\ par_executed <= par_pushed

OwnerMatchesTLS ==
    \A t \in Threads : (tls_current[t] = THIS) <=> (thread_warp = t)

\* =========================================================================
\* LIVENESS PROPERTY (No lost wakeup, no livelock, no leaked state)
\* =========================================================================

Quiescent ==
    /\ q_head = 0
    /\ exec_head = 0
    /\ parallel_head = 0
    /\ worker_exec_q = 0
    /\ worker_par_q = 0
    /\ thread_warp = NONE
    /\ suspend_count = 0
    /\ queueing = "idle"
    /\ executing_depth = 0
    /\ normal_executed = normal_pushed
    /\ par_executed = par_pushed
    /\ \A t \in Threads : pc[t] = "idle"

EventuallyQuiescent == <>[]Quiescent

=============================================================================
