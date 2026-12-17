// covers: c:src/mm/js_malloc.inc.c c:src/engine-internal.h -- the engine block allocator against a reference model
// (tests/lib/dyn-jsmalloc-model.h), on the ASan+UBSan engine objects. Under ASan the allocator defaults to one system
// block per allocation (ASan sees every block); DYNAJS_MALLOC_POOLS=1 turns the size-class pools on with free blocks
// poisoned, so the pool code itself runs under the sanitizers here.
//  classes:  every size 0..600 in both modes reports the model's usable size and keeps its bytes;
//  release:  5000 pooled blocks of one class take arenas from the system; free + GC returns all but one empty arena;
//  random:   seeded op sequences (dyn-fuzzkit) in both modes: alloc/zalloc/realloc/free/bursts/GC/stats/injected failures;
//  oom:      one scenario with the Nth system allocation refused, for every N until a run completes untouched;
//  poison:   (ASan) a write or read after free, a double free (also one past the 64-entry quick list) and an in-place realloc after free
//            of a pooled block each stop with
//            use-after-poison; with the pools off, and by default (variable unset), the same faults are ASan heap-use-after-free; a clean
//            alloc/realloc/free run exits 0;
//  seeds:    --emit-seeds DIR writes the fuzz seeds of src/fuzz/corpus_jsmalloc.
// Usage: test_malloc_pool_model [--emit-seeds DIR]
#include "../lib/dyn-jsmalloc-model.h"
#include "../lib/dyn-fuzzkit.h"
#include <signal.h>
#include <sys/wait.h>

static void t_classes(void)
{
    int pools;
    size_t size;
    for (pools = 0; pools < 2; pools++) {
        jm_t* m = jm_open(pools);
        for (size = 0; size <= 600; size++) {
            jm_alloc(m, &m->slot[size % JM_SLOTS], size, (int)(size & 1));
            if (size % 97 == 0)
                jm_stats(m);
        }
        jm_verify_all(m, "classes: contents changed");
        jm_close(m);
    }
    printf("classes ok\n");
}

static void t_release(void)
{
    enum { N = 5000 };
    static uint8_t* p[N];
    static jm_sys_t jm_sys;
    JSRuntime* rt;
    size_t base, peak, i;
    memset(&jm_sys, 0, sizeof(jm_sys));
    setenv("DYNAJS_MALLOC_POOLS", "1", 1);
    rt = JS_NewRuntime2(&jm_mf, &jm_sys);
    JS_RunGC(rt);
    base = jm_sys.live;
    for (i = 0; i < N; i++) {
        p[i] = js_malloc_rt(rt, 64);
        FK_CHECK(p[i] != NULL, "release: alloc %zu failed", i);
        memset(p[i], (int)i, 64);
    }
    peak = jm_sys.live - base;
    FK_CHECK(peak >= (size_t)N * 72 / 4096 && peak <= (size_t)N * 72 / 4096 + 3, "release: %zu arenas for %d blocks of 72 bytes", peak, N);
    for (i = 0; i < N; i += 2)
        js_free_rt(rt, p[i]);
    for (i = 1; i < N; i += 2)
        js_free_rt(rt, p[i]);
    JS_RunGC(rt);
    FK_CHECK(jm_sys.live - base <= 1, "release: %zu arenas kept after free + GC (at most 1 allowed)", jm_sys.live - base);
    JS_FreeRuntime(rt);
    FK_CHECK(jm_sys.live == 0 && jm_sys.bytes == 0, "release: %zu system blocks left after JS_FreeRuntime", jm_sys.live);
    printf("release ok (peak %zu arenas)\n", peak);
}

static size_t gen_ops(fk_rng_t* r, uint8_t* buf, size_t cap, int pools)
{
    static const uint8_t pick[20] = { 0, 1, 2, 3, 0, 1, 2, 3, 4, 5, 4, 5, 6, 7, 6, 7, 8, 9, 10, 13 };
    size_t n = 1 + 4 * (size_t)(1 + fk_size(r, (uint32_t)(cap / 4 - 1))), i;
    buf[0] = (uint8_t)pools;
    for (i = 1; i + 4 <= n; i += 4) {
        uint32_t k = fk_below(r, 100);
        buf[i] = k < 94 ? pick[k % 20] : k < 97 ? 11 : 12;
        buf[i] |= (uint8_t)(fk_below(r, 2) << 4);
        buf[i + 1] = (uint8_t)fk_next(r);
        buf[i + 2] = (uint8_t)fk_next(r);
        buf[i + 3] = (uint8_t)fk_next(r);
    }
    return n;
}

static void t_random(void)
{
    static uint8_t buf[1 + 4 * 2048];
    unsigned it, iters = 150;
    const char* e = getenv("DYN_FUZZ_ITERS");
    unsigned long ops = 0;
    if (e && atoi(e) > 0)
        iters *= (unsigned)atoi(e);
    for (it = 0; it < iters; it++) {
        char name[32];
        fk_rng_t r;
        snprintf(name, sizeof(name), "random-%u", it);
        r = fk_stream(name);
        size_t n = gen_ops(&r, buf, sizeof(buf), (int)(it & 1));
        jm_run(buf, n, 0);
        ops += (unsigned long)(n / 4);
    }
    printf("random ok (%u sequences, %lu ops)\n", iters, ops);
}

static void t_oom(void)
{
    static uint8_t buf[1 + 4 * 120];
    int pools;
    for (pools = 0; pools < 2; pools++) {
        fk_rng_t r = fk_stream(pools ? "oom-pools" : "oom-large");
        size_t n = gen_ops(&r, buf, sizeof(buf), pools), i;
        long nth, swept = 0;
        jm_t* m = jm_open(pools);
        for (i = 1; i + 4 <= n; i += 4)
            if ((buf[i] & 15) == 12)
                buf[i] = 13;
        buf[1] = 8;
        buf[2] = 0;
        buf[3] = 0x3c;
        buf[4] = 199;
        buf[5] = 8;
        buf[6] = 200;
        buf[7] = 0x3a;
        buf[8] = 199;
        for (nth = 1; nth < 4000; nth++) {
            unsigned long hits = m->sys.fail_hits;
            m->sys.fail_at = nth;
            jm_ops(m, buf + 1, n - 1);
            hits = m->sys.fail_hits - hits;
            jm_reset(m);
            swept++;
            if (hits == 0)
                break;
        }
        jm_close(m);
        FK_CHECK(swept >= 200 && swept < 4000, "oom: pools=%d swept %ld failure points", pools, swept);
        printf("oom ok (pools=%d, %ld failure points)\n", pools, swept);
    }
}

#if defined(__SANITIZE_ADDRESS__)
static int death(int pools, int fault, const char* expect)
{
    int fd[2], st = 0;
    pid_t pid;
    char out[65536], sink[4096];
    size_t n = 0;
    ssize_t k;
    if (pipe(fd) != 0)
        return -1;
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        static jm_sys_t jm_sys;
        JSRuntime* rt;
        volatile uint8_t* p;
        uint8_t* q;
        dup2(fd[1], 2);
        close(fd[0]);
        close(fd[1]);
        if (pools < 0)
            unsetenv("DYNAJS_MALLOC_POOLS");
        else
            setenv("DYNAJS_MALLOC_POOLS", pools ? "1" : "0", 1);
        rt = JS_NewRuntime2(&jm_mf, &jm_sys);
        q = js_malloc_rt(rt, 40);
        memset(q, 1, 40);
        q = js_realloc_rt(rt, q, 44);
        q = js_realloc_rt(rt, q, 300);
        memset(q, 2, 300);
        p = q;
        js_free_rt(rt, q);
        if (fault == 1)
            p[8] = 7;
        else if (fault == 2)
            js_free_rt(rt, q);
        else if (fault == 3)
            q = js_realloc_rt(rt, q, 290);
        else if (fault == 4)
            fault = p[299];
        else if (fault == 5) {
            uint8_t* v[80];
            int i;
            for (i = 0; i < 80; i++)
                v[i] = js_malloc_rt(rt, 300);
            for (i = 0; i < 80; i++)
                js_free_rt(rt, v[i]);
            js_free_rt(rt, v[79]);
        }
        JS_FreeRuntime(rt);
        _exit(0);
    }
    close(fd[1]);
    while (n < sizeof(out) - 1 && (k = read(fd[0], out + n, sizeof(out) - 1 - n)) > 0)
        n += (size_t)k;
    out[n] = 0;
    while (read(fd[0], sink, sizeof(sink)) > 0) {
    }
    close(fd[0]);
    waitpid(pid, &st, 0);
    if (!expect)
        return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : 1;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
        return 1;
    return strstr(out, expect) ? 0 : 2;
}

static void t_poison(void)
{
    static const char* const name[] = { "clean", "write after free", "double free", "realloc after free", "read after free", "double free past the quick list" };
    int f;
    for (f = 0; f <= 5; f++) {
        int a = death(1, f, f ? "use-after-poison" : NULL);
        int b = death(0, f, f ? "heap-use-after-free" : NULL);
        int c = death(-1, f, f ? "heap-use-after-free" : NULL);
        FK_CHECK(a == 0, "poison: pools on, %s: %s", name[f], a == 1 ? (f ? "not detected" : "clean run failed") : "wrong report");
        FK_CHECK(b == 0, "poison: pools off, %s: %s", name[f], b == 1 ? (f ? "not detected" : "clean run failed") : "wrong report");
        FK_CHECK(c == 0, "poison: default (no DYNAJS_MALLOC_POOLS), %s: %s", name[f], c == 1 ? (f ? "not detected" : "clean run failed") : "wrong report");
    }
    printf("poison ok\n");
}
#endif

static int emit(const char* dir, const char* name, const uint8_t* d, size_t n)
{
    char path[1024];
    FILE* f;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    f = fopen(path, "wb");
    if (!f || fwrite(d, 1, n, f) != n || fclose(f) != 0) {
        printf("FAIL: cannot write %s\n", path);
        return 1;
    }
    return 0;
}

static int emit_seeds(const char* dir)
{
    static const uint8_t fill_release[] = { 1, 8, 0, 0x3a, 255, 0x18, 0, 0x3a, 255, 9, 0, 0, 255, 0x19, 0, 0, 255, 10, 0, 0, 0, 11, 0, 0, 0 };
    static const uint8_t grow[] = { 1, 0, 1, 7, 0, 6, 1, 1, 0x21, 6, 1, 1, 0x62, 6, 1, 3, 7, 6, 1, 3, 20, 6, 1, 4, 9, 6, 1, 5, 200, 6, 1, 0, 0, 13, 1, 0, 0 };
    static const uint8_t large_only[] = { 0, 0, 1, 5, 90, 3, 2, 4, 3, 6, 1, 6, 9, 7, 2, 2, 10, 4, 1, 0, 0, 11, 0, 0, 0 };
    static const uint8_t hostile_oom[] = { 1, 12, 0, 0, 0, 8, 0, 0x4a, 200, 12, 1, 0, 0, 0, 3, 4, 77, 12, 2, 0, 0, 6, 3, 5, 120, 9, 0, 1, 99, 10, 0, 0, 0 };
    static const uint8_t hostile_zero[] = { 1, 0, 5, 0, 0, 6, 5, 0, 0, 6, 5, 1, 0, 6, 5, 0, 0, 0, 6, 0, 0, 4, 6, 0, 0, 3, 7, 0, 0, 7, 7, 3, 8 };
    return emit(dir, "valid_fill_release.bin", fill_release, sizeof(fill_release)) | emit(dir, "valid_grow_chain.bin", grow, sizeof(grow))
        | emit(dir, "valid_large_only.bin", large_only, sizeof(large_only)) | emit(dir, "hostile_oom_points.bin", hostile_oom, sizeof(hostile_oom))
        | emit(dir, "hostile_zero_size.bin", hostile_zero, sizeof(hostile_zero));
}

int main(int argc, char** argv)
{
    if (argc == 3 && strcmp(argv[1], "--emit-seeds") == 0)
        return emit_seeds(argv[2]);
    fk_init("test_malloc_pool_model");
    fk_case = "classes";
    t_classes();
    fk_case = "release";
    t_release();
    fk_case = "random";
    t_random();
    fk_case = "oom";
    t_oom();
#if defined(__SANITIZE_ADDRESS__)
    fk_case = "poison";
    t_poison();
#else
    printf("SKIP poison: not an ASan build\n");
#endif
    return fk_done("test_malloc_pool_model");
}
