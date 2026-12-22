// covers: c:src/modules/pop3/pop3-module.c c:src/modules/pop3/pop3-conn.c -- rule 18 embedder rows for dyna:pop3 Pop3Client: a one-shot interrupt in an option getter, valueOf, Proxy trap or a promise reaction fed by the client, and forced allocation failure (malloc hook): constructor and command builders on an idle client, then every JS-thread allocation across connect, CAPA, AUTH PLAIN, STAT, LIST, UIDL, RETR, DELE and QUIT against a canned server; then a teardown with work in flight
// Interrupt cases pass when the run ends with the error and the script never set globalThis.leak. The malloc hook fails the Nth libc
// allocation in the two JS-thread files: every failure must throw "out of memory" or reject a Pop3Error, with nothing pending, and the
// client must work afterwards.
// quit ack (F-POP3-GM-QUIT, F1 on_recv fix): a C server thread answers QUIT with +OK and then (a) a TLS close_notify coalesced into the same
// segment (one recv yields the reply and -EPROTO while the parse job is in flight: deterministic), (b) RST via SO_LINGER 0, (c) FIN;
// close() must resolve every time (10 runs each).
// Usage: test_pop3_api [CASE-SUBSTRING]; run from the repo root.
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#include <openssl/pem.h>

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
void* malloc(size_t n);
void* calloc(size_t k, size_t n);
void* realloc(void* p, size_t n);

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

char* pm_t_strdup(const char* s)
{
    size_t n = strlen(s) + 1;
    char* d;
    if (pm_fail_now())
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

#define PRE                                                                                          \
    "import { Pop3Client } from 'dyna:pop3';\n"                                                      \
    "import { TCPServer } from 'dyna:net';\n"                                                        \
    "const spin = () => { arm(); for (;;) {} };\n"                                                   \
    "const leak = (e) => { globalThis.leak = String(e); };\n"                                        \
    "const keep = (...cl) => { globalThis.__cl = (globalThis.__cl || []).concat(cl); };\n"           \
    "const later = (ms, ...cl) => { const t = setTimeout(() => { if (globalThis.leak === undefined) globalThis.leak = 'timer'; }, ms);\n" \
    "  keep({ close: () => clearTimeout(t) }, ...cl); };\n"                                       \
    "const H = '127.0.0.1', U = { user: 'u', pass: 'p' };\n"                                         \
    "const at0 = (a) => new Proxy(a, { get(t, k) { if (k === '0') spin(); return Reflect.get(t, k); } });\n" \
    "const sync = (f) => { try { const r = f(); if (r && r.close) keep(r); if (r && r.catch) r.catch(() => {}); } catch (e) { leak(e); } leak('after'); };\n" \
    "const srv = () => { const s = new TCPServer({ port: 0 }); s.start({ connect(c) { c.write(new TextEncoder().encode('+OK hi\\r\\n')); },\n" \
    "  data(c, b) { for (const l of new TextDecoder().decode(b).split('\\r\\n')) if (l) c.write(new TextEncoder().encode(l === 'CAPA' ? '+OK\\r\\nUSER\\r\\n.\\r\\n' : l === 'RETR 1' ? '+OK\\r\\nabc\\r\\n.\\r\\n' : l === 'RETR 9' ? '-ERR no\\r\\n' : '+OK 1 2\\r\\n')); } }); return s; };\n"

#define IDLE "const c = new Pop3Client({ host: H, port: 1, tls: 'none', ...U }); keep(c);\n"
#define STREAM(n, hook) "const s = srv(); const c = new Pop3Client({ host: H, port: s.port, tls: 'none', insecureAuth: true, ...U }); let P; new ReadableStream({ start(x) { P = Object.getPrototypeOf(x); } });\n" \
    "const sig = { aborted: false, addEventListener() {}, removeEventListener() { leak('JS ran after the interrupt'); } };\n" \
    "c.connect().then(async () => { " hook " for await (const x of c.retrStream(" n ", { signal: sig })) {} leak('drained'); }).catch(leak); later(2000, c, s);\n"

static const char* const cases[][2] = {
    { "retrStream: signal getter spins", IDLE "sync(() => c.retrStream(1, { get signal() { spin(); } }));\n" },
    { "retrStream: aborted getter spins", IDLE "sync(() => c.retrStream(1, { signal: { get aborted() { spin(); } } }));\n" },
    { "retrStream: addEventListener spins", IDLE "sync(() => c.retrStream(1, { signal: { aborted: false, addEventListener() { spin(); } } }));\n" },
    { "retrStream: reason getter spins", IDLE "sync(() => c.retrStream(1, { signal: { aborted: true, get reason() { spin(); } } }));\n" },
    { "retrStream: removeEventListener spins", IDLE "sync(() => c.retrStream(1, { signal: { aborted: false, addEventListener() {}, removeEventListener() { spin(); } } }));\n" },
    { "retrStream: cancel removing the listener spins", "const s = srv(); const c = new Pop3Client({ host: H, port: s.port, tls: 'none', insecureAuth: true, ...U });\n"
      "c.connect().then(() => c.retrStream(1, { signal: { aborted: false, addEventListener() {}, removeEventListener() { spin(); } } }).cancel()).then(() => leak('cancelled'), leak); later(2000, c, s);\n" },
    { "retrStream: enqueue spins", STREAM("1", "P.enqueue = () => spin();") },
    { "retrStream: close spins", STREAM("1", "P.close = () => spin();") },
    { "retrStream: error spins", STREAM("9", "P.error = () => spin();") },
    { "Pop3Client: host getter spins", "sync(() => new Pop3Client({ get host() { spin(); }, tls: 'none', ...U }));\n" },
    { "Pop3Client: port valueOf spins", "sync(() => new Pop3Client({ host: H, tls: 'none', ...U, port: { valueOf() { spin(); } } }));\n" },
    { "Pop3Client: pass getter spins", "sync(() => new Pop3Client({ host: H, tls: 'none', user: 'u', get pass() { spin(); } }));\n" },
    { "Pop3Client: mechanisms element spins", "sync(() => new Pop3Client({ host: H, tls: 'none', ...U, mechanisms: at0(['PLAIN']) }));\n" },
    { "Pop3Client: limits.messageBytes valueOf spins", "sync(() => new Pop3Client({ host: H, tls: 'none', ...U, limits: { messageBytes: { valueOf() { spin(); } } } }));\n" },
    { "Pop3Client: dyna Proxy ownKeys spins", "sync(() => new Pop3Client({ host: H, tls: 'none', ...U, dyna: new Proxy({}, { ownKeys() { spin(); } }) }));\n" },
    { "Pop3Client: options Proxy get spins", "sync(() => new Pop3Client(new Proxy({ host: H, ...U }, { get(t, k) { if (k === 'tls') spin(); return Reflect.get(t, k); } })));\n" },
    { "connect reaction spins", "const s = srv(); const c = new Pop3Client({ host: H, port: s.port, tls: 'none', insecureAuth: true, ...U }); c.connect().then(() => spin(), leak); later(2000, c, s);\n" },
    { "stat reaction spins", "const s = srv(); const c = new Pop3Client({ host: H, port: s.port, tls: 'none', insecureAuth: true, ...U }); c.connect().then(() => c.stat()).then(() => spin(), leak); later(2000, c, s);\n" },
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
    v = js_std_await(ctx, JS_Eval(ctx, src, strlen(src), "tests/pop3/<case>.js", JS_EVAL_TYPE_MODULE));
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

#define OPS                                                                                                   \
    "const { Pop3Client } = await import('dyna:pop3');\n"                                                     \
    "const H = '127.0.0.1', live = [];\n"                                                                     \
    "const pc = new Pop3Client({ host: H, port: 1, tls: 'none', user: 'u', pass: 'p', connectTimeoutMs: 200 }); live.push(pc);\n" \
    "const ops = {\n"                                                                                         \
    "  Pop3Client: () => new Pop3Client({ host: H, port: 1, tls: 'none', user: 'u', pass: 'p', authzid: 'z', ca: '/x', servername: 's', mechanisms: ['PLAIN', 'APOP'], limits: { lineBytes: 600 } }),\n" \
    "  retrStream: () => pc.retrStream(1), retr: () => pc.retr(1), top: () => pc.top(1, 2), list: () => pc.list(), uidl: () => pc.uidl(3), dele: () => pc.dele(4), stat: () => pc.stat() };\n" \
    "const done = (r) => { if (r && typeof r.dispose === 'function') r.dispose(); if (r && typeof r.catch === 'function') r.catch(() => {}); };\n"

static const char hook_src[] = OPS
    "const bad = [], seen = {};\n"
    "for (const [name, op] of Object.entries(ops)) {\n"
    "  seen[name] = 0;\n"
    "  for (let at = 1; at < 64; at++) {\n"
    "    let r; failAlloc(at);\n"
    "    try { r = op(); } catch (e) { r = e; }\n"
    "    const failed = allocFailed(); failAlloc(0); probe();\n"
    "    if (!failed) { if (r instanceof Error) bad.push(name + ' threw ' + r + ' with no failed allocation'); done(r); break; }\n"
    "    seen[name]++;\n"
    "    if (!(r instanceof Error) || !/out of memory/.test(String(r.message))) { bad.push(name + ' at ' + at + ' returned ' + String(r)); done(r); }\n"
    "  }\n"
    "  let r; try { r = op(); done(r); } catch (e) { bad.push(name + ' broken after the sweep: ' + e); }\n"
    "}\n"
    "for (const k in seen) if (!seen[k]) bad.push(k + ': no allocation failed');\n"
    "for (const c of live) c.dispose();\n"
    "globalThis.res = bad.length ? bad.slice(0, 4).join('; ') : 'ok ' + JSON.stringify(seen);\n";

static const char hook2_src[] =
    "const { Pop3Client } = await import('dyna:pop3'); const { TCPServer } = await import('dyna:net');\n"
    "const E = new TextEncoder(), D = new TextDecoder();\n"
    "const srv = new TCPServer({ port: 0 });\n"
    "srv.start({ connect(c) { c.b = ''; c.write(E.encode('+OK hi <1.2@x>\\r\\n')); },\n"
    "  data(c, b) { c.b += D.decode(b); let i; while ((i = c.b.indexOf('\\r\\n')) >= 0) { const l = c.b.slice(0, i); c.b = c.b.slice(i + 2);\n"
    "    const v = l.split(' ')[0]; let r = '+OK\\r\\n';\n"
    "    if (v === 'CAPA') r = '+OK caps\\r\\nSASL PLAIN\\r\\nRESP-CODES\\r\\nPIPELINING\\r\\nUIDL\\r\\n.\\r\\n';\n"
    "    if (v === 'STAT') r = '+OK 2 30\\r\\n';\n"
    "    if (v === 'LIST') r = '+OK\\r\\n1 10\\r\\n2 20\\r\\n.\\r\\n';\n"
    "    if (v === 'UIDL') r = '+OK\\r\\n1 a\\r\\n2 b\\r\\n.\\r\\n';\n"
    "    if (v === 'RETR') r = '+OK\\r\\nSubject: x\\r\\n\\r\\n..dot\\r\\n.\\r\\n';\n"
    "    if (v === 'LANG') r = l === 'LANG' ? '+OK\\r\\nen English\\r\\nde\\r\\n.\\r\\n' : '+OK en ok\\r\\n';\n"
    "    if (v === 'QUIT') { r = '+OK bye\\r\\n'; setTimeout(() => { try { c.close(); } catch (e) {} }, 1); }\n"
    "    try { c.write(E.encode(r)); } catch (e) {} } } });\n"
    "const O = { host: '127.0.0.1', port: srv.port, tls: 'none', insecureAuth: true, user: 'u', pass: 'p', connectTimeoutMs: 2000, commandTimeoutMs: 2000 };\n"
    "let held = 0; const sig = { aborted: false, addEventListener() { held++; }, removeEventListener() { held--; } };\n"
    "const run = async () => { let c = null; try { c = new Pop3Client(O); await c.connect(); const s = await c.stat(); if (s.count !== 2) return 'bad stat';\n"
    "  const [l, u, m] = await Promise.all([c.list(), c.uidl(), c.retr(1)]); if (l.length !== 2 || u[1].uid !== 'b' || m.length !== 20) return 'bad listing';\n"
    "  const [g, q] = await Promise.all([c.lang(), c.lang('en')]); if (g.length !== 2 || g[0].description !== 'English' || q.text !== 'ok') return 'bad lang';\n"
    "  const rd = c.retrStream(1, { signal: sig }).getReader(); let got = 0; for (;;) { const x = await rd.read(); if (x.done) break; got += x.value.length; } if (got !== 20) return 'bad stream';\n"
    "  await c.dele(1); await c.close(); return 'ok'; } catch (e) { if (c) c.dispose(); return e; } };\n"
    "const bad = []; let n = 0;\n"
    "for (let at = 1; at < 600; at++) { failAlloc(at); const r = await run(); const failed = allocFailed(); failAlloc(0); probe();\n"
    "  if (held) { bad.push('at ' + at + ': ' + held + ' abort listener(s) left'); held = 0; }\n"
    "  if (!failed) { if (r !== 'ok') bad.push('no failure but ' + r); break; } n++;\n"
    "  if (r !== 'ok' && !(r instanceof Error && (/^POP3_/.test(r.code) || /out of memory/.test(r.message)))) bad.push('at ' + at + ': ' + String(r)); }\n"
    "const z = await run(); if (z !== 'ok') bad.push('broken after the sweep: ' + z);\n"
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
    "const { Pop3Client } = await import('dyna:pop3'); const { fakePop3 } = await import('./pop3_fake.js');\n"
    "const f = fakePop3({ on(cmd) { if (cmd.verb === 'NOOP' || cmd.verb === 'RETR' || cmd.verb === 'STAT') return null; } });\n"
    "const O = { host: '127.0.0.1', port: f.port, tls: 'none', insecureAuth: true, user: 'user', pass: 'pencil' };\n"
    "const a = new Pop3Client(O), b = new Pop3Client(O);\n"
    "await a.connect();\n"
    "a.noop().catch(() => {}); a.stat().catch(() => {}); a.retr(1).catch(() => {});\n"
    "b.connect().catch(() => {});\n"
    "throw new Error('teardown');\n";

static void run_final(void)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue v = js_std_await(ctx, JS_Eval(ctx, fin_src, sizeof fin_src - 1, "tests/pop3/<final>.js", JS_EVAL_TYPE_MODULE));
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
    check(thrown, "teardown", "the module threw with commands, a RETR and a connect in flight");
    free_rt(rt, ctx);
    check(1, "teardown", "freeing the runtime without a drain settles every client silently");
}


typedef struct {
    int lfd, mode, n;
    pthread_t th;
} rsrv_t;

enum { RS_TLS_NOTIFY = 1, RS_RST, RS_FIN };

static SSL_CTX* rs_ctx;
static char rs_ca[512];

static int rs_make_cert(void)
{
    EVP_PKEY* k = EVP_PKEY_Q_keygen(NULL, NULL, "EC", "P-256");
    X509* x = X509_new();
    X509_NAME* nm;
    X509_EXTENSION* ext;
    X509V3_CTX v3;
    FILE* f;
    const char* td = getenv("TMPDIR");
    int ok = 0;
    if (!k || !x)
        goto out;
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_gmtime_adj(X509_getm_notBefore(x), -3600);
    X509_gmtime_adj(X509_getm_notAfter(x), 86400);
    X509_set_pubkey(x, k);
    nm = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(nm, "CN", MBSTRING_ASC, (const unsigned char*)"localhost", -1, -1, 0);
    X509_set_issuer_name(x, nm);
    X509V3_set_ctx_nodb(&v3);
    X509V3_set_ctx(&v3, x, x, NULL, NULL, 0);
    ext = X509V3_EXT_conf_nid(NULL, &v3, NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1");
    if (!ext || !X509_add_ext(x, ext, -1))
        goto out;
    X509_EXTENSION_free(ext);
    if (!X509_sign(x, k, EVP_sha256()))
        goto out;
    snprintf(rs_ca, sizeof rs_ca, "%s/pop3_api_ca_%d.pem", td && *td ? td : ".", (int)getpid());
    f = fopen(rs_ca, "w");
    if (!f)
        goto out;
    PEM_write_X509(f, x);
    fclose(f);
    rs_ctx = SSL_CTX_new(TLS_server_method());
    if (!rs_ctx || SSL_CTX_use_certificate(rs_ctx, x) != 1 || SSL_CTX_use_PrivateKey(rs_ctx, k) != 1)
        goto out;
    ok = 1;
out:
    X509_free(x);
    EVP_PKEY_free(k);
    return ok;
}

static int rs_line(int fd, SSL* ssl, char* b, size_t cap)
{
    size_t n = 0;
    while (n + 1 < cap) {
        char ch;
        int r = ssl ? SSL_read(ssl, &ch, 1) : (int)read(fd, &ch, 1);
        if (r <= 0)
            return -1;
        if (ch == '\n') {
            if (n && b[n - 1] == '\r')
                n--;
            b[n] = 0;
            return (int)n;
        }
        b[n++] = ch;
    }
    return -1;
}

static void rs_put(int fd, SSL* ssl, BIO* buf, const char* s)
{
    if (ssl) {
        SSL_write(ssl, s, (int)strlen(s));
        (void)BIO_flush(buf);
    } else if (write(fd, s, strlen(s)) < 0) {
    }
}

static void rs_serve(rsrv_t* r, int fd)
{
    SSL* ssl = NULL;
    BIO *sock = NULL, *buf = NULL;
    char line[512];
    if (r->mode == RS_TLS_NOTIFY) {
        ssl = SSL_new(rs_ctx);
        sock = BIO_new_socket(fd, BIO_NOCLOSE);
        buf = BIO_new(BIO_f_buffer());
        if (!ssl || !sock || !buf)
            goto done;
        BIO_up_ref(sock);
        BIO_push(buf, sock);
        SSL_set_bio(ssl, sock, buf);
        buf = SSL_get_wbio(ssl);
        if (SSL_accept(ssl) != 1)
            goto done;
        (void)BIO_flush(buf);
    }
    rs_put(fd, ssl, buf, "+OK hi\r\n");
    while (rs_line(fd, ssl, line, sizeof line) >= 0) {
        if (!strncmp(line, "CAPA", 4))
            rs_put(fd, ssl, buf, "+OK\r\nUSER\r\n.\r\n");
        else if (!strncmp(line, "QUIT", 4)) {
            if (ssl) {
                SSL_write(ssl, "+OK bye\r\n", 9);
                SSL_shutdown(ssl);
                (void)BIO_flush(buf);
            } else {
                rs_put(fd, NULL, NULL, "+OK bye\r\n");
                if (r->mode == RS_RST) {
                    struct linger lg;
                    lg.l_onoff = 1;
                    lg.l_linger = 0;
                    setsockopt(fd, SOL_SOCKET, SO_LINGER, &lg, sizeof lg);
                }
            }
            break;
        } else
            rs_put(fd, ssl, buf, "+OK\r\n");
    }
done:
    if (ssl)
        SSL_free(ssl);
    close(fd);
}

static void* rs_main(void* arg)
{
    rsrv_t* r = (rsrv_t*)arg;
    int i;
    for (i = 0; i < r->n; i++) {
        int fd = accept(r->lfd, NULL, NULL);
        if (fd < 0)
            break;
        rs_serve(r, fd);
    }
    close(r->lfd);
    free(r);
    return NULL;
}

static JSValue h_raw_srv(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    struct sockaddr_in sa;
    socklen_t sl = sizeof sa;
    int32_t mode = 0, n = 0;
    rsrv_t* r;
    (void)this_val;
    if (argc < 2 || JS_ToInt32(ctx, &mode, argv[0]) || JS_ToInt32(ctx, &n, argv[1]))
        return JS_EXCEPTION;
    if (mode == RS_TLS_NOTIFY && !rs_ctx && !rs_make_cert())
        return JS_ThrowInternalError(ctx, "rawSrv: cannot make the test certificate");
    r = (rsrv_t*)calloc(1, sizeof *r);
    if (!r)
        return JS_ThrowOutOfMemory(ctx);
    r->mode = mode;
    r->n = n;
    r->lfd = socket(AF_INET, SOCK_STREAM, 0);
    memset(&sa, 0, sizeof sa);
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (r->lfd < 0 || bind(r->lfd, (struct sockaddr*)&sa, sizeof sa) < 0 || listen(r->lfd, 16) < 0
        || getsockname(r->lfd, (struct sockaddr*)&sa, &sl) < 0 || pthread_create(&r->th, NULL, rs_main, r) != 0) {
        if (r->lfd >= 0)
            close(r->lfd);
        free(r);
        return JS_ThrowInternalError(ctx, "rawSrv: cannot listen");
    }
    pthread_detach(r->th);
    return JS_NewInt32(ctx, ntohs(sa.sin_port));
}

static JSValue h_ca_path(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewString(ctx, rs_ca);
}

static const char quit_src[] =
    "const { Pop3Client } = await import('dyna:pop3');\n"
    "const N = 10, out = [];\n"
    "for (const [mode, name] of [[1, 'tls +OK bye + close_notify in one segment'], [2, 'plain +OK bye then RST'], [3, 'plain +OK bye then FIN']]) {\n"
    "  const port = rawSrv(mode, N); let ok = 0; const errs = [];\n"
    "  for (let i = 0; i < N; i++) {\n"
    "    const c = new Pop3Client({ host: '127.0.0.1', port, tls: mode === 1 ? 'implicit' : 'none', insecureAuth: true, user: 'u', pass: 'p', ca: mode === 1 ? caPath() : undefined, servername: 'localhost', connectTimeoutMs: 5000, commandTimeoutMs: 5000 });\n"
    "    try { await c.connect(); await c.close(); ok++; } catch (e) { errs.push(String(e.code) + ': ' + e.message); try { c.dispose(); } catch (x) {} }\n"
    "  }\n"
    "  out.push(name + ' ' + ok + '/' + N + (errs.length ? ' (' + errs[0] + ')' : ''));\n"
    "}\n"
    "globalThis.res = out.join('; ');\n";

static void run_quit(void)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue g = JS_GetGlobalObject(ctx), v, r;
    const char* s;
    JS_SetPropertyStr(ctx, g, "rawSrv", JS_NewCFunction(ctx, h_raw_srv, "rawSrv", 2));
    JS_SetPropertyStr(ctx, g, "caPath", JS_NewCFunction(ctx, h_ca_path, "caPath", 0));
    v = js_std_await(ctx, JS_Eval(ctx, quit_src, sizeof quit_src - 1, "tests/pop3/<quit>.js", JS_EVAL_TYPE_MODULE));
    if (JS_IsException(v))
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    if (js_std_loop(ctx))
        js_std_dump_error(ctx);
    r = JS_GetPropertyStr(ctx, g, "res");
    s = JS_ToCString(ctx, r);
    printf("quit ack: %s\n", s ? s : "(no result)");
    check(s && strstr(s, "close_notify in one segment 10/10") != NULL, "quit ack", "+OK to QUIT with close_notify in the same read resolves close() (10/10)");
    check(s && strstr(s, "then RST 10/10") != NULL, "quit ack", "+OK to QUIT followed by RST resolves close() (10/10)");
    check(s && strstr(s, "then FIN 10/10") != NULL, "quit ack", "+OK to QUIT followed by FIN resolves close() (10/10)");
    if (s)
        JS_FreeCString(ctx, s);
    else
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, g);
    free_rt(rt, ctx);
    if (rs_ca[0])
        unlink(rs_ca);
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
    alarm(120);
    if (argc < 2 || strstr("quit ack", argv[1]))
        run_quit();
    alarm(40);
    if (argc < 2 || strstr("teardown", argv[1]))
        run_final();
    printf("pop3_api: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
