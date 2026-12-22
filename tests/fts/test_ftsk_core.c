/* test_ftsk_core: ftsk tokenizer, segment build/open/validate, merge, delete bitmap, Block-Max WAND vs exhaustive BM25, OOM. */
#include "core/dyn-ftsk.h"
#include "core/dyn-hash.h"
#include "../lib/dyn-fuzzkit.h"
#include "fstk_oom.h"

#include <dirent.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#undef malloc
#undef calloc
#undef realloc
#undef free

static long t_fail_at = -1;
static _Atomic long t_allocs, t_live;

static int t_deny(void)
{
    return t_fail_at >= 0 && atomic_fetch_add_explicit(&t_allocs, 1, memory_order_relaxed) == t_fail_at;
}

void* fstk_t_malloc(size_t n)
{
    void* p = t_deny() ? NULL : malloc(n);
    if (p)
        atomic_fetch_add_explicit(&t_live, 1, memory_order_relaxed);
    return p;
}

void* fstk_t_calloc(size_t a, size_t b)
{
    void* p = t_deny() ? NULL : calloc(a, b);
    if (p)
        atomic_fetch_add_explicit(&t_live, 1, memory_order_relaxed);
    return p;
}

void* fstk_t_realloc(void* old, size_t n)
{
    void* p = t_deny() ? NULL : realloc(old, n);
    if (p && !old)
        atomic_fetch_add_explicit(&t_live, 1, memory_order_relaxed);
    return p;
}

void fstk_t_free(void* p)
{
    if (p)
        atomic_fetch_sub_explicit(&t_live, 1, memory_order_relaxed);
    free(p);
}

static void wr32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t seg_crc(const uint8_t* img, size_t len)
{
    static const uint8_t z[4] = { 0, 0, 0, 0 };
    uint32_t c = dyn_crc32c_update(0, img, 28u);
    c = dyn_crc32c_update(c, z, 4u);
    return dyn_crc32c_update(c, img + 32u, len - 32u);
}

typedef struct {
    char toks[16][64];
    int n;
} tok_list_t;

static int collect_tok(void* ud, const char* tok, size_t len)
{
    tok_list_t* tl = ud;
    if (tl->n < 16 && len < 64u) {
        memcpy(tl->toks[tl->n], tok, len);
        tl->toks[tl->n][len] = '\0';
        tl->n++;
    }
    return 0;
}

static void test_tokenizer(void)
{
    tok_list_t tl;
    const char* s = "Hello, WORLD! Rust_2026\xE2\x80\x94""caf\xC3\xA9";
    memset(&tl, 0, sizeof tl);
    FK_CHECK(ftsk_tokenize(s, strlen(s), collect_tok, &tl) == FTSK_OK, "tokenize ok");
    FK_CHECK(tl.n == 4, "4 tokens");
    FK_CHECK(strcmp(tl.toks[0], "hello") == 0, "tok 0");
    FK_CHECK(strcmp(tl.toks[1], "world") == 0, "tok 1");
    FK_CHECK(strcmp(tl.toks[2], "rust_2026") == 0, "tok 2");
    FK_CHECK(strcmp(tl.toks[3], "caf\xC3\xA9") == 0, "tok 3");
}

static void check_results_eq(const ftsk_search_result_t* a, const ftsk_search_result_t* b, const char* label)
{
    uint32_t i;
    FK_CHECK(a->n_hits == b->n_hits, "%s", label);
    for (i = 0; i < a->n_hits && i < b->n_hits; i++) {
        FK_CHECK(a->hits[i].id_len == b->hits[i].id_len, "%s", label);
        FK_CHECK(memcmp(a->hits[i].id, b->hits[i].id, a->hits[i].id_len) == 0, "%s", label);
        FK_CHECK(fabs(a->hits[i].score - b->hits[i].score) <= 1e-12, "%s", label);
    }
}

static void test_bm25_and_wand_large_blocks(void)
{
    static const ftsk_field_spec_t fields[2] = {
        { "title", 5u, 2.5 },
        { "body", 4u, 1.0 },
    };
    ftsk_index_t* idx = NULL;
    uint32_t d;
    ftsk_search_opts_t opts;
    ftsk_search_result_t r1, r2;

    FK_CHECK(ftsk_index_new(fields, 2u, 1.2, 0.75, &idx) == FTSK_OK, "index_new");
    for (d = 0; d < 320u; d++) {
        char id[16], tbuf[64], bbuf[128];
        const char* texts[2];
        size_t tlens[2];
        ftsk_doc_input_t doc;
        int idl = snprintf(id, sizeof id, "doc%04u", d);
        int tl = snprintf(tbuf, sizeof tbuf, "%s %s", (d % 3u == 0) ? "alpha" : "beta",
            (d == 290u) ? "alpha alpha alpha" : "gamma");
        int bl = snprintf(bbuf, sizeof bbuf, "common %s %s %s",
            (d % 2u == 0) ? "delta" : "epsilon",
            (d % 5u == 0) ? "alpha" : "zeta",
            (d == 150u) ? "delta delta delta delta" : "filler word here");
        texts[0] = tbuf;
        texts[1] = bbuf;
        tlens[0] = (size_t)tl;
        tlens[1] = (size_t)bl;
        doc.id = id;
        doc.id_len = (size_t)idl;
        doc.texts = texts;
        doc.text_lens = tlens;
        doc.n_fields = 2u;
        FK_CHECK(ftsk_index_add(idx, &doc) == FTSK_OK, "add 320");
    }
    FK_CHECK(ftsk_index_commit(idx) == FTSK_OK, "commit 320");
    FK_CHECK(ftsk_index_doc_count(idx) == 320u, "doc_count 320");

    memset(&opts, 0, sizeof opts);
    opts.limit = 5u;
    opts.k1 = -1.0;
    opts.b = -1.0;

    FK_CHECK(ftsk_index_search(idx, "alpha OR delta", 14u, &opts, &r1) == FTSK_OK, "wand or");
    FK_CHECK(ftsk_index_search_exhaustive(idx, "alpha OR delta", 14u, &opts, &r2) == FTSK_OK, "exh or");
    check_results_eq(&r1, &r2, "wand vs exh 320 docs");
    FK_CHECK(r1.n_hits == 5u, "5 hits");
    FK_CHECK(strcmp(r1.hits[0].id, "doc0290") == 0, "top hit doc0290");
    ftsk_search_result_free(&r1);
    ftsk_search_result_free(&r2);

    FK_CHECK(ftsk_index_remove(idx, "doc0290", 7u) == FTSK_OK, "remove doc0290");
    FK_CHECK(ftsk_index_doc_count(idx) == 319u, "doc_count 319");
    FK_CHECK(ftsk_index_search(idx, "alpha OR delta", 14u, &opts, &r1) == FTSK_OK, "wand after del");
    FK_CHECK(ftsk_index_search_exhaustive(idx, "alpha OR delta", 14u, &opts, &r2) == FTSK_OK, "exh after del");
    check_results_eq(&r1, &r2, "wand vs exh after del");
    FK_CHECK(strcmp(r1.hits[0].id, "doc0290") != 0, "doc0290 gone");
    ftsk_search_result_free(&r1);
    ftsk_search_result_free(&r2);

    FK_CHECK(ftsk_index_merge(idx) == FTSK_OK, "merge after del");
    FK_CHECK(ftsk_index_doc_count(idx) == 319u, "doc_count 319 post merge");
    FK_CHECK(ftsk_index_search(idx, "alpha OR delta", 14u, &opts, &r1) == FTSK_OK, "wand post merge");
    FK_CHECK(ftsk_index_search_exhaustive(idx, "alpha OR delta", 14u, &opts, &r2) == FTSK_OK, "exh post merge");
    check_results_eq(&r1, &r2, "wand vs exh post merge");
    ftsk_search_result_free(&r1);
    ftsk_search_result_free(&r2);

    ftsk_index_free(idx);
}

static void test_alignment_and_validator(void)
{
    static const ftsk_field_spec_t fields[1] = { { "body", 4u, 1.0 } };
    const char* texts[1] = { "quick brown fox jumps over lazy dog" };
    size_t tlens[1] = { 35u };
    ftsk_doc_input_t doc = { "d1", 2u, texts, tlens, 1u };
    uint8_t* img = NULL;
    size_t img_len = 0;
    uint8_t* padded = NULL;
    size_t off;

    FK_CHECK(ftsk_seg_build(fields, 1u, &doc, 1u, &img, &img_len) == FTSK_OK, "seg_build");
    padded = malloc(img_len + 16u);
    FK_CHECK(padded != NULL, "padded alloc");
    for (off = 0; off < 8u; off++) {
        ftsk_seg_t* seg = NULL;
        memcpy(padded + off, img, img_len);
        FK_CHECK(ftsk_seg_open(padded + off, img_len, &seg) == FTSK_OK, "aligned open");
        FK_CHECK(ftsk_seg_doc_count(seg) == 1u, "doc count 1");
        ftsk_seg_free(seg);
    }

    memcpy(padded, img, img_len);
    padded[0] ^= 1u;
    {
        ftsk_seg_t* seg = NULL;
        FK_CHECK(ftsk_seg_open(padded, img_len, &seg) == FTSK_E_FORMAT, "bad magic");
    }

    memcpy(padded, img, img_len);
    padded[img_len - 1u] ^= 0xFFu;
    {
        ftsk_seg_t* seg = NULL;
        FK_CHECK(ftsk_seg_open(padded, img_len, &seg) == FTSK_E_FORMAT, "bad crc");
    }

    memcpy(padded, img, img_len);
    wr32(padded + 24u, 2u);
    wr32(padded + 28u, seg_crc(padded, img_len));
    {
        ftsk_seg_t* seg = NULL;
        FK_CHECK(ftsk_seg_open(padded, img_len, &seg) == FTSK_E_FORMAT, "live > n_docs");
    }

    memcpy(padded, img, img_len);
    wr32(padded + 24u, 0u);
    wr32(padded + 28u, seg_crc(padded, img_len));
    {
        ftsk_seg_t* seg = NULL;
        FK_CHECK(ftsk_seg_open(padded, img_len, &seg) == FTSK_E_FORMAT, "live popcount mismatch");
    }

    free(padded);
    free(img);
}

static void test_differential_seeded(void)
{
    static const char* const words[] = {
        "apple", "apricot", "banana", "band", "cat", "car", "cart", "dog", "fox", "rust", "wand", "tree"
    };
    static const ftsk_field_spec_t fields[2] = {
        { "title", 5u, 3.0 },
        { "body", 4u, 1.0 },
    };
    fk_rng_t r = fk_stream("diff");
    int rounds = (int)fk_env("DYN_FUZZ_ITERS", 25);
    int rd;

    for (rd = 0; rd < rounds; rd++) {
        ftsk_index_t* idx = NULL;
        int segs = 1 + (int)fk_below(&r, 4u);
        int s, d, q;
        FK_CHECK(ftsk_index_new(fields, 2u, 0.5 + (double)fk_below(&r, 20u) * 0.1,
                     (double)fk_below(&r, 11u) * 0.1, &idx) == FTSK_OK, "diff new");
        for (s = 0; s < segs; s++) {
            int nd = 1 + (int)fk_below(&r, 40u);
            for (d = 0; d < nd; d++) {
                char id[16], tb[128], bb[128];
                size_t tl = 0, bl = 0;
                int nt = (int)fk_below(&r, 6u);
                int nb = (int)fk_below(&r, 10u);
                int k, idl;
                const char* texts[2];
                size_t tlens[2];
                ftsk_doc_input_t doc;
                for (k = 0; k < nt; k++) {
                    const char* w = words[fk_below(&r, 12u)];
                    size_t wl = strlen(w);
                    if (tl + wl + 1u < sizeof tb) {
                        if (tl)
                            tb[tl++] = ' ';
                        memcpy(tb + tl, w, wl);
                        tl += wl;
                    }
                }
                for (k = 0; k < nb; k++) {
                    const char* w = words[fk_below(&r, 12u)];
                    size_t wl = strlen(w);
                    if (bl + wl + 1u < sizeof bb) {
                        if (bl)
                            bb[bl++] = ' ';
                        memcpy(bb + bl, w, wl);
                        bl += wl;
                    }
                }
                idl = snprintf(id, sizeof id, "id%u", fk_below(&r, 50u));
                texts[0] = tb;
                texts[1] = bb;
                tlens[0] = tl;
                tlens[1] = bl;
                doc.id = id;
                doc.id_len = (size_t)idl;
                doc.texts = texts;
                doc.text_lens = tlens;
                doc.n_fields = 2u;
                FK_CHECK(ftsk_index_add(idx, &doc) == FTSK_OK, "diff add");
            }
            FK_CHECK(ftsk_index_commit(idx) == FTSK_OK, "diff commit");
            if (fk_below(&r, 2u)) {
                char id[16];
                int idl = snprintf(id, sizeof id, "id%u", fk_below(&r, 50u));
                FK_CHECK(ftsk_index_remove(idx, id, (size_t)idl) == FTSK_OK, "diff remove");
            }
        }
        if (fk_below(&r, 2u))
            FK_CHECK(ftsk_index_merge(idx) == FTSK_OK, "diff merge");

        for (q = 0; q < 12; q++) {
            char qb[96];
            const char* w1 = words[fk_below(&r, 12u)];
            const char* w2 = words[fk_below(&r, 12u)];
            const char* w3 = words[fk_below(&r, 12u)];
            int ql = 0;
            ftsk_search_opts_t opts;
            ftsk_search_result_t r1, r2;
            switch (q % 6) {
            case 0: ql = snprintf(qb, sizeof qb, "%s OR %s", w1, w2); break;
            case 1: ql = snprintf(qb, sizeof qb, "%s AND %s", w1, w2); break;
            case 2: ql = snprintf(qb, sizeof qb, "(%s OR %s) -%s", w1, w2, w3); break;
            case 3: ql = snprintf(qb, sizeof qb, "title:%s OR body:%s*", w1, w2); break;
            case 4: ql = snprintf(qb, sizeof qb, "%s~1 OR %s~2", w1, w2); break;
            default: ql = snprintf(qb, sizeof qb, "\"%s %s\"", w1, w2); break;
            }
            memset(&opts, 0, sizeof opts);
            opts.limit = 1u + fk_below(&r, 8u);
            opts.default_and = (int)fk_below(&r, 2u);
            opts.k1 = -1.0;
            opts.b = -1.0;
            opts.max_expansions = 16u;
            FK_CHECK(ftsk_index_search(idx, qb, (size_t)ql, &opts, &r1) == FTSK_OK, "diff search");
            FK_CHECK(ftsk_index_search_exhaustive(idx, qb, (size_t)ql, &opts, &r2) == FTSK_OK, "diff exh");
            check_results_eq(&r1, &r2, "diff wand==exh");
            ftsk_search_result_free(&r1);
            ftsk_search_result_free(&r2);
        }
        ftsk_index_free(idx);
    }
}

static void test_oom_sweep(void)
{
    static const ftsk_field_spec_t fields[2] = {
        { "title", 5u, 2.0 },
        { "body", 4u, 1.0 },
    };
    const char* t1[2] = { "hello rust", "full text search engine" };
    size_t l1[2] = { 10u, 23u };
    const char* t2[2] = { "wand block", "compressed postings list" };
    size_t l2[2] = { 10u, 24u };
    ftsk_doc_input_t d1 = { "1", 1u, t1, l1, 2u };
    ftsk_doc_input_t d2 = { "2", 1u, t2, l2, 2u };
    long fail;

    for (fail = 0; fail < 120; fail++) {
        ftsk_index_t* idx = NULL;
        uint8_t* ser = NULL;
        size_t ser_len = 0;
        ftsk_search_opts_t opts;
        ftsk_search_result_t res;
        memset(&opts, 0, sizeof opts);
        opts.limit = 5u;
        opts.k1 = -1.0;
        opts.b = -1.0;

        t_allocs = 0;
        t_live = 0;
        t_fail_at = fail;
        if (ftsk_index_new(fields, 2u, 1.2, 0.75, &idx) == FTSK_OK) {
            if (ftsk_index_add(idx, &d1) == FTSK_OK
                && ftsk_index_commit(idx) == FTSK_OK
                && ftsk_index_add(idx, &d2) == FTSK_OK
                && ftsk_index_commit(idx) == FTSK_OK
                && ftsk_index_merge(idx) == FTSK_OK) {
                if (ftsk_index_search(idx, "rust OR wand", 12u, &opts, &res) == FTSK_OK)
                    ftsk_search_result_free(&res);
                if (ftsk_index_serialize(idx, &ser, &ser_len) == FTSK_OK) {
                    ftsk_index_t* idx2 = NULL;
                    if (ftsk_index_open(ser, ser_len, &idx2) == FTSK_OK)
                        ftsk_index_free(idx2);
                    fstk_t_free(ser);
                }
            }
            ftsk_index_free(idx);
        }
        t_fail_at = -1;
        FK_CHECK(t_live == 0, "oom zero leak");
    }
}

static void test_fuzz_seeds(void)
{
    DIR* dir = opendir("src/fuzz/corpus_ftsk");
    struct dirent* ent;
    if (!dir)
        return;
    while ((ent = readdir(dir)) != NULL) {
        char path[512];
        FILE* fp;
        long sz;
        uint8_t* buf;
        if (ent->d_name[0] == '.')
            continue;
        snprintf(path, sizeof path, "src/fuzz/corpus_ftsk/%s", ent->d_name);
        fp = fopen(path, "rb");
        if (!fp)
            continue;
        fseek(fp, 0, SEEK_END);
        sz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (sz > 0 && sz <= 65536) {
            buf = malloc((size_t)sz);
            if (buf && fread(buf, 1u, (size_t)sz, fp) == (size_t)sz)
                LLVMFuzzerTestOneInput(buf, (size_t)sz);
            free(buf);
        }
        fclose(fp);
    }
    closedir(dir);
}

int main(void)
{
    fk_init("test_ftsk_core");
    test_tokenizer();
    test_bm25_and_wand_large_blocks();
    test_alignment_and_validator();
    test_differential_seeded();
    test_oom_sweep();
    test_fuzz_seeds();
    return fk_done("test_ftsk_core");
}
