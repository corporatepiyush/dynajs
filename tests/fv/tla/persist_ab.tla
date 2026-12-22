---- MODULE persist_ab ----
EXTENDS Naturals, FiniteSets

CONSTANT MaxGen

VARIABLES slot, dataDur, dataVol, slotVol, pc, cur, acked, crashed, rec

vars == <<slot, dataDur, dataVol, slotVol, pc, cur, acked, crashed, rec>>

None == [idx |-> 9, gen |-> 0]
Slots == {0, 1}

Init ==
    /\ slot = [i \in Slots |-> IF i = 0 THEN [st |-> "valid", gen |-> 1] ELSE [st |-> "empty", gen |-> 0]]
    /\ dataDur = {1}
    /\ dataVol = {}
    /\ slotVol = None
    /\ pc = "idle"
    /\ cur = 0
    /\ acked = 1
    /\ crashed = FALSE
    /\ rec = 0

Gen == acked + 1

StartSave ==
    /\ pc = "idle" /\ ~crashed /\ acked < MaxGen
    /\ pc' = "wdata"
    /\ UNCHANGED <<slot, dataDur, dataVol, slotVol, cur, acked, crashed, rec>>

WriteData ==
    /\ pc = "wdata" /\ ~crashed
    /\ dataVol' = dataVol \cup {Gen}
    /\ pc' = "sync1"
    /\ UNCHANGED <<slot, dataDur, slotVol, cur, acked, crashed, rec>>

Sync1 ==
    /\ pc = "sync1" /\ ~crashed
    /\ dataDur' = dataDur \cup dataVol
    /\ dataVol' = {}
    /\ pc' = "wslot"
    /\ UNCHANGED <<slot, slotVol, cur, acked, crashed, rec>>

WriteSlot ==
    /\ pc = "wslot" /\ ~crashed
    /\ slotVol' = [idx |-> 1 - cur, gen |-> Gen]
    /\ pc' = "sync2"
    /\ UNCHANGED <<slot, dataDur, dataVol, cur, acked, crashed, rec>>

FlushSlot ==
    /\ slotVol.idx # 9 /\ ~crashed
    /\ slot' = [slot EXCEPT ![slotVol.idx] = [st |-> "valid", gen |-> slotVol.gen]]
    /\ slotVol' = None
    /\ UNCHANGED <<dataDur, dataVol, pc, cur, acked, crashed, rec>>

FlushData ==
    /\ dataVol # {} /\ ~crashed
    /\ \E g \in dataVol : dataDur' = dataDur \cup {g} /\ dataVol' = dataVol \ {g}
    /\ UNCHANGED <<slot, slotVol, pc, cur, acked, crashed, rec>>

Sync2 ==
    /\ pc = "sync2" /\ ~crashed
    /\ slot' = IF slotVol.idx # 9 THEN [slot EXCEPT ![slotVol.idx] = [st |-> "valid", gen |-> slotVol.gen]] ELSE slot
    /\ cur' = 1 - cur
    /\ acked' = Gen
    /\ slotVol' = None
    /\ pc' = "idle"
    /\ UNCHANGED <<dataDur, dataVol, crashed, rec>>

Valid(s) == slot'[s].st = "valid"

Newest(sl) ==
    LET v == {i \in Slots : sl[i].st = "valid"}
    IN IF v = {} THEN 9
       ELSE CHOOSE i \in v : \A k \in v : sl[i].gen > sl[k].gen \/ (sl[i].gen = sl[k].gen /\ i <= k)

Crash ==
    /\ ~crashed
    /\ \E keepData \in SUBSET dataVol, flushed \in {"no", "yes", "torn"} :
        /\ dataDur' = dataDur \cup keepData
        /\ dataVol' = {}
        /\ slot' = IF slotVol.idx = 9 \/ flushed = "no" THEN slot
                   ELSE IF flushed = "yes" THEN [slot EXCEPT ![slotVol.idx] = [st |-> "valid", gen |-> slotVol.gen]]
                   ELSE [slot EXCEPT ![slotVol.idx] = [st |-> "torn", gen |-> 0]]
        /\ slotVol' = None
        /\ crashed' = TRUE
        /\ rec' = Newest(slot')
    /\ UNCHANGED <<pc, cur, acked>>

Stutter == crashed /\ UNCHANGED vars

Next == StartSave \/ WriteData \/ Sync1 \/ WriteSlot \/ FlushSlot \/ FlushData \/ Sync2 \/ Crash \/ Stutter

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ slot \in [Slots -> [st : {"valid", "torn", "empty"}, gen : 0..MaxGen]]
    /\ pc \in {"idle", "wdata", "sync1", "wslot", "sync2"}
    /\ dataDur \subseteq 1..MaxGen /\ dataVol \subseteq 1..MaxGen

OneValidCopy == \E i \in Slots : slot[i].st = "valid" /\ slot[i].gen \in dataDur

RecoversAcked == crashed => (rec # 9 /\ slot[rec].gen >= acked)

RecoveredDataDurable == crashed => (rec # 9 /\ slot[rec].gen \in dataDur)

RecoversNewestValid == crashed => \A i \in Slots : slot[i].st = "valid" => slot[rec].gen >= slot[i].gen
====
