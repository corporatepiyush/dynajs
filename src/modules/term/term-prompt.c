#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

#include <errno.h>
#include <poll.h>
#include <stdatomic.h>
#include <sys/select.h>
#include <sys/stat.h>

#include "../../core/dyn-errstr.h"
#include "../../core/dyn-prompt.h"
#include "dyna-libc.h"

#define TP_WRITE_CHUNK 512
#define TP_RESERVE_BYTES 32
#define TP_READ_MAX 65536
#define TP_LIMIT_MAX 65535

typedef struct {
    pr_list_t* l;
    JSContext* ctx;
    JSRuntime* rt;
} tp_t;

static JSClassID tp_class_id;
static _Atomic int tp_a11y_override = -1;
static JSClassID tp_claim_id;
static _Atomic int tp_stdin_busy;
static uint8_t* tp_left;
static size_t tp_left_n;

static void tp_claim_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    if (JS_GetOpaque(val, tp_claim_id))
        atomic_store(&tp_stdin_busy, 0);
}

static const JSClassDef tp_claim_class = { "PromptClaim", .finalizer = tp_claim_finalizer };

static void* tp_alloc(void* ptr, size_t n)
{
    if (!n) {
        dyn_nat_free(ptr);
        return NULL;
    }
    return dyn_nat_realloc(ptr, n);
}

static int tp_poll(void* ud)
{
    return JS_CheckInterrupt(((tp_t*)ud)->ctx) != 0;
}

static void tp_dispose(void* native)
{
    tp_t* t = (tp_t*)native;
    pr_list_free(t->l);
    dyn_nat_free(t);
}

static const JSClassDef tp_class = {
    "List",
    .finalizer = dyn_res_finalizer,
};

static JSValue tp_fail(JSContext* ctx, const char* fn, long rc)
{
    switch (rc) {
    case PR_E_NOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case PR_E_INTR:
        if (JS_HasException(ctx))
            return JS_EXCEPTION;
        return JS_ThrowInternalError(ctx, "dyna:term prompt.%s: interrupted", fn);
    case PR_E_BIG:
        return JS_ThrowRangeError(ctx, "dyna:term prompt.%s: input too large (query over %d characters, label over %zu bytes, or more than %zu choices)", fn, PR_FZ_QMAX, PR_LIST_MAX_LABEL, PR_LIST_MAX_ITEMS);
    default:
        return JS_ThrowRangeError(ctx, "dyna:term prompt.%s: invalid argument", fn);
    }
}

static JSValue tp_at(JSContext* ctx, JSValueConst a, uint32_t j)
{
    JSValue* arr;
    uint32_t cnt;
    if (JS_GetFastArray(ctx, a, &arr, &cnt) && j < cnt)
        return JS_DupValue(ctx, arr[j]);
    return JS_GetPropertyUint32(ctx, a, j);
}

static int tp_opt_int(JSContext* ctx, JSValueConst v, const char* what, int lo, int hi, int* out)
{
    return tm_int(ctx, v, "prompt.List", what, lo, hi, out);
}

static JSValue tp_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "hints", "disabled", "multiple", "wrap", "minSelected", "maxSelected", "ambiguousWide" };
    pr_list_cfg_t cfg;
    JSValue hints = JS_UNDEFINED, dis = JS_UNDEFINED, res = JS_EXCEPTION;
    uint8_t* disb = NULL;
    tp_t* t = NULL;
    int64_t n = 0, i;
    int k, x, haveMax = 0;
    memset(&cfg, 0, sizeof cfg);
    if (argc < 1 || JS_IsArray(ctx, argv[0]) != 1)
        return JS_ThrowTypeError(ctx, "dyna:term prompt.List: labels must be an array of strings");
    if (dyn_js_len(ctx, argv[0], &n))
        return JS_EXCEPTION;
    if (n > (int64_t)PR_LIST_MAX_ITEMS)
        return JS_ThrowRangeError(ctx, "dyna:term prompt.List: more than %zu choices", PR_LIST_MAX_ITEMS);
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (dyn_opts_bag(ctx, argc, argv, 1, keys, 7, "prompt.List"))
            return JS_EXCEPTION;
        for (k = 0; k < 7; k++) {
            JSValue v;
            int r = 0;
            if (tm_prop(ctx, argv[1], keys[k], &v))
                goto fail;
            if (!JS_IsUndefined(v)) {
                switch (k) {
                case 0:
                    if (JS_IsArray(ctx, v) != 1) {
                        JS_ThrowTypeError(ctx, "dyna:term prompt.List: hints must be an array");
                        r = -1;
                    } else {
                        hints = JS_DupValue(ctx, v);
                    }
                    break;
                case 1:
                    if (JS_IsArray(ctx, v) != 1) {
                        JS_ThrowTypeError(ctx, "dyna:term prompt.List: disabled must be an array of indexes");
                        r = -1;
                    } else {
                        dis = JS_DupValue(ctx, v);
                    }
                    break;
                case 2:
                    r = tm_bool(ctx, v, "prompt.List", "multiple", &x);
                    if (!r && x)
                        cfg.flags |= PR_L_MULTI;
                    break;
                case 3:
                    r = tm_bool(ctx, v, "prompt.List", "wrap", &x);
                    if (!r && x)
                        cfg.flags |= PR_L_WRAP;
                    break;
                case 4:
                    r = tp_opt_int(ctx, v, "minSelected", 0, (int)PR_LIST_MAX_ITEMS, &x);
                    if (!r)
                        cfg.min_sel = (uint32_t)x;
                    break;
                case 5:
                    r = tp_opt_int(ctx, v, "maxSelected", 1, (int)PR_LIST_MAX_ITEMS, &x);
                    if (!r) {
                        cfg.max_sel = (uint32_t)x;
                        haveMax = 1;
                    }
                    break;
                default:
                    r = tm_bool(ctx, v, "prompt.List", "ambiguousWide", &x);
                    if (!r)
                        cfg.ambiguous = x ? 2 : 1;
                    break;
                }
            }
            JS_FreeValue(ctx, v);
            if (r)
                goto fail;
        }
    }
    if (haveMax && cfg.min_sel > cfg.max_sel) {
        JS_ThrowRangeError(ctx, "dyna:term prompt.List: minSelected is greater than maxSelected");
        goto fail;
    }
    if (!JS_IsUndefined(dis)) {
        int64_t dn, j;
        if (dyn_js_len(ctx, dis, &dn))
            goto fail;
        if (dn > n) {
            JS_ThrowRangeError(ctx, "dyna:term prompt.List: disabled has more entries than there are choices");
            goto fail;
        }
        disb = (uint8_t*)dyn_nat_calloc((size_t)(n ? n : 1), 1);
        if (!disb) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        for (j = 0; j < dn; j++) {
            JSValue v = tp_at(ctx, dis, (uint32_t)j);
            double d;
            if (JS_IsException(v))
                goto fail;
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) || !(d >= 0 && d < (double)n) || d != floor(d)) {
                JS_FreeValue(ctx, v);
                if (!JS_HasException(ctx))
                    JS_ThrowRangeError(ctx, "dyna:term prompt.List: disabled[%lld] is not an index of a choice", (long long)j);
                goto fail;
            }
            JS_FreeValue(ctx, v);
            disb[(size_t)d] = 1;
        }
    }
    t = (tp_t*)dyn_nat_calloc(1, sizeof *t);
    if (!t) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    t->ctx = ctx;
    t->rt = JS_GetRuntime(ctx);
    cfg.env.alloc = tp_alloc;
    cfg.env.poll = tp_poll;
    cfg.env.ud = t;
    t->l = pr_list_new(&cfg);
    if (!t->l) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    (void)pr_list_reserve(t->l, (size_t)n, (size_t)n * TP_RESERVE_BYTES);
    for (i = 0; i < n; i++) {
        JSValue v = tp_at(ctx, argv[0], (uint32_t)i), h = JS_UNDEFINED;
        const char *s, *hs = NULL;
        size_t sl, hl = 0;
        int rc;
        if (JS_IsException(v))
            goto fail;
        if (!(i & 1023) && JS_CheckInterrupt(ctx)) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        if (!JS_IsString(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "dyna:term prompt.List: labels[%lld] must be a string", (long long)i);
            goto fail;
        }
        s = JS_ToCStringLenUTF8(ctx, &sl, v);
        JS_FreeValue(ctx, v);
        if (!s)
            goto fail;
        if (!JS_IsUndefined(hints)) {
            h = tp_at(ctx, hints, (uint32_t)i);
            if (JS_IsException(h)) {
                JS_FreeCString(ctx, s);
                goto fail;
            }
            if (!JS_IsUndefined(h)) {
                if (!JS_IsString(h) || !(hs = JS_ToCStringLenUTF8(ctx, &hl, h))) {
                    if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "dyna:term prompt.List: hints[%lld] must be a string", (long long)i);
                    JS_FreeValue(ctx, h);
                    JS_FreeCString(ctx, s);
                    goto fail;
                }
            }
            JS_FreeValue(ctx, h);
        }
        rc = pr_list_add(t->l, (const uint8_t*)s, sl, (const uint8_t*)hs, hl, disb ? disb[i] : 0);
        JS_FreeCString(ctx, s);
        if (hs)
            JS_FreeCString(ctx, hs);
        if (rc) {
            (void)tp_fail(ctx, "List", rc);
            goto fail;
        }
    }
    JS_FreeValue(ctx, hints);
    JS_FreeValue(ctx, dis);
    dyn_nat_free(disb);
    return dyn_res_wrap(ctx, new_target, tp_class_id, t, tp_dispose);
fail:
    JS_FreeValue(ctx, hints);
    JS_FreeValue(ctx, dis);
    dyn_nat_free(disb);
    if (t) {
        pr_list_free(t->l);
        dyn_nat_free(t);
    }
    return res;
}

static tp_t* tp_get(JSContext* ctx, JSValueConst this_val)
{
    DynResource* r = dyn_res_get(ctx, this_val, tp_class_id);
    tp_t* t;
    if (!r)
        return NULL;
    t = (tp_t*)r->native;
    t->ctx = ctx;
    return t;
}

static JSValue tp_command(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const names[] = { "up", "down", "pageUp", "pageDown", "home", "end", "toggle", "all", "none" };
    tp_t* t = tp_get(ctx, this_val);
    const char* s;
    size_t n, i;
    int cmd = -1;
    if (!t)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term prompt.List.command: name required");
    if (tm_text(ctx, argv[0], "prompt.List.command", "name", &s, &n))
        return JS_EXCEPTION;
    for (i = 0; i < countof(names); i++)
        if (strlen(names[i]) == n && !memcmp(names[i], s, n))
            cmd = (int)i;
    JS_FreeCString(ctx, s);
    if (cmd < 0)
        return JS_ThrowRangeError(ctx, "dyna:term prompt.List.command: unknown command (up, down, pageUp, pageDown, home, end, toggle, all, none)");
    return JS_NewInt32(ctx, (int32_t)pr_list_cmd(t->l, cmd));
}

static JSValue tp_set_query(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tp_t* t = tp_get(ctx, this_val);
    const char* s;
    size_t n;
    long r;
    if (!t)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term prompt.List.setQuery: query required");
    if (tm_text(ctx, argv[0], "prompt.List.setQuery", "query", &s, &n))
        return JS_EXCEPTION;
    r = pr_list_set_query(t->l, (const uint8_t*)s, n);
    JS_FreeCString(ctx, s);
    if (r < 0)
        return tp_fail(ctx, "List.setQuery", r);
    return JS_NewInt64(ctx, r);
}

static JSValue tp_index_op(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    tp_t* t = tp_get(ctx, this_val);
    int idx, on = 1, rc;
    if (!t)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term prompt.List: index required");
    if (tm_int(ctx, argv[0], magic ? "prompt.List.goto" : "prompt.List.select", "index", 0, (int)PR_LIST_MAX_ITEMS, &idx))
        return JS_EXCEPTION;
    if (!magic && argc > 1 && !JS_IsUndefined(argv[1]) && tm_bool(ctx, argv[1], "prompt.List.select", "on", &on))
        return JS_EXCEPTION;
    rc = magic ? pr_list_goto(t->l, (size_t)idx) : pr_list_select(t->l, (size_t)idx, on);
    if (rc == PR_E_MAX)
        return JS_ThrowRangeError(ctx, "dyna:term prompt.List.select: more than maxSelected choices");
    if (rc)
        return JS_ThrowRangeError(ctx, "dyna:term prompt.List.%s: not an enabled choice of this list%s", magic ? "goto" : "select", magic ? " view" : " (or the list is not multiple)");
    return JS_UNDEFINED;
}

static JSValue tp_accept(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    tp_t* t = tp_get(ctx, this_val);
    int rc;
    if (!t)
        return JS_EXCEPTION;
    rc = pr_list_accept(t->l);
    if (rc == PR_E_EMPTY)
        return JS_NewString(ctx, "empty");
    if (rc == PR_E_MIN)
        return JS_NewString(ctx, "min");
    return JS_NULL;
}

static JSValue tp_result(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    tp_t* t = tp_get(ctx, this_val);
    uint32_t* buf;
    size_t n, i;
    JSValue a;
    if (!t)
        return JS_EXCEPTION;
    n = pr_list_result(t->l, NULL, 0);
    buf = (uint32_t*)dyn_nat_malloc((n ? n : 1) * sizeof *buf);
    if (!buf)
        return JS_ThrowOutOfMemory(ctx);
    (void)pr_list_result(t->l, buf, n);
    a = JS_NewArray(ctx);
    if (JS_IsException(a)) {
        dyn_nat_free(buf);
        return a;
    }
    for (i = 0; i < n; i++)
        if (JS_SetPropertyUint32(ctx, a, (uint32_t)i, JS_NewUint32(ctx, buf[i])) < 0) {
            JS_FreeValue(ctx, a);
            dyn_nat_free(buf);
            return JS_EXCEPTION;
        }
    dyn_nat_free(buf);
    return a;
}

static JSValue tp_render(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "highlight", "color" };
    tp_t* t = tp_get(ctx, this_val);
    pr_list_view_t v;
    unsigned flags = 0;
    int cols, rows, rc, k;
    size_t i, start = 0, nl = 0;
    JSValue o, lines;
    if (!t)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term prompt.List.render: cols and rows required");
    if (tm_int(ctx, argv[0], "prompt.List.render", "cols", 1, 1 << 20, &cols) || tm_int(ctx, argv[1], "prompt.List.render", "rows", 1, 4096, &rows))
        return JS_EXCEPTION;
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        if (dyn_opts_bag(ctx, argc, argv, 2, keys, 2, "prompt.List.render"))
            return JS_EXCEPTION;
        for (k = 0; k < 2; k++) {
            JSValue p;
            int x, r;
            if (tm_prop(ctx, argv[2], keys[k], &p))
                return JS_EXCEPTION;
            if (!JS_IsUndefined(p)) {
                r = tm_bool(ctx, p, "prompt.List.render", keys[k], &x);
                if (!r && x)
                    flags |= k == 0 ? PR_R_HIGHLIGHT : PR_R_COLOR;
                JS_FreeValue(ctx, p);
                if (r)
                    return JS_EXCEPTION;
            }
        }
    }
    rc = pr_list_render(t->l, (size_t)cols, (size_t)rows, flags, &v);
    if (rc)
        return tp_fail(ctx, "List.render", rc);
    o = JS_NewObject(ctx);
    lines = JS_NewArray(ctx);
    if (JS_IsException(o) || JS_IsException(lines)) {
        JS_FreeValue(ctx, o);
        JS_FreeValue(ctx, lines);
        return JS_EXCEPTION;
    }
    for (i = 0; i <= v.len && v.nlines; i++) {
        if (i == v.len || v.text[i] == '\n') {
            JSValue s = JS_NewStringLen(ctx, (const char*)v.text + start, i - start);
            if (JS_IsException(s) || JS_SetPropertyUint32(ctx, lines, (uint32_t)nl++, s) < 0)
                goto fail;
            start = i + 1;
        }
    }
    if (JS_DefinePropertyValueStr(ctx, o, "lines", lines, JS_PROP_C_W_E) < 0)
        goto fail2;
    if (JS_DefinePropertyValueStr(ctx, o, "first", JS_NewInt64(ctx, (int64_t)v.first), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, o, "cursor", JS_NewInt64(ctx, v.cursor_line), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, o, "total", JS_NewInt64(ctx, (int64_t)v.total), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, o, "selected", JS_NewInt64(ctx, (int64_t)v.nsel), JS_PROP_C_W_E) < 0)
        goto fail2;
    return o;
fail:
    JS_FreeValue(ctx, lines);
fail2:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static JSValue tp_getter(JSContext* ctx, JSValueConst this_val, int magic)
{
    tp_t* t = tp_get(ctx, this_val);
    if (!t)
        return JS_EXCEPTION;
    switch (magic) {
    case 0:
        return JS_NewInt64(ctx, (int64_t)pr_list_count(t->l));
    case 1:
        return JS_NewInt64(ctx, (int64_t)pr_list_matches(t->l));
    case 2:
        return JS_NewInt64(ctx, pr_list_current(t->l));
    default:
        return JS_NewInt64(ctx, (int64_t)pr_list_nsel(t->l));
    }
}

static const JSCFunctionListEntry tp_proto[] = {
    JS_CFUNC_DEF("command", 1, tp_command),
    JS_CFUNC_DEF("setQuery", 1, tp_set_query),
    JS_CFUNC_MAGIC_DEF("select", 2, tp_index_op, 0),
    JS_CFUNC_MAGIC_DEF("goto", 1, tp_index_op, 1),
    JS_CFUNC_DEF("accept", 0, tp_accept),
    JS_CFUNC_DEF("result", 0, tp_result),
    JS_CFUNC_DEF("render", 3, tp_render),
    JS_CGETSET_MAGIC_DEF("size", tp_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("matches", tp_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("current", tp_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("selected", tp_getter, NULL, 3),
};

typedef struct {
    uint32_t key, idx;
} tp_hit_t;

static int tp_hit_cmp(const void* a, const void* b)
{
    const tp_hit_t *x = (const tp_hit_t*)a, *y = (const tp_hit_t*)b;
    return x->key < y->key ? -1 : x->key > y->key ? 1 : x->idx < y->idx ? -1 : x->idx > y->idx;
}

static JSValue tp_fuzzy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "limit", "positions" };
    pr_fz_t* fz = NULL;
    tp_hit_t* hits = NULL;
    const char* q;
    size_t qn, nh = 0, i, take;
    int64_t n, j;
    int limit = 100, positions = 1, k, rc;
    JSValue out = JS_UNDEFINED;
    (void)this_val;
    if (argc < 2 || !JS_IsString(argv[0]) || JS_IsArray(ctx, argv[1]) != 1)
        return JS_ThrowTypeError(ctx, "dyna:term prompt.fuzzy: (query: string, items: string[], options?)");
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        if (dyn_opts_bag(ctx, argc, argv, 2, keys, 2, "prompt.fuzzy"))
            return JS_EXCEPTION;
        for (k = 0; k < 2; k++) {
            JSValue p;
            int r = 0;
            if (tm_prop(ctx, argv[2], keys[k], &p))
                return JS_EXCEPTION;
            if (!JS_IsUndefined(p)) {
                r = k == 0 ? tm_int(ctx, p, "prompt.fuzzy", "limit", 0, TP_LIMIT_MAX, &limit) : tm_bool(ctx, p, "prompt.fuzzy", "positions", &positions);
                JS_FreeValue(ctx, p);
                if (r)
                    return JS_EXCEPTION;
            }
        }
    }
    if (dyn_js_len(ctx, argv[1], &n))
        return JS_EXCEPTION;
    if (n > (int64_t)PR_LIST_MAX_ITEMS)
        return JS_ThrowRangeError(ctx, "dyna:term prompt.fuzzy: more than %zu items", PR_LIST_MAX_ITEMS);
    if (tm_text(ctx, argv[0], "prompt.fuzzy", "query", &q, &qn))
        return JS_EXCEPTION;
    rc = pr_fz_new(&fz, &(pr_cfg_t) { tp_alloc, NULL, NULL }, (const uint8_t*)q, qn);
    JS_FreeCString(ctx, q);
    if (rc)
        return tp_fail(ctx, "fuzzy", rc);
    hits = (tp_hit_t*)dyn_nat_malloc((size_t)(n ? n : 1) * sizeof *hits);
    if (!hits) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    for (j = 0; j < n; j++) {
        JSValue v = tp_at(ctx, argv[1], (uint32_t)j);
        const char* s;
        size_t sl;
        int32_t sc;
        uint32_t ncp;
        if (JS_IsException(v))
            goto done;
        if (!(j & 1023) && JS_CheckInterrupt(ctx)) {
            JS_FreeValue(ctx, v);
            goto done;
        }
        if (!JS_IsString(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "dyna:term prompt.fuzzy: items[%lld] must be a string", (long long)j);
            goto done;
        }
        s = JS_ToCStringLenUTF8(ctx, &sl, v);
        JS_FreeValue(ctx, v);
        if (!s)
            goto done;
        rc = pr_fz_score(fz, (const uint8_t*)s, sl, &sc, &ncp);
        JS_FreeCString(ctx, s);
        if (rc < 0) {
            (void)tp_fail(ctx, "fuzzy", rc);
            goto done;
        }
        if (rc) {
            hits[nh].key = pr_fz_key(sc, ncp);
            hits[nh].idx = (uint32_t)j;
            nh++;
        }
    }
    if (qn)
        qsort(hits, nh, sizeof *hits, tp_hit_cmp);
    take = nh < (size_t)limit ? nh : (size_t)limit;
    out = JS_NewArray(ctx);
    if (JS_IsException(out))
        goto done;
    for (i = 0; i < take; i++) {
        JSValue e = JS_NewObject(ctx), v, pa;
        const char* s;
        size_t sl;
        int32_t sc = 0;
        uint32_t pos[PR_FZ_QMAX];
        size_t np = 0, p;
        if (JS_IsException(e))
            goto bad;
        v = tp_at(ctx, argv[1], hits[i].idx);
        if (JS_IsException(v) || !JS_IsString(v) || !(s = JS_ToCStringLenUTF8(ctx, &sl, v))) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:term prompt.fuzzy: items changed during the call");
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, e);
            goto bad;
        }
        JS_FreeValue(ctx, v);
        rc = pr_fz_match(fz, (const uint8_t*)s, sl, &sc, pos, PR_FZ_QMAX, &np);
        JS_FreeCString(ctx, s);
        if (rc < 0) {
            JS_FreeValue(ctx, e);
            (void)tp_fail(ctx, "fuzzy", rc);
            goto bad;
        }
        pa = JS_NewArray(ctx);
        if (JS_IsException(pa)) {
            JS_FreeValue(ctx, e);
            goto bad;
        }
        for (p = 0; positions && p < np; p++)
            if (JS_SetPropertyUint32(ctx, pa, (uint32_t)p, JS_NewUint32(ctx, pos[p])) < 0) {
                JS_FreeValue(ctx, pa);
                JS_FreeValue(ctx, e);
                goto bad;
            }
        if (JS_DefinePropertyValueStr(ctx, e, "index", JS_NewUint32(ctx, hits[i].idx), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, e, "score", JS_NewInt32(ctx, sc), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, pa);
            JS_FreeValue(ctx, e);
            goto bad;
        }
        if (JS_DefinePropertyValueStr(ctx, e, "positions", pa, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, e);
            goto bad;
        }
        if (JS_SetPropertyUint32(ctx, out, (uint32_t)i, e) < 0)
            goto bad;
    }
    goto done;
bad:
    JS_FreeValue(ctx, out);
    out = JS_EXCEPTION;
done:
    pr_fz_free(fz);
    dyn_nat_free(hits);
    return JS_IsUndefined(out) ? JS_EXCEPTION : out;
}

int tm_a11y_now(int* source)
{
    return pr_a11y_resolve(atomic_load(&tp_a11y_override), getenv("DYNA_A11Y"), getenv("TERM"), source);
}

static JSValue tp_a11y_enabled(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    (void)this_val;
    return JS_NewBool(ctx, tm_a11y_now(NULL));
}

static JSValue tp_a11y_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1 || (!JS_IsBool(argv[0]) && !JS_IsNull(argv[0])))
        return JS_ThrowTypeError(ctx, "dyna:term a11y.set: value must be true, false or null");
    atomic_store(&tp_a11y_override, JS_IsNull(argv[0]) ? -1 : JS_ToBool(ctx, argv[0]));
    return JS_UNDEFINED;
}

static JSValue tp_a11y_color(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    (void)this_val;
    return JS_NewBool(ctx, pr_color_resolve(getenv("NO_COLOR"), getenv("TERM")));
}

static JSValue tp_a11y_settings(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    static const char* const src[] = { "none", "option", "env", "term" };
    int source = 0, on = tm_a11y_now(&source);
    JSValue o = JS_NewObject(ctx);
    (void)this_val;
    if (JS_IsException(o))
        return o;
    if (JS_DefinePropertyValueStr(ctx, o, "enabled", JS_NewBool(ctx, on), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, o, "source", JS_NewString(ctx, src[source]), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, o, "animation", JS_NewBool(ctx, !on), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, o, "boxDrawing", JS_NewBool(ctx, !on), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, o, "color", JS_NewBool(ctx, pr_color_resolve(getenv("NO_COLOR"), getenv("TERM"))), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, o, "numberedChoices", JS_NewBool(ctx, on), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, o, "statusLines", JS_NewBool(ctx, on), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static const JSCFunctionListEntry tp_a11y_funcs[] = {
    JS_CFUNC_DEF("enabled", 0, tp_a11y_enabled),
    JS_CFUNC_DEF("set", 1, tp_a11y_set),
    JS_CFUNC_DEF("color", 0, tp_a11y_color),
    JS_CFUNC_DEF("settings", 0, tp_a11y_settings),
};

static JSValue tp_n_isatty(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd;
    (void)this_val;
    if (argc < 1 || tm_int(ctx, argv[0], "prompt", "fd", 0, 1 << 20, &fd))
        return JS_EXCEPTION;
    return JS_NewBool(ctx, js_px_isatty(fd) == 1);
}

static JSValue tp_n_unwatchable(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    struct timeval now = { 0, 0 };
    struct stat st;
    fd_set rd;
    int fd;
    (void)this_val;
    if (argc < 1 || tm_int(ctx, argv[0], "prompt", "fd", 0, 1 << 20, &fd))
        return JS_EXCEPTION;
    if (fd >= FD_SETSIZE || fstat(fd, &st) != 0 || !S_ISCHR(st.st_mode) || js_px_isatty(fd) == 1)
        return JS_FALSE;
    FD_ZERO(&rd);
    FD_SET(fd, &rd);
    return JS_NewBool(ctx, select(fd + 1, &rd, NULL, NULL, &now) == 1);
}

static JSValue tp_io_error(JSContext* ctx, const char* who, int e)
{
    JSValue ex;
    const char* code = e == EPIPE ? "EPIPE" : e == EBADF ? "EBADF" : e == EIO ? "EIO" : e == ENOSPC ? "ENOSPC" : e == EISDIR ? "EISDIR" : "EUNKNOWN";
    JS_ThrowInternalError(ctx, "dyna:term prompt: %s failed: %s", who, dyn_errstr(e));
    ex = JS_GetException(ctx);
    if (JS_IsObject(ex) && JS_DefinePropertyValueStr(ctx, ex, "code", JS_NewString(ctx, code), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, ex);
        return JS_EXCEPTION;
    }
    return JS_Throw(ctx, ex);
}

static uint8_t* tp_view(JSContext* ctx, JSValueConst v, size_t* n, JSValue* hold)
{
    size_t off, vl, bpe, ab;
    uint8_t* base;
    if (JS_GetBufferKind(v) != JS_BUFFER_KIND_VIEW) {
        JS_ThrowTypeError(ctx, "dyna:term prompt: buffer must be a Uint8Array");
        return NULL;
    }
    *hold = JS_GetArrayBufferView(ctx, v, &off, &vl, &bpe);
    if (JS_IsException(*hold))
        return NULL;
    base = JS_GetArrayBuffer(ctx, &ab, *hold);
    if (bpe != 1 || !base || off > ab || vl > ab - off) {
        JS_FreeValue(ctx, *hold);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:term prompt: buffer must be a non-empty Uint8Array");
        return NULL;
    }
    *n = vl;
    return base + off;
}

static JSValue tp_n_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd;
    uint8_t* p;
    size_t n;
    struct pollfd pf;
    int64_t r;
    JSValue hold;
    (void)this_val;
    if (argc < 2 || tm_int(ctx, argv[0], "prompt", "fd", 0, 1 << 20, &fd))
        return JS_EXCEPTION;
    p = tp_view(ctx, argv[1], &n, &hold);
    if (!p)
        return JS_EXCEPTION;
    if (n > TP_READ_MAX)
        n = TP_READ_MAX;
    pf.fd = fd;
    pf.events = POLLIN;
    pf.revents = 0;
    if (poll(&pf, 1, 0) <= 0) {
        JS_FreeValue(ctx, hold);
        return JS_NewInt32(ctx, -1);
    }
    r = js_px_rw(fd, 0, p, n, -1);
    JS_FreeValue(ctx, hold);
    if (r == -EAGAIN || r == -EINTR)
        return JS_NewInt32(ctx, -1);
    if (r < 0)
        return tp_io_error(ctx, "read", (int)-r);
    return JS_NewInt64(ctx, r);
}

static JSValue tp_n_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd;
    uint8_t* p;
    size_t n;
    struct pollfd pf;
    int64_t r;
    (void)this_val;
    if (argc < 2 || tm_int(ctx, argv[0], "prompt", "fd", 0, 1 << 20, &fd))
        return JS_EXCEPTION;
    if (tm_bytes(ctx, argv[1], "prompt", (size_t)1 << 20, &p, &n))
        return JS_EXCEPTION;
    pf.fd = fd;
    pf.events = POLLOUT;
    pf.revents = 0;
    if (poll(&pf, 1, 0) <= 0) {
        js_free(ctx, p);
        return JS_NewInt32(ctx, -1);
    }
    r = js_px_rw(fd, 1, p, n > TP_WRITE_CHUNK ? TP_WRITE_CHUNK : n, -1);
    js_free(ctx, p);
    if (r == -EAGAIN || r == -EINTR)
        return JS_NewInt32(ctx, -1);
    if (r < 0)
        return tp_io_error(ctx, "write", (int)-r);
    return JS_NewInt64(ctx, r);
}

static JSValue tp_n_watch(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd, w;
    (void)this_val;
    if (argc < 3 || tm_int(ctx, argv[0], "prompt", "fd", 0, 1 << 20, &fd) || tm_bool(ctx, argv[1], "prompt", "write", &w))
        return JS_EXCEPTION;
    if (!JS_IsNull(argv[2]) && !JS_IsFunction(ctx, argv[2]))
        return JS_ThrowTypeError(ctx, "dyna:term prompt: handler must be a function or null");
    if (js_px_set_fd_handler(ctx, fd, w, argv[2], "prompt") < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static JSValue tp_n_a11y(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return tp_a11y_enabled(ctx, this_val, argc, argv);
}

static JSValue tp_n_parse_yesno(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n;
    int r;
    (void)this_val;
    if (argc < 1 || tm_text(ctx, argv[0], "prompt", "text", &s, &n))
        return JS_EXCEPTION;
    r = pr_parse_yesno((const uint8_t*)s, n);
    JS_FreeCString(ctx, s);
    return JS_NewInt32(ctx, r);
}

static JSValue tp_n_parse_choices(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n, i;
    int count, single;
    long r;
    uint32_t* buf;
    JSValue a;
    (void)this_val;
    if (argc < 3 || tm_text(ctx, argv[0], "prompt", "text", &s, &n))
        return JS_EXCEPTION;
    if (tm_int(ctx, argv[1], "prompt", "count", 0, (int)PR_LIST_MAX_ITEMS, &count) || tm_bool(ctx, argv[2], "prompt", "single", &single)) {
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    buf = (uint32_t*)dyn_nat_malloc((size_t)PR_LIST_MAX_ITEMS * sizeof *buf);
    if (!buf) {
        JS_FreeCString(ctx, s);
        return JS_ThrowOutOfMemory(ctx);
    }
    r = pr_parse_choices((const uint8_t*)s, n, (size_t)count, single, buf, PR_LIST_MAX_ITEMS);
    JS_FreeCString(ctx, s);
    if (r < 0) {
        dyn_nat_free(buf);
        return JS_NewString(ctx, r == PR_E_ARG ? "range" : r == PR_E_BIG ? "big" : "syntax");
    }
    a = JS_NewArray(ctx);
    if (JS_IsException(a)) {
        dyn_nat_free(buf);
        return a;
    }
    for (i = 0; i < (size_t)r; i++)
        if (JS_SetPropertyUint32(ctx, a, (uint32_t)i, JS_NewUint32(ctx, buf[i])) < 0) {
            JS_FreeValue(ctx, a);
            dyn_nat_free(buf);
            return JS_EXCEPTION;
        }
    dyn_nat_free(buf);
    return a;
}

static JSValue tp_n_parse_number(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n;
    int integer = 0, rc;
    double d = 0;
    (void)this_val;
    if (argc < 2 || tm_text(ctx, argv[0], "prompt", "text", &s, &n))
        return JS_EXCEPTION;
    if (tm_bool(ctx, argv[1], "prompt", "integer", &integer)) {
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    rc = pr_parse_number((const uint8_t*)s, n, integer ? PR_N_INTEGER : 0, &d);
    JS_FreeCString(ctx, s);
    return rc ? JS_NULL : JS_NewFloat64(ctx, d);
}

static JSValue tp_n_claim(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue o;
    (void)this_val;
    (void)argc;
    (void)argv;
    JS_NewClassID(&tp_claim_id);
    if (!JS_IsRegisteredClass(rt, tp_claim_id) && JS_NewClass(rt, tp_claim_id, &tp_claim_class) < 0)
        return JS_ThrowOutOfMemory(ctx);
    o = JS_NewObjectProtoClass(ctx, JS_NULL, tp_claim_id);
    if (JS_IsException(o))
        return o;
    if (atomic_exchange(&tp_stdin_busy, 1)) {
        JS_FreeValue(ctx, o);
        return JS_NULL;
    }
    JS_SetOpaque(o, &tp_stdin_busy);
    return o;
}

static JSValue tp_n_pending(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1 || !JS_GetOpaque(argv[0], tp_claim_id))
        return JS_ThrowTypeError(ctx, "dyna:term prompt: no claim");
    return JS_NewArrayBufferCopy(ctx, tp_left ? tp_left : (const uint8_t*)"", tp_left_n);
}

static JSValue tp_n_release(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint8_t *b, *keep = NULL;
    size_t n = 0;
    JSValue hold;
    (void)this_val;
    if (argc < 2 || !JS_GetOpaque(argv[0], tp_claim_id))
        return JS_ThrowTypeError(ctx, "dyna:term prompt: no claim");
    b = tp_view(ctx, argv[1], &n, &hold);
    if (!b)
        return JS_EXCEPTION;
    if (n) {
        keep = (uint8_t*)malloc(n);
        if (keep)
            memcpy(keep, b, n);
    }
    JS_FreeValue(ctx, hold);
    free(tp_left);
    tp_left = keep;
    tp_left_n = keep ? n : 0;
    JS_SetOpaque(argv[0], NULL);
    atomic_store(&tp_stdin_busy, 0);
    return n && !keep ? JS_ThrowOutOfMemory(ctx) : JS_UNDEFINED;
}

typedef struct {
    const char* name;
    JSCFunction* fn;
    int len;
} tp_nfn_t;

static const tp_nfn_t tp_native_funcs[] = {
    { "isatty", tp_n_isatty, 1 },
    { "unwatchable", tp_n_unwatchable, 1 },
    { "read", tp_n_read, 2 },
    { "write", tp_n_write, 2 },
    { "watch", tp_n_watch, 3 },
    { "a11y", tp_n_a11y, 0 },
    { "color", tp_a11y_color, 0 },
    { "parseYesNo", tp_n_parse_yesno, 1 },
    { "parseChoices", tp_n_parse_choices, 3 },
    { "parseNumber", tp_n_parse_number, 2 },
    { "claim", tp_n_claim, 0 },
    { "pending", tp_n_pending, 1 },
    { "release", tp_n_release, 2 },
};

static int tp_native_set(JSContext* ctx, JSValueConst native)
{
    size_t i;
    for (i = 0; i < countof(tp_native_funcs); i++) {
        JSValue f = JS_NewCFunction(ctx, tp_native_funcs[i].fn, tp_native_funcs[i].name, tp_native_funcs[i].len);
        if (JS_IsException(f) || JS_SetPropertyStr(ctx, native, tp_native_funcs[i].name, f) < 0)
            return -1;
    }
    return 0;
}

JSValue tm_eval_module(JSContext* ctx, const char* src, const char* name)
{
    return JS_Eval(ctx, src, strlen(src), name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
}

static JSValue tp_load(JSContext* ctx, JSValueConst holder)
{
    JSValue mod, ev, ns, init, native, api = JS_EXCEPTION, list, prompt;
    JSModuleDef* m;
    mod = tm_eval_module(ctx, tp_driver_src, "<dyna:term prompt>");
    if (JS_IsException(mod))
        return mod;
    m = (JSModuleDef*)JS_VALUE_GET_PTR(mod);
    ev = JS_EvalFunction(ctx, mod);
    if (JS_IsException(ev))
        return ev;
    if (JS_PromiseState(ctx, ev) == JS_PROMISE_REJECTED) {
        JSValue err = JS_PromiseResult(ctx, ev);
        JS_FreeValue(ctx, ev);
        return JS_Throw(ctx, err);
    }
    JS_FreeValue(ctx, ev);
    ns = JS_GetModuleNamespace(ctx, m);
    if (JS_IsException(ns))
        return ns;
    init = JS_GetPropertyStr(ctx, ns, "init");
    JS_FreeValue(ctx, ns);
    if (JS_IsException(init))
        return init;
    native = JS_NewObject(ctx);
    if (JS_IsException(native)) {
        JS_FreeValue(ctx, init);
        return native;
    }
    prompt = JS_GetPropertyStr(ctx, holder, "prompt");
    list = JS_IsException(prompt) ? prompt : JS_GetPropertyStr(ctx, prompt, "List");
    JS_FreeValue(ctx, prompt);
    if (!JS_IsException(list) && tp_native_set(ctx, native) < 0) {
        JS_FreeValue(ctx, list);
        list = JS_EXCEPTION;
    }
    if (JS_IsException(list) || JS_SetPropertyStr(ctx, native, "List", list) < 0 || JS_SetPropertyStr(ctx, native, "maxItems", JS_NewInt64(ctx, (int64_t)PR_LIST_MAX_ITEMS)) < 0) {
        JS_FreeValue(ctx, init);
        JS_FreeValue(ctx, native);
        return JS_EXCEPTION;
    }
    api = JS_Call(ctx, init, JS_UNDEFINED, 1, (JSValueConst*)&native);
    JS_FreeValue(ctx, init);
    JS_FreeValue(ctx, native);
    return api;
}

static JSValue tp_stub(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    static const char* const names[] = { "text", "password", "confirm", "select", "multiselect", "search", "number" };
    JSValue api = JS_GetPropertyStr(ctx, data[0], "api"), fn, r;
    (void)this_val;
    if (JS_IsException(api))
        return api;
    if (JS_IsUndefined(api)) {
        api = tp_load(ctx, data[0]);
        if (JS_IsException(api))
            return api;
        if (JS_SetPropertyStr(ctx, data[0], "api", JS_DupValue(ctx, api)) < 0) {
            JS_FreeValue(ctx, api);
            return JS_EXCEPTION;
        }
    }
    fn = JS_GetPropertyStr(ctx, api, names[magic]);
    JS_FreeValue(ctx, api);
    if (JS_IsException(fn))
        return fn;
    r = JS_Call(ctx, fn, JS_UNDEFINED, argc > 0 ? 1 : 0, argv);
    JS_FreeValue(ctx, fn);
    return r;
}

static int tp_register_class(JSContext* ctx, JSValueConst target)
{
    return dyn_register_target_class(ctx, target, &tp_class_id, &tp_class, tp_proto, (int)countof(tp_proto), tp_ctor, 1, "List", 1);
}

int tm_prompt_declare(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExport(ctx, m, "prompt") < 0 || JS_AddModuleExport(ctx, m, "a11y") < 0 ? -1 : 0;
}

int tm_prompt_export(JSContext* ctx, JSModuleDef* m)
{
    static const char* const names[] = { "text", "password", "confirm", "select", "multiselect", "search", "number" };
    JSValue prompt = JS_NewObject(ctx), a11y = JS_NewObject(ctx), holder = JS_NewObject(ctx);
    size_t i;
    if (JS_IsException(prompt) || JS_IsException(a11y) || JS_IsException(holder))
        goto fail;
    if (tp_register_class(ctx, prompt) < 0 || JS_SetPropertyStr(ctx, holder, "prompt", JS_DupValue(ctx, prompt)) < 0)
        goto fail;
    if (JS_SetPropertyStr(ctx, prompt, "fuzzy", JS_NewCFunction(ctx, tp_fuzzy, "fuzzy", 2)) < 0)
        goto fail;
    for (i = 0; i < countof(names); i++) {
        JSValue f = JS_NewCFunctionData(ctx, tp_stub, 1, (int)i, 1, (JSValueConst*)&holder);
        if (JS_IsException(f) || JS_SetPropertyStr(ctx, prompt, names[i], f) < 0)
            goto fail;
    }
    if (JS_SetPropertyFunctionList(ctx, a11y, tp_a11y_funcs, (int)countof(tp_a11y_funcs)) < 0)
        goto fail;
    JS_FreeValue(ctx, holder);
    if (JS_SetModuleExport(ctx, m, "prompt", prompt) < 0) {
        JS_FreeValue(ctx, a11y);
        return -1;
    }
    return JS_SetModuleExport(ctx, m, "a11y", a11y) < 0 ? -1 : 0;
fail:
    JS_FreeValue(ctx, prompt);
    JS_FreeValue(ctx, a11y);
    JS_FreeValue(ctx, holder);
    return -1;
}

#endif
