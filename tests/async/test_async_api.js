// flags: --test-hooks
// covers: integration clearTimeout setTimeout -- engine async primitives a module relies on: globals present, microtask-before-timer order, clearTimeout, WeakRef reclaim, Promise combinators
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_async_api");
import * as posix from "dyna:posix";
import * as sys from "dyna:sys";

let failures = 0;
function check(cond, msg) { if (!cond) { failures++; print("  FAIL:", msg); } }
function has(obj, name, kind) { check(typeof obj[name] === (kind || "function"), name + " is " + (kind || "function")); }

__kitS.section("Promise", () => {
has(globalThis, "Promise");
has(globalThis, "queueMicrotask");
has(globalThis, "WeakRef");
has(globalThis, "FinalizationRegistry");
has(globalThis, "Symbol");
check(typeof Symbol.dispose === "symbol", "Symbol.dispose");
check(typeof Symbol.asyncDispose === "symbol", "Symbol.asyncDispose");
has(globalThis, "setTimeout"); has(globalThis, "clearTimeout");
has(globalThis, "setInterval"); has(globalThis, "clearInterval");
has(posix, "setReadHandler"); has(posix, "setWriteHandler");
has(globalThis, "gc");
});
__kitS.end();

async function main() {
    let order = [];
    await new Promise((resolve) => {
        setTimeout(() => { order.push("timeout"); resolve(); }, 0);
        queueMicrotask(() => order.push("micro"));
        Promise.resolve().then(() => order.push("then"));
    });
    check(order[0] === "micro" && order[1] === "then" && order[2] === "timeout",
          "microtasks run before the timer macrotask (got " + order.join(",") + ")");

    let fired = false;
    const id = setTimeout(() => { fired = true; }, 0);
    clearTimeout(id);
    await new Promise((r) => setTimeout(r, 0));
    check(!fired, "clearTimeout prevents the callback");

    let caught = null;
    try { await (async () => { throw new Error("boom"); })(); }
    catch (e) { caught = e.message; }
    check(caught === "boom", "async throw -> awaitable rejection");

    let wr = (function () { return new WeakRef({ x: 1 }); })();
    gc(); gc();
    check(wr.deref() === undefined, "WeakRef target reclaimed after gc");

    check((await Promise.all([1, Promise.resolve(2)]))[1] === 2, "Promise.all");
    check((await Promise.race([Promise.resolve("a"), new Promise(() => {})])) === "a", "Promise.race");
    const settled = await Promise.allSettled([Promise.resolve(1), Promise.reject(2)]);
    check(settled[0].status === "fulfilled" && settled[1].status === "rejected", "Promise.allSettled");

    if (failures === 0) print("test_async_api: all tests passed");
    else { print("test_async_api: " + failures + " FAILED"); sys.exit(1); }
}

main().catch((e) => { print("test_async_api: threw", e, e && e.stack); sys.exit(1); });
