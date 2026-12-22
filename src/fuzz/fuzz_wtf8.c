#include "dyn-textdec.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char* m)
{
    fprintf(stderr, "fuzz_wtf8: %s\n", m);
    abort();
}

static int strict;

static size_t seq_len(uint8_t b)
{
    return b >= 0xC0 && b <= 0xDF ? 2 : b >= 0xE0 && b <= 0xEF ? 3 : b >= 0xF0 && b <= 0xF7 ? 4 : 0;
}

static uint32_t fill(const uint8_t* b, size_t L, size_t k, uint8_t cont)
{
    uint32_t c = b[0] & (k == 2 ? 0x1F : k == 3 ? 0x0F : 0x07);
    size_t j;
    for (j = 1; j < k; j++)
        c = c * 64 + ((j < L ? b[j] : cont) & 63);
    return c;
}

static int prefix_ok(const uint8_t* b, size_t L, size_t k)
{
    static const uint32_t lo[5] = { 0, 0, 0x80, 0x800, 0x10000 }, hi[5] = { 0, 0, 0x7FF, 0xFFFF, 0x10FFFF };
    size_t j;
    uint32_t a, z;
    for (j = 1; j < L; j++)
        if (b[j] < 0x80 || b[j] > 0xBF)
            return 0;
    a = fill(b, L, k, 0x80);
    z = fill(b, L, k, 0xBF);
    if (strict && k == 3 && a >= 0xD800 && z <= 0xDFFF)
        return 0;
    return z >= lo[k] && a <= hi[k];
}

static size_t model(const uint8_t* b, size_t n, uint16_t* o);

static size_t model_utf8(const uint8_t* b, size_t n, uint16_t* o)
{
    size_t m;
    strict = 1;
    m = model(b, n, o);
    strict = 0;
    return m;
}

static size_t model(const uint8_t* b, size_t n, uint16_t* o)
{
    size_t i = 0, m = 0;
    while (i < n) {
        size_t k = seq_len(b[i]), L = 1;
        uint32_t c;
        if (b[i] < 0x80) {
            o[m++] = b[i++];
            continue;
        }
        if (!k || !prefix_ok(b + i, 1, k)) {
            o[m++] = 0xFFFD;
            i++;
            continue;
        }
        while (L < k && i + L < n && prefix_ok(b + i, L + 1, k))
            L++;
        if (L < k) {
            o[m++] = 0xFFFD;
            i += L;
            continue;
        }
        c = fill(b + i, k, k, 0);
        i += k;
        if (c >= 0x10000) {
            o[m++] = (uint16_t)(0xD800 | ((c - 0x10000) >> 10));
            o[m++] = (uint16_t)(0xDC00 | ((c - 0x10000) & 0x3FF));
        } else
            o[m++] = (uint16_t)c;
    }
    return m;
}

static size_t encode(const uint16_t* u, size_t n, uint8_t* o)
{
    size_t i, m = 0;
    for (i = 0; i < n; i++) {
        uint32_t c = u[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (u[i + 1] - 0xDC00);
            i++;
        }
        if (c < 0x80)
            o[m++] = (uint8_t)c;
        else if (c < 0x800) {
            o[m++] = (uint8_t)(0xC0 | (c >> 6));
            o[m++] = (uint8_t)(0x80 | (c & 63));
        } else if (c < 0x10000) {
            o[m++] = (uint8_t)(0xE0 | (c >> 12));
            o[m++] = (uint8_t)(0x80 | ((c >> 6) & 63));
            o[m++] = (uint8_t)(0x80 | (c & 63));
        } else {
            o[m++] = (uint8_t)(0xF0 | (c >> 18));
            o[m++] = (uint8_t)(0x80 | ((c >> 12) & 63));
            o[m++] = (uint8_t)(0x80 | ((c >> 6) & 63));
            o[m++] = (uint8_t)(0x80 | (c & 63));
        }
    }
    return m;
}

static int has_surrogate(const uint8_t* b, size_t n)
{
    size_t i;
    for (i = 0; i + 1 < n; i++)
        if (b[i] == 0xED && b[i + 1] >= 0xA0 && b[i + 1] <= 0xBF)
            return 1;
    return 0;
}

static void check_bytes(const uint8_t* b, size_t n)
{
    uint16_t *got, *want, *td, *back;
    uint8_t* re;
    size_t k, w, r, k2;
    if (n > (1u << 24))
        return;
    got = (uint16_t*)malloc((n + 1) * sizeof(uint16_t));
    want = (uint16_t*)malloc((n + 1) * sizeof(uint16_t));
    td = (uint16_t*)malloc((n + 1) * sizeof(uint16_t));
    re = (uint8_t*)malloc(3 * n + 1);
    back = (uint16_t*)malloc((3 * n + 1) * sizeof(uint16_t));
    if (!got || !want || !td || !re || !back)
        goto out;
    k = dyn_wtf8_decode(b, n, NULL);
    if (k > n)
        die("more units than input bytes");
    if (dyn_wtf8_decode(b, n, got) != k)
        die("count pass and decode pass disagree");
    w = model(b, n, want);
    if (w != k || memcmp(got, want, k * sizeof(uint16_t)))
        die("decode differs from the interval model");
    if (!has_surrogate(b, n)) {
        size_t t = model_utf8(b, n, td);
        if (t != k || memcmp(td, got, k * sizeof(uint16_t)))
            die("decode differs from the strict UTF-8 model on surrogate-free input");
    }
    r = encode(got, k, re);
    k2 = dyn_wtf8_decode(re, r, back);
    if (k2 != k || memcmp(back, got, k * sizeof(uint16_t)))
        die("decode(encode(decode(x))) != decode(x)");
out:
    free(got);
    free(want);
    free(td);
    free(re);
    free(back);
}

static void check_units(const uint8_t* b, size_t n)
{
    size_t u = n / 2, i, m, k;
    uint16_t *s, *back;
    uint8_t* e;
    if (u > (1u << 24))
        return;
    s = (uint16_t*)malloc((u + 1) * sizeof(uint16_t));
    e = (uint8_t*)malloc(3 * u + 1);
    back = (uint16_t*)malloc((3 * u + 1) * sizeof(uint16_t));
    if (!s || !e || !back)
        goto out;
    for (i = 0; i < u; i++) {
        uint16_t v = (uint16_t)(b[2 * i] | (b[2 * i + 1] << 8));
        if ((b[2 * i + 1] & 0xF0) == 0x10)
            v = (uint16_t)(0xD800 | (v & 0x7FF));
        s[i] = v;
    }
    m = encode(s, u, e);
    k = dyn_wtf8_decode(e, m, back);
    if (k != u || memcmp(back, s, u * sizeof(uint16_t)))
        die("UTF-16 -> WTF-8 -> UTF-16 is not the identity");
    if (dyn_wtf8_decode(e, m, NULL) != k)
        die("count pass differs on well-formed WTF-8");
out:
    free(s);
    free(e);
    free(back);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size < 1 || size > (1u << 16))
        return 0;
    if (data[0] & 1)
        check_units(data + 1, size - 1);
    else
        check_bytes(data + 1, size - 1);
    return 0;
}
