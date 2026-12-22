// dyn_huff_lengths (src/core/dyn-compress.c): N symbols, maxbits MINB..MAXB; Kraft equality, limit, used-symbol set, completeness (rc 0 whenever 2^maxbits >= symbols).
#ifndef HEAP
#define HEAP 0
#endif
#include "formal.h"
#include <core/dyn-compress.c>

int main(void)
{
    size_t freq[N];
    uint8_t lens[N];
    int i, maxbits = nondet_int(), rc, nsym = 0;
    unsigned long long kraft = 0;

    ASSUME(maxbits >= MINB && maxbits <= MAXB);
    for (i = 0; i < N; i++) {
        freq[i] = nondet_size_t();
#if HEAP
        ASSUME(i == 0 ? (freq[i] >= ((size_t)1 << 54) && freq[i] < ((size_t)1 << 55)) : freq[i] < FMAX);
#else
        ASSUME(freq[i] < FMAX);
#endif
        if (freq[i])
            nsym++;
    }
    ASSUME(nsym <= (1 << maxbits));
    rc = dyn_huff_lengths(freq, N, maxbits, lens);
    assert(rc == 0);
    for (i = 0; i < N; i++) {
        assert(lens[i] <= maxbits);
        if (nsym >= 2)
            assert((lens[i] != 0) == (freq[i] != 0));
        if (lens[i])
            kraft += 1ull << (maxbits - lens[i]);
    }
    if (nsym >= 2)
        assert(kraft == (1ull << maxbits));
    return 0;
}
