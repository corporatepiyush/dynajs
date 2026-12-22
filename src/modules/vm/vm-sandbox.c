#include "dyna-nat.h"
#include "dyna-arg.h"
#include "vm-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_VM)

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <sys/resource.h>
#include <pthread.h>
#ifdef __linux__
#include <dirent.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#endif

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define SB_MAX_PATHS 256
#define SB_MAX_PORTS 256

typedef struct {
    char* paths[3][SB_MAX_PATHS];
    int npaths[3];
    int net;
    int ports[2][SB_MAX_PORTS];
    int nports[2];
    int no_subprocess, close_fds, no_new_privs, best_effort;
} SbPolicy;

enum { SB_READ, SB_WRITE, SB_EXEC };
enum { SB_NET_NONE, SB_NET_LOOPBACK, SB_NET_ALL, SB_NET_PORTS };

static void sb_free(SbPolicy* p)
{
    int k, i;
    for (k = 0; k < 3; k++)
        for (i = 0; i < p->npaths[k]; i++)
            free(p->paths[k][i]);
}

static int sb_main_thread(void)
{
#ifdef __APPLE__
    return pthread_main_np() != 0;
#else
    return syscall(SYS_gettid) == getpid();
#endif
}

static int sb_has_ctrl(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7f)
            return 1;
    }
    return 0;
}

// Canonical absolute path of an existing file or directory; symlinks are resolved so a rule names the real inode.
static int sb_path(JSContext* ctx, JSValueConst v, int kind, SbPolicy* p)
{
    size_t n;
    const char* s = JS_ToCStringLen(ctx, &n, v);
    char real[PATH_MAX];
    int rc = -1;
    if (!s)
        return -1;
    if (s[0] != '/' || n >= PATH_MAX || strlen(s) != n || sb_has_ctrl(s, n)) {
        JS_ThrowTypeError(ctx, "sandbox.restrict: paths must be absolute, control-free strings or Paths");
    } else if (!realpath(s, real)) {
        JS_ThrowRangeError(ctx, "sandbox.restrict: path does not exist: %s", s);
    } else if (sb_has_ctrl(real, strlen(real))) {
        JS_ThrowTypeError(ctx, "sandbox.restrict: resolved path contains a control character");
    } else if (p->npaths[kind] >= SB_MAX_PATHS) {
        JS_ThrowRangeError(ctx, "sandbox.restrict: at most %d paths per list", SB_MAX_PATHS);
    } else if (!(p->paths[kind][p->npaths[kind]] = strdup(real))) {
        JS_ThrowOutOfMemory(ctx);
    } else {
        p->npaths[kind]++;
        rc = 0;
    }
    JS_FreeCString(ctx, s);
    return rc;
}

static int sb_list(JSContext* ctx, JSValueConst opts, const char* key, int kind, SbPolicy* p)
{
    JSValue arr = JS_GetPropertyStr(ctx, opts, key);
    int64_t n, i;
    int rc = -1;
    if (JS_IsException(arr))
        return -1;
    if (JS_IsUndefined(arr))
        return 0;
    if (!JS_IsArray(ctx, arr) || dyn_js_len(ctx, arr, &n) < 0) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "sandbox.restrict: %s must be an array", key);
        goto out;
    }
    if (n > SB_MAX_PATHS) {
        JS_ThrowRangeError(ctx, "sandbox.restrict: at most %d paths per list", SB_MAX_PATHS);
        goto out;
    }
    for (i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        int bad;
        if (JS_IsException(e))
            goto out;
        bad = (!JS_IsString(e) && !dyn_value_is_path(e)) || sb_path(ctx, e, kind, p) < 0;
        if (bad && !JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "sandbox.restrict: %s entries must be strings or Paths", key);
        JS_FreeValue(ctx, e);
        if (bad)
            goto out;
    }
    rc = 0;
out:
    JS_FreeValue(ctx, arr);
    return rc;
}

static int sb_ports(JSContext* ctx, JSValueConst obj, const char* key, int slot, SbPolicy* p)
{
    JSValue arr = JS_GetPropertyStr(ctx, obj, key);
    int64_t n, i;
    int rc = -1;
    if (JS_IsException(arr))
        return -1;
    if (JS_IsUndefined(arr))
        return 0;
    if (!JS_IsArray(ctx, arr) || dyn_js_len(ctx, arr, &n) < 0 || n > SB_MAX_PORTS) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "sandbox.restrict: net.%s must be an array of at most %d ports", key, SB_MAX_PORTS);
        goto out;
    }
    for (i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        double d;
        if (JS_IsException(e))
            goto out;
        if (!JS_IsNumber(e) || JS_ToFloat64(ctx, &d, e) || !(d >= 1 && d <= 65535 && d == floor(d))) {
            JS_FreeValue(ctx, e);
            if (JS_HasException(ctx))
                goto out;
            JS_ThrowRangeError(ctx, "sandbox.restrict: a port must be an integer from 1 to 65535");
            goto out;
        }
        JS_FreeValue(ctx, e);
        p->ports[slot][p->nports[slot]++] = (int)d;
    }
    rc = 0;
out:
    JS_FreeValue(ctx, arr);
    return rc;
}

static int sb_bool(JSContext* ctx, JSValueConst opts, const char* key, int def, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    *out = def;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "sandbox.restrict: %s must be a boolean", key);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    return 0;
}

static int sb_net(JSContext* ctx, JSValueConst opts, SbPolicy* p)
{
    static const char* const keys[] = { "connectPorts", "bindPorts" };
    JSValue v = JS_GetPropertyStr(ctx, opts, "net");
    int rc = -1;
    p->net = SB_NET_NONE;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (JS_IsString(v)) {
        const char* s = JS_ToCString(ctx, v);
        if (!s)
            goto out;
        if (strcmp(s, "all") == 0)
            p->net = SB_NET_ALL;
        else if (strcmp(s, "loopback") == 0)
            p->net = SB_NET_LOOPBACK;
        else if (strcmp(s, "none") != 0) {
            JS_FreeCString(ctx, s);
            JS_ThrowRangeError(ctx, "sandbox.restrict: net must be \"all\", \"loopback\", \"none\" or a port policy");
            goto out;
        }
        JS_FreeCString(ctx, s);
        rc = 0;
    } else if (JS_IsObject(v)) {
        if (dyn_opts_strict(ctx, v, keys, countof(keys)) || sb_ports(ctx, v, "connectPorts", 0, p) || sb_ports(ctx, v, "bindPorts", 1, p))
            goto out;
        p->net = SB_NET_PORTS;
        rc = 0;
    } else
        JS_ThrowTypeError(ctx, "sandbox.restrict: net must be a string or an object");
out:
    JS_FreeValue(ctx, v);
    return rc;
}

static JSValue sb_fail(JSContext* ctx, int unsupported, const char* what)
{
    return vm_throw(ctx, unsupported ? "VM_SANDBOX_UNSUPPORTED" : "VM_SANDBOX_FAILED", what);
}

// Close-on-exec on every descriptor above 2: no child ever inherits one. The runtime's own descriptors stay open.
static void sb_cloexec_fds(void)
{
    long max = sysconf(_SC_OPEN_MAX), fd;
    if (max < 0 || max > 65536)
        max = 65536;
    for (fd = 3; fd < max; fd++) {
        int fl = fcntl((int)fd, F_GETFD);
        if (fl >= 0)
            fcntl((int)fd, F_SETFD, fl | FD_CLOEXEC);
    }
}

#ifdef __APPLE__
typedef int (*sb_init_fn)(const char* profile, uint64_t flags, char** errorbuf);
typedef void (*sb_free_fn)(char* errorbuf);

static int sb_apple_available(void)
{
    return dlsym(RTLD_DEFAULT, "sandbox_init") != NULL;
}

typedef struct {
    char* p;
    size_t len, cap;
    int bad;
} SbText;

static void sb_addf(SbText* t, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

// Appends formatted text; the length is probed first, so a long path can never be cut short.
static void sb_addf(SbText* t, const char* fmt, ...)
{
    va_list ap;
    int n;
    if (t->bad)
        return;
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        t->bad = 1;
        return;
    }
    if (t->len + (size_t)n + 1 > t->cap) {
        size_t nc = t->cap ? t->cap : 8192;
        char* np;
        while (t->len + (size_t)n + 1 > nc)
            nc *= 2;
        np = realloc(t->p, nc);
        if (!np) {
            t->bad = 1;
            return;
        }
        t->p = np;
        t->cap = nc;
    }
    va_start(ap, fmt);
    (void)vsnprintf(t->p + t->len, t->cap - t->len, fmt, ap);
    va_end(ap);
    t->len += (size_t)n;
}

// Appends an SBPL double-quoted string literal with backslash and quote escaped so a path cannot inject rules.
static void sb_add_quoted(SbText* t, const char* s)
{
    sb_addf(t, "\"");
    for (; *s && !t->bad; s++) {
        if (*s == '\\' || *s == '"')
            sb_addf(t, "\\%c", *s);
        else
            sb_addf(t, "%c", *s);
    }
    sb_addf(t, "\"");
}

// SBPL text for the policy: allow all, then deny and re-allow by subpath so the loader and system files work.
static char* sb_apple_profile(const SbPolicy* p)
{
    static const char* const sys[] = { "/usr/lib", "/usr/share", "/System", "/Library/Apple", "/private/var/db/dyld", "/private/var/db/timezone", "/dev" };
    SbText t = { NULL, 0, 0, 0 };
    int k, i;
    sb_addf(&t, "(version 1)\n(allow default)\n(deny file-write*)\n(deny file-read*)\n");
    for (i = 0; i < (int)countof(sys); i++)
        sb_addf(&t, "(allow file-read* (subpath \"%s\"))\n", sys[i]);
    sb_addf(&t, "(allow file-write* (literal \"/dev/null\") (literal \"/dev/dtracehelper\") (regex #\"^/dev/tty\") (regex #\"^/dev/fd/\"))\n");
    for (k = 0; k < 3; k++) {
        for (i = 0; i < p->npaths[k]; i++) {
            const char* path = p->paths[k][i];
            if (k == SB_WRITE)
                sb_addf(&t, "(allow file-read* file-write* (subpath ");
            else if (k == SB_EXEC)
                sb_addf(&t, "(allow file-read* process-exec* (subpath ");
            else
                sb_addf(&t, "(allow file-read* (subpath ");
            sb_add_quoted(&t, path);
            sb_addf(&t, "))\n");
        }
    }
    if (p->no_subprocess)
        sb_addf(&t, "(deny process-fork)\n(deny process-exec*)\n");
    if (p->net != SB_NET_ALL) {
        sb_addf(&t, "(deny network*)\n");
        if (p->net == SB_NET_LOOPBACK)
            sb_addf(&t, "(allow network* (remote ip \"localhost:*\") (local ip \"localhost:*\"))\n");
        for (i = 0; i < p->nports[0]; i++)
            sb_addf(&t, "(allow network-outbound (remote tcp \"*:%d\"))\n", p->ports[0][i]);
        for (i = 0; i < p->nports[1]; i++)
            sb_addf(&t, "(allow network-bind (local tcp \"*:%d\"))\n(allow network-inbound (local tcp \"*:%d\"))\n", p->ports[1][i], p->ports[1][i]);
    }
    if (t.bad) {
        free(t.p);
        return NULL;
    }
    return t.p;
}

static JSValue sb_apply(JSContext* ctx, SbPolicy* p)
{
    sb_init_fn init = (sb_init_fn)dlsym(RTLD_DEFAULT, "sandbox_init");
    sb_free_fn efree = (sb_free_fn)dlsym(RTLD_DEFAULT, "sandbox_free_error");
    char *profile, *err = NULL;
    int rc;
    if (!init)
        return sb_fail(ctx, 1, "Seatbelt (sandbox_init) is not available on this system");
    profile = sb_apple_profile(p);
    if (!profile)
        return JS_ThrowOutOfMemory(ctx);
    rc = init(profile, 0, &err);
    free(profile);
    if (rc != 0) {
        JSValue r = sb_fail(ctx, 0, err ? err : "sandbox_init failed");
        if (err && efree)
            efree(err);
        return r;
    }
    return JS_UNDEFINED;
}

static void sb_supported_fill(int* landlock, int* abi, int* seccomp, int* seatbelt)
{
    *landlock = 0;
    *abi = 0;
    *seccomp = 0;
    *seatbelt = sb_apple_available();
}
#endif

#ifdef __linux__
#define SB_LL_CREATE_RULESET 444
#define SB_LL_ADD_RULE 445
#define SB_LL_RESTRICT_SELF 446
#define SB_LL_VERSION_FLAG (1U << 0)
#define SB_LL_RULE_PATH 1
#define SB_LL_RULE_NET 2

struct sb_ll_attr {
    uint64_t fs, net, scoped;
};
struct sb_ll_path {
    uint64_t allowed;
    int32_t parent_fd;
} __attribute__((packed));
struct sb_ll_net {
    uint64_t allowed, port;
};

static int sb_ll_abi(void)
{
    long v = syscall(SB_LL_CREATE_RULESET, NULL, 0, SB_LL_VERSION_FLAG);
    return v < 0 ? 0 : (int)v;
}

static int sb_threads(void)
{
    DIR* d = opendir("/proc/self/task");
    struct dirent* e;
    int n = 0;
    if (!d)
        return -1;
    while ((e = readdir(d)))
        if (e->d_name[0] != '.')
            n++;
    closedir(d);
    return n;
}

static void sb_supported_fill(int* landlock, int* abi, int* seccomp, int* seatbelt)
{
    *abi = sb_ll_abi();
    *landlock = *abi > 0;
    *seccomp = prctl(PR_GET_SECCOMP) >= 0;
    *seatbelt = 0;
}

static uint64_t sb_ll_fs_mask(int abi)
{
    uint64_t m = (1ULL << 13) - 1;
    if (abi >= 2)
        m |= 1ULL << 13;
    if (abi >= 3)
        m |= 1ULL << 14;
    if (abi >= 5)
        m |= 1ULL << 15;
    return m;
}

static int sb_ll_add_path(int rs, const char* path, uint64_t access)
{
    struct sb_ll_path r;
    int fd = open(path, O_PATH | O_CLOEXEC);
    long rc;
    if (fd < 0)
        return -1;
    r.allowed = access;
    r.parent_fd = fd;
    rc = syscall(SB_LL_ADD_RULE, rs, SB_LL_RULE_PATH, &r, 0);
    close(fd);
    return rc < 0 ? -1 : 0;
}

static JSValue sb_landlock(JSContext* ctx, SbPolicy* p, int abi)
{
    uint64_t all = sb_ll_fs_mask(abi), rd = (1ULL << 2) | (1ULL << 3), wr, ex = (1ULL << 0) | rd;
    struct sb_ll_attr a = { all, 0, 0 };
    size_t asz = abi >= 6 ? sizeof a : abi >= 4 ? 16 : 8;
    int rs, k, i;
    wr = all & ~(1ULL << 0);
    if (abi >= 4 && p->net != SB_NET_ALL)
        a.net = 3;
    if (abi >= 6)
        a.scoped = 3;
    rs = (int)syscall(SB_LL_CREATE_RULESET, &a, asz, 0);
    if (rs < 0)
        return sb_fail(ctx, 0, "landlock_create_ruleset failed");
    for (k = 0; k < 3; k++)
        for (i = 0; i < p->npaths[k]; i++)
            if (sb_ll_add_path(rs, p->paths[k][i], k == SB_READ ? rd : k == SB_WRITE ? wr : ex) < 0) {
                close(rs);
                return sb_fail(ctx, 0, "landlock_add_rule failed for a path");
            }
    if (a.net) {
        for (k = 0; k < 2; k++)
            for (i = 0; i < p->nports[k]; i++) {
                struct sb_ll_net n = { k == 0 ? 2 : 1, (uint64_t)p->ports[k][i] };
                if (syscall(SB_LL_ADD_RULE, rs, SB_LL_RULE_NET, &n, 0) < 0) {
                    close(rs);
                    return sb_fail(ctx, 0, "landlock_add_rule failed for a port");
                }
            }
    }
    if (syscall(SB_LL_RESTRICT_SELF, rs, 0) < 0) {
        close(rs);
        return sb_fail(ctx, 0, "landlock_restrict_self failed");
    }
    close(rs);
    return JS_UNDEFINED;
}

#if defined(__x86_64__)
#define SB_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
#define SB_ARCH AUDIT_ARCH_AARCH64
#endif

#define SB_BPF_MAX 128
#define SB_NR_IO_URING_SETUP 425
#define SB_NR_IO_URING_ENTER 426
#define SB_NR_IO_URING_REGISTER 427

// Deny list answered with EPERM: ring I/O, kernel and namespace control and, with noSubprocess, process creation.
static JSValue sb_seccomp(JSContext* ctx, const SbPolicy* p)
{
#ifdef SB_ARCH
    struct sock_filter f[SB_BPF_MAX];
    struct sock_fprog prog;
    int n = 0, i;
    long deny[24];
    int nd = 0;
    int deny_net = p->net == SB_NET_NONE || p->net == SB_NET_LOOPBACK;
#define SB_I(code, jt, jf, k) (f[n++] = (struct sock_filter)BPF_JUMP(code, k, jt, jf))
#define SB_S(code, k) (f[n++] = (struct sock_filter)BPF_STMT(code, k))
    (void)deny_net;
    deny[nd++] = SB_NR_IO_URING_SETUP;
    deny[nd++] = SB_NR_IO_URING_ENTER;
    deny[nd++] = SB_NR_IO_URING_REGISTER;
#ifdef SYS_bpf
    deny[nd++] = SYS_bpf;
#endif
#ifdef SYS_userfaultfd
    deny[nd++] = SYS_userfaultfd;
#endif
#ifdef SYS_kexec_load
    deny[nd++] = SYS_kexec_load;
#endif
#ifdef SYS_init_module
    deny[nd++] = SYS_init_module;
#endif
#ifdef SYS_finit_module
    deny[nd++] = SYS_finit_module;
#endif
#ifdef SYS_delete_module
    deny[nd++] = SYS_delete_module;
#endif
#ifdef SYS_mount
    deny[nd++] = SYS_mount;
#endif
#ifdef SYS_umount2
    deny[nd++] = SYS_umount2;
#endif
#ifdef SYS_pivot_root
    deny[nd++] = SYS_pivot_root;
#endif
#ifdef SYS_setns
    deny[nd++] = SYS_setns;
#endif
#ifdef SYS_keyctl
    deny[nd++] = SYS_keyctl;
#endif
#ifdef SYS_process_vm_writev
    deny[nd++] = SYS_process_vm_writev;
#endif
    if (p->no_subprocess) {
#ifdef SYS_execve
        deny[nd++] = SYS_execve;
#endif
#ifdef SYS_execveat
        deny[nd++] = SYS_execveat;
#endif
#ifdef SYS_fork
        deny[nd++] = SYS_fork;
#endif
#ifdef SYS_vfork
        deny[nd++] = SYS_vfork;
#endif
#ifdef SYS_clone3
        deny[nd++] = SYS_clone3;
#endif
    }
    SB_S(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
    SB_I(BPF_JMP | BPF_JEQ | BPF_K, 1, 0, SB_ARCH);
    SB_S(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
    SB_S(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
#ifdef __x86_64__
    SB_I(BPF_JMP | BPF_JGE | BPF_K, 0, 1, 0x40000000U);
    SB_S(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
#endif
    for (i = 0; i < nd; i++) {
        SB_I(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, (uint32_t)deny[i]);
        SB_S(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
    }
    if (p->no_subprocess) {
        /* clone without CLONE_THREAD starts a process: refuse it, keep thread creation */
        SB_I(BPF_JMP | BPF_JEQ | BPF_K, 0, 4, (uint32_t)SYS_clone);
        SB_S(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]));
        SB_I(BPF_JMP | BPF_JSET | BPF_K, 1, 0, CLONE_THREAD);
        SB_S(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
        SB_S(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    }
    SB_S(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
    if (n > SB_BPF_MAX)
        return sb_fail(ctx, 0, "seccomp program is too large");
    prog.len = (unsigned short)n;
    prog.filter = f;
    if (syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &prog) < 0)
        return sb_fail(ctx, 0, "seccomp filter could not be installed on every thread");
    return JS_UNDEFINED;
#undef SB_I
#undef SB_S
#else
    (void)p;
    return sb_fail(ctx, 1, "seccomp filtering is not implemented for this architecture");
#endif
}

static JSValue sb_apply(JSContext* ctx, SbPolicy* p)
{
    int abi = sb_ll_abi();
    JSValue r;
    int threads = sb_threads();
    if (abi < 1) {
        if (!p->best_effort)
            return sb_fail(ctx, 1, "Landlock is not available (kernel older than 5.13 or disabled)");
    } else {
        if (threads != 1 && abi < 8 && !p->best_effort)
            return sb_fail(ctx, 1, "Landlock before ABI 8 restricts only the calling thread: restrict before any worker starts");
        if (p->net != SB_NET_ALL && abi < 4 && !p->best_effort)
            return sb_fail(ctx, 1, "Landlock ABI 4 (Linux 6.7) is needed to restrict TCP ports");
    }
    if (p->net == SB_NET_LOOPBACK && !p->best_effort)
        return sb_fail(ctx, 1, "Landlock cannot express loopback-only networking; use ports, \"none\", or bestEffort");
    if (p->no_new_privs && prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        return sb_fail(ctx, 0, "PR_SET_NO_NEW_PRIVS failed");
    if (abi >= 1) {
        r = sb_landlock(ctx, p, abi);
        if (JS_IsException(r))
            return r;
    }
    return sb_seccomp(ctx, p);
}
#endif

#if !defined(__APPLE__) && !defined(__linux__)
static JSValue sb_apply(JSContext* ctx, SbPolicy* p)
{
    (void)p;
    return sb_fail(ctx, 1, "no OS sandbox is implemented for this platform");
}

static void sb_supported_fill(int* landlock, int* abi, int* seccomp, int* seatbelt)
{
    *landlock = *abi = *seccomp = *seatbelt = 0;
}
#endif

JSValue vm_sandbox_supported(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int landlock, abi, seccomp, seatbelt;
    JSValue o = JS_NewObject(ctx);
    (void)this_val;
    (void)argc;
    (void)argv;
    if (JS_IsException(o))
        return o;
    sb_supported_fill(&landlock, &abi, &seccomp, &seatbelt);
    if (JS_DefinePropertyValueStr(ctx, o, "landlock", JS_NewBool(ctx, landlock), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "landlockAbi", JS_NewInt32(ctx, abi), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "seccomp", JS_NewBool(ctx, seccomp), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "seatbelt", JS_NewBool(ctx, seatbelt), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "rlimit", JS_TRUE, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

JSValue vm_sandbox_restrict(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "read", "write", "exec", "net", "noSubprocess", "closeExtraFds", "noNewPrivs", "bestEffort" };
    SbPolicy p;
    JSValue r = JS_EXCEPTION;
    (void)this_val;
    if (!sb_main_thread())
        return JS_ThrowTypeError(ctx, "sandbox.restrict: call it from the main thread, before any Worker starts");
    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "sandbox.restrict: policy must be an object");
    memset(&p, 0, sizeof p);
    if (dyn_opts_strict(ctx, argv[0], keys, countof(keys)) || sb_list(ctx, argv[0], "read", SB_READ, &p) || sb_list(ctx, argv[0], "write", SB_WRITE, &p)
        || sb_list(ctx, argv[0], "exec", SB_EXEC, &p) || sb_net(ctx, argv[0], &p) || sb_bool(ctx, argv[0], "noSubprocess", 1, &p.no_subprocess)
        || sb_bool(ctx, argv[0], "closeExtraFds", 1, &p.close_fds) || sb_bool(ctx, argv[0], "noNewPrivs", 1, &p.no_new_privs)
        || sb_bool(ctx, argv[0], "bestEffort", 0, &p.best_effort))
        goto out;
    if (p.close_fds)
        sb_cloexec_fds();
    r = sb_apply(ctx, &p);
out:
    sb_free(&p);
    return r;
}

#endif
