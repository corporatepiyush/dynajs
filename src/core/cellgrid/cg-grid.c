#include "cg-int.h"

#include <stdatomic.h>

static _Atomic uint64_t cg_next_id = 1;

void* cg_mem(cg_alloc_fn a, void* p, size_t n)
{
    if (a)
        return a(p, n);
    if (!n) {
        free(p);
        return NULL;
    }
    if (!p)
        return malloc(n);
    return realloc(p, n);
}

static void* gmem(const cg_grid_t* g, void* p, size_t n)
{
    return cg_mem(g->alloc, p, n);
}

ansi_color_t cg_color_norm(ansi_color_t c)
{
    if (c.kind == 0)
        c.a = c.b = c.c = 0;
    else if (c.kind == 1)
        c.b = c.c = 0;
    return c;
}

int cg_style_ok(const ansi_style_t* st)
{
    return !st || (!(st->attrs & ~(unsigned)CG_ATTR_OK) && ((st->attrs & ANSI_UL_MASK) >> ANSI_UL_SHIFT) <= ANSI_UL_DASHED && st->fg.kind <= 2 && st->bg.kind <= 2 && st->ul.kind <= 2);
}

ansi_style_t cg_quant(const ansi_style_t* st, const ansi_profile_t* pr)
{
    ansi_style_t q = *st;
    unsigned ul = (q.attrs & ANSI_UL_MASK) >> ANSI_UL_SHIFT;
    q.fg = cg_color_norm(q.fg);
    q.bg = cg_color_norm(q.bg);
    q.ul = cg_color_norm(q.ul);
    if (!pr)
        return q;
    if (pr->depth != ANSI_DEPTH_TRUE) {
        q.fg = cg_color_norm(ansi_color_down(q.fg, pr->depth));
        q.bg = cg_color_norm(ansi_color_down(q.bg, pr->depth));
    }
    q.ul = (pr->caps & ANSI_CAP_UL_COLOR) ? (pr->depth == ANSI_DEPTH_TRUE ? q.ul : cg_color_norm(ansi_color_down(q.ul, pr->depth))) : (ansi_color_t) { 0, 0, 0, 0 };
    if (ul > ANSI_UL_SINGLE && !(pr->caps & ANSI_CAP_UL_STYLES))
        q.attrs = (q.attrs & ~(unsigned)ANSI_UL_MASK) | (ANSI_UL_SINGLE << ANSI_UL_SHIFT);
    if (!(pr->caps & ANSI_CAP_OVERLINE))
        q.attrs &= ~(unsigned)ANSI_OVERLINE;
    return q;
}

size_t cg_utf8_put(uint8_t* o, uint32_t cp)
{
    if (cp < 0x80) {
        o[0] = (uint8_t)cp;
        return 1;
    }
    if (cp < 0x800) {
        o[0] = (uint8_t)(0xC0 | cp >> 6);
        o[1] = (uint8_t)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (uint8_t)(0xE0 | cp >> 12);
        o[1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (uint8_t)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | cp >> 18);
    o[1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (uint8_t)(0x80 | (cp & 0x3F));
    return 4;
}

void cg_cell_style(const cg_cell_t* c, ansi_style_t* st)
{
    st->fg = c->fg;
    st->bg = c->bg;
    st->ul = c->ul;
    st->attrs = c->attrs;
}

const uint8_t* cg_cell_text(const cg_grid_t* g, const cg_cell_t* c, uint8_t tmp[4], size_t* n)
{
    if (c->width == 0) {
        *n = 0;
        return tmp;
    }
    if (c->g == 0) {
        tmp[0] = ' ';
        *n = 1;
        return tmp;
    }
    if (c->g & CG_EXT) {
        const cg_ext_t* e = &g->ext[c->g & ~CG_EXT];
        *n = e->len;
        return e->b;
    }
    *n = cg_utf8_put(tmp, c->g);
    return tmp;
}

int cg_cell_blank_plain(const cg_cell_t* c)
{
    return c->g == 0 && c->width == 1 && c->link == 0 && !(c->attrs & CG_ATTR_VISIBLE_BLANK);
}

const cg_linkrec_t* cg_link_rec(const cg_grid_t* g, unsigned id)
{
    return id >= 1 && id <= g->lk_n ? &g->lk[id - 1] : NULL;
}

static int link_same(const cg_grid_t* a, unsigned x, const cg_grid_t* b, unsigned y)
{
    const cg_linkrec_t *p, *q;
    if (!x || !y)
        return x == y;
    p = cg_link_rec(a, x);
    q = cg_link_rec(b, y);
    if (!p || !q)
        return p == q;
    return p->un == q->un && p->idn == q->idn && !memcmp(p->uri, q->uri, p->un) && !memcmp(p->id, q->id, p->idn);
}

int cg_cell_same(const cg_grid_t* a, const cg_cell_t* x, const cg_grid_t* b, const cg_cell_t* y)
{
    if (x->width != y->width || x->attrs != y->attrs || !cg_cell_style_eq(x, y))
        return 0;
    if ((x->g | y->g) & CG_EXT) {
        const cg_ext_t *p, *q;
        if (!((x->g & y->g) & CG_EXT))
            return 0;
        p = &a->ext[x->g & ~CG_EXT];
        q = &b->ext[y->g & ~CG_EXT];
        if (p->len != q->len || memcmp(p->b, q->b, p->len))
            return 0;
    } else if (x->g != y->g)
        return 0;
    if (x->link == 0 && y->link == 0)
        return 1;
    return link_same(a, x->link, b, y->link);
}

void cg_mark(cg_grid_t* g, int y, int x0, int x1)
{
    if (x0 > 0)
        x0--;
    if (x1 < g->w)
        x1++;
    if (x0 < g->dlo[y])
        g->dlo[y] = (uint16_t)x0;
    if (x1 > g->dhi[y])
        g->dhi[y] = (uint16_t)x1;
}

static void damage_all(cg_grid_t* g)
{
    int y;
    for (y = 0; y < g->h; y++) {
        g->dlo[y] = 0;
        g->dhi[y] = (uint16_t)g->w;
    }
}

static void damage_none(cg_grid_t* g)
{
    int y;
    for (y = 0; y < g->h; y++) {
        g->dlo[y] = 0xFFFF;
        g->dhi[y] = 0;
    }
}

static cg_cell_t blank_cell(const ansi_style_t* st)
{
    cg_cell_t c;
    memset(&c, 0, sizeof c);
    c.width = 1;
    if (st) {
        c.fg = cg_color_norm(st->fg);
        c.bg = cg_color_norm(st->bg);
        c.ul = cg_color_norm(st->ul);
        c.attrs = (uint16_t)st->attrs;
    }
    return c;
}

static void rows_straight(cg_grid_t* g)
{
    int y;
    for (y = 0; y < g->h; y++)
        g->ry[y] = (uint16_t)y;
}

int cg_grid_new(cg_grid_t** out, const cg_cfg_t* cfg, int w, int h)
{
    cg_grid_t* g;
    cg_cell_t b = blank_cell(NULL);
    cg_alloc_fn al;
    size_t i;
    *out = NULL;
    if (w < 0 || h < 0 || w > CG_SIDE_MAX || h > CG_SIDE_MAX || (size_t)w * (size_t)h > CG_CELLS_MAX)
        return CG_E_RANGE;
    if (cfg && cfg->ambiguous > 2)
        return CG_E_RANGE;
    al = cfg ? cfg->alloc : NULL;
    g = (cg_grid_t*)cg_mem(al, NULL, sizeof *g);
    if (!g)
        return CG_E_NOMEM;
    memset(g, 0, sizeof *g);
    g->alloc = al;
    g->amb = cfg && cfg->ambiguous ? cfg->ambiguous : 1;
    g->id = atomic_fetch_add(&cg_next_id, 1);
    g->w = w;
    g->h = h;
    g->n = (size_t)w * (size_t)h;
    g->c = (cg_cell_t*)gmem(g, NULL, g->n ? g->n * sizeof(cg_cell_t) : 1);
    g->dlo = (uint16_t*)gmem(g, NULL, h ? (size_t)h * 2 : 1);
    g->dhi = (uint16_t*)gmem(g, NULL, h ? (size_t)h * 2 : 1);
    g->ry = (uint16_t*)gmem(g, NULL, h ? (size_t)h * 2 : 1);
    if (!g->c || !g->dlo || !g->dhi || !g->ry) {
        cg_grid_free(g);
        return CG_E_NOMEM;
    }
    for (i = 0; i < g->n; i++)
        g->c[i] = b;
    rows_straight(g);
    damage_none(g);
    *out = g;
    return 0;
}

static void links_free(cg_grid_t* g)
{
    uint32_t i;
    for (i = 0; i < g->lk_n; i++) {
        (void)gmem(g, g->lk[i].uri, 0);
        (void)gmem(g, g->lk[i].id, 0);
    }
    (void)gmem(g, g->lk, 0);
    (void)gmem(g, g->lh, 0);
    g->lk = NULL;
    g->lh = NULL;
    g->lk_n = g->lk_cap = g->lh_cap = 0;
}

void cg_grid_free(cg_grid_t* g)
{
    if (!g)
        return;
    links_free(g);
    (void)gmem(g, g->c, 0);
    (void)gmem(g, g->dlo, 0);
    (void)gmem(g, g->dhi, 0);
    (void)gmem(g, g->ry, 0);
    (void)gmem(g, g->ext, 0);
    (void)cg_mem(g->alloc, g, 0);
}

int cg_width(const cg_grid_t* g)
{
    return g->w;
}

int cg_height(const cg_grid_t* g)
{
    return g->h;
}

static void ext_release(cg_grid_t* g, const cg_cell_t* c)
{
    uint32_t s;
    if (!(c->g & CG_EXT))
        return;
    s = c->g & ~CG_EXT;
    g->ext[s].len = 0;
    memcpy(g->ext[s].b, &g->ext_free, 4);
    g->ext_free = s + 1;
    g->ext_live--;
}

static int ext_alloc(cg_grid_t* g, const uint8_t* b, size_t n, uint32_t* slot)
{
    uint32_t s;
    if (g->ext_free) {
        s = g->ext_free - 1;
        memcpy(&g->ext_free, g->ext[s].b, 4);
    } else {
        if (g->ext_n == g->ext_cap) {
            uint32_t nc = g->ext_cap ? g->ext_cap * 2 : 16;
            cg_ext_t* p = (cg_ext_t*)gmem(g, g->ext, (size_t)nc * sizeof(cg_ext_t));
            if (!p)
                return CG_E_NOMEM;
            g->ext = p;
            g->ext_cap = nc;
        }
        s = g->ext_n++;
    }
    g->ext[s].len = (uint8_t)n;
    memcpy(g->ext[s].b, b, n);
    g->ext_live++;
    *slot = s;
    return 0;
}

static void ext_reset(cg_grid_t* g)
{
    g->ext_n = 0;
    g->ext_free = 0;
    g->ext_live = 0;
}

static void blank_keep(cg_grid_t* g, cg_cell_t* c)
{
    ext_release(g, c);
    c->g = 0;
    c->width = 1;
}

int cg_grid_resize(cg_grid_t* g, int w, int h)
{
    cg_cell_t b = blank_cell(NULL), *nc;
    uint16_t *lo, *hi, *ry;
    size_t n, i;
    int x, y, cw, ch, ow;
    if (w < 0 || h < 0 || w > CG_SIDE_MAX || h > CG_SIDE_MAX || (size_t)w * (size_t)h > CG_CELLS_MAX)
        return CG_E_RANGE;
    n = (size_t)w * (size_t)h;
    nc = (cg_cell_t*)gmem(g, NULL, n ? n * sizeof(cg_cell_t) : 1);
    lo = (uint16_t*)gmem(g, NULL, h ? (size_t)h * 2 : 1);
    hi = (uint16_t*)gmem(g, NULL, h ? (size_t)h * 2 : 1);
    ry = (uint16_t*)gmem(g, NULL, h ? (size_t)h * 2 : 1);
    if (!nc || !lo || !hi || !ry) {
        (void)gmem(g, nc, 0);
        (void)gmem(g, lo, 0);
        (void)gmem(g, hi, 0);
        (void)gmem(g, ry, 0);
        return CG_E_NOMEM;
    }
    for (i = 0; i < n; i++)
        nc[i] = b;
    cw = w < g->w ? w : g->w;
    ch = h < g->h ? h : g->h;
    for (y = 0; y < ch; y++) {
        memcpy(nc + (size_t)y * (size_t)w, cg_row(g, y), (size_t)cw * sizeof(cg_cell_t));
        for (x = cw; x < g->w; x++)
            ext_release(g, cg_row(g, y) + x);
    }
    for (y = ch; y < g->h; y++)
        for (x = 0; x < g->w; x++)
            ext_release(g, cg_row(g, y) + x);
    (void)gmem(g, g->c, 0);
    (void)gmem(g, g->dlo, 0);
    (void)gmem(g, g->dhi, 0);
    g->c = nc;
    g->dlo = lo;
    g->dhi = hi;
    (void)gmem(g, g->ry, 0);
    g->ry = ry;
    ow = g->w;
    g->w = w;
    g->h = h;
    g->n = n;
    rows_straight(g);
    for (y = 0; y < ch; y++) {
        cg_cell_t* row = nc + (size_t)y * (size_t)w;
        if (cw > 0 && cw < ow && row[cw - 1].width == 2)
            blank_keep(g, &row[cw - 1]);
    }
    damage_all(g);
    return 0;
}

int cg_clear(cg_grid_t* g, const ansi_style_t* st)
{
    cg_cell_t b;
    size_t i;
    if (!cg_style_ok(st))
        return CG_E_INVAL;
    b = blank_cell(st);
    for (i = 0; i < g->n; i++)
        g->c[i] = b;
    ext_reset(g);
    damage_all(g);
    return 0;
}

static int link_hash_rebuild(cg_grid_t* g, uint32_t cap)
{
    uint32_t* t = (uint32_t*)gmem(g, NULL, (size_t)cap * 4);
    uint32_t i;
    if (!t)
        return CG_E_NOMEM;
    memset(t, 0, (size_t)cap * 4);
    for (i = 0; i < g->lk_n; i++) {
        uint32_t h = 2166136261u, k;
        const cg_linkrec_t* r = &g->lk[i];
        uint32_t j;
        for (j = 0; j < r->un; j++)
            h = (h ^ (uint8_t)r->uri[j]) * 16777619u;
        h = (h ^ 0xFFu) * 16777619u;
        for (j = 0; j < r->idn; j++)
            h = (h ^ (uint8_t)r->id[j]) * 16777619u;
        k = h & (cap - 1);
        while (t[k])
            k = (k + 1) & (cap - 1);
        t[k] = i + 1;
    }
    (void)gmem(g, g->lh, 0);
    g->lh = t;
    g->lh_cap = cap;
    return 0;
}

static int links_gc(cg_grid_t* g)
{
    uint8_t* used;
    uint32_t* remap;
    size_t i;
    uint32_t j, k = 0;
    int rc;
    used = (uint8_t*)gmem(g, NULL, (size_t)g->lk_n + 1);
    remap = (uint32_t*)gmem(g, NULL, ((size_t)g->lk_n + 1) * 4);
    if (!used || !remap) {
        (void)gmem(g, used, 0);
        (void)gmem(g, remap, 0);
        return CG_E_NOMEM;
    }
    memset(used, 0, (size_t)g->lk_n + 1);
    for (i = 0; i < g->n; i++)
        used[g->c[i].link] = 1;
    remap[0] = 0;
    for (j = 1; j <= g->lk_n; j++) {
        if (used[j]) {
            remap[j] = ++k;
            g->lk[k - 1] = g->lk[j - 1];
        } else {
            remap[j] = 0;
            (void)gmem(g, g->lk[j - 1].uri, 0);
            (void)gmem(g, g->lk[j - 1].id, 0);
        }
    }
    g->lk_n = k;
    g->gc_epoch++;
    for (i = 0; i < g->n; i++)
        g->c[i].link = (uint16_t)remap[g->c[i].link];
    rc = link_hash_rebuild(g, g->lh_cap);
    if (rc) {
        (void)gmem(g, g->lh, 0);
        g->lh = NULL;
        g->lh_cap = 0;
    }
    damage_all(g);
    (void)gmem(g, used, 0);
    (void)gmem(g, remap, 0);
    return rc;
}

int cg_link(cg_grid_t* g, const uint8_t* uri, size_t n, const uint8_t* id, size_t idn, const char* const* schemes)
{
    ptrdiff_t r;
    size_t sn = 0, j;
    uint32_t h = 2166136261u, k;
    cg_linkrec_t rec;
    char sch[CG_LINK_SCHEME_MAX + 1];
    if (n < 1 || n > ANSI_URI_MAX)
        return CG_E_INVAL;
    r = ansi_link_open(NULL, 0, (const char*)uri, n, (const char*)id, idn, schemes);
    if (r < 0)
        return CG_E_INVAL;
    while (sn < n && uri[sn] != ':')
        sn++;
    if (sn == n || sn == 0 || sn > CG_LINK_SCHEME_MAX)
        return CG_E_INVAL;
    for (j = 0; j < sn; j++)
        sch[j] = (char)(uri[j] >= 'A' && uri[j] <= 'Z' ? uri[j] + 32 : uri[j]);
    sch[sn] = 0;
    for (j = 0; j < n; j++)
        h = (h ^ uri[j]) * 16777619u;
    h = (h ^ 0xFFu) * 16777619u;
    for (j = 0; j < idn; j++)
        h = (h ^ id[j]) * 16777619u;
    if (g->lh_cap) {
        k = h & (g->lh_cap - 1);
        while (g->lh[k]) {
            const cg_linkrec_t* q = &g->lk[g->lh[k] - 1];
            if (q->un == n && q->idn == idn && !memcmp(q->uri, uri, n) && (!idn || !memcmp(q->id, id, idn)))
                return (int)g->lh[k];
            k = (k + 1) & (g->lh_cap - 1);
        }
    }
    if (g->lk_n >= CG_LINKS_MAX) {
        int gr = links_gc(g);
        if (gr)
            return gr;
        if (g->lk_n >= CG_LINKS_MAX)
            return CG_E_LINKS;
    }
    if (g->lk_n == g->lk_cap) {
        uint32_t nc = g->lk_cap ? g->lk_cap * 2 : 8;
        cg_linkrec_t* p;
        if (nc > CG_LINKS_MAX)
            nc = CG_LINKS_MAX;
        p = (cg_linkrec_t*)gmem(g, g->lk, (size_t)nc * sizeof(cg_linkrec_t));
        if (!p)
            return CG_E_NOMEM;
        g->lk = p;
        g->lk_cap = nc;
    }
    if (g->lh_cap < (g->lk_n + 1) * 2u && link_hash_rebuild(g, g->lh_cap ? g->lh_cap * 2 : 16))
        return CG_E_NOMEM;
    memset(&rec, 0, sizeof rec);
    rec.uri = (char*)gmem(g, NULL, n + 1);
    rec.id = (char*)gmem(g, NULL, idn + 1);
    if (!rec.uri || !rec.id) {
        (void)gmem(g, rec.uri, 0);
        (void)gmem(g, rec.id, 0);
        return CG_E_NOMEM;
    }
    memcpy(rec.uri, uri, n);
    rec.uri[n] = 0;
    if (idn)
        memcpy(rec.id, id, idn);
    rec.id[idn] = 0;
    rec.un = (uint32_t)n;
    rec.idn = (uint32_t)idn;
    rec.sn = (uint8_t)sn;
    memcpy(rec.scheme, sch, sn + 1);
    g->lk[g->lk_n++] = rec;
    k = h & (g->lh_cap - 1);
    while (g->lh[k])
        k = (k + 1) & (g->lh_cap - 1);
    g->lh[k] = g->lk_n;
    return (int)g->lk_n;
}

int cg_link_get(const cg_grid_t* g, unsigned id, const char** uri, size_t* n, const char** lid, size_t* idn)
{
    const cg_linkrec_t* r = cg_link_rec(g, id);
    if (!r)
        return CG_E_RANGE;
    *uri = r->uri;
    *n = r->un;
    *lid = r->id;
    *idn = r->idn;
    return 0;
}

int cg_link_xlate(cg_grid_t* dst, const cg_grid_t* src, unsigned id, const char* const* schemes)
{
    const cg_linkrec_t* r = cg_link_rec(src, id);
    (void)schemes;
    if (!r)
        return CG_E_RANGE;
    {
        const char* sl[2];
        sl[0] = r->scheme;
        sl[1] = NULL;
        return cg_link(dst, (const uint8_t*)r->uri, r->un, (const uint8_t*)r->id, r->idn, sl);
    }
}

int cg_cluster_next(const cg_grid_t* g, const uint8_t* s, size_t n, size_t* pos, cg_cluster_t* out)
{
    uw_opts o = uw_opts_default();
    uint32_t w = 0, cw = 0;
    size_t p = *pos, e, i, len, k = 0;
    o.ambiguous = g->amb;
    e = uw_next(&o, s, n, p, &w);
    *pos = e;
    if (w != 1 && w != 2)
        return 0;
    if (e - p == 1 && s[p] < 0x80) {
        out->b = s + p;
        out->n = 1;
        out->width = (int)w;
        return 1;
    }
    for (i = p; i < e; i += len) {
        uint32_t cp = uw_decode(s + i, e - i, &len);
        uint8_t t[4];
        size_t tl = cg_utf8_put(t, cp);
        if (k + tl > CG_CLUSTER_MAX)
            break;
        memcpy(out->buf + k, t, tl);
        k += tl;
    }
    if (i < e) {
        size_t ne = uw_next(&o, out->buf, k, 0, &cw);
        if (ne < k)
            k = ne;
        if (cw != 1 && cw != 2)
            return 0;
        w = cw;
    }
    out->b = out->buf;
    out->n = k;
    out->width = (int)w;
    return 1;
}

int cg_write_cluster(cg_grid_t* g, int x, int y, const uint8_t* b, size_t n, int width, const ansi_style_t* st, unsigned link)
{
    cg_cell_t *row = cg_row(g, y), cell;
    uint32_t val = 0;
    size_t len = 0;
    int p, ext = 0;
    memset(&cell, 0, sizeof cell);
    if (n == 1 && b[0] == ' ' && width == 1)
        val = 0;
    else {
        uint32_t cp = uw_decode(b, n, &len);
        if (len == n)
            val = cp;
        else
            ext = 1;
    }
    if (ext) {
        int r = ext_alloc(g, b, n, &val);
        if (r)
            return r;
        val |= CG_EXT;
    }
    for (p = x; p < x + width; p++) {
        const cg_cell_t* c = &row[p];
        if (c->width == 0 && p == x && p > 0)
            blank_keep(g, &row[p - 1]);
        if (c->width == 2 && p == x + width - 1 && p + 1 < g->w)
            blank_keep(g, &row[p + 1]);
    }
    for (p = x; p < x + width; p++)
        ext_release(g, &row[p]);
    cell.g = val;
    cell.fg = cg_color_norm(st->fg);
    cell.bg = cg_color_norm(st->bg);
    cell.ul = cg_color_norm(st->ul);
    cell.attrs = (uint16_t)st->attrs;
    cell.link = (uint16_t)link;
    cell.width = (uint8_t)width;
    row[x] = cell;
    if (width == 2) {
        cell.g = 0;
        cell.width = 0;
        row[x + 1] = cell;
    }
    cg_mark(g, y, x, x + width);
    return 0;
}

static int put_blank(cg_grid_t* g, int x, int y, const ansi_style_t* st, unsigned link)
{
    static const uint8_t sp = ' ';
    return cg_write_cluster(g, x, y, &sp, 1, 1, st, link);
}

static int clip_of(const cg_grid_t* g, const cg_rect_t* clip, int* x0, int* y0, int* x1, int* y1)
{
    *x0 = 0;
    *y0 = 0;
    *x1 = g->w;
    *y1 = g->h;
    if (clip) {
        int64_t cx1 = (int64_t)clip->x + clip->w, cy1 = (int64_t)clip->y + clip->h;
        if (clip->w < 0 || clip->h < 0)
            return CG_E_RANGE;
        if (clip->x > *x0)
            *x0 = clip->x;
        if (clip->y > *y0)
            *y0 = clip->y;
        if (cx1 < *x1)
            *x1 = (int)cx1;
        if (cy1 < *y1)
            *y1 = (int)cy1;
    }
    return 0;
}

int cg_put(cg_grid_t* g, int x, int y, const uint8_t* s, size_t n, const ansi_style_t* st, unsigned link, const cg_rect_t* clip, int* next)
{
    ansi_style_t zero;
    int x0, y0, x1, y1, col = x, r;
    size_t pos = 0;
    cg_cluster_t k;
    if (n > CG_TEXT_MAX || x < -CG_POS_MAX || x > CG_POS_MAX || y < -CG_POS_MAX || y > CG_POS_MAX || link > g->lk_n)
        return CG_E_RANGE;
    if (!cg_style_ok(st))
        return CG_E_INVAL;
    if (!st) {
        memset(&zero, 0, sizeof zero);
        st = &zero;
    }
    r = clip_of(g, clip, &x0, &y0, &x1, &y1);
    if (r)
        return r;
    while (pos < n) {
        if (!cg_cluster_next(g, s, n, &pos, &k))
            continue;
        if (y >= y0 && y < y1 && col < x1 && col + k.width > x0) {
            if (col >= x0 && col + k.width <= x1)
                r = cg_write_cluster(g, col, y, k.b, k.n, k.width, st, link);
            else {
                int a = col < x0 ? x0 : col, e = col + k.width > x1 ? x1 : col + k.width;
                for (r = 0; a < e && !r; a++)
                    r = put_blank(g, a, y, st, link);
            }
            if (r)
                return r;
        }
        col += k.width;
    }
    *next = col;
    return 0;
}

int cg_fill(cg_grid_t* g, cg_rect_t rc, const uint8_t* s, size_t n, const ansi_style_t* st, unsigned link)
{
    ansi_style_t zero;
    cg_cluster_t k;
    size_t pos = 0;
    int x0, y0, x1, y1, y, r = 0, found = 0;
    static const uint8_t sp = ' ';
    if (n > CG_TEXT_MAX || link > g->lk_n)
        return CG_E_RANGE;
    if (!cg_style_ok(st))
        return CG_E_INVAL;
    if (!st) {
        memset(&zero, 0, sizeof zero);
        st = &zero;
    }
    if (n) {
        while (pos < n && !found)
            found = cg_cluster_next(g, s, n, &pos, &k);
        if (!found)
            return CG_E_INVAL;
    } else {
        k.b = &sp;
        k.n = 1;
        k.width = 1;
    }
    if (rc.w < 0 || rc.h < 0 || rc.x < -CG_POS_MAX || rc.x > CG_POS_MAX || rc.y < -CG_POS_MAX || rc.y > CG_POS_MAX)
        return CG_E_RANGE;
    x0 = rc.x < 0 ? 0 : rc.x;
    y0 = rc.y < 0 ? 0 : rc.y;
    x1 = (int64_t)rc.x + rc.w > g->w ? g->w : rc.x + rc.w;
    y1 = (int64_t)rc.y + rc.h > g->h ? g->h : rc.y + rc.h;
    for (y = y0; y < y1 && !r; y++) {
        int col = rc.x < x0 ? rc.x + (x0 - rc.x) / k.width * k.width : rc.x;
        while (col < x1 && !r) {
            int a = col < x0 ? x0 : col, e = col + k.width > x1 ? x1 : col + k.width;
            if (col >= x0 && col + k.width <= x1)
                r = cg_write_cluster(g, col, y, k.b, k.n, k.width, st, link);
            else
                for (; a < e && !r; a++)
                    r = put_blank(g, a, y, st, link);
            col += k.width;
        }
    }
    return r;
}

int cg_get(const cg_grid_t* g, int x, int y, cg_view_t* v)
{
    const cg_cell_t* c;
    if (x < 0 || y < 0 || x >= g->w || y >= g->h)
        return CG_E_RANGE;
    c = cg_row(g, y) + x;
    v->text = cg_cell_text(g, c, v->buf, &v->len);
    v->width = c->width;
    cg_cell_style(c, &v->style);
    v->link = c->link;
    return 0;
}

ptrdiff_t cg_row_text(const cg_grid_t* g, int y, char* out, size_t cap)
{
    size_t total = 0;
    int x;
    const cg_cell_t* row;
    uint8_t tmp[4];
    if (y < 0 || y >= g->h)
        return CG_E_RANGE;
    row = cg_row(g, y);
    for (x = 0; x < g->w; x++) {
        size_t n;
        const uint8_t* t = cg_cell_text(g, &row[x], tmp, &n);
        if (total + n <= cap && out)
            memcpy(out + total, t, n);
        total += n;
    }
    return (ptrdiff_t)total;
}

static int layer_cmp(const void* a, const void* b)
{
    const cg_layer_t *const *p = (const cg_layer_t* const*)a, *const *q = (const cg_layer_t* const*)b;
    if ((*p)->z != (*q)->z)
        return (*p)->z < (*q)->z ? -1 : 1;
    return *p < *q ? -1 : *p > *q ? 1 : 0;
}

static int transparent(const cg_cell_t* c)
{
    return c->g == 0 && c->width == 1 && c->link == 0 && c->bg.kind == 0 && !(c->attrs & CG_ATTR_VISIBLE_BLANK);
}

static int blit(cg_grid_t* dst, const cg_layer_t* l)
{
    const cg_grid_t* s = l->grid;
    cg_rect_t sr = l->src;
    uint16_t* map = NULL;
    int sx0, sy0, sx1, sy1, x, y, r = 0;
    uint32_t epoch = dst->gc_epoch;
    if (sr.w == 0 && sr.h == 0) {
        sr.x = sr.y = 0;
        sr.w = s->w;
        sr.h = s->h;
    }
    if (sr.w < 0 || sr.h < 0 || l->x < -CG_POS_MAX || l->x > CG_POS_MAX || l->y < -CG_POS_MAX || l->y > CG_POS_MAX)
        return CG_E_RANGE;
    sx0 = sr.x < 0 ? 0 : sr.x;
    sy0 = sr.y < 0 ? 0 : sr.y;
    sx1 = (int64_t)sr.x + sr.w > s->w ? s->w : sr.x + sr.w;
    sy1 = (int64_t)sr.y + sr.h > s->h ? s->h : sr.y + sr.h;
    if (s->lk_n) {
        map = (uint16_t*)cg_mem(dst->alloc, NULL, ((size_t)s->lk_n + 1) * 2);
        if (!map)
            return CG_E_NOMEM;
        memset(map, 0, ((size_t)s->lk_n + 1) * 2);
    }
    for (y = sy0; y < sy1 && !r; y++) {
        int dy = l->y + (y - sr.y);
        const cg_cell_t* row = cg_row(s, y);
        if (dy < 0 || dy >= dst->h)
            continue;
        for (x = sx0; x < sx1 && !r; x++) {
            const cg_cell_t* c = &row[x];
            int dx = l->x + (x - sr.x), width = c->width;
            ansi_style_t st;
            unsigned link = 0;
            uint8_t tmp[4];
            size_t n;
            const uint8_t* t;
            int blankit = 0;
            if (dst->gc_epoch != epoch && map) {
                memset(map, 0, ((size_t)s->lk_n + 1) * 2);
                epoch = dst->gc_epoch;
            }
            if (width == 0 && x != sx0 && dx != 0)
                continue;
            if (width == 0 || (width == 2 && x + 1 >= sx1))
                blankit = 1;
            if (!l->opaque && transparent(c))
                continue;
            if (dx < 0 || dx >= dst->w)
                continue;
            cg_cell_style(c, &st);
            if (c->link && map && c->link <= s->lk_n) {
                if (!map[c->link]) {
                    int id = cg_link_xlate(dst, s, c->link, NULL);
                    if (id < 0) {
                        r = id;
                        break;
                    }
                    map[c->link] = (uint16_t)id;
                }
                link = map[c->link];
            }
            if (blankit) {
                r = put_blank(dst, dx, dy, &st, link);
                continue;
            }
            if (width == 2 && dx + 1 >= dst->w) {
                r = put_blank(dst, dx, dy, &st, link);
                continue;
            }
            t = cg_cell_text(s, c, tmp, &n);
            r = cg_write_cluster(dst, dx, dy, t, n, width, &st, link);
        }
    }
    (void)cg_mem(dst->alloc, map, 0);
    return r;
}

int cg_composite(cg_grid_t* dst, const cg_layer_t* layers, size_t n)
{
    const cg_layer_t** ord;
    size_t i;
    int r = 0;
    if (n > 1u << 20)
        return CG_E_RANGE;
    for (i = 0; i < n; i++)
        if (!layers[i].grid || layers[i].grid == dst)
            return CG_E_INVAL;
    ord = (const cg_layer_t**)cg_mem(dst->alloc, NULL, n ? n * sizeof *ord : 1);
    if (!ord)
        return CG_E_NOMEM;
    for (i = 0; i < n; i++)
        ord[i] = &layers[i];
    qsort(ord, n, sizeof *ord, layer_cmp);
    for (i = 0; i < n && !r; i++)
        r = blit(dst, ord[i]);
    (void)cg_mem(dst->alloc, ord, 0);
    return r;
}

int cg_grid_copy(cg_grid_t** out, const cg_grid_t* src)
{
    cg_cfg_t cfg;
    cg_grid_t* g;
    uint32_t i;
    int r;
    cfg.ambiguous = src->amb;
    cfg.alloc = src->alloc;
    r = cg_grid_new(&g, &cfg, src->w, src->h);
    *out = NULL;
    if (r)
        return r;
    memcpy(g->c, src->c, src->n * sizeof(cg_cell_t));
    if (src->h)
        memcpy(g->ry, src->ry, (size_t)src->h * 2);
    if (src->ext_n) {
        g->ext = (cg_ext_t*)gmem(g, NULL, (size_t)src->ext_n * sizeof(cg_ext_t));
        if (!g->ext) {
            cg_grid_free(g);
            return CG_E_NOMEM;
        }
        memcpy(g->ext, src->ext, (size_t)src->ext_n * sizeof(cg_ext_t));
        g->ext_n = g->ext_cap = src->ext_n;
        g->ext_free = src->ext_free;
        g->ext_live = src->ext_live;
    }
    for (i = 0; i < src->lk_n; i++) {
        const cg_linkrec_t* q = &src->lk[i];
        const char* sl[2];
        sl[0] = q->scheme;
        sl[1] = NULL;
        r = cg_link(g, (const uint8_t*)q->uri, q->un, (const uint8_t*)q->id, q->idn, sl);
        if (r < 0) {
            cg_grid_free(g);
            return r;
        }
    }
    damage_all(g);
    *out = g;
    return 0;
}

static int color_canon(ansi_color_t c)
{
    ansi_color_t n = cg_color_norm(c);
    return n.kind == c.kind && n.a == c.a && n.b == c.b && n.c == c.c;
}

int cg_check(const cg_grid_t* g)
{
    uint32_t live = 0;
    int x, y;
    for (y = 0; y < g->h; y++) {
        const cg_cell_t* row = cg_row(g, y);
        for (x = 0; x < g->w; x++) {
            const cg_cell_t* c = &row[x];
            if (c->width > 2)
                return 1;
            if (c->width == 2 && (x + 1 >= g->w || row[x + 1].width != 0 || row[x + 1].g != 0 || row[x + 1].attrs != c->attrs || row[x + 1].link != c->link || !cg_cell_style_eq(&row[x + 1], c)))
                return 2;
            if (c->width == 0 && (x == 0 || row[x - 1].width != 2 || c->g != 0))
                return 3;
            if (c->g == 0 && c->width == 2)
                return 4;
            if (c->g & CG_EXT) {
                uint32_t s = c->g & ~CG_EXT;
                if (s >= g->ext_n || g->ext[s].len < 2 || g->ext[s].len > CG_CLUSTER_MAX)
                    return 5;
                live++;
            } else if (c->g > 0x10FFFF || (c->g >= 0xD800 && c->g <= 0xDFFF))
                return 6;
            if (c->fg.kind > 2 || c->bg.kind > 2 || c->ul.kind > 2 || !color_canon(c->fg) || !color_canon(c->bg) || !color_canon(c->ul))
                return 7;
            if ((c->attrs & ~CG_ATTR_OK) || ((c->attrs & ANSI_UL_MASK) >> ANSI_UL_SHIFT) > ANSI_UL_DASHED)
                return 8;
            if (c->link > g->lk_n)
                return 9;
            if (c->pad[0] | c->pad[1] | c->pad[2])
                return 10;
        }
        if (g->dlo[y] <= g->dhi[y] && g->dlo[y] != g->dhi[y] && g->dhi[y] > g->w)
            return 11;
    }
    if (live != g->ext_live)
        return 12;
    return 0;
}

int cg_equal(const cg_grid_t* a, const cg_grid_t* b, const ansi_profile_t* pr)
{
    size_t i;
    if (a->w != b->w || a->h != b->h)
        return 0;
    for (i = 0; i < a->n; i++) {
        size_t s_ = i % (size_t)a->w;
        cg_cell_t x = cg_row(a, (int)(i / (size_t)a->w))[s_], y = cg_row(b, (int)(i / (size_t)a->w))[s_];
        if (pr) {
            ansi_style_t s = cg_quant(&(ansi_style_t) { x.fg, x.bg, x.ul, x.attrs }, pr), t = cg_quant(&(ansi_style_t) { y.fg, y.bg, y.ul, y.attrs }, pr);
            x.fg = s.fg;
            x.bg = s.bg;
            x.ul = s.ul;
            x.attrs = (uint16_t)s.attrs;
            y.fg = t.fg;
            y.bg = t.bg;
            y.ul = t.ul;
            y.attrs = (uint16_t)t.attrs;
        }
        if (!cg_cell_same(a, &x, b, &y))
            return 0;
    }
    return 1;
}

void cg_damage_clear(cg_grid_t* g)
{
    g->dgen++;
    damage_none(g);
}

void cg_grid_reset_blank(cg_grid_t* g)
{
    (void)cg_clear(g, NULL);
    damage_none(g);
}

int cg_row_copy(cg_grid_t* dst, int y, const cg_grid_t* src)
{
    cg_cell_t* d = cg_row(dst, y);
    const cg_cell_t* s = cg_row(src, y);
    int x;
    if (!dst->ext_live && !src->ext_live && !src->lk_n) {
        memcpy(d, s, (size_t)dst->w * sizeof(cg_cell_t));
        return 0;
    }
    for (x = 0; x < dst->w; x++) {
        cg_cell_t c = s[x];
        uint32_t slot = 0;
        if (c.g & CG_EXT) {
            const cg_ext_t* e = &src->ext[c.g & ~CG_EXT];
            int r = ext_alloc(dst, e->b, e->len, &slot);
            if (r)
                return r;
            c.g = slot | CG_EXT;
        }
        if (c.link) {
            int id = cg_link_xlate(dst, src, c.link, NULL);
            if (id < 0) {
                ext_release(dst, &c);
                return id;
            }
            c.link = (uint16_t)id;
        }
        ext_release(dst, &d[x]);
        d[x] = c;
    }
    return 0;
}

void cg_blank_cell(cg_grid_t* g, cg_cell_t* c)
{
    blank_keep(g, c);
}

static void rows_flip(uint16_t* a, uint16_t* e)
{
    while (a < --e) {
        uint16_t t = *a;
        *a++ = *e;
        *e = t;
    }
}

void cg_scroll_rows(cg_grid_t* g, int top, int bottom, int n, const ansi_style_t* st)
{
    int hh = bottom - top + 1, k = n < 0 ? -n : n, y, x, out, left;
    cg_cell_t b = blank_cell(st);
    if (hh <= 0 || !k || !g->w)
        return;
    if (k > hh)
        k = hh;
    out = n > 0 ? top : bottom - k + 1;
    for (y = out; y < out + k; y++) {
        cg_cell_t* row = cg_row(g, y);
        for (x = 0; x < g->w; x++) {
            ext_release(g, &row[x]);
            row[x] = b;
        }
    }
    left = n > 0 ? k : hh - k;
    rows_flip(g->ry + top, g->ry + top + left);
    rows_flip(g->ry + top + left, g->ry + bottom + 1);
    rows_flip(g->ry + top, g->ry + bottom + 1);
    for (y = top; y <= bottom; y++) {
        g->dlo[y] = 0;
        g->dhi[y] = (uint16_t)g->w;
    }
}

void cg_shift_row(cg_grid_t* g, int y, int x, int n, const ansi_style_t* st)
{
    cg_cell_t* row = cg_row(g, y);
    cg_cell_t b = blank_cell(st);
    int k = n < 0 ? -n : n, i;
    if (x < 0 || x >= g->w || !k)
        return;
    if (k > g->w - x)
        k = g->w - x;
    if (n > 0) {
        for (i = g->w - k; i < g->w; i++)
            ext_release(g, &row[i]);
        memmove(row + x + k, row + x, (size_t)(g->w - x - k) * sizeof(cg_cell_t));
        for (i = x; i < x + k; i++)
            row[i] = b;
    } else {
        for (i = x; i < x + k; i++)
            ext_release(g, &row[i]);
        memmove(row + x, row + x + k, (size_t)(g->w - x - k) * sizeof(cg_cell_t));
        for (i = g->w - k; i < g->w; i++)
            row[i] = b;
    }
    for (i = 0; i < g->w; i++) {
        if (row[i].width == 2 && (i + 1 >= g->w || row[i + 1].width != 0))
            blank_keep(g, &row[i]);
        else if (row[i].width == 0 && (i == 0 || row[i - 1].width != 2))
            blank_keep(g, &row[i]);
    }
    g->dlo[y] = 0;
    g->dhi[y] = (uint16_t)g->w;
}

void cg_snap_save(const cg_grid_t* g, int x, int y, cg_snap_t* s)
{
    int x0 = x > 0 ? x - 1 : 0, x1 = x + 3 < g->w ? x + 3 : g->w, i;
    const cg_cell_t* row = cg_row(g, y);
    s->x0 = x0;
    s->y = y;
    s->n = x1 > x0 ? x1 - x0 : 0;
    for (i = 0; i < s->n; i++) {
        s->c[i] = row[x0 + i];
        s->len[i] = 0;
        if (row[x0 + i].g & CG_EXT) {
            const cg_ext_t* e = &g->ext[row[x0 + i].g & ~CG_EXT];
            s->len[i] = e->len;
            memcpy(s->b[i], e->b, e->len);
        }
    }
}

int cg_snap_restore(cg_grid_t* g, const cg_snap_t* s)
{
    cg_cell_t* row = cg_row(g, s->y) + s->x0;
    uint32_t slot[4];
    int i, k;
    for (i = 0; i < s->n; i++) {
        slot[i] = 0;
        if (s->len[i]) {
            int r = ext_alloc(g, s->b[i], s->len[i], &slot[i]);
            if (r) {
                for (k = 0; k < i; k++)
                    if (s->len[k])
                        ext_release(g, &(cg_cell_t) { .g = slot[k] | CG_EXT });
                return r;
            }
        }
    }
    for (i = 0; i < s->n; i++) {
        ext_release(g, &row[i]);
        row[i] = s->c[i];
        if (s->len[i])
            row[i].g = slot[i] | CG_EXT;
    }
    cg_mark(g, s->y, s->x0, s->x0 + s->n);
    return 0;
}
