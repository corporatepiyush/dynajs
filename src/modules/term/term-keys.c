#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

static JSClassID tm_dec_class_id;

enum {
    K_TYPE,
    K_KEY,
    K_ACTION,
    K_MODS,
    K_TEXT,
    K_SHIFTED,
    K_BASE,
    K_BUTTON,
    K_X,
    K_Y,
    K_FOCUSED,
    K_ROWS,
    K_COLS,
    K_PIXEL_W,
    K_PIXEL_H,
    K_KIND,
    K_DATA,
    K_DROPPED,
    K_TRUNCATED,
    K_UNTERMINATED,
    K_INVALID,
    K_MALFORMED,
    K_OP,
    K_STATUS,
    K_MIME,
    K_PASSWORD,
    K_INTRO,
    K_IN,
    K_ATTRS,
    K_VALUES,
    K_MODE,
    K_STATE,
    K_PRIVATE,
    K_FLAGS,
    K_ROW,
    K_COL,
    K_PAGE,
    K_SCHEME,
    K_TARGET,
    K_INDEX,
    K_R,
    K_G,
    K_B,
    K_VALID,
    K_NAME,
    K_VALUE,
    K_HEIGHT,
    K_WIDTH,
    K_N_KEYS
};

static const char* const KN[K_N_KEYS] = { "type", "key", "action", "mods", "text", "shifted", "base", "button", "x", "y", "focused", "rows", "cols", "pixelWidth", "pixelHeight", "kind", "data", "dropped", "truncated", "unterminated", "invalid", "malformed", "op", "status", "mime", "password", "introducer", "in", "attributes", "values", "mode", "state", "private", "flags", "row", "column", "page", "scheme", "target", "index", "r", "g", "b", "valid", "name", "value", "height", "width" };

enum { V_KEY, V_MOUSE, V_PASTE, V_FOCUS, V_RESIZE, V_REPLY, V_CLIPBOARD, V_UNKNOWN, V_OVERFLOW, V_PRESS, V_REPEAT, V_RELEASE, V_MOVE, V_DRAG, V_WHEEL, V_N };

static const char* const VN[V_N] = { "key", "mouse", "paste", "focus", "resize", "reply", "clipboard", "unknown", "overflow", "press", "repeat", "release", "move", "drag", "wheel" };

static const char* const RKIND[] = { "", "da1", "da2", "mode", "kittyFlags", "cursor", "cursorExt", "textSize", "pixelSize", "colorScheme", "color", "tcap", "version" };
static const char* const COP[] = { "", "read", "write", "wdata", "walias", "other" };
static const char* const CST[] = { NULL, "ok", "data", "done", "enosys", "eperm", "ebusy", "eio", "einval", "efbig", "other" };
static const char* const CTARGET[] = { "", "palette", "foreground", "background", "cursor" };

#define TM_KC_SHAPES 16
#define TM_KC_PROPS 8

typedef struct {
    JSContext* ctx;
    JSRuntime* rt;
    JSAtom k[K_N_KEYS], v[V_N];
    JSAtom kn[TK_KEY_COUNT], ascii[95];
    JSValue arr;
    uint32_t n;
    int err;
    JSShapeCache sh[TM_KC_SHAPES];
    JSAtom pa[TM_KC_PROPS];
    JSValue pv[TM_KC_PROPS];
    int pn;
} tm_kc_t;

static void kc_init(tm_kc_t* c, JSContext* ctx)
{
    memset(c, 0, sizeof *c);
    c->ctx = ctx;
    c->rt = JS_GetRuntime(ctx);
    c->arr = JS_UNDEFINED;
}

static void kc_free(tm_kc_t* c)
{
    int i;
    for (i = 0; i < K_N_KEYS; i++)
        if (c->k[i])
            JS_FreeAtomRT(c->rt, c->k[i]);
    for (i = 0; i < V_N; i++)
        if (c->v[i])
            JS_FreeAtomRT(c->rt, c->v[i]);
    for (i = 0; i < (int)TK_KEY_COUNT; i++)
        if (c->kn[i])
            JS_FreeAtomRT(c->rt, c->kn[i]);
    for (i = 0; i < 95; i++)
        if (c->ascii[i])
            JS_FreeAtomRT(c->rt, c->ascii[i]);
    for (i = 0; i < TM_KC_SHAPES; i++)
        JS_FreeShapeCache(c->rt, &c->sh[i]);
}

static void kc_mark(JSRuntime* rt, const tm_kc_t* c, JS_MarkFunc* mark_func)
{
    int i;
    for (i = 0; i < TM_KC_SHAPES; i++)
        JS_MarkShapeCache(rt, &c->sh[i], mark_func);
}

static JSValue ascii_val(tm_kc_t* c, uint32_t ch)
{
    JSAtom* a = &c->ascii[ch - 0x20];
    if (!*a) {
        char b[2] = { (char)ch, 0 };
        *a = JS_NewAtom(c->ctx, b);
    }
    return *a ? JS_AtomToValue(c->ctx, *a) : JS_EXCEPTION;
}

static JSAtom ka(tm_kc_t* c, int id)
{
    if (!c->k[id])
        c->k[id] = JS_NewAtom(c->ctx, KN[id]);
    return c->k[id];
}

static JSValue vv(tm_kc_t* c, int id)
{
    if (!c->v[id])
        c->v[id] = JS_NewAtom(c->ctx, VN[id]);
    return c->v[id] ? JS_AtomToValue(c->ctx, c->v[id]) : JS_EXCEPTION;
}

static int kput(tm_kc_t* c, int id, JSValue v)
{
    JSAtom a;
    if (JS_IsException(v))
        return -1;
    a = ka(c, id);
    if (!a || c->pn >= TM_KC_PROPS) {
        JS_FreeValue(c->ctx, v);
        return -1;
    }
    c->pa[c->pn] = JS_DupAtom(c->ctx, a);
    c->pv[c->pn++] = v;
    return 0;
}

static int kstr(tm_kc_t* c, int id, const char* s)
{
    return kput(c, id, JS_NewString(c->ctx, s));
}

static int kbytes(tm_kc_t* c, int id, const uint8_t* p, size_t n)
{
    return kput(c, id, dyn_utf8_lossy_string(c->ctx, p, n));
}

static int kint(tm_kc_t* c, int id, int64_t v)
{
    return kput(c, id, JS_NewInt64(c->ctx, v));
}

static int kbool(tm_kc_t* c, int id, int v)
{
    return kput(c, id, JS_NewBool(c->ctx, v));
}

static JSValue keyname(tm_kc_t* c, uint32_t key)
{
    char nb[8];
    const char* nm;
    if (key >= TK_KEY_BASE && key < TK_K_COUNT_END) {
        JSAtom* a = &c->kn[key - TK_KEY_BASE];
        if (!*a) {
            nm = tk_key_name(key, nb);
            *a = JS_NewAtom(c->ctx, nm);
        }
        return *a ? JS_AtomToValue(c->ctx, *a) : JS_EXCEPTION;
    }
    if (key == 0)
        return JS_NewString(c->ctx, "");
    if (key >= 0x20 && key < 0x7f)
        return ascii_val(c, key);
    nm = tk_key_name(key, nb);
    if (!nm) {
        char b[16];
        snprintf(b, sizeof b, "U+%04X", key);
        return JS_NewString(c->ctx, b);
    }
    return JS_NewString(c->ctx, nm);
}

static int ctrl_types(tm_kc_t* c, int ty)
{
    return kput(c, K_TYPE, vv(c, ty));
}

static int put_key(tm_kc_t* c, const tk_event_t* e)
{
    int r = ctrl_types(c, V_KEY) || kput(c, K_KEY, keyname(c, e->key)) || kput(c, K_ACTION, vv(c, V_PRESS + (e->action - 1))) || kint(c, K_MODS, e->mods);
    if (!r && e->len == 1 && e->data[0] >= 0x20 && e->data[0] < 0x7f)
        r = kput(c, K_TEXT, ascii_val(c, e->data[0]));
    else if (!r && e->len)
        r = kbytes(c, K_TEXT, e->data, e->len);
    if (!r && e->shifted)
        r = kput(c, K_SHIFTED, keyname(c, e->shifted));
    if (!r && e->base)
        r = kput(c, K_BASE, keyname(c, e->base));
    return r;
}

static int put_reply(tm_kc_t* c, const tk_event_t* e)
{
    int i, r = ctrl_types(c, V_REPLY) || kstr(c, K_KIND, RKIND[e->what]);
    JSValue arr;
    if (r)
        return r;
    switch (e->what) {
    case TK_R_DA1:
    case TK_R_DA2:
        arr = JS_NewArray(c->ctx);
        if (JS_IsException(arr))
            return -1;
        for (i = 0; i < e->np; i++)
            if (JS_DefinePropertyValueUint32(c->ctx, arr, (uint32_t)i, JS_NewInt32(c->ctx, e->p[i]), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(c->ctx, arr);
                return -1;
            }
        return kput(c, e->what == TK_R_DA1 ? K_ATTRS : K_VALUES, arr);
    case TK_R_DECRPM:
        return kint(c, K_MODE, e->a) || kint(c, K_STATE, e->b) || kbool(c, K_PRIVATE, e->action);
    case TK_R_KITTY_FLAGS:
        return kint(c, K_FLAGS, e->a);
    case TK_R_CPR:
        return kint(c, K_ROW, e->a) || kint(c, K_COL, e->b);
    case TK_R_DECXCPR:
        return kint(c, K_ROW, e->a) || kint(c, K_COL, e->b) || kint(c, K_PAGE, e->c);
    case TK_R_TEXT_SIZE:
        return kint(c, K_ROWS, e->a) || kint(c, K_COLS, e->b);
    case TK_R_PIXEL_SIZE:
        return kint(c, K_HEIGHT, e->a) || kint(c, K_WIDTH, e->b);
    case TK_R_COLOR_SCHEME:
        return kstr(c, K_SCHEME, e->a == 1 ? "dark" : "light");
    case TK_R_COLOR: {
        int t = e->a == 4 ? 1 : e->a == 10 ? 2 : e->a == 11 ? 3 : 4;
        r = kstr(c, K_TARGET, CTARGET[t]);
        if (!r && e->a == 4)
            r = kint(c, K_INDEX, e->b);
        return r || kint(c, K_R, e->p[0]) || kint(c, K_G, e->p[1]) || kint(c, K_B, e->p[2]);
    }
    case TK_R_XTGETTCAP: {
        const uint8_t* eq = e->len ? (const uint8_t*)memchr(e->data, '=', e->len) : NULL;
        size_t nl = eq ? (size_t)(eq - e->data) : e->len;
        r = kbool(c, K_VALID, e->a) || kbytes(c, K_NAME, e->data, nl);
        if (!r && eq)
            r = kbytes(c, K_VALUE, eq + 1, e->len - nl - 1);
        return r || kbool(c, K_MALFORMED, (e->flags & TK_F_BAD) != 0);
    }
    default:
        return kbytes(c, K_TEXT, e->data, e->len);
    }
}

static JSValue event_obj(tm_kc_t* c, const tk_event_t* e)
{
    JSContext* ctx = c->ctx;
    int r = 0, n;
    c->pn = 0;
    switch (e->kind) {
    case TK_KEY:
        r = put_key(c, e);
        break;
    case TK_MOUSE:
        r = ctrl_types(c, V_MOUSE) || kput(c, K_ACTION, vv(c, e->action == TK_MOUSE_PRESS ? V_PRESS : e->action == TK_MOUSE_RELEASE ? V_RELEASE : e->action == TK_MOUSE_MOVE ? V_MOVE : e->action == TK_MOUSE_DRAG ? V_DRAG : V_WHEEL)) || kint(c, K_BUTTON, e->button) || kint(c, K_X, e->a) || kint(c, K_Y, e->b) || kint(c, K_MODS, e->mods);
        break;
    case TK_PASTE:
        r = ctrl_types(c, V_PASTE) || kbytes(c, K_TEXT, e->data, e->len) || kint(c, K_DROPPED, (int64_t)(e->dropped > 0x1fffffffffffffull ? 0x1fffffffffffffull : e->dropped)) || kbool(c, K_TRUNCATED, (e->flags & TK_F_TRUNC) != 0) || kbool(c, K_UNTERMINATED, (e->flags & TK_F_UNTERM) != 0);
        break;
    case TK_FOCUS:
        r = ctrl_types(c, V_FOCUS) || kbool(c, K_FOCUSED, e->action == TK_FOCUS_IN);
        break;
    case TK_RESIZE:
        r = ctrl_types(c, V_RESIZE) || kint(c, K_ROWS, e->a) || kint(c, K_COLS, e->b) || kint(c, K_PIXEL_W, e->c) || kint(c, K_PIXEL_H, e->d);
        break;
    case TK_REPLY:
        r = put_reply(c, e);
        break;
    case TK_CLIP:
        r = ctrl_types(c, V_CLIPBOARD) || kstr(c, K_OP, COP[e->what]) || kput(c, K_STATUS, CST[e->action] ? JS_NewString(ctx, CST[e->action]) : JS_NULL) || kbytes(c, K_DATA, e->data, e->len) || kbool(c, K_INVALID, (e->flags & TK_F_BAD) != 0);
        if (!r && e->auxlen)
            r = kbytes(c, K_MIME, e->aux, e->auxlen);
        if (!r && e->aux2len)
            r = kbytes(c, K_PASSWORD, e->aux2, e->aux2len);
        break;
    case TK_UNKNOWN: {
        char in[2] = { (char)e->what, 0 };
        r = ctrl_types(c, V_UNKNOWN) || kstr(c, K_INTRO, in) || kbytes(c, K_DATA, e->data, e->len) || kbool(c, K_TRUNCATED, (e->flags & TK_F_TRUNC) != 0) || kbool(c, K_MALFORMED, (e->flags & TK_F_BAD) != 0);
        break;
    }
    default:
        r = ctrl_types(c, V_OVERFLOW) || kstr(c, K_IN, e->what == ']' ? "osc" : e->what == 'P' ? "dcs" : "apc");
        break;
    }
    if (r) {
        while (c->pn) {
            c->pn--;
            JS_FreeAtom(ctx, c->pa[c->pn]);
            JS_FreeValue(ctx, c->pv[c->pn]);
        }
        return JS_EXCEPTION;
    }
    n = c->pn;
    c->pn = 0;
    return JS_NewObjectFromProps(ctx, &c->sh[((unsigned)e->kind * 3u + (unsigned)n) % TM_KC_SHAPES], n, c->pa, c->pv);
}

static void on_event(void* ud, const tk_event_t* e)
{
    tm_kc_t* c = (tm_kc_t*)ud;
    JSValue o;
    if (c->err)
        return;
    o = event_obj(c, e);
    if (JS_IsException(o) || JS_DefinePropertyValueUint32(c->ctx, c->arr, c->n++, o, JS_PROP_C_W_E) < 0)
        c->err = 1;
}

static void* tm_kalloc(void* ptr, size_t n)
{
    if (!n) {
        dyn_nat_free(ptr);
        return NULL;
    }
    return dyn_nat_realloc(ptr, n);
}

typedef struct {
    tk_t* t;
    tm_kc_t c;
} tm_dec_t;

static int cfg_arg(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* fn, tk_cfg_t* cfg)
{
    static const char* const keys[] = { "maxString", "maxPaste", "rawPaste" };
    int k;
    memset(cfg, 0, sizeof *cfg);
    cfg->alloc = tm_kalloc;
    if (argc <= idx || JS_IsUndefined(argv[idx]) || JS_IsNull(argv[idx]))
        return 0;
    if (dyn_opts_bag(ctx, argc, argv, idx, keys, 3, fn))
        return -1;
    for (k = 0; k < 3; k++) {
        JSValue v;
        int r = 0, x;
        if (tm_prop(ctx, argv[idx], keys[k], &v))
            return -1;
        if (!JS_IsUndefined(v)) {
            if (k == 2) {
                r = tm_bool(ctx, v, fn, "rawPaste", &x);
                if (!r && x)
                    cfg->flags |= TK_PASTE_RAW;
            } else {
                r = tm_int(ctx, v, fn, keys[k], (int)TK_LIMIT_MIN, (int)TK_LIMIT_MAX, &x);
                if (!r)
                    *(k == 0 ? &cfg->max_str : &cfg->max_paste) = (uint32_t)x;
            }
        }
        JS_FreeValue(ctx, v);
        if (r)
            return -1;
    }
    return 0;
}

static JSValue run_decode(JSContext* ctx, tk_t* t, tm_kc_t* c, JSValueConst data, int has, int mode, const char* fn)
{
    tm_view_t w = { 0 };
    int rc = 0;
    JSValue out;
    w.hold = JS_UNDEFINED;
    if (has && tm_view(ctx, data, fn, TM_FEED_MAX, &w))
        return JS_EXCEPTION;
    c->ctx = ctx;
    c->n = 0;
    c->err = 0;
    c->arr = JS_NewArray(ctx);
    if (JS_IsException(c->arr)) {
        tm_view_end(ctx, &w);
        return JS_EXCEPTION;
    }
    if (has)
        rc = tk_feed(t, w.p, w.n, on_event, c);
    if (mode == 1)
        tk_flush(t, on_event, c);
    else if (mode == 2)
        tk_finish(t, on_event, c);
    tm_view_end(ctx, &w);
    out = c->arr;
    c->arr = JS_UNDEFINED;
    if (c->err || rc < 0) {
        JS_FreeValue(ctx, out);
        if (!JS_HasException(ctx))
            JS_ThrowOutOfMemory(ctx);
        return JS_EXCEPTION;
    }
    return out;
}

static void dec_dispose(void* native)
{
    tm_dec_t* d = (tm_dec_t*)native;
    tk_free(d->t);
    kc_free(&d->c);
    dyn_nat_free(d);
}

static void dec_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    tm_dec_t* d = (tm_dec_t*)dyn_res_peek(val, tm_dec_class_id);
    if (d)
        kc_mark(rt, &d->c, mark_func);
}

static const JSClassDef tm_dec_class = {
    "Decoder",
    .finalizer = dyn_res_finalizer,
    .gc_mark = dec_mark,
};

static JSValue dec_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    tk_cfg_t cfg;
    tm_dec_t* d;
    if (cfg_arg(ctx, argc, argv, 0, "keys.Decoder", &cfg))
        return JS_EXCEPTION;
    d = (tm_dec_t*)dyn_nat_calloc(1, sizeof *d);
    if (!d)
        return JS_ThrowOutOfMemory(ctx);
    kc_init(&d->c, ctx);
    d->t = tk_new(&cfg);
    if (!d->t) {
        dyn_nat_free(d);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_res_wrap(ctx, new_target, tm_dec_class_id, d, dec_dispose);
}

static JSValue dec_op(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    tm_dec_t* d = (tm_dec_t*)dyn_res_native(ctx, this_val, tm_dec_class_id);
    static const char* const FN[] = { "keys.Decoder.feed", "keys.Decoder.flush", "keys.Decoder.end", "keys.Decoder.reset", "keys.Decoder.expectCursorReport" };
    if (!d)
        return JS_EXCEPTION;
    if (magic == 3) {
        tk_reset(d->t);
        return JS_UNDEFINED;
    }
    if (magic == 4) {
        int on;
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "dyna:term keys.Decoder.expectCursorReport: a boolean is required");
        if (tm_bool(ctx, argv[0], FN[4], "expect", &on))
            return JS_EXCEPTION;
        tk_expect(d->t, on ? TK_EXPECT_CPR : 0);
        return JS_UNDEFINED;
    }
    if (magic == 0 && argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term keys.Decoder.feed: data is required");
    return run_decode(ctx, d->t, &d->c, magic == 0 ? argv[0] : JS_UNDEFINED, magic == 0, magic, FN[magic]);
}

static JSValue keys_parse(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tm_kc_t c;
    tk_cfg_t cfg;
    tk_t* t;
    JSValue out;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term keys.parse: data is required");
    if (cfg_arg(ctx, argc, argv, 1, "keys.parse", &cfg))
        return JS_EXCEPTION;
    t = tk_new(&cfg);
    if (!t)
        return JS_ThrowOutOfMemory(ctx);
    kc_init(&c, ctx);
    out = run_decode(ctx, t, &c, argv[0], 1, 2, "keys.parse");
    kc_free(&c);
    tk_free(t);
    return out;
}

static int mod_arg(JSContext* ctx, JSValueConst v, const char* fn, unsigned* out)
{
    int x;
    if (tm_int(ctx, v, fn, "mods", 0, 255, &x))
        return -1;
    *out = (unsigned)x;
    return 0;
}

static int cp_arg(JSContext* ctx, JSValueConst v, const char* fn, const char* what, uint32_t* out)
{
    const char* p;
    size_t n;
    uint32_t cp;
    if (tm_text(ctx, v, fn, what, &p, &n))
        return -1;
    cp = tk_key_from_name(p, n);
    JS_FreeCString(ctx, p);
    if (!cp || cp >= TK_KEY_BASE) {
        JS_ThrowTypeError(ctx, "dyna:term %s: %s must be one printable character", fn, what);
        return -1;
    }
    *out = cp;
    return 0;
}

static int key_event_arg(JSContext* ctx, JSValueConst o, const char* fn, tk_event_t* e, char* tbuf, size_t tcap)
{
    static const char* const keys[] = { "key", "mods", "action", "shifted", "base", "text" };
    static const char* const ACT[] = { "press", "repeat", "release" };
    JSValue v[6];
    int k, r = 0;
    const char* tp = NULL;
    size_t tn = 0;
    memset(e, 0, sizeof *e);
    e->kind = TK_KEY;
    e->action = TK_PRESS;
    if (!JS_IsObject(o) || JS_IsFunction(ctx, o)) {
        JS_ThrowTypeError(ctx, "dyna:term %s: the event must be an object", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, o, keys, 6))
        return -1;
    for (k = 0; k < 6; k++)
        if (tm_prop(ctx, o, keys[k], &v[k])) {
            while (k--)
                JS_FreeValue(ctx, v[k]);
            return -1;
        }
    if (!r && !JS_IsUndefined(v[1])) {
        unsigned m = 0;
        r = mod_arg(ctx, v[1], fn, &m);
        e->mods = (uint16_t)m;
    }
    if (!r && !JS_IsUndefined(v[2])) {
        const char* s;
        size_t n;
        r = tm_text(ctx, v[2], fn, "action", &s, &n);
        if (!r) {
            int a;
            for (a = 0; a < 3; a++)
                if (strlen(ACT[a]) == n && !memcmp(ACT[a], s, n))
                    e->action = (uint8_t)(a + 1);
            if (strlen(ACT[e->action - 1]) != n || memcmp(ACT[e->action - 1], s, n)) {
                JS_ThrowTypeError(ctx, "dyna:term %s: action must be press, repeat or release", fn);
                r = -1;
            }
            JS_FreeCString(ctx, s);
        }
    }
    if (!r && !JS_IsUndefined(v[3]))
        r = cp_arg(ctx, v[3], fn, "shifted", &e->shifted);
    if (!r && !JS_IsUndefined(v[4]))
        r = cp_arg(ctx, v[4], fn, "base", &e->base);
    if (!r && !JS_IsUndefined(v[5])) {
        r = tm_text(ctx, v[5], fn, "text", &tp, &tn);
        if (!r && tn > tcap) {
            JS_ThrowRangeError(ctx, "dyna:term %s: text is longer than %zu bytes", fn, tcap);
            r = -1;
        }
        if (!r) {
            memcpy(tbuf, tp, tn);
            e->data = (const uint8_t*)tbuf;
            e->len = tn;
        }
        if (tp)
            JS_FreeCString(ctx, tp);
    }
    if (!r) {
        if (JS_IsUndefined(v[0])) {
            JS_ThrowTypeError(ctx, "dyna:term %s: key is required", fn);
            r = -1;
        } else {
            const char* s;
            size_t n;
            r = tm_text(ctx, v[0], fn, "key", &s, &n);
            if (!r) {
                e->key = n ? tk_key_from_name(s, n) : 0;
                if (n && !e->key) {
                    JS_ThrowTypeError(ctx, "dyna:term %s: unknown key name", fn);
                    r = -1;
                }
                JS_FreeCString(ctx, s);
            }
        }
    }
    for (k = 0; k < 6; k++)
        JS_FreeValue(ctx, v[k]);
    return r;
}

static int enc_arg(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* fn, tk_enc_t* enc)
{
    static const char* const keys[] = { "kitty", "modifyOtherKeys", "appCursor", "appKeypad" };
    int k;
    memset(enc, 0, sizeof *enc);
    if (argc <= idx || JS_IsUndefined(argv[idx]) || JS_IsNull(argv[idx]))
        return 0;
    if (dyn_opts_bag(ctx, argc, argv, idx, keys, 4, fn))
        return -1;
    for (k = 0; k < 4; k++) {
        JSValue v;
        int r = 0, x;
        if (tm_prop(ctx, argv[idx], keys[k], &v))
            return -1;
        if (!JS_IsUndefined(v)) {
            if (k < 2) {
                r = tm_int(ctx, v, fn, keys[k], 0, k == 0 ? 31 : 2, &x);
                if (!r)
                    *(k == 0 ? &enc->kitty : &enc->mok) = (unsigned)x;
            } else {
                r = tm_bool(ctx, v, fn, keys[k], &x);
                if (!r)
                    *(k == 2 ? &enc->app_cursor : &enc->app_keypad) = x;
            }
        }
        JS_FreeValue(ctx, v);
        if (r)
            return -1;
    }
    return 0;
}

static JSValue enc_result(JSContext* ctx, const char* fn, ptrdiff_t n, const uint8_t* b)
{
    if (n == TK_E_UNREP)
        return JS_NULL;
    if (n < 0)
        return JS_ThrowRangeError(ctx, "dyna:term %s: argument out of range", fn);
    return JS_NewStringLen(ctx, (const char*)b, (size_t)n);
}

static JSValue keys_encode_key(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tk_event_t e;
    tk_enc_t enc;
    char tbuf[TK_TEXT_MAX + 1];
    uint8_t out[160];
    ptrdiff_t n;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term keys.encodeKey: an event is required");
    if (key_event_arg(ctx, argv[0], "keys.encodeKey", &e, tbuf, TK_TEXT_MAX) || enc_arg(ctx, argc, argv, 1, "keys.encodeKey", &enc))
        return JS_EXCEPTION;
    n = tk_encode_key(out, sizeof out, &e, &enc);
    if (n > (ptrdiff_t)sizeof out)
        return JS_ThrowInternalError(ctx, "dyna:term keys.encodeKey: encoded key too long");
    return enc_result(ctx, "keys.encodeKey", n, out);
}

static JSValue keys_encode_mouse(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "action", "button", "x", "y", "mods" };
    static const char* const ACT[] = { "press", "release", "move", "drag", "wheel" };
    JSValue v[5];
    tk_event_t e;
    uint8_t out[40];
    int k, r = 0;
    (void)this_val;
    memset(&e, 0, sizeof e);
    e.kind = TK_MOUSE;
    if (argc < 1 || !JS_IsObject(argv[0]) || JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:term keys.encodeMouse: the event must be an object");
    if (dyn_opts_strict(ctx, argv[0], keys, 5))
        return JS_EXCEPTION;
    for (k = 0; k < 5; k++)
        if (tm_prop(ctx, argv[0], keys[k], &v[k])) {
            while (k--)
                JS_FreeValue(ctx, v[k]);
            return JS_EXCEPTION;
        }
    {
        const char* s;
        size_t n;
        int a, x;
        unsigned m = 0;
        if (JS_IsUndefined(v[0]) || JS_IsUndefined(v[1]) || JS_IsUndefined(v[2]) || JS_IsUndefined(v[3])) {
            JS_ThrowTypeError(ctx, "dyna:term keys.encodeMouse: action, button, x and y are required");
            r = -1;
        }
        if (!r && !(r = tm_text(ctx, v[0], "keys.encodeMouse", "action", &s, &n))) {
            e.action = 0;
            for (a = 0; a < 5; a++)
                if (strlen(ACT[a]) == n && !memcmp(ACT[a], s, n))
                    e.action = (uint8_t)(a + 1);
            JS_FreeCString(ctx, s);
            if (!e.action) {
                JS_ThrowTypeError(ctx, "dyna:term keys.encodeMouse: action must be press, release, move, drag or wheel");
                r = -1;
            }
        }
        if (!r && !(r = tm_int(ctx, v[1], "keys.encodeMouse", "button", 0, 11, &x)))
            e.button = (uint8_t)x;
        if (!r && !(r = tm_int(ctx, v[2], "keys.encodeMouse", "x", 0, 65534, &x)))
            e.a = x;
        if (!r && !(r = tm_int(ctx, v[3], "keys.encodeMouse", "y", 0, 65534, &x)))
            e.b = x;
        if (!r && !JS_IsUndefined(v[4]) && !(r = mod_arg(ctx, v[4], "keys.encodeMouse", &m)))
            e.mods = (uint16_t)m;
    }
    for (k = 0; k < 5; k++)
        JS_FreeValue(ctx, v[k]);
    if (r)
        return JS_EXCEPTION;
    return enc_result(ctx, "keys.encodeMouse", tk_encode_mouse(out, sizeof out, &e), out);
}

static JSValue keys_encode_focus(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint8_t out[8];
    int on;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term keys.encodeFocus: a boolean is required");
    if (tm_bool(ctx, argv[0], "keys.encodeFocus", "focused", &on))
        return JS_EXCEPTION;
    return enc_result(ctx, "keys.encodeFocus", tk_encode_focus(out, sizeof out, on), out);
}

static JSValue keys_encode_resize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint8_t out[64];
    int v[4] = { 0, 0, 0, 0 }, i;
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "dyna:term keys.encodeResize: rows and cols are required");
    for (i = 0; i < 4; i++)
        if ((i < 2 || (argc > i && !JS_IsUndefined(argv[i]))) && tm_int(ctx, argv[i], "keys.encodeResize", i == 0 ? "rows" : i == 1 ? "cols" : i == 2 ? "pixelWidth" : "pixelHeight", 0, i < 2 ? 65535 : 0xffffff, &v[i]))
            return JS_EXCEPTION;
    return enc_result(ctx, "keys.encodeResize", tk_encode_resize(out, sizeof out, v[0], v[1], v[2], v[3]), out);
}

static JSValue keys_encode_paste(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* p;
    size_t n;
    uint8_t* out;
    ptrdiff_t k;
    JSValue r;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term keys.encodePaste: text is required");
    if (tm_text(ctx, argv[0], "keys.encodePaste", "text", &p, &n))
        return JS_EXCEPTION;
    out = (uint8_t*)js_malloc(ctx, n + 16);
    if (!out) {
        JS_FreeCString(ctx, p);
        return JS_EXCEPTION;
    }
    k = tk_encode_paste(out, n + 16, (const uint8_t*)p, n);
    r = enc_result(ctx, "keys.encodePaste", k, out);
    js_free(ctx, out);
    JS_FreeCString(ctx, p);
    return r;
}

static const JSCFunctionListEntry tm_dec_proto[] = {
    JS_CFUNC_MAGIC_DEF("feed", 1, dec_op, 0),
    JS_CFUNC_MAGIC_DEF("flush", 0, dec_op, 1),
    JS_CFUNC_MAGIC_DEF("end", 0, dec_op, 2),
    JS_CFUNC_MAGIC_DEF("reset", 0, dec_op, 3),
    JS_CFUNC_MAGIC_DEF("expectCursorReport", 1, dec_op, 4),
};

static const JSCFunctionListEntry tm_keys_funcs[] = {
    JS_CFUNC_DEF("parse", 2, keys_parse),
    JS_CFUNC_DEF("encodeKey", 2, keys_encode_key),
    JS_CFUNC_DEF("encodeMouse", 1, keys_encode_mouse),
    JS_CFUNC_DEF("encodeFocus", 1, keys_encode_focus),
    JS_CFUNC_DEF("encodeResize", 2, keys_encode_resize),
    JS_CFUNC_DEF("encodePaste", 1, keys_encode_paste),
    JS_PROP_INT32_DEF("maxFeedBytes", (int32_t)TM_FEED_MAX, JS_PROP_ENUMERABLE),
};

static const int tm_keys_nfuncs = (int)countof(tm_keys_funcs);

static int mod_consts(JSContext* ctx, JSValueConst target)
{
    static const char* const N[] = { "shift", "alt", "ctrl", "super", "hyper", "meta", "capsLock", "numLock" };
    JSValue m = JS_NewObject(ctx);
    int i;
    if (JS_IsException(m))
        return -1;
    for (i = 0; i < 8; i++)
        if (JS_DefinePropertyValueStr(ctx, m, N[i], JS_NewInt32(ctx, 1 << i), JS_PROP_ENUMERABLE) < 0) {
            JS_FreeValue(ctx, m);
            return -1;
        }
    return JS_SetPropertyStr(ctx, target, "Mod", m) < 0 ? -1 : 0;
}

static int keys_register(JSContext* ctx, JSValueConst target)
{
    if (mod_consts(ctx, target))
        return -1;
    return dyn_register_target_class(ctx, target, &tm_dec_class_id, &tm_dec_class, tm_dec_proto, (int)countof(tm_dec_proto), dec_ctor, 0,
        "Decoder", 1);
}

struct tm_evc {
    tm_kc_t c;
};

tm_evc_t* tm_evc_new(JSContext* ctx)
{
    tm_evc_t* e = (tm_evc_t*)dyn_nat_calloc(1, sizeof *e);
    if (e)
        kc_init(&e->c, ctx);
    return e;
}

void tm_evc_mark(JSRuntime* rt, const tm_evc_t* e, JS_MarkFunc* mark_func)
{
    kc_mark(rt, &e->c, mark_func);
}

void tm_evc_free(tm_evc_t* e)
{
    if (!e)
        return;
    kc_free(&e->c);
    dyn_nat_free(e);
}

JSValue tm_evc_object(tm_evc_t* e, const tk_event_t* ev)
{
    return event_obj(&e->c, ev);
}

int tm_keys_declare(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExport(ctx, m, "keys");
}

int tm_keys_export(JSContext* ctx, JSModuleDef* m)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, o, tm_keys_funcs, tm_keys_nfuncs) < 0 || keys_register(ctx, o) < 0) {
        JS_FreeValue(ctx, o);
        return -1;
    }
    return JS_SetModuleExport(ctx, m, "keys", o);
}

#endif
