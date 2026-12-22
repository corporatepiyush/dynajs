// io_uring only: what the reactor holds for a cancelled recv is bounded, and a byte it cannot keep ends the stream.
// Build with -DURING_HELD_MAX=HELD_MAX -Wl,--wrap=malloc (tests/ctest/run.sh test-uring-held).
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "dyna-aio.h"

#define HELD_MAX 100000
#define BUF 65536

static int n_fail, n_pass;
static void ok(int c, const char* w)
{
    if (c)
        n_pass++;
    else
        n_fail++;
    printf("  %s  %s\n", c ? "ok  " : "FAIL", w);
}

void* __real_malloc(size_t n);
void* __wrap_malloc(size_t n);
static size_t fail_size;
static int failed;

void* __wrap_malloc(size_t n)
{
    if (fail_size && n == fail_size) {
        fail_size = 0;
        failed++;
        errno = ENOMEM;
        return NULL;
    }
    return __real_malloc(n);
}

static unsigned char sent[HELD_MAX + 4096];
static struct {
    int fd, err, errs;
    size_t got;
    int bad;
} rd;

static void on_data(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)a;
    (void)u;
    if (res < 0) {
        rd.err = res;
        rd.errs++;
        return;
    }
    if (res == 0)
        return;
    if (rd.got + n > sizeof sent || memcmp(b, sent + rd.got, n))
        rd.bad = 1;
    rd.got += n;
}

static void on_stop(dyn_aio_t* a, int res, const uint8_t* b, unsigned n, void* u)
{
    (void)res;
    (void)b;
    (void)n;
    (void)u;
    dyn_aio_cancel(a, on_data, NULL);
}

static void spin(dyn_aio_t* a, int n)
{
    int i;
    for (i = 0; i < n; i++)
        dyn_aio_run(a, 1);
}

// Sends len bytes that the reader's recv takes before a cancel reaches it, then reads them back
static void held_case(const char* name, size_t len, size_t oom_chunk, size_t want, int want_err)
{
    int sv[2], tv[2], big = 1 << 20;
    char label[160];
    unsigned char back[64];
    dyn_aio_t* a = dyn_aio_new(64, 0);
    memset(&rd, 0, sizeof rd);
    failed = 0;
    if (!a || socketpair(AF_UNIX, SOCK_STREAM, 0, sv) || socketpair(AF_UNIX, SOCK_STREAM, 0, tv)) {
        ok(0, "setup");
        return;
    }
    fcntl(sv[0], F_SETFL, O_NONBLOCK);
    fcntl(sv[1], F_SETFL, O_NONBLOCK);
    fcntl(tv[0], F_SETFL, O_NONBLOCK);
    setsockopt(sv[1], SOL_SOCKET, SO_SNDBUF, &big, sizeof big);
    dyn_aio_recv(a, sv[0], 0, 1, on_data, NULL);
    dyn_aio_recv(a, tv[0], 0, 1, on_stop, NULL);
    spin(a, 5);
    if (write(tv[1], "x", 1) != 1 || write(sv[1], sent, len) != (ssize_t)len) {
        ok(0, "the peer's bytes fit in the socket");
        return;
    }
    fail_size = oom_chunk ? sizeof(void*) + sizeof(size_t) + oom_chunk : 0;
    spin(a, 10);
    snprintf(label, sizeof label, "%s: nothing reaches a cancelled reader", name);
    ok(rd.got == 0 && rd.errs == 0 && failed == (oom_chunk != 0), label);
    dyn_aio_recv(a, sv[0], 0, 1, on_data, NULL);
    spin(a, 10);
    snprintf(label, sizeof label, "%s: got %zu of %zu bytes and error %d", name, rd.got, len, rd.err);
    ok(!rd.bad && rd.got == want && rd.err == want_err && rd.errs == (want_err != 0), label);
    if (want_err) {
        ssize_t w = write(sv[1], sent, sizeof back);
        dyn_aio_recv(a, sv[0], 0, 1, on_data, NULL);
        spin(a, 10);
        snprintf(label, sizeof label, "%s: after the hole the stream only errors", name);
        ok(w == (ssize_t)sizeof back && rd.got == want && rd.errs == 2 && rd.err == want_err, label);
    }
    dyn_aio_close(a, sv[0]);
    dyn_aio_close(a, tv[0]);
    close(sv[1]);
    close(tv[1]);
    dyn_aio_free(a);
}

int main(void)
{
    size_t i;
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (i = 0; i < sizeof sent; i++)
        sent[i] = (unsigned char)(i * 31 + (i >> 8));
    held_case("at the cap", HELD_MAX, 0, HELD_MAX, 0);
    held_case("one byte over the cap", HELD_MAX + 1, 0, BUF, -ENOBUFS);
    held_case("first chunk cannot be kept", HELD_MAX, BUF, 0, -ENOMEM);
    held_case("second chunk cannot be kept", HELD_MAX, HELD_MAX - BUF, BUF, -ENOMEM);
    printf("test_uring_held: %d passed, %d failed\n", n_pass, n_fail);
    return n_fail ? 1 : 0;
}
