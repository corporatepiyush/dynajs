/*
 * test_pty_core.c -- src/core/pty (dyn_pty_*): open pair, fork+exec on the slave, resize, bounded read buffer,
 * ordered write queue, signals, reaping. Cases run children of /bin/sh, cat, stty and sleep.
 *  1. cat in raw mode round-trips 1 MiB of seeded random bytes (NULs included) in random chunk sizes, byte exact.
 *  2. exec failures: unknown file and not-executable are -ENOENT/-EACCES before the fork; bad cwd and a bad
 *     interpreter surface through dyn_pty_exec_done as -errno and the child exits 127.
 *  3. limits: argc, env count, argv+env bytes (E2BIG), dims, buffer caps (EINVAL); nothing leaks.
 *  4. resize/size round trip and the child sees it (stty size); zero/oversize dims are -EINVAL.
 *  5. mode bits: cooked default is CANON|ECHO|ISIG|OPOST, DYN_PTY_F_RAW clears them.
 *  6. exit code 7, SIGKILL of itself, dyn_pty_kill SIGTERM on sleep, ^C byte under ISIG kills cat with SIGINT.
 *  7. EOF: data written before exit drains first, then pump returns 1; 60 short-lived children never lose bytes.
 *  8. backpressure: a 4096-byte read cap holds at 4096 buffered while the child prints 1 MiB, nothing lost.
 *  9. write cap: more than wbuf_max is -ENOBUFS with nothing sent; counters add up.
 * 10. fd hygiene: six inherited non-CLOEXEC fds are closed in the child, 40 spawn/free cycles leave the fd count;
       signals: an inherited SIG_IGN and a blocked signal are reset (the child dies by SIGPIPE/SIGUSR2/SIGUSR1).
 * 11. dyn_pty_free of a live child kills and reaps it (orphan list included); a fork child's free leaves the
 *     parent's child alone (generation).
 * 12. seeded: pty-roundtrip (random chunking vs identity), fuzz entry on 3000 random inputs.
 * 14. a relative program or PATH entry is probed under the child's cwd, where execve resolves it, not under the parent's.
 * 13. allocation failure: every malloc/calloc/realloc of one spawn/read/write/free scenario fails in turn (tests/pty/pty_failalloc.h,
 *     -include in every TU): no crash, no leaked fd or child; a failed orphan-list allocation reaps the child synchronously.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../../src/core/pty/pty-int.h"
#include "../lib/dyn-fuzzkit.h"

#ifndef PTY_FAILALLOC_H
#error "build with -include tests/pty/pty_failalloc.h"
#endif

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static int fails, checks;
#define CHECK(c, ...)                                                    \
    do {                                                                 \
        checks++;                                                        \
        if (!(c)) {                                                      \
            fails++;                                                     \
            printf("FAIL %s:%d ", __FILE__, __LINE__);                    \
            printf(__VA_ARGS__);                                         \
            printf("\n");                                                \
        }                                                                \
    } while (0)

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int count_fds(void)
{
    int n = 0, fd;
    for (fd = 0; fd < 1024; fd++)
        if (fcntl(fd, F_GETFD) >= 0)
            n++;
    return n;
}

static dyn_pty_t* spawn_sh(const char* script, unsigned flags, size_t rmax, size_t wmax)
{
    char* argv[] = { (char*)"sh", (char*)"-c", (char*)script, NULL };
    char* envp[] = { (char*)"PATH=/usr/bin:/bin", (char*)"TERM=xterm", NULL };
    dyn_pty_spawn_t o;
    dyn_pty_t* p = NULL;
    int rc;
    memset(&o, 0, sizeof o);
    o.file = "/bin/sh";
    o.argv = argv;
    o.envp = envp;
    o.flags = flags;
    o.rbuf_max = rmax;
    o.wbuf_max = wmax;
    rc = dyn_pty_spawn(&p, &o);
    if (rc < 0)
        printf("spawn %s: %d\n", script, rc);
    return rc < 0 ? NULL : p;
}

static dyn_pty_t* spawn_argv(const char* file, char* const* argv, unsigned flags)
{
    char* envp[] = { (char*)"PATH=/usr/bin:/bin", (char*)"TERM=xterm", NULL };
    dyn_pty_spawn_t o;
    dyn_pty_t* p = NULL;
    memset(&o, 0, sizeof o);
    o.file = file;
    o.argv = argv;
    o.envp = envp;
    o.flags = flags;
    return dyn_pty_spawn(&p, &o) < 0 ? NULL : p;
}

static void wait_io(dyn_pty_t* p, int want_out, int ms)
{
    struct pollfd pf;
    pf.fd = dyn_pty_fd(p);
    pf.events = (short)(POLLIN | (want_out ? POLLOUT : 0));
    pf.revents = 0;
    if (pf.fd >= 0)
        poll(&pf, 1, ms);
}

static size_t read_all(dyn_pty_t* p, uint8_t* out, size_t cap, double secs)
{
    size_t n = 0;
    double end = now() + secs;
    for (;;) {
        ptrdiff_t r;
        if (n == cap)
            break;
        r = dyn_pty_read(p, out + n, cap - n);
        if (r > 0) {
            n += (size_t)r;
            continue;
        }
        if (r == 0)
            break;
        if (now() > end)
            break;
        wait_io(p, 0, 50);
    }
    return n;
}

static int wait_exit(dyn_pty_t* p, int* code, int* sig, double secs)
{
    double end = now() + secs;
    while (now() < end) {
        uint8_t sink[4096];
        int r = dyn_pty_reap(p, code, sig);
        if (r != 0)
            return r;
        while (dyn_pty_read(p, sink, sizeof sink) > 0) {
        }
        wait_io(p, 0, 20);
    }
    return 0;
}

static void settle(dyn_pty_t* p)
{
    double end = now() + 3;
    while (dyn_pty_exec_done(p) == 0 && now() < end)
        usleep(1000);
}

static void t_roundtrip(void)
{
    char* argv[] = { (char*)"cat", NULL };
    dyn_pty_t* p = spawn_argv("cat", argv, DYN_PTY_F_RAW);
    fk_rng_t rng = fk_stream("pty-roundtrip");
    size_t total = (size_t)1 << 20, sent = 0, got = 0, i;
    uint8_t* src = (uint8_t*)malloc(total);
    uint8_t* dst = (uint8_t*)malloc(total);
    double end = now() + 20;
    CHECK(p && src && dst, "setup");
    if (!p || !src || !dst)
        return;
    fk_bytes(&rng, src, total);
    for (i = 0; i < total; i += 4096)
        src[i] = 0;
    while (got < total && now() < end) {
        ptrdiff_t r;
        if (sent < total) {
            size_t k = fk_split(&rng, total - sent);
            int e = dyn_pty_write(p, src + sent, k);
            if (e == 0)
                sent += k;
            else
                CHECK(e == -ENOBUFS, "write %d", e);
        }
        dyn_pty_flush(p);
        r = dyn_pty_read(p, dst + got, total - got);
        if (r > 0)
            got += (size_t)r;
        else if (r == -EAGAIN)
            wait_io(p, dyn_pty_queued(p) != 0, 20);
        else
            break;
    }
    CHECK(got == total, "echoed %zu of %zu", got, total);
    CHECK(got == total && memcmp(src, dst, total) == 0, "bytes differ");
    CHECK(dyn_pty_accepted(p) == dyn_pty_delivered(p) + dyn_pty_queued(p), "counters");
    free(src);
    free(dst);
    dyn_pty_free(p);
}

static void t_exec_failures(void)
{
    char* argv[] = { (char*)"x", NULL };
    char* argv2[] = { (char*)"sh", (char*)"-c", (char*)"exit 0", NULL };
    dyn_pty_spawn_t o;
    dyn_pty_t* p = NULL;
    char tmpl[512];
    char path[128];
    int fd, rc, code = 0, sig = 0;
    FILE* f;
    memset(&o, 0, sizeof o);
    o.file = "no-such-binary-xyz";
    o.argv = argv;
    CHECK(dyn_pty_spawn(&p, &o) == -ENOENT && !p, "unknown file");
    o.file = "/etc/hostname-none/x";
    rc = dyn_pty_spawn(&p, &o);
    CHECK((rc == -ENOENT || rc == -ENOTDIR) && !p, "bad dir %d", rc);
    snprintf(tmpl, sizeof tmpl, "%s/ptyXXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : ".");
    fd = mkstemp(tmpl);
    CHECK(fd >= 0, "mkstemp");
    if (fd < 0)
        return;
    close(fd);
    snprintf(path, sizeof path, "%s", tmpl);
    f = fopen(path, "w");
    if (f) {
        fputs("#!/nonexistent/interp\n", f);
        fclose(f);
    }
    chmod(path, 0755);
    o.file = path;
    rc = dyn_pty_spawn(&p, &o);
    CHECK(rc == 0 && p, "spawn script %d", rc);
    if (p) {
        settle(p);
        CHECK(dyn_pty_exec_done(p) == -ENOENT, "bad interpreter %d", dyn_pty_exec_done(p));
        CHECK(wait_exit(p, &code, &sig, 5) == 1 && code == 127, "exit 127 got %d", code);
        dyn_pty_free(p);
    }
    chmod(path, 0644);
    rc = dyn_pty_spawn(&p, &o);
    CHECK(rc == -EACCES && !p, "not executable %d", rc);
    unlink(path);
    memset(&o, 0, sizeof o);
    o.file = "sh";
    o.argv = argv2;
    o.cwd = "/no/such/dir";
    rc = dyn_pty_spawn(&p, &o);
    CHECK(rc == 0 && p, "spawn bad cwd");
    if (p) {
        settle(p);
        CHECK(dyn_pty_exec_done(p) == -ENOENT, "bad cwd %d", dyn_pty_exec_done(p));
        CHECK(wait_exit(p, &code, &sig, 5) == 1 && code == 127, "bad cwd exit");
        dyn_pty_free(p);
    }
    p = NULL;
    memset(&o, 0, sizeof o);
    o.file = "sh";
    o.argv = argv2;
    rc = dyn_pty_spawn(&p, &o);
    CHECK(rc == 0 && p, "plain spawn with inherited env");
    if (p) {
        settle(p);
        CHECK(dyn_pty_exec_done(p) == 1, "exec ok %d", dyn_pty_exec_done(p));
        CHECK(wait_exit(p, &code, &sig, 5) == 1 && code == 0 && sig == 0, "exit 0");
        dyn_pty_free(p);
    }
}

static void t_cwd_relative(void)
{
    char dir[512], script[600], other[512];
    char* argv[] = { (char*)"x", NULL };
    char* envdot[] = { (char*)"PATH=.", NULL };
    dyn_pty_spawn_t o;
    dyn_pty_t* p = NULL;
    uint8_t out[256];
    int rc, code = 0, sig = 0, i, back;
    size_t n;
    FILE* f;
    snprintf(dir, sizeof dir, "%s/ptycwdXXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : ".");
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    snprintf(script, sizeof script, "%s/only-in-cwd.sh", dir);
    f = fopen(script, "w");
    CHECK(f != NULL, "script");
    if (!f)
        return;
    fputs("#!/bin/sh\necho IN-CWD\n", f);
    fclose(f);
    chmod(script, 0755);
    for (i = 0; i < 2; i++) {
        memset(&o, 0, sizeof o);
        o.file = i ? "only-in-cwd.sh" : "./only-in-cwd.sh";
        o.envp = i ? envdot : NULL;
        o.argv = argv;
        o.cwd = dir;
        p = NULL;
        rc = dyn_pty_spawn(&p, &o);
        CHECK(rc == 0 && p, "relative file %d found under cwd: %d", i, rc);
        if (!p)
            continue;
        settle(p);
        CHECK(dyn_pty_exec_done(p) == 1, "exec ok %d", dyn_pty_exec_done(p));
        n = read_all(p, out, sizeof out - 1, 5);
        out[n] = 0;
        CHECK(strstr((char*)out, "IN-CWD") != NULL, "output from the script under cwd");
        CHECK(wait_exit(p, &code, &sig, 5) == 1 && code == 0, "exit 0, got %d", code);
        dyn_pty_free(p);
    }
    snprintf(other, sizeof other, "%s/ptyownXXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : ".");
    back = open(".", O_RDONLY);
    CHECK(back >= 0 && mkdtemp(other) != NULL && chdir(other) == 0, "own cwd");
    f = fopen("only-in-parent.sh", "w");
    if (f) {
        fputs("#!/bin/sh\n", f);
        fclose(f);
        chmod("only-in-parent.sh", 0755);
        memset(&o, 0, sizeof o);
        o.file = "./only-in-parent.sh";
        o.argv = argv;
        o.cwd = dir[0] == '/' ? dir : "/";
        p = NULL;
        rc = dyn_pty_spawn(&p, &o);
        CHECK(rc == -ENOENT && !p, "a file outside cwd is ENOENT before the fork: %d", rc);
        dyn_pty_free(p);
        unlink("only-in-parent.sh");
    }
    CHECK(fchdir(back) == 0, "restore cwd");
    close(back);
    rmdir(other);
    snprintf(script, sizeof script, "%s/only-in-cwd.sh", dir);
    unlink(script);
    rmdir(dir);
}

static void t_limits(void)
{
    enum { N = 65536 };
    char** big = (char**)calloc((size_t)N + 2, sizeof *big);
    char* argv2[] = { (char*)"sh", (char*)"-c", (char*)"exit 0", NULL };
    dyn_pty_spawn_t o;
    dyn_pty_t* p = NULL;
    size_t i;
    int before = count_fds();
    char* longarg;
    memset(&o, 0, sizeof o);
    o.file = "/bin/sh";
    for (i = 0; i <= N; i++)
        big[i] = (char*)"a";
    big[N + 1] = NULL;
    o.argv = big;
    CHECK(dyn_pty_spawn(&p, &o) == -E2BIG && !p, "argc max+1");
    big[0] = (char*)"sh";
    big[1] = NULL;
    longarg = (char*)malloc(DYN_PTY_MAX_ARGBYTES + 1);
    if (!longarg) {
        free(big);
        return;
    }
    memset(longarg, 'x', DYN_PTY_MAX_ARGBYTES);
    longarg[DYN_PTY_MAX_ARGBYTES] = 0;
    big[1] = longarg;
    big[2] = NULL;
    o.argv = big;
    CHECK(dyn_pty_spawn(&p, &o) == -E2BIG, "one argument over the byte cap");
    longarg[DYN_PTY_MAX_ARGBYTES / 2] = 0;
    o.argv = argv2;
    big[0] = (char*)"A=1";
    for (i = 0; i <= DYN_PTY_MAX_ENVC; i++)
        big[i] = (char*)"A=1";
    big[DYN_PTY_MAX_ENVC + 1] = NULL;
    o.envp = big;
    CHECK(dyn_pty_spawn(&p, &o) == -E2BIG, "env count max+1");
    o.envp = NULL;
    o.rows = DYN_PTY_MAX_DIM + 1;
    CHECK(dyn_pty_spawn(&p, &o) == -EINVAL, "rows max+1");
    o.rows = 0;
    o.cols = DYN_PTY_MAX_DIM + 1;
    CHECK(dyn_pty_spawn(&p, &o) == -EINVAL, "cols max+1");
    o.cols = 0;
    o.rbuf_max = (size_t)DYN_PTY_MAX_BUF + 1;
    CHECK(dyn_pty_spawn(&p, &o) == -EINVAL, "rbuf max+1");
    o.rbuf_max = 0;
    o.argv = NULL;
    CHECK(dyn_pty_spawn(&p, &o) == -EINVAL, "no argv");
    free(longarg);
    free(big);
    CHECK(count_fds() == before, "fds before %d after %d", before, count_fds());
    CHECK(dyn_pty_live() == 0, "live %d", dyn_pty_live());
}

static void t_resize(void)
{
    dyn_pty_t* p = spawn_sh("sleep 0.4; stty size; exit 0", 0, 0, 0);
    uint32_t r, c, x, y;
    uint8_t out[512];
    size_t n;
    int code = 0, sig = 0;
    CHECK(p != NULL, "spawn");
    if (!p)
        return;
    CHECK(dyn_pty_size(p, &r, &c, &x, &y) == 0 && r == 24 && c == 80, "default size %u %u", r, c);
    CHECK(dyn_pty_resize(p, 0, 80, 0, 0) == -EINVAL, "rows 0");
    CHECK(dyn_pty_resize(p, 10, 0, 0, 0) == -EINVAL, "cols 0");
    CHECK(dyn_pty_resize(p, 10, 70000, 0, 0) == -EINVAL, "cols max+1");
    CHECK(dyn_pty_resize(p, 10, 10, 70000, 0) == -EINVAL, "xpix max+1");
    CHECK(dyn_pty_resize(p, 51, 132, 640, 480) == 0, "resize");
    CHECK(dyn_pty_size(p, &r, &c, &x, &y) == 0 && r == 51 && c == 132 && x == 640 && y == 480, "readback %u %u %u %u", r, c, x, y);
    CHECK(dyn_pty_resize(p, 65535, 65535, 65535, 65535) == 0, "max dims");
    CHECK(dyn_pty_resize(p, 51, 132, 0, 0) == 0, "back");
    n = read_all(p, out, sizeof out - 1, 5);
    out[n] = 0;
    CHECK(strstr((char*)out, "51 132") != NULL, "child saw %s", out);
    wait_exit(p, &code, &sig, 5);
    dyn_pty_free(p);
}

static void t_mode(void)
{
    char* argv[] = { (char*)"cat", NULL };
    dyn_pty_t* a = spawn_argv("cat", argv, 0);
    dyn_pty_t* b = spawn_argv("cat", argv, DYN_PTY_F_RAW);
    unsigned m = 0;
    CHECK(a && b, "spawn");
    if (!a || !b)
        return;
    CHECK(dyn_pty_mode(a, &m) == 0 && (m & 7u) == 7u && (m & DYN_PTY_MODE_OPOST), "cooked %u", m);
    CHECK(dyn_pty_mode(b, &m) == 0 && m == 0, "raw %u", m);
    dyn_pty_free(a);
    dyn_pty_free(b);
}

static void t_signals(void)
{
    int code = -1, sig = -1;
    dyn_pty_t* p = spawn_sh("exit 7", 0, 0, 0);
    CHECK(p && wait_exit(p, &code, &sig, 5) == 1 && code == 7 && sig == 0, "exit 7: %d %d", code, sig);
    CHECK(dyn_pty_reap(p, &code, &sig) == 1 && code == 7, "reap is idempotent");
    CHECK(dyn_pty_kill(p, SIGTERM) == -ESRCH, "kill after reap");
    dyn_pty_free(p);
    p = spawn_sh("kill -9 $$", 0, 0, 0);
    CHECK(p && wait_exit(p, &code, &sig, 5) == 1 && sig == 9 && code == -1, "sigkill self: %d %d", code, sig);
    dyn_pty_free(p);
    p = spawn_sh("exec sleep 30", 0, 0, 0);
    CHECK(p != NULL, "sleep");
    if (p) {
        usleep(100000);
        CHECK(dyn_pty_kill(p, SIGTERM) == 0, "kill");
        CHECK(wait_exit(p, &code, &sig, 5) == 1 && sig == SIGTERM, "sigterm: %d", sig);
        dyn_pty_free(p);
    }
    {
        char* argv[] = { (char*)"cat", NULL };
        uint8_t c3 = 3;
        p = spawn_argv("cat", argv, 0);
        CHECK(p != NULL, "cat");
        if (p) {
            usleep(100000);
            CHECK(dyn_pty_write(p, &c3, 1) == 0, "write ^C");
            CHECK(wait_exit(p, &code, &sig, 5) == 1 && sig == SIGINT, "^C -> SIGINT: %d", sig);
            dyn_pty_free(p);
        }
    }
}

static void t_signal_reset(void)
{
    static const struct {
        const char* cmd;
        int sig;
    } cases[] = { { "kill -PIPE $$; echo survived", SIGPIPE }, { "kill -USR2 $$; echo survived", SIGUSR2 }, { "kill -USR1 $$; echo survived", SIGUSR1 } };
    struct sigaction ign, old2, old1;
    sigset_t blk, oldm;
    size_t i;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGUSR2, &ign, &old2);
    sigaction(SIGUSR1, &ign, &old1);
    sigemptyset(&blk);
    sigaddset(&blk, SIGUSR1);
    sigaddset(&blk, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &blk, &oldm);
    for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        int code = -1, sig = -1;
        dyn_pty_t* p = spawn_sh(cases[i].cmd, 0, 0, 0);
        CHECK(p != NULL, "spawn");
        if (!p)
            continue;
        CHECK(wait_exit(p, &code, &sig, 5) == 1 && sig == cases[i].sig, "%s: inherited ignore/mask: sig %d code %d", cases[i].cmd, sig, code);
        dyn_pty_free(p);
    }
    pthread_sigmask(SIG_SETMASK, &oldm, NULL);
    sigaction(SIGUSR2, &old2, NULL);
    sigaction(SIGUSR1, &old1, NULL);
}

static void t_eof(void)
{
    uint8_t out[8192], big[20000];
    size_t n;
    int i, lost = 0, code, sig, e;
    dyn_pty_t* p = spawn_sh("printf abc; exit 0", DYN_PTY_F_RAW, 0, 0);
    CHECK(p != NULL, "spawn");
    if (!p)
        return;
    n = read_all(p, out, sizeof out, 5);
    CHECK(n == 3 && memcmp(out, "abc", 3) == 0, "data before eof: %zu", n);
    CHECK(dyn_pty_read(p, out, sizeof out) == 0, "eof is 0");
    CHECK(dyn_pty_eof(p) == 1, "eof flag");
    CHECK(dyn_pty_pump(p) == 1, "pump after eof");
    e = dyn_pty_write(p, "x", 1);
    CHECK(e == -EIO, "write after hangup %d", e);
    wait_exit(p, &code, &sig, 5);
    dyn_pty_free(p);
    for (i = 0; i < (int)fk_iters(60); i++) {
        p = spawn_sh("printf abc; exit 0", DYN_PTY_F_RAW, 0, 0);
        if (!p) {
            lost++;
            continue;
        }
        n = read_all(p, out, sizeof out, 5);
        if (n != 3)
            lost++;
        wait_exit(p, &code, &sig, 5);
        dyn_pty_free(p);
    }
    CHECK(lost == 0, "short-lived children lost output %d", lost);
}

static void t_backpressure(void)
{
    dyn_pty_t* p = spawn_sh("head -c 1048576 /dev/zero | tr '\\0' x; exit 0", DYN_PTY_F_RAW, 4096, 0);
    size_t total = 0, maxbuf = 0;
    uint8_t sink[1000];
    double end = now() + 20;
    int code, sig;
    CHECK(p != NULL, "spawn");
    if (!p)
        return;
    {
        int i;
        for (i = 0; i < 30; i++) {
            dyn_pty_pump(p);
            wait_io(p, 0, 10);
        }
        CHECK(dyn_pty_buffered(p) <= 4096, "buffered %zu over the cap", dyn_pty_buffered(p));
        CHECK(dyn_pty_buffered(p) > 0, "nothing buffered");
    }
    while (now() < end) {
        ptrdiff_t r;
        dyn_pty_pump(p);
        if (dyn_pty_buffered(p) > maxbuf)
            maxbuf = dyn_pty_buffered(p);
        r = dyn_pty_read(p, sink, sizeof sink);
        if (r > 0)
            total += (size_t)r;
        else if (r == 0)
            break;
        else
            wait_io(p, 0, 20);
    }
    CHECK(total == 1048576, "total %zu", total);
    CHECK(maxbuf <= 4096, "max buffered %zu", maxbuf);
    wait_exit(p, &code, &sig, 5);
    dyn_pty_free(p);
}

static void t_write_cap(void)
{
    dyn_pty_t* p = spawn_sh("exec sleep 30", DYN_PTY_F_RAW, 0, 1024);
    uint8_t big[4096];
    int e, i;
    memset(big, 'q', sizeof big);
    CHECK(p != NULL, "spawn");
    if (!p)
        return;
    CHECK(dyn_pty_write(p, big, 1025) == -ENOBUFS, "over cap");
    CHECK(dyn_pty_accepted(p) == 0 && dyn_pty_queued(p) == 0, "nothing sent on ENOBUFS");
    CHECK(dyn_pty_write(p, big, 0) == 0, "zero length");
    for (i = 0; i < 64; i++) {
        e = dyn_pty_write(p, big, 1024);
        if (e == -ENOBUFS)
            break;
        CHECK(e == 0, "write %d", e);
    }
    CHECK(e == -ENOBUFS, "never hit the cap");
    CHECK(dyn_pty_queued(p) <= 1024, "queued %zu", dyn_pty_queued(p));
    CHECK(dyn_pty_accepted(p) == dyn_pty_delivered(p) + dyn_pty_queued(p), "counters");
    dyn_pty_kill(p, SIGKILL);
    dyn_pty_free(p);
}

static void t_fd_hygiene(void)
{
    int before, extra[6], i, code, sig;
    uint8_t out[256];
    size_t n;
    dyn_pty_t* p;
    for (i = 0; i < 6; i++)
        extra[i] = open("/dev/null", O_RDONLY);
    CHECK(extra[0] >= 3 && extra[5] > extra[0], "extra fds");
    p = spawn_sh("for i in 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do [ -e /dev/fd/$i ] && echo leaked$i; done; echo done", DYN_PTY_F_RAW, 0, 0);
    CHECK(p != NULL, "spawn");
    if (p) {
        n = read_all(p, out, sizeof out - 1, 5);
        out[n] = 0;
        CHECK(strstr((char*)out, "done") != NULL, "script output: %s", out);
        CHECK(strstr((char*)out, "leaked") == NULL, "child inherited fds: %s", out);
        wait_exit(p, &code, &sig, 5);
        dyn_pty_free(p);
    }
    for (i = 0; i < 6; i++)
        close(extra[i]);
    before = count_fds();
    for (i = 0; i < (int)fk_iters(40); i++) {
        p = spawn_sh("exit 0", 0, 0, 0);
        if (!p)
            break;
        wait_exit(p, &code, &sig, 5);
        dyn_pty_free(p);
    }
    CHECK(i == (int)fk_iters(40), "cycles ran %d", i);
    CHECK(count_fds() == before, "fds before %d after %d", before, count_fds());
    CHECK(dyn_pty_live() == 0, "live handles %d", dyn_pty_live());
}

static int gone(pid_t pid, double secs)
{
    double end = now() + secs;
    while (now() < end) {
        dyn_pty_orphans();
        if (kill(pid, 0) < 0 && errno == ESRCH)
            return 1;
        usleep(2000);
    }
    return 0;
}

static void t_free_live(void)
{
    dyn_pty_t* p = spawn_sh("exec sleep 30", 0, 0, 0);
    pid_t pid;
    CHECK(p != NULL, "spawn");
    if (!p)
        return;
    pid = dyn_pty_pid(p);
    usleep(50000);
    dyn_pty_free(p);
    CHECK(gone(pid, 5), "child still alive after free");
    {
        pid_t kid;
        int pv[2];
        char c;
        p = spawn_sh("exec cat", DYN_PTY_F_RAW, 0, 0);
        CHECK(p != NULL && pipe(pv) == 0, "setup fork case");
        if (!p)
            return;
        pid = dyn_pty_pid(p);
        kid = fork();
        if (kid == 0) {
            dyn_pty_free(p);
            c = 'k';
            if (write(pv[1], &c, 1) < 0)
                _exit(2);
            _exit(0);
        }
        {
            int st;
            waitpid(kid, &st, 0);
            CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "fork child exit");
        }
        usleep(100000);
        CHECK(kill(pid, 0) == 0, "parent's child was killed by a forked free");
        {
            uint8_t b[4] = { 'o', 'k', '\n', 0 }, o[8];
            size_t n;
            CHECK(dyn_pty_write(p, b, 3) == 0, "write after fork free");
            n = read_all(p, o, 3, 5);
            CHECK(n == 3 && memcmp(o, "ok\n", 3) == 0, "still echoes: %zu", n);
        }
        close(pv[0]);
        close(pv[1]);
        dyn_pty_free(p);
        CHECK(gone(pid, 5), "child alive after the owner freed it");
    }
}

static void t_fuzz_entry(void)
{
    fk_rng_t rng = fk_stream("pty-fuzz-entry");
    unsigned long i, n = fk_iters(3000);
    uint8_t buf[600];
    for (i = 0; i < n; i++) {
        size_t len = 6 + fk_below(&rng, sizeof buf - 6);
        fk_bytes(&rng, buf, len);
        LLVMFuzzerTestOneInput(buf, len);
    }
    CHECK(1, "fuzz entry ran %lu inputs", n);
}


long pty_alloc_calls, pty_fail_at;

static int pty_alloc_fails(void)
{
    pty_alloc_calls++;
    return pty_fail_at && pty_alloc_calls == pty_fail_at;
}

void* pty_t_malloc(size_t n)
{
    return pty_alloc_fails() ? NULL : __builtin_malloc(n);
}

void* pty_t_realloc(void* p, size_t n)
{
    return pty_alloc_fails() ? NULL : __builtin_realloc(p, n);
}

void* pty_t_calloc(size_t a, size_t b)
{
    return pty_alloc_fails() ? NULL : __builtin_calloc(a, b);
}

static int oom_scenario(void)
{
    char* argv[] = { (char*)"sh", (char*)"-c", (char*)"printf hello; head -c 6000 /dev/zero | tr '\\0' y; sleep 5", NULL };
    char* envp[] = { (char*)"PATH=/usr/bin:/bin", NULL };
    dyn_pty_spawn_t o;
    dyn_pty_t* p = NULL;
    uint8_t out[8192], big[20000];
    ptrdiff_t r;
    int rc, errs = 0;
    size_t got = 0;
    double end;
    memset(&o, 0, sizeof o);
    o.file = "/bin/sh";
    o.argv = argv;
    o.envp = envp;
    o.rbuf_max = 16384;
    o.flags = DYN_PTY_F_RAW;
    o.wbuf_max = 65536;
    rc = dyn_pty_spawn(&p, &o);
    if (rc < 0) {
        CHECK(p == NULL, "failed spawn left a handle (rc %d)", rc);
        CHECK(rc == -ENOMEM, "spawn failed with %d, not ENOMEM", rc);
        return 1;
    }
    settle(p);
    end = now() + 3;
    while (got < 6005 && now() < end) {
        r = dyn_pty_read(p, out + got, sizeof out - got);
        if (r > 0)
            got += (size_t)r;
        else if (r == 0)
            break;
        else if (r == -EAGAIN)
            wait_io(p, 0, 20);
        else {
            CHECK(r == -ENOMEM, "read failed with %td, not ENOMEM", r);
            errs++;
            break;
        }
    }
    memset(big, 7, sizeof big);
    r = dyn_pty_write(p, big, sizeof big);
    CHECK(r == 0 || r == -ENOMEM || r == -EIO, "write returned %td", r);
    if (r < 0)
        errs++;
    dyn_pty_free(p);
    return errs;
}

static void t_alloc_failure(void)
{
    long k, hits = 0;
    int fds0 = count_fds();
    for (k = 1; k < 200; k++) {
        long calls;
        pty_alloc_calls = 0;
        pty_fail_at = k;
        hits += oom_scenario() ? 1 : 0;
        calls = pty_alloc_calls;
        pty_fail_at = 0;
        if (calls < k)
            break;
    }
    {
        double end = now() + 5;
        while ((dyn_pty_orphans() || dyn_pty_live()) && now() < end)
            usleep(2000);
    }
    CHECK(k >= 3 && k < 200, "allocation sweep ended at %ld", k);
    CHECK(hits >= 2, "only %ld injected failures surfaced as an error", hits);
    CHECK(dyn_pty_live() == 0 && dyn_pty_orphans() == 0, "live %d orphans %d after the sweep", dyn_pty_live(), dyn_pty_orphans());
    CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD, "a child is left after the allocation sweep");
    CHECK(count_fds() == fds0, "fds %d -> %d after the allocation sweep", fds0, count_fds());
}

static void t_reap_later(void)
{
    pid_t a = fork(), b;
    int st;
    double end;
    if (a == 0) {
        pause();
        _exit(0);
    }
    kill(a, SIGKILL);
    pty_alloc_calls = 0;
    pty_fail_at = 1;
    dyn_pty_reap_later(a);
    pty_fail_at = 0;
    CHECK(pty_alloc_calls >= 1, "the orphan list never allocated, the failure was not injected");
    CHECK(waitpid(a, &st, WNOHANG) == -1 && errno == ECHILD, "an orphan whose list allocation failed was left a zombie");
    b = fork();
    if (b == 0) {
        pause();
        _exit(0);
    }
    kill(b, SIGKILL);
    dyn_pty_reap_later(b);
    end = now() + 5;
    while (dyn_pty_orphans() && now() < end)
        usleep(2000);
    CHECK(dyn_pty_orphans() == 0, "orphan list still holds %d", dyn_pty_orphans());
    CHECK(waitpid(b, &st, WNOHANG) == -1 && errno == ECHILD, "a queued orphan was not reaped");
}

int main(void)
{
    double t0 = now();
    signal(SIGPIPE, SIG_IGN);
    fk_init("test_pty_core");
    { double c0 = now(); t_reap_later(); printf("  %-16s %.2fs\n", "t_reap_later", now() - c0); }
    { double c0 = now(); t_roundtrip(); printf("  %-16s %.2fs\n", "t_roundtrip", now() - c0); }
    { double c0 = now(); t_exec_failures(); printf("  %-16s %.2fs\n", "t_exec_failures", now() - c0); }
    { double c0 = now(); t_cwd_relative(); printf("  %-16s %.2fs\n", "t_cwd_relative", now() - c0); }
    { double c0 = now(); t_limits(); printf("  %-16s %.2fs\n", "t_limits", now() - c0); }
    { double c0 = now(); t_resize(); printf("  %-16s %.2fs\n", "t_resize", now() - c0); }
    { double c0 = now(); t_mode(); printf("  %-16s %.2fs\n", "t_mode", now() - c0); }
    { double c0 = now(); t_signals(); printf("  %-16s %.2fs\n", "t_signals", now() - c0); }
    { double c0 = now(); t_signal_reset(); printf("  %-16s %.2fs\n", "t_signal_reset", now() - c0); }
    { double c0 = now(); t_eof(); printf("  %-16s %.2fs\n", "t_eof", now() - c0); }
    { double c0 = now(); t_backpressure(); printf("  %-16s %.2fs\n", "t_backpressure", now() - c0); }
    { double c0 = now(); t_write_cap(); printf("  %-16s %.2fs\n", "t_write_cap", now() - c0); }
    { double c0 = now(); t_fd_hygiene(); printf("  %-16s %.2fs\n", "t_fd_hygiene", now() - c0); }
    { double c0 = now(); t_free_live(); printf("  %-16s %.2fs\n", "t_free_live", now() - c0); }
    { double c0 = now(); t_alloc_failure(); printf("  %-16s %.2fs\n", "t_alloc_failure", now() - c0); }
    { double c0 = now(); t_fuzz_entry(); printf("  %-16s %.2fs\n", "t_fuzz_entry", now() - c0); }
    printf("test_pty_core: %d checks, %d failed, %.1fs\n", checks, fails, now() - t0);
    return fk_done("test_pty_core") || fails != 0;
}
