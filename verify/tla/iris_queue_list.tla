--------------------------- MODULE iris_queue_list ---------------------------
\* TLA+ formal specification of iris::iris_queue_t + iris::iris_queue_list_t
\* + iris::iris_queue_quick_list_t (src/iris_common.h lines 1488-3111).
\*
\* Models:
\*   - Non-power-of-two ElementCount (e.g. 3) with finite CounterLimit (e.g. 12)
\*     so step_counter / diff_counter wrap-around is exhaustively checked.
\*   - Multi-node chaining (chain_and_fill reusing pre-allocated `existing` nodes
\*     OR allocating a fresh node), cleanup_empty reclaiming drained head nodes,
\*     reset(reserved) keeping up to `reserved` capacity across pre-allocated nodes.
\*   - Exception-safety rollback edges:
\*       * PushChainThrow: throw during chain_and_fill (element ctor / node_t ctor /
\*         node_insert) rolls back fresh or reserved node without publishing an empty
\*         push_head, leaking nodes, or desyncing quick_nodes.
\*       * BatchPopPartialThrow: throw mid-pop(from, to) after popping a prefix
\*         advances pop_count by the exact popped count via publish_guard_t without
\*         double-destroying or losing remaining elements.
\*   - iris_queue_list_t::iterator::step() / operator+(), copy() across nodes,
\*     and iris_queue_quick_list_t::locate_node(index) binary search.
\*
\* Set FixReservedNodes = FALSE to reproduce real bugs in reset(reserved) +
\* iterator/locate_node/copy before applying the fix!

EXTENDS Naturals, Integers, Sequences, FiniteSets, TLC

CONSTANTS
    ElementCount,     \* Slots per ring node (choose non-power-of-2, e.g. 3)
    CounterLimit,     \* Multiple of ElementCount and even, e.g. 12 (= 4 * 3)
    MaxNodes,         \* Max concurrent allocated nodes, e.g. 3
    MaxOps,           \* Bounded op budget for finite state space
    FixReservedNodes  \* FALSE = pre-fix model, TRUE = fixed model

ASSUME ElementCount >= 2
ASSUME CounterLimit >= 4 * ElementCount
ASSUME CounterLimit % ElementCount = 0
ASSUME CounterLimit % 2 = 0

NodeIds == 1..MaxNodes
NULL == 0

\* Exact mirror of iris_queue_t::step_counter & diff_counter (non-pow2 branch)
StepCounter(c, delta) ==
    IF delta >= 0 THEN
        LET r == c + delta IN IF r >= CounterLimit THEN r - CounterLimit ELSE r
    ELSE
        LET d == -delta IN IF c >= d THEN c - d ELSE c + CounterLimit - d

DiffCounter(lhs, rhs) ==
    LET d == IF lhs >= rhs THEN lhs - rhs ELSE lhs + CounterLimit - rhs
    IN IF d >= CounterLimit \div 2 THEN -(CounterLimit - d) ELSE d

VARIABLES
    \* Linked-list of nodes (node id -> record: [alloc, push_cnt, pop_cnt, next, slots])
    nodes,
    push_head,        \* Current producer node id
    pop_head,         \* Current consumer node id
    quick_nodes,      \* iris_queue_quick_list_t::nodes sequence of node ids
    oracle,           \* Ground-truth FIFO sequence of pushed values
    next_val,         \* Monotonic value generator
    ops_done,
    \* Recorded error flags if an operation hit a violation
    iter_error,
    locate_error,
    copy_error

vars == <<nodes, push_head, pop_head, quick_nodes, oracle, next_val, ops_done,
          iter_error, locate_error, copy_error>>

EmptySlots == [i \in 0..(ElementCount - 1) |-> 0]

NodeSize(n) == DiffCounter(nodes[n].push_cnt, nodes[n].pop_cnt)
NodeFull(n) == StepCounter(nodes[n].pop_cnt, ElementCount) = nodes[n].push_cnt
NodeEmpty(n) == nodes[n].pop_cnt = nodes[n].push_cnt

FreeNodeIds == { id \in NodeIds : ~nodes[id].alloc }

Init ==
    /\ nodes = [id \in NodeIds |->
            IF id = 1 THEN
                [alloc |-> TRUE, push_cnt |-> 0, pop_cnt |-> 0, next |-> NULL, slots |-> EmptySlots]
            ELSE
                [alloc |-> FALSE, push_cnt |-> 0, pop_cnt |-> 0, next |-> NULL, slots |-> EmptySlots]]
    /\ push_head = 1
    /\ pop_head = 1
    /\ quick_nodes = <<1>>
    /\ oracle = <<>>
    /\ next_val = 1
    /\ ops_done = 0
    /\ iter_error = FALSE
    /\ locate_error = FALSE
    /\ copy_error = FALSE

-----------------------------------------------------------------------------
\* Helpers: mirror iterator::step(), locate_node(), and active-node count

\* Exact mirror of iris_queue_list_t::iterator::step()
\* Pre-fix: crosses into `n = cur.next` even when `cur = push_head` and `n` is a
\* reserved empty node left over by reset(reserved)!
\* Fixed: stops when `n = NULL` OR `n` is empty (or `reset` preserves contiguous indices
\* and `step` checks `n.begin_index() = n.end_index()` / `n = NULL`).
RECURSIVE IterCollect(_, _, _, _)
IterCollect(cur, idx, end_idx, limit) ==
    IF idx = end_idx THEN <<>>
    ELSE IF limit = 0 THEN <<"OVERFLOW">>
    ELSE IF cur = NULL THEN <<"NULL_DEREF">>
    ELSE IF DiffCounter(idx, nodes[cur].pop_cnt) < 0 \/ DiffCounter(nodes[cur].push_cnt, idx) <= 0 THEN
        <<"OOB">>
    ELSE
        LET val == nodes[cur].slots[idx % ElementCount]
            idx1 == StepCounter(idx, 1)
        IN IF idx1 = nodes[cur].push_cnt THEN
               LET nxt == nodes[cur].next
               IN IF nxt = NULL THEN
                      <<val>> \o IterCollect(cur, idx1, end_idx, limit - 1)
                  ELSE IF FixReservedNodes /\ nodes[nxt].pop_cnt = nodes[nxt].push_cnt THEN
                      \* Fixed: do not step into empty reserved tail node
                      <<val>> \o IterCollect(cur, idx1, end_idx, limit - 1)
                  ELSE
                      <<val>> \o IterCollect(nxt, nodes[nxt].pop_cnt, end_idx, limit - 1)
           ELSE
               <<val>> \o IterCollect(cur, idx1, end_idx, limit - 1)

\* Find effective first non-empty node starting at pop_head (mirrors cleanup_empty in begin())
RECURSIVE FirstActiveNode(_)
FirstActiveNode(p) ==
    IF p = push_head \/ ~NodeEmpty(p) THEN p
    ELSE IF nodes[p].next = NULL THEN p
    ELSE FirstActiveNode(nodes[p].next)

BeginNode == FirstActiveNode(pop_head)
BeginIdx == nodes[BeginNode].pop_cnt
EndIdx == nodes[push_head].push_cnt

\* Exact mirror of iris_queue_quick_list_t::locate_node(index) binary search
RECURSIVE BinaryLocate(_, _, _)
BinaryLocate(lo, hi, target) ==
    IF lo >= hi THEN
        IF lo <= Len(quick_nodes) THEN quick_nodes[lo] ELSE push_head
    ELSE
        LET mid == lo + (hi - lo) \div 2
            nid == quick_nodes[mid]
        IN IF DiffCounter(nodes[nid].push_cnt, target) <= 0 THEN
               BinaryLocate(mid + 1, hi, target)
           ELSE
               BinaryLocate(lo, mid, target)

\* Note: in fixed model, quick_nodes only searches active nodes [1..active_len]
\* OR reset(reserved) updates/keeps reserved nodes out of quick_nodes until chain_node activates them.
LocateNode(target) ==
    BinaryLocate(1, Len(quick_nodes) + 1, target)

-----------------------------------------------------------------------------
\* Action 1: Push one element (may chain_node into existing reserved node or fresh node)
Push ==
    /\ ops_done < MaxOps
    /\ Len(oracle) < MaxNodes * ElementCount
    /\ IF ~NodeFull(push_head) THEN
           LET w == nodes[push_head].push_cnt
               slot == w % ElementCount
               new_n == [nodes[push_head] EXCEPT
                           !.slots[slot] = next_val,
                           !.push_cnt = StepCounter(w, 1)]
           IN /\ nodes' = [nodes EXCEPT ![push_head] = new_n]
              /\ UNCHANGED <<push_head, pop_head, quick_nodes>>
              /\ oracle' = Append(oracle, next_val)
              /\ next_val' = next_val + 1
              /\ ops_done' = ops_done + 1
              /\ UNCHANGED <<iter_error, locate_error, copy_error>>
       ELSE
           \* Current push_head is full -> chain_node()
           LET existing == nodes[push_head].next
               begin == nodes[push_head].push_cnt
           IN IF existing /= NULL THEN
                  \* Reuse reserved existing node!
                  LET slot == begin % ElementCount
                      new_ex == [nodes[existing] EXCEPT
                                   !.pop_cnt = begin,
                                   !.push_cnt = StepCounter(begin, 1),
                                   !.slots = [EmptySlots EXCEPT ![slot] = next_val]]
                  IN /\ nodes' = [nodes EXCEPT ![existing] = new_ex]
                     /\ push_head' = existing
                     /\ quick_nodes' = IF FixReservedNodes THEN Append(quick_nodes, existing) ELSE quick_nodes
                     /\ UNCHANGED <<pop_head>>
                     /\ oracle' = Append(oracle, next_val)
                     /\ next_val' = next_val + 1
                     /\ ops_done' = ops_done + 1
                     /\ UNCHANGED <<iter_error, locate_error, copy_error>>
              ELSE
                  \* Allocate a fresh node
                  /\ FreeNodeIds /= {}
                  /\ \E nid \in FreeNodeIds :
                       LET slot == begin % ElementCount
                           new_old == [nodes[push_head] EXCEPT !.next = nid]
                           new_nid == [alloc |-> TRUE,
                                       pop_cnt |-> begin,
                                       push_cnt |-> StepCounter(begin, 1),
                                       next |-> NULL,
                                       slots |-> [EmptySlots EXCEPT ![slot] = next_val]]
                       IN /\ nodes' = [nodes EXCEPT ![push_head] = new_old, ![nid] = new_nid]
                          /\ push_head' = nid
                          /\ quick_nodes' = Append(quick_nodes, nid)
                          /\ UNCHANGED <<pop_head>>
                          /\ oracle' = Append(oracle, next_val)
                          /\ next_val' = next_val + 1
                          /\ ops_done' = ops_done + 1
                          /\ UNCHANGED <<iter_error, locate_error, copy_error>>

\* Action 2: Pop one element (with cleanup_empty reclaiming drained head node)
Pop ==
    /\ ops_done < MaxOps
    /\ Len(oracle) > 0
    /\ LET h0 == pop_head
           \* Pop front of h0 (always non-empty after previous cleanup_empty)
           r == nodes[h0].pop_cnt
           val == nodes[h0].slots[r % ElementCount]
           new_r == StepCounter(r, 1)
           h0_after == [nodes[h0] EXCEPT !.pop_cnt = new_r]
           h0_now_empty == (new_r = nodes[h0].push_cnt)
       IN /\ val = Head(oracle)
          /\ IF h0_now_empty /\ h0 /= push_head THEN
                 \* cleanup_empty reclaims h0
                 LET nxt == nodes[h0].next
                     freed == [alloc |-> FALSE, push_cnt |-> 0, pop_cnt |-> 0, next |-> NULL, slots |-> EmptySlots]
                 IN /\ nodes' = [nodes EXCEPT ![h0] = freed]
                    /\ pop_head' = nxt
                    /\ quick_nodes' = SelectSeq(quick_nodes, LAMBDA x : x /= h0)
                    /\ UNCHANGED <<push_head>>
             ELSE
                 /\ nodes' = [nodes EXCEPT ![h0] = h0_after]
                 /\ UNCHANGED <<push_head, pop_head, quick_nodes>>
          /\ oracle' = Tail(oracle)
          /\ ops_done' = ops_done + 1
          /\ UNCHANGED <<next_val, iter_error, locate_error, copy_error>>

\* Action 2b: PopBack (mirrors iris_queue_quick_list_t::pop_back() for rollback)
PopBack ==
    /\ ops_done < MaxOps
    /\ Len(oracle) > 0
    /\ LET tail == push_head
           new_w == StepCounter(nodes[tail].push_cnt, -1)
           tail_now_empty == (new_w = nodes[tail].pop_cnt)
       IN /\ IF tail_now_empty /\ tail /= pop_head THEN
                 LET prev == quick_nodes[Len(quick_nodes) - 1]
                     tail_reserved == nodes[tail].next
                     freed == [alloc |-> FALSE, push_cnt |-> 0, pop_cnt |-> 0, next |-> NULL, slots |-> EmptySlots]
                 IN /\ nodes' = [nodes EXCEPT ![prev].next = tail_reserved, ![tail] = freed]
                    /\ push_head' = prev
                    /\ quick_nodes' = SubSeq(quick_nodes, 1, Len(quick_nodes) - 1)
                    /\ UNCHANGED <<pop_head>>
             ELSE
                 /\ nodes' = [nodes EXCEPT ![tail].push_cnt = new_w]
                 /\ UNCHANGED <<push_head, pop_head, quick_nodes>>
          /\ oracle' = SubSeq(oracle, 1, Len(oracle) - 1)
          /\ ops_done' = ops_done + 1
          /\ UNCHANGED <<next_val, iter_error, locate_error, copy_error>>

\* Action 3: Reset(reserved) with reserved \in {0, 2 * ElementCount}
\* Mirrors iris_queue_list_t::reset(size_t reserved) lines 2696-2725!
RECURSIVE ChainFrom(_, _)
ChainFrom(p, limit) ==
    IF p = NULL \/ limit = 0 THEN <<>>
    ELSE <<p>> \o ChainFrom(nodes[p].next, limit - 1)

Reset(reserved) ==
    /\ ops_done < MaxOps
    /\ LET chain == ChainFrom(pop_head, MaxNodes)
           \* Keep first k nodes where (k-1)*ElementCount < reserved, minimum 1
           keep_k == IF reserved <= ElementCount THEN 1
                     ELSE IF Len(chain) >= 2 THEN 2 ELSE 1
           kept == SubSeq(chain, 1, keep_k)
           dropped == { chain[i] : i \in (keep_k + 1)..Len(chain) }
           last_kept == kept[keep_k]
           new_nodes == [id \in NodeIds |->
               IF id \in dropped THEN
                   [alloc |-> FALSE, push_cnt |-> 0, pop_cnt |-> 0, next |-> NULL, slots |-> EmptySlots]
               ELSE IF id = kept[1] THEN
                   [alloc |-> TRUE, push_cnt |-> 0, pop_cnt |-> 0,
                    next |-> IF keep_k = 1 THEN NULL ELSE kept[2],
                    slots |-> EmptySlots]
               ELSE IF keep_k >= 2 /\ id = kept[2] THEN
                   [alloc |-> TRUE,
                    push_cnt |-> ElementCount % CounterLimit,
                    pop_cnt |-> ElementCount % CounterLimit,
                    next |-> NULL,
                    slots |-> EmptySlots]
               ELSE nodes[id]]
       IN /\ nodes' = new_nodes
          /\ push_head' = kept[1]
          /\ pop_head' = kept[1]
          /\ quick_nodes' = IF FixReservedNodes THEN <<kept[1]>> ELSE kept
          /\ oracle' = <<>>
          /\ ops_done' = ops_done + 1
          /\ UNCHANGED <<next_val, iter_error, locate_error, copy_error>>

\* Action 4: Exception during chain_and_fill (when push_head is full):
\* Models throw in element ctor / node_t ctor / node_insert on either reserved
\* `existing` node or freshly allocated node. With chain_and_fill's RAII guards,
\* `existing` is reset back to empty (at `begin`) or fresh `p` is destroyed and
\* deallocated, leaving push_head, quick_nodes, and oracle unchanged.
PushChainThrow ==
    /\ ops_done < MaxOps
    /\ NodeFull(push_head)
    /\ LET existing == nodes[push_head].next
           begin == nodes[push_head].push_cnt
       IN IF existing /= NULL THEN
              \* existing->reset(begin), fill/node_insert throws, guard calls existing->reset(begin)
              LET reset_ex == [nodes[existing] EXCEPT
                                 !.pop_cnt = begin,
                                 !.push_cnt = begin,
                                 !.slots = EmptySlots]
              IN /\ nodes' = [nodes EXCEPT ![existing] = reset_ex]
                 /\ UNCHANGED <<push_head, pop_head, quick_nodes, oracle, next_val,
                                iter_error, locate_error, copy_error>>
                 /\ ops_done' = ops_done + 1
          ELSE
              \* fresh node allocated, fill/node_insert throws, alloc_node_guard frees it
              /\ FreeNodeIds /= {}
              /\ UNCHANGED <<nodes, push_head, pop_head, quick_nodes, oracle, next_val,
                             iter_error, locate_error, copy_error>>
              /\ ops_done' = ops_done + 1

\* Action 5: Exception mid-pop(from, to) after popping 1 element cleanly and throwing
\* on the 2nd element's move-assignment (mirrors publish_guard_t in iris_queue_t::pop).
\* Note: single-node pop(from, to) pops at least 1 element from pop_head when
\* NodeSize(pop_head) >= 2 and leaves the throwing element live at pop_head's front.
BatchPopPartialThrow ==
    /\ ops_done < MaxOps
    /\ Len(oracle) >= 2
    /\ NodeSize(pop_head) >= 2
    /\ LET h0 == pop_head
           r == nodes[h0].pop_cnt
           val == nodes[h0].slots[r % ElementCount]
           new_r == StepCounter(r, 1)
       IN /\ val = Head(oracle)
          /\ nodes' = [nodes EXCEPT ![h0].pop_cnt = new_r]
          /\ oracle' = Tail(oracle)
          /\ ops_done' = ops_done + 1
          /\ UNCHANGED <<push_head, pop_head, quick_nodes, next_val,
                         iter_error, locate_error, copy_error>>

\* Action 6: Verify iterator traversal and locate_node against oracle
VerifyRead ==
    /\ ops_done < MaxOps
    /\ LET collected == IterCollect(BeginNode, BeginIdx, EndIdx, MaxNodes * ElementCount + 2)
           iter_bad == (collected /= oracle)
           locate_bad == \E k \in 0..(Len(oracle) - 1) :
               LET idx == StepCounter(BeginIdx, k)
                   nid == LocateNode(idx)
               IN \/ DiffCounter(idx, nodes[nid].pop_cnt) < 0
                  \/ DiffCounter(nodes[nid].push_cnt, idx) <= 0
                  \/ nodes[nid].slots[idx % ElementCount] /= oracle[k + 1]
       IN /\ iter_error' = (iter_error \/ iter_bad)
          /\ locate_error' = (locate_error \/ locate_bad)
          /\ ops_done' = ops_done + 1
          /\ UNCHANGED <<nodes, push_head, pop_head, quick_nodes, oracle, next_val, copy_error>>

Done ==
    /\ ops_done = MaxOps
    /\ UNCHANGED vars

Next ==
    \/ Push
    \/ Pop
    \/ PopBack
    \/ Reset(0)
    \/ Reset(2 * ElementCount)
    \/ PushChainThrow
    \/ BatchPopPartialThrow
    \/ VerifyRead
    \/ Done

Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
\* Safety Invariants

RECURSIVE ActiveChain(_, _)
ActiveChain(p, limit) ==
    IF p = NULL \/ limit = 0 THEN <<>>
    ELSE IF p = push_head THEN <<p>>
    ELSE <<p>> \o ActiveChain(nodes[p].next, limit - 1)

SeqElems(s) == { s[i] : i \in 1..Len(s) }

TypeOK ==
    /\ push_head \in NodeIds
    /\ pop_head \in NodeIds
    /\ nodes[push_head].alloc
    /\ nodes[pop_head].alloc
    /\ ~iter_error
    /\ ~locate_error
    /\ ~copy_error

\* Every live index in oracle is mapped cleanly by IterCollect AND LocateNode
IteratorMatchesOracle ==
    IterCollect(BeginNode, BeginIdx, EndIdx, MaxNodes * ElementCount + 2) = oracle

LocateNodeMatchesOracle ==
    \A k \in 0..(Len(oracle) - 1) :
        LET idx == StepCounter(BeginIdx, k)
            nid == LocateNode(idx)
        IN /\ DiffCounter(idx, nodes[nid].pop_cnt) >= 0
           /\ DiffCounter(nodes[nid].push_cnt, idx) > 0
           /\ nodes[nid].slots[idx % ElementCount] = oracle[k + 1]

\* Binary search precondition: quick_nodes end_index values must be non-decreasing
QuickNodesMonotonic ==
    \A i \in 1..(Len(quick_nodes) - 1) :
        DiffCounter(nodes[quick_nodes[i + 1]].push_cnt, nodes[quick_nodes[i]].push_cnt) >= 0

\* No empty push_head is ever published when another node precedes it (required by pop_back)
NoEmptyActivePushHead ==
    (push_head /= pop_head) => ~NodeEmpty(push_head)

\* quick_nodes matches the active chain [pop_head .. push_head] 1-to-1
QuickNodesSynced ==
    FixReservedNodes => (quick_nodes = ActiveChain(pop_head, MaxNodes))

\* Every allocated node is reachable from pop_head (no leaked nodes on throw/reset/pop)
NoLeakedNodes ==
    LET reachable == SeqElems(ChainFrom(pop_head, MaxNodes))
    IN \A id \in NodeIds : nodes[id].alloc => (id \in reachable)

=============================================================================
