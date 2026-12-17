#include "le-int.h"

int le_hist_init(le_t* e)
{
    (void)e;
    return 0;
}

size_t le_hist_count(const le_t* e)
{
    return e->he - e->hs;
}

const uint8_t* le_hist_get(const le_t* e, size_t i, size_t* n)
{
    if (i >= e->he - e->hs)
        return NULL;
    *n = e->hl[e->hs + i];
    return e->ha + e->ho[e->hs + i];
}

static uint32_t hash_bytes(const uint8_t* s, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ s[i]) * 16777619u;
    return h;
}

static void drop_saved(le_t* e)
{
    le_free_buf(e, e->h_cur, e->h_cur_n, 1);
    e->h_cur = NULL;
    e->h_cur_n = 0;
    e->h_cur_ok = 0;
    le_free_buf(e, e->h_prefix, e->h_prefix_n, 1);
    e->h_prefix = NULL;
    e->h_prefix_n = 0;
}

static size_t edit_find(const le_t* e, uint32_t id)
{
    size_t i;
    for (i = 0; i < e->hx_n && e->hx[i].id != id; i++)
        ;
    return i;
}

static void edit_drop(le_t* e, size_t i)
{
    e->hx_bytes -= e->hx[i].n;
    le_free_buf(e, e->hx[i].p, e->hx[i].n, 1);
    memmove(e->hx + i, e->hx + i + 1, (--e->hx_n - i) * sizeof *e->hx);
}

static void edits_clear(le_t* e)
{
    while (e->hx_n)
        edit_drop(e, e->hx_n - 1);
}

static int keep_edit(le_t* e)
{
    const uint8_t *a, *b, *t;
    size_t na, nb, tn, i, n, budget = e->c.hist_bytes > e->c.max_bytes ? e->c.hist_bytes : e->c.max_bytes;
    uint8_t* d;
    uint32_t id;
    if (e->h_pos >= le_hist_count(e))
        return 0;
    id = e->hid[e->hs + e->h_pos];
    t = e->ha + e->ho[e->hs + e->h_pos];
    tn = e->hl[e->hs + e->h_pos];
    le_parts(e, &a, &na, &b, &nb);
    i = edit_find(e, id);
    if (na + nb == tn && (!na || !memcmp(t, a, na)) && (!nb || !memcmp(t + na, b, nb))) {
        if (i < e->hx_n && e->h_view)
            edit_drop(e, i);
        return 0;
    }
    if (le_grow(e, (void**)&e->hx, &e->hx_cap, e->hx_n + 1, sizeof *e->hx))
        return LE_E_NOMEM;
    d = le_dup_range(e, 0, na + nb, &n);
    if (!d)
        return LE_E_NOMEM;
    if (i < e->hx_n)
        edit_drop(e, i);
    while (e->hx_n && e->hx_bytes + n > budget)
        edit_drop(e, 0);
    e->hx[e->hx_n].id = id;
    e->hx[e->hx_n].n = (uint32_t)n;
    e->hx[e->hx_n++].p = d;
    e->hx_bytes += n;
    return 0;
}

void le_hist_leave(le_t* e)
{
    e->h_pos = le_hist_count(e);
    drop_saved(e);
    edits_clear(e);
}

void le_hist_free(le_t* e)
{
    le_free_buf(e, e->ha, e->ha_cap, 1);
    le_free_buf(e, e->ho, 0, 0);
    le_free_buf(e, e->hl, 0, 0);
    le_free_buf(e, e->hh, 0, 0);
    le_free_buf(e, e->hid, 0, 0);
    le_free_buf(e, e->ht, 0, 0);
    edits_clear(e);
    le_free_buf(e, e->hx, 0, 0);
    e->hx = NULL;
    e->hx_cap = 0;
    e->ha = NULL;
    e->ho = NULL;
    e->hl = e->hh = e->hid = NULL;
    e->ht = NULL;
}

void le_hist_clear(le_t* e)
{
    if (e->busy)
        return;
    le_search_end(e, 1);
    e->hs = e->he = 0;
    e->ha_n = e->ha_dead = e->h_bytes = 0;
    e->ht_used = 0;
    if (e->ht)
        memset(e->ht, 0, e->ht_cap * sizeof *e->ht);
    e->next_id = 0;
    le_hist_leave(e);
}

static int ht_rebuild(le_t* e)
{
    size_t cnt = e->he - e->hs, nc = 64, i, j;
    uint64_t* t;
    while (nc < cnt * 4)
        nc *= 2;
    t = (uint64_t*)le_alloc(e, NULL, nc * sizeof *t);
    if (!t)
        return -1;
    memset(t, 0, nc * sizeof *t);
    for (i = e->hs; i < e->he; i++) {
        j = e->hh[i] & (nc - 1);
        while (t[j])
            j = (j + 1) & (nc - 1);
        t[j] = ((uint64_t)e->hh[i] << 32) | e->hid[i];
    }
    le_free_buf(e, e->ht, 0, 0);
    e->ht = t;
    e->ht_cap = nc;
    e->ht_used = cnt;
    return 0;
}

static size_t id_index(const le_t* e, uint32_t id)
{
    size_t lo = e->hs, hi = e->he;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (e->hid[m] < id)
            lo = m + 1;
        else
            hi = m;
    }
    return lo < e->he && e->hid[lo] == id ? lo : SIZE_MAX;
}

static size_t ht_find(const le_t* e, uint32_t h, const uint8_t* s, size_t n)
{
    size_t j;
    if (!e->ht)
        return SIZE_MAX;
    j = h & (e->ht_cap - 1);
    while (e->ht[j]) {
        if ((uint32_t)(e->ht[j] >> 32) == h) {
            size_t i = id_index(e, (uint32_t)e->ht[j]);
            if (i != SIZE_MAX && e->hl[i] == n && !memcmp(e->ha + e->ho[i], s, n))
                return i;
        }
        j = (j + 1) & (e->ht_cap - 1);
    }
    return SIZE_MAX;
}

static void remove_at(le_t* e, size_t i)
{
    size_t k = e->he - i - 1;
    e->h_bytes -= e->hl[i];
    e->ha_dead += e->hl[i];
    memmove(e->ho + i, e->ho + i + 1, k * sizeof *e->ho);
    memmove(e->hl + i, e->hl + i + 1, k * sizeof *e->hl);
    memmove(e->hh + i, e->hh + i + 1, k * sizeof *e->hh);
    memmove(e->hid + i, e->hid + i + 1, k * sizeof *e->hid);
    e->he--;
}

static void compact_arena(le_t* e)
{
    size_t i, o = 0;
    for (i = e->hs; i < e->he; i++) {
        memmove(e->ha + o, e->ha + e->ho[i], e->hl[i]);
        e->ho[i] = o;
        o += e->hl[i];
    }
    e->ha_n = o;
    e->ha_dead = 0;
}

static int reserve_slots(le_t* e)
{
    size_t cnt;
    if (e->he < e->hcap)
        return 0;
    if (e->hs > e->hcap / 2) {
        cnt = e->he - e->hs;
        memmove(e->ho, e->ho + e->hs, cnt * sizeof *e->ho);
        memmove(e->hl, e->hl + e->hs, cnt * sizeof *e->hl);
        memmove(e->hh, e->hh + e->hs, cnt * sizeof *e->hh);
        memmove(e->hid, e->hid + e->hs, cnt * sizeof *e->hid);
        e->hs = 0;
        e->he = cnt;
        return 0;
    }
    {
        size_t nc = e->hcap ? e->hcap * 2 : 64;
        size_t* ho = (size_t*)le_alloc(e, e->ho, nc * sizeof *ho);
        uint32_t *hl, *hh, *hid;
        if (!ho)
            return -1;
        e->ho = ho;
        hl = (uint32_t*)le_alloc(e, e->hl, nc * sizeof *hl);
        if (!hl)
            return -1;
        e->hl = hl;
        hh = (uint32_t*)le_alloc(e, e->hh, nc * sizeof *hh);
        if (!hh)
            return -1;
        e->hh = hh;
        hid = (uint32_t*)le_alloc(e, e->hid, nc * sizeof *hid);
        if (!hid)
            return -1;
        e->hid = hid;
        e->hcap = nc;
    }
    return 0;
}

static int reserve_arena(le_t* e, size_t n)
{
    if (e->ha_n + n <= e->ha_cap)
        return 0;
    if (e->ha_dead > e->ha_n / 2 && e->ha_dead >= 4096)
        compact_arena(e);
    return le_grow(e, (void**)&e->ha, &e->ha_cap, e->ha_n + n, 1);
}

int le_hist_add(le_t* e, const uint8_t* s, size_t n)
{
    uint8_t stack[256], *t = stack;
    size_t cap, m, i, dup;
    uint32_t h;
    int rc = 0;
    if (e->busy || n > SIZE_MAX / 8)
        return LE_E_ARG;
    if (e->secure || !n || e->c.hist_max == 0)
        return 1;
    if (n > e->c.max_bytes * 2 + 8192)
        return LE_E_ARG;
    cap = n > SIZE_MAX / 4 ? SIZE_MAX : n * 3 + 8;
    if (cap > sizeof stack) {
        t = (uint8_t*)le_alloc(e, NULL, cap);
        if (!t)
            return LE_E_NOMEM;
    }
    m = le_sanitize(s, n, (e->c.flags & LE_MULTILINE) != 0, t, cap);
    if (!m || m > e->c.max_bytes || m > e->c.hist_bytes || ((e->c.flags & LE_HIST_IGNORE_SPACE) && t[0] == ' ')) {
        rc = m > e->c.max_bytes ? LE_E_ARG : 1;
        goto done;
    }
    h = hash_bytes(t, m);
    if (e->c.dedupe == LE_DEDUPE_CONSECUTIVE && e->he > e->hs && e->hl[e->he - 1] == m && !memcmp(e->ha + e->ho[e->he - 1], t, m)) {
        rc = 1;
        goto done;
    }
    if (e->c.dedupe == LE_DEDUPE_ALL && (dup = ht_find(e, h, t, m)) != SIZE_MAX)
        remove_at(e, dup);
    if (reserve_slots(e) || reserve_arena(e, m)) {
        rc = LE_E_NOMEM;
        goto done;
    }
    if (e->next_id == 0xFFFFFFF0u) {
        for (i = e->hs; i < e->he; i++)
            e->hid[i] = (uint32_t)(i - e->hs + 1);
        e->next_id = (uint32_t)(e->he - e->hs);
        e->ht_cap = 0;
        edits_clear(e);
        if (ht_rebuild(e)) {
            rc = LE_E_NOMEM;
            goto done;
        }
    }
    if (e->c.dedupe == LE_DEDUPE_ALL && (!e->ht || (e->ht_used + 1) * 2 > e->ht_cap) && ht_rebuild(e)) {
        rc = LE_E_NOMEM;
        goto done;
    }
    memcpy(e->ha + e->ha_n, t, m);
    e->ho[e->he] = e->ha_n;
    e->hl[e->he] = (uint32_t)m;
    e->hh[e->he] = h;
    e->hid[e->he] = ++e->next_id;
    e->ha_n += m;
    e->h_bytes += m;
    e->he++;
    if (e->ht) {
        size_t j = h & (e->ht_cap - 1);
        while (e->ht[j])
            j = (j + 1) & (e->ht_cap - 1);
        e->ht[j] = ((uint64_t)h << 32) | e->hid[e->he - 1];
        e->ht_used++;
    }
    while (e->he - e->hs > e->c.hist_max || e->h_bytes > e->c.hist_bytes) {
        e->h_bytes -= e->hl[e->hs];
        e->ha_dead += e->hl[e->hs];
        e->hs++;
    }
    if (e->he == e->hs) {
        e->ha_n = e->ha_dead = 0;
    }
done:
    if (t != stack)
        le_free_buf(e, t, cap, 1);
    if (!rc)
        le_hist_leave(e);
    return rc;
}

static int load_entry(le_t* e, size_t i, size_t cursor)
{
    int rc = le_load(e, e->ha + e->ho[e->hs + i], e->hl[e->hs + i], cursor);
    if (rc)
        return rc;
    le_undo_reset(e);
    le_comp_reset(e);
    return 0;
}

static int save_current(le_t* e)
{
    size_t n;
    uint8_t* t;
    t = le_dup_range(e, 0, le_len(e), &n);
    if (!t)
        return LE_E_NOMEM;
    le_free_buf(e, e->h_cur, e->h_cur_n, 1);
    e->h_cur = t;
    e->h_cur_n = n;
    e->h_cur_cur = e->gap;
    e->h_cur_ok = 1;
    return 0;
}

static int goto_pos(le_t* e, size_t pos, size_t cursor)
{
    size_t cnt = le_hist_count(e);
    int rc;
    size_t i;
    rc = keep_edit(e);
    if (rc)
        return rc;
    if (pos >= cnt) {
        if (!e->h_cur_ok) {
            e->h_pos = cnt;
            return 0;
        }
        rc = le_load(e, e->h_cur, e->h_cur_n, e->h_cur_cur);
        if (rc)
            return rc;
        le_undo_reset(e);
        le_comp_reset(e);
        e->h_pos = cnt;
        return 0;
    }
    if (e->h_pos >= cnt) {
        rc = save_current(e);
        if (rc)
            return rc;
    }
    i = edit_find(e, e->hid[e->hs + pos]);
    if (i < e->hx_n) {
        rc = le_load(e, e->hx[i].p, e->hx[i].n, cursor);
        if (!rc) {
            le_undo_reset(e);
            le_comp_reset(e);
        }
    } else
        rc = load_entry(e, pos, cursor);
    if (rc)
        return rc;
    e->h_pos = pos;
    e->h_view = 1;
    return 0;
}

int le_hist_prev(le_t* e)
{
    size_t cnt = le_hist_count(e);
    int rc;
    if (!cnt || e->h_pos == 0)
        return (int)LE_EV_BELL;
    rc = goto_pos(e, e->h_pos > cnt ? cnt - 1 : e->h_pos - 1, SIZE_MAX);
    return rc ? rc : (int)LE_EV_CHANGED;
}

int le_hist_next(le_t* e)
{
    size_t cnt = le_hist_count(e);
    int rc;
    if (e->h_pos >= cnt)
        return (int)LE_EV_BELL;
    rc = goto_pos(e, e->h_pos + 1, SIZE_MAX);
    return rc ? rc : (int)LE_EV_CHANGED;
}

int le_hist_edge(le_t* e, int last)
{
    size_t cnt = le_hist_count(e);
    int rc;
    if (!cnt || (last && e->h_pos >= cnt) || (!last && e->h_pos == 0))
        return (int)LE_EV_BELL;
    rc = goto_pos(e, last ? cnt : 0, SIZE_MAX);
    return rc ? rc : (int)LE_EV_CHANGED;
}

int le_hist_prefix(le_t* e, int back)
{
    size_t cnt = le_hist_count(e), i, acc = 0, pl;
    int rc;
    if (e->last_cmd != C_HSEARCH_BACK && e->last_cmd != C_HSEARCH_FWD) {
        le_free_buf(e, e->h_prefix, e->h_prefix_n, 1);
        e->h_prefix = le_dup_range(e, 0, e->gap, &e->h_prefix_n);
        if (!e->h_prefix) {
            e->h_prefix_n = 0;
            return LE_E_NOMEM;
        }
    }
    pl = e->h_prefix_n;
    if (back) {
        for (i = e->h_pos > cnt ? cnt : e->h_pos; i-- > 0;) {
            if (le_poll(e, &acc, e->hl[e->hs + i] + 64))
                return LE_E_INTR;
            if (e->hl[e->hs + i] >= pl && !memcmp(e->ha + e->ho[e->hs + i], e->h_prefix, pl))
                break;
        }
        if (i == SIZE_MAX)
            return (int)LE_EV_BELL;
    } else {
        for (i = e->h_pos + 1; i < cnt; i++) {
            if (le_poll(e, &acc, e->hl[e->hs + i] + 64))
                return LE_E_INTR;
            if (e->hl[e->hs + i] >= pl && !memcmp(e->ha + e->ho[e->hs + i], e->h_prefix, pl))
                break;
        }
        if (e->h_pos >= cnt)
            return (int)LE_EV_BELL;
        if (i >= cnt)
            i = cnt;
    }
    rc = goto_pos(e, i, pl);
    return rc ? rc : (int)LE_EV_CHANGED;
}

static size_t find_sub(const uint8_t* h, size_t hn, const uint8_t* q, size_t qn)
{
    size_t i;
    if (qn > hn)
        return SIZE_MAX;
    for (i = 0; i + qn <= hn; i++) {
        const uint8_t* p = (const uint8_t*)memchr(h + i, q[0], hn - qn - i + 1);
        if (!p)
            return SIZE_MAX;
        i = (size_t)(p - h);
        if (!memcmp(p, q, qn))
            return i;
    }
    return SIZE_MAX;
}

int le_search_start(le_t* e, int back)
{
    size_t n;
    uint8_t* t;
    if (e->secure)
        return (int)LE_EV_BELL;
    if (keep_edit(e))
        return LE_E_NOMEM;
    t = le_dup_range(e, 0, le_len(e), &n);
    if (!t)
        return LE_E_NOMEM;
    if (e->h_pos >= le_hist_count(e))
        e->h_cur_ok = 0;
    e->s_view = e->h_view;
    le_free_buf(e, e->s_save, e->s_save_n, 1);
    e->s_save = t;
    e->s_save_n = n;
    e->s_save_cur = e->gap;
    e->s_h0 = e->h_pos;
    e->s_save_ok = 1;
    e->s_on = 1;
    e->s_back = (uint8_t)back;
    e->s_fail = 0;
    e->sq_n = 0;
    e->s_pos = e->h_pos;
    return 0;
}

void le_search_end(le_t* e, int keep)
{
    if (!e->s_on)
        return;
    e->s_on = 0;
    if (!keep) {
        (void)le_load(e, e->s_save, e->s_save_n, e->s_save_cur);
        e->h_pos = e->s_h0;
        e->h_view = e->s_view;
        if (e->h_pos >= le_hist_count(e))
            drop_saved(e);
        le_undo_reset(e);
    } else if (e->s_pos < le_hist_count(e))
        e->h_pos = e->s_pos;
    le_free_buf(e, e->s_save, e->s_save_n, 1);
    e->s_save = NULL;
    e->s_save_n = 0;
    e->s_save_ok = 0;
    if (e->sq)
        le_wipe(e->sq, e->sq_n);
    e->sq_n = 0;
    e->s_fail = 0;
}

static int search_from(le_t* e, size_t from, int back, int inclusive, unsigned* ev)
{
    size_t cnt = le_hist_count(e), i, acc = 0, at = SIZE_MAX, start;
    int rc;
    if (!e->sq_n)
        return 0;
    if (back) {
        start = from > cnt ? cnt : from;
        if (!inclusive) {
            if (!start) {
                e->s_fail = 1;
                return 0;
            }
            start--;
        } else if (start >= cnt) {
            if (!cnt) {
                e->s_fail = 1;
                return 0;
            }
            start = cnt - 1;
        }
        for (i = start + 1; i-- > 0;) {
            if (le_poll(e, &acc, e->hl[e->hs + i] + 64))
                return LE_E_INTR;
            at = find_sub(e->ha + e->ho[e->hs + i], e->hl[e->hs + i], e->sq, e->sq_n);
            if (at != SIZE_MAX)
                break;
        }
        if (at == SIZE_MAX) {
            e->s_fail = 1;
            return 0;
        }
    } else {
        start = from >= cnt ? cnt : from + (inclusive ? 0 : 1);
        for (i = start; i < cnt; i++) {
            if (le_poll(e, &acc, e->hl[e->hs + i] + 64))
                return LE_E_INTR;
            at = find_sub(e->ha + e->ho[e->hs + i], e->hl[e->hs + i], e->sq, e->sq_n);
            if (at != SIZE_MAX)
                break;
        }
        if (i >= cnt) {
            e->s_fail = 1;
            return 0;
        }
    }
    if (!e->h_cur_ok) {
        le_free_buf(e, e->h_cur, e->h_cur_n, 1);
        e->h_cur_n = 0;
        e->h_cur = (uint8_t*)le_alloc(e, NULL, e->s_save_n ? e->s_save_n : 1);
        if (!e->h_cur)
            return LE_E_NOMEM;
        memcpy(e->h_cur, e->s_save, e->s_save_n);
        e->h_cur_n = e->s_save_n;
        e->h_cur_cur = e->s_save_cur;
        e->h_cur_ok = 1;
    }
    rc = load_entry(e, i, at);
    if (rc)
        return rc;
    e->h_view = 0;
    e->s_pos = i;
    e->s_fail = 0;
    *ev |= LE_EV_CHANGED;
    return 0;
}

int le_search_key(le_t* e, const le_keyspec* k, int cmd, unsigned* ev)
{
    int rc;
    if (cmd == C_ISEARCH_BACK || cmd == C_ISEARCH_FWD) {
        e->s_back = cmd == C_ISEARCH_BACK;
        rc = search_from(e, e->s_pos, e->s_back, 0, ev);
        return rc < 0 ? rc : 1;
    }
    if (cmd == C_ABORT || k->base == KB_ESC) {
        le_search_end(e, 0);
        *ev |= LE_EV_CHANGED;
        return 1;
    }
    if (cmd == C_BACK_DEL_CHAR) {
        if (e->sq_n) {
            e->sq_n = le_prev_start(e, e->sq, e->sq_n);
            if (!e->sq_n)
                e->s_fail = 0;
            else {
                rc = search_from(e, e->s_pos, e->s_back, 1, ev);
                if (rc < 0)
                    return rc;
            }
        }
        return 1;
    }
    if (cmd == C_SELF) {
        rc = le_search_text(e, k->text, k->ntext, ev);
        return rc < 0 ? rc : 1;
    }
    le_search_end(e, 1);
    return 0;
}

int le_search_text(le_t* e, const uint8_t* s, size_t n, unsigned* ev)
{
    uint8_t stack[128], *t = stack;
    size_t cap, m;
    int rc;
    if (!n)
        return 0;
    if (n > 4096)
        n = 4096;
    cap = n * 3 + 8;
    if (cap > sizeof stack) {
        t = (uint8_t*)le_alloc(e, NULL, cap);
        if (!t)
            return LE_E_NOMEM;
    }
    m = le_sanitize(s, n, 0, t, cap);
    if (e->sq_n + m > 4096) {
        *ev |= LE_EV_BELL;
        rc = 0;
    } else if (le_grow(e, (void**)&e->sq, &e->sq_cap, e->sq_n + m, 1))
        rc = LE_E_NOMEM;
    else {
        memcpy(e->sq + e->sq_n, t, m);
        e->sq_n += m;
        rc = search_from(e, e->s_pos, e->s_back, 1, ev);
    }
    if (t != stack)
        le_free_buf(e, t, cap, 0);
    return rc;
}

int le_accept(le_t* e)
{
    uint8_t* t;
    size_t n;
    int rc;
    if (e->busy)
        return LE_E_ARG;
    if (le_len(e) && !e->secure) {
        t = le_dup_range(e, 0, le_len(e), &n);
        if (!t)
            return LE_E_NOMEM;
        rc = le_hist_add(e, t, n);
        le_free_buf(e, t, n ? n : 1, 1);
        if (rc == LE_E_NOMEM)
            return rc;
    }
    le_clear(e);
    return 0;
}
