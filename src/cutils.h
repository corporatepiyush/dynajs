#ifndef CUTILS_H
#define CUTILS_H

#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
#define force_inline inline __attribute__((always_inline))
#define no_inline __attribute__((noinline))
#define __maybe_unused __attribute__((unused))
#if defined(__has_attribute)
#if __has_attribute(uninitialized)
#define JS_SCRATCH __attribute__((uninitialized))
#endif
#endif
#ifndef JS_SCRATCH
#define JS_SCRATCH
#endif

#define xglue(x, y) x##y
#define glue(x, y) xglue(x, y)
#define stringify(s) tostring(s)
#define tostring(s) #s

#ifndef offsetof
#define offsetof(type, field) ((size_t)&((type*)0)->field)
#endif
#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif
#ifndef container_of
#define container_of(ptr, type, member) ((type*)((uint8_t*)(ptr) - offsetof(type, member)))
#endif

#include "core/dyn-cdefs.h"
#include "core/dyn-ctype.h"
#ifndef DYN_UNCONST
#endif

#ifndef DYN_NAN
#endif
#ifndef DYN_INFINITY
#endif

#if !defined(_MSC_VER) && defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L
#define minimum_length(n) static n
#else
#define minimum_length(n) n
#endif

typedef int BOOL;

#ifndef FALSE
enum {
    FALSE = 0,
    TRUE = 1,
};
#endif

void pstrcpy(char* buf, int buf_size, const char* str);
char* pstrcat(char* buf, int buf_size, const char* s);
int strstart(const char* str, const char* val, const char** ptr);
int has_suffix(const char* str, const char* suffix);

static inline void memcpy_no_ub(void* dest, const void* src, size_t n)
{
    if (n)
        memcpy(dest, src, n);
}

static inline int size_mul_overflows(size_t n, size_t size)
{
    return size && n > SIZE_MAX / size;
}

static inline int max_int(int a, int b)
{
    if (a > b)
        return a;
    else
        return b;
}

static inline int min_int(int a, int b)
{
    if (a < b)
        return a;
    else
        return b;
}

static inline uint32_t max_uint32(uint32_t a, uint32_t b)
{
    if (a > b)
        return a;
    else
        return b;
}

static inline uint32_t min_uint32(uint32_t a, uint32_t b)
{
    if (a < b)
        return a;
    else
        return b;
}

static inline int64_t max_int64(int64_t a, int64_t b)
{
    if (a > b)
        return a;
    else
        return b;
}

static inline int64_t min_int64(int64_t a, int64_t b)
{
    if (a < b)
        return a;
    else
        return b;
}

static inline int clz32(unsigned int a)
{
    return __builtin_clz(a);
}

static inline int clz64(uint64_t a)
{
    return __builtin_clzll(a);
}

static inline int ctz32(unsigned int a)
{
    return __builtin_ctz(a);
}

static inline int ctz64(uint64_t a)
{
    return __builtin_ctzll(a);
}

struct __attribute__((packed)) packed_u64 {
    uint64_t v;
};

struct __attribute__((packed)) packed_u32 {
    uint32_t v;
};

struct __attribute__((packed)) packed_u16 {
    uint16_t v;
};

static inline uint64_t get_u64(const uint8_t* tab)
{
    return ((const struct packed_u64*)tab)->v;
}

static inline int64_t get_i64(const uint8_t* tab)
{
    return (int64_t)((const struct packed_u64*)tab)->v;
}

static inline void put_u64(uint8_t* tab, uint64_t val)
{
    ((struct packed_u64*)tab)->v = val;
}

static inline uint32_t get_u32(const uint8_t* tab)
{
    return ((const struct packed_u32*)tab)->v;
}

static inline int32_t get_i32(const uint8_t* tab)
{
    return (int32_t)((const struct packed_u32*)tab)->v;
}

static inline void put_u32(uint8_t* tab, uint32_t val)
{
    ((struct packed_u32*)tab)->v = val;
}

static inline uint32_t get_u16(const uint8_t* tab)
{
    return ((const struct packed_u16*)tab)->v;
}

static inline int32_t get_i16(const uint8_t* tab)
{
    return (int16_t)((const struct packed_u16*)tab)->v;
}

static inline void put_u16(uint8_t* tab, uint16_t val)
{
    ((struct packed_u16*)tab)->v = val;
}

static inline uint32_t get_u8(const uint8_t* tab)
{
    return *tab;
}

static inline int32_t get_i8(const uint8_t* tab)
{
    return (int8_t)*tab;
}

static inline void put_u8(uint8_t* tab, uint8_t val)
{
    *tab = val;
}

#ifndef bswap16
static inline uint16_t bswap16(uint16_t x)
{
    return (uint16_t)((x >> 8) | (x << 8));
}
#endif

#ifndef bswap32
static inline uint32_t bswap32(uint32_t v)
{
    return ((v & 0xff000000) >> 24) | ((v & 0x00ff0000) >> 8) | ((v & 0x0000ff00) << 8) | ((v & 0x000000ff) << 24);
}
#endif

#ifndef bswap64
static inline uint64_t bswap64(uint64_t v)
{
    return ((v & ((uint64_t)0xff << (7 * 8))) >> (7 * 8)) | ((v & ((uint64_t)0xff << (6 * 8))) >> (5 * 8)) | ((v & ((uint64_t)0xff << (5 * 8))) >> (3 * 8)) | ((v & ((uint64_t)0xff << (4 * 8))) >> (1 * 8)) | ((v & ((uint64_t)0xff << (3 * 8))) << (1 * 8)) | ((v & ((uint64_t)0xff << (2 * 8))) << (3 * 8)) | ((v & ((uint64_t)0xff << (1 * 8))) << (5 * 8)) | ((v & ((uint64_t)0xff << (0 * 8))) << (7 * 8));
}
#endif

typedef void* DynBufReallocFunc(void* opaque, void* ptr, size_t size);

typedef struct DynBuf {
    uint8_t* buf;
    size_t size;
    size_t allocated_size;
    BOOL error;
    DynBufReallocFunc* realloc_func;
    void* opaque;
} DynBuf;

void dbuf_init(DynBuf* s);
void dbuf_init2(DynBuf* s, void* opaque, DynBufReallocFunc* realloc_func);
int dbuf_claim(DynBuf* s, size_t len);
int dbuf_put(DynBuf* s, const uint8_t* data, size_t len);
int dbuf_putstr(DynBuf* s, const char* str);
int __dbuf_putc(DynBuf* s, uint8_t c);
int __dbuf_put_u16(DynBuf* s, uint16_t val);
int __dbuf_put_u32(DynBuf* s, uint32_t val);
int __dbuf_put_u64(DynBuf* s, uint64_t val);

static inline int dbuf_putc(DynBuf* s, uint8_t val)
{
    if (unlikely((s->allocated_size - s->size) < 1)) {
        return __dbuf_putc(s, val);
    } else {
        s->buf[s->size++] = val;
        return 0;
    }
}

static inline int dbuf_put_u16(DynBuf* s, uint16_t val)
{
    if (unlikely((s->allocated_size - s->size) < 2)) {
        return __dbuf_put_u16(s, val);
    } else {
        put_u16(s->buf + s->size, val);
        s->size += 2;
        return 0;
    }
}

static inline int dbuf_put_u32(DynBuf* s, uint32_t val)
{
    if (unlikely((s->allocated_size - s->size) < 4)) {
        return __dbuf_put_u32(s, val);
    } else {
        put_u32(s->buf + s->size, val);
        s->size += 4;
        return 0;
    }
}

static inline int dbuf_put_u64(DynBuf* s, uint64_t val)
{
    if (unlikely((s->allocated_size - s->size) < 8)) {
        return __dbuf_put_u64(s, val);
    } else {
        put_u64(s->buf + s->size, val);
        s->size += 8;
        return 0;
    }
}

int __attribute__((format(printf, 2, 3))) dbuf_printf(DynBuf* s,
    const char* fmt, ...);
void dbuf_free(DynBuf* s);
static inline BOOL dbuf_error(DynBuf* s)
{
    return s->error;
}
static inline void dbuf_set_error(DynBuf* s)
{
    s->error = TRUE;
    s->allocated_size = s->size;
}

#define UTF8_CHAR_LEN_MAX 6

int unicode_to_utf8(uint8_t* buf, unsigned int c);
int unicode_from_utf8(const uint8_t* p, int max_len, const uint8_t** pp);

static inline BOOL is_surrogate(uint32_t c)
{
    return (c >> 11) == (0xD800 >> 11);
}

static inline BOOL is_hi_surrogate(uint32_t c)
{
    return (c >> 10) == (0xD800 >> 10);
}

static inline BOOL is_lo_surrogate(uint32_t c)
{
    return (c >> 10) == (0xDC00 >> 10);
}

static inline uint32_t get_hi_surrogate(uint32_t c)
{
    return (c >> 10) - (0x10000 >> 10) + 0xD800;
}

static inline uint32_t get_lo_surrogate(uint32_t c)
{
    return (c & 0x3FF) | 0xDC00;
}

static inline uint32_t from_surrogate(uint32_t hi, uint32_t lo)
{
    return 0x10000 + 0x400 * (hi - 0xD800) + (lo - 0xDC00);
}

static inline int from_hex(int c)
{
    return dyn_hex_digit(c);
}

void rqsort(void* base, size_t nmemb, size_t size,
    int (*cmp)(const void*, const void*, void*),
    void* arg);
size_t rmergesort_scratch(size_t nmemb);
void rmergesort(void* base, size_t nmemb, size_t size,
    int (*cmp)(const void*, const void*, void*),
    void* opaque, void* scratch);

static inline uint64_t float64_as_uint64(double d)
{
    union {
        double d;
        uint64_t u64;
    } u;
    u.d = d;
    return u.u64;
}

static inline double uint64_as_float64(uint64_t u64)
{
    union {
        double d;
        uint64_t u64;
    } u;
    u.u64 = u64;
    return u.d;
}

static inline double fromfp16(uint16_t v)
{
    double d;
    uint32_t v1;
    v1 = v & 0x7fff;
    if (unlikely(v1 >= 0x7c00))
        v1 += 0x1f8000;
    d = uint64_as_float64(((uint64_t)(v >> 15) << 63) | ((uint64_t)v1 << (52 - 10)));
    return d * 0x1p1008;
}

static inline uint16_t tofp16(double d)
{
    uint64_t a, addend;
    uint32_t v, sgn;
    int shift;

    a = float64_as_uint64(d);
    sgn = a >> 63;
    a = a & 0x7fffffffffffffff;
    if (unlikely(a > 0x7ff0000000000000)) {
        v = 0x7c01;
    } else if (a < 0x3f10000000000000) {
        if (a <= 0x3e60000000000000) {
            v = 0x0000;
        } else {
            shift = 1051 - (a >> 52);
            a = ((uint64_t)1 << 52) | (a & (((uint64_t)1 << 52) - 1));
            addend = ((a >> shift) & 1) + (((uint64_t)1 << (shift - 1)) - 1);
            v = (uint32_t)((a + addend) >> shift);
        }
    } else {
        a -= 0x3f00000000000000;
        addend = ((a >> (52 - 10)) & 1) + (((uint64_t)1 << (52 - 11)) - 1);
        v = (a + addend) >> (52 - 10);
        if (unlikely(v > 0x7c00))
            v = 0x7c00;
    }
    return (uint16_t)(v | (sgn << 15));
}

static inline int isfp16nan(uint16_t v)
{
    return (v & 0x7FFF) > 0x7C00;
}

static inline int isfp16zero(uint16_t v)
{
    return (v & 0x7FFF) == 0;
}

#define SWAR_ONES UINT64_C(0x0101010101010101)
#define SWAR_HIGHS UINT64_C(0x8080808080808080)

static inline uint64_t swar_has_zero(uint64_t v)
{
    return (v - SWAR_ONES) & ~v & SWAR_HIGHS;
}

static inline uint64_t swar_has_byte(uint64_t v, uint8_t b)
{
    return swar_has_zero(v ^ (SWAR_ONES * b));
}

static inline uint64_t swar_has_less(uint64_t v, uint8_t n)
{
    return (v - SWAR_ONES * n) & ~v & SWAR_HIGHS;
}

static inline uint64_t swar_has_high(uint64_t v)
{
    return v & SWAR_HIGHS;
}

#endif

#if defined(CONFIG_TAILCALL_INTERP) && CONFIG_TAILCALL_INTERP
#define JS_TC_RT_FIELDS  \
    uint8_t* vs_ptr;     \
    uint8_t* vs_end;     \
    uint8_t* vs_base;    \
    size_t vs_base_used; \
    void* vs_chunks;     \
    JSValue vs_ret;      \
    JSValue tc_rel;      \
    JSValue tc_rel2;     \
    JSValue tc_func;     \
    JSValue tc_this;     \
    JSValue* tc_argv;    \
    int tc_argc;         \
    int tc_arg_alloc;    \
    size_t vs_below;     \
    int vs_small;        \
    void* vs_spare;
#define JS_TC_VS_USED(rt) -((rt)->vs_base_used + (size_t)((rt)->vs_ptr - (rt)->vs_base))
#define JS_TC_RT_FREE(x)                                \
    do {                                                \
        x;                                              \
        js_free_rt(rt, rt->vs_spare);                   \
        while (rt->vs_chunks) {                         \
            void* js_tc_next_ = *(void**)rt->vs_chunks; \
            js_free_rt(rt, rt->vs_chunks);              \
            rt->vs_chunks = js_tc_next_;                \
        }                                               \
    } while (0)
#else
#define JS_TC_RT_FIELDS
#define JS_TC_VS_USED(rt)
#define JS_TC_RT_FREE(x) x
#endif
