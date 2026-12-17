#include "fstk-node.h"
#include "../dyn-hash.h"

#include <stdlib.h>

int fstk_attach(fstk_t* f, const uint8_t* image, size_t len)
{
    uint64_t body_len, n_terms, n_nodes, max_len;

    if (!f)
        return FSTK_E_ARG;
    memset(f, 0, sizeof *f);
    if (!image || len <= FSTK_HDR || len > FSTK_MAX_IMAGE || memcmp(image, FSTK_MAGIC, 8))
        return FSTK_E_FORMAT;
    n_terms = fstk_rd(image + 8, 8);
    n_nodes = fstk_rd(image + 16, 4);
    max_len = fstk_rd(image + 20, 4);
    body_len = fstk_rd(image + 24, 8);
    if (body_len != len - FSTK_HDR || fstk_rd(image + 36, 4) || !n_nodes || n_nodes > body_len
        || max_len > FSTK_MAX_TERM || max_len >= n_nodes || n_terms >= UINT32_MAX)
        return FSTK_E_FORMAT;
    f->body = image + FSTK_HDR;
    f->body_len = (size_t)body_len;
    f->n_terms = n_terms;
    f->n_nodes = (uint32_t)n_nodes;
    f->max_len = (uint32_t)max_len;
    return FSTK_OK;
}

typedef struct {
    uint64_t* bits;
    uint64_t* seen;
    uint32_t* rank;
    uint32_t* paths;
    uint16_t* height;
    uint8_t* utf8;
} check_t;

static int mark_nodes(const fstk_t* f, check_t* c)
{
    fstk_node_t n;
    uint32_t a = (uint32_t)(f->body_len - 1), count = 0;
    size_t w;
    for (;;) {
        if (fstk_decode(f->body, a, &n) || count++ >= f->n_nodes)
            return -1;
        c->bits[a >> 6] |= (uint64_t)1 << (a & 63);
        if (!n.start)
            break;
        a = n.start - 1;
    }
    if (count != f->n_nodes)
        return -1;
    for (count = 0, w = 0; w < (f->body_len + 63) / 64; w++) {
        c->rank[w] = count;
        count += (uint32_t)__builtin_popcountll(c->bits[w]);
    }
    return 0;
}

static int utf8_next(unsigned s, unsigned b)
{
    if (!s) {
        if (b < 0x80)
            return 0;
        if (b < 0xC2 || b > 0xF4)
            return -1;
        if (b < 0xE0)
            return 1;
        if (b < 0xF0)
            return b == 0xE0 ? 3 : b == 0xED ? 4 : 2;
        return b == 0xF0 ? 5 : b == 0xF4 ? 7 : 6;
    }
    if (b < (s == 3 ? 0xA0u : s == 5 ? 0x90u : 0x80u) || b > (s == 4 ? 0x9Fu : s == 7 ? 0x8Fu : 0xBFu))
        return -1;
    return s == 1 ? 0 : s < 5 ? 1 : 2;
}

static unsigned utf8_arc(unsigned label, unsigned below)
{
    unsigned s, m = 0;
    if (label < 0x80)
        return below & 1u;
    for (s = 0; s < 8; s++) {
        int t = utf8_next(s, label);
        if (t >= 0 && ((below >> t) & 1u))
            m |= 1u << s;
    }
    return m;
}

static int check_node(const fstk_t* f, check_t* c, uint32_t addr, uint32_t idx)
{
    fstk_node_t n;
    uint64_t paths;
    uint32_t t, j, height = 0;
    unsigned i;
    int last = -1;
    unsigned ok;

    if (fstk_decode(f->body, addr, &n) || (!n.final && !n.narcs && f->n_nodes != 1))
        return -1;
    paths = n.final;
    ok = n.final ? 1u : 0xFFu;
    for (i = 0; i < n.narcs; i++) {
        if ((int)fstk_label(&n, i) <= last || fstk_target(&n, i, &t) || !((c->bits[t >> 6] >> (t & 63)) & 1))
            return -1;
        last = (int)fstk_label(&n, i);
        j = c->rank[t >> 6] + (uint32_t)__builtin_popcountll(c->bits[t >> 6] & (((uint64_t)1 << (t & 63)) - 1));
        c->seen[j >> 6] |= (uint64_t)1 << (j & 63);
        paths += c->paths[j];
        if (c->utf8)
            ok &= utf8_arc((unsigned)last, c->utf8[j]);
        if (c->height[j] + 1u > height)
            height = c->height[j] + 1u;
    }
    if (height > f->max_len)
        return -1;
    c->paths[idx] = paths < UINT32_MAX ? (uint32_t)paths : UINT32_MAX;
    c->height[idx] = (uint16_t)height;
    if (c->utf8)
        c->utf8[idx] = (uint8_t)ok;
    return 0;
}

static int check_graph(const fstk_t* f, check_t* c)
{
    uint32_t idx = 0, j;
    size_t w;
    if (mark_nodes(f, c))
        return -1;
    for (w = 0; w < (f->body_len + 63) / 64; w++) {
        uint64_t m = c->bits[w];
        for (; m; m &= m - 1) {
            if (check_node(f, c, (uint32_t)(w * 64 + (unsigned)__builtin_ctzll(m)), idx++))
                return -1;
        }
    }
    for (j = 0; j + 1 < f->n_nodes; j++) {
        if (!((c->seen[j >> 6] >> (j & 63)) & 1))
            return -1;
    }
    if (c->utf8 && !(c->utf8[idx - 1] & 1u))
        return -1;
    return c->paths[idx - 1] == f->n_terms && c->height[idx - 1] == f->max_len ? 0 : -1;
}

static int open_checked(fstk_t* f, const uint8_t* image, size_t len, int utf8)
{
    check_t c;
    size_t words, nwords, bytes;
    uint8_t* mem;
    uint32_t crc;
    int rc = fstk_attach(f, image, len);

    if (rc)
        return rc;
    crc = dyn_crc32c(image, 32);
    crc = dyn_crc32c_update(crc, f->body, f->body_len);
    if (crc != fstk_rd(image + 32, 4)) {
        memset(f, 0, sizeof *f);
        return FSTK_E_FORMAT;
    }
    if (f->body_len > SIZE_MAX / 16) {
        memset(f, 0, sizeof *f);
        return FSTK_E_NOMEM;
    }
    words = (f->body_len + 63) / 64;
    nwords = ((size_t)f->n_nodes + 63) / 64;
    bytes = (words + nwords) * 8 + words * 4 + (size_t)f->n_nodes * 7;
    mem = calloc(1, bytes);
    if (!mem) {
        memset(f, 0, sizeof *f);
        return FSTK_E_NOMEM;
    }
    c.bits = (uint64_t*)(void*)mem;
    c.seen = c.bits + words;
    c.rank = (uint32_t*)(void*)(c.seen + nwords);
    c.paths = c.rank + words;
    c.height = (uint16_t*)(void*)(c.paths + f->n_nodes);
    c.utf8 = utf8 ? (uint8_t*)(c.height + f->n_nodes) : NULL;
    rc = check_graph(f, &c) ? FSTK_E_FORMAT : FSTK_OK;
    free(mem);
    if (rc)
        memset(f, 0, sizeof *f);
    return rc;
}

int fstk_open(fstk_t* f, const uint8_t* image, size_t len)
{
    return open_checked(f, image, len, 0);
}

int fstk_open_utf8(fstk_t* f, const uint8_t* image, size_t len)
{
    return open_checked(f, image, len, 1);
}

int fstk_get(const fstk_t* f, const uint8_t* key, size_t len, uint64_t* value)
{
    fstk_node_t n;
    uint64_t sum = 0;
    uint32_t addr;
    size_t i;

    if (!f || !f->body || (!key && len))
        return FSTK_E_ARG;
    if (len > f->max_len)
        return 0;
    addr = (uint32_t)(f->body_len - 1);
    for (i = 0;; i++) {
        int k;
        if (fstk_decode(f->body, addr, &n))
            return FSTK_E_FORMAT;
        if (i == len)
            break;
        k = fstk_find(&n, key[i]);
        if (k < 0)
            return 0;
        sum += fstk_out(&n, (unsigned)k);
        if (fstk_target(&n, (unsigned)k, &addr))
            return FSTK_E_FORMAT;
    }
    if (!n.final)
        return 0;
    if (value)
        *value = sum + n.fout;
    return 1;
}
