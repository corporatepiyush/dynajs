// covers: dyna:http.CookieJar.storeResponse dyna:bytes.concat c:src/builtins/builtin-typed-array.c
// test_native_borrow_depth.js -- more than 32 nested native calls that each borrow: close() of a resource and transfer or
// resize of an ArrayBuffer are still refused at every level, and everything is released once the calls return.
import { CookieJar } from "dyna:http";
import { concat } from "dyna:bytes";
import { suite } from "../lib/kit.js";

const t = suite("test_native_borrow_depth");
const URL_A = "http://example.com/";
const DEPTH = 40;
const PICK = [0, 30, 31, 32, 33, DEPTH - 1];
const msg = (f) => { try { f(); } catch (e) { return String(e.message); } return "done"; };

t.test("close() of a jar held " + DEPTH + " calls deep is refused", (a) => {
    const jars = Array.from({ length: DEPTH }, () => new CookieJar());
    const got = [];
    const go = (i) => {
        if (i === DEPTH) {
            for (const k of PICK) got.push([k, msg(() => jars[k].close()), jars[k].closed]);
            return;
        }
        jars[i].storeResponse(URL_A, { get "Set-Cookie"() { go(i + 1); return "k=v; Path=/"; } });
    };
    go(0);
    for (const [k, m, closed] of got)
        a.ok(/while one of its methods is running/.test(m) && !closed, "level " + k + ": " + m);
    for (const j of jars) j.close();
    a.ok(jars.every((j) => j.closed), "every jar closes after the calls returned");
});

t.test("transfer and resize of a buffer held " + DEPTH + " calls deep are refused", (a) => {
    const bufs = Array.from({ length: DEPTH }, () => new ArrayBuffer(8, { maxByteLength: 16 }));
    const got = [];
    const go = (i) => {
        if (i === DEPTH) {
            for (const k of PICK) got.push([k, msg(() => bufs[k].resize(4)), msg(() => bufs[k].transfer())]);
            return;
        }
        let once = false;
        const parts = [new Uint8Array(bufs[i]), null];
        Object.defineProperty(parts, 1, { get() { if (!once) { once = true; go(i + 1); } return new Uint8Array(0); } });
        try { concat(parts); } catch (e) { got.push([i, "concat threw: " + e.message, ""]); }
    };
    go(0);
    for (const [k, r, x] of got) {
        a.ok(/in use by a running native call/.test(r), "resize level " + k + ": " + r);
        a.ok(/in use by a running native call/.test(x), "transfer level " + k + ": " + x);
    }
    for (const b of bufs) b.transfer();
    a.ok(bufs.every((b) => b.detached), "every buffer transfers after the calls returned");
});

await t.run();
