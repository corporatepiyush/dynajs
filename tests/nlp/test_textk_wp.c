// covers: c:src/core/textk/textk-wp.c c:src/core/textk/textk-trie.c -- WordPiece (greedy longest-match-first, HuggingFace tokenizers 0.21 WordPiece::tokenize) on a
// byte trie with failure links (Song et al. 2021 LinMaxMatch) against two oracles that share no code with it: the textbook scan in this file
// (HF's loop transcribed over a linear-search vocabulary, char by char, "##" prepended after the first piece) and the in-library naive trie scan.
// Vocabularies are random over tiny alphabets (so every failure-link path, partial-character failures and prefix collisions occur), with
// start-literal tokens that begin with the prefix, single-character gaps and tokens that exist only as continuations.
// Mutants killed here: failure pop order, first-pop start/continuation length, end-of-word pop loop, max_chars, unk rollback, offsets.
// Usage: test_textk_wp (DYN_FUZZ_SEED, DYN_FUZZ_ITERS, DYN_FUZZ_ONLY); run from the repo root.
#include "dyn-textk.h"
#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/textk_hf_model.h"


static const char* ALPHAS[] = { "ab", "abc", "abcd", "ab\xC3\xA9", "a\xC3\xA9\xE4\xB8\xAD", "a#b", "abcde" };

static size_t rnd_str(fk_rng_t* r, const char* al, uint8_t* o, size_t minl, size_t maxl)
{
    size_t chars = 0, n = 0, want = minl + fk_below(r, (uint32_t)(maxl - minl + 1));
    size_t na = 0, i;
    uint8_t unit[16][4];
    size_t ul[16];
    const uint8_t* a = (const uint8_t*)al;
    while (a[i = 0] && a[0] && na < 16) {
        size_t l = tkh_clen(a[0]);
        memcpy(unit[na], a, l);
        ul[na++] = l;
        a += l;
    }
    for (; chars < want; chars++) {
        uint32_t u = fk_below(r, (uint32_t)na);
        memcpy(o + n, unit[u], ul[u]);
        n += ul[u];
    }
    (void)i;
    return n;
}

static void t_model(void)
{
    fk_rng_t r = fk_stream("wp_model");
    unsigned long it, iters = fk_iters(1500);
    for (it = 0; it < iters && fk_fails < 10; it++) {
        const char* al = ALPHAS[fk_below(&r, 7)];
        wpm_t m;
        dyn_tk_tok_t* toks;
        size_t ntok = 1 + fk_below(&r, 80), i, w;
        int rc;
        dyn_tk_wp_t* wp;
        uint32_t maxc = fk_chance(&r, 20) ? 1 + fk_below(&r, 6) : 100;
        m.t = xc(ntok + 2, sizeof *m.t);
        m.n = 0;
        m.plen = fk_chance(&r, 85) ? 2 : (fk_chance(&r, 50) ? 0 : 1);
        memcpy(m.prefix, "##", 2);
        m.max_chars = maxc;
        for (i = 0; i < ntok; i++) {
            size_t n = rnd_str(&r, al, m.t[m.n].text + (fk_chance(&r, 60) ? 0 : 0), 1, 5);
            m.t[m.n].n = n;
            if (fk_chance(&r, 55) && m.plen) {
                memmove(m.t[m.n].text + m.plen, m.t[m.n].text, n);
                memcpy(m.t[m.n].text, m.prefix, m.plen);
                m.t[m.n].n = n + m.plen;
            }
            m.t[m.n].id = (uint32_t)(m.n * 3 + 7);
            m.n++;
        }
        m.t[m.n].text[0] = '[';
        m.t[m.n].text[1] = 'U';
        m.t[m.n].n = 2;
        m.t[m.n].id = 9999;
        m.has_unk = fk_chance(&r, 90);
        m.unk_id = 9999;
        m.n++;
        toks = xc(m.n, sizeof *toks);
        for (i = 0; i < m.n; i++) {
            toks[i].p = m.t[i].text;
            toks[i].n = m.t[i].n;
            toks[i].id = m.t[i].id;
        }
        wp = dyn_tk_wp_new(toks, m.n, m.prefix, m.plen, maxc, m.has_unk, m.unk_id, 1u << 20, &rc);
        FK_CHECK(wp != NULL, "build failed rc %d", rc);
        if (!wp)
            break;
        for (w = 0; w < 60; w++) {
            uint8_t word[64];
            size_t wl = rnd_str(&r, al, word, 1, 9), mc = 0, k;
            uint32_t mids[80], moff[160];
            dyn_tk_ebuf_t b1, b2;
            int mrc = wpm_word(&m, word, wl, mids, moff, &mc), rc1, rc2;
            memset(&b1, 0, sizeof b1);
            memset(&b2, 0, sizeof b2);
            b1.want_off = b2.want_off = 1;
            rc1 = dyn_tk_wp_word(wp, word, wl, 5, &b1);
            rc2 = dyn_tk_wp_word_naive(wp, word, wl, 5, &b2);
            FK_CHECK(rc1 == mrc && rc2 == mrc, "rc fast %d naive %d model %d on word of %zu bytes", rc1, rc2, mrc, wl);
            if (mrc == 0) {
                FK_CHECK(b1.n == mc && b2.n == mc, "token count fast %zu naive %zu model %zu", b1.n, b2.n, mc);
                for (k = 0; k < mc && k < b1.n && k < b2.n; k++) {
                    FK_CHECK(b1.ids[k] == mids[k] && b2.ids[k] == mids[k], "id %zu: fast %u naive %u model %u", k, b1.ids[k], b2.ids[k], mids[k]);
                    FK_CHECK(b1.off[2 * k] == moff[2 * k] + 5 && b1.off[2 * k + 1] == moff[2 * k + 1] + 5, "offsets of token %zu", k);
                    FK_CHECK(b2.off[2 * k] == moff[2 * k] + 5 && b2.off[2 * k + 1] == moff[2 * k + 1] + 5, "naive offsets of token %zu", k);
                }
            }
            dyn_tk_ebuf_free(&b1);
            dyn_tk_ebuf_free(&b2);
        }
        dyn_tk_wp_free(wp);
        free(toks);
        free(m.t);
    }
}

static void t_vectors(void)
{
    static const char* const V[] = { "un", "##aff", "##able", "##a", "##ble", "[UNK]", "a", "##bc", "abc", "##", "#", "x" };
    dyn_tk_tok_t toks[12];
    dyn_tk_wp_t* wp;
    dyn_tk_ebuf_t b;
    size_t i;
    int rc;
    for (i = 0; i < 12; i++) {
        toks[i].p = (const uint8_t*)V[i];
        toks[i].n = strlen(V[i]);
        toks[i].id = (uint32_t)i + 100;
    }
    wp = dyn_tk_wp_new(toks, 12, (const uint8_t*)"##", 2, 100, 1, 105, 1u << 20, &rc);
    FK_CHECK(wp != NULL, "build rc %d", rc);
    if (!wp)
        return;
    memset(&b, 0, sizeof b);
    b.want_off = 1;
    FK_CHECK(dyn_tk_wp_word(wp, (const uint8_t*)"unaffable", 9, 0, &b) == 0 && b.n == 3 && b.ids[0] == 100 && b.ids[1] == 101 && b.ids[2] == 102 && b.off[1] == 2 &&
        b.off[3] == 5 && b.off[5] == 9, "unaffable = un ##aff ##able (the BERT README example)");
    b.n = 0;
    FK_CHECK(dyn_tk_wp_word(wp, (const uint8_t*)"abcx", 4, 0, &b) == 0 && b.n == 1 && b.ids[0] == 105, "abcx has no x continuation: [UNK] over the whole word");
    b.n = 0;
    FK_CHECK(dyn_tk_wp_word(wp, (const uint8_t*)"##", 2, 0, &b) == 0 && b.n == 1 && b.ids[0] == 109, "a word equal to the prefix is the literal token");
    b.n = 0;
    FK_CHECK(dyn_tk_wp_word(wp, (const uint8_t*)"", 0, 0, &b) == 0 && b.n == 0, "empty word");
    b.n = 0;
    FK_CHECK(dyn_tk_wp_word(wp, (const uint8_t*)"unaffablx", 9, 0, &b) == 0 && b.n == 1 && b.ids[0] == 105 && b.off[0] == 0 && b.off[1] == 9, "tail failure rolls back to one [UNK]");
    dyn_tk_ebuf_free(&b);
    dyn_tk_wp_free(wp);
    wp = dyn_tk_wp_new(toks, 12, (const uint8_t*)"##", 2, 3, 0, 0, 1u << 20, &rc);
    FK_CHECK(wp != NULL, "build without unk");
    if (wp) {
        memset(&b, 0, sizeof b);
        FK_CHECK(dyn_tk_wp_word(wp, (const uint8_t*)"zzz", 3, 0, &b) == DYN_TK_E_UNK, "no unk token: DYN_TK_E_UNK");
        FK_CHECK(dyn_tk_wp_word(wp, (const uint8_t*)"abcd", 4, 0, &b) == DYN_TK_E_UNK, "over max_chars without unk");
        dyn_tk_ebuf_free(&b);
        dyn_tk_wp_free(wp);
    }
    FK_CHECK(dyn_tk_wp_new(toks, 12, (const uint8_t*)"##", 2, 100, 1, 12345, 1u << 20, &rc) == NULL && rc == DYN_TK_E_ID, "unk id not in the vocabulary");
    FK_CHECK(dyn_tk_wp_new(toks, 12, (const uint8_t*)"##", 2, 100, 1, 105, 5, &rc) == NULL && rc == DYN_TK_E_LIMIT, "node limit");
}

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

static void t_oom(void)
{
    static const char* const V[] = { "un", "##aff", "##able", "##a", "[UNK]", "a", "abc", "ab", "##bc" };
    dyn_tk_tok_t toks[9];
    size_t i;
    long k, hits = 0;
    for (i = 0; i < 9; i++) {
        toks[i].p = (const uint8_t*)V[i];
        toks[i].n = strlen(V[i]);
        toks[i].id = (uint32_t)i;
    }
    dyn_tk_set_allocator(oom_malloc, oom_realloc, free);
    for (k = 1; k < 80; k++) {
        int rc = 0;
        dyn_tk_wp_t* wp;
        dyn_tk_ebuf_t b;
        oom_calls = 0;
        oom_at = k;
        wp = dyn_tk_wp_new(toks, 9, (const uint8_t*)"##", 2, 100, 1, 4, 1u << 20, &rc);
        if (!wp) {
            hits++;
            FK_CHECK(rc == DYN_TK_E_NOMEM, "build failure rc %d at allocation %ld", rc, k);
            continue;
        }
        memset(&b, 0, sizeof b);
        b.want_off = 1;
        oom_calls = 0;
        oom_at = 1;
        rc = dyn_tk_wp_word(wp, (const uint8_t*)"unaffable", 9, 0, &b);
        FK_CHECK(rc == DYN_TK_E_NOMEM || rc == 0, "encode rc %d", rc);
        oom_at = 0;
        dyn_tk_ebuf_free(&b);
        dyn_tk_wp_free(wp);
    }
    oom_at = 0;
    dyn_tk_set_allocator(NULL, NULL, NULL);
    FK_CHECK(hits > 5, "allocation failures were not injected (%ld)", hits);
}

int main(void)
{
    fk_init("test_textk_wp");
    if (fk_only("vectors"))
        t_vectors();
    if (fk_only("model"))
        t_model();
    if (fk_only("oom"))
        t_oom();
    return fk_done("test_textk_wp");
}

