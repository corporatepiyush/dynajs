#include "mysql-internal.h"
#include "../../core/dyn-errstr.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MYSQL)

#define MYSQL_SAFE_INT_MAX 9007199254740991LL
#define MYSQL_SAFE_INT_MIN (-9007199254740991LL)
#define MYSQL_SAFE_UINT_MAX 9007199254740991ULL
#define MYSQL_STACK_CELLS 32u

static uint32_t mysql_fnv1a(const char* s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h;
}

static int64_t mysql_days_from_civil(int y, unsigned m, unsigned d)
{
    int64_t yr = (int64_t)y - (m <= 2u ? 1 : 0);
    int64_t era = (yr >= 0 ? yr : yr - 399) / 400;
    uint64_t yoe = (uint64_t)(yr - era * 400);
    uint64_t doy = (153u * (m + (m > 2u ? (unsigned)-3 : 9u)) + 2u) / 5u + d - 1u;
    uint64_t doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static int mysql_dt_to_epoch_ms(const mysqlk_dt_t* dt, double* out_ms)
{
    int64_t days;
    int64_t secs;
    if (dt->year == 0 && dt->month == 0 && dt->day == 0)
        return -1;
    if (dt->month < 1u || dt->month > 12u || dt->day < 1u || dt->day > 31u)
        return -1;
    days = mysql_days_from_civil((int)dt->year, dt->month, dt->day);
    secs = days * 86400LL + (int64_t)dt->hour * 3600LL + (int64_t)dt->min * 60LL + (int64_t)dt->sec;
    *out_ms = (double)secs * 1000.0 + (double)(dt->usec / 1000u);
    return 0;
}

static int mysql_parse_text_dt(const uint8_t* p, size_t n, mysqlk_dt_t* dt)
{
    unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0, us = 0;
    size_t i = 0;
    memset(dt, 0, sizeof *dt);
    if (n < 10u || p[4] != '-' || p[7] != '-')
        return -1;
    for (i = 0; i < 4u; i++) {
        if (p[i] < '0' || p[i] > '9')
            return -1;
        y = y * 10u + (unsigned)(p[i] - '0');
    }
    if (p[5] < '0' || p[5] > '9' || p[6] < '0' || p[6] > '9')
        return -1;
    mo = (unsigned)(p[5] - '0') * 10u + (unsigned)(p[6] - '0');
    if (p[8] < '0' || p[8] > '9' || p[9] < '0' || p[9] > '9')
        return -1;
    d = (unsigned)(p[8] - '0') * 10u + (unsigned)(p[9] - '0');
    i = 10u;
    if (i < n && (p[i] == ' ' || p[i] == 'T')) {
        i++;
        if (n - i < 8u || p[i + 2u] != ':' || p[i + 5u] != ':')
            return -1;
        if (p[i] < '0' || p[i] > '9' || p[i + 1u] < '0' || p[i + 1u] > '9'
            || p[i + 3u] < '0' || p[i + 3u] > '9' || p[i + 4u] < '0' || p[i + 4u] > '9'
            || p[i + 6u] < '0' || p[i + 6u] > '9' || p[i + 7u] < '0' || p[i + 7u] > '9')
            return -1;
        h = (unsigned)(p[i] - '0') * 10u + (unsigned)(p[i + 1u] - '0');
        mi = (unsigned)(p[i + 3u] - '0') * 10u + (unsigned)(p[i + 4u] - '0');
        s = (unsigned)(p[i + 6u] - '0') * 10u + (unsigned)(p[i + 7u] - '0');
        i += 8u;
        if (i < n && p[i] == '.') {
            unsigned mult = 100000u;
            i++;
            while (i < n && p[i] >= '0' && p[i] <= '9') {
                if (mult > 0) {
                    us += (unsigned)(p[i] - '0') * mult;
                    mult /= 10u;
                }
                i++;
            }
        }
    }
    dt->year = (uint16_t)y;
    dt->month = (uint8_t)mo;
    dt->day = (uint8_t)d;
    dt->hour = (uint8_t)h;
    dt->min = (uint8_t)mi;
    dt->sec = (uint8_t)s;
    dt->usec = us;
    return 0;
}

static int mysql_rbuf_reserve(dyn_mysql_t* g, size_t need)
{
    size_t c = g->rcap;
    uint8_t* n;
    if (need <= c)
        return 0;
    if (c == 0)
        c = 4096u;
    while (c < need) {
        if (c > SIZE_MAX / 2u) {
            c = need;
            break;
        }
        c = c < (1u << 20) ? c * 2u : c + (c / 4u);
    }
    n = (uint8_t*)realloc(g->rbuf, c);
    if (!n)
        return -1;
    g->rbuf = n;
    g->rcap = c;
    return 0;
}

static _Thread_local dyn_mysql_t* mysql_flush_pending[MYSQL_MAX_FLUSH];
static _Thread_local int mysql_n_flush;

void mysql_flush_drop(dyn_mysql_t* g)
{
    int i;
    g->flush_queued = 0;
    for (i = 0; i < mysql_n_flush; i++) {
        if (mysql_flush_pending[i] == g) {
            mysql_flush_pending[i] = mysql_flush_pending[mysql_n_flush - 1];
            mysql_n_flush--;
            return;
        }
    }
}

int mysql_flush(dyn_mysql_t* g)
{
    int rc;
    size_t queued;
    if (g->flush_queued)
        mysql_flush_drop(g);
    if (g->obuf.len == 0 || g->state == MYSQL_ST_CONNECTING || g->state == MYSQL_ST_DEAD || g->fd < 0)
        return 0;
    queued = dyn_aio_queued(g->aio, g->fd);
    if (g->obuf.len > MYSQL_OUT_HIGH_WATER || queued > MYSQL_OUT_HIGH_WATER - g->obuf.len) {
        if (g->obuf_sensitive && g->obuf.p && g->obuf.cap > 0) {
            mysql_wipe(g->obuf.p, g->obuf.cap);
            g->obuf_sensitive = 0;
        }
        mysqlk_buf_reset(&g->obuf);
        return -1;
    }
    rc = dyn_aio_send(g->aio, g->fd, g->obuf.p, g->obuf.len, 0, NULL, NULL);
    if (g->obuf_sensitive && g->obuf.p && g->obuf.cap > 0) {
        mysql_wipe(g->obuf.p, g->obuf.cap);
        g->obuf_sensitive = 0;
    }
    if (rc < 0)
        return -1;
    mysqlk_buf_reset(&g->obuf);
    return 0;
}

static JSValue mysql_flush_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)argc;
    (void)argv;
    while (mysql_n_flush > 0) {
        dyn_mysql_t* g = mysql_flush_pending[0];
        g->cb_depth++;
        mysql_flush_drop(g);
        if (g->state == MYSQL_ST_READY && mysql_flush(g) < 0)
            mysql_fail_all(g, "MySQL: cannot write to the socket", "CONNECTION");
        mysql_cb_exit(g);
    }
    return JS_UNDEFINED;
}

static int mysql_flush_soon(dyn_mysql_t* g)
{
    if (g->obuf.len == 0 || g->state != MYSQL_ST_READY || g->fd < 0)
        return 0;
    if (g->obuf.len >= MYSQL_FLUSH_IMMED_BYTES)
        return mysql_flush(g);
    if (g->flush_queued)
        return 0;
    if (mysql_n_flush >= MYSQL_MAX_FLUSH)
        return mysql_flush(g);
    if (JS_EnqueueJob(g->ctx, mysql_flush_job, 0, NULL) < 0) {
        if (!JS_HasUncatchableException(g->ctx))
            dyn_exc_drop(g->ctx);
        return mysql_flush(g);
    }
    g->flush_queued = 1;
    mysql_flush_pending[mysql_n_flush++] = g;
    return 0;
}

static int mysql_send_pkt(dyn_mysql_t* g, uint8_t* seq, const uint8_t* payload, size_t len)
{
    size_t mark = g->obuf.len;
    if (mysqlk_pkt_write(&g->obuf, seq, payload, len) != MYSQLK_OK) {
        g->obuf.len = mark;
        return -1;
    }
    if (g->state == MYSQL_ST_READY) {
        size_t queued = g->fd >= 0 && g->aio ? dyn_aio_queued(g->aio, g->fd) : 0;
        if (g->obuf.len > MYSQL_OUT_HIGH_WATER || queued > MYSQL_OUT_HIGH_WATER - g->obuf.len) {
            g->obuf.len = mark;
            return -1;
        }
        return mysql_flush_soon(g);
    }
    return mysql_flush(g);
}

static void mysql_send_stmt_close_now(dyn_mysql_t* g, uint32_t stmt_id)
{
    uint8_t pkt[5];
    uint8_t seq = 0;
    if (g->state != MYSQL_ST_READY || g->fd < 0 || stmt_id == 0)
        return;
    pkt[0] = MYSQLK_COM_STMT_CLOSE;
    pkt[1] = (uint8_t)(stmt_id & 0xffu);
    pkt[2] = (uint8_t)((stmt_id >> 8) & 0xffu);
    pkt[3] = (uint8_t)((stmt_id >> 16) & 0xffu);
    pkt[4] = (uint8_t)((stmt_id >> 24) & 0xffu);
    (void)mysql_send_pkt(g, &seq, pkt, sizeof pkt);
}

void mysql_stmt_cache_clear(dyn_mysql_t* g)
{
    for (int i = 0; i < g->nstmts; i++)
        free(g->stmts[i].sql);
    free(g->stmts);
    g->stmts = NULL;
    g->nstmts = 0;
    g->cap_stmts = 0;
}

static dyn_mysql_stmt_t* mysql_stmt_find(dyn_mysql_t* g, const char* sql, size_t sqllen, uint32_t hash)
{
    for (int i = 0; i < g->nstmts; i++) {
        dyn_mysql_stmt_t* st = &g->stmts[i];
        if (st->hash == hash && st->sqllen == sqllen && memcmp(st->sql, sql, sqllen) == 0) {
            st->lru_tick = ++g->lru_clock;
            return st;
        }
    }
    return NULL;
}

static void mysql_stmt_store(dyn_mysql_t* g, const char* sql, size_t sqllen,
    uint32_t stmt_id, uint16_t num_params, uint16_t num_cols)
{
    uint32_t hash;
    char* copy;

    if (g->stmt_cache_max <= 0 || stmt_id == 0)
        return;
    hash = mysql_fnv1a(sql, sqllen);
    for (int i = 0; i < g->nstmts; i++) {
        dyn_mysql_stmt_t* st = &g->stmts[i];
        if (st->hash == hash && st->sqllen == sqllen && memcmp(st->sql, sql, sqllen) == 0) {
            if (st->stmt_id != stmt_id)
                mysql_send_stmt_close_now(g, st->stmt_id);
            st->stmt_id = stmt_id;
            st->num_params = num_params;
            st->num_cols = num_cols;
            st->lru_tick = ++g->lru_clock;
            return;
        }
    }

    copy = (char*)malloc(sqllen + 1u);
    if (!copy)
        return;
    if (sqllen > 0)
        memcpy(copy, sql, sqllen);
    copy[sqllen] = '\0';

    if (g->nstmts >= g->stmt_cache_max) {
        int evict_idx = 0;
        uint64_t best_tick = g->stmts[0].lru_tick;
        for (int i = 1; i < g->nstmts; i++) {
            if (g->stmts[i].lru_tick < best_tick) {
                best_tick = g->stmts[i].lru_tick;
                evict_idx = i;
            }
        }
        mysql_send_stmt_close_now(g, g->stmts[evict_idx].stmt_id);
        free(g->stmts[evict_idx].sql);
        g->stmts[evict_idx].sql = copy;
        g->stmts[evict_idx].sqllen = sqllen;
        g->stmts[evict_idx].hash = hash;
        g->stmts[evict_idx].stmt_id = stmt_id;
        g->stmts[evict_idx].num_params = num_params;
        g->stmts[evict_idx].num_cols = num_cols;
        g->stmts[evict_idx].lru_tick = ++g->lru_clock;
        return;
    }

    dyn_mysql_stmt_t* base = g->stmts;
    if (g->nstmts == g->cap_stmts) {
        int ncap = g->cap_stmts ? g->cap_stmts * 2 : 16;
        if (ncap > g->stmt_cache_max)
            ncap = g->stmt_cache_max;
        dyn_mysql_stmt_t* ns = (dyn_mysql_stmt_t*)realloc(base, (size_t)ncap * sizeof(*ns));
        if (!ns) {
            free(copy);
            return;
        }
        base = ns;
        g->stmts = ns;
        g->cap_stmts = ncap;
    }
    {
        dyn_mysql_stmt_t* st = &base[g->nstmts++];
        st->sql = copy;
        st->sqllen = sqllen;
        st->hash = hash;
        st->stmt_id = stmt_id;
        st->num_params = num_params;
        st->num_cols = num_cols;
        st->lru_tick = ++g->lru_clock;
    }
}

void mysql_params_free(dyn_mysql_param_buf_t* params, uint16_t n)
{
    if (!params)
        return;
    for (uint16_t i = 0; i < n; i++)
        free(params[i].owned);
    free(params);
}

dyn_mysql_req_t* mysql_req_new(int kind)
{
    dyn_mysql_req_t* r = (dyn_mysql_req_t*)calloc(1, sizeof(*r));
    if (!r)
        return NULL;
    r->kind = kind;
    r->resolve = JS_UNDEFINED;
    r->reject = JS_UNDEFINED;
    r->rows = JS_UNDEFINED;
    r->fields = JS_UNDEFINED;
    r->error = JS_UNDEFINED;
    r->iter_obj = JS_UNDEFINED;
    return r;
}

static void mysql_req_free_cols(JSContext* ctx, dyn_mysql_req_t* r)
{
    if (r->fatom) {
        for (uint16_t i = 0; i < r->col_seen; i++)
            JS_FreeAtom(ctx, r->fatom[i]);
        free(r->fatom);
        r->fatom = NULL;
    }
    if (r->tpl) {
        JS_FreeObjectTemplate(ctx, r->tpl);
        r->tpl = NULL;
    }
    free(r->kcols);
    r->kcols = NULL;
    r->col_total = 0;
    r->col_seen = 0;
}

void mysql_req_free(JSContext* ctx, dyn_mysql_req_t* r)
{
    if (!r)
        return;
    JS_FreeValue(ctx, r->resolve);
    JS_FreeValue(ctx, r->reject);
    JS_FreeValue(ctx, r->rows);
    JS_FreeValue(ctx, r->fields);
    JS_FreeValue(ctx, r->error);
    JS_FreeValue(ctx, r->iter_obj);
    mysql_req_free_cols(ctx, r);
    mysql_params_free(r->params, r->nparams);
    free(r->sql);
    free(r->info);
    free(r);
}

void mysql_req_free_rt(JSRuntime* rt, dyn_mysql_req_t* r)
{
    if (!r)
        return;
    JS_FreeValueRT(rt, r->resolve);
    JS_FreeValueRT(rt, r->reject);
    JS_FreeValueRT(rt, r->rows);
    JS_FreeValueRT(rt, r->fields);
    JS_FreeValueRT(rt, r->error);
    JS_FreeValueRT(rt, r->iter_obj);
    if (r->fatom) {
        for (uint16_t i = 0; i < r->col_seen; i++)
            JS_FreeAtomRT(rt, r->fatom[i]);
        free(r->fatom);
    }
    if (r->tpl)
        JS_FreeObjectTemplateRT(rt, r->tpl);
    free(r->kcols);
    mysql_params_free(r->params, r->nparams);
    free(r->sql);
    free(r->info);
    free(r);
}

static void mysql_call_listener(dyn_mysql_t* g, JSValue fn, JSValue arg)
{
    JSContext* ctx = g->ctx;
    if (JS_IsFunction(ctx, fn)) {
        JSValueConst a[1] = { arg };
        g->cb_depth++;
        JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 1, a);
        g->cb_depth--;
        if (JS_IsException(r))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, arg);
}

static void mysql_settle_req(dyn_mysql_t* g, dyn_mysql_req_t* r, int reject, JSValue val)
{
    JSContext* ctx = g->ctx;
    JSValue fn;
    if (JS_IsException(val)) {
        dyn_exc_drop(ctx);
        val = JS_UNDEFINED;
    }
    fn = reject ? r->reject : r->resolve;
    if (r->kind == MYSQL_REQ_CURSOR_OPEN) {
        if (reject)
            mysql_iter_on_open_done(g, r, val);
        else {
            JS_FreeValue(ctx, val);
            mysql_iter_on_open_done(g, r, JS_UNDEFINED);
        }
        mysql_req_free(ctx, r);
        return;
    }
    if (r->kind == MYSQL_REQ_CURSOR_FETCH) {
        if (reject)
            mysql_iter_on_fetch_done(g, r, val);
        else {
            JS_FreeValue(ctx, val);
            mysql_iter_on_fetch_done(g, r, JS_UNDEFINED);
        }
        mysql_req_free(ctx, r);
        return;
    }
    if (JS_IsFunction(ctx, fn)) {
        JSValueConst a[1] = { val };
        g->cb_depth++;
        JSValue res = JS_Call(ctx, fn, JS_UNDEFINED, 1, a);
        g->cb_depth--;
        if (JS_IsException(res))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, res);
    }
    JS_FreeValue(ctx, val);
    mysql_req_free(ctx, r);
}

void mysql_fail_all_val(dyn_mysql_t* g, JSValue err)
{
    JSContext* ctx = g->ctx;
    dyn_mysql_req_t* r;

    if (JS_IsException(err)) {
        dyn_exc_drop(ctx);
        err = JS_UNDEFINED;
    }
    if (g->state == MYSQL_ST_DEAD) {
        JS_FreeValue(ctx, err);
        return;
    }
    g->state = MYSQL_ST_DEAD;
    mysql_flush_drop(g);
    if (g->fd >= 0) {
        dyn_aio_close(g->aio, g->fd);
        g->fd = -1;
    }
    if (g->active) {
        r = g->active;
        g->active = NULL;
        g->npending--;
        mysql_settle_req(g, r, 1, JS_DupValue(ctx, err));
    }
    while (g->qhead) {
        r = g->qhead;
        g->qhead = r->next;
        if (!g->qhead)
            g->qtail = NULL;
        r->next = NULL;
        g->npending--;
        mysql_settle_req(g, r, 1, JS_DupValue(ctx, err));
    }
    mysql_release_if_idle(g);
    if (JS_IsFunction(ctx, g->h_error))
        mysql_call_listener(g, g->h_error, err);
    else
        JS_FreeValue(ctx, err);
    if (g->hooked) {
        dyn_net_off_drain(g);
        g->hooked = 0;
    }
    if (g->aio && !g->released) {
        g->released = 1;
        dyn_net_reactor_release(g->ctx);
    }
}

void mysql_fail_all(dyn_mysql_t* g, const char* msg, const char* code)
{
    JSValue err = mysql_make_error(g->ctx, msg, 0,
        strcmp(code, "CONNECTION") == 0 ? "08S01" : "HY000", code);
    if (JS_IsException(err)) {
        dyn_exc_drop(g->ctx);
        err = JS_UNDEFINED;
    }
    mysql_fail_all_val(g, err);
}

static int mysql_build_auth_response(dyn_mysql_t* g, const char* plugin,
    const uint8_t* scramble, size_t scramble_len,
    uint8_t out[32], size_t* out_len)
{
    const char* pass = g->pass ? g->pass : "";
    size_t pass_len = strlen(pass);

    if (strcmp(plugin, "caching_sha2_password") == 0) {
        if (pass_len == 0) {
            *out_len = 0;
            return 0;
        }
        if (scramble_len < 20u) {
            mysql_fail_all(g, "MySQL: server sent truncated auth scramble", "PROTOCOL");
            return -1;
        }
        mysqlk_caching_sha2_scramble((const uint8_t*)pass, pass_len, scramble, out);
        *out_len = 32u;
        return 0;
    }
    if (strcmp(plugin, "mysql_native_password") == 0) {
        if (!g->tls_active && !g->path && !g->insecure_auth) {
            mysql_fail_all(g,
                "MySQL: mysql_native_password is refused over plaintext TCP (enable tls or insecureAuth)",
                "AUTH");
            return -1;
        }
        if (pass_len == 0) {
            *out_len = 0;
            return 0;
        }
        if (scramble_len < 20u) {
            mysql_fail_all(g, "MySQL: server sent truncated auth scramble", "PROTOCOL");
            return -1;
        }
        mysqlk_native_scramble((const uint8_t*)pass, pass_len, scramble, out);
        *out_len = 20u;
        return 0;
    }
    mysql_fail_all(g, "MySQL: unsupported authentication plugin", "AUTH");
    return -1;
}

static int mysql_send_handshake_resp(dyn_mysql_t* g)
{
    uint8_t auth_resp[32];
    size_t auth_len = 0;
    const char* plugin = g->auth_plugin[0] ? g->auth_plugin : "caching_sha2_password";

    if (mysql_build_auth_response(g, plugin, g->scramble, g->scramble_len, auth_resp, &auth_len) < 0)
        return -1;

    if (mysqlk_build_handshake_resp(&g->obuf, &g->seq, g->client_caps, 0x01000000u,
            MYSQLK_CHARSET_UTF8MB4_0900_AI_CI,
            g->user ? g->user : "", auth_resp, auth_len,
            g->database, plugin)
        != MYSQLK_OK) {
        mysql_wipe(auth_resp, sizeof auth_resp);
        mysql_fail_all(g, "MySQL: out of memory building handshake response", "CONNECTION");
        return -1;
    }
    mysql_wipe(auth_resp, sizeof auth_resp);
    if (mysql_flush(g) < 0) {
        mysql_fail_all(g, "MySQL: cannot send handshake response", "CONNECTION");
        return -1;
    }
    g->state = MYSQL_ST_AUTH;
    return 0;
}

#ifdef CONFIG_TLS
static void mysql_tls_done_inner(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    dyn_mysql_t* g = (dyn_mysql_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;

    if (mysql_gone(g))
        return;
    if (res < 0) {
        g->tls_conn = NULL;
        mysql_fail_all(g, "MySQL: TLS handshake failed", "CONNECTION");
        return;
    }
    g->tls_active = 1;
    g->tls_conn = NULL;
    (void)mysql_send_handshake_resp(g);
}

static void mysql_tls_done(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    dyn_mysql_t* g = (dyn_mysql_t*)ud;
    g->cb_depth++;
    mysql_tls_done_inner(aio, res, buf, len, ud);
    mysql_cb_exit(g);
}

static int mysql_start_tls(dyn_mysql_t* g)
{
    dyn_tls_opts_t to;
    char terr[192];
    dyn_tls_conn_t* t;
    int via_path = (!g->host || !g->host[0]) && g->path;

    memset(&to, 0, sizeof to);
    to.ca_file = g->tls_ca;
    to.insecure = (g->insecure || via_path) ? 1 : 0;
    if (!g->tls_ctx)
        g->tls_ctx = dyn_tls_ctx_client(&to, terr, sizeof terr);
    if (!g->tls_ctx) {
        mysql_fail_all(g, terr, "CONNECTION");
        return -1;
    }
    t = dyn_tls_conn_new(g->tls_ctx, via_path ? NULL : g->host, terr, sizeof terr);
    g->tls_conn = t;
    if (!t) {
        mysql_fail_all(g, terr, "CONNECTION");
        return -1;
    }
    if (dyn_aio_tls_attach(g->aio, g->fd, t, mysql_tls_done, g) < 0) {
        dyn_tls_conn_free(t);
        g->tls_conn = NULL;
        mysql_fail_all(g, "MySQL: TLS handshake failed to start", "CONNECTION");
        return -1;
    }
    if (dyn_aio_tls_start(g->aio, g->fd) < 0) {
        g->tls_conn = NULL;
        mysql_fail_all(g, "MySQL: TLS handshake failed to start", "CONNECTION");
        return -1;
    }
    g->state = MYSQL_ST_TLS_HANDSHAKE;
    return 0;
}
#endif

static void mysql_handle_handshake(dyn_mysql_t* g, const uint8_t* p, size_t plen)
{
    mysqlk_handshake_t hs;
    uint32_t want;

    if (plen > 0 && p[0] == 0xffu) {
        mysqlk_server_err_t se;
        if (mysqlk_parse_err(p, plen, &se) == MYSQLK_OK)
            mysql_fail_all_val(g, mysql_make_server_error(g->ctx, &se));
        else
            mysql_fail_all(g, "MySQL: server rejected connection", "CONNECTION");
        return;
    }
    if (mysqlk_parse_handshake(p, plen, &hs) != MYSQLK_OK) {
        mysql_fail_all(g, "MySQL: malformed initial handshake packet", "PROTOCOL");
        return;
    }

    g->connection_id = hs.connection_id;
    g->server_caps = hs.capabilities;
    g->status_flags = hs.status_flags;
    free(g->server_version);
    g->server_version = (char*)malloc(hs.server_version.len + 1u);
    if (!g->server_version) {
        mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
        return;
    }
    if (hs.server_version.len > 0)
        memcpy(g->server_version, hs.server_version.p, hs.server_version.len);
    g->server_version[hs.server_version.len] = '\0';

    g->scramble_len = hs.scramble_len <= 20u ? hs.scramble_len : 20u;
    if (g->scramble_len > 0)
        memcpy(g->scramble, hs.scramble, g->scramble_len);

    if (hs.auth_plugin.len >= sizeof(g->auth_plugin)) {
        mysql_fail_all(g, "MySQL: unsupported authentication plugin", "AUTH");
        return;
    }
    if (hs.auth_plugin.len > 0) {
        memcpy(g->auth_plugin, hs.auth_plugin.p, hs.auth_plugin.len);
        g->auth_plugin[hs.auth_plugin.len] = '\0';
    } else {
        static const char dflt[] = "caching_sha2_password";
        memcpy(g->auth_plugin, dflt, sizeof dflt);
    }

    want = MYSQLK_CAP_LONG_PASSWORD | MYSQLK_CAP_FOUND_ROWS
        | MYSQLK_CAP_LONG_FLAG | MYSQLK_CAP_PROTOCOL_41
        | MYSQLK_CAP_TRANSACTIONS | MYSQLK_CAP_SECURE_CONN
        | MYSQLK_CAP_PLUGIN_AUTH | MYSQLK_CAP_PLUGIN_AUTH_LENENC
        | MYSQLK_CAP_DEPRECATE_EOF;
    g->client_caps = (hs.capabilities & want) | MYSQLK_CAP_PROTOCOL_41 | MYSQLK_CAP_SECURE_CONN;
    if (g->database && g->database[0])
        g->client_caps |= MYSQLK_CAP_CONNECT_WITH_DB;

    if (g->use_tls) {
#ifdef CONFIG_TLS
        if (!(hs.capabilities & MYSQLK_CAP_SSL)) {
            mysql_fail_all(g, "MySQL: server does not support TLS (CLIENT_SSL not advertised)", "CONNECTION");
            return;
        }
        g->client_caps |= MYSQLK_CAP_SSL;
        if (mysqlk_build_ssl_request(&g->obuf, &g->seq, g->client_caps, 0x01000000u,
                MYSQLK_CHARSET_UTF8MB4_0900_AI_CI)
                != MYSQLK_OK
            || mysql_flush(g) < 0) {
            mysql_fail_all(g, "MySQL: cannot send SSLRequest", "CONNECTION");
            return;
        }
        (void)mysql_start_tls(g);
#else
        mysql_fail_all(g, "MySQL: TLS is not compiled in", "CONNECTION");
#endif
        return;
    }

    (void)mysql_send_handshake_resp(g);
}

static void mysql_handle_auth(dyn_mysql_t* g, const uint8_t* p, size_t plen)
{
    if (plen == 0) {
        mysql_fail_all(g, "MySQL: empty auth packet", "PROTOCOL");
        return;
    }
    if (p[0] == 0x00u) {
        mysqlk_ok_t ok;
        if (mysqlk_parse_ok(p, plen, g->client_caps, &ok) != MYSQLK_OK) {
            mysql_fail_all(g, "MySQL: malformed OK packet during auth", "PROTOCOL");
            return;
        }
        g->status_flags = ok.status_flags;
        g->connect_deadline_ms = 0;
        g->state = MYSQL_ST_READY;
        mysql_pump(g);
        return;
    }
    if (p[0] == 0xffu) {
        mysqlk_server_err_t se;
        if (mysqlk_parse_err(p, plen, &se) == MYSQLK_OK)
            mysql_fail_all_val(g, mysql_make_server_error(g->ctx, &se));
        else
            mysql_fail_all(g, "MySQL: authentication failed", "AUTH");
        return;
    }
    if (p[0] == 0x01u) {
        if (plen == 2u && p[1] == 0x03u) {
            g->state = MYSQL_ST_AUTH_MORE;
            return;
        }
        if (plen == 2u && p[1] == 0x04u) {
            if (strcmp(g->auth_plugin, "caching_sha2_password") != 0) {
                mysql_fail_all(g, "MySQL: unexpected AuthMoreData full-auth request", "AUTH");
                return;
            }
            if (!g->tls_active && !g->path) {
                mysql_fail_all(g,
                    "MySQL: caching_sha2_password full authentication requires TLS or Unix socket",
                    "AUTH");
                return;
            }
            const char* pass = g->pass ? g->pass : "";
            size_t pass_len = strlen(pass);
            g->obuf_sensitive = 1;
            if (mysql_send_pkt(g, &g->seq, (const uint8_t*)pass, pass_len + 1u) < 0) {
                mysql_fail_all(g, "MySQL: cannot send full auth password", "CONNECTION");
                return;
            }
            g->state = MYSQL_ST_AUTH_MORE;
            return;
        }
        mysql_fail_all(g, "MySQL: unexpected AuthMoreData payload", "PROTOCOL");
        return;
    }
    if (p[0] == 0xfeu) {
        mysqlk_str_t plug;
        uint8_t scram[20];
        size_t scram_len = 0;
        char pname[64];
        uint8_t resp[32];
        size_t resp_len = 0;

        if (g->auth_switched) {
            mysql_fail_all(g, "MySQL: repeated AuthSwitchRequest rejected", "AUTH");
            return;
        }
        g->auth_switched = 1;
        if (mysqlk_parse_auth_switch(p, plen, &plug, scram, &scram_len) != MYSQLK_OK
            || plug.len == 0 || plug.len >= sizeof pname) {
            mysql_fail_all(g, "MySQL: malformed AuthSwitchRequest", "PROTOCOL");
            return;
        }
        memcpy(pname, plug.p, plug.len);
        pname[plug.len] = '\0';
        memcpy(g->auth_plugin, pname, plug.len + 1u);
        if (mysql_build_auth_response(g, pname, scram, scram_len, resp, &resp_len) < 0)
            return;
        if (mysql_send_pkt(g, &g->seq, resp, resp_len) < 0) {
            mysql_wipe(resp, sizeof resp);
            mysql_fail_all(g, "MySQL: cannot send AuthSwitchResponse", "CONNECTION");
            return;
        }
        mysql_wipe(resp, sizeof resp);
        g->state = MYSQL_ST_AUTH_MORE;
        return;
    }
    mysql_fail_all(g, "MySQL: unexpected packet during authentication", "PROTOCOL");
}

static JSValue mysql_parse_json_bytes(JSContext* ctx, const uint8_t* p, size_t n)
{
    char sbuf[512];
    char* tmp = sbuf;
    JSValue v;
    if (n >= sizeof sbuf) {
        tmp = (char*)malloc(n + 1u);
        if (!tmp)
            return JS_ThrowOutOfMemory(ctx);
    }
    if (n > 0)
        memcpy(tmp, p, n);
    tmp[n] = '\0';
    v = JS_ParseJSON(ctx, tmp, n, "<mysql-json>");
    if (tmp != sbuf)
        free(tmp);
    return v;
}

static JSValue mysql_decode_text_cell(JSContext* ctx, dyn_mysql_t* g, const mysqlk_cell_t* c)
{
    if (c->is_null)
        return JS_NULL;
    switch (c->type) {
    case MYSQLK_TYPE_NULL:
        return JS_NULL;
    case MYSQLK_TYPE_TINY:
    case MYSQLK_TYPE_SHORT:
    case MYSQLK_TYPE_LONG:
    case MYSQLK_TYPE_INT24:
    case MYSQLK_TYPE_YEAR: {
        char buf[32];
        char* end = NULL;
        if (c->v.str.len == 0 || c->v.str.len >= sizeof buf)
            return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
        memcpy(buf, c->v.str.p, c->v.str.len);
        buf[c->v.str.len] = '\0';
        errno = 0;
        if (c->flags & MYSQLK_FLAG_UNSIGNED) {
            unsigned long long u = strtoull(buf, &end, 10);
            if (errno == 0 && end && *end == '\0' && u <= (unsigned long long)INT64_MAX)
                return JS_NewInt64(ctx, (int64_t)u);
        } else {
            long long v = strtoll(buf, &end, 10);
            if (errno == 0 && end && *end == '\0')
                return JS_NewInt64(ctx, (int64_t)v);
        }
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    }
    case MYSQLK_TYPE_LONGLONG: {
        char buf[32];
        char* end = NULL;
        if (c->v.str.len == 0 || c->v.str.len >= sizeof buf)
            return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
        memcpy(buf, c->v.str.p, c->v.str.len);
        buf[c->v.str.len] = '\0';
        errno = 0;
        if (c->flags & MYSQLK_FLAG_UNSIGNED) {
            unsigned long long u = strtoull(buf, &end, 10);
            if (errno == 0 && end && *end == '\0') {
                if (g->bigint_mode || u > MYSQL_SAFE_UINT_MAX)
                    return JS_NewBigUint64(ctx, (uint64_t)u);
                return JS_NewInt64(ctx, (int64_t)u);
            }
        } else {
            long long v = strtoll(buf, &end, 10);
            if (errno == 0 && end && *end == '\0') {
                if (g->bigint_mode || v < MYSQL_SAFE_INT_MIN || v > MYSQL_SAFE_INT_MAX)
                    return JS_NewBigInt64(ctx, (int64_t)v);
                return JS_NewInt64(ctx, (int64_t)v);
            }
        }
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    }
    case MYSQLK_TYPE_FLOAT:
    case MYSQLK_TYPE_DOUBLE: {
        char buf[64];
        char* end = NULL;
        double d;
        if (c->v.str.len == 0 || c->v.str.len >= sizeof buf)
            return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
        memcpy(buf, c->v.str.p, c->v.str.len);
        buf[c->v.str.len] = '\0';
        d = strtod(buf, &end);
        if (end && *end == '\0')
            return JS_NewFloat64(ctx, d);
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    }
    case MYSQLK_TYPE_JSON:
        if (g->json_parse)
            return mysql_parse_json_bytes(ctx, c->v.str.p, c->v.str.len);
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    case MYSQLK_TYPE_DECIMAL:
    case MYSQLK_TYPE_NEWDECIMAL:
    case MYSQLK_TYPE_TIME:
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    case MYSQLK_TYPE_DATE:
    case MYSQLK_TYPE_DATETIME:
    case MYSQLK_TYPE_TIMESTAMP:
        if (g->dates_native) {
            mysqlk_dt_t dt;
            double ms = 0;
            if (mysql_parse_text_dt(c->v.str.p, c->v.str.len, &dt) == 0
                && mysql_dt_to_epoch_ms(&dt, &ms) == 0)
                return JS_NewDate(ctx, ms);
        }
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    case MYSQLK_TYPE_BIT:
    case MYSQLK_TYPE_TINY_BLOB:
    case MYSQLK_TYPE_MEDIUM_BLOB:
    case MYSQLK_TYPE_LONG_BLOB:
    case MYSQLK_TYPE_BLOB:
    case MYSQLK_TYPE_GEOMETRY:
        if (c->charset == MYSQLK_CHARSET_BINARY || c->type == MYSQLK_TYPE_BIT || c->type == MYSQLK_TYPE_GEOMETRY)
            return dyn_nat_u8_copy(ctx, c->v.str.p, c->v.str.len);
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    default:
        if (c->charset == MYSQLK_CHARSET_BINARY)
            return dyn_nat_u8_copy(ctx, c->v.str.p, c->v.str.len);
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    }
}

static JSValue mysql_decode_bin_cell(JSContext* ctx, dyn_mysql_t* g, const mysqlk_cell_t* c)
{
    if (c->is_null)
        return JS_NULL;
    switch (c->type) {
    case MYSQLK_TYPE_NULL:
        return JS_NULL;
    case MYSQLK_TYPE_TINY:
    case MYSQLK_TYPE_SHORT:
    case MYSQLK_TYPE_LONG:
    case MYSQLK_TYPE_INT24:
    case MYSQLK_TYPE_YEAR:
        if ((c->flags & MYSQLK_FLAG_UNSIGNED) || c->type == MYSQLK_TYPE_YEAR)
            return JS_NewInt64(ctx, (int64_t)c->v.u64);
        return JS_NewInt64(ctx, c->v.i64);
    case MYSQLK_TYPE_LONGLONG:
        if (c->flags & MYSQLK_FLAG_UNSIGNED) {
            if (g->bigint_mode || c->v.u64 > MYSQL_SAFE_UINT_MAX)
                return JS_NewBigUint64(ctx, c->v.u64);
            return JS_NewInt64(ctx, (int64_t)c->v.u64);
        }
        if (g->bigint_mode || c->v.i64 < MYSQL_SAFE_INT_MIN || c->v.i64 > MYSQL_SAFE_INT_MAX)
            return JS_NewBigInt64(ctx, c->v.i64);
        return JS_NewInt64(ctx, c->v.i64);
    case MYSQLK_TYPE_FLOAT:
        return JS_NewFloat64(ctx, (double)c->v.f32);
    case MYSQLK_TYPE_DOUBLE:
        return JS_NewFloat64(ctx, c->v.f64);
    case MYSQLK_TYPE_DATE:
    case MYSQLK_TYPE_DATETIME:
    case MYSQLK_TYPE_TIMESTAMP: {
        char buf[64];
        size_t n;
        if (g->dates_native) {
            double ms = 0;
            if (mysql_dt_to_epoch_ms(&c->v.dt, &ms) == 0)
                return JS_NewDate(ctx, ms);
        }
        n = mysqlk_format_datetime(&c->v.dt, c->type, buf, sizeof buf);
        return JS_NewStringLen(ctx, buf, n);
    }
    case MYSQLK_TYPE_TIME: {
        char buf[64];
        size_t n = mysqlk_format_datetime(&c->v.dt, MYSQLK_TYPE_TIME, buf, sizeof buf);
        return JS_NewStringLen(ctx, buf, n);
    }
    case MYSQLK_TYPE_DECIMAL:
    case MYSQLK_TYPE_NEWDECIMAL:
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    case MYSQLK_TYPE_JSON:
        if (g->json_parse)
            return mysql_parse_json_bytes(ctx, c->v.str.p, c->v.str.len);
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    case MYSQLK_TYPE_BIT:
    case MYSQLK_TYPE_TINY_BLOB:
    case MYSQLK_TYPE_MEDIUM_BLOB:
    case MYSQLK_TYPE_LONG_BLOB:
    case MYSQLK_TYPE_BLOB:
    case MYSQLK_TYPE_GEOMETRY:
        if (c->charset == MYSQLK_CHARSET_BINARY || c->type == MYSQLK_TYPE_BIT || c->type == MYSQLK_TYPE_GEOMETRY)
            return dyn_nat_u8_copy(ctx, c->v.str.p, c->v.str.len);
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    default:
        if (c->charset == MYSQLK_CHARSET_BINARY)
            return dyn_nat_u8_copy(ctx, c->v.str.p, c->v.str.len);
        return JS_NewStringLen(ctx, (const char*)c->v.str.p, c->v.str.len);
    }
}

static JSValue mysql_build_result(JSContext* ctx, dyn_mysql_req_t* r)
{
    JSValue res = JS_NewObject(ctx);
    JSValue rows, fields, insert_id, affected, info;

    if (JS_IsException(res))
        return JS_EXCEPTION;
    rows = JS_IsUndefined(r->rows) ? JS_NewArray(ctx) : JS_DupValue(ctx, r->rows);
    if (JS_IsException(rows)
        || JS_DefinePropertyValueStr(ctx, res, "rows", rows, JS_PROP_C_W_E) < 0)
        goto fail;
    fields = JS_IsUndefined(r->fields) ? JS_NewArray(ctx) : JS_DupValue(ctx, r->fields);
    if (JS_IsException(fields)
        || JS_DefinePropertyValueStr(ctx, res, "fields", fields, JS_PROP_C_W_E) < 0)
        goto fail;
    affected = JS_NewInt64(ctx, (int64_t)r->affected_rows);
    if (JS_IsException(affected)
        || JS_DefinePropertyValueStr(ctx, res, "affectedRows", affected, JS_PROP_C_W_E) < 0)
        goto fail;
    if (r->insert_id > MYSQL_SAFE_UINT_MAX)
        insert_id = JS_NewBigUint64(ctx, r->insert_id);
    else
        insert_id = JS_NewInt64(ctx, (int64_t)r->insert_id);
    if (JS_IsException(insert_id)
        || JS_DefinePropertyValueStr(ctx, res, "insertId", insert_id, JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, res, "warningCount",
            JS_NewUint32(ctx, r->warning_count), JS_PROP_C_W_E)
        < 0)
        goto fail;
    info = JS_NewStringLen(ctx, r->info ? r->info : "", r->info_len);
    if (JS_IsException(info)
        || JS_DefinePropertyValueStr(ctx, res, "info", info, JS_PROP_C_W_E) < 0)
        goto fail;
    return res;
fail:
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static void mysql_finish_active(dyn_mysql_t* g, int reject, JSValue val)
{
    dyn_mysql_req_t* r = g->active;
    if (!r) {
        JS_FreeValue(g->ctx, val);
        return;
    }
    if (r->close_stmt_after && r->stmt_id && g->state == MYSQL_ST_READY)
        mysql_send_stmt_close_now(g, r->stmt_id);
    g->active = NULL;
    g->npending--;
    mysql_settle_req(g, r, reject, val);
    if (!mysql_gone(g)) {
        mysql_release_if_idle(g);
        mysql_pump(g);
    }
}

static int mysql_send_stmt_exec(dyn_mysql_t* g, dyn_mysql_req_t* r, uint8_t flags)
{
    mysqlk_param_t stack_p[16];
    mysqlk_param_t* kparams = stack_p;
    mysqlk_err_t rc;

    if (r->nparams > 16u) {
        kparams = (mysqlk_param_t*)malloc((size_t)r->nparams * sizeof(*kparams));
        if (!kparams) {
            mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
            return -1;
        }
    }
    for (uint16_t i = 0; i < r->nparams; i++)
        kparams[i] = r->params[i].p;

    g->seq = 0;
    {
        size_t mark = g->obuf.len;
        rc = mysqlk_build_stmt_execute(&g->obuf, &g->seq, r->stmt_id, flags, kparams, r->nparams);
        if (kparams != stack_p)
            free(kparams);
        if (rc != MYSQLK_OK) {
            g->obuf.len = mark;
            mysql_fail_all(g, "MySQL: cannot send COM_STMT_EXECUTE", "CONNECTION");
            return -1;
        }
        if (mysql_flush_soon(g) < 0) {
            mysql_fail_all(g, "MySQL: cannot send COM_STMT_EXECUTE", "CONNECTION");
            return -1;
        }
    }
    r->binary_rows = 1;
    r->phase = MYSQL_PHASE_RES_FIRST;
    return 0;
}

static int mysql_send_stmt_prepare(dyn_mysql_t* g, dyn_mysql_req_t* r)
{
    mysqlk_buf_t tmp;
    mysqlk_buf_init(&tmp);
    if (mysqlk_buf_put_u8(&tmp, MYSQLK_COM_STMT_PREPARE) != MYSQLK_OK
        || mysqlk_buf_put_bytes(&tmp, r->sql, r->sqllen) != MYSQLK_OK) {
        mysqlk_buf_free(&tmp);
        mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
        return -1;
    }
    g->seq = 0;
    if (mysql_send_pkt(g, &g->seq, tmp.p, tmp.len) < 0) {
        mysqlk_buf_free(&tmp);
        mysql_fail_all(g, "MySQL: cannot send COM_STMT_PREPARE", "CONNECTION");
        return -1;
    }
    mysqlk_buf_free(&tmp);
    r->phase = MYSQL_PHASE_PREP_OK;
    return 0;
}

static void mysql_prep_finished(dyn_mysql_t* g, dyn_mysql_req_t* r)
{
    uint8_t flags = (r->kind == MYSQL_REQ_CURSOR_OPEN) ? 0x01u : 0x00u;
    if (r->kind == MYSQL_REQ_EXEC) {
        if (g->stmt_cache_max > 0)
            mysql_stmt_store(g, r->sql, r->sqllen, r->stmt_id, r->stmt_num_params, r->stmt_num_cols);
        else
            r->close_stmt_after = 1;
    }
    if (r->stmt_num_params != r->nparams) {
        JSValue err;
        if (r->kind == MYSQL_REQ_CURSOR_OPEN && r->stmt_id) {
            mysql_send_stmt_close_now(g, r->stmt_id);
            r->stmt_id = 0;
        }
        err = mysql_make_error(g->ctx, "MySQL: parameter count mismatch", 0, "HY000", "PARAM_COUNT");
        if (JS_IsException(err)) {
            dyn_exc_drop(g->ctx);
            err = JS_UNDEFINED;
        }
        mysql_finish_active(g, 1, err);
        return;
    }
    (void)mysql_send_stmt_exec(g, r, flags);
}

static int mysql_is_end_of_rows(dyn_mysql_t* g, dyn_mysql_req_t* r, const uint8_t* p, size_t plen)
{
    if (plen == 0 || p[0] != 0xfeu)
        return 0;
    if (r->binary_rows)
        return plen < MYSQLK_MAX_PKT_PAYLOAD;
    if (plen < 9u)
        return 1;
    if ((g->client_caps & MYSQLK_CAP_DEPRECATE_EOF) && plen < MYSQLK_MAX_PKT_PAYLOAD && p[1] == 0 && p[2] == 0)
        return 1;
    return 0;
}

static JSValue mysql_cell_catch(JSContext* ctx, dyn_mysql_req_t* r, JSValue v)
{
    if (JS_IsException(v)) {
        if (JS_HasUncatchableException(ctx))
            return JS_NULL;
        JSValue e = JS_GetException(ctx);
        if (JS_IsUndefined(r->error))
            r->error = e;
        else
            JS_FreeValue(ctx, e);
        return JS_NULL;
    }
    return v;
}

static void mysql_decode_and_push_row(dyn_mysql_t* g, dyn_mysql_req_t* r,
    const mysqlk_col_t* kcols, const JSAtom* fatom, JSObjectTemplate* tpl, uint16_t ncols,
    const uint8_t* p, size_t plen)
{
    JSContext* ctx = g->ctx;
    mysqlk_cell_t stack_cells[MYSQL_STACK_CELLS];
    mysqlk_cell_t* cells = stack_cells;
    mysqlk_err_t rc;
    JSValue row;
    int bin = r->binary_rows;

    if (r->max_rows > 0 && (int64_t)r->rowcount >= r->max_rows) {
        if (JS_IsUndefined(r->error)) {
            JSValue e = mysql_make_error(ctx, "MySQL: result exceeds maxRows", 0, "HY000", "MAX_ROWS");
            if (JS_IsException(e)) {
                dyn_exc_drop(ctx);
                mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
                return;
            }
            r->error = e;
        }
        return;
    }

    r->result_bytes += (uint64_t)plen + 64u;
    if (g->max_result && r->result_bytes > g->max_result) {
        mysql_fail_all(g, "MySQL: result exceeds maxResultBytes", "PROTOCOL");
        return;
    }

    if (ncols > MYSQL_STACK_CELLS) {
        cells = (mysqlk_cell_t*)malloc((size_t)ncols * sizeof(*cells));
        if (!cells) {
            mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
            return;
        }
    }

    rc = bin
        ? mysqlk_decode_bin_row(p, plen, kcols, ncols, cells)
        : mysqlk_decode_text_row(p, plen, kcols, ncols, cells);
    if (rc != MYSQLK_OK) {
        if (cells != stack_cells)
            free(cells);
        mysql_fail_all(g, "MySQL: malformed row packet", "PROTOCOL");
        return;
    }

    if (g->raw) {
        row = JS_NewArray(ctx);
        if (JS_IsException(row)) {
            dyn_exc_drop(ctx);
            if (cells != stack_cells)
                free(cells);
            mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
            return;
        }
        if (bin) {
            for (uint16_t i = 0; i < ncols; i++) {
                JSValue v = mysql_cell_catch(ctx, r, mysql_decode_bin_cell(ctx, g, &cells[i]));
                if (JS_DefinePropertyValueUint32(ctx, row, i, v, JS_PROP_C_W_E) < 0)
                    goto row_oom;
            }
        } else {
            for (uint16_t i = 0; i < ncols; i++) {
                JSValue v = mysql_cell_catch(ctx, r, mysql_decode_text_cell(ctx, g, &cells[i]));
                if (JS_DefinePropertyValueUint32(ctx, row, i, v, JS_PROP_C_W_E) < 0)
                    goto row_oom;
            }
        }
    } else if (tpl) {
        row = JS_NewObjectFromTemplate(ctx, tpl);
        if (JS_IsException(row)) {
            dyn_exc_drop(ctx);
            if (cells != stack_cells)
                free(cells);
            mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
            return;
        }
        if (bin) {
            for (uint16_t i = 0; i < ncols; i++) {
                JSValue v = mysql_cell_catch(ctx, r, mysql_decode_bin_cell(ctx, g, &cells[i]));
                JS_SetTemplateCell(ctx, row, i, v);
            }
        } else {
            for (uint16_t i = 0; i < ncols; i++) {
                JSValue v = mysql_cell_catch(ctx, r, mysql_decode_text_cell(ctx, g, &cells[i]));
                JS_SetTemplateCell(ctx, row, i, v);
            }
        }
    } else {
        row = JS_NewObject(ctx);
        if (JS_IsException(row)) {
            dyn_exc_drop(ctx);
            if (cells != stack_cells)
                free(cells);
            mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
            return;
        }
        if (bin) {
            for (uint16_t i = 0; i < ncols; i++) {
                JSValue v = mysql_cell_catch(ctx, r, mysql_decode_bin_cell(ctx, g, &cells[i]));
                if (fatom && fatom[i] != JS_ATOM_NULL) {
                    if (JS_DefinePropertyValue(ctx, row, fatom[i], v, JS_PROP_C_W_E) < 0)
                        goto row_oom;
                } else {
                    JS_FreeValue(ctx, v);
                }
            }
        } else {
            for (uint16_t i = 0; i < ncols; i++) {
                JSValue v = mysql_cell_catch(ctx, r, mysql_decode_text_cell(ctx, g, &cells[i]));
                if (fatom && fatom[i] != JS_ATOM_NULL) {
                    if (JS_DefinePropertyValue(ctx, row, fatom[i], v, JS_PROP_C_W_E) < 0)
                        goto row_oom;
                } else {
                    JS_FreeValue(ctx, v);
                }
            }
        }
    }

    if (cells != stack_cells)
        free(cells);

    if (JS_DefinePropertyValueUint32(ctx, r->rows, r->rowcount++, row, JS_PROP_C_W_E) < 0) {
        dyn_exc_drop(ctx);
        mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
    }
    return;

row_oom:
    dyn_exc_drop(ctx);
    JS_FreeValue(ctx, row);
    if (cells != stack_cells)
        free(cells);
    mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
}

static void mysql_handle_command_packet(dyn_mysql_t* g, const uint8_t* p, size_t plen)
{
    JSContext* ctx = g->ctx;
    dyn_mysql_req_t* r = g->active;
    int dep_eof = (g->client_caps & MYSQLK_CAP_DEPRECATE_EOF) != 0;

    if (!r || plen == 0)
        return;

    if (r->kind == MYSQL_REQ_PING || r->kind == MYSQL_REQ_RESET || r->kind == MYSQL_REQ_VOID_SQL) {
        if (p[0] == 0x00u) {
            mysqlk_ok_t ok;
            if (mysqlk_parse_ok(p, plen, g->client_caps, &ok) != MYSQLK_OK) {
                mysql_fail_all(g, "MySQL: malformed OK packet", "PROTOCOL");
                return;
            }
            g->status_flags = ok.status_flags;
            if (r->kind == MYSQL_REQ_RESET)
                mysql_stmt_cache_clear(g);
            mysql_finish_active(g, 0, JS_UNDEFINED);
            return;
        }
        if (p[0] == 0xffu) {
            mysqlk_server_err_t se;
            if (mysqlk_parse_err(p, plen, &se) == MYSQLK_OK)
                mysql_finish_active(g, 1, mysql_make_server_error(ctx, &se));
            else
                mysql_fail_all(g, "MySQL: malformed ERR packet", "PROTOCOL");
            return;
        }
        mysql_fail_all(g, "MySQL: unexpected response to command", "PROTOCOL");
        return;
    }

    switch (r->phase) {
    case MYSQL_PHASE_PREP_OK: {
        if (p[0] == 0xffu) {
            mysqlk_server_err_t se;
            if (mysqlk_parse_err(p, plen, &se) == MYSQLK_OK)
                mysql_finish_active(g, 1, mysql_make_server_error(ctx, &se));
            else
                mysql_fail_all(g, "MySQL: malformed ERR packet", "PROTOCOL");
            return;
        }
        mysqlk_stmt_ok_t sok;
        if (mysqlk_parse_stmt_prepare_ok(p, plen, &sok) != MYSQLK_OK) {
            mysql_fail_all(g, "MySQL: malformed COM_STMT_PREPARE_OK", "PROTOCOL");
            return;
        }
        r->stmt_id = sok.stmt_id;
        r->stmt_num_params = sok.num_params;
        r->stmt_num_cols = sok.num_cols;
        r->prep_params_left = sok.num_params;
        r->prep_cols_left = sok.num_cols;
        if (r->prep_params_left > 0)
            r->phase = MYSQL_PHASE_PREP_PARAMS;
        else if (r->prep_cols_left > 0)
            r->phase = MYSQL_PHASE_PREP_COLS;
        else
            mysql_prep_finished(g, r);
        return;
    }

    case MYSQL_PHASE_PREP_PARAMS:
        if (r->prep_params_left > 0)
            r->prep_params_left--;
        if (r->prep_params_left == 0) {
            if (!dep_eof)
                r->phase = MYSQL_PHASE_PREP_PARAMS_EOF;
            else if (r->prep_cols_left > 0)
                r->phase = MYSQL_PHASE_PREP_COLS;
            else
                mysql_prep_finished(g, r);
        }
        return;

    case MYSQL_PHASE_PREP_PARAMS_EOF: {
        mysqlk_eof_t eof;
        if (mysqlk_parse_eof(p, plen, &eof) != MYSQLK_OK) {
            mysql_fail_all(g, "MySQL: expected EOF after prepare params", "PROTOCOL");
            return;
        }
        if (r->prep_cols_left > 0)
            r->phase = MYSQL_PHASE_PREP_COLS;
        else
            mysql_prep_finished(g, r);
        return;
    }

    case MYSQL_PHASE_PREP_COLS:
        if (r->prep_cols_left > 0)
            r->prep_cols_left--;
        if (r->prep_cols_left == 0) {
            if (!dep_eof)
                r->phase = MYSQL_PHASE_PREP_COLS_EOF;
            else
                mysql_prep_finished(g, r);
        }
        return;

    case MYSQL_PHASE_PREP_COLS_EOF: {
        mysqlk_eof_t eof;
        if (mysqlk_parse_eof(p, plen, &eof) != MYSQLK_OK) {
            mysql_fail_all(g, "MySQL: expected EOF after prepare columns", "PROTOCOL");
            return;
        }
        mysql_prep_finished(g, r);
        return;
    }

    case MYSQL_PHASE_RES_FIRST: {
        if (p[0] == 0xffu) {
            mysqlk_server_err_t se;
            if (mysqlk_parse_err(p, plen, &se) == MYSQLK_OK)
                mysql_finish_active(g, 1, mysql_make_server_error(ctx, &se));
            else
                mysql_fail_all(g, "MySQL: malformed ERR packet", "PROTOCOL");
            return;
        }
        if (p[0] == 0x00u) {
            mysqlk_ok_t ok;
            if (mysqlk_parse_ok(p, plen, g->client_caps, &ok) != MYSQLK_OK) {
                mysql_fail_all(g, "MySQL: malformed OK packet", "PROTOCOL");
                return;
            }
            g->status_flags = ok.status_flags;
            r->affected_rows = ok.affected_rows;
            r->insert_id = ok.last_insert_id;
            r->warning_count = ok.warnings;
            if (ok.info.len > 0) {
                r->info = (char*)malloc(ok.info.len + 1u);
                if (r->info) {
                    memcpy(r->info, ok.info.p, ok.info.len);
                    r->info[ok.info.len] = '\0';
                    r->info_len = ok.info.len;
                }
            }
            r->cursor_eof = 1;
            if (r->kind == MYSQL_REQ_CURSOR_OPEN)
                mysql_finish_active(g, 0, JS_UNDEFINED);
            else {
                JSValue res = mysql_build_result(ctx, r);
                if (JS_IsException(res)) {
                    dyn_exc_drop(ctx);
                    mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
                    return;
                }
                mysql_finish_active(g, 0, res);
            }
            return;
        }
        size_t pos = 0;
        uint64_t ncols = 0;
        if (mysqlk_read_lenenc_int(p, plen, &pos, &ncols) != MYSQLK_OK
            || ncols == 0 || ncols > 4096u) {
            mysql_fail_all(g, "MySQL: invalid column count", "PROTOCOL");
            return;
        }
        r->col_total = (uint16_t)ncols;
        r->col_seen = 0;
        r->kcols = (mysqlk_col_t*)calloc((size_t)ncols, sizeof(*r->kcols));
        r->fatom = (JSAtom*)calloc((size_t)ncols, sizeof(*r->fatom));
        r->rows = JS_NewArray(ctx);
        r->fields = JS_NewArray(ctx);
        if (!r->kcols || !r->fatom || JS_IsException(r->rows) || JS_IsException(r->fields)) {
            if (JS_IsException(r->rows))
                r->rows = JS_UNDEFINED;
            if (JS_IsException(r->fields))
                r->fields = JS_UNDEFINED;
            if (JS_HasException(ctx))
                dyn_exc_drop(ctx);
            mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
            return;
        }
        r->phase = MYSQL_PHASE_RES_COLS;
        return;
    }

    case MYSQL_PHASE_RES_COLS: {
        mysqlk_col_t col;
        JSValue f, sv;
        uint16_t idx = r->col_seen;
        if (mysqlk_parse_col_def(p, plen, &col) != MYSQLK_OK) {
            mysql_fail_all(g, "MySQL: malformed column definition", "PROTOCOL");
            return;
        }
        r->kcols[idx].type = col.type;
        r->kcols[idx].flags = col.flags;
        r->kcols[idx].charset = col.charset;
        r->kcols[idx].decimals = col.decimals;
        r->fatom[idx] = JS_NewAtomLen(ctx, (const char*)col.name.p, col.name.len);
        if (r->fatom[idx] == JS_ATOM_NULL) {
            if (JS_HasException(ctx))
                dyn_exc_drop(ctx);
            mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
            return;
        }
        r->col_seen = (uint16_t)(idx + 1u);

        f = JS_NewObject(ctx);
        if (JS_IsException(f)) {
            dyn_exc_drop(ctx);
            mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
            return;
        }
        sv = JS_NewStringLen(ctx, (const char*)col.name.p, col.name.len);
        if (JS_IsException(sv) || JS_DefinePropertyValueStr(ctx, f, "name", sv, JS_PROP_C_W_E) < 0)
            goto col_oom;
        sv = JS_NewStringLen(ctx, (const char*)col.org_name.p, col.org_name.len);
        if (JS_IsException(sv) || JS_DefinePropertyValueStr(ctx, f, "orgName", sv, JS_PROP_C_W_E) < 0)
            goto col_oom;
        sv = JS_NewStringLen(ctx, (const char*)col.table.p, col.table.len);
        if (JS_IsException(sv) || JS_DefinePropertyValueStr(ctx, f, "table", sv, JS_PROP_C_W_E) < 0)
            goto col_oom;
        sv = JS_NewStringLen(ctx, (const char*)col.org_table.p, col.org_table.len);
        if (JS_IsException(sv) || JS_DefinePropertyValueStr(ctx, f, "orgTable", sv, JS_PROP_C_W_E) < 0)
            goto col_oom;
        sv = JS_NewStringLen(ctx, (const char*)col.schema.p, col.schema.len);
        if (JS_IsException(sv) || JS_DefinePropertyValueStr(ctx, f, "schema", sv, JS_PROP_C_W_E) < 0)
            goto col_oom;
        if (JS_DefinePropertyValueStr(ctx, f, "type", JS_NewUint32(ctx, col.type), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, f, "flags", JS_NewUint32(ctx, col.flags), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, f, "charset", JS_NewUint32(ctx, col.charset), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, f, "decimals", JS_NewUint32(ctx, col.decimals), JS_PROP_C_W_E) < 0)
            goto col_oom;
        if (JS_DefinePropertyValueUint32(ctx, r->fields, idx, f, JS_PROP_C_W_E) < 0) {
            if (JS_HasException(ctx))
                dyn_exc_drop(ctx);
            mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
            return;
        }

        if (r->col_seen == r->col_total) {
            if (!g->raw && r->col_total <= MYSQL_ROW_TEMPLATE_MAX_FIELDS) {
                r->tpl = JS_NewObjectTemplate(ctx, r->fatom, r->col_total);
                if (!r->tpl && JS_HasException(ctx))
                    dyn_exc_drop(ctx);
            }
            r->phase = dep_eof ? MYSQL_PHASE_RES_ROWS : MYSQL_PHASE_RES_COLS_EOF;
        }
        return;
    col_oom:
        JS_FreeValue(ctx, f);
        if (JS_HasException(ctx))
            dyn_exc_drop(ctx);
        mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
        return;
    }

    case MYSQL_PHASE_RES_COLS_EOF: {
        mysqlk_eof_t eof;
        if (mysqlk_parse_eof(p, plen, &eof) != MYSQLK_OK) {
            mysql_fail_all(g, "MySQL: expected EOF after column definitions", "PROTOCOL");
            return;
        }
        g->status_flags = eof.status_flags;
        if (r->kind == MYSQL_REQ_CURSOR_OPEN && (eof.status_flags & MYSQLK_STATUS_CURSOR_EXISTS)) {
            r->cursor_eof = (eof.status_flags & MYSQLK_STATUS_LAST_ROW_SENT) ? 1 : 0;
            mysql_finish_active(g, 0, JS_UNDEFINED);
            return;
        }
        r->phase = MYSQL_PHASE_RES_ROWS;
        return;
    }

    case MYSQL_PHASE_RES_ROWS:
    case MYSQL_PHASE_FETCH_ROWS: {
        if (p[0] == 0xffu) {
            mysqlk_server_err_t se;
            if (mysqlk_parse_err(p, plen, &se) == MYSQLK_OK)
                mysql_finish_active(g, 1, mysql_make_server_error(ctx, &se));
            else
                mysql_fail_all(g, "MySQL: malformed ERR packet", "PROTOCOL");
            return;
        }
        if (mysql_is_end_of_rows(g, r, p, plen)) {
            uint16_t sflags = 0;
            uint16_t warns = 0;
            if (dep_eof) {
                mysqlk_ok_t ok;
                if (plen < 7u || mysqlk_parse_ok(p, plen, g->client_caps, &ok) != MYSQLK_OK) {
                    mysql_fail_all(g, "MySQL: malformed end-of-rows OK packet", "PROTOCOL");
                    return;
                }
                sflags = ok.status_flags;
                warns = ok.warnings;
            } else {
                mysqlk_eof_t eof;
                if (plen < 5u || mysqlk_parse_eof(p, plen, &eof) != MYSQLK_OK) {
                    mysql_fail_all(g, "MySQL: malformed end-of-rows EOF packet", "PROTOCOL");
                    return;
                }
                sflags = eof.status_flags;
                warns = eof.warnings;
            }
            g->status_flags = sflags;
            r->warning_count = warns;
            if (r->kind == MYSQL_REQ_CURSOR_OPEN) {
                if ((sflags & MYSQLK_STATUS_CURSOR_EXISTS) && !(sflags & MYSQLK_STATUS_LAST_ROW_SENT))
                    r->cursor_eof = 0;
                else
                    r->cursor_eof = 1;
                if (!JS_IsUndefined(r->error)) {
                    JSValue e = r->error;
                    r->error = JS_UNDEFINED;
                    mysql_finish_active(g, 1, e);
                } else {
                    mysql_finish_active(g, 0, JS_UNDEFINED);
                }
                return;
            }
            if (r->kind == MYSQL_REQ_CURSOR_FETCH) {
                r->cursor_eof = ((sflags & MYSQLK_STATUS_LAST_ROW_SENT) || r->rowcount == 0) ? 1 : 0;
                if (!JS_IsUndefined(r->error)) {
                    JSValue e = r->error;
                    r->error = JS_UNDEFINED;
                    mysql_finish_active(g, 1, e);
                } else {
                    mysql_finish_active(g, 0, JS_UNDEFINED);
                }
                return;
            }
            if (!JS_IsUndefined(r->error)) {
                JSValue e = r->error;
                r->error = JS_UNDEFINED;
                mysql_finish_active(g, 1, e);
            } else {
                JSValue res = mysql_build_result(ctx, r);
                if (JS_IsException(res)) {
                    dyn_exc_drop(ctx);
                    mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
                    return;
                }
                mysql_finish_active(g, 0, res);
            }
            return;
        }
        if (r->phase == MYSQL_PHASE_FETCH_ROWS && r->iter) {
            mysql_decode_and_push_row(g, r, r->iter->kcols, r->iter->fatom, r->iter->tpl,
                r->iter->col_total, p, plen);
        } else {
            mysql_decode_and_push_row(g, r, r->kcols, r->fatom, r->tpl, r->col_total, p, plen);
        }
        return;
    }

    default:
        mysql_fail_all(g, "MySQL: invalid protocol state", "PROTOCOL");
        return;
    }
}

void mysql_pump(dyn_mysql_t* g)
{
    dyn_mysql_req_t* r;

    while (!mysql_gone(g) && g->state == MYSQL_ST_READY && !g->active && g->qhead) {
        r = g->qhead;
        g->qhead = r->next;
        if (!g->qhead)
            g->qtail = NULL;
        r->next = NULL;

        if (r->kind == MYSQL_REQ_STMT_CLOSE) {
            mysql_send_stmt_close_now(g, r->stmt_id);
            g->npending--;
            mysql_req_free(g->ctx, r);
            mysql_release_if_idle(g);
            continue;
        }

        g->active = r;
        if (g->query_timeout_ms > 0)
            r->deadline_ms = dyn_timer_now_ms() + g->query_timeout_ms;

        if (r->kind == MYSQL_REQ_PING) {
            uint8_t cmd = MYSQLK_COM_PING;
            g->seq = 0;
            if (mysql_send_pkt(g, &g->seq, &cmd, 1u) < 0)
                mysql_fail_all(g, "MySQL: cannot send COM_PING", "CONNECTION");
            return;
        }
        if (r->kind == MYSQL_REQ_RESET) {
            uint8_t cmd = MYSQLK_COM_RESET_CONNECTION;
            g->seq = 0;
            if (mysql_send_pkt(g, &g->seq, &cmd, 1u) < 0)
                mysql_fail_all(g, "MySQL: cannot send COM_RESET_CONNECTION", "CONNECTION");
            return;
        }
        if (r->kind == MYSQL_REQ_QUERY || r->kind == MYSQL_REQ_VOID_SQL) {
            mysqlk_buf_t tmp;
            mysqlk_buf_init(&tmp);
            if (mysqlk_buf_put_u8(&tmp, MYSQLK_COM_QUERY) != MYSQLK_OK
                || mysqlk_buf_put_bytes(&tmp, r->sql, r->sqllen) != MYSQLK_OK) {
                mysqlk_buf_free(&tmp);
                mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
                return;
            }
            g->seq = 0;
            if (mysql_send_pkt(g, &g->seq, tmp.p, tmp.len) < 0) {
                mysqlk_buf_free(&tmp);
                mysql_fail_all(g, "MySQL: cannot send COM_QUERY", "CONNECTION");
                return;
            }
            mysqlk_buf_free(&tmp);
            r->binary_rows = 0;
            r->phase = MYSQL_PHASE_RES_FIRST;
            return;
        }
        if (r->kind == MYSQL_REQ_EXEC) {
            if (g->stmt_cache_max > 0) {
                uint32_t hash = mysql_fnv1a(r->sql, r->sqllen);
                dyn_mysql_stmt_t* st = mysql_stmt_find(g, r->sql, r->sqllen, hash);
                if (st) {
                    if (st->num_params != r->nparams) {
                        JSValue err = mysql_make_error(g->ctx, "MySQL: parameter count mismatch",
                            0, "HY000", "PARAM_COUNT");
                        if (JS_IsException(err)) {
                            dyn_exc_drop(g->ctx);
                            err = JS_UNDEFINED;
                        }
                        mysql_finish_active(g, 1, err);
                        return;
                    }
                    r->stmt_id = st->stmt_id;
                    (void)mysql_send_stmt_exec(g, r, 0x00u);
                    return;
                }
            }
            (void)mysql_send_stmt_prepare(g, r);
            return;
        }
        if (r->kind == MYSQL_REQ_CURSOR_OPEN) {
            (void)mysql_send_stmt_prepare(g, r);
            return;
        }
        if (r->kind == MYSQL_REQ_CURSOR_FETCH) {
            uint8_t pkt[9];
            uint32_t sid = r->stmt_id;
            uint32_t n = r->fetch_batch ? r->fetch_batch : 100u;
            r->rows = JS_NewArray(g->ctx);
            if (JS_IsException(r->rows)) {
                r->rows = JS_UNDEFINED;
                dyn_exc_drop(g->ctx);
                mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
                return;
            }
            pkt[0] = MYSQLK_COM_STMT_FETCH;
            pkt[1] = (uint8_t)(sid & 0xffu);
            pkt[2] = (uint8_t)((sid >> 8) & 0xffu);
            pkt[3] = (uint8_t)((sid >> 16) & 0xffu);
            pkt[4] = (uint8_t)((sid >> 24) & 0xffu);
            pkt[5] = (uint8_t)(n & 0xffu);
            pkt[6] = (uint8_t)((n >> 8) & 0xffu);
            pkt[7] = (uint8_t)((n >> 16) & 0xffu);
            pkt[8] = (uint8_t)((n >> 24) & 0xffu);
            g->seq = 0;
            if (mysql_send_pkt(g, &g->seq, pkt, sizeof pkt) < 0) {
                mysql_fail_all(g, "MySQL: cannot send COM_STMT_FETCH", "CONNECTION");
                return;
            }
            r->binary_rows = 1;
            r->phase = MYSQL_PHASE_FETCH_ROWS;
            return;
        }
    }
}

static void mysql_parse_buffered(dyn_mysql_t* g)
{
    if (g->in_parse)
        return;
    g->in_parse = 1;
    while (!mysql_gone(g)) {
        size_t consumed = 0;
        uint8_t pkt_seq = 0;
        const uint8_t* payload = NULL;
        size_t payload_len = 0;
        const uint8_t* full = NULL;
        size_t full_len = 0;
        mysqlk_err_t rc;

        rc = mysqlk_pkt_next(g->rbuf + g->rpos, g->rlen - g->rpos,
            &consumed, &pkt_seq, &payload, &payload_len);
        if (rc == MYSQLK_MORE)
            break;
        if (rc != MYSQLK_OK) {
            g->in_parse = 0;
            mysql_fail_all(g, "MySQL: invalid wire packet", "PROTOCOL");
            return;
        }
        g->rpos += consumed;

        if (pkt_seq != g->seq) {
            g->in_parse = 0;
            mysql_fail_all(g, "MySQL: packet sequence mismatch", "PROTOCOL");
            return;
        }
        g->seq = (uint8_t)(g->seq + 1u);

        rc = mysqlk_reasm_feed(&g->reasm, pkt_seq, payload, payload_len, &full, &full_len);
        if (rc == MYSQLK_MORE)
            continue;
        if (rc != MYSQLK_OK) {
            g->in_parse = 0;
            mysql_fail_all(g, rc == MYSQLK_ERR_LIMIT
                    ? "MySQL: packet exceeds maxMessageBytes"
                    : "MySQL: packet reassembly error",
                "PROTOCOL");
            return;
        }

        if (g->state == MYSQL_ST_HANDSHAKE)
            mysql_handle_handshake(g, full, full_len);
        else if (g->state == MYSQL_ST_AUTH || g->state == MYSQL_ST_AUTH_MORE)
            mysql_handle_auth(g, full, full_len);
        else if (g->state == MYSQL_ST_READY)
            mysql_handle_command_packet(g, full, full_len);

        if (mysql_gone(g)) {
            g->in_parse = 0;
            return;
        }
    }
    if (g->rpos > 0) {
        size_t rem = g->rlen - g->rpos;
        if (rem > 0)
            memmove(g->rbuf, g->rbuf + g->rpos, rem);
        g->rlen = rem;
        g->rpos = 0;
    }
    g->in_parse = 0;
}

static void mysql_on_recv_inner(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    dyn_mysql_t* g = (dyn_mysql_t*)ud;
    (void)aio;

    if (mysql_gone(g))
        return;
    if (res < 0) {
        mysql_fail_all(g, "MySQL: connection error", "CONNECTION");
        return;
    }
    if (res == 0 && len == 0) {
        mysql_fail_all(g, "MySQL: server closed the connection", "CONNECTION");
        return;
    }
    if (!g->in_parse && g->rpos > 0) {
        size_t rem = g->rlen - g->rpos;
        if (rem > 0)
            memmove(g->rbuf, g->rbuf + g->rpos, rem);
        g->rlen = rem;
        g->rpos = 0;
    }
    {
        size_t rbuf_lim = g->maxmsg <= SIZE_MAX - (262144u + 256u)
            ? g->maxmsg + 262144u + 256u
            : SIZE_MAX;
        if (g->rlen - g->rpos + (size_t)len > rbuf_lim) {
            mysql_fail_all(g, "MySQL: receive buffer exceeds limit", "PROTOCOL");
            return;
        }
    }
    if (mysql_rbuf_reserve(g, g->rlen + (size_t)len) < 0) {
        mysql_fail_all(g, "MySQL: out of memory", "CONNECTION");
        return;
    }
    memcpy(g->rbuf + g->rlen, buf, len);
    g->rlen += len;
    mysql_parse_buffered(g);
}

void mysql_on_recv(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    dyn_mysql_t* g = (dyn_mysql_t*)ud;
    g->cb_depth++;
    mysql_on_recv_inner(aio, res, buf, len, ud);
    mysql_cb_exit(g);
}

static void mysql_on_connect_inner(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    dyn_mysql_t* g = (dyn_mysql_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;

    if (mysql_gone(g))
        return;
    if (res < 0) {
        char m[192];
        snprintf(m, sizeof m, "MySQL: connect failed: %s",
            res > -4096 ? dyn_errstr(-res) : "network error");
        mysql_fail_all(g, m, "CONNECTION");
        return;
    }
    g->state = MYSQL_ST_HANDSHAKE;
    g->seq = 0;
    if (dyn_aio_recv(g->aio, g->fd, 0, 1, mysql_on_recv, g) < 0)
        mysql_fail_all(g, "MySQL: cannot read from socket", "CONNECTION");
}

void mysql_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf,
    unsigned len, void* ud)
{
    dyn_mysql_t* g = (dyn_mysql_t*)ud;
    g->cb_depth++;
    mysql_on_connect_inner(aio, res, buf, len, ud);
    mysql_cb_exit(g);
}

static void mysql_tick_inner(void* udata)
{
    dyn_mysql_t* g = (dyn_mysql_t*)udata;
    uint64_t now;
    if (mysql_gone(g))
        return;
    now = dyn_timer_now_ms();
    if (g->connect_deadline_ms && now >= g->connect_deadline_ms) {
        mysql_fail_all(g, "MySQL: connect timed out", "TIMEOUT");
        return;
    }
    if (g->active && g->active->deadline_ms && now >= g->active->deadline_ms)
        mysql_fail_all(g, "MySQL: query timed out", "TIMEOUT");
}

void mysql_tick(void* udata)
{
    dyn_mysql_t* g = (dyn_mysql_t*)udata;
    g->cb_depth++;
    mysql_tick_inner(udata);
    mysql_cb_exit(g);
}

int mysql_enqueue_req(JSContext* ctx, JSValueConst this_val, dyn_mysql_t* g, dyn_mysql_req_t* r)
{
    if (g->npending >= g->maxpending) {
        mysql_req_free(ctx, r);
        JS_ThrowInternalError(ctx, "MySQL: too many pending queries (maxPending=%d)", g->maxpending);
        return -1;
    }
    r->next = NULL;
    if (g->qtail)
        g->qtail->next = r;
    else
        g->qhead = r;
    g->qtail = r;
    g->npending++;
    mysql_hold(ctx, this_val, g);
    if (g->state == MYSQL_ST_READY && !g->active)
        mysql_pump(g);
    return 0;
}

#endif
