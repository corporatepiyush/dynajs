#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

#include "core/dyn-image-cells.h"

#define TM_IMG_XOVER_PIXELS 128
#define TM_IMG_XOVER_BYTES 8192
#define TM_IMG_SMALL 512

enum {
    OP_SEND,
    OP_PLACE,
    OP_DELETE,
    OP_ANIMATE,
    OP_COMPOSE,
    OP_QUERY,
    OP_PLACEHOLDERS,
    OP_ITERM,
    OP_SIXEL,
    OP_CELLS
};

_Static_assert(OP_CELLS == 9, "OPNAME is indexed by op");

static const char* const OPNAME[] = { "image.kitty.transmit", "image.kitty.place", "image.kitty.remove", "image.kitty.animate", "image.kitty.compose", "image.kitty.query",
    "image.kitty.placeholders", "image.iterm2", "image.sixel", "image.cells" };

typedef struct {
    ic_kplace_t p;
    int no_move, virt;
} plbag_t;

typedef struct {
    int op, compress;
    ic_ksend_t send;
    ic_kplace_t place;
    ic_kdelete_t del;
    ic_kanim_t anim;
    ic_kcompose_t comp;
    ic_kquery_t query;
    ic_kph_t ph;
    ic_iterm_t iterm;
    ic_quant_t quant;
    ic_cells_t cells;
    ic_img_t img;
    const uint8_t* data;
    size_t len;
    char small[TM_IMG_SMALL];
    char* out;
    size_t n;
    ptrdiff_t rc;
    const char* cs;
} tm_job_t;

typedef enum { F_INT,
    F_U32,
    F_BOOL,
    F_ENUM,
    F_NEST,
    F_SIZE } fkind_t;

typedef struct {
    const char* key;
    fkind_t kind;
    size_t off;
    double lo, hi;
    const char* const* names;
    const int* codes;
    int nn;
    int (*nest)(JSContext*, JSValueConst, void*, const char*);
} fld_t;

static void* img_alloc(void* p, size_t n)
{
    if (!n) {
        dyn_nat_free(p);
        return NULL;
    }
    return dyn_nat_realloc(p, n);
}

static JSValue img_throw(JSContext* ctx, const char* fn, ptrdiff_t rc)
{
    switch (rc) {
    case IC_E_NOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case IC_E_RANGE:
        return JS_ThrowRangeError(ctx, "dyna:term %s: size or value out of range", fn);
    case IC_E_BIG:
        return JS_ThrowRangeError(ctx, "dyna:term %s: data or output too large", fn);
    case IC_E_FORMAT:
        return JS_ThrowTypeError(ctx, "dyna:term %s: not a valid PNG", fn);
    default:
        return JS_ThrowTypeError(ctx, "dyna:term %s: invalid combination of arguments", fn);
    }
}

static int num_arg(JSContext* ctx, JSValueConst v, const char* fn, const char* what, double lo, double hi, double* out)
{
    double d;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: %s must be a number", fn, what);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d >= lo && d <= hi) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "dyna:term %s: %s must be an integer %.0f..%.0f", fn, what, lo, hi);
        return -1;
    }
    *out = d;
    return 0;
}

static int enum_arg(JSContext* ctx, JSValueConst v, const char* fn, const char* what, const char* const* names, const int* codes, int n, int* out)
{
    const char* s;
    size_t len;
    int k;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: %s must be a string", fn, what);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &len, v);
    if (!s)
        return -1;
    for (k = 0; k < n; k++)
        if (strlen(names[k]) == len && !memcmp(names[k], s, len)) {
            JS_FreeCString(ctx, s);
            *out = codes ? codes[k] : k;
            return 0;
        }
    JS_FreeCString(ctx, s);
    JS_ThrowTypeError(ctx, "dyna:term %s: unknown %s", fn, what);
    return -1;
}

static int read_obj(JSContext* ctx, JSValueConst obj, const fld_t* f, int nf, void* base, const char* fn, unsigned* seen)
{
    const char* keys[24];
    JSValue vals[24];
    int k, rc = 0;
    if (!JS_IsObject(obj) || JS_IsFunction(ctx, obj)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: expected an object", fn);
        return -1;
    }
    for (k = 0; k < nf; k++)
        keys[k] = f[k].key;
    if (dyn_opts_strict(ctx, obj, keys, nf))
        return -1;
    for (k = 0; k < nf; k++)
        if (tm_prop(ctx, obj, f[k].key, &vals[k])) {
            while (k--)
                JS_FreeValue(ctx, vals[k]);
            return -1;
        }
    if (seen)
        *seen = 0;
    for (k = 0; k < nf && !rc; k++) {
        char* p = (char*)base + f[k].off;
        double d;
        int e;
        uint32_t u;
        size_t z;
        if (JS_IsUndefined(vals[k]))
            continue;
        if (seen)
            *seen |= 1u << k;
        switch (f[k].kind) {
        case F_INT:
            rc = num_arg(ctx, vals[k], fn, f[k].key, f[k].lo, f[k].hi, &d);
            if (!rc) {
                e = (int)d;
                memcpy(p, &e, sizeof e);
            }
            break;
        case F_U32:
            rc = num_arg(ctx, vals[k], fn, f[k].key, f[k].lo, f[k].hi, &d);
            if (!rc) {
                u = (uint32_t)d;
                memcpy(p, &u, sizeof u);
            }
            break;
        case F_SIZE:
            rc = num_arg(ctx, vals[k], fn, f[k].key, f[k].lo, f[k].hi, &d);
            if (!rc) {
                z = (size_t)d;
                memcpy(p, &z, sizeof z);
            }
            break;
        case F_BOOL:
            rc = tm_bool(ctx, vals[k], fn, f[k].key, &e);
            if (!rc)
                memcpy(p, &e, sizeof e);
            break;
        case F_ENUM:
            rc = enum_arg(ctx, vals[k], fn, f[k].key, f[k].names, f[k].codes, f[k].nn, &e);
            if (!rc)
                memcpy(p, &e, sizeof e);
            break;
        case F_NEST:
            rc = f[k].nest(ctx, vals[k], base, fn);
            break;
        }
    }
    for (k = 0; k < nf; k++)
        JS_FreeValue(ctx, vals[k]);
    return rc;
}

#define FI(key, T, m, lo, hi) { key, F_INT, offsetof(T, m), lo, hi, NULL, NULL, 0, NULL }
#define FU(key, T, m) { key, F_U32, offsetof(T, m), 0, 4294967295.0, NULL, NULL, 0, NULL }
#define FB(key, T, m) { key, F_BOOL, offsetof(T, m), 0, 1, NULL, NULL, 0, NULL }
#define FS(key, T, m, hi) { key, F_SIZE, offsetof(T, m), 0, hi, NULL, NULL, 0, NULL }
#define FE(key, T, m, nm, cd) { key, F_ENUM, offsetof(T, m), 0, 0, nm, cd, (int)countof(nm), NULL }
#define FN(key, fn) { key, F_NEST, 0, 0, 0, NULL, NULL, 0, fn }

static const char* const FORMAT_NAMES[] = { "rgb", "rgba", "png", "indexed", "indexed-alpha" };
static const int FORMAT_CODES[] = { IC_FMT_RGB, IC_FMT_RGBA, IC_FMT_PNG, IC_FMT_INDEXED, IC_FMT_INDEXED_ALPHA };
static const char* const MEDIUM_NAMES[] = { "direct", "file", "temp", "shm" };
static const int MEDIUM_CODES[] = { IC_KM_DIRECT, IC_KM_FILE, IC_KM_TEMP, IC_KM_SHM };
static const char* const STATE_NAMES[] = { "stop", "wait", "loop" };
static const int STATE_CODES[] = { IC_KS_STOP, IC_KS_WAIT, IC_KS_LOOP };
static const char* const DELETE_NAMES[] = { "a", "A", "i", "I", "n", "N", "c", "C", "f", "F", "p", "P", "q", "Q", "r", "R", "x", "X", "y", "Y", "z", "Z" };
static const int DELETE_CODES[] = { 'a', 'A', 'i', 'I', 'n', 'N', 'c', 'C', 'f', 'F', 'p', 'P', 'q', 'Q', 'r', 'R', 'x', 'X', 'y', 'Y', 'z', 'Z' };
static const char* const FEATURE_NAMES[] = { "a", "c", "d", "f", "p", "q", "t", "T" };
static const int FEATURE_CODES[] = { 'a', 'c', 'd', 'f', 'p', 'q', 't', 'T' };
static const char* const MODE_NAMES[] = { "half", "quadrant", "braille" };
static const int MODE_CODES[] = { IC_C_HALF, IC_C_QUAD, IC_C_BRAILLE };
static const char* const METHOD_NAMES[] = { "median", "fixed" };
static const int METHOD_CODES[] = { IC_Q_MEDIAN, IC_Q_FIXED };
static const char* const DITHER_NAMES[] = { "none", "ordered", "floyd" };
static const int DITHER_CODES[] = { IC_D_NONE, IC_D_ORDERED, IC_D_FLOYD };
static const char* const TERM_NAMES[] = { "bel", "st" };
static const int TERM_CODES[] = { 0, 1 };

static int nest_source(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    static const fld_t f[] = { FI("x", plbag_t, p.x, 0, IC_SIDE_MAX), FI("y", plbag_t, p.y, 0, IC_SIDE_MAX), FI("width", plbag_t, p.w, 0, IC_SIDE_MAX), FI("height", plbag_t, p.h, 0, IC_SIDE_MAX) };
    return read_obj(ctx, v, f, (int)countof(f), base, fn, NULL);
}

static int nest_cell_offset(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    static const fld_t f[] = { FI("x", plbag_t, p.xoff, 0, IC_SIDE_MAX), FI("y", plbag_t, p.yoff, 0, IC_SIDE_MAX) };
    return read_obj(ctx, v, f, (int)countof(f), base, fn, NULL);
}

static int nest_parent(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    static const fld_t f[] = { FU("id", plbag_t, p.parent_id), FU("placement", plbag_t, p.parent_placement), FI("x", plbag_t, p.hoff, -IC_POS_MAX, IC_POS_MAX), FI("y", plbag_t, p.voff, -IC_POS_MAX, IC_POS_MAX) };
    plbag_t* b = (plbag_t*)base;
    int rc = read_obj(ctx, v, f, (int)countof(f), base, fn, NULL);
    if (!rc)
        b->p.flags |= IC_KP_RELATIVE;
    return rc;
}

enum { PL_ID,
    PL_NUMBER,
    PL_QUIET,
    PL_PLACEMENT,
    PL_COLUMNS,
    PL_ROWS,
    PL_Z,
    PL_NOMOVE,
    PL_VIRTUAL,
    PL_SOURCE,
    PL_CELLOFF,
    PL_PARENT,
    PL_N };

static const fld_t PL_FIELDS[PL_N] = {
    FU("id", plbag_t, p.id),
    FU("number", plbag_t, p.number),
    FI("quiet", plbag_t, p.quiet, 0, 2),
    FU("placement", plbag_t, p.placement),
    FI("columns", plbag_t, p.cols, 0, IC_DIM_MAX),
    FI("rows", plbag_t, p.rows, 0, IC_DIM_MAX),
    FI("z", plbag_t, p.z, -2147483648.0, 2147483647.0),
    FB("noMove", plbag_t, no_move),
    FB("virtual", plbag_t, virt),
    FN("source", nest_source),
    FN("cellOffset", nest_cell_offset),
    FN("parent", nest_parent),
};

static int read_place(JSContext* ctx, JSValueConst v, ic_kplace_t* out, const char* fn, int first)
{
    plbag_t b;
    unsigned seen = 0;
    int rc;
    memset(&b, 0, sizeof b);
    rc = read_obj(ctx, v, PL_FIELDS + first, PL_N - first, &b, fn, &seen);
    if (rc)
        return rc;
    if (seen >> (PL_Z - first) & 1u)
        b.p.flags |= IC_KP_Z;
    if (b.no_move)
        b.p.flags |= IC_KP_NOMOVE;
    if (b.virt)
        b.p.flags |= IC_KP_VIRTUAL;
    if (first) {
        b.p.id = out->id;
        b.p.number = out->number;
        b.p.quiet = out->quiet;
    }
    *out = b.p;
    return 0;
}

typedef struct {
    JSValue buf;
    const uint8_t* p;
    size_t n;
} view_t;

static int view_arg(JSContext* ctx, JSValueConst v, const char* fn, view_t* out)
{
    size_t off, vl, bpe, ab;
    uint8_t* base;
    int kind = JS_GetBufferKind(v);
    out->buf = JS_UNDEFINED;
    out->p = (const uint8_t*)"";
    out->n = 0;
    if (kind == JS_BUFFER_KIND_VIEW) {
        JSValue buf = JS_GetArrayBufferView(ctx, v, &off, &vl, &bpe);
        if (JS_IsException(buf))
            return -1;
        if (bpe != 1) {
            JS_FreeValue(ctx, buf);
            JS_ThrowTypeError(ctx, "dyna:term %s: data must be a byte view or an ArrayBuffer", fn);
            return -1;
        }
        base = JS_GetArrayBuffer(ctx, &ab, buf);
        if (!base && JS_HasException(ctx)) {
            JS_FreeValue(ctx, buf);
            return -1;
        }
        if (off > ab || vl > ab - off) {
            JS_FreeValue(ctx, buf);
            JS_ThrowTypeError(ctx, "dyna:term %s: invalid byte view", fn);
            return -1;
        }
        out->buf = buf;
        out->p = base ? base + off : (const uint8_t*)"";
        out->n = vl;
        return 0;
    }
    if (kind == JS_BUFFER_KIND_BUFFER && !JS_IsSharedArrayBuffer(v)) {
        base = JS_GetArrayBuffer(ctx, &ab, v);
        if (!base && JS_HasException(ctx))
            return -1;
        out->p = base ? base : (const uint8_t*)"";
        out->n = ab;
        return 0;
    }
    JS_ThrowTypeError(ctx, "dyna:term %s: data must be a byte view or an ArrayBuffer", fn);
    return -1;
}

typedef struct {
    int w, h, ch;
    JSValue data;
} imgarg_t;

static void imgarg_free(JSContext* ctx, imgarg_t* a)
{
    JS_FreeValue(ctx, a->data);
    a->data = JS_UNDEFINED;
}

static int image_arg(JSContext* ctx, JSValueConst v, const char* fn, imgarg_t* a)
{
    static const char* const keys[] = { "width", "height", "data", "format" };
    JSValue p[4];
    int k, rc = 0, ch = 4, fmt;
    double d;
    static const char* const names[] = { "rgb", "rgba" };
    static const int codes[] = { 3, 4 };
    memset(a, 0, sizeof *a);
    a->data = JS_UNDEFINED;
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: an image is { width, height, data, format? }", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, 4))
        return -1;
    for (k = 0; k < 4; k++)
        if (tm_prop(ctx, v, keys[k], &p[k])) {
            while (k--)
                JS_FreeValue(ctx, p[k]);
            return -1;
        }
    rc = num_arg(ctx, p[0], fn, "width", 1, IC_SIDE_MAX, &d);
    if (!rc) {
        a->w = (int)d;
        rc = num_arg(ctx, p[1], fn, "height", 1, IC_SIDE_MAX, &d);
        a->h = (int)d;
    }
    if (!rc && !JS_IsUndefined(p[3])) {
        rc = enum_arg(ctx, p[3], fn, "format", names, codes, 2, &fmt);
        if (!rc)
            ch = fmt;
    }
    if (!rc && (JS_IsUndefined(p[2]) || !JS_IsObject(p[2]))) {
        JS_ThrowTypeError(ctx, "dyna:term %s: data must be a byte view or an ArrayBuffer", fn);
        rc = -1;
    }
    if (!rc && (size_t)a->w * (size_t)a->h > IC_PIXELS_MAX) {
        JS_ThrowRangeError(ctx, "dyna:term %s: more than %zu pixels", fn, IC_PIXELS_MAX);
        rc = -1;
    }
    if (!rc) {
        a->ch = ch;
        a->data = JS_DupValue(ctx, p[2]);
    }
    for (k = 0; k < 4; k++)
        JS_FreeValue(ctx, p[k]);
    return rc;
}

static int rgb_arg(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    uint8_t* dst = (uint8_t*)base;
    JSValue e[3];
    int k, rc = 0;
    double d;
    int64_t len;
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: background is [r, g, b]", fn);
        return -1;
    }
    if (dyn_js_len(ctx, v, &len))
        return -1;
    if (len != 3) {
        JS_ThrowTypeError(ctx, "dyna:term %s: background is [r, g, b]", fn);
        return -1;
    }
    e[0] = JS_GetPropertyUint32(ctx, v, 0);
    e[1] = JS_GetPropertyUint32(ctx, v, 1);
    e[2] = JS_GetPropertyUint32(ctx, v, 2);
    for (k = 0; k < 3; k++)
        if (JS_IsException(e[k]))
            rc = -1;
    for (k = 0; k < 3 && !rc; k++) {
        rc = num_arg(ctx, e[k], fn, "background channel", 0, 255, &d);
        if (!rc)
            dst[k] = (uint8_t)d;
    }
    for (k = 0; k < 3; k++)
        JS_FreeValue(ctx, e[k]);
    return rc;
}

static int nest_bg_quant(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    tm_job_t* j = (tm_job_t*)base;
    int rc = rgb_arg(ctx, v, j->quant.bg, fn);
    j->quant.has_bg = !rc;
    return rc;
}

static int nest_bg_cells(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    tm_job_t* j = (tm_job_t*)base;
    int rc = rgb_arg(ctx, v, j->cells.bg, fn);
    j->cells.has_bg = !rc;
    return rc;
}

static int nest_profile(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    tm_job_t* j = (tm_job_t*)base;
    return tm_profile_arg(ctx, v, fn, &j->cells.profile);
}

static int dim_arg(JSContext* ctx, JSValueConst v, ic_dim_t* d, const char* fn, const char* what)
{
    double x;
    const char* s;
    size_t n, i = 0;
    long val = 0;
    if (JS_IsNumber(v)) {
        if (num_arg(ctx, v, fn, what, 1, IC_SIDE_MAX, &x))
            return -1;
        d->kind = IC_DIM_CELLS;
        d->n = (int)x;
        return 0;
    }
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: %s is a number of cells or \"auto\", \"<n>px\", \"<n>%%\"", fn, what);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    if (!s)
        return -1;
    if (n == 4 && !memcmp(s, "auto", 4)) {
        d->kind = IC_DIM_AUTO;
        d->n = 0;
        JS_FreeCString(ctx, s);
        return 0;
    }
    while (i < n && i < 7 && s[i] >= '0' && s[i] <= '9')
        val = val * 10 + (s[i++] - '0');
    if (i && ((i == n && val >= 1 && val <= IC_SIDE_MAX) || (i + 2 == n && !memcmp(s + i, "px", 2) && val >= 1 && val <= IC_SIDE_MAX) || (i + 1 == n && s[i] == '%' && val >= 1 && val <= 100))) {
        d->kind = i == n ? IC_DIM_CELLS : s[i] == '%' ? IC_DIM_PERCENT
                                                      : IC_DIM_PX;
        d->n = (int)val;
        JS_FreeCString(ctx, s);
        return 0;
    }
    JS_FreeCString(ctx, s);
    JS_ThrowRangeError(ctx, "dyna:term %s: %s must be 1..65535 cells, \"auto\", \"<n>px\" or \"<n>%%\" (1..100)", fn, what);
    return -1;
}

static int job_exec(tm_job_t* j);

static ptrdiff_t call_op(tm_job_t* j, char* o, size_t c)
{
    switch (j->op) {
    case OP_SEND:
        return ic_kitty_send(o, c, &j->send, j->data, j->len);
    case OP_PLACE:
        return ic_kitty_place(o, c, &j->place);
    case OP_DELETE:
        return ic_kitty_delete(o, c, &j->del);
    case OP_ANIMATE:
        return ic_kitty_animate(o, c, &j->anim);
    case OP_COMPOSE:
        return ic_kitty_compose(o, c, &j->comp);
    case OP_QUERY:
        return ic_kitty_query(o, c, &j->query);
    case OP_PLACEHOLDERS:
        return ic_kitty_placeholders(o, c, &j->ph);
    case OP_ITERM:
        return ic_iterm(o, c, &j->iterm, j->data, j->len);
    default:
        return IC_E_INVAL;
    }
}

static int job_encode(tm_job_t* j)
{
    ptrdiff_t n, n2;
    j->out = NULL;
    j->n = 0;
    j->rc = 0;
    if (j->op == OP_SIXEL) {
        ic_indexed_t ix;
        size_t cap;
        j->rc = ic_quantize(&ix, &j->img, &j->quant);
        if (j->rc)
            return 0;
        cap = (size_t)ix.w * (size_t)ix.h + 4096;
        if (cap > IC_OUT_MAX)
            cap = IC_OUT_MAX;
        j->out = (char*)dyn_nat_malloc(cap);
        if (!j->out) {
            j->rc = IC_E_NOMEM;
            ic_indexed_free(&ix, img_alloc);
            return 0;
        }
        n = ic_sixel(j->out, cap, &ix, img_alloc);
        if (n > 0 && (size_t)n > cap) {
            dyn_nat_free(j->out);
            j->out = (char*)dyn_nat_malloc((size_t)n);
            if (!j->out) {
                j->rc = IC_E_NOMEM;
                ic_indexed_free(&ix, img_alloc);
                return 0;
            }
            cap = (size_t)n;
            n = ic_sixel(j->out, cap, &ix, img_alloc);
        }
        ic_indexed_free(&ix, img_alloc);
        if (n < 0 || (size_t)n > cap) {
            dyn_nat_free(j->out);
            j->out = NULL;
            j->rc = n < 0 ? n : IC_E_INVAL;
            return 0;
        }
        j->n = (size_t)n;
        return 0;
    }
    if (j->op == OP_CELLS) {
        int cols, rows;
        size_t bound;
        j->rc = ic_cells_dims(&j->img, &j->cells, &cols, &rows);
        if (j->rc)
            return 0;
        bound = (size_t)cols * (size_t)rows * IC_CELL_BYTES + (size_t)rows * IC_ROW_BYTES + 16;
        j->out = (char*)dyn_nat_malloc(bound);
        if (!j->out) {
            j->rc = IC_E_NOMEM;
            return 0;
        }
        n = ic_cells(j->out, bound, &j->img, &j->cells, img_alloc);
        if (n < 0 || (size_t)n > bound) {
            dyn_nat_free(j->out);
            j->out = NULL;
            j->rc = n < 0 ? n : IC_E_INVAL;
            return 0;
        }
        j->n = (size_t)n;
        return 0;
    }
    n = call_op(j, NULL, 0);
    if (n < 0) {
        j->rc = n;
        return 0;
    }
    if ((size_t)n <= sizeof j->small) {
        n2 = call_op(j, j->small, sizeof j->small);
        j->out = j->small;
    } else {
        j->out = (char*)dyn_nat_malloc((size_t)n);
        if (!j->out) {
            j->rc = IC_E_NOMEM;
            return 0;
        }
        n2 = call_op(j, j->out, (size_t)n);
    }
    if (n2 != n) {
        if (j->out != j->small)
            dyn_nat_free(j->out);
        j->out = NULL;
        j->rc = n2 < 0 ? n2 : IC_E_INVAL;
        return 0;
    }
    j->n = (size_t)n;
    return 0;
}

static int job_exec(tm_job_t* j)
{
    const uint8_t* raw = j->data;
    size_t len = j->len, zn = 0;
    uint8_t* z = NULL;
    if (j->compress) {
        int rc = ic_kitty_deflate(&j->send, j->data, j->len, &z, &zn);
        if (rc) {
            j->out = NULL;
            j->rc = rc;
            return 0;
        }
        j->data = z;
        j->len = zn;
    }
    job_encode(j);
    j->data = raw;
    j->len = len;
    free(z);
    return 0;
}

static JSValue job_finish(JSContext* ctx, tm_job_t* j)
{
    JSValue r;
    if (j->rc < 0)
        return img_throw(ctx, OPNAME[j->op], j->rc);
    r = JS_NewStringLenWtf8(ctx, j->out, j->n);
    if (j->out != j->small)
        dyn_nat_free(j->out);
    j->out = NULL;
    return r;
}

static JSValue job_run(JSContext* ctx, tm_job_t* j, size_t work, size_t xover)
{
    int live = dyn_fiber_any() && work >= xover;
    uint8_t* hold = NULL;
    const uint8_t** src = j->op == OP_SIXEL || j->op == OP_CELLS ? &j->img.px : &j->data;
    size_t slen = j->op == OP_SIXEL || j->op == OP_CELLS ? (size_t)j->img.w * (size_t)j->img.h * (size_t)j->img.channels : j->len;
    if (slen && (j->compress || (live && dyn_fiber_can_offload_slow()))) {
        hold = (uint8_t*)dyn_nat_malloc(slen);
        if (!hold)
            return JS_ThrowOutOfMemory(ctx);
        memcpy(hold, *src, slen);
        *src = hold;
    }
    (void)DYN_OFFLOAD_CPU_IF(live, job_exec(j));
    dyn_nat_free(hold);
    return job_finish(ctx, j);
}

static JSValue op_simple(JSContext* ctx, tm_job_t* j)
{
    return job_run(ctx, j, 0, 1);
}

static int nest_display(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    tm_job_t* j = (tm_job_t*)base;
    int rc = read_place(ctx, v, &j->send.place, fn, PL_PLACEMENT);
    if (!rc)
        j->send.action = IC_KA_DISPLAY;
    return rc;
}

static int nest_query_display(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    tm_job_t* j = (tm_job_t*)base;
    return read_place(ctx, v, &j->query.place, fn, PL_PLACEMENT);
}

static int nest_name(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    tm_job_t* j = (tm_job_t*)base;
    size_t n;
    const char* s;
    if (tm_text(ctx, v, fn, "name", &s, &n))
        return -1;
    if (n > IC_NAME_MAX) {
        JS_ThrowRangeError(ctx, "dyna:term %s: name is longer than %d bytes", fn, IC_NAME_MAX);
        JS_FreeCString(ctx, s);
        return -1;
    }
    j->cs = s;
    j->iterm.name = s;
    j->iterm.name_len = n;
    return 0;
}

static int nest_width(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    return dim_arg(ctx, v, &((tm_job_t*)base)->iterm.width, fn, "width");
}

static int nest_height(JSContext* ctx, JSValueConst v, void* base, const char* fn)
{
    return dim_arg(ctx, v, &((tm_job_t*)base)->iterm.height, fn, "height");
}

static int read_opts(JSContext* ctx, int argc, JSValueConst* argv, int idx, const fld_t* f, int nf, tm_job_t* j, const char* fn, unsigned* seen)
{
    if (seen)
        *seen = 0;
    if (argc <= idx || JS_IsUndefined(argv[idx]) || JS_IsNull(argv[idx]))
        return 0;
    return read_obj(ctx, argv[idx], f, nf, j, fn, seen);
}

static JSValue api_send(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const fld_t tx[] = { FE("format", tm_job_t, send.format, FORMAT_NAMES, FORMAT_CODES), FI("width", tm_job_t, send.width, 0, IC_SIDE_MAX), FI("height", tm_job_t, send.height, 0, IC_SIDE_MAX),
        FE("medium", tm_job_t, send.medium, MEDIUM_NAMES, MEDIUM_CODES), FS("size", tm_job_t, send.size, (double)IC_DATA_MAX), FS("offset", tm_job_t, send.offset, 281474976710656.0),
        FU("id", tm_job_t, send.place.id), FU("number", tm_job_t, send.place.number), FI("quiet", tm_job_t, send.place.quiet, 0, 2), FN("display", nest_display), FB("compress", tm_job_t, compress) };
    static const fld_t fr[] = { FE("format", tm_job_t, send.format, FORMAT_NAMES, FORMAT_CODES), FI("width", tm_job_t, send.width, 0, IC_SIDE_MAX), FI("height", tm_job_t, send.height, 0, IC_SIDE_MAX),
        FE("medium", tm_job_t, send.medium, MEDIUM_NAMES, MEDIUM_CODES), FS("size", tm_job_t, send.size, (double)IC_DATA_MAX), FS("offset", tm_job_t, send.offset, 281474976710656.0),
        FU("id", tm_job_t, send.place.id), FU("number", tm_job_t, send.place.number), FI("quiet", tm_job_t, send.place.quiet, 0, 2),
        FI("x", tm_job_t, send.frame.x, 0, IC_SIDE_MAX), FI("y", tm_job_t, send.frame.y, 0, IC_SIDE_MAX), FU("base", tm_job_t, send.frame.base), FU("edit", tm_job_t, send.frame.edit),
        FI("gap", tm_job_t, send.frame.gap, -2147483648.0, 2147483647.0), FB("overwrite", tm_job_t, send.frame.overwrite), FU("background", tm_job_t, send.frame.bg), FB("compress", tm_job_t, compress) };
    enum { FR_GAP = 13,
        FR_BG = 15 };
    const char* fn = magic ? "image.kitty.frame" : OPNAME[OP_SEND];
    tm_job_t* j = (tm_job_t*)dyn_nat_calloc(1, sizeof *j);
    view_t v;
    const char* path = NULL;
    size_t pn = 0;
    unsigned seen = 0;
    JSValue r = JS_EXCEPTION;
    int direct;
    (void)this_val;
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->op = OP_SEND;
    j->send.action = magic ? IC_KA_FRAME : IC_KA_TRANSMIT;
    j->send.format = IC_FMT_RGBA;
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "dyna:term %s: data is required", fn);
        goto out;
    }
    if (magic ? read_opts(ctx, argc, argv, 1, fr, (int)countof(fr), j, fn, &seen) : read_opts(ctx, argc, argv, 1, tx, (int)countof(tx), j, fn, &seen))
        goto out;
    if (magic) {
        j->send.frame.has_gap = (int)(seen >> FR_GAP & 1u);
        j->send.frame.has_bg = (int)(seen >> FR_BG & 1u);
    }
    direct = !j->send.medium || j->send.medium == IC_KM_DIRECT;
    if (direct) {
        if (view_arg(ctx, argv[0], fn, &v))
            goto out;
        j->data = v.p;
        j->len = v.n;
        r = job_run(ctx, j, j->len, TM_IMG_XOVER_BYTES);
        JS_FreeValue(ctx, v.buf);
    } else {
        if (j->compress) {
            JS_ThrowTypeError(ctx, "dyna:term %s: compress needs the direct medium", fn);
            goto out;
        }
        if (tm_text(ctx, argv[0], fn, "path", &path, &pn))
            goto out;
        j->data = (const uint8_t*)path;
        j->len = pn;
        r = job_run(ctx, j, 0, 1);
        JS_FreeCString(ctx, path);
    }
out:
    dyn_nat_free(j);
    return r;
}

static JSValue api_simple(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const fld_t del[] = { FE("what", tm_job_t, del.what, DELETE_NAMES, DELETE_CODES), FU("id", tm_job_t, del.id), FU("number", tm_job_t, del.number), FU("placement", tm_job_t, del.placement),
        FU("x", tm_job_t, del.x), FU("y", tm_job_t, del.y), FI("z", tm_job_t, del.z, -2147483648.0, 2147483647.0), FI("quiet", tm_job_t, del.quiet, 0, 2) };
    static const fld_t anim[] = { FU("id", tm_job_t, anim.id), FU("number", tm_job_t, anim.number), FE("state", tm_job_t, anim.state, STATE_NAMES, STATE_CODES), FU("edit", tm_job_t, anim.edit),
        FU("current", tm_job_t, anim.current), FU("loops", tm_job_t, anim.loops), FI("gap", tm_job_t, anim.gap, -2147483648.0, 2147483647.0), FI("quiet", tm_job_t, anim.quiet, 0, 2) };
    static const fld_t comp[] = { FU("id", tm_job_t, comp.id), FU("number", tm_job_t, comp.number), FU("from", tm_job_t, comp.src), FU("to", tm_job_t, comp.dst), FI("x", tm_job_t, comp.dx, 0, IC_SIDE_MAX),
        FI("y", tm_job_t, comp.dy, 0, IC_SIDE_MAX), FI("width", tm_job_t, comp.w, 0, IC_SIDE_MAX), FI("height", tm_job_t, comp.h, 0, IC_SIDE_MAX), FI("sourceX", tm_job_t, comp.sx, 0, IC_SIDE_MAX),
        FI("sourceY", tm_job_t, comp.sy, 0, IC_SIDE_MAX), FB("overwrite", tm_job_t, comp.overwrite), FI("quiet", tm_job_t, comp.quiet, 0, 2) };
    static const fld_t qry[] = { FU("id", tm_job_t, query.id), FE("feature", tm_job_t, query.feature, FEATURE_NAMES, FEATURE_CODES), FN("display", nest_query_display),
        FE("format", tm_job_t, query.format, FORMAT_NAMES, FORMAT_CODES) };
    static const fld_t ph[] = { FU("id", tm_job_t, ph.id), FU("placement", tm_job_t, ph.placement), FI("columns", tm_job_t, ph.cols, 0, IC_PLACEHOLDERS), FI("rows", tm_job_t, ph.rows, 0, IC_PLACEHOLDERS),
        FB("indexed", tm_job_t, ph.indexed) };
    const char* fn = OPNAME[magic];
    tm_job_t* j = (tm_job_t*)dyn_nat_calloc(1, sizeof *j);
    unsigned seen = 0;
    JSValue r = JS_EXCEPTION;
    int rc = 0;
    (void)this_val;
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->op = magic;
    switch (magic) {
    case OP_PLACE:
        if (argc < 1 || !JS_IsObject(argv[0])) {
            JS_ThrowTypeError(ctx, "dyna:term %s: options are required", fn);
            goto out;
        }
        rc = read_place(ctx, argv[0], &j->place, fn, 0);
        break;
    case OP_DELETE:
        rc = read_opts(ctx, argc, argv, 0, del, (int)countof(del), j, fn, &seen);
        if (!rc && !(seen & 1u)) {
            JS_ThrowTypeError(ctx, "dyna:term %s: what is required", fn);
            goto out;
        }
        j->del.has_z = (int)(seen >> 6 & 1u);
        break;
    case OP_ANIMATE:
        rc = read_opts(ctx, argc, argv, 0, anim, (int)countof(anim), j, fn, &seen);
        j->anim.has_gap = (int)(seen >> 6 & 1u);
        break;
    case OP_COMPOSE:
        rc = read_opts(ctx, argc, argv, 0, comp, (int)countof(comp), j, fn, &seen);
        break;
    case OP_QUERY:
        rc = read_opts(ctx, argc, argv, 0, qry, (int)countof(qry), j, fn, &seen);
        break;
    default:
        rc = read_opts(ctx, argc, argv, 0, ph, (int)countof(ph), j, fn, &seen);
        break;
    }
    if (rc)
        goto out;
    r = op_simple(ctx, j);
out:
    dyn_nat_free(j);
    return r;
}

static JSValue api_pixels(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const fld_t sx[] = { FI("colors", tm_job_t, quant.colors, 2, IC_COLORS_MAX), FE("method", tm_job_t, quant.method, METHOD_NAMES, METHOD_CODES), FE("dither", tm_job_t, quant.dither, DITHER_NAMES, DITHER_CODES),
        FI("alphaCutoff", tm_job_t, quant.alpha_cut, 1, 255), FN("background", nest_bg_quant) };
    static const fld_t cl[] = { FE("mode", tm_job_t, cells.mode, MODE_NAMES, MODE_CODES), FI("columns", tm_job_t, cells.cols, 0, IC_DIM_MAX), FI("rows", tm_job_t, cells.rows, 0, IC_DIM_MAX),
        FI("alphaCutoff", tm_job_t, cells.alpha_cut, 1, 255), FN("background", nest_bg_cells), FN("profile", nest_profile) };
    const char* fn = magic ? OPNAME[OP_CELLS] : OPNAME[OP_SIXEL];
    tm_job_t* j = (tm_job_t*)dyn_nat_calloc(1, sizeof *j);
    imgarg_t ia;
    view_t v;
    JSValue r = JS_EXCEPTION;
    (void)this_val;
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "dyna:term %s: an image is required", fn);
        goto out;
    }
    if (image_arg(ctx, argv[0], fn, &ia))
        goto out;
    j->op = magic ? OP_CELLS : OP_SIXEL;
    j->quant.alloc = img_alloc;
    j->cells.profile.depth = ANSI_DEPTH_TRUE;
    j->cells.profile.caps = ANSI_CAP_MODERN;
    if (magic ? read_opts(ctx, argc, argv, 1, cl, (int)countof(cl), j, fn, NULL) : read_opts(ctx, argc, argv, 1, sx, (int)countof(sx), j, fn, NULL)) {
        imgarg_free(ctx, &ia);
        goto out;
    }
    if (view_arg(ctx, ia.data, fn, &v)) {
        imgarg_free(ctx, &ia);
        goto out;
    }
    imgarg_free(ctx, &ia);
    if (v.n != (size_t)ia.w * (size_t)ia.h * (size_t)ia.ch) {
        JS_ThrowRangeError(ctx, "dyna:term %s: data has %zu bytes, width * height * channels is %zu", fn, v.n, (size_t)ia.w * (size_t)ia.h * (size_t)ia.ch);
        JS_FreeValue(ctx, v.buf);
        goto out;
    }
    j->img.px = v.p;
    j->img.w = ia.w;
    j->img.h = ia.h;
    j->img.channels = ia.ch;
    r = job_run(ctx, j, (size_t)ia.w * (size_t)ia.h, TM_IMG_XOVER_PIXELS);
    JS_FreeValue(ctx, v.buf);
out:
    dyn_nat_free(j);
    return r;
}

static JSValue api_iterm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const fld_t f[] = { FN("name", nest_name), FN("width", nest_width), FN("height", nest_height), FB("stretch", tm_job_t, iterm.stretch), FB("noMove", tm_job_t, iterm.no_move),
        FE("terminator", tm_job_t, iterm.st, TERM_NAMES, TERM_CODES) };
    const char* fn = OPNAME[OP_ITERM];
    tm_job_t* j = (tm_job_t*)dyn_nat_calloc(1, sizeof *j);
    view_t v;
    JSValue r = JS_EXCEPTION;
    (void)this_val;
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->op = OP_ITERM;
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "dyna:term %s: PNG data is required", fn);
        goto out;
    }
    if (read_opts(ctx, argc, argv, 1, f, (int)countof(f), j, fn, NULL))
        goto out;
    if (view_arg(ctx, argv[0], fn, &v))
        goto out;
    j->data = v.p;
    j->len = v.n;
    r = job_run(ctx, j, j->len, TM_IMG_XOVER_BYTES);
    JS_FreeValue(ctx, v.buf);
out:
    if (j)
        JS_FreeCString(ctx, j->cs);
    dyn_nat_free(j);
    return r;
}

static JSValue api_info(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    view_t v;
    int w, h, rc;
    JSValue o;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term image.info: PNG data is required");
    if (view_arg(ctx, argv[0], "image.info", &v))
        return JS_EXCEPTION;
    rc = ic_png_info(v.p, v.n, &w, &h);
    JS_FreeValue(ctx, v.buf);
    if (rc < 0)
        return img_throw(ctx, "image.info", rc);
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (JS_SetPropertyStr(ctx, o, "width", JS_NewInt32(ctx, w)) < 0 || JS_SetPropertyStr(ctx, o, "height", JS_NewInt32(ctx, h)) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static int reply_object(JSContext* ctx, JSValueConst o, const uint8_t* p, const ic_kreply_t* r)
{
    JSValue keys = JS_NewObject(ctx);
    int k;
    if (JS_IsException(keys))
        return -1;
    for (k = 0; k < IC_REPLY_KEYS; k++) {
        char name[2] = { (char)(k < 26 ? 'a' + k : 'A' + k - 26), 0 };
        if (!r->val_len[k] || name[0] == 'i' || name[0] == 'I' || name[0] == 'p')
            continue;
        if (JS_DefinePropertyValueStr(ctx, keys, name, JS_NewStringLen(ctx, (const char*)p + r->val[k], r->val_len[k]), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, keys);
            return -1;
        }
    }
    if (JS_DefinePropertyValueStr(ctx, o, "id", JS_NewUint32(ctx, r->id), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "number", JS_NewUint32(ctx, r->number), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "placement", JS_NewUint32(ctx, r->placement), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "ok", JS_NewBool(ctx, r->ok), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "code", JS_NewStringLen(ctx, (const char*)p + r->code, r->code_len), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "message", JS_NewStringLen(ctx, (const char*)p + r->msg, r->msg_len), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, keys);
        return -1;
    }
    return JS_DefinePropertyValueStr(ctx, o, "keys", keys, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue api_reply(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const fn = "image.kitty.parseReply";
    uint8_t copy[IC_REPLY_MAX];
    ic_kreply_t r;
    size_t n;
    JSValue o;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term %s: data is required", fn);
    if (JS_IsString(argv[0])) {
        const char* s = JS_ToCStringLen(ctx, &n, argv[0]);
        if (!s)
            return JS_EXCEPTION;
        if (n <= sizeof copy)
            memcpy(copy, s, n);
        JS_FreeCString(ctx, s);
    } else {
        view_t v;
        if (view_arg(ctx, argv[0], fn, &v))
            return JS_EXCEPTION;
        n = v.n;
        if (n <= sizeof copy)
            memcpy(copy, v.p, n);
        JS_FreeValue(ctx, v.buf);
    }
    if (n > sizeof copy || ic_kitty_reply(copy, n, &r))
        return JS_NULL;
    o = JS_NewObject(ctx);
    if (JS_IsException(o) || !reply_object(ctx, o, copy, &r))
        return o;
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static const JSCFunctionListEntry tm_kitty_funcs[] = {
    JS_CFUNC_DEF("parseReply", 1, api_reply),
    JS_CFUNC_MAGIC_DEF("transmit", 2, api_send, 0),
    JS_CFUNC_MAGIC_DEF("frame", 2, api_send, 1),
    JS_CFUNC_MAGIC_DEF("place", 1, api_simple, OP_PLACE),
    JS_CFUNC_MAGIC_DEF("remove", 1, api_simple, OP_DELETE),
    JS_CFUNC_MAGIC_DEF("animate", 1, api_simple, OP_ANIMATE),
    JS_CFUNC_MAGIC_DEF("compose", 1, api_simple, OP_COMPOSE),
    JS_CFUNC_MAGIC_DEF("query", 1, api_simple, OP_QUERY),
    JS_CFUNC_MAGIC_DEF("placeholders", 1, api_simple, OP_PLACEHOLDERS),
};

static const JSCFunctionListEntry tm_image_funcs[] = {
    JS_CFUNC_MAGIC_DEF("sixel", 2, api_pixels, 0),
    JS_CFUNC_MAGIC_DEF("cells", 2, api_pixels, 1),
    JS_CFUNC_DEF("iterm2", 2, api_iterm),
    JS_CFUNC_DEF("info", 1, api_info),
    JS_PROP_INT32_DEF("maxSide", IC_SIDE_MAX, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("maxPixels", (int)IC_PIXELS_MAX, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("maxBytes", (int)IC_DATA_MAX, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("maxColors", IC_COLORS_MAX, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("maxPlaceholders", IC_PLACEHOLDERS, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("chunkSize", IC_CHUNK, JS_PROP_ENUMERABLE),
};

int tm_image_exports(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExport(ctx, m, "image");
}

int tm_image_init(JSContext* ctx, JSModuleDef* m)
{
    JSValue img = JS_NewObject(ctx), kitty = JS_NewObject(ctx);
    if (JS_IsException(img) || JS_IsException(kitty))
        goto fail;
    if (JS_SetPropertyFunctionList(ctx, img, tm_image_funcs, (int)countof(tm_image_funcs)) < 0 || JS_SetPropertyFunctionList(ctx, kitty, tm_kitty_funcs, (int)countof(tm_kitty_funcs)) < 0)
        goto fail;
    if (JS_SetPropertyStr(ctx, img, "kitty", kitty) < 0) {
        kitty = JS_UNDEFINED;
        goto fail;
    }
    kitty = JS_UNDEFINED;
    if (JS_SetModuleExport(ctx, m, "image", img) < 0)
        return -1;
    return 0;
fail:
    JS_FreeValue(ctx, img);
    JS_FreeValue(ctx, kitty);
    return -1;
}

#endif
