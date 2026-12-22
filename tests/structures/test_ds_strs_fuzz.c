// Interner + ConsistentHash cores (slice 1c-1): replays the fuzz_ds_strs seeds and random op streams (model, codec
// round trips, forced allocation failure), then pinned regressions: an intern whose index insert fails keeps neither
// the stored bytes nor the byte count (OOM-atomic), a remove_node whose ring merge fails changes nothing, the id limit
// is LIMIT not NOMEM, and seq renumbering at DYN_CHASH_SEQ_MAX keeps insertion order and moves gen.
#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/fuzz_ds_strs.c"

static uint8_t buf[4097];

static size_t load(const char* path, uint8_t* out, size_t cap)
{
    FILE* f = fopen(path, "rb");
    size_t n;
    if (!f)
        return 0;
    n = fread(out, 1, cap, f);
    fclose(f);
    return n;
}

static void intern_oom_atomic(void)
{
    unsigned fill, k, hit = 0;
    fk_case = "intern OOM-atomic";
    for (fill = 0; fill < 200; fill++) {
        for (k = 1; k <= 4; k++) {
            dyn_interner_t t;
            unsigned i;
            uint64_t bytes, mem;
            int64_t id;
            char s[32];
            memset(&t, 0, sizeof(t));
            for (i = 0; i < fill; i++) {
                int l = snprintf(s, sizeof(s), "fill-%u", i);
                FK_CHECK(dyn_interner_intern(&t, s, (size_t)l, 1) == (int64_t)i, "fill %u", i);
            }
            bytes = t.a.bytes;
            mem = dyn_arena_mem(&t.a);
            dyn_ds_set_allocator(fz_malloc, fz_realloc, free);
            fz_calls = 0;
            fz_fail_at = k;
            id = dyn_interner_intern(&t, "a-much-longer-new-string", 24, 1);
            fz_fail_at = 0;
            dyn_ds_set_allocator(NULL, NULL, NULL);
            if (id == DYN_INTERNER_NOMEM) {
                hit++;
                FK_CHECK(t.n == fill && t.a.bytes == bytes && dyn_arena_mem(&t.a) == mem, "fill %u fail %u: n %u bytes %llu->%llu", fill, k, t.n,
                    (unsigned long long)bytes, (unsigned long long)t.a.bytes);
                FK_CHECK(dyn_interner_intern(&t, "a-much-longer-new-string", 24, 0) == DYN_INTERNER_NONE, "fill %u: failed string is absent", fill);
            } else
                FK_CHECK(id == (int64_t)fill, "fill %u: id", fill);
            FK_CHECK(dyn_interner_intern(&t, "after", 5, 1) >= 0, "usable after a failure");
            dyn_interner_free(&t);
        }
    }
    FK_CHECK(hit >= 10, "allocation failures were reached (%u)", hit);
}

static void chash_remove_oom_atomic(void)
{
    unsigned k, hit = 0;
    fk_case = "remove_node OOM-atomic";
    for (k = 1; k <= 3; k++) {
        dyn_chash_t c;
        dyn_chash_pt* snap;
        uint32_t nr;
        int rc;
        dyn_chash_init(&c, 16);
        FK_CHECK(!dyn_chash_set_node(&c, "a", 1, 2) && !dyn_chash_set_node(&c, "b", 1, 1) && !dyn_chash_set_node(&c, "c", 1, 3), "build");
        nr = c.nr;
        snap = (dyn_chash_pt*)calloc(nr, sizeof(dyn_chash_pt));
        if (!snap)
            abort();
        memcpy(snap, c.ring, sizeof(dyn_chash_pt) * nr);
        dyn_ds_set_allocator(fz_malloc, fz_realloc, free);
        fz_calls = 0;
        fz_fail_at = k;
        rc = dyn_chash_remove_node(&c, "a", 1);
        fz_fail_at = 0;
        dyn_ds_set_allocator(NULL, NULL, NULL);
        if (rc < 0) {
            hit++;
            FK_CHECK(c.nn == 3 && c.nr == nr && !memcmp(c.ring, snap, sizeof(dyn_chash_pt) * nr), "fail %u: ring or nodes changed (nn %u nr %u)", k, c.nn, c.nr);
            FK_CHECK(c.nodes[0].len == 1 && c.nodes[0].name[0] == 'a', "fail %u: node order changed", k);
        }
        free(snap);
        dyn_chash_free(&c);
    }
    FK_CHECK(hit >= 1, "the merge allocation failure was reached");
}

static void limits(void)
{
    dyn_interner_t t;
    dyn_chash_t c;
    uint32_t n;
    int64_t i;
    fk_case = "limits";
    memset(&t, 0, sizeof(t));
    FK_CHECK(dyn_interner_intern(&t, "x", 1, 1) == 0, "first id");
    n = t.n;
    t.n = DYN_INTERNER_MAX_IDS;
    FK_CHECK(dyn_interner_intern(&t, "y", 1, 1) == DYN_INTERNER_LIMIT, "max ids is LIMIT");
    t.n = DYN_INTERNER_MAX_IDS - 1;
    FK_CHECK(dyn_interner_intern(&t, "x", 1, 1) == 0, "a hit at max-1 ids still answers");
    t.n = n;
    FK_CHECK(t.a.bytes == 2 && dyn_interner_intern(&t, "y", 1, 0) == DYN_INTERNER_NONE, "LIMIT stored nothing");
    dyn_interner_free(&t);
    dyn_chash_init(&c, 1);
    FK_CHECK(!dyn_chash_set_node(&c, "a", 1, 1) && !dyn_chash_set_node(&c, "b", 1, 1), "two nodes");
    c.next_seq = DYN_CHASH_SEQ_MAX - 1;
    FK_CHECK(!dyn_chash_set_node(&c, "c", 1, 1), "seq max - 1");
    FK_CHECK(c.nodes[2].seq == DYN_CHASH_SEQ_MAX && c.gen == 0, "seq reaches max without renumbering");
    FK_CHECK(!dyn_chash_set_node(&c, "d", 1, 1), "seq wraps");
    FK_CHECK(c.gen == 1 && c.nodes[0].seq == 1 && c.nodes[2].seq == 3 && c.nodes[3].seq == 4, "renumbered in insertion order, gen moved");
    for (n = 0, i = dyn_chash_seq_find(&c, 0, 0); i >= 0; i = dyn_chash_seq_find(&c, c.nodes[i].seq + 1, 0))
        FK_CHECK(i == (int64_t)n++, "walk %u", n);
    FK_CHECK(n == 4, "walk length");
    dyn_chash_free(&c);
}

int main(int argc, char** argv)
{
    unsigned long i, iters;
    int a;
    fk_rng_t r;
    fk_init("test_ds_strs_fuzz");
    intern_oom_atomic();
    chash_remove_oom_atomic();
    limits();
    fk_case = "seeds";
    for (a = 1; a < argc; a++) {
        size_t n = load(argv[a], buf, sizeof(buf));
        if (n)
            LLVMFuzzerTestOneInput(buf, n);
    }
    r = fk_stream("random op streams over Interner and ConsistentHash, raw records");
    iters = fk_iters(1500);
    for (i = 0; i < iters; i++) {
        size_t n = 2 + fk_size(&r, 1024);
        fk_bytes(&r, buf, n);
        buf[0] = (uint8_t)(i & 3u);
        LLVMFuzzerTestOneInput(buf, n);
    }
    r = fk_stream("mutated seeds");
    for (a = 1; a < argc; a++) {
        size_t n = load(argv[a], buf, sizeof(buf)), k;
        for (k = 0; n && k < fk_iters(200); k++) {
            uint8_t m[4097];
            memcpy(m, buf, n);
            fk_mutate(&r, m + 1, n - 1, 1 + fk_below(&r, 8));
            LLVMFuzzerTestOneInput(m, n);
        }
    }
    printf("test_ds_strs_fuzz: %lu random + %d seeds (+%lu mutants each)\n", iters, argc - 1, fk_iters(200));
    return fk_done("test_ds_strs_fuzz");
}
