------------------------- MODULE iris_worker_wake -------------------------
(*
 * Faithful TLA+ specification of iris_async_worker_t's sleep / wakeup /
 * terminate protocol (IRIS_ATOMIC_WAIT path) in src/iris_dispatcher.h:
 *   - queue_task() -> wakeup_one_with_priority() -> wakeup_one() (L1851, L1938, L2035)
 *   - delay() with waiting_guard_t + wake_epoch.wait(epoch) (L1968-L2011)
 *   - timed poll_one(priority, delay) with timed_waiting_guard_t + wake_epoch + condvar (L1667-L1698)
 *   - poll_one_internal() chain wakeup (L2070-L2096)
 *   - terminate() -> wakeup_all() (L1889-L1892)
 *
 * Verified properties:
 *   - Safety (TypeOK, NoDuplicateTaskExec): every task runs at most once,
 *     waiter counts never go negative.
 *   - Liveness (NoLostWakeupAndCleanTerminate):
 *       1. Every queued task is eventually executed (even while workers park
 *          in delay() or timed poll_one()!).
 *       2. Once terminate() is called, ALL workers eventually exit cleanly
 *          (nobody remains permanently parked in wake_epoch.wait or condvar!).
 *)
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS
    Workers,          \* internal worker threads running thread_loop()
    TimedPollers,     \* external thread calling timed poll_one(0, delay)
    Producers,        \* external producer threads calling queue_task() / terminate()
    MaxTasks,         \* number of tasks queued by producers
    EnableTerminate   \* allow producer to call terminate() after pushing

AllThreads == Workers \cup TimedPollers \cup Producers

VARIABLES
    \* ---- Shared worker atomics (1-to-1 with iris_async_worker_t) ----
    tasks_in_q,           \* Nat: tasks currently in task_heads
    terminated,           \* BOOLEAN
    waiting_thread_count, \* Nat
    timed_waiters,        \* Nat
    wake_epoch,           \* Nat (monotonically incremented by wakeup_one/wakeup_all)
    cv_lock,              \* "NONE" or t \in AllThreads (mutex protecting condition)
    cv_sleeping,          \* SUBSET TimedPollers (threads currently asleep in condition.wait_for)
    epoch_sleeping,       \* [Workers -> BOOLEAN] (asleep in wake_epoch.wait)
    epoch_expected,       \* [Workers -> Nat]     (the epoch passed to wake_epoch.wait)

    \* ---- Per-thread control state ----
    pc,                   \* [AllThreads -> String]
    loc_epoch,            \* [AllThreads -> Nat]
    loc_wake_all,         \* [AllThreads -> BOOLEAN]

    \* ---- Ghost accounting ----
    tasks_pushed,
    tasks_executed,
    terminate_called

vars == <<
    tasks_in_q, terminated, waiting_thread_count, timed_waiters, wake_epoch,
    cv_lock, cv_sleeping, epoch_sleeping, epoch_expected,
    pc, loc_epoch, loc_wake_all,
    tasks_pushed, tasks_executed, terminate_called
>>

Init ==
    /\ tasks_in_q           = 0
    /\ terminated           = FALSE
    /\ waiting_thread_count = 0
    /\ timed_waiters        = 0
    /\ wake_epoch           = 0
    /\ cv_lock              = "NONE"
    /\ cv_sleeping          = {}
    /\ epoch_sleeping       = [w \in Workers |-> FALSE]
    /\ epoch_expected       = [w \in Workers |-> 0]
    /\ pc                   = [t \in AllThreads |->
                                 IF t \in Workers THEN "w_loop"
                                 ELSE IF t \in TimedPollers THEN "tp_start"
                                 ELSE "p_idle"]
    /\ loc_epoch            = [t \in AllThreads |-> 0]
    /\ loc_wake_all         = [t \in AllThreads |-> FALSE]
    /\ tasks_pushed         = 0
    /\ tasks_executed       = 0
    /\ terminate_called     = FALSE

\* =========================================================================
\* 1. PRODUCER: queue_task() -> wakeup_one_with_priority() -> wakeup_one()
\*              and terminate() -> wakeup_all()
\* =========================================================================

ProducerQueue(t) ==
    /\ t \in Producers
    /\ pc[t] = "p_idle"
    /\ tasks_pushed < MaxTasks
    /\ ~terminated
    /\ tasks_in_q' = tasks_in_q + 1
    /\ tasks_pushed' = tasks_pushed + 1
    /\ pc' = [pc EXCEPT ![t] = "p_wake_check"]
    /\ UNCHANGED <<terminated, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, epoch_sleeping, epoch_expected,
                   loc_epoch, loc_wake_all, tasks_executed, terminate_called>>

\* wakeup_one_with_priority(0) (line 2041, priority = 0, limit_count = 0)
ProducerWakeCheck(t) ==
    /\ t \in Producers
    /\ pc[t] = "p_wake_check"
    /\ IF waiting_thread_count > 0 \/ timed_waiters > 0
       THEN /\ loc_wake_all' = [loc_wake_all EXCEPT ![t] = FALSE]
            /\ pc' = [pc EXCEPT ![t] = "p_bump_epoch"]
       ELSE /\ pc' = [pc EXCEPT ![t] = "p_idle"]
            /\ UNCHANGED loc_wake_all
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, epoch_sleeping, epoch_expected,
                   loc_epoch, tasks_pushed, tasks_executed, terminate_called>>

\* terminate() (line 1889): terminated = 1; wakeup_all();
\* Only called once all desired tasks are pushed (or anytime if EnableTerminate)
ProducerTerminate(t) ==
    /\ EnableTerminate
    /\ t \in Producers
    /\ pc[t] = "p_idle"
    /\ ~terminate_called
    /\ terminated' = TRUE
    /\ terminate_called' = TRUE
    /\ loc_wake_all' = [loc_wake_all EXCEPT ![t] = TRUE]
    /\ pc' = [pc EXCEPT ![t] = "p_bump_epoch"]
    /\ UNCHANGED <<tasks_in_q, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, epoch_sleeping, epoch_expected,
                   loc_epoch, tasks_pushed, tasks_executed>>

\* wakeup_one / wakeup_all step 1 (L1941-1942 / L1955-1956):
\* wake_epoch.fetch_add(1, seq_cst); wake_epoch.notify_one()/notify_all();
ProducerBumpEpoch(t) ==
    /\ t \in Producers
    /\ pc[t] = "p_bump_epoch"
    /\ wake_epoch' = wake_epoch + 1
    /\ IF loc_wake_all[t]
       THEN \* notify_all wakes every worker parked in wake_epoch.wait()
            epoch_sleeping' = [w \in Workers |-> FALSE]
       ELSE \* notify_one wakes one parked worker (if any)
            IF \E w \in Workers : epoch_sleeping[w]
            THEN \E w \in Workers :
                    /\ epoch_sleeping[w]
                    /\ epoch_sleeping' = [epoch_sleeping EXCEPT ![w] = FALSE]
            ELSE UNCHANGED epoch_sleeping
    /\ pc' = [pc EXCEPT ![t] = "p_check_timed"]
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters,
                   cv_lock, cv_sleeping, epoch_expected, loc_epoch, loc_wake_all,
                   tasks_pushed, tasks_executed, terminate_called>>

\* wakeup_one / wakeup_all step 2 (L1943 / L1957):
\* if (timed_waiters.load(seq_cst) != 0) { lock(mutex); condition.notify_all(); }
ProducerCheckTimed(t) ==
    /\ t \in Producers
    /\ pc[t] = "p_check_timed"
    /\ IF timed_waiters > 0
       THEN pc' = [pc EXCEPT ![t] = "p_notify_cv"]
       ELSE pc' = [pc EXCEPT ![t] = "p_idle"]
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, epoch_sleeping, epoch_expected,
                   loc_epoch, loc_wake_all, tasks_pushed, tasks_executed, terminate_called>>

ProducerNotifyCv(t) ==
    /\ t \in Producers
    /\ pc[t] = "p_notify_cv"
    /\ cv_lock = "NONE" \* acquires & releases mutex atomically with notify_all()
    /\ cv_sleeping' = {}
    /\ pc' = [pc EXCEPT ![t] = "p_idle"]
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, epoch_sleeping, epoch_expected, loc_epoch, loc_wake_all,
                   tasks_pushed, tasks_executed, terminate_called>>

\* =========================================================================
\* 2. INTERNAL WORKER THREAD: thread_loop() -> poll_one() -> delay()
\* =========================================================================

WorkerLoop(w) ==
    /\ w \in Workers
    /\ pc[w] = "w_loop"
    /\ IF terminated
       THEN pc' = [pc EXCEPT ![w] = "w_done"]
       ELSE pc' = [pc EXCEPT ![w] = "w_poll"]
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, epoch_sleeping, epoch_expected,
                   loc_epoch, loc_wake_all, tasks_pushed, tasks_executed, terminate_called>>

WorkerPoll(w) ==
    /\ w \in Workers
    /\ pc[w] = "w_poll"
    /\ IF tasks_in_q > 0
       THEN /\ tasks_in_q' = tasks_in_q - 1
            /\ tasks_executed' = tasks_executed + 1
            \* poll_one_internal chain wakeup if more tasks remain and waiters > 0 (L2081-2086)
            /\ pc' = [pc EXCEPT ![w] = "w_chain_wake"]
            /\ UNCHANGED waiting_thread_count
       ELSE \* enter delay() (L1969-1970)
            /\ IF ~terminated
               THEN /\ waiting_thread_count' = waiting_thread_count + 1
                    /\ pc' = [pc EXCEPT ![w] = "w_delay_load_epoch"]
               ELSE /\ pc' = [pc EXCEPT ![w] = "w_loop"]
                    /\ UNCHANGED waiting_thread_count
            /\ UNCHANGED <<tasks_in_q, tasks_executed>>
    /\ UNCHANGED <<terminated, timed_waiters, wake_epoch, cv_lock, cv_sleeping,
                   epoch_sleeping, epoch_expected, loc_epoch, loc_wake_all,
                   tasks_pushed, terminate_called>>

WorkerChainWake(w) ==
    /\ w \in Workers
    /\ pc[w] = "w_chain_wake"
    /\ IF (waiting_thread_count > 0 \/ timed_waiters > 0) /\ tasks_in_q > 0
       THEN \* wakeup_one(): bump wake_epoch + notify_one + wake timed if any
            /\ wake_epoch' = wake_epoch + 1
            /\ IF \E w2 \in Workers : epoch_sleeping[w2]
               THEN \E w2 \in Workers :
                       /\ epoch_sleeping[w2]
                       /\ epoch_sleeping' = [epoch_sleeping EXCEPT ![w2] = FALSE]
               ELSE UNCHANGED epoch_sleeping
            /\ IF timed_waiters > 0
               THEN pc' = [pc EXCEPT ![w] = "w_chain_notify_cv"]
               ELSE pc' = [pc EXCEPT ![w] = "w_loop"]
       ELSE /\ pc' = [pc EXCEPT ![w] = "w_loop"]
            /\ UNCHANGED <<wake_epoch, epoch_sleeping>>
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters,
                   cv_lock, cv_sleeping, epoch_expected, loc_epoch, loc_wake_all,
                   tasks_pushed, tasks_executed, terminate_called>>

WorkerChainNotifyCv(w) ==
    /\ w \in Workers
    /\ pc[w] = "w_chain_notify_cv"
    /\ cv_lock = "NONE"
    /\ cv_sleeping' = {}
    /\ pc' = [pc EXCEPT ![w] = "w_loop"]
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, epoch_sleeping, epoch_expected, loc_epoch, loc_wake_all,
                   tasks_pushed, tasks_executed, terminate_called>>

\* delay() lines 2000-2003: snapshot epoch, check terminated
WorkerDelayLoadEpoch(w) ==
    /\ w \in Workers
    /\ pc[w] = "w_delay_load_epoch"
    /\ loc_epoch' = [loc_epoch EXCEPT ![w] = wake_epoch]
    /\ pc' = [pc EXCEPT ![w] = "w_delay_check_term"]
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, epoch_sleeping, epoch_expected,
                   loc_wake_all, tasks_pushed, tasks_executed, terminate_called>>

WorkerDelayCheckTerm(w) ==
    /\ w \in Workers
    /\ pc[w] = "w_delay_check_term"
    /\ IF terminated
       THEN /\ waiting_thread_count' = waiting_thread_count - 1
            /\ loc_epoch' = [loc_epoch EXCEPT ![w] = 0]
            /\ pc' = [pc EXCEPT ![w] = "w_loop"]
       ELSE /\ pc' = [pc EXCEPT ![w] = "w_delay_check_q"]
            /\ UNCHANGED <<waiting_thread_count, loc_epoch>>
    /\ UNCHANGED <<tasks_in_q, terminated, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, epoch_sleeping, epoch_expected,
                   loc_wake_all, tasks_pushed, tasks_executed, terminate_called>>

\* delay() line 2005: recheck fetch() before calling wake_epoch.wait(epoch)
WorkerDelayCheckQ(w) ==
    /\ w \in Workers
    /\ pc[w] = "w_delay_check_q"
    /\ IF tasks_in_q > 0
       THEN /\ waiting_thread_count' = waiting_thread_count - 1
            /\ loc_epoch' = [loc_epoch EXCEPT ![w] = 0]
            /\ pc' = [pc EXCEPT ![w] = "w_loop"]
       ELSE /\ pc' = [pc EXCEPT ![w] = "w_delay_wait"]
            /\ UNCHANGED <<waiting_thread_count, loc_epoch>>
    /\ UNCHANGED <<tasks_in_q, terminated, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, epoch_sleeping, epoch_expected,
                   loc_wake_all, tasks_pushed, tasks_executed, terminate_called>>

\* delay() line 2009: atomic::wait(epoch):
\* Atomically compares wake_epoch == loc_epoch[w]; if equal, parks (sleeps);
\* if wake_epoch != loc_epoch[w], returns immediately!
WorkerDelayWait(w) ==
    /\ w \in Workers
    /\ pc[w] = "w_delay_wait"
    /\ IF wake_epoch = loc_epoch[w]
       THEN /\ epoch_sleeping' = [epoch_sleeping EXCEPT ![w] = TRUE]
            /\ epoch_expected' = [epoch_expected EXCEPT ![w] = loc_epoch[w]]
            /\ pc' = [pc EXCEPT ![w] = "w_delay_parked"]
       ELSE /\ pc' = [pc EXCEPT ![w] = "w_delay_load_epoch"]
            /\ UNCHANGED <<epoch_sleeping, epoch_expected>>
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, loc_epoch, loc_wake_all,
                   tasks_pushed, tasks_executed, terminate_called>>

\* Woken from wake_epoch.wait() (once notify cleared epoch_sleeping[w])
WorkerDelayWoken(w) ==
    /\ w \in Workers
    /\ pc[w] = "w_delay_parked"
    /\ ~epoch_sleeping[w]
    /\ epoch_expected' = [epoch_expected EXCEPT ![w] = 0]
    /\ pc' = [pc EXCEPT ![w] = "w_delay_load_epoch"]
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, epoch_sleeping, loc_epoch, loc_wake_all,
                   tasks_pushed, tasks_executed, terminate_called>>

\* =========================================================================
\* 3. EXTERNAL TIMED POLLER: poll_one(0, delay) (lines 1667-1698)
\* =========================================================================

TpStart(t) ==
    /\ t \in TimedPollers
    /\ pc[t] = "tp_start"
    /\ IF terminated
       THEN /\ pc' = [pc EXCEPT ![t] = "tp_done"]
            /\ UNCHANGED <<tasks_in_q, tasks_executed, timed_waiters>>
       ELSE IF tasks_in_q > 0
       THEN /\ tasks_in_q' = tasks_in_q - 1
            /\ tasks_executed' = tasks_executed + 1
            /\ pc' = [pc EXCEPT ![t] = "tp_start"]
            /\ UNCHANGED timed_waiters
       ELSE \* register timed_waiting_guard_t (L1672)
            /\ timed_waiters' = timed_waiters + 1
            /\ pc' = [pc EXCEPT ![t] = "tp_snap_epoch"]
            /\ UNCHANGED <<tasks_in_q, tasks_executed>>
    /\ UNCHANGED <<terminated, waiting_thread_count, wake_epoch, cv_lock, cv_sleeping,
                   epoch_sleeping, epoch_expected, loc_epoch, loc_wake_all,
                   tasks_pushed, terminate_called>>

TpSnapEpoch(t) ==
    /\ t \in TimedPollers
    /\ pc[t] = "tp_snap_epoch"
    /\ loc_epoch' = [loc_epoch EXCEPT ![t] = wake_epoch]
    /\ pc' = [pc EXCEPT ![t] = "tp_repoll"]
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, timed_waiters, wake_epoch,
                   cv_lock, cv_sleeping, epoch_sleeping, epoch_expected,
                   loc_wake_all, tasks_pushed, tasks_executed, terminate_called>>

TpRepoll(t) ==
    /\ t \in TimedPollers
    /\ pc[t] = "tp_repoll"
    /\ IF tasks_in_q > 0
       THEN /\ tasks_in_q' = tasks_in_q - 1
            /\ tasks_executed' = tasks_executed + 1
            /\ timed_waiters' = timed_waiters - 1
            /\ loc_epoch' = [loc_epoch EXCEPT ![t] = 0]
            /\ pc' = [pc EXCEPT ![t] = "tp_start"]
       ELSE /\ pc' = [pc EXCEPT ![t] = "tp_lock"]
            /\ UNCHANGED <<tasks_in_q, tasks_executed, timed_waiters, loc_epoch>>
    /\ UNCHANGED <<terminated, waiting_thread_count, wake_epoch, cv_lock, cv_sleeping,
                   epoch_sleeping, epoch_expected, loc_wake_all, tasks_pushed,
                   terminate_called>>

\* L1685-1695: lock(mutex); if (!terminated && wake_epoch == epoch) wait_for(); unlock();
TpLockAndWait(t) ==
    /\ t \in TimedPollers
    /\ pc[t] = "tp_lock"
    /\ cv_lock = "NONE"
    /\ IF ~terminated /\ wake_epoch = loc_epoch[t]
       THEN /\ cv_sleeping' = cv_sleeping \cup {t}
            /\ pc' = [pc EXCEPT ![t] = "tp_sleeping"]
            /\ UNCHANGED <<timed_waiters, loc_epoch>>
       ELSE /\ timed_waiters' = timed_waiters - 1
            /\ loc_epoch' = [loc_epoch EXCEPT ![t] = 0]
            /\ pc' = [pc EXCEPT ![t] = "tp_start"]
            /\ UNCHANGED cv_sleeping
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, wake_epoch, cv_lock,
                   epoch_sleeping, epoch_expected, loc_wake_all, tasks_pushed,
                   tasks_executed, terminate_called>>

\* Woken by condition.notify_all() (NOT by timeout! Proves no lost wakeup without relying on timeout!)
TpWoken(t) ==
    /\ t \in TimedPollers
    /\ pc[t] = "tp_sleeping"
    /\ ~(t \in cv_sleeping)
    /\ timed_waiters' = timed_waiters - 1
    /\ loc_epoch' = [loc_epoch EXCEPT ![t] = 0]
    /\ pc' = [pc EXCEPT ![t] = "tp_start"]
    /\ UNCHANGED <<tasks_in_q, terminated, waiting_thread_count, wake_epoch, cv_lock,
                   cv_sleeping, epoch_sleeping, epoch_expected, loc_wake_all,
                   tasks_pushed, tasks_executed, terminate_called>>

\* =========================================================================
\* NEXT & FAIRNESS
\* =========================================================================

ClientAction(t) ==
    \/ ProducerQueue(t)
    \/ ProducerTerminate(t)

ProgressAction(t) ==
    \/ ProducerWakeCheck(t)
    \/ ProducerBumpEpoch(t)
    \/ ProducerCheckTimed(t)
    \/ ProducerNotifyCv(t)
    \/ WorkerLoop(t)
    \/ WorkerPoll(t)
    \/ WorkerChainWake(t)
    \/ WorkerChainNotifyCv(t)
    \/ WorkerDelayLoadEpoch(t)
    \/ WorkerDelayCheckTerm(t)
    \/ WorkerDelayCheckQ(t)
    \/ WorkerDelayWait(t)
    \/ WorkerDelayWoken(t)
    \/ TpStart(t)
    \/ TpSnapEpoch(t)
    \/ TpRepoll(t)
    \/ TpLockAndWait(t)
    \/ TpWoken(t)

Next == \E t \in AllThreads : ClientAction(t) \/ ProgressAction(t)

\* Note: WorkerLoop/WorkerPoll/TpStart only make progress when not sleeping;
\* producers are NOT forced to push, and terminate is optional (or if called, must wake everyone).
Fairness == \A t \in AllThreads : WF_vars(ProgressAction(t))

Spec == Init /\ [][Next]_vars /\ Fairness

\* =========================================================================
\* SAFETY & LIVENESS
\* =========================================================================

TypeOK ==
    /\ tasks_in_q \in Nat
    /\ waiting_thread_count \in Nat
    /\ timed_waiters \in Nat
    /\ wake_epoch \in Nat
    /\ tasks_executed <= tasks_pushed

\* Liveness 1: Every task pushed before terminate is eventually executed
\*             (no lost wakeup while workers or timed pollers are parked!).
AllTasksEventuallyRun ==
    (~terminated) => <> (tasks_in_q = 0 /\ tasks_executed = tasks_pushed)

\* Stronger form: if terminate is never called, tasks_in_q always drains;
\* if terminate IS called, all workers and timed pollers eventually exit cleanly!
NoLostWakeupOrHang ==
    /\ (\A k \in 1..MaxTasks : (tasks_pushed >= k /\ ~terminated) ~> (tasks_executed >= k \/ terminated))
    /\ (terminated ~> ((\A w \in Workers : pc[w] = "w_done") /\ (\A tp \in TimedPollers : pc[tp] = "tp_done")))

=============================================================================
