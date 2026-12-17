// covers: c:src/modules/libc/libc-wst-core.c c:src/modules/libc/libc-wst-rs.c c:src/modules/libc/libc-wst-ws.c c:src/modules/libc/libc-wst-ts.c c:src/modules/libc/libc-wst-bytes.c c:src/modules/libc/libc-wst-misc.c c:src/modules/libc/libc-wst-pipe.c c:src/modules/libc/libc-wst-adapt.c c:src/dyna-async.c c:src/modules/http/http-app-stream.c c:src/modules/http/http-module.c -- the uncatchable interrupt through every web-stream algorithm and dyna:async callback under a one-shot embedder handler
// INTERRUPT-ASYNC-2: the CLI --timeout-ms handler keeps firing after its deadline, so a site that turns the uncatchable
// interrupt into a stream error or a rejection is usually rescued by the next poll (test_web_streams_interrupt.js cannot see it).
// Here the handler fires once, on the first poll after the script calls arm() (spin() arms a 50 ms leak timer, then arm(), then
// loops forever). A case passes when the event loop ends with an error and globalThis.leak stayed unset: no catch handler, then
// callback or timer ran after the interrupt. Each case runs as a module in a fresh runtime with the full engine and native modules.
// Each case runs in a spawned child, so a sanitizer abort fails only that case; a debounce/throttle child that exit(1)s is the loop ending
// on an uncaught interrupt thrown by a timer callback, which also passes (any other case must exit 0). Usage: test_wst_interrupt_api [CASE-SUBSTRING]
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"

#include <stdio.h>
#include <string.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

static int armed, fired;
static int fails;

static JSValue h_streams(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* name;
    JSValue r;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "__streams(name, ...args)");
    name = JS_ToCString(ctx, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    r = js_streams_call(ctx, name, argc - 1, argv + 1);
    JS_FreeCString(ctx, name);
    return r;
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

    if (!ok) {
        fails++;
        printf("  FAIL: [%s] %s\n", name, what);
    }
}

#define PRE                                                                                                                      \
    "const spin = () => { setTimeout(() => { if (globalThis.leak === undefined) globalThis.leak = 'timer'; }, 50); arm(); for (;;) {} };\n" \
    "const leak = (e) => { globalThis.leak = String(e); };\n"                                                                    \
    "const done = () => { globalThis.leak = 'resolved'; };\n"                                                                    \
    "const tick = () => new Promise((r) => setTimeout(r, 0));\n"                                                                 \
    "const TS = { get then() { spin(); } };\n"                                                                                   \
    "const A = await import('dyna:async');\n"                                                                                    \
    "const S = { toReadableStream: (s) => __streams('toReadableStream', s), toWritableStream: (s) => __streams('toWritableStream', s) };\n"

static const char* const cases[][2] = {
    { "rs: start spins", "try { new ReadableStream({ start() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "rs: start returns a then getter", "try { new ReadableStream({ start() { return TS; } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "rs: pull spins", "new ReadableStream({ pull() { spin(); } }).getReader().read().then(done, leak);\n" },
    { "rs: pull after await spins", "const r = new ReadableStream({ pull(c) { if (globalThis.n === undefined) { globalThis.n = 1; c.enqueue(1); return; } spin(); } }, { highWaterMark: 0 }).getReader();\n"
                                    "(async () => { try { await r.read(); await r.read(); } catch (e) { leak(e); } leak('after reads'); })();\n" },
    { "rs: pull loop without catch", "(async () => { const r = new ReadableStream({ pull(c) { if (++globalThis.k > 3) spin(); c.enqueue(1); } }).getReader(); globalThis.k = 0; for (;;) await r.read(); })();\n" },
    { "rs: pull returns a then getter", "new ReadableStream({ pull() { return TS; } }).getReader().read().then(done, leak);\n" },
    { "rs: pull rejects with a thenable value", "new ReadableStream({ pull() { return Promise.reject(1); } }).getReader().read().then(done, () => spin()).catch(leak);\n" },
    { "rs: cancel spins", "new ReadableStream({ cancel() { spin(); } }).cancel().then(done, leak);\n" },
    { "rs: cancel returns a then getter", "new ReadableStream({ cancel() { return TS; } }).cancel().then(done, leak);\n" },
    { "rs: size spins", "new ReadableStream({ start(c) { try { c.enqueue(1); } catch (e) { leak(e); } leak('after enqueue'); } }, { size() { spin(); } });\n" },
    { "rs: size spins inside pull", "new ReadableStream({ pull(c) { try { c.enqueue(1); } catch (e) { leak(e); } leak('after enqueue'); } }, { size() { spin(); } });\n" },
    { "rs: highWaterMark getter spins", "try { new ReadableStream({}, { get highWaterMark() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "rs: highWaterMark valueOf spins", "try { new ReadableStream({}, { highWaterMark: { valueOf() { spin(); } } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "rs: size getter spins", "try { new ReadableStream({}, { get size() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "rs: pull getter spins", "try { new ReadableStream({ get pull() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "rs: type getter spins", "try { new ReadableStream({ get type() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "rs: type toString spins", "try { new ReadableStream({ type: { toString() { spin(); } } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "rs: enqueue chunk read through then getter", "const r = new ReadableStream({ start(c) { c.enqueue(1); } }).getReader();\n"
                                                    "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.value === 1) spin(); } });\n"
                                                    "r.read().then(done, leak);\n" },
    { "rs: error() in pull then catch spins", "new ReadableStream({ pull(c) { c.error(1); } }).getReader().read().catch(() => spin()).then(done, leak);\n" },
    { "rs: outside enqueue fulfils a read, then getter spins, pull must not run", "let ctl; const r = new ReadableStream({ start(c) { ctl = c; }, pull() { if (globalThis.started) leak('pulled'); } }, { highWaterMark: 1 }).getReader();\n"
                                                                                   "r.read().then(done, leak); tick().then(() => { globalThis.started = 1; Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.value === 1) spin(); } }); ctl.enqueue(1); });\n" },
    { "bytes: outside enqueue fulfils a read, then getter spins, pull must not run", "let ctl; const r = new ReadableStream({ type: 'bytes', start(c) { ctl = c; }, pull() { if (globalThis.started) leak('pulled'); } }, { highWaterMark: 1 }).getReader();\n"
                                                                                      "r.read().then(done, leak); tick().then(() => { globalThis.started = 1; Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.value instanceof Uint8Array) spin(); } }); ctl.enqueue(new Uint8Array([1])); });\n" },
    { "bytes: start spins", "try { new ReadableStream({ type: 'bytes', start() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "bytes: pull spins", "new ReadableStream({ type: 'bytes', pull() { spin(); } }).getReader().read().then(done, leak);\n" },
    { "bytes: pull returns a then getter", "new ReadableStream({ type: 'bytes', pull() { return TS; } }).getReader().read().then(done, leak);\n" },
    { "bytes: BYOB pull spins", "new ReadableStream({ type: 'bytes', pull() { spin(); } }).getReader({ mode: 'byob' }).read(new Uint8Array(4)).then(done, leak);\n" },
    { "bytes: auto allocate pull spins", "new ReadableStream({ type: 'bytes', autoAllocateChunkSize: 8, pull() { spin(); } }).getReader().read().then(done, leak);\n" },
    { "bytes: cancel spins", "new ReadableStream({ type: 'bytes', cancel() { spin(); } }).cancel().then(done, leak);\n" },
    { "bytes: autoAllocateChunkSize valueOf spins", "try { new ReadableStream({ type: 'bytes', autoAllocateChunkSize: { valueOf() { spin(); } } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "bytes: highWaterMark getter spins", "try { new ReadableStream({ type: 'bytes' }, { get highWaterMark() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "from: next spins", "ReadableStream.from({ [Symbol.asyncIterator]() { return { next() { spin(); } }; } }).getReader().read().then(done, leak);\n" },
    { "from: next returns a then getter", "ReadableStream.from({ [Symbol.asyncIterator]() { return { next() { return TS; } }; } }).getReader().read().then(done, leak);\n" },
    { "from: return spins", "ReadableStream.from({ [Symbol.asyncIterator]() { return { next() { return new Promise(() => {}); }, return() { spin(); } }; } }).cancel().then(done, leak);\n" },
    { "from: sync iterator next spins", "ReadableStream.from({ [Symbol.iterator]() { return { next() { spin(); } }; } }).getReader().read().then(done, leak);\n" },
    { "from: iterator getter spins", "try { ReadableStream.from({ get [Symbol.asyncIterator]() { spin(); } }); } catch (e) { leak(e); }\nleak('after from');\n" },
    { "tee: pull spins", "new ReadableStream({ pull() { spin(); } }).tee()[0].getReader().read().then(done, leak);\n" },
    { "tee: cancel spins", "const [a, b] = new ReadableStream({ cancel() { spin(); } }).tee(); a.cancel().then(done, leak); b.cancel().then(done, leak);\n" },
    { "tee: bytes pull spins", "new ReadableStream({ type: 'bytes', pull() { spin(); } }).tee()[1].getReader().read().then(done, leak);\n" },
    { "tee: bytes cancel spins", "const [a, b] = new ReadableStream({ type: 'bytes', cancel() { spin(); } }).tee(); a.cancel().then(done, leak); b.cancel().then(done, leak);\n" },
    { "iter: pull spins", "(async () => { try { for await (const x of new ReadableStream({ pull() { spin(); } })); } catch (e) { leak(e); } leak('after loop'); })();\n" },
    { "iter: break cancel spins", "(async () => { try { for await (const x of new ReadableStream({ start(c) { c.enqueue(1); }, cancel() { spin(); } })) break; } catch (e) { leak(e); } leak('after loop'); })();\n" },
    { "ws: start spins", "try { new WritableStream({ start() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "ws: start returns a then getter", "try { new WritableStream({ start() { return TS; } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "ws: write spins", "new WritableStream({ write() { spin(); } }).getWriter().write(1).then(done, leak);\n" },
    { "ws: second write spins", "const w = new WritableStream({ write(v) { if (v === 2) spin(); } }).getWriter(); w.write(1).then(() => w.write(2)).then(done, leak);\n" },
    { "ws: write returns a then getter", "new WritableStream({ write() { return TS; } }).getWriter().write(1).then(done, leak);\n" },
    { "ws: close spins", "new WritableStream({ close() { spin(); } }).getWriter().close().then(done, leak);\n" },
    { "ws: close returns a then getter", "new WritableStream({ close() { return TS; } }).getWriter().close().then(done, leak);\n" },
    { "ws: abort spins", "new WritableStream({ abort() { spin(); } }).abort().then(done, leak);\n" },
    { "ws: abort returns a then getter", "new WritableStream({ abort() { return TS; } }).abort().then(done, leak);\n" },
    { "ws: size spins", "try { new WritableStream({}, { size() { spin(); } }).getWriter().write(1).then(done, leak); } catch (e) { leak(e); }\nleak('after write');\n" },
    { "ws: highWaterMark getter spins", "try { new WritableStream({}, { get highWaterMark() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "ws: write getter spins", "try { new WritableStream({ get write() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "ws: controller signal abort listener spins", "let ctl; const w = new WritableStream({ start(c) { ctl = c; }, write() { return new Promise(() => {}); } });\n"
                                                    "const wr = w.getWriter(); wr.write(1).catch(() => {}); tick().then(() => { ctl.signal.addEventListener('abort', () => spin()); return wr.abort(1); }).then(done, leak);\n" },
    { "ts: start spins", "try { new TransformStream({ start() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "ts: transform spins", "const ts = new TransformStream({ transform() { spin(); } }); ts.readable.getReader().read().then(done, leak); ts.writable.getWriter().write(1).then(done, leak);\n" },
    { "ts: transform returns a then getter", "const ts = new TransformStream({ transform() { return TS; } }); ts.readable.getReader().read().then(done, leak); ts.writable.getWriter().write(1).then(done, leak);\n" },
    { "ts: second transform spins from a job", "const ts = new TransformStream({ transform(c) { if (c === 2) spin(); return tick(); } }, undefined, { highWaterMark: 4 });\n"
                                               "const w = ts.writable.getWriter(); w.write(1).catch(leak); w.write(2).then(done, leak);\n" },
    { "pipe: sink size spins", "new ReadableStream({ start(c) { c.enqueue(1); } }).pipeTo(new WritableStream({}, { size() { spin(); } })).then(done, leak);\n" },
    { "ts: flush spins", "new TransformStream({ flush() { spin(); } }).writable.getWriter().close().then(done, leak);\n" },
    { "ts: flush returns a then getter", "new TransformStream({ flush() { return TS; } }).writable.getWriter().close().then(done, leak);\n" },
    { "ts: cancel spins", "new TransformStream({ cancel() { spin(); } }).readable.cancel().then(done, leak);\n" },
    { "ts: writable abort runs cancel that spins", "new TransformStream({ cancel() { spin(); } }).writable.abort(1).then(done, leak);\n" },
    { "ts: readable size spins", "const ts = new TransformStream({ transform(c, k) { try { k.enqueue(c); } catch (e) { leak(e); } leak('after enqueue'); } }, {}, { highWaterMark: 4, size() { spin(); } });\n"
                                 "ts.writable.getWriter().write(1).then(done, leak);\n" },
    { "ts: writable highWaterMark getter spins", "try { new TransformStream({}, { get highWaterMark() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "ts: transform getter spins", "try { new TransformStream({ get transform() { spin(); } }); } catch (e) { leak(e); }\nleak('after ctor');\n" },
    { "pipe: sink write spins", "new ReadableStream({ start(c) { c.enqueue(1); } }).pipeTo(new WritableStream({ write() { spin(); } })).then(done, leak);\n" },
    { "pipe: source pull spins", "new ReadableStream({ pull() { spin(); } }).pipeTo(new WritableStream()).then(done, leak);\n" },
    { "pipe: source pull after chunks spins", "let n = 0; new ReadableStream({ pull(c) { if (++n > 3) spin(); c.enqueue(n); } }).pipeTo(new WritableStream()).then(done, leak);\n" },
    { "pipe: through transform spins", "new ReadableStream({ start(c) { c.enqueue(1); c.close(); } }).pipeThrough(new TransformStream({ transform() { spin(); } })).pipeTo(new WritableStream()).then(done, leak);\n" },
    { "pipe: sink close spins", "new ReadableStream({ start(c) { c.close(); } }).pipeTo(new WritableStream({ close() { spin(); } })).then(done, leak);\n" },
    { "pipe: source error, sink abort spins", "new ReadableStream({ start(c) { c.error(1); } }).pipeTo(new WritableStream({ abort() { spin(); } })).then(done, leak);\n" },
    { "pipe: sink error, source cancel spins", "new ReadableStream({ cancel() { spin(); } }).pipeTo(new WritableStream({ start(c) { c.error(1); } })).then(done, leak);\n" },
    { "pipe: abort signal, source cancel spins", "const ac = new AbortController(); new ReadableStream({ cancel() { spin(); } }).pipeTo(new WritableStream(), { signal: ac.signal }).then(done, leak); ac.abort();\n" },
    { "pipe: abort signal, sink abort spins", "const ac = new AbortController(); new ReadableStream().pipeTo(new WritableStream({ abort() { spin(); } }), { signal: ac.signal }).then(done, leak); ac.abort();\n" },
    { "pipe: preventClose getter spins", "new ReadableStream().pipeTo(new WritableStream(), { get preventClose() { spin(); } }).then(done, leak);\n" },
    { "pipe: signal getter spins", "new ReadableStream().pipeTo(new WritableStream(), { get signal() { spin(); } }).then(done, leak);\n" },
    { "pipe: bytes source pull spins", "new ReadableStream({ type: 'bytes', pull() { spin(); } }).pipeTo(new WritableStream()).then(done, leak);\n" },
    { "pipe: through TextDecoderStream, source spins", "new ReadableStream({ pull() { spin(); } }).pipeThrough(new TextDecoderStream()).pipeTo(new WritableStream()).then(done, leak);\n" },
    { "pipe: through CompressionStream, source spins", "new ReadableStream({ pull() { spin(); } }).pipeThrough(new CompressionStream('gzip')).pipeTo(new WritableStream()).then(done, leak);\n" },
    { "pipe: CompressionStream, sink spins", "new ReadableStream({ start(c) { c.enqueue(new Uint8Array(4)); c.close(); } }).pipeThrough(new CompressionStream('gzip')).pipeTo(new WritableStream({ write() { spin(); } })).then(done, leak);\n" },
    { "codec: TextEncoderStream, readable cancel during pull", "const t = new TextEncoderStream(); t.readable.getReader().read().then(done, leak);\n"
                                                              "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.value instanceof Uint8Array) spin(); } });\n"
                                                              "t.writable.getWriter().write('a').catch(leak);\n" },
    { "body: Response text over a spinning stream", "new Response(new ReadableStream({ pull() { spin(); } })).text().then(done, leak);\n" },
    { "body: Response arrayBuffer over a spinning stream", "new Response(new ReadableStream({ pull() { spin(); } })).arrayBuffer().then(done, leak);\n" },
    { "body: Request body over a spinning stream", "new Request('http://x/', { method: 'POST', body: new ReadableStream({ pull() { spin(); } }), duplex: 'half' }).text().then(done, leak);\n" },
    { "body: Response text, chunk then getter spins", "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.value instanceof Uint8Array) spin(); } });\n"
                                                      "new Response(new ReadableStream({ start(c) { c.enqueue(new Uint8Array(2)); c.close(); } })).text().then(done, leak);\n" },
    { "duck: toReadableStream read spins", "S.toReadableStream({ read() { spin(); }, close() {} }).getReader().read().then(done, leak);\n" },
    { "duck: toReadableStream read returns a then getter", "S.toReadableStream({ read() { return TS; }, close() {} }).getReader().read().then(done, leak);\n" },
    { "duck: toReadableStream cancel close spins", "S.toReadableStream({ read() {}, close() { spin(); } }).cancel().then(done, leak);\n" },
    { "duck: toWritableStream write spins", "S.toWritableStream({ write() { spin(); }, close() {} }).getWriter().write(new Uint8Array(1)).then(done, leak);\n" },
    { "duck: toWritableStream close spins", "S.toWritableStream({ write() {}, close() { spin(); } }).getWriter().close().then(done, leak);\n" },
    { "duck: toWritableStream abort close spins", "S.toWritableStream({ write() {}, close() { spin(); } }).abort().then(done, leak);\n" },
    { "from: sync iterator rejected value, return spins", "ReadableStream.from({ [Symbol.iterator]() { return { next() { return { value: Promise.reject(1), done: false }; }, return() { spin(); } }; } }).getReader().read().then(done, leak);\n" },
    { "tee: both branches read, chunk then getter spins", "const [a, b] = new ReadableStream({ start(c) { c.enqueue(1); } }).tee(); const ra = a.getReader(), rb = b.getReader();\n"
                                                          "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.value === 1) spin(); } });\n"
                                                          "ra.read().then(done, leak); rb.read().then(done, leak);\n" },
    { "tee: both branches read, close result then getter spins", "const [a, b] = new ReadableStream({ start(c) { c.close(); } }).tee(); const ra = a.getReader(), rb = b.getReader();\n"
                                                                 "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.done === true) spin(); } });\n"
                                                                 "ra.read().then(done, leak); rb.read().then(done, leak);\n" },
    { "tee: bytes, both branches read, chunk then getter spins", "const [a, b] = new ReadableStream({ type: 'bytes', start(c) { c.enqueue(new Uint8Array([1])); } }).tee(); const ra = a.getReader(), rb = b.getReader();\n"
                                                                 "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.value instanceof Uint8Array) spin(); } });\n"
                                                                 "ra.read().then(done, leak); rb.read().then(done, leak);\n" },
    { "tee: bytes, both branches read, close result then getter spins", "const [a, b] = new ReadableStream({ type: 'bytes', start(c) { c.close(); } }).tee(); const ra = a.getReader(), rb = b.getReader();\n"
                                                                        "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.done === true) spin(); } });\n"
                                                                        "ra.read().then(done, leak); rb.read().then(done, leak);\n" },
    { "tee: bytes BYOB branch read, chunk then getter spins", "const [a, b] = new ReadableStream({ type: 'bytes', start(c) { c.enqueue(new Uint8Array([1])); } }).tee(); const ra = a.getReader({ mode: 'byob' }), rb = b.getReader();\n"
                                                              "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.value instanceof Uint8Array) spin(); } });\n"
                                                              "ra.read(new Uint8Array(4)).then(done, leak); rb.read().then(done, leak);\n" },
    { "sock: TCPConn write throws an error whose message getter spins", "const { TCPServer } = await import('dyna:net'); const srv = new TCPServer({ port: 0 }); srv.start({ connect() {} });\n"
                                                                         "TCPServer.connect({ host: '127.0.0.1', port: srv.port }, { connect(c, err) { if (err) return leak(err); const { writable } = c.streams();\n"
                                                                         "  c.write = () => { throw { get message() { spin(); } }; }; writable.getWriter().write(new Uint8Array([1])).then(done, leak); } });\n" },
    { "http: rpc ByteSource read spins after chunks went out", "const { App } = await import('dyna:http'); const app = new App({ port: 0 }); let n = 0;\n"
                                                               "app.rpc('/r', { s: () => ({ read(b) { if (++n > 3) spin(); b[0] = 65; return Promise.resolve(1); } }) }); app.start();\n"
                                                               "fetch('http://127.0.0.1:' + app.port + '/r', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 's' }) }).then((r) => r.text()).then(done, leak);\n" },
    { "http: rpc ByteSource read spins on the first call", "const { App } = await import('dyna:http'); const app = new App({ port: 0 });\n"
                                                           "app.rpc('/r', { s: () => ({ read(b) { spin(); } }) }); app.start();\n"
                                                           "fetch('http://127.0.0.1:' + app.port + '/r', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 's' }) }).then((r) => r.text()).then(done, leak);\n" },
    { "http: rpc ByteSource read promise settles later, then spins", "const { App } = await import('dyna:http'); const app = new App({ port: 0 }); let n = 0;\n"
                                                                     "app.rpc('/r', { s: () => ({ read(b) { if (++n > 2) spin(); b[0] = 65; return new Promise((r) => setTimeout(() => r(1), 1)); } }) }); app.start();\n"
                                                                     "fetch('http://127.0.0.1:' + app.port + '/r', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 's' }) }).then((r) => r.text()).then(done, leak);\n" },
    { "http: rpc ByteSource close spins at the end", "const { App } = await import('dyna:http'); const app = new App({ port: 0 }); let n = 0;\n"
                                                     "app.rpc('/r', { s: () => ({ read(b) { if (++n > 2) return Promise.resolve(0); b[0] = 65; return Promise.resolve(1); }, close() { spin(); } }) }); app.start();\n"
                                                     "fetch('http://127.0.0.1:' + app.port + '/r', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 's' }) }).then((r) => r.text()).then(done, leak);\n" },
    { "http: rpc ByteSource read spins, close must not run after", "const { App } = await import('dyna:http'); const app = new App({ port: 0 }); let n = 0;\n"
                                                                   "app.rpc('/r', { s: () => ({ read(b) { if (++n > 2) spin(); b[0] = 65; return Promise.resolve(1); }, close() { leak('close ran'); } }) }); app.start();\n"
                                                                   "fetch('http://127.0.0.1:' + app.port + '/r', { method: 'POST', headers: { 'content-type': 'application/json' }, body: JSON.stringify({ jsonrpc: '2.0', id: 1, method: 's' }) }).then((r) => r.text()).then(done, leak);\n" },
    { "async: withTimeout over a then getter", "A.withTimeout(TS, 1000).then(done, leak);\n" },
    { "async: retry fn spins", "A.retry(() => spin(), { retries: 2 }).then(done, leak);\n" },
    { "async: retry fn spins on the second attempt", "let n = 0; A.retry(() => { if (++n === 2) spin(); throw 1; }, { retries: 3, backoffMs: 0 }).then(done, leak);\n" },
    { "async: retry fn returns a then getter", "A.retry(() => TS, { retries: 2 }).then(done, leak);\n" },
    { "async: retry onRetry spins", "A.retry(() => { throw 1; }, { retries: 2, backoffMs: 0, onRetry() { spin(); } }).then(done, leak);\n" },
    { "async: retry options getter spins", "try { A.retry(() => 1, { get retries() { spin(); } }).then(done, leak); } catch (e) { leak(e); }\nleak('after call');\n" },
    { "async: pmap fn spins", "A.pmap([1, 2, 3], () => spin()).then(done, leak);\n" },
    { "async: pmap fn spins after an await", "A.pmap([1, 2, 3], async (x) => { await tick(); if (x === 2) spin(); return x; }, { concurrency: 1 }).then(done, leak);\n" },
    { "async: pmap fn returns a then getter", "A.pmap([1, 2], () => TS).then(done, leak);\n" },
    { "async: pmap items getter spins", "const it = [1, 2]; Object.defineProperty(it, 1, { get() { spin(); } }); A.pmap(it, (x) => x).then(done, leak);\n" },
    { "async: pmap concurrency getter spins", "try { A.pmap([1], (x) => x, { get concurrency() { spin(); } }).then(done, leak); } catch (e) { leak(e); }\nleak('after call');\n" },
    { "async: Semaphore run fn spins", "new A.Semaphore(1).run(() => spin()).then(done, leak);\n" },
    { "async: Semaphore run second fn spins", "const s = new A.Semaphore(1); s.run(() => tick()).then(() => {}, leak); s.run(() => spin()).then(done, leak);\n" },
    { "async: Semaphore run fn returns a then getter", "new A.Semaphore(1).run(() => TS).then(done, leak);\n" },
    { "async: Semaphore acquire release then getter", "Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (globalThis.armthen) spin(); } });\n"
                                                      "const s = new A.Semaphore(1); s.acquire().then((rel) => { globalThis.armthen = 1; s.acquire().then(done, leak); rel(); }, leak);\n" },
    { "async: Pool submit fn spins", "new A.Pool(1).submit(() => spin()).then(done, leak);\n" },
    { "async: Pool submit queued fn spins", "const p = new A.Pool(1); p.submit(() => tick()).then(() => {}, leak); p.submit(() => spin()).then(done, leak);\n" },
    { "async: Pool submit fn returns a then getter", "new A.Pool(1).submit(() => TS).then(done, leak);\n" },
    { "async: Channel send value then getter", "const ch = new A.Channel(1); ch.recv().then(done, leak); Object.defineProperty(Object.prototype, 'then', { configurable: true, get() { if (this.value === 7) spin(); } }); ch.send(7).catch(leak);\n" },
    { "async: Channel for await body spins", "const ch = new A.Channel(4); ch.send(1); (async () => { try { for await (const v of ch) spin(); } catch (e) { leak(e); } leak('after loop'); })();\n" },
    { "async: debounce fn spins", "A.debounce(() => spin(), 0)();\n" },
    { "async: throttle trailing fn spins", "const f = A.throttle(() => { if (globalThis.t2) spin(); globalThis.t2 = 1; }, 1); f(); f();\n" },
    { "async: throttle leading fn spins", "try { A.throttle(() => spin(), 1)(); } catch (e) { leak(e); }\nleak('after call');\n" },
};

static void run_case(const char* name, const char* body)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx;
    JSValue v, g, l;
    char src[8192];
    int rc;
    armed = 0;
    fired = 0;
    js_std_set_worker_new_context_func(new_ctx);
    js_std_init_handlers(rt);
    ctx = new_ctx(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    JS_SetInterruptHandler(rt, handler, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "arm", JS_NewCFunction(ctx, h_arm, "arm", 0));
    JS_SetPropertyStr(ctx, g, "__streams", JS_NewCFunction(ctx, h_streams, "__streams", 1));
    snprintf(src, sizeof(src), "%s%s", PRE, body);
    v = JS_Eval(ctx, src, strlen(src), "<case>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    rc = JS_IsException(v) ? -1 : 0;
    if (rc)
        js_std_dump_error(ctx);
    JS_FreeValue(ctx, v);
    if (!rc)
        rc = js_std_loop(ctx);
    l = JS_GetPropertyStr(ctx, g, "leak");
    check(fired, name, "the handler fired");
    check(rc != 0, name, "the run ended with the interrupt");
    if (!JS_IsUndefined(l)) {
        const char* s = JS_ToCString(ctx, l);
        char what[256];
        if (!s) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            check(0, name, "user code observed the interrupt");
        } else {
            snprintf(what, sizeof(what), "user code observed the interrupt (leak = %s)", s);
            check(0, name, what);
            JS_FreeCString(ctx, s);
        }
    } else {
        check(1, name, "no leak");
    }
    JS_FreeValue(ctx, l);
    JS_FreeValue(ctx, g);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
}

int dyn_stream_web_natives(JSContext* ctx, JSValueConst natives);

static int push_codec_format_case(void)
{
    static const struct { const char* s; size_t n; int ok; } t[] = { { "gzip", 4, 1 }, { "gzip\0junk", 9, 0 }, { "lz4\0", 4, 0 } };
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = JS_NewContext(rt);
    JSValue nat = JS_NewObject(ctx), pc;
    int i, bad = 0;
    if (dyn_stream_web_natives(ctx, nat) < 0)
        return 1;
    pc = JS_GetPropertyStr(ctx, nat, "PushCodec");
    for (i = 0; i < 3; i++) {
        JSValue args[2] = { JS_NewStringLen(ctx, t[i].s, t[i].n), JS_TRUE };
        JSValue r = JS_CallConstructor(ctx, pc, 2, (JSValueConst*)args);
        int ok = !JS_IsException(r);
        if (!ok)
            JS_FreeValue(ctx, JS_GetException(ctx));
        if (ok != t[i].ok) {
            printf("  FAIL: [push-codec-format] row %d accepted=%d\n", i, ok);
            bad = 1;
        }
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, args[0]);
    }
    JS_FreeValue(ctx, pc);
    JS_FreeValue(ctx, nat);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return bad;
}

extern char** environ;

int main(int argc, char** argv)
{
    size_t i, n = sizeof(cases) / sizeof(cases[0]);
    int ncase = 0, bad = 0;
    if (argc > 2 && !strcmp(argv[1], "--one")) {
        i = (size_t)strtoul(argv[2], NULL, 10);
        if (i >= n)
            return 2;
        alarm(20);
        run_case(cases[i][0], cases[i][1]);
        return fails ? 3 : 0;
    }
    alarm(600);
    bad += push_codec_format_case();
    for (i = 0; i < n; i++) {
        char idx[32], one[] = "--one";
        char* cargv[4];
        pid_t pid;
        int st = 0;
        if (argc > 1 && !strstr(cases[i][0], argv[1]))
            continue;
        ncase++;
        printf("case: %s\n", cases[i][0]);
        fflush(stdout);
        snprintf(idx, sizeof(idx), "%zu", i);
        cargv[0] = argv[0];
        cargv[1] = one;
        cargv[2] = idx;
        cargv[3] = NULL;
        if (posix_spawn(&pid, argv[0], NULL, NULL, cargv, environ) != 0) {
            perror("posix_spawn");
            return 2;
        }
        if (waitpid(pid, &st, 0) != pid) {
            perror("waitpid");
            return 2;
        }
        if (WIFEXITED(st) && WEXITSTATUS(st) == 1 && (strstr(cases[i][0], "debounce") || strstr(cases[i][0], "throttle"))) {
            printf("  note: the loop exited on the uncaught interrupt (timer callback)\n");
        } else if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            bad++;
            printf("  FAIL: [%s] child %s %d\n", cases[i][0], WIFSIGNALED(st) ? "signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
        }
    }
    printf("wst_interrupt_api: %d cases, %d failed\n", ncase, bad);
    return bad ? 1 : 0;
}
