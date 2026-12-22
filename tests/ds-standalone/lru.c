#include "sa.h"
#include "ds-lru.h"

typedef struct {
    uint64_t now;
    long calls;
} fake_clock;

static uint64_t clock_fn(void* ud)
{
    fake_clock* c = (fake_clock*)ud;
    c->calls++;
    return c->now;
}

static dyn_lru_t* reent_target;
static int reent_bad;
static void reent_release(void* ud, const dyn_cell_t* c)
{
    dyn_lru_t* L = reent_target;
    const dyn_lru_node_t* n;
    uint32_t walked = 0;
    (void)ud;
    if (L) {
        for (n = L->head; n; n = n->next)
            walked++;
        if (walked != L->count)
            reent_bad = 1;
    }
    sa_release(NULL, c);
}

static void free_chain(dyn_lru_t* L, dyn_lru_node_t* chain)
{
    dyn_lru_node_t* n;
    while ((n = dyn_lru_chain_pop(&chain)))
        dyn_lru_node_free(L, n);
}

static uint32_t chain_len(dyn_lru_node_t* c)
{
    uint32_t k = 0;
    for (; c; c = c->next)
        k++;
    return k;
}

static dyn_lru_key skey(const char* s)
{
    dyn_lru_key k;
    k.kind = DYN_LRU_KSTR;
    k.p = s;
    k.n = strlen(s);
    return k;
}

static int oom_lru(void)
{
    dyn_lru_t L, F, C;
    dyn_lru_key keys[40];
    dyn_cell_t vals[40];
    char names[40][8];
    dyn_lru_node_t* ev = NULL;
    fake_clock fc = { 1000, 0 };
    uint32_t i;
    int rc = 0, cinit = 0;
    if (dyn_lru_init(&L, 16, sa_release, NULL) < 0)
        return -1;
    if (dyn_lru_init(&F, UINT32_MAX, sa_release, NULL) < 0) {
        dyn_lru_free(&L);
        return -1;
    }
    for (i = 0; i < 40; i++) {
        snprintf(names[i], sizeof(names[i]), "k%u", i);
        keys[i] = skey(names[i]);
        vals[i] = sa_cell(i);
    }
    if (dyn_lru_put_many(&L, &F, keys, vals, NULL, 40, clock_fn, &fc, &ev) < 0)
        rc = -1;
    free_chain(&L, ev);
    if (rc)
        goto done;
    {
        dyn_cell_t tok = sa_cell(777);
        if (dyn_lru_flight_begin(&F, &keys[3], &tok) < 0) {
            sa_release(NULL, &tok);
            rc = -1;
            goto done;
        }
    }
    if (dyn_lru_init(&C, 16, sa_release, NULL) < 0) {
        rc = -1;
        goto done;
    }
    cinit = 1;
    if (dyn_lru_clone(&C, &L, sa_dup, NULL) < 0)
        rc = -1;
done:
    if (cinit)
        dyn_lru_free(&C);
    dyn_lru_free(&L);
    dyn_lru_free(&F);
    return rc;
}

int main(int argc, char** argv)
{
    dyn_lru_t L, F, C;
    fake_clock fc = { 1000, 0 };
    dyn_lru_node_t *ev, *dropped, *chain;
    const dyn_cell_t* val;
    const dyn_cell_t* vals[8];
    dyn_lru_key keys[8];
    dyn_cell_t v[8], tok;
    uint64_t ms, sizes[4];
    uint8_t has[4];
    char nul_key[3] = { 'a', 0, 'b' };
    uint32_t i;
    const dyn_lru_node_t* order[8];
    sa_hook();
    SA_OK(dyn_lru_init(&L, 3, reent_release, NULL) == 0, "init");
    SA_OK(dyn_lru_init(&F, UINT32_MAX, sa_release, NULL) == 0, "init flights");
    reent_target = &L;
    keys[0] = skey("a");
    keys[1] = skey("b");
    keys[2] = skey("c");
    keys[3] = skey("d");
    keys[4].kind = DYN_LRU_KSTR;
    keys[4].p = nul_key;
    keys[4].n = 3;
    keys[5].kind = DYN_LRU_KNUM;
    keys[5].p = "a";
    keys[5].n = 1;
    for (i = 0; i < 4; i++)
        v[i] = sa_cell(i);
    SA_OK(dyn_lru_put_many(&L, &F, keys, v, NULL, 4, clock_fn, &fc, &ev) == 0, "put_many");
    SA_OK(fc.calls == 0, "no TTL: the clock is never read");
    SA_OK(L.count == 3 && chain_len(ev) == 1 && ev->key[0] == 'a', "cap 3 evicts the oldest, returned as a chain");
    free_chain(&L, ev);
    SA_OK(!reent_bad, "release callback sees a consistent list");
    SA_OK(dyn_lru_lookup(&L, &keys[1], DYN_LRU_GET, clock_fn, &fc, &val, &dropped) == 1 && val->w[0] == 1, "get b");
    v[4] = sa_cell(4);
    SA_OK(dyn_lru_put(&L, &F, &keys[4], &v[4], -1, 0, clock_fn, &fc, &ev) == 0 && chain_len(ev) == 1 && ev->key[0] == 'c', "get promotes b; c is the next victim");
    free_chain(&L, ev);
    SA_OK(dyn_lru_lookup(&L, &keys[4], DYN_LRU_PEEK, clock_fn, &fc, &val, &dropped) == 1 && val->w[0] == 4, "NUL inside a key");
    SA_OK(dyn_lru_lookup(&L, &keys[5], DYN_LRU_HAS, clock_fn, &fc, &val, &dropped) == 0, "number key kind differs from string key");
    SA_OK(dyn_lru_collect(&L, 0, 0, order) == 3 && order[0]->key[0] == 'a' && order[2]->key[0] == 'd', "collect MRU first");
    L.max_size = 10;
    v[5] = sa_cell(5);
    SA_OK(dyn_lru_put(&L, &F, &keys[1], &v[5], -1, 11, clock_fn, &fc, &ev) == DYN_LRU_REJECTED && ev == NULL, "size above max_size rejects");
    sa_release(NULL, &v[5]);
    SA_OK(dyn_lru_lookup(&L, &keys[1], DYN_LRU_HAS, clock_fn, &fc, &val, &dropped) == 0, "a rejected set removes the old entry");
    v[5] = sa_cell(5);
    SA_OK(dyn_lru_put(&L, &F, &keys[1], &v[5], -1, 10, clock_fn, &fc, &ev) == 0 && chain_len(ev) == 0 && L.total == 10, "size exactly max_size fits");
    free_chain(&L, ev);
    v[6] = sa_cell(6);
    SA_OK(dyn_lru_put(&L, &F, &keys[2], &v[6], -1, 1, clock_fn, &fc, &ev) == 0 && chain_len(ev) == 3 && L.count == 1 && L.total == 1, "max_size+1 evicts LRU-first until it fits");
    free_chain(&L, ev);
    L.max_size = 0;
    v[7] = sa_cell(7);
    SA_OK(dyn_lru_put(&L, &F, &keys[3], &v[7], 100, 0, clock_fn, &fc, &ev) == 0 && fc.calls == 1, "TTL put reads the clock once");
    SA_OK(dyn_lru_remaining(&L, &keys[3], clock_fn, &fc, &ms) == 2 && ms == 100, "remaining");
    SA_OK(dyn_lru_remaining(&L, &keys[2], clock_fn, &fc, &ms) == 1, "remaining infinite");
    SA_OK(dyn_lru_remaining(&L, &keys[0], clock_fn, &fc, &ms) == 0, "remaining absent");
    fc.now = 1100;
    SA_OK(dyn_lru_lookup(&L, &keys[3], DYN_LRU_PEEK, clock_fn, &fc, &val, &dropped) == 0 && dropped == NULL, "expired peek misses, keeps the entry");
    L.allow_stale = 1;
    SA_OK(dyn_lru_lookup(&L, &keys[3], DYN_LRU_GET, clock_fn, &fc, &val, &dropped) == 1 && dropped && val->w[0] == 7, "allow_stale returns the stale value once and drops it");
    free_chain(&L, dropped);
    SA_OK(dyn_lru_lookup(&L, &keys[3], DYN_LRU_GET, clock_fn, &fc, &val, &dropped) == 0, "stale entry is gone");
    L.allow_stale = 0;
    L.update_age = 1;
    v[0] = sa_cell(10);
    dyn_lru_put(&L, &F, &keys[0], &v[0], 50, 0, clock_fn, &fc, &ev);
    fc.now = 1140;
    dyn_lru_lookup(&L, &keys[0], DYN_LRU_GET, clock_fn, &fc, &val, &dropped);
    fc.now = 1180;
    SA_OK(dyn_lru_lookup(&L, &keys[0], DYN_LRU_HAS, clock_fn, &fc, &val, &dropped) == 1, "update_age extends the TTL on get");
    fc.now = 2000;
    SA_OK(dyn_lru_purge(&L, fc.now, &chain) == 1 && chain_len(chain) == 1, "purge returns expired nodes");
    free_chain(&L, chain);
    keys[6] = skey("zz");
    dyn_lru_has_many(&L, keys + 1, 2, clock_fn, &fc, has);
    SA_OK(!has[0] && has[1], "has_many");
    SA_OK(dyn_lru_get_many(&L, keys, 3, clock_fn, &fc, vals, &dropped) == 1 && vals[2] && !vals[0], "get_many");
    free_chain(&L, dropped);
    tok = sa_cell(99);
    SA_OK(dyn_lru_flight_find(&F, &keys[6]) == NULL && dyn_lru_flight_begin(&F, &keys[6], &tok) == 0, "flight begin");
    SA_OK(dyn_lru_flight_find(&F, &keys[6])->w[0] == 99, "flight find dedupes");
    {
        dyn_cell_t other = { { 98, 0xC0FFEEull } };
        SA_OK(dyn_lru_flight_end(&F, &keys[6], &other) == 0, "a stale token does not end the flight");
    }
    SA_OK(dyn_lru_flight_end(&F, &keys[6], &tok) == 1 && F.count == 0, "owner ends the flight");
    tok = sa_cell(100);
    dyn_lru_flight_begin(&F, &keys[6], &tok);
    v[1] = sa_cell(11);
    dyn_lru_put(&L, &F, &keys[6], &v[1], -1, 0, clock_fn, &fc, &ev);
    SA_OK(F.count == 0, "a direct set cancels the flight");
    SA_OK(dyn_lru_init(&C, 3, sa_release, NULL) == 0 && dyn_lru_clone(&C, &L, sa_dup, NULL) == 0 && dyn_lru_equal(&L, &C, sa_eq, NULL) == 1, "clone equal");
    SA_OK(dyn_lru_equal(&L, &C, sa_eq_abort, NULL) == -5, "equal returns the eq callback abort");
    dyn_lru_lookup(&C, &keys[2], DYN_LRU_GET, clock_fn, &fc, &val, &dropped);
    SA_OK(dyn_lru_equal(&L, &C, sa_eq, NULL) == 0, "recency order matters for equal");
    sizes[0] = 1;
    SA_OK(dyn_lru_delete_many(&C, &F, keys, 7) == 2 && C.count == 0, "delete_many");
    SA_OK(dyn_lru_reset(&L) == 0 && L.count == 0 && L.cap == 3 && L.hits > 0, "reset keeps config and stats");
    reent_target = NULL;
    dyn_lru_free(&C);
    dyn_lru_free(&L);
    dyn_lru_free(&F);
    sa_oom_sweep("lru put_many/flight/clone", oom_lru);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n1 = sa_sizes[s], j;
            double t0, t1;
            uint64_t* kv = (uint64_t*)malloc(sizeof(uint64_t) * n1);
            dyn_lru_key* bk = (dyn_lru_key*)malloc(sizeof(dyn_lru_key) * n1);
            const dyn_cell_t** bv = (const dyn_cell_t**)malloc(sizeof(void*) * n1);
            dyn_cell_t* cells = (dyn_cell_t*)malloc(sizeof(dyn_cell_t) * n1);
            if (!cells)
                abort();
            for (j = 0; j < n1; j++) {
                kv[j] = (uint64_t)j * 0x9E3779B97F4A7C15ull;
                bk[j].kind = DYN_LRU_KNUM;
                bk[j].p = (const char*)&kv[j];
                bk[j].n = 8;
                cells[j] = sa_cell(j);
            }
            dyn_lru_init(&L, n1 / 2, sa_release, NULL);
            sa_peak_bytes = sa_live_bytes;
            t0 = sa_now_ns();
            dyn_lru_put_many(&L, NULL, bk, cells, NULL, n1, clock_fn, &fc, &ev);
            t1 = sa_now_ns();
            sa_load_row("lru.putmany", n1, t1 - t0, n1, dyn_lru_bytes(&L));
            free_chain(&L, ev);
            t0 = sa_now_ns();
            j = dyn_lru_get_many(&L, bk, n1, clock_fn, &fc, bv, &dropped);
            t1 = sa_now_ns();
            sa_load_row("lru.getmany", n1, t1 - t0, n1, dyn_lru_bytes(&L));
            SA_OK(j == n1 / 2 && dropped == NULL, "load: half the keys survive at cap N/2");
            t0 = sa_now_ns();
            dyn_lru_delete_many(&L, NULL, bk, n1);
            t1 = sa_now_ns();
            sa_load_row("lru.deletemany", n1, t1 - t0, n1, dyn_lru_bytes(&L));
            dyn_lru_free(&L);
            free(kv);
            free(bk);
            free(bv);
            free(cells);
            SA_OK(sa_live_allocs == 0 && sa_vals == 0, "load: no growth");
        }
    }
    return sa_finish("ds-standalone lru");
}
