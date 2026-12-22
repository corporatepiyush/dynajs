// node tests/esworst/gen_es_programs.mjs -- writes vectors/prog_<family>.json: random programs and what V8 did with them.
import { writeFileSync } from "node:fs";
import { rng } from "../lib/gen_corpus.mjs";
import { runProgram } from "./program.js";

// generated programs leave rejections unhandled on purpose
process.on("unhandledRejection", () => {});
const r = rng(0x9a0b);
const pick = (a) => a[r.int(a.length)];
const times = (n, f) => Array.from({ length: n }, (_, i) => f(i));

const G = {};

G.promise = () => {
    const thenable = (i) => `{then(res, rej) { log("then${i}"); ${pick(["res", "rej"])}(${i}); ${pick(["", "res(99);", "rej(98);", "throw new TypeError('late');"])} }}`;
    const value = (i) => pick([`${i}`, `Promise.resolve(${i})`, `Promise.reject(${i})`, thenable(i), `{then: ${i}}`, `new Promise((res) => res(Promise.resolve(${i})))`,
        `(async () => { await null; log("a${i}"); return ${i}; })()`, `(async () => { await null; throw new RangeError(); })()`, `new Promise(() => { throw new EvalError(); })`]);
    const chain = (i) => pick([`.then((v) => (log("t${i}", v), v))`, `.catch((e) => (log("c${i}", e), ${i}))`, `.finally(() => log("f${i}"))`, `.then((v) => ${value(i + 10)}, (e) => (log("r${i}", e), e))`,
        `.then(null, null)`, `.finally(() => ${pick([`${i}`, "Promise.reject(7)", "{then: (r) => r()}"])})`, `.then(() => { throw new URIError(); })`]);
    const list = () => "[" + times(r.int(5), (i) => value(i)).join(", ") + "]";
    const comb = () => pick(["all", "allSettled", "any", "race"]);
    const parts = times(2 + r.int(4), (i) => pick([
        `Promise.resolve(${value(i)})${times(r.int(4), (k) => chain(i * 10 + k)).join("")}.then((v) => log("end${i}", v), (e) => log("err${i}", e));`,
        `Promise.${comb()}(${list()}).then((v) => log("${i}ok", v), (e) => log("${i}no", e));`,
        `(async () => { try { log("in${i}"); log("got${i}", await ${value(i)}); } finally { log("out${i}"); } })().catch((e) => log("x${i}", e));`,
        `for await (const v of ${list()}) log("fa${i}", v);`,
        `log("fromAsync${i}", await Array.fromAsync(${list()}, (v) => (log("map", v), v)).catch((e) => e));`,
        `{ const w = Promise.withResolvers(); w.promise.then((v) => log("w${i}", v), (e) => log("we${i}", e)); w.${pick(["resolve", "reject"])}(${value(i)}); w.resolve(5); }`,
        `log("try${i}", await Promise.try((a, b) => { log("args", a, b); return ${value(i)}; }, 1, 2).catch((e) => e));`,
        `queueMicrotask(() => log("qm${i}"));`,
    ]));
    return parts.join("\n") + "\nlog('sync');";
};

G.iterator = () => {
    const source = () => pick([`[${times(r.int(6), () => r.int(9))}].values()`, `(function* () { try { log("start"); yield 1; yield 2; log("got", yield 3); } finally { log("closed"); } })()`,
        `Iterator.from({ next() { log("next"); return ++this.n > 3 ? { done: true } : { value: this.n, done: false }; }, n: 0, return() { log("return"); return { done: true }; } })`,
        `Iterator.from("a😀b")`, `new Set([1, 2, 3]).values()`]);
    const step = () => { const n = pick(["0", "1", "2", "Infinity", "-1", "NaN", "'2'", "1.9", "undefined"]); return pick([`.map((v, i) => (log("map", v, i), v * 2))`, `.filter((v, i) => (log("filter", v, i), v % 2))`, `.take(${n})`, `.drop(${n})`,
        `.flatMap((v) => ${pick(["[v, v]", "v", "'xy'", "[]", "new Set([v])", "{ next: () => ({ done: true }) }"])})`, `.map(() => { throw new EvalError(); })`]); };
    const sink = () => pick([".toArray()", ".reduce((a, v) => a + v)", ".reduce((a, v) => a + v, 100)", ".some((v) => v > 2)", ".every((v) => v < 2)", ".find((v) => v === 2)", ".forEach((v, i) => log(v, i))", ".next()", ".return()"]);
    return `const it = ${source()}${times(r.int(4), step).join("")};\nlog("made");\ntry { log(it${sink()}); } catch (e) { log(e); }\nlog(it.next());`;
};

G.generator = () => {
    const inner = () => pick(["[1, 2]", "'ab'", "sub()", "noReturn()", "badReturn()"]);
    const body = () => pick([`log("got", yield ${r.int(9)});`, `try { yield ${r.int(9)}; } finally { log("finally"); ${pick(["", "return 'fin';", "yield 'again';", "throw new URIError();"])} }`,
        `try { yield 1; } catch (e) { log("caught", e); ${pick(["", "yield 2;", "throw e;", "return 3;"])} }`, `log("del", yield* ${inner()});`, `return ${r.int(9)};`, `throw new RangeError();`, `log(g.next());`]);
    const ops = times(3 + r.int(7), () => pick(["g.next()", `g.next(${r.int(9)})`, "g.return('R')", "g.throw(new TypeError())", "g.throw('s')"]));
    return `function* sub() { try { const v = yield "s1"; log("sub got", v); yield "s2"; return "sret"; } finally { log("sub done"); } }
const noReturn = () => ({ [Symbol.iterator]() { return this; }, next: (v) => ({ value: "n", done: false }) });
const badReturn = () => ({ [Symbol.iterator]() { return this; }, next: () => ({ value: "b", done: false }), return: () => 1 });
function* gen() { ${times(1 + r.int(4), body).join(" ")} }
const g = gen();
` + ops.map((o) => `try { log(${o}); } catch (e) { log("threw", e); }`).join("\n");
};

G.proxy = () => {
    const attrs = () => `{value: ${r.int(3)}, writable: ${!!r.int(2)}, enumerable: ${!!r.int(2)}, configurable: ${!!r.int(2)}}`;
    const setup = `const t = {}; ${times(r.int(3), (i) => `Object.defineProperty(t, "${pick("abc")}", ${attrs()});`).join(" ").replace(/Object.defineProperty/g, "Reflect.defineProperty")} ${pick(["", "", "Object.preventExtensions(t);", "Object.freeze(t);"])}`;
    const trap = pick([`get: () => ${r.int(3)}`, `get: () => undefined`, `set: () => true`, `has: () => ${!!r.int(2)}`, `deleteProperty: () => true`, `defineProperty: () => true`,
        `getOwnPropertyDescriptor: () => ${pick(["undefined", "1", attrs()])}`, `ownKeys: () => ${pick(["[]", "['a']", "['a', 'a']", "['a', 'b', 'c', 'd']", "[1]", "null", "{length: 1, 0: 'a'}"])}`,
        `getPrototypeOf: () => ${pick(["null", "1", "Object.prototype", "[]"])}`, `setPrototypeOf: () => true`, `isExtensible: () => ${!!r.int(2)}`, `preventExtensions: () => true`, `get: 1`, `has: null`]);
    const op = () => { const k = pick("abcz"); return pick([`p.${k}`, `Reflect.set(p, "${k}", 1)`, `"${k}" in p`, `delete p.${k}`, `Reflect.defineProperty(p, "${k}", ${attrs()})`, `Object.getOwnPropertyDescriptor(p, "${k}")`,
        `Reflect.ownKeys(p)`, `Object.keys(p)`, `Object.getPrototypeOf(p) === Object.prototype`, `Reflect.setPrototypeOf(p, null)`, `Object.isExtensible(p)`, `Reflect.preventExtensions(p)`, `(() => { "use strict"; p.${k} = 2; return 1; })()`]); };
    return setup + `\nconst p = new Proxy(t, {${trap}});\n` + times(3, () => `try { log(${op()}); } catch (e) { log(e); }`).join("\n");
};

G.operator = () => {
    const prim = () => pick(["0", "-0", "1", "-1", "2.5", "NaN", "Infinity", "2**31", "2**32+1", "2**53", "''", "'1'", "' 0x1f '", "'a'", "'10'", "true", "null", "undefined", "0n", "1n", "-7n", "2n**64n", "[]", "[2]", "({})", "new Date(NaN)", "Symbol.for('s')"]);
    const operand = (i) => (r.int(5) === 0 ? `{[Symbol.toPrimitive](h) { log("prim${i}", h); return ${prim()}; }}` : r.int(6) === 0 ? `{valueOf() { log("v${i}"); return ${pick([prim(), "{}"])}; }, toString() { log("s${i}"); return ${pick([prim(), "{}"])}; }}` : prim());
    const bin = ["+", "-", "*", "/", "%", "**", "<<", ">>", ">>>", "&", "|", "^", "==", "!=", "===", "<", "<=", ">", ">="];
    return times(6, (i) => { const op = pick(bin); return `try { let a = ${operand(i)}, b = ${operand(i + 10)}; ${op === "**" || op === "<<" ? "if (typeof b === 'bigint' && (b > 1000n || b < -1000n)) b = 3n;" : ""} log(a ${op} b); } catch (e) { log(e); }`; }).join("\n")
        + `\ntry { let x = ${operand(30)}; x++; log(x); let y = ${operand(31)}; log(-y, typeof y, !y); log(\`\${${operand(32)}}\`); } catch (e) { log(e); }`;
};

G.func = () => {
    const thisArg = () => pick(["null", "undefined", "1", "'s'", "{k: 1}"]);
    const target = pick([`function f(a, b) { "use strict"; log(typeof this, a, b, arguments.length, new.target !== undefined); return ${r.int(9)}; }`,
        `function f(a, b = 2, ...c) { log(typeof this, a, b, c); }`, `const f = (a) => log("arrow", a);`, `class f { constructor(a) { log("ctor", a, new.target === f); } }`, `const f = { m(a) { log(a); } }.m;`]);
    const op = () => pick([`f(1)`, `f.call(${thisArg()}, 1, 2)`, `f.apply(${thisArg()}, ${pick(["[1, 2]", "null", "undefined", "{length: 3, 1: 'x'}", "1", "new Set([1])", "{length: -1}"])})`,
        `f.bind(${thisArg()}, 1).call({z: 1}, 2)`, `new (f.bind(null, 7))(8)`, `[f.length, f.name]`, `(() => { const b = f.bind(null, 1, 2, 3); return [b.length, b.name, b.prototype]; })()`,
        `f[Symbol.hasInstance]({})`, `Reflect.construct(f, [1], class N {})`, `typeof f.toString()`, `Symbol("d").description`, `Symbol.keyFor(Symbol.for("k"))`, `Symbol.keyFor(Symbol("k"))`, `String(Symbol())`]);
    return target + "\n" + times(4, () => `try { log(${op()}); } catch (e) { log(e); }`).join("\n");
};

G.weak = () => {
    const key = () => pick(["o1", "o2", "f", "Symbol.iterator", "Symbol('u')", "Symbol.for('r')", "1", "'s'", "null", "undefined", "1n"]);
    const op = () => pick([`log(wm.set(${key()}, 1) === wm)`, `log(wm.get(${key()}))`, `log(wm.has(${key()}))`, `log(wm.delete(${key()}))`, `ws.add(${key()}); log("added")`, `log(ws.has(${key()}), ws.delete(${key()}))`,
        `log(new WeakRef(${key()}).deref() !== undefined)`, `new FinalizationRegistry(() => {}).register(${key()}, ${key()}, ${key()}); log("registered")`, `log(new FinalizationRegistry(() => {}).unregister(${key()}))`,
        `log(wm.getOrInsert(${key()}, 5))`, `log(wm.getOrInsertComputed(${key()}, (k) => (log("computed"), 6)))`]);
    return `const o1 = {}, o2 = [], f = () => 1, wm = new WeakMap(), ws = new WeakSet();\n` + times(8, () => `try { ${op()}; } catch (e) { log(e); }`).join("\n");
};

G.atomics = () => {
    const kind = pick(["Int8Array", "Uint8Array", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array", "BigInt64Array", "BigUint64Array", "Uint8ClampedArray", "Float64Array"]);
    const big = kind.startsWith("Big");
    const val = () => (big ? pick(["0n", "1n", "-1n", "2n**63n", "5n"]) : pick(["0", "1", "-1", "127", "255", "256", "65537", "2**32+3", "1.7", "NaN", "-0", "'6'", "1n"]));
    const at = () => pick(["0", "1", "3", "4", "-1", "1.5", "'2'", "NaN", "undefined"]);
    const op = () => pick([`Atomics.add(a, ${at()}, ${val()})`, `Atomics.sub(a, ${at()}, ${val()})`, `Atomics.and(a, ${at()}, ${val()})`, `Atomics.or(a, ${at()}, ${val()})`, `Atomics.xor(a, ${at()}, ${val()})`, `Atomics.exchange(a, ${at()}, ${val()})`,
        `Atomics.compareExchange(a, ${at()}, ${val()}, ${val()})`, `Atomics.load(a, ${at()})`, `Atomics.store(a, ${at()}, ${val()})`, `Atomics.notify(a, ${at()}, ${pick(["0", "1", "-5", "undefined"])})`, ...(kind === "Int32Array" || kind === "BigInt64Array" ? [] : [`Atomics.wait(a, ${at()}, ${val()}, 0)`]), `Atomics.isLockFree(${pick(["1", "2", "3", "4", "8", "16"])})`]);
    return `const a = new ${kind}(new ${pick(["ArrayBuffer", "SharedArrayBuffer"])}(4 * ${kind}.BYTES_PER_ELEMENT));\n` + times(8, () => `try { log(${op()}); } catch (e) { log(e); }`).join("\n") + "\nlog(Array.from(a));";
};

const ALPHA = ["a", "Z", "0", " ", "%", "2", "F", "C", "3", "8", "9", "E", "+", "/", "=", "-", "_", "?", "#", "&", ";", "@", "é", "中", "😀", "\ud800", "\udc00", "\0", "\n", "!", "'", "(", "*", "~", "."];
const text = (alpha = ALPHA, max = 14) => JSON.stringify(times(r.int(max), () => pick(alpha)).join(""));
G.uri = () => times(8, () => {
    const enc = r.int(2);
    const f = enc ? pick(["encodeURI", "encodeURIComponent", "escape"]) : pick(["decodeURI", "decodeURIComponent", "unescape"]);
    const alpha = enc ? ALPHA : ["%", "%", "%", "2", "3", "8", "9", "A", "B", "C", "D", "E", "F", "0", "u", "a", "g"];
    return `try { log(${f}(${text(alpha)})); } catch (e) { log(e); }`;
}).join("\n");

G.base64 = () => {
    const B = ["A", "B", "z", "0", "9", "+", "/", "-", "_", "=", "=", " ", "\n", "Q", "g", "!", "é"];
    const opt = () => pick(["", "", ", {alphabet: 'base64url'}", ", {alphabet: 'base64'}", ", {alphabet: 'x'}", ", {lastChunkHandling: 'strict'}", ", {lastChunkHandling: 'stop-before-partial'}", ", {lastChunkHandling: 'loose'}", ", {lastChunkHandling: 1}", ", null"]);
    const bytes = () => `new Uint8Array([${times(r.int(9), () => r.int(256))}])`;
    return times(5, () => pick([`log(Array.from(Uint8Array.fromBase64(${text(B, 12)}${opt()})))`, `{ const u = new Uint8Array(32); try { log(u.setFromBase64(${text(B, 16)}${opt()})); } finally { log(Array.from(u).slice(0, 16)); } }`, `log(Array.from(Uint8Array.fromHex(${text(["0", "1", "a", "F", "g", " ", "9"], 10)})))`, `{ const u = new Uint8Array(${r.int(5)}); try { log(u.setFromHex(${text(["0", "a", "F", "g"], 10)})); } finally { log(Array.from(u)); } }`,
        `log(${bytes()}.toBase64(${pick(["", "{alphabet: 'base64url'}", "{omitPadding: true}", "{omitPadding: true, alphabet: 'base64url'}", "null", "{alphabet: 1}"])}))`, `log(${bytes()}.toHex())`])).map((s) => `try { ${s}; } catch (e) { log(e); }`).join("\n");
};

const COUNT = { promise: 1500, iterator: 1200, generator: 1500, proxy: 2000, operator: 1200, func: 800, weak: 500, atomics: 900, uri: 700, base64: 1200 };
const needed = { promise: [Array.fromAsync, Promise.try], iterator: [Iterator.from], weak: [WeakMap], base64: [Uint8Array.fromBase64, Uint8Array.prototype.toHex] };
for (const [family, list] of Object.entries(needed)) if (list.some((f) => typeof f !== "function")) throw new Error("reference lacks a built-in of " + family);
const lacksUpsert = typeof WeakMap.prototype.getOrInsert !== "function";
for (const [family, count] of Object.entries(COUNT)) {
    const seen = new Set(), out = [];
    for (let tries = 0; out.length < count && tries < count * 5; tries++) {
        const s = G[family]();
        // V8 takes one more tick than the specification when Array.fromAsync meets a rejection, so that shape is left out
        if (seen.has(s) || (lacksUpsert && s.includes("getOrInsert")) || /Array\.fromAsync\(\[[^\n]*(reject|throw)/.test(s)) continue;
        seen.add(s);
        out.push({ s, e: await runProgram(s) });
    }
    writeFileSync(new URL("./vectors/prog_" + family + ".json", import.meta.url), JSON.stringify(out));
    console.log(family, out.length, "throwing", out.filter((c) => /=> throw/.test(c.e)).length);
}
