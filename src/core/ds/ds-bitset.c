#include "ds-internal.h"
#include "ds-heap.h"

#define DS_BS_CHUNKED 0xFFFFFFFFu
#define DS_BS_CHUNKW 1024u
#define DS_BS_EMPTY 0
#define DS_BS_ARRAY 1
#define DS_BS_BITMAP 2
#define DS_BS_RUN 3

void dyn_bitset_init(dyn_bitset_t* b)
{
    b->words = NULL;
    b->nwords = 0;
    b->cc = 0;
}

void dyn_bitset_free(dyn_bitset_t* b)
{
    DYN_DS_FREE(b->words);
    b->words = NULL;
    b->nwords = 0;
}

int dyn_bitset_reserve(dyn_bitset_t* b, uint32_t wi)
{
    uint32_t ncap;
    uint64_t* nw;
    if (wi < b->nwords)
        return 0;
    if (wi >= DYN_BITSET_MAX_WORDS)
        return -1;
    ncap = b->nwords ? b->nwords : 4;
    while (ncap <= wi)
        ncap *= 2;
    nw = (uint64_t*)DYN_DS_REALLOC(b->words, (size_t)ncap * sizeof(uint64_t));
    if (!nw)
        return -1;
    memset(nw + b->nwords, 0, (size_t)(ncap - b->nwords) * sizeof(uint64_t));
    b->words = nw;
    b->nwords = ncap;
    return 0;
}

uint64_t dyn_bitset_count(const dyn_bitset_t* b)
{
    uint64_t total = 0;
    uint32_t i;
    for (i = 0; i < b->nwords; i++)
        total += (uint64_t)__builtin_popcountll(b->words[i]);
    return total;
}

int64_t dyn_bitset_next_set(const dyn_bitset_t* b, uint32_t from)
{
    uint32_t wi = from >> 6;
    uint64_t w;
    if (wi >= b->nwords)
        return -1;
    w = b->words[wi] & (~(uint64_t)0 << (from & 63));
    for (;;) {
        if (w)
            return (int64_t)wi * 64 + __builtin_ctzll(w);
        if (++wi >= b->nwords)
            return -1;
        w = b->words[wi];
    }
}

int64_t dyn_bitset_prev_set(const dyn_bitset_t* b, uint32_t from)
{
    const uint64_t* words = b->words;
    uint32_t wi, nw = b->nwords;
    uint64_t w;
    if (!nw)
        return -1;
    if ((from >> 6) >= nw) {
        wi = nw - 1;
        w = words[wi];
    } else {
        wi = from >> 6;
        w = words[wi] & (~(uint64_t)0 >> (63 - (from & 63)));
    }
    for (;;) {
        if (w)
            return (int64_t)wi * 64 + 63 - __builtin_clzll(w);
        if (!wi--)
            return -1;
        w = words[wi];
    }
}

int dyn_bitset_combine(dyn_bitset_t* a, const dyn_bitset_t* o, int op)
{
    uint32_t i, on = op == DYN_BITSET_AND ? o->nwords : dyn_bitset_used_words(o);
    if (op != DYN_BITSET_AND && on > a->nwords && dyn_bitset_reserve(a, on - 1) < 0)
        return -1;
    for (i = 0; i < a->nwords; i++) {
        uint64_t ow = i < on ? o->words[i] : 0;
        if (op == DYN_BITSET_AND)
            a->words[i] &= ow;
        else if (op == DYN_BITSET_OR)
            a->words[i] |= ow;
        else
            a->words[i] ^= ow;
    }
    return 0;
}

void dyn_bitset_reset(dyn_bitset_t* b)
{
    if (b->nwords)
        memset(b->words, 0, (size_t)b->nwords * sizeof(uint64_t));
}

uint32_t dyn_bitset_used_words(const dyn_bitset_t* b)
{
    uint32_t n = b->nwords;
    while (n && !b->words[n - 1])
        n--;
    return n;
}

int dyn_bitset_clone(dyn_bitset_t* dst, const dyn_bitset_t* src)
{
    uint32_t n = dyn_bitset_used_words(src);
    dyn_bitset_init(dst);
    dst->cc = src->cc;
    if (!n)
        return 0;
    dst->words = (uint64_t*)DYN_DS_MALLOC((size_t)n * sizeof(uint64_t));
    if (!dst->words)
        return -1;
    memcpy(dst->words, src->words, (size_t)n * sizeof(uint64_t));
    dst->nwords = n;
    return 0;
}

int dyn_bitset_equal(const dyn_bitset_t* a, const dyn_bitset_t* b)
{
    uint32_t na = dyn_bitset_used_words(a);
    return na == dyn_bitset_used_words(b) && (!na || !memcmp(a->words, b->words, (size_t)na * sizeof(uint64_t)));
}

void dyn_bitset_shrink(dyn_bitset_t* b)
{
    uint32_t n = dyn_bitset_used_words(b);
    uint64_t* nw;
    if (n == b->nwords)
        return;
    if (!n) {
        dyn_bitset_free(b);
        return;
    }
    nw = (uint64_t*)DYN_DS_REALLOC(b->words, (size_t)n * sizeof(uint64_t));
    if (!nw)
        return;
    b->words = nw;
    b->nwords = n;
}

size_t dyn_bitset_bytes(const dyn_bitset_t* b)
{
    return (size_t)b->nwords * sizeof(uint64_t);
}

int64_t dyn_bitset_set_many(dyn_bitset_t* b, const uint32_t* idx, uint32_t k)
{
    uint32_t i, hi = 0;
    int64_t added = 0;
    for (i = 0; i < k; i++)
        hi = idx[i] > hi ? idx[i] : hi;
    if (k && hi >= DYN_BITSET_MAX_BITS)
        return -2;
    if (k && dyn_bitset_reserve(b, hi >> 6) < 0)
        return -1;
    for (i = 0; i < k; i++) {
        uint64_t m = (uint64_t)1 << (idx[i] & 63), *w = &b->words[idx[i] >> 6];
        added += !(*w & m);
        *w |= m;
    }
    return added;
}

uint32_t dyn_bitset_clear_many(dyn_bitset_t* b, const uint32_t* idx, uint32_t k)
{
    uint32_t i, cleared = 0;
    for (i = 0; i < k; i++) {
        uint32_t wi = idx[i] >> 6;
        uint64_t m = (uint64_t)1 << (idx[i] & 63);
        if (wi < b->nwords && (b->words[wi] & m)) {
            b->words[wi] &= ~m;
            cleared++;
        }
    }
    return cleared;
}

void dyn_bitset_get_many(const dyn_bitset_t* b, const uint32_t* idx, uint32_t k, uint8_t* out)
{
    uint32_t i;
    for (i = 0; i < k; i++)
        out[i] = (uint8_t)dyn_bitset_get(b, idx[i]);
}

uint32_t dyn_bitset_fill(const dyn_bitset_t* b, uint64_t start, uint32_t* out, uint32_t max)
{
    uint32_t wi = 0, n = 0;
    uint64_t w = 0;
    for (; wi < b->nwords; wi++) {
        uint32_t pc = (uint32_t)__builtin_popcountll(b->words[wi]);
        if (start < pc)
            break;
        start -= pc;
    }
    if (wi < b->nwords) {
        w = b->words[wi];
        while (start--)
            w &= w - 1;
    }
    while (n < max && wi < b->nwords) {
        while (w && n < max) {
            out[n++] = wi * 64 + (uint32_t)__builtin_ctzll(w);
            w &= w - 1;
        }
        if (w)
            break;
        if (++wi < b->nwords)
            w = b->words[wi];
    }
    return n;
}

uint32_t dyn_bitset_copy_into(const dyn_bitset_t* b, uint64_t start, const dyn_tview_t* t)
{
    uint32_t buf[1024], got, total = 0;
    while (total < t->n) {
        uint32_t want = t->n - total > 1024 ? 1024 : (uint32_t)(t->n - total);
        got = dyn_bitset_fill(b, start + total, buf, want);
        if (!got)
            break;
        dyn_tview_put_u32s(t, total, buf, got);
        total += got;
    }
    return total;
}

static void ds_bs_chunk_stats(const uint64_t* w, uint32_t nw, uint32_t* bits, uint32_t* runs)
{
    uint32_t i, b = 0, r = 0;
    uint64_t prev = 0;
    for (i = 0; i < nw; i++) {
        uint64_t v = w[i];
        b += (uint32_t)__builtin_popcountll(v);
        r += (uint32_t)__builtin_popcountll(v & ~((v << 1) | prev));
        prev = v >> 63;
    }
    *bits = b;
    *runs = r;
}

static void ds_bs_put_run(dyn_ds_wbuf* w, uint32_t start, uint32_t len)
{
    dyn_ds_wbuf_put(w, start, 2);
    dyn_ds_wbuf_put(w, len - 1, 2);
}

static void ds_bs_write_runs(dyn_ds_wbuf* w, const uint64_t* words, uint32_t nw)
{
    uint32_t i, start = 0, len = 0;
    for (i = 0; i < nw; i++) {
        uint64_t v = words[i];
        uint32_t bit = 0;
        while (bit < 64) {
            uint64_t rest = v >> bit;
            uint32_t skip;
            if (!(rest & 1)) {
                if (len) {
                    ds_bs_put_run(w, start, len);
                    len = 0;
                }
                skip = rest ? (uint32_t)__builtin_ctzll(rest) : 64 - bit;
            } else {
                uint64_t inv = ~rest;
                skip = inv ? (uint32_t)__builtin_ctzll(inv) : 64 - bit;
                if (!len)
                    start = i * 64 + bit;
                len += skip;
            }
            bit += skip;
        }
    }
    if (len)
        ds_bs_put_run(w, start, len);
}

static void ds_bs_write_chunk(dyn_ds_wbuf* w, const uint64_t* words, uint32_t nw)
{
    uint32_t bits, runs, i;
    size_t sz_arr, sz_run, sz_map = (size_t)nw * 8;
    ds_bs_chunk_stats(words, nw, &bits, &runs);
    sz_arr = (size_t)bits * 2;
    sz_run = (size_t)runs * 4;
    if (bits == 0) {
        dyn_ds_wbuf_put(w, DS_BS_EMPTY, 1);
    } else if (sz_run <= sz_arr && sz_run < sz_map) {
        dyn_ds_wbuf_put(w, DS_BS_RUN, 1);
        dyn_ds_wbuf_put(w, runs, 2);
        ds_bs_write_runs(w, words, nw);
    } else if (sz_arr < sz_map) {
        dyn_ds_wbuf_put(w, DS_BS_ARRAY, 1);
        dyn_ds_wbuf_put(w, bits, 2);
        for (i = 0; i < nw; i++) {
            uint64_t v = words[i];
            while (v) {
                dyn_ds_wbuf_put(w, i * 64 + (uint32_t)__builtin_ctzll(v), 2);
                v &= v - 1;
            }
        }
    } else {
        dyn_ds_wbuf_put(w, DS_BS_BITMAP, 1);
        for (i = 0; i < nw; i++)
            dyn_ds_wbuf_put(w, words[i], 8);
    }
}

int dyn_bitset_encode(const dyn_bitset_t* b, const dyn_ds_sink* s)
{
    dyn_ds_wbuf w;
    uint32_t n = dyn_bitset_used_words(b), nchunks = (n + DS_BS_CHUNKW - 1) / DS_BS_CHUNKW, c;
    dyn_ds_wbuf_init(&w, s);
    dyn_ds_wbuf_put(&w, DS_BS_CHUNKED, 4);
    dyn_ds_wbuf_put(&w, n, 4);
    dyn_ds_wbuf_put(&w, nchunks, 4);
    for (c = 0; c < nchunks && !w.err; c++) {
        uint32_t off = c * DS_BS_CHUNKW, nw = n - off > DS_BS_CHUNKW ? DS_BS_CHUNKW : n - off;
        ds_bs_write_chunk(&w, b->words + off, nw);
    }
    return dyn_ds_wbuf_end(&w);
}

static int ds_bs_u16s(const dyn_ds_source* s, uint16_t* out, uint32_t cnt)
{
    const uint8_t* p = (const uint8_t*)out;
    uint32_t i;
    if (s->get(s->ud, (uint8_t*)out, (size_t)cnt * 2) < 0)
        return -1;
    for (i = 0; i < cnt; i++)
        out[i] = (uint16_t)(p[2 * i] | (p[2 * i + 1] << 8));
    return 0;
}

static int ds_bs_grow(dyn_bitset_t* b, uint32_t need, uint32_t total)
{
    uint32_t ncap;
    uint64_t* nw;
    if (need <= b->nwords)
        return 0;
    ncap = b->nwords > total / 2 ? total : b->nwords * 2;
    if (ncap < need)
        ncap = need;
    nw = (uint64_t*)DYN_DS_REALLOC(b->words, (size_t)ncap * sizeof(uint64_t));
    if (!nw)
        return -1;
    memset(nw + b->nwords, 0, (size_t)(ncap - b->nwords) * sizeof(uint64_t));
    b->words = nw;
    b->nwords = ncap;
    return 0;
}

static int ds_bs_read_chunk(dyn_bitset_t* b, const dyn_ds_source* s, uint32_t off, uint32_t nw, uint32_t total)
{
    uint64_t kind = 0, cnt = 0;
    uint32_t maxbit = nw * 64, i, j;
    uint64_t* words;
    uint16_t v[2048];
    if (dyn_ds_src_le(s, 1, &kind) < 0)
        return -1;
    if (kind == DS_BS_EMPTY)
        return 0;
    if (kind > DS_BS_RUN)
        return -1;
    if (kind == DS_BS_BITMAP) {
        if ((size_t)nw * 8 > s->left(s->ud))
            return -1;
    } else if (dyn_ds_src_le(s, 2, &cnt) < 0 || cnt * (kind == DS_BS_RUN ? 4u : 2u) > s->left(s->ud))
        return -1;
    if (ds_bs_grow(b, off + nw, total) < 0)
        return -2;
    words = b->words + off;
    if (kind == DS_BS_BITMAP) {
        for (i = 0; i < nw; i++) {
            uint64_t x;
            if (dyn_ds_src_le(s, 8, &x) < 0)
                return -1;
            words[i] = x;
        }
        return 0;
    }
    for (i = 0; i < cnt;) {
        uint32_t k = (uint32_t)cnt - i > 1024 ? 1024 : (uint32_t)cnt - i, per = kind == DS_BS_RUN ? 2 : 1;
        if (ds_bs_u16s(s, v, k * per) < 0)
            return -1;
        for (j = 0; j < k; j++) {
            uint32_t start = v[j * per], len = kind == DS_BS_RUN ? (uint32_t)v[j * 2 + 1] + 1 : 1, x, end;
            if (start >= maxbit || len > maxbit - start)
                return -1;
            end = start + len;
            for (x = start; x < end && (x & 63); x++)
                words[x >> 6] |= (uint64_t)1 << (x & 63);
            for (; x + 64 <= end; x += 64)
                words[x >> 6] = ~(uint64_t)0;
            for (; x < end; x++)
                words[x >> 6] |= (uint64_t)1 << (x & 63);
        }
        i += k;
    }
    return 0;
}

int dyn_bitset_decode(dyn_bitset_t* b, const dyn_ds_source* s, uint32_t max_words)
{
    uint64_t first, n, nchunks, c, x;
    uint32_t i;
    if (max_words > DYN_BITSET_MAX_WORDS)
        max_words = DYN_BITSET_MAX_WORDS;
    if (dyn_ds_src_le(s, 4, &first) < 0)
        return -1;
    if (first != DS_BS_CHUNKED) {
        n = first;
        if (n > max_words || n * 8 > s->left(s->ud) || s->charge(s->ud, n * 8) < 0)
            return -1;
        if (n && dyn_bitset_reserve(b, (uint32_t)n - 1) < 0)
            return -2;
        for (i = 0; i < n; i++) {
            if (dyn_ds_src_le(s, 8, &x) < 0)
                return -1;
            b->words[i] = x;
        }
        return 0;
    }
    if (dyn_ds_src_le(s, 4, &n) < 0 || dyn_ds_src_le(s, 4, &nchunks) < 0)
        return -1;
    if (n > max_words || nchunks != (n + DS_BS_CHUNKW - 1) / DS_BS_CHUNKW || nchunks > s->left(s->ud) || s->charge(s->ud, n * 8) < 0)
        return -1;
    for (c = 0; c < nchunks; c++) {
        uint32_t off = (uint32_t)c * DS_BS_CHUNKW, nw = (uint32_t)n - off > DS_BS_CHUNKW ? DS_BS_CHUNKW : (uint32_t)n - off;
        int rc = ds_bs_read_chunk(b, s, off, nw, (uint32_t)n);
        if (rc < 0)
            return rc;
    }
    if (n > DYN_BITSET_MAX_CHUNKED_WORDS && (b->nwords < n || !b->words[n - 1]))
        return -1;
    return 0;
}
