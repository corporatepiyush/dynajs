---- MODULE Fixpoint ----
EXTENDS Naturals, FiniteSets

CONSTANTS Nodes, Bits

Edges == {<<0, 1>>, <<1, 2>>, <<2, 1>>, <<1, 3>>}

VARIABLES initVal, val, wlCur, wlNxt, round, done

vars == <<initVal, val, wlCur, wlNxt, round, done>>

MaxSteps == Cardinality(Nodes) * Cardinality(Bits) + 1

ReachableStep(S) ==
    S \cup { v \in Nodes : \E u \in S : <<u, v>> \in Edges }

RECURSIVE ReachIter(_, _)
ReachIter(S, k) ==
    IF k = 0 THEN S ELSE ReachIter(ReachableStep(S), k - 1)

ReachableFrom(u) ==
    ReachIter({u}, Cardinality(Nodes))

LeastFixpointVal(v) ==
    UNION { initVal[u] : u \in { x \in Nodes : v \in ReachableFrom(x) } }

Init ==
    /\ initVal \in [Nodes -> SUBSET Bits]
    /\ val = initVal
    /\ wlCur = Nodes
    /\ wlNxt = {}
    /\ round = 0
    /\ done = FALSE

OutNeighbors(u) ==
    { v \in Nodes : <<u, v>> \in Edges }

StepNode(u) ==
    /\ ~done
    /\ u \in wlCur
    /\ LET changed == { v \in OutNeighbors(u) : ~(val[u] \subseteq val[v]) } IN
       /\ val' = [v \in Nodes |-> IF v \in OutNeighbors(u) THEN val[v] \cup val[u] ELSE val[v]]
       /\ wlCur' = wlCur \ {u}
       /\ wlNxt' = wlNxt \cup changed
       /\ UNCHANGED <<initVal, round, done>>

EndRound ==
    /\ ~done
    /\ wlCur = {}
    /\ IF wlNxt = {} THEN
         /\ done' = TRUE
         /\ UNCHANGED <<initVal, val, wlCur, wlNxt, round>>
       ELSE
         /\ wlCur' = wlNxt
         /\ wlNxt' = {}
         /\ round' = round + 1
         /\ UNCHANGED <<initVal, val, done>>

DoneStutter ==
    /\ done
    /\ UNCHANGED vars

Next ==
    \/ (\E u \in wlCur : StepNode(u))
    \/ EndRound
    \/ DoneStutter

Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

TypeOK ==
    /\ initVal \in [Nodes -> SUBSET Bits]
    /\ val \in [Nodes -> SUBSET Bits]
    /\ wlCur \subseteq Nodes
    /\ wlNxt \subseteq Nodes
    /\ round \in 0..MaxSteps
    /\ done \in BOOLEAN

Monotonicity ==
    \A v \in Nodes : initVal[v] \subseteq val[v]

Soundness ==
    \A v \in Nodes : val[v] \subseteq LeastFixpointVal(v)

WorklistCompleteness ==
    \A <<u, v>> \in Edges :
        ~(val[u] \subseteq val[v]) => (u \in wlCur \/ u \in wlNxt)

FixpointAtDone ==
    done => \A <<u, v>> \in Edges : val[u] \subseteq val[v]

LeastFixpointAtDone ==
    done => \A v \in Nodes : val[v] = LeastFixpointVal(v)

EventuallyConverges == <>done

====
