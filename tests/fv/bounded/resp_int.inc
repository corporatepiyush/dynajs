// resp_int (src/core/dyn-resp.c): verdict, range and value against an __int128 reference; DIGITS=1 restricts the bytes to digits.
#include "formal.h"
#include <core/dyn-resp.c>

#ifndef MAXLEN
#define MAXLEN 6
#endif

int main(void)
{
    uint8_t b[MAXLEN + 1];
    size_t len = nondet_size_t(), s = nondet_size_t(), e = nondet_size_t(), i;
    int64_t v = 0x5a5a, want;
    int rc, neg = 0, bad = 0, any = 0, inrange;
    __int128 acc = 0;

    ASSUME(len <= MAXLEN);
    ASSUME(s <= e && e <= len);
    for (i = 0; i < sizeof b; i++) {
        b[i] = nondet_uint8_t();
#if DIGITS
        ASSUME((b[i] >= '0' && b[i] <= '9') || (i == s && (b[i] == '-' || b[i] == '+')));
#endif
    }

    rc = resp_int(b, s, e, &v);

    i = s;
    if (i < e && (b[i] == '-' || b[i] == '+')) {
        neg = b[i] == '-';
        i++;
    }
    for (; i < e; i++) {
        if (b[i] < '0' || b[i] > '9')
            bad = 1;
        else
            acc = acc * 10 + (b[i] - '0');
        any = 1;
    }
    inrange = neg ? (-acc >= (__int128)INT64_MIN) : (acc <= (__int128)INT64_MAX);

    assert(rc == DYN_RESP_OK || rc == DYN_RESP_E_SYNTAX || rc == DYN_RESP_E_INT);
    if (!any)
        assert(rc == DYN_RESP_E_SYNTAX);
    else if (!bad && inrange) {
        assert(rc == DYN_RESP_OK);
        want = neg ? (int64_t)(-acc) : (int64_t)acc;
        assert(v == want);
    } else if (!bad)
        assert(rc == DYN_RESP_E_INT);
    else
        assert(rc != DYN_RESP_OK);
    if (rc != DYN_RESP_OK)
        assert(v == 0x5a5a);
    return 0;
}
