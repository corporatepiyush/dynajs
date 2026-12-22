#include "imap-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAP)
#include <stdio.h>
#include <time.h>

#define DEAD(s) ((s)->st == ST_DEAD)
#define IMAP_INQ_TRIM (256u << 10)
#define IMAP_OUT_MAX (4u * 1024u * 1024u)

uint64_t imap_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

imap_cmd_t* imap_cmd_new(const char* verb, int kind, unsigned fl, unsigned want)
{
    imap_cmd_t* c = (imap_cmd_t*)calloc(1, sizeof *c);
    if (!c)
        return NULL;
    snprintf(c->verb, sizeof c->verb, "%s", verb);
    c->kind = kind;
    c->fl = fl;
    c->want = want;
    c->resolve = c->reject = c->acc = c->iter = c->res = JS_UNDEFINED;
    return c;
}

static void cmd_free_mem(imap_cmd_t* c)
{
    size_t i;
    for (i = 0; i < c->nargs; i++) {
        if (c->args[i].s) {
            memset(c->args[i].s, 0, c->args[i].n);
            free(c->args[i].s);
        }
        free(c->args[i].u);
    }
    free(c->args);
    if (c->wire) {
        if (c->kind == K_LOGIN || c->kind == K_AUTH) {
            volatile uint8_t* v = c->wire;
            size_t k = c->wn;
            while (k--)
                *v++ = 0;
        }
        free(c->wire);
    }
    free(c->sync);
    free(c->set);
    free(c->name);
    free(c->u);
    free(c);
}

static void cmd_release_js(JSRuntime* rt, imap_cmd_t* c)
{
    JS_FreeValueRT(rt, c->resolve);
    JS_FreeValueRT(rt, c->reject);
    JS_FreeValueRT(rt, c->acc);
    JS_FreeValueRT(rt, c->iter);
    JS_FreeValueRT(rt, c->res);
    c->resolve = c->reject = c->acc = c->iter = c->res = JS_UNDEFINED;
}

void imap_cmd_free(JSRuntime* rt, imap_cmd_t* c)
{
    cmd_release_js(rt, c);
    cmd_free_mem(c);
}

static void cmd_dispose(imap_t* s, imap_cmd_t* c)
{
    if (c == s->idle_c) {
        s->idle_c = NULL;
        s->idle_acc = s->idle_done = 0;
    }
    cmd_release_js(s->rt, c);
    if (c->in_job) {
        c->zombie = 1;
        c->next = s->zombies;
        s->zombies = c;
    } else
        cmd_free_mem(c);
}

static imap_arg_t* arg_slot(imap_cmd_t* c)
{
    if (c->nargs == c->acap) {
        size_t nc = c->acap ? c->acap * 2 : 8;
        imap_arg_t* q = (imap_arg_t*)realloc(c->args, nc * sizeof *q);
        if (!q)
            return NULL;
        c->args = q;
        c->acap = nc;
    }
    memset(&c->args[c->nargs], 0, sizeof c->args[0]);
    return &c->args[c->nargs++];
}

int imap_arg(imap_cmd_t* c, int k, const char* s, size_t n)
{
    imap_arg_t* a = arg_slot(c);
    if (!a)
        return -1;
    a->k = (uint8_t)k;
    if (s) {
        a->s = (char*)malloc(n + 1);
        if (!a->s) {
            c->nargs--;
            return -1;
        }
        memcpy(a->s, s, n);
        a->s[n] = 0;
        a->n = n;
    }
    return 0;
}

int imap_arg_num(imap_cmd_t* c, int k, uint64_t v)
{
    imap_arg_t* a = arg_slot(c);
    if (!a)
        return -1;
    a->k = (uint8_t)k;
    a->v = v;
    return 0;
}

int imap_arg_at(imap_cmd_t* c, size_t at, int k, const char* s)
{
    imap_arg_t t;
    if (imap_arg(c, k, s, s ? strlen(s) : 0))
        return -1;
    t = c->args[c->nargs - 1];
    memmove(&c->args[at + 1], &c->args[at], (c->nargs - 1 - at) * sizeof t);
    c->args[at] = t;
    return 0;
}

void imap_enqueue(imap_t* s, imap_cmd_t* c, int front)
{
    imapk_tag(c->tag, sizeof c->tag, ++s->tagn);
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

void imap_settle(imap_t* s, imap_cmd_t* c, int reject, JSValue v)
{
    JSValue fn = reject ? c->reject : c->resolve;
    if (JS_IsFunction(s->ctx, fn)) {
        JSValueConst a[1] = { v };
        JSValue r = JS_Call(s->ctx, fn, JS_UNDEFINED, 1, a);
        JS_FreeValue(s->ctx, r);
    }
    JS_FreeValue(s->ctx, v);
    cmd_dispose(s, c);
}

void imap_write(imap_t* s, const void* p, size_t n)
{
    size_t q;
    if (DEAD(s) || s->fd < 0 || !n)
        return;
    q = dyn_aio_queued(s->aio, s->fd);
    if (q >= IMAP_OUT_MAX || (q > 0 && n > IMAP_OUT_MAX - q)) {
        imap_kill(s, "IMAP_CONNECTION", "IMAP: outbound write buffer limit exceeded");
        return;
    }
    if (dyn_aio_send(s->aio, s->fd, p, n, 0, NULL, NULL) < 0) {
        imap_kill(s, "IMAP_CONNECTION", "IMAP: cannot write to the socket");
        return;
    }
    s->bytes_out += n;
    s->deadline_ms = dyn_timer_now_ms() + s->command_ms;
}

static int awaiting(const imap_cmd_t* c)
{
    return c->sent && c->seg <= c->nsync;
}

void imap_write_seg(imap_t* s, imap_cmd_t* c)
{
    size_t a = c->seg == 0 ? 0 : c->sync[c->seg - 1];
    size_t b = c->seg < c->nsync ? c->sync[c->seg] : c->wn;
    if (!c->sent) {
        c->sent = 1;
        c->t_sent = imap_now_ns();
        s->commands++;
    }
    c->seg++;
    imap_write(s, c->wire + a, b - a);
}

static void flush_unsent(imap_t* s)
{
    imap_cmd_t* f;
    for (f = s->fh; f && !DEAD(s); f = f->next) {
        if (awaiting(f) || !f->built)
            return;
        if (!f->sent) {
            imap_write_seg(s, f);
            if (awaiting(f))
                return;
        }
    }
}

static void unlink_fh(imap_t* s, imap_cmd_t* c)
{
    imap_cmd_t** pp;
    for (pp = &s->fh; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            c->next = NULL;
            return;
        }
}

static void close_fd(imap_t* s)
{
    if (s->fd >= 0) {
        dyn_aio_close(s->aio, s->fd);
        s->fd = -1;
        s->refs--;
    }
}

static void fail_cmd(imap_t* s, imap_cmd_t* c, const char* code, const char* msg)
{
    if (JS_IsObject(c->iter)) {
        imap_iter_t* it = imap_iter_of(c->iter);
        if (it)
            imap_iter_end(s->ctx, it, imap_error(s->ctx, code, msg, NULL));
    }
    if (c->kind == K_LOGOUT || (c->fl & CF_INTERNAL))
        cmd_dispose(s, c);
    else
        imap_settle(s, c, 1, imap_error(s->ctx, code, msg, NULL));
}

void imap_kill(imap_t* s, const char* code, const char* msg)
{
    imap_kill_r(s, code, msg, NULL);
}

void imap_kill_r(imap_t* s, const char* code, const char* msg, const imapk_resp_t* rp)
{
    imap_cmd_t* c;
    JSValue f;
    if (DEAD(s))
        return;
    if (imap_in_final) {
        s->st = ST_DEAD;
        s->deadline_ms = s->conn_deadline_ms = 0;
        close_fd(s);
        while ((c = s->fh) != NULL) {
            s->fh = c->next;
            cmd_dispose(s, c);
        }
        while ((c = s->qh) != NULL) {
            s->qh = c->next;
            cmd_dispose(s, c);
        }
        s->qt = NULL;
        JS_FreeValueRT(s->rt, s->conn_res);
        JS_FreeValueRT(s->rt, s->conn_rej);
        JS_FreeValueRT(s->rt, s->close_res);
        JS_FreeValueRT(s->rt, s->close_p);
        JS_FreeValueRT(s->rt, s->selv);
        s->conn_res = s->conn_rej = s->close_res = s->close_p = JS_UNDEFINED;
        s->selv = JS_NULL;
        imap_idle_silent(s);
        return;
    }
    s->st = ST_DEAD;
    s->deadline_ms = s->conn_deadline_ms = 0;
    close_fd(s);
    if (s->closing && !strcmp(code, "IMAP_CONNECTION"))
        code = "IMAP_CLOSED";
    if (JS_IsFunction(s->ctx, s->conn_rej)) {
        JSValue e = imap_error(s->ctx, code, msg, rp), r;
        JSValueConst a[1] = { e };
        r = JS_Call(s->ctx, s->conn_rej, JS_UNDEFINED, 1, a);
        JS_FreeValue(s->ctx, r);
        JS_FreeValue(s->ctx, e);
    }
    JS_FreeValue(s->ctx, s->conn_res);
    JS_FreeValue(s->ctx, s->conn_rej);
    s->conn_res = s->conn_rej = JS_UNDEFINED;
    while ((c = s->fh) != NULL) {
        s->fh = c->next;
        fail_cmd(s, c, code, msg);
    }
    while ((c = s->qh) != NULL) {
        s->qh = c->next;
        fail_cmd(s, c, code, msg);
    }
    s->qt = NULL;
    if (s->idle_want || JS_IsObject(s->idle_h))
        imap_idle_end(s, imap_error(s->ctx, code, msg, rp));
    JS_FreeValue(s->ctx, s->selv);
    s->selv = JS_NULL;
    f = s->close_res;
    s->close_res = JS_UNDEFINED;
    if (JS_IsFunction(s->ctx, f)) {
        JSValue r = JS_Call(s->ctx, f, JS_UNDEFINED, 0, NULL);
        JS_FreeValue(s->ctx, r);
    }
    JS_FreeValue(s->ctx, f);
    JS_FreeValue(s->ctx, s->close_p);
    s->close_p = JS_UNDEFINED;
    imap_release_if_idle(s);
}

static void eof_now(imap_t* s)
{
    char m[320];
    if (s->st == ST_LOGOUT || s->closing) {
        imap_kill(s, "IMAP_CLOSED", "IMAP: closed");
        return;
    }
    if (s->bye)
        snprintf(m, sizeof m, "IMAP: the server closed the connection (BYE %.256s)", s->byetext ? s->byetext : "");
    else
        snprintf(m, sizeof m, "IMAP: the server closed the connection");
    imap_kill(s, "IMAP_CONNECTION", m);
}

static void job_work(void* arg)
{
    imap_job_t* j = (imap_job_t*)arg;
    imap_t* s = j->s;
    size_t i;
    j->t_start = imap_now_ns();
    for (i = 0; i < j->nb; i++)
        imap_eng_build(&s->eng, j->b[i], j->flags);
    if (j->n)
        imap_eng_feed(&s->eng, j);
    j->t_end = imap_now_ns();
}

#ifdef CONFIG_TLS
static void on_tls_done(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    imap_t* s = (imap_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (DEAD(s))
        return;
    imap_enter(s);
    if (res < 0)
        imap_kill(s, "IMAP_TLS", "IMAP: TLS handshake failed");
    else if (s->tls_wait) {
        s->tls_wait = 0;
        s->tls_on = 1;
        if (s->greeted) {
            imap_caps_clear(s);
            imap_step(s);
        }
        imap_pump(s);
    }
    imap_leave(s);
}

static int start_tls(imap_t* s)
{
    dyn_tls_opts_t to;
    char terr[192];
    dyn_tls_conn_t* t;
    memset(&to, 0, sizeof to);
    to.ca_file = s->ca;
    if (!s->tls_ctx)
        s->tls_ctx = dyn_tls_ctx_client(&to, terr, sizeof terr);
    if (!s->tls_ctx) {
        imap_kill(s, "IMAP_TLS", terr);
        return -1;
    }
    t = dyn_tls_conn_new(s->tls_ctx, s->servername ? s->servername : s->host, terr, sizeof terr);
    if (!t) {
        imap_kill(s, "IMAP_TLS", terr);
        return -1;
    }
    if (dyn_aio_tls_attach(s->aio, s->fd, t, on_tls_done, s) < 0) {
        dyn_tls_conn_free(t);
        imap_kill(s, "IMAP_TLS", "IMAP: cannot attach the TLS engine");
        return -1;
    }
    s->tls_wait = 1;
    if (dyn_aio_tls_start(s->aio, s->fd) < 0) {
        imap_kill(s, "IMAP_TLS", "IMAP: TLS handshake failed to start");
        return -1;
    }
    s->deadline_ms = dyn_timer_now_ms() + s->command_ms;
    return 0;
}
#endif

static void greeting(imap_t* s, imap_frame_t* f)
{
    const imapk_resp_t* r = &f->r;
    s->greeted = 1;
    if (r->kind != IMAPK_R_UNTAGGED || (r->status != IMAPK_S_OK && r->status != IMAPK_S_PREAUTH && r->status != IMAPK_S_BYE)) {
        imap_kill(s, "IMAP_PROTOCOL", "IMAP: the server greeting is not OK, PREAUTH or BYE");
        return;
    }
    if (r->status == IMAPK_S_BYE) {
        char m[320];
        snprintf(m, sizeof m, "IMAP: the server refused the connection: %.*s", (int)(r->textn > 256 ? 256 : r->textn), (const char*)r->base + r->text);
        imap_kill(s, "IMAP_CONNECTION", m);
        return;
    }
    if (r->code == IMAPK_C_CAPABILITY)
        imap_caps_set(s, r, r->cfirst, r->cnitems);
    if (r->code == IMAPK_C_ALERT)
        imap_event(s, "alert", "text", JS_NewStringLen(s->ctx, (const char*)r->base + r->text, r->textn), NULL, JS_UNDEFINED);
    if (DEAD(s))
        return;
    if (r->status == IMAPK_S_PREAUTH)
        s->preauth = 1;
    imap_step(s);
}

static int tag_is(const imap_frame_t* f, const char* tag)
{
    size_t n = strlen(tag);
    return f->r.tagn == n && !memcmp(f->r.base + f->r.tag, tag, n);
}

static void dispatch(imap_t* s, imap_frame_t* f)
{
    imap_cmd_t* c;
    if (s->fh)
        s->deadline_ms = dyn_timer_now_ms() + s->command_ms;
    if (!s->greeted) {
        greeting(s, f);
        return;
    }
    if (f->r.kind == IMAPK_R_CONT) {
        if (f->sasl) {
            if (f->sasl < 0)
                s->sasl_bad = f->sasl;
            if (f->reply)
                imap_write(s, f->reply, f->replyn);
            return;
        }
        if (s->idle_c && s->fh == s->idle_c && s->idle_c->sent && !s->idle_acc) {
            imap_idle_accept(s);
            return;
        }
        for (c = s->fh; c; c = c->next)
            if (awaiting(c)) {
                imap_write_seg(s, c);
                if (!awaiting(c))
                    flush_unsent(s);
                return;
            }
        imap_kill(s, "IMAP_PROTOCOL", "IMAP: unexpected continuation request");
        return;
    }
    if (f->r.kind == IMAPK_R_TAGGED) {
        for (c = s->fh; c; c = c->next)
            if (c->sent && tag_is(f, c->tag))
                break;
        if (!c) {
            imap_kill(s, "IMAP_PROTOCOL", "IMAP: tagged response with an unknown tag");
            return;
        }
        if (f->sasl == -3)
            s->sasl_bad = -3;
        unlink_fh(s, c);
        {
            uint64_t us = (imap_now_ns() - c->t_sent) / 1000u;
            s->rtt[s->rttn % IMAP_SAMPLES] = us > 0xFFFFFFFFull ? 0xFFFFFFFFu : (uint32_t)us;
            s->rttn++;
        }
        imap_complete(s, c, f);
        if (!DEAD(s))
            flush_unsent(s);
        return;
    }
    imap_untagged(s, f);
}

static void submit(imap_t* s, imap_job_t* j);

static void job_done(void* arg)
{
    imap_job_t* j = (imap_job_t*)arg;
    imap_t* s = j->s;
    imap_frame_t* f;
    imap_cmd_t *z, **pp;
    size_t i;
    imap_enter(s);
    for (i = 0; i < j->nb; i++)
        j->b[i]->in_job = 0;
    for (pp = &s->zombies; (z = *pp) != NULL;) {
        if (!z->in_job) {
            *pp = z->next;
            cmd_free_mem(z);
        } else
            pp = &z->next;
    }
    for (i = 0; i < j->nb && !DEAD(s); i++) {
        imap_cmd_t* c = j->b[i];
        int found = 0;
        imap_cmd_t* q;
        for (q = s->fh; q; q = q->next)
            if (q == c)
                found = 1;
        if (found && !c->built) {
            unlink_fh(s, c);
            if (c->fl & CF_INTERNAL) {
                cmd_dispose(s, c);
                imap_kill(s, c->kind == K_AUTH || c->kind == K_LOGIN ? "IMAP_AUTH" : "IMAP_LOCAL", "IMAP: cannot encode the credentials or the setup command");
            } else
                imap_settle(s, c, 1, imap_error(s->ctx, "IMAP_LOCAL", "IMAP: cannot encode the command (NUL, CR/LF in an atom, invalid UTF-8, or a literal over the limits)", NULL));
        }
    }
    if (!DEAD(s))
        flush_unsent(s);
    for (f = j->fh; f && !DEAD(s); f = f->next)
        dispatch(s, f);
    if (!DEAD(s) && j->rc)
        imap_kill(s, "IMAP_PROTOCOL", j->rc == IMAPK_ELONG ? "IMAP: a server response is over the configured limits" : j->rc == IMAPK_ENOMEM ? "IMAP: out of memory" : "IMAP: malformed server response");
    if (!DEAD(s) && j->stopped) {
        if (j->rest || s->inq[s->inq_idx].n)
            imap_kill(s, "IMAP_TLS", "IMAP: data after the STARTTLS OK (possible command injection)");
        else if (s->tls_wait) {
#ifdef CONFIG_TLS
            s->tls_wait = 0;
            start_tls(s);
#else
            imap_kill(s, "IMAP_TLS", "IMAP: built without TLS");
#endif
        }
    }
    imap_frames_free(j->fh);
    j->fh = j->ft = NULL;
    if (j->inq_slot >= 0) {
        dyn_sb_t* used_sb = &s->inq[j->inq_slot];
        if (used_sb->cap > IMAP_INQ_TRIM)
            dyn_sb_free(used_sb);
        else
            used_sb->n = 0;
        j->inq_slot = -1;
    }
    s->busy = 0;
    if (!DEAD(s) && s->eof && !s->inq[s->inq_idx].n)
        eof_now(s);
    if (!DEAD(s))
        imap_pump(s);
    s->refs--;
    imap_release_if_idle(s);
    imap_leave(s);
}

static void submit(imap_t* s, imap_job_t* j)
{
    j->s = s;
    j->flags = (s->enabled & EN_UTF8 ? IMAPK_F_UTF8 : 0) | (s->litnul ? IMAPK_F_LITNUL : 0)
        | (s->litplus && (s->capfl & CAP_LITPLUS) ? IMAPK_F_LITPLUS : 0) | (s->litplus && (s->capfl & CAP_LITMINUS) ? IMAPK_F_LITMINUS : 0)
        | (s->binary && (s->capfl & CAP_BINARY) ? IMAPK_F_BINARY : 0);
    s->busy = 1;
    s->refs++;
    j->t_sub = imap_now_ns();
    if (dyn_aio_offload_cpu(s->aio, job_work, job_done, j) != 0)
        s->parked = 1;
}

void imap_run_parked(imap_t* s)
{
    while (s->parked && dyn_aio_pool_warm(s->aio) != 0) {
        s->parked = 0;
        job_work(&s->job);
        job_done(&s->job);
    }
}

static int can_send(imap_t* s, const imap_cmd_t* c)
{
    const imap_cmd_t* f;
    if (s->tls_wait || s->st == ST_IDLE || s->st == ST_CONNECTING)
        return 0;
    if (s->st == ST_SETUP && !(c->fl & CF_INTERNAL))
        return 0;
    if (s->st == ST_LOGOUT && c->kind != K_LOGOUT)
        return 0;
    if (s->fh && (!s->pipelining || (c->fl & CF_BARRIER)))
        return 0;
    for (f = s->fh; f; f = f->next) {
        if (f->fl & CF_BARRIER)
            return 0;
        if (!f->in_job && (!f->sent || awaiting(f)))
            return 0;
        if ((c->fl & CF_SEQ) && !(f->fl & CF_NOEXP))
            return 0;
        if (c->want & f->want & ~W_ESEARCH)
            return 0;
    }
    return 1;
}

static void idle_issue(imap_t* s)
{
    imap_cmd_t* c;
    if (!(s->capfl & CAP_IDLE)) {
        imap_idle_end(s, imap_error(s->ctx, "IMAP_LOCAL", "IMAP: idle needs IDLE or IMAP4rev2", NULL));
        return;
    }
    if (!(c = imap_cmd_new("IDLE", K_IDLE, CF_BARRIER, 0))) {
        imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
        return;
    }
    imap_enqueue(s, c, 0);
    s->idle_c = c;
    s->idle_acc = s->idle_done = 0;
}

void imap_idle_kick(imap_t* s)
{
    if (DEAD(s) || !s->idle_c || !s->idle_acc || s->idle_done || s->fh != s->idle_c)
        return;
    if (s->qh || !s->idle_want || dyn_timer_now_ms() >= s->idle_until) {
        s->idle_done = 1;
        imap_write(s, "DONE\r\n", 6);
    }
}

void imap_idle_accept(imap_t* s)
{
    JSValue f = s->idle_res, r;
    s->idle_acc = 1;
    s->idle_until = dyn_timer_now_ms() + s->idle_ms;
    s->idle_res = JS_UNDEFINED;
    JS_FreeValue(s->ctx, s->idle_rej);
    s->idle_rej = JS_UNDEFINED;
    if (JS_IsFunction(s->ctx, f)) {
        JSValueConst a[1] = { s->idle_h };
        r = JS_Call(s->ctx, f, JS_UNDEFINED, 1, a);
        JS_FreeValue(s->ctx, r);
    }
    JS_FreeValue(s->ctx, f);
    imap_idle_kick(s);
}

void imap_pump(imap_t* s)
{
    imap_job_t* j = NULL;
    if (DEAD(s))
        return;
    imap_idle_kick(s);
    if (DEAD(s) || s->busy)
        return;
    if (s->idle_c && s->qh == s->idle_c && s->idle_c->next && !s->idle_c->in_job) {
        imap_cmd_t* c = s->qh;
        s->qh = c->next;
        c->next = NULL;
        cmd_dispose(s, c);
    }
    if (s->st == ST_READY && s->idle_want && !s->idle_c && !s->qh && !s->fh) {
        idle_issue(s);
        if (DEAD(s))
            return;
    }
    while (s->qh) {
        imap_cmd_t *c = s->qh, *t;
        if (c->shape && s->st == ST_READY) {
            const char* why = c->shape(s, c);
            c->shape = NULL;
            if (why) {
                s->qh = c->next;
                if (!s->qh)
                    s->qt = NULL;
                c->next = NULL;
                fail_cmd(s, c, "IMAP_LOCAL", why);
                continue;
            }
        }
        if (!can_send(s, c))
            break;
        if (!j) {
            j = &s->job;
            memset(j, 0, sizeof *j);
            j->inq_slot = -1;
        }
        if (j->nb == IMAP_BUILD_MAX)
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
        c->in_job = 1;
        j->b[j->nb++] = c;
    }
    if (s->inq[s->inq_idx].n && !s->tls_wait) {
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
    imap_release_if_idle(s);
}

static void on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    imap_t* s = (imap_t*)ud;
    (void)aio;
    if (DEAD(s))
        return;
    imap_enter(s);
    if (res == 0 && len == 0 && (s->busy || s->inq[s->inq_idx].n))
        s->eof = 1;
    else if (res < 0 || (res == 0 && len == 0))
        eof_now(s);
    else if ((uint64_t)s->inq[s->inq_idx].n + len > s->eng.cfg.resp_max + s->eng.cfg.line_max + 65536u)
        imap_kill(s, "IMAP_PROTOCOL", "IMAP: the server sent more data than the response limit while a parse was running");
    else {
        dyn_sb_t* inq = &s->inq[s->inq_idx];
        s->bytes_in += len;
        dyn_sb_put(inq, (const char*)buf, len);
        if (inq->oom)
            imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
        else
            imap_pump(s);
    }
    imap_leave(s);
}

static void on_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    imap_t* s = (imap_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (DEAD(s))
        return;
    imap_enter(s);
    if (res < 0)
        imap_kill(s, "IMAP_CONNECTION", "IMAP: connect failed");
    else if (dyn_aio_recv(s->aio, s->fd, 0, 1, on_recv, s) < 0)
        imap_kill(s, "IMAP_CONNECTION", "IMAP: cannot read from the socket");
    else {
        s->st = ST_SETUP;
#ifdef CONFIG_TLS
        if (s->tls == IMAP_TLS_IMPLICIT)
            start_tls(s);
#endif
    }
    imap_leave(s);
}

int imap_open(imap_t* s)
{
    s->st = ST_CONNECTING;
    s->conn_deadline_ms = dyn_timer_now_ms() + s->connect_ms;
    s->refs++;
    s->fd = dyn_aio_connect(s->aio, s->host, s->port, on_connect, s);
    if (s->fd < 0) {
        s->refs--;
        imap_kill(s, "IMAP_CONNECTION", "IMAP: connect failed");
        return -1;
    }
    return 0;
}

static int internal(imap_t* s, const char* verb, int kind, int sp_arg, uint64_t v, int bin)
{
    imap_cmd_t* c = imap_cmd_new(verb, kind, CF_INTERNAL | CF_BARRIER, 0);
    if (!c || (sp_arg && (imap_arg(c, IA_SP, NULL, 0) || imap_arg_num(c, sp_arg, v)))) {
        if (c)
            imap_cmd_free(s->rt, c);
        imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
        return -1;
    }
    if (sp_arg)
        c->args[c->nargs - 1].bin = (uint8_t)bin;
    imap_enqueue(s, c, 1);
    imap_pump(s);
    return 0;
}

static unsigned pick_mech(imap_t* s)
{
    static const unsigned pw[] = { MAILK_MECH_SCRAM_SHA256, MAILK_MECH_SCRAM_SHA512, MAILK_MECH_SCRAM_SHA1, MAILK_MECH_PLAIN };
    static const unsigned tk[] = { MAILK_MECH_OAUTHBEARER, MAILK_MECH_XOAUTH2 };
    const unsigned* ord = s->eng.token ? tk : pw;
    size_t n = s->eng.token ? countof(tk) : countof(pw), i;
    unsigned avail = s->authfl & s->mechs, m = 0;
    for (i = 0; i < n && !m; i++)
        if (avail & ord[i])
            m = ord[i];
    if (!m && !s->eng.token && (s->mechs & MAILK_MECH_LOGIN) && !(s->capfl & CAP_LOGINDISABLED))
        m = MAILK_MECH_LOGIN;
    if (!m) {
        imap_kill(s, "IMAP_AUTH", s->capfl & CAP_LOGINDISABLED ? "IMAP: LOGINDISABLED and no common AUTHENTICATE mechanism" : "IMAP: no common authentication mechanism");
        return 0;
    }
    if (!s->tls_on && !s->insecure_auth) {
        imap_kill(s, "IMAP_AUTH", "IMAP: refusing cleartext credentials without TLS (set insecureAuth to allow)");
        return 0;
    }
    return m;
}

static void ready(imap_t* s)
{
    JSValue f = s->conn_res, r;
    s->st = ST_READY;
    s->conn_deadline_ms = 0;
    s->conn_res = JS_UNDEFINED;
    JS_FreeValue(s->ctx, s->conn_rej);
    s->conn_rej = JS_UNDEFINED;
    if (JS_IsFunction(s->ctx, f)) {
        r = JS_Call(s->ctx, f, JS_UNDEFINED, 0, NULL);
        JS_FreeValue(s->ctx, r);
    }
    JS_FreeValue(s->ctx, f);
    if (!DEAD(s))
        imap_pump(s);
}

void imap_step(imap_t* s)
{
    if (s->st != ST_SETUP || s->fh || (s->qh && (s->qh->fl & CF_INTERNAL)) || s->tls_wait)
        return;
    if (s->tls == IMAP_TLS_STARTTLS && !s->tls_on) {
        if (s->preauth) {
            imap_kill(s, "IMAP_TLS", "IMAP: PREAUTH greeting on a cleartext connection makes STARTTLS impossible (tls 'starttls' is required)");
            return;
        }
        if (!s->caps_known) {
            internal(s, "CAPABILITY", K_CAPA, 0, 0, 0);
            return;
        }
        if (!(s->capfl & CAP_STARTTLS)) {
            imap_kill(s, "IMAP_TLS", "IMAP: the server does not offer STARTTLS");
            return;
        }
        internal(s, "STARTTLS", K_STARTTLS, 0, 0, 0);
        return;
    }
    if (!s->authed && !s->preauth && s->eng.user) {
        unsigned m;
        if (!s->caps_known) {
            internal(s, "CAPABILITY", K_CAPA, 0, 0, 0);
            return;
        }
        if (!(m = pick_mech(s)))
            return;
        if (m == MAILK_MECH_LOGIN)
            internal(s, "LOGIN", K_LOGIN, IA_LOGIN, 0, 0);
        else
            internal(s, "AUTHENTICATE", K_AUTH, IA_AUTH, m, (s->capfl & CAP_SASLIR) != 0);
        return;
    }
    if (!s->caps_known) {
        internal(s, "CAPABILITY", K_CAPA, 0, 0, 0);
        return;
    }
    if (!s->enable_done) {
        static const struct {
            unsigned want, cap;
            const char* name;
        } en[] = { { EN_CONDSTORE, CAP_CONDSTORE, "CONDSTORE" }, { EN_UTF8, CAP_UTF8, "UTF8=ACCEPT" }, { EN_QRESYNC, CAP_QRESYNC, "QRESYNC" } };
        imap_cmd_t* c;
        size_t i;
        int n = 0;
        s->enable_done = 1;
        if (s->capfl & CAP_ENABLE) {
            if (!(c = imap_cmd_new("ENABLE", K_ENABLE, CF_INTERNAL | CF_BARRIER, 0))) {
                imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
                return;
            }
            if ((s->capfl & CAP_REV2) && (s->capfl & CAP_REV1)) {
                n++;
                if (imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_ATOM, "IMAP4rev2", 9))
                    n = -1000;
            }
            for (i = 0; i < countof(en); i++)
                if ((s->want_enable & en[i].want) && (s->capfl & en[i].cap) && !((en[i].want & (EN_CONDSTORE | EN_QRESYNC)) && !s->condstore)) {
                    n++;
                    if (imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_ATOM, en[i].name, strlen(en[i].name)))
                        n = -1000;
                }
            if (n < 0) {
                imap_cmd_free(s->rt, c);
                imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
                return;
            }
            if (n) {
                imap_enqueue(s, c, 1);
                imap_pump(s);
                return;
            }
            imap_cmd_free(s->rt, c);
        }
    }
    if (!s->id_done) {
        s->id_done = 1;
        if (s->nid && (s->capfl & CAP_ID)) {
            imap_cmd_t* c = imap_cmd_new("ID", K_ID, CF_INTERNAL | CF_BARRIER, 0);
            uint32_t i;
            int bad = !c || imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_OPEN, NULL, 0);
            for (i = 0; !bad && i < s->nid * 2; i++)
                bad = (i && imap_arg(c, IA_SP, NULL, 0)) || imap_arg(c, IA_STR, s->id_kv[i], strlen(s->id_kv[i]));
            if (bad || imap_arg(c, IA_CLOSE, NULL, 0)) {
                if (c)
                    imap_cmd_free(s->rt, c);
                imap_kill(s, "IMAP_LOCAL", "IMAP: out of memory");
                return;
            }
            imap_enqueue(s, c, 1);
            imap_pump(s);
            return;
        }
    }
    ready(s);
}

void imap_tick(void* ud)
{
    imap_t* s = (imap_t*)ud;
    uint64_t now = dyn_timer_now_ms();
    imap_enter(s);
    if (s->parked && dyn_aio_cpu_room(s->aio)) {
        s->parked = 0;
        if (dyn_aio_offload_cpu(s->aio, job_work, job_done, &s->job) != 0)
            s->parked = 1;
    }
    if (!DEAD(s) && s->conn_deadline_ms && now >= s->conn_deadline_ms)
        imap_kill(s, "IMAP_TIMEOUT", "IMAP: timed out connecting, reading the greeting, negotiating TLS or authenticating");
    else if (!DEAD(s) && s->fh && s->deadline_ms && now >= s->deadline_ms && !(s->idle_acc && !s->idle_done && s->fh == s->idle_c))
        imap_kill(s, "IMAP_TIMEOUT", "IMAP: timed out waiting for the server");
    if (!DEAD(s))
        imap_idle_kick(s);
    imap_leave(s);
}
#endif
