#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

#include "../../libunicode.h"

typedef struct {
    le_t* e;
    JSContext* ctx;
    JSRuntime* rt;
    JSValue hook;
} tl_t;

static JSClassID tl_class_id;

static void* tl_alloc(void* ptr, size_t n)
{
    if (!n) {
        dyn_nat_free(ptr);
        return NULL;
    }
    return dyn_nat_realloc(ptr, n);
}

static int tl_poll(void* ud)
{
    return JS_CheckInterrupt(((tl_t*)ud)->ctx) != 0;
}

static size_t tl_case(void* ud, uint32_t cp, int mode, uint32_t out[3])
{
    int n;
    (void)ud;
    n = lre_case_conv(out, cp, mode);
    return n >= 1 && n <= 3 ? (size_t)n : 0;
}

static void tl_dispose(void* native)
{
    tl_t* t = (tl_t*)native;
    le_free(t->e);
    JS_FreeValueRT(t->rt, t->hook);
    dyn_nat_free(t);
}

static void tl_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    DynResource* r = (DynResource*)JS_GetOpaque(val, tl_class_id);
    if (r && !r->closed && r->native)
        JS_MarkValue(rt, ((tl_t*)r->native)->hook, mark_func);
}

static const JSClassDef tl_class = {
    "Editor",
    .finalizer = dyn_res_finalizer,
    .gc_mark = tl_mark,
};

static JSValue tl_err(JSContext* ctx, const char* fn, int rc)
{
    switch (rc) {
    case LE_E_NOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case LE_E_ARG:
        return JS_ThrowRangeError(ctx, "dyna:term lineedit.%s: invalid argument or reentrant call", fn);
    default:
        if (JS_HasException(ctx))
            return JS_EXCEPTION;
        return JS_ThrowInternalError(ctx, "dyna:term lineedit.%s: failed", fn);
    }
}

static size_t tl_units_to_bytes(const uint8_t* before, size_t nb, size_t units, int* ok)
{
    size_t i = nb, u = 0;
    *ok = 1;
    while (u < units) {
        size_t s;
        if (!i) {
            *ok = 0;
            return 0;
        }
        s = i - 1;
        while (s > 0 && (before[s] & 0xC0) == 0x80)
            s--;
        u += before[s] >= 0xF0 ? 2 : 1;
        i = s;
    }
    if (u != units)
        *ok = 0;
    return nb - i;
}

static int tl_hook(void* ud, const uint8_t* before, size_t nb, const uint8_t* after, size_t na, le_comp_t* c)
{
    tl_t* t = (tl_t*)ud;
    JSContext* ctx = t->ctx;
    JSValue args[2], r, items, rep = JS_UNDEFINED;
    int64_t len = 0, i;
    int bad = 0;
    args[0] = JS_NewStringLenWtf8(ctx, (const char*)before, nb);
    args[1] = JS_NewStringLenWtf8(ctx, (const char*)after, na);
    if (JS_IsException(args[0]) || JS_IsException(args[1])) {
        JS_FreeValue(ctx, args[0]);
        JS_FreeValue(ctx, args[1]);
        return 1;
    }
    r = JS_Call(ctx, t->hook, JS_UNDEFINED, 2, (JSValueConst*)args);
    JS_FreeValue(ctx, args[0]);
    JS_FreeValue(ctx, args[1]);
    if (JS_IsException(r))
        return 1;
    if (JS_IsUndefined(r) || JS_IsNull(r)) {
        JS_FreeValue(ctx, r);
        return 0;
    }
    if (JS_IsArray(ctx, r) == 1)
        items = JS_DupValue(ctx, r);
    else if (JS_IsObject(r) && !JS_IsFunction(ctx, r)) {
        items = JS_GetPropertyStr(ctx, r, "items");
        if (JS_IsException(items)) {
            JS_FreeValue(ctx, r);
            return 1;
        }
        rep = JS_GetPropertyStr(ctx, r, "replace");
        if (JS_IsException(rep)) {
            JS_FreeValue(ctx, items);
            JS_FreeValue(ctx, r);
            return 1;
        }
    } else {
        JS_FreeValue(ctx, r);
        JS_ThrowTypeError(ctx, "dyna:term lineedit: complete must return an array of strings or { replace, items }");
        return 1;
    }
    JS_FreeValue(ctx, r);
    if (JS_IsArray(ctx, items) != 1) {
        JS_FreeValue(ctx, items);
        JS_FreeValue(ctx, rep);
        JS_ThrowTypeError(ctx, "dyna:term lineedit: complete result items must be an array of strings");
        return 1;
    }
    if (!JS_IsUndefined(rep)) {
        double d;
        int ok = 0;
        size_t nbytes = 0;
        if (!JS_IsNumber(rep) || JS_ToFloat64(ctx, &d, rep) || !(d >= 0 && d <= 4294967295.0) || d != (double)(uint32_t)d)
            bad = 1;
        else
            nbytes = tl_units_to_bytes(before, nb, (size_t)d, &ok);
        if (bad || !ok) {
            JS_FreeValue(ctx, items);
            JS_FreeValue(ctx, rep);
            JS_ThrowRangeError(ctx, "dyna:term lineedit: complete replace must be a count of UTF-16 units before the cursor, not splitting a character");
            return 1;
        }
        le_comp_replace(c, nbytes);
    }
    JS_FreeValue(ctx, rep);
    if (dyn_js_len(ctx, items, &len)) {
        JS_FreeValue(ctx, items);
        return 1;
    }
    if (len > LE_CAND_MAX)
        len = LE_CAND_MAX;
    for (i = 0; i < len; i++) {
        JSValue v = JS_GetPropertyUint32(ctx, items, (uint32_t)i);
        const char* s;
        size_t n;
        int rc;
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, items);
            return 1;
        }
        if (!JS_IsString(v)) {
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, items);
            JS_ThrowTypeError(ctx, "dyna:term lineedit: complete candidates must be strings");
            return 1;
        }
        s = JS_ToCStringLenUTF8(ctx, &n, v);
        JS_FreeValue(ctx, v);
        if (!s) {
            JS_FreeValue(ctx, items);
            return 1;
        }
        rc = le_comp_add(c, (const uint8_t*)s, n);
        JS_FreeCString(ctx, s);
        if (rc < 0) {
            JS_FreeValue(ctx, items);
            JS_ThrowOutOfMemory(ctx);
            return 1;
        }
    }
    JS_FreeValue(ctx, items);
    return 0;
}

static tl_t* tl_get(JSContext* ctx, JSValueConst this_val, int hold)
{
    DynResource* r = dyn_res_get(ctx, this_val, tl_class_id);
    tl_t* t;
    if (!r)
        return NULL;
    if (hold)
        dyn_res_hold(ctx, r);
    t = (tl_t*)r->native;
    t->ctx = ctx;
    return t;
}

static int tl_idle(JSContext* ctx, tl_t* t, const char* fn)
{
    if (le_busy(t->e)) {
        JS_ThrowTypeError(ctx, "dyna:term lineedit.%s: not allowed while another call is running (complete callback)", fn);
        return -1;
    }
    return 0;
}

static JSValue tl_text_value(JSContext* ctx, const le_t* e)
{
    const uint8_t *a, *b;
    size_t na, nb;
    uint8_t* t;
    JSValue v;
    le_parts(e, &a, &na, &b, &nb);
    t = (uint8_t*)js_malloc(ctx, na + nb + 1);
    if (!t)
        return JS_EXCEPTION;
    memcpy(t, a, na);
    memcpy(t + na, b, nb);
    v = JS_NewStringLenWtf8(ctx, (const char*)t, na + nb);
    le_wipe(t, na + nb);
    js_free(ctx, t);
    return v;
}

static JSValue tl_events(int rc, JSContext* ctx, const char* fn)
{
    return rc < 0 ? tl_err(ctx, fn, rc) : JS_NewInt32(ctx, rc);
}

static size_t tl_index_to_byte(const le_t* e, size_t idx)
{
    const uint8_t *a, *b;
    size_t na, nb, i, u = 0;
    le_parts(e, &a, &na, &b, &nb);
    for (i = 0; i < na + nb && u < idx; i++) {
        uint8_t c = i < na ? a[i] : b[i - na];
        if ((c & 0xC0) == 0x80)
            continue;
        u += c >= 0xF0 ? 2 : 1;
        if (u > idx) {
            i++;
            break;
        }
    }
    while (i < na + nb && (((i < na ? a[i] : b[i - na]) & 0xC0) == 0x80))
        i++;
    return i;
}

static JSValue tl_cursor_get(JSContext* ctx, JSValueConst this_val)
{
    tl_t* t = tl_get(ctx, this_val, 0);
    const uint8_t *a, *b;
    size_t na, nb, i, u = 0;
    if (!t)
        return JS_EXCEPTION;
    le_parts(t->e, &a, &na, &b, &nb);
    for (i = 0; i < na; i++)
        if ((a[i] & 0xC0) != 0x80)
            u += a[i] >= 0xF0 ? 2 : 1;
    return JS_NewInt64(ctx, (int64_t)u);
}

static JSValue tl_value_get(JSContext* ctx, JSValueConst this_val)
{
    tl_t* t = tl_get(ctx, this_val, 0);
    if (!t)
        return JS_EXCEPTION;
    return tl_text_value(ctx, t->e);
}

static JSValue tl_op(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const names[] = { "key", "insert", "paste", "set", "clear", "take", "bind", "render", "addHistory", "history", "clearHistory", "killRing" };
    const char* fn = names[magic];
    tl_t* t = tl_get(ctx, this_val, magic == 0);
    const char* s = NULL;
    size_t n = 0;
    int rc = 0, cursor_given = 0;
    JSValue res = JS_UNDEFINED;
    double cursor = 0;
    if (!t)
        return JS_EXCEPTION;
    if (tl_idle(ctx, t, fn))
        return JS_EXCEPTION;
    if (magic <= 3 || magic == 6 || magic == 8) {
        if (argc < 1)
            return JS_ThrowTypeError(ctx, "dyna:term lineedit.%s: argument required", fn);
        if (magic == 6 && argc > 1 && !JS_IsNull(argv[1]) && !JS_IsString(argv[1]))
            return JS_ThrowTypeError(ctx, "dyna:term lineedit.bind: command must be a string or null");
        if (tm_text(ctx, argv[0], fn, magic == 0 || magic == 6 ? "key" : "text", &s, &n))
            return JS_EXCEPTION;
    }
    if (magic == 3 && argc > 1 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &cursor, argv[1]) || !(cursor >= 0 && cursor <= 4294967295.0) || cursor != (double)(uint32_t)cursor) {
            JS_FreeCString(ctx, s);
            return JS_ThrowRangeError(ctx, "dyna:term lineedit.set: cursor must be an integer 0..4294967295");
        }
        cursor_given = 1;
    }
    switch (magic) {
    case 0:
        if (n > LE_KEY_NAME_MAX) {
            JS_FreeCString(ctx, s);
            return JS_ThrowRangeError(ctx, "dyna:term lineedit.key: key name is longer than %d bytes", LE_KEY_NAME_MAX);
        }
        rc = le_key(t->e, s, n);
        if (rc == LE_E_ARG) {
            JS_FreeCString(ctx, s);
            return JS_ThrowRangeError(ctx, "dyna:term lineedit.key: not a key name (modifiers C- M- S- then a named key or one grapheme)");
        }
        res = tl_events(rc, ctx, fn);
        break;
    case 1:
        res = tl_events(le_insert(t->e, (const uint8_t*)s, n), ctx, fn);
        break;
    case 2:
        res = tl_events(le_paste(t->e, (const uint8_t*)s, n), ctx, fn);
        break;
    case 3:
        rc = le_set(t->e, (const uint8_t*)s, n, SIZE_MAX);
        if (rc >= 0 && cursor_given)
            rc = le_set_cursor(t->e, tl_index_to_byte(t->e, (size_t)cursor)) < 0 ? LE_E_ARG : rc;
        res = tl_events(rc, ctx, fn);
        break;
    case 4:
        le_clear(t->e);
        break;
    case 5:
        res = tl_text_value(ctx, t->e);
        if (JS_IsException(res))
            break;
        rc = le_accept(t->e);
        if (rc < 0) {
            JS_FreeValue(ctx, res);
            res = tl_err(ctx, fn, rc);
        }
        break;
    case 6: {
        const char* c = NULL;
        size_t cn = 0;
        if (argc > 1 && JS_IsString(argv[1])) {
            if (tm_text(ctx, argv[1], fn, "command", &c, &cn)) {
                JS_FreeCString(ctx, s);
                return JS_EXCEPTION;
            }
        }
        rc = le_bind(t->e, s, n, c ? c : "", cn);
        if (c)
            JS_FreeCString(ctx, c);
        if (rc == LE_E_ARG)
            res = JS_ThrowRangeError(ctx, "dyna:term lineedit.bind: unknown key name or command");
        else if (rc < 0)
            res = tl_err(ctx, fn, rc);
        break;
    }
    case 8:
        rc = le_hist_add(t->e, (const uint8_t*)s, n);
        res = rc < 0 ? (rc == LE_E_ARG ? JS_ThrowRangeError(ctx, "dyna:term lineedit.addHistory: line is longer than maxBytes") : tl_err(ctx, fn, rc)) : JS_NewBool(ctx, rc == 0);
        break;
    case 9: {
        size_t i, cnt = le_hist_count(t->e);
        res = JS_NewArray(ctx);
        for (i = 0; i < cnt && !JS_IsException(res); i++) {
            size_t hn;
            const uint8_t* hp = le_hist_get(t->e, i, &hn);
            JSValue v = JS_NewStringLenWtf8(ctx, (const char*)hp, hn);
            if (JS_IsException(v) || JS_SetPropertyUint32(ctx, res, (uint32_t)i, v) < 0) {
                JS_FreeValue(ctx, res);
                res = JS_EXCEPTION;
            }
        }
        break;
    }
    case 10:
        le_hist_clear(t->e);
        break;
    case 11: {
        size_t i, cnt = le_kill_count(t->e);
        res = JS_NewArray(ctx);
        for (i = 0; i < cnt && !JS_IsException(res); i++) {
            size_t kn;
            const uint8_t* kp = le_kill_get(t->e, i, &kn);
            JSValue v = JS_NewStringLenWtf8(ctx, (const char*)kp, kn);
            if (JS_IsException(v) || JS_SetPropertyUint32(ctx, res, (uint32_t)i, v) < 0) {
                JS_FreeValue(ctx, res);
                res = JS_EXCEPTION;
            }
        }
        break;
    }
    default:
        break;
    }
    if (s)
        JS_FreeCString(ctx, s);
    return res;
}

static JSValue tl_render(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "promptWidth", "rows" };
    tl_t* t = tl_get(ctx, this_val, 0);
    int cols, prompt = 0, rows = 0, rc, k;
    le_view_t v;
    JSValue out, lines, comps, search;
    size_t i, top = 0, n;
    if (!t)
        return JS_EXCEPTION;
    if (tl_idle(ctx, t, "render"))
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term lineedit.render: cols is required");
    if (tm_int(ctx, argv[0], "lineedit.render", "cols", 1, 1 << 24, &cols))
        return JS_EXCEPTION;
    if (dyn_opts_bag(ctx, argc, argv, 1, keys, 2, "dyna:term lineedit.render"))
        return JS_EXCEPTION;
    if (argc > 1 && JS_IsObject(argv[1]))
        for (k = 0; k < 2; k++) {
            JSValue p;
            int r = 0, x;
            if (tm_prop(ctx, argv[1], keys[k], &p))
                return JS_EXCEPTION;
            if (!JS_IsUndefined(p)) {
                r = tm_int(ctx, p, "lineedit.render", keys[k], k ? 1 : 0, 1 << 24, &x);
                if (!r) {
                    if (k)
                        rows = x;
                    else
                        prompt = x;
                }
            }
            JS_FreeValue(ctx, p);
            if (r)
                return JS_EXCEPTION;
        }
    if (prompt > cols)
        return JS_ThrowRangeError(ctx, "dyna:term lineedit.render: promptWidth must be 0..cols");
    rc = le_render(t->e, (size_t)cols, (size_t)prompt, &v);
    if (rc)
        return tl_err(ctx, "render", rc);
    n = v.nrows;
    if (rows && (size_t)rows < n) {
        top = v.cursor_row >= (size_t)rows ? v.cursor_row - (size_t)rows + 1 : 0;
        n = (size_t)rows;
    }
    lines = JS_NewArray(ctx);
    if (JS_IsException(lines))
        return lines;
    for (i = 0; i < n; i++) {
        const le_row_t* r = &v.rows[top + i];
        JSValue s = JS_NewStringLenWtf8(ctx, (const char*)v.text + r->doff, r->dlen);
        if (JS_IsException(s) || JS_SetPropertyUint32(ctx, lines, (uint32_t)i, s) < 0) {
            JS_FreeValue(ctx, lines);
            return JS_EXCEPTION;
        }
    }
    comps = JS_NewArray(ctx);
    for (i = 0; i < v.ncand && !JS_IsException(comps); i++) {
        size_t cn;
        const uint8_t* cp = le_cand(t->e, i, &cn);
        JSValue s = JS_NewStringLenWtf8(ctx, (const char*)cp, cn);
        if (JS_IsException(s) || JS_SetPropertyUint32(ctx, comps, (uint32_t)i, s) < 0) {
            JS_FreeValue(ctx, comps);
            comps = JS_EXCEPTION;
        }
    }
    if (JS_IsException(comps)) {
        JS_FreeValue(ctx, lines);
        return comps;
    }
    search = JS_NULL;
    if (v.search) {
        search = JS_NewObject(ctx);
        if (JS_IsException(search) || JS_SetPropertyStr(ctx, search, "query", JS_NewStringLenWtf8(ctx, (const char*)v.query, v.query_len)) < 0 || JS_SetPropertyStr(ctx, search, "backward", JS_NewBool(ctx, v.search_back)) < 0 || JS_SetPropertyStr(ctx, search, "failing", JS_NewBool(ctx, v.search_failing)) < 0) {
            JS_FreeValue(ctx, search);
            JS_FreeValue(ctx, lines);
            JS_FreeValue(ctx, comps);
            return JS_EXCEPTION;
        }
    }
    out = JS_NewObject(ctx);
    if (!JS_IsException(out) && (JS_SetPropertyStr(ctx, out, "lines", JS_DupValue(ctx, lines)) < 0 || JS_SetPropertyStr(ctx, out, "top", JS_NewInt64(ctx, (int64_t)top)) < 0 || JS_SetPropertyStr(ctx, out, "rowCount", JS_NewInt64(ctx, (int64_t)v.nrows)) < 0 || JS_SetPropertyStr(ctx, out, "cursorRow", JS_NewInt64(ctx, (int64_t)(v.cursor_row - top))) < 0 || JS_SetPropertyStr(ctx, out, "cursorCol", JS_NewInt64(ctx, (int64_t)v.cursor_col)) < 0 || JS_SetPropertyStr(ctx, out, "completions", JS_DupValue(ctx, comps)) < 0 || JS_SetPropertyStr(ctx, out, "completionIndex", JS_NewInt64(ctx, v.ncand && v.cand_index != SIZE_MAX ? (int64_t)v.cand_index : -1)) < 0 || JS_SetPropertyStr(ctx, out, "search", JS_DupValue(ctx, search)) < 0 || JS_SetPropertyStr(ctx, out, "viNormal", JS_NewBool(ctx, v.vi_normal != 0)) < 0)) {
        JS_FreeValue(ctx, out);
        out = JS_EXCEPTION;
    }
    JS_FreeValue(ctx, lines);
    JS_FreeValue(ctx, comps);
    JS_FreeValue(ctx, search);
    return out;
}

static int tl_cfg(JSContext* ctx, int argc, JSValueConst* argv, le_cfg_t* cfg, JSValue* hook, char* mask)
{
    static const char* const keys[] = { "mode", "multiline", "enterNewline", "wordWrap", "maxBytes", "maxPaste", "undoBytes", "killRing", "killBytes", "tabWidth", "ambiguousWide", "mask", "history", "complete", "menu" };
    static const char* const hkeys[] = { "max", "maxBytes", "dedupe", "ignoreSpace" };
    int k;
    memset(cfg, 0, sizeof *cfg);
    cfg->alloc = tl_alloc;
    *hook = JS_UNDEFINED;
    if (argc < 1 || JS_IsUndefined(argv[0]) || JS_IsNull(argv[0]))
        return 0;
    if (dyn_opts_bag(ctx, argc, argv, 0, keys, 15, "dyna:term lineedit.Editor"))
        return -1;
    for (k = 0; k < 15; k++) {
        JSValue v;
        int r = 0, x;
        const char* s;
        size_t sn;
        if (tm_prop(ctx, argv[0], keys[k], &v)) {
            JS_FreeValue(ctx, *hook);
            *hook = JS_UNDEFINED;
            return -1;
        }
        if (JS_IsUndefined(v)) {
            JS_FreeValue(ctx, v);
            continue;
        }
        switch (k) {
        case 0:
            r = tm_text(ctx, v, "lineedit.Editor", "mode", &s, &sn);
            if (!r) {
                if (sn == 2 && !memcmp(s, "vi", 2))
                    cfg->flags |= LE_VI;
                else if (!(sn == 5 && !memcmp(s, "emacs", 5))) {
                    JS_ThrowRangeError(ctx, "dyna:term lineedit.Editor: mode must be \"emacs\" or \"vi\"");
                    r = -1;
                }
                JS_FreeCString(ctx, s);
            }
            break;
        case 1:
        case 2:
        case 3:
        case 10:
        case 14:
            r = tm_bool(ctx, v, "lineedit.Editor", keys[k], &x);
            if (!r && x)
                cfg->flags |= k == 1 ? LE_MULTILINE : k == 2 ? LE_ENTER_NEWLINE : k == 3 ? LE_WORD_WRAP : k == 14 ? LE_MENU : 0u;
            if (!r && k == 10)
                cfg->ambiguous = x ? 2 : 1;
            break;
        case 4:
        case 5:
            r = tm_int(ctx, v, "lineedit.Editor", keys[k], 1, (int)LE_MAX_BYTES_LIMIT, &x);
            if (!r)
                *(k == 4 ? &cfg->max_bytes : &cfg->max_paste) = (size_t)x;
            break;
        case 6:
            r = tm_int(ctx, v, "lineedit.Editor", keys[k], 64, 1 << 30, &x);
            if (!r)
                cfg->undo_bytes = (size_t)x;
            break;
        case 7:
            r = tm_int(ctx, v, "lineedit.Editor", keys[k], 1, 1024, &x);
            if (!r)
                cfg->kill_max = (uint32_t)x;
            break;
        case 8:
            r = tm_int(ctx, v, "lineedit.Editor", keys[k], 1, 1 << 30, &x);
            if (!r)
                cfg->kill_bytes = (size_t)x;
            break;
        case 9:
            r = tm_int(ctx, v, "lineedit.Editor", keys[k], 1, 64, &x);
            if (!r)
                cfg->tab_width = (uint32_t)x;
            break;
        case 11:
            r = tm_text(ctx, v, "lineedit.Editor", "mask", &s, &sn);
            if (!r) {
                if (sn > 16) {
                    JS_ThrowRangeError(ctx, "dyna:term lineedit.Editor: mask is longer than 16 bytes");
                    r = -1;
                } else {
                    memcpy(mask, s, sn);
                    cfg->mask = mask;
                    cfg->mask_len = sn;
                    cfg->flags |= LE_PASSWORD;
                }
                JS_FreeCString(ctx, s);
            }
            break;
        case 12: {
            JSValueConst hv[1];
            int j;
            hv[0] = v;
            r = dyn_opts_bag(ctx, 1, hv, 0, hkeys, 4, "dyna:term lineedit.Editor history");
            for (j = 0; !r && j < 4; j++) {
                JSValue p;
                int y;
                if (tm_prop(ctx, v, hkeys[j], &p)) {
                    r = -1;
                    break;
                }
                if (!JS_IsUndefined(p)) {
                    if (j == 0 || j == 1) {
                        r = tm_int(ctx, p, "lineedit.Editor", hkeys[j], 1, j == 0 ? (int)LE_HIST_LIMIT : (1 << 30), &y);
                        if (!r)
                            *(j == 0 ? &cfg->hist_max : &cfg->hist_bytes) = (size_t)y;
                    } else if (j == 2) {
                        r = tm_text(ctx, p, "lineedit.Editor", "dedupe", &s, &sn);
                        if (!r) {
                            if (sn == 4 && !memcmp(s, "none", 4))
                                cfg->dedupe = LE_DEDUPE_NONE;
                            else if (sn == 11 && !memcmp(s, "consecutive", 11))
                                cfg->dedupe = LE_DEDUPE_CONSECUTIVE;
                            else if (sn == 3 && !memcmp(s, "all", 3))
                                cfg->dedupe = LE_DEDUPE_ALL;
                            else {
                                JS_ThrowRangeError(ctx, "dyna:term lineedit.Editor: dedupe must be \"none\", \"consecutive\" or \"all\"");
                                r = -1;
                            }
                            JS_FreeCString(ctx, s);
                        }
                    } else {
                        r = tm_bool(ctx, p, "lineedit.Editor", "ignoreSpace", &y);
                        if (!r && y)
                            cfg->flags |= LE_HIST_IGNORE_SPACE;
                    }
                }
                JS_FreeValue(ctx, p);
            }
            break;
        }
        case 13:
            if (!JS_IsFunction(ctx, v)) {
                JS_ThrowTypeError(ctx, "dyna:term lineedit.Editor: complete must be a function");
                r = -1;
            } else
                *hook = JS_DupValue(ctx, v);
            break;
        default:
            break;
        }
        JS_FreeValue(ctx, v);
        if (r) {
            JS_FreeValue(ctx, *hook);
            *hook = JS_UNDEFINED;
            return -1;
        }
    }
    return 0;
}

static JSValue tl_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    le_cfg_t cfg;
    JSValue hook;
    char mask[17];
    tl_t* t;
    if (tl_cfg(ctx, argc, argv, &cfg, &hook, mask))
        return JS_EXCEPTION;
    t = (tl_t*)dyn_nat_calloc(1, sizeof *t);
    if (!t) {
        JS_FreeValue(ctx, hook);
        return JS_ThrowOutOfMemory(ctx);
    }
    t->ctx = ctx;
    t->rt = JS_GetRuntime(ctx);
    t->hook = hook;
    cfg.poll = tl_poll;
    cfg.poll_ud = t;
    cfg.casefn = tl_case;
    if (!JS_IsUndefined(hook)) {
        cfg.complete = tl_hook;
        cfg.complete_ud = t;
    }
    t->e = le_new(&cfg);
    if (!t->e) {
        JS_FreeValue(ctx, hook);
        dyn_nat_free(t);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dyn_res_wrap(ctx, new_target, tl_class_id, t, tl_dispose);
}

static const char* tl_map_key(const char* k, size_t n, size_t* out_n)
{
    static const struct {
        const char *from, *to;
    } map[] = {
        { "escape", "esc" }, { "page_up", "pageup" }, { "page_down", "pagedown" },
        { "kp_enter", "enter" }, { "kp_left", "left" }, { "kp_right", "right" },
        { "kp_up", "up" }, { "kp_down", "down" }, { "kp_home", "home" },
        { "kp_end", "end" }, { "kp_delete", "delete" }, { "kp_page_up", "pageup" },
        { "kp_page_down", "pagedown" },
    };
    size_t i;
    for (i = 0; i < countof(map); i++) {
        if (strlen(map[i].from) == n && !memcmp(k, map[i].from, n)) {
            *out_n = strlen(map[i].to);
            return map[i].to;
        }
    }
    *out_n = n;
    return k;
}

static int tl_is_edit_key(const char* k, size_t n)
{
    static const char* const names[] = {
        "enter", "tab", "backspace", "delete", "esc", "space", "left", "right",
        "up", "down", "home", "end", "pageup", "pagedown", "insert",
        "f1", "f2", "f3", "f4", "f5", "f6", "f7", "f8", "f9", "f10", "f11", "f12",
    };
    size_t i;
    for (i = 0; i < countof(names); i++)
        if (strlen(names[i]) == n && !memcmp(k, names[i], n))
            return 1;
    return 0;
}

static JSValue tl_handle(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tl_t* t = tl_get(ctx, this_val, 1);
    JSValue tv = JS_UNDEFINED;
    const char* ts = NULL;
    size_t tn = 0;
    int rc = 0;
    if (!t)
        return JS_EXCEPTION;
    if (tl_idle(ctx, t, "handle"))
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsObject(argv[0]) || JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:term lineedit.handle: event must be an object");
    if (tm_prop(ctx, argv[0], "type", &tv))
        return JS_EXCEPTION;
    if (tm_text(ctx, tv, "lineedit.handle", "type", &ts, &tn)) {
        JS_FreeValue(ctx, tv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, tv);
    if (tn == 5 && !memcmp(ts, "paste", 5)) {
        JSValue pv;
        const char* ps = NULL;
        size_t pn = 0;
        JS_FreeCString(ctx, ts);
        if (tm_prop(ctx, argv[0], "text", &pv))
            return JS_EXCEPTION;
        if (tm_text(ctx, pv, "lineedit.handle", "text", &ps, &pn)) {
            JS_FreeValue(ctx, pv);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, pv);
        rc = le_paste(t->e, (const uint8_t*)ps, pn);
        JS_FreeCString(ctx, ps);
        return rc < 0 ? tl_err(ctx, "handle", rc) : JS_NewInt32(ctx, rc);
    }
    if (tn != 3 || memcmp(ts, "key", 3) != 0) {
        JS_FreeCString(ctx, ts);
        return JS_NewInt32(ctx, 0);
    }
    JS_FreeCString(ctx, ts);
    {
        JSValue av = JS_UNDEFINED, kv = JS_UNDEFINED, mv = JS_UNDEFINED, xv = JS_UNDEFINED;
        const char *ks = NULL, *xs = NULL;
        size_t kn = 0, xn = 0, mn = 0;
        int mods = 0, named;
        if (tm_prop(ctx, argv[0], "action", &av))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(av)) {
            const char* as = NULL;
            size_t an = 0;
            if (tm_text(ctx, av, "lineedit.handle", "action", &as, &an)) {
                JS_FreeValue(ctx, av);
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, av);
            if (an == 7 && !memcmp(as, "release", 7)) {
                JS_FreeCString(ctx, as);
                return JS_NewInt32(ctx, 0);
            }
            JS_FreeCString(ctx, as);
        } else {
            JS_FreeValue(ctx, av);
        }
        if (tm_prop(ctx, argv[0], "mods", &mv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(mv)) {
            if (tm_int(ctx, mv, "lineedit.handle", "mods", 0, 255, &mods)) {
                JS_FreeValue(ctx, mv);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(ctx, mv);
        if (tm_prop(ctx, argv[0], "key", &kv))
            return JS_EXCEPTION;
        if (tm_text(ctx, kv, "lineedit.handle", "key", &ks, &kn)) {
            JS_FreeValue(ctx, kv);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, kv);
        if (tm_prop(ctx, argv[0], "text", &xv)) {
            JS_FreeCString(ctx, ks);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(xv) && !JS_IsNull(xv)) {
            if (tm_text(ctx, xv, "lineedit.handle", "text", &xs, &xn)) {
                JS_FreeValue(ctx, xv);
                JS_FreeCString(ctx, ks);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(ctx, xv);
        {
            const char* mk = tl_map_key(ks, kn, &mn);
            named = tl_is_edit_key(mk, mn);
            if ((mods & 6) || named) {
                char buf[64];
                size_t p = 0;
                if (mods & 4) {
                    buf[p++] = 'C';
                    buf[p++] = '-';
                }
                if (mods & 2) {
                    buf[p++] = 'M';
                    buf[p++] = '-';
                }
                if ((mods & 1) && (named || (mods & 6))) {
                    buf[p++] = 'S';
                    buf[p++] = '-';
                }
                if (p + mn < sizeof(buf)) {
                    memcpy(buf + p, mk, mn);
                    p += mn;
                    rc = le_key(t->e, buf, p);
                    if (rc == LE_E_ARG)
                        rc = (int)LE_EV_UNBOUND;
                } else {
                    rc = (int)LE_EV_UNBOUND;
                }
            } else if (xs && xn > 0) {
                rc = xn <= LE_KEY_NAME_MAX ? le_key(t->e, xs, xn) : LE_E_ARG;
                if (rc == LE_E_ARG)
                    rc = le_insert(t->e, (const uint8_t*)xs, xn);
            } else if (mn > 0 && mn <= LE_KEY_NAME_MAX) {
                rc = le_key(t->e, mk, mn);
                if (rc == LE_E_ARG)
                    rc = (int)LE_EV_UNBOUND;
            } else {
                rc = (int)LE_EV_UNBOUND;
            }
        }
        JS_FreeCString(ctx, ks);
        JS_FreeCString(ctx, xs);
        return rc < 0 ? tl_err(ctx, "handle", rc) : JS_NewInt32(ctx, rc);
    }
}

le_t* tm_le_unwrap(JSContext* ctx, JSValueConst v)
{
    tl_t* t = tl_get(ctx, v, 0);
    return t ? t->e : NULL;
}

static const JSCFunctionListEntry tl_proto[] = {
    JS_CFUNC_MAGIC_DEF("key", 1, tl_op, 0),
    JS_CFUNC_MAGIC_DEF("insert", 1, tl_op, 1),
    JS_CFUNC_MAGIC_DEF("paste", 1, tl_op, 2),
    JS_CFUNC_MAGIC_DEF("set", 2, tl_op, 3),
    JS_CFUNC_MAGIC_DEF("clear", 0, tl_op, 4),
    JS_CFUNC_MAGIC_DEF("take", 0, tl_op, 5),
    JS_CFUNC_MAGIC_DEF("bind", 2, tl_op, 6),
    JS_CFUNC_DEF("render", 2, tl_render),
    JS_CFUNC_DEF("handle", 1, tl_handle),
    JS_CFUNC_MAGIC_DEF("addHistory", 1, tl_op, 8),
    JS_CFUNC_MAGIC_DEF("history", 0, tl_op, 9),
    JS_CFUNC_MAGIC_DEF("clearHistory", 0, tl_op, 10),
    JS_CFUNC_MAGIC_DEF("killRing", 0, tl_op, 11),
    JS_CGETSET_DEF("value", tl_value_get, NULL),
    JS_CGETSET_DEF("cursor", tl_cursor_get, NULL),
};

const JSCFunctionListEntry tm_le_funcs[] = {
    JS_PROP_INT32_DEF("maxBytes", (int32_t)LE_MAX_BYTES_LIMIT, JS_PROP_ENUMERABLE),
};

const int tm_le_nfuncs = (int)countof(tm_le_funcs);

static int tl_events_obj(JSContext* ctx, JSValueConst target)
{
    static const struct {
        const char* n;
        int v;
    } ev[] = { { "changed", LE_EV_CHANGED }, { "accept", LE_EV_ACCEPT }, { "cancel", LE_EV_CANCEL }, { "eof", LE_EV_EOF }, { "bell", LE_EV_BELL }, { "clear", LE_EV_CLEAR }, { "unbound", LE_EV_UNBOUND } };
    JSValue o = JS_NewObject(ctx);
    size_t i;
    if (JS_IsException(o))
        return -1;
    for (i = 0; i < countof(ev); i++)
        if (JS_DefinePropertyValueStr(ctx, o, ev[i].n, JS_NewInt32(ctx, ev[i].v), JS_PROP_ENUMERABLE) < 0) {
            JS_FreeValue(ctx, o);
            return -1;
        }
    return JS_DefinePropertyValueStr(ctx, target, "Event", o, JS_PROP_ENUMERABLE) < 0 ? -1 : 0;
}

int tm_le_register(JSContext* ctx, JSValueConst target)
{
    if (tl_events_obj(ctx, target))
        return -1;
    return dyn_register_target_class(ctx, target, &tl_class_id, &tl_class, tl_proto, (int)countof(tl_proto), tl_ctor, 0, "Editor", 1);
}

#endif
