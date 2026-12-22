// dyn_resp_canon (src/core/dyn-resp.c): 1..2 tokens of 14 RESP shapes; no write past dyn_resp_canon_cap(n), result within the declared limit.
// formal: deep=1
// formal: unwind=18
// formal: esbmc-unwind=18
// formal: timeout=300
#include "formal.h"
#include <core/dyn-resp.c>

#ifndef K
#define K 2
#endif
#ifndef MAXN
#define MAXN 24
#endif

static size_t tok(size_t ix, uint8_t* o)
{
    static const char* const t[] = {
        "+a\r\n", ":1\r\n", "*?\r\n", "%?\r\n", "|?\r\n", "$?\r\n", ";1\r\nx\r\n", ";0\r\n", ".\r\n", "*2\r\n", "$1\r\nx\r\n", "~?\r\n", "$-1\r\n", ">0\r\n",
    };
    const char* s = t[ix];
    size_t n = strlen(s);
    memcpy(o, s, n);
    return n;
}

int main(void)
{
    uint8_t in[MAXN], *out;
    size_t n = 0, cap, outlen = 0, ix, k, lim, kk = nondet_size_t();
    int rc;

    ASSUME(kk >= 1 && kk <= K);
    for (k = 0; k < kk; k++) {
        ix = nondet_size_t();
        ASSUME(ix < 14);
        n += tok(ix, in + n);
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
