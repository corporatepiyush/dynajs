#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

#include <stdio.h>
#include <unistd.h>

#include "core/dyn-prompt.h"
#include "core/dyn-sb.h"
#include "core/dyn-unicode-width.h"

static JSClassID tm_surface_class_id, tm_tv_class_id, tm_lv_class_id, tm_tb_class_id;

static void* tui_alloc(void* ptr, size_t n)
{
    if (!n) {
        dyn_nat_free(ptr);
        return NULL;
    }
    return dyn_nat_realloc(ptr, n);
}

static int tui_poll(void* ud)
{
    return JS_CheckInterrupt((JSContext*)ud) != 0;
}

static int tui_rect_arg(JSContext* ctx, JSValueConst v, const char* fn, cg_rect_t* r)
{
    static const char* const keys[] = { "x", "y", "width", "height" };
    JSValue p[4];
    int k, rc = 0, out[4];
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: rect must be { x, y, width, height }", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, 4))
        return -1;
    for (k = 0; k < 4; k++) {
        if (tm_prop(ctx, v, keys[k], &p[k])) {
            while (k--)
                JS_FreeValue(ctx, p[k]);
            return -1;
        }
    }
    for (k = 0; k < 4 && !rc; k++)
        rc = tm_int(ctx, p[k], fn, keys[k], k < 2 ? -CG_POS_MAX : 0, CG_POS_MAX, &out[k]);
    for (k = 0; k < 4; k++)
        JS_FreeValue(ctx, p[k]);
    if (rc)
        return -1;
    r->x = out[0];
    r->y = out[1];
    r->w = out[2];
    r->h = out[3];
    return 0;
}

static int tui_cell_text(JSContext* ctx, JSValueConst v, const char* fn, char numbuf[64], const char** out_s, size_t* out_n, int* need_free)
{
    *need_free = 0;
    if (JS_IsString(v)) {
        if (tm_text(ctx, v, fn, "value", out_s, out_n))
            return -1;
        *need_free = 1;
        return 0;
    }
    if (JS_IsNumber(v)) {
        double d;
        int n;
        if (JS_ToFloat64(ctx, &d, v))
            return -1;
        if (!isfinite(d)) {
            JS_ThrowRangeError(ctx, "dyna:term %s: value must be a finite number", fn);
            return -1;
        }
        if (d == 0.0)
            d = 0.0;
        n = snprintf(numbuf, 64, "%.15g", d);
        *out_s = numbuf;
        *out_n = n > 0 ? (size_t)n : 0;
        return 0;
    }
    JS_ThrowTypeError(ctx, "dyna:term %s: value must be a string or number", fn);
    return -1;
}

static int tui_display_width(const uint8_t* s, size_t n)
{
    size_t i = 0;
    int w = 0;
    while (i < n) {
        if (s[i] < 0x80) {
            if (s[i] >= 0x20 && s[i] != 0x7f)
                w++;
            i++;
        } else {
            size_t adv = 1;
            uint32_t cp = uw_decode(s + i, n - i, &adv);
            w += (int)uw_cp_width(cp, 1);
            i += adv ? adv : 1;
        }
    }
    return w;
}

static int tui_put(cg_grid_t* g, int x, int y, const uint8_t* s, size_t n, const ansi_style_t* st, const cg_rect_t* clip)
{
    int nx = 0;
    return cg_put(g, x, y, s, n, st, 0, clip, &nx);
}

static int tui_draw_progress(cg_grid_t* g, cg_rect_t r, double frac, const ansi_style_t* st)
{
    static const uint8_t FULL[] = { 0xE2, 0x96, 0x88 };
    static const uint8_t EMPTY[] = { 0xE2, 0x96, 0x91 };
    int filled, rc;
    if (r.w <= 0 || r.h <= 0)
        return 0;
    if (!(frac >= 0.0))
        frac = 0.0;
    if (frac > 1.0)
        frac = 1.0;
    filled = (int)floor(frac * (double)r.w + 0.5);
    if (filled > r.w)
        filled = r.w;
    if (filled > 0) {
        cg_rect_t f = { r.x, r.y, filled, 1 };
        rc = cg_fill(g, f, FULL, sizeof FULL, st, 0);
        if (rc)
            return rc;
    }
    if (filled < r.w) {
        cg_rect_t e = { r.x + filled, r.y, r.w - filled, 1 };
        ansi_style_t dim = *st;
        dim.attrs |= ANSI_DIM;
        rc = cg_fill(g, e, EMPTY, sizeof EMPTY, &dim, 0);
        if (rc)
            return rc;
    }
    return 0;
}

typedef struct {
    char* key;
    size_t key_len;
    ansi_style_t st;
} tm_tv_sby_t;

typedef struct {
    char* key;
    size_t key_len;
    char* title;
    size_t title_len;
    ly_size_t width;
    ansi_style_t style;
    tm_tv_sby_t* sby;
    size_t nsby;
    uint8_t align, progress, has_style;
} tm_tv_col_t;

// TableView state; owns column definitions and styleBy arrays freed in finalizer.
typedef struct {
    tm_tv_col_t* cols;
    size_t ncols;
    ansi_style_t head_st, sel_st;
    int has_head_st, has_sel_st, has_titles;
    int offset, selected, last_rows;
} tm_tv_t;

static void tm_tv_free(tm_tv_t* tv)
{
    size_t i, j;
    if (!tv)
        return;
    for (i = 0; i < tv->ncols; i++) {
        dyn_nat_free(tv->cols[i].key);
        dyn_nat_free(tv->cols[i].title);
        for (j = 0; j < tv->cols[i].nsby; j++)
            dyn_nat_free(tv->cols[i].sby[j].key);
        dyn_nat_free(tv->cols[i].sby);
    }
    dyn_nat_free(tv->cols);
    dyn_nat_free(tv);
}

static void tm_tv_fin(JSRuntime* rt, JSValue val)
{
    tm_tv_t* tv = (tm_tv_t*)JS_GetOpaque(val, tm_tv_class_id);
    (void)rt;
    tm_tv_free(tv);
}

static const JSClassDef tm_tv_class = { "TableView", .finalizer = tm_tv_fin };

static int tv_parse_sby(JSContext* ctx, JSValueConst obj, tm_tv_col_t* col)
{
    JSPropertyEnum* tab = NULL;
    uint32_t len = 0, i;
    if (!JS_IsObject(obj) || JS_IsFunction(ctx, obj)) {
        JS_ThrowTypeError(ctx, "dyna:term TableView: styleBy must be an object");
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    if (len > 4096) {
        JS_FreePropertyEnum(ctx, tab, len);
        JS_ThrowRangeError(ctx, "dyna:term TableView: styleBy has more than 4096 entries");
        return -1;
    }
    if (len > 0) {
        col->sby = (tm_tv_sby_t*)dyn_nat_calloc(len, sizeof *col->sby);
        if (!col->sby) {
            JS_FreePropertyEnum(ctx, tab, len);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    for (i = 0; i < len; i++) {
        const char* ks;
        size_t kn = 0;
        JSValue v = JS_GetProperty(ctx, obj, tab[i].atom);
        if (JS_IsException(v)) {
            JS_FreePropertyEnum(ctx, tab, len);
            return -1;
        }
        if (tm_paint_arg(ctx, v, "TableView.styleBy", &col->sby[col->nsby].st)) {
            JS_FreeValue(ctx, v);
            JS_FreePropertyEnum(ctx, tab, len);
            return -1;
        }
        JS_FreeValue(ctx, v);
        ks = JS_AtomToCStringLen(ctx, &kn, tab[i].atom);
        if (!ks) {
            JS_FreePropertyEnum(ctx, tab, len);
            return -1;
        }
        col->sby[col->nsby].key = (char*)dyn_nat_malloc(kn + 1);
        if (!col->sby[col->nsby].key) {
            JS_FreeCString(ctx, ks);
            JS_FreePropertyEnum(ctx, tab, len);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(col->sby[col->nsby].key, ks, kn);
        col->sby[col->nsby].key[kn] = '\0';
        col->sby[col->nsby].key_len = kn;
        col->nsby++;
        JS_FreeCString(ctx, ks);
    }
    JS_FreePropertyEnum(ctx, tab, len);
    return 0;
}

static JSValue tv_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "columns", "head", "selected" };
    static const char* const ckeys[] = { "key", "title", "width", "align", "style", "styleBy", "progress" };
    JSValue p[3] = { JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED };
    JSValue lenv = JS_UNDEFINED, obj = JS_EXCEPTION;
    tm_tv_t* tv = NULL;
    int isarr, nc = 0, i, k;
    if (argc < 1 || !JS_IsObject(argv[0]) || JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:term TableView: spec object is required");
    if (dyn_opts_strict(ctx, argv[0], keys, 3))
        return JS_EXCEPTION;
    for (k = 0; k < 3; k++) {
        if (tm_prop(ctx, argv[0], keys[k], &p[k]))
            goto fail;
    }
    isarr = JS_IsArray(ctx, p[0]);
    if (isarr < 0)
        goto fail;
    if (!isarr) {
        JS_ThrowTypeError(ctx, "dyna:term TableView: columns must be an array");
        goto fail;
    }
    if (tm_prop(ctx, p[0], "length", &lenv))
        goto fail;
    if (tm_int(ctx, lenv, "TableView", "columns.length", 1, 256, &nc))
        goto fail;
    tv = (tm_tv_t*)dyn_nat_calloc(1, sizeof *tv);
    if (!tv) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    tv->cols = (tm_tv_col_t*)dyn_nat_calloc((size_t)nc, sizeof *tv->cols);
    if (!tv->cols) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    tv->ncols = (size_t)nc;
    if (!JS_IsUndefined(p[1]) && !JS_IsNull(p[1])) {
        if (tm_paint_arg(ctx, p[1], "TableView.head", &tv->head_st))
            goto fail;
        tv->has_head_st = 1;
    }
    if (!JS_IsUndefined(p[2]) && !JS_IsNull(p[2])) {
        if (tm_paint_arg(ctx, p[2], "TableView.selected", &tv->sel_st))
            goto fail;
        tv->has_sel_st = 1;
    }
    for (i = 0; i < nc; i++) {
        JSValue c = JS_GetPropertyUint32(ctx, p[0], (uint32_t)i);
        JSValue cp[7];
        int rc = 0;
        tm_tv_col_t* col = &tv->cols[i];
        col->width.kind = LY_FILL;
        col->width.a = 1;
        col->width.max = LY_NO_MAX;
        if (JS_IsException(c))
            goto fail;
        if (!JS_IsObject(c) || JS_IsFunction(ctx, c) || dyn_opts_strict(ctx, c, ckeys, 7)) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:term TableView: column spec must be an object");
            JS_FreeValue(ctx, c);
            goto fail;
        }
        for (k = 0; k < 7; k++) {
            if (tm_prop(ctx, c, ckeys[k], &cp[k])) {
                while (k--)
                    JS_FreeValue(ctx, cp[k]);
                JS_FreeValue(ctx, c);
                goto fail;
            }
        }
        JS_FreeValue(ctx, c);
        if (!JS_IsUndefined(cp[0])) {
            const char* s;
            size_t sn;
            rc = tm_text(ctx, cp[0], "TableView", "column.key", &s, &sn);
            if (!rc) {
                col->key = (char*)dyn_nat_malloc(sn + 1);
                if (!col->key) {
                    JS_ThrowOutOfMemory(ctx);
                    rc = -1;
                } else {
                    memcpy(col->key, s, sn);
                    col->key[sn] = '\0';
                    col->key_len = sn;
                }
                JS_FreeCString(ctx, s);
            }
        }
        if (!rc && !JS_IsUndefined(cp[1])) {
            const char* s;
            size_t sn;
            rc = tm_text(ctx, cp[1], "TableView", "column.title", &s, &sn);
            if (!rc) {
                col->title = (char*)dyn_nat_malloc(sn + 1);
                if (!col->title) {
                    JS_ThrowOutOfMemory(ctx);
                    rc = -1;
                } else {
                    memcpy(col->title, s, sn);
                    col->title[sn] = '\0';
                    col->title_len = sn;
                    tv->has_titles = 1;
                }
                JS_FreeCString(ctx, s);
            }
        }
        if (!rc && !JS_IsUndefined(cp[2]))
            rc = tm_layout_size_arg(ctx, cp[2], "TableView", "column.width", &col->width);
        if (!rc && !JS_IsUndefined(cp[3])) {
            const char* s;
            size_t sn;
            rc = tm_text(ctx, cp[3], "TableView", "column.align", &s, &sn);
            if (!rc) {
                if (sn == 4 && !memcmp(s, "left", 4))
                    col->align = 0;
                else if (sn == 5 && !memcmp(s, "right", 5))
                    col->align = 1;
                else {
                    JS_ThrowTypeError(ctx, "dyna:term TableView: column.align must be \"left\" or \"right\"");
                    rc = -1;
                }
                JS_FreeCString(ctx, s);
            }
        }
        if (!rc && !JS_IsUndefined(cp[4]) && !JS_IsNull(cp[4])) {
            rc = tm_paint_arg(ctx, cp[4], "TableView.column.style", &col->style);
            col->has_style = !rc;
        }
        if (!rc && !JS_IsUndefined(cp[5]) && !JS_IsNull(cp[5]))
            rc = tv_parse_sby(ctx, cp[5], col);
        if (!rc && !JS_IsUndefined(cp[6])) {
            int b = 0;
            rc = tm_bool(ctx, cp[6], "TableView", "column.progress", &b);
            col->progress = (uint8_t)(b != 0);
        }
        for (k = 0; k < 7; k++)
            JS_FreeValue(ctx, cp[k]);
        if (rc)
            goto fail;
    }
    if (JS_IsUndefined(new_target)) {
        obj = JS_NewObjectClass(ctx, (int)tm_tv_class_id);
    } else {
        JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
        if (JS_IsException(proto))
            goto fail;
        obj = JS_NewObjectProtoClass(ctx, proto, tm_tv_class_id);
        JS_FreeValue(ctx, proto);
    }
    if (JS_IsException(obj))
        goto fail;
    JS_SetOpaque(obj, tv);
    tv = NULL;
fail:
    JS_FreeValue(ctx, lenv);
    for (k = 0; k < 3; k++)
        JS_FreeValue(ctx, p[k]);
    tm_tv_free(tv);
    return obj;
}

static JSValue tv_get_prop(JSContext* ctx, JSValueConst this_val, int magic)
{
    tm_tv_t* tv = (tm_tv_t*)JS_GetOpaque2(ctx, this_val, tm_tv_class_id);
    if (!tv)
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, magic ? tv->selected : tv->offset);
}

static JSValue tv_set_prop(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic)
{
    tm_tv_t* tv = (tm_tv_t*)JS_GetOpaque2(ctx, this_val, tm_tv_class_id);
    int v;
    if (!tv)
        return JS_EXCEPTION;
    if (tm_int(ctx, val, "TableView", magic ? "selected" : "offset", magic ? -1 : 0, CG_POS_MAX, &v))
        return JS_EXCEPTION;
    if (magic)
        tv->selected = v;
    else
        tv->offset = v;
    return JS_UNDEFINED;
}

static JSValue tv_move(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_tv_t* tv = (tm_tv_t*)JS_GetOpaque2(ctx, this_val, tm_tv_class_id);
    int delta, count, next;
    if (!tv)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term TableView.move: delta and count are required");
    if (tm_int(ctx, argv[0], "TableView.move", "delta", -CG_POS_MAX, CG_POS_MAX, &delta) || tm_int(ctx, argv[1], "TableView.move", "count", 0, CG_POS_MAX, &count))
        return JS_EXCEPTION;
    if (count == 0) {
        tv->selected = -1;
        tv->offset = 0;
        return JS_UNDEFINED;
    }
    next = tv->selected < 0 ? 0 : tv->selected + delta;
    if (next < 0)
        next = 0;
    if (next >= count)
        next = count - 1;
    tv->selected = next;
    if (tv->selected < tv->offset)
        tv->offset = tv->selected;
    else if (tv->last_rows > 0 && tv->selected >= tv->offset + tv->last_rows)
        tv->offset = tv->selected - tv->last_rows + 1;
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry tm_tv_proto[] = {
    JS_CFUNC_DEF("move", 2, tv_move),
    JS_CGETSET_MAGIC_DEF("offset", tv_get_prop, tv_set_prop, 0),
    JS_CGETSET_MAGIC_DEF("selected", tv_get_prop, tv_set_prop, 1),
};

typedef struct {
    uint32_t idx, key, pos_off;
    uint16_t npos;
} tm_lv_match_t;

// ListView state; owns filtered match index and position arrays freed in finalizer.
typedef struct {
    ansi_style_t sel_st, match_st;
    int has_sel_st, has_match_st, multiple;
    int offset, selected, last_rows, last_count;
    int has_filter;
    int borrow;
    tm_lv_match_t* matches;
    size_t nmatches, cap_matches;
    uint32_t* pos;
    size_t npos, cap_pos;
} tm_lv_t;

static void tm_lv_fin(JSRuntime* rt, JSValue val)
{
    tm_lv_t* lv = (tm_lv_t*)JS_GetOpaque(val, tm_lv_class_id);
    (void)rt;
    if (!lv)
        return;
    dyn_nat_free(lv->matches);
    dyn_nat_free(lv->pos);
    dyn_nat_free(lv);
}

static const JSClassDef tm_lv_class = { "ListView", .finalizer = tm_lv_fin };

static int lv_match_cmp(const void* a, const void* b)
{
    const tm_lv_match_t* x = (const tm_lv_match_t*)a;
    const tm_lv_match_t* y = (const tm_lv_match_t*)b;
    if (x->key != y->key)
        return x->key < y->key ? -1 : 1;
    return x->idx < y->idx ? -1 : (x->idx > y->idx ? 1 : 0);
}

static JSValue lv_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "selected", "match", "multiple" };
    JSValue p[3] = { JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED };
    JSValue obj = JS_EXCEPTION;
    tm_lv_t* lv = NULL;
    int k, mult = 0;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (dyn_opts_bag(ctx, argc, argv, 0, keys, 3, "dyna:term ListView"))
            return JS_EXCEPTION;
        for (k = 0; k < 3; k++)
            if (tm_prop(ctx, argv[0], keys[k], &p[k]))
                goto fail;
    }
    lv = (tm_lv_t*)dyn_nat_calloc(1, sizeof *lv);
    if (!lv) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    if (!JS_IsUndefined(p[0]) && !JS_IsNull(p[0])) {
        if (tm_paint_arg(ctx, p[0], "ListView.selected", &lv->sel_st))
            goto fail;
        lv->has_sel_st = 1;
    }
    if (!JS_IsUndefined(p[1]) && !JS_IsNull(p[1])) {
        if (tm_paint_arg(ctx, p[1], "ListView.match", &lv->match_st))
            goto fail;
        lv->has_match_st = 1;
    }
    if (!JS_IsUndefined(p[2])) {
        if (tm_bool(ctx, p[2], "ListView", "multiple", &mult))
            goto fail;
        lv->multiple = mult != 0;
    }
    if (JS_IsUndefined(new_target)) {
        obj = JS_NewObjectClass(ctx, (int)tm_lv_class_id);
    } else {
        JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
        if (JS_IsException(proto))
            goto fail;
        obj = JS_NewObjectProtoClass(ctx, proto, tm_lv_class_id);
        JS_FreeValue(ctx, proto);
    }
    if (JS_IsException(obj))
        goto fail;
    JS_SetOpaque(obj, lv);
    lv = NULL;
fail:
    for (k = 0; k < 3; k++)
        JS_FreeValue(ctx, p[k]);
    dyn_nat_free(lv);
    return obj;
}

static JSValue lv_get_prop(JSContext* ctx, JSValueConst this_val, int magic)
{
    tm_lv_t* lv = (tm_lv_t*)JS_GetOpaque2(ctx, this_val, tm_lv_class_id);
    if (!lv)
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, magic ? lv->selected : lv->offset);
}

static tm_lv_t* lv_get_mut(JSContext* ctx, JSValueConst v, const char* fn)
{
    tm_lv_t* lv = (tm_lv_t*)JS_GetOpaque2(ctx, v, tm_lv_class_id);
    if (!lv)
        return NULL;
    if (lv->borrow > 0) {
        JS_ThrowTypeError(ctx, "dyna:term %s: list view is borrowed during re-entrant access", fn);
        return NULL;
    }
    return lv;
}

static JSValue lv_set_prop(JSContext* ctx, JSValueConst this_val, JSValueConst val, int magic)
{
    tm_lv_t* lv = lv_get_mut(ctx, this_val, magic ? "ListView.selected" : "ListView.offset");
    int v;
    if (!lv)
        return JS_EXCEPTION;
    if (tm_int(ctx, val, "ListView", magic ? "selected" : "offset", magic ? -1 : 0, CG_POS_MAX, &v))
        return JS_EXCEPTION;
    if (magic)
        lv->selected = v;
    else
        lv->offset = v;
    return JS_UNDEFINED;
}

static JSValue lv_filter(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_lv_t* lv = lv_get_mut(ctx, this_val, "ListView.filter");
    const char* qs = NULL;
    size_t qn = 0;
    JSValue lenv = JS_UNDEFINED, ret = JS_EXCEPTION;
    int count = 0;
    pr_fz_t* fz = NULL;
    tm_lv_match_t* tmp_m = NULL;
    size_t tmp_nm = 0, tmp_cm = 0;
    uint32_t* tmp_p = NULL;
    size_t tmp_np = 0, tmp_cp = 0;
    if (!lv)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term ListView.filter: items and query are required");
    if (!JS_IsObject(argv[0]) || JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:term ListView.filter: items must be array-like");
    lv->borrow++;
    if (tm_text(ctx, argv[1], "ListView.filter", "query", &qs, &qn))
        goto done;
    if (tm_prop(ctx, argv[0], "length", &lenv))
        goto done;
    if (tm_int(ctx, lenv, "ListView.filter", "items.length", 0, (int)PR_LIST_MAX_ITEMS, &count))
        goto done;
    if (qn == 0) {
        lv->last_count = count;
        lv->has_filter = 0;
        lv->nmatches = 0;
        lv->npos = 0;
        lv->offset = 0;
        lv->selected = count > 0 ? 0 : -1;
        ret = JS_NewInt32(ctx, count);
        goto done;
    }
    {
        pr_cfg_t cfg = { tui_alloc, tui_poll, ctx };
        int rc = pr_fz_new(&fz, &cfg, (const uint8_t*)qs, qn);
        uint32_t pos_tmp[PR_FZ_QMAX];
        size_t i;
        if (rc == PR_E_BIG) {
            JS_ThrowRangeError(ctx, "dyna:term ListView.filter: query exceeds %d code points", PR_FZ_QMAX);
            goto done;
        }
        if (rc) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        for (i = 0; i < (size_t)count; i++) {
            JSValue item;
            const char* is = NULL;
            size_t in = 0, np = 0;
            int32_t sc = 0;
            uint32_t ncp = 0;
            int hit;
            if ((i & 1023u) == 0 && JS_CheckInterrupt(ctx))
                goto done;
            item = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
            if (JS_IsException(item))
                goto done;
            if (tm_text(ctx, item, "ListView.filter", "item", &is, &in)) {
                JS_FreeValue(ctx, item);
                goto done;
            }
            JS_FreeValue(ctx, item);
            hit = pr_fz_match(fz, (const uint8_t*)is, in, &sc, pos_tmp, PR_FZ_QMAX, &np);
            if (hit > 0) {
                size_t j = 0;
                while (j < in) {
                    if ((uint8_t)is[j] < 0x80)
                        j++;
                    else {
                        size_t adv = 1;
                        (void)uw_decode((const uint8_t*)is + j, in - j, &adv);
                        j += adv ? adv : 1;
                    }
                    ncp++;
                }
            }
            JS_FreeCString(ctx, is);
            if (hit < 0) {
                JS_ThrowOutOfMemory(ctx);
                goto done;
            }
            if (hit > 0) {
                if (tmp_nm == tmp_cm) {
                    size_t nc = tmp_cm ? tmp_cm * 2 : 64;
                    tm_lv_match_t* nm = (tm_lv_match_t*)dyn_nat_realloc(tmp_m, nc * sizeof *nm);
                    if (!nm) {
                        JS_ThrowOutOfMemory(ctx);
                        goto done;
                    }
                    tmp_m = nm;
                    tmp_cm = nc;
                }
                if (tmp_np + np > tmp_cp) {
                    size_t nc = tmp_cp ? tmp_cp * 2 : 256;
                    while (nc < tmp_np + np)
                        nc *= 2;
                    uint32_t* nbuf = (uint32_t*)dyn_nat_realloc(tmp_p, nc * sizeof *nbuf);
                    if (!nbuf) {
                        JS_ThrowOutOfMemory(ctx);
                        goto done;
                    }
                    tmp_p = nbuf;
                    tmp_cp = nc;
                }
                tmp_m[tmp_nm].idx = (uint32_t)i;
                tmp_m[tmp_nm].key = pr_fz_key(sc, ncp);
                tmp_m[tmp_nm].pos_off = (uint32_t)tmp_np;
                tmp_m[tmp_nm].npos = (uint16_t)np;
                if (np)
                    memcpy(tmp_p + tmp_np, pos_tmp, np * sizeof(uint32_t));
                tmp_np += np;
                tmp_nm++;
            }
        }
        if (tmp_nm > 1)
            qsort(tmp_m, tmp_nm, sizeof *tmp_m, lv_match_cmp);
        dyn_nat_free(lv->matches);
        dyn_nat_free(lv->pos);
        lv->matches = tmp_m;
        lv->nmatches = tmp_nm;
        lv->cap_matches = tmp_cm;
        lv->pos = tmp_p;
        lv->npos = tmp_np;
        lv->cap_pos = tmp_cp;
        tmp_m = NULL;
        tmp_p = NULL;
        lv->last_count = count;
        lv->has_filter = 1;
        lv->offset = 0;
        lv->selected = lv->nmatches > 0 ? 0 : -1;
        ret = JS_NewInt32(ctx, (int)lv->nmatches);
    }
done:
    if (fz)
        pr_fz_free(fz);
    dyn_nat_free(tmp_m);
    dyn_nat_free(tmp_p);
    JS_FreeValue(ctx, lenv);
    JS_FreeCString(ctx, qs);
    lv->borrow--;
    return ret;
}

static JSValue lv_move(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_lv_t* lv = lv_get_mut(ctx, this_val, "ListView.move");
    int delta, count, next;
    if (!lv)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term ListView.move: delta is required");
    if (tm_int(ctx, argv[0], "ListView.move", "delta", -CG_POS_MAX, CG_POS_MAX, &delta))
        return JS_EXCEPTION;
    count = lv->has_filter ? (int)lv->nmatches : lv->last_count;
    if (count <= 0) {
        lv->selected = -1;
        lv->offset = 0;
        return JS_UNDEFINED;
    }
    next = lv->selected < 0 ? 0 : lv->selected + delta;
    if (next < 0)
        next = 0;
    if (next >= count)
        next = count - 1;
    lv->selected = next;
    if (lv->selected < lv->offset)
        lv->offset = lv->selected;
    else if (lv->last_rows > 0 && lv->selected >= lv->offset + lv->last_rows)
        lv->offset = lv->selected - lv->last_rows + 1;
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry tm_lv_proto[] = {
    JS_CFUNC_DEF("filter", 2, lv_filter),
    JS_CFUNC_DEF("move", 1, lv_move),
    JS_CGETSET_MAGIC_DEF("offset", lv_get_prop, lv_set_prop, 0),
    JS_CGETSET_MAGIC_DEF("selected", lv_get_prop, lv_set_prop, 1),
};

typedef struct {
    uint32_t off, len;
    ansi_style_t st;
} tb_span_t;

typedef struct {
    char* text;
    size_t len, cap;
    ansi_style_t style;
    tb_span_t* spans;
    size_t nspans;
    uint8_t has_style, in_fence;
} tb_line_t;

typedef struct {
    size_t line_idx;
    uint32_t off, len;
} tb_vrow_t;

// TextBuffer state; owns ring of logical lines, filter index and wrap cache freed on dispose.
typedef struct {
    tb_line_t* ring;
    size_t head, count, cap;
    size_t max_lines, max_bytes, total_bytes;
    uint8_t wrap_mode, markdown, follow, has_filter, has_hit_st, fence_state, open_line;
    int scroll_offset;
    char* needle;
    size_t needle_len;
    ansi_style_t hit_st;
    size_t* filt;
    size_t nfilt, cap_filt;
    tb_vrow_t* vrows;
    size_t nvrows, cap_vrows;
    int wrap_w, wrap_dirty;
} tm_tb_t;

static tb_line_t* tb_at(tm_tb_t* tb, size_t idx)
{
    return &tb->ring[(tb->head + idx) % tb->cap];
}

static void tb_line_free(tb_line_t* ln)
{
    dyn_nat_free(ln->text);
    dyn_nat_free(ln->spans);
    memset(ln, 0, sizeof *ln);
}

static void tb_dispose(void* native)
{
    tm_tb_t* tb = (tm_tb_t*)native;
    size_t i;
    if (!tb)
        return;
    for (i = 0; i < tb->count; i++)
        tb_line_free(tb_at(tb, i));
    dyn_nat_free(tb->ring);
    dyn_nat_free(tb->needle);
    dyn_nat_free(tb->filt);
    dyn_nat_free(tb->vrows);
    dyn_nat_free(tb);
}

static const JSClassDef tm_tb_class = { "TextBuffer", .finalizer = dyn_res_finalizer };

static tm_tb_t* tb_of(JSContext* ctx, JSValueConst v)
{
    return (tm_tb_t*)dyn_res_native(ctx, v, tm_tb_class_id);
}

static void tb_style_md_line(tb_line_t* ln, uint8_t* fence)
{
    const char* s = ln->text ? ln->text : "";
    size_t n = ln->len;
    dyn_nat_free(ln->spans);
    ln->spans = NULL;
    ln->nspans = 0;
    ln->in_fence = *fence;
    if (n >= 3 && s[0] == '`' && s[1] == '`' && s[2] == '`') {
        tb_span_t* sp = (tb_span_t*)dyn_nat_malloc(sizeof *sp);
        if (sp) {
            memset(sp, 0, sizeof *sp);
            sp->off = 0;
            sp->len = (uint32_t)n;
            sp->st.attrs = ANSI_DIM;
            ln->spans = sp;
            ln->nspans = 1;
        }
        *fence = (uint8_t)(!*fence);
        return;
    }
    if (*fence) {
        tb_span_t* sp = (tb_span_t*)dyn_nat_malloc(sizeof *sp);
        if (sp) {
            memset(sp, 0, sizeof *sp);
            sp->off = 0;
            sp->len = (uint32_t)n;
            sp->st.fg.kind = 1;
            sp->st.fg.a = 6;
            ln->spans = sp;
            ln->nspans = 1;
        }
        return;
    }
    if (n >= 2 && s[0] == '#') {
        size_t h = 0;
        while (h < n && h < 6 && s[h] == '#')
            h++;
        if (h < n && s[h] == ' ') {
            tb_span_t* sp = (tb_span_t*)dyn_nat_malloc(sizeof *sp);
            if (sp) {
                memset(sp, 0, sizeof *sp);
                sp->off = 0;
                sp->len = (uint32_t)n;
                sp->st.attrs = ANSI_BOLD;
                sp->st.fg.kind = 1;
                sp->st.fg.a = (uint8_t)(h == 1 ? 6 : h == 2 ? 4 : 5);
                ln->spans = sp;
                ln->nspans = 1;
            }
            return;
        }
    }
    if (n >= 2 && s[0] == '>' && s[1] == ' ') {
        tb_span_t* sp = (tb_span_t*)dyn_nat_malloc(sizeof *sp);
        if (sp) {
            memset(sp, 0, sizeof *sp);
            sp->off = 0;
            sp->len = (uint32_t)n;
            sp->st.attrs = ANSI_DIM | ANSI_ITALIC;
            ln->spans = sp;
            ln->nspans = 1;
        }
        return;
    }
    {
        tb_span_t* sp = NULL;
        size_t nsp = 0, cap = 0, i = 0;
        while (i < n) {
            size_t start = i, end = i;
            ansi_style_t st;
            memset(&st, 0, sizeof st);
            if (s[i] == '`') {
                size_t j = i + 1;
                while (j < n && s[j] != '`')
                    j++;
                if (j < n && j > i + 1) {
                    end = j + 1;
                    st.fg.kind = 1;
                    st.fg.a = 6;
                }
            } else if (i + 1 < n && s[i] == '*' && s[i + 1] == '*') {
                size_t j = i + 2;
                while (j + 1 < n && !(s[j] == '*' && s[j + 1] == '*'))
                    j++;
                if (j + 1 < n && j > i + 2) {
                    end = j + 2;
                    st.attrs = ANSI_BOLD;
                }
            } else if (i + 1 < n && s[i] == '~' && s[i + 1] == '~') {
                size_t j = i + 2;
                while (j + 1 < n && !(s[j] == '~' && s[j + 1] == '~'))
                    j++;
                if (j + 1 < n && j > i + 2) {
                    end = j + 2;
                    st.attrs = ANSI_STRIKE;
                }
            } else if (s[i] == '*' && (i + 1 < n && s[i + 1] != ' ' && s[i + 1] != '*')) {
                size_t j = i + 1;
                while (j < n && s[j] != '*')
                    j++;
                if (j < n && j > i + 1) {
                    end = j + 1;
                    st.attrs = ANSI_ITALIC;
                }
            }
            if (end > start) {
                if (nsp == cap) {
                    size_t nc = cap ? cap * 2 : 8;
                    tb_span_t* ns = (tb_span_t*)dyn_nat_realloc(sp, nc * sizeof *ns);
                    if (!ns) {
                        dyn_nat_free(sp);
                        return;
                    }
                    sp = ns;
                    cap = nc;
                }
                sp[nsp].off = (uint32_t)start;
                sp[nsp].len = (uint32_t)(end - start);
                sp[nsp].st = st;
                nsp++;
                i = end;
            } else {
                i++;
            }
        }
        ln->spans = sp;
        ln->nspans = nsp;
    }
}

static int tb_evict(tm_tb_t* tb)
{
    int dropped = 0;
    while (tb->count > 0 && (tb->count > tb->max_lines || (tb->total_bytes > tb->max_bytes && tb->count > 1))) {
        tb_line_t* old = tb_at(tb, 0);
        if (tb->total_bytes >= old->len)
            tb->total_bytes -= old->len;
        else
            tb->total_bytes = 0;
        tb_line_free(old);
        tb->head = (tb->head + 1) % tb->cap;
        tb->count--;
        dropped = 1;
    }
    return dropped;
}

static int tb_push_line(tm_tb_t* tb, const ansi_style_t* st, int has_st)
{
    if (tb->count == tb->cap) {
        size_t nc = tb->cap ? tb->cap * 2 : 64;
        if (nc > tb->max_lines + 1)
            nc = tb->max_lines + 1;
        if (nc < tb->count + 1)
            nc = tb->count + 1;
        tb_line_t* nr = (tb_line_t*)dyn_nat_calloc(nc, sizeof *nr);
        size_t i;
        if (!nr)
            return -1;
        for (i = 0; i < tb->count; i++)
            nr[i] = *tb_at(tb, i);
        dyn_nat_free(tb->ring);
        tb->ring = nr;
        tb->head = 0;
        tb->cap = nc;
    }
    {
        tb_line_t* ln = tb_at(tb, tb->count);
        memset(ln, 0, sizeof *ln);
        if (has_st) {
            ln->style = *st;
            ln->has_style = 1;
        }
        tb->count++;
    }
    return 0;
}

static int tb_line_append(tm_tb_t* tb, tb_line_t* ln, const char* s, size_t n)
{
    if (n == 0)
        return 0;
    if (n > SIZE_MAX - 1 - ln->len)
        return -1;
    if (ln->len + n >= ln->cap) {
        size_t need = ln->len + n + 1;
        size_t nc = ln->cap ? ln->cap : 64;
        while (nc < need) {
            if (nc > SIZE_MAX / 2) {
                nc = need;
                break;
            }
            nc *= 2;
        }
        char* nt = (char*)dyn_nat_realloc(ln->text, nc);
        if (!nt)
            return -1;
        ln->text = nt;
        ln->cap = nc;
    }
    memcpy(ln->text + ln->len, s, n);
    ln->len += n;
    ln->text[ln->len] = '\0';
    tb->total_bytes += n;
    return 0;
}

static int tb_rebuild_filter(JSContext* ctx, tm_tb_t* tb)
{
    size_t i;
    tb->nfilt = 0;
    if (!tb->has_filter || !tb->needle || tb->needle_len == 0)
        return 0;
    for (i = 0; i < tb->count; i++) {
        tb_line_t* ln;
        if ((i & 1023u) == 0 && JS_CheckInterrupt(ctx))
            return -1;
        ln = tb_at(tb, i);
        if (ln->len >= tb->needle_len && ln->text && memmem(ln->text, ln->len, tb->needle, tb->needle_len)) {
            if (tb->nfilt == tb->cap_filt) {
                size_t nc = tb->cap_filt ? tb->cap_filt * 2 : 64;
                size_t* nf = (size_t*)dyn_nat_realloc(tb->filt, nc * sizeof *nf);
                if (!nf) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                tb->filt = nf;
                tb->cap_filt = nc;
            }
            tb->filt[tb->nfilt++] = i;
        }
    }
    return 0;
}

static int tb_wrap_line(tm_tb_t* tb, size_t line_idx, const tb_line_t* ln, int width)
{
    const uint8_t* s = (const uint8_t*)(ln->text ? ln->text : "");
    size_t n = ln->len, pos = 0;
    if (n == 0 || tb->wrap_mode == 2 || width <= 0) {
        if (tb->nvrows == tb->cap_vrows) {
            size_t nc = tb->cap_vrows ? tb->cap_vrows * 2 : 64;
            tb_vrow_t* nv = (tb_vrow_t*)dyn_nat_realloc(tb->vrows, nc * sizeof *nv);
            if (!nv)
                return -1;
            tb->vrows = nv;
            tb->cap_vrows = nc;
        }
        tb->vrows[tb->nvrows].line_idx = line_idx;
        tb->vrows[tb->nvrows].off = 0;
        tb->vrows[tb->nvrows].len = (uint32_t)n;
        tb->nvrows++;
        return 0;
    }
    while (pos < n) {
        size_t start = pos, last_sp = 0, cur = pos;
        int col = 0, has_sp = 0;
        while (cur < n) {
            size_t adv;
            int cw;
            if (s[cur] < 0x80) {
                adv = 1;
                cw = (s[cur] >= 0x20 && s[cur] != 0x7f) ? 1 : 0;
                if (s[cur] == ' ' && tb->wrap_mode == 0) {
                    last_sp = cur;
                    has_sp = 1;
                }
            } else {
                uint32_t cp = uw_decode(s + cur, n - cur, &adv);
                if (!adv)
                    adv = 1;
                cw = (int)uw_cp_width(cp, 1);
            }
            if (col + cw > width && cur > start) {
                if (tb->wrap_mode == 0 && has_sp && last_sp > start) {
                    cur = last_sp;
                }
                break;
            }
            col += cw;
            cur += adv;
        }
        if (cur == start) {
            size_t adv = 1;
            if (s[cur] >= 0x80)
                (void)uw_decode(s + cur, n - cur, &adv);
            cur += adv ? adv : 1;
        }
        if (tb->nvrows == tb->cap_vrows) {
            size_t nc = tb->cap_vrows ? tb->cap_vrows * 2 : 64;
            tb_vrow_t* nv = (tb_vrow_t*)dyn_nat_realloc(tb->vrows, nc * sizeof *nv);
            if (!nv)
                return -1;
            tb->vrows = nv;
            tb->cap_vrows = nc;
        }
        tb->vrows[tb->nvrows].line_idx = line_idx;
        tb->vrows[tb->nvrows].off = (uint32_t)start;
        tb->vrows[tb->nvrows].len = (uint32_t)(cur - start);
        tb->nvrows++;
        pos = cur;
        if (tb->wrap_mode == 0 && pos < n && s[pos] == ' ')
            pos++;
    }
    return 0;
}

static int tb_ensure_wrap(JSContext* ctx, tm_tb_t* tb, int width)
{
    size_t i, total;
    if (!tb->wrap_dirty && tb->wrap_w == width)
        return 0;
    tb->nvrows = 0;
    tb->wrap_w = width;
    total = tb->has_filter ? tb->nfilt : tb->count;
    for (i = 0; i < total; i++) {
        size_t lidx;
        if ((i & 1023u) == 0 && JS_CheckInterrupt(ctx))
            return -1;
        lidx = tb->has_filter ? tb->filt[i] : i;
        if (tb_wrap_line(tb, lidx, tb_at(tb, lidx), width)) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    tb->wrap_dirty = 0;
    return 0;
}

static JSValue tb_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "maxLines", "maxBytes", "wrap", "markdown" };
    JSValue p[4] = { JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED };
    tm_tb_t* tb = NULL;
    int k, ml = 10000, mb = 16 << 20, md = 0;
    uint8_t wm = 0;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (dyn_opts_bag(ctx, argc, argv, 0, keys, 4, "dyna:term TextBuffer"))
            return JS_EXCEPTION;
        for (k = 0; k < 4; k++)
            if (tm_prop(ctx, argv[0], keys[k], &p[k]))
                goto fail;
    }
    if (!JS_IsUndefined(p[0]) && tm_int(ctx, p[0], "TextBuffer", "maxLines", 1, 1048576, &ml))
        goto fail;
    if (!JS_IsUndefined(p[1]) && tm_int(ctx, p[1], "TextBuffer", "maxBytes", 64, 268435456, &mb))
        goto fail;
    if (!JS_IsUndefined(p[2])) {
        const char* s;
        size_t sn;
        if (tm_text(ctx, p[2], "TextBuffer", "wrap", &s, &sn))
            goto fail;
        if (sn == 4 && !memcmp(s, "word", 4))
            wm = 0;
        else if (sn == 4 && !memcmp(s, "char", 4))
            wm = 1;
        else if (sn == 4 && !memcmp(s, "none", 4))
            wm = 2;
        else {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "dyna:term TextBuffer: wrap must be \"word\", \"char\" or \"none\"");
            goto fail;
        }
        JS_FreeCString(ctx, s);
    }
    if (!JS_IsUndefined(p[3]) && tm_bool(ctx, p[3], "TextBuffer", "markdown", &md))
        goto fail;
    for (k = 0; k < 4; k++)
        JS_FreeValue(ctx, p[k]);
    tb = (tm_tb_t*)dyn_nat_calloc(1, sizeof *tb);
    if (!tb)
        return JS_ThrowOutOfMemory(ctx);
    tb->max_lines = (size_t)ml;
    tb->max_bytes = (size_t)mb;
    tb->wrap_mode = wm;
    tb->markdown = (uint8_t)(md != 0);
    tb->follow = 1;
    tb->wrap_dirty = 1;
    return dyn_res_wrap(ctx, new_target, tm_tb_class_id, tb, tb_dispose);
fail:
    for (k = 0; k < 4; k++)
        JS_FreeValue(ctx, p[k]);
    return JS_EXCEPTION;
}

static JSValue tb_append(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_tb_t* tb = tb_of(ctx, this_val);
    const char* s = NULL;
    size_t n = 0, i = 0;
    ansi_style_t st;
    int has_st = 0;
    if (!tb)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term TextBuffer.append: chunk is required");
    if (tm_text(ctx, argv[0], "TextBuffer.append", "chunk", &s, &n))
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (tm_paint_arg(ctx, argv[1], "TextBuffer.append", &st)) {
            JS_FreeCString(ctx, s);
            return JS_EXCEPTION;
        }
        has_st = 1;
    }
    if (n == 0) {
        JS_FreeCString(ctx, s);
        return JS_UNDEFINED;
    }
    tb->wrap_dirty = 1;
    while (i < n) {
        const char* nl = (const char*)memchr(s + i, '\n', n - i);
        size_t seg = nl ? (size_t)(nl - (s + i)) : (n - i);
        size_t clean = seg;
        tb_line_t* ln;
        if (clean > 0 && s[i + clean - 1] == '\r')
            clean--;
        if (!tb->open_line || tb->count == 0) {
            if (tb_push_line(tb, &st, has_st)) {
                JS_FreeCString(ctx, s);
                return JS_ThrowOutOfMemory(ctx);
            }
            tb->open_line = 1;
        }
        ln = tb_at(tb, tb->count - 1);
        if (has_st && !ln->has_style) {
            ln->style = st;
            ln->has_style = 1;
        }
        if (tb_line_append(tb, ln, s + i, clean)) {
            JS_FreeCString(ctx, s);
            return JS_ThrowOutOfMemory(ctx);
        }
        if (tb->markdown) {
            uint8_t f = ln->in_fence;
            if (nl) {
                tb_style_md_line(ln, &tb->fence_state);
            } else {
                tb_style_md_line(ln, &f);
            }
        }
        if (nl) {
            tb->open_line = 0;
            i += seg + 1;
        } else {
            i += seg;
        }
        tb_evict(tb);
    }
    JS_FreeCString(ctx, s);
    if (tb->has_filter && tb_rebuild_filter(ctx, tb))
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static JSValue tb_filter(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_tb_t* tb = tb_of(ctx, this_val);
    const char* s = NULL;
    size_t n = 0;
    ansi_style_t hit;
    int has_hit = 0;
    if (!tb)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term TextBuffer.filter: needle is required");
    if (tm_text(ctx, argv[0], "TextBuffer.filter", "needle", &s, &n))
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (tm_paint_arg(ctx, argv[1], "TextBuffer.filter", &hit)) {
            JS_FreeCString(ctx, s);
            return JS_EXCEPTION;
        }
        has_hit = 1;
    }
    dyn_nat_free(tb->needle);
    tb->needle = NULL;
    tb->needle_len = 0;
    tb->has_filter = 0;
    tb->has_hit_st = (uint8_t)has_hit;
    if (has_hit)
        tb->hit_st = hit;
    tb->wrap_dirty = 1;
    if (n == 0) {
        JS_FreeCString(ctx, s);
        return JS_NewInt64(ctx, (int64_t)tb->count);
    }
    tb->needle = (char*)dyn_nat_malloc(n + 1);
    if (!tb->needle) {
        JS_FreeCString(ctx, s);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(tb->needle, s, n);
    tb->needle[n] = '\0';
    tb->needle_len = n;
    tb->has_filter = 1;
    JS_FreeCString(ctx, s);
    if (tb_rebuild_filter(ctx, tb))
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)tb->nfilt);
}

static JSValue tb_scroll_by(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_tb_t* tb = tb_of(ctx, this_val);
    int d;
    int64_t next;
    if (!tb)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term TextBuffer.scrollBy: lines is required");
    if (tm_int(ctx, argv[0], "TextBuffer.scrollBy", "lines", -CG_POS_MAX, CG_POS_MAX, &d))
        return JS_EXCEPTION;
    if (d < 0)
        tb->follow = 0;
    next = (int64_t)tb->scroll_offset + (int64_t)d;
    if (next < 0)
        next = 0;
    if (next > INT32_MAX)
        next = INT32_MAX;
    tb->scroll_offset = (int)next;
    return JS_UNDEFINED;
}

static JSValue tb_follow_get(JSContext* ctx, JSValueConst this_val)
{
    tm_tb_t* tb = tb_of(ctx, this_val);
    if (!tb)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, tb->follow != 0);
}

static JSValue tb_follow_set(JSContext* ctx, JSValueConst this_val, JSValueConst val)
{
    tm_tb_t* tb = tb_of(ctx, this_val);
    int b;
    if (!tb)
        return JS_EXCEPTION;
    if (tm_bool(ctx, val, "TextBuffer.follow", "follow", &b))
        return JS_EXCEPTION;
    tb->follow = (uint8_t)(b != 0);
    return JS_UNDEFINED;
}

static JSValue tb_clear(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_tb_t* tb = tb_of(ctx, this_val);
    size_t i;
    (void)argc;
    (void)argv;
    if (!tb)
        return JS_EXCEPTION;
    for (i = 0; i < tb->count; i++)
        tb_line_free(tb_at(tb, i));
    tb->head = 0;
    tb->count = 0;
    tb->total_bytes = 0;
    tb->open_line = 0;
    tb->fence_state = 0;
    tb->nfilt = 0;
    tb->nvrows = 0;
    tb->scroll_offset = 0;
    tb->wrap_dirty = 1;
    return JS_UNDEFINED;
}

static JSValue tb_lines_get(JSContext* ctx, JSValueConst this_val)
{
    tm_tb_t* tb = tb_of(ctx, this_val);
    if (!tb)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)tb->count);
}

static const JSCFunctionListEntry tm_tb_proto[] = {
    JS_CFUNC_DEF("append", 1, tb_append),
    JS_CFUNC_DEF("filter", 1, tb_filter),
    JS_CFUNC_DEF("scrollBy", 1, tb_scroll_by),
    JS_CFUNC_DEF("clear", 0, tb_clear),
    JS_CGETSET_DEF("follow", tb_follow_get, tb_follow_set),
    JS_CGETSET_DEF("lines", tb_lines_get, NULL),
};

// Surface state; owns cell grid and optional linear-mode semantic line buffer freed on dispose.
typedef struct {
    cg_grid_t* g;
    int cx, cy, has_cursor;
    int borrow;
    int linear;
    char** lin;
    size_t lin_n, lin_cap;
} tm_surface_t;

static void sf_lin_clear(tm_surface_t* s)
{
    size_t i;
    for (i = 0; i < s->lin_n; i++)
        dyn_nat_free(s->lin[i]);
    s->lin_n = 0;
}

static int sf_lin_push(tm_surface_t* s, const char* line, size_t n)
{
    char* cp;
    if (!s->linear)
        return 0;
    if (s->lin_n == s->lin_cap) {
        size_t nc = s->lin_cap ? s->lin_cap * 2 : 32;
        char** nl = (char**)dyn_nat_realloc(s->lin, nc * sizeof *nl);
        if (!nl)
            return -1;
        s->lin = nl;
        s->lin_cap = nc;
    }
    cp = (char*)dyn_nat_malloc(n + 1);
    if (!cp)
        return -1;
    if (n)
        memcpy(cp, line, n);
    cp[n] = '\0';
    s->lin[s->lin_n++] = cp;
    return 0;
}

static void sf_dispose(void* native)
{
    tm_surface_t* s = (tm_surface_t*)native;
    if (!s)
        return;
    sf_lin_clear(s);
    dyn_nat_free(s->lin);
    cg_grid_free(s->g);
    dyn_nat_free(s);
}

static const JSClassDef tm_surface_class = { "Surface", .finalizer = dyn_res_finalizer };

static tm_surface_t* sf_get(JSContext* ctx, JSValueConst v, const char* fn, DynResource** out_r)
{
    DynResource* r = dyn_res_get(ctx, v, tm_surface_class_id);
    tm_surface_t* s;
    if (!r)
        return NULL;
    s = (tm_surface_t*)r->native;
    if (s->borrow > 0) {
        JS_ThrowTypeError(ctx, "dyna:term %s: surface is borrowed during re-entrant access", fn);
        return NULL;
    }
    if (out_r)
        *out_r = r;
    return s;
}

int tm_surface_is(JSValueConst v)
{
    return JS_IsObject(v) && JS_GetOpaque(v, tm_surface_class_id) != NULL;
}

cg_grid_t* tm_surface_grid(JSContext* ctx, JSValueConst v, int* has_cursor, int* cx, int* cy)
{
    tm_surface_t* s = sf_get(ctx, v, "Screen", NULL);
    if (!s)
        return NULL;
    if (has_cursor)
        *has_cursor = s->has_cursor;
    if (cx)
        *cx = s->cx;
    if (cy)
        *cy = s->cy;
    return s->g;
}

static JSValue sf_err(JSContext* ctx, const char* fn, int code)
{
    switch (code) {
    case CG_E_NOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case CG_E_RANGE:
    case CG_E_SIZE:
        return JS_ThrowRangeError(ctx, "dyna:term %s: argument out of range", fn);
    default:
        return JS_ThrowTypeError(ctx, "dyna:term %s: invalid argument", fn);
    }
}

static JSValue sf_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "ambiguousWide", "linear" };
    JSValue p[2] = { JS_UNDEFINED, JS_UNDEFINED };
    cg_cfg_t cfg;
    tm_surface_t* s;
    int w, h, rc, b;
    memset(&cfg, 0, sizeof cfg);
    cfg.ambiguous = 1;
    cfg.alloc = tui_alloc;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term Surface: width and height are required");
    if (tm_int(ctx, argv[0], "Surface", "width", 0, CG_SIDE_MAX, &w) || tm_int(ctx, argv[1], "Surface", "height", 0, CG_SIDE_MAX, &h))
        return JS_EXCEPTION;
    int linear = 0;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        if (dyn_opts_bag(ctx, argc, argv, 2, keys, 2, "dyna:term Surface"))
            return JS_EXCEPTION;
        if (tm_prop(ctx, argv[2], keys[0], &p[0]) || tm_prop(ctx, argv[2], keys[1], &p[1])) {
            JS_FreeValue(ctx, p[0]);
            JS_FreeValue(ctx, p[1]);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(p[0])) {
            if (tm_bool(ctx, p[0], "Surface", "ambiguousWide", &b)) {
                JS_FreeValue(ctx, p[0]);
                JS_FreeValue(ctx, p[1]);
                return JS_EXCEPTION;
            }
            if (b)
                cfg.ambiguous = 2;
        }
        if (!JS_IsUndefined(p[1])) {
            if (tm_bool(ctx, p[1], "Surface", "linear", &linear)) {
                JS_FreeValue(ctx, p[0]);
                JS_FreeValue(ctx, p[1]);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(ctx, p[0]);
        JS_FreeValue(ctx, p[1]);
    }
    s = (tm_surface_t*)dyn_nat_calloc(1, sizeof *s);
    if (!s)
        return JS_ThrowOutOfMemory(ctx);
    s->linear = linear != 0;
    rc = cg_grid_new(&s->g, &cfg, w, h);
    if (rc) {
        dyn_nat_free(s);
        return sf_err(ctx, "Surface", rc);
    }
    return dyn_res_wrap(ctx, new_target, tm_surface_class_id, s, sf_dispose);
}

static JSValue sf_dim_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    tm_surface_t* s = sf_get(ctx, this_val, magic ? "Surface.height" : "Surface.width", NULL);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, magic ? cg_height(s->g) : cg_width(s->g));
}

static JSValue sf_clear(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ansi_style_t st;
    tm_surface_t* s;
    int rc;
    if (tm_paint_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "Surface.clear", &st))
        return JS_EXCEPTION;
    s = sf_get(ctx, this_val, "Surface.clear", NULL);
    if (!s)
        return JS_EXCEPTION;
    s->has_cursor = 0;
    sf_lin_clear(s);
    rc = cg_clear(s->g, &st);
    return rc ? sf_err(ctx, "Surface.clear", rc) : JS_UNDEFINED;
}

static JSValue sf_resize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int w, h, rc;
    tm_surface_t* s;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.resize: width and height are required");
    if (tm_int(ctx, argv[0], "Surface.resize", "width", 0, CG_SIDE_MAX, &w) || tm_int(ctx, argv[1], "Surface.resize", "height", 0, CG_SIDE_MAX, &h))
        return JS_EXCEPTION;
    s = sf_get(ctx, this_val, "Surface.resize", NULL);
    if (!s)
        return JS_EXCEPTION;
    rc = cg_grid_resize(s->g, w, h);
    return rc ? sf_err(ctx, "Surface.resize", rc) : JS_UNDEFINED;
}

static JSValue sf_fill(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_rect_t r;
    const char* ch = NULL;
    size_t cn = 0;
    ansi_style_t st;
    tm_surface_t* s;
    int rc;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.fill: rect and ch are required");
    if (tui_rect_arg(ctx, argv[0], "Surface.fill", &r))
        return JS_EXCEPTION;
    if (tm_text(ctx, argv[1], "Surface.fill", "ch", &ch, &cn))
        return JS_EXCEPTION;
    if (cn == 0) {
        JS_FreeCString(ctx, ch);
        return JS_ThrowTypeError(ctx, "dyna:term Surface.fill: ch must be non-empty");
    }
    if (tm_paint_arg(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, "Surface.fill", &st)) {
        JS_FreeCString(ctx, ch);
        return JS_EXCEPTION;
    }
    s = sf_get(ctx, this_val, "Surface.fill", NULL);
    if (!s) {
        JS_FreeCString(ctx, ch);
        return JS_EXCEPTION;
    }
    rc = cg_fill(s->g, r, (const uint8_t*)ch, cn, &st, 0);
    JS_FreeCString(ctx, ch);
    return rc ? sf_err(ctx, "Surface.fill", rc) : JS_UNDEFINED;
}

static JSValue sf_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int x, y, next = 0, need_free = 0, has_clip = 0, rc;
    char numbuf[64];
    const char* txt = NULL;
    size_t tn = 0;
    ansi_style_t st;
    cg_rect_t clip;
    tm_surface_t* s;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.text: x, y and value are required");
    if (tm_int(ctx, argv[0], "Surface.text", "x", -CG_POS_MAX, CG_POS_MAX, &x) || tm_int(ctx, argv[1], "Surface.text", "y", -CG_POS_MAX, CG_POS_MAX, &y))
        return JS_EXCEPTION;
    if (tui_cell_text(ctx, argv[2], "Surface.text", numbuf, &txt, &tn, &need_free))
        return JS_EXCEPTION;
    if (tm_paint_arg(ctx, argc > 3 ? argv[3] : JS_UNDEFINED, "Surface.text", &st)) {
        if (need_free)
            JS_FreeCString(ctx, txt);
        return JS_EXCEPTION;
    }
    if (argc > 4 && !JS_IsUndefined(argv[4]) && !JS_IsNull(argv[4])) {
        if (tui_rect_arg(ctx, argv[4], "Surface.text", &clip)) {
            if (need_free)
                JS_FreeCString(ctx, txt);
            return JS_EXCEPTION;
        }
        has_clip = 1;
    }
    s = sf_get(ctx, this_val, "Surface.text", NULL);
    if (!s) {
        if (need_free)
            JS_FreeCString(ctx, txt);
        return JS_EXCEPTION;
    }
    if (s->linear && tn > 0) {
        if (sf_lin_push(s, txt, tn)) {
            if (need_free)
                JS_FreeCString(ctx, txt);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    rc = cg_put(s->g, x, y, (const uint8_t*)txt, tn, &st, 0, has_clip ? &clip : NULL, &next);
    if (need_free)
        JS_FreeCString(ctx, txt);
    return rc ? sf_err(ctx, "Surface.text", rc) : JS_NewInt32(ctx, next);
}

static JSValue sf_paragraph(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_rect_t r;
    const char* txt = NULL;
    size_t tn = 0, pos = 0;
    ansi_style_t st;
    int scroll = 0, total = 0, drawn = 0;
    tm_surface_t* s;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.paragraph: rect and value are required");
    if (tui_rect_arg(ctx, argv[0], "Surface.paragraph", &r))
        return JS_EXCEPTION;
    if (tm_text(ctx, argv[1], "Surface.paragraph", "value", &txt, &tn))
        return JS_EXCEPTION;
    if (tm_paint_arg(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, "Surface.paragraph", &st)) {
        JS_FreeCString(ctx, txt);
        return JS_EXCEPTION;
    }
    if (argc > 3 && !JS_IsUndefined(argv[3])) {
        if (tm_int(ctx, argv[3], "Surface.paragraph", "scroll", 0, CG_POS_MAX, &scroll)) {
            JS_FreeCString(ctx, txt);
            return JS_EXCEPTION;
        }
    }
    s = sf_get(ctx, this_val, "Surface.paragraph", NULL);
    if (!s) {
        JS_FreeCString(ctx, txt);
        return JS_EXCEPTION;
    }
    if (r.w <= 0) {
        JS_FreeCString(ctx, txt);
        return JS_NewInt32(ctx, 0);
    }
    while (pos <= tn) {
        const char* nl = pos < tn ? (const char*)memchr(txt + pos, '\n', tn - pos) : NULL;
        size_t lend = nl ? (size_t)(nl - txt) : tn;
        size_t lpos = pos;
        if (lpos == lend) {
            if (total >= scroll && drawn < r.h)
                drawn++;
            total++;
        } else {
            while (lpos < lend) {
                size_t start = lpos, cur = lpos, last_sp = 0;
                int col = 0, has_sp = 0;
                if ((total & 1023) == 0 && JS_CheckInterrupt(ctx)) {
                    JS_FreeCString(ctx, txt);
                    return JS_EXCEPTION;
                }
                while (cur < lend) {
                    uint8_t c = (uint8_t)txt[cur];
                    size_t adv;
                    int cw;
                    if (c < 0x80) {
                        adv = 1;
                        cw = (c >= 0x20 && c != 0x7f) ? 1 : 0;
                        if (c == ' ') {
                            last_sp = cur;
                            has_sp = 1;
                        }
                    } else {
                        uint32_t cp = uw_decode((const uint8_t*)txt + cur, lend - cur, &adv);
                        if (!adv)
                            adv = 1;
                        cw = (int)uw_cp_width(cp, 1);
                    }
                    if (col + cw > r.w && cur > start) {
                        if (has_sp && last_sp > start)
                            cur = last_sp;
                        break;
                    }
                    col += cw;
                    cur += adv;
                }
                if (cur == start) {
                    size_t adv = 1;
                    if ((uint8_t)txt[cur] >= 0x80)
                        (void)uw_decode((const uint8_t*)txt + cur, lend - cur, &adv);
                    cur += adv ? adv : 1;
                }
                if (s->linear && sf_lin_push(s, txt + start, cur - start)) {
                    JS_FreeCString(ctx, txt);
                    return JS_ThrowOutOfMemory(ctx);
                }
                if (total >= scroll && drawn < r.h) {
                    int rc = tui_put(s->g, r.x, r.y + drawn, (const uint8_t*)txt + start, cur - start, &st, &r);
                    if (rc) {
                        JS_FreeCString(ctx, txt);
                        return sf_err(ctx, "Surface.paragraph", rc);
                    }
                    drawn++;
                }
                total++;
                lpos = cur;
                if (lpos < lend && txt[lpos] == ' ')
                    lpos++;
            }
        }
        if (!nl)
            break;
        pos = lend + 1;
    }
    JS_FreeCString(ctx, txt);
    return JS_NewInt32(ctx, total);
}

static JSValue sf_box(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const uint8_t TL[] = { 0xE2, 0x94, 0x8C };
    static const uint8_t TR[] = { 0xE2, 0x94, 0x90 };
    static const uint8_t BL[] = { 0xE2, 0x94, 0x94 };
    static const uint8_t BR[] = { 0xE2, 0x94, 0x98 };
    static const uint8_t HZ[] = { 0xE2, 0x94, 0x80 };
    static const uint8_t VT[] = { 0xE2, 0x94, 0x82 };
    cg_rect_t r;
    const char* title = NULL;
    size_t tn = 0;
    ansi_style_t st;
    tm_surface_t* s;
    int rc = 0;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.box: rect is required");
    if (tui_rect_arg(ctx, argv[0], "Surface.box", &r))
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (tm_text(ctx, argv[1], "Surface.box", "title", &title, &tn))
            return JS_EXCEPTION;
    }
    if (tm_paint_arg(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, "Surface.box", &st)) {
        JS_FreeCString(ctx, title);
        return JS_EXCEPTION;
    }
    s = sf_get(ctx, this_val, "Surface.box", NULL);
    if (!s) {
        JS_FreeCString(ctx, title);
        return JS_EXCEPTION;
    }
    if (s->linear && title && tn > 0) {
        char* line = (char*)dyn_nat_malloc(tn + 2);
        if (!line) {
            JS_FreeCString(ctx, title);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(line, title, tn);
        line[tn] = ':';
        line[tn + 1] = '\0';
        rc = sf_lin_push(s, line, tn + 1);
        dyn_nat_free(line);
        if (rc) {
            JS_FreeCString(ctx, title);
            return JS_ThrowOutOfMemory(ctx);
        }
    }
    if (r.w >= 2 && r.h >= 2) {
        cg_rect_t top = { r.x + 1, r.y, r.w - 2, 1 };
        cg_rect_t bot = { r.x + 1, r.y + r.h - 1, r.w - 2, 1 };
        cg_rect_t lft = { r.x, r.y + 1, 1, r.h - 2 };
        cg_rect_t rgt = { r.x + r.w - 1, r.y + 1, 1, r.h - 2 };
        rc = tui_put(s->g, r.x, r.y, TL, sizeof TL, &st, &r);
        if (!rc)
            rc = tui_put(s->g, r.x + r.w - 1, r.y, TR, sizeof TR, &st, &r);
        if (!rc)
            rc = tui_put(s->g, r.x, r.y + r.h - 1, BL, sizeof BL, &st, &r);
        if (!rc)
            rc = tui_put(s->g, r.x + r.w - 1, r.y + r.h - 1, BR, sizeof BR, &st, &r);
        if (!rc && top.w > 0)
            rc = cg_fill(s->g, top, HZ, sizeof HZ, &st, 0);
        if (!rc && bot.w > 0)
            rc = cg_fill(s->g, bot, HZ, sizeof HZ, &st, 0);
        if (!rc && lft.h > 0)
            rc = cg_fill(s->g, lft, VT, sizeof VT, &st, 0);
        if (!rc && rgt.h > 0)
            rc = cg_fill(s->g, rgt, VT, sizeof VT, &st, 0);
        if (!rc && title && tn > 0 && r.w > 4) {
            cg_rect_t tc = { r.x + 2, r.y, r.w - 4, 1 };
            int nx = 0;
            rc = cg_put(s->g, r.x + 2, r.y, (const uint8_t*)" ", 1, &st, 0, &tc, &nx);
            if (!rc)
                rc = cg_put(s->g, nx, r.y, (const uint8_t*)title, tn, &st, 0, &tc, &nx);
            if (!rc && nx < r.x + r.w - 2)
                rc = tui_put(s->g, nx, r.y, (const uint8_t*)" ", 1, &st, &tc);
        }
    }
    JS_FreeCString(ctx, title);
    return rc ? sf_err(ctx, "Surface.box", rc) : JS_UNDEFINED;
}

static int tv_solve_col_widths(const tm_tv_t* tv, int avail_w, int* out_x, int* out_w)
{
    size_t n = tv->ncols;
    ly_node_t st_nd[33];
    ly_box_t st_bx[33];
    ly_node_t* nd = n <= 32 ? st_nd : (ly_node_t*)dyn_nat_calloc(n + 1, sizeof *nd);
    ly_box_t* bx = n <= 32 ? st_bx : (ly_box_t*)dyn_nat_calloc(n + 1, sizeof *bx);
    size_t sc = ly_scratch_size(n + 1);
    void* scratch = dyn_nat_malloc(sc ? sc : 1);
    ly_rect_t area = { 0, 0, avail_w, 1 };
    size_t i;
    int rc;
    if (!nd || !bx || !scratch) {
        if (n > 32) {
            dyn_nat_free(nd);
            dyn_nat_free(bx);
        }
        dyn_nat_free(scratch);
        return -1;
    }
    memset(nd, 0, (n + 1) * sizeof *nd);
    nd[0].parent = -1;
    nd[0].dir = LY_ROW;
    nd[0].gap = 1;
    nd[0].align_self = LY_INHERIT;
    for (i = 0; i < n; i++) {
        nd[i + 1].parent = 0;
        nd[i + 1].main = tv->cols[i].width;
        nd[i + 1].cross.kind = LY_FIXED;
        nd[i + 1].cross.a = 1;
        nd[i + 1].cross.max = LY_NO_MAX;
        nd[i + 1].align_self = LY_INHERIT;
    }
    rc = ly_solve(nd, n + 1, area, bx, scratch, sc);
    for (i = 0; i < n; i++) {
        out_x[i] = rc ? 0 : bx[i + 1].box.x;
        out_w[i] = rc ? 0 : bx[i + 1].box.w;
    }
    if (n > 32) {
        dyn_nat_free(nd);
        dyn_nat_free(bx);
    }
    dyn_nat_free(scratch);
    return 0;
}

static JSValue sf_table(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_rect_t r;
    tm_tv_t* tv;
    DynResource* res = NULL;
    tm_surface_t* s;
    JSValue lenv;
    int nrows = 0, vis_rows, y0, i;
    int st_x[32], st_w[32];
    int *cx = NULL, *cw = NULL;
    JSValue ret = JS_EXCEPTION;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.table: rect, rows and view are required");
    if (tui_rect_arg(ctx, argv[0], "Surface.table", &r))
        return JS_EXCEPTION;
    if (!JS_IsObject(argv[1]) || JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "dyna:term Surface.table: rows must be array-like");
    tv = (tm_tv_t*)JS_GetOpaque2(ctx, argv[2], tm_tv_class_id);
    if (!tv)
        return JS_EXCEPTION;
    s = sf_get(ctx, this_val, "Surface.table", &res);
    if (!s)
        return JS_EXCEPTION;
    if (r.w <= 0 || r.h <= 0 || tv->ncols == 0)
        return JS_UNDEFINED;
    cx = tv->ncols <= 32 ? st_x : (int*)dyn_nat_malloc(tv->ncols * sizeof(int));
    cw = tv->ncols <= 32 ? st_w : (int*)dyn_nat_malloc(tv->ncols * sizeof(int));
    if (!cx || !cw || tv_solve_col_widths(tv, r.w, cx, cw)) {
        JS_ThrowOutOfMemory(ctx);
        goto cleanup_mem;
    }
    dyn_res_hold(ctx, res);
    s->borrow++;
    if (tm_prop(ctx, argv[1], "length", &lenv))
        goto done;
    if (tm_int(ctx, lenv, "Surface.table", "rows.length", 0, CG_POS_MAX, &nrows)) {
        JS_FreeValue(ctx, lenv);
        goto done;
    }
    JS_FreeValue(ctx, lenv);
    y0 = r.y;
    vis_rows = r.h;
    if (tv->has_titles && vis_rows > 0) {
        size_t c;
        ansi_style_t hst = tv->has_head_st ? tv->head_st : (ansi_style_t){ 0 };
        for (c = 0; c < tv->ncols; c++) {
            if (tv->cols[c].title && cw[c] > 0) {
                cg_rect_t clip = { r.x + cx[c], y0, cw[c], 1 };
                int tx = r.x + cx[c];
                if (tv->cols[c].align == 1) {
                    int dw = tui_display_width((const uint8_t*)tv->cols[c].title, tv->cols[c].title_len);
                    if (dw < cw[c])
                        tx += cw[c] - dw;
                }
                if (tui_put(s->g, tx, y0, (const uint8_t*)tv->cols[c].title, tv->cols[c].title_len, &hst, &clip)) {
                    JS_ThrowOutOfMemory(ctx);
                    goto done;
                }
            }
        }
        y0++;
        vis_rows--;
    }
    tv->last_rows = vis_rows;
    for (i = 0; i < vis_rows; i++) {
        int ridx = tv->offset + i;
        JSValue row;
        int is_sel;
        size_t c;
        dyn_sb_t lin_sb = { 0 };
        if (ridx < 0 || ridx >= nrows)
            break;
        if ((i & 255) == 0 && JS_CheckInterrupt(ctx))
            goto done;
        is_sel = (ridx == tv->selected && tv->has_sel_st);
        if (is_sel) {
            cg_rect_t rr = { r.x, y0 + i, r.w, 1 };
            if (cg_fill(s->g, rr, (const uint8_t*)" ", 1, &tv->sel_st, 0)) {
                JS_ThrowOutOfMemory(ctx);
                goto done;
            }
        }
        row = JS_GetPropertyUint32(ctx, argv[1], (uint32_t)ridx);
        if (JS_IsException(row))
            goto done;
        if (!JS_IsObject(row) || JS_IsFunction(ctx, row)) {
            JS_FreeValue(ctx, row);
            JS_ThrowTypeError(ctx, "dyna:term Surface.table: row must be an object or array");
            goto done;
        }
        if (s->linear) {
            char prefix[32];
            int pn = snprintf(prefix, sizeof prefix, "%d. ", ridx + 1);
            if (pn > 0)
                (void)dyn_sb_put(&lin_sb, prefix, (size_t)pn);
        }
        for (c = 0; c < tv->ncols; c++) {
            tm_tv_col_t* col = &tv->cols[c];
            JSValue cell = col->key ? JS_GetPropertyStr(ctx, row, col->key) : JS_GetPropertyUint32(ctx, row, (uint32_t)c);
            ansi_style_t cst;
            if (JS_IsException(cell)) {
                JS_FreeValue(ctx, row);
                dyn_sb_free(&lin_sb);
                goto done;
            }
            if (is_sel)
                cst = tv->sel_st;
            else if (col->has_style)
                cst = col->style;
            else
                memset(&cst, 0, sizeof cst);
            if (col->progress) {
                double frac = 0.0;
                if (!JS_IsUndefined(cell) && !JS_IsNull(cell)) {
                    if (!JS_IsNumber(cell) || JS_ToFloat64(ctx, &frac, cell)) {
                        JS_FreeValue(ctx, cell);
                        JS_FreeValue(ctx, row);
                        dyn_sb_free(&lin_sb);
                        if (!JS_HasException(ctx))
                            JS_ThrowTypeError(ctx, "dyna:term Surface.table: progress cell must be a number");
                        goto done;
                    }
                    if (!isfinite(frac)) {
                        JS_FreeValue(ctx, cell);
                        JS_FreeValue(ctx, row);
                        dyn_sb_free(&lin_sb);
                        JS_ThrowRangeError(ctx, "dyna:term Surface.table: progress cell must be a finite number");
                        goto done;
                    }
                }
                JS_FreeValue(ctx, cell);
                if (cw[c] > 0) {
                    cg_rect_t pr = { r.x + cx[c], y0 + i, cw[c], 1 };
                    if (tui_draw_progress(s->g, pr, frac, &cst)) {
                        JS_FreeValue(ctx, row);
                        dyn_sb_free(&lin_sb);
                        JS_ThrowOutOfMemory(ctx);
                        goto done;
                    }
                }
                if (s->linear) {
                    char pb[32];
                    double cl = frac < 0.0 ? 0.0 : (frac > 1.0 ? 1.0 : frac);
                    int pn = snprintf(pb, sizeof pb, "%s%d%%", c > 0 ? "; " : "", (int)floor(cl * 100.0 + 0.5));
                    if (pn > 0)
                        (void)dyn_sb_put(&lin_sb, pb, (size_t)pn);
                }
            } else if (JS_IsUndefined(cell) || JS_IsNull(cell)) {
                JS_FreeValue(ctx, cell);
            } else {
                char numbuf[64];
                const char* txt = NULL;
                size_t tn = 0, j;
                int nf = 0;
                if (tui_cell_text(ctx, cell, "Surface.table", numbuf, &txt, &tn, &nf)) {
                    JS_FreeValue(ctx, cell);
                    JS_FreeValue(ctx, row);
                    dyn_sb_free(&lin_sb);
                    goto done;
                }
                JS_FreeValue(ctx, cell);
                if (!is_sel && col->nsby > 0) {
                    for (j = 0; j < col->nsby; j++) {
                        if (col->sby[j].key_len == tn && !memcmp(col->sby[j].key, txt, tn)) {
                            cst = col->sby[j].st;
                            break;
                        }
                    }
                }
                if (cw[c] > 0 && tn > 0) {
                    cg_rect_t clip = { r.x + cx[c], y0 + i, cw[c], 1 };
                    int tx = r.x + cx[c];
                    if (col->align == 1) {
                        int dw = tui_display_width((const uint8_t*)txt, tn);
                        if (dw < cw[c])
                            tx += cw[c] - dw;
                    }
                    if (tui_put(s->g, tx, y0 + i, (const uint8_t*)txt, tn, &cst, &clip)) {
                        if (nf)
                            JS_FreeCString(ctx, txt);
                        JS_FreeValue(ctx, row);
                        dyn_sb_free(&lin_sb);
                        JS_ThrowOutOfMemory(ctx);
                        goto done;
                    }
                }
                if (s->linear) {
                    if (c > 0)
                        (void)dyn_sb_put(&lin_sb, "; ", 2);
                    if (col->key) {
                        (void)dyn_sb_put(&lin_sb, col->key, col->key_len);
                        (void)dyn_sb_put(&lin_sb, ": ", 2);
                    }
                    (void)dyn_sb_put(&lin_sb, txt, tn);
                }
                if (nf)
                    JS_FreeCString(ctx, txt);
            }
        }
        JS_FreeValue(ctx, row);
        if (s->linear) {
            int lrc = lin_sb.oom ? -1 : sf_lin_push(s, lin_sb.p ? lin_sb.p : "", lin_sb.n);
            dyn_sb_free(&lin_sb);
            if (lrc) {
                JS_ThrowOutOfMemory(ctx);
                goto done;
            }
        }
    }
    ret = JS_UNDEFINED;
done:
    s->borrow--;
cleanup_mem:
    if (tv->ncols > 32) {
        dyn_nat_free(cx);
        dyn_nat_free(cw);
    }
    return ret;
}

static JSValue sf_list(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_rect_t r;
    tm_lv_t* lv;
    DynResource* res = NULL;
    tm_surface_t* s;
    JSValue lenv, ret = JS_EXCEPTION;
    int total_items = 0, total, i;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.list: rect, items and view are required");
    if (tui_rect_arg(ctx, argv[0], "Surface.list", &r))
        return JS_EXCEPTION;
    if (!JS_IsObject(argv[1]) || JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "dyna:term Surface.list: items must be array-like");
    lv = lv_get_mut(ctx, argv[2], "Surface.list");
    if (!lv)
        return JS_EXCEPTION;
    s = sf_get(ctx, this_val, "Surface.list", &res);
    if (!s)
        return JS_EXCEPTION;
    if (r.w <= 0 || r.h <= 0)
        return JS_UNDEFINED;
    dyn_res_hold(ctx, res);
    s->borrow++;
    lv->borrow++;
    if (tm_prop(ctx, argv[1], "length", &lenv))
        goto done;
    if (tm_int(ctx, lenv, "Surface.list", "items.length", 0, (int)PR_LIST_MAX_ITEMS, &total_items)) {
        JS_FreeValue(ctx, lenv);
        goto done;
    }
    JS_FreeValue(ctx, lenv);
    lv->last_rows = r.h;
    lv->last_count = total_items;
    total = lv->has_filter ? (int)lv->nmatches : total_items;
    for (i = 0; i < r.h; i++) {
        int vidx = lv->offset + i;
        int item_idx;
        JSValue iv;
        const char* txt = NULL;
        size_t tn = 0;
        int is_sel;
        ansi_style_t base_st;
        cg_rect_t clip = { r.x, r.y + i, r.w, 1 };
        if (vidx < 0 || vidx >= total)
            break;
        if ((i & 255) == 0 && JS_CheckInterrupt(ctx))
            goto done;
        item_idx = lv->has_filter ? (int)lv->matches[vidx].idx : vidx;
        if (item_idx >= total_items)
            continue;
        is_sel = (vidx == lv->selected && lv->has_sel_st);
        memset(&base_st, 0, sizeof base_st);
        if (is_sel) {
            base_st = lv->sel_st;
            if (cg_fill(s->g, clip, (const uint8_t*)" ", 1, &base_st, 0)) {
                JS_ThrowOutOfMemory(ctx);
                goto done;
            }
        }
        iv = JS_GetPropertyUint32(ctx, argv[1], (uint32_t)item_idx);
        if (JS_IsException(iv))
            goto done;
        if (tm_text(ctx, iv, "Surface.list", "item", &txt, &tn)) {
            JS_FreeValue(ctx, iv);
            goto done;
        }
        JS_FreeValue(ctx, iv);
        if (s->linear && sf_lin_push(s, txt, tn)) {
            JS_FreeCString(ctx, txt);
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        if (lv->has_filter && lv->has_match_st && lv->matches[vidx].npos > 0) {
            const uint32_t* mp = lv->pos + lv->matches[vidx].pos_off;
            size_t np = lv->matches[vidx].npos, pi = 0, bi = 0;
            uint32_t cp_idx = 0;
            int cur_x = r.x;
            ansi_style_t mst = lv->match_st;
            if (is_sel && !mst.bg.kind)
                mst.bg = base_st.bg;
            while (bi < tn && cur_x < r.x + r.w) {
                size_t adv = 1;
                int hit = 0;
                if ((uint8_t)txt[bi] >= 0x80)
                    (void)uw_decode((const uint8_t*)txt + bi, tn - bi, &adv);
                if (!adv)
                    adv = 1;
                while (pi < np && mp[pi] < cp_idx)
                    pi++;
                if (pi < np && mp[pi] == cp_idx)
                    hit = 1;
                if (cg_put(s->g, cur_x, r.y + i, (const uint8_t*)txt + bi, adv, hit ? &mst : &base_st, 0, &clip, &cur_x)) {
                    JS_FreeCString(ctx, txt);
                    JS_ThrowOutOfMemory(ctx);
                    goto done;
                }
                bi += adv;
                cp_idx++;
            }
        } else {
            if (tui_put(s->g, r.x, r.y + i, (const uint8_t*)txt, tn, &base_st, &clip)) {
                JS_FreeCString(ctx, txt);
                JS_ThrowOutOfMemory(ctx);
                goto done;
            }
        }
        JS_FreeCString(ctx, txt);
    }
    ret = JS_UNDEFINED;
done:
    lv->borrow--;
    s->borrow--;
    return ret;
}

static int sf_draw_tb_row(cg_grid_t* g, cg_rect_t clip, int y, const tm_tb_t* tb, const tb_line_t* ln, uint32_t off, uint32_t len)
{
    const char* s = ln->text ? ln->text + off : "";
    ansi_style_t base = ln->has_style ? ln->style : (ansi_style_t){ 0 };
    if (!tb->has_filter && ln->nspans == 0)
        return tui_put(g, clip.x, y, (const uint8_t*)s, len, &base, &clip);
    {
        size_t pos = 0;
        int cur_x = clip.x;
        while (pos < len && cur_x < clip.x + clip.w) {
            size_t abs_p = (size_t)off + pos;
            ansi_style_t st = base;
            size_t run_end = len;
            size_t k;
            if (tb->has_filter && tb->has_hit_st && tb->needle_len > 0) {
                const char* found = (const char*)memmem(s + pos, len - pos, tb->needle, tb->needle_len);
                if (found == s + pos) {
                    st = tb->hit_st;
                    run_end = pos + tb->needle_len;
                    if (cg_put(g, cur_x, y, (const uint8_t*)(s + pos), run_end - pos, &st, 0, &clip, &cur_x))
                        return CG_E_NOMEM;
                    pos = run_end;
                    continue;
                } else if (found) {
                    size_t foff = (size_t)(found - s);
                    if (foff < run_end)
                        run_end = foff;
                }
            }
            for (k = 0; k < ln->nspans; k++) {
                size_t s0 = ln->spans[k].off, s1 = s0 + ln->spans[k].len;
                if (abs_p >= s0 && abs_p < s1) {
                    st = ln->spans[k].st;
                    if (s1 - (size_t)off < run_end)
                        run_end = s1 - (size_t)off;
                    break;
                } else if (s0 > abs_p && s0 - (size_t)off < run_end) {
                    run_end = s0 - (size_t)off;
                }
            }
            if (run_end <= pos)
                run_end = pos + 1;
            if (cg_put(g, cur_x, y, (const uint8_t*)(s + pos), run_end - pos, &st, 0, &clip, &cur_x))
                return CG_E_NOMEM;
            pos = run_end;
        }
    }
    return 0;
}

static JSValue sf_view(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_rect_t r;
    tm_tb_t* tb;
    tm_surface_t* s;
    size_t start, i;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.view: rect and buffer are required");
    if (tui_rect_arg(ctx, argv[0], "Surface.view", &r))
        return JS_EXCEPTION;
    tb = tb_of(ctx, argv[1]);
    if (!tb)
        return JS_EXCEPTION;
    s = sf_get(ctx, this_val, "Surface.view", NULL);
    if (!s)
        return JS_EXCEPTION;
    if (r.w <= 0 || r.h <= 0)
        return JS_UNDEFINED;
    if (tb_ensure_wrap(ctx, tb, r.w))
        return JS_EXCEPTION;
    if (tb->follow) {
        start = tb->nvrows > (size_t)r.h ? tb->nvrows - (size_t)r.h : 0;
        tb->scroll_offset = (int)start;
    } else {
        if (tb->scroll_offset < 0)
            tb->scroll_offset = 0;
        if (tb->nvrows > (size_t)r.h && (size_t)tb->scroll_offset > tb->nvrows - (size_t)r.h)
            tb->scroll_offset = (int)(tb->nvrows - (size_t)r.h);
        else if (tb->nvrows <= (size_t)r.h)
            tb->scroll_offset = 0;
        start = (size_t)tb->scroll_offset;
    }
    for (i = 0; i < (size_t)r.h && start + i < tb->nvrows; i++) {
        const tb_vrow_t* vr = &tb->vrows[start + i];
        const tb_line_t* ln = tb_at(tb, vr->line_idx);
        cg_rect_t clip = { r.x, r.y + (int)i, r.w, 1 };
        int rc;
        if (s->linear && sf_lin_push(s, ln->text ? ln->text + vr->off : "", vr->len))
            return JS_ThrowOutOfMemory(ctx);
        rc = sf_draw_tb_row(s->g, clip, r.y + (int)i, tb, ln, vr->off, vr->len);
        if (rc)
            return sf_err(ctx, "Surface.view", rc);
    }
    return JS_UNDEFINED;
}

static JSValue sf_input(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_rect_t r;
    le_t* ed;
    const char* prompt = NULL;
    size_t pn = 0;
    ansi_style_t st;
    tm_surface_t* s;
    le_view_t v;
    int pw = 0, rc;
    size_t top = 0, i;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.input: rect and editor are required");
    if (tui_rect_arg(ctx, argv[0], "Surface.input", &r))
        return JS_EXCEPTION;
    ed = tm_le_unwrap(ctx, argv[1]);
    if (!ed)
        return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        if (tm_text(ctx, argv[2], "Surface.input", "prompt", &prompt, &pn))
            return JS_EXCEPTION;
        pw = tui_display_width((const uint8_t*)prompt, pn);
    }
    if (tm_paint_arg(ctx, argc > 3 ? argv[3] : JS_UNDEFINED, "Surface.input", &st)) {
        JS_FreeCString(ctx, prompt);
        return JS_EXCEPTION;
    }
    s = sf_get(ctx, this_val, "Surface.input", NULL);
    if (!s) {
        JS_FreeCString(ctx, prompt);
        return JS_EXCEPTION;
    }
    if (r.w <= 0 || r.h <= 0) {
        JS_FreeCString(ctx, prompt);
        return JS_UNDEFINED;
    }
    if (pw >= r.w)
        pw = r.w > 1 ? r.w - 1 : 0;
    rc = le_render(ed, (size_t)r.w, (size_t)pw, &v);
    if (rc) {
        JS_FreeCString(ctx, prompt);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (v.cursor_row >= (size_t)r.h)
        top = v.cursor_row - (size_t)r.h + 1;
    if (prompt && pn > 0 && top == 0) {
        cg_rect_t pc = { r.x, r.y, pw, 1 };
        (void)tui_put(s->g, r.x, r.y, (const uint8_t*)prompt, pn, &st, &pc);
    }
    for (i = 0; i < (size_t)r.h && top + i < v.nrows; i++) {
        const le_row_t* row = &v.rows[top + i];
        int rx = (top + i == 0) ? r.x + pw : r.x;
        int rw = (top + i == 0) ? r.w - pw : r.w;
        cg_rect_t clip = { rx, r.y + (int)i, rw, 1 };
        if (rw > 0)
            (void)tui_put(s->g, rx, r.y + (int)i, v.text + row->doff, row->dlen, &st, &clip);
    }
    s->cx = r.x + (int)v.cursor_col;
    s->cy = r.y + (int)(v.cursor_row - top);
    s->has_cursor = 1;
    JS_FreeCString(ctx, prompt);
    return JS_UNDEFINED;
}

static JSValue sf_progress(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    cg_rect_t r;
    double frac;
    ansi_style_t st;
    tm_surface_t* s;
    int rc;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.progress: rect and fraction are required");
    if (tui_rect_arg(ctx, argv[0], "Surface.progress", &r))
        return JS_EXCEPTION;
    if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &frac, argv[1]))
        return JS_ThrowTypeError(ctx, "dyna:term Surface.progress: fraction must be a number");
    if (!isfinite(frac))
        return JS_ThrowRangeError(ctx, "dyna:term Surface.progress: fraction must be a finite number");
    if (tm_paint_arg(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, "Surface.progress", &st))
        return JS_EXCEPTION;
    s = sf_get(ctx, this_val, "Surface.progress", NULL);
    if (!s)
        return JS_EXCEPTION;
    if (s->linear) {
        char buf[32];
        double cl = frac < 0.0 ? 0.0 : (frac > 1.0 ? 1.0 : frac);
        int n = snprintf(buf, sizeof buf, "%d%%", (int)floor(cl * 100.0 + 0.5));
        if (n > 0 && sf_lin_push(s, buf, (size_t)n))
            return JS_ThrowOutOfMemory(ctx);
    }
    rc = tui_draw_progress(s->g, r, frac, &st);
    return rc ? sf_err(ctx, "Surface.progress", rc) : JS_UNDEFINED;
}

static JSValue sf_spinner(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const FRAMES[] = { "\xE2\xA0\x8B", "\xE2\xA0\x99", "\xE2\xA0\xB9", "\xE2\xA0\xB8", "\xE2\xA0\xBC", "\xE2\xA0\xB4", "\xE2\xA0\xA6", "\xE2\xA0\xA7", "\xE2\xA0\x87", "\xE2\xA0\x8F" };
    int x, y, tick, rc;
    ansi_style_t st;
    tm_surface_t* s;
    const char* f;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.spinner: x, y and tick are required");
    if (tm_int(ctx, argv[0], "Surface.spinner", "x", -CG_POS_MAX, CG_POS_MAX, &x) || tm_int(ctx, argv[1], "Surface.spinner", "y", -CG_POS_MAX, CG_POS_MAX, &y) || tm_int(ctx, argv[2], "Surface.spinner", "tick", 0, INT32_MAX, &tick))
        return JS_EXCEPTION;
    if (tm_paint_arg(ctx, argc > 3 ? argv[3] : JS_UNDEFINED, "Surface.spinner", &st))
        return JS_EXCEPTION;
    s = sf_get(ctx, this_val, "Surface.spinner", NULL);
    if (!s)
        return JS_EXCEPTION;
    f = FRAMES[(unsigned)tick % countof(FRAMES)];
    rc = tui_put(s->g, x, y, (const uint8_t*)f, strlen(f), &st, NULL);
    return rc ? sf_err(ctx, "Surface.spinner", rc) : JS_UNDEFINED;
}

static JSValue sf_cursor(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int x, y;
    tm_surface_t* s;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term Surface.cursor: x and y are required");
    if (tm_int(ctx, argv[0], "Surface.cursor", "x", 0, CG_POS_MAX, &x) || tm_int(ctx, argv[1], "Surface.cursor", "y", 0, CG_POS_MAX, &y))
        return JS_EXCEPTION;
    s = sf_get(ctx, this_val, "Surface.cursor", NULL);
    if (!s)
        return JS_EXCEPTION;
    s->cx = x;
    s->cy = y;
    s->has_cursor = 1;
    return JS_UNDEFINED;
}

static int style_eq(const ansi_style_t* a, const ansi_style_t* b)
{
    return memcmp(a, b, sizeof *a) == 0;
}

static JSValue sf_to_string(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "profile", "trimEnd" };
    JSValue p[2] = { JS_UNDEFINED, JS_UNDEFINED };
    ansi_profile_t pr;
    int trim = 0;
    tm_surface_t* s;
    dyn_sb_t sb = { 0 };
    pr.depth = ANSI_DEPTH_TRUE;
    pr.caps = ANSI_CAP_MODERN;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (dyn_opts_bag(ctx, argc, argv, 0, keys, 2, "dyna:term Surface.toString"))
            return JS_EXCEPTION;
        if (tm_prop(ctx, argv[0], keys[0], &p[0]) || tm_prop(ctx, argv[0], keys[1], &p[1])) {
            JS_FreeValue(ctx, p[0]);
            JS_FreeValue(ctx, p[1]);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(p[0]) && tm_profile_arg(ctx, p[0], "Surface.toString", &pr)) {
            JS_FreeValue(ctx, p[0]);
            JS_FreeValue(ctx, p[1]);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(p[1]) && tm_bool(ctx, p[1], "Surface.toString", "trimEnd", &trim)) {
            JS_FreeValue(ctx, p[0]);
            JS_FreeValue(ctx, p[1]);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, p[0]);
        JS_FreeValue(ctx, p[1]);
    }
    s = sf_get(ctx, this_val, "Surface.toString", NULL);
    if (!s)
        return JS_EXCEPTION;
    if (s->linear) {
        size_t i;
        for (i = 0; i < s->lin_n && !sb.oom; i++) {
            if (i > 0)
                dyn_sb_putc(&sb, '\n');
            dyn_sb_put(&sb, s->lin[i], strlen(s->lin[i]));
        }
    } else {
        int w = cg_width(s->g), h = cg_height(s->g), y, x;
        ansi_style_t empty;
        memset(&empty, 0, sizeof empty);
        for (y = 0; y < h && !sb.oom; y++) {
            int last_x = w;
            ansi_style_t pen = empty;
            if (y > 0)
                dyn_sb_putc(&sb, '\n');
            if (trim) {
                while (last_x > 0) {
                    cg_view_t v;
                    if (cg_get(s->g, last_x - 1, y, &v) == 0 && v.width == 1 && v.len == 1 && v.text[0] == ' ' && style_eq(&v.style, &empty))
                        last_x--;
                    else
                        break;
                }
            }
            for (x = 0; x < last_x && !sb.oom; x++) {
                cg_view_t v;
                if (cg_get(s->g, x, y, &v))
                    continue;
                if (v.width == 0)
                    continue;
                if (pr.depth > 0 && !style_eq(&v.style, &pen)) {
                    char seq[128];
                    ptrdiff_t sn = ansi_sgr(seq, sizeof seq, &v.style, pr);
                    if (sn > 0)
                        dyn_sb_put(&sb, seq, (size_t)sn);
                    pen = v.style;
                }
                dyn_sb_put(&sb, (const char*)v.text, v.len);
            }
            if (pr.depth > 0 && !style_eq(&pen, &empty))
                dyn_sb_put(&sb, "\x1b[0m", 4);
        }
    }
    if (sb.oom) {
        dyn_sb_free(&sb);
        return JS_ThrowOutOfMemory(ctx);
    }
    {
        JSValue r = dyn_utf8_lossy_string(ctx, (const uint8_t*)(sb.p ? sb.p : ""), sb.n);
        dyn_sb_free(&sb);
        return r;
    }
}

static const JSCFunctionListEntry tm_surface_proto[] = {
    JS_CFUNC_DEF("clear", 0, sf_clear),
    JS_CFUNC_DEF("resize", 2, sf_resize),
    JS_CFUNC_DEF("fill", 2, sf_fill),
    JS_CFUNC_DEF("text", 3, sf_text),
    JS_CFUNC_DEF("paragraph", 2, sf_paragraph),
    JS_CFUNC_DEF("box", 1, sf_box),
    JS_CFUNC_DEF("table", 3, sf_table),
    JS_CFUNC_DEF("list", 3, sf_list),
    JS_CFUNC_DEF("view", 2, sf_view),
    JS_CFUNC_DEF("input", 2, sf_input),
    JS_CFUNC_DEF("progress", 2, sf_progress),
    JS_CFUNC_DEF("spinner", 3, sf_spinner),
    JS_CFUNC_DEF("cursor", 2, sf_cursor),
    JS_CFUNC_DEF("toString", 0, sf_to_string),
    JS_CGETSET_MAGIC_DEF("width", sf_dim_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("height", sf_dim_get, NULL, 1),
};

static JSValue app_n_isatty(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd = 1;
    (void)this_val;
    if (argc > 0 && tm_int(ctx, argv[0], "App.isatty", "fd", 0, 1024, &fd))
        return JS_EXCEPTION;
    return JS_NewBool(ctx, isatty(fd) != 0);
}

static JSValue app_n_write_stdout(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s = NULL;
    size_t n = 0, off = 0;
    (void)this_val;
    if (argc < 1 || tm_text(ctx, argv[0], "App.writeStdout", "text", &s, &n))
        return JS_EXCEPTION;
    while (off < n) {
        ssize_t w = write(1, s + off, n - off);
        if (w <= 0)
            break;
        off += (size_t)w;
    }
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue app_n_surface_lines(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_surface_t* s;
    JSValue arr;
    size_t i;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term App.surfaceLines: surface is required");
    s = sf_get(ctx, argv[0], "App.surfaceLines", NULL);
    if (!s)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < s->lin_n; i++) {
        JSValue ls = JS_NewString(ctx, s->lin[i]);
        if (JS_IsException(ls) || JS_SetPropertyUint32(ctx, arr, (uint32_t)i, ls) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue app_n_is_tty(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return JS_NewBool(ctx, argc > 0 && tm_tty_is(argv[0]));
}

static JSValue app_load_ctor(JSContext* ctx)
{
    JSValue mod, ev, ns, init, native, ctor;
    JSModuleDef* m;
    mod = tm_eval_module(ctx, tm_app_driver_src, "<dyna:term app>");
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
    if (JS_SetPropertyStr(ctx, native, "isatty", JS_NewCFunction(ctx, app_n_isatty, "isatty", 1)) < 0 || JS_SetPropertyStr(ctx, native, "writeStdout", JS_NewCFunction(ctx, app_n_write_stdout, "writeStdout", 1)) < 0 || JS_SetPropertyStr(ctx, native, "surfaceLines", JS_NewCFunction(ctx, app_n_surface_lines, "surfaceLines", 1)) < 0 || JS_SetPropertyStr(ctx, native, "isTty", JS_NewCFunction(ctx, app_n_is_tty, "isTty", 1)) < 0) {
        JS_FreeValue(ctx, init);
        JS_FreeValue(ctx, native);
        return JS_EXCEPTION;
    }
    ctor = JS_Call(ctx, init, JS_UNDEFINED, 1, (JSValueConst*)&native);
    JS_FreeValue(ctx, init);
    JS_FreeValue(ctx, native);
    return ctor;
}

int tm_tui_declare(JSContext* ctx, JSModuleDef* m)
{
    (void)ctx;
    if (JS_AddModuleExport(ctx, m, "Surface") < 0)
        return -1;
    if (JS_AddModuleExport(ctx, m, "TableView") < 0)
        return -1;
    if (JS_AddModuleExport(ctx, m, "ListView") < 0)
        return -1;
    if (JS_AddModuleExport(ctx, m, "TextBuffer") < 0)
        return -1;
    return JS_AddModuleExport(ctx, m, "App");
}

static int export_ctor(JSContext* ctx, JSModuleDef* m, JSClassID* id, const JSClassDef* def, const JSCFunctionListEntry* proto, int nproto, JSCFunction* ctor_fn, const char* name, int nargs, int is_res)
{
    JSValue holder = JS_NewObject(ctx), ctor;
    if (JS_IsException(holder))
        return -1;
    if (dyn_register_target_class(ctx, holder, id, def, proto, nproto, ctor_fn, nargs, name, is_res) < 0) {
        JS_FreeValue(ctx, holder);
        return -1;
    }
    ctor = JS_GetPropertyStr(ctx, holder, name);
    JS_FreeValue(ctx, holder);
    if (JS_IsException(ctor))
        return -1;
    return JS_SetModuleExport(ctx, m, name, ctor);
}

int tm_tui_export(JSContext* ctx, JSModuleDef* m)
{
    JSValue app_ctor;
    if (export_ctor(ctx, m, &tm_surface_class_id, &tm_surface_class, tm_surface_proto, (int)countof(tm_surface_proto), sf_ctor, "Surface", 2, 1) < 0)
        return -1;
    if (export_ctor(ctx, m, &tm_tv_class_id, &tm_tv_class, tm_tv_proto, (int)countof(tm_tv_proto), tv_ctor, "TableView", 1, 0) < 0)
        return -1;
    if (export_ctor(ctx, m, &tm_lv_class_id, &tm_lv_class, tm_lv_proto, (int)countof(tm_lv_proto), lv_ctor, "ListView", 0, 0) < 0)
        return -1;
    if (export_ctor(ctx, m, &tm_tb_class_id, &tm_tb_class, tm_tb_proto, (int)countof(tm_tb_proto), tb_ctor, "TextBuffer", 0, 1) < 0)
        return -1;
    app_ctor = app_load_ctor(ctx);
    if (JS_IsException(app_ctor))
        return -1;
    return JS_SetModuleExport(ctx, m, "App", app_ctor);
}

#endif
