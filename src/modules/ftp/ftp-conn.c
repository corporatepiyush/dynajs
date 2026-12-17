#include "ftp-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FTP)
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <unistd.h>

enum { SOP_FEED = 1, SOP_RESUME, SOP_TIMEOUT };
enum { XS_WAIT = 1, XS_HS, XS_RUN, XS_THROTTLE, XS_SHUT, XS_DONE };

#define FTP_INQ_MAX (1u << 16)
#define FTP_INQ_TRIM (256u << 10)
#define FTP_CTL_OUT_MAX (4u * 1024u * 1024u)
#define FTP_DATA_OUT_MAX (16u * 1024u * 1024u)
#define XCHUNK (256u * 1024u)
#define XCAP (3u * XCHUNK)
#define SF_CHUNK XCHUNK
#define XMEM (2u * XCAP + 2u)
#define XMEM_KEEP_MS 1000u

static void on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
static void on_data_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
static void job_done_cb(void* arg);
static void xjob_done_cb(void* arg);
static void xfer_go(ftp_conn_t* c);
static void pump_read(ftp_conn_t* c);
static void stor_maybe_write(ftp_conn_t* c);
static void resume_data_recv(ftp_conn_t* c);
static void sf_next(ftp_conn_t* c);

static uint64_t now_ms(void)
{
    return dyn_timer_now_ms();
}

static void reply(ftp_conn_t* c, int code, const char* text)
{
    ftpe_reply(&c->eng, code, text);
}

static int flush(ftp_conn_t* c)
{
    size_t q;
    if (c->dead || !c->eng.out.n || c->holding)
        return 0;
    q = dyn_aio_queued(c->sv->aio, c->fd);
    if (q >= FTP_CTL_OUT_MAX || c->eng.out.n > FTP_CTL_OUT_MAX - q || dyn_aio_send(c->sv->aio, c->fd, c->eng.out.p, c->eng.out.n, 0, NULL, NULL) < 0) {
        c->eng.out.n = 0;
        ftp_kill(c, 0);
        return -1;
    }
    c->eng.out.n = 0;
    return 0;
}

static void close_data(ftp_conn_t* c)
{
    if (c->data_fd >= 0) {
        int fd = c->data_fd;
        c->data_fd = -1;
        c->x.tls_conn = NULL;
        dyn_aio_close(c->sv->aio, fd);
    }
}

static void close_pasv(ftp_conn_t* c)
{
    if (c->pasv_fd >= 0) {
        int fd = c->pasv_fd;
        c->pasv_fd = -1;
        dyn_aio_close(c->sv->aio, fd);
    }
}

static void xfer_release(ftp_conn_t* c)
{
    ftp_xfer_t* x = &c->x;
    if (x->busy)
        return;
    if (x->fd >= 0)
        close(x->fd);
    if (x->buf)
        c->xmem_idle_ms = now_ms();
    ftpk_buf_free(&x->listing);
    memset(x, 0, sizeof *x);
    x->fd = -1;
}

static void conn_free(ftp_conn_t* c)
{
    ftp_srv_t* sv = c->sv;
    ftp_conn_t** pp;
    for (pp = &sv->conns; *pp; pp = &(*pp)->next)
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    close_data(c);
    close_pasv(c);
    xfer_release(c);
    dyn_nat_free(c->xmem);
    ftpe_free(&c->eng);
    free(c->linebuf);
    dyn_sb_free(&c->inq[0]);
    dyn_sb_free(&c->inq[1]);
    JS_FreeValueRT(sv->rt, c->session);
    free(c);
    ftp_srv_unref(sv);
}

void ftp_conn_unref(ftp_conn_t* c)
{
    if (--c->refs == 0)
        conn_free(c);
}

static void close_fd(ftp_conn_t* c)
{
    if (c->dead)
        return;
    c->dead = 1;
    c->sv->nconns--;
    close_data(c);
    close_pasv(c);
    c->x.stage = XS_DONE;
    xfer_release(c);
    if (c->fd >= 0) {
        dyn_aio_close(c->sv->aio, c->fd);
        c->fd = -1;
    }
    ftp_conn_unref(c);
}

static void on_sent_close(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    (void)aio;
    (void)res;
    (void)buf;
    (void)len;
    close_fd(c);
    ftp_conn_unref(c);
}

static void finish(ftp_conn_t* c)
{
    if (c->fin)
        return;
    c->fin = 1;
    c->closing = 1;
    c->holding = 0;
    if (c->dead)
        return;
    close_data(c);
    close_pasv(c);
    if (!c->eng.out.n || c->eng.out.oom) {
        close_fd(c);
        return;
    }
    if (dyn_aio_queued(c->sv->aio, c->fd) >= FTP_CTL_OUT_MAX || c->eng.out.n > FTP_CTL_OUT_MAX - dyn_aio_queued(c->sv->aio, c->fd)) {
        c->eng.out.n = 0;
        close_fd(c);
        return;
    }
    c->refs += 2;
    if (dyn_aio_send(c->sv->aio, c->fd, c->eng.out.p, c->eng.out.n, 0, on_sent_close, c) != 0) {
        c->refs -= 2;
        c->eng.out.n = 0;
        close_fd(c);
        return;
    }
    c->eng.out.n = 0;
    ftp_conn_unref(c);
}

void ftp_kill(ftp_conn_t* c, int bye)
{
    if (c->dead)
        return;
    c->closing = 1;
    if (!bye) {
        close_fd(c);
        return;
    }
    if (!c->busy) {
        c->eng.out.n = 0;
        reply(c, 421, "Service shutting down");
        finish(c);
    }
}

static void job_work(void* arg)
{
    ftp_job_t* j = (ftp_job_t*)arg;
    ftpe_t* e = &j->c->eng;
    e->ev = 0;
    if (j->op == SOP_TIMEOUT)
        ftpe_timeout(e);
    else {
        if (j->op == SOP_RESUME)
            ftpe_resume(e);
        ftpe_feed(e, j->data, j->n, &j->used);
    }
}

static int submit(ftp_conn_t* c, int op)
{
    ftp_job_t* j = &c->job;
    memset(j, 0, sizeof *j);
    j->c = c;
    j->op = op;
    j->inq_slot = -1;
    if (op != SOP_TIMEOUT && c->inq[c->inq_idx].n) {
        int slot = c->inq_idx;
        j->inq_slot = slot;
        j->data = (uint8_t*)c->inq[slot].p;
        j->n = c->inq[slot].n;
        c->inq_idx ^= 1;
        c->inq[c->inq_idx].n = 0;
        c->inq[c->inq_idx].oom = 0;
    }
    c->busy = 1;
    c->refs++;
    if (dyn_aio_offload_cpu(c->sv->aio, job_work, job_done_cb, j) != 0)
        c->parked = 1;
    return 0;
}

void ftp_decided(ftp_conn_t* c)
{
    if (c->dead || c->closing)
        return;
    if (submit(c, SOP_RESUME) < 0)
        ftp_kill(c, 0);
}

static void apply_fin(ftp_conn_t* c, int kick);
static void start_tls(ftp_conn_t* c, int implicit);
static void open_pasv(ftp_conn_t* c);
static void xfer_begin(ftp_conn_t* c);
static void xfer_finish(ftp_conn_t* c, int code, const char* text);

static int xfer_active(const ftp_conn_t* c)
{
    return c->x.kind != XK_NONE && c->x.stage != XS_DONE;
}

static void after_job_in(ftp_conn_t* c)
{
    ftpe_t* e = &c->eng;
    unsigned ev = e->ev;
    e->ev = 0;
    if (c->x.done)
        apply_fin(c, 0);
    if (c->dead)
        return;
    if ((ev & EV_DATA_RESET) && !xfer_active(c)) {
        close_data(c);
        close_pasv(c);
    }
    if (ev & EV_ABORT) {
        if (xfer_active(c)) {
            xfer_finish(c, 426, "Connection closed; transfer aborted");
            apply_fin(c, 0);
            if (c->dead)
                return;
            reply(c, 226, "ABOR command successful");
        } else
            reply(c, 225, "No transfer to abort");
        close_pasv(c);
        e->dmode = 0;
    }
    if (ev & EV_XSTAT) {
        char t[96];
        snprintf(t, sizeof t, "Transfer in progress: %llu bytes", (unsigned long long)c->x.bytes);
        reply(c, 213, t);
    }
    if (ev & EV_QUIT_AFTER) {
        if (xfer_active(c))
            c->quit_after = 1;
        else {
            reply(c, 221, "Goodbye");
            e->pend = PE_CLOSE;
        }
    }
    if (e->pend == PE_CLOSE || c->closing) {
        finish(c);
        return;
    }
    if (ev & EV_DELAY) {
        c->holding = 1;
        c->hold_until = now_ms() + c->sv->cfg.login_delay_ms;
        return;
    }
    if (flush(c) < 0)
        return;
    switch (e->pend) {
    case PE_AUTH:
    case PE_HOOK:
        ftp_dispatch(c);
        break;
    case PE_TLS:
        c->inq[c->inq_idx].n = 0;
        c->inq[c->inq_idx].oom = 0;
        start_tls(c, 0);
        break;
    case PE_PASV:
        open_pasv(c);
        break;
    case PE_XFER:
        if (c->x.kind == XK_NONE)
            xfer_begin(c);
        break;
    default:
        ftp_kick(c);
        break;
    }
}

static void after_job(ftp_conn_t* c)
{
    c->in_after = 1;
    after_job_in(c);
    c->in_after = 0;
    if (c->x.done && !c->dead)
        apply_fin(c, 1);
}

static void job_done(void* arg)
{
    ftp_job_t* j = (ftp_job_t*)arg;
    ftp_conn_t* c = j->c;
    ftp_srv_t* sv = c->sv;
    size_t used = j->used, n = j->n;
    int slot = j->inq_slot;
    if (slot >= 0) {
        dyn_sb_t* used_sb = &c->inq[slot];
        if (!c->dead && used < n) {
            dyn_sb_t* cur_sb = &c->inq[c->inq_idx];
            size_t rem = n - used;
            memmove(used_sb->p, used_sb->p + used, rem);
            used_sb->n = rem;
            used_sb->oom = 0;
            if (cur_sb->n) {
                dyn_sb_put(used_sb, cur_sb->p, cur_sb->n);
                cur_sb->n = 0;
                cur_sb->oom = 0;
            }
            c->inq_idx = slot;
        } else if (used_sb->cap > FTP_INQ_TRIM)
            dyn_sb_free(used_sb);
        else
            used_sb->n = 0;
    }
    c->busy = 0;
    sv->jobs++;
    sv->cb_depth++;
    if (!c->dead) {
        if (c->inq[c->inq_idx].oom)
            ftp_kill(c, 0);
        if (!c->dead) {
            c->deadline_ms = now_ms() + c->sv->cfg.idle_ms;
            after_job(c);
        }
    }
    ftp_conn_unref(c);
    sv->cb_depth--;
    ftp_srv_unref(sv);
}

static void job_done_cb(void* arg)
{
    ftp_job_t* j = (ftp_job_t*)arg;
    j->c->sv->refs++;
    job_done(arg);
}

void ftp_kick(ftp_conn_t* c)
{
    ftpe_t* e = &c->eng;
    if (c->dead || c->busy || c->waiting || c->tls_wait || c->closing || c->holding)
        return;
    if (c->paused && c->inq[c->inq_idx].n < FTP_INQ_MAX / 2) {
        c->paused = 0;
        dyn_aio_recv(c->sv->aio, c->fd, 0, 1, on_recv, c);
    }
    if (e->pend != PE_NONE && e->pend != PE_XFER)
        return;
    if (e->pend == PE_XFER && e->held)
        return;
    if (!c->inq[c->inq_idx].n && !(e->held && e->pend == PE_NONE))
        return;
    submit(c, SOP_FEED);
}

static void on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    if (c->dead)
        return;
    c->refs++;
    if (res <= 0)
        ftp_kill(c, 0);
    else {
        dyn_sb_t* inq = &c->inq[c->inq_idx];
        dyn_sb_put(inq, (const char*)buf, len);
        if (inq->oom)
            ftp_kill(c, 0);
        else {
            if (inq->n > FTP_INQ_MAX && !c->paused) {
                c->paused = 1;
                dyn_aio_cancel(aio, on_recv, c);
            }
            c->deadline_ms = now_ms() + c->sv->cfg.idle_ms;
            ftp_kick(c);
        }
    }
    ftp_conn_unref(c);
}

#ifdef CONFIG_TLS
static void on_tls_hs(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (c->dead)
        return;
    c->refs++;
    c->tls_wait = 0;
    if (res < 0)
        ftp_kill(c, 0);
    else {
        c->eng.tls_on = 1;
        c->eng.pend = PE_NONE;
        JS_SetPropertyStr(c->sv->ctx, c->session, "tls", JS_TRUE);
        if (c->implicit_hs) {
            c->implicit_hs = 0;
            ftpe_greet(&c->eng);
            if (flush(c) < 0) {
                ftp_conn_unref(c);
                return;
            }
        }
        ftp_kick(c);
    }
    ftp_conn_unref(c);
}
#endif

static void start_tls(ftp_conn_t* c, int implicit)
{
#ifdef CONFIG_TLS
    char terr[192];
    dyn_tls_conn_t* t = dyn_tls_conn_accept(c->sv->tls_ctx, terr, sizeof terr);
    c->tls_wait = 1;
    c->implicit_hs = implicit;
    if (!t || dyn_tls_bind_new(t) < 0 || dyn_aio_tls_attach(c->sv->aio, c->fd, t, on_tls_hs, c) < 0) {
        if (t)
            dyn_tls_conn_free(t);
        ftp_kill(c, 0);
        return;
    }
    c->ctl_tls = t;
    if (dyn_aio_tls_start(c->sv->aio, c->fd) < 0)
        ftp_kill(c, 0);
#else
    (void)implicit;
    ftp_kill(c, 0);
#endif
}

static int addr_of(const struct sockaddr_storage* ss, ftpk_addr_t* a)
{
    memset(a, 0, sizeof *a);
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in* s4 = (const struct sockaddr_in*)ss;
        a->fam = 4;
        memcpy(a->ip, &s4->sin_addr, 4);
        a->port = ntohs(s4->sin_port);
        return 0;
    }
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6* s6 = (const struct sockaddr_in6*)ss;
        static const uint8_t mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
        a->port = ntohs(s6->sin6_port);
        if (!memcmp(&s6->sin6_addr, mapped, 12)) {
            a->fam = 4;
            memcpy(a->ip, (const uint8_t*)&s6->sin6_addr + 12, 4);
        } else {
            a->fam = 6;
            memcpy(a->ip, &s6->sin6_addr, 16);
        }
        return 0;
    }
    return -1;
}

static int same_host(const ftpk_addr_t* a, const ftpk_addr_t* b)
{
    return a->fam == b->fam && !memcmp(a->ip, b->ip, a->fam == 4 ? 4 : 16);
}

static void on_data_accept(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    ftpk_addr_t a;
    (void)buf;
    (void)len;
    if (res < 0)
        return;
    if (c->dead || c->pasv_fd < 0 || c->data_fd >= 0) {
        dyn_aio_close(aio, res);
        return;
    }
    if (c->sv->cfg.strict_peer && (getpeername(res, (struct sockaddr*)&ss, &sl) != 0 || addr_of(&ss, &a) || !same_host(&a, &c->eng.peer))) {
        c->sv->refused++;
        dyn_aio_close(aio, res);
        return;
    }
    c->data_fd = res;
    if (c->x.stage == XS_WAIT)
        xfer_go(c);
}

static void open_pasv(ftp_conn_t* c)
{
    ftp_srv_t* sv = c->sv;
    ftpe_t* e = &c->eng;
    const char* host = sv->host ? sv->host : "127.0.0.1";
    ftpk_addr_t la, lc;
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    uint32_t span = sv->cfg.pasv_hi >= sv->cfg.pasv_lo && sv->cfg.pasv_lo ? (uint32_t)(sv->cfg.pasv_hi - sv->cfg.pasv_lo) + 1 : 1, i, start;
    int fd = -1;
    char t[96];
    size_t k;
    e->pend = PE_NONE;
    close_data(c);
    close_pasv(c);
    if (addr_of(&c->local_ss, &lc)) {
        reply(c, 425, "Cannot open passive connection");
        if (flush(c) == 0)
            ftp_kick(c);
        return;
    }
    start = span > 1 ? (uint32_t)((now_ms() * 2654435761u + (uint64_t)c->fd * 40503u) % span) : 0;
    for (i = 0; i < span && fd < 0; i++)
        fd = dyn_aio_listen(sv->aio, host, (uint16_t)(sv->cfg.pasv_lo ? sv->cfg.pasv_lo + (start + i) % span : 0), 4);
    if (fd < 0 || getsockname(fd, (struct sockaddr*)&ss, &sl) != 0 || addr_of(&ss, &la) || dyn_aio_accept(sv->aio, fd, on_data_accept, c) < 0) {
        if (fd >= 0)
            dyn_aio_close(sv->aio, fd);
        reply(c, 425, "Cannot open passive connection");
        e->dmode = 0;
    } else {
        c->pasv_fd = fd;
        if (e->pasv_kind == FTPK_V_PASV)
            k = ftpk_pasv_format(t, sizeof t, sv->cfg.has_pasv_ip ? sv->cfg.pasv_ip : lc.ip, la.port);
        else
            k = ftpk_epsv_format(t, sizeof t, la.port);
        ftpk_buf_put(&e->out, t, k);
    }
    if (flush(c) == 0)
        ftp_kick(c);
}

static void on_data_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (c->dead || c->x.stage != XS_WAIT || !c->x.connecting)
        return;
    c->x.connecting = 0;
    if (res < 0) {
        close_data(c);
        xfer_finish(c, 425, "Can't open data connection");
        return;
    }
    xfer_go(c);
}

static int throttled(ftp_conn_t* c)
{
    ftp_xfer_t* x = &c->x;
    uint64_t bw = c->sv->cfg.bandwidth, due;
    if (!bw)
        return 0;
    due = x->t0_ms + x->bytes * 1000u / bw;
    if (due <= now_ms())
        return 0;
    x->next_ms = due;
    x->stage = XS_THROTTLE;
    return 1;
}

static void xfer_begin(ftp_conn_t* c)
{
    ftpe_t* e = &c->eng;
    ftp_xfer_t* x = &c->x;
    memset(x, 0, sizeof *x);
    x->kind = e->xkind;
    x->fd = e->xfd;
    e->xfd = -1;
    x->off = e->xoff;
    x->end = e->xsize;
    x->ascii = e->xascii;
    x->listing = e->listing;
    ftpk_buf_init(&e->listing);
    x->tls = e->tls_on && e->prot_p;
    x->t0_ms = now_ms();
    x->deadline_ms = x->t0_ms + c->sv->cfg.data_ms;
    x->stage = XS_WAIT;
    if (x->kind == XK_RETR || x->kind == XK_STOR || x->kind == XK_APPE) {
        if (!c->xmem)
            c->xmem = (uint8_t*)dyn_nat_malloc(XMEM);
        x->buf = c->xmem;
        if (!x->buf) {
            xfer_finish(c, 451, "Local error in processing");
            return;
        }
        x->bufcap = XCAP;
    }
    if (c->data_fd >= 0) {
        xfer_go(c);
        return;
    }
    if (e->dmode == 2) {
        struct sockaddr_storage ss;
        socklen_t sl;
        memset(&ss, 0, sizeof ss);
        if (e->port.fam == 4) {
            struct sockaddr_in* s4 = (struct sockaddr_in*)&ss;
            s4->sin_family = AF_INET;
            memcpy(&s4->sin_addr, e->port.ip, 4);
            s4->sin_port = htons(e->port.port);
            sl = sizeof *s4;
        } else {
            struct sockaddr_in6* s6 = (struct sockaddr_in6*)&ss;
            s6->sin6_family = AF_INET6;
            memcpy(&s6->sin6_addr, e->port.ip, 16);
            s6->sin6_port = htons(e->port.port);
            sl = sizeof *s6;
        }
#ifdef __APPLE__
        ss.ss_len = (uint8_t)sl;
#endif
        x->connecting = 1;
        c->data_fd = dyn_aio_connect_addr(c->sv->aio, &ss, sl, e->port.fam == 4 ? AF_INET : AF_INET6, on_data_connect, c);
        if (c->data_fd < 0) {
            x->connecting = 0;
            xfer_finish(c, 425, "Can't open data connection");
        }
        return;
    }
    if (c->pasv_fd < 0)
        xfer_finish(c, 425, "Can't open data connection");
}

static void xfer_finish(ftp_conn_t* c, int code, const char* text)
{
    ftp_xfer_t* x = &c->x;
    (void)text;
    if (x->stage == XS_DONE)
        return;
    x->stage = XS_DONE;
    close_data(c);
    close_pasv(c);
    c->eng.dmode = 0;
    x->err = code;
    x->done = 1;
    if (code == 226) {
        if (x->kind == XK_RETR)
            c->sv->files_out++;
        else if (x->kind != XK_LIST)
            c->sv->files_in++;
    }
    if (x->kind == XK_RETR || x->kind == XK_LIST)
        c->sv->bytes_out += x->bytes;
    else
        c->sv->bytes_in += x->bytes;
    if (!c->busy && !c->in_after)
        apply_fin(c, 1);
}

static const char* fin_text(int code)
{
    switch (code) {
    case 226:
        return "Transfer complete";
    case 425:
        return "Can't open data connection";
    case 426:
        return "Connection closed; transfer aborted";
    case 451:
        return "Local error in processing";
    case 452:
    case 552:
        return "Insufficient storage space";
    case 522:
        return "TLS session reuse required on the data connection";
    default:
        return "Transfer failed";
    }
}

static void apply_fin(ftp_conn_t* c, int kick)
{
    ftp_xfer_t* x = &c->x;
    int code = x->err;
    if (c->dead || c->busy)
        return;
    x->done = 0;
    reply(c, code, fin_text(code));
    c->eng.pend = PE_NONE;
    c->deadline_ms = now_ms() + c->sv->cfg.idle_ms;
    xfer_release(c);
    if (c->quit_after) {
        reply(c, 221, "Goodbye");
        c->eng.pend = PE_CLOSE;
        if (kick)
            finish(c);
        return;
    }
    if (kick) {
        if (flush(c) == 0)
            ftp_kick(c);
    }
}

static void data_done(ftp_conn_t* c);

#ifdef CONFIG_TLS
static void on_data_hs(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (c->dead || c->x.stage != XS_HS)
        return;
    if (res < 0) {
        xfer_finish(c, 425, NULL);
        return;
    }
    if (c->sv->cfg.require_reuse && !dyn_tls_bound((dyn_tls_conn_t*)c->x.tls_conn)) {
        xfer_finish(c, 522, NULL);
        return;
    }
    c->x.stage = XS_RUN;
    c->x.deadline_ms = now_ms() + c->sv->cfg.data_ms;
    xfer_go(c);
}
#endif

static void on_list_sent(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (c->dead || c->x.stage != XS_RUN)
        return;
    if (res < 0) {
        xfer_finish(c, 426, NULL);
        return;
    }
    c->x.bytes = c->x.listing.n;
    data_done(c);
}

static void on_sendfile_done(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (c->dead || c->x.stage != XS_RUN)
        return;
    if (res < 0) {
        xfer_finish(c, 426, NULL);
        return;
    }
    c->x.off += c->x.bufn;
    c->x.bytes += c->x.bufn;
    c->x.deadline_ms = now_ms() + c->sv->cfg.data_ms;
    sf_next(c);
}

static void xfer_go(ftp_conn_t* c)
{
    ftp_xfer_t* x = &c->x;
    if (c->data_fd < 0)
        return;
#ifdef CONFIG_TLS
    if (x->tls && x->stage == XS_WAIT) {
        char terr[192];
        dyn_tls_conn_t* t = dyn_tls_conn_accept(c->sv->tls_ctx, terr, sizeof terr);
        x->stage = XS_HS;
        if (!t || !c->ctl_tls || dyn_tls_bind_from(t, (dyn_tls_conn_t*)c->ctl_tls) < 0 || dyn_aio_tls_attach(c->sv->aio, c->data_fd, t, on_data_hs, c) < 0) {
            if (t)
                dyn_tls_conn_free(t);
            xfer_finish(c, 425, NULL);
            return;
        }
        x->tls_conn = t;
        if (dyn_aio_recv(c->sv->aio, c->data_fd, 0, 1, on_data_recv, c) < 0 || dyn_aio_tls_start(c->sv->aio, c->data_fd) < 0)
            xfer_finish(c, 425, NULL);
        return;
    }
#endif
    x->stage = XS_RUN;
    x->deadline_ms = now_ms() + c->sv->cfg.data_ms;
    switch (x->kind) {
    case XK_LIST:
        if (!x->listing.n) {
            data_done(c);
            return;
        }
        {
            size_t q = dyn_aio_queued(c->sv->aio, c->data_fd);
            if (q >= FTP_DATA_OUT_MAX || (q > 0 && x->listing.n > FTP_DATA_OUT_MAX - q) || dyn_aio_send(c->sv->aio, c->data_fd, x->listing.p, x->listing.n, 0, on_list_sent, c) != 0)
                xfer_finish(c, 426, NULL);
        }
        return;
    case XK_RETR:
        if (!x->tls && !x->ascii && c->sv->cfg.sendfile && !c->sv->cfg.bandwidth) {
            sf_next(c);
            return;
        }
        pump_read(c);
        return;
    default:
        if (!x->tls && dyn_aio_recv(c->sv->aio, c->data_fd, 0, 1, on_data_recv, c) < 0)
            xfer_finish(c, 425, NULL);
        return;
    }
}

#ifdef CONFIG_TLS
static void on_shut_sent(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    (void)aio;
    (void)res;
    (void)buf;
    (void)len;
    if (c->dead || c->x.stage != XS_SHUT)
        return;
    xfer_finish(c, 226, NULL);
}
#endif

static void data_done(ftp_conn_t* c)
{
#ifdef CONFIG_TLS
    if (c->x.tls && c->data_fd >= 0) {
        c->x.stage = XS_SHUT;
        if (dyn_aio_tls_shutdown(c->sv->aio, c->data_fd, on_shut_sent, c) == 0)
            return;
        c->x.stage = XS_RUN;
    }
#endif
    xfer_finish(c, 226, NULL);
}

static void xjob_work(void* arg)
{
    ftp_xjob_t* j = (ftp_xjob_t*)arg;
    if (!j->write) {
        uint8_t* raw = j->ascii ? j->p + 2 * XCHUNK : j->p;
        size_t want = j->len;
        ssize_t r;
        do
            r = pread(j->fd, raw, want, (off_t)j->off);
        while (r < 0 && errno == EINTR);
        if (r < 0) {
            j->err = errno;
            return;
        }
        j->n = (size_t)r;
        j->len = j->ascii ? ftpk_ascii_out(&j->as, raw, (size_t)r, j->p) : (size_t)r;
        return;
    }
    {
        size_t n = j->n, o = 0;
        const uint8_t* d = j->p + 1;
        if (j->ascii) {
            n = ftpk_ascii_in(&j->as, j->p + 1, j->n, j->p);
            if (j->last)
                n += ftpk_ascii_in_end(&j->as, j->p + n);
            d = j->p;
        }
        while (o < n) {
            ssize_t w = pwrite(j->fd, d + o, n - o, (off_t)(j->off + o));
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0) {
                j->err = w < 0 ? errno : EIO;
                break;
            }
            o += (size_t)w;
        }
        j->len = o;
    }
}

static void xsubmit(ftp_conn_t* c, ftp_xjob_t* j)
{
    c->x.busy = 1;
    c->refs++;
    c->sv->refs++;
    if (dyn_aio_offload_cpu(c->sv->aio, xjob_work, xjob_done_cb, j) != 0) {
        xjob_work(j);
        xjob_done_cb(j);
    }
}

static void pump_once(ftp_conn_t* c)
{
    ftp_xfer_t* x = &c->x;
    ftp_xjob_t* j;
    uint64_t left = x->end - x->off;
    if (!left) {
        data_done(c);
        return;
    }
    if (throttled(c))
        return;
    j = &c->xjob;
    memset(j, 0, sizeof *j);
    j->c = c;
    j->p = x->buf;
    j->fd = x->fd;
    j->off = x->off;
    j->len = left < XCHUNK ? (size_t)left : XCHUNK;
    j->ascii = x->ascii;
    j->as = x->as;
    x->stage = XS_RUN;
    xsubmit(c, j);
}

static void tramp(ftp_conn_t* c, void (*once)(ftp_conn_t*))
{
    ftp_xfer_t* x = &c->x;
    if (x->in_step) {
        x->again = 1;
        return;
    }
    x->in_step = 1;
    c->refs++;
    do {
        x->again = 0;
        once(c);
    } while (x->again && !c->dead && x->stage == XS_RUN);
    x->in_step = 0;
    ftp_conn_unref(c);
}

static void pump_read(ftp_conn_t* c)
{
    tramp(c, pump_once);
}

static void sf_once(ftp_conn_t* c)
{
    ftp_xfer_t* x = &c->x;
    uint64_t left = x->end - x->off;
    size_t q;
    int fd;
    if (!left) {
        data_done(c);
        return;
    }
    if (c->data_fd < 0 || x->fd < 0) {
        xfer_finish(c, 426, NULL);
        return;
    }
    x->bufn = left < SF_CHUNK ? (size_t)left : SF_CHUNK;
    q = dyn_aio_queued(c->sv->aio, c->data_fd);
    if (q >= FTP_DATA_OUT_MAX || x->bufn > FTP_DATA_OUT_MAX - q) {
        xfer_finish(c, 426, NULL);
        return;
    }
    fd = fcntl(x->fd, F_DUPFD_CLOEXEC, 0);
    if (fd < 0) {
        xfer_finish(c, 451, NULL);
        return;
    }
    // dyn_aio_sendfile takes ownership of fd and closes it on both success and failure (data_fd >= 0 guaranteed above)
    if (dyn_aio_sendfile(c->sv->aio, c->data_fd, fd, (off_t)x->off, x->bufn, on_sendfile_done, c) != 0)
        xfer_finish(c, 426, NULL);
}

static void sf_next(ftp_conn_t* c)
{
    tramp(c, sf_once);
}

static void on_pump_sent(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (c->dead || c->x.stage != XS_RUN || c->x.kind != XK_RETR)
        return;
    c->x.sending = 0;
    if (res < 0) {
        xfer_finish(c, 426, NULL);
        return;
    }
    c->x.deadline_ms = now_ms() + c->sv->cfg.data_ms;
    pump_read(c);
}

static void xjob_done_cb(void* arg)
{
    ftp_xjob_t* j = (ftp_xjob_t*)arg;
    ftp_conn_t* c = j->c;
    ftp_srv_t* sv = c->sv;
    ftp_xfer_t* x = &c->x;
    int write = j->write, err = j->err;
    size_t n = j->n, len = j->len;
    uint8_t* p = j->p;
    ftpk_ascii_t as = j->as;
    x->busy = 0;
    sv->cb_depth++;
    if (c->dead || x->stage == XS_DONE) {
        if (x->stage == XS_DONE && !x->done)
            xfer_release(c);
    } else if (!write) {
        x->as = as;
        if (err)
            xfer_finish(c, 451, NULL);
        else if (!n)
            data_done(c);
        else {
            size_t q = c->data_fd >= 0 ? dyn_aio_queued(sv->aio, c->data_fd) : FTP_DATA_OUT_MAX;
            x->off += n;
            x->bytes += len;
            x->sending = 1;
            if (c->data_fd < 0 || q >= FTP_DATA_OUT_MAX || len > FTP_DATA_OUT_MAX - q || dyn_aio_send(sv->aio, c->data_fd, p, len, 0, on_pump_sent, c) != 0)
                xfer_finish(c, 426, NULL);
        }
    } else {
        x->as = as;
        x->off += len;
        if (err)
            xfer_finish(c, err == ENOSPC ? 552 : 451, NULL);
        else
            stor_maybe_write(c);
        resume_data_recv(c);
    }
    if (c->dead && x->stage == XS_DONE)
        xfer_release(c);
    if (!c->dead && !c->busy && !c->in_after && c->eng.pend == PE_XFER && c->x.kind == XK_NONE)
        xfer_begin(c);
    ftp_conn_unref(c);
    sv->cb_depth--;
    ftp_srv_unref(sv);
}

static void stor_maybe_write(ftp_conn_t* c)
{
    ftp_xfer_t* x = &c->x;
    ftp_xjob_t* j;
    if (x->stage == XS_DONE || x->busy)
        return;
    if (x->bufn < XCHUNK && !(x->eof && x->bufn)) {
        if (x->eof) {
            if (x->aborted)
                xfer_finish(c, 426, NULL);
            else if (x->ascii && x->as.cr) {
                x->bufn = 0;
                x->eof = 1;
                j = &c->xjob;
                memset(j, 0, sizeof *j);
                j->c = c;
                j->write = 1;
                j->p = x->buf;
                j->n = 0;
                j->fd = x->fd;
                j->off = x->off;
                j->ascii = 1;
                j->last = 1;
                j->as = x->as;
                xsubmit(c, j);
            } else
                xfer_finish(c, 226, NULL);
            return;
        }
        return;
    }
    j = &c->xjob;
    memset(j, 0, sizeof *j);
    j->c = c;
    j->write = 1;
    j->p = c->xmem + XCAP;
    memcpy(j->p + 1, x->buf, x->bufn);
    j->n = x->bufn;
    x->bufn = 0;
    j->fd = x->fd;
    j->off = x->off;
    j->ascii = x->ascii;
    j->last = x->eof;
    j->as = x->as;
    xsubmit(c, j);
}

static void on_data_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_conn_t* c = (ftp_conn_t*)ud;
    ftp_xfer_t* x = &c->x;
    (void)aio;
    if (c->dead || x->stage == XS_DONE || x->stage == XS_WAIT)
        return;
    if (x->kind != XK_STOR && x->kind != XK_APPE) {
        if (res <= 0 && x->stage == XS_RUN && x->kind == XK_RETR && !x->tls)
            xfer_finish(c, 426, NULL);
        return;
    }
    if (res > 0) {
        if (x->bufn + len > x->bufcap) {
            xfer_finish(c, 451, NULL);
            return;
        }
        memcpy(x->buf + x->bufn, buf, len);
        x->bufn += len;
        x->bytes += len;
        x->deadline_ms = now_ms() + c->sv->cfg.data_ms;
        if (x->bufn >= 2 * XCHUNK || throttled(c))
            dyn_aio_cancel(c->sv->aio, on_data_recv, c), x->sending = 2;
        stor_maybe_write(c);
        return;
    }
#ifdef CONFIG_TLS
    if (x->tls && !(res < 0 && x->tls_conn && dyn_tls_peer_closed((dyn_tls_conn_t*)x->tls_conn)))
        x->aborted = 1;
#endif
    if (!x->tls && res < 0)
        x->aborted = 1;
    x->eof = 1;
    stor_maybe_write(c);
}

static void resume_data_recv(ftp_conn_t* c)
{
    ftp_xfer_t* x = &c->x;
    if (x->sending == 2 && x->bufn < XCHUNK && c->data_fd >= 0 && !x->eof) {
        x->sending = 0;
        if (x->stage == XS_THROTTLE)
            x->stage = XS_RUN;
        dyn_aio_recv(c->sv->aio, c->data_fd, 0, 1, on_data_recv, c);
    }
}

static void refuse_sent(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    (void)res;
    (void)buf;
    (void)len;
    dyn_aio_close(aio, (int)(intptr_t)ud);
}

static void refuse(dyn_aio_t* aio, int fd, const char* msg)
{
    if (dyn_aio_send(aio, fd, msg, strlen(msg), 0, refuse_sent, (void*)(intptr_t)fd) != 0)
        dyn_aio_close(aio, fd);
}

void ftp_on_accept(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    ftp_srv_t* sv = (ftp_srv_t*)ud;
    ftp_conn_t *c, *o;
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    ftpk_addr_t pa;
    uint32_t same = 0;
    int on = 1;
    (void)buf;
    (void)len;
    if (res < 0)
        return;
    if (sv->closing) {
        dyn_aio_close(aio, res);
        return;
    }
    if (getpeername(res, (struct sockaddr*)&ss, &sl) != 0 || addr_of(&ss, &pa)) {
        dyn_aio_close(aio, res);
        return;
    }
    if ((uint32_t)sv->nconns >= sv->cfg.max_conns) {
        sv->refused++;
        refuse(aio, res, "421 Too many connections, try again later\r\n");
        return;
    }
    for (o = sv->conns; o; o = o->next)
        if (!o->dead && same_host(&o->eng.peer, &pa))
            same++;
    if (same >= sv->cfg.max_per_ip) {
        sv->refused++;
        refuse(aio, res, "421 Too many connections from your address\r\n");
        return;
    }
    c = (ftp_conn_t*)calloc(1, sizeof *c);
    if (c)
        c->linebuf = (uint8_t*)malloc(sv->cfg.line_max);
    if (!c || !c->linebuf) {
        if (c)
            free(c);
        dyn_aio_close(aio, res);
        return;
    }
    c->sv = sv;
    c->fd = res;
    c->refs = 1;
    c->pasv_fd = c->data_fd = -1;
    c->x.fd = -1;
    c->session = JS_UNDEFINED;
    ftpe_init(&c->eng, &sv->cfg, c->linebuf);
    c->eng.peer = pa;
    c->eng.ctl_fam = pa.fam;
    memcpy(&c->peer_ss, &ss, sizeof ss);
    c->peer_len = sl;
    c->local_len = sizeof c->local_ss;
    if (getsockname(res, (struct sockaddr*)&c->local_ss, &c->local_len) != 0)
        memset(&c->local_ss, 0, sizeof c->local_ss);
    if (!inet_ntop(pa.fam == 4 ? AF_INET : AF_INET6, pa.ip, c->peer_ip, sizeof c->peer_ip))
        c->peer_ip[0] = 0;
    c->peer_port = pa.port;
    setsockopt(res, SOL_SOCKET, SO_OOBINLINE, &on, sizeof on);
    sv->refs++;
    c->next = sv->conns;
    sv->conns = c;
    sv->nconns++;
    sv->sessions++;
    if (ftp_session_new(c) < 0) {
        close_fd(c);
        return;
    }
    c->deadline_ms = now_ms() + sv->cfg.idle_ms;
    c->refs++;
    if (sv->cfg.tls == FTP_TLS_IMPLICIT)
        start_tls(c, 1);
    else {
        ftpe_greet(&c->eng);
        (void)flush(c);
    }
    if (!c->dead && dyn_aio_recv(aio, c->fd, 0, 1, on_recv, c) < 0)
        ftp_kill(c, 0);
    ftp_conn_unref(c);
}

void ftp_run_parked(ftp_srv_t* sv)
{
    ftp_conn_t *c, *next;
    int again = 1;
    while (again) {
        again = 0;
        for (c = sv->conns; c; c = next) {
            c->refs++;
            if (c->parked && dyn_aio_pool_warm(sv->aio) != 0) {
                c->parked = 0;
                job_work(&c->job);
                job_done_cb(&c->job);
                again = 1;
            }
            next = c->next;
            ftp_conn_unref(c);
        }
    }
}

void ftp_tick(void* ud)
{
    ftp_srv_t* sv = (ftp_srv_t*)ud;
    ftp_conn_t *c, *next;
    uint64_t now = now_ms();
    sv->cb_depth++;
    ftp_run_parked(sv);
    for (c = sv->conns; c; c = next) {
        ftp_xfer_t* x = &c->x;
        c->refs++;
        if (c->xmem && x->kind == XK_NONE && !x->busy && now - c->xmem_idle_ms >= XMEM_KEEP_MS) {
            dyn_nat_free(c->xmem);
            c->xmem = NULL;
        }
        if (c->parked) {
            c->parked = 0;
            if (dyn_aio_offload_cpu(sv->aio, job_work, job_done_cb, &c->job) != 0)
                c->parked = 1;
        } else if (!c->dead && c->holding && now >= c->hold_until) {
            c->holding = 0;
            if (flush(c) == 0)
                ftp_kick(c);
        } else if (!c->dead && xfer_active(c)) {
            if (x->stage == XS_THROTTLE && now >= x->next_ms) {
                x->stage = XS_RUN;
                if (x->kind == XK_RETR)
                    pump_read(c);
                else
                    resume_data_recv(c);
            } else if (x->stage != XS_THROTTLE && !x->busy && now >= x->deadline_ms)
                xfer_finish(c, x->stage == XS_WAIT || x->stage == XS_HS ? 425 : 426, NULL);
            else if (x->kind == XK_STOR || x->kind == XK_APPE)
                resume_data_recv(c);
        } else if (!c->dead && !c->busy && !c->waiting && !c->closing && !c->tls_wait && c->deadline_ms && now >= c->deadline_ms) {
            c->deadline_ms = 0;
            submit(c, SOP_TIMEOUT);
        } else if (!c->dead && c->tls_wait && c->deadline_ms && now >= c->deadline_ms)
            ftp_kill(c, 0);
        next = c->next;
        ftp_conn_unref(c);
    }
    sv->cb_depth--;
    sv->refs++;
    ftp_srv_unref(sv);
}
#endif
