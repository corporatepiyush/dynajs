#ifndef DYNA_TEST_INTERNAL_H
#define DYNA_TEST_INTERNAL_H

#include "../../dyna-nat.h"
#include "../../dyna-class.h"
#include "../../dyna-libc.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TEST)

#include <stdint.h>
#include <stddef.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

static inline int dyn_test_clear_exc(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return -1;
    JS_FreeValue(ctx, JS_GetException(ctx));
    return 0;
}

static inline int dyn_test_array_len(JSContext* ctx, JSValueConst v, int64_t* plen)
{
    JSValue lv = JS_GetPropertyStr(ctx, v, "length");
    int rc;
    if (JS_IsException(lv))
        return -1;
    if (JS_IsUndefined(lv) || JS_IsNull(lv)) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    rc = JS_ToInt64(ctx, plen, lv);
    JS_FreeValue(ctx, lv);
    return rc;
}

static inline JSValue dyn_test_throw_err(JSContext* ctx, const char* msg)
{
    JSValue e = JS_NewError(ctx);
    if (JS_IsException(e))
        return JS_EXCEPTION;
    JS_SetPropertyStr(ctx, e, "message", JS_NewString(ctx, msg));
    return JS_Throw(ctx, e);
}

typedef struct {
    uint64_t s[4];
    uint64_t seed;
} dyn_test_rng_t;

typedef struct {
    JSValue msgs;
    char* case_name;
    char* target;
    int32_t passed;
    int32_t failed;
    uint8_t skipped;
    uint8_t aborted;
    uint8_t silent;
    char* skip_reason;
} dyn_test_assert_t;

extern JSClassID dyn_test_rng_class_id;
extern JSClassID dyn_test_assert_class_id;
extern JSClassID dyn_test_gen_class_id;
extern JSClassID dyn_test_matcher_class_id;
extern JSClassID dyn_test_expect_class_id;
extern JSClassID dyn_test_spy_class_id;
extern JSClassID dyn_test_clock_class_id;

double dyn_test_now_ms(void);
uint64_t dyn_test_rss_bytes(void);

void dyn_test_rng_seed(dyn_test_rng_t* r, uint64_t seed);
uint64_t dyn_test_rng_next(dyn_test_rng_t* r);
int64_t dyn_test_rng_range(dyn_test_rng_t* r, int64_t lo, int64_t hi);
double dyn_test_rng_f64(dyn_test_rng_t* r);

int dyn_test_init_rng(JSContext* ctx, JSValue* out_ctor, JSValue* out_gen_ns);
int dyn_test_init_assert(JSContext* ctx, JSValue* out_deep_fn, JSValue* out_verify_ns);
int dyn_test_init_expect(JSContext* ctx, JSValue* out_expect_fn, JSValue* out_match_ns);
int dyn_test_init_spy(JSContext* ctx, JSValue* out_spy_fn, JSValue* out_spyon_fn, JSValue* out_clock_fn);

JSValue dyn_test_assert_new(JSContext* ctx, const char* target, const char* case_name);
dyn_test_assert_t* dyn_test_assert_get(JSValueConst v);
void dyn_test_assert_fail(JSContext* ctx, dyn_test_assert_t* a, const char* msg);
void dyn_test_assert_flush_fails(JSContext* ctx, dyn_test_assert_t* a);
int dyn_test_mem_contains(const char* hay, size_t hlen, const char* ned, size_t nlen);
int dyn_test_is_strict_same(JSContext* ctx, JSValueConst a, JSValueConst b);
int dyn_test_err_matches(JSContext* ctx, JSValueConst err, JSValueConst want);
int dyn_test_is_matcher(JSValueConst v);
int dyn_test_matcher_eval(JSContext* ctx, JSValueConst matcher, JSValueConst actual, char* diff, size_t diff_cap);
int dyn_test_deep_eq(JSContext* ctx, JSValueConst a, JSValueConst b, char* path, size_t path_cap, char* diff, size_t diff_cap);
JSValue dyn_test_show_val(JSContext* ctx, JSValueConst v);
JSValue dyn_test_expect_new(JSContext* ctx, JSValueConst actual, JSValueConst assert_obj, int soft);
int dyn_test_spy_info(JSContext* ctx, JSValueConst v, JSValue* out_calls);

JSValue dyn_test_run_parallel(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

#endif
#endif
