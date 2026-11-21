// covers: contract dyna:net c:src/dyna-nat.c c:src/modules/net-tcp/net-tcp-connect.c -- a host holding NUL is never cut at the NUL
// "127.0.0.1\0.allowed.example" passes a suffix allow-list in JS; every connect, bind, send and upstream host must reject it with a TypeError instead of using the prefix.
// Mutants killed: the NUL check removed from the shared helper (every case red).
import { suite } from "../lib/kit.js";
import * as net from "dyna:net";
import * as http from "dyna:http";
import * as dns from "dyna:dns";
import { TCPProxy } from "dyna:proxy";

const t = suite("net-nul-host");
const BAD = "127.0.0.1\u0000.allowed.example.invalid";
const done = (x) => { try { (x.stop ?? x.close ?? x.dispose)?.call(x); } catch {} };
const udp = new net.UDPSocket({ port: 0, host: "127.0.0.1" });
const cases = {
    "TCPServer.connect": () => net.TCPServer.connect({ host: BAD, port: 9 }, {}),
    "connectHappy": () => net.connectHappy(BAD, 9, {}, {}),
    "UDPSocket bind": () => done(new net.UDPSocket({ port: 0, host: BAD })),
    "UDPSocket.send": () => udp.send(new Uint8Array([1]), BAD, 9),
    "DNSServer": () => done(new dns.DNSServer({ port: 0, host: BAD })),
    "HTTPServer": () => done(new http.HTTPServer({ port: 0, host: BAD })),
    "HTTPServerAsync": () => done(new http.HTTPServerAsync({ port: 0, host: BAD })),
    "App": () => done(new http.App({ port: 0, host: BAD })),
    "App.proxy upstream": () => { const app = new http.App({ port: 0 }); try { app.proxy("/p", { host: BAD, port: 9 }); } finally { done(app); } },
    "TCPProxy upstream": () => done(new TCPProxy({ port: 0, upstream: { host: BAD, port: 9 } })),
};

for (const [label, run] of Object.entries(cases)) {
    t.test(label + " rejects a NUL host", async (a) => {
        let err = null, result;
        try { result = run(); if (result && typeof result.then === "function") await result; } catch (e) { err = e; }
        if (!err && result && typeof result.close === "function") done(result);
        a.ok(err instanceof TypeError && /NUL/.test(err.message), label + ": " + (err ? err.name + " " + err.message : "accepted"));
    });
}

await t.run();
udp.close();
