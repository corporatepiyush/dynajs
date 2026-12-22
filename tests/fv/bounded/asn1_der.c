// asn1 der_ident, der_length, der_int_bytes (src/modules/asn1/asn1-der.c): decode of the emitted bytes gives back the input and is minimal.
// formal: unwind=12
// formal: esbmc-unwind=12
// formal: define=CONFIG_NATIVE_MODULES CONFIG_NATIVE_MODULE_ASN1
// formal: src=src/modules/asn1/asn1-der.c
// formal: timeout=300
#include "formal.h"
#include "asn1-internal.h"

static uint8_t sink[16];
static size_t sunk;

int ab_write(ab_t* b, const uint8_t* p, size_t n)
{
    (void)b;
    assert(n <= sizeof sink);
    memcpy(sink, p, n);
    sunk = n;
    return 0;
}

static void h_ident(void)
{
    ab_t b;
    int cls = nondet_int(), con = nondet_int(), rc;
    uint32_t tag = nondet_uint32_t(), low;
    uint64_t v = 0;
    size_t i;

    ASSUME(cls >= 0 && cls <= 3 && (con == 0 || con == 1));
    ab_init(&b);
    rc = der_ident(&b, cls, con, tag);
    assert(rc == 0 && sunk >= 1);
    assert((sink[0] >> 6) == cls && ((sink[0] >> 5) & 1) == con);
    low = sink[0] & 0x1fu;
    if (tag < 31) {
        assert(sunk == 1 && low == tag);
        return;
    }
    assert(low == 31 && sunk >= 2 && sunk <= 6);
    assert(sink[1] != 0x80);
    for (i = 1;; i++) {
        assert(i < sunk);
        v = (v << 7) | (sink[i] & 0x7fu);
        if (!(sink[i] & 0x80u))
            break;
    }
    assert(i + 1 == sunk && v == tag);
}

static void h_length(void)
{
    ab_t b;
    size_t n = nondet_size_t(), v = 0, k, i;
    int rc;

    ab_init(&b);
    rc = der_length(&b, n);
    assert(rc == 0 && sunk >= 1);
    if (n < 128) {
        assert(sunk == 1 && sink[0] == n);
        return;
    }
    assert(sink[0] & 0x80u);
    k = sink[0] & 0x7fu;
    assert(k >= 1 && k <= 8 && sunk == 1 + k && sink[1] != 0);
    for (i = 0; i < k; i++)
        v = (v << 8) | sink[1 + i];
    assert(v == n);
}

static void h_int_bytes(void)
{
    int64_t v = nondet_int64_t(), r;
    uint8_t out[8];
    uint64_t u;
    int n, i;

    n = der_int_bytes(v, out);
    assert(n >= 1 && n <= 8);
    u = (out[0] & 0x80u) ? ~(uint64_t)0 : 0;
    for (i = 0; i < n; i++)
        u = (u << 8) | out[i];
    memcpy(&r, &u, sizeof r);
    assert(r == v);
    if (n > 1) {
        assert(!(out[0] == 0x00 && !(out[1] & 0x80u)));
        assert(!(out[0] == 0xff && (out[1] & 0x80u)));
    }
}

int main(void)
{
    switch (nondet_uint8_t() % 3) {
    case 0:
        h_ident();
        break;
    case 1:
        h_length();
        break;
    default:
        h_int_bytes();
        break;
    }
    return 0;
}
