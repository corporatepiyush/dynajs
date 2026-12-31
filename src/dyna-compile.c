#include "dyna-compile.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <TargetConditionals.h>
extern int _NSGetExecutablePath(char* buf, uint32_t* size);
#endif

#include "cutils.h"
#include "dyna-io.h"
#include "dyna-libc.h"
#include "core/dyn-hash.h"

#define DYNA_BUN_MAGIC_V2 "DYNABUN2"
#define DYNA_BUN_MAGIC_V3 "DYNABUN3"
#define DYNA_EXE_MAGIC "DYNAEXE1"
#define DYNA_TRAILER_SIZE 56u
#define DYNA_BUN_MAX_MODS 65536u
#define DYNA_BUN_MAX_EDGES 262144u
#define DYNA_BUN_MAX_ASSETS 65536u
#define DYNA_BUN_MAX_ASSET_NAME 4096u
#define DYNA_BUN_MAX_ASSET_DEPTH 64u
#define DYNA_BUN_MAX_ASSET_SIZE (128u * 1024u * 1024u)
#define DYNA_BUN_MAX_PAYLOAD (256u * 1024u * 1024u)
#define DYNA_COPY_CHUNK 65536u

static _Atomic(const DynaBundle*) g_active_bundle = NULL;

static void put_u32_le(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_u64_le(uint8_t* p, uint64_t v)
{
    put_u32_le(p, (uint32_t)(v & 0xffffffffu));
    put_u32_le(p + 4, (uint32_t)(v >> 32));
}

static uint32_t get_u32_le(const uint8_t* p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static uint64_t get_u64_le(const uint8_t* p)
{
    return (uint64_t)get_u32_le(p) | ((uint64_t)get_u32_le(p + 4) << 32);
}

static int read_all_fd(int fd, uint8_t* buf, size_t len)
{
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return -1;
        got += (size_t)n;
    }
    return 0;
}

static int write_all_fd(int fd, const uint8_t* buf, size_t len)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(fd, buf + sent, len - sent);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

int dyna_self_exe_path(const char* argv0, char* out, size_t cap)
{
    char raw[PATH_MAX];
    char resolved[PATH_MAX];
    const char* src = NULL;
    size_t len;

    if (!out || cap < 2u)
        return -1;
#if defined(__APPLE__)
    {
        uint32_t sz = (uint32_t)sizeof(raw);
        if (_NSGetExecutablePath(raw, &sz) == 0)
            src = realpath(raw, resolved) ? resolved : raw;
    }
#elif defined(__linux__)
    {
        ssize_t n = readlink("/proc/self/exe", raw, sizeof(raw) - 1u);
        if (n > 0 && (size_t)n < sizeof(raw)) {
            raw[n] = '\0';
            src = raw;
        }
    }
#endif
    if (!src && argv0 && argv0[0])
        src = realpath(argv0, resolved) ? resolved : argv0;
    if (!src)
        return -1;
    len = strlen(src);
    if (len >= cap)
        return -1;
    memcpy(out, src, len + 1u);
    return 0;
}

static int is_exec_regular_file(const char* path)
{
    struct stat st;
    if (!path || !path[0])
        return 0;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode))
        return 0;
    return access(path, X_OK) == 0;
}

static int copy_path_out(const char* path, char* out, size_t cap)
{
    char resolved[PATH_MAX];
    const char* src = realpath(path, resolved) ? resolved : path;
    size_t len = strlen(src);
    if (len >= cap)
        return -1;
    memcpy(out, src, len + 1u);
    return 0;
}

int dyna_find_core_runtime(const char* self_exe, char* out, size_t cap)
{
    char cand[PATH_MAX];
    const char* path_env;

    if (!out || cap < 2u)
        return -1;
    if (self_exe && self_exe[0]) {
        const char* sl = strrchr(self_exe, '/');
        if (sl) {
            size_t dlen = (size_t)(sl - self_exe);
            int n = snprintf(cand, sizeof(cand), "%.*s/dynajs-core", (int)dlen, self_exe);
            if (n > 0 && (size_t)n < sizeof(cand) && is_exec_regular_file(cand))
                return copy_path_out(cand, out, cap);
        }
    }
    path_env = getenv("PATH");
    if (path_env && path_env[0]) {
        const char* p = path_env;
        while (*p) {
            const char* sep = strchr(p, ':');
            size_t dlen = sep ? (size_t)(sep - p) : strlen(p);
            int n;
            if (dlen == 0u) {
                if (!sep)
                    break;
                p = sep + 1;
                continue;
            }
            n = snprintf(cand, sizeof(cand), "%.*s/dynajs-core", (int)dlen, p);
            if (n > 0 && (size_t)n < sizeof(cand) && is_exec_regular_file(cand))
                return copy_path_out(cand, out, cap);
            if (!sep)
                break;
            p = sep + 1;
        }
    }
    return -1;
}

void dyna_bundle_set_active(const DynaBundle* b)
{
    atomic_store_explicit(&g_active_bundle, b, memory_order_release);
}

const DynaBundle* dyna_bundle_get_active(void)
{
    return atomic_load_explicit(&g_active_bundle, memory_order_acquire);
}

const DynaBundleAsset* dyna_bundle_find_asset(const DynaBundle* b, const char* name)
{
    uint32_t lo;
    uint32_t hi;
    if (!b || !name || !b->assets || b->asset_count == 0u)
        return NULL;
    lo = 0u;
    hi = b->asset_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        int cmp = strcmp(b->assets[mid].name, name);
        if (cmp == 0)
            return &b->assets[mid];
        if (cmp < 0)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return NULL;
}

static int asset_key_is_valid(const char* key)
{
    const char* p;
    if (!key || !key[0] || key[0] == '/' || strchr(key, '\\') != NULL)
        return 0;
    p = key;
    for (;;) {
        const char* sl = strchr(p, '/');
        size_t slen = sl ? (size_t)(sl - p) : strlen(p);
        if (slen == 0u)
            return 0;
        if (slen == 1u && p[0] == '.')
            return 0;
        if (slen == 2u && p[0] == '.' && p[1] == '.')
            return 0;
        if (!sl)
            break;
        p = sl + 1;
    }
    return 1;
}

void dyna_bundle_free(DynaBundle* b)
{
    uint32_t i;
    if (!b)
        return;
    for (i = 0; i < b->count; i++) {
        free(b->mods[i].name);
        free(b->mods[i].bc);
    }
    free(b->mods);
    for (i = 0; i < b->edge_count; i++) {
        free(b->edges[i].from);
        free(b->edges[i].spec);
        free(b->edges[i].to);
    }
    free(b->edges);
    for (i = 0; i < b->asset_count; i++) {
        free(b->assets[i].name);
        free(b->assets[i].data);
    }
    free(b->assets);
    b->mods = NULL;
    b->count = 0;
    b->entry_idx = 0;
    b->edges = NULL;
    b->edge_count = 0;
    b->assets = NULL;
    b->asset_count = 0;
}

static int parse_trailer(const uint8_t trailer[DYNA_TRAILER_SIZE],
    uint64_t file_size, uint64_t* out_off, uint64_t* out_size)
{
    uint64_t off;
    uint64_t sz;

    if (memcmp(trailer + 48, DYNA_EXE_MAGIC, 8) != 0)
        return 0;
    off = get_u64_le(trailer);
    sz = get_u64_le(trailer + 8);
    if (file_size < DYNA_TRAILER_SIZE)
        return -1;
    if (sz < 20u || sz > DYNA_BUN_MAX_PAYLOAD)
        return -1;
    if (off > file_size - DYNA_TRAILER_SIZE)
        return -1;
    if (sz != (file_size - DYNA_TRAILER_SIZE) - off)
        return -1;
    *out_off = off;
    *out_size = sz;
    return 1;
}

static int read_bundle_str(const uint8_t* payload, size_t payload_size,
    size_t* pos, char** out)
{
    uint32_t slen;
    char* s;
    if (payload_size - *pos < 4u)
        return -1;
    slen = get_u32_le(payload + *pos);
    *pos += 4u;
    if (slen == 0u || (size_t)slen > payload_size - *pos)
        return -1;
    if (memchr(payload + *pos, '\0', slen) != NULL)
        return -1;
    s = (char*)malloc((size_t)slen + 1u);
    if (!s)
        return -2;
    memcpy(s, payload + *pos, slen);
    s[slen] = '\0';
    *pos += (size_t)slen;
    *out = s;
    return 0;
}

int dyna_bundle_probe_exe(const char* exe_path, DynaBundle* out,
    char* err, size_t err_cap)
{
    int fd;
    struct stat st;
    uint8_t trailer[DYNA_TRAILER_SIZE];
    uint64_t file_size;
    uint64_t payload_off = 0;
    uint64_t payload_size = 0;
    int tr_rc;
    uint8_t* payload = NULL;
    uint8_t digest[32];
    int version = 0;
    uint32_t count;
    uint32_t entry_idx;
    uint32_t edge_count;
    uint32_t asset_count = 0;
    uint32_t i;
    size_t pos;
    DynaBundleMod* mods = NULL;
    DynaBundleEdge* edges = NULL;
    DynaBundleAsset* assets = NULL;

    if (out) {
        out->mods = NULL;
        out->count = 0;
        out->entry_idx = 0;
        out->edges = NULL;
        out->edge_count = 0;
        out->assets = NULL;
        out->asset_count = 0;
    }
    if (!exe_path || !out)
        return 0;
    fd = open(exe_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size < (off_t)DYNA_TRAILER_SIZE) {
        close(fd);
        return 0;
    }
    file_size = (uint64_t)st.st_size;
    if (lseek(fd, (off_t)(file_size - DYNA_TRAILER_SIZE), SEEK_SET) < 0
        || read_all_fd(fd, trailer, DYNA_TRAILER_SIZE) < 0) {
        close(fd);
        return 0;
    }
    tr_rc = parse_trailer(trailer, file_size, &payload_off, &payload_size);
    if (tr_rc == 0) {
        close(fd);
        return 0;
    }
    if (tr_rc < 0) {
        close(fd);
        snprintf(err, err_cap, "corrupt bundle trailer");
        return -1;
    }
    payload = (uint8_t*)malloc((size_t)payload_size);
    if (!payload) {
        close(fd);
        snprintf(err, err_cap, "out of memory reading bundle");
        return -1;
    }
    if (lseek(fd, (off_t)payload_off, SEEK_SET) < 0
        || read_all_fd(fd, payload, (size_t)payload_size) < 0) {
        free(payload);
        close(fd);
        snprintf(err, err_cap, "failed to read bundle payload");
        return -1;
    }
    close(fd);

    dyn_sha256(payload, (size_t)payload_size, digest);
    if (!dyn_ct_equal(digest, trailer + 16, 32u)) {
        free(payload);
        snprintf(err, err_cap, "bundle SHA-256 verification failed");
        return -1;
    }
    if (memcmp(payload, DYNA_BUN_MAGIC_V3, 8) == 0) {
        version = 3;
        if (payload_size < 24u) {
            free(payload);
            snprintf(err, err_cap, "truncated bundle v3 header");
            return -1;
        }
    } else if (memcmp(payload, DYNA_BUN_MAGIC_V2, 8) == 0) {
        version = 2;
    } else {
        free(payload);
        snprintf(err, err_cap, "invalid bundle payload magic");
        return -1;
    }
    count = get_u32_le(payload + 8);
    entry_idx = get_u32_le(payload + 12);
    edge_count = get_u32_le(payload + 16);
    if (version == 3)
        asset_count = get_u32_le(payload + 20);
    if (count == 0u || count > DYNA_BUN_MAX_MODS || entry_idx >= count
        || edge_count > DYNA_BUN_MAX_EDGES || asset_count > DYNA_BUN_MAX_ASSETS) {
        free(payload);
        snprintf(err, err_cap, "invalid bundle header counts");
        return -1;
    }
    mods = (DynaBundleMod*)calloc(count, sizeof(DynaBundleMod));
    if (!mods) {
        free(payload);
        snprintf(err, err_cap, "out of memory decoding bundle");
        return -1;
    }
    if (edge_count > 0u) {
        edges = (DynaBundleEdge*)calloc(edge_count, sizeof(DynaBundleEdge));
        if (!edges) {
            free(mods);
            free(payload);
            snprintf(err, err_cap, "out of memory decoding bundle edges");
            return -1;
        }
    }
    if (asset_count > 0u) {
        assets = (DynaBundleAsset*)calloc(asset_count, sizeof(DynaBundleAsset));
        if (!assets) {
            free(edges);
            free(mods);
            free(payload);
            snprintf(err, err_cap, "out of memory decoding bundle assets");
            return -1;
        }
    }
    pos = (version == 3) ? 24u : 20u;
    for (i = 0; i < count; i++) {
        uint32_t bc_len;
        int sr = read_bundle_str(payload, (size_t)payload_size, &pos, &mods[i].name);
        if (sr == -2)
            goto oom_payload;
        if (sr < 0)
            goto bad_payload;

        if ((size_t)payload_size - pos < 4u)
            goto bad_payload;
        bc_len = get_u32_le(payload + pos);
        pos += 4u;
        if (bc_len == 0u || (size_t)bc_len > (size_t)payload_size - pos)
            goto bad_payload;
        mods[i].bc = (uint8_t*)malloc(bc_len);
        if (!mods[i].bc)
            goto oom_payload;
        memcpy(mods[i].bc, payload + pos, bc_len);
        mods[i].bc_len = bc_len;
        pos += (size_t)bc_len;
    }
    for (i = 0; i < edge_count; i++) {
        int sr = read_bundle_str(payload, (size_t)payload_size, &pos, &edges[i].from);
        if (sr == -2)
            goto oom_payload;
        if (sr < 0)
            goto bad_payload;
        sr = read_bundle_str(payload, (size_t)payload_size, &pos, &edges[i].spec);
        if (sr == -2)
            goto oom_payload;
        if (sr < 0)
            goto bad_payload;
        sr = read_bundle_str(payload, (size_t)payload_size, &pos, &edges[i].to);
        if (sr == -2)
            goto oom_payload;
        if (sr < 0)
            goto bad_payload;
    }
    for (i = 0; i < asset_count; i++) {
        uint32_t name_len;
        uint64_t data_len;
        if ((size_t)payload_size - pos < 12u)
            goto bad_payload;
        name_len = get_u32_le(payload + pos);
        data_len = get_u64_le(payload + pos + 4u);
        pos += 12u;
        if (name_len == 0u || name_len > DYNA_BUN_MAX_ASSET_NAME
            || (size_t)name_len > (size_t)payload_size - pos) {
            goto bad_payload;
        }
        if (memchr(payload + pos, '\0', name_len) != NULL)
            goto bad_payload;
        assets[i].name = (char*)malloc((size_t)name_len + 1u);
        if (!assets[i].name)
            goto oom_payload;
        memcpy(assets[i].name, payload + pos, name_len);
        assets[i].name[name_len] = '\0';
        pos += (size_t)name_len;
        if (!asset_key_is_valid(assets[i].name))
            goto bad_payload;
        if (i > 0u && strcmp(assets[i - 1u].name, assets[i].name) >= 0)
            goto bad_payload;
        if (data_len > DYNA_BUN_MAX_ASSET_SIZE
            || data_len > (uint64_t)((size_t)payload_size - pos)) {
            goto bad_payload;
        }
        if (data_len > 0u) {
            assets[i].data = (uint8_t*)malloc((size_t)data_len);
            if (!assets[i].data)
                goto oom_payload;
            memcpy(assets[i].data, payload + pos, (size_t)data_len);
            pos += (size_t)data_len;
        }
        assets[i].data_len = (size_t)data_len;
    }
    if (pos != (size_t)payload_size)
        goto bad_payload;
    free(payload);
    out->mods = mods;
    out->count = count;
    out->entry_idx = entry_idx;
    out->edges = edges;
    out->edge_count = edge_count;
    out->assets = assets;
    out->asset_count = asset_count;
    return 1;

oom_payload:
    snprintf(err, err_cap, "out of memory decoding bundle module");
    goto fail_payload;
bad_payload:
    snprintf(err, err_cap, "truncated or malformed bundle payload");
fail_payload:
    free(payload);
    for (i = 0; i < count; i++) {
        free(mods[i].name);
        free(mods[i].bc);
    }
    free(mods);
    if (edges) {
        for (i = 0; i < edge_count; i++) {
            free(edges[i].from);
            free(edges[i].spec);
            free(edges[i].to);
        }
        free(edges);
    }
    if (assets) {
        for (i = 0; i < asset_count; i++) {
            free(assets[i].name);
            free(assets[i].data);
        }
        free(assets);
    }
    return -1;
}

static char* lexical_normalize(const char* base_name, const char* name)
{
    const char* p;
    const char* r;
    size_t len;
    size_t cap;
    char* out;
    int is_abs;

    if (name[0] != '.')
        return strdup(name);
    is_abs = (base_name[0] == '/');
    p = strrchr(base_name, '/');
    len = p ? (size_t)(p - base_name) : 0u;
    cap = len + strlen(name) + 3u;
    out = (char*)malloc(cap);
    if (!out)
        return NULL;
    memcpy(out, base_name, len);
    out[len] = '\0';

    r = name;
    for (;;) {
        if (r[0] == '.' && r[1] == '/') {
            r += 2;
        } else if (r[0] == '.' && r[1] == '.' && r[2] == '/') {
            char* sl;
            if (out[0] == '\0') {
                if (is_abs) {
                    r += 3;
                    continue;
                }
                break;
            }
            sl = strrchr(out, '/');
            if (!sl)
                sl = out;
            else
                sl++;
            if (strcmp(sl, ".") == 0 || strcmp(sl, "..") == 0)
                break;
            if (sl > out)
                sl--;
            *sl = '\0';
            r += 3;
        } else {
            break;
        }
    }
    {
        size_t olen = strlen(out);
        size_t rlen = strlen(r);
        if (olen > 0u) {
            if (!(olen == 1u && out[0] == '/'))
                out[olen++] = '/';
        } else if (is_abs) {
            out[olen++] = '/';
        }
        memcpy(out + olen, r, rlen + 1u);
    }
    return out;
}

char* dyna_bundle_module_normalize(JSContext* ctx, const char* base_name,
    const char* name, void* opaque)
{
    const DynaBundle* b = (const DynaBundle*)opaque;
    uint32_t i;
    char* norm;
    char* dup;

    if (b && base_name && name) {
        for (i = 0; i < b->edge_count; i++) {
            if (strcmp(b->edges[i].from, base_name) == 0
                && strcmp(b->edges[i].spec, name) == 0) {
                return js_strdup(ctx, b->edges[i].to);
            }
        }
    }
    if (!name) {
        JS_ThrowTypeError(ctx, "module name is missing");
        return NULL;
    }
    if (strncmp(name, "dyna:", 5) == 0)
        return js_strdup(ctx, name);
    norm = lexical_normalize(base_name ? base_name : "", name);
    if (!norm) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    dup = js_strdup(ctx, norm);
    free(norm);
    return dup;
}

JSModuleDef* dyna_bundle_module_loader(JSContext* ctx,
    const char* module_name, void* opaque, JSValueConst attributes)
{
    const DynaBundle* b = (const DynaBundle*)opaque;
    uint32_t i;
    (void)attributes;

    if (!b) {
        JS_ThrowReferenceError(ctx, "could not load module '%s'", module_name);
        return NULL;
    }
    for (i = 0; i < b->count; i++) {
        if (strcmp(b->mods[i].name, module_name) == 0) {
            JSValue val = JS_ReadObject(ctx, b->mods[i].bc, b->mods[i].bc_len,
                JS_READ_OBJ_BYTECODE);
            if (JS_IsException(val))
                return NULL;
            if (JS_VALUE_GET_TAG(val) != JS_TAG_MODULE) {
                JS_FreeValue(ctx, val);
                JS_ThrowReferenceError(ctx, "bundled entry '%s' is not a module", module_name);
                return NULL;
            }
            if (js_module_set_import_meta(ctx, val, FALSE, FALSE) < 0) {
                if (JS_HasUncatchableException(ctx)) {
                    JS_FreeValue(ctx, val);
                    return NULL;
                }
                JS_FreeValue(ctx, JS_GetException(ctx));
            }
            JSModuleDef* m = (JSModuleDef*)JS_VALUE_GET_PTR(val);
            JS_FreeValue(ctx, val);
            return m;
        }
    }
    JS_ThrowReferenceError(ctx, "could not load bundled module '%s'", module_name);
    return NULL;
}

typedef struct CompileCtx {
    const dyn_importmap_t* import_map;
    dyna_compile_eval_fn eval_fn;
    DynaBundleEdge* edges;
    size_t edge_count;
    size_t edge_cap;
    DynaBundleMod* mods;
    size_t mod_count;
    size_t mod_cap;
    DynaBundleAsset* assets;
    size_t asset_count;
    size_t asset_cap;
    uint64_t asset_total_bytes;
    char* err;
    size_t err_cap;
} CompileCtx;

static void compile_ctx_free(CompileCtx* c)
{
    size_t i;
    for (i = 0; i < c->edge_count; i++) {
        free(c->edges[i].from);
        free(c->edges[i].spec);
        free(c->edges[i].to);
    }
    free(c->edges);
    for (i = 0; i < c->mod_count; i++) {
        free(c->mods[i].name);
        free(c->mods[i].bc);
    }
    free(c->mods);
    for (i = 0; i < c->asset_count; i++) {
        free(c->assets[i].name);
        free(c->assets[i].data);
    }
    free(c->assets);
}

static int compile_add_edge(CompileCtx* c, const char* from,
    const char* spec, const char* to)
{
    size_t i;
    for (i = 0; i < c->edge_count; i++) {
        if (strcmp(c->edges[i].from, from) == 0
            && strcmp(c->edges[i].spec, spec) == 0) {
            return 0;
        }
    }
    if (c->edge_count >= DYNA_BUN_MAX_EDGES)
        return -1;
    if (c->edge_count == c->edge_cap) {
        size_t ncap = c->edge_cap ? c->edge_cap * 2u : 16u;
        DynaBundleEdge* ne = (DynaBundleEdge*)realloc(c->edges, ncap * sizeof(*ne));
        if (!ne)
            return -1;
        c->edges = ne;
        c->edge_cap = ncap;
    }
    char* fdup = strdup(from);
    char* sdup = strdup(spec);
    char* tdup = strdup(to);
    if (!fdup || !sdup || !tdup) {
        free(fdup);
        free(sdup);
        free(tdup);
        return -1;
    }
    c->edges[c->edge_count].from = fdup;
    c->edges[c->edge_count].spec = sdup;
    c->edges[c->edge_count].to = tdup;
    c->edge_count++;
    return 0;
}

static int compile_add_mod(CompileCtx* c, const char* key, const uint8_t* bc, size_t bc_len)
{
    size_t i;
    for (i = 0; i < c->mod_count; i++) {
        if (strcmp(c->mods[i].name, key) == 0)
            return 0;
    }
    if (c->mod_count >= DYNA_BUN_MAX_MODS)
        return -1;
    if (c->mod_count == c->mod_cap) {
        size_t ncap = c->mod_cap ? c->mod_cap * 2u : 16u;
        DynaBundleMod* nm = (DynaBundleMod*)realloc(c->mods, ncap * sizeof(*nm));
        if (!nm)
            return -1;
        c->mods = nm;
        c->mod_cap = ncap;
    }
    char* ndup = strdup(key);
    uint8_t* bcopy = (uint8_t*)malloc(bc_len);
    if (!ndup || !bcopy) {
        free(ndup);
        free(bcopy);
        return -1;
    }
    memcpy(bcopy, bc, bc_len);
    c->mods[c->mod_count].name = ndup;
    c->mods[c->mod_count].bc = bcopy;
    c->mods[c->mod_count].bc_len = bc_len;
    c->mod_count++;
    return 0;
}

static char* compile_normalize(JSContext* ctx, const char* base_name,
    const char* name, void* opaque)
{
    CompileCtx* c = (CompileCtx*)opaque;
    char* resolved_fs = NULL;
    char real_buf[PATH_MAX];
    const char* final_fs;
    char* dup;

    if (strncmp(name, "dyna:", 5) == 0)
        return js_strdup(ctx, name);

    if (c->import_map) {
        char ierr[256] = { 0 };
        int rc = dyn_importmap_resolve(c->import_map, base_name, name, &resolved_fs,
            ierr, sizeof(ierr));
        if (rc != IMAP_OK) {
            JS_ThrowTypeError(ctx, "import map: %s",
                ierr[0] ? ierr : "failed to resolve module specifier");
            return NULL;
        }
    } else {
        resolved_fs = lexical_normalize(base_name, name);
        if (!resolved_fs) {
            JS_ThrowOutOfMemory(ctx);
            return NULL;
        }
    }

    final_fs = realpath(resolved_fs, real_buf) ? real_buf : resolved_fs;
    if (compile_add_edge(c, base_name, name, final_fs) < 0) {
        free(resolved_fs);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    dup = js_strdup(ctx, final_fs);
    free(resolved_fs);
    return dup;
}

static JSModuleDef* compile_loader(JSContext* ctx, const char* module_name,
    void* opaque, JSValueConst attributes)
{
    CompileCtx* c = (CompileCtx*)opaque;
    dyn_iobuf_t src;
    int is_json;
    JSValue func_val;
    uint8_t* bc;
    size_t bc_len;
    JSModuleDef* m;

    if (dyn_io_read_buf(module_name, &src, DYN_SLURP_NUL, DYN_MAX_INPUT) < 0) {
        JS_ThrowReferenceError(ctx, "could not read module '%s'", module_name);
        return NULL;
    }
    is_json = js_module_test_json(ctx, attributes);
    if (is_json < 0) {
        dyn_iobuf_free(&src);
        return NULL;
    }
    if (has_suffix(module_name, ".json") || is_json > 0) {
        static const char pre[] = "export default JSON.parse(";
        static const char suf[] = ");\n";
        int jflags = (is_json == 2) ? JS_PARSE_JSON_EXT : 0;
        JSValue parsed;
        JSValue canonical;
        JSValue quoted;
        const char* qstr;
        size_t qlen;
        size_t tot;
        char* wrapped;

        parsed = JS_ParseJSON2(ctx, (const char*)dyn_iobuf_rdata(&src),
            dyn_iobuf_rlen(&src), module_name, jflags);
        dyn_iobuf_free(&src);
        if (JS_IsException(parsed))
            return NULL;
        canonical = JS_JSONStringify(ctx, parsed, JS_UNDEFINED, JS_UNDEFINED);
        JS_FreeValue(ctx, parsed);
        if (JS_IsException(canonical))
            return NULL;
        if (!JS_IsString(canonical)) {
            JS_FreeValue(ctx, canonical);
            JS_ThrowSyntaxError(ctx, "invalid JSON module '%s'", module_name);
            return NULL;
        }
        quoted = JS_JSONStringify(ctx, canonical, JS_UNDEFINED, JS_UNDEFINED);
        JS_FreeValue(ctx, canonical);
        if (JS_IsException(quoted))
            return NULL;
        qstr = JS_ToCStringLen(ctx, &qlen, quoted);
        if (!qstr) {
            JS_FreeValue(ctx, quoted);
            return NULL;
        }
        tot = sizeof(pre) - 1u + qlen + sizeof(suf) - 1u;
        wrapped = (char*)malloc(tot + 1u);
        if (!wrapped) {
            JS_FreeCString(ctx, qstr);
            JS_FreeValue(ctx, quoted);
            JS_ThrowOutOfMemory(ctx);
            return NULL;
        }
        memcpy(wrapped, pre, sizeof(pre) - 1u);
        memcpy(wrapped + sizeof(pre) - 1u, qstr, qlen);
        memcpy(wrapped + sizeof(pre) - 1u + qlen, suf, sizeof(suf));
        JS_FreeCString(ctx, qstr);
        JS_FreeValue(ctx, quoted);
        func_val = c->eval_fn(ctx, wrapped, tot, module_name,
            JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        free(wrapped);
    } else {
        func_val = c->eval_fn(ctx, (const char*)dyn_iobuf_rdata(&src),
            dyn_iobuf_rlen(&src), module_name,
            JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
        dyn_iobuf_free(&src);
    }
    if (JS_IsException(func_val))
        return NULL;

    bc = JS_WriteObject(ctx, &bc_len, func_val, JS_WRITE_OBJ_BYTECODE);
    if (!bc) {
        JS_FreeValue(ctx, func_val);
        return NULL;
    }
    if (compile_add_mod(c, module_name, bc, bc_len) < 0) {
        js_free(ctx, bc);
        JS_FreeValue(ctx, func_val);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    js_free(ctx, bc);
    m = (JSModuleDef*)JS_VALUE_GET_PTR(func_val);
    JS_FreeValue(ctx, func_val);
    return m;
}

static int compile_has_await(const char* buf, size_t len)
{
    size_t i;
    for (i = 0; i + 5u <= len; i++) {
        if (buf[i] == 'a' && memcmp(buf + i, "await", 5) == 0)
            return 1;
    }
    return 0;
}

#if defined(__APPLE__) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
static int codesign_adhoc(const char* path, char* err, size_t err_cap)
{
    pid_t pid;
    int st = 0;

    if (access("/usr/bin/codesign", X_OK) != 0)
        return 0;
    pid = fork();
    if (pid < 0) {
        snprintf(err, err_cap, "cannot fork for codesign: %s", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
        char* const args[] = {
            DYN_UNCONST("/usr/bin/codesign"),
            DYN_UNCONST("--force"),
            DYN_UNCONST("--sign"),
            DYN_UNCONST("-"),
            DYN_UNCONST("--"),
            DYN_UNCONST(path),
            NULL
        };
        if (devnull >= 0) {
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        execv("/usr/bin/codesign", args);
        _exit(127);
    }
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) {
            snprintf(err, err_cap, "waitpid failed for codesign: %s", strerror(errno));
            return -1;
        }
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        snprintf(err, err_cap, "codesign failed on '%s' (status %d)",
            path, WIFEXITED(st) ? WEXITSTATUS(st) : -1);
        return -1;
    }
    return 0;
}
#endif

static int write_standalone_binary(const char* self_exe, const char* out_path,
    const uint8_t* payload, size_t payload_size, char* err, size_t err_cap)
{
    int in_fd = -1;
    int out_fd = -1;
    struct stat st;
    uint64_t file_size;
    uint8_t trailer[DYNA_TRAILER_SIZE];
    char tmp_path[PATH_MAX];
    int n;
    uint8_t* copy_buf = NULL;
    uint64_t rem;
    uint8_t digest[32];
    uint64_t final_off;

    if (access(self_exe, X_OK) != 0) {
        snprintf(err, err_cap, "target runtime '%s' is not executable: %s",
            self_exe, strerror(errno));
        return -1;
    }
    in_fd = open(self_exe, O_RDONLY | O_CLOEXEC);
    if (in_fd < 0) {
        snprintf(err, err_cap, "cannot open executable '%s': %s", self_exe, strerror(errno));
        return -1;
    }
    if (fstat(in_fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        close(in_fd);
        snprintf(err, err_cap, "target runtime '%s' is not a regular file", self_exe);
        return -1;
    }
    file_size = (uint64_t)st.st_size;
    if (file_size >= DYNA_TRAILER_SIZE) {
        if (lseek(in_fd, (off_t)(file_size - DYNA_TRAILER_SIZE), SEEK_SET) >= 0
            && read_all_fd(in_fd, trailer, DYNA_TRAILER_SIZE) == 0
            && memcmp(trailer + 48, DYNA_EXE_MAGIC, 8u) == 0) {
            close(in_fd);
            snprintf(err, err_cap,
                "target runtime '%s' already contains an embedded bundle", self_exe);
            return -1;
        }
    }
    if (lseek(in_fd, 0, SEEK_SET) < 0) {
        close(in_fd);
        snprintf(err, err_cap, "cannot seek '%s'", self_exe);
        return -1;
    }

    n = snprintf(tmp_path, sizeof(tmp_path), "%s.dyna-tmp.XXXXXX", out_path);
    if (n < 0 || (size_t)n >= sizeof(tmp_path)) {
        close(in_fd);
        snprintf(err, err_cap, "output path too long");
        return -1;
    }
    out_fd = mkstemp(tmp_path);
    if (out_fd < 0) {
        close(in_fd);
        snprintf(err, err_cap, "cannot create '%s': %s", tmp_path, strerror(errno));
        return -1;
    }
    (void)fcntl(out_fd, F_SETFD, FD_CLOEXEC);

    copy_buf = (uint8_t*)malloc(DYNA_COPY_CHUNK);
    if (!copy_buf) {
        snprintf(err, err_cap, "out of memory copying binary");
        goto fail;
    }
    rem = file_size;
    while (rem > 0u) {
        size_t chunk = rem > DYNA_COPY_CHUNK ? DYNA_COPY_CHUNK : (size_t)rem;
        if (read_all_fd(in_fd, copy_buf, chunk) < 0
            || write_all_fd(out_fd, copy_buf, chunk) < 0) {
            snprintf(err, err_cap, "I/O error copying base binary");
            goto fail;
        }
        rem -= chunk;
    }
    free(copy_buf);
    copy_buf = NULL;
    close(in_fd);
    in_fd = -1;

#if defined(__APPLE__) && !(defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    if (close(out_fd) < 0) {
        out_fd = -1;
        snprintf(err, err_cap, "failed closing '%s'", tmp_path);
        goto fail;
    }
    out_fd = -1;
    if (codesign_adhoc(tmp_path, err, err_cap) < 0)
        goto fail;
    out_fd = open(tmp_path, O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
    if (out_fd < 0) {
        snprintf(err, err_cap, "cannot reopen '%s' for payload", tmp_path);
        goto fail;
    }
#endif

    if (fstat(out_fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        snprintf(err, err_cap, "cannot stat '%s' for payload", tmp_path);
        goto fail;
    }
    final_off = (uint64_t)st.st_size;
    dyn_sha256(payload, payload_size, digest);
    put_u64_le(trailer, final_off);
    put_u64_le(trailer + 8, (uint64_t)payload_size);
    memcpy(trailer + 16, digest, 32u);
    memcpy(trailer + 48, DYNA_EXE_MAGIC, 8u);

    if (write_all_fd(out_fd, payload, payload_size) < 0
        || write_all_fd(out_fd, trailer, DYNA_TRAILER_SIZE) < 0) {
        snprintf(err, err_cap, "I/O error writing bundle payload");
        goto fail;
    }
    if (fchmod(out_fd, 0755) < 0) {
        snprintf(err, err_cap, "fchmod 0755 failed on '%s'", tmp_path);
        goto fail;
    }
    if (close(out_fd) < 0) {
        out_fd = -1;
        snprintf(err, err_cap, "failed closing '%s'", tmp_path);
        goto fail;
    }
    out_fd = -1;
    if (rename(tmp_path, out_path) < 0) {
        snprintf(err, err_cap, "cannot rename '%s' to '%s': %s",
            tmp_path, out_path, strerror(errno));
        goto fail;
    }
    return 0;

fail:
    free(copy_buf);
    if (in_fd >= 0)
        close(in_fd);
    if (out_fd >= 0)
        close(out_fd);
    (void)unlink(tmp_path);
    return -1;
}

static int append_bundle_str(dyn_iobuf_t* payload, const char* s)
{
    uint8_t len_le[4];
    size_t slen = strlen(s);
    if (slen == 0u || slen > UINT32_MAX)
        return -1;
    put_u32_le(len_le, (uint32_t)slen);
    if (dyn_iobuf_append(payload, len_le, 4u) < 0
        || dyn_iobuf_append(payload, s, slen) < 0) {
        return -1;
    }
    return 0;
}

static int asset_key_normalize(const char* raw,
    char* out, size_t cap, char* err, size_t err_cap)
{
    const char* p;
    size_t out_len = 0;

    if (!raw || !raw[0]) {
        snprintf(err, err_cap, "empty asset key");
        return -1;
    }
    if (raw[0] == '/') {
        snprintf(err, err_cap, "asset key '%s' must not start with '/'", raw);
        return -1;
    }
    if (strchr(raw, '\\') != NULL) {
        snprintf(err, err_cap, "asset key '%s' must not contain '\\'", raw);
        return -1;
    }
    p = raw;
    while (*p) {
        const char* sl = strchr(p, '/');
        size_t slen = sl ? (size_t)(sl - p) : strlen(p);
        if (slen == 2u && p[0] == '.' && p[1] == '.') {
            snprintf(err, err_cap, "asset key '%s' must not contain '..'", raw);
            return -1;
        }
        if (slen > 0u && !(slen == 1u && p[0] == '.')) {
            size_t need = (out_len > 0u ? 1u : 0u) + slen;
            if (need > cap - 1u - out_len || out_len + need > DYNA_BUN_MAX_ASSET_NAME) {
                snprintf(err, err_cap, "asset key '%s' exceeds maximum length", raw);
                return -1;
            }
            if (out_len > 0u)
                out[out_len++] = '/';
            memcpy(out + out_len, p, slen);
            out_len += slen;
        }
        if (!sl)
            break;
        p = sl + 1;
    }
    if (out_len == 0u) {
        snprintf(err, err_cap, "asset key '%s' normalizes to empty", raw);
        return -1;
    }
    out[out_len] = '\0';
    return 0;
}

static int compile_add_asset(CompileCtx* c, const char* key,
    uint8_t* data, size_t data_len)
{
    char* kdup;

    if (c->asset_count >= DYNA_BUN_MAX_ASSETS) {
        snprintf(c->err, c->err_cap, "too many embedded assets (max %u)", DYNA_BUN_MAX_ASSETS);
        free(data);
        return -1;
    }
    if (data_len > DYNA_BUN_MAX_ASSET_SIZE) {
        snprintf(c->err, c->err_cap, "asset '%s' exceeds 128 MiB limit", key);
        free(data);
        return -1;
    }
    if ((uint64_t)data_len > (uint64_t)DYNA_BUN_MAX_PAYLOAD - c->asset_total_bytes) {
        snprintf(c->err, c->err_cap, "embedded assets exceed 256 MiB limit");
        free(data);
        return -1;
    }
    kdup = strdup(key);
    if (!kdup) {
        snprintf(c->err, c->err_cap, "out of memory storing asset key '%s'", key);
        free(data);
        return -1;
    }
    if (c->asset_count == c->asset_cap) {
        size_t ncap = c->asset_cap ? c->asset_cap * 2u : 16u;
        DynaBundleAsset* na;
        if (ncap < 16u || ncap > DYNA_BUN_MAX_ASSETS * 2u)
            ncap = DYNA_BUN_MAX_ASSETS;
        na = (DynaBundleAsset*)malloc(ncap * sizeof(*na));
        if (!na) {
            snprintf(c->err, c->err_cap, "out of memory storing asset '%s'", key);
            free(kdup);
            free(data);
            return -1;
        }
        if (c->asset_count > 0u)
            memcpy(na, c->assets, c->asset_count * sizeof(*na));
        free(c->assets);
        c->assets = na;
        c->asset_cap = ncap;
    }
    c->assets[c->asset_count].name = kdup;
    c->assets[c->asset_count].data = data;
    c->assets[c->asset_count].data_len = data_len;
    c->asset_count++;
    c->asset_total_bytes += (uint64_t)data_len;
    return 0;
}

static int read_asset_fd(int fd, const char* label, uint8_t** out_buf,
    size_t* out_len, char* err, size_t err_cap)
{
    struct stat st;
    uint64_t fsz;
    uint8_t* buf = NULL;

    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        snprintf(err, err_cap, "asset '%s' is not a regular file", label);
        return -1;
    }
    if (st.st_size < 0) {
        snprintf(err, err_cap, "asset '%s' has invalid size", label);
        return -1;
    }
    fsz = (uint64_t)st.st_size;
    if (fsz > DYNA_BUN_MAX_ASSET_SIZE) {
        snprintf(err, err_cap, "asset '%s' exceeds 128 MiB limit", label);
        return -1;
    }
    if (fsz > 0u) {
        buf = (uint8_t*)malloc((size_t)fsz);
        if (!buf) {
            snprintf(err, err_cap, "out of memory reading asset '%s'", label);
            return -1;
        }
        if (read_all_fd(fd, buf, (size_t)fsz) < 0) {
            free(buf);
            snprintf(err, err_cap, "failed reading asset '%s'", label);
            return -1;
        }
    }
    *out_buf = buf;
    *out_len = (size_t)fsz;
    return 0;
}

static int compile_walk_asset_dir_fd(CompileCtx* c, int dfd, const char* dir_path,
    const char* key_prefix, unsigned depth)
{
    DIR* dir;
    struct dirent* ent;

    if (depth > DYNA_BUN_MAX_ASSET_DEPTH) {
        close(dfd);
        snprintf(c->err, c->err_cap, "asset directory '%s' exceeds maximum nesting depth", dir_path);
        return -1;
    }
    dir = fdopendir(dfd);
    if (!dir) {
        close(dfd);
        snprintf(c->err, c->err_cap, "cannot open asset directory '%s': %s",
            dir_path, strerror(errno));
        return -1;
    }
    while ((ent = readdir(dir)) != NULL) {
        struct stat st;
        char child_path[PATH_MAX];
        char child_key[DYNA_BUN_MAX_ASSET_NAME + 1u];
        int pn;
        int kn;

        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if (strchr(ent->d_name, '\\') != NULL) {
            closedir(dir);
            snprintf(c->err, c->err_cap, "asset filename '%s' must not contain '\\'", ent->d_name);
            return -1;
        }
        if (fstatat(dfd, ent->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0)
            continue;
        if (S_ISLNK(st.st_mode))
            continue;
        pn = snprintf(child_path, sizeof(child_path), "%s/%s", dir_path, ent->d_name);
        if (pn < 0 || (size_t)pn >= sizeof(child_path)) {
            closedir(dir);
            snprintf(c->err, c->err_cap, "asset path too long under '%s'", dir_path);
            return -1;
        }
        if (key_prefix[0])
            kn = snprintf(child_key, sizeof(child_key), "%s/%s", key_prefix, ent->d_name);
        else
            kn = snprintf(child_key, sizeof(child_key), "%s", ent->d_name);
        if (kn < 0 || (size_t)kn >= sizeof(child_key)) {
            closedir(dir);
            snprintf(c->err, c->err_cap, "asset key too long under '%s'", dir_path);
            return -1;
        }
        if (S_ISDIR(st.st_mode)) {
            int child_fd = openat(dfd, ent->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (child_fd < 0) {
                if (errno == ELOOP || errno == ENOTDIR)
                    continue;
                closedir(dir);
                snprintf(c->err, c->err_cap, "cannot open asset directory '%s': %s",
                    child_path, strerror(errno));
                return -1;
            }
            if (compile_walk_asset_dir_fd(c, child_fd, child_path, child_key, depth + 1u) < 0) {
                closedir(dir);
                return -1;
            }
        } else if (S_ISREG(st.st_mode)) {
            int ffd = openat(dfd, ent->d_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
            uint8_t* data = NULL;
            size_t data_len = 0;
            if (ffd < 0) {
                if (errno == ELOOP)
                    continue;
                closedir(dir);
                snprintf(c->err, c->err_cap, "cannot open asset '%s': %s",
                    child_path, strerror(errno));
                return -1;
            }
            if (read_asset_fd(ffd, child_path, &data, &data_len, c->err, c->err_cap) < 0) {
                close(ffd);
                closedir(dir);
                return -1;
            }
            close(ffd);
            if (compile_add_asset(c, child_key, data, data_len) < 0) {
                closedir(dir);
                return -1;
            }
        }
    }
    closedir(dir);
    return 0;
}

static int compile_collect_asset_spec(CompileCtx* c, const char* spec)
{
    const char* eq;
    const char* fs_path;
    char raw_key[DYNA_BUN_MAX_ASSET_NAME + 1u];
    char norm_key[DYNA_BUN_MAX_ASSET_NAME + 1u];
    struct stat st;

    if (!spec || !spec[0]) {
        snprintf(c->err, c->err_cap, "empty --asset specification");
        return -1;
    }
    eq = strchr(spec, '=');
    if (eq) {
        size_t klen = (size_t)(eq - spec);
        if (klen == 0u || eq[1] == '\0') {
            snprintf(c->err, c->err_cap, "invalid --asset '%s': expected <name>=<path>", spec);
            return -1;
        }
        if (klen >= sizeof(raw_key)) {
            snprintf(c->err, c->err_cap, "asset key exceeds maximum length");
            return -1;
        }
        memcpy(raw_key, spec, klen);
        raw_key[klen] = '\0';
        fs_path = eq + 1;
    } else {
        size_t slen = strlen(spec);
        if (slen >= sizeof(raw_key)) {
            snprintf(c->err, c->err_cap, "asset key exceeds maximum length");
            return -1;
        }
        memcpy(raw_key, spec, slen + 1u);
        fs_path = spec;
    }

    if (lstat(fs_path, &st) < 0) {
        snprintf(c->err, c->err_cap, "cannot stat asset '%s': %s", fs_path, strerror(errno));
        return -1;
    }
    if (S_ISLNK(st.st_mode)) {
        snprintf(c->err, c->err_cap, "asset '%s' must not be a symlink", fs_path);
        return -1;
    }
    if (S_ISDIR(st.st_mode)) {
        int dfd;
        if (asset_key_normalize(raw_key, norm_key, sizeof(norm_key), c->err, c->err_cap) < 0)
            return -1;
        dfd = open(fs_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (dfd < 0) {
            snprintf(c->err, c->err_cap, "cannot open asset directory '%s': %s",
                fs_path, strerror(errno));
            return -1;
        }
        return compile_walk_asset_dir_fd(c, dfd, fs_path, norm_key, 0u);
    }
    if (S_ISREG(st.st_mode)) {
        int fd;
        uint8_t* data = NULL;
        size_t data_len = 0;
        if (asset_key_normalize(raw_key, norm_key, sizeof(norm_key), c->err, c->err_cap) < 0)
            return -1;
        fd = open(fs_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) {
            snprintf(c->err, c->err_cap, "cannot open asset '%s': %s", fs_path, strerror(errno));
            return -1;
        }
        if (read_asset_fd(fd, fs_path, &data, &data_len, c->err, c->err_cap) < 0) {
            close(fd);
            return -1;
        }
        close(fd);
        return compile_add_asset(c, norm_key, data, data_len);
    }
    snprintf(c->err, c->err_cap, "asset '%s' must be a regular file or directory", fs_path);
    return -1;
}

static int asset_cmp(const void* a, const void* b)
{
    const DynaBundleAsset* aa = (const DynaBundleAsset*)a;
    const DynaBundleAsset* ab = (const DynaBundleAsset*)b;
    return strcmp(aa->name, ab->name);
}

int dyna_compile_executable(JSContext* ctx,
    const char* self_exe,
    const char* entry_path,
    const char* out_path,
    const dyn_importmap_t* import_map,
    const DynaCompileOpts* opts,
    dyna_compile_eval_fn eval_fn,
    char* err, size_t err_cap)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    CompileCtx cctx;
    char entry_abs[PATH_MAX];
    dyn_iobuf_t src;
    const char* buf;
    size_t buf_len;
    const char* target_exe;
    int is_mod;
    JSValue entry_val;
    uint8_t* bc;
    size_t bc_len;
    uint32_t entry_idx;
    dyn_iobuf_t payload;
    uint8_t hdr[24];
    uint8_t len_le[4];
    uint8_t asset_hdr[12];
    size_t i;
    int rc = -1;

    memset(&cctx, 0, sizeof(cctx));
    cctx.import_map = import_map;
    cctx.eval_fn = eval_fn;
    cctx.err = err;
    cctx.err_cap = err_cap;
    target_exe = (opts && opts->target_exe) ? opts->target_exe : self_exe;
    dyn_iobuf_init(&payload);

    if (!realpath(entry_path, entry_abs)) {
        snprintf(err, err_cap, "cannot resolve '%s': %s", entry_path, strerror(errno));
        return -1;
    }

    if (opts && opts->asset_spec_count > 0u) {
        for (i = 0; i < opts->asset_spec_count; i++) {
            if (compile_collect_asset_spec(&cctx, opts->asset_specs[i]) < 0)
                goto done;
        }
        if (cctx.asset_count > 1u) {
            qsort(cctx.assets, cctx.asset_count, sizeof(DynaBundleAsset), asset_cmp);
            for (i = 1u; i < cctx.asset_count; i++) {
                if (strcmp(cctx.assets[i - 1u].name, cctx.assets[i].name) == 0) {
                    snprintf(err, err_cap, "duplicate embedded asset key '%s'", cctx.assets[i].name);
                    goto done;
                }
            }
        }
    }

    JS_SetModuleLoaderFunc2(rt, compile_normalize, compile_loader,
        js_module_check_attributes, &cctx);

    if (dyn_io_read_buf(entry_abs, &src, DYN_SLURP_NUL, DYN_MAX_INPUT) < 0) {
        snprintf(err, err_cap, "cannot read '%s': %s", entry_path, strerror(errno));
        goto done;
    }
    buf = (const char*)dyn_iobuf_rdata(&src);
    buf_len = dyn_iobuf_rlen(&src);
    is_mod = has_suffix(entry_abs, ".mjs") || JS_DetectModule(buf, buf_len);

    if (is_mod) {
        entry_val = eval_fn(ctx, buf, buf_len, entry_abs,
            JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    } else {
        entry_val = eval_fn(ctx, buf, buf_len, entry_abs,
            JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(entry_val) && !JS_HasUncatchableException(ctx) && compile_has_await(buf, buf_len)) {
            JSValue first_exc = JS_GetException(ctx);
            JSValue async_val = eval_fn(ctx, buf, buf_len, entry_abs,
                JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_ASYNC | JS_EVAL_FLAG_COMPILE_ONLY);
            if (!JS_IsException(async_val)) {
                JS_FreeValue(ctx, first_exc);
                entry_val = async_val;
            } else {
                if (!JS_HasUncatchableException(ctx)) {
                    JS_FreeValue(ctx, JS_GetException(ctx));
                    JS_Throw(ctx, first_exc);
                } else {
                    JS_FreeValue(ctx, first_exc);
                }
            }
        }
    }
    dyn_iobuf_free(&src);

    if (JS_IsException(entry_val)) {
        js_std_dump_error(ctx);
        snprintf(err, err_cap, "failed to compile '%s'", entry_path);
        goto done;
    }

    bc = JS_WriteObject(ctx, &bc_len, entry_val, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, entry_val);
    if (!bc) {
        js_std_dump_error(ctx);
        snprintf(err, err_cap, "failed to serialize bytecode for '%s'", entry_path);
        goto done;
    }
    if (compile_add_mod(&cctx, entry_abs, bc, bc_len) < 0) {
        js_free(ctx, bc);
        snprintf(err, err_cap, "out of memory storing entry bytecode");
        goto done;
    }
    js_free(ctx, bc);
    entry_idx = (uint32_t)(cctx.mod_count - 1u);

    memcpy(hdr, DYNA_BUN_MAGIC_V3, 8u);
    put_u32_le(hdr + 8, (uint32_t)cctx.mod_count);
    put_u32_le(hdr + 12, entry_idx);
    put_u32_le(hdr + 16, (uint32_t)cctx.edge_count);
    put_u32_le(hdr + 20, (uint32_t)cctx.asset_count);
    if (dyn_iobuf_append(&payload, hdr, sizeof(hdr)) < 0) {
        snprintf(err, err_cap, "out of memory packing bundle");
        goto done;
    }
    for (i = 0; i < cctx.mod_count; i++) {
        size_t blen = cctx.mods[i].bc_len;
        if (blen > UINT32_MAX) {
            snprintf(err, err_cap, "module exceeds 4 GiB limit");
            goto done;
        }
        if (append_bundle_str(&payload, cctx.mods[i].name) < 0) {
            snprintf(err, err_cap, "out of memory packing module name");
            goto done;
        }
        put_u32_le(len_le, (uint32_t)blen);
        if (dyn_iobuf_append(&payload, len_le, 4u) < 0
            || dyn_iobuf_append(&payload, cctx.mods[i].bc, blen) < 0) {
            snprintf(err, err_cap, "out of memory packing module bytecode");
            goto done;
        }
    }
    for (i = 0; i < cctx.edge_count; i++) {
        if (append_bundle_str(&payload, cctx.edges[i].from) < 0
            || append_bundle_str(&payload, cctx.edges[i].spec) < 0
            || append_bundle_str(&payload, cctx.edges[i].to) < 0) {
            snprintf(err, err_cap, "out of memory packing bundle edges");
            goto done;
        }
    }
    for (i = 0; i < cctx.asset_count; i++) {
        size_t nlen = strlen(cctx.assets[i].name);
        size_t dlen = cctx.assets[i].data_len;
        if (nlen == 0u || nlen > DYNA_BUN_MAX_ASSET_NAME) {
            snprintf(err, err_cap, "invalid embedded asset name length");
            goto done;
        }
        put_u32_le(asset_hdr, (uint32_t)nlen);
        put_u64_le(asset_hdr + 4u, (uint64_t)dlen);
        if (dyn_iobuf_append(&payload, asset_hdr, sizeof(asset_hdr)) < 0
            || dyn_iobuf_append(&payload, cctx.assets[i].name, nlen) < 0
            || (dlen > 0u && dyn_iobuf_append(&payload, cctx.assets[i].data, dlen) < 0)) {
            snprintf(err, err_cap, "out of memory packing embedded asset");
            goto done;
        }
    }
    if (dyn_iobuf_rlen(&payload) > DYNA_BUN_MAX_PAYLOAD) {
        snprintf(err, err_cap, "bundle exceeds 256 MiB limit");
        goto done;
    }

    rc = write_standalone_binary(target_exe, out_path,
        dyn_iobuf_rdata(&payload), dyn_iobuf_rlen(&payload), err, err_cap);

done:
    dyn_iobuf_free(&payload);
    compile_ctx_free(&cctx);
    return rc;
}

typedef struct DynaLockEntry {
    char* key;
    char hex[65];
} DynaLockEntry;

struct DynaLockfile {
    char* lock_path;
    char lock_dir[PATH_MAX];
    int write_mode;
    DynaLockEntry* entries;
    size_t count;
    size_t cap;
};

static int lockfile_resolve_dir(const char* lock_path, char* out, size_t cap)
{
    const char* sl = strrchr(lock_path, '/');
    char dir_raw[PATH_MAX];
    char resolved[PATH_MAX];
    size_t len;

    if (sl) {
        size_t dlen = (size_t)(sl - lock_path);
        if (dlen == 0u) {
            dir_raw[0] = '/';
            dir_raw[1] = '\0';
        } else {
            if (dlen >= sizeof(dir_raw))
                return -1;
            memcpy(dir_raw, lock_path, dlen);
            dir_raw[dlen] = '\0';
        }
    } else {
        dir_raw[0] = '.';
        dir_raw[1] = '\0';
    }
    if (!realpath(dir_raw, resolved))
        return -1;
    len = strlen(resolved);
    if (len >= cap)
        return -1;
    memcpy(out, resolved, len + 1u);
    return 0;
}

static int lockfile_add_entry(DynaLockfile* lf, const char* key, const char hex[65])
{
    size_t i;
    for (i = 0; i < lf->count; i++) {
        if (strcmp(lf->entries[i].key, key) == 0) {
            memcpy(lf->entries[i].hex, hex, 65u);
            return 1;
        }
    }
    if (lf->count == lf->cap) {
        size_t ncap = lf->cap ? lf->cap * 2u : 16u;
        DynaLockEntry* ne = (DynaLockEntry*)realloc(lf->entries, ncap * sizeof(*ne));
        if (!ne)
            return -1;
        lf->entries = ne;
        lf->cap = ncap;
    }
    char* kdup = strdup(key);
    if (!kdup)
        return -1;
    lf->entries[lf->count].key = kdup;
    memcpy(lf->entries[lf->count].hex, hex, 65u);
    lf->count++;
    return 0;
}

static int parse_hex64(const char* s, size_t len, char out[65])
{
    size_t i;
    if (len != 64u)
        return -1;
    for (i = 0; i < 64u; i++) {
        char c = s[i];
        if (c >= '0' && c <= '9')
            out[i] = c;
        else if (c >= 'a' && c <= 'f')
            out[i] = c;
        else if (c >= 'A' && c <= 'F')
            out[i] = (char)(c + ('a' - 'A'));
        else
            return -1;
    }
    out[64] = '\0';
    return 0;
}

static int lockfile_parse(DynaLockfile* lf, const char* buf, size_t len,
    char* err, size_t err_cap)
{
    size_t pos = 0;
    size_t line_no = 0;

    while (pos < len) {
        size_t start = pos;
        size_t end;
        size_t llen;
        const char* tab;
        size_t klen;
        const char* val;
        size_t vlen;
        char* key;
        char hex[65];
        int add_rc;

        while (pos < len && buf[pos] != '\n')
            pos++;
        end = pos;
        if (pos < len && buf[pos] == '\n')
            pos++;
        line_no++;
        if (end > start && buf[end - 1u] == '\r')
            end--;
        llen = end - start;
        if (llen == 0u || buf[start] == '#')
            continue;

        tab = (const char*)memchr(buf + start, '\t', llen);
        if (!tab || tab == buf + start) {
            snprintf(err, err_cap, "malformed lockfile line %zu", line_no);
            return -1;
        }
        klen = (size_t)(tab - (buf + start));
        val = tab + 1;
        vlen = llen - klen - 1u;
        if (vlen != 71u || memcmp(val, "sha256:", 7u) != 0
            || parse_hex64(val + 7, 64u, hex) < 0) {
            snprintf(err, err_cap, "invalid sha256 digest on lockfile line %zu", line_no);
            return -1;
        }
        key = (char*)malloc(klen + 1u);
        if (!key) {
            snprintf(err, err_cap, "out of memory parsing lockfile");
            return -1;
        }
        memcpy(key, buf + start, klen);
        key[klen] = '\0';
        add_rc = lockfile_add_entry(lf, key, hex);
        free(key);
        if (add_rc < 0) {
            snprintf(err, err_cap, "out of memory storing lockfile entry");
            return -1;
        }
        if (add_rc > 0) {
            snprintf(err, err_cap, "duplicate lockfile entry on line %zu", line_no);
            return -1;
        }
    }
    return 0;
}

DynaLockfile* dyna_lockfile_new(const char* lock_path, int write_mode,
    char* err, size_t err_cap)
{
    DynaLockfile* lf;

    if (!lock_path || !lock_path[0]) {
        snprintf(err, err_cap, "empty lockfile path");
        return NULL;
    }
    lf = (DynaLockfile*)calloc(1, sizeof(*lf));
    if (!lf) {
        snprintf(err, err_cap, "out of memory");
        return NULL;
    }
    lf->lock_path = strdup(lock_path);
    if (!lf->lock_path) {
        free(lf);
        snprintf(err, err_cap, "out of memory");
        return NULL;
    }
    lf->write_mode = write_mode ? 1 : 0;
    if (lockfile_resolve_dir(lock_path, lf->lock_dir, sizeof(lf->lock_dir)) < 0)
        lf->lock_dir[0] = '\0';

    if (!lf->write_mode) {
        dyn_iobuf_t buf;
        if (dyn_io_read_buf(lock_path, &buf, DYN_SLURP_NUL, 16u * 1024u * 1024u) < 0) {
            snprintf(err, err_cap, "cannot read lockfile '%s': %s", lock_path, strerror(errno));
            dyna_lockfile_free(lf);
            return NULL;
        }
        if (lockfile_parse(lf, (const char*)dyn_iobuf_rdata(&buf),
                dyn_iobuf_rlen(&buf), err, err_cap)
            < 0) {
            dyn_iobuf_free(&buf);
            dyna_lockfile_free(lf);
            return NULL;
        }
        dyn_iobuf_free(&buf);
    }
    return lf;
}

void dyna_lockfile_free(DynaLockfile* lf)
{
    size_t i;
    if (!lf)
        return;
    for (i = 0; i < lf->count; i++)
        free(lf->entries[i].key);
    free(lf->entries);
    free(lf->lock_path);
    free(lf);
}

static int lockfile_key_valid(const char* key)
{
    const char* p;
    if (!key || !key[0])
        return 0;
    for (p = key; *p; p++) {
        if (*p == '\t' || *p == '\r' || *p == '\n')
            return 0;
    }
    return 1;
}

static void lockfile_key_for_path(const DynaLockfile* lf, const char* file_path,
    char* out, size_t out_cap)
{
    char resolved[PATH_MAX];
    const char* abs_p = realpath(file_path, resolved) ? resolved : file_path;
    size_t dlen = strlen(lf->lock_dir);

    if (dlen == 1u && lf->lock_dir[0] == '/') {
        if (abs_p[0] == '/' && abs_p[1] != '\0')
            snprintf(out, out_cap, "./%s", abs_p + 1u);
        else
            snprintf(out, out_cap, "%s", abs_p);
    } else if (dlen > 0u && strncmp(abs_p, lf->lock_dir, dlen) == 0 && abs_p[dlen] == '/') {
        snprintf(out, out_cap, "./%s", abs_p + dlen + 1u);
    } else {
        snprintf(out, out_cap, "%s", abs_p);
    }
}

static void sha256_to_hex(const uint8_t digest[32], char hex[65])
{
    static const char digits[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < 32u; i++) {
        hex[i * 2u] = digits[(digest[i] >> 4) & 0xfu];
        hex[i * 2u + 1u] = digits[digest[i] & 0xfu];
    }
    hex[64] = '\0';
}

int dyna_lockfile_check_or_record(DynaLockfile* lf, const char* file_path,
    const uint8_t* data, size_t len, char* err, size_t err_cap)
{
    char key[PATH_MAX + 4];
    uint8_t digest[32];
    char got_hex[65];
    size_t i;

    if (!lf)
        return 0;
    lockfile_key_for_path(lf, file_path, key, sizeof(key));
    if (!lockfile_key_valid(key)) {
        snprintf(err, err_cap, "invalid lockfile key containing control characters");
        return -1;
    }
    dyn_sha256(data, len, digest);
    sha256_to_hex(digest, got_hex);

    if (lf->write_mode) {
        if (lockfile_add_entry(lf, key, got_hex) < 0) {
            snprintf(err, err_cap, "out of memory recording lockfile entry");
            return -1;
        }
        return 0;
    }

    for (i = 0; i < lf->count; i++) {
        if (strcmp(lf->entries[i].key, key) == 0) {
            if (!dyn_ct_equal((const uint8_t*)lf->entries[i].hex,
                    (const uint8_t*)got_hex, 64u)) {
                snprintf(err, err_cap,
                    "SHA-256 mismatch for '%s': expected sha256:%s, got sha256:%s",
                    key, lf->entries[i].hex, got_hex);
                return -1;
            }
            return 0;
        }
    }
    snprintf(err, err_cap, "missing lockfile entry for '%s'", key);
    return -1;
}

static int lock_entry_cmp(const void* a, const void* b)
{
    const DynaLockEntry* ea = *(const DynaLockEntry* const*)a;
    const DynaLockEntry* eb = *(const DynaLockEntry* const*)b;
    return strcmp(ea->key, eb->key);
}

int dyna_lockfile_save(const DynaLockfile* lf, char* err, size_t err_cap)
{
    const DynaLockEntry** sorted = NULL;
    dyn_iobuf_t out;
    static const char header[] = "# dynajs lockfile v1\n";
    size_t i;
    int rc = -1;

    if (!lf || !lf->write_mode)
        return 0;
    dyn_iobuf_init(&out);
    if (dyn_iobuf_append(&out, header, sizeof(header) - 1u) < 0) {
        snprintf(err, err_cap, "out of memory writing lockfile");
        goto done;
    }
    if (lf->count > 0u) {
        sorted = (const DynaLockEntry**)malloc(lf->count * sizeof(*sorted));
        if (!sorted) {
            snprintf(err, err_cap, "out of memory sorting lockfile");
            goto done;
        }
        for (i = 0; i < lf->count; i++)
            sorted[i] = &lf->entries[i];
        qsort(sorted, lf->count, sizeof(*sorted), lock_entry_cmp);
        for (i = 0; i < lf->count; i++) {
            size_t klen;
            if (!lockfile_key_valid(sorted[i]->key)) {
                snprintf(err, err_cap, "invalid lockfile key containing control characters");
                goto done;
            }
            klen = strlen(sorted[i]->key);
            if (dyn_iobuf_append(&out, sorted[i]->key, klen) < 0
                || dyn_iobuf_append(&out, "\tsha256:", 8u) < 0
                || dyn_iobuf_append(&out, sorted[i]->hex, 64u) < 0
                || dyn_iobuf_append(&out, "\n", 1u) < 0) {
                snprintf(err, err_cap, "out of memory formatting lockfile");
                goto done;
            }
        }
    }
    if (dyn_io_write_whole_atomic(lf->lock_path, dyn_iobuf_rdata(&out),
            dyn_iobuf_rlen(&out), 0)
        < 0) {
        snprintf(err, err_cap, "cannot write lockfile '%s': %s",
            lf->lock_path, strerror(errno));
        goto done;
    }
    rc = 0;
done:
    free(sorted);
    dyn_iobuf_free(&out);
    return rc;
}
