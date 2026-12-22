// compose(), composeEnvelope() and replyHeaders(): the JS side of the builders.

typedef struct {
    void** p;
    size_t n, cap;
} Keep;

static void keep_free(Keep* k)
{
    size_t i;
    for (i = 0; i < k->n; i++)
        free(k->p[i]);
    free(k->p);
    memset(k, 0, sizeof *k);
}

static void* keep_add(Keep* k, void* p)
{
    if (!p)
        return NULL;
    if (k->n == k->cap) {
        size_t nc = k->cap ? k->cap * 2 : 16;
        void** np = realloc(k->p, nc * sizeof *np);
        if (!np) {
            free(p);
            return NULL;
        }
        k->p = np;
        k->cap = nc;
    }
    k->p[k->n++] = p;
    return p;
}

// A string property as UTF-8 kept until the compose is done; absent = *out stays NULL.
static int keep_str(JSContext* ctx, Keep* k, JSValueConst o, const char* key, const uint8_t** out, size_t* len, size_t max)
{
    JSValue v = JS_GetPropertyStr(ctx, o, key);
    const char* s;
    size_t n;
    uint8_t* copy;
    *out = NULL;
    if (len)
        *len = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "compose: %s must be a string", key);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (n > max) {
        JS_FreeCString(ctx, s);
        JS_ThrowRangeError(ctx, "compose: %s is too large", key);
        return -1;
    }
    copy = malloc(n + 1);
    if (copy) {
        memcpy(copy, s, n);
        copy[n] = 0;
    }
    JS_FreeCString(ctx, s);
    if (!keep_add(k, copy)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    *out = copy;
    if (len)
        *len = n;
    return 0;
}

static int is_token(const uint8_t* s, size_t n)
{
    size_t i;
    if (n == 0 || n > 60)
        return 0;
    for (i = 0; i < n; i++)
        if (s[i] <= ' ' || s[i] >= 0x7f || s[i] == ':' || s[i] == '(' || s[i] == ')' || s[i] == '"')
            return 0;
    return 1;
}

static int forbidden_header(const uint8_t* n, size_t len)
{
    static const char* const bad[] = { "bcc", "mime-version", "content-type", "content-transfer-encoding", "from", "date", "message-id", "subject", "to", "cc",
        "reply-to", "in-reply-to", "references" };
    size_t i;
    for (i = 0; i < countof(bad); i++)
        if (strlen(bad[i]) == len && strncasecmp((const char*)n, bad[i], len) == 0)
            return 1;
    return 0;
}

static int extra_headers(JSContext* ctx, Keep* k, JSValueConst v, ComposeIn* in)
{
    CHdr* h;
    size_t n = 0, i;
    JSPropertyEnum* tab = NULL;
    uint32_t tn = 0;
    int is_arr = JS_IsArray(ctx, v);
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "compose: headers must be an object or an array of pairs");
        return -1;
    }
    if (is_arr) {
        JSValue lv = JS_GetPropertyStr(ctx, v, "length");
        uint32_t ln = 0;
        if (JS_IsException(lv) || JS_ToUint32(ctx, &ln, lv)) {
            JS_FreeValue(ctx, lv);
            return -1;
        }
        JS_FreeValue(ctx, lv);
        tn = ln;
    } else if (JS_GetOwnPropertyNames(ctx, &tab, &tn, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    if (tn > 1000) {
        if (tab)
            JS_FreePropertyEnum(ctx, tab, tn);
        JS_ThrowRangeError(ctx, "compose: at most 1000 extra headers");
        return -1;
    }
    h = keep_add(k, calloc(tn ? tn : 1, sizeof *h));
    if (!h) {
        if (tab)
            JS_FreePropertyEnum(ctx, tab, tn);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < tn; i++) {
        JSValue nm = JS_UNDEFINED, vv = JS_UNDEFINED, pair = JS_UNDEFINED;
        const char *ns = NULL, *vs = NULL;
        size_t nl = 0, vl = 0;
        int bad = 1;
        if (is_arr) {
            pair = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
            if (JS_IsException(pair) || !JS_IsArray(ctx, pair)) {
                if (!JS_IsException(pair))
                    JS_ThrowTypeError(ctx, "compose: each header pair must be [name, value]");
                JS_FreeValue(ctx, pair);
                return -1;
            }
            nm = JS_GetPropertyUint32(ctx, pair, 0);
            vv = JS_GetPropertyUint32(ctx, pair, 1);
        } else {
            nm = JS_AtomToString(ctx, tab[i].atom);
            vv = JS_GetProperty(ctx, v, tab[i].atom);
        }
        if (!JS_IsException(nm) && !JS_IsException(vv) && JS_IsString(nm) && JS_IsString(vv)) {
            ns = JS_ToCStringLen(ctx, &nl, nm);
            vs = ns ? JS_ToCStringLen(ctx, &vl, vv) : NULL;
            if (ns && vs && is_token((const uint8_t*)ns, nl) && !forbidden_header((const uint8_t*)ns, nl)) {
                uint8_t* nc = keep_add(k, malloc(nl + 1));
                uint8_t* vc = keep_add(k, malloc(vl + 1));
                if (nc && vc) {
                    memcpy(nc, ns, nl);
                    memcpy(vc, vs, vl);
                    nc[nl] = vc[vl] = 0;
                    h[n].name = nc;
                    h[n].nlen = nl;
                    h[n].val = vc;
                    h[n].vlen = vl;
                    n++;
                    bad = 0;
                } else
                    JS_ThrowOutOfMemory(ctx);
            } else if (ns && vs)
                JS_ThrowTypeError(ctx, "compose: header name %.40s is not allowed", ns);
        } else if (!JS_IsException(nm) && !JS_IsException(vv))
            JS_ThrowTypeError(ctx, "compose: header names and values must be strings");
        if (ns)
            JS_FreeCString(ctx, ns);
        if (vs)
            JS_FreeCString(ctx, vs);
        JS_FreeValue(ctx, nm);
        JS_FreeValue(ctx, vv);
        JS_FreeValue(ctx, pair);
        if (bad) {
            if (tab)
                JS_FreePropertyEnum(ctx, tab, tn);
            return -1;
        }
    }
    if (tab)
        JS_FreePropertyEnum(ctx, tab, tn);
    in->extra = h;
    in->nextra = n;
    return 0;
}

static int attachments_from_js(JSContext* ctx, Keep* k, JSValueConst v, ComposeIn* in)
{
    static const char* const keys[] = { "filename", "content", "contentType", "disposition", "contentId", "encoding" };
    static const char* const encs[] = { "", "base64", "quoted-printable", "7bit", "8bit", "binary" };
    uint32_t n = 0, i;
    CAtt* a;
    JSValue lv;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (!JS_IsArray(ctx, v)) {
        JS_ThrowTypeError(ctx, "compose: attachments must be an array");
        return -1;
    }
    lv = JS_GetPropertyStr(ctx, v, "length");
    if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv)) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (n > 1000) {
        JS_ThrowRangeError(ctx, "compose: at most 1000 attachments");
        return -1;
    }
    a = keep_add(k, calloc(n ? (size_t)n : 1, sizeof *a));
    if (!a) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, i), c, d, en;
        const uint8_t *fn, *ct, *disp, *cid, *encs_s;
        size_t fl = 0, cl = 0, dl = 0, il = 0, el = 0, j;
        uint8_t* data = NULL;
        size_t dn = 0;
        int rc = -1;
        if (JS_IsException(e))
            return -1;
        if (!JS_IsObject(e) || dyn_opts_strict(ctx, e, keys, countof(keys))) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "compose: each attachment must be an object");
            JS_FreeValue(ctx, e);
            return -1;
        }
        if (keep_str(ctx, k, e, "filename", &fn, &fl, 4096) || keep_str(ctx, k, e, "contentType", &ct, &cl, 200) || keep_str(ctx, k, e, "disposition", &disp, &dl, 20)
            || keep_str(ctx, k, e, "contentId", &cid, &il, 500) || keep_str(ctx, k, e, "encoding", &encs_s, &el, 30))
            goto a_out;
        if (!fn || fl == 0) {
            JS_ThrowTypeError(ctx, "compose: an attachment needs a filename");
            goto a_out;
        }
        for (j = 0; j < fl; j++) {
            if (fn[j] == '/' || fn[j] == '\\' || fn[j] < ' ' || fn[j] == 0x7f) {
                JS_ThrowTypeError(ctx, "compose: an attachment filename must be a basename without separators or control characters");
                goto a_out;
            }
        }
        for (j = 0; cid && j < il; j++) {
            if (cid[j] <= ' ' || cid[j] == '<' || cid[j] == '>' || cid[j] >= 0x7f) {
                JS_ThrowTypeError(ctx, "compose: contentId must be printable ASCII without angle brackets");
                goto a_out;
            }
        }
        if (ct) {
            int slash = 0;
            for (j = 0; j < cl; j++) {
                if (ct[j] == '/')
                    slash++;
                else if (ct[j] <= ' ' || ct[j] >= 0x7f || ct[j] == ';' || ct[j] == '"' || ct[j] == '(' || ct[j] == ')' || ct[j] == '<' || ct[j] == '>' || ct[j] == ',')
                    slash = 99;
            }
            if (slash != 1) {
                JS_ThrowTypeError(ctx, "compose: contentType must be type/subtype");
                goto a_out;
            }
        }
        a[i].filename = fn;
        a[i].fnlen = fl;
        a[i].ctype = ct ? (const char*)ct : "application/octet-stream";
        a[i].cid = cid;
        a[i].cidlen = il;
        if (disp && !(dl == 6 && strcmp((const char*)disp, "inline") == 0) && !(dl == 10 && strcmp((const char*)disp, "attachment") == 0)) {
            JS_ThrowTypeError(ctx, "compose: disposition must be \"attachment\" or \"inline\"");
            goto a_out;
        }
        a[i].inline_disp = disp && dl == 6;
        if (encs_s) {
            size_t q;
            int found = 0;
            for (q = 1; q < countof(encs); q++)
                if (strcmp((const char*)encs_s, encs[q]) == 0) {
                    a[i].enc = (int)q;
                    found = 1;
                }
            if (!found) {
                JS_ThrowTypeError(ctx, "compose: unknown transfer encoding");
                goto a_out;
            }
        }
        c = JS_GetPropertyStr(ctx, e, "content");
        d = c;
        en = JS_UNDEFINED;
        (void)en;
        if (JS_IsException(c))
            goto a_out;
        if (JS_IsUndefined(c)) {
            JS_ThrowTypeError(ctx, "compose: an attachment needs content");
            goto a_out;
        }
        {
            int r2 = email_in(ctx, d, "compose", "attachment content", &data, &dn);
            JS_FreeValue(ctx, c);
            if (r2)
                goto a_out;
        }
        if (!keep_add(k, data)) {
            JS_ThrowOutOfMemory(ctx);
            goto a_out;
        }
        if (dn > ((size_t)256 << 20)) {
            JS_ThrowRangeError(ctx, "compose: an attachment is larger than 256 MiB");
            goto a_out;
        }
        a[i].data = data;
        a[i].dlen = dn;
        rc = 0;
    a_out:
        JS_FreeValue(ctx, e);
        if (rc)
            return -1;
    }
    in->atts = a;
    in->natt = (size_t)n;
    return 0;
}

static int refs_from_js(JSContext* ctx, Keep* k, JSValueConst v, ComposeIn* in)
{
    uint8_t** p;
    size_t* ln;
    size_t n = 0;
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    p = keep_add(k, calloc(1001, sizeof *p));
    ln = keep_add(k, calloc(1001, sizeof *ln));
    if (!p || !ln) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (JS_IsString(v)) {
        size_t sn, i = 0;
        const char* s = JS_ToCStringLen(ctx, &sn, v);
        uint8_t* copy;
        if (!s)
            return -1;
        copy = keep_add(k, malloc(sn + 1));
        if (!copy) {
            JS_FreeCString(ctx, s);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(copy, s, sn);
        copy[sn] = 0;
        JS_FreeCString(ctx, s);
        while (i < sn && n < 1000) {
            size_t st;
            while (i < sn && (copy[i] == ' ' || copy[i] == '\t'))
                i++;
            st = i;
            while (i < sn && copy[i] != ' ' && copy[i] != '\t')
                i++;
            if (i > st) {
                p[n] = copy + st;
                ln[n++] = i - st;
            }
        }
    } else if (JS_IsArray(ctx, v)) {
        JSValue lv = JS_GetPropertyStr(ctx, v, "length");
        uint32_t cnt = 0, i;
        if (JS_IsException(lv) || JS_ToUint32(ctx, &cnt, lv)) {
            JS_FreeValue(ctx, lv);
            return -1;
        }
        JS_FreeValue(ctx, lv);
        if (cnt > 1000) {
            JS_ThrowRangeError(ctx, "compose: at most 1000 references");
            return -1;
        }
        for (i = 0; i < cnt; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, v, i);
            const char* s;
            size_t sn;
            uint8_t* copy;
            if (JS_IsException(e))
                return -1;
            if (!JS_IsString(e)) {
                JS_FreeValue(ctx, e);
                JS_ThrowTypeError(ctx, "compose: references must be strings");
                return -1;
            }
            s = JS_ToCStringLen(ctx, &sn, e);
            JS_FreeValue(ctx, e);
            if (!s)
                return -1;
            copy = keep_add(k, malloc(sn + 1));
            if (!copy) {
                JS_FreeCString(ctx, s);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            memcpy(copy, s, sn);
            copy[sn] = 0;
            JS_FreeCString(ctx, s);
            p[n] = copy;
            ln[n++] = sn;
        }
    } else {
        JS_ThrowTypeError(ctx, "compose: references must be a string or an array of strings");
        return -1;
    }
    in->refs = p;
    in->refs_len = ln;
    in->nrefs = n;
    return 0;
}

static int compose_opts(JSContext* ctx, JSValueConst v, ComposeOpts* o, Keep* k)
{
    static const char* const keys[] = { "utf8Headers", "boundaryPrefix", "lineLength" };
    double d;
    const uint8_t* bp;
    size_t bl, i;
    JSValue o2;
    o->utf8_headers = 0;
    o->boundary_prefix = NULL;
    o->line_len = 78;
    if (JS_IsUndefined(v))
        return 0;
    if (opts_obj(ctx, v, keys, countof(keys), "compose") || eo_bool(ctx, v, "utf8Headers", 0, &o->utf8_headers) || eo_num(ctx, v, "lineLength", 64, 998, 78, &d))
        return -1;
    o->line_len = (size_t)d;
    o2 = v;
    if (keep_str(ctx, k, o2, "boundaryPrefix", &bp, &bl, 40))
        return -1;
    if (bp) {
        if (bl == 0) {
            JS_ThrowRangeError(ctx, "compose: boundaryPrefix must be 1..40 characters");
            return -1;
        }
        for (i = 0; i < bl; i++) {
            uint8_t c = bp[i];
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.')) {
                JS_ThrowTypeError(ctx, "compose: boundaryPrefix may only hold letters, digits, '-', '_' and '.'");
                return -1;
            }
        }
        o->boundary_prefix = (const char*)bp;
    }
    return 0;
}

static int compose_in(JSContext* ctx, Keep* k, JSValueConst msg, ComposeIn* in, int envelope, EAddrList* bcc, const uint8_t** env_from, size_t* env_from_len)
{
    static const char* const keys[] = { "from", "to", "cc", "replyTo", "subject", "messageId", "date", "inReplyTo", "references", "headers", "text", "html", "attachments" };
    static const char* const ekeys[] = { "from", "to", "cc", "replyTo", "subject", "messageId", "date", "inReplyTo", "references", "headers", "text", "html", "attachments",
        "bcc", "envelopeFrom" };
    JSValue v;
    memset(in, 0, sizeof *in);
    memset(bcc, 0, sizeof *bcc);
    *env_from = NULL;
    *env_from_len = 0;
    if (!JS_IsObject(msg) || dyn_opts_strict(ctx, msg, envelope ? ekeys : keys, envelope ? countof(ekeys) : countof(keys))) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "compose: the message must be an object");
        return -1;
    }
    v = JS_GetPropertyStr(ctx, msg, "from");
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_ThrowTypeError(ctx, "compose: from is required");
        return -1;
    }
    {
        int rc = addrs_from_js(ctx, v, &in->from, "from");
        JS_FreeValue(ctx, v);
        if (rc)
            return -1;
    }
#define ADDRS(field, name, dst)                                  \
    do {                                                         \
        JSValue av = JS_GetPropertyStr(ctx, msg, name);          \
        int arc;                                                 \
        if (JS_IsException(av))                                  \
            return -1;                                           \
        arc = addrs_from_js(ctx, av, dst, name);                 \
        JS_FreeValue(ctx, av);                                   \
        if (arc)                                                 \
            return -1;                                           \
    } while (0)
    ADDRS(to, "to", &in->to);
    ADDRS(cc, "cc", &in->cc);
    ADDRS(replyTo, "replyTo", &in->reply_to);
    if (envelope)
        ADDRS(bcc, "bcc", bcc);
#undef ADDRS
    if (keep_str(ctx, k, msg, "subject", &in->subject, &in->subject_len, 1 << 20) || keep_str(ctx, k, msg, "messageId", &in->message_id, &in->mid_len, 1000)
        || keep_str(ctx, k, msg, "inReplyTo", &in->in_reply_to, &in->irt_len, 1000) || keep_str(ctx, k, msg, "text", &in->text, &in->text_len, (size_t)256 << 20)
        || keep_str(ctx, k, msg, "html", &in->html, &in->html_len, (size_t)256 << 20))
        return -1;
    in->has_text = in->text != NULL;
    in->has_html = in->html != NULL;
    v = JS_GetPropertyStr(ctx, msg, "date");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        double d;
        if ((!JS_IsNumber(v) && !JS_IsObject(v)) || JS_ToFloat64(ctx, &d, v) || !isfinite(d)) {
            JS_FreeValue(ctx, v);
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "compose: date must be a Date or a number of milliseconds");
            return -1;
        }
        if (d < -8.64e15 || d > 8.64e15) {
            JS_FreeValue(ctx, v);
            JS_ThrowRangeError(ctx, "compose: date is out of range");
            return -1;
        }
        in->has_date = 1;
        in->date_ms = d;
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, msg, "references");
    if (JS_IsException(v))
        return -1;
    {
        int rc = refs_from_js(ctx, k, v, in);
        JS_FreeValue(ctx, v);
        if (rc)
            return -1;
    }
    v = JS_GetPropertyStr(ctx, msg, "headers");
    if (JS_IsException(v))
        return -1;
    {
        int rc = extra_headers(ctx, k, v, in);
        JS_FreeValue(ctx, v);
        if (rc)
            return -1;
    }
    v = JS_GetPropertyStr(ctx, msg, "attachments");
    if (JS_IsException(v))
        return -1;
    {
        int rc = attachments_from_js(ctx, k, v, in);
        JS_FreeValue(ctx, v);
        if (rc)
            return -1;
    }
    if (envelope && keep_str(ctx, k, msg, "envelopeFrom", env_from, env_from_len, 1000))
        return -1;
    return 0;
}

static void compose_free(ComposeIn* in, EAddrList* bcc)
{
    eal_free(&in->from);
    eal_free(&in->to);
    eal_free(&in->cc);
    eal_free(&in->reply_to);
    eal_free(bcc);
}

static JSValue js_compose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ComposeIn in;
    ComposeOpts o;
    EAddrList bcc;
    Keep k = { 0 };
    EBuf out;
    EmailErr err = { ER_OK, 0, "" };
    const uint8_t* ef;
    size_t efl;
    JSValue res = JS_EXCEPTION;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "compose: the message is required");
    memset(&in, 0, sizeof in);
    memset(&bcc, 0, sizeof bcc);
    if (compose_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &o, &k) || compose_in(ctx, &k, argv[0], &in, 0, &bcc, &ef, &efl))
        goto out;
    eb_init(&out, (size_t)1 << 30);
    if (DYN_OFFLOAD_CPU_IF(dyn_fiber_can_offload(), email_compose(&in, &o, &out, &err))) {
        eb_free(&out);
        res = err.rc == ER_OK || err.rc == ER_NOMEM ? JS_ThrowOutOfMemory(ctx) : email_throw(ctx, &err);
        goto out;
    }
    res = email_u8_take(ctx, &out);
out:
    compose_free(&in, &bcc);
    keep_free(&k);
    return res;
}

static int lower_eq(const uint8_t* a, size_t an, const uint8_t* b, size_t bn)
{
    return an == bn && strncasecmp((const char*)a, (const char*)b, an) == 0;
}

static int env_add(EAddrList* l, const EAddr* a)
{
    size_t i;
    for (i = 0; i < l->n; i++)
        if (lower_eq(l->v[i].addr, l->v[i].addr_len, a->addr, a->addr_len))
            return 0;
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 8;
        EAddr* nv = realloc(l->v, nc * sizeof *nv);
        if (!nv)
            return -1;
        l->v = nv;
        l->cap = nc;
    }
    l->v[l->n++] = *a;
    return 0;
}

// Reads a property and stops at the first error, so no further getter runs once one has thrown (or been interrupted).
static int get_prop(JSContext* ctx, JSValueConst o, const char* key, JSValue* out)
{
    *out = JS_GetPropertyStr(ctx, o, key);
    return JS_IsException(*out) ? -1 : 0;
}

// Stores *v on o, which consumes it either way, and clears it so the caller's cleanup cannot free it twice.
static int put_take(JSContext* ctx, JSValueConst o, const char* key, JSValue* v)
{
    int rc = set_prop(ctx, o, key, *v);
    *v = JS_UNDEFINED;
    return rc;
}

static JSValue js_compose_envelope(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ComposeIn in;
    ComposeOpts o;
    EAddrList bcc, rcpt = { 0 };
    Keep k = { 0 };
    EBuf out;
    EmailErr err = { ER_OK, 0, "" };
    const uint8_t* ef;
    size_t efl, i;
    JSValue res = JS_EXCEPTION, to, data, fr;
    const EAddrList* lists[3];
    int li;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "composeEnvelope: the message is required");
    memset(&in, 0, sizeof in);
    memset(&bcc, 0, sizeof bcc);
    if (compose_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &o, &k) || compose_in(ctx, &k, argv[0], &in, 1, &bcc, &ef, &efl))
        goto out;
    lists[0] = &in.to;
    lists[1] = &in.cc;
    lists[2] = &bcc;
    for (li = 0; li < 3; li++) {
        for (i = 0; i < lists[li]->n; i++) {
            if (env_add(&rcpt, &lists[li]->v[i])) {
                JS_ThrowOutOfMemory(ctx);
                goto out;
            }
        }
    }
    if (!in.from.n) {
        ee_set(&err, ER_HEADER, 0, "from is required");
        res = email_throw(ctx, &err);
        goto out;
    }
    if (!rcpt.n) {
        JS_ThrowTypeError(ctx, "composeEnvelope: the message has no recipients");
        goto out;
    }
    if (ef) {
        EBuf norm;
        EmailErr e2 = { ER_OK, 0, "" };
        eb_init(&norm, 400);
        if (efl == 0)
            fr = JS_NewString(ctx, "");
        else if (normalize_addr_spec(ef, efl, &norm, &e2)) {
            eb_free(&norm);
            JS_ThrowTypeError(ctx, "composeEnvelope: envelopeFrom: %s", e2.msg);
            goto out;
        } else
            fr = u8s(ctx, norm.p, norm.n);
        eb_free(&norm);
    } else
        fr = u8s(ctx, in.from.v[0].addr, in.from.v[0].addr_len);
    if (JS_IsException(fr))
        goto out;
    eb_init(&out, (size_t)1 << 30);
    if (DYN_OFFLOAD_CPU_IF(dyn_fiber_can_offload(), email_compose(&in, &o, &out, &err))) {
        eb_free(&out);
        JS_FreeValue(ctx, fr);
        res = err.rc == ER_OK || err.rc == ER_NOMEM ? JS_ThrowOutOfMemory(ctx) : email_throw(ctx, &err);
        goto out;
    }
    data = email_u8_take(ctx, &out);
    if (JS_IsException(data)) {
        JS_FreeValue(ctx, fr);
        res = JS_EXCEPTION;
        goto out;
    }
    to = JS_NewArray(ctx);
    for (i = 0; !JS_IsException(to) && i < rcpt.n; i++) {
        if (JS_SetPropertyUint32(ctx, to, (uint32_t)i, u8s(ctx, rcpt.v[i].addr, rcpt.v[i].addr_len)) < 0) {
            JS_FreeValue(ctx, to);
            to = JS_EXCEPTION;
        }
    }
    res = JS_NewObject(ctx);
    if (JS_IsException(res) || put_take(ctx, res, "from", &fr) || put_take(ctx, res, "to", &to) || put_take(ctx, res, "data", &data)) {
        JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, fr);
        JS_FreeValue(ctx, to);
        JS_FreeValue(ctx, data);
        res = JS_EXCEPTION;
    }
out:
    free(rcpt.v);
    compose_free(&in, &bcc);
    keep_free(&k);
    return res;
}

// ---- replyHeaders ----

static int has_reply_prefix(const uint8_t* s, size_t n)
{
    static const char* const pre[] = { "re", "aw", "sv", "antw", "vs" };
    size_t i = 0, p;
    while (i < n && (s[i] == ' ' || s[i] == '\t'))
        i++;
    for (p = 0; p < countof(pre); p++) {
        size_t pl = strlen(pre[p]), j = i + pl;
        if (j <= n && strncasecmp((const char*)s + i, pre[p], pl) == 0) {
            if (j < n && s[j] == '[') {
                j++;
                while (j < n && s[j] >= '0' && s[j] <= '9')
                    j++;
                if (j < n && s[j] == ']')
                    j++;
            }
            if (j < n && s[j] == ':')
                return 1;
        }
    }
    return 0;
}

// An address object kept with its lowercase-comparable key.
typedef struct {
    JSValue o;
    EBuf key;
} RA;

typedef struct {
    RA* v;
    size_t n, cap;
} RAL;

static void ral_free(JSContext* ctx, RAL* l)
{
    size_t i;
    for (i = 0; i < l->n; i++) {
        JS_FreeValue(ctx, l->v[i].o);
        eb_free(&l->v[i].key);
    }
    free(l->v);
    memset(l, 0, sizeof *l);
}

static int ral_has(const RAL* l, const uint8_t* k, size_t kn)
{
    size_t i;
    for (i = 0; i < l->n; i++)
        if (lower_eq(l->v[i].key.p, l->v[i].key.n, k, kn))
            return 1;
    return 0;
}

static int ral_push(JSContext* ctx, RAL* l, JSValue o, const uint8_t* k, size_t kn)
{
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 8;
        RA* nv = realloc(l->v, nc * sizeof *nv);
        if (!nv) {
            JS_FreeValue(ctx, o);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        l->v = nv;
        l->cap = nc;
    }
    l->v[l->n].o = o;
    eb_init(&l->v[l->n].key, 1024);
    if (eb_put(&l->v[l->n].key, k, kn)) {
        eb_free(&l->v[l->n].key);
        JS_FreeValue(ctx, o);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    l->n++;
    return 0;
}

static int js_len(JSContext* ctx, JSValueConst arr, uint32_t* out)
{
    JSValue lv;
    *out = 0;
    if (!JS_IsArray(ctx, arr))
        return 0;
    lv = JS_GetPropertyStr(ctx, arr, "length");
    if (JS_IsException(lv) || JS_ToUint32(ctx, out, lv)) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (*out > 1000)
        *out = 1000;
    return 0;
}

// Adds the address objects of a JS array that pass `skip_self` and are not in `not_in` or `into` already.
static int ral_load(JSContext* ctx, JSValueConst arr, RAL* into, const RAL* not_in, const RAL* selfs)
{
    uint32_t n, i;
    if (js_len(ctx, arr, &n))
        return -1;
    for (i = 0; i < n; i++) {
        JSValue a = JS_GetPropertyUint32(ctx, arr, i), ad;
        const char* s;
        size_t sn;
        int skip, rc;
        if (JS_IsException(a))
            return -1;
        ad = JS_IsObject(a) ? JS_GetPropertyStr(ctx, a, "address") : JS_UNDEFINED;
        if (JS_IsException(ad) || !JS_IsString(ad)) {
            if (!JS_IsException(ad))
                JS_ThrowTypeError(ctx, "replyHeaders: an address needs a string address");
            JS_FreeValue(ctx, a);
            JS_FreeValue(ctx, ad);
            return -1;
        }
        s = JS_ToCStringLen(ctx, &sn, ad);
        JS_FreeValue(ctx, ad);
        if (!s) {
            JS_FreeValue(ctx, a);
            return -1;
        }
        skip = ral_has(into, (const uint8_t*)s, sn) || (not_in && ral_has(not_in, (const uint8_t*)s, sn)) || (selfs && ral_has(selfs, (const uint8_t*)s, sn));
        rc = skip ? 0 : ral_push(ctx, into, JS_DupValue(ctx, a), (const uint8_t*)s, sn);
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, a);
        if (rc)
            return -1;
    }
    return 0;
}

static JSValue ral_array(JSContext* ctx, const RAL* l)
{
    JSValue arr = JS_NewArray(ctx);
    size_t i;
    for (i = 0; !JS_IsException(arr) && i < l->n; i++) {
        if (JS_SetPropertyUint32(ctx, arr, (uint32_t)i, JS_DupValue(ctx, l->v[i].o)) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue js_reply_headers(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "replyAll", "selfAddresses" };
    int reply_all = 0;
    JSValue orig, subj = JS_UNDEFINED, mid = JS_UNDEFINED, refs = JS_UNDEFINED, from = JS_UNDEFINED, rto = JS_UNDEFINED, in_to = JS_UNDEFINED, in_cc = JS_UNDEFINED;
    JSValue self = JS_UNDEFINED, res = JS_EXCEPTION, r_subj = JS_UNDEFINED, r_irt = JS_UNDEFINED, r_refs = JS_UNDEFINED, r_to = JS_UNDEFINED, r_cc = JS_UNDEFINED;
    const char *ss = NULL, *ms = NULL;
    size_t sl = 0, ml = 0, i, nids = 0;
    uint32_t n32, rl = 0;
    RAL to = { 0 }, cc = { 0 }, selfs = { 0 };
    EBuf* ids = NULL;
    (void)this_val;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "replyHeaders: the original message is required");
    orig = argv[0];
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (opts_obj(ctx, argv[1], keys, 2, "replyHeaders") || eo_bool(ctx, argv[1], "replyAll", 0, &reply_all))
            return JS_EXCEPTION;
        self = JS_GetPropertyStr(ctx, argv[1], "selfAddresses");
        if (JS_IsException(self))
            return self;
    }
    if (get_prop(ctx, orig, "subject", &subj) || get_prop(ctx, orig, "messageId", &mid) || get_prop(ctx, orig, "references", &refs) || get_prop(ctx, orig, "from", &from)
        || get_prop(ctx, orig, "replyTo", &rto) || get_prop(ctx, orig, "to", &in_to) || get_prop(ctx, orig, "cc", &in_cc))
        goto out;
    if (JS_IsString(subj) && !(ss = JS_ToCStringLen(ctx, &sl, subj)))
        goto out;
    if (JS_IsString(mid) && !(ms = JS_ToCStringLen(ctx, &ml, mid)))
        goto out;
    {
        EBuf sb;
        int bad;
        eb_init(&sb, 1 << 17);
        if (sl > (size_t)1 << 16)
            sl = (size_t)1 << 16;
        bad = ss && has_reply_prefix((const uint8_t*)ss, sl) ? eb_put(&sb, ss, sl) : (eb_puts(&sb, "Re: ") || (ss && eb_put(&sb, ss, sl)));
        if (bad) {
            eb_free(&sb);
            JS_ThrowOutOfMemory(ctx);
            goto out;
        }
        r_subj = u8s(ctx, sb.p, sb.n);
        eb_free(&sb);
    }
    r_irt = ms && ml ? JS_NewStringLen(ctx, ms, ml) : JS_UNDEFINED;
    // references: the original's, then its message id, without repeats; at most the first and the last 19.
    {
        int pass;
        uint32_t len;
        uint32_t at;
        if (js_len(ctx, refs, &len))
            goto out;
        for (pass = 0; pass < 2; pass++) {
            uint32_t cnt = pass == 0 ? len : (ms && ml ? 1u : 0u);
            for (i = 0; i < (size_t)cnt; i++) {
                JSValue e = pass == 0 ? JS_GetPropertyUint32(ctx, refs, (uint32_t)i) : JS_NewStringLen(ctx, ms, ml);
                const char* s;
                size_t sn, q;
                int dup = 0;
                EBuf* ni;
                if (JS_IsException(e))
                    goto out;
                if (!JS_IsString(e)) {
                    JS_FreeValue(ctx, e);
                    continue;
                }
                s = JS_ToCStringLen(ctx, &sn, e);
                JS_FreeValue(ctx, e);
                if (!s)
                    goto out;
                for (q = 0; q < nids; q++)
                    if (ids[q].n == sn && memcmp(ids[q].p, s, sn) == 0)
                        dup = 1;
                if (!dup) {
                    ni = realloc(ids, (nids + 1) * sizeof *ni);
                    if (!ni) {
                        JS_FreeCString(ctx, s);
                        JS_ThrowOutOfMemory(ctx);
                        goto out;
                    }
                    ids = ni;
                    eb_init(&ids[nids], 4096);
                    (void)eb_put(&ids[nids], s, sn);
                    nids++;
                }
                JS_FreeCString(ctx, s);
            }
        }
        r_refs = JS_NewArray(ctx);
        for (i = 0, at = 0; !JS_IsException(r_refs) && i < nids; i++) {
            if (nids > 20 && i >= 1 && i < nids - 19)
                continue;
            if (JS_SetPropertyUint32(ctx, r_refs, at++, u8s(ctx, ids[i].p, ids[i].n)) < 0) {
                JS_FreeValue(ctx, r_refs);
                r_refs = JS_EXCEPTION;
            }
        }
        if (JS_IsException(r_refs))
            goto out;
    }
    if (JS_IsArray(ctx, self)) {
        if (js_len(ctx, self, &n32))
            goto out;
        for (i = 0; i < (size_t)n32; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, self, (uint32_t)i);
            const char* s;
            size_t sn;
            int rc;
            if (JS_IsException(e))
                goto out;
            if (!JS_IsString(e)) {
                JS_FreeValue(ctx, e);
                JS_ThrowTypeError(ctx, "replyHeaders: selfAddresses must be strings");
                goto out;
            }
            s = JS_ToCStringLen(ctx, &sn, e);
            JS_FreeValue(ctx, e);
            if (!s)
                goto out;
            rc = ral_push(ctx, &selfs, JS_UNDEFINED, (const uint8_t*)s, sn);
            JS_FreeCString(ctx, s);
            if (rc)
                goto out;
        }
    }
    if (js_len(ctx, rto, &rl))
        goto out;
    if (ral_load(ctx, rl > 0 ? rto : from, &to, NULL, NULL))
        goto out;
    if (reply_all && (ral_load(ctx, in_to, &cc, &to, &selfs) || ral_load(ctx, in_cc, &cc, &to, &selfs)))
        goto out;
    r_to = ral_array(ctx, &to);
    r_cc = ral_array(ctx, &cc);
    if (JS_IsException(r_to) || JS_IsException(r_cc))
        goto out;
    res = JS_NewObject(ctx);
    if (JS_IsException(res) || put_take(ctx, res, "subject", &r_subj) || put_take(ctx, res, "inReplyTo", &r_irt) || put_take(ctx, res, "references", &r_refs)
        || put_take(ctx, res, "to", &r_to) || put_take(ctx, res, "cc", &r_cc)) {
        JS_FreeValue(ctx, res);
        res = JS_EXCEPTION;
    }
out:
    JS_FreeValue(ctx, r_subj);
    JS_FreeValue(ctx, r_irt);
    JS_FreeValue(ctx, r_refs);
    JS_FreeValue(ctx, r_to);
    JS_FreeValue(ctx, r_cc);
    if (ss)
        JS_FreeCString(ctx, ss);
    if (ms)
        JS_FreeCString(ctx, ms);
    for (i = 0; i < nids; i++)
        eb_free(&ids[i]);
    free(ids);
    ral_free(ctx, &to);
    ral_free(ctx, &cc);
    ral_free(ctx, &selfs);
    JS_FreeValue(ctx, subj);
    JS_FreeValue(ctx, mid);
    JS_FreeValue(ctx, refs);
    JS_FreeValue(ctx, from);
    JS_FreeValue(ctx, rto);
    JS_FreeValue(ctx, in_to);
    JS_FreeValue(ctx, in_cc);
    JS_FreeValue(ctx, self);
    return res;
}
