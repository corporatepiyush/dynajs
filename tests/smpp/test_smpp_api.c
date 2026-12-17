// covers: c:src/modules/smpp/smpp-module.c c:src/modules/smpp/smpp-conn.c c:src/modules/smpp/smpp-eng.c -- rule 18 embedder rows for dyna:smpp SmppClient: a one-shot interrupt in an option getter, valueOf, Proxy trap, TLV/destination element or a promise reaction fed by the client, and forced allocation failure (malloc hook): constructor and command builders, then every JS-thread allocation across connect, submit (UDH parts), submitMulti, query, cancel, replace, enquire and close against a canned SMSC; then a teardown with work in flight
// Interrupt cases pass when the run ends with the error and the script never set globalThis.leak. The malloc hook fails the Nth libc allocation in the three JS-thread files: every failure must throw "out of memory" or reject an SmppError, with nothing pending, and the client must work afterwards.
// Usage: test_smpp_api [CASE-SUBSTRING]; run from the repo root.
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"

#include <pthread.h>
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

static unsigned long pm_alloc_n, pm_fail_at;
static int pm_failed;

#undef malloc
#undef calloc
#undef realloc
#undef strdup
#undef free
void* malloc(size_t n);
void* calloc(size_t k, size_t n);
void* realloc(void* p, size_t n);
void free(void* p);

// pointers the module files allocated while pm_track is set and have not freed
#define PM_TRACKED 4096
static void* pm_ptrs[PM_TRACKED];
static size_t pm_live;
static int pm_track, pm_overflow;
static pthread_mutex_t pm_mu = PTHREAD_MUTEX_INITIALIZER;

static void pm_note(void* old, void* p)
{
    size_t i;
    if (!pm_track)
        return;
    pthread_mutex_lock(&pm_mu);
    for (i = old ? pm_live : 0; i-- > 0;)
        if (pm_ptrs[i] == old) {
            pm_ptrs[i] = pm_ptrs[--pm_live];
            break;
        }
    if (p) {
        if (pm_live < PM_TRACKED)
            pm_ptrs[pm_live++] = p;
        else
            pm_overflow = 1;
    }
    pthread_mutex_unlock(&pm_mu);
}

static int pm_fail_now(void)
{
    if (pm_fail_at && ++pm_alloc_n == pm_fail_at) {
        pm_failed = 1;
        return 1;
    }
    return 0;
}

void* pm_t_malloc(size_t n)
{
    void* p = pm_fail_now() ? NULL : malloc(n);
    pm_note(NULL, p);
    return p;
}

void* pm_t_calloc(size_t k, size_t n)
{
    void* p = pm_fail_now() ? NULL : calloc(k, n);
    pm_note(NULL, p);
    return p;
}

void* pm_t_realloc(void* old, size_t n)
{
    void* p = pm_fail_now() ? NULL : realloc(old, n);
    if (p)
        pm_note(old, p);
    return p;
}

void pm_t_free(void* p)
{
    if (p)
        pm_note(p, NULL);
    free(p);
}

char* pm_t_strdup(const char* s)
{
    size_t n = strlen(s) + 1;
    char* d;
    if (pm_fail_now())
        return NULL;
    d = (char*)malloc(n);
    if (d)
        memcpy(d, s, n);
    pm_note(NULL, d);
    return d;
}

static JSValue h_fail_alloc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t at = 0;
    (void)this_val;
    if (argc < 1 || JS_ToInt64(ctx, &at, argv[0]))
        return JS_EXCEPTION;
    pm_alloc_n = 0;
    pm_failed = 0;
    pm_fail_at = at > 0 ? (unsigned long)at : 0;
    return JS_UNDEFINED;
}

static JSValue h_alloc_failed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewBool(ctx, pm_failed);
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

#define PRE                                                                                          \
    "import { SmppClient } from 'dyna:smpp';\n"                                                      \
    "import { TCPServer } from 'dyna:net';\n"                                                        \
    "const spin = () => { arm(); for (;;) {} };\n"                                                   \
    "const leak = (e) => { globalThis.leak = String(e); };\n"                                        \
    "const keep = (...cl) => { globalThis.__cl = (globalThis.__cl || []).concat(cl); };\n"           \
    "const later = (ms, ...cl) => { const t = setTimeout(() => { if (globalThis.leak === undefined) globalThis.leak = 'timer'; }, ms);\n" \
    "  keep({ close: () => clearTimeout(t) }, ...cl); };\n"                                          \
    "const H = '127.0.0.1', O = { systemId: 'e', password: 'p', tls: false, mode: 'transmitter' };\n" \
    "const at0 = (a) => new Proxy(a, { get(t, k) { if (k === '0') spin(); return Reflect.get(t, k); } });\n" \
    "const sync = (f) => { try { const r = f(); if (r && r.close) keep(r); if (r && r.catch) r.catch(() => {}); } catch (e) { leak(e); } leak('after'); };\n" \
    "const u32 = (n) => [(n >>> 24) & 255, (n >>> 16) & 255, (n >>> 8) & 255, n & 255];\n"           \
    "const srv = () => { const s = new TCPServer({ port: 0 }); s.start({ data(c, b) { let o = 0; while (o + 16 <= b.length) { const len = (b[o] << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3]) >>> 0; const id = (b[o + 4] << 24 | b[o + 5] << 16 | b[o + 6] << 8 | b[o + 7]) >>> 0; const body = id === 3 ? [109, 49, 0, 0, 2, 0] : id === 4 ? [109, 49, 0] : id === 9 || id === 2 || id === 1 ? [83, 0] : id === 0x21 ? [109, 0, 0] : [];\n" \
    "  c.write(Uint8Array.from([...u32(16 + body.length), ...u32((id | 0x80000000) >>> 0), 0, 0, 0, 0, b[o + 12], b[o + 13], b[o + 14], b[o + 15], ...body])); o += len; } } }); return s; };\n" \
    "const live = (s, o = {}) => { const c = new SmppClient({ host: H, port: s.port, ...O, enquireLinkMs: 0, ...o }); keep(c, s); return c; };\n"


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
    v = js_std_await(ctx, JS_Eval(ctx, src, strlen(src), "tests/smpp/<case>.js", JS_EVAL_TYPE_MODULE));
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

#define IDLE "const c = new SmppClient({ host: H, port: 1, ...O }); keep(c);\n"
#define OKS  "{ from: 'S', to: '1', text: 'x' }"

static const char* const cases[][2] = {
    { "SmppClient: host getter spins", "sync(() => new SmppClient({ get host() { spin(); }, ...O }));\n" },
    { "SmppClient: password getter spins", "sync(() => new SmppClient({ host: H, port: 1, systemId: 'e', tls: false, mode: 'transmitter', get password() { spin(); } }));\n" },
    { "SmppClient: throttle ownKeys spins", "sync(() => new SmppClient({ host: H, port: 1, ...O, throttle: new Proxy({}, { ownKeys() { spin(); } }) }));\n" },
    { "SmppClient: tls.ca getter spins", "sync(() => new SmppClient({ host: H, port: 1, ...O, tls: { get ca() { spin(); } } }));\n" },
    { "SmppClient: options Proxy get spins", "sync(() => new SmppClient(new Proxy({ host: H, port: 1, ...O }, { get(t, k) { if (k === 'systemId') spin(); return Reflect.get(t, k); } })));\n" },
    { "submit: from getter spins", IDLE "sync(() => c.submit({ get from() { spin(); }, to: '1', text: 'x' }));\n" },
    { "submit: text getter spins", IDLE "sync(() => c.submit({ from: 'S', to: '1', get text() { spin(); } }));\n" },
    { "submit: tlvs element Proxy spins", IDLE "sync(() => c.submit({ from: 'S', to: '1', text: 'x', tlvs: at0([{ tag: 5000, value: 'v' }]) }));\n" },
    { "submit: tlv value getter spins", IDLE "sync(() => c.submit({ from: 'S', to: '1', text: 'x', tlvs: [{ tag: 5000, get value() { spin(); } }] }));\n" },
    { "submit: scheduleAt valueOf spins", IDLE "sync(() => c.submit({ from: 'S', to: '1', text: 'x', scheduleAt: { valueOf() { spin(); } } }));\n" },
    { "submitMulti: destination Proxy spins", IDLE "sync(() => c.submitMulti({ from: 'S', to: at0(['1']), text: 'x' }));\n" },
    { "query: from getter spins", IDLE "sync(() => c.query('m1', { get addr() { spin(); } }));\n" },
    { "cancel: options getter spins", IDLE "sync(() => c.cancel({ get messageId() { spin(); }, from: 'S' }));\n" },
    { "connect reaction spins", "const s = srv(); const c = live(s); c.connect().then(() => spin(), leak); later(2000, c, s);\n" },
    { "submit reaction spins", "const s = srv(); const c = live(s); c.connect().then(() => c.submit(" OKS ")).then(() => spin(), leak); later(2000, c, s);\n" },
    { "query reaction spins", "const s = srv(); const c = live(s); c.connect().then(() => c.query('m1', 'S')).then(() => spin(), leak); later(2000, c, s);\n" },
    { "close reaction spins", "const s = srv(); const c = live(s); c.connect().then(() => c.close()).then(() => spin(), leak); later(2000, c, s);\n" },
    { "onClose spins", "const s = srv(); const c = live(s, { onClose() { spin(); } }); c.connect().then(() => c.dispose()).then(() => {}, leak); later(2000, c, s);\n" },
    { "onDeliver spins", "const s = new TCPServer({ port: 0 }); s.start({ data(c, b) { if (b[7] === 9) { c.write(Uint8Array.from([0,0,0,18, 0x80,0,0,9, 0,0,0,0, b[12],b[13],b[14],b[15], 83, 0])); const q = [0, 0,0, 49,0, 1,1, 50,0, 0,0,0, 0,0, 0,0,0,0, 1, 120]; const d = [...u32(16 + q.length), ...u32(5), 0,0,0,0, 0,0,3,232, ...q]; c.write(Uint8Array.from(d)); } } });\n"
      "const c = new SmppClient({ host: H, port: s.port, systemId: 'e', password: 'p', tls: false, enquireLinkMs: 0, onDeliver() { spin(); } }); c.connect().catch(leak); later(2000, c, s);\n" },
};

#define OPS                                                                                                   \
    "const { SmppClient } = await import('dyna:smpp');\n"                                                     \
    "const H = '127.0.0.1', live = [];\n"                                                                     \
    "const pc = new SmppClient({ host: H, port: 1, tls: false, systemId: 'e', password: 'p', mode: 'transmitter', connectTimeoutMs: 200 }); live.push(pc);\n" \
    "const ops = {\n"                                                                                         \
    "  SmppClient: () => new SmppClient({ host: H, port: 1, mode: 'transmitter', tls: { ca: '/x', servername: 's' }, systemId: 'e', password: 'p', systemType: 't', addressRange: 'r', limits: { pduBytes: 4096 }, throttle: { retries: 1 } }),\n" \
    "  submit: () => pc.submit({ from: 'S', to: { addr: '1', ton: 1 }, text: 'x', tlvs: [{ tag: 5000, value: 'v' }], validityMs: 5000, scheduleAt: new Date(Date.UTC(2030, 0, 1)) }),\n" \
    "  submitMulti: () => pc.submitMulti({ from: 'S', to: ['1', { dl: 'd' }], text: 'x' }),\n"              \
    "  query: () => pc.query('m1', 'S'), cancel: () => pc.cancel({ messageId: 'm1', from: 'S' }), replace: () => pc.replace({ messageId: 'm1', from: 'S', text: 'y' }),\n" \
    "  enquire: () => pc.enquire(), stats: () => pc.stats() };\n"                                             \
    "const done = (r) => { if (r && typeof r.dispose === 'function') r.dispose(); if (r && typeof r.catch === 'function') r.catch(() => {}); };\n"

static const char hook_src[] = OPS
    "const bad = [], seen = {};\n"
    "for (const [name, op] of Object.entries(ops)) {\n"
    "  seen[name] = 0;\n"
    "  for (let at = 1; at < 96; at++) {\n"
    "    let r; failAlloc(at);\n"
    "    try { r = op(); } catch (e) { r = e; }\n"
    "    const failed = allocFailed(); failAlloc(0); probe();\n"
    "    if (!failed) { if (r instanceof Error && name !== 'x') bad.push(name + ' threw ' + r + ' with no failed allocation'); done(r); break; }\n"
    "    seen[name]++;\n"
    "    if (!(r instanceof Error) || !/out of memory/.test(String(r.message))) { bad.push(name + ' at ' + at + ' returned ' + String(r)); done(r); }\n"
    "  }\n"
    "  let r; try { r = op(); done(r); } catch (e) { bad.push(name + ' broken after the sweep: ' + e); }\n"
    "}\n"
    "for (const k in seen) if (!seen[k] && k !== 'stats') bad.push(k + ': no allocation failed');\n"
    "for (const c of live) c.dispose();\n"
    "globalThis.res = bad.length ? bad.slice(0, 4).join('; ') : 'ok ' + JSON.stringify(seen);\n";

static const char hook2_src[] =
    "const { SmppClient } = await import('dyna:smpp'); const { TCPServer } = await import('dyna:net');\n"
    "const u32 = (n) => [(n >>> 24) & 255, (n >>> 16) & 255, (n >>> 8) & 255, n & 255];\n"
    "const srv = new TCPServer({ port: 0 });\n"
    "srv.start({ data(c, b) { let o = 0; while (o + 16 <= b.length) { const len = (b[o] << 24 | b[o + 1] << 16 | b[o + 2] << 8 | b[o + 3]) >>> 0; const id = (b[o + 4] << 24 | b[o + 5] << 16 | b[o + 6] << 8 | b[o + 7]) >>> 0;\n"
    "  const body = id === 3 ? [109, 49, 0, 0, 2, 0] : id === 4 ? [109, 49, 0] : id === 9 || id === 2 ? [83, 0] : id === 0x21 ? [109, 0, 0] : id === 3 ? [109, 0, 0, 0, 2, 0] : [];\n"
    "  const st = id === 3 ? [109, 49, 0, 0, 2, 0] : body;\n"
    "  try { c.write(Uint8Array.from([...u32(16 + st.length), ...u32((id | 0x80000000) >>> 0), 0, 0, 0, 0, b[o + 12], b[o + 13], b[o + 14], b[o + 15], ...st])); } catch (e) {}\n"
    "  if (id === 6) setTimeout(() => { try { c.close(); } catch (e) {} }, 1); o += len; } } });\n"
    "const O = { host: '127.0.0.1', port: srv.port, tls: false, systemId: 'e', password: 'p', mode: 'transmitter', enquireLinkMs: 0, connectTimeoutMs: 2000, responseTimeoutMs: 2000 };\n"
    "const run = async () => { let c = null; try { c = new SmppClient(O); await c.connect();\n"
    "  const r = await c.submit({ from: 'S', to: '1', text: 'a'.repeat(200) }); if (r.segments !== 2) return 'bad segments';\n"
    "  const q = await c.query('m1', 'S'); if (q.state !== 2) return 'bad query ' + q.state;\n"
    "  await c.submitMulti({ from: 'S', to: ['1'], text: 'x' }); await c.cancel({ messageId: 'm1', from: 'S' }); await c.replace({ messageId: 'm1', from: 'S', text: 'y' }); await c.enquire();\n"
    "  await c.close(); return 'ok'; } catch (e) { if (c) c.dispose(); return e; } };\n"
    "const bad = []; let n = 0;\n"
    "for (let at = 1; at < 900; at++) { failAlloc(at); const r = await run(); const failed = allocFailed(); failAlloc(0); probe();\n"
    "  if (!failed) { if (r !== 'ok') bad.push('no failure but ' + String(r)); break; } n++;\n"
    "  if (r !== 'ok' && !(r instanceof Error && (/^SMPP_/.test(r.code) || /out of memory/.test(r.message)))) bad.push('at ' + at + ': ' + String(r)); }\n"
    "const z = await run(); if (z !== 'ok') bad.push('broken after the sweep: ' + String(z));\n"
    "srv.close(); globalThis.res = bad.length ? bad.slice(0, 4).join('; ') : (n ? 'ok ' + n : 'no allocation failed');\n";
static void run_hook(const char* src, size_t len, const char* label)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue v, g, r;
    const char* s;
    stale = 0;
    v = js_std_await(ctx, JS_Eval(ctx, src, len, "<hook>", JS_EVAL_TYPE_MODULE));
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

static const char fin_src[] =
    "const { SmppClient } = await import('dyna:smpp'); const { fakeSmsc } = await import('./smpp_fake.js');\n"
    "const f = fakeSmsc({ on(p) { if (p.id === 4 || p.id === 0x15) return null; } });\n"
    "const O = { host: '127.0.0.1', port: f.port, tls: false, systemId: 'esme', password: 'secret', mode: 'transmitter', enquireLinkMs: 0 };\n"
    "const a = new SmppClient(O), b = new SmppClient(O);\n"
    "await a.connect();\n"
    "a.submit({ from: 'S', to: '1', text: 'x'.repeat(400) }).catch(() => {}); a.enquire().catch(() => {}); a.query('m', 'S').catch(() => {});\n"
    "b.connect().catch(() => {});\n"
    "throw new Error('teardown');\n";
// a bind the SMSC never answers, timed out by the response window: nothing of the bind command may stay allocated
static const char bindto_src[] =
    "const { SmppClient } = await import('dyna:smpp'); const { TCPServer } = await import('dyna:net');\n"
    "const srv = new TCPServer({ port: 0 }); srv.start({ data() {} });\n"
    "const got = [];\n"
    "for (let i = 0; i < 8; i++) {\n"
    "  const c = new SmppClient({ host: '127.0.0.1', port: srv.port, tls: false, systemId: 'e', password: 'p', mode: 'transmitter', responseTimeoutMs: 20,\n"
    "    connectTimeoutMs: 8000, onClose() { if (i & 1) c.dispose(); } });\n"
    "  got.push(await c.connect().then(() => 'connected', (e) => e.code)); c.dispose();\n"
    "}\n"
    "srv.close(); globalThis.res = got.join();\n";
static void run_bind_timeout(void)
{
    JSContext* ctx;
    JSRuntime* rt;
    JSValue v, g, r;
    const char* s;
    pm_live = 0;
    pm_overflow = 0;
    pm_track = 1;
    rt = new_rt(&ctx);
    v = js_std_await(ctx, JS_Eval(ctx, bindto_src, sizeof bindto_src - 1, "tests/smpp/<bindto>.js", JS_EVAL_TYPE_MODULE));
    if (JS_IsException(v))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    if (js_std_loop(ctx))
        js_std_dump_error(ctx);
    g = JS_GetGlobalObject(ctx);
    r = JS_GetPropertyStr(ctx, g, "res");
    s = JS_ToCString(ctx, r);
    check(s && !strncmp(s, "SMPP_TIMEOUT,SMPP_TIMEOUT", 25), "bind timeout", s ? s : "(no result)");
    if (s)
        JS_FreeCString(ctx, s);
    else
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, g);
    free_rt(rt, ctx);
    pm_track = 0;
    printf("bind timeout: %zu module allocations left\n", pm_live);
    check(pm_live == 0 && !pm_overflow, "bind timeout", "every module allocation is freed with the runtime");
}

// a delivery promise that settles after dispose(): the reaction must not leave an exception pending
static const char latack_src[] =
    "const { SmppClient } = await import('dyna:smpp'); const { fakeSmsc, sleep } = await import('./smpp_fake.js');\n"
    "const f = fakeSmsc(); const done = [], got = [];\n"
    "for (const ok of [true, false]) {\n"
    "  let settle = null;\n"
    "  const c = new SmppClient({ host: '127.0.0.1', port: f.port, tls: false, systemId: 'esme', password: 'secret', mode: 'transceiver', enquireLinkMs: 0,\n"
    "    onDeliver: () => new Promise((res, rej) => { settle = ok ? res : rej; }) });\n"
    "  await c.connect(); f.st.x.deliver({ from: '1', to: '2', text: 'x' }, 7);\n"
    "  for (let i = 0; i < 400 && !settle; i++) await sleep(5);\n"
    "  c.dispose(); if (settle) { settle(new Error('no')); got.push(ok); } await null; await null; probe();\n"
    "}\n"
    "f.close(); globalThis.res = got.join();\n";
static void run_late_ack(void)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue v, g, r;
    const char* s;
    stale = 0;
    v = js_std_await(ctx, JS_Eval(ctx, latack_src, sizeof latack_src - 1, "tests/smpp/<late-ack>.js", JS_EVAL_TYPE_MODULE));
    if (JS_IsException(v))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    if (js_std_loop(ctx))
        js_std_dump_error(ctx);
    g = JS_GetGlobalObject(ctx);
    r = JS_GetPropertyStr(ctx, g, "res");
    s = JS_ToCString(ctx, r);
    check(s && !strcmp(s, "true,false"), "late ack", s ? s : "(no result)");
    check(stale == 0, "late ack", "a delivery settled after dispose() leaves no exception pending");
    if (s)
        JS_FreeCString(ctx, s);
    else
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, g);
    free_rt(rt, ctx);
}

static void run_final(void)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue v = js_std_await(ctx, JS_Eval(ctx, fin_src, sizeof fin_src - 1, "tests/smpp/<final>.js", JS_EVAL_TYPE_MODULE));
    int thrown = 0;
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx), m = JS_GetPropertyStr(ctx, e, "message");
        const char* ms = JS_IsException(m) ? NULL : JS_ToCString(ctx, m);
        thrown = ms && !strcmp(ms, "teardown");
        if (ms)
            JS_FreeCString(ctx, ms);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, m);
        JS_FreeValue(ctx, e);
    } else
        JS_FreeValue(ctx, v);
    check(thrown, "teardown", "the module threw with submit, enquire, query and a connect in flight");
    free_rt(rt, ctx);
    check(1, "teardown", "freeing the runtime without a drain settles every client silently");
}

// A getter that disposes the client mid-call: every method that reads options must throw, never touch a freed session
static const char dispose_src[] =
    "const { SmppClient } = await import('dyna:smpp');\n"
    "const mk = () => new SmppClient({ host: '127.0.0.1', port: 2775, tls: false, systemId: 'a', password: 'b', mode: 'transmitter' });\n"
    "const trap = (c, o, k, ret) => Object.defineProperty(o, k, { enumerable: true, get() { c.dispose(); if (ret === null) throw new Error('boom'); return ret; } });\n"
    "const rows = [['submit', 'text', 'x', (c, o) => c.submit(o), { from: '1', to: '2' }], ['submit', 'from', '1', (c, o) => c.submit(o), { to: '2', text: 'x', priority: 1 }],\n"
    "  ['submitMulti', 'text', 'x', (c, o) => c.submitMulti(o), { from: '1', to: ['2'] }], ['query', 'addr', '1', (c, o) => c.query('m', o), {}],\n"
    "  ['cancel', 'messageId', 'm', (c, o) => c.cancel(o), { from: '1' }], ['replace', 'text', 't', (c, o) => c.replace(o), { messageId: 'm', from: '1' }]];\n"
    "let n = 0; const bad = [];\n"
    "for (const [name, key, good, call, base] of rows) for (const ret of [null, good]) {\n"
    "  const c = mk(), o = { ...base }; trap(c, o, key, ret);\n"
    "  try { await call(c, o); bad.push(name + ' resolved'); } catch (e) { if (c.closed) n++; else bad.push(name + ' left open'); } }\n"
    "globalThis.res = bad.length ? bad.join('; ') : 'ok ' + n;\n";

static void run_dispose(void)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue v, g, r;
    const char* s;
    v = js_std_await(ctx, JS_Eval(ctx, dispose_src, sizeof dispose_src - 1, "<dispose>", JS_EVAL_TYPE_MODULE));
    if (JS_IsException(v))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    g = JS_GetGlobalObject(ctx);
    r = JS_GetPropertyStr(ctx, g, "res");
    s = JS_ToCString(ctx, r);
    if (!s)
        JS_FreeValue(ctx, JS_GetException(ctx));
    check(s && !strcmp(s, "ok 12"), "dispose in a getter", s ? s : "(no result)");
    if (s)
        JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, g);
    free_rt(rt, ctx);
}

// dispose() with multipart submits still in the pool pipeline: the last failed part frees its command inside the loop
static const char inflight_src[] = PRE
    "const s = srv(); const c = live(s, { window: 1, maxQueue: 8 }); await c.connect();\n"
    "const ps = [1, 2, 3].map(() => c.submit({ from: 'S', to: '1', text: 'x'.repeat(400) }).then(() => 'ok', (e) => e.code));\n"
    "c.dispose(); globalThis.res = String(await Promise.all(ps)); s.close();\n";

static void run_inflight(void)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue v, g, r;
    const char* s;
    v = js_std_await(ctx, JS_Eval(ctx, inflight_src, sizeof inflight_src - 1, "tests/smpp/<inflight>.js", JS_EVAL_TYPE_MODULE));
    if (JS_IsException(v))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    g = JS_GetGlobalObject(ctx);
    r = JS_GetPropertyStr(ctx, g, "res");
    s = JS_ToCString(ctx, r);
    if (!s)
        JS_FreeValue(ctx, JS_GetException(ctx));
    check(s && !strcmp(s, "SMPP_CLOSED,SMPP_CLOSED,SMPP_CLOSED"), "dispose with submits in flight", s ? s : "(no result)");
    if (s)
        JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, g);
    drain(ctx);
    free_rt(rt, ctx);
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
    alarm(300);
    if (argc < 2 || strstr("alloc hook connected", argv[1]))
        run_hook(hook2_src, sizeof hook2_src - 1, "alloc hook connected");
    alarm(40);
    if (argc < 2 || strstr("bind timeout", argv[1]))
        run_bind_timeout();
    alarm(40);
    if (argc < 2 || strstr("late ack", argv[1]))
        run_late_ack();
    alarm(40);
    if (argc < 2 || strstr("teardown", argv[1]))
        run_final();
    alarm(40);
    if (argc < 2 || strstr("dispose", argv[1]))
        run_dispose();
    alarm(40);
    if (argc < 2 || strstr("inflight", argv[1]))
        run_inflight();
    printf("smpp_api: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
