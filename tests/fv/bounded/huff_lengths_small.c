// dyn_huff_lengths, 4 symbols with frequencies below 2^8 (sorted-queue path), maxbits 2..4 so the length limiter runs.
// formal: deep=1
// formal: unwind=8
// formal: esbmc-unwind=8
// formal: define=N=4 MINB=2 MAXB=3 FMAX=64
// formal: timeout=300
#include "huff_lengths.inc"
