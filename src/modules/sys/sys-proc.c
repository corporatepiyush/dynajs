#include "sys-internal.h"
#include "../../core/dyn-errstr.h"
#include "core/dyn-stdio.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SYS)

#define DYN_EXEC_KILL_DRAIN_MS 200
#define DYN_EXEC_IRQ_SLICE_MS 20

typedef struct {
    uint8_t* p;
    size_t n, cap;
    int oom;
} dyn_pbuf_t;

#define DYN_EXEC_FD_SCAN_MAX 1048576L
#define DYN_EXEC_FD_LIST_MAX 4096

static int dyn_sys_bytes(JSContext* ctx, JSValueConst v, const uint8_t** pp,
    size_t* pn)
{
    JSValue buf;
    uint8_t* base;
    size_t off, len, bpe, ab;

    buf = JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW ? JS_GetArrayBufferView(ctx, v, &off, &len, &bpe) : JS_EXCEPTION;
    if (JS_IsException(buf)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        base = JS_GetArrayBuffer(ctx, &ab, v);
        if (!base)
            return -1;
        *pp = base;
        *pn = ab;
        return 0;
    }
    if (bpe != 1) {
        JS_FreeValue(ctx, buf);
        JS_ThrowTypeError(ctx, "expected a string or a byte view");
        return -1;
    }
    base = JS_GetArrayBuffer(ctx, &ab, buf);
    JS_FreeValue(ctx, buf);
    if (!base || off > ab || len > ab - off) {
        if (base)
            JS_ThrowRangeError(ctx, "typed array out of bounds");
        return -1;
    }
    *pp = base + off;
    *pn = len;
    return 0;
}

const char* dyn_signal_name(int sig)
{
    switch (sig) {
    case SIGHUP:
        return "SIGHUP";
    case SIGINT:
        return "SIGINT";
    case SIGQUIT:
        return "SIGQUIT";
    case SIGILL:
        return "SIGILL";
    case SIGABRT:
        return "SIGABRT";
    case SIGFPE:
        return "SIGFPE";
    case SIGKILL:
        return "SIGKILL";
    case SIGSEGV:
        return "SIGSEGV";
    case SIGPIPE:
        return "SIGPIPE";
    case SIGALRM:
        return "SIGALRM";
    case SIGTERM:
        return "SIGTERM";
    case SIGBUS:
        return "SIGBUS";
    case SIGXCPU:
        return "SIGXCPU";
    case SIGXFSZ:
        return "SIGXFSZ";
    case SIGTRAP:
        return "SIGTRAP";
    case SIGUSR1:
        return "SIGUSR1";
    case SIGUSR2:
        return "SIGUSR2";
    case SIGVTALRM:
        return "SIGVTALRM";
    case SIGPROF:
        return "SIGPROF";
    case SIGSYS:
        return "SIGSYS";
    default:
        return "SIGNAL";
    }
}

static int dyn_is_exec(const char* p);

static int dyn_is_exec_from(const char* cwd, const char* p)
{
    char full[PATH_MAX];
    int n;
    if (!cwd || p[0] == '/')
        return dyn_is_exec(p);
    n = snprintf(full, sizeof full, "%s/%s", cwd, p);
    return n >= 0 && (size_t)n < sizeof full && dyn_is_exec(full);
}

int dyn_path_lookup(const char* name, const char* path, const char* cwd,
    char* buf, size_t bufsz, int skip_empty)
{
    size_t nl;
    if (strchr(name, '/')) {
        nl = strlen(name);
        if (nl >= bufsz || !dyn_is_exec_from(cwd, name))
            return -1;
        memcpy(buf, name, nl + 1);
        return 0;
    }
    if (!path)
        path = "/usr/bin:/bin";
    nl = strlen(name);
    while (*path) {
        const char* sep = path;
        size_t dlen;
        const char* dir;
        while (*sep && *sep != ':')
            sep++;
        dlen = (size_t)(sep - path);
        if (!*sep)
            sep = NULL;
        if (!dlen) {
            if (skip_empty) {
                if (!sep)
                    break;
                path = sep + 1;
                continue;
            }
            dir = ".";
            dlen = 1;
        } else {
            dir = path;
        }
        if (dlen + 1 + nl + 1 <= bufsz) {
            memcpy(buf, dir, dlen);
            buf[dlen] = '/';
            memcpy(buf + dlen + 1, name, nl + 1);
            if (dyn_is_exec_from(cwd, buf))
                return 0;
        }
        if (!sep)
            break;
        path = sep + 1;
    }
    return -1;
}

static void dyn_pbuf_free(dyn_pbuf_t* b)
{
    free(b->p);
    b->p = NULL;
    b->n = b->cap = 0;
}

static int dyn_pbuf_add(dyn_pbuf_t* b, const uint8_t* p, size_t n, size_t cap)
{
    if (b->n + n > cap)
        return -1;
    if (b->n + n > b->cap
        && !dyn_sb_reserve((void**)&b->p, &b->cap, b->n + n, 4096)) {
        b->oom = 1;
        return -1;
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
    return 0;
}

void dyn_kill_group(pid_t pid, int sig)
{
    kill(-pid, sig);
    kill(pid, sig);
}

int64_t dyn_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int dyn_strv_at(JSContext* ctx, JSValueConst arr, uint32_t i, char** slot)
{
    JSValue e = JS_GetPropertyUint32(ctx, arr, i);
    const char* s;

    if (JS_IsException(e))
        return -1;
    if (!JS_IsString(e)) {
        JS_FreeValue(ctx, e);
        JS_ThrowTypeError(ctx, "every argument must be a string");
        return -1;
    }
    s = dyn_sys_cstr(ctx, e, "Exec: args");
    JS_FreeValue(ctx, e);
    if (!s)
        return -1;
    *slot = strdup(s);
    JS_FreeCString(ctx, s);
    if (!*slot) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static char** dyn_strv(JSContext* ctx, JSValueConst arr, const char* first)
{
    uint32_t n = 0, i, k = 0;
    char** v;
    JSValue lv;

    if (JS_IsArray(ctx, arr) == 1) {
        lv = JS_GetPropertyStr(ctx, arr, "length");
        if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv) < 0) {
            JS_FreeValue(ctx, lv);
            return NULL;
        }
        JS_FreeValue(ctx, lv);
        if (n > 65535) {
            JS_ThrowRangeError(ctx, "too many arguments");
            return NULL;
        }
    }
    v = (char**)calloc((size_t)n + 2, sizeof *v);
    if (!v) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    if (first) {
        v[k] = strdup(first);
        if (!v[k])
            goto oom;
        k++;
    }
    for (i = 0; i < n; i++) {
        if (dyn_strv_at(ctx, arr, i, &v[k]) < 0)
            goto fail;
        k++;
    }
    return v;
oom:
    JS_ThrowOutOfMemory(ctx);
fail:
    for (i = 0; i < k; i++)
        free(v[i]);
    free(v);
    return NULL;
}

static int dyn_envv_at(JSContext* ctx, JSValueConst obj, JSAtom atom, char** slot)
{
    JSValue val = JS_GetProperty(ctx, obj, atom);
    const char *nm, *vs;
    size_t nm_len;
    size_t sz;

    nm = JS_AtomToCStringLen(ctx, &nm_len, atom);
    if (!nm) {
        JS_FreeValue(ctx, val);
        return -1;
    }
    if (strlen(nm) != nm_len) {
        JS_ThrowTypeError(ctx, "Exec: env name contains a NUL byte");
        JS_FreeCString(ctx, nm);
        JS_FreeValue(ctx, val);
        return -1;
    }
    vs = JS_IsException(val) ? NULL : dyn_sys_cstr(ctx, val, "Exec: env value");
    JS_FreeValue(ctx, val);
    if (!vs) {
        JS_FreeCString(ctx, nm);
        return -1;
    }
    sz = strlen(nm) + strlen(vs) + 2;
    *slot = (char*)malloc(sz);
    if (*slot)
        snprintf(*slot, sz, "%s=%s", nm, vs);
    JS_FreeCString(ctx, nm);
    JS_FreeCString(ctx, vs);
    if (!*slot) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static char** dyn_envv(JSContext* ctx, JSValueConst obj)
{
    JSPropertyEnum* tab = NULL;
    uint32_t len = 0, i, k = 0;
    char** v;

    if (JS_GetOwnPropertyNames(ctx, &tab, &len, obj,
            JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)
        < 0)
        return NULL;
    v = (char**)calloc((size_t)len + 1, sizeof *v);
    if (!v) {
        JS_FreePropertyEnum(ctx, tab, len);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    for (i = 0; i < len; i++) {
        if (dyn_envv_at(ctx, obj, tab[i].atom, &v[k]) < 0)
            goto fail;
        k++;
    }
    JS_FreePropertyEnum(ctx, tab, len);
    return v;
fail:
    JS_FreePropertyEnum(ctx, tab, len);
    for (i = 0; i < k; i++)
        free(v[i]);
    free(v);
    return NULL;
}

void dyn_strv_free(char** v)
{
    size_t i;
    if (!v)
        return;
    for (i = 0; v[i]; i++)
        free(v[i]);
    free(v);
}

static int dyn_env_has_key(char* const* v, size_t n, const char* kv)
{
    size_t klen = strcspn(kv, "="), i;
    for (i = 0; i < n; i++)
        if (strncmp(v[i], kv, klen) == 0 && v[i][klen] == '=')
            return 1;
    return 0;
}

int dyn_env_extend_opt(JSContext* ctx, JSValueConst o, const char* who, char*** envp)
{
    JSValue v = JS_GetPropertyStr(ctx, o, "extendEnv");
    char **given = *envp, **out, **env = dyn_environ;
    size_t ng = 0, ne = 0, i, k = 0;
    int b;

    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: extendEnv must be a boolean", who);
        return -1;
    }
    b = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    if (!b || !given)
        return 0;
    while (given[ng])
        ng++;
    while (env && env[ne])
        ne++;
    out = (char**)calloc(ne + ng + 1, sizeof *out);
    if (!out) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < ne; i++) {
        if (!strchr(env[i], '=') || dyn_env_has_key(given, ng, env[i]))
            continue;
        out[k] = strdup(env[i]);
        if (!out[k]) {
            dyn_strv_free(out);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        k++;
    }
    for (i = 0; i < ng; i++)
        out[k++] = given[i];
    free(given);
    *envp = out;
    return 0;
}

static int dyn_exec_child_dup(int fd, int target)
{
    int fl;
    if (fd != target)
        return dup2(fd, target);
    fl = fcntl(fd, F_GETFD);
    if (fl < 0)
        return -1;
    return fcntl(fd, F_SETFD, fl & ~FD_CLOEXEC);
}

long dyn_exec_fd_limit(void)
{
    long mf = sysconf(_SC_OPEN_MAX);
    if (mf < 3 || mf > DYN_EXEC_FD_SCAN_MAX)
        mf = DYN_EXEC_FD_SCAN_MAX;
    return mf;
}

static void dyn_exec_close_inherited(long maxfd)
{
    (void)maxfd;
    dyn_close_fds_from(3);
}

int dyn_exec_opt_stdio(JSContext* ctx, JSValueConst o, const char* key,
    int allow_pipe, const char* who, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, key);
    double d;

    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (JS_IsString(v)) {
        size_t sl;
        const char* s = JS_ToCStringLen(ctx, &sl, v);
        int r = DYN_REDIR_UNSET;
        JS_FreeValue(ctx, v);
        if (!s)
            return -1;
        if (strlen(s) == sl) {
            if (allow_pipe && strcmp(s, "pipe") == 0)
                r = DYN_REDIR_PIPE;
            else if (strcmp(s, "inherit") == 0)
                r = DYN_REDIR_INHERIT;
            else if (strcmp(s, "ignore") == 0)
                r = DYN_REDIR_IGNORE;
        }
        JS_FreeCString(ctx, s);
        if (r == DYN_REDIR_UNSET) {
            JS_ThrowTypeError(ctx, "%s: %s must be %s\"inherit\", \"ignore\" or an open fd number", who, key,
                allow_pipe ? "\"pipe\", " : "");
            return -1;
        }
        *out = r;
        return 0;
    }
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: %s must be %s\"inherit\", \"ignore\" or an open fd number", who, key,
            allow_pipe ? "\"pipe\", " : "");
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!(d >= 0 && d <= INT_MAX && d == floor(d))) {
        JS_ThrowRangeError(ctx, "%s: %s fd must be an integer in 0..%d", who, key, INT_MAX);
        return -1;
    }
    if (fcntl((int)d, F_GETFD) < 0) {
        JS_ThrowRangeError(ctx, "%s: %s fd %d is not open", who, key, (int)d);
        return -1;
    }
    *out = (int)d;
    return 0;
}

static int dyn_exec_child_stdio(const dyn_exec_t* e)
{
    int src[3], i;
    for (i = 0; i < 3; i++) {
        int p = i == 0 ? e->in[0] : i == 1 ? e->out[1] : e->err[1];
        int r = e->redir[i];
        src[i] = -1;
        if (p >= 0)
            src[i] = p;
        else if (r >= 0)
            src[i] = r;
        else if (r == DYN_REDIR_IGNORE) {
            src[i] = open("/dev/null", (i ? O_WRONLY : O_RDONLY) | O_CLOEXEC);
            if (src[i] < 0)
                return -1;
        }
        if (src[i] >= 0 && src[i] < 3 && src[i] != i) {
            int t = fcntl(src[i], F_DUPFD, 3);
            if (t < 0)
                return -1;
            src[i] = t;
        }
    }
    for (i = 0; i < 3; i++)
        if (src[i] >= 0 && dyn_exec_child_dup(src[i], i) < 0)
            return -1;
    return 0;
}

void dyn_exec_child(const dyn_exec_t* e)
{

    {
        static const struct sigaction sa_def = { .sa_handler = SIG_DFL };
        sigaction(SIGPIPE, &sa_def, NULL);
    }
    setsid();
    pthread_sigmask(SIG_SETMASK, &e->sigmask, NULL);
    if (dyn_exec_child_stdio(e) < 0)
        _exit(127);
    dyn_exec_close_inherited(e->maxfd);
    if (e->cwd && chdir(e->cwd) < 0)
        _exit(127);
    if ((e->uid != (uid_t)-1 || e->gid != (gid_t)-1) && geteuid() == 0 && setgroups(0, NULL) != 0)
        _exit(127);
    if (e->gid != (gid_t)-1 && setgid(e->gid) != 0)
        _exit(127);
    if (e->uid != (uid_t)-1 && setuid(e->uid) != 0)
        _exit(127);
    execve(e->path, e->argv, e->envp ? e->envp : dyn_environ);
    _exit(127);
}

static int dyn_pump_fds(dyn_exec_t* e, struct pollfd* pf, int* o_i, int* e_i,
    int* w_i)
{
    int nf = 0;

    *o_i = *e_i = *w_i = -1;
    if (e->out[0] >= 0) {
        pf[nf].fd = e->out[0];
        pf[nf].events = POLLIN;
        *o_i = nf++;
    }
    if (e->err[0] >= 0) {
        pf[nf].fd = e->err[0];
        pf[nf].events = POLLIN;
        *e_i = nf++;
    }
    if (e->in[1] >= 0) {
        pf[nf].fd = e->in[1];
        pf[nf].events = POLLOUT;
        *w_i = nf++;
    }
    return nf;
}

static int dyn_pump_expire(pid_t pid, int64_t now, int64_t deadline,
    int* killed, int64_t* kill_at, int* timed_out)
{
    if (deadline && !*killed && now >= deadline) {
        dyn_kill_group(pid, SIGTERM);
        *killed = 1;
        *timed_out = 1;
        *kill_at = now + DYN_EXEC_GRACE_MS;
        return 1;
    }
    if (*killed && *kill_at && now >= *kill_at) {
        dyn_kill_group(pid, SIGKILL);
        *kill_at = 0;
        return 1;
    }
    return 0;
}

static void dyn_pump_write(dyn_exec_t* e, short revents, size_t* sent)
{
    size_t left;
    ssize_t r;

    if (revents & (POLLERR | POLLHUP)) {
        close(e->in[1]);
        e->in[1] = -1;
        return;
    }
    if (!(revents & POLLOUT))
        return;
    left = e->inlen - *sent;
    if (left > DYN_EXEC_CHUNK)
        left = DYN_EXEC_CHUNK;
    r = left ? write(e->in[1], e->input + *sent, left) : 0;
    if (r > 0)
        *sent += (size_t)r;
    if (r < 0 && errno == EINTR)
        return;
    if (r <= 0 || *sent >= e->inlen) {
        close(e->in[1]);
        e->in[1] = -1;
    }
}

static int dyn_pump_read(JSContext* ctx, dyn_exec_t* e, int fd, int is_out,
    dyn_pbuf_t* b, pid_t pid)
{
    uint8_t buf[DYN_EXEC_CHUNK] DYN_IO_SCRATCH;
    ssize_t r = read(fd, buf, sizeof buf);

    if (r < 0) {
        if (errno == EINTR || errno == EAGAIN)
            return 0;
        r = 0;
    }
    if (r == 0) {
        close(fd);
        if (is_out)
            e->out[0] = -1;
        else
            e->err[0] = -1;
        return 0;
    }
    if (dyn_pbuf_add(b, buf, (size_t)r, e->maxbuf) < 0) {
        dyn_kill_group(pid, SIGKILL);
        if (b->oom)
            JS_ThrowOutOfMemory(ctx);
        else
            JS_ThrowRangeError(ctx,
                "Exec: child %s exceeds maxBuffer (%zu bytes); pass a larger { maxBuffer } or stream it with Spawn",
                is_out ? "stdout" : "stderr", e->maxbuf);
        return -1;
    }
    return 0;
}

typedef struct {
    int64_t deadline, kill_at;
    int killed;
} dyn_exec_clk_t;

static int dyn_exec_wait_ms(const dyn_exec_clk_t* c, int64_t now)
{
    int64_t w = DYN_EXEC_IRQ_SLICE_MS;
    if (c->deadline && !c->killed && c->deadline - now < w)
        w = c->deadline - now;
    if (c->kill_at && c->kill_at - now < w)
        w = c->kill_at - now;
    return w < 0 ? 0 : (int)w;
}

static int dyn_exec_irq(JSContext* ctx, pid_t pid)
{
    if (!JS_CheckInterrupt(ctx))
        return 0;
    dyn_kill_group(pid, SIGKILL);
    return -1;
}

static int dyn_exec_pump(JSContext* ctx, dyn_exec_t* e, pid_t pid,
    dyn_pbuf_t* out, dyn_pbuf_t* err, int* timed_out, dyn_exec_clk_t* c)
{
    struct pollfd pf[3];
    size_t sent = 0;
    int64_t drain_at = 0;

    while (e->out[0] >= 0 || e->err[0] >= 0 || e->in[1] >= 0) {
        int nf, i, wait_ms, o_i, e_i, w_i;
        int64_t now = dyn_now_ms();

        nf = dyn_pump_fds(e, pf, &o_i, &e_i, &w_i);
        wait_ms = dyn_exec_wait_ms(c, now);
        if (c->killed && !c->kill_at) {
            if (!drain_at)
                drain_at = now + DYN_EXEC_KILL_DRAIN_MS;
            if (now >= drain_at) {
                if (e->out[0] >= 0) {
                    close(e->out[0]);
                    e->out[0] = -1;
                }
                if (e->err[0] >= 0) {
                    close(e->err[0]);
                    e->err[0] = -1;
                }
                if (e->in[1] >= 0) {
                    close(e->in[1]);
                    e->in[1] = -1;
                }
                break;
            }
            if (drain_at - now < wait_ms)
                wait_ms = (int)(drain_at - now);
        }
        if (poll(pf, (nfds_t)nf, wait_ms) < 0) {
            if (errno == EINTR)
                continue;
            JS_ThrowInternalError(ctx, "Exec: poll failed (%s)", dyn_errstr(errno));
            dyn_kill_group(pid, SIGKILL);
            return -1;
        }
        if (dyn_exec_irq(ctx, pid) < 0)
            return -1;
        if (dyn_pump_expire(pid, dyn_now_ms(), c->deadline, &c->killed,
                &c->kill_at, timed_out))
            continue;
        for (i = 0; i < nf; i++) {
            if (i == w_i)
                dyn_pump_write(e, pf[i].revents, &sent);
            else if ((pf[i].revents & (POLLIN | POLLERR | POLLHUP))
                && dyn_pump_read(ctx, e, pf[i].fd, i == o_i,
                       i == o_i ? out : err, pid)
                    < 0)
                return -1;
        }
        (void)e_i;
    }
    return 0;
}

static int dyn_exec_reap(JSContext* ctx, pid_t pid, int* status,
    dyn_exec_clk_t* c, int* timed_out)
{
    int pfd = -1, watch = 1, rc = 0, fired = 0;

    for (;;) {
        pid_t r = dyn_waitpid_eintr(pid, status, WNOHANG);
        int wait_ms;

        if (r != 0)
            break;
        if (fired && pfd >= 0) {
            close(pfd);
            pfd = -1;
            watch = 0;
        }
        if (pfd < 0 && watch) {
            pfd = dyn_proc_exit_fd(pid);
            watch = pfd >= 0;
            continue;
        }
        wait_ms = dyn_exec_wait_ms(c, dyn_now_ms());
        if (pfd >= 0) {
            struct pollfd p;
            p.fd = pfd;
            p.events = POLLIN;
            p.revents = 0;
            fired = poll(&p, 1, wait_ms) > 0;
        } else
            (void)poll(NULL, 0, wait_ms);
        if (dyn_exec_irq(ctx, pid) < 0) {
            dyn_waitpid_eintr(pid, status, 0);
            rc = -1;
            break;
        }
        dyn_pump_expire(pid, dyn_now_ms(), c->deadline, &c->killed,
            &c->kill_at, timed_out);
    }
    if (pfd >= 0)
        close(pfd);
    return rc;
}

static int dyn_opt_int(JSContext* ctx, JSValueConst o, const char* key,
    int64_t floor_, const char* what, int64_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, key);
    double d;
    int64_t t = 0;

    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) != 0 || !isfinite(d)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "Exec: %s must be a finite number", key);
        return -1;
    }
    if (JS_ToInt64(ctx, &t, v) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (t < floor_) {
        JS_ThrowRangeError(ctx, "Exec: %s", what);
        return -1;
    }
    *out = t;
    return 0;
}

static int dyn_exec_opt_cwd(JSContext* ctx, JSValueConst o, dyn_exec_t* e)
{
    JSValue v = JS_GetPropertyStr(ctx, o, "cwd");
    const char* s;
    struct stat st;

    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    s = dyn_sys_cstr(ctx, v, "Exec: cwd");
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (stat(s, &st) < 0 || !S_ISDIR(st.st_mode)) {
        JS_ThrowInternalError(ctx, "Exec: cwd is not a directory: %s", s);
        JS_FreeCString(ctx, s);
        return -1;
    }
    e->cwd = strdup(s);
    JS_FreeCString(ctx, s);
    if (!e->cwd) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static int dyn_exec_opt_input(JSContext* ctx, JSValueConst o, dyn_exec_t* e,
    JSValue* input_ref)
{
    JSValue v = JS_GetPropertyStr(ctx, o, "input");

    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (JS_IsString(v)) {
        const char* s = JS_ToCStringLen(ctx, &e->inlen, v);
        if (!s) {
            JS_FreeValue(ctx, v);
            return -1;
        }
        e->input = (const uint8_t*)s;
    } else if (dyn_sys_bytes(ctx, v, &e->input, &e->inlen) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    *input_ref = v;
    return 0;
}

static int dyn_exec_opt_id(JSContext* ctx, JSValueConst o, const char* key,
    int64_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, key);
    double d;
    int64_t t;

    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) != 0 || !isfinite(d)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "Exec: %s must be a finite integer id", key);
        return -1;
    }
    if (JS_ToInt64(ctx, &t, v) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (t < 0 || t >= (int64_t)UINT_MAX) {
        JS_ThrowRangeError(ctx, "Exec: %s must be a non-negative integer id",
            key);
        return -1;
    }
    *out = t;
    return 0;
}

static int dyn_exec_opts(JSContext* ctx, JSValueConst o, dyn_exec_t* e,
    JSValue* input_ref, int* want_bytes)
{
    int64_t t = 0, m = (int64_t)DYN_EXEC_MAXBUF;
    int64_t uid = -1, gid = -1;
    JSValue v;

    e->timeout_ms = 0;
    e->maxbuf = DYN_EXEC_MAXBUF;
    e->uid = (uid_t)-1;
    e->gid = (uid_t)-1;
    e->no_path_cwd = 0;
    if (JS_IsUndefined(o) || JS_IsNull(o))
        return 0;
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(ctx, "Exec(command, args, options): options must be an object");
        return -1;
    }
    if (dyn_exec_opt_cwd(ctx, o, e) < 0)
        return -1;
    v = JS_GetPropertyStr(ctx, o, "env");
    if (JS_IsException(v))
        return -1;
    if (JS_IsObject(v)) {
        e->envp = dyn_envv(ctx, v);
        if (!e->envp) {
            JS_FreeValue(ctx, v);
            return -1;
        }
    }
    JS_FreeValue(ctx, v);
    if (dyn_env_extend_opt(ctx, o, "Exec", &e->envp) < 0)
        return -1;
    if (dyn_opt_int(ctx, o, "timeoutMs", 0, "timeoutMs must not be negative", &t) < 0
        || dyn_opt_int(ctx, o, "maxBuffer", 1, "maxBuffer must be positive", &m) < 0
        || dyn_exec_opt_id(ctx, o, "uid", &uid) < 0
        || dyn_exec_opt_id(ctx, o, "gid", &gid) < 0)
        return -1;
    e->timeout_ms = t;
    e->maxbuf = (size_t)m;
    e->uid = (uid_t)uid;
    e->gid = (gid_t)gid;
    v = JS_GetPropertyStr(ctx, o, "allowPathCwd");
    if (JS_IsException(v)) {
        return -1;
    }
    if (!JS_IsUndefined(v)) {
        int b = JS_ToBool(ctx, v);
        JS_FreeValue(ctx, v);
        if (b < 0)
            return -1;
        e->no_path_cwd = !b;
    } else
        JS_FreeValue(ctx, v);

    v = JS_GetPropertyStr(ctx, o, "encoding");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        const char* s = dyn_nat_cstring_nonul(ctx, v, "encoding");
        if (!s) {
            JS_FreeValue(ctx, v);
            return -1;
        }
        *want_bytes = strcmp(s, "bytes") == 0;
        if (!*want_bytes && strcmp(s, "utf8") != 0) {
            JS_FreeCString(ctx, s);
            JS_FreeValue(ctx, v);
            JS_ThrowRangeError(ctx, "Exec: encoding must be \"utf8\" or \"bytes\"");
            return -1;
        }
        JS_FreeCString(ctx, s);
    }
    JS_FreeValue(ctx, v);
    if (dyn_exec_opt_stdio(ctx, o, "stdin", 0, "Exec", &e->redir[0]) < 0
        || dyn_exec_opt_stdio(ctx, o, "stdout", 1, "Exec", &e->redir[1]) < 0
        || dyn_exec_opt_stdio(ctx, o, "stderr", 1, "Exec", &e->redir[2]) < 0)
        return -1;
    if (dyn_exec_opt_input(ctx, o, e, input_ref) < 0)
        return -1;
    if (e->input && e->redir[0] != DYN_REDIR_UNSET) {
        JS_ThrowTypeError(ctx, "Exec: input and stdin are exclusive");
        return -1;
    }
    return 0;
}

static JSValue dyn_exec_result(JSContext* ctx, int status, int timed_out,
    dyn_pbuf_t* out, dyn_pbuf_t* err, int want_bytes)
{
    JSValue r = JS_NewObject(ctx), so, se;
    int code = -1;
    const char* sig = NULL;

    if (JS_IsException(r))
        return r;
    if (WIFEXITED(status))
        code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status))
        sig = dyn_signal_name(WTERMSIG(status));
    if (want_bytes) {
        so = dyn_nat_u8_copy(ctx, out->p, out->n);
        se = dyn_nat_u8_copy(ctx, err->p, err->n);
    } else {
        so = JS_NewStringLen(ctx, (const char*)out->p, out->n);
        se = JS_NewStringLen(ctx, (const char*)err->p, err->n);
    }
    if (JS_IsException(so) || JS_IsException(se)) {
        JS_FreeValue(ctx, so);
        JS_FreeValue(ctx, se);
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, r, "code", sig ? JS_NULL : JS_NewInt32(ctx, code), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, r, "signal", sig ? JS_NewString(ctx, sig) : JS_NULL, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, so);
        JS_FreeValue(ctx, se);
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, r, "stdout", so, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, se);
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, r, "stderr", se, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, r, "timedOut", JS_NewBool(ctx, timed_out), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    return r;
}

static int dyn_pipe_ignore(struct sigaction* old)
{
    struct sigaction ign;

    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    return sigaction(SIGPIPE, &ign, old) == 0;
}

static void dyn_exec_cleanup(JSContext* ctx, dyn_exec_t* e, JSValue input_ref,
    dyn_pbuf_t* out, dyn_pbuf_t* err)
{
    int k;

    for (k = 0; k < 2; k++) {
        if (e->in[k] >= 0)
            close(e->in[k]);
        if (e->out[k] >= 0)
            close(e->out[k]);
        if (e->err[k] >= 0)
            close(e->err[k]);
    }
    if (JS_IsString(input_ref) && e->input)
        JS_FreeCString(ctx, (const char*)e->input);
    JS_FreeValue(ctx, input_ref);
    dyn_strv_free(e->argv);
    dyn_strv_free(e->envp);
    free(e->cwd);
    dyn_pbuf_free(out);
    dyn_pbuf_free(err);
}

static int dyn_exec_setup(JSContext* ctx, int argc, JSValueConst* argv,
    dyn_exec_t* e, JSValue* input_ref, int* want_bytes)
{
    const char *cmd, *path = NULL;
    size_t i;

    if (argc < 1 || !JS_IsString(argv[0])) {
        JS_ThrowTypeError(ctx, "Exec(command, args, options): command must be a string");
        return -1;
    }
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])
        && JS_IsArray(ctx, argv[1]) != 1) {
        JS_ThrowTypeError(ctx,
            "Exec(command, args): args must be an array -- there is no shell, "
            "so a command line is not a string here");
        return -1;
    }
    cmd = dyn_sys_cstr(ctx, argv[0], "Exec: command");
    if (!cmd)
        return -1;
    e->argv = dyn_strv(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, cmd);
    JS_FreeCString(ctx, cmd);
    if (!e->argv)
        return -1;
    if (dyn_exec_opts(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, e, input_ref,
            want_bytes)
        < 0)
        return -1;
    for (i = 0; e->envp && e->envp[i]; i++)
        if (strncmp(e->envp[i], "PATH=", 5) == 0) {
            path = e->envp[i] + 5;
            break;
        }
    if (!path && !e->envp)
        path = getenv("PATH");
    if (dyn_path_lookup(e->argv[0], path, e->cwd, e->path, sizeof e->path, e->no_path_cwd) < 0) {
        JS_ThrowInternalError(ctx, "Exec: command not found: %s", e->argv[0]);
        return -1;
    }
    if ((e->input && dyn_pipe_cloexec(e->in) < 0)
        || (e->redir[1] == DYN_REDIR_PIPE && dyn_pipe_cloexec(e->out) < 0)
        || (e->redir[2] == DYN_REDIR_PIPE && dyn_pipe_cloexec(e->err) < 0)) {
        JS_ThrowInternalError(ctx, "Exec: pipe failed (%s)", dyn_errstr(errno));
        return -1;
    }
    e->maxfd = dyn_exec_fd_limit();
    return 0;
}

JSValue dyn_exec(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    dyn_exec_t e;
    dyn_pbuf_t out, err;
    JSValue result = JS_EXCEPTION, input_ref = JS_UNDEFINED;
    struct sigaction old_pipe;
    pid_t pid;
    int status = 0, timed_out = 0, want_bytes = 0, pipe_saved = 0, drained;
    dyn_exec_clk_t clk;

    (void)this_val;
    memset(&e, 0, sizeof e);
    memset(&out, 0, sizeof out);
    memset(&err, 0, sizeof err);
    e.in[0] = e.in[1] = e.out[0] = e.out[1] = e.err[0] = e.err[1] = -1;
    e.redir[0] = DYN_REDIR_UNSET;
    e.redir[1] = e.redir[2] = DYN_REDIR_PIPE;
    if (dyn_exec_setup(ctx, argc, argv, &e, &input_ref, &want_bytes) < 0)
        goto done;
    if (e.input)
        pipe_saved = dyn_pipe_ignore(&old_pipe);
    dyn_stdio_sync();
    dyn_childreg_block(&e.sigmask);
    pid = fork();
    if (pid > 0)
        dyn_childreg_add(pid);
    if (pid != 0)
        dyn_childreg_unblock(&e.sigmask);
    if (pid < 0) {
        JS_ThrowInternalError(ctx, "Exec: fork failed (%s)", dyn_errstr(errno));
        goto done;
    }
    if (pid == 0) {
        if (e.in[1] >= 0)
            close(e.in[1]);
        if (e.out[0] >= 0)
            close(e.out[0]);
        if (e.err[0] >= 0)
            close(e.err[0]);
        dyn_exec_child(&e);
        _exit(127);
    }
    if (e.in[0] >= 0) {
        close(e.in[0]);
        e.in[0] = -1;
    }
    if (e.out[1] >= 0) {
        close(e.out[1]);
        e.out[1] = -1;
    }
    if (e.err[1] >= 0) {
        close(e.err[1]);
        e.err[1] = -1;
    }
    memset(&clk, 0, sizeof clk);
    if (e.timeout_ms > 0) {
        int64_t now0 = dyn_now_ms();
        clk.deadline = e.timeout_ms > INT64_MAX - now0 ? INT64_MAX : now0 + e.timeout_ms;
    }
    drained = dyn_exec_pump(ctx, &e, pid, &out, &err, &timed_out, &clk);
    if (drained == 0)
        drained = dyn_exec_reap(ctx, pid, &status, &clk, &timed_out);
    else
        dyn_waitpid_eintr(pid, &status, 0);
    dyn_childreg_del(pid);
    if (drained == 0)
        result = dyn_exec_result(ctx, status, timed_out, &out, &err, want_bytes);
done:
    if (pipe_saved)
        sigaction(SIGPIPE, &old_pipe, NULL);
    dyn_exec_cleanup(ctx, &e, input_ref, &out, &err);
    return result;
}

static int dyn_is_exec(const char* p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0 && faccessat(AT_FDCWD, p, X_OK, AT_EACCESS) == 0;
}

JSValue dyn_which(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    const char* name;
    char buf[PATH_MAX];
    JSValue r = JS_NULL;

    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "Which(name): name must be a string");
    name = dyn_sys_cstr(ctx, argv[0], "Which: name");
    if (!name)
        return JS_EXCEPTION;
    if (name[0] && dyn_path_lookup(name, getenv("PATH"), NULL, buf, sizeof buf, 0) == 0)
        r = JS_NewString(ctx, buf);
    JS_FreeCString(ctx, name);
    return r;
}

#endif
