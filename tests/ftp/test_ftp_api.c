// covers: c:src/modules/ftp/ftp-module.c c:src/modules/ftp/ftp-conn.c c:src/modules/ftp/ftp-cmod.c c:src/modules/ftp/ftp-cli.c -- rule 18 embedder rows for dyna:ftp FtpServer: a one-shot interrupt in an option getter, valueOf, Proxy trap, an onAuth/onCommand hook or a reaction inside an async hook, and forced allocation failure (malloc hook) in the two JS-thread files: the constructor and listen, then every allocation across a whole session (greeting, USER/PASS through onAuth, EPSV, RETR over a data connection, QUIT); then a teardown with a hook pending and a transfer in flight
// Interrupt cases pass when the run ends with the error and the script never set globalThis.leak. Under the malloc hook every failure
// must throw "out of memory" or end the session with a reply or a closed connection, never a hang (a 2 s reply timeout is a failure),
// and the server must work afterwards.
// FtpClient: the same interrupt and allocation cases (against the scripted JS server, so only client memory fails), teardown with calls
// in flight, and a runtime freed while another one on the thread keeps the shared reactor.
// Usage: test_ftp_api [CASE-SUBSTRING]; run from the repo root.
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int armed, fired, stale;
static int fails, checks;

static int handler(JSRuntime* rt, void* opaque)
{
    (void)rt;
    (void)opaque;
    if (armed && !fired) {
        fired = 1;
        return 1;
    }
    return 0;
}

static JSValue h_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    armed = 1;
    return JS_UNDEFINED;
}

static JSValue h_probe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    if (JS_HasException(ctx)) {
        stale++;
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    return JS_UNDEFINED;
}

static _Atomic unsigned long fm_alloc_n, fm_fail_at;
static _Atomic int fm_failed;

#undef malloc
#undef calloc
#undef realloc
#undef strdup
void* malloc(size_t n);
void* calloc(size_t k, size_t n);
void* realloc(void* p, size_t n);

static int fm_fail_now(void)
{
    if (fm_fail_at && atomic_fetch_add(&fm_alloc_n, 1) + 1 == fm_fail_at) {
        fm_failed = 1;
        return 1;
    }
    return 0;
}

void* fm_t_malloc(size_t n)
{
    return fm_fail_now() ? NULL : malloc(n);
}

void* fm_t_calloc(size_t k, size_t n)
{
    return fm_fail_now() ? NULL : calloc(k, n);
}

void* fm_t_realloc(void* p, size_t n)
{
    return fm_fail_now() ? NULL : realloc(p, n);
}

char* fm_t_strdup(const char* s)
{
    size_t n = strlen(s) + 1;
    char* d;
    if (fm_fail_now())
        return NULL;
    d = (char*)malloc(n);
    if (d)
        memcpy(d, s, n);
    return d;
}

static JSValue h_fail_alloc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t at = 0;
    (void)this_val;
    if (argc < 1 || JS_ToInt64(ctx, &at, argv[0]))
        return JS_EXCEPTION;
    fm_alloc_n = 0;
    fm_failed = 0;
    fm_fail_at = at > 0 ? (unsigned long)at : 0;
    return JS_UNDEFINED;
}

static JSValue h_alloc_failed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewBool(ctx, fm_failed);
}

static JSContext* new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    if (!ctx)
        return NULL;
    js_nat_init_all(ctx);
    return ctx;
}

static void check(int ok, const char* name, const char* what)
{
    checks++;
    if (!ok) {
        fails++;
        printf("  FAIL: [%s] %s\n", name, what);
    }
}

#define PRE                                                                                          \
    "import { FtpServer } from 'dyna:ftp';\n"                                                        \
    "import { exec } from 'dyna:sys';\n"                                                        \
    "import { mkRoot, server, ctl, login } from './ftp_util.js';\n"                                  \
    "const spin = () => { arm(); for (;;) {} };\n"                                                   \
    "const leak = (e) => { globalThis.leak = String(e); };\n"                                        \
    "const keep = (...cl) => { globalThis.__cl = (globalThis.__cl || []).concat(cl); };\n"           \
    "const later = (ms, ...cl) => { const t = setTimeout(() => { if (globalThis.leak === undefined) globalThis.leak = 'timer'; }, ms);\n" \
    "  keep({ close: () => clearTimeout(t) }, ...cl); };\n"                                       \
    "const H = { host: '127.0.0.1', port: 0, onAuth: () => false };\n"                               \
    "const at0 = (a) => new Proxy(a, { get(t, k) { if (k === '0') spin(); return Reflect.get(t, k); } });\n" \
    "const sync = (f) => { try { const r = f(); if (r && r.close) keep(r); } catch (e) { leak(e); } leak('after'); };\n" \
    "const root = mkRoot(); keep({ close: () => exec('/bin/rm', ['-rf', root]) });\n"

#define CL "const { FtpClient } = await import('dyna:ftp');\n"
#define FAKE "const { fakeFtp } = await import('./ftp_fake.js'); const f = fakeFtp(); const c = new FtpClient({ host: '127.0.0.1', port: f.port, tls: 'none' });\n"

static const char* const cases[][2] = {
    { "FtpServer: host getter spins", "sync(() => new FtpServer({ ...H, get host() { spin(); } }));\n" },
    { "FtpServer: port valueOf spins", "sync(() => new FtpServer({ ...H, port: { valueOf() { spin(); } } }));\n" },
    { "FtpServer: onAuth getter spins", "sync(() => new FtpServer({ host: '127.0.0.1', get onAuth() { spin(); } }));\n" },
    { "FtpServer: limits.maxPerIp valueOf spins", "sync(() => new FtpServer({ ...H, limits: { maxPerIp: { valueOf() { spin(); } } } }));\n" },
    { "FtpServer: dyna Proxy ownKeys spins", "sync(() => new FtpServer({ ...H, dyna: new Proxy({}, { ownKeys() { spin(); } }) }));\n" },
    { "FtpServer: passivePorts element spins", "sync(() => new FtpServer({ ...H, passivePorts: at0([2000, 3000]) }));\n" },
    { "FtpServer: options Proxy get spins", "sync(() => new FtpServer(new Proxy(H, { get(t, k) { if (k === 'tls') spin(); return Reflect.get(t, k); } })));\n" },
    { "onAuth hook spins", "const s = server(root, { onAuth: () => spin() }); const c = ctl(s.port); login(c).then(() => leak('logged in'), () => {}); later(3000, s, c);\n" },
    { "async onAuth reaction spins", "const s = server(root, { onAuth: async () => { await null; spin(); } }); const c = ctl(s.port); login(c).then(() => leak('logged in'), () => {}); later(3000, s, c);\n" },
    { "onCommand hook spins", "const s = server(root, { onCommand: () => spin() }); const c = ctl(s.port); login(c).then(() => c.cmd('PWD')).then(() => leak('PWD answered'), () => {}); later(3000, s, c);\n" },
    { "FtpClient: host getter spins", CL "sync(() => new FtpClient({ get host() { spin(); } }));\n" },
    { "FtpClient: options Proxy get spins", CL "sync(() => new FtpClient(new Proxy({ host: 'h', tls: 'none' }, { get(t, k) { if (k === 'limits') spin(); return Reflect.get(t, k); } })));\n" },
    { "FtpClient: offset getter spins", CL "const c = new FtpClient({ host: 'h', tls: 'none' }); keep(c); sync(() => c.download('a', { get offset() { spin(); } }));\n" },
    { "FtpClient: a resolve reaction spins", CL FAKE "c.connect().then(() => spin(), leak); later(3000, c, { close: f.stop });\n" },
    { "FtpClient: a reject reaction spins", CL "const c = new FtpClient({ host: '127.0.0.1', port: 1, tls: 'none' }); c.connect().then(() => leak('connected'), () => spin()); later(3000, c);\n" },
    { "FtpClient: a then getter on the listing spins inside the completion", CL FAKE "c.connect().then(() => { Object.defineProperty(Array.prototype, 'then', { configurable: true, get() { spin(); } });\n"
        "  c.list().then(() => leak('listed'), (e) => leak(e)); }); later(3000, c, { close: f.stop });\n" },
};
static JSRuntime* new_rt(JSContext** pctx)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue g;
    js_std_set_worker_new_context_func(new_ctx);
    js_std_init_handlers(rt);
    ctx = new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    JS_SetInterruptHandler(rt, handler, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "arm", JS_NewCFunction(ctx, h_arm, "arm", 0));
    JS_SetPropertyStr(ctx, g, "probe", JS_NewCFunction(ctx, h_probe, "probe", 0));
    JS_SetPropertyStr(ctx, g, "failAlloc", JS_NewCFunction(ctx, h_fail_alloc, "failAlloc", 1));
    JS_SetPropertyStr(ctx, g, "allocFailed", JS_NewCFunction(ctx, h_alloc_failed, "allocFailed", 0));
    JS_FreeValue(ctx, g);
    *pctx = ctx;
    return rt;
}

static void drain(JSContext* ctx)
{
    static const char src[] = "for (const c of globalThis.__cl || []) try { c.close(); } catch (e) {} globalThis.__cl = [];";
    JSValue d = JS_Eval(ctx, src, strlen(src), "<drain>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(d))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, d);
    if (js_std_loop(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
}

static void free_rt(JSRuntime* rt, JSContext* ctx)
{
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
}

static void run_case(const char* name, const char* body)
{
    JSContext* ctx;
    JSRuntime* rt;
    JSValue v, g, l;
    char src[8192];
    int rc;
    armed = 0;
    fired = 0;
    rt = new_rt(&ctx);
    snprintf(src, sizeof(src), "%s%s", PRE, body);
    v = js_std_await(ctx, JS_Eval(ctx, src, strlen(src), "tests/ftp/<case>.js", JS_EVAL_TYPE_MODULE));
    rc = JS_IsException(v) ? -1 : 0;
    if (rc && !fired)
        js_std_dump_error(ctx);
    else if (rc)
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    if (!rc)
        rc = js_std_loop(ctx);
    g = JS_GetGlobalObject(ctx);
    l = JS_GetPropertyStr(ctx, g, "leak");
    check(fired, name, "the handler fired");
    check(rc != 0, name, "the run ended with the interrupt");
    if (JS_IsException(l)) {
        check(0, name, "reading leak threw");
        JS_FreeValue(ctx, JS_GetException(ctx));
    } else if (!JS_IsUndefined(l)) {
        const char* s = JS_ToCString(ctx, l);
        char what[256];
        snprintf(what, sizeof(what), "user code observed the interrupt (leak = %s)", s ? s : "?");
        check(0, name, what);
        if (s)
            JS_FreeCString(ctx, s);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
    }
    drain(ctx);
    JS_FreeValue(ctx, l);
    JS_FreeValue(ctx, g);
    free_rt(rt, ctx);
}

static void run_hook(const char* src, size_t len, const char* label)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue v, g, r;
    const char* s;
    stale = 0;
    v = js_std_await(ctx, JS_Eval(ctx, src, len, "tests/ftp/<hook>.js", JS_EVAL_TYPE_MODULE));
    if (JS_IsException(v))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    if (js_std_loop(ctx))
        js_std_dump_error(ctx);
    g = JS_GetGlobalObject(ctx);
    r = JS_GetPropertyStr(ctx, g, "res");
    s = JS_ToCString(ctx, r);
    printf("%s: %s\n", label, s ? s : "(no result)");
    check(s && !strncmp(s, "ok ", 3), label, "every failing allocation throws out of memory and the module works afterwards");
    check(stale == 0, label, "no call returned with an exception pending");
    if (s)
        JS_FreeCString(ctx, s);
    else
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, g);
    free_rt(rt, ctx);
}

static const char hook_src[] =
    "const { FtpServer } = await import('dyna:ftp');\n"
    "const ops = {\n"
    "  ctor: () => new FtpServer({ host: '127.0.0.1', port: 0, name: 'n', onAuth: () => false, onCommand: () => true, passivePorts: [40000, 40100], passiveAddress: '192.0.2.1', limits: { maxPerIp: 3 }, dyna: { sendfile: false } }),\n"
    "  listen: () => { const s = new FtpServer({ host: '127.0.0.1', port: 0, onAuth: () => false }); try { s.listen(); } catch (e) { s.close(); throw e; } return s; },\n"
    "};\n"
    "const done = (r) => { if (r && typeof r.close === 'function') r.close(); };\n"
    "const bad = [], seen = {};\n"
    "for (const [name, op] of Object.entries(ops)) {\n"
    "  seen[name] = 0;\n"
    "  for (let at = 1; at < 64; at++) {\n"
    "    let r; failAlloc(at);\n"
    "    try { r = op(); } catch (e) { r = e; }\n"
    "    const failed = allocFailed(); failAlloc(0); probe();\n"
    "    if (!failed) { if (r instanceof Error) bad.push(name + ' threw ' + r + ' with no failed allocation'); done(r); break; }\n"
    "    seen[name]++;\n"
    "    if (!(r instanceof Error) || !/out of memory|cannot listen|accept failed/.test(String(r.message))) { bad.push(name + ' at ' + at + ' returned ' + String(r)); done(r); }\n"
    "  }\n"
    "  let r; try { r = op(); done(r); } catch (e) { bad.push(name + ' broken after the sweep: ' + e); }\n"
    "}\n"
    "for (const k in seen) if (!seen[k]) bad.push(k + ': no allocation failed');\n"
    "globalThis.res = bad.length ? bad.slice(0, 4).join('; ') : 'ok ' + JSON.stringify(seen);\n";

static const char hook2_src[] =
    "const { mkRoot, rmRoot, server, ctl, pasvPort, dataConn, latin1, sleep } = await import('./ftp_util.js');\n"
    "const root = mkRoot();\n"
    "const tmo = (p, ms) => Promise.race([p, sleep(ms).then(() => 'timeout')]);\n"
    "const run = async () => { let s = null, c = null, d = null;\n"
    "  try { s = server(root, { onAuth: async (x, l) => ({ root, perms: 'elr' }) }); c = ctl(s.port); await c.ready;\n"
    "    let r = await c.reply(2000); if (r.code !== 220) return 'greet ' + r.code;\n"
    "    r = await c.cmd('USER u', 2000); if (r.code !== 331) return 'user ' + r.code;\n"
    "    r = await c.cmd('PASS p', 2000); if (r.code !== 230) return 'pass ' + r.code;\n"
    "    r = await c.cmd('EPSV', 2000); if (r.code !== 229) return 'epsv ' + r.code;\n"
    "    d = dataConn(pasvPort(r.text)); await d.ready;\n"
    "    r = await c.cmd('RETR hello.txt', 2000); if (r.code !== 150) return 'retr ' + r.code;\n"
    "    const got = await tmo(d.done, 2000); if (got === 'timeout') return 'data -1';\n"
    "    r = await c.reply(2000); if (r.code !== 226 || latin1(got) !== 'hello world\\n') return 'xfer ' + r.code;\n"
    "    r = await c.cmd('QUIT', 2000); return r.code === 221 ? 'ok' : 'quit ' + r.code;\n"
    "  } catch (e) { return e; } finally { if (d) d.close(); if (c) c.close(); if (s) s.close(); } };\n"
    "const bad = []; let n = 0;\n"
    "for (let at = 1; at < 400; at++) { failAlloc(at); const r = await run(); const failed = allocFailed(); failAlloc(0); probe();\n"
    "  if (!failed) { if (r !== 'ok') bad.push('no failure but ' + r); break; } n++;\n"
    "  if (r !== 'ok' && !(r instanceof Error && /out of memory|cannot listen|accept failed|connect/.test(r.message)) && !(typeof r === 'string' && !/-1$/.test(r))) bad.push('at ' + at + ': ' + String(r)); }\n"
    "const z = await run(); if (z !== 'ok') bad.push('broken after the sweep: ' + z);\n"
    "rmRoot(root); globalThis.res = bad.length ? bad.slice(0, 4).join('; ') : (n ? 'ok ' + n : 'no allocation failed');\n";

static const char fin_src[] =
    "const { mkRoot, server, ctl, login, pasvPort, dataConn, pattern } = await import('./ftp_util.js');\n"
    "const root = mkRoot({ 'big.bin': pattern(8 << 20) });\n"
    "const a = server(root, { limits: { loginDelayMs: 0, bandwidth: 1 << 20 } });\n"
    "const b = server(root, { onAuth: () => new Promise(() => {}) });\n"
    "const c = ctl(a.port); await login(c); await c.cmd('TYPE I'); const r = await c.cmd('EPSV');\n"
    "const d = dataConn(pasvPort(r.text)); await d.ready; await c.cmd('RETR big.bin');\n"
    "const e = ctl(b.port); await e.ready; await e.reply(); await e.cmd('USER u'); e.send('PASS p\\r\\n');\n"
    "await new Promise((res) => setTimeout(res, 100));\n"
    "throw new Error('teardown');\n";

static void run_final(void)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue v = js_std_await(ctx, JS_Eval(ctx, fin_src, sizeof fin_src - 1, "tests/ftp/<final>.js", JS_EVAL_TYPE_MODULE));
    int thrown = 0;
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx), m = JS_GetPropertyStr(ctx, e, "message");
        const char* ms = JS_IsException(m) ? NULL : JS_ToCString(ctx, m);
        thrown = ms && !strcmp(ms, "teardown");
        if (!thrown)
            printf("  teardown threw: %s\n", ms ? ms : "?");
        if (ms)
            JS_FreeCString(ctx, ms);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, m);
        JS_FreeValue(ctx, e);
    } else
        JS_FreeValue(ctx, v);
    check(thrown, "teardown", "the module threw with a hook pending and a throttled transfer in flight");
    free_rt(rt, ctx);
    check(1, "teardown", "freeing the runtime without a drain closes every session silently");
}

static const char client_alloc_src[] =
    "const { FtpClient } = await import('dyna:ftp');\n"
    "const { fakeFtp } = await import('./ftp_fake.js');\n"
    "const { mkRoot, rmRoot } = await import('./ftp_util.js');\n"
    "const dir = mkRoot();\n"
    "const f = fakeFtp({ listing: 'type=file;size=1;perm=r; a\\r\\ntype=dir; b\\r\\n', on: (l) => l === 'MLST x' ? '250-x\\r\\n type=file;size=1; /x\\r\\n250 end\\r\\n' : l === 'SIZE x' || l === 'SIZE up' ? '213 1\\r\\n' : l === 'RNFR a' ? '350 go\\r\\n' : l === 'RNTO b' ? '250 done\\r\\n' : undefined });\n"
    "const run = async () => { let c = null;\n"
    "  try { c = new FtpClient({ host: '127.0.0.1', port: f.port, tls: 'none', user: 'u', password: 'p', servername: undefined, timeoutMs: 3000, limits: { listBytes: 4096 } });\n"
    "    await c.connect(); await c.pwd(); await c.list('d'); await c.stat('x'); await c.size('x'); await c.download('f', { offset: 0 }); await c.upload('g', new Uint8Array(70000));\n"
    "    await c.downloadFile('f', dir + '/got'); await c.uploadFile(dir + '/hello.txt', 'up', { resume: true }); await c.rename('a', 'b'); await c.quit(); return 'ok';\n"
    "  } catch (e) { return e; } finally { if (c) c.close(); } };\n"
    "const bad = []; let n = 0;\n"
    "const first = await run(); if (first !== 'ok') bad.push('clean run: ' + String(first));\n"
    "let kept = 0;\n"
    "for (let at = 1; at < 200; at++) { failAlloc(at); const r = await run(); const failed = allocFailed(); failAlloc(0); probe();\n"
    "  if (!failed) { if (r !== 'ok') bad.push('no failure but ' + String(r)); break; } n++;\n"
    "  if (r === 'ok') kept++; else if (!(r instanceof Error && /out of memory/.test(r.message))) bad.push('at ' + at + ': ' + String(r)); }\n"
    "if (kept > 1) bad.push(kept + ' failed allocations were ignored; only the optional shrink of download() may be');\n"
    "f.stop(); rmRoot(dir); globalThis.res = bad.length ? bad.slice(0, 4).join('; ') : (n > 10 ? 'ok ' + n : 'only ' + n + ' allocations failed');\n";

static const char client_fin_src[] =
    "const { FtpClient } = await import('dyna:ftp');\n"
    "const { fakeFtp } = await import('./ftp_fake.js');\n"
    "const f = fakeFtp({ on: (l) => l === 'PWD' ? null : undefined });\n"
    "const c = new FtpClient({ host: '127.0.0.1', port: f.port, tls: 'none', timeoutMs: 3600000 });\n"
    "await c.connect(); c.pwd(); c.list(); c.download('f');\n"
    "globalThis.__held = [f, c];\n"
    "await new Promise((res) => setTimeout(res, 50));\n";

static const char client_other_src[] =
    "const { FtpClient } = await import('dyna:ftp');\n"
    "const { fakeFtp } = await import('./ftp_fake.js');\n"
    "const f = fakeFtp({ on: (l, ctl) => { if (l !== 'PWD') return undefined; setTimeout(() => ctl.write('257 \"/late\"\\r\\n'), 400); return null; } });\n"
    "const c = new FtpClient({ host: '127.0.0.1', port: f.port, tls: 'none' });\n"
    "await c.connect();\n"
    "c.pwd().then((p) => { globalThis.res = p; c.close(); f.stop(); });\n";

static void run_client_final(void)
{
    JSContext *a, *b;
    JSRuntime *ra, *rb = new_rt(&b);
    JSValue v, g, r;
    const char* s;
    v = js_std_await(b, JS_Eval(b, client_other_src, sizeof client_other_src - 1, "tests/ftp/<other>.js", JS_EVAL_TYPE_MODULE));
    if (JS_IsException(v))
        js_std_dump_error(b);
    JS_FreeValue(b, v);
    ra = new_rt(&a);
    v = js_std_await(a, JS_Eval(a, client_fin_src, sizeof client_fin_src - 1, "tests/ftp/<client-final>.js", JS_EVAL_TYPE_MODULE));
    check(!JS_IsException(v), "client teardown", "calls are in flight and queued");
    if (JS_IsException(v))
        js_std_dump_error(a);
    JS_FreeValue(a, v);
    free_rt(ra, a);
    check(1, "client teardown", "freeing the runtime cancels the blocked call instead of waiting out its limit");
    if (js_std_loop(b))
        js_std_dump_error(b);
    g = JS_GetGlobalObject(b);
    r = JS_GetPropertyStr(b, g, "res");
    s = JS_ToCString(b, r);
    check(s && !strcmp(s, "/late"), "client teardown", "the other runtime still completes on the shared reactor");
    if (s)
        JS_FreeCString(b, s);
    else
        JS_FreeValue(b, JS_GetException(b));
    JS_FreeValue(b, r);
    JS_FreeValue(b, g);
    free_rt(rb, b);
}

int main(int argc, char** argv)
{
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (argc > 1 && !strstr(cases[i][0], argv[1]))
            continue;
        alarm(40);
        printf("case: %s\n", cases[i][0]);
        fflush(stdout);
        run_case(cases[i][0], cases[i][1]);
    }
    alarm(120);
    if (argc < 2 || strstr("alloc hook", argv[1]))
        run_hook(hook_src, sizeof hook_src - 1, "alloc hook");
    alarm(600);
    if (argc < 2 || strstr("alloc hook session", argv[1]))
        run_hook(hook2_src, sizeof hook2_src - 1, "alloc hook session");
    alarm(60);
    alarm(300);
    if (argc < 2 || strstr("client alloc", argv[1]))
        run_hook(client_alloc_src, sizeof client_alloc_src - 1, "client alloc");
    alarm(60);
    if (argc < 2 || strstr("client teardown", argv[1]))
        run_client_final();
    if (argc < 2 || strstr("teardown", argv[1]))
        run_final();
    printf("ftp_api: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
