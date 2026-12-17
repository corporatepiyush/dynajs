---- MODULE EventSource ----
EXTENDS Naturals

CONSTANTS MaxRetries, MaxId, MaxWaiters

VARIABLES state, phase, retries, lastEventId, sentLastId, waiters, pinned

vars == <<state, phase, retries, lastEventId, sentLastId, waiters, pinned>>

Init ==
    /\ state = "CONNECTING"
    /\ phase = "connecting"
    /\ retries = 0
    /\ lastEventId = 0
    /\ sentLastId = 0
    /\ waiters = 0
    /\ pinned = TRUE

ConnectOpen ==
    /\ state = "CONNECTING" /\ phase = "connecting"
    /\ state' = "OPEN"
    /\ phase' = "streaming"
    /\ retries' = 0
    /\ UNCHANGED <<lastEventId, sentLastId, waiters, pinned>>

ConnectFailTransient ==
    /\ state = "CONNECTING" /\ phase = "connecting"
    /\ IF retries < MaxRetries THEN
         /\ retries' = retries + 1
         /\ phase' = "timer"
         /\ UNCHANGED <<state, lastEventId, sentLastId, waiters, pinned>>
       ELSE
         /\ state' = "CLOSED"
         /\ phase' = "closed"
         /\ waiters' = 0
         /\ pinned' = FALSE
         /\ UNCHANGED <<retries, lastEventId, sentLastId>>

ConnectFailFatal ==
    /\ state = "CONNECTING" /\ phase = "connecting"
    /\ state' = "CLOSED"
    /\ phase' = "closed"
    /\ waiters' = 0
    /\ pinned' = FALSE
    /\ UNCHANGED <<retries, lastEventId, sentLastId>>

ReceiveEvent ==
    /\ state = "OPEN" /\ phase = "streaming"
    /\ \E nid \in ({lastEventId} \cup (IF lastEventId < MaxId THEN {lastEventId + 1} ELSE {})) :
         /\ lastEventId' = nid
         /\ waiters' = IF waiters > 0 THEN waiters - 1 ELSE 0
         /\ UNCHANGED <<state, phase, retries, sentLastId, pinned>>

StreamDrop ==
    /\ state = "OPEN" /\ phase = "streaming"
    /\ IF retries < MaxRetries THEN
         /\ state' = "CONNECTING"
         /\ phase' = "timer"
         /\ retries' = retries + 1
         /\ UNCHANGED <<lastEventId, sentLastId, waiters, pinned>>
       ELSE
         /\ state' = "CLOSED"
         /\ phase' = "closed"
         /\ waiters' = 0
         /\ pinned' = FALSE
         /\ UNCHANGED <<retries, lastEventId, sentLastId>>

StreamFatalError ==
    /\ state = "OPEN" /\ phase = "streaming"
    /\ state' = "CLOSED"
    /\ phase' = "closed"
    /\ waiters' = 0
    /\ pinned' = FALSE
    /\ UNCHANGED <<retries, lastEventId, sentLastId>>

RetryTimerFire ==
    /\ state = "CONNECTING" /\ phase = "timer"
    /\ phase' = "connecting"
    /\ sentLastId' = lastEventId
    /\ UNCHANGED <<state, retries, lastEventId, waiters, pinned>>

AddWaiter ==
    /\ state # "CLOSED"
    /\ waiters < MaxWaiters
    /\ waiters' = waiters + 1
    /\ UNCHANGED <<state, phase, retries, lastEventId, sentLastId, pinned>>

Close ==
    /\ state # "CLOSED"
    /\ state' = "CLOSED"
    /\ phase' = "closed"
    /\ waiters' = 0
    /\ pinned' = FALSE
    /\ UNCHANGED <<retries, lastEventId, sentLastId>>

ClosedStutter ==
    /\ state = "CLOSED"
    /\ UNCHANGED vars

Next ==
    \/ ConnectOpen
    \/ ConnectFailTransient
    \/ ConnectFailFatal
    \/ ReceiveEvent
    \/ StreamDrop
    \/ StreamFatalError
    \/ RetryTimerFire
    \/ AddWaiter
    \/ Close
    \/ ClosedStutter

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ state \in {"CONNECTING", "OPEN", "CLOSED"}
    /\ phase \in {"connecting", "streaming", "timer", "closed"}
    /\ retries \in 0..MaxRetries
    /\ lastEventId \in 0..MaxId
    /\ sentLastId \in 0..MaxId
    /\ waiters \in 0..MaxWaiters
    /\ pinned \in BOOLEAN

StreamTimerMutex ==
    /\ (state = "OPEN") => (phase = "streaming")
    /\ (state = "CONNECTING") => (phase \in {"connecting", "timer"})
    /\ ~(phase = "streaming" /\ phase = "timer")

RetriesBounded == retries <= MaxRetries

ClosedClean ==
    (state = "CLOSED") => (phase = "closed" /\ waiters = 0 /\ ~pinned)

PinnedIffActive == pinned <=> (state # "CLOSED")

LastIdPreserved ==
    (phase = "connecting") => (sentLastId = lastEventId)

ClosedTerminal ==
    [][state = "CLOSED" => state' = "CLOSED"]_vars
====
