#include "common.h"
#include "core/simdk/simdk-scalar.c"
#include "core/dyn-codec.h"

simd_t simd;

#define MAXB 7

void h_uvarint_round(void)
{
    uint64_t x = nondet_u64(), y = 0;
    uint8_t o[DYN_CODEC_VARINT_MAX];
    size_t k = dyn_codec_put_uvarint(x, o);
    __CPROVER_assert(k >= 1 && k <= DYN_CODEC_VARINT_MAX, "uvarint length bound");
    __CPROVER_assert(dyn_codec_uvarint(o, k, &y) == (int)k && y == x, "uvarint round trip");
    __CPROVER_assert(dyn_codec_uvarint(o, k - 1, &y) == 0, "short buffer asks for more");
}

void h_varint_round(void)
{
    int64_t x = nondet_i64(), y = 0;
    uint8_t o[DYN_CODEC_VARINT_MAX];
    size_t k = dyn_codec_put_varint(x, o);
    __CPROVER_assert(k >= 1 && k <= DYN_CODEC_VARINT_MAX, "varint length bound");
    __CPROVER_assert(dyn_codec_varint(o, k, &y) == (int)k && y == x, "varint round trip");
}

void h_uvarint_read(void)
{
    FV_BUF(b, n, 11);
    uint64_t y = 1, z = 0;
    uint8_t o[DYN_CODEC_VARINT_MAX];
    int r = dyn_codec_uvarint(b, n, &y);
    size_t k;
    __CPROVER_assert(r <= (int)n && r >= -(int)DYN_CODEC_VARINT_MAX - 1, "result inside the buffer and error range");
    if (r > 0) {
        __CPROVER_assert(r <= DYN_CODEC_VARINT_MAX, "decoded length bound");
        {
            unsigned __int128 acc = 0;
            int q;
            for (q = 0; q < DYN_CODEC_VARINT_MAX; q++)
                if (q < r)
                    acc |= (unsigned __int128)(b[q] & 0x7f) << (7 * q);
            __CPROVER_assert(acc == (unsigned __int128)y, "decoded value is exact, never truncated");
        }
        __CPROVER_assert(b[r - 1] < 0x80, "stops at the first byte without continuation");
        k = dyn_codec_put_uvarint(y, o);
        __CPROVER_assert(k <= (size_t)r, "canonical form is never longer");
        __CPROVER_assert(dyn_codec_uvarint(o, k, &z) == (int)k && z == y, "decode then encode then decode is stable");
        if (k == (size_t)r)
            __CPROVER_assert(memcmp(o, b, k) == 0, "an input as long as the canonical form is the canonical form");
    } else if (r == 0)
        __CPROVER_assert(y == 0, "need-more leaves zero");
}

void h_b64_round(void)
{
    FV_BUF(b, n, MAXB);
    size_t cap = dyn_codec_base64_encode_cap(n);
    char* e = malloc(cap ? cap : 1);
    uint8_t* d = malloc(n ? n : 1);
    size_t el, dl;
    __CPROVER_assume(e && d);
    el = simd_scalar_base64_encode(b, n, e);
    __CPROVER_assert(el == cap, "encode fills exactly the cap");
    dl = simd_scalar_base64_decode(e, el, d);
    __CPROVER_assert(dl == n && memcmp(d, b, n) == 0, "base64 round trip");
    free(e);
    free(d);
}

void h_b64_decode(void)
{
    FV_BUF(b, n, MAXB + 1);
    size_t cap = dyn_codec_base64_decode_cap(n);
    uint8_t* d = malloc(cap ? cap : 1);
    size_t r;
    __CPROVER_assume(d != NULL);
    r = simd_scalar_base64_decode((const char*)b, n, d);
    if (r != SIZE_MAX)
        __CPROVER_assert(r <= cap, "decoded length within the cap");
    free(d);
}
