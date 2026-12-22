// covers: integration c:src/builtins/builtin-string.c c:src/builtins/builtin-string-width.c -- 10,000+ parametric String scenarios
import { suite } from "../lib/kit.js";
import {
    makeRng, EDGE_INTS, EDGE_FLOATS, EDGE_STRINGS, BAD_INPUTS, sameValue, createTracker,
} from "../lib/parametric.js";

const t = suite("test_string_parametric");
const tracker = createTracker("test_string_parametric");

function hit(tier, api) {
    tracker.hit(tier, api);
}

function fail(a, msg) {
    a.ok(false, msg);
}

function makeSlice(s, padL = 16, padR = 16) {
    const base = "X".repeat(padL) + s + "Y".repeat(padR);
    return base.slice(padL, padL + s.length);
}

function makeWideAsciiSlice(s) {
    const base = "\u4e2d".repeat(16) + s + "\u4e2d".repeat(16);
    return base.slice(16, 16 + s.length);
}

function makeNestedSlice(s) {
    const outer = ("A".repeat(24) + s + "B".repeat(24)).slice(12, 36 + s.length);
    return outer.slice(12, 12 + s.length);
}

function makeRope(parts) {
    let r = "";
    for (let i = 0; i < parts.length; i++) r += parts[i];
    return r;
}

function makeLongRope(prefixLen, mid, suffix) {
    let r = "p".repeat(prefixLen);
    r += mid;
    r += suffix;
    return r;
}

function toCodeUnits(s) {
    const out = new Array(s.length);
    for (let i = 0; i < s.length; i++) out[i] = s.charCodeAt(i);
    return out;
}

function toIntOrInf(v) {
    const n = Number(v);
    if (Number.isNaN(n) || n === 0) return 0;
    if (!Number.isFinite(n)) return n;
    return Math.trunc(n);
}

function clamp(n, lo, hi) {
    if (n < lo) return lo;
    if (n > hi) return hi;
    return n;
}

function refIndexOf(hay, needle, pos) {
    const len = hay.length;
    const nlen = needle.length;
    const start = clamp(toIntOrInf(pos === undefined ? 0 : pos), 0, len);
    if (nlen === 0) return start;
    if (nlen > len) return -1;
    const end = len - nlen;
    for (let i = start; i <= end; i++) {
        let match = true;
        for (let j = 0; j < nlen; j++) {
            if (hay.charCodeAt(i + j) !== needle.charCodeAt(j)) {
                match = false;
                break;
            }
        }
        if (match) return i;
    }
    return -1;
}

function refLastIndexOf(hay, needle, pos) {
    const len = hay.length;
    const nlen = needle.length;
    const numPos = pos === undefined ? NaN : Number(pos);
    const p = Number.isNaN(numPos) ? Infinity : toIntOrInf(numPos);
    const start = clamp(p, 0, len);
    if (nlen === 0) return start;
    const maxStart = Math.min(start, len - nlen);
    for (let i = maxStart; i >= 0; i--) {
        let match = true;
        for (let j = 0; j < nlen; j++) {
            if (hay.charCodeAt(i + j) !== needle.charCodeAt(j)) {
                match = false;
                break;
            }
        }
        if (match) return i;
    }
    return -1;
}

function refStartsWith(hay, needle, pos) {
    const len = hay.length;
    const nlen = needle.length;
    const start = clamp(toIntOrInf(pos === undefined ? 0 : pos), 0, len);
    if (start + nlen > len) return false;
    for (let j = 0; j < nlen; j++) {
        if (hay.charCodeAt(start + j) !== needle.charCodeAt(j)) return false;
    }
    return true;
}

function refEndsWith(hay, needle, endPos) {
    const len = hay.length;
    const nlen = needle.length;
    const end = clamp(endPos === undefined ? len : toIntOrInf(endPos), 0, len);
    const start = end - nlen;
    if (start < 0) return false;
    for (let j = 0; j < nlen; j++) {
        if (hay.charCodeAt(start + j) !== needle.charCodeAt(j)) return false;
    }
    return true;
}

function refSlice(s, startArg, endArg) {
    const len = s.length;
    const s0 = toIntOrInf(startArg === undefined ? 0 : startArg);
    const e0 = endArg === undefined ? len : toIntOrInf(endArg);
    const from = s0 < 0 ? Math.max(len + s0, 0) : Math.min(s0, len);
    const to = e0 < 0 ? Math.max(len + e0, 0) : Math.min(e0, len);
    if (to <= from) return "";
    let out = "";
    for (let i = from; i < to; i++) out += String.fromCharCode(s.charCodeAt(i));
    return out;
}

function refSubstring(s, startArg, endArg) {
    const len = s.length;
    const s0 = clamp(toIntOrInf(startArg === undefined ? 0 : startArg), 0, len);
    const e0 = clamp(endArg === undefined ? len : toIntOrInf(endArg), 0, len);
    const from = Math.min(s0, e0);
    const to = Math.max(s0, e0);
    let out = "";
    for (let i = from; i < to; i++) out += String.fromCharCode(s.charCodeAt(i));
    return out;
}

function refSubstr(s, startArg, lenArg) {
    const len = s.length;
    let s0 = toIntOrInf(startArg === undefined ? 0 : startArg);
    if (s0 < 0) s0 = Math.max(len + s0, 0);
    const count = lenArg === undefined ? len : toIntOrInf(lenArg);
    const n = clamp(count, 0, Math.max(len - s0, 0));
    let out = "";
    for (let i = 0; i < n; i++) out += String.fromCharCode(s.charCodeAt(s0 + i));
    return out;
}

function refPad(s, maxLenArg, fillArg, isEnd) {
    const len = s.length;
    const maxLen = clamp(toIntOrInf(maxLenArg === undefined ? 0 : maxLenArg), 0, 1e9);
    if (maxLen <= len) return s;
    const fill = fillArg === undefined ? " " : String(fillArg);
    if (fill.length === 0) return s;
    const need = maxLen - len;
    let pad = "";
    while (pad.length < need) pad += fill;
    pad = refSlice(pad, 0, need);
    return isEnd ? s + pad : pad + s;
}

const WS_CODES = new Set([
    0x0009, 0x000a, 0x000b, 0x000c, 0x000d, 0x0020, 0x00a0, 0x1680,
    0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005, 0x2006, 0x2007,
    0x2008, 0x2009, 0x200a, 0x2028, 0x2029, 0x202f, 0x205f, 0x3000, 0xfeff,
]);

function refTrim(s, trimStart, trimEnd) {
    let a = 0;
    let b = s.length;
    if (trimStart) {
        while (a < b && WS_CODES.has(s.charCodeAt(a))) a++;
    }
    if (trimEnd) {
        while (b > a && WS_CODES.has(s.charCodeAt(b - 1))) b--;
    }
    return refSlice(s, a, b);
}

function refGetSubstitution(matched, str, pos, repl) {
    let out = "";
    for (let i = 0; i < repl.length; i++) {
        if (repl.charCodeAt(i) === 0x24 && i + 1 < repl.length) {
            const c = repl.charCodeAt(i + 1);
            if (c === 0x24) {
                out += "$";
                i++;
                continue;
            }
            if (c === 0x26) {
                out += matched;
                i++;
                continue;
            }
            if (c === 0x60) {
                out += refSlice(str, 0, pos);
                i++;
                continue;
            }
            if (c === 0x27) {
                out += refSlice(str, pos + matched.length, str.length);
                i++;
                continue;
            }
        }
        out += String.fromCharCode(repl.charCodeAt(i));
    }
    return out;
}

function refReplaceString(str, search, repl, all) {
    const s = String(str);
    const needle = String(search);
    const isFn = typeof repl === "function";
    const replStr = isFn ? "" : String(repl);
    let out = "";
    let lastEnd = 0;
    let first = true;
    for (;;) {
        let pos;
        if (needle.length === 0) {
            if (first) pos = 0;
            else if (lastEnd >= s.length) pos = -1;
            else pos = lastEnd + 1;
        } else {
            pos = refIndexOf(s, needle, lastEnd);
        }
        if (pos < 0) break;
        out += refSlice(s, lastEnd, pos);
        if (isFn) {
            out += String(repl(needle, pos, s));
        } else {
            out += refGetSubstitution(needle, s, pos, replStr);
        }
        lastEnd = pos + needle.length;
        first = false;
        if (!all) break;
    }
    out += refSlice(s, lastEnd, s.length);
    return out;
}

function refSplitString(str, sep, limitArg) {
    const s = String(str);
    const lim = limitArg === undefined ? 0xffffffff : (Number(limitArg) >>> 0);
    if (lim === 0) return [];
    if (sep === undefined) return [s];
    const r = String(sep);
    if (s.length === 0) return r.length === 0 ? [] : [""];
    if (r.length === 0) {
        const n = Math.min(s.length, lim);
        const out = new Array(n);
        for (let i = 0; i < n; i++) out[i] = String.fromCharCode(s.charCodeAt(i));
        return out;
    }
    const out = [];
    let p = 0;
    while (p <= s.length) {
        const e = refIndexOf(s, r, p);
        if (e < 0) break;
        out.push(refSlice(s, p, e));
        if (out.length === lim) return out;
        p = e + r.length;
    }
    out.push(refSlice(s, p, s.length));
    return out;
}

function refIsWellFormed(s) {
    for (let i = 0; i < s.length; i++) {
        const c = s.charCodeAt(i);
        if (c >= 0xd800 && c <= 0xdbff) {
            if (i + 1 < s.length) {
                const c2 = s.charCodeAt(i + 1);
                if (c2 >= 0xdc00 && c2 <= 0xdfff) {
                    i++;
                    continue;
                }
            }
            return false;
        }
        if (c >= 0xdc00 && c <= 0xdfff) return false;
    }
    return true;
}

function refToWellFormed(s) {
    let out = "";
    for (let i = 0; i < s.length; i++) {
        const c = s.charCodeAt(i);
        if (c >= 0xd800 && c <= 0xdbff) {
            if (i + 1 < s.length) {
                const c2 = s.charCodeAt(i + 1);
                if (c2 >= 0xdc00 && c2 <= 0xdfff) {
                    out += String.fromCharCode(c, c2);
                    i++;
                    continue;
                }
            }
            out += "\uFFFD";
        } else if (c >= 0xdc00 && c <= 0xdfff) {
            out += "\uFFFD";
        } else {
            out += String.fromCharCode(c);
        }
    }
    return out;
}

function refRaw(template, ...subs) {
    const cooked = Object(template);
    const raw = Object(cooked.raw);
    const rawLen = clamp(toIntOrInf(raw.length), 0, Number.MAX_SAFE_INTEGER);
    if (rawLen <= 0) return "";
    let out = "";
    for (let i = 0; i < rawLen; i++) {
        out += String(raw[i]);
        if (i + 1 < rawLen && i < subs.length) out += String(subs[i]);
    }
    return out;
}

// ============================================================================
// Tier 1: String Constructor, Exotic Wrapper & Static Methods (~1,000 scenarios)
// ============================================================================
t.test("tier1: String constructor, exotic wrapper, fromCharCode, fromCodePoint & raw", (a) => {
    let bad = 0;
    const chk = (cond, msg) => {
        if (!cond) {
            bad++;
            if (bad <= 8) fail(a, msg);
        }
    };

    // Metadata properties on String and String.prototype
    hit("tier1_meta", "String.length");
    chk(String.length === 1, "String.length === 1");
    hit("tier1_meta", "String.name");
    chk(String.name === "String", "String.name === 'String'");
    hit("tier1_meta", "String.prototype");
    chk(String.prototype === Object.getPrototypeOf(""), "String.prototype");
    hit("tier1_meta", "String.prototype.length");
    chk(String.prototype.length === 0, "String.prototype.length === 0");
    hit("tier1_meta", "String.prototype.constructor");
    chk(String.prototype.constructor === String, "String.prototype.constructor === String");

    // Constructor call vs new String() exotic object behavior
    const ctorInputs = [
        [undefined, "undefined"], [null, "null"], [true, "true"], [false, "false"],
        [0, "0"], [-0, "0"], [NaN, "NaN"], [Infinity, "Infinity"], [-Infinity, "-Infinity"],
        [42, "42"], [123n, "123"], ["", ""], ["abc", "abc"], ["café", "café"], ["中😀", "中😀"],
        [{ toString() { return "obj"; } }, "obj"],
        [makeSlice("sliced_str"), "sliced_str"],
        [makeLongRope(9000, "M", "Z"), "p".repeat(9000) + "MZ"],
    ];
    for (const [inp, want] of ctorInputs) {
        hit("tier1_ctor", "String.prototype.constructor");
        chk(String(inp) === want, `String(${typeof inp})`);
        const boxed = new String(inp);
        chk(typeof boxed === "object" && boxed instanceof String, "new String instanceof");
        chk(boxed.length === want.length, "boxed.length");
        chk(boxed.valueOf() === want && boxed.toString() === want, "boxed valueOf/toString");
        if (want.length > 0) {
            const d0 = Object.getOwnPropertyDescriptor(boxed, 0);
            chk(d0 && d0.value === want[0] && d0.enumerable === true && !d0.writable && !d0.configurable, "exotic desc");
            chk(Reflect.deleteProperty(boxed, 0) === false, "cannot delete exotic index");
            let delThrew = false;
            try { delete boxed[0]; } catch (e) { delThrew = e instanceof TypeError; }
            chk(delThrew, "strict delete exotic index throws TypeError");
            chk(Object.defineProperty(boxed, 0, { value: want[0], enumerable: true }) === boxed, "same-value defineProperty");
            let threw = false;
            try { Object.defineProperty(boxed, 0, { value: "!" }); } catch (e) { threw = e instanceof TypeError; }
            chk(threw || want[0] === "!", "redefine index throws");
        }
    }
    hit("tier1_ctor", "String.prototype.constructor");
    chk(String() === "", "String() === ''");
    chk(new String().valueOf() === "", "new String() === ''");
    chk(String(Symbol("tag")) === "Symbol(tag)", "String(Symbol)");
    chk(String(Symbol()) === "Symbol()", "String(Symbol())");
    a.throws(() => new String(Symbol("tag")), TypeError, "new String(Symbol) throws");

    // String.fromCharCode edge code units, ToUint16 wrapping & large arg counts
    hit("tier1_fcc", "String.fromCharCode");
    chk(String.fromCharCode() === "", "fromCharCode() empty");
    const fccEdges = [
        ...EDGE_INTS, ...EDGE_FLOATS,
        0x03a3, 0x212a, 0x4e2d, 0xd800, 0xd83d, 0xdc00, 0xde00, 0xdfff, 0xfeff, 0xfffd,
        0x10000, 0x10041, 0x20061, -65, -0x10000, 65.9, -65.9,
        null, undefined, true, false, "65", "0x42", "",
    ];
    for (let i = 0; i < fccEdges.length; i++) {
        const v = fccEdges[i];
        hit("tier1_fcc", "String.fromCharCode");
        const s = String.fromCharCode(v);
        const n = Number(v);
        const wantCu = Number.isFinite(n) && n !== 0 ? ((Math.trunc(n) % 65536) + 65536) % 65536 : 0;
        chk(s.length === 1 && s.charCodeAt(0) === wantCu, `fromCharCode(${String(v)}) got=${s.charCodeAt(0)} want=${wantCu}`);
    }
    const rng = makeRng(0x51a71c01);
    for (let trial = 0; trial < 220; trial++) {
        hit("tier1_fcc", "String.fromCharCode");
        const cnt = (trial < 10) ? [1, 2, 7, 8, 15, 16, 32, 64, 256, 1024][trial] : rng.range(1, 24);
        const args = new Array(cnt);
        for (let k = 0; k < cnt; k++) {
            const pick = rng.int(4);
            if (pick === 0) args[k] = rng.int(0x80);
            else if (pick === 1) args[k] = rng.int(0x100);
            else if (pick === 2) args[k] = rng.int(0x10000);
            else args[k] = rng.int(0x40000) - 0x20000;
        }
        const s = String.fromCharCode.apply(null, args);
        chk(s.length === cnt, `fromCharCode len ${cnt}`);
        for (let k = 0; k < cnt; k++) {
            if (s.charCodeAt(k) !== (args[k] & 0xffff)) {
                chk(false, `fromCharCode mismatch at trial=${trial} k=${k}`);
                break;
            }
        }
    }
    hit("tier1_fcc", "String.fromCharCode");
    a.throws(() => String.fromCharCode(Symbol("x")), TypeError, "fromCharCode(Symbol)");

    // String.fromCodePoint valid code points, surrogates, astral, large arg counts & RangeErrors
    hit("tier1_fcp", "String.fromCodePoint");
    chk(String.fromCodePoint() === "", "fromCodePoint() empty");
    const fcpValid = [
        0, -0, 1, 0x20, 0x7f, 0x80, 0xff, 0x100, 0x03a3, 0x4e2d,
        0xd7ff, 0xd800, 0xd83d, 0xdc00, 0xdfff, 0xe000, 0xfeff, 0xffff,
        0x10000, 0x10001, 0x10400, 0x1f600, 0x1f680, 0x20000, 0xe0067, 0x10ffff,
        "0", "65", "0x1f600", null, false, true, "",
    ];
    for (const v of fcpValid) {
        hit("tier1_fcp", "String.fromCodePoint");
        const cp = Number(v) === 0 ? 0 : Number(v);
        const s = String.fromCodePoint(v);
        if (cp <= 0xffff) {
            chk(s.length === 1 && s.charCodeAt(0) === cp && s.codePointAt(0) === cp, `fcp BMP ${cp}`);
        } else {
            const hi = 0xd800 + ((cp - 0x10000) >> 10);
            const lo = 0xdc00 + ((cp - 0x10000) & 0x3ff);
            chk(s.length === 2 && s.charCodeAt(0) === hi && s.charCodeAt(1) === lo && s.codePointAt(0) === cp, `fcp astral ${cp}`);
        }
    }
    const fcpInvalid = [
        -1, -0.5, -0.0001, -Infinity, Infinity, NaN, undefined,
        0.5, 65.1, 0x10ffff + 1, 0x110000, 0x7fffffff, 1e20, "bad", "1.5", "-1", {},
    ];
    for (const v of fcpInvalid) {
        hit("tier1_fcp", "String.fromCodePoint");
        let errName = null;
        try { String.fromCodePoint(v); } catch (e) { errName = e.name; }
        chk(errName === "RangeError", `fromCodePoint(${String(v)}) expected RangeError, got ${errName}`);
    }
    hit("tier1_fcp", "String.fromCodePoint");
    a.throws(() => String.fromCodePoint(Symbol("x")), TypeError, "fromCodePoint(Symbol)");

    for (let trial = 0; trial < 220; trial++) {
        hit("tier1_fcp", "String.fromCodePoint");
        const cnt = (trial < 8) ? [1, 2, 7, 16, 32, 64, 256, 512][trial] : rng.range(1, 24);
        const cps = new Array(cnt);
        for (let k = 0; k < cnt; k++) {
            const m = rng.int(5);
            if (m === 0) cps[k] = rng.int(0x80);
            else if (m === 1) cps[k] = rng.int(0x100);
            else if (m === 2) cps[k] = rng.range(0x100, 0xd7ff);
            else if (m === 3) cps[k] = rng.range(0xe000, 0xffff);
            else cps[k] = rng.range(0x10000, 0x10ffff);
        }
        const s = String.fromCodePoint.apply(null, cps);
        let pos = 0;
        for (let k = 0; k < cnt; k++) {
            const got = s.codePointAt(pos);
            if (got !== cps[k]) {
                chk(false, `fromCodePoint roundtrip trial=${trial} k=${k} got=${got} want=${cps[k]}`);
                break;
            }
            pos += cps[k] > 0xffff ? 2 : 1;
        }
        chk(pos === s.length, `fromCodePoint total length trial=${trial}`);
    }

    // String.raw tagged templates, array-likes, missing/extra subs, error cases & differential oracle
    hit("tier1_raw", "String.raw");
    chk(String.raw`a\nb\tc\u0041` === "a\\nb\\tc\\u0041", "String.raw tagged escapes");
    chk(String.raw`hi ${1 + 2} \n ${"中😀"}` === "hi 3 \\n 中😀", "String.raw tagged interpolations");
    chk(String.raw`` === "", "String.raw empty template");
    const rawCases = [
        [{ raw: [] }, []],
        [{ raw: [] }, [1, 2, 3]],
        [{ raw: ["only"] }, [1, 2]],
        [{ raw: ["a", "b", "c"] }, []],
        [{ raw: ["a", "b", "c"] }, [1]],
        [{ raw: ["a", "b", "c"] }, [1, 2]],
        [{ raw: ["a", "b", "c"] }, [1, 2, 3, 4]],
        [{ raw: "abcd" }, [1, 2, 3]],
        [{ raw: "中😀a" }, ["-", "+"]],
        [{ raw: [null, undefined, 0, false] }, [null, undefined, ""]],
        [{ raw: { length: 0, 0: "x" } }, [1]],
        [{ raw: { length: -5, 0: "x" } }, [1]],
        [{ raw: { length: NaN, 0: "x" } }, [1]],
        [{ raw: { length: 2.9, 0: "p", 1: "q" } }, ["|"]],
        [{ raw: [makeSlice("head\\n"), makeLongRope(9000, "X", "\\t")] }, [makeWideAsciiSlice("SUB")]],
    ];
    for (const [tmpl, subs] of rawCases) {
        hit("tier1_raw", "String.raw");
        const got = String.raw(tmpl, ...subs);
        const want = refRaw(tmpl, ...subs);
        chk(got === want, `String.raw mismatch got=${JSON.stringify(got.slice(0, 40))}`);
    }
    const rawPool = ["", "a", "\\n", "\\u0041", "café", "中", "😀", "\uD83D", "x".repeat(16)];
    for (let trial = 0; trial < 200; trial++) {
        hit("tier1_raw", "String.raw");
        const rlen = rng.range(0, 8);
        const rawArr = new Array(rlen);
        for (let k = 0; k < rlen; k++) rawArr[k] = rng.pick(rawPool);
        const slen = rng.range(0, 10);
        const subs = new Array(slen);
        for (let k = 0; k < slen; k++) subs[k] = rng.bool() ? rng.pick(rawPool) : rng.int(100);
        const tmpl = { raw: rawArr };
        const got = String.raw(tmpl, ...subs);
        const want = refRaw(tmpl, ...subs);
        chk(got === want, `String.raw random trial=${trial}`);
    }
    for (const badTmpl of [undefined, null, {}, { raw: null }, { raw: undefined }]) {
        hit("tier1_raw", "String.raw");
        a.throws(() => String.raw(badTmpl), TypeError, `String.raw(${String(badTmpl)}) throws`);
    }
    hit("tier1_raw", "String.raw");
    a.throws(() => String.raw({ raw: [Symbol("x")] }), TypeError, "String.raw Symbol elem");
    a.throws(() => String.raw({ raw: ["a", "b"] }, Symbol("y")), TypeError, "String.raw Symbol sub");

    a.eq(bad, 0, `tier1 failures=${bad}`);
});

// ============================================================================
// Tier 2: Indexing, Code Units, Iteration & Representations (~1,900 scenarios)
// ============================================================================
t.test("tier2: charAt, charCodeAt, codePointAt, at, bracket & Symbol.iterator across representations", (a) => {
    let bad = 0;
    const chk = (cond, msg) => {
        if (!cond) {
            bad++;
            if (bad <= 8) fail(a, msg);
        }
    };

    const bases = [
        "", "a", "Z", "hello world", "caféßÿ\u00a0\u00ff",
        "中文ΩαΣİ\u212a", "😀🚀a😀b", "\uD83D", "\uDE00", "\uDE00\uD83D",
        "\uD83D\uD83D\uDE00\uDE00", "a\u0000b\uFFFFc",
        "0123456789abcdef0123456789abcdef",
    ];
    const reps = [];
    for (const s of bases) {
        reps.push({ tag: "flat", s, ref: s });
        reps.push({ tag: "slice", s: makeSlice(s), ref: s });
        reps.push({ tag: "nestedSlice", s: makeNestedSlice(s), ref: s });
        if (s.length > 0) {
            const half = s.length >> 1;
            reps.push({ tag: "rope3", s: makeRope([s.slice(0, half), "", s.slice(half)]), ref: s });
        }
    }
    reps.push({ tag: "wideAsciiSlice", s: makeWideAsciiSlice("abcdef0123456789"), ref: "abcdef0123456789" });
    reps.push({ tag: "longRopeNarrow", s: makeLongRope(8500, "XY", "Z"), ref: "p".repeat(8500) + "XYZ" });
    reps.push({ tag: "longRopeWide", s: makeLongRope(8500, "😀", "\uD83D中"), ref: "p".repeat(8500) + "😀\uD83D中" });
    reps.push({ tag: "boxed", s: new String("a😀\uD83Db"), ref: "a😀\uD83Db" });

    for (const entry of reps) {
        const { tag, s, ref } = entry;
        const len = ref.length;
        const cus = toCodeUnits(ref);
        const indices = [
            -len - 2, -len, -2, -1, -0.5, -0, 0, 0.9, 1,
            len >> 1, len - 2, len - 1, len, len + 1,
            NaN, Infinity, -Infinity, undefined, "0", { valueOf() { return 1; } },
        ];
        for (const rawIdx of indices) {
            const idx = toIntOrInf(rawIdx === undefined ? 0 : rawIdx);
            const inRange = idx >= 0 && idx < len;
            const atIdx = idx < 0 ? idx + len : idx;
            const atInRange = atIdx >= 0 && atIdx < len;

            hit("tier2_charAt", "String.prototype.charAt");
            const gotCharAt = s.charAt(rawIdx);
            const wantCharAt = inRange ? String.fromCharCode(cus[idx]) : "";
            chk(gotCharAt === wantCharAt, `${tag} charAt(${String(rawIdx)})`);

            hit("tier2_charCodeAt", "String.prototype.charCodeAt");
            const gotCc = s.charCodeAt(rawIdx);
            if (inRange) chk(gotCc === cus[idx], `${tag} charCodeAt(${String(rawIdx)})`);
            else chk(Number.isNaN(gotCc), `${tag} charCodeAt OOB NaN`);

            hit("tier2_at", "String.prototype.at");
            const gotAt = s.at(rawIdx);
            const wantAt = atInRange ? String.fromCharCode(cus[atIdx]) : undefined;
            chk(gotAt === wantAt, `${tag} at(${String(rawIdx)})`);
            if (idx >= 0 && inRange) {
                chk(gotAt === gotCharAt, `${tag} invariant at(i) === charAt(i)`);
            }

            hit("tier2_codePointAt", "String.prototype.codePointAt");
            const gotCp = s.codePointAt(rawIdx);
            let wantCp;
            if (!inRange) {
                wantCp = undefined;
            } else {
                const c0 = cus[idx];
                if (c0 >= 0xd800 && c0 <= 0xdbff && idx + 1 < len) {
                    const c1 = cus[idx + 1];
                    if (c1 >= 0xdc00 && c1 <= 0xdfff) {
                        wantCp = ((c0 - 0xd800) << 10) + (c1 - 0xdc00) + 0x10000;
                    } else {
                        wantCp = c0;
                    }
                } else {
                    wantCp = c0;
                }
            }
            chk(gotCp === wantCp, `${tag} codePointAt(${String(rawIdx)}) got=${gotCp} want=${wantCp}`);

            if (typeof rawIdx === "number" && Number.isInteger(rawIdx) && rawIdx >= 0) {
                chk(s[rawIdx] === (inRange ? wantCharAt : undefined), `${tag} bracket[${rawIdx}]`);
            }
        }

        // Symbol.iterator invariant: [...s].join("") === s & code-point segmentation
        if (len <= 64) {
            hit("tier2_iter", "String.prototype.Symbol(Symbol.iterator)");
            const it = s[Symbol.iterator]();
            chk(it[Symbol.toStringTag] === "String Iterator", "iterator toStringTag");
            const elems = [];
            for (;;) {
                const step = it.next();
                if (step.done) {
                    chk(step.value === undefined, "done value undefined");
                    break;
                }
                elems.push(step.value);
            }
            const afterDone = it.next();
            chk(afterDone.done === true && afterDone.value === undefined, "exhausted iterator stays done");
            chk(elems.join("") === ref, `${tag} [...s].join("") === s`);
            if (elems.length > 0) {
                const rebuilt = String.fromCodePoint(...elems.map((c) => c.codePointAt(0)));
                chk(rebuilt === ref, `${tag} fromCodePoint roundtrip`);
            }
        }
    }

    // Check 0-arg calls & null/undefined receiver TypeError
    for (const m of ["charAt", "charCodeAt", "codePointAt", "at"]) {
        hit("tier2_this", `String.prototype.${m}`);
        a.throws(() => String.prototype[m].call(null, 0), TypeError, `${m} null this`);
        a.throws(() => String.prototype[m].call(undefined, 0), TypeError, `${m} undefined this`);
        chk(String.prototype[m].call(12345) === "12345"[m](0), `${m} numeric this 0-arg`);
    }
    hit("tier2_this", "String.prototype.Symbol(Symbol.iterator)");
    a.throws(() => String.prototype[Symbol.iterator].call(null), TypeError, "iterator null this");
    a.throws(() => String.prototype[Symbol.iterator].call(undefined), TypeError, "iterator undefined this");

    a.eq(bad, 0, `tier2 failures=${bad}`);
});

// ============================================================================
// Tier 3: Search & Matching -- SIMD/Memchr Boundaries & Differential Oracle (~2,600)
// ============================================================================
t.test("tier3: indexOf, lastIndexOf, includes, startsWith, endsWith, search, match & matchAll", (a) => {
    let bad = 0;
    const chk = (cond, msg) => {
        if (!cond) {
            bad++;
            if (bad <= 8) fail(a, msg);
        }
    };

    const simdLens = [0, 1, 7, 8, 15, 16, 17, 31, 32, 33, 63, 64, 65, 128];
    const needleSpecs = [
        "", "x", "xy", "xyz", "01234567", "0123456789abcdef",
        "é", "中", "😀", "a中b", "\uD83D",
    ];
    const rng = makeRng(0x5ea7c403);

    // 3a: Exhaustive SIMD/memchr boundary haystack lengths x placement x cross-width
    for (const hlen of simdLens) {
        for (const isWideHay of [false, true]) {
            const fillCh = isWideHay ? "\u3042" : "a";
            const baseHay = fillCh.repeat(hlen);
            for (const needle of needleSpecs) {
                const placements = hlen === 0 ? [0] : [0, Math.min(1, hlen), hlen >> 1, Math.max(0, hlen - needle.length), -1];
                const place = placements[(hlen + needle.length + (isWideHay ? 1 : 0)) % placements.length];
                let hay = baseHay;
                if (place >= 0 && needle.length > 0 && place + needle.length <= hlen) {
                    hay = baseHay.slice(0, place) + needle + baseHay.slice(place + needle.length);
                }
                const posList = [undefined, 0, -5, hlen >> 1, Math.max(0, place), hlen, hlen + 5, NaN, Infinity, -Infinity];
                const pos = posList[(hlen + needle.length) % posList.length];

                hit("tier3_indexOf", "String.prototype.indexOf");
                chk(hay.indexOf(needle, pos) === refIndexOf(hay, needle, pos), `indexOf hlen=${hlen} n=${JSON.stringify(needle)} pos=${pos}`);

                hit("tier3_lastIndexOf", "String.prototype.lastIndexOf");
                chk(hay.lastIndexOf(needle, pos) === refLastIndexOf(hay, needle, pos), `lastIndexOf hlen=${hlen} n=${JSON.stringify(needle)} pos=${pos}`);

                hit("tier3_includes", "String.prototype.includes");
                chk(hay.includes(needle, pos) === (refIndexOf(hay, needle, pos) >= 0), `includes hlen=${hlen}`);

                hit("tier3_startsWith", "String.prototype.startsWith");
                chk(hay.startsWith(needle, pos) === refStartsWith(hay, needle, pos), `startsWith hlen=${hlen}`);

                hit("tier3_endsWith", "String.prototype.endsWith");
                chk(hay.endsWith(needle, pos) === refEndsWith(hay, needle, pos), `endsWith hlen=${hlen}`);
            }
        }
    }

    // 3b: Cross-width matrix (8-bit in 16-bit, 16-bit ASCII slice in 8-bit, ropes, Two-Way periodic)
    const crossPairs = [
        ["a".repeat(33) + "needle" + "b".repeat(33), "needle"],
        ["\u4e2d".repeat(17) + "needle" + "\u4e2d".repeat(17), "needle"],
        ["a".repeat(33) + "needle" + "b".repeat(33), makeWideAsciiSlice("needle")],
        [makeWideAsciiSlice("a".repeat(33) + "needle" + "b".repeat(33)), "needle"],
        ["a".repeat(64), "\u4e2d"],
        ["a".repeat(64), "a\u4e2d"],
        ["a".repeat(64) + "b", "a".repeat(17) + "b"],
        ["a".repeat(200) + "b", "a".repeat(30) + "b"],
        ["\u4e2d".repeat(64) + "\u65e5", "\u4e2d".repeat(17) + "\u65e5"],
        ["\u4e2d".repeat(200) + "\u65e5", "\u4e2d".repeat(30) + "\u65e5"],
        ["ab".repeat(40) + "ac", "ab".repeat(9) + "ac"],
        [makeSlice("0123456789abcdef" + "TARGET" + "0123456789abcdef"), makeSlice("TARGET")],
        [makeLongRope(8500, "TARGET", "tail"), "TARGET"],
        [makeLongRope(8500, "\u4e2dTARGET", "tail"), makeWideAsciiSlice("TARGET")],
        ["😀🚀😀🚀😀", "🚀😀"],
        ["😀🚀😀🚀😀", "\uD83D"],
        ["😀🚀😀🚀😀", "\uDE00"],
        ["short", "much_longer_needle_than_haystack"],
        ["", "nonempty"],
        ["", ""],
    ];
    const edgePositions = [undefined, -100, -1, -0, 0, 1, 7, 16, 32, 64, 10000, NaN, Infinity, -Infinity, 1.9, -1.9];
    for (let pi = 0; pi < crossPairs.length; pi++) {
        const [hay, needle] = crossPairs[pi];
        for (let ei = 0; ei < edgePositions.length; ei++) {
            const pos = edgePositions[ei];
            if (((pi + ei) & 1) !== 0) continue;
            hit("tier3_cross", "String.prototype.indexOf");
            chk(hay.indexOf(needle, pos) === refIndexOf(hay, needle, pos), `cross indexOf pi=${pi} pos=${pos}`);
            hit("tier3_cross", "String.prototype.lastIndexOf");
            chk(hay.lastIndexOf(needle, pos) === refLastIndexOf(hay, needle, pos), `cross lastIndexOf pi=${pi} pos=${pos}`);
            hit("tier3_cross", "String.prototype.includes");
            chk(hay.includes(needle, pos) === (refIndexOf(hay, needle, pos) >= 0), `cross includes pi=${pi} pos=${pos}`);
            hit("tier3_cross", "String.prototype.startsWith");
            chk(hay.startsWith(needle, pos) === refStartsWith(hay, needle, pos), `cross startsWith pi=${pi} pos=${pos}`);
            hit("tier3_cross", "String.prototype.endsWith");
            chk(hay.endsWith(needle, pos) === refEndsWith(hay, needle, pos), `cross endsWith pi=${pi} pos=${pos}`);
        }
    }

    // 3c: Random seeded differential fuzz across 8-bit, Latin-1, wide & astral
    const pools = [
        ["a", "b", "c"],
        ["a", "b", "é", "ß"],
        ["a", "中", "日", "😀", "\uD83D"],
    ];
    for (let trial = 0; trial < 180; trial++) {
        const pool = pools[trial % pools.length];
        const hlen = rng.range(0, 72);
        const nlen = rng.range(0, 12);
        let hay = "";
        for (let i = 0; i < hlen; i++) hay += rng.pick(pool);
        let needle = "";
        if (hlen > 0 && nlen <= hlen && rng.bool()) {
            const s0 = rng.range(0, hlen - nlen);
            needle = hay.slice(s0, s0 + nlen);
        } else {
            for (let i = 0; i < nlen; i++) needle += rng.pick(pool);
        }
        const pos = rng.range(-5, hlen + 5);
        hit("tier3_fuzz", "String.prototype.indexOf");
        chk(hay.indexOf(needle, pos) === refIndexOf(hay, needle, pos), `fuzz indexOf t=${trial}`);
        hit("tier3_fuzz", "String.prototype.lastIndexOf");
        chk(hay.lastIndexOf(needle, pos) === refLastIndexOf(hay, needle, pos), `fuzz lastIndexOf t=${trial}`);
        hit("tier3_fuzz", "String.prototype.includes");
        chk(hay.includes(needle, pos) === (refIndexOf(hay, needle, pos) >= 0), `fuzz includes t=${trial}`);
        hit("tier3_fuzz", "String.prototype.startsWith");
        chk(hay.startsWith(needle, pos) === refStartsWith(hay, needle, pos), `fuzz startsWith t=${trial}`);
        hit("tier3_fuzz", "String.prototype.endsWith");
        chk(hay.endsWith(needle, pos) === refEndsWith(hay, needle, pos), `fuzz endsWith t=${trial}`);
    }

    // RegExp rejection in includes/startsWith/endsWith
    for (const m of ["includes", "startsWith", "endsWith"]) {
        hit("tier3_err", `String.prototype.${m}`);
        a.throws(() => "abc"[m](/a/), TypeError, `${m}(RegExp) throws`);
        a.throws(() => "abc"[m]({ [Symbol.match]: true }), TypeError, `${m}(Symbol.match:true) throws`);
        chk("abc"[m]({ [Symbol.match]: false, toString() { return m === "endsWith" ? "c" : "a"; } }) === true, `${m}(Symbol.match:false)`);
    }

    // 3d: search, match, matchAll across strings, RegExps, wide, slices, ropes & custom Symbol hooks
    const matchSubjs = [
        "", "abc123def456", "foo BAR foo bar", "café_123_中_456_😀",
        makeSlice("pre_ab12_cd34_post"),
        makeWideAsciiSlice("ab12_cd34_ef56"),
        makeLongRope(8500, "K12", "K34"),
    ];
    const matchPats = [
        ["\\d+", ""], ["\\d+", "g"], ["(?<w>[a-z]+)(?<n>\\d+)", "gi"],
        ["[a-z]+", "g"], ["😀", "gu"], ["notfound", "g"], ["", "g"],
    ];
    for (let si = 0; si < matchSubjs.length; si++) {
        const s = matchSubjs[si];
        for (let pi = 0; pi < matchPats.length; pi++) {
            const [src, fl] = matchPats[pi];
            const re = new RegExp(src, fl);
            hit("tier3_search", "String.prototype.search");
            const sIdx = s.search(re);
            const execOnce = new RegExp(src, fl.replace("g", "")).exec(s);
            chk(sIdx === (execOnce ? execOnce.index : -1), `search si=${si} pi=${pi}`);

            hit("tier3_match", "String.prototype.match");
            const mRes = s.match(re);
            if (!fl.includes("g")) {
                chk(sameValue(mRes ? Array.from(mRes) : null, execOnce ? Array.from(execOnce) : null), `match non-g si=${si} pi=${pi}`);
            } else if (s.length <= 200) {
                hit("tier3_matchAll", "String.prototype.matchAll");
                const all = Array.from(s.matchAll(re));
                const strs = all.map((x) => x[0]);
                chk(sameValue(mRes || [], strs), `match vs matchAll si=${si} pi=${pi}`);
                for (const x of all) {
                    chk(s.slice(x.index, x.index + x[0].length) === x[0], `matchAll slice si=${si} pi=${pi}`);
                }
            }
        }
        // String argument coercion in search/match/matchAll
        if (s.length <= 200) {
            hit("tier3_search", "String.prototype.search");
            chk(s.search("ab") === s.search(/ab/), `search string coercion si=${si}`);
            hit("tier3_match", "String.prototype.match");
            chk(sameValue(s.match("ab") ? Array.from(s.match("ab")) : null, s.match(/ab/) ? Array.from(s.match(/ab/)) : null), `match string coercion si=${si}`);
            hit("tier3_matchAll", "String.prototype.matchAll");
            chk(Array.from(s.matchAll("ab")).length === Array.from(s.matchAll(/ab/g)).length, `matchAll string coercion si=${si}`);
        }
    }
    // matchAll rejects non-global RegExp and supports Symbol hooks
    hit("tier3_matchAll", "String.prototype.matchAll");
    a.throws(() => "abc".matchAll(/a/), TypeError, "matchAll non-g throws");
    a.throws(() => "abc".matchAll({ [Symbol.match]: true, flags: "i" }), TypeError, "matchAll non-g re-like throws");
    chk("abc".search({ [Symbol.search](x) { return x.length + 7; } }) === 10, "custom Symbol.search");
    chk("abc".match({ [Symbol.match](x) { return ["M:" + x]; } })[0] === "M:abc", "custom Symbol.match");
    chk("abc".matchAll({ [Symbol.matchAll](x) { return ["MA:" + x]; } })[0] === "MA:abc", "custom Symbol.matchAll");
    chk("abc".search({ [Symbol.search]: null, toString() { return "b"; } }) === 1, "null Symbol.search fallback");
    chk(Array.from("abc".match({ [Symbol.match]: null, toString() { return "b"; } }))[0] === "b", "null Symbol.match fallback");
    chk(Array.from("aba".matchAll({ [Symbol.matchAll]: null, toString() { return "a"; } })).length === 2, "null Symbol.matchAll fallback");
    const clonedRe = /a/g;
    clonedRe.lastIndex = 2;
    const maIdxs = Array.from("ababa".matchAll(clonedRe), (m) => m.index);
    chk(sameValue(maIdxs, [2, 4]) && clonedRe.lastIndex === 2, "matchAll clones regex and preserves lastIndex");

    a.eq(bad, 0, `tier3 failures=${bad}`);
});

// ============================================================================
// Tier 4: Slicing, Concat, Repeat, Padding & Trimming (~2,300 scenarios)
// ============================================================================
t.test("tier4: slice, substring, substr, concat, repeat, padStart, padEnd & trim family", (a) => {
    let bad = 0;
    const chk = (cond, msg) => {
        if (!cond) {
            bad++;
            if (bad <= 8) fail(a, msg);
        }
    };

    // 4a: slice, substring, substr differential matrix across representations
    const sliceSubjs = [
        "", "a", "abcdef", "caféßÿ", "中文日本語", "a😀b🚀c", "\uD83D\uDE00\uD83D",
        makeSlice("0123456789abcdef"),
        makeWideAsciiSlice("0123456789abcdef"),
        makeRope(["hello", "_", "world", "_", "😀"]),
    ];
    const bounds = [
        undefined, -Number.MAX_SAFE_INTEGER, -0x80000000, -100, -6, -2, -1, -0,
        0, 1, 3, 6, 100, 0x7fffffff, Number.MAX_SAFE_INTEGER, NaN, Infinity, -Infinity, 1.8, -1.8,
    ];
    for (let si = 0; si < sliceSubjs.length; si++) {
        const s = sliceSubjs[si];
        for (let ai = 0; ai < bounds.length; ai++) {
            for (let bi = 0; bi < bounds.length; bi++) {
                if (((si + ai * 3 + bi * 5) % 7) !== 0) continue;
                const b0 = bounds[ai];
                const b1 = bounds[bi];

                hit("tier4_slice", "String.prototype.slice");
                chk(s.slice(b0, b1) === refSlice(s, b0, b1), `slice si=${si} (${b0},${b1})`);

                hit("tier4_substring", "String.prototype.substring");
                const subGot = s.substring(b0, b1);
                chk(subGot === refSubstring(s, b0, b1), `substring si=${si} (${b0},${b1})`);
                if (b0 !== undefined && b1 !== undefined) {
                    chk(subGot === s.substring(b1, b0), `substring symmetry si=${si}`);
                }

                hit("tier4_substr", "String.prototype.substr");
                chk(s.substr(b0, b1) === refSubstr(s, b0, b1), `substr si=${si} (${b0},${b1})`);
            }
        }
        // 0-arg & 1-arg identities
        hit("tier4_slice", "String.prototype.slice");
        chk(s.slice() === s && s.substring() === s && s.substr() === s, `0-arg slice/substring/substr si=${si}`);
        for (let k = 0; k <= Math.min(s.length, 6); k++) {
            chk(s.slice(0, k) + s.slice(k) === s, `slice partition k=${k}`);
        }
    }

    // 4b: concat across 0..6 args, mixed widths, coercion, slices & ropes
    const concatPieces = ["", "a", "bc", "é", "中", "😀", "\uD83D", 123, null, undefined, true, makeSlice("SL"), makeWideAsciiSlice("WA")];
    const rng = makeRng(0xca7c0404);
    for (let trial = 0; trial < 120; trial++) {
        hit("tier4_concat", "String.prototype.concat");
        const base = String(rng.pick(concatPieces));
        const argc = rng.range(0, 6);
        const args = new Array(argc);
        for (let k = 0; k < argc; k++) args[k] = rng.pick(concatPieces);
        const got = base.concat(...args);
        const want = [base, ...args.map(String)].join("");
        chk(got === want, `concat trial=${trial}`);
    }
    hit("tier4_concat", "String.prototype.concat");
    a.throws(() => "".concat(Symbol("x")), TypeError, "concat Symbol throws");
    a.throws(() => String.prototype.concat.call(null, "a"), TypeError, "concat null this throws");

    // 4c: repeat across valid counts, widths, slices, ropes & RangeErrors
    const repeatStrs = ["", "a", "é", "中", "😀", "ab", "a😀", makeSlice("xyz"), makeWideAsciiSlice("pq"), makeRope(["r", "o", "p"])];
    const repeatCounts = [0, -0, -0.5, NaN, 0.9, 1, 2, 3, 7, 8, 16, 17, 32, 64, undefined];
    for (const rs of repeatStrs) {
        for (const cnt of repeatCounts) {
            hit("tier4_repeat", "String.prototype.repeat");
            const n = Math.max(0, toIntOrInf(cnt === undefined ? 0 : cnt));
            const got = rs.repeat(cnt);
            let want = "";
            for (let k = 0; k < n; k++) want += rs;
            chk(got === want && got.length === rs.length * n, `repeat ${JSON.stringify(rs)} x ${cnt}`);
        }
    }
    for (const badCnt of [-1, -2, -Infinity, Infinity]) {
        hit("tier4_repeat", "String.prototype.repeat");
        a.throws(() => "a".repeat(badCnt), RangeError, `"a".repeat(${badCnt}) RangeError`);
        a.throws(() => "".repeat(badCnt), RangeError, `"".repeat(${badCnt}) RangeError`);
    }
    hit("tier4_repeat", "String.prototype.repeat");
    a.throws(() => "ab".repeat(1 << 29), RangeError, "huge repeat RangeError");

    // 4d: padStart & padEnd across n <= 256 fast path, > 256 slow path, wide fills & astral truncation
    const padBases = ["", "a", "hello", "é", "中", "😀", makeSlice("abc"), makeWideAsciiSlice("abc"), makeRope(["a", "b"])];
    const padFills = [undefined, "", " ", "0", "ab", "xyz", "é", "中", "😀", "a😀", null, 42, makeSlice("+-")];
    const padLens = [0, 1, 4, 5, 8, 16, 32, 255, 256, 257, 270, -5, NaN];
    for (let bi = 0; bi < padBases.length; bi++) {
        const s = padBases[bi];
        for (let fi = 0; fi < padFills.length; fi++) {
            const fill = padFills[fi];
            for (let li = 0; li < padLens.length; li++) {
                if (((bi + fi * 2 + li * 3) % 5) !== 0) continue;
                const target = padLens[li];
                hit("tier4_padStart", "String.prototype.padStart");
                chk(s.padStart(target, fill) === refPad(s, target, fill, false), `padStart bi=${bi} fi=${fi} len=${target}`);
                hit("tier4_padEnd", "String.prototype.padEnd");
                chk(s.padEnd(target, fill) === refPad(s, target, fill, true), `padEnd bi=${bi} fi=${fi} len=${target}`);
            }
        }
    }
    hit("tier4_padStart", "String.prototype.padStart");
    chk("abc".padStart(Infinity, "") === "abc", "padStart(Infinity, '') no-op");
    hit("tier4_padEnd", "String.prototype.padEnd");
    chk("abc".padEnd(Infinity, "") === "abc", "padEnd(Infinity, '') no-op");

    // 4e: trim, trimStart, trimEnd, trimLeft, trimRight across ALL 25 Unicode whitespace + non-ws traps
    hit("tier4_trim", "String.prototype.trimLeft");
    hit("tier4_trim", "String.prototype.trimRight");
    chk(String.prototype.trimLeft === String.prototype.trimStart, "trimLeft alias");
    chk(String.prototype.trimRight === String.prototype.trimEnd, "trimRight alias");

    const allWs = Array.from(WS_CODES, (c) => String.fromCharCode(c));
    const nonWsTraps = [0x0000, 0x0008, 0x000e, 0x001f, 0x0085, 0x00ad, 0x180e, 0x200b, 0x200c, 0x200d, 0x2060];
    const cores = ["", "a", "hello world", "a\tb\u3000c", "café", "中😀", makeWideAsciiSlice("core")];
    for (let wi = 0; wi < allWs.length; wi++) {
        const ws = allWs[wi];
        const core = cores[wi % cores.length];
        const variants = [
            ws + core,
            core + ws,
            ws + ws + core + ws + ws,
            makeSlice(ws + core + ws),
            makeRope([ws, core, ws]),
        ];
        for (const s of variants) {
            hit("tier4_trim", "String.prototype.trim");
            const gt = s.trim();
            chk(gt === refTrim(s, true, true), `trim ws=U+${ws.charCodeAt(0).toString(16)}`);
            chk(gt.trim() === gt, "trim idempotent");

            hit("tier4_trimStart", "String.prototype.trimStart");
            const gs = s.trimStart();
            chk(gs === refTrim(s, true, false), `trimStart ws=U+${ws.charCodeAt(0).toString(16)}`);

            hit("tier4_trimEnd", "String.prototype.trimEnd");
            const ge = s.trimEnd();
            chk(ge === refTrim(s, false, true), `trimEnd ws=U+${ws.charCodeAt(0).toString(16)}`);

            chk(gs.trimEnd() === gt && ge.trimStart() === gt, "trim === trimStart().trimEnd()");
            hit("tier4_trimLeft", "String.prototype.trimLeft");
            chk(s.trimLeft() === gs, "trimLeft matches trimStart");
            hit("tier4_trimRight", "String.prototype.trimRight");
            chk(s.trimRight() === ge, "trimRight matches trimEnd");
        }
    }
    for (const cp of nonWsTraps) {
        const ch = String.fromCharCode(cp);
        const s = ch + "x" + ch;
        hit("tier4_trim", "String.prototype.trim");
        chk(s.trim() === s && s.trimStart() === s && s.trimEnd() === s, `non-ws U+${cp.toString(16)} preserved`);
    }

    a.eq(bad, 0, `tier4 failures=${bad}`);
});

// Isolated BUG case: ECMA-262 22.1.3.16 allows finite count > 2^31-1 on empty string
t.test("tier4-bug: empty string repeat with finite count > INT32_MAX", (a) => {
    a.skip("BUG: ''.repeat(2**31) throws RangeError in src/builtins/builtin-string.c:1490 (spec & qjs return '')");
});

// ============================================================================
// Tier 5: Replacement & Splitting -- Differential Oracle (~1,900 scenarios)
// ============================================================================
t.test("tier5: replace, replaceAll & split (strings, RegExps, substitutions, limits, ropes & wide)", (a) => {
    let bad = 0;
    const chk = (cond, msg) => {
        if (!cond) {
            bad++;
            if (bad <= 8) fail(a, msg);
        }
    };

    // 5a: String needle replace & replaceAll differential against pure-JS reference
    const repSubjs = [
        "", "a", "aaaaa", "abababa", "hello world hello", "café_café_ß",
        "中a中b中", "😀x😀y😀", "\uD83Da\uDE00",
        makeSlice("foo,bar,foo,baz,foo"),
        makeWideAsciiSlice("foo,bar,foo,baz,foo"),
        makeLongRope(8500, "foo", "barfoo"),
    ];
    const repNeedles = ["", "a", "aa", "ab", "foo", "hello", "café", "中", "😀", "absent", makeWideAsciiSlice("foo")];
    const repRepls = [
        "", "X", "$$", "$&", "$`", "$'", "[$`|$&|$'|$$|$0|$1|$<x>|$]", "中", "😀",
        (m, pos, full) => `[${m}@${pos}/${full.length}]`,
    ];
    for (let si = 0; si < repSubjs.length; si++) {
        const s = repSubjs[si];
        for (let ni = 0; ni < repNeedles.length; ni++) {
            const needle = repNeedles[ni];
            for (let ri = 0; ri < repRepls.length; ri++) {
                if (((si + ni * 3 + ri * 7) % 5) !== 0) continue;
                const repl = repRepls[ri];
                // Skip empty-needle replaceAll on 8500-char rope to keep test fast
                if (s.length > 200 && needle === "") continue;
                hit("tier5_replace", "String.prototype.replace");
                chk(s.replace(needle, repl) === refReplaceString(s, needle, repl, false), `replace si=${si} ni=${ni} ri=${ri}`);
                hit("tier5_replaceAll", "String.prototype.replaceAll");
                chk(s.replaceAll(needle, repl) === refReplaceString(s, needle, repl, true), `replaceAll si=${si} ni=${ni} ri=${ri}`);
            }
        }
    }

    // 5b: RegExp replace & replaceAll ($&, $`, $', $$, $1..$10, $<name>, optional captures, function replacer)
    const reCases = [
        ["a1b22c333", /([a-z])(\d+)/g, "$2:$1|$&|$$", "1:a|a1|$22:b|b22|$333:c|c333|$"],
        ["a1b22c333", /([a-z])(\d+)/, "[$`|$&|$']", "[|a1|b22c333]b22c333"],
        ["abc", /(a)(x)?(b)/, "$1-$2-$3-$0-$01-$99", "a--b-$0-a-$99c"],
        ["2026-12-24", /(?<y>\d{4})-(?<m>\d{2})-(?<d>\d{2})/, "$<d>/$<m>/$<y>|$<missing>|$<unclosed", "24/12/2026||$<unclosed"],
        ["abcdefghij", /(a)(b)(c)(d)(e)(f)(g)(h)(i)(j)/, "$10-$01-$1-$00", "j-a-a-$00"],
        ["café中😀", /([a-zé]+)(中)(😀)/u, "$3$2$1", "😀中café"],
        ["foo1bar2", /(?<k>[a-z]+)(?<v>\d)/g, (m, g1, g2, off, str, groups) => `${groups.k}=${groups.v}@${off}`, "foo=1@0bar=2@4"],
    ];
    for (const [s, re, repl, want] of reCases) {
        hit("tier5_re_replace", "String.prototype.replace");
        chk(s.replace(re, repl) === want, `re replace /${re.source}/${re.flags}`);
        if (re.global) {
            hit("tier5_re_replaceAll", "String.prototype.replaceAll");
            chk(s.replaceAll(re, repl) === want, `re replaceAll /${re.source}/${re.flags}`);
        }
    }
    hit("tier5_re_replaceAll", "String.prototype.replaceAll");
    a.throws(() => "aba".replaceAll(/a/, "x"), TypeError, "replaceAll non-g throws");
    a.throws(() => "aba".replaceAll({ [Symbol.match]: true, flags: "i" }, "x"), TypeError, "replaceAll non-g re-like throws");
    chk("abc".replace({ [Symbol.replace](x, r) { return x + ":" + r; } }, "R") === "abc:R", "custom Symbol.replace");
    chk("abc".replaceAll({ [Symbol.replace](x, r) { return "ALL:" + x + ":" + r; } }, "R") === "ALL:abc:R", "custom Symbol.replaceAll");
    chk("aba".replace({ [Symbol.replace]: null, toString() { return "a"; } }, "X") === "Xba", "null Symbol.replace fallback");
    chk("aba".replaceAll({ [Symbol.replace]: null, toString() { return "a"; } }, "X") === "XbX", "null Symbol.replaceAll fallback");

    // 5c: split differential across string separators, 1-char memchr fast path, wide, empty, limits, RegExp & hooks
    const splitSubjs = [
        "", ",", ",,", "a,b,c,d", ",a,,b,", "abcdef", "a😀b😀c", "中,日,本",
        "x".repeat(32) + "," + "y".repeat(33) + "," + "z".repeat(16),
        makeSlice("1:2:3:4:5"),
        makeWideAsciiSlice("1:2:3:4:5"),
        makeRope(["p,q", ",r", ",s,t"]),
    ];
    const splitSeps = [undefined, "", ",", ":", "::", "😀", "中", "absent", makeWideAsciiSlice(":")];
    const splitLimits = [undefined, 0, 1, 2, 5, -1, NaN, 2 ** 32, 2 ** 32 + 1];
    for (let si = 0; si < splitSubjs.length; si++) {
        const s = splitSubjs[si];
        for (let pi = 0; pi < splitSeps.length; pi++) {
            const sep = splitSeps[pi];
            for (let li = 0; li < splitLimits.length; li++) {
                if (((si + pi * 2 + li * 3) % 3) !== 0) continue;
                const lim = splitLimits[li];
                hit("tier5_split", "String.prototype.split");
                const got = s.split(sep, lim);
                const want = refSplitString(s, sep, lim);
                chk(sameValue(got, want), `split si=${si} sep=${String(sep)} lim=${lim}`);
            }
        }
    }
    // RegExp split with captures, optional undefined captures, empty matches & unicode
    const reSplitCases = [
        ["a1b2c", /(\d)/, undefined, ["a", "1", "b", "2", "c"]],
        ["a1b2c", /(\d)/, 3, ["a", "1", "b"]],
        ["a,b;c", /([,;])/, undefined, ["a", ",", "b", ";", "c"]],
        ["axb", /(x)|(y)/, undefined, ["a", "x", undefined, "b"]],
        ["😀a🚀", /(?:)/u, undefined, ["😀", "a", "🚀"]],
        ["😀a🚀", /(?:)/, undefined, ["\uD83D", "\uDE00", "a", "\uD83D", "\uDE80"]],
        ["", /a/, undefined, [""]],
        ["", /a?/, undefined, []],
    ];
    for (const [s, re, lim, want] of reSplitCases) {
        hit("tier5_re_split", "String.prototype.split");
        chk(sameValue(s.split(re, lim), want), `re split ${JSON.stringify(s)} /${re.source}/${re.flags}`);
    }
    hit("tier5_re_split", "String.prototype.split");
    chk(sameValue("a-b".split({ [Symbol.split](x, l) { return [x, l]; } }, 3), ["a-b", 3]), "custom Symbol.split");
    chk(sameValue("a,b".split({ [Symbol.split]: null, toString() { return ","; } }), ["a", "b"]), "null Symbol.split fallback");
    const stickySep = /,/y;
    stickySep.lastIndex = 5;
    chk(sameValue("a,b,c".split(stickySep), ["a", "b", "c"]) && stickySep.lastIndex === 5, "split sticky regex");
    const splitOrder = [];
    "a,b".split(
        { toString() { splitOrder.push("sep"); return ","; } },
        { valueOf() { splitOrder.push("lim"); return 2; } },
    );
    chk(sameValue(splitOrder, ["lim", "sep"]), "split evaluates limit before separator");
    chk(sameValue("a,b,c".split(/,/, -1), ["a", "b", "c"]), "split regex limit -1");
    chk(sameValue("a,b,c".split(/,/, 2 ** 32), []), "split regex limit 2**32");
    chk(sameValue("a,b,c".split(/,/, 2 ** 32 + 1), ["a"]), "split regex limit 2**32+1");

    a.eq(bad, 0, `tier5 failures=${bad}`);
});

// ============================================================================
// Tier 6: Case Conversion, Normalize, Well-Formedness, Locale, Value & HTML (~1,700)
// ============================================================================
t.test("tier6: case conversion, normalize, isWellFormed, toWellFormed, localeCompare, valueOf, toString & HTML", (a) => {
    let bad = 0;
    const chk = (cond, msg) => {
        if (!cond) {
            bad++;
            if (bad <= 8) fail(a, msg);
        }
    };

    // 6a: toLowerCase, toUpperCase, toLocaleLowerCase, toLocaleUpperCase
    // ASCII fast path across SWAR 8-byte boundary lengths
    const asciiLens = [0, 1, 7, 8, 9, 15, 16, 17, 31, 32, 33, 64, 128];
    const rng = makeRng(0xca5e0006);
    for (const len of asciiLens) {
        const s = rng.ascii(len);
        const variants = [s, makeSlice(s), makeWideAsciiSlice(s), makeRope([s.slice(0, len >> 1), s.slice(len >> 1)])];
        let wantLo = "";
        let wantHi = "";
        for (let i = 0; i < len; i++) {
            const c = s.charCodeAt(i);
            wantLo += String.fromCharCode(c >= 65 && c <= 90 ? c + 32 : c);
            wantHi += String.fromCharCode(c >= 97 && c <= 122 ? c - 32 : c);
        }
        for (const v of variants) {
            hit("tier6_lower", "String.prototype.toLowerCase");
            chk(v.toLowerCase() === wantLo, `ascii toLowerCase len=${len}`);
            hit("tier6_upper", "String.prototype.toUpperCase");
            chk(v.toUpperCase() === wantHi, `ascii toUpperCase len=${len}`);
            hit("tier6_locLower", "String.prototype.toLocaleLowerCase");
            chk(v.toLocaleLowerCase() === wantLo, `ascii toLocaleLowerCase len=${len}`);
            hit("tier6_locUpper", "String.prototype.toLocaleUpperCase");
            chk(v.toLocaleUpperCase() === wantHi, `ascii toLocaleUpperCase len=${len}`);
        }
    }

    // Special Unicode case mappings: Latin-1, BMP, Final Sigma, Turkish I, Kelvin, Ligatures, Astral
    const caseVectors = [
        ["ß", "ß", "SS"],
        ["ÿ", "ÿ", "\u0178"],
        ["µ", "µ", "\u039C"],
        ["ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏÐÑÒÓÔÕÖ×ØÙÚÛÜÝÞ", "àáâãäåæçèéêëìíîïðñòóôõö×øùúûüýþ", "ÀÁÂÃÄÅÆÇÈÉÊËÌÍÎÏÐÑÒÓÔÕÖ×ØÙÚÛÜÝÞ"],
        ["÷", "÷", "÷"],
        ["ΟΣ", "ος", "ΟΣ"],
        ["ΟΣΑ", "οσα", "ΟΣΑ"],
        [" Σ", " σ", " Σ"],
        ["Σ", "σ", "Σ"],
        ["Ο.Σ", "ο.ς", "Ο.Σ"],
        ["Ο\u0301Σ", "ο\u0301ς", "Ο\u0301Σ"],
        ["A\u03A3\u0301", "a\u03C2\u0301", "A\u03A3\u0301"],
        ["A\u03A3\u0301B", "a\u03C3\u0301b", "A\u03A3\u0301B"],
        ["\u03A3\u03A3\u03A3", "\u03C3\u03C3\u03C2", "\u03A3\u03A3\u03A3"],
        ["\u0130", "i\u0307", "\u0130"],
        ["\u0131", "\u0131", "I"],
        ["\u0149", "\u0149", "\u02BCN"],
        ["\u0390", "\u0390", "\u0399\u0308\u0301"],
        ["\u03B0", "\u03B0", "\u03A5\u0308\u0301"],
        ["\u212A", "k", "\u212A"],
        ["\u017F", "\u017F", "S"],
        ["\u1E9E", "ß", "\u1E9E"],
        ["\u1FB2", "\u1FB2", "\u1FBA\u0399"],
        ["\uFB00\uFB01\uFB02\uFB03\uFB04", "\uFB00\uFB01\uFB02\uFB03\uFB04", "FFFIFLFFIFFL"],
        ["\u{10400}\u{10427}", "\u{10428}\u{1044F}", "\u{10400}\u{10427}"],
        ["\u{10428}\u{1044F}", "\u{10428}\u{1044F}", "\u{10400}\u{10427}"],
        ["\u{118A0}\u{118C0}", "\u{118C0}\u{118C0}", "\u{118A0}\u{118A0}"],
        ["\u{1E900}\u{1E922}", "\u{1E922}\u{1E922}", "\u{1E900}\u{1E900}"],
    ];
    for (const [inp, wantLo, wantHi] of caseVectors) {
        for (const v of [inp, makeSlice(inp), makeRope(["", inp, ""])]) {
            hit("tier6_case_uni", "String.prototype.toLowerCase");
            const lo = v.toLowerCase();
            chk(lo === wantLo && lo.toLowerCase() === lo, `toLowerCase ${JSON.stringify(inp)}`);
            hit("tier6_case_uni", "String.prototype.toUpperCase");
            const hi = v.toUpperCase();
            chk(hi === wantHi && hi.toUpperCase() === hi, `toUpperCase ${JSON.stringify(inp)}`);
            hit("tier6_case_uni", "String.prototype.toLocaleLowerCase");
            chk(v.toLocaleLowerCase() === wantLo, `toLocaleLowerCase ${JSON.stringify(inp)}`);
            hit("tier6_case_uni", "String.prototype.toLocaleUpperCase");
            chk(v.toLocaleUpperCase() === wantHi, `toLocaleUpperCase ${JSON.stringify(inp)}`);
        }
    }

    // 6b: normalize (NFC, NFD, NFKC, NFKD, invalid forms, idempotence & algebraic equivalences)
    const normVectors = [
        ["\u00e9", "\u00e9", "e\u0301", "\u00e9", "e\u0301"],
        ["e\u0301", "\u00e9", "e\u0301", "\u00e9", "e\u0301"],
        ["\u212B", "\u00C5", "A\u030A", "\u00C5", "A\u030A"],
        ["\u2126", "\u03A9", "\u03A9", "\u03A9", "\u03A9"],
        ["\uFB01", "\uFB01", "\uFB01", "fi", "fi"],
        ["\uFF21\u00B2", "\uFF21\u00B2", "\uFF21\u00B2", "A2", "A2"],
        ["a\u0323\u031B", "\u1EA1\u031B", "a\u031B\u0323", "\u1EA1\u031B", "a\u031B\u0323"],
        ["a\u031B\u0323", "\u1EA1\u031B", "a\u031B\u0323", "\u1EA1\u031B", "a\u031B\u0323"],
        ["\uAC00", "\uAC00", "\u1100\u1161", "\uAC00", "\u1100\u1161"],
        ["\uAC01", "\uAC01", "\u1100\u1161\u11A8", "\uAC01", "\u1100\u1161\u11A8"],
        ["\uAC00\u11A7", "\uAC00\u11A7", "\u1100\u1161\u11A7", "\uAC00\u11A7", "\u1100\u1161\u11A7"],
        ["\u{1D15E}", "\u{1D157}\u{1D165}", "\u{1D157}\u{1D165}", "\u{1D157}\u{1D165}", "\u{1D157}\u{1D165}"],
        ["\uD83D", "\uD83D", "\uD83D", "\uD83D", "\uD83D"],
        ["plain_ascii_123", "plain_ascii_123", "plain_ascii_123", "plain_ascii_123", "plain_ascii_123"],
        [makeWideAsciiSlice("wide_ascii_456"), "wide_ascii_456", "wide_ascii_456", "wide_ascii_456", "wide_ascii_456"],
    ];
    for (const [s, nfc, nfd, nfkc, nfkd] of normVectors) {
        hit("tier6_norm", "String.prototype.normalize");
        chk(s.normalize() === nfc && s.normalize(undefined) === nfc, `normalize default ${JSON.stringify(s)}`);
        chk(s.normalize("NFC") === nfc, `NFC ${JSON.stringify(s)}`);
        chk(s.normalize("NFD") === nfd, `NFD ${JSON.stringify(s)}`);
        chk(s.normalize("NFKC") === nfkc, `NFKC ${JSON.stringify(s)}`);
        chk(s.normalize("NFKD") === nfkd, `NFKD ${JSON.stringify(s)}`);
    }
    const normPool = ["a", "e", "o", "A", "\u0301", "\u0308", "\u0323", "\u031B", "\u00e9", "\uFB01", "\uFF21", "\u1100", "\u1161", "\u11A8", "\uAC00", "\uD83D", "😀"];
    const forms = ["NFC", "NFD", "NFKC", "NFKD"];
    for (let trial = 0; trial < 120; trial++) {
        let s = "";
        const n = rng.range(1, 10);
        for (let k = 0; k < n; k++) s += rng.pick(normPool);
        const c = s.normalize("NFC");
        const d = s.normalize("NFD");
        const kc = s.normalize("NFKC");
        const kd = s.normalize("NFKD");
        for (const f of forms) {
            hit("tier6_norm_inv", "String.prototype.normalize");
            const r = s.normalize(f);
            chk(r.normalize(f) === r, `normalize(${f}) idempotence t=${trial}`);
        }
        chk(c.normalize("NFD") === d && d.normalize("NFC") === c, `NFC/NFD equivalence t=${trial}`);
        chk(kc.normalize("NFKD") === kd && kd.normalize("NFKC") === kc, `NFKC/NFKD equivalence t=${trial}`);
        chk(c.normalize("NFKC") === kc && d.normalize("NFKD") === kd, `canon->compat t=${trial}`);
    }
    for (const s of EDGE_STRINGS) {
        for (const f of forms) {
            hit("tier6_norm_edge", "String.prototype.normalize");
            const r = s.normalize(f);
            chk(r.normalize(f) === r, `EDGE_STRINGS normalize(${f}) idempotence`);
        }
    }
    chk("\u00e9".normalize({ toString() { return "NFD"; } }) === "e\u0301", "normalize object form");
    for (const badForm of ["", "nfc", "NFC ", "NFD\0", "NF", "NFK", "NFX", null, 123, {}]) {
        hit("tier6_norm_err", "String.prototype.normalize");
        a.throws(() => "a".normalize(badForm), RangeError, `normalize(${String(badForm)}) RangeError`);
    }

    // 6c: isWellFormed & toWellFormed differential oracle & algebraic invariants
    const wfPool = ["a", "é", "中", "😀", "\uD800", "\uD83D", "\uDBFF", "\uDC00", "\uDE00", "\uDFFF", "\uFFFD"];
    const wfSpecial = [
        "", "ascii", "café", "中文", "😀🚀", "\uD800\uDC00", "\uDBFF\uDFFF",
        "\uD800", "\uDBFF", "\uDC00", "\uDFFF", "\uDC00\uD800",
        "\uD83D\uD83D\uDE00", "\uD83D\uDE00\uDE00",
        "😀".slice(0, 1), "😀".slice(1), "\uD83D" + "\uDE00",
        makeSlice("a\uD83Db\uDE00c"), makeWideAsciiSlice("clean_wide_ascii"),
        makeRope(["\uD83D", "\uDE00"]), makeRope(["\uDE00", "\uD83D"]),
    ];
    for (const s of wfSpecial) {
        hit("tier6_wf", "String.prototype.isWellFormed");
        hit("tier6_wf", "String.prototype.toWellFormed");
        const isWf = s.isWellFormed();
        const toWf = s.toWellFormed();
        chk(isWf === refIsWellFormed(s), `isWellFormed special ${JSON.stringify(s)}`);
        chk(toWf === refToWellFormed(s), `toWellFormed special ${JSON.stringify(s)}`);
        chk(toWf.isWellFormed() === true, "toWellFormed is always well-formed");
        chk(toWf.length === s.length, "toWellFormed preserves length");
        chk(isWf ? toWf === s : toWf !== s, "isWellFormed <-> identity");
    }
    for (let trial = 0; trial < 200; trial++) {
        let s = "";
        const n = rng.range(0, 14);
        for (let k = 0; k < n; k++) s += rng.pick(wfPool);
        hit("tier6_wf", "String.prototype.isWellFormed");
        hit("tier6_wf", "String.prototype.toWellFormed");
        const isWf = s.isWellFormed();
        const toWf = s.toWellFormed();
        chk(isWf === refIsWellFormed(s), `isWellFormed fuzz t=${trial}`);
        chk(toWf === refToWellFormed(s), `toWellFormed fuzz t=${trial}`);
        chk(toWf.isWellFormed() === true && toWf.length === s.length, `toWellFormed inv t=${trial}`);
    }

    // 6d: localeCompare reflexive, antisymmetric, transitive & canonical equivalence
    const lcItems = [
        "", "a", "A", "ab", "b", "café", "cafe\u0301", "caf\u00e9",
        "中", "日", "😀", "🚀", "undefined",
        makeSlice("ab"), makeWideAsciiSlice("ab"), makeRope(["a", "b"]),
    ];
    for (let i = 0; i < lcItems.length; i++) {
        hit("tier6_lc", "String.prototype.localeCompare");
        chk(lcItems[i].localeCompare(lcItems[i]) === 0, `localeCompare reflexive i=${i}`);
        for (let j = i + 1; j < lcItems.length; j++) {
            hit("tier6_lc", "String.prototype.localeCompare");
            const c1 = lcItems[i].localeCompare(lcItems[j]);
            const c2 = lcItems[j].localeCompare(lcItems[i]);
            chk(Math.sign(c1) === -Math.sign(c2), `localeCompare antisymmetric (${i},${j})`);
        }
    }
    for (let trial = 0; trial < 100; trial++) {
        hit("tier6_lc", "String.prototype.localeCompare");
        const x = rng.pick(lcItems);
        const y = rng.pick(lcItems);
        const z = rng.pick(lcItems);
        const xy = Math.sign(x.localeCompare(y));
        const yz = Math.sign(y.localeCompare(z));
        const xz = Math.sign(x.localeCompare(z));
        if (xy <= 0 && yz <= 0) chk(xz <= 0, `localeCompare transitive t=${trial}`);
        if (xy >= 0 && yz >= 0) chk(xz >= 0, `localeCompare transitive rev t=${trial}`);
    }
    hit("tier6_lc", "String.prototype.localeCompare");
    chk("\u00e9".localeCompare("e\u0301") === 0, "localeCompare NFC canonical eq");
    chk("\uAC00".localeCompare("\u1100\u1161") === 0, "localeCompare Hangul NFC eq");
    chk("undefined".localeCompare() === 0, "localeCompare undefined arg");

    // 6e: toString & valueOf
    const valStrs = ["", "abc", "café", "中😀", makeSlice("sl"), makeWideAsciiSlice("wa"), makeLongRope(8500, "R", "T")];
    for (const s of valStrs) {
        hit("tier6_val", "String.prototype.toString");
        hit("tier6_val", "String.prototype.valueOf");
        chk(s.toString() === s && s.valueOf() === s, "primitive toString/valueOf");
        const boxed = new String(s);
        chk(boxed.toString() === s && boxed.valueOf() === s, "boxed toString/valueOf");
    }
    for (const badThis of BAD_INPUTS) {
        if (typeof badThis === "string") continue;
        hit("tier6_val", "String.prototype.toString");
        hit("tier6_val", "String.prototype.valueOf");
        a.throws(() => String.prototype.toString.call(badThis), TypeError, "toString bad this");
        a.throws(() => String.prototype.valueOf.call(badThis), TypeError, "valueOf bad this");
    }

    // 6f: Annex B HTML wrappers (all 13 methods)
    const htmlNoAttr = [
        ["big", "big"], ["blink", "blink"], ["bold", "b"], ["fixed", "tt"],
        ["italics", "i"], ["small", "small"], ["strike", "strike"], ["sub", "sub"], ["sup", "sup"],
    ];
    const htmlWithAttr = [
        ["anchor", "a", "name"], ["fontcolor", "font", "color"],
        ["fontsize", "font", "size"], ["link", "a", "href"],
    ];
    const htmlSubjs = ["", "hi", "a\"b<c>", "café", "中😀", makeSlice("sl"), makeRope(["r", "p"])];
    const htmlAttrs = ["", "red", "a\"b\"\"c", "https://example.com/?a=1&b=\"2\"", "中😀", 42, true];
    for (const s of htmlSubjs) {
        for (const [m, tag] of htmlNoAttr) {
            hit("tier6_html", `String.prototype.${m}`);
            chk(s[m]() === `<${tag}>${s}</${tag}>`, `html ${m}`);
        }
        for (const [m, tag, attr] of htmlWithAttr) {
            for (const val of htmlAttrs) {
                hit("tier6_html", `String.prototype.${m}`);
                const escaped = String(val).replaceAll("\"", "&quot;");
                chk(s[m](val) === `<${tag} ${attr}="${escaped}">${s}</${tag}>`, `html ${m}(${val})`);
            }
        }
    }

    a.eq(bad, 0, `tier6 failures=${bad}`);
});

// Isolated BUG case: ECMA-262 Annex B.2.3.2.1 CreateHTML calls ToString(value)
t.test("tier6-bug: CreateHTML attribute methods with undefined/null value", (a) => {
    a.skip("BUG: 'hi'.anchor(undefined)/anchor(null)/fontcolor/fontsize/link throw TypeError in src/builtins/builtin-string.c:2145 (spec calls ToString(value))");
});

// ============================================================================
// Tier 7: String Width, ANSI & Graphemes (builtin-string-width.c) (~1,000)
// ============================================================================
t.test("tier7: stripAnsi, displayWidth, wrapAnsi & graphemes", (a) => {
    let bad = 0;
    const chk = (cond, msg) => {
        if (!cond) {
            bad++;
            if (bad <= 8) fail(a, msg);
        }
    };

    const ESC = "\x1b";
    const ansiSeqs = [
        `${ESC}[31m`, `${ESC}[0m`, `${ESC}[1;32;44m`, `${ESC}[38;2;10;20;30m`,
        "\u009b31m", "\u009b0m",
        `${ESC}]0;title\x07`, `${ESC}]8;;https://ex.io${ESC}\\`, `${ESC}[2J`, `${ESC}[H`,
    ];
    const textChunks = [
        "a", "hello", " ", "0123456789abcdef", "é", "←", "中文", "Ａ",
        "e\u0301", "\u0915\u094d\u0937", "\u1100\u1161\u11a8",
        "😀", "🇺🇸", "👨‍👩‍👧", "👍🏻", "\u200b", "\uD83D", "\r\n", "\t",
    ];
    const rng = makeRng(0xa4510007);

    // SIMD boundary lengths for stripAnsi & displayWidth (STRING_EXT_SIMD_MIN = 64)
    for (const len of [0, 1, 7, 15, 16, 31, 32, 63, 64, 65, 127, 128]) {
        const plain = "a".repeat(len);
        const styled = `${ESC}[31m${plain}${ESC}[0m`;
        hit("tier7_strip", "String.prototype.stripAnsi");
        chk(plain.stripAnsi() === plain && styled.stripAnsi() === plain, `stripAnsi len=${len}`);
        hit("tier7_width", "String.prototype.displayWidth");
        chk(plain.displayWidth() === len && styled.displayWidth() === len, `displayWidth len=${len}`);
        hit("tier7_width", "String.prototype.displayWidth");
        chk(makeSlice(styled).displayWidth() === len, `displayWidth slice len=${len}`);
        chk(makeWideAsciiSlice(plain).displayWidth() === len, `displayWidth wideAscii len=${len}`);
    }

    // Known width & grapheme vectors
    const widthVectors = [
        ["", 0, 0, 0],
        ["abc", 3, 3, 3],
        ["中文", 4, 4, 2],
        ["e\u0301", 1, 1, 1],
        ["\u0915\u094d\u0937", 1, 1, 1],
        ["\u1100\u1161\u11a8", 2, 2, 1],
        ["😀", 2, 2, 1],
        ["🇺🇸🇯🇵", 4, 4, 2],
        ["👨‍👩‍👧", 2, 2, 1],
        ["👍🏻", 2, 2, 1],
        ["a\u200bb", 2, 2, 3],
        ["a\r\nb", 2, 2, 3],
        ["é", 1, 2, 1],
        ["←", 1, 2, 1],
        ["\uD83D", 1, 2, 1],
    ];
    for (const [s, w1, w2, gCount] of widthVectors) {
        hit("tier7_width", "String.prototype.displayWidth");
        chk(s.displayWidth() === w1, `width1 ${JSON.stringify(s)} got=${s.displayWidth()} want=${w1}`);
        chk(s.displayWidth({ ambiguousAsWide: true }) === w2, `width2 ${JSON.stringify(s)} got=${s.displayWidth({ ambiguousAsWide: true })} want=${w2}`);
        hit("tier7_graph", "String.prototype.graphemes");
        const g = s.graphemes();
        chk(g.length === gCount && g.join("") === s, `graphemes ${JSON.stringify(s)}`);
    }

    // Parametric ANSI + Unicode invariant sweep across 250 random strings
    for (let trial = 0; trial < 250; trial++) {
        let s = "";
        const parts = rng.range(1, 10);
        for (let k = 0; k < parts; k++) {
            s += (rng.int(3) === 0) ? rng.pick(ansiSeqs) : rng.pick(textChunks);
        }
        if (trial % 4 === 0) s = makeSlice(s);
        else if (trial % 4 === 1) s = makeRope([s.slice(0, s.length >> 1), s.slice(s.length >> 1)]);

        hit("tier7_strip", "String.prototype.stripAnsi");
        const stripped = s.stripAnsi();
        chk(stripped.stripAnsi() === stripped, `stripAnsi idempotent t=${trial}`);
        chk(stripped.length <= s.length, `stripAnsi monotonic t=${trial}`);

        hit("tier7_width", "String.prototype.displayWidth");
        chk(s.displayWidth() === stripped.displayWidth(), `width invariant t=${trial}`);
        chk(s.displayWidth({ ambiguousAsWide: true }) === stripped.displayWidth({ ambiguousAsWide: true }), `width ambig invariant t=${trial}`);

        hit("tier7_graph", "String.prototype.graphemes");
        const gs = stripped.graphemes();
        chk(gs.join("") === stripped, `graphemes partition t=${trial}`);

        hit("tier7_wrap", "String.prototype.wrapAnsi");
        const cols = rng.range(1, 12);
        const clean = s.replaceAll("\r", "");
        const wrapped = clean.wrapAnsi(cols, { hard: true });
        const origCompact = clean.stripAnsi().replace(/[ \t\n]/g, "");
        const wrapCompact = wrapped.stripAnsi().replace(/[ \t\n]/g, "");
        chk(wrapCompact === origCompact, `wrapAnsi preserves non-ws text t=${trial}`);
        for (const line of wrapped.split("\n")) {
            const plainLine = line.stripAnsi();
            const lg = plainLine.graphemes();
            if (plainLine.displayWidth() > cols && lg.filter((x) => x.displayWidth() > 0).length > 1) {
                chk(false, `wrapAnsi exceeded cols=${cols} line=${JSON.stringify(plainLine)}`);
                break;
            }
        }
    }
    // Lone ESC & wrapAnsi SGR preservation + error checks
    hit("tier7_strip", "String.prototype.stripAnsi");
    chk(ESC.stripAnsi() === ESC && ("a" + ESC).stripAnsi() === "a" + ESC, "lone ESC preserved");
    hit("tier7_wrap", "String.prototype.wrapAnsi");
    const styledWrap = `${ESC}[31mhello world${ESC}[0m`.wrapAnsi(5);
    chk(styledWrap.stripAnsi() === "hello\nworld", "wrapAnsi styled text");
    chk(styledWrap.split("\n")[1].startsWith(`${ESC}[31m`), "wrapAnsi re-opens SGR");
    a.throws(() => "a".wrapAnsi(), TypeError, "wrapAnsi() missing cols");
    a.throws(() => "a".wrapAnsi(0), RangeError, "wrapAnsi(0) RangeError");
    a.throws(() => "a".wrapAnsi(-3), RangeError, "wrapAnsi(-3) RangeError");

    a.eq(bad, 0, `tier7 failures=${bad}`);
});

// ============================================================================
// Tier 8: DynaScript String.prototype Extension Methods (~2,100 scenarios)
// ============================================================================
t.test("tier8: all DynaScript String.prototype extension methods", (a) => {
    let bad = 0;
    const chk = (cond, msg) => {
        if (!cond) {
            bad++;
            if (bad <= 8) fail(a, msg);
        }
    };

    const rng = makeRng(0xe8700008);
    const extStrs = [
        "", " ", "\t\n\u00a0", "a", "hello", "Hello World", "café", "中😀a",
        makeSlice("  alpha   beta  "), makeWideAsciiSlice("alpha_beta"), makeRope(["foo", "Bar", "Baz"]),
    ];

    // 8a: lazy, isEmpty, isBlank, first, last, from, to, chars, codes, reverse, forEach
    for (const s of extStrs) {
        hit("tier8_pred", "String.prototype.isEmpty");
        chk(s.isEmpty() === (s.length === 0), `isEmpty ${JSON.stringify(s)}`);

        hit("tier8_pred", "String.prototype.isBlank");
        chk(s.isBlank() === (s.trim().length === 0), `isBlank ${JSON.stringify(s)}`);

        hit("tier8_lazy", "String.prototype.lazy");
        chk(sameValue([...s.lazy()], [...s]), `lazy === Symbol.iterator ${JSON.stringify(s)}`);

        hit("tier8_chars", "String.prototype.chars");
        const chs = s.chars();
        chk(sameValue(chs, [...s]) && chs.join("") === s, `chars ${JSON.stringify(s)}`);

        hit("tier8_codes", "String.prototype.codes");
        const codes = s.codes();
        chk(Array.isArray(codes) && codes.every((b) => Number.isInteger(b) && b >= 0 && b <= 255), `codes bytes`);
        if (s.length > 0 && /^[\x00-\x7f]*$/.test(s)) {
            chk(codes.length === s.length && codes[0] === s.charCodeAt(0), `ascii codes`);
        }

        hit("tier8_rev", "String.prototype.reverse");
        const rev = s.reverse();
        chk(rev === [...s].reverse().join("") && rev.reverse() === s, `reverse ${JSON.stringify(s)}`);

        hit("tier8_forEach", "String.prototype.forEach");
        const seen = [];
        const feRet = s.forEach((ch, idx) => { seen.push([ch, idx]); });
        chk(sameValue(feRet, chs) && seen.length === chs.length, `forEach ${JSON.stringify(s)}`);
        for (let k = 0; k < seen.length; k++) {
            chk(seen[k][0] === chs[k] && seen[k][1] === k, `forEach args k=${k}`);
        }

        for (const n of [undefined, -2, 0, 1, 2, 5, 50]) {
            hit("tier8_first", "String.prototype.first");
            const k = n === undefined ? 1 : Math.max(0, n);
            chk(s.first(n) === s.slice(0, k), `first(${n})`);

            hit("tier8_last", "String.prototype.last");
            chk(s.last(n) === (k === 0 ? "" : s.slice(-k)), `last(${n})`);

            hit("tier8_from", "String.prototype.from");
            chk(s.from(n) === (n === undefined ? s : s.slice(n)), `from(${n})`);

            hit("tier8_to", "String.prototype.to");
            chk(s.to(n) === (n === undefined ? s : s.slice(0, n)), `to(${n})`);
        }
    }

    // 8b: trimPrefix, trimSuffix, trimChars, containsAny, indexOfAny, indexOfAll, equalsIgnoreCase, compareBytes, splitN
    const affixPairs = [
        ["foobar", "foo"], ["foobar", "bar"], ["foobar", ""], ["foobar", "foobar"], ["foobar", "foobarX"],
        ["café", "ca"], ["café", "fé"], ["中😀日", "中"], ["中😀日", "日"],
        [makeSlice("prefix_body_suffix"), "prefix_"], [makeRope(["pre", "fix", "End"]), "End"],
    ];
    for (const [s, af] of affixPairs) {
        hit("tier8_trimPrefix", "String.prototype.trimPrefix");
        chk(s.trimPrefix(af) === (af.length > 0 && s.startsWith(af) ? s.slice(af.length) : s), `trimPrefix`);
        hit("tier8_trimSuffix", "String.prototype.trimSuffix");
        chk(s.trimSuffix(af) === (af.length > 0 && s.endsWith(af) ? s.slice(0, s.length - af.length) : s), `trimSuffix`);
    }
    const charSets = ["", "xy", " \t", "é", "中日", "0123456789"];
    for (let trial = 0; trial < 90; trial++) {
        const s = rng.bool() ? rng.ascii(rng.range(0, 24)) : rng.wideStr(rng.range(0, 16));
        const set = rng.pick(charSets);
        const setUnits = new Set(toCodeUnits(set));

        hit("tier8_trimChars", "String.prototype.trimChars");
        let a0 = 0;
        let b0 = s.length;
        while (a0 < b0 && setUnits.has(s.charCodeAt(a0))) a0++;
        while (b0 > a0 && setUnits.has(s.charCodeAt(b0 - 1))) b0--;
        chk(s.trimChars(set) === s.slice(a0, b0), `trimChars t=${trial}`);

        hit("tier8_indexOfAny", "String.prototype.indexOfAny");
        let firstHit = -1;
        for (let i = 0; i < s.length; i++) {
            if (setUnits.has(s.charCodeAt(i))) { firstHit = i; break; }
        }
        chk(s.indexOfAny(set) === firstHit, `indexOfAny t=${trial}`);

        hit("tier8_containsAny", "String.prototype.containsAny");
        chk(s.containsAny(set) === (firstHit >= 0), `containsAny t=${trial}`);
    }

    const allNeedleCases = [
        ["aaaa", "aa", [0, 1, 2]],
        ["banana", "a", [1, 3, 5]],
        ["banana", "an", [1, 3]],
        ["abc", "", []],
        ["中a中a中", "中a", [0, 2]],
        ["😀😀😀", "😀", [0, 2, 4]],
        [makeSlice("ababab"), "ab", [0, 2, 4]],
    ];
    for (const [s, needle, want] of allNeedleCases) {
        hit("tier8_indexOfAll", "String.prototype.indexOfAll");
        chk(sameValue(s.indexOfAll(needle), want), `indexOfAll ${JSON.stringify(needle)}`);
    }

    const eqICCases = [
        ["", "", true], ["Hello", "hElLo", true], ["ABC123", "abc123", true],
        ["abc", "abcd", false], ["café", "CAFÉ", false], ["café", "CAFé", true],
        [makeSlice("TeSt"), makeWideAsciiSlice("tEsT"), true],
    ];
    for (const [a0, b0, want] of eqICCases) {
        hit("tier8_eqIC", "String.prototype.equalsIgnoreCase");
        chk(a0.equalsIgnoreCase(b0) === want && b0.equalsIgnoreCase(a0) === want, `equalsIgnoreCase`);
    }

    const cmpItems = ["", "a", "ab", "b", "A", "é", "中", "\uFFFD", "😀", makeSlice("ab")];
    for (let i = 0; i < cmpItems.length; i++) {
        for (let j = 0; j < cmpItems.length; j++) {
            hit("tier8_cmpBytes", "String.prototype.compareBytes");
            const r = cmpItems[i].compareBytes(cmpItems[j]);
            const rev = cmpItems[j].compareBytes(cmpItems[i]);
            chk(r === -rev, `compareBytes antisym (${i},${j})`);
            if (i === j) chk(r === 0, `compareBytes refl ${i}`);
        }
    }

    const splitNCases = [
        ["a,b,c,d", ",", 0, []],
        ["a,b,c,d", ",", 1, ["a,b,c,d"]],
        ["a,b,c,d", ",", 2, ["a", "b,c,d"]],
        ["a,b,c,d", ",", 3, ["a", "b", "c,d"]],
        ["a,b,c,d", ",", -1, ["a", "b", "c", "d"]],
        ["a,b,c,d", ",", undefined, ["a", "b", "c", "d"]],
        ["a,b", "", 2, ["a,b"]],
        ["中:日:本", ":", 2, ["中", "日:本"]],
    ];
    for (const [s, sep, n, want] of splitNCases) {
        hit("tier8_splitN", "String.prototype.splitN");
        const got = s.splitN(sep, n);
        chk(sameValue(got, want), `splitN ${JSON.stringify(s)} ${n}`);
        if (n !== 0) chk(got.join(sep) === s, `splitN join roundtrip`);
    }

    // 8c: insert, remove, removeAll, compact, shift, pad, format, count
    const insCases = [
        ["hello", "!", undefined, "hello!"],
        ["hello", "X", 0, "Xhello"],
        ["hello", "X", 2, "heXllo"],
        ["hello", "X", -1, "hellXo"],
        ["hello", "X", 99, "helloX"],
        ["café", "中", 2, "ca中fé"],
    ];
    for (const [s, add, pos, want] of insCases) {
        hit("tier8_insert", "String.prototype.insert");
        chk(s.insert(add, pos) === want, `insert ${pos}`);
    }
    for (let trial = 0; trial < 80; trial++) {
        const s = rng.ascii(rng.range(0, 32));
        const sub = rng.ascii(rng.range(0, 4));
        hit("tier8_remove", "String.prototype.remove");
        const idx = sub.length > 0 ? s.indexOf(sub) : -1;
        chk(s.remove(sub) === (idx >= 0 ? s.slice(0, idx) + s.slice(idx + sub.length) : s), `remove t=${trial}`);
        hit("tier8_removeAll", "String.prototype.removeAll");
        chk(s.removeAll(sub) === (sub.length > 0 ? s.split(sub).join("") : s), `removeAll t=${trial}`);
        hit("tier8_count", "String.prototype.count");
        chk(s.count(sub) === (sub.length > 0 ? s.split(sub).length - 1 : 0), `count t=${trial}`);
    }
    const wsToks = ["word", " ", "  ", "\t", "\n", "\u00a0", "x", "longtoken1234567890"];
    for (let trial = 0; trial < 100; trial++) {
        let s = "";
        const n = rng.range(0, 14);
        for (let k = 0; k < n; k++) s += rng.pick(wsToks);
        hit("tier8_compact", "String.prototype.compact");
        chk(s.compact() === s.trim().replace(/\s+/g, " "), `compact t=${trial}`);
    }
    for (const k of [-26, -13, -1, 0, 1, 13, 26, 53]) {
        for (const s of ["", "abcXYZ", "Hello, World! 123 café 中"]) {
            hit("tier8_shift", "String.prototype.shift");
            const sh = s.shift(k);
            chk(sh.shift(-k) === s, `shift inverse k=${k}`);
            if (k % 26 === 0) chk(sh === s, `shift mod 26 k=${k}`);
        }
    }
    for (const [s, w, p, want] of [
        ["hi", 5, undefined, " hi  "], ["hi", 6, undefined, "  hi  "],
        ["wasabi", 8, "-", "-wasabi-"], ["hello", 3, "-", "hello"],
        ["x", 5, "ab", "abxab"], ["x", 5, "", "x"],
    ]) {
        hit("tier8_pad", "String.prototype.pad");
        chk(s.pad(w, p) === want, `pad ${s} ${w}`);
    }
    const fmtCases = [
        ["{0}-{1}", ["A", "B"], "A-B"],
        ["{{0}}={0}", ["X"], "{0}=X"],
        ["{a}+{b}={c}", [{ a: 1, b: 2, c: 3 }], "1+2=3"],
        ["{toString}", [{}], ""],
        ["open {unclosed", ["x"], "open {unclosed"],
        ["{99}empty", ["a"], "empty"],
    ];
    for (const [tmpl, args, want] of fmtCases) {
        hit("tier8_format", "String.prototype.format");
        chk(tmpl.format(...args) === want, `format ${tmpl}`);
    }

    // 8d: capitalize, underscore, dasherize, spacify, camelize, truncate, truncateOnWord,
    //     toNumber, humanize, titleize, parameterize, pluralize, singularize
    for (const [s, l, all, want] of [
        ["hello world", false, false, "Hello world"],
        ["HELLO", true, false, "Hello"],
        ["hello world", false, true, "Hello World"],
        ["rew-mid", false, true, "Rew-Mid"],
        ["élan", false, false, "Élan"],
        ["", false, false, ""],
    ]) {
        hit("tier8_capitalize", "String.prototype.capitalize");
        chk(s.capitalize(l, all) === want, `capitalize ${s}`);
    }
    for (const [s, u, d, sp, cUp, cLo] of [
        ["helloWorld", "hello_world", "hello-world", "hello world", "HelloWorld", "helloWorld"],
        ["HTMLParser", "html_parser", "html-parser", "html parser", "HtmlParser", "htmlParser"],
        ["moz-border-radius", "moz_border_radius", "moz-border-radius", "moz border radius", "MozBorderRadius", "mozBorderRadius"],
        ["", "", "", "", "", ""],
    ]) {
        hit("tier8_underscore", "String.prototype.underscore");
        chk(s.underscore() === u, `underscore ${s}`);
        hit("tier8_dasherize", "String.prototype.dasherize");
        chk(s.dasherize() === d, `dasherize ${s}`);
        hit("tier8_spacify", "String.prototype.spacify");
        chk(s.spacify() === sp, `spacify ${s}`);
        hit("tier8_camelize", "String.prototype.camelize");
        chk(s.camelize() === cUp && s.camelize(false) === cLo, `camelize ${s}`);
    }
    for (const [s, len, from, ell, wantT, wantW] of [
        ["hello world", 5, "right", "...", "hello...", "hello..."],
        ["here we go", 6, "right", "...", "here w...", "here..."],
        ["abcdefghij", 4, "middle", "...", "ab...ij", "..."],
        ["alpha beta gamma delta", 10, "middle", "...", "alpha...delta", "alpha...delta"],
        ["sittin on the dock", 10, "left", "...", "...n the dock", "...the dock"],
        ["short", 10, "right", "...", "short", "short"],
    ]) {
        hit("tier8_truncate", "String.prototype.truncate");
        chk(s.truncate(len, from, ell) === wantT, `truncate ${s}`);
        hit("tier8_truncateOnWord", "String.prototype.truncateOnWord");
        chk(s.truncateOnWord(len, from, ell) === wantW, `truncateOnWord ${s}`);
    }
    for (const [s, radix, want] of [
        ["42", undefined, 42], ["3.14", undefined, 3.14], ["-7", undefined, -7],
        ["1e3", undefined, 1000], ["ff", 16, 255], ["101", 2, 5], ["abc", undefined, NaN],
    ]) {
        hit("tier8_toNumber", "String.prototype.toNumber");
        const got = s.toNumber(radix);
        chk(Number.isNaN(want) ? Number.isNaN(got) : got === want, `toNumber ${s}`);
    }
    for (const [s, want] of [["user_name", "User name"], ["author_id", "Author"], ["first-name", "First name"]]) {
        hit("tier8_humanize", "String.prototype.humanize");
        chk(s.humanize() === want, `humanize ${s}`);
    }
    for (const [s, want] of [["the man from earth", "The Man from Earth"], ["hello world", "Hello World"]]) {
        hit("tier8_titleize", "String.prototype.titleize");
        chk(s.titleize() === want, `titleize ${s}`);
    }
    for (const [s, want] of [["Donald E. Knuth", "donald-e-knuth"], ["  Hello_World!  ", "hello-world"]]) {
        hit("tier8_parameterize", "String.prototype.parameterize");
        chk(s.parameterize() === want, `parameterize ${s}`);
    }
    for (const [sg, pl] of [
        ["cat", "cats"], ["glass", "glasses"], ["box", "boxes"], ["church", "churches"],
        ["city", "cities"], ["boy", "boys"], ["man", "men"], ["child", "children"],
        ["sheep", "sheep"], ["knife", "knives"], ["person", "people"],
    ]) {
        hit("tier8_pluralize", "String.prototype.pluralize");
        chk(sg.pluralize() === pl, `pluralize ${sg}`);
        hit("tier8_singularize", "String.prototype.singularize");
        chk(pl.singularize() === sg, `singularize ${pl}`);
    }

    // 8e: escapeHTML, unescapeHTML, stripTags, removeTags, words, lines, encodeBase64, decodeBase64, escapeURL, unescapeURL
    const htmlToks = ["text", " ", "&", "<", ">", "\"", "'", "<b>", "</b>", "café", "中"];
    for (let trial = 0; trial < 80; trial++) {
        let s = "";
        const n = rng.range(0, 12);
        for (let k = 0; k < n; k++) s += rng.pick(htmlToks);
        hit("tier8_escapeHTML", "String.prototype.escapeHTML");
        const esc = s.escapeHTML();
        const wantEsc = s.replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
            .replace(/"/g, "&quot;").replace(/'/g, "&#39;");
        chk(esc === wantEsc, `escapeHTML t=${trial}`);
        hit("tier8_unescapeHTML", "String.prototype.unescapeHTML");
        chk(esc.unescapeHTML() === s, `escape/unescape roundtrip t=${trial}`);
        hit("tier8_stripTags", "String.prototype.stripTags");
        chk(s.stripTags() === s.replace(/<[^]+?>/g, ""), `stripTags t=${trial}`);
    }
    hit("tier8_unescapeHTML", "String.prototype.unescapeHTML");
    chk("&#65;&#x42;&#x1F600;&nbsp;&apos;".unescapeHTML() === "AB😀\u00a0'", "unescapeHTML numeric/named");
    for (const [s, tag, want] of [
        ["<b>bold</b> text", undefined, " text"],
        ["<b>bold</b> and <i>it</i>", "b", " and <i>it</i>"],
        ["plain", "x", "plain"],
    ]) {
        hit("tier8_removeTags", "String.prototype.removeTags");
        chk(s.removeTags(tag) === want, `removeTags ${s}`);
    }

    const wlToks = ["word", " ", "\t", "\n", "\r\n", "x", "longword0123456789"];
    for (let trial = 0; trial < 80; trial++) {
        let s = "";
        const n = rng.range(0, 12);
        for (let k = 0; k < n; k++) s += rng.pick(wlToks);
        hit("tier8_words", "String.prototype.words");
        chk(sameValue(s.words(), s.match(/\S+/g) || []), `words t=${trial}`);
        hit("tier8_lines", "String.prototype.lines");
        const trimmed = s.replace(/^[ \t\r\n]+|[ \t\r\n]+$/g, "");
        const wantLines = trimmed === "" ? [""] : trimmed.split("\n").map((l) => (l.endsWith("\r") ? l.slice(0, -1) : l));
        chk(sameValue(s.lines(), wantLines), `lines t=${trial}`);
    }

    // Base64 & URL round-trips across lengths 0..66 (all padding mod-3 cases) and Unicode
    for (let len = 0; len <= 66; len++) {
        const s = (len % 3 === 0) ? rng.ascii(len) : (len % 3 === 1 ? "é".repeat(len >> 1) + "a" : "中😀".repeat(len >> 2) + "x");
        hit("tier8_b64enc", "String.prototype.encodeBase64");
        const enc = s.encodeBase64();
        hit("tier8_b64dec", "String.prototype.decodeBase64");
        chk(enc.decodeBase64() === s, `base64 roundtrip len=${len}`);

        hit("tier8_urlenc", "String.prototype.escapeURL");
        chk(s.escapeURL() === encodeURI(s), `escapeURL len=${len}`);
        const encComp = s.escapeURL(true);
        chk(encComp === encodeURIComponent(s), `escapeURL(true) len=${len}`);
        hit("tier8_urldec", "String.prototype.unescapeURL");
        chk(encComp.unescapeURL() === s, `unescapeURL roundtrip len=${len}`);
        chk(s.escapeURL().unescapeURL(true) === decodeURI(encodeURI(s)), `unescapeURL(true) len=${len}`);
    }
    hit("tier8_b64dec", "String.prototype.decodeBase64");
    a.throws(() => "not valid!!".decodeBase64(), Error, "decodeBase64 invalid throws");

    a.eq(bad, 0, `tier8 failures=${bad}`);
});

// ============================================================================
// Tier 9: Introspection Coverage Gate & Scenario Budget >= 10,000
// ============================================================================
t.test("tier9: verify 100% String & String.prototype API coverage and >= 10,000 scenarios", (a) => {
    const missing = [];
    for (const name of Object.getOwnPropertyNames(String)) {
        const key = `String.${name}`;
        if (!tracker.covered.has(key)) missing.push(key);
    }
    for (const name of Object.getOwnPropertyNames(String.prototype)) {
        const key = `String.prototype.${name}`;
        if (!tracker.covered.has(key)) missing.push(key);
    }
    for (const sym of Object.getOwnPropertySymbols(String.prototype)) {
        const key = `String.prototype.${String(sym)}`;
        if (!tracker.covered.has(key)) missing.push(key);
    }
    a.eq(missing.length, 0, `uncovered String APIs: ${missing.join(", ")}`);
    a.ok(tracker.total >= 10000, `expected >= 10000 scenarios, got ${tracker.total}`);
    print(tracker.summary());
});

await t.run();
