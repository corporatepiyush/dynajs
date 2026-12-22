#include "engine-shared.h"
#include "core/unicode-width/unicode-width.h"

#define DW_ESC 0x1Bu
#define DW_CSI8 0x9Bu
#define DW_SGR_MAX 32

typedef struct {
    uint32_t start[DW_SGR_MAX];
    uint32_t len[DW_SGR_MAX];
    int n;
} DynSgrState;

static uint32_t dw_string_cmd_end(const JSString* p, uint32_t j, uint32_t len)
{
    while (j < len) {
        uint32_t d = (uint32_t)string_get(p, (int)j);
        if (d == 0x07u || d == 0x9Cu)
            return j + 1;
        if (d == DW_ESC && j + 1 < len && string_get(p, (int)j + 1) == '\\')
            return j + 2;
        j++;
    }
    return len;
}

static uint32_t dw_csi_end(const JSString* p, uint32_t j, uint32_t len)
{
    while (j < len) {
        uint32_t d = (uint32_t)string_get(p, (int)j);
        if (d >= 0x20u && d <= 0x3Fu) {
            j++;
            continue;
        }
        if (d >= 0x40u && d <= 0x7Eu)
            return j + 1;
        break;
    }
    return j;
}

static uint32_t dw_ansi_len(const JSString* p, uint32_t i, uint32_t len)
{
    uint32_t j = i, c = (uint32_t)string_get(p, (int)j);

    if (c == DW_CSI8)
        return dw_csi_end(p, i + 1, len) - i;
    if (c != DW_ESC)
        return 0;
    if (++j >= len)
        return 0;
    c = (uint32_t)string_get(p, (int)j);
    if (c == '[')
        return dw_csi_end(p, j + 1, len) - i;
    if (c == ']' || c == 'P' || c == 'X' || c == '^' || c == '_')
        return dw_string_cmd_end(p, j + 1, len) - i;
    while (j < len && (uint32_t)string_get(p, (int)j) >= 0x20u
        && (uint32_t)string_get(p, (int)j) <= 0x2Fu)
        j++;
    return (j < len) ? j + 1 - i : len - i;
}

static int dw_has_no_escape(const JSString* p, uint32_t len)
{
    uint32_t i;
    if (!p->is_wide_char) {
        if (len >= STRING_EXT_SIMD_MIN)
            return simd.find_u8(js_str_data8(p), (uint8_t)DW_ESC, (size_t)len) == SIZE_MAX
                && simd.find_u8(js_str_data8(p), (uint8_t)DW_CSI8, (size_t)len) == SIZE_MAX;
        for (i = 0; i < len; i++)
            if (js_str_data8(p)[i] == DW_ESC || js_str_data8(p)[i] == DW_CSI8)
                return 0;
        return 1;
    }
    for (i = 0; i < len; i++) {
        uint32_t c = (uint32_t)js_str_data16(p)[i];
        if (c == DW_ESC || c == DW_CSI8)
            return 0;
    }
    return 1;
}

JSValue js_string_ext_stripAnsi(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue val, ret;
    JSString* p;
    StringBuffer b_s, *b = &b_s;
    uint32_t i, len;
    int simd_path;
    (void)argc;
    (void)argv;
    val = JS_ToStringCheckObject(ctx, this_val);
    if (JS_IsException(val))
        return val;
    p = JS_VALUE_GET_STRING(val);
    len = p->len;
    if (dw_has_no_escape(p, len))
        return val;
    if (string_buffer_init(ctx, b, len)) {
        JS_FreeValue(ctx, val);
        return JS_EXCEPTION;
    }
    simd_path = (!p->is_wide_char && len >= STRING_EXT_SIMD_MIN);
    i = 0;
    while (i < len) {
        uint32_t esc, skip;
        if (simd_path) {
            size_t r = simd.find_u8(js_str_data8(p) + i, (uint8_t)DW_ESC,
                (size_t)(len - i));
            size_t r2 = simd.find_u8(js_str_data8(p) + i, (uint8_t)DW_CSI8,
                (size_t)(len - i));
            if (r2 < r)
                r = r2;
            esc = (r == SIZE_MAX) ? len : (uint32_t)(i + r);
        } else {
            for (esc = i; esc < len; esc++) {
                uint32_t c = (uint32_t)string_get(p, (int)esc);
                if (c == DW_ESC || c == DW_CSI8)
                    break;
            }
        }
        string_buffer_concat(b, p, i, esc);
        if (esc >= len)
            break;
        skip = dw_ansi_len(p, esc, len);
        if (skip == 0) {
            string_buffer_concat(b, p, esc, esc + 1);
            skip = 1;
        }
        i = esc + skip;
    }
    ret = string_buffer_end(b);
    JS_FreeValue(ctx, val);
    return ret;
}

static uint32_t dw_next(const JSString* p, uint32_t i, uint32_t len, uint32_t ambiguous, int* pwidth)
{
    uint32_t w;
    size_t end;
    if (!p->is_wide_char) {
        end = uw_next_latin1(js_str_data8(p), len, i, ambiguous, &w);
    } else {
        uw_opts o = { .ambiguous = ambiguous };
        end = uw_next16(&o, js_str_data16(p), len, i, &w);
    }
    *pwidth = w == UW_W_TAB || w == UW_W_NL ? 0 : (int)w;
    return (uint32_t)end;
}

static uint64_t dw_columns(const JSString* p, uint32_t from, uint32_t to, uint32_t ambiguous)
{
    uw_opts o = { .ambiguous = ambiguous };
    uint64_t cols = 0;
    if (!p->is_wide_char)
        return uw_width_latin1(js_str_data8(p) + from, to - from, ambiguous);
    (void)uw_width16(&o, js_str_data16(p) + from, to - from, &cols);
    return cols;
}

static uint32_t dw_opt_ambig(JSContext* ctx, int argc, JSValueConst* argv, int* perr)
{
    JSValue v;
    int r;
    *perr = 0;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return 1;
    v = JS_GetPropertyStr(ctx, argv[0], "ambiguousAsWide");
    if (JS_IsException(v)) {
        *perr = 1;
        return 1;
    }
    r = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    return r > 0 ? 2 : 1;
}

JSValue js_string_ext_displayWidth(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue val;
    JSString* p;
    uint32_t i, len, seg = 0, ambig;
    uint64_t total = 0;
    int err, no_esc;

    ambig = dw_opt_ambig(ctx, argc, argv, &err);
    if (err)
        return JS_EXCEPTION;
    val = JS_ToStringCheckObject(ctx, this_val);
    if (JS_IsException(val))
        return val;
    p = JS_VALUE_GET_STRING(val);
    no_esc = dw_has_no_escape(p, p->len);
    if (!no_esc && p->is_wide_char) {
        JSValue plain = js_string_ext_stripAnsi(ctx, val, 0, NULL);
        JS_FreeValue(ctx, val);
        if (JS_IsException(plain))
            return plain;
        val = plain;
        p = JS_VALUE_GET_STRING(val);
        no_esc = 1;
    }
    len = p->len;
    if (!no_esc) {
        for (i = 0; i < len;) {
            uint32_t c = js_str_data8(p)[i];
            uint32_t skip = c == DW_ESC || c == DW_CSI8 ? dw_ansi_len(p, i, len) : 0;
            if (skip == 0) {
                i++;
                continue;
            }
            total += dw_columns(p, seg, i, ambig);
            i += skip;
            seg = i;
        }
    }
    total += dw_columns(p, seg, len, ambig);
    JS_FreeValue(ctx, val);
    return JS_NewInt64(ctx, (int64_t)total);
}

JSValue js_string_ext_graphemes(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue val, result, ret = JS_EXCEPTION;
    JSString* p;
    JSValue* dst;
    uint32_t i, len, n = 0, idx;
    (void)argc;
    (void)argv;
    val = JS_ToStringCheckObject(ctx, this_val);
    if (JS_IsException(val))
        return val;
    p = JS_VALUE_GET_STRING(val);
    len = p->len;
    for (i = 0; i < len;) {
        int w;
        i = dw_next(p, i, len, 1, &w);
        n++;
    }
    if (n == 0) {
        ret = JS_NewArray(ctx);
        goto done;
    }
    result = js_allocate_fast_array(ctx, n);
    if (JS_IsException(result))
        goto done;
    dst = JS_VALUE_GET_OBJ(result)->u.array.u.values;
    for (i = 0, idx = 0; idx < n; idx++) {
        int w;
        uint32_t end = dw_next(p, i, len, 1, &w);
        dst[idx] = js_sub_string(ctx, p, (int)i, (int)end);
        if (JS_IsException(dst[idx])) {
            JS_FreeValue(ctx, result);
            goto done;
        }
        i = end;
    }
    ret = result;
done:
    JS_FreeValue(ctx, val);
    return ret;
}

static void dw_sgr_note(DynSgrState* st, const JSString* p, uint32_t at,
    uint32_t seqlen)
{
    uint32_t k;
    int i;
    if (seqlen >= 3 && (uint32_t)string_get(p, (int)at) == DW_ESC) {
        uint32_t fin = (uint32_t)string_get(p, (int)(at + seqlen - 1));
        if (fin != 'm')
            return;
        for (k = at + 2; k + 1 < at + seqlen; k++)
            if ((uint32_t)string_get(p, (int)k) != '0')
                break;
        if (k + 1 == at + seqlen) {
            st->n = 0;
            return;
        }
    } else {
        return;
    }
    if (st->n == DW_SGR_MAX) {
        for (i = 1; i < DW_SGR_MAX; i++) {
            st->start[i - 1] = st->start[i];
            st->len[i - 1] = st->len[i];
        }
        st->n--;
    }
    st->start[st->n] = at;
    st->len[st->n] = seqlen;
    st->n++;
}

static void dw_sgr_emit(StringBuffer* b, const JSString* p,
    const DynSgrState* st)
{
    int i;
    for (i = 0; i < st->n; i++)
        string_buffer_concat(b, p, st->start[i], st->start[i] + st->len[i]);
}

static void dw_emit_break(StringBuffer* b, const JSString* p,
    const DynSgrState* sgr, int styled)
{
    if (styled)
        string_buffer_puts8(b, "\x1b[0m");
    string_buffer_putc8(b, '\n');
    if (styled)
        dw_sgr_emit(b, p, sgr);
}

JSValue js_string_ext_wrapAnsi(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue val, ret, v;
    JSString* p;
    StringBuffer b_s, *b = &b_s;
    DynSgrState sgr, sgr_brk;
    uint32_t i, len, line_start, brk = 0, brk_out = 0;
    int32_t cols = 0;
    int64_t col = 0;
    int hard = 0, trim = 1, styled = 0;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "wrapAnsi(columns[, options]): columns must be a number");
    if (JS_ToInt32(ctx, &cols, argv[0]))
        return JS_EXCEPTION;
    if (cols < 1)
        return JS_ThrowRangeError(ctx, "wrapAnsi(columns[, options]): columns must be >= 1");
    if (argc > 1 && JS_IsObject(argv[1])) {
        v = JS_GetPropertyStr(ctx, argv[1], "hard");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v))
            hard = JS_ToBool(ctx, v);
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, argv[1], "trim");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v))
            trim = JS_ToBool(ctx, v);
        JS_FreeValue(ctx, v);
    }
    val = JS_ToStringCheckObject(ctx, this_val);
    if (JS_IsException(val))
        return val;
    p = JS_VALUE_GET_STRING(val);
    len = p->len;
    if (string_buffer_init(ctx, b, len)) {
        JS_FreeValue(ctx, val);
        return JS_EXCEPTION;
    }
    sgr.n = 0;
    sgr_brk.n = 0;
    i = 0;
    line_start = 0;
    while (i < len) {
        uint32_t c = (uint32_t)string_get(p, (int)i);
        uint32_t end;
        int w;

        if (c == DW_ESC || c == DW_CSI8) {
            uint32_t skip = dw_ansi_len(p, i, len);
            if (skip > 0) {
                dw_sgr_note(&sgr, p, i, skip);
                styled = 1;
                string_buffer_concat(b, p, i, i + skip);
                i += skip;
                continue;
            }
        }
        if (c == '\n') {
            string_buffer_putc8(b, '\n');
            i++;
            col = 0;
            line_start = i;
            brk = 0;
            continue;
        }
        if (c == '\r') {
            end = i + 1;
            w = 0;
        } else {
            end = dw_next(p, i, len, 1, &w);
        }
        if ((c == ' ' || c == '\t') && end == i + 1) {
            brk = i;
            brk_out = (uint32_t)b->len;
            sgr_brk = sgr;
        }
        if (col + w > cols && col > 0) {
            if (brk > line_start) {
                uint32_t resume = brk + 1;
                b->len = brk_out;
                // trim: false keeps the blank: on this line if it was already placed, else it starts the next
                if (!trim) {
                    if (brk < i)
                        b->len = (int)(brk_out + 1);
                    else
                        resume = brk;
                }
                sgr = sgr_brk;
                dw_emit_break(b, p, &sgr, styled);
                while (trim && resume < len
                    && (uint32_t)string_get(p, (int)resume) == ' ') {
                    int sw;
                    if (dw_next(p, resume, len, 1, &sw) != resume + 1)
                        break;
                    resume++;
                }
                i = resume;
                col = 0;
                line_start = i;
                brk = 0;
                continue;
            }
            if (hard) {
                dw_emit_break(b, p, &sgr, styled);
                col = 0;
                line_start = i;
                brk = 0;
            }
        }
        string_buffer_concat(b, p, i, end);
        col += w;
        i = end;
    }
    ret = string_buffer_end(b);
    JS_FreeValue(ctx, val);
    return ret;
}
