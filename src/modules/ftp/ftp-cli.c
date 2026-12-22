#include "ftp-cli.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FTP)
#include "dyna-io.h"

#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define FC_1XX_MAX 8

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int64_t deadline_of(const fc_t* c)
{
    return now_ms() + (int64_t)c->cfg.timeout_ms;
}

static int fail(fc_t* c, int kind, const char* msg)
{
    if (!c->err->kind) {
        c->err->kind = kind;
        snprintf(c->err->msg, sizeof c->err->msg, "%.190s", msg);
    }
    return -1;
}

static int broke(fc_t* c, int kind, const char* msg)
{
    c->broken = 1;
    return fail(c, kind, msg);
}

static int cancelled(fc_t* c)
{
    return atomic_load_explicit(&c->cancelled, memory_order_acquire) ? fail(c, FC_E_CLOSED, "the client was closed") : 0;
}

static int wait_fd(fc_t* c, int fd, short events, int64_t deadline)
{
    for (;;) {
        struct pollfd p[2];
        int64_t left = deadline - now_ms();
        int n;
        if (cancelled(c))
            return -1;
        if (left <= 0)
            return fail(c, FC_E_TIMEOUT, "timed out waiting for the server");
        p[0].fd = fd;
        p[0].events = events;
        p[0].revents = 0;
        p[1].fd = c->wake[0];
        p[1].events = POLLIN;
        p[1].revents = 0;
        n = poll(p, 2, left > INT_MAX ? INT_MAX : (int)left);
        if (n < 0 && errno != EINTR)
            return fail(c, FC_E_CONNECTION, "poll failed");
        if (n > 0 && p[0].revents && !p[1].revents)
            return 0;
    }
}

static int raw_send(fc_t* c, int fd, const uint8_t* p, size_t n, int64_t deadline)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
        } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (wait_fd(c, fd, POLLOUT, deadline))
                return -1;
        } else if (!(w < 0 && errno == EINTR))
            return fail(c, FC_E_CONNECTION, "the connection was lost while sending");
    }
    return 0;
}

static ssize_t raw_recv(fc_t* c, int fd, uint8_t* p, size_t n, int64_t deadline)
{
    for (;;) {
        ssize_t r = recv(fd, p, n, 0);
        if (r >= 0)
            return r;
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            if (wait_fd(c, fd, POLLIN, deadline))
                return -1;
        } else if (errno != EINTR)
            return fail(c, FC_E_CONNECTION, "the connection was lost while receiving");
    }
}

static void ch_close(fc_ch_t* ch)
{
#ifdef CONFIG_TLS
    if (ch->tls)
        dyn_tls_conn_free((dyn_tls_conn_t*)ch->tls);
#endif
    ch->tls = NULL;
    if (ch->fd >= 0)
        close(ch->fd);
    ch->fd = -1;
}

#ifdef CONFIG_TLS
static int tls_flush(fc_t* c, fc_ch_t* ch, int64_t deadline)
{
    int n;
    while ((n = dyn_tls_pull((dyn_tls_conn_t*)ch->tls, c->obuf, sizeof c->obuf)) > 0)
        if (raw_send(c, ch->fd, c->obuf, (size_t)n, deadline))
            return -1;
    return 0;
}

static int tls_more(fc_t* c, fc_ch_t* ch, int64_t deadline)
{
    ssize_t n;
    // a peer that floods records without payload never reaches wait_fd, so check here too
    if (cancelled(c))
        return -1;
    if (now_ms() >= deadline)
        return fail(c, FC_E_TIMEOUT, "timed out waiting for the server");
    n = raw_recv(c, ch->fd, c->ibuf, sizeof c->ibuf, deadline);
    if (n <= 0)
        return n == 0 ? -2 : -1;
    if (dyn_tls_feed((dyn_tls_conn_t*)ch->tls, c->ibuf, (size_t)n))
        return fail(c, FC_E_TLS, "TLS input failed");
    return 0;
}

static int tls_start(fc_t* c, fc_ch_t* ch, int data)
{
    dyn_tls_conn_t* t;
    int64_t deadline = deadline_of(c);
    char err[192];
    t = dyn_tls_conn_new((dyn_tls_ctx_t*)c->tctx, c->cfg.servername, err, sizeof err);
    if (!t)
        return fail(c, FC_E_TLS, err);
    ch->tls = t;
    if (data)
        (void)dyn_tls_resume_from(t, (dyn_tls_conn_t*)c->ctl.tls);
    for (;;) {
        int rc = dyn_tls_handshake(t), more;
        if (rc < 0) {
            fail(c, FC_E_TLS, dyn_tls_error(t));
            (void)tls_flush(c, ch, deadline);
            return -1;
        }
        if (tls_flush(c, ch, deadline))
            return -1;
        if (rc == 1)
            return 0;
        more = tls_more(c, ch, deadline);
        if (more == -2)
            return fail(c, FC_E_TLS, "the server closed the connection during the TLS handshake");
        if (more)
            return -1;
    }
}
#else
static int tls_start(fc_t* c, fc_ch_t* ch, int data)
{
    (void)ch;
    (void)data;
    return fail(c, FC_E_TLS, "this build has no TLS");
}
#endif

static int ch_write(fc_t* c, fc_ch_t* ch, const uint8_t* p, size_t n, int64_t deadline)
{
    if (cancelled(c))
        return -1;
    if (!ch->tls)
        return raw_send(c, ch->fd, p, n, deadline);
#ifdef CONFIG_TLS
    while (n) {
        int w = dyn_tls_write((dyn_tls_conn_t*)ch->tls, p, n > 16384 ? 16384 : n);
        if (w <= 0)
            return fail(c, FC_E_TLS, dyn_tls_error((dyn_tls_conn_t*)ch->tls));
        if (tls_flush(c, ch, deadline))
            return -1;
        p += w;
        n -= (size_t)w;
    }
#endif
    return 0;
}

static ssize_t ch_read(fc_t* c, fc_ch_t* ch, uint8_t* out, size_t cap, int64_t deadline)
{
    if (cancelled(c))
        return -1;
    if (!ch->tls)
        return raw_recv(c, ch->fd, out, cap, deadline);
#ifdef CONFIG_TLS
    for (;;) {
        dyn_tls_conn_t* t = (dyn_tls_conn_t*)ch->tls;
        int got = dyn_tls_read(t, out, cap), more;
        if (got > 0)
            return got;
        if (got < 0)
            return dyn_tls_peer_closed(t) ? 0 : fail(c, FC_E_TLS, dyn_tls_error(t));
        if (tls_flush(c, ch, deadline))
            return -1;
        more = tls_more(c, ch, deadline);
        if (more)
            return more;
    }
#else
    return -1;
#endif
}

static int tcp_connect(fc_t* c, const struct sockaddr* sa, socklen_t len)
{
    int fd = dyn_net_socket_cloexec(sa->sa_family, SOCK_STREAM, 0), err = 0;
    socklen_t el = sizeof err;
    if (fd < 0)
        return fail(c, FC_E_CONNECTION, "cannot create a socket");
#ifdef SO_NOSIGPIPE
    {
        int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    }
#endif
    if (dyn_net_set_nonblock(fd) < 0)
        fail(c, FC_E_CONNECTION, "cannot set the socket non-blocking");
    else if (connect(fd, sa, len) == 0)
        err = 0;
    else if (errno != EINPROGRESS && errno != EINTR)
        fail(c, FC_E_CONNECTION, "connect failed");
    else if (!wait_fd(c, fd, POLLOUT, deadline_of(c)) && (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el) < 0 || err))
        fail(c, FC_E_CONNECTION, "connect failed");
    if (c->err->kind) {
        close(fd);
        return -1;
    }
    dyn_net_set_nodelay(fd);
    return fd;
}

static int ctl_dial(fc_t* c)
{
    struct addrinfo hints, *res = NULL, *ai;
    char port[8];
    int fd = -1;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port, sizeof port, "%u", (unsigned)c->cfg.port);
    if (getaddrinfo(c->cfg.host, port, &hints, &res) != 0 || !res)
        return fail(c, FC_E_CONNECTION, "cannot resolve the host");
    for (ai = res; ai && !cancelled(c); ai = ai->ai_next) {
        c->err->kind = 0;
        fd = tcp_connect(c, ai->ai_addr, ai->ai_addrlen);
        if (fd >= 0)
            break;
    }
    freeaddrinfo(res);
    if (fd < 0)
        return fail(c, FC_E_CONNECTION, "connect failed");
    c->ctl.fd = fd;
    c->peer_len = sizeof c->peer;
    if (getpeername(fd, (struct sockaddr*)&c->peer, &c->peer_len) < 0)
        return fail(c, FC_E_CONNECTION, "the connection was lost");
    return 0;
}

static int ctl_reply(fc_t* c)
{
    int64_t deadline = deadline_of(c);
    ftpk_rp_reset(&c->rp);
    for (;;) {
        ssize_t n;
        if (c->rpos < c->rlen) {
            size_t used = 0;
            int rc = ftpk_rp_feed(&c->rp, c->rbuf + c->rpos, c->rlen - c->rpos, &used);
            c->rpos += used;
            if (rc == FTPK_OK)
                return c->rp.code;
            if (rc != FTPK_NEED)
                return broke(c, rc == FTPK_ENOMEM ? FC_E_NOMEM : FC_E_PROTOCOL, rc == FTPK_ELONG ? "the server reply is too long" : "malformed server reply");
        }
        c->rpos = c->rlen = 0;
        n = ch_read(c, &c->ctl, c->rbuf, sizeof c->rbuf, deadline);
        if (n <= 0)
            return broke(c, FC_E_CONNECTION, "the server closed the control connection");
        c->rlen = (size_t)n;
    }
}

static int reply_error(fc_t* c, int kind)
{
    const char* t;
    size_t i, n, k;
    ftpk_rp_last(&c->rp, &t, &n);
    if (c->rp.code == 421)
        c->broken = 1;
    if (c->err->kind)
        return -1;
    c->err->kind = kind;
    c->err->reply = c->rp.code;
    k = (size_t)snprintf(c->err->msg, sizeof c->err->msg, "%d ", c->rp.code);
    for (i = 0; i < n && k + 1 < sizeof c->err->msg; i++)
        c->err->msg[k++] = t[i] >= 0x20 && t[i] < 0x7F ? t[i] : '?';
    c->err->msg[k] = 0;
    return -1;
}

static int send_line(fc_t* c, const char* verb, const char* arg)
{
    char line[FTPK_PATH_MAX + 16];
    size_t vn = strlen(verb), an = arg ? strlen(arg) : 0;
    if (vn + an + 4 > sizeof line || (arg && (memchr(arg, '\r', an) || memchr(arg, '\n', an))))
        return fail(c, FC_E_PROTOCOL, "argument not allowed in a command");
    memcpy(line, verb, vn);
    if (an) {
        line[vn++] = ' ';
        memcpy(line + vn, arg, an);
        vn += an;
    }
    memcpy(line + vn, "\r\n", 2);
    if (ch_write(c, &c->ctl, (const uint8_t*)line, vn + 2, deadline_of(c))) {
        c->broken = 1;
        return -1;
    }
    return 0;
}

static int final_reply(fc_t* c)
{
    int i;
    for (i = 0; i < FC_1XX_MAX; i++) {
        int code = ctl_reply(c);
        if (code < 0 || code >= 200)
            return code;
    }
    return broke(c, FC_E_PROTOCOL, "too many preliminary replies");
}

static int cmd(fc_t* c, const char* verb, const char* arg)
{
    if (send_line(c, verb, arg))
        return -1;
    return final_reply(c);
}

static int expect(fc_t* c, const char* verb, const char* arg, int cls)
{
    int code = cmd(c, verb, arg);
    if (code < 0)
        return -1;
    return code / 100 == cls ? 0 : reply_error(c, FC_E_REPLY);
}

static int login(fc_t* c)
{
    int code;
    if (c->cfg.tls == FTP_TLS_IMPLICIT && tls_start(c, &c->ctl, 0))
        return -1;
    code = final_reply(c);
    if (code < 0)
        return -1;
    if (code != 220)
        return reply_error(c, FC_E_REPLY);
    if (c->cfg.tls == FTP_TLS_EXPLICIT) {
        code = cmd(c, "AUTH", "TLS");
        if (code < 0)
            return -1;
        if (code != 234)
            return fail(c, FC_E_TLS, "the server refused AUTH TLS; no plaintext fallback");
        if (c->rpos != c->rlen)
            return fail(c, FC_E_TLS, "plaintext followed the AUTH TLS reply");
        if (tls_start(c, &c->ctl, 0))
            return -1;
    }
    code = cmd(c, "USER", c->cfg.user);
    if (code == 331)
        code = cmd(c, "PASS", c->cfg.password);
    if (code < 0)
        return -1;
    if (code != 230 && code != 232 && code != 202)
        return reply_error(c, FC_E_AUTH);
    if (c->cfg.tls != FTP_TLS_NONE && (expect(c, "PBSZ", "0", 2) || expect(c, "PROT", "P", 2)))
        return -1;
    return expect(c, "TYPE", "I", 2);
}

static void wipe(char* p)
{
    volatile char* v = p;
    while (v && *v)
        *v++ = 0;
}

static int do_connect(fc_t* c)
{
    int rc;
    if (c->ctl.fd >= 0)
        return fail(c, FC_E_STATE, "already connected");
#ifdef CONFIG_TLS
    if (c->cfg.tls != FTP_TLS_NONE) {
        dyn_tls_opts_t o;
        char err[192];
        memset(&o, 0, sizeof o);
        o.ca_file = c->cfg.ca;
        c->tctx = dyn_tls_ctx_client(&o, err, sizeof err);
        if (!c->tctx)
            return broke(c, FC_E_TLS, err);
    }
#endif
    rc = ctl_dial(c);
    if (!rc)
        rc = login(c);
    wipe(c->cfg.password);
    if (rc)
        c->broken = 1;
    return rc;
}

static int data_open(fc_t* c, fc_ch_t* d)
{
    struct sockaddr_storage sa;
    const char* t;
    size_t n;
    uint16_t port = 0;
    int code, fd;
    if (!c->no_epsv) {
        code = cmd(c, "EPSV", NULL);
        if (code < 0)
            return -1;
        ftpk_rp_last(&c->rp, &t, &n);
        if (code == 229) {
            if (ftpk_epsv_parse((const uint8_t*)t, n, &port) != FTPK_OK)
                return broke(c, FC_E_PROTOCOL, "malformed EPSV reply");
        } else if (code >= 500 && c->peer.ss_family == AF_INET)
            c->no_epsv = 1;
        else
            return reply_error(c, FC_E_REPLY);
    }
    if (c->no_epsv) {
        ftpk_addr_t a;
        code = cmd(c, "PASV", NULL);
        if (code < 0)
            return -1;
        if (code != 227)
            return reply_error(c, FC_E_REPLY);
        ftpk_rp_last(&c->rp, &t, &n);
        if (ftpk_pasv_parse((const uint8_t*)t, n, &a) != FTPK_OK)
            return broke(c, FC_E_PROTOCOL, "malformed PASV reply");
        port = a.port;
    }
    if (!port)
        return broke(c, FC_E_PROTOCOL, "the server announced port 0");
    sa = c->peer;
    if (sa.ss_family == AF_INET6)
        ((struct sockaddr_in6*)(void*)&sa)->sin6_port = htons(port);
    else
        ((struct sockaddr_in*)(void*)&sa)->sin_port = htons(port);
    fd = tcp_connect(c, (const struct sockaddr*)&sa, c->peer_len);
    if (fd < 0)
        return -1;
    d->fd = fd;
    return 0;
}

static int xfer_begin(fc_t* c, fc_ch_t* d, const char* verb, const char* arg, uint64_t rest)
{
    int code;
    if (data_open(c, d))
        return -1;
    if (rest) {
        char num[24];
        snprintf(num, sizeof num, "%llu", (unsigned long long)rest);
        code = cmd(c, "REST", num);
        if (code < 0)
            return -1;
        if (code != 350)
            return reply_error(c, FC_E_REPLY);
    }
    if (send_line(c, verb, arg))
        return -1;
    code = ctl_reply(c);
    if (code < 0)
        return -1;
    if (code / 100 == 2)
        return broke(c, FC_E_PROTOCOL, "the server completed a transfer before starting it");
    if (code / 100 != 1) {
        reply_error(c, FC_E_REPLY);
        // a server may keep the marker of a rejected transfer and apply it to the next one
        if (rest && !c->broken)
            (void)cmd(c, "REST", "0");
        return -1;
    }
    if (c->cfg.tls != FTP_TLS_NONE && tls_start(c, d, 1)) {
        c->broken = 1;
        return -1;
    }
    return 0;
}

static int xfer_end(fc_t* c, fc_ch_t* d)
{
    int code;
    ch_close(d);
    code = final_reply(c);
    if (code < 0)
        return -1;
    return code / 100 == 2 ? 0 : reply_error(c, FC_E_REPLY);
}

static int out_put(fc_t* c, fc_op_t* op, const uint8_t* p, size_t n, uint64_t max)
{
    if (n > max - op->outn)
        return fail(c, FC_E_LIMIT, "the server sent more than the configured limit");
    if (n > op->outcap - op->outn) {
        size_t cap = op->outcap ? op->outcap : FC_IO;
        uint8_t* q;
        while (cap - op->outn < n)
            cap *= 2;
        if (cap > max)
            cap = (size_t)max;
        q = (uint8_t*)realloc(op->out, cap);
        if (!q)
            return fail(c, FC_E_NOMEM, "out of memory");
        op->out = q;
        op->outcap = cap;
    }
    memcpy(op->out + op->outn, p, n);
    op->outn += n;
    return 0;
}

static int file_put(int fd, const uint8_t* p, size_t n)
{
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w > 0) {
            p += w;
            n -= (size_t)w;
        } else if (!(w < 0 && errno == EINTR))
            return -1;
    }
    return 0;
}

static int pull(fc_t* c, fc_op_t* op, fc_ch_t* d, int fd, uint64_t max)
{
    uint8_t* buf = (uint8_t*)malloc(FC_IO);
    int rc = -1;
    if (!buf)
        fail(c, FC_E_NOMEM, "out of memory");
    while (buf) {
        ssize_t n = ch_read(c, d, buf, FC_IO, deadline_of(c));
        if (n == 0) {
            rc = 0;
            break;
        }
        if (n < 0) {
            if (n == -2)
                fail(c, FC_E_TLS, "the data connection ended without TLS close_notify (truncated)");
            break;
        }
        op->num += (uint64_t)n;
        if (fd >= 0) {
            if (file_put(fd, buf, (size_t)n)) {
                fail(c, FC_E_LOCAL, "cannot write the local file");
                break;
            }
        } else if (out_put(c, op, buf, (size_t)n, max))
            break;
    }
    free(buf);
    if (rc)
        c->broken = 1;
    return rc;
}

static int local_open(fc_t* c, const char* path, int flags, struct stat* st)
{
    int fd = open(path, flags | O_NONBLOCK | O_CLOEXEC, 0666);
    if (fd < 0)
        return fail(c, FC_E_LOCAL, "cannot open the local file");
    if (fstat(fd, st) < 0 || !S_ISREG(st->st_mode)) {
        close(fd);
        return fail(c, FC_E_LOCAL, "the local path is not a regular file");
    }
    return fd;
}

static int do_retr(fc_t* c, fc_op_t* op, fc_ch_t* d)
{
    struct stat st;
    uint64_t off = op->offset;
    int fd = -1, made = 0, rc;
    if (op->b) {
        made = access(op->b, F_OK) != 0;
        fd = local_open(c, op->b, O_WRONLY | O_CREAT, &st);
        if (fd < 0)
            return -1;
        if (op->resume)
            off = (uint64_t)st.st_size;
    }
    rc = xfer_begin(c, d, "RETR", op->a, off);
    if (rc && made)
        unlink(op->b);
    if (!rc && fd >= 0 && (ftruncate(fd, (off_t)off) < 0 || lseek(fd, (off_t)off, SEEK_SET) < 0))
        rc = broke(c, FC_E_LOCAL, "cannot position the local file");
    if (!rc)
        rc = pull(c, op, d, fd, c->cfg.get_max);
    if (fd >= 0 && close(fd) < 0 && !rc)
        rc = broke(c, FC_E_LOCAL, "cannot write the local file");
    return rc ? -1 : xfer_end(c, d);
}

static int remote_size(fc_t* c, const char* path, uint64_t* size)
{
    const char* t;
    size_t i, n;
    uint64_t v = 0;
    int code = cmd(c, "SIZE", path);
    if (code < 0)
        return -1;
    if (code != 213)
        return reply_error(c, FC_E_REPLY);
    ftpk_rp_last(&c->rp, &t, &n);
    for (i = 0; i < n; i++) {
        unsigned digit = (unsigned)t[i] - '0';
        if (digit > 9 || v > (UINT64_MAX - digit) / 10)
            break;
        v = v * 10 + digit;
    }
    if (!n || i != n)
        return broke(c, FC_E_PROTOCOL, "malformed SIZE reply");
    *size = v;
    return 0;
}

// close_notify, half-close, then read to EOF: closing with unread session tickets sends RST and drops queued data
static void push_end(fc_t* c, fc_ch_t* d)
{
    uint8_t sink[512];
    int64_t deadline = deadline_of(c);
#ifdef CONFIG_TLS
    if (d->tls && dyn_tls_shutdown((dyn_tls_conn_t*)d->tls) == 0)
        (void)tls_flush(c, d, deadline);
#endif
    shutdown(d->fd, SHUT_WR);
    while (now_ms() < deadline) {
        struct pollfd p[2];
        ssize_t n = recv(d->fd, sink, sizeof sink, 0);
        if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
            break;
        if (n > 0)
            continue;
        p[0].fd = d->fd;
        p[0].events = POLLIN;
        p[0].revents = 0;
        p[1].fd = c->wake[0];
        p[1].events = POLLIN;
        p[1].revents = 0;
        if (poll(p, 2, (int)(deadline - now_ms() > 0 ? deadline - now_ms() : 0)) <= 0 || p[1].revents)
            break;
    }
}

static int do_stor(fc_t* c, fc_op_t* op, fc_ch_t* d)
{
    struct stat st;
    const char* verb = op->append ? "APPE" : "STOR";
    uint64_t rest = op->offset;
    size_t done = 0;
    uint8_t* buf = NULL;
    int fd = -1, rc = 0;
    if (op->b) {
        fd = local_open(c, op->b, O_RDONLY, &st);
        if (fd < 0)
            return -1;
        if (op->resume) {
            uint64_t have = 0;
            if (remote_size(c, op->a, &have)) {
                if (c->err->reply != 550) {
                    close(fd);
                    return -1;
                }
                memset(c->err, 0, sizeof *c->err);
            }
            if (have > (uint64_t)st.st_size || lseek(fd, (off_t)have, SEEK_SET) < 0) {
                close(fd);
                return fail(c, FC_E_LOCAL, "the remote file is longer than the local one");
            }
            if (have)
                verb = "APPE";
        }
        buf = (uint8_t*)malloc(FC_IO);
        if (!buf) {
            close(fd);
            return fail(c, FC_E_NOMEM, "out of memory");
        }
    }
    rc = xfer_begin(c, d, verb, op->a, rest);
    while (!rc) {
        const uint8_t* p;
        size_t n;
        if (fd >= 0) {
            ssize_t r = read(fd, buf, FC_IO);
            if (r < 0 && errno == EINTR)
                continue;
            if (r < 0) {
                rc = broke(c, FC_E_LOCAL, "cannot read the local file");
                break;
            }
            p = buf;
            n = (size_t)r;
        } else {
            p = op->data ? op->data + done : NULL;
            n = op->datan - done < FC_IO ? op->datan - done : FC_IO;
            done += n;
        }
        if (!n) {
            push_end(c, d);
            rc = xfer_end(c, d);
            break;
        }
        if (ch_write(c, d, p, n, deadline_of(c))) {
            c->broken = 1;
            rc = -1;
        } else
            op->num += n;
    }
    free(buf);
    if (fd >= 0)
        close(fd);
    return rc ? -1 : 0;
}

static int list_parse(fc_t* c, fc_op_t* op)
{
    size_t i = 0, lines = 0;
    if (op->outn && op->out[op->outn - 1] != '\n')
        return fail(c, FC_E_PROTOCOL, "the listing is truncated");
    for (i = 0; i < op->outn; i++)
        lines += op->out[i] == '\n';
    if (lines > FC_ENTRIES_MAX)
        return fail(c, FC_E_LIMIT, "the listing has too many entries");
    op->ent = (ftpk_mlsx_t*)malloc((lines ? lines : 1) * sizeof *op->ent);
    if (!op->ent)
        return fail(c, FC_E_NOMEM, "out of memory");
    for (i = 0; i < op->outn;) {
        const uint8_t* s = op->out + i;
        size_t n = (size_t)((const uint8_t*)memchr(s, '\n', op->outn - i) - s);
        ftpk_mlsx_t* e = &op->ent[op->nent];
        i += n + 1;
        if (n && s[n - 1] == '\r')
            n--;
        if (ftpk_mlsx_parse(s, n, e) != FTPK_OK)
            return fail(c, FC_E_PROTOCOL, "malformed MLSD line");
        if (e->type == FTPK_T_CDIR || e->type == FTPK_T_PDIR || (e->namen == 1 && e->name[0] == '.') || (e->namen == 2 && !memcmp(e->name, "..", 2)))
            continue;
        if (!ftpk_name_is_leaf(e->name, e->namen))
            return fail(c, FC_E_PROTOCOL, "a listed name contains a path separator");
        op->nent++;
    }
    return 0;
}

static int do_list(fc_t* c, fc_op_t* op, fc_ch_t* d)
{
    if (xfer_begin(c, d, "MLSD", op->a, 0) || pull(c, op, d, -1, c->cfg.list_max) || xfer_end(c, d))
        return -1;
    return list_parse(c, op);
}

static int do_stat(fc_t* c, fc_op_t* op)
{
    const char *p, *end;
    int code = cmd(c, "MLST", op->a);
    if (code < 0)
        return -1;
    if (code != 250)
        return reply_error(c, FC_E_REPLY);
    p = c->rp.text.p;
    end = p + c->rp.text.n;
    while (p < end) {
        const char* nl = (const char*)memchr(p, '\n', (size_t)(end - p));
        const char* stop = nl ? nl : end;
        if (*p == ' ') {
            if (out_put(c, op, (const uint8_t*)p + 1, (size_t)(stop - p - 1), FTPK_REPLY_MAX))
                return -1;
            op->ent = (ftpk_mlsx_t*)malloc(sizeof *op->ent);
            if (!op->ent)
                return fail(c, FC_E_NOMEM, "out of memory");
            if (ftpk_mlsx_parse(op->out, op->outn, op->ent) != FTPK_OK)
                break;
            op->nent = 1;
            return 0;
        }
        p = stop + 1;
    }
    return fail(c, FC_E_PROTOCOL, "malformed MLST reply");
}

static int do_pwd(fc_t* c, fc_op_t* op)
{
    const char* t;
    size_t n, len = 0;
    char path[FTPK_PATH_MAX];
    int code = cmd(c, "PWD", NULL);
    if (code < 0)
        return -1;
    if (code != 257)
        return reply_error(c, FC_E_REPLY);
    ftpk_rp_last(&c->rp, &t, &n);
    if (ftpk_pwd_parse((const uint8_t*)t, n, path, sizeof path, &len) != FTPK_OK)
        return fail(c, FC_E_PROTOCOL, "malformed PWD reply");
    return out_put(c, op, (const uint8_t*)path, len, sizeof path);
}

static void dispatch(fc_t* c, fc_op_t* op, fc_ch_t* d)
{
    int code;
    switch (op->op) {
    case FC_CONNECT:
        (void)do_connect(c);
        break;
    case FC_LIST:
        (void)do_list(c, op, d);
        break;
    case FC_STAT:
        (void)do_stat(c, op);
        break;
    case FC_SIZE:
        (void)remote_size(c, op->a, &op->num);
        break;
    case FC_PWD:
        (void)do_pwd(c, op);
        break;
    case FC_CWD:
        (void)expect(c, "CWD", op->a, 2);
        break;
    case FC_MKD:
        (void)expect(c, "MKD", op->a, 2);
        break;
    case FC_RMD:
        (void)expect(c, "RMD", op->a, 2);
        break;
    case FC_DELE:
        (void)expect(c, "DELE", op->a, 2);
        break;
    case FC_RENAME:
        if (!expect(c, "RNFR", op->a, 3))
            (void)expect(c, "RNTO", op->b, 2);
        break;
    case FC_RETR:
        (void)do_retr(c, op, d);
        break;
    case FC_STOR:
        (void)do_stor(c, op, d);
        break;
    default:
        code = cmd(c, "QUIT", NULL);
        if (code >= 0 && code / 100 != 2)
            (void)reply_error(c, FC_E_REPLY);
        c->broken = 1;
        break;
    }
}

void fc_run(fc_t* c, fc_op_t* op)
{
    fc_ch_t d = { -1, NULL };
    c->err = &op->err;
    if (!cancelled(c)) {
        if (c->broken)
            fail(c, FC_E_CLOSED, "the connection is closed");
        else if (op->op != FC_CONNECT && c->ctl.fd < 0)
            fail(c, FC_E_STATE, "not connected (call connect() first)");
        else
            dispatch(c, op, &d);
    }
    ch_close(&d);
    if (c->broken)
        ch_close(&c->ctl);
    c->err = NULL;
}

int fc_init(fc_t* c)
{
    int i;
    c->ctl.fd = -1;
    c->wake[0] = c->wake[1] = -1;
    atomic_init(&c->cancelled, 0);
    ftpk_rp_init(&c->rp);
    if (pipe(c->wake) < 0)
        return -1;
    for (i = 0; i < 2; i++) {
        fcntl(c->wake[i], F_SETFD, FD_CLOEXEC);
        dyn_net_set_nonblock(c->wake[i]);
    }
    return 0;
}

void fc_cancel(fc_t* c)
{
    if (!atomic_exchange_explicit(&c->cancelled, 1, memory_order_acq_rel) && c->wake[1] >= 0) {
        ssize_t w = write(c->wake[1], "x", 1);
        (void)w;
    }
}

void fc_close(fc_t* c)
{
    ch_close(&c->ctl);
    c->broken = 1;
}

void fc_free(fc_t* c)
{
    int i;
    ch_close(&c->ctl);
#ifdef CONFIG_TLS
    if (c->tctx)
        dyn_tls_ctx_free((dyn_tls_ctx_t*)c->tctx);
#endif
    c->tctx = NULL;
    for (i = 0; i < 2; i++)
        if (c->wake[i] >= 0)
            close(c->wake[i]);
    c->wake[0] = c->wake[1] = -1;
    ftpk_rp_free(&c->rp);
    wipe(c->cfg.password);
    free(c->cfg.host);
    free(c->cfg.servername);
    free(c->cfg.ca);
    free(c->cfg.user);
    free(c->cfg.password);
    memset(&c->cfg, 0, sizeof c->cfg);
}

void fc_op_free(fc_op_t* op)
{
    free(op->a);
    free(op->b);
    free(op->data);
    free(op->out);
    free(op->ent);
    op->a = op->b = NULL;
    op->data = op->out = NULL;
    op->ent = NULL;
}
#endif
