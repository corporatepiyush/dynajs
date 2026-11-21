// covers: dyna:http.App -- a middleware or its result getter closes the App while the request is being dispatched
import { suite } from "../lib/kit.js";
import { App, HTTPClient } from "dyna:http";
import { closingHook } from "../lib/closing_hook.js";

const t = suite("http-app-middleware-close");

async function once(configure) {
    const app = new App({ port: 0 });
    const c = new HTTPClient();
    configure(app);
    app.start();
    let got;
    try { const r = await c.get("http://127.0.0.1:" + app.port + "/x"); got = String(r.status); }
    catch (e) { got = e.message; }
    c.close();
    app.close();
    return got;
}

t.test("a middleware that closes the App keeps running to its return", async (a) => {
    for (const ret of [undefined, null, 0, {}]) {
        let app;
        const h = closingHook(() => app.close(), ret);
        const got = await once((x) => { app = x; x.use(h.take()); x.get("/x", () => "hi"); });
        a.eq(h.seen.calls, 1);
        a.eq(h.seen.after, 3);
        a.ne(got, "200", "no response from a closed App");
    }
});

t.test("a second middleware is not called after the first closed the App", async (a) => {
    let app, second = 0;
    const h = closingHook(() => app.close(), undefined);
    await once((x) => { app = x; x.use(h.take()); x.use(() => { second++; }); x.get("/x", () => "hi"); });
    a.eq(h.seen.after, 3);
    a.eq(second, 0);
});

t.test("a middleware that registers more middleware while it runs", async (a) => {
    let app, n = 0;
    const got = await once((x) => {
        app = x;
        x.use(() => { if (n++ === 0) for (let i = 0; i < 40; i++) app.use(() => {}); });
        x.get("/x", () => "hi");
    });
    a.eq(got, "200");
});

t.test("a response getter on the middleware result closes the App", async (a) => {
    let app, hits = 0;
    await once((x) => {
        app = x;
        x.use(() => { const o = {}; Object.defineProperty(o, "response", { enumerable: true, get() { hits++; app.close(); return "mw"; } }); return o; });
        x.get("/x", () => "hi");
    });
    a.eq(hits, 1);
});

await t.run();
