#include "sqlite-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SQLITE) && defined(CONFIG_SQLITE)

uint32_t sql_hash(const char* s, size_t n)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ (uint8_t)s[i]) * 16777619u;
    return h;
}

int sqlite_check_sync_ready(JSContext* ctx, dyn_sqlite_t* s)
{
    if (s->closing || s->closed || !s->db) {
        JS_ThrowTypeError(ctx, "SQLite: closed");
        return -1;
    }
    if (s->in_flight || s->q_len > 0) {
        JS_ThrowTypeError(ctx, "SQLite: handle busy with async operation");
        return -1;
    }
    return 0;
}

static JSValue sqlite_throw(JSContext* ctx, dyn_sqlite_t* s, const char* what)
{
    if (s->interrupted) {
        s->interrupted = 0;
        return JS_EXCEPTION;
    }
    return JS_ThrowInternalError(ctx, "SQLite: %s: %s", what,
        s->db ? sqlite3_errmsg(s->db) : "no database");
}

JSValue sqlite_bytes(JSContext* ctx, const uint8_t* p, size_t n)
{
    JSValue ab = JS_NewArrayBufferCopy(ctx, p, n), ta;
    JSValueConst a3[3];
    if (JS_IsException(ab))
        return ab;
    a3[0] = ab;
    a3[1] = JS_NewInt32(ctx, 0);
    a3[2] = JS_NewInt32(ctx, (int)n);
    ta = JS_NewTypedArray(ctx, 3, a3, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return ta;
}

JSValue sqlite_cell_to_js(JSContext* ctx, int bigint, const sqlite_cparam_t* cell)
{
    switch (cell->kind) {
    case SQL_CP_INT: {
        int64_t n = cell->i;
        if (n > 9007199254740992LL || n < -9007199254740992LL) {
            char buf[32];
            if (bigint)
                return JS_NewBigInt64(ctx, n);
            snprintf(buf, sizeof(buf), "%lld", (long long)n);
            return JS_NewString(ctx, buf);
        }
        return bigint ? JS_NewBigInt64(ctx, n)
                      : JS_NewInt64(ctx, n);
    }
    case SQL_CP_DOUBLE:
        return JS_NewFloat64(ctx, cell->d);
    case SQL_CP_NULL:
        return JS_NULL;
    case SQL_CP_BLOB:
        return sqlite_bytes(ctx, cell->bytes ? cell->bytes : (const uint8_t*)"",
            cell->blen);
    default:
        return JS_NewStringLen(ctx,
            cell->bytes ? (const char*)cell->bytes : "",
            cell->blen);
    }
}

static JSValue sqlite_column(JSContext* ctx, dyn_sqlite_t* s, sqlite3_stmt* st,
    int i)
{
    switch (sqlite3_column_type(st, i)) {
    case SQLITE_INTEGER: {
        sqlite3_int64 n = sqlite3_column_int64(st, i);
        if (n > 9007199254740992LL || n < -9007199254740992LL) {
            char buf[32];
            if (s->bigint)
                return JS_NewBigInt64(ctx, (int64_t)n);
            snprintf(buf, sizeof(buf), "%lld", (long long)n);
            return JS_NewString(ctx, buf);
        }
        return s->bigint ? JS_NewBigInt64(ctx, (int64_t)n)
                         : JS_NewInt64(ctx, n);
    }
    case SQLITE_FLOAT:
        return JS_NewFloat64(ctx, sqlite3_column_double(st, i));
    case SQLITE_NULL:
        return JS_NULL;
    case SQLITE_BLOB: {
        const void* b = sqlite3_column_blob(st, i);
        int n = sqlite3_column_bytes(st, i);
        return sqlite_bytes(ctx, (const uint8_t*)(b ? b : ""),
            (size_t)(n > 0 ? n : 0));
    }
    default: {
        const unsigned char* t = sqlite3_column_text(st, i);
        int n = sqlite3_column_bytes(st, i);
        return JS_NewStringLen(ctx, (const char*)(t ? t : (const unsigned char*)""),
            (size_t)(n > 0 ? n : 0));
    }
    }
}

int sql_tail_empty(const char* p)
{
    while (*p) {
        if (*p == ';') {
            p++;
            continue;
        }
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
            continue;
        }
        return 0;
    }
    return 1;
}

void sqlite_params_release(sqlite_cparam_t* ps, uint32_t n,
    sqlite_cparam_t* local)
{
    uint32_t i;
    if (!ps)
        return;
    for (i = 0; i < n; i++)
        free(ps[i].bytes);
    if (ps != local)
        free(ps);
}

static int sqlite_coerce_one(JSContext* ctx, JSValueConst v,
    sqlite_cparam_t* out, int idx)
{
    memset(out, 0, sizeof(*out));
    if (JS_IsNull(v) || JS_IsUndefined(v)) {
        out->kind = SQL_CP_NULL;
        return 0;
    }
    if (JS_IsBool(v)) {
        out->kind = SQL_CP_INT;
        out->i = JS_ToBool(ctx, v) ? 1 : 0;
        return 0;
    }
    if (JS_IsBigInt(ctx, v)) {
        int64_t n;
        if (JS_ToBigInt64(ctx, &n, v))
            return -1;
        {
            JSValue back = JS_NewBigInt64(ctx, n);
            int same;
            if (JS_IsException(back))
                return -1;
            same = JS_StrictEq(ctx, back, v);
            JS_FreeValue(ctx, back);
            if (!same) {
                JS_ThrowRangeError(ctx, "SQLite: parameter %d is outside the signed 64-bit range", idx);
                return -1;
            }
        }
        out->kind = SQL_CP_INT;
        out->i = n;
        return 0;
    }
    if (JS_IsObject(v)) {
        size_t off = 0, len = 0, bpe = 0, total = 0;
        uint8_t* base;
        int bkind = JS_GetBufferKind(v);
        if (bkind == JS_BUFFER_KIND_VIEW) {
            JSValue ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
            if (JS_IsException(ab))
                return -1;
            if (JS_IsSharedArrayBuffer(ab)) {
                JS_FreeValue(ctx, ab);
                JS_ThrowTypeError(ctx,
                    "SQLite: parameter %d must not be a view over a SharedArrayBuffer",
                    idx);
                return -1;
            }
            base = JS_GetArrayBuffer(ctx, &total, ab);
            JS_FreeValue(ctx, ab);
            if (!base)
                return -1;
        } else if (bkind == JS_BUFFER_KIND_BUFFER) {
            if (JS_IsSharedArrayBuffer(v)) {
                JS_ThrowTypeError(ctx,
                    "SQLite: parameter %d must not be a SharedArrayBuffer", idx);
                return -1;
            }
            base = JS_GetArrayBuffer(ctx, &total, v);
            if (!base)
                return -1;
            off = 0;
            len = total;
        } else {
            JS_ThrowTypeError(ctx,
                "SQLite: parameter %d is an object; a parameter is a value. "
                "Pass a Uint8Array or ArrayBuffer for a BLOB, "
                "JSON.stringify(v) for JSON, or an ISO string for a date",
                idx);
            return -1;
        }
        if (off > total || len > total - off) {
            JS_ThrowRangeError(ctx,
                "SQLite: blob parameter view is out of bounds");
            return -1;
        }
        if (len > 0x7fffffff) {
            JS_ThrowRangeError(ctx, "SQLite: blob parameter exceeds 2GiB");
            return -1;
        }
        out->bytes = (uint8_t*)malloc(len ? len : 1);
        if (!out->bytes) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(out->bytes, base + off, len);
        out->kind = SQL_CP_BLOB;
        out->blen = len;
        return 0;
    }
    if (JS_IsNumber(v)) {
        double d;
        if (JS_ToFloat64(ctx, &d, v))
            return -1;
        if (d >= -9223372036854775808.0 && d < 9223372036854775808.0) {
            int64_t asint = (int64_t)d;
            if (d == (double)asint) {
                out->kind = SQL_CP_INT;
                out->i = asint;
                return 0;
            }
        }
        out->kind = SQL_CP_DOUBLE;
        out->d = d;
        return 0;
    }
    {
        size_t len = 0;
        const char* str = JS_ToCStringLen(ctx, &len, v);
        if (!str)
            return -1;
        if (len > 0x7fffffff) {
            JS_FreeCString(ctx, str);
            JS_ThrowRangeError(ctx, "SQLite: text parameter exceeds 2GiB");
            return -1;
        }
        out->bytes = (uint8_t*)malloc(len ? len : 1);
        if (!out->bytes) {
            JS_FreeCString(ctx, str);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(out->bytes, str, len);
        JS_FreeCString(ctx, str);
        out->kind = SQL_CP_TEXT;
        out->blen = len;
        return 0;
    }
}

int sqlite_params_load(JSContext* ctx, JSValueConst arr,
    sqlite_cparam_t* local, sqlite_cparam_t** out, int* nout)
{
    JSValue* fv;
    uint32_t fc;
    int64_t n = 0;
    int i, fast;
    sqlite_cparam_t* ps;

    *out = NULL;
    *nout = 0;
    fast = JS_GetFastArray(ctx, arr, &fv, &fc);
    if (fast) {
        n = fc;
    } else {
        JSValue lenv = JS_GetPropertyStr(ctx, arr, "length");
        if (JS_ToInt64(ctx, &n, lenv)) {
            JS_FreeValue(ctx, lenv);
            return -1;
        }
        JS_FreeValue(ctx, lenv);
    }
    if (n <= 0)
        return 0;
    if (n > SQL_MAX_PARAMS) {
        JS_ThrowRangeError(ctx,
            "SQLite: %lld parameters given; more than any statement takes",
            (long long)n);
        return -1;
    }
    if (local && n <= SQL_CP_LOCAL) {
        ps = local;
    } else {
        ps = (sqlite_cparam_t*)malloc((size_t)n * sizeof(*ps));
        if (!ps) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    for (i = 0; i < (int)n; i++) {
        int bad;
        if (fast) {
            bad = sqlite_coerce_one(ctx, fv[i], &ps[i], i + 1);
        } else {
            JSValue v = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
            if (JS_IsException(v)) {
                memset(&ps[i], 0, sizeof(ps[i]));
                bad = -1;
            } else {
                bad = sqlite_coerce_one(ctx, v, &ps[i], i + 1);
            }
            JS_FreeValue(ctx, v);
        }
        if (bad) {
            sqlite_params_release(ps, (uint32_t)i + 1, local);
            return -1;
        }
    }
    *out = ps;
    *nout = (int)n;
    return 0;
}

int sqlite_bind_cparam_raw(sqlite3_stmt* st, int idx, const sqlite_cparam_t* p)
{
    switch (p->kind) {
    case SQL_CP_NULL:
        return sqlite3_bind_null(st, idx);
    case SQL_CP_INT:
        return sqlite3_bind_int64(st, idx, p->i);
    case SQL_CP_DOUBLE:
        return sqlite3_bind_double(st, idx, p->d);
    case SQL_CP_TEXT:
        return sqlite3_bind_text(st, idx, (const char*)p->bytes,
            (int)p->blen, SQLITE_TRANSIENT);
    case SQL_CP_BLOB:
        return sqlite3_bind_blob(st, idx, p->blen ? (const void*)p->bytes : "",
            (int)p->blen, SQLITE_TRANSIENT);
    default:
        return SQLITE_OK;
    }
}

static int sqlite_bind_cparam(JSContext* ctx, sqlite3_stmt* st, int idx,
    const sqlite_cparam_t* p)
{
    if (sqlite_bind_cparam_raw(st, idx, p) != SQLITE_OK) {
        JS_ThrowInternalError(ctx, "SQLite: cannot bind parameter %d", idx);
        return -1;
    }
    return 0;
}

static int64_t sql_run_rest(JSContext* ctx, dyn_sqlite_t* s, const char* tail)
{
    sqlite3_stmt* st = NULL;
    const char* p = tail;
    int64_t changes = 0;
    int rc;

    while (p && *p) {
        while (*p == ';')
            p++;
        if (!*p)
            break;
        if (sqlite3_prepare_v2(s->db, p, -1, &st, &p) != SQLITE_OK) {
            sqlite_throw(ctx, s, "prepare failed");
            return -1;
        }
        if (!st)
            continue;
        if (sqlite3_bind_parameter_count(st) > 0) {
            sqlite3_finalize(st);
            JS_ThrowRangeError(ctx,
                "SQLite: only the first statement of a multi-statement exec "
                "can take parameters");
            return -1;
        }
        {
            int base = sqlite3_total_changes(s->db);
            while ((rc = sqlite3_step(st)) == SQLITE_ROW)
                continue;
            if (rc != SQLITE_DONE) {
                sqlite_throw(ctx, s, "step failed");
                sqlite3_finalize(st);
                return -1;
            }
            if (sqlite3_total_changes(s->db) != base)
                changes += sqlite3_changes(s->db);
        }
        sqlite3_finalize(st);
    }
    return changes;
}

int sqlite_parse_max_rows(JSContext* ctx, JSValueConst opts, int64_t* out)
{
    JSValue mv = JS_GetPropertyStr(ctx, opts, "maxRows");
    double d = 0.0;
    if (JS_IsException(mv))
        return -1;
    if (JS_IsUndefined(mv) || JS_IsNull(mv)) {
        JS_FreeValue(ctx, mv);
        return 0;
    }
    if (!JS_IsNumber(mv)) {
        JS_FreeValue(ctx, mv);
        JS_ThrowTypeError(ctx, "SQLite: maxRows must be a finite non-negative integer");
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, mv)) {
        JS_FreeValue(ctx, mv);
        return -1;
    }
    JS_FreeValue(ctx, mv);
    if (!isfinite(d) || d < 0.0 || d > 9007199254740991.0 || floor(d) != d) {
        JS_ThrowRangeError(ctx, "SQLite: maxRows must be a finite non-negative integer");
        return -1;
    }
    *out = (int64_t)d;
    return 0;
}

int sql_is_txn_control(const char* p)
{
    static const char* const kw[] = { "BEGIN", "COMMIT", "END", "ROLLBACK",
        "SAVEPOINT", "RELEASE" };
    size_t i, n;
    for (;;) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ';')
            p++;
        if (p[0] == '-' && p[1] == '-') {
            p += 2;
            while (*p && *p != '\n')
                p++;
            continue;
        }
        if (p[0] == '/' && p[1] == '*') {
            p += 2;
            while (*p && !(p[0] == '*' && p[1] == '/'))
                p++;
            if (*p)
                p += 2;
            continue;
        }
        break;
    }
    for (i = 0; i < countof(kw); i++) {
        n = strlen(kw[i]);
        if (strncasecmp(p, kw[i], n) == 0 && !((p[n] >= 'A' && p[n] <= 'Z') || (p[n] >= 'a' && p[n] <= 'z') || (p[n] >= '0' && p[n] <= '9') || p[n] == '_'))
            return 1;
    }
    return 0;
}

static void sql_many_rollback(dyn_sqlite_t* s)
{
    sqlite3_progress_handler(s->db, 0, NULL, NULL);
    sqlite3_exec(s->db, "ROLLBACK TO dyna_execmany; RELEASE dyna_execmany",
        NULL, NULL, NULL);
    sqlite3_progress_handler(s->db, SQL_PROGRESS_OPS, sqlite_progress, s);
}

static void sql_txn_rollback(dyn_sqlite_t* s, int used_savepoint, int depth)
{
    char cmd[96];
    sqlite3_progress_handler(s->db, 0, NULL, NULL);
    if (used_savepoint) {
        snprintf(cmd, sizeof(cmd),
            "ROLLBACK TO dyna_txn_%d; RELEASE dyna_txn_%d", depth, depth);
        sqlite3_exec(s->db, cmd, NULL, NULL, NULL);
    } else {
        sqlite3_exec(s->db, "ROLLBACK", NULL, NULL, NULL);
    }
    sqlite3_progress_handler(s->db, SQL_PROGRESS_OPS, sqlite_progress, s);
}

JSValue sqlite_run_transaction(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    DynResource* r;
    dyn_sqlite_t* s;
    JSValue res;
    int used_savepoint = 0, depth = 0;
    char cmd[64];

    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "SQLite: transaction(fn) requires a function");
    r = dyn_res_get(ctx, this_val, dyn_sqlite_class_id);
    if (!r)
        return JS_EXCEPTION;
    s = (dyn_sqlite_t*)r->native;
    if (sqlite_check_sync_ready(ctx, s) < 0)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, r);

    if (s->txn_depth == 0 && sqlite3_get_autocommit(s->db) != 0) {
        if (sqlite3_exec(s->db, "BEGIN", NULL, NULL, NULL) != SQLITE_OK)
            return sqlite_throw(ctx, s, "transaction BEGIN failed");
        used_savepoint = 0;
    } else {
        depth = s->txn_depth + 1;
        snprintf(cmd, sizeof(cmd), "SAVEPOINT dyna_txn_%d", depth);
        if (sqlite3_exec(s->db, cmd, NULL, NULL, NULL) != SQLITE_OK)
            return sqlite_throw(ctx, s, "transaction SAVEPOINT failed");
        used_savepoint = 1;
    }

    s->txn_depth++;
    res = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, NULL);
    s->txn_depth--;

    if (JS_IsException(res)) {
        if (s->db && !s->closing && !s->closed && !s->in_flight && s->q_len == 0)
            sql_txn_rollback(s, used_savepoint, depth);
        return JS_EXCEPTION;
    }

    if (JS_IsObject(res)) {
        JSValue then_v = JS_GetPropertyStr(ctx, res, "then");
        if (JS_IsException(then_v)) {
            JS_FreeValue(ctx, res);
            if (s->db && !s->closing && !s->closed && !s->in_flight && s->q_len == 0)
                sql_txn_rollback(s, used_savepoint, depth);
            return JS_EXCEPTION;
        }
        if (JS_IsFunction(ctx, then_v)) {
            JS_FreeValue(ctx, then_v);
            JS_FreeValue(ctx, res);
            if (s->db && !s->closing && !s->closed && !s->in_flight && s->q_len == 0)
                sql_txn_rollback(s, used_savepoint, depth);
            return JS_ThrowTypeError(ctx,
                "SQLite: transaction callback must be synchronous");
        }
        JS_FreeValue(ctx, then_v);
    }

    if (!s->db || s->closing || s->closed || s->in_flight || s->q_len > 0) {
        JS_FreeValue(ctx, res);
        return JS_ThrowTypeError(ctx,
            "SQLite: handle became unavailable during transaction");
    }

    if (used_savepoint) {
        snprintf(cmd, sizeof(cmd), "RELEASE dyna_txn_%d", depth);
        if (sqlite3_exec(s->db, cmd, NULL, NULL, NULL) != SQLITE_OK) {
            JSValue e = sqlite_throw(ctx, s, "transaction RELEASE failed");
            sql_txn_rollback(s, used_savepoint, depth);
            JS_FreeValue(ctx, res);
            return e;
        }
    } else {
        if (sqlite3_exec(s->db, "COMMIT", NULL, NULL, NULL) != SQLITE_OK) {
            JSValue e = sqlite_throw(ctx, s, "transaction COMMIT failed");
            sql_txn_rollback(s, used_savepoint, depth);
            JS_FreeValue(ctx, res);
            return e;
        }
    }
    return res;
}

JSValue sqlite_run_many(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    DynResource* res;
    dyn_sqlite_t* s;
    sqlite3_stmt* st = NULL;
    const char* sql;
    const char* tail = NULL;
    size_t sqllen;
    uint32_t hash, nrows, alloc_rows, r;
    sql_cache_ent_t* ent;
    JSValue* rowv;
    sqlite_cparam_t cps_local[SQL_CP_LOCAL];
    sqlite_cparam_t* cps;
    int64_t changes = 0;
    int cached = 0, want, nparam, i, rc;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SQLite: execMany(sql, rows)");
    sql = JS_ToCStringLen(ctx, &sqllen, argv[0]);
    if (!sql)
        return JS_EXCEPTION;
    if (strlen(sql) != sqllen) {
        JS_FreeCString(ctx, sql);
        return JS_ThrowTypeError(ctx,
            "SQLite: the SQL text contains U+0000; SQLite would stop reading there");
    }
    if (sql_is_txn_control(sql)) {
        JS_FreeCString(ctx, sql);
        return JS_ThrowTypeError(ctx,
            "SQLite: execMany runs a data statement; transaction control goes through exec()");
    }
    if (!JS_IsArray(ctx, argv[1]) || !JS_GetFastArray(ctx, argv[1], &rowv, &nrows)) {
        JS_FreeCString(ctx, sql);
        return JS_ThrowTypeError(ctx,
            "SQLite: execMany rows must be a dense array of parameter arrays");
    }
    alloc_rows = nrows;
    for (r = 0; r < alloc_rows; r++) {
        JSValue* pv;
        uint32_t pc;
        if (!JS_GetFastArray(ctx, rowv[r], &pv, &pc)) {
            JS_FreeCString(ctx, sql);
            return JS_ThrowTypeError(ctx,
                "SQLite: execMany row %u is not a dense array of parameters", r);
        }
    }
    res = dyn_res_get(ctx, this_val, dyn_sqlite_class_id);
    if (!res) {
        JS_FreeCString(ctx, sql);
        return JS_EXCEPTION;
    }
    s = (dyn_sqlite_t*)res->native;
    if (sqlite_check_sync_ready(ctx, s) < 0) {
        JS_FreeCString(ctx, sql);
        return JS_EXCEPTION;
    }
    dyn_res_hold(ctx, res);
    hash = sql_hash(sql, sqllen);
    ent = sql_cache_find(s, sql, sqllen, hash);
    if (ent) {
        st = ent->st;
        sqlite3_reset(st);
        cached = 1;
    } else {
        if (sqlite3_prepare_v2(s->db, sql, -1, &st, &tail) != SQLITE_OK) {
            JSValue e = sqlite_throw(ctx, s, "prepare failed");
            JS_FreeCString(ctx, sql);
            return e;
        }
        if (!st) {
            JS_FreeCString(ctx, sql);
            return JS_ThrowRangeError(ctx, "SQLite: execMany needs a statement");
        }
        if (!sql_tail_empty(tail)) {
            sqlite3_finalize(st);
            JS_FreeCString(ctx, sql);
            return JS_ThrowRangeError(ctx,
                "SQLite: execMany runs one statement; this text carries a second");
        }
        if (sql_cache_put(s, sql, sqllen, hash, st) == 0)
            cached = 1;
    }
    JS_FreeCString(ctx, sql);
    if (alloc_rows == 0)
        goto done;
    want = sqlite3_bind_parameter_count(st);
    if (sqlite3_exec(s->db, "SAVEPOINT dyna_execmany", NULL, NULL, NULL) != SQLITE_OK) {
        JSValue e = sqlite_throw(ctx, s, "execMany could not open its savepoint");
        if (!cached)
            sqlite3_finalize(st);
        return e;
    }
    for (r = 0; r < alloc_rows; r++) {
        int base;
        uint32_t cur_nrows = 0, pc = 0;
        JSValue* pv = NULL;
        if (!JS_GetFastArray(ctx, argv[1], &rowv, &cur_nrows) || cur_nrows != alloc_rows) {
            JS_ThrowTypeError(ctx, "SQLite: execMany rows changed during the batch");
            goto fail;
        }
        if (!JS_GetFastArray(ctx, rowv[r], &pv, &pc)) {
            JS_ThrowTypeError(ctx,
                "SQLite: execMany row %u is not a dense array of parameters", r);
            goto fail;
        }
        if (sqlite_params_load(ctx, rowv[r], cps_local, &cps, &nparam) < 0)
            goto fail;
        if (nparam != want) {
            sqlite_params_release(cps, (uint32_t)nparam, cps_local);
            JS_ThrowRangeError(ctx,
                "SQLite: execMany row %u: statement takes %d parameters, %d given",
                r, want, nparam);
            goto fail;
        }
        for (i = 0; i < nparam; i++)
            if (sqlite_bind_cparam(ctx, st, i + 1, &cps[i]) < 0)
                break;
        sqlite_params_release(cps, (uint32_t)nparam, cps_local);
        if (i < nparam)
            goto fail;
        base = sqlite3_total_changes(s->db);
        while ((rc = sqlite3_step(st)) == SQLITE_ROW)
            continue;
        if (rc != SQLITE_DONE) {
            if (s->interrupted) {
                s->interrupted = 0;
            } else {
                JS_ThrowInternalError(ctx, "SQLite: execMany row %u: step failed: %s",
                    r, sqlite3_errmsg(s->db));
            }
            goto fail;
        }
        if (sqlite3_total_changes(s->db) != base)
            changes += sqlite3_changes(s->db);
        sqlite3_reset(st);
    }
    if (sqlite3_exec(s->db, "RELEASE dyna_execmany", NULL, NULL, NULL) != SQLITE_OK) {
        sqlite_throw(ctx, s, "execMany could not release its savepoint");
        goto fail;
    }
done:
    if (cached)
        sqlite3_reset(st);
    else
        sqlite3_finalize(st);
    return JS_NewInt64(ctx, changes);
fail:
    if (cached) {
        sqlite3_reset(st);
        sqlite3_clear_bindings(st);
    } else
        sqlite3_finalize(st);
    sql_many_rollback(s);
    return JS_EXCEPTION;
}

JSValue sqlite_run(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv, int want_rows)
{
    dyn_sqlite_t* s;
    sqlite3_stmt* st = NULL;
    const char* sql;
    size_t sqllen;
    uint32_t hash;
    sql_cache_ent_t* ent;
    int cached = 0;
    char* key = NULL;
    const char* tail = NULL;
    JSValue rows = JS_UNDEFINED;
    uint32_t nrow = 0;
    int rc, i, nparam = 0, changes_base = 0;
    sqlite_cparam_t cps_local[SQL_CP_LOCAL];
    sqlite_cparam_t* cps = NULL;
    int64_t max_rows = 0;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "sql string required");
    sql = JS_ToCStringLen(ctx, &sqllen, argv[0]);
    if (!sql)
        return JS_EXCEPTION;
    if (strlen(sql) != sqllen) {
        JS_FreeCString(ctx, sql);
        return JS_ThrowTypeError(ctx,
            "SQLite: the SQL text contains U+0000; SQLite would stop reading there");
    }

    if (argc > 1 && JS_IsArray(ctx, argv[1])) {
        if (sqlite_params_load(ctx, argv[1], cps_local, &cps, &nparam) < 0) {
            JS_FreeCString(ctx, sql);
            return JS_EXCEPTION;
        }
    }

    if (want_rows == 1 && argc > 2 && JS_IsObject(argv[2])) {
        if (sqlite_parse_max_rows(ctx, argv[2], &max_rows) < 0) {
            JS_FreeCString(ctx, sql);
            sqlite_params_release(cps, (uint32_t)nparam, cps_local);
            return JS_EXCEPTION;
        }
    }

    s = (dyn_sqlite_t*)dyn_res_native(ctx, this_val, dyn_sqlite_class_id);
    if (!s || sqlite_check_sync_ready(ctx, s) < 0) {
        JS_FreeCString(ctx, sql);
        sqlite_params_release(cps, (uint32_t)nparam, cps_local);
        return JS_EXCEPTION;
    }

    hash = sql_hash(sql, sqllen);
    ent = sql_cache_find(s, sql, sqllen, hash);
    if (ent) {
        st = ent->st;
        sqlite3_reset(st);
        cached = 1;
    } else {
        if (sqlite3_prepare_v2(s->db, sql, -1, &st, &tail) != SQLITE_OK) {
            JSValue e = sqlite_throw(ctx, s, "prepare failed");
            JS_FreeCString(ctx, sql);
            sqlite_params_release(cps, (uint32_t)nparam, cps_local);
            return e;
        }
        if (!st) {
            JS_FreeCString(ctx, sql);
            sqlite_params_release(cps, (uint32_t)nparam, cps_local);
            if (want_rows == 2)
                return JS_NULL;
            return want_rows ? JS_NewArray(ctx) : JS_NewInt32(ctx, 0);
        }
        if (want_rows > 0 && !sql_tail_empty(tail)) {
            sqlite3_finalize(st);
            JS_FreeCString(ctx, sql);
            sqlite_params_release(cps, (uint32_t)nparam, cps_local);
            return JS_ThrowRangeError(ctx,
                "SQLite: query runs one statement; this text carries a "
                "second -- split them or use exec()");
        }
    }
    if (!cached) {
        key = (char*)malloc(sqllen + 1);
        if (!key) {
            sqlite3_finalize(st);
            JS_FreeCString(ctx, sql);
            sqlite_params_release(cps, (uint32_t)nparam, cps_local);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(key, sql, sqllen + 1);
        tail = key + (tail - sql);
    }
    JS_FreeCString(ctx, sql);

    if (argc > 1 && JS_IsArray(ctx, argv[1])) {
        if (nparam != sqlite3_bind_parameter_count(st)) {
            int want = sqlite3_bind_parameter_count(st);
            if (cached)
                sqlite3_reset(st);
            else
                sqlite3_finalize(st);
            sqlite_params_release(cps, (uint32_t)nparam, cps_local);
            free(key);
            return JS_ThrowRangeError(ctx,
                "SQLite: statement takes %d parameters, %d given", want, nparam);
        }
        for (i = 0; i < nparam; i++) {
            if (sqlite_bind_cparam(ctx, st, i + 1, &cps[i]) < 0) {
                if (cached)
                    sqlite3_reset(st);
                else
                    sqlite3_finalize(st);
                sqlite_params_release(cps, (uint32_t)nparam, cps_local);
                free(key);
                return JS_EXCEPTION;
            }
        }
    } else if (sqlite3_bind_parameter_count(st) > 0) {
        int want = sqlite3_bind_parameter_count(st);
        if (cached)
            sqlite3_reset(st);
        else
            sqlite3_finalize(st);
        sqlite_params_release(cps, (uint32_t)nparam, cps_local);
        free(key);
        return JS_ThrowRangeError(ctx,
            "SQLite: statement takes %d parameters, none given", want);
    }
    sqlite_params_release(cps, (uint32_t)nparam, cps_local);
    cps = NULL;

    if (want_rows == 1) {
        rows = JS_NewArray(ctx);
        if (JS_IsException(rows))
            goto fail;
    } else if (want_rows == 2) {
        rows = JS_NULL;
    }
    changes_base = sqlite3_total_changes(s->db);
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (!want_rows)
            continue;
        if (want_rows == 1 && max_rows > 0 && nrow >= max_rows) {
            JS_ThrowRangeError(ctx,
                "SQLite: result exceeds maxRows (%lld); add a LIMIT or raise the cap",
                (long long)max_rows);
            goto fail;
        }
        {
            int ncol = sqlite3_column_count(st);
            JSValue o = JS_NewObject(ctx);
            if (JS_IsException(o))
                goto fail;
            for (i = 0; i < ncol; i++) {
                const char* cn = sqlite3_column_name(st, i);
                JSValue cv = sqlite_column(ctx, s, st, i);
                if (cn)
                    JS_DefinePropertyValueStr(ctx, o, cn, cv, JS_PROP_C_W_E);
                else
                    JS_FreeValue(ctx, cv);
            }
            if (want_rows == 2) {
                rows = o;
                rc = SQLITE_DONE;
                break;
            }
            JS_DefinePropertyValueUint32(ctx, rows, nrow++, o, JS_PROP_C_W_E);
        }
    }
    if (rc != SQLITE_DONE) {
        JSValue e = sqlite_throw(ctx, s, "step failed");
        if (cached) {
            sql_cache_drop_stmt(s, st);
            sqlite3_finalize(st);
        } else
            sqlite3_finalize(st);
        if (want_rows)
            JS_FreeValue(ctx, rows);
        free(key);
        return e;
    }

    if (cached) {
        sqlite3_reset(st);
    } else {
        if (!want_rows && tail && !sql_tail_empty(tail)) {
            int64_t first = sqlite3_total_changes(s->db) != changes_base
                ? sqlite3_changes(s->db)
                : 0;
            int64_t more;
            sqlite3_finalize(st);
            more = sql_run_rest(ctx, s, tail);
            free(key);
            if (more < 0)
                return JS_EXCEPTION;
            return JS_NewInt64(ctx, first + more);
        }
        if (tail && sql_tail_empty(tail)) {
            if (sql_cache_put(s, key, sqllen, hash, st) < 0)
                sqlite3_finalize(st);
        } else
            sqlite3_finalize(st);
    }
    free(key);
    if (want_rows)
        return rows;
    return JS_NewInt32(ctx, sqlite3_total_changes(s->db) != changes_base ? sqlite3_changes(s->db) : 0);

fail:
    if (cached)
        sqlite3_reset(st);
    else
        sqlite3_finalize(st);
    JS_FreeValue(ctx, rows);
    free(key);
    return JS_EXCEPTION;
}

#endif
