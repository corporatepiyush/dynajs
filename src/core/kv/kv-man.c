#include "kv-int.h"
#include "kv-man.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define KV_META_FILE "meta.kv"
#define KV_META_SLOT_STRIDE 4096u
#define KV_META_ENDIAN_TAG 0x01020304u
#define KV_META_TAB_REC 40u
#define KV_META_VSLAB_REC 44u
#define KV_META_RTOMB_REC 12u
#define KV_META_STATE_MAX (128u << 20)

void kv_ver_init(kv_ver_t* v)
{
    memset(v, 0, sizeof *v);
    v->next_num = 1u;
}

static void kv_tab_release(kv_tab_t* t)
{
    kv_sst_close(t->t);
    free(t->key);
    t->t = NULL;
    t->key = NULL;
}

void kv_rtombs_free(kv_rtomb_t* r, uint32_t n)
{
    if (!r)
        return;
    for (uint32_t i = 0; i < n; i++)
        free(r[i].key);
    free(r);
}

void kv_ver_free(kv_ver_t* v)
{
    if (!v)
        return;
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < v->lvl[l].n; i++)
            kv_tab_release(&v->lvl[l].tab[i]);
        free(v->lvl[l].tab);
    }
    for (uint32_t i = 0; i < v->nvslabs; i++)
        kv_vslab_close(v->vslabs[i].vs);
    free(v->vslabs);
    kv_rtombs_free(v->rtombs, v->nrtombs);
    memset(v, 0, sizeof *v);
}

static int kv_list_reserve(kv_list_t* l, uint32_t need)
{
    uint32_t cap = l->cap ? l->cap : 8u;
    kv_tab_t* p;
    if (need <= l->cap)
        return KV_OK;
    while (cap < need) {
        if (cap > UINT32_MAX / 4u / sizeof *p)
            return KV_ENOMEM;
        cap *= 2u;
    }
    p = (kv_tab_t*)realloc(l->tab, (size_t)cap * sizeof *p);
    if (!p)
        return KV_ENOMEM;
    l->tab = p;
    l->cap = cap;
    return KV_OK;
}

int kv_ver_reserve_tab(kv_ver_t* v, uint32_t level, uint32_t add)
{
    if (!v || level >= KV_LEVELS)
        return KV_EINVAL;
    if (add > UINT32_MAX - v->lvl[level].n)
        return KV_ENOMEM;
    return kv_list_reserve(&v->lvl[level], v->lvl[level].n + add);
}

int kv_ver_reserve_vslabs(kv_ver_t* v, uint32_t add)
{
    uint32_t need, cap;
    kv_vslab_ent_t* p;
    if (!v)
        return KV_EINVAL;
    if (add > UINT32_MAX - v->nvslabs)
        return KV_ENOMEM;
    need = v->nvslabs + add;
    if (need <= v->cap_vslabs)
        return KV_OK;
    cap = v->cap_vslabs ? v->cap_vslabs : 8u;
    while (cap < need) {
        if (cap > UINT32_MAX / 4u / sizeof *p)
            return KV_ENOMEM;
        cap *= 2u;
    }
    p = (kv_vslab_ent_t*)realloc(v->vslabs, (size_t)cap * sizeof *p);
    if (!p)
        return KV_ENOMEM;
    v->vslabs = p;
    v->cap_vslabs = cap;
    return KV_OK;
}

uint32_t kv_ver_lower(const kv_list_t* l, const void* key, size_t klen)
{
    uint32_t lo = 0, hi = l->n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const kv_tab_t* t = &l->tab[mid];
        if (kv_cmp(t->key + t->lo, t->hi, key, klen) < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
}

kv_tab_t* kv_ver_find_tab(const kv_ver_t* v, uint64_t num)
{
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < v->lvl[l].n; i++) {
            if (v->lvl[l].tab[i].num == num)
                return &v->lvl[l].tab[i];
        }
    }
    return NULL;
}

int kv_ver_insert_tab(kv_ver_t* v, const kv_tab_t* t)
{
    kv_list_t* l;
    uint32_t at;
    int rc;
    if (!v || !t || t->level >= KV_LEVELS || !t->num || !t->entries || !t->bytes)
        return KV_ECORRUPT;
    if (kv_ver_find_tab(v, t->num))
        return KV_ECORRUPT;
    l = &v->lvl[t->level];
    if (t->level == 0) {
        at = l->n;
    } else {
        at = kv_ver_lower(l, t->key, t->lo);
        if (at < l->n && kv_cmp(t->key + t->lo, t->hi, l->tab[at].key, l->tab[at].lo) >= 0)
            return KV_ECORRUPT;
    }
    rc = kv_list_reserve(l, l->n + 1u);
    if (rc != KV_OK)
        return rc;
    if (at < l->n)
        memmove(l->tab + at + 1u, l->tab + at, (size_t)(l->n - at) * sizeof *l->tab);
    l->tab[at] = *t;
    l->n++;
    return KV_OK;
}

int kv_ver_remove_tab(kv_ver_t* v, uint64_t num, kv_tab_t* out_removed)
{
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        kv_list_t* list = &v->lvl[l];
        for (uint32_t i = 0; i < list->n; i++) {
            if (list->tab[i].num == num) {
                if (out_removed)
                    *out_removed = list->tab[i];
                else
                    kv_tab_release(&list->tab[i]);
                if (i + 1u < list->n)
                    memmove(list->tab + i, list->tab + i + 1u, (size_t)(list->n - i - 1u) * sizeof *list->tab);
                list->n--;
                return KV_OK;
            }
        }
    }
    return KV_NOTFOUND;
}

int kv_ver_add_vslab(kv_ver_t* v, const kv_vslab_ent_t* e)
{
    uint32_t lo = 0, hi = v->nvslabs;
    if (!v || !e || !e->num)
        return KV_ECORRUPT;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (v->vslabs[mid].num < e->num)
            lo = mid + 1u;
        else
            hi = mid;
    }
    if (lo < v->nvslabs && v->vslabs[lo].num == e->num)
        return KV_ECORRUPT;
    if (v->nvslabs == v->cap_vslabs) {
        uint32_t cap = v->cap_vslabs ? v->cap_vslabs * 2u : 8u;
        kv_vslab_ent_t* p = (kv_vslab_ent_t*)realloc(v->vslabs, (size_t)cap * sizeof *p);
        if (!p)
            return KV_ENOMEM;
        v->vslabs = p;
        v->cap_vslabs = cap;
    }
    if (lo < v->nvslabs)
        memmove(v->vslabs + lo + 1u, v->vslabs + lo, (size_t)(v->nvslabs - lo) * sizeof *v->vslabs);
    v->vslabs[lo] = *e;
    v->nvslabs++;
    return KV_OK;
}

kv_vslab_ent_t* kv_ver_find_vslab(const kv_ver_t* v, uint64_t num)
{
    uint32_t lo = 0, hi = v->nvslabs;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (v->vslabs[mid].num < num)
            lo = mid + 1u;
        else if (v->vslabs[mid].num > num)
            hi = mid;
        else
            return &v->vslabs[mid];
    }
    return NULL;
}

void kv_ver_remove_vslab(kv_ver_t* v, uint64_t num)
{
    uint32_t lo = 0, hi = v->nvslabs;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (v->vslabs[mid].num < num)
            lo = mid + 1u;
        else if (v->vslabs[mid].num > num)
            hi = mid;
        else {
            kv_vslab_close(v->vslabs[mid].vs);
            if (mid + 1u < v->nvslabs)
                memmove(v->vslabs + mid, v->vslabs + mid + 1u, (size_t)(v->nvslabs - mid - 1u) * sizeof *v->vslabs);
            v->nvslabs--;
            return;
        }
    }
}

int kv_ver_add_rtomb(kv_ver_t* v, const uint8_t* start, uint16_t slen, const uint8_t* end, uint16_t elen,
    uint64_t seq)
{
    uint8_t* k;
    if (kv_cmp(start, slen, end, elen) >= 0)
        return KV_OK;
    if (v->nrtombs == v->cap_rtombs) {
        uint32_t cap = v->cap_rtombs ? v->cap_rtombs * 2u : 8u;
        kv_rtomb_t* p = (kv_rtomb_t*)realloc(v->rtombs, (size_t)cap * sizeof *p);
        if (!p)
            return KV_ENOMEM;
        v->rtombs = p;
        v->cap_rtombs = cap;
    }
    k = (uint8_t*)malloc((size_t)slen + (size_t)elen + 1u);
    if (!k)
        return KV_ENOMEM;
    if (slen)
        memcpy(k, start, slen);
    if (elen)
        memcpy(k + slen, end, elen);
    k[slen + elen] = 0;
    v->rtombs[v->nrtombs].key = k;
    v->rtombs[v->nrtombs].slen = slen;
    v->rtombs[v->nrtombs].elen = elen;
    v->rtombs[v->nrtombs].seq = seq;
    v->nrtombs++;
    return KV_OK;
}

// Drop older range tombstones strictly subsumed by a newer range tombstone when both are <= min_snap
void kv_ver_coalesce_rtombs(kv_ver_t* v, uint64_t min_snap)
{
    uint32_t keep = 0;
    if (!v || v->nrtombs < 2u)
        return;
    for (uint32_t i = 0; i < v->nrtombs; i++) {
        const kv_rtomb_t* r = &v->rtombs[i];
        int subsumed = 0;
        if (r->seq <= min_snap) {
            for (uint32_t j = i + 1u; j < v->nrtombs; j++) {
                const kv_rtomb_t* newer = &v->rtombs[j];
                if (newer->seq <= min_snap && newer->seq >= r->seq &&
                    kv_cmp(newer->key, newer->slen, r->key, r->slen) <= 0 &&
                    kv_cmp(newer->key + newer->slen, newer->elen, r->key + r->slen, r->elen) >= 0) {
                    subsumed = 1;
                    break;
                }
            }
        }
        if (subsumed)
            free(r->key);
        else
            v->rtombs[keep++] = *r;
    }
    v->nrtombs = keep;
}

uint64_t kv_ver_rtomb_max_seq(const kv_rtomb_t* rtombs, uint32_t n, const void* key, size_t klen, uint64_t snap)
{
    uint64_t best = 0;
    for (uint32_t i = 0; i < n; i++) {
        const kv_rtomb_t* r = &rtombs[i];
        if (r->seq <= snap && r->seq > best && kv_cmp(key, klen, r->key, r->slen) >= 0 &&
            kv_cmp(key, klen, r->key + r->slen, r->elen) < 0)
            best = r->seq;
    }
    return best;
}

int kv_ver_clone_rtombs(const kv_ver_t* src, kv_rtomb_t** out, uint32_t* out_n)
{
    kv_rtomb_t* arr;
    *out = NULL;
    *out_n = 0;
    if (!src->nrtombs)
        return KV_OK;
    arr = (kv_rtomb_t*)calloc(src->nrtombs, sizeof *arr);
    if (!arr)
        return KV_ENOMEM;
    for (uint32_t i = 0; i < src->nrtombs; i++) {
        size_t tot = (size_t)src->rtombs[i].slen + (size_t)src->rtombs[i].elen;
        arr[i].key = (uint8_t*)malloc(tot + 1u);
        if (!arr[i].key) {
            kv_rtombs_free(arr, i);
            return KV_ENOMEM;
        }
        if (tot)
            memcpy(arr[i].key, src->rtombs[i].key, tot);
        arr[i].key[tot] = 0;
        arr[i].slen = src->rtombs[i].slen;
        arr[i].elen = src->rtombs[i].elen;
        arr[i].seq = src->rtombs[i].seq;
    }
    *out = arr;
    *out_n = src->nrtombs;
    return KV_OK;
}

static void kv_meta_hdr_encode(uint8_t raw[128], uint32_t slot, const kv_meta_hdr_t* h)
{
    memset(raw, 0, 128);
    memcpy(raw, KV_META_MAGIC, 8);
    dyn_st32le(raw + 8, h->format_version);
    dyn_st32le(raw + 12, KV_META_ENDIAN_TAG);
    dyn_st32le(raw + 16, h->partition_size);
    dyn_st32le(raw + 20, h->meta_part_size);
    dyn_st32le(raw + 24, h->flags);
    dyn_st32le(raw + 28, slot);
    dyn_st64le(raw + 32, h->clean_gen);
    dyn_st64le(raw + 40, h->last_seq);
    dyn_st64le(raw + 48, h->next_num);
    dyn_st32le(raw + 56, h->table_count);
    dyn_st32le(raw + 60, h->vslab_count);
    dyn_st32le(raw + 64, h->rtomb_count);
    dyn_st32le(raw + 68, h->state_blk_start);
    dyn_st32le(raw + 72, h->state_blk_count);
    dyn_st32le(raw + 76, h->state_bytes);
    dyn_st32le(raw + 80, h->state_crc32c);
    dyn_st32le(raw + 84, h->meta_blk_count);
    dyn_st32le(raw + 124, kv_sst_crc((uint64_t)slot * KV_META_SLOT_STRIDE, raw, 124u));
}

static int kv_meta_hdr_decode(const uint8_t raw[128], uint32_t expect_slot, uint64_t file_size, kv_meta_hdr_t* h)
{
    uint64_t need_bytes;
    if (memcmp(raw, KV_META_MAGIC, 8) != 0)
        return KV_ECORRUPT;
    if (dyn_ld32le(raw + 124) != kv_sst_crc((uint64_t)expect_slot * KV_META_SLOT_STRIDE, raw, 124u))
        return KV_ECORRUPT;
    for (size_t i = 88; i < 124; i++) {
        if (raw[i] != 0)
            return KV_ECORRUPT;
    }
    memset(h, 0, sizeof *h);
    memcpy(h->magic, raw, 8);
    h->format_version = dyn_ld32le(raw + 8);
    h->endian_tag = dyn_ld32le(raw + 12);
    h->partition_size = dyn_ld32le(raw + 16);
    h->meta_part_size = dyn_ld32le(raw + 20);
    h->flags = dyn_ld32le(raw + 24);
    h->active_slot = dyn_ld32le(raw + 28);
    h->clean_gen = dyn_ld64le(raw + 32);
    h->last_seq = dyn_ld64le(raw + 40);
    h->next_num = dyn_ld64le(raw + 48);
    h->table_count = dyn_ld32le(raw + 56);
    h->vslab_count = dyn_ld32le(raw + 60);
    h->rtomb_count = dyn_ld32le(raw + 64);
    h->state_blk_start = dyn_ld32le(raw + 68);
    h->state_blk_count = dyn_ld32le(raw + 72);
    h->state_bytes = dyn_ld32le(raw + 76);
    h->state_crc32c = dyn_ld32le(raw + 80);
    h->meta_blk_count = dyn_ld32le(raw + 84);
    h->header_crc32c = dyn_ld32le(raw + 124);
    if (h->format_version != KV_META_VERSION || h->endian_tag != KV_META_ENDIAN_TAG ||
        h->active_slot != expect_slot || (h->flags & ~KV_HDR_DIRTY) != 0 || h->clean_gen == 0 ||
        h->next_num == 0 || h->next_num > KV_NUM_MAX + 1u || h->last_seq > KV_NUM_MAX)
        return KV_ECORRUPT;
    if (!kv_env_is_pow2_u32(h->partition_size) || h->partition_size < KV_MIN_PART_SIZE ||
        h->partition_size > KV_MAX_PART_SIZE)
        return KV_ECORRUPT;
    if (!kv_env_is_pow2_u32(h->meta_part_size) || h->meta_part_size < KV_MIN_META_PART_SIZE ||
        h->meta_part_size > KV_MAX_META_PART_SIZE)
        return KV_ECORRUPT;
    if (h->state_blk_start < 1u || h->meta_blk_count < 1u || h->state_bytes > KV_META_STATE_MAX)
        return KV_ECORRUPT;
    if (h->state_bytes == 0) {
        if (h->state_blk_start != 1u || h->state_blk_count != 0u)
            return KV_ECORRUPT;
    } else {
        uint32_t need_blks = (uint32_t)(((uint64_t)h->state_bytes + h->meta_part_size - 1u) / h->meta_part_size);
        if (h->state_blk_count != need_blks || h->state_blk_start > UINT32_MAX - h->state_blk_count ||
            h->state_blk_start + h->state_blk_count > h->meta_blk_count)
            return KV_ECORRUPT;
    }
    need_bytes = (uint64_t)h->meta_blk_count * (uint64_t)h->meta_part_size;
    if (file_size < need_bytes)
        return KV_ECORRUPT;
    return KV_OK;
}

static int kv_meta_read_state(int fd, const kv_meta_hdr_t* h, uint8_t** out_buf)
{
    uint64_t off = (uint64_t)h->state_blk_start * (uint64_t)h->meta_part_size;
    uint8_t* buf = NULL;
    int rc;
    *out_buf = NULL;
    if (h->state_bytes == 0) {
        uint32_t empty_crc = kv_sst_crc(off, (const uint8_t*)"", 0);
        return h->state_crc32c == empty_crc ? KV_OK : KV_ECORRUPT;
    }
    buf = (uint8_t*)malloc(h->state_bytes);
    if (!buf)
        return KV_ENOMEM;
    rc = kv_env_pread_all(fd, buf, h->state_bytes, off);
    if (rc != KV_OK) {
        free(buf);
        return rc;
    }
    if (kv_sst_crc(off, buf, h->state_bytes) != h->state_crc32c) {
        free(buf);
        return KV_ECORRUPT;
    }
    *out_buf = buf;
    return KV_OK;
}

static int kv_meta_deserialize(const kv_meta_hdr_t* h, const uint8_t* buf, size_t len, kv_ver_t* ver)
{
    size_t at = 0;
    kv_ver_init(ver);
    ver->next_num = h->next_num;
    ver->seq = h->last_seq;
    for (uint32_t i = 0; i < h->table_count; i++) {
        kv_tab_t t;
        size_t ktot;
        int rc;
        if (len - at < KV_META_TAB_REC)
            goto corrupt;
        memset(&t, 0, sizeof t);
        t.num = dyn_ld64le(buf + at);
        t.entries = dyn_ld64le(buf + at + 8);
        t.bytes = dyn_ld64le(buf + at + 16);
        t.max_seq = dyn_ld64le(buf + at + 24);
        t.lo = dyn_ld16le(buf + at + 32);
        t.hi = dyn_ld16le(buf + at + 34);
        t.level = buf[at + 36];
        t.synced = buf[at + 37];
        if (t.synced > 1u || buf[at + 38] != 0 || buf[at + 39] != 0)
            goto corrupt;
        at += KV_META_TAB_REC;
        ktot = (size_t)t.lo + (size_t)t.hi;
        if (ktot > len - at || t.level >= KV_LEVELS || !t.num || t.num >= h->next_num || !t.entries || !t.bytes ||
            t.max_seq > h->last_seq || kv_cmp(buf + at, t.lo, buf + at + t.lo, t.hi) > 0)
            goto corrupt;
        t.key = (uint8_t*)malloc(ktot + 1u);
        if (!t.key) {
            kv_ver_free(ver);
            return KV_ENOMEM;
        }
        if (ktot)
            memcpy(t.key, buf + at, ktot);
        t.key[ktot] = 0;
        at += ktot;
        rc = kv_ver_insert_tab(ver, &t);
        if (rc != KV_OK) {
            free(t.key);
            kv_ver_free(ver);
            return rc;
        }
    }
    for (uint32_t i = 0; i < h->vslab_count; i++) {
        kv_vslab_ent_t e;
        int rc;
        if (len - at < KV_META_VSLAB_REC)
            goto corrupt;
        memset(&e, 0, sizeof e);
        e.num = dyn_ld64le(buf + at);
        e.file_bytes = dyn_ld64le(buf + at + 8);
        e.total_bytes = dyn_ld64le(buf + at + 16);
        e.live_bytes = dyn_ld64le(buf + at + 24);
        e.total_count = dyn_ld32le(buf + at + 32);
        e.live_count = dyn_ld32le(buf + at + 36);
        e.synced = buf[at + 40];
        e.gc_mark = buf[at + 41];
        if (e.synced > 1u || e.gc_mark > 1u || buf[at + 42] != 0 || buf[at + 43] != 0)
            goto corrupt;
        at += KV_META_VSLAB_REC;
        if (!e.num || e.num >= h->next_num || e.live_bytes > e.total_bytes || e.live_count > e.total_count)
            goto corrupt;
        rc = kv_ver_add_vslab(ver, &e);
        if (rc != KV_OK) {
            kv_ver_free(ver);
            return rc;
        }
    }
    for (uint32_t i = 0; i < h->rtomb_count; i++) {
        uint64_t seq;
        uint16_t slen, elen;
        size_t tot;
        int rc;
        if (len - at < KV_META_RTOMB_REC)
            goto corrupt;
        seq = dyn_ld64le(buf + at);
        slen = dyn_ld16le(buf + at + 8);
        elen = dyn_ld16le(buf + at + 10);
        at += KV_META_RTOMB_REC;
        tot = (size_t)slen + (size_t)elen;
        if (tot > len - at || seq > h->last_seq || kv_cmp(buf + at, slen, buf + at + slen, elen) >= 0)
            goto corrupt;
        rc = kv_ver_add_rtomb(ver, buf + at, slen, buf + at + slen, elen, seq);
        if (rc != KV_OK) {
            kv_ver_free(ver);
            return rc;
        }
        at += tot;
    }
    if (at != len)
        goto corrupt;
    return KV_OK;
corrupt:
    kv_ver_free(ver);
    return KV_ECORRUPT;
}

static int kv_meta_serialize(const kv_ver_t* ver, uint8_t** out_buf, uint32_t* out_len, uint32_t* out_ntab)
{
    size_t need = 0, at = 0;
    uint32_t ntab = 0;
    uint8_t* buf;
    *out_buf = NULL;
    *out_len = 0;
    *out_ntab = 0;
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < ver->lvl[l].n; i++) {
            size_t add = KV_META_TAB_REC + (size_t)ver->lvl[l].tab[i].lo + (size_t)ver->lvl[l].tab[i].hi;
            if (add > KV_META_STATE_MAX - need)
                return KV_EINVAL;
            need += add;
            ntab++;
        }
    }
    if ((size_t)ver->nvslabs > (KV_META_STATE_MAX - need) / KV_META_VSLAB_REC)
        return KV_EINVAL;
    need += (size_t)ver->nvslabs * KV_META_VSLAB_REC;
    for (uint32_t i = 0; i < ver->nrtombs; i++) {
        size_t add = KV_META_RTOMB_REC + (size_t)ver->rtombs[i].slen + (size_t)ver->rtombs[i].elen;
        if (add > KV_META_STATE_MAX - need)
            return KV_EINVAL;
        need += add;
    }
    *out_ntab = ntab;
    *out_len = (uint32_t)need;
    if (!need)
        return KV_OK;
    buf = (uint8_t*)malloc(need);
    if (!buf)
        return KV_ENOMEM;
    for (uint32_t l = 0; l < KV_LEVELS; l++) {
        for (uint32_t i = 0; i < ver->lvl[l].n; i++) {
            const kv_tab_t* t = &ver->lvl[l].tab[i];
            size_t ktot = (size_t)t->lo + (size_t)t->hi;
            dyn_st64le(buf + at, t->num);
            dyn_st64le(buf + at + 8, t->entries);
            dyn_st64le(buf + at + 16, t->bytes);
            dyn_st64le(buf + at + 24, t->max_seq);
            dyn_st16le(buf + at + 32, t->lo);
            dyn_st16le(buf + at + 34, t->hi);
            buf[at + 36] = t->level;
            buf[at + 37] = t->synced;
            buf[at + 38] = 0;
            buf[at + 39] = 0;
            at += KV_META_TAB_REC;
            if (ktot)
                memcpy(buf + at, t->key, ktot);
            at += ktot;
        }
    }
    for (uint32_t i = 0; i < ver->nvslabs; i++) {
        const kv_vslab_ent_t* e = &ver->vslabs[i];
        dyn_st64le(buf + at, e->num);
        dyn_st64le(buf + at + 8, e->file_bytes);
        dyn_st64le(buf + at + 16, e->total_bytes);
        dyn_st64le(buf + at + 24, e->live_bytes);
        dyn_st32le(buf + at + 32, e->total_count);
        dyn_st32le(buf + at + 36, e->live_count);
        buf[at + 40] = e->synced;
        buf[at + 41] = e->gc_mark;
        buf[at + 42] = 0;
        buf[at + 43] = 0;
        at += KV_META_VSLAB_REC;
    }
    for (uint32_t i = 0; i < ver->nrtombs; i++) {
        const kv_rtomb_t* r = &ver->rtombs[i];
        size_t tot = (size_t)r->slen + (size_t)r->elen;
        dyn_st64le(buf + at, r->seq);
        dyn_st16le(buf + at + 8, r->slen);
        dyn_st16le(buf + at + 10, r->elen);
        at += KV_META_RTOMB_REC;
        if (tot)
            memcpy(buf + at, r->key, tot);
        at += tot;
    }
    *out_buf = buf;
    return KV_OK;
}

static int kv_dir_has_data_files(const char* dir)
{
    DIR* d = opendir(dir);
    struct dirent* e;
    if (!d)
        return 0;
    while ((e = readdir(d)) != NULL) {
        size_t n = strlen(e->d_name);
        if (n > 4u && (memcmp(e->d_name + n - 4u, ".sst", 4) == 0 || memcmp(e->d_name + n - 4u, ".val", 4) == 0)) {
            closedir(d);
            return 1;
        }
    }
    closedir(d);
    return 0;
}

int kv_man_open(kv_man_t* m, const char* dir, uint32_t expect_ps, uint32_t expect_mps, int read_only, int create,
    kv_ver_t* ver, int* out_created)
{
    char* mpath;
    struct stat st;
    int fd = -1, rc;
    memset(m, 0, sizeof *m);
    m->fd = -1;
    if (out_created)
        *out_created = 0;
    if (!read_only && create) {
        rc = kv_env_mkdir_p(dir);
        if (rc != KV_OK)
            return rc;
    }
    mpath = kv_path(dir, 0, KV_META_FILE);
    if (!mpath)
        return KV_ENOMEM;
    if (!read_only && create) {
        struct stat mst;
        if (stat(mpath, &mst) != 0 && errno == ENOENT && kv_dir_has_data_files(dir)) {
            free(mpath);
            return KV_ECORRUPT;
        }
    }
    rc = kv_env_open_meta_fd(mpath, read_only, create, &fd);
    if (rc != KV_OK) {
        free(mpath);
        return rc;
    }
    if (fstat(fd, &st) != 0) {
        free(mpath);
        close(fd);
        return KV_EIO;
    }
    if (st.st_size == 0) {
        uint32_t ps = expect_ps ? expect_ps : KV_DEFAULT_PART_SIZE;
        uint32_t mps = expect_mps ? expect_mps : KV_DEFAULT_META_PART_SIZE;
        uint8_t* blk0;
        if (read_only || !create) {
            free(mpath);
            close(fd);
            return KV_ECORRUPT;
        }
        // Reject silent overwrite if meta.kv was deleted/truncated while any .sst or .val files exist
        if (kv_dir_has_data_files(dir)) {
            (void)unlink(mpath);
            free(mpath);
            close(fd);
            return KV_ECORRUPT;
        }
        free(mpath);
        blk0 = (uint8_t*)calloc(1, mps);
        if (!blk0) {
            close(fd);
            return KV_ENOMEM;
        }
        memset(&m->hdr, 0, sizeof m->hdr);
        memcpy(m->hdr.magic, KV_META_MAGIC, 8);
        m->hdr.format_version = KV_META_VERSION;
        m->hdr.endian_tag = KV_META_ENDIAN_TAG;
        m->hdr.partition_size = ps;
        m->hdr.meta_part_size = mps;
        m->hdr.flags = 0;
        m->hdr.active_slot = 0;
        m->hdr.clean_gen = 1u;
        m->hdr.last_seq = 0;
        m->hdr.next_num = 1u;
        m->hdr.state_blk_start = 1u;
        m->hdr.state_blk_count = 0;
        m->hdr.state_bytes = 0;
        m->hdr.state_crc32c = kv_sst_crc((uint64_t)mps, (const uint8_t*)"", 0);
        m->hdr.meta_blk_count = 1u;
        kv_meta_hdr_encode(blk0, 0u, &m->hdr);
        m->hdr.header_crc32c = dyn_ld32le(blk0 + 124);
        rc = kv_env_pwrite_all(fd, blk0, mps, 0);
        free(blk0);
        if (rc != KV_OK) {
            close(fd);
            return rc;
        }
        m->fd = fd;
        m->part_size = ps;
        m->meta_part_size = mps;
        m->active_slot = 0;
        m->file_bytes = mps;
        kv_ver_init(ver);
        if (out_created)
            *out_created = 1;
        return KV_OK;
    }
    free(mpath);
    {
        kv_meta_hdr_t h[2];
        uint8_t* sbuf[2] = { NULL, NULL };
        int valid[2] = { 0, 0 };
        int pick = -1, oom = 0;
        if ((uint64_t)st.st_size < 8192u) {
            close(fd);
            return KV_ECORRUPT;
        }
        for (uint32_t s = 0; s < 2u; s++) {
            uint8_t raw[128];
            if (kv_env_pread_all(fd, raw, sizeof raw, (uint64_t)s * KV_META_SLOT_STRIDE) == KV_OK &&
                kv_meta_hdr_decode(raw, s, (uint64_t)st.st_size, &h[s]) == KV_OK) {
                int src = kv_meta_read_state(fd, &h[s], &sbuf[s]);
                if (src == KV_OK)
                    valid[s] = 1;
                else if (src == KV_ENOMEM)
                    oom = 1;
            }
        }
        if (oom && !valid[0] && !valid[1]) {
            close(fd);
            return KV_ENOMEM;
        }
        if (valid[0] && valid[1])
            pick = h[1].clean_gen > h[0].clean_gen ? 1 : 0;
        else if (valid[0])
            pick = 0;
        else if (valid[1])
            pick = 1;
        if (pick < 0) {
            free(sbuf[0]);
            free(sbuf[1]);
            close(fd);
            return KV_ECORRUPT;
        }
        if (h[pick].flags & KV_HDR_DIRTY) {
            free(sbuf[0]);
            free(sbuf[1]);
            close(fd);
            return KV_EDIRTY;
        }
        if ((expect_ps && expect_ps != h[pick].partition_size) ||
            (expect_mps && expect_mps != h[pick].meta_part_size)) {
            free(sbuf[0]);
            free(sbuf[1]);
            close(fd);
            return KV_EINVAL;
        }
        rc = kv_meta_deserialize(&h[pick], sbuf[pick], h[pick].state_bytes, ver);
        free(sbuf[0]);
        free(sbuf[1]);
        if (rc != KV_OK) {
            close(fd);
            return rc;
        }
        m->fd = fd;
        m->hdr = h[pick];
        m->part_size = h[pick].partition_size;
        m->meta_part_size = h[pick].meta_part_size;
        m->active_slot = (uint32_t)pick;
        m->file_bytes = (uint64_t)st.st_size;
        return KV_OK;
    }
}

int kv_man_mark_dirty(kv_man_t* m)
{
    uint8_t raw[128];
    if (!m || m->fd < 0)
        return KV_EINVAL;
    if (m->hdr.flags & KV_HDR_DIRTY)
        return KV_OK;
    m->hdr.flags |= KV_HDR_DIRTY;
    kv_meta_hdr_encode(raw, m->active_slot, &m->hdr);
    m->hdr.header_crc32c = dyn_ld32le(raw + 124);
    return kv_env_pwrite_all(m->fd, raw, sizeof raw, (uint64_t)m->active_slot * KV_META_SLOT_STRIDE);
}

int kv_man_clear_slot_dirty(kv_man_t* m, uint32_t slot, kv_meta_hdr_t* slot_hdr)
{
    uint8_t raw[128];
    if (!m || m->fd < 0 || !slot_hdr || !(slot_hdr->flags & KV_HDR_DIRTY))
        return KV_OK;
    slot_hdr->flags &= ~KV_HDR_DIRTY;
    kv_meta_hdr_encode(raw, slot, slot_hdr);
    slot_hdr->header_crc32c = dyn_ld32le(raw + 124);
    return kv_env_pwrite_all(m->fd, raw, sizeof raw, (uint64_t)slot * KV_META_SLOT_STRIDE);
}

int kv_man_commit(kv_man_t* m, const kv_ver_t* ver, int clear_dirty, int do_barrier, int full)
{
    uint8_t* sbuf = NULL;
    uint32_t slen = 0, ntab = 0, sblks, new_start, new_mblks, target_slot;
    kv_meta_hdr_t nh;
    uint8_t raw[128];
    uint64_t state_off, need_file;
    int rc;
    if (!m || m->fd < 0 || !ver)
        return KV_EINVAL;
    rc = kv_meta_serialize(ver, &sbuf, &slen, &ntab);
    if (rc != KV_OK)
        return rc;
    sblks = slen ? (uint32_t)(((uint64_t)slen + m->meta_part_size - 1u) / m->meta_part_size) : 0u;
    // Choose disjoint ping-pong state block range so the prior slot's state stays 100% intact for A/B rollback
    if (m->hdr.state_blk_count == 0u || 1u + sblks <= m->hdr.state_blk_start)
        new_start = 1u;
    else
        new_start = m->hdr.state_blk_start + m->hdr.state_blk_count;
    new_mblks = new_start + sblks;
    if (new_mblks < 1u)
        new_mblks = 1u;
    if (new_mblks < m->hdr.meta_blk_count)
        new_mblks = m->hdr.meta_blk_count;
    state_off = (uint64_t)new_start * (uint64_t)m->meta_part_size;
    need_file = (uint64_t)new_mblks * (uint64_t)m->meta_part_size;
    if (slen > 0) {
        rc = kv_env_pwrite_all(m->fd, sbuf, slen, state_off);
        if (rc == KV_OK && state_off + slen < need_file && m->file_bytes < need_file) {
            uint8_t z = 0;
            rc = kv_env_pwrite_all(m->fd, &z, 1u, need_file - 1u);
        }
    } else if (m->file_bytes < need_file) {
        uint8_t z = 0;
        rc = kv_env_pwrite_all(m->fd, &z, 1u, need_file - 1u);
    }
    if (rc != KV_OK) {
        free(sbuf);
        return rc;
    }
    if (do_barrier) {
        // Barrier #1: state blocks durable before superblock flip
        rc = kv_env_sync_fd(m->fd, full);
        if (rc != KV_OK) {
            free(sbuf);
            return rc;
        }
    }
    target_slot = m->active_slot ^ 1u;
    memset(&nh, 0, sizeof nh);
    memcpy(nh.magic, KV_META_MAGIC, 8);
    nh.format_version = KV_META_VERSION;
    nh.endian_tag = KV_META_ENDIAN_TAG;
    nh.partition_size = m->part_size;
    nh.meta_part_size = m->meta_part_size;
    nh.flags = clear_dirty ? 0u : KV_HDR_DIRTY;
    nh.active_slot = target_slot;
    nh.clean_gen = m->hdr.clean_gen + 1u;
    nh.last_seq = ver->seq;
    nh.next_num = ver->next_num;
    nh.table_count = ntab;
    nh.vslab_count = ver->nvslabs;
    nh.rtomb_count = ver->nrtombs;
    nh.state_blk_start = new_start;
    nh.state_blk_count = sblks;
    nh.state_bytes = slen;
    nh.state_crc32c = kv_sst_crc(state_off, slen ? sbuf : (const uint8_t*)"", slen);
    nh.meta_blk_count = new_mblks;
    free(sbuf);
    kv_meta_hdr_encode(raw, target_slot, &nh);
    nh.header_crc32c = dyn_ld32le(raw + 124);
    rc = kv_env_pwrite_all(m->fd, raw, sizeof raw, (uint64_t)target_slot * KV_META_SLOT_STRIDE);
    if (rc != KV_OK)
        return rc;
    if (do_barrier) {
        // Barrier #2: superblock durable
        rc = kv_env_sync_fd(m->fd, full);
        if (rc != KV_OK)
            return rc;
    }
    m->hdr = nh;
    m->active_slot = target_slot;
    if (need_file > m->file_bytes)
        m->file_bytes = need_file;
    return KV_OK;
}

int kv_man_verify(const kv_man_t* m)
{
    uint8_t raw[128];
    kv_meta_hdr_t h;
    uint8_t* sbuf = NULL;
    struct stat st;
    int rc;
    if (!m || m->fd < 0)
        return KV_EINVAL;
    if (fstat(m->fd, &st) != 0)
        return KV_EIO;
    rc = kv_env_pread_all(m->fd, raw, sizeof raw, (uint64_t)m->active_slot * KV_META_SLOT_STRIDE);
    if (rc != KV_OK)
        return rc;
    rc = kv_meta_hdr_decode(raw, m->active_slot, (uint64_t)st.st_size, &h);
    if (rc != KV_OK)
        return rc;
    rc = kv_meta_read_state(m->fd, &h, &sbuf);
    free(sbuf);
    return rc;
}

void kv_man_close(kv_man_t* m)
{
    if (!m)
        return;
    if (m->fd >= 0) {
        close(m->fd);
        m->fd = -1;
    }
}
