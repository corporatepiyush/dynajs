#include "le-int.h"

static void* (*volatile le_memset_v)(void*, int, size_t) = memset;

void le_wipe(void* p, size_t n)
{
    if (p && n)
        le_memset_v(p, 0, n);
}

void* le_alloc(le_t* e, void* p, size_t n)
{
    if (e->c.alloc)
        return e->c.alloc(p, n);
    if (!n) {
        free(p);
        return NULL;
    }
    if (!p)
        return malloc(n);
    return realloc(p, n);
}

void le_free_buf(le_t* e, void* p, size_t n, int wipe)
{
    if (!p)
        return;
    if (wipe)
        le_wipe(p, n);
    (void)le_alloc(e, p, 0);
}

int le_grow(le_t* e, void** p, size_t* cap, size_t need, size_t esz)
{
    size_t nc = *cap ? *cap : 16;
    void* np;
    if (need <= *cap)
        return 0;
    while (nc < need) {
        if (nc > SIZE_MAX / 4 / esz)
            return -1;
        nc *= 2;
    }
    np = le_alloc(e, *p, nc * esz);
    if (!np)
        return -1;
    *p = np;
    *cap = nc;
    return 0;
}

size_t le_len(const le_t* e)
{
    return e->gap + (e->cap - e->gend);
}

void le_parts(const le_t* e, const uint8_t** a, size_t* na, const uint8_t** b, size_t* nb)
{
    *a = e->b;
    *na = e->gap;
    *b = e->b + e->gend;
    *nb = e->cap - e->gend;
}

size_t le_cursor(const le_t* e)
{
    return e->gap;
}

const uint8_t* le_at(const le_t* e, size_t pos, size_t* avail)
{
    if (pos < e->gap) {
        *avail = e->gap - pos;
        return e->b + pos;
    }
    *avail = le_len(e) - pos;
    return e->b + e->gend + (pos - e->gap);
}

int le_ensure(le_t* e, size_t need)
{
    size_t nc, rn;
    uint8_t* nb;
    if (need <= e->cap)
        return 0;
    nc = e->cap * 2;
    if (nc < need)
        nc = need;
    if (nc > e->c.max_bytes + LE_GAP_MIN && need <= e->c.max_bytes + LE_GAP_MIN)
        nc = e->c.max_bytes + LE_GAP_MIN;
    rn = e->cap - e->gend;
    if (e->secure) {
        nb = (uint8_t*)le_alloc(e, NULL, nc);
        if (!nb)
            return -1;
        memcpy(nb, e->b, e->gap);
        memcpy(nb + nc - rn, e->b + e->gend, rn);
        le_free_buf(e, e->b, e->cap, 1);
    } else {
        nb = (uint8_t*)le_alloc(e, e->b, nc);
        if (!nb)
            return -1;
        memmove(nb + nc - rn, nb + e->gend, rn);
    }
    e->b = nb;
    e->gend = nc - rn;
    e->cap = nc;
    return 0;
}

void le_gap_to(le_t* e, size_t pos)
{
    if (pos < e->gap) {
        size_t k = e->gap - pos;
        memmove(e->b + e->gend - k, e->b + pos, k);
        e->gend -= k;
        e->gap = pos;
    } else if (pos > e->gap) {
        size_t k = pos - e->gap;
        memmove(e->b + e->gap, e->b + e->gend, k);
        e->gap += k;
        e->gend += k;
    }
}

size_t le_sanitize(const uint8_t* s, size_t n, int multiline, uint8_t* out, size_t cap)
{
    size_t i = 0, o = 0, l;
    uint32_t cp;
    while (i < n) {
        uint8_t c = s[i];
        if (c >= 0x20 && c < 0x7f) {
            if (o < cap)
                out[o] = c;
            o++;
            i++;
            continue;
        }
        cp = uw_decode(s + i, n - i, &l);
        if (cp == '\r') {
            if (i + 1 < n && s[i + 1] == '\n')
                l = 2;
            cp = '\n';
        }
        if (cp == '\n' && !multiline)
            cp = ' ';
        if (cp < 0x20 && cp != '\n' && cp != '\t')
            cp = ' ';
        if (cp == 0x7f || (cp >= 0x80 && cp <= 0x9f))
            cp = ' ';
        if (cp < 0x80) {
            if (o < cap)
                out[o] = (uint8_t)cp;
            o++;
        } else if (cp == 0xFFFD && !(l == 3 && s[i] == 0xEF && s[i + 1] == 0xBF && s[i + 2] == 0xBD)) {
            if (o + 3 <= cap) {
                out[o] = 0xEF;
                out[o + 1] = 0xBF;
                out[o + 2] = 0xBD;
            }
            o += 3;
        } else {
            if (o + l <= cap)
                memcpy(out + o, s + i, l);
            o += l;
        }
        i += l;
    }
    return o;
}

static size_t undo_used(const le_t* e)
{
    return e->ua_n + e->ur_n * sizeof(le_urec);
}

void le_undo_reset(le_t* e)
{
    if (e->secure && e->ua)
        le_wipe(e->ua, e->ua_cap);
    e->ua_n = e->ur_n = e->ur_cur = 0;
    if (e->ua_cap > ((size_t)1 << 20)) {
        le_free_buf(e, e->ua, e->ua_cap, e->secure);
        e->ua = NULL;
        e->ua_cap = 0;
    }
}

static void undo_drop_oldest(le_t* e, size_t cost)
{
    size_t k = 0, freed = 0, target = e->c.undo_bytes / 2, base;
    while (k < e->ur_n && undo_used(e) - freed + cost > target) {
        freed += e->ur[k].ndel + e->ur[k].nins + sizeof(le_urec);
        k++;
    }
    if (!k)
        return;
    base = k < e->ur_n ? e->ur[k].off : e->ua_n;
    memmove(e->ua, e->ua + base, e->ua_n - base);
    e->ua_n -= base;
    memmove(e->ur, e->ur + k, (e->ur_n - k) * sizeof(le_urec));
    e->ur_n -= k;
    for (k = 0; k < e->ur_n; k++)
        e->ur[k].off -= base;
    e->ur_cur = e->ur_n;
}

static int undo_record(le_t* e, size_t pos, size_t ndel, const uint8_t* del, size_t nins, const uint8_t* ins, int kind, size_t cur0)
{
    size_t cost = ndel + nins + sizeof(le_urec);
    le_urec* r;
    e->ur_n = e->ur_cur;
    e->ua_n = e->ur_n ? e->ur[e->ur_n - 1].off + e->ur[e->ur_n - 1].ndel + e->ur[e->ur_n - 1].nins : 0;
    if (kind && kind == e->kprev && e->ur_n) {
        r = &e->ur[e->ur_n - 1];
        if (r->kind == kind && r->ndel + r->nins + ndel + nins <= LE_CHUNK_MAX) {
            if (kind == LE_KIND_TYPE && !r->ndel && !ndel && r->pos + r->nins == pos && !(r->nins && e->ua[r->off + r->nins - 1] == ' ' && ins[0] != ' ' && ins[0] != '\t')) {
                if (le_grow(e, (void**)&e->ua, &e->ua_cap, e->ua_n + nins, 1))
                    goto fail;
                if (nins)
                    memcpy(e->ua + e->ua_n, ins, nins);
                e->ua_n += nins;
                r->nins += nins;
                return 1;
            }
            if (kind == LE_KIND_DEL && !r->nins && !nins && r->pos == pos) {
                if (le_grow(e, (void**)&e->ua, &e->ua_cap, e->ua_n + ndel, 1))
                    goto fail;
                if (ndel)
                    memcpy(e->ua + e->ua_n, del, ndel);
                e->ua_n += ndel;
                r->ndel += ndel;
                return 1;
            }
            if (kind == LE_KIND_BS && !r->nins && !nins && pos + ndel == r->pos) {
                if (le_grow(e, (void**)&e->ua, &e->ua_cap, e->ua_n + ndel, 1))
                    goto fail;
                if (r->ndel)
                    memmove(e->ua + r->off + ndel, e->ua + r->off, r->ndel);
                if (ndel)
                    memcpy(e->ua + r->off, del, ndel);
                e->ua_n += ndel;
                r->ndel += ndel;
                r->pos = pos;
                return 1;
            }
        }
    }
    if (undo_used(e) + cost > e->c.undo_bytes && (cost <= e->c.undo_bytes || undo_used(e) > e->c.undo_bytes))
        undo_drop_oldest(e, cost);
    if (le_grow(e, (void**)&e->ur, &e->ur_cap, e->ur_n + 1, sizeof(le_urec)) || le_grow(e, (void**)&e->ua, &e->ua_cap, e->ua_n + ndel + nins, 1))
        goto fail;
    r = &e->ur[e->ur_n];
    r->pos = pos;
    r->ndel = ndel;
    r->nins = nins;
    r->off = e->ua_n;
    r->cur0 = cur0;
    r->cur1 = cur0;
    r->kind = (uint8_t)kind;
    if (ndel)
        memcpy(e->ua + e->ua_n, del, ndel);
    if (nins)
        memcpy(e->ua + e->ua_n + ndel, ins, nins);
    e->ua_n += ndel + nins;
    e->ur_n++;
    e->ur_cur = e->ur_n;
    return 1;
fail:
    le_undo_reset(e);
    return 0;
}

int le_edit(le_t* e, size_t pos, size_t ndel, const uint8_t* ins, size_t nins, int kind, int record)
{
    size_t len = le_len(e), cur0 = e->gap;
    int rec = 0;
    if (pos > len || ndel > len - pos || len - ndel + nins > e->c.max_bytes)
        return LE_E_ARG;
    if (le_ensure(e, len - ndel + nins + LE_GAP_MIN))
        return LE_E_NOMEM;
    le_gap_to(e, pos);
    if (record && e->c.undo_bytes)
        rec = undo_record(e, pos, ndel, e->b + e->gend, nins, ins, kind, cur0);
    e->nl = e->nl - le_count_lf(e->b + e->gend, ndel) + le_count_lf(ins, nins);
    if (e->secure)
        le_wipe(e->b + e->gend, ndel);
    e->gend += ndel;
    if (nins)
        memcpy(e->b + e->gap, ins, nins);
    e->gap += nins;
    le_fix_junction(e);
    if (rec)
        e->ur[e->ur_n - 1].cur1 = e->gap;
    e->knext = (uint8_t)kind;
    return 0;
}

int le_load(le_t* e, const uint8_t* s, size_t n, size_t cursor)
{
    if (n > e->c.max_bytes)
        return LE_E_ARG;
    if (le_ensure(e, n + LE_GAP_MIN))
        return LE_E_NOMEM;
    if (e->secure)
        le_wipe(e->b, e->cap);
    memcpy(e->b, s, n);
    e->nl = le_count_lf(s, n);
    e->gap = n;
    e->gend = e->cap;
    if (cursor > n)
        cursor = n;
    while (cursor < n && (e->b[cursor] & 0xC0) == 0x80)
        cursor++;
    le_gap_to(e, cursor);
    le_fix_junction(e);
    return 0;
}

static size_t clean_cap(size_t n)
{
    return n > SIZE_MAX / 4 ? SIZE_MAX : n * 3 + 8;
}

static size_t cut_clusters(const le_t* e, const uint8_t* s, size_t n, size_t allowed)
{
    size_t p = 0, l;
    if (n <= allowed)
        return n;
    while (p < n) {
        l = le_next_len(e, s + p, n - p);
        if (p + l > allowed)
            break;
        p += l;
    }
    return p;
}

static size_t input_cap(const le_t* e, size_t limit)
{
    size_t lim = limit < e->c.max_bytes ? limit : e->c.max_bytes;
    return 2 * lim + 8192;
}

int le_set(le_t* e, const uint8_t* s, size_t n, size_t cursor)
{
    uint8_t* t;
    size_t m, m0, cap, want = n, take = input_cap(e, e->c.max_bytes);
    int rc;
    if (e->busy || n > SIZE_MAX / 8)
        return LE_E_ARG;
    le_begin(e);
    if (n > take)
        n = take;
    cap = clean_cap(n);
    t = (uint8_t*)le_alloc(e, NULL, cap);
    if (!t)
        return LE_E_NOMEM;
    m = le_sanitize(s, n, (e->c.flags & LE_MULTILINE) != 0, t, cap);
    m0 = m;
    m = cut_clusters(e, t, m, e->c.max_bytes);
    le_hist_leave(e);
    le_search_end(e, 1);
    le_comp_reset(e);
    le_undo_reset(e);
    rc = le_load(e, t, m, cursor);
    le_free_buf(e, t, cap, e->secure);
    if (rc)
        return rc;
    return (int)(LE_EV_CHANGED | (want > n || m < m0 ? LE_EV_BELL : 0u));
}

int le_insert_clean(le_t* e, const uint8_t* s, size_t n, size_t limit, int kind)
{
    size_t room = e->c.max_bytes - le_len(e), allowed = room < limit ? room : limit, p;
    int rc;
    if (!n)
        return 0;
    p = cut_clusters(e, s, n, allowed);
    if (!p)
        return (int)LE_EV_BELL;
    rc = le_edit(e, e->gap, 0, s, p, kind, 1);
    if (rc)
        return rc;
    return (int)(LE_EV_CHANGED | (p < n ? LE_EV_BELL : 0u));
}

int le_insert_raw(le_t* e, const uint8_t* s, size_t n, size_t limit, int kind)
{
    uint8_t stack[256], *t = stack;
    size_t cap, m, want = n, take = input_cap(e, limit);
    int rc;
    if (n > SIZE_MAX / 8)
        return LE_E_ARG;
    if (e->s_on)
        le_search_end(e, 1);
    le_comp_reset(e);
    if (n > take)
        n = take;
    cap = clean_cap(n);
    if (cap > sizeof stack) {
        t = (uint8_t*)le_alloc(e, NULL, cap);
        if (!t)
            return LE_E_NOMEM;
    }
    m = le_sanitize(s, n, (e->c.flags & LE_MULTILINE) != 0, t, cap);
    rc = le_insert_clean(e, t, m, limit, kind);
    if (t != stack)
        le_free_buf(e, t, cap, e->secure);
    if (rc >= 0 && want > n)
        rc |= (int)LE_EV_BELL;
    return rc;
}

int le_insert(le_t* e, const uint8_t* s, size_t n)
{
    if (e->busy)
        return LE_E_ARG;
    le_begin(e);
    e->this_cmd = C_SELF;
    if (e->s_on) {
        unsigned ev = 0;
        int rc = le_search_text(e, s, n, &ev);
        return rc < 0 ? rc : (int)ev;
    }
    return le_insert_raw(e, s, n, e->c.max_bytes, LE_KIND_TYPE);
}

int le_paste(le_t* e, const uint8_t* s, size_t n)
{
    if (e->busy)
        return LE_E_ARG;
    le_begin(e);
    e->this_cmd = C_SELF;
    return le_insert_raw(e, s, n, e->c.max_paste, 0);
}

int le_undo(le_t* e)
{
    le_urec* r;
    int rc;
    if (!e->ur_cur)
        return 1;
    r = &e->ur[e->ur_cur - 1];
    rc = le_edit(e, r->pos, r->nins, e->ua + r->off, r->ndel, 0, 0);
    if (rc)
        return rc;
    e->ur_cur--;
    le_gap_to(e, r->cur0);
    e->knext = 0;
    return 0;
}

int le_redo(le_t* e)
{
    le_urec* r;
    int rc;
    if (e->ur_cur >= e->ur_n)
        return 1;
    r = &e->ur[e->ur_cur];
    rc = le_edit(e, r->pos, r->ndel, e->ua + r->off + r->ndel, r->nins, 0, 0);
    if (rc)
        return rc;
    e->ur_cur++;
    le_gap_to(e, r->cur1);
    e->knext = 0;
    return 0;
}

size_t le_undo_count(const le_t* e, size_t* redo)
{
    if (redo)
        *redo = e->ur_n - e->ur_cur;
    return e->ur_cur;
}

uint8_t* le_dup_range(le_t* e, size_t from, size_t to, size_t* n)
{
    uint8_t* t;
    size_t a, k = to - from;
    const uint8_t* p;
    t = (uint8_t*)le_alloc(e, NULL, k ? k : 1);
    if (!t)
        return NULL;
    p = le_at(e, from, &a);
    if (a >= k)
        memcpy(t, p, k);
    else {
        memcpy(t, p, a);
        memcpy(t + a, e->b + e->gend, k - a);
    }
    *n = k;
    return t;
}

void le_kill_free(le_t* e)
{
    size_t i;
    for (i = 0; i < e->kr_n; i++)
        le_free_buf(e, e->kr[i].p, e->kr[i].n, 1);
    le_free_buf(e, e->kr, 0, 0);
    e->kr = NULL;
    e->kr_n = e->kr_cap = e->kr_bytes = 0;
}

int le_kill_push(le_t* e, const uint8_t* s, size_t n, int forward, int append)
{
    uint8_t* p;
    size_t i;
    if (!e->c.kill_max || e->secure || !n || n > e->c.kill_bytes)
        return 0;
    if (append && e->kr_n) {
        le_blob* l = &e->kr[e->kr_n - 1];
        if (l->n + n <= e->c.kill_bytes) {
            p = (uint8_t*)le_alloc(e, l->p, l->n + n);
            if (!p)
                return LE_E_NOMEM;
            if (forward)
                memcpy(p + l->n, s, n);
            else {
                memmove(p + n, p, l->n);
                memcpy(p, s, n);
            }
            l->p = p;
            l->n += n;
            e->kr_bytes += n;
            return 0;
        }
    }
    while (e->kr_n && (e->kr_n >= e->c.kill_max || e->kr_bytes + n > e->c.kill_bytes)) {
        e->kr_bytes -= e->kr[0].n;
        le_free_buf(e, e->kr[0].p, e->kr[0].n, 1);
        e->kr_n--;
        for (i = 0; i < e->kr_n; i++)
            e->kr[i] = e->kr[i + 1];
    }
    if (le_grow(e, (void**)&e->kr, &e->kr_cap, e->kr_n + 1, sizeof(le_blob)))
        return LE_E_NOMEM;
    p = (uint8_t*)le_alloc(e, NULL, n);
    if (!p)
        return LE_E_NOMEM;
    memcpy(p, s, n);
    e->kr[e->kr_n].p = p;
    e->kr[e->kr_n].n = n;
    e->kr_n++;
    e->kr_bytes += n;
    return 0;
}

size_t le_kill_count(const le_t* e)
{
    return e->kr_n;
}

const uint8_t* le_kill_get(const le_t* e, size_t i, size_t* n)
{
    if (i >= e->kr_n)
        return NULL;
    *n = e->kr[i].n;
    return e->kr[i].p;
}

int le_yank(le_t* e)
{
    le_blob* k;
    size_t at = e->gap;
    int rc;
    if (!e->kr_n)
        return (int)LE_EV_BELL;
    e->y_idx = e->kr_n - 1;
    k = &e->kr[e->y_idx];
    rc = le_insert_clean(e, k->p, k->n, e->c.max_bytes, 0);
    if (rc < 0)
        return rc;
    e->y_start = at;
    e->y_len = e->gap - at;
    return rc;
}

int le_yank_pop(le_t* e)
{
    le_blob* k;
    int rc;
    if ((e->last_cmd != C_YANK && e->last_cmd != C_YANK_POP) || e->kr_n < 1)
        return (int)LE_EV_BELL;
    e->y_idx = (e->y_idx + e->kr_n - 1) % e->kr_n;
    k = &e->kr[e->y_idx];
    if (le_len(e) - e->y_len + k->n > e->c.max_bytes)
        return (int)LE_EV_BELL;
    rc = le_edit(e, e->y_start, e->y_len, k->p, k->n, 0, 1);
    if (rc)
        return rc;
    e->y_len = k->n;
    return (int)LE_EV_CHANGED;
}

void le_begin(le_t* e)
{
    e->last_cmd = e->this_cmd;
    e->this_cmd = C_NONE;
    e->kprev = e->knext;
    e->knext = 0;
}

void le_clear(le_t* e)
{
    if (e->busy)
        return;
    le_begin(e);
    if (e->secure)
        le_wipe(e->b, e->cap);
    e->gap = 0;
    e->nl = 0;
    e->gend = e->cap;
    if (e->cap > ((size_t)1 << 16)) {
        uint8_t* nb = (uint8_t*)le_alloc(e, NULL, 256);
        if (nb) {
            le_free_buf(e, e->b, e->cap, e->secure);
            e->b = nb;
            e->cap = e->gend = 256;
        }
    }
    le_undo_reset(e);
    le_search_end(e, 1);
    le_comp_reset(e);
    le_hist_leave(e);
    e->y_len = 0;
    e->goal_ok = 0;
}

le_t* le_new(const le_cfg_t* cfg)
{
    le_cfg_t c;
    le_t* e;
    void* (*al)(void*, size_t);
    memset(&c, 0, sizeof c);
    if (cfg)
        c = *cfg;
    if (!c.max_bytes)
        c.max_bytes = LE_MAX_BYTES_DEFAULT;
    if (!c.max_paste)
        c.max_paste = c.max_bytes;
    if (!c.undo_bytes)
        c.undo_bytes = (size_t)1 << 20;
    if (!c.kill_max)
        c.kill_max = 60;
    if (!c.kill_bytes)
        c.kill_bytes = (size_t)1 << 20;
    if (!c.hist_max)
        c.hist_max = 1000;
    if (!c.hist_bytes)
        c.hist_bytes = (size_t)16 << 20;
    if (!c.tab_width)
        c.tab_width = 8;
    if (!c.ambiguous)
        c.ambiguous = 1;
    if (c.max_bytes > LE_MAX_BYTES_LIMIT || c.max_paste > LE_MAX_BYTES_LIMIT || c.undo_bytes > ((size_t)1 << 30) || c.kill_max > 1024 || c.kill_bytes > ((size_t)1 << 30) || c.hist_max > LE_HIST_LIMIT || c.hist_bytes > ((size_t)1 << 30) || c.tab_width > 64 || c.ambiguous > 2 || c.dedupe > LE_DEDUPE_ALL || c.mask_len > 16)
        return NULL;
    if (c.mask_len && !c.mask)
        return NULL;
    al = c.alloc;
    if (al)
        e = (le_t*)al(NULL, sizeof *e);
    else
        e = (le_t*)malloc(sizeof *e);
    if (!e)
        return NULL;
    memset(e, 0, sizeof *e);
    e->c = c;
    e->secure = (c.flags & LE_PASSWORD) != 0;
    e->uo = uw_opts_default();
    e->uo.ambiguous = c.ambiguous;
    e->uo.tab = c.tab_width;
    e->uo.multiline = 1;
    if (e->secure) {
        e->c.undo_bytes = 0;
        e->c.kill_max = 0;
        e->c.complete = NULL;
    }
    e->cap = e->gend = 256;
    e->b = (uint8_t*)le_alloc(e, NULL, e->cap);
    e->mask = (uint8_t*)le_alloc(e, NULL, 3 * c.mask_len + 1);
    if (!e->b || !e->mask) {
        le_free(e);
        return NULL;
    }
    e->mask_len = le_sanitize((const uint8_t*)c.mask, c.mask_len, 0, e->mask, 3 * c.mask_len);
    if (e->mask_len > 16) {
        le_free(e);
        return NULL;
    }
    {
        uint64_t mw = 0;
        (void)uw_width(&e->uo, e->mask, e->mask_len, &mw);
        e->mask_w = (size_t)mw;
    }
    return e;
}

void le_free(le_t* e)
{
    void* (*al)(void*, size_t);
    if (!e)
        return;
    al = e->c.alloc;
    le_free_buf(e, e->b, e->cap, 1);
    le_free_buf(e, e->ua, e->ua_cap, 1);
    le_free_buf(e, e->ur, 0, 0);
    le_kill_free(e);
    le_hist_free(e);
    le_free_buf(e, e->sq, e->sq_cap, 1);
    le_free_buf(e, e->s_save, e->s_save_n, 1);
    le_free_buf(e, e->h_cur, e->h_cur_n, 1);
    le_free_buf(e, e->h_prefix, e->h_prefix_n, 1);
    le_free_buf(e, e->cb, e->cb_cap, 0);
    le_free_buf(e, e->cl, 0, 0);
    le_free_buf(e, e->c_orig, e->c_orig_n, 1);
    le_free_buf(e, e->rows, 0, 0);
    le_free_buf(e, e->disp, e->disp_cap, 0);
    le_free_buf(e, e->bind, 0, 0);
    le_free_buf(e, e->mask, 0, 0);
    if (al)
        al(e, 0);
    else
        free(e);
}
