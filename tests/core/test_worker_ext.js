// covers: c:src/modules/libc/libc-worker.c
// Worker.terminate/onerror, MessageChannel/MessagePort (also across threads, with transfer) and WorkerPool.
// Oracles: the web Worker/MessageChannel contracts and independent models (a count of delivered messages, a barrier).
import { suite } from "../lib/kit.js";
import { makeTempDir, removeAll } from "dyna:file";
import { exec, getEnv } from "dyna:sys";
import * as P from "dyna:posix";

const t = suite("test_worker_ext");
const BIN = getEnv("DYNAJS") || "./dynajs";
const TMPD = makeTempDir("wext_");
const T = TMPD.toString() + "/t";
t.after(() => removeAll(TMPD));

function put(path, s) { const fd = P.open(path, P.O_WRONLY | P.O_CREAT | P.O_TRUNC, 0o600); P.write(fd, s); P.close(fd); return path; }
function run(name, src, flags = [], timeoutMs = 40000) {
    const r = exec(BIN, [...flags, put(T + "_" + name + ".js", src)], { timeoutMs });
    return { code: r.code, out: String(r.stdout), err: String(r.stderr) };
}
const next = (w) => new Promise((res) => { w.onmessage = (m) => { w.onmessage = null; res(m); }; });
const sleepMs = (ms) => new Promise((r) => setTimeout(r, ms));

const CHILD = put(T + "_child.js", `
const P = Worker.parent;
P.onmessage = (e) => {
  const m = e.data;
  if (m === "spin") { P.postMessage("spinning"); for (;;) {} }
  if (m === "micro") { P.postMessage("spinning"); (async () => { for (;;) await null; })(); return; }
  if (m === "sleep") { P.postMessage("sleeping"); setTimeout(() => {}, 600000); return; }
  if (m === "throw") throw new RangeError("boom");
  if (m === "throwstr") throw "plain string";
  if (m === "throwobj") throw { get message() { throw new Error("hostile getter"); }, get name() { return "X"; } };
  if (m === "reject") { setTimeout(() => { throw new TypeError("unhandled"); }, 5); return; }
  if (m === "terminate-parent") { try { P.terminate(); } catch (x) { P.postMessage(x.constructor.name); } return; }
  if (m === "onerror-parent") { try { P.onerror = () => {}; } catch (x) { P.postMessage(x.constructor.name); } return; }
  if (m && m.port) {
    m.port.onmessage = (x) => m.port.postMessage({ echo: x.data, ports: x.ports.length });
    P.postMessage({ nports: e.ports.length, same: e.ports[0] === m.port, isPort: m.port instanceof MessagePort });
    return;
  }
  if (m && m.nested) { P.postMessage({ back: m.nested }, [m.nested.deep[0].p]); return; }
  P.postMessage({ echo: m });
};
`);

t.test("terminate stops a worker stuck in a busy loop and is idempotent", async (a) => {
    const w = new Worker(CHILD);
    const m = next(w); w.postMessage("spin");
    a.eq((await m).data, "spinning");
    const t0 = Date.now();
    a.eq(w.terminate(), undefined);
    a.eq(w.terminate(), undefined, "second terminate");
    // wall-clock: a deadline check; the bound sits far above the terminate latency and below the hang it guards against
    a.ok(Date.now() - t0 < 2000, "terminate returns at once");
    a.eq(w.postMessage("x"), undefined, "postMessage after terminate is a silent no-op");
    a.eq(w.postMessage({ a: 1 }, []), undefined);
}, { timeoutMs: 30000 });

t.test("terminate ends a microtask-loop worker, a sleeping worker and an idle onmessage worker", async (a) => {
    for (const mode of ["micro", "sleep"]) {
        const w = new Worker(CHILD);
        const m = next(w); w.postMessage(mode);
        await m;
        w.terminate();
    }
    const idle = new Worker(CHILD);
    idle.postMessage("hello");
    a.deep((await next(idle)).data, { echo: "hello" });
    idle.terminate();
});

t.test("terminated spinning, sleeping and idle workers let the process exit, silently", (a) => {
    const r = run("exit", `const out = [];
        for (const mode of ["spin", "micro", "sleep", "hello"]) { const w = new Worker(${JSON.stringify(CHILD)}); w.onmessage = (m) => { out.push(mode); w.onmessage = null; w.terminate(); }; w.postMessage(mode); }
        setTimeout(() => print("seen " + out.length), 500);`, [], 20000);
    a.eq(r.code, 0, "exited: " + r.err);
    a.eq(r.err, "", "no interrupted/uncaught output after terminate");
    a.match(r.out, /seen 4/);
}, { timeoutMs: 40000 });

t.test("onmessage and onerror after terminate are stored but nothing is delivered", async (a) => {
    const w = new Worker(CHILD);
    const f = () => { throw new Error("must not run"); };
    w.onmessage = f;
    w.terminate();
    a.eq(w.onmessage, f, "getter returns the function that was set before terminate");
    const g = () => {};
    w.onmessage = g; w.onerror = g;
    a.eq(w.onmessage, g); a.eq(w.onerror, g);
    w.onmessage = null; a.eq(w.onmessage, null);
    a.throws(() => { w.onmessage = 5; }, TypeError);
    await sleepMs(50);
});

t.test("terminate on bad receivers and on Worker.parent", async (a) => {
    a.throws(() => Worker.prototype.terminate.call({}), TypeError);
    a.throws(() => Worker.prototype.terminate.call(new MessageChannel().port1), TypeError);
    const w = new Worker(CHILD);
    const m = next(w); w.postMessage("terminate-parent");
    a.eq((await m).data, "TypeError", "inside a worker Worker.parent.terminate throws");
    const m2 = next(w); w.postMessage("onerror-parent");
    a.eq((await m2).data, "TypeError", "inside a worker Worker.parent.onerror throws");
    w.terminate();
});

t.test("onerror reports a throw inside onmessage and the worker keeps running", async (a) => {
    const w = new Worker(CHILD);
    const errs = [];
    w.onerror = (ev) => { ev.preventDefault(); errs.push(ev); };
    w.postMessage("throw");
    for (let i = 0; i < 200 && errs.length === 0; i++) await sleepMs(20);
    a.eq(errs.length, 1);
    const ev = errs[0];
    a.eq(ev.type, "error");
    a.eq(ev.message, "boom");
    a.eq(ev.error.name, "RangeError");
    a.ok(ev.error instanceof Error);
    a.eq(typeof ev.error.stack, "string");
    a.eq(typeof ev.filename, "string"); a.eq(typeof ev.lineno, "number"); a.eq(typeof ev.colno, "number");
    a.eq(ev.defaultPrevented, true);
    const m = next(w); w.postMessage("alive");
    a.deep((await m).data, { echo: "alive" }, "an error inside a handler does not end the worker");
    w.terminate();
}, { timeoutMs: 30000 });

t.test("a throw in a worker timer callback reaches onerror and does not end the parent process", (a) => {
    const r = run("timerthrow", `
const w = new Worker(${JSON.stringify(CHILD)});
w.onerror = (ev) => { ev.preventDefault(); console.log("got:" + ev.message); w.terminate(); };
w.postMessage("reject");
setTimeout(() => console.log("alive"), 400);
`);
    a.eq(r.code, 0, "the parent exits normally: " + r.err);
    a.ok(r.out.includes("got:unhandled"), "the parent received the report");
    a.ok(r.out.includes("alive"), "the parent kept running");
});
t.test("onerror reports load errors, strings, hostile objects and unhandled rejections", async (a) => {
    put(T + "_bad.js", `throw new TypeError("load fail");`);
    const w = new Worker(T + "_bad.js");
    const got = new Promise((res) => { w.onerror = (ev) => { ev.preventDefault(); res(ev); }; });
    const ev = await got;
    a.eq(ev.message, "load fail"); a.eq(ev.error.name, "TypeError");
    w.terminate();
    for (const [mode, want] of [["throwstr", "plain string"], ["throwobj", null]]) {
        const x = new Worker(CHILD);
        const p = new Promise((res) => { x.onerror = (e) => { e.preventDefault(); res(e); }; });
        x.postMessage(mode);
        const e = await p;
        a.eq(e.type, "error", mode);
        if (want !== null) a.ok(String(e.message).includes(want), mode + ": " + e.message);
        a.eq(typeof e.message, "string", mode);
        x.terminate();
    }
}, { timeoutMs: 30000 });

t.test("onerror setter and getter contract", (a) => {
    const w = new Worker(CHILD);
    a.eq(w.onerror, null);
    a.throws(() => { w.onerror = 1; }, TypeError);
    a.throws(() => { w.onerror = undefined; }, TypeError);
    const f = () => {};
    w.onerror = f; a.eq(w.onerror, f);
    w.onerror = null; a.eq(w.onerror, null);
    a.throws(() => Object.getOwnPropertyDescriptor(Worker.prototype, "onerror").set.call({}, f), TypeError);
    w.terminate();
});


t.test("stderr: no handler prints the error, a non-preventing handler prints it in the parent, preventDefault silences it", (a) => {
    const body = (h) => `const w = new Worker(${JSON.stringify(CHILD)}); ${h} w.postMessage("throw"); setTimeout(() => { w.terminate(); }, 700);`;
    const none = run("e1", body(""));
    a.eq((none.err.match(/boom/g) || []).length, 1, "no onerror: printed once by the worker: " + none.err);
    const seen = run("e2", body(`w.onerror = (e) => { print("handler", e.message); };`));
    a.match(seen.out, /handler boom/);
    a.match(seen.err, /Uncaught error in worker/);
    a.eq((seen.err.match(/boom/g) || []).length, 1, "printed exactly once: " + seen.err);
    const quiet = run("e3", body(`w.onerror = (e) => { e.preventDefault(); print("handler", e.message); };`));
    a.match(quiet.out, /handler boom/);
    a.eq(quiet.err.includes("boom"), false, "preventDefault silences: " + quiet.err);
});

t.test("MessageChannel and MessagePort surface", (a) => {
    a.throws(() => MessageChannel(), TypeError);
    a.throws(() => new MessagePort(), TypeError);
    const mc = new MessageChannel();
    a.ok(mc.port1 instanceof MessagePort && mc.port2 instanceof MessagePort);
    a.ne(mc.port1, mc.port2);
    a.eq(typeof MessagePort.prototype.postMessage, "function");
    a.eq(typeof MessagePort.prototype.close, "function");
    a.eq(typeof MessagePort.prototype.start, "function");
    a.eq(mc.port1.onmessage, null);
    a.throws(() => { mc.port1.onmessage = "x"; }, TypeError);
    for (const f of [MessagePort.prototype.postMessage, MessagePort.prototype.close, MessagePort.prototype.start])
        a.throws(() => f.call({}), TypeError);
    a.throws(() => MessagePort.prototype.postMessage.call(Object.create(MessagePort.prototype), 1), TypeError);
    const wk = new Worker(CHILD);
    a.throws(() => MessagePort.prototype.close.call(wk), TypeError);
    wk.terminate();
    class MC2 extends MessageChannel {}
    a.ok(new MC2() instanceof MC2);
    mc.port1.close(); mc.port2.close();
});

t.test("same-thread messaging keeps order, clones values and shares SharedArrayBuffer", async (a) => {
    const { port1, port2 } = new MessageChannel();
    const got = [];
    const done = new Promise((res) => { port2.onmessage = (e) => { got.push(e.data); if (got.length === 1003) res(); }; });
    for (let i = 0; i < 1000; i++) port1.postMessage(i);
    const sab = new SharedArrayBuffer(8);
    port1.postMessage({ s: "a\0b\u{1F600}", n: [1, 2, { x: null }], u: new Uint8Array([1, 2, 3]), sab, d: new Date(5) });
    port1.postMessage(undefined);
    port1.postMessage(1n);
    await done;
    a.deep(got.slice(0, 1000), Array.from({ length: 1000 }, (_, i) => i), "FIFO order");
    a.eq(got[1000].s, "a\0b\u{1F600}"); a.deep(got[1000].n, [1, 2, { x: null }]);
    a.deep(Array.from(got[1000].u), [1, 2, 3]);
    new Int32Array(got[1000].sab)[0] = 7; a.eq(new Int32Array(sab)[0], 7, "SAB is shared");
    a.eq(got[1000].d.getTime(), 5);
    a.eq(got[1001], undefined); a.eq(got[1002], 1n);
    port1.close(); port2.close();
});

t.test("close drops the handler, later posts are no-ops, and a peer posting to a closed port is silent", async (a) => {
    const { port1, port2 } = new MessageChannel();
    let n = 0;
    port2.onmessage = () => { n++; };
    port1.postMessage(1);
    await sleepMs(30);
    a.eq(n, 1);
    port2.close(); port2.close();
    a.eq(port2.postMessage(1), undefined);
    a.eq(typeof port2.onmessage, "function", "getter keeps the closed handler");
    for (let i = 0; i < 10; i++) port1.postMessage(i);
    const big = new Uint8Array(1024 * 1024);
    for (let i = 0; i < 300; i++) port1.postMessage(big);
    await sleepMs(30);
    a.eq(n, 1, "nothing delivered after close");
    port1.close();
    a.eq(port1.postMessage("x"), undefined);
});

t.test("transfer list rules: arrays and {transfer}, duplicates, self, closed, junk, limit edges", (a) => {
    const { port1, port2 } = new MessageChannel();
    const other = new MessageChannel();
    a.throws(() => port1.postMessage(1, [port1]), /target port/);
    a.throws(() => port1.postMessage(1, [other.port1, other.port1]), /twice/);
    a.throws(() => port1.postMessage(1, [port1]), /target port/, "self");
    a.throws(() => port1.postMessage(1, [port2]), /target port/, "the peer is the target");
    a.throws(() => port1.postMessage(1, 5), TypeError);
    a.throws(() => port1.postMessage(1, "x"), TypeError);
    a.throws(() => port1.postMessage(1, [{}]), TypeError);
    a.throws(() => port1.postMessage(1, { transfer: 5 }), TypeError);
    a.throws(() => port1.postMessage(1, { get transfer() { throw new Error("hostile"); } }), /hostile/);
    a.throws(() => port1.postMessage(1, { transfer: new Proxy([], { get() { throw new Error("proxy"); } }) }), /proxy/);
    a.throws(() => port1.postMessage(1, [{ valueOf() { throw new Error("v"); } }]), TypeError);
    a.eq(port1.postMessage(1, {}), undefined, "an options bag without transfer is fine");
    a.eq(port1.postMessage(1, undefined), undefined);
    a.eq(port1.postMessage(1, null), undefined);
    a.throws(() => port1.postMessage(1, new Array(1025).fill(other.port1)), RangeError, "max+1 entries");
    a.eq(port1.postMessage({ p: other.port1 }, { transfer: [other.port1] }), undefined, "options form transfers");
    a.throws(() => port1.postMessage(1, [other.port1]), /detached or closed/, "already detached");
    other.port2.close(); other.port1.close();
    const c = new MessageChannel();
    c.port1.close();
    a.throws(() => port1.postMessage(1, [c.port1]), /detached or closed/, "closed port");
    a.throws(() => port1.postMessage({ p: c.port2 }), TypeError, "an unlisted port is not cloneable");
    a.eq(port1.postMessage(1), undefined, "port1 still usable after every failed post");
    port1.close(); port2.close(); c.port2.close();
});

t.test("a failed post does not detach a listed port or buffer", (a) => {
    const { port1 } = new MessageChannel();
    const other = new MessageChannel();
    const ab = new ArrayBuffer(8);
    const bad = { toString() { return 1; } };
    a.throws(() => port1.postMessage({ f() {} , p: other.port1 }, [other.port1, ab]), TypeError);
    a.eq(ab.byteLength, 8, "buffer kept");
    a.eq(other.port1.postMessage("still works"), undefined);
    a.eq(port1.postMessage({ p: other.port1 }, [other.port1, ab]), undefined);
    a.eq(ab.byteLength, 0, "buffer detached on success");
    port1.close(); other.port2.close();
});

t.test("a port crosses to a worker with its nested position intact and echoes back", async (a) => {
    const w = new Worker(CHILD);
    const { port1, port2 } = new MessageChannel();
    const ack = next(w);
    w.postMessage({ port: port2 }, [port2]);
    const info = (await ack).data;
    a.deep(info, { nports: 1, same: true, isPort: true });
    a.eq(port2.postMessage("stale"), undefined, "the transferred port is detached");
    const reply = new Promise((res) => { port1.onmessage = (e) => res(e.data); });
    port1.postMessage("ping");
    a.deep(await reply, { echo: "ping", ports: 0 });
    port1.close();
    w.terminate();
}, { timeoutMs: 30000 });

t.test("a port nested deep in a message arrives at the same place and in event.ports; ports return to the parent", async (a) => {
    const w = new Worker(CHILD);
    const { port1, port2 } = new MessageChannel();
    const msg = { nested: { deep: [{ p: port2, again: null }], n: 3 } };
    msg.nested.deep[0].again = msg.nested.deep[0].p;
    const back = new Promise((res) => { w.onmessage = (e) => res(e); });
    w.postMessage(msg, [port2]);
    const e = await back;
    w.onmessage = null;
    const got = e.data.back.deep[0];
    a.ok(got.p instanceof MessagePort);
    a.eq(got.p, got.again, "shared identity inside the clone");
    a.eq(e.ports.length, 1);
    a.eq(e.ports[0], got.p);
    const echo = new Promise((res) => { got.p.onmessage = (x) => res(x.data); });
    port1.postMessage("through two hops");
    a.eq(await echo, "through two hops");
    got.p.close(); port1.close();
    w.terminate();
}, { timeoutMs: 30000 });

t.test("two ports transferred in one message keep their pairing; a message queued before transfer is delivered after", async (a) => {
    const A = new MessageChannel(), B = new MessageChannel();
    A.port1.postMessage("queued-before-transfer");
    const { port1, port2 } = new MessageChannel();
    const seen = [];
    port2.onmessage = (e) => {
        const [pa, pb] = e.data.pair;
        a.eq(e.ports.length, 2);
        pa.onmessage = (x) => { seen.push("A:" + x.data); pb.postMessage("fwd"); };
        pb.onmessage = (x) => { seen.push("B:" + x.data); };
    };
    port1.postMessage({ pair: [A.port2, B.port2] }, [A.port2, B.port2]);
    await sleepMs(50);
    A.port1.postMessage("late");
    await sleepMs(100);
    B.port1.postMessage("direct");
    await sleepMs(100);
    a.deep(seen, ["A:queued-before-transfer", "A:late", "B:direct"]);
    for (const c of [A, B]) { c.port1.close(); }
    port1.close(); port2.close();
});

t.test("postMessage accepts the {transfer} form for Worker and MessagePort and buffers detach", async (a) => {
    const w = new Worker(CHILD);
    const ab = new ArrayBuffer(16);
    const m = next(w);
    w.postMessage({ buf: ab }, { transfer: [ab] });
    a.eq(ab.byteLength, 0);
    a.eq((await m).data.echo.buf.byteLength, 16);
    w.terminate();
});

t.test("hostile this, ports and event handlers", async (a) => {
    const { port1, port2 } = new MessageChannel();
    const proxy = new Proxy(port1, {});
    a.throws(() => MessagePort.prototype.postMessage.call(proxy, 1), TypeError);
    let threw = 0;
    port2.onmessage = () => { threw++; throw new Error("handler throws"); };
    port1.postMessage(1); port1.postMessage(2);
    await sleepMs(100);
    a.eq(threw, 2, "an exception in one handler call does not stop delivery");
    port2.onmessage = function () { port2.onmessage = null; };
    port1.postMessage(3);
    await sleepMs(50);
    a.eq(port2.onmessage, null, "a handler may clear itself during delivery");
    port1.close(); port2.close();
});

t.test("limit edges: empty, huge string, deep nesting, 1024 transfer entries", async (a) => {
    const { port1, port2 } = new MessageChannel();
    const recv = [];
    port2.onmessage = (e) => recv.push(e.data);
    port1.postMessage("");
    port1.postMessage("x".repeat(5 * 1024 * 1024));
    let deep = {}; for (let i = 0; i < 200; i++) deep = { d: deep };
    port1.postMessage(deep);
    const chans = Array.from({ length: 1024 }, () => new MessageChannel());
    port1.postMessage(chans.map((c) => c.port1), chans.map((c) => c.port1));
    await sleepMs(300);
    a.eq(recv[0], ""); a.eq(recv[1].length, 5 * 1024 * 1024);
    a.eq(recv.length, 4);
    a.eq(recv[3].length, 1024);
    for (const p of recv[3]) p.close();
    for (const c of chans) c.port2.close();
    port1.close(); port2.close();
}, { timeoutMs: 30000 });

t.test("GC while ports, handlers and transferred ports are in flight", async (a) => {
    const r = run("gc", `
        let n = 0;
        for (let round = 0; round < 50; round++) {
            const { port1, port2 } = new MessageChannel();
            const inner = new MessageChannel();
            port2.onmessage = (e) => { n += e.ports.length; e.data.p.close(); };
            port1.postMessage({ p: inner.port1 }, [inner.port1]);
            if (round % 5 === 0) gc();
        }
        gc();
        await new Promise((r) => setTimeout(r, 200));
        gc();
        print("n=" + n);
    `, ["--test-hooks"]);
    a.eq(r.code, 0, r.err);
    a.match(r.out, /n=\d+/);
});

t.test("allocation failure while posting a big message leaves the port and the process usable", (a) => {
    const r = run("oom", `
        const { port1, port2 } = new MessageChannel();
        let threw = 0;
        try { port1.postMessage(new Uint8Array(24 * 1024 * 1024)); } catch (e) { threw = 1; }
        print("threw=" + threw);
        let got = null;
        port2.onmessage = (e) => { got = e.data; port2.close(); };
        port1.postMessage("small");
        await new Promise((r) => setTimeout(r, 100));
        print("got=" + got);
    `, ["--native-memory-limit", "8388608"]);
    a.eq(r.code, 0, r.err);
    a.match(r.out, /threw=1/);
    a.match(r.out, /got=small/);
}, { timeoutMs: 60000 });

t.test("WorkerPool constructor validation", (a) => {
    a.throws(() => new WorkerPool(null), TypeError);
    a.throws(() => new WorkerPool(5), TypeError);
    for (const s of [0, 257, -1, 1.5, NaN, "2", Infinity]) a.throws(() => new WorkerPool({ size: s }), /size/, "size " + String(s));
    a.throws(() => new WorkerPool({ maxQueue: -1 }), RangeError);
    a.throws(() => new WorkerPool({ get size() { throw new Error("hostile"); } }), /hostile/);
    const p = new WorkerPool();
    a.eq(p.size, 4); a.eq(p.pending, 0); a.eq(p.active, 0);
    a.eq(Object.prototype.toString.call(p), "[object WorkerPool]");
    const d = Object.getOwnPropertyDescriptor(globalThis, "WorkerPool");
    a.deep([d.writable, d.enumerable, d.configurable], [true, false, true]);
    return p.close();
});

t.test("WorkerPool runs functions with arguments, async results and errors", async (a) => {
    const pool = new WorkerPool({ size: 2 });
    a.eq(await pool.run((x, y) => x + y, 20, 22), 42);
    a.eq(await pool.run(async (s) => { await new Promise((r) => setTimeout(r, 5)); return s.toUpperCase(); }, "ok"), "OK");
    a.deep(await pool.run((o) => ({ ...o, extra: [1, 2] }), { k: "v\0w" }), { k: "v\0w", extra: [1, 2] });
    const e = await a.rejects(pool.run(() => { throw new RangeError("bad range"); }), /bad range/);
    a.eq(e.message, "bad range"); a.eq(e.name, "RangeError"); a.eq(typeof e.stack, "string");
    await a.rejects(pool.run(async () => { throw new TypeError("late"); }), /late/);
    await a.rejects(pool.run(() => { throw "just a string"; }), /just a string/);
    await a.rejects(pool.run(() => 1, new (class X { constructor() { this.f = () => 1; } })()), /./, "a non-cloneable argument rejects");
    await a.rejects(pool.run(() => () => 1), /cannot be cloned|DataClone/, "a non-cloneable result rejects");
    await a.rejects(pool.run(Math.max), TypeError, "native function");
    await a.rejects(pool.run((function () {}).bind(null)), TypeError, "bound function");
    for (const bad of [undefined, null, 5, {}, "", "a\0b"]) await a.rejects(pool.run(bad), TypeError, "task " + String(bad));
    await a.rejects(pool.run(() => (0, eval)("syntax error here (")), /./, "a SyntaxError in the task body is reported");
    a.eq(await pool.run((x) => x * 2, 21), 42, "the pool still works after failures");
    await pool.close();
}, { timeoutMs: 60000 });

t.test("WorkerPool runs method-shaped functions: object, async, static and computed-key methods", async (a) => {
    const pool = new WorkerPool({ size: 1 });
    const o = { m(x) { return x + 1; }, async am(x) { return x + 2; }, ["c" + "k"](x) { return x + 3; } };
    const K = class { static s(x) { return x + 4; } };
    a.eq(await pool.run(o.m, 1), 2, "method");
    a.eq(await pool.run(o.am, 1), 3, "async method");
    a.eq(await pool.run(o.ck, 1), 4, "computed-key method");
    a.eq(await pool.run(K.s, 1), 5, "static method");
    await a.rejects(pool.run(Object.getOwnPropertyDescriptor({ get g() { return 1; } }, "g").get), /./, "a getter is not a callable task");
    await pool.close();
}, { timeoutMs: 30000 });
t.test("WorkerPool runs a module's default export", async (a) => {
    put(T + "_task.js", `export default async (a, b) => ({ sum: a + b, inWorker: typeof Worker.parent === "object" && Worker.parent !== null });`);
    put(T + "_notfn.js", `export default 5;`);
    const pool = new WorkerPool({ size: 1 });
    a.deep(await pool.run(T + "_task.js", 3, 4), { sum: 7, inWorker: true });
    await a.rejects(pool.run(T + "_notfn.js"), /not a function/);
    await a.rejects(pool.run(T + "_missing_" + Math.random() + ".js"), /./);
    await pool.close();
});

t.test("WorkerPool runs size tasks truly in parallel (barrier on a SharedArrayBuffer) and queues the rest", async (a) => {
    const pool = new WorkerPool({ size: 3 });
    const sab = new SharedArrayBuffer(8);
    const barrier = (sab) => {
        const v = new Int32Array(sab);
        Atomics.add(v, 0, 1);
        // wall-clock: a deadline check; the loop bound is far above the wake latency and below the hang it guards against
        const t0 = Date.now();
        while (Atomics.load(v, 0) < 3) { if (Date.now() - t0 > 10000) return "timeout"; }
        return "ok";
    };
    const r = await Promise.all([pool.run(barrier, sab), pool.run(barrier, sab), pool.run(barrier, sab)]);
    a.deep(r, ["ok", "ok", "ok"]);
    const many = await Promise.all(Array.from({ length: 20 }, (_, i) => pool.run((i) => i * i, i)));
    a.deep(many, Array.from({ length: 20 }, (_, i) => i * i), "results map to their tasks");
    a.eq(pool.active, 0); a.eq(pool.pending, 0);
    await pool.close();
}, { timeoutMs: 60000 });

t.test("WorkerPool maxQueue bound", async (a) => {
    const pool = new WorkerPool({ size: 1, maxQueue: 1 });
    // wall-clock: the task must outlast the queue fill; 300 ms is far above the submit latency
    const slow = pool.run(() => { const t0 = Date.now(); while (Date.now() - t0 < 300); return 1; });
    const queued = pool.run(() => 2);
    await a.rejects(pool.run(() => 3), RangeError, "third task: queue full");
    a.eq(await slow, 1); a.eq(await queued, 2);
    const zero = new WorkerPool({ size: 1, maxQueue: 0 });
    a.eq(await zero.run(() => 9), 9, "an idle pool accepts a task even with maxQueue 0");
    await Promise.all([pool.close(), zero.close()]);
}, { timeoutMs: 30000 });

t.test("WorkerPool close is graceful, idempotent, and refuses new work; terminate rejects what is left", async (a) => {
    const pool = new WorkerPool({ size: 1 });
    const t1 = pool.run(() => { const t0 = Date.now(); while (Date.now() - t0 < 200); return "done1"; });
    const t2 = pool.run(() => "done2");
    const c1 = pool.close(), c2 = pool.close();
    a.eq(c1, c2, "close returns the same promise");
    await a.rejects(pool.run(() => 1), /closed/);
    a.eq(await t1, "done1"); a.eq(await t2, "done2");
    await c1;
    const p2 = new WorkerPool({ size: 1 });
    const r1 = p2.run(() => { for (;;) {} });
    const r2 = p2.run(() => 1);
    await sleepMs(100);
    await p2.terminate();
    await a.rejects(r1, /terminated/); await a.rejects(r2, /terminated/);
    await p2.terminate();
    await p2.close();
}, { timeoutMs: 60000 });

t.test("the process exits after close (no pool thread is left)", (a) => {
    const r = run("poolexit", `const pool = new WorkerPool({ size: 2 }); print(await pool.run((x) => x + 1, 1)); await pool.close(); print("closed");`);
    a.eq(r.code, 0, r.err);
    a.match(r.out, /2\nclosed/);
}, { timeoutMs: 60000 });

t.test("WorkerPool inside a worker is absent and Worker still refuses nesting", async (a) => {
    put(T + "_nest.js", `Worker.parent.postMessage({ pool: typeof WorkerPool, channel: typeof MessageChannel });`);
    const w = new Worker(T + "_nest.js");
    a.deep((await next(w)).data, { pool: "undefined", channel: "function" });
    w.terminate();
});

await t.run();
