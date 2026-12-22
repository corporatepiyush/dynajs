#include "sqlite-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SQLITE) && defined(CONFIG_SQLITE)

typedef enum {
    SQL_JOB_QUERY = 0,
    SQL_JOB_QUERY_ONE = 1,
    SQL_JOB_EXEC = 2,
    SQL_JOB_EXEC_MANY = 3,
} sqlite_job_kind_t;

typedef enum {
    SQL_ERR_NONE = 0,
    SQL_ERR_TYPE = 1,
    SQL_ERR_RANGE = 2,
    SQL_ERR_INTERNAL = 3,
    SQL_ERR_OOM = 4,
    SQL_ERR_INTERRUPT = 5,
} sqlite_err_kind_t;

struct dyn_sqlite_job {
    dyn_sqlite_job_t* next;
    JSContext* ctx;
    JSValue resolve;
    JSValue reject;
    sqlite_job_kind_t kind;
    char* sql;
    size_t sqllen;
    sqlite_cparam_t* params;
    int nparams;
    int has_params;
    sqlite_cparam_t** batch_params;
    int* batch_counts;
    uint32_t batch_nrows;
    int64_t max_rows;
    int ncols;
    char** col_names;
    sqlite_cparam_t* cells;
    size_t nrows;
    size_t cap_rows;
    size_t result_bytes;
    int64_t changes;
    sqlite_err_kind_t err_kind;
    char err_msg[512];
};

struct dyn_sqlite_close_waiter {
    dyn_sqlite_close_waiter_t* next;
    JSContext* ctx;
    JSValue resolve;
    JSValue reject;
};

typedef struct sqlite_rt {
    struct sqlite_rt* next;
    JSRuntime* rt;
} sqlite_rt_t;

static _Thread_local dyn_sqlite_t* sqlite_all;
static _Thread_local sqlite_rt_t* sqlite_rts;

static void sqlite_job_free(JSRuntime* rt, dyn_sqlite_job_t* j)
{
    uint32_t r;
    int c;
    size_t k, total;
    if (!j)
        return;
    JS_FreeValueRT(rt, j->resolve);
    JS_FreeValueRT(rt, j->reject);
    free(j->sql);
    sqlite_params_release(j->params, (uint32_t)j->nparams, NULL);
    if (j->batch_params) {
        for (r = 0; r < j->batch_nrows; r++)
            sqlite_params_release(j->batch_params[r],
                j->batch_counts ? (uint32_t)j->batch_counts[r] : 0u, NULL);
        free(j->batch_params);
    }
    free(j->batch_counts);
    if (j->col_names) {
        for (c = 0; c < j->ncols; c++)
            free(j->col_names[c]);
        free(j->col_names);
    }
    if (j->cells) {
        total = j->nrows * (size_t)(j->ncols > 0 ? j->ncols : 0);
        for (k = 0; k < total; k++)
            free(j->cells[k].bytes);
        free(j->cells);
    }
    free(j);
}

static void sqlite_job_forget(JSRuntime* rt, dyn_sqlite_job_t* j)
{
    for (; j; j = j->next) {
        JS_FreeValueRT(rt, j->resolve);
        JS_FreeValueRT(rt, j->reject);
        j->resolve = JS_UNDEFINED;
        j->reject = JS_UNDEFINED;
    }
}

static void sqlite_waiters_forget(JSRuntime* rt, dyn_sqlite_close_waiter_t* w)
{
    for (; w; w = w->next) {
        JS_FreeValueRT(rt, w->resolve);
        JS_FreeValueRT(rt, w->reject);
        w->resolve = JS_UNDEFINED;
        w->reject = JS_UNDEFINED;
    }
}

static void sqlite_drop_jobs(JSRuntime* rt, dyn_sqlite_job_t* j)
{
    while (j) {
        dyn_sqlite_job_t* next = j->next;
        sqlite_job_free(rt, j);
        j = next;
    }
}

static void sqlite_drop_waiters(JSRuntime* rt, dyn_sqlite_close_waiter_t* w)
{
    while (w) {
        dyn_sqlite_close_waiter_t* next = w->next;
        JS_FreeValueRT(rt, w->resolve);
        JS_FreeValueRT(rt, w->reject);
        free(w);
        w = next;
    }
}

static void sqlite_close_db(dyn_sqlite_t* s)
{
    if (s->closed)
        return;
    sql_cache_clear(s);
    if (s->db) {
        sqlite3_close_v2(s->db);
        s->db = NULL;
    }
    s->closed = 1;
}

static void sqlite_destroy(dyn_sqlite_t* s)
{
    if (s->all_prev)
        s->all_prev->all_next = s->all_next;
    else if (sqlite_all == s)
        sqlite_all = s->all_next;
    if (s->all_next)
        s->all_next->all_prev = s->all_prev;
    s->all_prev = s->all_next = NULL;
    sqlite_drop_jobs(s->rt, s->active);
    sqlite_drop_jobs(s->rt, s->q_head);
    sqlite_drop_waiters(s->rt, s->close_head);
    s->active = NULL;
    s->q_head = s->q_tail = NULL;
    s->q_len = 0;
    s->close_head = s->close_tail = NULL;
    sqlite_close_db(s);
    free(s);
}

void sqlite_async_register(dyn_sqlite_t* s)
{
    s->all_prev = NULL;
    s->all_next = sqlite_all;
    if (sqlite_all)
        sqlite_all->all_prev = s;
    sqlite_all = s;
}

static void sqlite_reap(void)
{
    dyn_sqlite_t *s = sqlite_all, *next;
    for (; s; s = next) {
        next = s->all_next;
        if (!s->dead)
            continue;
        sqlite_drop_jobs(s->rt, s->active);
        sqlite_drop_jobs(s->rt, s->q_head);
        sqlite_drop_waiters(s->rt, s->close_head);
        s->active = NULL;
        s->q_head = s->q_tail = NULL;
        s->q_len = 0;
        s->close_head = s->close_tail = NULL;
        s->in_flight = 0;
        if (s->orphan)
            sqlite_destroy(s);
    }
}

static void sqlite_rt_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    sqlite_rt_t *h = (sqlite_rt_t*)opaque, **pp;
    dyn_sqlite_t* s;
    (void)ctx;
    for (s = sqlite_all; s; s = s->all_next) {
        if (s->rt != rt || s->dead)
            continue;
        s->dead = 1;
        s->closing = 1;
        atomic_store_explicit(&s->cancel_flag, 1, memory_order_release);
        sqlite_job_forget(rt, s->active);
        sqlite_job_forget(rt, s->q_head);
        sqlite_waiters_forget(rt, s->close_head);
        if (s->held) {
            s->held = 0;
            dyn_net_reactor_release_rt(rt);
        }
    }
    for (pp = &sqlite_rts; *pp; pp = &(*pp)->next) {
        if (*pp == h) {
            *pp = h->next;
            break;
        }
    }
    free(h);
    dyn_net_reactor_weak_drop(rt);
}

static int sqlite_rt_arm(JSRuntime* rt)
{
    sqlite_rt_t* h;
    for (h = sqlite_rts; h; h = h->next)
        if (h->rt == rt)
            return 0;
    h = (sqlite_rt_t*)malloc(sizeof(*h));
    if (!h)
        return -1;
    h->rt = rt;
    if (JS_AddShutdownSweep(rt, sqlite_rt_sweep, h) < 0) {
        free(h);
        return -1;
    }
    h->next = sqlite_rts;
    sqlite_rts = h;
    dyn_net_reactor_weak_hold();
    return 0;
}

static JSValue sqlite_resolved_undef(JSContext* ctx)
{
    JSValue funcs[2], promise, ret;
    JSValueConst undef = JS_UNDEFINED;
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise))
        return promise;
    ret = JS_Call(ctx, funcs[0], JS_UNDEFINED, 1, &undef);
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

static JSValue sqlite_reject_pending(JSContext* ctx)
{
    JSValue funcs[2], promise, exc, ret;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    exc = JS_GetException(ctx);
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        JS_FreeValue(ctx, exc);
        return JS_EXCEPTION;
    }
    ret = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, (JSValueConst*)&exc);
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, exc);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

static void sqlite_reject_queue(dyn_sqlite_t* s, const char* msg)
{
    dyn_sqlite_job_t* j = s->q_head;
    s->q_head = s->q_tail = NULL;
    s->q_len = 0;
    while (j) {
        dyn_sqlite_job_t* next = j->next;
        if (!s->dead && !JS_HasUncatchableException(j->ctx)) {
            JSValue e, ret;
            JS_ThrowTypeError(j->ctx, "%s", msg);
            e = JS_GetException(j->ctx);
            ret = JS_Call(j->ctx, j->reject, JS_UNDEFINED, 1, (JSValueConst*)&e);
            if (JS_IsException(ret) && !JS_HasUncatchableException(j->ctx))
                JS_FreeValue(j->ctx, JS_GetException(j->ctx));
            JS_FreeValue(j->ctx, ret);
            JS_FreeValue(j->ctx, e);
        }
        sqlite_job_free(s->rt, j);
        j = next;
    }
}

static void sqlite_resolve_close_waiters(dyn_sqlite_t* s)
{
    dyn_sqlite_close_waiter_t* w = s->close_head;
    s->close_head = s->close_tail = NULL;
    while (w) {
        dyn_sqlite_close_waiter_t* next = w->next;
        if (!s->dead && !JS_HasUncatchableException(w->ctx)) {
            JSValueConst undef = JS_UNDEFINED;
            JSValue ret = JS_Call(w->ctx, w->resolve, JS_UNDEFINED, 1, &undef);
            if (JS_IsException(ret) && !JS_HasUncatchableException(w->ctx))
                JS_FreeValue(w->ctx, JS_GetException(w->ctx));
            JS_FreeValue(w->ctx, ret);
        }
        JS_FreeValueRT(s->rt, w->resolve);
        JS_FreeValueRT(s->rt, w->reject);
        free(w);
        w = next;
    }
}

void sqlite_async_dispose(dyn_sqlite_t* s)
{
    s->pinned = 0;
    s->self = JS_UNDEFINED;
    s->orphan = 1;
    s->closing = 1;
    sqlite_reject_queue(s, "SQLite: closed");
    if (!s->in_flight && !s->pumping) {
        sqlite_close_db(s);
        sqlite_resolve_close_waiters(s);
        if (s->held) {
            s->held = 0;
            dyn_net_reactor_release_rt(s->rt);
        }
        sqlite_destroy(s);
    }
}

static int sqlite_async_progress(void* ud)
{
    dyn_sqlite_t* s = (dyn_sqlite_t*)ud;
    return atomic_load_explicit(&s->cancel_flag, memory_order_acquire) != 0 ? 1 : 0;
}

static void job_set_err(dyn_sqlite_job_t* j, sqlite_err_kind_t kind, const char* msg)
{
    j->err_kind = kind;
    snprintf(j->err_msg, sizeof(j->err_msg), "%s", msg);
}

static int job_add_bytes(dyn_sqlite_job_t* j, size_t n)
{
    if (n > SQL_ASYNC_MAX_RESULT_BYTES || j->result_bytes > SQL_ASYNC_MAX_RESULT_BYTES - n) {
        job_set_err(j, SQL_ERR_RANGE, "SQLite: async result exceeds byte cap");
        return -1;
    }
    j->result_bytes += n;
    return 0;
}

static int job_collect_row(dyn_sqlite_job_t* j, sqlite3_stmt* st)
{
    int c;
    sqlite_cparam_t* row;

    if (j->nrows == 0 && !j->col_names) {
        int ncols = sqlite3_column_count(st);
        if (ncols > 0) {
            char** names = (char**)calloc((size_t)ncols, sizeof(char*));
            if (!names) {
                job_set_err(j, SQL_ERR_OOM, "out of memory");
                return -1;
            }
            j->ncols = ncols;
            j->col_names = names;
            for (c = 0; c < ncols; c++) {
                const char* cn = sqlite3_column_name(st, c);
                size_t len = cn ? strlen(cn) : 0;
                char* copy = (char*)malloc(len + 1);
                if (!copy) {
                    job_set_err(j, SQL_ERR_OOM, "out of memory");
                    return -1;
                }
                if (cn)
                    memcpy(copy, cn, len);
                copy[len] = '\0';
                names[c] = copy;
            }
        }
    }

    if (j->ncols > 0) {
        if (j->nrows == j->cap_rows) {
            size_t ncap = j->cap_rows ? j->cap_rows * 2 : 16;
            size_t total_cells;
            sqlite_cparam_t* nc;
            if (j->kind == SQL_JOB_QUERY_ONE)
                ncap = 1;
            if (ncap > SIZE_MAX / (size_t)j->ncols
                || ncap * (size_t)j->ncols > SIZE_MAX / sizeof(sqlite_cparam_t)) {
                job_set_err(j, SQL_ERR_OOM, "out of memory");
                return -1;
            }
            total_cells = ncap * (size_t)j->ncols;
            if (total_cells * sizeof(sqlite_cparam_t) > SQL_ASYNC_MAX_RESULT_BYTES) {
                job_set_err(j, SQL_ERR_RANGE, "SQLite: async result exceeds byte cap");
                return -1;
            }
            nc = (sqlite_cparam_t*)realloc(j->cells, total_cells * sizeof(sqlite_cparam_t));
            if (!nc) {
                job_set_err(j, SQL_ERR_OOM, "out of memory");
                return -1;
            }
            j->cells = nc;
            j->cap_rows = ncap;
        }
        row = j->cells + j->nrows * (size_t)j->ncols;
        memset(row, 0, (size_t)j->ncols * sizeof(sqlite_cparam_t));
        for (c = 0; c < j->ncols; c++) {
            switch (sqlite3_column_type(st, c)) {
            case SQLITE_INTEGER:
                row[c].kind = SQL_CP_INT;
                row[c].i = sqlite3_column_int64(st, c);
                break;
            case SQLITE_FLOAT:
                row[c].kind = SQL_CP_DOUBLE;
                row[c].d = sqlite3_column_double(st, c);
                break;
            case SQLITE_NULL:
                row[c].kind = SQL_CP_NULL;
                break;
            case SQLITE_BLOB: {
                const void* b = sqlite3_column_blob(st, c);
                int n = sqlite3_column_bytes(st, c);
                size_t bn = (size_t)(n > 0 ? n : 0);
                if (job_add_bytes(j, bn) < 0)
                    goto row_fail;
                row[c].bytes = (uint8_t*)malloc(bn ? bn : 1);
                if (!row[c].bytes) {
                    job_set_err(j, SQL_ERR_OOM, "out of memory");
                    goto row_fail;
                }
                if (bn && b)
                    memcpy(row[c].bytes, b, bn);
                row[c].kind = SQL_CP_BLOB;
                row[c].blen = bn;
                break;
            }
            default: {
                const unsigned char* t = sqlite3_column_text(st, c);
                int n = sqlite3_column_bytes(st, c);
                size_t tn = (size_t)(n > 0 ? n : 0);
                if (job_add_bytes(j, tn) < 0)
                    goto row_fail;
                row[c].bytes = (uint8_t*)malloc(tn ? tn : 1);
                if (!row[c].bytes) {
                    job_set_err(j, SQL_ERR_OOM, "out of memory");
                    goto row_fail;
                }
                if (tn && t)
                    memcpy(row[c].bytes, t, tn);
                row[c].kind = SQL_CP_TEXT;
                row[c].blen = tn;
                break;
            }
            }
        }
    }
    j->nrows++;
    return 0;

row_fail:
    while (c-- > 0) {
        free(row[c].bytes);
        row[c].bytes = NULL;
    }
    return -1;
}

static void worker_run_rest(dyn_sqlite_t* s, dyn_sqlite_job_t* j, const char* tail)
{
    sqlite3_stmt* st = NULL;
    const char* p = tail;
    int rc;

    while (p && *p) {
        while (*p == ';')
            p++;
        if (!*p)
            break;
        if (sqlite3_prepare_v2(s->db, p, -1, &st, &p) != SQLITE_OK) {
            if (sqlite3_errcode(s->db) == SQLITE_INTERRUPT || atomic_load_explicit(&s->cancel_flag, memory_order_acquire))
                job_set_err(j, SQL_ERR_INTERRUPT, "SQLite: interrupted");
            else {
                snprintf(j->err_msg, sizeof(j->err_msg), "SQLite: prepare failed: %s", sqlite3_errmsg(s->db));
                j->err_kind = SQL_ERR_INTERNAL;
            }
            return;
        }
        if (!st)
            continue;
        if (sqlite3_bind_parameter_count(st) > 0) {
            sqlite3_finalize(st);
            job_set_err(j, SQL_ERR_RANGE,
                "SQLite: only the first statement of a multi-statement exec can take parameters");
            return;
        }
        {
            int base = sqlite3_total_changes(s->db);
            while ((rc = sqlite3_step(st)) == SQLITE_ROW)
                continue;
            if (rc != SQLITE_DONE) {
                if (rc == SQLITE_INTERRUPT || atomic_load_explicit(&s->cancel_flag, memory_order_acquire))
                    job_set_err(j, SQL_ERR_INTERRUPT, "SQLite: interrupted");
                else {
                    snprintf(j->err_msg, sizeof(j->err_msg), "SQLite: step failed: %s", sqlite3_errmsg(s->db));
                    j->err_kind = SQL_ERR_INTERNAL;
                }
                sqlite3_finalize(st);
                return;
            }
            if (sqlite3_total_changes(s->db) != base)
                j->changes += sqlite3_changes(s->db);
        }
        sqlite3_finalize(st);
    }
}

static void worker_exec_many(dyn_sqlite_t* s, dyn_sqlite_job_t* j)
{
    sqlite3_stmt* st = NULL;
    const char* tail = NULL;
    uint32_t hash = sql_hash(j->sql, j->sqllen);
    sql_cache_ent_t* ent = sql_cache_find(s, j->sql, j->sqllen, hash);
    int cached = 0, want, i, rc;
    uint32_t r;

    if (ent) {
        st = ent->st;
        sqlite3_reset(st);
        cached = 1;
    } else {
        if (sqlite3_prepare_v2(s->db, j->sql, -1, &st, &tail) != SQLITE_OK) {
            snprintf(j->err_msg, sizeof(j->err_msg), "SQLite: prepare failed: %s", sqlite3_errmsg(s->db));
            j->err_kind = SQL_ERR_INTERNAL;
            return;
        }
        if (!st) {
            job_set_err(j, SQL_ERR_RANGE, "SQLite: execMany needs a statement");
            return;
        }
        if (!sql_tail_empty(tail)) {
            sqlite3_finalize(st);
            job_set_err(j, SQL_ERR_RANGE,
                "SQLite: execMany runs one statement; this text carries a second");
            return;
        }
        if (sql_cache_put(s, j->sql, j->sqllen, hash, st) == 0)
            cached = 1;
    }

    if (j->batch_nrows == 0) {
        if (cached)
            sqlite3_reset(st);
        else
            sqlite3_finalize(st);
        return;
    }

    want = sqlite3_bind_parameter_count(st);
    if (sqlite3_exec(s->db, "SAVEPOINT dyna_execmany", NULL, NULL, NULL) != SQLITE_OK) {
        snprintf(j->err_msg, sizeof(j->err_msg),
            "SQLite: execMany could not open its savepoint: %s", sqlite3_errmsg(s->db));
        j->err_kind = SQL_ERR_INTERNAL;
        if (!cached)
            sqlite3_finalize(st);
        return;
    }

    for (r = 0; r < j->batch_nrows; r++) {
        int base;
        int nparam = j->batch_counts[r];
        if (nparam != want) {
            snprintf(j->err_msg, sizeof(j->err_msg),
                "SQLite: execMany row %u: statement takes %d parameters, %d given",
                r, want, nparam);
            j->err_kind = SQL_ERR_RANGE;
            goto fail;
        }
        for (i = 0; i < nparam; i++) {
            if (sqlite_bind_cparam_raw(st, i + 1, &j->batch_params[r][i]) != SQLITE_OK) {
                snprintf(j->err_msg, sizeof(j->err_msg),
                    "SQLite: cannot bind parameter %d", i + 1);
                j->err_kind = SQL_ERR_INTERNAL;
                goto fail;
            }
        }
        base = sqlite3_total_changes(s->db);
        while ((rc = sqlite3_step(st)) == SQLITE_ROW)
            continue;
        if (rc != SQLITE_DONE) {
            if (rc == SQLITE_INTERRUPT || atomic_load_explicit(&s->cancel_flag, memory_order_acquire))
                job_set_err(j, SQL_ERR_INTERRUPT, "SQLite: interrupted");
            else {
                snprintf(j->err_msg, sizeof(j->err_msg),
                    "SQLite: execMany row %u: step failed: %s", r, sqlite3_errmsg(s->db));
                j->err_kind = SQL_ERR_INTERNAL;
            }
            goto fail;
        }
        if (sqlite3_total_changes(s->db) != base)
            j->changes += sqlite3_changes(s->db);
        sqlite3_reset(st);
    }

    if (sqlite3_exec(s->db, "RELEASE dyna_execmany", NULL, NULL, NULL) != SQLITE_OK) {
        snprintf(j->err_msg, sizeof(j->err_msg),
            "SQLite: execMany could not release its savepoint: %s", sqlite3_errmsg(s->db));
        j->err_kind = SQL_ERR_INTERNAL;
        goto fail;
    }
    if (cached)
        sqlite3_reset(st);
    else
        sqlite3_finalize(st);
    return;

fail:
    if (cached) {
        sqlite3_reset(st);
        sqlite3_clear_bindings(st);
    } else
        sqlite3_finalize(st);
    sqlite3_progress_handler(s->db, 0, NULL, NULL);
    sqlite3_exec(s->db, "ROLLBACK TO dyna_execmany; RELEASE dyna_execmany",
        NULL, NULL, NULL);
    sqlite3_progress_handler(s->db, SQL_PROGRESS_OPS, sqlite_async_progress, s);
}

static void worker_run_single(dyn_sqlite_t* s, dyn_sqlite_job_t* j)
{
    sqlite3_stmt* st = NULL;
    const char* tail = NULL;
    uint32_t hash = sql_hash(j->sql, j->sqllen);
    sql_cache_ent_t* ent = sql_cache_find(s, j->sql, j->sqllen, hash);
    int cached = 0, want, i, rc, changes_base;
    int want_rows = j->kind == SQL_JOB_QUERY ? 1 : (j->kind == SQL_JOB_QUERY_ONE ? 2 : 0);

    if (ent) {
        st = ent->st;
        sqlite3_reset(st);
        cached = 1;
    } else {
        if (sqlite3_prepare_v2(s->db, j->sql, -1, &st, &tail) != SQLITE_OK) {
            if (sqlite3_errcode(s->db) == SQLITE_INTERRUPT || atomic_load_explicit(&s->cancel_flag, memory_order_acquire))
                job_set_err(j, SQL_ERR_INTERRUPT, "SQLite: interrupted");
            else {
                snprintf(j->err_msg, sizeof(j->err_msg),
                    "SQLite: prepare failed: %s", sqlite3_errmsg(s->db));
                j->err_kind = SQL_ERR_INTERNAL;
            }
            return;
        }
        if (!st)
            return;
        if (want_rows > 0 && !sql_tail_empty(tail)) {
            sqlite3_finalize(st);
            job_set_err(j, SQL_ERR_RANGE,
                "SQLite: query runs one statement; this text carries a second -- split them or use exec()");
            return;
        }
    }

    want = sqlite3_bind_parameter_count(st);
    if (j->has_params) {
        if (j->nparams != want) {
            snprintf(j->err_msg, sizeof(j->err_msg),
                "SQLite: statement takes %d parameters, %d given", want, j->nparams);
            j->err_kind = SQL_ERR_RANGE;
            if (cached)
                sqlite3_reset(st);
            else
                sqlite3_finalize(st);
            return;
        }
        for (i = 0; i < j->nparams; i++) {
            if (sqlite_bind_cparam_raw(st, i + 1, &j->params[i]) != SQLITE_OK) {
                snprintf(j->err_msg, sizeof(j->err_msg),
                    "SQLite: cannot bind parameter %d", i + 1);
                j->err_kind = SQL_ERR_INTERNAL;
                if (cached)
                    sqlite3_reset(st);
                else
                    sqlite3_finalize(st);
                return;
            }
        }
    } else if (want > 0) {
        snprintf(j->err_msg, sizeof(j->err_msg),
            "SQLite: statement takes %d parameters, none given", want);
        j->err_kind = SQL_ERR_RANGE;
        if (cached)
            sqlite3_reset(st);
        else
            sqlite3_finalize(st);
        return;
    }

    changes_base = sqlite3_total_changes(s->db);
    while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
        if (!want_rows)
            continue;
        if (want_rows == 1 && j->max_rows > 0 && j->nrows >= (size_t)j->max_rows) {
            snprintf(j->err_msg, sizeof(j->err_msg),
                "SQLite: result exceeds maxRows (%lld); add a LIMIT or raise the cap",
                (long long)j->max_rows);
            j->err_kind = SQL_ERR_RANGE;
            if (cached)
                sqlite3_reset(st);
            else
                sqlite3_finalize(st);
            return;
        }
        if (job_collect_row(j, st) < 0) {
            if (cached)
                sqlite3_reset(st);
            else
                sqlite3_finalize(st);
            return;
        }
        if (want_rows == 2) {
            rc = SQLITE_DONE;
            break;
        }
    }

    if (rc != SQLITE_DONE) {
        if (rc == SQLITE_INTERRUPT || atomic_load_explicit(&s->cancel_flag, memory_order_acquire))
            job_set_err(j, SQL_ERR_INTERRUPT, "SQLite: interrupted");
        else {
            snprintf(j->err_msg, sizeof(j->err_msg),
                "SQLite: step failed: %s", sqlite3_errmsg(s->db));
            j->err_kind = SQL_ERR_INTERNAL;
        }
        if (cached) {
            sql_cache_drop_stmt(s, st);
            sqlite3_finalize(st);
        } else
            sqlite3_finalize(st);
        return;
    }

    if (sqlite3_total_changes(s->db) != changes_base)
        j->changes = sqlite3_changes(s->db);

    if (cached) {
        sqlite3_reset(st);
    } else {
        if (!want_rows && tail && !sql_tail_empty(tail)) {
            sqlite3_finalize(st);
            worker_run_rest(s, j, tail);
            return;
        }
        if (tail && sql_tail_empty(tail)) {
            if (sql_cache_put(s, j->sql, j->sqllen, hash, st) < 0)
                sqlite3_finalize(st);
        } else
            sqlite3_finalize(st);
    }
}

static void sqlite_async_work(void* arg)
{
    dyn_sqlite_t* s = (dyn_sqlite_t*)arg;
    dyn_sqlite_job_t* j = s->active;
    if (!j || !s->db)
        return;
    sqlite3_progress_handler(s->db, SQL_PROGRESS_OPS, sqlite_async_progress, s);
    if (j->kind == SQL_JOB_EXEC_MANY)
        worker_exec_many(s, j);
    else
        worker_run_single(s, j);
}

static JSValue job_materialize_row(JSContext* ctx, int bigint, const dyn_sqlite_job_t* j, size_t r)
{
    JSValue o = JS_NewObject(ctx);
    const sqlite_cparam_t* cells = j->cells + r * (size_t)j->ncols;
    int c;
    if (JS_IsException(o))
        return o;
    for (c = 0; c < j->ncols; c++) {
        JSValue cv = sqlite_cell_to_js(ctx, bigint, &cells[c]);
        if (JS_IsException(cv)) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        if (j->col_names[c]) {
            if (JS_DefinePropertyValueStr(ctx, o, j->col_names[c], cv, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, o);
                return JS_EXCEPTION;
            }
        } else {
            JS_FreeValue(ctx, cv);
        }
    }
    return o;
}

static JSValue job_materialize_result(JSContext* ctx, int bigint, const dyn_sqlite_job_t* j)
{
    if (j->err_kind != SQL_ERR_NONE) {
        switch (j->err_kind) {
        case SQL_ERR_TYPE:
            return JS_ThrowTypeError(ctx, "%s", j->err_msg);
        case SQL_ERR_RANGE:
            return JS_ThrowRangeError(ctx, "%s", j->err_msg);
        case SQL_ERR_OOM:
            return JS_ThrowOutOfMemory(ctx);
        case SQL_ERR_NONE:
        case SQL_ERR_INTERNAL:
        case SQL_ERR_INTERRUPT:
            return JS_ThrowInternalError(ctx, "%s", j->err_msg);
        }
    }
    if (j->kind == SQL_JOB_EXEC || j->kind == SQL_JOB_EXEC_MANY)
        return JS_NewInt64(ctx, j->changes);
    if (j->kind == SQL_JOB_QUERY_ONE) {
        if (j->nrows == 0)
            return JS_NULL;
        return job_materialize_row(ctx, bigint, j, 0);
    }
    {
        JSValue arr = JS_NewArray(ctx);
        size_t r;
        if (JS_IsException(arr))
            return arr;
        for (r = 0; r < j->nrows; r++) {
            JSValue row = job_materialize_row(ctx, bigint, j, r);
            if (JS_IsException(row)
                || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)r, row, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
        return arr;
    }
}

static void sqlite_async_pump(dyn_sqlite_t* s);

static void sqlite_async_finish_active(dyn_sqlite_t* s)
{
    dyn_sqlite_job_t* j = s->active;
    int was_pumping = s->pumping;
    s->active = NULL;
    s->in_flight = 0;
    if (!j)
        return;
    s->pumping = 1;
    if (!s->dead && !JS_HasUncatchableException(j->ctx)) {
        JSContext* ctx = j->ctx;
        JSValue v = job_materialize_result(ctx, s->bigint, j);
        int bad = 0;
        if (JS_IsException(v)) {
            if (!JS_HasUncatchableException(ctx)) {
                v = JS_GetException(ctx);
                bad = 1;
            }
        }
        if (!JS_HasUncatchableException(ctx)) {
            JSValue ret = JS_Call(ctx, bad ? j->reject : j->resolve,
                JS_UNDEFINED, 1, (JSValueConst*)&v);
            if (JS_IsException(ret) && !JS_HasUncatchableException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
            JS_FreeValue(ctx, ret);
            JS_FreeValue(ctx, v);
        }
    }
    sqlite_job_free(s->rt, j);
    s->pumping = was_pumping;
}

static void sqlite_async_done(void* arg)
{
    dyn_sqlite_t* s = (dyn_sqlite_t*)arg;
    sqlite_async_finish_active(s);
    sqlite_async_pump(s);
}

static void sqlite_async_pump(dyn_sqlite_t* s)
{
    if (s->pumping)
        return;
    s->pumping = 1;
    while (!s->dead && !s->closing && !s->in_flight && s->q_head) {
        dyn_sqlite_job_t* j = s->q_head;
        s->q_head = j->next;
        if (!s->q_head)
            s->q_tail = NULL;
        j->next = NULL;
        s->q_len--;
        s->active = j;
        s->in_flight = 1;
        if (dyn_aio_offload(s->aio, sqlite_async_work, sqlite_async_done, s) < 0) {
            sqlite_async_work(s);
            sqlite_async_finish_active(s);
        }
    }
    s->pumping = 0;
    if (s->in_flight)
        return;
    if (s->closing) {
        sqlite_reject_queue(s, "SQLite: closed");
        sqlite_close_db(s);
        sqlite_resolve_close_waiters(s);
        if (s->held) {
            s->held = 0;
            dyn_net_reactor_release_rt(s->rt);
        }
        if (!s->orphan && !JS_IsUndefined(s->self)) {
            JSValue self = s->self;
            s->self = JS_UNDEFINED;
            s->pinned = 0;
            dyn_res_mark_closed(s->rt, self, dyn_sqlite_class_id);
            dyn_res_unpin(s->rt, self, dyn_sqlite_class_id);
            s->orphan = 1;
        }
        if (s->orphan)
            sqlite_destroy(s);
        return;
    }
    if (!s->q_head) {
        if (s->db)
            sqlite3_progress_handler(s->db, SQL_PROGRESS_OPS, sqlite_progress, s);
        if (s->held) {
            s->held = 0;
            dyn_net_reactor_release_rt(s->rt);
        }
        if (s->pinned && !JS_IsUndefined(s->self)) {
            JSValue self = s->self;
            s->self = JS_UNDEFINED;
            s->pinned = 0;
            dyn_res_unpin(s->rt, self, dyn_sqlite_class_id);
        }
    }
}

static int sqlite_async_hold(JSContext* ctx, JSValueConst this_val, dyn_sqlite_t* s)
{
    if (!s->held) {
        if (sqlite_rt_arm(s->rt) < 0 || dyn_net_on_reactor_free(sqlite_reap) != 0) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        s->aio = dyn_net_reactor_acquire(ctx);
        if (!s->aio) {
            dyn_net_throw_no_reactor(ctx, "SQLite");
            return -1;
        }
        s->held = 1;
    }
    if (!s->pinned) {
        if (dyn_res_pin(ctx, this_val, dyn_sqlite_class_id) < 0) {
            if (s->held && !s->in_flight && !s->q_head) {
                s->held = 0;
                dyn_net_reactor_release_rt(s->rt);
            }
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        s->pinned = 1;
        s->self = this_val;
    }
    return 0;
}

static JSValue sqlite_async_enqueue(JSContext* ctx, JSValueConst this_val,
    dyn_sqlite_t* s, dyn_sqlite_job_t* j)
{
    DynResource* r = (DynResource*)JS_GetOpaque(this_val, dyn_sqlite_class_id);
    JSValue funcs[2], promise;
    if (s->closing || s->closed || !s->db) {
        sqlite_job_free(s->rt, j);
        JS_ThrowTypeError(ctx, "SQLite: closed");
        return sqlite_reject_pending(ctx);
    }
    if (s->txn_depth > 0 || (r && JS_IsNativeBorrowed(ctx, r->use_seq, r->use_span))) {
        sqlite_job_free(s->rt, j);
        JS_ThrowTypeError(ctx,
            "SQLite: cannot run async operation while sync call or transaction is active");
        return sqlite_reject_pending(ctx);
    }
    if (s->q_len >= SQL_ASYNC_MAX_QUEUE) {
        sqlite_job_free(s->rt, j);
        JS_ThrowRangeError(ctx, "SQLite: async queue full (max %u)", SQL_ASYNC_MAX_QUEUE);
        return sqlite_reject_pending(ctx);
    }
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        sqlite_job_free(s->rt, j);
        return promise;
    }
    j->ctx = ctx;
    j->resolve = funcs[0];
    j->reject = funcs[1];
    if (s->dead) {
        sqlite_job_free(s->rt, j);
        return promise;
    }
    if (sqlite_async_hold(ctx, this_val, s) < 0) {
        sqlite_job_free(s->rt, j);
        JS_FreeValue(ctx, promise);
        return sqlite_reject_pending(ctx);
    }
    j->next = NULL;
    if (s->q_tail)
        s->q_tail->next = j;
    else
        s->q_head = j;
    s->q_tail = j;
    s->q_len++;
    sqlite_async_pump(s);
    return promise;
}

static JSValue sqlite_async_submit_single(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, sqlite_job_kind_t kind)
{
    dyn_sqlite_t* s;
    dyn_sqlite_job_t* j;
    const char* sql;
    size_t sqllen;
    sqlite_cparam_t* cps = NULL;
    int nparam = 0, has_params = 0;
    int64_t max_rows = kind == SQL_JOB_QUERY ? (int64_t)SQL_ASYNC_DEFAULT_MAX_ROWS : 0;

    if (argc < 1) {
        JS_ThrowTypeError(ctx, "sql string required");
        return sqlite_reject_pending(ctx);
    }
    sql = JS_ToCStringLen(ctx, &sqllen, argv[0]);
    if (!sql)
        return sqlite_reject_pending(ctx);
    if (strlen(sql) != sqllen) {
        JS_FreeCString(ctx, sql);
        JS_ThrowTypeError(ctx,
            "SQLite: the SQL text contains U+0000; SQLite would stop reading there");
        return sqlite_reject_pending(ctx);
    }
    if (argc > 1 && JS_IsArray(ctx, argv[1])) {
        has_params = 1;
        if (sqlite_params_load(ctx, argv[1], NULL, &cps, &nparam) < 0) {
            JS_FreeCString(ctx, sql);
            return sqlite_reject_pending(ctx);
        }
    }
    if ((kind == SQL_JOB_QUERY || kind == SQL_JOB_QUERY_ONE) && argc > 2 && JS_IsObject(argv[2])) {
        if (sqlite_parse_max_rows(ctx, argv[2], &max_rows) < 0) {
            JS_FreeCString(ctx, sql);
            sqlite_params_release(cps, (uint32_t)nparam, NULL);
            return sqlite_reject_pending(ctx);
        }
    }

    s = (dyn_sqlite_t*)dyn_res_native(ctx, this_val, dyn_sqlite_class_id);
    if (!s) {
        JS_FreeCString(ctx, sql);
        sqlite_params_release(cps, (uint32_t)nparam, NULL);
        return sqlite_reject_pending(ctx);
    }

    j = (dyn_sqlite_job_t*)calloc(1, sizeof(*j));
    if (!j) {
        JS_FreeCString(ctx, sql);
        sqlite_params_release(cps, (uint32_t)nparam, NULL);
        return JS_ThrowOutOfMemory(ctx);
    }
    j->resolve = JS_UNDEFINED;
    j->reject = JS_UNDEFINED;
    j->kind = kind;
    j->sql = (char*)malloc(sqllen + 1);
    if (!j->sql) {
        JS_FreeCString(ctx, sql);
        sqlite_params_release(cps, (uint32_t)nparam, NULL);
        free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(j->sql, sql, sqllen + 1);
    j->sqllen = sqllen;
    JS_FreeCString(ctx, sql);
    j->params = cps;
    j->nparams = nparam;
    j->has_params = has_params;
    j->max_rows = max_rows;

    return sqlite_async_enqueue(ctx, this_val, s, j);
}

static JSValue sqlite_async_exec_many_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_sqlite_t* s;
    dyn_sqlite_job_t* j;
    const char* sql;
    size_t sqllen;
    JSValue* rowv;
    uint32_t nrows, alloc_rows, r;

    if (argc < 2) {
        JS_ThrowTypeError(ctx, "SQLite: execMany(sql, rows)");
        return sqlite_reject_pending(ctx);
    }
    sql = JS_ToCStringLen(ctx, &sqllen, argv[0]);
    if (!sql)
        return sqlite_reject_pending(ctx);
    if (strlen(sql) != sqllen) {
        JS_FreeCString(ctx, sql);
        JS_ThrowTypeError(ctx,
            "SQLite: the SQL text contains U+0000; SQLite would stop reading there");
        return sqlite_reject_pending(ctx);
    }
    if (sql_is_txn_control(sql)) {
        JS_FreeCString(ctx, sql);
        JS_ThrowTypeError(ctx,
            "SQLite: execMany runs a data statement; transaction control goes through exec()");
        return sqlite_reject_pending(ctx);
    }
    if (!JS_IsArray(ctx, argv[1]) || !JS_GetFastArray(ctx, argv[1], &rowv, &nrows)) {
        JS_FreeCString(ctx, sql);
        JS_ThrowTypeError(ctx,
            "SQLite: execMany rows must be a dense array of parameter arrays");
        return sqlite_reject_pending(ctx);
    }
    alloc_rows = nrows;
    for (r = 0; r < alloc_rows; r++) {
        JSValue* pv;
        uint32_t pc;
        if (!JS_GetFastArray(ctx, rowv[r], &pv, &pc)) {
            JS_FreeCString(ctx, sql);
            JS_ThrowTypeError(ctx,
                "SQLite: execMany row %u is not a dense array of parameters", r);
            return sqlite_reject_pending(ctx);
        }
    }

    j = (dyn_sqlite_job_t*)calloc(1, sizeof(*j));
    if (!j) {
        JS_FreeCString(ctx, sql);
        return JS_ThrowOutOfMemory(ctx);
    }
    j->resolve = JS_UNDEFINED;
    j->reject = JS_UNDEFINED;
    j->kind = SQL_JOB_EXEC_MANY;
    j->sql = (char*)malloc(sqllen + 1);
    if (!j->sql) {
        JS_FreeCString(ctx, sql);
        free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(j->sql, sql, sqllen + 1);
    j->sqllen = sqllen;
    JS_FreeCString(ctx, sql);

    if (alloc_rows > 0) {
        j->batch_params = (sqlite_cparam_t**)calloc(alloc_rows, sizeof(sqlite_cparam_t*));
        j->batch_counts = (int*)calloc(alloc_rows, sizeof(int));
        if (!j->batch_params || !j->batch_counts) {
            sqlite_job_free(JS_GetRuntime(ctx), j);
            return JS_ThrowOutOfMemory(ctx);
        }
        for (r = 0; r < alloc_rows; r++) {
            uint32_t cur_nrows = 0, pc = 0;
            JSValue* pv = NULL;
            if (!JS_GetFastArray(ctx, argv[1], &rowv, &cur_nrows) || cur_nrows != alloc_rows) {
                sqlite_job_free(JS_GetRuntime(ctx), j);
                JS_ThrowTypeError(ctx, "SQLite: execMany rows changed during snapshotting");
                return sqlite_reject_pending(ctx);
            }
            if (!JS_GetFastArray(ctx, rowv[r], &pv, &pc)) {
                sqlite_job_free(JS_GetRuntime(ctx), j);
                JS_ThrowTypeError(ctx,
                    "SQLite: execMany row %u is not a dense array of parameters", r);
                return sqlite_reject_pending(ctx);
            }
            if (sqlite_params_load(ctx, rowv[r], NULL, &j->batch_params[r], &j->batch_counts[r]) < 0) {
                j->batch_nrows = r;
                sqlite_job_free(JS_GetRuntime(ctx), j);
                return sqlite_reject_pending(ctx);
            }
            j->batch_nrows = r + 1;
        }
    }

    s = (dyn_sqlite_t*)dyn_res_native(ctx, this_val, dyn_sqlite_class_id);
    if (!s) {
        sqlite_job_free(JS_GetRuntime(ctx), j);
        return sqlite_reject_pending(ctx);
    }
    return sqlite_async_enqueue(ctx, this_val, s, j);
}

JSValue dyn_sqlite_close_async(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    DynResource* r;
    dyn_sqlite_t* s;
    dyn_sqlite_close_waiter_t* w;
    JSValue funcs[2], promise;
    (void)argc;
    (void)argv;

    r = (DynResource*)JS_GetOpaque2(ctx, this_val, dyn_sqlite_class_id);
    if (!r)
        return sqlite_reject_pending(ctx);
    if (r->closed || !r->native)
        return sqlite_resolved_undef(ctx);
    s = (dyn_sqlite_t*)r->native;
    if (JS_IsNativeBorrowed(ctx, r->use_seq, r->use_span) || s->txn_depth > 0) {
        JS_ThrowTypeError(ctx,
            "SQLite: cannot close while busy in transaction or sync call");
        return sqlite_reject_pending(ctx);
    }
    if (s->closed) {
        dyn_res_mark_closed(s->rt, this_val, dyn_sqlite_class_id);
        dyn_res_unpin(s->rt, this_val, dyn_sqlite_class_id);
        return sqlite_resolved_undef(ctx);
    }

    s->closing = 1;
    sqlite_reject_queue(s, "SQLite: closed");

    if (!s->in_flight && !s->pumping) {
        sqlite_close_db(s);
        sqlite_resolve_close_waiters(s);
        if (s->held) {
            s->held = 0;
            dyn_net_reactor_release_rt(s->rt);
        }
        s->pinned = 0;
        s->self = JS_UNDEFINED;
        dyn_res_mark_closed(s->rt, this_val, dyn_sqlite_class_id);
        dyn_res_unpin(s->rt, this_val, dyn_sqlite_class_id);
        s->orphan = 1;
        sqlite_destroy(s);
        return sqlite_resolved_undef(ctx);
    }

    w = (dyn_sqlite_close_waiter_t*)calloc(1, sizeof(*w));
    if (!w)
        return JS_ThrowOutOfMemory(ctx);
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        free(w);
        return promise;
    }
    w->ctx = ctx;
    w->resolve = funcs[0];
    w->reject = funcs[1];
    if (s->close_tail)
        s->close_tail->next = w;
    else
        s->close_head = w;
    s->close_tail = w;
    return promise;
}

typedef struct {
    JSValue db_obj;
} dyn_sqlite_async_view_t;

JSClassID dyn_sqlite_async_class_id;

static void dyn_sqlite_async_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_sqlite_async_view_t* v = (dyn_sqlite_async_view_t*)JS_GetOpaque(
        val, dyn_sqlite_async_class_id);
    if (v) {
        JS_FreeValueRT(rt, v->db_obj);
        free(v);
    }
}

static void dyn_sqlite_async_gc_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    dyn_sqlite_async_view_t* v = (dyn_sqlite_async_view_t*)JS_GetOpaque(
        val, dyn_sqlite_async_class_id);
    if (v)
        JS_MarkValue(rt, v->db_obj, mark_func);
}

static const JSClassDef dyn_sqlite_async_class = {
    "SQLiteAsync",
    .finalizer = dyn_sqlite_async_finalizer,
    .gc_mark = dyn_sqlite_async_gc_mark,
};

static JSValue sqlite_async_view_query(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_sqlite_async_view_t* v = (dyn_sqlite_async_view_t*)JS_GetOpaque2(
        ctx, this_val, dyn_sqlite_async_class_id);
    if (!v)
        return sqlite_reject_pending(ctx);
    return sqlite_async_submit_single(ctx, v->db_obj, argc, argv, SQL_JOB_QUERY);
}

static JSValue sqlite_async_view_query_one(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_sqlite_async_view_t* v = (dyn_sqlite_async_view_t*)JS_GetOpaque2(
        ctx, this_val, dyn_sqlite_async_class_id);
    if (!v)
        return sqlite_reject_pending(ctx);
    return sqlite_async_submit_single(ctx, v->db_obj, argc, argv, SQL_JOB_QUERY_ONE);
}

static JSValue sqlite_async_view_exec(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_sqlite_async_view_t* v = (dyn_sqlite_async_view_t*)JS_GetOpaque2(
        ctx, this_val, dyn_sqlite_async_class_id);
    if (!v)
        return sqlite_reject_pending(ctx);
    return sqlite_async_submit_single(ctx, v->db_obj, argc, argv, SQL_JOB_EXEC);
}

static JSValue sqlite_async_view_exec_many(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_sqlite_async_view_t* v = (dyn_sqlite_async_view_t*)JS_GetOpaque2(
        ctx, this_val, dyn_sqlite_async_class_id);
    if (!v)
        return sqlite_reject_pending(ctx);
    return sqlite_async_exec_many_impl(ctx, v->db_obj, argc, argv);
}

static JSValue sqlite_async_view_close(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_sqlite_async_view_t* v = (dyn_sqlite_async_view_t*)JS_GetOpaque2(
        ctx, this_val, dyn_sqlite_async_class_id);
    if (!v)
        return sqlite_reject_pending(ctx);
    return dyn_sqlite_close_async(ctx, v->db_obj, argc, argv);
}

static const JSCFunctionListEntry dyn_sqlite_async_proto[] = {
    JS_CFUNC_DEF("query", 1, sqlite_async_view_query),
    JS_CFUNC_DEF("queryOne", 1, sqlite_async_view_query_one),
    JS_CFUNC_DEF("exec", 1, sqlite_async_view_exec),
    JS_CFUNC_DEF("execMany", 2, sqlite_async_view_exec_many),
    JS_CFUNC_DEF("close", 0, sqlite_async_view_close),
};

int sqlite_async_init_class(JSContext* ctx)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue proto;
    if (!JS_NewClassID(&dyn_sqlite_async_class_id)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_sqlite_async_class_id)) {
        if (JS_NewClass(rt, dyn_sqlite_async_class_id, &dyn_sqlite_async_class) < 0) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, dyn_sqlite_async_proto,
            countof(dyn_sqlite_async_proto))
        < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, dyn_sqlite_async_class_id, proto);
    return 0;
}

JSValue dyn_sqlite_get_async(JSContext* ctx, JSValueConst this_val)
{
    DynResource* r = (DynResource*)JS_GetOpaque2(ctx, this_val, dyn_sqlite_class_id);
    dyn_sqlite_async_view_t* v;
    JSValue obj;
    if (!r)
        return JS_EXCEPTION;
    v = (dyn_sqlite_async_view_t*)malloc(sizeof(*v));
    if (!v)
        return JS_ThrowOutOfMemory(ctx);
    obj = JS_NewObjectClass(ctx, (int)dyn_sqlite_async_class_id);
    if (JS_IsException(obj)) {
        free(v);
        return obj;
    }
    v->db_obj = JS_DupValue(ctx, this_val);
    JS_SetOpaque(obj, v);
    return obj;
}

#endif
