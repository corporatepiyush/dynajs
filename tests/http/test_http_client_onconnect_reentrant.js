// The client reads `onConnect` with user JS (an accessor); it may close the client or throw.
import { suite } from "../lib/kit.js";
import { HTTPClient } from "dyna:http";

const t = suite("http-client-onconnect-reentrant");
const URL = "http://127.0.0.1:1/";
const failure = async (fn) => { try { await fn(); return "no error"; } catch (e) { return e.message; } };
const withGetter = (get) => { const c = new HTTPClient(); Object.defineProperty(c, "onConnect", { configurable: true, get }); return c; };

t.test("an onConnect getter that closes the client is refused", async (a) => {
    let c;
    c = withGetter(() => { c.close(); return undefined; });
    a.match(await failure(() => c.get(URL)), /closed/);
    a.eq(c.closed, true);
});

t.test("an onConnect getter that closes and returns a function is refused", async (a) => {
    let c;
    c = withGetter(() => { c.close(); return () => true; });
    a.match(await failure(() => c.post(URL, new Uint8Array([1, 2, 3]))), /closed/);
});

t.test("a throwing onConnect getter propagates", async (a) => {
    const c = withGetter(() => { throw new Error("getter boom"); });
    for (let i = 0; i < 3; i++) a.match(await failure(() => c.get(URL)), /getter boom/);
    a.match(await failure(() => c.post(URL, new Uint8Array([1]))), /getter boom/);
    c.close();
});

t.test("a non-function onConnect is ignored", async (a) => {
    const c = withGetter(() => 7);
    const m = await failure(() => c.get(URL));
    a.ok(m !== "no error" && !/getter|closed/.test(m), m);
    c.close();
});

await t.run();
