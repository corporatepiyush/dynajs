/* Patricia core (ds-patricia) against ds-trie: every operation, N = 64..1M, four key shapes. One forked child per
 * (shape, N, variant), variants interleaved over --reps rounds, best round kept. "trie" has no values; "pat" runs in
 * set mode (value size 0), "patc" is pat with subtree counts, "pat16" has a 16-byte value (the binding's cell). Built with -DBENCH_BASE and the old
 * ds-patricia.c renamed base_*, "base" is the A/B of this change. heap = allocator usable bytes per key; churn = heap
 * after 6 rounds of delete-half/reinsert over heap after build; rss30 = RSS after 30 build/drop rounds minus after 1.
 * Parity lines: every op of pat (and of patc) within 1.10x of trie. The trie prefix walk is this file's DFS (the core has none).
 * Usage: bench_ds_radix [--reps=N] [--min=N] [--max=N] [--shapes=shared,url,random,id8] */
#include "ds/ds-patricia.h"
#include "../../src/core/dyn-sat.h"
#include "ds/ds-trie.h"
#include "ds/ds-alloc.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/resource.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <malloc/malloc.h>
#define USABLE(p) malloc_size(p)
#else
#include <malloc.h>
#define USABLE(p) malloc_usable_size(p)
#endif

#ifdef BENCH_BASE
void* base_pt_new(const dyn_ds_ops* val);
void base_pt_free(void* t);
int base_pt_put(void* t, const uint8_t* key, uint32_t bits, const void* val);
void* base_pt_get(const void* t, const uint8_t* key, uint32_t bits);
void* base_pt_longest(const void* t, const uint8_t* key, uint32_t bits, uint32_t* m);
int base_pt_remove(void* t, const uint8_t* key, uint32_t bits);
int base_pt_walk(const void* t, const uint8_t* prefix, uint32_t bits, dyn_patricia_visit fn, void* ud);
#endif

enum { V_TRIE,
    V_PAT,
    V_PATC,
    V_PAT16,
    V_BASE,
    NV };
static const char* VN[NV] = { "trie", "pat", "patc", "pat16", "base" };

enum { O_INSERT,
    O_HIT,
    O_MISS,
    O_LONGEST,
    O_HASPREFIX,
    O_PREFIXWALK,
    O_FULLWALK,
    O_DELETE,
    O_COUNTPREFIX,
    O_SORTED,
    O_CLONE,
    O_EQUAL,
    O_ENCODE,
    O_DECODE,
    O_CHECK,
    NOP };
static const char* ON[NOP] = { "insert", "has-hit", "has-miss", "longestPrefix", "hasPrefix", "prefixWalk/key", "fullWalk/key", "delete",
    "countPrefix(8B)", "insert-sorted", "clone/key", "equal/key", "encode/key", "decode/key", "check/key" };

typedef struct {
    double ns[NOP];
    double heap, req, rss, rss30, churn;
    uint64_t sum, walksum;
} res_t;

typedef struct {
    uint8_t* b;
    uint32_t* off;
    uint32_t n;
} keys_t;

static size_t heap_now;

static void* h_malloc(size_t n)
{
    void* p = malloc(n);
    if (p)
        heap_now += USABLE(p);
    return p;
}

static void h_free(void* p)
{
    if (p)
        heap_now -= USABLE(p);
    free(p);
}

static void* h_realloc(void* p, size_t n)
{
    size_t old = p ? USABLE(p) : 0;
    void* q = realloc(p, n);
    if (q)
        heap_now += USABLE(q) - old;
    return q;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static double rss_now(void)
{
#if defined(__APPLE__)
    struct task_vm_info v;
    mach_msg_type_number_t c = TASK_VM_INFO_COUNT;
    task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&v, &c);
    return (double)v.phys_footprint;
#else
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    return (double)u.ru_maxrss * 1024.0;
#endif
}

static uint64_t mix(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

static size_t make_key(int shape, uint32_t i, uint8_t* out)
{
    uint64_t r = mix(i);
    size_t n, j;
    switch (shape) {
    case 0:
        return (size_t)sprintf((char*)out, "app:tenant:0001:user:%010u:cfg", i);
    case 1:
        return (size_t)sprintf((char*)out, "https://www.site%u.example.com/products/%u/item-%u.html", (unsigned)(r % 17), (unsigned)(r >> 40) % 97, i);
    case 2: {
        uint32_t u = i * 2654435761u;
        n = 4 + (size_t)(r % 21);
        for (j = 0; j < n; j++)
            out[j] = (uint8_t)(mix(r + j) >> 8);
        memcpy(out, &u, 4);
        return n;
    }
    default: {
        uint64_t u = (uint64_t)i * 0x9E3779B97F4A7C15ULL;
        memcpy(out, &u, 8);
        return 8;
    }
    }
}

static void* need(size_t n, size_t size)
{
    void* p = calloc(n ? n : 1, size);
    if (!p) {
        fprintf(stderr, "bench: out of memory\n");
        exit(1);
    }
    return p;
}

static keys_t make_keys(int shape, uint32_t n, uint32_t base, uint32_t order)
{
    keys_t k;
    uint32_t i, *perm = need(n, sizeof(uint32_t));
    size_t len = 0;
    k.n = n;
    k.b = need((size_t)n + 1, 96);
    k.off = need((size_t)n + 1, sizeof(uint32_t));
    for (i = 0; i < n; i++)
        perm[i] = base + i;
    for (i = n; i > 1; i--) {
        uint32_t x = (uint32_t)(mix(i * 31ULL + base + order * 1000003ULL) % i), s = perm[i - 1];
        perm[i - 1] = perm[x];
        perm[x] = s;
    }
    for (i = 0; i < n; i++) {
        k.off[i] = (uint32_t)len;
        len += make_key(shape, perm[i], k.b + len);
    }
    k.off[n] = (uint32_t)len;
    free(perm);
    return k;
}

#define K(k, i) ((k)->b + (k)->off[i]), ((size_t)((k)->off[(i) + 1] - (k)->off[i]))

static void* v_new(int v)
{
    static const dyn_ds_ops V16 = { 16, NULL, NULL, NULL, NULL, NULL, NULL };
    if (v == V_TRIE) {
        dyn_trie_t* t = h_malloc(sizeof(*t));
        if (!t || dyn_trie_init(t))
            exit(1);
        return t;
    }
#ifdef BENCH_BASE
    if (v == V_BASE)
        return base_pt_new(NULL);
#endif
    return v == V_PATC ? dyn_patricia_new_counted(NULL) : dyn_patricia_new(v == V_PAT16 ? &V16 : NULL);
}

static void v_free(int v, void* t)
{
    if (v == V_TRIE) {
        dyn_trie_free(t);
        h_free(t);
        return;
    }
#ifdef BENCH_BASE
    if (v == V_BASE) {
        base_pt_free(t);
        return;
    }
#endif
    dyn_patricia_free(t);
}

static const uint64_t VAL16[2] = { 1, 2 };

static void v_insert(int v, void* t, const uint8_t* k, size_t n)
{
    if (v == V_TRIE)
        dyn_trie_insert(t, (const char*)k, n);
#ifdef BENCH_BASE
    else if (v == V_BASE)
        base_pt_put(t, k, (uint32_t)n * 8, VAL16);
#endif
    else
        dyn_patricia_put(t, k, (uint32_t)n * 8, VAL16);
}

static int v_has(int v, void* t, const uint8_t* k, size_t n)
{
    if (v == V_TRIE)
        return dyn_trie_has(t, (const char*)k, n);
#ifdef BENCH_BASE
    if (v == V_BASE)
        return base_pt_get(t, k, (uint32_t)n * 8) != NULL;
#endif
    return dyn_patricia_get(t, k, (uint32_t)n * 8) != NULL;
}

static size_t v_longest(int v, void* t, const uint8_t* k, size_t n)
{
    uint32_t m = 0;
    if (v == V_TRIE)
        return dyn_trie_longest_prefix(t, (const char*)k, n);
#ifdef BENCH_BASE
    if (v == V_BASE)
        return base_pt_longest(t, k, (uint32_t)n * 8, &m) ? m / 8 : 0;
#endif
    return dyn_patricia_longest_prefix(t, k, (uint32_t)n * 8, &m) ? m / 8 : 0;
}

#ifdef BENCH_BASE
static int stop_visit(const uint8_t* key, uint32_t bits, void* val, void* ud)
{
    (void)key;
    (void)bits;
    (void)val;
    (void)ud;
    return 1;
}
#endif

static int v_has_prefix(int v, void* t, const uint8_t* k, size_t n)
{
    if (v == V_TRIE)
        return dyn_trie_has_prefix(t, (const char*)k, n);
#ifdef BENCH_BASE
    if (v == V_BASE)
        return base_pt_walk(t, k, (uint32_t)n * 8, stop_visit, NULL);
#endif
    return dyn_patricia_has_prefix(t, k, (uint32_t)n * 8);
}

typedef struct {
    uint64_t sum, count;
} acc_t;

static void acc(acc_t* a, const uint8_t* key, size_t n)
{
    a->count++;
    a->sum = a->sum * 1099511628211ULL + n * 65537 + (n ? key[n - 1] * 257u + key[n / 2] : 0);
}

static int sum_visit(const uint8_t* key, uint32_t bits, void* val, void* ud)
{
    (void)val;
    acc(ud, key, bits / 8);
    return 0;
}

static void trie_dfs(dyn_trie_node_t* n, uint8_t* path, size_t depth, acc_t* a)
{
    dyn_trie_node_t *kids[256], *c;
    size_t k = 0, i;
    if (n->is_end)
        acc(a, path, depth);
    if (n->tail) {
        memcpy(path + depth, n->tail, n->tail_len);
        acc(a, path, depth + n->tail_len);
    }
    for (c = n->child; c; c = c->sibling)
        kids[k++] = c;
    dyn_trie_order_children(kids, k);
    for (i = 0; i < k; i++) {
        path[depth] = kids[i]->byte;
        trie_dfs(kids[i], path, depth + 1, a);
    }
}

static void v_walk(int v, void* t, const uint8_t* k, size_t n, acc_t* a)
{
    if (v == V_TRIE) {
        uint8_t path[256];
        dyn_trie_node_t* node = ((dyn_trie_t*)t)->root;
        size_t i = 0;
        while (i < n) {
            if (node->tail) {
                if (n - i <= node->tail_len && !memcmp(node->tail, k + i, n - i)) {
                    memcpy(path, k, i);
                    memcpy(path + i, node->tail, node->tail_len);
                    acc(a, path, i + node->tail_len);
                }
                return;
            }
            node = dyn_trie_child(node, k[i]);
            if (!node)
                return;
            i++;
        }
        memcpy(path, k, n);
        trie_dfs(node, path, n, a);
        return;
    }
#ifdef BENCH_BASE
    if (v == V_BASE) {
        base_pt_walk(t, k, (uint32_t)n * 8, sum_visit, a);
        return;
    }
#endif
    dyn_patricia_walk(t, k, (uint32_t)n * 8, sum_visit, a);
}

static void v_delete(int v, void* t, const uint8_t* k, size_t n)
{
    if (v == V_TRIE)
        dyn_trie_delete(t, (const char*)k, n);
#ifdef BENCH_BASE
    else if (v == V_BASE)
        base_pt_remove(t, k, (uint32_t)n * 8);
#endif
    else
        dyn_patricia_remove(t, k, (uint32_t)n * 8);
}

static void* build(int v, const keys_t* k)
{
    void* t = v_new(v);
    uint32_t i;
    for (i = 0; i < k->n; i++)
        v_insert(v, t, K(k, i));
    return t;
}

typedef struct {
    uint8_t* p;
    size_t n, cap, at;
} mem_t;

static int mem_put(void* ud, const uint8_t* p, size_t n)
{
    mem_t* m = ud;
    if (m->n + n > m->cap) {
        uint8_t* np = realloc(m->p, dyn_sat_mul(m->n + n, 2));
        if (!np)
            return -1;
        m->p = np;
        m->cap = dyn_sat_mul(m->n + n, 2);
    }
    memcpy(m->p + m->n, p, n);
    m->n += n;
    return 0;
}

static int mem_get(void* ud, uint8_t* p, size_t n)
{
    mem_t* m = ud;
    if (n > m->n - m->at)
        return -1;
    memcpy(p, m->p + m->at, n);
    m->at += n;
    return 0;
}

static size_t mem_left(void* ud)
{
    mem_t* m = ud;
    return m->n - m->at;
}

static int mem_charge(void* ud, uint64_t n)
{
    (void)ud;
    (void)n;
    return 0;
}

static int key_cmp(const void* a, const void* b)
{
    const uint8_t *x = *(const uint8_t* const*)a, *y = *(const uint8_t* const*)b;
    size_t nx = x[0], ny = y[0], m = nx < ny ? nx : ny;
    int c = memcmp(x + 1, y + 1, m);
    return c ? c : (nx > ny) - (nx < ny);
}

#define MINOPS 300000u

static void patricia_only(res_t* r, const keys_t* k, void* t, uint32_t rounds)
{
    uint32_t n = k->n, i, j;
    uint8_t** s = need(n, sizeof(*s));
    uint8_t* flat = need((size_t)k->off[n] + n + 1, 1);
    size_t at = 0;
    double t0, d;
    mem_t m = { 0 };
    dyn_ds_sink sink = { &m, mem_put };
    dyn_ds_source src = { &m, mem_get, mem_left, mem_charge };
    acc_t a = { 0, 0 };
    t0 = now();
    for (j = 0; j < MINOPS; j++) {
        uint32_t x = j % n;
        size_t len = k->off[x + 1] - k->off[x];
        a.count += dyn_patricia_count_prefix(t, k->b + k->off[x], (uint32_t)(len < 8 ? len : 8) * 8);
    }
    r->ns[O_COUNTPREFIX] = (now() - t0) / MINOPS;
    r->sum += a.count;
    for (i = 0; i < n; i++) {
        size_t len = k->off[i + 1] - k->off[i];
        s[i] = flat + at;
        flat[at++] = (uint8_t)len;
        memcpy(flat + at, k->b + k->off[i], len);
        at += len;
    }
    qsort(s, n, sizeof(*s), key_cmp);
    d = 0;
    for (j = 0; j < rounds; j++) {
        dyn_patricia_t* u = dyn_patricia_new_counted(NULL);
        dyn_patricia_cursor cur;
        memset(&cur, 0, sizeof(cur));
        t0 = now();
        for (i = 0; i < n; i++)
            dyn_patricia_put_cursor(u, &cur, s[i] + 1, (uint32_t)s[i][0] * 8, NULL);
        d += now() - t0;
        dyn_patricia_cursor_free(&cur);
        dyn_patricia_free(u);
    }
    r->ns[O_SORTED] = d / ((double)rounds * n);
    {
        double dc = 0, de = 0, dn = 0, dd = 0, dk = 0;
        for (j = 0; j < rounds; j++) {
            dyn_patricia_t *c, *u;
            t0 = now();
            c = dyn_patricia_clone(t);
            dc += now() - t0;
            t0 = now();
            r->sum += (uint64_t)dyn_patricia_equal(t, c);
            de += now() - t0;
            m.n = 0;
            t0 = now();
            dyn_patricia_encode(t, &sink, 0);
            dn += now() - t0;
            u = dyn_patricia_new_counted(NULL);
            m.at = 0;
            t0 = now();
            r->sum += (uint64_t)dyn_patricia_decode(u, &src, 0);
            dd += now() - t0;
            t0 = now();
            r->sum += (uint64_t)dyn_patricia_check(u);
            dk += now() - t0;
            if (dyn_patricia_size(u) != dyn_patricia_size(t))
                r->sum = ~0ULL;
            dyn_patricia_free(u);
            dyn_patricia_free(c);
        }
        r->ns[O_CLONE] = dc / ((double)rounds * n);
        r->ns[O_EQUAL] = de / ((double)rounds * n);
        r->ns[O_ENCODE] = dn / ((double)rounds * n);
        r->ns[O_DECODE] = dd / ((double)rounds * n);
        r->ns[O_CHECK] = dk / ((double)rounds * n);
    }
    free(m.p);
    free(flat);
    free(s);
}

static void measure(int v, int shape, uint32_t n, res_t* r)
{
    keys_t k = make_keys(shape, n, 0, 0), miss = make_keys(shape, n, n, 1), q = make_keys(shape, n, 0, 2);
    uint32_t rounds = n >= MINOPS / 2 ? 1 : MINOPS / 2 / n, i, j;
    uint64_t sink = 0;
    double t0, d, dd;
    size_t h0;
    void* t;
    memset(r, 0, sizeof(*r));
    for (i = 0; i < q.off[n]; i++)
        sink += q.b[i];
    r->rss = rss_now();
    h0 = heap_now;
    t = build(v, &k);
    r->rss = (rss_now() - r->rss) / n;
    r->heap = (double)(heap_now - h0) / n;
    if (v == V_PAT || v == V_PATC || v == V_PAT16)
        r->req = (double)dyn_patricia_mem(t) / n;
    v_free(v, t);
    d = dd = 0;
    for (j = 0; j < rounds; j++) {
        t = v_new(v);
        t0 = now();
        for (i = 0; i < n; i++)
            v_insert(v, t, K(&k, i));
        d += now() - t0;
        t0 = now();
        for (i = 0; i < n; i++)
            v_delete(v, t, K(&q, i));
        dd += now() - t0;
        v_free(v, t);
    }
    r->ns[O_INSERT] = d / ((double)rounds * n);
    r->ns[O_DELETE] = dd / ((double)rounds * n);
    t = build(v, &k);
#define LOOP(op, src, expr)                  \
    do {                                     \
        uint32_t total = n > MINOPS ? n : MINOPS; \
        t0 = now();                          \
        for (j = 0, i = 0; j < total; j++) { \
            sink += (uint64_t)(expr);        \
            if (++i == n)                    \
                i = 0;                       \
        }                                    \
        r->ns[op] = (now() - t0) / total;    \
    } while (0)
    LOOP(O_HIT, q, v_has(v, t, K(&q, i)));
    LOOP(O_MISS, miss, v_has(v, t, K(&miss, i)));
    {
        uint8_t* ext = need((size_t)q.off[n] + (size_t)n * 4 + 4, 1);
        uint32_t* off = need((size_t)n + 1, sizeof(uint32_t));
        size_t at = 0;
        keys_t e;
        for (i = 0; i < n; i++) {
            size_t len = q.off[i + 1] - q.off[i];
            off[i] = (uint32_t)at;
            memcpy(ext + at, q.b + q.off[i], len);
            memcpy(ext + at + len, "/x/y", 4);
            at += len + 4;
        }
        off[n] = (uint32_t)at;
        e.b = ext;
        e.off = off;
        e.n = n;
        LOOP(O_LONGEST, e, v_longest(v, t, K(&e, i)));
        free(ext);
        free(off);
    }
    LOOP(O_HASPREFIX, q, v_has_prefix(v, t, q.b + q.off[i], (size_t)(q.off[i + 1] - q.off[i]) * 3 / 4));
    {
        acc_t a = { 0, 0 };
        t0 = now();
        for (j = 0, i = 0; a.count < MINOPS / 3 && j < MINOPS; j++) {
            v_walk(v, t, q.b + q.off[i], (size_t)(q.off[i + 1] - q.off[i]) - (shape == 0 ? 6 : shape == 1 ? 7 : shape == 2 ? 2 : 6), &a);
            if (++i == n)
                i = 0;
        }
        r->ns[O_PREFIXWALK] = (now() - t0) / (double)(a.count ? a.count : 1);
        a.sum = a.count = 0;
        v_walk(v, t, (const uint8_t*)"", 0, &a);
        r->walksum = a.sum + a.count;
        t0 = now();
        for (j = 0; j < rounds; j++)
            v_walk(v, t, (const uint8_t*)"", 0, &a);
        r->ns[O_FULLWALK] = (now() - t0) / ((double)rounds * n);
        sink += a.sum;
    }
    if (v == V_PATC)
        patricia_only(r, &k, t, rounds > 8 ? 8 : rounds);
    h0 = heap_now;
    v_free(v, t);
    {
        size_t empty = heap_now, built, after;
        t = build(v, &k);
        built = heap_now - empty;
        for (j = 0; j < 6; j++) {
            for (i = j & 1; i < n; i += 2)
                v_delete(v, t, K(&k, i));
            for (i = j & 1; i < n; i += 2)
                v_insert(v, t, K(&k, i));
        }
        after = heap_now - empty;
        r->churn = (double)after / (double)built;
        v_free(v, t);
    }
    {
        double one = 0;
        uint32_t reps = n > 100000 ? 8 : 30;
        for (j = 0; j < reps; j++) {
            v_free(v, build(v, &k));
            if (j == 0)
                one = rss_now();
        }
        r->rss30 = (rss_now() - one) / 1024.0;
    }
    if (sink == 42)
        printf(" ");
}

static res_t run_child(int v, int shape, uint32_t n)
{
    res_t r;
    int fd[2];
    pid_t pid;
    memset(&r, 0, sizeof(r));
    if (pipe(fd))
        exit(1);
    pid = fork();
    if (pid == 0) {
        close(fd[0]);
        measure(v, shape, n, &r);
        if (write(fd[1], &r, sizeof(r)) != (ssize_t)sizeof(r))
            _exit(1);
        _exit(0);
    }
    close(fd[1]);
    if (read(fd[0], &r, sizeof(r)) != (ssize_t)sizeof(r)) {
        fprintf(stderr, "child %s shape %d n %u failed\n", VN[v], shape, n);
        exit(1);
    }
    close(fd[0]);
    waitpid(pid, NULL, 0);
    return r;
}

int main(int argc, char** argv)
{
    static const char* SN[4] = { "shared", "url", "random", "id8" };
    static const uint32_t NS[] = { 64, 512, 4096, 16384, 262144, 1048576 };
    int reps = 3, shape, v, a, rep, over_cpu = 0, over_mem = 0, cells = 0, over_cpu_c = 0, over_mem_c = 0;
    uint32_t max = 1u << 20, min = 0;
    unsigned ni;
    const char* shapes = "shared,url,random,id8";
    double load[3] = { 0 };
    for (a = 1; a < argc; a++) {
        if (!strncmp(argv[a], "--reps=", 7))
            reps = atoi(argv[a] + 7);
        else if (!strncmp(argv[a], "--min=", 6))
            min = (uint32_t)atol(argv[a] + 6);
        else if (!strncmp(argv[a], "--max=", 6))
            max = (uint32_t)atol(argv[a] + 6);
        else if (!strncmp(argv[a], "--shapes=", 9))
            shapes = argv[a] + 9;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    dyn_ds_set_allocator(h_malloc, h_realloc, h_free);
    if (getloadavg(load, 3) == 3)
        printf("load %.2f %.2f %.2f, reps %d (best kept)\n", load[0], load[1], load[2], reps);
    for (shape = 0; shape < 4; shape++) {
        if (!strstr(shapes, SN[shape]))
            continue;
        for (ni = 0; ni < sizeof(NS) / sizeof(NS[0]); ni++) {
            uint32_t n = NS[ni];
            res_t best[NV];
            int o;
            if (n > max || n < min)
                continue;
            for (rep = 0; rep < reps; rep++)
                for (v = 0; v < NV; v++) {
                    int w = (v + rep) % NV;
                    res_t r;
#ifndef BENCH_BASE
                    if (w == V_BASE)
                        continue;
#endif
                    r = run_child(w, shape, n);
                    if (!rep)
                        best[w] = r;
                    else
                        for (o = 0; o < NOP; o++)
                            if (r.ns[o] < best[w].ns[o])
                                best[w].ns[o] = r.ns[o];
                }
            printf("\n== %s N=%u (ns/op; p/t = pat/trie, c/t = patc/trie, p/b = pat/base)\n", SN[shape], n);
            for (o = 0; o < NOP; o++) {
                double t = best[V_TRIE].ns[o], p = best[V_PAT].ns[o], c = best[V_PATC].ns[o];
                if (o >= O_COUNTPREFIX) {
                    printf("  %-16s patc %9.1f\n", ON[o], c);
                    continue;
                }
                printf("  %-16s trie %9.1f  pat %9.1f  patc %9.1f  pat16 %9.1f", ON[o], t, p, c, best[V_PAT16].ns[o]);
#ifdef BENCH_BASE
                printf("  base %9.1f", best[V_BASE].ns[o]);
#endif
                printf("  p/t %.2f%s c/t %.2f", p / t, p > 1.10 * t ? " SLOWER" : "", c / t);
                over_cpu += p > 1.10 * t;
                over_cpu_c += c > 1.10 * t;
                cells++;
#ifdef BENCH_BASE
                printf("  p/b %.2f", p / best[V_BASE].ns[o]);
#endif
                printf("\n");
            }
            printf("  %-16s", "heap B/key");
            for (v = 0; v < NV; v++) {
#ifndef BENCH_BASE
                if (v == V_BASE)
                    continue;
#endif
                printf(" %s %.1f", VN[v], best[v].heap);
            }
            printf("  (mem() pat %.1f patc %.1f pat16 %.1f; key bytes avg %.1f)\n", best[V_PAT].req, best[V_PATC].req, best[V_PAT16].req, (double)make_keys(shape, n, 0, 0).off[n] / n);
            printf("  %-16s trie %.1f pat %.1f patc %.1f pat16 %.1f\n", "RSS B/key", best[V_TRIE].rss, best[V_PAT].rss, best[V_PATC].rss, best[V_PAT16].rss);
            printf("  %-16s trie %.2f pat %.2f patc %.2f pat16 %.2f\n", "churn x", best[V_TRIE].churn, best[V_PAT].churn, best[V_PATC].churn, best[V_PAT16].churn);
            printf("  %-16s trie %.0f pat %.0f patc %.0f pat16 %.0f\n", "rss30 KiB", best[V_TRIE].rss30, best[V_PAT].rss30, best[V_PATC].rss30, best[V_PAT16].rss30);
            over_mem += best[V_PAT].heap > 1.10 * best[V_TRIE].heap;
            over_mem_c += best[V_PATC].heap > 1.10 * best[V_TRIE].heap;
            printf("  %-16s %s\n", "walk checksum", best[V_TRIE].walksum == best[V_PAT].walksum ? "trie == pat" : "MISMATCH");
        }
    }
    if (getloadavg(load, 3) == 3)
        printf("\nload %.2f %.2f %.2f\n", load[0], load[1], load[2]);
    printf("PARITY pat (set mode, no counts): %s (%d of %d CPU cells over 1.10x trie; heap over 1.10x in %d shape/N)\n", over_cpu || over_mem ? "NO" : "yes", over_cpu, cells, over_mem);
    printf("PARITY patc (set mode, counts):   %s (%d of %d CPU cells over 1.10x trie; heap over 1.10x in %d shape/N)\n", over_cpu_c || over_mem_c ? "NO" : "yes", over_cpu_c, cells, over_mem_c);
    return 0;
}
