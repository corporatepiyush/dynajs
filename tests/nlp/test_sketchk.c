/*
 * test_sketchk.c -- src/core/sketchk: features v1 (text -> xxh64 shingles) and SimHash, as a C library.
 * Oracles: hand-written token lists hashed here, the literal model in src/fuzz/sketchk_model.h (whole-text NFKC, one
 * code point at a time) and a bit-by-bit counter for every kernel this CPU can run (the 64 counters, not only the
 * fingerprint, which a majority vote would hide). The .c files are included so every allocation can be refused.
 * features v1 (frozen once persisted): NFKC; each code point is classed after NFKC and emitted simple-lowercased. L, N, Pc
 * make words; M extends an open word, else is ignored; each CJK ideograph (Lo in 3400-4DBF 4E00-9FFF F900-FAFF
 * 20000-3FFFF) and each So but U+FFFD is a token alone; ignored: Cf but U+200B, U+034F 115F 1160 17B4 17B5 180B-180F
 * FE00-FE0F 1F3FB-1F3FF E0000-E0FFF; the rest separates. Word unit: h =
 * xxh64(token, seed); shingle of m = min(size, tokens): h when m is 1, else xxh64(LE64 h1..hm, seed). Char unit: token code
 * points with one U+0020 where separators stood between them; xxh64 of the UTF-8 of m = min(size, count) code points.
 * Rules: https://www.unicode.org/reports/tr29/ (WB4: Cf except U+200B ignored, marks extend), UAX #15 NFKC,
 * Charikar SimHash as Manku et al. WWW 2007 s.2. Seeded: DYN_FUZZ_SEED / DYN_FUZZ_ITERS.
 * Mutants run red here: a tie counted as 1, counter planes flushed one block late, shingle order reversed, a chunk
 * cut before any byte, a mark that opens a word, Cf separating words, a stopped callback called again, a chunk end
 * that breaks a word, held hashes dropped, a weighted tie counted as 1, a failed word growth ignored, a wrong window start,
 * a cut before a voiced kana mark, no cut before fullwidth forms, variation selectors kept inside words.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../lib/dyn-fuzzkit.h"

static long oom_at, oom_calls, live;
static int oom_sticky;

static int refused(void)
{
    if (!oom_at)
        return 0;
    oom_calls++;
    return oom_calls == oom_at || (oom_sticky && oom_calls > oom_at);
}
static size_t tk_live, tk_peak;

static void* t_malloc(size_t n)
{
    void* p;
    if (refused())
        return NULL;
    p = malloc(n);
    live += p != NULL;
    return p;
}

static void* t_realloc(void* q, size_t n)
{
    if (refused())
        return NULL;
    return realloc(q, n);
}

static void t_free(void* p)
{
    live -= p != NULL;
    free(p);
}

#define malloc(n) t_malloc(n)
#define realloc(p, n) t_realloc(p, n)
#define free(p) t_free(p)
#include "../../src/core/sketchk/sketchk-feat.c"
#include "../../src/core/sketchk/sketchk-simhash.c"
#include "../../src/core/sketchk/sketchk-minhash.c"
#undef malloc
#undef realloc
#undef free

#include "../../src/fuzz/sketchk_model.h"

#define PIN_WORD 0xeb5e06a844f6e048ull
#define PIN_CHAR 0xd5a406ed37a9f591ull

typedef union {
    size_t n;
    max_align_t align;
} head_t;

static void* k_malloc(size_t n)
{
    head_t* h;
    if (refused())
        return NULL;
    h = malloc(sizeof *h + n);
    if (!h)
        return NULL;
    h->n = n;
    live++;
    tk_live += n;
    if (tk_live > tk_peak)
        tk_peak = tk_live;
    return h + 1;
}

static void k_free(void* p)
{
    if (p) {
        head_t* h = (head_t*)p - 1;
        live--;
        tk_live -= h->n;
        free(h);
    }
}

static void* k_realloc(void* p, size_t n)
{
    void* q = k_malloc(n);
    if (q && p) {
        size_t old = ((head_t*)p - 1)->n;
        memcpy(q, p, old < n ? old : n);
        k_free(p);
    }
    return q;
}

typedef struct {
    skm_list_t got;
    size_t calls, stop_at;
    int bad;
} sink_t;

static int sink_fn(void* ctx, const uint64_t* h, size_t n)
{
    sink_t* s = ctx;
    size_t i;
    s->calls++;
    if (n > DYN_SK_BATCH || !h || (s->stop_at && s->calls > s->stop_at))
        s->bad = 1;
    for (i = 0; i < n && i < DYN_SK_BATCH; i++)
        skm_push(&s->got, h[i]);
    return s->stop_at && s->calls == s->stop_at;
}

static int run_feat(const void* s, size_t n, int unit, unsigned size, uint64_t seed, size_t chunk, sink_t* k)
{
    dyn_sk_featopt_t o;
    o.unit = unit;
    o.size = size;
    o.seed = seed;
    o.chunk = chunk;
    k->got.n = 0;
    k->calls = 0;
    return dyn_sk_features(s, n, &o, sink_fn, k);
}

static int same(const skm_list_t* a, const skm_list_t* b)
{
    return a->n == b->n && (!a->n || !memcmp(a->h, b->h, a->n * sizeof *a->h));
}

static void golden_n(const char* name, const void* text, size_t n, int unit, unsigned size, const char* const* tok, size_t ntok)
{
    sink_t k;
    skm_list_t want;
    size_t m = ntok < size ? ntok : size, i, j, c;
    int rc;
    memset(&k, 0, sizeof k);
    memset(&want, 0, sizeof want);
    for (i = 0; ntok && i + m <= ntok; i++) {
        uint8_t b[1024];
        size_t len = 0;
        uint64_t h = 0;
        for (j = 0; j < m; j++) {
            if (unit == DYN_SK_CHAR) {
                size_t l = strlen(tok[i + j]);
                memcpy(b + len, tok[i + j], l);
                len += l;
            } else {
                h = dyn_xxh64((const uint8_t*)tok[i + j], strlen(tok[i + j]), 7);
                for (c = 0; c < 8; c++)
                    b[len++] = (uint8_t)(h >> (8 * c));
            }
        }
        skm_push(&want, unit == DYN_SK_WORD && m == 1 ? h : dyn_xxh64(b, len, 7));
    }
    rc = run_feat(text, n, unit, size, 7, 0, &k);
    FK_CHECK(rc == DYN_SK_OK && !k.bad && same(&k.got, &want), "golden %s unit %d size %u: rc %d, %zu hashes, want %zu", name, unit, size, rc, k.got.n, want.n);
    free(k.got.h);
    free(want.h);
}

#define N_OF(a) (sizeof(a) / sizeof((a)[0]))
#define GOLD(name, text, unit, size, ...)                                           \
    do {                                                                            \
        static const char* const t_[] = { __VA_ARGS__ };                            \
        golden_n(name, text, sizeof(text) - 1, unit, size, t_, N_OF(t_));           \
    } while (0)
#define NONE(name, text, unit, size) golden_n(name, text, sizeof(text) - 1, unit, size, NULL, 0)

static void case_golden(void)
{
    unsigned s;
    for (s = 1; s <= 5; s++) {
        GOLD("words", "The quick, brown FOX!", DYN_SK_WORD, s, "the", "quick", "brown", "fox");
        GOLD("chars", "  Ab,  cd!  ", DYN_SK_CHAR, s, "a", "b", " ", "c", "d");
    }
    GOLD("order a b", "a b", DYN_SK_WORD, 2, "a", "b");
    GOLD("size 16 short", "Ab", DYN_SK_CHAR, 16, "a", "b");
    GOLD("nfkc", "\xEF\xAC\x81le \xEF\xBC\x92\xEF\xBC\x90 \xE2\x85\xA3", DYN_SK_WORD, 1, "file", "20", "iv");
    GOLD("lower", "\xC3\x80\xC3\x89 \xCE\xA3\xCE\x9F\xCE\xA6", DYN_SK_WORD, 1, "\xC3\xA0\xC3\xA9", "\xCF\x83\xCE\xBF\xCF\x86");
    GOLD("cjk words", "\xE4\xB8\xAD\xE6\x96\x87"
                      "abc\xE5\x88\x86",
        DYN_SK_WORD, 1, "\xE4\xB8\xAD", "\xE6\x96\x87", "abc", "\xE5\x88\x86");
    GOLD("cjk chars", "\xE4\xB8\xAD\xE6\x96\x87\xE5\x88\x86\xE8\xAF\x8D", DYN_SK_CHAR, 2, "\xE4\xB8\xAD", "\xE6\x96\x87", "\xE5\x88\x86", "\xE8\xAF\x8D");
    GOLD("so and vs16", "I \xE2\x9D\xA4\xEF\xB8\x8F C\xC2\xA9", DYN_SK_WORD, 1, "i", "\xE2\x9D\xA4", "c", "\xC2\xA9");
    GOLD("zwj family", "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9", DYN_SK_WORD, 1, "\xF0\x9F\x91\xA8", "\xF0\x9F\x91\xA9");
    GOLD("compose", "Cafe\xCC\x81", DYN_SK_WORD, 1, "caf\xC3\xA9");
    GOLD("mark extends", "q\xCC\x87q x", DYN_SK_WORD, 1, "q\xCC\x87q", "x");
    GOLD("leading mark", "\xCC\x81"
                         "ab -\xCC\x81 cd",
        DYN_SK_WORD, 1, "ab", "cd");
    GOLD("leading mark chars", "a-\xCC\x81"
                               "b",
        DYN_SK_CHAR, 1, "a", " ", "b");
    GOLD("soft hyphen", "co\xC2\xADop", DYN_SK_WORD, 1, "coop");
    GOLD("zwnj joins", "ab\xE2\x80\x8C"
                       "cd",
        DYN_SK_WORD, 1, "abcd");
    GOLD("zwsp splits", "ab\xE2\x80\x8B"
                        "cd",
        DYN_SK_WORD, 1, "ab", "cd");
    GOLD("variation selector joins", "pass\xEF\xB8\x8Fwo\xCD\x8Frd\xF3\xA0\x84\x80!", DYN_SK_WORD, 1, "password");
    GOLD("hangul filler", "a\xE1\x85\x9F"
                          "b\xE3\x85\xA4"
                          "c",
        DYN_SK_WORD, 1, "abc");
    GOLD("skin tone", "\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD"
                      "a",
        DYN_SK_CHAR, 1, "\xF0\x9F\x91\x8D", "a");
    GOLD("underscore apostrophe", "snake_case don't", DYN_SK_WORD, 1, "snake_case", "don", "t");
    GOLD("nul", "a\0b", DYN_SK_WORD, 1, "a", "b");
    GOLD("ill-formed", "ab\xFF\xFE"
                       "cd\xED\xA0\x80"
                       "e\xC3",
        DYN_SK_WORD, 1, "ab", "cd", "e");
    GOLD("replacement char", "a\xEF\xBF\xBD"
                             "b",
        DYN_SK_WORD, 1, "a", "b");
    NONE("empty", "", DYN_SK_WORD, 3);
    NONE("punct", " .,;!? \n\t\xE3\x80\x82", DYN_SK_WORD, 1);
    NONE("punct chars", " .,;!? \xCC\x81\xC2\xAD", DYN_SK_CHAR, 4);
}

static void case_pinned(void)
{
    static const char text[] = "The quick brown fox jumps over the lazy dog. \xE4\xB8\xAD\xE6\x96\x87 \xC3\x89t\xC3\xA9";
    dyn_sk_simhash_t st;
    sink_t k;
    uint64_t v[2];
    unsigned i;
    memset(&k, 0, sizeof k);
    for (i = 0; i < 2; i++) {
        run_feat(text, sizeof text - 1, i ? DYN_SK_CHAR : DYN_SK_WORD, i ? 4 : 2, i ? 42 : 0, 0, &k);
        {
            skm_list_t m;
            memset(&m, 0, sizeof m);
            skm_features((const uint8_t*)text, sizeof text - 1, i ? DYN_SK_CHAR : DYN_SK_WORD, i ? 4 : 2, i ? 42 : 0, &m);
            FK_CHECK(same(&k.got, &m) && skm_simhash(m.h, NULL, m.n) == (i ? PIN_CHAR : PIN_WORD), "pinned %u differs from the model", i);
            free(m.h);
        }
        dyn_sk_simhash_init(&st, NULL);
        dyn_sk_simhash_add(&st, k.got.h, k.got.n);
        v[i] = dyn_sk_simhash_value(&st);
    }
    FK_CHECK(v[0] == PIN_WORD && v[1] == PIN_CHAR, "pinned features v1 changed: 0x%llxull 0x%llxull", (unsigned long long)v[0], (unsigned long long)v[1]);
    free(k.got.h);
}

static void check_args(void)
{
    sink_t k;
    dyn_sk_featopt_t o = { DYN_SK_WORD, 1, 0, 0 };
    memset(&k, 0, sizeof k);
    FK_CHECK(dyn_sk_features((const uint8_t*)"a", 1, &o, NULL, &k) == DYN_SK_E_ARG, "fn NULL");
    FK_CHECK(dyn_sk_features((const uint8_t*)"a", 1, NULL, sink_fn, &k) == DYN_SK_E_ARG, "opts NULL");
    FK_CHECK(dyn_sk_features(NULL, 1, &o, sink_fn, &k) == DYN_SK_E_ARG, "NULL text of length 1");
    FK_CHECK(dyn_sk_features(NULL, 0, &o, sink_fn, &k) == DYN_SK_OK && !k.calls, "NULL text of length 0");
    FK_CHECK(run_feat("a", 1, DYN_SK_WORD, 0, 0, 0, &k) == DYN_SK_E_ARG, "size 0");
    FK_CHECK(run_feat("a", 1, DYN_SK_WORD, DYN_SK_MAX_SHINGLE, 0, 0, &k) == DYN_SK_OK && k.got.n == 1, "size 16");
    FK_CHECK(run_feat("a", 1, DYN_SK_WORD, DYN_SK_MAX_SHINGLE + 1, 0, 0, &k) == DYN_SK_E_ARG, "size 17");
    FK_CHECK(run_feat("a", 1, 2, 1, 0, 0, &k) == DYN_SK_E_ARG, "unit 2");
    FK_CHECK(run_feat("a", 1, -1, 1, 0, 0, &k) == DYN_SK_E_ARG, "unit -1");
    free(k.got.h);
}

static const char* const pieces[] = { "a", "B", "z", "0", "9", "_", " ", " ", "  ", ".", ",", "'", "-", "\n", "the", "Hello", "WORLD", "\xC3\xA9",
    "e\xCC\x81", "\xCC\x81", "\xCC\xA3", "\xEF\xAC\x81", "\xEF\xBC\xA1", "\xEF\xBC\x8C", "\xE2\x85\xA3", "\xE4\xB8\xAD", "\xE6\x96\x87", "\xE3\x80\x82",
    "\xE3\x80\x81", "\xE3\x81\x8B\xE3\x82\x99", "\xE1\x84\x80", "\xE1\x85\xA1", "\xE1\x86\xA8", "\xEA\xB0\x80", "\xE0\xB8\x81", "\xE0\xB9\x89",
    "\xC2\xA9", "\xF0\x9F\x98\x80", "\xE2\x80\x8D", "\xE2\x80\x8B", "\xC2\xAD", "\xEF\xB8\x8F", "\xEF\xB7\xBA", "\xC2\xBD", "\xC2\xA8", "\xCE\xA3",
    "\xC4\xB0", "\xF0\xA0\x80\x80", "\xEF\xA4\x80", "\xE2\x92\xB6", "\xF0\x9D\x90\x80", "\xEF\xBF\xBD", "\xFF", "\xC3", "\xE4\xB8", "\xF0\xA0\x80",
    "\x80", "\xED\xA0\x80", "\xC0\xAF", "\xE0\xA7\x87", "\xE0\xA6\xBE", "\xCC\xB8", "=", "<",
    "\xE3\x80\x80", "\xEF\xBD\xB6", "\xEF\xBE\x9E", "\xCE\x91", "\xD0\x96", "\xE3\x84\xB1", "\xE3\x85\x8F", "\xEF\xBF\x82", "\xE3\x82\x99", "\xE3\x81\x8B", "\xCD\x8F",
    "\xF0\x9F\x8F\xBD", "\xE1\x85\x9F" };

static size_t gen_text(fk_rng_t* r, uint8_t* out, size_t cap)
{
    size_t n = 0, want = fk_size(r, (uint32_t)cap - 8);
    while (n < want) {
        if (fk_chance(r, 3)) {
            out[n++] = (uint8_t)fk_next(r);
        } else {
            const char* p = pieces[fk_below(r, (uint32_t)N_OF(pieces))];
            size_t l = strlen(p);
            memcpy(out + n, p, l);
            n += l;
        }
    }
    return n;
}

static void case_random(void)
{
    fk_rng_t r = fk_stream("random");
    static uint8_t text[6008];
    skm_list_t want;
    sink_t k;
    unsigned long it, iters = fk_iters(4000);
    memset(&want, 0, sizeof want);
    memset(&k, 0, sizeof k);
    for (it = 0; it < iters; it++) {
        size_t n = gen_text(&r, text, it % 16 ? 600 : sizeof text);
        int unit = (int)fk_below(&r, 2);
        unsigned size = 1 + fk_below(&r, fk_chance(&r, 70) ? 4 : DYN_SK_MAX_SHINGLE);
        uint64_t seed = fk_chance(&r, 50) ? 0 : fk_next(&r);
        size_t chunk = fk_chance(&r, 20) ? 0 : 1 + fk_below(&r, 80);
        int rc;
        skm_features(text, n, unit, size, seed, &want);
        rc = run_feat(text, n, unit, size, seed, chunk, &k);
        FK_CHECK(rc == DYN_SK_OK && !k.bad && same(&k.got, &want), "it %lu n %zu unit %d size %u chunk %zu: rc %d, %zu hashes, want %zu", it, n, unit, size, chunk, rc,
            k.got.n, want.n);
        if (fk_fails)
            break;
    }
    free(want.h);
    free(k.got.h);
}

static void case_cuts(void)
{
    static uint8_t second[0x110000];
    uint32_t cp, accepted = 0;
    int pass;
    for (pass = 0; pass < 2; pass++) {
        for (cp = 0; cp < 0x110000u; cp++) {
            uint8_t b[4], *o = NULL;
            size_t l, on = 0, at = 0;
            const uint8_t* d;
            uint32_t first;
            if (cp >= 0xD800u && cp <= 0xDFFFu)
                continue;
            l = skm_utf8(b, cp);
            if (pass && sk_cut(b, l, 0) != 0)
                continue;
            if (dyn_tk_normalize(pass ? DYN_TK_NFKD : DYN_TK_NFD, b, l, &o, &on) < 0)
                abort();
            d = o ? o : b;
            if (!o)
                on = l;
            first = dyn_tk_utf8_next(d, on, &at);
            if (pass) {
                accepted++;
                FK_CHECK(!dyn_tk_ccc(first) && !second[first], "cut before U+%04X is not an NFKC boundary (U+%04X)", (unsigned)cp, (unsigned)first);
            } else {
                while (at < on)
                    second[dyn_tk_utf8_next(d, on, &at)] = 1;
            }
            dyn_tk_free_buf(o);
            if (fk_fails > 8)
                return;
        }
    }
    FK_CHECK(second[0x3099] && second[0x1161] && second[0x11A8] && second[0x0301] && accepted > 30000, "cut proof saw %u cut points", (unsigned)accepted);
}

static void case_long(void)
{
    static const char* const unit_of[] = { "x", "\xE0\xB8\x81", "\xCC\x81", "\xE1\x84\x80\xE1\x85\xA1", "\xEF\xBC\xA1", "ab " };
    skm_list_t want;
    sink_t k;
    unsigned u, kind, chunk;
    memset(&want, 0, sizeof want);
    memset(&k, 0, sizeof k);
    for (u = 0; u < N_OF(unit_of); u++) {
        size_t l = strlen(unit_of[u]), reps = 100000 / l, i;
        uint8_t* t = calloc(reps + 1, l + 1);
        if (!t)
            exit(2);
        t[0] = 'q';
        for (i = 0; i < reps; i++)
            memcpy(t + 1 + i * l, unit_of[u], l);
        for (kind = 0; kind < 2; kind++) {
            unsigned size = kind ? 5 : 1;
            skm_features(t, reps * l + 1, (int)kind, size, 1, &want);
            for (chunk = 64; chunk <= 4096; chunk *= 64) {
                int rc = run_feat(t, reps * l + 1, (int)kind, size, 1, chunk, &k);
                FK_CHECK(rc == DYN_SK_OK && !k.bad && same(&k.got, &want), "long %u unit %u chunk %u: rc %d %zu/%zu", u, kind, chunk, rc, k.got.n, want.n);
            }
        }
        free(t);
    }
    free(want.h);
    free(k.got.h);
}

static void case_poll(void)
{
    static const char* const unit_of[] = { ". ", "\xE0\xB8\x81", "\xCC\x81" };
    sink_t k;
    unsigned u;
    memset(&k, 0, sizeof k);
    for (u = 0; u < N_OF(unit_of); u++) {
        size_t l = strlen(unit_of[u]), reps = 90000 / l, i;
        uint8_t* t = calloc(reps, l);
        if (!t)
            exit(2);
        for (i = 0; i < reps; i++)
            memcpy(t + i * l, unit_of[u], l);
        k.stop_at = 0;
        run_feat(t, reps * l, DYN_SK_WORD, 1, 0, 1024, &k);
        FK_CHECK(k.calls >= 80, "input %u with few features: only %zu polls over 90000 bytes at chunk 1024", u, k.calls);
        free(t);
    }
    free(k.got.h);
}

static void case_stop(void)
{
    static uint8_t text[20000];
    fk_rng_t r = fk_stream("stop");
    sink_t full, k;
    unsigned kind;
    memset(&full, 0, sizeof full);
    memset(&k, 0, sizeof k);
    for (kind = 0; kind < 2; kind++) {
        size_t n = 0, at;
        while (n < 8000)
            n += gen_text(&r, text + n, 2000);
        run_feat(text, n, (int)kind, 2, 3, 700, &full);
        for (at = 1; at <= full.calls; at++) {
            int rc;
            k.stop_at = at;
            k.bad = 0;
            rc = run_feat(text, n, (int)kind, 2, 3, 700, &k);
            FK_CHECK(rc == DYN_SK_STOP && k.calls == at && !k.bad && k.got.n <= full.got.n && (!k.got.n || !memcmp(k.got.h, full.got.h, k.got.n * 8)),
                "stop at %zu of %zu: rc %d calls %zu hashes %zu", at, full.calls, rc, k.calls, k.got.n);
            if (fk_fails)
                break;
        }
        FK_CHECK(full.calls > 10, "stop case made only %zu calls", full.calls);
    }
    free(full.got.h);
    free(k.got.h);
}

static void case_oom(void)
{
    static uint8_t text[4000];
    sink_t k;
    skm_list_t want;
    size_t n = 0, i;
    unsigned kind;
    memset(&k, 0, sizeof k);
    memset(&want, 0, sizeof want);
    for (i = 0; i < 1200; i++)
        text[n++] = 'W';
    for (i = 0; i < 200; i++, n += 3)
        memcpy(text + n, "\xEF\xBC\xA1", 3);
    text[n++] = ' ';
    for (i = 0; i < 150; i++, n += 3)
        memcpy(text + n, "e\xCC\x81", 3);
    for (kind = 0; kind < 4; kind++) {
        long at;
        int fails = fk_fails;
        k.got.h = skm_grow(k.got.h, 4096, &k.got.cap, 8);
        oom_sticky = kind >= 2;
        skm_features(text, n, (int)(kind & 1), 3, 0, &want);
        for (at = 1; at < 200; at++) {
            long before = live;
            int rc;
            oom_calls = 0;
            oom_at = at;
            rc = run_feat(text, n, (int)(kind & 1), 3, 0, 512, &k);
            oom_at = 0;
            FK_CHECK(live == before, "oom at %ld unit %u: %ld blocks leaked", at, kind, live - before);
            if (oom_calls < at) {
                FK_CHECK(rc == DYN_SK_OK && same(&k.got, &want), "no refusal at %ld: rc %d", at, rc);
                break;
            }
            FK_CHECK(rc == DYN_SK_E_NOMEM, "refused allocation %ld unit %u gave rc %d", at, kind, rc);
            if (fk_fails != fails)
                break;
        }
        FK_CHECK(at > (kind & 1 ? 2 : 4), "unit %u made only %ld allocations", kind, at - 1);
    }
    oom_sticky = 0;
    free(k.got.h);
    free(want.h);
}

static void case_memory(void)
{
    static const char* const unit_of[] = { "\xEF\xBC\xA1 ", "\xEF\xBC\xA1", "\xEF\xBC\xA1\xE3\x80\x80", "\xEF\xBD\xB6\xEF\xBE\x9E", "\xE1\x84\x80\xE1\x85\xA1" };
    sink_t k;
    unsigned u;
    memset(&k, 0, sizeof k);
    for (u = 0; u < N_OF(unit_of); u++) {
        size_t l = strlen(unit_of[u]), reps = 800000 / l, i;
        uint8_t* t = calloc(reps, l);
        int rc;
        if (!t)
            exit(2);
        for (i = 0; i < reps; i++)
            memcpy(t + i * l, unit_of[u], l);
        tk_peak = tk_live;
        rc = run_feat(t, reps * l, DYN_SK_CHAR, 2, 0, 4096, &k);
        FK_CHECK(rc == DYN_SK_OK && k.got.n > reps / 2 && k.calls >= reps * l / 8192 && tk_peak < 64 * 1024, "input %u: 800 KB to normalize at chunk 4096 held %zu bytes, %zu calls", u,
            tk_peak, k.calls);
        free(t);
    }
    free(k.got.h);
}

static void fill(fk_rng_t* r, uint64_t* h, size_t n, int kind)
{
    size_t i;
    for (i = 0; i < n; i++) {
        uint64_t x = fk_next(r);
        if (kind == 1)
            x = ~0ull;
        else if (kind == 2)
            x = 0;
        else if (kind == 3)
            x = i & 1 ? 0xAAAAAAAAAAAAAAAAull : 0x5555555555555555ull;
        else if (kind == 4)
            x = (uint64_t)1 << (i % 64);
        else if (kind == 5)
            x = i < n / 2 ? ~0ull : 0;
        h[i] = x;
    }
}

static void case_kernels(void)
{
    static const size_t sizes[] = { 0, 1, 2, 3, 15, 16, 17, 31, 32, 33, 63, 64, 65, 255, 256, 257, 511, 512, 513, 4079, 4080, 4081, 4095, 4096, 4097, 8159, 8160, 8161,
        16319, 16320, 16321, 32640, 65535, 65536, 65537, 200000 };
    fk_rng_t r = fk_stream("kernels");
    uint64_t* h = malloc(200001 * sizeof *h);
    unsigned s, kind, i, b;
    if (!h)
        exit(2);
    printf("kernels:");
    for (i = 0; dyn_sk_kernel(i); i++)
        printf(" %s", dyn_sk_kernel(i)->name);
    printf("\n");
    for (s = 0; s < N_OF(sizes); s++) {
        for (kind = 0; kind < 6; kind++) {
            size_t n = sizes[s];
            uint64_t want[64], got[64], v;
            const dyn_sk_kern_t* k;
            fill(&r, h + 1, n, (int)kind);
            skm_counts(h + 1, n, want);
            v = 0;
            for (b = 0; b < 64; b++)
                v |= (uint64_t)(2 * want[b] > n) << b;
            for (i = 0; (k = dyn_sk_kernel(i)) != NULL; i++) {
                dyn_sk_simhash_t st;
                size_t at = 0;
                for (b = 0; b < 64; b++)
                    got[b] = b;
                k->count(h + 1, n, got);
                for (b = 0; b < 64; b++)
                    if (got[b] != want[b] + b)
                        break;
                FK_CHECK(b == 64, "%s n %zu kind %u: bit %u count %llu want %llu", k->name, n, kind, b, (unsigned long long)(got[b < 64 ? b : 0] - b),
                    (unsigned long long)want[b < 64 ? b : 0]);
                dyn_sk_simhash_init(&st, k);
                while (at < n) {
                    size_t m = fk_chance(&r, 30) ? 1 + fk_below(&r, 3) : 1 + fk_below(&r, fk_chance(&r, 50) ? 300 : 9000);
                    if (m > n - at)
                        m = n - at;
                    dyn_sk_simhash_add(&st, h + 1 + at, m);
                    dyn_sk_simhash_add(&st, NULL, 0);
                    at += m;
                    if (fk_chance(&r, 1)) {
                        uint64_t part[64], pw[64];
                        dyn_sk_simhash_counts(&st, part);
                        skm_counts(h + 1, at, pw);
                        FK_CHECK(!memcmp(part, pw, sizeof pw), "%s mid-stream counts at %zu of %zu", k->name, at, n);
                    }
                }
                dyn_sk_simhash_counts(&st, got);
                FK_CHECK(!memcmp(got, want, sizeof want) && st.n == n && dyn_sk_simhash_value(&st) == v && dyn_sk_simhash_value(&st) == v,
                    "%s streamed n %zu kind %u", k->name, n, kind);
            }
            FK_CHECK(dyn_sk_simhash_of(h + 1, NULL, n) == v, "one-shot n %zu kind %u", n, kind);
            if (kind == 5 && !(n & 1))
                FK_CHECK(v == 0, "an exact tie at n %zu gave %llx", n, (unsigned long long)v);
            if (fk_fails)
                goto out;
        }
    }
out:
    free(h);
}

static void case_ties(void)
{
    uint64_t x = 0x0123456789ABCDEFull, two[2] = { x, ~x }, four[4] = { ~0ull, ~0ull, 0xF0, 0 };
    int32_t w[4];
    FK_CHECK(dyn_sk_simhash_of(two, NULL, 2) == 0, "complementary pair is a tie");
    FK_CHECK(dyn_sk_simhash_of(four, NULL, 4) == 0xF0, "2 of 4 is a tie, 3 of 4 is not");
    FK_CHECK(dyn_sk_simhash_of(&x, NULL, 1) == x && dyn_sk_simhash_of(NULL, NULL, 0) == 0, "one and none");
    w[0] = 5;
    w[1] = 5;
    FK_CHECK(dyn_sk_simhash_of(two, w, 2) == 0, "equal weights tie");
    w[1] = 6;
    FK_CHECK(dyn_sk_simhash_of(two, w, 2) == ~x, "the heavier hash wins");
    w[1] = -6;
    FK_CHECK(dyn_sk_simhash_of(two, w, 2) == x, "a negative weight votes against its own bits");
    w[0] = w[1] = w[2] = w[3] = 0;
    FK_CHECK(dyn_sk_simhash_of(four, w, 4) == 0, "zero weights");
    w[0] = w[1] = w[2] = w[3] = INT32_MIN;
    FK_CHECK(dyn_sk_simhash_of(four, w, 4) == skm_simhash(four, w, 4), "INT32_MIN weights");
    w[0] = w[1] = w[2] = w[3] = INT32_MAX;
    FK_CHECK(dyn_sk_simhash_of(four, w, 4) == 0xF0, "INT32_MAX weights");
    FK_CHECK(dyn_sk_simhash_of(four, w, 0) == 0, "weighted nothing");
}

static void case_weighted(void)
{
    fk_rng_t r = fk_stream("weighted");
    unsigned long it, iters = fk_iters(3000);
    uint64_t h[300];
    int32_t w[300];
    for (it = 0; it < iters; it++) {
        size_t n = fk_below(&r, 300), i;
        int kind = (int)fk_below(&r, 4);
        fill(&r, h, n, fk_chance(&r, 80) ? 0 : (int)fk_below(&r, 6));
        for (i = 0; i < n; i++)
            w[i] = kind == 0 ? (int32_t)fk_next(&r) : kind == 1 ? (int32_t)fk_below(&r, 5) - 2 : kind == 2 ? (fk_chance(&r, 50) ? INT32_MAX : INT32_MIN) : 1;
        FK_CHECK(dyn_sk_simhash_of(h, w, n) == skm_simhash(h, w, n), "weighted n %zu kind %d", n, kind);
        if (kind == 3)
            FK_CHECK(dyn_sk_simhash_of(h, w, n) == dyn_sk_simhash_of(h, NULL, n), "unit weights differ from unweighted, n %zu", n);
        if (fk_fails)
            break;
    }
}

static void mh_state(dyn_sk_minhash_t* st, unsigned k, uint64_t seed, void** work)
{
    *work = malloc(dyn_sk_minhash_bytes(k));
    if (!*work)
        exit(2);
    if (dyn_sk_minhash_init(st, k, seed, *work) != DYN_SK_OK)
        exit(2);
}

static void mh_of(const uint64_t* h, size_t n, unsigned k, uint64_t seed, uint32_t* out)
{
    dyn_sk_minhash_t st;
    void* work;
    mh_state(&st, k, seed, &work);
    dyn_sk_minhash_add(&st, h, n);
    dyn_sk_minhash_get(&st, out);
    free(work);
}

static void case_mh_args(void)
{
    dyn_sk_minhash_t st;
    uint64_t work[8192];
    uint32_t sig[16], b[16];
    unsigned i;
    FK_CHECK(dyn_sk_minhash_bytes(0) == 0 && dyn_sk_minhash_bytes(DYN_SK_MAX_HASHES + 1) == 0, "bytes of a bad k");
    FK_CHECK(dyn_sk_minhash_bytes(1) > 0 && dyn_sk_minhash_bytes(DYN_SK_MAX_HASHES) <= 76 * 1024 && dyn_sk_minhash_bytes(128) <= 14 * 1024, "workspace %zu / %zu",
        dyn_sk_minhash_bytes(128), dyn_sk_minhash_bytes(DYN_SK_MAX_HASHES));
    FK_CHECK(dyn_sk_minhash_init(&st, 0, 0, work) == DYN_SK_E_ARG && dyn_sk_minhash_init(&st, DYN_SK_MAX_HASHES + 1, 0, work) == DYN_SK_E_ARG, "k 0 and max+1");
    FK_CHECK(dyn_sk_minhash_init(&st, 16, 0, NULL) == DYN_SK_E_ARG && dyn_sk_minhash_init(NULL, 16, 0, work) == DYN_SK_E_ARG, "NULL state or work");
    FK_CHECK(dyn_sk_minhash_init(&st, 16, 3, work) == DYN_SK_OK, "init");
    dyn_sk_minhash_add(&st, NULL, 0);
    dyn_sk_minhash_get(&st, sig);
    for (i = 0; i < 16; i++)
        FK_CHECK(sig[i] == DYN_SK_EMPTY, "empty set slot %u = %x", i, sig[i]);
    FK_CHECK(isnan(dyn_sk_minhash_jaccard(sig, sig, 16)), "two empty signatures");
    FK_CHECK(isnan(dyn_sk_minhash_jaccard(sig, sig, 0)), "no slots");
    work[8000] = 5;
    dyn_sk_minhash_add(&st, work + 8000, 1);
    dyn_sk_minhash_get(&st, b);
    FK_CHECK(dyn_sk_minhash_jaccard(sig, b, 16) == 0.0 && dyn_sk_minhash_jaccard(b, sig, 16) == 0.0, "one empty signature");
    FK_CHECK(dyn_sk_minhash_jaccard(b, b, 16) == 1.0, "a signature against itself");
    for (i = 0; i < 16; i++)
        FK_CHECK(b[i] != DYN_SK_EMPTY && b[i] == b[0], "one element must win every slot");
    memcpy(sig, b, sizeof b);
    sig[3] ^= 1;
    sig[9] ^= 1;
    FK_CHECK(dyn_sk_minhash_jaccard(sig, b, 16) == 14.0 / 16.0, "14 of 16");
    sig[0] = b[0] = DYN_SK_EMPTY;
    FK_CHECK(dyn_sk_minhash_jaccard(sig, b, 16) == 13.0 / 16.0, "an empty slot in both is not a match");
}

#define MH_GOLD_N 3
static const uint64_t mh_gold_in[MH_GOLD_N] = { 1, 2, 0xFFFFFFFFFFFFFFFFull };
static const uint32_t mh_gold_set[16] = { 0xaee03aeeu, 0x4de9859au, 0x5d0c509cu, 0x5d0c509cu, 0x4de9859au, 0xaee03aeeu, 0xaee03aeeu, 0xaee03aeeu, 0xaee03aeeu, 0x4de9859au, 0x4de9859au, 0x5d0c509cu, 0x5d0c509cu, 0x4de9859au, 0xaee03aeeu, 0x5d0c509cu };
static const uint32_t mh_gold_text[16] = { 0x56700d06u, 0x2f83146fu, 0x8a4fb576u, 0x56700d06u, 0xe7ba1b72u, 0x553b4886u, 0xe7ba1b72u, 0x31836ba4u, 0x2f83146fu, 0x84ddd468u, 0xccf898eeu, 0x84ddd468u, 0x2f83146fu, 0x31836ba4u, 0x3fbbb641u, 0xe7ba1b72u };

static void mh_gold_text_features(skm_list_t* l)
{
    static const char text[] = "The quick brown fox jumps over the lazy dog. \xE4\xB8\xAD\xE6\x96\x87 \xC3\x89t\xC3\xA9";
    skm_features((const uint8_t*)text, sizeof text - 1, DYN_SK_WORD, 2, 42, l);
}

static void case_mh_golden(void)
{
    uint32_t sig[16], want[16];
    skm_list_t l;
    unsigned i;
    memset(&l, 0, sizeof l);
    mh_of(mh_gold_in, MH_GOLD_N, 16, 0, sig);
    skm_minhash(mh_gold_in, MH_GOLD_N, 16, 0, want);
    FK_CHECK(!memcmp(sig, mh_gold_set, sizeof sig) && !memcmp(want, mh_gold_set, sizeof want), "MinHash v1 of {1, 2, max} changed");
    mh_gold_text_features(&l);
    mh_of(l.h, l.n, 16, 42, sig);
    skm_minhash(l.h, l.n, 16, 42, want);
    FK_CHECK(!memcmp(sig, mh_gold_text, sizeof sig) && !memcmp(want, mh_gold_text, sizeof want), "MinHash v1 of the pinned text changed");
    if (getenv("SKETCH_PRINT_GOLD")) {
        printf("set:");
        skm_minhash(mh_gold_in, MH_GOLD_N, 16, 0, want);
        for (i = 0; i < 16; i++)
            printf(" 0x%08xu,", want[i]);
        printf("\ntext:");
        skm_minhash(l.h, l.n, 16, 42, want);
        for (i = 0; i < 16; i++)
            printf(" 0x%08xu,", want[i]);
        printf("\n");
    }
    free(l.h);
}

static unsigned mh_k(fk_rng_t* r)
{
    if (fk_chance(r, 80))
        return 1 + fk_below(r, 96);
    if (fk_chance(r, 90))
        return 97 + fk_below(r, 400);
    return fk_chance(r, 50) ? DYN_SK_MAX_HASHES : 1024 + fk_below(r, 3000);
}

static void case_mh_model(void)
{
    static const size_t edges[] = { 0, 1, 2, 3, 4, 5, 8, 16, 511, 512, 513, 514, 1024, 1025 };
    static uint64_t h[6000], pool[6000];
    static uint32_t want[DYN_SK_MAX_HASHES], got[DYN_SK_MAX_HASHES];
    fk_rng_t r = fk_stream("minhash");
    unsigned long it, iters = fk_iters(1500);
    for (it = 0; it < iters; it++) {
        unsigned k = mh_k(&r);
        size_t cap = k > 512 ? 700 : 3000, n = fk_chance(&r, 40) ? edges[fk_below(&r, (uint32_t)N_OF(edges))] : fk_size(&r, (uint32_t)cap), distinct, i, at = 0;
        uint64_t seed = fk_chance(&r, 50) ? 0 : fk_next(&r);
        int kind = (int)fk_below(&r, 5);
        dyn_sk_minhash_t st;
        void* work;
        if (k > 512 && n > cap)
            n = cap;
        distinct = kind == 0 ? n + 1 : kind == 1 ? 1 + fk_below(&r, 4) : kind == 2 ? 1 + fk_below(&r, 600) : n + 1;
        for (i = 0; i < distinct && i < N_OF(pool); i++) {
            uint64_t x = kind == 3 ? (uint64_t)i * 256u : kind == 4 && i == 0 ? 0 : fk_next(&r);
            pool[i] = kind == 3 || (kind == 4 && i == 0) ? skm_unmix(x) ^ skm_seedmix(seed) : x;
        }
        for (i = 0; i < n; i++)
            h[i] = pool[kind == 0 ? i : kind == 4 && i % 3 == 0 ? 0 : fk_below(&r, (uint32_t)distinct)];
        mh_state(&st, k, seed, &work);
        while (at < n) {
            size_t m = 1 + fk_below(&r, fk_chance(&r, 50) ? 700 : 5);
            if (m > n - at)
                m = n - at;
            dyn_sk_minhash_add(&st, h + at, m);
            at += m;
            if (fk_chance(&r, 2)) {
                skm_minhash(h, at, k, seed, want);
                dyn_sk_minhash_get(&st, got);
                FK_CHECK(!memcmp(got, want, k * 4), "it %lu mid-stream k %u at %zu of %zu kind %d", it, k, at, n, kind);
            }
        }
        skm_minhash(h, n, k, seed, want);
        dyn_sk_minhash_get(&st, got);
        FK_CHECK(!memcmp(got, want, k * 4), "it %lu k %u n %zu kind %d seed %llx differs from the model", it, k, n, kind, (unsigned long long)seed);
        for (i = n; i > 1; i--) {
            size_t j = fk_below(&r, (uint32_t)i);
            uint64_t t = h[i - 1];
            h[i - 1] = h[j];
            h[j] = t;
        }
        dyn_sk_minhash_add(&st, h, n);
        dyn_sk_minhash_get(&st, got);
        FK_CHECK(!memcmp(got, want, k * 4), "it %lu k %u n %zu kind %d: repeats or order changed the signature", it, k, n, kind);
        free(work);
        if (fk_fails)
            break;
    }
}

static double mh_error(fk_rng_t* r, size_t d, double j, unsigned k, unsigned long trials, double* mean)
{
    static uint64_t a[65536], b[65536], u[65536];
    static uint32_t sa[256], sb[256];
    double sq = 0, sum = 0;
    size_t shared = (size_t)(j * (double)d + 0.5), na, nb, i;
    unsigned long t;
    for (t = 0; t < trials; t++) {
        uint64_t seed = fk_next(r);
        double got;
        na = nb = 0;
        for (i = 0; i < d; i++)
            u[i] = fk_next(r);
        for (i = 0; i < d; i++) {
            if (i < shared || (i - shared) % 2 == 0)
                a[na++] = u[i];
            if (i < shared || (i - shared) % 2 == 1)
                b[nb++] = u[i];
        }
        mh_of(a, na, k, seed, sa);
        mh_of(b, nb, k, seed, sb);
        got = dyn_sk_minhash_jaccard(sa, sb, k);
        sum += got;
        sq += (got - (double)shared / (double)d) * (got - (double)shared / (double)d);
    }
    *mean = sum / (double)trials;
    return sqrt(sq / (double)trials);
}

static void case_mh_accuracy(void)
{
    static const size_t D[] = { 8, 64, 1024, 8192, 65536 };
    static const double J[] = { 0.25, 0.5, 0.875 };
    fk_rng_t r = fk_stream("accuracy");
    unsigned long trials = fk_iters(1600);
    unsigned d, j, k = 128;
    for (d = 0; d < N_OF(D); d++) {
        for (j = 0; j < N_OF(J); j++) {
            unsigned long t = trials;
            double mean, rmse = mh_error(&r, D[d], J[j], k, t, &mean), bin = sqrt(J[j] * (1 - J[j]) / k);
            printf("minhash d %6zu J %.3f k %u: mean %.4f rmse %.4f = %.2f x sqrt(J(1-J)/k)\n", D[d], J[j], k, mean, rmse, rmse / bin);
            FK_CHECK(rmse <= 1.1 * bin, "d %zu J %.3f: rmse %.4f over 1.1 x %.4f", D[d], J[j], rmse, bin);
            FK_CHECK(fabs(mean - J[j]) <= 5 * bin / sqrt((double)t), "d %zu J %.3f: biased, mean %.4f", D[d], J[j], mean);
        }
    }
}

#define RUN(name, fn)          \
    do {                       \
        if (fk_only(name)) {   \
            fk_case = name;    \
            fn();              \
        }                      \
    } while (0)

int main(void)
{
    fk_init("test_sketchk");
    alarm((unsigned)fk_iters(120));
    dyn_tk_set_allocator(k_malloc, k_realloc, k_free);
    RUN("golden", case_golden);
    RUN("pinned", case_pinned);
    RUN("args", check_args);
    RUN("random", case_random);
    RUN("cuts", case_cuts);
    RUN("long", case_long);
    RUN("poll", case_poll);
    RUN("stop", case_stop);
    RUN("oom", case_oom);
    RUN("memory", case_memory);
    RUN("kernels", case_kernels);
    RUN("ties", case_ties);
    RUN("weighted", case_weighted);
    RUN("minhash-args", case_mh_args);
    RUN("minhash-golden", case_mh_golden);
    RUN("minhash-model", case_mh_model);
    RUN("minhash-accuracy", case_mh_accuracy);
    FK_CHECK(live == 0, "%ld blocks still allocated", live);
    return fk_done("test_sketchk");
}
