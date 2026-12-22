#include "textk_batch_model.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FB_ROWS 3u
#define FB_WORDS 6u

static dyn_tk_hf_t* fb_cache[BM_KINDS];

typedef struct {
    unsigned first, polls, stop_at;
} fb_run_t;

static void fb_workers(void* ctx, unsigned workers, void (*fn)(void*, unsigned), void* arg)
{
    const fb_run_t* r = ctx;
    unsigned i;
    for (i = 0; i < workers; i++)
        fn(arg, (r->first + i) % workers);
}

static int fb_stop(void* ctx)
{
    fb_run_t* r = ctx;
    return ++r->polls == r->stop_at;
}

typedef struct {
    const uint8_t* p;
    size_t n;
} fb_in_t;

static unsigned fb_byte(fb_in_t* in)
{
    if (!in->n)
        return 0;
    in->n--;
    return *in->p++;
}

static size_t fb_text(fb_in_t* in, unsigned words, char* out)
{
    size_t n = 0;
    unsigned i;
    for (i = 0; i < words; i++) {
        const char* w = bm_words[fb_byte(in) % BM_NWORDS];
        size_t l = strlen(w);
        if (i)
            out[n++] = ' ';
        memcpy(out + n, w, l);
        n += l;
    }
    return n;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static char text[2 * FB_ROWS][4 * FB_WORDS + 1];
    dyn_tk_hfrow_t rows[FB_ROWS];
    dyn_tk_hfopt_t o;
    fb_in_t in;
    unsigned kind, flags, n, i, v;
    size_t max_slots;
    const char* err;
    if (size < 6)
        return 0;
    in.p = data;
    in.n = size;
    kind = fb_byte(&in) % BM_KINDS;
    flags = fb_byte(&in);
    memset(&o, 0, sizeof o);
    memset(rows, 0, sizeof rows);
    o.add_special = flags & 1;
    o.want_off = (flags >> 1) & 1;
    o.trunc_left = (flags >> 2) & 1;
    o.trunc_side_set = (flags >> 3) & 1;
    o.pad_left = (flags >> 4) & 1;
    o.pad_side_set = (flags >> 5) & 1;
    o.no_pad = (flags >> 6) & 1;
    o.no_trunc = (flags >> 7) & 1;
    v = fb_byte(&in);
    o.max_len = o.no_trunc || !(v & 1) ? 0 : 1 + (v >> 1) % 20;
    v = fb_byte(&in);
    o.pad_to = (v & 1) ? 1 + (v >> 1) % 24 : 0;
    v = fb_byte(&in);
    max_slots = (v & 1) ? (v >> 1) : 100000;
    n = fb_byte(&in) % (FB_ROWS + 1);
    for (i = 0; i < n; i++) {
        unsigned shape = fb_byte(&in);
        rows[i].pair = shape & 1;
        rows[i].an = fb_text(&in, (shape >> 1) % (FB_WORDS + 1), text[2 * i]);
        rows[i].a = (const uint8_t*)text[2 * i];
        if (rows[i].pair) {
            rows[i].bn = fb_text(&in, fb_byte(&in) % (FB_WORDS + 1), text[2 * i + 1]);
            rows[i].b = (const uint8_t*)text[2 * i + 1];
        }
    }
    if (!fb_cache[kind])
        fb_cache[kind] = bm_load((int)kind);
    v = fb_byte(&in);
    {
        fb_run_t fr;
        dyn_tk_hfrun_t run;
        memset(&fr, 0, sizeof fr);
        memset(&run, 0, sizeof run);
        run.run = fb_workers;
        run.run_ctx = &fr;
        run.workers = 1 + (v & 3);
        run.grain = (v >> 2) & 3;
        fr.first = (v >> 4) & 3;
        err = bm_check(fb_cache[kind], (int)kind, rows, n, &o, max_slots, &run);
        if (!err && (v & 64)) {
            dyn_tk_hfbatch_t b;
            size_t bad = 0;
            int rc;
            fr.stop_at = 1 + (v >> 7);
            run.stop = fb_stop;
            run.stop_ctx = &fr;
            rc = dyn_tk_hf_encode_batch_run(fb_cache[kind], rows, n, &o, max_slots, &run, &b, &bad);
            if (fr.polls >= fr.stop_at && (rc != DYN_TK_E_CANCEL || b.ids || b.rows || bad != SIZE_MAX))
                err = "a reached stop did not cancel";
            else if (fr.polls < fr.stop_at && rc == DYN_TK_E_CANCEL)
                err = "cancelled without a stop";
            dyn_tk_hfbatch_free(&b);
        }
    }
    if (err) {
        fprintf(stderr, "fuzz_textk_batch: %s\n", err);
        abort();
    }
    return 0;
}
