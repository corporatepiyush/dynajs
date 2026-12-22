// Builds the hostile values and the calls of one module in memory; the same module always gives the same cases.
import * as F from "dyna:file";
import * as sys from "dyna:sys";
import { makeRng } from "../lib/parametric.js";
import { build, makeContext } from "./values.js";
import { targets, namespace, resolve } from "./surface.js";

const PER = 60, PLAINS = 400, HOSTILE = 2400;
let rng = makeRng(0x5eed);
const pick = (a) => a[rng.int(a.length)];
const times = (n, f) => Array.from({ length: n }, (_, i) => f(i));

// option names and string literals of the public contract: the words most likely to get past argument checks
// the children run in a scratch directory, so the parent names the repository root for them
const dts = F.readFile((sys.getEnv("DYNA_ROOT") ?? ".") + "/dynajs.d.ts", "utf8");
const KEYS = [...new Set([...dts.matchAll(/^\s+(?:readonly )?([A-Za-z_$][\w$]*)\?:/gm)].map((m) => m[1]))].concat("length", "__proto__", "constructor", "toJSON", "then", "valueOf", "0", "1", "a", "type", "name", "fields", "properties");
const LITERALS = [...new Set([...dts.matchAll(/"([^"\\\n]{1,24})"/g)].map((m) => m[1]))].filter((s) => !/[\/.]{2}|^\/|^dyna:/.test(s));

const NUMS = ["0", "-0", "1", "-1", "2", "7", "8", "31", "32", "64", "255", "256", "1024", "4096", "65535", "65536", "2147483647", "2147483648", "4294967295", "4294967296", "9007199254740991", "9007199254740993",
    "1e21", "1.5", "-1.5", "0.1", "1e-320", "1e308", "NaN", "Infinity", "-Infinity"];
const STRS = ["", "a", "ab", "0", "-1", "1.5", " ", "\0", "a\0b", "\ud800", "\udc00\ud800", "😀", "é", "e\u0301", "%", "%zz", "{}", "[]", "[[[[", "{\"a\":", "\"", "'", "\\", "<a>", "$&", "(?=", "(a+)+$",
    "__proto__", "constructor", "a.b.c", "* * * * *", "1.2.3", "2024-02-29T23:59:60Z", "P1Y", "10.0.0.1/8", "::1", "SELECT 1", "=", "&", "\r\n", "\t", "\uFEFF", "\u2028", "-", "--", "+", "0x", "1e999", "null", "true"];
const TYPED = ["Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array", "BigInt64Array", "BigUint64Array", "Float16Array", "Float32Array", "Float64Array"];
const hex = (n) => times(n, () => rng.int(256).toString(16).padStart(2, "0")).join("");

const PLAIN = [
    () => ["num", pick(["0", "1", "2", "3", "8", "16", "100"])], () => pick(["a", "abc", "hello world", "1.2.3", "a,b\n1,2\n", "{\"a\":1}", "2024-01-02", "key"]), () => pick(LITERALS),
    () => ["u8", hex(pick([0, 1, 8, 16, 32, 64, 200]))], () => ["arr", times(rng.int(4), () => ["num", String(rng.int(10))])], () => ["arr", times(rng.int(4), () => pick(["a", "b", "abc"]))],
    () => ["obj", []], () => ["obj", times(1 + rng.int(3), () => [pick(KEYS), pick([["num", "1"], "a", true, false, ["arr", []], pick(LITERALS)])])], () => true, () => ["ta", pick(["Float32Array", "Float64Array", "Int32Array"]), pick([0, 1, 4, 16, 64])],
    () => ["arr", times(1 + rng.int(3), () => ["arr", times(2, () => ["num", String(rng.int(9))])])], () => ["fn", 7, ["num", "1"]], () => ["obj", [["fields", ["arr", [["obj", [["name", "x"], ["number", ["num", "1"]], ["type", "int32"]]]]]]]],
];
function hostile(d = 0) {
    const inner = () => (d > 2 ? pick(PLAIN)() : rng.int(3) ? hostile(d + 1) : pick(PLAIN)());
    const how = () => rng.int(8);
    return pick([
        () => ["undef"], () => null, () => rng.bool(), () => ["num", pick(NUMS)], () => ["num", String((rng.u32() - 2 ** 31) * pick([1, 1e-6, 1e9]))], () => ["big", pick(["0", "-1", "1", "9223372036854775807", "-9223372036854775809", "18446744073709551616", "1" + "0".repeat(400)])],
        () => pick(STRS), () => pick(STRS) + pick(STRS) + pick(STRS), () => times(rng.int(30), () => String.fromCharCode(rng.int(pick([128, 256, 0x10000])))).join(""), () => ["rep", pick(STRS) || "a", pick([100, 4096, 70000])],
        () => ["sym", "s"], () => ["arr", times(rng.int(6), inner)], () => ["obj", times(rng.int(6), () => [pick(KEYS), inner()])], () => ["nullproto", times(rng.int(3), () => [pick(KEYS), inner()])], () => ["frozen", ["arr", times(rng.int(3), inner)]],
        () => ["cycle", pick([["arr", [inner()]], ["obj", [["a", inner()]]]])], () => ["deep", pick([100, 5000, 100000]), inner()], () => ["like", pick(["0", "1", "3", "-1", "4294967295", "9007199254740991", "1e6"]), inner()],
        () => ["getter", pick(KEYS), how()], () => ["coerce", how(), inner()], () => ["toprim", how(), inner()], () => ["proxy", pick(["get", "has", "ownKeys", "getPrototypeOf", "getOwnPropertyDescriptor", "set", "defineProperty", "apply", "construct"]), pick([["obj", [["a", 1]]], ["arr", [1]], ["fn", 7, 1]])],
        () => ["spy", how(), pick([["obj", times(rng.int(4), () => [pick(KEYS), inner()])], ["arr", times(rng.int(4), inner)]])], () => ["revoked", pick([["obj", []], ["arr", []], ["fn", 7, 1]])], () => ["fn", how(), inner()], () => ["iter", times(rng.int(4), inner), how()], () => ["thenable", how(), inner()],
        () => ["u8", hex(rng.int(48))], () => ["ta", pick(TYPED), pick([0, 1, 3, 17, 1025])], () => ["tashared", pick(TYPED)], () => ["view", pick([...TYPED, "DataView"]), rng.bool()], () => ["buffer"], () => ["detached", pick(TYPED)],
        () => ["map", times(rng.int(3), () => [inner(), inner()])], () => ["set", times(rng.int(4), inner)], () => ["date", pick(["0", "NaN", "8.64e15", "-8.64e15"])], () => ["re", pick(["a", "(a+)+b", ".", "\\b", "(?<n>x)"]), pick(["", "g", "y", "u", "d"])],
    ])();
}

// constructor arguments tried in turn until one gives an instance to call methods on
const MAKE = [[], ["a"], [["num", "1"]], [["arr", ["a"]]], ["sha256"], [["obj", [["algo", "gzip"]]]], ["* * * * *"], ["1.2.3"], ["$.a"], [["u8", "000102030405060708090a0b0c0d0e0f"]], [["obj", []]], [["num", "8"]],
    [["num", "1"], "USD"], [["arr", [["obj", [["a", ["num", "1"]]]]]]], [["obj", [["a", ["arr", [["num", "1"], ["num", "2"]]]]]]], [["arr", [["arr", [["num", "1"], ["num", "2"]]]]]], ["2024-01-02"], [["ta", "Float64Array", 4]],
    [["ta", "Float32Array", 16], ["num", "4"]], [["num", "4"]], [["num", "4"], ["num", "4"]], [["obj", [["dim", ["num", "4"]]]]], ["en"], ["http://a.test/b?c=1"], [["num", "2024"], ["num", "1"], ["num", "2"]], ["10.0.0.1"], ["a", "b"], [["fn", 7, ["num", "1"]]]];


let pool = null;
function valuePool() {
    if (pool) return pool;
    rng = makeRng(0x5eed);
    pool = times(PLAINS, () => pick(PLAIN)()).concat(times(HOSTILE, () => hostile()));
    // a recipe that cannot be built is a generator fault, not an engine finding
    for (const [i, v] of pool.entries()) { try { build(v, makeContext()); } catch (e) { pool[i] = null; } }
    return pool;
}

function seedOf(s) {
    let h = 0x811c9dc5;
    for (let i = 0; i < s.length; i++) h = Math.imul(h ^ s.charCodeAt(i), 0x01000193) >>> 0;
    return h;
}

/** { values, targets, cases } for one module; a case is [target, construct, receiver, ...arguments] as indexes. */
export async function plan(module) {
    const values = valuePool(), list = await targets(module), ns = await namespace(module), made = new Map();
    for (const t of list) {
        if (t.kind === "call") continue;
        const owner = t.path.slice(0, -2), key = owner.join(".");
        if (!made.has(key)) {
            let found = null;
            const C = resolve(ns, owner);
            if (typeof C === "function") for (const recipe of MAKE) { try { new C(...recipe.map((d) => build(d, makeContext()))); found = recipe; break; } catch (e) {} }
            made.set(key, found);
        }
        if (made.get(key)) t.make = made.get(key);
    }
    rng = makeRng(seedOf(module));
    const cases = [];
    for (let k = 0; k < PER; k++) {
        for (const [i, t] of list.entries()) {
            const plain = () => rng.int(PLAINS), wild = () => PLAINS + rng.int(HOSTILE);
            // early rounds are mostly plausible arguments, so later checks are reached; later rounds mostly hostile
            const bias = k < PER / 3 ? 8 : k < (2 * PER) / 3 ? 5 : 2;
            const args = times(rng.int(5), () => (rng.int(10) < bias ? plain() : wild()));
            const self = t.kind !== "call" && (rng.int(10) === 0 || !t.make) ? (rng.bool() ? plain() : wild()) : t.kind === "call" && rng.int(20) === 0 ? wild() : -1;
            cases.push([i, t.kind === "call" && rng.int(8) === 0 ? 1 : 0, self, ...args]);
        }
    }
    return { values, targets: list, cases };
}
