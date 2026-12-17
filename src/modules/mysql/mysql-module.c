#include "mysql-internal.h"
#include "../../core/dyn-errstr.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MYSQL)

JSClassID dyn_mysql_class_id;
JSClassID mysql_iter_class_id;
JSClassID mysql_err_holder_id;
_Thread_local int mysql_in_final;

static _Thread_local JSClassID mysql_date_cls;

static const char* const mysql_ctor_keys[] = {
    "url",
    "host",
    "path",
    "port",
    "user",
    "password",
    "database",
    "tls",
    "ca",
    "insecure",
    "insecureAuth",
    "raw",
    "bigint",
    "dates",
    "json",
    "statementCacheSize",
    "maxMessageBytes",
    "maxResultBytes",
    "maxPending",
    "queryTimeoutMs",
    "connectTimeoutMs",
};

static const char* const mysql_query_opts_keys[] = {
    "maxRows",
};

static const char* const mysql_iter_opts_keys[] = {
    "batch",
    "maxRows",
};

void mysql_wipe(void* p, size_t n)
{
    volatile unsigned char* v = (volatile unsigned char*)p;
    while (n--)
        *v++ = 0;
}

static void mysql_free_secret_str(char* s)
{
    if (!s)
        return;
    mysql_wipe(s, strlen(s));
    free(s);
}

int mysql_gone(dyn_mysql_t* g)
{
    return g->closing || g->state == MYSQL_ST_DEAD;
}

void mysql_cb_exit(dyn_mysql_t* g)
{
    if (g->cb_depth > 0)
        g->cb_depth--;
    if (g->cb_depth == 0 && g->closing)
        dyn_mysql_teardown(g);
}

static void mysql_client_sweep(JSContext* ctx, JSRuntime* rt, void* opaque);

static JSValue mysql_release_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)argc;
    (void)argv;
    return JS_UNDEFINED;
}

static void mysql_drop_queued(dyn_mysql_t* g)
{
    dyn_mysql_req_t* r;
    if (g->active) {
        r = g->active;
        g->active = NULL;
        g->npending--;
        if (mysql_in_final)
            mysql_req_free_rt(g->rt, r);
        else {
            JSValue err = mysql_make_error(g->ctx, "MySQL: client closed", 0, "08S01", "CLOSED");
            if (JS_IsException(err)) {
                dyn_exc_drop(g->ctx);
                err = JS_UNDEFINED;
            }
            if (r->kind == MYSQL_REQ_CURSOR_OPEN)
                mysql_iter_on_open_done(g, r, err);
            else if (r->kind == MYSQL_REQ_CURSOR_FETCH)
                mysql_iter_on_fetch_done(g, r, err);
            else if (JS_IsFunction(g->ctx, r->reject)) {
                JSValueConst a[1] = { err };
                JSValue res = JS_Call(g->ctx, r->reject, JS_UNDEFINED, 1, a);
                if (JS_IsException(res))
                    dyn_exc_drop(g->ctx);
                JS_FreeValue(g->ctx, res);
                JS_FreeValue(g->ctx, err);
            } else {
                JS_FreeValue(g->ctx, err);
            }
            mysql_req_free(g->ctx, r);
        }
    }
    while (g->qhead) {
        r = g->qhead;
        g->qhead = r->next;
        if (!g->qhead)
            g->qtail = NULL;
        r->next = NULL;
        g->npending--;
        if (mysql_in_final)
            mysql_req_free_rt(g->rt, r);
        else {
            JSValue err = mysql_make_error(g->ctx, "MySQL: client closed", 0, "08S01", "CLOSED");
            if (JS_IsException(err)) {
                dyn_exc_drop(g->ctx);
                err = JS_UNDEFINED;
            }
            if (r->kind == MYSQL_REQ_CURSOR_OPEN)
                mysql_iter_on_open_done(g, r, err);
            else if (r->kind == MYSQL_REQ_CURSOR_FETCH)
                mysql_iter_on_fetch_done(g, r, err);
            else if (JS_IsFunction(g->ctx, r->reject)) {
                JSValueConst a[1] = { err };
                JSValue res = JS_Call(g->ctx, r->reject, JS_UNDEFINED, 1, a);
                if (JS_IsException(res))
                    dyn_exc_drop(g->ctx);
                JS_FreeValue(g->ctx, res);
                JS_FreeValue(g->ctx, err);
            } else {
                JS_FreeValue(g->ctx, err);
            }
            mysql_req_free(g->ctx, r);
        }
    }
}

static void mysql_client_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    dyn_mysql_t* g = (dyn_mysql_t*)opaque;
    JSValue s;
    (void)ctx;
    if (!g)
        return;
    mysql_in_final++;
    mysql_drop_queued(g);
    mysql_in_final--;
    if (!g->self_held)
        return;
    s = g->self;
    g->self = JS_UNDEFINED;
    g->self_held = 0;
    JS_FreeValueRT(rt, s);
}

void mysql_hold(JSContext* ctx, JSValueConst obj, dyn_mysql_t* g)
{
    if (g->self_held)
        return;
    g->self = JS_DupValue(ctx, obj);
    g->self_held = 1;
    JS_AddShutdownSweep(g->rt, mysql_client_sweep, g);
}

void mysql_release_if_idle(dyn_mysql_t* g)
{
    JSValue s;
    if (!g->self_held || g->npending != 0)
        return;
    s = g->self;
    g->self = JS_UNDEFINED;
    g->self_held = 0;
    JS_RemoveShutdownSweep(g->rt, mysql_client_sweep, g);
    if (JS_EnqueueJob(g->ctx, mysql_release_job, 1, (JSValueConst*)&s) < 0) {
        g->self = s;
        g->self_held = 1;
        JS_AddShutdownSweep(g->rt, mysql_client_sweep, g);
        return;
    }
    JS_FreeValue(g->ctx, s);
}

static const char* mysql_errno_name(uint16_t err_no, char buf[32])
{
    switch (err_no) {
    case 1045: return "ER_ACCESS_DENIED_ERROR";
    case 1049: return "ER_BAD_DB_ERROR";
    case 1054: return "ER_BAD_FIELD_ERROR";
    case 1062: return "ER_DUP_ENTRY";
    case 1064: return "ER_PARSE_ERROR";
    case 1146: return "ER_NO_SUCH_TABLE";
    case 1205: return "ER_LOCK_WAIT_TIMEOUT";
    case 1213: return "ER_LOCK_DEADLOCK";
    case 1451: return "ER_ROW_IS_REFERENCED_2";
    case 1452: return "ER_NO_REFERENCED_ROW_2";
    default:
        snprintf(buf, 32u, "ER_%u", (unsigned)err_no);
        return buf;
    }
}

JSValue mysql_make_error(JSContext* ctx, const char* msg, uint16_t err_no,
    const char* sql_state, const char* code)
{
    JSValue err = JS_NewError(ctx);
    JSValue holder, s;
    if (JS_IsException(err))
        return JS_EXCEPTION;
    holder = JS_GetClassProto(ctx, mysql_err_holder_id);
    if (JS_IsObject(holder)) {
        JSValue proto = JS_GetPropertyStr(ctx, holder, "proto");
        if (JS_IsException(proto)) {
            JS_FreeValue(ctx, holder);
            JS_FreeValue(ctx, err);
            return JS_EXCEPTION;
        }
        if (JS_IsObject(proto))
            (void)JS_SetPrototype(ctx, err, proto);
        JS_FreeValue(ctx, proto);
    }
    JS_FreeValue(ctx, holder);
    s = JS_NewString(ctx, msg ? msg : "");
    if (JS_IsException(s)
        || JS_DefinePropertyValueStr(ctx, err, "message", s, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, err, "errno", JS_NewUint32(ctx, err_no), JS_PROP_C_W_E) < 0)
        goto fail;
    s = JS_NewString(ctx, (sql_state && sql_state[0]) ? sql_state : "HY000");
    if (JS_IsException(s)
        || JS_DefinePropertyValueStr(ctx, err, "sqlState", s, JS_PROP_C_W_E) < 0)
        goto fail;
    s = JS_NewString(ctx, (code && code[0]) ? code : "MYSQL_ERROR");
    if (JS_IsException(s)
        || JS_DefinePropertyValueStr(ctx, err, "code", s, JS_PROP_C_W_E) < 0)
        goto fail;
    return err;
fail:
    JS_FreeValue(ctx, err);
    return JS_EXCEPTION;
}

JSValue mysql_make_server_error(JSContext* ctx, const mysqlk_server_err_t* se)
{
    char code_buf[32];
    const char* code = mysql_errno_name(se->code, code_buf);
    char* msg = (char*)malloc(se->message.len + 1u);
    JSValue err;
    if (!msg)
        return JS_ThrowOutOfMemory(ctx);
    if (se->message.len > 0)
        memcpy(msg, se->message.p, se->message.len);
    msg[se->message.len] = '\0';
    err = mysql_make_error(ctx, msg, se->code, se->sqlstate, code);
    free(msg);
    return err;
}

static JSValue mysql_error_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    const char* msg = "";
    const char* state = "HY000";
    const char* code = "MYSQL_ERROR";
    int32_t err_no = 0;
    JSValue err;
    (void)new_target;

    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        msg = JS_ToCString(ctx, argv[0]);
        if (!msg)
            return JS_EXCEPTION;
    }
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (JS_ToInt32(ctx, &err_no, argv[1]) < 0) {
            if (argc > 0 && !JS_IsUndefined(argv[0]))
                JS_FreeCString(ctx, msg);
            return JS_EXCEPTION;
        }
    }
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        state = JS_ToCString(ctx, argv[2]);
        if (!state) {
            if (argc > 0 && !JS_IsUndefined(argv[0]))
                JS_FreeCString(ctx, msg);
            return JS_EXCEPTION;
        }
    }
    if (argc > 3 && !JS_IsUndefined(argv[3])) {
        code = JS_ToCString(ctx, argv[3]);
        if (!code) {
            if (argc > 0 && !JS_IsUndefined(argv[0]))
                JS_FreeCString(ctx, msg);
            if (argc > 2 && !JS_IsUndefined(argv[2]))
                JS_FreeCString(ctx, state);
            return JS_EXCEPTION;
        }
    }
    err = mysql_make_error(ctx, msg, (uint16_t)(err_no > 0 ? err_no : 0), state, code);
    if (argc > 0 && !JS_IsUndefined(argv[0]))
        JS_FreeCString(ctx, msg);
    if (argc > 2 && !JS_IsUndefined(argv[2]))
        JS_FreeCString(ctx, state);
    if (argc > 3 && !JS_IsUndefined(argv[3]))
        JS_FreeCString(ctx, code);
    return err;
}

static const JSClassDef mysql_err_holder_class = {
    "MySQLErrorHolder",
};

static int mysql_register_error(JSContext* ctx, JSModuleDef* m)
{
    JSValue base, errproto, proto, ctor, holder;

    if (dyn_class_ensure(ctx, &mysql_err_holder_id, &mysql_err_holder_class) < 0)
        return -1;
    holder = JS_GetClassProto(ctx, mysql_err_holder_id);
    if (JS_IsObject(holder)) {
        ctor = JS_GetPropertyStr(ctx, holder, "ctor");
        JS_FreeValue(ctx, holder);
        if (JS_IsException(ctor))
            return -1;
        return JS_SetModuleExport(ctx, m, "MySQLError", ctor);
    }
    JS_FreeValue(ctx, holder);
    base = JS_NewError(ctx);
    if (JS_IsException(base))
        return -1;
    errproto = JS_GetPrototype(ctx, base);
    JS_FreeValue(ctx, base);
    if (JS_IsException(errproto))
        return -1;
    proto = JS_NewObjectProto(ctx, errproto);
    JS_FreeValue(ctx, errproto);
    if (JS_IsException(proto))
        return -1;
    if (JS_DefinePropertyValueStr(ctx, proto, "name", JS_NewString(ctx, "MySQLError"),
            JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
        < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_NewCFunction2(ctx, mysql_error_ctor, "MySQLError", 4, JS_CFUNC_constructor_or_func, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    if (JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    holder = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(holder)
        || JS_SetPropertyStr(ctx, holder, "ctor", JS_DupValue(ctx, ctor)) < 0
        || JS_SetPropertyStr(ctx, holder, "proto", JS_DupValue(ctx, proto)) < 0) {
        JS_FreeValue(ctx, holder);
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_FreeValue(ctx, proto);
    JS_SetClassProto(ctx, mysql_err_holder_id, holder);
    return JS_SetModuleExport(ctx, m, "MySQLError", ctor);
}

static void mysql_civil_from_days(int64_t z, int* y, unsigned* m, unsigned* d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    uint64_t doe = (uint64_t)(z - era * 146097);
    uint64_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int64_t yr = (int64_t)yoe + era * 400;
    uint64_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    uint64_t mp = (5u * doy + 2u) / 153u;
    *d = (unsigned)(doy - (153u * mp + 2u) / 5u + 1u);
    *m = (unsigned)(mp + (mp < 10u ? 3u : (unsigned)-9));
    *y = (int)(yr + (*m <= 2u ? 1 : 0));
}

static void mysql_epoch_ms_to_dt(double ms, mysqlk_dt_t* dt)
{
    int64_t total_ms = (int64_t)floor(ms);
    int64_t secs = total_ms >= 0 ? total_ms / 1000LL : (total_ms - 999LL) / 1000LL;
    int64_t rem_ms = total_ms - secs * 1000LL;
    int64_t days = secs >= 0 ? secs / 86400LL : (secs - 86399LL) / 86400LL;
    int64_t rem_s = secs - days * 86400LL;
    int y = 0;
    unsigned m = 0, d = 0;

    memset(dt, 0, sizeof *dt);
    mysql_civil_from_days(days, &y, &m, &d);
    if (y < 0)
        y = 0;
    if (y > 9999)
        y = 9999;
    dt->year = (uint16_t)y;
    dt->month = (uint8_t)m;
    dt->day = (uint8_t)d;
    dt->hour = (uint8_t)(rem_s / 3600LL);
    dt->min = (uint8_t)((rem_s % 3600LL) / 60LL);
    dt->sec = (uint8_t)(rem_s % 60LL);
    dt->usec = (uint32_t)(rem_ms * 1000LL);
}

static JSClassID mysql_get_date_cls(JSContext* ctx)
{
    if (!mysql_date_cls) {
        JSValue d = JS_NewDate(ctx, 0);
        if (!JS_IsException(d)) {
            mysql_date_cls = JS_GetClassID(d);
            JS_FreeValue(ctx, d);
        }
    }
    return mysql_date_cls;
}

int mysql_coerce_params(JSContext* ctx, JSValueConst val,
    dyn_mysql_param_buf_t** out_params, uint16_t* out_n)
{
    int64_t len = 0;
    dyn_mysql_param_buf_t* arr;
    JSClassID date_cls;

    *out_params = NULL;
    *out_n = 0;
    if (JS_IsUndefined(val) || JS_IsNull(val))
        return 0;
    if (!JS_IsArray(ctx, val)) {
        JS_ThrowTypeError(ctx, "MySQL: params must be an array");
        return -1;
    }
    {
        JSValue lv = JS_GetPropertyStr(ctx, val, "length");
        if (JS_IsException(lv))
            return -1;
        if (JS_ToInt64(ctx, &len, lv) < 0) {
            JS_FreeValue(ctx, lv);
            return -1;
        }
        JS_FreeValue(ctx, lv);
    }
    if (len < 0 || len > 65535) {
        JS_ThrowRangeError(ctx, "MySQL: too many parameters (max 65535)");
        return -1;
    }
    if (len == 0)
        return 0;

    arr = (dyn_mysql_param_buf_t*)calloc((size_t)len, sizeof(*arr));
    if (!arr) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    date_cls = mysql_get_date_cls(ctx);

    for (int64_t i = 0; i < len; i++) {
        JSValue v = JS_GetPropertyUint32(ctx, val, (uint32_t)i);
        if (JS_IsException(v))
            goto fail;
        if (JS_IsNull(v) || JS_IsUndefined(v)) {
            arr[i].p.kind = MYSQLK_PARAM_NULL;
            JS_FreeValue(ctx, v);
            continue;
        }
        if (JS_IsBool(v)) {
            arr[i].p.kind = MYSQLK_PARAM_INT64;
            arr[i].p.v.i64 = JS_ToBool(ctx, v) ? 1 : 0;
            JS_FreeValue(ctx, v);
            continue;
        }
        if (JS_IsNumber(v)) {
            double d = 0;
            if (JS_ToFloat64(ctx, &d, v) < 0) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
            JS_FreeValue(ctx, v);
            if (!isfinite(d)) {
                JS_ThrowRangeError(ctx, "MySQL: parameter cannot be NaN or Infinity");
                goto fail;
            }
            if (d >= -9007199254740991.0 && d <= 9007199254740991.0 && trunc(d) == d) {
                arr[i].p.kind = MYSQLK_PARAM_INT64;
                arr[i].p.v.i64 = (int64_t)d;
            } else {
                arr[i].p.kind = MYSQLK_PARAM_DOUBLE;
                arr[i].p.v.f64 = d;
            }
            continue;
        }
        if (JS_IsBigInt(ctx, v)) {
            int64_t iv = 0;
            JSValue back;
            int same;
            if (JS_ToBigInt64(ctx, &iv, v) < 0) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
            back = JS_NewBigInt64(ctx, iv);
            if (JS_IsException(back)) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
            same = JS_StrictEq(ctx, back, v);
            JS_FreeValue(ctx, back);
            if (same) {
                JS_FreeValue(ctx, v);
                arr[i].p.kind = MYSQLK_PARAM_INT64;
                arr[i].p.v.i64 = iv;
                continue;
            }
            back = JS_NewBigUint64(ctx, (uint64_t)iv);
            if (JS_IsException(back)) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
            same = JS_StrictEq(ctx, back, v);
            JS_FreeValue(ctx, back);
            JS_FreeValue(ctx, v);
            if (same) {
                arr[i].p.kind = MYSQLK_PARAM_UINT64;
                arr[i].p.v.u64 = (uint64_t)iv;
                continue;
            }
            JS_ThrowRangeError(ctx, "MySQL: BigInt parameter out of 64-bit range");
            goto fail;
        }
        if (JS_IsString(v)) {
            size_t slen = 0;
            const char* s = JS_ToCStringLen(ctx, &slen, v);
            JS_FreeValue(ctx, v);
            if (!s)
                goto fail;
            uint8_t* cp = (uint8_t*)malloc(slen ? slen : 1u);
            if (!cp) {
                JS_FreeCString(ctx, s);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            if (slen > 0)
                memcpy(cp, s, slen);
            JS_FreeCString(ctx, s);
            arr[i].owned = cp;
            arr[i].p.kind = MYSQLK_PARAM_STRING;
            arr[i].p.v.str.p = cp;
            arr[i].p.v.str.len = slen;
            continue;
        }
        if (JS_IsObject(v) && date_cls && JS_GetClassID(v) == date_cls) {
            double ms = 0;
            if (JS_ToFloat64(ctx, &ms, v) < 0) {
                JS_FreeValue(ctx, v);
                goto fail;
            }
            JS_FreeValue(ctx, v);
            if (!isfinite(ms)) {
                JS_ThrowRangeError(ctx, "MySQL: invalid Date parameter");
                goto fail;
            }
            arr[i].p.kind = MYSQLK_PARAM_DATETIME;
            mysql_epoch_ms_to_dt(ms, &arr[i].p.v.dt);
            continue;
        }
        if (JS_IsObject(v) && JS_GetBufferKind(v) != JS_BUFFER_KIND_NONE) {
            size_t off = 0, blen = 0, bpe = 0, ablen = 0;
            uint8_t* base = NULL;
            JSValue ab = JS_UNDEFINED;
            if (JS_IsSharedArrayBuffer(v)) {
                JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "MySQL: SharedArrayBuffer parameter is not supported");
                goto fail;
            }
            if (JS_GetBufferKind(v) == JS_BUFFER_KIND_BUFFER) {
                base = JS_GetArrayBuffer(ctx, &blen, v);
                off = 0;
            } else {
                ab = JS_GetArrayBufferView(ctx, v, &off, &blen, &bpe);
                if (JS_IsException(ab)) {
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                if (JS_IsSharedArrayBuffer(ab)) {
                    JS_FreeValue(ctx, ab);
                    JS_FreeValue(ctx, v);
                    JS_ThrowTypeError(ctx, "MySQL: SharedArrayBuffer parameter is not supported");
                    goto fail;
                }
                base = JS_GetArrayBuffer(ctx, &ablen, ab);
            }
            if (!base && (blen > 0 || JS_HasException(ctx))) {
                JS_FreeValue(ctx, ab);
                JS_FreeValue(ctx, v);
                goto fail;
            }
            uint8_t* cp = (uint8_t*)malloc(blen ? blen : 1u);
            if (!cp) {
                JS_FreeValue(ctx, ab);
                JS_FreeValue(ctx, v);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            if (blen > 0)
                memcpy(cp, base + off, blen);
            JS_FreeValue(ctx, ab);
            JS_FreeValue(ctx, v);
            arr[i].owned = cp;
            arr[i].p.kind = MYSQLK_PARAM_BLOB;
            arr[i].p.v.str.p = cp;
            arr[i].p.v.str.len = blen;
            continue;
        }
        if (JS_IsFunction(ctx, v) || JS_IsSymbol(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "MySQL: unsupported parameter type");
            goto fail;
        }
        {
            JSValue sv = JS_ToString(ctx, v);
            JS_FreeValue(ctx, v);
            if (JS_IsException(sv))
                goto fail;
            size_t slen = 0;
            const char* s = JS_ToCStringLen(ctx, &slen, sv);
            JS_FreeValue(ctx, sv);
            if (!s)
                goto fail;
            uint8_t* cp = (uint8_t*)malloc(slen ? slen : 1u);
            if (!cp) {
                JS_FreeCString(ctx, s);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            if (slen > 0)
                memcpy(cp, s, slen);
            JS_FreeCString(ctx, s);
            arr[i].owned = cp;
            arr[i].p.kind = MYSQLK_PARAM_STRING;
            arr[i].p.v.str.p = cp;
            arr[i].p.v.str.len = slen;
        }
    }

    *out_params = arr;
    *out_n = (uint16_t)len;
    return 0;

fail:
    mysql_params_free(arr, (uint16_t)len);
    return -1;
}

static dyn_mysql_t* mysql_this(JSContext* ctx, JSValueConst this_val)
{
    return (dyn_mysql_t*)dyn_res_native(ctx, this_val, dyn_mysql_class_id);
}

static int mysql_parse_max_rows_opt(JSContext* ctx, JSValueConst opt, int64_t* out_max)
{
    JSValue v;
    double d;
    *out_max = 0;
    if (JS_IsUndefined(opt))
        return 0;
    if (!JS_IsObject(opt)) {
        JS_ThrowTypeError(ctx, "MySQL: options must be an object");
        return -1;
    }
    if (dyn_opts_strict(ctx, opt, mysql_query_opts_keys, (int)countof(mysql_query_opts_keys)))
        return -1;
    v = JS_GetPropertyStr(ctx, opt, "maxRows");
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "MySQL: maxRows must be a number");
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!isfinite(d) || d < 0 || d > 9007199254740991.0 || trunc(d) != d) {
        JS_ThrowRangeError(ctx, "MySQL: maxRows must be a non-negative integer");
        return -1;
    }
    *out_max = (int64_t)d;
    return 0;
}

static JSValue mysql_submit_sql(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int force_binary)
{
    dyn_mysql_t* g;
    const char* sql;
    size_t sqllen = 0;
    dyn_mysql_param_buf_t* params = NULL;
    uint16_t nparams = 0;
    int64_t max_rows = 0;
    JSValue resolve = JS_UNDEFINED, reject = JS_UNDEFINED, prom;
    dyn_mysql_req_t* r;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "MySQL: sql string is required");
    g = mysql_this(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (!JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MySQL: sql must be a string");
    sql = JS_ToCStringLen(ctx, &sqllen, argv[0]);
    if (!sql)
        return JS_EXCEPTION;
    if (memchr(sql, 0, sqllen)) {
        JS_FreeCString(ctx, sql);
        return JS_ThrowTypeError(ctx, "MySQL: sql contains a NUL byte");
    }

    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (mysql_coerce_params(ctx, argv[1], &params, &nparams) < 0) {
            JS_FreeCString(ctx, sql);
            return JS_EXCEPTION;
        }
    }
    if (argc > 2 && mysql_parse_max_rows_opt(ctx, argv[2], &max_rows) < 0) {
        mysql_params_free(params, nparams);
        JS_FreeCString(ctx, sql);
        return JS_EXCEPTION;
    }

    if (mysql_gone(g)) {
        mysql_params_free(params, nparams);
        JS_FreeCString(ctx, sql);
        JSValue fns[2];
        prom = JS_NewPromiseCapability(ctx, fns);
        if (JS_IsException(prom))
            return JS_EXCEPTION;
        JSValue err = mysql_make_error(ctx, "MySQL: connection is closed", 0, "08S01", "CLOSED");
        if (JS_IsException(err)) {
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            JS_FreeValue(ctx, prom);
            return JS_EXCEPTION;
        }
        JSValueConst a[1] = { err };
        JSValue res = JS_Call(ctx, fns[1], JS_UNDEFINED, 1, a);
        if (JS_IsException(res))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, err);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }

    r = mysql_req_new((force_binary || nparams > 0) ? MYSQL_REQ_EXEC : MYSQL_REQ_QUERY);
    if (!r) {
        mysql_params_free(params, nparams);
        JS_FreeCString(ctx, sql);
        return JS_ThrowOutOfMemory(ctx);
    }
    r->sql = (char*)malloc(sqllen + 1u);
    if (!r->sql) {
        mysql_req_free(ctx, r);
        mysql_params_free(params, nparams);
        JS_FreeCString(ctx, sql);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (sqllen > 0)
        memcpy(r->sql, sql, sqllen);
    r->sql[sqllen] = '\0';
    r->sqllen = sqllen;
    JS_FreeCString(ctx, sql);
    r->params = params;
    r->nparams = nparams;
    r->max_rows = max_rows;

    {
        JSValue fns[2];
        prom = JS_NewPromiseCapability(ctx, fns);
        if (JS_IsException(prom)) {
            mysql_req_free(ctx, r);
            return JS_EXCEPTION;
        }
        resolve = fns[0];
        reject = fns[1];
    }
    r->resolve = resolve;
    r->reject = reject;

    if (mysql_enqueue_req(ctx, this_val, g, r) < 0) {
        JS_FreeValue(ctx, prom);
        return JS_EXCEPTION;
    }
    return prom;
}

static JSValue dyn_mysql_query(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return mysql_submit_sql(ctx, this_val, argc, argv, 0);
}

static JSValue dyn_mysql_execute(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return mysql_submit_sql(ctx, this_val, argc, argv, 1);
}

static JSValue mysql_submit_simple(JSContext* ctx, JSValueConst this_val,
    int kind, const char* sql)
{
    dyn_mysql_t* g = mysql_this(ctx, this_val);
    dyn_mysql_req_t* r;
    JSValue fns[2], prom;

    if (!g)
        return JS_EXCEPTION;
    if (mysql_gone(g)) {
        prom = JS_NewPromiseCapability(ctx, fns);
        if (JS_IsException(prom))
            return JS_EXCEPTION;
        JSValue err = mysql_make_error(ctx, "MySQL: connection is closed", 0, "08S01", "CLOSED");
        if (JS_IsException(err)) {
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            JS_FreeValue(ctx, prom);
            return JS_EXCEPTION;
        }
        JSValueConst a[1] = { err };
        JSValue res = JS_Call(ctx, fns[1], JS_UNDEFINED, 1, a);
        if (JS_IsException(res))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, err);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }
    r = mysql_req_new(kind);
    if (!r)
        return JS_ThrowOutOfMemory(ctx);
    if (sql) {
        size_t n = strlen(sql);
        r->sql = (char*)malloc(n + 1u);
        if (!r->sql) {
            mysql_req_free(ctx, r);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(r->sql, sql, n + 1u);
        r->sqllen = n;
    }
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom)) {
        mysql_req_free(ctx, r);
        return JS_EXCEPTION;
    }
    r->resolve = fns[0];
    r->reject = fns[1];
    if (mysql_enqueue_req(ctx, this_val, g, r) < 0) {
        JS_FreeValue(ctx, prom);
        return JS_EXCEPTION;
    }
    return prom;
}

static JSValue dyn_mysql_ping(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mysql_submit_simple(ctx, this_val, MYSQL_REQ_PING, NULL);
}

static JSValue dyn_mysql_reset(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mysql_submit_simple(ctx, this_val, MYSQL_REQ_RESET, NULL);
}

static JSValue dyn_mysql_begin(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mysql_submit_simple(ctx, this_val, MYSQL_REQ_VOID_SQL, "BEGIN");
}

static JSValue dyn_mysql_commit(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mysql_submit_simple(ctx, this_val, MYSQL_REQ_VOID_SQL, "COMMIT");
}

static JSValue dyn_mysql_rollback(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mysql_submit_simple(ctx, this_val, MYSQL_REQ_VOID_SQL, "ROLLBACK");
}

static int mysql_valid_ident(const char* s, size_t n)
{
    if (n == 0 || n > 64u)
        return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_' || c == '$';
        if (!ok)
            return 0;
    }
    return 1;
}

static JSValue mysql_savepoint_cmd(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, const char* prefix)
{
    const char* name;
    size_t nlen = 0;
    char sql[128];

    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MySQL: savepoint name must be a string");
    name = JS_ToCStringLen(ctx, &nlen, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    if (memchr(name, 0, nlen) || !mysql_valid_ident(name, nlen)) {
        JS_FreeCString(ctx, name);
        return JS_ThrowRangeError(ctx, "MySQL: invalid savepoint identifier");
    }
    snprintf(sql, sizeof sql, "%s `%s`", prefix, name);
    JS_FreeCString(ctx, name);
    return mysql_submit_simple(ctx, this_val, MYSQL_REQ_VOID_SQL, sql);
}

static JSValue dyn_mysql_savepoint(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return mysql_savepoint_cmd(ctx, this_val, argc, argv, "SAVEPOINT");
}

static JSValue dyn_mysql_rollback_to(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return mysql_savepoint_cmd(ctx, this_val, argc, argv, "ROLLBACK TO SAVEPOINT");
}

static JSValue dyn_mysql_release_savepoint(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return mysql_savepoint_cmd(ctx, this_val, argc, argv, "RELEASE SAVEPOINT");
}

static JSValue dyn_mysql_on(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_mysql_t* g;
    const char* ev;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "on(event, handler)");
    ev = dyn_nat_cstring_nonul(ctx, argv[0], "event name");
    if (!ev)
        return JS_EXCEPTION;
    g = mysql_this(ctx, this_val);
    if (!g) {
        JS_FreeCString(ctx, ev);
        return JS_EXCEPTION;
    }
    if (!JS_IsFunction(ctx, argv[1])) {
        JS_FreeCString(ctx, ev);
        return JS_ThrowTypeError(ctx, "MySQL: listener must be a function");
    }
    if (strcmp(ev, "error") == 0) {
        JS_FreeValue(ctx, g->h_error);
        g->h_error = JS_DupValue(ctx, argv[1]);
    } else if (strcmp(ev, "notice") == 0) {
        JS_FreeValue(ctx, g->h_notice);
        g->h_notice = JS_DupValue(ctx, argv[1]);
    } else {
        JS_FreeCString(ctx, ev);
        return JS_ThrowRangeError(ctx, "MySQL: on: want 'error' or 'notice'");
    }
    JS_FreeCString(ctx, ev);
    return JS_DupValue(ctx, this_val);
}

static JSValue dyn_mysql_off(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_mysql_t* g;
    const char* ev;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "off(event, handler?)");
    ev = dyn_nat_cstring_nonul(ctx, argv[0], "event name");
    if (!ev)
        return JS_EXCEPTION;
    g = mysql_this(ctx, this_val);
    if (!g) {
        JS_FreeCString(ctx, ev);
        return JS_EXCEPTION;
    }
    if (strcmp(ev, "error") == 0) {
        if (argc < 2 || JS_IsUndefined(argv[1]) || JS_StrictEq(ctx, g->h_error, argv[1])) {
            JS_FreeValue(ctx, g->h_error);
            g->h_error = JS_UNDEFINED;
        }
    } else if (strcmp(ev, "notice") == 0) {
        if (argc < 2 || JS_IsUndefined(argv[1]) || JS_StrictEq(ctx, g->h_notice, argv[1])) {
            JS_FreeValue(ctx, g->h_notice);
            g->h_notice = JS_UNDEFINED;
        }
    } else {
        JS_FreeCString(ctx, ev);
        return JS_ThrowRangeError(ctx, "MySQL: off: want 'error' or 'notice'");
    }
    JS_FreeCString(ctx, ev);
    return JS_DupValue(ctx, this_val);
}

static JSValue dyn_mysql_get_ready(JSContext* ctx, JSValueConst this_val)
{
    dyn_mysql_t* g = mysql_this(ctx, this_val);
    return g ? JS_NewBool(ctx, g->state == MYSQL_ST_READY) : JS_EXCEPTION;
}

static JSValue dyn_mysql_get_conn_id(JSContext* ctx, JSValueConst this_val)
{
    dyn_mysql_t* g = mysql_this(ctx, this_val);
    return g ? JS_NewUint32(ctx, g->connection_id) : JS_EXCEPTION;
}

static JSValue dyn_mysql_get_server_ver(JSContext* ctx, JSValueConst this_val)
{
    dyn_mysql_t* g = mysql_this(ctx, this_val);
    return g ? JS_NewString(ctx, g->server_version ? g->server_version : "") : JS_EXCEPTION;
}

static JSValue dyn_mysql_get_in_tx(JSContext* ctx, JSValueConst this_val)
{
    dyn_mysql_t* g = mysql_this(ctx, this_val);
    return g ? JS_NewBool(ctx, (g->status_flags & MYSQLK_STATUS_IN_TRANS) != 0) : JS_EXCEPTION;
}

static JSValue dyn_mysql_get_stmt_cache(JSContext* ctx, JSValueConst this_val)
{
    dyn_mysql_t* g = mysql_this(ctx, this_val);
    return g ? JS_NewInt32(ctx, g->nstmts) : JS_EXCEPTION;
}

static JSValue dyn_mysql_get_pending(JSContext* ctx, JSValueConst this_val)
{
    dyn_mysql_t* g = mysql_this(ctx, this_val);
    return g ? JS_NewInt32(ctx, g->npending) : JS_EXCEPTION;
}

/* Async cursor iterator (queryIter) */

static JSValue mysql_iter_result(JSContext* ctx, JSValue val, int done)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, val);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, o, "value", val, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "done", JS_NewBool(ctx, done), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static void mysql_iter_close_stmt(dyn_mysql_iter_t* it)
{
    dyn_mysql_t* g;
    dyn_mysql_req_t* r;

    if (!it->opened || it->stmt_id == 0)
        return;
    g = (dyn_mysql_t*)dyn_res_native(it->ctx, it->conn_obj, dyn_mysql_class_id);
    if (!g) {
        if (JS_HasException(it->ctx))
            dyn_exc_drop(it->ctx);
        it->stmt_id = 0;
        return;
    }
    if (!mysql_gone(g)) {
        r = mysql_req_new(MYSQL_REQ_STMT_CLOSE);
        if (r) {
            r->stmt_id = it->stmt_id;
            if (mysql_enqueue_req(it->ctx, it->conn_obj, g, r) < 0 && JS_HasException(it->ctx))
                dyn_exc_drop(it->ctx);
        }
    }
    it->stmt_id = 0;
}

static void mysql_iter_resolve_waiter(JSContext* ctx, dyn_mysql_waiter_t w, int reject, JSValue val)
{
    JSValue fn;
    if (JS_IsException(val)) {
        dyn_exc_drop(ctx);
        val = JS_UNDEFINED;
        reject = 1;
    }
    fn = reject ? w.reject : w.resolve;
    if (JS_IsFunction(ctx, fn)) {
        JSValueConst a[1] = { val };
        JSValue res = JS_Call(ctx, fn, JS_UNDEFINED, 1, a);
        if (JS_IsException(res))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, res);
    }
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, w.resolve);
    JS_FreeValue(ctx, w.reject);
}

static dyn_mysql_waiter_t mysql_iter_pop_waiter(dyn_mysql_iter_t* it)
{
    dyn_mysql_waiter_t w = it->waiters[it->whead++];
    if (it->whead == it->wtail)
        it->whead = it->wtail = 0;
    return w;
}

void mysql_iter_pump(dyn_mysql_iter_t* it, JSValueConst it_obj)
{
    JSContext* ctx = it->ctx;

    while (it->whead < it->wtail) {
        if (it->waiters[it->whead].is_return) {
            dyn_mysql_waiter_t w = mysql_iter_pop_waiter(it);
            it->closed = 1;
            it->eof = 1;
            mysql_iter_close_stmt(it);
            mysql_iter_resolve_waiter(ctx, w, 0, mysql_iter_result(ctx, JS_UNDEFINED, 1));
            continue;
        }
        if (!JS_IsUndefined(it->error)) {
            JSValue err = it->error;
            dyn_mysql_waiter_t w = mysql_iter_pop_waiter(it);
            it->error = JS_UNDEFINED;
            it->closed = 1;
            it->eof = 1;
            mysql_iter_close_stmt(it);
            mysql_iter_resolve_waiter(ctx, w, 1, err);
            continue;
        }
        if (it->closed) {
            dyn_mysql_waiter_t w = mysql_iter_pop_waiter(it);
            mysql_iter_resolve_waiter(ctx, w, 0, mysql_iter_result(ctx, JS_UNDEFINED, 1));
            continue;
        }
        if (it->max_rows > 0 && it->emitted >= it->max_rows) {
            dyn_mysql_waiter_t w = mysql_iter_pop_waiter(it);
            it->closed = 1;
            it->eof = 1;
            mysql_iter_close_stmt(it);
            mysql_iter_resolve_waiter(ctx, w, 0, mysql_iter_result(ctx, JS_UNDEFINED, 1));
            continue;
        }
        if (it->row_idx < it->row_count) {
            JSValue row = JS_GetPropertyUint32(ctx, it->rows, it->row_idx++);
            dyn_mysql_waiter_t w = mysql_iter_pop_waiter(it);
            if (JS_IsException(row)) {
                if (JS_HasUncatchableException(ctx)) {
                    JS_FreeValue(ctx, w.resolve);
                    JS_FreeValue(ctx, w.reject);
                    it->closed = 1;
                    it->eof = 1;
                    mysql_iter_close_stmt(it);
                    return;
                }
                JSValue err = JS_GetException(ctx);
                it->closed = 1;
                it->eof = 1;
                mysql_iter_close_stmt(it);
                mysql_iter_resolve_waiter(ctx, w, 1, err);
                continue;
            }
            it->emitted++;
            mysql_iter_resolve_waiter(ctx, w, 0, mysql_iter_result(ctx, row, 0));
            continue;
        }
        if (it->eof) {
            dyn_mysql_waiter_t w = mysql_iter_pop_waiter(it);
            it->closed = 1;
            mysql_iter_close_stmt(it);
            mysql_iter_resolve_waiter(ctx, w, 0, mysql_iter_result(ctx, JS_UNDEFINED, 1));
            continue;
        }
        if (it->in_flight)
            return;

        dyn_mysql_t* g = (dyn_mysql_t*)dyn_res_native(ctx, it->conn_obj, dyn_mysql_class_id);
        if (!g || mysql_gone(g)) {
            dyn_mysql_waiter_t w = mysql_iter_pop_waiter(it);
            if (JS_HasException(ctx))
                dyn_exc_drop(ctx);
            it->closed = 1;
            it->eof = 1;
            mysql_iter_resolve_waiter(ctx, w, 1,
                mysql_make_error(ctx, "MySQL: connection is closed", 0, "08S01", "CLOSED"));
            continue;
        }

        if (!it->opened) {
            dyn_mysql_req_t* r = mysql_req_new(MYSQL_REQ_CURSOR_OPEN);
            if (!r) {
                dyn_mysql_waiter_t w = mysql_iter_pop_waiter(it);
                it->closed = 1;
                it->eof = 1;
                mysql_iter_resolve_waiter(ctx, w, 1,
                    mysql_make_error(ctx, "MySQL: out of memory", 0, "HY000", "CONNECTION"));
                continue;
            }
            r->sql = (char*)malloc(it->sqllen + 1u);
            if (!r->sql) {
                dyn_mysql_waiter_t w = mysql_iter_pop_waiter(it);
                mysql_req_free(ctx, r);
                it->closed = 1;
                it->eof = 1;
                mysql_iter_resolve_waiter(ctx, w, 1,
                    mysql_make_error(ctx, "MySQL: out of memory", 0, "HY000", "CONNECTION"));
                continue;
            }
            if (it->sqllen > 0)
                memcpy(r->sql, it->sql, it->sqllen);
            r->sql[it->sqllen] = '\0';
            r->sqllen = it->sqllen;
            r->params = it->params;
            r->nparams = it->nparams;
            it->params = NULL;
            it->nparams = 0;
            r->iter = it;
            r->iter_obj = JS_DupValue(ctx, it_obj);
            it->in_flight = 1;
            if (mysql_enqueue_req(ctx, it->conn_obj, g, r) < 0) {
                it->in_flight = 0;
                if (JS_HasUncatchableException(ctx))
                    return;
                it->error = JS_GetException(ctx);
                continue;
            }
            return;
        } else {
            dyn_mysql_req_t* r = mysql_req_new(MYSQL_REQ_CURSOR_FETCH);
            if (!r) {
                dyn_mysql_waiter_t w = mysql_iter_pop_waiter(it);
                it->closed = 1;
                it->eof = 1;
                mysql_iter_close_stmt(it);
                mysql_iter_resolve_waiter(ctx, w, 1,
                    mysql_make_error(ctx, "MySQL: out of memory", 0, "HY000", "CONNECTION"));
                continue;
            }
            r->stmt_id = it->stmt_id;
            r->fetch_batch = it->batch;
            r->iter = it;
            r->iter_obj = JS_DupValue(ctx, it_obj);
            it->in_flight = 1;
            if (mysql_enqueue_req(ctx, it->conn_obj, g, r) < 0) {
                it->in_flight = 0;
                if (JS_HasUncatchableException(ctx))
                    return;
                it->error = JS_GetException(ctx);
                continue;
            }
            return;
        }
    }
}

void mysql_iter_on_open_done(dyn_mysql_t* g, dyn_mysql_req_t* r, JSValue err)
{
    dyn_mysql_iter_t* it = r->iter;
    JSContext* ctx = g->ctx;
    JSValue it_obj;
    if (!it) {
        JS_FreeValue(ctx, err);
        return;
    }
    it_obj = JS_DupValue(ctx, r->iter_obj);
    it->in_flight = 0;
    if (!JS_IsUndefined(err)) {
        if (r->stmt_id) {
            it->stmt_id = r->stmt_id;
            it->opened = 1;
            mysql_iter_close_stmt(it);
        }
        JS_FreeValue(ctx, it->error);
        it->error = err;
        mysql_iter_pump(it, it_obj);
        JS_FreeValue(ctx, it_obj);
        return;
    }
    it->opened = 1;
    it->stmt_id = r->stmt_id;
    it->col_total = r->col_total;
    it->kcols = r->kcols;
    it->fatom = r->fatom;
    it->tpl = r->tpl;
    r->kcols = NULL;
    r->fatom = NULL;
    r->tpl = NULL;
    r->col_total = 0;
    r->col_seen = 0;

    JS_FreeValue(ctx, it->rows);
    it->rows = r->rows;
    r->rows = JS_UNDEFINED;
    it->row_idx = 0;
    it->row_count = r->rowcount;
    it->eof = r->cursor_eof;

    if (it->closed)
        mysql_iter_close_stmt(it);
    mysql_iter_pump(it, it_obj);
    JS_FreeValue(ctx, it_obj);
}

void mysql_iter_on_fetch_done(dyn_mysql_t* g, dyn_mysql_req_t* r, JSValue err)
{
    dyn_mysql_iter_t* it = r->iter;
    JSContext* ctx = g->ctx;
    JSValue it_obj;
    if (!it) {
        JS_FreeValue(ctx, err);
        return;
    }
    it_obj = JS_DupValue(ctx, r->iter_obj);
    it->in_flight = 0;
    if (!JS_IsUndefined(err)) {
        JS_FreeValue(ctx, it->error);
        it->error = err;
        mysql_iter_pump(it, it_obj);
        JS_FreeValue(ctx, it_obj);
        return;
    }
    JS_FreeValue(ctx, it->rows);
    it->rows = r->rows;
    r->rows = JS_UNDEFINED;
    it->row_idx = 0;
    it->row_count = r->rowcount;
    it->eof = r->cursor_eof;

    if (it->closed)
        mysql_iter_close_stmt(it);
    mysql_iter_pump(it, it_obj);
    JS_FreeValue(ctx, it_obj);
}

static JSValue mysql_iter_enqueue_waiter(JSContext* ctx, JSValueConst this_val, int is_return)
{
    dyn_mysql_iter_t* it = (dyn_mysql_iter_t*)JS_GetOpaque2(ctx, this_val, mysql_iter_class_id);
    JSValue fns[2], prom;

    if (!it)
        return JS_EXCEPTION;
    if (it->wtail == it->wcap) {
        if (it->whead > 0) {
            uint32_t rem = it->wtail - it->whead;
            if (rem > 0)
                memmove(it->waiters, it->waiters + it->whead, (size_t)rem * sizeof(*it->waiters));
            it->whead = 0;
            it->wtail = rem;
        } else {
            uint32_t ncap = it->wcap ? it->wcap * 2u : 4u;
            dyn_mysql_waiter_t* nw = (dyn_mysql_waiter_t*)realloc(it->waiters, (size_t)ncap * sizeof(*nw));
            if (!nw)
                return JS_ThrowOutOfMemory(ctx);
            it->waiters = nw;
            it->wcap = ncap;
        }
    }
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;
    it->waiters[it->wtail].resolve = fns[0];
    it->waiters[it->wtail].reject = fns[1];
    it->waiters[it->wtail].is_return = is_return;
    it->wtail++;
    mysql_iter_pump(it, this_val);
    return prom;
}

static JSValue mysql_iter_next(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mysql_iter_enqueue_waiter(ctx, this_val, 0);
}

static JSValue mysql_iter_return(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mysql_iter_enqueue_waiter(ctx, this_val, 1);
}

static JSValue mysql_iter_throw(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_mysql_iter_t* it = (dyn_mysql_iter_t*)JS_GetOpaque2(ctx, this_val, mysql_iter_class_id);
    JSValue fns[2], prom, err;

    if (!it)
        return JS_EXCEPTION;
    it->closed = 1;
    it->eof = 1;
    mysql_iter_close_stmt(it);
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;
    err = argc > 0 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
    {
        JSValueConst a[1] = { err };
        JSValue r = JS_Call(ctx, fns[1], JS_UNDEFINED, 1, a);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, err);
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    return prom;
}

static JSValue mysql_iter_async_iterator(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static void mysql_iter_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_mysql_iter_t* it = (dyn_mysql_iter_t*)JS_GetOpaque(val, mysql_iter_class_id);
    if (!it)
        return;
    JS_FreeValueRT(rt, it->conn_obj);
    JS_FreeValueRT(rt, it->rows);
    JS_FreeValueRT(rt, it->error);
    for (uint32_t i = it->whead; i < it->wtail; i++) {
        JS_FreeValueRT(rt, it->waiters[i].resolve);
        JS_FreeValueRT(rt, it->waiters[i].reject);
    }
    free(it->waiters);
    if (it->fatom) {
        for (uint16_t i = 0; i < it->col_total; i++)
            JS_FreeAtomRT(rt, it->fatom[i]);
        free(it->fatom);
    }
    if (it->tpl)
        JS_FreeObjectTemplateRT(rt, it->tpl);
    free(it->kcols);
    mysql_params_free(it->params, it->nparams);
    free(it->sql);
    free(it);
}

static void mysql_iter_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_mysql_iter_t* it = (dyn_mysql_iter_t*)JS_GetOpaque(val, mysql_iter_class_id);
    if (!it)
        return;
    JS_MarkValue(rt, it->conn_obj, mark_func);
    JS_MarkValue(rt, it->rows, mark_func);
    JS_MarkValue(rt, it->error, mark_func);
    if (it->tpl)
        JS_MarkObjectTemplate(rt, it->tpl, mark_func);
    for (uint32_t i = it->whead; i < it->wtail; i++) {
        JS_MarkValue(rt, it->waiters[i].resolve, mark_func);
        JS_MarkValue(rt, it->waiters[i].reject, mark_func);
    }
}

static const JSClassDef mysql_iter_class = {
    "MySQLRowStream",
    .finalizer = mysql_iter_finalizer,
    .gc_mark = mysql_iter_gc_mark,
};

static const JSCFunctionListEntry mysql_iter_proto[] = {
    JS_CFUNC_DEF("next", 0, mysql_iter_next),
    JS_CFUNC_DEF("return", 0, mysql_iter_return),
    JS_CFUNC_DEF("throw", 1, mysql_iter_throw),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, mysql_iter_async_iterator),
};

static JSValue dyn_mysql_query_iter(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_mysql_t* g;
    const char* sql;
    size_t sqllen = 0;
    dyn_mysql_param_buf_t* params = NULL;
    uint16_t nparams = 0;
    uint32_t batch = 100u;
    int64_t max_rows = 0;
    dyn_mysql_iter_t* it;
    JSValue obj;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "MySQL: queryIter requires sql string");
    g = mysql_this(ctx, this_val);
    if (!g)
        return JS_EXCEPTION;
    if (!JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MySQL: sql must be a string");
    sql = JS_ToCStringLen(ctx, &sqllen, argv[0]);
    if (!sql)
        return JS_EXCEPTION;
    if (memchr(sql, 0, sqllen)) {
        JS_FreeCString(ctx, sql);
        return JS_ThrowTypeError(ctx, "MySQL: sql contains a NUL byte");
    }

    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (mysql_coerce_params(ctx, argv[1], &params, &nparams) < 0) {
            JS_FreeCString(ctx, sql);
            return JS_EXCEPTION;
        }
    }
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsObject(argv[2])) {
            mysql_params_free(params, nparams);
            JS_FreeCString(ctx, sql);
            return JS_ThrowTypeError(ctx, "MySQL: queryIter options must be an object");
        }
        if (dyn_opts_strict(ctx, argv[2], mysql_iter_opts_keys, (int)countof(mysql_iter_opts_keys))) {
            mysql_params_free(params, nparams);
            JS_FreeCString(ctx, sql);
            return JS_EXCEPTION;
        }
        JSValue bv = JS_GetPropertyStr(ctx, argv[2], "batch");
        if (JS_IsException(bv)) {
            mysql_params_free(params, nparams);
            JS_FreeCString(ctx, sql);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(bv)) {
            double d = 0;
            if (!JS_IsNumber(bv) || JS_ToFloat64(ctx, &d, bv) < 0) {
                JS_FreeValue(ctx, bv);
                mysql_params_free(params, nparams);
                JS_FreeCString(ctx, sql);
                return JS_HasException(ctx) ? JS_EXCEPTION
                                            : JS_ThrowTypeError(ctx, "MySQL: batch must be a number");
            }
            JS_FreeValue(ctx, bv);
            if (!isfinite(d) || d < 1.0 || d > 65535.0 || trunc(d) != d) {
                mysql_params_free(params, nparams);
                JS_FreeCString(ctx, sql);
                return JS_ThrowRangeError(ctx, "MySQL: batch must be 1..65535");
            }
            batch = (uint32_t)d;
        }
        JSValue mv = JS_GetPropertyStr(ctx, argv[2], "maxRows");
        if (JS_IsException(mv)) {
            mysql_params_free(params, nparams);
            JS_FreeCString(ctx, sql);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(mv)) {
            double d = 0;
            if (!JS_IsNumber(mv) || JS_ToFloat64(ctx, &d, mv) < 0) {
                JS_FreeValue(ctx, mv);
                mysql_params_free(params, nparams);
                JS_FreeCString(ctx, sql);
                return JS_HasException(ctx) ? JS_EXCEPTION
                                            : JS_ThrowTypeError(ctx, "MySQL: maxRows must be a number");
            }
            JS_FreeValue(ctx, mv);
            if (!isfinite(d) || d < 0 || d > 9007199254740991.0 || trunc(d) != d) {
                mysql_params_free(params, nparams);
                JS_FreeCString(ctx, sql);
                return JS_ThrowRangeError(ctx, "MySQL: maxRows must be a non-negative integer");
            }
            max_rows = (int64_t)d;
        }
    }

    it = (dyn_mysql_iter_t*)calloc(1, sizeof(*it));
    if (!it) {
        mysql_params_free(params, nparams);
        JS_FreeCString(ctx, sql);
        return JS_ThrowOutOfMemory(ctx);
    }
    it->sql = (char*)malloc(sqllen + 1u);
    if (!it->sql) {
        free(it);
        mysql_params_free(params, nparams);
        JS_FreeCString(ctx, sql);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (sqllen > 0)
        memcpy(it->sql, sql, sqllen);
    it->sql[sqllen] = '\0';
    it->sqllen = sqllen;
    JS_FreeCString(ctx, sql);

    it->ctx = ctx;
    it->rt = JS_GetRuntime(ctx);
    it->conn_obj = JS_DupValue(ctx, this_val);
    it->params = params;
    it->nparams = nparams;
    it->batch = batch;
    it->max_rows = max_rows;
    it->rows = JS_UNDEFINED;
    it->error = JS_UNDEFINED;

    obj = JS_NewObjectClass(ctx, (int)mysql_iter_class_id);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, it->conn_obj);
        mysql_params_free(it->params, it->nparams);
        free(it->sql);
        free(it);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, it);
    return obj;
}

/* Teardown, GC marking, and constructor */

void dyn_mysql_teardown(dyn_mysql_t* g)
{
    mysql_stmt_cache_clear(g);
    if (g->hooked) {
        dyn_net_off_drain(g);
        g->hooked = 0;
    }
    mysql_flush_drop(g);
    if (g->state == MYSQL_ST_READY && g->fd >= 0) {
        static const uint8_t quit_pkt[5] = { 0x01u, 0x00u, 0x00u, 0x00u, MYSQLK_COM_QUIT };
        (void)mysql_flush(g);
        if (dyn_aio_queued(g->aio, g->fd) + sizeof quit_pkt <= MYSQL_OUT_HIGH_WATER)
            (void)dyn_aio_send(g->aio, g->fd, quit_pkt, sizeof quit_pkt, 0, NULL, NULL);
    }
    if (g->state != MYSQL_ST_DEAD) {
        g->state = MYSQL_ST_DEAD;
        mysql_drop_queued(g);
    }
    if (g->aio && !g->released) {
        if (g->fd >= 0) {
            dyn_aio_close(g->aio, g->fd);
            g->fd = -1;
        }
        g->released = 1;
        dyn_net_reactor_release_rt(g->rt);
    }
    if (g->self_held) {
        JSValue s = g->self;
        g->self = JS_UNDEFINED;
        g->self_held = 0;
        JS_RemoveShutdownSweep(g->rt, mysql_client_sweep, g);
        JS_FreeValueRT(g->rt, s);
    }
    JS_FreeValueRT(g->rt, g->h_error);
    JS_FreeValueRT(g->rt, g->h_notice);
    if (g->pass) {
        mysql_wipe(g->pass, strlen(g->pass));
        free(g->pass);
    }
    mysql_wipe(g->scramble, sizeof g->scramble);
    free(g->host);
    free(g->path);
    free(g->user);
    free(g->database);
    free(g->server_version);
    free(g->rbuf);
    mysqlk_reasm_free(&g->reasm);
    if (g->obuf_sensitive && g->obuf.p && g->obuf.cap > 0) {
        mysql_wipe(g->obuf.p, g->obuf.cap);
        g->obuf_sensitive = 0;
    }
    mysqlk_buf_free(&g->obuf);
#ifdef CONFIG_TLS
    if (g->tls_ctx)
        dyn_tls_ctx_free(g->tls_ctx);
    free(g->tls_ca);
#endif
    memset(g, 0, sizeof(*g));
    free(g);
}

static void dyn_mysql_dispose(void* native)
{
    dyn_mysql_t* g = (dyn_mysql_t*)native;
    if (!g)
        return;
    if (g->cb_depth > 0) {
        g->closing = 1;
        return;
    }
    dyn_mysql_teardown(g);
}

static void dyn_mysql_finalizer(JSRuntime* rt, JSValue val)
{
    mysql_in_final++;
    dyn_res_finalizer(rt, val);
    mysql_in_final--;
}

static void mysql_mark_req(JSRuntime* rt, dyn_mysql_req_t* r, JS_MarkFunc* mark_func)
{
    if (!r)
        return;
    JS_MarkValue(rt, r->resolve, mark_func);
    JS_MarkValue(rt, r->reject, mark_func);
    JS_MarkValue(rt, r->rows, mark_func);
    JS_MarkValue(rt, r->fields, mark_func);
    JS_MarkValue(rt, r->error, mark_func);
    JS_MarkValue(rt, r->iter_obj, mark_func);
    if (r->tpl)
        JS_MarkObjectTemplate(rt, r->tpl, mark_func);
}

static void dyn_mysql_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    DynResource* res = (DynResource*)JS_GetOpaque(val, dyn_mysql_class_id);
    dyn_mysql_t* g;

    if (!res || !res->native)
        return;
    g = (dyn_mysql_t*)res->native;
    JS_MarkValue(rt, g->h_error, mark_func);
    JS_MarkValue(rt, g->h_notice, mark_func);
    mysql_mark_req(rt, g->active, mark_func);
    for (dyn_mysql_req_t* r = g->qhead; r; r = r->next)
        mysql_mark_req(rt, r, mark_func);
}

static int mysql_opt_str(JSContext* ctx, JSValueConst o, const char* k, char** out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    const char* s;
    size_t n = 0;
    *out = NULL;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "MySQL: %s must be a string", k);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (memchr(s, 0, n)) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "MySQL: %s contains a NUL byte", k);
        return -1;
    }
    *out = (char*)malloc(n + 1u);
    if (!*out) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (n > 0)
        memcpy(*out, s, n);
    (*out)[n] = '\0';
    JS_FreeCString(ctx, s);
    return 0;
}

static int mysql_opt_bool(JSContext* ctx, JSValueConst o, const char* k, int* out, int* seen)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (seen)
        *seen = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "MySQL: %s must be a boolean", k);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    if (seen)
        *seen = 1;
    return 0;
}

static int mysql_opt_int(JSContext* ctx, JSValueConst o, const char* k, int* out, int* seen)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    double d = 0;
    if (seen)
        *seen = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "MySQL: %s must be a number", k);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!isfinite(d) || d < (double)INT_MIN || d > (double)INT_MAX || trunc(d) != d) {
        JS_ThrowRangeError(ctx, "MySQL: %s must be a 32-bit integer", k);
        return -1;
    }
    *out = (int)d;
    if (seen)
        *seen = 1;
    return 0;
}

static int mysql_opt_enum(JSContext* ctx, JSValueConst o, const char* key,
    const char* const* names, int n, const char* msg, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, key);
    const char* s;
    size_t sl = 0;
    int i;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s", msg);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &sl, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    for (i = 0; i < n; i++) {
        if (sl == strlen(names[i]) && memcmp(s, names[i], sl) == 0)
            break;
    }
    JS_FreeCString(ctx, s);
    if (i == n) {
        JS_ThrowTypeError(ctx, "%s", msg);
        return -1;
    }
    *out = i;
    return 0;
}

static JSValue dyn_mysql_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    dyn_mysql_t* g;
    JSValueConst opt = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst url_arg = JS_UNDEFINED;
    char* url_str = NULL;
    int port_seen = 0, tls_seen = 0, ct_seen = 0;
    int pi = 0, sc = 0, mm = 0, mr = 0, mp = 0, qt = 0, ct = 0;
    int sc_seen = 0, mm_seen = 0, mr_seen = 0, mp_seen = 0, qt_seen = 0;
    static const char* const dates_vals[2] = { "string", "date" };
    static const char* const json_vals[2] = { "string", "parse" };

    if (argc > 0 && JS_IsString(argv[0])) {
        url_arg = argv[0];
        opt = argc > 1 ? argv[1] : JS_UNDEFINED;
        if (!JS_IsUndefined(opt) && !JS_IsObject(opt))
            return JS_ThrowTypeError(ctx, "MySQL: expects an options object after url");
    } else if (argc > 0 && !JS_IsUndefined(opt) && !JS_IsObject(opt)) {
        return JS_ThrowTypeError(ctx, "MySQL: expects an options object or url");
    }

    g = (dyn_mysql_t*)calloc(1, sizeof(*g));
    if (!g)
        return JS_ThrowOutOfMemory(ctx);
    g->ctx = ctx;
    g->rt = JS_GetRuntime(ctx);
    g->fd = -1;
    g->state = MYSQL_ST_CONNECTING;
    g->port = MYSQLK_DEFAULT_PORT;
    g->json_parse = 1;
    g->dates_native = 0;
    g->maxmsg = MYSQL_DEFAULT_MAXMSG;
    g->max_result = MYSQL_DEFAULT_MAXRES;
    g->maxpending = MYSQL_DEFAULT_MAXPEND;
    g->stmt_cache_max = MYSQL_DEFAULT_STMT_CACHE;
    g->connect_timeout_ms = MYSQL_DEFAULT_CONNECT_MS;
    g->h_error = JS_UNDEFINED;
    g->h_notice = JS_UNDEFINED;
    g->self = JS_UNDEFINED;
    mysqlk_buf_init(&g->obuf);
    mysqlk_reasm_init(&g->reasm, g->maxmsg);

    if (!JS_IsUndefined(url_arg)) {
        size_t ulen = 0;
        const char* s = JS_ToCStringLen(ctx, &ulen, url_arg);
        if (!s) {
            dyn_mysql_dispose(g);
            return JS_EXCEPTION;
        }
        if (memchr(s, 0, ulen)) {
            JS_FreeCString(ctx, s);
            dyn_mysql_dispose(g);
            return JS_ThrowTypeError(ctx, "MySQL: url contains a NUL byte");
        }
        url_str = (char*)malloc(ulen + 1u);
        if (!url_str) {
            JS_FreeCString(ctx, s);
            dyn_mysql_dispose(g);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(url_str, s, ulen + 1u);
        JS_FreeCString(ctx, s);
    }

    if (JS_IsObject(opt)) {
        char* opt_url = NULL;
        if (dyn_opts_strict(ctx, opt, mysql_ctor_keys, (int)countof(mysql_ctor_keys))) {
            mysql_free_secret_str(url_str);
            dyn_mysql_dispose(g);
            return JS_EXCEPTION;
        }
        if (mysql_opt_str(ctx, opt, "url", &opt_url) < 0) {
            mysql_free_secret_str(url_str);
            dyn_mysql_dispose(g);
            return JS_EXCEPTION;
        }
        if (opt_url && url_str) {
            mysql_free_secret_str(opt_url);
            mysql_free_secret_str(url_str);
            dyn_mysql_dispose(g);
            return JS_ThrowTypeError(ctx, "MySQL: url given twice");
        }
        if (opt_url)
            url_str = opt_url;

        if (mysql_opt_str(ctx, opt, "host", &g->host) < 0
            || mysql_opt_str(ctx, opt, "path", &g->path) < 0
            || mysql_opt_str(ctx, opt, "user", &g->user) < 0
            || mysql_opt_str(ctx, opt, "password", &g->pass) < 0
            || mysql_opt_str(ctx, opt, "database", &g->database) < 0) {
            mysql_free_secret_str(url_str);
            dyn_mysql_dispose(g);
            return JS_EXCEPTION;
        }
#ifdef CONFIG_TLS
        if (mysql_opt_str(ctx, opt, "ca", &g->tls_ca) < 0) {
            mysql_free_secret_str(url_str);
            dyn_mysql_dispose(g);
            return JS_EXCEPTION;
        }
#else
        {
            char* ca = NULL;
            if (mysql_opt_str(ctx, opt, "ca", &ca) < 0) {
                mysql_free_secret_str(url_str);
                dyn_mysql_dispose(g);
                return JS_EXCEPTION;
            }
            if (ca) {
                free(ca);
                mysql_free_secret_str(url_str);
                dyn_mysql_dispose(g);
                return JS_ThrowTypeError(ctx, "MySQL: ca requires tls: true");
            }
        }
#endif
        if (mysql_opt_bool(ctx, opt, "tls", &g->use_tls, &tls_seen) < 0
            || mysql_opt_bool(ctx, opt, "insecure", &g->insecure, NULL) < 0
            || mysql_opt_bool(ctx, opt, "insecureAuth", &g->insecure_auth, NULL) < 0
            || mysql_opt_bool(ctx, opt, "raw", &g->raw, NULL) < 0
            || mysql_opt_bool(ctx, opt, "bigint", &g->bigint_mode, NULL) < 0
            || mysql_opt_enum(ctx, opt, "dates", dates_vals, 2,
                "MySQL: dates must be 'string' or 'date'", &g->dates_native)
                < 0
            || mysql_opt_enum(ctx, opt, "json", json_vals, 2,
                "MySQL: json must be 'string' or 'parse'", &g->json_parse)
                < 0
            || mysql_opt_int(ctx, opt, "port", &pi, &port_seen) < 0
            || mysql_opt_int(ctx, opt, "statementCacheSize", &sc, &sc_seen) < 0
            || mysql_opt_int(ctx, opt, "maxMessageBytes", &mm, &mm_seen) < 0
            || mysql_opt_int(ctx, opt, "maxResultBytes", &mr, &mr_seen) < 0
            || mysql_opt_int(ctx, opt, "maxPending", &mp, &mp_seen) < 0
            || mysql_opt_int(ctx, opt, "queryTimeoutMs", &qt, &qt_seen) < 0
            || mysql_opt_int(ctx, opt, "connectTimeoutMs", &ct, &ct_seen) < 0) {
            mysql_free_secret_str(url_str);
            dyn_mysql_dispose(g);
            return JS_EXCEPTION;
        }
    }

    if (url_str) {
        mysqlk_uri_t uri;
        mysqlk_err_t rc = mysqlk_parse_uri(url_str, &uri);
        mysql_free_secret_str(url_str);
        if (rc != MYSQLK_OK) {
            dyn_mysql_dispose(g);
            return JS_ThrowTypeError(ctx, "MySQL: invalid connection URL");
        }
        if (!g->host && uri.host) {
            g->host = uri.host;
            uri.host = NULL;
        }
        if (!g->path && uri.socket_path) {
            g->path = uri.socket_path;
            uri.socket_path = NULL;
        }
        if (!g->user && uri.user) {
            g->user = uri.user;
            uri.user = NULL;
        }
        if (!g->pass && uri.password) {
            g->pass = uri.password;
            uri.password = NULL;
        }
        if (!g->database && uri.database) {
            g->database = uri.database;
            uri.database = NULL;
        }
        if (!port_seen)
            g->port = uri.port;
        if (!tls_seen && uri.tls)
            g->use_tls = 1;
        if (!ct_seen && uri.connect_timeout_ms > 0)
            g->connect_timeout_ms = uri.connect_timeout_ms;
        if (uri.password)
            mysql_wipe(uri.password, strlen(uri.password));
        mysqlk_uri_free(&uri);
    }

    if (port_seen) {
        if (pi < 1 || pi > 65535) {
            dyn_mysql_dispose(g);
            return JS_ThrowRangeError(ctx, "MySQL: port must be 1..65535");
        }
        g->port = (uint16_t)pi;
    }
    if (sc_seen) {
        if (sc < 0 || sc > 65535) {
            dyn_mysql_dispose(g);
            return JS_ThrowRangeError(ctx, "MySQL: statementCacheSize must be 0..65535");
        }
        g->stmt_cache_max = sc;
    }
    if (mm_seen) {
        if (mm < 1024 || mm > (1 << 30)) {
            dyn_mysql_dispose(g);
            return JS_ThrowRangeError(ctx, "MySQL: maxMessageBytes must be 1024..1073741824");
        }
        g->maxmsg = (size_t)mm;
        g->reasm.max_bytes = g->maxmsg;
    }
    if (mr_seen) {
        if (mr < 1024 || mr > (1 << 30)) {
            dyn_mysql_dispose(g);
            return JS_ThrowRangeError(ctx, "MySQL: maxResultBytes must be 1024..1073741824");
        }
        g->max_result = (uint64_t)mr;
    }
    if (mp_seen) {
        if (mp < 1 || mp > 65535) {
            dyn_mysql_dispose(g);
            return JS_ThrowRangeError(ctx, "MySQL: maxPending must be 1..65535");
        }
        g->maxpending = mp;
    }
    if (qt_seen) {
        if (qt < 0) {
            dyn_mysql_dispose(g);
            return JS_ThrowRangeError(ctx, "MySQL: queryTimeoutMs must be >= 0");
        }
        g->query_timeout_ms = (uint64_t)qt;
    }
    if (ct_seen) {
        if (ct < 0) {
            dyn_mysql_dispose(g);
            return JS_ThrowRangeError(ctx, "MySQL: connectTimeoutMs must be >= 0");
        }
        g->connect_timeout_ms = (uint64_t)ct;
    }

#ifndef CONFIG_TLS
    if (g->use_tls) {
        dyn_mysql_dispose(g);
        return dyn_tls_missing(ctx, "MySQL", "tls");
    }
#else
    if (g->tls_ca && !g->use_tls) {
        dyn_mysql_dispose(g);
        return JS_ThrowTypeError(ctx, "MySQL: ca requires tls: true");
    }
#endif

    if (g->connect_timeout_ms > 0)
        g->connect_deadline_ms = dyn_timer_now_ms() + g->connect_timeout_ms;

    g->aio = dyn_net_reactor_acquire(ctx);
    if (!g->aio) {
        dyn_mysql_dispose(g);
        return dyn_net_throw_no_reactor(ctx, "MySQL");
    }

    g->fd = g->path
        ? dyn_aio_unix_connect(g->aio, g->path, mysql_on_connect, g)
        : dyn_aio_connect(g->aio, g->host ? g->host : "127.0.0.1", g->port, mysql_on_connect, g);
    if (g->fd < 0) {
        JSValue e = JS_ThrowInternalError(ctx, "MySQL: connect: %s", dyn_errstr(errno));
        dyn_mysql_dispose(g);
        return e;
    }
    if (dyn_net_on_drain(mysql_tick, g) == 0)
        g->hooked = 1;

    return dyn_res_wrap(ctx, new_target, dyn_mysql_class_id, g, dyn_mysql_dispose);
}

static const JSClassDef dyn_mysql_class = {
    "MySQL",
    .finalizer = dyn_mysql_finalizer,
    .gc_mark = dyn_mysql_gc_mark,
};

static const JSCFunctionListEntry dyn_mysql_proto[] = {
    JS_CFUNC_DEF("query", 1, dyn_mysql_query),
    JS_CFUNC_DEF("execute", 1, dyn_mysql_execute),
    JS_CFUNC_DEF("queryIter", 1, dyn_mysql_query_iter),
    JS_CFUNC_DEF("ping", 0, dyn_mysql_ping),
    JS_CFUNC_DEF("reset", 0, dyn_mysql_reset),
    JS_CFUNC_DEF("begin", 0, dyn_mysql_begin),
    JS_CFUNC_DEF("commit", 0, dyn_mysql_commit),
    JS_CFUNC_DEF("rollback", 0, dyn_mysql_rollback),
    JS_CFUNC_DEF("savepoint", 1, dyn_mysql_savepoint),
    JS_CFUNC_DEF("rollbackTo", 1, dyn_mysql_rollback_to),
    JS_CFUNC_DEF("releaseSavepoint", 1, dyn_mysql_release_savepoint),
    JS_CFUNC_DEF("on", 2, dyn_mysql_on),
    JS_CFUNC_DEF("off", 1, dyn_mysql_off),
    JS_CGETSET_DEF("ready", dyn_mysql_get_ready, NULL),
    JS_CGETSET_DEF("connectionId", dyn_mysql_get_conn_id, NULL),
    JS_CGETSET_DEF("serverVersion", dyn_mysql_get_server_ver, NULL),
    JS_CGETSET_DEF("inTransaction", dyn_mysql_get_in_tx, NULL),
    JS_CGETSET_DEF("statementCache", dyn_mysql_get_stmt_cache, NULL),
    JS_CGETSET_DEF("pending", dyn_mysql_get_pending, NULL),
};

static int dyn_mysql_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class(ctx, m, &dyn_mysql_class_id, &dyn_mysql_class,
            dyn_mysql_proto, countof(dyn_mysql_proto),
            dyn_mysql_ctor, "MySQL")
        < 0)
        return -1;
    if (mysql_register_error(ctx, m) < 0)
        return -1;
    if (dyn_class_ensure(ctx, &mysql_iter_class_id, &mysql_iter_class) < 0)
        return -1;
    {
        JSValue cp = JS_NewObject(ctx);
        if (JS_IsException(cp))
            return -1;
        if (JS_SetPropertyFunctionList(ctx, cp, mysql_iter_proto, countof(mysql_iter_proto)) < 0) {
            JS_FreeValue(ctx, cp);
            return -1;
        }
        JS_SetClassProto(ctx, mysql_iter_class_id, cp);
    }
    return 0;
}

int js_nat_init_mysql(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:mysql", dyn_mysql_register);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "MySQL");
    JS_AddModuleExport(ctx, m, "MySQLError");
    return 0;
}

#endif
