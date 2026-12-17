// covers: c:src/modules/libc/libc-worker.c
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_worker_native", { chain: true });
import { args, Exec } from "dyna:sys";
import * as file from "dyna:file";
import * as sys from "dyna:sys";

let n = 0, fails = 0;
function ok(c, m) { n++; if (!c) { fails++; print("  FAIL: " + m); } }

const DYN = args()[0];
const T = `${sys.getEnv("TMPDIR") || "/tmp"}/dj_wkr.${Date.now()}.${Math.floor(Math.random() * 1e9)}`;

const WORKER = [
    'import { TCPServer } from "dyna:net"; import { App, HTTPServer } from "dyna:http";',
    'import { Bytes } from "dyna:bytes";',
    "const parent = Worker.parent;",
    "const app = new App({ port: 0 });",
    'app.rpc("/r", { ping: () => "pong" });',
    "app.start();",
    'const srv = new HTTPServer({ port: 0, routes: { "/": "w" } });',
    "srv.start();",
    'const tcp = new TCPServer({ port: 0 });',
    'tcp.start({});',
    "parent.postMessage({ appPort: app.port, srvPort: srv.port,",
    "                     tcpPort: tcp.port, blen: new Bytes('hi').length });",
    "parent.onmessage = null;",
].join("\n");

function write(path, content) {
    file.writeFile(path, content);
}

print("=== 1. dyna:net classes construct+start on a worker runtime ===");
__kitS.section("1. dyna:net classes construct+start on a worker runtime", () => {
    write(`${T}_wkr.js`, WORKER);
    write(`${T}_main.js`, [
        `const w = new Worker("${T}_wkr.js");`,
        "w.onmessage = function (e) { print('PORTS ' + JSON.stringify(e.data)); w.onmessage = null; };",
        "w.onerror = function (err) { print('WORKER-ERR ' + (err.message || err)); };",
    ].join("\n"));
    const sh = [
        DYN + ` ${T}_main.js >${T}_nat_out.txt 2>&1 & pid=$!`,
        "sleep 5",
        "if kill -0 $pid 2>/dev/null; then echo ALIVE; kill $pid 2>/dev/null; wait $pid 2>/dev/null; else echo DEAD; fi",
        `cat ${T}_nat_out.txt`,
    ].join("\n");
    const r = Exec("sh", ["-c", sh], { timeoutMs: 30000 });
    const out = String(r.stdout);
    ok(out.indexOf("ALIVE") < 0, "main exits once the worker releases (" + out.split("\n")[0] + ")");
    const m = out.match(/PORTS (\{.*\})/);
    ok(m, "worker posted its ports");
    if (m) {
        const ports = JSON.parse(m[1]);
        ok(ports.appPort > 0, "App started in worker (port " + ports.appPort + ")");
        ok(ports.srvPort > 0, "HTTPServer started in worker (port " + ports.srvPort + ")");
        ok(ports.tcpPort > 0, "TCPServer constructed in worker (port " + ports.tcpPort + ")");
        ok(ports.blen === 2, "dyna:bytes works in worker");
    }
    ok(out.indexOf("WORKER-ERR") < 0, "no worker error");
});

print("=== 2. control: plain worker still round-trips ===");
__kitS.section("2. control: plain worker still round-trips", () => {
    write(`${T}_plain.js`, [
        "const parent = Worker.parent;",
        "parent.postMessage({ n: 41 + 1 });",
        "parent.onmessage = null;",
    ].join("\n"));
    write(`${T}_plain_main.js`, [
        `const w = new Worker("${T}_plain.js");`,
        "w.onmessage = function (e) { print('GOT ' + e.data.n); w.onmessage = null; };",
        "w.onerror = function (err) { print('WORKER-ERR'); };",
    ].join("\n"));
    const sh = [
        DYN + ` ${T}_plain_main.js > ${T}_plain_out.txt 2>&1 & pid=$!`,
        "sleep 3",
        "if kill -0 $pid 2>/dev/null; then echo ALIVE; kill $pid 2>/dev/null; wait $pid 2>/dev/null; else echo DEAD; fi",
        `cat ${T}_plain_out.txt`,
    ].join("\n");
    const r = Exec("sh", ["-c", sh], { timeoutMs: 30000 });
    const out = String(r.stdout);
    ok(out.indexOf("DEAD") >= 0, "plain worker lets the process exit");
    ok(out.indexOf("GOT 42") >= 0, "plain message round-trips (" + out.trim() + ")");
});
__kitS.end();

if (fails) {
    print("test_worker_native: " + fails + " FAILED of " + n + " assertions");
    throw new Error("test_worker_native failed");
}
print("test_worker_native: " + n + " assertions, 0 failures");
