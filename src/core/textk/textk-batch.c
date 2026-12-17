#include "textk-hfint.h"

#define HFB_CHUNK_ROWS 256u
#define HFB_CHUNK_BYTES ((size_t)32 << 10)
#define HFB_POLL_BYTES ((size_t)4 << 10)
#define HFB_PAR_SLOTS ((size_t)1 << 18)

typedef struct {
    uint32_t n;
    uint32_t na;
    uint32_t nb;
} hfb_len_t;

typedef struct {
    uint8_t* p;
    size_t n;
    size_t cap;
} hfb_buf_t;

static int hfb_append(hfb_buf_t* b, const void* src, size_t bytes)
{
    if (bytes > b->cap - b->n) {
        size_t c = b->cap ? b->cap : 4096;
        uint8_t* q;
        while (c - b->n < bytes) {
            if (c > SIZE_MAX / 2)
                return DYN_TK_E_NOMEM;
            c *= 2;
        }
        q = dyn_tk_realloc(b->p, c);
        if (!q)
            return DYN_TK_E_NOMEM;
        b->p = q;
        b->cap = c;
    }
    if (bytes)
        memcpy(b->p + b->n, src, bytes);
    b->n += bytes;
    return 0;
}

static void hfb_layout(const dyn_tk_hf_t* h, int pair, int add, size_t na, size_t nb, uint8_t* typ, uint8_t* seq)
{
    static const tp_item_t one[1] = { { TP_A, 0, 0 } };
    static const tp_item_t two[2] = { { TP_A, 0, 0 }, { TP_B, 1, 0 } };
    const tp_item_t* tp;
    size_t ntp, k, pos = 0;
    if (pair) {
        tp = h->has_pair ? h->tp2 : two;
        ntp = h->has_pair ? h->ntp2 : 2;
    } else {
        tp = h->ntp1 ? h->tp1 : one;
        ntp = h->ntp1 ? h->ntp1 : 1;
    }
    for (k = 0; k < ntp; k++) {
        uint8_t type = tp[k].type, which = 2;
        size_t cnt = 1;
        if (tp[k].kind == TP_SPECIAL) {
            if (!add)
                continue;
        } else if (tp[k].kind == TP_A) {
            cnt = na;
            which = 0;
        } else {
            cnt = nb;
            which = 1;
            if (h->roberta && !add)
                type = 1;
        }
        memset(typ + pos, type, cnt);
        if (seq)
            memset(seq + pos, which, cnt);
        pos += cnt;
    }
}

static void hfb_pad(dyn_tk_hfbatch_t* b, size_t from, size_t to, uint32_t id, uint8_t type)
{
    size_t k;
    for (k = from; k < to; k++)
        b->ids[k] = id;
    memset(b->att + from, 0, to - from);
    memset(b->typ + from, type, to - from);
    if (b->off) {
        memset(b->off + 2 * from, 0, (to - from) * 2 * sizeof *b->off);
        memset(b->spec + from, 1, to - from);
        memset(b->seq + from, 2, to - from);
    }
}

void dyn_tk_hfbatch_free(dyn_tk_hfbatch_t* b)
{
    dyn_tk_free(b->ids);
    dyn_tk_free(b->att);
    dyn_tk_free(b->typ);
    dyn_tk_free(b->lengths);
    dyn_tk_free(b->off);
    dyn_tk_free(b->spec);
    dyn_tk_free(b->seq);
    memset(b, 0, sizeof *b);
}

typedef struct {
    hfb_buf_t ids, off, spec;
    size_t first, bad;
    int rc;
} hfb_chunk_t;

typedef struct {
    const dyn_tk_hf_t* h;
    const dyn_tk_hfrow_t* rows;
    const dyn_tk_hfopt_t* o;
    const dyn_tk_hfrun_t* run;
    dyn_tk_hfbatch_t* out;
    hfb_len_t* len;
    hfb_chunk_t* chunks;
    size_t n, nchunks, row_max, length;
    _Atomic size_t next;
    _Atomic size_t min_bad;
    _Atomic int halt;
    int pleft;
    uint32_t pid;
} hfb_job_t;

static size_t hfb_row_bytes(const dyn_tk_hfrow_t* r)
{
    return r->an + (r->pair ? r->bn : 0);
}

static int hfb_halted(hfb_job_t* j, unsigned worker, size_t* acc, size_t bytes)
{
    if (worker == 0 && j->run && j->run->stop) {
        *acc += bytes + 64;
        if (*acc >= HFB_POLL_BYTES) {
            *acc = 0;
            if (j->run->stop(j->run->stop_ctx))
                atomic_store(&j->halt, 1);
        }
    }
    return atomic_load_explicit(&j->halt, memory_order_relaxed);
}

static size_t hfb_chunk_end(const hfb_job_t* j, size_t c)
{
    return c + 1 < j->nchunks ? j->chunks[c + 1].first : j->n;
}

static size_t hfb_split(const dyn_tk_hfrow_t* rows, size_t n, size_t grain, hfb_chunk_t* out)
{
    size_t i, count = 0, in = 0, bytes = 0;
    for (i = 0; i < n; i++) {
        if (!in || in == grain || bytes >= HFB_CHUNK_BYTES) {
            if (out)
                out[count].first = i;
            count++;
            in = 0;
            bytes = 0;
        }
        in++;
        bytes += hfb_row_bytes(&rows[i]);
    }
    return count;
}

static void hfb_lower(_Atomic size_t* min, size_t v)
{
    size_t cur = atomic_load(min);
    while (v < cur && !atomic_compare_exchange_weak(min, &cur, v)) {
    }
}

static void hfb_shrink(hfb_buf_t* b)
{
    uint8_t* q;
    if (!b->n || b->n == b->cap)
        return;
    q = dyn_tk_realloc(b->p, b->n);
    if (q) {
        b->p = q;
        b->cap = b->n;
    }
}

static void hfb_chunk_free(hfb_chunk_t* ck)
{
    dyn_tk_free(ck->ids.p);
    dyn_tk_free(ck->off.p);
    dyn_tk_free(ck->spec.p);
    ck->ids.p = NULL;
    ck->off.p = NULL;
    ck->spec.p = NULL;
}

static int hfb_row(hfb_job_t* j, dyn_tk_hfopt_t* ro, hfb_chunk_t* ck, size_t i)
{
    const dyn_tk_hfrow_t* r = &j->rows[i];
    dyn_tk_hfout_t t;
    int rc;
    ro->pair = r->pair;
    ro->text2 = r->b;
    ro->n2 = r->bn;
    ck->bad = i;
    rc = dyn_tk_hf_encode(j->h, r->a, r->an, ro, &t);
    if (rc)
        return rc;
    j->len[i].n = (uint32_t)t.n;
    j->len[i].na = (uint32_t)t.na;
    j->len[i].nb = (uint32_t)t.nb;
    if (t.n > j->row_max) {
        ck->bad = SIZE_MAX;
        rc = DYN_TK_E_LIMIT;
    }
    if (!rc)
        rc = hfb_append(&ck->ids, t.ids, t.n * sizeof *t.ids);
    if (!rc && ro->want_off)
        rc = hfb_append(&ck->off, t.off, t.n * 2 * sizeof *t.off);
    if (!rc && ro->want_off)
        rc = hfb_append(&ck->spec, t.spec, t.n);
    if (rc == DYN_TK_E_NOMEM)
        ck->bad = SIZE_MAX;
    dyn_tk_hfout_free(&t);
    return rc;
}

static void hfb_encode_worker(void* arg, unsigned worker)
{
    hfb_job_t* j = arg;
    dyn_tk_hfopt_t ro = *j->o;
    size_t c, acc = HFB_POLL_BYTES;
    ro.pad_to = 0;
    ro.no_pad = 1;
    ro.want_types = 0;
    ro.want_masks = ro.want_off;
    while ((c = atomic_fetch_add(&j->next, 1)) < j->nchunks) {
        hfb_chunk_t* ck = &j->chunks[c];
        size_t i, end = hfb_chunk_end(j, c);
        for (i = ck->first; i < end; i++) {
            if (hfb_halted(j, worker, &acc, hfb_row_bytes(&j->rows[i])))
                return;
            if (i > atomic_load_explicit(&j->min_bad, memory_order_relaxed))
                break;
            ck->rc = hfb_row(j, &ro, ck, i);
            if (ck->rc) {
                hfb_lower(&j->min_bad, i);
                break;
            }
        }
        hfb_shrink(&ck->ids);
        hfb_shrink(&ck->off);
        hfb_shrink(&ck->spec);
    }
}

static void hfb_write_worker(void* arg, unsigned worker)
{
    hfb_job_t* j = arg;
    dyn_tk_hfbatch_t* out = j->out;
    const dyn_tk_hf_t* h = j->h;
    int want = j->o->want_off;
    size_t c, acc = HFB_POLL_BYTES, length = j->length;
    while ((c = atomic_fetch_add(&j->next, 1)) < j->nchunks) {
        hfb_chunk_t* ck = &j->chunks[c];
        size_t i, at = 0, end = hfb_chunk_end(j, c);
        if (hfb_halted(j, worker, &acc, HFB_POLL_BYTES))
            return;
        for (i = ck->first; i < end; i++) {
            size_t base = i * length, k = j->len[i].n, lead = j->pleft ? length - k : 0, first = base + lead;
            hfb_pad(out, base, first, j->pid, (uint8_t)h->pad_type);
            hfb_pad(out, first + k, base + length, j->pid, (uint8_t)h->pad_type);
            if (k)
                memcpy(out->ids + first, ck->ids.p + at * sizeof *out->ids, k * sizeof *out->ids);
            memset(out->att + first, 1, k);
            hfb_layout(h, j->rows[i].pair, j->o->add_special, j->len[i].na, j->len[i].nb, out->typ + first, want ? out->seq + first : NULL);
            if (want && k) {
                memcpy(out->off + 2 * first, ck->off.p + at * 2 * sizeof *out->off, k * 2 * sizeof *out->off);
                memcpy(out->spec + first, ck->spec.p + at, k);
            }
            out->lengths[i] = (uint32_t)k;
            at += k;
        }
        hfb_chunk_free(ck);
    }
}

static void hfb_dispatch(hfb_job_t* j, unsigned workers, void (*fn)(void*, unsigned))
{
    atomic_store(&j->next, 0);
    if (workers > 1)
        j->run->run(j->run->run_ctx, workers, fn, j);
    else
        fn(j, 0);
}

int dyn_tk_hf_encode_batch(const dyn_tk_hf_t* h, const dyn_tk_hfrow_t* rows, size_t n, const dyn_tk_hfopt_t* o, size_t max_slots, dyn_tk_hfbatch_t* out,
    size_t* bad_row)
{
    return dyn_tk_hf_encode_batch_run(h, rows, n, o, max_slots, NULL, out, bad_row);
}

int dyn_tk_hf_encode_batch_run(const dyn_tk_hf_t* h, const dyn_tk_hfrow_t* rows, size_t n, const dyn_tk_hfopt_t* o, size_t max_slots, const dyn_tk_hfrun_t* run,
    dyn_tk_hfbatch_t* out, size_t* bad_row)
{
    hfb_job_t j;
    unsigned workers = run && run->run && run->workers > 1 ? run->workers : 1;
    size_t i, c, longest = 0, padto, slots, grain = run ? run->grain : 0;
    int rc = 0, want = o->want_off;
    memset(out, 0, sizeof *out);
    memset(&j, 0, sizeof j);
    *bad_row = SIZE_MAX;
    padto = o->pad_to ? o->pad_to : (!o->no_pad && h->has_pad && h->pad_len != DYN_TK_HF_PAD_LONGEST ? h->pad_len : 0);
    if (max_slots > SIZE_MAX / 16)
        max_slots = SIZE_MAX / 16;
    if (n > SIZE_MAX / 128 || (n && padto > max_slots / n))
        return DYN_TK_E_LIMIT;
    if (!grain) {
        grain = workers > 1 ? n / ((size_t)workers * 4) : HFB_CHUNK_ROWS;
        grain = grain < 1 ? 1 : grain > HFB_CHUNK_ROWS ? HFB_CHUNK_ROWS : grain;
    }
    j.h = h;
    j.rows = rows;
    j.o = o;
    j.run = run;
    j.out = out;
    j.n = n;
    j.row_max = n ? max_slots / n : SIZE_MAX;
    atomic_init(&j.next, 0);
    atomic_init(&j.min_bad, SIZE_MAX);
    atomic_init(&j.halt, 0);
    j.nchunks = hfb_split(rows, n, grain, NULL);
    if (workers > j.nchunks)
        workers = (unsigned)j.nchunks;
    j.len = dyn_tk_malloc(n ? n * sizeof *j.len : 1);
    j.chunks = dyn_tk_malloc(j.nchunks ? j.nchunks * sizeof *j.chunks : 1);
    if (!j.len || !j.chunks) {
        j.nchunks = 0;
        rc = DYN_TK_E_NOMEM;
        goto done;
    }
    memset(j.chunks, 0, j.nchunks * sizeof *j.chunks);
    (void)hfb_split(rows, n, grain, j.chunks);
    hfb_dispatch(&j, workers, hfb_encode_worker);
    if (atomic_load(&j.halt)) {
        rc = DYN_TK_E_CANCEL;
        goto done;
    }
    for (c = 0; c < j.nchunks; c++)
        if (j.chunks[c].rc) {
            rc = j.chunks[c].rc;
            *bad_row = j.chunks[c].bad;
            goto done;
        }
    for (i = 0; i < n; i++)
        if (j.len[i].n > longest)
            longest = j.len[i].n;
    j.length = longest > padto ? longest : padto;
    slots = n * j.length;
    out->ids = dyn_tk_malloc((slots + 1) * sizeof *out->ids);
    out->att = dyn_tk_malloc(slots + 1);
    out->typ = dyn_tk_malloc(slots + 1);
    out->lengths = dyn_tk_malloc((n + 1) * sizeof *out->lengths);
    if (want) {
        out->off = dyn_tk_malloc((slots + 1) * 2 * sizeof *out->off);
        out->spec = dyn_tk_malloc(slots + 1);
        out->seq = dyn_tk_malloc(slots + 1);
    }
    if (!out->ids || !out->att || !out->typ || !out->lengths || (want && (!out->off || !out->spec || !out->seq))) {
        rc = DYN_TK_E_NOMEM;
        goto done;
    }
    j.pleft = (o->pad_side_set || o->pad_left) ? o->pad_left : h->pad_left;
    j.pid = h->has_pad ? h->pad_id : 0;
    hfb_dispatch(&j, slots >= HFB_PAR_SLOTS || (run && run->grain) ? workers : 1, hfb_write_worker);
    if (atomic_load(&j.halt)) {
        rc = DYN_TK_E_CANCEL;
        goto done;
    }
    out->rows = n;
    out->length = j.length;
done:
    for (c = 0; c < j.nchunks; c++)
        hfb_chunk_free(&j.chunks[c]);
    dyn_tk_free(j.chunks);
    dyn_tk_free(j.len);
    if (rc)
        dyn_tk_hfbatch_free(out);
    return rc;
}
