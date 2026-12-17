#include "imap-internal.h"
#include <strings.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAP)
#include <stdio.h>

#define ND(r, i) (&(r)->nodes[i])
#define DEAD(s) ((s)->st == ST_DEAD)

static int put(JSContext* ctx, JSValueConst o, const char* k, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_SetPropertyStr(ctx, o, k, v) < 0 ? -1 : 0;
}

static int push(JSContext* ctx, JSValueConst a, uint32_t i, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_SetPropertyUint32(ctx, a, i, v) < 0 ? -1 : 0;
}

static JSValue fail_obj(JSContext* ctx, JSValue o)
{
    JS_FreeValue(ctx, o);
    if (!JS_HasException(ctx))
        JS_ThrowOutOfMemory(ctx);
    return JS_EXCEPTION;
}

static JSValue text_js(JSContext* ctx, const imapk_resp_t* r)
{
    return JS_NewStringLen(ctx, (const char*)r->base + r->text, r->textn);
}

JSValue imap_error(JSContext* ctx, const char* code, const char* msg, const imapk_resp_t* r)
{
    JSValue err = JS_NewError(ctx);
    if (JS_IsException(err))
        return err;
    JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, err, "code", JS_NewString(ctx, code), JS_PROP_C_W_E);
    if (r) {
        if (r->code != IMAPK_C_NONE && r->cnamen)
            JS_DefinePropertyValueStr(ctx, err, "responseCode", JS_NewStringLen(ctx, (const char*)r->base + r->cname, r->cnamen), JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, err, "text", text_js(ctx, r), JS_PROP_C_W_E);
    }
    return err;
}

static JSValue join_at(JSContext* ctx, JSValueConst a, JSValueConst b);

static JSValue nstr(JSContext* ctx, const imapk_resp_t* r, uint32_t node)
{
    imapk_buf_t b;
    JSValue v;
    if (ND(r, node)->type == IMAPK_T_NIL)
        return JS_NULL;
    imapk_buf_init(&b, NULL);
    if (imapk_str(r, node, &b) != IMAPK_OK) {
        imapk_buf_free(&b);
        return JS_ThrowOutOfMemory(ctx);
    }
    v = JS_NewStringLen(ctx, b.p ? b.p : "", b.n);
    imapk_buf_free(&b);
    return v;
}

static JSValue lstr(JSContext* ctx, const imapk_resp_t* r, uint32_t node)
{
    JSValue v = nstr(ctx, r, node), lo;
    JSAtom a;
    if (!JS_IsString(v))
        return v;
    a = JS_NewAtom(ctx, "toLowerCase");
    lo = JS_Invoke(ctx, v, a, 0, NULL);
    JS_FreeAtom(ctx, a);
    JS_FreeValue(ctx, v);
    return lo;
}

static JSValue u8(JSContext* ctx, const uint8_t* p, size_t n)
{
    JSValue ab = JS_NewArrayBufferCopy(ctx, n ? p : (const uint8_t*)"", n), ta;
    if (JS_IsException(ab))
        return ab;
    {
        JSValue av[3] = { ab, JS_NewInt32(ctx, 0), JS_NewFloat64(ctx, (double)n) };
        ta = JS_NewTypedArray(ctx, 3, (JSValueConst*)av, JS_TYPED_ARRAY_UINT8);
    }
    JS_FreeValue(ctx, ab);
    return ta;
}

JSValue imap_u32_array(JSContext* ctx, const uint32_t* v, size_t n)
{
    JSValue ab = JS_NewArrayBufferCopy(ctx, n ? (const uint8_t*)v : (const uint8_t*)"", n * sizeof *v), ta;
    if (JS_IsException(ab))
        return ab;
    {
        JSValue av[3] = { ab, JS_NewInt32(ctx, 0), JS_NewFloat64(ctx, (double)n) };
        ta = JS_NewTypedArray(ctx, 3, (JSValueConst*)av, JS_TYPED_ARRAY_UINT32);
    }
    JS_FreeValue(ctx, ab);
    return ta;
}

int imap_u32_push(imap_cmd_t* c, uint32_t v)
{
    if (c->un == c->ucap) {
        size_t nc = c->ucap ? c->ucap * 2 : 16;
        uint32_t* q = (uint32_t*)realloc(c->u, nc * sizeof *q);
        if (!q)
            return -1;
        c->u = q;
        c->ucap = nc;
    }
    c->u[c->un++] = v;
    return 0;
}

static JSValue set_js(imap_t* s, const imapk_resp_t* r, uint32_t node)
{
    uint32_t* v;
    size_t n;
    int rc = imap_set_expand((const char*)r->base + ND(r, node)->off, ND(r, node)->len, &v, &n, s->eng.cfg.items_max);
    JSValue a;
    if (rc == -3)
        return JS_ThrowRangeError(s->ctx, "IMAP: a server set is larger than limits.items");
    if (rc < 0)
        return rc == -2 ? JS_ThrowOutOfMemory(s->ctx) : JS_ThrowSyntaxError(s->ctx, "IMAP: malformed server set");
    a = imap_u32_array(s->ctx, v, n);
    free(v);
    return a;
}

static JSValue big(JSContext* ctx, uint64_t v)
{
    return JS_NewBigUint64(ctx, v);
}

static JSValue num(JSContext* ctx, uint64_t v)
{
    return v <= 9007199254740991ull ? JS_NewFloat64(ctx, (double)v) : JS_NewBigUint64(ctx, v);
}

static JSValue flags_js(JSContext* ctx, const imapk_resp_t* r, uint32_t list)
{
    JSValue a = JS_NewArray(ctx);
    uint32_t i, k;
    if (JS_IsException(a))
        return a;
    if (ND(r, list)->type != IMAPK_T_LIST)
        return a;
    for (k = 0, i = list + 1; k < ND(r, list)->nkids; k++, i = ND(r, i)->end)
        if (push(ctx, a, k, nstr(ctx, r, i)))
            return fail_obj(ctx, a);
    return a;
}

static JSValue generic(JSContext* ctx, const imapk_resp_t* r, uint32_t node, int depth)
{
    const imapk_node_t* d = ND(r, node);
    if (d->type == IMAPK_T_NIL)
        return JS_NULL;
    if (d->type == IMAPK_T_NUM)
        return num(ctx, d->num);
    if (d->type == IMAPK_T_LIST) {
        JSValue a = JS_NewArray(ctx);
        uint32_t i, k;
        if (JS_IsException(a))
            return a;
        if (depth > 64)
            return a;
        for (k = 0, i = node + 1; k < d->nkids; k++, i = ND(r, i)->end)
            if (push(ctx, a, k, generic(ctx, r, i, depth + 1)))
                return fail_obj(ctx, a);
        return a;
    }
    if (d->type == IMAPK_T_LIT8) {
        return u8(ctx, r->base + d->off, d->len);
    }
    return nstr(ctx, r, node);
}

JSValue imap_mbox_js(imap_t* s, const imapk_resp_t* r, uint32_t node)
{
    imapk_buf_t raw, out;
    JSValue v;
    imapk_buf_init(&raw, NULL);
    imapk_buf_init(&out, NULL);
    if (imapk_str(r, node, &raw) != IMAPK_OK) {
        imapk_buf_free(&raw);
        return JS_ThrowOutOfMemory(s->ctx);
    }
    if (raw.n == 5 && !strncasecmp(raw.p, "INBOX", 5))
        v = JS_NewString(s->ctx, "INBOX");
    else if (imapk_mbox_decode(&out, raw.p ? raw.p : "", raw.n, s->enabled & EN_UTF8 ? IMAPK_F_UTF8 : 0) == IMAPK_OK)
        v = JS_NewStringLen(s->ctx, out.p ? out.p : "", out.n);
    else
        v = JS_NewStringLen(s->ctx, raw.p ? raw.p : "", raw.n);
    imapk_buf_free(&raw);
    imapk_buf_free(&out);
    return v;
}

static JSValue addrs_js(JSContext* ctx, const imapk_resp_t* r, uint32_t node)
{
    JSValue a = JS_NewArray(ctx);
    uint32_t i, k;
    if (JS_IsException(a) || ND(r, node)->type != IMAPK_T_LIST)
        return a;
    for (k = 0, i = node + 1; k < ND(r, node)->nkids; k++, i = ND(r, i)->end) {
        JSValue o = JS_NewObject(ctx), mb, host;
        uint32_t n0 = i + 1, n2 = imapk_kid(r, i, 2), n3 = imapk_kid(r, i, 3);
        if (JS_IsException(o))
            return fail_obj(ctx, a);
        mb = nstr(ctx, r, n2);
        host = nstr(ctx, r, n3);
        if (put(ctx, o, "name", nstr(ctx, r, n0)) || JS_IsException(mb) || JS_IsException(host)) {
            JS_FreeValue(ctx, mb);
            JS_FreeValue(ctx, host);
            JS_FreeValue(ctx, o);
            return fail_obj(ctx, a);
        }
        if (JS_IsString(mb) && JS_IsString(host)) {
            JSValue at = join_at(ctx, mb, host);
            if (put(ctx, o, "address", at)) {
                JS_FreeValue(ctx, mb);
                JS_FreeValue(ctx, host);
                JS_FreeValue(ctx, o);
                return fail_obj(ctx, a);
            }
        } else if (put(ctx, o, "address", JS_NULL)) {
            JS_FreeValue(ctx, mb);
            JS_FreeValue(ctx, host);
            JS_FreeValue(ctx, o);
            return fail_obj(ctx, a);
        }
        int bad = put(ctx, o, "mailbox", mb);
        bad |= put(ctx, o, "host", host);
        if (bad) {
            JS_FreeValue(ctx, o);
            return fail_obj(ctx, a);
        }
        if (push(ctx, a, k, o))
            return fail_obj(ctx, a);
    }
    return a;
}

static JSValue envelope_js(JSContext* ctx, const imapk_resp_t* r, uint32_t node)
{
    static const char* const names[] = { "date", "subject", "from", "sender", "replyTo", "to", "cc", "bcc", "inReplyTo", "messageId" };
    JSValue o = JS_NewObject(ctx);
    uint32_t i, k;
    if (JS_IsException(o))
        return o;
    for (k = 0, i = node + 1; k < 10; k++, i = ND(r, i)->end)
        if (put(ctx, o, names[k], k >= 2 && k <= 7 ? addrs_js(ctx, r, i) : nstr(ctx, r, i)))
            return fail_obj(ctx, o);
    return o;
}

static JSValue params_js(JSContext* ctx, const imapk_resp_t* r, uint32_t node)
{
    JSValue o = JS_NewObject(ctx);
    uint32_t i, k;
    if (JS_IsException(o) || ND(r, node)->type != IMAPK_T_LIST)
        return o;
    for (k = 0, i = node + 1; k + 1 < ND(r, node)->nkids; k += 2) {
        uint32_t v = ND(r, i)->end;
        JSValue key = lstr(ctx, r, i);
        JSAtom a;
        int bad;
        if (JS_IsException(key))
            return fail_obj(ctx, o);
        a = JS_ValueToAtom(ctx, key);
        JS_FreeValue(ctx, key);
        if (a == JS_ATOM_NULL)
            return fail_obj(ctx, o);
        {
            JSValue val = nstr(ctx, r, v);
            bad = JS_IsException(val) || JS_DefinePropertyValue(ctx, o, a, val, JS_PROP_C_W_E) < 0;
        }
        JS_FreeAtom(ctx, a);
        if (bad)
            return fail_obj(ctx, o);
        i = ND(r, v)->end;
    }
    return o;
}

static JSValue disp_js(JSContext* ctx, const imapk_resp_t* r, uint32_t node)
{
    JSValue o;
    if (ND(r, node)->type != IMAPK_T_LIST)
        return JS_NULL;
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (put(ctx, o, "type", lstr(ctx, r, node + 1)) || put(ctx, o, "params", params_js(ctx, r, ND(r, node + 1)->end)))
        return fail_obj(ctx, o);
    return o;
}

static JSValue lang_js(JSContext* ctx, const imapk_resp_t* r, uint32_t node)
{
    JSValue a;
    if (ND(r, node)->type == IMAPK_T_NIL)
        return JS_NULL;
    if (ND(r, node)->type == IMAPK_T_LIST)
        return flags_js(ctx, r, node);
    a = JS_NewArray(ctx);
    if (JS_IsException(a))
        return a;
    if (push(ctx, a, 0, nstr(ctx, r, node)))
        return fail_obj(ctx, a);
    return a;
}

static int ext_js(JSContext* ctx, JSValueConst o, const imapk_resp_t* r, uint32_t j, uint32_t end, int md5)
{
    if (md5) {
        if (j >= end)
            return 0;
        if (put(ctx, o, "md5", nstr(ctx, r, j)))
            return -1;
        j = ND(r, j)->end;
    }
    if (j >= end)
        return 0;
    if (put(ctx, o, "disposition", disp_js(ctx, r, j)))
        return -1;
    if ((j = ND(r, j)->end) >= end)
        return 0;
    if (put(ctx, o, "language", lang_js(ctx, r, j)))
        return -1;
    if ((j = ND(r, j)->end) >= end)
        return 0;
    return put(ctx, o, "location", nstr(ctx, r, j));
}

static JSValue body_js(JSContext* ctx, const imapk_resp_t* r, uint32_t node, const char* label, const char* prefix, int depth)
{
    JSValue o = JS_NewObject(ctx);
    uint32_t j = node + 1, end = ND(r, node)->end, k;
    char b[256];
    if (JS_IsException(o))
        return o;
    if (depth > 64 || put(ctx, o, "part", JS_NewString(ctx, label)))
        return fail_obj(ctx, o);
    if (ND(r, j)->type == IMAPK_T_LIST) {
        JSValue kids = JS_NewArray(ctx);
        uint32_t idx = 0;
        if (put(ctx, o, "childNodes", JS_DupValue(ctx, kids))) {
            JS_FreeValue(ctx, kids);
            return fail_obj(ctx, o);
        }
        while (j < end && ND(r, j)->type == IMAPK_T_LIST) {
            snprintf(b, sizeof b, "%s%s%u", prefix, *prefix ? "." : "", idx + 1);
            if (push(ctx, kids, idx, body_js(ctx, r, j, b, b, depth + 1))) {
                JS_FreeValue(ctx, kids);
                return fail_obj(ctx, o);
            }
            idx++;
            j = ND(r, j)->end;
        }
        JS_FreeValue(ctx, kids);
        if (put(ctx, o, "type", JS_NewString(ctx, "multipart")) || put(ctx, o, "subtype", j < end ? lstr(ctx, r, j) : JS_NewString(ctx, ""))
            || put(ctx, o, "id", JS_NULL) || put(ctx, o, "description", JS_NULL) || put(ctx, o, "encoding", JS_NewString(ctx, ""))
            || put(ctx, o, "size", JS_NewInt32(ctx, 0)))
            return fail_obj(ctx, o);
        if (j < end)
            j = ND(r, j)->end;
        if (put(ctx, o, "params", j < end ? params_js(ctx, r, j) : JS_NewObject(ctx)))
            return fail_obj(ctx, o);
        if (j < end && ext_js(ctx, o, r, ND(r, j)->end, end, 0))
            return fail_obj(ctx, o);
        return o;
    }
    {
        uint32_t kid[10] = { 0 };
        int n = 7, msg;
        for (k = 0; k < 10 && j < end; k++, j = ND(r, j)->end)
            kid[k] = j;
        if (put(ctx, o, "type", lstr(ctx, r, kid[0])) || put(ctx, o, "subtype", lstr(ctx, r, kid[1])) || put(ctx, o, "params", params_js(ctx, r, kid[2]))
            || put(ctx, o, "id", nstr(ctx, r, kid[3])) || put(ctx, o, "description", nstr(ctx, r, kid[4])) || put(ctx, o, "encoding", lstr(ctx, r, kid[5]))
            || put(ctx, o, "size", num(ctx, ND(r, kid[6])->num)))
            return fail_obj(ctx, o);
        msg = ND(r, node)->nkids >= 10 && ND(r, kid[7])->type == IMAPK_T_LIST && ND(r, kid[8])->type == IMAPK_T_LIST && ND(r, kid[9])->type == IMAPK_T_NUM;
        if (msg) {
            JSValue kids = JS_NewArray(ctx);
            int nm = ND(r, kid[8] + 1)->type == IMAPK_T_LIST;
            if (!nm)
                snprintf(b, sizeof b, "%s%s1", label, *label ? "." : "");
            else
                snprintf(b, sizeof b, "%s", label);
            if (push(ctx, kids, 0, body_js(ctx, r, kid[8], b, label, depth + 1))) {
                JS_FreeValue(ctx, kids);
                return fail_obj(ctx, o);
            }
            if (put(ctx, o, "childNodes", kids) || put(ctx, o, "envelope", envelope_js(ctx, r, kid[7]))
                || put(ctx, o, "lines", num(ctx, ND(r, kid[9])->num)))
                return fail_obj(ctx, o);
            n = 10;
        } else if (ND(r, node)->nkids >= 8 && ND(r, kid[7])->type == IMAPK_T_NUM && imapk_atom_char('a')) {
            JSValue t = lstr(ctx, r, kid[0]);
            const char* ts = JS_IsString(t) ? JS_ToCString(ctx, t) : NULL;
            int text = ts && !strcmp(ts, "text");
            if (ts)
                JS_FreeCString(ctx, ts);
            JS_FreeValue(ctx, t);
            if (text) {
                if (put(ctx, o, "lines", num(ctx, ND(r, kid[7])->num)))
                    return fail_obj(ctx, o);
                n = 8;
            }
        }
        for (j = node + 1, k = 0; k < (uint32_t)n && j < end; k++)
            j = ND(r, j)->end;
        if (j < end && ext_js(ctx, o, r, j, end, 1))
            return fail_obj(ctx, o);
    }
    return o;
}

static int sect_key(JSContext* ctx, const imapk_resp_t* r, uint32_t name, JSAtom* out)
{
    const imapk_node_t* d = ND(r, name);
    JSValue k;
    if (d->fl & IMAPK_N_ORIGIN) {
        char* b = (char*)malloc(d->slen + 24);
        int m;
        if (!b) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(b, r->base + d->soff, d->slen);
        m = snprintf(b + d->slen, 24, "<%llu>", (unsigned long long)d->num);
        k = JS_NewStringLen(ctx, b, d->slen + (size_t)m);
        free(b);
    } else
        k = JS_NewStringLen(ctx, (const char*)r->base + d->soff, d->slen);
    if (JS_IsException(k))
        return -1;
    *out = JS_ValueToAtom(ctx, k);
    JS_FreeValue(ctx, k);
    return *out == JS_ATOM_NULL ? -1 : 0;
}

static int sub_put(JSContext* ctx, JSValueConst o, const char* bag, JSAtom key, JSValue v)
{
    JSValue b = JS_GetPropertyStr(ctx, o, bag);
    int rc;
    if (JS_IsException(b) || JS_IsException(v)) {
        JS_FreeValue(ctx, b);
        JS_FreeValue(ctx, v);
        return -1;
    }
    if (JS_IsUndefined(b)) {
        b = JS_NewObject(ctx);
        if (JS_IsException(b) || JS_SetPropertyStr(ctx, o, bag, JS_DupValue(ctx, b)) < 0) {
            JS_FreeValue(ctx, b);
            JS_FreeValue(ctx, v);
            return -1;
        }
    }
    rc = JS_DefinePropertyValue(ctx, b, key, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
    JS_FreeValue(ctx, b);
    return rc;
}

static JSValue bytes_js(JSContext* ctx, const imapk_resp_t* r, uint32_t node)
{
    imapk_buf_t b;
    JSValue v;
    if (ND(r, node)->type == IMAPK_T_NIL)
        return JS_NULL;
    if (ND(r, node)->type == IMAPK_T_LIT || ND(r, node)->type == IMAPK_T_LIT8)
        return u8(ctx, r->base + ND(r, node)->off, ND(r, node)->len);
    imapk_buf_init(&b, NULL);
    if (imapk_str(r, node, &b) != IMAPK_OK) {
        imapk_buf_free(&b);
        return JS_ThrowOutOfMemory(ctx);
    }
    v = u8(ctx, (const uint8_t*)b.p, b.n);
    imapk_buf_free(&b);
    return v;
}

static JSValue message_js(imap_t* s, const imapk_resp_t* r)
{
    JSContext* ctx = s->ctx;
    JSValue o = JS_NewObject(ctx);
    imapk_att_t a;
    uint32_t it = 0;
    if (JS_IsException(o))
        return o;
    if (put(ctx, o, "seq", num(ctx, r->num)))
        return fail_obj(ctx, o);
    while (imapk_fetch_next(r, &it, &a) == 1) {
        int bad = 0;
        JSAtom key = JS_ATOM_NULL;
        switch (a.kind) {
        case IMAPK_A_FLAGS:
            bad = put(ctx, o, "flags", flags_js(ctx, r, a.value));
            break;
        case IMAPK_A_UID:
            bad = put(ctx, o, "uid", num(ctx, a.num));
            break;
        case IMAPK_A_INTERNALDATE:
            bad = put(ctx, o, "internalDate", JS_NewFloat64(ctx, (double)(int64_t)a.num * 1000.0));
            break;
        case IMAPK_A_RFC822_SIZE:
            bad = put(ctx, o, "size", num(ctx, a.num));
            break;
        case IMAPK_A_MODSEQ:
            bad = put(ctx, o, "modseq", big(ctx, a.num));
            break;
        case IMAPK_A_ENVELOPE:
            bad = put(ctx, o, "envelope", envelope_js(ctx, r, a.value));
            break;
        case IMAPK_A_BODY:
        case IMAPK_A_BODYSTRUCTURE:
            bad = put(ctx, o, "bodyStructure", body_js(ctx, r, a.value, "", "", 0));
            break;
        case IMAPK_A_BODY_SECTION:
        case IMAPK_A_BINARY:
            bad = sect_key(ctx, r, a.name, &key) || sub_put(ctx, o, "sections", key, bytes_js(ctx, r, a.value));
            break;
        case IMAPK_A_BINARY_SIZE:
            bad = sect_key(ctx, r, a.name, &key) || sub_put(ctx, o, "binarySize", key, num(ctx, a.num));
            break;
        case IMAPK_A_RFC822:
        case IMAPK_A_RFC822_HEADER:
        case IMAPK_A_RFC822_TEXT:
            key = JS_NewAtom(ctx, a.kind == IMAPK_A_RFC822 ? "" : a.kind == IMAPK_A_RFC822_HEADER ? "HEADER" : "TEXT");
            bad = key == JS_ATOM_NULL || sub_put(ctx, o, "sections", key, bytes_js(ctx, r, a.value));
            break;
        default: {
            JSValue k = JS_NewStringLen(ctx, (const char*)r->base + ND(r, a.name)->off, ND(r, a.name)->len);
            key = JS_IsException(k) ? JS_ATOM_NULL : JS_ValueToAtom(ctx, k);
            JS_FreeValue(ctx, k);
            bad = key == JS_ATOM_NULL || sub_put(ctx, o, "extra", key, generic(ctx, r, a.value, 0));
            break;
        }
        }
        if (key != JS_ATOM_NULL)
            JS_FreeAtom(ctx, key);
        if (bad)
            return fail_obj(ctx, o);
    }
    return o;
}

void imap_dl_take(imap_t* s, imap_cmd_t* c, const imapk_resp_t* r)
{
    imapk_att_t a;
    imapk_buf_t b;
    uint32_t it = 0, uid = 0, val = 0;
    int got = 0;
    size_t sn = c->name ? strlen(c->name) : 0, n;
    const uint8_t* p;
    const imapk_node_t* v;
    while (imapk_fetch_next(r, &it, &a) == 1) {
        if (a.kind == IMAPK_A_UID)
            uid = (uint32_t)a.num;
        else if (a.kind == IMAPK_A_BODY_SECTION || a.kind == IMAPK_A_BINARY) {
            const imapk_node_t* d = ND(r, a.name);
            if (got || JS_IsObject(c->res) || (a.kind == IMAPK_A_BINARY) != ((c->opt & 1u) != 0) || d->slen != sn
                || (sn && strncasecmp((const char*)r->base + d->soff, c->name, sn)) || ((d->fl & IMAPK_N_ORIGIN) && d->num != c->org)) {
                imap_kill(s, "IMAP_PROTOCOL", "IMAP: a download reply does not match the requested section or origin");
                return;
            }
            got = 1;
            val = a.value;
        }
    }
    if (!got) {
        imap_event(s, "fetch", "message", message_js(s, r), NULL, JS_UNDEFINED);
        return;
    }
    if (!uid) {
        imap_kill(s, "IMAP_PROTOCOL", "IMAP: a download reply without UID");
        return;
    }
    v = ND(r, val);
    imapk_buf_init(&b, NULL);
    if (v->type == IMAPK_T_NIL) {
        p = (const uint8_t*)"";
        n = 0;
    } else if (v->type == IMAPK_T_LIT || v->type == IMAPK_T_LIT8) {
        p = r->base + v->off;
        n = v->len;
    } else if (imapk_str(r, val, &b) != IMAPK_OK) {
        imapk_buf_free(&b);
        imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
        return;
    } else {
        p = (const uint8_t*)(b.p ? b.p : "");
        n = b.n;
    }
    if (n > c->chunk) {
        imapk_buf_free(&b);
        imap_kill(s, "IMAP_PROTOCOL", "IMAP: a download reply is longer than the requested count");
        return;
    }
    c->res = u8(s->ctx, p, n);
    imapk_buf_free(&b);
    if (JS_IsException(c->res)) {
        c->res = JS_UNDEFINED;
        dyn_exc_drop(s->ctx);
        imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
        return;
    }
    c->dl_uid = uid;
}

static const struct {
    const char* name;
    unsigned bit;
} cap_tab[] = { { "STARTTLS", CAP_STARTTLS }, { "LOGINDISABLED", CAP_LOGINDISABLED }, { "SASL-IR", CAP_SASLIR }, { "LITERAL+", CAP_LITPLUS },
    { "LITERAL-", CAP_LITMINUS }, { "MOVE", CAP_MOVE }, { "UIDPLUS", CAP_UIDPLUS }, { "ESEARCH", CAP_ESEARCH }, { "LIST-EXTENDED", CAP_LISTEXT },
    { "LIST-STATUS", CAP_LISTSTATUS }, { "SPECIAL-USE", CAP_SPECIALUSE }, { "CONDSTORE", CAP_CONDSTORE }, { "ENABLE", CAP_ENABLE }, { "ID", CAP_ID },
    { "NAMESPACE", CAP_NAMESPACE }, { "BINARY", CAP_BINARY }, { "UTF8=ACCEPT", CAP_UTF8 }, { "IMAP4REV2", CAP_REV2 }, { "IMAP4REV1", CAP_REV1 },
    { "UNSELECT", CAP_UNSELECT }, { "CREATE-SPECIAL-USE", CAP_CREATESU }, { "STATUS=SIZE", CAP_STATUSSIZE }, { "SEARCHRES", CAP_SEARCHRES },
    { "QRESYNC", CAP_QRESYNC }, { "IDLE", CAP_IDLE } };

static const struct {
    const char* name;
    unsigned bit;
} mech_tab[] = { { "PLAIN", MAILK_MECH_PLAIN }, { "XOAUTH2", MAILK_MECH_XOAUTH2 }, { "OAUTHBEARER", MAILK_MECH_OAUTHBEARER },
    { "SCRAM-SHA-1", MAILK_MECH_SCRAM_SHA1 }, { "SCRAM-SHA-256", MAILK_MECH_SCRAM_SHA256 }, { "SCRAM-SHA-512", MAILK_MECH_SCRAM_SHA512 } };

void imap_caps_clear(imap_t* s)
{
    uint32_t i;
    for (i = 0; i < s->ncaps; i++)
        free(s->caps[i]);
    free(s->caps);
    s->caps = NULL;
    s->ncaps = 0;
    s->capfl = s->authfl = 0;
    s->caps_known = 0;
}

void imap_caps_set(imap_t* s, const imapk_resp_t* r, uint32_t first, uint32_t n)
{
    uint32_t i, k, j;
    imap_caps_clear(s);
    s->caps = n ? (char**)calloc(n, sizeof(char*)) : NULL;
    if (n && !s->caps) {
        imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
        return;
    }
    for (k = 0, i = first; k < n; k++, i = ND(r, i)->end) {
        const imapk_node_t* d = ND(r, i);
        char* c = (char*)malloc(d->len + 1);
        if (!c) {
            imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
            return;
        }
        for (j = 0; j < d->len; j++) {
            char ch = (char)r->base[d->off + j];
            c[j] = ch >= 'a' && ch <= 'z' ? (char)(ch - 32) : ch;
        }
        c[d->len] = 0;
        s->caps[s->ncaps++] = c;
        for (j = 0; j < countof(cap_tab); j++)
            if (!strcmp(c, cap_tab[j].name))
                s->capfl |= cap_tab[j].bit;
        if (!strncmp(c, "AUTH=", 5))
            for (j = 0; j < countof(mech_tab); j++)
                if (!strcmp(c + 5, mech_tab[j].name))
                    s->authfl |= mech_tab[j].bit;
    }
    if (s->capfl & CAP_REV2)
        s->capfl |= CAP_NAMESPACE | CAP_UNSELECT | CAP_UIDPLUS | CAP_ESEARCH | CAP_SEARCHRES | CAP_ENABLE | CAP_SASLIR | CAP_LISTEXT | CAP_LISTSTATUS
            | CAP_MOVE | CAP_LITMINUS | CAP_BINARY | CAP_SPECIALUSE | CAP_STATUSSIZE | CAP_IDLE;
    if (s->capfl & CAP_QRESYNC)
        s->capfl |= CAP_CONDSTORE;
    s->caps_known = 1;
}

void imap_event(imap_t* s, const char* type, const char* k1, JSValue v1, const char* k2, JSValue v2)
{
    JSContext* ctx = s->ctx;
    JSValue o, r;
    int bad;
    if (JS_IsException(v1) || JS_IsException(v2)) {
        JS_FreeValue(ctx, v1);
        JS_FreeValue(ctx, v2);
        if (JS_HasException(ctx))
            dyn_exc_drop(ctx);
        imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory building an event");
        return;
    }
    if (!JS_IsFunction(ctx, s->onevent)) {
        JS_FreeValue(ctx, v1);
        JS_FreeValue(ctx, v2);
        return;
    }
    o = JS_NewObject(ctx);
    bad = JS_IsException(o) || put(ctx, o, "type", JS_NewString(ctx, type));
    if (!bad && k1) {
        bad = put(ctx, o, k1, v1);
        v1 = JS_UNDEFINED;
    }
    if (!bad && k2) {
        bad = put(ctx, o, k2, v2);
        v2 = JS_UNDEFINED;
    }
    if (bad) {
        JS_FreeValue(ctx, v1);
        JS_FreeValue(ctx, v2);
        JS_FreeValue(ctx, o);
        dyn_exc_drop(ctx);
        return;
    }
    {
        JSValue fn = JS_DupValue(ctx, s->onevent);
        JSValueConst a[1] = { o };
        r = JS_Call(ctx, fn, JS_UNDEFINED, 1, a);
        JS_FreeValue(ctx, fn);
    }
    if (JS_IsException(r)) {
        int unc = JS_HasUncatchableException(ctx);
        dyn_exc_drop(ctx);
        if (unc)
            imap_kill(s, "IMAP_CLOSED", "IMAP: interrupted in onEvent");
    }
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, o);
}

static imap_cmd_t* want(imap_t* s, unsigned w)
{
    imap_cmd_t* c;
    for (c = s->fh; c; c = c->next)
        if (c->sent && (c->want & w))
            return c;
    return NULL;
}

static JSValue sel_target(imap_t* s)
{
    imap_cmd_t* c = want(s, W_SELECT);
    if (c && JS_IsObject(c->acc))
        return c->acc;
    return s->selv;
}

static void set_num(imap_t* s, JSValueConst o, const char* k, JSValue v)
{
    if (JS_IsObject(o)) {
        if (JS_SetPropertyStr(s->ctx, o, k, v) < 0)
            dyn_exc_drop(s->ctx);
    } else
        JS_FreeValue(s->ctx, v);
}

static JSValue copyuid_js(imap_t* s, const imapk_resp_t* r)
{
    JSValue o = JS_NewObject(s->ctx);
    uint32_t a = r->cfirst, b = ND(r, a)->end, c = ND(r, b)->end;
    if (JS_IsException(o))
        return o;
    if (put(s->ctx, o, "uidValidity", num(s->ctx, ND(r, a)->num)) || put(s->ctx, o, "source", set_js(s, r, b)) || put(s->ctx, o, "dest", set_js(s, r, c)))
        return fail_obj(s->ctx, o);
    return o;
}

static int fetch_match(const imap_cmd_t* c, const imapk_resp_t* r)
{
    uint64_t x = r->num;
    if (c->kind != K_FETCH && c->kind != K_DOWNLOAD)
        return 0;
    if (c->fl & CF_UID) {
        imapk_att_t a;
        uint32_t it = 0;
        x = 0;
        while (imapk_fetch_next(r, &it, &a) == 1)
            if (a.kind == IMAPK_A_UID)
                x = a.num;
        if (!x)
            return 0;
    }
    return c->anyset || imapk_seqset_has(c->set, c->nset, (uint32_t)x, 0);
}

static JSValue esearch_js(imap_t* s, const imapk_resp_t* r)
{
    JSContext* ctx = s->ctx;
    JSValue o = JS_NewObject(ctx);
    uint32_t j = r->first, k = 0, n = r->nitems;
    int have_all = 0, have_count = 0;
    if (JS_IsException(o))
        return o;
    if (n && ND(r, j)->type == IMAPK_T_LIST) {
        j = ND(r, j)->end;
        k++;
    }
    if (k < n && ND(r, j)->type == IMAPK_T_ATOM && ND(r, j)->len == 3 && !strncasecmp((const char*)r->base + ND(r, j)->off, "UID", 3)) {
        j = ND(r, j)->end;
        k++;
    }
    for (; k + 1 < n; k += 2) {
        uint32_t v = ND(r, j)->end;
        const char* nm = (const char*)r->base + ND(r, j)->off;
        size_t nl = ND(r, j)->len;
        int bad = 0;
        if (nl == 3 && !strncasecmp(nm, "ALL", 3)) {
            bad = put(ctx, o, "all", set_js(s, r, v));
            have_all = 1;
        } else if (nl == 3 && !strncasecmp(nm, "MIN", 3))
            bad = put(ctx, o, "min", num(ctx, ND(r, v)->num));
        else if (nl == 3 && !strncasecmp(nm, "MAX", 3))
            bad = put(ctx, o, "max", num(ctx, ND(r, v)->num));
        else if (nl == 5 && !strncasecmp(nm, "COUNT", 5)) {
            bad = put(ctx, o, "count", num(ctx, ND(r, v)->num));
            have_count = 1;
        } else if (nl == 6 && !strncasecmp(nm, "MODSEQ", 6))
            bad = put(ctx, o, "modseq", big(ctx, ND(r, v)->num));
        if (bad)
            return fail_obj(ctx, o);
        j = ND(r, v)->end;
    }
    if (!have_all && put(ctx, o, "all", imap_u32_array(ctx, NULL, 0)))
        return fail_obj(ctx, o);
    if (!have_count) {
        JSValue a = JS_GetPropertyStr(ctx, o, "all"), l;
        if (JS_IsException(a))
            return fail_obj(ctx, o);
        l = JS_GetPropertyStr(ctx, a, "length");
        JS_FreeValue(ctx, a);
        if (JS_IsException(l))
            return fail_obj(ctx, o);
        if (put(ctx, o, "count", l))
            return fail_obj(ctx, o);
    }
    return o;
}

static int esearch_tag_is(const imapk_resp_t* r, const char* tag)
{
    uint32_t j = r->first, t;
    size_t n = strlen(tag);
    if (!r->nitems || ND(r, j)->type != IMAPK_T_LIST || ND(r, j)->nkids != 2)
        return -1;
    t = ND(r, j + 1)->end;
    return ND(r, t)->len == n && !memcmp(r->base + ND(r, t)->off, tag, n);
}

static void on_list(imap_t* s, imap_cmd_t* c, const imapk_resp_t* r)
{
    JSContext* ctx = s->ctx;
    uint32_t fl = r->first, dl = ND(r, fl)->end, mb = ND(r, dl)->end, i, k;
    JSValue o = JS_NewObject(ctx), flags, len;
    uint32_t idx = 0;
    static const char* const su[] = { "\\All", "\\Archive", "\\Drafts", "\\Flagged", "\\Junk", "\\Sent", "\\Trash" };
    int bad = JS_IsException(o);
    if (!bad)
        bad = put(ctx, o, "name", imap_mbox_js(s, r, mb)) || put(ctx, o, "delimiter", nstr(ctx, r, dl));
    flags = bad ? JS_UNDEFINED : flags_js(ctx, r, fl);
    if (!bad && JS_IsException(flags))
        bad = 1;
    if (!bad) {
        JSValue spu = JS_NULL;
        for (k = 0, i = fl + 1; k < ND(r, fl)->nkids && JS_IsNull(spu); k++, i = ND(r, i)->end) {
            size_t q;
            for (q = 0; q < countof(su); q++)
                if (ND(r, i)->len == strlen(su[q]) && !strncasecmp((const char*)r->base + ND(r, i)->off, su[q], ND(r, i)->len))
                    spu = JS_NewString(ctx, su[q]);
        }
        bad = put(ctx, o, "flags", JS_DupValue(ctx, flags));
        if (bad)
            JS_FreeValue(ctx, spu);
        else
            bad = put(ctx, o, "specialUse", spu);
    }
    JS_FreeValue(ctx, flags);
    if (!bad && r->nitems == 4) {
        uint32_t ex = ND(r, mb)->end;
        for (k = 0, i = ex + 1; k + 1 < ND(r, ex)->nkids && !bad; k += 2) {
            uint32_t v = ND(r, i)->end;
            const char* nm = (const char*)r->base + ND(r, i)->off;
            size_t nl = ND(r, i)->len;
            if (nl == 7 && !strncasecmp(nm, "OLDNAME", 7) && ND(r, v)->type == IMAPK_T_LIST && ND(r, v)->nkids == 1)
                bad = put(ctx, o, "oldName", imap_mbox_js(s, r, v + 1));
            else if (nl == 9 && !strncasecmp(nm, "CHILDINFO", 9))
                bad = put(ctx, o, "childInfo", ND(r, v)->type == IMAPK_T_LIST ? flags_js(ctx, r, v) : JS_NewArray(ctx));
            i = ND(r, v)->end;
        }
    }
    if (bad) {
        JS_FreeValue(ctx, o);
        imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
        return;
    }
    len = JS_GetPropertyStr(ctx, c->acc, "length");
    if (JS_ToUint32(ctx, &idx, len) < 0)
        idx = 0;
    JS_FreeValue(ctx, len);
    if (JS_SetPropertyUint32(ctx, c->acc, idx, o) < 0)
        dyn_exc_drop(ctx);
}

static JSValue status_js(imap_t* s, const imapk_resp_t* r, uint32_t list)
{
    static const struct {
        const char* wire;
        const char* key;
        int bigv;
    } st[] = { { "MESSAGES", "messages", 0 }, { "UNSEEN", "unseen", 0 }, { "UIDNEXT", "uidNext", 0 }, { "UIDVALIDITY", "uidValidity", 0 },
        { "DELETED", "deleted", 0 }, { "SIZE", "size", 1 }, { "HIGHESTMODSEQ", "highestModseq", 1 }, { "RECENT", "recent", 0 } };
    JSValue o = JS_NewObject(s->ctx);
    uint32_t i, k;
    size_t q;
    if (JS_IsException(o))
        return o;
    for (k = 0, i = list + 1; k + 1 < ND(r, list)->nkids; k += 2) {
        uint32_t v = ND(r, i)->end;
        for (q = 0; q < countof(st); q++)
            if (ND(r, i)->len == strlen(st[q].wire) && !strncasecmp((const char*)r->base + ND(r, i)->off, st[q].wire, ND(r, i)->len)
                && ND(r, v)->type == IMAPK_T_NUM && put(s->ctx, o, st[q].key, st[q].bigv ? big(s->ctx, ND(r, v)->num) : num(s->ctx, ND(r, v)->num)))
                return fail_obj(s->ctx, o);
        i = ND(r, v)->end;
    }
    return o;
}

static JSValue join_at(JSContext* ctx, JSValueConst a, JSValueConst b)
{
    size_t an, bn;
    const char *x, *y;
    char* t;
    JSValue v;
    x = JS_ToCStringLen(ctx, &an, a);
    if (!x)
        return JS_EXCEPTION;
    y = JS_ToCStringLen(ctx, &bn, b);
    if (!y) {
        JS_FreeCString(ctx, x);
        return JS_EXCEPTION;
    }
    t = (char*)malloc(an + bn + 1);
    if (!t) {
        JS_FreeCString(ctx, x);
        JS_FreeCString(ctx, y);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(t, x, an);
    t[an] = 64;
    memcpy(t + an + 1, y, bn);
    v = JS_NewStringLenWtf8(ctx, t, an + bn + 1);
    free(t);
    JS_FreeCString(ctx, x);
    JS_FreeCString(ctx, y);
    return v;
}

static int same_name(imap_t* s, JSValueConst a, JSValueConst b)
{
    int eq;
    if (!JS_IsString(a) || !JS_IsString(b))
        return 0;
    eq = JS_StrictEq(s->ctx, a, b);
    return eq;
}

static void on_status(imap_t* s, const imapk_resp_t* r)
{
    JSContext* ctx = s->ctx;
    imap_cmd_t* c = want(s, W_STATUS);
    JSValue nm, st;
    if (!c)
        return;
    nm = imap_mbox_js(s, r, r->first);
    st = status_js(s, r, ND(r, r->first)->end);
    if (JS_IsException(nm) || JS_IsException(st)) {
        JS_FreeValue(ctx, nm);
        JS_FreeValue(ctx, st);
        imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
        return;
    }
    if (c->kind == K_STATUS) {
        JS_FreeValue(ctx, c->acc);
        c->acc = st;
    } else if (c->kind == K_LIST) {
        uint32_t n = 0, i;
        JSValue len = JS_GetPropertyStr(ctx, c->acc, "length");
        if (JS_ToUint32(ctx, &n, len) < 0)
            n = 0;
        JS_FreeValue(ctx, len);
        for (i = n; i-- > 0;) {
            JSValue mb = JS_GetPropertyUint32(ctx, c->acc, i), mn;
            int hit;
            if (JS_IsException(mb)) {
                dyn_exc_drop(ctx);
                break;
            }
            mn = JS_GetPropertyStr(ctx, mb, "name");
            if (JS_IsException(mn)) {
                dyn_exc_drop(ctx);
                mn = JS_UNDEFINED;
            }
            hit = same_name(s, mn, nm);
            JS_FreeValue(ctx, mn);
            if (hit) {
                if (JS_SetPropertyStr(ctx, mb, "status", st) < 0)
                    dyn_exc_drop(ctx);
                st = JS_UNDEFINED;
                JS_FreeValue(ctx, mb);
                break;
            }
            JS_FreeValue(ctx, mb);
        }
        JS_FreeValue(ctx, st);
    } else
        JS_FreeValue(ctx, st);
    JS_FreeValue(ctx, nm);
}

static void ns_part(imap_t* s, JSValueConst o, const char* key, const imapk_resp_t* r, uint32_t node)
{
    JSContext* ctx = s->ctx;
    JSValue a = JS_NewArray(ctx);
    uint32_t i, k;
    if (ND(r, node)->type == IMAPK_T_LIST)
        for (k = 0, i = node + 1; k < ND(r, node)->nkids; k++, i = ND(r, i)->end) {
            JSValue p = JS_NewArray(ctx);
            if (push(ctx, p, 0, imap_mbox_js(s, r, i + 1)) || push(ctx, p, 1, nstr(ctx, r, ND(r, i + 1)->end))) {
                JS_FreeValue(ctx, p);
                break;
            }
            if (push(ctx, a, k, p))
                break;
        }
    if (put(ctx, o, key, a))
        dyn_exc_drop(ctx);
}

void imap_untagged(imap_t* s, imap_frame_t* f)
{
    JSContext* ctx = s->ctx;
    const imapk_resp_t* r = &f->r;
    imap_cmd_t* c;
    uint32_t i, k;
    if (r->status) {
        JSValue tg = sel_target(s);
        if (r->code == IMAPK_C_CAPABILITY)
            imap_caps_set(s, r, r->cfirst, r->cnitems);
        else if (r->code == IMAPK_C_UIDVALIDITY)
            set_num(s, tg, "uidValidity", num(ctx, r->cnum));
        else if (r->code == IMAPK_C_UIDNEXT)
            set_num(s, tg, "uidNext", num(ctx, r->cnum));
        else if (r->code == IMAPK_C_HIGHESTMODSEQ)
            set_num(s, tg, "highestModseq", big(ctx, r->cnum));
        else if (r->code == IMAPK_C_NOMODSEQ)
            set_num(s, tg, "highestModseq", JS_NULL);
        else if (r->code == IMAPK_C_PERMANENTFLAGS)
            set_num(s, tg, "permanentFlags", flags_js(ctx, r, r->cfirst));
        else if (r->code == IMAPK_C_COPYUID && (c = want(s, W_COPYUID)) != NULL) {
            JS_FreeValue(ctx, c->res);
            c->res = copyuid_js(s, r);
            if (JS_IsException(c->res)) {
                c->res = JS_UNDEFINED;
                imap_kill(s, "IMAP_PROTOCOL", "IMAP: bad COPYUID");
                return;
            }
        } else if (r->code == IMAPK_C_CLOSED && (c = want(s, W_SELECT)) != NULL && JS_IsObject(c->acc)) {
            set_num(s, c->acc, "exists", JS_NewInt32(ctx, 0));
            set_num(s, c->acc, "uidValidity", JS_NewInt32(ctx, 0));
            set_num(s, c->acc, "uidNext", JS_NewInt32(ctx, 0));
            set_num(s, c->acc, "flags", JS_NewArray(ctx));
            set_num(s, c->acc, "permanentFlags", JS_NewArray(ctx));
            set_num(s, c->acc, "highestModseq", JS_NULL);
            c->un = 0;
        } else if (r->code == IMAPK_C_ALERT)
            imap_event(s, "alert", "text", text_js(ctx, r), NULL, JS_UNDEFINED);
        if (!DEAD(s) && r->status == IMAPK_S_BYE) {
            s->bye = 1;
            free(s->byetext);
            s->byetext = (char*)malloc(r->textn + 1);
            if (s->byetext) {
                memcpy(s->byetext, r->base + r->text, r->textn);
                s->byetext[r->textn] = 0;
            }
            if (s->st != ST_LOGOUT)
                imap_event(s, "bye", "text", text_js(ctx, r), NULL, JS_UNDEFINED);
        }
        return;
    }
    switch (r->data) {
    case IMAPK_D_CAPABILITY:
        imap_caps_set(s, r, r->first, r->nitems);
        break;
    case IMAPK_D_ENABLED:
        for (k = 0, i = r->first; k < r->nitems; k++, i = ND(r, i)->end) {
            const char* w = (const char*)r->base + ND(r, i)->off;
            size_t n = ND(r, i)->len;
            if (n == 11 && !strncasecmp(w, "UTF8=ACCEPT", 11))
                s->enabled |= EN_UTF8;
            else if (n == 9 && !strncasecmp(w, "CONDSTORE", 9))
                s->enabled |= EN_CONDSTORE;
            else if (n == 9 && !strncasecmp(w, "IMAP4rev2", 9))
                s->enabled |= EN_REV2;
            else if (n == 7 && !strncasecmp(w, "QRESYNC", 7))
                s->enabled |= EN_QRESYNC | EN_CONDSTORE;
        }
        break;
    case IMAPK_D_FLAGS:
        set_num(s, sel_target(s), "flags", flags_js(ctx, r, r->first));
        break;
    case IMAPK_D_EXISTS:
        set_num(s, sel_target(s), "exists", num(ctx, r->num));
        if (!want(s, W_SELECT))
            imap_event(s, "exists", "count", num(ctx, r->num), NULL, JS_UNDEFINED);
        break;
    case IMAPK_D_EXPUNGE: {
        JSValue tg = sel_target(s);
        if (JS_IsObject(tg)) {
            JSValue e = JS_GetPropertyStr(ctx, tg, "exists");
            double d = 0;
            if (!JS_IsException(e) && JS_ToFloat64(ctx, &d, e) == 0 && d >= 1)
                set_num(s, tg, "exists", JS_NewFloat64(ctx, d - 1));
            JS_FreeValue(ctx, e);
        }
        if ((c = want(s, W_EXPUNGE)) != NULL && imap_u32_push(c, (uint32_t)r->num)) {
            imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
            return;
        }
        imap_event(s, "expunge", "seq", num(ctx, r->num), NULL, JS_UNDEFINED);
        break;
    }
    case IMAPK_D_VANISHED: {
        int earlier = r->nitems == 2, rc = 0;
        if (f->vrc) {
            imap_kill(s, "IMAP_PROTOCOL", f->vrc == -2 ? "IMAP: out of memory expanding VANISHED" : "IMAP: a VANISHED set is malformed or over limits.items");
            return;
        }
        c = want(s, earlier ? W_SELECT : W_EXPUNGE);
        if (earlier && c && c->qr) {
            if (imap_u32_append(&c->u, &c->un, &c->ucap, f->van, f->nvan, s->eng.cfg.items_max))
                imap_kill(s, "IMAP_PROTOCOL", "IMAP: VANISHED (EARLIER) during SELECT is over limits.items or out of memory");
            return;
        }
        if (!earlier) {
            JSValue tg = sel_target(s);
            if (JS_IsObject(tg)) {
                JSValue e = JS_GetPropertyStr(ctx, tg, "exists");
                double d = 0;
                if (!JS_IsException(e) && JS_ToFloat64(ctx, &d, e) == 0)
                    set_num(s, tg, "exists", JS_NewFloat64(ctx, d > (double)f->nvan ? d - (double)f->nvan : 0));
                else if (JS_HasException(ctx))
                    dyn_exc_drop(ctx);
                JS_FreeValue(ctx, e);
            }
            if (c)
                rc = imap_u32_append(&c->u, &c->un, &c->ucap, f->van, f->nvan, s->eng.cfg.items_max);
            if (rc) {
                imap_kill(s, "IMAP_PROTOCOL", "IMAP: VANISHED during EXPUNGE is over limits.items or out of memory");
                return;
            }
        }
        imap_event(s, "vanished", "uids", imap_u32_array(ctx, f->van, f->nvan), "earlier", JS_NewBool(ctx, earlier));
        break;
    }
    case IMAPK_D_LIST:
    case IMAPK_D_LSUB:
        if ((c = want(s, W_LIST)) != NULL && JS_IsObject(c->acc))
            on_list(s, c, r);
        break;
    case IMAPK_D_STATUS:
        on_status(s, r);
        break;
    case IMAPK_D_ESEARCH:
        for (c = s->fh; c; c = c->next) {
            int t;
            if (!c->sent || c->kind != K_SEARCH)
                continue;
            t = esearch_tag_is(r, c->tag);
            if (t == 0)
                continue;
            JS_FreeValue(ctx, c->res);
            c->res = esearch_js(s, r);
            if (JS_IsException(c->res)) {
                c->res = JS_UNDEFINED;
                imap_kill(s, "IMAP_PROTOCOL", "IMAP: unusable ESEARCH response (over limits.items or out of memory)");
                return;
            }
            break;
        }
        break;
    case IMAPK_D_SEARCH:
        if ((c = want(s, W_SEARCH)) != NULL) {
            c->esearch = -1;
            for (k = 0, i = r->first; k < r->nitems; k++, i = ND(r, i)->end) {
                if (ND(r, i)->type == IMAPK_T_LIST) {
                    c->modseq = ND(r, i + 2)->num;
                    c->has_modseq = 1;
                } else if (c->un >= s->eng.cfg.items_max || imap_u32_push(c, (uint32_t)ND(r, i)->num)) {
                    imap_kill(s, "IMAP_PROTOCOL", "IMAP: SEARCH result over limits.items or out of memory");
                    return;
                }
            }
        }
        break;
    case IMAPK_D_NAMESPACE:
        if ((c = want(s, W_NS)) != NULL) {
            JSValue o = JS_NewObject(ctx);
            uint32_t a = r->first, b = ND(r, a)->end, d = ND(r, b)->end;
            if (JS_IsException(o)) {
                imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
                return;
            }
            ns_part(s, o, "personal", r, a);
            ns_part(s, o, "other", r, b);
            ns_part(s, o, "shared", r, d);
            JS_FreeValue(ctx, c->acc);
            c->acc = o;
        }
        break;
    case IMAPK_D_FETCH: {
        JSValue m;
        for (c = s->fh; c; c = c->next)
            if (c->sent && fetch_match(c, r))
                break;
        if (c && c->kind == K_DOWNLOAD) {
            imap_dl_take(s, c, r);
            break;
        }
        m = message_js(s, r);
        if (JS_IsException(m)) {
            imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory building a FETCH result");
            return;
        }
        if (c) {
            imap_iter_t* it = JS_IsObject(c->iter) ? imap_iter_of(c->iter) : NULL;
            if (it)
                imap_iter_push(ctx, it, m);
            else
                JS_FreeValue(ctx, m);
        } else
            imap_event(s, "fetch", "message", m, NULL, JS_UNDEFINED);
        break;
    }
    default:
        break;
    }
}

static void internal_done(imap_t* s, imap_cmd_t* c, const imapk_resp_t* r, int ok)
{
    char m[320];
    int kind = c->kind, tn = (int)(r->textn > 200 ? 200 : r->textn);
    const char* tx = (const char*)r->base + r->text;
    imap_settle(s, c, 0, JS_UNDEFINED);
    switch (kind) {
    case K_CAPA:
        if (!ok || !s->caps_known)
            imap_kill(s, "IMAP_PROTOCOL", "IMAP: CAPABILITY failed or returned nothing");
        else
            imap_step(s);
        break;
    case K_STARTTLS:
        if (!ok) {
            snprintf(m, sizeof m, "IMAP: the server refused STARTTLS: %.*s", tn, tx);
            imap_kill_r(s, "IMAP_TLS", m, r);
        } else {
            imap_caps_clear(s);
            s->tls_wait = 1;
        }
        break;
    case K_AUTH:
    case K_LOGIN:
        if (!ok) {
            if (s->sasl_bad == -2)
                snprintf(m, sizeof m, "IMAP: the server failed SCRAM mutual authentication");
            else
                snprintf(m, sizeof m, "IMAP: authentication failed: %.*s", tn, tx);
            imap_kill_r(s, "IMAP_AUTH", m, r);
        } else if (s->sasl_bad == -3 || s->sasl_bad == -2)
            imap_kill(s, "IMAP_AUTH", "IMAP: the server accepted SCRAM without proving its signature");
        else {
            s->authed = 1;
            if (r->code != IMAPK_C_CAPABILITY)
                imap_caps_clear(s);
            imap_step(s);
        }
        break;
    default:
        imap_step(s);
        break;
    }
}

static JSValue search_result(imap_t* s, imap_cmd_t* c)
{
    JSContext* ctx = s->ctx;
    JSValue o;
    size_t i;
    uint32_t mn = 0, mx = 0;
    if (JS_IsObject(c->res)) {
        o = c->res;
        c->res = JS_UNDEFINED;
        return o;
    }
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    for (i = 0; i < c->un; i++) {
        if (!i || c->u[i] < mn)
            mn = c->u[i];
        if (c->u[i] > mx)
            mx = c->u[i];
    }
    if (put(ctx, o, "all", imap_u32_array(ctx, c->u, c->un)) || put(ctx, o, "count", num(ctx, c->un))
        || (c->un && (put(ctx, o, "min", num(ctx, mn)) || put(ctx, o, "max", num(ctx, mx))))
        || (c->has_modseq && put(ctx, o, "modseq", big(ctx, c->modseq))))
        return fail_obj(ctx, o);
    return o;
}

static JSValue appenduid_js(imap_t* s, const imapk_resp_t* r)
{
    JSValue o;
    uint32_t a = r->cfirst, b;
    if (r->code != IMAPK_C_APPENDUID)
        return JS_NULL;
    b = ND(r, a)->end;
    o = JS_NewObject(s->ctx);
    if (JS_IsException(o))
        return o;
    if (put(s->ctx, o, "uidValidity", num(s->ctx, ND(r, a)->num)) || put(s->ctx, o, "uid", num(s->ctx, ND(r, b)->type == IMAPK_T_NUM ? ND(r, b)->num : 0)))
        return fail_obj(s->ctx, o);
    return o;
}

static int movefb_next(imap_t* s, imap_cmd_t* c, const imapk_resp_t* r)
{
    size_t i;
    if (c->step == 0) {
        if (r->code == IMAPK_C_COPYUID) {
            JS_FreeValue(s->ctx, c->res);
            c->res = copyuid_js(s, r);
            if (JS_IsException(c->res)) {
                c->res = JS_NULL;
                return -1;
            }
            free(c->name);
            c->name = (char*)malloc(ND(r, ND(r, r->cfirst)->end)->len + 1);
            if (!c->name)
                return -1;
            memcpy(c->name, r->base + ND(r, ND(r, r->cfirst)->end)->off, ND(r, ND(r, r->cfirst)->end)->len);
            c->name[ND(r, ND(r, r->cfirst)->end)->len] = 0;
        } else if (!(c->fl & CF_UID))
            return -2;
    }
    for (i = 0; i < c->nargs; i++) {
        free(c->args[i].s);
        free(c->args[i].u);
    }
    c->nargs = 0;
    free(c->wire);
    free(c->sync);
    c->wire = NULL;
    c->sync = NULL;
    c->wn = 0;
    c->nsync = c->seg = 0;
    c->built = c->sent = 0;
    c->step++;
    if (c->step == 1) {
        snprintf(c->verb, sizeof c->verb, "UID STORE");
        if (c->name) {
            if (imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_SEQ, c->name, strlen(c->name)))
                return -1;
        } else {
            if (imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_SEQ, NULL, 0))
                return -1;
            c->args[c->nargs - 1].u = c->u;
            c->args[c->nargs - 1].n = c->un;
            c->u = NULL;
            c->un = c->ucap = 0;
        }
        return imap_arg(c, IA_RAW, " +FLAGS.SILENT (\\Deleted)", 25) ? -1 : 1;
    }
    snprintf(c->verb, sizeof c->verb, "UID EXPUNGE");
    if (c->name)
        return imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_SEQ, c->name, strlen(c->name)) ? -1 : 1;
    return -1;
}

void imap_complete(imap_t* s, imap_cmd_t* c, imap_frame_t* f)
{
    JSContext* ctx = s->ctx;
    const imapk_resp_t* r = &f->r;
    int ok = r->status == IMAPK_S_OK;
    JSValue v = JS_UNDEFINED;
    if (r->code == IMAPK_C_CAPABILITY)
        imap_caps_set(s, r, r->cfirst, r->cnitems);
    else if (r->code == IMAPK_C_ALERT)
        imap_event(s, "alert", "text", text_js(ctx, r), NULL, JS_UNDEFINED);
    if (DEAD(s)) {
        imap_settle(s, c, 1, imap_error(ctx, "IMAP_CLOSED", "IMAP: closed", NULL));
        return;
    }
    if (c->fl & CF_INTERNAL) {
        internal_done(s, c, r, ok);
        return;
    }
    if (c->kind == K_SELECT || c->kind == K_UNSELECT)
        s->selgen++;
    if (c->kind == K_IDLE) {
        int acc = s->idle_acc, dn = s->idle_done;
        JSValue e = JS_UNDEFINED;
        char m[320];
        imap_settle(s, c, 0, JS_UNDEFINED);
        if (!ok) {
            snprintf(m, sizeof m, "IMAP: IDLE failed: %.*s", (int)(r->textn > 200 ? 200 : r->textn), (const char*)r->base + r->text);
            e = imap_error(ctx, r->status == IMAPK_S_NO ? "IMAP_NO" : "IMAP_BAD", m, r);
        } else if (!acc)
            e = imap_error(ctx, "IMAP_PROTOCOL", "IMAP: the server completed IDLE without a continuation", NULL);
        else if (s->idle_want && !dn)
            e = imap_error(ctx, "IMAP_PROTOCOL", "IMAP: the server ended IDLE without DONE", NULL);
        else if (s->idle_want)
            return;
        imap_idle_end(s, e);
        return;
    }
    if (c->kind == K_LOGOUT) {
        imap_settle(s, c, 0, JS_UNDEFINED);
        imap_kill(s, "IMAP_CLOSED", "IMAP: closed");
        return;
    }
    if (!ok) {
        char m[320];
        const char* code = r->status == IMAPK_S_NO ? "IMAP_NO" : "IMAP_BAD";
        JSValue e;
        snprintf(m, sizeof m, "IMAP: %s failed: %.*s", c->verb, (int)(r->textn > 200 ? 200 : r->textn), (const char*)r->base + r->text);
        if (JS_IsObject(c->iter)) {
            imap_iter_t* it = imap_iter_of(c->iter);
            if (it)
                imap_iter_end(ctx, it, imap_error(ctx, code, m, r));
        }
        e = imap_error(ctx, code, m, r);
        imap_settle(s, c, 1, e);
        return;
    }
    switch (c->kind) {
    case K_NS:
        v = JS_IsObject(c->acc) ? JS_DupValue(ctx, c->acc) : JS_NewObject(ctx);
        if (!JS_IsObject(c->acc) && !JS_IsException(v)) {
            put(ctx, v, "personal", JS_NewArray(ctx));
            put(ctx, v, "other", JS_NewArray(ctx));
            put(ctx, v, "shared", JS_NewArray(ctx));
        }
        break;
    case K_LIST:
    case K_STATUS:
        v = JS_IsObject(c->acc) ? JS_DupValue(ctx, c->acc) : JS_NewObject(ctx);
        break;
    case K_SELECT:
        if (r->code == IMAPK_C_READ_ONLY)
            set_num(s, c->acc, "readOnly", JS_TRUE);
        else if (r->code == IMAPK_C_READ_WRITE)
            set_num(s, c->acc, "readOnly", JS_FALSE);
        if (c->qr)
            set_num(s, c->acc, "vanished", imap_u32_array(ctx, c->u, c->un));
        JS_FreeValue(ctx, s->selv);
        s->selv = JS_DupValue(ctx, c->acc);
        v = JS_DupValue(ctx, c->acc);
        break;
    case K_DOWNLOAD:
        if (JS_IsObject(c->res)) {
            v = JS_NewArray(ctx);
            if (JS_IsException(v))
                JS_FreeValue(ctx, c->res);
            else if ((JS_SetPropertyUint32(ctx, v, 0, c->res) < 0 || JS_SetPropertyUint32(ctx, v, 1, num(ctx, c->dl_uid)) < 0)) {
                JS_FreeValue(ctx, v);
                v = JS_EXCEPTION;
            }
            c->res = JS_UNDEFINED;
        }
        break;
    case K_UNSELECT:
        JS_FreeValue(ctx, s->selv);
        s->selv = JS_NULL;
        break;
    case K_FETCH:
        if (JS_IsObject(c->iter)) {
            imap_iter_t* it = imap_iter_of(c->iter);
            if (it)
                imap_iter_end(ctx, it, JS_UNDEFINED);
        }
        break;
    case K_SEARCH:
        v = search_result(s, c);
        break;
    case K_STORE:
        v = JS_NewObject(ctx);
        if (!JS_IsException(v))
            put(ctx, v, "modified", r->code == IMAPK_C_MODIFIED ? set_js(s, r, r->cfirst) : imap_u32_array(ctx, NULL, 0));
        break;
    case K_COPY:
        v = r->code == IMAPK_C_COPYUID ? copyuid_js(s, r) : JS_NULL;
        break;
    case K_MOVE:
        if (r->code == IMAPK_C_COPYUID)
            v = copyuid_js(s, r);
        else if (JS_IsObject(c->res)) {
            v = c->res;
            c->res = JS_UNDEFINED;
        } else
            v = JS_NULL;
        break;
    case K_MOVEFB: {
        int rc = c->step < 2 ? movefb_next(s, c, r) : 0;
        if (rc == 1) {
            c->fl |= CF_BARRIER;
            imap_enqueue(s, c, 1);
            return;
        }
        if (rc < 0) {
            imap_settle(s, c, 1, imap_error(ctx, "IMAP_LOCAL", rc == -2 ? "IMAP: MOVE fallback needs COPYUID from the server or uid: true" : "IMAP: out of memory", NULL));
            return;
        }
        v = JS_IsObject(c->res) ? JS_DupValue(ctx, c->res) : JS_NULL;
        break;
    }
    case K_APPEND:
        v = appenduid_js(s, r);
        break;
    case K_EXPUNGE:
        v = imap_u32_array(ctx, c->u, c->un);
        break;
    default:
        break;
    }
    if (JS_IsException(v))
        imap_settle(s, c, 1, imap_error(ctx, "IMAP_LOCAL", "IMAP: out of memory or a result over limits.items", NULL));
    else
        imap_settle(s, c, 0, v);
}
#endif
