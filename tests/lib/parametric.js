// Shared deterministic parametric testing utilities for core JS builtins and dyna:* modules.
import { SAN } from "./kit.js";

export { SAN };

export function makeRng(seed) {
    let s = (seed >>> 0) || 1;
    const next = () => {
        s ^= s << 13; s >>>= 0;
        s ^= s >>> 17; s >>>= 0;
        s ^= s << 5; s >>>= 0;
        return s;
    };
    return {
        u32: next,
        int(n) { return n <= 1 ? 0 : next() % n; },
        range(lo, hi) { return lo + (next() % (hi - lo + 1)); },
        bool() { return (next() & 1) === 1; },
        float() { return (next() >>> 0) / 4294967296; },
        pick(arr) { return arr[next() % arr.length]; },
        bytes(len) {
            const u = new Uint8Array(len);
            for (let i = 0; i < len; i++) u[i] = next() & 0xff;
            return u;
        },
        ascii(len) {
            let out = "";
            for (let i = 0; i < len; i++) out += String.fromCharCode(32 + (next() % 95));
            return out;
        },
        wideStr(len) {
            const pool = [
                "a", "Z", "0", " ", "\n", "\t", "\\", "\"", "'", "/", "-", "_",
                "é", "ß", "ÿ", "中", "日", "Ω", "α", "😀", "🚀", "\uD83D", "\uDE00", "\u0000",
            ];
            let out = "";
            for (let i = 0; i < len; i++) out += pool[next() % pool.length];
            return out;
        },
    };
}

export const EDGE_INTS = [
    0, 1, -1, 2, -2, 7, 8, 15, 16, 31, 32, 63, 64, 127, 128, 255, 256,
    32767, 32768, -32768, 65535, 65536, 0x7fffffff, -0x80000000, 0xffffffff,
    Number.MAX_SAFE_INTEGER, Number.MIN_SAFE_INTEGER,
];

export const EDGE_FLOATS = [
    0, -0, 1, -1, 0.5, -0.5, 0.1, 0.2, 0.3, Math.PI, Math.E, Math.SQRT2,
    1e-308, 5e-324, 2.2250738585072014e-308, 1e308, Number.MAX_VALUE, Number.MIN_VALUE,
    Number.EPSILON, Infinity, -Infinity, NaN,
];

export const EDGE_STRINGS = [
    "", " ", "\t\r\n", "a", "A", "0", "-0", "foo", "FOO", "Hello, World!",
    "a\0b", "\\\"'\n\r\t\b\f", "café", "naïve", "ß", "Ω", "中文日本語",
    "😀🚀👨‍👩‍👧‍👦", "\uD83D", "\uDE00", "\uD83D\uD83D", "\uDE00\uD83D",
    "\u2028\u2029\uFEFF", "a".repeat(64), "é".repeat(40), "中".repeat(40),
    "__proto__", "constructor", "prototype", "toString", "valueOf",
];

export const EDGE_BYTES = [
    new Uint8Array(0),
    new Uint8Array([0]),
    new Uint8Array([0xff]),
    new Uint8Array([0, 1, 2, 3, 4, 5, 6, 7]),
    new Uint8Array([0x00, 0x7f, 0x80, 0xfe, 0xff]),
    new Uint8Array(Array.from({ length: 64 }, (_, i) => (i * 37) & 0xff)),
    new Uint8Array(Array.from({ length: 257 }, (_, i) => i & 0xff)),
];

export const BAD_INPUTS = [
    undefined, null, false, true, 0, -1, NaN, Infinity, "", "bad",
    {}, [], () => {}, Symbol("x"), 1n,
];

export function sameValue(a, b) {
    if (Object.is(a, b)) return true;
    if (typeof a !== typeof b || a === null || b === null || typeof a !== "object") return false;
    if (ArrayBuffer.isView(a) && ArrayBuffer.isView(b)) {
        if (a.constructor !== b.constructor || a.byteLength !== b.byteLength) return false;
        const ua = new Uint8Array(a.buffer, a.byteOffset, a.byteLength);
        const ub = new Uint8Array(b.buffer, b.byteOffset, b.byteLength);
        for (let i = 0; i < ua.length; i++) if (ua[i] !== ub[i]) return false;
        return true;
    }
    if (Array.isArray(a) !== Array.isArray(b)) return false;
    if (Array.isArray(a)) {
        if (a.length !== b.length) return false;
        for (let i = 0; i < a.length; i++) if (!sameValue(a[i], b[i])) return false;
        return true;
    }
    const ka = Reflect.ownKeys(a), kb = Reflect.ownKeys(b);
    if (ka.length !== kb.length) return false;
    for (let i = 0; i < ka.length; i++) {
        if (ka[i] !== kb[i]) return false;
        if (!sameValue(a[ka[i]], b[kb[i]])) return false;
    }
    return true;
}

export function createTracker(suiteName) {
    let total = 0;
    const tiers = Object.create(null);
    const covered = new Set();
    return {
        hit(tier, apiName) {
            total++;
            tiers[tier] = (tiers[tier] || 0) + 1;
            if (apiName) covered.add(apiName);
        },
        hitN(tier, n, apiName) {
            total += n;
            tiers[tier] = (tiers[tier] || 0) + n;
            if (apiName) covered.add(apiName);
        },
        get total() { return total; },
        get covered() { return covered; },
        summary() {
            const parts = Object.entries(tiers).map(([k, v]) => `${k}=${v}`).join(", ");
            return `${suiteName}: total=${total} scenarios, apis=${covered.size} (${parts})`;
        },
    };
}

export function expectThrows(a, fn, errTypes, msg) {
    try {
        fn();
    } catch (e) {
        if (!errTypes) return e;
        const list = Array.isArray(errTypes) ? errTypes : [errTypes];
        const ok = list.some((T) => e instanceof T || (typeof T === "string" && e && e.name === T));
        if (!ok) a.fail(`${msg}: wrong error ${e && e.name}: ${e}`);
        return e;
    }
    a.fail(`${msg}: expected exception`);
    return null;
}

export function sanScale(fullCount, sanCount) {
    return SAN ? sanCount : fullCount;
}
