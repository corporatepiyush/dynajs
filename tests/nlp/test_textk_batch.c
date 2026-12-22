// covers: c:src/core/textk/textk-batch.c c:src/core/textk/textk-hfenc.c -- batch matrices of dyn_tk_hf_encode_batch
// Oracles: dyn_tk_hf_encode row by row (its own template walk) padded by the model in src/fuzz/textk_batch_model.h, over seven tokenizer shapes (template, Fixed left and right padding,
// RobertaProcessing, no post_processor, no pair template, OnlySecond) and random rows and options; literal vectors; slot-limit edges; the failing row index; every allocation refused once.
// The split over workers (a pthread runner with random worker and grain counts) is held to the same model and to the serial bytes, errors included, with a stop at every poll
// and every allocation refused. Mutants killed: chunk end off by one, a worker's error dropped, last failing chunk wins, stop ignored, pad side, pad mask, pad type, length ignores the pad target, slot limit off by one, bad_row, sequence B layout, Roberta type without specials, arena offset.
// Usage: test_textk_batch (DYN_FUZZ_SEED, DYN_FUZZ_ITERS, DYN_FUZZ_ONLY); run from the repo root.
#include "dyn-textk.h"
#include "../../src/core/dyn-sat.h"
#include "../lib/dyn-fuzzkit.h"
#include "../../src/fuzz/textk_batch_model.h"

#include <pthread.h>
#include <stdatomic.h>

typedef struct {
    void (*fn)(void*, unsigned);
    void* arg;
    unsigned worker;
} th_t;

static void* th_main(void* p)
{
    th_t* t = p;
    t->fn(t->arg, t->worker);
    return NULL;
}

static void th_run(void* ctx, unsigned workers, void (*fn)(void*, unsigned), void* arg)
{
    pthread_t th[8];
    th_t t[8];
    unsigned i, made = 0;
    (void)ctx;
    for (i = 1; i < workers && i < 8; i++) {
        t[i].fn = fn;
        t[i].arg = arg;
        t[i].worker = i;
        if (pthread_create(&th[i], NULL, th_main, &t[i]))
            break;
        made = i;
    }
    fn(arg, 0);
    for (i = 1; i <= made; i++)
        pthread_join(th[i], NULL);
}

typedef struct {
    pthread_t caller;
    size_t polls, at;
    int off_thread;
} stop_t;

static int stop_at(void* p)
{
    stop_t* s = p;
    s->off_thread |= !pthread_equal(s->caller, pthread_self());
    return ++s->polls == s->at;
}

static dyn_tk_hfrun_t run_of(unsigned workers, size_t grain)
{
    dyn_tk_hfrun_t r;
    memset(&r, 0, sizeof r);
    r.run = th_run;
    r.workers = workers;
    r.grain = grain;
    return r;
}

static int same_batch(const dyn_tk_hfbatch_t* a, const dyn_tk_hfbatch_t* b)
{
    size_t s = a->rows * a->length;
    if (a->rows != b->rows || a->length != b->length)
        return 0;
    if (memcmp(a->ids, b->ids, s * sizeof *a->ids) || memcmp(a->att, b->att, s) || memcmp(a->typ, b->typ, s) || memcmp(a->lengths, b->lengths, a->rows * sizeof *a->lengths))
        return 0;
    if (!a->off != !b->off)
        return 0;
    return !a->off || (!memcmp(a->off, b->off, s * 2 * sizeof *a->off) && !memcmp(a->spec, b->spec, s) && !memcmp(a->seq, b->seq, s));
}

#define PAR_ROWS 700u

static char par_text[PAR_ROWS][96];

static void par_rows(dyn_tk_hfrow_t* r, size_t n, fk_rng_t* g)
{
    size_t i, w, len, words;
    for (i = 0; i < n; i++) {
        words = fk_below(g, 12);
        for (w = 0, len = 0; w < words; w++)
            len = dyn_snp_adv(len, sizeof par_text[i], snprintf(par_text[i] + len, sizeof par_text[i] - len, "%s%s", w ? " " : "", bm_words[fk_below(g, BM_NWORDS)]));
        memset(&r[i], 0, sizeof r[i]);
        r[i].a = (const uint8_t*)par_text[i];
        r[i].an = len;
        r[i].pair = fk_below(g, 4) == 0;
        if (r[i].pair) {
            r[i].b = (const uint8_t*)par_text[(i * 7) % (i + 1)];
            r[i].bn = strlen(par_text[(i * 7) % (i + 1)]);
        }
    }
}

static void t_parallel(void)
{
    static dyn_tk_hfrow_t r[PAR_ROWS];
    static const size_t counts[] = { 0, 1, 2, 7, 255, 256, 257, 513, PAR_ROWS };
    static const size_t grains[] = { 0, 1, 3, 256 };
    fk_rng_t g = fk_stream("parallel");
    unsigned long it, iters = fk_iters(90);
    int errors = 0, matrices = 0;
    for (it = 0; it < iters; it++) {
        int kind = it % 5 == 0 ? BM_ONLYSECOND : it % 5 == 1 ? BM_SINGLEONLY : (int)fk_below(&g, BM_KINDS);
        dyn_tk_hf_t* h = bm_load(kind);
        size_t n = counts[fk_below(&g, sizeof counts / sizeof *counts)], bad = 0, pbad = 0, max_slots = fk_below(&g, 5) == 0 ? n * 9 : 1u << 24;
        dyn_tk_hfopt_t o;
        dyn_tk_hfbatch_t a, b;
        unsigned w;
        int rc, prc;
        memset(&o, 0, sizeof o);
        o.add_special = 1;
        o.want_off = (int)fk_below(&g, 2);
        o.pad_left = (int)fk_below(&g, 2);
        o.pad_side_set = 1;
        par_rows(r, n, &g);
        if (kind == BM_SINGLEONLY && fk_below(&g, 2)) {
            size_t i;
            for (i = 0; i < n; i++)
                r[i].pair = i > n / 2 && r[i].pair;
        }
        rc = dyn_tk_hf_encode_batch(h, r, n, &o, max_slots, &a, &bad);
        for (w = 2; w <= 8; w += 3) {
            dyn_tk_hfrun_t run = run_of(w, grains[fk_below(&g, 4)]);
            prc = dyn_tk_hf_encode_batch_run(h, r, n, &o, max_slots, &run, &b, &pbad);
            FK_CHECK(prc == rc && pbad == bad, "it %lu workers %u grain %zu rows %zu: rc %d/%d bad %zu/%zu", it, w, run.grain, n, prc, rc, pbad, bad);
            if (prc == 0 && rc == 0)
                FK_CHECK(same_batch(&a, &b), "it %lu workers %u grain %zu rows %zu: bytes differ", it, w, run.grain, n);
            dyn_tk_hfbatch_free(&b);
        }
        errors += rc != 0;
        matrices += rc == 0 && n > 256;
        dyn_tk_hfbatch_free(&a);
        dyn_tk_hf_free(h);
    }
    FK_CHECK(errors > 3 && matrices > 3, "both failing and large batches were compared (%d, %d)", errors, matrices);
}

static void t_stop(void)
{
    static dyn_tk_hfrow_t r[PAR_ROWS];
    fk_rng_t g = fk_stream("stop");
    dyn_tk_hf_t* h = bm_load(BM_PLAIN);
    dyn_tk_hfopt_t o;
    dyn_tk_hfbatch_t b;
    unsigned w;
    size_t bad;
    memset(&o, 0, sizeof o);
    o.add_special = 1;
    par_rows(r, PAR_ROWS, &g);
    for (w = 1; w <= 4; w += 3) {
        size_t at, stopped = 0;
        for (at = 1; at < 200; at++) {
            dyn_tk_hfrun_t run = run_of(w, 5);
            stop_t s;
            int rc;
            memset(&s, 0, sizeof s);
            s.caller = pthread_self();
            s.at = at;
            run.stop = stop_at;
            run.stop_ctx = &s;
            rc = dyn_tk_hf_encode_batch_run(h, r, PAR_ROWS, &o, 1u << 24, &run, &b, &bad);
            FK_CHECK(!s.off_thread, "stop is polled on the calling thread only");
            if (s.polls < at) {
                FK_CHECK(rc == 0, "workers %u: an unreached stop changes nothing: %d", w, rc);
                dyn_tk_hfbatch_free(&b);
                if (w == 1)
                    break;
                continue;
            }
            FK_CHECK(rc == DYN_TK_E_CANCEL && !b.ids && !b.rows && bad == SIZE_MAX, "workers %u stop at poll %zu: rc %d", w, at, rc);
            FK_CHECK(s.polls == at, "no poll after the stop: %zu of %zu", s.polls, at);
            stopped++;
        }
        FK_CHECK(stopped >= (w == 1 ? 5u : 1u), "workers %u: the stop fired at %zu polls", w, stopped);
    }
    dyn_tk_hf_free(h);
}

static void rows_of(dyn_tk_hfrow_t* r, const char* a, const char* b)
{
    memset(r, 0, sizeof *r);
    r->a = (const uint8_t*)a;
    r->an = strlen(a);
    if (b) {
        r->pair = 1;
        r->b = (const uint8_t*)b;
        r->bn = strlen(b);
    }
}

static void t_vectors(void)
{
    dyn_tk_hf_t* h = bm_load(BM_PLAIN);
    dyn_tk_hfrow_t r[3];
    dyn_tk_hfopt_t o;
    dyn_tk_hfbatch_t b;
    size_t bad = 0;
    static const uint32_t ids[] = { 20, 0, 21, 0, 0, 0, 20, 1, 21, 2, 3, 21, 20, 22, 21, 0, 0, 0 };
    static const uint8_t att[] = { 1, 1, 1, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0 };
    static const uint8_t typ[] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 0, 0, 0, 0, 0, 0 };
    static const uint8_t spec[] = { 1, 0, 1, 1, 1, 1, 1, 0, 1, 0, 0, 1, 1, 1, 1, 1, 1, 1 };
    static const uint8_t seq[] = { 2, 0, 2, 2, 2, 2, 2, 0, 2, 1, 1, 2, 2, 0, 2, 2, 2, 2 };
    static const uint32_t off[] = { 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 1, 2, 3, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0 };
    memset(&o, 0, sizeof o);
    o.add_special = 1;
    o.want_off = 1;
    rows_of(&r[0], "a", NULL);
    rows_of(&r[1], "b", "c d");
    rows_of(&r[2], "<s>", NULL);
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 3, &o, 18, &b, &bad) == 0 && bad == SIZE_MAX, "three rows at exactly max_slots");
    FK_CHECK(b.rows == 3 && b.length == 6, "shape %zu x %zu", b.rows, b.length);
    FK_CHECK(b.length == 6 && memcmp(b.ids, ids, sizeof ids) == 0, "ids");
    FK_CHECK(b.length == 6 && memcmp(b.att, att, sizeof att) == 0, "attention mask");
    FK_CHECK(b.length == 6 && memcmp(b.typ, typ, sizeof typ) == 0, "type ids");
    FK_CHECK(b.length == 6 && memcmp(b.spec, spec, sizeof spec) == 0, "special mask");
    FK_CHECK(b.length == 6 && memcmp(b.seq, seq, sizeof seq) == 0, "sequence index");
    FK_CHECK(b.length == 6 && memcmp(b.off, off, sizeof off) == 0, "offsets");
    FK_CHECK(b.lengths && b.lengths[0] == 3 && b.lengths[1] == 6 && b.lengths[2] == 3, "lengths");
    dyn_tk_hfbatch_free(&b);
    FK_CHECK(b.ids == NULL && b.rows == 0, "free clears");
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 3, &o, 17, &b, &bad) == DYN_TK_E_LIMIT && bad == SIZE_MAX && !b.ids, "max_slots + 1 slots");
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 3, &o, 0, &b, &bad) == DYN_TK_E_LIMIT && bad == SIZE_MAX, "max_slots 0 with ids");
    o.pad_to = 7;
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 3, &o, 21, &b, &bad) == 0 && b.length == 7, "pad target at max_slots");
    dyn_tk_hfbatch_free(&b);
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 3, &o, 20, &b, &bad) == DYN_TK_E_LIMIT && bad == SIZE_MAX, "pad target over max_slots");
    o.pad_to = 0xFFFFFFFFu;
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 3, &o, 1000, &b, &bad) == DYN_TK_E_LIMIT, "a huge pad target is refused before any row");
    o.pad_to = 0;
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 0, &o, 0, &b, &bad) == 0 && b.rows == 0 && b.length == 0 && b.ids && b.lengths, "no rows");
    dyn_tk_hfbatch_free(&b);
    o.add_special = 0;
    rows_of(&r[0], "", NULL);
    rows_of(&r[1], "", "");
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 2, &o, 0, &b, &bad) == 0 && b.length == 0 && b.lengths[0] == 0 && b.lengths[1] == 0, "empty rows, length 0");
    dyn_tk_hfbatch_free(&b);
    dyn_tk_hf_free(h);
    h = bm_load(BM_ROBERTA);
    rows_of(&r[0], "a", "b");
    o.add_special = 0;
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 1, &o, 100, &b, &bad) == 0 && b.length == 2 && b.typ[0] == 0 && b.typ[1] == 1, "Roberta pair without specials: B is type 1");
    dyn_tk_hfbatch_free(&b);
    o.add_special = 1;
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 1, &o, 100, &b, &bad) == 0 && b.length == 6 && b.typ[4] == 0 && b.typ[5] == 0, "Roberta pair with specials: all type 0");
    dyn_tk_hfbatch_free(&b);
    dyn_tk_hf_free(h);
    h = bm_load(BM_ONLYSECOND);
    rows_of(&r[0], "a", NULL);
    rows_of(&r[1], "a", "b c d");
    rows_of(&r[2], "a b c d 1 2", "a");
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 3, &o, 100, &b, &bad) == DYN_TK_E_TRUNC && bad == 2 && !b.ids, "the failing row is named");
    dyn_tk_hf_free(h);
    h = bm_load(BM_SINGLEONLY);
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 3, &o, 100, &b, &bad) == DYN_TK_E_ARG && bad == 1, "a pair without a pair template names its row");
    dyn_tk_hf_free(h);
}

static void t_random(void)
{
    static dyn_tk_hf_t* h[BM_KINDS];
    static char text[16][64];
    fk_rng_t g = fk_stream("random");
    unsigned long it, iters = fk_iters(6000);
    int kind;
    for (kind = 0; kind < BM_KINDS; kind++)
        h[kind] = bm_load(kind);
    for (it = 0; it < iters; it++) {
        dyn_tk_hfrow_t r[8];
        dyn_tk_hfopt_t o;
        size_t n = fk_below(&g, 7), i, max_slots;
        const char* err;
        memset(&o, 0, sizeof o);
        memset(r, 0, sizeof r);
        kind = (int)fk_below(&g, BM_KINDS);
        o.add_special = (int)fk_below(&g, 2);
        o.want_off = (int)fk_below(&g, 2);
        o.trunc_left = (int)fk_below(&g, 2);
        o.trunc_side_set = (int)fk_below(&g, 2);
        o.pad_left = (int)fk_below(&g, 2);
        o.pad_side_set = (int)fk_below(&g, 2);
        o.no_pad = (int)fk_below(&g, 3) == 0;
        o.no_trunc = (int)fk_below(&g, 5) == 0;
        o.max_len = !o.no_trunc && fk_below(&g, 2) ? (uint32_t)fk_below(&g, 18) + 1 : 0;
        o.pad_to = fk_below(&g, 3) == 0 ? (uint32_t)fk_below(&g, 20) + 1 : 0;
        max_slots = fk_below(&g, 5) == 0 ? fk_below(&g, 60) : 100000;
        for (i = 0; i < n; i++) {
            int side;
            r[i].pair = (int)fk_below(&g, 2);
            for (side = 0; side <= r[i].pair; side++) {
                char* out = text[2 * i + (size_t)side];
                size_t words = fk_below(&g, 9), w, len = 0;
                for (w = 0; w < words; w++)
                    len = dyn_snp_adv(len, 64, snprintf(out + len, 64 - len, "%s%s", w ? " " : "", bm_words[fk_below(&g, BM_NWORDS)]));
                if (side) {
                    r[i].b = (const uint8_t*)out;
                    r[i].bn = len;
                } else {
                    r[i].a = (const uint8_t*)out;
                    r[i].an = len;
                }
            }
        }
        {
            dyn_tk_hfrun_t run = run_of(2 + (unsigned)fk_below(&g, 3), 1 + fk_below(&g, 3));
            err = bm_check(h[kind], kind, r, n, &o, max_slots, fk_below(&g, 3) ? NULL : &run);
        }
        FK_CHECK(!err, "iteration %lu kind %d: %s", it, kind, err ? err : "");
        if (err)
            break;
    }
    for (kind = 0; kind < BM_KINDS; kind++)
        dyn_tk_hf_free(h[kind]);
}

static atomic_size_t om_at, om_seen;
static atomic_long om_live;

static void* om_malloc(size_t n)
{
    void* p;
    if (atomic_fetch_add(&om_seen, 1) + 1 == om_at)
        return NULL;
    p = malloc(n);
    om_live += p != NULL;
    return p;
}

static void* om_realloc(void* q, size_t n)
{
    void* p;
    int fresh = q == NULL;
    if (atomic_fetch_add(&om_seen, 1) + 1 == om_at)
        return NULL;
    p = realloc(q, n);
    om_live += p != NULL && fresh;
    return p;
}

static void om_free(void* p)
{
    om_live -= p != NULL;
    free(p);
}

static void t_oom(unsigned workers)
{
    dyn_tk_hf_t* h = bm_load(BM_FIXED_LEFT);
    static char big[6000];
    dyn_tk_hfrow_t r[3];
    dyn_tk_hfopt_t o;
    dyn_tk_hfbatch_t b;
    size_t bad, k, i, failed = 0;
    int rc = DYN_TK_E_NOMEM;
    dyn_tk_hfrun_t run = run_of(workers, 1);
    for (i = 0; i + 2 < sizeof big; i += 2) {
        big[i] = 'a';
        big[i + 1] = ' ';
    }
    memset(&o, 0, sizeof o);
    o.add_special = 1;
    o.want_off = 1;
    rows_of(&r[0], big, NULL);
    rows_of(&r[1], "b", big);
    rows_of(&r[2], "<s> a", NULL);
    FK_CHECK(dyn_tk_hf_encode_batch(h, r, 3, &o, 1u << 20, &b, &bad) == 0, "warm the caller's word cache before blocks are counted");
    dyn_tk_hfbatch_free(&b);
    for (k = 1; rc && k < 2000; k++) {
        om_at = k;
        om_seen = 0;
        om_live = 0;
        dyn_tk_set_allocator(om_malloc, om_realloc, om_free);
        rc = dyn_tk_hf_encode_batch_run(h, r, 3, &o, 1u << 20, &run, &b, &bad);
        FK_CHECK(rc == 0 || (rc == DYN_TK_E_NOMEM && !b.ids), "oom at %zu: rc %d", k, rc);
        if (rc)
            failed++;
        dyn_tk_hfbatch_free(&b);
        FK_CHECK(om_live == 0, "oom at %zu: %ld blocks left", k, (long)om_live);
        dyn_tk_set_allocator(NULL, NULL, NULL);
    }
    FK_CHECK(rc == 0 && failed > 10, "the sweep ran to success after %zu refused allocations", failed);
    dyn_tk_hf_free(h);
}

int main(void)
{
    fk_init("test_textk_batch");
    if (fk_only("vectors")) {
        fk_case = "vectors";
        t_vectors();
    }
    if (fk_only("random"))
        t_random();
    if (fk_only("oom")) {
        fk_case = "oom";
        t_oom(1);
        t_oom(3);
    }
    if (fk_only("parallel")) {
        fk_case = "parallel";
        t_parallel();
    }
    if (fk_only("stop")) {
        fk_case = "stop";
        t_stop();
    }
    return fk_done("test_textk_batch");
}
