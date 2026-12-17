#include "cron-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_CRON)

#include <math.h>
#include <stdio.h>
#include <time.h>

#define CRON_MS_MAX 8640000000000000.0
#define CRON_BETWEEN_DEFAULT 10000
#define CRON_BETWEEN_MAX 1000000

typedef struct {
    cronk_t c;
    cronk_tz_t* tz;
    char* expr;
    char* zone;
    unsigned flags;
} cron_sched_t;

static JSClassID cron_class_id;

static void cron_dispose(void* p)
{
    cron_sched_t* s = (cron_sched_t*)p;
    if (!s)
        return;
    cronk_tz_unref(s->tz);
    free(s->expr);
    free(s->zone);
    free(s);
}

static void cron_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    cron_dispose(JS_GetOpaque(val, cron_class_id));
}

static const JSClassDef cron_class = {
    "CronSchedule",
    .finalizer = cron_finalizer,
};

static double cron_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)(ts.tv_nsec / 1000000);
}

static int cron_opt_string(JSContext* ctx, JSValueConst o, const char* name, const char** out, size_t* n)
{
    JSValue v = JS_GetPropertyStr(ctx, o, name);
    *out = NULL;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "dyna:cron: option %s must be a string", name);
        return -1;
    }
    *out = JS_ToCStringLen(ctx, n, v);
    JS_FreeValue(ctx, v);
    return *out ? 0 : -1;
}

static cronk_tz_t* cron_zone(const char* name, size_t n, char* err, size_t cap)
{
    char dir[512];
    const char* env;
    cronk_tz_t* tz = cronk_tz_cached(name, n);
    if (tz)
        return tz;
    if (n == 5 && memcmp(name, "local", 5) == 0)
        return cronk_tz_load(name, n, err, cap);
    env = getenv("TZDIR");
    if (!env || snprintf(dir, sizeof dir, "%s", env) >= (int)sizeof dir)
        dir[0] = 0;
    return DYN_OFFLOAD_IO(cronk_tz_load_in(dir, name, n, err, cap));
}

typedef struct {
    unsigned flags;
    const char* zone;
    size_t zlen;
} cron_opts_t;

static void cron_opts_free(JSContext* ctx, cron_opts_t* o)
{
    if (o->zone)
        JS_FreeCString(ctx, o->zone);
    o->zone = NULL;
}

static int cron_opts_read(JSContext* ctx, JSValueConst opts, cron_opts_t* o)
{
    JSValue v;
    const char* dm = NULL;
    size_t dn = 0;
    o->flags = 0;
    o->zone = NULL;
    o->zlen = 0;
    if (JS_IsUndefined(opts))
        return 0;
    if (!JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "dyna:cron: options must be an object");
        return -1;
    }
    {
        static const char* const keys[] = { "timeZone", "extensions", "fields", "dayMatch" };
        if (dyn_opts_strict(ctx, opts, keys, (int)countof(keys)))
            return -1;
    }
    if (cron_opt_string(ctx, opts, "timeZone", &o->zone, &o->zlen) < 0)
        return -1;
    v = JS_GetPropertyStr(ctx, opts, "extensions");
    if (JS_IsException(v))
        goto fail;
    if (!JS_IsUndefined(v)) {
        if (!JS_IsBool(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "dyna:cron: option extensions must be a boolean");
            goto fail;
        }
        if (JS_ToBool(ctx, v))
            o->flags |= CRONK_EXT;
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, opts, "fields");
    if (JS_IsException(v))
        goto fail;
    if (!JS_IsUndefined(v)) {
        int32_t f = 0;
        if (!JS_IsNumber(v) || JS_ToInt32(ctx, &f, v) < 0 || (f != 5 && f != 6)) {
            JS_FreeValue(ctx, v);
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:cron: option fields must be 5 or 6");
            goto fail;
        }
        o->flags |= f == 5 ? CRONK_F5 : CRONK_F6;
    }
    JS_FreeValue(ctx, v);
    if (cron_opt_string(ctx, opts, "dayMatch", &dm, &dn) < 0)
        goto fail;
    if (dm) {
        int ok = (dn == 2 && !memcmp(dm, "or", 2)) || (dn == 3 && !memcmp(dm, "and", 3));
        if (dn == 3 && !memcmp(dm, "and", 3))
            o->flags |= CRONK_DAY_AND;
        JS_FreeCString(ctx, dm);
        if (!ok) {
            JS_ThrowTypeError(ctx, "dyna:cron: option dayMatch must be \"or\" or \"and\"");
            goto fail;
        }
    }
    return 0;
fail:
    cron_opts_free(ctx, o);
    return -1;
}

static JSValue cron_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    const char* e;
    size_t en;
    cron_opts_t o;
    cron_sched_t* s;
    char err[160];
    const char* zname;
    size_t zlen;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:cron: CronSchedule(expression) needs a string");
    if (cron_opts_read(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &o) < 0)
        return JS_EXCEPTION;
    e = JS_ToCStringLen(ctx, &en, argv[0]);
    if (!e) {
        cron_opts_free(ctx, &o);
        return JS_EXCEPTION;
    }
    s = (cron_sched_t*)calloc(1, sizeof *s);
    if (!s) {
        JS_FreeCString(ctx, e);
        cron_opts_free(ctx, &o);
        return JS_ThrowOutOfMemory(ctx);
    }
    s->flags = o.flags;
    if (cronk_parse(e, en, o.flags, &s->c, err, sizeof err) < 0) {
        JSValue ex = JS_ThrowSyntaxError(ctx, "dyna:cron: invalid expression: %s", err);
        JS_FreeCString(ctx, e);
        cron_opts_free(ctx, &o);
        free(s);
        return ex;
    }
    s->expr = (char*)malloc(en + 1);
    if (!s->expr) {
        JS_FreeCString(ctx, e);
        cron_opts_free(ctx, &o);
        free(s);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(s->expr, e, en);
    s->expr[en] = 0;
    JS_FreeCString(ctx, e);
    zname = o.zone ? o.zone : "UTC";
    zlen = o.zone ? o.zlen : 3;
    s->tz = cron_zone(zname, zlen, err, sizeof err);
    if (!s->tz) {
        JSValue ex = !strcmp(err, "out of memory") ? JS_ThrowOutOfMemory(ctx) : JS_ThrowRangeError(ctx, "dyna:cron: time zone: %s", err);
        cron_opts_free(ctx, &o);
        cron_dispose(s);
        return ex;
    }
    s->zone = (char*)malloc(zlen + 1);
    if (!s->zone) {
        cron_opts_free(ctx, &o);
        cron_dispose(s);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(s->zone, zname, zlen);
    s->zone[zlen] = 0;
    cron_opts_free(ctx, &o);
    return dyn_plain_wrap(ctx, new_target, cron_class_id, s, cron_dispose);
}

static int cron_ms_arg(JSContext* ctx, int argc, JSValueConst* argv, int i, const char* what, int64_t* out_ms, int up)
{
    double d;
    if (i >= argc || JS_IsUndefined(argv[i])) {
        *out_ms = (int64_t)cron_now_ms();
        return 0;
    }
    if (!JS_IsNumber(argv[i])) {
        JS_ThrowTypeError(ctx, "dyna:cron: %s must be a number of milliseconds", what);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, argv[i]) < 0)
        return -1;
    if (!isfinite(d) || fabs(d) > CRON_MS_MAX) {
        JS_ThrowRangeError(ctx, "dyna:cron: %s is outside +-8.64e15 ms", what);
        return -1;
    }
    *out_ms = (int64_t)(up ? ceil(d) : floor(d));
    return 0;
}

static JSValue cron_fire_value(JSContext* ctx, int64_t sec)
{
    if (sec == CRONK_NONE || sec > CRONK_TIME_MAX || sec < -CRONK_TIME_MAX)
        return JS_NULL;
    return JS_NewInt64(ctx, sec * 1000);
}

static int64_t fl_div(int64_t a, int64_t b)
{
    int64_t q = a / b;
    return (a % b != 0 && (a < 0) != (b < 0)) ? q - 1 : q;
}

static JSValue cron_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    cron_sched_t* s = (cron_sched_t*)dyn_plain_get(ctx, this_val, cron_class_id);
    int64_t ms, sec;
    if (!s)
        return JS_EXCEPTION;
    if (cron_ms_arg(ctx, argc, argv, 0, "from", &ms, magic) < 0)
        return JS_EXCEPTION;
    if (magic == 0) {
        sec = cronk_next(&s->c, s->tz, fl_div(ms, 1000));
    } else {
        int64_t up = fl_div(ms, 1000) + (fl_div(ms, 1000) * 1000 != ms);
        sec = cronk_prev(&s->c, s->tz, up);
    }
    return cron_fire_value(ctx, sec);
}

static JSValue cron_matches(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cron_sched_t* s = (cron_sched_t*)dyn_plain_get(ctx, this_val, cron_class_id);
    int64_t ms;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsNumber(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:cron: matches(ms) needs a number");
    if (cron_ms_arg(ctx, argc, argv, 0, "time", &ms, 0) < 0)
        return JS_EXCEPTION;
    {
        double d;
        if (JS_ToFloat64(ctx, &d, argv[0]) < 0)
            return JS_EXCEPTION;
        return JS_NewBool(ctx, d == floor(d) && ms % 1000 == 0 && cronk_matches(&s->c, s->tz, ms / 1000));
    }
}

static JSValue cron_between(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cron_sched_t* s = (cron_sched_t*)dyn_plain_get(ctx, this_val, cron_class_id);
    int64_t a, b, cur, limit = CRON_BETWEEN_DEFAULT, n = 0;
    JSValue arr;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:cron: between(startMs, endMs, limit?) needs two numbers");
    if (cron_ms_arg(ctx, argc, argv, 0, "start", &a, 0) < 0 || cron_ms_arg(ctx, argc, argv, 1, "end", &b, 0) < 0)
        return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        double d;
        if (!JS_IsNumber(argv[2]) || JS_ToFloat64(ctx, &d, argv[2]) < 0)
            return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "dyna:cron: limit must be a number");
        if (!(d >= 1 && d <= CRON_BETWEEN_MAX))
            return JS_ThrowRangeError(ctx, "dyna:cron: limit must be in 1..%d", CRON_BETWEEN_MAX);
        limit = (int64_t)d;
    }
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    cur = fl_div(a, 1000);
    for (;;) {
        int64_t t = cronk_next(&s->c, s->tz, cur);
        if (t == CRONK_NONE || t * 1000 > b)
            break;
        if (n >= limit) {
            JS_FreeValue(ctx, arr);
            return JS_ThrowRangeError(ctx, "dyna:cron: more than %lld fires in range", (long long)limit);
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)n, JS_NewInt64(ctx, t * 1000), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        n++;
        cur = t;
        if ((n & 1023) == 0 && JS_CheckInterrupt(ctx)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue cron_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    cron_sched_t* s = (cron_sched_t*)dyn_plain_get(ctx, this_val, cron_class_id);
    if (!s)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewStringWtf8(ctx, s->expr);
    case 1:
        return JS_NewStringWtf8(ctx, s->zone);
    case 2:
        return JS_NewBool(ctx, s->c.hasSec);
    default:
        return JS_NewBool(ctx, s->c.reboot);
    }
}

static JSValue cron_validate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* e;
    size_t en;
    cron_opts_t o;
    cronk_t c;
    char err[160];
    JSValue r;
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:cron: validate(expression) needs a string");
    if (cron_opts_read(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &o) < 0)
        return JS_EXCEPTION;
    e = JS_ToCStringLen(ctx, &en, argv[0]);
    if (!e) {
        cron_opts_free(ctx, &o);
        return JS_EXCEPTION;
    }
    if (cronk_parse(e, en, o.flags, &c, err, sizeof err) < 0) {
        r = JS_NewStringWtf8(ctx, err);
    } else if (o.zone) {
        cronk_tz_t* tz = cron_zone(o.zone, o.zlen, err, sizeof err);
        if (tz) {
            cronk_tz_unref(tz);
            r = JS_NULL;
        } else if (!strcmp(err, "out of memory")) {
            r = JS_ThrowOutOfMemory(ctx);
        } else {
            r = JS_NewStringWtf8(ctx, err);
        }
    } else {
        r = JS_NULL;
    }
    JS_FreeCString(ctx, e);
    cron_opts_free(ctx, &o);
    return r;
}

static JSValue cron_zone_offset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* z;
    size_t zn;
    int64_t ms;
    cronk_tz_t* tz;
    char err[160];
    JSValue r;
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:cron: zoneOffset(timeZone, ms?) needs a zone name");
    if (cron_ms_arg(ctx, argc, argv, 1, "time", &ms, 0) < 0)
        return JS_EXCEPTION;
    z = JS_ToCStringLen(ctx, &zn, argv[0]);
    if (!z)
        return JS_EXCEPTION;
    tz = cron_zone(z, zn, err, sizeof err);
    JS_FreeCString(ctx, z);
    if (!tz)
        return !strcmp(err, "out of memory") ? JS_ThrowOutOfMemory(ctx) : JS_ThrowRangeError(ctx, "dyna:cron: time zone: %s", err);
    r = JS_NewInt32(ctx, cronk_tz_offset(tz, fl_div(ms, 1000), NULL));
    cronk_tz_unref(tz);
    return r;
}

static const JSCFunctionListEntry cron_proto[] = {
    JS_CFUNC_MAGIC_DEF("next", 0, cron_next, 0),
    JS_CFUNC_MAGIC_DEF("prev", 0, cron_next, 1),
    JS_CFUNC_DEF("matches", 1, cron_matches),
    JS_CFUNC_DEF("between", 2, cron_between),
    JS_CGETSET_MAGIC_DEF("expression", cron_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("timeZone", cron_get, NULL, 1),
    JS_CGETSET_MAGIC_DEF("hasSeconds", cron_get, NULL, 2),
    JS_CGETSET_MAGIC_DEF("reboot", cron_get, NULL, 3),
};

static const JSCFunctionListEntry cron_funcs[] = {
    JS_CFUNC_DEF("validate", 1, cron_validate),
    JS_CFUNC_DEF("zoneOffset", 1, cron_zone_offset),
};

JSClassID cron_schedule_class_id(void)
{
    return cron_class_id;
}

JSValue cron_schedule_construct(JSContext* ctx, JSValueConst expression, JSValueConst options)
{
    JSValueConst a[2] = { expression, options };
    return cron_ctor(ctx, JS_UNDEFINED, 2, a);
}

int cron_schedule_reboot(JSValueConst v)
{
    cron_sched_t* s = (cron_sched_t*)JS_GetOpaque(v, cron_class_id);
    return s ? s->c.reboot != 0 : -1;
}

DYN_MUST_USE static int cron_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_plain_class(ctx, m, &cron_class_id, &cron_class, cron_proto, (int)countof(cron_proto), cron_ctor, "CronSchedule") < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, cron_funcs, (int)countof(cron_funcs)) < 0)
        return -1;
    return cron_scheduler_register(ctx, m);
}

int js_nat_init_cron(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:cron", cron_init_module);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "CronSchedule") < 0 || JS_AddModuleExport(ctx, m, "Scheduler") < 0)
        return -1;
    return JS_AddModuleExportList(ctx, m, cron_funcs, (int)countof(cron_funcs));
}

#endif
