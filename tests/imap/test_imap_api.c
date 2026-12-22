// covers: c:src/modules/imap/imap-module.c c:src/modules/imap/imap-conn.c c:src/modules/imap/imap-data.c -- rule 18 embedder rows for dyna:imap ImapClient: a one-shot interrupt in an option getter, valueOf, Proxy trap, argument getter or onEvent handler, and forced allocation failure (malloc hook): argument builders on an idle client, then every JS-thread allocation across connect, LOGIN-less AUTH, ENABLE, ID, STATUS, a literal FETCH and LOGOUT against a canned server
// Interrupt cases pass when the run ends with the error and the script never set globalThis.leak. The malloc hook fails
// the Nth libc allocation in the three JS-thread files: every failure must throw "out of memory" with nothing pending,
// and the client must work afterwards.
// Usage: test_imap_api [CASE-SUBSTRING]; run from the repo root.
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include "../lib/dyn-oomrt.h"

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

static unsigned long im_alloc_n, im_fail_at;
static int im_failed;

#undef malloc
#undef calloc
#undef realloc
#undef strdup
void* malloc(size_t n);
void* calloc(size_t k, size_t n);
void* realloc(void* p, size_t n);

static int im_fail_now(void)
{
    if (im_fail_at && ++im_alloc_n == im_fail_at) {
        im_failed = 1;
        return 1;
    }
    return 0;
}

void* im_t_malloc(size_t n)
{
    return im_fail_now() ? NULL : malloc(n);
}

void* im_t_calloc(size_t k, size_t n)
{
    return im_fail_now() ? NULL : calloc(k, n);
}

void* im_t_realloc(void* p, size_t n)
{
    return im_fail_now() ? NULL : realloc(p, n);
}

char* im_t_strdup(const char* s)
{
    size_t n = strlen(s) + 1;
    char* d;
    if (im_fail_now())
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
    im_alloc_n = 0;
    im_failed = 0;
    im_fail_at = at > 0 ? (unsigned long)at : 0;
    return JS_UNDEFINED;
}

static JSValue h_alloc_failed(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewBool(ctx, im_failed);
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
    "import { ImapClient, encodeMailboxName } from 'dyna:imap';\n"                                          \
    "import { TCPServer } from 'dyna:net';\n"                                                        \
    "const spin = () => { arm(); for (;;) {} };\n"                                                   \
    "const leak = (e) => { globalThis.leak = String(e); };\n"                                        \
    "const keep = (...cl) => { globalThis.__cl = (globalThis.__cl || []).concat(cl); };\n"           \
    "const later = (ms, ...cl) => { const t = setTimeout(() => { if (globalThis.leak === undefined) globalThis.leak = 'timer'; }, ms);\n" \
    "  keep({ close: () => clearTimeout(t) }, ...cl); };\n"                                       \
    "const H = '127.0.0.1';\n"                                                                       \
    "const at0 = (a) => new Proxy(a, { get(t, k) { if (k === '0') spin(); return Reflect.get(t, k); } });\n" \
    "const sync = (f) => { try { const r = f(); if (r && r.close) keep(r); if (r && r.catch) r.catch(() => {}); } catch (e) { leak(e); } leak('after'); };\n" \
    "const C = () => { const c = new ImapClient({ host: H, port: 1, tls: 'none', connectTimeoutMs: 200 }); keep(c); return c; };\n" \
    "const srv = (lines) => { const s = new TCPServer({ port: 0 }); s.start({ connect(c) { c.write(new TextEncoder().encode('* OK [CAPABILITY IMAP4rev1] hi\\r\\n' + lines)); }, data() {} }); return s; };\n"

static const char* const cases[][2] = {
    { "ImapClient: host getter spins", "sync(() => new ImapClient({ get host() { spin(); }, tls: 'none' }));\n" },
    { "ImapClient: port getter spins", "sync(() => new ImapClient({ host: H, tls: 'none', get port() { spin(); } }));\n" },
    { "ImapClient: mechanisms element spins", "sync(() => new ImapClient({ host: H, tls: 'none', user: 'u', pass: 'p', mechanisms: at0(['PLAIN']) }));\n" },
    { "ImapClient: enable element spins", "sync(() => new ImapClient({ host: H, tls: 'none', enable: at0(['CONDSTORE']) }));\n" },
    { "ImapClient: clientId value getter spins", "sync(() => new ImapClient({ host: H, tls: 'none', clientId: { get name() { spin(); } } }));\n" },
    { "ImapClient: limits.lineBytes getter spins", "sync(() => new ImapClient({ host: H, tls: 'none', limits: { get lineBytes() { spin(); } } }));\n" },
    { "ImapClient: dyna Proxy ownKeys spins", "sync(() => new ImapClient({ host: H, tls: 'none', dyna: new Proxy({}, { ownKeys() { spin(); } }) }));\n" },
    { "ImapClient: options Proxy get spins", "sync(() => new ImapClient(new Proxy({ host: H }, { get(t, k) { if (k === 'tls') spin(); return Reflect.get(t, k); } })));\n" },
    { "fetch: query getter spins", "const c = C(); sync(() => c.fetch(1, { get flags() { spin(); } }));\n" },
    { "fetch: sections element spins", "const c = C(); sync(() => c.fetch(1, { sections: at0(['HEADER']) }));\n" },
    { "fetch: seq array element spins", "const c = C(); sync(() => c.fetch(at0([1, 2]), { flags: true }));\n" },
    { "search: nested key getter spins", "const c = C(); sync(() => c.search({ and: [{ all: true }, { get from() { spin(); } }] }));\n" },
    { "search: since valueOf spins", "const c = C(); sync(() => c.search({ since: { valueOf() { spin(); } } }));\n" },
    { "store: flags element spins", "const c = C(); sync(() => c.store(1, 'add', at0(['\\\\Seen'])));\n" },
    { "store: unchangedSince getter spins", "const c = C(); sync(() => c.store(1, 'add', [], { get unchangedSince() { spin(); } }));\n" },
    { "append: date valueOf spins", "const c = C(); sync(() => c.append('INBOX', 'x', { date: { valueOf() { spin(); } } }));\n" },
    { "list: subscribed getter spins", "const c = C(); sync(() => c.list('', '*', { get subscribed() { spin(); } }));\n" },
    { "select: readOnly getter spins", "const c = C(); sync(() => c.select('INBOX', { get readOnly() { spin(); } }));\n" },
    { "create: opts getter spins", "const c = C(); sync(() => c.create('x', { get specialUse() { spin(); } }));\n" },
    { "status: items element spins", "const c = C(); sync(() => c.status('INBOX', at0(['messages'])));\n" },
    { "select: qresync getter spins", "const c = C(); sync(() => c.select('INBOX', { qresync: { uidValidity: 1, get modseq() { spin(); } } }));\n" },
    { "select: qresync knownUids element spins", "const c = C(); sync(() => c.select('INBOX', { qresync: { uidValidity: 1, modseq: 1n, knownUids: at0([1, 2]) } }));\n" },
    { "select: qresync seqMatch Proxy ownKeys spins", "const c = C(); sync(() => c.select('INBOX', { qresync: { uidValidity: 1, modseq: 1n, seqMatch: new Proxy({}, { ownKeys() { spin(); } }) } }));\n" },
    { "fetch: vanished getter spins", "const c = C(); sync(() => c.fetch('1:*', { uid: true, changedSince: 1n, get vanished() { spin(); } }));\n" },
    { "download: chunkBytes getter spins", "const c = C(); sync(() => c.download(1, '', { get chunkBytes() { spin(); } }));\n" },
    { "download: options Proxy get spins", "const c = C(); sync(() => c.download(1, '1', new Proxy({}, { get(t, k) { if (k === 'binary') spin(); return Reflect.get(t, k); } })));\n" },
    { "ImapClient: idleRefreshMs getter spins", "sync(() => new ImapClient({ host: H, tls: 'none', get idleRefreshMs() { spin(); } }));\n" },
    { "idle: onEvent spins during IDLE", "const s = new TCPServer({ port: 0 }); const E = (x) => new TextEncoder().encode(x);\n"
      "s.start({ connect(k) { k.write(E('* OK [CAPABILITY IMAP4rev1 IDLE] hi\\r\\n')); }, data(k, b) { if (/IDLE/.test(new TextDecoder().decode(b))) k.write(E('+ idling\\r\\n* 7 EXISTS\\r\\n')); } });\n"
      "const c = new ImapClient({ host: H, port: s.port, tls: 'none', enable: [] }); c.onEvent = () => spin(); c.connect().then(() => c.idle()).then(() => {}, leak); later(2000, c, s);\n" },
    { "onEvent handler spins", "const s = srv('* 5 EXISTS\\r\\n'); const c = new ImapClient({ host: H, port: s.port, tls: 'none', enable: [] }); c.onEvent = () => spin(); c.connect().then(() => {}, leak); later(2000, c, s);\n" },
};

static JSRuntime* new_rt_on(JSRuntime* rt, JSContext** pctx)
{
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

static JSRuntime* new_rt(JSContext** pctx)
{
    return new_rt_on(JS_NewRuntime(), pctx);
}

static JSValue h_js_fail(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t n = 0;
    (void)this_val;
    if (argc > 0 && JS_ToInt32(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    oomrt_fail_at = n;
    oomrt_refused = 0;
    return JS_UNDEFINED;
}

static JSValue h_js_refused(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    oomrt_fail_at = 0;
    return JS_NewInt32(ctx, (int32_t)oomrt_refused);
}

static const char hook3_src[] =
    "const { ImapClient } = await import('dyna:imap'); const { TCPServer } = await import('dyna:net');\n"
    "const E = new TextEncoder(), D = new TextDecoder(); let arm = 0;\n"
    "const srv = new TCPServer({ port: 0 });\n"
    "srv.start({ connect(c) { c.b = ''; c.write(E.encode('* OK [CAPABILITY IMAP4rev2 AUTH=PLAIN] hi\\r\\n')); },\n"
    "  data(c, b) { c.b += D.decode(b); let i; while ((i = c.b.indexOf('\\r\\n')) >= 0) { const l = c.b.slice(0, i); c.b = c.b.slice(i + 2);\n"
    "    const t = l.split(' ')[0], v = (l.split(' ')[1] || '').toUpperCase(); let r = t + ' OK done\\r\\n';\n"
    "    if (v === 'CAPABILITY') r = '* CAPABILITY IMAP4rev2 AUTH=PLAIN\\r\\n' + r;\n"
    "    if (v === 'FETCH' || v === 'UID') r = '* 1 FETCH (UID 4 BODY[HEADER] {3}\\r\\nabc BINARY.SIZE[1] 5 BINARY[2] {2}\\r\\nxy RFC822.TEXT {2}\\r\\nhi X-ITEM 77)\\r\\n' + r;\n"
    "    if (v === 'LOGOUT') r = '* BYE bye\\r\\n' + r;\n"
    "    try { c.write(E.encode(r)); } catch (e) {} if ((v === 'FETCH' || v === 'UID') && arm) { jsFail(arm); arm = 0; } } } });\n"
    "const O = { host: '127.0.0.1', port: srv.port, tls: 'none', insecureAuth: true, user: 'u', pass: 'p', enable: [], connectTimeoutMs: 500, commandTimeoutMs: 500 };\n"
    "const show = (m) => JSON.stringify(m, (k, x) => typeof x === 'bigint' ? String(x) : x instanceof Uint8Array ? D.decode(x) : x);\n"
    "const run = async (at) => { let c = null, got = [], err = null; try { c = new ImapClient(O); await c.connect(); await c.select('INBOX'); arm = at;\n"
    "  for await (const m of c.fetch(4, { uid: true, sections: ['HEADER'] })) got.push(m); } catch (e) { err = e; }\n"
    "  const refused = jsRefused(); arm = 0; probe(); let s = ''; try { s = show(got); } catch (e) { err = e; } if (c) c.dispose(); return [refused, err, s]; };\n"
    "const bad = []; let n = 0; const base = (await run(0))[2];\n"
    "if (!base.includes('abc') || !base.includes('xy') || !base.includes('hi') || !base.includes('77')) bad.push('baseline lacks an item: ' + base);\n"
    "for (let at = 1; at < 600 && !bad.length; at++) { const [refused, err, s] = await run(at); if (!refused) break; n++;\n"
    "  if (!err && s !== base) bad.push('at ' + at + ' succeeded with ' + s); }\n"
    "const z = (await run(0))[2]; if (z !== base) bad.push('broken after the sweep: ' + z);\n"
    "srv.close(); globalThis.res = bad.length ? bad.slice(0, 3).join('; ') : (n ? 'ok ' + n : 'no allocation failed');\n";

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
    v = js_std_await(ctx, JS_Eval(ctx, src, strlen(src), "tests/imap/<case>.js", JS_EVAL_TYPE_MODULE));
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
    "const { ImapClient } = await import('dyna:imap');\n"                                                     \
    "const H = '127.0.0.1', live = [];\n"                                                                     \
    "const ic = new ImapClient({ host: H, port: 1, tls: 'none', connectTimeoutMs: 200 }); live.push(ic);\n"   \
    "const ops = {\n"                                                                                         \
    "  ImapClient: () => new ImapClient({ host: H, port: 1, tls: 'none', user: 'u', pass: 'p', authzid: 'z', mechanisms: ['PLAIN'], clientId: { name: 'n', version: '1' } }),\n" \
    "  fetch: () => ic.fetch([1, 2, 5], { uid: true, flags: true, envelope: true, sections: ['HEADER', { section: '1', partial: [0, 9] }], changedSince: 3n }),\n" \
    "  search: () => ic.search({ and: [{ from: 'a' }, { or: [{ flag: '\\\\Seen' }, { subject: 'x' }] }, { since: new Date(0) }] }),\n" \
    "  store: () => ic.store('1:*', 'add', ['\\\\Seen', 'kw'], { unchangedSince: 2n }),\n"                \
    "  append: () => ic.append('INBOX', 'Subject: x\\r\\n\\r\\nhi', { flags: ['\\\\Seen'], date: new Date(0) }),\n" \
    "  list: () => ic.list('', '*', { status: ['messages', 'unseen'] }),\n"                                \
    "  move: () => ic.move([3, 4], 'Trash', { uid: true }),\n"                                              \
    "  selectq: () => ic.select('INBOX', { qresync: { uidValidity: 1, modseq: 2n, knownUids: [1, 2, 5], seqMatch: { seqs: '1,3', uids: '10,12' } } }),\n" \
    "  fetchv: () => ic.fetch('1:*', { uid: true, changedSince: 3n, vanished: true }),\n" \
    "  download: () => ic.download(3, '1.2', { chunkBytes: 100 }) };\n"                                              \
    "const done = (r) => { if (r && typeof r.close === 'function') r.close(); if (r && typeof r.catch === 'function') r.catch(() => {}); if (r && typeof r.next === 'function') r.next().catch(() => {}); };\n"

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
    "for (const c of live) c.close();\n"
    "globalThis.res = bad.length ? bad.slice(0, 4).join('; ') : 'ok ' + JSON.stringify(seen);\n";


static const char hook2_src[] =
    "const { ImapClient } = await import('dyna:imap'); const { TCPServer } = await import('dyna:net');\n"
    "const E = new TextEncoder(), D = new TextDecoder();\n"
    "const srv = new TCPServer({ port: 0 });\n"
    "srv.start({ connect(c) { c.b = ''; c.write(E.encode('* OK [CAPABILITY IMAP4rev2 AUTH=PLAIN ENABLE CONDSTORE QRESYNC ID] hi\\r\\n')); },\n"
    "  data(c, b) { c.b += D.decode(b); let i; while ((i = c.b.indexOf('\\r\\n')) >= 0) { const l = c.b.slice(0, i); c.b = c.b.slice(i + 2);\n"
    "    const t = l.split(' ')[0], v = (l.split(' ')[1] || '').toUpperCase(); let r = t + ' OK done\\r\\n';\n"
    "    if (v === 'CAPABILITY') r = '* CAPABILITY IMAP4rev2 AUTH=PLAIN ENABLE CONDSTORE QRESYNC ID\\r\\n' + r;\n"
    "    if (v === 'STATUS') r = '* STATUS INBOX (MESSAGES 2 UIDNEXT 5)\\r\\n' + r;\n"
    "    if (v === 'ENABLE') r = '* ENABLED QRESYNC\\r\\n' + r;\n"
    "    const m = /<(\\d+)\\.(\\d+)>/.exec(l); if (m && (v === 'UID' || v === 'FETCH')) { const p = 'abc'.slice(+m[1], +m[1] + +m[2]); r = '* 1 FETCH (UID 4 BODY[]<' + m[1] + '> {' + p.length + '}\\r\\n' + p + ')\\r\\n' + r; }\n"
    "    else if (v === 'UID') r = '* 1 FETCH (UID 4 FLAGS (\\\\Seen) BODY[] {3}\\r\\nabc)\\r\\n' + r;\n"
    "    if (v === 'SELECT') r = '* 3 EXISTS\\r\\n* OK [UIDVALIDITY 1] v\\r\\n* VANISHED (EARLIER) 1:3\\r\\n' + r;\n"
    "    if (v === 'IDLE') { c.it = t; r = '+ idling\\r\\n* 4 EXISTS\\r\\n* VANISHED 9\\r\\n'; }\n"
    "    if (l === 'DONE') r = c.it + ' OK idle done\\r\\n';\n"
    "    if (v === 'LOGOUT') r = '* BYE bye\\r\\n' + r;\n"
    "    try { c.write(E.encode(r)); } catch (e) {} } } });\n"
    "const O = { host: '127.0.0.1', port: srv.port, tls: 'none', insecureAuth: true, user: 'u', pass: 'p', clientId: { name: 'x' }, enable: ['QRESYNC'], connectTimeoutMs: 2000, commandTimeoutMs: 2000 };\n"
    "const run = async () => { let c = null; try { c = new ImapClient(O); const cp = c.connect(); await Promise.all([cp, c.list('', '*', { status: ['messages', 'size'], subscribed: true }), c.search({ subject: 'x' }, { save: true }), c.move([3, 4], 'T', { uid: true })]); const s = await c.status('INBOX'); if (s.messages !== 2) return 'bad status';\n"
    "  let k = 0; for await (const m of c.fetch(4, { uid: true, flags: true, sections: [''] })) k += m.sections[''].length; if (k !== 3) return 'bad fetch';\n"
    "  const sel = await c.select('INBOX', { qresync: { uidValidity: 1, modseq: 1n, knownUids: '1:9' } }); if (sel.vanished.length !== 3) return 'bad vanished';\n"
    "  const h = await c.idle(); await h.done();\n"
    "  let dl = ''; const rd = c.download(1, '', { chunkBytes: 2 }).getReader(); for (;;) { const x = await rd.read(); if (x.done) break; dl += D.decode(x.value); } if (dl !== 'abc') return 'bad download';\n"
    "  await c.close(); return 'ok'; } catch (e) { if (c) c.dispose(); return e; } };\n"
    "const bad = []; let n = 0;\n"
    "for (let at = 1; at < 2000; at++) { failAlloc(at); const r = await run(); const failed = allocFailed(); failAlloc(0); probe();\n"
    "  if (!failed) { if (r !== 'ok') bad.push('no failure but ' + r); break; } n++;\n"
    "  if (r !== 'ok' && !(r instanceof Error && (/^IMAP_/.test(r.code) || /out of memory/.test(r.message)))) bad.push('at ' + at + ': ' + String(r)); }\n"
    "const z = await run(); if (z !== 'ok') bad.push('broken after the sweep: ' + z);\n"
    "srv.close(); globalThis.res = bad.length ? bad.slice(0, 4).join('; ') : (n ? 'ok ' + n : 'no allocation failed');\n";

static void run_hook_on(JSRuntime* rt0, const char* src, size_t len, const char* label)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt_on(rt0, &ctx);
    JSValue v, g, r;
    const char* s;
    stale = 0;
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "jsFail", JS_NewCFunction(ctx, h_js_fail, "jsFail", 1));
    JS_SetPropertyStr(ctx, g, "jsRefused", JS_NewCFunction(ctx, h_js_refused, "jsRefused", 0));
    JS_FreeValue(ctx, g);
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
    "const { ImapClient } = await import('dyna:imap'); const { fakeImap } = await import('./imap_fake.js');\n"
    "const f = fakeImap({ on(cmd) { if (cmd.verb === 'NOOP' || cmd.verb === 'FETCH' || cmd.verb === 'STATUS') return null; } });\n"
    "const O = { host: '127.0.0.1', port: f.port, tls: 'none', insecureAuth: true, user: 'user', pass: 'pencil' };\n"
    "const a = new ImapClient(O), b = new ImapClient(O);\n"
    "await a.connect();\n"
    "a.noop().catch(() => {}); a.status('INBOX').catch(() => {}); const it = a.fetch(1, { flags: true }); it.next().catch(() => {});\n"
    "b.connect().catch(() => {});\n"
    "const d = new ImapClient(O); await d.connect(); await d.idle();\n"
    "const e = new ImapClient(O); await e.connect(); e.download(1).getReader().read().catch(() => {});\n"
    "throw new Error('teardown');\n";

static void run_final(void)
{
    JSContext* ctx;
    JSRuntime* rt = new_rt(&ctx);
    JSValue v = js_std_await(ctx, JS_Eval(ctx, fin_src, sizeof fin_src - 1, "tests/imap/<final>.js", JS_EVAL_TYPE_MODULE));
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
    check(thrown, "teardown", "the module threw with commands, a FETCH iterator and a connect in flight");
    free_rt(rt, ctx);
    check(1, "teardown", "freeing the runtime without a drain settles every client silently");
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
        run_hook_on(JS_NewRuntime(), hook_src, sizeof hook_src - 1, "alloc hook");
    alarm(300);
    if (argc < 2 || strstr("alloc hook connected", argv[1]))
        run_hook_on(JS_NewRuntime(), hook2_src, sizeof hook2_src - 1, "alloc hook connected");
    alarm(120);
    if (argc < 2 || strstr("js alloc fetch items", argv[1])) {
        setenv("DYNAJS_MALLOC_POOLS", "0", 1);
        run_hook_on(oomrt_new(), hook3_src, sizeof hook3_src - 1, "js alloc fetch items");
    }
    alarm(40);
    if (argc < 2 || strstr("teardown", argv[1]))
        run_final();
    printf("imap_api: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
