// covers: contract dyna:http c:src/modules/http/http-proxy.c -- App.proxy with the upstream host omitted
// The documented default host was allocated by one allocator call and released as a JS string: abort in release, heap overflow under ASan.
// Mutants killed: the default host built with js_strdup again (abort).
import { suite } from "../lib/kit.js";
import * as http from "dyna:http";
import { TCPServer } from "dyna:net";

const t = suite("http-proxy-default-host");

t.test("proxy() without host keeps the process and the app usable", (a) => {
    for (let i = 0; i < 200; i++) {
        const app = new http.App({ port: 0 });
        a.eq(app.proxy("/p", { port: 9 }), app);
        a.eq(app.proxy("/q", { host: undefined, port: 10 }), app);
        app.close?.();
    }
});

t.test("proxy() with a bad port after the default host throws RangeError", (a) => {
    const app = new http.App({ port: 0 });
    for (let i = 0; i < 200; i++) {
        let err = null;
        try { app.proxy("/p", { port: 0 }); } catch (e) { err = e; }
        a.eq(err?.constructor?.name, "RangeError");
    }
    app.close?.();
});

t.test("the default upstream host is 127.0.0.1", async (a) => {
    const text = (b) => String.fromCharCode(...b);
    const bytes = (s) => Uint8Array.from(s, (c) => c.charCodeAt(0));
    const back = new TCPServer({ port: 0 });
    back.start({ data: (c) => c.write(bytes("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok")) });
    const app = new http.App({ port: 0 });
    app.proxy("/api", { port: back.port });
    app.start();
    let reply = "", conn = null;
    await new Promise((done) => {
        conn = TCPServer.connect({ host: "127.0.0.1", port: app.port }, {
            connect: (c, e) => { if (!e) c.write(bytes("GET /api/x HTTP/1.1\r\nHost: x\r\n\r\n")); },
            data: (c, b) => { reply += text(b); if (reply.includes("\r\n\r\n") && (!reply.startsWith("HTTP/1.1 200") || reply.endsWith("ok"))) done(); },
            close: () => done(),
        });
    });
    try { conn.close(); } catch {}
    app.close();
    back.close();
    a.ok(reply.startsWith("HTTP/1.1 200") && reply.endsWith("ok"), JSON.stringify(reply.slice(0, 80)));
});

await t.run();
