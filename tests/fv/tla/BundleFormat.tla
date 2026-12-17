---- MODULE BundleFormat ----
EXTENDS Naturals, FiniteSets

CONSTANTS TrailerSize, MinHeaderV3, MaxPayload, MaxMods, MaxEdges, MaxAssets, KeyIds

VARIABLES
    pc,
    fileSize,
    payloadOff,
    payloadSize,
    trailerOk,
    shaOk,
    modCount,
    entryIdx,
    edgeCount,
    assetCount,
    pos,
    modIdx,
    edgeIdx,
    assetIdx,
    prevKey,
    seenKeys,
    allKeysSafe,
    noDupKeys

vars == <<pc, fileSize, payloadOff, payloadSize, trailerOk, shaOk,
          modCount, entryIdx, edgeCount, assetCount, pos,
          modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>

Init ==
    /\ pc = "trailer"
    /\ fileSize \in {0, TrailerSize, TrailerSize + MinHeaderV3,
                     TrailerSize + 1 + MinHeaderV3, TrailerSize + 2 + MaxPayload}
    /\ payloadOff \in {0, 1, 2}
    /\ payloadSize \in {0, MinHeaderV3 - 1, MinHeaderV3, MaxPayload, MaxPayload + 1}
    /\ trailerOk = FALSE
    /\ shaOk \in BOOLEAN
    /\ modCount \in 0..MaxMods
    /\ entryIdx \in 0..MaxMods
    /\ edgeCount \in 0..MaxEdges
    /\ assetCount \in 0..MaxAssets
    /\ pos = 0
    /\ modIdx = 0
    /\ edgeIdx = 0
    /\ assetIdx = 0
    /\ prevKey = 0
    /\ seenKeys = {}
    /\ allKeysSafe = TRUE
    /\ noDupKeys = TRUE

CheckTrailer ==
    /\ pc = "trailer"
    /\ IF /\ fileSize >= TrailerSize
          /\ payloadSize >= MinHeaderV3
          /\ payloadSize <= MaxPayload
          /\ payloadOff <= fileSize - TrailerSize
          /\ payloadSize = (fileSize - TrailerSize) - payloadOff
       THEN
          /\ trailerOk' = TRUE
          /\ pc' = "sha"
          /\ UNCHANGED <<fileSize, payloadOff, payloadSize, shaOk,
                         modCount, entryIdx, edgeCount, assetCount, pos,
                         modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>
       ELSE
          /\ trailerOk' = FALSE
          /\ pc' = "reject"
          /\ UNCHANGED <<fileSize, payloadOff, payloadSize, shaOk,
                         modCount, entryIdx, edgeCount, assetCount, pos,
                         modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>

CheckSha ==
    /\ pc = "sha"
    /\ IF shaOk THEN
          /\ pc' = "header"
          /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                         modCount, entryIdx, edgeCount, assetCount, pos,
                         modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>
       ELSE
          /\ pc' = "reject"
          /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                         modCount, entryIdx, edgeCount, assetCount, pos,
                         modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>

CheckHeader ==
    /\ pc = "header"
    /\ IF /\ modCount >= 1
          /\ modCount <= MaxMods
          /\ entryIdx < modCount
          /\ edgeCount <= MaxEdges
          /\ assetCount <= MaxAssets
          /\ MinHeaderV3 <= payloadSize
       THEN
          /\ pos' = MinHeaderV3
          /\ pc' = "mods"
          /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                         modCount, entryIdx, edgeCount, assetCount,
                         modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>
       ELSE
          /\ pc' = "reject"
          /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                         modCount, entryIdx, edgeCount, assetCount, pos,
                         modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>

ReadMod ==
    /\ pc = "mods"
    /\ IF modIdx = modCount THEN
          /\ pc' = "edges"
          /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                         modCount, entryIdx, edgeCount, assetCount, pos,
                         modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>
       ELSE
          \E itemLen \in 1..4 :
            IF itemLen <= payloadSize - pos THEN
              /\ pos' = pos + itemLen
              /\ modIdx' = modIdx + 1
              /\ UNCHANGED <<pc, fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                             modCount, entryIdx, edgeCount, assetCount,
                             edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>
            ELSE
              /\ pc' = "reject"
              /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                             modCount, entryIdx, edgeCount, assetCount, pos,
                             modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>

ReadEdge ==
    /\ pc = "edges"
    /\ IF edgeIdx = edgeCount THEN
          /\ pc' = "assets"
          /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                         modCount, entryIdx, edgeCount, assetCount, pos,
                         modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>
       ELSE
          \E itemLen \in 1..3 :
            IF itemLen <= payloadSize - pos THEN
              /\ pos' = pos + itemLen
              /\ edgeIdx' = edgeIdx + 1
              /\ UNCHANGED <<pc, fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                             modCount, entryIdx, edgeCount, assetCount,
                             modIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>
            ELSE
              /\ pc' = "reject"
              /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                             modCount, entryIdx, edgeCount, assetCount, pos,
                             modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>

ReadAsset ==
    /\ pc = "assets"
    /\ IF assetIdx = assetCount THEN
          IF pos = payloadSize THEN
            /\ pc' = "accept"
            /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                           modCount, entryIdx, edgeCount, assetCount, pos,
                           modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>
          ELSE
            /\ pc' = "reject"
            /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                           modCount, entryIdx, edgeCount, assetCount, pos,
                           modIdx, edgeIdx, assetIdx, prevKey, seenKeys, allKeysSafe, noDupKeys>>
       ELSE
          \E key \in KeyIds, keySafe \in BOOLEAN, itemLen \in 1..3 :
            LET dup == key \in seenKeys
                orderOk == (assetIdx = 0) \/ (key > prevKey)
            IN
            IF /\ itemLen <= payloadSize - pos
               /\ keySafe
               /\ orderOk
            THEN
              /\ pos' = pos + itemLen
              /\ assetIdx' = assetIdx + 1
              /\ prevKey' = key
              /\ seenKeys' = seenKeys \cup {key}
              /\ noDupKeys' = (noDupKeys /\ ~dup)
              /\ UNCHANGED <<pc, fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                             modCount, entryIdx, edgeCount, assetCount,
                             modIdx, edgeIdx, allKeysSafe>>
            ELSE
              /\ pc' = "reject"
              /\ allKeysSafe' = (allKeysSafe /\ keySafe)
              /\ noDupKeys' = (noDupKeys /\ ~dup)
              /\ UNCHANGED <<fileSize, payloadOff, payloadSize, trailerOk, shaOk,
                             modCount, entryIdx, edgeCount, assetCount, pos,
                             modIdx, edgeIdx, assetIdx, prevKey, seenKeys>>

DoneStutter ==
    /\ pc \in {"accept", "reject"}
    /\ UNCHANGED vars

Next ==
    \/ CheckTrailer
    \/ CheckSha
    \/ CheckHeader
    \/ ReadMod
    \/ ReadEdge
    \/ ReadAsset
    \/ DoneStutter

Spec == Init /\ [][Next]_vars /\ WF_vars(Next)

TypeOK ==
    /\ pc \in {"trailer", "sha", "header", "mods", "edges", "assets", "accept", "reject"}
    /\ trailerOk \in BOOLEAN
    /\ shaOk \in BOOLEAN
    /\ pos \in 0..MaxPayload
    /\ modIdx \in 0..MaxMods
    /\ edgeIdx \in 0..MaxEdges
    /\ assetIdx \in 0..MaxAssets
    /\ seenKeys \subseteq KeyIds
    /\ allKeysSafe \in BOOLEAN
    /\ noDupKeys \in BOOLEAN

CursorInBounds ==
    pc \in {"header", "mods", "edges", "assets", "accept"} => pos <= payloadSize

IntegrityGate ==
    pc \in {"header", "mods", "edges", "assets", "accept"} => (trailerOk /\ shaOk)

AcceptSoundness ==
    pc = "accept" =>
        /\ trailerOk
        /\ shaOk
        /\ pos = payloadSize
        /\ modIdx = modCount
        /\ edgeIdx = edgeCount
        /\ assetIdx = assetCount
        /\ allKeysSafe
        /\ noDupKeys

UnsafeOrDupNeverAccepted ==
    (~allKeysSafe \/ ~noDupKeys \/ ~shaOk \/ ~trailerOk) => pc # "accept"

EventuallyTerminates ==
    <>(pc \in {"accept", "reject"})

====
