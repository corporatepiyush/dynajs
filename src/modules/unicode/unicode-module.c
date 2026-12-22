#include "unicode-internal.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_UNICODE)

static JSValue uwj_number(JSContext* ctx, uint64_t v)
{
    return v <= INT32_MAX ? JS_NewInt32(ctx, (int32_t)v) : JS_NewFloat64(ctx, (double)v);
}

static JSValue uwj_width_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uwj_args a;
    uwj_text t;
    uint64_t w;
    int rc;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:unicode: width(text) needs text");
    uwj_args_init(ctx, &a);
    if (uwj_parse_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, UWJ_A_AMBIGUOUS | UWJ_A_TAB | UWJ_A_MULTILINE, &a))
        return JS_EXCEPTION;
    if (uwj_text_get(ctx, argv[0], 1, &t))
        return JS_EXCEPTION;
    a.o.poll = uwj_poll;
    a.o.ud = ctx;
    rc = uw_width(&a.o, t.p, t.n, &w);
    uwj_text_free(ctx, &t);
    return rc ? JS_EXCEPTION : uwj_number(ctx, w);
}

static JSValue uwj_count_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uwj_args a;
    uwj_text t;
    uint64_t c;
    int rc;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:unicode: countGraphemes(text) needs text");
    uwj_args_init(ctx, &a);
    if (uwj_text_get(ctx, argv[0], 1, &t))
        return JS_EXCEPTION;
    a.o.poll = uwj_poll;
    a.o.ud = ctx;
    rc = uw_count(&a.o, t.p, t.n, &c);
    uwj_text_free(ctx, &t);
    return rc ? JS_EXCEPTION : uwj_number(ctx, c);
}

static JSValue uwj_char_width_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uwj_args a;
    uint64_t cp;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:unicode: charWidth(codePoint) needs a code point");
    uwj_args_init(ctx, &a);
    if (uwj_columns(ctx, argv[0], "codePoint", 1114111, 0, &cp))
        return JS_EXCEPTION;
    if (uwj_parse_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, UWJ_A_AMBIGUOUS, &a))
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, (int32_t)uw_cp_width((uint32_t)cp, a.o.ambiguous));
}

static JSValue uwj_graphemes_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uwj_args a;
    uwj_text t;
    JSValue arr, s;
    uint64_t cnt;
    uint32_t k = 0;
    size_t pos = 0, polled = 0;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:unicode: graphemes(text) needs text");
    uwj_args_init(ctx, &a);
    if (uwj_text_get(ctx, argv[0], 0, &t))
        return JS_EXCEPTION;
    a.o.poll = uwj_poll;
    a.o.ud = ctx;
    if (uw_count(&a.o, t.p, t.n, &cnt)) {
        uwj_text_free(ctx, &t);
        return JS_EXCEPTION;
    }
    if (cnt > UWJ_MAX_ITEMS) {
        uwj_text_free(ctx, &t);
        return JS_ThrowRangeError(ctx, "dyna:unicode: graphemes(text) has more than %u clusters; use countGraphemes or slice", UWJ_MAX_ITEMS);
    }
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        uwj_text_free(ctx, &t);
        return arr;
    }
    while (pos < t.n) {
        uint32_t w;
        size_t e;
        if (pos - polled >= UW_POLL_BYTES) {
            polled = pos;
            if (uwj_poll(ctx))
                goto fail;
        }
        e = uw_next(&a.o, t.p, t.n, pos, &w);
        if (e == pos)
            goto fail;
        s = uwj_str(ctx, t.p + pos, e - pos);
        if (JS_IsException(s))
            goto fail;
        if (JS_DefinePropertyValueUint32(ctx, arr, k++, s, JS_PROP_C_W_E) < 0)
            goto fail;
        pos = e;
    }
    uwj_text_free(ctx, &t);
    return arr;
fail:
    uwj_text_free(ctx, &t);
    JS_FreeValue(ctx, arr);
    return JS_EXCEPTION;
}

static JSValue uwj_slice_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uwj_args a;
    uwj_text t;
    uint64_t c0 = 0, c1 = UINT64_MAX;
    size_t b0, b1;
    JSValue r;
    int rc;
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:unicode: slice(text, start, end) needs a string");
    uwj_args_init(ctx, &a);
    if (argc > 1 && !JS_IsUndefined(argv[1]) && uwj_columns(ctx, argv[1], "start", 9007199254740991.0, 1, &c0))
        return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && uwj_columns(ctx, argv[2], "end", 9007199254740991.0, 1, &c1))
        return JS_EXCEPTION;
    if (uwj_parse_opts(ctx, argc > 3 ? argv[3] : JS_UNDEFINED, UWJ_A_AMBIGUOUS | UWJ_A_TAB, &a))
        return JS_EXCEPTION;
    if (uwj_text_get(ctx, argv[0], 0, &t))
        return JS_EXCEPTION;
    a.o.poll = uwj_poll;
    a.o.ud = ctx;
    rc = uw_slice(&a.o, t.p, t.n, c0, c1, &b0, &b1);
    r = rc ? JS_EXCEPTION : uwj_str(ctx, t.p + b0, b1 - b0);
    uwj_text_free(ctx, &t);
    return r;
}

static int uwj_cat(JSContext* ctx, JSValue* out, const uint8_t* const* parts, const size_t* lens, int n)
{
    size_t total = 0, o = 0;
    uint8_t* buf;
    int i;
    for (i = 0; i < n; i++)
        total += lens[i];
    buf = js_malloc(ctx, total ? total : 1);
    if (!buf)
        return -1;
    for (i = 0; i < n; i++) {
        if (lens[i])
            memcpy(buf + o, parts[i], lens[i]);
        o += lens[i];
    }
    *out = uwj_str(ctx, buf, total);
    js_free(ctx, buf);
    return JS_IsException(*out) ? -1 : 0;
}

typedef struct {
    const uwj_args* a;
    const uwj_text *t, *e;
    uint8_t* buf;
    uint64_t tw, cols;
    size_t h0, h1, t0, t1;
} uwj_trunc;

static int uwj_trunc_fits(uwj_trunc* c, uint64_t left, uint64_t right)
{
    uint64_t w;
    size_t head, tail;
    c->h0 = c->h1 = c->t0 = c->t1 = 0;
    if (left && uw_slice(&c->a->o, c->t->p, c->t->n, 0, left, &c->h0, &c->h1))
        return -1;
    if (right && uw_slice(&c->a->o, c->t->p, c->t->n, c->tw - right, c->tw, &c->t0, &c->t1))
        return -1;
    head = c->h1 - c->h0;
    tail = c->t1 - c->t0;
    memcpy(c->buf, c->t->p + c->h0, head);
    memcpy(c->buf + head, c->e->p, c->e->n);
    memcpy(c->buf + head + c->e->n, c->t->p + c->t0, tail);
    if (uw_width(&c->a->o, c->buf, head + c->e->n + tail, &w))
        return -1;
    return w <= c->cols;
}

static int uwj_trunc_fit(uwj_trunc* c, uint64_t left, uint64_t right)
{
    uint64_t lo = 0, hi, mid;
    int fits = uwj_trunc_fits(c, left, right), in_tail = 0;
    if (fits)
        return fits < 0 ? -1 : 0;
    if (right) {
        in_tail = uwj_trunc_fits(c, left, 0);
        if (in_tail < 0)
            return -1;
    }
    hi = (in_tail ? right : left);
    hi = hi ? hi - 1 : 0;
    while (lo < hi) {
        mid = lo + (hi - lo + 1) / 2;
        fits = in_tail ? uwj_trunc_fits(c, left, mid) : uwj_trunc_fits(c, mid, 0);
        if (fits < 0)
            return -1;
        if (fits)
            lo = mid;
        else
            hi = mid - 1;
    }
    fits = in_tail ? uwj_trunc_fits(c, left, lo) : uwj_trunc_fits(c, lo, 0);
    return fits < 0 ? -1 : 0;
}

static JSValue uwj_truncate_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uwj_args a;
    uwj_text t, e;
    uint64_t cols, tw, ew, keep, left, right;
    size_t e0, e1;
    uwj_trunc c = { 0 };
    JSValue r = JS_EXCEPTION;
    const uint8_t* parts[3];
    size_t lens[3];
    (void)this_val;
    if (argc < 2 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:unicode: truncate(text, columns) needs a string and columns");
    uwj_args_init(ctx, &a);
    if (uwj_columns(ctx, argv[1], "columns", UWJ_MAX_COLUMNS, 0, &cols))
        return JS_EXCEPTION;
    if (uwj_parse_opts(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, UWJ_A_AMBIGUOUS | UWJ_A_TAB | UWJ_A_POSITION | UWJ_A_ELLIPSIS, &a))
        goto out_args;
    if (uwj_text_get(ctx, argv[0], 0, &t))
        goto out_args;
    if (JS_IsUndefined(a.ellipsis)) {
        a.ellipsis = JS_NewStringLenWtf8(ctx, "\xE2\x80\xA6", 3);
        if (JS_IsException(a.ellipsis)) {
            a.ellipsis = JS_UNDEFINED;
            goto out_text;
        }
    }
    if (uwj_text_get(ctx, a.ellipsis, 0, &e))
        goto out_text;
    a.o.poll = uwj_poll;
    a.o.ud = ctx;
    if (uw_width(&a.o, t.p, t.n, &tw))
        goto out_both;
    if (tw <= cols) {
        r = JS_DupValue(ctx, argv[0]);
        goto out_both;
    }
    if (uw_width(&a.o, e.p, e.n, &ew))
        goto out_both;
    if (ew > cols) {
        if (uw_slice(&a.o, e.p, e.n, 0, cols, &e0, &e1))
            goto out_both;
        r = uwj_str(ctx, e.p + e0, e1 - e0);
        goto out_both;
    }
    keep = cols - ew;
    left = a.position == 0 ? keep : a.position == 1 ? 0 : (keep + 1) / 2;
    right = a.position == 0 ? 0 : a.position == 1 ? keep : keep / 2;
    c.a = &a;
    c.t = &t;
    c.e = &e;
    c.tw = tw;
    c.cols = cols;
    c.buf = js_malloc(ctx, dyn_sat_add(dyn_sat_add(t.n, e.n), 1));
    if (!c.buf || uwj_trunc_fit(&c, left, right))
        goto out_both;
    parts[0] = t.p + c.h0;
    lens[0] = c.h1 - c.h0;
    parts[1] = e.p;
    lens[1] = e.n;
    parts[2] = t.p + c.t0;
    lens[2] = c.t1 - c.t0;
    if (uwj_cat(ctx, &r, parts, lens, 3))
        r = JS_EXCEPTION;
out_both:
    js_free(ctx, c.buf);
    uwj_text_free(ctx, &e);
out_text:
    uwj_text_free(ctx, &t);
out_args:
    uwj_args_free(ctx, &a);
    return r;
}

static int uwj_fill_joins(JSContext* ctx, const uw_opts* o, const uwj_text* f)
{
    uint64_t w = 0;
    uint8_t* two;
    if (f->n < 2)
        return 0;
    two = js_malloc(ctx, dyn_sat_mul(f->n, 2));
    if (!two)
        return -1;
    memcpy(two, f->p, f->n);
    memcpy(two + f->n, f->p, f->n);
    if (uw_width(o, two, f->n * 2, &w)) {
        js_free(ctx, two);
        return -1;
    }
    js_free(ctx, two);
    return w != 2;
}

static size_t uwj_pad_build(uint8_t* buf, const uwj_text* t, size_t tn, const uwj_text* f, uint64_t lft, uint64_t rgt)
{
    size_t o = 0;
    uint64_t i;
    for (i = 0; i < lft; i++) {
        memcpy(buf + o, f->p, f->n);
        o += f->n;
    }
    memcpy(buf + o, t->p, tn);
    o += tn;
    for (i = 0; i < rgt; i++) {
        memcpy(buf + o, f->p, f->n);
        o += f->n;
    }
    return o;
}

static JSValue uwj_pad_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uwj_args a;
    uwj_text t, f;
    uint64_t cols, tw, k, lft, rgt, w1, wh, wide, most;
    uint32_t fw, hw;
    size_t fe, he, len;
    uint8_t* buf;
    int joins, pass, tabbed;
    JSValue r = JS_EXCEPTION;
    (void)this_val;
    if (argc < 2 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:unicode: pad(text, columns) needs a string and columns");
    uwj_args_init(ctx, &a);
    if (uwj_columns(ctx, argv[1], "columns", UWJ_MAX_COLUMNS, 0, &cols))
        return JS_EXCEPTION;
    if (uwj_parse_opts(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, UWJ_A_AMBIGUOUS | UWJ_A_TAB | UWJ_A_ALIGN | UWJ_A_FILL, &a))
        goto out_args;
    if (uwj_text_get(ctx, argv[0], 0, &t))
        goto out_args;
    if (JS_IsUndefined(a.fill)) {
        a.fill = JS_NewStringLenWtf8(ctx, " ", 1);
        if (JS_IsException(a.fill)) {
            a.fill = JS_UNDEFINED;
            goto out_text;
        }
    }
    if (uwj_text_get(ctx, a.fill, 0, &f))
        goto out_text;
    a.o.poll = uwj_poll;
    a.o.ud = ctx;
    if (!f.n)
        goto bad_fill;
    fe = uw_next(&a.o, f.p, f.n, 0, &fw);
    if (!fe)
        goto out_both;
    if (fe != f.n || fw != 1)
        goto bad_fill;
    joins = uwj_fill_joins(ctx, &a.o, &f);
    if (joins < 0)
        goto out_both;
    if (joins)
        goto bad_fill;
    if (uw_width(&a.o, t.p, t.n, &tw))
        goto out_both;
    if (tw >= cols) {
        r = JS_DupValue(ctx, argv[0]);
        goto out_both;
    }
    k = cols - tw;
    lft = a.align == 0 ? 0 : a.align == 1 ? k : k / 2;
    rgt = k - lft;
    tabbed = t.n && memchr(t.p, '\t', t.n);
    most = tabbed ? k * 2 + 4 : k + 4;
    buf = js_malloc(ctx, dyn_sat_mla((size_t)most, f.n, t.n));
    if (!buf)
        goto out_both;
    if (lft && t.n && t.p[0] != '\t') {
        he = uw_next(&a.o, t.p, t.n, 0, &hw);
        if (!he)
            goto out_buf;
        len = uwj_pad_build(buf, &t, he, &f, 1, 0);
        if (uw_width(&a.o, t.p, he, &wh) || uw_width(&a.o, buf, len, &w1))
            goto out_buf;
        if (1 + wh >= w1)
            lft += 1 + wh - w1;
        else
            lft--;
    }
    if (tabbed && lft) {
        uint64_t lo = 0, hi = lft, mid = lft;
        rgt = 0;
        while (lo < hi) {
            len = uwj_pad_build(buf, &t, t.n, &f, mid, 0);
            if (uw_width(&a.o, buf, len, &wide))
                goto out_buf;
            if (wide <= cols)
                lo = mid;
            else
                hi = mid - 1;
            mid = lo + (hi - lo + 1) / 2;
        }
        lft = lo;
    }
    for (pass = 0; pass < 2; pass++) {
        len = uwj_pad_build(buf, &t, t.n, &f, lft, rgt);
        if (uw_width(&a.o, buf, len, &wide))
            goto out_buf;
        if (wide >= cols)
            break;
        rgt += cols - wide;
        if (rgt > most - lft)
            rgt = most - lft;
    }
    len = uwj_pad_build(buf, &t, t.n, &f, lft, rgt);
    r = uwj_str(ctx, buf, len);
out_buf:
    js_free(ctx, buf);
    goto out_both;
bad_fill:
    JS_ThrowRangeError(ctx, "dyna:unicode: fill must be one grapheme of width 1");
out_both:
    uwj_text_free(ctx, &f);
out_text:
    uwj_text_free(ctx, &t);
out_args:
    uwj_args_free(ctx, &a);
    return r;
}

typedef struct {
    JSContext* ctx;
    JSValue arr;
    const uint8_t* base;
    uint32_t n;
    int failed;
} uwj_lines;

static int uwj_emit(void* ud, size_t off, size_t len)
{
    uwj_lines* l = ud;
    JSValue s;
    if (l->n >= UWJ_MAX_ITEMS) {
        JS_ThrowRangeError(l->ctx, "dyna:unicode: wrap(text) has more than %u lines", UWJ_MAX_ITEMS);
        l->failed = 1;
        return 1;
    }
    s = uwj_str(l->ctx, l->base + off, len);
    if (JS_IsException(s) || JS_DefinePropertyValueUint32(l->ctx, l->arr, l->n++, s, JS_PROP_C_W_E) < 0) {
        l->failed = 1;
        return 1;
    }
    return 0;
}

static JSValue uwj_wrap_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uwj_args a;
    uwj_text t;
    uwj_lines l;
    uint64_t cols;
    int rc;
    (void)this_val;
    if (argc < 2 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:unicode: wrap(text, columns) needs a string and columns");
    uwj_args_init(ctx, &a);
    if (uwj_columns(ctx, argv[1], "columns", UWJ_MAX_COLUMNS, 0, &cols))
        return JS_EXCEPTION;
    if (cols < 1) {
        JS_ThrowRangeError(ctx, "dyna:unicode: columns must be an integer from 1 to %.0f", UWJ_MAX_COLUMNS);
        return JS_EXCEPTION;
    }
    if (uwj_parse_opts(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, UWJ_A_AMBIGUOUS | UWJ_A_TAB | UWJ_A_HARD | UWJ_A_TRIM, &a))
        return JS_EXCEPTION;
    if (uwj_text_get(ctx, argv[0], 0, &t))
        return JS_EXCEPTION;
    l.ctx = ctx;
    l.arr = JS_NewArray(ctx);
    l.base = t.p;
    l.n = 0;
    l.failed = 0;
    if (JS_IsException(l.arr)) {
        uwj_text_free(ctx, &t);
        return JS_EXCEPTION;
    }
    a.o.poll = uwj_poll;
    a.o.ud = ctx;
    rc = uw_wrap(&a.o, t.p, t.n, cols, (a.hard ? UW_WRAP_HARD : 0u) | (a.trim ? UW_WRAP_TRIM : 0u), uwj_emit, &l);
    uwj_text_free(ctx, &t);
    if (rc) {
        JS_FreeValue(ctx, l.arr);
        return JS_EXCEPTION;
    }
    return l.arr;
}

static const JSCFunctionListEntry uwj_funcs[] = {
    JS_PROP_STRING_DEF("unicodeVersion", UW_UNICODE_VERSION, JS_PROP_ENUMERABLE),
    JS_CFUNC_DEF("width", 2, uwj_width_fn),
    JS_CFUNC_DEF("charWidth", 2, uwj_char_width_fn),
    JS_CFUNC_DEF("countGraphemes", 1, uwj_count_fn),
    JS_CFUNC_DEF("graphemes", 1, uwj_graphemes_fn),
    JS_CFUNC_DEF("slice", 4, uwj_slice_fn),
    JS_CFUNC_DEF("truncate", 3, uwj_truncate_fn),
    JS_CFUNC_DEF("pad", 3, uwj_pad_fn),
    JS_CFUNC_DEF("wrap", 3, uwj_wrap_fn),
};

DYN_MUST_USE static int uwj_init_module(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, uwj_funcs, countof(uwj_funcs));
}

int js_nat_init_unicode(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:unicode", uwj_init_module);
    if (!m)
        return -1;
    return JS_AddModuleExportList(ctx, m, uwj_funcs, countof(uwj_funcs));
}

#endif
