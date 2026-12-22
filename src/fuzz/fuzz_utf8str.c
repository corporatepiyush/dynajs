#include "dyn-utf8step.h"
#include "dyn-textdec.h"
#include "utf8str_model.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char* m)
{
    fprintf(stderr, "fuzz_utf8str: %s\n", m);
    abort();
}

static size_t step_decode(const uint8_t* b, size_t n, int wtf8, uint16_t* out)
{
    const uint8_t *p = b, *end = b + n, *next;
    size_t m = 0;
    while (p < end) {
        uint32_t c = dyn_utf8_next(p, end, wtf8, &next);
        if (next <= p || next > end)
            die("no progress or a read past the end");
        if (c > 0x10FFFF)
            die("scalar above U+10FFFF");
        if (c >= 0x10000) {
            out[m++] = (uint16_t)(0xD800 | ((c - 0x10000) >> 10));
            out[m++] = (uint16_t)(0xDC00 | ((c - 0x10000) & 0x3FF));
        } else
            out[m++] = (uint16_t)c;
        p = next;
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

static int well_formed16(const uint16_t* u, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (u[i] >= 0xD800 && u[i] <= 0xDBFF) {
            if (i + 1 >= n || u[i + 1] < 0xDC00 || u[i + 1] > 0xDFFF)
                return 0;
            i++;
        } else if (u[i] >= 0xDC00 && u[i] <= 0xDFFF)
            return 0;
    }
    return 1;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    uint16_t *got = NULL, *want = NULL, *ref = NULL, *back = NULL;
    uint8_t* re = NULL;
    size_t k, w, r, k2;
    int wtf8;
    const uint8_t* b;
    size_t n;

    if (size < 1 || size > (1u << 22))
        return 0;
    wtf8 = data[0] & 1;
    b = data + 1;
    n = size - 1;
    got = (uint16_t*)calloc(n + 1, sizeof(uint16_t));
    want = (uint16_t*)calloc(n + 1, sizeof(uint16_t));
    ref = (uint16_t*)calloc(dyn_textdec_max_out(n) + 1, sizeof(uint16_t));
    re = (uint8_t*)calloc(n + 2, 3);
    back = (uint16_t*)calloc(n + 2, 3 * sizeof(uint16_t));
    if (!got || !want || !ref || !re || !back)
        goto out;
    k = step_decode(b, n, wtf8, got);
    if (k > n)
        die("more units than input bytes");
    w = u8m_decode(b, n, wtf8, want);
    if (w != k || memcmp(got, want, k * sizeof(uint16_t)))
        die("dyn_utf8_next differs from the interval model");
    if (wtf8) {
        if (dyn_wtf8_decode(b, n, ref) != k || memcmp(ref, got, k * sizeof(uint16_t)))
            die("dyn_utf8_next (wtf8) differs from dyn_wtf8_decode");
    } else {
        if (!has_surrogate(b, n)) {
            if (dyn_wtf8_decode(b, n, ref) != k || memcmp(ref, got, k * sizeof(uint16_t)))
                die("strict dyn_utf8_next differs from dyn_wtf8_decode on input without encoded surrogates");
        }
        if (!well_formed16(got, k))
            die("strict decode produced a lone surrogate");
    }
    r = encode(got, k, re);
    k2 = step_decode(re, r, wtf8, back);
    if (k2 != k || memcmp(back, got, k * sizeof(uint16_t)))
        die("decode(encode(decode(x))) != decode(x)");
out:
    free(got);
    free(want);
    free(ref);
    free(re);
    free(back);
    return 0;
}
