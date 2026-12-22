/*
 * fault-interpose.c -- libc allocation fault injection for tests: makes the Nth malloc/calloc/realloc/strdup/strndup/
 * posix_memalign/aligned_alloc call return NULL with errno ENOMEM, so the failure paths of code that allocates through libc
 * (the engine allocator hook in tests/lib/dyn-oomrt.h does not see those) run deterministically.
 *
 * Build:  sh tools/fault-interpose.sh            (prints .obj/fault-interpose.dylib or .so)
 * Load:   macOS  DYLD_INSERT_LIBRARIES=<lib> prog      (dyld __DATA,__interpose; the program must not be hardened or system)
 *         Linux  LD_PRELOAD=<lib> prog
 * Not usable with an ASan/TSan binary: the sanitizer runtime owns the malloc family.
 *
 * Environment (read once at load):
 *   DYN_FAULT_NTH=n      fail the nth counted call (1-based) after the skip; 0 or unset: count only, never fail
 *   DYN_FAULT_SKIP=k     the first k counted calls always succeed (the failing call is number k+n)
 *   DYN_FAULT_ONLY=a,b   only these functions are counted and can fail (malloc,calloc,realloc,strdup,strndup,posix_memalign,
 *                        aligned_alloc); default all
 *   DYN_FAULT_STICKY=1   the nth call and every counted call after it fail
 *   DYN_FAULT_WINDOW=1   start disarmed: nothing is counted until the program calls getenv("##FAULT-ARM##") (JS: sys.getEnv);
 *                        getenv("##FAULT-OFF##") disarms again. Arming zeroes the counters, so startup allocations are never hit.
 *                        Unset: armed from load.
 *   DYN_FAULT_REPORT=1   at normal exit write one line to fd 2: FAULTPROBE calls=N injected=M live=L
 *                        (calls = counted calls while armed, live = successful allocations minus frees while armed)
 * In-process control (a C test finds these with dlsym(RTLD_DEFAULT, name) when the library is loaded):
 *   void dyn_fault_configure(unsigned long long nth, unsigned long long skip, unsigned mask, int sticky)
 *        mask 0 = every function, else OR of 1 malloc, 2 calloc, 4 realloc, 8 strdup, 16 strndup, 32 posix_memalign, 64
 *        aligned_alloc; zeroes the counters and arms
 *   void dyn_fault_disarm(void)
 *   void dyn_fault_stats(unsigned long long* calls, unsigned long long* injected, long long* live)
 * Counters are C11 atomics: thread safe and async-signal safe, and the library never allocates.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __APPLE__
#include <crt_externs.h>
#else
#include <dlfcn.h>
extern char** environ;
#endif

enum {
    F_MALLOC = 1,
    F_CALLOC = 2,
    F_REALLOC = 4,
    F_STRDUP = 8,
    F_STRNDUP = 16,
    F_POSIX_MEMALIGN = 32,
    F_ALIGNED_ALLOC = 64,
    F_ALL = 127
};

static const struct {
    const char* name;
    unsigned bit;
} FN[] = {
    { "malloc", F_MALLOC }, { "calloc", F_CALLOC }, { "realloc", F_REALLOC }, { "strdup", F_STRDUP },
    { "strndup", F_STRNDUP }, { "posix_memalign", F_POSIX_MEMALIGN }, { "aligned_alloc", F_ALIGNED_ALLOC }
};

static _Atomic int g_armed;
static _Atomic unsigned long long g_nth, g_skip, g_seen, g_injected;
static _Atomic unsigned g_mask = F_ALL;
static _Atomic int g_sticky, g_report;
static _Atomic long long g_live;

static int should_fail(unsigned bit)
{
    unsigned long long i, nth, k;
    if (!atomic_load_explicit(&g_armed, memory_order_relaxed))
        return 0;
    if (!(atomic_load_explicit(&g_mask, memory_order_relaxed) & bit))
        return 0;
    i = atomic_fetch_add_explicit(&g_seen, 1, memory_order_relaxed) + 1;
    nth = atomic_load_explicit(&g_nth, memory_order_relaxed);
    if (!nth)
        return 0;
    if (i <= atomic_load_explicit(&g_skip, memory_order_relaxed))
        return 0;
    k = i - atomic_load_explicit(&g_skip, memory_order_relaxed);
    if (k == nth || (k > nth && atomic_load_explicit(&g_sticky, memory_order_relaxed))) {
        atomic_fetch_add_explicit(&g_injected, 1, memory_order_relaxed);
        return 1;
    }
    return 0;
}

static void note_alloc(void)
{
    if (atomic_load_explicit(&g_armed, memory_order_relaxed))
        atomic_fetch_add_explicit(&g_live, 1, memory_order_relaxed);
}

static void note_free(void)
{
    if (atomic_load_explicit(&g_armed, memory_order_relaxed))
        atomic_fetch_sub_explicit(&g_live, 1, memory_order_relaxed);
}

static void zero_counters(void)
{
    atomic_store(&g_seen, 0);
    atomic_store(&g_injected, 0);
    atomic_store(&g_live, 0);
}

void dyn_fault_configure(unsigned long long nth, unsigned long long skip, unsigned mask, int sticky)
{
    atomic_store(&g_armed, 0);
    atomic_store(&g_nth, nth);
    atomic_store(&g_skip, skip);
    atomic_store(&g_mask, mask ? (mask & F_ALL) : F_ALL);
    atomic_store(&g_sticky, sticky != 0);
    zero_counters();
    atomic_store(&g_armed, 1);
}

void dyn_fault_disarm(void)
{
    atomic_store(&g_armed, 0);
}

void dyn_fault_stats(unsigned long long* calls, unsigned long long* injected, long long* live)
{
    if (calls)
        *calls = atomic_load(&g_seen);
    if (injected)
        *injected = atomic_load(&g_injected);
    if (live)
        *live = atomic_load(&g_live);
}

static void marker(const char* name)
{
    if (strncmp(name, "##FAULT-ARM##", 13) == 0) {
        atomic_store(&g_armed, 0);
        zero_counters();
        atomic_store(&g_armed, 1);
    } else if (strncmp(name, "##FAULT-OFF##", 13) == 0) {
        atomic_store(&g_armed, 0);
    }
}

#ifdef __APPLE__
#define FI_NAME(x) fi_##x
#else
#define FI_NAME(x) x

static void* (*r_malloc)(size_t);
static void* (*r_calloc)(size_t, size_t);
static void* (*r_realloc)(void*, size_t);
static void (*r_free)(void*);
static int (*r_posix_memalign)(void**, size_t, size_t);
static void* (*r_aligned_alloc)(size_t, size_t);
static char* (*r_strdup)(const char*);
static char* (*r_strndup)(const char*, size_t);
static char* (*r_getenv)(const char*);
static int r_ready;
static int r_resolving;

static unsigned char boot_buf[1 << 18] __attribute__((aligned(16)));
static size_t boot_used;

static int boot_ptr(const void* p)
{
    return p >= (const void*)boot_buf && p < (const void*)(boot_buf + sizeof boot_buf);
}

static void* boot_alloc(size_t n)
{
    size_t need = (n + 16 + 15) & ~(size_t)15;
    unsigned char* p;
    if (boot_used + need > sizeof boot_buf)
        return NULL;
    p = boot_buf + boot_used;
    boot_used += need;
    memcpy(p, &n, sizeof n);
    return p + 16;
}

static size_t boot_size(const void* p)
{
    size_t n;
    memcpy(&n, (const unsigned char*)p - 16, sizeof n);
    return n;
}

static void resolve(void)
{
    if (r_ready || r_resolving)
        return;
    r_resolving = 1;
    r_malloc = (void* (*)(size_t))dlsym(RTLD_NEXT, "malloc");
    r_calloc = (void* (*)(size_t, size_t))dlsym(RTLD_NEXT, "calloc");
    r_realloc = (void* (*)(void*, size_t))dlsym(RTLD_NEXT, "realloc");
    r_free = (void (*)(void*))dlsym(RTLD_NEXT, "free");
    r_posix_memalign = (int (*)(void**, size_t, size_t))dlsym(RTLD_NEXT, "posix_memalign");
    r_aligned_alloc = (void* (*)(size_t, size_t))dlsym(RTLD_NEXT, "aligned_alloc");
    r_strdup = (char* (*)(const char*))dlsym(RTLD_NEXT, "strdup");
    r_strndup = (char* (*)(const char*, size_t))dlsym(RTLD_NEXT, "strndup");
    r_getenv = (char* (*)(const char*))dlsym(RTLD_NEXT, "getenv");
    r_ready = r_malloc && r_calloc && r_realloc && r_free;
    r_resolving = 0;
}

#define READY() (r_ready || (resolve(), r_ready))
#endif

void* FI_NAME(malloc)(size_t n)
{
    void* p;
#ifdef __APPLE__
    if (should_fail(F_MALLOC)) {
        errno = ENOMEM;
        return NULL;
    }
    p = malloc(n);
#else
    if (!READY())
        return boot_alloc(n ? n : 1);
    if (should_fail(F_MALLOC)) {
        errno = ENOMEM;
        return NULL;
    }
    p = r_malloc(n);
#endif
    if (p)
        note_alloc();
    return p;
}

void* FI_NAME(calloc)(size_t a, size_t b)
{
    void* p;
#ifdef __APPLE__
    if (should_fail(F_CALLOC)) {
        errno = ENOMEM;
        return NULL;
    }
    p = calloc(a, b);
#else
    if (!READY()) {
        size_t t;
        if (__builtin_mul_overflow(a, b, &t))
            return NULL;
        p = boot_alloc(t ? t : 1);
        if (p)
            memset(p, 0, t);
        return p;
    }
    if (should_fail(F_CALLOC)) {
        errno = ENOMEM;
        return NULL;
    }
    p = r_calloc(a, b);
#endif
    if (p)
        note_alloc();
    return p;
}

void* FI_NAME(realloc)(void* old, size_t n)
{
    void* p;
#ifdef __APPLE__
    if (should_fail(F_REALLOC)) {
        errno = ENOMEM;
        return NULL;
    }
    p = realloc(old, n);
#else
    if (old && boot_ptr(old)) {
        size_t on = boot_size(old);
        p = READY() ? r_malloc(n ? n : 1) : boot_alloc(n ? n : 1);
        if (p)
            memcpy(p, old, on < n ? on : n);
        return p;
    }
    if (!READY())
        return boot_alloc(n ? n : 1);
    if (should_fail(F_REALLOC)) {
        errno = ENOMEM;
        return NULL;
    }
    p = r_realloc(old, n);
#endif
    if (p && !old)
        note_alloc();
    if (!p && n == 0 && old)
        note_free();
    return p;
}

void FI_NAME(free)(void* p)
{
    if (!p)
        return;
#ifdef __APPLE__
    free(p);
#else
    if (boot_ptr(p) || !READY())
        return;
    r_free(p);
#endif
    note_free();
}

int FI_NAME(posix_memalign)(void** out, size_t align, size_t n)
{
    int rc;
    if (should_fail(F_POSIX_MEMALIGN))
        return ENOMEM;
#ifdef __APPLE__
    rc = posix_memalign(out, align, n);
#else
    if (!READY() || !r_posix_memalign)
        return ENOMEM;
    rc = r_posix_memalign(out, align, n);
#endif
    if (rc == 0)
        note_alloc();
    return rc;
}

void* FI_NAME(aligned_alloc)(size_t align, size_t n)
{
    void* p;
    if (should_fail(F_ALIGNED_ALLOC)) {
        errno = ENOMEM;
        return NULL;
    }
#ifdef __APPLE__
    p = aligned_alloc(align, n);
#else
    if (!READY() || !r_aligned_alloc) {
        errno = ENOMEM;
        return NULL;
    }
    p = r_aligned_alloc(align, n);
#endif
    if (p)
        note_alloc();
    return p;
}

char* FI_NAME(strdup)(const char* s)
{
    char* p;
    if (should_fail(F_STRDUP)) {
        errno = ENOMEM;
        return NULL;
    }
#ifdef __APPLE__
    p = strdup(s);
#else
    if (!READY() || !r_strdup)
        return NULL;
    p = r_strdup(s);
#endif
    if (p)
        note_alloc();
    return p;
}

char* FI_NAME(strndup)(const char* s, size_t n)
{
    char* p;
    if (should_fail(F_STRNDUP)) {
        errno = ENOMEM;
        return NULL;
    }
#ifdef __APPLE__
    p = strndup(s, n);
#else
    if (!READY() || !r_strndup)
        return NULL;
    p = r_strndup(s, n);
#endif
    if (p)
        note_alloc();
    return p;
}

char* FI_NAME(getenv)(const char* name)
{
    if (name[0] == '#' && name[1] == '#')
        marker(name);
#ifdef __APPLE__
    return getenv(name);
#else
    if (!READY() || !r_getenv)
        return NULL;
    return r_getenv(name);
#endif
}

static const char* envget(const char* name)
{
    size_t n = strlen(name);
#ifdef __APPLE__
    char** e = *_NSGetEnviron();
#else
    char** e = environ;
#endif
    for (; e && *e; e++)
        if (strncmp(*e, name, n) == 0 && (*e)[n] == '=')
            return *e + n + 1;
    return NULL;
}

static unsigned long long envnum(const char* name)
{
    const char* v = envget(name);
    unsigned long long r = 0;
    if (!v)
        return 0;
    for (; *v >= '0' && *v <= '9'; v++)
        r = r * 10 + (unsigned long long)(*v - '0');
    return r;
}

static unsigned parse_mask(const char* v)
{
    unsigned m = 0;
    while (*v) {
        size_t i, n = 0;
        while (v[n] && v[n] != ',')
            n++;
        for (i = 0; i < sizeof FN / sizeof FN[0]; i++)
            if (strlen(FN[i].name) == n && strncmp(FN[i].name, v, n) == 0)
                m |= FN[i].bit;
        v += n;
        if (*v == ',')
            v++;
    }
    return m;
}

static size_t put_num(char* o, unsigned long long v)
{
    char t[24];
    size_t n = 0, i;
    do {
        t[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    for (i = 0; i < n; i++)
        o[i] = t[n - 1 - i];
    return n;
}

static size_t put_str(char* o, const char* s)
{
    size_t n = strlen(s);
    memcpy(o, s, n);
    return n;
}

__attribute__((destructor)) static void fault_report(void)
{
    char line[160];
    size_t n = 0;
    long long live;
    if (!atomic_load(&g_report))
        return;
    n += put_str(line + n, "FAULTPROBE calls=");
    n += put_num(line + n, atomic_load(&g_seen));
    n += put_str(line + n, " injected=");
    n += put_num(line + n, atomic_load(&g_injected));
    n += put_str(line + n, " live=");
    live = atomic_load(&g_live);
    if (live < 0) {
        line[n++] = '-';
        live = -live;
    }
    n += put_num(line + n, (unsigned long long)live);
    line[n++] = '\n';
    if (write(2, line, n) < 0) {
    }
}

__attribute__((constructor)) static void fault_init(void)
{
    const char* only = envget("DYN_FAULT_ONLY");
    const char* sticky = envget("DYN_FAULT_STICKY");
    const char* window = envget("DYN_FAULT_WINDOW");
    const char* report = envget("DYN_FAULT_REPORT");
    unsigned m = only ? parse_mask(only) : F_ALL;
    atomic_store(&g_nth, envnum("DYN_FAULT_NTH"));
    atomic_store(&g_skip, envnum("DYN_FAULT_SKIP"));
    atomic_store(&g_mask, only && only[0] ? m : F_ALL);
    atomic_store(&g_sticky, sticky && sticky[0] == '1');
    atomic_store(&g_report, report && report[0] == '1');
    zero_counters();
    atomic_store(&g_armed, !(window && window[0] == '1'));
}

#ifdef __APPLE__
typedef struct {
    const void* replacement;
    const void* replacee;
} fi_interpose_t;
#define FI_INTERPOSE(name)                                                                   \
    __attribute__((used)) static const fi_interpose_t fi_i_##name                            \
        __attribute__((section("__DATA,__interpose"))) = { (const void*)(void*)fi_##name, \
            (const void*)(void*)name };
FI_INTERPOSE(malloc)
FI_INTERPOSE(calloc)
FI_INTERPOSE(realloc)
FI_INTERPOSE(free)
FI_INTERPOSE(posix_memalign)
FI_INTERPOSE(aligned_alloc)
FI_INTERPOSE(strdup)
FI_INTERPOSE(strndup)
FI_INTERPOSE(getenv)
#endif
