// asn1 der_int_from_decimal (src/modules/asn1/asn1-der.c): up to 3 decimal digits with optional sign gives the same bytes as der_int_bytes of the value.
// formal: unwind=12
// formal: esbmc-unwind=12
// formal: define=CONFIG_NATIVE_MODULES CONFIG_NATIVE_MODULE_ASN1
// formal: src=src/modules/asn1/asn1-der.c
// formal: timeout=300
#include "formal.h"
#include "asn1-internal.h"

int ab_write(ab_t* b, const uint8_t* p, size_t n)
{
    (void)b;
    (void)p;
    (void)n;
    return 0;
}

int main(void)
{
    char s[6];
    uint8_t content[ASN1_MAX_BIGINT_BYTES], ref[8];
    int clen = -1, rc, rn, neg = 0, i, nd;
    int64_t v = 0;
    size_t first;

    nd = nondet_int();
    ASSUME(nd >= 0 && nd <= 3);
    neg = nondet_int();
    ASSUME(neg == 0 || neg == 1);
    first = 0;
    if (neg)
        s[first++] = '-';
    for (i = 0; i < nd; i++) {
        s[first + i] = nondet_char();
        ASSUME(s[first + i] >= '0' && s[first + i] <= '9');
        v = v * 10 + (s[first + i] - '0');
    }
    s[first + nd] = '\0';
    if (neg)
        v = -v;
    rc = der_int_from_decimal(NULL, s, content, &clen);
    assert(rc == 0);
    rn = der_int_bytes(v, ref);
    assert(clen == rn);
    assert(memcmp(content, ref, (size_t)rn) == 0);
    return 0;
}
