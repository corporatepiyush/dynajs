#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <errno.h>
#include <arpa/inet.h>

#include "dyna-aio.h"
#include "dyna-tls.h"

#ifndef CONFIG_TLS
int main(void)
{
    printf("test_aio_tls: SKIP (CONFIG_TLS not built; nothing to run) ALL-SKIP\n");
    return 0;
}
#else

#define PAYLOAD (96 * 1024)

static int n_pass, n_fail;
static void ok(int c, const char* w)
{
    if (c) {
        n_pass++;
        printf("  ok    %s\n", w);
    } else {
        n_fail++;
        printf("  FAIL  %s\n", w);
    }
}

static int cli_up, srv_up, srv_fail;
static size_t srv_bytes;
static int srv_calls;
static unsigned char* srv_seen;

static void cli_hs(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)a;
    (void)b;
    (void)n;
    (void)u;
    if (res == 0)
        cli_up = 1;
    else
        srv_fail = 1;
}

static void srv_hs(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)a;
    (void)b;
    (void)n;
    (void)u;
    if (res == 0)
        srv_up = 1;
    else
        srv_fail = 1;
}

static void srv_data(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)a;
    (void)u;
    if (res < 0) {
        srv_fail = 1;
        return;
    }
    if (n == 0)
        return;
    srv_calls++;
    if (srv_bytes + n <= PAYLOAD)
        memcpy(srv_seen + srv_bytes, b, n);
    srv_bytes += n;
}

static void cli_data(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)a;
    (void)res;
    (void)b;
    (void)n;
    (void)u;
}

#define STRAND (48 * 1024)
static struct {
    size_t got, stop_at;
    int eof, err, pause, closing;
    unsigned char seen[STRAND];
} st;

static void strand_data(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    int fd = *(int*)u;
    if (res < 0) {
        st.err = 1;
        return;
    }
    if (res == 0) {
        st.eof++;
        st.stop_at = st.got;
        dyn_aio_cancel(a, strand_data, u);
        return;
    }
    if (st.got + n <= STRAND)
        memcpy(st.seen + st.got, b, n);
    st.got += n;
    if (st.closing)
        dyn_aio_close(a, fd);
    else if (st.pause)
        dyn_aio_cancel(a, strand_data, u);
}

static void spin_until(dyn_aio_t* a, size_t want, int want_eof)
{
    int i;
    for (i = 0; i < 200 && !(st.got >= want && st.eof >= want_eof) && !st.err; i++)
        dyn_aio_run(a, 2);
}

// Pauses a TLS reader with plaintext left inside the engine, then re-arms it
static void strand_case(dyn_tls_ctx_t* sctx, dyn_tls_ctx_t* cctx, const unsigned char* payload,
    int multishot, int peer_eof, int closing)
{
    static int sv[2];
    dyn_aio_t* a = dyn_aio_new(64, 0);
    char err[192], tag[96];
    unsigned char c;
    int i;
    ssize_t peek;
    dyn_tls_conn_t* sconn = dyn_tls_conn_accept(sctx, err, sizeof err);
    dyn_tls_conn_t* cconn = dyn_tls_conn_new(cctx, NULL, err, sizeof err);
    snprintf(tag, sizeof tag, "%s%s%s", multishot ? "multishot" : "single-shot",
        peer_eof ? ", peer at EOF" : ", peer open", closing ? ", closed in callback" : "");
    memset(&st, 0, sizeof st);
    cli_up = srv_up = srv_fail = 0;
    if (!a || !sconn || !cconn || socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        ok(0, "strand setup");
        return;
    }
    for (i = 0; i < 2; i++) {
        int big = 1 << 20;
        fcntl(sv[i], F_SETFL, fcntl(sv[i], F_GETFL, 0) | O_NONBLOCK);
        setsockopt(sv[i], SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
        setsockopt(sv[i], SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    }
    dyn_aio_tls_attach(a, sv[0], sconn, srv_hs, NULL);
    dyn_aio_tls_attach(a, sv[1], cconn, cli_hs, NULL);
    dyn_aio_recv(a, sv[0], 0, 1, strand_data, &sv[0]);
    dyn_aio_recv(a, sv[1], 0, 1, cli_data, NULL);
    dyn_aio_tls_start(a, sv[1]);
    for (i = 0; i < 4000 && !(cli_up && srv_up) && !srv_fail; i++)
        dyn_aio_run(a, 10);
    dyn_aio_cancel(a, strand_data, &sv[0]);
    ok(cli_up && srv_up && dyn_aio_send(a, sv[1], payload, STRAND, 0, NULL, NULL) >= 0, tag);
    for (i = 0; i < 20; i++)
        dyn_aio_run(a, 2);
    if (peer_eof)
        shutdown(sv[1], SHUT_WR);
    st.pause = 1;
    dyn_aio_recv(a, sv[0], 0, multishot, strand_data, &sv[0]);
    spin_until(a, 1, 0);
    peek = recv(sv[0], &c, 1, MSG_PEEK);
    ok(st.got > 0 && st.got < STRAND && (peer_eof ? peek == 0 : peek < 0),
        "the rest is inside the TLS engine, not in the socket");
    if (closing) {
        size_t before = st.got;
        st.closing = 1;
        dyn_aio_recv(a, sv[0], 0, multishot, strand_data, &sv[0]);
        ok(st.got == before, "re-arming delivers nothing synchronously");
        for (i = 0; i < 20; i++)
            dyn_aio_run(a, 2);
        ok(st.got > before && !st.err && !st.eof, "one chunk, then the fd is gone and nothing follows");
    } else {
        size_t before = st.got;
        dyn_aio_recv(a, sv[0], 0, multishot, strand_data, &sv[0]);
        dyn_aio_cancel(a, strand_data, &sv[0]);
        for (i = 0; i < 20; i++)
            dyn_aio_run(a, 2);
        ok(st.got == before && !st.eof, "a re-arm cancelled before the loop runs delivers nothing");
        st.pause = !multishot;
        for (i = 0; i < 16 && st.got < STRAND && !st.err && !st.eof; i++) {
            before = st.got;
            dyn_aio_recv(a, sv[0], 0, multishot, strand_data, &sv[0]);
            spin_until(a, multishot ? STRAND : before + 1, 0);
            if (st.got == before)
                break;
        }
        ok(st.got == STRAND && !st.err && memcmp(st.seen, payload, STRAND) == 0,
            "a re-armed reader gets every stranded byte");
        if (!peer_eof) {
            before = st.got;
            if (!multishot)
                dyn_aio_recv(a, sv[0], 0, 0, strand_data, &sv[0]);
            dyn_aio_send(a, sv[1], payload, 100, 0, NULL, NULL);
            spin_until(a, before + 100, 0);
            ok(st.got == before + 100, "an armed read is then fed from the socket again");
        }
        if (peer_eof) {
            if (!multishot || !st.eof)
                dyn_aio_recv(a, sv[0], 0, multishot, strand_data, &sv[0]);
            spin_until(a, STRAND, 1);
            ok(st.eof == 1 && st.stop_at == STRAND, "EOF arrives once, after the last byte");
        }
        dyn_aio_close(a, sv[0]);
    }
    dyn_aio_close(a, sv[1]);
    dyn_aio_free(a);
}

static struct {
    size_t got;
    int calls, err;
} one;

static void one_data(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)a;
    (void)u;
    if (res < 0) {
        one.err = 1;
        return;
    }
    one.calls++;
    if (one.got + n <= PAYLOAD)
        memcpy(srv_seen + one.got, b, n);
    one.got += n;
}

// Forwards at most piece bytes of ciphertext from one socketpair to the other
static void relay(int from, int to, size_t piece)
{
    unsigned char buf[4096];
    ssize_t n = read(from, buf, piece < sizeof buf ? piece : sizeof buf), off = 0, w;
    while (off < n && (w = write(to, buf + off, (size_t)(n - off))) > 0)
        off += w;
}

// A single-shot TLS reader stays armed while the handshake and a record arrive in pieces
static void pieces_case(dyn_tls_ctx_t* sctx, dyn_tls_ctx_t* cctx, const unsigned char* payload)
{
    int cp[2], sp[2], i;
    dyn_aio_t* a = dyn_aio_new(64, 0);
    char err[192];
    dyn_tls_conn_t* sconn = dyn_tls_conn_accept(sctx, err, sizeof err);
    dyn_tls_conn_t* cconn = dyn_tls_conn_new(cctx, NULL, err, sizeof err);
    cli_up = srv_up = srv_fail = 0;
    memset(&one, 0, sizeof one);
    if (!a || !sconn || !cconn || socketpair(AF_UNIX, SOCK_STREAM, 0, cp) != 0
        || socketpair(AF_UNIX, SOCK_STREAM, 0, sp) != 0) {
        ok(0, "pieces setup");
        return;
    }
    for (i = 0; i < 2; i++) {
        fcntl(cp[i], F_SETFL, fcntl(cp[i], F_GETFL, 0) | O_NONBLOCK);
        fcntl(sp[i], F_SETFL, fcntl(sp[i], F_GETFL, 0) | O_NONBLOCK);
    }
    dyn_aio_tls_attach(a, sp[0], sconn, srv_hs, NULL);
    dyn_aio_tls_attach(a, cp[1], cconn, cli_hs, NULL);
    dyn_aio_recv(a, sp[0], 0, 0, one_data, NULL);
    dyn_aio_recv(a, cp[1], 0, 1, cli_data, NULL);
    dyn_aio_tls_start(a, cp[1]);
    for (i = 0; i < 2000 && !(cli_up && srv_up) && !srv_fail; i++) {
        relay(cp[0], sp[1], 97);
        relay(sp[1], cp[0], 97);
        dyn_aio_run(a, 1);
    }
    ok(cli_up && srv_up && !srv_fail, "handshake in pieces with a single-shot reader armed");
    if (cli_up && srv_up) {
        dyn_aio_send(a, cp[1], payload, 1000, 0, NULL, NULL);
        for (i = 0; i < 600 && !one.calls && !one.err; i++) {
            dyn_aio_run(a, 1);
            relay(cp[0], sp[1], 11);
        }
        ok(one.calls == 1 && one.got == 1000 && !one.err && memcmp(srv_seen, payload, 1000) == 0,
            "a single-shot reader gets a record that arrived in pieces");
        dyn_aio_send(a, cp[1], payload, 50, 0, NULL, NULL);
        for (i = 0; i < 40; i++) {
            dyn_aio_run(a, 1);
            relay(cp[0], sp[1], 4096);
        }
        ok(one.calls == 1, "and is not called again once it has delivered");
    }
    dyn_aio_close(a, sp[0]);
    dyn_aio_close(a, cp[1]);
    close(sp[1]);
    close(cp[0]);
    dyn_aio_free(a);
}

static struct {
    size_t got;
    int paused, bad, rearm, fd;
} hold;

static void hold_data(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    unsigned i;
    (void)u;
    if (res <= 0) {
        hold.bad = 1;
        return;
    }
    for (i = 0; i < n; i++)
        if (b[i] != (uint8_t)((hold.got + i) * 31 + ((hold.got + i) >> 8)))
            hold.bad = 1;
    hold.got += n;
    dyn_aio_cancel(a, hold_data, NULL);
    if (hold.rearm)
        dyn_aio_recv(a, hold.fd, 0, 1, hold_data, NULL);
    else
        hold.paused = 1;
}

static int pause_pair(int sv[2])
{
    int i, big = 1 << 20;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
        return -1;
    for (i = 0; i < 2; i++) {
        fcntl(sv[i], F_SETFL, fcntl(sv[i], F_GETFL, 0) | O_NONBLOCK);
        setsockopt(sv[i], SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
        setsockopt(sv[i], SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    }
    return 0;
}

// A reader that pauses in every callback sees every byte, in order, however soon it re-arms
static void pause_case(const unsigned char* payload, int rearm)
{
    int sv[2], i;
    size_t sent = 0;
    ssize_t w;
    dyn_aio_t* a = dyn_aio_new(64, 0);
    memset(&hold, 0, sizeof hold);
    if (!a || pause_pair(sv) != 0) {
        ok(0, "pause setup");
        return;
    }
    hold.rearm = rearm;
    hold.fd = sv[0];
    while (sent < PAYLOAD && (w = write(sv[1], payload + sent, PAYLOAD - sent)) > 0)
        sent += (size_t)w;
    hold.paused = 1;
    for (i = 0; i < 4000 && hold.got < PAYLOAD && !hold.bad; i++) {
        if (sent < PAYLOAD && (w = write(sv[1], payload + sent, PAYLOAD - sent)) > 0)
            sent += (size_t)w;
        if (hold.paused) {
            hold.paused = 0;
            dyn_aio_recv(a, sv[0], 0, 1, hold_data, NULL);
        }
        dyn_aio_run(a, 1);
    }
    printf("  (paused reader got %zu of %d bytes, re-arm %s)\n", hold.got, PAYLOAD, rearm ? "in the callback" : "later");
    ok(hold.got == PAYLOAD && !hold.bad, rearm ? "a reader re-armed inside its callback loses no byte" : "a paused and re-armed reader loses no byte");
    dyn_aio_close(a, sv[0]);
    close(sv[1]);
    dyn_aio_free(a);
}

// Bytes kept for a paused reader never reach the next owner of the same descriptor number
static void reuse_case(const unsigned char* payload)
{
    int sv[2], nv[2], i;
    size_t sent = 0;
    ssize_t w;
    dyn_aio_t* a = dyn_aio_new(64, 0);
    memset(&hold, 0, sizeof hold);
    if (!a || pause_pair(sv) != 0) {
        ok(0, "reuse setup");
        return;
    }
    while (sent < PAYLOAD && (w = write(sv[1], payload + sent, PAYLOAD - sent)) > 0)
        sent += (size_t)w;
    dyn_aio_recv(a, sv[0], 0, 1, hold_data, NULL);
    for (i = 0; i < 20; i++)
        dyn_aio_run(a, 1);
    close(sv[0]);
    close(sv[1]);
    hold.got = 0;
    hold.bad = 0;
    if (pause_pair(nv) != 0 || nv[0] != sv[0]) {
        printf("  SKIP reuse: the descriptor number was not handed out again\n");
    } else {
        w = write(nv[1], payload, 100);
        dyn_aio_recv(a, nv[0], 0, 1, hold_data, NULL);
        for (i = 0; i < 20; i++)
            dyn_aio_run(a, 1);
        ok(w == 100 && hold.got == 100 && !hold.bad, "a new socket on an old descriptor reads only its own bytes");
        dyn_aio_close(a, nv[0]);
        close(nv[1]);
    }
    dyn_aio_free(a);
}

// The peer sees the end of a closed connection before the loop runs again
static void close_case(void)
{
    int sv[2], i;
    char b[8];
    ssize_t r;
    dyn_aio_t* a = dyn_aio_new(64, 0);
    memset(&hold, 0, sizeof hold);
    if (!a || pause_pair(sv) != 0) {
        ok(0, "close setup");
        return;
    }
    dyn_aio_recv(a, sv[0], 0, 1, hold_data, NULL);
    for (i = 0; i < 5; i++)
        dyn_aio_run(a, 1);
    dyn_aio_close(a, sv[0]);
    r = recv(sv[1], b, sizeof b, MSG_DONTWAIT);
    ok(r == 0, "dyn_aio_close closes the socket before it returns");
    close(sv[1]);
    dyn_aio_free(a);
}

static int acc_lfd, acc_taken;

static void acc_conn(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)b;
    (void)n;
    (void)u;
    if (res >= 0) {
        acc_taken++;
        dyn_aio_close(a, res);
    }
}

static void acc_stop(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)res;
    (void)b;
    (void)n;
    (void)u;
    if (acc_lfd >= 0)
        dyn_aio_close(a, acc_lfd);
    acc_lfd = -1;
}

// A closed listener frees its port at once, and a connection it had already accepted is not left open
static void listener_case(void)
{
    int tv[2], cli, again, i, port;
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    char b[8];
    ssize_t r = -1;
    dyn_aio_t* a = dyn_aio_new(64, 0);
    acc_taken = 0;
    acc_lfd = a ? dyn_aio_listen(a, "127.0.0.1", 0, 8) : -1;
    if (acc_lfd < 0 || pause_pair(tv) != 0 || getsockname(acc_lfd, (struct sockaddr*)&sa, &sl) != 0) {
        ok(0, "listener setup");
        return;
    }
    port = ntohs(sa.sin_port);
    dyn_aio_accept(a, acc_lfd, acc_conn, NULL);
    dyn_aio_recv(a, tv[0], 0, 1, acc_stop, NULL);
    for (i = 0; i < 5; i++)
        dyn_aio_run(a, 1);
    cli = socket(AF_INET, SOCK_STREAM, 0);
    i = write(tv[1], "x", 1) == 1 && connect(cli, (struct sockaddr*)&sa, sizeof sa) == 0;
    ok(i, "listener setup: a stop request and a connection are both pending");
    for (i = 0; i < 200 && acc_lfd >= 0; i++)
        dyn_aio_run(a, 1);
    again = dyn_aio_listen(a, "127.0.0.1", (uint16_t)port, 8);
    ok(acc_lfd < 0 && again >= 0, "the port of a closed listener can be listened on at once");
    ok(acc_taken == 0, "the connection waiting when the listener closed is not handed out");
    fcntl(cli, F_SETFL, fcntl(cli, F_GETFL, 0) | O_NONBLOCK);
    for (i = 0; i < 100; i++) {
        dyn_aio_run(a, 1);
        r = recv(cli, b, sizeof b, 0);
        if (r >= 0 || errno != EAGAIN)
            break;
    }
    ok(r == 0 || (r < 0 && errno != EAGAIN), "no connection of a closed listener stays open");
    if (again >= 0)
        dyn_aio_close(a, again);
    close(cli);
    dyn_aio_close(a, tv[0]);
    close(tv[1]);
    dyn_aio_free(a);
}

static size_t first_got;

static void first_data(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)a;
    (void)res;
    (void)b;
    (void)u;
    first_got += n;
}

static void swap_data(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)res;
    (void)b;
    (void)n;
    (void)u;
    dyn_aio_recv(a, hold.fd, 0, 1, hold_data, NULL);
}

// A second dyn_aio_recv replaces the reader: the old operation hands over what it took and takes no more
static void replace_case(const unsigned char* payload)
{
    int sv[2], tv[2], i;
    unsigned char back[256];
    ssize_t w, w2, t, r;
    size_t before;
    dyn_aio_t* a = dyn_aio_new(64, 0);
    memset(&hold, 0, sizeof hold);
    first_got = 0;
    if (!a || pause_pair(sv) != 0 || pause_pair(tv) != 0) {
        ok(0, "replace setup");
        return;
    }
    hold.rearm = 1;
    hold.fd = sv[0];
    dyn_aio_recv(a, sv[0], 0, 1, first_data, NULL);
    dyn_aio_recv(a, tv[0], 0, 1, swap_data, NULL);
    for (i = 0; i < 5; i++)
        dyn_aio_run(a, 1);
    t = write(tv[1], payload, 1);
    w = write(sv[1], payload, 100);
    for (i = 0; i < 20; i++)
        dyn_aio_run(a, 1);
    before = hold.got;
    ok(t == 1 && w == 100 && before == 100 && !hold.bad && first_got == 0, "the new reader gets what the replaced one had taken");
    dyn_aio_cancel(a, hold_data, NULL);
    for (i = 0; i < 5; i++)
        dyn_aio_run(a, 1);
    w2 = write(sv[1], payload + 100, 100);
    for (i = 0; i < 20; i++)
        dyn_aio_run(a, 1);
    r = recv(sv[0], back, sizeof back, MSG_PEEK);
    ok(w2 == 100 && r == 100 && first_got == 0, "no operation of a replaced reader is left to take bytes");
    dyn_aio_close(a, sv[0]);
    dyn_aio_close(a, tv[0]);
    close(sv[1]);
    close(tv[1]);
    dyn_aio_free(a);
}

static int err_seen;

static void err_data(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)a;
    (void)b;
    (void)n;
    (void)u;
    if (res < 0)
        err_seen++;
}

// After a TLS error the reader is gone and the reactor takes nothing more from the socket
static int sent_res, sent_calls;

static void sent_cb(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)a;
    (void)b;
    (void)n;
    (void)u;
    sent_res = res;
    sent_calls++;
}

// The completion of a send counts every byte, those the socket took at once and those queued behind them
static void sent_count_case(void)
{
    enum { N = 4 << 20 };
    int sv[2], i, small = 8192;
    size_t got = 0;
    static char drain[65536];
    unsigned char* big = (unsigned char*)calloc(1, N);
    dyn_aio_t* a = dyn_aio_new(64, 0);
    sent_res = sent_calls = 0;
    if (!a || !big || pause_pair(sv) != 0) {
        ok(0, "send count setup");
        return;
    }
    setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof small);
    ok(dyn_aio_send(a, sv[0], big, N, 0, sent_cb, NULL) == 0 && !sent_calls,
        "a send larger than the socket takes is partly queued");
    for (i = 0; i < 100000 && !sent_calls; i++) {
        ssize_t r;
        while ((r = recv(sv[1], drain, sizeof drain, MSG_DONTWAIT)) > 0)
            got += (size_t)r;
        dyn_aio_run(a, 1);
    }
    ok(sent_calls == 1 && sent_res == N, "its completion reports the whole length");
    for (i = 0; i < 1000 && got < N; i++) {
        ssize_t r = recv(sv[1], drain, sizeof drain, MSG_DONTWAIT);
        if (r > 0)
            got += (size_t)r, i = 0;
        else
            dyn_aio_run(a, 1);
    }
    ok(got == N, "and the peer reads that many");
    dyn_aio_close(a, sv[0]);
    close(sv[1]);
    dyn_aio_free(a);
    free(big);
}

static int conn_hits;

static void conn_cb(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)a;
    (void)res;
    (void)b;
    (void)n;
    (void)u;
    conn_hits++;
}

// A connect that has not completed can be cancelled, and the owner told so: it drops the reference the callback held
static void connect_cancel_case(void)
{
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    int lfd, fd, i;
    dyn_aio_t* a = dyn_aio_new(64, 0);
    conn_hits = 0;
    lfd = a ? dyn_aio_listen(a, "127.0.0.1", 0, 8) : -1;
    if (lfd < 0 || getsockname(lfd, (struct sockaddr*)&sa, &sl) != 0) {
        ok(0, "connect cancel setup");
        return;
    }
    fd = dyn_aio_connect(a, "127.0.0.1", ntohs(sa.sin_port), conn_cb, NULL);
    ok(fd >= 0 && !conn_hits, "a connect is pending until the loop runs");
    ok(dyn_aio_cancel(a, conn_cb, NULL) == 1, "cancelling it counts one operation");
    for (i = 0; i < 20; i++)
        dyn_aio_run(a, 1);
    ok(!conn_hits, "and its callback never runs");
    if (fd >= 0)
        dyn_aio_close(a, fd);
    dyn_aio_close(a, lfd);
    dyn_aio_free(a);
}

static void error_case(dyn_tls_ctx_t* sctx, dyn_tls_ctx_t* cctx)
{
    int sv[2], i;
    unsigned char junk[64], back[256];
    ssize_t w, r;
    dyn_aio_t* a = dyn_aio_new(64, 0);
    char err[192];
    dyn_tls_conn_t* sconn = dyn_tls_conn_accept(sctx, err, sizeof err);
    dyn_tls_conn_t* cconn = dyn_tls_conn_new(cctx, NULL, err, sizeof err);
    cli_up = srv_up = srv_fail = err_seen = 0;
    if (!a || !sconn || !cconn || pause_pair(sv) != 0) {
        ok(0, "error setup");
        return;
    }
    memset(junk, 0x5a, sizeof junk);
    dyn_aio_tls_attach(a, sv[0], sconn, srv_hs, NULL);
    dyn_aio_tls_attach(a, sv[1], cconn, cli_hs, NULL);
    dyn_aio_recv(a, sv[0], 0, 1, err_data, NULL);
    dyn_aio_recv(a, sv[1], 0, 1, cli_data, NULL);
    dyn_aio_tls_start(a, sv[1]);
    for (i = 0; i < 4000 && !(cli_up && srv_up) && !srv_fail; i++)
        dyn_aio_run(a, 10);
    dyn_aio_cancel(a, err_data, NULL);
    dyn_aio_recv(a, sv[0], 0, 1, err_data, NULL);
    for (i = 0; i < 5; i++)
        dyn_aio_run(a, 2);
    w = write(sv[1], junk, sizeof junk);
    for (i = 0; i < 100 && !err_seen; i++)
        dyn_aio_run(a, 2);
    ok(cli_up && srv_up && w == (ssize_t)sizeof junk && err_seen == 1, "bytes that are no record end the stream with an error");
    w = write(sv[1], junk, sizeof junk);
    for (i = 0; i < 20; i++)
        dyn_aio_run(a, 2);
    r = recv(sv[0], back, sizeof back, MSG_PEEK);
    ok(w == (ssize_t)sizeof junk && err_seen == 1 && r == (ssize_t)sizeof junk, "and the socket is left unread from then on");
    dyn_aio_close(a, sv[0]);
    dyn_aio_close(a, sv[1]);
    dyn_aio_free(a);
}

int main(void)
{
    dyn_aio_t* a;
    dyn_tls_ctx_t *sctx, *cctx;
    dyn_tls_conn_t *sconn, *cconn;
    dyn_tls_opts_t copt;
    unsigned char* payload;
    char err[192], cert[320], key[320];
    char cmd[1024];
    int sv[2], i, spins;
    const char* tmpbase = getenv("TMPDIR");

    setvbuf(stdout, NULL, _IOLBF, 0);
    snprintf(cert, sizeof cert, "%s/aiotls_cert.%ld.pem", tmpbase && *tmpbase ? tmpbase : "/tmp", (long)getpid());
    snprintf(key, sizeof key, "%s/aiotls_key.%ld.pem", tmpbase && *tmpbase ? tmpbase : "/tmp", (long)getpid());
    printf("test_aio_tls: backend=%s\n", dyn_tls_backend());

    snprintf(cmd, sizeof cmd,
        "openssl req -x509 -newkey rsa:2048 -keyout %s -out %s -days 2 "
        "-nodes -subj /CN=localhost >/dev/null 2>&1",
        key, cert);
    if (system(cmd) != 0) {
        printf("test_aio_tls: SKIP (no openssl) ALL-SKIP\n");
        return 0;
    }

    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        printf("test_aio_tls: SKIP (socketpair) ALL-SKIP\n");
        return 0;
    }
    for (i = 0; i < 2; i++) {
        int fl = fcntl(sv[i], F_GETFL, 0);
        int big = 1 << 20;
        if (fl >= 0)
            fcntl(sv[i], F_SETFL, fl | O_NONBLOCK);
        setsockopt(sv[i], SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
        setsockopt(sv[i], SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
    }
    a = dyn_aio_new(64, 0);
    if (!a) {
        printf("test_aio_tls: SKIP (reactor) ALL-SKIP\n");
        return 0;
    }

    {
        dyn_tls_srv_opts_t sopt;
        memset(&sopt, 0, sizeof sopt);
        sopt.cert = cert;
        sopt.key = key;
        sctx = dyn_tls_ctx_server(&sopt, err, sizeof err);
    }
    if (!sctx) {
        printf("  FAIL  server ctx: %s\n", err);
        return 1;
    }
    memset(&copt, 0, sizeof copt);
    copt.insecure = 1;
    copt.min_version = 12;
    cctx = dyn_tls_ctx_client(&copt, err, sizeof err);
    if (!cctx) {
        printf("  FAIL  client ctx: %s\n", err);
        return 1;
    }

    sconn = dyn_tls_conn_accept(sctx, err, sizeof err);
    cconn = dyn_tls_conn_new(cctx, NULL, err, sizeof err);
    if (!sconn || !cconn) {
        printf("  FAIL  conn: %s\n", err);
        return 1;
    }

    ok(dyn_aio_tls_attach(a, sv[0], sconn, srv_hs, NULL) == 0,
        "a server engine attaches to an fd");
    ok(dyn_aio_tls_attach(a, sv[1], cconn, cli_hs, NULL) == 0,
        "a client engine attaches to the other end");
    ok(dyn_aio_tls_attach(a, sv[0], sconn, NULL, NULL) != 0,
        "a SECOND attach on the same fd is refused, not silently replacing it");

    srv_seen = (unsigned char*)malloc(PAYLOAD);
    payload = (unsigned char*)malloc(PAYLOAD);
    if (!srv_seen || !payload) {
        printf("  FAIL  oom\n");
        return 1;
    }
    for (i = 0; i < PAYLOAD; i++)
        payload[i] = (unsigned char)(i * 31 + (i >> 8));

    if (dyn_aio_recv(a, sv[0], 0, 1, srv_data, NULL) < 0 || dyn_aio_recv(a, sv[1], 0, 1, cli_data, NULL) < 0) {
        printf("  FAIL  arm recv\n");
        return 1;
    }
    ok(dyn_aio_tls_start(a, sv[1]) == 0, "the client sends its first flight");

    for (spins = 0; spins < 4000 && !(cli_up && srv_up) && !srv_fail; spins++)
        dyn_aio_run(a, 10);
    ok(cli_up && srv_up && !srv_fail, "both ends complete the handshake");

    if (cli_up && srv_up) {
        ok(dyn_aio_send(a, sv[1], payload, PAYLOAD, 0, NULL, NULL) >= 0,
            "one send of the payload through the seam");
        {
            size_t last = 0;
            int stall = 0;
            for (spins = 0; spins < 3000 && srv_bytes < PAYLOAD && !srv_fail; spins++) {
                dyn_aio_run(a, 2);
                if (srv_bytes == last) {
                    if (++stall > 200)
                        break;
                } else {
                    stall = 0;
                    last = srv_bytes;
                }
            }
        }

        printf("  (delivered %zu bytes in %d callbacks)\n", srv_bytes, srv_calls);
        ok(srv_bytes == PAYLOAD, "every byte arrives from that single send");
        ok(srv_calls > 1, "delivered across several callbacks (informational -- "
                          "the byte count above is what catches a broken drain)");
        ok(srv_bytes == PAYLOAD && memcmp(srv_seen, payload, PAYLOAD) == 0,
            "the plaintext is byte-identical to what was sent");
    }

    {
        int m, e;
        for (m = 0; m < 2; m++)
            for (e = 0; e < 2; e++)
                strand_case(sctx, cctx, payload, m, e, 0);
        strand_case(sctx, cctx, payload, 1, 0, 1);
        pieces_case(sctx, cctx, payload);
        pause_case(payload, 0);
        pause_case(payload, 1);
        reuse_case(payload);
        replace_case(payload);
        close_case();
        listener_case();
        sent_count_case();
        connect_cancel_case();
        error_case(sctx, cctx);
    }
    dyn_aio_close(a, sv[0]);
    dyn_aio_close(a, sv[1]);
    dyn_aio_free(a);
    dyn_tls_ctx_free(sctx);
    dyn_tls_ctx_free(cctx);
    free(srv_seen);
    free(payload);
    unlink(cert);
    unlink(key);

    printf("test_aio_tls: %d passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
#endif
