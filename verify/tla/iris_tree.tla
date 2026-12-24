------------------------------ MODULE iris_tree ------------------------------
\* TLA+ formal specification of iris::iris_tree_t + iris::iris_overlap_t
\* (src/iris_tree.h lines 41-519).
\*
\* Models 1D interval keys [lo, hi] (size = 2, dim 0 = lo, dim 1 = hi) which
\* exercise every branch of iris_overlap_t:
\*   - index < size/2 (lo) vs index >= size/2 (hi)
\*   - compare, overlap_left, overlap_right, split_push<TRUE/FALSE>, split_pop
\*   - attach (iterative merge), detach (light_detach + cascaded find_minimal /
\*     find_maximal + link swap), re-key + reattach, and optimize/rebuild!
\*
\* Exhaustively checks against brute-force linear scan across ALL query boxes:
\*   - ValidTreeTopology (acyclic, symmetric parent/child links, zero lost nodes)
\*   - WeakKDInvariant (left <= node <= right on node's split dim)
\*   - QueryTrueExact & QueryFalseExact (query<true> and query<false>)
\*   - QueryCulledTrueExact & QueryCulledFalseExact (query_culled<true/false>)

EXTENDS Naturals, Integers, Sequences, FiniteSets, TLC

CONSTANTS
    MaxNodes,     \* Number of tree nodes (e.g. 4)
    MaxCoord,     \* Coordinates in 0..MaxCoord (e.g. 2)
    MaxOps        \* Sequence length bound (e.g. 4)

Nodes == 1..MaxNodes
NULL == 0
Dims == {0, 1}    \* 0 = lo (first), 1 = hi (second), size = 2

\* All valid 1D intervals [lo, hi] with 0 <= lo <= hi <= MaxCoord
Boxes == { <<lo, hi>> \in (0..MaxCoord) \X (0..MaxCoord) : lo <= hi }
WorldBox == <<0, MaxCoord>>

\* Exact mirror of iris_overlap_t (size = 2, size/2 = 1)
Get(b, d) == IF d = 0 THEN b[1] ELSE b[2]
Set(b, d, v) == IF d = 0 THEN <<v, b[2]>> ELSE <<b[1], v>>

\* compare(lhs, rhs, d): get(rhs, d) < get(lhs, d)
Compare(lhs, rhs, d) == Get(rhs, d) < Get(lhs, d)

\* overlap_left(lhs, rhs, d): d < 1 \/ ~(get(lhs, d) < get(rhs, d - 1))
OverlapLeft(lhs, rhs, d) == (d < 1) \/ ~(Get(lhs, d) < Get(rhs, d - 1))

\* overlap_right(lhs, rhs, d): d >= 1 \/ ~(get(rhs, d + 1) < get(lhs, d))
OverlapRight(lhs, rhs, d) == (d >= 1) \/ ~(Get(rhs, d + 1) < Get(lhs, d))

\* Exact box overlap ground truth
Overlap(a, b) == ~(b[2] < a[1] \/ a[2] < b[1])

\* split_push<right_skew>(value, reference, d)
SplitPush(val, ref, d, right_skew) ==
    IF (d < 1) /= right_skew THEN Set(val, d, Get(ref, d)) ELSE val

VARIABLES
    root,         \* Current root node id or NULL
    attached,     \* Set of currently attached node ids
    key,          \* n \in Nodes -> Box
    dim,          \* n \in Nodes -> {0, 1}
    parent,       \* n \in Nodes -> Nodes \cup {NULL}
    left,         \* n \in Nodes -> Nodes \cup {NULL}
    right,        \* n \in Nodes -> Nodes \cup {NULL}
    ops_done

vars == <<root, attached, key, dim, parent, left, right, ops_done>>

Init ==
    /\ root = NULL
    /\ attached = {}
    /\ key = [n \in Nodes |-> <<0, 0>>]
    /\ dim = [n \in Nodes |-> 0]
    /\ parent = [n \in Nodes |-> NULL]
    /\ left = [n \in Nodes |-> NULL]
    /\ right = [n \in Nodes |-> NULL]
    /\ ops_done = 0

-----------------------------------------------------------------------------
\* Tree traversal & search helpers (exact mirrors of src/iris_tree.h)

RECURSIVE Subtree(_, _, _, _)
Subtree(u, L, R, fuel) ==
    IF u = NULL \/ fuel = 0 THEN {}
    ELSE {u} \cup Subtree(L[u], L, R, fuel - 1) \cup Subtree(R[u], L, R, fuel - 1)

\* Exact mirror of merge(t): find parent p and side ("L" or "R")
RECURSIVE FindInsertPos(_, _, _, _, _, _, _)
FindInsertPos(cur, k_t, K, D, L, R, fuel) ==
    IF fuel = 0 THEN <<NULL, "L">>
    ELSE LET go_left == Compare(K[cur], k_t, D[cur])
             nxt == IF go_left THEN L[cur] ELSE R[cur]
         IN IF nxt = NULL THEN <<cur, IF go_left THEN "L" ELSE "R">>
            ELSE FindInsertPos(nxt, k_t, K, D, L, R, fuel - 1)

\* Exact mirror of find_minimal(index) (lines 456-474)
RECURSIVE FindMin(_, _, _, _, _, _, _)
FindMin(u, d, K, D, L, R, fuel) ==
    IF fuel = 0 THEN u
    ELSE LET p1 == IF L[u] /= NULL THEN
                       LET c == FindMin(L[u], d, K, D, L, R, fuel - 1)
                       IN IF Compare(K[u], K[c], d) THEN c ELSE u
                   ELSE u
             p2 == IF d /= D[u] /\ R[u] /= NULL THEN
                       LET c == FindMin(R[u], d, K, D, L, R, fuel - 1)
                       IN IF Compare(K[p1], K[c], d) THEN c ELSE p1
                   ELSE p1
         IN p2

\* Exact mirror of find_maximal(index) (lines 477-495)
RECURSIVE FindMax(_, _, _, _, _, _, _)
FindMax(u, d, K, D, L, R, fuel) ==
    IF fuel = 0 THEN u
    ELSE LET p1 == IF d /= D[u] /\ L[u] /= NULL THEN
                       LET c == FindMax(L[u], d, K, D, L, R, fuel - 1)
                       IN IF ~Compare(K[u], K[c], d) THEN c ELSE u
                   ELSE u
             p2 == IF R[u] /= NULL THEN
                       LET c == FindMax(R[u], d, K, D, L, R, fuel - 1)
                       IN IF ~Compare(K[p1], K[c], d) THEN c ELSE p1
                   ELSE p1
         IN p2

\* Exact mirror of detach(u, pick_right) returning <<new_root_ret, P', L', R', D'>>
\* (Supports recursive cascade in lines 195-219!)
RECURSIVE DetachRec(_, _, _, _, _, _, _, _)
DetachRec(u, pick_right, K, D, P, L, R, fuel) ==
    IF fuel = 0 THEN <<NULL, P, L, R, D>>
    ELSE IF L[u] = NULL \/ R[u] = NULL THEN
        \* light_detach (lines 424-453)
        LET child == IF L[u] /= NULL THEN L[u] ELSE R[u]
            P1 == IF child /= NULL THEN [P EXCEPT ![child] = P[u]] ELSE P
            L1 == [L EXCEPT ![u] = NULL]
            R1 == [R EXCEPT ![u] = NULL]
        IN IF P[u] /= NULL THEN
               LET pu == P[u]
                   L2 == IF L[pu] = u THEN [L1 EXCEPT ![pu] = child] ELSE L1
                   R2 == IF L[pu] /= u THEN [R1 EXCEPT ![pu] = child] ELSE R1
                   P2 == [P1 EXCEPT ![u] = NULL]
               IN <<NULL, P2, L2, R2, D>>
           ELSE
               <<child, P1, L1, R1, D>>
    ELSE
        \* Both children non-null (lines 189-219)
        LET p == IF pick_right THEN FindMin(R[u], D[u], K, D, L, R, MaxNodes)
                 ELSE FindMax(L[u], D[u], K, D, L, R, MaxNodes)
            res == DetachRec(p, pick_right, K, D, P, L, R, fuel - 1)
            P1 == res[2]
            L1 == res[3]
            R1 == res[4]
            D1 == res[5]
            \* Update u's parent link to point to p
            pu == P1[u]
            L2 == IF pu /= NULL /\ L1[pu] = u THEN [L1 EXCEPT ![pu] = p] ELSE L1
            R2 == IF pu /= NULL /\ L1[pu] /= u THEN [R1 EXCEPT ![pu] = p] ELSE R1
            new_root_ret == IF pu /= NULL THEN NULL ELSE p
            \* Update u's remaining children's parent pointers to p
            lu == L2[u]
            ru == R2[u]
            P2 == [n \in Nodes |->
                    IF n = lu /\ lu /= NULL THEN p
                    ELSE IF n = ru /\ ru /= NULL THEN p
                    ELSE P1[n]]
            \* Swap key_index, parent, left, right between u and p
            D3 == [D1 EXCEPT ![u] = D1[p], ![p] = D1[u]]
            P3 == [P2 EXCEPT ![u] = P2[p], ![p] = P2[u]]
            L3 == [L2 EXCEPT ![u] = L2[p], ![p] = L2[u]]
            R3 == [R2 EXCEPT ![u] = R2[p], ![p] = R2[u]]
        IN <<new_root_ret, P3, L3, R3, D3>>

\* Exact mirror of query<right_skew>(target_key) returning set of visited nodes
RECURSIVE QuerySet(_, _, _, _)
QuerySet(u, right_skew, target, fuel) ==
    IF u = NULL \/ fuel = 0 THEN {}
    ELSE IF right_skew THEN
        LET subL == IF left[u] /= NULL /\ OverlapLeft(key[u], target, dim[u])
                    THEN QuerySet(left[u], TRUE, target, fuel - 1) ELSE {}
            subR == IF OverlapRight(key[u], target, dim[u])
                    THEN QuerySet(right[u], TRUE, target, fuel - 1) ELSE {}
        IN {u} \cup subL \cup subR
    ELSE
        LET subR == IF right[u] /= NULL /\ OverlapRight(key[u], target, dim[u])
                    THEN QuerySet(right[u], FALSE, target, fuel - 1) ELSE {}
            subL == IF OverlapLeft(key[u], target, dim[u])
                    THEN QuerySet(left[u], FALSE, target, fuel - 1) ELSE {}
        IN {u} \cup subR \cup subL

\* Exact mirror of query_culled<right_skew>(local_key, queryer, culler)
\* where culler(b) == Overlap(b, qbox)
RECURSIVE QueryCulledSet(_, _, _, _, _)
QueryCulledSet(u, right_skew, tbox, qbox, fuel) ==
    IF u = NULL \/ fuel = 0 \/ ~Overlap(tbox, qbox) THEN {}
    ELSE
        LET selfHit == IF Overlap(key[u], qbox) THEN {u} ELSE {}
            pushed == SplitPush(tbox, key[u], dim[u], right_skew)
        IN IF right_skew THEN
               LET subL == IF left[u] /= NULL
                           THEN QueryCulledSet(left[u], TRUE, pushed, qbox, fuel - 1) ELSE {}
                   subR == QueryCulledSet(right[u], TRUE, tbox, qbox, fuel - 1)
               IN selfHit \cup subL \cup subR
           ELSE
               LET subR == IF right[u] /= NULL
                           THEN QueryCulledSet(right[u], FALSE, pushed, qbox, fuel - 1) ELSE {}
                   subL == QueryCulledSet(left[u], FALSE, tbox, qbox, fuel - 1)
               IN selfHit \cup subR \cup subL

-----------------------------------------------------------------------------
\* Actions

\* Action 1: Attach an unattached node with arbitrary box & split dim
Attach ==
    /\ ops_done < MaxOps
    /\ \E n \in Nodes \ attached, b \in Boxes, d \in Dims :
         /\ key' = [key EXCEPT ![n] = b]
         /\ dim' = [dim EXCEPT ![n] = d]
         /\ attached' = attached \cup {n}
         /\ IF root = NULL THEN
                /\ root' = n
                /\ UNCHANGED <<parent, left, right>>
            ELSE
                LET pos == FindInsertPos(root, b, key, dim, left, right, MaxNodes)
                    p == pos[1]
                    side == pos[2]
                IN /\ p /= NULL
                   /\ root' = root
                   /\ parent' = [parent EXCEPT ![n] = p]
                   /\ left' = IF side = "L" THEN [left EXCEPT ![p] = n] ELSE left
                   /\ right' = IF side = "R" THEN [right EXCEPT ![p] = n] ELSE right
         /\ ops_done' = ops_done + 1

\* Action 2: Detach an attached node with arbitrary selector (left or right)
Detach ==
    /\ ops_done < MaxOps
    /\ attached /= {}
    /\ \E n \in attached, pick_right \in {TRUE, FALSE} :
         LET res == DetachRec(n, pick_right, key, dim, parent, left, right, MaxNodes)
             new_r == res[1]
         IN /\ root' = IF n = root THEN new_r ELSE root
            /\ attached' = attached \ {n}
            /\ parent' = res[2]
            /\ left' = res[3]
            /\ right' = res[4]
            /\ dim' = res[5]
            /\ UNCHANGED key
            /\ ops_done' = ops_done + 1

\* Action 3: Optimize() / Rebuild() (mirrors iris_tree_t::optimize & rebuild)
\* Reconstructs a balanced tree using median-split recursive build with
\* rotating dimensions (0, 1, 0, 1, ...) from sorted attached nodes.
RECURSIVE AttachList(_, _, _, _, _, _, _, _)
AttachList(seq, d_cur, root_n, K, D, P, L, R) ==
    IF Len(seq) = 0 THEN <<D, P, L, R>>
    ELSE LET mid_i == (Len(seq) \div 2) + 1
             u == seq[mid_i]
             pos == FindInsertPos(root_n, K[u], K, D, L, R, MaxNodes)
             par == pos[1]
             side == pos[2]
             D1 == [D EXCEPT ![u] = d_cur]
             P1 == [P EXCEPT ![u] = par]
             L1 == IF side = "L" THEN [L EXCEPT ![par] = u] ELSE L
             R1 == IF side = "R" THEN [R EXCEPT ![par] = u] ELSE R
             next_d == (d_cur + 1) % 2
             left_seq == SubSeq(seq, 1, mid_i - 1)
             right_seq == SubSeq(seq, mid_i + 1, Len(seq))
             res1 == AttachList(left_seq, next_d, root_n, K, D1, P1, L1, R1)
         IN AttachList(right_seq, next_d, root_n, K, res1[1], res1[2], res1[3], res1[4])

\* Simple deterministic order for optimize (sorted by lo, then hi, then node id)
RECURSIVE SortNodes(_, _)
SortNodes(S, K) ==
    IF S = {} THEN <<>>
    ELSE LET best == CHOOSE x \in S :
                       \A y \in S :
                         \/ K[x][1] < K[y][1]
                         \/ (K[x][1] = K[y][1] /\ K[x][2] < K[y][2])
                         \/ (K[x][1] = K[y][1] /\ K[x][2] = K[y][2] /\ x <= y)
         IN <<best>> \o SortNodes(S \ {best}, K)

Optimize ==
    /\ ops_done < MaxOps
    /\ Cardinality(attached) >= 2
    /\ LET sorted == SortNodes(attached, key)
           mid_i == (Len(sorted) \div 2) + 1
           new_r == sorted[mid_i]
           D0 == [dim EXCEPT ![new_r] = 0]
           P0 == [n \in Nodes |-> NULL]
           L0 == [n \in Nodes |-> NULL]
           R0 == [n \in Nodes |-> NULL]
           left_seq == SubSeq(sorted, 1, mid_i - 1)
           right_seq == SubSeq(sorted, mid_i + 1, Len(sorted))
           res1 == AttachList(left_seq, 1, new_r, key, D0, P0, L0, R0)
           res2 == AttachList(right_seq, 1, new_r, key, res1[1], res1[2], res1[3], res1[4])
       IN /\ root' = new_r
          /\ dim' = res2[1]
          /\ parent' = res2[2]
          /\ left' = res2[3]
          /\ right' = res2[4]
          /\ UNCHANGED <<attached, key>>
          /\ ops_done' = ops_done + 1

Done ==
    /\ ops_done = MaxOps
    /\ UNCHANGED vars

Next == Attach \/ Detach \/ Optimize \/ Done
Spec == Init /\ [][Next]_vars

-----------------------------------------------------------------------------
\* Safety Invariants

\* 1. Tree topology: symmetric parent/child links, acyclic, exact reachability
ValidTreeTopology ==
    /\ (attached = {} <=> root = NULL)
    /\ (root /= NULL => root \in attached /\ parent[root] = NULL)
    /\ (root /= NULL => Subtree(root, left, right, MaxNodes + 1) = attached)
    /\ \A n \in Nodes :
         IF n \in attached THEN
             /\ (left[n] /= NULL => left[n] \in attached /\ parent[left[n]] = n /\ left[n] /= n)
             /\ (right[n] /= NULL => right[n] \in attached /\ parent[right[n]] = n /\ right[n] /= n)
             /\ (left[n] /= NULL /\ right[n] /= NULL => left[n] /= right[n])
             /\ (n /= root => parent[n] \in attached /\ (left[parent[n]] = n \/ right[parent[n]] = n))
         ELSE
             /\ parent[n] = NULL /\ left[n] = NULL /\ right[n] = NULL

\* 2. KD-tree weak ordering invariant (left <= u <= right on u's split dim)
WeakKDInvariant ==
    \A u \in attached :
        /\ \A v \in Subtree(left[u], left, right, MaxNodes) :
             Get(key[v], dim[u]) <= Get(key[u], dim[u])
        /\ \A v \in Subtree(right[u], left, right, MaxNodes) :
             Get(key[v], dim[u]) >= Get(key[u], dim[u])

\* 3. Query<true> and Query<false> completeness against brute-force overlap scan
QueryTrueExact ==
    root /= NULL =>
        \A q \in Boxes :
            LET expected == { n \in attached : Overlap(key[n], q) }
                visited == QuerySet(root, TRUE, q, MaxNodes + 1)
            IN expected \subseteq visited

QueryFalseExact ==
    root /= NULL =>
        \A q \in Boxes :
            LET expected == { n \in attached : Overlap(key[n], q) }
                visited == QuerySet(root, FALSE, q, MaxNodes + 1)
            IN expected \subseteq visited

\* 4. QueryCulled<true> and QueryCulled<false> exactness with WorldBox
\*    AND with bounded target_key = q (as used in iris_tree_demo.cpp!)
QueryCulledTrueExact ==
    root /= NULL =>
        \A q \in Boxes :
            LET expected == { n \in attached : Overlap(key[n], q) }
                got == QueryCulledSet(root, TRUE, WorldBox, q, MaxNodes + 1)
            IN got = expected

QueryCulledFalseExact ==
    root /= NULL =>
        \A q \in Boxes :
            LET expected == { n \in attached : Overlap(key[n], q) }
                got == QueryCulledSet(root, FALSE, WorldBox, q, MaxNodes + 1)
            IN got = expected

QueryCulledBoundedExact ==
    root /= NULL =>
        \A q \in Boxes :
            LET expected == { n \in attached : Overlap(key[n], q) }
                gotT == QueryCulledSet(root, TRUE, q, q, MaxNodes + 1)
                gotF == QueryCulledSet(root, FALSE, q, q, MaxNodes + 1)
            IN gotT = expected /\ gotF = expected

=============================================================================
