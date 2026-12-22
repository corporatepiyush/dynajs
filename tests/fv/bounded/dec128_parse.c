// dyn_bson_dec128_from_string (src/core/bson/bson-dec128.c): 1..2 mantissa digits, optional dot, optional exponent from a table (clamp edges 6111..6112, -6176..-6177); verdicts and to_string/from_string fixed point.
// formal: deep=1
// formal: unwind=40
// formal: esbmc-unwind=40
// formal: timeout=600
#include "formal.h"
#include <core/bson/bson-dec128.c>

int main(void)
{
    static const char* const ex[] = { "", "E0", "E6112", "E6144", "E-6177", "E-99999" };
    char s[32];
    uint8_t d1[16], d2[16];
    char txt[48];
    size_t n = 0, i, nd = nondet_size_t(), dot = nondet_size_t(), xi = nondet_size_t();
    int rc, len, neg = nondet_int();

    ASSUME(nd >= 1 && nd <= 2 && dot <= nd + 1 && xi < 6);
    if (neg)
        s[n++] = '-';
    for (i = 0; i < nd; i++) {
        if (i == dot)
            s[n++] = '.';
        s[n] = nondet_char();
        ASSUME(s[n] >= '0' && s[n] <= '9');
        n++;
    }
    if (dot == nd)
        s[n++] = '.';
    memcpy(s + n, ex[xi], strlen(ex[xi]));
    n += strlen(ex[xi]);
    rc = dyn_bson_dec128_from_string(s, n, d1);
    assert(rc == 0 || rc == -1 || rc == -2 || rc == -3);
    if (rc == 0) {
        len = dyn_bson_dec128_to_string(d1, txt, sizeof txt);
        assert(len >= 1);
        rc = dyn_bson_dec128_from_string(txt, (size_t)len, d2);
        assert(rc == 0);
        assert(memcmp(d1, d2, 16) == 0);
    }
    return 0;
}
