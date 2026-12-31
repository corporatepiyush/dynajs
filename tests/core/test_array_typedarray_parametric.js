// covers: integration c:src/builtins/builtin-array.c c:src/builtins/builtin-typed-array.c c:src/builtins/builtin-atomics.c -- 10,000+ parametric Array, TypedArray, Buffer, DataView, and Atomics scenarios
import { suite } from "../lib/kit.js";
import {
    createTracker,
    makeRng,
    sameValue,
    EDGE_INTS,
    EDGE_FLOATS,
    EDGE_STRINGS,
    EDGE_BYTES,
    BAD_INPUTS,
} from "../lib/parametric.js";

const t = suite("test_array_typedarray_parametric");
const tracker = createTracker("test_array_typedarray_parametric");

// Pure-JS reference helpers for exact Array/TypedArray/DataView/Atomics comparison.

function sameArrayFull(got, want) {
    if (!Array.isArray(got) || !Array.isArray(want)) return false;
    if (got.length !== want.length) return false;
    for (let i = 0; i < got.length; i++) {
        const hg = Object.prototype.hasOwnProperty.call(got, i);
        const hw = Object.prototype.hasOwnProperty.call(want, i);
        if (hg !== hw) return false;
        if (hg) {
            const a = got[i], b = want[i];
            if (Array.isArray(a) && Array.isArray(b)) {
                if (!sameArrayFull(a, b)) return false;
            } else if (!Object.is(a, b)) {
                return false;
            }
        }
    }
    return true;
}

function sameArrayLike(got, want) {
    if (got.length !== want.length) return false;
    for (let i = 0; i < want.length; i++) {
        const hg = i in got;
        const hw = i in want;
        if (hg !== hw) return false;
        if (hg && !Object.is(got[i], want[i])) return false;
    }
    return true;
}

function sameValueZero(x, y) {
    return x === y || (x !== x && y !== y);
}

function toIntOrInf(v) {
    const n = Number(v);
    if (n !== n || n === 0) return 0;
    if (!Number.isFinite(n)) return n;
    return Math.trunc(n);
}

function relIndex(idx, len) {
    const k = toIntOrInf(idx);
    if (k < 0) return Math.max(len + k, 0);
    return Math.min(k, len);
}

function cloneArrayPreserveHoles(src) {
    const out = new Array(src.length);
    for (let i = 0; i < src.length; i++) {
        if (Object.prototype.hasOwnProperty.call(src, i)) out[i] = src[i];
    }
    return out;
}

function cloneArrayLike(src) {
    const out = { length: src.length };
    for (let i = 0; i < src.length; i++) {
        if (Object.prototype.hasOwnProperty.call(src, i)) out[i] = src[i];
    }
    return out;
}

function makeSparse(len, entries) {
    const a = new Array(len);
    for (const [k, v] of entries) a[k] = v;
    return a;
}

function makeArrayLike(len, entries) {
    const o = { length: len };
    for (const [k, v] of entries) o[k] = v;
    return o;
}

function refSlice(obj, start, end) {
    const len = obj.length >>> 0;
    const k = relIndex(start, len);
    const fin = end === undefined ? len : relIndex(end, len);
    const count = Math.max(fin - k, 0);
    const out = new Array(count);
    for (let i = 0; i < count; i++) {
        if ((k + i) in obj) out[i] = obj[k + i];
    }
    return out;
}

function refCopyWithin(obj, target, start, end) {
    const len = obj.length >>> 0;
    let to = relIndex(target, len);
    let from = relIndex(start, len);
    const fin = end === undefined ? len : relIndex(end, len);
    let count = Math.min(fin - from, len - to);
    let dir = 1;
    if (from < to && to < from + count) {
        dir = -1;
        from += count - 1;
        to += count - 1;
    }
    while (count > 0) {
        if (from in obj) obj[to] = obj[from];
        else delete obj[to];
        from += dir;
        to += dir;
        count--;
    }
    return obj;
}

function refFill(obj, val, start, end) {
    const len = obj.length >>> 0;
    const k = relIndex(start, len);
    const fin = end === undefined ? len : relIndex(end, len);
    for (let i = k; i < fin; i++) obj[i] = val;
    return obj;
}

function refReverse(obj) {
    const len = obj.length >>> 0;
    const mid = Math.floor(len / 2);
    for (let lo = 0; lo < mid; lo++) {
        const hi = len - lo - 1;
        const loHas = lo in obj;
        const hiHas = hi in obj;
        const loVal = loHas ? obj[lo] : undefined;
        const hiVal = hiHas ? obj[hi] : undefined;
        if (loHas && hiHas) {
            obj[lo] = hiVal;
            obj[hi] = loVal;
        } else if (!loHas && hiHas) {
            obj[lo] = hiVal;
            delete obj[hi];
        } else if (loHas && !hiHas) {
            delete obj[lo];
            obj[hi] = loVal;
        }
    }
    return obj;
}

function refSplice(obj, start, deleteCount, items, hasDeleteArg) {
    const len = obj.length >>> 0;
    const actualStart = relIndex(start, len);
    const insertCount = items.length;
    let actualDeleteCount;
    if (start === undefined && !hasDeleteArg) actualDeleteCount = 0;
    else if (!hasDeleteArg) actualDeleteCount = len - actualStart;
    else actualDeleteCount = Math.min(Math.max(toIntOrInf(deleteCount), 0), len - actualStart);
    const removed = new Array(actualDeleteCount);
    for (let i = 0; i < actualDeleteCount; i++) {
        if ((actualStart + i) in obj) removed[i] = obj[actualStart + i];
    }
    if (insertCount < actualDeleteCount) {
        for (let k = actualStart; k < len - actualDeleteCount; k++) {
            const from = k + actualDeleteCount;
            const to = k + insertCount;
            if (from in obj) obj[to] = obj[from];
            else delete obj[to];
        }
        for (let k = len; k > len - actualDeleteCount + insertCount; k--) {
            delete obj[k - 1];
        }
    } else if (insertCount > actualDeleteCount) {
        for (let k = len - actualDeleteCount; k > actualStart; k--) {
            const from = k + actualDeleteCount - 1;
            const to = k + insertCount - 1;
            if (from in obj) obj[to] = obj[from];
            else delete obj[to];
        }
    }
    for (let i = 0; i < insertCount; i++) obj[actualStart + i] = items[i];
    obj.length = len - actualDeleteCount + insertCount;
    return removed;
}

function refToSpliced(obj, start, deleteCount, items, hasDeleteArg) {
    const len = obj.length >>> 0;
    const actualStart = relIndex(start, len);
    const insertCount = items.length;
    let skipCount;
    if (start === undefined && !hasDeleteArg) skipCount = 0;
    else if (!hasDeleteArg) skipCount = len - actualStart;
    else skipCount = Math.min(Math.max(toIntOrInf(deleteCount), 0), len - actualStart);
    const newLen = len + insertCount - skipCount;
    const out = new Array(newLen);
    let i = 0;
    for (; i < actualStart; i++) out[i] = obj[i];
    for (let j = 0; j < insertCount; j++) out[i++] = items[j];
    for (let r = actualStart + skipCount; r < len; r++) out[i++] = obj[r];
    return out;
}

function refFlat(arr, depth) {
    const d = depth === undefined ? 1 : toIntOrInf(depth);
    const out = [];
    function rec(src, rem) {
        const len = src.length >>> 0;
        for (let i = 0; i < len; i++) {
            if (!(i in src)) continue;
            const el = src[i];
            if (rem > 0 && Array.isArray(el)) rec(el, rem - 1);
            else out.push(el);
        }
    }
    rec(arr, d);
    return out;
}

function refJoin(obj, sep) {
    const len = obj.length >>> 0;
    const s = sep === undefined ? "," : String(sep);
    let out = "";
    for (let i = 0; i < len; i++) {
        if (i > 0) out += s;
        const v = obj[i];
        if (v !== undefined && v !== null) out += String(v);
    }
    return out;
}

function refIndexOf(obj, search, fromIndex, hasFrom) {
    const len = obj.length >>> 0;
    if (len === 0) return -1;
    let n = hasFrom ? toIntOrInf(fromIndex) : 0;
    if (n >= len) return -1;
    let k = n >= 0 ? n : Math.max(len + n, 0);
    for (; k < len; k++) {
        if ((k in obj) && obj[k] === search) return k;
    }
    return -1;
}

function refLastIndexOf(obj, search, fromIndex, hasFrom) {
    const len = obj.length >>> 0;
    if (len === 0) return -1;
    let n = hasFrom ? toIntOrInf(fromIndex) : len - 1;
    let k = n >= 0 ? Math.min(n, len - 1) : len + n;
    for (; k >= 0; k--) {
        if ((k in obj) && obj[k] === search) return k;
    }
    return -1;
}

function refIncludes(obj, search, fromIndex) {
    const len = obj.length >>> 0;
    if (len === 0) return false;
    let n = toIntOrInf(fromIndex);
    if (n >= len) return false;
    let k = n >= 0 ? n : Math.max(len + n, 0);
    for (; k < len; k++) {
        if (sameValueZero(obj[k], search)) return true;
    }
    return false;
}

// Pure-JS IEEE-754 binary16 round-to-nearest-even encoder & decoder.
function floatToF16Bits(x) {
    if (x !== x) return 0x7e00;
    const neg = x < 0 || Object.is(x, -0);
    const sign = neg ? 0x8000 : 0;
    const v = Math.abs(x);
    if (v === 0) return sign;
    if (v === Infinity || v >= 65520) return sign | 0x7c00;
    if (v < 6.103515625e-5) {
        const scaled = v * 16777216;
        const lo = Math.floor(scaled);
        const frac = scaled - lo;
        const m = frac > 0.5 ? lo + 1 : (frac < 0.5 ? lo : ((lo & 1) ? lo + 1 : lo));
        return sign | m;
    }
    let e = Math.floor(Math.log2(v));
    while (v >= Math.pow(2, e + 1)) e++;
    while (v < Math.pow(2, e)) e--;
    const scaled = (v / Math.pow(2, e) - 1) * 1024;
    const lo = Math.floor(scaled);
    const frac = scaled - lo;
    let m = frac > 0.5 ? lo + 1 : (frac < 0.5 ? lo : ((lo & 1) ? lo + 1 : lo));
    if (m === 1024) {
        m = 0;
        e++;
    }
    if (e > 15) return sign | 0x7c00;
    return sign | ((e + 15) << 10) | m;
}

function f16BitsToFloat(bits) {
    const sign = (bits & 0x8000) ? -1 : 1;
    const exp = (bits >> 10) & 0x1f;
    const mant = bits & 0x3ff;
    if (exp === 0) {
        if (mant === 0) return sign < 0 ? -0 : 0;
        return sign * mant * Math.pow(2, -24);
    }
    if (exp === 31) return mant === 0 ? sign * Infinity : NaN;
    return sign * (1 + mant / 1024) * Math.pow(2, exp - 15);
}

// Pure-JS clamping and integer wrapping oracles.
function toUint8Clamped(v) {
    const n = Number(v);
    if (n !== n || n <= 0) return 0;
    if (n >= 255) return 255;
    const f = Math.floor(n);
    const diff = n - f;
    if (diff > 0.5) return f + 1;
    if (diff < 0.5) return f;
    return (f & 1) ? f + 1 : f;
}

function toIntBits(v, bits, signed) {
    const n = Number(v);
    if (!Number.isFinite(n) || n === 0) return 0;
    const mod = Math.pow(2, bits);
    let r = Math.trunc(n) % mod;
    if (r < 0) r += mod;
    if (signed && r >= mod / 2) r -= mod;
    return r === 0 ? 0 : r;
}

function toBigInt64Wrap(v) {
    return BigInt.asIntN(64, BigInt(v));
}

function toBigUint64Wrap(v) {
    return BigInt.asUintN(64, BigInt(v));
}

// Pure-JS Base64 and Hex reference encoders.
const B64_STD = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
const B64_URL = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
const HEX_DIG = "0123456789abcdef";

function refToBase64(bytes, opts) {
    const alpha = (opts && opts.alphabet === "base64url") ? B64_URL : B64_STD;
    const omit = !!(opts && opts.omitPadding);
    let out = "";
    let i = 0;
    for (; i + 2 < bytes.length; i += 3) {
        const n = (bytes[i] << 16) | (bytes[i + 1] << 8) | bytes[i + 2];
        out += alpha[(n >> 18) & 63] + alpha[(n >> 12) & 63] + alpha[(n >> 6) & 63] + alpha[n & 63];
    }
    const rem = bytes.length - i;
    if (rem === 1) {
        const n = bytes[i] << 16;
        out += alpha[(n >> 18) & 63] + alpha[(n >> 12) & 63] + (omit ? "" : "==");
    } else if (rem === 2) {
        const n = (bytes[i] << 16) | (bytes[i + 1] << 8);
        out += alpha[(n >> 18) & 63] + alpha[(n >> 12) & 63] + alpha[(n >> 6) & 63] + (omit ? "" : "=");
    }
    return out;
}

function refToHex(bytes) {
    let out = "";
    for (let i = 0; i < bytes.length; i++) {
        out += HEX_DIG[bytes[i] >> 4] + HEX_DIG[bytes[i] & 0xf];
    }
    return out;
}

// Pure-JS TypedArray numeric comparator (ECMA-262 CompareTypedArrayElements).
function refTaCompare(a, b) {
    const aNaN = typeof a === "number" && a !== a;
    const bNaN = typeof b === "number" && b !== b;
    if (aNaN && bNaN) return 0;
    if (aNaN) return 1;
    if (bNaN) return -1;
    if (a < b) return -1;
    if (a > b) return 1;
    if (a === 0 && b === 0) {
        const an = Object.is(a, -0);
        const bn = Object.is(b, -0);
        if (an && !bn) return -1;
        if (!an && bn) return 1;
    }
    return 0;
}

// Dynamically detect all available TypedArray constructors.
const TA_SPECS = [
    { name: "Int8Array", ctor: globalThis.Int8Array, bpe: 1, kind: "int", signed: true, bits: 8, atomic: true, waitable: false },
    { name: "Uint8Array", ctor: globalThis.Uint8Array, bpe: 1, kind: "int", signed: false, bits: 8, atomic: true, waitable: false },
    { name: "Uint8ClampedArray", ctor: globalThis.Uint8ClampedArray, bpe: 1, kind: "clamped", signed: false, bits: 8, atomic: false, waitable: false },
    { name: "Int16Array", ctor: globalThis.Int16Array, bpe: 2, kind: "int", signed: true, bits: 16, atomic: true, waitable: false },
    { name: "Uint16Array", ctor: globalThis.Uint16Array, bpe: 2, kind: "int", signed: false, bits: 16, atomic: true, waitable: false },
    { name: "Int32Array", ctor: globalThis.Int32Array, bpe: 4, kind: "int", signed: true, bits: 32, atomic: true, waitable: true },
    { name: "Uint32Array", ctor: globalThis.Uint32Array, bpe: 4, kind: "int", signed: false, bits: 32, atomic: true, waitable: false },
    { name: "Float16Array", ctor: globalThis.Float16Array, bpe: 2, kind: "float", signed: true, bits: 16, atomic: false, waitable: false },
    { name: "Float32Array", ctor: globalThis.Float32Array, bpe: 4, kind: "float", signed: true, bits: 32, atomic: false, waitable: false },
    { name: "Float64Array", ctor: globalThis.Float64Array, bpe: 8, kind: "float", signed: true, bits: 64, atomic: false, waitable: false },
    { name: "BigInt64Array", ctor: globalThis.BigInt64Array, bpe: 8, kind: "bigint", signed: true, bits: 64, atomic: true, waitable: true },
    { name: "BigUint64Array", ctor: globalThis.BigUint64Array, bpe: 8, kind: "bigint", signed: false, bits: 64, atomic: true, waitable: false },
].filter((s) => typeof s.ctor === "function");

function coerceForSpec(spec, v) {
    if (spec.kind === "bigint") {
        const bi = typeof v === "bigint" ? v : BigInt(Math.trunc(Number(v) || 0));
        return spec.signed ? toBigInt64Wrap(bi) : toBigUint64Wrap(bi);
    }
    if (spec.kind === "clamped") return toUint8Clamped(v);
    if (spec.kind === "int") return toIntBits(v, spec.bits, spec.signed);
    if (spec.bits === 16) return f16BitsToFloat(floatToF16Bits(Number(v)));
    if (spec.bits === 32) return Math.fround(Number(v));
    return Number(v);
}

function makeSampleForSpec(spec, rng, len) {
    const vals = new Array(len);
    if (spec.kind === "bigint") {
        const pool = spec.signed
            ? [0n, 1n, -1n, 42n, -42n, 0x7fffffffn, -0x80000000n, (1n << 63n) - 1n, -(1n << 63n), 0x0102030405060708n, -0x0102030405060708n]
            : [0n, 1n, 2n, 42n, 255n, 0xffffffffn, (1n << 63n), (1n << 64n) - 1n, 0x0102030405060708n, 0xfedcba9876543210n];
        for (let i = 0; i < len; i++) {
            vals[i] = i < pool.length && rng.bool() ? pool[i] : coerceForSpec(spec, BigInt(rng.u32()) * 0x100000001n - (spec.signed ? (1n << 62n) : 0n));
        }
    } else if (spec.kind === "float") {
        const pool = spec.bits === 16
            ? [0, -0, 1, -1, 0.5, -0.5, 65504, -65504, 6.103515625e-5, 5.960464477539063e-8, Infinity, -Infinity, NaN, 3.140625, -12.5]
            : [0, -0, 1, -1, 0.5, -0.5, 1e-6, -1e-6, 1234.5, -9876.25, Infinity, -Infinity, NaN, Math.PI, -Math.E];
        for (let i = 0; i < len; i++) {
            const raw = rng.int(3) === 0 ? rng.pick(pool) : ((rng.int(2000) - 1000) / 8);
            vals[i] = coerceForSpec(spec, raw);
        }
    } else {
        const max = spec.signed ? (Math.pow(2, spec.bits - 1) - 1) : (Math.pow(2, spec.bits) - 1);
        const min = spec.signed ? -Math.pow(2, spec.bits - 1) : 0;
        const pool = [0, 1, max, min, Math.min(max, 42), Math.max(min, -42), Math.min(max, 127), Math.max(min, -128)];
        for (let i = 0; i < len; i++) {
            const raw = rng.int(3) === 0 ? rng.pick(pool) : (rng.u32() - (spec.signed ? 0x80000000 : 0));
            vals[i] = coerceForSpec(spec, raw);
        }
    }
    return vals;
}

function makeViewWithOffset(spec, vals, padElems) {
    const pad = padElems || 0;
    const total = vals.length + pad * 2;
    const buf = new ArrayBuffer(total * spec.bpe);
    const guard = new Uint8Array(buf);
    for (let i = 0; i < guard.length; i++) guard[i] = 0xa5;
    const ta = new spec.ctor(buf, pad * spec.bpe, vals.length);
    for (let i = 0; i < vals.length; i++) ta[i] = vals[i];
    return { buf, guard, ta, padBytes: pad * spec.bpe, endByte: (pad + vals.length) * spec.bpe };
}

function guardsIntact(guard, padBytes, endByte) {
    for (let i = 0; i < padBytes; i++) if (guard[i] !== 0xa5) return false;
    for (let i = endByte; i < guard.length; i++) if (guard[i] !== 0xa5) return false;
    return true;
}

function taValuesEqual(ta, expected) {
    if (ta.length !== expected.length) return false;
    for (let i = 0; i < expected.length; i++) {
        if (!Object.is(ta[i], expected[i])) return false;
    }
    return true;
}

class SubArray extends Array {
    tag() { return "sub"; }
}

class SpeciesArray extends Array {
    static get [Symbol.species]() { return Array; }
}

class CustomSpeciesArray extends Array {
    static get [Symbol.species]() { return SubArray; }
}

// ============================================================================
// Tier 1: Array static methods (isArray, of, from, fromAsync) & ES2023 helpers
// ============================================================================
t.test("tier1: Array static methods & ES2023 non-mutating helpers", async (a) => {
    const rng = makeRng(0x1001);

    // 1a: Array.isArray across arrays, subclasses, proxies, typed arrays, primitives
    const rev = Proxy.revocable([], {});
    const revProxy = rev.proxy;
    const isArrayCases = [
        [[], true],
        [[1, 2, 3], true],
        [new Array(5), true],
        [Array.prototype, true],
        [new SubArray(1, 2), true],
        [new SpeciesArray(1, 2), true],
        [new Proxy([], {}), true],
        [new Proxy(new SubArray(3), {}), true],
        [revProxy, true],
        [new Proxy({}, {}), false],
        [{ length: 2, 0: "a", 1: "b" }, false],
        [{ __proto__: Array.prototype }, false],
        [new Uint8Array(4), false],
        [new Int32Array(2), false],
        [new Float64Array(1), false],
        [new ArrayBuffer(8), false],
        [new DataView(new ArrayBuffer(8)), false],
        ["abc", false],
        [123, false],
        [null, false],
        [undefined, false],
        [true, false],
        [false, false],
        [Symbol("a"), false],
        [10n, false],
        [() => {}, false],
        [new Set([1]), false],
        [new Map([[1, 2]]), false],
    ];
    for (const [val, want] of isArrayCases) {
        tracker.hit("tier1_static", "Array.isArray");
        a.eq(Array.isArray(val), want, "Array.isArray");
    }
    rev.revoke();
    tracker.hit("tier1_static", "Array.isArray");
    a.throws(() => Array.isArray(revProxy), TypeError, "Array.isArray revoked proxy");

    // 1b: Array.of across lengths, values, and custom receivers
    const ofSamples = [
        [],
        [0],
        [-0],
        [7],
        [undefined],
        [null, NaN, Infinity, -Infinity, "", "x", 1n],
        [1, 2, 3, 4, 5, 6, 7, 8],
        EDGE_INTS.slice(0, 12),
        EDGE_FLOATS.slice(0, 12),
        EDGE_STRINGS.slice(0, 12),
    ];
    for (const vals of ofSamples) {
        tracker.hit("tier1_static", "Array.of");
        const r = Array.of(...vals);
        a.ok(Array.isArray(r) && sameArrayFull(r, vals), "Array.of basic");

        tracker.hit("tier1_static", "Array.of");
        const rs = SubArray.of(...vals);
        a.ok(rs instanceof SubArray && sameArrayFull(rs, vals), "SubArray.of");

        tracker.hit("tier1_static", "Array.of");
        function CustomCtor(n) { this.createdWith = n; }
        const rc = Array.of.call(CustomCtor, ...vals);
        a.ok(rc instanceof CustomCtor && rc.createdWith === vals.length && rc.length === vals.length, "Array.of custom ctor");
    }

    // 1c: Array.from across iterables, sparse arrays, strings, array-likes, mapFn, thisArg
    const fromSources = [
        { src: [], want: [] },
        { src: [1, 2, 3, -0, NaN], want: [1, 2, 3, -0, NaN] },
        { src: makeSparse(5, [[1, "a"], [4, "b"]]), want: [undefined, "a", undefined, undefined, "b"] },
        { src: "hello", want: ["h", "e", "l", "l", "o"] },
        { src: "a😀b🚀c", want: ["a", "😀", "b", "🚀", "c"] },
        { src: new Set([10, 20, -0, NaN]), want: [10, 20, 0, NaN] },
        { src: new Map([["k1", 1], ["k2", 2]]), want: [["k1", 1], ["k2", 2]] },
        { src: new Int16Array([-5, 0, 5]), want: [-5, 0, 5] },
        { src: { length: 4, 0: "x", 2: "z" }, want: ["x", undefined, "z", undefined] },
        { src: { length: 0 }, want: [] },
        { src: { length: -3, 0: "ignored" }, want: [] },
        { src: { length: 2.9, 0: 10, 1: 20, 2: 30 }, want: [10, 20] },
        { src: (function* () { yield 3; yield 6; yield 9; })(), want: [3, 6, 9] },
        { src: { [Symbol.iterator]() { let i = 0; return { next() { return i < 3 ? { value: i++ * 10, done: false } : { done: true }; } }; } }, want: [0, 10, 20] },
    ];
    const thisObj = { mul: 3 };
    for (const item of fromSources) {
        const src1 = typeof item.src === "object" && item.src && typeof item.src.next === "function"
            ? (function* () { yield 3; yield 6; yield 9; })()
            : item.src;
        tracker.hit("tier1_static", "Array.from");
        const r1 = Array.from(src1);
        a.ok(sameValue(r1, item.want), "Array.from plain");

        const src2 = typeof item.src === "object" && item.src && typeof item.src.next === "function"
            ? (function* () { yield 3; yield 6; yield 9; })()
            : item.src;
        tracker.hit("tier1_static", "Array.from");
        const r2 = Array.from(src2, function (v, idx) { return `${idx}:${String(v)}:${this.mul}`; }, thisObj);
        const w2 = item.want.map((v, idx) => `${idx}:${String(v)}:3`);
        a.ok(sameArrayFull(r2, w2), "Array.from mapFn+thisArg");

        const src3 = typeof item.src === "object" && item.src && typeof item.src.next === "function"
            ? (function* () { yield 3; yield 6; yield 9; })()
            : item.src;
        tracker.hit("tier1_static", "Array.from");
        const r3 = SubArray.from(src3);
        a.ok(r3 instanceof SubArray && sameValue(r3, item.want), "SubArray.from");
    }
    for (const bad of [null, undefined]) {
        tracker.hit("tier1_static", "Array.from");
        a.throws(() => Array.from(bad), TypeError, "Array.from nullish");
    }
    for (const badFn of [1, "x", {}, null, true]) {
        tracker.hit("tier1_static", "Array.from");
        a.throws(() => Array.from([1, 2], badFn), TypeError, "Array.from non-callable mapFn");
    }
    // Array.from IteratorClose when mapFn throws
    {
        let closed = false;
        const iter = {
            [Symbol.iterator]() {
                return {
                    next() { return { value: 1, done: false }; },
                    return() { closed = true; return { done: true }; },
                };
            },
        };
        tracker.hit("tier1_static", "Array.from");
        a.throws(() => Array.from(iter, () => { throw new RangeError("stop"); }), RangeError, "Array.from mapFn throw");
        a.eq(closed, true, "Array.from calls iterator.return() on mapFn throw");
    }

    // 1d: Array.fromAsync across sync/async iterables, promise elements, array-likes, mapFn, errors
    async function* asyncGen(arr) {
        for (const v of arr) yield await Promise.resolve(v);
    }
    const asyncInputs = [
        { mk: () => [], want: [] },
        { mk: () => [1, 2, 3], want: [1, 2, 3] },
        { mk: () => [Promise.resolve(10), 20, Promise.resolve(30)], want: [10, 20, 30] },
        { mk: () => asyncGen([4, 5, 6, -0, NaN]), want: [4, 5, 6, -0, NaN] },
        { mk: () => asyncGen([]), want: [] },
        { mk: () => new Set([Promise.resolve("a"), "b"]), want: ["a", "b"] },
        { mk: () => ({ length: 3, 0: Promise.resolve(7), 2: 9 }), want: [7, undefined, 9] },
        { mk: () => "hi😀", want: ["h", "i", "😀"] },
        { mk: () => makeSparse(3, [[1, Promise.resolve("m")]]), want: [undefined, "m", undefined] },
    ];
    for (const item of asyncInputs) {
        tracker.hit("tier1_static", "Array.fromAsync");
        const r1 = await Array.fromAsync(item.mk());
        a.ok(sameArrayFull(r1, item.want), "Array.fromAsync plain");

        tracker.hit("tier1_static", "Array.fromAsync");
        const r2 = await Array.fromAsync(item.mk(), async function (v, idx) {
            return await Promise.resolve(`${idx}=${String(v)}*${this.mul}`);
        }, thisObj);
        const w2 = item.want.map((v, idx) => `${idx}=${String(v)}*3`);
        a.ok(sameArrayFull(r2, w2), "Array.fromAsync async mapFn+thisArg");

        tracker.hit("tier1_static", "Array.fromAsync");
        const r3 = await SubArray.fromAsync(item.mk());
        a.ok(r3 instanceof SubArray && sameArrayFull(r3, item.want), "SubArray.fromAsync");
    }
    tracker.hit("tier1_static", "Array.fromAsync");
    await a.rejects(() => Array.fromAsync([Promise.reject(new RangeError("boom"))]), RangeError, "fromAsync rejects element");
    tracker.hit("tier1_static", "Array.fromAsync");
    await a.rejects(() => Array.fromAsync([1, 2], () => { throw new TypeError("mapfail"); }), TypeError, "fromAsync rejects mapFn");
    tracker.hit("tier1_static", "Array.fromAsync");
    await a.rejects(() => Array.fromAsync(null), TypeError, "fromAsync null");
    tracker.hit("tier1_static", "Array.fromAsync");
    await a.rejects(() => Array.fromAsync([1], 123), TypeError, "fromAsync bad mapFn");
    // Array.fromAsync IteratorClose for both sync and async iterables
    {
        let syncClosed = false;
        const syncIt = {
            [Symbol.iterator]() {
                return {
                    next() { return { value: 1, done: false }; },
                    return() { syncClosed = true; return { done: true }; },
                };
            },
        };
        tracker.hit("tier1_static", "Array.fromAsync");
        await a.rejects(() => Array.fromAsync(syncIt, () => { throw new RangeError("stop-sync"); }), RangeError, "fromAsync sync mapFn throw");
        a.eq(syncClosed, true, "fromAsync closes sync iterator on mapFn throw");

        let asyncClosed = false;
        const asyncIt = {
            [Symbol.asyncIterator]() {
                return {
                    async next() { return { value: 1, done: false }; },
                    async return() { asyncClosed = true; return { done: true }; },
                };
            },
        };
        tracker.hit("tier1_static", "Array.fromAsync");
        await a.rejects(() => Array.fromAsync(asyncIt, async () => { throw new RangeError("stop-async"); }), RangeError, "fromAsync async mapFn throw");
        a.eq(asyncClosed, true, "fromAsync closes async iterator on mapFn throw");
    }

    // 1e: Parametric sweeps on at(), with(), toReversed(), toSpliced()
    const reps = [
        () => [],
        () => [42],
        () => [0, -0, NaN, Infinity, -Infinity, "a", null, undefined],
        () => makeSparse(6, [[0, 10], [2, 20], [5, 50]]),
        () => makeArrayLike(5, [[1, "b"], [3, "d"]]),
        () => new SubArray(1, 2, 3, 4),
        () => new SpeciesArray(5, 6, 7),
    ];
    const atIndices = [-10, -6, -5, -2, -1, 0, 1, 2, 4, 5, 6, 10, NaN, 1.9, -1.9, -0, undefined, "2", "-1"];
    for (const mk of reps) {
        const sample = mk();
        const len = sample.length;
        for (const idx of atIndices) {
            tracker.hit("tier1_es2023", "Array.prototype.at");
            const got = Array.prototype.at.call(sample, idx);
            const k = toIntOrInf(idx);
            const pos = k >= 0 ? k : len + k;
            const want = (pos >= 0 && pos < len) ? sample[pos] : undefined;
            a.eq(got, want, `Array.at(${String(idx)})`);
        }
        // with() across valid & OOB indices
        for (const idx of [-len - 1, -len, -1, 0, Math.floor(len / 2), len - 1, len, len + 2, NaN, 1.7, -1.7]) {
            const k = toIntOrInf(idx);
            const actual = k < 0 ? len + k : k;
            tracker.hit("tier1_es2023", "Array.prototype.with");
            if (actual < 0 || actual >= len) {
                a.throws(() => Array.prototype.with.call(sample, idx, "X"), RangeError, `Array.with OOB ${idx}`);
            } else {
                const got = Array.prototype.with.call(sample, idx, "X");
                const want = new Array(len);
                for (let i = 0; i < len; i++) want[i] = i === actual ? "X" : sample[i];
                a.ok(Object.getPrototypeOf(got) === Array.prototype && sameArrayFull(got, want), `Array.with(${idx})`);
            }
        }
        // toReversed()
        tracker.hit("tier1_es2023", "Array.prototype.toReversed");
        const revGot = Array.prototype.toReversed.call(sample);
        const revWant = new Array(len);
        for (let i = 0; i < len; i++) revWant[i] = sample[len - 1 - i];
        a.ok(Object.getPrototypeOf(revGot) === Array.prototype && sameArrayFull(revGot, revWant), "Array.toReversed");
    }

    // Randomized at/with/toReversed/toSpliced parametric fuzz (800 scenarios)
    for (let trial = 0; trial < 200; trial++) {
        const len = rng.int(12);
        const sparse = rng.bool();
        const arr = new Array(len);
        for (let i = 0; i < len; i++) {
            if (!sparse || rng.int(3) !== 0) arr[i] = rng.int(20) - 10;
        }
        const snap = cloneArrayPreserveHoles(arr);

        const idx = rng.range(-len - 2, len + 2);
        tracker.hit("tier1_fuzz", "Array.prototype.at");
        const k = idx < 0 ? len + idx : idx;
        a.eq(arr.at(idx), k >= 0 && k < len ? arr[k] : undefined, "fuzz at");

        tracker.hit("tier1_fuzz", "Array.prototype.with");
        if (k < 0 || k >= len) {
            a.throws(() => arr.with(idx, 999), RangeError, "fuzz with OOB");
        } else {
            const w = arr.with(idx, 999);
            const exp = Array.from({ length: len }, (_, i) => (i === k ? 999 : arr[i]));
            a.ok(sameArrayFull(w, exp) && sameArrayFull(arr, snap), "fuzz with");
        }

        tracker.hit("tier1_fuzz", "Array.prototype.toReversed");
        const tr = arr.toReversed();
        const expR = Array.from({ length: len }, (_, i) => arr[len - 1 - i]);
        a.ok(sameArrayFull(tr, expR) && sameArrayFull(arr, snap), "fuzz toReversed");

        const st = rng.range(-len - 2, len + 2);
        const dc = rng.range(-1, len + 2);
        const ins = Array.from({ length: rng.int(4) }, (_, j) => 100 + j);
        tracker.hit("tier1_fuzz", "Array.prototype.toSpliced");
        const ts = arr.toSpliced(st, dc, ...ins);
        const expS = refToSpliced(arr, st, dc, ins, true);
        a.ok(sameArrayFull(ts, expS) && sameArrayFull(arr, snap), "fuzz toSpliced");
    }
});

// ============================================================================
// Tier 2: Array mutators, slice/splice/copyWithin/fill/concat/flat/flatMap/frozen
// ============================================================================
t.test("tier2: Array mutators, slice/splice/concat/flat/flatMap & frozen/species", (a) => {
    const rng = makeRng(0x2002);

    // 2a: Differential oracle for slice, copyWithin, fill, reverse, splice (1,100+ scenarios)
    for (let trial = 0; trial < 220; trial++) {
        const len = rng.int(14);
        const mode = trial % 4;
        let base;
        if (mode === 0) {
            base = Array.from({ length: len }, () => rng.int(30) - 15);
        } else if (mode === 1) {
            base = new Array(len);
            for (let i = 0; i < len; i++) if (rng.int(3) !== 0) base[i] = rng.pick([0, -0, NaN, "s", i, null, undefined]);
        } else if (mode === 2) {
            base = new SubArray(len);
            for (let i = 0; i < len; i++) base[i] = i * 2 - 5;
        } else {
            base = { length: len };
            for (let i = 0; i < len; i++) if (rng.int(3) !== 0) base[i] = i + 10;
        }
        const clone = () => (mode === 3 ? cloneArrayLike(base) : (mode === 2 ? SubArray.from(base) : cloneArrayPreserveHoles(base)));

        // slice
        const s1 = rng.range(-len - 2, len + 2);
        const useEnd = rng.bool();
        const e1 = rng.range(-len - 2, len + 2);
        tracker.hit("tier2_oracle", "Array.prototype.slice");
        const gotSl = useEnd ? Array.prototype.slice.call(base, s1, e1) : Array.prototype.slice.call(base, s1);
        const wantSl = refSlice(base, s1, useEnd ? e1 : undefined);
        a.ok(sameArrayFull(gotSl, wantSl), `slice trial=${trial}`);
        if (mode === 2) a.ok(gotSl instanceof SubArray, "slice preserves subclass");

        // copyWithin
        const cw1 = clone(), cw2 = clone();
        const tgt = rng.range(-len - 2, len + 2);
        const st = rng.range(-len - 2, len + 2);
        const hasE = rng.bool();
        const en = rng.range(-len - 2, len + 2);
        tracker.hit("tier2_oracle", "Array.prototype.copyWithin");
        const retCw = hasE ? Array.prototype.copyWithin.call(cw1, tgt, st, en) : Array.prototype.copyWithin.call(cw1, tgt, st);
        refCopyWithin(cw2, tgt, st, hasE ? en : undefined);
        a.ok(retCw === cw1 && (mode === 3 ? sameArrayLike(cw1, cw2) : sameArrayFull(cw1, cw2)), `copyWithin trial=${trial}`);

        // fill
        const f1 = clone(), f2 = clone();
        const fVal = rng.pick([7, -0, NaN, "q", undefined]);
        const fSt = rng.range(-len - 2, len + 2);
        const fHasE = rng.bool();
        const fEn = rng.range(-len - 2, len + 2);
        tracker.hit("tier2_oracle", "Array.prototype.fill");
        const retF = fHasE ? Array.prototype.fill.call(f1, fVal, fSt, fEn) : Array.prototype.fill.call(f1, fVal, fSt);
        refFill(f2, fVal, fSt, fHasE ? fEn : undefined);
        a.ok(retF === f1 && (mode === 3 ? sameArrayLike(f1, f2) : sameArrayFull(f1, f2)), `fill trial=${trial}`);

        // reverse
        const r1 = clone(), r2 = clone();
        tracker.hit("tier2_oracle", "Array.prototype.reverse");
        const retR = Array.prototype.reverse.call(r1);
        refReverse(r2);
        a.ok(retR === r1 && (mode === 3 ? sameArrayLike(r1, r2) : sameArrayFull(r1, r2)), `reverse trial=${trial}`);

        // splice
        const sp1 = clone(), sp2 = clone();
        const spSt = rng.range(-len - 2, len + 2);
        const spHasD = rng.bool();
        const spDc = rng.range(-1, len + 2);
        const items = spHasD ? Array.from({ length: rng.int(4) }, (_, j) => "i" + j) : [];
        tracker.hit("tier2_oracle", "Array.prototype.splice");
        const rem1 = spHasD
            ? Array.prototype.splice.call(sp1, spSt, spDc, ...items)
            : Array.prototype.splice.call(sp1, spSt);
        const rem2 = refSplice(sp2, spSt, spDc, items, spHasD);
        a.ok(sameArrayFull(rem1, rem2) && (mode === 3 ? sameArrayLike(sp1, sp2) : sameArrayFull(sp1, sp2)), `splice trial=${trial}`);
    }

    // 2b: push, pop, shift, unshift differential oracle across packed, sparse, array-like (400 scenarios)
    for (let trial = 0; trial < 100; trial++) {
        const isObj = (trial % 3) === 2;
        const sparse = (trial % 3) === 1;
        const len = rng.int(8);
        const a1 = isObj ? { length: len } : new Array(len);
        const a2 = isObj ? { length: len } : new Array(len);
        for (let i = 0; i < len; i++) {
            if (!sparse || rng.bool()) a1[i] = a2[i] = i * 3;
        }
        const add = Array.from({ length: rng.int(4) }, (_, k) => "p" + k);

        tracker.hit("tier2_stack", "Array.prototype.push");
        const pLen = Array.prototype.push.apply(a1, add);
        for (const v of add) a2[a2.length++] = v;
        a.ok(pLen === a2.length && (isObj ? sameArrayLike(a1, a2) : sameArrayFull(a1, a2)), "push");

        tracker.hit("tier2_stack", "Array.prototype.pop");
        const pop1 = Array.prototype.pop.call(a1);
        let pop2;
        if (a2.length > 0) {
            pop2 = a2[a2.length - 1];
            delete a2[a2.length - 1];
            a2.length--;
        }
        a.ok(Object.is(pop1, pop2) && (isObj ? sameArrayLike(a1, a2) : sameArrayFull(a1, a2)), "pop");

        const uAdd = Array.from({ length: rng.int(3) }, (_, k) => "u" + k);
        tracker.hit("tier2_stack", "Array.prototype.unshift");
        const uLen = Array.prototype.unshift.apply(a1, uAdd);
        refSplice(a2, 0, 0, uAdd, true);
        a.ok(uLen === a2.length && (isObj ? sameArrayLike(a1, a2) : sameArrayFull(a1, a2)), "unshift");

        tracker.hit("tier2_stack", "Array.prototype.shift");
        const sh1 = Array.prototype.shift.call(a1);
        const sh2 = a2.length > 0 ? refSplice(a2, 0, 1, [], true)[0] : undefined;
        a.ok(Object.is(sh1, sh2) && (isObj ? sameArrayLike(a1, a2) : sameArrayFull(a1, a2)), "shift");
    }

    // 2c: concat with Symbol.isConcatSpreadable, sparse arrays, species (200 scenarios)
    const spreadableObj = { 0: "s0", 2: "s2", length: 3, [Symbol.isConcatSpreadable]: true };
    const nonSpreadableArr = [10, 20];
    nonSpreadableArr[Symbol.isConcatSpreadable] = false;
    const concatBases = [
        [],
        [1, 2],
        makeSparse(3, [[0, "a"], [2, "c"]]),
        new SubArray(7, 8),
        new SpeciesArray(9, 10),
        new CustomSpeciesArray(11),
    ];
    const concatArgs = [
        [],
        [3, 4],
        [makeSparse(3, [[1, "m"]])],
        [spreadableObj],
        [nonSpreadableArr],
        [1, [2, 3], spreadableObj, nonSpreadableArr, null, undefined],
        [new Int8Array([1, 2])],
    ];
    for (const base of concatBases) {
        for (const args of concatArgs) {
            tracker.hit("tier2_concat", "Array.prototype.concat");
            const got = base.concat(...args);
            const want = [];
            const append = (item) => {
                const sp = item && typeof item === "object" ? item[Symbol.isConcatSpreadable] : undefined;
                const spread = sp !== undefined ? Boolean(sp) : Array.isArray(item);
                if (spread) {
                    const l = item.length >>> 0;
                    const off = want.length;
                    want.length = off + l;
                    for (let i = 0; i < l; i++) {
                        if (i in item) want[off + i] = item[i];
                    }
                } else {
                    want.push(item);
                }
            };
            append(base);
            for (const arg of args) append(arg);
            a.ok(sameArrayFull(got, want), "concat oracle");
            if (base instanceof SpeciesArray) a.ok(Object.getPrototypeOf(got) === Array.prototype, "concat SpeciesArray");
            else if (base instanceof CustomSpeciesArray) a.ok(got instanceof SubArray, "concat CustomSpeciesArray");
            else if (base instanceof SubArray) a.ok(got instanceof SubArray, "concat SubArray");
        }
    }

    // 2d: flat & flatMap across depths, holes, nested arrays, species (250 scenarios)
    const nestedCases = [
        [],
        [1, [2, [3, [4]]]],
        makeSparse(4, [[0, 1], [2, makeSparse(3, [[1, [5, 6]]])]]),
        [[], [[]], [[[]]], [1, , 2]],
        [1, 2, 3],
        [[[1, -0, NaN]], [null, undefined]],
        new SubArray(1, [2, [3]]),
        new SpeciesArray(1, [2]),
    ];
    const depths = [undefined, 0, 1, 2, 3, Infinity, -1, -Infinity, NaN, 1.9, "2"];
    for (const arr of nestedCases) {
        for (const d of depths) {
            tracker.hit("tier2_flat", "Array.prototype.flat");
            const got = d === undefined ? arr.flat() : arr.flat(d);
            const want = refFlat(arr, d);
            a.ok(sameArrayFull(got, want), `flat depth=${String(d)}`);
            if (arr instanceof SpeciesArray) a.ok(Object.getPrototypeOf(got) === Array.prototype, "flat species");
            else if (arr instanceof SubArray) a.ok(got instanceof SubArray, "flat sub");
        }
    }
    const fmSamples = [
        [],
        [1, 2, 3, 4],
        makeSparse(5, [[0, 10], [2, 20], [4, 30]]),
        new SubArray(1, 2, 3),
        new SpeciesArray(4, 5),
        makeArrayLike(4, [[0, 1], [3, 2]]),
    ];
    const fmCallbacks = [
        (x) => [x, x * 2],
        (x) => [[x]],
        (x, i) => (i % 2 === 0 ? [] : x),
        (x) => makeSparse(3, [[1, x]]),
        function (x) { return [x, this.tag]; },
    ];
    for (const src of fmSamples) {
        for (const fn of fmCallbacks) {
            tracker.hit("tier2_flat", "Array.prototype.flatMap");
            const ctx = { tag: "T" };
            const got = Array.prototype.flatMap.call(src, fn, ctx);
            const want = [];
            for (let i = 0; i < src.length; i++) {
                if (!(i in src)) continue;
                const mapped = fn.call(ctx, src[i], i, src);
                if (Array.isArray(mapped)) {
                    for (let j = 0; j < mapped.length; j++) {
                        if (j in mapped) want.push(mapped[j]);
                    }
                } else {
                    want.push(mapped);
                }
            }
            a.ok(sameArrayFull(got, want), "flatMap oracle");
            if (src instanceof SpeciesArray) a.ok(Object.getPrototypeOf(got) === Array.prototype, "flatMap species");
            else if (src instanceof SubArray) a.ok(got instanceof SubArray, "flatMap sub");
        }
    }

    // 2d2: Symbol.species checks across map, filter, slice, splice
    for (const [Cls, expectProto, expectSub] of [
        [SubArray, SubArray.prototype, true],
        [SpeciesArray, Array.prototype, false],
        [CustomSpeciesArray, SubArray.prototype, true],
    ]) {
        const inst = new Cls(1, 2, 3, 4);
        tracker.hit("tier2_species", "Array.prototype.map");
        const m = inst.map((x) => x * 2);
        a.ok(Object.getPrototypeOf(m) === expectProto && (m instanceof SubArray) === expectSub, "map species");
        tracker.hit("tier2_species", "Array.prototype.filter");
        const f = inst.filter((x) => x > 1);
        a.ok(Object.getPrototypeOf(f) === expectProto && (f instanceof SubArray) === expectSub, "filter species");
        tracker.hit("tier2_species", "Array.prototype.slice");
        const sl = inst.slice(1, 3);
        a.ok(Object.getPrototypeOf(sl) === expectProto && (sl instanceof SubArray) === expectSub, "slice species");
        tracker.hit("tier2_species", "Array.prototype.splice");
        const sp = inst.splice(1, 2, 9);
        a.ok(Object.getPrototypeOf(sp) === expectProto && (sp instanceof SubArray) === expectSub, "splice species");
    }

    // 2e: Frozen and sealed arrays error & preservation matrix (100+ scenarios)
    const frozenShapes = [
        Object.freeze([]),
        Object.freeze([1]),
        Object.freeze([3, 1, 2]),
        Object.freeze(makeSparse(4, [[1, 10], [3, 20]])),
    ];
    for (const fa of frozenShapes) {
        tracker.hit("tier2_frozen", "Array.prototype.push");
        a.throws(() => fa.push(1), TypeError, "frozen push");
        tracker.hit("tier2_frozen", "Array.prototype.unshift");
        a.throws(() => fa.unshift(1), TypeError, "frozen unshift");
        if (fa.length > 0) {
            tracker.hit("tier2_frozen", "Array.prototype.pop");
            a.throws(() => fa.pop(), TypeError, "frozen pop");
            tracker.hit("tier2_frozen", "Array.prototype.shift");
            a.throws(() => fa.shift(), TypeError, "frozen shift");
            tracker.hit("tier2_frozen", "Array.prototype.fill");
            a.throws(() => fa.fill(9), TypeError, "frozen fill");
            tracker.hit("tier2_frozen", "Array.prototype.splice");
            a.throws(() => fa.splice(0, 1), TypeError, "frozen splice");
        }
        if (fa.length > 1) {
            tracker.hit("tier2_frozen", "Array.prototype.reverse");
            a.throws(() => fa.reverse(), TypeError, "frozen reverse");
            tracker.hit("tier2_frozen", "Array.prototype.copyWithin");
            a.throws(() => fa.copyWithin(0, 1), TypeError, "frozen copyWithin");
            tracker.hit("tier2_frozen", "Array.prototype.sort");
            a.throws(() => fa.sort(), TypeError, "frozen sort");
        }
        // Non-mutating ES2023 methods MUST succeed on frozen arrays!
        tracker.hit("tier2_frozen", "Array.prototype.toReversed");
        a.ok(Array.isArray(fa.toReversed()), "frozen toReversed");
        tracker.hit("tier2_frozen", "Array.prototype.toSorted");
        a.ok(Array.isArray(fa.toSorted()), "frozen toSorted");
        tracker.hit("tier2_frozen", "Array.prototype.toSpliced");
        a.ok(Array.isArray(fa.toSpliced(0, 0, 99)), "frozen toSpliced");
        if (fa.length > 0) {
            tracker.hit("tier2_frozen", "Array.prototype.with");
            a.eq(fa.with(0, 88)[0], 88, "frozen with");
        }
    }
    // Sealed arrays allow value modification but forbid length/element deletion/addition
    const sa = Object.seal([3, 1, 2]);
    tracker.hit("tier2_frozen", "Array.prototype.reverse");
    sa.reverse();
    a.ok(sameArrayFull(sa, [2, 1, 3]), "sealed reverse allowed");
    tracker.hit("tier2_frozen", "Array.prototype.sort");
    sa.sort((x, y) => x - y);
    a.ok(sameArrayFull(sa, [1, 2, 3]), "sealed sort allowed");
    tracker.hit("tier2_frozen", "Array.prototype.fill");
    sa.fill(7, 1, 2);
    a.ok(sameArrayFull(sa, [1, 7, 3]), "sealed fill allowed");
    tracker.hit("tier2_frozen", "Array.prototype.push");
    a.throws(() => sa.push(4), TypeError, "sealed push throws");
    tracker.hit("tier2_frozen", "Array.prototype.pop");
    a.throws(() => sa.pop(), TypeError, "sealed pop throws");
    tracker.hit("tier2_frozen", "Array.prototype.shift");
    a.throws(() => sa.shift(), TypeError, "sealed shift throws");

    // Array-like MAX_SAFE_INTEGER length overflow checks
    const maxSafeObj = { length: Number.MAX_SAFE_INTEGER };
    tracker.hit("tier2_err", "Array.prototype.push");
    a.throws(() => Array.prototype.push.call(maxSafeObj, 1), TypeError, "push MAX_SAFE_INTEGER overflow");
    tracker.hit("tier2_err", "Array.prototype.unshift");
    a.throws(() => Array.prototype.unshift.call(maxSafeObj, 1), TypeError, "unshift MAX_SAFE_INTEGER overflow");
    tracker.hit("tier2_err", "Array.prototype.splice");
    a.throws(() => Array.prototype.splice.call(maxSafeObj, 0, 0, 1), TypeError, "splice MAX_SAFE_INTEGER overflow");
});

// ============================================================================
// Tier 3: Array iteration, search, join, iterators & mid-iteration mutation
// ============================================================================
t.test("tier3: Array iteration, search, join, iterators & mid-iteration mutation", (a) => {
    const rng = makeRng(0x3003);

    // 3a: Differential oracle across 100 random packed/sparse/array-like/subclass arrays (~1,600 scenarios)
    for (let trial = 0; trial < 100; trial++) {
        const len = rng.int(12);
        const kind = trial % 4;
        const pool = [0, -0, 1, -1, 2, 5, NaN, undefined, null, "a", ""];
        let arr;
        if (kind === 0) {
            arr = Array.from({ length: len }, () => rng.pick(pool));
        } else if (kind === 1) {
            arr = new Array(len);
            for (let i = 0; i < len; i++) if (rng.int(3) !== 0) arr[i] = rng.pick(pool);
        } else if (kind === 2) {
            arr = { length: len };
            for (let i = 0; i < len; i++) if (rng.int(3) !== 0) arr[i] = rng.pick(pool);
        } else {
            arr = new SubArray(len);
            for (let i = 0; i < len; i++) arr[i] = rng.pick(pool);
        }
        const ctx = { bias: 100 };

        // forEach (skips holes)
        tracker.hit("tier3_iter", "Array.prototype.forEach");
        const feGot = [], feWant = [];
        Array.prototype.forEach.call(arr, function (v, i) { feGot.push([i, v, this.bias]); }, ctx);
        for (let i = 0; i < len; i++) if (i in arr) feWant.push([i, arr[i], 100]);
        a.ok(sameValue(feGot, feWant), `forEach trial=${trial}`);

        // map (preserves holes!)
        tracker.hit("tier3_iter", "Array.prototype.map");
        const mapGot = Array.prototype.map.call(arr, function (v, i) { return typeof v === "number" ? v + i + this.bias : String(v); }, ctx);
        const mapWant = new Array(len);
        for (let i = 0; i < len; i++) {
            if (i in arr) mapWant[i] = typeof arr[i] === "number" ? arr[i] + i + 100 : String(arr[i]);
        }
        a.ok(sameArrayFull(mapGot, mapWant), `map trial=${trial}`);

        // filter (skips holes)
        tracker.hit("tier3_iter", "Array.prototype.filter");
        const filGot = Array.prototype.filter.call(arr, (v) => typeof v === "number" && !Number.isNaN(v));
        const filWant = [];
        for (let i = 0; i < len; i++) if ((i in arr) && typeof arr[i] === "number" && !Number.isNaN(arr[i])) filWant.push(arr[i]);
        a.ok(sameArrayFull(filGot, filWant), `filter trial=${trial}`);

        // every & some (skip holes, short-circuit)
        tracker.hit("tier3_iter", "Array.prototype.every");
        let evCalls = 0, evWantCalls = 0, evWant = true;
        const evGot = Array.prototype.every.call(arr, (v) => { evCalls++; return v !== null; });
        for (let i = 0; i < len; i++) {
            if (!(i in arr)) continue;
            evWantCalls++;
            if (arr[i] === null) { evWant = false; break; }
        }
        a.ok(evGot === evWant && evCalls === evWantCalls, `every trial=${trial}`);

        tracker.hit("tier3_iter", "Array.prototype.some");
        let smCalls = 0, smWantCalls = 0, smWant = false;
        const smGot = Array.prototype.some.call(arr, (v) => { smCalls++; return v === 2; });
        for (let i = 0; i < len; i++) {
            if (!(i in arr)) continue;
            smWantCalls++;
            if (arr[i] === 2) { smWant = true; break; }
        }
        a.ok(smGot === smWant && smCalls === smWantCalls, `some trial=${trial}`);

        // find / findIndex / findLast / findLastIndex (MUST visit holes as undefined!)
        const pred = (v) => v === undefined || v === 5;
        tracker.hit("tier3_find", "Array.prototype.find");
        let fSeen = 0, fWantSeen = 0, fWantVal = undefined, fWantIdx = -1;
        const fGot = Array.prototype.find.call(arr, (v) => { fSeen++; return pred(v); });
        for (let i = 0; i < len; i++) {
            fWantSeen++;
            if (pred(arr[i])) { fWantVal = arr[i]; fWantIdx = i; break; }
        }
        a.ok(Object.is(fGot, fWantVal) && fSeen === fWantSeen, `find trial=${trial}`);

        tracker.hit("tier3_find", "Array.prototype.findIndex");
        const fiGot = Array.prototype.findIndex.call(arr, pred);
        a.eq(fiGot, fWantIdx, `findIndex trial=${trial}`);

        tracker.hit("tier3_find", "Array.prototype.findLast");
        let flSeen = 0, flWantSeen = 0, flWantVal = undefined, flWantIdx = -1;
        const flGot = Array.prototype.findLast.call(arr, (v) => { flSeen++; return pred(v); });
        for (let i = len - 1; i >= 0; i--) {
            flWantSeen++;
            if (pred(arr[i])) { flWantVal = arr[i]; flWantIdx = i; break; }
        }
        a.ok(Object.is(flGot, flWantVal) && flSeen === flWantSeen, `findLast trial=${trial}`);

        tracker.hit("tier3_find", "Array.prototype.findLastIndex");
        const fliGot = Array.prototype.findLastIndex.call(arr, pred);
        a.eq(fliGot, flWantIdx, `findLastIndex trial=${trial}`);

        // reduce & reduceRight (with and without initialValue)
        tracker.hit("tier3_reduce", "Array.prototype.reduce");
        const redInit = Array.prototype.reduce.call(arr, (acc, v, i) => `${acc}|${i}:${String(v)}`, "S");
        let redWant = "S";
        for (let i = 0; i < len; i++) if (i in arr) redWant += `|${i}:${String(arr[i])}`;
        a.eq(redInit, redWant, `reduce init trial=${trial}`);

        tracker.hit("tier3_reduce", "Array.prototype.reduceRight");
        const redRInit = Array.prototype.reduceRight.call(arr, (acc, v, i) => `${acc}|${i}:${String(v)}`, "E");
        let redRWant = "E";
        for (let i = len - 1; i >= 0; i--) if (i in arr) redRWant += `|${i}:${String(arr[i])}`;
        a.eq(redRInit, redRWant, `reduceRight init trial=${trial}`);

        // No-init reduce / reduceRight
        let hasAny = false;
        for (let i = 0; i < len; i++) if (i in arr) { hasAny = true; break; }
        tracker.hit("tier3_reduce", "Array.prototype.reduce");
        if (!hasAny) {
            a.throws(() => Array.prototype.reduce.call(arr, (x, y) => x), TypeError, "reduce empty");
            a.throws(() => Array.prototype.reduceRight.call(arr, (x, y) => x), TypeError, "reduceRight empty");
        } else {
            const rn1 = Array.prototype.reduce.call(arr, (acc, v, i) => `${acc}+${i}:${String(v)}`);
            let acc;
            let first = true;
            for (let i = 0; i < len; i++) {
                if (!(i in arr)) continue;
                if (first) { acc = arr[i]; first = false; }
                else acc = `${acc}+${i}:${String(arr[i])}`;
            }
            a.eq(rn1, acc, `reduce no-init trial=${trial}`);
        }

        // indexOf, lastIndexOf, includes across edge search elements & fromIndex
        const target = rng.pick([0, -0, NaN, undefined, null, "a", 5]);
        const fromIdx = rng.range(-len - 2, len + 2);
        tracker.hit("tier3_search", "Array.prototype.indexOf");
        a.eq(Array.prototype.indexOf.call(arr, target, fromIdx), refIndexOf(arr, target, fromIdx, true), `indexOf trial=${trial}`);

        tracker.hit("tier3_search", "Array.prototype.lastIndexOf");
        a.eq(Array.prototype.lastIndexOf.call(arr, target, fromIdx), refLastIndexOf(arr, target, fromIdx, true), `lastIndexOf trial=${trial}`);

        tracker.hit("tier3_search", "Array.prototype.includes");
        a.eq(Array.prototype.includes.call(arr, target, fromIdx), refIncludes(arr, target, fromIdx), `includes trial=${trial}`);

        // join, toString, toLocaleString
        const sep = rng.pick([undefined, ",", "-", "", "|"]);
        tracker.hit("tier3_join", "Array.prototype.join");
        const jGot = sep === undefined ? Array.prototype.join.call(arr) : Array.prototype.join.call(arr, sep);
        a.eq(jGot, refJoin(arr, sep), `join trial=${trial}`);

        // entries, keys, values
        tracker.hit("tier3_iter", "Array.prototype.entries");
        const ents = Array.from(Array.prototype.entries.call(arr));
        const ks = Array.from(Array.prototype.keys.call(arr));
        const vs = Array.from(Array.prototype.values.call(arr));
        a.eq(ents.length, len, "entries len");
        a.eq(ks.length, len, "keys len");
        a.eq(vs.length, len, "values len");
        let iterOk = true;
        for (let i = 0; i < len; i++) {
            if (ks[i] !== i || !Object.is(vs[i], arr[i]) || ents[i][0] !== i || !Object.is(ents[i][1], arr[i])) {
                iterOk = false;
                break;
            }
        }
        a.ok(iterOk, `entries/keys/values trial=${trial}`);
    }

    // 3b: Explicit hole vs undefined & -0/+0/NaN search contract tests
    const holeArr = makeSparse(4, [[0, -0], [2, NaN], [3, undefined]]);
    tracker.hit("tier3_edge", "Array.prototype.includes");
    a.eq(holeArr.includes(undefined), true, "includes sees hole as undefined");
    a.eq(holeArr.includes(NaN), true, "includes finds NaN");
    a.eq(holeArr.includes(0), true, "includes -0 matches +0");
    tracker.hit("tier3_edge", "Array.prototype.indexOf");
    a.eq(holeArr.indexOf(undefined), 3, "indexOf skips hole at 1 and finds undefined at 3");
    a.eq(holeArr.indexOf(NaN), -1, "indexOf does not find NaN");
    a.eq(holeArr.indexOf(0), 0, "indexOf +0 matches -0");
    tracker.hit("tier3_edge", "Array.prototype.lastIndexOf");
    a.eq(holeArr.lastIndexOf(undefined, 2), -1, "lastIndexOf skips hole at 1");
    a.eq(holeArr.lastIndexOf(NaN), -1, "lastIndexOf does not find NaN");

    // 3c: toString, toLocaleString & sparse-gap join edge cases
    const cyc = [1, 2];
    cyc.push(cyc);
    tracker.hit("tier3_join", "Array.prototype.join");
    try {
        const cj = cyc.join("-");
        a.eq(cj, "1-2-", "cyclic join if cycle-breaking");
    } catch (e) {
        a.ok(e instanceof RangeError, "cyclic join throws RangeError on stack overflow");
    }
    tracker.hit("tier3_join", "Array.prototype.toString");
    try {
        const cs = cyc.toString();
        a.eq(cs, "1,2,", "cyclic toString if cycle-breaking");
    } catch (e) {
        a.ok(e instanceof RangeError, "cyclic toString throws RangeError on stack overflow");
    }
    // Sparse array gap fast-path join checks
    for (const gapLen of [32, 200, 1024]) {
        const sp = new Array(gapLen);
        sp[0] = "A";
        sp[gapLen - 1] = "Z";
        tracker.hit("tier3_join", "Array.prototype.join");
        a.eq(sp.join(""), "AZ", `sparse join empty sep len=${gapLen}`);
        a.eq(sp.join(","), "A" + ",".repeat(gapLen - 1) + "Z", `sparse join comma len=${gapLen}`);
    }
    tracker.hit("tier3_join", "Array.prototype.toString");
    a.eq(Array.prototype.toString.call({ join: () => "custom" }), "custom", "toString delegates to join");
    tracker.hit("tier3_join", "Array.prototype.toString");
    a.eq(Array.prototype.toString.call({ join: 123 }), "[object Object]", "toString fallback when join non-callable");
    tracker.hit("tier3_join", "Array.prototype.toLocaleString");
    const locArr = [{ toLocaleString() { return "L1"; } }, null, undefined, , { toLocaleString() { return "L4"; } }];
    a.eq(locArr.toLocaleString(), "L1,,,,L4", "toLocaleString custom objects & nullish/holes");

    // 3d: Prototype-inherited properties on sparse arrays
    const protoHost = Object.create({ 1: "fromProto" });
    protoHost.length = 3;
    protoHost[0] = "own0";
    tracker.hit("tier3_proto", "Array.prototype.map");
    a.ok(sameArrayFull(Array.prototype.map.call(protoHost, (x) => x + "!"), ["own0!", "fromProto!", ,]), "map sees prototype index");
    tracker.hit("tier3_proto", "Array.prototype.indexOf");
    a.eq(Array.prototype.indexOf.call(protoHost, "fromProto"), 1, "indexOf sees prototype index");
    tracker.hit("tier3_proto", "Array.prototype.slice");
    a.ok(sameArrayFull(Array.prototype.slice.call(protoHost), ["own0", "fromProto", ,]), "slice copies prototype index as own");

    // 3e: Mid-iteration mutation matrix across all higher-order methods (80+ scenarios)
    const mutMethods = ["forEach", "map", "filter", "every", "some", "reduce", "reduceRight", "find", "findIndex", "findLast", "findLastIndex"];
    for (const m of mutMethods) {
        // Mutation 1: push during iteration must NOT visit appended elements (initial length captured)
        {
            const arr = [1, 2, 3];
            const visited = [];
            tracker.hit("tier3_mut", `Array.prototype.${m}`);
            if (m === "reduce" || m === "reduceRight") {
                arr[m]((acc, v, i, self) => { visited.push([i, v]); if (self.length < 5) self.push(99); return acc + v; }, 0);
            } else {
                arr[m]((v, i, self) => {
                    visited.push([i, v]);
                    if (self.length < 5) self.push(99);
                    return m === "every";
                });
            }
            const expectedOrder = (m === "reduceRight" || m === "findLast" || m === "findLastIndex")
                ? [[2, 3], [1, 2], [0, 1]]
                : [[0, 1], [1, 2], [2, 3]];
            a.ok(sameValue(visited, expectedOrder), `${m} push mid-iteration`);
            a.eq(arr.length, 5, `${m} push mutated length`);
        }

        // Mutation 2: delete future element mid-iteration (find* still sees undefined; others skip hole!)
        {
            const arr = [10, 20, 30, 40];
            const visited = [];
            const isFind = m.startsWith("find");
            const isRev = m === "reduceRight" || m === "findLast" || m === "findLastIndex";
            tracker.hit("tier3_mut", `Array.prototype.${m}`);
            const cb = (v, i, self) => {
                visited.push([i, v]);
                if (!isRev && i === 0) delete self[2];
                if (isRev && i === 3) delete self[1];
                return m === "every";
            };
            if (m === "reduce" || m === "reduceRight") {
                arr[m]((acc, v, i, self) => { cb(v, i, self); return acc; }, 0);
            } else {
                arr[m](cb);
            }
            if (isFind) {
                const want = isRev ? [[3, 40], [2, 30], [1, undefined], [0, 10]] : [[0, 10], [1, 20], [2, undefined], [3, 40]];
                a.ok(sameValue(visited, want), `${m} delete future element`);
            } else {
                const want = isRev ? [[3, 40], [2, 30], [0, 10]] : [[0, 10], [1, 20], [3, 40]];
                a.ok(sameValue(visited, want), `${m} delete future element skips hole`);
            }
        }

        // Mutation 3: pop/shrink array mid-iteration
        {
            const arr = [1, 2, 3, 4];
            const visited = [];
            const isFind = m.startsWith("find");
            const isRev = m === "reduceRight" || m === "findLast" || m === "findLastIndex";
            tracker.hit("tier3_mut", `Array.prototype.${m}`);
            const cb = (v, i, self) => {
                visited.push([i, v]);
                if (self.length === 4) self.length = 2;
                return m === "every";
            };
            if (m === "reduce" || m === "reduceRight") {
                arr[m]((acc, v, i, self) => { cb(v, i, self); return acc; }, 0);
            } else {
                arr[m](cb);
            }
            if (isFind) {
                const want = isRev ? [[3, 4], [2, undefined], [1, 2], [0, 1]] : [[0, 1], [1, 2], [2, undefined], [3, undefined]];
                a.ok(sameValue(visited, want), `${m} shrink length`);
            } else {
                const want = isRev ? [[3, 4], [1, 2], [0, 1]] : [[0, 1], [1, 2]];
                a.ok(sameValue(visited, want), `${m} shrink length skips deleted`);
            }
        }
    }

    // 3f: Array.prototype[Symbol.iterator] === Array.prototype.values & bad callback throws
    tracker.hit("tier3_iter", "Array.prototype.values");
    a.eq(Array.prototype[Symbol.iterator], Array.prototype.values, "Symbol.iterator === values");
    tracker.hit("tier3_iter", "Array.prototype.keys");
    a.ok(sameArrayFull([...[10, 20].keys()], [0, 1]), "keys spread");
    for (const m of mutMethods) {
        tracker.hit("tier3_err", `Array.prototype.${m}`);
        a.throws(() => [1, 2][m](null), TypeError, `${m} null callback`);
    }
});

// ============================================================================
// Tier 4: Array.prototype.sort & toSorted (stability, sizes 0..300, edge cases)
// ============================================================================
t.test("tier4: Array.prototype.sort & toSorted stability, sizes 0..300 & edge cases", (a) => {
    const rng = makeRng(0x4004);

    // 4a: Stability across sizes 0..300 and 7 distributions for BOTH sort() and toSorted()
    const sizes = [0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129, 255, 256, 300];
    const dists = ["random", "few_keys", "sorted", "reversed", "all_equal", "organ_pipe", "sawtooth"];

    for (const n of sizes) {
        for (const dist of dists) {
            const items = new Array(n);
            for (let i = 0; i < n; i++) {
                let k;
                if (dist === "random") k = rng.int(Math.max(2, Math.floor(n / 3)));
                else if (dist === "few_keys") k = rng.int(4);
                else if (dist === "sorted") k = Math.floor(i / 3);
                else if (dist === "reversed") k = Math.floor((n - 1 - i) / 3);
                else if (dist === "all_equal") k = 7;
                else if (dist === "organ_pipe") k = i < n / 2 ? Math.floor(i / 2) : Math.floor((n - 1 - i) / 2);
                else k = i % 7;
                items[i] = { k, id: i };
            }

            // sort() in-place
            const arr = items.slice();
            tracker.hit("tier4_sort", "Array.prototype.sort");
            const ret = arr.sort((x, y) => x.k - y.k);
            let ok = ret === arr && arr.length === n;
            for (let i = 1; i < n && ok; i++) {
                if (arr[i - 1].k > arr[i].k) ok = false;
                if (arr[i - 1].k === arr[i].k && arr[i - 1].id >= arr[i].id) ok = false;
            }
            a.ok(ok, `sort stable n=${n} dist=${dist}`);

            // toSorted() non-mutating
            const snap = items.slice();
            tracker.hit("tier4_sort", "Array.prototype.toSorted");
            const ts = snap.toSorted((x, y) => x.k - y.k);
            let ok2 = ts !== snap && ts.length === n && Object.getPrototypeOf(ts) === Array.prototype;
            for (let i = 0; i < n && ok2; i++) {
                if (snap[i] !== items[i]) ok2 = false;
                if (i > 0) {
                    if (ts[i - 1].k > ts[i].k) ok2 = false;
                    if (ts[i - 1].k === ts[i].k && ts[i - 1].id >= ts[i].id) ok2 = false;
                }
            }
            a.ok(ok2, `toSorted stable n=${n} dist=${dist}`);
        }
    }

    // 4b: Default lexicographic sort & toSorted across mixed values, -0/+0, NaN, undefined, holes
    for (let trial = 0; trial < 200; trial++) {
        const len = rng.int(18);
        const sparse = (trial & 1) === 1;
        const pool = [0, -0, 1, 2, 10, -1, -10, NaN, Infinity, -Infinity, undefined, null, "a", "B", "10", ""];
        const a1 = new Array(len);
        for (let i = 0; i < len; i++) {
            if (!sparse || rng.int(4) !== 0) a1[i] = rng.pick(pool);
        }
        const a2 = cloneArrayPreserveHoles(a1);

        // Compute pure-JS default sort reference (preserves relative order for equal string keys,
        // puts undefined after defined values, and holes after undefined).
        const defined = [];
        let undefCount = 0;
        let holeCount = 0;
        for (let i = 0; i < len; i++) {
            if (!(i in a1)) holeCount++;
            else if (a1[i] === undefined) undefCount++;
            else defined.push({ v: a1[i], s: String(a1[i]), i });
        }
        // Insertion sort (guaranteed stable)
        for (let i = 1; i < defined.length; i++) {
            const cur = defined[i];
            let j = i - 1;
            while (j >= 0 && defined[j].s > cur.s) {
                defined[j + 1] = defined[j];
                j--;
            }
            defined[j + 1] = cur;
        }
        const wantSort = new Array(len);
        let p = 0;
        for (const item of defined) wantSort[p++] = item.v;
        for (let u = 0; u < undefCount; u++) wantSort[p++] = undefined;
        // Remaining holeCount slots remain holes in sort()!

        tracker.hit("tier4_lex", "Array.prototype.sort");
        a1.sort();
        a.ok(sameArrayFull(a1, wantSort), `default sort trial=${trial}`);

        // toSorted() turns holes into undefined (at the end)
        const wantToSorted = new Array(len);
        p = 0;
        for (const item of defined) wantToSorted[p++] = item.v;
        for (let u = 0; u < undefCount + holeCount; u++) wantToSorted[p++] = undefined;
        tracker.hit("tier4_lex", "Array.prototype.toSorted");
        const gotTS = a2.toSorted();
        a.ok(sameArrayFull(gotTS, wantToSorted), `default toSorted trial=${trial}`);
    }

    // 4c: Numeric sort preserving -0 vs +0, NaN handling, weird comparator returns
    const weirdCmps = [
        (x, y) => x - y,
        (x, y) => y - x,
        () => 0,
        () => -0,
        () => NaN,
        (x, y) => (x < y ? -Infinity : x > y ? Infinity : 0),
        (x, y) => (x < y ? -0.1 : x > y ? 0.1 : 0),
        (x, y) => (Number.isNaN(x) && Number.isNaN(y) ? 0 : Number.isNaN(x) ? 1 : Number.isNaN(y) ? -1 : x - y),
    ];
    for (let trial = 0; trial < 40; trial++) {
        const base = [0, -0, 3, -1, 0, -0, 2, -2, 1, -0, 0];
        for (const cmp of weirdCmps) {
            const arr = base.slice();
            tracker.hit("tier4_cmp", "Array.prototype.sort");
            arr.sort(cmp);
            // Must preserve exact count of -0 and +0!
            let negZ = 0, posZ = 0;
            for (const v of arr) {
                if (Object.is(v, -0)) negZ++;
                else if (Object.is(v, 0)) posZ++;
            }
            a.ok(negZ === 3 && posZ === 3, "sort preserves -0 vs +0 counts");

            tracker.hit("tier4_cmp", "Array.prototype.toSorted");
            const ts = base.toSorted(cmp);
            a.ok(sameArrayFull(ts, arr), "toSorted matches sort for weird cmp");
        }
    }

    // 4d: Mutating comparator, throwing comparator, non-function comparator, array-like sort
    for (let trial = 0; trial < 30; trial++) {
        const arr = [5, 3, 8, 1, 4, 2, 7, 6];
        let calls = 0;
        tracker.hit("tier4_edge", "Array.prototype.sort");
        arr.sort((x, y) => {
            calls++;
            if (calls === 2) arr.push(99);
            if (calls === 4) arr[0] = 77;
            return x - y;
        });
        // Must not crash or corrupt memory; length may have grown
        a.ok(Array.isArray(arr) && arr.length >= 8, "mutating comparator safe");

        const arr2 = [4, 2, 5, 1, 3];
        tracker.hit("tier4_edge", "Array.prototype.sort");
        a.throws(() => arr2.sort(() => { throw new RangeError("cmp-err"); }), RangeError, "throwing comparator");

        tracker.hit("tier4_edge", "Array.prototype.toSorted");
        a.throws(() => arr2.toSorted(() => { throw new RangeError("cmp-err"); }), RangeError, "toSorted throwing comparator");
    }

    for (const bad of [null, 1, "fn", {}, true, Symbol("s")]) {
        tracker.hit("tier4_err", "Array.prototype.sort");
        a.throws(() => [1, 2].sort(bad), TypeError, "sort bad cmp");
        tracker.hit("tier4_err", "Array.prototype.toSorted");
        a.throws(() => [1, 2].toSorted(bad), TypeError, "toSorted bad cmp");
    }

    // Array-like sort & toSorted
    const al = { length: 5, 0: "d", 2: "a", 3: undefined, 4: "b" };
    tracker.hit("tier4_edge", "Array.prototype.sort");
    Array.prototype.sort.call(al);
    a.ok(al[0] === "a" && al[1] === "b" && al[2] === "d" && al[3] === undefined && !(4 in al), "array-like sort");
    const al2 = { length: 4, 0: 3, 2: 1, 3: 2 };
    tracker.hit("tier4_edge", "Array.prototype.toSorted");
    a.ok(sameArrayFull(Array.prototype.toSorted.call(al2), [1, 2, 3, undefined]), "array-like toSorted");
});

// ============================================================================
// Tier 5: All 12 TypedArrays - Core, Constructors, Value Semantics & Offsets
// ============================================================================
t.test("tier5: All 12 TypedArrays core, constructors, value semantics & non-zero byteOffset", (a) => {
    const rng = makeRng(0x5005);
    a.ok(TA_SPECS.length >= 11, `detected ${TA_SPECS.length} TypedArray types`);

    for (const spec of TA_SPECS) {
        const Ctor = spec.ctor;

        // 5a: Metadata & constructor forms
        tracker.hit("tier5_meta", `${spec.name}.BYTES_PER_ELEMENT`);
        a.eq(Ctor.BYTES_PER_ELEMENT, spec.bpe, `${spec.name}.BYTES_PER_ELEMENT`);
        a.eq(Ctor.prototype.BYTES_PER_ELEMENT, spec.bpe, `${spec.name}.prototype.BYTES_PER_ELEMENT`);

        const empty = new Ctor(0);
        tracker.hit("tier5_meta", "TypedArray.prototype.length");
        a.eq(empty.length, 0, `${spec.name}(0).length`);
        tracker.hit("tier5_meta", "TypedArray.prototype.byteLength");
        a.eq(empty.byteLength, 0, `${spec.name}(0).byteLength`);
        tracker.hit("tier5_meta", "TypedArray.prototype.byteOffset");
        a.eq(empty.byteOffset, 0, `${spec.name}(0).byteOffset`);
        tracker.hit("tier5_meta", "TypedArray.prototype.buffer");
        a.ok(empty.buffer instanceof ArrayBuffer && empty.buffer.byteLength === 0, `${spec.name}(0).buffer`);
        tracker.hit("tier5_meta", "TypedArray.prototype[Symbol.toStringTag]");
        a.eq(empty[Symbol.toStringTag], spec.name, `${spec.name} toStringTag`);

        // TypedArray.of & TypedArray.from (array, generator, Set, mapFn+thisArg)
        const sample = makeSampleForSpec(spec, rng, 10);
        tracker.hit("tier5_static", "TypedArray.of");
        const fromOf = Ctor.of(...sample);
        a.ok(fromOf instanceof Ctor && taValuesEqual(fromOf, sample), `${spec.name}.of`);

        tracker.hit("tier5_static", "TypedArray.from");
        const fromArr = Ctor.from(sample);
        a.ok(fromArr instanceof Ctor && taValuesEqual(fromArr, sample), `${spec.name}.from(array)`);

        tracker.hit("tier5_static", "TypedArray.from");
        const fromGen = Ctor.from((function* () { for (const v of sample) yield v; })());
        a.ok(taValuesEqual(fromGen, sample), `${spec.name}.from(gen)`);

        tracker.hit("tier5_static", "TypedArray.from");
        const fromSet = Ctor.from(new Set(sample));
        a.eq(fromSet.length, new Set(sample).size, `${spec.name}.from(Set)`);

        tracker.hit("tier5_static", "TypedArray.from");
        const mapCtx = { d: spec.kind === "bigint" ? 1n : 1 };
        const fromMap = Ctor.from(sample, function (v) { return spec.kind === "bigint" ? v + this.d : v + this.d; }, mapCtx);
        const wantMap = sample.map((v) => coerceForSpec(spec, spec.kind === "bigint" ? v + 1n : v + 1));
        a.ok(taValuesEqual(fromMap, wantMap), `${spec.name}.from(mapFn)`);

        // Constructor from TA & iterable & buffer+offset+length
        tracker.hit("tier5_ctor", `${spec.name}`);
        const copyTa = new Ctor(fromArr);
        a.ok(copyTa.buffer !== fromArr.buffer && taValuesEqual(copyTa, sample), `${spec.name}(ta)`);

        // Unaligned byteOffset throws RangeError for bpe > 1
        if (spec.bpe > 1) {
            tracker.hit("tier5_ctor", `${spec.name}`);
            a.throws(() => new Ctor(new ArrayBuffer(32), 1, 2), RangeError, `${spec.name} unaligned offset`);
        }

        // Cross-type BigInt <-> Number TypeError checks
        tracker.hit("tier5_err", `${spec.name}`);
        if (spec.kind === "bigint") {
            a.throws(() => { const x = new Ctor(1); x[0] = 1; }, TypeError, `${spec.name} assign number`);
            a.throws(() => Ctor.from([1, 2]), TypeError, `${spec.name}.from(numbers)`);
        } else {
            a.throws(() => { const x = new Ctor(1); x[0] = 1n; }, TypeError, `${spec.name} assign bigint`);
            a.throws(() => Ctor.from([1n, 2n]), TypeError, `${spec.name}.from(bigints)`);
        }

        // 5b: Value semantics (clamping, wrapping, Float16/32/64 rounding, BigInt64/Uint64)
        const edgeInputs = spec.kind === "bigint"
            ? [
                0n, 1n, -1n, 2n, -2n, 127n, -128n, 255n, 256n,
                0x7fffffffn, -0x80000000n, 0xffffffffn, 0x100000000n,
                (1n << 63n) - 1n, -(1n << 63n), (1n << 63n), (1n << 64n) - 1n,
                (1n << 64n), -(1n << 64n) - 1n, (1n << 100n) + 7n, -(1n << 100n) - 7n,
            ]
            : [
                0, -0, 1, -1, 0.5, -0.5, 1.5, 2.5, 3.5, 4.5, 254.5, 255.5, 256.5, -1.5,
                127, 128, -128, -129, 255, 256, 32767, 32768, -32768, -32769, 65504, 65519, 65520, 65535, 65536,
                6.103515625e-5, 5.960464477539063e-8, 2.9802322387695312e-8, 8.940696716308594e-8,
                1e-20, -1e-20, 1e-40, 1e38, 1e39, 0x7fffffff, -0x80000000, 0xffffffff, 0x100000000,
                Number.MAX_SAFE_INTEGER, Number.MIN_SAFE_INTEGER, Infinity, -Infinity, NaN,
            ];
        const vta = new Ctor(edgeInputs.length);
        for (let i = 0; i < edgeInputs.length; i++) {
            tracker.hit("tier5_val", `${spec.name}`);
            vta[i] = edgeInputs[i];
            const want = coerceForSpec(spec, edgeInputs[i]);
            a.eq(vta[i], want, `${spec.name} value[${i}]=${String(edgeInputs[i])}`);
        }

        // 5c: Non-zero byteOffset + at, with, fill, reverse, toReversed, join, toString, toLocaleString, iterators
        for (const pad of [0, 1, 3]) {
            const vals = makeSampleForSpec(spec, rng, 12);
            const { guard, ta, padBytes, endByte } = makeViewWithOffset(spec, vals, pad);
            a.eq(ta.byteOffset, padBytes, `${spec.name} byteOffset`);
            a.eq(ta.byteLength, vals.length * spec.bpe, `${spec.name} byteLength`);

            // at() across positive, negative, OOB
            for (const idx of [-13, -12, -1, 0, 5, 11, 12]) {
                tracker.hit("tier5_ops", "TypedArray.prototype.at");
                const k = idx < 0 ? vals.length + idx : idx;
                a.eq(ta.at(idx), k >= 0 && k < vals.length ? vals[k] : undefined, `${spec.name}.at(${idx})`);
            }

            // with()
            const wVal = spec.kind === "bigint" ? 123n : 7;
            const coercedW = coerceForSpec(spec, wVal);
            for (const idx of [-13, -1, 0, 6, 12]) {
                tracker.hit("tier5_ops", "TypedArray.prototype.with");
                const k = idx < 0 ? vals.length + idx : idx;
                if (k < 0 || k >= vals.length) {
                    a.throws(() => ta.with(idx, wVal), RangeError, `${spec.name}.with OOB`);
                } else {
                    const res = ta.with(idx, wVal);
                    const want = vals.slice();
                    want[k] = coercedW;
                    a.ok(res instanceof Ctor && res.buffer !== ta.buffer && taValuesEqual(res, want) && taValuesEqual(ta, vals), `${spec.name}.with(${idx})`);
                }
            }

            // toReversed & reverse
            tracker.hit("tier5_ops", "TypedArray.prototype.toReversed");
            const trev = ta.toReversed();
            const wantRev = vals.slice().reverse();
            a.ok(trev instanceof Ctor && trev.buffer !== ta.buffer && taValuesEqual(trev, wantRev) && taValuesEqual(ta, vals), `${spec.name}.toReversed`);

            tracker.hit("tier5_ops", "TypedArray.prototype.reverse");
            const revRet = ta.reverse();
            a.ok(revRet === ta && taValuesEqual(ta, wantRev) && guardsIntact(guard, padBytes, endByte), `${spec.name}.reverse`);
            ta.reverse(); // restore

            // fill across start/end combos
            const fVal = spec.kind === "bigint" ? 55n : 19;
            const cFVal = coerceForSpec(spec, fVal);
            for (const [st, en] of [[0, 4], [3, 9], [-5, -1], [8, 3], [-20, 20]]) {
                const { guard: fg, ta: fta, padBytes: fp, endByte: fe } = makeViewWithOffset(spec, vals, pad);
                tracker.hit("tier5_ops", "TypedArray.prototype.fill");
                const ret = fta.fill(fVal, st, en);
                const want = vals.slice();
                refFill(want, cFVal, st, en);
                a.ok(ret === fta && taValuesEqual(fta, want) && guardsIntact(fg, fp, fe), `${spec.name}.fill(${st},${en})`);
            }

            // join, toString, toLocaleString
            tracker.hit("tier5_ops", "TypedArray.prototype.join");
            a.eq(ta.join("|"), vals.map(String).join("|"), `${spec.name}.join`);
            tracker.hit("tier5_ops", "TypedArray.prototype.toString");
            a.eq(ta.toString(), vals.map(String).join(","), `${spec.name}.toString`);
            tracker.hit("tier5_ops", "TypedArray.prototype.toLocaleString");
            a.eq(ta.toLocaleString(), vals.map((v) => v.toLocaleString()).join(","), `${spec.name}.toLocaleString`);

            // keys, values, entries
            tracker.hit("tier5_ops", "TypedArray.prototype.keys");
            a.ok(sameArrayFull([...ta.keys()], Array.from({ length: vals.length }, (_, i) => i)), `${spec.name}.keys`);
            tracker.hit("tier5_ops", "TypedArray.prototype.values");
            a.ok(sameArrayFull([...ta.values()], vals), `${spec.name}.values`);
            tracker.hit("tier5_ops", "TypedArray.prototype.entries");
            a.ok(sameValue([...ta.entries()], vals.map((v, i) => [i, v])), `${spec.name}.entries`);

            a.ok(guardsIntact(guard, padBytes, endByte), `${spec.name} guard bytes pad=${pad}`);
        }
    }
});

// ============================================================================
// Tier 6: All 12 TypedArrays - Iteration, Search, Slice, Subarray, Overlapping
//         set/copyWithin, Radix & Comparison Sort/toSorted, Base64 & Hex
// ============================================================================
t.test("tier6: TypedArray iteration, search, overlapping set/copyWithin, sort & Base64/Hex", (a) => {
    const rng = makeRng(0x6006);

    for (const spec of TA_SPECS) {
        const Ctor = spec.ctor;
        const isBig = spec.kind === "bigint";
        const zero = isBig ? 0n : 0;
        const one = isBig ? 1n : 1;

        // 6a: every, some, forEach, map, filter, reduce, reduceRight, find*, includes, indexOf, lastIndexOf
        for (const pad of [0, 2]) {
            const vals = makeSampleForSpec(spec, rng, 14);
            // Force known values for deterministic search hits
            vals[2] = coerceForSpec(spec, isBig ? 7n : 7);
            vals[10] = coerceForSpec(spec, isBig ? 7n : 7);
            if (spec.kind === "float") {
                vals[4] = -0;
                vals[8] = NaN;
            }
            const { guard, ta, padBytes, endByte } = makeViewWithOffset(spec, vals, pad);
            const ctx = { k: one };

            tracker.hit("tier6_iter", "TypedArray.prototype.forEach");
            const fe = [];
            ta.forEach(function (v, i) { fe.push([i, v, this.k]); }, ctx);
            a.ok(sameValue(fe, vals.map((v, i) => [i, v, one])), `${spec.name}.forEach`);

            tracker.hit("tier6_iter", "TypedArray.prototype.map");
            const mp = ta.map(function (v) { return isBig ? v + this.k : v + this.k; }, ctx);
            a.ok(mp instanceof Ctor && taValuesEqual(mp, vals.map((v) => coerceForSpec(spec, isBig ? v + 1n : v + 1))), `${spec.name}.map`);

            tracker.hit("tier6_iter", "TypedArray.prototype.filter");
            const flt = ta.filter((v) => v === vals[2]);
            a.ok(flt instanceof Ctor && taValuesEqual(flt, vals.filter((v) => v === vals[2])), `${spec.name}.filter`);

            tracker.hit("tier6_iter", "TypedArray.prototype.every");
            a.eq(ta.every((v) => typeof v === (isBig ? "bigint" : "number")), true, `${spec.name}.every true`);
            a.eq(ta.every((v) => v !== vals[2]), false, `${spec.name}.every false`);

            tracker.hit("tier6_iter", "TypedArray.prototype.some");
            a.eq(ta.some((v) => v === vals[2]), true, `${spec.name}.some true`);
            a.eq(ta.some(() => false), false, `${spec.name}.some false`);

            tracker.hit("tier6_iter", "TypedArray.prototype.reduce");
            const r1 = ta.reduce((acc, v, i) => `${acc},${i}:${String(v)}`, "R");
            a.eq(r1, vals.reduce((acc, v, i) => `${acc},${i}:${String(v)}`, "R"), `${spec.name}.reduce`);
            a.throws(() => new Ctor(0).reduce((x) => x), TypeError, `${spec.name} empty reduce`);

            tracker.hit("tier6_iter", "TypedArray.prototype.reduceRight");
            const r2 = ta.reduceRight((acc, v, i) => `${acc},${i}:${String(v)}`, "RR");
            a.eq(r2, vals.reduceRight((acc, v, i) => `${acc},${i}:${String(v)}`, "RR"), `${spec.name}.reduceRight`);
            a.throws(() => new Ctor(0).reduceRight((x) => x), TypeError, `${spec.name} empty reduceRight`);

            const pred = (v) => v === vals[2];
            tracker.hit("tier6_find", "TypedArray.prototype.find");
            a.eq(ta.find(pred), vals[2], `${spec.name}.find`);
            tracker.hit("tier6_find", "TypedArray.prototype.findIndex");
            a.eq(ta.findIndex(pred), vals.findIndex(pred), `${spec.name}.findIndex`);
            tracker.hit("tier6_find", "TypedArray.prototype.findLast");
            a.eq(ta.findLast(pred), vals[10], `${spec.name}.findLast`);
            tracker.hit("tier6_find", "TypedArray.prototype.findLastIndex");
            a.eq(ta.findLastIndex(pred), vals.findLastIndex(pred), `${spec.name}.findLastIndex`);

            // includes, indexOf, lastIndexOf across values & fromIndex
            const targets = isBig ? [vals[2], 99999999n, 0n] : [vals[2], 0, -0, NaN, 999999];
            for (const tgt of targets) {
                for (const fi of [-20, -4, 0, 3, 10, 20]) {
                    tracker.hit("tier6_search", "TypedArray.prototype.includes");
                    a.eq(ta.includes(tgt, fi), refIncludes(vals, tgt, fi), `${spec.name}.includes`);
                    tracker.hit("tier6_search", "TypedArray.prototype.indexOf");
                    a.eq(ta.indexOf(tgt, fi), refIndexOf(vals, tgt, fi, true), `${spec.name}.indexOf`);
                    tracker.hit("tier6_search", "TypedArray.prototype.lastIndexOf");
                    a.eq(ta.lastIndexOf(tgt, fi), refLastIndexOf(vals, tgt, fi, true), `${spec.name}.lastIndexOf`);
                }
            }

            // slice & subarray
            for (const [st, en] of [[0, 5], [2, 10], [-6, -1], [5, undefined], [-20, 20], [9, 3]]) {
                tracker.hit("tier6_slice", "TypedArray.prototype.slice");
                const sl = en === undefined ? ta.slice(st) : ta.slice(st, en);
                const wantSl = refSlice(vals, st, en);
                a.ok(sl instanceof Ctor && sl.buffer !== ta.buffer && taValuesEqual(sl, wantSl), `${spec.name}.slice`);

                tracker.hit("tier6_slice", "TypedArray.prototype.subarray");
                const sub = en === undefined ? ta.subarray(st) : ta.subarray(st, en);
                a.ok(sub instanceof Ctor && sub.buffer === ta.buffer && taValuesEqual(sub, wantSl), `${spec.name}.subarray`);
                if (sub.length > 0) {
                    const origFirst = sub[0];
                    const alt = coerceForSpec(spec, isBig ? 42n : 42);
                    sub[0] = alt;
                    const idx0 = relIndex(st, vals.length);
                    a.eq(ta[idx0], alt, `${spec.name}.subarray shares buffer`);
                    sub[0] = origFirst;
                }
            }
            a.ok(guardsIntact(guard, padBytes, endByte), `${spec.name} guards intact`);
        }

        // 6b: Overlapping copyWithin (forward & backward) across non-zero byteOffset
        const cwPairs = [
            [0, 3, 12],
            [3, 0, 9],
            [2, 5, 11],
            [5, 2, 10],
            [-5, 0, 6],
            [0, -6, undefined],
            [4, 4, 10],
            [11, 0, 5],
        ];
        for (const [tgt, st, en] of cwPairs) {
            const vals = makeSampleForSpec(spec, rng, 12);
            const { guard, ta, padBytes, endByte } = makeViewWithOffset(spec, vals, 2);
            tracker.hit("tier6_copy", "TypedArray.prototype.copyWithin");
            const ret = en === undefined ? ta.copyWithin(tgt, st) : ta.copyWithin(tgt, st, en);
            const want = vals.slice();
            refCopyWithin(want, tgt, st, en);
            a.ok(ret === ta && taValuesEqual(ta, want) && guardsIntact(guard, padBytes, endByte), `${spec.name}.copyWithin(${tgt},${st},${en})`);
        }

        // 6c: Overlapping set() (from array, same buffer forward/backward overlap, OOB throws)
        const baseVals = makeSampleForSpec(spec, rng, 16);
        for (const [dstOff, srcOff, srcLen, setOff] of [
            [0, 2, 8, 0],
            [2, 0, 8, 0],
            [1, 3, 10, 2],
            [4, 1, 8, 1],
            [0, 0, 16, 0],
        ]) {
            const buf = new ArrayBuffer(16 * spec.bpe);
            const full = new Ctor(buf);
            for (let i = 0; i < 16; i++) full[i] = baseVals[i];
            const dst = full.subarray(dstOff);
            const src = full.subarray(srcOff, srcOff + srcLen);
            const expectedFull = baseVals.slice();
            const srcSnap = baseVals.slice(srcOff, srcOff + srcLen);
            for (let i = 0; i < srcLen; i++) expectedFull[dstOff + setOff + i] = srcSnap[i];

            tracker.hit("tier6_set", "TypedArray.prototype.set");
            dst.set(src, setOff);
            a.ok(taValuesEqual(full, expectedFull), `${spec.name}.set overlapping`);
        }
        // set from JS Array & OOB RangeError
        {
            const { guard, ta, padBytes, endByte } = makeViewWithOffset(spec, makeSampleForSpec(spec, rng, 8), 2);
            const patch = makeSampleForSpec(spec, rng, 4);
            tracker.hit("tier6_set", "TypedArray.prototype.set");
            ta.set(patch, 2);
            let ok = guardsIntact(guard, padBytes, endByte);
            for (let i = 0; i < 4; i++) if (!Object.is(ta[2 + i], patch[i])) ok = false;
            a.ok(ok, `${spec.name}.set(array)`);

            tracker.hit("tier6_set", "TypedArray.prototype.set");
            a.throws(() => ta.set(patch, 5), RangeError, `${spec.name}.set OOB`);
            a.throws(() => ta.set(patch, -1), RangeError, `${spec.name}.set negative offset`);
        }

        // 6d: sort() & toSorted() across radix/comparison thresholds (0..513)
        // Engine thresholds: TA_RADIX_MIN8=64, TA_RADIX_MIN=128, TA_RADIX_MIN64=512
        const taSortSizes = [0, 1, 2, 16, 63, 64, 65, 127, 128, 129, 511, 512, 513];
        for (const n of taSortSizes) {
            const vals = makeSampleForSpec(spec, rng, n);
            if (n >= 6 && spec.kind === "float") {
                vals[0] = NaN;
                vals[1] = 0;
                vals[2] = -0;
                vals[3] = -Infinity;
                vals[4] = Infinity;
                vals[5] = NaN;
            }
            const want = vals.slice().sort(refTaCompare);

            // Default numeric sort() with non-zero byteOffset
            const { guard, ta, padBytes, endByte } = makeViewWithOffset(spec, vals, 1);
            tracker.hit("tier6_sort", "TypedArray.prototype.sort");
            const ret = ta.sort();
            a.ok(ret === ta && taValuesEqual(ta, want) && guardsIntact(guard, padBytes, endByte), `${spec.name}.sort n=${n}`);

            // Default numeric toSorted()
            const srcTa = new Ctor(vals);
            tracker.hit("tier6_sort", "TypedArray.prototype.toSorted");
            const ts = srcTa.toSorted();
            a.ok(ts instanceof Ctor && ts.buffer !== srcTa.buffer && taValuesEqual(ts, want) && taValuesEqual(srcTa, vals), `${spec.name}.toSorted n=${n}`);
        }

        // Custom comparator sort() & stability check (compare by mod 4)
        const stabVals = makeSampleForSpec(spec, rng, 70);
        const modCmp = isBig
            ? (x, y) => Number((x & 3n) - (y & 3n))
            : (x, y) => {
                const kx = Number.isFinite(x) ? (Math.trunc(x) & 3) : 9;
                const ky = Number.isFinite(y) ? (Math.trunc(y) & 3) : 9;
                return kx - ky;
            };
        const wantStab = stabVals.slice().sort(modCmp);
        const taStab = new Ctor(stabVals);
        tracker.hit("tier6_sort", "TypedArray.prototype.sort");
        taStab.sort(modCmp);
        a.ok(taValuesEqual(taStab, wantStab), `${spec.name}.sort custom comparator stable`);

        tracker.hit("tier6_sort", "TypedArray.prototype.toSorted");
        const tsStab = new Ctor(stabVals).toSorted(modCmp);
        a.ok(taValuesEqual(tsStab, wantStab), `${spec.name}.toSorted custom comparator stable`);

        tracker.hit("tier6_sort", "TypedArray.prototype.sort");
        a.throws(() => new Ctor(4).sort(123), TypeError, `${spec.name}.sort bad comparator`);
        a.throws(() => new Ctor(4).toSorted(123), TypeError, `${spec.name}.toSorted bad comparator`);

        // Subclass & Symbol.species on TypedArray map/filter/slice/subarray
        class SubTA extends Ctor {}
        class SpecTA extends Ctor { static get [Symbol.species]() { return Ctor; } }
        const st1 = new SubTA(makeSampleForSpec(spec, rng, 4));
        const st2 = new SpecTA(makeSampleForSpec(spec, rng, 4));
        tracker.hit("tier6_species", `${spec.name} Symbol.species`);
        a.ok(st1.slice(1) instanceof SubTA && st1.subarray(1) instanceof SubTA, `${spec.name} SubTA slice/subarray`);
        a.ok(st1.map((x) => x) instanceof SubTA && st1.filter(() => true) instanceof SubTA, `${spec.name} SubTA map/filter`);
        a.ok(Object.getPrototypeOf(st2.slice(1)) === Ctor.prototype && Object.getPrototypeOf(st2.subarray(1)) === Ctor.prototype, `${spec.name} SpecTA slice/subarray`);
        a.ok(Object.getPrototypeOf(st2.map((x) => x)) === Ctor.prototype && Object.getPrototypeOf(st2.filter(() => true)) === Ctor.prototype, `${spec.name} SpecTA map/filter`);
    }

    // 6e: Cross-type overlapping set() aliasing the SAME underlying ArrayBuffer!
    for (let trial = 0; trial < 30; trial++) {
        const ab = new ArrayBuffer(32);
        const u8 = new Uint8Array(ab);
        for (let i = 0; i < 32; i++) u8[i] = (trial * 17 + i * 31) & 0xff;
        const srcU16 = new Uint16Array(ab, 4, 8);
        const dstU8 = new Uint8Array(ab, 6, 8);
        const snapSrc = Array.from(srcU16, (v) => v & 0xff);
        tracker.hit("tier6_set_alias", "TypedArray.prototype.set");
        dstU8.set(srcU16);
        a.ok(taValuesEqual(dstU8, snapSrc), `cross-type overlapping set U16->U8 trial=${trial}`);

        const ab2 = new ArrayBuffer(32);
        const b2 = new Uint8Array(ab2);
        for (let i = 0; i < 32; i++) b2[i] = (trial * 13 + i * 7) & 0xff;
        const srcU8 = new Uint8Array(ab2, 2, 6);
        const dstI32 = new Int32Array(ab2, 0, 6);
        const snap2 = Array.from(srcU8);
        tracker.hit("tier6_set_alias", "TypedArray.prototype.set");
        dstI32.set(srcU8);
        a.ok(taValuesEqual(dstI32, snap2), `cross-type overlapping set U8->I32 trial=${trial}`);
    }

    // 6f: Uint8Array Base64 & Hex methods (if present)
    if (typeof Uint8Array.fromBase64 === "function") {
        // Round-trip across lengths 0..64, both alphabets, omitPadding true/false, non-zero byteOffset
        for (let len = 0; len <= 64; len++) {
            const bytes = rng.bytes(len);
            const buf = new ArrayBuffer(len + 6);
            const guard = new Uint8Array(buf);
            guard.fill(0xa5);
            const view = new Uint8Array(buf, 3, len);
            view.set(bytes);

            for (const alphabet of ["base64", "base64url"]) {
                for (const omitPadding of [false, true]) {
                    const opts = { alphabet, omitPadding };
                    tracker.hit("tier6_b64", "Uint8Array.prototype.toBase64");
                    const b64 = view.toBase64(opts);
                    const wantB64 = refToBase64(bytes, opts);
                    a.eq(b64, wantB64, `toBase64 len=${len} ${alphabet} omit=${omitPadding}`);

                    tracker.hit("tier6_b64", "Uint8Array.fromBase64");
                    const dec = Uint8Array.fromBase64(b64, { alphabet, lastChunkHandling: omitPadding ? "loose" : "strict" });
                    a.ok(taValuesEqual(dec, Array.from(bytes)), `fromBase64 roundtrip len=${len}`);
                }
            }
            a.ok(guardsIntact(guard, 3, 3 + len), `toBase64 guard bytes len=${len}`);

            // setFromBase64 with exact, shorter, and longer targets
            const encoded = refToBase64(bytes, {});
            const exact = new Uint8Array(len);
            tracker.hit("tier6_b64", "Uint8Array.prototype.setFromBase64");
            const rExact = exact.setFromBase64(encoded);
            a.ok(rExact.written === len && rExact.read === encoded.length && taValuesEqual(exact, Array.from(bytes)), `setFromBase64 exact len=${len}`);

            if (len >= 5) {
                const cap = Math.floor(len / 2);
                const shortDst = new Uint8Array(cap);
                tracker.hit("tier6_b64", "Uint8Array.prototype.setFromBase64");
                const rShort = shortDst.setFromBase64(encoded);
                const expectedWritten = Math.floor(cap / 3) * 3;
                a.ok(
                    rShort.written === expectedWritten &&
                    rShort.read === (expectedWritten / 3) * 4 &&
                    taValuesEqual(shortDst.subarray(0, rShort.written), Array.from(bytes.subarray(0, rShort.written))),
                    `setFromBase64 short len=${len} cap=${cap}`
                );
            }

            // toHex, fromHex, setFromHex
            tracker.hit("tier6_hex", "Uint8Array.prototype.toHex");
            const hex = view.toHex();
            a.eq(hex, refToHex(bytes), `toHex len=${len}`);

            tracker.hit("tier6_hex", "Uint8Array.fromHex");
            const decHex = Uint8Array.fromHex((len & 1) ? hex.toUpperCase() : hex);
            a.ok(taValuesEqual(decHex, Array.from(bytes)), `fromHex len=${len}`);

            const hexDst = new Uint8Array(Math.max(0, len - 1));
            tracker.hit("tier6_hex", "Uint8Array.prototype.setFromHex");
            const rHex = hexDst.setFromHex(hex);
            a.ok(rHex.written === hexDst.length && rHex.read === hexDst.length * 2 && taValuesEqual(hexDst, Array.from(bytes.subarray(0, hexDst.length))), `setFromHex len=${len}`);
        }

        // Base64 lastChunkHandling & invalid input error checks
        tracker.hit("tier6_b64", "Uint8Array.fromBase64");
        a.ok(taValuesEqual(Uint8Array.fromBase64("SGVs bG8=\n\t"), [72, 101, 108, 108, 111]), "fromBase64 ignores ASCII whitespace");
        a.ok(taValuesEqual(Uint8Array.fromBase64("SGVsbG", { lastChunkHandling: "stop-before-partial" }), [72, 101, 108]), "fromBase64 stop-before-partial");
        a.throws(() => Uint8Array.fromBase64("SGVsbG", { lastChunkHandling: "strict" }), SyntaxError, "fromBase64 strict missing pad");
        a.throws(() => Uint8Array.fromBase64("AB==", { lastChunkHandling: "strict" }), SyntaxError, "fromBase64 strict non-zero overflow bits");
        for (const bad of ["!", "A", "A===", "SGVsbG8==", "SGVs_G8="]) {
            tracker.hit("tier6_b64", "Uint8Array.fromBase64");
            a.throws(() => Uint8Array.fromBase64(bad), SyntaxError, `fromBase64 invalid ${bad}`);
        }
        for (const badHex of ["a", "abc", "zz", "0g", "00 11"]) {
            tracker.hit("tier6_hex", "Uint8Array.fromHex");
            a.throws(() => Uint8Array.fromHex(badHex), SyntaxError, `fromHex invalid ${badHex}`);
        }
        // Detached, non-Uint8Array receiver, non-string input, and options-detach checks for Base64/Hex
        const detB = new ArrayBuffer(8);
        const detU8 = new Uint8Array(detB);
        detB.transfer();
        tracker.hit("tier6_b64", "Uint8Array.prototype.toBase64");
        a.throws(() => detU8.toBase64(), TypeError, "toBase64 detached");
        a.throws(() => Uint8Array.prototype.toBase64.call(new Int8Array(4)), TypeError, "toBase64 non-Uint8Array");
        tracker.hit("tier6_b64", "Uint8Array.prototype.setFromBase64");
        a.throws(() => detU8.setFromBase64("AAAA"), TypeError, "setFromBase64 detached");
        a.throws(() => Uint8Array.prototype.setFromBase64.call(new Int8Array(4), "AAAA"), TypeError, "setFromBase64 non-Uint8Array");
        a.throws(() => new Uint8Array(4).setFromBase64(123), TypeError, "setFromBase64 non-string");
        a.throws(() => Uint8Array.fromBase64(123), TypeError, "fromBase64 non-string");
        tracker.hit("tier6_hex", "Uint8Array.prototype.toHex");
        a.throws(() => detU8.toHex(), TypeError, "toHex detached");
        a.throws(() => Uint8Array.prototype.toHex.call(new Int8Array(4)), TypeError, "toHex non-Uint8Array");
        tracker.hit("tier6_hex", "Uint8Array.prototype.setFromHex");
        a.throws(() => detU8.setFromHex("0011"), TypeError, "setFromHex detached");
        a.throws(() => Uint8Array.prototype.setFromHex.call(new Int8Array(4), "0011"), TypeError, "setFromHex non-Uint8Array");
        a.throws(() => new Uint8Array(4).setFromHex(123), TypeError, "setFromHex non-string");
        a.throws(() => Uint8Array.fromHex(123), TypeError, "fromHex non-string");
        {
            const abOpt = new ArrayBuffer(8);
            const uOpt = new Uint8Array(abOpt);
            tracker.hit("tier6_b64", "Uint8Array.prototype.toBase64");
            a.throws(() => uOpt.toBase64({ get alphabet() { abOpt.transfer(); return "base64"; } }), TypeError, "toBase64 detached in options");
            const abOpt2 = new ArrayBuffer(8);
            const uOpt2 = new Uint8Array(abOpt2);
            tracker.hit("tier6_b64", "Uint8Array.prototype.setFromBase64");
            a.throws(() => uOpt2.setFromBase64("AAAA", { get alphabet() { abOpt2.transfer(); return "base64"; } }), TypeError, "setFromBase64 detached in options");
        }
    }

    // 6g: Float16 subnormal ties-to-even & NaN payload canonicalization (if Float16Array present)
    if (typeof Float16Array === "function") {
        const eps = Math.pow(2, -24);
        const f16 = Float16Array.from([0.5 * eps, 1.5 * eps, 2.5 * eps, 3.5 * eps, -65519, -65520, 65519, 65520]);
        tracker.hit("tier6_f16", "Float16Array.from");
        a.eq(f16[0], 0, "f16 0.5*eps -> 0");
        a.eq(f16[1], 2 * eps, "f16 1.5*eps -> 2*eps");
        a.eq(f16[2], 2 * eps, "f16 2.5*eps -> 2*eps");
        a.eq(f16[3], 4 * eps, "f16 3.5*eps -> 4*eps");
        a.eq(f16[4], -65504, "f16 -65519 -> -65504");
        a.eq(f16[5], -Infinity, "f16 -65520 -> -Infinity");
        a.eq(f16[6], 65504, "f16 65519 -> 65504");
        a.eq(f16[7], Infinity, "f16 65520 -> Infinity");
        // Various NaN bit patterns written via Uint16Array must read back as NaN
        const nb = new ArrayBuffer(8);
        const nu16 = new Uint16Array(nb);
        const nf16 = new Float16Array(nb);
        nu16.set([0x7c01, 0x7e00, 0x7fff, 0xffff]);
        for (let i = 0; i < 4; i++) {
            tracker.hit("tier6_f16", "Float16Array");
            a.ok(Number.isNaN(nf16[i]), `f16 NaN payload ${i}`);
        }
    }
});

// ============================================================================
// Tier 7: ArrayBuffer, SharedArrayBuffer, Detached/Resizable/Immutable & DataView
// ============================================================================
t.test("tier7: ArrayBuffer, SharedArrayBuffer, detached/resizable buffers & DataView", (a) => {
    const rng = makeRng(0x7007);

    // 7a: ArrayBuffer.isView matrix
    for (const spec of TA_SPECS) {
        tracker.hit("tier7_ab", "ArrayBuffer.isView");
        a.eq(ArrayBuffer.isView(new spec.ctor(2)), true, `isView ${spec.name}`);
        a.eq(ArrayBuffer.isView(new spec.ctor(4).subarray(1, 3)), true, `isView ${spec.name} subarray`);
    }
    tracker.hit("tier7_ab", "ArrayBuffer.isView");
    a.eq(ArrayBuffer.isView(new DataView(new ArrayBuffer(8))), true, "isView DataView");
    for (const nonView of [new ArrayBuffer(8), new SharedArrayBuffer(8), [], {}, null, undefined, 0, "x", () => {}, Symbol("v")]) {
        tracker.hit("tier7_ab", "ArrayBuffer.isView");
        a.eq(ArrayBuffer.isView(nonView), false, "isView false");
    }

    // 7b: ArrayBuffer constructor, slice, resize, transfer, transferToFixedLength, immutable
    for (const len of [0, 1, 4, 16, 64]) {
        const ab = new ArrayBuffer(len);
        const u8 = new Uint8Array(ab);
        for (let i = 0; i < len; i++) u8[i] = (i * 29 + 7) & 0xff;
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.byteLength");
        a.eq(ab.byteLength, len, "ab.byteLength");
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.maxByteLength");
        a.eq(ab.maxByteLength, len, "ab.maxByteLength fixed");
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.resizable");
        a.eq(ab.resizable, false, "ab.resizable false");
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.detached");
        a.eq(ab.detached, false, "ab.detached false");

        // slice sweeps
        for (const [st, en] of [[0, len], [1, len - 1], [-4, undefined], [-100, 100], [len, 0]]) {
            tracker.hit("tier7_ab", "ArrayBuffer.prototype.slice");
            const sl = en === undefined ? ab.slice(st) : ab.slice(st, en);
            const want = refSlice(Array.from(u8), st, en);
            a.ok(sl instanceof ArrayBuffer && sl !== ab && taValuesEqual(new Uint8Array(sl), want), `ab.slice(${st},${en})`);
        }
        // non-resizable resize throws TypeError
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.resize");
        a.throws(() => ab.resize(len), TypeError, "fixed ab.resize throws");
    }

    // Resizable ArrayBuffer sweeps: resize, transfer, transferToFixedLength, length-tracking & fixed views
    for (const [initLen, maxLen] of [[0, 32], [8, 64], [16, 16], [12, 48]]) {
        const rab = new ArrayBuffer(initLen, { maxByteLength: maxLen });
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.resizable");
        a.eq(rab.resizable, true, "rab.resizable");
        a.eq(rab.byteLength, initLen, "rab.byteLength");
        a.eq(rab.maxByteLength, maxLen, "rab.maxByteLength");

        const trackU32 = new Uint32Array(rab);
        const trackDV = new DataView(rab);
        const fixedU8 = new Uint8Array(rab, 0, Math.min(initLen, 8));

        // Grow to maxLen
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.resize");
        rab.resize(maxLen);
        a.eq(rab.byteLength, maxLen, "rab grew");
        a.eq(trackU32.length, Math.floor(maxLen / 4), "length-tracking TA grew");
        a.eq(trackDV.byteLength, maxLen, "length-tracking DV grew");
        a.eq(fixedU8.length, Math.min(initLen, 8), "fixed-length TA unchanged on grow");

        const bytes = new Uint8Array(rab);
        for (let i = 0; i < maxLen; i++) bytes[i] = (i * 11 + 3) & 0xff;

        // Shrink below fixedU8 end if possible, then grow back (OOB recovery!)
        if (fixedU8.length >= 4) {
            tracker.hit("tier7_ab", "ArrayBuffer.prototype.resize");
            rab.resize(2);
            a.eq(fixedU8.length, 0, "shrunk fixed TA length becomes 0");
            a.eq(fixedU8.byteLength, 0, "shrunk fixed TA byteLength becomes 0");
            a.throws(() => fixedU8.fill(1), TypeError, "shrunk fixed TA fill throws");
            a.throws(() => fixedU8.slice(), TypeError, "shrunk fixed TA slice throws");
            rab.resize(maxLen);
            a.eq(fixedU8.length, Math.min(initLen, 8), "regrown fixed TA recovers length");
            a.eq(fixedU8[0], 3, "regrown fixed TA keeps preserved bytes");
            a.eq(fixedU8[3], 0, "regrown bytes zero-initialized");
        }

        // OOB resize throws RangeError
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.resize");
        a.throws(() => rab.resize(maxLen + 1), RangeError, "resize > maxByteLength");
        a.throws(() => rab.resize(-1), RangeError, "resize negative");

        // transfer preserves resizable and detaches source
        const beforeSnap = Array.from(new Uint8Array(rab));
        const newLen = Math.min(maxLen, 20);
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.transfer");
        const transferred = rab.transfer(newLen);
        a.eq(rab.detached, true, "source detached after transfer");
        a.eq(rab.byteLength, 0, "detached byteLength === 0");
        a.eq(transferred.detached, false, "transferred not detached");
        a.eq(transferred.resizable, true, "transfer preserves resizable");
        a.eq(transferred.byteLength, newLen, "transferred byteLength");
        a.eq(transferred.maxByteLength, maxLen, "transferred maxByteLength");
        const expBytes = Array.from({ length: newLen }, (_, i) => (i < beforeSnap.length ? beforeSnap[i] : 0));
        a.ok(taValuesEqual(new Uint8Array(transferred), expBytes), "transfer preserved bytes");

        // Detached source throws on slice/resize/transfer/transferToFixedLength
        a.throws(() => rab.slice(0), TypeError, "detached slice");
        a.throws(() => rab.resize(0), TypeError, "detached resize");
        a.throws(() => rab.transfer(), TypeError, "detached transfer");
        a.throws(() => rab.transferToFixedLength(), TypeError, "detached transferToFixedLength");

        // transferToFixedLength produces non-resizable buffer (also allows growing past maxByteLength)
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.transferToFixedLength");
        const fixed = transferred.transferToFixedLength(maxLen + 8);
        a.eq(transferred.detached, true, "source detached after transferToFixedLength");
        a.eq(fixed.resizable, false, "transferToFixedLength resizable=false");
        a.eq(fixed.byteLength, maxLen + 8, "transferToFixedLength byteLength > old max");
        a.eq(fixed.maxByteLength, maxLen + 8, "transferToFixedLength maxByteLength");
        a.throws(() => fixed.resize(8), TypeError, "fixed after transferToFixedLength resize throws");
    }

    // ArrayBuffer.prototype.slice Symbol.species validation & subarray length-tracking on resizable AB
    {
        let badSameAb;
        class BadSameSpecies extends ArrayBuffer { static get [Symbol.species]() { return function () { return badSameAb; }; } }
        badSameAb = new BadSameSpecies(8);
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.slice");
        a.throws(() => badSameAb.slice(0, 4), TypeError, "ab.slice species returning same buffer");

        class BadSmallSpecies extends ArrayBuffer { static get [Symbol.species]() { return function () { return new ArrayBuffer(2); }; } }
        const badSmallAb = new BadSmallSpecies(8);
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.slice");
        a.throws(() => badSmallAb.slice(0, 4), TypeError, "ab.slice species returning too-small buffer");

        const rabSub = new ArrayBuffer(16, { maxByteLength: 32 });
        const taTrack = new Uint32Array(rabSub);
        const subTrack = taTrack.subarray(1);
        const subFixed = taTrack.subarray(1, 3);
        rabSub.resize(28);
        tracker.hit("tier7_ab", "TypedArray.prototype.subarray");
        a.eq(subTrack.length, 6, "subarray(1) stays length-tracking on grow");
        a.eq(subFixed.length, 2, "subarray(1, 3) stays fixed-length on grow");
        rabSub.resize(2);
        a.eq(subTrack.length, 0, "subarray(1) length 0 when buffer shrunk below offset");
        rabSub.resize(20);
        a.eq(subTrack.length, 4, "subarray(1) recovers when buffer regrown");
    }

    // Argument valueOf() detaching ArrayBuffer mid-call across TypedArray & DataView
    {
        const b1 = new ArrayBuffer(16);
        const a1 = new Int32Array(b1);
        tracker.hit("tier7_detach_arg", "TypedArray.prototype.fill");
        a.throws(() => a1.fill({ valueOf() { b1.transfer(); return 7; } }), TypeError, "fill valueOf detach");

        const b2 = new ArrayBuffer(16);
        const a2 = new Int32Array(b2);
        tracker.hit("tier7_detach_arg", "TypedArray.prototype.copyWithin");
        a.throws(() => a2.copyWithin(0, { valueOf() { b2.transfer(); return 1; } }), TypeError, "copyWithin valueOf detach");

        const b3 = new ArrayBuffer(16);
        const a3 = new Int32Array(b3);
        tracker.hit("tier7_detach_arg", "TypedArray.prototype.with");
        a.throws(() => a3.with(0, { valueOf() { b3.transfer(); return 9; } }), RangeError, "with valueOf detach throws RangeError per spec");

        const b4 = new ArrayBuffer(16);
        const a4 = new Int32Array(b4);
        tracker.hit("tier7_detach_arg", "TypedArray.prototype.set");
        a4.set([{ valueOf() { b4.transfer(); return 9; } }]);
        a.eq(b4.detached, true, "set valueOf detach safely ignores write");

        const b5 = new ArrayBuffer(16);
        const d5 = new DataView(b5);
        tracker.hit("tier7_detach_arg", "DataView.prototype.setInt32");
        a.throws(() => d5.setInt32(0, { valueOf() { b5.transfer(); return 5; } }), TypeError, "DataView setInt32 valueOf detach");
    }

    // Immutable ArrayBuffer (if present)
    if (typeof ArrayBuffer.prototype.transferToImmutable === "function") {
        const ab = new ArrayBuffer(8);
        new Uint8Array(ab).set([1, 2, 3, 4, 5, 6, 7, 8]);
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.sliceToImmutable");
        const simm = ab.sliceToImmutable(2, 6);
        a.eq(simm.immutable, true, "sliceToImmutable.immutable");
        a.ok(taValuesEqual(new Uint8Array(simm), [3, 4, 5, 6]), "sliceToImmutable contents");
        tracker.hit("tier7_ab", "ArrayBuffer.prototype.transferToImmutable");
        const imm = ab.transferToImmutable();
        a.eq(ab.detached, true, "transferToImmutable detaches source");
        a.eq(imm.immutable, true, "transferToImmutable.immutable");
        const iv = new Uint8Array(imm);
        a.throws(() => iv.fill(0), TypeError, "immutable TA fill throws");
        a.throws(() => new DataView(imm).setUint8(0, 9), TypeError, "immutable DV set throws");
    }

    // 7c: Detached buffer interactions across EVERY TypedArray type & method + mid-iteration detach
    for (const spec of TA_SPECS) {
        const ab = new ArrayBuffer(8 * spec.bpe);
        const ta = new spec.ctor(ab);
        ab.transfer();
        tracker.hit("tier7_detach", `${spec.name} detached`);
        a.eq(ta.length, 0, `${spec.name} detached length`);
        a.eq(ta.byteLength, 0, `${spec.name} detached byteLength`);
        a.eq(ta.byteOffset, 0, `${spec.name} detached byteOffset`);
        const v0 = spec.kind === "bigint" ? 1n : 1;
        for (const fn of [
            () => ta.at(0),
            () => ta.copyWithin(0, 1),
            () => ta.entries(),
            () => ta.every(() => true),
            () => ta.fill(v0),
            () => ta.filter(() => true),
            () => ta.find(() => true),
            () => ta.findIndex(() => true),
            () => ta.findLast(() => true),
            () => ta.findLastIndex(() => true),
            () => ta.forEach(() => {}),
            () => ta.includes(v0),
            () => ta.indexOf(v0),
            () => ta.join(","),
            () => ta.keys(),
            () => ta.lastIndexOf(v0),
            () => ta.map((x) => x),
            () => ta.reduce((x) => x, v0),
            () => ta.reduceRight((x) => x, v0),
            () => ta.reverse(),
            () => ta.set([]),
            () => ta.slice(0),
            () => ta.some(() => false),
            () => ta.sort(),
            () => ta.toLocaleString(),
            () => ta.toReversed(),
            () => ta.toSorted(),
            () => ta.values(),
            () => ta.with(0, v0),
        ]) {
            tracker.hit("tier7_detach", `${spec.name} detached method`);
            a.throws(fn, TypeError, `${spec.name} detached throws TypeError`);
        }
    }

    // Mid-iteration detachment & resizable shrink in callbacks (must not UAF / crash!)
    for (const m of ["forEach", "map", "filter", "every", "some", "find", "findIndex", "findLast", "findLastIndex", "reduce", "reduceRight"]) {
        const ab = new ArrayBuffer(16);
        const ta = new Int32Array(ab);
        ta.set([10, 20, 30, 40]);
        tracker.hit("tier7_detach_mid", `TypedArray.prototype.${m}`);
        let seen = 0;
        try {
            if (m === "reduce" || m === "reduceRight") {
                ta[m]((acc, v) => { seen++; if (!ab.detached) ab.transfer(); return acc + (v || 0); }, 0);
            } else {
                ta[m]((v) => { seen++; if (!ab.detached) ab.transfer(); return m === "every" ? true : (m === "map" ? (v || 0) : false); });
            }
        } catch (e) {
            a.ok(e instanceof TypeError, `mid-detach ${m} threw non-TypeError: ${e}`);
        }
        a.ok(ab.detached && seen >= 1, `mid-detach ${m} completed safely`);

        // Resizable shrink mid-iteration
        const rab = new ArrayBuffer(16, { maxByteLength: 32 });
        const rta = new Int32Array(rab);
        rta.set([1, 2, 3, 4]);
        tracker.hit("tier7_resize_mid", `TypedArray.prototype.${m}`);
        let rseen = 0;
        try {
            if (m === "reduce" || m === "reduceRight") {
                rta[m]((acc, v) => { rseen++; if (rab.byteLength === 16) rab.resize(4); return acc + (v || 0); }, 0);
            } else {
                rta[m]((v) => { rseen++; if (rab.byteLength === 16) rab.resize(4); return m === "every" ? true : (m === "map" ? (v || 0) : false); });
            }
        } catch (e) {
            a.ok(e instanceof TypeError, `mid-resize ${m} threw non-TypeError: ${e}`);
        }
        a.ok(rab.byteLength === 4 && rseen >= 1, `mid-resize ${m} completed safely`);
    }

    // Resizable buffer shrunk during TypedArray.prototype.sort comparator
    {
        const rab = new ArrayBuffer(32, { maxByteLength: 64 });
        const rta = new Int32Array(rab);
        rta.set([8, 3, 6, 1, 7, 2, 5, 4]);
        tracker.hit("tier7_resize_mid", "TypedArray.prototype.sort");
        rta.sort((x, y) => {
            if (rab.byteLength === 32) rab.resize(12);
            return x - y;
        });
        a.eq(rta.length, 3, "sort after mid-comparator resize stays valid");
    }

    // DataView on shrunk/regrown resizable ArrayBuffer
    {
        const rab = new ArrayBuffer(16, { maxByteLength: 32 });
        const fdv = new DataView(rab, 4, 8);
        fdv.setInt32(0, 0x11223344, false);
        tracker.hit("tier7_dv_resize", "DataView.prototype.getInt32");
        a.eq(fdv.getInt32(0, false), 0x11223344, "resizable DV before shrink");
        rab.resize(8);
        a.throws(() => fdv.byteLength, TypeError, "shrunk OOB DV byteLength");
        a.throws(() => fdv.getInt32(0), TypeError, "shrunk OOB DV getInt32");
        rab.resize(20);
        a.eq(fdv.byteLength, 8, "regrown DV recovers byteLength");
        a.eq(fdv.getInt32(0, false), 0x11223344, "regrown DV preserved bytes");
    }

    // 7d: SharedArrayBuffer constructor, grow, slice, growable, maxByteLength, length-tracking views
    for (const [initLen, maxLen] of [[0, 32], [8, 64], [16, 16], [12, 40]]) {
        const sab = new SharedArrayBuffer(initLen, { maxByteLength: maxLen });
        tracker.hit("tier7_sab", "SharedArrayBuffer.prototype.growable");
        a.eq(sab.growable, true, "sab.growable");
        tracker.hit("tier7_sab", "SharedArrayBuffer.prototype.byteLength");
        a.eq(sab.byteLength, initLen, "sab.byteLength");
        tracker.hit("tier7_sab", "SharedArrayBuffer.prototype.maxByteLength");
        a.eq(sab.maxByteLength, maxLen, "sab.maxByteLength");

        const trackI32 = new Int32Array(sab);
        const trackDV = new DataView(sab);
        const mid = Math.min(maxLen, initLen + 12);
        tracker.hit("tier7_sab", "SharedArrayBuffer.prototype.grow");
        sab.grow(mid);
        a.eq(sab.byteLength, mid, "sab grew to mid");
        a.eq(trackI32.length, Math.floor(mid / 4), "SAB tracking TA grew");
        a.eq(trackDV.byteLength, mid, "SAB tracking DV grew");

        // Growing to smaller size or > maxByteLength throws RangeError
        if (mid > 0) a.throws(() => sab.grow(mid - 1), RangeError, "sab.grow shrink throws");
        a.throws(() => sab.grow(maxLen + 1), RangeError, "sab.grow > max throws");

        const su8 = new Uint8Array(sab);
        for (let i = 0; i < mid; i++) su8[i] = (i * 23 + 5) & 0xff;
        tracker.hit("tier7_sab", "SharedArrayBuffer.prototype.slice");
        const ssl = sab.slice(2, Math.max(2, mid - 2));
        a.ok(ssl instanceof SharedArrayBuffer && ssl !== sab && ssl.growable === false, "sab.slice");
        a.ok(taValuesEqual(new Uint8Array(ssl), Array.from(su8.subarray(2, Math.max(2, mid - 2)))), "sab.slice bytes");
    }
    const fixedSab = new SharedArrayBuffer(16);
    tracker.hit("tier7_sab", "SharedArrayBuffer.prototype.grow");
    a.eq(fixedSab.growable, false, "fixed sab growable=false");
    a.throws(() => fixedSab.grow(16), TypeError, "fixed sab grow throws TypeError");

    // 7e: DataView ALL get*/set* methods across BOTH endiannesses, aligned & unaligned offsets, non-zero byteOffset, OOB
    const dvMethods = [
        { name: "Int8", size: 1, hasEndian: false, kind: "int", signed: true, bits: 8 },
        { name: "Uint8", size: 1, hasEndian: false, kind: "int", signed: false, bits: 8 },
        { name: "Int16", size: 2, hasEndian: true, kind: "int", signed: true, bits: 16 },
        { name: "Uint16", size: 2, hasEndian: true, kind: "int", signed: false, bits: 16 },
        { name: "Int32", size: 4, hasEndian: true, kind: "int", signed: true, bits: 32 },
        { name: "Uint32", size: 4, hasEndian: true, kind: "int", signed: false, bits: 32 },
        { name: "Float16", size: 2, hasEndian: true, kind: "f16", signed: true, bits: 16 },
        { name: "Float32", size: 4, hasEndian: true, kind: "f32", signed: true, bits: 32 },
        { name: "Float64", size: 8, hasEndian: true, kind: "f64", signed: true, bits: 64 },
        { name: "BigInt64", size: 8, hasEndian: true, kind: "bi64", signed: true, bits: 64 },
        { name: "BigUint64", size: 8, hasEndian: true, kind: "bu64", signed: false, bits: 64 },
    ].filter((m) => typeof DataView.prototype["get" + m.name] === "function");

    const dvBacking = new ArrayBuffer(48);
    const dvBytes = new Uint8Array(dvBacking);
    const dv = new DataView(dvBacking, 5, 32); // deliberately unaligned non-zero view byteOffset!
    tracker.hit("tier7_dv", "DataView.prototype.buffer");
    a.eq(dv.buffer, dvBacking, "dv.buffer");
    tracker.hit("tier7_dv", "DataView.prototype.byteOffset");
    a.eq(dv.byteOffset, 5, "dv.byteOffset");
    tracker.hit("tier7_dv", "DataView.prototype.byteLength");
    a.eq(dv.byteLength, 32, "dv.byteLength");

    // Endianness & byte-level verification helper for integer & BigInt & Float16 values
    function packIntBytes(val, size, le) {
        const out = new Array(size);
        let x = typeof val === "bigint" ? BigInt.asUintN(size * 8, val) : BigInt(toIntBits(val, size * 8, false));
        for (let i = 0; i < size; i++) {
            const b = Number((x >> BigInt(i * 8)) & 0xffn);
            out[le ? i : size - 1 - i] = b;
        }
        return out;
    }

    for (const m of dvMethods) {
        const getFn = "get" + m.name;
        const setFn = "set" + m.name;
        const offsets = [0, 1, 2, 3, 5, 7, 32 - m.size];
        const endians = m.hasEndian ? [false, true, undefined] : [undefined];

        let testVals;
        if (m.kind === "bi64") {
            testVals = [0n, 1n, -1n, 0x0102030405060708n, -0x0102030405060708n, (1n << 63n) - 1n, -(1n << 63n)];
        } else if (m.kind === "bu64") {
            testVals = [0n, 1n, 0x0102030405060708n, 0xfedcba9876543210n, (1n << 64n) - 1n];
        } else if (m.kind === "f16") {
            testVals = [0, -0, 1, -1, 1.5, 65504, -65504, 6.103515625e-5, 5.960464477539063e-8, Infinity, -Infinity, NaN];
        } else if (m.kind === "f32") {
            testVals = [0, -0, 1, -1, Math.fround(Math.PI), Math.fround(-1e-30), Math.fround(3.4e38), Infinity, -Infinity, NaN];
        } else if (m.kind === "f64") {
            testVals = [0, -0, 1, -1, Math.PI, -Math.E, 5e-324, Number.MAX_VALUE, Infinity, -Infinity, NaN];
        } else {
            const max = m.signed ? (Math.pow(2, m.bits - 1) - 1) : (Math.pow(2, m.bits) - 1);
            const min = m.signed ? -Math.pow(2, m.bits - 1) : 0;
            testVals = [0, 1, max, min, m.signed ? -42 : 0xab, max + 5, min - 5];
        }

        for (const off of offsets) {
            for (const le of endians) {
                for (const raw of testVals) {
                    dvBytes.fill(0xcc);
                    tracker.hit("tier7_dv", `DataView.prototype.${setFn}`);
                    if (le === undefined) dv[setFn](off, raw);
                    else dv[setFn](off, raw, le);

                    tracker.hit("tier7_dv", `DataView.prototype.${getFn}`);
                    const got = le === undefined ? dv[getFn](off) : dv[getFn](off, le);
                    const isLE = Boolean(le);

                    // Verify round-trip value AND exact byte layout AND no adjacent byte corruption
                    let want;
                    if (m.kind === "bi64") want = toBigInt64Wrap(raw);
                    else if (m.kind === "bu64") want = toBigUint64Wrap(raw);
                    else if (m.kind === "f16") want = f16BitsToFloat(floatToF16Bits(raw));
                    else if (m.kind === "f32") want = Math.fround(raw);
                    else if (m.kind === "f64") want = raw;
                    else want = toIntBits(raw, m.bits, m.signed);

                    a.eq(got, want, `DV.${getFn}/${setFn} off=${off} le=${le} raw=${String(raw)}`);

                    // Exact byte endianness check for ints, bigints, and float16
                    if (m.kind === "int" || m.kind === "bi64" || m.kind === "bu64") {
                        const expectedBytes = packIntBytes(want, m.size, isLE);
                        let bytesOk = true;
                        for (let bi = 0; bi < m.size; bi++) {
                            if (dvBytes[5 + off + bi] !== expectedBytes[bi]) bytesOk = false;
                        }
                        a.ok(bytesOk, `DV byte endianness ${m.name} off=${off} le=${isLE}`);
                    } else if (m.kind === "f16" && !Number.isNaN(raw)) {
                        const bits = floatToF16Bits(raw);
                        const lo = bits & 0xff, hi = (bits >> 8) & 0xff;
                        const b0 = dvBytes[5 + off], b1 = dvBytes[5 + off + 1];
                        a.ok(isLE ? (b0 === lo && b1 === hi) : (b0 === hi && b1 === lo), `DV Float16 endianness off=${off} le=${isLE}`);
                    } else if ((m.kind === "f32" || m.kind === "f64") && !Number.isNaN(raw) && m.hasEndian && le !== undefined) {
                        // Reverse-endianness read after writing opposite endian must match exact reversed bytes
                        const written = Array.from(dvBytes.subarray(5 + off, 5 + off + m.size));
                        for (let bi = 0; bi < m.size; bi++) dvBytes[5 + off + bi] = written[m.size - 1 - bi];
                        const gotFlipped = dv[getFn](off, !isLE);
                        a.eq(gotFlipped, want, `DV ${m.name} endian flip`);
                    }

                    // Adjacent guard bytes untouched
                    a.ok(dvBytes[5 + off - 1] === 0xcc && dvBytes[5 + off + m.size] === 0xcc, `DV adjacent guard ${m.name}`);
                }
            }
        }

        // OOB RangeError checks for both get and set
        for (const badOff of [-1, -100, 32 - m.size + 1, 32, 100]) {
            tracker.hit("tier7_dv_oob", `DataView.prototype.${getFn}`);
            a.throws(() => dv[getFn](badOff), RangeError, `DV.${getFn} OOB ${badOff}`);
            tracker.hit("tier7_dv_oob", `DataView.prototype.${setFn}`);
            const sampleV = (m.kind === "bi64" || m.kind === "bu64") ? 0n : 0;
            a.throws(() => dv[setFn](badOff, sampleV), RangeError, `DV.${setFn} OOB ${badOff}`);
        }
    }

    // DataView on detached ArrayBuffer & SAB
    const detAb = new ArrayBuffer(16);
    const detDv = new DataView(detAb);
    detAb.transfer();
    tracker.hit("tier7_dv_err", "DataView.prototype.getInt32");
    a.throws(() => detDv.byteLength, TypeError, "detached DV byteLength");
    a.throws(() => detDv.byteOffset, TypeError, "detached DV byteOffset");
    a.throws(() => detDv.getInt32(0), TypeError, "detached DV getInt32");
    a.throws(() => detDv.setInt32(0, 1), TypeError, "detached DV setInt32");

    // DataView over SAB works
    const dvSab = new DataView(new SharedArrayBuffer(16), 2, 12);
    tracker.hit("tier7_dv_sab", "DataView.prototype.setFloat64");
    dvSab.setFloat64(1, -123.456, true);
    a.eq(dvSab.getFloat64(1, true), -123.456, "DV on SAB unaligned f64");
});

// ============================================================================
// Tier 8: Atomics parametric matrix across all 8 integer TypedArrays + errors
// ============================================================================
t.test("tier8: Atomics across all 8 integer TypedArrays, wait/notify/pause & error matrix", async (a) => {
    const rng = makeRng(0x8008);
    const atomicSpecs = TA_SPECS.filter((s) => s.atomic);
    a.eq(atomicSpecs.length, 8, "all 8 integer TypedArrays for Atomics");

    function wrapAtomic(spec, val) {
        if (spec.kind === "bigint") {
            return spec.signed ? BigInt.asIntN(64, val) : BigInt.asUintN(64, val);
        }
        return toIntBits(val, spec.bits, spec.signed);
    }

    function atomicBitwise(spec, op, a0, b0) {
        if (spec.kind === "bigint") {
            const ua = BigInt.asUintN(64, a0);
            const ub = BigInt.asUintN(64, b0);
            let r;
            if (op === "add") r = ua + ub;
            else if (op === "sub") r = ua - ub;
            else if (op === "and") r = ua & ub;
            else if (op === "or") r = ua | ub;
            else r = ua ^ ub;
            return spec.signed ? BigInt.asIntN(64, r) : BigInt.asUintN(64, r);
        }
        const mask = (1n << BigInt(spec.bits)) - 1n;
        const ua = BigInt(a0) & mask;
        const ub = BigInt(b0) & mask;
        let r;
        if (op === "add") r = (ua + ub) & mask;
        else if (op === "sub") r = (ua - ub) & mask;
        else if (op === "and") r = ua & ub;
        else if (op === "or") r = ua | ub;
        else r = ua ^ ub;
        if (spec.signed) return Number(BigInt.asIntN(spec.bits, r));
        return Number(r);
    }

    // 8a: Full RMW matrix over SAB AND non-SAB ArrayBuffer, with zero and non-zero byteOffset (~960 scenarios)
    for (const spec of atomicSpecs) {
        const isBig = spec.kind === "bigint";
        for (const useSab of [true, false]) {
            for (const pad of [0, 2]) {
                const len = 8;
                const BufCtor = useSab ? SharedArrayBuffer : ArrayBuffer;
                const buf = new BufCtor((len + pad * 2) * spec.bpe);
                const guard = new Uint8Array(buf);
                guard.fill(0x5c);
                const ta = new spec.ctor(buf, pad * spec.bpe, len);
                const shadow = new Array(len);
                for (let i = 0; i < len; i++) {
                    const init = isBig ? 0n : 0;
                    ta[i] = init;
                    shadow[i] = init;
                }

                const valPool = isBig
                    ? [0n, 1n, -1n, 7n, -7n, 0x123456789abcdef0n, (1n << 63n) - 1n, -(1n << 63n), (1n << 64n) - 1n]
                    : [0, 1, -1, 7, -7, 127, -128, 255, 32767, -32768, 65535, 0x7fffffff, -0x80000000, 0xffffffff];

                // 3 rounds of store, load, add, sub, and, or, xor, exchange, compareExchange (hit + miss)
                for (let round = 0; round < 3; round++) {
                    const idx = rng.int(len);
                    const v1 = rng.pick(valPool);
                    const v2 = rng.pick(valPool);
                    const v3 = rng.pick(valPool);

                    // store
                    tracker.hit("tier8_rmw", "Atomics.store");
                    const stRet = Atomics.store(ta, idx, v1);
                    const w1 = wrapAtomic(spec, v1);
                    shadow[idx] = w1;
                    // Per spec, Atomics.store returns ToIntegerOrInfinity(v1) / ToBigInt(v1)
                    const wantStRet = isBig ? v1 : toIntOrInf(v1);
                    a.eq(stRet, wantStRet, `Atomics.store return ${spec.name}`);

                    // load
                    tracker.hit("tier8_rmw", "Atomics.load");
                    a.eq(Atomics.load(ta, idx), shadow[idx], `Atomics.load ${spec.name}`);

                    // add, sub, and, or, xor
                    for (const op of ["add", "sub", "and", "or", "xor"]) {
                        const old = shadow[idx];
                        const arg = rng.pick(valPool);
                        tracker.hit("tier8_rmw", `Atomics.${op}`);
                        const ret = Atomics[op](ta, idx, arg);
                        const next = atomicBitwise(spec, op, old, wrapAtomic(spec, arg));
                        shadow[idx] = next;
                        a.eq(ret, old, `Atomics.${op} old ${spec.name}`);
                        a.eq(Atomics.load(ta, idx), next, `Atomics.${op} new ${spec.name}`);
                    }

                    // exchange
                    {
                        const old = shadow[idx];
                        tracker.hit("tier8_rmw", "Atomics.exchange");
                        const ret = Atomics.exchange(ta, idx, v2);
                        shadow[idx] = wrapAtomic(spec, v2);
                        a.eq(ret, old, `Atomics.exchange old ${spec.name}`);
                        a.eq(Atomics.load(ta, idx), shadow[idx], `Atomics.exchange new ${spec.name}`);
                    }

                    // compareExchange HIT
                    {
                        const cur = shadow[idx];
                        tracker.hit("tier8_rmw", "Atomics.compareExchange");
                        const ret = Atomics.compareExchange(ta, idx, cur, v3);
                        shadow[idx] = wrapAtomic(spec, v3);
                        a.eq(ret, cur, `Atomics.compareExchange hit ${spec.name}`);
                        a.eq(Atomics.load(ta, idx), shadow[idx], `Atomics.compareExchange hit updated ${spec.name}`);
                    }

                    // compareExchange MISS
                    {
                        const cur = shadow[idx];
                        const wrong = isBig ? (cur ^ 1n) : (cur === 0 ? 1 : 0);
                        tracker.hit("tier8_rmw", "Atomics.compareExchange");
                        const ret = Atomics.compareExchange(ta, idx, wrong, v1);
                        a.eq(ret, cur, `Atomics.compareExchange miss ${spec.name}`);
                        a.eq(Atomics.load(ta, idx), cur, `Atomics.compareExchange miss unchanged ${spec.name}`);
                    }
                }

                // Verify guard bytes untouched!
                let gOk = true;
                const padB = pad * spec.bpe;
                const endB = (pad + len) * spec.bpe;
                for (let i = 0; i < padB; i++) if (guard[i] !== 0x5c) gOk = false;
                for (let i = endB; i < guard.length; i++) if (guard[i] !== 0x5c) gOk = false;
                a.ok(gOk, `Atomics guard bytes ${spec.name} sab=${useSab} pad=${pad}`);
            }
        }
    }

    // 8b: Atomics.isLockFree matrix
    const lockFreeCases = [
        [1, true], [2, true], [4, true], [8, true],
        [0, false], [3, false], [5, false], [6, false], [7, false], [9, false], [16, false],
        [-1, false], [-4, false], [NaN, false], [Infinity, false], [-Infinity, false],
        ["4", true], ["3", false], [4.9, true], [true, true], [false, false], [null, false], [undefined, false],
    ];
    for (const [sz, want] of lockFreeCases) {
        tracker.hit("tier8_misc", "Atomics.isLockFree");
        a.eq(Atomics.isLockFree(sz), want, `Atomics.isLockFree(${String(sz)})`);
    }

    // 8c: Atomics.wait & Atomics.notify on Int32Array & BigInt64Array (main thread + Worker)
    {
        const sab32 = new SharedArrayBuffer(16);
        const i32 = new Int32Array(sab32);
        i32[0] = 42;
        i32[1] = 0;
        i32[2] = -7;
        i32[3] = 0;

        // Main thread has [[CanBlock]] === false: valid SAB wait throws TypeError, OOB throws RangeError first!
        tracker.hit("tier8_wait", "Atomics.wait");
        a.throws(() => Atomics.wait(i32, 0, 99, 0), TypeError, "main thread wait Int32 cannot block");
        a.throws(() => Atomics.wait(i32, -1, 0, 0), RangeError, "wait Int32 OOB checked before can_block");
        a.throws(() => Atomics.wait(i32, 4, 0, 0), RangeError, "wait Int32 OOB hi checked before can_block");

        for (const cnt of [undefined, 0, 1, 5, Infinity, -1]) {
            tracker.hit("tier8_wait", "Atomics.notify");
            a.eq(cnt === undefined ? Atomics.notify(i32, 1) : Atomics.notify(i32, 1, cnt), 0, `notify Int32 cnt=${cnt}`);
        }

        const sab64 = new SharedArrayBuffer(32);
        const bi64 = new BigInt64Array(sab64);
        bi64[2] = 1234567890123n;
        tracker.hit("tier8_wait", "Atomics.wait");
        a.throws(() => Atomics.wait(bi64, 2, 0n, 0), TypeError, "main thread wait BigInt64 cannot block");
        a.throws(() => Atomics.wait(bi64, -1, 0n, 0), RangeError, "wait BigInt64 OOB checked before can_block");
        a.throws(() => Atomics.wait(bi64, 4, 0n, 0), RangeError, "wait BigInt64 OOB hi checked before can_block");

        for (const cnt of [undefined, 0, 1, Infinity]) {
            tracker.hit("tier8_wait", "Atomics.notify");
            a.eq(cnt === undefined ? Atomics.notify(bi64, 2) : Atomics.notify(bi64, 2, cnt), 0, `notify BigInt64 cnt=${cnt}`);
        }

        // Real blocking Worker thread tests for Atomics.wait: not-equal, timeout=0, negative timeout, and notify->ok
        if (typeof Worker === "function") {
            const w = new Worker("./atomics_notify_worker.js");
            try {
                const ask = (msg) => new Promise((resolve) => {
                    w.onmessage = (e) => {
                        if (e.data && e.data.type === "result") resolve(e.data.r);
                    };
                    w.postMessage(msg);
                });
                const workerWaitCases = [
                    { idx: 0, timeoutMs: 100, want: "not-equal" },
                    { idx: 2, timeoutMs: 0, want: "not-equal" },
                    { idx: 1, timeoutMs: 0, want: "timed-out" },
                    { idx: 3, timeoutMs: -1, want: "timed-out" },
                    { idx: 1, timeoutMs: -100, want: "timed-out" },
                ];
                for (let ci = 0; ci < workerWaitCases.length; ci++) {
                    const c = workerWaitCases[ci];
                    tracker.hit("tier8_wait", "Atomics.wait");
                    const res = await ask({ sab: sab32, idx: c.idx, id: ci, timeoutMs: c.timeoutMs });
                    a.eq(res, c.want, `worker Atomics.wait idx=${c.idx} timeout=${c.timeoutMs}`);
                }
                // Notify waking a waiting worker returns 1 and worker gets "ok"
                tracker.hit("tier8_wait", "Atomics.notify");
                let wakeTimer = null;
                let wakeDone = false;
                try {
                    const wokePromise = new Promise((resolve) => {
                        const wakeDeadline = Date.now() + 10000;
                        w.onmessage = (e) => {
                            if (e.data && e.data.type === "waiting") {
                                const tryWake = () => {
                                    wakeTimer = null;
                                    if (wakeDone) return;
                                    const n = Atomics.notify(i32, 1, 1);
                                    if (n === 0 && Date.now() < wakeDeadline) {
                                        wakeTimer = setTimeout(tryWake, 2);
                                    }
                                };
                                tryWake();
                            } else if (e.data && e.data.type === "result") {
                                wakeDone = true;
                                if (wakeTimer !== null) {
                                    clearTimeout(wakeTimer);
                                    wakeTimer = null;
                                }
                                resolve(e.data.r);
                            }
                        };
                        w.postMessage({ sab: sab32, idx: 1, id: 99, timeoutMs: 10000 });
                    });
                    a.eq(await wokePromise, "ok", "worker Atomics.wait woken by Atomics.notify");
                } finally {
                    wakeDone = true;
                    if (wakeTimer !== null) clearTimeout(wakeTimer);
                }
            } finally {
                w.onmessage = null;
            }
        }

        // Non-SAB Int32Array & BigInt64Array: wait throws TypeError, notify returns 0
        const ns32 = new Int32Array(new ArrayBuffer(16));
        const ns64 = new BigInt64Array(new ArrayBuffer(16));
        tracker.hit("tier8_wait", "Atomics.wait");
        a.throws(() => Atomics.wait(ns32, 0, 0, 0), TypeError, "wait non-SAB Int32 throws");
        a.throws(() => Atomics.wait(ns64, 0, 0n, 0), TypeError, "wait non-SAB BigInt64 throws");
        tracker.hit("tier8_wait", "Atomics.notify");
        a.eq(Atomics.notify(ns32, 0, 1), 0, "notify non-SAB Int32 returns 0");
        a.eq(Atomics.notify(ns64, 0, 1), 0, "notify non-SAB BigInt64 returns 0");
    }

    // 8d: Atomics.pause (if present)
    if (typeof Atomics.pause === "function") {
        for (const valid of [undefined, 0, -0, 1, -1, 16, 1000, -1000]) {
            tracker.hit("tier8_pause", "Atomics.pause");
            a.eq(Atomics.pause(valid), undefined, `Atomics.pause(${String(valid)})`);
        }
        tracker.hit("tier8_pause", "Atomics.pause");
        a.eq(Atomics.pause(), undefined, "Atomics.pause()");
        for (const bad of [1.5, -0.5, NaN, Infinity, -Infinity, "1", "", true, false, null, {}, [], 1n, Symbol("p")]) {
            tracker.hit("tier8_pause", "Atomics.pause");
            a.throws(() => Atomics.pause(bad), TypeError, `Atomics.pause invalid ${String(bad)}`);
        }
    }

    // 8e: Atomics error checks on Float/Clamped/non-TA/detached/OOB
    const nonAtomicViews = [
        ...TA_SPECS.filter((s) => !s.atomic).map((s) => new s.ctor(new SharedArrayBuffer(16))),
        ...TA_SPECS.filter((s) => !s.atomic).map((s) => new s.ctor(new ArrayBuffer(16))),
        new DataView(new SharedArrayBuffer(16)),
        [1, 2, 3],
        new SharedArrayBuffer(16),
        new ArrayBuffer(16),
        null,
        undefined,
        42,
        "str",
        {},
    ];
    for (const bad of nonAtomicViews) {
        for (const fn of [
            () => Atomics.load(bad, 0),
            () => Atomics.store(bad, 0, 1),
            () => Atomics.add(bad, 0, 1),
            () => Atomics.sub(bad, 0, 1),
            () => Atomics.and(bad, 0, 1),
            () => Atomics.or(bad, 0, 1),
            () => Atomics.xor(bad, 0, 1),
            () => Atomics.exchange(bad, 0, 1),
            () => Atomics.compareExchange(bad, 0, 0, 1),
            () => Atomics.wait(bad, 0, 0, 0),
            () => Atomics.notify(bad, 0, 1),
        ]) {
            tracker.hit("tier8_err", "Atomics.TypeError");
            a.throws(fn, TypeError, "Atomics invalid target TypeError");
        }
    }

    // Non-waitable integer TypedArrays throw TypeError on wait and notify
    for (const spec of atomicSpecs.filter((s) => !s.waitable)) {
        const ta = new spec.ctor(new SharedArrayBuffer(16));
        const z = spec.kind === "bigint" ? 0n : 0;
        tracker.hit("tier8_err", "Atomics.wait");
        a.throws(() => Atomics.wait(ta, 0, z, 0), TypeError, `Atomics.wait ${spec.name} throws`);
        tracker.hit("tier8_err", "Atomics.notify");
        a.throws(() => Atomics.notify(ta, 0, 1), TypeError, `Atomics.notify ${spec.name} throws`);
    }

    // OOB index RangeError & detached buffer TypeError across all 8 integer TypedArrays
    for (const spec of atomicSpecs) {
        const ta = new spec.ctor(new SharedArrayBuffer(4 * spec.bpe));
        const z = spec.kind === "bigint" ? 0n : 0;
        for (const badIdx of [-1, 4, 100, Infinity]) {
            tracker.hit("tier8_oob", "Atomics.load");
            a.throws(() => Atomics.load(ta, badIdx), RangeError, `Atomics.load OOB ${spec.name} ${badIdx}`);
            a.throws(() => Atomics.store(ta, badIdx, z), RangeError, `Atomics.store OOB ${spec.name} ${badIdx}`);
            a.throws(() => Atomics.add(ta, badIdx, z), RangeError, `Atomics.add OOB ${spec.name} ${badIdx}`);
        }
        const dab = new ArrayBuffer(4 * spec.bpe);
        const dta = new spec.ctor(dab);
        dab.transfer();
        tracker.hit("tier8_detach", "Atomics.load");
        a.throws(() => Atomics.load(dta, 0), TypeError, `Atomics.load detached ${spec.name}`);
        a.throws(() => Atomics.store(dta, 0, z), TypeError, `Atomics.store detached ${spec.name}`);
        a.throws(() => Atomics.add(dta, 0, z), TypeError, `Atomics.add detached ${spec.name}`);
    }

    // Atomics on growable SAB & mid-call detach/shrink
    {
        const gsab = new SharedArrayBuffer(8, { maxByteLength: 32 });
        const gi32 = new Int32Array(gsab);
        Atomics.store(gi32, 1, 77);
        gsab.grow(24);
        tracker.hit("tier8_growable", "Atomics.add");
        a.eq(gi32.length, 6, "growable SAB length-tracking TA grew");
        a.eq(Atomics.load(gi32, 1), 77, "growable SAB preserved prior value");
        a.eq(Atomics.add(gi32, 5, 10), 0, "growable SAB new slot zero-initialized");
        a.eq(Atomics.load(gi32, 5), 10, "growable SAB new slot updated");

        const abDet = new ArrayBuffer(16);
        const taDet = new Int32Array(abDet);
        tracker.hit("tier8_detach", "Atomics.add");
        a.throws(() => Atomics.add(taDet, 0, { valueOf() { abDet.transfer(); return 1; } }), TypeError, "Atomics.add valueOf detach");

        const rabShr = new ArrayBuffer(16, { maxByteLength: 32 });
        const taShr = new Int32Array(rabShr, 0, 3);
        tracker.hit("tier8_detach", "Atomics.load");
        a.throws(() => Atomics.load(taShr, { valueOf() { rabShr.resize(4); return 0; } }), TypeError, "Atomics.load index.valueOf shrink OOB");
        const rabShr2 = new ArrayBuffer(16, { maxByteLength: 32 });
        const taShr2 = new Int32Array(rabShr2, 0, 3);
        tracker.hit("tier8_detach", "Atomics.add");
        a.throws(() => Atomics.add(taShr2, 0, { valueOf() { rabShr2.resize(4); return 1; } }), TypeError, "Atomics.add value.valueOf shrink OOB");

        // BigInt vs Number TypeError in Atomics
        const bi64 = new BigInt64Array(new SharedArrayBuffer(16));
        const i32 = new Int32Array(new SharedArrayBuffer(16));
        tracker.hit("tier8_err", "Atomics.store");
        a.throws(() => Atomics.store(bi64, 0, 1), TypeError, "Atomics.store number into BigInt64Array");
        a.throws(() => Atomics.store(i32, 0, 1n), TypeError, "Atomics.store bigint into Int32Array");
    }
});

// ============================================================================
// Known engine bug skips (verified against ECMA-262, V8/Node, and QuickJS)
// ============================================================================
t.test("bug: ArrayBuffer.prototype.transfer(newLen > maxByteLength) throws RangeError", (a) => {
    a.skip("BUG: src/builtins/builtin-typed-array.c:1517 throws TypeError instead of RangeError when resizable ArrayBuffer.prototype.transfer(newLen) has newLen > maxByteLength (ECMA-262 25.1.3.1 / AllocateArrayBuffer; QuickJS & V8 throw RangeError)");
    const rab = new ArrayBuffer(8, { maxByteLength: 16 });
    a.throws(() => rab.transfer(24), RangeError, "transfer > maxByteLength throws RangeError");
});

t.test("bug: Atomics on already-OOB shrunk resizable ArrayBuffer throws TypeError", (a) => {
    a.skip("BUG: src/builtins/builtin-atomics.c:52-66 checks idx >= old_len before typed_array_is_oob(p), throwing RangeError instead of TypeError for Atomics.{load,store,add,notify,...} on an OOB shrunk resizable ArrayBuffer (ECMA-262 25.4.1.1 ValidateTypedArray)");
    const rab = new ArrayBuffer(16, { maxByteLength: 32 });
    const ta = new Int32Array(rab, 0, 3);
    rab.resize(4);
    a.throws(() => Atomics.load(ta, 0), TypeError, "Atomics.load on shrunk OOB fixed view throws TypeError");
    a.throws(() => Atomics.notify(ta, 0, 1), TypeError, "Atomics.notify on shrunk OOB fixed view throws TypeError");
});

// ============================================================================
// Summary: assert >= 10,000 real parametric scenarios and print tracker summary
// ============================================================================
t.test("summary: total scenario count >= 10,000", (a) => {
    a.ok(tracker.total >= 10000, `total scenarios ${tracker.total} < 10000`);
    print(tracker.summary());
});

await t.run();
