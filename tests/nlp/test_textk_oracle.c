// covers: c:src/core/textk/textk-split.c c:src/core/textk/textk-tables.c -- the hand-coded cl100k_base and o200k_base pre-tokenizers
// against libregexp (Unicode 17, the engine's regexp) running tiktoken's real patterns (tiktoken_ext/openai_public.py): possessive
// quantifiers are written as plain greedy ones (equivalent there, see src/fuzz/textk_lre.h), \s is the Unicode White_Space class (JS
// \s differs at U+0085 and U+FEFF), and the contraction groups use the real (?i:...) modifier, so U+017F folds to s as in Rust's regex.
// Corpus: random strings over a pool of every class the patterns distinguish (Lu Ll Lt Lm Lo M N White_Space CR LF apostrophes slash
// punctuation astral letters, noncharacters, unassigned) plus fully random scalar values, with run-length bias so whitespace and
// letter runs of every length meet every alternative; piece boundaries must match at every offset.
// Usage: test_textk_oracle (DYN_FUZZ_SEED, DYN_FUZZ_ITERS); run from the repo root.
#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/textk_lre.h"

static const uint32_t POOL[] = {
    'a', 'b', 'z', 'A', 'B', 'Z', 's', 'S', 't', 'T', 'd', 'D', 'm', 'M', 'l', 'L', 'v', 'V', 'e', 'E', 'r', 'R', '0', '1', '9',
    ' ', ' ', ' ', '\t', '\n', '\n', '\r', '\r', 0x0B, 0x0C, 0x85, 0xA0, 0x1680, 0x2000, 0x200A, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000, 0xFEFF, 0x200B,
    '\'', '\'', '\'', '/', '/', '.', ',', '!', '$', '_', '-', '(', '"', 0xA9, 0xBF, 0x2022, 0x20AC,
    0xE9, 0xC9, 0x17F, 0x1C5, 0x1C4, 0x1C6, 0x2B0, 0x2B1, 0x4E00, 0x4E2D, 0x5D0, 0x3B1, 0x391, 0x3A3, 0x3C3, 0x41F, 0x43F,
    0x300, 0x301, 0x903, 0x20DD, 0x1F600, 0x1F44D, 0x10400, 0x10428, 0x20000, 0x661, 0x2160, 0xBD, 0x0E50, 0xFF10,
    0x378, 0xE000, 0xFFFF, 0x10FFFF, 0x1D7CE,
};

static size_t enc(uint32_t c, uint8_t* o)
{
    if (c < 0x80) {
        o[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (uint8_t)(0xC0 | (c >> 6));
        o[1] = (uint8_t)(0x80 | (c & 63));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (uint8_t)(0xE0 | (c >> 12));
        o[1] = (uint8_t)(0x80 | ((c >> 6) & 63));
        o[2] = (uint8_t)(0x80 | (c & 63));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | (c >> 18));
    o[1] = (uint8_t)(0x80 | ((c >> 12) & 63));
    o[2] = (uint8_t)(0x80 | ((c >> 6) & 63));
    o[3] = (uint8_t)(0x80 | (c & 63));
    return 4;
}

static uint32_t pick(fk_rng_t* r)
{
    uint32_t k = fk_below(r, 100);
    if (k < 8) {
        uint32_t c;
        do
            c = fk_below(r, 0x110000);
        while (c >= 0xD800 && c < 0xE000);
        return c;
    }
    return POOL[fk_below(r, sizeof POOL / sizeof POOL[0])];
}

static size_t gen(fk_rng_t* r, uint8_t* buf, size_t cap, size_t want)
{
    size_t n = 0;
    uint32_t sub[6];
    uint32_t ns = 1 + fk_below(r, 5), i;
    for (i = 0; i < ns; i++)
        sub[i] = pick(r);
    while (n + 4 <= cap && n < want) {
        uint32_t c;
        if (fk_chance(r, 45)) {
            uint32_t run = 1 + fk_below(r, 6);
            c = sub[fk_below(r, ns)];
            while (run-- && n + 4 <= cap)
                n += enc(c, buf + n);
        } else {
            c = pick(r);
            n += enc(c, buf + n);
        }
    }
    return n;
}

static void run(const tkl_t* t, int pat, fk_rng_t* r, unsigned long iters)
{
    unsigned long it;
    uint8_t buf[512];
    size_t ends[600], oe[600];
    for (it = 0; it < iters; it++) {
        size_t n = gen(r, buf, sizeof buf - 8, fk_size(r, 200)), pos = 0, k = 0, ok = 0, i;
        while (pos < n) {
            ends[k++] = dyn_tk_split_next(pat, buf, n, pos);
            if (ends[k - 1] <= pos) {
                FK_CHECK(0, "no progress at %zu", pos);
                return;
            }
            pos = ends[k - 1];
        }
        if (tkl_oracle_pieces(t, pat, buf, n, oe, &ok) != 0) {
            FK_CHECK(0, "oracle failed");
            return;
        }
        if (ok != k || memcmp(ends, oe, k * sizeof ends[0]) != 0) {
            size_t d = 0;
            while (d < k && d < ok && ends[d] == oe[d])
                d++;
            printf("  pattern %d n %zu piece %zu: ours end %zu, regexp end %zu; input:", pat, n, d, d < k ? ends[d] : (size_t)0, d < ok ? oe[d] : (size_t)0);
            for (i = 0; i < n; i++)
                printf(" %02x", buf[i]);
            printf("\n");
            FK_CHECK(0, "split differs from libregexp (pattern %d)", pat);
            if (fk_fails > 5)
                return;
        }
    }
}

int main(void)
{
    tkl_t t;
    fk_rng_t r;
    fk_init("test_textk_oracle");
    if (tkl_init(&t) != 0)
        return 2;
    r = fk_stream("cl100k");
    run(&t, DYN_TK_PAT_CL100K, &r, fk_iters(40000));
    r = fk_stream("o200k");
    run(&t, DYN_TK_PAT_O200K, &r, fk_iters(40000));
    tkl_free(&t);
    return fk_done("test_textk_oracle");
}
