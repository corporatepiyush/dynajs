#include <string.h>

#include "../dyn-webauthnk.h"

typedef struct {
    size_t items;
    unsigned flags;
} wak_walk_t;

const char* wak_err_name(int err)
{
    static const char* const names[WAK_E_COUNT] = {
        "OK", "CBOR", "AUTH_DATA", "COSE_KEY", "CLIENT_DATA", "TYPE", "CHALLENGE", "ORIGIN",
        "CROSS_ORIGIN", "TOP_ORIGIN", "RP_ID", "USER_PRESENCE", "USER_VERIFICATION",
        "BACKUP_STATE", "ALGORITHM", "ATT_FORMAT", "ATT_STATEMENT", "ATT_SIGNATURE",
        "ATT_CERT", "ATT_TRUST", "CREDENTIAL_ID", "SIGNATURE", "SIGN_COUNT", "EXTENSIONS",
        "LIMIT", "NOMEM", "ARGUMENT"
    };
    if (err < 0 || err >= WAK_E_COUNT)
        return "ARGUMENT";
    return names[err];
}

int wak_utf8_valid(const uint8_t* p, size_t n)
{
    size_t i = 0;
    while (i < n) {
        uint8_t b = p[i];
        uint32_t cp;
        size_t need, k;
        if (b < 0x80) {
            i++;
            continue;
        }
        if (b >= 0xC2 && b <= 0xDF) {
            need = 1;
            cp = (uint32_t)(b & 0x1Fu);
        } else if (b >= 0xE0 && b <= 0xEF) {
            need = 2;
            cp = (uint32_t)(b & 0x0Fu);
        } else if (b >= 0xF0 && b <= 0xF4) {
            need = 3;
            cp = (uint32_t)(b & 0x07u);
        } else {
            return 0;
        }
        if (n - i - 1 < need)
            return 0;
        for (k = 1; k <= need; k++) {
            if ((p[i + k] & 0xC0u) != 0x80u)
                return 0;
            cp = (cp << 6) | (uint32_t)(p[i + k] & 0x3Fu);
        }
        if ((need == 2 && cp < 0x800u) || (need == 3 && (cp < 0x10000u || cp > 0x10FFFFu)))
            return 0;
        if (cp >= 0xD800u && cp <= 0xDFFFu)
            return 0;
        i += need + 1;
    }
    return 1;
}

size_t wak_cbor_head(const uint8_t* p, size_t n, wak_head_t* h)
{
    size_t len, i;
    uint64_t v;
    if (n == 0)
        return 0;
    h->major = (uint8_t)(p[0] >> 5);
    h->info = (uint8_t)(p[0] & 31u);
    if (h->info < 24) {
        h->v = h->info;
        return 1;
    }
    if (h->info > 27)
        return 0;
    len = h->info == 24 ? 1 : h->info == 25 ? 2 : h->info == 26 ? 4 : 8;
    if (n - 1 < len)
        return 0;
    v = 0;
    for (i = 0; i < len; i++)
        v = (v << 8) | p[1 + i];
    h->v = v;
    return 1 + len;
}

static int head_shortest(const wak_head_t* h)
{
    switch (h->info) {
    case 24:
        return h->v >= 24;
    case 25:
        return h->v >= 256;
    case 26:
        return h->v >= 65536u;
    case 27:
        return h->v >= 4294967296ull;
    default:
        return 1;
    }
}

static int key_cmp(const uint8_t* a, size_t al, const uint8_t* b, size_t bl)
{
    unsigned ma = (unsigned)(a[0] >> 5), mb = (unsigned)(b[0] >> 5);
    int c;
    if (ma != mb)
        return ma < mb ? -1 : 1;
    if (al != bl)
        return al < bl ? -1 : 1;
    c = memcmp(a, b, al);
    return c < 0 ? -1 : (c > 0 ? 1 : 0);
}

static int walk(const uint8_t* p, size_t n, size_t* pos, int depth, wak_walk_t* w)
{
    wak_head_t h;
    size_t hl, i, cnt;
    int rc;
    if (depth > WAK_CBOR_MAX_DEPTH)
        return WAK_E_LIMIT;
    if (++w->items > WAK_CBOR_MAX_ITEMS)
        return WAK_E_LIMIT;
    hl = wak_cbor_head(p + *pos, n - *pos, &h);
    if (hl == 0 || !head_shortest(&h))
        return WAK_E_CBOR;
    switch (h.major) {
    case 0:
    case 1:
        *pos += hl;
        return WAK_OK;
    case 2:
    case 3:
        if (h.v > (uint64_t)(n - *pos - hl))
            return WAK_E_CBOR;
        if (h.major == 3 && !wak_utf8_valid(p + *pos + hl, (size_t)h.v))
            return WAK_E_CBOR;
        *pos += hl + (size_t)h.v;
        return WAK_OK;
    case 4:
        if (h.v > (uint64_t)(n - *pos - hl))
            return WAK_E_CBOR;
        cnt = (size_t)h.v;
        *pos += hl;
        for (i = 0; i < cnt; i++) {
            rc = walk(p, n, pos, depth + 1, w);
            if (rc)
                return rc;
        }
        return WAK_OK;
    case 5: {
        size_t ks[WAK_CBOR_MAX_MAP_DEDUP], kl[WAK_CBOR_MAX_MAP_DEDUP], j;
        if (h.v > (uint64_t)(n - *pos - hl) / 2)
            return WAK_E_CBOR;
        if (h.v > WAK_CBOR_MAX_MAP_DEDUP)
            return WAK_E_LIMIT;
        cnt = (size_t)h.v;
        *pos += hl;
        for (i = 0; i < cnt; i++) {
            unsigned km;
            if (*pos >= n)
                return WAK_E_CBOR;
            km = (unsigned)(p[*pos] >> 5);
            if (km != 0 && km != 1 && km != 3)
                return WAK_E_CBOR;
            ks[i] = *pos;
            rc = walk(p, n, pos, depth + 1, w);
            if (rc)
                return rc;
            kl[i] = *pos - ks[i];
            for (j = 0; j < i; j++) {
                if (kl[j] == kl[i] && memcmp(p + ks[j], p + ks[i], kl[i]) == 0)
                    return WAK_E_CBOR;
            }
            if ((w->flags & WAK_CBOR_CANON) && i > 0 && key_cmp(p + ks[i - 1], kl[i - 1], p + ks[i], kl[i]) >= 0)
                return WAK_E_CBOR;
            rc = walk(p, n, pos, depth + 1, w);
            if (rc)
                return rc;
        }
        return WAK_OK;
    }
    case 7:
        if (h.info >= 20 && h.info <= 22) {
            *pos += hl;
            return WAK_OK;
        }
        return WAK_E_CBOR;
    default:
        return WAK_E_CBOR;
    }
}

int wak_cbor_item_len(const uint8_t* p, size_t n, unsigned flags, size_t* len)
{
    wak_walk_t w;
    size_t pos = 0;
    int rc;
    w.items = 0;
    w.flags = flags;
    rc = walk(p, n, &pos, 0, &w);
    if (rc)
        return rc;
    *len = pos;
    return WAK_OK;
}

int wak_cbor_is_map(const uint8_t* p, size_t n)
{
    wak_head_t h;
    return wak_cbor_head(p, n, &h) != 0 && h.major == 5;
}

static int container_count(const uint8_t* p, size_t n, unsigned major, size_t* count, size_t* hl_out)
{
    wak_head_t h;
    size_t hl = wak_cbor_head(p, n, &h);
    if (hl == 0 || h.major != major || h.v > (uint64_t)n)
        return WAK_E_CBOR;
    *count = (size_t)h.v;
    *hl_out = hl;
    return WAK_OK;
}

int wak_cbor_map_count(const uint8_t* m, size_t n, size_t* count)
{
    size_t hl;
    return container_count(m, n, 5, count, &hl);
}

int wak_cbor_array_count(const uint8_t* a, size_t n, size_t* count)
{
    size_t hl;
    return container_count(a, n, 4, count, &hl);
}

static int key_matches(const uint8_t* k, size_t kn, int kind, int64_t ik, const char* tk)
{
    wak_head_t h;
    size_t hl = wak_cbor_head(k, kn, &h);
    if (hl == 0)
        return 0;
    if (kind == 0) {
        if (ik >= 0)
            return h.major == 0 && h.v == (uint64_t)ik;
        return h.major == 1 && h.v == (uint64_t)(-1 - ik);
    }
    return h.major == 3 && h.v == (uint64_t)strlen(tk) && kn - hl == (size_t)h.v && memcmp(k + hl, tk, (size_t)h.v) == 0;
}

static int map_find(const uint8_t* m, size_t n, int kind, int64_t ik, const char* tk, const uint8_t** v, size_t* vn)
{
    size_t cnt, pos, i, kl, vl;
    int rc = container_count(m, n, 5, &cnt, &pos);
    if (rc)
        return -1;
    for (i = 0; i < cnt; i++) {
        int hit;
        if (pos >= n || wak_cbor_item_len(m + pos, n - pos, 0, &kl))
            return -1;
        hit = key_matches(m + pos, kl, kind, ik, tk);
        pos += kl;
        if (pos >= n || wak_cbor_item_len(m + pos, n - pos, 0, &vl))
            return -1;
        if (hit) {
            *v = m + pos;
            *vn = vl;
            return 1;
        }
        pos += vl;
    }
    return 0;
}

int wak_cbor_map_find_int(const uint8_t* m, size_t n, int64_t key, const uint8_t** v, size_t* vn)
{
    return map_find(m, n, 0, key, NULL, v, vn);
}

int wak_cbor_map_find_text(const uint8_t* m, size_t n, const char* key, const uint8_t** v, size_t* vn)
{
    return map_find(m, n, 1, 0, key, v, vn);
}

int wak_cbor_array_at(const uint8_t* a, size_t n, size_t idx, const uint8_t** v, size_t* vn)
{
    size_t cnt, pos, i, l;
    if (container_count(a, n, 4, &cnt, &pos) || idx >= cnt)
        return -1;
    for (i = 0; i <= idx; i++) {
        if (pos >= n || wak_cbor_item_len(a + pos, n - pos, 0, &l))
            return -1;
        if (i == idx) {
            *v = a + pos;
            *vn = l;
            return 0;
        }
        pos += l;
    }
    return -1;
}

int wak_cbor_get_int(const uint8_t* p, size_t n, int64_t* out)
{
    wak_head_t h;
    size_t hl = wak_cbor_head(p, n, &h);
    if (hl == 0 || hl != n || h.v > (uint64_t)INT64_MAX || (h.major != 0 && h.major != 1) || !head_shortest(&h))
        return -1;
    *out = h.major == 0 ? (int64_t)h.v : -1 - (int64_t)h.v;
    return 0;
}

static int get_str(const uint8_t* p, size_t n, unsigned major, const uint8_t** b, size_t* bn)
{
    wak_head_t h;
    size_t hl = wak_cbor_head(p, n, &h);
    if (hl == 0 || h.major != major || h.v != (uint64_t)(n - hl) || !head_shortest(&h))
        return -1;
    if (major == 3 && !wak_utf8_valid(p + hl, n - hl))
        return -1;
    *b = p + hl;
    *bn = n - hl;
    return 0;
}

int wak_cbor_get_bytes(const uint8_t* p, size_t n, const uint8_t** b, size_t* bn)
{
    return get_str(p, n, 2, b, bn);
}

int wak_cbor_get_text(const uint8_t* p, size_t n, const uint8_t** b, size_t* bn)
{
    return get_str(p, n, 3, b, bn);
}

int wak_cbor_get_bool(const uint8_t* p, size_t n, int* out)
{
    if (n != 1 || (p[0] != 0xF4 && p[0] != 0xF5))
        return -1;
    *out = p[0] == 0xF5;
    return 0;
}

void wak_w_head(dyn_sb_t* sb, unsigned major, uint64_t v)
{
    uint8_t b[9];
    size_t n, i;
    unsigned m = major << 5;
    if (v < 24) {
        b[0] = (uint8_t)(m | (unsigned)v);
        n = 1;
    } else if (v < 256) {
        b[0] = (uint8_t)(m | 24u);
        b[1] = (uint8_t)v;
        n = 2;
    } else if (v < 65536u) {
        b[0] = (uint8_t)(m | 25u);
        n = 3;
    } else if (v < 4294967296ull) {
        b[0] = (uint8_t)(m | 26u);
        n = 5;
    } else {
        b[0] = (uint8_t)(m | 27u);
        n = 9;
    }
    if (n > 2) {
        for (i = n - 1; i >= 1; i--) {
            b[i] = (uint8_t)(v & 0xFFu);
            v >>= 8;
        }
    }
    dyn_sb_put(sb, (const char*)b, n);
}

void wak_w_int(dyn_sb_t* sb, int64_t v)
{
    if (v >= 0)
        wak_w_head(sb, 0, (uint64_t)v);
    else
        wak_w_head(sb, 1, (uint64_t)(-1 - v));
}

void wak_w_bytes(dyn_sb_t* sb, const uint8_t* p, size_t n)
{
    wak_w_head(sb, 2, n);
    dyn_sb_put(sb, (const char*)p, n);
}

void wak_w_text(dyn_sb_t* sb, const char* s, size_t n)
{
    wak_w_head(sb, 3, n);
    dyn_sb_put(sb, s, n);
}

void wak_w_bool(dyn_sb_t* sb, int v)
{
    dyn_sb_putc(sb, (char)(v ? 0xF5 : 0xF4));
}
