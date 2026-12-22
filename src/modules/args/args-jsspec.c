#include "args-internal.h"
#include "core/dyn-fmt.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ARGS)

#define AJS_MAX_SAFE 9007199254740991.0

void ajs_hold_init(ajs_hold* h, JSContext* ctx)
{
    memset(h, 0, sizeof *h);
    h->ctx = ctx;
}

void ajs_hold_free(ajs_hold* h)
{
    uint32_t i;
    for (i = 0; i < h->ncs; i++)
        JS_FreeCString(h->ctx, h->cs[i]);
    for (i = 0; i < h->nmem; i++)
        free(h->mem[i]);
    free(h->cs);
    free(h->mem);
    memset(h, 0, sizeof *h);
}

void* ajs_hold_alloc(ajs_hold* h, size_t n)
{
    void* p;
    if (h->nmem == h->capmem) {
        uint32_t nc = h->capmem ? h->capmem * 2u : 16u;
        void** nm = realloc(h->mem, sizeof *nm * nc);
        if (!nm) {
            JS_ThrowOutOfMemory(h->ctx);
            return NULL;
        }
        h->mem = nm;
        h->capmem = nc;
    }
    p = calloc(1, n ? n : 1u);
    if (!p) {
        JS_ThrowOutOfMemory(h->ctx);
        return NULL;
    }
    h->mem[h->nmem++] = p;
    return p;
}

int ajs_hold_cstr(ajs_hold* h, JSValueConst v, const char* path, size_t max, const char** out, size_t* len)
{
    size_t n = 0;
    const char* s;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(h->ctx, "dyna:args: %s must be a string", path);
        return -1;
    }
    s = JS_ToCStringLen(h->ctx, &n, v);
    if (!s)
        return -1;
    if (h->ncs == h->capcs) {
        uint32_t nc = h->capcs ? h->capcs * 2u : 32u;
        const char** ncs = realloc(h->cs, sizeof *ncs * nc);
        if (!ncs) {
            JS_FreeCString(h->ctx, s);
            JS_ThrowOutOfMemory(h->ctx);
            return -1;
        }
        h->cs = ncs;
        h->capcs = nc;
    }
    h->cs[h->ncs++] = s;
    if (strlen(s) != n) {
        JS_ThrowTypeError(h->ctx, "dyna:args: %s contains a NUL byte", path);
        return -1;
    }
    if (n > max) {
        JS_ThrowRangeError(h->ctx, "dyna:args: %s is longer than %zu bytes", path, max);
        return -1;
    }
    *out = s;
    if (len)
        *len = n;
    return 0;
}

int ajs_throw_status(JSContext* ctx, const args_status* st)
{
    if (st->code == ARGS_E_NOMEM)
        JS_ThrowOutOfMemory(ctx);
    else if (st->code == ARGS_E_LIMIT)
        JS_ThrowRangeError(ctx, "dyna:args: %s", st->msg);
    else
        JS_ThrowTypeError(ctx, "dyna:args: %s", st->msg);
    return -1;
}

static int poll(ajs_hold* h)
{
    return (++h->ticks & 63u) == 0 && JS_CheckInterrupt(h->ctx) ? -1 : 0;
}

static int get(ajs_hold* h, JSValueConst obj, const char* key, JSValue* out)
{
    *out = JS_GetPropertyStr(h->ctx, obj, key);
    return JS_IsException(*out) ? -1 : 0;
}

static int g_str(ajs_hold* h, JSValueConst obj, const char* key, const char* path, size_t max, const char** out)
{
    JSValue v;
    char p[160];
    int rc = 0;
    *out = NULL;
    if (get(h, obj, key, &v))
        return -1;
    if (!JS_IsUndefined(v)) {
        (void)snprintf(p, sizeof p, "%s.%s", path, key);
        rc = ajs_hold_cstr(h, v, p, max, out, NULL);
    }
    JS_FreeValue(h->ctx, v);
    return rc;
}

static int g_bool(ajs_hold* h, JSValueConst obj, const char* key, const char* path, int* out, int dflt)
{
    JSValue v;
    *out = dflt;
    if (get(h, obj, key, &v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(h->ctx, v);
        return 0;
    }
    if (!JS_IsBool(v)) {
        JS_FreeValue(h->ctx, v);
        JS_ThrowTypeError(h->ctx, "dyna:args: %s.%s must be a boolean", path, key);
        return -1;
    }
    *out = JS_ToBool(h->ctx, v);
    JS_FreeValue(h->ctx, v);
    return 0;
}

static int g_enum(ajs_hold* h, JSValueConst obj, const char* key, const char* path, const char* const* names, uint32_t n, int dflt, int* out)
{
    JSValue v;
    const char* s;
    uint32_t i;
    char p[160];
    *out = dflt;
    if (get(h, obj, key, &v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(h->ctx, v);
        return 0;
    }
    (void)snprintf(p, sizeof p, "%s.%s", path, key);
    if (ajs_hold_cstr(h, v, p, ARGS_MAX_NAME, &s, NULL)) {
        JS_FreeValue(h->ctx, v);
        return -1;
    }
    JS_FreeValue(h->ctx, v);
    for (i = 0; i < n; i++)
        if (!strcmp(s, names[i])) {
            *out = (int)i;
            return 0;
        }
    {
        char shown[96];
        (void)args_escape(s, strlen(s), 40, shown, sizeof shown);
        JS_ThrowRangeError(h->ctx, "dyna:args: %s.%s: unknown value '%s'", path, key, shown);
    }
    return -1;
}

static int g_array(ajs_hold* h, JSValueConst obj, const char* key, const char* path, uint32_t max, JSValue* arr, uint32_t* n)
{
    int64_t len = 0;
    int isarr;
    *n = 0;
    if (get(h, obj, key, arr))
        return -1;
    if (JS_IsUndefined(*arr))
        return 0;
    isarr = JS_IsArray(h->ctx, *arr);
    if (isarr < 0) {
        JS_FreeValue(h->ctx, *arr);
        *arr = JS_UNDEFINED;
        return -1;
    }
    if (!isarr) {
        JS_FreeValue(h->ctx, *arr);
        *arr = JS_UNDEFINED;
        JS_ThrowTypeError(h->ctx, "dyna:args: %s.%s must be an array", path, key);
        return -1;
    }
    if (dyn_js_len(h->ctx, *arr, &len) || len < 0) {
        JS_FreeValue(h->ctx, *arr);
        *arr = JS_UNDEFINED;
        return -1;
    }
    if (len > (int64_t)max) {
        JS_FreeValue(h->ctx, *arr);
        *arr = JS_UNDEFINED;
        JS_ThrowRangeError(h->ctx, "dyna:args: %s.%s has more than %u entries", path, key, max);
        return -1;
    }
    *n = (uint32_t)len;
    return 0;
}

static int g_strs(ajs_hold* h, JSValueConst obj, const char* key, const char* path, uint32_t max, size_t emax, const char* const** out, uint32_t* n)
{
    JSValue arr = JS_UNDEFINED, e;
    const char** v;
    uint32_t i;
    char p[192];
    *out = NULL;
    if (g_array(h, obj, key, path, max, &arr, n))
        return -1;
    if (JS_IsUndefined(arr) || *n == 0) {
        JS_FreeValue(h->ctx, arr);
        return 0;
    }
    v = ajs_hold_alloc(h, sizeof *v * *n);
    if (!v) {
        JS_FreeValue(h->ctx, arr);
        return -1;
    }
    for (i = 0; i < *n; i++) {
        e = JS_GetPropertyUint32(h->ctx, arr, i);
        if (JS_IsException(e)) {
            JS_FreeValue(h->ctx, arr);
            return -1;
        }
        (void)snprintf(p, sizeof p, "%s.%s[%u]", path, key, i);
        if (ajs_hold_cstr(h, e, p, emax, &v[i], NULL)) {
            JS_FreeValue(h->ctx, e);
            JS_FreeValue(h->ctx, arr);
            return -1;
        }
        JS_FreeValue(h->ctx, e);
    }
    JS_FreeValue(h->ctx, arr);
    *out = (const char* const*)v;
    return 0;
}

static int scalar_text(ajs_hold* h, JSValueConst v, const char* path, const char** out)
{
    char buf[64];
    if (JS_IsString(v))
        return ajs_hold_cstr(h, v, path, ARGS_MAX_TEXT, out, NULL);
    if (JS_IsBool(v)) {
        *out = JS_ToBool(h->ctx, v) ? "true" : "false";
        return 0;
    }
    if (JS_IsNumber(v)) {
        double d;
        char* m;
        if (JS_ToFloat64(h->ctx, &d, v))
            return -1;
        if (!isfinite(d)) {
            JS_ThrowRangeError(h->ctx, "dyna:args: %s must be a finite number", path);
            return -1;
        }
        if (d == floor(d) && fabs(d) < 1e15)
            (void)snprintf(buf, sizeof buf, "%lld", (long long)d);
        else
            (void)snprintf(buf, sizeof buf, "%.17g", d);
        m = ajs_hold_alloc(h, strlen(buf) + 1u);
        if (!m)
            return -1;
        memcpy(m, buf, strlen(buf));
        *out = m;
        return 0;
    }
    JS_ThrowTypeError(h->ctx, "dyna:args: %s must be a string, number, boolean or an array of them", path);
    return -1;
}

static int g_values(ajs_hold* h, JSValueConst obj, const char* key, const char* path, const char* const** out, uint32_t* n)
{
    JSValue v, e;
    char p[192];
    *out = NULL;
    *n = 0;
    if (get(h, obj, key, &v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(h->ctx, v);
        return 0;
    }
    (void)snprintf(p, sizeof p, "%s.%s", path, key);
    if (JS_IsObject(v)) {
        int isarr = JS_IsArray(h->ctx, v);
        int64_t len = 0;
        const char** arr;
        uint32_t i;
        if (isarr <= 0) {
            JS_FreeValue(h->ctx, v);
            if (isarr == 0)
                JS_ThrowTypeError(h->ctx, "dyna:args: %s must be a string, number, boolean or an array of them", p);
            return -1;
        }
        if (dyn_js_len(h->ctx, v, &len) || len < 0 || len > (int64_t)ARGS_MAX_ITEMS) {
            if (!JS_HasException(h->ctx))
                JS_ThrowRangeError(h->ctx, "dyna:args: %s has too many entries", p);
            JS_FreeValue(h->ctx, v);
            return -1;
        }
        arr = ajs_hold_alloc(h, sizeof *arr * (size_t)(len ? len : 1));
        if (!arr) {
            JS_FreeValue(h->ctx, v);
            return -1;
        }
        for (i = 0; i < (uint32_t)len; i++) {
            if (poll(h)) {
                JS_FreeValue(h->ctx, v);
                return -1;
            }
            e = JS_GetPropertyUint32(h->ctx, v, i);
            if (JS_IsException(e) || JS_IsObject(e) || scalar_text(h, e, p, &arr[i])) {
                if (!JS_IsException(e) && JS_IsObject(e))
                    JS_ThrowTypeError(h->ctx, "dyna:args: %s entries must be strings, numbers or booleans", p);
                JS_FreeValue(h->ctx, e);
                JS_FreeValue(h->ctx, v);
                return -1;
            }
            JS_FreeValue(h->ctx, e);
        }
        JS_FreeValue(h->ctx, v);
        *out = (const char* const*)arr;
        *n = (uint32_t)len;
        return 0;
    }
    {
        const char** one = ajs_hold_alloc(h, sizeof *one);
        if (!one || scalar_text(h, v, p, &one[0])) {
            JS_FreeValue(h->ctx, v);
            return -1;
        }
        JS_FreeValue(h->ctx, v);
        *out = (const char* const*)one;
        *n = 1;
    }
    return 0;
}

static int64_t ajs_i64(double v)
{
    if (v >= 9223372036854775807.0)
        return INT64_MAX;
    if (v <= -9223372036854775808.0)
        return INT64_MIN;
    return (int64_t)v;
}

static int g_number(ajs_hold* h, JSValueConst obj, const char* key, const char* path, int is_int, double* out, int* present)
{
    JSValue v;
    double d;
    *present = 0;
    if (get(h, obj, key, &v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(h->ctx, v);
        return 0;
    }
    if (!JS_IsNumber(v)) {
        JS_FreeValue(h->ctx, v);
        JS_ThrowTypeError(h->ctx, "dyna:args: %s.%s must be a number", path, key);
        return -1;
    }
    if (JS_ToFloat64(h->ctx, &d, v)) {
        JS_FreeValue(h->ctx, v);
        return -1;
    }
    JS_FreeValue(h->ctx, v);
    if (!isfinite(d) || (is_int && (d != floor(d) || fabs(d) > AJS_MAX_SAFE))) {
        JS_ThrowRangeError(h->ctx, "dyna:args: %s.%s must be %s", path, key, is_int ? "a safe integer" : "a finite number");
        return -1;
    }
    *out = d;
    *present = 1;
    return 0;
}

static const char* const TYPES[] = { "string", "int", "float", "bool", "enum", "count", "list", "path" };

static int g_deprecated(ajs_hold* h, JSValueConst obj, const char* path, const char** out)
{
    JSValue v;
    *out = NULL;
    if (get(h, obj, "deprecated", &v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(h->ctx, v);
        return 0;
    }
    if (JS_IsBool(v)) {
        if (JS_ToBool(h->ctx, v))
            *out = "this option is deprecated";
        JS_FreeValue(h->ctx, v);
        return 0;
    }
    {
        char p[192];
        int rc;
        dyn_fmt_clip(p, sizeof p, "%s.deprecated", path);
        rc = ajs_hold_cstr(h, v, p, ARGS_MAX_TEXT, out, NULL);
        JS_FreeValue(h->ctx, v);
        return rc;
    }
}

static int conv_option(ajs_hold* h, args_cmd* c, JSValueConst o, const char* cpath, uint32_t idx)
{
    static const char* const keys[] = { "name", "short", "aliases", "type", "item", "choices", "min", "max", "placeholder", "description", "default", "env", "required", "hidden", "deprecated",
        "global", "heading", "conflicts", "requires", "negatable", "implicit", "repeat", "delimiter", "config" };
    static const char* const repeats[] = { "last", "error" };
    args_opt_def d;
    args_status st;
    char path[192];
    const char *delim = NULL, *implicit_s = NULL;
    const char* const* implicit_v;
    uint32_t nimp = 0;
    int t, it, b, neg, rep;
    memset(&d, 0, sizeof d);
    (void)snprintf(path, sizeof path, "%s.options[%u]", cpath, idx);
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(h->ctx, "dyna:args: %s must be an object", path);
        return -1;
    }
    if (dyn_opts_strict(h->ctx, o, keys, (int)countof(keys)))
        return -1;
    if (g_str(h, o, "name", path, ARGS_MAX_NAME, &d.name) || g_str(h, o, "short", path, ARGS_MAX_NAME, &d.short_name) || g_strs(h, o, "aliases", path, ARGS_MAX_ALIASES, ARGS_MAX_NAME, &d.aliases, &d.n_aliases)
        || g_enum(h, o, "type", path, TYPES, countof(TYPES), ARGS_T_BOOL, &t) || g_enum(h, o, "item", path, TYPES, countof(TYPES), -1, &it)
        || g_strs(h, o, "choices", path, ARGS_MAX_CHOICES, ARGS_MAX_NAME, &d.choices, &d.n_choices) || g_str(h, o, "placeholder", path, ARGS_MAX_NAME, &d.placeholder)
        || g_str(h, o, "description", path, ARGS_MAX_TEXT, &d.description) || g_str(h, o, "env", path, ARGS_MAX_NAME, &d.env) || g_str(h, o, "heading", path, ARGS_MAX_TEXT, &d.heading)
        || g_deprecated(h, o, path, &d.deprecated) || g_strs(h, o, "conflicts", path, ARGS_MAX_REFS, ARGS_MAX_NAME, &d.conflicts, &d.n_conflicts)
        || g_strs(h, o, "requires", path, ARGS_MAX_REFS, ARGS_MAX_NAME, &d.requires_, &d.n_requires) || g_str(h, o, "delimiter", path, 8, &delim))
        return -1;
    d.type = (uint32_t)t;
    if (d.type != ARGS_T_LIST && it >= 0) {
        JS_ThrowTypeError(h->ctx, "dyna:args: %s.item applies to type \"list\" only", path);
        return -1;
    }
    d.item_type = d.type == ARGS_T_LIST ? (uint32_t)(it < 0 ? ARGS_T_STRING : it) : d.type;
    if (delim) {
        if (strlen(delim) != 1) {
            JS_ThrowRangeError(h->ctx, "dyna:args: %s.delimiter must be one ASCII punctuation character", path);
            return -1;
        }
        d.delimiter = (unsigned char)delim[0];
    }
    if (g_bool(h, o, "required", path, &b, 0))
        return -1;
    d.flags |= b ? ARGS_F_REQUIRED : 0u;
    if (g_bool(h, o, "hidden", path, &b, 0))
        return -1;
    d.flags |= b ? ARGS_F_HIDDEN : 0u;
    if (g_bool(h, o, "global", path, &b, 0))
        return -1;
    d.flags |= b ? ARGS_F_GLOBAL : 0u;
    if (g_bool(h, o, "negatable", path, &neg, 0))
        return -1;
    d.flags |= neg ? ARGS_F_NEGATABLE : 0u;
    if (g_bool(h, o, "config", path, &b, 1))
        return -1;
    d.flags |= b ? 0u : ARGS_F_NO_CONFIG;
    if (g_enum(h, o, "repeat", path, repeats, 2, 0, &rep))
        return -1;
    d.flags |= rep ? ARGS_F_REPEAT_ERROR : 0u;
    {
        int ii = d.item_type == ARGS_T_INT;
        double lo = 0, hi = 0;
        int plo, phi;
        if (g_number(h, o, "min", path, ii, &lo, &plo) || g_number(h, o, "max", path, ii, &hi, &phi))
            return -1;
        if (plo) {
            d.has_range |= ARGS_R_MIN;
            d.fmin = lo;
            d.imin = ajs_i64(lo);
        }
        if (phi) {
            d.has_range |= ARGS_R_MAX;
            d.fmax = hi;
            d.imax = ajs_i64(hi);
        }
    }
    if (d.item_type == ARGS_T_INT || d.type == ARGS_T_COUNT) {
        if (!(d.has_range & ARGS_R_MIN)) {
            d.has_range |= ARGS_R_MIN;
            d.imin = d.type == ARGS_T_COUNT ? 0 : -(int64_t)AJS_MAX_SAFE;
        }
        if (!(d.has_range & ARGS_R_MAX)) {
            d.has_range |= ARGS_R_MAX;
            d.imax = d.type == ARGS_T_COUNT ? INT32_MAX : (int64_t)AJS_MAX_SAFE;
        }
        if (d.type == ARGS_T_COUNT)
            d.has_range = 0;
    }
    if (g_values(h, o, "default", path, &d.defaults, &d.n_defaults))
        return -1;
    if (g_values(h, o, "implicit", path, &implicit_v, &nimp))
        return -1;
    if (nimp > 1u) {
        JS_ThrowTypeError(h->ctx, "dyna:args: %s.implicit must be one value", path);
        return -1;
    }
    implicit_s = nimp ? implicit_v[0] : NULL;
    d.implicit = implicit_s;
    if (args_opt_add(c, &d, &st))
        return ajs_throw_status(h->ctx, &st);
    return poll(h);
}

static int conv_positional(ajs_hold* h, args_cmd* c, JSValueConst o, const char* cpath, uint32_t idx)
{
    static const char* const keys[] = { "name", "description", "placeholder", "type", "choices", "min", "max", "required", "variadic", "default", "hidden" };
    args_pos_def d;
    args_status st;
    char path[192];
    int t, b, plo, phi;
    double lo = 0, hi = 0;
    memset(&d, 0, sizeof d);
    (void)snprintf(path, sizeof path, "%s.positionals[%u]", cpath, idx);
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(h->ctx, "dyna:args: %s must be an object", path);
        return -1;
    }
    if (dyn_opts_strict(h->ctx, o, keys, (int)countof(keys)))
        return -1;
    if (g_str(h, o, "name", path, ARGS_MAX_NAME, &d.name) || g_str(h, o, "description", path, ARGS_MAX_TEXT, &d.description) || g_str(h, o, "placeholder", path, ARGS_MAX_NAME, &d.placeholder)
        || g_enum(h, o, "type", path, TYPES, countof(TYPES), ARGS_T_STRING, &t) || g_strs(h, o, "choices", path, ARGS_MAX_CHOICES, ARGS_MAX_NAME, &d.choices, &d.n_choices))
        return -1;
    d.type = (uint32_t)t;
    if (g_bool(h, o, "required", path, &b, 0))
        return -1;
    d.flags |= b ? ARGS_F_REQUIRED : 0u;
    if (g_bool(h, o, "variadic", path, &b, 0))
        return -1;
    d.flags |= b ? ARGS_F_VARIADIC : 0u;
    if (g_bool(h, o, "hidden", path, &b, 0))
        return -1;
    d.flags |= b ? ARGS_F_HIDDEN : 0u;
    if (g_number(h, o, "min", path, d.type == ARGS_T_INT, &lo, &plo) || g_number(h, o, "max", path, d.type == ARGS_T_INT, &hi, &phi))
        return -1;
    if (plo) {
        d.has_range |= ARGS_R_MIN;
        d.fmin = lo;
        d.imin = ajs_i64(lo);
    }
    if (phi) {
        d.has_range |= ARGS_R_MAX;
        d.fmax = hi;
        d.imax = ajs_i64(hi);
    }
    if (d.type == ARGS_T_INT) {
        if (!(d.has_range & ARGS_R_MIN)) {
            d.has_range |= ARGS_R_MIN;
            d.imin = -(int64_t)AJS_MAX_SAFE;
        }
        if (!(d.has_range & ARGS_R_MAX)) {
            d.has_range |= ARGS_R_MAX;
            d.imax = (int64_t)AJS_MAX_SAFE;
        }
    }
    if (g_values(h, o, "default", path, &d.defaults, &d.n_defaults))
        return -1;
    if (args_pos_add(c, &d, &st))
        return ajs_throw_status(h->ctx, &st);
    return poll(h);
}

static int conv_cmd(ajs_hold* h, args_cmd* c, JSValueConst spec, const char* path, uint32_t depth, int root);

static int conv_commands(ajs_hold* h, args_cmd* c, JSValueConst spec, const char* path, uint32_t depth)
{
    JSValue arr = JS_UNDEFINED, e;
    uint32_t n, i;
    if (g_array(h, spec, "commands", path, ARGS_MAX_CMDS, &arr, &n))
        return -1;
    for (i = 0; i < n; i++) {
        char p[192];
        int rc;
        e = JS_GetPropertyUint32(h->ctx, arr, i);
        if (JS_IsException(e)) {
            JS_FreeValue(h->ctx, arr);
            return -1;
        }
        (void)snprintf(p, sizeof p, "%s.commands[%u]", path, i);
        if (!JS_IsObject(e)) {
            JS_FreeValue(h->ctx, e);
            JS_FreeValue(h->ctx, arr);
            JS_ThrowTypeError(h->ctx, "dyna:args: %s must be an object", p);
            return -1;
        }
        rc = conv_cmd(h, c, e, p, depth + 1u, 0);
        JS_FreeValue(h->ctx, e);
        if (rc || poll(h)) {
            JS_FreeValue(h->ctx, arr);
            return -1;
        }
    }
    JS_FreeValue(h->ctx, arr);
    return 0;
}

static int conv_groups(ajs_hold* h, args_cmd* c, JSValueConst spec, const char* path)
{
    JSValue arr = JS_UNDEFINED, e;
    uint32_t n, i;
    static const char* const keys[] = { "options", "required", "exclusive" };
    if (g_array(h, spec, "groups", path, ARGS_MAX_CMDS, &arr, &n))
        return -1;
    for (i = 0; i < n; i++) {
        char p[192];
        args_group_def d;
        args_status st;
        int b;
        e = JS_GetPropertyUint32(h->ctx, arr, i);
        if (JS_IsException(e)) {
            JS_FreeValue(h->ctx, arr);
            return -1;
        }
        (void)snprintf(p, sizeof p, "%s.groups[%u]", path, i);
        memset(&d, 0, sizeof d);
        if (!JS_IsObject(e) || dyn_opts_strict(h->ctx, e, keys, 3) || g_strs(h, e, "options", p, ARGS_MAX_REFS, ARGS_MAX_NAME, &d.options, &d.n_options)) {
            if (!JS_IsObject(e) && !JS_HasException(h->ctx))
                JS_ThrowTypeError(h->ctx, "dyna:args: %s must be an object", p);
            JS_FreeValue(h->ctx, e);
            JS_FreeValue(h->ctx, arr);
            return -1;
        }
        if (g_bool(h, e, "required", p, &b, 0)) {
            JS_FreeValue(h->ctx, e);
            JS_FreeValue(h->ctx, arr);
            return -1;
        }
        d.flags |= b ? ARGS_F_REQUIRED : 0u;
        if (g_bool(h, e, "exclusive", p, &b, 0)) {
            JS_FreeValue(h->ctx, e);
            JS_FreeValue(h->ctx, arr);
            return -1;
        }
        d.flags |= b ? ARGS_F_EXCLUSIVE : 0u;
        JS_FreeValue(h->ctx, e);
        if (args_group_add(c, &d, &st)) {
            JS_FreeValue(h->ctx, arr);
            return ajs_throw_status(h->ctx, &st);
        }
    }
    JS_FreeValue(h->ctx, arr);
    return 0;
}

static int conv_cmd(ajs_hold* h, args_cmd* parent_or_self, JSValueConst spec, const char* path, uint32_t depth, int root)
{
    static const char* const keys[] = { "name", "description", "epilog", "version", "options", "positionals", "commands", "groups", "aliases", "hidden", "heading", "allowUnknown", "help",
        "commandRequired", "posix" };
    args_cmd_def d;
    args_status st;
    args_cmd* c;
    JSValue arr = JS_UNDEFINED, e;
    uint32_t n, i;
    int b;
    memset(&d, 0, sizeof d);
    memset(&st, 0, sizeof st);
    if (depth > ARGS_MAX_DEPTH) {
        JS_ThrowRangeError(h->ctx, "dyna:args: %s: commands nest deeper than %u levels", path, ARGS_MAX_DEPTH);
        return -1;
    }
    if (dyn_opts_strict(h->ctx, spec, keys, (int)countof(keys)))
        return -1;
    if (g_str(h, spec, "name", path, ARGS_MAX_NAME, &d.name) || g_str(h, spec, "description", path, ARGS_MAX_TEXT, &d.description) || g_str(h, spec, "epilog", path, ARGS_MAX_TEXT, &d.epilog)
        || g_str(h, spec, "version", path, ARGS_MAX_NAME, &d.version) || g_str(h, spec, "heading", path, ARGS_MAX_TEXT, &d.heading)
        || g_strs(h, spec, "aliases", path, ARGS_MAX_ALIASES, ARGS_MAX_NAME, &d.aliases, &d.n_aliases))
        return -1;
    if (!d.name) {
        JS_ThrowTypeError(h->ctx, "dyna:args: %s.name is required", path);
        return -1;
    }
    if (g_bool(h, spec, "hidden", path, &b, 0))
        return -1;
    d.flags |= b ? ARGS_F_HIDDEN : 0u;
    if (g_bool(h, spec, "allowUnknown", path, &b, 0))
        return -1;
    d.flags |= b ? ARGS_F_ALLOW_UNKNOWN : 0u;
    if (g_bool(h, spec, "help", path, &b, 1))
        return -1;
    d.flags |= b ? 0u : ARGS_F_NO_HELP;
    if (g_bool(h, spec, "commandRequired", path, &b, 1))
        return -1;
    d.flags |= b ? 0u : ARGS_F_SUB_OPTIONAL;
    if (g_bool(h, spec, "posix", path, &b, 0))
        return -1;
    d.flags |= b ? ARGS_F_POSIX : 0u;
    if (root) {
        c = parent_or_self;
        if (args_cmd_set(c, &d, &st))
            return ajs_throw_status(h->ctx, &st);
    } else {
        c = args_cmd_add(parent_or_self, &d, &st);
        if (!c)
            return ajs_throw_status(h->ctx, &st);
    }
    if (g_array(h, spec, "options", path, ARGS_MAX_OPTS, &arr, &n))
        return -1;
    for (i = 0; i < n; i++) {
        e = JS_GetPropertyUint32(h->ctx, arr, i);
        if (JS_IsException(e) || conv_option(h, c, e, path, i)) {
            JS_FreeValue(h->ctx, e);
            JS_FreeValue(h->ctx, arr);
            return -1;
        }
        JS_FreeValue(h->ctx, e);
    }
    JS_FreeValue(h->ctx, arr);
    arr = JS_UNDEFINED;
    if (g_array(h, spec, "positionals", path, ARGS_MAX_POS, &arr, &n))
        return -1;
    for (i = 0; i < n; i++) {
        e = JS_GetPropertyUint32(h->ctx, arr, i);
        if (JS_IsException(e) || conv_positional(h, c, e, path, i)) {
            JS_FreeValue(h->ctx, e);
            JS_FreeValue(h->ctx, arr);
            return -1;
        }
        JS_FreeValue(h->ctx, e);
    }
    JS_FreeValue(h->ctx, arr);
    if (conv_groups(h, c, spec, path))
        return -1;
    return conv_commands(h, c, spec, path, depth);
}

int ajs_build_spec(JSContext* ctx, JSValueConst spec, ajs_cmd* out)
{
    ajs_hold h;
    args_status st;
    int rc;
    memset(&st, 0, sizeof st);
    out->spec = args_spec_new();
    out->name = NULL;
    if (!out->spec) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    ajs_hold_init(&h, ctx);
    if (!JS_IsObject(spec)) {
        JS_ThrowTypeError(ctx, "dyna:args: the command spec must be an object");
        rc = -1;
    } else
        rc = conv_cmd(&h, args_spec_root(out->spec), spec, "spec", 0, 1);
    if (!rc && args_spec_finalize(out->spec, &st))
        rc = ajs_throw_status(ctx, &st);
    if (!rc) {
        const char* nm = args_cmd_name(args_spec_root(out->spec));
        out->name = strdup(nm ? nm : "");
        if (!out->name) {
            JS_ThrowOutOfMemory(ctx);
            rc = -1;
        }
    }
    ajs_hold_free(&h);
    if (rc) {
        args_spec_free(out->spec);
        out->spec = NULL;
    }
    return rc;
}

#endif
