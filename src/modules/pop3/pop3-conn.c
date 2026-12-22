#include "pop3-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_POP3)
#include <stdio.h>

#define DEAD(s) ((s)->st == ST_DEAD)
#define POP3_INQ_TRIM (256u << 10)
#define POP3_OUT_MAX (4u * 1024u * 1024u)

pop3_cmd_t* pop3_cmd_new(int kind, unsigned fl)
{
    pop3_cmd_t* c = (pop3_cmd_t*)calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->kind = kind;
    c->fl = fl;
    c->resolve = c->reject = c->rs_pin = JS_UNDEFINED;
    c->rs = NULL;
    return c;
}

static void cmd_free_mem(pop3_cmd_t* c)
{
    if (c->wire) {
        volatile uint8_t* v = c->wire;
        size_t k = c->wn;
        while (k--)
            *v++ = 0;
        free(c->wire);
    }
    free(c->arg);
    free(c);
}

static void cmd_release_js(JSRuntime* rt, pop3_cmd_t* c)
{
    JS_FreeValueRT(rt, c->resolve);
    JS_FreeValueRT(rt, c->reject);
    JS_FreeValueRT(rt, c->rs_pin);
    c->resolve = c->reject = c->rs_pin = JS_UNDEFINED;
    if (c->rs)
        pop3_stream_detach(c);
}

void pop3_cmd_free(JSRuntime* rt, pop3_cmd_t* c)
{
    cmd_release_js(rt, c);
    cmd_free_mem(c);
}

void pop3_cmd_dispose(pop3_t* s, pop3_cmd_t* c)
{
    cmd_release_js(s->rt, c);
    if (c->in_job) {
        c->zombie = 1;
        c->next = s->zombies;
        s->zombies = c;
    } else
        cmd_free_mem(c);
}

void pop3_enqueue(pop3_t* s, pop3_cmd_t* c, int front)
{
    c->next = NULL;
    if (front) {
        c->next = s->qh;
        s->qh = c;
        if (!s->qt)
            s->qt = c;
    } else {
        if (s->qt)
            s->qt->next = c;
        else
            s->qh = c;
        s->qt = c;
    }
}

void pop3_settle(pop3_t* s, pop3_cmd_t* c, int reject, JSValue v)
{
    if (c->kind == K_RETRS) {
        pop3_stream_settle(s, c, reject, v);
    } else {
        JSValue fn = reject ? c->reject : c->resolve;
        if (JS_IsFunction(s->ctx, fn)) {
            JSValueConst a[1] = { v };
            JSValue r = JS_Call(s->ctx, fn, JS_UNDEFINED, 1, a);
            JS_FreeValue(s->ctx, r);
        }
    }
    JS_FreeValue(s->ctx, v);
    pop3_cmd_dispose(s, c);
}

static void write_raw(pop3_t* s, const void* p, size_t n)
{
    size_t q;
    if (DEAD(s) || s->fd < 0 || !n)
        return;
    q = dyn_aio_queued(s->aio, s->fd);
    if (q >= POP3_OUT_MAX || (q > 0 && n > POP3_OUT_MAX - q)) {
        pop3_kill(s, "POP3_CONNECTION", "POP3: outbound write buffer limit exceeded");
        return;
    }
    if (dyn_aio_send(s->aio, s->fd, p, n, 0, NULL, NULL) < 0) {
        pop3_kill(s, "POP3_CONNECTION", "POP3: cannot write to the socket");
        return;
    }
    s->bytes_out += n;
    s->deadline_ms = dyn_timer_now_ms() + s->command_ms;
}

static void flush_unsent(pop3_t* s)
{
    pop3_cmd_t* f;
    for (f = s->fh; f && !DEAD(s); f = f->next) {
        if (!f->built)
            return;
        if (!f->sent) {
            f->sent = 1;
            s->commands++;
            write_raw(s, f->wire, f->wn);
        }
    }
}

static void unlink_fh(pop3_t* s, pop3_cmd_t* c)
{
    pop3_cmd_t** pp;
    for (pp = &s->fh; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            c->next = NULL;
            s->nfh--;
            return;
        }
}

static void close_fd(pop3_t* s)
{
    if (s->fd >= 0) {
        dyn_aio_close(s->aio, s->fd);
        s->fd = -1;
#ifdef CONFIG_TLS
        s->tconn = NULL;
#endif
        s->refs--;
    }
}

static void fail_cmd(pop3_t* s, pop3_cmd_t* c, const char* code, const char* msg)
{
    if (c->fl & CF_INTERNAL)
        pop3_cmd_dispose(s, c);
    else
        pop3_settle(s, c, 1, pop3_error(s->ctx, code, msg, NULL, 0));
}

static void call0(pop3_t* s, JSValue f, JSValue arg)
{
    if (JS_IsFunction(s->ctx, f)) {
        JSValueConst a[1] = { arg };
        JSValue r = JS_Call(s->ctx, f, JS_UNDEFINED, JS_IsUndefined(arg) ? 0 : 1, a);
        if (JS_IsException(r))
            dyn_exc_drop(s->ctx);
        else
            JS_FreeValue(s->ctx, r);
    }
}

void pop3_kill(pop3_t* s, const char* code, const char* msg)
{
    pop3_cmd_t* c;
    JSValue f, g;
    if (DEAD(s))
        return;
    s->st = ST_DEAD;
    s->deadline_ms = s->conn_deadline_ms = 0;
    close_fd(s);
    if (pop3_in_final) {
        while ((c = s->fh) != NULL) {
            s->fh = c->next;
            pop3_cmd_dispose(s, c);
        }
        while ((c = s->qh) != NULL) {
            s->qh = c->next;
            pop3_cmd_dispose(s, c);
        }
        s->qt = NULL;
        s->nfh = 0;
        JS_FreeValueRT(s->rt, s->conn_res);
        JS_FreeValueRT(s->rt, s->conn_rej);
        JS_FreeValueRT(s->rt, s->close_res);
        JS_FreeValueRT(s->rt, s->close_rej);
        s->conn_res = s->conn_rej = s->close_res = s->close_rej = JS_UNDEFINED;
        return;
    }
    if (s->closing && !strcmp(code, "POP3_CONNECTION"))
        code = "POP3_CLOSED";
    if (JS_IsFunction(s->ctx, s->conn_rej)) {
        JSValue e = pop3_error(s->ctx, code, msg, NULL, 0);
        call0(s, s->conn_rej, e);
        JS_FreeValue(s->ctx, e);
    }
    JS_FreeValue(s->ctx, s->conn_res);
    JS_FreeValue(s->ctx, s->conn_rej);
    s->conn_res = s->conn_rej = JS_UNDEFINED;
    while ((c = s->fh) != NULL) {
        s->fh = c->next;
        fail_cmd(s, c, code, msg);
    }
    s->nfh = 0;
    while ((c = s->qh) != NULL) {
        s->qh = c->next;
        fail_cmd(s, c, code, msg);
    }
    s->qt = NULL;
    f = s->close_res;
    g = s->close_rej;
    s->close_res = s->close_rej = JS_UNDEFINED;
    if (s->quit_wait) {
        JSValue e = pop3_error(s->ctx, strcmp(code, "POP3_CLOSED") ? code : "POP3_CONNECTION", "POP3: the connection ended before QUIT was acknowledged; deletions may not have been applied", NULL, 0);
        s->quit_wait = 0;
        call0(s, g, e);
        JS_FreeValue(s->ctx, e);
    } else
        call0(s, f, JS_UNDEFINED);
    JS_FreeValue(s->ctx, f);
    JS_FreeValue(s->ctx, g);
    pop3_release_if_idle(s);
}

static void eof_now(pop3_t* s)
{
    if (s->st == ST_QUIT || s->closing) {
        pop3_kill(s, "POP3_CLOSED", "POP3: closed");
        return;
    }
    pop3_kill(s, "POP3_CONNECTION", "POP3: the server closed the connection");
}

static void job_work(void* arg)
{
    pop3_job_t* j = (pop3_job_t*)arg;
    pop3_t* s = j->s;
    size_t i;
    if (j->n)
        pop3_eng_feed(&s->eng, j);
    if (!j->rc && !j->stopped)
        for (i = 0; i < j->nb; i++)
            pop3_eng_build(&s->eng, j->b[i]);
}

#ifdef CONFIG_TLS
static void on_tls_done(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    pop3_t* s = (pop3_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (DEAD(s))
        return;
    pop3_enter(s);
    if (res < 0)
        pop3_kill(s, "POP3_TLS", "POP3: TLS handshake failed");
    else if (s->tls_wait) {
        s->tls_wait = 0;
        s->tls_on = 1;
        if (s->greeted) {
            pop3_caps_clear(s);
            pop3_step(s);
        }
        pop3_pump(s);
    }
    pop3_leave(s);
}

static int start_tls(pop3_t* s)
{
    dyn_tls_opts_t to;
    char terr[192];
    dyn_tls_conn_t* t;
    memset(&to, 0, sizeof to);
    to.ca_file = s->ca;
    if (!s->tls_ctx)
        s->tls_ctx = dyn_tls_ctx_client(&to, terr, sizeof terr);
    if (!s->tls_ctx) {
        pop3_kill(s, "POP3_TLS", terr);
        return -1;
    }
    t = dyn_tls_conn_new(s->tls_ctx, s->servername ? s->servername : s->host, terr, sizeof terr);
    if (!t) {
        pop3_kill(s, "POP3_TLS", terr);
        return -1;
    }
    if (dyn_aio_tls_attach(s->aio, s->fd, t, on_tls_done, s) < 0) {
        dyn_tls_conn_free(t);
        pop3_kill(s, "POP3_TLS", "POP3: cannot attach the TLS engine");
        return -1;
    }
    s->tls_wait = 1;
    s->tconn = t;
    if (dyn_aio_tls_start(s->aio, s->fd) < 0) {
        pop3_kill(s, "POP3_TLS", "POP3: TLS handshake failed to start");
        return -1;
    }
    s->deadline_ms = dyn_timer_now_ms() + s->command_ms;
    return 0;
}
#endif

static void greeting(pop3_t* s, pop3_frame_t* f)
{
    s->greeted = 1;
    if (f->kind != K_GREET || f->rk != RK_OK) {
        char m[320];
        snprintf(m, sizeof m, "POP3: the server refused the connection: %.*s", (int)(f->textn > 256 ? 256 : f->textn), f->text);
        pop3_kill(s, "POP3_CONNECTION", m);
        return;
    }
    pop3_step(s);
}

static void dispatch(pop3_t* s, pop3_frame_t* f)
{
    pop3_cmd_t* c;
    if (s->fh)
        s->deadline_ms = dyn_timer_now_ms() + s->command_ms;
    if (f->kind == K_GREET) {
        greeting(s, f);
        return;
    }
    c = s->fh;
    if (!c || !c->sent || c->kind != f->kind) {
        pop3_kill(s, "POP3_PROTOCOL", "POP3: a response does not match the command in flight");
        return;
    }
    if (f->rk == RK_CONT) {
        if (f->sasl < 0)
            s->sasl_bad = f->sasl;
        if (f->reply)
            write_raw(s, f->reply, f->replyn);
        return;
    }
    if (f->sasl == -3)
        s->sasl_bad = -3;
    if (f->kind == K_RETRS && f->rk == RK_OK) {
        pop3_stream_data(s, c, f);
        if (f->partial || DEAD(s) || s->fh != c)
            return;
    }
    unlink_fh(s, c);
    pop3_complete(s, c, f);
    if (!DEAD(s))
        flush_unsent(s);
}

static void job_done(void* arg)
{
    pop3_job_t* j = (pop3_job_t*)arg;
    pop3_t* s = j->s;
    pop3_frame_t* f;
    pop3_cmd_t *z, **pp;
    size_t i;
    pop3_enter(s);
    for (i = 0; i < j->nb; i++)
        j->b[i]->in_job = 0;
    for (pp = &s->zombies; (z = *pp) != NULL;) {
        if (!z->in_job) {
            *pp = z->next;
            cmd_free_mem(z);
        } else
            pp = &z->next;
    }
    for (f = j->fh; f && !DEAD(s); f = f->next)
        dispatch(s, f);
    if (!DEAD(s) && j->rc)
        pop3_kill(s, "POP3_PROTOCOL", j->rc == P3_ELONG ? "POP3: a server response is over the configured limits" : j->rc == P3_ENOMEM ? "POP3: out of memory" : j->rc == P3_EORPHAN ? "POP3: unsolicited server response" : "POP3: malformed server response");
    for (i = 0; i < j->nb && !DEAD(s); i++) {
        pop3_cmd_t* c = j->b[i];
        pop3_cmd_t* q;
        int found = 0;
        for (q = s->fh; q; q = q->next)
            if (q == c)
                found = 1;
        if (found && !c->built) {
            int intern = (c->fl & CF_INTERNAL) != 0, k = c->kind;
            unlink_fh(s, c);
            if (j->stopped || j->rc) {
                if (intern)
                    pop3_cmd_dispose(s, c);
                else
                    pop3_settle(s, c, 1, pop3_error(s->ctx, "POP3_CLOSED", "POP3: closed", NULL, 0));
            } else if (intern) {
                pop3_cmd_dispose(s, c);
                pop3_kill(s, k == K_AUTH || k == K_USER || k == K_PASS || k == K_APOP ? "POP3_AUTH" : "POP3_LOCAL",
                    "POP3: cannot encode the credentials (SP in the user name, non-ASCII without UTF8 USER, line over 255 octets) or the setup command");
            } else
                pop3_settle(s, c, 1, pop3_error(s->ctx, "POP3_LOCAL", "POP3: cannot encode the command", NULL, 0));
        }
    }
    if (!DEAD(s))
        flush_unsent(s);
    if (!DEAD(s) && j->stopped) {
        if (j->rest || s->inq[s->inq_idx].n)
            pop3_kill(s, "POP3_TLS", "POP3: data after the STLS +OK (possible command injection)");
        else if (s->tls_wait) {
#ifdef CONFIG_TLS
            s->tls_wait = 0;
            start_tls(s);
#else
            pop3_kill(s, "POP3_TLS", "POP3: built without TLS");
#endif
        }
    }
    pop3_frames_free(j->fh);
    j->fh = j->ft = NULL;
    if (j->inq_slot >= 0) {
        dyn_sb_t* used_sb = &s->inq[j->inq_slot];
        if (used_sb->cap > POP3_INQ_TRIM)
            dyn_sb_free(used_sb);
        else
            used_sb->n = 0;
        j->inq_slot = -1;
    }
    s->busy = 0;
    if (!DEAD(s))
        pop3_rx_resume(s);
    if (!DEAD(s) && s->eof && !s->inq[s->inq_idx].n)
        eof_now(s);
    if (!DEAD(s))
        pop3_pump(s);
    s->refs--;
    pop3_release_if_idle(s);
    pop3_leave(s);
}

static void submit(pop3_t* s, pop3_job_t* j)
{
    j->s = s;
    s->eng.capfl = s->capfl;
    s->busy = 1;
    s->refs++;
    if (dyn_aio_offload_cpu(s->aio, job_work, job_done, j) != 0)
        s->parked = 1;
}

void pop3_run_parked(pop3_t* s)
{
    while (s->parked && dyn_aio_pool_warm(s->aio) != 0) {
        s->parked = 0;
        job_work(&s->job);
        job_done(&s->job);
    }
}

static int can_send(pop3_t* s, const pop3_cmd_t* c)
{
    const pop3_cmd_t* f;
    if (s->tls_wait || s->st == ST_IDLE || s->st == ST_CONNECTING)
        return 0;
    if (s->st == ST_SETUP && !(c->fl & CF_INTERNAL))
        return 0;
    if (s->st == ST_QUIT && c->kind != K_QUIT)
        return 0;
    if (!s->fh)
        return 1;
    if (!s->pipelining || !(s->capfl & CAP_PIPE) || s->st != ST_READY || (c->fl & CF_BARRIER) || s->nfh >= POP3_WINDOW)
        return 0;
    for (f = s->fh; f; f = f->next)
        if (f->fl & CF_BARRIER)
            return 0;
    return 1;
}

void pop3_pump(pop3_t* s)
{
    pop3_job_t* j = NULL;
    if (DEAD(s) || s->busy)
        return;
    if (s->rx_paused && (!s->fh || s->fh->kind != K_RETRS || !s->fh->rs)) {
        pop3_rx_resume(s);
        if (DEAD(s) || s->busy)
            return;
    }
    while (s->qh && can_send(s, s->qh)) {
        pop3_cmd_t *c, *t;
        if (!j) {
            j = &s->job;
            memset(j, 0, sizeof *j);
            j->inq_slot = -1;
        }
        if (j->nb == POP3_BUILD_MAX)
            break;
        c = s->qh;
        s->qh = c->next;
        if (!s->qh)
            s->qt = NULL;
        c->next = NULL;
        if (!s->fh)
            s->fh = c;
        else {
            for (t = s->fh; t->next; t = t->next)
                ;
            t->next = c;
        }
        s->nfh++;
        c->in_job = 1;
        j->b[j->nb++] = c;
    }
    if (s->inq[s->inq_idx].n && !s->tls_wait && !s->rx_paused) {
        int slot = s->inq_idx;
        if (!j) {
            j = &s->job;
            memset(j, 0, sizeof *j);
            j->inq_slot = -1;
        }
        j->inq_slot = slot;
        j->in = (uint8_t*)s->inq[slot].p;
        j->n = s->inq[slot].n;
        s->inq_idx ^= 1;
        s->inq[s->inq_idx].n = 0;
        s->inq[s->inq_idx].oom = 0;
    }
    if (j)
        submit(s, j);
    pop3_release_if_idle(s);
}

static void on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    pop3_t* s = (pop3_t*)ud;
    (void)aio;
    if (DEAD(s))
        return;
    pop3_enter(s);
    if ((res < 0 || (res == 0 && len == 0)) && (s->busy || s->inq[s->inq_idx].n))
        s->eof = 1;
    else if (res < 0 || (res == 0 && len == 0))
        eof_now(s);
    else if ((uint64_t)s->inq[s->inq_idx].n + len > s->eng.p.cfg.body_max + s->eng.p.cfg.line_max + 65536u)
        pop3_kill(s, "POP3_PROTOCOL", "POP3: the server sent more data than the message limit while a parse was running");
    else {
        dyn_sb_t* inq = &s->inq[s->inq_idx];
        s->bytes_in += len;
        if (s->fh && s->fh->kind == K_RETRS)
            s->deadline_ms = dyn_timer_now_ms() + s->command_ms;
        dyn_sb_put(inq, (const char*)buf, len);
        if (inq->oom)
            pop3_kill(s, "POP3_LOCAL", "POP3: out of memory");
        else {
            pop3_pump(s);
            if (!DEAD(s) && s->inq[s->inq_idx].n >= POP3_STREAM_HIGH && s->fh && s->fh->kind == K_RETRS && (s->busy || pop3_stream_held(s)))
                pop3_rx_pause(s);
        }
    }
    pop3_leave(s);
}

void pop3_rx_pause(pop3_t* s)
{
    if (s->rx_paused || DEAD(s) || s->fd < 0)
        return;
    dyn_aio_cancel(s->aio, on_recv, s);
    s->rx_paused = 1;
    s->deadline_ms = dyn_timer_now_ms() + s->command_ms;
    if (!s->closing && !s->busy)
        pop3_strong(s, 0);
}

void pop3_rx_resume(pop3_t* s)
{
    if (!s->rx_paused || DEAD(s))
        return;
    if (pop3_stream_held(s) > POP3_STREAM_HIGH) {
        if (!s->closing)
            pop3_strong(s, 0);
        return;
    }
    s->rx_paused = 0;
    s->deadline_ms = dyn_timer_now_ms() + s->command_ms;
    if (s->self_held)
        pop3_strong(s, 1);
#ifdef CONFIG_TLS
    if (s->tls_on && s->tconn) {
        dyn_sb_t* inq = &s->inq[s->inq_idx];
        uint8_t pt[4096];
        int got;
        while ((got = dyn_tls_read(s->tconn, pt, sizeof pt)) > 0) {
            s->bytes_in += (unsigned)got;
            dyn_sb_put(inq, (const char*)pt, (size_t)got);
        }
        if (inq->oom) {
            pop3_kill(s, "POP3_LOCAL", "POP3: out of memory");
            return;
        }
    }
#endif
    if (dyn_aio_recv(s->aio, s->fd, POP3_STREAM_HIGH, 1, on_recv, s) < 0)
        pop3_kill(s, "POP3_CONNECTION", "POP3: cannot read from the socket");
    else
        pop3_pump(s);
}

static void on_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    pop3_t* s = (pop3_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (DEAD(s))
        return;
    pop3_enter(s);
    if (res < 0)
        pop3_kill(s, "POP3_CONNECTION", "POP3: connect failed");
    else if (dyn_aio_recv(s->aio, s->fd, POP3_STREAM_HIGH, 1, on_recv, s) < 0)
        pop3_kill(s, "POP3_CONNECTION", "POP3: cannot read from the socket");
    else {
        s->st = ST_SETUP;
#ifdef CONFIG_TLS
        if (s->tls == POP3_TLS_IMPLICIT)
            start_tls(s);
#endif
    }
    pop3_leave(s);
}

int pop3_open(pop3_t* s)
{
    s->st = ST_CONNECTING;
    s->conn_deadline_ms = dyn_timer_now_ms() + s->connect_ms;
    s->refs++;
    s->fd = dyn_aio_connect(s->aio, s->host, s->port, on_connect, s);
    if (s->fd < 0) {
        s->refs--;
        pop3_kill(s, "POP3_CONNECTION", "POP3: connect failed");
        return -1;
    }
    return 0;
}

static int internal(pop3_t* s, int kind, uint32_t a)
{
    pop3_cmd_t* c = pop3_cmd_new(kind, CF_INTERNAL | CF_BARRIER);
    if (!c) {
        pop3_kill(s, "POP3_LOCAL", "POP3: out of memory");
        return -1;
    }
    c->a = a;
    pop3_enqueue(s, c, 1);
    pop3_pump(s);
    return 0;
}

static unsigned pick_mech(pop3_t* s)
{
    static const unsigned pw[] = { MAILK_MECH_SCRAM_SHA256, MAILK_MECH_SCRAM_SHA512, MAILK_MECH_SCRAM_SHA1, MAILK_MECH_PLAIN, MAILK_MECH_LOGIN };
    static const unsigned tk[] = { MAILK_MECH_OAUTHBEARER, MAILK_MECH_XOAUTH2 };
    const unsigned* ord = s->eng.token ? tk : pw;
    size_t n = s->eng.token ? countof(tk) : countof(pw), i;
    unsigned avail = (s->capfl & CAP_SASL ? s->authfl : 0) & s->mechs, m = 0;
    for (i = 0; i < n && !m; i++)
        if (avail & ord[i])
            m = ord[i];
    if (!m && !s->eng.token && (s->mechs & M_APOP) && s->eng.stamp[0])
        m = M_APOP;
    if (!m && !s->eng.token && (s->mechs & M_USER) && ((s->capfl & CAP_USER) || s->capa_none))
        m = M_USER;
    if (!m) {
        pop3_kill(s, "POP3_AUTH", "POP3: no common authentication mechanism");
        return 0;
    }
    if (!s->tls_on && !s->insecure_auth) {
        pop3_kill(s, "POP3_AUTH", "POP3: refusing cleartext credentials without TLS (set insecureAuth to allow)");
        return 0;
    }
    return m;
}

static void ready(pop3_t* s)
{
    JSValue f = s->conn_res;
    s->st = ST_READY;
    s->conn_deadline_ms = 0;
    s->conn_res = JS_UNDEFINED;
    JS_FreeValue(s->ctx, s->conn_rej);
    s->conn_rej = JS_UNDEFINED;
    call0(s, f, JS_UNDEFINED);
    JS_FreeValue(s->ctx, f);
    if (!DEAD(s))
        pop3_pump(s);
}

void pop3_step(pop3_t* s)
{
    if (s->st != ST_SETUP || s->fh || (s->qh && (s->qh->fl & CF_INTERNAL)) || s->tls_wait || !s->greeted)
        return;
    if (!s->caps_known) {
        internal(s, K_CAPA, 0);
        return;
    }
    if (s->tls == POP3_TLS_STARTTLS && !s->tls_on) {
        if (!(s->capfl & CAP_STLS)) {
            pop3_kill(s, "POP3_TLS", s->capa_none ? "POP3: the server does not support CAPA, so STLS cannot be negotiated" : "POP3: the server does not offer STLS");
            return;
        }
        internal(s, K_STLS, 0);
        return;
    }
    if (!s->utf8_done) {
        s->utf8_done = 1;
        if (s->utf8opt && (s->capfl & CAP_UTF8)) {
            internal(s, K_UTF8, 0);
            return;
        }
    }
    if (!s->authed) {
        unsigned m;
        if (s->auth_sent)
            return;
        if (!(m = pick_mech(s)))
            return;
        s->auth_sent = 1;
        if (m == M_USER)
            internal(s, K_USER, 0);
        else if (m == M_APOP)
            internal(s, K_APOP, 0);
        else
            internal(s, K_AUTH, m);
        return;
    }
    if (!s->post_caps) {
        s->post_caps = 1;
        if (!s->capa_none) {
            pop3_caps_clear(s);
            internal(s, K_CAPA, 0);
            return;
        }
    }
    ready(s);
}

void pop3_setup_done(pop3_t* s, pop3_cmd_t* c, pop3_frame_t* f)
{
    int ok = f->rk == RK_OK;
    char m[320];
    switch (c->kind) {
    case K_CAPA:
        s->caps_known = 1;
        if (ok && f->bad) {
            pop3_kill(s, "POP3_PROTOCOL", "POP3: malformed capability list");
            return;
        }
        if (ok)
            pop3_caps_set(s, f);
        else if (!s->authed)
            s->capa_none = 1;
        break;
    case K_STLS:
        if (!ok) {
            snprintf(m, sizeof m, "POP3: STLS refused: %.*s", (int)(f->textn > 200 ? 200 : f->textn), f->text);
            pop3_kill(s, "POP3_TLS", m);
            return;
        }
        s->tls_wait = 1;
        pop3_caps_clear(s);
        s->capa_none = 0;
        break;
    case K_UTF8:
        if (ok)
            s->eng.utf8 = 1;
        break;
    case K_USER:
    case K_PASS:
    case K_APOP:
    case K_AUTH:
        if (!ok || s->sasl_bad) {
            JSValue e;
            JSValue rej = s->conn_rej;
            if (!ok)
                snprintf(m, sizeof m, "POP3: authentication failed: %.*s", (int)(f->textn > 200 ? 200 : f->textn), f->text);
            else
                snprintf(m, sizeof m, "POP3: the server accepted SCRAM without proving it knows the password");
            if (s->sasl_bad && s->sasl_bad != -3 && !ok)
                snprintf(m, sizeof m, "POP3: authentication aborted by the client (bad SASL challenge or server signature)");
            s->conn_rej = JS_UNDEFINED;
            e = pop3_error(s->ctx, "POP3_AUTH", m, ok ? NULL : f, (s->capfl & (CAP_RESPCODES | CAP_AUTHRESP)) != 0);
            call0(s, rej, e);
            JS_FreeValue(s->ctx, e);
            JS_FreeValue(s->ctx, rej);
            pop3_kill(s, "POP3_AUTH", m);
            return;
        }
        if (c->kind == K_USER) {
            internal(s, K_PASS, 0);
            return;
        }
        s->authed = 1;
        break;
    default:
        break;
    }
    pop3_step(s);
}

void pop3_tick(void* ud)
{
    pop3_t* s = (pop3_t*)ud;
    uint64_t now = dyn_timer_now_ms();
    pop3_enter(s);
    if (s->parked && dyn_aio_cpu_room(s->aio)) {
        s->parked = 0;
        if (dyn_aio_offload_cpu(s->aio, job_work, job_done, &s->job) != 0)
            s->parked = 1;
    }
    if (!DEAD(s) && s->rx_paused && (!s->fh || s->fh->kind != K_RETRS || !s->fh->rs))
        pop3_rx_resume(s);
    if (!DEAD(s) && s->conn_deadline_ms && now >= s->conn_deadline_ms)
        pop3_kill(s, "POP3_TIMEOUT", "POP3: timed out connecting, reading the greeting, negotiating TLS or authenticating");
    else if (!DEAD(s) && s->fh && s->deadline_ms && now >= s->deadline_ms && (!s->rx_paused || s->closing))
        pop3_kill(s, "POP3_TIMEOUT", "POP3: timed out waiting for the server");
    pop3_leave(s);
}
#endif
