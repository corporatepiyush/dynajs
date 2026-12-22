// covers: c:src/core/textk/textk-utf8.c c:src/core/textk/textk-vocab.c c:src/core/textk/textk-bpe.c c:src/core/textk/textk-split.c c:src/core/textk/textk-mem.c
// src/core/textk as a standalone C17 library (no engine). Oracles: tiktoken's byte_pair_merge transcribed as tkm_bpe in
// src/fuzz/textk_model.h (linear-search vocabulary, shares no code with the hash/heap/cache paths), an independent UTF-8 validator,
// hand-derived pre-token splits, and (test_textk_oracle.c) libregexp on the real tiktoken patterns.
// Mutants killed by this file: leftmost-min merge tie (D ties), cache key compare, heap vs scan equivalence (large_min),
// special longest-match, resumable cut, count-only, disallowed pre-scan, dense-rank limit, base64 padding, CRLF lines, OOM atomicity.
// Usage: test_textk_core (DYN_FUZZ_SEED, DYN_FUZZ_ITERS, DYN_FUZZ_ONLY=case[,case]); run from the repo root.
#include "dyn-textk.h"
#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/textk_model.h"

static long oom_calls, oom_at;

static void* oom_malloc(size_t n)
{
    if (oom_at && ++oom_calls == oom_at)
        return NULL;
    return malloc(n);
}

static void* oom_realloc(void* p, size_t n)
{
    if (oom_at && ++oom_calls == oom_at)
        return NULL;
    return realloc(p, n);
}

static int ref_valid(const uint8_t* s, size_t n, size_t* bad)
{
    size_t i = 0;
    while (i < n) {
        uint32_t c = s[i], cp, min;
        size_t need, k;
        if (c < 0x80) {
            i++;
            continue;
        }
        if (c >= 0xC0 && c < 0xE0) {
            need = 1;
            cp = c & 0x1F;
            min = 0x80;
        } else if (c >= 0xE0 && c < 0xF0) {
            need = 2;
            cp = c & 0x0F;
            min = 0x800;
        } else if (c >= 0xF0 && c < 0xF8) {
            need = 3;
            cp = c & 0x07;
            min = 0x10000;
        } else {
            goto bad_at;
        }
        if (i + need >= n + 0 && i + need > n - 1 + 0 && i + need > n - 1)
            goto bad_at;
        for (k = 1; k <= need; k++) {
            if ((s[i + k] & 0xC0) != 0x80)
                goto bad_at;
            cp = (cp << 6) | (s[i + k] & 0x3F);
        }
        if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp < 0xE000))
            goto bad_at;
        i += need + 1;
    }
    return 1;
bad_at:
    *bad = i;
    return 0;
}

static void t_utf8(void)
{
    static const struct {
        const char* s;
        size_t n;
        int ok;
        size_t bad;
    } V[] = {
        { "", 0, 1, 0 },
        { "abc", 3, 1, 0 },
        { "\xC3\xA9", 2, 1, 0 },
        { "\xE2\x82\xAC", 3, 1, 0 },
        { "\xF0\x9F\x98\x80", 4, 1, 0 },
        { "\xC0\x80", 2, 0, 0 },
        { "\xC1\xBF", 2, 0, 0 },
        { "\xE0\x80\x80", 3, 0, 0 },
        { "\xE0\x9F\xBF", 3, 0, 0 },
        { "\xED\xA0\x80", 3, 0, 0 },
        { "\xED\x9F\xBF", 3, 1, 0 },
        { "\xF0\x80\x80\x80", 4, 0, 0 },
        { "\xF4\x90\x80\x80", 4, 0, 0 },
        { "\xF4\x8F\xBF\xBF", 4, 1, 0 },
        { "\xF8\x88\x80\x80\x80", 5, 0, 0 },
        { "\x80", 1, 0, 0 },
        { "ab\xC3", 3, 0, 2 },
        { "abcdefgh\xE2\x82", 10, 0, 8 },
        { "abcdefghijklmnop\xFF", 17, 0, 16 },
        { "\xF0\x9F\x98", 3, 0, 0 },
    };
    size_t i;
    fk_rng_t r = fk_stream("utf8");
    unsigned long it, iters = fk_iters(60000);
    for (i = 0; i < sizeof V / sizeof V[0]; i++) {
        size_t bad = 99;
        int ok = dyn_tk_utf8_valid((const uint8_t*)V[i].s, V[i].n, &bad);
        FK_CHECK(ok == V[i].ok && (ok || bad == V[i].bad), "vector %zu: ok %d bad %zu", i, ok, bad);
    }
    for (it = 0; it < iters; it++) {
        uint8_t b[24];
        size_t n = fk_below(&r, 20), bad1 = 0, bad2 = 0;
        int a, c;
        if (fk_chance(&r, 50))
            fk_pick_bytes(&r, b, n, "a\x80\xBF\xC2\xDF\xE0\xED\xEF\xF0\xF4\xF5\xA0\x9F\x8F\x90");
        else
            fk_bytes(&r, b, n);
        a = dyn_tk_utf8_valid(b, n, &bad1);
        c = ref_valid(b, n, &bad2);
        FK_CHECK(a == c && (a || bad1 == bad2), "utf8 differential: n %zu got %d/%zu want %d/%zu", n, a, bad1, c, bad2);
    }
}

static void t_scrub(void)
{
    static const struct {
        const char* in;
        size_t n;
        const char* want;
    } V[] = {
        { "\xFF\xFE", 2, "\xEF\xBF\xBD\xEF\xBF\xBD" },
        { "\xF0\x9F", 2, "\xEF\xBF\xBD" },
        { "\xF0\x9F\x98", 3, "\xEF\xBF\xBD" },
        { "\xED\xA0\x80", 3, "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD" },
        { "a\x80" "b", 3, "a\xEF\xBF\xBD" "b" },
        { "\xF4\x90\x80\x80", 4, "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD" },
        { "\xE2\x82" "A", 3, "\xEF\xBF\xBD" "A" },
        { "\xC3(", 2, "\xEF\xBF\xBD(" },
        { "\xC0\x80", 2, "\xEF\xBF\xBD\xEF\xBF\xBD" },
        { "\xE0\x80\x80", 3, "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD" },
        { "ok \xC3\xA9 \xF0\x9F\x98\x80", 10, "ok \xC3\xA9 \xF0\x9F\x98\x80" },
    };
    size_t i;
    fk_rng_t r = fk_stream("scrub");
    unsigned long it;
    for (i = 0; i < sizeof V / sizeof V[0]; i++) {
        uint8_t out[64];
        size_t o = dyn_tk_utf8_scrub((const uint8_t*)V[i].in, V[i].n, out);
        FK_CHECK(o == strlen(V[i].want) && memcmp(out, V[i].want, o) == 0, "scrub vector %zu", i);
    }
    for (it = 0; it < fk_iters(40000); it++) {
        uint8_t b[24], out[80];
        size_t n = fk_below(&r, 20), o, bad;
        fk_pick_bytes(&r, b, n, "a\x80\xBF\xC2\xDF\xE0\xED\xEF\xF0\xF4\xF5\xA0\x9F\x8F\x90");
        o = dyn_tk_utf8_scrub(b, n, out);
        FK_CHECK(dyn_tk_utf8_valid(out, o, &bad), "scrub output is valid UTF-8");
        if (dyn_tk_utf8_valid(b, n, NULL))
            FK_CHECK(o == n && memcmp(out, b, n) == 0, "scrub of valid UTF-8 is the identity");
    }
}

static void t_tables(void)
{
    static const uint32_t WS[] = { 9, 10, 11, 12, 13, 0x20, 0x85, 0xA0, 0x1680, 0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006, 0x2007, 0x2008, 0x2009, 0x200A, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000 };
    static const struct {
        uint32_t cp;
        unsigned gc;
    } G[] = { { 'A', DYN_TK_GC_LU }, { 'z', DYN_TK_GC_LL }, { 0x1C5, DYN_TK_GC_LT }, { 0x2B0, DYN_TK_GC_LM }, { 0x4E00, DYN_TK_GC_LO },
        { 0x300, DYN_TK_GC_MN }, { 0x903, DYN_TK_GC_MC }, { 0x20DD, DYN_TK_GC_ME }, { '7', DYN_TK_GC_ND }, { 0x2160, DYN_TK_GC_NL },
        { 0xBD, DYN_TK_GC_NO }, { '_', DYN_TK_GC_PC }, { '-', DYN_TK_GC_PD }, { '(', DYN_TK_GC_PS }, { ')', DYN_TK_GC_PE },
        { 0xAB, DYN_TK_GC_PI }, { 0xBB, DYN_TK_GC_PF }, { '!', DYN_TK_GC_PO }, { '+', DYN_TK_GC_SM }, { '$', DYN_TK_GC_SC },
        { '^', DYN_TK_GC_SK }, { 0xA9, DYN_TK_GC_SO }, { ' ', DYN_TK_GC_ZS }, { 0x2028, DYN_TK_GC_ZL }, { 0x2029, DYN_TK_GC_ZP },
        { 0, DYN_TK_GC_CC }, { 0xAD, DYN_TK_GC_CF }, { 0xD800, DYN_TK_GC_CS }, { 0xE000, DYN_TK_GC_CO }, { 0x378, DYN_TK_GC_CN },
        { 0x10FFFF, DYN_TK_GC_CN }, { 0x110000, DYN_TK_GC_CN }, { 0xFFFFFFFFu, DYN_TK_GC_CN }, { 0x1F600, DYN_TK_GC_SO }, { 0x10400, DYN_TK_GC_LU }, { 0x10428, DYN_TK_GC_LL },
        { 0x20000, DYN_TK_GC_LO }, { 0xFEFF, DYN_TK_GC_CF }, { 0x200B, DYN_TK_GC_CF } };
    uint32_t cp;
    unsigned n = 0;
    size_t i, k;
    for (i = 0; i < sizeof G / sizeof G[0]; i++)
        FK_CHECK(dyn_tk_gc(G[i].cp) == G[i].gc, "gc U+%X is %u want %u", G[i].cp, dyn_tk_gc(G[i].cp), G[i].gc);
    for (cp = 0; cp < 0x110000; cp++) {
        int want = 0;
        for (k = 0; k < sizeof WS / sizeof WS[0]; k++)
            want |= WS[k] == cp;
        FK_CHECK(dyn_tk_is_space(cp) == want, "White_Space U+%X is %d want %d", cp, dyn_tk_is_space(cp), want);
        n += (unsigned)dyn_tk_is_space(cp);
    }
    FK_CHECK(n == 25, "White_Space count %u", n);
}

static size_t split_all(int pat, const char* s, size_t n, size_t* ends)
{
    size_t pos = 0, k = 0;
    while (pos < n) {
        size_t e = dyn_tk_split_next(pat, (const uint8_t*)s, n, pos);
        ends[k++] = e;
        pos = e;
    }
    return k;
}

static void t_split(void)
{
    static const struct {
        int pat;
        const char* s;
        const char* want;
    } V[] = {
        { 0, "hello world", "hello| world" },
        { 0, "don't", "don|'t" },
        { 0, "'rer", "'re|r" },
        { 0, "'S'T'D'M'LL'Ve're", "'S|'T|'D|'M|'LL|'Ve|'re" },
        { 0, "a  b", "a| | b" },
        { 0, "a   \n  b", "a|   \n| | b" },
        { 0, "x \n", "x| \n" },
        { 0, "1234567", "123|456|7" },
        { 0, "$a", "$a" },
        { 0, "$$a", "$$|a" },
        { 0, "\n\nab", "\n\n|ab" },
        { 0, "ab   ", "ab|   " },
        { 0, "ab  \tc", "ab|  |\tc" },
        { 0, "foo!!\n\nbar", "foo|!!\n\n|bar" },
        { 0, " !x", " !|x" },
        { 0, "a\xC2\x85" "b", "a|\xC2\x85" "b" },
        { 0, "\xEF\xBB\xBF" "a", "\xEF\xBB\xBF" "a" },
        { 1, "hello world", "hello| world" },
        { 1, "HelloWorld", "Hello|World" },
        { 1, "ABC", "ABC" },
        { 1, "ABc", "ABc" },
        { 1, "don't DON'T", "don't| DON'T" },
        { 1, "x/y//z", "x|/y|//|z" },
        { 1, "a!!/\n/b", "a|!!/\n/|b" },
        { 1, "a \n b", "a| \n| b" },
        { 1, "a  ", "a|  " },
        { 1, "12345", "123|45" },
        { 1, "\xCE\xA3\xCE\xB1", "\xCE\xA3\xCE\xB1" },
        { 1, "\xE4\xB8\xAD\xE6\x96\x87", "\xE4\xB8\xAD\xE6\x96\x87" },
        { 1, "\xCC\x81" "ab", "\xCC\x81" "ab" },
        { 1, "x\xC5\xBFs", "x\xC5\xBFs" },
    };
    size_t i;
    for (i = 0; i < sizeof V / sizeof V[0]; i++) {
        size_t ends[64], k, n = strlen(V[i].s), at = 0;
        char got[256];
        size_t g = 0, j;
        k = split_all(V[i].pat, V[i].s, n, ends);
        for (j = 0; j < k; j++) {
            if (j)
                got[g++] = '|';
            memcpy(got + g, V[i].s + at, ends[j] - at);
            g += ends[j] - at;
            at = ends[j];
        }
        got[g] = 0;
        FK_CHECK(strcmp(got, V[i].want) == 0, "split pat %d vector %zu: got [%s] want [%s]", V[i].pat, i, got, V[i].want);
    }
}

typedef struct {
    tkm_vocab_t m;
    char* text;
    size_t textn;
    dyn_tk_vocab_t* v;
} tk_fix_t;

static int fix_make(tk_fix_t* f, tkm_rng_t* r, const char* alpha, uint32_t extra, size_t maxlen, int pat, const dyn_tk_special_t* sp, size_t nsp)
{
    dyn_tk_err_t err;
    tkm_make(r, alpha, extra, maxlen, &f->m);
    f->text = tkm_serialize(&f->m, &f->textn, (int)tkm_below(r, 2));
    f->v = dyn_tk_vocab_parse((const uint8_t*)f->text, f->textn, pat, sp, nsp, &err);
    return f->v != NULL;
}

static void fix_free(tk_fix_t* f)
{
    dyn_tk_vocab_unref(f->v);
    free(f->text);
    tkm_free(&f->m);
}

static size_t model_encode(const tk_fix_t* f, const uint8_t* s, size_t n, uint32_t* out)
{
    size_t pos = 0, c = 0;
    while (pos < n) {
        size_t e = dyn_tk_split_next(dyn_tk_vocab_pattern(f->v), s, n, pos);
        c += tkm_bpe(&f->m, s + pos, e - pos, out + c);
        pos = e;
    }
    return c;
}

static void t_bpe_model(void)
{
    static const char* const AL[] = { "ab", "abc", "a b", "ab \n", "aab.", ("\xC3\xA9" "ab ") };
    fk_rng_t r = fk_stream("bpe_model");
    tkm_rng_t mr;
    unsigned long it, iters = fk_iters(300);
    mr.s = fk_next(&r);
    for (it = 0; it < iters; it++) {
        tk_fix_t f;
        const char* alpha = AL[fk_below(&r, 6)];
        uint8_t text[400];
        uint32_t want[400], got[400];
        size_t n, wc, i, cfg;
        int pat = (int)fk_below(&r, 2);
        if (!fix_make(&f, &mr, alpha, fk_below(&r, 500), 2 + fk_below(&r, 12), pat, NULL, 0)) {
            FK_CHECK(0, "vocab parse failed");
            return;
        }
        n = fk_below(&r, 300);
        for (i = 0; i < n;) {
            size_t l = 1 + fk_below(&r, 6), j;
            const char* a = alpha;
            for (j = 0; j < l && i < n; j++) {
                const char* q = a + fk_below(&r, (uint32_t)strlen(a));
                if ((uint8_t)*q >= 0xC0) {
                    if (i + 2 > n)
                        break;
                    text[i++] = (uint8_t)q[0];
                    text[i++] = (uint8_t)q[1];
                } else if ((uint8_t)*q < 0x80) {
                    text[i++] = (uint8_t)*q;
                }
            }
            if (i >= n)
                break;
        }
        if (!dyn_tk_utf8_valid(text, i, NULL)) {
            fix_free(&f);
            continue;
        }
        n = i;
        wc = model_encode(&f, text, n, want);
        for (cfg = 0; cfg < 4; cfg++) {
            dyn_tk_enc_t* e = dyn_tk_enc_new(f.v, (cfg & 1) ? 64 : 0);
            dyn_tk_out_t out;
            size_t rd = 0, pass;
            memset(&out, 0, sizeof out);
            out.ids = got;
            out.cap = 400;
            if (cfg & 2)
                dyn_tk_enc_set_large_min(e, 2);
            for (pass = 0; pass < 2; pass++) {
                out.n = 0;
                FK_CHECK(dyn_tk_encode(e, text, n, NULL, &out, &rd) == 0 && rd == n, "encode rc/read cfg %zu", cfg);
                FK_CHECK(out.n == wc && memcmp(got, want, wc * sizeof got[0]) == 0, "bpe cfg %zu pass %zu alpha [%s] n %zu: %zu vs model %zu ids", cfg, pass, alpha, n, out.n, wc);
            }
            dyn_tk_enc_free(e);
        }
        fix_free(&f);
        if (fk_fails)
            return;
    }
}

static void t_ties_and_runs(void)
{
    tkm_rng_t mr;
    unsigned k;
    mr.s = 12345;
    for (k = 0; k < 40; k++) {
        tk_fix_t f;
        uint8_t text[1024];
        uint32_t want[1024], got[1024];
        size_t n = 1 + (size_t)k * 9, wc, i, cfg;
        if (!fix_make(&f, &mr, "a", 40, 8, k & 1, NULL, 0)) {
            FK_CHECK(0, "vocab parse failed");
            return;
        }
        for (i = 0; i < n; i++)
            text[i] = 'a';
        wc = model_encode(&f, text, n, want);
        for (cfg = 0; cfg < 4; cfg++) {
            dyn_tk_enc_t* e = dyn_tk_enc_new(f.v, (cfg & 1) ? 16 : 0);
            dyn_tk_out_t out;
            memset(&out, 0, sizeof out);
            out.ids = got;
            out.cap = 1024;
            if (cfg & 2)
                dyn_tk_enc_set_large_min(e, 2);
            FK_CHECK(dyn_tk_encode(e, text, n, NULL, &out, NULL) == 0 && out.n == wc && memcmp(got, want, wc * sizeof got[0]) == 0, "a-run n %zu cfg %zu: %zu vs %zu", n, cfg, out.n, wc);
            dyn_tk_enc_free(e);
        }
        fix_free(&f);
    }
}

static void t_resume_count(void)
{
    fk_rng_t r = fk_stream("resume");
    tkm_rng_t mr;
    unsigned long it, iters = fk_iters(120);
    static const dyn_tk_special_t SP[] = { { (const uint8_t*)"<|e|>", 5, 4000 }, { (const uint8_t*)"<|f|>", 5, 4001 } };
    mr.s = fk_next(&r);
    for (it = 0; it < iters; it++) {
        tk_fix_t f;
        uint8_t text[600];
        uint8_t mode[2] = { DYN_TK_MODE_ALLOW, (uint8_t)fk_below(&r, 2) ? DYN_TK_MODE_ALLOW : DYN_TK_MODE_TEXT };
        uint32_t whole[700], chunk[700];
        size_t n = 0, wc, at, cw, cap;
        dyn_tk_enc_t* e;
        dyn_tk_out_t out;
        size_t rd;
        if (!fix_make(&f, &mr, "ab \n", 100, 6, (int)fk_below(&r, 2), SP, 2)) {
            FK_CHECK(0, "vocab parse failed");
            return;
        }
        while (n < 500) {
            uint32_t k = fk_below(&r, 10);
            if (k == 0) {
                memcpy(text + n, "<|e|>", 5);
                n += 5;
            } else if (k == 1) {
                memcpy(text + n, "<|f|>", 5);
                n += 5;
            } else {
                text[n++] = (uint8_t)"ab \n"[fk_below(&r, 4)];
            }
        }
        e = dyn_tk_enc_new(f.v, 32);
        memset(&out, 0, sizeof out);
        out.ids = whole;
        out.cap = 700;
        FK_CHECK(dyn_tk_encode(e, text, n, mode, &out, &rd) == 0 && rd == n, "oneshot");
        wc = out.n;
        memset(&out, 0, sizeof out);
        FK_CHECK(dyn_tk_encode(e, text, n, mode, &out, &rd) == 0 && out.n == wc && rd == n, "count-only %zu vs %zu", out.n, wc);
        memset(&out, 0, sizeof out);
        out.grow = 1;
        FK_CHECK(dyn_tk_encode(e, text, n, mode, &out, &rd) == 0 && out.n == wc && memcmp(out.ids, whole, wc * sizeof whole[0]) == 0, "grow");
        free(out.ids);
        at = 0;
        cw = 0;
        cap = 1 + fk_below(&r, 40);
        while (at < n) {
            size_t step;
            memset(&out, 0, sizeof out);
            out.ids = chunk;
            out.cap = cap;
            FK_CHECK(dyn_tk_encode(e, text + at, n - at, mode, &out, &step) == 0, "chunk rc");
            if (step == 0) {
                FK_CHECK(out.n == 0, "no progress but wrote %zu", out.n);
                cap += 1 + fk_below(&r, 40);
                if (cap > 700)
                    break;
                continue;
            }
            FK_CHECK(out.n <= cap, "chunk overflow");
            memcpy(whole + 0 * cw, whole, 0);
            {
                size_t j;
                for (j = 0; j < out.n; j++)
                    FK_CHECK(cw + j < wc && chunk[j] == whole[cw + j], "chunk id %zu at %zu", j, at);
            }
            cw += out.n;
            at += step;
        }
        FK_CHECK(at == n && cw == wc, "resume covered %zu/%zu bytes, %zu/%zu ids", at, n, cw, wc);
        dyn_tk_enc_free(e);
        fix_free(&f);
    }
}

static void t_specials(void)
{
    static const dyn_tk_special_t SP[] = { { (const uint8_t*)"<|a|>", 5, 4000 }, { (const uint8_t*)"<|a|>x", 6, 4001 }, { (const uint8_t*)"<", 1, 4002 }, { (const uint8_t*)"zz", 2, 4003 } };
    tkm_rng_t mr;
    tk_fix_t f;
    dyn_tk_enc_t* e;
    uint32_t ids[64];
    dyn_tk_out_t out;
    size_t rd;
    uint8_t m[4];
    const char* t1 = "ab<|a|>xcd<|a|>";
    mr.s = 7;
    if (!fix_make(&f, &mr, "ab", 10, 4, 0, SP, 4)) {
        FK_CHECK(0, "vocab parse failed");
        return;
    }
    e = dyn_tk_enc_new(f.v, 0);
    memset(m, DYN_TK_MODE_ALLOW, 4);
    memset(&out, 0, sizeof out);
    out.ids = ids;
    out.cap = 64;
    FK_CHECK(dyn_tk_encode(e, (const uint8_t*)t1, strlen(t1), m, &out, &rd) == 0, "allow all");
    FK_CHECK(out.n >= 4 && ids[out.n - 1] == 4000, "trailing special");
    {
        size_t j, seen = 0;
        for (j = 0; j < out.n; j++)
            if (ids[j] == 4001)
                seen++;
        FK_CHECK(seen == 1, "longest special wins (<|a|>x): %zu", seen);
    }
    m[0] = DYN_TK_MODE_DENY;
    memset(&out, 0, sizeof out);
    out.ids = ids;
    out.cap = 64;
    FK_CHECK(dyn_tk_encode(e, (const uint8_t*)t1, strlen(t1), m, &out, &rd) == DYN_TK_E_SPECIAL, "deny");
    FK_CHECK(dyn_tk_enc_hit_offset(e) == 2 && dyn_tk_enc_hit_index(e) == 0 && out.n == 0, "deny hit %zu idx %zu wrote %zu", dyn_tk_enc_hit_offset(e), dyn_tk_enc_hit_index(e), out.n);
    m[0] = DYN_TK_MODE_TEXT;
    m[1] = DYN_TK_MODE_TEXT;
    m[2] = DYN_TK_MODE_ALLOW;
    memset(&out, 0, sizeof out);
    out.ids = ids;
    out.cap = 64;
    FK_CHECK(dyn_tk_encode(e, (const uint8_t*)"a<b", 3, m, &out, &rd) == 0 && out.n == 3 && ids[1] == 4002, "single-byte special inside text: n %zu", out.n);
    {
        uint8_t m2[4] = { 0, 0, 0, DYN_TK_MODE_ALLOW };
        memset(&out, 0, sizeof out);
        out.ids = ids;
        out.cap = 64;
        FK_CHECK(dyn_tk_encode(e, (const uint8_t*)"zzzzz", 5, m2, &out, &rd) == 0 && out.n == 3 && ids[0] == 4003 && ids[1] == 4003, "zz zz z");
    }
    {
        uint8_t m3[4] = { DYN_TK_MODE_ALLOW, 0, 0, 0 };
        uint32_t a[8], b[8];
        size_t na, nb;
        memset(&out, 0, sizeof out);
        out.ids = a;
        out.cap = 8;
        FK_CHECK(dyn_tk_encode(e, (const uint8_t*)"  <|a|>", 7, m3, &out, &rd) == 0, "ws before special");
        na = out.n;
        memset(&out, 0, sizeof out);
        out.ids = b;
        out.cap = 8;
        FK_CHECK(dyn_tk_encode(e, (const uint8_t*)"  ", 2, m3, &out, &rd) == 0, "ws alone");
        nb = out.n;
        FK_CHECK(na == nb + 1 && memcmp(a, b, nb * sizeof a[0]) == 0 && a[na - 1] == 4000, "end-of-segment anchors the whitespace alternatives");
    }
    dyn_tk_enc_free(e);
    fix_free(&f);
}

static void t_decode(void)
{
    fk_rng_t r = fk_stream("decode");
    tkm_rng_t mr;
    unsigned long it, iters = fk_iters(100);
    static const dyn_tk_special_t SP[] = { { (const uint8_t*)"<|s|>", 5, 4000 } };
    mr.s = fk_next(&r);
    for (it = 0; it < iters; it++) {
        tk_fix_t f;
        uint32_t ids[50];
        uint8_t buf[4096], want[4096];
        size_t n = fk_below(&r, 50), i, total = 0, w = 0, bad = 0;
        if (!fix_make(&f, &mr, "ab \n", 200, 7, 0, SP, 1)) {
            FK_CHECK(0, "vocab parse failed");
            return;
        }
        for (i = 0; i < n; i++) {
            ids[i] = fk_chance(&r, 10) ? 4000 : fk_below(&r, f.m.n);
            if (ids[i] == 4000) {
                memcpy(want + w, "<|s|>", 5);
                w += 5;
            } else {
                memcpy(want + w, f.m.tok[ids[i]], f.m.len[ids[i]]);
                w += f.m.len[ids[i]];
            }
        }
        FK_CHECK(dyn_tk_decode_size(f.v, ids, n, &total, &bad) == 0 && total == w, "decode size %zu vs %zu", total, w);
        dyn_tk_decode_into(f.v, ids, n, buf);
        FK_CHECK(memcmp(buf, want, w) == 0, "decode bytes");
        if (n) {
            size_t k = fk_below(&r, (uint32_t)n);
            ids[k] = fk_chance(&r, 50) ? 4001 : 0xFFFFFFFFu;
            FK_CHECK(dyn_tk_decode_size(f.v, ids, n, &total, &bad) == DYN_TK_E_ID && bad == k, "decode unknown id index %zu vs %zu", bad, k);
        }
        fix_free(&f);
    }
}

static void t_parse(void)
{
    tkm_rng_t mr;
    tk_fix_t f;
    dyn_tk_err_t err;
    char* t;
    size_t tn, i;
    uint8_t* mut;
    dyn_tk_vocab_t* v;
    static const dyn_tk_special_t S1[] = { { (const uint8_t*)"<|x|>", 5, 3 } };
    static const dyn_tk_special_t S2[] = { { (const uint8_t*)"", 0, 900 } };
    static const dyn_tk_special_t S3[] = { { (const uint8_t*)"<|x|>", 5, 900 }, { (const uint8_t*)"<|x|>", 5, 901 } };
    static const dyn_tk_special_t S4[] = { { (const uint8_t*)"<|x|>", 5, 900 }, { (const uint8_t*)"<|y|>", 5, 900 } };
    static const dyn_tk_special_t S5[] = { { (const uint8_t*)"<|x|>", 5, 0x1000000u } };
    mr.s = 99;
    FK_CHECK(fix_make(&f, &mr, "ab", 50, 5, 0, NULL, 0), "base vocab");
    t = f.text;
    tn = f.textn;
    FK_CHECK(dyn_tk_vocab_ranks(f.v) == f.m.n && dyn_tk_vocab_size(f.v) == f.m.n, "ranks/size");
#define PARSE_BAD(label, data, len, want, sp, nsp)                                                         \
    do {                                                                                                  \
        v = dyn_tk_vocab_parse((const uint8_t*)(data), (len), 0, (sp), (nsp), &err);                      \
        FK_CHECK(v == NULL && err.code == (want), "%s: got %p code %d want %d", label, (void*)v, err.code, (want)); \
        dyn_tk_vocab_unref(v);                                                                            \
    } while (0)
    PARSE_BAD("empty", "", 0, DYN_TK_E_BYTES, NULL, 0);
    PARSE_BAD("garbage", "!!!! 1\n", 7, DYN_TK_E_FORMAT, NULL, 0);
    PARSE_BAD("no rank", "QQ==\n", 5, DYN_TK_E_FORMAT, NULL, 0);
    PARSE_BAD("signed rank", "QQ== -1\n", 8, DYN_TK_E_FORMAT, NULL, 0);
    PARSE_BAD("rank junk", "QQ== 1x\n", 8, DYN_TK_E_FORMAT, NULL, 0);
    PARSE_BAD("three fields", "QQ== 1 2\n", 9, DYN_TK_E_FORMAT, NULL, 0);
    PARSE_BAD("huge rank", "QQ== 99999999999\n", 16, DYN_TK_E_LIMIT, NULL, 0);
    PARSE_BAD("rank over limit", "QQ== 16777216\n", 13, DYN_TK_E_LIMIT, NULL, 0);
    PARSE_BAD("unpadded", "QQ 1\n", 5, DYN_TK_E_FORMAT, NULL, 0);
    PARSE_BAD("bad pad bits", "QR== 1\n", 7, DYN_TK_E_FORMAT, NULL, 0);
    PARSE_BAD("empty token", "= 1\n", 4, DYN_TK_E_FORMAT, NULL, 0);
    PARSE_BAD("lacks bytes", "QQ== 0\nQg== 1\n", 14, DYN_TK_E_BYTES, NULL, 0);
    PARSE_BAD("special on rank", t, tn, DYN_TK_E_DUP, S1, 1);
    PARSE_BAD("empty special", t, tn, DYN_TK_E_ARG, S2, 1);
    PARSE_BAD("dup special text", t, tn, DYN_TK_E_DUP, S3, 2);
    PARSE_BAD("dup special id", t, tn, DYN_TK_E_DUP, S4, 2);
    PARSE_BAD("special id limit", t, tn, DYN_TK_E_LIMIT, S5, 1);
    mut = (uint8_t*)malloc(tn + 64);
    if (!mut)
        abort();
    memcpy(mut, t, tn);
    mut[0] = '!';
    PARSE_BAD("bad base64 first line", mut, tn, DYN_TK_E_FORMAT, NULL, 0);
    free(mut);
    {
        char* dup = (char*)malloc(tn + tn + 8);
        if (!dup)
            abort();
        memcpy(dup, t, tn);
        memcpy(dup + tn, t, tn);
        PARSE_BAD("duplicate everything", dup, tn * 2, DYN_TK_E_DUP, NULL, 0);
        free(dup);
    }
    {
        char* dt = (char*)malloc(tn + 80);
        if (!dt)
            abort();
        size_t k = tn;
        memcpy(dt, t, tn);
        k += (size_t)snprintf(dt + k, 40, "AA== %u\n", (unsigned)f.m.n);
        PARSE_BAD("duplicate token under a new rank", dt, k, DYN_TK_E_DUP, NULL, 0);
        free(dt);
    }
    {
        char* sp = (char*)malloc(tn + 80);
        if (!sp)
            abort();
        size_t k = tn;
        memcpy(sp, t, tn);
        k += (size_t)snprintf(sp + k, 24, "QQ== 1000000\n");
        PARSE_BAD("sparse rank", sp, k, DYN_TK_E_LIMIT, NULL, 0);
        free(sp);
    }
    for (i = 0; i < 2; i++) {
        char* v2 = (char*)malloc(tn + 8);
        if (!v2)
            abort();
        size_t k = tn;
        memcpy(v2, t, tn);
        if (i == 1 && k && v2[k - 1] == '\n')
            k--;
        v = dyn_tk_vocab_parse((const uint8_t*)v2, k, 0, NULL, 0, &err);
        FK_CHECK(v != NULL, "no final newline / blank handling %zu", i);
        dyn_tk_vocab_unref(v);
        free(v2);
    }
    {
        const uint8_t* p;
        size_t n;
        FK_CHECK(dyn_tk_token_bytes(f.v, 0, &p, &n) == 0 && n == f.m.len[0] && memcmp(p, f.m.tok[0], n) == 0, "token_bytes");
        FK_CHECK(dyn_tk_token_bytes(f.v, f.m.n, &p, &n) == DYN_TK_E_ID, "token_bytes beyond");
    }
    fix_free(&f);
}

static void t_oom(void)
{
    tkm_rng_t mr;
    tkm_vocab_t m;
    size_t tn, k;
    char* t;
    static const dyn_tk_special_t SP[] = { { (const uint8_t*)"<|s|>", 5, 4000 } };
    mr.s = 31;
    tkm_make(&mr, "ab ", 600, 8, &m);
    t = tkm_serialize(&m, &tn, 0);
    for (k = 1; k < 400; k++) {
        dyn_tk_vocab_t* v;
        dyn_tk_err_t err;
        dyn_tk_enc_t* e;
        uint32_t ids[64];
        dyn_tk_out_t out;
        size_t rd;
        int done = 0;
        uint8_t mode = DYN_TK_MODE_ALLOW;
        oom_calls = 0;
        oom_at = (long)k;
        dyn_tk_set_allocator(oom_malloc, oom_realloc, NULL);
        v = dyn_tk_vocab_parse((const uint8_t*)t, tn, 0, SP, 1, &err);
        if (!v) {
            FK_CHECK(err.code == DYN_TK_E_NOMEM, "oom at %zu: code %d", k, err.code);
        } else {
            e = dyn_tk_enc_new(v, 16);
            if (e) {
                const char* text = "abab ab<|s|>ba ab ab aaaa bbbb abababab ababababab ab ab ab abab";
                int rc;
                memset(&out, 0, sizeof out);
                out.grow = 1;
                rc = dyn_tk_encode(e, (const uint8_t*)text, strlen(text), &mode, &out, &rd);
                FK_CHECK(rc == 0 || rc == DYN_TK_E_NOMEM, "oom at %zu: encode rc %d", k, rc);
                free(out.ids);
                (void)ids;
                dyn_tk_enc_free(e);
            }
            dyn_tk_vocab_unref(v);
            done = oom_calls < oom_at;
        }
        oom_at = 0;
        dyn_tk_set_allocator(NULL, NULL, NULL);
        if (done)
            break;
    }
    FK_CHECK(k < 400, "oom sweep never completed without a failure point");
    free(t);
    tkm_free(&m);
}

static void t_hash_scale(void)
{
    tkm_rng_t mr;
    tk_fix_t f;
    uint32_t i;
    mr.s = 2024;
    if (!fix_make(&f, &mr, "abcdefgh", 20000, 64, 0, NULL, 0)) {
        FK_CHECK(0, "large vocab parse failed");
        return;
    }
    for (i = 0; i < f.m.n; i++) {
        const uint8_t* p;
        size_t n;
        uint32_t id[1];
        dyn_tk_enc_t* e;
        dyn_tk_out_t out;
        if (i % 7)
            continue;
        e = dyn_tk_enc_new(f.v, 0);
        memset(&out, 0, sizeof out);
        out.ids = id;
        out.cap = 1;
        if (!dyn_tk_utf8_valid(f.m.tok[i], f.m.len[i], NULL) || f.m.len[i] == 1 || dyn_tk_split_next(0, f.m.tok[i], f.m.len[i], 0) != f.m.len[i]) {
            dyn_tk_enc_free(e);
            continue;
        }
        FK_CHECK(dyn_tk_token_bytes(f.v, i, &p, &n) == 0 && n == f.m.len[i], "token bytes %u", i);
        FK_CHECK(dyn_tk_encode(e, f.m.tok[i], f.m.len[i], NULL, &out, NULL) == 0 && out.n == 1 && id[0] == i, "whole-token piece %u encodes to itself", i);
        dyn_tk_enc_free(e);
    }
    fix_free(&f);
}

int main(void)
{
    fk_init("test_textk_core");
    if (fk_only("utf8"))
        t_utf8();
    if (fk_only("scrub"))
        t_scrub();
    if (fk_only("tables"))
        t_tables();
    if (fk_only("split"))
        t_split();
    if (fk_only("bpe_model"))
        t_bpe_model();
    if (fk_only("ties_and_runs"))
        t_ties_and_runs();
    if (fk_only("resume"))
        t_resume_count();
    if (fk_only("specials"))
        t_specials();
    if (fk_only("decode"))
        t_decode();
    if (fk_only("parse"))
        t_parse();
    if (fk_only("oom"))
        t_oom();
    if (fk_only("hash_scale"))
        t_hash_scale();
    return fk_done("test_textk_core");
}
