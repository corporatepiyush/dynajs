#include "smpp-internal.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SMPP)
#include <math.h>

_Thread_local int smpp_in_final;

static const char* const smpp_ctor_keys[] = { "host", "port", "tls", "systemId", "password", "systemType", "mode", "version", "addressRange", "addrTon", "addrNpi", "window", "maxQueue",
    "connectTimeoutMs", "responseTimeoutMs", "enquireLinkMs", "throttle", "gsm7", "smscAlphabet", "limits", "onDeliver", "onClose" };
static const char* const smpp_tls_keys[] = { "ca", "servername" };
static const char* const smpp_throttle_keys[] = { "retries", "baseMs", "maxMs" };
static const char* const smpp_limit_keys[] = { "pduBytes", "segments", "pendingDeliveries", "reassemblyMessages", "reassemblyBytes", "reassemblyMs" };
static const char* const smpp_submit_keys[] = { "from", "to", "text", "data", "encoding", "concat", "serviceType", "priority", "protocolId", "registeredDelivery", "replaceIfPresent",
    "scheduleAt", "validityMs", "expiresAt", "mode", "dataCoding", "udhi", "tlvs" };
static const char* const smpp_addr_keys[] = { "addr", "ton", "npi" };
static const char* const smpp_dest_keys[] = { "addr", "ton", "npi", "dl" };
static const char* const smpp_tlv_keys[] = { "tag", "value" };
static const char* const smpp_cancel_keys[] = { "messageId", "serviceType", "from", "to" };
static const char* const smpp_replace_keys[] = { "messageId", "from", "text", "scheduleAt", "validityMs", "expiresAt", "registeredDelivery", "defaultMsgId" };

static JSClassID smpp_class_id;

void smpp_strong(smpp_t* s, int on)
{
    if (!s->aio || s->released || on == s->strong)
        return;
    s->strong = on;
    if (on)
        dyn_net_reactor_hold();
    else
        dyn_net_reactor_release_rt(s->rt);
}

static void wipe_free(char* p)
{
    if (p) {
        volatile char* v = p;
        while (*v)
            *v++ = 0;
        free(p);
    }
}

static void smpp_free(smpp_t* s)
{
    if (s->hooked)
        dyn_net_off_drain(s);
    if (s->aio && !s->released) {
        smpp_strong(s, 0);
        dyn_net_reactor_weak_drop(s->rt);
    }
#ifdef CONFIG_TLS
    if (s->tls_ctx)
        dyn_tls_ctx_free(s->tls_ctx);
#endif
    smpp_eng_free(&s->eng);
    smppk_win_free(s->win);
    wipe_free(s->password);
    free(s->system_id);
    free(s->system_type);
    free(s->address_range);
    free(s->host);
    free(s->ca);
    free(s->servername);
    JS_FreeValueRT(s->rt, s->on_deliver);
    JS_FreeValueRT(s->rt, s->on_close);
    dyn_sb_free(&s->inq[0]);
    dyn_sb_free(&s->inq[1]);
    free(s);
}

void smpp_enter(smpp_t* s)
{
    s->cb_depth++;
}

void smpp_leave(smpp_t* s)
{
    if (s->cb_depth == 1)
        smpp_run_parked(s);
    if (--s->cb_depth == 0 && s->refs == 0)
        smpp_free(s);
}

static void smpp_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    smpp_t* s = (smpp_t*)opaque;
    JSValue v;
    (void)ctx;
    if (!s->self_held)
        return;
    v = s->self;
    s->self = JS_UNDEFINED;
    s->self_held = 0;
    smpp_strong(s, 0);
    JS_FreeValueRT(rt, v);
}

static void smpp_hold(JSContext* ctx, JSValueConst obj, smpp_t* s)
{
    if (s->self_held || s->st == ST_DEAD)
        return;
    s->self = JS_DupValue(ctx, obj);
    s->self_held = 1;
    smpp_strong(s, 1);
    JS_AddShutdownSweep(s->rt, smpp_sweep, s);
}

void smpp_release_if_idle(smpp_t* s)
{
    JSValue v;
    if (!s->self_held || smpp_in_final || s->busy)
        return;
    if (s->st != ST_DEAD && s->st != ST_IDLE)
        return;
    v = s->self;
    s->self = JS_UNDEFINED;
    s->self_held = 0;
    smpp_strong(s, 0);
    JS_RemoveShutdownSweep(s->rt, smpp_sweep, s);
    JS_FreeValueRT(s->rt, v);
}

static void smpp_dispose(void* native)
{
    smpp_t* s = (smpp_t*)native;
    if (!s)
        return;
    smpp_enter(s);
    smpp_kill(s, "SMPP_CLOSED", "SMPP: client closed");
    JS_FreeValueRT(s->rt, s->conn_p);
    JS_FreeValueRT(s->rt, s->close_p);
    JS_FreeValueRT(s->rt, s->close_res);
    JS_FreeValueRT(s->rt, s->close_rej);
    s->conn_p = s->close_p = s->close_res = s->close_rej = JS_UNDEFINED;
    if (s->self_held) {
        JSValue v = s->self;
        s->self = JS_UNDEFINED;
        s->self_held = 0;
        smpp_strong(s, 0);
        JS_RemoveShutdownSweep(s->rt, smpp_sweep, s);
        JS_FreeValueRT(s->rt, v);
    }
    if (s->hooked) {
        dyn_net_off_drain(s);
        s->hooked = 0;
    }
    s->refs--;
    smpp_leave(s);
}

static void smpp_finalizer(JSRuntime* rt, JSValue val)
{
    smpp_in_final++;
    dyn_res_finalizer(rt, val);
    smpp_in_final--;
}

static void smpp_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    DynResource* res = (DynResource*)JS_GetOpaque(val, smpp_class_id);
    smpp_t* s;
    smpp_cmd_t* c;
    if (!res || res->closed || !res->native)
        return;
    s = (smpp_t*)res->native;
    JS_MarkValue(rt, s->conn_p, mark_func);
    JS_MarkValue(rt, s->conn_res, mark_func);
    JS_MarkValue(rt, s->conn_rej, mark_func);
    JS_MarkValue(rt, s->close_p, mark_func);
    JS_MarkValue(rt, s->close_res, mark_func);
    JS_MarkValue(rt, s->close_rej, mark_func);
    JS_MarkValue(rt, s->on_deliver, mark_func);
    JS_MarkValue(rt, s->on_close, mark_func);
    for (c = s->live_h; c; c = c->lnext) {
        JS_MarkValue(rt, c->resolve, mark_func);
        JS_MarkValue(rt, c->reject, mark_func);
    }
}

JSValue smpp_error(JSContext* ctx, const char* code, const char* msg, int64_t status, int uncertain)
{
    JSValue err = JS_NewError(ctx);
    if (JS_IsException(err))
        return err;
    if (JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, err, "code", JS_NewString(ctx, code), JS_PROP_C_W_E) < 0
        || (status >= 0 && JS_DefinePropertyValueStr(ctx, err, "status", JS_NewFloat64(ctx, (double)status), JS_PROP_C_W_E) < 0)
        || (status >= 0 && smppk_status_name((uint32_t)status) && JS_DefinePropertyValueStr(ctx, err, "statusName", JS_NewString(ctx, smppk_status_name((uint32_t)status)), JS_PROP_C_W_E) < 0)
        || (uncertain && JS_DefinePropertyValueStr(ctx, err, "uncertain", JS_TRUE, JS_PROP_C_W_E) < 0)) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    return err;
}

static JSValue take_exc(JSContext* ctx, JSValue v)
{
    if (!JS_IsException(v))
        return v;
    {
        int unc = JS_HasUncatchableException(ctx);
        v = JS_GetException(ctx);
        if (unc)
            js_std_set_job_error_rt(JS_GetRuntime(ctx), JS_DupValue(ctx, v));
    }
    return JS_IsNull(v) || JS_IsUndefined(v) ? JS_NewString(ctx, "out of memory") : v;
}

static int put(JSContext* ctx, JSValueConst o, const char* k, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, k, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue str_n(JSContext* ctx, const char* p, size_t n)
{
    return JS_NewStringLen(ctx, p ? p : "", n);
}

static JSValue bytes_val(JSContext* ctx, const uint8_t* p, size_t n)
{
    JSValue ab = JS_NewArrayBufferCopy(ctx, p ? p : (const uint8_t*)"", n), args[3], v;
    if (JS_IsException(ab))
        return ab;
    args[0] = ab;
    args[1] = JS_NewInt32(ctx, 0);
    args[2] = JS_NewFloat64(ctx, (double)n);
    v = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return v;
}

static const char* enc_name(int enc)
{
    switch (enc) {
    case EN_GSM7:
        return "gsm7";
    case EN_ASCII:
        return "ascii";
    case EN_LATIN1:
        return "latin1";
    case EN_UCS2:
        return "ucs2";
    default:
        return "binary";
    }
}

static const char* verb_of(int k)
{
    static const char* const v[] = { "", "bind", "submit_sm", "submit_multi", "query_sm", "cancel_sm", "replace_sm", "enquire_link", "unbind", "enquire_link" };
    return k > 0 && k < (int)countof(v) ? v[k] : "?";
}

static JSValue addr_obj(JSContext* ctx, uint8_t ton, uint8_t npi, smppk_str_t a)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (put(ctx, o, "addr", str_n(ctx, a.p, a.n)) || put(ctx, o, "ton", JS_NewInt32(ctx, ton)) || put(ctx, o, "npi", JS_NewInt32(ctx, npi))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue tlv_list(JSContext* ctx, const smppk_pdu_t* p)
{
    JSValue arr = JS_NewArray(ctx);
    uint32_t i;
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < p->ntlv; i++) {
        JSValue o = JS_NewObject(ctx);
        if (JS_IsException(o) || put(ctx, o, "tag", JS_NewInt32(ctx, p->tlv[i].tag)) || put(ctx, o, "value", bytes_val(ctx, p->tlv[i].p, p->tlv[i].len))) {
            JS_FreeValue(ctx, o);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, i, o, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static double num_n(const char* p, size_t n)
{
    char b[24];
    size_t k = n < sizeof b - 1 ? n : sizeof b - 1;
    memcpy(b, p, k);
    b[k] = 0;
    return strtod(b, NULL);
}

static JSValue receipt_obj(JSContext* ctx, const smpp_frame_t* f)
{
    const smppk_pdu_t* p = &f->pdu;
    JSValue o = JS_NewObject(ctx);
    uint16_t l = 0;
    const uint8_t* t;
    const smppk_dlr_t* d = &f->dlr;
    const char* sname = NULL;
    if (JS_IsException(o))
        return o;
    t = smppk_tlv_get(p, SMPPK_TLV_RECEIPTED_MESSAGE_ID, &l);
    if (f->have_dlr) {
        if (put(ctx, o, "id", str_n(ctx, d->id, d->id_n)) || put(ctx, o, "stat", str_n(ctx, d->stat, d->stat_n)) || put(ctx, o, "submitDate", str_n(ctx, d->submit_date, d->submit_date_n))
            || put(ctx, o, "doneDate", str_n(ctx, d->done_date, d->done_date_n)) || put(ctx, o, "err", str_n(ctx, d->err, d->err_n)) || put(ctx, o, "text", str_n(ctx, d->text, d->text_n)))
            goto fail;
        if (d->sub_n && put(ctx, o, "sub", JS_NewFloat64(ctx, num_n(d->sub, d->sub_n))))
            goto fail;
        if (d->dlvrd_n && put(ctx, o, "dlvrd", JS_NewFloat64(ctx, num_n(d->dlvrd, d->dlvrd_n))))
            goto fail;
    } else if (t) {
        size_t n = l;
        while (n && t[n - 1] == 0)
            n--;
        if (put(ctx, o, "id", str_n(ctx, (const char*)t, n)))
            goto fail;
    }
    t = smppk_tlv_get(p, SMPPK_TLV_MESSAGE_STATE, &l);
    if (t && l == 1) {
        sname = smppk_state_name(t[0]);
        if (put(ctx, o, "state", JS_NewInt32(ctx, t[0])) || (!f->have_dlr && sname && put(ctx, o, "stat", JS_NewString(ctx, sname))))
            goto fail;
    }
    t = smppk_tlv_get(p, SMPPK_TLV_NETWORK_ERROR_CODE, &l);
    if (t && l == 3) {
        JSValue ne = JS_NewObject(ctx);
        if (JS_IsException(ne) || put(ctx, ne, "type", JS_NewInt32(ctx, t[0])) || put(ctx, ne, "code", JS_NewInt32(ctx, t[1] << 8 | t[2]))) {
            JS_FreeValue(ctx, ne);
            goto fail;
        }
        if (put(ctx, o, "networkError", ne))
            goto fail;
    }
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static JSValue delivery_obj(smpp_t* s, const smpp_frame_t* f)
{
    JSContext* ctx = s->ctx;
    const smppk_pdu_t* p = &f->pdu;
    JSValue o = JS_NewObject(ctx);
    (void)s;
    if (JS_IsException(o))
        return o;
    if (put(ctx, o, "sequence", JS_NewFloat64(ctx, (double)p->seq)) || put(ctx, o, "from", addr_obj(ctx, p->v[SV_SRCTON], p->v[SV_SRCNPI], p->s[SS_SRC]))
        || put(ctx, o, "to", addr_obj(ctx, p->v[SV_DSTTON], p->v[SV_DSTNPI], p->s[SS_DST])) || put(ctx, o, "serviceType", str_n(ctx, p->s[SS_SVC].p, p->s[SS_SVC].n))
        || put(ctx, o, "encoding", JS_NewString(ctx, enc_name(f->encoding))) || put(ctx, o, "dataCoding", JS_NewInt32(ctx, p->v[SV_DC])) || put(ctx, o, "esmClass", JS_NewInt32(ctx, p->v[SV_ESM])))
        goto fail;
    if (f->has_text) {
        if (put(ctx, o, "text", str_n(ctx, f->text.p, f->text.n)))
            goto fail;
    } else if (put(ctx, o, "data", bytes_val(ctx, (const uint8_t*)f->data.p, f->data.n)))
        goto fail;
    if (f->total > 1 && (put(ctx, o, "parts", JS_NewInt32(ctx, (int32_t)f->parts)) || put(ctx, o, "totalParts", JS_NewInt32(ctx, (int32_t)f->total))))
        goto fail;
    if (f->partial && put(ctx, o, "partial", JS_TRUE))
        goto fail;
    if (f->is_receipt && (f->have_dlr || smppk_tlv_get(p, SMPPK_TLV_RECEIPTED_MESSAGE_ID, NULL) || smppk_tlv_get(p, SMPPK_TLV_MESSAGE_STATE, NULL))) {
        if (put(ctx, o, "receipt", receipt_obj(ctx, f)))
            goto fail;
    }
    if (put(ctx, o, "tlvs", tlv_list(ctx, p)))
        goto fail;
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static smpp_t* smpp_of(JSContext* ctx, JSValueConst client)
{
    return (smpp_t*)dyn_res_native(ctx, client, smpp_class_id);
}

static int ack_first(JSContext* ctx, JSValueConst flag)
{
    JSValue v = JS_GetPropertyStr(ctx, flag, "done");
    int done;
    if (JS_IsException(v)) {
        dyn_exc_drop(ctx);
        return 0;
    }
    done = JS_ToBool(ctx, v) > 0;
    JS_FreeValue(ctx, v);
    if (done)
        return 0;
    if (JS_SetPropertyStr(ctx, flag, "done", JS_TRUE) < 0)
        dyn_exc_drop(ctx);
    return 1;
}

static JSValue ack_settle(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    smpp_t* s = smpp_of(ctx, data[0]);
    double seqd = 0, stat = 0;
    JSValue sv = JS_UNDEFINED;
    (void)this_val;
    JS_ToFloat64(ctx, &seqd, data[1]);
    if (!s) {
        dyn_exc_drop(ctx);
        return JS_UNDEFINED;
    }
    if (!ack_first(ctx, data[2]))
        return JS_UNDEFINED;
    smpp_enter(s);
    if (s->pending_acks)
        s->pending_acks--;
    if (magic == 0)
        smpp_send_ack(s, (uint32_t)seqd, SMPPK_ROK);
    else {
        stat = SMPPK_RSYSERR;
        if (argc > 0 && JS_IsObject(argv[0])) {
            sv = JS_GetPropertyStr(ctx, argv[0], "status");
            if (JS_IsException(sv))
                dyn_exc_drop(ctx);
            else {
                double d;
                if (JS_IsNumber(sv) && JS_ToFloat64(ctx, &d, sv) == 0 && d >= 1 && d <= 65535 && d == floor(d))
                    stat = d;
                JS_FreeValue(ctx, sv);
            }
        }
        smpp_send_ack(s, (uint32_t)seqd, (uint32_t)stat);
    }
    smpp_leave(s);
    return JS_UNDEFINED;
}

void smpp_deliver_js(smpp_t* s, smpp_frame_t* f)
{
    JSContext* ctx = s->ctx;
    JSValue obj, r, then = JS_UNDEFINED;
    uint32_t status = SMPPK_ROK;
    if (!JS_IsFunction(ctx, s->on_deliver)) {
        smpp_send_ack(s, f->seq, SMPPK_RSYSERR);
        return;
    }
    obj = delivery_obj(s, f);
    if (JS_IsException(obj)) {
        dyn_exc_drop(ctx);
        smpp_send_ack(s, f->seq, SMPPK_RSYSERR);
        return;
    }
    {
        JSValueConst a[1] = { obj };
        r = JS_Call(ctx, s->on_deliver, JS_UNDEFINED, 1, a);
    }
    JS_FreeValue(ctx, obj);
    if (JS_IsException(r)) {
        JSValue e = take_exc(ctx, JS_EXCEPTION);
        status = SMPPK_RSYSERR;
        if (JS_IsObject(e)) {
            JSValue sv = JS_GetPropertyStr(ctx, e, "status");
            double d;
            if (JS_IsException(sv))
                dyn_exc_drop(ctx);
            else {
                if (JS_IsNumber(sv) && JS_ToFloat64(ctx, &d, sv) == 0 && d >= 1 && d <= 65535 && d == floor(d))
                    status = (uint32_t)d;
                JS_FreeValue(ctx, sv);
            }
        }
        JS_FreeValue(ctx, e);
        smpp_send_ack(s, f->seq, status);
        return;
    }
    if (JS_IsObject(r) && f->seq) {
        then = JS_GetPropertyStr(ctx, r, "then");
        if (JS_IsException(then)) {
            dyn_exc_drop(ctx);
            then = JS_UNDEFINED;
        }
    }
    if (JS_IsFunction(ctx, then)) {
        JSValue d[3], ok, bad;
        JSValueConst a[2];
        JSValue res;
        d[0] = s->self_held ? s->self : JS_UNDEFINED;
        d[1] = JS_NewFloat64(ctx, (double)f->seq);
        if (!JS_IsObject(d[0])) {
            JS_FreeValue(ctx, then);
            JS_FreeValue(ctx, r);
            smpp_send_ack(s, f->seq, SMPPK_ROK);
            return;
        }
        d[2] = JS_NewObject(ctx);
        if (JS_IsException(d[2])) {
            dyn_exc_drop(ctx);
            JS_FreeValue(ctx, then);
            JS_FreeValue(ctx, r);
            smpp_send_ack(s, f->seq, SMPPK_RSYSERR);
            return;
        }
        ok = JS_NewCFunctionData(ctx, ack_settle, 1, 0, 3, d);
        bad = JS_NewCFunctionData(ctx, ack_settle, 1, 1, 3, d);
        JS_FreeValue(ctx, d[2]);
        if (JS_IsException(ok) || JS_IsException(bad)) {
            dyn_exc_drop(ctx);
            JS_FreeValue(ctx, ok);
            JS_FreeValue(ctx, bad);
            JS_FreeValue(ctx, then);
            JS_FreeValue(ctx, r);
            smpp_send_ack(s, f->seq, SMPPK_RSYSERR);
            return;
        }
        a[0] = ok;
        a[1] = bad;
        s->pending_acks++;
        res = JS_Call(ctx, then, r, 2, a);
        if (JS_IsException(res)) {
            dyn_exc_drop(ctx);
            if (s->pending_acks)
                s->pending_acks--;
            smpp_send_ack(s, f->seq, SMPPK_RSYSERR);
        } else
            JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, ok);
        JS_FreeValue(ctx, bad);
        JS_FreeValue(ctx, then);
        JS_FreeValue(ctx, r);
        return;
    }
    JS_FreeValue(ctx, then);
    JS_FreeValue(ctx, r);
    smpp_send_ack(s, f->seq, SMPPK_ROK);
}

static void err_message(char* m, size_t cap, const smpp_cmd_t* c, const smpp_part_t* p)
{
    const char* nm = smppk_status_name(p->status);
    switch (p->fail) {
    case F_STATUS:
    case F_THROTTLED:
        snprintf(m, cap, "SMPP: %s failed: %s (0x%02X)", verb_of(c->kind), nm ? nm : "unknown status", (unsigned)p->status);
        break;
    case F_TIMEOUT:
        snprintf(m, cap, "SMPP: no response to %s within responseTimeoutMs; the SMSC may still have accepted it", verb_of(c->kind));
        break;
    case F_CLOSED:
        snprintf(m, cap, "SMPP: closed before %s completed", verb_of(c->kind));
        break;
    case F_CONN:
        snprintf(m, cap, "SMPP: the connection ended before %s was answered", verb_of(c->kind));
        break;
    case F_PROTO:
        snprintf(m, cap, "SMPP: a malformed or mismatched response to %s", verb_of(c->kind));
        break;
    default:
        snprintf(m, cap, "SMPP: %s failed", verb_of(c->kind));
        break;
    }
}

static JSValue parts_list(smpp_t* s, const smpp_cmd_t* c)
{
    JSContext* ctx = s->ctx;
    JSValue arr = JS_NewArray(ctx);
    uint32_t i;
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < c->nparts; i++) {
        const smpp_part_t* p = &c->parts[i];
        JSValue o = JS_NewObject(ctx);
        if (JS_IsException(o) || put(ctx, o, "sequence", JS_NewFloat64(ctx, (double)p->seq))) {
            if (!JS_IsException(o))
                JS_FreeValue(ctx, o);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (p->fail == F_NONE && p->resp && c->kind == K_SUBMIT) {
            const smppk_str_t m = p->resp->pdu.s[SS_MSGID];
            if (put(ctx, o, "messageId", str_n(ctx, m.p, m.n)) || (p->congestion >= 0 && put(ctx, o, "congestion", JS_NewInt32(ctx, p->congestion)))) {
                JS_FreeValue(ctx, o);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        } else if (p->fail != F_NONE && put(ctx, o, "code", JS_NewString(ctx, smpp_fail_code(p->fail)))) {
            JS_FreeValue(ctx, o);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        } else if (p->fail == F_STATUS || p->fail == F_THROTTLED) {
            if (put(ctx, o, "status", JS_NewFloat64(ctx, (double)p->status))) {
                JS_FreeValue(ctx, o);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, i, o, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

JSValue smpp_result(smpp_t* s, smpp_cmd_t* c)
{
    JSContext* ctx = s->ctx;
    JSValue v = JS_UNDEFINED, ids;
    uint32_t i;
    const smppk_pdu_t* r = c->nparts && c->parts[0].resp ? &c->parts[0].resp->pdu : NULL;
    switch (c->kind) {
    case K_SUBMIT:
        v = JS_NewObject(ctx);
        ids = JS_NewArray(ctx);
        if (JS_IsException(v) || JS_IsException(ids)) {
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, ids);
            return JS_EXCEPTION;
        }
        for (i = 0; i < c->nparts; i++) {
            const smppk_str_t m = c->parts[i].resp ? c->parts[i].resp->pdu.s[SS_MSGID] : (smppk_str_t){ "", 0 };
            if (JS_DefinePropertyValueUint32(ctx, ids, i, str_n(ctx, m.p, m.n), JS_PROP_C_W_E) < 0)
                goto fail_submit;
        }
        if (put(ctx, v, "messageId", str_n(ctx, r ? r->s[SS_MSGID].p : "", r ? r->s[SS_MSGID].n : 0))) {
            JS_FreeValue(ctx, ids);
            return JS_FreeValue(ctx, v), JS_EXCEPTION;
        }
        if (put(ctx, v, "messageIds", ids) || put(ctx, v, "segments", JS_NewInt32(ctx, (int32_t)c->nparts))
            || put(ctx, v, "encoding", JS_NewString(ctx, enc_name(c->enc_used))) || put(ctx, v, "parts", parts_list(s, c)))
            return JS_FreeValue(ctx, v), JS_EXCEPTION;
        return v;
    fail_submit:
        JS_FreeValue(ctx, v);
        JS_FreeValue(ctx, ids);
        return JS_EXCEPTION;
    case K_MULTI:
        v = JS_NewObject(ctx);
        ids = JS_NewArray(ctx);
        if (JS_IsException(v) || JS_IsException(ids) || !r) {
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, ids);
            return JS_EXCEPTION;
        }
        for (i = 0; i < r->nunsuc; i++) {
            JSValue u = addr_obj(ctx, r->unsuc[i].ton, r->unsuc[i].npi, r->unsuc[i].addr);
            if (JS_IsException(u) || put(ctx, u, "status", JS_NewFloat64(ctx, (double)r->unsuc[i].status))) {
                JS_FreeValue(ctx, u);
                JS_FreeValue(ctx, v);
                JS_FreeValue(ctx, ids);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueUint32(ctx, ids, i, u, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, v);
                JS_FreeValue(ctx, ids);
                return JS_EXCEPTION;
            }
        }
        if (put(ctx, v, "messageId", str_n(ctx, r->s[SS_MSGID].p, r->s[SS_MSGID].n))) {
            JS_FreeValue(ctx, ids);
            return JS_FreeValue(ctx, v), JS_EXCEPTION;
        }
        if (put(ctx, v, "unsuccess", ids))
            return JS_FreeValue(ctx, v), JS_EXCEPTION;
        return v;
    case K_QUERY:
        v = JS_NewObject(ctx);
        if (JS_IsException(v) || !r) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        if (put(ctx, v, "messageId", str_n(ctx, r->s[SS_MSGID].p, r->s[SS_MSGID].n)) || put(ctx, v, "finalDate", r->s[SS_FINAL].n ? str_n(ctx, r->s[SS_FINAL].p, r->s[SS_FINAL].n) : JS_NULL)
            || put(ctx, v, "state", JS_NewInt32(ctx, r->v[SV_STATE])) || put(ctx, v, "errorCode", JS_NewInt32(ctx, r->v[SV_ERRCODE]))
            || (smppk_state_name(r->v[SV_STATE]) && put(ctx, v, "stateName", JS_NewString(ctx, smppk_state_name(r->v[SV_STATE])))))
            return JS_FreeValue(ctx, v), JS_EXCEPTION;
        return v;
    default:
        return JS_UNDEFINED;
    }
}

void smpp_cmd_finish(smpp_t* s, smpp_cmd_t* c)
{
    JSContext* ctx = s->ctx;
    JSValue fn, v;
    uint32_t i;
    const smpp_part_t* bad = NULL;
    int reject = 0;
    char m[240];
    if (c->enc_err) {
        const char* code = smpp_fail_code(c->enc_err);
        snprintf(m, sizeof m, "SMPP: %s", c->enc_msg);
        v = take_exc(ctx, smpp_error(ctx, code, m, -1, 0));
        reject = 1;
    } else {
        for (i = 0; i < c->nparts && !bad; i++)
            if (c->parts[i].fail != F_NONE)
                bad = &c->parts[i];
        if (bad) {
            int unc = (bad->fail == F_TIMEOUT || bad->fail == F_CONN || bad->fail == F_PROTO) && bad->seq != 0;
            err_message(m, sizeof m, c, bad);
            v = take_exc(ctx, smpp_error(ctx, smpp_fail_code(bad->fail), m, bad->fail == F_STATUS || bad->fail == F_THROTTLED ? (int64_t)bad->status : -1, unc));
            if (JS_IsObject(v) && c->kind == K_SUBMIT && c->nparts > 0) {
                JSValue pl = parts_list(s, c);
                if (JS_IsException(pl))
                    dyn_exc_drop(ctx);
                else if (JS_DefinePropertyValueStr(ctx, v, "parts", pl, JS_PROP_C_W_E) < 0)
                    dyn_exc_drop(ctx);
            }
            reject = 1;
        } else
            v = take_exc(ctx, smpp_result(s, c));
        if (!reject && JS_IsString(v) && c->kind != K_ENQUIRE && c->kind != K_CANCEL && c->kind != K_REPLACE) {
            reject = 1;
        }
    }
    fn = reject ? c->reject : c->resolve;
    if (JS_IsFunction(ctx, fn)) {
        JSValueConst a[1] = { v };
        JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 1, a);
        if (JS_IsException(r))
            dyn_exc_drop(ctx);
        else
            JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, v);
    smpp_cmd_free(s->rt, c);
}

static int ascii_of(JSContext* ctx, JSValueConst v, const char* what, size_t max, char* out, size_t* n)
{
    const char* p;
    size_t l, i;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "SMPP: %s must be a string", what);
        return -1;
    }
    p = JS_ToCStringLen(ctx, &l, v);
    if (!p)
        return -1;
    if (l > max) {
        JS_FreeCString(ctx, p);
        JS_ThrowRangeError(ctx, "SMPP: %s is over %zu characters", what, max);
        return -1;
    }
    for (i = 0; i < l; i++)
        if ((uint8_t)p[i] < 0x20 || (uint8_t)p[i] > 0x7E) {
            JS_FreeCString(ctx, p);
            JS_ThrowTypeError(ctx, "SMPP: %s must be printable ASCII (a C-Octet String)", what);
            return -1;
        }
    memcpy(out, p, l);
    out[l] = 0;
    *n = l;
    JS_FreeCString(ctx, p);
    return 0;
}

static int opt_present(JSContext* ctx, JSValueConst o, const char* k, JSValue* v)
{
    *v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(*v))
        return -1;
    if (JS_IsUndefined(*v))
        return 0;
    return 1;
}

static int opt_int(JSContext* ctx, JSValueConst o, const char* k, int64_t dflt, int64_t lo, int64_t hi, int64_t* out)
{
    JSValue v;
    double d;
    int r = opt_present(ctx, o, k, &v);
    *out = dflt;
    if (r <= 0)
        return r;
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "SMPP: option '%s' must be a number", k);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0 || !(d >= (double)lo && d <= (double)hi) || d != floor(d)) {
        JS_FreeValue(ctx, v);
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "SMPP: option '%s' must be an integer in %lld..%lld", k, (long long)lo, (long long)hi);
        return -1;
    }
    JS_FreeValue(ctx, v);
    *out = (int64_t)d;
    return 0;
}

static int opt_bool(JSContext* ctx, JSValueConst o, const char* k, int dflt, int* out)
{
    JSValue v;
    int r = opt_present(ctx, o, k, &v), b;
    *out = dflt;
    if (r <= 0)
        return r;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "SMPP: option '%s' must be a boolean", k);
        return -1;
    }
    b = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    if (b < 0)
        return -1;
    *out = b;
    return 0;
}

static int opt_enum(JSContext* ctx, JSValueConst o, const char* k, const char* const* names, int n, int dflt, int* out)
{
    JSValue v;
    int r = opt_present(ctx, o, k, &v), i;
    const char* s;
    *out = dflt;
    if (r <= 0)
        return r;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "SMPP: option '%s' must be a string", k);
        return -1;
    }
    s = dyn_nat_cstring_nonul(ctx, v, "smpp option value");
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    for (i = 0; i < n; i++)
        if (!strcmp(s, names[i])) {
            *out = i;
            JS_FreeCString(ctx, s);
            return 0;
        }
    JS_FreeCString(ctx, s);
    JS_ThrowRangeError(ctx, "SMPP: option '%s' has an unknown value", k);
    return -1;
}

static int opt_text(JSContext* ctx, JSValueConst o, const char* k, size_t max, char* out, size_t* n, int* present)
{
    JSValue v;
    int r = opt_present(ctx, o, k, &v);
    *present = 0;
    *n = 0;
    out[0] = 0;
    if (r <= 0)
        return r;
    r = ascii_of(ctx, v, k, max, out, n);
    JS_FreeValue(ctx, v);
    *present = r == 0;
    return r;
}

static int sub_bag(JSContext* ctx, JSValueConst o, const char* k, const char* const* keys, int nk, JSValue* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    *out = JS_UNDEFINED;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsObject(v) || JS_IsFunction(ctx, v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "SMPP: option '%s' must be an object", k);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, nk)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    *out = v;
    return 0;
}

static JSValue smpp_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    static const char* const modes[] = { "transmitter", "receiver", "transceiver" };
    static const char* const versions[] = { "3.4", "5.0" };
    static const char* const packs[] = { "unpacked", "packed" };
    static const char* const alphas[] = { "gsm7", "latin1", "ascii" };
    smpp_t* s;
    smpp_cfg_t cfg;
    JSValue tlsv = JS_UNDEFINED, sub = JS_UNDEFINED, hv = JS_UNDEFINED;
    char buf[96], cabuf[4096], snbuf[300];
    size_t n = 0;
    int present = 0, bad = 0, mode = 2, ver = 0, pack = 0, alpha = 0, tls = 1, has_port = 0;
    int64_t i64 = 0;
    char *host = NULL, *ca = NULL, *servername = NULL;
    if (!JS_IsObject(o) || JS_IsFunction(ctx, o))
        return JS_ThrowTypeError(ctx, "SmppClient: expects an options object with host, systemId and password");
    if (dyn_opts_strict(ctx, o, smpp_ctor_keys, (int)countof(smpp_ctor_keys)))
        return JS_EXCEPTION;
    s = (smpp_t*)calloc(1, sizeof *s);
    if (!s)
        return JS_ThrowOutOfMemory(ctx);
    s->ctx = ctx;
    s->rt = JS_GetRuntime(ctx);
    s->refs = 1;
    s->fd = -1;
    s->self = s->conn_p = s->conn_res = s->conn_rej = s->close_p = s->close_res = s->close_rej = s->on_deliver = s->on_close = JS_UNDEFINED;
    s->last_congestion = -1;
    dyn_sb_init(&s->inq[0]);
    dyn_sb_init(&s->inq[1]);
    memset(&cfg, 0, sizeof cfg);
    cfg.pdu_max = 65536;
    cfg.max_segments = 255;
    cfg.reasm_msgs = 256;
    cfg.reasm_bytes = 4u << 20;
    cfg.reasm_ms = 600000;
    s->max_pending = 256;
    if (opt_present(ctx, o, "host", &hv) < 0)
        bad = 1;
    else if (JS_IsUndefined(hv)) {
        JS_ThrowTypeError(ctx, "SmppClient: host is required");
        bad = 1;
    } else {
        char hb[256];
        bad = ascii_of(ctx, hv, "host", 253, hb, &n) != 0 || n == 0;
        if (!bad) {
            host = strdup(hb);
            if (!host)
                JS_ThrowOutOfMemory(ctx);
        } else if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "SmppClient: host must not be empty");
        JS_FreeValue(ctx, hv);
        bad = bad || !host;
    }
    if (!bad && !host)
        bad = 1;
    s->host = host;
    if (!bad && opt_present(ctx, o, "tls", &tlsv) < 0)
        bad = 1;
    if (!bad && !JS_IsUndefined(tlsv)) {
        if (JS_IsBool(tlsv))
            tls = JS_ToBool(ctx, tlsv);
        else if (JS_IsObject(tlsv) && !JS_IsFunction(ctx, tlsv)) {
            JSValue cv, sv;
            if (dyn_opts_strict(ctx, tlsv, smpp_tls_keys, (int)countof(smpp_tls_keys)))
                bad = 1;
            else if (opt_present(ctx, tlsv, "ca", &cv) < 0)
                bad = 1;
            else {
                if (!JS_IsUndefined(cv)) {
                    if (!JS_IsString(cv)) {
                        JS_ThrowTypeError(ctx, "SMPP: tls.ca must be a path string");
                        bad = 1;
                    } else {
                        const char* p = JS_ToCStringLen(ctx, &n, cv);
                        if (!p)
                            bad = 1;
                        else if (n == 0 || n >= sizeof cabuf || memchr(p, 0, n) || dyn_wtf8_has_surrogate(p, n)) {
                            JS_ThrowTypeError(ctx, "SMPP: tls.ca must be a non-empty path without NUL");
                            bad = 1;
                        } else {
                            ca = strdup(p);
                            if (!ca) {
                                JS_ThrowOutOfMemory(ctx);
                                bad = 1;
                            }
                        }
                        if (p)
                            JS_FreeCString(ctx, p);
                    }
                }
                JS_FreeValue(ctx, cv);
                if (!bad && opt_present(ctx, tlsv, "servername", &sv) < 0)
                    bad = 1;
                else if (!bad && !JS_IsUndefined(sv)) {
                    bad = ascii_of(ctx, sv, "tls.servername", 253, snbuf, &n) != 0 || n == 0;
                    if (!bad) {
                        servername = strdup(snbuf);
                        if (!servername) {
                            JS_ThrowOutOfMemory(ctx);
                            bad = 1;
                        }
                    } else if (!JS_HasException(ctx))
                        JS_ThrowTypeError(ctx, "SMPP: tls.servername must not be empty");
                    JS_FreeValue(ctx, sv);
                }
            }
        } else {
            JS_ThrowTypeError(ctx, "SMPP: option 'tls' must be a boolean or { ca, servername }");
            bad = 1;
        }
    }
    JS_FreeValue(ctx, tlsv);
    s->ca = ca;
    s->servername = servername;
    s->tls = tls;
#ifndef CONFIG_TLS
    if (!bad && s->tls) {
        smpp_free(s);
        return dyn_tls_missing(ctx, "SmppClient", "tls");
    }
#endif
    if (!bad && opt_text(ctx, o, "systemId", 15, buf, &n, &present) < 0)
        bad = 1;
    if (!bad && !present) {
        JS_ThrowTypeError(ctx, "SmppClient: systemId is required");
        bad = 1;
    } else if (!bad && n == 0) {
        JS_ThrowRangeError(ctx, "SmppClient: systemId must not be empty");
        bad = 1;
    } else if (!bad)
        s->system_id = strdup(buf);
    if (!bad && opt_text(ctx, o, "password", 8, buf, &n, &present) < 0)
        bad = 1;
    if (!bad && !present) {
        JS_ThrowTypeError(ctx, "SmppClient: password is required (use \"\" when the SMSC wants none)");
        bad = 1;
    } else if (!bad)
        s->password = strdup(buf);
    if (!bad && opt_text(ctx, o, "systemType", 12, buf, &n, &present) < 0)
        bad = 1;
    if (!bad)
        s->system_type = strdup(buf);
    if (!bad && opt_text(ctx, o, "addressRange", 40, buf, &n, &present) < 0)
        bad = 1;
    if (!bad)
        s->address_range = strdup(buf);
    if (!bad && (!s->system_id || !s->password || !s->system_type || !s->address_range)) {
        JS_ThrowOutOfMemory(ctx);
        bad = 1;
    }
    if (!bad && opt_enum(ctx, o, "mode", modes, 3, 2, &mode) < 0)
        bad = 1;
    s->mode = mode == 0 ? MODE_TX : mode == 1 ? MODE_RX : MODE_TRX;
    if (!bad && opt_enum(ctx, o, "version", versions, 2, 0, &ver) < 0)
        bad = 1;
    s->version = ver ? 0x50 : 0x34;
    if (!bad && opt_enum(ctx, o, "gsm7", packs, 2, 0, &pack) < 0)
        bad = 1;
    if (!bad && opt_enum(ctx, o, "smscAlphabet", alphas, 3, 0, &alpha) < 0)
        bad = 1;
    cfg.gsm7_packed = pack;
    cfg.smsc_alphabet = alpha;
    cfg.rx = (s->mode & MODE_RX) != 0;
    if (!bad && opt_int(ctx, o, "addrTon", 0, 0, 255, &i64) < 0)
        bad = 1;
    s->addr_ton = (uint8_t)i64;
    if (!bad && opt_int(ctx, o, "addrNpi", 0, 0, 255, &i64) < 0)
        bad = 1;
    s->addr_npi = (uint8_t)i64;
    if (!bad) {
        JSValue pv;
        int r = opt_present(ctx, o, "port", &pv);
        if (r < 0)
            bad = 1;
        else if (r == 0) {
            if (s->tls) {
                JS_ThrowTypeError(ctx, "SmppClient: port is required with tls (providers use different TLS ports)");
                bad = 1;
            } else
                s->port = 2775;
        } else {
            JS_FreeValue(ctx, pv);
            has_port = 1;
            if (opt_int(ctx, o, "port", 0, 1, 65535, &i64) < 0)
                bad = 1;
            else
                s->port = (uint16_t)i64;
        }
        (void)has_port;
    }
    if (!bad && opt_int(ctx, o, "window", 10, 1, 65536, &i64) < 0)
        bad = 1;
    s->window = (uint32_t)i64;
    if (!bad && opt_int(ctx, o, "maxQueue", 10000, 1, 1000000, &i64) < 0)
        bad = 1;
    s->max_queue = (uint32_t)i64;
    if (!bad && opt_int(ctx, o, "connectTimeoutMs", 10000, 1, 3600000, &i64) < 0)
        bad = 1;
    s->connect_ms = (uint64_t)i64;
    if (!bad && opt_int(ctx, o, "responseTimeoutMs", 30000, 1, 3600000, &i64) < 0)
        bad = 1;
    s->response_ms = (uint64_t)i64;
    if (!bad && opt_int(ctx, o, "enquireLinkMs", 30000, 0, 3600000, &i64) < 0)
        bad = 1;
    s->keepalive_ms = (uint64_t)i64;
    s->throttle_retries = 5;
    s->throttle_base = 100;
    s->throttle_max = 5000;
    if (!bad && sub_bag(ctx, o, "throttle", smpp_throttle_keys, (int)countof(smpp_throttle_keys), &sub) < 0)
        bad = 1;
    if (!bad && JS_IsObject(sub)) {
        if (opt_int(ctx, sub, "retries", 5, 0, 100, &i64) < 0)
            bad = 1;
        s->throttle_retries = (uint32_t)i64;
        if (!bad && opt_int(ctx, sub, "baseMs", 100, 1, 60000, &i64) < 0)
            bad = 1;
        s->throttle_base = (uint64_t)i64;
        if (!bad && opt_int(ctx, sub, "maxMs", 5000, 1, 600000, &i64) < 0)
            bad = 1;
        s->throttle_max = (uint64_t)i64;
        if (!bad && s->throttle_max < s->throttle_base) {
            JS_ThrowRangeError(ctx, "SMPP: throttle.maxMs must be at least throttle.baseMs");
            bad = 1;
        }
    }
    JS_FreeValue(ctx, sub);
    sub = JS_UNDEFINED;
    if (!bad && sub_bag(ctx, o, "limits", smpp_limit_keys, (int)countof(smpp_limit_keys), &sub) < 0)
        bad = 1;
    if (!bad && JS_IsObject(sub)) {
        if (opt_int(ctx, sub, "pduBytes", 65536, 1024, 1048576, &i64) < 0)
            bad = 1;
        cfg.pdu_max = (uint32_t)i64;
        if (!bad && opt_int(ctx, sub, "segments", 255, 1, 255, &i64) < 0)
            bad = 1;
        cfg.max_segments = (uint32_t)i64;
        if (!bad && opt_int(ctx, sub, "pendingDeliveries", 256, 1, 65536, &i64) < 0)
            bad = 1;
        s->max_pending = (uint32_t)i64;
        if (!bad && opt_int(ctx, sub, "reassemblyMessages", 256, 1, 65536, &i64) < 0)
            bad = 1;
        cfg.reasm_msgs = (uint32_t)i64;
        if (!bad && opt_int(ctx, sub, "reassemblyBytes", 4 << 20, 1024, 2147483647, &i64) < 0)
            bad = 1;
        cfg.reasm_bytes = (uint32_t)i64;
        if (!bad && opt_int(ctx, sub, "reassemblyMs", 600000, 1000, 86400000, &i64) < 0)
            bad = 1;
        cfg.reasm_ms = (uint64_t)i64;
    }
    JS_FreeValue(ctx, sub);
    if (!bad) {
        JSValue dv, cv;
        if (opt_present(ctx, o, "onDeliver", &dv) < 0)
            bad = 1;
        else if (!JS_IsUndefined(dv)) {
            if (!JS_IsFunction(ctx, dv) || !(s->mode & MODE_RX)) {
                JS_ThrowTypeError(ctx, !JS_IsFunction(ctx, dv) ? "SMPP: option 'onDeliver' must be a function" : "SMPP: onDeliver needs mode receiver or transceiver");
                JS_FreeValue(ctx, dv);
                bad = 1;
            } else
                s->on_deliver = dv;
        } else if (s->mode & MODE_RX) {
            JS_ThrowTypeError(ctx, "SmppClient: onDeliver is required for mode receiver or transceiver");
            bad = 1;
        }
        if (!bad && opt_present(ctx, o, "onClose", &cv) < 0)
            bad = 1;
        else if (!bad && !JS_IsUndefined(cv)) {
            if (!JS_IsFunction(ctx, cv)) {
                JS_FreeValue(ctx, cv);
                JS_ThrowTypeError(ctx, "SMPP: option 'onClose' must be a function");
                bad = 1;
            } else
                s->on_close = cv;
        }
    }
    if (bad) {
        smpp_eng_init(&s->eng, &cfg);
        s->win = NULL;
        smpp_free(s);
        return JS_EXCEPTION;
    }
    smpp_eng_init(&s->eng, &cfg);
    s->win = smppk_win_new(s->window, s->response_ms);
    if (!s->win || !s->eng.reasm) {
        smpp_free(s);
        return JS_ThrowOutOfMemory(ctx);
    }
    s->ref_ctr = (uint16_t)(dyn_timer_now_ms() * 2654435761u >> 8);
    s->aio = dyn_net_reactor_acquire(ctx);
    if (!s->aio) {
        s->released = 1;
        smpp_free(s);
        return dyn_net_throw_no_reactor(ctx, "SmppClient");
    }
    dyn_net_reactor_weak_hold();
    dyn_net_reactor_release_rt(s->rt);
    if (dyn_net_on_drain(smpp_tick, s) == 0)
        s->hooked = 1;
    return dyn_res_wrap(ctx, new_target, smpp_class_id, s, smpp_dispose);
}

static smpp_t* smpp_this(JSContext* ctx, JSValueConst this_val)
{
    return (smpp_t*)dyn_res_native(ctx, this_val, smpp_class_id);
}

static JSValue settled(JSContext* ctx, int reject, JSValue v)
{
    JSValue p;
    if (JS_IsException(v))
        v = take_exc(ctx, v);
    p = JS_NewPromisePending(ctx);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, v);
        return p;
    }
    if (dyn_settle(ctx, p, v, reject) < 0) {
        JS_FreeValue(ctx, v);
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, v);
    return p;
}

static JSValue reject_with(JSContext* ctx, const char* code, const char* msg)
{
    return settled(ctx, 1, smpp_error(ctx, code, msg, -1, 0));
}

#define THIS(s)                           \
    smpp_t* s = smpp_this(ctx, this_val); \
    if (!s)                               \
    return JS_EXCEPTION

static JSValue run(JSContext* ctx, JSValueConst this_val, smpp_t* s, smpp_cmd_t* c, int need_tx)
{
    JSValue f[2], p;
    const char* code = NULL;
    const char* msg = NULL;
    if (s->st == ST_DEAD || s->closing || s->st == ST_UNBINDING) {
        code = "SMPP_CLOSED";
        msg = "SMPP: the client is closed";
    } else if (s->st == ST_IDLE) {
        code = "SMPP_STATE";
        msg = "SMPP: not connected (call connect() first)";
    } else if (need_tx && !(s->mode & MODE_TX)) {
        code = "SMPP_STATE";
        msg = "SMPP: this client is bound as a receiver and cannot send";
    } else if (s->nqueued >= s->max_queue) {
        code = "SMPP_QUEUE";
        msg = "SMPP: maxQueue commands are already pending";
    }
    if (code) {
        smpp_cmd_free(s->rt, c);
        return reject_with(ctx, code, msg);
    }
    p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p)) {
        smpp_cmd_free(s->rt, c);
        return p;
    }
    c->resolve = f[0];
    c->reject = f[1];
    s->nqueued++;
    smpp_enqueue(s, c, 0);
    smpp_hold(ctx, this_val, s);
    smpp_enter(s);
    smpp_pump(s);
    smpp_leave(s);
    return p;
}

static int bytes_of(JSContext* ctx, JSValueConst v, uint8_t** out, size_t* n, smpp_cmd_t* c)
{
    int k = JS_GetBufferKind(v);
    const uint8_t* p = NULL;
    size_t len = 0;
    uint8_t* d;
    if (k == JS_BUFFER_KIND_BUFFER) {
        p = JS_GetArrayBuffer(ctx, &len, v);
        if (!p && JS_HasException(ctx))
            return -1;
        if (!p && len)
            goto bad;
    } else if (k == JS_BUFFER_KIND_VIEW) {
        size_t off = 0, vl = 0, bpe = 0, bl = 0;
        JSValue b = JS_GetTypedArrayBuffer(ctx, v, &off, &vl, &bpe);
        const uint8_t* base;
        if (JS_IsException(b))
            return -1;
        base = JS_GetArrayBuffer(ctx, &bl, b);
        JS_FreeValue(ctx, b);
        if ((!base && vl) || off + vl > bl)
            goto bad;
        p = base ? base + off : NULL;
        len = vl;
    } else
        goto bad;
    d = (uint8_t*)smpp_cmd_alloc(c, len);
    if (!d) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (len)
        memcpy(d, p, len);
    *out = d;
    *n = len;
    return 0;
bad:
    JS_ThrowTypeError(ctx, "SMPP: expected a Uint8Array or ArrayBuffer");
    return -1;
}

static int set_addr(JSContext* ctx, smpp_cmd_t* c, int slot, int tslot, int nslot, const char* what, const char* p, size_t n, uint8_t ton, uint8_t npi)
{
    char* d = smpp_cmd_dup(c, p, n);
    if (!d) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    c->tmpl.s[slot].p = d;
    c->tmpl.s[slot].n = (uint32_t)n;
    c->tmpl.v[tslot] = ton;
    c->tmpl.v[nslot] = npi;
    (void)what;
    return 0;
}

static int parse_addr(JSContext* ctx, smpp_cmd_t* c, JSValueConst v, const char* what, int slot, int tslot, int nslot, int allow_empty)
{
    char buf[32];
    size_t n = 0;
    if (JS_IsString(v)) {
        const char* out;
        size_t on;
        uint8_t ton, npi;
        char big[40];
        if (ascii_of(ctx, v, what, 21, big, &n))
            return -1;
        if (!smppk_addr_classify(big, n, &ton, &npi, &out, &on) || (n == 0 && !allow_empty) || on > 20) {
            JS_ThrowRangeError(ctx, "SMPP: %s must be \"+digits\", digits or at most 20 printable characters", what);
            return -1;
        }
        return set_addr(ctx, c, slot, tslot, nslot, what, out, on, ton, npi);
    }
    if (JS_IsObject(v) && !JS_IsFunction(ctx, v)) {
        int64_t ton = 0, npi = 1;
        JSValue av;
        int present;
        if (dyn_opts_strict(ctx, v, smpp_addr_keys, (int)countof(smpp_addr_keys)))
            return -1;
        if (opt_present(ctx, v, "addr", &av) < 0)
            return -1;
        if (JS_IsUndefined(av)) {
            JS_ThrowTypeError(ctx, "SMPP: %s.addr is required", what);
            return -1;
        }
        present = ascii_of(ctx, av, what, 20, buf, &n);
        JS_FreeValue(ctx, av);
        if (present)
            return -1;
        if (n == 0 && !allow_empty) {
            JS_ThrowRangeError(ctx, "SMPP: %s.addr must not be empty", what);
            return -1;
        }
        if (opt_int(ctx, v, "ton", 0, 0, 255, &ton) < 0 || opt_int(ctx, v, "npi", 1, 0, 255, &npi) < 0)
            return -1;
        return set_addr(ctx, c, slot, tslot, nslot, what, buf, n, (uint8_t)ton, (uint8_t)npi);
    }
    JS_ThrowTypeError(ctx, "SMPP: %s must be a string or { addr, ton, npi }", what);
    return -1;
}

static int parse_time(JSContext* ctx, smpp_cmd_t* c, JSValueConst o, const char* abs_key, const char* rel_key, int slot)
{
    JSValue v;
    int r;
    char t[17];
    if (abs_key) {
        r = opt_present(ctx, o, abs_key, &v);
        if (r < 0)
            return -1;
        if (r > 0) {
            double d;
            if (!JS_IsNumber(v) && !JS_IsObject(v)) {
                JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "SMPP: %s must be a Date or a number of milliseconds since the epoch", abs_key);
                return -1;
            }
            r = JS_ToFloat64(ctx, &d, v);
            JS_FreeValue(ctx, v);
            if (r < 0)
                return -1;
            if (!(d >= 946684800000.0 && d < 4102444800000.0) || smppk_time_absolute(t, (int64_t)d) != 0) {
                JS_ThrowRangeError(ctx, "SMPP: %s must be between 2000-01-01 and 2099-12-31 UTC", abs_key);
                return -1;
            }
            return set_addr(ctx, c, slot, SV_COUNT - 1, SV_COUNT - 1, "time", t, 16, c->tmpl.v[SV_COUNT - 1], c->tmpl.v[SV_COUNT - 1]);
        }
    }
    if (rel_key) {
        int64_t ms;
        r = opt_present(ctx, o, rel_key, &v);
        if (r < 0)
            return -1;
        if (r > 0) {
            JS_FreeValue(ctx, v);
            if (opt_int(ctx, o, rel_key, 0, 1000, 2678400000LL, &ms) < 0)
                return -1;
            if (smppk_time_relative(t, (uint64_t)ms) != 0) {
                JS_ThrowRangeError(ctx, "SMPP: %s out of range", rel_key);
                return -1;
            }
            return set_addr(ctx, c, slot, SV_COUNT - 1, SV_COUNT - 1, "time", t, 16, c->tmpl.v[SV_COUNT - 1], c->tmpl.v[SV_COUNT - 1]);
        }
    }
    return 0;
}

static JSValue arr_at(JSContext* ctx, JSValueConst arr, uint32_t i)
{
    JSValue* a;
    uint32_t n;
    if (JS_GetFastArray(ctx, arr, &a, &n) && i < n)
        return JS_DupValue(ctx, a[i]);
    return JS_GetPropertyUint32(ctx, arr, i);
}

static int parse_tlvs(JSContext* ctx, smpp_cmd_t* c, JSValueConst o, int reserve_managed)
{
    JSValue arr;
    uint32_t n = 0, i;
    int r = opt_present(ctx, o, "tlvs", &arr), rc = 0;
    if (r <= 0)
        return r;
    if (!JS_IsArray(ctx, arr)) {
        JS_FreeValue(ctx, arr);
        JS_ThrowTypeError(ctx, "SMPP: option 'tlvs' must be an array of { tag, value }");
        return -1;
    }
    if (dyn_js_len_u32(ctx, arr, &n)) {
        JS_FreeValue(ctx, arr);
        return -1;
    }
    if (n > SMPP_TLV_USER_MAX) {
        JS_FreeValue(ctx, arr);
        JS_ThrowRangeError(ctx, "SMPP: tlvs holds at most %u entries", SMPP_TLV_USER_MAX);
        return -1;
    }
    c->utlv = (smppk_tlv_t*)smpp_cmd_alloc(c, (n ? n : 1) * sizeof *c->utlv);
    if (!c->utlv) {
        JS_FreeValue(ctx, arr);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < n && !rc; i++) {
        JSValue e = arr_at(ctx, arr, i), tv, vv;
        int64_t tag = 0;
        uint8_t* data = NULL;
        size_t dn = 0;
        if (JS_IsException(e)) {
            rc = -1;
            break;
        }
        if (!JS_IsObject(e) || JS_IsFunction(ctx, e) || dyn_opts_strict(ctx, e, smpp_tlv_keys, 2)) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "SMPP: each tlvs entry must be { tag, value }");
            JS_FreeValue(ctx, e);
            rc = -1;
            break;
        }
        if (opt_int(ctx, e, "tag", -1, 1, 65535, &tag) < 0 || tag < 0) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "SMPP: tlvs[].tag is required");
            JS_FreeValue(ctx, e);
            rc = -1;
            break;
        }
        if (reserve_managed && (tag == SMPPK_TLV_MESSAGE_PAYLOAD || tag == SMPPK_TLV_SAR_MSG_REF_NUM || tag == SMPPK_TLV_SAR_TOTAL_SEGMENTS || tag == SMPPK_TLV_SAR_SEGMENT_SEQNUM)) {
            JS_FreeValue(ctx, e);
            JS_ThrowRangeError(ctx, "SMPP: tlv 0x%04X is managed by the client (use concat)", (unsigned)tag);
            rc = -1;
            break;
        }
        tv = JS_UNDEFINED;
        if (opt_present(ctx, e, "value", &vv) <= 0) {
            JS_FreeValue(ctx, e);
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "SMPP: tlvs[].value is required");
            rc = -1;
            break;
        }
        (void)tv;
        if (JS_IsString(vv)) {
            size_t l;
            const char* p = JS_ToCStringLen(ctx, &l, vv);
            if (!p)
                rc = -1;
            else if (dyn_wtf8_has_surrogate(p, l)) {
                JS_ThrowTypeError(ctx, "SMPP: tlvs[].value has a lone surrogate");
                rc = -1;
            } else {
                data = (uint8_t*)smpp_cmd_alloc(c, l);
                if (!data) {
                    JS_ThrowOutOfMemory(ctx);
                    rc = -1;
                } else {
                    memcpy(data, p, l);
                    dn = l;
                }
            }
            if (p)
                JS_FreeCString(ctx, p);
        } else if (bytes_of(ctx, vv, &data, &dn, c))
            rc = -1;
        JS_FreeValue(ctx, vv);
        JS_FreeValue(ctx, e);
        if (!rc && dn > SMPP_TLV_VALUE_MAX) {
            JS_ThrowRangeError(ctx, "SMPP: tlvs[].value is over %u octets", SMPP_TLV_VALUE_MAX);
            rc = -1;
        }
        if (!rc) {
            c->utlv[i].tag = (uint16_t)tag;
            c->utlv[i].len = (uint16_t)dn;
            c->utlv[i].p = data;
            c->nutlv = i + 1;
        }
    }
    JS_FreeValue(ctx, arr);
    return rc;
}

static int parse_dests(JSContext* ctx, smpp_cmd_t* c, JSValueConst v)
{
    uint32_t n = 0, i;
    smppk_dest_t* d;
    if (!JS_IsArray(ctx, v)) {
        JS_ThrowTypeError(ctx, "SMPP: submitMulti.to must be an array of addresses");
        return -1;
    }
    if (dyn_js_len_u32(ctx, v, &n))
        return -1;
    if (n < 1 || n > SMPPK_MAX_DESTS) {
        JS_ThrowRangeError(ctx, "SMPP: submitMulti.to holds 1..%u destinations", SMPPK_MAX_DESTS);
        return -1;
    }
    d = (smppk_dest_t*)smpp_cmd_alloc(c, n * sizeof *d);
    if (!d) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memset(d, 0, n * sizeof *d);
    c->tmpl.dests = d;
    for (i = 0; i < n; i++) {
        JSValue e = arr_at(ctx, v, i);
        int rc = 0;
        char buf[24];
        size_t bn = 0;
        if (JS_IsException(e))
            return -1;
        if (JS_IsObject(e) && !JS_IsFunction(ctx, e)) {
            JSValue dl;
            if (dyn_opts_strict(ctx, e, smpp_dest_keys, (int)countof(smpp_dest_keys))) {
                JS_FreeValue(ctx, e);
                return -1;
            }
            if (opt_present(ctx, e, "dl", &dl) < 0) {
                JS_FreeValue(ctx, e);
                return -1;
            }
            if (!JS_IsUndefined(dl)) {
                rc = ascii_of(ctx, dl, "distribution list name", 20, buf, &bn);
                JS_FreeValue(ctx, dl);
                if (!rc && bn == 0) {
                    JS_ThrowRangeError(ctx, "SMPP: a distribution list name must not be empty");
                    rc = -1;
                }
                if (!rc) {
                    char* dd = smpp_cmd_dup(c, buf, bn);
                    if (!dd) {
                        JS_ThrowOutOfMemory(ctx);
                        rc = -1;
                    } else {
                        d[i].flag = 2;
                        d[i].addr.p = dd;
                        d[i].addr.n = (uint32_t)bn;
                    }
                }
                JS_FreeValue(ctx, e);
                if (rc)
                    return -1;
                c->tmpl.ndests = i + 1;
                continue;
            }
        }
        {
            smpp_cmd_t tmp;
            memset(&tmp, 0, sizeof tmp);
            rc = parse_addr(ctx, c, e, "to[]", SS_DST, SV_DSTTON, SV_DSTNPI, 0);
            JS_FreeValue(ctx, e);
            if (rc)
                return -1;
            d[i].flag = 1;
            d[i].ton = c->tmpl.v[SV_DSTTON];
            d[i].npi = c->tmpl.v[SV_DSTNPI];
            d[i].addr = c->tmpl.s[SS_DST];
            c->tmpl.ndests = i + 1;
        }
    }
    memset(c->tmpl.v + SV_DSTTON, 0, 2);
    memset(&c->tmpl.s[SS_DST], 0, sizeof c->tmpl.s[SS_DST]);
    return 0;
}

static int parse_submit(JSContext* ctx, smpp_t* s, smpp_cmd_t* c, JSValueConst o, int multi)
{
    static const char* const encs[] = { "auto", "gsm7", "ucs2", "latin1", "ascii" };
    static const char* const concats[] = { "udh", "sar", "payload" };
    static const char* const modes[] = { "default", "datagram", "forward", "storeForward" };
    JSValue v, tv, dv;
    char buf[32];
    size_t n = 0;
    int64_t i64 = 0;
    int present = 0, e = 0, b = 0;
    if (!JS_IsObject(o) || JS_IsFunction(ctx, o)) {
        JS_ThrowTypeError(ctx, "SmppClient.%s: expects { from, to, text | data }", multi ? "submitMulti" : "submit");
        return -1;
    }
    if (dyn_opts_strict(ctx, o, smpp_submit_keys, (int)countof(smpp_submit_keys)))
        return -1;
    c->tmpl.id = multi ? SMPPK_SUBMIT_MULTI : SMPPK_SUBMIT_SM;
    if (opt_present(ctx, o, "from", &v) < 0)
        return -1;
    if (JS_IsUndefined(v)) {
        JS_ThrowTypeError(ctx, "SMPP: from is required");
        return -1;
    }
    e = parse_addr(ctx, c, v, "from", SS_SRC, SV_SRCTON, SV_SRCNPI, 1);
    JS_FreeValue(ctx, v);
    if (e)
        return -1;
    if (opt_present(ctx, o, "to", &v) < 0)
        return -1;
    if (JS_IsUndefined(v)) {
        JS_ThrowTypeError(ctx, "SMPP: to is required");
        return -1;
    }
    e = multi ? parse_dests(ctx, c, v) : parse_addr(ctx, c, v, "to", SS_DST, SV_DSTTON, SV_DSTNPI, 0);
    JS_FreeValue(ctx, v);
    if (e)
        return -1;
    if (opt_present(ctx, o, "text", &tv) < 0)
        return -1;
    if (opt_present(ctx, o, "data", &dv) < 0) {
        JS_FreeValue(ctx, tv);
        return -1;
    }
    if (JS_IsUndefined(tv) == JS_IsUndefined(dv)) {
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, dv);
        JS_ThrowTypeError(ctx, "SMPP: exactly one of text or data is required");
        return -1;
    }
    if (!JS_IsUndefined(tv)) {
        const char* p;
        size_t l;
        if (!JS_IsString(tv)) {
            JS_FreeValue(ctx, tv);
            JS_ThrowTypeError(ctx, "SMPP: text must be a string");
            return -1;
        }
        p = JS_ToCStringLen(ctx, &l, tv);
        JS_FreeValue(ctx, tv);
        if (!p)
            return -1;
        if (l > SMPP_TEXT_MAX || dyn_wtf8_has_surrogate(p, l)) {
            JS_ThrowTypeError(ctx, l > SMPP_TEXT_MAX ? "SMPP: text is over 262144 UTF-8 octets" : "SMPP: text has a lone surrogate");
            JS_FreeCString(ctx, p);
            return -1;
        }
        c->text = (uint8_t*)smpp_cmd_alloc(c, l);
        if (!c->text) {
            JS_FreeCString(ctx, p);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (l)
            memcpy(c->text, p, l);
        c->text_n = l;
        c->is_text = 1;
        JS_FreeCString(ctx, p);
    } else {
        e = bytes_of(ctx, dv, &c->data, &c->data_n, c);
        JS_FreeValue(ctx, dv);
        if (e)
            return -1;
        if (c->data_n > SMPP_TEXT_MAX) {
            JS_ThrowRangeError(ctx, "SMPP: data is over 262144 octets");
            return -1;
        }
    }
    if (opt_enum(ctx, o, "encoding", encs, 5, 0, &e) < 0)
        return -1;
    if (!c->is_text && e != 0) {
        JS_ThrowTypeError(ctx, "SMPP: encoding applies to text only");
        return -1;
    }
    c->enc_req = e == 0 ? EN_AUTO : e == 1 ? EN_GSM7 : e == 2 ? EN_UCS2 : e == 3 ? EN_LATIN1 : EN_ASCII;
    if (opt_enum(ctx, o, "concat", concats, 3, 0, &e) < 0)
        return -1;
    c->concat = e == 0 ? CC_UDH : e == 1 ? CC_SAR : CC_PAYLOAD;
    if (opt_enum(ctx, o, "mode", modes, 4, 0, &e) < 0)
        return -1;
    c->mode_bits = e;
    if (opt_int(ctx, o, "dataCoding", -1, 0, 255, &i64) < 0)
        return -1;
    c->dc_override = (int)i64;
    if (opt_bool(ctx, o, "udhi", 0, &b) < 0)
        return -1;
    c->udhi = b;
    if (opt_text(ctx, o, "serviceType", 5, buf, &n, &present) < 0)
        return -1;
    if (set_addr(ctx, c, SS_SVC, SV_COUNT - 1, SV_COUNT - 1, "serviceType", buf, n, 0, 0))
        return -1;
    if (opt_int(ctx, o, "priority", 0, 0, 3, &i64) < 0)
        return -1;
    c->tmpl.v[SV_PRIO] = (uint8_t)i64;
    if (opt_int(ctx, o, "protocolId", 0, 0, 255, &i64) < 0)
        return -1;
    c->tmpl.v[SV_PROTO] = (uint8_t)i64;
    if (opt_int(ctx, o, "registeredDelivery", 0, 0, 255, &i64) < 0)
        return -1;
    c->tmpl.v[SV_REGDLV] = (uint8_t)i64;
    if (opt_bool(ctx, o, "replaceIfPresent", 0, &b) < 0)
        return -1;
    c->tmpl.v[SV_REPL] = (uint8_t)b;
    c->tmpl.v[SV_COUNT - 1] = 0;
    if (parse_time(ctx, c, o, "scheduleAt", NULL, SS_SCHED) || parse_time(ctx, c, o, "expiresAt", "validityMs", SS_VALID))
        return -1;
    {
        JSValue a, bv;
        int ra = opt_present(ctx, o, "expiresAt", &a), rb;
        if (ra > 0)
            JS_FreeValue(ctx, a);
        rb = opt_present(ctx, o, "validityMs", &bv);
        if (rb > 0)
            JS_FreeValue(ctx, bv);
        if (ra > 0 && rb > 0) {
            JS_ThrowTypeError(ctx, "SMPP: expiresAt and validityMs are mutually exclusive");
            return -1;
        }
    }
    if (parse_tlvs(ctx, c, o, 1))
        return -1;
    c->ref = (uint16_t)(s->ref_ctr = (uint16_t)(s->ref_ctr + 1));
    return 0;
}

static JSValue m_connect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue f[2], p;
    THIS(s);
    (void)argc;
    (void)argv;
    if (s->st == ST_BOUND && s->bound_ok) {
        JSValue o = JS_NewObject(ctx);
        if (JS_IsException(o) || put(ctx, o, "systemId", JS_NewString(ctx, s->peer_id)) || put(ctx, o, "version", JS_NewString(ctx, s->peer_version >= 0x50 ? "5.0" : "3.4"))) {
            if (!JS_IsException(o))
                JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        return settled(ctx, 0, o);
    }
    if (s->st == ST_DEAD || s->closing || s->st == ST_UNBINDING)
        return reject_with(ctx, "SMPP_CLOSED", "SMPP: the client is closed");
    if (JS_IsObject(s->conn_p))
        return JS_DupValue(ctx, s->conn_p);
    s->conn_p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(s->conn_p)) {
        s->conn_p = JS_UNDEFINED;
        return JS_EXCEPTION;
    }
    s->conn_res = f[0];
    s->conn_rej = f[1];
    smpp_hold(ctx, this_val, s);
    smpp_enter(s);
    p = JS_DupValue(ctx, s->conn_p);
    smpp_open(s);
    smpp_leave(s);
    return p;
}

// Pins the session while a body runs user code: a getter may dispose the client, which frees it at cb_depth 0
static JSValue pinned(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, JSCFunction* body)
{
    JSValue r;
    THIS(s);
    smpp_enter(s);
    r = body(ctx, this_val, argc, argv);
    smpp_leave(s);
    return r;
}

static JSValue submit_common(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int multi)
{
    smpp_cmd_t* c;
    THIS(s);
    c = smpp_cmd_new(multi ? K_MULTI : K_SUBMIT);
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    if (parse_submit(ctx, s, c, argc > 0 ? argv[0] : JS_UNDEFINED, multi)) {
        smpp_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    s = smpp_this(ctx, this_val);
    if (!s) {
        smpp_cmd_free(JS_GetRuntime(ctx), c);
        return JS_EXCEPTION;
    }
    return run(ctx, this_val, s, c, 1);
}

static JSValue submit_one(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return submit_common(ctx, this_val, argc, argv, 0);
}

static JSValue submit_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return submit_common(ctx, this_val, argc, argv, 1);
}

static JSValue m_submit(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return pinned(ctx, this_val, argc, argv, submit_one);
}

static JSValue m_submit_multi(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return pinned(ctx, this_val, argc, argv, submit_many);
}

static int msgid_arg(JSContext* ctx, smpp_cmd_t* c, JSValueConst v, int allow_empty)
{
    char buf[80];
    size_t n = 0;
    if (ascii_of(ctx, v, "messageId", 64, buf, &n))
        return -1;
    if (n == 0 && !allow_empty) {
        JS_ThrowRangeError(ctx, "SMPP: messageId must not be empty");
        return -1;
    }
    return set_addr(ctx, c, SS_MSGID, SV_COUNT - 1, SV_COUNT - 1, "messageId", buf, n, 0, 0);
}

static JSValue query_body(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    smpp_cmd_t* c;
    THIS(s);
    c = smpp_cmd_new(K_QUERY);
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    c->tmpl.id = SMPPK_QUERY_SM;
    if (msgid_arg(ctx, c, argc > 0 ? argv[0] : JS_UNDEFINED, 0) || parse_addr(ctx, c, argc > 1 ? argv[1] : JS_UNDEFINED, "from", SS_SRC, SV_SRCTON, SV_SRCNPI, 1)) {
        smpp_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    s = smpp_this(ctx, this_val);
    if (!s) {
        smpp_cmd_free(JS_GetRuntime(ctx), c);
        return JS_EXCEPTION;
    }
    return run(ctx, this_val, s, c, 1);
}

static JSValue m_query(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return pinned(ctx, this_val, argc, argv, query_body);
}

static JSValue cancel_body(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    smpp_cmd_t* c;
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue v;
    char buf[16];
    size_t n = 0;
    int present = 0, have_id = 0;
    THIS(s);
    c = smpp_cmd_new(K_CANCEL);
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    c->tmpl.id = SMPPK_CANCEL_SM;
    if (!JS_IsObject(o) || JS_IsFunction(ctx, o) || dyn_opts_strict(ctx, o, smpp_cancel_keys, (int)countof(smpp_cancel_keys))) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "SmppClient.cancel: expects { messageId } or { from, to, serviceType }");
        goto fail;
    }
    if (opt_present(ctx, o, "messageId", &v) < 0)
        goto fail;
    if (!JS_IsUndefined(v)) {
        have_id = !JS_IsString(v) || 1;
        if (msgid_arg(ctx, c, v, 0)) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        JS_FreeValue(ctx, v);
    }
    if (opt_text(ctx, o, "serviceType", 5, buf, &n, &present) < 0 || set_addr(ctx, c, SS_SVC, SV_COUNT - 1, SV_COUNT - 1, "serviceType", buf, n, 0, 0))
        goto fail;
    if (opt_present(ctx, o, "from", &v) < 0)
        goto fail;
    if (JS_IsUndefined(v)) {
        JS_ThrowTypeError(ctx, "SmppClient.cancel: from is required");
        goto fail;
    }
    present = parse_addr(ctx, c, v, "from", SS_SRC, SV_SRCTON, SV_SRCNPI, 1);
    JS_FreeValue(ctx, v);
    if (present)
        goto fail;
    if (opt_present(ctx, o, "to", &v) < 0)
        goto fail;
    if (JS_IsUndefined(v)) {
        if (!have_id) {
            JS_ThrowTypeError(ctx, "SmppClient.cancel: to is required without messageId");
            goto fail;
        }
    } else {
        present = parse_addr(ctx, c, v, "to", SS_DST, SV_DSTTON, SV_DSTNPI, 1);
        JS_FreeValue(ctx, v);
        if (present)
            goto fail;
    }
    s = smpp_this(ctx, this_val);
    if (!s)
        goto fail;
    return run(ctx, this_val, s, c, 1);
fail:
    smpp_cmd_free(JS_GetRuntime(ctx), c);
    return JS_EXCEPTION;
}

static JSValue m_cancel(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return pinned(ctx, this_val, argc, argv, cancel_body);
}

static JSValue replace_body(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    smpp_cmd_t* c;
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue v;
    int64_t i64 = 0;
    int present = 0;
    const char* p;
    size_t l;
    THIS(s);
    c = smpp_cmd_new(K_REPLACE);
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    c->tmpl.id = SMPPK_REPLACE_SM;
    if (!JS_IsObject(o) || JS_IsFunction(ctx, o) || dyn_opts_strict(ctx, o, smpp_replace_keys, (int)countof(smpp_replace_keys))) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "SmppClient.replace: expects { messageId, from, text }");
        goto fail;
    }
    if (opt_present(ctx, o, "messageId", &v) < 0)
        goto fail;
    if (JS_IsUndefined(v)) {
        JS_ThrowTypeError(ctx, "SmppClient.replace: messageId is required");
        goto fail;
    }
    present = msgid_arg(ctx, c, v, 0);
    JS_FreeValue(ctx, v);
    if (present)
        goto fail;
    if (opt_present(ctx, o, "from", &v) < 0)
        goto fail;
    if (JS_IsUndefined(v)) {
        JS_ThrowTypeError(ctx, "SmppClient.replace: from is required");
        goto fail;
    }
    present = parse_addr(ctx, c, v, "from", SS_SRC, SV_SRCTON, SV_SRCNPI, 1);
    JS_FreeValue(ctx, v);
    if (present)
        goto fail;
    if (opt_present(ctx, o, "text", &v) < 0)
        goto fail;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "SmppClient.replace: text must be a string");
        goto fail;
    }
    p = JS_ToCStringLen(ctx, &l, v);
    JS_FreeValue(ctx, v);
    if (!p)
        goto fail;
    if (l > 1024 || dyn_wtf8_has_surrogate(p, l)) {
        JS_ThrowTypeError(ctx, "SmppClient.replace: text is over 1024 octets or has a lone surrogate");
        JS_FreeCString(ctx, p);
        goto fail;
    }
    c->text = (uint8_t*)smpp_cmd_alloc(c, l);
    if (!c->text) {
        JS_FreeCString(ctx, p);
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    if (l)
        memcpy(c->text, p, l);
    c->text_n = l;
    c->is_text = 1;
    JS_FreeCString(ctx, p);
    if (parse_time(ctx, c, o, "scheduleAt", NULL, SS_SCHED) || parse_time(ctx, c, o, "expiresAt", "validityMs", SS_VALID))
        goto fail;
    if (opt_int(ctx, o, "registeredDelivery", 0, 0, 255, &i64) < 0)
        goto fail;
    c->tmpl.v[SV_REGDLV] = (uint8_t)i64;
    if (opt_int(ctx, o, "defaultMsgId", 0, 0, 255, &i64) < 0)
        goto fail;
    c->tmpl.v[SV_DEFMSG] = (uint8_t)i64;
    c->tmpl.v[SV_COUNT - 1] = 0;
    s = smpp_this(ctx, this_val);
    if (!s)
        goto fail;
    return run(ctx, this_val, s, c, 1);
fail:
    smpp_cmd_free(JS_GetRuntime(ctx), c);
    return JS_EXCEPTION;
}

static JSValue m_replace(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return pinned(ctx, this_val, argc, argv, replace_body);
}

static JSValue m_enquire(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    smpp_cmd_t* c;
    THIS(s);
    (void)argc;
    (void)argv;
    c = smpp_cmd_new(K_ENQUIRE);
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    c->tmpl.id = SMPPK_ENQUIRE_LINK;
    return run(ctx, this_val, s, c, 0);
}

static JSValue m_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue f[2], p;
    DynResource* res = (DynResource*)JS_GetOpaque(this_val, smpp_class_id);
    if (res && (res->closed || !res->native))
        return settled(ctx, 0, JS_UNDEFINED);
    THIS(s);
    (void)argc;
    (void)argv;
    if (JS_IsObject(s->close_p))
        return JS_DupValue(ctx, s->close_p);
    if (s->st == ST_DEAD || s->st == ST_IDLE) {
        s->st = ST_DEAD;
        return settled(ctx, 0, JS_UNDEFINED);
    }
    p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p))
        return p;
    s->close_p = JS_DupValue(ctx, p);
    s->close_res = f[0];
    s->close_rej = f[1];
    smpp_hold(ctx, this_val, s);
    smpp_enter(s);
    smpp_begin_close(s);
    smpp_leave(s);
    return p;
}

static JSValue m_dispose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = (DynResource*)JS_GetOpaque(this_val, smpp_class_id);
    void* native;
    (void)argc;
    (void)argv;
    if (!r)
        return JS_ThrowTypeError(ctx, "not an SmppClient");
    if (r->closed || !r->native)
        return JS_UNDEFINED;
    native = r->native;
    dyn_res_mark_closed(JS_GetRuntime(ctx), this_val, smpp_class_id);
    r->dispose = NULL;
    smpp_dispose(native);
    return JS_UNDEFINED;
}

static JSValue g_closed(JSContext* ctx, JSValueConst this_val)
{
    DynResource* r = (DynResource*)JS_GetOpaque(this_val, smpp_class_id);
    if (!r)
        return JS_ThrowTypeError(ctx, "not an SmppClient");
    return JS_NewBool(ctx, r->closed || !r->native || ((smpp_t*)r->native)->st == ST_DEAD);
}

static JSValue g_state(JSContext* ctx, JSValueConst this_val)
{
    DynResource* r = (DynResource*)JS_GetOpaque(this_val, smpp_class_id);
    static const char* const names[] = { "idle", "connecting", "binding", "bound", "unbinding", "closed" };
    smpp_t* s;
    if (!r)
        return JS_ThrowTypeError(ctx, "not an SmppClient");
    if (r->closed || !r->native)
        return JS_NewString(ctx, "closed");
    s = (smpp_t*)r->native;
    return JS_NewString(ctx, names[s->st]);
}

static JSValue m_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue o;
    uint64_t ev = 0, du = 0, ex = 0;
    THIS(s);
    (void)argc;
    (void)argv;
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (s->eng.reasm && !s->busy)
        smppk_reasm_stats(s->eng.reasm, &ev, &du, &ex);
    if (put(ctx, o, "submitted", JS_NewFloat64(ctx, (double)s->st_submitted)) || put(ctx, o, "responses", JS_NewFloat64(ctx, (double)s->st_responses))
        || put(ctx, o, "delivered", JS_NewFloat64(ctx, (double)s->st_delivered)) || put(ctx, o, "receipts", JS_NewFloat64(ctx, (double)s->st_receipts))
        || put(ctx, o, "throttled", JS_NewFloat64(ctx, (double)s->st_throttled)) || put(ctx, o, "timeouts", JS_NewFloat64(ctx, (double)s->st_timeouts))
        || put(ctx, o, "unmatched", JS_NewFloat64(ctx, (double)s->st_unmatched)) || put(ctx, o, "alerts", JS_NewFloat64(ctx, (double)s->st_alerts))
        || put(ctx, o, "inFlight", JS_NewFloat64(ctx, (double)smppk_win_inflight(s->win))) || put(ctx, o, "pending", JS_NewFloat64(ctx, (double)s->nqueued))
        || put(ctx, o, "bytesIn", JS_NewFloat64(ctx, (double)s->st_bytes_in)) || put(ctx, o, "bytesOut", JS_NewFloat64(ctx, (double)s->st_bytes_out))
        || put(ctx, o, "congestion", s->last_congestion >= 0 ? JS_NewInt32(ctx, s->last_congestion) : JS_NULL) || put(ctx, o, "reassemblyEvicted", JS_NewFloat64(ctx, (double)ev))
        || put(ctx, o, "reassemblyDuplicates", JS_NewFloat64(ctx, (double)du)) || put(ctx, o, "reassemblyExpired", JS_NewFloat64(ctx, (double)ex))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static const JSCFunctionListEntry smpp_proto[] = {
    JS_CFUNC_DEF("connect", 0, m_connect),
    JS_CFUNC_DEF("submit", 1, m_submit),
    JS_CFUNC_DEF("submitMulti", 1, m_submit_multi),
    JS_CFUNC_DEF("query", 2, m_query),
    JS_CFUNC_DEF("cancel", 1, m_cancel),
    JS_CFUNC_DEF("replace", 1, m_replace),
    JS_CFUNC_DEF("enquire", 0, m_enquire),
    JS_CFUNC_DEF("stats", 0, m_stats),
    JS_CFUNC_DEF("close", 0, m_close),
    JS_CFUNC_DEF("[Symbol.asyncDispose]", 0, m_close),
    JS_CFUNC_DEF("dispose", 0, m_dispose),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, m_dispose),
    JS_CGETSET_DEF("closed", g_closed, NULL),
    JS_CGETSET_DEF("state", g_state, NULL),
};

static const JSClassDef smpp_class = {
    "SmppClient",
    .finalizer = smpp_finalizer,
    .gc_mark = smpp_gc_mark,
};

static int smpp_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class(ctx, m, &smpp_class_id, &smpp_class, smpp_proto, countof(smpp_proto), smpp_ctor, "SmppClient") < 0 ? -1 : 0;
}

int js_nat_init_smpp(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:smpp", smpp_register);
    if (!m)
        return -1;
    return JS_AddModuleExport(ctx, m, "SmppClient");
}
#endif
