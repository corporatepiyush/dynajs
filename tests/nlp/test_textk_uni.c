// covers: c:src/core/textk/textk-uni.c c:src/core/textk/textk-trie.c -- SentencePiece Unigram as HuggingFace tokenizers 0.21 Unigram::tokenize
// Oracle: a transcription of the other HuggingFace implementation (encode_unoptimized: Lattice, begin/end node lists, Viterbi over every
// (left, right) node pair with a strict '>' so the first left node wins a tie, unk fusion by string, then token_to_ids / byte fallback), which
// shares nothing with the library's forward DP over a trie. Scores are small integers and halves so that ties are frequent.
// Mutants killed here: tie direction, unk penalty, has_single_node rule, unk fusion, last-duplicate-wins, byte fallback, fused-string lookup.
// Usage: test_textk_uni (DYN_FUZZ_SEED, DYN_FUZZ_ITERS, DYN_FUZZ_ONLY); run from the repo root.
#include "dyn-textk.h"
#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/textk_hf_model.h"


static const char* const AL[] = { "ab", "abc", "ab\xC3\xA9", "a\xE4\xB8\xAD\x62", "abcd" };

static size_t rstr(fk_rng_t* r, const char* al, uint8_t* o, size_t minc, size_t maxc)
{
    size_t na = 0, n = 0, c, want = minc + fk_below(r, (uint32_t)(maxc - minc + 1));
    const uint8_t* a = (const uint8_t*)al;
    const uint8_t* u[12];
    size_t ul[12];
    while (*a && na < 12) {
        u[na] = a;
        ul[na] = tkh_clen(*a);
        a += ul[na++];
    }
    for (c = 0; c < want; c++) {
        uint32_t k = fk_below(r, (uint32_t)na);
        memcpy(o + n, u[k], ul[k]);
        n += ul[k];
    }
    return n;
}

static void t_model(void)
{
    fk_rng_t r = fk_stream("uni_model");
    unsigned long it, iters = fk_iters(1500);
    for (it = 0; it < iters && fk_fails < 10; it++) {
        const char* al = AL[fk_below(&r, 5)];
        unm_t m;
        size_t np = 4 + fk_below(&r, 40), i, w;
        dyn_tk_piece_t* pcs;
        dyn_tk_uni_t* u;
        int rc;
        m.p = xc(np + 300, sizeof *m.p);
        m.n = 0;
        m.bf = fk_chance(&r, 30);
        m.has_unk = fk_chance(&r, 85);
        m.unk_id = 0;
        memcpy(m.p[0].text, "<u>", 3);
        m.p[0].n = 3;
        m.p[0].score = 0;
        m.n = 1;
        for (i = 1; i < np; i++) {
            m.p[m.n].n = rstr(&r, al, m.p[m.n].text, 1, 4);
            m.p[m.n].score = -(double)fk_below(&r, 9) / (fk_chance(&r, 30) ? 2 : 1) - (fk_chance(&r, 20) ? 0 : 1);
            m.n++;
        }
        if (m.bf) {
            for (i = 0; i < 256; i++)
                if (fk_chance(&r, 85)) {
                    snprintf((char*)m.p[m.n].text, sizeof m.p[m.n].text, "<0x%02X>", (unsigned)i);
                    m.p[m.n].n = 6;
                    m.p[m.n].score = -(double)fk_below(&r, 4);
                    m.n++;
                }
        }
        m.min_score = m.p[0].score;
        for (i = 1; i < m.n; i++)
            if (m.p[i].score < m.min_score)
                m.min_score = m.p[i].score;
        pcs = xc(m.n, sizeof *pcs);
        for (i = 0; i < m.n; i++) {
            pcs[i].p = m.p[i].text;
            pcs[i].n = m.p[i].n;
            pcs[i].score = m.p[i].score;
        }
        u = dyn_tk_uni_new(pcs, m.n, m.has_unk, m.unk_id, m.bf, 1u << 20, &rc);
        FK_CHECK(u != NULL, "build rc %d", rc);
        if (!u)
            break;
        for (w = 0; w < 50; w++) {
            uint8_t text[160];
            size_t tl, mc = 0, k;
            uint32_t mids[600], moff[1200];
            dyn_tk_ebuf_t b;
            int mrc, urc;
            tl = rstr(&r, fk_chance(&r, 25) ? "abcdxyz\xC3\xA9\xE4\xB8\xAD" : al, text, 0, 14);
            mrc = unm_text(&m, text, tl, mids, moff, &mc);
            memset(&b, 0, sizeof b);
            b.want_off = 1;
            urc = dyn_tk_uni_text(u, text, tl, 3, &b);
            FK_CHECK(urc == mrc, "rc %d model %d (text %zu bytes)", urc, mrc, tl);
            if (urc == 0 && mrc == 0) {
                FK_CHECK(b.n == mc, "count %zu model %zu (text %zu bytes)", b.n, mc, tl);
                for (k = 0; k < mc && k < b.n; k++) {
                    FK_CHECK(b.ids[k] == mids[k], "id %zu: %u model %u", k, b.ids[k], mids[k]);
                    FK_CHECK(b.off[2 * k] == moff[2 * k] + 3 && b.off[2 * k + 1] == moff[2 * k + 1] + 3, "offsets of token %zu", k);
                }
            }
            dyn_tk_ebuf_free(&b);
        }
        dyn_tk_uni_free(u);
        free(pcs);
        free(m.p);
    }
}

static void t_vectors(void)
{
    static const char* const V[] = { "<unk>", "a", "b", "ab", "abc", "c", "\xE2\x96\x81\x78", "<0x41>" };
    static const double S[] = { 0, -1, -1, -1.5, -3, -1, -2, -9 };
    dyn_tk_piece_t p[8];
    dyn_tk_uni_t* u;
    dyn_tk_ebuf_t b;
    size_t i;
    int rc;
    for (i = 0; i < 8; i++) {
        p[i].p = (const uint8_t*)V[i];
        p[i].n = strlen(V[i]);
        p[i].score = S[i];
    }
    u = dyn_tk_uni_new(p, 8, 1, 0, 0, 1u << 20, &rc);
    FK_CHECK(u != NULL, "build");
    if (!u)
        return;
    memset(&b, 0, sizeof b);
    b.want_off = 1;
    FK_CHECK(dyn_tk_uni_text(u, (const uint8_t*)"abc", 3, 0, &b) == 0 && b.n == 2 && b.ids[0] == 3 && b.ids[1] == 5, "ab+c (-2.5) beats abc (-3) and a+b+c (-3)");
    b.n = 0;
    FK_CHECK(dyn_tk_uni_text(u, (const uint8_t*)"zzab", 4, 0, &b) == 0 && b.n == 2 && b.ids[0] == 0 && b.ids[1] == 3 && b.off[1] == 2, "two unk characters fuse into one unk token");
    b.n = 0;
    FK_CHECK(dyn_tk_uni_text(u, (const uint8_t*)"A", 1, 0, &b) == 0 && b.n == 1 && b.ids[0] == 0, "without byte_fallback an unknown character is unk");
    dyn_tk_ebuf_free(&b);
    dyn_tk_uni_free(u);
    u = dyn_tk_uni_new(p, 8, 1, 0, 1, 1u << 20, &rc);
    memset(&b, 0, sizeof b);
    FK_CHECK(dyn_tk_uni_text(u, (const uint8_t*)"A", 1, 0, &b) == 0 && b.n == 1 && b.ids[0] == 7, "byte fallback <0x41>");
    b.n = 0;
    FK_CHECK(dyn_tk_uni_text(u, (const uint8_t*)"B", 1, 0, &b) == 0 && b.n == 1 && b.ids[0] == 0, "missing byte piece falls back to unk");
    dyn_tk_ebuf_free(&b);
    dyn_tk_uni_free(u);
    u = dyn_tk_uni_new(p, 8, 0, 0, 0, 1u << 20, &rc);
    memset(&b, 0, sizeof b);
    FK_CHECK(dyn_tk_uni_text(u, (const uint8_t*)"z", 1, 0, &b) == DYN_TK_E_UNK, "no unk id: DYN_TK_E_UNK");
    FK_CHECK(dyn_tk_uni_text(u, (const uint8_t*)"", 0, 0, &b) == 0 && b.n == 0, "empty text");
    dyn_tk_ebuf_free(&b);
    dyn_tk_uni_free(u);
    FK_CHECK(dyn_tk_uni_new(p, 8, 1, 8, 0, 1u << 20, &rc) == NULL && rc == DYN_TK_E_ID, "unk id outside the vocabulary");
    FK_CHECK(dyn_tk_uni_new(p, 8, 1, 0, 0, 3, &rc) == NULL && rc == DYN_TK_E_LIMIT, "node limit");
}

static void t_long(void)
{
    static const char* const V[] = { "<unk>", "a", "aa", "b" };
    static const double S[] = { 0, -2, -3, -2 };
    dyn_tk_piece_t p[4];
    dyn_tk_uni_t* u;
    dyn_tk_ebuf_t b;
    uint8_t* t = xm(100001);
    size_t i;
    int rc;
    for (i = 0; i < 4; i++) {
        p[i].p = (const uint8_t*)V[i];
        p[i].n = strlen(V[i]);
        p[i].score = S[i];
    }
    for (i = 0; i < 100000; i++)
        t[i] = 'a';
    u = dyn_tk_uni_new(p, 4, 1, 0, 0, 1u << 20, &rc);
    memset(&b, 0, sizeof b);
    FK_CHECK(dyn_tk_uni_text(u, t, 100000, 0, &b) == 0 && b.n == 50000, "100000 a: aa (-3) beats a+a (-4), got %zu pieces", b.n);
    dyn_tk_ebuf_free(&b);
    dyn_tk_uni_free(u);
    free(t);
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
    static const char* const V[] = { "<unk>", "a", "b", "ab" };
    dyn_tk_piece_t p[4];
    long k, hits = 0;
    size_t i;
    for (i = 0; i < 4; i++) {
        p[i].p = (const uint8_t*)V[i];
        p[i].n = strlen(V[i]);
        p[i].score = -(double)i;
    }
    dyn_tk_set_allocator(oom_malloc, oom_realloc, free);
    for (k = 1; k < 60; k++) {
        int rc = 0;
        dyn_tk_uni_t* u;
        oom_calls = 0;
        oom_at = k;
        u = dyn_tk_uni_new(p, 4, 1, 0, 0, 1u << 20, &rc);
        if (!u) {
            hits++;
            FK_CHECK(rc == DYN_TK_E_NOMEM, "build rc %d at %ld", rc, k);
            continue;
        }
        {
            dyn_tk_ebuf_t b;
            uint8_t* t = xm(1000);
            memset(t, 'a', 1000);
            memset(&b, 0, sizeof b);
            oom_calls = 0;
            oom_at = 1;
            rc = dyn_tk_uni_text(u, t, 1000, 0, &b);
            FK_CHECK(rc == DYN_TK_E_NOMEM || rc == 0, "text rc %d", rc);
            FK_CHECK(rc == 0 || b.n == 0, "partial output on failure");
            oom_at = 0;
            dyn_tk_ebuf_free(&b);
            free(t);
        }
        dyn_tk_uni_free(u);
    }
    oom_at = 0;
    dyn_tk_set_allocator(NULL, NULL, NULL);
    FK_CHECK(hits > 5, "allocation failures were not injected (%ld)", hits);
}

int main(void)
{
    fk_init("test_textk_uni");
    if (fk_only("vectors"))
        t_vectors();
    if (fk_only("model"))
        t_model();
    if (fk_only("long"))
        t_long();
    if (fk_only("oom"))
        t_oom();
    return fk_done("test_textk_uni");
}
