#include "../dyn-smppk.h"

#include <stdlib.h>
#include <string.h>

int smppk_split(const uint8_t* u, size_t n, int kind, size_t first_cap, size_t part_cap, uint32_t* off, uint32_t* len, size_t max_parts, size_t* nparts)
{
    size_t pos = 0, k = 0, floor_cap = kind == SMPPK_U_UCS2 ? 4 : kind == SMPPK_U_GSM7 ? 2 : 1;
    *nparts = 0;
    if (first_cap < floor_cap || part_cap < floor_cap || max_parts == 0 || n > 0xFFFFFFFFu || (kind == SMPPK_U_UCS2 && (n & 1)))
        return SMPPK_EARG;
    if (n <= first_cap) {
        off[0] = 0;
        len[0] = (uint32_t)n;
        *nparts = 1;
        return SMPPK_OK;
    }
    while (pos < n) {
        size_t end = pos + part_cap < n ? pos + part_cap : n;
        if (end < n) {
            if (kind == SMPPK_U_GSM7) {
                size_t i = pos;
                while (i < end) {
                    size_t step = u[i] == 0x1B && i + 1 < n ? 2 : 1;
                    if (i + step > end)
                        break;
                    i += step;
                }
                end = i;
            } else if (kind == SMPPK_U_UCS2) {
                end = pos + ((end - pos) & ~(size_t)1);
                if (end - pos >= 2 && (u[end - 2] & 0xFCu) == 0xD8)
                    end -= 2;
            }
        }
        if (end <= pos || k >= max_parts)
            return SMPPK_EARG;
        off[k] = (uint32_t)pos;
        len[k] = (uint32_t)(end - pos);
        k++;
        pos = end;
    }
    *nparts = k;
    return SMPPK_OK;
}

size_t smppk_udh_concat(uint8_t out[7], uint16_t ref, unsigned total, unsigned seq, int wide)
{
    if (!wide) {
        out[0] = 5;
        out[1] = 0;
        out[2] = 3;
        out[3] = (uint8_t)ref;
        out[4] = (uint8_t)total;
        out[5] = (uint8_t)seq;
        return 6;
    }
    out[0] = 6;
    out[1] = 8;
    out[2] = 4;
    out[3] = (uint8_t)(ref >> 8);
    out[4] = (uint8_t)ref;
    out[5] = (uint8_t)total;
    out[6] = (uint8_t)seq;
    return 7;
}

int smppk_udh_parse(const uint8_t* ud, size_t n, size_t* udh_len, smppk_concat_t* c)
{
    size_t end, pos = 1;
    memset(c, 0, sizeof *c);
    *udh_len = 0;
    if (n < 1 || (size_t)ud[0] + 1 > n)
        return SMPPK_EBAD;
    end = (size_t)ud[0] + 1;
    while (pos < end) {
        size_t l;
        const uint8_t* d;
        if (pos + 2 > end)
            return SMPPK_EBAD;
        l = ud[pos + 1];
        d = ud + pos + 2;
        if (pos + 2 + l > end)
            return SMPPK_EBAD;
        if (!c->found && ((ud[pos] == 0 && l == 3) || (ud[pos] == 8 && l == 4))) {
            int wide = ud[pos] == 8;
            unsigned total = d[wide ? 2 : 1], seq = d[wide ? 3 : 2];
            if (total >= 1 && seq >= 1 && seq <= total) {
                c->ref = wide ? (uint16_t)((unsigned)d[0] << 8 | d[1]) : d[0];
                c->total = (uint8_t)total;
                c->seq = (uint8_t)seq;
                c->found = 1;
            }
        }
        pos += 2 + l;
    }
    *udh_len = end;
    return SMPPK_OK;
}

typedef struct {
    uint8_t* d;
    uint32_t n;
    uint8_t got;
} part_t;

#define NIL 0xFFFFFFFFu
#define SLOT_MAX 0x7FFFFFFFu
#define ENT(r, i) ((r)->chunk[(size_t)(i) >> 8][(size_t)(i) & 255])

typedef struct {
    uint32_t prev, next, chain, hash;
    uint8_t* key;
    size_t keyn;
    unsigned ref, total, have;
    uint64_t t0;
    part_t* parts;
    uint8_t* meta;
    size_t metan, bytes;
} entry_t;

struct smppk_reasm {
    entry_t** chunk;
    uint32_t* bucket;
    uint32_t head, tail, freelist;
    size_t used, nchunk, cchunk, n, nbucket, max_msgs, max_bytes, bytes;
    uint64_t timeout, evicted, dups, expired;
};

smppk_reasm_t* smppk_reasm_new(size_t max_msgs, size_t max_bytes, uint64_t timeout_ms)
{
    smppk_reasm_t* r = (smppk_reasm_t*)calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->head = r->tail = r->freelist = NIL;
    r->max_msgs = max_msgs ? (max_msgs < SLOT_MAX ? max_msgs : SLOT_MAX) : 1;
    r->max_bytes = max_bytes;
    r->timeout = timeout_ms;
    return r;
}

static uint32_t hash_of(const uint8_t* k, size_t n, unsigned ref)
{
    uint32_t h = (2166136261u ^ ref) * 16777619u;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ k[i]) * 16777619u;
    return h ^ (h >> 15);
}

static uint32_t find(const smppk_reasm_t* r, uint32_t h, const uint8_t* key, size_t keyn, unsigned ref)
{
    uint32_t i;
    if (!r->nbucket)
        return NIL;
    for (i = r->bucket[h & (r->nbucket - 1)]; i != NIL; i = ENT(r, i).chain) {
        const entry_t* e = &ENT(r, i);
        if (e->hash == h && e->ref == ref && e->keyn == keyn && (keyn == 0 || !memcmp(e->key, key, keyn)))
            return i;
    }
    return NIL;
}

static int grow_buckets(smppk_reasm_t* r)
{
    size_t nb = r->nbucket ? r->nbucket * 2 : 16, k;
    uint32_t* b;
    uint32_t i;
    if (nb > SLOT_MAX)
        return 0;
    b = (uint32_t*)malloc(nb * sizeof *b);
    if (!b)
        return 0;
    for (k = 0; k < nb; k++)
        b[k] = NIL;
    for (i = r->head; i != NIL; i = ENT(r, i).next) {
        k = ENT(r, i).hash & (nb - 1);
        ENT(r, i).chain = b[k];
        b[k] = i;
    }
    free(r->bucket);
    r->bucket = b;
    r->nbucket = nb;
    return 1;
}

static uint32_t slot_take(smppk_reasm_t* r)
{
    uint32_t i;
    if (r->freelist != NIL) {
        i = r->freelist;
        r->freelist = ENT(r, i).next;
        return i;
    }
    if ((r->used >> 8) == r->nchunk) {
        entry_t* c;
        if (r->nchunk == r->cchunk) {
            size_t nc = r->cchunk ? r->cchunk * 2 : 8;
            entry_t** np = (entry_t**)realloc(r->chunk, nc * sizeof *np);
            if (!np)
                return NIL;
            r->chunk = np;
            r->cchunk = nc;
        }
        if (r->nchunk >= (SLOT_MAX >> 8))
            return NIL;
        c = (entry_t*)malloc(sizeof(entry_t) * 256);
        if (!c)
            return NIL;
        r->chunk[r->nchunk++] = c;
    }
    return (uint32_t)r->used++;
}

static void entry_drop(smppk_reasm_t* r, uint32_t i)
{
    entry_t* e = &ENT(r, i);
    uint32_t* pp = &r->bucket[e->hash & (r->nbucket - 1)];
    unsigned k;
    while (*pp != i)
        pp = &ENT(r, *pp).chain;
    *pp = e->chain;
    if (e->prev != NIL)
        ENT(r, e->prev).next = e->next;
    else
        r->head = e->next;
    if (e->next != NIL)
        ENT(r, e->next).prev = e->prev;
    else
        r->tail = e->prev;
    r->n--;
    r->bytes -= e->bytes;
    for (k = 0; k < e->total; k++)
        free(e->parts[k].d);
    free(e->parts);
    free(e->key);
    free(e->meta);
    e->next = r->freelist;
    r->freelist = i;
}

void smppk_reasm_free(smppk_reasm_t* r)
{
    if (!r)
        return;
    while (r->head != NIL)
        entry_drop(r, r->head);
    while (r->nchunk)
        free(r->chunk[--r->nchunk]);
    free(r->chunk);
    free(r->bucket);
    free(r);
}

static int entry_take(smppk_reasm_t* r, uint32_t i, smppk_asm_t* out)
{
    const entry_t* e = &ENT(r, i);
    unsigned k;
    dyn_sb_init(&out->data);
    dyn_sb_init(&out->meta);
    out->have = e->have;
    out->total = e->total;
    for (k = 0; k < e->total; k++)
        if (e->parts[k].got)
            dyn_sb_put(&out->data, (const char*)e->parts[k].d, e->parts[k].n);
    dyn_sb_put(&out->meta, (const char*)e->meta, e->metan);
    if (out->data.oom || out->meta.oom) {
        dyn_sb_free(&out->data);
        dyn_sb_free(&out->meta);
        return SMPPK_ENOMEM;
    }
    entry_drop(r, i);
    return 1;
}

int smppk_reasm_add(smppk_reasm_t* r, uint64_t now, const uint8_t* key, size_t keyn, unsigned ref, unsigned total, unsigned seq, const uint8_t* data, size_t n, const uint8_t* meta, size_t metan, smppk_asm_t* out)
{
    uint32_t found, idx;
    uint32_t h;
    uint8_t* copy;
    entry_t* e;
    if (total < 1 || total > 255 || seq < 1 || seq > total || n > 0xFFFFFFFFu)
        return SMPPK_EARG;
    if (r->max_bytes && n > r->max_bytes)
        return SMPPK_ELONG;
    h = hash_of(key, keyn, ref);
    found = find(r, h, key, keyn, ref);
    if (found != NIL && ENT(r, found).total != total) {
        entry_drop(r, found);
        r->evicted++;
        found = NIL;
    }
    if (found != NIL && ENT(r, found).parts[seq - 1].got) {
        r->dups++;
        return 0;
    }
    for (;;) {
        // the first PDU of a message is kept with it, so it counts against max_bytes too
        size_t add = n + (found == NIL ? metan : 0);
        int over;
        uint32_t v;
        if (r->max_bytes && add > r->max_bytes)
            return SMPPK_ELONG;
        over = (found == NIL && r->n >= r->max_msgs) || (r->max_bytes && r->bytes + add > r->max_bytes);
        if (!over || r->head == NIL)
            break;
        v = r->head == found ? ENT(r, r->head).next : r->head;
        if (v == NIL) {
            entry_drop(r, found);
            r->evicted++;
            found = NIL;
            continue;
        }
        entry_drop(r, v);
        r->evicted++;
    }
    copy = (uint8_t*)malloc(n ? n : 1);
    if (!copy)
        return SMPPK_ENOMEM;
    if (n)
        memcpy(copy, data, n);
    if (found == NIL) {
        uint8_t *nkey, *nmeta;
        part_t* nparts;
        size_t k;
        nkey = (uint8_t*)malloc(keyn ? keyn : 1);
        nmeta = (uint8_t*)malloc(metan ? metan : 1);
        nparts = (part_t*)calloc(total, sizeof(part_t));
        idx = NIL;
        if (nkey && nmeta && nparts && (r->n < r->nbucket || grow_buckets(r)))
            idx = slot_take(r);
        if (idx == NIL) {
            free(nkey);
            free(nmeta);
            free(nparts);
            free(copy);
            return SMPPK_ENOMEM;
        }
        if (keyn)
            memcpy(nkey, key, keyn);
        if (metan)
            memcpy(nmeta, meta, metan);
        e = &ENT(r, idx);
        memset(e, 0, sizeof *e);
        e->key = nkey;
        e->meta = nmeta;
        e->parts = nparts;
        e->keyn = keyn;
        e->metan = metan;
        e->ref = ref;
        e->total = total;
        e->t0 = now;
        e->hash = h;
        k = h & (r->nbucket - 1);
        e->chain = r->bucket[k];
        r->bucket[k] = idx;
        e->prev = r->tail;
        e->next = NIL;
        if (r->tail != NIL)
            ENT(r, r->tail).next = idx;
        else
            r->head = idx;
        r->tail = idx;
        e->bytes = metan;
        r->bytes += metan;
        r->n++;
        found = idx;
    }
    e = &ENT(r, found);
    e->parts[seq - 1].d = copy;
    e->parts[seq - 1].n = (uint32_t)n;
    e->parts[seq - 1].got = 1;
    e->have++;
    e->bytes += n;
    r->bytes += n;
    if (e->have == e->total)
        return entry_take(r, found, out);
    return 0;
}

int smppk_reasm_expire(smppk_reasm_t* r, uint64_t now, smppk_asm_t* out)
{
    int rc;
    if (r->head == NIL || now < ENT(r, r->head).t0 || now - ENT(r, r->head).t0 < r->timeout)
        return 0;
    rc = entry_take(r, r->head, out);
    if (rc == 1)
        r->expired++;
    return rc;
}

size_t smppk_reasm_count(const smppk_reasm_t* r)
{
    return r->n;
}

size_t smppk_reasm_bytes(const smppk_reasm_t* r)
{
    return r->bytes;
}

void smppk_reasm_stats(const smppk_reasm_t* r, uint64_t* evicted, uint64_t* dups, uint64_t* expired)
{
    *evicted = r->evicted;
    *dups = r->dups;
    *expired = r->expired;
}
