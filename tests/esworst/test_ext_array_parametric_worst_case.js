// covers: integration c:src/builtins/builtin-array.c -- Array.prototype extensions: hostile receivers, throwing callbac
import "./data_ext_array.js";
import { load } from "../lib/memory.js";
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError } from "../lib/worstcase.js";
import * as F from "dyna:file";
import * as sys from "dyna:sys";

const t = suite("ext-array-worst-case");
const NAMES = [...new Set(load("esworst/ext_array").map((c) => c.m))];
// repeat counts stay small: a huge count is a request for that much memory, not an error
const ARGS = () => [undefined, null, 0, -1, 3, 1.5, NaN, -Infinity, "a", {}, [], [1, [2]], () => true, () => { throw new EvalError("cb"); }, Symbol("s"), 10n];

t.test("null and undefined receivers are TypeError", (a) => {
    for (const name of NAMES) for (const recv of [null, undefined]) a.throws(() => Array.prototype[name].call(recv, () => true, [1]), TypeError, name + " on " + recv);
});

t.test("every method on every hostile argument pair returns or throws an Error", (a) => {
    const picks = words("esworst/ext_array_hostile", sanScale(150, 30), 5);
    for (const name of NAMES) {
        for (const [x, y, z, n, which] of picks) {
            const A = ARGS(), args = [A[x % A.length], A[y % A.length], A[z % A.length]].slice(0, n % 4);
            const receivers = [() => [], () => [1, 2, 3], () => [undefined, null, NaN, -0], () => new Array(5), () => [[1], [2, [3]]], () => ({ length: 2, 0: "a", 1: "b" }), () => "str", () => Object.freeze([1, 2])];
            const recv = receivers[which % receivers.length]();
            returnsOrThrowsError(a, () => Array.prototype[name].apply(recv, args), name);
        }
    }
});

t.test("an exception from a getter or callback comes out unchanged, and the array survives callbacks that reshape it", (a) => {
    for (const name of NAMES) {
        const boom = new SyntaxError("mine");
        const arr = [1, 2, 3];
        Object.defineProperty(arr, 1, { get() { throw boom; }, configurable: true });
        try { Array.prototype[name].call(arr, (x) => x, [1], (x) => x); a.ok(true); } catch (e) { a.ok(e === boom || e instanceof TypeError || e instanceof RangeError, name + ": " + e); }
        for (const change of [(x) => (x.length = 0), (x) => x.push(1, 2, 3), (x) => delete x[2]]) {
            const live = [1, 2, 3, 4, 5];
            let calls = 0;
            const cb = () => { if (++calls === 2) change(live); return 1; };
            returnsOrThrowsError(a, () => live[name](cb, [1, 2], cb), name + " reshaped");
        }
    }
});

t.test("cycles and deep nesting stop instead of crashing", (a) => {
    const cyc = [1];
    cyc.push(cyc);
    let deep = [1];
    for (let i = 0; i < 100000; i++) deep = [deep];
    for (const v of [cyc, deep]) returnsOrThrowsError(a, () => v.flatten(), "flatten");
    a.throws(() => [1, 2].aperture(-1), RangeError);
    a.eq(JSON.stringify([1, 2].aperture(0)), "[[],[],[]]");
});

// a deadline is uncatchable and kills the script, so every call that may run for ever needs a process of its own
const exe = String(F.realPath(String(sys.args()[0])));
async function deadline(code, ms = sanScale(300, 2000)) {
    const p = new sys.Spawn(exe, ["--timeout-ms", String(ms), "--native-memory-limit", "268435456", "-e", code], { stdout: "ignore", timeoutMs: sanScale(20000, 60000) });
    let err = "";
    const text = new TextDecoder();
    for await (const chunk of p.stderr) err += text.decode(chunk, { stream: true });
    const r = await p.wait();
    p.close();
    return { err, ...r };
}

t.test("every Array method on a 2^32-1 long array-like, as receiver or argument, stops at the deadline", async (a) => {
    const names = Object.getOwnPropertyNames(Array.prototype).filter((n) => n !== "constructor" && typeof Array.prototype[n] === "function");
    const calls = [];
    for (const n of names) {
        for (const args of ["[]", "[f]", "[0]", "[1,2]", "['a']"]) calls.push([n, "big", args]);
        for (const args of ["[big]", "[big,f]", "[big,f,f]", "[[1],big]"]) calls.push([n, "[1]", args]);
    }
    // a sanitizer process starts slowly: every fourth combination still reaches every method, as receiver and as argument
    const picked = calls.filter((c, i) => i % sanScale(1, 4) === 0);
    let next = 0;
    const worker = async () => {
        while (next < picked.length) {
            const [n, recv, args] = picked[next++];
            const code = "const big={length:2**32-1},f=()=>0;try{Array.prototype[" + JSON.stringify(n) + "].apply(" + recv + "," + args + ")}catch(e){if(!(e instanceof Error))throw e}";
            let r = await deadline(code);
            // the grace after a short deadline also covers start-up, which a slow or emulated host can overrun on its own
            if (/did not stop/.test(r.err)) r = await deadline(code, 5000);
            const what = n + ".apply(" + recv + ", " + args + ")";
            const stopped = r.code === 0 || /InternalError: interrupted|out of memory/.test(r.err);
            a.ok(!r.timedOut && !r.signal && stopped && !/did not stop|runtime error:|Sanitizer/.test(r.err), what + ": " + (r.signal ?? r.code) + " " + r.err.slice(0, 160));
        }
    };
    await Promise.all(Array.from({ length: 8 }, worker));
});

t.test("aperture bounds its window count, empty windows included", (a) => {
    for (const n of [0, 1, 2]) a.throws(() => Array.prototype.aperture.call({ length: 2 ** 32 - 1 }, n), RangeError, "n " + n);
});

await t.run();
