// node tests/esworst/gen_es_vectors.mjs -- writes vectors/<family>.json: hostile built-in calls and what V8 observed for each.
import { writeFileSync } from "node:fs";
import { rng } from "../lib/gen_corpus.mjs";
import { run } from "./model.js";

const r = rng(0xe5262);
const pick = (a) => a[r.int(a.length)];
const n = (x) => ["num", String(x)];
const U = ["undef"];
const NUMS = [0, -0, 1, -1, 2, 3, 5, 7, 10, 2.5, -2.5, 100, 2 ** 31, -(2 ** 31), 2 ** 32, 2 ** 32 - 1, 2 ** 53, -(2 ** 53), 1e21, 1e-7, 5e-324, 1.7976931348623157e308, "Infinity", "-Infinity", "NaN"];
const num = () => n(pick(NUMS));
const smallIndex = () => pick([n(0), n(1), n(-1), n(2), n(-3), n(5), n(100), n(-100), n(2.9), n("NaN"), n("Infinity"), n("-Infinity"), n(2 ** 32 + 1), U, null, "1", ["coerce", "i", n(1)], ["primitive", "j", n(2)]]);
const index = () => (r.int(14) === 0 ? pick([["throws", "idx"], ["sym", "s"], ["big", "1"]]) : smallIndex());
const STRS = ["", "a", "abc", "aAbB", "  x  ", "\t\n\u00a0\ufeff\u2028y\u180e", "é", "e\u0301", "ǅ", "ß", "İ", "ﬁ", "Σ ΟΔΟΣ", "😀", "\ud800", "a\udc00b", "\ud83d", "0", "-1", "1e3", "0x10", " 12 ", "null", "$&$1$$$<n>", "a".repeat(40), "abababab", ",a,,b,"];
const str = () => pick(STRS);
const prim = () => pick([U, null, true, false, num(), str(), ["sym", "d"], ["big", "-5"]]);
const elem = () => pick([n(1), n(2), n(3), n(-0), n("NaN"), "a", "b", "", U, null, true, ["big", "1"], ["arr", [n(1), n(2)]], ["obj", [["v", n(1)]]]]);
const elems = (max = 6) => Array.from({ length: r.int(max + 1) }, elem);
const cb = (kind, mutations) => ["fn", kind ?? pick(["yes", "no", "odd", "same", "index", "throwing", "str", "nan"]), r.int(5), pick(mutations)];
const ARR_MUT = [["length", 0], ["length", 2], ["length", 9], ["push", 9], ["delete", 1], ["delete", 3], ["set", 4], ["freeze", 0]];

function array() {
    const x = ["arr", elems()];
    switch (r.int(11)) {
        case 0: return ["holes", r.int(8), [[r.int(4), elem()], [3 + r.int(4), elem()]]];
        case 1: return ["like", pick([n(0), n(3), n(-1), n(2.7), "2", n("NaN"), U, ["coerce", "len", n(3)], n(2 ** 53), n(2 ** 32), n("Infinity")]), [[0, elem()], [2, elem()], [pick([1, 7, 4294967295]), elem()]]];
        case 2: return ["frozen", x];
        case 3: return ["sealed", x];
        case 4: return ["noext", x];
        case 5: return ["getter", ["arr", [n(1), n(2), n(3)]], r.int(4), elem()];
        case 6: return ["readonly", ["arr", [n(1), n(2), n(3)]], pick([0, 2, "length"])];
        case 7: return ["proxy", x];
        case 8: return ["species", elems(), pick([["ctor", "array"], ["ctor", "object"], ["ctor", "frozen"], ["ctor", "throw"], U, null, n(1)])];
        case 9: return ["proxy", ["like", n(pick([0, 3, 4])), [[0, elem()], [2, elem()]]]];
        default: return x;
    }
}
const ARRAY = {
    at: () => [index()], concat: () => Array.from({ length: r.int(3) }, () => pick([array(), elem(), ["recv"]])), copyWithin: () => [index(), index(), index()].slice(0, r.int(4)),
    entries: () => [], keys: () => [], values: () => [], fill: () => [elem(), index(), index()].slice(0, r.int(4)),
    filter: () => [cb(null, ARR_MUT)], find: () => [cb(null, ARR_MUT)], findIndex: () => [cb(null, ARR_MUT)], findLast: () => [cb(null, ARR_MUT)], findLastIndex: () => [cb(null, ARR_MUT)],
    flat: () => (r.int(3) ? [index()] : []), flatMap: () => [cb(pick(["pair", "nest", "same", "throwing"]), ARR_MUT)], forEach: () => [cb(null, ARR_MUT)], map: () => [cb(null, ARR_MUT)],
    every: () => [cb(null, ARR_MUT)], some: () => [cb(null, ARR_MUT)], includes: () => [elem(), index()].slice(0, 1 + r.int(2)), indexOf: () => [elem(), index()].slice(0, 1 + r.int(2)),
    lastIndexOf: () => [elem(), index()].slice(0, 1 + r.int(2)), join: () => (r.int(3) ? [pick([U, "", "-", ["coerce", "sep", "+"], ["throws", "sep"]])] : []),
    pop: () => [], shift: () => [], push: () => elems(3), unshift: () => elems(3), reverse: () => [], reduce: () => [cb("sum", ARR_MUT), ...(r.int(2) ? [elem()] : [])],
    reduceRight: () => [cb("sum", ARR_MUT), ...(r.int(2) ? [elem()] : [])], slice: () => [index(), index()].slice(0, r.int(3)), splice: () => [index(), index(), ...elems(3)].slice(0, r.int(6)),
    toReversed: () => [], toSpliced: () => [index(), index(), ...elems(3)].slice(0, r.int(6)), with: () => [index(), elem()], toString: () => [],
};
const SORTS = { sort: () => (r.int(2) ? [["fn", pick(["compare", "throwing"]), 0, ["length", 0]]] : []), toSorted: () => (r.int(2) ? [["fn", "compare", 0, ["length", 0]]] : []) };

const STRING = {
    at: () => [index()], charAt: () => [index()], charCodeAt: () => [index()], codePointAt: () => [index()], concat: () => [prim(), prim()].slice(0, r.int(3)),
    endsWith: () => [str(), index()].slice(0, 1 + r.int(2)), startsWith: () => [str(), index()].slice(0, 1 + r.int(2)), includes: () => [str(), index()].slice(0, 1 + r.int(2)),
    indexOf: () => [str(), index()].slice(0, 1 + r.int(2)), lastIndexOf: () => [str(), index()].slice(0, 1 + r.int(2)),
    normalize: () => (r.int(5) ? [pick(["NFC", "NFD", "NFKC", "NFKD", U])] : [pick(["nfc", "", null])]), padStart: () => [pick([n(0), n(5), n(12), U, n("NaN"), n(-1)]), pick([U, "", "ab", "😀", ["coerce", "fill", "xy"]])],
    padEnd: () => [pick([n(0), n(5), n(12), U]), pick([U, "", "ab", "\ud800"])], repeat: () => [pick([n(0), n(1), n(3), n(-1), n("Infinity"), n("NaN"), n(2.5), U])],
    replace: () => [pattern(), replacement()], replaceAll: () => [pattern(), replacement()], match: () => [pattern()], matchAll: () => [pattern()], search: () => [pattern()],
    slice: () => [index(), index()].slice(0, r.int(3)), substring: () => [index(), index()].slice(0, r.int(3)), substr: () => [index(), index()].slice(0, r.int(3)),
    split: () => [pick([str(), U, regex()]), pick([U, n(0), n(2), n(-1), ["coerce", "lim", n(2)]])].slice(0, r.int(3)),
    toLowerCase: () => [], toUpperCase: () => [], trim: () => [], trimStart: () => [], trimEnd: () => [], isWellFormed: () => [], toWellFormed: () => [], "@@iterator": () => [],
};
function regex() {
    const src = pick(["a", "a+", "(a)(b)?", "(?<n>[a-z])", "^", "$", "\\b", ".", "\\p{L}+", "[^]", "(?=a)", "(?<=a)b", "(a|)*", "\\u{1F600}", "[\\s]+", "(.)\\1", "", "(?<a>.)|(?<b>x)"]);
    const needsU = src.includes("\\p") || src.includes("\\u{");
    return ["re", src, needsU ? pick(["u", "gu", "yu"]) : pick(["", "g", "y", "gy", "u", "gu", "i", "gi", "s", "m", "d", "gd", "v", "gv"]), pick([n(0), n(1), n(2), n(100), n(-1), ["coerce", "last", n(1)]])];
}
const pattern = () => (r.int(2) ? regex() : pick([str(), "a", "", U, ["coerce", "pat", "a"]]));
const replacement = () => pick(["", "X", "$$", "$&", "$`", "$'", "$1", "$2", "$10", "$<n>", "$<", "$0", "[$&|$1]", ["fn", "str", 0, ["length", 0]], ["coerce", "rep", "Y"]]);

const TA = ["Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array", "Float16Array", "Float32Array", "Float64Array", "BigInt64Array", "BigUint64Array"];
const taElem = (kind) => (kind.startsWith("Big") ? ["big", String(pick([0, 1, -1, 255, 1n << 63n, -(1n << 63n), (1n << 64n) - 1n]))] : n(pick([0, 1, -1, 127, 128, 255, 256, 2.5, 1.5, -0, "NaN", "Infinity", 65504, 65520, 1e40, 2 ** 32 + 3])));
const TA_MUT = [["resize", 0], ["resize", 2], ["resize", 20], ["transfer", 0]];
function typed(kind) { return ["ta", kind, Array.from({ length: r.int(9) }, () => taElem(kind)), pick(["tracking", "fixed"])]; }
const TYPED = {
    at: () => [index()], copyWithin: () => [index(), index(), index()].slice(0, r.int(4)), fill: (k) => [r.int(6) ? taElem(k) : pick([prim(), ["throws", "v"]]), index(), index()].slice(0, 1 + r.int(3)),
    includes: (k) => [taElem(k), index()].slice(0, r.int(3)), indexOf: (k) => [taElem(k), index()].slice(0, 1 + r.int(2)), lastIndexOf: (k) => [taElem(k), index()].slice(0, 1 + r.int(2)),
    join: () => [pick([U, "|", ["coerce", "sep", "+"]])].slice(0, r.int(2)), reverse: () => [], toReversed: () => [], sort: () => [], toSorted: () => [], toString: () => [],
    slice: () => [index(), index()].slice(0, r.int(3)), subarray: () => [index(), index()].slice(0, r.int(3)), with: (k) => [index(), taElem(k)],
    set: (k) => [pick([["arr", [taElem(k), taElem(k)]], ["like", n(2), [[0, taElem(k)]]], typed(k), ["recv"], typed(pick(TA)), "12", n(5)]), index()].slice(0, 1 + r.int(2)),
    filter: () => [cb(null, TA_MUT)], find: () => [cb(null, TA_MUT)], findIndex: () => [cb(null, TA_MUT)], findLast: () => [cb(null, TA_MUT)], findLastIndex: () => [cb(null, TA_MUT)],
    every: () => [cb(null, TA_MUT)], some: () => [cb(null, TA_MUT)], forEach: () => [cb(null, TA_MUT)], map: () => [cb(pick(["same", "index", "yes", "throwing"]), TA_MUT)],
    reduce: () => [cb("sum", TA_MUT), ...(r.int(2) ? [prim()] : [])], reduceRight: () => [cb("sum", TA_MUT), ...(r.int(2) ? [prim()] : [])], entries: () => [], keys: () => [], values: () => [],
};

const bufferSpec = () => pick([["buffer", r.int(9), null], ["buffer", r.int(9), 8 + r.int(8)], ["detached", 4]]);
const bufIndex = () => { const x = index(); return x?.[1] === String(2 ** 32 + 1) ? n(64) : x; };
const BUFFER = { slice: () => [index(), index()].slice(0, r.int(3)), resize: () => [bufIndex()], transfer: () => [bufIndex()].slice(0, r.int(2)), transferToFixedLength: () => [bufIndex()].slice(0, r.int(2)) };
const VIEWS = ["Int8", "Uint8", "Int16", "Uint16", "Int32", "Uint32", "Float16", "Float32", "Float64", "BigInt64", "BigUint64"];

const NUMBER = { toFixed: () => [pick([U, n(0), n(1), n(2), n(20), n(100), n(101), n(-1), n("NaN"), n(2.7)])], toExponential: () => [pick([U, n(0), n(2), n(20), n(100), n(101), n(-1), n("Infinity")])],
    toPrecision: () => [pick([U, n(1), n(2), n(7), n(21), n(100), n(101), n(0)])], toString: () => [pick([U, n(10)])] };
const BIGINT = { toString: () => [pick([U, n(2), n(8), n(10), n(16), n(36), n(1), n(37), ["coerce", "radix", n(7)]])] };
const big = () => ["big", String(pick([0n, 1n, -1n, 2n ** 31n, 2n ** 63n, -(2n ** 63n), 2n ** 64n, 123456789012345678901234567890n, -(10n ** 40n) - 7n, BigInt(r())]))];

const MUT_MAP = [["add", 99], ["remove", 1], ["remove", 2], ["clear", 0]];
const members = () => [...new Set(Array.from({ length: r.int(6) }, () => r.int(6)))];
const setlike = () => pick([["setlike", n(pick([0, 2, 10, "NaN", -1, "Infinity"])), members()], ["set", members()], ["map", members().map((k) => [k, k])], ["arr", [n(1)]], n(1)]);
const SET = { add: () => [elem()], delete: () => [r.int(6)], has: () => [r.int(6)], clear: () => [], entries: () => [], values: () => [], forEach: () => [["fn", pick(["yes", "throwing"]), r.int(4), pick(MUT_MAP)]],
    union: () => [setlike()], intersection: () => [setlike()], difference: () => [setlike()], symmetricDifference: () => [setlike()], isSubsetOf: () => [setlike()], isSupersetOf: () => [setlike()], isDisjointFrom: () => [setlike()] };
const MAP = { get: () => [r.int(6)], set: () => [r.int(6), elem()], has: () => [r.int(6)], delete: () => [r.int(6)], clear: () => [], entries: () => [], keys: () => [], forEach: () => [["fn", pick(["yes", "throwing"]), r.int(4), pick(MUT_MAP)]] };

const object = () => {
    const base = ["obj", [["b", n(1)], ["a", elem()], ["2", elem()], ["1", elem()], ["-1", n(0)], ["4294967295", n(1)]].slice(0, r.int(7))];
    return pick([base, ["frozen", base], ["sealed", base], ["noext", base], ["getter", base, "g", elem()], ["readonly", base, "b"], ["proxy", base], ["arr", elems()], str(), n(1), null, U, ["revoked", base]]);
};
const propKey = () => pick(["a", "b", "1", "g", "length", "zz", "__proto__", n(2), ["sym", "k"], ["coerce", "key", "a"]]);
const descriptor = () => ["obj", [["value", elem()], ["writable", pick([true, false])], ["enumerable", pick([true, false])], ["configurable", pick([true, false])], ["get", pick([U, ["fn", "yes", 0, ["length", 0]], n(1)])]].filter(() => r.int(2))];
const OBJECT = {
    assign: () => [object(), object()], create: () => [pick([null, n(1), ["obj", []]]), ...(r.int(2) ? [["obj", [["x", descriptor()]]]] : [])], defineProperty: () => [object(), propKey(), descriptor()],
    defineProperties: () => [object(), ["obj", [["a", descriptor()], ["zz", descriptor()]]]], entries: () => [object()], values: () => [object()], keys: () => [object()], freeze: () => [object()], seal: () => [object()],
    preventExtensions: () => [object()], isFrozen: () => [object()], isSealed: () => [object()], getOwnPropertyNames: () => [object()], getOwnPropertyDescriptor: () => [object(), propKey()],
    getOwnPropertyDescriptors: () => [object()], getPrototypeOf: () => [object()], setPrototypeOf: () => [object(), pick([null, n(1), ["obj", []], ["proxy", ["obj", []]]])], fromEntries: () => [pick([["arr", [["arr", [propKey(), elem()]], pick([["arr", [propKey()]], n(1), ["arr", ["q", n(2)]]])]], ["iter", [["arr", ["a", n(1)]]], r.int(3)], null, U])],
    is: () => [elem(), elem()], hasOwn: () => [object(), propKey()], groupBy: () => [pick([["arr", elems()], str(), ["iter", elems(4), r.int(5)], null]), ["fn", pick(["key", "str", "throwing"]), 0, ["length", 0]]],
};
const REFLECT = {
    apply: () => [["fn", "index", 0, ["length", 0]], elem(), array()], construct: () => [pick([["ctor", "array"], ["ctor", "object"], ["fn", "yes", 0, ["length", 0]], n(1)]), array()],
    defineProperty: () => [object(), propKey(), descriptor()], deleteProperty: () => [object(), propKey()], get: () => [object(), propKey(), ...(r.int(2) ? [["obj", []]] : [])], set: () => [object(), propKey(), elem(), ...(r.int(2) ? [object()] : [])],
    getOwnPropertyDescriptor: () => [object(), propKey()], getPrototypeOf: () => [object()], has: () => [object(), propKey()], isExtensible: () => [object()], ownKeys: () => [object()],
    preventExtensions: () => [object()], setPrototypeOf: () => [object(), pick([null, n(1), ["obj", []]])],
};
const jsonValue = (d) => pick(d > 2 ? [elem()] : [elem(), ["arr", [jsonValue(d + 1), jsonValue(d + 1)]], ["obj", [["b", jsonValue(d + 1)], ["2", jsonValue(d + 1)], ["a", jsonValue(d + 1)]]], ["proxy", ["arr", [n(1)]]],
    ["getter", ["obj", [["z", n(1)]]], "g", elem()], ["obj", [["toJSON", ["fn", pick(["yes", "str", "throwing"]), 0, ["length", 0]]]]], ["date", pick([n(0), n("NaN"), n(8.64e15)])], str(), ["coerce", "j", n(1)], ["map", []], ["ta", "Uint8Array", [n(1)], "fixed"]]);
const JSONTEXT = ["1", "-0", "1e400", "\"a\"", "\"\\ud800\"", "[1,[2,[3]]]", "{\"a\":1,\"a\":2}", "{\"__proto__\":1}", "{\"b\":{\"c\":[null,true]}}", " \t\n\r[ ] ", "[1,]", "{,}", "01", "1.", ".1", "+1", "\"\\x\"", "\"\t\"", "NaN", "undefined", "'a'", "{a:1}", "[1]x", "", "\u00a01", "\"\\u00"];
const JSONS = {
    stringify: () => [jsonValue(0), ...pick([[], [U, pick([n(0), n(2), n(20), "\t", "abcdefghijklmnop", U, ["coerce", "gap", n(1)]])], [["arr", ["a", n(2), "b", "a"]]], [["fn", pick(["yes", "str", "throwing", "index"]), 0, ["length", 0]]]])],
    parse: () => [pick([pick(JSONTEXT), ["coerce", "text", pick(JSONTEXT)]]), ...(r.int(2) ? [["fn", pick(["sum", "yes", "throwing", "index"]), 0, ["length", 0]]] : [])],
};
const DATE_ARG = () => pick([n(0), n(1), n(-1), n(11), n(12), n(59), n(60), n(1000), n(8.64e15), n("NaN"), n("Infinity"), n(2.9), U, ["coerce", "d", n(3)]]);
const DATE = Object.fromEntries(["getTime", "getTimezoneOffset", "getUTCFullYear", "getUTCMonth", "getUTCDate", "getUTCDay", "getUTCHours", "toISOString", "toJSON", "toUTCString", "valueOf"].map((m) => [m, () => []])
    .concat(["setUTCFullYear", "setUTCMonth", "setUTCDate", "setUTCHours", "setUTCMinutes", "setUTCSeconds", "setUTCMilliseconds", "setTime"].map((m) => [m, () => Array.from({ length: 1 + r.int(3) }, DATE_ARG)])));
const date = () => ["date", pick([n(0), n(-1), n(8.64e15), n(-8.64e15), n("NaN"), n(951782400000), n(-62198755200000), n(253402300800000), n(r() * 1000)])];
const DATE_TEXT = ["2024-02-29", "2023-02-29", "2024-01-01T00:00:00Z", "2024-01-01T00:00:00.123+05:30", "+275760-09-13T00:00:00Z", "+275760-09-13T00:00:00.001Z", "-000000-01-01T00:00:00Z", "2024-13-01", "2024-01-01T24:00:00Z", "2024", "2024-06", ""];

const families = {};
function add(family, m, count, build) {
    const [owner, name] = m;
    const base = owner.split(".").reduce((o, k) => (k === "TypedArray" ? Object.getPrototypeOf(Uint8Array) : o?.[k]), globalThis);
    const f = name.startsWith("@@") ? base?.[Symbol[name.slice(2)]] : base?.[name];
    if (typeof f !== "function") { console.log("reference lacks", m.join("."), "- skipped"); return; }
    const list = (families[family] ??= []);
    const seen = new Set();
    for (let tries = 0; seen.size < count && tries < count * 4; tries++) {
        const c = { m, ...build() };
        const k = JSON.stringify(c);
        if (seen.has(k)) continue;
        seen.add(k);
        c.e = run(c);
        list.push(c);
    }
}
for (const [name, args] of Object.entries(ARRAY)) add("array", ["Array.prototype", name], 260, () => { const c = { r: array(), a: args() }; // joining 2^53 elements is an implementation limit, whose error type is not specified
    while (name === "join" && c.r[0] === "like" && !(Number(c.r[1]?.[1]) < 1e6)) c.r = array(); return c; });
for (const [name, args] of Object.entries(SORTS)) add("array", ["Array.prototype", name], 120, () => ({ r: ["arr", elems(5)], a: args() }));
add("array", ["Array", "from"], 250, () => ({ a: [pick([array(), ["iter", elems(4), r.int(6)], str(), n(1), null]), ...(r.int(2) ? [["fn", pick(["same", "index", "throwing"]), 0, ["length", 0]]] : [])] }));
add("array", ["Array", "of"], 60, () => ({ a: elems(4) }));
add("array", ["Array", "isArray"], 40, () => ({ a: [pick([array(), ["revoked", ["arr", []]], ["proxy", ["arr", []]], prim()])] }));
for (const [name, args] of Object.entries(STRING)) add("string", ["String.prototype", name], 220, () => ({ r: r.int(9) ? str() : pick([null, U, n(12.5), ["coerce", "this", "abab"], ["sym", "t"]]), a: args() }));
add("string", ["String", "fromCharCode"], 80, () => ({ a: Array.from({ length: r.int(5) }, num) }));
add("string", ["String", "fromCodePoint"], 80, () => ({ a: Array.from({ length: r.int(4) }, () => n(pick([0, 65, 0xd800, 0xffff, 0x10000, 0x10ffff, 0x110000, -1, 1.5, "NaN"]))) }));
for (const [name, args] of Object.entries(TYPED)) for (const kind of TA) add("typedarray", ["TypedArray.prototype", name], 24, () => ({ r: typed(kind), a: args(kind) }));
for (const [name, args] of Object.entries(BUFFER)) add("arraybuffer", ["ArrayBuffer.prototype", name], 160, () => ({ r: bufferSpec(), a: args() }));
const view = () => ["view", r.int(20), pick([0, 0, 1, 4]), pick(["fixed", "tracking"])];
for (const t of VIEWS) {
    const value = () => (t.startsWith("Big") ? big() : num());
    add("arraybuffer", ["DataView.prototype", "get" + t], 80, () => ({ r: view(), a: [index(), ...(r.int(2) ? [pick([true, false, U])] : [])] }));
    add("arraybuffer", ["DataView.prototype", "set" + t], 80, () => ({ r: view(), a: [index(), r.int(8) ? value() : pick([["throws", "v"], ["coerce", "v", value()], "1", null]), ...(r.int(2) ? [pick([true, false])] : [])] }));
}
for (const [name, args] of Object.entries(NUMBER)) add("number", ["Number.prototype", name], 300, () => ({ r: n(pick(NUMS.concat([0.000001, 123.456, -1.005, 1.45, 8.345, 1e20, 4.35, r.int(1e9) / 997]))), a: args() }));
for (const name of ["parseInt", "parseFloat"]) add("number", ["Number", name], 260, () => ({ a: [pick([str(), "  -0x1Fz", "1e1000", "-.5e-3", "Infinityx", "0b11", "123n", "9007199254740993", "\u00a0 42", ["coerce", "s", "7"]]), ...(name === "parseInt" ? [pick([U, n(0), n(2), n(10), n(16), n(32), n(37), n(1), n(2 ** 32 + 2)])] : [])] }));
for (const name of ["abs", "ceil", "floor", "round", "trunc", "sign", "sqrt", "fround", "f16round", "clz32"]) add("number", ["Math", name], 70, () => ({ a: [pick([num(), num(), str(), U, null, true, ["coerce", "m", num()]])] }));
for (const name of ["max", "min", "imul"]) add("number", ["Math", name], 120, () => ({ a: Array.from({ length: r.int(4) }, () => pick([num(), ["coerce", "m", num()], U, "3"])) }));
for (const [name, args] of Object.entries(BIGINT)) add("number", ["BigInt.prototype", name], 120, () => ({ r: big(), a: args() }));
for (const name of ["asIntN", "asUintN"]) add("number", ["BigInt", name], 200, () => ({ a: [pick([n(0), n(1), n(8), n(63), n(64), n(65), n(1000), n(-1), n(2.5), U]), big()] }));
for (const [name, args] of Object.entries(SET)) add("collections", ["Set.prototype", name], 150, () => ({ r: ["set", members()], a: args() }));
for (const [name, args] of Object.entries(MAP)) add("collections", ["Map.prototype", name], 100, () => ({ r: ["map", members().map((k) => [k, elem()])], a: args() }));
add("collections", ["Map", "groupBy"], 120, () => ({ a: OBJECT.groupBy() }));
for (const [name, args] of Object.entries(OBJECT)) add("object", ["Object", name], 200, () => ({ a: args() }));
for (const [name, args] of Object.entries(REFLECT)) add("object", ["Reflect", name], 160, () => ({ a: args() }));
for (const [name, args] of Object.entries(JSONS)) add("json", ["JSON", name], 1200, () => ({ a: args() }));
for (const name of ["exec", "test", "@@replace", "@@split", "@@match", "@@search", "toString"]) add("regexp", ["RegExp.prototype", name], 300, () => ({ r: regex(), a: name === "toString" ? [] : name === "@@replace" ? [str(), replacement()] : name === "@@split" ? [str(), pick([U, n(1), n(0)])] : [str()] }));
add("regexp", ["RegExp", "escape"], 120, () => ({ a: [pick([str(), "a.b*c", "-x", "1a", " \n", "/", n(1)])] }));
for (const [name, args] of Object.entries(DATE)) add("date", ["Date.prototype", name], 80, () => ({ r: date(), a: args() }));
add("date", ["Date", "UTC"], 300, () => ({ a: Array.from({ length: r.int(8) }, DATE_ARG) }));
add("date", ["Date", "parse"], 60, () => ({ a: [pick(DATE_TEXT)] }));

// Math.sumPrecise: exact sum of the doubles in BigInt units of 2^-1074, rounded once by Number()
function exact(x) {
    const d = new DataView(new ArrayBuffer(8)); d.setFloat64(0, x);
    const bits = d.getBigUint64(0), exp = Number((bits >> 52n) & 0x7ffn), frac = bits & ((1n << 52n) - 1n);
    const mag = exp ? (frac | (1n << 52n)) << BigInt(exp - 1) : frac;
    return bits >> 63n ? -mag : mag;
}
function rounded(units) {
    const neg = units < 0n; let m = neg ? -units : units, e = -1074;
    const extra = m.toString(2).length - 53;
    if (extra > 0) {
        const half = 1n << BigInt(extra - 1), rest = m & ((1n << BigInt(extra)) - 1n);
        m >>= BigInt(extra); e += extra;
        if (rest > half || (rest === half && m & 1n)) m += 1n;
    }
    let v = Number(m);
    for (; e < -1000; e += 74) v *= 2 ** -74;
    v *= 2 ** e;
    return neg ? -v : v;
}
const POOL = [1e308, -1e308, 1, 1e-16, 0.1, -0, 0, Infinity, -Infinity, NaN, 3, 2 ** 53, -1, 5e-324, 1.7976931348623157e308, 2 ** -1022, 1e16, -1e16, 0.5];
const sums = [];
for (let i = 0; i < 3000; i++) {
    const xs = Array.from({ length: r.int(10) }, () => (r.int(3) ? pick(POOL) : (r.int(2) ? 1 : -1) * (r.int(1e9) + 1) * 2 ** (r.int(1900) - 970)));
    let want;
    if (xs.some(Number.isNaN) || (xs.includes(Infinity) && xs.includes(-Infinity))) want = NaN;
    else if (xs.includes(Infinity)) want = Infinity;
    else if (xs.includes(-Infinity)) want = -Infinity;
    else if (xs.every((x) => Object.is(x, -0))) want = -0;
    else want = rounded(xs.reduce((a, x) => a + exact(x), 0n));
    sums.push([xs.map((x) => (Object.is(x, -0) ? "-0" : String(x))), Object.is(want, -0) ? "-0" : String(want)]);
}
writeFileSync(new URL("./vectors/sum_precise.json", import.meta.url), JSON.stringify(sums));

let total = 0;
for (const [family, list] of Object.entries(families)) {
    total += list.length;
    writeFileSync(new URL("./vectors/" + family + ".json", import.meta.url), JSON.stringify(list));
    console.log(family, list.length, "methods", new Set(list.map((c) => c.m.join("."))).size);
}
console.log("total", total);
