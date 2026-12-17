#include "textk-int.h"

#include <pthread.h>
#include <time.h>

#define BH_STACK 128u
#define BH_CACHE_SLOTS 2048u
#define BH_CACHE_KEY 24u
#define BH_CACHE_TOK 8u

typedef struct {
    uint32_t rank;
    uint32_t pos;
    uint32_t nid;
} bh_mg_t;

typedef struct {
    uint32_t id;
    int32_t prev;
    int32_t next;
    uint32_t len;
} bh_sym_t;

typedef struct {
    uint64_t model;
    uint32_t hash;
    uint8_t klen;
    uint8_t nt;
    uint8_t key[BH_CACHE_KEY];
    uint32_t ids[BH_CACHE_TOK];
    uint8_t lens[BH_CACHE_TOK];
} bh_slot_t;

struct dyn_tk_hbpe {
    uint64_t uid;
    uint32_t ntok;
    uint8_t* blob;
    uint32_t* off;
    uint32_t* len;
    uint32_t* id;
    uint32_t* tslots;
    uint32_t tmask;
    uint64_t seed;
    uint32_t* by_id;
    uint32_t* ma;
    uint32_t* mb;
    uint32_t* mn;
    uint32_t* mslots;
    uint32_t mmask;
    size_t mcap;
    size_t nm;
    uint8_t* prefix;
    size_t plen;
    uint8_t* suffix;
    size_t slen;
    uint32_t unk_id;
    int has_unk;
    int unk_missing;
    int fuse_unk;
    int byte_fallback;
    int ignore_merges;
    uint32_t byte_id[256];
};

static _Atomic uint64_t bh_uid_counter = 1;
static _Thread_local bh_slot_t* bh_cache;
static pthread_key_t bh_key;
static pthread_once_t bh_once = PTHREAD_ONCE_INIT;

static void bh_cache_free(void* p)
{
    dyn_tk_free(p);
}

static void bh_key_make(void)
{
    pthread_key_create(&bh_key, bh_cache_free);
}

static bh_slot_t* bh_cache_get(void)
{
    if (!bh_cache) {
        bh_slot_t* c;
        pthread_once(&bh_once, bh_key_make);
        c = dyn_tk_malloc(BH_CACHE_SLOTS * sizeof *c);
        if (c) {
            memset(c, 0, BH_CACHE_SLOTS * sizeof *c);
            if (pthread_setspecific(bh_key, c) != 0) {
                dyn_tk_free(c);
                return NULL;
            }
            bh_cache = c;
        }
    }
    return bh_cache;
}

static uint32_t bh_pair_hash(uint32_t a, uint32_t b)
{
    uint64_t k = ((uint64_t)a << 32) | b;
    k *= 0x9E3779B97F4A7C15ull;
    return (uint32_t)(k >> 32);
}

void dyn_tk_hbpe_free(dyn_tk_hbpe_t* b)
{
    if (!b)
        return;
    dyn_tk_free(b->blob);
    dyn_tk_free(b->off);
    dyn_tk_free(b->len);
    dyn_tk_free(b->id);
    dyn_tk_free(b->tslots);
    dyn_tk_free(b->by_id);
    dyn_tk_free(b->ma);
    dyn_tk_free(b->mb);
    dyn_tk_free(b->mn);
    dyn_tk_free(b->mslots);
    dyn_tk_free(b->prefix);
    dyn_tk_free(b->suffix);
    dyn_tk_free(b);
}

static int bh_find(const dyn_tk_hbpe_t* b, const uint8_t* s, size_t n, uint32_t* slot)
{
    uint32_t h = (uint32_t)tk_hash(b->seed, s, n) & b->tmask;
    for (;;) {
        uint32_t e = b->tslots[h];
        if (!e)
            return 0;
        if (b->len[e - 1] == n && (n == 0 || memcmp(b->blob + b->off[e - 1], s, n) == 0)) {
            *slot = e - 1;
            return 1;
        }
        h = (h + 1) & b->tmask;
    }
}

static int bh_find2(const dyn_tk_hbpe_t* b, const uint8_t* s1, size_t n1, const uint8_t* s2, size_t n2, uint32_t* slot)
{
    uint8_t stk[256], *buf = stk;
    int r;
    if (n1 + n2 > sizeof stk) {
        buf = dyn_tk_malloc(n1 + n2);
        if (!buf)
            return -1;
    }
    memcpy(buf, s1, n1);
    memcpy(buf + n1, s2, n2);
    r = bh_find(b, buf, n1 + n2, slot);
    if (buf != stk)
        dyn_tk_free(buf);
    return r;
}

static void bh_sort_by_id(uint32_t* a, size_t n, const uint32_t* id, uint32_t* tmp)
{
    size_t w, i;
    for (w = 1; w < n; w *= 2) {
        for (i = 0; i < n; i += 2 * w) {
            size_t lo = i, mid = i + w < n ? i + w : n, hi = i + 2 * w < n ? i + 2 * w : n, l = lo, r = mid, o = lo;
            while (l < mid && r < hi) {
                if (id[a[r]] < id[a[l]])
                    tmp[o++] = a[r++];
                else
                    tmp[o++] = a[l++];
            }
            while (l < mid)
                tmp[o++] = a[l++];
            while (r < hi)
                tmp[o++] = a[r++];
        }
        memcpy(a, tmp, n * sizeof *a);
    }
}

dyn_tk_hbpe_t* dyn_tk_hbpe_adopt(uint8_t* blob, uint32_t* off, uint32_t* len, uint32_t* id, size_t n, size_t nmerges, const dyn_tk_hbpe_cfg_t* cfg, int* err)
{
    dyn_tk_hbpe_t* b = dyn_tk_malloc(sizeof *b);
    size_t i, cap;
    uint32_t* tmp = NULL;
    int rc = DYN_TK_E_NOMEM;
    if (!b) {
        dyn_tk_free(blob);
        dyn_tk_free(off);
        dyn_tk_free(len);
        dyn_tk_free(id);
        goto out;
    }
    memset(b, 0, sizeof *b);
    b->blob = blob;
    b->off = off;
    b->len = len;
    b->id = id;
    if (n >= TK_NONE / 4 || nmerges >= TK_NONE / 4) {
        rc = DYN_TK_E_LIMIT;
        goto fail;
    }
    b->uid = atomic_fetch_add(&bh_uid_counter, 1);
    b->ntok = (uint32_t)n;
    b->seed = ((uint64_t)(uintptr_t)b * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)time(NULL) << 20) ^ (uint64_t)clock();
    cap = 16;
    while (cap < 2 * n + 2)
        cap *= 2;
    b->tslots = dyn_tk_malloc(cap * 4);
    b->by_id = dyn_tk_malloc((n + 1) * 4);
    tmp = dyn_tk_malloc((n + 1) * 4);
    if (!b->tslots || !b->by_id || !tmp)
        goto fail;
    memset(b->tslots, 0, cap * 4);
    b->tmask = (uint32_t)cap - 1;
    for (i = 0; i < n; i++) {
        uint32_t h;
        if (b->len[i] > DYN_TK_MAX_TOKEN_LEN * 4u) {
            rc = DYN_TK_E_LIMIT;
            goto fail;
        }
        h = (uint32_t)tk_hash(b->seed, b->blob + b->off[i], b->len[i]) & b->tmask;
        for (;;) {
            uint32_t e = b->tslots[h];
            if (!e) {
                b->tslots[h] = (uint32_t)i + 1;
                break;
            }
            if (b->len[e - 1] == b->len[i] && memcmp(b->blob + b->off[e - 1], b->blob + b->off[i], b->len[i]) == 0) {
                b->tslots[h] = (uint32_t)i + 1;
                break;
            }
            h = (h + 1) & b->tmask;
        }
        b->by_id[i] = (uint32_t)i;
    }
    bh_sort_by_id(b->by_id, n, b->id, tmp);
    dyn_tk_free(tmp);
    tmp = NULL;
    b->mcap = nmerges;
    b->ma = dyn_tk_malloc((nmerges + 1) * 4);
    b->mb = dyn_tk_malloc((nmerges + 1) * 4);
    b->mn = dyn_tk_malloc((nmerges + 1) * 4);
    cap = 16;
    while (cap < 2 * nmerges + 2)
        cap *= 2;
    b->mslots = dyn_tk_malloc(cap * 4);
    if (!b->ma || !b->mb || !b->mn || !b->mslots)
        goto fail;
    memset(b->mslots, 0, cap * 4);
    b->mmask = (uint32_t)cap - 1;
    b->prefix = dyn_tk_malloc(cfg->plen + 1);
    b->suffix = dyn_tk_malloc(cfg->slen + 1);
    if (!b->prefix || !b->suffix)
        goto fail;
    memcpy(b->prefix, cfg->prefix, cfg->plen);
    memcpy(b->suffix, cfg->suffix, cfg->slen);
    b->plen = cfg->plen;
    b->slen = cfg->slen;
    b->fuse_unk = cfg->fuse_unk;
    b->byte_fallback = cfg->byte_fallback;
    b->ignore_merges = cfg->ignore_merges;
    if (cfg->has_unk) {
        uint32_t s;
        if (bh_find(b, cfg->unk, cfg->ulen, &s)) {
            b->has_unk = 1;
            b->unk_id = b->id[s];
        } else {
            b->unk_missing = 1;
        }
    }
    memset(b->byte_id, 0xFF, sizeof b->byte_id);
    if (b->byte_fallback) {
        static const char HEX[] = "0123456789ABCDEF";
        for (i = 0; i < 256; i++) {
            uint8_t code[6] = { '<', '0', 'x', (uint8_t)HEX[i >> 4], (uint8_t)HEX[i & 15], '>' };
            uint32_t s;
            if (bh_find(b, code, 6, &s))
                b->byte_id[i] = b->id[s];
        }
    }
    if (err)
        *err = 0;
    return b;
fail:
    dyn_tk_free(tmp);
    dyn_tk_hbpe_free(b);
out:
    if (err)
        *err = rc;
    return NULL;
}

int dyn_tk_hbpe_add_merge(dyn_tk_hbpe_t* b, const uint8_t* a, size_t an, const uint8_t* c, size_t cn)
{
    uint32_t sa, sb, sn, ia, ib, in, h;
    int r;
    if (b->nm >= b->mcap)
        return DYN_TK_E_LIMIT;
    if (!bh_find(b, a, an, &sa) || !bh_find(b, c, cn, &sb))
        return DYN_TK_E_ID;
    if (cn < b->plen || (b->plen && memcmp(c, b->prefix, b->plen) != 0))
        return DYN_TK_E_FORMAT;
    r = bh_find2(b, a, an, c + b->plen, cn - b->plen, &sn);
    if (r < 0)
        return DYN_TK_E_NOMEM;
    if (!r)
        return DYN_TK_E_ID;
    ia = b->id[sa];
    ib = b->id[sb];
    in = b->id[sn];
    b->ma[b->nm] = ia;
    b->mb[b->nm] = ib;
    b->mn[b->nm] = in;
    h = bh_pair_hash(ia, ib) & b->mmask;
    for (;;) {
        uint32_t e = b->mslots[h];
        if (!e || (b->ma[e - 1] == ia && b->mb[e - 1] == ib)) {
            b->mslots[h] = (uint32_t)b->nm + 1;
            break;
        }
        h = (h + 1) & b->mmask;
    }
    b->nm++;
    return 0;
}

static inline int bh_merge_get(const dyn_tk_hbpe_t* b, uint32_t x, uint32_t y, uint32_t* rank, uint32_t* nid)
{
    uint32_t h = bh_pair_hash(x, y) & b->mmask;
    for (;;) {
        uint32_t e = b->mslots[h];
        if (!e)
            return 0;
        if (b->ma[e - 1] == x && b->mb[e - 1] == y) {
            *rank = e - 1;
            *nid = b->mn[e - 1];
            return 1;
        }
        h = (h + 1) & b->mmask;
    }
}

static void bh_heap_push(bh_mg_t* h, size_t* n, bh_mg_t v)
{
    size_t i = (*n)++;
    while (i > 0) {
        size_t p = (i - 1) / 2;
        if (h[p].rank < v.rank || (h[p].rank == v.rank && h[p].pos <= v.pos))
            break;
        h[i] = h[p];
        i = p;
    }
    h[i] = v;
}

static bh_mg_t bh_heap_pop(bh_mg_t* h, size_t* n)
{
    bh_mg_t top = h[0], v = h[--(*n)];
    size_t i = 0;
    for (;;) {
        size_t c = 2 * i + 1;
        if (c >= *n)
            break;
        if (c + 1 < *n && (h[c + 1].rank < h[c].rank || (h[c + 1].rank == h[c].rank && h[c + 1].pos < h[c].pos)))
            c++;
        if (v.rank < h[c].rank || (v.rank == h[c].rank && v.pos <= h[c].pos))
            break;
        h[i] = h[c];
        i = c;
    }
    if (*n)
        h[i] = v;
    return top;
}

static size_t bh_symbols(const dyn_tk_hbpe_t* b, const uint8_t* w, size_t n, bh_sym_t* sy, int* unk_err)
{
    size_t i = 0, ns = 0, unk_len = 0;
    int in_unk = 0;
    *unk_err = 0;
    while (i < n) {
        size_t at = i, ci = i, bl;
        uint32_t slot;
        uint8_t stk[256], *tok = stk;
        size_t tl;
        int first = at == 0, found, heap = 0;
        dyn_tk_utf8_next(w, n, &ci);
        bl = ci - at;
        i = ci;
        tl = bl + (first ? 0 : b->plen) + (i == n ? b->slen : 0);
        if (tl > sizeof stk) {
            tok = dyn_tk_malloc(tl);
            heap = 1;
            if (!tok) {
                *unk_err = DYN_TK_E_NOMEM;
                return 0;
            }
        }
        {
            size_t o = 0;
            if (!first) {
                memcpy(tok, b->prefix, b->plen);
                o = b->plen;
            }
            memcpy(tok + o, w + at, bl);
            o += bl;
            if (i == n)
                memcpy(tok + o, b->suffix, b->slen);
        }
        found = bh_find(b, tok, tl, &slot);
        if (found) {
            if (in_unk) {
                sy[ns].id = b->unk_id;
                sy[ns].len = (uint32_t)unk_len;
                ns++;
                in_unk = 0;
            }
            sy[ns].id = b->id[slot];
            sy[ns].len = (uint32_t)bl;
            ns++;
        } else {
            int done = 0;
            if (b->byte_fallback) {
                size_t k;
                int all = 1;
                for (k = 0; k < tl; k++)
                    if (b->byte_id[tok[k]] == TK_NONE)
                        all = 0;
                if (all) {
                    for (k = 0; k < tl; k++) {
                        sy[ns].id = b->byte_id[tok[k]];
                        sy[ns].len = 1;
                        ns++;
                    }
                    done = 1;
                }
            }
            if (!done && (b->has_unk || b->unk_missing)) {
                if (b->unk_missing) {
                    *unk_err = DYN_TK_E_UNK;
                    if (heap)
                        dyn_tk_free(tok);
                    return 0;
                }
                if (in_unk && b->fuse_unk) {
                    unk_len += bl;
                } else {
                    if (in_unk) {
                        sy[ns].id = b->unk_id;
                        sy[ns].len = (uint32_t)unk_len;
                        ns++;
                    }
                    in_unk = 1;
                    unk_len = bl;
                }
            }
        }
        if (heap)
            dyn_tk_free(tok);
    }
    if (in_unk) {
        sy[ns].id = b->unk_id;
        sy[ns].len = (uint32_t)unk_len;
        ns++;
    }
    return ns;
}

static size_t bh_nsym_bound(const dyn_tk_hbpe_t* b, size_t n)
{
    return n * (b->byte_fallback ? 4 + b->plen + b->slen : 1) + 2;
}

static void bh_merge_all(const dyn_tk_hbpe_t* b, bh_sym_t* sy, size_t ns, bh_mg_t* hp)
{
    size_t i, hn = 0;
    uint32_t rank, nid;
    for (i = 0; i < ns; i++) {
        sy[i].prev = (int32_t)i - 1;
        sy[i].next = i + 1 < ns ? (int32_t)i + 1 : -1;
    }
    for (i = 0; i + 1 < ns; i++)
        if (bh_merge_get(b, sy[i].id, sy[i + 1].id, &rank, &nid)) {
            bh_mg_t m;
            m.rank = rank;
            m.pos = (uint32_t)i;
            m.nid = nid;
            bh_heap_push(hp, &hn, m);
        }
    while (hn) {
        bh_mg_t top = bh_heap_pop(hp, &hn);
        bh_sym_t *cur, *right;
        uint32_t r2, n2;
        int32_t np;
        if (sy[top.pos].len == 0 || sy[top.pos].next == -1)
            continue;
        np = sy[top.pos].next;
        right = &sy[np];
        if (!bh_merge_get(b, sy[top.pos].id, right->id, &r2, &n2) || n2 != top.nid)
            continue;
        cur = &sy[top.pos];
        cur->id = top.nid;
        cur->len += right->len;
        cur->next = right->next;
        right->len = 0;
        if (right->next > -1 && (size_t)right->next < ns)
            sy[right->next].prev = (int32_t)top.pos;
        if (cur->prev >= 0 && bh_merge_get(b, sy[cur->prev].id, cur->id, &r2, &n2)) {
            bh_mg_t m;
            m.rank = r2;
            m.pos = (uint32_t)cur->prev;
            m.nid = n2;
            bh_heap_push(hp, &hn, m);
        }
        if (cur->next >= 0 && (size_t)cur->next < ns && bh_merge_get(b, cur->id, sy[cur->next].id, &r2, &n2)) {
            bh_mg_t m;
            m.rank = r2;
            m.pos = top.pos;
            m.nid = n2;
            bh_heap_push(hp, &hn, m);
        }
    }
}

int dyn_tk_hbpe_word(const dyn_tk_hbpe_t* b, const uint8_t* w, size_t n, size_t base, dyn_tk_ebuf_t* out)
{
    bh_sym_t ssym[BH_STACK];
    bh_mg_t shp[2 * BH_STACK];
    bh_sym_t* sy = ssym;
    bh_mg_t* hp = shp;
    size_t ns, bound, i, pos = 0;
    uint32_t slot, hash = 0;
    bh_slot_t* cs = NULL;
    int rc = 0, unk_err = 0;
    if (n == 0)
        return 0;
    if (b->ignore_merges && bh_find(b, w, n, &slot))
        return dyn_tk_ebuf_push(out, b->id[slot], base, base + n);
    if (n <= BH_CACHE_KEY) {
        bh_slot_t* bc = bh_cache_get();
        if (bc) {
            hash = (uint32_t)tk_hash(b->seed, w, n);
            cs = &bc[hash & (BH_CACHE_SLOTS - 1)];
            if (cs->model == b->uid && cs->hash == hash && cs->klen == n && memcmp(cs->key, w, n) == 0) {
                for (i = 0; i < cs->nt; i++) {
                    if ((rc = dyn_tk_ebuf_push(out, cs->ids[i], base + pos, base + pos + cs->lens[i])) != 0)
                        return rc;
                    pos += cs->lens[i];
                }
                return 0;
            }
        }
    }
    bound = bh_nsym_bound(b, n);
    if (bound > BH_STACK) {
        if (bound > SIZE_MAX / (2 * sizeof *hp))
            return DYN_TK_E_LIMIT;
        sy = dyn_tk_malloc(bound * sizeof *sy);
        hp = dyn_tk_malloc(2 * bound * sizeof *hp);
        if (!sy || !hp) {
            dyn_tk_free(sy);
            dyn_tk_free(hp);
            return DYN_TK_E_NOMEM;
        }
    }
    ns = bh_symbols(b, w, n, sy, &unk_err);
    if (unk_err) {
        rc = unk_err;
        goto done;
    }
    bh_merge_all(b, sy, ns, hp);
    {
        size_t m0 = out->n, cnt = 0;
        for (i = 0; i < ns; i++) {
            if (sy[i].len == 0)
                continue;
            if ((rc = dyn_tk_ebuf_push(out, sy[i].id, base + (pos < n ? pos : n - 1), base + (pos + sy[i].len < n ? pos + sy[i].len : n))) != 0)
                goto done;
            pos += sy[i].len;
            cnt++;
        }
        if (cs && cnt <= BH_CACHE_TOK && pos == n) {
            size_t k = 0;
            cs->model = b->uid;
            cs->hash = hash;
            cs->klen = (uint8_t)n;
            memcpy(cs->key, w, n);
            for (i = 0; i < ns; i++)
                if (sy[i].len) {
                    cs->ids[k] = sy[i].id;
                    cs->lens[k] = (uint8_t)sy[i].len;
                    k++;
                }
            cs->nt = (uint8_t)k;
        }
        (void)m0;
    }
done:
    if (sy != ssym) {
        dyn_tk_free(sy);
        dyn_tk_free(hp);
    }
    return rc;
}

int dyn_tk_hbpe_token(const dyn_tk_hbpe_t* b, uint32_t id, const uint8_t** p, size_t* n)
{
    size_t lo = 0, hi = b->ntok;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (b->id[b->by_id[mid]] < id)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo >= b->ntok || b->id[b->by_id[lo]] != id)
        return DYN_TK_E_ID;
    while (lo + 1 < b->ntok && b->id[b->by_id[lo + 1]] == id)
        lo++;
    *p = b->blob + b->off[b->by_id[lo]];
    *n = b->len[b->by_id[lo]];
    return 0;
}

int dyn_tk_hbpe_lookup(const dyn_tk_hbpe_t* b, const uint8_t* s, size_t n, uint32_t* id)
{
    uint32_t slot;
    if (!bh_find(b, s, n, &slot))
        return DYN_TK_E_ID;
    *id = b->id[slot];
    return 0;
}

size_t dyn_tk_hbpe_bytes(const dyn_tk_hbpe_t* b)
{
    size_t cap = (size_t)b->tmask + 1, mcap = (size_t)b->mmask + 1;
    return (size_t)b->ntok * 16 + (b->ntok ? (size_t)b->off[b->ntok - 1] + b->len[b->ntok - 1] : 0) + cap * 4 + b->nm * 12 + mcap * 4;
}
