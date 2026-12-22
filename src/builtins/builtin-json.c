#include "engine-shared.h"

typedef struct {
    int count;
    uint32_t hash_size;
    struct JSONParseRecordEntry* entries;
    uint32_t* hash_table;
} JSONParseRecordObject;

typedef struct JSONParseRecord {
    JSValue value;
    union {
        JSONParseRecordObject obj;
        struct {
            int count;
            struct JSONParseRecord* elements;
        } array;
        struct {
            uint32_t source_pos;
            uint32_t source_len;
        } primitive;
    } u;
} JSONParseRecord;

typedef struct JSONParseRecordEntry {
    JSAtom atom;
    uint32_t hash_next;
    JSONParseRecord parse_record;
} JSONParseRecordEntry;

#define JSON_TPL_DEPTH 8
#define JSON_TPL_MAX 32

typedef struct JSONShapeTpl {
    JSShape* sh[JSON_TPL_DEPTH];
} JSONShapeTpl;

typedef struct JSONStackEntry {
    JSObject* obj;
    uint32_t hash_next;
} JSONStackEntry;

#define JSON_CYCLE_INLINE 16

typedef struct JSONCycleStack {
    JSONStackEntry* entries;
    uint32_t* hash_table;
    int count;
    int size;
    uint32_t hash_size;
    JSONStackEntry inline_entries[JSON_CYCLE_INLINE];
} JSONCycleStack;

typedef struct JSONAtomSet {
    JSAtom* atoms;
    uint32_t size;
    uint32_t count;
} JSONAtomSet;

#define JSON_GAP_DEPTH 32

typedef struct JSONStringifyContext {
    JSValueConst replacer_func;
    JSONCycleStack stack;
    JSValue property_list;
    JSValue gap;
    JSValue empty;
    StringBuffer* b;
    int gap_len;
    uint8_t nl_gap[1 + 10 * JSON_GAP_DEPTH];
} JSONStringifyContext;

static int json_parse_expect(JSParseState* s, int tok)
{
    if (s->token.val != tok) {
        return js_parse_error(s, "expecting '%c'", tok);
    }
    return json_next_token(s);
}

static void json_parse_record_init_obj(JSContext* ctx, JSONParseRecord* pr, JSValueConst val)
{
    pr->value = JS_DupValue(ctx, val);
    pr->u.obj.count = 0;
    pr->u.obj.entries = NULL;
    pr->u.obj.hash_table = NULL;
    pr->u.obj.hash_size = 0;
}

static void json_parse_record_init_array(JSContext* ctx, JSONParseRecord* pr, JSValueConst val)
{
    pr->value = JS_DupValue(ctx, val);
    pr->u.array.count = 0;
    pr->u.array.elements = NULL;
}

static void json_parse_record_init_primitive(JSContext* ctx, JSONParseRecord* pr, JSValueConst val,
    uint32_t source_pos, uint32_t source_len)
{
    pr->value = JS_DupValue(ctx, val);
    pr->u.primitive.source_pos = source_pos;
    pr->u.primitive.source_len = source_len;
}

static int json_parse_record_resize_hash(JSContext* ctx, JSONParseRecordObject* po, uint32_t new_hash_size)
{
    uint32_t i, h, *new_hash_table;
    JSONParseRecordEntry* e;

    new_hash_table = js_malloc(ctx, sizeof(new_hash_table[0]) * new_hash_size);
    if (!new_hash_table)
        return -1;
    js_free(ctx, po->hash_table);
    po->hash_table = new_hash_table;
    po->hash_size = new_hash_size;

    for (i = 0; i < po->hash_size; i++) {
        po->hash_table[i] = -1;
    }
    for (i = 0; i < po->count; i++) {
        e = &po->entries[i];
        h = e->atom & (po->hash_size - 1);
        e->hash_next = po->hash_table[h];
        po->hash_table[h] = i;
    }
    return 0;
}

static JSONParseRecord* json_parse_record_add(JSContext* ctx, JSONParseRecord* pr, JSAtom key, int* psize)
{
    JSONParseRecordObject* po = &pr->u.obj;
    JSONParseRecordEntry* e;
    JSONParseRecord* pr1;
    uint32_t h;

    if (js_resize_array(ctx, (void**)&po->entries, sizeof(po->entries[0]),
            psize, po->count + 1)) {
        return NULL;
    }
    if (po->count >= 8 && (po->count + 1) > po->hash_size) {
        int hash_bits = 32 - clz32(po->count);
        if (json_parse_record_resize_hash(ctx, po, 1 << hash_bits))
            return NULL;
    }

    e = &po->entries[po->count++];
    e->atom = JS_DupAtom(ctx, key);
    pr1 = &e->parse_record;
    pr1->value = JS_UNDEFINED;
    if (po->hash_size != 0) {
        h = key & (po->hash_size - 1);
        e->hash_next = po->hash_table[h];
        po->hash_table[h] = po->count - 1;
    }
    return pr1;
}

static JSONParseRecord* json_parse_record_find(JSONParseRecord* pr, JSAtom key)
{
    JSONParseRecordObject* po = &pr->u.obj;
    JSONParseRecordEntry* e;
    uint32_t h, i;

    if (po->hash_size == 0) {
        for (i = 0; i < po->count; i++) {
            if (po->entries[i].atom == key)
                return &po->entries[i].parse_record;
        }
    } else {
        h = key & (po->hash_size - 1);
        i = po->hash_table[h];
        while (i != -1) {
            e = &po->entries[i];
            if (e->atom == key)
                return &e->parse_record;
            i = e->hash_next;
        }
    }
    return NULL;
}

static void json_free_parse_record(JSContext* ctx, JSONParseRecord* pr)
{
    int i;
    if (!pr)
        return;
    if (JS_IsObject(pr->value)) {
        if (JS_IsArray(ctx, pr->value)) {
            for (i = 0; i < pr->u.array.count; i++) {
                json_free_parse_record(ctx, &pr->u.array.elements[i]);
            }
            js_free(ctx, pr->u.array.elements);
        } else {
            for (i = 0; i < pr->u.obj.count; i++) {
                JS_FreeAtom(ctx, pr->u.obj.entries[i].atom);
                json_free_parse_record(ctx, &pr->u.obj.entries[i].parse_record);
            }
            js_free(ctx, pr->u.obj.entries);
            js_free(ctx, pr->u.obj.hash_table);
        }
    }
    JS_FreeValue(ctx, pr->value);
    pr->value = JS_UNDEFINED;
}

static JSValue json_parse_value(JSParseState* s, JSONParseRecord* pr);

static int json_tpl_flush(JSContext* ctx, JSValue* pobj, JSAtom* atoms,
    JSProperty* props, int n)
{
    int i, ret = 0;

    if (JS_IsUndefined(*pobj)) {
        *pobj = JS_NewObject(ctx);
        if (JS_IsException(*pobj)) {
            *pobj = JS_UNDEFINED;
            ret = -1;
        }
    }
    for (i = 0; i < n; i++) {
        if (ret == 0 && JS_DefinePropertyValue(ctx, *pobj, atoms[i], props[i].u.value, JS_PROP_C_W_E) < 0)
            ret = -1;
        else if (ret != 0)
            JS_FreeValue(ctx, props[i].u.value);
        JS_FreeAtom(ctx, atoms[i]);
    }
    return ret;
}

typedef struct {
    JSProperty props[JSON_TPL_MAX];
    JSAtom atoms[JSON_TPL_MAX];
} JSONObjScratch;

typedef struct {
    char buf[128];
} JSONTmpBuf128;

typedef struct {
    char buf[64];
    JSDTOATempMem mem;
} JSONDtoaScratch;

static int json_tpl_key(JSParseState* s, JSShape* tpl, int n, JSAtom* out)
{
    const uint8_t *p, *q;
    JSString* str;
    JSAtom want;
    uint32_t len, i;

    if (n >= tpl->prop_count)
        return 0;
    want = get_shape_prop(tpl)[n].atom;
    if (__JS_AtomIsTaggedInt(want))
        return 0;
    str = s->ctx->rt->atom_array[want];
    if (str->is_wide_char)
        return 0;
    len = str->len;
    for (i = 0; i < len; i++) {
        uint8_t c = str->u.str8[i];
        if (c < 0x20 || c >= 0x80 || c == '"' || c == '\\')
            return 0;
    }
    p = s->buf_ptr;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    if (*p != '"' || (size_t)(s->buf_end - p) < (size_t)len + 2
        || memcmp(p + 1, str->u.str8, len) != 0 || p[len + 1] != '"')
        return 0;
    q = p + len + 2;
    while (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')
        q++;
    if (*q != ':')
        return 0;
    s->buf_ptr = q + 1;
    if (json_next_token(s))
        return -1;
    *out = JS_DupAtom(s->ctx, want);
    return 1;
}

static JSValue json_parse_object_tpl(JSParseState* s)
{
    JSContext* ctx = s->ctx;
    int depth = s->json_depth;
    JSShape* tpl = depth < JSON_TPL_DEPTH ? s->json_tpl->sh[depth] : NULL;
    JSShapeProperty* tprs = tpl ? get_shape_prop(tpl) : NULL;
    JSONObjScratch os JS_SCRATCH;
    JSProperty* props = os.props;
    JSAtom* atoms = os.atoms;
    JSValue obj = JS_UNDEFINED, prop_val;
    JSAtom prop_name;
    int n = 0, match = tpl != NULL, first = 1, r;

    s->json_depth++;
    for (;;) {
        r = match && JS_IsUndefined(obj) ? json_tpl_key(s, tpl, n, &prop_name) : 0;
        if (r < 0)
            goto fail;
        if (r == 0) {
            if (json_next_token(s))
                goto fail;
            if (first && s->token.val == '}') {
                s->json_depth--;
                if (json_next_token(s))
                    return JS_EXCEPTION;
                return JS_NewObject(ctx);
            }
            if (s->token.val != TOK_STRING) {
                js_parse_error(s, "expecting property name");
                goto fail;
            }
            prop_name = JS_ValueToAtom(ctx, s->token.u.str.str);
            if (prop_name == JS_ATOM_NULL)
                goto fail;
            if (json_next_token(s) || json_parse_expect(s, ':')) {
                JS_FreeAtom(ctx, prop_name);
                goto fail;
            }
        }
        first = 0;
        prop_val = json_parse_value(s, NULL);
        if (JS_IsException(prop_val)) {
            JS_FreeAtom(ctx, prop_name);
            goto fail;
        }
        if (JS_IsUndefined(obj) && n < JSON_TPL_MAX) {
            if (match && (n >= tpl->prop_count || tprs[n].atom != prop_name))
                match = 0;
            atoms[n] = prop_name;
            props[n].u.value = prop_val;
            n++;
        } else {
            r = json_tpl_flush(ctx, &obj, atoms, props, n);
            n = 0;
            if (r == 0)
                r = JS_DefinePropertyValue(ctx, obj, prop_name, prop_val,
                    JS_PROP_C_W_E);
            else
                JS_FreeValue(ctx, prop_val);
            JS_FreeAtom(ctx, prop_name);
            if (r < 0)
                goto fail;
        }
        if (s->token.val != ',')
            break;
    }
    if (json_parse_expect(s, '}'))
        goto fail;
    s->json_depth--;
    if (JS_IsUndefined(obj) && match && n == tpl->prop_count) {
        int i;
        for (i = 0; i < n; i++)
            JS_FreeAtom(ctx, atoms[i]);
        return JS_NewObjectFromShape(ctx, js_dup_shape(tpl), JS_CLASS_OBJECT,
            props);
    }
    if (json_tpl_flush(ctx, &obj, atoms, props, n) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (depth < JSON_TPL_DEPTH) {
        JSShape* sh = JS_VALUE_GET_OBJ(obj)->shape;
        if (sh->is_hashed && sh->prop_count <= JSON_TPL_MAX && sh != tpl) {
            if (tpl)
                js_free_shape(ctx->rt, tpl);
            s->json_tpl->sh[depth] = js_dup_shape(sh);
        }
    }
    return obj;
fail:
    s->json_depth--;
    while (n > 0) {
        n--;
        JS_FreeAtom(ctx, atoms[n]);
        JS_FreeValue(ctx, props[n].u.value);
    }
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue json_parse_value(JSParseState* s, JSONParseRecord* pr)
{
    JSContext* ctx = s->ctx;
    JSValue val = JS_NULL;
    int ret;

    if (js_check_stack_overflow(ctx->rt, 0)) {
        js_parse_error(s, "stack overflow");
        return JS_EXCEPTION;
    }

    if (pr) {
        pr->value = JS_UNDEFINED;
    }

    switch (s->token.val) {
    case '{': {
        JSValue prop_val;
        JSAtom prop_name;
        JSONParseRecord* pr1;
        int pr_size;

        if (!pr && s->json_tpl) {
            val = json_parse_object_tpl(s);
            if (JS_IsException(val))
                goto fail;
            break;
        }
        if (json_next_token(s))
            goto fail;
        val = JS_NewObject(ctx);
        if (JS_IsException(val))
            goto fail;
        if (pr) {
            json_parse_record_init_obj(ctx, pr, val);
            pr_size = 0;
        }
        if (s->token.val != '}') {
            for (;;) {
                if (s->token.val == TOK_STRING) {
                    prop_name = JS_ValueToAtom(ctx, s->token.u.str.str);
                    if (prop_name == JS_ATOM_NULL)
                        goto fail;
                } else if (s->ext_json && s->token.val == TOK_IDENT) {
                    prop_name = JS_DupAtom(ctx, s->token.u.ident.atom);
                } else {
                    js_parse_error(s, "expecting property name");
                    goto fail;
                }
                if (json_next_token(s))
                    goto fail1;
                if (json_parse_expect(s, ':'))
                    goto fail1;
                if (pr) {
                    pr1 = json_parse_record_add(ctx, pr, prop_name, &pr_size);
                    if (!pr1)
                        goto fail1;
                } else {
                    pr1 = NULL;
                }
                prop_val = json_parse_value(s, pr1);
                if (JS_IsException(prop_val)) {
                fail1:
                    JS_FreeAtom(ctx, prop_name);
                    goto fail;
                }
                ret = JS_DefinePropertyValue(ctx, val, prop_name,
                    prop_val, JS_PROP_C_W_E);
                JS_FreeAtom(ctx, prop_name);
                if (ret < 0)
                    goto fail;

                if (s->token.val != ',')
                    break;
                if (json_next_token(s))
                    goto fail;
                if (s->ext_json && s->token.val == '}')
                    break;
            }
        }
        if (json_parse_expect(s, '}'))
            goto fail;
    } break;
    case '[': {
        JSValue el;
        JSONParseRecord* pr1;
        int pr_size;

        if (json_next_token(s))
            goto fail;
        val = JS_NewArray(ctx);
        if (JS_IsException(val))
            goto fail;
        if (pr) {
            json_parse_record_init_array(ctx, pr, val);
            pr_size = 0;
        }
        if (s->token.val != ']') {
            for (;;) {
                if (pr) {
                    if (js_resize_array(ctx, (void**)&pr->u.array.elements, sizeof(pr->u.array.elements[0]),
                            &pr_size, pr->u.array.count + 1))
                        goto fail;
                    pr1 = &pr->u.array.elements[pr->u.array.count++];
                    pr1->value = JS_UNDEFINED;
                } else {
                    pr1 = NULL;
                }
                el = json_parse_value(s, pr1);
                if (JS_IsException(el))
                    goto fail;
                ret = add_fast_array_element(ctx, JS_VALUE_GET_OBJ(val),
                    el, JS_PROP_THROW);
                if (ret < 0)
                    goto fail;
                if (s->token.val != ',')
                    break;
                if (json_next_token(s))
                    goto fail;
                if (s->ext_json && s->token.val == ']')
                    break;
            }
        }
        if (json_parse_expect(s, ']'))
            goto fail;
    } break;
    case TOK_STRING:
        val = JS_DupValue(ctx, s->token.u.str.str);
        if (pr) {
            json_parse_record_init_primitive(ctx, pr, val,
                s->token.ptr - s->buf_start,
                s->buf_ptr - s->token.ptr);
        }
        if (json_next_token(s))
            goto fail;
        break;
    case TOK_NUMBER:
        val = s->token.u.num.val;
        if (pr) {
            json_parse_record_init_primitive(ctx, pr, val,
                s->token.ptr - s->buf_start,
                s->buf_ptr - s->token.ptr);
        }
        if (json_next_token(s))
            goto fail;
        break;
    case TOK_IDENT:
        if (s->token.u.ident.atom == JS_ATOM_false || s->token.u.ident.atom == JS_ATOM_true) {
            val = JS_NewBool(ctx, s->token.u.ident.atom == JS_ATOM_true);
            if (pr) {
                json_parse_record_init_primitive(ctx, pr, val,
                    s->token.ptr - s->buf_start,
                    s->buf_ptr - s->token.ptr);
            }
        } else if (s->token.u.ident.atom == JS_ATOM_null) {
            val = JS_NULL;
            if (pr) {
                json_parse_record_init_primitive(ctx, pr, val,
                    s->token.ptr - s->buf_start,
                    s->buf_ptr - s->token.ptr);
            }
        } else if (s->token.u.ident.atom == JS_ATOM_NaN && s->ext_json) {
            val = JS_NewFloat64(s->ctx, DYN_NAN);
        } else if (s->token.u.ident.atom == JS_ATOM_Infinity && s->ext_json) {
            val = JS_NewFloat64(s->ctx, DYN_INFINITY);
        } else {
            goto def_token;
        }
        if (json_next_token(s))
            goto fail;
        break;
    default:
    def_token:
        if (s->token.val == TOK_EOF) {
            js_parse_error(s, "Unexpected end of JSON input");
        } else {
            js_parse_error(s, "unexpected token: '%.*s'",
                (int)(s->buf_ptr - s->token.ptr), s->token.ptr);
        }
        goto fail;
    }
    return val;
fail:
    json_free_parse_record(ctx, pr);
    JS_FreeValue(ctx, val);
    return JS_EXCEPTION;
}

static const double json_fast_pow10[16] = {
    1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7,
    1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15
};

#define JSON_FAST_TPL_DEPTH 16

typedef struct {
    JSContext* ctx;
    const uint8_t* p;
    const uint8_t* end;
    BOOL is_latin1;
    int depth;
    JSShape* tpl[JSON_FAST_TPL_DEPTH][2];
} JSONFast8;

static force_inline void jf8_skip_ws(JSONFast8* s)
{
    const uint8_t* p = s->p;
    const uint8_t* end = s->end;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    s->p = p;
}

static no_inline JSValue jf8_parse_string_esc(JSONFast8* s, const uint8_t* run, const uint8_t* p)
{
    const uint8_t* end = s->end;
    StringBuffer b_s, *b = &b_s;
    if (string_buffer_init(s->ctx, b, 64))
        return JS_EXCEPTION;
    if (p > run && string_buffer_write8(b, run, (int)(p - run)))
        goto oom;
    for (;;) {
        const uint8_t* seg = p;
        while ((size_t)(end - p) >= 8) {
            uint64_t v;
            memcpy(&v, p, 8);
            if (swar_has_high(v) | swar_has_less(v, 0x20) | swar_has_byte(v, '"') | swar_has_byte(v, '\\'))
                break;
            p += 8;
        }
        while (p < end) {
            uint8_t ch = *p;
            if (ch == '"' || ch == '\\' || ch < 0x20 || ch >= 0x80)
                break;
            p++;
        }
        if (p > seg && string_buffer_write8(b, seg, (int)(p - seg)))
            goto oom;
        if (unlikely(p >= end))
            goto bad;
        uint8_t c = *p++;
        if (c == '"')
            break;
        if (c < 0x20)
            goto bad;
        if (c == '\\') {
            uint32_t uc;
            if (unlikely(p >= end))
                goto bad;
            c = *p++;
            switch (c) {
            case '"':
            case '\\':
            case '/':
                uc = c;
                break;
            case 'b':
                uc = '\b';
                break;
            case 'f':
                uc = '\f';
                break;
            case 'n':
                uc = '\n';
                break;
            case 'r':
                uc = '\r';
                break;
            case 't':
                uc = '\t';
                break;
            case 'u': {
                int i;
                uc = 0;
                if (unlikely((size_t)(end - p) < 4))
                    goto bad;
                for (i = 0; i < 4; i++) {
                    int h = from_hex(p[i]);
                    if (unlikely(h < 0))
                        goto bad;
                    uc = (uc << 4) | (uint32_t)h;
                }
                p += 4;
                if (string_buffer_putc16(b, uc))
                    goto oom;
                continue;
            }
            default:
                goto bad;
            }
            if (string_buffer_putc8(b, uc))
                goto oom;
        } else if (s->is_latin1) {
            if (string_buffer_putc8(b, c))
                goto oom;
        } else {
            const uint8_t* p_next;
            size_t avail = (size_t)(end - (p - 1));
            int uci = unicode_from_utf8(p - 1, avail < UTF8_CHAR_LEN_MAX ? (int)avail : UTF8_CHAR_LEN_MAX, &p_next);
            if (unlikely(uci < 0 || uci > 0x10FFFF))
                goto bad;
            p = p_next;
            if (string_buffer_putc(b, (uint32_t)uci))
                goto oom;
        }
    }
    s->p = p;
    return string_buffer_end(b);
bad:
    string_buffer_free(b);
    return JS_UNINITIALIZED;
oom:
    string_buffer_free(b);
    return JS_EXCEPTION;
}

static force_inline JSValue jf8_parse_string(JSONFast8* s)
{
    const uint8_t* p = s->p + 1;
    const uint8_t* run = p;
    const uint8_t* end = s->end;
    while ((size_t)(end - p) >= 8) {
        uint64_t v;
        memcpy(&v, p, 8);
        if (swar_has_high(v) | swar_has_less(v, 0x20) | swar_has_byte(v, '"') | swar_has_byte(v, '\\'))
            break;
        p += 8;
    }
    while (p < end) {
        uint8_t ch = *p;
        if (ch == '"' || ch == '\\' || ch < 0x20 || ch >= 0x80)
            break;
        p++;
    }
    if (likely(p < end && *p == '"')) {
        s->p = p + 1;
        return js_new_string8_len(s->ctx, (const char*)run, (int)(p - run));
    }
    if (p < end && *p >= 0x80 && s->is_latin1) {
        while (p < end) {
            uint8_t ch = *p;
            if (ch == '"' || ch == '\\' || ch < 0x20)
                break;
            p++;
        }
        if (likely(p < end && *p == '"')) {
            s->p = p + 1;
            return js_new_string8_len(s->ctx, (const char*)run, (int)(p - run));
        }
    }
    return jf8_parse_string_esc(s, run, p);
}

static no_inline JSValue jf8_parse_number_slow(JSONFast8* s, const uint8_t* p_start, const uint8_t* p)
{
    const uint8_t* end = s->end;
    const char* pnext = NULL;
    size_t nlen;
    JSONTmpBuf128 tmp_s JS_SCRATCH;
    JSATODTempMem atod_mem JS_SCRATCH;
    double d;
    if (p < end && (*p == 'e' || *p == 'E')) {
        p++;
        if (p < end && (*p == '+' || *p == '-'))
            p++;
        if (p >= end || !is_digit(*p))
            return JS_UNINITIALIZED;
        while (p < end && is_digit(*p))
            p++;
    }
    nlen = (size_t)(p - p_start);
    if (nlen >= sizeof(tmp_s.buf))
        return JS_UNINITIALIZED;
    memcpy(tmp_s.buf, p_start, nlen);
    tmp_s.buf[nlen] = '\0';
    d = js_atod(tmp_s.buf, &pnext, 10, 0, &atod_mem);
    if (unlikely(pnext != tmp_s.buf + nlen))
        return JS_UNINITIALIZED;
    s->p = p;
    return JS_NewFloat64(s->ctx, d);
}

static force_inline JSValue jf8_parse_number(JSONFast8* s)
{
    const uint8_t* p_start = s->p;
    const uint8_t* p = p_start;
    const uint8_t* end = s->end;
    BOOL neg = FALSE;
    uint64_t acc = 0;
    int ndig = 0;
    if (*p == '-') {
        neg = TRUE;
        p++;
        if (unlikely(p >= end || !is_digit(*p)))
            return JS_UNINITIALIZED;
    }
    if (*p == '0') {
        p++;
        if (unlikely(p < end && is_digit(*p)))
            return JS_UNINITIALIZED;
        ndig = 1;
    } else {
        while (p < end && is_digit(*p)) {
            if (ndig < 16)
                acc = acc * 10 + (uint64_t)(*p - '0');
            ndig++;
            p++;
        }
    }
    if (likely(ndig <= 15 && (p >= end || (*p != '.' && *p != 'e' && *p != 'E')))) {
        s->p = p;
        if (neg) {
            if (acc > 0 && acc <= 2147483648ULL)
                return JS_NewInt32(s->ctx, (int32_t)(-(int64_t)acc));
            return JS_NewFloat64(s->ctx, -(double)acc);
        }
        if (acc <= 2147483647ULL)
            return JS_NewInt32(s->ctx, (int32_t)acc);
        return JS_NewFloat64(s->ctx, (double)acc);
    }
    if (p < end && *p == '.') {
        int fdig = 0;
        p++;
        if (unlikely(p >= end || !is_digit(*p)))
            return JS_UNINITIALIZED;
        while (p < end && is_digit(*p)) {
            if (ndig + fdig < 16)
                acc = acc * 10 + (uint64_t)(*p - '0');
            fdig++;
            p++;
        }
        if (likely(ndig + fdig <= 15 && fdig <= 15 && (p >= end || (*p != 'e' && *p != 'E')))) {
            double d = (double)acc / json_fast_pow10[fdig];
            s->p = p;
            return JS_NewFloat64(s->ctx, neg ? -d : d);
        }
    }
    return jf8_parse_number_slow(s, p_start, p);
}

static JSValue jf8_parse_value(JSONFast8* s);

static BOOL jf_shape_keys_clean(JSRuntime* rt, JSShape* sh, BOOL allow_wide, BOOL allow_high8)
{
    JSShapeProperty* prs;
    int i;
    if (!sh->is_hashed || sh->prop_count <= 0 || sh->prop_count > JSON_TPL_MAX)
        return FALSE;
    prs = get_shape_prop(sh);
    for (i = 0; i < sh->prop_count; i++) {
        JSAtom a = prs[i].atom;
        JSString* str;
        uint32_t j, len;
        if (a == JS_ATOM_NULL || __JS_AtomIsTaggedInt(a))
            return FALSE;
        str = rt->atom_array[a];
        if (!str->is_wide_char) {
            len = str->len;
            for (j = 0; j < len; j++) {
                uint8_t c = str->u.str8[j];
                if (c < 0x20 || (!allow_high8 && c >= 0x80) || c == '"' || c == '\\')
                    return FALSE;
            }
        } else {
            if (!allow_wide)
                return FALSE;
            len = str->len;
            for (j = 0; j < len; j++) {
                uint16_t c = str->u.str16[j];
                if (c < 0x20 || c == '"' || c == '\\')
                    return FALSE;
            }
        }
    }
    return TRUE;
}

static force_inline BOOL jf8_match_atom_key(JSONFast8* s, JSAtom want)
{
    JSString* str;
    const uint8_t* p = s->p;
    const uint8_t* end = s->end;
    uint32_t len;
    if (unlikely(__JS_AtomIsTaggedInt(want)))
        return FALSE;
    str = s->ctx->rt->atom_array[want];
    if (unlikely(str->is_wide_char))
        return FALSE;
    len = str->len;
    if (unlikely((size_t)(end - p) < (size_t)len + 3 || p[0] != '"'
            || p[len + 1] != '"' || memcmp(p + 1, str->u.str8, len) != 0))
        return FALSE;
    p += len + 2;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    if (unlikely(p >= end || *p != ':'))
        return FALSE;
    s->p = p + 1;
    return TRUE;
}

static JSValue jf8_parse_object(JSONFast8* s)
{
    JSContext* ctx = s->ctx;
    int depth = s->depth;
    JSShape* tpl = NULL;
    JSShapeProperty* tprs = NULL;
    JSONObjScratch os JS_SCRATCH;
    JSProperty* props = os.props;
    JSAtom* atoms = os.atoms;
    JSValue obj = JS_UNDEFINED, prop_val;
    int n = 0, borrowed = 0, r;
    BOOL match = FALSE;

    s->p++;
    jf8_skip_ws(s);
    if (s->p < s->end && *s->p == '}') {
        s->p++;
        return JS_NewObject(ctx);
    }
    if (depth < JSON_FAST_TPL_DEPTH) {
        JSShape* t0 = s->tpl[depth][0];
        if (t0 && t0->prop_count > 0 && jf8_match_atom_key(s, get_shape_prop(t0)[0].atom)) {
            tpl = t0;
            tprs = get_shape_prop(tpl);
            match = TRUE;
        } else {
            JSShape* t1 = s->tpl[depth][1];
            if (t1 && t1->prop_count > 0 && jf8_match_atom_key(s, get_shape_prop(t1)[0].atom)) {
                s->tpl[depth][1] = t0;
                s->tpl[depth][0] = t1;
                tpl = t1;
                tprs = get_shape_prop(tpl);
                match = TRUE;
            }
        }
    }
    s->depth++;
    for (;;) {
        JSAtom prop_name;
        BOOL is_borrowed = FALSE;
        if (match && n == 0) {
            prop_name = tprs[0].atom;
            is_borrowed = TRUE;
        } else if (match && n < tpl->prop_count && jf8_match_atom_key(s, tprs[n].atom)) {
            prop_name = tprs[n].atom;
            is_borrowed = TRUE;
        } else {
            JSValue ks;
            match = FALSE;
            if (unlikely(s->p >= s->end || *s->p != '"'))
                goto bad;
            ks = jf8_parse_string(s);
            if (unlikely(JS_IsUninitialized(ks)))
                goto bad;
            if (unlikely(JS_IsException(ks)))
                goto exc;
            prop_name = JS_ValueToAtom(ctx, ks);
            JS_FreeValue(ctx, ks);
            if (unlikely(prop_name == JS_ATOM_NULL))
                goto exc;
            jf8_skip_ws(s);
            if (unlikely(s->p >= s->end || *s->p != ':')) {
                JS_FreeAtom(ctx, prop_name);
                goto bad;
            }
            s->p++;
        }
        prop_val = jf8_parse_value(s);
        if (unlikely(JS_IsUninitialized(prop_val))) {
            if (!is_borrowed)
                JS_FreeAtom(ctx, prop_name);
            goto bad;
        }
        if (unlikely(JS_IsException(prop_val))) {
            if (!is_borrowed)
                JS_FreeAtom(ctx, prop_name);
            goto exc;
        }
        if (JS_IsUndefined(obj) && n < JSON_TPL_MAX) {
            atoms[n] = prop_name;
            props[n].u.value = prop_val;
            if (is_borrowed)
                borrowed = n + 1;
            n++;
        } else {
            int i;
            if (JS_IsUndefined(obj)) {
                obj = JS_NewObject(ctx);
                if (unlikely(JS_IsException(obj))) {
                    if (!is_borrowed)
                        JS_FreeAtom(ctx, prop_name);
                    JS_FreeValue(ctx, prop_val);
                    goto exc;
                }
                for (i = 0; i < n; i++) {
                    r = JS_DefinePropertyValue(ctx, obj, atoms[i], props[i].u.value, JS_PROP_C_W_E);
                    if (i >= borrowed)
                        JS_FreeAtom(ctx, atoms[i]);
                    if (unlikely(r < 0)) {
                        for (i++; i < n; i++) {
                            if (i >= borrowed)
                                JS_FreeAtom(ctx, atoms[i]);
                            JS_FreeValue(ctx, props[i].u.value);
                        }
                        n = 0;
                        if (!is_borrowed)
                            JS_FreeAtom(ctx, prop_name);
                        JS_FreeValue(ctx, prop_val);
                        goto exc;
                    }
                }
                n = 0;
                borrowed = 0;
            }
            r = JS_DefinePropertyValue(ctx, obj, prop_name, prop_val, JS_PROP_C_W_E);
            if (!is_borrowed)
                JS_FreeAtom(ctx, prop_name);
            if (unlikely(r < 0))
                goto exc;
        }
        jf8_skip_ws(s);
        if (s->p < s->end && *s->p == ',') {
            s->p++;
            jf8_skip_ws(s);
            continue;
        }
        if (unlikely(s->p >= s->end || *s->p != '}'))
            goto bad;
        s->p++;
        break;
    }
    s->depth--;
    if (JS_IsUndefined(obj) && match && n == tpl->prop_count)
        return JS_NewObjectFromShape(ctx, js_dup_shape(tpl), JS_CLASS_OBJECT, props);
    if (JS_IsUndefined(obj)) {
        int i;
        obj = JS_NewObject(ctx);
        if (unlikely(JS_IsException(obj))) {
            s->depth++;
            goto exc;
        }
        for (i = 0; i < n; i++) {
            r = JS_DefinePropertyValue(ctx, obj, atoms[i], props[i].u.value, JS_PROP_C_W_E);
            if (i >= borrowed)
                JS_FreeAtom(ctx, atoms[i]);
            if (unlikely(r < 0)) {
                for (i++; i < n; i++) {
                    if (i >= borrowed)
                        JS_FreeAtom(ctx, atoms[i]);
                    JS_FreeValue(ctx, props[i].u.value);
                }
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
        }
    }
    if (depth < JSON_FAST_TPL_DEPTH) {
        JSShape* sh = JS_VALUE_GET_OBJ(obj)->shape;
        if (sh != s->tpl[depth][0] && sh != s->tpl[depth][1]
            && jf_shape_keys_clean(ctx->rt, sh, FALSE, s->is_latin1)) {
            if (s->tpl[depth][1])
                js_free_shape(ctx->rt, s->tpl[depth][1]);
            s->tpl[depth][1] = s->tpl[depth][0];
            s->tpl[depth][0] = js_dup_shape(sh);
        }
    }
    return obj;
bad:
    s->depth--;
    while (n > 0) {
        n--;
        if (n >= borrowed)
            JS_FreeAtom(ctx, atoms[n]);
        JS_FreeValue(ctx, props[n].u.value);
    }
    JS_FreeValue(ctx, obj);
    return JS_UNINITIALIZED;
exc:
    s->depth--;
    while (n > 0) {
        n--;
        if (n >= borrowed)
            JS_FreeAtom(ctx, atoms[n]);
        JS_FreeValue(ctx, props[n].u.value);
    }
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue jf8_parse_array(JSONFast8* s)
{
    JSContext* ctx = s->ctx;
    JSValue val;
    JSObject* ap;

    s->p++;
    jf8_skip_ws(s);
    val = JS_NewArray(ctx);
    if (unlikely(JS_IsException(val)))
        return JS_EXCEPTION;
    if (s->p < s->end && *s->p == ']') {
        s->p++;
        return val;
    }
    ap = JS_VALUE_GET_OBJ(val);
    for (;;) {
        JSValue el = jf8_parse_value(s);
        if (unlikely(JS_IsUninitialized(el))) {
            JS_FreeValue(ctx, val);
            return JS_UNINITIALIZED;
        }
        if (unlikely(JS_IsException(el))) {
            JS_FreeValue(ctx, val);
            return JS_EXCEPTION;
        }
        if (unlikely(add_fast_array_element(ctx, ap, el, JS_PROP_THROW) < 0)) {
            JS_FreeValue(ctx, val);
            return JS_EXCEPTION;
        }
        jf8_skip_ws(s);
        if (s->p < s->end && *s->p == ',') {
            s->p++;
            continue;
        }
        if (unlikely(s->p >= s->end || *s->p != ']')) {
            JS_FreeValue(ctx, val);
            return JS_UNINITIALIZED;
        }
        s->p++;
        return val;
    }
}

static JSValue jf8_parse_value(JSONFast8* s)
{
    jf8_skip_ws(s);
    if (unlikely(s->p >= s->end))
        return JS_UNINITIALIZED;
    switch (*s->p) {
    case '{':
        if (unlikely(js_check_stack_overflow(s->ctx->rt, 0)))
            return JS_UNINITIALIZED;
        return jf8_parse_object(s);
    case '[':
        if (unlikely(js_check_stack_overflow(s->ctx->rt, 0)))
            return JS_UNINITIALIZED;
        return jf8_parse_array(s);
    case '"':
        return jf8_parse_string(s);
    case '-':
    case '0':
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
    case '8':
    case '9':
        return jf8_parse_number(s);
    case 't':
        if (likely((size_t)(s->end - s->p) >= 4 && memcmp(s->p, "true", 4) == 0)) {
            s->p += 4;
            return JS_TRUE;
        }
        return JS_UNINITIALIZED;
    case 'f':
        if (likely((size_t)(s->end - s->p) >= 5 && memcmp(s->p, "false", 5) == 0)) {
            s->p += 5;
            return JS_FALSE;
        }
        return JS_UNINITIALIZED;
    case 'n':
        if (likely((size_t)(s->end - s->p) >= 4 && memcmp(s->p, "null", 4) == 0)) {
            s->p += 4;
            return JS_NULL;
        }
        return JS_UNINITIALIZED;
    default:
        return JS_UNINITIALIZED;
    }
}

static JSValue json_parse_fast8(JSContext* ctx, const uint8_t* buf, size_t buf_len, BOOL is_latin1)
{
    JSONFast8 st;
    JSValue val;
    int i;
    if (unlikely(buf_len > JS_STRING_LEN_MAX))
        return JS_UNINITIALIZED;
    st.ctx = ctx;
    st.p = buf;
    st.end = buf + buf_len;
    st.is_latin1 = is_latin1;
    st.depth = 0;
    memset(st.tpl, 0, sizeof(st.tpl));
    val = jf8_parse_value(&st);
    if (!JS_IsUninitialized(val) && !JS_IsException(val)) {
        jf8_skip_ws(&st);
        if (unlikely(st.p != st.end)) {
            JS_FreeValue(ctx, val);
            val = JS_UNINITIALIZED;
        }
    }
    for (i = 0; i < JSON_FAST_TPL_DEPTH; i++) {
        if (st.tpl[i][0])
            js_free_shape(ctx->rt, st.tpl[i][0]);
        if (st.tpl[i][1])
            js_free_shape(ctx->rt, st.tpl[i][1]);
    }
    return val;
}

typedef struct {
    JSContext* ctx;
    const uint16_t* p;
    const uint16_t* end;
    int depth;
    JSShape* tpl[JSON_FAST_TPL_DEPTH][2];
} JSONFast16;

static force_inline void jf16_skip_ws(JSONFast16* s)
{
    const uint16_t* p = s->p;
    const uint16_t* end = s->end;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    s->p = p;
}

static force_inline JSValue jf16_parse_string(JSONFast16* s)
{
    const uint16_t* p = s->p + 1;
    const uint16_t* run = p;
    const uint16_t* end = s->end;
    uint16_t wide = 0;
    while (p < end) {
        uint16_t ch = *p;
        if (ch == '"' || ch == '\\' || ch < 0x20)
            break;
        wide |= ch;
        p++;
    }
    if (likely(p < end && *p == '"')) {
        int slen = (int)(p - run);
        s->p = p + 1;
        if (slen == 0)
            return JS_AtomToString(s->ctx, JS_ATOM_empty_string);
        if (wide < 0x100) {
            JSString* sp = js_alloc_string(s->ctx, slen, 0);
            int i;
            if (!sp)
                return JS_EXCEPTION;
            for (i = 0; i < slen; i++)
                sp->u.str8[i] = (uint8_t)run[i];
            sp->u.str8[slen] = '\0';
            return JS_MKPTR(JS_TAG_STRING, sp);
        }
        return js_new_string16_len(s->ctx, run, slen);
    }
    return JS_UNINITIALIZED;
}

static force_inline JSValue jf16_parse_number(JSONFast16* s)
{
    const uint16_t* p = s->p;
    const uint16_t* end = s->end;
    BOOL neg = FALSE;
    uint64_t acc = 0;
    int ndig = 0;
    if (*p == '-') {
        neg = TRUE;
        p++;
        if (unlikely(p >= end || *p < '0' || *p > '9'))
            return JS_UNINITIALIZED;
    }
    if (*p == '0') {
        p++;
        if (unlikely(p < end && *p >= '0' && *p <= '9'))
            return JS_UNINITIALIZED;
        ndig = 1;
    } else {
        while (p < end && *p >= '0' && *p <= '9') {
            if (ndig < 16)
                acc = acc * 10 + (uint64_t)(*p - '0');
            ndig++;
            p++;
        }
    }
    if (likely(ndig <= 15 && (p >= end || (*p != '.' && *p != 'e' && *p != 'E')))) {
        s->p = p;
        if (neg) {
            if (acc > 0 && acc <= 2147483648ULL)
                return JS_NewInt32(s->ctx, (int32_t)(-(int64_t)acc));
            return JS_NewFloat64(s->ctx, -(double)acc);
        }
        if (acc <= 2147483647ULL)
            return JS_NewInt32(s->ctx, (int32_t)acc);
        return JS_NewFloat64(s->ctx, (double)acc);
    }
    if (p < end && *p == '.') {
        int fdig = 0;
        p++;
        if (unlikely(p >= end || *p < '0' || *p > '9'))
            return JS_UNINITIALIZED;
        while (p < end && *p >= '0' && *p <= '9') {
            if (ndig + fdig < 16)
                acc = acc * 10 + (uint64_t)(*p - '0');
            fdig++;
            p++;
        }
        if (likely(ndig + fdig <= 15 && fdig <= 15 && (p >= end || (*p != 'e' && *p != 'E')))) {
            double d = (double)acc / json_fast_pow10[fdig];
            s->p = p;
            return JS_NewFloat64(s->ctx, neg ? -d : d);
        }
    }
    return JS_UNINITIALIZED;
}

static JSValue jf16_parse_value(JSONFast16* s);

static force_inline BOOL jf16_match_atom_key(JSONFast16* s, JSAtom want)
{
    JSString* str;
    const uint16_t* p = s->p;
    const uint16_t* end = s->end;
    uint32_t i, len;
    if (unlikely(__JS_AtomIsTaggedInt(want)))
        return FALSE;
    str = s->ctx->rt->atom_array[want];
    len = str->len;
    if (unlikely((size_t)(end - p) < (size_t)len + 3 || p[0] != '"' || p[len + 1] != '"'))
        return FALSE;
    if (likely(!str->is_wide_char)) {
        const uint8_t* s8 = str->u.str8;
        for (i = 0; i < len; i++) {
            if (p[i + 1] != s8[i])
                return FALSE;
        }
    } else if (memcmp(p + 1, str->u.str16, (size_t)len * 2) != 0) {
        return FALSE;
    }
    p += len + 2;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    if (unlikely(p >= end || *p != ':'))
        return FALSE;
    s->p = p + 1;
    return TRUE;
}

static JSValue jf16_parse_object(JSONFast16* s)
{
    JSContext* ctx = s->ctx;
    int depth = s->depth;
    JSShape* tpl = NULL;
    JSShapeProperty* tprs = NULL;
    JSONObjScratch os JS_SCRATCH;
    JSProperty* props = os.props;
    JSAtom* atoms = os.atoms;
    JSValue obj = JS_UNDEFINED, prop_val;
    int n = 0, borrowed = 0, r;
    BOOL match = FALSE;

    s->p++;
    jf16_skip_ws(s);
    if (s->p < s->end && *s->p == '}') {
        s->p++;
        return JS_NewObject(ctx);
    }
    if (depth < JSON_FAST_TPL_DEPTH) {
        JSShape* t0 = s->tpl[depth][0];
        if (t0 && t0->prop_count > 0 && jf16_match_atom_key(s, get_shape_prop(t0)[0].atom)) {
            tpl = t0;
            tprs = get_shape_prop(tpl);
            match = TRUE;
        } else {
            JSShape* t1 = s->tpl[depth][1];
            if (t1 && t1->prop_count > 0 && jf16_match_atom_key(s, get_shape_prop(t1)[0].atom)) {
                s->tpl[depth][1] = t0;
                s->tpl[depth][0] = t1;
                tpl = t1;
                tprs = get_shape_prop(tpl);
                match = TRUE;
            }
        }
    }
    s->depth++;
    for (;;) {
        JSAtom prop_name;
        BOOL is_borrowed = FALSE;
        if (match && n == 0) {
            prop_name = tprs[0].atom;
            is_borrowed = TRUE;
        } else if (match && n < tpl->prop_count && jf16_match_atom_key(s, tprs[n].atom)) {
            prop_name = tprs[n].atom;
            is_borrowed = TRUE;
        } else {
            JSValue ks;
            match = FALSE;
            if (unlikely(s->p >= s->end || *s->p != '"'))
                goto bad;
            ks = jf16_parse_string(s);
            if (unlikely(JS_IsUninitialized(ks)))
                goto bad;
            if (unlikely(JS_IsException(ks)))
                goto exc;
            prop_name = JS_ValueToAtom(ctx, ks);
            JS_FreeValue(ctx, ks);
            if (unlikely(prop_name == JS_ATOM_NULL))
                goto exc;
            jf16_skip_ws(s);
            if (unlikely(s->p >= s->end || *s->p != ':')) {
                JS_FreeAtom(ctx, prop_name);
                goto bad;
            }
            s->p++;
        }
        prop_val = jf16_parse_value(s);
        if (unlikely(JS_IsUninitialized(prop_val))) {
            if (!is_borrowed)
                JS_FreeAtom(ctx, prop_name);
            goto bad;
        }
        if (unlikely(JS_IsException(prop_val))) {
            if (!is_borrowed)
                JS_FreeAtom(ctx, prop_name);
            goto exc;
        }
        if (JS_IsUndefined(obj) && n < JSON_TPL_MAX) {
            atoms[n] = prop_name;
            props[n].u.value = prop_val;
            if (is_borrowed)
                borrowed = n + 1;
            n++;
        } else {
            int i;
            if (JS_IsUndefined(obj)) {
                obj = JS_NewObject(ctx);
                if (unlikely(JS_IsException(obj))) {
                    if (!is_borrowed)
                        JS_FreeAtom(ctx, prop_name);
                    JS_FreeValue(ctx, prop_val);
                    goto exc;
                }
                for (i = 0; i < n; i++) {
                    r = JS_DefinePropertyValue(ctx, obj, atoms[i], props[i].u.value, JS_PROP_C_W_E);
                    if (i >= borrowed)
                        JS_FreeAtom(ctx, atoms[i]);
                    if (unlikely(r < 0)) {
                        for (i++; i < n; i++) {
                            if (i >= borrowed)
                                JS_FreeAtom(ctx, atoms[i]);
                            JS_FreeValue(ctx, props[i].u.value);
                        }
                        n = 0;
                        if (!is_borrowed)
                            JS_FreeAtom(ctx, prop_name);
                        JS_FreeValue(ctx, prop_val);
                        goto exc;
                    }
                }
                n = 0;
                borrowed = 0;
            }
            r = JS_DefinePropertyValue(ctx, obj, prop_name, prop_val, JS_PROP_C_W_E);
            if (!is_borrowed)
                JS_FreeAtom(ctx, prop_name);
            if (unlikely(r < 0))
                goto exc;
        }
        jf16_skip_ws(s);
        if (s->p < s->end && *s->p == ',') {
            s->p++;
            jf16_skip_ws(s);
            continue;
        }
        if (unlikely(s->p >= s->end || *s->p != '}'))
            goto bad;
        s->p++;
        break;
    }
    s->depth--;
    if (JS_IsUndefined(obj) && match && n == tpl->prop_count)
        return JS_NewObjectFromShape(ctx, js_dup_shape(tpl), JS_CLASS_OBJECT, props);
    if (JS_IsUndefined(obj)) {
        int i;
        obj = JS_NewObject(ctx);
        if (unlikely(JS_IsException(obj))) {
            s->depth++;
            goto exc;
        }
        for (i = 0; i < n; i++) {
            r = JS_DefinePropertyValue(ctx, obj, atoms[i], props[i].u.value, JS_PROP_C_W_E);
            if (i >= borrowed)
                JS_FreeAtom(ctx, atoms[i]);
            if (unlikely(r < 0)) {
                for (i++; i < n; i++) {
                    if (i >= borrowed)
                        JS_FreeAtom(ctx, atoms[i]);
                    JS_FreeValue(ctx, props[i].u.value);
                }
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
        }
    }
    if (depth < JSON_FAST_TPL_DEPTH) {
        JSShape* sh = JS_VALUE_GET_OBJ(obj)->shape;
        if (sh != s->tpl[depth][0] && sh != s->tpl[depth][1]
            && jf_shape_keys_clean(ctx->rt, sh, TRUE, TRUE)) {
            if (s->tpl[depth][1])
                js_free_shape(ctx->rt, s->tpl[depth][1]);
            s->tpl[depth][1] = s->tpl[depth][0];
            s->tpl[depth][0] = js_dup_shape(sh);
        }
    }
    return obj;
bad:
    s->depth--;
    while (n > 0) {
        n--;
        if (n >= borrowed)
            JS_FreeAtom(ctx, atoms[n]);
        JS_FreeValue(ctx, props[n].u.value);
    }
    JS_FreeValue(ctx, obj);
    return JS_UNINITIALIZED;
exc:
    s->depth--;
    while (n > 0) {
        n--;
        if (n >= borrowed)
            JS_FreeAtom(ctx, atoms[n]);
        JS_FreeValue(ctx, props[n].u.value);
    }
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue jf16_parse_array(JSONFast16* s)
{
    JSContext* ctx = s->ctx;
    JSValue val;
    JSObject* ap;

    s->p++;
    jf16_skip_ws(s);
    val = JS_NewArray(ctx);
    if (unlikely(JS_IsException(val)))
        return JS_EXCEPTION;
    if (s->p < s->end && *s->p == ']') {
        s->p++;
        return val;
    }
    ap = JS_VALUE_GET_OBJ(val);
    for (;;) {
        JSValue el = jf16_parse_value(s);
        if (unlikely(JS_IsUninitialized(el))) {
            JS_FreeValue(ctx, val);
            return JS_UNINITIALIZED;
        }
        if (unlikely(JS_IsException(el))) {
            JS_FreeValue(ctx, val);
            return JS_EXCEPTION;
        }
        if (unlikely(add_fast_array_element(ctx, ap, el, JS_PROP_THROW) < 0)) {
            JS_FreeValue(ctx, val);
            return JS_EXCEPTION;
        }
        jf16_skip_ws(s);
        if (s->p < s->end && *s->p == ',') {
            s->p++;
            continue;
        }
        if (unlikely(s->p >= s->end || *s->p != ']')) {
            JS_FreeValue(ctx, val);
            return JS_UNINITIALIZED;
        }
        s->p++;
        return val;
    }
}

static JSValue jf16_parse_value(JSONFast16* s)
{
    jf16_skip_ws(s);
    if (unlikely(s->p >= s->end))
        return JS_UNINITIALIZED;
    switch (*s->p) {
    case '{':
        if (unlikely(js_check_stack_overflow(s->ctx->rt, 0)))
            return JS_UNINITIALIZED;
        return jf16_parse_object(s);
    case '[':
        if (unlikely(js_check_stack_overflow(s->ctx->rt, 0)))
            return JS_UNINITIALIZED;
        return jf16_parse_array(s);
    case '"':
        return jf16_parse_string(s);
    case '-':
    case '0':
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
    case '8':
    case '9':
        return jf16_parse_number(s);
    case 't':
        if (likely((size_t)(s->end - s->p) >= 4
                && s->p[1] == 'r' && s->p[2] == 'u' && s->p[3] == 'e')) {
            s->p += 4;
            return JS_TRUE;
        }
        return JS_UNINITIALIZED;
    case 'f':
        if (likely((size_t)(s->end - s->p) >= 5
                && s->p[1] == 'a' && s->p[2] == 'l' && s->p[3] == 's' && s->p[4] == 'e')) {
            s->p += 5;
            return JS_FALSE;
        }
        return JS_UNINITIALIZED;
    case 'n':
        if (likely((size_t)(s->end - s->p) >= 4
                && s->p[1] == 'u' && s->p[2] == 'l' && s->p[3] == 'l')) {
            s->p += 4;
            return JS_NULL;
        }
        return JS_UNINITIALIZED;
    default:
        return JS_UNINITIALIZED;
    }
}

static JSValue json_parse_fast16(JSContext* ctx, const uint16_t* buf, size_t buf_len)
{
    JSONFast16 st;
    JSValue val;
    int i;
    st.ctx = ctx;
    st.p = buf;
    st.end = buf + buf_len;
    st.depth = 0;
    memset(st.tpl, 0, sizeof(st.tpl));
    val = jf16_parse_value(&st);
    if (!JS_IsUninitialized(val) && !JS_IsException(val)) {
        jf16_skip_ws(&st);
        if (unlikely(st.p != st.end)) {
            JS_FreeValue(ctx, val);
            val = JS_UNINITIALIZED;
        }
    }
    for (i = 0; i < JSON_FAST_TPL_DEPTH; i++) {
        if (st.tpl[i][0])
            js_free_shape(ctx->rt, st.tpl[i][0]);
        if (st.tpl[i][1])
            js_free_shape(ctx->rt, st.tpl[i][1]);
    }
    return val;
}

static JSValue JS_ParseJSON3_inner(JSContext* ctx, const char* buf, size_t buf_len,
    const char* filename, int flags, JSONParseRecord* pr, BOOL try_fast)
{
    JSParseState s1 JS_SCRATCH;
    JSParseState* s = &s1;
    JSValue val = JS_UNDEFINED;
    JSONShapeTpl tpl;
    int i;

    if (likely(try_fast && flags == 0 && pr == NULL)) {
        val = json_parse_fast8(ctx, (const uint8_t*)buf, buf_len, FALSE);
        if (likely(!JS_IsUninitialized(val)))
            return val;
        val = JS_UNDEFINED;
    }

    js_parse_init(ctx, s, buf, buf_len, filename);
    s->ext_json = ((flags & JS_PARSE_JSON_EXT) != 0);
    if (!s->ext_json) {
        memset(&tpl, 0, sizeof tpl);
        s->json_tpl = &tpl;
    }
    if (json_next_token(s))
        goto fail;
    val = json_parse_value(s, pr);
    if (JS_IsException(val))
        goto fail;
    if (s->token.val != TOK_EOF) {
        if (js_parse_error(s, "unexpected data at the end")) {
            json_free_parse_record(ctx, pr);
            goto fail;
        }
    }
    if (s->json_tpl) {
        for (i = 0; i < JSON_TPL_DEPTH; i++)
            if (tpl.sh[i])
                js_free_shape(ctx->rt, tpl.sh[i]);
    }
    return val;
fail:
    if (s->json_tpl) {
        for (i = 0; i < JSON_TPL_DEPTH; i++)
            if (tpl.sh[i])
                js_free_shape(ctx->rt, tpl.sh[i]);
    }
    JS_FreeValue(ctx, val);
    free_token(s, &s->token);
    return JS_EXCEPTION;
}

static JSValue JS_ParseJSON3(JSContext* ctx, const char* buf, size_t buf_len,
    const char* filename, int flags, JSONParseRecord* pr)
{
    return JS_ParseJSON3_inner(ctx, buf, buf_len, filename, flags, pr, TRUE);
}

JSValue JS_ParseJSON2(JSContext* ctx, const char* buf, size_t buf_len,
    const char* filename, int flags)
{
    return JS_ParseJSON3(ctx, buf, buf_len, filename, flags, NULL);
}

JSValue JS_ParseJSON(JSContext* ctx, const char* buf, size_t buf_len,
    const char* filename)
{
    return JS_ParseJSON3(ctx, buf, buf_len, filename, 0, NULL);
}

static JSValue internalize_json_property(JSContext* ctx, JSValueConst holder,
    JSAtom name, JSValueConst reviver,
    const char* text_str, JSONParseRecord* pr)
{
    JSValue val, new_el, name_val, res, context;
    JSValueConst args[3];
    int ret, is_array;
    uint32_t i, len = 0;
    JSAtom prop;
    JSPropertyEnum* atoms = NULL;

    if (js_check_stack_overflow(ctx->rt, 0)) {
        return JS_ThrowStackOverflow(ctx);
    }

    val = JS_GetProperty(ctx, holder, name);
    if (JS_IsException(val))
        return val;

    if (pr) {
        if (JS_IsArray(ctx, pr->value)) {
            if (__JS_AtomIsTaggedInt(name)) {
                uint32_t idx = __JS_AtomToUInt32(name);
                if (idx < pr->u.array.count) {
                    pr = &pr->u.array.elements[idx];
                } else {
                    pr = NULL;
                }
            }
        } else {
            pr = json_parse_record_find(pr, name);
        }
        if (pr && !js_same_value(ctx, pr->value, val)) {
            pr = NULL;
        }
    }

    context = JS_NewObject(ctx);
    if (JS_IsException(context))
        goto fail;

    if (JS_IsObject(val)) {
        is_array = JS_IsArray(ctx, val);
        if (is_array < 0)
            goto fail;
        if (is_array) {
            if (js_get_length32(ctx, &len, val))
                goto fail;
        } else {
            ret = JS_GetOwnPropertyNamesInternal(ctx, &atoms, &len, JS_VALUE_GET_OBJ(val), JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK);
            if (ret < 0)
                goto fail;
        }
        for (i = 0; i < len; i++) {
            if (is_array) {
                prop = JS_NewAtomUInt32(ctx, i);
                if (prop == JS_ATOM_NULL)
                    goto fail;
            } else {
                prop = JS_DupAtom(ctx, atoms[i].atom);
            }
            new_el = internalize_json_property(ctx, val, prop, reviver, text_str, pr);
            if (JS_IsException(new_el)) {
                JS_FreeAtom(ctx, prop);
                goto fail;
            }
            if (JS_IsUndefined(new_el)) {
                ret = JS_DeleteProperty(ctx, val, prop, 0);
            } else {
                ret = JS_DefinePropertyValue(ctx, val, prop, new_el, JS_PROP_C_W_E);
            }
            JS_FreeAtom(ctx, prop);
            if (ret < 0)
                goto fail;
        }
    } else {
        if (pr) {
            new_el = JS_NewStringLenWtf8(ctx, text_str + pr->u.primitive.source_pos,
                pr->u.primitive.source_len);
            if (JS_IsException(new_el))
                goto fail;
            if (JS_DefinePropertyValue(ctx, context, JS_ATOM_source, new_el, JS_PROP_C_W_E) < 0)
                goto fail;
        }
    }
    JS_FreePropertyEnum(ctx, atoms, len);
    atoms = NULL;
    name_val = JS_AtomToValue(ctx, name);
    if (JS_IsException(name_val))
        goto fail;
    args[0] = name_val;
    args[1] = val;
    args[2] = context;
    res = JS_Call(ctx, reviver, holder, 3, args);
    JS_FreeValue(ctx, name_val);
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, context);
    return res;
fail:
    JS_FreePropertyEnum(ctx, atoms, len);
    JS_FreeValue(ctx, context);
    JS_FreeValue(ctx, val);
    return JS_EXCEPTION;
}

static JSValue js_json_parse(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj;
    const char* str;
    size_t len;
    BOOL tried_fast8 = FALSE;

    if (likely(argc <= 1 || !JS_IsFunction(ctx, argv[1]))) {
        if (likely(JS_VALUE_GET_TAG(argv[0]) == JS_TAG_STRING)) {
            JSString* sp = JS_VALUE_GET_STRING(argv[0]);
            if (likely(!sp->is_wide_char)) {
                tried_fast8 = TRUE;
                obj = json_parse_fast8(ctx, js_str_data8(sp), sp->len, TRUE);
            } else {
                obj = json_parse_fast16(ctx, js_str_data16(sp), sp->len);
            }
            if (likely(!JS_IsUninitialized(obj)))
                return obj;
        }
    }

    str = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!str)
        return JS_EXCEPTION;
    if (argc > 1 && JS_IsFunction(ctx, argv[1])) {
        JSONParseRecord pr_s, *pr = &pr_s, *pr1;
        JSValue root;
        JSValueConst reviver;
        int size;

        reviver = argv[1];
        root = JS_NewObject(ctx);
        if (JS_IsException(root))
            goto fail;
        json_parse_record_init_obj(ctx, pr, root);
        size = 0;
        pr1 = json_parse_record_add(ctx, pr, JS_ATOM_empty_string, &size);
        if (!pr1)
            goto fail1;

        obj = JS_ParseJSON3(ctx, str, len, "<input>", 0, pr1);
        if (JS_IsException(obj))
            goto fail1;

        if (JS_DefinePropertyValue(ctx, root, JS_ATOM_empty_string, obj,
                JS_PROP_C_W_E)
            < 0) {
        fail1:
            json_free_parse_record(ctx, pr);
            JS_FreeValue(ctx, root);
            goto fail;
        }

        obj = internalize_json_property(ctx, root, JS_ATOM_empty_string,
            reviver, str, pr);
        json_free_parse_record(ctx, pr);
        JS_FreeValue(ctx, root);
    } else {
        obj = JS_ParseJSON3_inner(ctx, str, len, "<input>", 0, NULL, !tried_fast8);
    }
    JS_FreeCString(ctx, str);
    return obj;
fail:
    JS_FreeCString(ctx, str);
    return JS_EXCEPTION;
}

static JSValue js_json_isRawJSON(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst obj = argv[0];
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
        JSObject* p = JS_VALUE_GET_OBJ(obj);
        return JS_NewBool(ctx, p->class_id == JS_CLASS_RAWJSON);
    } else {
        return JS_FALSE;
    }
}

static JSValue js_json_rawJSON(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue str, res, obj;
    JSString* p;
    str = JS_ToString(ctx, argv[0]);
    if (JS_IsException(str))
        return str;
    p = JS_VALUE_GET_STRING(str);
    if (p->len == 0)
        goto syntax_error;
    {
        uint32_t c0 = string_get(p, 0), c1 = string_get(p, p->len - 1);
        if (c0 == '\t' || c0 == '\n' || c0 == '\r' || c0 == ' '
            || c1 == '\t' || c1 == '\n' || c1 == '\r' || c1 == ' ')
            goto syntax_error;
    }
    res = js_json_parse(ctx, JS_UNDEFINED, 1, (JSValueConst*)&str);
    if (JS_IsException(res)) {
    syntax_error:
        JS_ThrowSyntaxError(ctx, "invalid rawJSON string");
        goto fail;
    }
    if (JS_VALUE_GET_TAG(res) == JS_TAG_OBJECT) {
        JS_FreeValue(ctx, res);
        goto syntax_error;
    }
    JS_FreeValue(ctx, res);

    obj = JS_NewObjectProtoClass(ctx, JS_NULL, JS_CLASS_RAWJSON);
    if (JS_IsException(obj))
        goto fail;
    if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_rawJSON, str, JS_PROP_ENUMERABLE) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    JS_PreventExtensions(ctx, obj);
    return obj;
fail:
    JS_FreeValue(ctx, str);
    return JS_EXCEPTION;
}

static void json_cycle_stack_init(JSONCycleStack* cs)
{
    cs->entries = cs->inline_entries;
    cs->hash_table = NULL;
    cs->count = 0;
    cs->size = JSON_CYCLE_INLINE;
    cs->hash_size = 0;
}

static void json_cycle_stack_free(JSContext* ctx, JSONCycleStack* cs)
{
    if (cs->entries != cs->inline_entries)
        js_free(ctx, cs->entries);
    if (unlikely(cs->hash_table != NULL))
        js_free(ctx, cs->hash_table);
    cs->entries = cs->inline_entries;
    cs->hash_table = NULL;
}

static uint32_t json_ptr_hash(JSObject* p)
{
    uint64_t x = (uint64_t)(uintptr_t)p;
    x = (x ^ (x >> 30)) * (uint64_t)0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * (uint64_t)0x94d049bb133111ebULL;
    x = x ^ (x >> 31);
    return (uint32_t)x;
}

static int json_cycle_stack_rehash(JSContext* ctx, JSONCycleStack* cs,
    uint32_t new_hash_size)
{
    uint32_t *new_table, h, mask;
    int i;

    new_table = js_malloc(ctx, sizeof(new_table[0]) * new_hash_size);
    if (!new_table)
        return -1;
    js_free(ctx, cs->hash_table);
    cs->hash_table = new_table;
    cs->hash_size = new_hash_size;
    mask = new_hash_size - 1;
    for (i = 0; i < (int)new_hash_size; i++)
        cs->hash_table[i] = -1;
    for (i = 0; i < cs->count; i++) {
        h = json_ptr_hash(cs->entries[i].obj) & mask;
        cs->entries[i].hash_next = cs->hash_table[h];
        cs->hash_table[h] = i;
    }
    return 0;
}

static no_inline int json_cycle_stack_grow(JSContext* ctx, JSONCycleStack* cs)
{
    int new_size = cs->size * 2;
    JSONStackEntry* ne;
    if (cs->entries == cs->inline_entries) {
        ne = js_malloc(ctx, sizeof(ne[0]) * (size_t)new_size);
        if (!ne)
            return -1;
        memcpy(ne, cs->inline_entries, sizeof(ne[0]) * (size_t)cs->count);
        cs->entries = ne;
        cs->size = new_size;
        return 0;
    }
    return js_resize_array(ctx, (void**)&cs->entries, sizeof(cs->entries[0]),
        &cs->size, cs->count + 1);
}

static int json_cycle_stack_push(JSContext* ctx, JSONCycleStack* cs, JSObject* p)
{
    int idx;
    uint32_t h;

    if (unlikely(cs->count >= cs->size)) {
        if (json_cycle_stack_grow(ctx, cs))
            return -1;
    }
    if (unlikely(cs->count >= 8 && (uint32_t)(cs->count + 1) > cs->hash_size)) {
        int hash_bits = 32 - clz32(cs->count);
        if (json_cycle_stack_rehash(ctx, cs, 1u << hash_bits))
            return -1;
    }
    idx = cs->count;
    cs->entries[idx].obj = p;
    if (unlikely(cs->hash_size != 0)) {
        h = json_ptr_hash(p) & (cs->hash_size - 1);
        cs->entries[idx].hash_next = cs->hash_table[h];
        cs->hash_table[h] = idx;
    }
    cs->count++;
    return 0;
}

static void json_cycle_stack_pop(JSONCycleStack* cs)
{
    uint32_t h;

    cs->count--;
    if (cs->hash_size != 0) {
        h = json_ptr_hash(cs->entries[cs->count].obj) & (cs->hash_size - 1);
        cs->hash_table[h] = cs->entries[cs->count].hash_next;
    }
}

static BOOL json_cycle_stack_has(const JSONCycleStack* cs, JSObject* p)
{
    uint32_t i;
    int k;

    if (cs->hash_size == 0) {
        for (k = 0; k < cs->count; k++) {
            if (cs->entries[k].obj == p)
                return TRUE;
        }
    } else {
        i = cs->hash_table[json_ptr_hash(p) & (cs->hash_size - 1)];
        while (i != -1) {
            if (cs->entries[i].obj == p)
                return TRUE;
            i = cs->entries[i].hash_next;
        }
    }
    return FALSE;
}

static void json_atom_set_init(JSONAtomSet* s)
{
    s->atoms = NULL;
    s->size = 0;
    s->count = 0;
}

static void json_atom_set_free(JSContext* ctx, JSONAtomSet* s)
{
    uint32_t i;
    if (s->atoms) {
        for (i = 0; i < s->size; i++) {
            if (s->atoms[i] != JS_ATOM_NULL)
                JS_FreeAtom(ctx, s->atoms[i]);
        }
        js_free(ctx, s->atoms);
        s->atoms = NULL;
    }
    s->size = 0;
    s->count = 0;
}

static uint32_t json_atom_hash(JSAtom atom)
{
    uint32_t h = atom;
    h = (h ^ (h >> 16)) * 0x45d9f3bu;
    h = (h ^ (h >> 16)) * 0x45d9f3bu;
    return h ^ (h >> 16);
}

static int json_atom_set_grow(JSContext* ctx, JSONAtomSet* s, uint32_t new_size)
{
    JSAtom* new_atoms;
    uint32_t i, j, mask = new_size - 1;

    new_atoms = js_malloc(ctx, sizeof(new_atoms[0]) * new_size);
    if (!new_atoms)
        return -1;
    for (i = 0; i < new_size; i++)
        new_atoms[i] = JS_ATOM_NULL;
    for (i = 0; i < s->size; i++) {
        JSAtom a = s->atoms[i];
        if (a != JS_ATOM_NULL) {
            j = json_atom_hash(a) & mask;
            while (new_atoms[j] != JS_ATOM_NULL)
                j = (j + 1) & mask;
            new_atoms[j] = a;
        }
    }
    js_free(ctx, s->atoms);
    s->atoms = new_atoms;
    s->size = new_size;
    return 0;
}

static int json_atom_set_add(JSContext* ctx, JSONAtomSet* s, JSAtom atom)
{
    uint32_t j, mask;

    if ((s->count + 1) * 2 > s->size) {
        if (json_atom_set_grow(ctx, s, s->size ? s->size * 2 : 8))
            return -1;
    }
    mask = s->size - 1;
    j = json_atom_hash(atom) & mask;
    while (s->atoms[j] != JS_ATOM_NULL) {
        if (s->atoms[j] == atom)
            return 0;
        j = (j + 1) & mask;
    }
    s->atoms[j] = atom;
    s->count++;
    return 1;
}

const char json_hex_digits[17] = "0123456789abcdef";

const uint8_t json_esc_bm[32] = {
    0xff,
    0xff,
    0xff,
    0xff,
    0x04,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x10,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
    0x00,
};

static int JS_ToQuotedString(JSContext* ctx, StringBuffer* b, JSValueConst val1)
{
    JSValue val;
    JSString* p;
    int i;
    uint32_t c;
    char buf[16];

    val = JS_ToStringCheckObject(ctx, val1);
    if (JS_IsException(val))
        return -1;
    p = JS_VALUE_GET_STRING(val);

    if (string_buffer_putc8(b, '\"'))
        goto fail;

    if (!p->is_wide_char) {
        const uint8_t* s8 = js_str_data8(p);
        int len = p->len, j;
        i = 0;
        while (i < len) {
            j = i + json_clean_run8(s8 + i, len - i);
            if (j > i) {
                if (string_buffer_write8(b, s8 + i, j - i))
                    goto fail;
                i = j;
            }
            if (i >= len)
                break;
            if (json_put_escape8(b, s8[i]))
                goto fail;
            i++;
        }
        if (string_buffer_putc8(b, '\"'))
            goto fail;
        JS_FreeValue(ctx, val);
        return 0;
    }

    for (i = 0; i < p->len;) {
        {
            uint32_t j = i;
            while (j < p->len) {
                uint32_t u = js_str_data16(p)[j];
                if (u < 32 || u == '"' || u == '\\' || (u >= 0xD800 && u <= 0xDFFF))
                    break;
                j++;
            }
            if (j > i) {
                if (string_buffer_write16(b, js_str_data16(p) + i, j - i))
                    goto fail;
                i = j;
                if (i >= p->len)
                    break;
            }
        }
        c = string_getc(p, &i);
        switch (c) {
        case '\t':
            c = 't';
            goto quote;
        case '\r':
            c = 'r';
            goto quote;
        case '\n':
            c = 'n';
            goto quote;
        case '\b':
            c = 'b';
            goto quote;
        case '\f':
            c = 'f';
            goto quote;
        case '\"':
        case '\\':
        quote:
            if (string_buffer_putc8(b, '\\'))
                goto fail;
            if (string_buffer_putc8(b, c))
                goto fail;
            break;
        default:
            if (c < 32 || is_surrogate(c)) {
                buf[0] = '\\';
                buf[1] = 'u';
                buf[2] = json_hex_digits[(c >> 12) & 0xf];
                buf[3] = json_hex_digits[(c >> 8) & 0xf];
                buf[4] = json_hex_digits[(c >> 4) & 0xf];
                buf[5] = json_hex_digits[c & 0xf];
                if (string_buffer_write8(b, (const uint8_t*)buf, 6))
                    goto fail;
            } else {
                if (string_buffer_putc(b, c))
                    goto fail;
            }
            break;
        }
    }
    if (string_buffer_putc8(b, '\"'))
        goto fail;
    JS_FreeValue(ctx, val);
    return 0;
fail:
    JS_FreeValue(ctx, val);
    return -1;
}

static int JS_ToQuotedStringFree(JSContext* ctx, StringBuffer* b, JSValue val)
{
    int ret = JS_ToQuotedString(ctx, b, val);
    JS_FreeValue(ctx, val);
    return ret;
}

static JSValue json_key_value(JSContext* ctx, JSAtom katom, int64_t kidx)
{
    if (katom != JS_ATOM_NULL)
        return JS_AtomToValue(ctx, katom);
    return JS_ToStringFree(ctx, JS_NewInt64(ctx, kidx));
}

static JSValue js_json_check(JSContext* ctx, JSONStringifyContext* jsc,
    JSValueConst holder, JSValue val, JSValueConst key0, JSAtom katom, int64_t kidx)
{
    JSValue v, key = JS_UNDEFINED;
    JSValueConst args[2];

    if (JS_IsObject(val) || JS_IsBigInt(ctx, val)) {
        JSValue f = JS_GetProperty(ctx, val, JS_ATOM_toJSON);
        if (JS_IsException(f))
            goto exception;
        if (JS_IsFunction(ctx, f)) {
            if (JS_IsUndefined(key0)) {
                key = json_key_value(ctx, katom, kidx);
                if (JS_IsException(key)) {
                    JS_FreeValue(ctx, f);
                    goto exception;
                }
                key0 = key;
            }
            v = JS_CallFree(ctx, f, val, 1, &key0);
            JS_FreeValue(ctx, val);
            val = v;
            if (JS_IsException(val))
                goto exception;
        } else {
            JS_FreeValue(ctx, f);
        }
    }

    if (!JS_IsUndefined(jsc->replacer_func)) {
        if (JS_IsUndefined(key0)) {
            key = json_key_value(ctx, katom, kidx);
            if (JS_IsException(key))
                goto exception;
            key0 = key;
        }
        args[0] = key0;
        args[1] = val;
        v = JS_Call(ctx, jsc->replacer_func, holder, 2, args);
        JS_FreeValue(ctx, val);
        val = v;
        if (JS_IsException(val))
            goto exception;
    }
    JS_FreeValue(ctx, key);

    switch (JS_VALUE_GET_NORM_TAG(val)) {
    case JS_TAG_OBJECT:
        if (JS_IsFunction(ctx, val))
            break;
        [[fallthrough]];
    case JS_TAG_STRING:
    case JS_TAG_STRING_ROPE:
    case JS_TAG_INT:
    case JS_TAG_FLOAT64:
    case JS_TAG_BOOL:
    case JS_TAG_NULL:
    case JS_TAG_SHORT_BIG_INT:
    case JS_TAG_BIG_INT:
    case JS_TAG_EXCEPTION:
        return val;
    default:
        break;
    }
    JS_FreeValue(ctx, val);
    return JS_UNDEFINED;

exception:
    JS_FreeValue(ctx, key);
    JS_FreeValue(ctx, val);
    return JS_EXCEPTION;
}

static int json_put_nl_indent(JSONStringifyContext* jsc, int depth)
{
    if (jsc->gap_len > 0 && depth <= JSON_GAP_DEPTH)
        return string_buffer_write8(jsc->b, jsc->nl_gap, 1 + (size_t)jsc->gap_len * depth);
    if (string_buffer_putc8(jsc->b, '\n'))
        return -1;
    while (depth-- > 0) {
        if (string_buffer_concat_value(jsc->b, jsc->gap))
            return -1;
    }
    return 0;
}

static force_inline int json_sb_putc8(StringBuffer* s, uint8_t c)
{
    if (likely(!s->is_wide_char && s->len < s->size)) {
        s->str->u.str8[s->len++] = c;
        return 0;
    }
    return string_buffer_putc8(s, c);
}

static force_inline int json_sb_write8(StringBuffer* s, const uint8_t* p, int len)
{
    if (likely(!s->is_wide_char && len <= s->size - s->len)) {
        memcpy(s->str->u.str8 + s->len, p, (size_t)len);
        s->len += len;
        return 0;
    }
    return string_buffer_write8(s, p, len);
}

static no_inline int json_put_key_slow(JSContext* ctx, JSONStringifyContext* jsc, JSAtom atom)
{
    JSValue key = JS_AtomToValue(ctx, atom);
    if (JS_IsException(key))
        return -1;
    if (JS_ToQuotedStringFree(ctx, jsc->b, key))
        return -1;
    return json_sb_putc8(jsc->b, ':');
}

static int json_put_key(JSContext* ctx, JSONStringifyContext* jsc, JSAtom atom)
{
    if (likely(!__JS_AtomIsTaggedInt(atom))) {
        JSAtomStruct* ap = ctx->rt->atom_array[atom];
        if (likely(!ap->is_wide_char)) {
            const uint8_t* src = js_str_data8(ap);
            uint32_t i, len = ap->len;
            BOOL clean = TRUE;
            for (i = 0; i < len; i++) {
                uint8_t c = src[i];
                if (unlikely(c < 0x20 || c == '"' || c == '\\')) {
                    clean = FALSE;
                    break;
                }
            }
            if (likely(clean)) {
                StringBuffer* b = jsc->b;
                if (likely(!b->is_wide_char && (int)len + 3 <= b->size - b->len)) {
                    uint8_t* dst = b->str->u.str8 + b->len;
                    dst[0] = '"';
                    if (len)
                        memcpy(dst + 1, src, len);
                    dst[len + 1] = '"';
                    dst[len + 2] = ':';
                    b->len += (int)len + 3;
                    return 0;
                }
                if (json_sb_putc8(b, '"') || json_sb_write8(b, src, (int)len)
                    || json_sb_write8(b, (const uint8_t*)"\":", 2))
                    return -1;
                return 0;
            }
        }
    }
    return json_put_key_slow(ctx, jsc, atom);
}

static force_inline int json_emit_prim_borrowed(JSContext* ctx, JSONStringifyContext* jsc, JSValueConst val)
{
    switch (JS_VALUE_GET_NORM_TAG(val)) {
    case JS_TAG_INT: {
        char nbuf[16];
        size_t nlen = i32toa(nbuf, JS_VALUE_GET_INT(val));
        return json_sb_write8(jsc->b, (const uint8_t*)nbuf, (int)nlen);
    }
    case JS_TAG_STRING:
    case JS_TAG_STRING_ROPE:
        return JS_ToQuotedString(ctx, jsc->b, val);
    case JS_TAG_FLOAT64: {
        double dnum = JS_VALUE_GET_FLOAT64(val);
        JSONDtoaScratch ds JS_SCRATCH;
        int dlen;
        if (!isfinite(dnum))
            return json_sb_write8(jsc->b, (const uint8_t*)"null", 4);
        dlen = js_dtoa(ds.buf, dnum, 10, 0, JS_DTOA_FORMAT_FREE, &ds.mem);
        return json_sb_write8(jsc->b, (const uint8_t*)ds.buf, dlen);
    }
    case JS_TAG_BOOL:
        return JS_VALUE_GET_BOOL(val)
            ? json_sb_write8(jsc->b, (const uint8_t*)"true", 4)
            : json_sb_write8(jsc->b, (const uint8_t*)"false", 5);
    case JS_TAG_NULL:
        return json_sb_write8(jsc->b, (const uint8_t*)"null", 4);
    default:
        return 1;
    }
}

static int js_json_to_str(JSContext* ctx, JSONStringifyContext* jsc,
    JSValueConst holder, JSValue val,
    int depth)
{
    JSValue tab, v, prop;
    JSObject* p;
    int64_t i, len;
    int cl, ret;
    BOOL has_content, has_gap;

    tab = JS_UNDEFINED;
    prop = JS_UNDEFINED;

    if (js_check_stack_overflow(ctx->rt, 0)) {
        JS_ThrowStackOverflow(ctx);
        goto exception;
    }

    if (JS_IsObject(val)) {
        p = JS_VALUE_GET_OBJ(val);
        cl = p->class_id;
        if (cl == JS_CLASS_STRING) {
            val = JS_ToStringFree(ctx, val);
            if (JS_IsException(val))
                goto exception;
            goto concat_primitive;
        } else if (cl == JS_CLASS_NUMBER) {
            val = JS_ToNumberFree(ctx, val);
            if (JS_IsException(val))
                goto exception;
            goto concat_primitive;
        } else if (cl == JS_CLASS_BOOLEAN || cl == JS_CLASS_BIG_INT) {
            set_value(ctx, &val, JS_DupValue(ctx, p->u.object_data));
            goto concat_primitive;
        } else if (cl == JS_CLASS_RAWJSON) {
            JSValue val1;
            val1 = JS_GetProperty(ctx, val, JS_ATOM_rawJSON);
            if (JS_IsException(val1))
                goto exception;
            JS_FreeValue(ctx, val);
            val = val1;
            goto concat_value;
        }
        if (json_cycle_stack_has(&jsc->stack, p)) {
            JS_ThrowTypeError(ctx, "circular reference");
            goto exception;
        }
        has_gap = !JS_IsEmptyString(jsc->gap);
        if (json_cycle_stack_push(ctx, &jsc->stack, p))
            goto exception;
        ret = JS_IsArray(ctx, val);
        if (ret < 0)
            goto exception;
        if (ret) {
            BOOL no_repl = JS_IsUndefined(jsc->replacer_func);
            if (likely(p->class_id == JS_CLASS_ARRAY && p->fast_array
                    && JS_VALUE_GET_TAG(p->prop[0].u.value) == JS_TAG_INT)) {
                len = JS_VALUE_GET_INT(p->prop[0].u.value);
            } else if (js_get_length64(ctx, &len, val)) {
                goto exception;
            }
            if (json_sb_putc8(jsc->b, '['))
                goto exception;
            for (i = 0; i < len; i++) {
                JSValue* arrp;
                uint32_t acount;
                if (dyn_poll_interrupts(ctx, i))
                    goto exception;
                if (i > 0 && json_sb_putc8(jsc->b, ','))
                    goto exception;
                if (has_gap && json_put_nl_indent(jsc, depth + 1))
                    goto exception;
                if (likely(js_get_fast_array(ctx, val, &arrp, &acount) && (uint64_t)i < acount)) {
                    JSValueConst ev = arrp[i];
                    if (likely(no_repl)) {
                        int pr = json_emit_prim_borrowed(ctx, jsc, ev);
                        if (pr <= 0) {
                            if (unlikely(pr < 0))
                                goto exception;
                            continue;
                        }
                        if (JS_IsUndefined(ev) || JS_IsSymbol(ev)) {
                            if (json_sb_write8(jsc->b, (const uint8_t*)"null", 4))
                                goto exception;
                            continue;
                        }
                    }
                    v = JS_DupValue(ctx, ev);
                } else {
                    v = JS_GetPropertyInt64(ctx, val, i);
                    if (JS_IsException(v))
                        goto exception;
                }
                v = js_json_check(ctx, jsc, val, v, JS_UNDEFINED, JS_ATOM_NULL, i);
                if (JS_IsException(v))
                    goto exception;
                if (JS_IsUndefined(v))
                    v = JS_NULL;
                if (js_json_to_str(ctx, jsc, val, v, depth + 1))
                    goto exception;
            }
            if (len > 0 && has_gap && json_put_nl_indent(jsc, depth))
                goto exception;
            if (json_sb_putc8(jsc->b, ']'))
                goto exception;
        } else {
            if (JS_IsUndefined(jsc->property_list) && p->class_id == JS_CLASS_OBJECT && !p->is_exotic) {
                if (likely(JS_IsUndefined(jsc->replacer_func) && !p->fast_array)) {
                    JSRuntime* rt = ctx->rt;
                    JSShape* sh0 = p->shape;
                    JSShapeProperty* prs0 = get_shape_prop(sh0);
                    uint32_t pi, n = (uint32_t)sh0->prop_count;
                    BOOL fast_ok = TRUE;
                    for (pi = 0; pi < n; pi++) {
                        JSAtom atom = prs0[pi].atom;
                        JSAtomStruct* ap;
                        if (atom == JS_ATOM_NULL)
                            continue;
                        if (unlikely(__JS_AtomIsTaggedInt(atom))) {
                            fast_ok = FALSE;
                            break;
                        }
                        ap = rt->atom_array[atom];
                        if (unlikely(ap->atom_type != JS_ATOM_TYPE_STRING))
                            continue;
                        if (unlikely(ap->is_wide_char || (ap->len > 0 && js_str_data8(ap)[0] >= '0' && js_str_data8(ap)[0] <= '9'))) {
                            fast_ok = FALSE;
                            break;
                        }
                        if ((prs0[pi].flags & JS_PROP_ENUMERABLE) && unlikely(prs0[pi].flags & JS_PROP_TMASK)) {
                            fast_ok = FALSE;
                            break;
                        }
                    }
                    if (likely(fast_ok)) {
                        uint64_t ver0 = sh0->version;
                        js_dup_shape(sh0);
                        if (json_sb_putc8(jsc->b, '{')) {
                            js_free_shape(rt, sh0);
                            goto exception;
                        }
                        has_content = FALSE;
                        for (pi = 0; pi < n; pi++) {
                            JSAtom atom = prs0[pi].atom;
                            JSAtomStruct* ap;
                            if (atom == JS_ATOM_NULL || !(prs0[pi].flags & JS_PROP_ENUMERABLE))
                                continue;
                            ap = rt->atom_array[atom];
                            if (unlikely(ap->atom_type != JS_ATOM_TYPE_STRING))
                                continue;
                            if (likely(p->shape == sh0 && sh0->version == ver0)) {
                                JSValueConst pv = p->prop[pi].u.value;
                                uint32_t ptag = (uint32_t)JS_VALUE_GET_NORM_TAG(pv);
                                if (ptag == JS_TAG_UNDEFINED || ptag == (uint32_t)JS_TAG_SYMBOL)
                                    continue;
                                if (ptag == JS_TAG_INT || ptag == JS_TAG_FLOAT64
                                    || ptag == (uint32_t)JS_TAG_STRING || ptag == (uint32_t)JS_TAG_STRING_ROPE
                                    || ptag == JS_TAG_BOOL || ptag == JS_TAG_NULL) {
                                    if (has_content && json_sb_putc8(jsc->b, ',')) {
                                        js_free_shape(rt, sh0);
                                        goto exception;
                                    }
                                    if (has_gap && json_put_nl_indent(jsc, depth + 1)) {
                                        js_free_shape(rt, sh0);
                                        goto exception;
                                    }
                                    if (json_put_key(ctx, jsc, atom)) {
                                        js_free_shape(rt, sh0);
                                        goto exception;
                                    }
                                    if (has_gap && json_sb_putc8(jsc->b, ' ')) {
                                        js_free_shape(rt, sh0);
                                        goto exception;
                                    }
                                    if (json_emit_prim_borrowed(ctx, jsc, pv) < 0) {
                                        js_free_shape(rt, sh0);
                                        goto exception;
                                    }
                                    has_content = TRUE;
                                    continue;
                                }
                                v = JS_GetProperty(ctx, val, atom);
                                if (JS_IsException(v)) {
                                    js_free_shape(rt, sh0);
                                    goto exception;
                                }
                            } else {
                                v = JS_GetProperty(ctx, val, atom);
                                if (JS_IsException(v)) {
                                    js_free_shape(rt, sh0);
                                    goto exception;
                                }
                            }
                            v = js_json_check(ctx, jsc, val, v, JS_UNDEFINED, atom, 0);
                            if (JS_IsException(v)) {
                                js_free_shape(rt, sh0);
                                goto exception;
                            }
                            if (!JS_IsUndefined(v)) {
                                if (has_content && json_sb_putc8(jsc->b, ',')) {
                                    JS_FreeValue(ctx, v);
                                    js_free_shape(rt, sh0);
                                    goto exception;
                                }
                                if (has_gap && json_put_nl_indent(jsc, depth + 1)) {
                                    JS_FreeValue(ctx, v);
                                    js_free_shape(rt, sh0);
                                    goto exception;
                                }
                                if (json_put_key(ctx, jsc, atom)) {
                                    JS_FreeValue(ctx, v);
                                    js_free_shape(rt, sh0);
                                    goto exception;
                                }
                                if (has_gap && json_sb_putc8(jsc->b, ' ')) {
                                    JS_FreeValue(ctx, v);
                                    js_free_shape(rt, sh0);
                                    goto exception;
                                }
                                if (js_json_to_str(ctx, jsc, val, v, depth + 1)) {
                                    js_free_shape(rt, sh0);
                                    goto exception;
                                }
                                has_content = TRUE;
                            }
                        }
                        js_free_shape(rt, sh0);
                        goto object_body_done;
                    }
                }
                JSPropertyEnum* ptab;
                uint32_t plen, pi;

                if (JS_GetOwnPropertyNames(ctx, &ptab, &plen, val,
                        JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY))
                    goto exception;
                json_sb_putc8(jsc->b, '{');
                has_content = FALSE;
                for (pi = 0; pi < plen; pi++) {
                    JS_FreeValue(ctx, prop);
                    prop = JS_UNDEFINED;
                    v = JS_GetProperty(ctx, val, ptab[pi].atom);
                    if (JS_IsException(v)) {
                        JS_FreePropertyEnum(ctx, ptab, plen);
                        goto exception;
                    }
                    v = js_json_check(ctx, jsc, val, v, JS_UNDEFINED, ptab[pi].atom, 0);
                    if (JS_IsException(v)) {
                        JS_FreePropertyEnum(ctx, ptab, plen);
                        goto exception;
                    }
                    if (!JS_IsUndefined(v)) {
                        if (has_content)
                            json_sb_putc8(jsc->b, ',');
                        if (has_gap && json_put_nl_indent(jsc, depth + 1)) {
                            JS_FreeValue(ctx, v);
                            JS_FreePropertyEnum(ctx, ptab, plen);
                            goto exception;
                        }
                        if (json_put_key(ctx, jsc, ptab[pi].atom)) {
                            JS_FreeValue(ctx, v);
                            JS_FreePropertyEnum(ctx, ptab, plen);
                            goto exception;
                        }
                        if (has_gap)
                            json_sb_putc8(jsc->b, ' ');
                        if (js_json_to_str(ctx, jsc, val, v, depth + 1)) {
                            JS_FreePropertyEnum(ctx, ptab, plen);
                            goto exception;
                        }
                        has_content = TRUE;
                    }
                }
                JS_FreePropertyEnum(ctx, ptab, plen);
                goto object_body_done;
            }
            if (!JS_IsUndefined(jsc->property_list))
                tab = JS_DupValue(ctx, jsc->property_list);
            else
                tab = js_object_keys(ctx, JS_UNDEFINED, 1, (JSValueConst*)&val, JS_ITERATOR_KIND_KEY);
            if (JS_IsException(tab))
                goto exception;
            if (js_get_length64(ctx, &len, tab))
                goto exception;
            json_sb_putc8(jsc->b, '{');
            has_content = FALSE;
            for (i = 0; i < len; i++) {
                JSValue* tarrp;
                uint32_t tacount;
                JS_FreeValue(ctx, prop);
                if (likely(js_get_fast_array(ctx, tab, &tarrp, &tacount) && (uint64_t)i < tacount)) {
                    prop = JS_DupValue(ctx, tarrp[i]);
                } else {
                    prop = JS_GetPropertyInt64(ctx, tab, i);
                    if (JS_IsException(prop))
                        goto exception;
                }
                v = JS_GetPropertyValue(ctx, val, JS_DupValue(ctx, prop));
                if (JS_IsException(v))
                    goto exception;
                v = js_json_check(ctx, jsc, val, v, prop, JS_ATOM_NULL, 0);
                if (JS_IsException(v))
                    goto exception;
                if (!JS_IsUndefined(v)) {
                    if (has_content)
                        json_sb_putc8(jsc->b, ',');
                    if (has_gap && json_put_nl_indent(jsc, depth + 1)) {
                        JS_FreeValue(ctx, v);
                        goto exception;
                    }
                    if (JS_ToQuotedString(ctx, jsc->b, prop)) {
                        JS_FreeValue(ctx, v);
                        goto exception;
                    }
                    json_sb_putc8(jsc->b, ':');
                    if (has_gap)
                        json_sb_putc8(jsc->b, ' ');
                    if (js_json_to_str(ctx, jsc, val, v, depth + 1))
                        goto exception;
                    has_content = TRUE;
                }
            }
        object_body_done:
            if (has_content && has_gap && json_put_nl_indent(jsc, depth))
                goto exception;
            if (json_sb_putc8(jsc->b, '}'))
                goto exception;
        }
        json_cycle_stack_pop(&jsc->stack);
        JS_FreeValue(ctx, val);
        JS_FreeValue(ctx, tab);
        JS_FreeValue(ctx, prop);
        return 0;
    }
concat_primitive:
    switch (JS_VALUE_GET_NORM_TAG(val)) {
    case JS_TAG_STRING:
    case JS_TAG_STRING_ROPE:
        return JS_ToQuotedStringFree(ctx, jsc->b, val);
    case JS_TAG_FLOAT64: {
        double dnum = JS_VALUE_GET_FLOAT64(val);
        JSONDtoaScratch ds JS_SCRATCH;
        int dlen;
        if (!isfinite(dnum))
            return json_sb_write8(jsc->b, (const uint8_t*)"null", 4);
        dlen = js_dtoa(ds.buf, dnum, 10, 0, JS_DTOA_FORMAT_FREE, &ds.mem);
        return json_sb_write8(jsc->b, (const uint8_t*)ds.buf, dlen);
    }
    case JS_TAG_INT: {
        char nbuf[16];
        size_t nlen = i32toa(nbuf, JS_VALUE_GET_INT(val));
        return json_sb_write8(jsc->b, (const uint8_t*)nbuf, (int)nlen);
    }
    case JS_TAG_BOOL:
        return JS_VALUE_GET_BOOL(val)
            ? json_sb_write8(jsc->b, (const uint8_t*)"true", 4)
            : json_sb_write8(jsc->b, (const uint8_t*)"false", 5);
    case JS_TAG_NULL:
        return json_sb_write8(jsc->b, (const uint8_t*)"null", 4);
    concat_value:
        return string_buffer_concat_value_free(jsc->b, val);
    case JS_TAG_SHORT_BIG_INT:
    case JS_TAG_BIG_INT:
        JS_ThrowTypeError(ctx, "Do not know how to serialize a BigInt");
        goto exception;
    default:
        JS_FreeValue(ctx, val);
        return 0;
    }

exception:
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, tab);
    JS_FreeValue(ctx, prop);
    return -1;
}

JSValue JS_JSONStringify(JSContext* ctx, JSValueConst obj,
    JSValueConst replacer, JSValueConst space0)
{
    StringBuffer b_s;
    JSONStringifyContext jsc_s JS_SCRATCH;
    JSONStringifyContext* jsc = &jsc_s;
    JSONAtomSet key_set;
    JSValue val, v, space, ret, wrapper;
    int res;
    int64_t i, j, n;

    jsc->replacer_func = JS_UNDEFINED;
    json_cycle_stack_init(&jsc->stack);
    jsc->property_list = JS_UNDEFINED;
    jsc->gap = JS_UNDEFINED;
    jsc->b = &b_s;
    jsc->gap_len = 0;
    jsc->empty = JS_AtomToString(ctx, JS_ATOM_empty_string);
    json_atom_set_init(&key_set);
    ret = JS_UNDEFINED;
    wrapper = JS_UNDEFINED;

    if (string_buffer_init(ctx, jsc->b, 128))
        goto exception;
    if (!JS_IsUndefined(replacer)) {
        if (JS_IsFunction(ctx, replacer)) {
            jsc->replacer_func = replacer;
        } else {
            res = JS_IsArray(ctx, replacer);
            if (res < 0)
                goto exception;
            if (res) {
                jsc->property_list = JS_NewArray(ctx);
                if (JS_IsException(jsc->property_list))
                    goto exception;
                if (js_get_length64(ctx, &n, replacer))
                    goto exception;
                for (i = j = 0; i < n; i++) {
                    JSAtom key_atom;
                    int added;
                    if (dyn_poll_interrupts(ctx, i))
                        goto exception;
                    v = JS_GetPropertyInt64(ctx, replacer, i);
                    if (JS_IsException(v))
                        goto exception;
                    if (JS_IsObject(v)) {
                        JSObject* p = JS_VALUE_GET_OBJ(v);
                        if (p->class_id == JS_CLASS_STRING || p->class_id == JS_CLASS_NUMBER) {
                            v = JS_ToStringFree(ctx, v);
                            if (JS_IsException(v))
                                goto exception;
                        } else {
                            JS_FreeValue(ctx, v);
                            continue;
                        }
                    } else if (JS_IsNumber(v)) {
                        v = JS_ToStringFree(ctx, v);
                        if (JS_IsException(v))
                            goto exception;
                    } else if (!JS_IsString(v)) {
                        JS_FreeValue(ctx, v);
                        continue;
                    }
                    key_atom = JS_ValueToAtom(ctx, v);
                    if (key_atom == JS_ATOM_NULL) {
                        JS_FreeValue(ctx, v);
                        goto exception;
                    }
                    added = json_atom_set_add(ctx, &key_set, key_atom);
                    if (added < 0) {
                        JS_FreeAtom(ctx, key_atom);
                        JS_FreeValue(ctx, v);
                        goto exception;
                    }
                    if (added) {
                        JS_SetPropertyInt64(ctx, jsc->property_list, j++, v);
                    } else {
                        JS_FreeAtom(ctx, key_atom);
                        JS_FreeValue(ctx, v);
                    }
                }
            }
        }
    }
    if (JS_IsUndefined(space0)) {
        jsc->gap = JS_DupValue(ctx, jsc->empty);
    } else {
        space = JS_DupValue(ctx, space0);
        if (JS_IsObject(space)) {
            JSObject* p = JS_VALUE_GET_OBJ(space);
            if (p->class_id == JS_CLASS_NUMBER) {
                space = JS_ToNumberFree(ctx, space);
            } else if (p->class_id == JS_CLASS_STRING) {
                space = JS_ToStringFree(ctx, space);
            }
            if (JS_IsException(space)) {
                JS_FreeValue(ctx, space);
                goto exception;
            }
        }
        if (JS_IsNumber(space)) {
            int nsp;
            if (JS_ToInt32Clamp(ctx, &nsp, space, 0, 10, 0))
                goto exception;
            jsc->gap = js_new_string8_len(ctx, "          ", nsp);
        } else if (JS_IsString(space)) {
            JSString* p = JS_VALUE_GET_STRING(space);
            jsc->gap = js_sub_string(ctx, p, 0, min_int(p->len, 10));
        } else {
            jsc->gap = JS_DupValue(ctx, jsc->empty);
        }
        JS_FreeValue(ctx, space);
        if (JS_IsException(jsc->gap))
            goto exception;
        {
            JSString* gp = JS_VALUE_GET_STRING(jsc->gap);
            if (!gp->is_wide_char && gp->len > 0) {
                int d;
                jsc->gap_len = gp->len;
                jsc->nl_gap[0] = '\n';
                for (d = 0; d < JSON_GAP_DEPTH; d++)
                    memcpy(jsc->nl_gap + 1 + d * gp->len, gp->u.str8, gp->len);
            }
        }
    }
    if (!JS_IsUndefined(jsc->replacer_func)) {
        wrapper = JS_NewObject(ctx);
        if (JS_IsException(wrapper))
            goto exception;
        if (JS_DefinePropertyValue(ctx, wrapper, JS_ATOM_empty_string,
                JS_DupValue(ctx, obj), JS_PROP_C_W_E)
            < 0)
            goto exception;
    }
    val = JS_DupValue(ctx, obj);

    val = js_json_check(ctx, jsc, wrapper, val, jsc->empty, JS_ATOM_NULL, 0);
    if (JS_IsException(val))
        goto exception;
    if (JS_IsUndefined(val)) {
        ret = JS_UNDEFINED;
        goto done1;
    }
    if (js_json_to_str(ctx, jsc, wrapper, val, 0))
        goto exception;

    ret = string_buffer_end(jsc->b);
    goto done;

exception:
    ret = JS_EXCEPTION;
done1:
    string_buffer_free(jsc->b);
done:
    JS_FreeValue(ctx, wrapper);
    JS_FreeValue(ctx, jsc->empty);
    JS_FreeValue(ctx, jsc->gap);
    JS_FreeValue(ctx, jsc->property_list);
    json_cycle_stack_free(ctx, &jsc->stack);
    json_atom_set_free(ctx, &key_set);
    return ret;
}

static JSValue js_json_stringify(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_JSONStringify(ctx, argv[0], argv[1], argv[2]);
}

static const JSCFunctionListEntry js_json_funcs[] = {
    JS_CFUNC_DEF("isRawJSON", 1, js_json_isRawJSON),
    JS_CFUNC_DEF("parse", 2, js_json_parse),
    JS_CFUNC_DEF("rawJSON", 1, js_json_rawJSON),
    JS_CFUNC_DEF("stringify", 3, js_json_stringify),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "JSON", JS_PROP_CONFIGURABLE),
};

static const JSCFunctionListEntry js_json_obj[] = {
    JS_OBJECT_DEF("JSON", js_json_funcs, countof(js_json_funcs), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE),
};

int JS_AddIntrinsicJSON(JSContext* ctx)
{
    return JS_SetPropertyFunctionList(ctx, ctx->global_obj, js_json_obj, countof(js_json_obj));
}
