#include "encoding-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ENCODING)

#define DYN_J5_MAX_DEPTH 256

typedef struct {
    JSContext* ctx;
    const char* s;
    size_t n, i;
    int depth;
} dyn_j5_t;

typedef struct {
    JSContext* ctx;
    dyn_buf_t b;
    int stable, indent, depth;
    JSValue* seen;
    int n_seen, cap_seen;
    struct {
        JSAtom* atoms;
        uint32_t* perm;
        uint32_t len, cap;
    } ko[8];
    JSPropertyEnum* ko_tmp;
    uint32_t ko_tmp_cap;
} dyn_ser_t;

typedef struct {
    uint16_t* u;
    size_t n;
} dyn_key16_t;

typedef struct {
    dyn_key16_t k;
    JSPropertyEnum e;
    uint32_t idx;
} dyn_ser_key_t;

void dyn_buf_init(dyn_buf_t* b)
{
    b->p = NULL;
    b->n = 0;
    b->cap = 0;
    b->oom = 0;
}

void dyn_buf_free(dyn_buf_t* b)
{
    free(b->p);
    b->p = NULL;
}

void dyn_buf_put(dyn_buf_t* b, uint8_t c)
{
    if (b->n == b->cap
        && !dyn_sb_reserve((void**)&b->p, &b->cap, b->n + 1, 64)) {
        b->oom = 1;
        return;
    }
    b->p[b->n++] = c;
}

static const uint8_t DYN_J5_STOP[256] = {
    ['"'] = 1,
    ['\''] = 1,
    ['\\'] = 1,
    ['\n'] = 1,
    ['\r'] = 1,
};

static const uint8_t DYN_SER_ESC[256] = {
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    1,
    ['"'] = 1,
    ['\\'] = 1,
};

void dyn_buf_write(dyn_buf_t* b, const uint8_t* p, size_t n)
{
    if (b->oom || n == 0)
        return;
    if (b->n + n > b->cap
        && !dyn_sb_reserve((void**)&b->p, &b->cap, b->n + n, 64)) {
        b->oom = 1;
        return;
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
}

static JSValue dyn_j5_value(dyn_j5_t* p);

static int dyn_j5_err(dyn_j5_t* p, const char* what)
{
    JS_ThrowSyntaxError(p->ctx, "JSON5Parse: %s at offset %u", what,
        (unsigned)p->i);
    return -1;
}

static int dyn_j5_ws_multibyte(dyn_j5_t* p)
{
    const unsigned char* s = (const unsigned char*)p->s;
    size_t n = p->n, i = p->i, left = n - i;

    if (left >= 2 && s[i] == 0xC2 && s[i + 1] == 0xA0) {
        p->i += 2;
        return 1;
    }
    if (left >= 3 && s[i] == 0xEF && s[i + 1] == 0xBB && s[i + 2] == 0xBF) {
        p->i += 3;
        return 1;
    }
    if (left >= 3 && s[i] == 0xE1 && s[i + 1] == 0x9A && s[i + 2] == 0x80) {
        p->i += 3;
        return 1;
    }
    if (left >= 3 && s[i] == 0xE2 && s[i + 1] == 0x80) {
        if (s[i + 2] >= 0x80 && s[i + 2] <= 0x8A) {
            p->i += 3;
            return 1;
        }
        if (s[i + 2] == 0xAF) {
            p->i += 3;
            return 1;
        }
    }
    if (left >= 3 && s[i] == 0xE2 && s[i + 1] == 0x81 && s[i + 2] == 0x9F) {
        p->i += 3;
        return 1;
    }
    if (left >= 3 && s[i] == 0xE3 && s[i + 1] == 0x80 && s[i + 2] == 0x80) {
        p->i += 3;
        return 1;
    }
    return 0;
}

static int dyn_j5_ws(dyn_j5_t* p)
{
    while (p->i < p->n) {
        char c = p->s[p->i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'
            || c == '\v') {
            p->i++;
        } else if ((unsigned char)c >= 0x80 && dyn_j5_ws_multibyte(p)) {
            continue;
        } else if (c == '/' && p->i + 1 < p->n && p->s[p->i + 1] == '/') {
            p->i += 2;
            while (p->i < p->n && p->s[p->i] != '\n')
                p->i++;
        } else if (c == '/' && p->i + 1 < p->n && p->s[p->i + 1] == '*') {
            p->i += 2;
            for (;;) {
                if (p->i + 1 >= p->n)
                    return dyn_j5_err(p, "unterminated block comment");
                if (p->s[p->i] == '*' && p->s[p->i + 1] == '/') {
                    p->i += 2;
                    break;
                }
                p->i++;
            }
        } else {
            break;
        }
    }
    return 0;
}

static int dyn_j5_ident_start(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'
        || c == '$' || (unsigned char)c >= 0x80;
}

static int dyn_j5_ident_part(int c)
{
    return dyn_j5_ident_start(c) || (c >= '0' && c <= '9');
}

void dyn_buf_putc(dyn_buf_t* b, uint32_t cp)
{
    if (cp < 0x80) {
        dyn_buf_put(b, (uint8_t)cp);
    } else if (cp < 0x800) {
        dyn_buf_put(b, (uint8_t)(0xC0 | (cp >> 6)));
        dyn_buf_put(b, (uint8_t)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        dyn_buf_put(b, (uint8_t)(0xE0 | (cp >> 12)));
        dyn_buf_put(b, (uint8_t)(0x80 | ((cp >> 6) & 0x3F)));
        dyn_buf_put(b, (uint8_t)(0x80 | (cp & 0x3F)));
    } else {
        dyn_buf_put(b, (uint8_t)(0xF0 | (cp >> 18)));
        dyn_buf_put(b, (uint8_t)(0x80 | ((cp >> 12) & 0x3F)));
        dyn_buf_put(b, (uint8_t)(0x80 | ((cp >> 6) & 0x3F)));
        dyn_buf_put(b, (uint8_t)(0x80 | (cp & 0x3F)));
    }
}

static int dyn_j5_hexn(dyn_j5_t* p, int want, int* out)
{
    int k, cp = 0;
    for (k = 0; k < want; k++) {
        int h = (p->i < p->n) ? dyn_hexval((unsigned char)p->s[p->i]) : -1;
        if (h < 0)
            return dyn_j5_err(p, "bad hex escape");
        cp = (cp << 4) | h;
        p->i++;
    }
    *out = cp;
    return 0;
}

static int dyn_j5_hex_escape(dyn_j5_t* p, dyn_buf_t* b, int want)
{
    int cp;
    if (dyn_j5_hexn(p, want, &cp) < 0)
        return -1;
    if (cp >= 0xD800 && cp <= 0xDBFF && p->i + 1 < p->n
        && p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
        size_t save = p->i;
        int lo;
        p->i += 2;
        if (dyn_j5_hexn(p, 4, &lo) == 0 && lo >= 0xDC00 && lo <= 0xDFFF)
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        else
            p->i = save;
    }
    dyn_buf_putc(b, (uint32_t)cp);
    return 0;
}

static int dyn_j5_plain(const dyn_j5_t* p, char quote, size_t* end)
{
    size_t j = p->i + 1;
    for (;;) {
        while (j < p->n && !DYN_J5_STOP[(unsigned char)p->s[j]])
            j++;
        if (j >= p->n)
            return 0;
        if (p->s[j] == quote) {
            *end = j;
            return 1;
        }
        if (p->s[j] != '"' && p->s[j] != '\'')
            return 0;
        j++;
    }
}

static JSValue dyn_j5_string(dyn_j5_t* p, char quote)
{
    JSContext* ctx = p->ctx;
    dyn_buf_t b;
    JSValue ret;
    size_t end;
    if (dyn_j5_plain(p, quote, &end)) {
        ret = JS_NewStringLenWtf8(ctx, p->s + p->i + 1, end - p->i - 1);
        p->i = end + 1;
        return ret;
    }
    dyn_buf_init(&b);
    p->i++;
    while (p->i < p->n && p->s[p->i] != quote) {
        unsigned char c = (unsigned char)p->s[p->i];
        if (!DYN_J5_STOP[c]) {
            size_t run = p->i;
            while (p->i < p->n && !DYN_J5_STOP[(unsigned char)p->s[p->i]])
                p->i++;
            dyn_buf_write(&b, (const uint8_t*)p->s + run, p->i - run);
            continue;
        }
        if (c == '\n' || c == '\r') {
            dyn_buf_free(&b);
            dyn_j5_err(p, "unescaped newline in a string");
            return JS_EXCEPTION;
        }
        if (c != '\\') {
            dyn_buf_put(&b, c);
            p->i++;
            continue;
        }
        p->i++;
        if (p->i >= p->n)
            break;
        c = (unsigned char)p->s[p->i++];
        switch (c) {
        case 'n':
            dyn_buf_put(&b, '\n');
            break;
        case 't':
            dyn_buf_put(&b, '\t');
            break;
        case 'r':
            dyn_buf_put(&b, '\r');
            break;
        case 'b':
            dyn_buf_put(&b, '\b');
            break;
        case 'f':
            dyn_buf_put(&b, '\f');
            break;
        case 'v':
            dyn_buf_put(&b, '\v');
            break;
        case '0':
            if (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9') {
                dyn_buf_free(&b);
                dyn_j5_err(p, "bad escape (\\0 followed by a digit)");
                return JS_EXCEPTION;
            }
            dyn_buf_put(&b, '\0');
            break;
        case '\r':
            if (p->i < p->n && p->s[p->i] == '\n')
                p->i++;
            break;
        case '\n':
            break;
        case 'x':
        case 'u':
            if (dyn_j5_hex_escape(p, &b, c == 'x' ? 2 : 4) < 0) {
                dyn_buf_free(&b);
                return JS_EXCEPTION;
            }
            break;
        default:
            if (c >= '1' && c <= '9') {
                dyn_buf_free(&b);
                dyn_j5_err(p, "bad escape");
                return JS_EXCEPTION;
            }
            dyn_buf_put(&b, c);
            break;
        }
    }
    if (p->i >= p->n) {
        dyn_buf_free(&b);
        dyn_j5_err(p, "unterminated string");
        return JS_EXCEPTION;
    }
    p->i++;
    if (b.oom) {
        dyn_buf_free(&b);
        return JS_ThrowOutOfMemory(ctx);
    }
    ret = JS_NewStringLenWtf8(ctx, (const char*)b.p, b.n);
    dyn_buf_free(&b);
    return ret;
}

static JSValue dyn_j5_hexnum(dyn_j5_t* p, int sign)
{
    double v = 0.0;
    int any = 0;
    p->i += 2;
    while (p->i < p->n) {
        int h = dyn_hexval((unsigned char)p->s[p->i]);
        if (h < 0)
            break;
        v = v * 16.0 + (double)h;
        any = 1;
        p->i++;
    }
    if (!any) {
        dyn_j5_err(p, "bad hex number");
        return JS_EXCEPTION;
    }
    return JS_NewFloat64(p->ctx, sign * v);
}

static void dyn_j5_decimal(dyn_j5_t* p)
{
    while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9')
        p->i++;
    if (p->i < p->n && p->s[p->i] == '.') {
        p->i++;
        while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9')
            p->i++;
    }
    if (p->i < p->n && (p->s[p->i] == 'e' || p->s[p->i] == 'E')) {
        size_t save = p->i;
        p->i++;
        if (p->i < p->n && (p->s[p->i] == '+' || p->s[p->i] == '-'))
            p->i++;
        if (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9')
            while (p->i < p->n && p->s[p->i] >= '0' && p->s[p->i] <= '9')
                p->i++;
        else
            p->i = save;
    }
}

static JSValue dyn_j5_number(dyn_j5_t* p)
{
    size_t start = p->i;
    int sign = 1;
    size_t len;

    if (p->i < p->n && (p->s[p->i] == '+' || p->s[p->i] == '-')) {
        if (p->s[p->i] == '-')
            sign = -1;
        p->i++;
    }
    if (p->n - p->i >= 8 && memcmp(p->s + p->i, "Infinity", 8) == 0) {
        p->i += 8;
        return JS_NewFloat64(p->ctx, sign > 0 ? DYN_INFINITY : -DYN_INFINITY);
    }
    if (p->n - p->i >= 3 && memcmp(p->s + p->i, "NaN", 3) == 0) {
        p->i += 3;
        return JS_NewFloat64(p->ctx, DYN_NAN);
    }
    if (p->n - p->i >= 2 && p->s[p->i] == '0'
        && (p->s[p->i + 1] == 'x' || p->s[p->i + 1] == 'X'))
        return dyn_j5_hexnum(p, sign);
    // ES5 numeric literals, which JSON5 takes over, have no leading zero
    if (p->n - p->i >= 2 && p->s[p->i] == '0' && p->s[p->i + 1] >= '0' && p->s[p->i + 1] <= '9') {
        dyn_j5_err(p, "bad number");
        return JS_EXCEPTION;
    }
    dyn_j5_decimal(p);
    len = p->i - start;
    {
        size_t k, stop = p->i;
        int digits = 0;
        for (k = start; k < p->i; k++)
            if (p->s[k] == 'e' || p->s[k] == 'E') {
                stop = k;
                break;
            }
        for (k = start; k < stop; k++)
            if (p->s[k] >= '0' && p->s[k] <= '9') {
                digits = 1;
                break;
            }
        if (len == 0 || !digits) {
            dyn_j5_err(p, "bad number");
            return JS_EXCEPTION;
        }
    }
    {
        size_t k = start + (p->s[start] == '+' || p->s[start] == '-');
        if (p->i - k <= 15) {
            double d = 0.0;
            while (k < p->i && p->s[k] >= '0' && p->s[k] <= '9')
                d = d * 10.0 + (double)(p->s[k++] - '0');
            if (k == p->i)
                return JS_NewFloat64(p->ctx, sign > 0 ? d : -d);
        }
    }
    {
        JSValue sv = JS_NewStringLenWtf8(p->ctx, p->s + start, len);
        double d;
        int r;
        if (JS_IsException(sv))
            return JS_EXCEPTION;
        r = JS_ToFloat64(p->ctx, &d, sv);
        JS_FreeValue(p->ctx, sv);
        if (r)
            return JS_EXCEPTION;
        return JS_NewFloat64(p->ctx, d);
    }
}

static JSAtom dyn_j5_key(dyn_j5_t* p)
{
    if (p->i < p->n && (p->s[p->i] == '"' || p->s[p->i] == '\'')) {
        size_t end;
        JSValue k;
        if (dyn_j5_plain(p, p->s[p->i], &end)) {
            size_t b = p->i + 1;
            p->i = end + 1;
            return JS_NewAtomLen(p->ctx, p->s + b, end - b);
        }
        k = dyn_j5_string(p, p->s[p->i]);
        JSAtom a;
        if (JS_IsException(k))
            return JS_ATOM_NULL;
        a = JS_ValueToAtom(p->ctx, k);
        JS_FreeValue(p->ctx, k);
        return a;
    }
    if (p->i < p->n && dyn_j5_ident_start((unsigned char)p->s[p->i])) {
        size_t b = p->i;
        while (p->i < p->n && dyn_j5_ident_part((unsigned char)p->s[p->i]))
            p->i++;
        return JS_NewAtomLen(p->ctx, p->s + b, p->i - b);
    }
    dyn_j5_err(p, "expected a key");
    return JS_ATOM_NULL;
}

static JSValue dyn_j5_object(dyn_j5_t* p)
{
    JSValue obj = JS_NewObject(p->ctx);
    if (JS_IsException(obj))
        return obj;
    p->i++;
    for (;;) {
        JSAtom k;
        JSValue v;
        if (dyn_j5_ws(p) < 0)
            goto fail;
        if (p->i >= p->n) {
            dyn_j5_err(p, "unterminated object");
            goto fail;
        }
        if (p->s[p->i] == '}') {
            p->i++;
            break;
        }
        k = dyn_j5_key(p);
        if (k == JS_ATOM_NULL)
            goto fail;
        if (dyn_j5_ws(p) < 0) {
            JS_FreeAtom(p->ctx, k);
            goto fail;
        }
        if (p->i >= p->n || p->s[p->i] != ':') {
            JS_FreeAtom(p->ctx, k);
            dyn_j5_err(p, "expected ':'");
            goto fail;
        }
        p->i++;
        v = dyn_j5_value(p);
        if (JS_IsException(v)) {
            JS_FreeAtom(p->ctx, k);
            goto fail;
        }
        if (JS_DefinePropertyValue(p->ctx, obj, k, v, JS_PROP_C_W_E) < 0) {
            JS_FreeAtom(p->ctx, k);
            goto fail;
        }
        JS_FreeAtom(p->ctx, k);
        if (dyn_j5_ws(p) < 0)
            goto fail;
        if (p->i < p->n && p->s[p->i] == ',') {
            p->i++;
            continue;
        }
        if (p->i < p->n && p->s[p->i] == '}') {
            p->i++;
            break;
        }
        dyn_j5_err(p, "expected ',' or '}'");
        goto fail;
    }
    return obj;
fail:
    JS_FreeValue(p->ctx, obj);
    return JS_EXCEPTION;
}

static JSValue dyn_j5_array(dyn_j5_t* p)
{
    JSValue arr = JS_NewArray(p->ctx);
    uint32_t idx = 0;
    if (JS_IsException(arr))
        return arr;
    p->i++;
    for (;;) {
        JSValue v;
        if (dyn_j5_ws(p) < 0)
            goto fail;
        if (p->i >= p->n) {
            dyn_j5_err(p, "unterminated array");
            goto fail;
        }
        if (p->s[p->i] == ']') {
            p->i++;
            break;
        }
        v = dyn_j5_value(p);
        if (JS_IsException(v))
            goto fail;
        if (JS_DefinePropertyValueUint32(p->ctx, arr, idx++, v, JS_PROP_C_W_E) < 0)
            goto fail;
        if (dyn_j5_ws(p) < 0)
            goto fail;
        if (p->i < p->n && p->s[p->i] == ',') {
            p->i++;
            continue;
        }
        if (p->i < p->n && p->s[p->i] == ']') {
            p->i++;
            break;
        }
        dyn_j5_err(p, "expected ',' or ']'");
        goto fail;
    }
    return arr;
fail:
    JS_FreeValue(p->ctx, arr);
    return JS_EXCEPTION;
}

static JSValue dyn_j5_value(dyn_j5_t* p)
{
    JSValue v;
    char c;
    if (dyn_j5_ws(p) < 0)
        return JS_EXCEPTION;
    if (p->i >= p->n) {
        dyn_j5_err(p, "unexpected end of input");
        return JS_EXCEPTION;
    }
    if (++p->depth > DYN_J5_MAX_DEPTH) {
        p->depth--;
        JS_ThrowRangeError(p->ctx, "JSON5Parse: nesting deeper than %d",
            DYN_J5_MAX_DEPTH);
        return JS_EXCEPTION;
    }
    c = p->s[p->i];
    if (c == '{')
        v = dyn_j5_object(p);
    else if (c == '[')
        v = dyn_j5_array(p);
    else if (c == '"' || c == '\'')
        v = dyn_j5_string(p, c);
    else if (p->n - p->i >= 4 && memcmp(p->s + p->i, "true", 4) == 0) {
        p->i += 4;
        v = JS_TRUE;
    } else if (p->n - p->i >= 5 && memcmp(p->s + p->i, "false", 5) == 0) {
        p->i += 5;
        v = JS_FALSE;
    } else if (p->n - p->i >= 4 && memcmp(p->s + p->i, "null", 4) == 0) {
        p->i += 4;
        v = JS_NULL;
    } else if (c == '-' || c == '+' || c == '.' || (c >= '0' && c <= '9')
        || c == 'I' || c == 'N') {
        v = dyn_j5_number(p);
    } else {
        dyn_j5_err(p, "unexpected token");
        v = JS_EXCEPTION;
    }
    p->depth--;
    return v;
}

JSValue dyn_json5_parse(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_j5_t p;
    const char* src;
    size_t n;
    JSValue v;

    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "JSON5Parse(text): argument must be a string");
    src = JS_ToCStringLen(ctx, &n, argv[0]);
    if (!src)
        return JS_EXCEPTION;
    p.ctx = ctx;
    p.s = src;
    p.n = n;
    p.i = 0;
    p.depth = 0;
    v = dyn_j5_value(&p);
    if (!JS_IsException(v)) {
        if (dyn_j5_ws(&p) < 0 || p.i != n) {
            JS_FreeValue(ctx, v);
            if (p.i != n)
                JS_ThrowSyntaxError(ctx, "JSON5Parse: trailing content at offset %u",
                    (unsigned)p.i);
            v = JS_EXCEPTION;
        }
    }
    JS_FreeCString(ctx, src);
    return v;
}

static int dyn_ser_value(dyn_ser_t* w, JSValueConst v);

static void dyn_ser_puts(dyn_ser_t* w, const char* s)
{
    while (*s)
        dyn_buf_put(&w->b, (uint8_t)*s++);
}

static void dyn_ser_nl(dyn_ser_t* w, int depth)
{
    int k;
    if (w->stable || w->indent <= 0)
        return;
    dyn_buf_put(&w->b, '\n');
    for (k = 0; k < depth * w->indent; k++)
        dyn_buf_put(&w->b, ' ');
}

static int dyn_ser_string(dyn_ser_t* w, JSValueConst v)
{
    size_t n, i;
    const char* s = JS_ToCStringLen(w->ctx, &n, v);
    if (!s)
        return -1;
    dyn_buf_put(&w->b, '"');
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!DYN_SER_ESC[c]) {
            size_t run = i;
            while (i < n && !DYN_SER_ESC[(unsigned char)s[i]])
                i++;
            dyn_buf_write(&w->b, (const uint8_t*)s + run, i - run);
            if (i >= n)
                break;
            c = (unsigned char)s[i];
        }
        switch (c) {
        case '"':
            dyn_ser_puts(w, "\\\"");
            break;
        case '\\':
            dyn_ser_puts(w, "\\\\");
            break;
        case '\b':
            dyn_ser_puts(w, "\\b");
            break;
        case '\f':
            dyn_ser_puts(w, "\\f");
            break;
        case '\n':
            dyn_ser_puts(w, "\\n");
            break;
        case '\r':
            dyn_ser_puts(w, "\\r");
            break;
        case '\t':
            dyn_ser_puts(w, "\\t");
            break;
        default:
            if (c < 0x20) {
                static const char HEX[] = "0123456789abcdef";
                dyn_ser_puts(w, "\\u00");
                dyn_buf_put(&w->b, (uint8_t)HEX[(c >> 4) & 0xF]);
                dyn_buf_put(&w->b, (uint8_t)HEX[c & 0xF]);
            } else {
                dyn_buf_put(&w->b, c);
            }
        }
    }
    dyn_buf_put(&w->b, '"');
    JS_FreeCString(w->ctx, s);
    return 0;
}

static int dyn_ser_number(dyn_ser_t* w, JSValueConst v)
{
    double d;
    JSValue sv;
    const char* s;
    if (JS_ToFloat64(w->ctx, &d, v))
        return -1;
    if (!isfinite(d)) {
        if (w->stable) {
            JS_ThrowTypeError(w->ctx,
                "StableStringify: %s has no canonical form (RFC 8785)",
                (d != d) ? "NaN" : "Infinity");
            return -1;
        }
        dyn_ser_puts(w, (d != d) ? "NaN" : (d > 0 ? "Infinity" : "-Infinity"));
        return 0;
    }
    if (d == 0)
        d = 0;
    sv = JS_NewFloat64(w->ctx, d);
    s = JS_ToCString(w->ctx, sv);
    JS_FreeValue(w->ctx, sv);
    if (!s)
        return -1;
    dyn_ser_puts(w, s);
    JS_FreeCString(w->ctx, s);
    return 0;
}

static uint32_t dyn_u8_next(const char* s, size_t n, size_t* i)
{
    unsigned char c = (unsigned char)s[(*i)++];
    if (c < 0x80)
        return c;
    if ((c & 0xE0) == 0xC0 && *i < n)
        return (uint32_t)((c & 0x1F) << 6) | ((unsigned char)s[(*i)++] & 0x3F);
    if ((c & 0xF0) == 0xE0 && *i + 1 < n) {
        uint32_t v = (uint32_t)(c & 0x0F) << 12;
        v |= (uint32_t)((unsigned char)s[(*i)++] & 0x3F) << 6;
        v |= (unsigned char)s[(*i)++] & 0x3F;
        return v;
    }
    if ((c & 0xF8) == 0xF0 && *i + 2 < n) {
        uint32_t v = (uint32_t)(c & 0x07) << 18;
        v |= (uint32_t)((unsigned char)s[(*i)++] & 0x3F) << 12;
        v |= (uint32_t)((unsigned char)s[(*i)++] & 0x3F) << 6;
        v |= (unsigned char)s[(*i)++] & 0x3F;
        return v;
    }
    return c;
}

static int dyn_key_decode(JSContext* ctx, JSAtom a, dyn_key16_t* out)
{
    JSValue v = JS_AtomToString(ctx, a);
    const char* s;
    size_t n = 0, i = 0;

    out->u = NULL;
    out->n = 0;
    if (JS_IsException(v))
        return -1;
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (n > SIZE_MAX / 2 - 1) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    out->u = (uint16_t*)malloc((n + 1) * 2);
    if (!out->u) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    while (i < n) {
        uint32_t cp = dyn_u8_next(s, n, &i);
        if (cp < 0x10000)
            out->u[out->n++] = (uint16_t)cp;
        else {
            cp -= 0x10000;
            out->u[out->n++] = (uint16_t)(0xD800 | (cp >> 10));
            out->u[out->n++] = (uint16_t)(0xDC00 | (cp & 0x3FF));
        }
    }
    JS_FreeCString(ctx, s);
    return 0;
}

static int dyn_key16_less(const dyn_key16_t* a, const dyn_key16_t* b)
{
    size_t k = 0, m = a->n < b->n ? a->n : b->n;
    while (k < m) {
        if (a->u[k] != b->u[k])
            return a->u[k] < b->u[k];
        k++;
    }
    return a->n < b->n;
}

static int dyn_ser_key_cmp(const void* pa, const void* pb)
{
    const dyn_ser_key_t* a = (const dyn_ser_key_t*)pa;
    const dyn_ser_key_t* b = (const dyn_ser_key_t*)pb;
    if (dyn_key16_less(&a->k, &b->k))
        return -1;
    return dyn_key16_less(&b->k, &a->k) ? 1 : 0;
}

static void dyn_ser_order_forget(dyn_ser_t* w, uint32_t slot)
{
    uint32_t i;
    for (i = 0; i < w->ko[slot].len; i++)
        JS_FreeAtom(w->ctx, w->ko[slot].atoms[i]);
    w->ko[slot].len = 0;
}

static void dyn_ser_order_free(dyn_ser_t* w)
{
    uint32_t k;
    for (k = 0; k < 8; k++) {
        dyn_ser_order_forget(w, k);
        free(w->ko[k].atoms);
        free(w->ko[k].perm);
    }
    free(w->ko_tmp);
}

static void dyn_ser_order_remember(dyn_ser_t* w, const JSPropertyEnum* tab,
    const dyn_ser_key_t* ks, uint32_t len)
{
    uint32_t i, slot = len & 7;
    dyn_ser_order_forget(w, slot);
    if (len > w->ko_tmp_cap) {
        JSPropertyEnum* t = (JSPropertyEnum*)realloc(w->ko_tmp, (size_t)len * sizeof *t);
        if (!t)
            return;
        w->ko_tmp = t;
        w->ko_tmp_cap = len;
    }
    if (len > w->ko[slot].cap) {
        JSAtom* a = (JSAtom*)realloc(w->ko[slot].atoms, (size_t)len * sizeof *a);
        uint32_t* p;
        if (a)
            w->ko[slot].atoms = a;
        p = (uint32_t*)realloc(w->ko[slot].perm, (size_t)len * sizeof *p);
        if (p)
            w->ko[slot].perm = p;
        if (!a || !p)
            return;
        w->ko[slot].cap = len;
    }
    for (i = 0; i < len; i++) {
        w->ko[slot].perm[i] = ks[i].idx;
        w->ko[slot].atoms[i] = JS_DupAtom(w->ctx, tab[i].atom);
    }
    w->ko[slot].len = len;
}

static int dyn_ser_object(dyn_ser_t* w, JSValueConst v)
{
    JSPropertyEnum* tab = NULL;
    uint32_t len = 0, i;
    int rc = -1, wrote = 0;

    if (JS_GetOwnPropertyNames(w->ctx, &tab, &len, v,
            JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)
        < 0)
        return -1;
    if (w->stable && len > 1 && w->ko[len & 7].len == len && w->ko_tmp_cap >= len) {
        const JSAtom* ka = w->ko[len & 7].atoms;
        for (i = 0; i < len; i++)
            if (ka[i] != tab[i].atom)
                break;
        if (i == len) {
            const uint32_t* kp = w->ko[len & 7].perm;
            for (i = 0; i < len; i++)
                w->ko_tmp[i] = tab[kp[i]];
            memcpy(tab, w->ko_tmp, (size_t)len * sizeof *tab);
            goto sorted;
        }
    }
    if (w->stable && len > 1) {
        dyn_ser_key_t* ks;
        if (size_mul_overflows(len, sizeof *ks)) {
            JS_ThrowOutOfMemory(w->ctx);
            JS_FreePropertyEnum(w->ctx, tab, len);
            return -1;
        }
        ks = (dyn_ser_key_t*)malloc((size_t)len * sizeof *ks);
        if (!ks) {
            JS_ThrowOutOfMemory(w->ctx);
            JS_FreePropertyEnum(w->ctx, tab, len);
            return -1;
        }
        for (i = 0; i < len; i++) {
            ks[i].e = tab[i];
            ks[i].idx = i;
            if (dyn_key_decode(w->ctx, ks[i].e.atom, &ks[i].k) == 0)
                continue;
            while (i > 0)
                free(ks[--i].k.u);
            free(ks);
            JS_FreePropertyEnum(w->ctx, tab, len);
            return -1;
        }
        qsort(ks, len, sizeof *ks, dyn_ser_key_cmp);
        dyn_ser_order_remember(w, tab, ks, len);
        for (i = 0; i < len; i++)
            tab[i] = ks[i].e;
        for (i = 0; i < len; i++)
            free(ks[i].k.u);
        free(ks);
    }
sorted:
    dyn_buf_put(&w->b, '{');
    w->depth++;
    for (i = 0; i < len; i++) {
        JSValue pv = JS_GetProperty(w->ctx, v, tab[i].atom);
        JSValue kv;
        if (JS_IsException(pv))
            goto done;
        if (JS_IsUndefined(pv) || JS_IsFunction(w->ctx, pv)) {
            JS_FreeValue(w->ctx, pv);
            continue;
        }
        if (wrote)
            dyn_buf_put(&w->b, ',');
        dyn_ser_nl(w, w->depth);
        wrote = 1;
        kv = JS_AtomToString(w->ctx, tab[i].atom);
        if (JS_IsException(kv) || dyn_ser_string(w, kv) < 0) {
            JS_FreeValue(w->ctx, kv);
            JS_FreeValue(w->ctx, pv);
            goto done;
        }
        JS_FreeValue(w->ctx, kv);
        dyn_buf_put(&w->b, ':');
        if (!w->stable && w->indent > 0)
            dyn_buf_put(&w->b, ' ');
        if (dyn_ser_value(w, pv) < 0) {
            JS_FreeValue(w->ctx, pv);
            goto done;
        }
        JS_FreeValue(w->ctx, pv);
    }
    w->depth--;
    if (wrote)
        dyn_ser_nl(w, w->depth);
    dyn_buf_put(&w->b, '}');
    rc = 0;
done:
    JS_FreePropertyEnum(w->ctx, tab, len);
    return rc;
}

static int dyn_ser_array(dyn_ser_t* w, JSValueConst v)
{
    int64_t len = 0, i;
    JSValue lv = JS_GetPropertyStr(w->ctx, v, "length");
    if (JS_ToInt64(w->ctx, &len, lv)) {
        JS_FreeValue(w->ctx, lv);
        return -1;
    }
    JS_FreeValue(w->ctx, lv);
    dyn_buf_put(&w->b, '[');
    w->depth++;
    for (i = 0; i < len; i++) {
        JSValue e = JS_GetPropertyUint32(w->ctx, v, (uint32_t)i);
        if (JS_IsException(e))
            return -1;
        if (i)
            dyn_buf_put(&w->b, ',');
        dyn_ser_nl(w, w->depth);
        if (JS_IsUndefined(e) || JS_IsFunction(w->ctx, e)) {
            dyn_ser_puts(w, "null");
        } else if (dyn_ser_value(w, e) < 0) {
            JS_FreeValue(w->ctx, e);
            return -1;
        }
        JS_FreeValue(w->ctx, e);
    }
    w->depth--;
    if (len)
        dyn_ser_nl(w, w->depth);
    dyn_buf_put(&w->b, ']');
    return 0;
}

static int dyn_ser_value(dyn_ser_t* w, JSValueConst v)
{
    int i;
    if (JS_IsNull(v)) {
        dyn_ser_puts(w, "null");
        return 0;
    }
    if (JS_IsBool(v)) {
        dyn_ser_puts(w, JS_ToBool(w->ctx, v) ? "true" : "false");
        return 0;
    }
    if (JS_IsNumber(v))
        return dyn_ser_number(w, v);
    if (JS_IsString(v))
        return dyn_ser_string(w, v);
    if (JS_IsUndefined(v)) {
        dyn_ser_puts(w, "null");
        return 0;
    }
    if (JS_IsBigInt(w->ctx, v)) {
        JS_ThrowTypeError(w->ctx, "%s: cannot serialize a BigInt",
            w->stable ? "StableStringify" : "JSON5Stringify");
        return -1;
    }
    if (!JS_IsObject(v)) {
        dyn_ser_puts(w, "null");
        return 0;
    }

    for (i = 0; i < w->n_seen; i++)
        if (JS_VALUE_GET_PTR(w->seen[i]) == JS_VALUE_GET_PTR(v)) {
            JS_ThrowTypeError(w->ctx, "%s: cyclic value",
                w->stable ? "StableStringify" : "JSON5Stringify");
            return -1;
        }
    if (w->n_seen == w->cap_seen) {
        int nc = w->cap_seen ? w->cap_seen * 2 : 16;
        JSValue* ns;
        if (nc > DYN_J5_MAX_DEPTH) {
            JS_ThrowRangeError(w->ctx, "stringify: nesting deeper than %d",
                DYN_J5_MAX_DEPTH);
            return -1;
        }
        ns = (JSValue*)realloc(w->seen, (size_t)nc * sizeof(JSValue));
        if (!ns) {
            JS_ThrowOutOfMemory(w->ctx);
            return -1;
        }
        w->seen = ns;
        w->cap_seen = nc;
    }
    w->seen[w->n_seen++] = (JSValue)v;
    {
        int r = JS_IsArray(w->ctx, v) ? dyn_ser_array(w, v) : dyn_ser_object(w, v);
        w->n_seen--;
        return r;
    }
}

static const char* const stringify_keys[] = { "indent" };

JSValue dyn_stringify(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    dyn_ser_t w;
    JSValue ret;
    int32_t indent = 0;

    if (argc > 1 && dyn_opts_strict(ctx, argv[1], stringify_keys, countof(stringify_keys)) < 0)
        return JS_EXCEPTION;
    if (argc > 1 && JS_IsObject(argv[1])) {
        JSValue iv = JS_GetPropertyStr(ctx, argv[1], "indent");
        if (JS_IsException(iv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(iv) && dyn_enc_indent(ctx, iv, &indent)) {
            JS_FreeValue(ctx, iv);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, iv);
        if (indent < 0)
            indent = 0;
        if (indent > 10)
            indent = 10;
    }
    w.ctx = ctx;
    w.stable = magic;
    w.indent = indent;
    w.depth = 0;
    w.seen = NULL;
    w.n_seen = 0;
    w.cap_seen = 0;
    memset(w.ko, 0, sizeof w.ko);
    w.ko_tmp = NULL;
    w.ko_tmp_cap = 0;
    dyn_buf_init(&w.b);
    if (dyn_ser_value(&w, argc > 0 ? argv[0] : JS_UNDEFINED) < 0) {
        dyn_buf_free(&w.b);
        free(w.seen);
        dyn_ser_order_free(&w);
        return JS_EXCEPTION;
    }
    free(w.seen);
    dyn_ser_order_free(&w);
    if (w.b.oom) {
        dyn_buf_free(&w.b);
        return JS_ThrowOutOfMemory(ctx);
    }
    ret = JS_NewStringLenWtf8(ctx, (const char*)w.b.p, w.b.n);
    dyn_buf_free(&w.b);
    return ret;
}

#endif
