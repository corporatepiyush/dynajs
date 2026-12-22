// dyn_huff_lengths, 4 symbols with one frequency at 2^54 or more and the rest below 64 (binary-heap path), maxbits 2..4.
// formal: deep=1
// formal: unwind=8
// formal: esbmc-unwind=8
// formal: define=N=4 MINB=2 MAXB=3 FMAX=64 HEAP=1
// formal: timeout=300
#include "huff_lengths.inc"
