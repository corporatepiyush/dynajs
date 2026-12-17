// covers: integration c:src/modules/libc/libc-wsn-duck.c c:src/modules/libc/libc-wsn-lines.c c:src/modules/libc/libc-wsn-core.c c:src/modules/libc/libc-wsn-push.c c:src/modules/libc/libc-wst-misc.c c:src/modules/libc/libc-wst-adapt.c -- the --timeout-ms interrupt stays uncatchable through the native stream sources and the TextDecoderStream / transfer error paths
// The interrupt that --timeout-ms raises is uncatchable. lines()/ndjson() used to take it with JS_GetException and turn
// it into an ordinary rejection or a TypeError, so user code saw it ("LEAK" lines). Each interrupt case runs in its
// own child process. The in-process cases pin the catchable behaviour of the same paths: an encoding getter that throws in
// lines({encoding}) now propagates (it used to be replaced by the "only utf-8" TypeError), a byte count whose
// valueOf throws rejects with that error, and an error whose name getter throws still crosses to a
// worker as a plain Error (pack_value keeps the defaults when the name read fails).
import { args, Exec } from "dyna:sys";
import { lines } from "dyna:file";
const fromBytes = (b) => new Blob([b]).stream();
import { suite } from "../lib/kit.js";

const BIN = args()[0];
const DEADLINE_MS = 200;
const LIMIT_MS = 3000;
const t = suite("stream_interrupt");

const pre = "function spin(){ for(;;){} }\nconst leak = (e) => console.log(\"LEAK\", e);\nsetTimeout(() => console.log(\"LEAK timer\"), 100);\nconst tick = () => new Promise((r) => setTimeout(r, 0));\n";
const ds = (body) => `Promise.all([import("dyna:file"), import("dyna:json")]).then(async ([{ lines }, { ndjson }]) => { const fromBytes = (b) => new Blob([b]).stream(); ${body} });`;
const spinThen = "Object.defineProperty(Object.prototype, \"then\", { configurable: true, get() { spin(); } });";

const CASES = [
    ["lines: source read resolves a count whose valueOf spins", ds(`lines({ read() { return Promise.resolve({ valueOf() { spin(); } }); }, close() {} }).next().then(leak, leak);`)],
    ["lines: ReadableStream pull spins", ds(`(async () => { try { for await (const l of lines(new ReadableStream({ pull() { spin(); } }))); } catch (e) { leak(e); } })();`)],
    ["lines batch: ReadableStream pull spins", ds(`(async () => { try { for await (const l of lines(new ReadableStream({ pull() { spin(); } }), { batch: true })); } catch (e) { leak(e); } })();`)],
    ["ndjson: ReadableStream pull spins", ds(`(async () => { try { for await (const l of ndjson(new ReadableStream({ pull() { spin(); } }))); } catch (e) { leak(e); } })();`)],
    ["lines: encoding getter spins", ds(`try { lines(fromBytes("a\\n"), { get encoding() { spin(); } }); } catch (e) { leak(e); } console.log("LEAK after lines");`)],
    ["lines: resolving a line runs a then getter that spins", ds(`const it = lines(new ReadableStream({ start(c) { c.enqueue("a\\nb"); } })); ${spinThen} it.next().then(leak, leak);`)],
    ["lines: done result runs a then getter that spins", ds(`const it = lines(new ReadableStream({ start(c) { c.close(); } })); ${spinThen} it.next().then(leak, leak);`)],
    ["TextDecoderStream: enqueue runs a then getter that spins", `const ts = new TextDecoderStream(); ts.readable.getReader().read().catch(leak); ${spinThen} ts.writable.getWriter().write(new Uint8Array([65])).catch(leak);`],
];

for (const [name, body] of CASES) {
    t.test(name, (a) => {
        const t0 = Date.now();
        const r = Exec(BIN, ["--timeout-ms", String(DEADLINE_MS), "--eval", pre + body], { timeoutMs: 10000 });
        const ms = Date.now() - t0, out = String(r.stdout), err = String(r.stderr);
        a.ok(r.code !== 0, `exits non-zero (code ${r.code})`);
        a.ok(err.includes("interrupted"), `reports interrupted (stderr ${JSON.stringify(err.slice(0, 160))})`);
        a.ok(!out.includes("LEAK"), `no user code ran after the interrupt (stdout ${JSON.stringify(out.slice(0, 160))})`);
        a.ok(ms < LIMIT_MS, `exits within ${LIMIT_MS} ms (took ${ms} ms)`);
    });
}

t.test("lines: an encoding getter that throws propagates that error", (a) => {
    let got = "none";
    try { lines(fromBytes("a\n"), { get encoding() { throw new RangeError("enc"); } }); } catch (e) { got = `${e.name}:${e.message}`; }
    a.eq(got, "RangeError:enc");
    let bad = "none";
    try { lines(fromBytes("a\n"), { encoding: "latin1" }); } catch (e) { bad = e.name; }
    a.eq(bad, "TypeError", "an unsupported encoding is still a TypeError");
});

t.test("lines: a source byte count whose valueOf throws is propagated", async (a) => {
    const bad = Promise.resolve({ valueOf() { throw new RangeError("vo"); } });
    let got = "resolved";
    await lines({ read() { return bad; }, close() {} }).next().catch((e) => { got = `${e.name}:${e.message}`; });
    a.eq(got, "RangeError:vo");
});

t.test("transfer: an error whose name getter throws crosses as a plain Error", async (a) => {
    const w = new Worker("../core/web_streams_transfer_child.js");
    const reply = new Promise((r) => { w.onmessage = (e) => r(e.data); });
    const err = new RangeError("broken source");
    Object.defineProperty(err, "name", { get() { throw new Error("no name"); } });
    const rs = new ReadableStream({ pull(c) { c.error(err); } });
    w.postMessage({ op: "readErr", rs }, [rs]);
    a.deep(await reply, { op: "readErr", name: "Error", message: "" });
    w.postMessage({ op: "bye" });
    w.onmessage = null;
}, { timeoutMs: 10000 });

await t.run();
