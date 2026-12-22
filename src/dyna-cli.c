#include <stdlib.h>
#include <stdatomic.h>
#include "core/dyn-sat.h"
#include <stdio.h>
#include <stdarg.h>
#include <inttypes.h>
#include <string.h>
#include <limits.h>
#include <strings.h>
#include <assert.h>
#include <unistd.h>
#include <errno.h>
#include <dirent.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/stat.h>
#ifdef __APPLE__
extern int _NSGetExecutablePath(char* buf, uint32_t* size);
#endif
#include <time.h>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__linux__) || defined(__GLIBC__)
#include <malloc.h>
#elif defined(__FreeBSD__)
#include <malloc_np.h>
#endif

#include "cutils.h"
#include "dyna-libc.h"
#include "dyna-io.h"
#include "core/dyn-hash.h"
#include "core/dyn-errstr.h"
#include "core/dyn-importmap.h"
#include "dyna-compile.h"
extern _Atomic(int) js_live_worker_threads;
extern uint64_t js_std_exec_deadline_ms;
extern void js_std_apply_budgets(JSRuntime* rt);
extern void js_std_arm_exec_deadline(uint64_t timeout_ms);
extern void js_std_deadline_hold(int on);
#ifdef CONFIG_NATIVE_MODULES
#include "dyna-nat.h"
#include "core/dyn-pool.h"
#endif

static void eval_set_import_meta(JSContext* ctx, JSValueConst obj, BOOL is_main)
{
    if (js_module_set_import_meta(ctx, obj, TRUE, is_main) < 0) {
        JSValue exc = JS_GetException(ctx);
        JS_FreeValue(ctx, exc);
    }
}

static int script_has_await(const char* buf, size_t len)
{
    size_t i;
    for (i = 0; i + 5 <= len; i++) {
        if (buf[i] == 'a' && memcmp(buf + i, "await", 5) == 0)
            return 1;
    }
    return 0;
}

static int script_eval_flags(JSContext* ctx, const char* buf, size_t len,
    const char* filename, int eval_flags)
{
    JSValue v;

    if ((eval_flags & JS_EVAL_TYPE_MASK) != JS_EVAL_TYPE_GLOBAL || !script_has_await(buf, len))
        return eval_flags;
    v = JS_Eval(ctx, buf, len, filename, eval_flags | JS_EVAL_FLAG_COMPILE_ONLY);
    if (!JS_IsException(v)) {
        JS_FreeValue(ctx, v);
        return eval_flags;
    }
    JS_FreeValue(ctx, JS_GetException(ctx));
    v = JS_Eval(ctx, buf, len, filename,
        eval_flags | JS_EVAL_FLAG_ASYNC | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(v)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return eval_flags;
    }
    JS_FreeValue(ctx, v);
    return eval_flags | JS_EVAL_FLAG_ASYNC;
}

static int eval_buf(JSContext* ctx, const void* buf, size_t buf_len,
    const char* filename, int eval_flags)
{
    JSValue val;
    int ret;

    if ((eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_MODULE) {
        val = JS_Eval(ctx, buf, buf_len, filename,
            eval_flags | JS_EVAL_FLAG_COMPILE_ONLY);
        if (!JS_IsException(val)) {
            eval_set_import_meta(ctx, val, TRUE);
            val = JS_EvalFunction(ctx, val);
        }
        val = js_std_await(ctx, val);
    } else {
        val = JS_Eval(ctx, buf, buf_len, filename, eval_flags);
        if (eval_flags & JS_EVAL_FLAG_ASYNC)
            val = js_std_await(ctx, val);
    }
    if (JS_IsException(val)) {
        js_std_dump_error(ctx);
        ret = -1;
    } else {
        ret = 0;
    }
    JS_FreeValue(ctx, val);
    return ret;
}

#define QBC_MAGIC 0x33434251u
#define QBC_DIGEST 32
#define QBC_MAX_AGE_S (30 * 24 * 3600)

typedef struct QbcHeader {
    uint32_t magic;
    uint32_t reserved;
    uint64_t blob_len;
    uint8_t source_sha[QBC_DIGEST];
} QbcHeader;

static uint64_t fnv1a64(const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    uint64_t h = 0xcbf29ce484222325ULL;
    size_t i;
    for (i = 0; i < len; i++)
        h = (h ^ p[i]) * 0x100000001b3ULL;
    return h;
}

static uint64_t fnv1a64_update(uint64_t h, const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    size_t i;
    for (i = 0; i < len; i++)
        h = (h ^ p[i]) * 0x100000001b3ULL;
    return h;
}

static uint64_t dyna_opcode_table_sig(void)
{
    static const struct {
        const char *name, *fmt;
        int size, pop, push;
    } tab[] = {
#define DEF(id, size, n_pop, n_push, f) { #id, #f, size, n_pop, n_push },
#include "dyna-opcode.h"
#undef DEF
#define DEF2(id, size, n_pop, n_push, f) { "ext:" #id, #f, size, n_pop, n_push },
#include "dyna-opcode2.h"
#undef DEF2
    };
    uint64_t h = fnv1a64_update(0xcbf29ce484222325ULL, "optab1", 6);
    char row[160];
    size_t i, n;
    for (i = 0; i < sizeof(tab) / sizeof(tab[0]); i++) {
        n = (size_t)snprintf(row, sizeof(row), "%s|%s|%d|%d|%d",
            tab[i].name, tab[i].fmt, tab[i].size,
            tab[i].pop, tab[i].push);
        h = fnv1a64_update(h, row, n);
    }
    return fnv1a64_update(h, &i, sizeof(i));
}

static int bytecode_cache_engine_stat(struct stat* st)
{
#ifdef __APPLE__
    char path[PATH_MAX];
    uint32_t cap = sizeof(path);
    return _NSGetExecutablePath(path, &cap) ? -1 : stat(path, st);
#else
    return stat("/proc/self/exe", st);
#endif
}

static int bytecode_cache_cfg_hash(uint64_t* out)
{
    uint64_t h = fnv1a64(CONFIG_VERSION, strlen(CONFIG_VERSION));
    uint64_t sig = dyna_opcode_table_sig(), build[3];
    struct stat st;
    if (bytecode_cache_engine_stat(&st))
        return -1;
    build[0] = (uint64_t)st.st_size;
    build[1] = (uint64_t)st.st_mtime;
    build[2] = (uint64_t)st.st_ino;
    h = fnv1a64_update(h, &sig, sizeof(sig));
    *out = fnv1a64_update(h, build, sizeof(build));
    return 0;
}

static BOOL bytecode_cache_enabled(void)
{
    const char* e = getenv("DYNAJS_BYTECODE_CACHE");
    return e && e[0] && e[0] != '0';
}

static int bytecode_cache_dir(char* out, size_t cap)
{
    static const char* const part[] = { "", "/dynajs", "/qbc" };
    const char* base = getenv("XDG_CACHE_HOME");
    const char* tail = "";
    struct stat st;
    size_t i, len;
    int n;

    if (!base || base[0] != '/') {
        base = getenv("HOME");
        tail = "/.cache";
        if (!base || base[0] != '/')
            return -1;
    }
    n = snprintf(out, cap, "%s%s", base, tail);
    if (n < 0 || (size_t)n >= cap)
        return -1;
    len = (size_t)n;
    for (i = 0; i < sizeof(part) / sizeof(part[0]); i++) {
        n = snprintf(out + len, cap - len, "%s", part[i]);
        if (n < 0 || (size_t)n >= cap - len)
            return -1;
        len += (size_t)n;
        if (mkdir(out, 0700) < 0 && errno != EEXIST)
            return -1;
    }
    if (lstat(out, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & (S_IRWXG | S_IRWXO)))
        return -1;
    return 0;
}

static char* bytecode_cache_path(const char* filename, int eval_flags)
{
    char dir[PATH_MAX], real[PATH_MAX];
    uint8_t digest[QBC_DIGEST];
    uint8_t* key;
    uint64_t cfg;
    uint32_t flags = (uint32_t)eval_flags;
    size_t name_len = strlen(filename) + 1, real_len, key_len, cap, len, i;
    char* p;

    if (!realpath(filename, real) || bytecode_cache_dir(dir, sizeof(dir)) < 0)
        return NULL;
    real_len = strlen(real);
    if (bytecode_cache_cfg_hash(&cfg))
        return NULL;
    key_len = sizeof(cfg) + sizeof(flags) + name_len + real_len;
    key = malloc(key_len);
    if (!key)
        return NULL;
    memcpy(key, &cfg, sizeof(cfg));
    memcpy(key + sizeof(cfg), &flags, sizeof(flags));
    memcpy(key + sizeof(cfg) + sizeof(flags), filename, name_len);
    memcpy(key + sizeof(cfg) + sizeof(flags) + name_len, real, real_len);
    dyn_sha256(key, key_len, digest);
    free(key);
    cap = strlen(dir) + 2 * QBC_DIGEST + sizeof("/.qbc");
    p = malloc(cap);
    if (!p)
        return NULL;
    len = (size_t)snprintf(p, cap, "%s/", dir);
    for (i = 0; i < QBC_DIGEST; i++)
        len = dyn_snp_adv(len, cap, snprintf(p + len, cap - len, "%02x", digest[i]));
    snprintf(p + len, cap - len, ".qbc");
    return p;
}

static int bytecode_cache_load(JSContext* ctx, const char* path,
    const uint8_t* source_sha, JSValue* pobj)
{
    FILE* f;
    struct stat st;
    QbcHeader h;
    uint8_t* blob;
    JSValue obj;
    int fd, ret = 0;

    fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return 0;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & (S_IWGRP | S_IWOTH))) {
        close(fd);
        return 0;
    }
    f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        return 0;
    }
    if (fread(&h, 1, sizeof(h), f) == sizeof(h) && h.magic == QBC_MAGIC && memcmp(h.source_sha, source_sha, QBC_DIGEST) == 0 && h.blob_len > 0 && h.blob_len <= (uint64_t)INT32_MAX) {
        blob = malloc(h.blob_len);
        if (blob) {
            if (fread(blob, 1, h.blob_len, f) == h.blob_len) {
                obj = JS_ReadObject(ctx, blob, h.blob_len, JS_READ_OBJ_BYTECODE);
                if (JS_IsException(obj)) {
                    JS_FreeValue(ctx, JS_GetException(ctx));
                } else {
                    *pobj = obj;
                    ret = 1;
                }
            }
            free(blob);
        }
    }
    fclose(f);
    return ret;
}

static int bytecode_cache_name(const char* name, long* pid)
{
    size_t i;
    char* end;

    for (i = 0; i < 2 * QBC_DIGEST; i++)
        if (!(name[i] >= '0' && name[i] <= '9') && !(name[i] >= 'a' && name[i] <= 'f'))
            return 0;
    name += i;
    if (strncmp(name, ".qbc", 4))
        return 0;
    name += 4;
    *pid = 0;
    if (!*name)
        return 1;
    if (name[0] != '.' || name[1] < '1' || name[1] > '9')
        return 0;
    errno = 0;
    *pid = strtol(name + 1, &end, 10);
    return !*end && !errno && *pid <= INT_MAX;
}

static void bytecode_cache_sweep(const char* path)
{
    char dir[PATH_MAX];
    const char* slash = strrchr(path, '/');
    time_t cutoff = time(NULL) - QBC_MAX_AGE_S;
    int dfd;
    struct dirent* e;
    struct stat st;
    long pid;
    DIR* d;
    int n;

    if (!slash)
        return;
    n = snprintf(dir, sizeof(dir), "%.*s", (int)(slash - path), path);
    if (n < 0 || (size_t)n >= sizeof(dir) || !(d = opendir(dir)))
        return;
    dfd = dirfd(d);
    if (dfd < 0) {
        closedir(d);
        return;
    }
    while ((e = readdir(d)) != NULL) {
        if (!bytecode_cache_name(e->d_name, &pid))
            continue;
        if (!(pid && kill((pid_t)pid, 0) < 0 && errno == ESRCH)
            && (fstatat(dfd, e->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0 || st.st_mtime >= cutoff))
            continue;
        unlinkat(dfd, e->d_name, 0);
    }
    closedir(d);
}

static void bytecode_cache_store(const char* path, const uint8_t* source_sha,
    const uint8_t* blob, size_t blob_len)
{
    char tmp[PATH_MAX];
    int fd, n, bad;
    FILE* f;
    QbcHeader h;

    n = snprintf(tmp, sizeof(tmp), "%s.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp))
        return;
    fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return;
    f = fdopen(fd, "wb");
    if (!f) {
        close(fd);
        remove(tmp);
        return;
    }
    h.magic = QBC_MAGIC;
    h.reserved = 0;
    h.blob_len = blob_len;
    memcpy(h.source_sha, source_sha, QBC_DIGEST);
    bad = fwrite(&h, 1, sizeof(h), f) != sizeof(h) || fwrite(blob, 1, blob_len, f) != blob_len;
    bad |= fclose(f) != 0;
    if (bad || rename(tmp, path) != 0)
        remove(tmp);
    bytecode_cache_sweep(path);
}

static int eval_buf_cached(JSContext* ctx, const void* buf, size_t buf_len,
    const char* filename, int eval_flags)
{
    int is_module = (eval_flags & JS_EVAL_TYPE_MASK) == JS_EVAL_TYPE_MODULE;
    char* path;
    uint8_t source_sha[QBC_DIGEST];
    JSValue obj = JS_UNDEFINED, val;
    int ret;

    if (!bytecode_cache_enabled())
        return eval_buf(ctx, buf, buf_len, filename, eval_flags);

    path = bytecode_cache_path(filename, eval_flags);
    dyn_sha256(buf, buf_len, source_sha);

    if (path && bytecode_cache_load(ctx, path, source_sha, &obj)) {
        if (is_module) {
            if (JS_ResolveModule(ctx, obj) < 0) {
                JS_FreeValue(ctx, obj);
                free(path);
                js_std_dump_error(ctx);
                return -1;
            }
            eval_set_import_meta(ctx, obj, TRUE);
        }
    } else {
        obj = JS_Eval(ctx, buf, buf_len, filename,
            eval_flags | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(obj)) {
            free(path);
            js_std_dump_error(ctx);
            return -1;
        }
        if (path) {
            size_t blob_len;
            uint8_t* blob = JS_WriteObject(ctx, &blob_len, obj,
                JS_WRITE_OBJ_BYTECODE);
            if (blob) {
                bytecode_cache_store(path, source_sha, blob, blob_len);
                js_free(ctx, blob);
            }
        }
        if (is_module)
            eval_set_import_meta(ctx, obj, TRUE);
    }
    free(path);

    val = JS_EvalFunction(ctx, obj);
    if (is_module || (eval_flags & JS_EVAL_FLAG_ASYNC))
        val = js_std_await(ctx, val);
    if (JS_IsException(val)) {
        js_std_dump_error(ctx);
        ret = -1;
    } else {
        ret = 0;
    }
    JS_FreeValue(ctx, val);
    return ret;
}

static int eval_file(JSContext* ctx, const char* filename, int module,
    DynaLockfile* lockfile)
{
    dyn_iobuf_t src;
    int ret, eval_flags;
    const uint8_t* buf;
    size_t buf_len;

    if (dyn_io_read_buf(filename, &src, DYN_SLURP_NUL, DYN_MAX_INPUT) < 0) {
        perror(filename);
        exit(1);
    }
    buf = dyn_iobuf_rdata(&src);
    buf_len = dyn_iobuf_rlen(&src);

    if (lockfile) {
        char lerr[512] = { 0 };
        if (dyna_lockfile_check_or_record(lockfile, filename, buf, buf_len,
                lerr, sizeof(lerr))
            < 0) {
            fprintf(stderr, "dyna: lockfile: %s\n", lerr);
            dyn_iobuf_free(&src);
            return -1;
        }
    }

    if (module < 0) {
        module = (has_suffix(filename, ".mjs") || JS_DetectModule((const char*)buf, buf_len));
    }
    if (module) {
        eval_flags = JS_EVAL_TYPE_MODULE;
    } else {
        eval_flags = JS_EVAL_TYPE_GLOBAL;
    }
    eval_flags = script_eval_flags(ctx, (const char*)buf, buf_len, filename, eval_flags);
    ret = eval_buf_cached(ctx, buf, buf_len, filename, eval_flags);
    dyn_iobuf_free(&src);
    return ret;
}

#ifdef CONFIG_NATIVE_MODULES
static uint64_t cli_native_limit = 0;
#endif

#include "dyna-stredit.inc.c"

static JSContext* JS_NewCustomContext(JSRuntime* rt)
{
    JSContext* ctx;
    js_std_deadline_hold(1);
    ctx = JS_NewContext(rt);
    if (!ctx) {
        js_std_deadline_hold(0);
        return NULL;
    }
#ifdef CONFIG_NATIVE_MODULES
    if (js_nat_init_all(ctx) < 0) {
        js_std_dump_error(ctx);
        JS_FreeContext(ctx);
        js_std_deadline_hold(0);
        return NULL;
    }
#endif
    js_std_deadline_hold(0);
    return ctx;
}

static int cli_no_prototypes = 0;
#ifdef CONFIG_NATIVE_MODULE_FFI
extern int dyn_ffi_allow_unsafe;
#endif

static int no_prototypes_env(void)
{
    const char* v = getenv("DYNAJS_NO_PROTOTYPES");
    if (!v || !*v)
        return 0;
    return !(strcmp(v, "0") == 0 || strcasecmp(v, "false") == 0 || strcasecmp(v, "no") == 0);
}

#if defined(__APPLE__)
#define MALLOC_OVERHEAD 0
#else
#define MALLOC_OVERHEAD 8
#endif


#define PROG_NAME "dynajs"

typedef struct CliLoaderOpaque {
    const dyn_importmap_t* import_map;
    DynaLockfile* lockfile;
} CliLoaderOpaque;

static char* cli_importmap_normalize(JSContext* ctx, const char* base_name,
                                     const char* name, void* opaque)
{
    const CliLoaderOpaque* lo = (const CliLoaderOpaque*)opaque;
    const dyn_importmap_t* map = lo ? lo->import_map : NULL;
    char base_abs[PATH_MAX * 2];
    const char* use_base = base_name;
    if (!map)
        return js_strdup(ctx, name);
    if (base_name && base_name[0] && base_name[0] != '/' && strncmp(base_name, "file://", 7) != 0) {
        if (realpath(base_name, base_abs)) {
            use_base = base_abs;
        } else {
            char cwd[PATH_MAX];
            if (getcwd(cwd, sizeof(cwd))) {
                size_t cl = strlen(cwd);
                size_t bl = strlen(base_name);
                if (cl + 1u + bl < sizeof(base_abs)) {
                    memcpy(base_abs, cwd, cl);
                    base_abs[cl] = '/';
                    memcpy(base_abs + cl + 1u, base_name, bl + 1u);
                    use_base = base_abs;
                }
            }
        }
    }
    char* resolved = NULL;
    char err[256] = { 0 };
    int rc = dyn_importmap_resolve(map, use_base, name, &resolved, err, sizeof(err));
    if (rc != IMAP_OK) {
        JS_ThrowTypeError(ctx, "import map: %s", err[0] ? err : "failed to resolve module specifier");
        return NULL;
    }
    char* dup = js_strdup(ctx, resolved);
    free(resolved);
    return dup;
}

static int cli_json_module_init(JSContext* ctx, JSModuleDef* m)
{
    JSValue val = JS_GetModulePrivateValue(ctx, m);
    JS_SetModuleExport(ctx, m, "default", val);
    return 0;
}

static JSModuleDef* cli_create_json_module(JSContext* ctx,
    const char* module_name, JSValue val)
{
    JSModuleDef* m = JS_NewCModule(ctx, module_name, cli_json_module_init);
    if (!m) {
        JS_FreeValue(ctx, val);
        return NULL;
    }
    if (JS_AddModuleExport(ctx, m, "default") < 0) {
        JS_FreeValue(ctx, val);
        return NULL;
    }
    JS_SetModulePrivateValue(ctx, m, val);
    return m;
}

static JSModuleDef* cli_module_loader(JSContext* ctx, const char* module_name,
    void* opaque, JSValueConst attributes)
{
    CliLoaderOpaque* lo = (CliLoaderOpaque*)opaque;
    dyn_iobuf_t src;
    char lerr[512] = { 0 };
    int res;
    JSValue func_val;
    JSModuleDef* m;

    if (!lo || !lo->lockfile)
        return js_module_loader(ctx, module_name, NULL, attributes);

    if (has_suffix(module_name, ".so")) {
        JS_ThrowReferenceError(ctx,
            "lockfile: native module '%s' is not allowed under --lockfile",
            module_name);
        return NULL;
    }

    if (dyn_io_read_buf(module_name, &src, DYN_SLURP_NUL, DYN_MAX_INPUT) < 0) {
        JS_ThrowReferenceError(ctx, "could not load module filename '%s'", module_name);
        return NULL;
    }
    if (dyna_lockfile_check_or_record(lo->lockfile, module_name,
            dyn_iobuf_rdata(&src), dyn_iobuf_rlen(&src), lerr, sizeof(lerr))
        < 0) {
        dyn_iobuf_free(&src);
        JS_ThrowReferenceError(ctx, "lockfile: %s", lerr);
        return NULL;
    }
    res = js_module_test_json(ctx, attributes);
    if (res < 0) {
        dyn_iobuf_free(&src);
        return NULL;
    }
    if (has_suffix(module_name, ".json") || res > 0) {
        int flags = (res == 2) ? JS_PARSE_JSON_EXT : 0;
        JSValue val = JS_ParseJSON2(ctx, (const char*)dyn_iobuf_rdata(&src),
            dyn_iobuf_rlen(&src), module_name, flags);
        dyn_iobuf_free(&src);
        if (JS_IsException(val))
            return NULL;
        return cli_create_json_module(ctx, module_name, val);
    }
    func_val = JS_Eval(ctx, (const char*)dyn_iobuf_rdata(&src),
        dyn_iobuf_rlen(&src), module_name,
        JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    dyn_iobuf_free(&src);
    if (JS_IsException(func_val))
        return NULL;
    if (js_module_set_import_meta(ctx, func_val, TRUE, FALSE) < 0)
        JS_FreeValue(ctx, JS_GetException(ctx));
    m = (JSModuleDef*)JS_VALUE_GET_PTR(func_val);
    JS_FreeValue(ctx, func_val);
    return m;
}

static dyn_importmap_t* cli_load_importmap(const char* path, char* err, size_t err_cap)
{
    FILE* f = fopen(path, "rb");
    if (!f) {
        snprintf(err, err_cap, "cannot open '%s'", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        snprintf(err, err_cap, "cannot seek '%s'", path);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0 || sz > 16 * 1024 * 1024) {
        fclose(f);
        snprintf(err, err_cap, "import map '%s' too large or unreadable", path);
        return NULL;
    }
    rewind(f);
    char* buf = (char*)malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(f);
        snprintf(err, err_cap, "out of memory reading '%s'", path);
        return NULL;
    }
    size_t got = (sz > 0) ? fread(buf, 1, (size_t)sz, f) : 0u;
    fclose(f);
    buf[got] = '\0';

    char abs_buf[PATH_MAX];
    const char* resolved_path = realpath(path, abs_buf) ? abs_buf : path;
    const char* sl = strrchr(resolved_path, '/');
    char dir_buf[PATH_MAX];
    if (sl) {
        size_t dlen = (size_t)(sl - resolved_path + 1);
        if (dlen >= sizeof(dir_buf)) dlen = sizeof(dir_buf) - 1u;
        memcpy(dir_buf, resolved_path, dlen);
        dir_buf[dlen] = '\0';
    } else {
        dir_buf[0] = '\0';
    }
    dyn_importmap_t* map = dyn_importmap_parse(buf, got, dir_buf, err, err_cap);
    free(buf);
    return map;
}

static JSValue cli_compile_source(JSContext* ctx, const char* src,
    size_t len, const char* filename, int eval_flags)
{
    return JS_Eval(ctx, src, len, filename, eval_flags);
}

static int cli_run_bundle(const DynaBundle* bundle, int argc, char** argv)
{
    JSRuntime* rt;
    JSContext* ctx;
    const DynaBundleMod* entry;
    JSValue obj;
    JSValue val;
    int fail_rc = 1;

    rt = JS_NewRuntime();
    if (!rt) {
        fprintf(stderr, "dyna: cannot allocate JS runtime\n");
        return 2;
    }
    if (no_prototypes_env())
        JS_SetNoPrototypeExtensions(1);
    js_std_apply_budgets(rt);
    js_std_set_worker_new_context_func(JS_NewCustomContext);
    js_std_init_handlers(rt);
    ctx = JS_NewCustomContext(rt);
    if (!ctx) {
        fprintf(stderr, "dyna: cannot allocate JS context\n");
        js_std_free_handlers(rt);
        JS_FreeRuntime(rt);
        return 2;
    }

    JS_SetModuleLoaderFunc2(rt, dyna_bundle_module_normalize,
        dyna_bundle_module_loader, js_module_check_attributes,
        DYN_UNCONST(bundle));
    JS_SetHostPromiseRejectionTracker(rt, js_std_promise_rejection_tracker, NULL);

    js_std_deadline_hold(1);
    if (js_std_add_helpers(ctx, argc, argv) < 0) {
        js_std_deadline_hold(0);
        if (JS_HasException(ctx))
            js_std_dump_error(ctx);
        fprintf(stderr, "dyna: cannot install the globals\n");
        goto fail;
    }
    js_std_deadline_hold(0);

    entry = &bundle->mods[bundle->entry_idx];
    obj = JS_ReadObject(ctx, entry->bc, entry->bc_len, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(obj)) {
        js_std_dump_error(ctx);
        goto fail;
    }
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_MODULE) {
        if (JS_ResolveModule(ctx, obj) < 0) {
            JS_FreeValue(ctx, obj);
            js_std_dump_error(ctx);
            goto fail;
        }
        if (js_module_set_import_meta(ctx, obj, FALSE, TRUE) < 0)
            JS_FreeValue(ctx, JS_GetException(ctx));
        val = JS_EvalFunction(ctx, obj);
        val = js_std_await(ctx, val);
    } else {
        val = JS_EvalFunction(ctx, obj);
        if ((int)JS_PromiseState(ctx, val) >= 0)
            val = js_std_await(ctx, val);
    }
    if (JS_IsException(val)) {
        js_std_dump_error(ctx);
        JS_FreeValue(ctx, val);
        goto fail;
    }
    JS_FreeValue(ctx, val);
    if (js_std_loop(ctx))
        goto fail;

    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return 0;

fail:
    if (!js_std_exec_deadline_ms && dyn_pool_shared_backlog())
        js_px_exit(fail_rc);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, TRUE);
    JS_FreeRuntime(rt);
    return fail_rc;
}

static int cli_default_compile_out(const char* entry_path, char* out, size_t cap)
{
    const char* base = strrchr(entry_path, '/');
    size_t len;
    base = base ? base + 1 : entry_path;
    len = strlen(base);
    if (len > 4u && strcmp(base + len - 4u, ".mjs") == 0)
        len -= 4u;
    else if (len > 3u && strcmp(base + len - 3u, ".js") == 0)
        len -= 3u;
    if (len == 0u || len >= cap)
        return -1;
    memcpy(out, base, len);
    out[len] = '\0';
    return 0;
}

static int cli_cmd_compile(int argc, char** argv, const char* self_exe)
{
    const char* out_path = NULL;
    const char* entry_path = NULL;
    const char* runtime_path = NULL;
    int use_core = 0;
    const char** asset_specs = NULL;
    size_t asset_count = 0;
    size_t asset_cap = 0;
    char default_out[PATH_MAX];
    char core_exe[PATH_MAX];
    dyn_importmap_t* import_map = NULL;
    int i;
    JSRuntime* rt = NULL;
    JSContext* ctx = NULL;
    char cerr[512] = { 0 };
    DynaCompileOpts opts = { 0 };
    int rc = 2;

    for (i = 0; i < argc; i++) {
        const char* a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            printf("usage: " PROG_NAME " compile [--import-map FILE] [--asset [NAME=]PATH]... [--core | --runtime PATH] [-o OUT] <entry.js>\n");
            rc = 0;
            goto cleanup;
        }
        if (strcmp(a, "-o") == 0 || strcmp(a, "--output") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "dyna compile: %s expects an output path\n", a);
                goto cleanup;
            }
            out_path = argv[++i];
            continue;
        }
        if (strncmp(a, "-o", 2) == 0 && a[2] != '\0') {
            out_path = a + 2;
            continue;
        }
        if (strncmp(a, "--output=", 9) == 0) {
            out_path = a + 9;
            continue;
        }
        if (strcmp(a, "--core") == 0) {
            use_core = 1;
            continue;
        }
        if (strcmp(a, "--runtime") == 0 || strncmp(a, "--runtime=", 10) == 0) {
            const char* rp = (a[9] == '=') ? a + 10 : NULL;
            if (!rp) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "dyna compile: --runtime expects an executable path\n");
                    goto cleanup;
                }
                rp = argv[++i];
            }
            runtime_path = rp;
            continue;
        }
        if (strcmp(a, "--asset") == 0 || strncmp(a, "--asset=", 8) == 0) {
            const char* sp = (a[7] == '=') ? a + 8 : NULL;
            if (!sp) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "dyna compile: --asset expects a path or name=path\n");
                    goto cleanup;
                }
                sp = argv[++i];
            }
            if (asset_count == asset_cap) {
                size_t ncap = asset_cap ? asset_cap * 2u : 8u;
                const char** na = (const char**)realloc(asset_specs, ncap * sizeof(*na));
                if (!na) {
                    fprintf(stderr, "dyna compile: out of memory\n");
                    goto cleanup;
                }
                asset_specs = na;
                asset_cap = ncap;
            }
            asset_specs[asset_count++] = sp;
            continue;
        }
        if (strcmp(a, "--import-map") == 0 || strncmp(a, "--import-map=", 13) == 0) {
            const char* mp = (a[12] == '=') ? a + 13 : NULL;
            char ierr[256] = { 0 };
            dyn_importmap_t* m;
            if (!mp) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "dyna compile: --import-map expects a file path\n");
                    goto cleanup;
                }
                mp = argv[++i];
            }
            m = cli_load_importmap(mp, ierr, sizeof(ierr));
            if (!m) {
                fprintf(stderr, "dyna compile: --import-map %s: %s\n",
                    mp, ierr[0] ? ierr : "invalid import map");
                goto cleanup;
            }
            if (!import_map) {
                import_map = m;
            } else {
                if (dyn_importmap_merge(import_map, m) != IMAP_OK) {
                    fprintf(stderr, "dyna compile: --import-map %s: merge failed\n", mp);
                    dyn_importmap_free(m);
                    goto cleanup;
                }
                dyn_importmap_free(m);
            }
            continue;
        }
        if (strcmp(a, "--") == 0) {
            if (i + 1 < argc && !entry_path)
                entry_path = argv[++i];
            break;
        }
        if (a[0] == '-' && a[1] != '\0') {
            fprintf(stderr, "dyna compile: unknown option '%s'\n", a);
            goto cleanup;
        }
        if (!entry_path) {
            entry_path = a;
        } else {
            fprintf(stderr, "dyna compile: unexpected extra argument '%s'\n", a);
            goto cleanup;
        }
    }

    if (use_core && runtime_path) {
        fprintf(stderr, "dyna compile: --core and --runtime cannot be used together\n");
        goto cleanup;
    }
    if (!entry_path) {
        fprintf(stderr, "usage: " PROG_NAME " compile [--import-map FILE] [--asset [NAME=]PATH]... [--core | --runtime PATH] [-o OUT] <entry.js>\n");
        goto cleanup;
    }
    if (!out_path) {
        if (cli_default_compile_out(entry_path, default_out, sizeof(default_out)) < 0) {
            fprintf(stderr, "dyna compile: cannot derive output name from '%s'; pass -o OUT\n", entry_path);
            goto cleanup;
        }
        out_path = default_out;
    }
    if (use_core) {
        if (dyna_find_core_runtime(self_exe, core_exe, sizeof(core_exe)) < 0) {
            fprintf(stderr, "dyna compile: cannot locate dynajs-core runtime; build ./build.sh core or pass --runtime <path>\n");
            rc = 1;
            goto cleanup;
        }
        runtime_path = core_exe;
    }

    rt = JS_NewRuntime();
    if (!rt) {
        fprintf(stderr, "dyna compile: cannot allocate JS runtime\n");
        goto cleanup;
    }
    js_std_init_handlers(rt);
    ctx = JS_NewCustomContext(rt);
    if (!ctx) {
        fprintf(stderr, "dyna compile: cannot allocate JS context\n");
        goto cleanup;
    }

    opts.target_exe = runtime_path;
    opts.asset_specs = asset_specs;
    opts.asset_spec_count = asset_count;

    rc = dyna_compile_executable(ctx, self_exe, entry_path, out_path,
        import_map, &opts, cli_compile_source, cerr, sizeof(cerr));
    if (rc < 0) {
        fprintf(stderr, "dyna compile: %s\n", cerr[0] ? cerr : "compilation failed");
        rc = 1;
    } else {
        rc = 0;
    }

cleanup:
    if (rt) {
        js_std_free_handlers(rt);
        if (ctx)
            JS_FreeContext(ctx);
        JS_SetExitTeardown(rt, 1);
        JS_FreeRuntime(rt);
    }
    free(asset_specs);
    dyn_importmap_free(import_map);
    return rc;
}

static void help(int code)
{
    printf("DynaJS version " CONFIG_VERSION "\n"
           "usage: " PROG_NAME " [options] [file [args]]\n"
           "       " PROG_NAME " compile [--import-map FILE] [--asset [NAME=]PATH]... [--core | --runtime PATH] [-o OUT] <entry.js>\n"
           "-h  --help         list options\n"
           "-v  --version      print the version and exit\n"
           "-e  --eval EXPR    evaluate EXPR\n"
           "-i  --interactive  go to interactive mode\n"
           "-m  --module       load as ES6 module (default=autodetect)\n"
           "    --test-hooks   define the test-only globals gc(), evalScript(src, opts)\n"
           "                   and loadScript(path) (also in workers)\n"
           "    --no-unhandled-rejection  ignore unhandled promise rejections\n"
           "-n  --lines       run -e CODE once per record of each FILE (or stdin), no output\n"
           "-p  --print       like -n, then write $_ (the record, possibly changed)\n"
           "-0[OCT]           record separator: byte OCT in octal (-0 = NUL, default\n"
           "                  -012 = newline); above 0377 (-0777) one record per file\n"
           "-a                set $F = the record split on blanks (implies -n)\n"
           "-F SEP            set $F = the record split at the string SEP (implies -a)\n"
           "    --in-place[=EXT]  with -n/-p edit each FILE atomically (temp file,\n"
           "                  fsync, rename; mode kept; symlink: its target); EXT keeps\n"
           "                  the original as FILE+EXT. Not -i, which is the REPL.\n"
           "  stream edit: FILEs follow the options; per record $_ is the bytes\n"
           "  (UTF-8, each invalid byte = U+DC00+byte, written back exactly) with its\n"
           "  separator; $N counts records, $FILE is the operand, $write(...s) writes\n"
           "  to the output; null/undefined $_ writes nothing; exit 1 on error with\n"
           "  every file untouched that was not finished, 2 on bad usage\n"
           "    --ffi-allow-unsafe  let dyna:ffi forge pointers, bind raw addresses\n"
           "                     and open the process's own symbols\n"
           "    --no-prototypes  do not install the project-added Array/String/\n"
           "                     Number/Date/Function/Iterator prototype extensions\n"
           "                     (env: DYNAJS_NO_PROTOTYPES=1)\n"
           "    --timeout-ms N    stop the script after N ms (a native call still\n"
           "                      running after a grace period exits with 113)\n"
           "    --import-map FILE load a WHATWG HTML import map JSON file\n"
           "                      (may be repeated to merge multiple maps)\n"
           "    --lockfile FILE   verify SHA-256 of every loaded local module against FILE\n"
           "    --lockfile-write FILE  record SHA-256 of loaded local modules into FILE\n"
#ifdef CONFIG_NATIVE_MODULES
           "    --native-memory-limit N  cap native module memory at N bytes,\n"
           "                      process-wide; a script may lower it, never raise it\n"
           "    --io-threads N    IO worker threads, 0..256 (default and ceiling\n"
           "                      the usable cpus; 0 runs every offload inline)\n"
           "                      also caps the fork-join threads a native\n"
           "                      starts inside one call; 0 = serial\n"
#endif
        );
    exit(code);
}

static int cli_parse_bytes(const char* opt, const char* s, uint64_t* out)
{
    char* end;
    unsigned long long v;
    if (s[0] == '-') {
        fprintf(stderr, "dyna: --%s must be >= 0 bytes, got '%s'\n", opt, s);
        return -1;
    }
    if (s[0] < '0' || s[0] > '9') {
        fprintf(stderr, "dyna: --%s expects an integer number of bytes (no sign, exponent or suffix), got '%s'\n", opt, s);
        return -1;
    }
    errno = 0;
    v = strtoull(s, &end, 10);
    if (*end) {
        fprintf(stderr, "dyna: --%s expects an integer number of bytes (no sign, exponent or suffix), got '%s'\n", opt, s);
        return -1;
    }
    if (errno == ERANGE) {
        fprintf(stderr, "dyna: --%s is out of range (max %llu), got '%s'\n", opt, ULLONG_MAX, s);
        return -1;
    }
    *out = (uint64_t)v;
    return 0;
}


int main(int argc, char** argv)
{
    JSRuntime* rt;
    JSContext* ctx;
    int optind_local;
    char* expr = NULL;
    int interactive = 0;
    int module = -1;
    int dump_unhandled_promise_rejection = 1;
    SeOptions se = { .sepc = 10 };
    int fail_rc = 1;
    dyn_importmap_t* import_map = NULL;
    const char* lockfile_path = NULL;
    const char* lockfile_write_path = NULL;
    DynaLockfile* lockfile = NULL;
    CliLoaderOpaque loader_opaque = { 0 };

    {
        char self_exe[PATH_MAX];
        DynaBundle bundle;
        char berr[256] = { 0 };
        if (dyna_self_exe_path(argc > 0 ? argv[0] : NULL, self_exe, sizeof(self_exe)) == 0) {
            int brc = dyna_bundle_probe_exe(self_exe, &bundle, berr, sizeof(berr));
            if (brc < 0) {
                fprintf(stderr, "dyna: %s\n", berr[0] ? berr : "invalid standalone bundle");
                return 1;
            }
            if (brc > 0) {
                int rc;
                dyna_bundle_set_active(&bundle);
                rc = cli_run_bundle(&bundle, argc, argv);
                if (atomic_load_explicit(&js_live_worker_threads, memory_order_acquire) != 0)
                    js_px_exit(rc);
                dyna_bundle_set_active(NULL);
                dyna_bundle_free(&bundle);
                return rc;
            }
            if (argc >= 2 && strcmp(argv[1], "compile") == 0)
                return cli_cmd_compile(argc - 2, argv + 2, self_exe);
        }
    }

    optind_local = 1;
    while (optind_local < argc && *argv[optind_local] == '-') {
        char* arg = argv[optind_local] + 1;
        const char* longopt = "";
        if (!*arg)
            break;
        optind_local++;
        if (*arg == '-') {
            longopt = arg + 1;
            arg += strlen(arg);
            if (!*longopt)
                break;
        }
        for (; *arg || *longopt; longopt = "") {
            char opt = *arg;
            if (opt)
                arg++;
            if (opt == 'h' || opt == '?' || !strcmp(longopt, "help")) {
                help(0);
                continue;
            }
            if (opt == 'v' || !strcmp(longopt, "version")) {
                printf("DynaJS version " CONFIG_VERSION "\n");
                exit(0);
            }
            if (opt == 'e' || !strcmp(longopt, "eval")) {
                if (*arg) {
                    expr = arg;
                    break;
                }
                if (optind_local < argc) {
                    expr = argv[optind_local++];
                    break;
                }
                fprintf(stderr, "dyna: missing expression for -e\n");
                exit(2);
            }
            if (opt == 'i' || !strcmp(longopt, "interactive")) {
                interactive++;
                continue;
            }
            if (opt == 'm' || !strcmp(longopt, "module")) {
                module = 1;
                continue;
            }
            if (opt == 'n' || !strcmp(longopt, "lines")) {
                se.active = se.loop = 1;
                continue;
            }
            if (opt == 'p' || !strcmp(longopt, "print")) {
                se.active = se.loop = se.print = 1;
                continue;
            }
            if (opt == 'a') {
                se.active = se.loop = se.autosplit = 1;
                continue;
            }
            if (opt == 'F') {
                if (*arg) {
                    se.fsep = arg;
                } else if (optind_local < argc) {
                    se.fsep = argv[optind_local++];
                } else {
                    fprintf(stderr, "dyna: missing separator for -F\n");
                    exit(2);
                }
                if (!*se.fsep) {
                    fprintf(stderr, "dyna: -F needs a non-empty separator\n");
                    exit(2);
                }
                se.active = se.loop = se.autosplit = 1;
                break;
            }
            if (opt == '0') {
                char dg[4];
                size_t nd = 0;
                while (*arg >= '0' && *arg <= '7' && nd < 3)
                    dg[nd++] = *arg++;
                dg[nd] = 0;
                if (se_parse_record_sep(dg, &se.sepc) < 0)
                    exit(2);
                se.active = se.sep_given = 1;
                continue;
            }
            if (!strncmp(longopt, "in-place", 8) && (longopt[8] == 0 || longopt[8] == '=')) {
                se.active = se.inplace = 1;
                se.backup_ext = longopt[8] ? longopt + 9 : NULL;
                continue;
            }
            if (!strcmp(longopt, "test-hooks")) {
                js_std_test_hooks_enabled = 1;
                continue;
            }
            if (!strcmp(longopt, "no-unhandled-rejection")) {
                dump_unhandled_promise_rejection = 0;
                continue;
            }
#ifdef CONFIG_NATIVE_MODULE_FFI
            if (!strcmp(longopt, "ffi-allow-unsafe")) {
                dyn_ffi_allow_unsafe = 1;
                continue;
            }
#endif
            if (!strcmp(longopt, "no-prototypes")) {
                cli_no_prototypes = 1;
                continue;
            }
            if (!strcmp(longopt, "import-map") || !strncmp(longopt, "import-map=", 11)) {
                const char* mp = NULL;
                if (longopt[10] == '=') {
                    mp = longopt + 11;
                } else {
                    if (optind_local >= argc) {
                        fprintf(stderr, "dyna: --import-map expects a file path\n");
                        dyn_importmap_free(import_map);
                        exit(2);
                    }
                    mp = argv[optind_local++];
                }
                char ierr[256] = { 0 };
                dyn_importmap_t* m = cli_load_importmap(mp, ierr, sizeof(ierr));
                if (!m) {
                    fprintf(stderr, "dyna: --import-map %s: %s\n", mp, ierr[0] ? ierr : "invalid import map");
                    dyn_importmap_free(import_map);
                    exit(2);
                }
                if (!import_map) {
                    import_map = m;
                } else {
                    if (dyn_importmap_merge(import_map, m) != IMAP_OK) {
                        fprintf(stderr, "dyna: --import-map %s: merge failed\n", mp);
                        dyn_importmap_free(m);
                        dyn_importmap_free(import_map);
                        exit(2);
                    }
                    dyn_importmap_free(m);
                }
                continue;
            }
            if (!strcmp(longopt, "lockfile") || !strncmp(longopt, "lockfile=", 9)) {
                if (longopt[8] == '=') {
                    lockfile_path = longopt + 9;
                } else {
                    if (optind_local >= argc) {
                        fprintf(stderr, "dyna: --lockfile expects a file path\n");
                        dyn_importmap_free(import_map);
                        exit(2);
                    }
                    lockfile_path = argv[optind_local++];
                }
                continue;
            }
            if (!strcmp(longopt, "lockfile-write") || !strncmp(longopt, "lockfile-write=", 15)) {
                if (longopt[14] == '=') {
                    lockfile_write_path = longopt + 15;
                } else {
                    if (optind_local >= argc) {
                        fprintf(stderr, "dyna: --lockfile-write expects a file path\n");
                        dyn_importmap_free(import_map);
                        exit(2);
                    }
                    lockfile_write_path = argv[optind_local++];
                }
                continue;
            }
            if (!strcmp(longopt, "timeout-ms")) {
                char* end;
                long v;
                if (optind_local >= argc) {
                    fprintf(stderr, "dyna: --timeout-ms expects milliseconds\n");
                    exit(2);
                }
                errno = 0;
                v = strtol(argv[optind_local], &end, 10);
                if (errno || *end || end == argv[optind_local] || v < 1) {
                    fprintf(stderr,
                        "dyna: --timeout-ms must be a positive integer\n");
                    exit(2);
                }
                optind_local++;
                js_std_arm_exec_deadline((uint64_t)v);
                continue;
            }
#ifdef CONFIG_NATIVE_MODULES
            if (!strcmp(longopt, "native-memory-limit")) {
                uint64_t v;
                if (optind_local >= argc) {
                    fprintf(stderr,
                        "dyna: --native-memory-limit expects bytes\n");
                    exit(2);
                }
                if (cli_parse_bytes("native-memory-limit", argv[optind_local], &v) < 0)
                    exit(2);
                optind_local++;
                cli_native_limit = v;
                continue;
            }
#endif
#ifdef CONFIG_NATIVE_MODULES
            if (!strcmp(longopt, "io-threads")) {
                char* end;
                long v;
                if (optind_local >= argc) {
                    fprintf(stderr, "dyna: --io-threads expects a count\n");
                    exit(2);
                }
                errno = 0;
                v = strtol(argv[optind_local], &end, 10);
                if (errno || *end || end == argv[optind_local] || v < 0 || v > 256) {
                    fprintf(stderr,
                        "dyna: --io-threads must be 0..256 (0 = inline, no pool)\n");
                    exit(2);
                }
                optind_local++;
                dyn_pool_set_default_threads((unsigned)v);
                continue;
            }
#endif
            if (opt) {
                fprintf(stderr, "dyna: unknown option '-%c'\n", opt);
            } else {
                fprintf(stderr, "dyna: unknown option '--%s'\n", longopt);
            }
            help(2);
        }
    }

    if (se.active && (interactive || module > 0 || !expr || (!se.loop && (se.sep_given || se.inplace)))) {
        fprintf(stderr, "dyna: stream edit needs -n or -p (or -a/-F) with -e CODE, and no -i/-m; the in-place flag is --in-place\n");
        exit(2);
    }
    if (se.backup_ext && (strchr(se.backup_ext, '/') || strchr(se.backup_ext, '*'))) {
        fprintf(stderr, "dyna: --in-place=EXT is a plain suffix: no '/' or '*'\n");
        exit(2);
    }
    if (lockfile_path && lockfile_write_path) {
        fprintf(stderr, "dyna: --lockfile and --lockfile-write cannot be used together\n");
        dyn_importmap_free(import_map);
        exit(2);
    }
    if (lockfile_path || lockfile_write_path) {
        char lerr[512] = { 0 };
        const char* lp = lockfile_write_path ? lockfile_write_path : lockfile_path;
        lockfile = dyna_lockfile_new(lp, lockfile_write_path != NULL, lerr, sizeof(lerr));
        if (!lockfile) {
            fprintf(stderr, "dyna: lockfile: %s\n", lerr[0] ? lerr : "failed to initialize lockfile");
            dyn_importmap_free(import_map);
            exit(1);
        }
    }
    rt = JS_NewRuntime();
    if (!rt) {
        fprintf(stderr, "dyna: cannot allocate JS runtime\n");
        exit(2);
    }
    if (cli_no_prototypes || no_prototypes_env())
        JS_SetNoPrototypeExtensions(1);
    js_std_apply_budgets(rt);
#ifdef CONFIG_NATIVE_MODULES
    if (cli_native_limit)
        dyn_nat_set_limit(cli_native_limit);
#endif
    js_std_set_worker_new_context_func(JS_NewCustomContext);
    js_std_init_handlers(rt);
    ctx = JS_NewCustomContext(rt);
    if (!ctx) {
        fprintf(stderr, "dyna: cannot allocate JS context\n");
        exit(2);
    }

    loader_opaque.import_map = import_map;
    loader_opaque.lockfile = lockfile;
    JS_SetModuleLoaderFunc2(rt,
        import_map ? cli_importmap_normalize : NULL,
        lockfile ? cli_module_loader : js_module_loader,
        js_module_check_attributes,
        (import_map || lockfile) ? &loader_opaque : NULL);

    if (dump_unhandled_promise_rejection) {
        JS_SetHostPromiseRejectionTracker(rt, js_std_promise_rejection_tracker,
            NULL);
    }

    {
        js_std_deadline_hold(1);
        int globals_rc = js_std_add_helpers(ctx, argc - optind_local, argv + optind_local);
        js_std_deadline_hold(0);
        if (globals_rc < 0) {
            if (JS_HasException(ctx))
                js_std_dump_error(ctx);
            fprintf(stderr, "dyna: cannot install the globals\n");
            goto fail;
        }

        if (se.active) {
            int se_rc = se_run(ctx, &se, expr, argc - optind_local, argv + optind_local);
            if (se_rc) {
                fail_rc = se_rc;
                goto fail;
            }
        } else if (expr) {
            int eval_flags;
            if (module > 0) {
                eval_flags = JS_EVAL_TYPE_MODULE;
            } else {
                eval_flags = JS_EVAL_TYPE_GLOBAL;
            }
            eval_flags = script_eval_flags(ctx, expr, strlen(expr), "<cmdline>", eval_flags);
            if (eval_buf(ctx, expr, strlen(expr), "<cmdline>", eval_flags))
                goto fail;
        } else if (optind_local >= argc) {
            interactive = 1;
        } else {
            const char* filename;
            filename = argv[optind_local];
            if (eval_file(ctx, filename, module, lockfile))
                goto fail;
        }
        if (interactive) {
            JS_SetHostPromiseRejectionTracker(rt, NULL, NULL);
            if (dyna_repl_eval(ctx) < 0) {
                js_std_dump_error(ctx);
                goto fail;
            }
        }
        if (js_std_loop(ctx))
            goto fail;
        if (lockfile && lockfile_write_path) {
            char lerr[512] = { 0 };
            if (dyna_lockfile_save(lockfile, lerr, sizeof(lerr)) < 0) {
                fprintf(stderr, "dyna: lockfile: %s\n", lerr[0] ? lerr : "failed to write lockfile");
                goto fail;
            }
        }
    }

    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    dyna_lockfile_free(lockfile);
    dyn_importmap_free(import_map);

    return 0;
fail:
    if (!js_std_exec_deadline_ms && dyn_pool_shared_backlog())
        js_px_exit(fail_rc);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, TRUE);
    JS_FreeRuntime(rt);
    dyna_lockfile_free(lockfile);
    dyn_importmap_free(import_map);
    return fail_rc;
}
