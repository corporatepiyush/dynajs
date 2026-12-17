// covers: integration c:src/modules/libc/libc-wst-core.c c:src/modules/libc/libc-wst-rs.c c:src/modules/libc/libc-wst-bytes.c c:src/modules/libc/libc-wst-pipe.c c:src/modules/libc/libc-wst-misc.c c:src/modules/libc/libc-wst-ts.c c:src/modules/libc/libc-wst-ws.c -- the --timeout-ms interrupt from web-stream algorithms that run in native jobs
// INTERRUPT-ASYNC-2: tee branch jobs, ReadableStream.from over a sync iterator, async-iterator return(), enqueue from outside a pull,
// a transform run from a job and a pipe into a sized sink used to drop the interrupt (or call user code while it was pending) after a
// read result's then getter or an algorithm spun past the deadline. A fatal decoder error calls no user code at all.
import { args, Exec } from "dyna:sys";
import { suite } from "../lib/kit.js";

const BIN = args()[0];
const DEADLINE_MS = 200;
const LIMIT_MS = 3000;
const pre = "function spin(){ for(;;){} }\nconst leak = (e) => console.log(\"LEAK\", e);\nconst done = () => console.log(\"LEAK resolved\");\nsetTimeout(() => console.log(\"LEAK timer\"), 100);\nconst tick = () => new Promise((r) => setTimeout(r, 0));\n";

function runCases(t, cases) {
    for (const [name, body] of cases) {
        t.test(name, (a) => {
            const t0 = Date.now();
            const r = Exec(BIN, ["--timeout-ms", String(DEADLINE_MS), "--eval", pre + body], { timeoutMs: 10000 });
            const ms = Date.now() - t0, out = String(r.stdout), err = String(r.stderr);
            a.eq(r.code, 1, `exits with the interrupt exit code (stderr ${JSON.stringify(err.slice(0, 160))})`);
            a.ok(err.includes("interrupted"), `reports interrupted (stderr ${JSON.stringify(err.slice(0, 160))})`);
            a.ok(!out.includes("LEAK"), `no user code ran after the interrupt (stdout ${JSON.stringify(out.slice(0, 160))})`);
            a.ok(ms < LIMIT_MS, `exits within ${LIMIT_MS} ms (took ${ms} ms)`);
        });
    }
}
const t = suite("web_streams_interrupt_jobs");
const thenOn = (cond) => `Object.defineProperty(Object.prototype, "then", { configurable: true, get() { if (${cond}) spin(); } });`;

runCases(t, [
    ["async iterator break, cancel spins", `(async () => { try { for await (const x of new ReadableStream({ start(c) { c.enqueue(1); }, cancel() { spin(); } })) break; } catch (e) { leak(e); } console.log("LEAK after loop"); })();`],
    ["from sync iterator, rejected value, return spins", `ReadableStream.from({ [Symbol.iterator]() { return { next() { return { value: Promise.reject(1), done: false }; }, return() { spin(); } }; } }).getReader().read().then(done, leak);`],
    ["tee, both branches read, chunk then getter spins", `const [a, b] = new ReadableStream({ start(c) { c.enqueue(1); } }).tee(); const ra = a.getReader(), rb = b.getReader(); ${thenOn("this.value === 1")} ra.read().then(done, leak); rb.read().then(done, leak);`],
    ["tee, both branches read, close then getter spins", `const [a, b] = new ReadableStream({ start(c) { c.close(); } }).tee(); const ra = a.getReader(), rb = b.getReader(); ${thenOn("this.done === true")} ra.read().then(done, leak); rb.read().then(done, leak);`],
    ["byte tee, both branches read, chunk then getter spins", `const [a, b] = new ReadableStream({ type: "bytes", start(c) { c.enqueue(new Uint8Array([1])); } }).tee(); const ra = a.getReader(), rb = b.getReader(); ${thenOn("this.value instanceof Uint8Array")} ra.read().then(done, leak); rb.read().then(done, leak);`],
    ["byte tee, both branches read, close then getter spins", `const [a, b] = new ReadableStream({ type: "bytes", start(c) { c.close(); } }).tee(); const ra = a.getReader(), rb = b.getReader(); ${thenOn("this.done === true")} ra.read().then(done, leak); rb.read().then(done, leak);`],
    ["byte tee, BYOB branch, chunk then getter spins", `const [a, b] = new ReadableStream({ type: "bytes", start(c) { c.enqueue(new Uint8Array([1])); } }).tee(); const ra = a.getReader({ mode: "byob" }), rb = b.getReader(); ${thenOn("this.value instanceof Uint8Array")} ra.read(new Uint8Array(4)).then(done, leak); rb.read().then(done, leak);`],
    ["outside enqueue fulfils a read, pull must not run", `let ctl; const r = new ReadableStream({ start(c) { ctl = c; }, pull() { if (globalThis.started) leak("pulled"); } }, { highWaterMark: 1 }).getReader(); r.read().then(done, leak); tick().then(() => { globalThis.started = 1; ${thenOn("this.value === 1")} ctl.enqueue(1); });`],
    ["bytes outside enqueue fulfils a read, pull must not run", `let ctl; const r = new ReadableStream({ type: "bytes", start(c) { ctl = c; }, pull() { if (globalThis.started) leak("pulled"); } }, { highWaterMark: 1 }).getReader(); r.read().then(done, leak); tick().then(() => { globalThis.started = 1; ${thenOn("this.value instanceof Uint8Array")} ctl.enqueue(new Uint8Array([1])); });`],
    ["second transform spins from a job", `const ts = new TransformStream({ transform(c) { if (c === 2) spin(); return tick(); } }, undefined, { highWaterMark: 4 }); const w = ts.writable.getWriter(); w.write(1).catch(leak); w.write(2).then(done, leak);`],
    ["pipe into a sink whose size spins", `new ReadableStream({ start(c) { c.enqueue(1); } }).pipeTo(new WritableStream({}, { size() { spin(); } })).then(done, leak);`],
]);

t.test("TextDecoderStream fatal error rejects without running user code", (a) => {
    const r = Exec(BIN, ["--eval", "Object.defineProperty(TypeError, Symbol.hasInstance, { configurable: true, value() { console.log(\"HOOK\"); return false; } }); const t = new TextDecoderStream(\"utf-8\", { fatal: true }); t.readable.getReader().read().catch((e) => console.log(\"read\", e.name)); t.writable.getWriter().write(new Uint8Array([255])).catch((e) => console.log(\"write\", e.name));"], { timeoutMs: 10000 });
    a.eq(r.code, 0, String(r.stderr));
    a.eq(String(r.stdout).split("\n").sort().join("|"), "|read TypeError|write TypeError");
});

await t.run();
