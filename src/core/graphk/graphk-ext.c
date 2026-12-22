#include "graphk-int.h"

static inline int gk_stop(const dyn_gk_ctl_t* ctl, uint32_t* steps)
{
    return ctl && ctl->stop && !((*steps)++ & 4095u) && ctl->stop(ctl->ud);
}

dyn_graph_t* dyn_gk_transpose_graph(const dyn_graph_t* g)
{
    dyn_graph_t* r;
    uint32_t *cnt = NULL, u, i;
    r = dyn_gk_new(g->directed, g->weighted);
    if (!r)
        return NULL;
    if (g->n == 0)
        return r;
    r->adj = (dyn_adj_t*)calloc(g->n, sizeof(dyn_adj_t));
    cnt = (uint32_t*)calloc(g->n, sizeof(uint32_t));
    if (!r->adj || !cnt) {
        free(cnt);
        dyn_gk_free(r);
        return NULL;
    }
    r->n = r->cap = g->n;
    r->m = g->m;
    r->typed = g->typed;
    for (u = 0; u < g->n; u++) {
        const dyn_adj_t* a = &g->adj[u];
        for (i = 0; i < a->n; i++)
            cnt[(uint32_t)a->e[i].to]++;
    }
    for (u = 0; u < g->n; u++) {
        if (cnt[u]) {
            r->adj[u].e = (dyn_edge_t*)malloc((size_t)cnt[u] * sizeof(dyn_edge_t));
            if (!r->adj[u].e) {
                free(cnt);
                dyn_gk_free(r);
                return NULL;
            }
            r->adj[u].cap = cnt[u];
        }
    }
    free(cnt);
    for (u = 0; u < g->n; u++) {
        const dyn_adj_t* a = &g->adj[u];
        for (i = 0; i < a->n; i++) {
            uint32_t v = (uint32_t)a->e[i].to;
            dyn_adj_t* rv = &r->adj[v];
            rv->e[rv->n].to = (int)u;
            rv->e[rv->n].t = a->e[i].t;
            rv->e[rv->n].w = a->e[i].w;
            rv->n++;
        }
    }
    return r;
}

void dyn_gk_degrees(const dyn_graph_t* g, int32_t* in_deg, int32_t* out_deg)
{
    uint32_t u, i;
    if (g->n == 0)
        return;
    memset(in_deg, 0, (size_t)g->n * sizeof(int32_t));
    for (u = 0; u < g->n; u++) {
        const dyn_adj_t* a = &g->adj[u];
        out_deg[u] = (int32_t)a->n;
        for (i = 0; i < a->n; i++)
            in_deg[(uint32_t)a->e[i].to]++;
    }
}

dyn_graph_t* dyn_gk_subgraph(const dyn_graph_t* g, const uint32_t* nodes, uint32_t nnodes, uint32_t mask, int relabel)
{
    dyn_graph_t* sub;
    uint32_t *map = NULL, i, u, nnew = 0;
    sub = dyn_gk_new(g->directed, g->weighted);
    if (!sub)
        return NULL;
    if (g->n == 0)
        return sub;
    map = (uint32_t*)malloc((size_t)g->n * sizeof(uint32_t));
    if (!map) {
        dyn_gk_free(sub);
        return NULL;
    }
    memset(map, 0xFF, (size_t)g->n * sizeof(uint32_t));
    for (i = 0; i < nnodes; i++) {
        uint32_t v = nodes[i];
        if (v < g->n && map[v] == UINT32_MAX)
            map[v] = relabel ? nnew++ : v;
    }
    if (!relabel) {
        if (dyn_gk_ensure(sub, g->n - 1) < 0) {
            free(map);
            dyn_gk_free(sub);
            return NULL;
        }
    } else if (nnew > 0) {
        if (dyn_gk_ensure(sub, nnew - 1) < 0) {
            free(map);
            dyn_gk_free(sub);
            return NULL;
        }
    }
    for (u = 0; u < g->n; u++) {
        uint32_t mu = map[u];
        const dyn_adj_t* a;
        if (mu == UINT32_MAX)
            continue;
        a = &g->adj[u];
        for (i = 0; i < a->n; i++) {
            uint32_t v = (uint32_t)a->e[i].to;
            uint32_t mv = map[v];
            if (mv == UINT32_MAX)
                continue;
            if (((mask >> a->e[i].t) & 1u) == 0)
                continue;
            if (!g->directed && u > v)
                continue;
            if (dyn_gk_add_edge_typed(sub, mu, mv, a->e[i].w, a->e[i].t) < 0) {
                free(map);
                dyn_gk_free(sub);
                return NULL;
            }
        }
    }
    free(map);
    return sub;
}

int dyn_gk_condensation(const dyn_graph_t* g, dyn_graph_t** dag_out, int32_t* comp_out, int32_t** sizes_out, uint32_t* ncomp_out)
{
    dyn_gk_csr_t c;
    dyn_graph_t* dag = NULL;
    int32_t* sizes = NULL;
    uint32_t *head = NULL, *next = NULL, *stamp = NULL;
    uint32_t nc = 0, u, ci, e;
    int rc;
    *dag_out = NULL;
    *sizes_out = NULL;
    *ncomp_out = 0;
    rc = dyn_gk_csr_of_graph(g, 0, &c);
    if (rc < 0)
        return rc;
    rc = dyn_gk_scc(&c, comp_out, &nc);
    if (rc < 0) {
        dyn_gk_csr_free(&c);
        return rc;
    }
    for (u = 0; u < g->n; u++)
        comp_out[u] = (int32_t)(nc - 1u - (uint32_t)comp_out[u]);
    dag = dyn_gk_new(1, 0);
    sizes = (int32_t*)calloc(nc ? nc : 1, sizeof(int32_t));
    if (!dag || !sizes) {
        rc = DYN_GK_E_OOM;
        goto fail;
    }
    if (nc > 0 && dyn_gk_ensure(dag, nc - 1) < 0) {
        rc = DYN_GK_E_OOM;
        goto fail;
    }
    head = (uint32_t*)malloc((size_t)(nc ? nc : 1) * sizeof(uint32_t));
    next = (uint32_t*)malloc((size_t)(g->n ? g->n : 1) * sizeof(uint32_t));
    stamp = (uint32_t*)calloc(nc ? nc : 1, sizeof(uint32_t));
    if (!head || !next || !stamp) {
        rc = DYN_GK_E_OOM;
        goto fail;
    }
    memset(head, 0xFF, (size_t)(nc ? nc : 1) * sizeof(uint32_t));
    for (u = g->n; u-- > 0;) {
        uint32_t cu = (uint32_t)comp_out[u];
        sizes[cu]++;
        next[u] = head[cu];
        head[cu] = u;
    }
    for (ci = 0; ci < nc; ci++) {
        uint32_t cur_stamp = ci + 1;
        stamp[ci] = cur_stamp;
        for (u = head[ci]; u != UINT32_MAX; u = next[u]) {
            for (e = c.off[u]; e < c.off[u + 1]; e++) {
                uint32_t cv = (uint32_t)comp_out[c.tgt[e]];
                if (stamp[cv] != cur_stamp) {
                    stamp[cv] = cur_stamp;
                    if (dyn_gk_add_edge(dag, ci, cv, 1.0) < 0) {
                        rc = DYN_GK_E_OOM;
                        goto fail;
                    }
                }
            }
        }
    }
    free(head);
    free(next);
    free(stamp);
    dyn_gk_csr_free(&c);
    *dag_out = dag;
    *sizes_out = sizes;
    *ncomp_out = nc;
    return DYN_GK_OK;
fail:
    free(head);
    free(next);
    free(stamp);
    free(sizes);
    dyn_gk_free(dag);
    dyn_gk_csr_free(&c);
    return rc;
}

static uint32_t gk_dom_eval(uint32_t v, uint32_t* ancestor, uint32_t* label, const uint32_t* semi, uint32_t* cstk)
{
    uint32_t sp = 0, x = v;
    if (ancestor[v] == UINT32_MAX)
        return v;
    while (ancestor[ancestor[x]] != UINT32_MAX) {
        cstk[sp++] = x;
        x = ancestor[x];
    }
    while (sp > 0) {
        uint32_t cur = cstk[--sp];
        uint32_t anc = ancestor[cur];
        if (semi[label[anc]] < semi[label[cur]])
            label[cur] = label[anc];
        ancestor[cur] = ancestor[anc];
    }
    return label[v];
}

int dyn_gk_dominators(const dyn_gk_csr_t* g, uint32_t entry, int32_t* idom, const dyn_gk_ctl_t* ctl)
{
    uint32_t n = g->n, i, N = 0, sp = 0, steps = 0;
    uint32_t *slab = NULL, *dfn, *vertex, *parent, *cur, *stk;
    uint32_t *semi, *ancestor, *label, *dom, *bhead, *bnext, *cstk;
    dyn_gk_csr_t rev;
    int rc = DYN_GK_OK;
    memset(&rev, 0, sizeof(rev));
    for (i = 0; i < n; i++)
        idom[i] = -1;
    if (entry >= n)
        return DYN_GK_E_BAD_INPUT;
    if (n <= 1)
        return DYN_GK_OK;
    rc = dyn_gk_csr_transpose(g, 0, &rev);
    if (rc < 0)
        return rc;
    slab = (uint32_t*)malloc(((size_t)n * 12u + 1u) * sizeof(uint32_t));
    if (!slab) {
        rc = DYN_GK_E_OOM;
        goto done;
    }
    dfn = slab;
    memset(dfn, 0, (size_t)n * sizeof(uint32_t));
    vertex = dfn + n;
    parent = vertex + n + 1;
    cur = parent + n;
    stk = cur + n;
    semi = stk + n;
    ancestor = semi + n;
    label = ancestor + n;
    dom = label + n;
    bhead = dom + n;
    bnext = bhead + n;
    cstk = bnext + n;
    dfn[entry] = ++N;
    vertex[N] = entry;
    parent[entry] = UINT32_MAX;
    cur[entry] = g->off[entry];
    stk[sp++] = entry;
    while (sp > 0) {
        uint32_t v = stk[sp - 1];
        if (gk_stop(ctl, &steps)) {
            rc = DYN_GK_E_CANCELLED;
            goto done;
        }
        if (cur[v] < g->off[v + 1]) {
            uint32_t w = g->tgt[cur[v]++];
            if (!dfn[w]) {
                dfn[w] = ++N;
                vertex[N] = w;
                parent[w] = v;
                cur[w] = g->off[w];
                stk[sp++] = w;
            }
        } else {
            sp--;
        }
    }
    for (i = 1; i <= N; i++) {
        uint32_t v = vertex[i];
        semi[v] = i;
        ancestor[v] = UINT32_MAX;
        label[v] = v;
        dom[v] = UINT32_MAX;
        bhead[v] = UINT32_MAX;
        bnext[v] = UINT32_MAX;
    }
    for (i = N; i >= 2; i--) {
        uint32_t w = vertex[i], p = parent[w], e, bv;
        if (gk_stop(ctl, &steps)) {
            rc = DYN_GK_E_CANCELLED;
            goto done;
        }
        for (e = rev.off[w]; e < rev.off[w + 1]; e++) {
            uint32_t v = rev.tgt[e];
            if (dfn[v]) {
                uint32_t u = gk_dom_eval(v, ancestor, label, semi, cstk);
                if (semi[u] < semi[w])
                    semi[w] = semi[u];
            }
        }
        {
            uint32_t sw = vertex[semi[w]];
            bnext[w] = bhead[sw];
            bhead[sw] = w;
        }
        ancestor[w] = p;
        bv = bhead[p];
        bhead[p] = UINT32_MAX;
        while (bv != UINT32_MAX) {
            uint32_t nxt = bnext[bv];
            uint32_t u = gk_dom_eval(bv, ancestor, label, semi, cstk);
            dom[bv] = (semi[u] < semi[bv]) ? u : p;
            bv = nxt;
        }
    }
    for (i = 2; i <= N; i++) {
        uint32_t w = vertex[i];
        if (dom[w] != vertex[semi[w]])
            dom[w] = dom[dom[w]];
        idom[w] = (int32_t)dom[w];
    }
done:
    dyn_gk_csr_free(&rev);
    free(slab);
    return rc;
}

static int gk_i32_push(int32_t** buf, uint32_t* len, uint32_t* cap, int32_t v)
{
    if (*len == *cap) {
        uint32_t nc = *cap ? (*cap <= (UINT32_MAX >> 1) ? (*cap << 1) : UINT32_MAX) : 64u;
        int32_t* nb;
        if (nc <= *len)
            return 0;
        nb = (int32_t*)realloc(*buf, (size_t)nc * sizeof(int32_t));
        if (!nb)
            return 0;
        *buf = nb;
        *cap = nc;
    }
    (*buf)[(*len)++] = v;
    return 1;
}

int dyn_gk_bridges(const dyn_gk_csr_t* s, int32_t** out, uint32_t* npairs, const dyn_gk_ctl_t* ctl)
{
    uint32_t n = s->n, r, timer = 0, steps = 0, len = 0, cap = 0;
    uint32_t *slab = NULL, *disc, *low, *par, *cur, *stk;
    uint8_t* seen_par;
    int32_t* buf = NULL;
    int rc = DYN_GK_OK;
    *out = NULL;
    *npairs = 0;
    if (n == 0)
        return DYN_GK_OK;
    slab = (uint32_t*)malloc((size_t)n * 5u * sizeof(uint32_t) + (size_t)n);
    if (!slab)
        return DYN_GK_E_OOM;
    disc = slab;
    low = disc + n;
    par = low + n;
    cur = par + n;
    stk = cur + n;
    seen_par = (uint8_t*)(stk + n);
    memset(disc, 0, (size_t)n * sizeof(uint32_t));
    memset(seen_par, 0, n);
    for (r = 0; r < n; r++) {
        uint32_t sp = 0;
        if (disc[r])
            continue;
        disc[r] = low[r] = ++timer;
        par[r] = UINT32_MAX;
        cur[r] = s->off[r];
        stk[sp++] = r;
        while (sp > 0) {
            uint32_t v = stk[sp - 1];
            if (gk_stop(ctl, &steps)) {
                rc = DYN_GK_E_CANCELLED;
                goto fail;
            }
            if (cur[v] < s->off[v + 1]) {
                uint32_t w = s->tgt[cur[v]++];
                if (w == v)
                    continue;
                if (w == par[v] && !seen_par[v]) {
                    seen_par[v] = 1;
                    continue;
                }
                if (!disc[w]) {
                    disc[w] = low[w] = ++timer;
                    par[w] = v;
                    cur[w] = s->off[w];
                    stk[sp++] = w;
                } else if (disc[w] < low[v]) {
                    low[v] = disc[w];
                }
            } else {
                sp--;
                if (sp > 0) {
                    uint32_t p = stk[sp - 1];
                    if (low[v] < low[p])
                        low[p] = low[v];
                    if (low[v] > disc[p]) {
                        int32_t a = (int32_t)(p < v ? p : v);
                        int32_t b = (int32_t)(p < v ? v : p);
                        if (!gk_i32_push(&buf, &len, &cap, a) || !gk_i32_push(&buf, &len, &cap, b)) {
                            rc = DYN_GK_E_OOM;
                            goto fail;
                        }
                    }
                }
            }
        }
    }
    *out = buf;
    *npairs = len >> 1;
    buf = NULL;
fail:
    free(buf);
    free(slab);
    return rc;
}

int dyn_gk_articulation_points(const dyn_gk_csr_t* s, int32_t** out, uint32_t* count, const dyn_gk_ctl_t* ctl)
{
    uint32_t n = s->n, r, timer = 0, steps = 0, cnt = 0, i;
    uint32_t *slab = NULL, *disc, *low, *par, *cur, *stk, *ch;
    uint8_t *seen_par, *is_ap;
    int32_t* buf = NULL;
    int rc = DYN_GK_OK;
    *out = NULL;
    *count = 0;
    if (n == 0)
        return DYN_GK_OK;
    slab = (uint32_t*)malloc((size_t)n * 6u * sizeof(uint32_t) + (size_t)n * 2u);
    if (!slab)
        return DYN_GK_E_OOM;
    disc = slab;
    low = disc + n;
    par = low + n;
    cur = par + n;
    stk = cur + n;
    ch = stk + n;
    seen_par = (uint8_t*)(ch + n);
    is_ap = seen_par + n;
    memset(disc, 0, (size_t)n * sizeof(uint32_t));
    memset(ch, 0, (size_t)n * sizeof(uint32_t));
    memset(seen_par, 0, (size_t)n * 2u);
    for (r = 0; r < n; r++) {
        uint32_t sp = 0;
        if (disc[r])
            continue;
        disc[r] = low[r] = ++timer;
        par[r] = UINT32_MAX;
        cur[r] = s->off[r];
        stk[sp++] = r;
        while (sp > 0) {
            uint32_t v = stk[sp - 1];
            if (gk_stop(ctl, &steps)) {
                rc = DYN_GK_E_CANCELLED;
                goto fail;
            }
            if (cur[v] < s->off[v + 1]) {
                uint32_t w = s->tgt[cur[v]++];
                if (w == v)
                    continue;
                if (w == par[v] && !seen_par[v]) {
                    seen_par[v] = 1;
                    continue;
                }
                if (!disc[w]) {
                    ch[v]++;
                    disc[w] = low[w] = ++timer;
                    par[w] = v;
                    cur[w] = s->off[w];
                    stk[sp++] = w;
                } else if (disc[w] < low[v]) {
                    low[v] = disc[w];
                }
            } else {
                sp--;
                if (sp > 0) {
                    uint32_t p = stk[sp - 1];
                    if (low[v] < low[p])
                        low[p] = low[v];
                    if (par[p] != UINT32_MAX && low[v] >= disc[p])
                        is_ap[p] = 1;
                } else if (ch[v] >= 2) {
                    is_ap[v] = 1;
                }
            }
        }
    }
    for (i = 0; i < n; i++)
        cnt += is_ap[i];
    if (cnt > 0) {
        uint32_t at = 0;
        buf = (int32_t*)malloc((size_t)cnt * sizeof(int32_t));
        if (!buf) {
            rc = DYN_GK_E_OOM;
            goto fail;
        }
        for (i = 0; i < n; i++)
            if (is_ap[i])
                buf[at++] = (int32_t)i;
    }
    *out = buf;
    *count = cnt;
    buf = NULL;
fail:
    free(buf);
    free(slab);
    return rc;
}

int dyn_gk_find_cycle(const dyn_gk_csr_t* g, int directed, int32_t** out, uint32_t* len, const dyn_gk_ctl_t* ctl)
{
    uint32_t n = g->n, r, steps = 0;
    uint32_t *slab = NULL, *par, *cur, *stk;
    uint8_t *col, *seen_par;
    int32_t* buf = NULL;
    int rc = DYN_GK_OK;
    *out = NULL;
    *len = 0;
    if (n == 0)
        return DYN_GK_OK;
    slab = (uint32_t*)malloc((size_t)n * 3u * sizeof(uint32_t) + (size_t)n * 2u);
    if (!slab)
        return DYN_GK_E_OOM;
    par = slab;
    cur = par + n;
    stk = cur + n;
    col = (uint8_t*)(stk + n);
    seen_par = col + n;
    memset(col, 0, (size_t)n * 2u);
    for (r = 0; r < n; r++) {
        uint32_t sp = 0;
        if (col[r])
            continue;
        col[r] = 1;
        par[r] = UINT32_MAX;
        cur[r] = g->off[r];
        stk[sp++] = r;
        while (sp > 0) {
            uint32_t v = stk[sp - 1];
            if (gk_stop(ctl, &steps)) {
                rc = DYN_GK_E_CANCELLED;
                goto fail;
            }
            if (cur[v] < g->off[v + 1]) {
                uint32_t w = g->tgt[cur[v]++];
                if (w == v) {
                    buf = (int32_t*)malloc(sizeof(int32_t));
                    if (!buf) {
                        rc = DYN_GK_E_OOM;
                        goto fail;
                    }
                    buf[0] = (int32_t)v;
                    *out = buf;
                    *len = 1;
                    buf = NULL;
                    goto fail;
                }
                if (!directed && w == par[v] && !seen_par[v]) {
                    seen_par[v] = 1;
                    continue;
                }
                if (col[w] == 0) {
                    col[w] = 1;
                    par[w] = v;
                    cur[w] = g->off[w];
                    stk[sp++] = w;
                } else if (col[w] == 1) {
                    uint32_t clen = 1, x = v, idx;
                    while (x != w && x != UINT32_MAX) {
                        clen++;
                        x = par[x];
                    }
                    buf = (int32_t*)malloc((size_t)clen * sizeof(int32_t));
                    if (!buf) {
                        rc = DYN_GK_E_OOM;
                        goto fail;
                    }
                    idx = clen;
                    x = v;
                    while (idx > 0) {
                        buf[--idx] = (int32_t)x;
                        if (x == w)
                            break;
                        x = par[x];
                    }
                    *out = buf;
                    *len = clen;
                    buf = NULL;
                    goto fail;
                }
            } else {
                col[v] = 2;
                sp--;
            }
        }
    }
fail:
    free(buf);
    free(slab);
    return rc;
}

void dyn_gk_cycles_free(dyn_gk_cycles_t* c)
{
    if (!c)
        return;
    free(c->data);
    free(c->off);
    c->data = NULL;
    c->off = NULL;
    c->count = 0;
}

static int gk_cycles_emit(dyn_gk_cycles_t* out, uint32_t* dlen, uint32_t* dcap, uint32_t* ocap, const uint32_t* path, uint32_t plen)
{
    if (out->count + 1 >= *ocap) {
        uint32_t nc = *ocap ? (*ocap <= (UINT32_MAX >> 1) ? (*ocap << 1) : UINT32_MAX) : 64u;
        uint32_t* no;
        if (nc <= out->count + 1)
            return 0;
        no = (uint32_t*)realloc(out->off, (size_t)nc * sizeof(uint32_t));
        if (!no)
            return 0;
        out->off = no;
        *ocap = nc;
    }
    if (plen > UINT32_MAX - *dlen)
        return 0;
    while (*dlen + plen > *dcap) {
        uint32_t nc = *dcap ? (*dcap <= (UINT32_MAX >> 1) ? (*dcap << 1) : UINT32_MAX) : 256u;
        uint32_t* nd;
        if (nc < *dlen + plen)
            nc = *dlen + plen;
        nd = (uint32_t*)realloc(out->data, (size_t)nc * sizeof(uint32_t));
        if (!nd)
            return 0;
        out->data = nd;
        *dcap = nc;
    }
    memcpy(out->data + *dlen, path, (size_t)plen * sizeof(uint32_t));
    *dlen += plen;
    out->count++;
    out->off[out->count] = *dlen;
    return 1;
}

static int gk_csr_simple(const dyn_gk_csr_t* g, dyn_gk_csr_t* sg, uint8_t* has_loop)
{
    uint32_t n = g->n, u, e, total = 0;
    uint32_t* stamp;
    memset(sg, 0, sizeof(*sg));
    if (n == 0)
        return DYN_GK_OK;
    stamp = (uint32_t*)calloc(n, sizeof(uint32_t));
    if (!stamp)
        return DYN_GK_E_OOM;
    for (u = 0; u < n; u++) {
        uint32_t st = u + 1;
        for (e = g->off[u]; e < g->off[u + 1]; e++) {
            uint32_t v = g->tgt[e];
            if (v == u) {
                has_loop[u] = 1;
                continue;
            }
            if (stamp[v] != st) {
                stamp[v] = st;
                total++;
            }
        }
    }
    if (dyn_gk_csr_alloc(sg, n, total, 0) < 0) {
        free(stamp);
        return DYN_GK_E_OOM;
    }
    memset(stamp, 0, (size_t)n * sizeof(uint32_t));
    total = 0;
    for (u = 0; u < n; u++) {
        uint32_t st = u + 1;
        sg->off[u] = total;
        for (e = g->off[u]; e < g->off[u + 1]; e++) {
            uint32_t v = g->tgt[e];
            if (v == u)
                continue;
            if (stamp[v] != st) {
                stamp[v] = st;
                sg->tgt[total++] = v;
            }
        }
    }
    sg->off[n] = total;
    free(stamp);
    return DYN_GK_OK;
}

int dyn_gk_simple_cycles(const dyn_gk_csr_t* g, int directed, uint32_t max_len, uint32_t limit, dyn_gk_cycles_t* out, const dyn_gk_ctl_t* ctl)
{
    uint32_t n = g->n, s, dlen = 0, dcap = 0, ocap = 0, steps = 0;
    dyn_gk_csr_t sg, rev;
    uint32_t *slab = NULL, *dist, *q, *path, *cur;
    uint8_t *has_loop, *in_path;
    int rc = DYN_GK_OK;
    memset(out, 0, sizeof(*out));
    memset(&sg, 0, sizeof(sg));
    memset(&rev, 0, sizeof(rev));
    if (n == 0 || max_len == 0 || limit == 0)
        return DYN_GK_OK;
    if (max_len > n)
        max_len = n;
    out->off = (uint32_t*)malloc(64u * sizeof(uint32_t));
    if (!out->off)
        return DYN_GK_E_OOM;
    ocap = 64u;
    out->off[0] = 0;
    slab = (uint32_t*)malloc((size_t)n * 4u * sizeof(uint32_t) + (size_t)n * 2u);
    if (!slab) {
        rc = DYN_GK_E_OOM;
        goto fail;
    }
    dist = slab;
    q = dist + n;
    path = q + n;
    cur = path + n;
    has_loop = (uint8_t*)(cur + n);
    in_path = has_loop + n;
    memset(dist, 0xFF, (size_t)n * sizeof(uint32_t));
    memset(has_loop, 0, (size_t)n * 2u);
    rc = gk_csr_simple(g, &sg, has_loop);
    if (rc < 0)
        goto fail;
    rc = dyn_gk_csr_transpose(&sg, 0, &rev);
    if (rc < 0)
        goto fail;
    for (s = 0; s < n && out->count < limit; s++) {
        uint32_t qh = 0, qt = 0, sp, e;
        if (gk_stop(ctl, &steps)) {
            rc = DYN_GK_E_CANCELLED;
            goto fail;
        }
        if (has_loop[s]) {
            if (!gk_cycles_emit(out, &dlen, &dcap, &ocap, &s, 1)) {
                rc = DYN_GK_E_OOM;
                goto fail;
            }
            if (out->count >= limit)
                break;
        }
        if (max_len < 2 || (!directed && max_len < 3))
            continue;
        dist[s] = 0;
        q[qt++] = s;
        while (qh < qt) {
            uint32_t u = q[qh++];
            uint32_t du = dist[u];
            if (gk_stop(ctl, &steps)) {
                rc = DYN_GK_E_CANCELLED;
                goto fail;
            }
            if (du + 1 >= max_len)
                continue;
            for (e = rev.off[u]; e < rev.off[u + 1]; e++) {
                uint32_t p = rev.tgt[e];
                if (p > s && dist[p] == UINT32_MAX) {
                    dist[p] = du + 1;
                    q[qt++] = p;
                }
            }
        }
        if (qt <= 1) {
            for (e = 0; e < qt; e++)
                dist[q[e]] = UINT32_MAX;
            continue;
        }
        sp = 1;
        path[0] = s;
        cur[0] = sg.off[s];
        in_path[s] = 1;
        while (sp > 0) {
            uint32_t u = path[sp - 1];
            if (gk_stop(ctl, &steps)) {
                rc = DYN_GK_E_CANCELLED;
                goto fail;
            }
            if (cur[sp - 1] < sg.off[u + 1]) {
                uint32_t w = sg.tgt[cur[sp - 1]++];
                if (w == s) {
                    if (directed || (sp >= 3 && path[1] < path[sp - 1])) {
                        if (!gk_cycles_emit(out, &dlen, &dcap, &ocap, path, sp)) {
                            rc = DYN_GK_E_OOM;
                            goto fail;
                        }
                        if (out->count >= limit) {
                            while (sp > 0)
                                in_path[path[--sp]] = 0;
                            break;
                        }
                    }
                } else if (w > s && !in_path[w] && dist[w] != UINT32_MAX && sp + dist[w] <= max_len) {
                    if (!directed && sp >= 2 && w == path[sp - 2])
                        continue;
                    in_path[w] = 1;
                    path[sp] = w;
                    cur[sp] = sg.off[w];
                    sp++;
                }
            } else {
                in_path[u] = 0;
                sp--;
            }
        }
        for (e = 0; e < qt; e++)
            dist[q[e]] = UINT32_MAX;
    }
    free(slab);
    dyn_gk_csr_free(&sg);
    dyn_gk_csr_free(&rev);
    return DYN_GK_OK;
fail:
    free(slab);
    dyn_gk_csr_free(&sg);
    dyn_gk_csr_free(&rev);
    dyn_gk_cycles_free(out);
    return rc;
}

void dyn_gk_kpaths_free(dyn_gk_kpath_t* paths, uint32_t n)
{
    uint32_t i;
    if (!paths)
        return;
    for (i = 0; i < n; i++)
        free(paths[i].nodes);
    free(paths);
}

typedef struct {
    double dist;
    size_t off;
    uint32_t len;
} gk_cand_t;

static int gk_cand_eq(const uint32_t* arena, const gk_cand_t* a, const uint32_t* bn, uint32_t blen)
{
    return a->len == blen && memcmp(arena + a->off, bn, (size_t)blen * sizeof(uint32_t)) == 0;
}

static int gk_cand_less(const uint32_t* arena, const gk_cand_t* a, const gk_cand_t* b)
{
    uint32_t i, m;
    const uint32_t *an, *bn;
    if (a->dist != b->dist)
        return a->dist < b->dist;
    an = arena + a->off;
    bn = arena + b->off;
    m = a->len < b->len ? a->len : b->len;
    for (i = 0; i < m; i++)
        if (an[i] != bn[i])
            return an[i] < bn[i];
    return a->len < b->len;
}

static int gk_yen_dijkstra(const dyn_gk_csr_t* g, uint32_t src, uint32_t dst,
    const uint32_t* restrict ban_node, uint32_t ban_edge_u, const uint32_t* restrict ban_edge_v, uint32_t stamp,
    double* restrict dist, int32_t* restrict pred, dyn_hp_item* restrict heap, size_t heap_cap,
    uint32_t* restrict scratch, uint32_t* plen_out, double* dist_out, const dyn_gk_ctl_t* ctl, uint32_t* steps)
{
    uint32_t n = g->n, i;
    size_t hn = 0;
    *plen_out = 0;
    *dist_out = (double)INFINITY;
    for (i = 0; i < n; i++) {
        dist[i] = (double)INFINITY;
        pred[i] = -1;
    }
    dist[src] = 0.0;
    heap[hn++] = (dyn_hp_item) { 0.0, (int)src };
    while (hn > 0) {
        dyn_hp_item top = heap[0];
        uint32_t u = (uint32_t)top.node, e;
        size_t idx = 0;
        if (gk_stop(ctl, steps))
            return DYN_GK_E_CANCELLED;
        heap[0] = heap[--hn];
        while (1) {
            size_t l = idx * 2 + 1, r = l + 1, sm = idx;
            if (l < hn && heap[l].key < heap[sm].key)
                sm = l;
            if (r < hn && heap[r].key < heap[sm].key)
                sm = r;
            if (sm == idx)
                break;
            {
                dyn_hp_item tmp = heap[idx];
                heap[idx] = heap[sm];
                heap[sm] = tmp;
            }
            idx = sm;
        }
        if (top.key > dist[u])
            continue;
        if (u == dst)
            break;
        for (e = g->off[u]; e < g->off[u + 1]; e++) {
            uint32_t v = g->tgt[e];
            double w = g->w ? g->w[e] : 1.0;
            double nd;
            if (ban_node[v] == stamp)
                continue;
            if (u == ban_edge_u && ban_edge_v[v] == stamp)
                continue;
            nd = top.key + w;
            if (nd < dist[v]) {
                dist[v] = nd;
                pred[v] = (int32_t)u;
                if (hn < heap_cap) {
                    size_t p = hn++;
                    heap[p] = (dyn_hp_item) { nd, (int)v };
                    while (p > 0) {
                        size_t pp = (p - 1) >> 1;
                        if (heap[pp].key <= heap[p].key)
                            break;
                        {
                            dyn_hp_item tmp = heap[pp];
                            heap[pp] = heap[p];
                            heap[p] = tmp;
                        }
                        p = pp;
                    }
                }
            }
        }
    }
    if (!isfinite(dist[dst]))
        return DYN_GK_OK;
    {
        uint32_t len = 0, cur = dst;
        while (cur != src) {
            len++;
            if (pred[cur] < 0 || len > n)
                return DYN_GK_OK;
            cur = (uint32_t)pred[cur];
        }
        len++;
        cur = dst;
        for (i = len; i-- > 0;) {
            scratch[i] = cur;
            if (i > 0)
                cur = (uint32_t)pred[cur];
        }
        *plen_out = len;
        *dist_out = dist[dst];
    }
    return DYN_GK_OK;
}

static double gk_min_edge_w(const dyn_gk_csr_t* g, uint32_t u, uint32_t v)
{
    double best = (double)INFINITY;
    uint32_t e;
    for (e = g->off[u]; e < g->off[u + 1]; e++) {
        if (g->tgt[e] == v) {
            double w = g->w ? g->w[e] : 1.0;
            if (w < best)
                best = w;
        }
    }
    return best;
}

int dyn_gk_k_shortest_paths(const dyn_gk_csr_t* g, uint32_t src, uint32_t dst, uint32_t k, dyn_gk_kpath_t** out, uint32_t* nout, const dyn_gk_ctl_t* ctl)
{
    uint32_t n = g->n, an = 0, bn = 0, bcap = 0, stamp = 0, steps = 0, ki, i;
    dyn_gk_kpath_t* A = NULL;
    gk_cand_t* B = NULL;
    uint32_t *b_arena = NULL, *u32_slab = NULL;
    size_t b_used = 0, b_acap = 0, heap_cap;
    double* dist = NULL;
    int32_t* pred;
    uint32_t *ban_node, *ban_edge_v, *scratch;
    dyn_hp_item* heap = NULL;
    int rc = DYN_GK_OK;
    *out = NULL;
    *nout = 0;
    if (src >= n || dst >= n)
        return DYN_GK_E_BAD_INPUT;
    if (dyn_gk_has_negative_w(g, 1))
        return DYN_GK_E_NEG_WEIGHT;
    if (k == 0)
        return DYN_GK_OK;
#if SIZE_MAX < UINT64_MAX
    if ((size_t)g->m > SIZE_MAX / sizeof(dyn_hp_item) - 1u)
        return DYN_GK_E_OOM;
#endif
    heap_cap = (size_t)g->m + 1u;
    A = (dyn_gk_kpath_t*)calloc(k, sizeof(dyn_gk_kpath_t));
    dist = (double*)malloc((size_t)n * sizeof(double));
    u32_slab = (uint32_t*)malloc((size_t)n * 4u * sizeof(uint32_t));
    heap = (dyn_hp_item*)malloc(heap_cap * sizeof(dyn_hp_item));
    if (!A || !dist || !u32_slab || !heap) {
        rc = DYN_GK_E_OOM;
        goto fail;
    }
    pred = (int32_t*)u32_slab;
    ban_node = u32_slab + n;
    ban_edge_v = ban_node + n;
    scratch = ban_edge_v + n;
    memset(ban_node, 0, (size_t)n * 2u * sizeof(uint32_t));
    stamp++;
    {
        uint32_t plen = 0;
        double pdist = (double)INFINITY;
        rc = gk_yen_dijkstra(g, src, dst, ban_node, UINT32_MAX, ban_edge_v, stamp, dist, pred, heap, heap_cap,
            scratch, &plen, &pdist, ctl, &steps);
        if (rc < 0)
            goto fail;
        if (plen == 0)
            goto done;
        A[0].nodes = (uint32_t*)malloc((size_t)plen * sizeof(uint32_t));
        if (!A[0].nodes) {
            rc = DYN_GK_E_OOM;
            goto fail;
        }
        memcpy(A[0].nodes, scratch, (size_t)plen * sizeof(uint32_t));
        A[0].len = plen;
        A[0].dist = pdist;
        an = 1;
    }
    for (ki = 1; ki < k; ki++) {
        const dyn_gk_kpath_t* prev = &A[ki - 1];
        double root_dist = 0.0;
        uint32_t si;
        for (si = 0; si + 1 < prev->len; si++) {
            uint32_t spur = prev->nodes[si], j, spur_len = 0;
            double spur_dist = (double)INFINITY;
            if (si > 0)
                root_dist += gk_min_edge_w(g, prev->nodes[si - 1], spur);
            stamp++;
            if (stamp == 0) {
                memset(ban_node, 0, (size_t)n * 2u * sizeof(uint32_t));
                stamp = 1;
            }
            for (j = 0; j < si; j++)
                ban_node[prev->nodes[j]] = stamp;
            for (j = 0; j < an; j++) {
                if (A[j].len > si + 1 && memcmp(A[j].nodes, prev->nodes, (size_t)(si + 1) * sizeof(uint32_t)) == 0)
                    ban_edge_v[A[j].nodes[si + 1]] = stamp;
            }
            rc = gk_yen_dijkstra(g, spur, dst, ban_node, spur, ban_edge_v, stamp, dist, pred, heap, heap_cap,
                scratch, &spur_len, &spur_dist, ctl, &steps);
            if (rc < 0)
                goto fail;
            if (spur_len > 0) {
                uint32_t clen = si + spur_len;
                int dup = 0;
                if (clen > SIZE_MAX - b_used) {
                    rc = DYN_GK_E_OOM;
                    goto fail;
                }
                if (b_used + clen > b_acap) {
                    size_t nc = b_acap ? b_acap : 256u;
                    uint32_t* na;
                    while (nc < b_used + clen) {
                        if (nc > (SIZE_MAX >> 1) / sizeof(uint32_t)) {
                            rc = DYN_GK_E_OOM;
                            goto fail;
                        }
                        nc <<= 1;
                    }
                    na = (uint32_t*)realloc(b_arena, nc * sizeof(uint32_t));
                    if (!na) {
                        rc = DYN_GK_E_OOM;
                        goto fail;
                    }
                    b_arena = na;
                    b_acap = nc;
                }
                if (si > 0)
                    memcpy(b_arena + b_used, prev->nodes, (size_t)si * sizeof(uint32_t));
                memcpy(b_arena + b_used + si, scratch, (size_t)spur_len * sizeof(uint32_t));
                for (j = 0; j < bn; j++) {
                    if (gk_cand_eq(b_arena, &B[j], b_arena + b_used, clen)) {
                        dup = 1;
                        break;
                    }
                }
                if (!dup) {
                    if (bn == bcap) {
                        uint32_t nc;
                        gk_cand_t* nb;
                        if (bcap > (UINT32_MAX >> 1)) {
                            rc = DYN_GK_E_OOM;
                            goto fail;
                        }
                        nc = bcap ? (bcap << 1) : 32u;
                        nb = (gk_cand_t*)realloc(B, (size_t)nc * sizeof(gk_cand_t));
                        if (!nb) {
                            rc = DYN_GK_E_OOM;
                            goto fail;
                        }
                        B = nb;
                        bcap = nc;
                    }
                    B[bn].dist = root_dist + spur_dist;
                    B[bn].off = b_used;
                    B[bn].len = clen;
                    bn++;
                    b_used += clen;
                }
            }
        }
        if (bn == 0)
            break;
        {
            uint32_t best = 0;
            uint32_t* nodes;
            for (i = 1; i < bn; i++)
                if (gk_cand_less(b_arena, &B[i], &B[best]))
                    best = i;
            nodes = (uint32_t*)malloc((size_t)B[best].len * sizeof(uint32_t));
            if (!nodes) {
                rc = DYN_GK_E_OOM;
                goto fail;
            }
            memcpy(nodes, b_arena + B[best].off, (size_t)B[best].len * sizeof(uint32_t));
            A[an].dist = B[best].dist;
            A[an].nodes = nodes;
            A[an].len = B[best].len;
            an++;
            B[best] = B[--bn];
        }
    }
done:
    free(B);
    free(b_arena);
    free(dist);
    free(u32_slab);
    free(heap);
    *out = A;
    *nout = an;
    return DYN_GK_OK;
fail:
    dyn_gk_kpaths_free(A, an);
    free(B);
    free(b_arena);
    free(dist);
    free(u32_slab);
    free(heap);
    return rc;
}

int dyn_gk_reachable(const dyn_gk_csr_t* g, const uint32_t* sources, uint32_t nsrc, uint32_t max_hops, int32_t** out, uint32_t* count, const dyn_gk_ctl_t* ctl)
{
    uint32_t n = g->n, i, qh = 0, qt = 0, hop = 0, steps = 0;
    uint64_t* vis = NULL;
    int32_t* q = NULL;
    int rc = DYN_GK_OK;
    *out = NULL;
    *count = 0;
    if (n == 0 || nsrc == 0)
        return DYN_GK_OK;
    vis = (uint64_t*)calloc(((size_t)n + 63u) >> 6, sizeof(uint64_t));
    q = (int32_t*)malloc((size_t)n * sizeof(int32_t));
    if (!vis || !q) {
        rc = DYN_GK_E_OOM;
        goto fail;
    }
    for (i = 0; i < nsrc; i++) {
        uint32_t s = sources[i];
        if (s >= n) {
            rc = DYN_GK_E_BAD_INPUT;
            goto fail;
        }
        if (!((vis[s >> 6] >> (s & 63)) & 1u)) {
            vis[s >> 6] |= (uint64_t)1 << (s & 63);
            q[qt++] = (int32_t)s;
        }
    }
    while (qh < qt && hop < max_hops) {
        uint32_t level_end = qt;
        while (qh < level_end) {
            uint32_t u = (uint32_t)q[qh++], e;
            if (gk_stop(ctl, &steps)) {
                rc = DYN_GK_E_CANCELLED;
                goto fail;
            }
            for (e = g->off[u]; e < g->off[u + 1]; e++) {
                uint32_t v = g->tgt[e];
                if (!((vis[v >> 6] >> (v & 63)) & 1u)) {
                    vis[v >> 6] |= (uint64_t)1 << (v & 63);
                    q[qt++] = (int32_t)v;
                }
            }
        }
        hop++;
    }
    free(vis);
    *out = q;
    *count = qt;
    return DYN_GK_OK;
fail:
    free(vis);
    free(q);
    return rc;
}
