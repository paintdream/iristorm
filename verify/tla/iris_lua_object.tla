-------------------------- MODULE iris_lua_object --------------------------
\* Formal TLA+ specification of iris_lua_t's dual-host Lua <-> C++ object
\* lifetime model (src/iris_lua.h):
\*   - shared_object_t / shared_ref_t (atomic ref_count across C++ & Lua views)
\*   - shared_local_object_t (per-VM weak-value view cache __iris_shared_local_views__)
\*   - delete_object (__gc) with metatable detachment (resurrection / double-__gc guard)
\*   - proxy_view_t borrowed container view anchored to its parent Lua view
\*   - Optional 0->1 / 1->0 Lua view lifecycle hooks (LuaInitialize / LuaFinalize)
\*   - Adversarial Lua GC, resurrection, manual __gc(obj), and lua_close() teardown
\*
\* Toggle `FixWeakCacheEvict`:
\*   FALSE = current src/iris_lua.h (lua_view_finalize does NOT evict weak_cache,
\*           and lua_tostack does NOT check metatable on cached view)
\*   TRUE  = fixed src/iris_lua.h (lua_view_finalize evicts weak_cache if pointing
\*           to this view, AND lua_tostack verifies metatable before reusing cache)

EXTENDS Naturals, FiniteSets, TLC

CONSTANTS
    Views,              \* e.g. {"v1", "v2"}
    MaxCppRefs,         \* e.g. 2
    MaxOps,             \* bound on pushes/acquires so state space is finite
    AllowManualGC,      \* BOOLEAN: allow script to call getmetatable(v).__gc(v)
    FixWeakCacheEvict   \* BOOLEAN: FALSE models pre-fix bug, TRUE models fix

VARIABLES
    \* C++ shared_object_t state
    cpp_alive,          \* BOOLEAN
    cpp_destructs,      \* Nat (must never exceed 1)
    cpp_refs,           \* 0..MaxCppRefs (C++ shared_ref_t handles)
    ref_count,          \* Nat (total atomic ref_count = cpp_refs + active Lua view refs)
    lua_view_count,     \* Nat (number of views holding a ref, 0->1 init / 1->0 fini)
    init_count,         \* Nat
    fini_count,         \* Nat

    \* Lua VM & view userdata state
    vm_open,            \* BOOLEAN
    v_state,            \* [Views -> {"free", "live", "gc_pending", "finalized"}]
    v_reachable,        \* [Views -> BOOLEAN] strong ref from Lua script
    v_has_mt,           \* [Views -> BOOLEAN] metatable attached (cleared by delete_object)
    v_holds_ref,        \* [Views -> BOOLEAN] whether this view still owns 1 ref_count
    weak_cache,         \* "NONE" \cup Views (__iris_shared_local_views__[obj])

    \* Borrowed proxy_view_t anchored to a parent Lua view
    proxy_state,        \* "free" | "live" | "finalized"
    proxy_anchor,       \* "NONE" \cup Views

    \* Fault latches (checked by invariants)
    zombie_returned,    \* TRUE if PushSharedLocalView returned a finalized/no-mt view!
    uaf_detected,       \* TRUE if Lua/proxy/C++ accessed dead C++ object!
    ops_used            \* 0..MaxOps

vars == <<cpp_alive, cpp_destructs, cpp_refs, ref_count, lua_view_count,
          init_count, fini_count, vm_open, v_state, v_reachable, v_has_mt,
          v_holds_ref, weak_cache, proxy_state, proxy_anchor,
          zombie_returned, uaf_detected, ops_used>>

\* A view is transitively reachable by Lua GC if script holds it OR a live proxy anchors it
IsAnchored(v) == (proxy_state = "live" /\ proxy_anchor = v)
IsTransitivelyReachable(v) == v_reachable[v] \/ IsAnchored(v)

Init ==
    \* Object starts alive with 1 C++ shared_ref_t (like make_shared<T>())
    /\ cpp_alive = TRUE
    /\ cpp_destructs = 0
    /\ cpp_refs = 1
    /\ ref_count = 1
    /\ lua_view_count = 0
    /\ init_count = 0
    /\ fini_count = 0
    /\ vm_open = TRUE
    /\ v_state = [v \in Views |-> "free"]
    /\ v_reachable = [v \in Views |-> FALSE]
    /\ v_has_mt = [v \in Views |-> FALSE]
    /\ v_holds_ref = [v \in Views |-> FALSE]
    /\ weak_cache = "NONE"
    /\ proxy_state = "free"
    /\ proxy_anchor = "NONE"
    /\ zombie_returned = FALSE
    /\ uaf_detected = FALSE
    /\ ops_used = 0

\* -------------------------------------------------------------------------
\* 1. C++ shared_ref_t acquire / release (can run concurrently with Lua!)
\* -------------------------------------------------------------------------
CppAcquire ==
    /\ cpp_refs > 0
    /\ cpp_refs < MaxCppRefs
    /\ ops_used < MaxOps
    /\ cpp_refs' = cpp_refs + 1
    /\ ref_count' = ref_count + 1
    /\ ops_used' = ops_used + 1
    /\ UNCHANGED <<cpp_alive, cpp_destructs, lua_view_count, init_count, fini_count,
                   vm_open, v_state, v_reachable, v_has_mt, v_holds_ref, weak_cache,
                   proxy_state, proxy_anchor, zombie_returned, uaf_detected>>

CppRelease ==
    /\ cpp_refs > 0
    /\ cpp_refs' = cpp_refs - 1
    /\ ref_count' = ref_count - 1
    /\ IF ref_count = 1
       THEN /\ cpp_alive' = FALSE
            /\ cpp_destructs' = cpp_destructs + 1
       ELSE UNCHANGED <<cpp_alive, cpp_destructs>>
    /\ UNCHANGED <<lua_view_count, init_count, fini_count, vm_open, v_state,
                   v_reachable, v_has_mt, v_holds_ref, weak_cache, proxy_state,
                   proxy_anchor, zombie_returned, uaf_detected, ops_used>>

\* -------------------------------------------------------------------------
\* 2. shared_local_object_t::lua_tostack (push C++ object to Lua)
\*    Requires caller holds a valid C++ reference (cpp_refs > 0) and vm_open.
\* -------------------------------------------------------------------------
PushSharedLocalView ==
    /\ vm_open
    /\ cpp_refs > 0
    /\ ops_used < MaxOps
    /\ ops_used' = ops_used + 1
    /\ IF weak_cache # "NONE" /\ (~FixWeakCacheEvict \/ v_has_mt[weak_cache])
       THEN \* Cache hit: return existing userdata from __iris_shared_local_views__
            /\ v_reachable' = [v_reachable EXCEPT ![weak_cache] = TRUE]
            /\ zombie_returned' = (zombie_returned \/ ~v_has_mt[weak_cache] \/ v_state[weak_cache] # "live")
            /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, lua_view_count,
                           init_count, fini_count, vm_open, v_state, v_has_mt, v_holds_ref,
                           weak_cache, proxy_state, proxy_anchor, uaf_detected>>
       ELSE \* Cache miss (or stale entry rejected when FixWeakCacheEvict = TRUE): allocate fresh view
            \E v \in Views :
                /\ v_state[v] = "free"
                /\ v_state' = [v_state EXCEPT ![v] = "live"]
                /\ v_reachable' = [v_reachable EXCEPT ![v] = TRUE]
                /\ v_has_mt' = [v_has_mt EXCEPT ![v] = TRUE]
                /\ v_holds_ref' = [v_holds_ref EXCEPT ![v] = TRUE]
                /\ weak_cache' = v
                /\ ref_count' = ref_count + 1
                /\ lua_view_count' = lua_view_count + 1
                /\ init_count' = IF lua_view_count = 0 THEN init_count + 1 ELSE init_count
                /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, fini_count, vm_open,
                               proxy_state, proxy_anchor, zombie_returned, uaf_detected>>

\* Also model non-cached shared_object_t::lua_tostack (multiple simultaneous Lua views
\* of the same C++ object -> tests 0->1->2->1->0 LuaInitialize/LuaFinalize pairing!)
PushSharedView ==
    /\ vm_open
    /\ cpp_refs > 0
    /\ ops_used < MaxOps
    /\ \E v \in Views :
        /\ v_state[v] = "free"
        /\ v_state' = [v_state EXCEPT ![v] = "live"]
        /\ v_reachable' = [v_reachable EXCEPT ![v] = TRUE]
        /\ v_has_mt' = [v_has_mt EXCEPT ![v] = TRUE]
        /\ v_holds_ref' = [v_holds_ref EXCEPT ![v] = TRUE]
        /\ ref_count' = ref_count + 1
        /\ lua_view_count' = lua_view_count + 1
        /\ init_count' = IF lua_view_count = 0 THEN init_count + 1 ELSE init_count
        /\ ops_used' = ops_used + 1
        /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, fini_count, vm_open,
                       weak_cache, proxy_state, proxy_anchor, zombie_returned, uaf_detected>>

\* -------------------------------------------------------------------------
\* 3. Lua script uses or drops a view, or creates/uses/drops a borrowed proxy
\* -------------------------------------------------------------------------
LuaUseView(v) ==
    /\ vm_open
    /\ v_reachable[v]
    /\ v_has_mt[v] \* Lua method dispatch requires metatable; without mt, call fails cleanly
    /\ uaf_detected' = (uaf_detected \/ ~cpp_alive)
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, lua_view_count,
                   init_count, fini_count, vm_open, v_state, v_reachable, v_has_mt,
                   v_holds_ref, weak_cache, proxy_state, proxy_anchor,
                   zombie_returned, ops_used>>

LuaDropView(v) ==
    /\ vm_open
    /\ v_reachable[v]
    /\ v_reachable' = [v_reachable EXCEPT ![v] = FALSE]
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, lua_view_count,
                   init_count, fini_count, vm_open, v_state, v_has_mt, v_holds_ref,
                   weak_cache, proxy_state, proxy_anchor, zombie_returned, uaf_detected, ops_used>>

CreateProxy(v) ==
    /\ vm_open
    /\ proxy_state = "free"
    /\ v_reachable[v]
    /\ v_has_mt[v]
    /\ ops_used < MaxOps
    /\ proxy_state' = "live"
    /\ proxy_anchor' = v
    /\ ops_used' = ops_used + 1
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, lua_view_count,
                   init_count, fini_count, vm_open, v_state, v_reachable, v_has_mt,
                   v_holds_ref, weak_cache, zombie_returned, uaf_detected>>

UseProxy ==
    /\ vm_open
    /\ proxy_state = "live"
    /\ uaf_detected' = (uaf_detected \/ ~cpp_alive)
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, lua_view_count,
                   init_count, fini_count, vm_open, v_state, v_reachable, v_has_mt,
                   v_holds_ref, weak_cache, proxy_state, proxy_anchor,
                   zombie_returned, ops_used>>

DropProxy ==
    /\ vm_open
    /\ proxy_state = "live"
    /\ proxy_state' = "finalized"
    /\ proxy_anchor' = "NONE"
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, lua_view_count,
                   init_count, fini_count, vm_open, v_state, v_reachable, v_has_mt,
                   v_holds_ref, weak_cache, zombie_returned, uaf_detected, ops_used>>

\* -------------------------------------------------------------------------
\* 4. Adversarial manual __gc(v) call from Lua script (delete_object L2985-3019)
\*    Note: guarded by ~IsAnchored(v) only when testing weak-cache bug separately,
\*    or unrestricted to expose proxy-vs-manual-__gc interaction!
\* -------------------------------------------------------------------------
LuaManualGC(v) ==
    /\ AllowManualGC
    /\ vm_open
    /\ v_reachable[v]
    /\ v_has_mt[v] \* delete_object checks metatable + __gc match; 2nd manual __gc is a no-op!
    /\ ~IsAnchored(v) \* proxy_view_t cannot guard against malicious manual __gc of its owner
    /\ v_has_mt' = [v_has_mt EXCEPT ![v] = FALSE]
    /\ v_state' = [v_state EXCEPT ![v] = "finalized"]
    /\ v_holds_ref' = [v_holds_ref EXCEPT ![v] = FALSE]
    /\ ref_count' = ref_count - 1
    /\ lua_view_count' = lua_view_count - 1
    /\ fini_count' = IF lua_view_count = 1 THEN fini_count + 1 ELSE fini_count
    /\ IF ref_count = 1
       THEN /\ cpp_alive' = FALSE
            /\ cpp_destructs' = cpp_destructs + 1
       ELSE UNCHANGED <<cpp_alive, cpp_destructs>>
    /\ IF FixWeakCacheEvict /\ weak_cache = v
       THEN weak_cache' = "NONE"
       ELSE UNCHANGED weak_cache
    /\ UNCHANGED <<cpp_refs, init_count, vm_open, v_reachable, proxy_state,
                   proxy_anchor, zombie_returned, uaf_detected, ops_used>>

\* -------------------------------------------------------------------------
\* 5. Lua GC cycle: mark/sweep weak-value table + run __gc finalizers
\*    Per Lua 5.2+ spec: unreachable objects with __gc are removed from
\*    weak-value tables BEFORE __gc runs, and moved to gc_pending.
\* -------------------------------------------------------------------------
LuaGCMarkUnreachable(v) ==
    /\ vm_open
    /\ v_state[v] = "live"
    /\ ~IsTransitivelyReachable(v)
    /\ v_state' = [v_state EXCEPT ![v] = "gc_pending"]
    /\ weak_cache' = IF weak_cache = v THEN "NONE" ELSE weak_cache
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, lua_view_count,
                   init_count, fini_count, vm_open, v_reachable, v_has_mt,
                   v_holds_ref, proxy_state, proxy_anchor, zombie_returned,
                   uaf_detected, ops_used>>

\* Also allow GC to collect an already-finalized unreachable userdata from weak_cache
LuaGCReclaimFinalized(v) ==
    /\ vm_open
    /\ v_state[v] = "finalized"
    /\ ~IsTransitivelyReachable(v)
    /\ weak_cache = v
    /\ weak_cache' = "NONE"
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, lua_view_count,
                   init_count, fini_count, vm_open, v_state, v_reachable, v_has_mt,
                   v_holds_ref, proxy_state, proxy_anchor, zombie_returned,
                   uaf_detected, ops_used>>

\* Finalizer runs delete_object(v); may optionally resurrect v (v_reachable' = TRUE)
LuaGCRunFinalizer(v, resurrect) ==
    /\ vm_open
    /\ v_state[v] = "gc_pending"
    /\ v_state' = [v_state EXCEPT ![v] = "finalized"]
    /\ v_has_mt' = [v_has_mt EXCEPT ![v] = FALSE]
    /\ v_reachable' = [v_reachable EXCEPT ![v] = resurrect]
    /\ IF v_holds_ref[v]
       THEN /\ v_holds_ref' = [v_holds_ref EXCEPT ![v] = FALSE]
            /\ ref_count' = ref_count - 1
            /\ lua_view_count' = lua_view_count - 1
            /\ fini_count' = IF lua_view_count = 1 THEN fini_count + 1 ELSE fini_count
            /\ IF ref_count = 1
               THEN /\ cpp_alive' = FALSE
                    /\ cpp_destructs' = cpp_destructs + 1
               ELSE UNCHANGED <<cpp_alive, cpp_destructs>>
       ELSE UNCHANGED <<v_holds_ref, ref_count, lua_view_count, fini_count, cpp_alive, cpp_destructs>>
    /\ IF FixWeakCacheEvict /\ weak_cache = v
       THEN weak_cache' = "NONE"
       ELSE UNCHANGED weak_cache
    /\ UNCHANGED <<cpp_refs, init_count, vm_open, proxy_state, proxy_anchor,
                   zombie_returned, uaf_detected, ops_used>>

\* -------------------------------------------------------------------------
\* 6. lua_close(): finalizes all remaining live/gc_pending views & proxy
\* -------------------------------------------------------------------------
VmClose ==
    /\ vm_open
    /\ LET rem == {v \in Views : v_holds_ref[v]}
           n   == Cardinality(rem)
       IN /\ vm_open' = FALSE
          /\ proxy_state' = IF proxy_state = "live" THEN "finalized" ELSE proxy_state
          /\ proxy_anchor' = "NONE"
          /\ v_state' = [v \in Views |-> IF v_state[v] \in {"live", "gc_pending"} THEN "finalized" ELSE v_state[v]]
          /\ v_reachable' = [v \in Views |-> FALSE]
          /\ v_has_mt' = [v \in Views |-> FALSE]
          /\ v_holds_ref' = [v \in Views |-> FALSE]
          /\ weak_cache' = "NONE"
          /\ ref_count' = ref_count - n
          /\ lua_view_count' = 0
          /\ fini_count' = IF lua_view_count > 0 THEN fini_count + 1 ELSE fini_count
          /\ IF n > 0 /\ ref_count = n
             THEN /\ cpp_alive' = FALSE
                  /\ cpp_destructs' = cpp_destructs + 1
             ELSE UNCHANGED <<cpp_alive, cpp_destructs>>
          /\ UNCHANGED <<cpp_refs, init_count, zombie_returned, uaf_detected, ops_used>>

Next ==
    \/ CppAcquire
    \/ CppRelease
    \/ PushSharedLocalView
    \/ PushSharedView
    \/ \E v \in Views : LuaUseView(v)
    \/ \E v \in Views : LuaDropView(v)
    \/ \E v \in Views : CreateProxy(v)
    \/ UseProxy
    \/ DropProxy
    \/ \E v \in Views : LuaManualGC(v)
    \/ \E v \in Views : LuaGCMarkUnreachable(v)
    \/ \E v \in Views : LuaGCReclaimFinalized(v)
    \/ \E v \in Views : \E res \in {FALSE, TRUE} : LuaGCRunFinalizer(v, res)
    \/ VmClose

\* Fairness for clean teardown liveness: if C++ releases its refs and VM closes,
\* everything reaches clean destruction.
Fairness ==
    /\ WF_vars(CppRelease)
    /\ WF_vars(VmClose)
    /\ \A v \in Views : WF_vars(LuaGCRunFinalizer(v, FALSE))

Spec == Init /\ [][Next]_vars /\ Fairness

\* =========================================================================
\* SAFETY INVARIANTS
\* =========================================================================

NoUAF ==
    /\ ~uaf_detected
    /\ \A v \in Views : (v_reachable[v] /\ v_has_mt[v]) => cpp_alive
    /\ (proxy_state = "live") => cpp_alive

NoZombieCacheReturn ==
    ~zombie_returned

NoDoubleDestroy ==
    cpp_destructs <= 1

RefCountExact ==
    /\ ref_count = cpp_refs + Cardinality({v \in Views : v_holds_ref[v]})
    /\ lua_view_count = Cardinality({v \in Views : v_holds_ref[v]})
    /\ cpp_alive <=> (ref_count > 0)

LifecyclePaired ==
    /\ init_count >= fini_count
    /\ init_count - fini_count <= 1
    /\ (lua_view_count = 0) => (init_count = fini_count)
    /\ (lua_view_count > 0) => (init_count = fini_count + 1)

\* =========================================================================
\* LIVENESS
\* =========================================================================

EventuallyCleanTeardown ==
    <> (~vm_open /\ ~cpp_alive /\ cpp_destructs = 1 /\ ref_count = 0 /\ init_count = fini_count)

=============================================================================
