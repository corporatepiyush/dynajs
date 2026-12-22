/* One-shot interrupt sweep for ctests (header-only; link the engine with its native modules, compile with the
   native_takes: uncatchable_taken grew past the top-level report, so a native took the interrupt even if the call boundary re-raised it.
   engine's own CFLAGS: it reads ctx->interrupt_counter from engine-internal.h).
   isweep_case(name, body, max_n) runs `ISWEEP_PRE body` as a module in a fresh runtime once per N = 1, 2, ...:
   ISWEEP_CTX_INIT(ctx), when defined before the include, adds test globals to every context the harness makes.
   Engine backstop: at each native-call boundary a native that returns normally while an uncatchable exception is pending
   becomes JS_EXCEPTION; a native that takes the exception and calls JS again is not stopped, so native_takes still fails it.
   isw_expect_bad = 1 inverts one case: it passes only when some point is swallowed (the oracle self-test).
   the handler forces a poll check on every js_poll_interrupts (interrupt_counter = 1) and fires exactly once, on
   the Nth call, with no deadline behind it. The sweep stops at the first N the script finishes without reaching
   (or at max_n). A control run without the interrupt goes first: it must finish cleanly with no leak() call, no
   unhandled rejection and every ok() mark the body spells (each standalone `ok` token is one expected call), so a
   case that breaks early cannot pass by reaching few points. For every N that fired, the run must end with the
   interrupt still uncatchable (JS_Eval/await, the event loop or a job reports it) and no JS may run afterwards: no
   later poll and no call to leak() (catch handlers, rejection handlers and timers in the case call leak()). A
   native that takes, rejects with or drops the uncatchable exception lets JS run on, so the sweep reaches every
   such site the script's path crosses.
   An unhandled rejection after the interrupt (the interrupt turned into a rejection) also fails, and the CLI's
   exit-on-unhandled-rejection tracker is replaced so the sweep keeps going. ISWEEP_ONLY=<substring> limits the
   cases. Each N (and each OOM point and OOM control run) runs in a fresh child made by posix_spawn of the test's own
   executable (`--isweep-child KIND N .obj/isweep-src`; never fork: a fork child of a threaded process inherits libSystem
   atfork state that LeakSanitizer reports, and runs no exec'd image). The case source goes through .obj/isweep-src,
   the verdict through a report pipe on fd 3, the child's stderr into .obj/isweep-child.err. A point is a crash on a
   signal, a short report, any sanitizer report in that stderr (LeakSanitizer keeps a nonzero status, so the status
   alone cannot show a leak), a complete run that exits nonzero, or an incomplete run (engine exit) whose status is not 1.
   A parent's alarm() bounds one case, not the sweep: every finished case renews it (shards sharing a loaded host take longer).
   Children get alarm(120) (interrupt) / alarm(30) (OOM). Every main sets up process state the children need, then
   calls isweep_enter(argc, argv) and returns its result unless it is ISWEEP_PARENT; isweep_selftest() checks the
   verdict rules (exit status, planted leak on san). Tests with an OOM sweep #define ISWEEP_OOM_ONCE before the include
   (the CLI exits on a throwing timer, and a crash must not end the sweep);
   In an OOM run any leak() but a caught "InternalError: out of memory" fails the point (and the control run), also when
   the child then exits early; isweep_oom_selftest() checks that rule.
   ISWEEP_VERBOSE=1 prints every failing N with the frames that ran JS after the interrupt. Debugging one point:
   ISWEEP_N=<n> starts at n, ISWEEP_NOFORK=1 runs in-process, ISWEEP_ABORT_FIRE=1 / ISWEEP_ABORT_AFTER=1 abort() at
   the firing poll / the first poll after it (run under lldb for both stacks). ISWEEP_SHARD=k/K runs only the cases (interrupt and OOM
   sweeps share one index, isweep_shard_skip)
   whose index i has i % K == k, so K processes split one sweep across cores (run.sh isweep_sharded).
   Allocator pools are off in every sweep process (isweep_enter sets DYNAJS_MALLOC_POOLS=0): with them on the release
   engine hands out almost every block without asking a refusing allocator.
   isweep_enter() moves each parent process into a private $TMPDIR/isweep.XXXXXX (with .obj/), so the fixture files the
   cases write (.obj/isweep-a.txt, .obj/isweep-mod/) never collide between shards or a concurrent rel/san run. TMPDIR is
   its t/ subdirectory, emptied before every child, so a child cut short leaves nothing. The whole work dir is removed
   on return, exit() and SIGALRM/INT/TERM/HUP.
   DYNA_LOG=<file> (the one log) gets one timestamped line per case (isweep_timeline; same format as tests/lib/kit.js).
   Case ledger (set by tests/ctest/sweep-shards.sh, never by hand runs): CTEST_CASE_KEY=<base key> and
   CTEST_CASE_LEDGER=<absolute file>. Every finished case appends "sc1 STATE target mode base kind name casehash limit
   expect info crc" (tabs; one O_APPEND write per row, so shards share the file); RUN is written before the case, PASS,
   FAIL or PART after it. A case is skipped only when the latest row with a good crc and every identity field equal says
   PASS (CTEST_FRESH=1 reruns); a DROP line voids every earlier row. An OOM sweep calls isweep_case_cached() after isweep_shard_skip() and isweep_case_done()
   on every verdict; a case that returns without one is not passed. With the ledger on, the OOM control run is a fresh
   child as well, so a case's LeakSanitizer verdict never waits for the parent's exit. ISWEEP_N, OOM_N, ISWEEP_NOFORK
   and a case stopped at max_n are partial: never PASS. isweep_report() prints the shard's counts for the script. */
#ifndef DYN_ISWEEP_H
#define DYN_ISWEEP_H
#include "dynajs.h"
#include "../../src/core/dyn-sat.h"
#include "../../src/core/dyn-fmt.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include "engine-internal.h"

#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <limits.h>
#include <ftw.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char** environ;

#define ISWC_MAGIC "sc1"

static struct {
    int ready, counting, fd, open, partial;
    long total, selected, fresh, cached, parted;
    char* path;
    char* rows;
    size_t rows_len;
    char* id;
} iswc;

static void isweep_cache_init(void);

#ifdef ISWEEP_OOM_ONCE
static int ISWEEP_OOM_ONCE(const char* src, long n, long* used);
#endif

#if defined(__SANITIZE_ADDRESS__)
#define ISWEEP_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define ISWEEP_ASAN 1
#endif
#endif

#define ISWEEP_PRE                                                                     \
    "const leak = (e) => { __isweep_leak(String(e)); };\n"                             \
    "const ok = () => { __isweep_ok(); };\n"                                           \
    "const tick = () => new Promise((r) => setTimeout(r, 0));\n"

struct isw_state {
    long n, calls, after, leaks, rejections, pre_leaks, pre_rejections, oks;
    int fired, done, final_unc;
    long native_takes;
    JSContext* ctx;
    char leak_what[160];
    char where[200];
};
static struct isw_state isw;
static int isw_fails, isw_checks, isw_runs, isw_expect_bad;

static void isweep_where(JSContext* ctx)
{
    JSStackFrame* sf = ctx->rt->current_stack_frame;
    size_t off = 0;
    int k;
    for (k = 0; sf && k < 5 && off < sizeof(isw.where) - 40; k++, sf = sf->prev_frame) {
        char buf[64];
        const char* nm = "<native>";
        if (JS_VALUE_GET_TAG(sf->cur_func) == JS_TAG_OBJECT) {
            JSObject* p = JS_VALUE_GET_OBJ(sf->cur_func);
            if (js_class_has_bytecode(p->class_id))
                nm = JS_AtomGetStr(ctx, buf, sizeof(buf), p->u.func.function_bytecode->func_name);
        }
        off = dyn_snp_adv(off, sizeof(isw.where), snprintf(isw.where + off, sizeof(isw.where) - off, "%s%s", k ? " < " : "", nm[0] ? nm : "<anon>"));
    }
}

static void isweep_tracker(JSContext* ctx, JSValueConst promise, JSValueConst reason, JS_BOOL is_handled, void* opaque)
{
    (void)ctx;
    (void)promise;
    (void)reason;
    (void)opaque;
    long d = is_handled ? -1 : 1;
    if (isw.done)
        return;
    if (isw.fired)
        isw.rejections += d;
    else
        isw.pre_rejections += d;
}

static int isweep_handler(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    if (isw.ctx)
        isw.ctx->interrupt_counter = 1;
    if (isw.done)
        return 0;
    isw.calls++;
    if (isw.fired) {
        isw.after++;
        if (isw.after == 1 && isw.ctx)
            isweep_where(isw.ctx);
        if (isw.after == 1 && getenv("ISWEEP_ABORT_AFTER"))
            abort();
        return 0;
    }
    if (isw.calls == isw.n) {
        if (getenv("ISWEEP_ABORT_FIRE"))
            abort();
        isw.fired = 1;
        return 1;
    }
    return 0;
}

static JSValue isweep_leak(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (!isw.fired && !isw.done && argc > 0) {
        const char* s = JS_ToCString(ctx, argv[0]);
        int refused;
        if (!s)
            return isw.pre_leaks++, JS_EXCEPTION;
        refused = !strcmp(s, "InternalError: out of memory");
        JS_FreeCString(ctx, s);
        if (refused)
            return JS_UNDEFINED;
    }
    if (!isw.fired && !isw.done)
        isw.pre_leaks++;
    if (!isw.fired && !isw.done && !isw.leak_what[0] && argc > 0) {
        const char* s = JS_ToCString(ctx, argv[0]);
        if (!s)
            return JS_EXCEPTION;
        snprintf(isw.leak_what, sizeof(isw.leak_what), "%s", s);
        JS_FreeCString(ctx, s);
    }
    if (isw.fired && !isw.done) {
        isw.leaks++;
        if (!isw.leak_what[0] && argc > 0) {
            const char* s = JS_ToCString(ctx, argv[0]);
            if (s) {
                snprintf(isw.leak_what, sizeof(isw.leak_what), "%s", s);
                JS_FreeCString(ctx, s);
            } else if (!JS_HasUncatchableException(ctx)) {
                JS_FreeValue(ctx, JS_GetException(ctx));
            } else {
                return JS_EXCEPTION;
            }
        }
    }
    return JS_UNDEFINED;
}

static JSValue isweep_ok(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    if (!isw.done)
        isw.oks++;
    return JS_UNDEFINED;
}

#ifdef ISWEEP_CTX_INIT
static void ISWEEP_CTX_INIT(JSContext* ctx);
#endif

static JSContext* isweep_new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    if (!ctx)
        return NULL;
    js_nat_init_all(ctx);
#ifdef ISWEEP_CTX_INIT
    ISWEEP_CTX_INIT(ctx);
#endif
    return ctx;
}

static int isweep_once(const char* src, long n)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue v, g;
    int rc;
    memset(&isw, 0, sizeof(isw));
    isw.n = n;
    js_std_set_worker_new_context_func(isweep_new_ctx);
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__isweep_leak", JS_NewCFunction(ctx, isweep_leak, "__isweep_leak", 1));
    JS_SetPropertyStr(ctx, g, "__isweep_ok", JS_NewCFunction(ctx, isweep_ok, "__isweep_ok", 0));
    JS_FreeValue(ctx, g);
    JS_SetHostPromiseRejectionTracker(rt, isweep_tracker, NULL);
    isw.ctx = ctx;
    ctx->interrupt_counter = 1;
    JS_SetInterruptHandler(rt, isweep_handler, NULL);
    v = JS_Eval(ctx, src, strlen(src), "<isweep>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    isw.native_takes = (long)ctx->rt->uncatchable_taken;
    rc = JS_IsException(v) ? -1 : 0;
    if (rc) {
        JSValue e;
        isw.final_unc = JS_HasUncatchableException(ctx);
        e = JS_GetException(ctx);
        if (!isw.fired && getenv("ISWEEP_VERBOSE")) {
            const char* s = JS_ToCString(ctx, e);
            fprintf(stderr, "isweep: control run threw: %s\n", s ? s : "?");
            if (s)
                JS_FreeCString(ctx, s);
            else
                JS_FreeValue(ctx, JS_GetException(ctx));
        }
        JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, v);
    if (!rc) {
        uint32_t t0 = ctx->rt->uncatchable_taken;
        rc = js_std_loop(ctx);
        isw.native_takes += (long)(ctx->rt->uncatchable_taken - t0) - (rc && ctx->rt->uncatchable_taken != t0);
        if (rc)
            isw.final_unc = ctx->rt->current_exception_is_uncatchable;
    }
    isw.done = 1;
    JS_SetInterruptHandler(rt, NULL, NULL);
    isw.ctx = NULL;
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return rc;
}

typedef struct {
    struct isw_state st;
    int complete;
    int rc;
    long used;
} isw_report_t;

#define ISWEEP_PARENT (-1000)
#define ISWEEP_SRC ".obj/isweep-src"
#define ISWEEP_ERR ".obj/isweep-child.err"

static int isweep_report_fd = -1;
static int isweep_reported;
static char isw_exe[PATH_MAX];

static void isweep_send(int complete, int rc, long used)
{
    isw_report_t r;
    size_t off = 0;
    if (isweep_report_fd < 0 || isweep_reported)
        return;
    isweep_reported = 1;
    memset(&r, 0, sizeof(r));
    r.st = isw;
    r.st.ctx = NULL;
    r.complete = complete;
    r.rc = rc;
    r.used = used;
    while (off < sizeof(r)) {
        ssize_t w = write(isweep_report_fd, (const char*)&r + off, sizeof(r) - off);
        if (w <= 0)
            break;
        off += (size_t)w;
    }
}

static void isweep_child_exit(void)
{
    if (!isw.done && isw.ctx)
        isw.final_unc = isw.ctx->rt->current_exception_is_uncatchable;
    isweep_send(0, 1, 0);
}

static __attribute__((noinline)) void isweep_plant_leak(void)
{
    int i;
    for (i = 0; i < 8; i++) {
        char* volatile p = (char*)malloc(64 + (size_t)i);
        if (p)
            p[0] = 1;
        p = NULL;
    }
}

static char* isweep_read_file(const char* path)
{
    FILE* f = fopen(path, "rb");
    char* buf = NULL;
    long len;
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (len = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0 && (buf = (char*)malloc((size_t)len + 1)) != NULL) {
        if (fread(buf, 1, (size_t)len, f) != (size_t)len) {
            free(buf);
            buf = NULL;
        } else {
            buf[len] = 0;
        }
    }
    fclose(f);
    return buf;
}

static int isweep_write_src(const char* src)
{
    FILE* f = fopen(ISWEEP_SRC, "wb");
    size_t len = strlen(src);
    if (!f)
        return -1;
    if (fwrite(src, 1, len, f) != len) {
        fclose(f);
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}

#ifdef ISWEEP_OOM_ONCE
static int isweep_oom_once(const char* src, long n, long* used)
{
    int rc = ISWEEP_OOM_ONCE(src, n, used);
    if (!isw.pre_leaks)
        return rc;
    printf("  oom N=%ld leak: %s\n", n, isw.leak_what);
    return 3;
}
#endif

static int isweep_child_main(const char* kind, long n, const char* path)
{
    char* src = NULL;
    int rc = 0;
    long used = 0;
    isweep_report_fd = 3;
    atexit(isweep_child_exit);
    if (kind[0] == 'x') {
        isweep_send(1, 0, 0);
        return atoi(kind + 1);
    }
    if (kind[0] == 'l' || kind[0] == 'L') {
        isweep_plant_leak();
        if (kind[0] == 'L')
            exit(1);
        isweep_send(1, 0, 0);
        return 0;
    }
    src = isweep_read_file(path);
    if (!src)
        return 2;
    if (kind[0] == 'i') {
        alarm(120);
        rc = isweep_once(src, n);
    } else {
#ifdef ISWEEP_OOM_ONCE
        alarm(kind[0] == 'c' ? 120 : 30);
        rc = ISWEEP_OOM_ONCE(src, n, kind[0] == 'c' ? &used : NULL);
#else
        free(src);
        return 2;
#endif
    }
    free(src);
    isweep_send(1, rc, used);
    return 0;
}

static int isweep_err_bad(int show)
{
    static const char* const marks[] = { "ERROR: AddressSanitizer", "ERROR: LeakSanitizer", "ERROR: ThreadSanitizer",
        "runtime error:", "SUMMARY: AddressSanitizer", "SUMMARY: UndefinedBehaviorSanitizer" };
    char* e = isweep_read_file(ISWEEP_ERR);
    size_t i;
    int bad = 0;
    if (!e)
        return 0;
    for (i = 0; i < sizeof(marks) / sizeof(marks[0]) && !bad; i++)
        bad = strstr(e, marks[i]) != NULL;
    if (show >= 0 && (bad || show) && e[0]) {
        fflush(stdout);
        fputs(e, stderr);
        fflush(stderr);
    }
    free(e);
    return bad;
}

static char isw_workdir[1024];
static char isw_tmpdir[1040];
static pid_t isw_owner;
static volatile sig_atomic_t isw_child;

static int isweep_rm_all(const char* p, const struct stat* st, int type, struct FTW* f)
{
    (void)st;
    (void)type;
    (void)f;
    return remove(p);
}

static int isweep_rm_below(const char* p, const struct stat* st, int type, struct FTW* f)
{
    return f->level > 0 ? isweep_rm_all(p, st, type, f) : 0;
}

static void isweep_empty_tmp(void)
{
    if (isw_tmpdir[0] && nftw(isw_tmpdir, isweep_rm_below, 16, FTW_DEPTH | FTW_PHYS) != 0)
        printf("  note: isweep: cannot empty %s: %s\n", isw_tmpdir, strerror(errno));
}

static void isweep_remove_workdir(void)
{
    if (!isw_workdir[0] || getpid() != isw_owner)
        return;
    if (chdir("/") != 0 || nftw(isw_workdir, isweep_rm_all, 16, FTW_DEPTH | FTW_PHYS) != 0)
        printf("  note: isweep: work dir %s left behind: %s\n", isw_workdir, strerror(errno));
    isw_workdir[0] = 0;
    isw_tmpdir[0] = 0;
}

static void isweep_on_signal(int sig)
{
    static char rm[] = "/bin/rm", rf[] = "-rf";
    if (isw_workdir[0] && getpid() == isw_owner) {
        char* argv[4] = { rm, rf, isw_workdir, NULL };
        pid_t pid;
        if (isw_child > 0) {
            kill((pid_t)isw_child, SIGKILL);
            waitpid((pid_t)isw_child, NULL, 0);
        }
        if (posix_spawn(&pid, rm, NULL, NULL, argv, environ) == 0)
            waitpid(pid, NULL, 0);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static int isweep_spawn(const char* kind, long n, isw_report_t* rep)
{
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    sigset_t all, none;
    short fl = POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK;
    char nbuf[32], kbuf[16], flag[] = "--isweep-child", spath[] = ISWEEP_SRC;
    char* argv[6];
    int fds[2], st = 0, quiet = kind[0] == 'o' || kind[0] == 'c', bad;
    pid_t pid = -1;
    size_t got = 0;
    memset(rep, 0, sizeof(*rep));
    isweep_empty_tmp();
    if (pipe(fds) < 0)
        return -1;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    if (fds[1] == 3) {
        int w = fcntl(fds[1], F_DUPFD_CLOEXEC, 10);
        close(fds[1]);
        fds[1] = w;
        if (w < 0) {
            close(fds[0]);
            return -1;
        }
    }
    snprintf(nbuf, sizeof(nbuf), "%ld", n);
    snprintf(kbuf, sizeof(kbuf), "%s", kind);
    argv[0] = isw_exe;
    argv[1] = flag;
    argv[2] = kbuf;
    argv[3] = nbuf;
    argv[4] = spath;
    argv[5] = NULL;
    sigfillset(&all);
    sigemptyset(&none);
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
#ifdef __APPLE__
    fl |= POSIX_SPAWN_CLOEXEC_DEFAULT;
    posix_spawn_file_actions_addinherit_np(&fa, 0);
    if (!quiet)
        posix_spawn_file_actions_addinherit_np(&fa, 1);
#endif
    posix_spawnattr_setflags(&at, fl);
    posix_spawnattr_setsigdefault(&at, &all);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawn_file_actions_adddup2(&fa, fds[1], 3);
    posix_spawn_file_actions_addopen(&fa, 2, ISWEEP_ERR, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (quiet)
        posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    fflush(stdout);
    fflush(stderr);
    if (posix_spawn(&pid, isw_exe, &fa, &at, argv, environ) != 0)
        pid = -1;
    isw_child = pid > 0 ? pid : 0;
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(fds[1]);
    while (pid > 0 && got < sizeof(*rep)) {
        ssize_t r = read(fds[0], (char*)rep + got, sizeof(*rep) - got);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        got += (size_t)r;
    }
    close(fds[0]);
    if (pid < 0) {
        printf("  FAIL: isweep: posix_spawn %s: %s\n", isw_exe, strerror(errno));
        return -1;
    }
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR)
            return -1;
    }
    isw_child = 0;
    bad = isweep_err_bad(getenv("ISWEEP_VERBOSE") != NULL);
    if (kind[0] == 'c' && !WIFEXITED(st))
        printf("  note: isweep: OOM control child killed by signal %d\n", WTERMSIG(st));
    if (bad || got != sizeof(*rep) || !WIFEXITED(st))
        return -1;
    if (rep->complete ? WEXITSTATUS(st) != 0 : WEXITSTATUS(st) != 1)
        return -1;
    return 0;
}

static int isweep_point(const char* src, long n, int* crashed)
{
    isw_report_t rep;
    *crashed = 0;
    if (getenv("ISWEEP_NOFORK"))
        return isweep_once(src, n);
    if (isweep_spawn("i", n, &rep) != 0) {
        isw = rep.st;
        *crashed = 1;
        return -1;
    }
    isw = rep.st;
    return rep.complete && rep.rc == 0 ? 0 : -1;
}

#ifdef ISWEEP_OOM_ONCE
static int isw_leak_shown, isw_leak_quiet;

static int isweep_oom_run(const char* src, long n, long* used)
{
    isw_report_t rep;
    int control = used != NULL;
    isweep_cache_init();
    if (getenv("ISWEEP_NOFORK") || (control && !iswc.path))
        return isweep_oom_once(src, n, used);
    if (control)
        isw_leak_shown = 0;
    int failed = isweep_spawn(control ? "c" : "o", n, &rep) != 0;
    if (control && (failed || !rep.complete || rep.rc) && !isweep_err_bad(-1))
        isweep_err_bad(1);
    if (failed)
        return 3;
    if (control)
        *used = rep.used;
    if (rep.st.pre_leaks) {
        if (!isw_leak_quiet && !isw_leak_shown++)
            printf("  oom N=%ld leak: %s\n", n, rep.st.leak_what);
        return 3;
    }
    return rep.complete ? rep.rc : 1;
}

static __attribute__((unused)) int isweep_oom_selftest(void)
{
    static const struct {
        const char* body;
        int want;
        const char* what;
    } t[] = {
        { "ok();\n", 0, "an OOM run without leak() passes" },
        { "leak('InternalError: out of memory'); ok();\n", 0, "a caught out-of-memory error passes" },
        { "leak('wrong success'); ok();\n", 3, "any other leak() fails the run" },
        { "leak('wrong success'); throw 1;\n", 3, "a leak() before a failing run fails it" },
    };
    char src[1024];
    size_t i;
    int fails = 0;
    isw_leak_quiet = 1;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        int rc;
        snprintf(src, sizeof(src), "%s%s", ISWEEP_PRE, t[i].body);
        if (!getenv("ISWEEP_NOFORK") && isweep_write_src(src) != 0)
            rc = -1;
        else
            rc = isweep_oom_run(src, 0, NULL);
        if (rc != t[i].want) {
            printf("  FAIL: isweep oom selftest: %s (rc=%d)\n", t[i].what, rc);
            fails++;
        } else {
            printf("  ok: isweep oom selftest: %s\n", t[i].what);
        }
    }
    isw_leak_quiet = 0;
    return fails;
}
#endif

static long isweep_count_ok(const char* body)
{
    long k = 0;
    const char* p = body;
    while ((p = strstr(p, "ok")) != NULL) {
        int pre = p > body && (isalnum((unsigned char)p[-1]) || p[-1] == '_' || p[-1] == '$' || p[-1] == '\'' || p[-1] == '"' || p[-1] == '.');
        int post = isalnum((unsigned char)p[2]) || p[2] == '_' || p[2] == '$' || p[2] == ':' || p[2] == '\'' || p[2] == '"';
        if (!pre && !post)
            k++;
        p += 2;
    }
    return k;
}

static int isweep_enter_workdir(void)
{
    static const int sigs[] = { SIGHUP, SIGINT, SIGTERM, SIGALRM };
    const char* t = getenv("TMPDIR");
    size_t i;
    snprintf(isw_workdir, sizeof(isw_workdir), "%s/isweep.XXXXXX", t && *t ? t : "/tmp");
    if (!mkdtemp(isw_workdir)) {
        printf("FAIL: isweep: cannot make a private work dir %s\n", isw_workdir);
        isw_workdir[0] = 0;
        return -1;
    }
    isw_owner = getpid();
    atexit(isweep_remove_workdir);
    for (i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
        if (signal(sigs[i], isweep_on_signal) == SIG_IGN)
            signal(sigs[i], SIG_IGN);
    if (chdir(isw_workdir) != 0 || !getcwd(isw_workdir, sizeof(isw_workdir)) || mkdir(".obj", 0755) != 0 || mkdir("t", 0700) != 0) {
        printf("FAIL: isweep: cannot enter a private work dir %s\n", isw_workdir);
        return -1;
    }
    snprintf(isw_tmpdir, sizeof(isw_tmpdir), "%s/t", isw_workdir);
    return setenv("TMPDIR", isw_tmpdir, 1);
}

static void isweep_leave_workdir(void)
{
    isweep_remove_workdir();
}

static int isweep_resolve_exe(void)
{
    char raw[PATH_MAX];
#ifdef __APPLE__
    uint32_t sz = sizeof(raw);
    if (_NSGetExecutablePath(raw, &sz) != 0)
        return -1;
#else
    ssize_t k = readlink("/proc/self/exe", raw, sizeof(raw) - 1);
    if (k <= 0)
        return -1;
    raw[k] = 0;
#endif
    return realpath(raw, isw_exe) ? 0 : -1;
}

static int isweep_enter(int argc, char** argv)
{
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    if (argc >= 5 && strcmp(argv[1], "--isweep-child") == 0)
        return isweep_child_main(argv[2], atol(argv[3]), argv[4]);
    if (isweep_resolve_exe() != 0) {
        printf("FAIL: isweep: cannot resolve the test executable path\n");
        return 1;
    }
    return isweep_enter_workdir() != 0 ? 1 : ISWEEP_PARENT;
}

static void isweep_watchdog_renew(unsigned* budget)
{
    unsigned left = alarm(0);
    if (!left)
        return;
    if (left > *budget)
        *budget = left;
    alarm(*budget);
}

static __attribute__((unused)) int isweep_selftest(void)
{
    static const struct {
        const char* kind;
        int want_bad;
        int san_only;
        const char* what;
    } t[] = {
        { "x0", 0, 0, "a complete child that exits 0 is accepted" },
        { "x7", 1, 0, "a complete child that exits 7 is a crash" },
        { "l", 1, 1, "a complete child that leaks is a crash (LeakSanitizer report)" },
        { "L", 1, 1, "a child that leaks on an exit(1) path is a crash (LeakSanitizer keeps status 1)" },
    };
    size_t i;
    int fails = 0;
    if (getenv("ISWEEP_NOFORK"))
        return 0;
    for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
        isw_report_t rep;
        int bad;
#ifndef ISWEEP_ASAN
        if (t[i].san_only)
            continue;
#endif
        bad = isweep_spawn(t[i].kind, 0, &rep) != 0;
        if (bad != t[i].want_bad) {
            printf("  FAIL: isweep selftest: %s (got %s)\n", t[i].what, bad ? "crash" : "accepted");
            fails++;
        } else {
            printf("  ok: isweep selftest: %s\n", t[i].what);
        }
    }
    unlink(ISWEEP_ERR);
    {
        unsigned saved = alarm(500), budget = 0, left;
        isweep_watchdog_renew(&budget);
        alarm(3);
        isweep_watchdog_renew(&budget);
        left = alarm(saved);
        if (left < 499) {
            printf("  FAIL: isweep selftest: a finished case renews the parent watchdog (%u s left)\n", left);
            fails++;
        } else {
            printf("  ok: isweep selftest: a finished case renews the parent watchdog\n");
        }
    }
    return fails;
}

#ifdef __APPLE__
#define ISWEEP_PROG getprogname()
#else
#define ISWEEP_PROG program_invocation_short_name
#endif

static double isweep_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void isweep_log(const char* ev, const char* suite, const char* name, const char* res, double ms)
{
    const char* path = getenv("DYNA_LOG");
    struct timespec ts;
    struct tm tm;
    char hms[32];
    FILE* f;
    if (!path || !*path || !(f = fopen(path, "a")))
        return;
    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm);
    strftime(hms, sizeof(hms), "%Y-%m-%d %H:%M:%S", &tm);
    fprintf(f, "%s.%03ld\tcase\t%s\t%s :: %s\t%s\t%.3fs\n", hms, ts.tv_nsec / 1000000, ev, suite, name, res, ms / 1000);
    fclose(f);
}

static void isweep_timeline(const char* suite, const char* name, const char* res, double ms)
{
    static unsigned budget;
    isweep_watchdog_renew(&budget);
    isweep_log("END", suite, name, res, ms);
}

static unsigned long long isweep_fnv(unsigned long long h, const void* p, size_t n)
{
    const unsigned char* b = (const unsigned char*)p;
    size_t i;
    for (i = 0; i < n; i++)
        h = (h ^ b[i]) * 1099511628211ULL;
    return h;
}

#define ISWC_SEED 14695981039346656037ULL

static int isweep_cache_keep(const char* line, size_t len, const char* base)
{
    const char* tab = len > 4 ? (const char*)memchr(line + 4, '\t', len - 4) : NULL;
    size_t bn = strlen(base), i;
    if (len == 9 && memcmp(line, ISWC_MAGIC "\tDROP\n", 9) == 0)
        return 1;
    if (!tab || !(tab = (const char*)memchr(tab + 1, '\t', len - (size_t)(tab + 1 - line))) || !(tab = (const char*)memchr(tab + 1, '\t', len - (size_t)(tab + 1 - line))))
        return 0;
    if (len - (size_t)(tab + 1 - line) <= bn || tab[1 + bn] != '\t')
        return 0;
    for (i = 0; i < bn; i++)
        if (tab[1 + i] != ((unsigned char)base[i] < 0x20 ? '?' : base[i]))
            return 0;
    return 1;
}

static void isweep_cache_load(const char* base)
{
    struct stat st;
    char *line = NULL, *grown;
    size_t cap = 0, have = 0;
    ssize_t len;
    FILE* f;
    if (stat(iswc.path, &st) != 0 || !S_ISREG(st.st_mode) || !(f = fopen(iswc.path, "rbe")))
        return;
    while ((len = getline(&line, &cap, f)) > 0) {
        if (!isweep_cache_keep(line, (size_t)len, base))
            continue;
        if (iswc.rows_len + (size_t)len > have) {
            have = dyn_sat_mul(iswc.rows_len + (size_t)len, 2);
            if (!(grown = (char*)realloc(iswc.rows, have))) {
                iswc.rows_len = 0;
                break;
            }
            iswc.rows = grown;
        }
        memcpy(iswc.rows + iswc.rows_len, line, (size_t)len);
        iswc.rows_len += (size_t)len;
    }
    if (ferror(f))
        iswc.rows_len = 0;
    free(line);
    fclose(f);
}

static void isweep_cache_init(void)
{
    const char *key, *path, *fresh;
    struct stat st;
    if (iswc.ready)
        return;
    iswc.ready = 1;
    iswc.fd = -1;
    key = getenv("CTEST_CASE_KEY");
    path = getenv("CTEST_CASE_LEDGER");
    fresh = getenv("CTEST_FRESH");
    if (!key || !*key)
        return;
    iswc.counting = 1;
    if (getenv("ISWEEP_NOFORK") || !path || path[0] != '/')
        return;
    iswc.fd = open(path, O_WRONLY | O_APPEND | O_CREAT | O_NONBLOCK | O_CLOEXEC, 0644);
    if (iswc.fd < 0 || fstat(iswc.fd, &st) != 0 || !S_ISREG(st.st_mode) || !(iswc.path = strdup(path))) {
        printf("  note: sweep-cases: cannot use the ledger %s: nothing is cached\n", path);
        if (iswc.fd >= 0)
            close(iswc.fd);
        iswc.fd = -1;
        return;
    }
    if (!fresh || !*fresh)
        isweep_cache_load(key);
}

static char* isweep_cache_field(char* out, const char* s)
{
    for (; *s; s++)
        *out++ = (unsigned char)*s < 0x20 ? '?' : *s;
    *out++ = '\t';
    return out;
}

static char* isweep_cache_identity(const char* kind, const char* name, const char* body, long limit)
{
    const char* base = getenv("CTEST_CASE_KEY");
    const char* target = ISWEEP_PROG;
#ifdef ISWEEP_ASAN
    const char* mode = "san";
#else
    const char* mode = "rel";
#endif
    unsigned long long h = isweep_fnv(ISWC_SEED, name, strlen(name) + 1);
    size_t cap = strlen(target) + strlen(mode) + strlen(base) + strlen(kind) + strlen(name) + 96;
    char* id = (char*)malloc(cap);
    char* p = id;
    if (!id)
        return NULL;
    h = isweep_fnv(h, ISWEEP_PRE, strlen(ISWEEP_PRE));
    h = isweep_fnv(h, body, strlen(body) + 1);
    p = isweep_cache_field(p, target);
    p = isweep_cache_field(p, mode);
    p = isweep_cache_field(p, base);
    p = isweep_cache_field(p, kind);
    p = isweep_cache_field(p, name);
    snprintf(p, cap - (size_t)(p - id), "%016llx\t%ld\t%d\t", h, limit, isw_expect_bad);
    return id;
}

static const char* isweep_cache_find(const char* id, int* info_len)
{
    const char *p = iswc.rows, *end, *info = NULL;
    size_t idn = strlen(id), head = strlen(ISWC_MAGIC) + 1;
    *info_len = 0;
    if (!p)
        return NULL;
    end = p + iswc.rows_len;
    while (p < end) {
        const char* nl = (const char*)memchr(p, '\n', (size_t)(end - p));
        const char *tab, *state;
        char crc[17];
        size_t len;
        if (!nl)
            break;
        len = (size_t)(nl - p);
        state = p + head;
        if (len == head + 4 && memcmp(p, ISWC_MAGIC "\tDROP", len) == 0)
            info = NULL;
        else if (len > head + 17 && memcmp(p, ISWC_MAGIC "\t", head) == 0 && nl[-17] == '\t' && (tab = (const char*)memchr(state, '\t', len - head)) != NULL && (size_t)(nl - tab - 1) >= idn + 17 && memcmp(tab + 1, id, idn) == 0) {
            snprintf(crc, sizeof(crc), "%016llx", isweep_fnv(ISWC_SEED, p, len - 16));
            if (memcmp(crc, nl - 16, 16) == 0) {
                info = NULL;
                if (tab - state == 4 && memcmp(state, "PASS", 4) == 0) {
                    info = tab + 1 + idn;
                    *info_len = (int)(nl - 17 - info);
                }
            }
        }
        p = nl + 1;
    }
    return info;
}

static void isweep_cache_row(const char* state, const char* info)
{
    size_t cap, len;
    char *row, *p;
    if (iswc.fd < 0 || !iswc.id)
        return;
    cap = strlen(state) + strlen(iswc.id) + strlen(info) + 48;
    row = (char*)malloc(cap);
    if (row) {
        p = row + snprintf(row, cap, "\n" ISWC_MAGIC "\t%s\t%s", state, iswc.id);
        p = isweep_cache_field(p, info);
        len = (size_t)(p - row);
        len = dyn_snp_adv(len, cap, snprintf(p, cap - len, "%016llx\n", isweep_fnv(ISWC_SEED, row + 1, len - 1)));
        if (write(iswc.fd, row, len) == (ssize_t)len) {
            free(row);
            return;
        }
        free(row);
    }
    printf("  note: sweep-cases: cannot write the ledger %s: dropping it\n", iswc.path);
    unlink(iswc.path);
    close(iswc.fd);
    iswc.fd = -1;
}

static int isweep_case_cached(const char* kind, const char* name, const char* body, long limit)
{
    const char* info;
    int n = 0, oom = kind[0] == 'o';
    isweep_cache_init();
    iswc.open = 0;
    if (!iswc.counting)
        return 0;
    free(iswc.id);
    iswc.id = isweep_cache_identity(kind, name, body, limit);
    iswc.open = 1;
    iswc.partial = getenv("ISWEEP_NOFORK") != NULL || getenv(oom ? "OOM_N" : "ISWEEP_N") != NULL;
    info = iswc.id && !iswc.partial ? isweep_cache_find(iswc.id, &n) : NULL;
    if (info) {
        printf("  ok: [%s%s] %.*s (cached)\n", oom ? "oom " : "", name, n, info);
        isweep_log("CACHE", ISWEEP_PROG, name, oom ? "oom ok" : "ok", 0);
        fflush(stdout);
        iswc.cached++;
        iswc.open = 0;
        return 1;
    }
    if (oom && getenv("OOM_N"))
        iswc.parted++, iswc.open = 0;
    isweep_cache_row("RUN", "");
    return 0;
}

static __attribute__((format(printf, 2, 3))) void isweep_case_done(int pass, const char* fmt, ...)
{
    char info[512];
    va_list ap;
    if (!iswc.open)
        return;
    iswc.open = 0;
    va_start(ap, fmt);
    vsnprintf(info, sizeof(info), fmt, ap);
    va_end(ap);
    if (!pass) {
        isweep_cache_row("FAIL", info);
        return;
    }
    if (iswc.partial) {
        iswc.parted++;
        isweep_cache_row("PART", info);
        return;
    }
    iswc.fresh++;
    isweep_cache_row("PASS", info);
}

static int isweep_shard_skip(void)
{
    const char* sh = getenv("ISWEEP_SHARD");
    long k = 0, kn = 1, i = iswc.total++;
    if (sh && sscanf(sh, "%ld/%ld", &k, &kn) == 2 && kn > 1 && i % kn != k)
        return 1;
    iswc.selected++;
    return 0;
}

static void isweep_case(const char* name, const char* body, long max_n)
{
    const char* only = getenv("ISWEEP_ONLY");
    int verbose = getenv("ISWEEP_VERBOSE") != NULL;
    size_t len = strlen(ISWEEP_PRE) + strlen(body) + 1;
    char* src;
    long n, bad = 0, reached = 0;
    char first[256] = "";
    double c0;
    int fails0 = isw_fails;
    if (only && !strstr(name, only))
        return;
    if (isweep_shard_skip())
        return;
    if (isweep_case_cached("i", name, body, max_n))
        return;
    c0 = isweep_now_ms();
    src = malloc(len);
    if (!src) {
        printf("  FAIL: [%s] out of memory\n", name);
        isw_fails++;
        return;
    }
    snprintf(src, len, "%s%s", ISWEEP_PRE, body);
    if (!getenv("ISWEEP_NOFORK") && isweep_write_src(src) != 0) {
        printf("  FAIL: [%s] cannot write %s\n", name, ISWEEP_SRC);
        isw_fails++;
        free(src);
        return;
    }
    {
        int crashed;
        long want = isweep_count_ok(body);
        int rc = isweep_point(src, 0, &crashed);
        isw_runs++;
        if (crashed || rc != 0 || isw.pre_leaks || isw.pre_rejections || want == 0 || isw.oks != want) {
            printf("  FAIL: [%s] control run without an interrupt: %s%s%ld of %ld ok() marks; %ld leak() calls %s; %ld unhandled rejections\n", name,
                crashed ? "crashed; " : "", rc != 0 ? "run failed; " : "", isw.oks, want, isw.pre_leaks, isw.leak_what, isw.pre_rejections);
            isw_fails++;
            isw_checks++;
            free(src);
            isweep_timeline(ISWEEP_PROG, name, "fail", isweep_now_ms() - c0);
            fflush(stdout);
            return;
        }
    }
    for (n = getenv("ISWEEP_N") ? atol(getenv("ISWEEP_N")) : 1; n <= max_n; n++) {
        if (getenv("ISWEEP_TRACE"))
            fprintf(stderr, "isweep: %s N=%ld\n", name, n);
        int crashed;
        int rc = isweep_point(src, n, &crashed);
        isw_runs++;
        if (!isw.fired && !crashed)
            break;
        reached = n;
        if (crashed || rc == 0 || !isw.final_unc || isw.after || isw.leaks || isw.rejections || isw.native_takes) {
            char what[256];
            dyn_fmt_clip(what, sizeof(what), "N=%ld: %s%s%s%s%s%s%s%s%s%s", n, crashed ? "crashed; " : "", rc == 0 ? "run ended normally; " : "", rc != 0 && !crashed && !isw.final_unc ? "ended with a catchable error; " : "",
                isw.native_takes ? "a native took the interrupt; " : "",
                isw.rejections ? "became an unhandled rejection; " : "", isw.after ? "JS ran after the interrupt in " : "", isw.after ? isw.where : "",
                isw.after ? "; " : "", isw.leaks ? "leak: " : "", isw.leak_what);
            if (!bad)
                snprintf(first, sizeof(first), "%s", what);
            if (verbose)
                printf("    %s\n", what);
            bad++;
        }
    }
    free(src);
    isw_checks++;
    if (n > max_n) {
        iswc.partial = 1;
        printf("  note: [%s] stopped at max_n=%ld before the script finished\n", name, max_n);
    }
    if (bad && !isw_expect_bad) {
        isw_fails++;
        printf("  FAIL: [%s] %ld of %ld interrupt points swallowed (first %s)\n", name, bad, reached, first);
    } else if (!bad && isw_expect_bad) {
        isw_fails++;
        printf("  FAIL: [%s] expected a swallowed interrupt; none of %ld interrupt points showed one\n", name, reached);
    } else if (bad) {
        printf("  ok: [%s] swallow seen as expected at %ld of %ld interrupt points (first %s)\n", name, bad, reached, first);
    } else {
        printf("  ok: [%s] %ld interrupt points\n", name, reached);
    }
    isweep_timeline(ISWEEP_PROG, name, (bad != 0) != (isw_expect_bad != 0) ? "fail" : "ok", isweep_now_ms() - c0);
    if (isw_expect_bad)
        isweep_case_done(isw_fails == fails0, "swallow seen as expected at %ld of %ld interrupt points (first %s)", bad, reached, first);
    else
        isweep_case_done(isw_fails == fails0, "%ld interrupt points", reached);
    fflush(stdout);
}

static int isweep_report(const char* suite)
{
    printf("%s: %d cases, %d runs, %d failed\n", suite, isw_checks, isw_runs, isw_fails);
    isweep_cache_init();
    if (iswc.counting) {
        const char* sh = getenv("ISWEEP_SHARD");
        printf("sweep-cases: shard %s total=%ld selected=%ld fresh=%ld cached=%ld partial=%ld\n", sh && *sh ? sh : "0/1",
            iswc.total, iswc.selected, iswc.fresh, iswc.cached, iswc.parted);
    }
    free(iswc.rows);
    free(iswc.id);
    free(iswc.path);
    if (iswc.fd >= 0)
        close(iswc.fd);
    memset(&iswc, 0, sizeof(iswc));
    fflush(stdout);
    return isw_fails ? 1 : 0;
}
#endif
