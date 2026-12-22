// dyn_resp_canon (src/core/dyn-resp.c): 1..4 bytes over the RESP alphabet; no write past dyn_resp_canon_cap(n), result within the declared limit.
// formal: deep=1
// formal: unwind=6
// formal: esbmc-unwind=6
// formal: timeout=300
#include "formal.h"
#include <core/dyn-resp.c>

#ifndef NMAX
#define NMAX 4
#endif

static int in_alpha(uint8_t c)
{
    static const char a[] = "*$%|~.?;:+-\r\n012_";
    size_t k;
    for (k = 0; k + 1 < sizeof a; k++)
        if (c == (uint8_t)a[k])
            return 1;
    return 0;
}

int main(void)
{
    uint8_t in[NMAX], *out;
    size_t n = nondet_size_t(), cap, outlen = 0, i, lim;
    int rc;

    ASSUME(n >= 1 && n <= NMAX);
    for (i = 0; i < NMAX; i++) {
        in[i] = nondet_uint8_t();
        ASSUME(in_alpha(in[i]));
    }
    cap = dyn_resp_canon_cap(n);
    out = (uint8_t*)malloc(cap);
    ASSUME(out != NULL);
    rc = dyn_resp_canon(in, n, out, cap, &outlen);
    assert(rc == DYN_RESP_OK || rc == DYN_RESP_E_SYNTAX || rc == DYN_RESP_E_TOOBIG || rc == DYN_RESP_E_DEPTH);
    if (rc == DYN_RESP_OK) {
        lim = (n + n / 1024 + 51) & ~(size_t)3;
        assert(outlen <= lim);
    }
    free(out);
    return 0;
}
