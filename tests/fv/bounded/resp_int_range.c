// resp_int, 17..20 digits (16 fixed digits of INT64_MAX, then 1..4 symbolic) with an optional sign: the int64 range edges (INT64_MIN, INT64_MAX, one past).
// formal: unwind=22
// formal: esbmc-unwind=22
// formal: timeout=300
#include "formal.h"
#include <core/dyn-resp.c>

int main(void)
{
    static const char pre[] = "9223372036854775";
    uint8_t b[24];
    size_t n = 0, k = nondet_size_t(), i, len;
    int64_t v = 0x5a5a, want;
    int rc, neg = nondet_int(), inrange;
    __int128 acc = 0;

    ASSUME(k >= 1 && k <= 4 && (neg == 0 || neg == 1));
    if (neg)
        b[n++] = '-';
    for (i = 0; i < 16; i++)
        b[n++] = (uint8_t)pre[i];
    for (i = 0; i < k; i++) {
        b[n] = nondet_uint8_t();
        ASSUME(b[n] >= '0' && b[n] <= '9');
        n++;
    }
    len = n;
    rc = resp_int(b, 0, len, &v);
    for (i = neg; i < len; i++)
        acc = acc * 10 + (b[i] - '0');
    inrange = neg ? (-acc >= (__int128)INT64_MIN) : (acc <= (__int128)INT64_MAX);
    if (inrange) {
        assert(rc == DYN_RESP_OK);
        want = neg ? (int64_t)(-acc) : (int64_t)acc;
        assert(v == want);
    } else {
        assert(rc == DYN_RESP_E_INT);
        assert(v == 0x5a5a);
    }
    return 0;
}
