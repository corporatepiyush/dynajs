---- MODULE TarStream ----
EXTENDS Naturals

CONSTANTS BlockSize, MaxSize, MaxEntries, MaxChunk

VARIABLES
    state,
    hdrLen,
    curSize,
    rem,
    padRem,
    hdrValid,
    hasMeta,
    activeEntry,
    bodyDone,
    emitted,
    truncatedSeen

vars == <<state, hdrLen, curSize, rem, padRem, hdrValid, hasMeta, activeEntry, bodyDone, emitted, truncatedSeen>>

PadFor(sz) == (BlockSize - (sz % BlockSize)) % BlockSize

Init ==
    /\ state = "HEADER"
    /\ hdrLen = 0
    /\ curSize = 0
    /\ rem = 0
    /\ padRem = 0
    /\ hdrValid = FALSE
    /\ hasMeta = FALSE
    /\ activeEntry = FALSE
    /\ bodyDone = TRUE
    /\ emitted = 0
    /\ truncatedSeen = FALSE

FeedHeaderPartial ==
    /\ state = "HEADER"
    /\ \E k \in 1..MaxChunk :
        /\ hdrLen + k < BlockSize
        /\ hdrLen' = hdrLen + k
        /\ UNCHANGED <<state, curSize, rem, padRem, hdrValid, hasMeta, activeEntry, bodyDone, emitted, truncatedSeen>>

FeedHeaderZeroBlock ==
    /\ state = "HEADER"
    /\ \E k \in 1..MaxChunk :
        /\ hdrLen + k = BlockSize
        /\ hdrLen' = 0
        /\ hdrValid' = FALSE
        /\ activeEntry' = FALSE
        /\ bodyDone' = TRUE
        /\ IF hasMeta THEN
              /\ state' = "ERROR"
              /\ truncatedSeen' = TRUE
           ELSE
              /\ state' = "EOF"
              /\ truncatedSeen' = truncatedSeen
        /\ UNCHANGED <<curSize, rem, padRem, hasMeta, emitted>>

FeedHeaderInvalid ==
    /\ state = "HEADER"
    /\ \E k \in 1..MaxChunk :
        /\ hdrLen + k = BlockSize
        /\ state' = "ERROR"
        /\ hdrLen' = 0
        /\ hdrValid' = FALSE
        /\ activeEntry' = FALSE
        /\ bodyDone' = TRUE
        /\ UNCHANGED <<curSize, rem, padRem, hasMeta, emitted, truncatedSeen>>

FeedHeaderMeta ==
    /\ state = "HEADER"
    /\ ~hasMeta
    /\ emitted < MaxEntries
    /\ \E k \in 1..MaxChunk, sz \in 1..MaxSize :
        /\ hdrLen + k = BlockSize
        /\ hdrLen' = 0
        /\ curSize' = sz
        /\ rem' = sz
        /\ padRem' = PadFor(sz)
        /\ hdrValid' = TRUE
        /\ activeEntry' = FALSE
        /\ bodyDone' = TRUE
        /\ state' = "META"
        /\ UNCHANGED <<hasMeta, emitted, truncatedSeen>>

FeedMetaValid ==
    /\ state = "META"
    /\ rem > 0
    /\ \E k \in 1..MaxChunk :
        /\ k <= rem
        /\ LET nr == rem - k IN
            /\ rem' = nr
            /\ IF nr = 0 THEN
                  /\ hasMeta' = TRUE
                  /\ state' = IF padRem > 0 THEN "PAD" ELSE "HEADER"
               ELSE
                  /\ hasMeta' = hasMeta
                  /\ state' = "META"
            /\ UNCHANGED <<hdrLen, curSize, padRem, hdrValid, activeEntry, bodyDone, emitted, truncatedSeen>>

FeedMetaMalformed ==
    /\ state = "META"
    /\ rem > 0
    /\ \E k \in 1..MaxChunk :
        /\ k = rem
        /\ rem' = 0
        /\ state' = "ERROR"
        /\ activeEntry' = FALSE
        /\ bodyDone' = TRUE
        /\ UNCHANGED <<hdrLen, curSize, padRem, hdrValid, hasMeta, emitted, truncatedSeen>>

FeedHeaderValid ==
    /\ state = "HEADER"
    /\ emitted < MaxEntries
    /\ \E k \in 1..MaxChunk, sz \in 0..MaxSize :
        /\ hdrLen + k = BlockSize
        /\ hdrLen' = 0
        /\ curSize' = sz
        /\ rem' = sz
        /\ padRem' = PadFor(sz)
        /\ hdrValid' = TRUE
        /\ hasMeta' = FALSE
        /\ activeEntry' = (sz > 0)
        /\ bodyDone' = (sz = 0)
        /\ emitted' = emitted + 1
        /\ state' = IF sz > 0 THEN "DATA" ELSE "HEADER"
        /\ UNCHANGED <<truncatedSeen>>

BodyCancel ==
    /\ state = "DATA"
    /\ activeEntry
    /\ ~bodyDone
    /\ bodyDone' = TRUE
    /\ UNCHANGED <<state, hdrLen, curSize, rem, padRem, hdrValid, hasMeta, activeEntry, emitted, truncatedSeen>>

FeedData ==
    /\ state = "DATA"
    /\ rem > 0
    /\ \E k \in 1..MaxChunk :
        /\ k <= rem
        /\ LET nr == rem - k IN
            /\ rem' = nr
            /\ IF nr = 0 THEN
                  /\ activeEntry' = FALSE
                  /\ bodyDone' = TRUE
                  /\ state' = IF padRem > 0 THEN "PAD" ELSE "HEADER"
               ELSE
                  /\ activeEntry' = activeEntry
                  /\ bodyDone' = bodyDone
                  /\ state' = "DATA"
            /\ UNCHANGED <<hdrLen, curSize, padRem, hdrValid, hasMeta, emitted, truncatedSeen>>

FeedPad ==
    /\ state = "PAD"
    /\ padRem > 0
    /\ \E k \in 1..MaxChunk :
        /\ k <= padRem
        /\ LET np == padRem - k IN
            /\ padRem' = np
            /\ state' = IF np = 0 THEN "HEADER" ELSE "PAD"
            /\ UNCHANGED <<hdrLen, curSize, rem, hdrValid, hasMeta, activeEntry, bodyDone, emitted, truncatedSeen>>

UpstreamEOFClean ==
    /\ state = "HEADER"
    /\ hdrLen = 0
    /\ ~hasMeta
    /\ state' = "EOF"
    /\ hdrValid' = FALSE
    /\ activeEntry' = FALSE
    /\ bodyDone' = TRUE
    /\ UNCHANGED <<hdrLen, curSize, rem, padRem, hasMeta, emitted, truncatedSeen>>

UpstreamEOFTruncated ==
    /\ \/ (state = "HEADER" /\ (hdrLen > 0 \/ hasMeta))
       \/ state = "META"
       \/ state = "DATA"
       \/ state = "PAD"
    /\ truncatedSeen' = TRUE
    /\ state' = "ERROR"
    /\ activeEntry' = FALSE
    /\ bodyDone' = TRUE
    /\ UNCHANGED <<hdrLen, curSize, rem, padRem, hdrValid, hasMeta, emitted>>

IterReturn ==
    /\ state \in {"HEADER", "META", "DATA", "PAD"}
    /\ state' = "EOF"
    /\ hdrLen' = 0
    /\ rem' = 0
    /\ padRem' = 0
    /\ hdrValid' = FALSE
    /\ hasMeta' = FALSE
    /\ activeEntry' = FALSE
    /\ bodyDone' = TRUE
    /\ UNCHANGED <<curSize, emitted, truncatedSeen>>

DoneStutter ==
    /\ state \in {"EOF", "ERROR"}
    /\ UNCHANGED vars

Next ==
    \/ FeedHeaderPartial
    \/ FeedHeaderZeroBlock
    \/ FeedHeaderInvalid
    \/ FeedHeaderMeta
    \/ FeedMetaValid
    \/ FeedMetaMalformed
    \/ FeedHeaderValid
    \/ BodyCancel
    \/ FeedData
    \/ FeedPad
    \/ UpstreamEOFClean
    \/ UpstreamEOFTruncated
    \/ IterReturn
    \/ DoneStutter

Spec == Init /\ [][Next]_vars

TypeOK ==
    /\ state \in {"HEADER", "META", "DATA", "PAD", "EOF", "ERROR"}
    /\ hdrLen \in 0..(BlockSize - 1)
    /\ curSize \in 0..MaxSize
    /\ rem \in 0..MaxSize
    /\ padRem \in 0..(BlockSize - 1)
    /\ hdrValid \in BOOLEAN
    /\ hasMeta \in BOOLEAN
    /\ activeEntry \in BOOLEAN
    /\ bodyDone \in BOOLEAN
    /\ emitted \in 0..MaxEntries
    /\ truncatedSeen \in BOOLEAN

HeaderValidBeforeEmit ==
    (state \in {"META", "DATA", "PAD"} \/ activeEntry) => hdrValid

ExactByteAccounting ==
    /\ (state \in {"META", "DATA"}) => (rem > 0 /\ padRem = PadFor(curSize))
    /\ (state = "PAD") => (rem = 0 /\ padRem > 0 /\ padRem <= PadFor(curSize))
    /\ (state = "HEADER") => (rem = 0 /\ padRem = 0)
    /\ (state = "EOF") => (hdrLen = 0 /\ rem = 0 /\ padRem = 0 /\ ~hasMeta)

NoTruncatedAccept ==
    truncatedSeen => state # "EOF"

SingleActiveEntry ==
    /\ activeEntry => (state = "DATA" /\ rem > 0)
    /\ (state \in {"HEADER", "META", "PAD", "EOF", "ERROR"}) => (~activeEntry /\ bodyDone)

====
