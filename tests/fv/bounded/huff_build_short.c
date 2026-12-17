// dyn_huff_build, 2 lengths in 1..3 (table fill loops of up to 256 steps).
// formal: deep=1
// formal: unwind=260
// formal: esbmc-unwind=260
// formal: define=N=2 LO=1 HI=3
// formal: timeout=300
#include "huff_build.inc"
