------------------------ MODULE iris_quickjs_object -------------------------
\* Formal TLA+ specification of iris_quickjs_t's dual-host QuickJS <-> C++
\* object lifetime model (src/iris_quickjs.h):
\*   - shared_object_t / shared_ref_t (atomic ref_count across C++ & JS views)
\*   - shared_local_object_t (weak JSObject* cache in shared_ptr<local_cache_t>)
\*   - Deterministic refcount finalization (refcount 1->0 immediately runs finalizer)
\*   - Cycle-GC teardown where registry_finalizer and object_finalizer may run in
\*     EITHER order (registry_finalizer marks local_cache->alive = FALSE & clears it)
\*   - proxy_view_t anchoring its parent JS view via strong JSValue + gc_mark

EXTENDS Naturals, FiniteSets, TLC

CONSTANTS
    Views,       \* e.g. {"v1", "v2"}
    MaxCppRefs,  \* e.g. 2
    MaxOps       \* bound on allocations/acquires for finite state space

VARIABLES
    \* C++ shared_object_t state
    cpp_alive,
    cpp_destructs,
    cpp_refs,
    ref_count,

    \* QuickJS VM & registry_t::local_cache state
    vm_open,
    registry_alive,   \* BOOLEAN: local_cache->alive (cleared by registry_finalizer)
    weak_cache,       \* "NONE" \cup Views (local_cache->views[obj])

    \* JS view objects (deterministic JS refcounting)
    v_state,          \* [Views -> {"free", "live", "finalized"}]
    v_js_rc,          \* [Views -> Nat] JS-side reference count (script + proxy anchor)
    v_holds_cpp_ref,  \* [Views -> BOOLEAN]

    \* Borrowed proxy_view_t holding strong JSValue reference to owner view
    proxy_state,      \* "free" | "live" | "finalized"
    proxy_anchor,     \* "NONE" \cup Views

    \* Fault latches
    zombie_returned,
    uaf_detected,
    cache_uaf,
    ops_used

vars == <<cpp_alive, cpp_destructs, cpp_refs, ref_count, vm_open, registry_alive,
          weak_cache, v_state, v_js_rc, v_holds_cpp_ref, proxy_state, proxy_anchor,
          zombie_returned, uaf_detected, cache_uaf, ops_used>>

Init ==
    /\ cpp_alive = TRUE
    /\ cpp_destructs = 0
    /\ cpp_refs = 1
    /\ ref_count = 1
    /\ vm_open = TRUE
    /\ registry_alive = TRUE
    /\ weak_cache = "NONE"
    /\ v_state = [v \in Views |-> "free"]
    /\ v_js_rc = [v \in Views |-> 0]
    /\ v_holds_cpp_ref = [v \in Views |-> FALSE]
    /\ proxy_state = "free"
    /\ proxy_anchor = "NONE"
    /\ zombie_returned = FALSE
    /\ uaf_detected = FALSE
    /\ cache_uaf = FALSE
    /\ ops_used = 0

\* 1. C++ shared_ref_t acquire / release
CppAcquire ==
    /\ cpp_refs > 0
    /\ cpp_refs < MaxCppRefs
    /\ ops_used < MaxOps
    /\ cpp_refs' = cpp_refs + 1
    /\ ref_count' = ref_count + 1
    /\ ops_used' = ops_used + 1
    /\ UNCHANGED <<cpp_alive, cpp_destructs, vm_open, registry_alive, weak_cache,
                   v_state, v_js_rc, v_holds_cpp_ref, proxy_state, proxy_anchor,
                   zombie_returned, uaf_detected, cache_uaf>>

CppRelease ==
    /\ cpp_refs > 0
    /\ cpp_refs' = cpp_refs - 1
    /\ ref_count' = ref_count - 1
    /\ IF ref_count = 1
       THEN /\ cpp_alive' = FALSE
            /\ cpp_destructs' = cpp_destructs + 1
       ELSE UNCHANGED <<cpp_alive, cpp_destructs>>
    /\ UNCHANGED <<vm_open, registry_alive, weak_cache, v_state, v_js_rc,
                   v_holds_cpp_ref, proxy_state, proxy_anchor, zombie_returned,
                   uaf_detected, cache_uaf, ops_used>>

\* 2. shared_local_object_t::js_from_cpp (returns cached live JSObject or creates new view)
PushSharedLocalView ==
    /\ vm_open
    /\ registry_alive
    /\ cpp_refs > 0
    /\ ops_used < MaxOps
    /\ ops_used' = ops_used + 1
    /\ IF weak_cache # "NONE" /\ v_state[weak_cache] = "live" /\ v_js_rc[weak_cache] > 0
       THEN \* Cache hit (JS_IsLiveObject == true): JS_DupValue increments JS rc
            /\ v_js_rc' = [v_js_rc EXCEPT ![weak_cache] = @ + 1]
            /\ zombie_returned' = (zombie_returned \/ v_state[weak_cache] # "live")
            /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, vm_open,
                           registry_alive, weak_cache, v_state, v_holds_cpp_ref,
                           proxy_state, proxy_anchor, uaf_detected, cache_uaf>>
       ELSE \* Cache miss: allocate new view with JS rc = 1 and C++ ref_count += 1
            \E v \in Views :
                /\ v_state[v] = "free"
                /\ v_state' = [v_state EXCEPT ![v] = "live"]
                /\ v_js_rc' = [v_js_rc EXCEPT ![v] = 1]
                /\ v_holds_cpp_ref' = [v_holds_cpp_ref EXCEPT ![v] = TRUE]
                /\ weak_cache' = v
                /\ ref_count' = ref_count + 1
                /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, vm_open,
                               registry_alive, proxy_state, proxy_anchor,
                               zombie_returned, uaf_detected, cache_uaf>>

\* 3. JS script uses view
JsUseView(v) ==
    /\ vm_open
    /\ v_state[v] = "live"
    /\ v_js_rc[v] > 0
    /\ uaf_detected' = (uaf_detected \/ ~cpp_alive)
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, vm_open,
                   registry_alive, weak_cache, v_state, v_js_rc, v_holds_cpp_ref,
                   proxy_state, proxy_anchor, zombie_returned, cache_uaf, ops_used>>

\* 4. JS script releases one reference to view (deterministic finalizer when rc reaches 0!)
JsReleaseView(v) ==
    /\ vm_open
    /\ v_state[v] = "live"
    /\ v_js_rc[v] > (IF proxy_state = "live" /\ proxy_anchor = v THEN 1 ELSE 0)
    /\ IF v_js_rc[v] = 1
       THEN \* JS rc hits 0 -> deterministic synchronous object_finalizer!
            /\ v_js_rc' = [v_js_rc EXCEPT ![v] = 0]
            /\ v_state' = [v_state EXCEPT ![v] = "finalized"]
            /\ v_holds_cpp_ref' = [v_holds_cpp_ref EXCEPT ![v] = FALSE]
            /\ weak_cache' = IF registry_alive /\ weak_cache = v THEN "NONE" ELSE weak_cache
            /\ ref_count' = ref_count - 1
            /\ IF ref_count = 1
               THEN /\ cpp_alive' = FALSE
                    /\ cpp_destructs' = cpp_destructs + 1
               ELSE UNCHANGED <<cpp_alive, cpp_destructs>>
       ELSE
            /\ v_js_rc' = [v_js_rc EXCEPT ![v] = @ - 1]
            /\ UNCHANGED <<cpp_alive, cpp_destructs, ref_count, weak_cache, v_state, v_holds_cpp_ref>>
    /\ UNCHANGED <<cpp_refs, vm_open, registry_alive, proxy_state, proxy_anchor,
                   zombie_returned, uaf_detected, cache_uaf, ops_used>>

\* 5. Create / use / drop proxy_view_t anchoring owner view (increments owner JS rc)
CreateProxy(v) ==
    /\ vm_open
    /\ proxy_state = "free"
    /\ v_state[v] = "live"
    /\ v_js_rc[v] > 0
    /\ ops_used < MaxOps
    /\ proxy_state' = "live"
    /\ proxy_anchor' = v
    /\ v_js_rc' = [v_js_rc EXCEPT ![v] = @ + 1]
    /\ ops_used' = ops_used + 1
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, vm_open,
                   registry_alive, weak_cache, v_state, v_holds_cpp_ref,
                   zombie_returned, uaf_detected, cache_uaf>>

UseProxy ==
    /\ vm_open
    /\ proxy_state = "live"
    /\ uaf_detected' = (uaf_detected \/ ~cpp_alive)
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, vm_open,
                   registry_alive, weak_cache, v_state, v_js_rc, v_holds_cpp_ref,
                   proxy_state, proxy_anchor, zombie_returned, cache_uaf, ops_used>>

DropProxy ==
    /\ vm_open
    /\ proxy_state = "live"
    /\ LET v == proxy_anchor IN
       /\ proxy_state' = "finalized"
       /\ proxy_anchor' = "NONE"
       /\ IF v_js_rc[v] = 1
          THEN \* Owner was kept alive solely by proxy! Now owner finalizes deterministically!
               /\ v_js_rc' = [v_js_rc EXCEPT ![v] = 0]
               /\ v_state' = [v_state EXCEPT ![v] = "finalized"]
               /\ v_holds_cpp_ref' = [v_holds_cpp_ref EXCEPT ![v] = FALSE]
               /\ weak_cache' = IF registry_alive /\ weak_cache = v THEN "NONE" ELSE weak_cache
               /\ ref_count' = ref_count - 1
               /\ IF ref_count = 1
                  THEN /\ cpp_alive' = FALSE
                       /\ cpp_destructs' = cpp_destructs + 1
                  ELSE UNCHANGED <<cpp_alive, cpp_destructs>>
          ELSE
               /\ v_js_rc' = [v_js_rc EXCEPT ![v] = @ - 1]
               /\ UNCHANGED <<cpp_alive, cpp_destructs, ref_count, weak_cache, v_state, v_holds_cpp_ref>>
    /\ UNCHANGED <<cpp_refs, vm_open, registry_alive, zombie_returned, uaf_detected, cache_uaf, ops_used>>

\* 6. Teardown phase (JS_FreeContext / JS_FreeRuntime):
\*    registry_finalizer and remaining object_finalizers may run in ANY order!
BeginVmClose ==
    /\ vm_open
    /\ vm_open' = FALSE
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, registry_alive,
                   weak_cache, v_state, v_js_rc, v_holds_cpp_ref, proxy_state,
                   proxy_anchor, zombie_returned, uaf_detected, cache_uaf, ops_used>>

\* 6a. registry_finalizer runs (sets local_cache->alive = FALSE, clears views)
TeardownRegistry ==
    /\ ~vm_open
    /\ registry_alive
    /\ registry_alive' = FALSE
    /\ weak_cache' = "NONE"
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, vm_open,
                   v_state, v_js_rc, v_holds_cpp_ref, proxy_state, proxy_anchor,
                   zombie_returned, uaf_detected, cache_uaf, ops_used>>

\* 6b. Teardown proxy during GC shutdown
TeardownProxy ==
    /\ ~vm_open
    /\ proxy_state = "live"
    /\ proxy_state' = "finalized"
    /\ proxy_anchor' = "NONE"
    /\ UNCHANGED <<cpp_alive, cpp_destructs, cpp_refs, ref_count, vm_open,
                   registry_alive, weak_cache, v_state, v_js_rc, v_holds_cpp_ref,
                   zombie_returned, uaf_detected, cache_uaf, ops_used>>

\* 6c. Teardown a remaining live view during GC shutdown (may run BEFORE or AFTER TeardownRegistry!)
TeardownView(v) ==
    /\ ~vm_open
    /\ v_state[v] = "live"
    /\ v_state' = [v_state EXCEPT ![v] = "finalized"]
    /\ v_js_rc' = [v_js_rc EXCEPT ![v] = 0]
    /\ v_holds_cpp_ref' = [v_holds_cpp_ref EXCEPT ![v] = FALSE]
    \* shared_ptr<local_cache_t> keeps cache memory valid; check alive flag before mutating!
    /\ weak_cache' = IF registry_alive /\ weak_cache = v THEN "NONE" ELSE weak_cache
    /\ ref_count' = ref_count - 1
    /\ IF ref_count = 1
       THEN /\ cpp_alive' = FALSE
            /\ cpp_destructs' = cpp_destructs + 1
       ELSE UNCHANGED <<cpp_alive, cpp_destructs>>
    /\ UNCHANGED <<cpp_refs, vm_open, registry_alive, proxy_state, proxy_anchor,
                   zombie_returned, uaf_detected, cache_uaf, ops_used>>

Next ==
    \/ CppAcquire
    \/ CppRelease
    \/ PushSharedLocalView
    \/ \E v \in Views : JsUseView(v)
    \/ \E v \in Views : JsReleaseView(v)
    \/ \E v \in Views : CreateProxy(v)
    \/ UseProxy
    \/ DropProxy
    \/ BeginVmClose
    \/ TeardownRegistry
    \/ TeardownProxy
    \/ \E v \in Views : TeardownView(v)

Spec == Init /\ [][Next]_vars

\* =========================================================================
\* SAFETY INVARIANTS
\* =========================================================================

NoDoubleDestruct ==
    cpp_destructs <= 1

NoUAF ==
    ~uaf_detected /\ ~cache_uaf

NoZombieReturned ==
    ~zombie_returned

RefCountExact ==
    ref_count = cpp_refs + Cardinality({v \in Views : v_holds_cpp_ref[v]})

AliveMatchesRefCount ==
    cpp_alive <=> (ref_count > 0)

CachePointsToLiveWhenActive ==
    (registry_alive /\ weak_cache # "NONE") => (v_state[weak_cache] = "live" /\ v_js_rc[weak_cache] > 0)

=============================================================================
