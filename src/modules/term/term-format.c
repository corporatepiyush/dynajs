#include <time.h>

#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

#include "core/dyn-termfmt.h"
#include "core/dyn-prompt.h"

#define TF_OFFLOAD_MIN ((size_t)64 << 10)
#define TF_LIMIT_MAX 65536
#define TF_SAFE_INT 9007199254740991.0

typedef struct {
    dyn_sb_t arena;
    tf_cell_t* cells;
    size_t n, cap;
    ansi_style_t* styles;
    size_t ns, capns;
} tf_col_in_t;

static JSValue tf_err(JSContext* ctx, const char* fn, int rc)
{
    if (rc == TF_E_INTR)
        return JS_EXCEPTION;
    if (rc == TF_E_NOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc == TF_E_BIG)
        return JS_ThrowRangeError(ctx, "dyna:term %s: input or output too large", fn);
    return JS_ThrowRangeError(ctx, "dyna:term %s: argument out of range", fn);
}

static int tf_poll(void* ud)
{
    return JS_CheckInterrupt((JSContext*)ud) != 0;
}

static tf_poll_t tf_poll_on(JSContext* ctx, int offloaded)
{
    tf_poll_t p = { offloaded ? NULL : tf_poll, ctx };
    return p;
}

static int tf_grow(JSContext* ctx, void** p, size_t* cap, size_t need, size_t el)
{
    size_t nc;
    void* np;
    if (need <= *cap)
        return 0;
    nc = *cap ? *cap : 16;
    while (nc < need)
        nc *= 2;
    np = dyn_nat_realloc(*p, nc * el);
    if (!np) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    *p = np;
    *cap = nc;
    return 0;
}

static void tf_in_free(tf_col_in_t* in)
{
    dyn_sb_free(&in->arena);
    dyn_nat_free(in->cells);
    dyn_nat_free(in->styles);
}

static int tf_enum(JSContext* ctx, JSValueConst v, const char* fn, const char* what, const char* const* names, int n, int* out)
{
    const char* s;
    size_t len;
    int k;
    if (tm_text(ctx, v, fn, what, &s, &len))
        return -1;
    for (k = 0; k < n; k++)
        if (strlen(names[k]) == len && !memcmp(names[k], s, len)) {
            *out = k;
            JS_FreeCString(ctx, s);
            return 0;
        }
    JS_FreeCString(ctx, s);
    JS_ThrowRangeError(ctx, "dyna:term %s: unknown %s", fn, what);
    return -1;
}

static int tf_num(JSContext* ctx, JSValueConst v, const char* fn, const char* what, double lo, double hi, double* out)
{
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: %s must be a number", fn, what);
        return -1;
    }
    if (JS_ToFloat64(ctx, out, v))
        return -1;
    if (!(*out >= lo && *out <= hi) || *out != floor(*out)) {
        JS_ThrowRangeError(ctx, "dyna:term %s: %s must be an integer %.0f..%.0f", fn, what, lo, hi);
        return -1;
    }
    return 0;
}

static int tf_length(JSContext* ctx, JSValueConst arr, const char* fn, const char* what, size_t max, size_t* n)
{
    JSValue v = JS_GetPropertyStr(ctx, arr, "length");
    double d;
    int rc;
    if (JS_IsException(v))
        return -1;
    rc = tf_num(ctx, v, fn, what, 0, TF_SAFE_INT, &d);
    JS_FreeValue(ctx, v);
    if (rc)
        return -1;
    if (d > (double)max) {
        JS_ThrowRangeError(ctx, "dyna:term %s: more than %zu %s", fn, max, what);
        return -1;
    }
    *n = (size_t)d;
    return 0;
}

static int tf_style(JSContext* ctx, tf_col_in_t* in, JSValueConst v, const char* fn, int32_t* out)
{
    ansi_style_t st;
    *out = -1;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (tm_style_arg(ctx, v, fn, &st))
        return -1;
    if (tf_grow(ctx, (void**)&in->styles, &in->capns, in->ns + 1, sizeof *in->styles))
        return -1;
    in->styles[in->ns] = st;
    *out = (int32_t)in->ns++;
    return 0;
}

typedef struct {
    uint64_t row;
    size_t col;
    int head;
} tf_at_t;

static int tf_put_text(JSContext* ctx, tf_col_in_t* in, JSValueConst v, const char* fn, tf_at_t at, tf_cell_t* c)
{
    const char* s;
    size_t n;
    if (!JS_IsString(v) && !(!at.head && JS_IsNumber(v))) {
        if (at.head)
            JS_ThrowTypeError(ctx, "dyna:term %s: head[%zu] must be a string or { text, style }", fn, at.col);
        else
            JS_ThrowTypeError(ctx, "dyna:term %s: cell (%llu, %zu) must be a string, a number or { text, style }", fn, (unsigned long long)at.row, at.col);
        return -1;
    }
    s = JS_ToCStringLenUTF8(ctx, &n, v);
    if (!s)
        return -1;
    if (n > TM_TEXT_MAX || n > TF_TEXT_MAX - in->arena.n) {
        JS_FreeCString(ctx, s);
        JS_ThrowRangeError(ctx, "dyna:term %s: text too large", fn);
        return -1;
    }
    c->off = in->arena.n;
    c->n = (uint32_t)n;
    dyn_sb_put(&in->arena, s, n);
    JS_FreeCString(ctx, s);
    if (in->arena.oom) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static int tf_cell(JSContext* ctx, tf_col_in_t* in, JSValueConst v, const char* fn, tf_at_t at)
{
    static const char* const keys[] = { "text", "style" };
    tf_cell_t c = { 0, 0, -1 };
    int rc = 0;
    if (JS_IsObject(v) && !JS_IsFunction(ctx, v) && !JS_IsArray(ctx, v)) {
        JSValue t, s;
        if (dyn_opts_strict(ctx, v, keys, 2) || tm_prop(ctx, v, "text", &t))
            return -1;
        if (tm_prop(ctx, v, "style", &s)) {
            JS_FreeValue(ctx, t);
            return -1;
        }
        rc = tf_put_text(ctx, in, t, fn, at, &c);
        if (!rc)
            rc = tf_style(ctx, in, s, fn, &c.style);
        JS_FreeValue(ctx, t);
        JS_FreeValue(ctx, s);
    } else
        rc = tf_put_text(ctx, in, v, fn, at, &c);
    if (rc || tf_grow(ctx, (void**)&in->cells, &in->cap, in->n + 1, sizeof *in->cells))
        return -1;
    in->cells[in->n++] = c;
    return 0;
}

static int tf_list(JSContext* ctx, tf_col_in_t* in, JSValueConst arr, const char* fn, tf_at_t at, size_t* count)
{
    size_t i, n;
    if (!JS_IsArray(ctx, arr)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: head must be an array", fn);
        return -1;
    }
    if (tf_length(ctx, arr, fn, "columns", TF_COLS_MAX, &n))
        return -1;
    for (i = 0; i < n; i++) {
        JSValue v = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        int rc;
        if (JS_IsException(v))
            return -1;
        if (in->n >= TF_CELLS_MAX) {
            JS_FreeValue(ctx, v);
            JS_ThrowRangeError(ctx, "dyna:term %s: too many cells", fn);
            return -1;
        }
        at.col = i;
        rc = tf_cell(ctx, in, v, fn, at);
        JS_FreeValue(ctx, v);
        if (rc)
            return -1;
    }
    *count = n;
    return 0;
}

static const char* const TF_ALIGN[] = { "left", "right", "center" };
static const char* const TF_BORDER[] = { "simple", "none", "ascii", "unicode", "rounded", "heavy", "double" };
static const char* const TF_OVERFLOW[] = { "wrap", "truncate" };

typedef struct {
    JSValue head, columns, align, row, headStyle, profile;
    double offset, limit, count;
    int border, row_sep, wrap, a11y, virt;
    uint32_t width;
} tf_opts_t;

static void tf_opts_free(JSContext* ctx, tf_opts_t* o)
{
    JS_FreeValue(ctx, o->head);
    JS_FreeValue(ctx, o->columns);
    JS_FreeValue(ctx, o->align);
    JS_FreeValue(ctx, o->row);
    JS_FreeValue(ctx, o->headStyle);
    JS_FreeValue(ctx, o->profile);
}

static int tf_read_opts(JSContext* ctx, JSValueConst v, tf_opts_t* o)
{
    static const char* const keys[] = { "head", "columns", "align", "border", "rowSeparators", "width", "overflow", "offset", "limit", "headStyle", "profile", "a11y" };
    JSValue p[12];
    const char* fn = "format.table";
    int k, rc = 0, b;
    double d;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: options must be an object", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, (int)countof(keys)))
        return -1;
    for (k = 0; k < (int)countof(keys); k++)
        if (tm_prop(ctx, v, keys[k], &p[k])) {
            while (k--)
                JS_FreeValue(ctx, p[k]);
            return -1;
        }
    o->head = p[0];
    o->columns = p[1];
    o->align = p[2];
    o->headStyle = p[9];
    o->profile = p[10];
    if (!JS_IsUndefined(p[3]))
        rc = tf_enum(ctx, p[3], fn, "border", TF_BORDER, 7, &o->border);
    if (!rc && !JS_IsUndefined(p[4]))
        rc = tm_bool(ctx, p[4], fn, "rowSeparators", &o->row_sep);
    if (!rc && !JS_IsUndefined(p[5])) {
        rc = tf_num(ctx, p[5], fn, "width", 1, TF_WIDTH_MAX, &d);
        if (!rc)
            o->width = (uint32_t)d;
    }
    if (!rc && !JS_IsUndefined(p[6])) {
        rc = tf_enum(ctx, p[6], fn, "overflow", TF_OVERFLOW, 2, &b);
        o->wrap = !rc && b == 0;
    }
    if (!rc && !JS_IsUndefined(p[7]))
        rc = tf_num(ctx, p[7], fn, "offset", 0, TF_SAFE_INT, &o->offset);
    if (!rc && !JS_IsUndefined(p[8]))
        rc = tf_num(ctx, p[8], fn, "limit", 0, TF_SAFE_INT, &o->limit);
    if (!rc && !JS_IsUndefined(p[11]))
        rc = tm_bool(ctx, p[11], fn, "a11y", &o->a11y);
    for (k = 3; k < 9; k++)
        JS_FreeValue(ctx, p[k]);
    JS_FreeValue(ctx, p[11]);
    return rc;
}

static int tf_virtual(JSContext* ctx, JSValueConst v, tf_opts_t* o)
{
    static const char* const keys[] = { "count", "row" };
    const char* fn = "format.table";
    JSValue c;
    int rc;
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: rows must be an array or { count, row }", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, 2) || tm_prop(ctx, v, "count", &c))
        return -1;
    rc = tf_num(ctx, c, fn, "rows.count", 0, TF_SAFE_INT, &o->count);
    JS_FreeValue(ctx, c);
    if (rc || tm_prop(ctx, v, "row", &o->row))
        return -1;
    if (!JS_IsFunction(ctx, o->row)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: rows.row must be a function", fn);
        return -1;
    }
    if (o->limit < 0 || o->limit > TF_LIMIT_MAX) {
        JS_ThrowRangeError(ctx, "dyna:term %s: virtual rows need a limit 0..%d", fn, TF_LIMIT_MAX);
        return -1;
    }
    o->virt = 1;
    return 0;
}

static int tf_cols(JSContext* ctx, tf_col_in_t* in, tf_opts_t* o, tf_col_t* cols, size_t nalign, size_t ncolumns)
{
    static const char* const keys[] = { "align", "width", "minWidth", "maxWidth", "style" };
    const char* fn = "format.table";
    size_t j;
    for (j = 0; j < nalign; j++) {
        JSValue v = JS_GetPropertyUint32(ctx, o->align, (uint32_t)j);
        int a, rc;
        if (JS_IsException(v))
            return -1;
        rc = tf_enum(ctx, v, fn, "alignment", TF_ALIGN, 3, &a);
        JS_FreeValue(ctx, v);
        if (rc)
            return -1;
        cols[j].align = (uint8_t)a;
    }
    for (j = 0; j < ncolumns; j++) {
        JSValue c = JS_GetPropertyUint32(ctx, o->columns, (uint32_t)j), p[5];
        double d;
        int k, rc = 0, a;
        if (JS_IsException(c))
            return -1;
        if (JS_IsUndefined(c) || JS_IsNull(c))
            continue;
        if (!JS_IsObject(c) || JS_IsFunction(ctx, c)) {
            JS_FreeValue(ctx, c);
            JS_ThrowTypeError(ctx, "dyna:term %s: columns entries must be objects", fn);
            return -1;
        }
        if (dyn_opts_strict(ctx, c, keys, 5)) {
            JS_FreeValue(ctx, c);
            return -1;
        }
        for (k = 0; k < 5; k++)
            if (tm_prop(ctx, c, keys[k], &p[k])) {
                while (k--)
                    JS_FreeValue(ctx, p[k]);
                JS_FreeValue(ctx, c);
                return -1;
            }
        JS_FreeValue(ctx, c);
        if (!JS_IsUndefined(p[0])) {
            rc = tf_enum(ctx, p[0], fn, "alignment", TF_ALIGN, 3, &a);
            if (!rc)
                cols[j].align = (uint8_t)a;
        }
        for (k = 1; k < 4 && !rc; k++) {
            if (JS_IsUndefined(p[k]))
                continue;
            rc = tf_num(ctx, p[k], fn, keys[k], 1, TF_WIDTH_MAX, &d);
            if (!rc) {
                if (k == 1)
                    cols[j].width = (uint32_t)d;
                else if (k == 2)
                    cols[j].min = (uint32_t)d;
                else
                    cols[j].max = (uint32_t)d;
            }
        }
        if (!rc && cols[j].max && cols[j].min > cols[j].max) {
            JS_ThrowRangeError(ctx, "dyna:term %s: minWidth exceeds maxWidth", fn);
            rc = -1;
        }
        if (!rc)
            rc = tf_style(ctx, in, p[4], fn, &cols[j].style);
        for (k = 0; k < 5; k++)
            JS_FreeValue(ctx, p[k]);
        if (rc)
            return -1;
    }
    return 0;
}

static int tf_opt_len(JSContext* ctx, JSValueConst v, const char* what, size_t* n)
{
    *n = 0;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (!JS_IsArray(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term format.table: %s must be an array", what);
        return -1;
    }
    return tf_length(ctx, v, "format.table", what, TF_COLS_MAX, n);
}

typedef struct {
    size_t* at;
    size_t nrows, cap_at;
    size_t ncols;
} tf_rows_t;

static int tf_read_rows(JSContext* ctx, tf_col_in_t* in, JSValueConst rows, tf_opts_t* o, tf_rows_t* r)
{
    const char* fn = "format.table";
    size_t len = 0, i, count;
    double end, total;
    if (o->virt)
        total = o->count;
    else {
        if (tf_length(ctx, rows, fn, "rows", TF_CELLS_MAX, &len))
            return -1;
        total = (double)len;
    }
    end = o->limit >= 0 && total - o->offset > o->limit ? o->offset + o->limit : total;
    count = end > o->offset ? (size_t)(end - o->offset) : 0;
    if (count > TF_CELLS_MAX) {
        JS_ThrowRangeError(ctx, "dyna:term %s: too many rows", fn);
        return -1;
    }
    for (i = 0; i < count; i++) {
        JSValue row;
        size_t n;
        int rc;
        if (!(i & 1023) && JS_CheckInterrupt(ctx))
            return -1;
        if (o->virt) {
            JSValue idx = JS_NewInt64(ctx, (int64_t)o->offset + (int64_t)i);
            row = JS_Call(ctx, o->row, rows, 1, &idx);
            JS_FreeValue(ctx, idx);
        } else
            row = JS_GetPropertyUint32(ctx, rows, (uint32_t)((size_t)o->offset + i));
        if (JS_IsException(row))
            return -1;
        if (tf_grow(ctx, (void**)&r->at, &r->cap_at, i + 2, sizeof *r->at)) {
            JS_FreeValue(ctx, row);
            return -1;
        }
        r->at[i] = in->n;
        if (!JS_IsArray(ctx, row)) {
            JS_FreeValue(ctx, row);
            JS_ThrowTypeError(ctx, "dyna:term %s: row %llu must be an array", fn, (unsigned long long)o->offset + i);
            return -1;
        }
        {
            tf_at_t at = { (uint64_t)o->offset + i, 0, 0 };
            rc = tf_list(ctx, in, row, fn, at, &n);
        }
        JS_FreeValue(ctx, row);
        if (rc)
            return -1;
        r->at[i + 1] = in->n;
        if (n > r->ncols)
            r->ncols = n;
    }
    r->nrows = count;
    return 0;
}

static JSValue format_table(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* fn = "format.table";
    tf_opts_t o = { JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, JS_UNDEFINED, 0, -1, 0, TF_B_SIMPLE, 0, 1, -1, 0, 0 };
    tf_col_in_t in;
    tf_rows_t r;
    tf_table_t t;
    tf_col_t* cols = NULL;
    tf_cell_t *grid = NULL, *head = NULL;
    dyn_sb_t out;
    JSValue ret = JS_EXCEPTION;
    size_t nhead = 0, nalign, ncolumns, ncols, i, j, hn = 0;
    int rc, live;
    int32_t hstyle = -1;
    (void)this_val;
    memset(&in, 0, sizeof in);
    memset(&r, 0, sizeof r);
    dyn_sb_init(&in.arena);
    dyn_sb_init(&out);
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term %s: rows must be an array or { count, row }", fn);
    if (tf_read_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &o))
        goto done;
    if (!JS_IsArray(ctx, argv[0]) && tf_virtual(ctx, argv[0], &o))
        goto done;
    if (!JS_IsUndefined(o.head) && !JS_IsNull(o.head)) {
        tf_at_t at = { 0, 0, 1 };
        if (tf_list(ctx, &in, o.head, fn, at, &nhead))
            goto done;
        hn = nhead;
    }
    if (tf_opt_len(ctx, o.align, "align", &nalign) || tf_opt_len(ctx, o.columns, "columns", &ncolumns))
        goto done;
    if (tf_style(ctx, &in, o.headStyle, fn, &hstyle))
        goto done;
    r.cap_at = 0;
    if (tf_read_rows(ctx, &in, argv[0], &o, &r))
        goto done;
    ncols = r.ncols > hn ? r.ncols : hn;
    if (o.virt) {
        ncols = ncols > nalign ? ncols : nalign;
        ncols = ncols > ncolumns ? ncols : ncolumns;
    } else if (ncols && (nalign > ncols || ncolumns > ncols)) {
        JS_ThrowRangeError(ctx, "dyna:term %s: %zu align/columns entries for %zu columns", fn, nalign > ncolumns ? nalign : ncolumns, ncols);
        goto done;
    }
    if (!ncols) {
        ret = JS_NewString(ctx, "");
        goto done;
    }
    if (r.nrows > TF_CELLS_MAX / ncols) {
        JS_ThrowRangeError(ctx, "dyna:term %s: too many cells", fn);
        goto done;
    }
    cols = (tf_col_t*)dyn_nat_calloc(ncols, sizeof *cols);
    grid = (tf_cell_t*)dyn_nat_calloc(r.nrows ? r.nrows * ncols : 1, sizeof *grid);
    head = (tf_cell_t*)dyn_nat_calloc(ncols, sizeof *head);
    if (!cols || !grid || !head) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    for (j = 0; j < ncols; j++) {
        cols[j].style = -1;
        head[j].style = -1;
    }
    if (tf_cols(ctx, &in, &o, cols, nalign, ncolumns))
        goto done;
    for (j = 0; j < nhead; j++)
        head[j] = in.cells[j];
    for (i = 0; i < r.nrows; i++) {
        size_t a = r.at[i], b = r.at[i + 1];
        for (j = 0; j < ncols; j++) {
            tf_cell_t* g = &grid[i * ncols + j];
            if (a + j < b)
                *g = in.cells[a + j];
            else
                g->style = -1;
        }
    }
    memset(&t, 0, sizeof t);
    if (o.a11y < 0)
        o.a11y = tm_a11y_now(NULL);
    if (JS_IsUndefined(o.profile) || JS_IsNull(o.profile)) {
        t.profile.depth = pr_color_resolve(getenv("NO_COLOR"), getenv("TERM")) ? ANSI_DEPTH_TRUE : ANSI_DEPTH_NONE;
        t.profile.caps = ANSI_CAP_MODERN;
    } else if (tm_profile_arg(ctx, o.profile, fn, &t.profile))
        goto done;
    t.text = in.arena.p ? in.arena.p : "";
    t.head = hn ? head : NULL;
    t.cells = grid;
    t.cols = cols;
    t.styles = in.styles;
    t.nrows = r.nrows;
    t.ncols = ncols;
    t.first = (uint64_t)o.offset;
    t.head_style = hstyle;
    t.width = o.width;
    t.border = (uint8_t)o.border;
    t.row_sep = (uint8_t)o.row_sep;
    t.wrap = (uint8_t)o.wrap;
    t.a11y = (uint8_t)o.a11y;
    live = dyn_fiber_any() && in.arena.n + r.nrows * ncols * 8 >= TF_OFFLOAD_MIN && dyn_fiber_can_offload_slow();
    t.poll = tf_poll_on(ctx, live);
    rc = DYN_OFFLOAD_CPU_IF(live, tf_table(&t, &out));
    ret = rc ? tf_err(ctx, fn, rc) : JS_NewStringLen(ctx, out.p ? out.p : "", out.n);
done:
    tf_in_free(&in);
    tf_opts_free(ctx, &o);
    dyn_nat_free(r.at);
    dyn_nat_free(cols);
    dyn_nat_free(grid);
    dyn_nat_free(head);
    dyn_sb_free(&out);
    return ret;
}

static const char* const TF_JUST[] = { "left", "right", "center", "justify" };
static const char* const TF_ALGO[] = { "greedy", "optimal" };

typedef struct {
    dyn_sb_t text;
    size_t* end;
    size_t n, cap;
} tf_out_lines_t;

static int tf_collect(void* ud, const char* s, size_t n)
{
    tf_out_lines_t* l = (tf_out_lines_t*)ud;
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 16;
        size_t* e = (size_t*)realloc(l->end, nc * sizeof *e);
        if (!e)
            return TF_E_NOMEM;
        l->end = e;
        l->cap = nc;
    }
    dyn_sb_put(&l->text, s, n);
    l->end[l->n++] = l->text.n;
    return l->text.oom ? TF_E_NOMEM : 0;
}

static int tf_bag(JSContext* ctx, JSValueConst v, const char* fn, const char* const* keys, int nk, JSValue* p)
{
    int k;
    for (k = 0; k < nk; k++)
        p[k] = JS_UNDEFINED;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: options must be an object", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, nk))
        return -1;
    for (k = 0; k < nk; k++)
        if (tm_prop(ctx, v, keys[k], &p[k])) {
            p[k] = JS_UNDEFINED;
            while (k--)
                JS_FreeValue(ctx, p[k]);
            for (k = 0; k < nk; k++)
                p[k] = JS_UNDEFINED;
            return -1;
        }
    return 0;
}

static void tf_bag_free(JSContext* ctx, JSValue* p, int nk)
{
    int k;
    for (k = 0; k < nk; k++)
        JS_FreeValue(ctx, p[k]);
}

static int tf_profile(JSContext* ctx, JSValueConst v, const char* fn, ansi_profile_t* pr)
{
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        pr->depth = pr_color_resolve(getenv("NO_COLOR"), getenv("TERM")) ? ANSI_DEPTH_TRUE : ANSI_DEPTH_NONE;
        pr->caps = ANSI_CAP_MODERN;
        return 0;
    }
    return tm_profile_arg(ctx, v, fn, pr);
}

static JSValue format_wrap(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "align", "algorithm", "hard", "indent", "hangingIndent" };
    const char *fn = "format.wrap", *s = NULL;
    JSValue p[5], ret = JS_EXCEPTION;
    tf_wrap_t o;
    tf_out_lines_t l;
    size_t n = 0, i, at;
    double width = 0, d;
    int a, rc = 0, live;
    (void)this_val;
    memset(&o, 0, sizeof o);
    memset(&l, 0, sizeof l);
    dyn_sb_init(&l.text);
    for (a = 0; a < 5; a++)
        p[a] = JS_UNDEFINED;
    o.hard = 1;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term %s: text and width are required", fn);
    if (tm_text(ctx, argv[0], fn, "text", &s, &n))
        return JS_EXCEPTION;
    if (tf_num(ctx, argv[1], fn, "width", 1, TF_WIDTH_MAX, &width) || tf_bag(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, fn, keys, 5, p))
        goto done;
    o.width = (uint32_t)width;
    if (!JS_IsUndefined(p[0])) {
        if (tf_enum(ctx, p[0], fn, "align", TF_JUST, 4, &a))
            goto done;
        o.align = (uint8_t)a;
    }
    if (!JS_IsUndefined(p[1])) {
        if (tf_enum(ctx, p[1], fn, "algorithm", TF_ALGO, 2, &a))
            goto done;
        o.optimal = (uint8_t)a;
    }
    if (!JS_IsUndefined(p[2])) {
        if (tm_bool(ctx, p[2], fn, "hard", &a))
            goto done;
        o.hard = (uint8_t)a;
    }
    if (!JS_IsUndefined(p[3])) {
        if (tf_num(ctx, p[3], fn, "indent", 0, TF_WIDTH_MAX, &d))
            goto done;
        o.indent = (uint32_t)d;
    }
    o.hang = o.indent;
    if (!JS_IsUndefined(p[4])) {
        if (tf_num(ctx, p[4], fn, "hangingIndent", 0, TF_WIDTH_MAX, &d))
            goto done;
        o.hang = (uint32_t)d;
    }
    live = dyn_fiber_any() && n >= TF_OFFLOAD_MIN && dyn_fiber_can_offload_slow();
    o.poll = tf_poll_on(ctx, live);
    rc = DYN_OFFLOAD_CPU_IF(live, tf_wrap(s, n, &o, tf_collect, &l));
    if (rc) {
        tf_err(ctx, fn, rc);
        goto done;
    }
    ret = JS_NewArray(ctx);
    for (i = 0, at = 0; !JS_IsException(ret) && i < l.n; i++) {
        JSValue line = JS_NewStringLen(ctx, l.text.p ? l.text.p + at : "", l.end[i] - at);
        at = l.end[i];
        if (JS_IsException(line) || JS_DefinePropertyValueUint32(ctx, ret, (uint32_t)i, line, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, ret);
            ret = JS_EXCEPTION;
        }
    }
done:
    tf_bag_free(ctx, p, 5);
    JS_FreeCString(ctx, s);
    dyn_sb_free(&l.text);
    free(l.end);
    return ret;
}

static JSValue format_box(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "title", "width", "padding", "border", "align", "a11y" };
    const char *fn = "format.box", *s = NULL, *title = NULL;
    JSValue p[6], ret = JS_EXCEPTION;
    tf_boxed_t o;
    dyn_sb_t out;
    size_t n = 0, tn = 0;
    double d;
    int a, rc, live;
    (void)this_val;
    memset(&o, 0, sizeof o);
    dyn_sb_init(&out);
    o.border = TF_B_ROUNDED;
    o.pad = 1;
    a = -1;
    for (rc = 0; rc < 6; rc++)
        p[rc] = JS_UNDEFINED;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term %s: text must be a string", fn);
    if (tm_text(ctx, argv[0], fn, "text", &s, &n))
        return JS_EXCEPTION;
    if (tf_bag(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, fn, keys, 6, p))
        goto done;
    if (!JS_IsUndefined(p[0]) && tm_text(ctx, p[0], fn, "title", &title, &tn))
        goto done;
    if (!JS_IsUndefined(p[1])) {
        if (tf_num(ctx, p[1], fn, "width", 1, TF_WIDTH_MAX, &d))
            goto done;
        o.width = (uint32_t)d;
    }
    if (!JS_IsUndefined(p[2])) {
        if (tf_num(ctx, p[2], fn, "padding", 0, 256, &d))
            goto done;
        o.pad = (uint32_t)d;
    }
    if (!JS_IsUndefined(p[3])) {
        if (tf_enum(ctx, p[3], fn, "border", TF_BORDER + TF_B_ASCII, 5, &rc))
            goto done;
        o.border = (uint8_t)(rc + TF_B_ASCII);
    }
    if (!JS_IsUndefined(p[4])) {
        if (tf_enum(ctx, p[4], fn, "align", TF_ALIGN, 3, &rc))
            goto done;
        o.align = (uint8_t)rc;
    }
    if (!JS_IsUndefined(p[5]) && tm_bool(ctx, p[5], fn, "a11y", &a))
        goto done;
    o.a11y = (uint8_t)(a < 0 ? tm_a11y_now(NULL) : a);
    if (o.width && o.width <= 2u + 2u * o.pad) {
        JS_ThrowRangeError(ctx, "dyna:term %s: width leaves no room for the border and padding", fn);
        goto done;
    }
    o.title = title;
    o.tn = tn;
    live = dyn_fiber_any() && n >= TF_OFFLOAD_MIN && dyn_fiber_can_offload_slow();
    o.poll = tf_poll_on(ctx, live);
    rc = DYN_OFFLOAD_CPU_IF(live, tf_box(s, n, &o, &out));
    ret = rc ? tf_err(ctx, fn, rc) : JS_NewStringLen(ctx, out.p ? out.p : "", out.n);
done:
    tf_bag_free(ctx, p, 6);
    JS_FreeCString(ctx, s);
    if (title)
        JS_FreeCString(ctx, title);
    dyn_sb_free(&out);
    return ret;
}

typedef struct {
    JSValue list;
    size_t i, n;
} tf_frame_t;

typedef struct {
    tf_col_in_t in;
    tf_node_t* nodes;
    size_t n, cap;
} tf_flat_t;

static int tf_tree_node(JSContext* ctx, tf_flat_t* t, JSValueConst v, unsigned depth, JSValue* children)
{
    static const char* const keys[] = { "label", "children", "style" };
    const char* fn = "format.tree";
    tf_cell_t c = { 0, 0, -1 };
    tf_at_t at = { 0, 0, 1 };
    JSValue p[3];
    int rc = 0;
    *children = JS_UNDEFINED;
    if (t->n >= TF_NODES_MAX) {
        JS_ThrowRangeError(ctx, "dyna:term %s: more than %zu nodes", fn, TF_NODES_MAX);
        return -1;
    }
    if (JS_IsString(v))
        rc = tf_put_text(ctx, &t->in, v, fn, at, &c);
    else {
        if (!JS_IsObject(v) || JS_IsFunction(ctx, v) || JS_IsArray(ctx, v)) {
            JS_ThrowTypeError(ctx, "dyna:term %s: a node is a string or { label, children, style }", fn);
            return -1;
        }
        if (tf_bag(ctx, v, fn, keys, 3, p))
            return -1;
        if (!JS_IsString(p[0])) {
            JS_ThrowTypeError(ctx, "dyna:term %s: label must be a string", fn);
            rc = -1;
        }
        if (!rc)
            rc = tf_put_text(ctx, &t->in, p[0], fn, at, &c);
        if (!rc)
            rc = tf_style(ctx, &t->in, p[2], fn, &c.style);
        if (!rc && !JS_IsUndefined(p[1]) && !JS_IsNull(p[1])) {
            if (!JS_IsArray(ctx, p[1])) {
                JS_ThrowTypeError(ctx, "dyna:term %s: children must be an array", fn);
                rc = -1;
            } else
                *children = JS_DupValue(ctx, p[1]);
        }
        tf_bag_free(ctx, p, 3);
    }
    if (!rc && tf_grow(ctx, (void**)&t->nodes, &t->cap, t->n + 1, sizeof *t->nodes))
        rc = -1;
    if (rc) {
        JS_FreeValue(ctx, *children);
        *children = JS_UNDEFINED;
        return -1;
    }
    t->nodes[t->n].off = c.off;
    t->nodes[t->n].n = c.n;
    t->nodes[t->n].style = c.style;
    t->nodes[t->n].depth = (uint16_t)depth;
    t->n++;
    return 0;
}

static int tf_flatten(JSContext* ctx, tf_flat_t* t, JSValueConst root, unsigned max_depth)
{
    const char* fn = "format.tree";
    tf_frame_t* st = (tf_frame_t*)dyn_nat_malloc((TF_DEPTH_MAX + 2) * sizeof *st);
    size_t top = 0, steps = 0;
    int rc = 0, forest;
    JSValue kids = JS_UNDEFINED;
    if (!st) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    forest = JS_IsArray(ctx, root);
    if (forest < 0) {
        rc = -1;
    } else if (forest) {
        st[0].list = JS_DupValue(ctx, root);
        st[0].i = 0;
        top = 1;
        rc = tf_length(ctx, root, fn, "nodes", TF_NODES_MAX, &st[0].n);
    } else {
        rc = tf_tree_node(ctx, t, root, 0, &kids);
        if (!rc && !JS_IsUndefined(kids)) {
            st[0].list = kids;
            st[0].i = 0;
            top = 1;
            rc = tf_length(ctx, kids, fn, "children", TF_NODES_MAX, &st[0].n);
        }
    }
    while (!rc && top) {
        tf_frame_t* f = &st[top - 1];
        unsigned depth = (unsigned)(top - 1) + (forest ? 0u : 1u);
        JSValue v;
        size_t len;
        if (!(++steps & 1023) && JS_CheckInterrupt(ctx)) {
            rc = -1;
            break;
        }
        if (f->i >= f->n) {
            JS_FreeValue(ctx, f->list);
            top--;
            continue;
        }
        if (depth > max_depth) {
            JS_ThrowRangeError(ctx, "dyna:term %s: deeper than maxDepth %u (a cycle?)", fn, max_depth);
            rc = -1;
            break;
        }
        v = JS_GetPropertyUint32(ctx, f->list, (uint32_t)f->i++);
        if (JS_IsException(v)) {
            rc = -1;
            break;
        }
        rc = tf_tree_node(ctx, t, v, depth, &kids);
        JS_FreeValue(ctx, v);
        if (!rc && !JS_IsUndefined(kids)) {
            rc = tf_length(ctx, kids, fn, "children", TF_NODES_MAX, &len);
            if (!rc && len) {
                st[top].list = kids;
                st[top].i = 0;
                st[top].n = len;
                top++;
            } else
                JS_FreeValue(ctx, kids);
        }
    }
    while (top)
        JS_FreeValue(ctx, st[--top].list);
    dyn_nat_free(st);
    return rc;
}

static const char* const TF_GUIDES[] = { "unicode", "rounded", "ascii" };

static JSValue format_tree(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "guides", "width", "overflow", "maxDepth", "profile", "a11y" };
    const char* fn = "format.tree";
    JSValue p[6], ret = JS_EXCEPTION;
    tf_flat_t f;
    tf_tree_t t;
    dyn_sb_t out;
    double d;
    int a, k, rc, a11y = -1, live;
    unsigned max_depth = 64;
    (void)this_val;
    memset(&f, 0, sizeof f);
    memset(&t, 0, sizeof t);
    dyn_sb_init(&f.in.arena);
    dyn_sb_init(&out);
    t.wrap = 1;
    for (k = 0; k < 6; k++)
        p[k] = JS_UNDEFINED;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term %s: a node or an array of nodes is required", fn);
    if (tf_bag(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, fn, keys, 6, p))
        goto done;
    if (!JS_IsUndefined(p[0])) {
        if (tf_enum(ctx, p[0], fn, "guides", TF_GUIDES, 3, &a))
            goto done;
        t.guide = (uint8_t)a;
    }
    if (!JS_IsUndefined(p[1])) {
        if (tf_num(ctx, p[1], fn, "width", 1, TF_WIDTH_MAX, &d))
            goto done;
        t.width = (uint32_t)d;
    }
    if (!JS_IsUndefined(p[2])) {
        if (tf_enum(ctx, p[2], fn, "overflow", TF_OVERFLOW, 2, &a))
            goto done;
        t.wrap = a == 0;
    }
    if (!JS_IsUndefined(p[3])) {
        if (tf_num(ctx, p[3], fn, "maxDepth", 0, TF_DEPTH_MAX, &d))
            goto done;
        max_depth = (unsigned)d;
    }
    if (!JS_IsUndefined(p[5]) && tm_bool(ctx, p[5], fn, "a11y", &a11y))
        goto done;
    if (tf_profile(ctx, p[4], fn, &t.profile) || tf_flatten(ctx, &f, argv[0], max_depth))
        goto done;
    t.a11y = (uint8_t)(a11y < 0 ? tm_a11y_now(NULL) : a11y);
    t.text = f.in.arena.p ? f.in.arena.p : "";
    t.nodes = f.nodes;
    t.n = f.n;
    t.styles = f.in.styles;
    t.out = &out;
    live = dyn_fiber_any() && f.in.arena.n + f.n * 16 >= TF_OFFLOAD_MIN && dyn_fiber_can_offload_slow();
    t.poll = tf_poll_on(ctx, live);
    rc = DYN_OFFLOAD_CPU_IF(live, tf_tree(&t));
    ret = rc ? tf_err(ctx, fn, rc) : JS_NewStringLen(ctx, out.p ? out.p : "", out.n);
done:
    tf_bag_free(ctx, p, 6);
    tf_in_free(&f.in);
    dyn_nat_free(f.nodes);
    dyn_sb_free(&out);
    return ret;
}

#define LV_PROGRESS 0
#define LV_SPINNER 1
#define LV_STATUS 2

typedef struct {
    union {
        tf_progress_t p;
        tf_spin_t s;
        tf_status_t st;
    } u;
    int kind;
    uint32_t seq;
    JSValue write, clock;
} tf_live_t;

static JSClassID tf_live_id[3];

static void tf_live_free_native(tf_live_t* l)
{
    if (l->kind == LV_PROGRESS)
        tf_progress_free(&l->u.p);
    else if (l->kind == LV_SPINNER)
        tf_spin_free(&l->u.s);
    else
        tf_status_free(&l->u.st);
    dyn_nat_free(l);
}

static void tf_live_finalizer(JSRuntime* rt, JSValue val)
{
    JSClassID id = 0;
    tf_live_t* l = (tf_live_t*)JS_GetAnyOpaque(val, &id);
    if (!l)
        return;
    JS_FreeValueRT(rt, l->write);
    JS_FreeValueRT(rt, l->clock);
    tf_live_free_native(l);
}

static void tf_live_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark)
{
    JSClassID id = 0;
    tf_live_t* l = (tf_live_t*)JS_GetAnyOpaque(val, &id);
    if (!l)
        return;
    JS_MarkValue(rt, l->write, mark);
    JS_MarkValue(rt, l->clock, mark);
}

static const JSClassDef tf_live_def[3] = {
    { "ProgressBar", .finalizer = tf_live_finalizer, .gc_mark = tf_live_mark },
    { "Spinner", .finalizer = tf_live_finalizer, .gc_mark = tf_live_mark },
    { "StatusLine", .finalizer = tf_live_finalizer, .gc_mark = tf_live_mark },
};

static int tf_now(JSContext* ctx, const tf_live_t* l, const char* fn, uint64_t* now)
{
    if (JS_IsUndefined(l->clock)) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        *now = (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
    } else {
        JSValue f = JS_DupValue(ctx, l->clock), v;
        double d = 0;
        int rc;
        v = JS_Call(ctx, f, JS_UNDEFINED, 0, NULL);
        JS_FreeValue(ctx, f);
        if (JS_IsException(v))
            return -1;
        rc = JS_IsNumber(v) ? JS_ToFloat64(ctx, &d, v) : -2;
        JS_FreeValue(ctx, v);
        if (rc == -1)
            return -1;
        if (rc || !(d >= 0 && d <= TF_SAFE_INT)) {
            JS_ThrowTypeError(ctx, "dyna:term %s: clock must return a number of milliseconds", fn);
            return -1;
        }
        *now = (uint64_t)d;
    }
    return 0;
}

static JSValue tf_emit(JSContext* ctx, const tf_live_t* l, dyn_sb_t* out)
{
    JSValue s, f, r;
    if (JS_IsUndefined(l->write))
        return JS_NewStringLen(ctx, out->p ? out->p : "", out->n);
    if (!out->n)
        return JS_UNDEFINED;
    s = JS_NewStringLen(ctx, out->p, out->n);
    if (JS_IsException(s))
        return s;
    f = JS_DupValue(ctx, l->write);
    r = JS_Call(ctx, f, JS_UNDEFINED, 1, (JSValueConst*)&s);
    JS_FreeValue(ctx, f);
    JS_FreeValue(ctx, s);
    return r;
}

typedef struct {
    JSValue write, clock;
    double total, width, interval;
    const char* text;
    size_t textn;
    int native, a11y, unicode;
} tf_lopts_t;

static void tf_lopts_free(JSContext* ctx, tf_lopts_t* o)
{
    JS_FreeValue(ctx, o->write);
    JS_FreeValue(ctx, o->clock);
    if (o->text)
        JS_FreeCString(ctx, o->text);
}

static int tf_live_opts(JSContext* ctx, JSValueConst v, int kind, const char* fn, tf_lopts_t* o)
{
    static const char* const pk[] = { "write", "clock", "a11y", "interval", "native", "total", "label", "width", "unicode" };
    static const char* const sk[] = { "write", "clock", "a11y", "interval", "native", "text" };
    static const char* const tk[] = { "write", "clock", "a11y", "interval", "width" };
    const char* const* keys = kind == LV_PROGRESS ? pk : kind == LV_SPINNER ? sk
                                                                            : tk;
    int nk = kind == LV_PROGRESS ? 9 : kind == LV_SPINNER ? 6
                                                          : 5;
    int k, rc = 0;
    o->write = o->clock = JS_UNDEFINED;
    o->total = -1;
    o->width = 0;
    o->interval = TF_INTERVAL_MS;
    o->text = NULL;
    o->textn = 0;
    o->native = o->unicode = 0;
    o->a11y = -1;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: options must be an object", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, nk))
        return -1;
    for (k = 0; k < nk && !rc; k++) {
        JSValue p;
        const char* key = keys[k];
        if (tm_prop(ctx, v, key, &p))
            return -1;
        if (JS_IsUndefined(p))
            continue;
        if (!strcmp(key, "write") || !strcmp(key, "clock")) {
            if (!JS_IsFunction(ctx, p)) {
                JS_ThrowTypeError(ctx, "dyna:term %s: %s must be a function", fn, key);
                rc = -1;
            } else if (key[0] == 'w')
                o->write = JS_DupValue(ctx, p);
            else
                o->clock = JS_DupValue(ctx, p);
        } else if (!strcmp(key, "total")) {
            if (!JS_IsNumber(p) || JS_ToFloat64(ctx, &o->total, p)) {
                JS_ThrowTypeError(ctx, "dyna:term %s: total must be a number", fn);
                rc = -1;
            } else if (!(o->total > 0) || o->total > 1e15) {
                JS_ThrowRangeError(ctx, "dyna:term %s: total must be positive and at most 1e15", fn);
                rc = -1;
            }
        } else if (!strcmp(key, "label") || !strcmp(key, "text"))
            rc = tm_text(ctx, p, fn, key, &o->text, &o->textn);
        else if (!strcmp(key, "width"))
            rc = tf_num(ctx, p, fn, key, kind == LV_PROGRESS ? 1 : 0, kind == LV_PROGRESS ? TF_BAR_MAX : TF_WIDTH_MAX, &o->width);
        else if (!strcmp(key, "interval"))
            rc = tf_num(ctx, p, fn, key, 0, 86400000, &o->interval);
        else if (!strcmp(key, "native"))
            rc = tm_bool(ctx, p, fn, key, &o->native);
        else if (!strcmp(key, "unicode"))
            rc = tm_bool(ctx, p, fn, key, &o->unicode);
        else
            rc = tm_bool(ctx, p, fn, key, &o->a11y);
        JS_FreeValue(ctx, p);
    }
    return rc;
}

static JSValue tf_live_new(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv, int kind)
{
    static const char* const fns[] = { "format.ProgressBar", "format.Spinner", "format.StatusLine" };
    const char* fn = fns[kind];
    tf_lopts_t o;
    tf_live_t* l = NULL;
    JSValue obj = JS_EXCEPTION;
    uint64_t now = 0;
    int mode, rc;
    if (tf_live_opts(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, kind, fn, &o))
        goto done;
    if (kind == LV_PROGRESS && o.total < 0) {
        JS_ThrowTypeError(ctx, "dyna:term %s: options.total is required", fn);
        goto done;
    }
    l = (tf_live_t*)dyn_nat_calloc(1, sizeof *l);
    if (!l) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    l->kind = kind;
    l->write = l->clock = JS_UNDEFINED;
    if (o.a11y < 0)
        o.a11y = tm_a11y_now(NULL);
    mode = o.a11y ? TF_MODE_A11Y : o.native ? TF_MODE_NATIVE
                                            : TF_MODE_TEXT;
    if (kind == LV_PROGRESS) {
        l->clock = o.clock;
        if (tf_now(ctx, l, fn, &now)) {
            l->clock = JS_UNDEFINED;
            goto done;
        }
        l->clock = JS_UNDEFINED;
        l->u.p.total = o.total;
        l->u.p.mode = (uint8_t)mode;
        l->u.p.interval = (uint32_t)o.interval;
        l->u.p.cells = o.width ? (uint32_t)o.width : 20;
        l->u.p.unicode = (uint8_t)o.unicode;
        rc = tf_progress_init(&l->u.p, o.text, o.textn, now);
    } else if (kind == LV_SPINNER) {
        l->u.s.mode = (uint8_t)mode;
        l->u.s.interval = (uint32_t)o.interval;
        rc = tf_spin_init(&l->u.s, o.text, o.textn);
    } else {
        l->u.st.mode = (uint8_t)mode;
        l->u.st.interval = (uint32_t)o.interval;
        l->u.st.width = (uint32_t)o.width;
        rc = 0;
    }
    if (rc) {
        tf_err(ctx, fn, rc);
        goto done;
    }
    obj = dyn_plain_wrap(ctx, new_target, tf_live_id[kind], l, NULL);
    if (!JS_IsException(obj)) {
        l->write = JS_DupValue(ctx, o.write);
        l->clock = JS_DupValue(ctx, o.clock);
        l = NULL;
    }
done:
    if (l)
        tf_live_free_native(l);
    tf_lopts_free(ctx, &o);
    return obj;
}

static JSValue tf_progress_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return tf_live_new(ctx, new_target, argc, argv, LV_PROGRESS);
}

static JSValue tf_spin_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return tf_live_new(ctx, new_target, argc, argv, LV_SPINNER);
}

static JSValue tf_status_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return tf_live_new(ctx, new_target, argc, argv, LV_STATUS);
}

enum { M_UPDATE,
    M_DONE,
    M_START,
    M_TICK,
    M_STOP,
    M_SET };

static void tf_live_lost(tf_live_t* l)
{
    if (l->kind == LV_PROGRESS)
        tf_progress_lost(&l->u.p);
    else if (l->kind == LV_SPINNER)
        tf_spin_lost(&l->u.s);
    else
        tf_status_lost(&l->u.st);
}

static JSValue tf_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const names[] = { "format.ProgressBar.update", "format.ProgressBar.done", "format.Spinner.start", "format.Spinner.tick", "format.Spinner.stop", "format.StatusLine.set" };
    int kind = magic <= M_DONE ? LV_PROGRESS : magic <= M_STOP ? LV_SPINNER
                                                               : LV_STATUS;
    const char *fn, *text = NULL;
    size_t textn = 0;
    tf_live_t* l;
    dyn_sb_t out;
    uint64_t now = 0;
    double value = 0;
    JSValue ret = JS_EXCEPTION;
    int rc = 0;
    if (magic > M_SET) {
        kind = LV_STATUS;
        fn = "format.StatusLine.done";
    } else
        fn = names[magic];
    l = (tf_live_t*)JS_GetOpaque2(ctx, this_val, tf_live_id[kind]);
    if (!l)
        return JS_EXCEPTION;
    if (magic == M_UPDATE) {
        if (argc < 1 || !JS_IsNumber(argv[0]))
            return JS_ThrowTypeError(ctx, "dyna:term %s: value must be a number", fn);
        if (JS_ToFloat64(ctx, &value, argv[0]))
            return JS_EXCEPTION;
        if (l->u.p.done)
            return JS_ThrowRangeError(ctx, "dyna:term %s: already finished", fn);
        if (!(value >= 0) || value > l->u.p.total)
            return JS_ThrowRangeError(ctx, "dyna:term %s: value must be within 0..total", fn);
    } else if ((magic == M_STOP || magic > M_SET) && argc > 0 && !JS_IsUndefined(argv[0])) {
        if (tm_text(ctx, argv[0], fn, "text", &text, &textn))
            return JS_EXCEPTION;
    } else if (magic == M_SET) {
        if (argc < 1) {
            return JS_ThrowTypeError(ctx, "dyna:term %s: text must be a string", fn);
        }
        if (tm_text(ctx, argv[0], fn, "text", &text, &textn))
            return JS_EXCEPTION;
    }
    dyn_sb_init(&out);
    if (tf_now(ctx, l, fn, &now))
        goto done;
    switch (magic) {
    case M_UPDATE:
        if (l->u.p.done) {
            JS_ThrowRangeError(ctx, "dyna:term %s: already finished", fn);
            goto done;
        }
        rc = tf_progress_update(&l->u.p, value, now, &out);
        break;
    case M_DONE:
        rc = tf_progress_done(&l->u.p, now, &out);
        break;
    case M_START:
        if (l->u.s.state != TF_SPIN_NEW) {
            JS_ThrowRangeError(ctx, "dyna:term %s: %s", fn, l->u.s.state == TF_SPIN_ON ? "already started" : "already stopped");
            goto done;
        }
        rc = tf_spin_start(&l->u.s, now, &out);
        break;
    case M_TICK:
    case M_STOP:
        if (l->u.s.state != TF_SPIN_ON) {
            JS_ThrowRangeError(ctx, "dyna:term %s: %s", fn, l->u.s.state == TF_SPIN_NEW ? "not started" : "already stopped");
            goto done;
        }
        rc = magic == M_TICK ? tf_spin_tick(&l->u.s, now, &out) : tf_spin_stop(&l->u.s, text, textn, &out);
        break;
    case M_SET:
        if (l->u.st.done) {
            JS_ThrowRangeError(ctx, "dyna:term %s: already finished", fn);
            goto done;
        }
        rc = tf_status_set(&l->u.st, text, textn, now, &out);
        break;
    default:
        rc = tf_status_done(&l->u.st, text, textn, &out);
        break;
    }
    {
        uint32_t seq = l->seq += out.n != 0;
        ret = rc ? tf_err(ctx, fn, rc) : tf_emit(ctx, l, &out);
        if ((rc || JS_IsException(ret)) && (out.n || out.oom) && seq == l->seq)
            tf_live_lost(l);
    }
done:
    if (text)
        JS_FreeCString(ctx, text);
    dyn_sb_free(&out);
    return ret;
}

static const JSCFunctionListEntry tf_progress_proto[] = {
    JS_CFUNC_MAGIC_DEF("update", 1, tf_method, M_UPDATE),
    JS_CFUNC_MAGIC_DEF("done", 0, tf_method, M_DONE),
};

static const JSCFunctionListEntry tf_spin_proto[] = {
    JS_CFUNC_MAGIC_DEF("start", 0, tf_method, M_START),
    JS_CFUNC_MAGIC_DEF("tick", 0, tf_method, M_TICK),
    JS_CFUNC_MAGIC_DEF("stop", 0, tf_method, M_STOP),
};

static const JSCFunctionListEntry tf_status_proto[] = {
    JS_CFUNC_MAGIC_DEF("set", 1, tf_method, M_SET),
    JS_CFUNC_MAGIC_DEF("done", 0, tf_method, M_SET + 1),
};

static int tf_class(JSContext* ctx, JSValueConst target, int kind, const JSCFunctionListEntry* funcs, int n, JSCFunction* ctor_fn)
{
    return dyn_register_target_class(ctx, target, &tf_live_id[kind], &tf_live_def[kind], funcs, n, ctor_fn, 1,
        tf_live_def[kind].class_name, 0);
}

static JSValue format_markdown(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "width", "profile", "links", "ascii", "a11y" };
    const char *fn = "format.markdown", *s = NULL;
    JSValue p[5], ret = JS_EXCEPTION;
    tf_md_t o;
    dyn_sb_t out;
    size_t n = 0;
    double d;
    int links = 1, ascii = 0, a11y = -1, k, rc, live;
    (void)this_val;
    memset(&o, 0, sizeof o);
    dyn_sb_init(&out);
    for (k = 0; k < 5; k++)
        p[k] = JS_UNDEFINED;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term %s: text must be a string", fn);
    if (tm_text(ctx, argv[0], fn, "text", &s, &n))
        return JS_EXCEPTION;
    if (tf_bag(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, fn, keys, 5, p))
        goto done;
    o.width = 80;
    if (!JS_IsUndefined(p[0])) {
        if (tf_num(ctx, p[0], fn, "width", 1, TF_WIDTH_MAX, &d))
            goto done;
        o.width = (uint32_t)d;
    }
    if (!JS_IsUndefined(p[2]) && tm_bool(ctx, p[2], fn, "links", &links))
        goto done;
    if (!JS_IsUndefined(p[3]) && tm_bool(ctx, p[3], fn, "ascii", &ascii))
        goto done;
    if (!JS_IsUndefined(p[4]) && tm_bool(ctx, p[4], fn, "a11y", &a11y))
        goto done;
    if (tf_profile(ctx, p[1], fn, &o.profile))
        goto done;
    o.links = (uint8_t)links;
    o.ascii = (uint8_t)ascii;
    o.a11y = (uint8_t)(a11y < 0 ? tm_a11y_now(NULL) : a11y);
    live = dyn_fiber_any() && n >= TF_OFFLOAD_MIN && dyn_fiber_can_offload_slow();
    o.poll = tf_poll_on(ctx, live);
    rc = DYN_OFFLOAD_CPU_IF(live, tf_markdown(s, n, &o, &out));
    ret = rc ? tf_err(ctx, fn, rc) : JS_NewStringLen(ctx, out.p ? out.p : "", out.n);
done:
    tf_bag_free(ctx, p, 5);
    JS_FreeCString(ctx, s);
    dyn_sb_free(&out);
    return ret;
}

int tm_format_export(JSContext* ctx, JSModuleDef* m)
{
    JSValue f = JS_NewObject(ctx);
    if (JS_IsException(f))
        return -1;
    if (JS_SetPropertyStr(ctx, f, "table", JS_NewCFunction(ctx, format_table, "table", 2)) < 0
        || JS_SetPropertyStr(ctx, f, "tree", JS_NewCFunction(ctx, format_tree, "tree", 2)) < 0
        || JS_SetPropertyStr(ctx, f, "wrap", JS_NewCFunction(ctx, format_wrap, "wrap", 3)) < 0
        || JS_SetPropertyStr(ctx, f, "box", JS_NewCFunction(ctx, format_box, "box", 2)) < 0
        || JS_SetPropertyStr(ctx, f, "markdown", JS_NewCFunction(ctx, format_markdown, "markdown", 2)) < 0
        || tf_class(ctx, f, LV_PROGRESS, tf_progress_proto, (int)countof(tf_progress_proto), tf_progress_ctor)
        || tf_class(ctx, f, LV_SPINNER, tf_spin_proto, (int)countof(tf_spin_proto), tf_spin_ctor)
        || tf_class(ctx, f, LV_STATUS, tf_status_proto, (int)countof(tf_status_proto), tf_status_ctor)) {
        JS_FreeValue(ctx, f);
        return -1;
    }
    return JS_SetModuleExport(ctx, m, "format", f) < 0 ? -1 : 0;
}

#endif
