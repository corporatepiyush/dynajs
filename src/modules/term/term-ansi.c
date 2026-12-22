#include <limits.h>
#include <unistd.h>

#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

enum {
    OP_SGR,
    OP_PAINT,
    OP_DOWN,
    OP_CUR_TO,
    OP_CUR_MOVE,
    OP_CUR_COL,
    OP_SAVE,
    OP_RESTORE,
    OP_VISIBLE,
    OP_SHAPE,
    OP_ED,
    OP_EL,
    OP_ECH,
    OP_SCROLL,
    OP_REGION,
    OP_MODE,
    OP_SOFT,
    OP_LINK_OPEN,
    OP_LINK_CLOSE,
    OP_LINK,
    OP_NOTIFY,
    OP_PROGRESS,
    OP_MARK,
    OP_CWD,
    OP_CLIP,
    OP_SANITIZE,
    OP_STRIP
};

static const char* const OPNAME[] = { "ansi.sgr", "ansi.paint", "ansi.downsample", "ansi.cursorTo", "ansi.cursorMove", "ansi.cursorColumn", "ansi.cursorSave", "ansi.cursorRestore",
    "ansi.cursorVisible", "ansi.cursorShape", "ansi.eraseDisplay", "ansi.eraseLine", "ansi.eraseChars", "ansi.scroll", "ansi.scrollRegion", "ansi.mode", "ansi.softReset",
    "ansi.hyperlink", "ansi.hyperlinkEnd", "ansi.link", "ansi.notify", "ansi.progress", "ansi.mark", "ansi.cwd", "ansi.clipboard", "ansi.sanitize", "ansi.strip" };

typedef struct {
    int i[4];
    const char* s[3];
    size_t sn[3];
    JSValue sv[3];
    int ns;
    ansi_style_t st;
    ansi_profile_t pr;
    unsigned fl;
    const char** schemes;
    const char** sch_own;
    size_t nsch;
    uint8_t* bytes;
    size_t bn;
} tm_args_t;

static void args_free(JSContext* ctx, tm_args_t* a)
{
    size_t k;
    int j;
    for (j = 0; j < a->ns; j++)
        JS_FreeCString(ctx, a->s[j]);
    for (k = 0; k < a->nsch; k++)
        JS_FreeCString(ctx, a->sch_own[k]);
    js_free(ctx, (void*)a->schemes);
    js_free(ctx, (void*)a->sch_own);
    js_free(ctx, a->bytes);
}

static int add_str(JSContext* ctx, tm_args_t* a, JSValueConst v, const char* fn, const char* what)
{
    int j = a->ns;
    if (tm_text(ctx, v, fn, what, &a->s[j], &a->sn[j]))
        return -1;
    a->ns++;
    return 0;
}

static int enum_arg(JSContext* ctx, JSValueConst v, const char* fn, const char* what, const char* const* names, int n, int* out)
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
            *out = k;
            return 0;
        }
    JS_FreeCString(ctx, s);
    JS_ThrowTypeError(ctx, "dyna:term %s: unknown %s", fn, what);
    return -1;
}

static int hexv(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int color_arg(JSContext* ctx, JSValueConst v, const char* fn, ansi_color_t* c)
{
    memset(c, 0, sizeof *c);
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (JS_IsNumber(v)) {
        int i;
        if (tm_int(ctx, v, fn, "color index", 0, 255, &i))
            return -1;
        c->kind = 1;
        c->a = (uint8_t)i;
        return 0;
    }
    if (JS_IsString(v)) {
        const char* s;
        size_t n;
        int h[6], k, ok = 1;
        s = JS_ToCStringLen(ctx, &n, v);
        if (!s)
            return -1;
        if ((n != 4 && n != 7) || s[0] != '#')
            ok = 0;
        for (k = 0; ok && k < (int)n - 1; k++) {
            h[k] = hexv((unsigned char)s[k + 1]);
            if (h[k] < 0)
                ok = 0;
        }
        if (ok) {
            c->kind = 2;
            if (n == 4) {
                c->a = (uint8_t)(h[0] * 17);
                c->b = (uint8_t)(h[1] * 17);
                c->c = (uint8_t)(h[2] * 17);
            } else {
                c->a = (uint8_t)(h[0] * 16 + h[1]);
                c->b = (uint8_t)(h[2] * 16 + h[3]);
                c->c = (uint8_t)(h[4] * 16 + h[5]);
            }
        }
        JS_FreeCString(ctx, s);
        if (!ok)
            JS_ThrowTypeError(ctx, "dyna:term %s: a color string must be #rgb or #rrggbb", fn);
        return ok ? 0 : -1;
    }
    {
        int isarr = JS_IsArray(ctx, v), k, ch[3];
        JSValue len;
        if (isarr < 0)
            return -1;
        if (!isarr) {
            JS_ThrowTypeError(ctx, "dyna:term %s: a color is an index, a #hex string, [r, g, b] or null", fn);
            return -1;
        }
        if (tm_prop(ctx, v, "length", &len))
            return -1;
        k = tm_int(ctx, len, fn, "color array length", 3, 3, &ch[0]);
        JS_FreeValue(ctx, len);
        if (k)
            return -1;
        for (k = 0; k < 3; k++) {
            JSValue e = JS_GetPropertyUint32(ctx, v, (uint32_t)k);
            int r;
            if (JS_IsException(e))
                return -1;
            r = tm_int(ctx, e, fn, "color channel", 0, 255, &ch[k]);
            JS_FreeValue(ctx, e);
            if (r)
                return -1;
        }
        c->kind = 2;
        c->a = (uint8_t)ch[0];
        c->b = (uint8_t)ch[1];
        c->c = (uint8_t)ch[2];
        return 0;
    }
}

static const char* const ULNAMES[] = { "none", "single", "double", "curly", "dotted", "dashed" };

static int style_arg(JSContext* ctx, JSValueConst o, const char* fn, ansi_style_t* st)
{
    static const char* const keys[] = { "fg", "bg", "underlineColor", "bold", "dim", "italic", "underline", "blink", "inverse", "hidden", "strikethrough", "overline" };
    static const unsigned bits[] = { 0, 0, 0, ANSI_BOLD, ANSI_DIM, ANSI_ITALIC, 0, ANSI_BLINK, ANSI_INVERSE, ANSI_HIDDEN, ANSI_STRIKE, ANSI_OVERLINE };
    int k;
    memset(st, 0, sizeof *st);
    if (JS_IsUndefined(o) || JS_IsNull(o))
        return 0;
    if (!JS_IsObject(o) || JS_IsFunction(ctx, o)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: style must be an object", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, o, keys, (int)countof(keys)))
        return -1;
    for (k = 0; k < (int)countof(keys); k++) {
        JSValue v;
        int r = 0, b;
        if (tm_prop(ctx, o, keys[k], &v))
            return -1;
        if (!JS_IsUndefined(v)) {
            if (k == 0)
                r = color_arg(ctx, v, fn, &st->fg);
            else if (k == 1)
                r = color_arg(ctx, v, fn, &st->bg);
            else if (k == 2)
                r = color_arg(ctx, v, fn, &st->ul);
            else if (k == 6) {
                if (JS_IsBool(v)) {
                    r = tm_bool(ctx, v, fn, "underline", &b);
                    if (!r && b)
                        st->attrs |= ANSI_UL_SINGLE << ANSI_UL_SHIFT;
                } else {
                    r = enum_arg(ctx, v, fn, "underline style", ULNAMES, 6, &b);
                    if (!r)
                        st->attrs |= (unsigned)b << ANSI_UL_SHIFT;
                }
            } else {
                r = tm_bool(ctx, v, fn, keys[k], &b);
                if (!r && b)
                    st->attrs |= bits[k];
            }
        }
        JS_FreeValue(ctx, v);
        if (r)
            return -1;
    }
    return 0;
}

static int profile_arg(JSContext* ctx, JSValueConst o, const char* fn, ansi_profile_t* pr)
{
    static const char* const keys[] = { "depth", "underlineStyles", "underlineColor", "overline", "colon" };
    static const unsigned bits[] = { 0, ANSI_CAP_UL_STYLES, ANSI_CAP_UL_COLOR, ANSI_CAP_OVERLINE, ANSI_CAP_COLON };
    int k;
    pr->depth = ANSI_DEPTH_TRUE;
    pr->caps = ANSI_CAP_MODERN;
    if (JS_IsUndefined(o) || JS_IsNull(o))
        return 0;
    if (!JS_IsObject(o) || JS_IsFunction(ctx, o)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: profile must be an object", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, o, keys, (int)countof(keys)))
        return -1;
    for (k = 0; k < (int)countof(keys); k++) {
        JSValue v;
        int r = 0, b;
        if (tm_prop(ctx, o, keys[k], &v))
            return -1;
        if (!JS_IsUndefined(v)) {
            if (k == 0) {
                r = tm_int(ctx, v, fn, "depth", 0, 24, &b);
                if (!r && b != 0 && b != 4 && b != 8 && b != 24) {
                    JS_ThrowRangeError(ctx, "dyna:term %s: depth must be 0, 4, 8 or 24", fn);
                    r = -1;
                }
                if (!r)
                    pr->depth = b;
            } else {
                r = tm_bool(ctx, v, fn, keys[k], &b);
                if (!r)
                    pr->caps = b ? (pr->caps | bits[k]) : (pr->caps & ~bits[k]);
            }
        }
        JS_FreeValue(ctx, v);
        if (r)
            return -1;
    }
    return 0;
}

static int strict_opts(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* const* keys, int n, const char* fn, JSValue* vals)
{
    int k;
    for (k = 0; k < n; k++)
        vals[k] = JS_UNDEFINED;
    if (argc <= idx || JS_IsUndefined(argv[idx]) || JS_IsNull(argv[idx]))
        return 0;
    if (dyn_opts_bag(ctx, argc, argv, idx, keys, n, fn))
        return -1;
    for (k = 0; k < n; k++)
        if (tm_prop(ctx, argv[idx], keys[k], &vals[k])) {
            while (k--)
                JS_FreeValue(ctx, vals[k]);
            return -1;
        }
    return 0;
}

static void free_vals(JSContext* ctx, JSValue* v, int n)
{
    int k;
    for (k = 0; k < n; k++)
        JS_FreeValue(ctx, v[k]);
}

static const char* const MODE_NAMES[] = { "wrap", "cursor", "mouse", "mouseDrag", "mouseAny", "focus", "mouseSgr", "altScreen", "paste", "sync", "graphemes", "colorScheme", "resize" };
static const int MODE_NUMS[] = { 7, 25, 1000, 1002, 1003, 1004, 1006, 1049, 2004, 2026, 2027, 2031, 2048 };

static int parse(JSContext* ctx, int op, int argc, JSValueConst* argv, tm_args_t* a)
{
    const char* fn = OPNAME[op];
    JSValueConst u = JS_UNDEFINED;
#define ARG(k) (argc > (k) ? argv[k] : u)
#define NEED(k)                                                                  \
    if (argc <= (k)) {                                                           \
        JS_ThrowTypeError(ctx, "dyna:term %s: missing argument %d", fn, (k) + 1); \
        return -1;                                                               \
    }
    switch (op) {
    case OP_SGR:
        return style_arg(ctx, ARG(0), fn, &a->st) || profile_arg(ctx, ARG(1), fn, &a->pr);
    case OP_PAINT:
        NEED(0)
        return add_str(ctx, a, argv[0], fn, "text") || style_arg(ctx, ARG(1), fn, &a->st) || profile_arg(ctx, ARG(2), fn, &a->pr);
    case OP_CUR_TO:
        NEED(1)
        return tm_int(ctx, argv[0], fn, "row", 1, ANSI_COORD_MAX, &a->i[0]) || tm_int(ctx, argv[1], fn, "column", 1, ANSI_COORD_MAX, &a->i[1]);
    case OP_CUR_MOVE: {
        static const char* const dirs[] = { "up", "down", "forward", "back" };
        NEED(1)
        if (enum_arg(ctx, argv[0], fn, "direction", dirs, 4, &a->i[0]) || tm_int(ctx, argv[1], fn, "count", 0, ANSI_COORD_MAX, &a->i[1]))
            return -1;
        a->i[0] = "ABCD"[a->i[0]];
        return 0;
    }
    case OP_CUR_COL:
        NEED(0)
        return tm_int(ctx, argv[0], fn, "column", 1, ANSI_COORD_MAX, &a->i[0]);
    case OP_SAVE:
    case OP_RESTORE:
    case OP_SOFT:
    case OP_LINK_CLOSE:
        return 0;
    case OP_VISIBLE:
        NEED(0)
        return tm_bool(ctx, argv[0], fn, "visible", &a->i[0]);
    case OP_SHAPE: {
        static const char* const shapes[] = { "default", "block", "underline", "bar" };
        int blink = 0;
        NEED(0)
        if (enum_arg(ctx, argv[0], fn, "shape", shapes, 4, &a->i[0]))
            return -1;
        if (argc > 1 && !JS_IsUndefined(argv[1]) && tm_bool(ctx, argv[1], fn, "blink", &blink))
            return -1;
        a->i[0] = a->i[0] == 0 ? 0 : 2 * a->i[0] - 1 + (blink ? 0 : 1);
        return 0;
    }
    case OP_ED: {
        static const char* const m[] = { "below", "above", "all", "scrollback" };
        NEED(0)
        return enum_arg(ctx, argv[0], fn, "mode", m, 4, &a->i[0]);
    }
    case OP_EL: {
        static const char* const m[] = { "end", "start", "all" };
        NEED(0)
        return enum_arg(ctx, argv[0], fn, "mode", m, 3, &a->i[0]);
    }
    case OP_ECH:
        NEED(0)
        return tm_int(ctx, argv[0], fn, "count", 1, ANSI_COORD_MAX, &a->i[0]);
    case OP_SCROLL:
        NEED(0)
        return tm_int(ctx, argv[0], fn, "lines", -ANSI_COORD_MAX, ANSI_COORD_MAX, &a->i[0]);
    case OP_REGION:
        if ((argc > 0 && !JS_IsUndefined(argv[0])) != (argc > 1 && !JS_IsUndefined(argv[1]))) {
            JS_ThrowTypeError(ctx, "dyna:term %s: pass both top and bottom, or neither", fn);
            return -1;
        }
        if (argc > 1 && !JS_IsUndefined(argv[0]))
            return tm_int(ctx, argv[0], fn, "top", 1, ANSI_COORD_MAX, &a->i[0]) || tm_int(ctx, argv[1], fn, "bottom", 1, ANSI_COORD_MAX, &a->i[1]);
        return 0;
    case OP_MODE: {
        NEED(1)
        if (JS_IsString(argv[0])) {
            int k;
            if (enum_arg(ctx, argv[0], fn, "mode name", MODE_NAMES, (int)countof(MODE_NAMES), &k))
                return -1;
            a->i[0] = MODE_NUMS[k];
        } else if (tm_int(ctx, argv[0], fn, "mode", 1, 9999, &a->i[0]))
            return -1;
        a->i[2] = 1;
        if (tm_bool(ctx, argv[1], fn, "on", &a->i[1]))
            return -1;
        if (argc > 2 && !JS_IsUndefined(argv[2]) && tm_bool(ctx, argv[2], fn, "private", &a->i[2]))
            return -1;
        return 0;
    }
    case OP_LINK_OPEN:
    case OP_LINK: {
        static const char* const keys[] = { "id", "schemes" };
        JSValue v[2];
        int bi = op == OP_LINK ? 1 : 0, r = 0;
        NEED(bi)
        if (op == OP_LINK && add_str(ctx, a, argv[0], fn, "text"))
            return -1;
        if (add_str(ctx, a, argv[bi], fn, "uri"))
            return -1;
        if (strict_opts(ctx, argc, argv, bi + 1, keys, 2, fn, v))
            return -1;
        if (!JS_IsUndefined(v[0]))
            r = add_str(ctx, a, v[0], fn, "id");
        if (!r && !JS_IsUndefined(v[1])) {
            JSValue len;
            int isarr = JS_IsArray(ctx, v[1]), n = 0, k;
            if (isarr < 0)
                r = -1;
            else if (!isarr) {
                JS_ThrowTypeError(ctx, "dyna:term %s: schemes must be an array of strings", fn);
                r = -1;
            } else if (tm_prop(ctx, v[1], "length", &len))
                r = -1;
            else {
                r = tm_int(ctx, len, fn, "schemes length", 0, 64, &n);
                JS_FreeValue(ctx, len);
            }
            if (!r) {
                a->schemes = (const char**)js_mallocz(ctx, sizeof(char*) * ((size_t)n + 1));
                a->sch_own = (const char**)js_mallocz(ctx, sizeof(char*) * ((size_t)n + 1));
                if (!a->schemes || !a->sch_own)
                    r = -1;
            }
            for (k = 0; !r && k < n; k++) {
                JSValue e = JS_GetPropertyUint32(ctx, v[1], (uint32_t)k);
                const char* s;
                size_t sl;
                if (JS_IsException(e)) {
                    r = -1;
                    break;
                }
                if (!JS_IsString(e)) {
                    JS_ThrowTypeError(ctx, "dyna:term %s: schemes must be an array of strings", fn);
                    JS_FreeValue(ctx, e);
                    r = -1;
                    break;
                }
                s = JS_ToCStringLen(ctx, &sl, e);
                JS_FreeValue(ctx, e);
                if (!s) {
                    r = -1;
                    break;
                }
                a->sch_own[a->nsch++] = s;
                a->schemes[k] = s;
                if (strlen(s) != sl) {
                    JS_ThrowTypeError(ctx, "dyna:term %s: a scheme holds a NUL byte", fn);
                    r = -1;
                }
            }
            if (!r)
                a->schemes[n] = NULL;
        }
        free_vals(ctx, v, 2);
        return r;
    }
    case OP_NOTIFY: {
        static const char* const keys[] = { "title" };
        JSValue v[1];
        int r;
        NEED(0)
        if (add_str(ctx, a, argv[0], fn, "body") || strict_opts(ctx, argc, argv, 1, keys, 1, fn, v))
            return -1;
        r = JS_IsUndefined(v[0]) ? 0 : add_str(ctx, a, v[0], fn, "title");
        a->i[0] = !JS_IsUndefined(v[0]);
        free_vals(ctx, v, 1);
        return r;
    }
    case OP_PROGRESS: {
        static const char* const st[] = { "remove", "normal", "error", "indeterminate", "warning" };
        NEED(0)
        if (enum_arg(ctx, argv[0], fn, "state", st, 5, &a->i[0]))
            return -1;
        if (argc > 1 && !JS_IsUndefined(argv[1]))
            return tm_int(ctx, argv[1], fn, "percent", 0, 100, &a->i[1]);
        return 0;
    }
    case OP_MARK: {
        static const char* const kinds[] = { "prompt", "input", "output", "done" };
        static const char* const keys[] = { "exitCode", "options" };
        JSValue v[2];
        int r = 0;
        NEED(0)
        if (enum_arg(ctx, argv[0], fn, "kind", kinds, 4, &a->i[0]))
            return -1;
        a->i[0] = "ABCD"[a->i[0]];
        a->i[1] = -1;
        if (strict_opts(ctx, argc, argv, 1, keys, 2, fn, v))
            return -1;
        if (!JS_IsUndefined(v[0]))
            r = tm_int(ctx, v[0], fn, "exitCode", 0, 255, &a->i[1]);
        if (!r && !JS_IsUndefined(v[1]))
            r = add_str(ctx, a, v[1], fn, "options");
        free_vals(ctx, v, 2);
        return r;
    }
    case OP_CWD:
        NEED(0)
        if (add_str(ctx, a, argv[0], fn, "path"))
            return -1;
        if (argc > 1 && !JS_IsUndefined(argv[1]))
            return add_str(ctx, a, argv[1], fn, "host");
        return 0;
    case OP_CLIP:
        NEED(0)
        if (tm_bytes(ctx, argv[0], fn, ANSI_CLIP_MAX, &a->bytes, &a->bn))
            return -1;
        if (argc > 1 && !JS_IsUndefined(argv[1]))
            return add_str(ctx, a, argv[1], fn, "selection");
        return 0;
    case OP_SANITIZE: {
        static const char* const keys[] = { "keepNewlines", "keepTabs", "visible", "stripSequences" };
        static const unsigned bits[] = { ANSI_SAN_KEEP_NL, ANSI_SAN_KEEP_TAB, ANSI_SAN_VISIBLE, ANSI_SAN_STRIP_SEQ };
        JSValue v[4];
        int k, r = 0, b;
        NEED(0)
        if (add_str(ctx, a, argv[0], fn, "text") || strict_opts(ctx, argc, argv, 1, keys, 4, fn, v))
            return -1;
        for (k = 0; !r && k < 4; k++)
            if (!JS_IsUndefined(v[k])) {
                r = tm_bool(ctx, v[k], fn, keys[k], &b);
                if (!r && b)
                    a->fl |= bits[k];
            }
        free_vals(ctx, v, 4);
        return r;
    }
    case OP_STRIP:
        NEED(0)
        a->fl = ANSI_SAN_STRIP_SEQ | ANSI_SAN_KEEP_NL | ANSI_SAN_KEEP_TAB;
        return add_str(ctx, a, argv[0], fn, "text");
    default:
        return -1;
    }
#undef ARG
#undef NEED
}

static ptrdiff_t call(int op, char* o, size_t c, const tm_args_t* a)
{
    switch (op) {
    case OP_SGR:
        return ansi_sgr(o, c, &a->st, a->pr);
    case OP_CUR_TO:
        return ansi_cursor_to(o, c, a->i[0], a->i[1]);
    case OP_CUR_MOVE:
        return ansi_cursor_move(o, c, a->i[0], a->i[1]);
    case OP_CUR_COL:
        return ansi_cursor_col(o, c, a->i[0]);
    case OP_SAVE:
        return ansi_cursor_save(o, c);
    case OP_RESTORE:
        return ansi_cursor_restore(o, c);
    case OP_VISIBLE:
        return ansi_mode(o, c, ANSI_MODE_CURSOR, a->i[0], 1);
    case OP_SHAPE:
        return ansi_cursor_shape(o, c, a->i[0]);
    case OP_ED:
        return ansi_erase_display(o, c, a->i[0]);
    case OP_EL:
        return ansi_erase_line(o, c, a->i[0]);
    case OP_ECH:
        return ansi_erase_chars(o, c, a->i[0]);
    case OP_SCROLL:
        return ansi_scroll(o, c, a->i[0]);
    case OP_REGION:
        return ansi_scroll_region(o, c, a->i[0], a->i[1]);
    case OP_MODE:
        return ansi_mode(o, c, a->i[0], a->i[1], a->i[2]);
    case OP_SOFT:
        return ansi_soft_reset(o, c);
    case OP_LINK_OPEN:
        return ansi_link_open(o, c, a->s[0], a->sn[0], a->ns > 1 ? a->s[1] : NULL, a->ns > 1 ? a->sn[1] : 0, a->schemes);
    case OP_LINK_CLOSE:
        return ansi_link_close(o, c);
    case OP_NOTIFY:
        return a->i[0] ? ansi_notify777(o, c, a->s[1], a->sn[1], a->s[0], a->sn[0]) : ansi_notify9(o, c, a->s[0], a->sn[0]);
    case OP_PROGRESS:
        return ansi_progress(o, c, a->i[0], a->i[1]);
    case OP_MARK:
        return ansi_mark(o, c, a->i[0], a->i[1], a->ns ? a->s[0] : NULL, a->ns ? a->sn[0] : 0);
    case OP_CWD:
        return ansi_cwd(o, c, a->ns > 1 ? a->s[1] : NULL, a->ns > 1 ? a->sn[1] : 0, a->s[0], a->sn[0]);
    case OP_CLIP:
        return ansi_clip_write(o, c, a->ns ? a->s[0] : NULL, a->ns ? a->sn[0] : 0, a->bytes, a->bn);
    case OP_SANITIZE:
    case OP_STRIP:
        return ansi_sanitize(o, c, (const uint8_t*)a->s[0], a->sn[0], a->fl);
    default:
        return ANSI_E_RANGE;
    }
}

static ptrdiff_t call_composite(int op, char* o, size_t c, const tm_args_t* a)
{
    ptrdiff_t n1, n2, n3;
    size_t total, off;
    unsigned fl = ANSI_SAN_KEEP_NL | ANSI_SAN_KEEP_TAB;
    char* o1 = o;
    if (op == OP_PAINT) {
        n1 = ansi_sgr(NULL, 0, &a->st, a->pr);
        n2 = ansi_sanitize(NULL, 0, (const uint8_t*)a->s[0], a->sn[0], fl);
        n3 = ansi_sgr_reset(NULL, 0);
    } else {
        n1 = ansi_link_open(NULL, 0, a->s[1], a->sn[1], a->ns > 2 ? a->s[2] : NULL, a->ns > 2 ? a->sn[2] : 0, a->schemes);
        n2 = ansi_sanitize(NULL, 0, (const uint8_t*)a->s[0], a->sn[0], fl);
        n3 = ansi_link_close(NULL, 0);
    }
    if (n1 < 0)
        return n1;
    if (n2 < 0)
        return n2;
    total = (size_t)n1 + (size_t)n2 + (size_t)n3;
    if (c < total)
        return (ptrdiff_t)total;
    off = 0;
    if (op == OP_PAINT) {
        n1 = ansi_sgr(o1 + off, c - off, &a->st, a->pr);
        off += (size_t)n1;
        n2 = ansi_sanitize(o1 + off, c - off, (const uint8_t*)a->s[0], a->sn[0], fl);
        off += (size_t)n2;
        n3 = ansi_sgr_reset(o1 + off, c - off);
    } else {
        n1 = ansi_link_open(o1 + off, c - off, a->s[1], a->sn[1], a->ns > 2 ? a->s[2] : NULL, a->ns > 2 ? a->sn[2] : 0, a->schemes);
        off += (size_t)n1;
        n2 = ansi_sanitize(o1 + off, c - off, (const uint8_t*)a->s[0], a->sn[0], fl);
        off += (size_t)n2;
        n3 = ansi_link_close(o1 + off, c - off);
    }
    return (ptrdiff_t)(off + (size_t)n3);
}

static JSValue run(JSContext* ctx, int op, int argc, JSValueConst* argv)
{
    tm_args_t a;
    char stack[512], *heap = NULL, *out = stack;
    ptrdiff_t n, n2;
    JSValue r;
    int composite = op == OP_PAINT || op == OP_LINK;
    memset(&a, 0, sizeof a);
    if (parse(ctx, op, argc, argv, &a)) {
        args_free(ctx, &a);
        return JS_EXCEPTION;
    }
    n = composite ? call_composite(op, stack, sizeof stack, &a) : call(op, stack, sizeof stack, &a);
    if (n < 0) {
        r = tm_throw_code(ctx, OPNAME[op], n);
        args_free(ctx, &a);
        return r;
    }
    if ((size_t)n > sizeof stack) {
        heap = (char*)js_malloc(ctx, (size_t)n);
        if (!heap) {
            args_free(ctx, &a);
            return JS_EXCEPTION;
        }
        out = heap;
        n2 = composite ? call_composite(op, heap, (size_t)n, &a) : call(op, heap, (size_t)n, &a);
        if (n2 != n) {
            js_free(ctx, heap);
            args_free(ctx, &a);
            return JS_ThrowInternalError(ctx, "dyna:term %s: size changed between passes", OPNAME[op]);
        }
    }
    r = JS_NewStringLenWtf8(ctx, out, (size_t)n);
    js_free(ctx, heap);
    args_free(ctx, &a);
    return r;
}

static JSValue tm_ansi_op(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    (void)this_val;
    return run(ctx, magic, argc, argv);
}

static JSValue tm_ansi_downsample(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ansi_color_t c, d;
    int depth;
    char hex[8];
    static const char hx[] = "0123456789abcdef";
    (void)this_val;
    if (argc < 2) {
        return JS_ThrowTypeError(ctx, "dyna:term ansi.downsample: color and depth are required");
    }
    if (color_arg(ctx, argv[0], OPNAME[OP_DOWN], &c) || tm_int(ctx, argv[1], OPNAME[OP_DOWN], "depth", 0, 24, &depth))
        return JS_EXCEPTION;
    if (depth != 0 && depth != 4 && depth != 8 && depth != 24)
        return JS_ThrowRangeError(ctx, "dyna:term ansi.downsample: depth must be 0, 4, 8 or 24");
    d = ansi_color_down(c, depth);
    if (d.kind == 0)
        return JS_NULL;
    if (d.kind == 1)
        return JS_NewInt32(ctx, d.a);
    hex[0] = '#';
    hex[1] = hx[d.a >> 4];
    hex[2] = hx[d.a & 15];
    hex[3] = hx[d.b >> 4];
    hex[4] = hx[d.b & 15];
    hex[5] = hx[d.c >> 4];
    hex[6] = hx[d.c & 15];
    return JS_NewStringLen(ctx, hex, 7);
}

static JSValue tm_ansi_color_depth(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int fd = 1;
    (void)this_val;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && tm_int(ctx, argv[0], "ansi.colorDepth", "fd", 0, INT_MAX, &fd))
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, ansi_depth_detect(getenv("FORCE_COLOR"), getenv("NO_COLOR"), getenv("COLORTERM"), getenv("TERM"), isatty(fd) == 1));
}

const JSCFunctionListEntry tm_ansi_funcs[] = {
    JS_CFUNC_DEF("colorDepth", 0, tm_ansi_color_depth),
    JS_CFUNC_MAGIC_DEF("sgr", 2, tm_ansi_op, OP_SGR),
    JS_CFUNC_MAGIC_DEF("paint", 3, tm_ansi_op, OP_PAINT),
    JS_CFUNC_DEF("downsample", 2, tm_ansi_downsample),
    JS_CFUNC_MAGIC_DEF("cursorTo", 2, tm_ansi_op, OP_CUR_TO),
    JS_CFUNC_MAGIC_DEF("cursorMove", 2, tm_ansi_op, OP_CUR_MOVE),
    JS_CFUNC_MAGIC_DEF("cursorColumn", 1, tm_ansi_op, OP_CUR_COL),
    JS_CFUNC_MAGIC_DEF("cursorSave", 0, tm_ansi_op, OP_SAVE),
    JS_CFUNC_MAGIC_DEF("cursorRestore", 0, tm_ansi_op, OP_RESTORE),
    JS_CFUNC_MAGIC_DEF("cursorVisible", 1, tm_ansi_op, OP_VISIBLE),
    JS_CFUNC_MAGIC_DEF("cursorShape", 2, tm_ansi_op, OP_SHAPE),
    JS_CFUNC_MAGIC_DEF("eraseDisplay", 1, tm_ansi_op, OP_ED),
    JS_CFUNC_MAGIC_DEF("eraseLine", 1, tm_ansi_op, OP_EL),
    JS_CFUNC_MAGIC_DEF("eraseChars", 1, tm_ansi_op, OP_ECH),
    JS_CFUNC_MAGIC_DEF("scroll", 1, tm_ansi_op, OP_SCROLL),
    JS_CFUNC_MAGIC_DEF("scrollRegion", 2, tm_ansi_op, OP_REGION),
    JS_CFUNC_MAGIC_DEF("mode", 3, tm_ansi_op, OP_MODE),
    JS_CFUNC_MAGIC_DEF("softReset", 0, tm_ansi_op, OP_SOFT),
    JS_CFUNC_MAGIC_DEF("hyperlink", 2, tm_ansi_op, OP_LINK_OPEN),
    JS_CFUNC_MAGIC_DEF("hyperlinkEnd", 0, tm_ansi_op, OP_LINK_CLOSE),
    JS_CFUNC_MAGIC_DEF("link", 3, tm_ansi_op, OP_LINK),
    JS_CFUNC_MAGIC_DEF("notify", 2, tm_ansi_op, OP_NOTIFY),
    JS_CFUNC_MAGIC_DEF("progress", 2, tm_ansi_op, OP_PROGRESS),
    JS_CFUNC_MAGIC_DEF("mark", 2, tm_ansi_op, OP_MARK),
    JS_CFUNC_MAGIC_DEF("cwd", 2, tm_ansi_op, OP_CWD),
    JS_CFUNC_MAGIC_DEF("clipboard", 2, tm_ansi_op, OP_CLIP),
    JS_CFUNC_MAGIC_DEF("sanitize", 2, tm_ansi_op, OP_SANITIZE),
    JS_CFUNC_MAGIC_DEF("strip", 1, tm_ansi_op, OP_STRIP),
    JS_PROP_STRING_DEF("reset", "\x1b[0m", JS_PROP_ENUMERABLE),
};

const int tm_ansi_nfuncs = (int)countof(tm_ansi_funcs);

int tm_style_arg(JSContext* ctx, JSValueConst o, const char* fn, ansi_style_t* st)
{
    return style_arg(ctx, o, fn, st);
}

int tm_profile_arg(JSContext* ctx, JSValueConst o, const char* fn, ansi_profile_t* pr)
{
    return profile_arg(ctx, o, fn, pr);
}

#endif
