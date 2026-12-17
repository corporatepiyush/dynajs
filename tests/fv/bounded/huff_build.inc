// dyn_huff_build (src/core/dyn-compress.c): N code lengths in LO..15; returned slack equals 2^15 minus the Kraft sum, table entries name a symbol of their own length.
#ifndef HI
#define HI DYN_MAXBITS
#endif
#include "formal.h"
#include <core/dyn-compress.c>

int main(void)
{
    short length[N];
    dyn_huff_t h;
    int i, rc, any = 0;
    long kraft = 0;
    unsigned t = nondet_uint(), ent;

    for (i = 0; i < N; i++) {
        length[i] = nondet_short();
        ASSUME(length[i] == 0 || (length[i] >= LO && length[i] <= HI));
        if (length[i]) {
            any = 1;
            kraft += 1L << (DYN_MAXBITS - length[i]);
        }
    }
    rc = dyn_huff_build(&h, length, N);
    if (!any) {
        assert(rc == 0);
        return 0;
    }
    if (kraft > (1L << DYN_MAXBITS)) {
        assert(rc < 0);
        return 0;
    }
    assert(rc == (int)((1L << DYN_MAXBITS) - kraft));
    ASSUME(t < DYN_ROOT_SIZE);
    ent = h.table[t];
    if (ent) {
        assert((ent & 15u) >= 1 && (ent & 15u) <= DYN_ROOT);
        assert((ent >> 4) < N);
        assert(length[ent >> 4] == (short)(ent & 15u));
    }
    return 0;
}
