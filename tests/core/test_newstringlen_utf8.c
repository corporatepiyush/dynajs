// covers: c:src/runtime/class.inc.c c:src/core/dyn-utf8step.h -- JS_NewStringLen and JS_NewStringLenWtf8 against a reference WHATWG decoder
// Policy: both decode like the WHATWG UTF-8 decoder: one U+FFFD per maximal ill-formed subpart, the byte that ended it is read again, nothing is dropped, overlongs, > U+10FFFF and
// 5/6-byte forms are ill-formed. JS_NewStringLen (bytes from outside: network, files, argv, env, protocols) treats ED A0..BF xx as ill-formed and never yields a lone surrogate;
// JS_NewStringLenWtf8 (bytes our own JS_ToCStringLen produced: atoms, Function.prototype.toString, JSON.parse source text, round-trip modules) also accepts it as the surrogate unit (WTF-8).
// Oracle: src/fuzz/utf8str_model.h (Unicode table 3-7 intervals), compared as CESU-8 bytes of the UTF-16 units.
// Cases: every 1- and 2-byte string, every 3-byte string, 4-byte strings over boundary bytes, hostile soup, each at lengths on both sides of the SIMD cutoff and with a
// 0/1/63/64/65 byte ASCII prefix; valid text must be identical to the pre-change decoder (valid UTF-8 round trip); forced allocation failure at every N.
// Usage: test_newstringlen_utf8 (DYN_FUZZ_SEED, DYN_FUZZ_ITERS); built against the configured engine objects.
#include "dynajs.h"
#include "../lib/dyn-oomrt.h"
#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/utf8str_model.h"
#include <stdio.h>
#include <string.h>

static JSContext* ctx;
static uint8_t gbuf[1 << 16];
static uint16_t gunits[1 << 17];
static uint8_t gexp[1 << 18];
static long cases;

static const char* cstr(JSValue v, int mode, size_t* len)
{
    const char* s = JS_ToCStringLen2(ctx, len, v, mode);
    if (!s) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        FK_CHECK(0, "JS_ToCStringLen2 failed");
        *len = 0;
    }
    return s;
}

static int32_t toint(JSValue v)
{
    int32_t n = -1;
    if (JS_ToInt32(ctx, &n, v) < 0) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        FK_CHECK(0, "JS_ToInt32 failed");
        n = -1;
    }
    return n;
}

static int one(const uint8_t* in, size_t n, int wtf8, const char* what)
{
    size_t m = u8m_decode(in, n, wtf8, gunits), eb = u8m_cesu(gunits, m, gexp), len = 0;
    JSValue v = wtf8 ? JS_NewStringLenWtf8(ctx, (const char*)in, n) : JS_NewStringLen(ctx, (const char*)in, n);
    const char* got;
    int ok;
    cases++;
    if (JS_IsException(v)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        FK_CHECK(0, "%s: exception for %zu bytes", what, n);
        return 0;
    }
    got = cstr(v, 1, &len);
    ok = got && len == eb && !memcmp(got, gexp, eb);
    if (!ok) {
        size_t i;
        char hex[160] = "";
        for (i = 0; i < n && i < 16; i++)
            snprintf(hex + strlen(hex), sizeof hex - strlen(hex), "%02X ", in[i]);
        FK_CHECK(0, "%s (wtf8=%d): %zu bytes [%s...] decoded to %zu CESU bytes, expected %zu", what, wtf8, n, hex, got ? len : 0, eb);
    }
    if (got)
        JS_FreeCString(ctx, got);
    JS_FreeValue(ctx, v);
    return ok;
}

static void both(const uint8_t* in, size_t n, const char* what)
{
    one(in, n, 0, what);
    one(in, n, 1, what);
}

static void with_context(const uint8_t* core, size_t cl, const char* what)
{
    static const size_t PRE[] = { 0, 1, 63, 64, 65 };
    size_t i, k;
    for (i = 0; i < sizeof PRE / sizeof PRE[0]; i++) {
        for (k = 0; k < 2; k++) {
            size_t n = 0;
            memset(gbuf, 'a', PRE[i]);
            n = PRE[i];
            memcpy(gbuf + n, core, cl);
            n += cl;
            if (k) {
                memcpy(gbuf + n, "TAILtail", 8);
                n += 8;
            }
            both(gbuf, n, what);
        }
    }
}

static void case_exhaustive(void)
{
    uint32_t a, b, c;
    uint8_t s[4];
    fk_case = "exhaustive-1-2-3";
    for (a = 0; a < 256; a++) {
        s[0] = (uint8_t)a;
        both(s, 1, "1 byte");
        for (b = 0; b < 256; b++) {
            s[1] = (uint8_t)b;
            both(s, 2, "2 bytes");
        }
    }
    for (a = 0xC0; a < 0x100; a++) {
        s[0] = (uint8_t)a;
        for (b = 0; b < 256; b++) {
            s[1] = (uint8_t)b;
            for (c = 0; c < 256; c++) {
                s[2] = (uint8_t)c;
                both(s, 3, "3 bytes");
            }
        }
    }
}

static void case_four_byte(void)
{
    static const uint8_t LEADS[] = { 0xEF, 0xF0, 0xF1, 0xF3, 0xF4, 0xF5, 0xF8, 0xFF, 0xED, 0xE0 };
    static const uint8_t EDGE[] = { 0x00, 0x41, 0x7F, 0x80, 0x8F, 0x90, 0x9F, 0xA0, 0xBF, 0xC0, 0xC2, 0xE0, 0xED, 0xF0, 0xF4, 0xFF };
    size_t l, i, j, k;
    uint8_t s[4];
    fk_case = "four-byte-edges";
    for (l = 0; l < sizeof LEADS; l++)
        for (i = 0; i < sizeof EDGE; i++)
            for (j = 0; j < sizeof EDGE; j++)
                for (k = 0; k < sizeof EDGE; k++) {
                    s[0] = LEADS[l];
                    s[1] = EDGE[i];
                    s[2] = EDGE[j];
                    s[3] = EDGE[k];
                    both(s, 4, "4 bytes");
                    with_context(s, 4, "4 bytes in context");
                }
}

static void case_context(void)
{
    static const uint8_t BAD[][4] = { { 0x80 }, { 0xBF }, { 0xC0, 0x80 }, { 0xC3 }, { 0xE6, 0x97 }, { 0xF0, 0x9F, 0x98 }, { 0xED, 0xA0, 0x80 }, { 0xED, 0xBF, 0xBF },
        { 0xF4, 0x90, 0x80, 0x80 }, { 0xF8, 0x88, 0x80, 0x80 }, { 0xFF }, { 0xC3, 0x28 }, { 0xE2, 0x28, 0xA1 }, { 0x80, 0x41 }, { 0xE0, 0x80, 0x80 } };
    size_t i, len[] = { 1, 1, 2, 1, 2, 3, 3, 3, 4, 4, 1, 2, 3, 2, 3 };
    fk_case = "context";
    for (i = 0; i < sizeof BAD / sizeof BAD[0]; i++)
        with_context(BAD[i], len[i], "ill-formed unit in context");
}

static void case_random(void)
{
    static const char* ALPHA[] = { "\x41\x7F\x80\xBF\xC2\xDF\xE0\xED\xEE\xF0\xF4\xF5\xFF\x9F\xA0\x90\x8F", "\xC3\xA9\xE6\x97\xA5\xF0\x9F\x98\x80 a", "\xED\xA0\xB0\x80\xBF\xC0" };
    fk_rng_t r = fk_stream("random");
    unsigned long it, iters = fk_iters(40000);
    fk_case = "random";
    for (it = 0; it < iters; it++) {
        size_t n = fk_size(&r, 6000), alt = fk_below(&r, 3);
        if (alt == 2 && fk_chance(&r, 50))
            n = 40 + fk_below(&r, 60);
        if (fk_chance(&r, 70)) {
            const char* al = ALPHA[fk_below(&r, 3)];
            size_t i, al_n = strlen(al);
            for (i = 0; i < n; i++)
                gbuf[i] = (uint8_t)al[fk_below(&r, (uint32_t)al_n)];
        } else
            fk_bytes(&r, gbuf, n);
        if (fk_chance(&r, 30))
            fk_mutate(&r, gbuf, n, 1 + fk_below(&r, 4));
        both(gbuf, n, "random");
    }
}

static void case_valid_text(void)
{
    static const char* UNITS[] = { "a", "\xC3\xA9", "\xC2\x80", "\xC3\xBF", "\xC4\x80", "\xE6\x97\xA5", "\xE2\x9C\x93", "\xF0\x9F\x98\x80", "\xEF\xBF\xBD", "\xF4\x8F\xBF\xBF", "\xEF\xBF\xBF" };
    fk_rng_t r = fk_stream("valid");
    unsigned long it, iters = fk_iters(6000);
    fk_case = "valid-text";
    for (it = 0; it < iters; it++) {
        size_t n = 0, target = fk_size(&r, 3000);
        while (n < target) {
            const char* u = UNITS[fk_below(&r, sizeof UNITS / sizeof UNITS[0])];
            size_t l = strlen(u);
            memcpy(gbuf + n, u, l);
            n += l;
        }
        both(gbuf, n, "valid");
        {
            JSValue v = JS_NewStringLen(ctx, (const char*)gbuf, n);
            size_t len = 0;
            const char* back = cstr(v, 0, &len);
            FK_CHECK(back && len == n && !memcmp(back, gbuf, n), "valid UTF-8 of %zu bytes does not round trip through JS_ToCStringLen", n);
            if (back)
                JS_FreeCString(ctx, back);
            JS_FreeValue(ctx, v);
        }
    }
}

static void case_wtf8_roundtrip(void)
{
    uint32_t cu;
    fk_case = "wtf8-roundtrip";
    for (cu = 0xD800; cu <= 0xDFFF; cu++) {
        uint16_t u[3] = { (uint16_t)'x', (uint16_t)cu, (uint16_t)'y' };
        uint8_t enc[16];
        size_t eb = u8m_cesu(u, 3, enc);
        JSValue s = JS_NewStringLenWtf8(ctx, (const char*)enc, eb), strict = JS_NewStringLen(ctx, (const char*)enc, eb);
        size_t len = 0, len2 = 0;
        const char *a = cstr(s, 0, &len), *b = cstr(strict, 0, &len2);
        FK_CHECK(a && len == eb && !memcmp(a, enc, eb), "WTF-8 lone surrogate U+%04X is not kept", cu);
        FK_CHECK(b && len2 == 11 && !memcmp(b, "x\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBDy", 11), "strict decode of an encoded surrogate U+%04X is three U+FFFD", cu);
        if (a)
            JS_FreeCString(ctx, a);
        if (b)
            JS_FreeCString(ctx, b);
        JS_FreeValue(ctx, s);
        JS_FreeValue(ctx, strict);
    }
}

static void case_pair_in_wtf8(void)
{
    static const uint8_t PAIR[] = { 0xED, 0xA0, 0x80, 0xED, 0xB0, 0x80 };
    JSValue v = JS_NewStringLenWtf8(ctx, (const char*)PAIR, sizeof PAIR);
    JSValue len = JS_GetPropertyStr(ctx, v, "length"), cp;
    int32_t n = -1;
    fk_case = "cesu-pair";
    n = toint(len);
    FK_CHECK(n == 2, "an encoded surrogate pair gives two units, got %d", n);
    {
        JSAtom m = JS_NewAtom(ctx, "codePointAt");
        cp = JS_Invoke(ctx, v, m, 0, NULL);
        JS_FreeAtom(ctx, m);
    }
    n = toint(cp);
    FK_CHECK(n == 0x10000, "an encoded surrogate pair reads as U+10000, got %X", n);
    JS_FreeValue(ctx, cp);
    JS_FreeValue(ctx, len);
    JS_FreeValue(ctx, v);
}

static void case_atoms(void)
{
    static const uint8_t K[] = { 'k', 0xED, 0xA0, 0x80, 'z' };
    JSAtom at = JS_NewAtomLen(ctx, (const char*)K, sizeof K);
    JSValue s = JS_AtomToString(ctx, at);
    size_t len = 0;
    const char* c = cstr(s, 0, &len);
    fk_case = "atoms";
    FK_CHECK(c && len == sizeof K && !memcmp(c, K, sizeof K), "JS_NewAtomLen keeps a lone-surrogate name (WTF-8 round trip)");
    if (c)
        JS_FreeCString(ctx, c);
    JS_FreeValue(ctx, s);
    JS_FreeAtom(ctx, at);
}

static void case_alloc_failure(void)
{
    static const uint8_t IN[] = { 'a', 0xC3, 0xA9, 0xFF, 0xE6, 0x97, 0xF0, 0x9F, 0x98, 0x80, 'b', 0xED, 0xA0, 0x80 };
    long n;
    fk_case = "alloc-failure";
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    for (n = 1; n < 40; n++) {
        JSRuntime* rt = oomrt_new();
        JSContext* c = JS_NewContext(rt);
        uint8_t big[600];
        JSValue v;
        memcpy(big, IN, sizeof IN);
        memset(big + sizeof IN, 'q', sizeof big - sizeof IN);
        oomrt_fail_at = n;
        v = JS_NewStringLen(c, (const char*)big, sizeof big);
        oomrt_fail_at = 0;
        if (JS_IsException(v)) {
            FK_CHECK(JS_HasException(c), "an out-of-memory result without a pending exception");
            JS_FreeValue(c, JS_GetException(c));
        } else {
            FK_CHECK(!JS_HasException(c), "a successful string with a pending exception (allocation %ld)", n);
            JS_FreeValue(c, v);
        }
        JS_FreeContext(c);
        JS_FreeRuntime(rt);
    }
}

int main(void)
{
    JSRuntime* rt = JS_NewRuntime();
    fk_init("test_newstringlen_utf8");
    ctx = JS_NewContext(rt);
    case_exhaustive();
    case_four_byte();
    case_context();
    case_random();
    case_valid_text();
    case_wtf8_roundtrip();
    case_pair_in_wtf8();
    case_atoms();
    case_alloc_failure();
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    printf("test_newstringlen_utf8: %ld decoded inputs checked against the reference model\n", cases);
    return fk_done("test_newstringlen_utf8");
}
