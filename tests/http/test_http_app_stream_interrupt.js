// covers: integration c:src/modules/http/http-app-stream.c c:src/modules/http/http-module.c -- the --timeout-ms interrupt from an App stream reply source
// INTERRUPT-ASYNC-2: the App chunked reply loop (rpc ByteSource / ReadableStream results) freed every exception from read() and close(),
// so an interrupt raised there from an I/O completion was lost and the server kept serving. It must end the process instead.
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
const t = suite("http_app_stream_interrupt");
const serve = (method) => `import("dyna:http").then(({ App }) => { const app = new App({ port: 0 }); let n = 0; app.rpc("/r", { s: ${method} }); app.start();
  fetch("http://127.0.0.1:" + app.port + "/r", { method: "POST", headers: { "content-type": "application/json" }, body: JSON.stringify({ jsonrpc: "2.0", id: 1, method: "s" }) }).then((r) => r.text()).then(done, leak); });`;

runCases(t, [
    ["ByteSource read spins on the first call", serve(`() => ({ read(b) { spin(); } })`)],
    ["ByteSource read spins after chunks went out", serve(`() => ({ read(b) { if (++n > 3) spin(); b[0] = 65; return Promise.resolve(1); } })`)],
    ["ByteSource read settles later, then spins", serve(`() => ({ read(b) { if (++n > 2) spin(); b[0] = 65; return new Promise((r) => setTimeout(() => r(1), 1)); } })`)],
    ["ByteSource close spins at the end", serve(`() => ({ read(b) { if (++n > 2) return Promise.resolve(0); b[0] = 65; return Promise.resolve(1); }, close() { spin(); } })`)],
    ["ReadableStream reply pull spins after chunks", serve(`() => new ReadableStream({ pull(c) { if (++n > 3) spin(); c.enqueue(new Uint8Array([65])); } })`)],
]);

await t.run();
