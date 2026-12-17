#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-aio.h"

#include <arpa/inet.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>

static int g_client_ok;
static int g_port;
/* the accepted socket must be close-on-exec (a spawned child would inherit the
   connection otherwise) and non-blocking (the reactor never blocks on it); the
   io_uring backend gets both from accept flags, the others from fcntl */
static int g_acc_fdflags = -1, g_acc_flflags = -1;

typedef struct {
    JSContext* ctx;
    dyn_aio_t* aio;
} srv_t;
typedef struct {
    srv_t* s;
    int fd;
} conn_t;
static conn_t g_conn;

static void on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len,
    void* ud)
{
    conn_t* c = (conn_t*)ud;
    if (res > 0)
        dyn_aio_send(aio, c->fd, buf, len, 0, NULL, NULL);
    js_std_set_io_reactor(c->s->ctx, -1, NULL, NULL);
}

static void on_accept(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len,
    void* ud)
{
    (void)buf;
    (void)len;
    if (res >= 0) {
        g_acc_fdflags = fcntl(res, F_GETFD);
        g_acc_flflags = fcntl(res, F_GETFL);
        g_conn.s = (srv_t*)ud;
        g_conn.fd = res;
        dyn_aio_recv(aio, res, 0, 1, on_recv, &g_conn);
    }
}

static void* client_main(void* arg)
{
    int fd;
    struct sockaddr_in sa;
    char rx[16];
    ssize_t n;
    (void)arg;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)g_port);
    sa.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (connect(fd, (struct sockaddr*)&sa, sizeof(sa)) < 0) {
        close(fd);
        return NULL;
    }
    if (write(fd, "ping", 4) != 4) {
        close(fd);
        return NULL;
    }
    n = read(fd, rx, sizeof(rx));
    if (n == 4 && memcmp(rx, "ping", 4) == 0)
        g_client_ok = 1;
    close(fd);
    return NULL;
}

int main(void)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = JS_NewContext(rt);
    dyn_aio_t* aio;
    srv_t s;
    pthread_t th;
    int lfd;

    js_std_init_handlers(rt);
    js_std_add_helpers(ctx, 0, NULL);

    aio = dyn_aio_new(256, 0);
    lfd = aio ? dyn_aio_listen(aio, "127.0.0.1", 0, 128) : -1;
    if (!aio || lfd < 0) {
        fprintf(stderr, "listen failed\n");
        return 2;
    }
    {
        struct sockaddr_in la;
        socklen_t ll = sizeof(la);
        if (getsockname(lfd, (struct sockaddr*)&la, &ll) < 0) {
            fprintf(stderr, "getsockname failed\n");
            return 2;
        }
        g_port = ntohs(la.sin_port);
    }
    s.ctx = ctx;
    s.aio = aio;
    dyn_aio_accept(aio, lfd, on_accept, &s);
    js_std_set_io_reactor(ctx, dyn_aio_backend_fd(aio), dyn_aio_drain, aio);

    if (pthread_create(&th, NULL, client_main, NULL) != 0)
        abort();
    js_std_loop(ctx);
    pthread_join(th, NULL);

    dyn_aio_close(aio, lfd);
    dyn_aio_free(aio);
    {
        int cloexec = g_acc_fdflags >= 0 && (g_acc_fdflags & FD_CLOEXEC);
        int nonblock = g_acc_flflags >= 0 && (g_acc_flflags & O_NONBLOCK);
        int fails = !g_client_ok + !cloexec + !nonblock;
        printf("client_ok=%d (expect 1)\n", g_client_ok);
        printf("accepted fd FD_CLOEXEC=%d O_NONBLOCK=%d (expect 1 1)\n", cloexec, nonblock);
        printf("test_aio_echo: fails=%d\n", fails);
        return fails ? 1 : 0;
    }
}
