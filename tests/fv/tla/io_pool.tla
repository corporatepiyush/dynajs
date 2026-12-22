---- MODULE io_pool ----
EXTENDS Naturals, Sequences, FiniteSets

CONSTANTS Workers, NJ

VARIABLES queue, subm, cancelled, nextJob, wpc, wjob, we, exec, compl, doneCnt, idleHi, idleLo, parkWord, stopping, spc, claimed

vars == <<queue, subm, cancelled, nextJob, wpc, wjob, we, exec, compl, doneCnt, idleHi, idleLo, parkWord, stopping, spc, claimed>>

Jobs == 1..NJ

Init ==
    /\ queue = <<>>
    /\ subm = {}
    /\ cancelled = {}
    /\ nextJob = 1
    /\ wpc = [w \in Workers |-> "top"]
    /\ wjob = [w \in Workers |-> 0]
    /\ we = [w \in Workers |-> 0]
    /\ exec = [j \in Jobs |-> 0]
    /\ compl = <<>>
    /\ doneCnt = [j \in Jobs |-> 0]
    /\ idleHi = 0
    /\ idleLo = 0
    /\ parkWord = 0
    /\ stopping = FALSE
    /\ spc = "submit"
    /\ claimed = FALSE

Leave == /\ idleHi' = idleHi - 1 /\ idleLo' = IF idleLo # 0 THEN idleLo - 1 ELSE idleLo

Take(w) ==
    /\ queue # <<>>
    /\ wjob' = [wjob EXCEPT ![w] = Head(queue)]
    /\ queue' = Tail(queue)

WTop(w) ==
    /\ wpc[w] = "top"
    /\ IF queue # <<>>
       THEN Take(w) /\ wpc' = [wpc EXCEPT ![w] = "run"]
       ELSE wpc' = [wpc EXCEPT ![w] = "prep"] /\ UNCHANGED <<queue, wjob>>
    /\ UNCHANGED <<subm, cancelled, nextJob, we, exec, compl, doneCnt, idleHi, idleLo, parkWord, stopping, spc, claimed>>

WRun(w) ==
    /\ wpc[w] = "run"
    /\ exec' = IF wjob[w] \in cancelled THEN exec ELSE [exec EXCEPT ![wjob[w]] = @ + 1]
    /\ wpc' = [wpc EXCEPT ![w] = "complete"]
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wjob, we, compl, doneCnt, idleHi, idleLo, parkWord, stopping, spc, claimed>>

WComplete(w) ==
    /\ wpc[w] = "complete"
    /\ compl' = Append(compl, wjob[w])
    /\ wpc' = [wpc EXCEPT ![w] = "top"]
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wjob, we, exec, doneCnt, idleHi, idleLo, parkWord, stopping, spc, claimed>>

WPrep(w) ==
    /\ wpc[w] = "prep"
    /\ we' = [we EXCEPT ![w] = parkWord]
    /\ idleHi' = idleHi + 1
    /\ wpc' = [wpc EXCEPT ![w] = "announced"]
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wjob, exec, compl, doneCnt, idleLo, parkWord, stopping, spc, claimed>>

WAnnounced(w) ==
    /\ wpc[w] = "announced"
    /\ IF queue # <<>>
       THEN Take(w) /\ Leave /\ wpc' = [wpc EXCEPT ![w] = "run"]
       ELSE IF stopping
            THEN Leave /\ wpc' = [wpc EXCEPT ![w] = "exited"] /\ UNCHANGED <<queue, wjob>>
            ELSE wpc' = [wpc EXCEPT ![w] = "waitcall"] /\ UNCHANGED <<queue, wjob, idleHi, idleLo>>
    /\ UNCHANGED <<subm, cancelled, nextJob, we, exec, compl, doneCnt, parkWord, stopping, spc, claimed>>

WWait(w) ==
    /\ wpc[w] = "waitcall"
    /\ wpc' = [wpc EXCEPT ![w] = IF parkWord # we[w] THEN "leave" ELSE "parked"]
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wjob, we, exec, compl, doneCnt, idleHi, idleLo, parkWord, stopping, spc, claimed>>

WLeave(w) ==
    /\ wpc[w] = "leave"
    /\ Leave
    /\ wpc' = [wpc EXCEPT ![w] = "top"]
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wjob, we, exec, compl, doneCnt, parkWord, stopping, spc, claimed>>

SPush ==
    /\ spc = "submit" /\ nextJob <= NJ /\ ~stopping
    /\ queue' = Append(queue, nextJob)
    /\ subm' = subm \cup {nextJob}
    /\ nextJob' = nextJob + 1
    /\ spc' = "claim"
    /\ UNCHANGED <<cancelled, wpc, wjob, we, exec, compl, doneCnt, idleHi, idleLo, parkWord, stopping, claimed>>

SClaim ==
    /\ spc = "claim"
    /\ IF idleHi # 0 /\ idleHi > idleLo
       THEN idleLo' = idleLo + 1 /\ claimed' = TRUE
       ELSE UNCHANGED <<idleLo, claimed>>
    /\ spc' = IF idleHi # 0 /\ idleHi > idleLo THEN "bump" ELSE "submit"
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wpc, wjob, we, exec, compl, doneCnt, idleHi, parkWord, stopping>>

SBump ==
    /\ spc = "bump"
    /\ parkWord' = parkWord + 1
    /\ spc' = "wake"
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wpc, wjob, we, exec, compl, doneCnt, idleHi, idleLo, stopping, claimed>>

SWake ==
    /\ spc = "wake"
    /\ \/ \E w \in Workers : wpc[w] = "parked" /\ wpc' = [wpc EXCEPT ![w] = "leave"]
       \/ (\A w \in Workers : wpc[w] # "parked") /\ UNCHANGED wpc
    /\ spc' = "submit"
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wjob, we, exec, compl, doneCnt, idleHi, idleLo, parkWord, stopping, claimed>>

SCancel ==
    /\ spc = "submit" /\ ~stopping
    /\ \E i \in 1..Len(queue) : queue[i] \notin cancelled /\ cancelled' = cancelled \cup {queue[i]}
    /\ UNCHANGED <<queue, subm, nextJob, wpc, wjob, we, exec, compl, doneCnt, idleHi, idleLo, parkWord, stopping, spc, claimed>>

SDrain ==
    /\ compl # <<>> /\ spc \in {"submit", "drainwait"}
    /\ doneCnt' = [doneCnt EXCEPT ![Head(compl)] = @ + 1]
    /\ compl' = Tail(compl)
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wpc, wjob, we, exec, idleHi, idleLo, parkWord, stopping, spc, claimed>>

SClose ==
    /\ spc = "submit" /\ nextJob > NJ
    /\ spc' = "drainwait"
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wpc, wjob, we, exec, compl, doneCnt, idleHi, idleLo, parkWord, stopping, claimed>>

SStop ==
    /\ spc = "drainwait" /\ \A j \in subm : doneCnt[j] = 1
    /\ stopping' = TRUE
    /\ parkWord' = parkWord + 1
    /\ wpc' = [w \in Workers |-> IF wpc[w] = "parked" THEN "leave" ELSE wpc[w]]
    /\ spc' = "join"
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wjob, we, exec, compl, doneCnt, idleHi, idleLo, claimed>>

SJoin ==
    /\ spc = "join" /\ \A w \in Workers : wpc[w] = "exited"
    /\ spc' = "end"
    /\ UNCHANGED <<queue, subm, cancelled, nextJob, wpc, wjob, we, exec, compl, doneCnt, idleHi, idleLo, parkWord, stopping, claimed>>

Terminated == spc = "end"

Stutter == Terminated /\ UNCHANGED vars

WorkerStep(w) == WTop(w) \/ WRun(w) \/ WComplete(w) \/ WPrep(w) \/ WAnnounced(w) \/ WWait(w) \/ WLeave(w)
SubmitterStep == SPush \/ SClaim \/ SBump \/ SWake \/ SCancel \/ SDrain \/ SClose \/ SStop \/ SJoin

Next == SubmitterStep \/ (\E w \in Workers : WorkerStep(w)) \/ Stutter

Spec == Init /\ [][Next]_vars /\ WF_vars(SubmitterStep) /\ \A w \in Workers : WF_vars(WorkerStep(w))

NoDouble == \A j \in Jobs : exec[j] <= 1 /\ doneCnt[j] <= 1

CancelledNeverRun == \A j \in cancelled : exec[j] = 0

DrainedAtEnd == Terminated => /\ queue = <<>> /\ compl = <<>> /\ \A j \in subm : doneCnt[j] = 1 /\ (exec[j] = 1 \/ j \in cancelled)

Termination == <>Terminated

EveryJobCompletes == \A j \in Jobs : (j \in subm) ~> (doneCnt[j] = 1)
====
