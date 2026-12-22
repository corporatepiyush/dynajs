---- MODULE SQLiteAsync ----
EXTENDS Naturals

CONSTANTS MaxQueue, MaxCloseWaiters

VARIABLES state, in_flight, sync_active, q_len, close_waiters

vars == <<state, in_flight, sync_active, q_len, close_waiters>>

Init ==
    /\ state = "open"
    /\ in_flight = 0
    /\ sync_active = 0
    /\ q_len = 0
    /\ close_waiters = 0

SyncStart ==
    /\ state = "open"
    /\ in_flight = 0
    /\ q_len = 0
    /\ sync_active = 0
    /\ sync_active' = 1
    /\ UNCHANGED <<state, in_flight, q_len, close_waiters>>

SyncEnd ==
    /\ sync_active = 1
    /\ sync_active' = 0
    /\ UNCHANGED <<state, in_flight, q_len, close_waiters>>

AsyncSubmitStart ==
    /\ state = "open"
    /\ sync_active = 0
    /\ in_flight = 0
    /\ q_len = 0
    /\ in_flight' = 1
    /\ UNCHANGED <<state, sync_active, q_len, close_waiters>>

AsyncSubmitEnqueue ==
    /\ state = "open"
    /\ sync_active = 0
    /\ in_flight = 1
    /\ q_len < MaxQueue
    /\ q_len' = q_len + 1
    /\ UNCHANGED <<state, in_flight, sync_active, close_waiters>>

WorkerCompleteNext ==
    /\ state = "open"
    /\ in_flight = 1
    /\ q_len > 0
    /\ q_len' = q_len - 1
    /\ UNCHANGED <<state, in_flight, sync_active, close_waiters>>

WorkerCompleteIdle ==
    /\ state = "open"
    /\ in_flight = 1
    /\ q_len = 0
    /\ in_flight' = 0
    /\ UNCHANGED <<state, sync_active, q_len, close_waiters>>

WorkerCompleteClosing ==
    /\ state = "closing"
    /\ in_flight = 1
    /\ in_flight' = 0
    /\ state' = "closed"
    /\ close_waiters' = 0
    /\ UNCHANGED <<sync_active, q_len>>

SyncCloseIdle ==
    /\ state = "open"
    /\ sync_active = 0
    /\ in_flight = 0
    /\ q_len = 0
    /\ state' = "closed"
    /\ close_waiters' = 0
    /\ UNCHANGED <<in_flight, sync_active, q_len>>

SyncCloseBusy ==
    /\ state = "open"
    /\ sync_active = 0
    /\ in_flight = 1
    /\ state' = "closing"
    /\ q_len' = 0
    /\ UNCHANGED <<in_flight, sync_active, close_waiters>>

SyncCloseWhileClosing ==
    /\ state = "closing"
    /\ sync_active = 0
    /\ in_flight = 1
    /\ UNCHANGED vars

CloseAsyncIdle ==
    /\ state = "open"
    /\ sync_active = 0
    /\ in_flight = 0
    /\ q_len = 0
    /\ state' = "closed"
    /\ UNCHANGED <<in_flight, sync_active, q_len, close_waiters>>

CloseAsyncBusy ==
    /\ state = "open"
    /\ sync_active = 0
    /\ in_flight = 1
    /\ close_waiters < MaxCloseWaiters
    /\ state' = "closing"
    /\ q_len' = 0
    /\ close_waiters' = close_waiters + 1
    /\ UNCHANGED <<in_flight, sync_active>>

CloseAsyncWhileClosing ==
    /\ state = "closing"
    /\ in_flight = 1
    /\ close_waiters < MaxCloseWaiters
    /\ close_waiters' = close_waiters + 1
    /\ UNCHANGED <<state, in_flight, sync_active, q_len>>

ClosedStutter ==
    /\ state = "closed"
    /\ UNCHANGED vars

Next ==
    \/ SyncStart
    \/ SyncEnd
    \/ AsyncSubmitStart
    \/ AsyncSubmitEnqueue
    \/ WorkerCompleteNext
    \/ WorkerCompleteIdle
    \/ WorkerCompleteClosing
    \/ SyncCloseIdle
    \/ SyncCloseBusy
    \/ SyncCloseWhileClosing
    \/ CloseAsyncIdle
    \/ CloseAsyncBusy
    \/ CloseAsyncWhileClosing
    \/ ClosedStutter

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ state \in {"open", "closing", "closed"}
    /\ in_flight \in {0, 1}
    /\ sync_active \in {0, 1}
    /\ q_len \in 0..MaxQueue
    /\ close_waiters \in 0..MaxCloseWaiters

MutualExclusion ==
    in_flight + sync_active <= 1

NoCloseWhileInFlight ==
    (state = "closed") => (in_flight = 0 /\ sync_active = 0 /\ q_len = 0 /\ close_waiters = 0)

CloseDrainsQueue ==
    (state = "closing") => (q_len = 0 /\ in_flight = 1 /\ sync_active = 0)

QueueImpliesInFlight ==
    (q_len > 0) => (in_flight = 1 /\ state = "open")

ClosedTerminal ==
    [][state = "closed" => (state' = "closed" /\ in_flight' = 0 /\ sync_active' = 0 /\ q_len' = 0)]_vars
====
