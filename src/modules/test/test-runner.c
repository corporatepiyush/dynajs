#include "test-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TEST)

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <poll.h>
#include <spawn.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/resource.h>

extern char** environ;

#define TEST_OUT_CAP (4u << 20)

typedef enum {
    ISO_PARALLEL = 0,
    ISO_NET = 1,
    ISO_SOLO = 2,
} dyn_iso_t;

typedef struct {
    char* data;
    size_t len;
    size_t cap;
    int truncated;
} outbuf_t;

typedef struct {
    char* id;
    char* file;
    char* target;
    char** argv;
    size_t argc;
    char** env_kv;
    size_t n_env;
    int64_t timeout_ms;
    dyn_iso_t iso;
    int done;
    int started;
    int ok;
    int code;
    int sig;
    int timed_out;
    double start_ms;
    double dur_ms;
    double cpu_ms;
    uint64_t max_rss;
    outbuf_t out;
    outbuf_t err;
    char* tmpdir;
    pid_t pid;
    int fd_out;
    int fd_err;
    double term_sent_ms;
} run_task_t;

static void outbuf_append(outbuf_t* b, const char* src, size_t n)
{
    size_t room, take, nc;
    char* nd;
    if (b->len >= TEST_OUT_CAP) {
        b->truncated = 1;
        return;
    }
    room = TEST_OUT_CAP - b->len;
    take = n <= room ? n : room;
    if (take < n)
        b->truncated = 1;
    if (b->len + take + 1u > b->cap) {
        nc = b->cap ? b->cap * 2u : 4096u;
        while (nc < b->len + take + 1u)
            nc *= 2u;
        if (nc > TEST_OUT_CAP + 1u)
            nc = TEST_OUT_CAP + 1u;
        nd = (char*)realloc(b->data, nc);
        if (!nd)
            return;
        b->data = nd;
        b->cap = nc;
    }
    memcpy(b->data + b->len, src, take);
    b->len += take;
    b->data[b->len] = '\0';
}

static void rm_rf_bounded(const char* path, int depth)
{
    DIR* d;
    struct dirent* ent;
    if (!path || !path[0] || depth > 16)
        return;
    d = opendir(path);
    if (!d) {
        (void)unlink(path);
        return;
    }
    while ((ent = readdir(d)) != NULL) {
        char sub[1024];
        struct stat st;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if ((size_t)snprintf(sub, sizeof(sub), "%s/%s", path, ent->d_name) >= sizeof(sub))
            continue;
        if (lstat(sub, &st) == 0 && S_ISDIR(st.st_mode))
            rm_rf_bounded(sub, depth + 1);
        else
            (void)unlink(sub);
    }
    closedir(d);
    (void)rmdir(path);
}

static int set_nonblock_cloexec(int fd)
{
    int fl = fcntl(fd, F_GETFL);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0)
        return -1;
    fl = fcntl(fd, F_GETFD);
    if (fl < 0 || fcntl(fd, F_SETFD, fl | FD_CLOEXEC) < 0)
        return -1;
    return 0;
}

static void close_fd_quiet(int* pfd)
{
    if (*pfd >= 0) {
        close(*pfd);
        *pfd = -1;
    }
}

static void drain_pipe(int* pfd, outbuf_t* b)
{
    char buf[8192];
    if (*pfd < 0)
        return;
    for (;;) {
        ssize_t n = read(*pfd, buf, sizeof(buf));
        if (n > 0) {
            outbuf_append(b, buf, (size_t)n);
        } else if (n == 0) {
            close_fd_quiet(pfd);
            return;
        } else {
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return;
            close_fd_quiet(pfd);
            return;
        }
    }
}

static int env_has_key(char* const* kvs, size_t n, const char* entry)
{
    const char* eq = strchr(entry, '=');
    size_t kl = eq ? (size_t)(eq - entry) : strlen(entry);
    size_t i;
    for (i = 0; i < n; i++) {
        if (kvs[i] && strncmp(kvs[i], entry, kl) == 0 && kvs[i][kl] == '=')
            return 1;
    }
    return 0;
}

static char** build_child_env(const run_task_t* t)
{
    size_t base_n = 0, i, out_n = 0;
    char** envp;
    char tmp_kv[768];
    if (environ) {
        while (environ[base_n])
            base_n++;
    }
    envp = (char**)calloc(base_n + t->n_env + 3u, sizeof(char*));
    if (!envp)
        return NULL;
    for (i = 0; i < base_n; i++) {
        if (strncmp(environ[i], "TMPDIR=", 7) == 0)
            continue;
        if (env_has_key(t->env_kv, t->n_env, environ[i]))
            continue;
        envp[out_n] = strdup(environ[i]);
        if (!envp[out_n])
            goto oom;
        out_n++;
    }
    if (t->tmpdir && !env_has_key(t->env_kv, t->n_env, "TMPDIR=")) {
        snprintf(tmp_kv, sizeof(tmp_kv), "TMPDIR=%s", t->tmpdir);
        envp[out_n] = strdup(tmp_kv);
        if (!envp[out_n])
            goto oom;
        out_n++;
    }
    for (i = 0; i < t->n_env; i++) {
        if (t->env_kv[i]) {
            envp[out_n] = strdup(t->env_kv[i]);
            if (!envp[out_n])
                goto oom;
            out_n++;
        }
    }
    envp[out_n] = NULL;
    return envp;
oom:
    for (i = 0; i < out_n; i++)
        free(envp[i]);
    free(envp);
    return NULL;
}

static void free_envp(char** envp)
{
    size_t i;
    if (!envp)
        return;
    for (i = 0; envp[i]; i++)
        free(envp[i]);
    free(envp);
}

static int spawn_task(run_task_t* t, const char* base_tmp, size_t idx)
{
    int po[2] = { -1, -1 }, pe[2] = { -1, -1 };
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    char tdir[512];
    char** envp = NULL;
    int rc;

    snprintf(tdir, sizeof(tdir), "%s/t_%ld_%zu", base_tmp, (long)getpid(), idx);
    if (mkdir(tdir, 0700) == 0)
        t->tmpdir = strdup(tdir);

    if (pipe(po) < 0 || pipe(pe) < 0)
        goto fail;
    if (set_nonblock_cloexec(po[0]) < 0 || set_nonblock_cloexec(pe[0]) < 0)
        goto fail;
    (void)fcntl(po[1], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pe[1], F_SETFD, FD_CLOEXEC);

    if (posix_spawn_file_actions_init(&fa) != 0)
        goto fail;
    posix_spawn_file_actions_addclose(&fa, po[0]);
    posix_spawn_file_actions_addclose(&fa, pe[0]);
    posix_spawn_file_actions_adddup2(&fa, po[1], STDOUT_FILENO);
    posix_spawn_file_actions_adddup2(&fa, pe[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&fa, po[1]);
    posix_spawn_file_actions_addclose(&fa, pe[1]);

    if (posix_spawnattr_init(&attr) != 0) {
        posix_spawn_file_actions_destroy(&fa);
        goto fail;
    }
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
    posix_spawnattr_setpgroup(&attr, 0);

    envp = build_child_env(t);
    if (!envp) {
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&fa);
        goto fail;
    }

    rc = posix_spawnp(&t->pid, t->argv[0], &fa, &attr, t->argv, envp);
    free_envp(envp);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    close_fd_quiet(&po[1]);
    close_fd_quiet(&pe[1]);
    if (rc != 0) {
        close_fd_quiet(&po[0]);
        close_fd_quiet(&pe[0]);
        outbuf_append(&t->err, strerror(rc), strlen(strerror(rc)));
        t->started = 1;
        t->done = 1;
        t->ok = 0;
        t->code = -1;
        return -1;
    }
    t->fd_out = po[0];
    t->fd_err = pe[0];
    t->started = 1;
    t->start_ms = dyn_test_now_ms();
    return 0;

fail:
    close_fd_quiet(&po[0]);
    close_fd_quiet(&po[1]);
    close_fd_quiet(&pe[0]);
    close_fd_quiet(&pe[1]);
    t->started = 1;
    t->done = 1;
    t->ok = 0;
    t->code = -1;
    return -1;
}

static void finish_task(run_task_t* t, int status, const struct rusage* ru)
{
    drain_pipe(&t->fd_out, &t->out);
    drain_pipe(&t->fd_err, &t->err);
    close_fd_quiet(&t->fd_out);
    close_fd_quiet(&t->fd_err);
    t->dur_ms = dyn_test_now_ms() - t->start_ms;
    if (ru) {
        t->cpu_ms = (double)ru->ru_utime.tv_sec * 1e3 + (double)ru->ru_utime.tv_usec / 1e3
            + (double)ru->ru_stime.tv_sec * 1e3 + (double)ru->ru_stime.tv_usec / 1e3;
#if defined(__APPLE__)
        t->max_rss = (uint64_t)ru->ru_maxrss;
#else
        t->max_rss = (uint64_t)ru->ru_maxrss * 1024ULL;
#endif
    }
    if (WIFEXITED(status)) {
        t->code = WEXITSTATUS(status);
        t->sig = 0;
    } else if (WIFSIGNALED(status)) {
        t->code = 128 + WTERMSIG(status);
        t->sig = WTERMSIG(status);
    } else {
        t->code = -1;
    }
    t->ok = (!t->timed_out && t->code == 0);
    t->done = 1;
    t->pid = 0;
    if (t->tmpdir) {
        rm_rf_bounded(t->tmpdir, 0);
        free(t->tmpdir);
        t->tmpdir = NULL;
    }
}

static void free_task(run_task_t* t)
{
    size_t i;
    if (!t)
        return;
    free(t->id);
    free(t->file);
    free(t->target);
    if (t->argv) {
        for (i = 0; i < t->argc; i++)
            free(t->argv[i]);
        free(t->argv);
    }
    if (t->env_kv) {
        for (i = 0; i < t->n_env; i++)
            free(t->env_kv[i]);
        free(t->env_kv);
    }
    free(t->out.data);
    free(t->err.data);
    if (t->tmpdir) {
        rm_rf_bounded(t->tmpdir, 0);
        free(t->tmpdir);
    }
    close_fd_quiet(&t->fd_out);
    close_fd_quiet(&t->fd_err);
}

static int parse_task_spec(JSContext* ctx, JSValueConst item, const char* default_bin,
    int64_t default_timeout, run_task_t* t)
{
    JSValue v_file, v_id, v_target, v_args, v_flags, v_bin, v_to, v_iso, v_env;
    const char* s_bin = NULL;
    const char* s_file = NULL;
    int64_t extra_n = 0, flags_n = 0, i;

    memset(t, 0, sizeof(*t));
    t->fd_out = -1;
    t->fd_err = -1;
    t->timeout_ms = default_timeout;

    if (JS_IsString(item)) {
        s_file = JS_ToCString(ctx, item);
        if (!s_file)
            return -1;
        t->file = strdup(s_file);
        t->id = strdup(s_file);
        JS_FreeCString(ctx, s_file);
        t->argc = 2;
        t->argv = (char**)calloc(3, sizeof(char*));
        if (!t->file || !t->id || !t->argv)
            return -1;
        t->argv[0] = strdup(default_bin);
        t->argv[1] = strdup(t->file);
        if (!t->argv[0] || !t->argv[1])
            return -1;
        return 0;
    }

    if (!JS_IsObject(item)) {
        JS_ThrowTypeError(ctx, "runParallel: task must be a file path string or spec object");
        return -1;
    }

    v_file = JS_GetPropertyStr(ctx, item, "file");
    v_id = JS_GetPropertyStr(ctx, item, "id");
    v_target = JS_GetPropertyStr(ctx, item, "target");
    v_args = JS_GetPropertyStr(ctx, item, "args");
    v_flags = JS_GetPropertyStr(ctx, item, "flags");
    v_bin = JS_GetPropertyStr(ctx, item, "bin");
    v_to = JS_GetPropertyStr(ctx, item, "timeoutMs");
    v_iso = JS_GetPropertyStr(ctx, item, "isolation");
    v_env = JS_GetPropertyStr(ctx, item, "env");

    if (!JS_IsString(v_file)) {
        JS_ThrowTypeError(ctx, "runParallel: task.file must be a string");
        goto fail;
    }
    s_file = JS_ToCString(ctx, v_file);
    if (!s_file)
        goto fail;
    t->file = strdup(s_file);
    JS_FreeCString(ctx, s_file);
    if (!t->file)
        goto fail;

    if (JS_IsString(v_id)) {
        const char* s = JS_ToCString(ctx, v_id);
        t->id = s ? strdup(s) : NULL;
        if (s)
            JS_FreeCString(ctx, s);
    } else {
        t->id = strdup(t->file);
    }
    if (JS_IsString(v_target)) {
        const char* s = JS_ToCString(ctx, v_target);
        t->target = s ? strdup(s) : NULL;
        if (s)
            JS_FreeCString(ctx, s);
    }
    if (!JS_IsUndefined(v_to) && JS_ToInt64(ctx, &t->timeout_ms, v_to) < 0)
        goto fail;
    if (t->timeout_ms < 100)
        t->timeout_ms = 100;
    if (JS_IsString(v_iso)) {
        const char* s = JS_ToCString(ctx, v_iso);
        if (s) {
            if (strcmp(s, "net") == 0)
                t->iso = ISO_NET;
            else if (strcmp(s, "solo") == 0)
                t->iso = ISO_SOLO;
            JS_FreeCString(ctx, s);
        }
    }
    if (JS_IsArray(ctx, v_args) && dyn_test_array_len(ctx, v_args, &extra_n) < 0)
        goto fail;
    if (JS_IsArray(ctx, v_flags) && dyn_test_array_len(ctx, v_flags, &flags_n) < 0)
        goto fail;
    if (extra_n < 0 || extra_n > 4096 || flags_n < 0 || flags_n > 256) {
        JS_ThrowRangeError(ctx, "runParallel: task.args/flags length out of range");
        goto fail;
    }

    if (JS_IsString(v_bin))
        s_bin = JS_ToCString(ctx, v_bin);
    {
        size_t need = 2u + (size_t)flags_n + (size_t)extra_n + (t->target ? 2u : 0u);
        t->argv = (char**)calloc(need + 1u, sizeof(char*));
        if (!t->argv) {
            if (s_bin)
                JS_FreeCString(ctx, s_bin);
            goto fail;
        }
        t->argv[t->argc] = strdup(s_bin ? s_bin : default_bin);
        if (s_bin)
            JS_FreeCString(ctx, s_bin);
        if (!t->argv[t->argc])
            goto fail;
        t->argc++;
        for (i = 0; i < flags_n; i++) {
            JSValue fl = JS_GetPropertyUint32(ctx, v_flags, (uint32_t)i);
            const char* sf = JS_ToCString(ctx, fl);
            JS_FreeValue(ctx, fl);
            if (!sf)
                goto fail;
            t->argv[t->argc] = strdup(sf);
            JS_FreeCString(ctx, sf);
            if (!t->argv[t->argc])
                goto fail;
            t->argc++;
        }
        t->argv[t->argc] = strdup(t->file);
        if (!t->argv[t->argc])
            goto fail;
        t->argc++;
        for (i = 0; i < extra_n; i++) {
            JSValue a = JS_GetPropertyUint32(ctx, v_args, (uint32_t)i);
            const char* sa = JS_ToCString(ctx, a);
            JS_FreeValue(ctx, a);
            if (!sa)
                goto fail;
            t->argv[t->argc] = strdup(sa);
            JS_FreeCString(ctx, sa);
            if (!t->argv[t->argc])
                goto fail;
            t->argc++;
        }
        if (t->target) {
            t->argv[t->argc] = strdup("--target");
            if (!t->argv[t->argc])
                goto fail;
            t->argc++;
            t->argv[t->argc] = strdup(t->target);
            if (!t->argv[t->argc])
                goto fail;
            t->argc++;
        }
    }
    if (JS_IsObject(v_env) && !JS_IsNull(v_env)) {
        JSPropertyEnum* ks = NULL;
        uint32_t nk = 0, k;
        if (JS_GetOwnPropertyNames(ctx, &ks, &nk, v_env, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) == 0 && nk > 0) {
            t->env_kv = (char**)calloc(nk, sizeof(char*));
            if (t->env_kv) {
                for (k = 0; k < nk; k++) {
                    const char* kn = JS_AtomToCString(ctx, ks[k].atom);
                    JSValue val = JS_GetProperty(ctx, v_env, ks[k].atom);
                    const char* vn = NULL;
                    if (!kn) {
                        JS_FreeValue(ctx, val);
                        for (; k < nk; k++)
                            JS_FreeAtom(ctx, ks[k].atom);
                        js_free(ctx, ks);
                        goto fail;
                    }
                    vn = JS_ToCString(ctx, val);
                    if (!vn) {
                        JS_FreeCString(ctx, kn);
                        JS_FreeValue(ctx, val);
                        for (; k < nk; k++)
                            JS_FreeAtom(ctx, ks[k].atom);
                        js_free(ctx, ks);
                        goto fail;
                    }
                    {
                        char kvbuf[1024];
                        if ((size_t)snprintf(kvbuf, sizeof(kvbuf), "%s=%s", kn, vn) < sizeof(kvbuf)) {
                            char* dup = strdup(kvbuf);
                            if (dup)
                                t->env_kv[t->n_env++] = dup;
                        }
                    }
                    JS_FreeCString(ctx, kn);
                    JS_FreeCString(ctx, vn);
                    JS_FreeValue(ctx, val);
                }
            }
            for (k = 0; k < nk; k++)
                JS_FreeAtom(ctx, ks[k].atom);
            js_free(ctx, ks);
        }
    }

    JS_FreeValue(ctx, v_file);
    JS_FreeValue(ctx, v_id);
    JS_FreeValue(ctx, v_target);
    JS_FreeValue(ctx, v_args);
    JS_FreeValue(ctx, v_flags);
    JS_FreeValue(ctx, v_bin);
    JS_FreeValue(ctx, v_to);
    JS_FreeValue(ctx, v_iso);
    JS_FreeValue(ctx, v_env);
    return 0;

fail:
    JS_FreeValue(ctx, v_file);
    JS_FreeValue(ctx, v_id);
    JS_FreeValue(ctx, v_target);
    JS_FreeValue(ctx, v_args);
    JS_FreeValue(ctx, v_flags);
    JS_FreeValue(ctx, v_bin);
    JS_FreeValue(ctx, v_to);
    JS_FreeValue(ctx, v_iso);
    JS_FreeValue(ctx, v_env);
    return -1;
}

static JSValue task_to_js(JSContext* ctx, const run_task_t* t)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return JS_EXCEPTION;
    JS_SetPropertyStr(ctx, o, "id", JS_NewString(ctx, t->id ? t->id : ""));
    JS_SetPropertyStr(ctx, o, "file", JS_NewString(ctx, t->file ? t->file : ""));
    JS_SetPropertyStr(ctx, o, "target", t->target ? JS_NewString(ctx, t->target) : JS_NULL);
    JS_SetPropertyStr(ctx, o, "ok", JS_NewBool(ctx, t->ok));
    JS_SetPropertyStr(ctx, o, "code", JS_NewInt32(ctx, t->code));
    JS_SetPropertyStr(ctx, o, "signal", JS_NewInt32(ctx, t->sig));
    JS_SetPropertyStr(ctx, o, "timedOut", JS_NewBool(ctx, t->timed_out));
    JS_SetPropertyStr(ctx, o, "durationMs", JS_NewFloat64(ctx, t->dur_ms));
    JS_SetPropertyStr(ctx, o, "cpuMs", JS_NewFloat64(ctx, t->cpu_ms));
    JS_SetPropertyStr(ctx, o, "maxRssBytes", JS_NewFloat64(ctx, (double)t->max_rss));
    JS_SetPropertyStr(ctx, o, "stdout", JS_NewStringLen(ctx, t->out.data ? t->out.data : "", t->out.len));
    JS_SetPropertyStr(ctx, o, "stderr", JS_NewStringLen(ctx, t->err.data ? t->err.data : "", t->err.len));
    JS_SetPropertyStr(ctx, o, "truncated", JS_NewBool(ctx, t->out.truncated || t->err.truncated));
    return o;
}

JSValue dyn_test_run_parallel(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t n = 0, jobs = 0, timeout_ms = 60000, i;
    int bail = 0;
    const char* default_bin = "./dynajs";
    const char* bin_free = NULL;
    JSValue on_result = JS_UNDEFINED;
    run_task_t* tasks = NULL;
    size_t* order = NULL;
    char base_tmp[512];
    double t0 = dyn_test_now_ms();
    int bailed = 0;
    int32_t passed = 0, failed = 0, timed_out = 0;
    JSValue out_obj, res_arr;
    int wave;
    (void)this_val;

    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "runParallel: expected array of tasks");
    if (dyn_test_array_len(ctx, argv[0], &n) < 0)
        return JS_EXCEPTION;

    if (argc >= 2 && JS_IsObject(argv[1])) {
        static const char* const run_par_keys[] = { "jobs", "timeoutMs", "bail", "bin", "onResult" };
        JSValue v;
        if (dyn_opts_strict(ctx, argv[1], run_par_keys, countof(run_par_keys)) < 0)
            return JS_EXCEPTION;
        v = JS_GetPropertyStr(ctx, argv[1], "jobs");
        if (!JS_IsUndefined(v) && JS_ToInt64(ctx, &jobs, v) < 0) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, argv[1], "timeoutMs");
        if (!JS_IsUndefined(v) && JS_ToInt64(ctx, &timeout_ms, v) < 0) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, argv[1], "bail");
        if (!JS_IsUndefined(v))
            bail = JS_ToBool(ctx, v) > 0;
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, argv[1], "bin");
        if (JS_IsString(v)) {
            bin_free = JS_ToCString(ctx, v);
            if (bin_free)
                default_bin = bin_free;
        }
        JS_FreeValue(ctx, v);
        on_result = JS_GetPropertyStr(ctx, argv[1], "onResult");
        if (!JS_IsFunction(ctx, on_result)) {
            JS_FreeValue(ctx, on_result);
            on_result = JS_UNDEFINED;
        }
    }

    if (jobs <= 0) {
        long nc = sysconf(_SC_NPROCESSORS_ONLN);
        jobs = nc > 0 ? nc : 4;
    }
    if (jobs > 128)
        jobs = 128;

    if (n > 0) {
        tasks = (run_task_t*)calloc((size_t)n, sizeof(*tasks));
        order = (size_t*)malloc((size_t)n * sizeof(*order));
        if (!tasks || !order) {
            free(tasks);
            free(order);
            if (bin_free)
                JS_FreeCString(ctx, bin_free);
            JS_FreeValue(ctx, on_result);
            return JS_ThrowOutOfMemory(ctx);
        }
        for (i = 0; i < n; i++) {
            JSValue item = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
            int rc = parse_task_spec(ctx, item, default_bin, timeout_ms, &tasks[i]);
            JS_FreeValue(ctx, item);
            if (rc < 0) {
                int64_t j;
                for (j = 0; j <= i; j++)
                    free_task(&tasks[j]);
                free(tasks);
                free(order);
                if (bin_free)
                    JS_FreeCString(ctx, bin_free);
                JS_FreeValue(ctx, on_result);
                return JS_EXCEPTION;
            }
            order[i] = (size_t)i;
        }
    }
    if (bin_free) {
        JS_FreeCString(ctx, bin_free);
        bin_free = NULL;
    }

    {
        const char* env_tmp = getenv("TMPDIR");
        snprintf(base_tmp, sizeof(base_tmp), "%s/dynatest_XXXXXX",
            (env_tmp && env_tmp[0]) ? env_tmp : "/tmp");
        if (!mkdtemp(base_tmp))
            base_tmp[0] = '\0';
    }

    for (wave = 0; wave < 3 && n > 0 && tasks && order && !bailed; wave++) {
        int64_t w_jobs = (wave == ISO_SOLO) ? 1 : (wave == ISO_NET ? (jobs > 1 ? jobs / 2 : 1) : jobs);
        int64_t active = 0;
        size_t next_idx = 0;
        struct pollfd* pfds = (struct pollfd*)malloc((size_t)w_jobs * 2u * sizeof(*pfds));
        size_t* pfd_task = (size_t*)malloc((size_t)w_jobs * 2u * sizeof(*pfd_task));
        int* pfd_is_err = (int*)malloc((size_t)w_jobs * 2u * sizeof(*pfd_is_err));
        if (!pfds || !pfd_task || !pfd_is_err) {
            free(pfds);
            free(pfd_task);
            free(pfd_is_err);
            break;
        }

        for (;;) {
            while (!bailed && active < w_jobs && next_idx < (size_t)n) {
                size_t ti = order[next_idx++];
                if (tasks[ti].iso != (dyn_iso_t)wave || tasks[ti].started)
                    continue;
                if (spawn_task(&tasks[ti], base_tmp, ti) == 0) {
                    active++;
                } else {
                    failed++;
                    if (JS_IsFunction(ctx, on_result)) {
                        JSValue rj = task_to_js(ctx, &tasks[ti]);
                        JSValue cr = JS_Call(ctx, on_result, JS_UNDEFINED, 1, (JSValueConst*)&rj);
                        if (JS_IsException(cr))
                            (void)dyn_test_clear_exc(ctx);
                        JS_FreeValue(ctx, cr);
                        JS_FreeValue(ctx, rj);
                    }
                    if (bail)
                        bailed = 1;
                }
            }
            if (active == 0)
                break;

            {
                nfds_t nf = 0;
                double now = dyn_test_now_ms();
                for (i = 0; i < n; i++) {
                    run_task_t* t = &tasks[i];
                    if (!t->started || t->done)
                        continue;
                    if (t->fd_out >= 0) {
                        pfds[nf].fd = t->fd_out;
                        pfds[nf].events = POLLIN;
                        pfds[nf].revents = 0;
                        pfd_task[nf] = (size_t)i;
                        pfd_is_err[nf] = 0;
                        nf++;
                    }
                    if (t->fd_err >= 0) {
                        pfds[nf].fd = t->fd_err;
                        pfds[nf].events = POLLIN;
                        pfds[nf].revents = 0;
                        pfd_task[nf] = (size_t)i;
                        pfd_is_err[nf] = 1;
                        nf++;
                    }
                    if (now - t->start_ms > (double)t->timeout_ms) {
                        t->timed_out = 1;
                        if (t->term_sent_ms == 0.0) {
                            t->term_sent_ms = now;
                            (void)kill(-t->pid, SIGTERM);
                        } else if (now - t->term_sent_ms > 500.0) {
                            (void)kill(-t->pid, SIGKILL);
                        }
                    }
                }
                if (nf > 0) {
                    int pr = poll(pfds, nf, 25);
                    if (pr > 0) {
                        nfds_t k;
                        for (k = 0; k < nf; k++) {
                            if (pfds[k].revents & (POLLIN | POLLHUP | POLLERR)) {
                                run_task_t* t = &tasks[pfd_task[k]];
                                if (pfd_is_err[k])
                                    drain_pipe(&t->fd_err, &t->err);
                                else
                                    drain_pipe(&t->fd_out, &t->out);
                            }
                        }
                    }
                } else {
                    usleep(10000);
                }

                for (i = 0; i < n; i++) {
                    int st = 0;
                    struct rusage ru;
                    pid_t wp;
                    if (!tasks[i].started || tasks[i].done || tasks[i].pid <= 0)
                        continue;
                    do {
                        wp = wait4(tasks[i].pid, &st, WNOHANG, &ru);
                    } while (wp < 0 && errno == EINTR);
                    if (wp == tasks[i].pid || (wp < 0 && errno == ECHILD)) {
                        finish_task(&tasks[i], wp < 0 ? 0 : st, wp < 0 ? NULL : &ru);
                        active--;
                        if (bailed) {
                            tasks[i].ok = 0;
                        } else if (tasks[i].ok) {
                            passed++;
                        } else {
                            failed++;
                            if (tasks[i].timed_out)
                                timed_out++;
                            if (bail)
                                bailed = 1;
                        }
                        if (JS_IsFunction(ctx, on_result)) {
                            JSValue rj = task_to_js(ctx, &tasks[i]);
                            JSValue cr = JS_Call(ctx, on_result, JS_UNDEFINED, 1, (JSValueConst*)&rj);
                            if (JS_IsException(cr))
                                (void)dyn_test_clear_exc(ctx);
                            JS_FreeValue(ctx, cr);
                            JS_FreeValue(ctx, rj);
                        }
                    }
                }
                if (bailed) {
                    for (i = 0; i < n; i++) {
                        if (tasks[i].started && !tasks[i].done && tasks[i].pid > 0)
                            (void)kill(-tasks[i].pid, SIGKILL);
                    }
                }
            }
        }
        free(pfds);
        free(pfd_task);
        free(pfd_is_err);
    }

    rm_rf_bounded(base_tmp, 0);

    out_obj = JS_NewObject(ctx);
    res_arr = JS_NewArray(ctx);
    if (JS_IsException(out_obj) || JS_IsException(res_arr)) {
        JS_FreeValue(ctx, out_obj);
        JS_FreeValue(ctx, res_arr);
        if (tasks) {
            for (i = 0; i < n; i++)
                free_task(&tasks[i]);
        }
        free(tasks);
        free(order);
        JS_FreeValue(ctx, on_result);
        return JS_EXCEPTION;
    }
    if (tasks) {
        for (i = 0; i < n; i++) {
            JSValue rj = task_to_js(ctx, &tasks[i]);
            JS_SetPropertyUint32(ctx, res_arr, (uint32_t)i, rj);
            free_task(&tasks[i]);
        }
    }
    free(tasks);
    free(order);
    JS_FreeValue(ctx, on_result);

    JS_SetPropertyStr(ctx, out_obj, "total", JS_NewInt64(ctx, n));
    JS_SetPropertyStr(ctx, out_obj, "passed", JS_NewInt32(ctx, passed));
    JS_SetPropertyStr(ctx, out_obj, "failed", JS_NewInt32(ctx, failed));
    JS_SetPropertyStr(ctx, out_obj, "timedOut", JS_NewInt32(ctx, timed_out));
    JS_SetPropertyStr(ctx, out_obj, "durationMs", JS_NewFloat64(ctx, dyn_test_now_ms() - t0));
    JS_SetPropertyStr(ctx, out_obj, "results", res_arr);
    return out_obj;
}

#endif
