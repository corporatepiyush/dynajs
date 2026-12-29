// covers: c:src/modules/libc/libc-wsn-lines.c c:src/modules/libc/libc-wsn-cps.c c:src/modules/libc/libc-wsn-duck.c c:src/modules/libc/libc-wsn-push.c c:src/modules/libc/libc-wsn-core.c c:src/modules/libc/libc-wst-adapt.c c:src/modules/libc/libc-wst-bytes.c c:src/modules/libc/libc-blob.c c:src/modules/libc/libc-wst-misc.c c:src/modules/libc/libc-wst-pipe.c c:src/modules/libc/libc-wst-rs.c c:src/modules/libc/libc-wst-ts.c c:src/modules/libc/libc-wst-ws.c c:src/modules/libc/libc-wst-core.c c:src/modules/libc/libc-fetch.c -- one-shot interrupt at every poll of the native stream sources and web-stream paths (D50 sites)
// Each case is swept with tests/lib/dyn-isweep.h: the interrupt fires once, at poll N, for N = 1 until the case
// finishes; a native that takes, rejects with or drops it lets JS run on and the case fails at that N.
// Size-strategy cases run JS inside TransformStream enqueue and WritableStream write, so the interrupt reaches the libc-wst error paths.
// The Blob case runs JS from an ArrayIterator next getter (read once, as GetIterator does); the Response case from a pulled body.
// The socketStreams case drives the TCP adapter through __streams (js_streams_call) with a fake conn whose write runs JS.
// The engine backstop only turns a normal return with a pending uncatchable into JS_EXCEPTION; the oracle self-test proves a native
// that takes the interrupt and calls JS again still fails (isw_expect_bad), so per-site fixes stay required.
// INTERRUPT-ASYNC-3 adds an OOM sweep over the same cases (tests/lib/dyn-oomrt.h refuses allocation N once, strided over the
// control run): each run must end without a crash and with no exception left pending; the TextDecoderStream case also checks that
// a failed enqueue rejects the write with the readable's stored error itself (WHATWG TransformStreamDefaultControllerEnqueue step 5).
// Cases named "oom-only:" run only in the OOM sweep: __oom_arm() starts the refusal countdown at that JS point (every point after it is
// swept, step 1), and __oom_check() runs after the loop with allocation restored: a pending promise (__oom_state) or a lock held after
// settling is a lost reaction and fails the case; it runs when the script and the job loop completed or the script stalled on a promise that can never settle (any other failed
// script legitimately strands its operations).
// Usage: test_stream_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, ISWEEP_NO_OOM=1, ISWEEP_OOM_ONLY=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#define ISWEEP_CTX_INIT stream_isweep_init
#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#include <limits.h>
#include <unistd.h>

#define S                                                                                                                  \
    "const { File: F, lines } = await import('dyna:file'); const { ndjson } = await import('dyna:json'); const sys = await import('dyna:sys');\n" \
    "const st = { lines, ndjson, stdin: sys.stdin, stdout: sys.stdout, stderr: sys.stderr, fromBytes: (b) => new Blob([b]).stream(), fromFile: (p) => new F(p).readable(), toFile: (p, o) => new F(p).writable(o), toReadableStream: (s) => __streams('toReadableStream', s), toWritableStream: (s) => __streams('toWritableStream', s) };\n"
#define CATCH ".then(ok, leak)"

#define BUSY "const busy = () => { let s = 0; for (let i = 0; i < 40; i++) s += i; return 1; };\n"
#define PEND "let ps = []; globalThis.__oom_check = () => ps.some((q) => __oom_state(q) === 'pending') ? 'an operation never settled: ' + ps.map((q) => __oom_state(q)[0]).join('') : undefined;\n"

static JSValue stream_isweep_streams(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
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

static JSValue stream_isweep_swallow_call(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue r;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "__swallow_call(fn)");
    r = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, NULL);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        r = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, NULL);
    }
    return r;
}

static JSValue leave_call(JSContext* ctx, JSValueConst fn)
{
    JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(r))
        return JS_UNDEFINED;
    JS_FreeValue(ctx, r);
    return JS_UNDEFINED;
}

static JSValue leave_generic(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return leave_call(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
}

static JSValue leave_method0(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue fn = JS_GetPropertyStr(ctx, this_val, "fn"), r;
    (void)argc;
    (void)argv;
    if (JS_IsException(fn))
        return fn;
    r = leave_call(ctx, fn);
    JS_FreeValue(ctx, fn);
    return r;
}

static JSValue leave_data(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    (void)this_val;
    (void)magic;
    (void)data;
    return leave_call(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
}

static JSValue leave_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int* pdone, int magic)
{
    JSValue fn = JS_GetPropertyStr(ctx, this_val, "fn"), r;
    (void)argc;
    (void)argv;
    (void)magic;
    *pdone = 0;
    if (JS_IsException(fn))
        return fn;
    r = leave_call(ctx, fn);
    JS_FreeValue(ctx, fn);
    return r;
}

static JSValue leave_set(JSContext* ctx, JSValueConst this_val, JSValueConst val)
{
    (void)this_val;
    return leave_call(ctx, val);
}

static JSValue leave_rx(JSContext* ctx, JSValueConst data, int magic, int is_reject, JSValueConst arg)
{
    (void)magic;
    (void)is_reject;
    (void)arg;
    return leave_call(ctx, data);
}

static JSValue leave_rx_start(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue rx = JS_NewPromiseReaction(ctx, leave_rx, argc > 0 ? argv[0] : JS_UNDEFINED, 0);
    int r;
    (void)this_val;
    if (JS_IsException(rx))
        return rx;
    r = JS_EnqueueReaction(ctx, rx, JS_UNDEFINED, 0);
    JS_FreeValue(ctx, rx);
    return r < 0 ? JS_EXCEPTION : JS_UNDEFINED;
}

static long oom_arm_n;
static int oom_armed;

static JSValue oom_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    if (oom_armed)
        oomrt_fail_at = oom_arm_n ? oom_arm_n : LONG_MAX;
    return JS_UNDEFINED;
}

static void oom_drop_jobs(JSRuntime* rt, JSJobEntry** head)
{
    while (*head) {
        JSJobEntry* e = *head;
        *head = (JSJobEntry*)e->link.next;
        js_free_rt(rt, e);
    }
}

static JSValue oom_nojobcache(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSRuntime* rt = ctx->rt;
    (void)this_val;
    (void)argc;
    (void)argv;
    oom_drop_jobs(rt, &rt->job_free);
    oom_drop_jobs(rt, &rt->job_reserve);
    rt->job_free_n = JS_JOB_FREE_MAX;
    rt->job_reserve_n = JS_JOB_RESERVE;
    return JS_UNDEFINED;
}

static JSValue oom_state(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int st = argc > 0 ? (int)JS_PromiseState(ctx, argv[0]) : -1;
    (void)this_val;
    return JS_NewString(ctx, st == JS_PROMISE_PENDING ? "pending" : st == JS_PROMISE_FULFILLED ? "fulfilled" : st == JS_PROMISE_REJECTED ? "rejected" : "none");
}

static void stream_isweep_init(JSContext* ctx)
{
    JSValue g = JS_GetGlobalObject(ctx), obj;
    JSCFunctionType ft;
    JSAtom ax = JS_NewAtom(ctx, "x");
    JS_SetPropertyStr(ctx, g, "__leave", JS_NewCFunction(ctx, leave_generic, "__leave", 1));
    JS_SetPropertyStr(ctx, g, "__leave0", JS_NewCFunction(ctx, leave_method0, "__leave0", 0));
    JS_SetPropertyStr(ctx, g, "__leave_data", JS_NewCFunctionData(ctx, leave_data, 1, 0, 0, NULL));
    ft.iterator_next = leave_next;
    JS_SetPropertyStr(ctx, g, "__leave_next", JS_NewCFunction2(ctx, ft.generic, "next", 0, JS_CFUNC_iterator_next, 0));
    ft.setter = leave_set;
    obj = JS_NewObject(ctx);
    JS_DefinePropertyGetSet(ctx, obj, ax, JS_UNDEFINED, JS_NewCFunction2(ctx, ft.generic, "x", 1, JS_CFUNC_setter, 0), JS_PROP_CONFIGURABLE);
    JS_FreeAtom(ctx, ax);
    JS_SetPropertyStr(ctx, g, "__leave_obj", obj);
    JS_SetPropertyStr(ctx, g, "__leave_rx", JS_NewCFunction(ctx, leave_rx_start, "__leave_rx", 1));
    JS_SetPropertyStr(ctx, g, "__streams", JS_NewCFunction(ctx, stream_isweep_streams, "__streams", 1));
    JS_SetPropertyStr(ctx, g, "__swallow_call", JS_NewCFunction(ctx, stream_isweep_swallow_call, "__swallow_call", 1));
    JS_SetPropertyStr(ctx, g, "__oom_arm", JS_NewCFunction(ctx, oom_arm, "__oom_arm", 0));
    JS_SetPropertyStr(ctx, g, "__oom_nojobcache", JS_NewCFunction(ctx, oom_nojobcache, "__oom_nojobcache", 0));
    JS_SetPropertyStr(ctx, g, "__oom_state", JS_NewCFunction(ctx, oom_state, "__oom_state", 1));
    JS_FreeValue(ctx, g);
}

static const char* const cases[][2] = {
    { "a read in flight outlives every other reference to its toReadableStream", S "(async () => { await st.toReadableStream({ read() { return new Promise((r) => setTimeout(() => r(0), 0)); }, close() {} }).getReader().read(); })()" CATCH ";\n" },
    { "boundary: a generic native returns normally with the interrupt pending", BUSY "(async () => { for (let i = 0; i < 3; i++) __leave(busy); })()" CATCH ";\n" },
    { "boundary: a zero-argument native method call returns normally with the interrupt pending", BUSY "(async () => { const o = { m: __leave0, fn: busy }; for (let i = 0; i < 3; i++) o.m(); })()" CATCH ";\n" },
    { "boundary: a cfunction-data native returns normally with the interrupt pending", BUSY "(async () => { for (let i = 0; i < 3; i++) __leave_data(busy); })()" CATCH ";\n" },
    { "boundary: a native iterator next returns normally with the interrupt pending", BUSY "(async () => { let k = 0; for (const v of { next: __leave_next, fn: busy, [Symbol.iterator]() { return this; } }) if (++k > 3) break; })()" CATCH ";\n" },
    { "boundary: a native setter returns normally with the interrupt pending", BUSY "(async () => { for (let i = 0; i < 3; i++) __leave_obj.x = busy; })()" CATCH ";\n" },
    { "boundary: a promise reaction native returns normally with the interrupt pending", BUSY "(async () => { __leave_rx(busy); __leave_rx(busy); await 0; await 0; await 0; })()" CATCH ";\n" },
    { "socketStreams default connection highWaterMark is 256 KiB under a write flood to a conn that never drains", BUSY "(async () => { let buf = 0, maxBuf = 0, maxPiece = 0; const conn = { get bufferedAmount() { return buf; }, write(b) { busy(); buf += b.length; maxBuf = Math.max(maxBuf, buf); maxPiece = Math.max(maxPiece, b.length); return false; }, end() {}, close() {}, pause() {}, resume() {}, on() {}, once() {} };\nconst w = __streams('socketStreams', conn, { writableHighWaterMark: 1 << 20 }).writable.getWriter();\nfor (let i = 0; i < 16; i++) w.write(new Uint8Array(65536)).catch(() => {});\nfor (let i = 0; i < 32; i++) await 0;\nif (maxPiece > 262144 || maxBuf > 2 * 262144) throw new Error('piece ' + maxPiece + ' buffered ' + maxBuf); })()" CATCH ";\n" },
    { "socketStreams connection highWaterMark through valueOf and hostile conversions", BUSY "(async () => { const conn = { bufferedAmount: 0, write(b) { busy(); return true; }, end() {}, close() {}, pause() {}, resume() {}, on() {}, once() {} };\nfor (const v of [Infinity, 2 ** 53, { valueOf() { return 4096; } }]) __streams('socketStreams', conn, {}, v);\nlet e; try { __streams('socketStreams', conn, {}, { valueOf() { return 0; } }); } catch (x) { if (x instanceof InternalError && x.message === 'out of memory') throw x; e = x; } if (!(e instanceof RangeError)) throw new Error('valueOf 0 accepted');\ne = undefined; try { __streams('socketStreams', conn, {}, { valueOf() { throw new TypeError('hostile'); } }); } catch (x) { if (x instanceof InternalError && x.message === 'out of memory') throw x; e = x; } if (!(e instanceof TypeError)) throw new Error('hostile valueOf swallowed'); })()" CATCH ";\n" },
    { "socketStreams connection highWaterMark: absent ends, below 1 throws RangeError", BUSY "(async () => { const conn = { bufferedAmount: 0, write(b) { busy(); return true; }, end() {}, close() {}, pause() {}, resume() {} };\nfor (const bad of [0, -1, NaN, 0.5]) { let e; try { __streams('socketStreams', conn, {}, bad); } catch (x) { if (x instanceof InternalError && x.message === 'out of memory') throw x; e = x; } if (!(e instanceof RangeError)) throw new Error('hwm ' + bad + ' accepted'); }\nconst w = __streams('socketStreams', conn, { writableHighWaterMark: 16 }).writable.getWriter(); await w.write(new Uint8Array(40)); w.releaseLock(); })()" CATCH ";\n" },
    { "socketStreams writable over a fake conn whose write runs JS", BUSY "(async () => { const conn = { bufferedAmount: 0, write(b) { busy(); return true; }, end() {}, close() {}, pause() {}, resume() {} };\nconst { writable } = __streams('socketStreams', conn, { writableHighWaterMark: 16 }, 16);\nconst w = writable.getWriter(); await w.write(new Uint8Array(40)); w.releaseLock(); })()" CATCH ";\n" },
    { "Blob parts through a hooked ArrayIterator next", BUSY "const ap = Object.getPrototypeOf([][Symbol.iterator]()), nx = ap.next;\nlet reads = 0;\nObject.defineProperty(ap, 'next', { get() { reads++; busy(); return nx; }, configurable: true });\n(async () => { const b = new Blob(['ab', 'cd']); if (reads !== 1) throw new Error('next read ' + reads + ' times'); if (await b.text() !== 'abcd') throw new Error('bad text'); })()" CATCH ";\n" },
    { "Response body over a pulled stream", BUSY "let k = 0;\n(async () => { await new Response(new ReadableStream({ pull(c) { busy(); if (k++ < 3) c.enqueue(new Uint8Array([1])); else c.close(); } })).arrayBuffer(); })()" CATCH ";\n" },
    { "lines over a web stream", S "(async () => { for await (const l of st.lines(new ReadableStream({ start(c) { c.enqueue('a\\nbb\\n'); c.enqueue(new Uint8Array([99, 10])); c.close(); } }))) {} })()" CATCH ";\n" },
    { "lines batch over a pulled stream", S "let k = 0; (async () => { for await (const b of st.lines(new ReadableStream({ async pull(c) { await tick(); if (k++ < 2) c.enqueue('x\\ny\\n'); else c.close(); } }), { batch: true })) {} })()" CATCH ";\n" },
    { "lines rejects a bad chunk", S "(async () => { for await (const l of st.lines(new ReadableStream({ start(c) { c.enqueue(42); } }))) {} })().then(() => leak('no error'), ok);\n" },
    { "lines over a duck reader", S "let r = 0; (async () => { for await (const l of st.lines({ read(b) { if (r++) return Promise.resolve(0); b[0] = 113; b[1] = 10; b[2] = 119; return Promise.resolve(3); }, close() {} })) {} })()" CATCH ";\n" },
    { "ndjson parse and error", S "(async () => { for await (const v of st.ndjson(new ReadableStream({ start(c) { c.enqueue('{\"a\":1}\\n[2]\\n'); c.close(); } }))) {} })()" CATCH ";\n"
                                 "(async () => { for await (const v of st.ndjson(new ReadableStream({ start(c) { c.enqueue('{bad\\n'); c.close(); } }))) {} })().then(() => leak('no error'), ok);\n" },
    { "pipe toReadableStream to toWritableStream", S "let n = 0; const rs = st.toReadableStream({ read(b) { if (n++ > 2) return Promise.resolve(0); b[0] = 65; return Promise.resolve(1); }, close() {} });\n"
                                                    "rs.pipeTo(st.toWritableStream({ write(v) { return Promise.resolve(v.length); }, close() {} }))" CATCH ";\n" },
    { "fromBytes through web pipe", S "await st.fromBytes(new Uint8Array(100)).pipeTo(new WritableStream({ write() {} })); ok();\n" },
    { "toWritableStream over a duck sink with flush", S BUSY "const ws = st.toWritableStream({ write(v) { busy(); return Promise.resolve(v.length > 1 ? 1 : v.length); }, flush() { busy(); return Promise.resolve(); }, close() { busy(); } }, { highWaterMark: { valueOf() { return busy() + 1; } } });\n"
                                                             "(async () => { const w = ws.getWriter(); await w.write('abc'); await w.write(new Uint8Array(2)); await w.close(); })()" CATCH ";\n" },
    { "pipe toReadableStream to a duck sink that errors", S BUSY "let n = 0; const rs = st.toReadableStream({ read(b) { busy(); b[0] = 1; return Promise.resolve(n++ > 1 ? 0 : 1); }, close() { busy(); } });\n"
                                                                 "rs.pipeTo(st.toWritableStream({ write() { busy(); return Promise.reject(new Error('w')); }, close() { busy(); } })).then(() => leak('no error'), ok);\n" },
    { "lines with an encoding object and ndjson batch", S BUSY "(async () => { for await (const l of st.lines(st.fromBytes('a\\r\\nb\\n\\nc'), { encoding: { toString() { busy(); return 'utf-8'; } } })) {}\n"
                                                               "for await (const b of st.ndjson(st.fromBytes('1\\n\\n[2]\\n{bad\\n3\\n'), { batch: true })) {} })().then(() => leak('no error'), ok);\n" },
    { "TextDecoderStream write rejects with the readable's stored error", "(async () => { const ts = new TextDecoderStream(); const r = ts.readable.getReader(); const w = ts.writable.getWriter(); let we, re;\n"
                                                                          "for (let i = 0; i < 6 && we === undefined && re === undefined; i++) { const wp = w.write(new Uint8Array([104, 105 + (i & 7), 106])).catch((e) => { we = e; });\n"
                                                                          "  await tick(); await r.read().catch((e) => { re = e; }); await wp; }\n"
                                                                          "if (re === undefined && we !== undefined) await r.read().catch((e) => { re = e; });\n"
                                                                          "if (we !== undefined && re !== undefined && we !== re) globalThis.__oom_bad = 'write error ' + we + ' is not the stored error ' + re; })()" CATCH ";\n" },
    { "FileReader readAsText through a JS TextDecoder decode", BUSY "const d = TextDecoder.prototype.decode; TextDecoder.prototype.decode = function (...a) { busy(); return d.apply(this, a); };\n"
                                                                    "await new Promise((res) => { const r = new FileReader(); r.onload = () => { if (r.result === 'hi') ok(); else leak('result ' + r.result); res(); }; r.onerror = () => { if (r.error.name !== 'NotReadableError') leak(r.error); res(); }; r.readAsText(new Blob(['hi']), 'latin1'); });\n" },
    { "FileReader charset fallback after a JS TextDecoder constructor", BUSY "const O = TextDecoder; let n = 0; globalThis.TextDecoder = class extends O { constructor(...a) { if (++n > 1) leak('TextDecoder constructed after the interrupt'); busy(); super(...a); } };\n"
                                                                      "await new Promise((res) => { const r = new FileReader(); r.onload = () => { if (r.result === 'hi') ok(); else leak('result ' + r.result); res(); }; r.onerror = () => { if (r.error.name !== 'NotReadableError') leak(r.error); res(); }; r.readAsText(new Blob(['hi'], { type: 'text/plain;charset=latin1' }), 'latin1'); });\n" },
    { "pipeTo shutdown under allocation pressure", "(async () => { for (let i = 0; i < 12; i++) { const rs = new ReadableStream({ start(c) { for (let k = 0; k <= (i & 3); k++) c.enqueue(k); if (i & 1) c.close(); else c.error(new Error('e')); } });\n"
                                                   "await rs.pipeTo(new WritableStream({ write() {} })).catch(() => {}); } })()" CATCH ";\n" },
    { "TransformStream enqueue runs a size strategy", "const busy = () => { let s = 0; for (let i = 0; i < 40; i++) s += i; return 1; };\n(async () => { const ts = new TransformStream({ transform(c, ctl) { ctl.enqueue(c); ctl.enqueue(c); } }, undefined, { highWaterMark: 8, size() { return busy(); } });\nconst w = ts.writable.getWriter(), r = ts.readable.getReader();\nawait w.write(1); await r.read(); await r.read(); })()" CATCH ";\n" },
    { "size strategy result converted through valueOf", "const conv = () => ({ valueOf() { let s = 0; for (let i = 0; i < 40; i++) s += i; return 1; } });\n(async () => { const ws = new WritableStream({ write() {} }, { highWaterMark: 4, size() { return conv(); } });\nconst w = ws.getWriter(); await w.write(1); await w.close();\nlet c0; new ReadableStream({ start(c) { c0 = c; } }, { highWaterMark: 4, size() { return conv(); } }); c0.enqueue(1); })()" CATCH ";\n" },
    { "WritableStream write runs a size strategy", "const busy = () => { let s = 0; for (let i = 0; i < 40; i++) s += i; return 1; };\n(async () => { const ws = new WritableStream({ write() {} }, { highWaterMark: 4, size() { return busy(); } });\nconst w = ws.getWriter(); await w.write(1); await w.write(2); await w.close(); })()" CATCH ";\n" },
    { "byte stream autoAllocate through a JS ArrayBuffer", "const AB = ArrayBuffer; globalThis.ArrayBuffer = class extends AB { constructor(n) { let s = 0; for (let i = 0; i < 40; i++) s += i; super(n); } };\n(async () => { const rs = new ReadableStream({ type: 'bytes', autoAllocateChunkSize: 16, pull(c) { c.byobRequest.view[0] = 1; c.byobRequest.respond(1); } });\nconst r = rs.getReader(); await r.read(); await r.read(); })()" CATCH ";\n" },
    { "TextDecoderStream and TextEncoderStream", "const rs = new ReadableStream({ start(c) { c.enqueue(new Uint8Array([104, 105])); c.close(); } });\n"
                                                "const out = []; await rs.pipeThrough(new TextDecoderStream()).pipeThrough(new TextEncoderStream()).pipeTo(new WritableStream({ write(c) { out.push(c); } })); ok();\n" },
    { "TransformStream with flush", "const ts = new TransformStream({ transform(c, k) { k.enqueue(c * 2); }, flush(k) { k.enqueue(0); } });\n"
                                    "const w = ts.writable.getWriter(); w.write(1); w.write(2); w.close();\n"
                                    "const r = ts.readable.getReader(); for (;;) { const x = await r.read(); if (x.done) break; } ok();\n" },
    { "byte stream BYOB read", "const rs = new ReadableStream({ type: 'bytes', pull(c) { const v = c.byobRequest.view; v[0] = 7; c.byobRequest.respond(1); } });\n"
                               "const r = rs.getReader({ mode: 'byob' }); await r.read(new Uint8Array(4)); await r.read(new Uint8Array(4)); r.releaseLock(); ok();\n" },
    { "tee and cancel", "const rs = new ReadableStream({ start(c) { c.enqueue(1); c.enqueue(2); c.close(); } });\n"
                        "const [a, b] = rs.tee(); const ra = a.getReader(); await ra.read(); const pc = b.cancel('x'); await ra.read(); await ra.cancel('y'); await pc; ok();\n" },
    { "WritableStream errors and abort", "const ws = new WritableStream({ write() { throw new Error('w'); } });\n"
                                         "const w = ws.getWriter(); await w.write(1).then(() => leak('no error'), () => {}); await w.closed.then(() => leak('closed'), () => {});\n"
                                         "const ws2 = new WritableStream(); await ws2.abort('stop'); ok();\n" },
    { "pipeTo with abort signal", "const ac = new AbortController(); const rs = new ReadableStream({ pull(c) { c.enqueue(1); } });\n"
                                  "const p = rs.pipeTo(new WritableStream({ write() { return tick(); } }), { signal: ac.signal }); await tick(); ac.abort('s'); await p.then(() => leak('no abort'), () => {}); ok();\n" },
    { "CompressionStream round trip", "const src = new ReadableStream({ start(c) { c.enqueue(new Uint8Array(300).fill(65)); c.close(); } });\n"
                                      "const out = []; await src.pipeThrough(new CompressionStream('gzip')).pipeThrough(new DecompressionStream('gzip')).pipeTo(new WritableStream({ write(c) { out.push(c.length); } })); ok();\n" },
    { "fromFile to toFile native pipe", S "await st.fromBytes('hello\\n').pipeTo(st.toFile('.obj/isweep-a.txt'));\n"
                                        "await st.fromFile('.obj/isweep-a.txt').pipeTo(st.toFile('.obj/isweep-b.txt'));\n"
                                        "for await (const l of st.lines(st.fromFile('.obj/isweep-b.txt'))) {} ok();\n" },
    { "stream helpers over web streams", S "const rs = new ReadableStream({ start(c) { c.enqueue('a'); c.enqueue('b'); c.close(); } });\n"
                                          "if (st.text) await st.text(rs); else for await (const x of rs) {} ok();\n" },
    { "lines over a rejected thenable read", S "(async () => { for await (const l of st.lines({ read(b) { const p = Promise.reject(new Error('r')); p.then = function (a, c) { [1, 2].map((x) => x); return Promise.prototype.then.call(this, a, c); }; return p; }, close() {} })) {} })().then(() => leak('no error'), ok);\n" },
    { "identity TransformStream with a sizing strategy", "const ts = new TransformStream(undefined, undefined, { highWaterMark: 8, size(c) { [c, c].map((x) => x); return 1; } });\n"
                                                        "const w = ts.writable.getWriter(); const r = ts.readable.getReader(); w.write(1); w.write(2); w.close(); for (;;) { const x = await r.read(); if (x.done) break; } ok();\n" },
    { "web-stream work queued at teardown", "const jobs = [() => new TextDecoderStream(), () => new TextEncoderStream(), () => new CompressionStream('gzip'), () => new DecompressionStream('gzip'),\n"
                                           "  () => new ByteLengthQueuingStrategy({ highWaterMark: 1 }).size, () => new CountQueuingStrategy({ highWaterMark: 1 }).size, () => new ReadableStream()[Symbol.asyncIterator](),\n"
                                           "  () => new ReadableStream().pipeTo(new WritableStream(), { signal: new AbortController().signal }).catch(() => {}), () => new WritableStream().getWriter().write(1),\n"
                                           "  () => new ReadableStream({ type: 'bytes' }).getReader({ mode: 'byob' }), () => new TransformStream().writable.getWriter().write(1)];\n"
                                           "for (let i = 0; i < 3; i++) for (const j of jobs) Promise.resolve().then(() => { try { j(); } catch {} });\n"
                                           "await tick(); ok();\n" },
    { "abort listeners after an interrupt", "const ac = new AbortController(); let x = 0;\n"
                                            "ac.signal.addEventListener('abort', () => { x++; }); ac.signal.addEventListener('abort', () => { try { null.x; } catch {} x++; });\n"
                                            "ac.signal.onabort = () => { try { null.y; } catch {} }; ac.abort('s'); await tick(); if (x !== 2) leak('listeners'); ok();\n" },
    { "duck reader failures with a working close", S "const mk = (read) => ({ read, get close() { [1].map((x) => x); return () => { [2].map((x) => x); }; } });\n"
                                                     "for (const rd of [() => Promise.resolve(-1), () => Promise.reject(new Error('r')), () => { throw new Error('t'); }, () => Promise.resolve({ valueOf() { throw new Error('v'); } })])\n"
                                                     "  await (async () => { for await (const l of st.lines(mk(rd))) {} })().then(() => leak('no error'), () => {});\n"
                                                     "let k = 0; for await (const l of st.lines(mk(() => Promise.resolve(k++ ? 0 : 1)))) {}\n"
                                                     "const rs = st.toReadableStream(mk(() => new Promise(() => {}))); const rr = rs.getReader(); rr.read(); await rr.cancel('c'); ok();\n" },
    { "oom-only: fast pipe settles and releases both locks", S "let n = 0, p; const rs = st.toReadableStream({ read(b) { if (n++ > 2) return Promise.resolve(0); b[0] = 65; return Promise.resolve(1); }, close() {} });\n"
                                                             "const ws = st.toWritableStream({ write(v) { return Promise.resolve(v.length); }, close() {} });\n"
                                                             "globalThis.__oom_check = () => p === undefined ? undefined : __oom_state(p) === 'pending' ? 'pipe never settled' : rs.locked || ws.locked ? 'pipe settled with a lock held' : undefined;\n"
                                                             "__oom_arm(); p = rs.pipeTo(ws); p.then(ok, ok);\n" },
    { "oom-only: pipeTo with queued chunks settles and releases both locks", "let p; const rs = new ReadableStream({ start(c) { c.enqueue(1); c.enqueue(2); c.close(); } }); const ws = new WritableStream({ write() {} });\n"
                                                                          "globalThis.__oom_check = () => p === undefined ? undefined : __oom_state(p) === 'pending' ? 'pipe never settled' : rs.locked || ws.locked ? 'pipe settled with a lock held' : undefined;\n"
                                                                          "__oom_nojobcache(); __oom_arm(); p = rs.pipeTo(ws); p.then(ok, ok);\n" },
    { "oom-only: pipeTo pulling chunk by chunk settles and releases both locks", "let p, k = 0; const rs = new ReadableStream({ async pull(c) { await 0; if (k++ < 2) c.enqueue(k); else c.close(); } }); const ws = new WritableStream({ async write() { await 0; } });\n"
                                                                                "globalThis.__oom_check = () => p === undefined ? undefined : __oom_state(p) === 'pending' ? 'pipe never settled' : rs.locked || ws.locked ? 'pipe settled with a lock held' : undefined;\n"
                                                                                "__oom_nojobcache(); __oom_arm(); p = rs.pipeTo(ws); p.then(ok, ok);\n" },
    { "oom-only: csv rows() returns an iterator with next() or throws", "const c = await import('dyna:csv'), f = await import('dyna:file'); const cf = new c.CSVFile(new f.Path('.obj/isweep-a.txt'));\n"
                                                                       "cf.create({ headers: ['a'], rows: [['1']], overwrite: true }); let it;\n"
                                                                       "globalThis.__oom_check = () => it !== undefined && (typeof it.next !== 'function' || typeof it[Symbol.asyncIterator] !== 'function') ? 'rows() returned an object without its prototype' : undefined;\n"
                                                                       "__oom_arm(); it = cf.rows(); ok();\n" },
    { "oom-only: dyna:llm APIError extends Error or the import fails", "let m; globalThis.__oom_check = () => m !== undefined && Object.getPrototypeOf(m.APIError) !== Error ? 'APIError without Error as its prototype' : undefined;\n"
                                                                     "__oom_arm(); m = await import('dyna:llm'); ok();\n" },
    { "oom-only: otp codes and key URIs are right or the call throws", "const o = await import('dyna:otp'); const k = new Uint8Array(20).fill(7); const want = o.hotpGenerate(k, 1n);\n"
                                                                        "__oom_arm(); const c = o.hotpGenerate(k, 1n, { digits: 6 }); if (c !== want || !o.hotpVerify(k, 1n, c) || o.hotpVerify(k, 2n, c)) leak('code');\n"
                                                                        "const u = o.keyURIParse(o.keyURIBuild({ type: 'totp', account: 'ab', issuer: 'i', secret: k })); if (u.account !== 'ab' || u.issuer !== 'i' || u.secret.length !== 20) leak('uri');\n"
                                                                        "if (!o.totpMatch(k, o.totpGenerate(k, { atSec: 90 }), { atSec: 90 })) leak('match'); ok();\n" },
    { "oom-only: log emits whole lines or throws", "const { Logger } = await import('dyna:log'); const lines = []; const L = new Logger({ dest: (l) => { lines.push(l); } });\n"
                                                   "globalThis.__oom_check = () => lines.some((l) => !l.endsWith('\\n') || JSON.parse(l).msg !== 'm\\0') ? 'a partial or wrong line ' + JSON.stringify(lines) : undefined;\n"
                                                   "const err = new Error('e');\n"
                                                   "__oom_arm(); L.child({ k: 'v' }).info({ a: 1, b: [1, { c: 'd' }] }, 'm\\0'); L.error(err, 'm\\0'); ok();\n" },
    { "oom-only: ai accumulator reads the whole message or throws", "const { MessageAccumulator } = await import('dyna:llm'); const a = new MessageAccumulator();\n"
                                                                   "const ev = (type, d) => 'event: ' + type + '\\ndata: ' + JSON.stringify(Object.assign({ type }, d)) + '\\n\\n';\n"
                                                                   "const sse = ev('message_start', { message: { id: 'm', type: 'message', role: 'assistant', content: [], model: 'x', stop_reason: null, usage: { input_tokens: 1, output_tokens: 1 } } })\n"
                                                                   "  + ev('content_block_start', { index: 0, content_block: { type: 'text', text: '' } }) + ev('content_block_delta', { index: 0, delta: { type: 'text_delta', text: 'hi\\0' } })\n"
                                                                   "  + ev('content_block_stop', { index: 0 }) + ev('message_delta', { delta: { stop_reason: 'end_turn' }, usage: { output_tokens: 2 } }) + ev('message_stop', {});\n"
                                                                   "__oom_arm(); const n = a.feed(sse.slice(0, 100)).length + a.feed(sse.slice(100)).length; if (n !== 6 || !a.done || a.message.content[0].text !== 'hi\\0') leak('events ' + n); ok();\n" },
    { "oom-only: fd sink writes of nothing and of one byte settle", S PEND "const w = [st.stdout().getWriter(), st.stderr().getWriter()]; for (let i = 0; i < 4; i++) await 0;\n"
                                                                    "__oom_nojobcache(); __oom_arm(); ps.push(w[0].write(new Uint8Array(0))); ps.push(w[1].write(new Uint8Array([10]))); ps.forEach((p) => p.then(ok, ok));\n" },
    { "oom-only: native sink writes of nothing and of bytes settle", S PEND "const w = [st.toFile('.obj/isweep-a.txt').getWriter(), st.toFile('.obj/isweep-b.txt').getWriter()]; for (let i = 0; i < 4; i++) await 0;\n"
                                                                     "__oom_nojobcache(); __oom_arm(); ps.push(w[0].write(new Uint8Array(0))); ps.push(w[1].write(new Uint8Array([65]))); ps.forEach((p) => p.then(ok, ok));\n" },
    { "oom-only: tee branch reads settle", PEND "let k = 0; const rs = new ReadableStream({ async pull(c) { await 0; if (k++ < 2) c.enqueue(k); else c.close(); } });\n"
                                           "__oom_arm(); const [a, b] = rs.tee(); const ra = a.getReader(), rb = b.getReader();\n"
                                           "for (const rd of [ra, rb]) for (let i = 0; i < 3; i++) { const x = rd.read(); ps.push(x); await x.then(() => 0, () => 0); }\nok();\n" },
    { "oom-only: byte stream tee branch reads settle", PEND "let k = 0; const rs = new ReadableStream({ type: 'bytes', async pull(c) { await 0; if (k++ < 2) c.enqueue(new Uint8Array([k, 2])); else { c.close(); if (c.byobRequest) c.byobRequest.respond(0); } } });\n"
                                                       "__oom_arm(); const [a, b] = rs.tee(); const ra = a.getReader(), rb = b.getReader({ mode: 'byob' });\n"
                                                       "for (let i = 0; i < 6; i++) { const x = i < 3 ? ra.read() : rb.read(new Uint8Array(4)); ps.push(x); await x.then(() => 0, () => 0); }\nok();\n" },
    { "oom-only: byte stream tee default-pair branch reads settle", PEND "const mk = () => { let k = 0; return new ReadableStream({ type: 'bytes', async pull(c) { await 0; if (k++ < 2) c.enqueue(new Uint8Array([k, 2])); else { c.close(); let q; try { q = c.byobRequest; } catch { q = c.byobRequest; } if (q) try { q.respond(0); } catch { q.respond(0); } } } }); };\n"
                                                             "const byob = false; __oom_arm(); const [a, b] = mk().tee(); const rds = [a, b].map((s) => byob ? s.getReader({ mode: 'byob' }) : s.getReader());\n"
                                                             "  for (let i = 0; i < 3; i++) { const xs = rds.map((rd) => byob ? rd.read(new Uint8Array(4)) : rd.read()); ps.push(...xs); for (const x of xs) await x.then(() => 0, () => 0); }\nok();\n" },
    { "oom-only: byte stream tee BYOB-pair branch reads settle", PEND "const mk = () => { let k = 0; return new ReadableStream({ type: 'bytes', async pull(c) { await 0; if (k++ < 2) c.enqueue(new Uint8Array([k, 2])); else { c.close(); let q; try { q = c.byobRequest; } catch { q = c.byobRequest; } if (q) try { q.respond(0); } catch { q.respond(0); } } } }); };\n"
                                                             "const byob = true; __oom_arm(); const [a, b] = mk().tee(); const rds = [a, b].map((s) => byob ? s.getReader({ mode: 'byob' }) : s.getReader());\n"
                                                             "  for (let i = 0; i < 3; i++) { const xs = rds.map((rd) => byob ? rd.read(new Uint8Array(4)) : rd.read()); ps.push(...xs); for (const x of xs) await x.then(() => 0, () => 0); }\nok();\n" },
    { "oom-only: TransformStream writes settle, reads settle unless the writable errored", "let ws = [], rs = []; globalThis.__oom_check = () => ws.some((q) => __oom_state(q) === 'pending') || (rs.some((q) => __oom_state(q) === 'pending') && ws.every((q) => __oom_state(q) === 'fulfilled')) ? 'a write or read never settled: ' + ws.concat(rs).map((q) => __oom_state(q)[0]).join('') : undefined;\n"
                                                                                          "const mk = [() => new TransformStream(undefined, undefined, { highWaterMark: 2 }), () => new TransformStream({ transform(c, k) { k.enqueue(c); } }, undefined, { highWaterMark: 2 })];\n"
                                                           "__oom_arm(); for (const f of mk) { const ts = f(); const w = ts.writable.getWriter(), r = ts.readable.getReader();\n"
                                                           "  ws.push(w.write(1)); rs.push(r.read()); ws.push(w.write(2)); rs.push(r.read()); }\nawait tick(); ok();\n" },
    { "oom-only: byte stream BYOB reads settle through respond", PEND "let k = 0; const rs = new ReadableStream({ type: 'bytes', pull(c) { const v = c.byobRequest.view; v[0] = 7; if (k++ < 2) c.byobRequest.respond(1); else { c.close(); try { c.byobRequest.respond(0); } catch { c.byobRequest.respond(0); } } } });\n"
                                                                 "__oom_arm(); const r = rs.getReader({ mode: 'byob' }); for (let i = 0; i < 4; i++) ps.push(r.read(new Uint8Array(4)));\nawait tick(); ok();\n" },
    { "oom-only: byte stream autoAllocate default reads settle", PEND "let k = 0; const rs = new ReadableStream({ type: 'bytes', autoAllocateChunkSize: 8, pull(c) { c.byobRequest.view[0] = 7; if (k++ < 2) c.byobRequest.respond(1); else c.close(); } });\n"
                                                                 "__oom_arm(); const r = rs.getReader(); for (let i = 0; i < 4; i++) ps.push(r.read());\nawait tick(); ok();\n" },
    { "oom-only: TextDecoderStream write rejects with the stored error after an armed OOM", "(async () => { const ts = new TextDecoderStream(); const r = ts.readable.getReader(); const w = ts.writable.getWriter(); let we, re; __oom_arm();\n"
                                                                                          "for (let i = 0; i < 6 && we === undefined && re === undefined; i++) { const wp = w.write(new Uint8Array([104, 105 + (i & 7), 106])).catch((e) => { we = e; });\n"
                                                                                          "  await tick(); await r.read().catch((e) => { re = e; }); await wp; }\n"
                                                                                          "if (re === undefined && we !== undefined) await r.read().catch((e) => { re = e; });\n"
                                                                                          "if (we !== undefined && re !== undefined && we !== re) globalThis.__oom_bad = 'write error ' + we + ' is not the stored error ' + re; })()" CATCH ";\n" },
};

static int oom_fails, oom_runs;

static int oom_once(const char* src, long n, long* used)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx;
    JSValue v, g, bad;
    int rc;
    int stalled = 0;
    memset(&isw, 0, sizeof(isw));
    js_std_set_worker_new_context_func(isweep_new_ctx);
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    if (!ctx)
        return 3;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__isweep_leak", JS_NewCFunction(ctx, isweep_leak, "__isweep_leak", 1));
    JS_SetPropertyStr(ctx, g, "__isweep_ok", JS_NewCFunction(ctx, isweep_ok, "__isweep_ok", 0));
    JS_SetHostPromiseRejectionTracker(rt, isweep_tracker, NULL);
    oom_armed = strstr(src, "__oom_arm()") != NULL;
    oom_arm_n = n;
    oomrt_fail_at = n && !oom_armed ? n : LONG_MAX;
    v = JS_Eval(ctx, src, strlen(src), "<oomsweep>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    rc = JS_IsException(v) ? 1 : 0;
    JS_FreeValue(ctx, v);
    if (rc) {
        JSValue ex = JS_GetException(ctx);
        const char* m = JS_ToCString(ctx, ex);
        stalled = m && strstr(m, "can never settle") != NULL;
        if (m)
            JS_FreeCString(ctx, m);
        JS_FreeValue(ctx, ex);
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
    }
    else if (js_std_loop(ctx))
        rc = 1;
    else if (JS_HasException(ctx))
        rc = 2;
    if (used)
        *used = LONG_MAX - oomrt_fail_at;
    oomrt_fail_at = 0;
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    bad = JS_GetPropertyStr(ctx, g, "__oom_bad");
    if (!JS_IsException(bad) && !JS_IsUndefined(bad)) {
        const char* s = JS_ToCString(ctx, bad);
        fprintf(stderr, "oom N=%ld oracle: %s\n", n, s ? s : "?");
        if (s)
            JS_FreeCString(ctx, s);
        rc = 4;
    }
    JS_FreeValue(ctx, bad);
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    bad = rc == 0 || stalled ? JS_GetPropertyStr(ctx, g, "__oom_check") : JS_UNDEFINED;
    if (JS_IsFunction(ctx, bad)) {
        JSValue res = JS_Call(ctx, bad, JS_UNDEFINED, 0, NULL);
        if (JS_IsString(res)) {
            const char* s = JS_ToCString(ctx, res);
            fprintf(stderr, "oom N=%ld check: %s\n", n, s ? s : "?");
            if (s)
                JS_FreeCString(ctx, s);
            rc = 4;
        } else if (JS_IsException(res)) {
            fprintf(stderr, "oom N=%ld check threw\n", n);
            rc = 4;
        }
        JS_FreeValue(ctx, res);
    }
    JS_FreeValue(ctx, bad);
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    oom_armed = 0;
    JS_FreeValue(ctx, g);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return rc;
}

static void oom_case(const char* name, const char* body)
{
    const char* only = getenv("ISWEEP_ONLY");
    long points = getenv("OOM_POINTS") ? atol(getenv("OOM_POINTS")) : 400, total = 0, step, n, stale = 0, crash = 0, ran = 0, failed = 0, firstbad = 0;
    size_t len = strlen(ISWEEP_PRE) + strlen(body) + 1;
    char* src;
    double c0;
    int rc;
    if (only && !strstr(name, only))
        return;
    if (isweep_shard_skip())
        return;
    if (isweep_case_cached("o", name, body, 0))
        return;
    c0 = isweep_now_ms();
    src = malloc(len);
    if (!src)
        return;
    snprintf(src, len, "%s%s", ISWEEP_PRE, body);
    if (getenv("OOM_N")) {
        rc = isweep_oom_once(src, atol(getenv("OOM_N")), &total);
        printf("  oom [%s] N=%s rc=%d allocations=%ld\n", name, getenv("OOM_N"), rc, total);
        free(src);
        return;
    }
    if (!getenv("ISWEEP_NOFORK") && isweep_write_src(src) != 0) {
        printf("  FAIL: [oom %s] cannot write %s\n", name, ISWEEP_SRC);
        oom_fails++;
        free(src);
        return;
    }
    rc = isweep_oom_run(src, 0, &total);
    if (rc != 0 || total <= 0) {
        printf("  FAIL: [oom %s] control run rc=%d allocations=%ld\n", name, rc, total);
        oom_fails++;
        free(src);
        isweep_timeline(ISWEEP_PROG, name, "oom fail", isweep_now_ms() - c0);
        return;
    }
    step = points > 0 && total > points && !strstr(body, "__oom_arm()") ? total / points : 1;
    for (n = 1; n <= total; n += step) {
        rc = isweep_oom_run(src, n, NULL);
        oom_runs++;
        ran++;
        if (rc == 1)
            failed++;
        else if (rc >= 2) {
            if (!firstbad)
                firstbad = n;
            if (rc == 2 || rc == 4)
                stale++;
            else
                crash++;
            if (getenv("OOM_VERBOSE"))
                printf("  bad N=%ld rc=%d\n", n, rc);
        }
    }
    free(src);
    if (stale || crash) {
        oom_fails++;
        printf("  FAIL: [oom %s] %ld runs over %ld allocations: %ld crashed, %ld left an exception pending or broke the oracle (first N=%ld)\n", name, ran, total, crash, stale, firstbad);
    } else {
        printf("  ok: [oom %s] %ld runs over %ld allocations (step %ld), %ld failed cleanly\n", name, ran, total, step, failed);
    }
    if (stale || crash)
        isweep_case_done(0, "%ld crashed, %ld left an exception pending", crash, stale);
    else
        isweep_case_done(1, "%ld runs over %ld allocations (step %ld), %ld failed cleanly", ran, total, step, failed);
    isweep_timeline(ISWEEP_PROG, name, stale || crash ? "oom fail" : "oom ok", isweep_now_ms() - c0);
    fflush(stdout);
}

int main(int argc, char** argv)
{
    size_t i;
    long max_n = getenv("ISWEEP_MAX") ? atol(getenv("ISWEEP_MAX")) : 20000;
    int erc = isweep_enter(argc, argv), rc;
    if (erc != ISWEEP_PARENT)
        return erc;
    if (!getenv("ISWEEP_OOM_ONLY")) {
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            if (!strncmp(cases[i][0], "oom-only:", 9))
                continue;
            alarm(1800);
            isweep_case(cases[i][0], cases[i][1], max_n);
        }
        alarm(1800);
        isw_expect_bad = 1;
        isweep_case("oracle self-test: a native that takes the interrupt and calls JS again", BUSY "(async () => { __swallow_call(busy); })()" CATCH ";\n", max_n);
        isw_expect_bad = 0;
    }
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            if (!strncmp(cases[i][0], "boundary:", 9))
                continue;
            alarm(1800);
            oom_case(cases[i][0], cases[i][1]);
        }
    unlink(".obj/isweep-a.txt");
    unlink(".obj/isweep-b.txt");
    isweep_leave_workdir();
    rc = isweep_report("stream_isweep");
    printf("stream_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
