// covers: c:src/modules/fido/fido-module.c c:src/modules/fido/fido-ossl.c c:src/core/ctapk/ctap-client.c c:src/core/ctapk/ctap-msg.c
// The blocking HID path through a C loopback key (off the JS thread; cancel, close, interrupt and runtime shutdown end it),
// a one-shot interrupt at every hostile hook, and every allocation failure.  Usage: test_fido_api [CASE-SUBSTRING]
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include "core/dyn-ctapk.h"

#include <openssl/sha.h>

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern const ctap_io_t* fido_test_io;

static int armed, fired, stale;
static int fails, checks;

static long long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void nap_ms(int ms)
{
    struct timespec t;
    t.tv_sec = ms / 1000;
    t.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&t, NULL);
}

/* The loopback key: written and read by the fiber's worker thread; the atomics are what the main thread reads. */
static struct {
    ctap_rx_t rx;
    uint8_t out[16][CTAP_PKT];
    size_t head, tail;
    long long ready_at;
    int delay_ms;
    int hang_init;
    atomic_int hang;
    atomic_int cancels;
    atomic_int waiting;
} key;

static void key_queue(uint32_t cid, uint8_t cmd, const uint8_t* m, size_t n)
{
    size_t i;
    for (i = 0; i < ctap_hid_npackets(n) && key.tail - key.head < 16; i++)
        ctap_hid_pack(key.out[key.tail++ % 16], cid, cmd, m, n, i);
}

static const uint8_t info_reply[] = { 0x00, 0xA2, 0x01, 0x81, 0x68, 'F', 'I', 'D', 'O', '_', '2', '_', '1', 0x03, 0x50,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };

/* made, first, next: the replies to commands 1, 2 and 8; built once in main, before any failure is armed. */
static dyn_sb_t made, first, next;

/* authData for rp id "x.y": user present, with the attested credential when `attested`. */
static void key_authdata(dyn_sb_t* b, int attested)
{
    static const uint8_t count[4] = { 0, 0, 0, 7 }, aaguid[16] = { 1 }, id[16] = { 0x42 }, x[32] = { 9 };
    uint8_t h[32];
    dyn_sb_t ad;
    SHA256((const uint8_t*)"x.y", 3, h);
    dyn_sb_init(&ad);
    dyn_sb_put(&ad, (const char*)h, 32);
    dyn_sb_putc(&ad, attested ? 0x41 : 0x01);
    dyn_sb_put(&ad, (const char*)count, 4);
    if (attested) {
        dyn_sb_put(&ad, (const char*)aaguid, 16);
        dyn_sb_putc(&ad, 0);
        dyn_sb_putc(&ad, 16);
        dyn_sb_put(&ad, (const char*)id, 16);
        wak_w_head(&ad, 5, 4);
        wak_w_int(&ad, 1);
        wak_w_int(&ad, 1);
        wak_w_int(&ad, 3);
        wak_w_int(&ad, -8);
        wak_w_int(&ad, -1);
        wak_w_int(&ad, 6);
        wak_w_int(&ad, -2);
        wak_w_bytes(&ad, x, 32);
    }
    wak_w_bytes(b, (const uint8_t*)ad.p, ad.n);
    dyn_sb_free(&ad);
}

static void key_build(dyn_sb_t* b, unsigned cmd)
{
    static const uint8_t id[16] = { 0x42 }, sig[64] = { 3 };
    dyn_sb_init(b);
    dyn_sb_putc(b, 0);
    if (cmd == 1) {
        wak_w_head(b, 5, 3);
        wak_w_int(b, 1);
        wak_w_text(b, "none", 4);
        wak_w_int(b, 2);
        key_authdata(b, 1);
        wak_w_int(b, 3);
        wak_w_head(b, 5, 0);
        return;
    }
    wak_w_head(b, 5, cmd == 2 ? 5 : 4);
    wak_w_int(b, 1);
    wak_w_head(b, 5, 2);
    wak_w_text(b, "id", 2);
    wak_w_bytes(b, id, 16);
    wak_w_text(b, "type", 4);
    wak_w_text(b, "public-key", 10);
    wak_w_int(b, 2);
    key_authdata(b, 0);
    wak_w_int(b, 3);
    wak_w_bytes(b, sig, 64);
    wak_w_int(b, 4);
    wak_w_head(b, 5, 2);
    wak_w_text(b, "id", 2);
    wak_w_bytes(b, id, 4);
    wak_w_text(b, "name", 4);
    wak_w_text(b, "u", 1);
    if (cmd == 2) {
        wak_w_int(b, 5);
        wak_w_int(b, 2);
    }
}

static void key_command(uint32_t cid, const uint8_t* req, size_t n)
{
    static const uint8_t none[] = { 0x2E };
    unsigned cmd = n ? req[0] : 0;
    const dyn_sb_t* b = cmd == 1 ? &made : (cmd == 2 ? &first : (cmd == 8 ? &next : NULL));
    size_t i;
    for (i = 0; cmd == 2 && i + 7 <= n; i++) {
        if (!memcmp(req + i, "no.such", 7)) {
            key_queue(cid, CTAPHID_CBOR, none, 1);
            return;
        }
    }
    key.ready_at = now_ms() + key.delay_ms;
    if (b)
        key_queue(cid, CTAPHID_CBOR, (const uint8_t*)b->p, b->n);
    else
        key_queue(cid, CTAPHID_CBOR, info_reply, sizeof info_reply);
}

static int key_send(void* u, const uint8_t pkt[CTAP_PKT])
{
    uint32_t cid = (uint32_t)pkt[0] << 24 | (uint32_t)pkt[1] << 16 | (uint32_t)pkt[2] << 8 | pkt[3];
    (void)u;
    if (pkt[4] == (0x80 | CTAPHID_CANCEL)) {
        static const uint8_t cancelled[] = { 0x2D };
        atomic_fetch_add(&key.cancels, 1);
        key.ready_at = 0;
        key_queue(cid, CTAPHID_CBOR, cancelled, 1);
        return 0;
    }
    if (pkt[4] & 0x80) {
        ctap_rx_reset(&key.rx, cid);
        key.head = key.tail = 0;
    }
    if (ctap_rx_feed(&key.rx, pkt) != 1)
        return 0;
    if (key.rx.cmd == CTAPHID_INIT) {
        uint8_t r[17] = { 0 };
        memcpy(r, key.rx.buf, 8);
        r[11] = 9;
        r[12] = 2;
        r[16] = 0x04;
        if (!key.hang_init)
            key_queue(CTAP_BROADCAST, CTAPHID_INIT, r, sizeof r);
    } else if (!atomic_load(&key.hang)) {
        key_command(cid, key.rx.buf, key.rx.total);
    }
    return 0;
}

static int key_recv(void* u, uint8_t pkt[CTAP_PKT], int timeout_ms)
{
    (void)u;
    if (key.head < key.tail && now_ms() >= key.ready_at) {
        memcpy(pkt, key.out[key.head++ % 16], CTAP_PKT);
        return 1;
    }
    atomic_store(&key.waiting, 1);
    nap_ms(timeout_ms);
    return 0;
}

static const ctap_io_t key_io = { NULL, key_send, key_recv, NULL, NULL };

static void key_reset(int delay_ms, int hang, int hang_init)
{
    memset(&key.rx, 0, sizeof key.rx);
    key.head = key.tail = 0;
    key.ready_at = 0;
    key.delay_ms = delay_ms;
    key.hang_init = hang_init;
    atomic_store(&key.hang, hang);
    atomic_store(&key.cancels, 0);
    atomic_store(&key.waiting, 0);
}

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

static atomic_ulong pm_alloc_n;
static unsigned long pm_fail_at;
static atomic_int pm_failed;

#undef malloc
#undef calloc
#undef realloc
void* malloc(size_t n);
void* calloc(size_t k, size_t n);
void* realloc(void* p, size_t n);

static int pm_fail_now(void)
{
    if (pm_fail_at && atomic_fetch_add(&pm_alloc_n, 1) + 1 == pm_fail_at) {
        atomic_store(&pm_failed, 1);
        return 1;
    }
    return 0;
}

void* pm_t_malloc(size_t n)
{
    return pm_fail_now() ? NULL : malloc(n);
}

void* pm_t_calloc(size_t k, size_t n)
{
    return pm_fail_now() ? NULL : calloc(k, n);
}

void* pm_t_realloc(void* p, size_t n)
{
    return pm_fail_now() ? NULL : realloc(p, n);
}

static JSValue h_fail_alloc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t at = 0;
    (void)this_val;
    if (argc < 1 || JS_ToInt64(ctx, &at, argv[0]))
        return JS_EXCEPTION;
    atomic_store(&pm_alloc_n, 0);
    atomic_store(&pm_failed, 0);
    pm_fail_at = at > 0 ? (unsigned long)at : 0;
    return JS_UNDEFINED;
}

static JSValue h_alloc_failed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewBool(ctx, atomic_load(&pm_failed));
}

/* The engine's allocator: engineFail(n) makes its n-th allocation from now fail once; 0 disarms. */
static unsigned long ej_n, ej_at;
static int ej_failed;

static int ej_fail_now(void)
{
    if (ej_at && ++ej_n == ej_at) {
        ej_failed = 1;
        return 1;
    }
    return 0;
}

static void* ej_malloc(JSMallocState* s, size_t n)
{
    (void)s;
    return ej_fail_now() ? NULL : malloc(n);
}

static void ej_free(JSMallocState* s, void* p)
{
    (void)s;
    free(p);
}

static void* ej_realloc(JSMallocState* s, void* p, size_t n)
{
    (void)s;
    return ej_fail_now() ? NULL : realloc(p, n);
}

static const JSMallocFunctions ej_mf = { ej_malloc, ej_free, ej_realloc, NULL };
static int ej_engine;

static JSValue h_engine_fail(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t at = 0;
    int hit = ej_failed;
    (void)this_val;
    if (argc < 1 || JS_ToInt64(ctx, &at, argv[0]))
        return JS_EXCEPTION;
    ej_n = 0;
    ej_failed = 0;
    ej_at = at > 0 ? (unsigned long)at : 0;
    return JS_NewBool(ctx, hit);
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
    JSRuntime* rt = ej_engine ? JS_NewRuntime2(&ej_mf, NULL) : JS_NewRuntime();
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
    JS_SetPropertyStr(ctx, g, "engineFail", JS_NewCFunction(ctx, h_engine_fail, "engineFail", 1));
    JS_FreeValue(ctx, g);
    *pctx = ctx;
    return rt;
}

static void free_rt(JSRuntime* rt, JSContext* ctx)
{
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
}

/* Evaluates a module, runs the loop until it settles; returns 0, or -1 when it threw. */
static int eval(JSContext* ctx, const char* src)
{
    JSValue v = js_std_await(ctx, JS_Eval(ctx, src, strlen(src), "tests/fido/<case>.js", JS_EVAL_TYPE_MODULE));
    int rc = JS_IsException(v) ? -1 : 0;
    if (rc && !fired)
        js_std_dump_error(ctx);
    else if (rc)
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    return rc;
}

static int global_is(JSContext* ctx, const char* name, const char* want)
{
    JSValue g = JS_GetGlobalObject(ctx), v = JS_GetPropertyStr(ctx, g, name);
    const char* s = JS_ToCString(ctx, v);
    int ok = s && !strcmp(s, want);
    if (!ok)
        printf("  %s = %s\n", name, s ? s : "(none)");
    if (s)
        JS_FreeCString(ctx, s);
    else
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, g);
    return ok;
}

#define HEAD "const F = await import('dyna:fido');\nconst a = new F.Authenticator('loopback');\n"

typedef struct {
    const char* name;
    int delay_ms, hang, hang_init, cancels;
    const char* body;
} native_case;

static const native_case native_cases[] = {
    { "the JS thread keeps running while the key is silent", 400, 0, 0, 0,
        "let ticks = 0; const h = setInterval(() => ticks++, 10);\n"
        "const i = await a.getInfo(); clearInterval(h);\n"
        "globalThis.res = i.versions[0] === 'FIDO_2_1' && ticks >= 2 ? 'ok' : 'ticks ' + ticks;\n" },
    { "cancel() ends a blocked read", 0, 1, 0, 1,
        "setTimeout(() => a.cancel(), 60);\n"
        "try { await a.getInfo(); } catch (e) { globalThis.res = e.code === 'CANCELLED' ? 'ok' : e.code; }\n" },
    { "cancel() during channel allocation sends no CANCEL", 0, 0, 1, 0,
        "setTimeout(() => a.cancel(), 60);\n"
        "try { await a.getInfo(); } catch (e) { globalThis.res = e.code === 'CANCELLED' ? 'ok' : e.code; }\n" },
    { "close() ends a blocked read, the object dropped and collected", 0, 1, 0, 1,
        "let b = new F.Authenticator('loopback'); const p = b.getInfo(); const c = a.getInfo();\n"
        "setTimeout(() => { b.close(); b = null; }, 60);\n"
        "try { await p; } catch (e) { globalThis.res = e.code === 'CANCELLED' ? 'ok' : e.code; }\n"
        "a.close(); await c.catch(() => {});\n" },
    { "timeoutMs bounds a blocked read", 0, 1, 0, 1,
        "const t = Date.now();\n"
        "try { await a.getInfo({ timeoutMs: 100 }); } catch (e) { const d = Date.now() - t;\n"
        "  globalThis.res = e.code === 'TIMEOUT' && d >= 95 && d < 3000 ? 'ok' : e.code + ' ' + d; }\n" },
    { "makeCredential and getAssertion run off the JS thread", 100, 0, 0, 0,
        "let ticks = 0; const h = setInterval(() => ticks++, 10), z = new Uint8Array(32);\n"
        "const c = await a.makeCredential({ clientDataHash: z, rp: { id: 'x.y' }, user: { id: z } });\n"
        "const g = await a.getAssertion({ rpId: 'x.y', clientDataHash: z }); clearInterval(h);\n"
        "globalThis.res = c.algorithm === -8 && c.credentialId.length === 16 && g.length === 2 && g[1].user.name === 'u' && ticks >= 2\n"
        "  ? 'ok' : JSON.stringify([c.algorithm, g.length, ticks]);\n" },
    { "BUSY while a native call runs", 200, 0, 0, 0,
        "const p = a.getInfo(); let code; await a.getInfo().catch((e) => code = e.code); await p;\n"
        "globalThis.res = code === 'BUSY' && (await a.getInfo()).aaguid.startsWith('0101') ? 'ok' : String(code);\n" },
};

static void run_native(const native_case* c)
{
    static char src[4096];
    JSContext* ctx;
    JSRuntime* rt;
    long long t0 = now_ms();
    armed = fired = 0;
    key_reset(c->delay_ms, c->hang, c->hang_init);
    rt = new_rt(&ctx);
    snprintf(src, sizeof src, "%s%s", HEAD, c->body);
    check(eval(ctx, src) == 0, c->name, "the module ran");
    check(global_is(ctx, "res", "ok"), c->name, "result");
    check(c->cancels ? atomic_load(&key.cancels) >= c->cancels : atomic_load(&key.cancels) == 0, c->name, "CANCEL packets");
    free_rt(rt, ctx);
    check(now_ms() - t0 < 10000, c->name, "ended in time");
}

/* interrupt: the script is terminated while the worker is blocked; shutdown: the runtime is freed under a running call. */
static void run_teardown(const char* name, const char* body, int interrupt)
{
    static char src[4096];
    JSContext* ctx;
    JSRuntime* rt;
    long long t0;
    int rc, i;
    armed = fired = 0;
    key_reset(0, 1, 0);
    rt = new_rt(&ctx);
    snprintf(src, sizeof src, "%s%s", HEAD, body);
    rc = eval(ctx, src);
    if (interrupt)
        check(fired && rc != 0, name, "the interrupt ended the run");
    else
        check(rc == 0, name, "the module ran");
    for (i = 0; i < 500 && !atomic_load(&key.waiting); i++)
        nap_ms(10);
    check(atomic_load(&key.waiting), name, "the worker is blocked in a read");
    t0 = now_ms();
    free_rt(rt, ctx);
    check(now_ms() - t0 < 5000, name, "teardown did not wait for the 30 s deadline");
    check(atomic_load(&key.cancels) == 1, name, "the key was told to stop");
}

#define PRE                                                                                                \
    "const F = await import('dyna:fido'); const S = await import('./soft_fido.js');\n"                     \
    "function spin() { arm(); for (;;) {} }\n"                                                             \
    "const leak = (e) => { globalThis.leak = String(e); };\n"                                              \
    "const s = new S.SoftFido(), a = new F.Authenticator(s.transport), h = new Uint8Array(32);\n"          \
    "const mk = { clientDataHash: h, rp: { id: 'example.com' }, user: { id: new Uint8Array(4) } };\n"      \
    "const ga = { rpId: 'example.com', clientDataHash: h };\n"                                             \
    "const trap = (o, k) => new Proxy(o, { get(t, p) { if (p === k) spin(); return Reflect.get(t, p); } });\n" \
    "const run = async (f) => { try { await f(); } catch (e) { leak(e); } leak('after'); };\n"

static const char* const interrupt_cases[][2] = {
    { "makeCredential: an option getter spins", "await run(() => a.makeCredential(trap(mk, 'rp')));\n" },
    { "makeCredential: a user getter spins", "await run(() => a.makeCredential({ ...mk, user: trap(mk.user, 'id') }));\n" },
    { "makeCredential: an excludeList element spins", "await run(() => a.makeCredential({ ...mk, excludeList: trap([h], '0') }));\n" },
    { "getAssertion: the pin getter spins", "await run(() => a.getAssertion(trap(ga, 'pin')));\n" },
    { "getInfo: the options getter spins", "await run(() => a.getInfo(trap({}, 'timeoutMs')));\n" },
    { "transport.write spins", "await run(() => new F.Authenticator({ read: s.transport.read, write: spin }).getInfo());\n" },
    { "transport.read spins", "await run(() => new F.Authenticator({ read: spin, write: s.transport.write }).getInfo());\n" },
    { "constructor: a transport getter spins", "await run(() => new F.Authenticator(trap(s.transport, 'write')));\n" },
};

static void run_interrupt(const char* name, const char* body)
{
    static char src[4096];
    JSContext* ctx;
    JSRuntime* rt;
    JSValue g, l;
    int rc;
    armed = fired = 0;
    rt = new_rt(&ctx);
    snprintf(src, sizeof src, "%s%s", PRE, body);
    rc = eval(ctx, src);
    g = JS_GetGlobalObject(ctx);
    l = JS_GetPropertyStr(ctx, g, "leak");
    check(fired, name, "the handler fired");
    check(rc != 0, name, "the run ended with the interrupt");
    check(JS_IsUndefined(l), name, "user code never observed the interrupt");
    JS_FreeValue(ctx, l);
    JS_FreeValue(ctx, g);
    free_rt(rt, ctx);
}

static const char hook_src[] =
    "const F = await import('dyna:fido'); const S = await import('./soft_fido.js');\n"
    "const s = new S.SoftFido({ pin: '12\\u00e934' }), h = new Uint8Array(32);\n"
    "const a = new F.Authenticator(s.transport), n = new F.Authenticator('loopback');\n"
    "const user = { id: new Uint8Array(4), name: 'n', displayName: 'd' };\n"
    "const cred = await a.makeCredential({ clientDataHash: h, rp: { id: 'x.y' }, user, pin: '12e\\u030134', residentKey: true });\n"
    "const ops = [['ctor', () => new F.Authenticator(s.transport)], ['info', () => a.getInfo()], ['native', () => n.getInfo()],\n"
    "  ['make', () => a.makeCredential({ clientDataHash: h, rp: { id: 'x.y', name: 'x' }, user, pin: '12e\\u030134', excludeList: [h] })],\n"
    "  ['get', () => a.getAssertion({ rpId: 'x.y', clientDataHash: h, pin: '12e\\u030134' })],\n"
    "  ['status', () => a.getAssertion({ rpId: 'no.such', clientDataHash: h }).then(() => { throw new Error('resolved'); },\n"
    "    (e) => { if (e.code !== 'NO_CREDENTIALS' || e.name !== 'FidoError' || e.status !== 46 || !e.message) throw e; })]];\n"
    "let total = 0; const bad = [];\n"
    "for (const [name, op] of ops) { await op();\n"
    "  for (let at = 1; at < 200; at++) { s.partial = null; s.queue.length = 0; failAlloc(at); let e; try { await op(); } catch (x) { e = x; }\n"
    "    const failed = allocFailed(); failAlloc(0); probe();\n"
    "    if (!failed) { if (e) bad.push(name + ' no failure but ' + e); break; } total++;\n"
    "    if (e && !/out of memory/i.test(e.message)) bad.push(name + ' at ' + at + ': ' + e.message);\n"
    "    if (!e && name !== 'status') bad.push(name + ' at ' + at + ': a failed allocation was swallowed'); }\n"
    "  s.partial = null; s.queue.length = 0; await op(); }\n"
    "globalThis.res = bad.length ? bad.slice(0, 6).join('; ') : (total > 20 ? 'ok' : 'only ' + total);\n"
    "globalThis.total = total;\n";

static void run_hook(void)
{
    JSContext* ctx;
    JSRuntime* rt;
    stale = 0;
    armed = fired = 0;
    key_reset(0, 0, 0);
    rt = new_rt(&ctx);
    check(eval(ctx, hook_src) == 0, "alloc hook", "the module ran");
    check(global_is(ctx, "res", "ok"), "alloc hook", "every failing allocation throws out of memory and the call works afterwards");
    check(stale == 0, "alloc hook", "no call returned with an exception pending");
    free_rt(rt, ctx);
}

static const char engine_src[] =
    "const F = await import('dyna:fido');\n"
    "const n = new F.Authenticator('loopback'), h = new Uint8Array(32);\n"
    "const ops = [['ctor', async () => new F.Authenticator('p')], ['info', () => n.getInfo()], ['list', () => F.listDevices()],\n"
    "  ['make', () => n.makeCredential({ clientDataHash: h, rp: { id: 'x.y' }, user: { id: h } })],\n"
    "  ['get', () => n.getAssertion({ rpId: 'x.y', clientDataHash: h })],\n"
    "  ['status', () => n.getAssertion({ rpId: 'no.such', clientDataHash: h }).catch((e) => { if (e.code !== 'NO_CREDENTIALS') throw e; })],\n"
    "  ['busy', async () => { const p = n.getInfo(); try { await n.getInfo(); } catch (e) { if (e.code !== 'BUSY') throw e; } await p; }]];\n"
    "let hits = 0;\n"
    "for (const [name, op] of ops) {\n"
    "  await op();\n"
    "  for (let at = 1; at < 20000; at += 1 + (at >> 6)) {\n"
    "    globalThis.where = name + ' ' + at;\n"
    "    try { engineFail(at); await op(); } catch (x) {}\n"
    "    const hit = engineFail(0); probe(); if (!hit) break; hits++;\n"
    "    for (let k = 0; ; k++) { await new Promise((r) => setTimeout(r, 2));\n"
    "      try { await n.getInfo(); break; } catch (x) { if (x.code !== 'BUSY' || k > 500) throw x; } } }\n"
    "  await op(); }\n"
    "globalThis.res = hits > 100 ? 'ok' : 'only ' + hits;\n";

/* Any engine allocation may fail: no crash, no leak (checked by the runtime at teardown), and the next call works. */
static void run_engine(void)
{
    JSContext* ctx;
    JSRuntime* rt;
    armed = fired = 0;
    key_reset(0, 0, 0);
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    ej_engine = 1;
    rt = new_rt(&ctx);
    ej_engine = 0;
    unsetenv("DYNAJS_MALLOC_POOLS");
    if (eval(ctx, engine_src)) {
        global_is(ctx, "where", "");
        check(0, "engine allocator", "the module ran");
    }
    check(global_is(ctx, "res", "ok"), "engine allocator", "every call works after a failed allocation");
    free_rt(rt, ctx);
}

static int wanted(int argc, char** argv, const char* name)
{
    return argc < 2 || strstr(name, argv[1]) != NULL;
}

int main(int argc, char** argv)
{
    size_t i;
    setvbuf(stdout, NULL, _IONBF, 0);
    fido_test_io = &key_io;
    key_build(&made, 1);
    key_build(&first, 2);
    key_build(&next, 8);
    for (i = 0; i < sizeof native_cases / sizeof native_cases[0]; i++) {
        alarm(60);
        if (wanted(argc, argv, native_cases[i].name))
            run_native(&native_cases[i]);
    }
    alarm(60);
    if (wanted(argc, argv, "interrupt while blocked"))
        run_teardown("interrupt while blocked", "const p = a.getInfo(); arm(); for (;;) {}\n", 1);
    alarm(60);
    if (wanted(argc, argv, "shutdown while blocked"))
        run_teardown("shutdown while blocked", "a.getInfo().catch(() => {});\n", 0);
    for (i = 0; i < sizeof interrupt_cases / sizeof interrupt_cases[0]; i++) {
        alarm(60);
        if (wanted(argc, argv, interrupt_cases[i][0]))
            run_interrupt(interrupt_cases[i][0], interrupt_cases[i][1]);
    }
    alarm(300);
    if (wanted(argc, argv, "alloc hook"))
        run_hook();
    alarm(300);
    if (wanted(argc, argv, "engine allocator"))
        run_engine();
    dyn_sb_free(&made);
    dyn_sb_free(&first);
    dyn_sb_free(&next);
    printf("fido_api: %d checks, %d failed\n", checks, fails);
    return fails || !checks ? 1 : 0;
}
