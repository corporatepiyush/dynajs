// covers: c:src/parser/parser.inc.c -- one-shot interrupt at every poll of module loading and async (TLA) module evaluation
// Module graphs written under .obj/isweep-mod/: a TLA leaf, a sync parent and a TLA parent of it, a rejecting TLA
// dependency with sync and TLA parents, a sync body that throws after a TLA dependency, and a missing module.
// The interrupt must end the run from dynamic import, static import, the evaluate/fulfil/reject callbacks of async
// modules and the resolve/reject calls of import() promises; no case may turn it into a rejection.
// Also runs isweep_selftest(): the spawn verdict rules (exit status; planted leak on san) must hold.
// Class registration refused (posix_spawn children): with the class ids used up to 65536-k, every dyna:* import settles (loads, or rejects
// with InternalError "out of memory", never null; a load that succeeds registered every class) and js_std_add_helpers leaves a runtime that runs and frees.
// js_blob_install with every allocation failing in turn: no crash, and an installed File extends Blob.
// dyna:net, imap, smtp, pop3, ssh, dns, docdb, nn and the modules loading them are not in the list.
// Usage: test_module_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1); run from the repo root.
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"
#include "../../src/modules/libc/libc-internal.h"

#include <sys/stat.h>

#define D "'./.obj/isweep-mod/"

static const char* const files[][2] = {
    { "leaf.mjs", "await new Promise((r) => setTimeout(r, 0));\nexport const v = 1;\n" },
    { "sync-parent.mjs", "import { v } from './leaf.mjs';\nexport const w = v + 1;\n" },
    { "tla-parent.mjs", "import { v } from './leaf.mjs';\nawait 0;\nexport const z = v + 2;\n" },
    { "two-parents.mjs", "import { w } from './sync-parent.mjs';\nimport { z } from './tla-parent.mjs';\nexport const s = w + z;\n" },
    { "rej.mjs", "await new Promise((r) => setTimeout(r, 0));\nthrow new Error('dep');\n" },
    { "rej-sync-parent.mjs", "import './rej.mjs';\nexport const q = 1;\n" },
    { "rej-tla-parent.mjs", "import './rej-sync-parent.mjs';\nawait 0;\nexport const q2 = 1;\n" },
    { "sync-throw.mjs", "import { v } from './leaf.mjs';\nthrow new Error('sync ' + v);\n" },
    { "plain.mjs", "export const p = [1, 2, 3].map((x) => x * 2);\n" },
};

static const char* const cases[][2] = {
    { "dynamic import of a TLA leaf", "const m = await import(" D "leaf.mjs'); if (m.v !== 1) leak('v'); ok();\n" },
    { "dynamic import of a sync parent of a TLA leaf", "const m = await import(" D "sync-parent.mjs'); if (m.w !== 2) leak('w'); ok();\n" },
    { "dynamic import of a TLA parent of a TLA leaf", "const m = await import(" D "tla-parent.mjs'); if (m.z !== 3) leak('z'); ok();\n" },
    { "sync and TLA parents of one leaf", "const m = await import(" D "two-parents.mjs'); if (m.s !== 5) leak('s'); ok();\n" },
    { "rejecting TLA dependency", "await import(" D "rej-tla-parent.mjs').then(() => leak('no error'), ok);\n"
                                  "await import(" D "rej-sync-parent.mjs').then(() => leak('no error'), ok);\n" },
    { "sync body throws after a TLA dependency", "await import(" D "sync-throw.mjs').then(() => leak('no error'), ok);\n" },
    { "missing module rejects", "await import(" D "missing.mjs').then(() => leak('no error'), ok);\n" },
    { "import with attributes", "await import(" D "plain.mjs', { with: { type: 'js' } }).then(ok, leak);\n"
                                "await import(" D "plain.mjs', { with: 1 }).then(() => leak('no error'), ok);\n" },
    { "static import of a TLA graph", "import { s } from " D "two-parents.mjs';\nif (s !== 5) leak('s'); ok();\n" },
    { "concurrent dynamic imports", "const [a, b] = await Promise.all([import(" D "tla-parent.mjs'), import(" D "sync-parent.mjs')]); if (a.z + b.w !== 5) leak('sum'); ok();\n" },
};

static const char* const class_mods[] = {
    "ai", "args", "asn1", "async", "bench", "bytes", "compress", "config", "crypto", "csv", "dataframe", "decimal",
    "dkim", "encoding", "file", "ftp", "graph", "hash", "html", "http", "json", "log", "matcher", "mathx", "metrics",
    "ml", "netip", "nlp", "oauth2", "otp", "posix", "postgres", "protobuf", "proxy", "pty", "random", "schema",
    "scrape", "semver", "serialize", "sftp", "simd", "sqlite", "structures", "svg", "sys", "term", "time",
    "unicode", "url", "uuid", "validate", "vec", "webrtc", "wireguard", "xml", "yaml", "dns", "docdb", "net", "redis", "imap", "pop3", "smtp", "ssh", "nn", "cron", "jobqueue",
};

#define CLASS_HELPERS_MAX 96
#define CLASS_MOD_MAX 64

static const char class_probe[] =
    "for (const n of ['Blob', 'File', 'FileReader', 'Headers', 'FormData', 'AbortController', 'Response', 'Request', 'URL', 'URLSearchParams',\n"
    "    'TextEncoder', 'TextDecoder', 'ReadableStream', 'WritableStream', 'TransformStream', 'Worker', 'WebSocket']) {\n"
    "  if (typeof globalThis[n] !== 'function') continue;\n"
    "  try { const o = new globalThis[n](n === 'URL' || n === 'Request' ? 'http://a/' : n === 'File' ? [] : undefined, 'x'); Object.keys(o); } catch {}\n"
    "}\n"
    "for (const f of [() => new Blob(['a']).stream(), () => new Headers([['a', 'b']]).entries().next(), () => new URLSearchParams('a=1').entries().next(),\n"
    "    () => new Response('x').blob(), () => new File(['a'], 'n').slice(), () => new TextDecoder().decode(new TextEncoder().encode('a'))]) {\n"
    "  try { const r = f(); if (r && r.catch) r.catch(() => {}); } catch {}\n"
    "}\n";

static void class_burn(uint32_t keep)
{
    JSClassID id;
    do {
        id = 0;
        JS_NewClassID(&id);
    } while (id < 65535 - keep);
}

static int class_run(JSContext* ctx, const char* src)
{
    JSContext* pctx;
    JSValue v = JS_Eval(ctx, src, strlen(src), "<class>", JS_EVAL_TYPE_GLOBAL);
    int rc = JS_IsException(v) ? -1 : 0;
    if (rc)
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    while (JS_ExecutePendingJob(JS_GetRuntime(ctx), &pctx) != 0) {
    }
    return rc;
}

static int class_child(const char* mod, uint32_t keep)
{
    char src[512];
    const char* s;
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue g, r;
    int rc = 0;
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    class_burn(keep);
    if (mod) {
        snprintf(src, sizeof(src), "globalThis.r = 'pending'; import('dyna:%s').then(() => { r = 'ok'; },\n"
                                   "(e) => { r = e instanceof InternalError && e.message === 'out of memory' ? 'oom' : 'bad ' + String(e); });",
            mod);
        class_run(ctx, src);
        g = JS_GetGlobalObject(ctx);
        r = JS_GetPropertyStr(ctx, g, "r");
        s = JS_ToCString(ctx, r);
        rc = s && !strcmp(s, "ok") ? 0 : s && !strcmp(s, "oom") ? 10 : 11;
        if (rc == 11)
            printf("    dyna:%s keep=%u: %s\n", mod, keep, s ? s : "?");
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, g);
        if (rc == 0) {
            JSClassID next = 0;
            if (JS_NewClassID(&next) > 65536) {
                printf("    dyna:%s keep=%u: loaded with a class left unregistered\n", mod, keep);
                rc = 12;
            }
        }
    } else {
        js_std_add_helpers(ctx, 0, NULL);
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
        class_run(ctx, class_probe);
    }
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    fflush(stdout);
    return rc;
}

static int blob_child(long n)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx;
    JSValue g, blob, file, proto;
    int rc, hit;
    js_std_init_handlers(rt);
    ctx = JS_NewContext(rt);
    g = JS_GetGlobalObject(ctx);
    oomrt_fail_at = n;
    rc = js_blob_install(ctx, g);
    hit = oomrt_fail_at == 0;
    oomrt_fail_at = 0;
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    blob = JS_GetPropertyStr(ctx, g, "Blob");
    file = JS_GetPropertyStr(ctx, g, "File");
    if (rc == 0 && JS_IsFunction(ctx, file)) {
        proto = JS_GetPrototype(ctx, file);
        if (JS_VALUE_GET_PTR(proto) != JS_VALUE_GET_PTR(blob))
            return 20;
        JS_FreeValue(ctx, proto);
    }
    JS_FreeValue(ctx, blob);
    JS_FreeValue(ctx, file);
    JS_FreeValue(ctx, g);
    return hit ? 0 : 1;
}

static int class_wait(pid_t pid)
{
    int st = 0;
    if (pid < 0 || waitpid(pid, &st, 0) != pid)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
}

static pid_t class_spawn(const char* kind, const char* mod, long n)
{
    char flag[] = "--class-child", k[8], m[32], num[24];
    char* args[6];
    pid_t pid;
    snprintf(k, sizeof(k), "%s", kind);
    snprintf(m, sizeof(m), "%s", mod);
    snprintf(num, sizeof(num), "%ld", n);
    args[0] = isw_exe;
    args[1] = flag;
    args[2] = k;
    args[3] = m;
    args[4] = num;
    args[5] = NULL;
    fflush(stdout);
    return posix_spawn(&pid, isw_exe, NULL, NULL, args, environ) ? -1 : pid;
}

static void class_refusal_check(void)
{
    size_t i;
    long n;
    int rc = 0, loads = 0, refused = 0, fails = 0;
    uint32_t keep;
    pid_t pid;
    double t0 = isweep_now_ms();
    for (keep = 0; keep <= CLASS_HELPERS_MAX; keep++) {
        pid = class_spawn("helpers", "-", (long)keep);
        rc = class_wait(pid);
        if (rc != 0) {
            printf("  FAIL: [class refusal] helpers with %u class ids left: status %d\n", keep, rc);
            fails++;
        }
    }
    for (i = 0; i < sizeof(class_mods) / sizeof(class_mods[0]); i++) {
        for (keep = 0; keep <= CLASS_MOD_MAX; keep++) {
            pid = class_spawn("module", class_mods[i], (long)keep);
            rc = class_wait(pid);
            if (rc != 10)
                break;
            refused++;
        }
        if (rc != 0) {
            printf("  FAIL: [class refusal] dyna:%s with %u class ids left: status %d\n", class_mods[i], keep, rc);
            fails++;
        } else {
            loads++;
        }
    }
    printf("  %s: [class refusal] %d modules loaded after %d refusals, %d failures, %.1f s\n", fails ? "FAIL" : "ok", loads, refused, fails, (isweep_now_ms() - t0) / 1000);
    isw_fails += fails;
    t0 = isweep_now_ms();
    fails = 0;
    for (n = 1; n < 20000; n++) {
        pid = class_spawn("blob", "-", n);
        rc = class_wait(pid);
        if (rc == 1)
            break;
        if (rc != 0 && ++fails < 5)
            printf("  FAIL: [blob install] allocation %ld refused: status %d\n", n, rc);
    }
    printf("  %s: [blob install] %ld allocations swept, %d failures, %.1f s\n", fails || rc != 1 ? "FAIL" : "ok", n - 1, fails, (isweep_now_ms() - t0) / 1000);
    isw_fails += fails || rc != 1;
}

static int write_file(const char* dir, const char* name, const char* body)
{
    char path[256];
    FILE* f;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    f = fopen(path, "w");
    if (!f)
        return -1;
    fputs(body, f);
    return fclose(f);
}

int main(int argc, char** argv)
{
    size_t i;
    const char* dir = ".obj/isweep-mod";
    long max_n = getenv("ISWEEP_MAX") ? atol(getenv("ISWEEP_MAX")) : 20000;
    int erc;
    if (argc == 5 && !strcmp(argv[1], "--class-child")) {
        long n = atol(argv[4]);
        int rc = !strcmp(argv[2], "blob") ? blob_child(n) : class_child(strcmp(argv[3], "-") ? argv[3] : NULL, (uint32_t)n);
        fflush(stdout);
        _exit(rc);
    }
    erc = isweep_enter(argc, argv);
    if (erc != ISWEEP_PARENT)
        return erc;
    alarm(600);
    if (!getenv("ISWEEP_ONLY") || strstr("class refusal", getenv("ISWEEP_ONLY")))
        class_refusal_check();
    isw_fails += isweep_selftest();
    mkdir(dir, 0755);
    for (i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        if (write_file(dir, files[i][0], files[i][1]) < 0) {
            printf("FAIL: cannot write %s/%s\n", dir, files[i][0]);
            return 1;
        }
    }
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        isweep_case(cases[i][0], cases[i][1], max_n);
    for (i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        char path[256];
        snprintf(path, sizeof(path), "%s/%s", dir, files[i][0]);
        unlink(path);
    }
    rmdir(dir);
    isweep_leave_workdir();
    return isweep_report("module_isweep");
}
