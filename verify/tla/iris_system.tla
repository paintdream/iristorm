----------------------------- MODULE iris_system -----------------------------
\* TLA+ formal specification of iris::iris_system_t + iris::iris_entity_allocator_t
\* (src/iris_system.h lines 134-550).
\*
\* Models:
\*   - Entity allocator with free-list ID reuse (FIFO queue_quick_list_t).
\*   - Dense FIFO component pools (entities, compA, compB) with monotonic indices.
\*   - Sorted entity_components map with tombstones (TOMBSTONE = -1).
\*   - insert() (new, replace, tombstone reuse), insert() exception rollback,
\*     remove() (single & sorted pair with swap-with-front + binary search bounds),
\*     compress(), and clear().
\*
\* Set FixInsertRollback = FALSE to reproduce the real exception-rollback bug
\* in iris_system_t::insert() where rollback_guard_t calls .pop() (FIFO front!)
\* instead of popping the just-pushed back slot.

EXTENDS Naturals, Integers, Sequences, FiniteSets, TLC

CONSTANTS
    MaxEntities,       \* Entity IDs in 1..MaxEntities (e.g. 3)
    MaxOps,            \* Operation bound (e.g. 5)
    FixInsertRollback  \* FALSE = pre-fix FIFO pop rollback, TRUE = fixed rollback

Entities == 1..MaxEntities
TOMBSTONE == -1
NONE == 0

VARIABLES
    \* Entity allocator state
    free_list,         \* Sequence of freed entity IDs
    next_new_ent,      \* Next never-allocated entity ID
    live_ids,          \* Set of currently allocated IDs (from allocator)

    \* iris_system_t state
    \* Dense pools represented as [begin_idx, end_idx, data: idx -> val]
    \* where begin_idx increments on pop() (front!) and end_idx increments on push() (back!)
    ent_begin, ent_end, ent_pool,
    a_begin,   a_end,   a_pool,
    b_begin,   b_end,   b_pool,

    \* Sorted sequence of [ent |-> e, slot |-> idx_or_TOMBSTONE]
    ec,

    \* Ground truth: e \in Entities -> [alive |-> BOOL, a |-> Nat, b |-> Nat]
    oracle,
    val_gen,
    ops_done

vars == <<free_list, next_new_ent, live_ids,
          ent_begin, ent_end, ent_pool,
          a_begin, a_end, a_pool,
          b_begin, b_end, b_pool,
          ec, oracle, val_gen, ops_done>>

Init ==
    /\ free_list = <<>>
    /\ next_new_ent = 1
    /\ live_ids = {}
    /\ ent_begin = 0 /\ ent_end = 0 /\ ent_pool = [i \in {} |-> 0]
    /\ a_begin = 0   /\ a_end = 0   /\ a_pool = [i \in {} |-> 0]
    /\ b_begin = 0   /\ b_end = 0   /\ b_pool = [i \in {} |-> 0]
    /\ ec = <<>>
    /\ oracle = [e \in Entities |-> [alive |-> FALSE, a |-> 0, b |-> 0]]
    /\ val_gen = 1
    /\ ops_done = 0

-----------------------------------------------------------------------------
\* Helpers for sorted entity_components (ec)

\* Find 1-based position of entity e in ec[lo..hi], or 0 if not found
RECURSIVE FindInRange(_, _, _, _)
FindInRange(seq, lo, hi, e) ==
    IF lo > hi THEN 0
    ELSE LET mid == (lo + hi) \div 2
         IN IF seq[mid].ent = e THEN mid
            ELSE IF seq[mid].ent < e THEN FindInRange(seq, mid + 1, hi, e)
            ELSE FindInRange(seq, lo, mid - 1, e)

FindEC(seq, e) == FindInRange(seq, 1, Len(seq), e)

\* Insert [ent |-> e, slot |-> s] in sorted position (assumes e not in seq)
RECURSIVE SortedInsert(_, _, _)
SortedInsert(seq, e, s) ==
    IF Len(seq) = 0 THEN <<[ent |-> e, slot |-> s]>>
    ELSE IF e < Head(seq).ent THEN <<[ent |-> e, slot |-> s]>> \o seq
    ELSE <<Head(seq)>> \o SortedInsert(Tail(seq), e, s)

\* Put/update key k -> v in a function map
MapSet(f, k, v) == [x \in DOMAIN f \cup {k} |-> IF x = k THEN v ELSE f[x]]

\* Remove key k from a function map
MapDel(f, k) == [x \in DOMAIN f \ {k} |-> f[x]]

-----------------------------------------------------------------------------
\* Action 1: Allocate an entity ID (reuses free_list front or allocates fresh)
AllocAndInsert ==
    /\ ops_done < MaxOps
    /\ \/ /\ Len(free_list) > 0
          /\ LET e == Head(free_list)
                 pos == FindEC(ec, e)
                 va == val_gen
                 vb == val_gen + 100
             IN /\ free_list' = Tail(free_list)
                /\ UNCHANGED next_new_ent
                /\ live_ids' = live_ids \cup {e}
                /\ IF pos /= 0 /\ ec[pos].slot /= TOMBSTONE THEN
                       \* Replace existing
                       LET idx == ec[pos].slot
                       IN /\ a_pool' = MapSet(a_pool, idx, va)
                          /\ b_pool' = MapSet(b_pool, idx, vb)
                          /\ UNCHANGED <<ent_begin, ent_end, ent_pool, a_begin, a_end, b_begin, b_end, ec>>
                   ELSE
                       \* New slot at ent_end
                       LET idx == ent_end
                       IN /\ ent_pool' = MapSet(ent_pool, idx, e)
                          /\ ent_end' = ent_end + 1
                          /\ a_pool' = MapSet(a_pool, idx, va)
                          /\ a_end' = a_end + 1
                          /\ b_pool' = MapSet(b_pool, idx, vb)
                          /\ b_end' = b_end + 1
                          /\ UNCHANGED <<ent_begin, a_begin, b_begin>>
                          /\ ec' = IF pos /= 0 THEN [ec EXCEPT ![pos].slot = idx]
                                   ELSE SortedInsert(ec, e, idx)
                /\ oracle' = [oracle EXCEPT ![e] = [alive |-> TRUE, a |-> va, b |-> vb]]
                /\ val_gen' = val_gen + 1
                /\ ops_done' = ops_done + 1
       \/ /\ Len(free_list) = 0
          /\ next_new_ent <= MaxEntities
          /\ LET e == next_new_ent
                 pos == FindEC(ec, e)
                 va == val_gen
                 vb == val_gen + 100
                 idx == ent_end
             IN /\ UNCHANGED free_list
                /\ next_new_ent' = next_new_ent + 1
                /\ live_ids' = live_ids \cup {e}
                /\ ent_pool' = MapSet(ent_pool, idx, e)
                /\ ent_end' = ent_end + 1
                /\ a_pool' = MapSet(a_pool, idx, va)
                /\ a_end' = a_end + 1
                /\ b_pool' = MapSet(b_pool, idx, vb)
                /\ b_end' = b_end + 1
                /\ UNCHANGED <<ent_begin, a_begin, b_begin>>
                /\ ec' = IF pos /= 0 THEN [ec EXCEPT ![pos].slot = idx]
                         ELSE SortedInsert(ec, e, idx)
                /\ oracle' = [oracle EXCEPT ![e] = [alive |-> TRUE, a |-> va, b |-> vb]]
                /\ val_gen' = val_gen + 1
                /\ ops_done' = ops_done + 1

\* Action 2: Replace components of an already-live entity
ReplaceExisting ==
    /\ ops_done < MaxOps
    /\ \E e \in live_ids :
         /\ oracle[e].alive
         /\ LET pos == FindEC(ec, e)
                idx == ec[pos].slot
                va == val_gen
                vb == val_gen + 100
            IN /\ a_pool' = MapSet(a_pool, idx, va)
               /\ b_pool' = MapSet(b_pool, idx, vb)
               /\ oracle' = [oracle EXCEPT ![e] = [alive |-> TRUE, a |-> va, b |-> vb]]
               /\ val_gen' = val_gen + 1
               /\ ops_done' = ops_done + 1
               /\ UNCHANGED <<free_list, next_new_ent, live_ids,
                              ent_begin, ent_end, ent_pool, a_begin, a_end, b_begin, b_end, ec>>

\* Action 3: Insert throws mid-way (after compA was pushed, compB constructor throws!)
\* Pre-fix (FixInsertRollback = FALSE):
\*   rollback_guard_t calls std::get<0>(components).pop(), which pops the FRONT
\*   (a_begin++), leaving the newly pushed element at a_end - 1 and destroying an
\*   existing entity's compA!
\* Fixed (FixInsertRollback = TRUE):
\*   either construct-all-before-push (or rollback pops BACK, decrementing a_end).
InsertThrowsMidway ==
    /\ ops_done < MaxOps
    /\ \E e \in Entities :
         /\ ~oracle[e].alive
         /\ IF FixInsertRollback THEN
                \* Fixed: staging / strong rollback leaves all pools untouched
                /\ ops_done' = ops_done + 1
                /\ UNCHANGED <<free_list, next_new_ent, live_ids,
                               ent_begin, ent_end, ent_pool,
                               a_begin, a_end, a_pool,
                               b_begin, b_end, b_pool,
                               ec, oracle, val_gen>>
            ELSE
                \* Pre-fix: compA pushed at a_end, compB throws, rollback calls compA.pop() (FRONT!)
                LET idx == a_end
                    a_after_push == MapSet(a_pool, idx, val_gen)
                    a_after_pop == MapDel(a_after_push, a_begin)
                IN /\ a_pool' = a_after_pop
                   /\ a_begin' = a_begin + 1
                   /\ a_end' = a_end + 1
                   /\ val_gen' = val_gen + 1
                   /\ ops_done' = ops_done + 1
                   /\ UNCHANGED <<free_list, next_new_ent, live_ids,
                                  ent_begin, ent_end, ent_pool,
                                  b_begin, b_end, b_pool,
                                  ec, oracle>>

\* Action 4: Remove a live entity (mirrors swap-with-front + pop-front + binary search bounds)
RemoveOne ==
    /\ ops_done < MaxOps
    /\ ent_begin < ent_end
    /\ \E e \in live_ids :
         /\ oracle[e].alive
         /\ LET top_e == ent_pool[ent_begin]
                ip == FindEC(ec, e)
            IN /\ ip /= 0
               /\ ec[ip].slot /= TOMBSTONE
               /\ IF e /= top_e THEN
                      \* Mirror lines 346-354: search [ip..end] if e < top_e, else [1..ip-1]
                      LET lo == IF e < top_e THEN ip ELSE 1
                          hi == IF e > top_e THEN ip - 1 ELSE Len(ec)
                          it == FindInRange(ec, lo, hi, top_e)
                          idx == ec[ip].slot
                      IN /\ it /= 0
                         /\ ec[it].slot /= TOMBSTONE
                         /\ ec' = [ec EXCEPT ![it].slot = idx, ![ip].slot = TOMBSTONE]
                         /\ ent_pool' = MapDel(MapSet(ent_pool, idx, top_e), ent_begin)
                         /\ a_pool' = MapDel(MapSet(a_pool, idx, a_pool[a_begin]), a_begin)
                         /\ b_pool' = MapDel(MapSet(b_pool, idx, b_pool[b_begin]), b_begin)
                  ELSE
                      /\ ec' = [ec EXCEPT ![ip].slot = TOMBSTONE]
                      /\ ent_pool' = MapDel(ent_pool, ent_begin)
                      /\ a_pool' = MapDel(a_pool, a_begin)
                      /\ b_pool' = MapDel(b_pool, b_begin)
               /\ ent_begin' = ent_begin + 1
               /\ a_begin' = a_begin + 1
               /\ b_begin' = b_begin + 1
               /\ UNCHANGED <<ent_end, a_end, b_end, next_new_ent, val_gen>>
               /\ live_ids' = live_ids \ {e}
               /\ free_list' = Append(free_list, e)
               /\ oracle' = [oracle EXCEPT ![e] = [alive |-> FALSE, a |-> 0, b |-> 0]]
               /\ ops_done' = ops_done + 1

\* Action 5: Compress tombstones out of entity_components
Compress ==
    /\ ops_done < MaxOps
    /\ \E i \in 1..Len(ec) : ec[i].slot = TOMBSTONE
    /\ ec' = SelectSeq(ec, LAMBDA x : x.slot /= TOMBSTONE)
    /\ ops_done' = ops_done + 1
    /\ UNCHANGED <<free_list, next_new_ent, live_ids,
                   ent_begin, ent_end, ent_pool,
                   a_begin, a_end, a_pool,
                   b_begin, b_end, b_pool,
                   oracle, val_gen>>

\* Action 6: Clear entire system
Clear ==
    /\ ops_done < MaxOps
    /\ Len(ec) > 0
    /\ ent_begin' = 0 /\ ent_end' = 0 /\ ent_pool' = [i \in {} |-> 0]
    /\ a_begin' = 0   /\ a_end' = 0   /\ a_pool' = [i \in {} |-> 0]
    /\ b_begin' = 0   /\ b_end' = 0   /\ b_pool' = [i \in {} |-> 0]
    /\ ec' = <<>>
    /\ oracle' = [e \in Entities |-> [alive |-> FALSE, a |-> 0, b |-> 0]]
    /\ live_ids' = {}
    /\ free_list' = <<>>
    /\ next_new_ent' = 1
    /\ ops_done' = ops_done + 1
    /\ UNCHANGED val_gen

Done ==
    /\ ops_done = MaxOps
    /\ UNCHANGED vars

Next ==
    \/ AllocAndInsert
    \/ ReplaceExisting
    \/ InsertThrowsMidway
    \/ RemoveOne
    \/ Compress
    \/ Clear
    \/ Done

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
\* Safety Invariants

\* 1. All dense pools remain strictly synchronized in index range
PoolsInSync ==
    /\ ent_begin = a_begin /\ a_begin = b_begin
    /\ ent_end = a_end /\ a_end = b_end
    /\ ent_begin <= ent_end
    /\ DOMAIN ent_pool = ent_begin..(ent_end - 1)
    /\ DOMAIN a_pool = a_begin..(a_end - 1)
    /\ DOMAIN b_pool = b_begin..(b_end - 1)

\* 2. entity_components is strictly sorted with unique keys (no duplicate entries on reuse!)
ECStrictlySorted ==
    \A i \in 1..(Len(ec) - 1) : ec[i].ent < ec[i + 1].ent

\* 3. Exact bijection between oracle, entity_components, and dense pools
OracleMatchesSystem ==
    /\ (ent_end - ent_begin) = Cardinality({ e \in Entities : oracle[e].alive })
    /\ \A e \in Entities :
         LET pos == FindEC(ec, e)
         IN IF oracle[e].alive THEN
                /\ pos /= 0
                /\ ec[pos].slot /= TOMBSTONE
                /\ ec[pos].slot \in ent_begin..(ent_end - 1)
                /\ ent_pool[ec[pos].slot] = e
                /\ a_pool[ec[pos].slot] = oracle[e].a
                /\ b_pool[ec[pos].slot] = oracle[e].b
            ELSE
                (pos = 0 \/ ec[pos].slot = TOMBSTONE)
    /\ \A slot \in ent_begin..(ent_end - 1) :
         LET e == ent_pool[slot]
             pos == FindEC(ec, e)
         IN /\ e \in Entities
            /\ oracle[e].alive
            /\ pos /= 0
            /\ ec[pos].slot = slot

=============================================================================
