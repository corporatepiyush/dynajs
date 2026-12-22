// tests/lib/dyn-jsmalloc-model.h -- reference model of the engine block allocator (src/mm/js_malloc.inc.c), shared by
// tests/core/test_malloc_pool_model.c and src/fuzz/fuzz_jsmalloc.c. It drives js_malloc_rt/js_mallocz_rt/js_realloc_rt/
// js_free_rt on a runtime built over a counting, failure-injecting JSMallocFunctions and aborts on a broken invariant:
// usable size == the model's size class (pooled) or the request (large), 8-byte alignment, no overlap between live
// blocks, contents and the ptr-4 refcount word kept across realloc/GC/neighbour churn, realloc in place exactly when
// the class fits, NULL only when the system allocator refused (old block intact), at most one empty arena per size
// class retained after everything is freed and collected, and nothing at all left after JS_FreeRuntime.
// Input: byte 0 bit 0 = pools on; then 4-byte ops (op, slot, size selector, size argument).
#ifndef DYN_JSMALLOC_MODEL_H
#define DYN_JSMALLOC_MODEL_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dynajs.h"

#define JM_SLOTS 512
#define JM_CLASSES 31
#define JM_MAX_POOLED 504

typedef union {
    max_align_t align;
    size_t n;
} jm_hdr;

typedef struct {
    size_t live, bytes;
    long fail_at;
    unsigned long fail_hits, calls;
} jm_sys_t;

typedef struct {
    uint8_t* p;
    size_t size;
    uint32_t seed;
    uint8_t kind;
} jm_slot;

enum { JM_FREE = 0, JM_POOLED, JM_LARGE, JM_ZERO };

typedef struct {
    JSRuntime* rt;
    jm_sys_t sys;
    int pools;
    size_t baseline;
    uint32_t next_seed;
    jm_slot slot[JM_SLOTS];
} jm_t;

static const uint16_t jm_classes[JM_CLASSES] = { 16, 24, 32, 40, 48, 56, 64, 72, 80, 88, 96, 104, 112, 120, 128, 144, 160,
    176, 192, 208, 224, 240, 256, 288, 320, 352, 384, 416, 448, 480, 512 };

static void jm_die(const char* what)
{
    fprintf(stderr, "jsmalloc model: %s\n", what);
    abort();
}

static int jm_refuse(jm_sys_t* y)
{
    y->calls++;
    if (y->fail_at > 0 && --y->fail_at == 0) {
        y->fail_hits++;
        return 1;
    }
    return 0;
}

static void* jm_sys_malloc(JSMallocState* s, size_t n)
{
    jm_hdr* h;
    jm_sys_t* y = s->opaque;
    if (n == 0)
        n = 1;
    if (jm_refuse(y))
        return NULL;
    h = malloc(sizeof(*h) + n);
    if (!h)
        return NULL;
    h->n = n;
    y->live++;
    y->bytes += n;
    s->malloc_count++;
    s->malloc_size += n;
    return h + 1;
}

static void jm_sys_free(JSMallocState* s, void* p)
{
    jm_hdr* h;
    jm_sys_t* y = s->opaque;
    if (!p)
        return;
    h = (jm_hdr*)p - 1;
    if (y->live == 0 || y->bytes < h->n)
        jm_die("system free without a matching allocation");
    y->live--;
    y->bytes -= h->n;
    s->malloc_count--;
    s->malloc_size -= h->n;
    free(h);
}

static void* jm_sys_realloc(JSMallocState* s, void* p, size_t n)
{
    jm_hdr *h, *nh;
    jm_sys_t* y = s->opaque;
    size_t old;
    if (!p)
        return n ? jm_sys_malloc(s, n) : NULL;
    if (n == 0) {
        jm_sys_free(s, p);
        return NULL;
    }
    if (jm_refuse(y))
        return NULL;
    h = (jm_hdr*)p - 1;
    old = h->n;
    nh = realloc(h, sizeof(*nh) + n);
    if (!nh)
        return NULL;
    nh->n = n;
    y->bytes += n;
    y->bytes -= old;
    s->malloc_size += n;
    s->malloc_size -= old;
    return nh + 1;
}

static size_t jm_sys_usable(const void* p)
{
    return ((const jm_hdr*)p - 1)->n;
}

static const JSMallocFunctions jm_mf = { jm_sys_malloc, jm_sys_free, jm_sys_realloc, jm_sys_usable };

static size_t jm_class_usable(size_t size)
{
    size_t total = ((size + 7) & ~(size_t)7) + 8;
    int i;
    for (i = 0; i < JM_CLASSES; i++)
        if (jm_classes[i] >= total)
            return (size_t)jm_classes[i] - 8;
    jm_die("model: size has no class");
    return 0;
}

static uint8_t jm_byte(uint32_t seed, size_t i)
{
    uint32_t x = seed ^ ((uint32_t)i * 0x9E3779B1u);
    x ^= x >> 15;
    x *= 0x85EBCA6Bu;
    x ^= x >> 13;
    return (uint8_t)x;
}

static void jm_fill(jm_slot* s)
{
    size_t i;
    for (i = 0; i < s->size; i++)
        s->p[i] = jm_byte(s->seed, i);
    memcpy(s->p - 4, &s->seed, 4);
}

static void jm_verify(const jm_slot* s, size_t n, const char* what)
{
    size_t i;
    uint32_t rc;
    if (s->kind == JM_FREE || s->kind == JM_ZERO)
        return;
    for (i = 0; i < n; i++)
        if (s->p[i] != jm_byte(s->seed, i))
            jm_die(what);
    memcpy(&rc, s->p - 4, 4);
    if (rc != s->seed)
        jm_die("the refcount word at ptr-4 changed");
}

static void jm_adopt(jm_t* m, jm_slot* s, uint8_t* p, size_t size, int zeroed)
{
    size_t usable = js_malloc_usable_size_rt(m->rt, p), want, i;
    int k;
    if (size == 0) {
        if (usable != 0)
            jm_die("zero-size block reports a usable size");
        s->p = p;
        s->size = 0;
        s->kind = JM_ZERO;
        return;
    }
    if ((uintptr_t)p & 7)
        jm_die("block is not 8-byte aligned");
    s->kind = (m->pools && size <= JM_MAX_POOLED) ? JM_POOLED : JM_LARGE;
    want = s->kind == JM_POOLED ? jm_class_usable(size) : size;
    if (usable != want)
        jm_die("usable size differs from the model's size class");
    if (zeroed)
        for (i = 0; i < size; i++)
            if (p[i] != 0)
                jm_die("js_mallocz_rt returned non-zero bytes");
    for (k = 0; k < JM_SLOTS; k++) {
        const jm_slot* o = &m->slot[k];
        if (o == s || o->kind == JM_FREE || o->kind == JM_ZERO)
            continue;
        if (p - 8 < o->p + o->size && o->p - 8 < p + usable)
            jm_die("two live blocks overlap");
    }
    s->p = p;
    s->size = usable;
    s->seed = m->next_seed++ * 0x9E3779B1u + 1;
    jm_fill(s);
}

static void jm_free(jm_t* m, jm_slot* s)
{
    if (s->kind == JM_FREE)
        return;
    jm_verify(s, s->size, "block contents changed before free");
    js_free_rt(m->rt, s->p);
    s->kind = JM_FREE;
    s->p = NULL;
}

static void jm_alloc(jm_t* m, jm_slot* s, size_t size, int zeroed)
{
    unsigned long hits = m->sys.fail_hits;
    uint8_t* p;
    jm_free(m, s);
    p = zeroed ? js_mallocz_rt(m->rt, size) : js_malloc_rt(m->rt, size);
    if (!p) {
        if (m->sys.fail_hits == hits)
            jm_die("allocation returned NULL although the system allocator did not refuse");
        return;
    }
    if (m->sys.fail_hits != hits)
        jm_die("allocation succeeded although the system allocator refused");
    jm_adopt(m, s, p, size, zeroed);
}

static void jm_realloc(jm_t* m, jm_slot* s, size_t size)
{
    unsigned long hits = m->sys.fail_hits;
    jm_slot old = *s;
    uint8_t* q;
    size_t keep, i, usable;
    if (s->kind == JM_FREE) {
        q = js_realloc_rt(m->rt, NULL, size);
        if (!q) {
            if (m->sys.fail_hits == hits)
                jm_die("realloc(NULL) returned NULL although the system allocator did not refuse");
            return;
        }
        jm_adopt(m, s, q, size, 0);
        return;
    }
    jm_verify(s, s->size, "block contents changed before realloc");
    q = js_realloc_rt(m->rt, s->p, size);
    if (size == 0) {
        if (q)
            jm_die("realloc to 0 returned a block");
        s->kind = JM_FREE;
        s->p = NULL;
        return;
    }
    if (!q) {
        if (m->sys.fail_hits == hits)
            jm_die("realloc returned NULL although the system allocator did not refuse");
        jm_verify(s, s->size, "failed realloc damaged the old block");
        return;
    }
    if (m->sys.fail_hits != hits)
        jm_die("realloc succeeded although the system allocator refused");
    if (old.kind == JM_ZERO) {
        jm_adopt(m, s, q, size, 0);
        return;
    }
    usable = js_malloc_usable_size_rt(m->rt, q);
    if (old.kind == JM_POOLED) {
        if (size <= old.size) {
            if (q != old.p || usable != old.size)
                jm_die("pooled realloc that fits its class moved or changed size");
            keep = old.size;
        } else {
            if (q == old.p)
                jm_die("pooled realloc beyond its class stayed in place");
            s->kind = size <= JM_MAX_POOLED ? JM_POOLED : JM_LARGE;
            if (usable != (s->kind == JM_POOLED ? jm_class_usable(size) : size))
                jm_die("usable size after a moving realloc differs from the model");
            keep = old.size;
        }
    } else {
        if (usable != size)
            jm_die("large realloc usable size differs from the request");
        keep = old.size < size ? old.size : size;
    }
    if ((uintptr_t)q & 7)
        jm_die("realloc result is not 8-byte aligned");
    s->p = q;
    s->size = keep < usable ? keep : usable;
    jm_verify(s, s->size, "realloc lost the kept prefix or the refcount word");
    for (i = 0; i < JM_SLOTS; i++) {
        const jm_slot* o = &m->slot[i];
        if (o == s || o->kind == JM_FREE || o->kind == JM_ZERO)
            continue;
        if (q - 8 < o->p + o->size && o->p - 8 < q + usable)
            jm_die("realloc result overlaps a live block");
    }
    s->size = usable;
    s->seed = m->next_seed++ * 0x9E3779B1u + 1;
    jm_fill(s);
}

static void jm_verify_all(jm_t* m, const char* what)
{
    int k;
    for (k = 0; k < JM_SLOTS; k++)
        jm_verify(&m->slot[k], m->slot[k].size, what);
}

static void jm_stats(jm_t* m)
{
    JSMemoryUsage mu;
    size_t sum = 0;
    int k;
    JS_ComputeMemoryUsage(m->rt, &mu);
    if ((size_t)mu.malloc_count != m->sys.live || (size_t)mu.malloc_size != m->sys.bytes)
        jm_die("JS_ComputeMemoryUsage disagrees with the system allocator's books");
    for (k = 0; k < JM_SLOTS; k++)
        if (m->slot[k].kind == JM_POOLED || m->slot[k].kind == JM_LARGE)
            sum += m->slot[k].size;
    if (m->sys.bytes < sum)
        jm_die("live usable bytes exceed the bytes taken from the system");
}

static size_t jm_size(uint8_t sel, uint8_t x)
{
    switch (sel & 7) {
    case 0:
        return x & 63;
    case 1:
        return (size_t)jm_classes[x % JM_CLASSES] - 8 + (size_t)((x >> 5) % 3) - 1;
    case 2:
        return (size_t)x * 2;
    case 3:
        return 496 + (size_t)(x % 24);
    case 4:
        return 512 + (size_t)x * 8;
    case 5:
        return (size_t)x * x;
    case 6:
        return (size_t)x * 257;
    default:
        return 1 + (size_t)(x & 7);
    }
}

static jm_t* jm_open(int pools)
{
    jm_t* m = calloc(1, sizeof(*m));
    if (!m)
        jm_die("model: out of memory");
    setenv("DYNAJS_MALLOC_POOLS", pools ? "1" : "0", 1);
    m->pools = pools;
    m->rt = JS_NewRuntime2(&jm_mf, &m->sys);
    if (!m->rt)
        jm_die("JS_NewRuntime2 failed");
    JS_RunGC(m->rt);
    m->baseline = m->sys.live;
    return m;
}

static size_t jm_reset(jm_t* m)
{
    size_t kept;
    int k;
    m->sys.fail_at = 0;
    for (k = 0; k < JM_SLOTS; k++)
        jm_free(m, &m->slot[k]);
    JS_RunGC(m->rt);
    if (m->sys.live < m->baseline)
        jm_die("fewer system blocks than the runtime started with");
    kept = m->sys.live - m->baseline;
    if (kept > (m->pools ? JM_CLASSES : 0))
        jm_die("more than one empty arena per size class retained after free + GC");
    jm_stats(m);
    return kept;
}

static size_t jm_close(jm_t* m)
{
    size_t kept = jm_reset(m);
    JS_FreeRuntime(m->rt);
    if (m->sys.live != 0 || m->sys.bytes != 0)
        jm_die("JS_FreeRuntime left system blocks behind");
    free(m);
    return kept;
}

static void jm_ops(jm_t* m, const uint8_t* d, size_t n)
{
    size_t i;
    unsigned k, cnt;
    for (i = 0; i + 4 <= n; i += 4) {
        unsigned op = d[i] & 15, si = (unsigned)d[i + 1] | ((unsigned)(d[i] >> 4) & 1) << 8;
        size_t size = jm_size(d[i + 2], d[i + 3]);
        jm_slot* s = &m->slot[si];
        switch (op) {
        case 0:
        case 1:
        case 2:
            jm_alloc(m, s, size, 0);
            break;
        case 3:
            jm_alloc(m, s, size, 1);
            break;
        case 4:
        case 5:
        case 15:
            jm_free(m, s);
            break;
        case 6:
        case 7:
        case 14:
            jm_realloc(m, s, size);
            break;
        case 8:
            cnt = (unsigned)d[i + 3] + 1;
            size = jm_size(d[i + 2], (uint8_t)(d[i + 2] >> 3));
            for (k = 0; k < cnt; k++)
                jm_alloc(m, &m->slot[(si + k) % JM_SLOTS], size, 0);
            break;
        case 9:
            cnt = (unsigned)d[i + 3] + 1;
            for (k = 0; k < cnt; k++)
                jm_free(m, &m->slot[(si + k * (1 + (d[i + 2] & 3))) % JM_SLOTS]);
            break;
        case 10:
            m->sys.fail_at = 0;
            JS_RunGC(m->rt);
            jm_verify_all(m, "block contents changed across JS_RunGC");
            break;
        case 11:
            jm_stats(m);
            break;
        case 12:
            m->sys.fail_at = (long)(d[i + 1] % 3) + 1;
            break;
        default:
            jm_verify(s, s->size, "block contents changed");
            break;
        }
    }
    jm_verify_all(m, "block contents changed by a neighbour");
}

static size_t jm_run(const uint8_t* d, size_t n, long fail_at)
{
    jm_t* m;
    if (n < 1)
        return 0;
    m = jm_open(d[0] & 1);
    m->sys.fail_at = fail_at;
    jm_ops(m, d + 1, n - 1);
    return jm_close(m);
}
#endif
