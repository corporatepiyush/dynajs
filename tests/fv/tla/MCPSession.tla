---- MODULE MCPSession ----
EXTENDS Naturals, FiniteSets

CONSTANTS MaxId, MaxPending

VARIABLES state, pending, nextId, initId, serverInitialized, childAlive

vars == <<state, pending, nextId, initId, serverInitialized, childAlive>>

Init ==
    /\ state = "idle"
    /\ pending = {}
    /\ nextId = 1
    /\ initId = 0
    /\ serverInitialized = FALSE
    /\ childAlive = FALSE

StartConnect ==
    /\ state = "idle"
    /\ nextId <= MaxId
    /\ state' = "initializing"
    /\ pending' = {nextId}
    /\ initId' = nextId
    /\ nextId' = nextId + 1
    /\ childAlive' = TRUE
    /\ UNCHANGED serverInitialized

InitSucceed ==
    /\ state = "initializing"
    /\ initId \in pending
    /\ state' = "ready"
    /\ pending' = pending \ {initId}
    /\ initId' = 0
    /\ serverInitialized' = TRUE
    /\ UNCHANGED <<nextId, childAlive>>

InitFail ==
    /\ state = "initializing"
    /\ state' = "closed"
    /\ pending' = {}
    /\ initId' = 0
    /\ childAlive' = FALSE
    /\ UNCHANGED <<nextId, serverInitialized>>

SendCall ==
    /\ state = "ready"
    /\ nextId <= MaxId
    /\ Cardinality(pending) < MaxPending
    /\ pending' = pending \cup {nextId}
    /\ nextId' = nextId + 1
    /\ UNCHANGED <<state, initId, serverInitialized, childAlive>>

ReceiveReply ==
    /\ state = "ready"
    /\ \E id \in pending :
         /\ pending' = pending \ {id}
         /\ UNCHANGED <<state, nextId, initId, serverInitialized, childAlive>>

TimeoutCall ==
    /\ state = "ready"
    /\ \E id \in pending :
         /\ pending' = pending \ {id}
         /\ UNCHANGED <<state, nextId, initId, serverInitialized, childAlive>>

StartClose ==
    /\ state \in {"idle", "initializing", "ready"}
    /\ state' = "closing"
    /\ pending' = {}
    /\ initId' = 0
    /\ UNCHANGED <<nextId, serverInitialized, childAlive>>

FinishClose ==
    /\ state = "closing"
    /\ state' = "closed"
    /\ pending' = {}
    /\ childAlive' = FALSE
    /\ UNCHANGED <<nextId, initId, serverInitialized>>

DisposeSync ==
    /\ state \in {"idle", "initializing", "ready", "closing"}
    /\ state' = "closed"
    /\ pending' = {}
    /\ initId' = 0
    /\ childAlive' = FALSE
    /\ UNCHANGED <<nextId, serverInitialized>>

ClosedStutter ==
    /\ state = "closed"
    /\ UNCHANGED vars

Next ==
    \/ StartConnect
    \/ InitSucceed
    \/ InitFail
    \/ SendCall
    \/ ReceiveReply
    \/ TimeoutCall
    \/ StartClose
    \/ FinishClose
    \/ DisposeSync
    \/ ClosedStutter

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ state \in {"idle", "initializing", "ready", "closing", "closed"}
    /\ pending \subseteq (1..MaxId)
    /\ nextId \in 1..(MaxId + 1)
    /\ initId \in 0..MaxId
    /\ serverInitialized \in BOOLEAN
    /\ childAlive \in BOOLEAN

NoCallsBeforeReady ==
    (state = "idle") => (pending = {} /\ initId = 0 /\ ~serverInitialized /\ ~childAlive)

InitSinglePending ==
    (state = "initializing") => (initId \in pending /\ pending = {initId} /\ ~serverInitialized)

ReadyHasInitialized ==
    (state = "ready") => (serverInitialized /\ initId = 0 /\ childAlive)

ClosingDrained ==
    (state = "closing") => (pending = {} /\ initId = 0)

ClosedClean ==
    (state = "closed") => (pending = {} /\ initId = 0 /\ ~childAlive)

PendingBounded ==
    /\ Cardinality(pending) <= MaxPending
    /\ \A id \in pending : id < nextId

ClosedTerminal ==
    [][state = "closed" => state' = "closed"]_vars
====
