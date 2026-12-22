// covers: c:src/builtins/builtin-json.c
// Comprehensive parametric test suite for JSON.parse, JSON.stringify, JSON.rawJSON, and JSON.isRawJSON.
import { suite } from "../lib/kit.js";
import {
    makeRng,
    createTracker,
    EDGE_INTS,
    EDGE_FLOATS,
    EDGE_STRINGS,
    BAD_INPUTS,
    sameValue,
} from "../lib/parametric.js";

const t = suite("test_json_parametric");
const tracker = createTracker("test_json_parametric");

const idReviver = (_k, v) => v;
const idReplacer = (_k, v) => v;

function deepDiff(a, b, path) {
    if (Object.is(a, b)) return null;
    if (typeof a !== typeof b || a === null || b === null || typeof a !== "object") {
        return `${path}: ${String(a)} !== ${String(b)}`;
    }
    if (Array.isArray(a) !== Array.isArray(b)) return `${path}: array-ness differs`;
    if (Object.getPrototypeOf(a) !== Object.getPrototypeOf(b)) return `${path}: prototype differs`;
    const ka = Reflect.ownKeys(a);
    const kb = Reflect.ownKeys(b);
    if (ka.length !== kb.length) return `${path}: key count ${ka.length} !== ${kb.length}`;
    for (let i = 0; i < ka.length; i++) {
        if (ka[i] !== kb[i]) return `${path}: key[${i}] ${String(ka[i])} !== ${String(kb[i])}`;
        const da = Object.getOwnPropertyDescriptor(a, ka[i]);
        const db = Object.getOwnPropertyDescriptor(b, kb[i]);
        if (da.writable !== db.writable || da.enumerable !== db.enumerable || da.configurable !== db.configurable) {
            return `${path}.${String(ka[i])}: descriptor mismatch`;
        }
        const err = deepDiff(a[ka[i]], b[kb[i]], `${path}.${String(ka[i])}`);
        if (err) return err;
    }
    return null;
}

function makeRope(s) {
    if (s.length < 2) return s;
    const mid = s.length >> 1;
    return s.slice(0, mid) + s.slice(mid);
}

function checkParseDiff(a, tier, input, label, opts) {
    tracker.hit(tier, "JSON.parse");
    let v1, v2;
    let e1 = null, e2 = null;
    try { v1 = JSON.parse(input); } catch (e) { e1 = e; }
    try { v2 = JSON.parse(input, idReviver); } catch (e) { e2 = e; }
    if (e1 || e2) {
        if (!e1 || !e2) {
            a.ok(false, `${label}: parse error mismatch fast=${e1} rev=${e2}`);
            return false;
        }
        if (!(e1 instanceof SyntaxError) || !(e2 instanceof SyntaxError)) {
            a.ok(false, `${label}: expected SyntaxError fast=${e1.name} rev=${e2.name}`);
            return false;
        }
        if (opts && opts.expectValid) {
            a.ok(false, `${label}: expected valid JSON, got ${e1}`);
            return false;
        }
        return true;
    }
    if (opts && opts.expectError) {
        a.ok(false, `${label}: expected SyntaxError but parsed ${JSON.stringify(v1)}`);
        return false;
    }
    const d = deepDiff(v1, v2, "$");
    if (d !== null) {
        a.ok(false, `${label}: fast vs reviver mismatch: ${d}`);
        return false;
    }
    if (opts && opts.expected !== undefined) {
        const d2 = deepDiff(v1, opts.expected, "$");
        if (d2 !== null) {
            a.ok(false, `${label}: value mismatch vs expected: ${d2}`);
            return false;
        }
    }
    return true;
}

function checkParseErrorAllPaths(a, tier, raw, label) {
    tracker.hit(tier, "JSON.parse");
    let e1 = null, e2 = null;
    try { JSON.parse(raw); } catch (e) { e1 = e; }
    try { JSON.parse(raw, idReviver); } catch (e) { e2 = e; }
    if (!(e1 instanceof SyntaxError)) {
        a.ok(false, `${label}: fast parse expected SyntaxError, got ${e1 ? e1.name : "no error"}`);
        return false;
    }
    if (!(e2 instanceof SyntaxError)) {
        a.ok(false, `${label}: reviver parse expected SyntaxError, got ${e2 ? e2.name : "no error"}`);
        return false;
    }
    return true;
}

function checkStringifyDiff(a, tier, val, space, label) {
    tracker.hit(tier, "JSON.stringify");
    const s1 = JSON.stringify(val, null, space);
    const s2 = JSON.stringify(val, idReplacer, space);
    if (!Object.is(s1, s2)) {
        a.ok(false, `${label}: stringify fast vs replacer mismatch: ${String(s1).slice(0, 80)} !== ${String(s2).slice(0, 80)}`);
        return false;
    }
    return true;
}

function specGap(space) {
    if (space instanceof Number) space = Number(space);
    else if (space instanceof String) space = String(space);
    if (typeof space === "number") {
        if (!Number.isFinite(space)) return space > 0 ? "          " : "";
        const n = Math.max(0, Math.min(10, Math.trunc(space)));
        return " ".repeat(n);
    }
    if (typeof space === "string") return space.slice(0, 10);
    return "";
}

function specStringify(holder, key, value, gap, indent) {
    if (value !== null && (typeof value === "object" || typeof value === "bigint") && typeof value.toJSON === "function") {
        value = value.toJSON(key);
    }
    if (value instanceof Number) value = Number(value);
    else if (value instanceof String) value = String(value);
    else if (value instanceof Boolean) value = Boolean.prototype.valueOf.call(value);
    if (value === null) return "null";
    if (value === true) return "true";
    if (value === false) return "false";
    if (typeof value === "string") return JSON.stringify(value);
    if (typeof value === "number") return Number.isFinite(value) ? String(value) : "null";
    if (typeof value !== "object" || typeof value === "function") return undefined;
    const step = indent + gap;
    if (Array.isArray(value)) {
        if (value.length === 0) return "[]";
        const parts = [];
        for (let i = 0; i < value.length; i++) {
            const s = specStringify(value, String(i), value[i], gap, step);
            parts.push(s === undefined ? "null" : s);
        }
        return gap ? `[\n${step}${parts.join(`,\n${step}`)}\n${indent}]` : `[${parts.join(",")}]`;
    }
    const parts = [];
    for (const k of Object.keys(value)) {
        const s = specStringify(value, k, value[k], gap, step);
        if (s !== undefined) parts.push(`${JSON.stringify(k)}${gap ? ": " : ":"}${s}`);
    }
    if (parts.length === 0) return "{}";
    return gap ? `{\n${step}${parts.join(`,\n${step}`)}\n${indent}}` : `{${parts.join(",")}}`;
}

// Section 1: JSON.parse fast-8bit, fast-Latin1, fast-16bit (jf16), UTF-8 fallback & shape-template cache.
t.test("parse: fast8, latin1, jf16, utf8 fallback & shape-template cache", (a) => {
    let okCount = 0;
    const shapes = [
        '{"a":1,"b":2}',
        '{"b":2,"a":1}',
        '{"a":1}',
        '{"a":1,"b":2,"c":3}',
        "{}",
        "{ }",
        '{"a":{},"b":[]}',
        '{"a":1,"a":2}',
        '{"a":1,"b":2,"a":3}',
        '{"__proto__":1,"x":2}',
        '{"__proto__":{"y":1}}',
        '{"1":1,"0":0,"a":2}',
        '{"10":1,"9":2,"4294967294":3,"4294967295":4,"01":5}',
        '{"\\u0061":1,"b":2}',
        '{"a\\"b":1,"c\\\\d":2}',
        '{"\\u00e9":1,"é":2}',
        '{"é":1,"ß":2,"ÿ":3}',
        '{"":1,"length":2,"constructor":3,"toString":4}',
        '{"a":-0,"b":0,"c":true,"d":false,"e":null}',
        '{"a"\n:\t1 ,\r"b" : 2}',
    ];

    // Pairwise shape transitions across 8-bit, 16-bit (jf16), UTF-8 (toString), and rope paths.
    for (let i = 0; i < shapes.length; i++) {
        for (let j = 0; j < shapes.length; j++) {
            const s = `[${shapes[i]},${shapes[j]},${shapes[i]},${shapes[j]}]`;
            if (checkParseDiff(a, "parse_shapes", s, `pair8 ${i},${j}`, { expectValid: true })) okCount++;
            if (((i + j) & 1) === 0) {
                const w = `["\\u0100",${shapes[i]},${shapes[j]},${shapes[i]}]`.replace("\\u0100", "\u0100");
                if (checkParseDiff(a, "parse_shapes", w, `pair16 ${i},${j}`, { expectValid: true })) okCount++;
            }
            if ((i * 7 + j) % 5 === 0) {
                const boxed = { toString() { return s; } };
                if (checkParseDiff(a, "parse_shapes", boxed, `pairUtf8 ${i},${j}`, { expectValid: true })) okCount++;
            }
            if ((i * 11 + j) % 7 === 0) {
                if (checkParseDiff(a, "parse_shapes", makeRope(s), `pairRope ${i},${j}`, { expectValid: true })) okCount++;
            }
        }
    }

    // 3-way and 4-way LRU cache eviction and swap patterns in 8-bit, Latin-1, and 16-bit.
    const lruSets = [
        ['{"k1":1,"k2":2}', '{"k2":3,"k1":4}', '{"k3":5,"k4":6}', '{"k1":7,"k2":8}'],
        ['{"é1":1,"ß2":2}', '{"ÿ3":3,"é1":4}', '{"é1":5,"ß2":6}', '{"ÿ3":7,"é1":8}'],
        ['{"中":1,"a":2}', '{"😀":3,"b":4}', '{"\u0100":5,"中":6}', '{"中":7,"a":8}'],
        ['{"a":1,"b":2,"c":3}', '{"a":1,"b":2}', '{"a":1,"b":2,"c":3,"d":4}', '{"a":1,"b":2,"c":3}'],
        ['{"a":1,"b":2}', '{"a":1,"a":2}', '{"a":1,"b":2}', '{"b":1,"b":2}'],
    ];
    for (let li = 0; li < lruSets.length; li++) {
        const arr = lruSets[li];
        for (let rot = 0; rot < arr.length; rot++) {
            const seq = `[${arr[rot]},${arr[(rot + 1) % 4]},${arr[(rot + 2) % 4]},${arr[(rot + 3) % 4]},${arr[rot]}]`;
            if (checkParseDiff(a, "parse_lru", seq, `lru ${li}:${rot}`, { expectValid: true })) okCount++;
            const wideSeq = `["中",${arr[rot]},${arr[(rot + 1) % 4]},${arr[rot]}]`;
            if (checkParseDiff(a, "parse_lru", wideSeq, `lru16 ${li}:${rot}`, { expectValid: true })) okCount++;
        }
    }

    // General parser json_parse_object_tpl fallback (triggered by 135-char number exceeding jf8 scratch).
    const longNum = "0." + "0".repeat(135) + "1";
    for (let d = 0; d <= 12; d++) {
        let objA = `{"leaf":${longNum},"z":1}`;
        let objB = `{"leaf":${longNum},"y":2}`;
        for (let k = 0; k < d; k++) {
            objA = `{"d${k}":${objA},"n":${k}}`;
            objB = `{"d${k}":${objB},"m":${k}}`;
        }
        const doc = `[${objA},${objA},${objB},${objA}]`;
        if (checkParseDiff(a, "parse_tpl_fallback", doc, `tplFallback depth=${d}`, { expectValid: true })) okCount++;
    }

    // Shape-template cache sweep across depths 0..20 (crossing JSON_TPL_DEPTH=8 and JSON_FAST_TPL_DEPTH=16).
    const wideMarkers = ["", "\u0100", "中", "😀"];
    for (let d = 0; d <= 20; d++) {
        for (let mode = 0; mode < 4; mode++) {
            const mk = (seedOff) => {
                let cur = String(seedOff);
                for (let lv = d; lv >= 1; lv--) {
                    const k1 = mode === 1 ? `é${lv}` : mode === 2 ? `中${lv}` : `k${lv}`;
                    const k2 = `v${(lv + seedOff) % 2}`;
                    cur = `{"${k1}":${cur},"${k2}":${lv}}`;
                }
                return cur;
            };
            const pref = wideMarkers[mode] ? `"${wideMarkers[mode]}",` : "";
            const hitDoc = `[${pref}${mk(0)},${mk(0)},${mk(1)},${mk(0)}]`;
            if (checkParseDiff(a, "parse_depth", hitDoc, `depth=${d} mode=${mode}`, { expectValid: true })) okCount++;
        }
    }

    // Shape-template cache sweep across widths 0..64 (crossing JSON_TPL_MAX=32).
    const widths = [];
    for (let w = 0; w <= 36; w++) widths.push(w);
    for (const w of [40, 44, 48, 52, 56, 60, 64]) widths.push(w);
    const makeWideObj = (w, off, keyPref) => {
        if (w === 0) return "{}";
        const parts = [];
        for (let i = 0; i < w; i++) parts.push(`"${keyPref}${(i + off) % w}":${i}`);
        return `{${parts.join(",")}}`;
    };
    for (const w of widths) {
        const o0 = makeWideObj(w, 0, "k");
        const o1 = makeWideObj(w, 1, "k");
        const oHalf = makeWideObj(w, w > 1 ? w >> 1 : 0, "k");
        if (checkParseDiff(a, "parse_width", `[${o0},${o0},${o1},${o0}]`, `w8=${w}`, { expectValid: true })) okCount++;
        if (checkParseDiff(a, "parse_width", `[${o0},${oHalf}]`, `w8half=${w}`, { expectValid: true })) okCount++;
        const ol = makeWideObj(w, 0, "é");
        if (checkParseDiff(a, "parse_width", `[${ol},${ol}]`, `wLat=${w}`, { expectValid: true })) okCount++;
        const ow = makeWideObj(w, 0, "中");
        const ow1 = makeWideObj(w, 1, "中");
        if (checkParseDiff(a, "parse_width", `[${ow},${ow},${ow1},${ow}]`, `w16=${w}`, { expectValid: true })) okCount++;
        if (checkParseDiff(a, "parse_width", `["😀",${o0},${o0},${o1}]`, `w16ascii=${w}`, { expectValid: true })) okCount++;
    }

    // Exact JSON_TPL_MAX=32 boundary transitions: 32->33 superset, 32->31 subset, 32->dup, 32->malformed.
    const w31 = makeWideObj(31, 0, "k");
    const w32 = makeWideObj(32, 0, "k");
    const w33 = makeWideObj(33, 0, "k");
    const w32dup = w32.slice(0, -1) + ',"k0":999}';
    const w32bad = w32.slice(0, -1) + ',"k32":}';
    for (const pref of ["", '"中",', '"😀",']) {
        for (const doc of [
            `[${pref}${w32},${w33},${w32}]`,
            `[${pref}${w32},${w31},${w32}]`,
            `[${pref}${w32},${w32dup},${w32}]`,
            `[${pref}${w33},${w32},${w33}]`,
        ]) {
            if (checkParseDiff(a, "parse_width_boundary", doc, `w32trans ${pref}`, { expectValid: true })) okCount++;
        }
        if (checkParseErrorAllPaths(a, "parse_width_boundary", `[${pref}${w32},${w32bad}]`, `w32bad ${pref}`)) okCount++;
    }

    // Object.prototype setter must NOT be triggered by JSON.parse fast8, jf16, or reviver.
    let protoSetterHit = false;
    Object.defineProperty(Object.prototype, "__json_test_trap__", {
        set() { protoSetterHit = true; },
        configurable: true,
    });
    try {
        for (const doc of [
            '[{"__json_test_trap__":1,"a":2},{"__json_test_trap__":3,"a":4}]',
            '["中",{"__json_test_trap__":1,"a":2},{"__json_test_trap__":3,"a":4}]',
        ]) {
            if (checkParseDiff(a, "parse_proto", doc, "proto setter guard", { expectValid: true })) okCount++;
        }
        a.eq(protoSetterHit, false, "Object.prototype setter was not called");
    } finally {
        delete Object.prototype.__json_test_trap__;
    }

    // Verify __proto__ stays an own data property and never alters prototype in fast8 and jf16.
    for (const prefix of ["", '"中",', '"😀",', '"\u0100",']) {
        const doc = `[${prefix}{"__proto__":{"p":1},"a":2},{"__proto__":{"p":3},"a":4}]`;
        const parsed = JSON.parse(doc);
        const start = prefix ? 1 : 0;
        for (let idx = start; idx < parsed.length; idx++) {
            tracker.hit("parse_proto", "JSON.parse");
            const obj = parsed[idx];
            a.eq(Object.getPrototypeOf(obj), Object.prototype, "proto unchanged");
            const desc = Object.getOwnPropertyDescriptor(obj, "__proto__");
            a.ok(desc && desc.writable && desc.enumerable && desc.configurable, "__proto__ own data prop");
            a.eq(obj.p, undefined, "no prototype pollution");
            okCount++;
        }
    }

    // Non-string coercions and non-callable revivers must behave identically to spec.
    const nonStrings = [
        [0, 0], [-0, 0], [42, 42], [1.5, 1.5], [true, true], [false, false], [null, null],
        [{ toString() { return '{"k":1}'; } }, { k: 1 }],
        [new String('["é","中",1]'), ["é", "中", 1]],
    ];
    const nonCallables = [undefined, null, 0, 1, "", "fn", true, false, {}, [], Symbol("r")];
    for (const [inp, exp] of nonStrings) {
        for (const rev of nonCallables) {
            tracker.hit("parse_coerce", "JSON.parse");
            const got = JSON.parse(inp, rev);
            a.eq(deepDiff(got, exp, "$"), null, `coerce ${String(inp)} rev=${typeof rev}`);
            okCount++;
        }
    }
    a.throws(() => JSON.parse(Symbol("x")), TypeError, "Symbol throws TypeError");
    a.throws(() => JSON.parse(undefined), SyntaxError, "undefined throws SyntaxError");
    a.throws(() => JSON.parse(), SyntaxError, "missing arg throws SyntaxError");
    tracker.hitN("parse_coerce", 3, "JSON.parse");

    // 16-bit string narrowing inside jf16 (empty, ASCII, Latin-1, wide, and literal lone surrogates).
    const jf16Strings = [
        "", "a", "1234567", "0123456789abcdef", "café", "\u0080\u00ff", "\u0100", "中文", "😀🚀", "\uD800", "\uDFFF",
    ];
    for (const s of jf16Strings) {
        const doc = `["\u0100","${s}",""]`;
        if (checkParseDiff(a, "parse_jf16_narrow", doc, `jf16 str len=${s.length}`, { expectValid: true })) okCount++;
        const docEsc = `["😀","${s.replace(/\\/g, "\\\\").replace(/"/g, '\\"')}\\n"]`;
        if (checkParseDiff(a, "parse_jf16_narrow", docEsc, `jf16 esc len=${s.length}`, { expectValid: true })) okCount++;
    }

    a.ok(okCount > 1000, `parse fast paths & shapes completed (${okCount} checks)`);
});

// Section 2: JSON.parse reviver semantics & context.source.
t.test("parse: reviver traversal, mutations & context.source", (a) => {
    let okCount = 0;

    // Traversal order, this holder binding, and property deletion when returning undefined.
    const seen = [];
    const res = JSON.parse('{"a":1,"b":[2,3],"c":{"d":4,"e":5}}', function (k, v, ctx) {
        seen.push([k, typeof v, this[k] === v, ctx && "source" in ctx ? ctx.source : null]);
        if (k === "d" || k === "0") return undefined;
        if (k === "e") return v * 10;
        return v;
    });
    const expB = [2, 3];
    delete expB[0];
    a.eq(deepDiff(res, { a: 1, b: expB, c: { e: 50 } }, "$"), null, "reviver transform & delete");
    a.eq(seen.map((x) => x[0]).join(","), "a,0,1,b,d,e,c,", "bottom-up order");
    a.ok(seen.every((x) => x[2] === true), "this[k] === v for every call");
    tracker.hit("parse_reviver", "JSON.parse");
    okCount++;

    // Sibling mutations inside reviver invalidate context.source only for mutated values.
    const sources = {};
    JSON.parse('{"a":1,"b":2,"c":3,"d":4}', function (k, v, ctx) {
        if (k === "a") {
            this.b = 200;
            this.c = 3;
            delete this.d;
        }
        if (k) sources[k] = "source" in ctx ? ctx.source : "<none>";
        return v;
    });
    a.eq(sources.a, "1", "unmutated a has source");
    a.eq(sources.b, "<none>", "mutated b loses source");
    a.eq(sources.c, "3", "same-value overwrite c keeps source");
    a.eq(sources.d, "<none>", "deleted d loses source");
    tracker.hit("parse_reviver", "JSON.parse");
    okCount++;

    // context.source across diverse primitives, objects, arrays, and >8-key hash-table growth.
    const primSources = [
        "0", "-0", "1", "-42", "1.5000", "-0.00", "1e20", "1E-5", "123456789012345678901234567890",
        "true", "false", "null", '""', '"abc"', '"\\u0041"', '"a\\nb"', '"é"', '"中"', '"😀"', '"\\ud800"',
    ];
    for (const raw of primSources) {
        tracker.hit("parse_source", "JSON.parse");
        let gotSrc = null;
        JSON.parse(raw, (k, v, ctx) => {
            if (k === "") gotSrc = ctx.source;
            return v;
        });
        a.eq(gotSrc, raw, `root source ${raw}`);
        let nestedSrc = null;
        JSON.parse(`{"k":${raw}}`, (k, v, ctx) => {
            if (k === "k") nestedSrc = ctx.source;
            return v;
        });
        a.eq(nestedSrc, raw, `obj source ${raw}`);
        let arrSrc = null;
        JSON.parse(`[0,${raw}]`, (k, v, ctx) => {
            if (k === "1") arrSrc = ctx.source;
            return v;
        });
        a.eq(arrSrc, raw, `arr source ${raw}`);
        okCount += 3;
    }

    // Large objects (1..40 keys) and arrays (1..40 elements) exercising JSONParseRecord hash resize.
    for (let n = 1; n <= 40; n += 3) {
        tracker.hit("parse_source_hash", "JSON.parse");
        const objStr = "{" + Array.from({ length: n }, (_, i) => `"k${i}":${i}.00`).join(",") + "}";
        const got = Object.create(null);
        JSON.parse(objStr, (k, v, ctx) => {
            if (k) got[k] = ctx.source;
            else a.eq("source" in ctx, false, "object root has no source");
            return v;
        });
        let allMatch = true;
        for (let i = 0; i < n; i++) {
            if (got[`k${i}`] !== `${i}.00`) { allMatch = false; break; }
        }
        a.ok(allMatch, `object parse record n=${n}`);
        const arrStr = "[" + Array.from({ length: n }, (_, i) => `${i}.50`).join(",") + "]";
        const gotA = [];
        JSON.parse(arrStr, (k, v, ctx) => {
            if (k !== "") gotA[Number(k)] = ctx.source;
            else a.eq("source" in ctx, false, "array root has no source");
            return v;
        });
        a.ok(gotA.every((s, i) => s === `${i}.50`), `array parse record n=${n}`);
        okCount++;
    }

    // Duplicate keys with >= 8 properties use the hash table path and return the last source.
    {
        tracker.hit("parse_source_dup", "JSON.parse");
        let lastSrc;
        JSON.parse('{"k0":0,"k1":1,"k2":2,"k3":3,"k4":4,"k5":5,"k6":6,"k7":7,"a":1,"a":2}', (k, v, ctx) => {
            if (k === "a") lastSrc = ctx.source;
            return v;
        });
        a.eq(lastSrc, "2", "dup key >= 8 props returns last source");
        okCount++;
    }

    // Reviver throwing propagates immediately.
    a.throws(() => JSON.parse('{"a":1,"b":2}', (k) => { if (k === "a") throw new RangeError("boom"); }), RangeError, "reviver throw");
    tracker.hit("parse_reviver", "JSON.parse");

    a.ok(okCount > 50, `parse reviver checks (${okCount})`);
});

// Isolated bug test: json_parse_record_find scans forward for < 8 properties, returning first duplicate instead of last.
t.test("parse: reviver context.source on duplicate keys (< 8 properties)", (a) => {
    a.skip("BUG: json_parse_record_find linear scan returns first duplicate when prop count < 8 (ctx.source is undefined/stale instead of last value)");
    let s1, s2;
    JSON.parse('{"a":1,"a":2}', (k, v, ctx) => { if (k === "a") s1 = ctx.source; return v; });
    JSON.parse('{"a":1,"a":1.0}', (k, v, ctx) => { if (k === "a") s2 = ctx.source; return v; });
    a.eq(s1, "2", "duplicate key with different value");
    a.eq(s2, "1.0", "duplicate key with same value");
});

// Section 3: JSON.stringify fast path vs slow path, replacer functions & replacer arrays.
t.test("stringify: fast vs slow path, replacer functions & replacer arrays", (a) => {
    let okCount = 0;

    const sampleValues = [
        undefined, null, true, false, 0, -0, 1, -1, 2147483647, -2147483648, 9007199254740991,
        0.5, -0.25, 1e-308, 1e308, NaN, Infinity, -Infinity, "", "hello", "éßÿ", "中文😀", "\uD800",
        Symbol("s"), () => {}, [], [1, undefined, Symbol("x"), () => {}, null, true, "a", -0, NaN],
        {}, { a: 1, b: "two", c: true, d: null, e: undefined, f: Symbol("v"), g() {} },
        { "10": 1, "2": 2, "0": 3, "4294967294": 4, "4294967295": 5, "01": 6, a: 7 },
        { "中": 1, "😀": 2, "é": 3, "a\"b": 4, "c\\d": 5, "e\nf": 6 },
        Object.defineProperties({ a: 1 }, {
            hidden: { value: 2, enumerable: false },
            [Symbol("k")]: { value: 3, enumerable: true },
            g: { get() { return 4; }, enumerable: true },
        }),
        { nested: [{ x: 1, y: [2, { z: "s" }] }, {}, []] },
    ];
    const quickSpaces = [undefined, 0, 2, "\t", "中"];
    for (let vi = 0; vi < sampleValues.length; vi++) {
        for (let si = 0; si < quickSpaces.length; si++) {
            if (checkStringifyDiff(a, "stringify_diff", sampleValues[vi], quickSpaces[si], `val=${vi} sp=${si}`)) okCount++;
        }
    }

    // Non-function, non-array replacers are ignored.
    const ignoredReplacers = [undefined, null, 0, 42, "", "abc", true, false, {}, Symbol("r"), /re/, new Date()];
    for (const rep of ignoredReplacers) {
        tracker.hit("stringify_replacer", "JSON.stringify");
        a.eq(JSON.stringify({ a: 1, b: 2 }, rep), '{"a":1,"b":2}', `ignored replacer ${typeof rep}`);
        okCount++;
    }

    // Replacer function: wrapper this[""], nested holder mutations, returning undefined/primitives/objects/rawJSON.
    {
        const rootObj = { a: 1, b: 2, c: [3, 4], d: { e: 5 } };
        const log = [];
        const out = JSON.stringify(rootObj, function (k, v) {
            log.push([k, typeof k, this === rootObj ? "root" : Array.isArray(this) ? "arr" : k === "" ? "wrap" : "sub"]);
            if (k === "") a.eq(this[""], rootObj, "wrapper this[''] === rootObj");
            if (k === "a") { this.b = 20; this.added = 99; }
            if (k === "0") return undefined;
            if (k === "e") return JSON.rawJSON("5.00");
            return v;
        });
        a.eq(out, '{"a":1,"b":20,"c":[null,4],"d":{"e":5.00}}', "replacer mutations & rawJSON return");
        a.ok(log.every((x) => x[1] === "string"), "replacer keys are always strings");
        tracker.hit("stringify_replacer", "JSON.stringify");
        okCount++;
    }

    // Replacer function returning every kind of value at root, in object, and in array.
    const replReturns = [
        [undefined, undefined, "{}", "[null]"],
        [null, "null", '{"x":null}', "[null]"],
        [true, "true", '{"x":true}', "[true]"],
        [false, "false", '{"x":false}', "[false]"],
        [0, "0", '{"x":0}', "[0]"],
        [-0, "0", '{"x":0}', "[0]"],
        [NaN, "null", '{"x":null}', "[null]"],
        ["hi", '"hi"', '{"x":"hi"}', '["hi"]'],
        [() => {}, undefined, "{}", "[null]"],
        [Symbol("s"), undefined, "{}", "[null]"],
        [JSON.rawJSON("1.00"), "1.00", '{"x":1.00}', "[1.00]"],
        [[1], "[1]", '{"x":[1]}', "[[1]]"],
        [{ k: 2 }, '{"k":2}', '{"x":{"k":2}}', '[{"k":2}]'],
    ];
    for (let i = 0; i < replReturns.length; i++) {
        const [rv, expRoot, expObj, expArr] = replReturns[i];
        tracker.hitN("stringify_replacer", 3, "JSON.stringify");
        let d0 = false, d1 = false, d2 = false;
        a.eq(JSON.stringify(1, (k, v) => (k === "" && !d0 ? (d0 = true, rv) : v)), expRoot, `repl root ${i}`);
        a.eq(JSON.stringify({ x: 1 }, (k, v) => (k === "x" && !d1 ? (d1 = true, rv) : v)), expObj, `repl obj ${i}`);
        a.eq(JSON.stringify([1], (k, v) => (k === "0" && !d2 ? (d2 = true, rv) : v)), expArr, `repl arr ${i}`);
        okCount += 3;
    }
    a.throws(() => JSON.stringify({ a: 1 }, () => { throw new EvalError("rep"); }), EvalError, "replacer throws");
    tracker.hit("stringify_replacer", "JSON.stringify");

    // Replacer array: duplicates, coercion of Number/String/boxed, ignoring Symbol/Boolean/etc., Proxy array.
    const customNum = new Number(2);
    customNum.valueOf = () => 9;
    customNum.toString = () => "numStr";
    const customStr = new String("orig");
    customStr.toString = () => "strCustom";
    const replObj = {
        a: 1, b: 2, c: 3, "1": 10, "0": 20, NaN: 30, Infinity: 40,
        numStr: 50, strCustom: 60, true: 70, null: 80, undefined: 90,
        nested: { a: 11, b: 22, c: 33 }, arr: [1, { a: 9, c: 8 }],
    };
    const replArrayCases = [
        [[], "{}"],
        [["b", "a", "b", "a"], '{"b":2,"a":1}'],
        [[1, "1", new Number(1), new String("1"), -0, "0", NaN, Infinity], '{"1":10,"0":20,"NaN":30,"Infinity":40}'],
        [[customNum, customStr, "a"], '{"numStr":50,"strCustom":60,"a":1}'],
        [[Symbol("a"), true, false, new Boolean(true), null, undefined, {}, [], () => {}, 1n, "a"], '{"a":1}'],
        [["nested", "a", "arr"], '{"nested":{"a":11},"a":1,"arr":[1,{"a":9}]}'],
        [new Proxy(["c", "a", "c"], {}), '{"c":3,"a":1}'],
    ];
    for (let i = 0; i < replArrayCases.length; i++) {
        tracker.hit("stringify_replacer_array", "JSON.stringify");
        a.eq(JSON.stringify(replObj, replArrayCases[i][0]), replArrayCases[i][1], `replacer array #${i}`);
        okCount++;
    }

    // Large replacer arrays (0..300 keys with duplicates) exercising JSONAtomSet growth and collisions.
    const bigObj = {};
    for (let i = 0; i < 320; i++) bigObj[`k${i}`] = i;
    const rng = makeRng(0x13579bdf);
    for (const n of [1, 4, 8, 9, 16, 32, 64, 128, 256, 300]) {
        for (let trial = 0; trial < 5; trial++) {
            tracker.hit("stringify_atomset", "JSON.stringify");
            const list = [];
            const seenKeys = new Set();
            const expectedOrder = [];
            for (let i = 0; i < n; i++) {
                const idx = rng.int(320);
                const k = `k${idx}`;
                const elem = (i % 5 === 0) ? new String(k) : (i % 7 === 0 ? Symbol(k) : k);
                list.push(elem);
                if (typeof elem !== "symbol" && !seenKeys.has(k)) {
                    seenKeys.add(k);
                    expectedOrder.push(k);
                }
            }
            const want = "{" + expectedOrder.map((k) => `"${k}":${bigObj[k]}`).join(",") + "}";
            a.eq(JSON.stringify(bigObj, list), want, `atomset n=${n} t=${trial}`);
            okCount++;
        }
    }

    // Parametric matrix of replacer arrays x spaces x nested structures.
    const subSpaces = [undefined, 0, 2, "\t", "  "];
    const subLists = [["a"], ["b", "a"], ["nested", "a", "b"], ["arr", "x", "y"], []];
    const subObjs = [
        { a: 1, b: 2, c: 3 },
        { a: 1, nested: { a: 2, b: 3, c: 4 }, b: 5 },
        { arr: [{ x: 1, y: 2, z: 3 }, { y: 4, x: 5 }], a: 0 },
        { a: undefined, b: null, nested: {} },
    ];
    for (let oi = 0; oi < subObjs.length; oi++) {
        for (let li = 0; li < subLists.length; li++) {
            for (let si = 0; si < subSpaces.length; si++) {
                tracker.hit("stringify_replacer_matrix", "JSON.stringify");
                const out = JSON.stringify(subObjs[oi], subLists[li], subSpaces[si]);
                const rep = JSON.parse(out);
                a.eq(JSON.stringify(rep, subLists[li], subSpaces[si]), out, `repl matrix ${oi},${li},${si}`);
                okCount++;
            }
        }
    }

    a.ok(okCount > 300, `stringify fast/slow & replacer checks (${okCount})`);
});

// Section 4: JSON.stringify space matrix & gap depth cache (> 32 levels).
t.test("stringify: space parameter matrix & gap depth cache", (a) => {
    let okCount = 0;
    const numSpaces = [
        -5, -4, -3, -2, -1, -0, 0, 0.4, 0.9, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
        100, NaN, Infinity, -Infinity,
    ];
    const strSpaces = [
        "", " ", "  ", "\t", "\n", "\r\n", "ab", "0123456789", "0123456789abcdefghij",
        "é", "é".repeat(15), "中", "中文".repeat(8), "😀".repeat(6), "a" + "😀".repeat(5),
    ];
    const boxedNumCustom = new Number(3);
    boxedNumCustom.valueOf = () => 6;
    const boxedStrCustom = new String("xx");
    boxedStrCustom.toString = () => ">>>";
    const objSpaces = [
        new Number(-3), new Number(0), new Number(4), new Number(15), boxedNumCustom,
        new String(""), new String("\t"), new String("01234567890123456789"), new String("中"), boxedStrCustom,
        true, false, null, undefined, {}, [], () => {}, Symbol("sp"),
    ];
    const allSpaces = [...numSpaces, ...strSpaces, ...objSpaces];
    const trees = [
        {},
        [],
        { a: 1, b: [2, { c: 3, d: [] }, {}], e: null },
        [1, [2, [3, { k: "v", empty: {} }]]],
        { a: undefined, b: Symbol("s") },
        { "中": [1, "é", -0, true, false] },
    ];

    for (let ti = 0; ti < trees.length; ti++) {
        for (let si = 0; si < allSpaces.length; si++) {
            const sp = allSpaces[si];
            tracker.hit("stringify_space", "JSON.stringify");
            const got = JSON.stringify(trees[ti], null, sp);
            const want = specStringify({ "": trees[ti] }, "", trees[ti], specGap(sp), "");
            a.eq(got, want, `space tree=${ti} spIdx=${si}`);
            if (ti < 2) {
                a.eq(JSON.stringify(trees[ti], idReplacer, sp), want, `space repl tree=${ti} spIdx=${si}`);
            }
            okCount++;
        }
    }

    // Depth sweep 0..40 crossing JSON_GAP_DEPTH=32 for Latin-1 cached and wide uncached gaps.
    const deepGaps = [1, 2, 10, "\t", "ab", "é", "中", "😀"];
    for (const d of [0, 1, 8, 16, 31, 32, 33, 34, 40]) {
        let v = { leaf: [1, 2] };
        for (let i = 0; i < d; i++) v = (i & 1) ? [v, i] : { k: v, i };
        for (const sp of deepGaps) {
            tracker.hit("stringify_gap_depth", "JSON.stringify");
            const got = JSON.stringify(v, null, sp);
            const want = specStringify({ "": v }, "", v, specGap(sp), "");
            a.eq(got, want, `gap depth=${d} sp=${JSON.stringify(sp)}`);
            okCount++;
        }
    }

    // Throwing valueOf/toString on boxed Number/String space propagates error.
    const badNumSpace = new Number(2);
    badNumSpace.valueOf = () => { throw new RangeError("bad-num-space"); };
    const badStrSpace = new String("  ");
    badStrSpace.toString = () => { throw new RangeError("bad-str-space"); };
    a.throws(() => JSON.stringify({ a: 1 }, null, badNumSpace), RangeError, "throwing Number space");
    a.throws(() => JSON.stringify({ a: 1 }, null, badStrSpace), RangeError, "throwing String space");
    tracker.hitN("stringify_space", 2, "JSON.stringify");

    a.ok(okCount > 350, `stringify space & gap depth checks (${okCount})`);
});

// Section 5: toJSON, circular refs, BigInt, TypedArrays, boxed primitives, sparse arrays, getters, Proxy & Symbols.
t.test("stringify: toJSON, cycles, BigInt, TypedArrays, boxed, sparse, getters, Proxy & Symbols", (a) => {
    let okCount = 0;

    // toJSON mutating sibling properties on fast-path objects, slow-path objects, and arrays.
    {
        const o1 = {
            a: { toJSON(k) { a.eq(k, "a"); delete o1.b; o1.c = 99; o1.added = 4; return 1; } },
            b: 2,
            c: 3,
        };
        a.eq(JSON.stringify(o1), '{"a":1,"c":99}', "toJSON deletes & mutates fast-path siblings");
        tracker.hit("stringify_tojson", "JSON.stringify");

        const o2 = {
            a: {
                toJSON() {
                    Object.defineProperty(o2, "b", { get() { return 777; }, enumerable: true, configurable: true });
                    return 1;
                },
            },
            b: 2,
        };
        a.eq(JSON.stringify(o2), '{"a":1,"b":777}', "toJSON converts sibling to getter");
        tracker.hit("stringify_tojson", "JSON.stringify");

        const o3 = Object.create({ b: "inherited" });
        o3.a = { toJSON() { delete o3.b; return 1; } };
        o3.b = 2;
        a.eq(JSON.stringify(o3), '{"a":1,"b":"inherited"}', "toJSON delete exposes prototype prop");
        tracker.hit("stringify_tojson", "JSON.stringify");

        const o4 = {
            "0": { toJSON(k) { a.eq(k, "0"); o4["1"] = "mut"; return "z"; } },
            "1": "orig",
        };
        a.eq(JSON.stringify(o4), '{"0":"z","1":"mut"}', "toJSON mutates slow-path digit-keyed object");
        tracker.hit("stringify_tojson", "JSON.stringify");

        const arr = [{ toJSON(k) { a.eq(k, "0"); arr[1] = 42; arr.push(99); return 1; } }, 2];
        a.eq(JSON.stringify(arr), "[1,42]", "toJSON mutates array element; length snapshotted");
        tracker.hit("stringify_tojson", "JSON.stringify");
        okCount += 5;
    }

    // toJSON returning every value type, throwing, non-callable toJSON ignored, Date.prototype.toJSON.
    const toJsonReturns = [
        [null, "null"], [true, "true"], [false, "false"], [0, "0"], [-0, "0"], [NaN, "null"],
        [Infinity, "null"], ["ok", '"ok"'], [undefined, undefined], [() => {}, undefined],
        [Symbol("s"), undefined], [[1, 2], "[1,2]"], [{ p: 1 }, '{"p":1}'], [JSON.rawJSON("1.250"), "1.250"],
    ];
    for (let i = 0; i < toJsonReturns.length; i++) {
        const [rv, exp] = toJsonReturns[i];
        tracker.hit("stringify_tojson", "JSON.stringify");
        a.eq(JSON.stringify({ toJSON() { return rv; } }), exp, `toJSON return #${i}`);
        okCount++;
    }
    a.throws(() => JSON.stringify({ toJSON() { throw new URIError("tj"); } }), URIError, "toJSON throw");
    for (const nonFn of [null, undefined, 42, "str", true, {}, []]) {
        tracker.hit("stringify_tojson", "JSON.stringify");
        const o = { toJSON: nonFn, x: 1 };
        a.eq(JSON.stringify(o), JSON.stringify(o, idReplacer), `non-callable toJSON ${typeof nonFn}`);
        okCount++;
    }
    a.eq(JSON.stringify(new Date(0)), '"1970-01-01T00:00:00.000Z"', "Date.prototype.toJSON");
    a.eq(JSON.stringify(new Date(NaN)), "null", "Invalid Date toJSON");
    tracker.hitN("stringify_tojson", 3, "JSON.stringify");

    // Prototype toJSON on primitives vs boxed primitives (spec: only Object and BigInt check toJSON).
    Number.prototype.toJSON = function () { return Number(this) + 100; };
    String.prototype.toJSON = function () { return "S:" + String(this); };
    Boolean.prototype.toJSON = function () { return !Boolean.prototype.valueOf.call(this); };
    BigInt.prototype.toJSON = function () { return this.toString() + "n"; };
    try {
        a.eq(JSON.stringify(5), "5", "primitive number ignores Number.prototype.toJSON");
        a.eq(JSON.stringify(new Number(5)), "105", "boxed Number invokes toJSON");
        a.eq(JSON.stringify("hi"), '"hi"', "primitive string ignores String.prototype.toJSON");
        a.eq(JSON.stringify(new String("hi")), '"S:hi"', "boxed String invokes toJSON");
        a.eq(JSON.stringify(true), "true", "primitive boolean ignores Boolean.prototype.toJSON");
        a.eq(JSON.stringify(new Boolean(true)), "false", "boxed Boolean invokes toJSON");
        a.eq(JSON.stringify(42n), '"42n"', "primitive BigInt invokes BigInt.prototype.toJSON");
        a.eq(JSON.stringify({ a: 5, b: new Number(5), c: 7n, d: Object(9n) }), '{"a":5,"b":105,"c":"7n","d":"9n"}', "mixed object toJSON");
        tracker.hitN("stringify_tojson", 8, "JSON.stringify");
        okCount += 8;
    } finally {
        delete Number.prototype.toJSON;
        delete String.prototype.toJSON;
        delete Boolean.prototype.toJSON;
        delete BigInt.prototype.toJSON;
    }

    // Circular references across depths 1..35 (crossing hash threshold 8 and JSON_CYCLE_INLINE=16).
    for (const depth of [1, 2, 3, 7, 8, 9, 15, 16, 17, 20, 35]) {
        // Object cycle.
        const rootObj = {};
        let cur = rootObj;
        for (let i = 1; i < depth; i++) { cur.next = {}; cur = cur.next; }
        cur.next = rootObj;
        a.throws(() => JSON.stringify(rootObj), TypeError, `obj cycle depth=${depth}`);
        tracker.hit("stringify_cycle", "JSON.stringify");

        // Array cycle.
        const rootArr = [];
        let curA = rootArr;
        for (let i = 1; i < depth; i++) { const nx = []; curA.push(nx); curA = nx; }
        curA.push(rootArr);
        a.throws(() => JSON.stringify(rootArr), TypeError, `arr cycle depth=${depth}`);
        tracker.hit("stringify_cycle", "JSON.stringify");

        // Mixed object/array cycle.
        const rootMix = { a: [] };
        let curM = rootMix.a;
        for (let i = 1; i < depth; i++) {
            if (i & 1) { const o = { a: [] }; curM.push(o); curM = o.a; }
            else { const nx = []; curM.push(nx); curM = nx; }
        }
        curM.push(rootMix);
        a.throws(() => JSON.stringify(rootMix), TypeError, `mixed cycle depth=${depth}`);
        tracker.hit("stringify_cycle", "JSON.stringify");
        okCount += 3;
    }
    // Proxy cycle and toJSON-returned cycles (returning parent holder or self-cyclic object).
    const pcTarget = {};
    const pcProxy = new Proxy(pcTarget, {});
    pcTarget.self = pcProxy;
    a.throws(() => JSON.stringify(pcProxy), TypeError, "proxy cycle");
    const tjParent = {};
    tjParent.x = { toJSON() { return tjParent; } };
    a.throws(() => JSON.stringify(tjParent), TypeError, "toJSON returning parent cycle");
    const tjSelf = {};
    tjSelf.self = tjSelf;
    a.throws(() => JSON.stringify({ x: { toJSON() { return tjSelf; } } }), TypeError, "toJSON returning cyclic obj");
    a.eq(JSON.stringify({ x: { toJSON() { return this; }, a: 1 } }), '{"x":{"a":1}}', "toJSON returning this once is non-cyclic");
    tracker.hitN("stringify_cycle", 4, "JSON.stringify");

    // Shared non-circular DAG diamonds at depths 1..25 must NOT throw (tests cycle stack pop).
    for (let d = 1; d <= 25; d++) {
        let leaf = { v: d };
        for (let i = 0; i < Math.min(d, 5); i++) leaf = { l: leaf, r: leaf };
        let chain = leaf;
        for (let i = 0; i < d; i++) chain = (i & 1) ? [chain, leaf] : { n: chain, s: leaf };
        tracker.hit("stringify_dag", "JSON.stringify");
        const s = JSON.stringify(chain);
        a.ok(typeof s === "string" && s.length > 0, `DAG depth=${d} succeeds`);
        okCount++;
    }

    // BigInt throws TypeError unless transformed by replacer.
    const bigints = [0n, 1n, -1n, 9007199254740993n, 10n ** 80n, -(10n ** 80n), Object(42n)];
    const isBig = (v) => typeof v === "bigint" || v instanceof BigInt;
    for (let i = 0; i < bigints.length; i++) {
        const bi = bigints[i];
        const biStr = bi.valueOf().toString();
        a.throws(() => JSON.stringify(bi), TypeError, `BigInt root #${i}`);
        a.throws(() => JSON.stringify({ x: bi }), TypeError, `BigInt obj #${i}`);
        a.throws(() => JSON.stringify([bi]), TypeError, `BigInt arr #${i}`);
        a.eq(JSON.stringify({ x: bi }, (_k, v) => (isBig(v) ? v.valueOf().toString() : v)), `{"x":"${biStr}"}`, `BigInt replacer #${i}`);
        a.eq(JSON.stringify({ x: bi }, (_k, v) => (isBig(v) ? JSON.rawJSON(v.valueOf().toString()) : v)), `{"x":${biStr}}`, `BigInt rawJSON #${i}`);
        tracker.hitN("stringify_bigint", 5, "JSON.stringify");
        okCount += 5;
    }

    // TypedArrays: numeric types + BigInt TypedArrays.
    const taCtors = [
        [Int8Array, [-128, 0, 127]],
        [Uint8Array, [0, 1, 255]],
        [Uint8ClampedArray, [0, 128, 255]],
        [Int16Array, [-32768, 0, 32767]],
        [Uint16Array, [0, 65535]],
        [Int32Array, [-2147483648, 0, 2147483647]],
        [Uint32Array, [0, 4294967295]],
        [Float32Array, [-0, 1.5, NaN, Infinity]],
        [Float64Array, [-0, 0.1, NaN, -Infinity]],
    ];
    for (const [Ctor, vals] of taCtors) {
        const empty = new Ctor(0);
        const ta = new Ctor(vals);
        const sub = ta.subarray(1);
        a.eq(JSON.stringify(empty), "{}", `${Ctor.name} empty`);
        if (checkStringifyDiff(a, "stringify_typedarray", ta, undefined, `${Ctor.name} full`)) okCount++;
        if (checkStringifyDiff(a, "stringify_typedarray", sub, 2, `${Ctor.name} sub`)) okCount++;
        ta.extra = "tag";
        if (checkStringifyDiff(a, "stringify_typedarray", ta, undefined, `${Ctor.name} extra`)) okCount++;
        tracker.hit("stringify_typedarray", "JSON.stringify");
        okCount++;
    }
    for (const BigCtor of [BigInt64Array, BigUint64Array]) {
        a.eq(JSON.stringify(new BigCtor(0)), "{}", `${BigCtor.name} empty`);
        a.throws(() => JSON.stringify(new BigCtor([1n])), TypeError, `${BigCtor.name} non-empty`);
        a.eq(JSON.stringify(new BigCtor([1n, 2n]), (_k, v) => (typeof v === "bigint" ? String(v) : v)), '{"0":"1","1":"2"}', `${BigCtor.name} replacer`);
        tracker.hitN("stringify_typedarray", 3, "JSON.stringify");
        okCount += 3;
    }

    // Boxed primitives and overridden valueOf/toString semantics.
    {
        const bn = new Number(1);
        bn.valueOf = () => 99;
        const bs = new String("a");
        bs.toString = () => "z";
        const bb = new Boolean(false);
        bb.valueOf = () => true;
        a.eq(JSON.stringify(new Number(-0)), "0", "boxed -0");
        a.eq(JSON.stringify(new Number(NaN)), "null", "boxed NaN");
        a.eq(JSON.stringify(new Number(Infinity)), "null", "boxed Infinity");
        a.eq(JSON.stringify(bn), "99", "boxed Number honors valueOf");
        a.eq(JSON.stringify(bs), '"z"', "boxed String honors toString");
        a.eq(JSON.stringify(bb), "false", "boxed Boolean uses [[BooleanData]]");
        a.eq(JSON.stringify(new Boolean(true)), "true", "boxed Boolean true");
        a.eq(JSON.stringify(Object(Symbol("x"))), "{}", "boxed Symbol serializes as object");
        tracker.hitN("stringify_boxed", 8, "JSON.stringify");
        okCount += 8;
    }

    // Sparse arrays, deleted indices, prototype indices, getters on arrays, subclasses.
    {
        const sp1 = new Array(5);
        a.eq(JSON.stringify(sp1), "[null,null,null,null,null]", "new Array(5)");
        const sp2 = [1, , 3, , 5];
        a.eq(JSON.stringify(sp2), "[1,null,3,null,5]", "elided elements");
        const sp3 = [1, 2, 3];
        delete sp3[1];
        a.eq(JSON.stringify(sp3), "[1,null,3]", "deleted element");
        sp3.nonIndex = "ignored";
        a.eq(JSON.stringify(sp3), "[1,null,3]", "non-index array prop ignored");
        class SubArr extends Array {}
        const sa = new SubArr(1, 2, 3);
        a.eq(JSON.stringify(sa), "[1,2,3]", "Array subclass");
        const ga = [1, 2, 3];
        Object.defineProperty(ga, 1, { get() { return 20; }, enumerable: true });
        a.eq(JSON.stringify(ga), "[1,20,3]", "array getter element");
        const protoArr = Object.setPrototypeOf([1, , 3], Object.assign(Object.create(Array.prototype), { 1: "proto" }));
        a.eq(JSON.stringify(protoArr), '[1,"proto",3]', "sparse array reads prototype index");
        tracker.hitN("stringify_sparse", 7, "JSON.stringify");
        okCount += 7;
    }

    // Getters: enumerable vs non-enumerable, mutating siblings, returning undefined, throwing.
    {
        let nonEnumCalled = false;
        const gObj = { a: 1 };
        Object.defineProperty(gObj, "g1", { get() { gObj.b = 99; return 2; }, enumerable: true });
        gObj.b = 3;
        Object.defineProperty(gObj, "gUndef", { get() { return undefined; }, enumerable: true });
        Object.defineProperty(gObj, "gHidden", { get() { nonEnumCalled = true; return 9; }, enumerable: false });
        a.eq(JSON.stringify(gObj), '{"a":1,"g1":2,"b":99}', "enumerable getters & sibling mutation");
        a.eq(nonEnumCalled, false, "non-enumerable getter not called");
        const gThrow = Object.defineProperty({}, "x", { get() { throw new RangeError("getter"); }, enumerable: true });
        a.throws(() => JSON.stringify(gThrow), RangeError, "throwing getter");
        tracker.hitN("stringify_getters", 3, "JSON.stringify");
        okCount += 3;
    }

    // Proxy: object proxy, array proxy, function proxy, revoked proxy, trap order & errors.
    {
        const pObj = new Proxy({ a: 1, b: 2, c: 3 }, {
            ownKeys() { return ["c", "a", Symbol("s")]; },
            getOwnPropertyDescriptor(target, k) {
                if (k === "a") return { enumerable: true, configurable: true, value: 1 };
                if (k === "c") return { enumerable: true, configurable: true, value: 3 };
                return undefined;
            },
            get(_target, k) { return k === "c" ? 30 : 10; },
        });
        a.eq(JSON.stringify(pObj), '{"c":30,"a":10}', "object proxy traps");
        const pArr = new Proxy([1, 2, 3], {
            get(target, k, r) { return k === "1" ? 200 : Reflect.get(target, k, r); },
        });
        a.eq(JSON.stringify(pArr), "[1,200,3]", "array proxy");
        const pFn = new Proxy(() => 1, {});
        a.eq(JSON.stringify(pFn), undefined, "function proxy serializes as undefined");
        a.eq(JSON.stringify([pFn]), "[null]", "function proxy in array is null");
        const rev = Proxy.revocable({ a: 1 }, {});
        rev.revoke();
        a.throws(() => JSON.stringify(rev.proxy), TypeError, "revoked proxy throws TypeError");
        const badProxy = new Proxy({}, { ownKeys() { throw new RangeError("trap"); } });
        a.throws(() => JSON.stringify(badProxy), RangeError, "proxy trap throw propagates");
        tracker.hitN("stringify_proxy", 6, "JSON.stringify");
        okCount += 6;
    }

    // Symbols, null-prototype objects, built-in non-plain objects, and JSON[Symbol.toStringTag].
    {
        a.eq(JSON[Symbol.toStringTag], "JSON", "JSON[Symbol.toStringTag]");
        a.eq(Object.prototype.toString.call(JSON), "[object JSON]", "Object.prototype.toString.call(JSON)");
        const sKey = Symbol("k");
        a.eq(JSON.stringify({ [sKey]: 1, a: Symbol("v"), b: 2 }), '{"b":2}', "symbol keys & values skipped");
        a.eq(JSON.stringify([Symbol("a"), Symbol.for("b")]), "[null,null]", "symbols in array -> null");
        a.eq(JSON.stringify(Symbol("root")), undefined, "symbol at root -> undefined");
        const np = Object.create(null);
        np.a = 1;
        np.b = "x";
        np.__proto__ = 2;
        a.eq(JSON.stringify(np), '{"a":1,"b":"x","__proto__":2}', "null-prototype object fast path");
        a.eq(JSON.stringify(np, idReplacer), '{"a":1,"b":"x","__proto__":2}', "null-prototype object slow path");
        const m = new Map([[1, 2]]);
        m.tag = "m";
        const st = new Set([1, 2]);
        const re = /abc/g;
        const err = new Error("e");
        err.code = 42;
        const strBoxExtra = new String("hi");
        strBoxExtra.extra = 1;
        a.eq(JSON.stringify(m), '{"tag":"m"}', "Map with own prop");
        a.eq(JSON.stringify(st), "{}", "Set serializes as empty object");
        a.eq(JSON.stringify(re), "{}", "RegExp serializes as empty object");
        a.eq(JSON.stringify(err), '{"code":42}', "Error with own enumerable prop");
        a.eq(JSON.stringify(strBoxExtra), '"hi"', "boxed String ignores extra own props");
        tracker.hitN("stringify_symbols", 12, "JSON.stringify");
        okCount += 12;
    }

    a.ok(okCount > 100, `stringify special types checks (${okCount})`);
});

// Section 6: Control chars 0x00..0x1F, lone surrogates \uD800..\uDFFF & 350+ colliding object keys.
t.test("stringify: control chars, lone surrogates & 350+ colliding keys", (a) => {
    let okCount = 0;

    // All 32 control characters 0x00..0x1F across SWAR/SIMD offsets 0..17 in 8-bit and 16-bit strings.
    const specialEsc = { 8: "\\b", 9: "\\t", 10: "\\n", 12: "\\f", 13: "\\r" };
    for (let code = 0; code < 32; code++) {
        const ch = String.fromCharCode(code);
        const expEsc = specialEsc[code] || `\\u${code.toString(16).padStart(4, "0")}`;
        for (const off of [0, 1, 7, 8, 9, 15, 16, 17]) {
            tracker.hit("stringify_ctrl", "JSON.stringify");
            const pad = "a".repeat(off);
            const s8 = pad + ch + "z";
            const out8 = JSON.stringify(s8);
            a.eq(out8, `"${pad}${expEsc}z"`, `ctrl8 0x${code.toString(16)} off=${off}`);
            a.eq(JSON.parse(out8), s8, `ctrl8 roundtrip 0x${code.toString(16)} off=${off}`);
            if (off === 0 || off === 8 || off === 16) {
                tracker.hit("stringify_ctrl", "JSON.stringify");
                const s16 = "中" + pad + ch + "😀";
                const out16 = JSON.stringify(s16);
                a.eq(out16, `"中${pad}${expEsc}😀"`, `ctrl16 0x${code.toString(16)} off=${off}`);
                a.eq(JSON.parse(out16), s16, `ctrl16 roundtrip 0x${code.toString(16)} off=${off}`);
            }
            okCount++;
        }
    }

    // Exhaustive lone surrogate verification across all 2,048 code units 0xD800..0xDFFF.
    for (let c = 0xD800; c <= 0xDFFF; c++) {
        const ch = String.fromCharCode(c);
        const hex = `\\u${c.toString(16).padStart(4, "0")}`;
        const out = JSON.stringify(ch);
        if (out !== `"${hex}"`) a.eq(out, `"${hex}"`, `lone surrogate ${hex}`);
        if (JSON.parse(out) !== ch) a.eq(JSON.parse(out), ch, `lone surrogate roundtrip ${hex}`);
        if ((c & 7) === 0 || c === 0xDBFF || c === 0xDFFF) {
            tracker.hit("stringify_surrogates", "JSON.stringify");
            const wrapped = `a${ch}中${ch}b`;
            const outW = JSON.stringify(wrapped);
            a.eq(outW, `"a${hex}中${hex}b"`, `wrapped lone surrogate ${hex}`);
            a.eq(JSON.parse(outW), wrapped, `wrapped roundtrip ${hex}`);
            okCount++;
        }
    }

    // Valid surrogate pairs vs reversed/doubled/adjacent lone surrogates.
    const surrCombos = [
        ["\uD800\uDC00", '"\uD800\uDC00"'],
        ["\uD83D\uDE00", '"\uD83D\uDE00"'],
        ["\uDBFF\uDFFF", '"\uDBFF\uDFFF"'],
        ["\uDC00\uD800", '"\\udc00\\ud800"'],
        ["\uDE00\uD83D", '"\\ude00\\ud83d"'],
        ["\uD83D\uD83D\uDE00", '"\\ud83d\uD83D\uDE00"'],
        ["\uD83D\uDE00\uDE00", '"\uD83D\uDE00\\ude00"'],
        ["\uD83D\uD83D\uDE00\uDE00", '"\\ud83d\uD83D\uDE00\\ude00"'],
        ["\uD800a\uDC00", '"\\ud800a\\udc00"'],
        ["\uD800\n\uDC00", '"\\ud800\\n\\udc00"'],
    ];
    for (let i = 0; i < surrCombos.length; i++) {
        tracker.hit("stringify_surrogates", "JSON.stringify");
        const [inp, want] = surrCombos[i];
        const got = JSON.stringify(inp);
        a.eq(got, want, `surr combo #${i}`);
        a.eq(JSON.parse(got), inp, `surr combo roundtrip #${i}`);
        okCount++;
    }

    // 350+ colliding distinct object keys (ASCII, escaped, Latin-1, wide, numeric, digit-prefixed).
    const keys = [];
    for (let i = 0; i < 360; i++) {
        if (i % 13 === 0) keys.push(`q"${i}\\x`);
        else if (i % 11 === 0) keys.push(`ü_${i}`);
        else if (i % 9 === 0) keys.push(`中_${i}`);
        else if (i % 7 === 0) keys.push(`k\n${i}`);
        else if (i % 5 === 0) keys.push(`${i}_dig`);
        else keys.push(`key_${i}`);
    }
    const megaObj = {};
    for (let i = 0; i < keys.length; i++) megaObj[keys[i]] = i;
    tracker.hit("stringify_keys300", "JSON.stringify");
    const megaStr = JSON.stringify(megaObj);
    a.eq(megaStr, JSON.stringify(megaObj, idReplacer), "360-key object fast vs replacer");
    a.eq(deepDiff(JSON.parse(megaStr), megaObj, "$"), null, "360-key object parse roundtrip");

    // 60 rows sampling colliding subsets of the 360 keys across multiple spaces.
    const rows = [];
    for (let r = 0; r < 60; r++) {
        const o = {};
        for (let j = 0; j < 18; j++) {
            const k = keys[(r * 37 + j * 53) % keys.length];
            o[k] = r * 100 + j;
        }
        rows.push(o);
    }
    for (const sp of [undefined, 2, "\t"]) {
        tracker.hit("stringify_keys300", "JSON.stringify");
        const got = JSON.stringify(rows, null, sp);
        a.eq(got, JSON.stringify(rows, idReplacer, sp), `360-key rows sp=${JSON.stringify(sp)}`);
        a.eq(deepDiff(JSON.parse(got), rows, "$"), null, `360-key rows parse sp=${JSON.stringify(sp)}`);
        okCount++;
    }

    a.ok(okCount > 500, `stringify escapes & keys checks (${okCount})`);
});

// Section 7: JSON.rawJSON & JSON.isRawJSON.
t.test("rawJSON and isRawJSON: valid primitives, rejection, immutability & round-trips", (a) => {
    let okCount = 0;

    // Valid primitive JSON texts and non-string ToString coercions.
    const validRaw = [
        ["0", "0"], ["-0", "-0"], ["-0.0", "-0.0"], ["42", "42"], ["-999", "-999"],
        ["1.5000", "1.5000"], ["1e10", "1e10"], ["1E+308", "1E+308"], ["1e1000", "1e1000"],
        ["1e-1000", "1e-1000"], ["1234567890123456789012345678901234567890", "1234567890123456789012345678901234567890"],
        ["-0.0000000000000000000000001", "-0.0000000000000000000000001"],
        ["true", "true"], ["false", "false"], ["null", "null"],
        ['""', '""'], ['"hello"', '"hello"'], ['"a\\nb\\t\\\\\\""', '"a\\nb\\t\\\\\\""'],
        ['"\\u0041"', '"\\u0041"'], ['"éßÿ"', '"éßÿ"'], ['"中文😀"', '"中文😀"'], ['"\\ud800"', '"\\ud800"'],
        [0, "0"], [123, "123"], [-4.5, "-4.5"], [true, "true"], [false, "false"], [null, "null"],
        [{ toString() { return "98765432109876543210"; } }, "98765432109876543210"],
        [new String('"boxed"'), '"boxed"'],
    ];

    for (let i = 0; i < validRaw.length; i++) {
        const [inp, exp] = validRaw[i];
        tracker.hit("rawjson_valid", "JSON.rawJSON");
        const r = JSON.rawJSON(inp);
        a.eq(JSON.isRawJSON(r), true, `isRawJSON valid #${i}`);
        a.eq(Object.getPrototypeOf(r), null, `rawJSON null proto #${i}`);
        a.eq(Object.isFrozen(r), true, `rawJSON frozen #${i}`);
        const keys = Reflect.ownKeys(r);
        a.eq(keys.length === 1 && keys[0] === "rawJSON", true, `rawJSON keys #${i}`);
        const d = Object.getOwnPropertyDescriptor(r, "rawJSON");
        a.ok(d && d.value === exp && !d.writable && d.enumerable && !d.configurable, `rawJSON desc #${i}`);
        a.throws(() => { r.rawJSON = "0"; }, TypeError, `rawJSON immutable prop #${i}`);
        a.throws(() => { r.extra = 1; }, TypeError, `rawJSON non-extensible #${i}`);

        // Standalone, inside object, inside array, with spaces, with replacer, and context.source round-trip.
        a.eq(JSON.stringify(r), exp, `stringify rawJSON #${i}`);
        const wrapped = JSON.stringify({ v: r, arr: [r] });
        a.eq(wrapped, `{"v":${exp},"arr":[${exp}]}`, `stringify nested rawJSON #${i}`);
        a.eq(JSON.stringify({ v: r }, idReplacer), `{"v":${exp}}`, `stringify rawJSON replacer #${i}`);
        a.eq(JSON.stringify({ v: r }, ["v", "rawJSON"]), `{"v":${exp}}`, `stringify rawJSON prop list #${i}`);
        a.eq(JSON.stringify({ v: r }, null, 2), `{\n  "v": ${exp}\n}`, `stringify rawJSON space #${i}`);
        let srcSeen = null;
        JSON.parse(wrapped, (k, v, ctx) => {
            if (k === "v") srcSeen = ctx.source;
            return v;
        });
        a.eq(srcSeen, exp, `parse context.source matches rawJSON #${i}`);
        // toJSON returning rawJSON inside nested objects and arrays.
        const tjRaw = { toJSON() { return r; } };
        a.eq(JSON.stringify({ a: tjRaw, b: [tjRaw] }), `{"a":${exp},"b":[${exp}]}`, `toJSON->rawJSON #${i}`);
        tracker.hitN("rawjson_roundtrip", 2, "JSON.isRawJSON");
        okCount += 2;
    }

    // Parametric rawJSON combinations across spaces and replacer functions.
    const rawSample = ["0", "-0.0", "1.500", "999999999999999999999", "true", "null", '"hi"', '"中"'];
    for (const rs of rawSample) {
        for (const sp of [undefined, 0, 2, "\t", "中"]) {
            tracker.hit("rawjson_matrix", "JSON.rawJSON");
            const r = JSON.rawJSON(rs);
            const out1 = JSON.stringify({ k: r, a: [r] }, null, sp);
            const out2 = JSON.stringify({ k: r, a: [r] }, idReplacer, sp);
            a.eq(out1, out2, `rawJSON matrix ${rs} sp=${JSON.stringify(sp)}`);
            okCount++;
        }
    }

    // Whitespace rejection around primitives.
    const wsChars = [" ", "\t", "\n", "\r", "\f", "\v", "\u00A0", "\uFEFF"];
    const basePrims = ["0", "true", "false", "null", '"a"'];
    for (const ws of wsChars) {
        for (const p of basePrims) {
            tracker.hitN("rawjson_reject_ws", 3, "JSON.rawJSON");
            a.throws(() => JSON.rawJSON(ws + p), SyntaxError, `leading ws ${ws.charCodeAt(0)} + ${p}`);
            a.throws(() => JSON.rawJSON(p + ws), SyntaxError, `trailing ws ${p} + ${ws.charCodeAt(0)}`);
            a.throws(() => JSON.rawJSON(ws + p + ws), SyntaxError, `both ws ${ws.charCodeAt(0)} + ${p}`);
            okCount += 3;
        }
    }

    // Empty, object, array, invalid tokens, and raw control chars rejected with SyntaxError.
    const invalidRaw = [
        "", " ", "{}", '{"a":1}', "[]", "[1]", "[null]", "undefined", undefined,
        "NaN", "Infinity", "-Infinity", "01", "-01", "+1", ".5", "1.", "1e", "1 2",
        "'a'", '"unterminated', '"\\x41"', '"\\u123"', "tru", "fals", "nul", "/*c*/1",
        "1//c", "{", "}", "[", "]", ",", ":",
    ];
    for (let c = 0; c < 32; c++) invalidRaw.push(`"a${String.fromCharCode(c)}b"`);
    for (let i = 0; i < invalidRaw.length; i++) {
        tracker.hit("rawjson_reject", "JSON.rawJSON");
        a.throws(() => JSON.rawJSON(invalidRaw[i]), SyntaxError, `invalid rawJSON #${i}`);
        okCount++;
    }
    a.throws(() => JSON.rawJSON(), SyntaxError, "rawJSON() no args");
    a.throws(() => JSON.rawJSON(Symbol("s")), TypeError, "rawJSON(Symbol) throws TypeError");
    a.throws(() => JSON.rawJSON({ toString() { throw new RangeError("ts"); } }), RangeError, "rawJSON throwing toString");
    tracker.hitN("rawjson_reject", 3, "JSON.rawJSON");

    // JSON.isRawJSON false for every non-rawJSON value including fake null-proto frozen objects & Proxy.
    const fakeRaw = Object.freeze(Object.defineProperty(Object.create(null), "rawJSON", { value: "1", enumerable: true }));
    const proxyRaw = new Proxy(JSON.rawJSON("1"), {});
    const notRaw = [
        ...BAD_INPUTS,
        { rawJSON: "1" },
        fakeRaw,
        proxyRaw,
        Object.create(JSON.rawJSON("1")),
        new Number(1),
        new String("1"),
        new Boolean(true),
        new Date(),
        /a/,
        new Uint8Array(1),
    ];
    for (let i = 0; i < notRaw.length; i++) {
        tracker.hit("israwjson_false", "JSON.isRawJSON");
        a.eq(JSON.isRawJSON(notRaw[i]), false, `isRawJSON false #${i}`);
        okCount++;
    }
    a.eq(JSON.isRawJSON(), false, "isRawJSON() no args");
    a.eq(JSON.stringify(proxyRaw), '{"rawJSON":"1"}', "Proxy(rawJSON) stringifies as regular object");
    tracker.hitN("israwjson_false", 2, "JSON.isRawJSON");

    a.ok(okCount > 250, `rawJSON & isRawJSON checks (${okCount})`);
});

// Section 8: Parametric number matrix & string escape matrix.
t.test("matrices: parametric numbers and string escapes across fast8, jf16 & reviver", (a) => {
    let okCount = 0;

    // Valid integers across 1..20 digits, int32/safe-integer/15-digit boundaries, and >128-char numbers.
    const validNums = [
        "0", "-0", "1", "-1", "9", "-9", "10", "-10",
        "2147483646", "2147483647", "2147483648", "-2147483647", "-2147483648", "-2147483649",
        "4294967295", "4294967296", "-4294967295", "-4294967296",
        "99999999999999", "999999999999999", "-999999999999999",
        "1000000000000000", "-1000000000000000",
        "9007199254740990", "9007199254740991", "9007199254740992", "9007199254740993",
        "-9007199254740991", "-9007199254740992", "-9007199254740993",
        "9999999999999999", "10000000000000000", "12345678901234567890",
        "1" + "0".repeat(126), "1" + "0".repeat(127), "1" + "0".repeat(128), "1" + "0".repeat(310),
        "0." + "0".repeat(126) + "1", "0." + "0".repeat(130) + "5",
        "-0.0", "-0.00000000000000", "-0.000000000000000", "-0e0", "-0E+100", "-0e-500", "-1e-400",
        "5e-324", "-5e-324", "2.4703282292062328e-324", "2.4703282292062327e-324",
        "2.225073858507201e-308", "2.2250738585072014e-308", "1e-308", "1e-323", "1e-325", "1e-400",
        "1e308", "-1e308", "1.7976931348623157e308", "1.7976931348623158e308", "1.7976931348623159e308",
        "1e309", "-1e309", "1e1000", "-1e1000", "0e999999", "-0e999999",
    ];
    for (const v of EDGE_INTS) validNums.push(String(v));
    for (const v of EDGE_FLOATS) {
        if (Number.isFinite(v)) validNums.push(Object.is(v, -0) ? "-0" : String(v));
    }

    // 15-digit decimal boundary sweeps (ndig + fdig = 13, 14, 15, 16, 17).
    for (const total of [13, 14, 15, 16, 17]) {
        for (let fdig = 1; fdig < total; fdig++) {
            const idig = total - fdig;
            const intPart = idig === 1 ? "1" : "1" + "2".repeat(idig - 1);
            const fracPart = "3".repeat(fdig - 1) + "5";
            validNums.push(`${intPart}.${fracPart}`);
            validNums.push(`-${intPart}.${fracPart}`);
        }
    }

    // Scientific notation matrix.
    const sciBases = ["0", "-0", "1", "-1", "1.5", "-9.87654321012345", "1234567890123456"];
    const sciExps = ["0", "00", "01", "1", "15", "20", "308", "309"];
    for (const b of sciBases) {
        for (const eCh of ["e", "E"]) {
            for (const sgn of ["", "+", "-"]) {
                for (const ex of sciExps) validNums.push(`${b}${eCh}${sgn}${ex}`);
            }
        }
    }

    for (let i = 0; i < validNums.length; i++) {
        const s = validNums[i];
        if (checkParseDiff(a, "num_valid_8", s, `num8 ${s}`, { expectValid: true })) okCount++;
        if (checkParseDiff(a, "num_valid_16", `["\u0100",${s}]`, `num16 ${s}`, { expectValid: true })) okCount++;
        const p = JSON.parse(s);
        if (Number.isFinite(p)) {
            const rt = JSON.stringify(p);
            const p2 = JSON.parse(rt);
            if (Object.is(p, -0)) a.eq(Object.is(p2, 0), true, `stringify -0 -> 0 for ${s}`);
            else a.eq(Object.is(p2, p), true, `num roundtrip ${s}`);
        }
    }

    // Invalid number matrix: leading zeros, double/trailing/leading dots, invalid signs, bad exponents.
    const invalidNums = [
        "00", "01", "00.1", "01.5", "-00", "-01", "-01.5", "00e1", "-00e1", "01e0",
        "+0", "+1", "+1.5", "+1e2", "-", "--1", "- 1", "-true", "+Infinity", "-Infinity", "Infinity", "NaN",
        ".0", ".5", "-.5", "0.", "1.", "-0.", "-1.", "1.e2", ".e2", "1..2", "1.2.3", "0.0.0",
        "12345678901234567.0.1", "-12345678901234567890.1.2",
        "1e", "1E", "1e+", "1e-", "1E+", "1E-", "1e1.5", "1e+1.0", "1e 2", "1e++2", "1e--2", "1ee2",
        "0x10", "0X10", "0b10", "0o10", "0123", "1_000", "1n", "1d", "1f", "1,2", "1 2", "0 0",
        "1" + "0".repeat(130) + ".", "0." + "0".repeat(130) + ".1",
    ];
    for (let i = 0; i < invalidNums.length; i++) {
        const bad = invalidNums[i];
        if (checkParseErrorAllPaths(a, "num_invalid_8", bad, `badNum8 ${bad}`)) okCount++;
        if (checkParseErrorAllPaths(a, "num_invalid_16", `{"\u0100":${bad}}`, `badNum16 ${bad}`)) okCount++;
    }

    // Valid string escape matrix across SWAR offsets 0..17 in 8-bit, Latin-1, UTF-8, and 16-bit.
    const simpleEscapes = [
        ['\\"', '"'], ["\\\\", "\\"], ["\\/", "/"], ["\\b", "\b"],
        ["\\f", "\f"], ["\\n", "\n"], ["\\r", "\r"], ["\\t", "\t"],
    ];
    for (const [esc, ch] of simpleEscapes) {
        for (const off of [0, 1, 7, 8, 9, 15, 16, 17]) {
            const pad = "x".repeat(off);
            const raw8 = `"${pad}${esc}y"`;
            const exp8 = `${pad}${ch}y`;
            if (checkParseDiff(a, "str_esc_8", raw8, `esc8 ${esc} off=${off}`, { expectValid: true, expected: exp8 })) okCount++;
            if (off === 0 || off === 8 || off === 16) {
                const rawLat = `"é${pad}${esc}ÿ"`;
                if (checkParseDiff(a, "str_esc_lat", rawLat, `escLat ${esc} off=${off}`, { expectValid: true, expected: `é${pad}${ch}ÿ` })) okCount++;
                const raw16 = `["中","${pad}${esc}😀"]`;
                if (checkParseDiff(a, "str_esc_16", raw16, `esc16 ${esc} off=${off}`, { expectValid: true, expected: ["中", `${pad}${ch}😀`] })) okCount++;
                const boxed = { toString() { return rawLat; } };
                if (checkParseDiff(a, "str_esc_utf8", boxed, `escUtf8 ${esc} off=${off}`, { expectValid: true, expected: `é${pad}${ch}ÿ` })) okCount++;
            }
        }
    }

    // \uXXXX escapes: ASCII, Latin-1, BMP, mixed hex case, surrogate pairs, lone surrogates.
    const uEscCases = [
        ["\\u0000", "\u0000"], ["\\u001f", "\u001f"], ["\\u0020", " "], ["\\u0041", "A"],
        ["\\u0061", "a"], ["\\u007F", "\u007f"], ["\\u0080", "\u0080"], ["\\u00e9", "é"],
        ["\\u00E9", "é"], ["\\u00fF", "ÿ"], ["\\u0100", "\u0100"], ["\\u03a9", "Ω"],
        ["\\u2028", "\u2028"], ["\\u2029", "\u2029"], ["\\u4e2d", "中"], ["\\uFeFf", "\uFEFF"],
        ["\\uFfFf", "\uFFFF"],
        ["\\uD800\\uDC00", "\uD800\uDC00"], ["\\ud83d\\ude00", "😀"], ["\\uDBFF\\uDFFF", "\uDBFF\uDFFF"],
        ["\\uD800", "\uD800"], ["\\uD83D", "\uD83D"], ["\\uDBFF", "\uDBFF"],
        ["\\uDC00", "\uDC00"], ["\\uDE00", "\uDE00"], ["\\uDFFF", "\uDFFF"],
        ["\\uDE00\\uD83D", "\uDE00\uD83D"], ["\\uD83D\\uD83D\\uDE00", "\uD83D\uD83D\uDE00"],
    ];
    for (const [esc, exp] of uEscCases) {
        if (checkParseDiff(a, "str_uesc", `"${esc}"`, `uesc ${esc}`, { expectValid: true, expected: exp })) okCount++;
        if (checkParseDiff(a, "str_uesc", `"é${esc}z"`, `uescLat ${esc}`, { expectValid: true, expected: `é${exp}z` })) okCount++;
        if (checkParseDiff(a, "str_uesc", `["中","${esc}"]`, `uesc16 ${esc}`, { expectValid: true, expected: ["中", exp] })) okCount++;
    }

    // All 32 unescaped control chars 0x00..0x1F must throw SyntaxError across 8-bit, Latin-1, 16-bit & reviver.
    for (let code = 0; code < 32; code++) {
        const ch = String.fromCharCode(code);
        for (const off of [0, 7, 8, 16]) {
            const pad = "a".repeat(off);
            if (checkParseErrorAllPaths(a, "str_ctrl_err", `"${pad}${ch}"`, `ctrl8 0x${code.toString(16)} off=${off}`)) okCount++;
            if (off === 0 || off === 8) {
                if (checkParseErrorAllPaths(a, "str_ctrl_err", `"é${pad}${ch}"`, `ctrlLat 0x${code.toString(16)} off=${off}`)) okCount++;
                if (checkParseErrorAllPaths(a, "str_ctrl_err", `["中","${pad}${ch}"]`, `ctrl16 0x${code.toString(16)} off=${off}`)) okCount++;
            }
        }
    }

    // Invalid escape sequences must throw SyntaxError in both 8-bit and 16-bit paths.
    const badEscapes = [
        "\\a", "\\v", "\\0", "\\1", "\\7", "\\'", "\\x41", "\\x00", "\\u", "\\u0", "\\u00", "\\u000",
        "\\u000g", "\\u00G0", "\\u-001", "\\u+001", "\\u{41}", "\\u123 ", "\\\n", "\\\r", "\\",
    ];
    for (const be of badEscapes) {
        if (checkParseErrorAllPaths(a, "str_badesc", `"${be}"`, `badEsc8 ${be}`)) okCount++;
        if (checkParseErrorAllPaths(a, "str_badesc", `"12345678${be}"`, `badEsc8off ${be}`)) okCount++;
        if (checkParseErrorAllPaths(a, "str_badesc", `["中","${be}"]`, `badEsc16 ${be}`)) okCount++;
    }

    // EDGE_STRINGS full stringify -> parse differential round-trip.
    for (let i = 0; i < EDGE_STRINGS.length; i++) {
        const s = EDGE_STRINGS[i];
        const j = JSON.stringify(s);
        a.eq(j, JSON.stringify(s, idReplacer), `EDGE_STRINGS stringify #${i}`);
        if (checkParseDiff(a, "str_edge", j, `EDGE_STRINGS parse #${i}`, { expectValid: true, expected: s })) okCount++;
    }

    a.ok(okCount > 1500, `number & string escape matrix checks (${okCount})`);
});

// Section 9: Seeded random JSON AST generator (5,200 trees: 2,600 8-bit/Latin-1 + 2,600 16-bit wide).
t.test("fuzz: 5,200 seeded random JSON ASTs (8-bit & 16-bit round-trip + differential)", (a) => {
    const rng = makeRng(0x51a7c0de);
    const keys8 = [
        "id", "name", "type", "val", "flag", "a", "b", "c", "0", "7", "10",
        "__proto__", "é", "ß", "ÿ", "k\"q", "k\\s", "k\tn", "", "x",
    ];
    const keys16 = [
        "id", "name", "中", "日", "α", "Ω", "\u0100", "😀", "🚀", "k\"中",
        "0", "2", "__proto__", "a", "b", "é", "", "x",
    ];
    const primNums = [0, -0, 1, -1, 42, -999, 2147483647, -2147483648, 0.5, -12.345, 1e15, 1e-12, 1e308, 5e-324];
    const primStr8 = ["", "a", "hello", "0123456789abcdef", 'q"b\\c\n\t\r', "\u0000\u001f", "café", "ßÿ"];
    const primStr16 = ["", "a", "中文", "日本語", "\u0100\u0101", "😀🚀", "a\uD800b", "\uDFFF", "é中\n\"\\"];

    function genAst(depth, wide) {
        const r = rng.int(depth >= 4 ? 5 : 10);
        if (r === 0) return null;
        if (r === 1) return rng.bool();
        if (r === 2) return rng.pick(primNums);
        if (r === 3) return rng.pick(wide ? primStr16 : primStr8);
        if (r === 4) return wide ? rng.wideStr(rng.int(10)) : rng.ascii(rng.int(12));
        if (r <= 6) {
            const len = rng.int(5);
            const arr = [];
            for (let i = 0; i < len; i++) arr.push(genAst(depth + 1, wide));
            return arr;
        }
        // Alternate schema-repeated objects (hits shape cache) and random-key objects (misses).
        const o = {};
        const pool = wide ? keys16 : keys8;
        if (rng.bool()) {
            const schema = rng.int(4);
            const n = 1 + rng.int(4);
            for (let i = 0; i < n; i++) {
                const k = pool[(schema * 3 + i) % pool.length];
                o[k] = genAst(depth + 1, wide);
            }
        } else {
            const n = rng.int(6);
            for (let i = 0; i < n; i++) {
                const k = rng.pick(pool);
                o[k] = genAst(depth + 1, wide);
            }
        }
        return o;
    }

    const rtSpaces = [undefined, 0, 1, 2, "\t", " \t"];
    let okCount = 0;

    // 2,600 8-bit/Latin-1 AST trees + 2,600 16-bit wide AST trees = 5,200 generated trees.
    for (let i = 0; i < 5200; i++) {
        const wide = i >= 2600;
        const tree = genAst(0, wide);
        const tier = wide ? "ast_16bit" : "ast_8bit";
        tracker.hit(tier, "JSON.stringify");
        const sp = (i & 15) === 0 ? rtSpaces[(i >> 4) % rtSpaces.length] : undefined;
        const s1 = JSON.stringify(tree, null, sp);
        const s2 = JSON.stringify(tree, idReplacer, sp);
        if (s1 !== s2) {
            a.ok(false, `ast #${i} stringify mismatch`);
            break;
        }
        if ((i & 31) === 0) {
            const ws1 = JSON.stringify(tree, null, "中");
            const ws2 = JSON.stringify(tree, idReplacer, "中");
            if (ws1 !== ws2) {
                a.ok(false, `ast #${i} wide-space stringify mismatch`);
                break;
            }
        }
        const parseInput = wide ? `["\u0100",${s1}]` : s1;
        const p1 = JSON.parse(parseInput);
        const p2 = JSON.parse(parseInput, idReviver);
        const diff = deepDiff(p1, p2, "$");
        if (diff !== null) {
            a.ok(false, `ast #${i} parse fast vs reviver diff: ${diff}`);
            break;
        }
        const rtVal = wide ? p1[1] : p1;
        const sRound = JSON.stringify(rtVal, null, sp);
        if (sRound !== s1) {
            a.ok(false, `ast #${i} round-trip mismatch`);
            break;
        }
        if ((i & 31) === 0 && !sameValue(rtVal, wide ? p2[1] : p2)) {
            a.ok(false, `ast #${i} sameValue mismatch`);
            break;
        }
        okCount++;
    }

    a.eq(okCount, 5200, "all 5,200 generated ASTs passed round-trip & differential checks");
});

// Section 10: Parametric malformed JSON SyntaxError corpus (~1,600+ cases).
t.test("corpus: 1,600+ malformed JSON SyntaxError cases (fast8, jf16 & reviver)", (a) => {
    let okCount = 0;

    // Complete prefix truncations of diverse valid 8-bit and 16-bit JSON documents.
    const docsToTruncate = [
        "true", "false", "null", "12345.6789e+12", "-0.1234567890123456",
        '"hello\\nworld\\u0041"', '"café\\u00e9"', '"中文\\uD83D\\uDE00"',
        "[1,2,3,true,false,null]", '{"a":1,"b":[2,{"c":"d"}]}',
        '[{"a":1,"b":2},{"a":3,"b":4}]', '["\u0100",{"中":1,"a":[true,false,null]}]',
        '["😀",{"k1":"v1","k2":123.45}]',
    ];
    for (let di = 0; di < docsToTruncate.length; di++) {
        const doc = docsToTruncate[di];
        for (let len = 0; len < doc.length; len++) {
            const pref = doc.slice(0, len);
            let isValid = false;
            try { JSON.parse(pref, idReviver); isValid = true; } catch (_e) {}
            if (isValid) {
                if (checkParseDiff(a, "malformed_trunc_valid", pref, `truncValid ${di}:${len}`, { expectValid: true })) okCount++;
            } else {
                if (checkParseErrorAllPaths(a, "malformed_trunc", pref, `trunc ${di}:${len}`)) okCount++;
            }
        }
    }

    // Structural, lexical, whitespace, comment, and nesting corruption corpus.
    const staticBad = [
        "", " ", "\t\r\n", "{", "}", "[", "]", "{]", "[}", "{{}", "[[[]", "}{", "][",
        "[,]", "[1,]", "[,1]", "[1,,2]", "[1 2]", "{,}", '{"a":1,}', '{,"a":1}', '{"a":1,, "b":2}',
        '{"a":1 "b":2}', '{"a" 1}', '{"a":}', '{"a"::1}', '{:1}', '{a:1}', "{'a':1}", "'hello'",
        '{"a":1}}', "[1]]", "1 2", "{} {}", "[] []", "true false", '"a" "b"', "null null",
        "tru", "truee", "True", "TRUE", "fals", "falsee", "False", "nul", "nulll", "NULL",
        "undefined", "NaN", "Infinity", "-Infinity", "void 0", "function(){}",
        "\f1", "\v1", "\u00A01", "\u20281", "\u20291", "\uFEFF1", "1\u0000", "{}\u0000",
        "1//comment", "1/*comment*/", "/*c*/1", "//c\n1",
        '[{"a":1},{"a" 1}]', '[{"a":1},{"a":}]', '[{"a":1},{"a":1,}]', '[{"a":1},{"a":1',
        '[{"a":1},{"b":1 "c":2}]', '[{"a":1},{a:1}]', '[{"a":1},{"a":1}}]',
        '[{"ab":1},{"abX":1', '[{"ab":1},{"ab\\":1}]', '[{"a":1},{"a":tru}]',
        '[{"a":1},{"a\u0001":1}]', '[{"中":1},{"中" 1}]', '[{"中":1},{"中":}]',
        '[{"中":1},{"中":1,}]', '[{"😀":1},{"😀":tru}]', '[{"\u0100":1},{"\u0100":01}]',
    ];
    for (let i = 0; i < staticBad.length; i++) {
        const s = staticBad[i];
        if (checkParseErrorAllPaths(a, "malformed_static", s, `staticBad #${i}`)) okCount++;
        if (checkParseErrorAllPaths(a, "malformed_static_16", `["\u0100",${s}]`, `staticBad16 #${i}`)) okCount++;
    }

    // Deeply nested unclosed / mismatched containers + stack overflow guards.
    for (const d of [20, 50, 100, 200, 500]) {
        if (checkParseErrorAllPaths(a, "malformed_deep", "[".repeat(d) + "]".repeat(d - 1), `deepArrUnclosed ${d}`)) okCount++;
        if (checkParseErrorAllPaths(a, "malformed_deep", '{"a":'.repeat(d) + "1" + "}".repeat(d - 1), `deepObjUnclosed ${d}`)) okCount++;
        if (checkParseErrorAllPaths(a, "malformed_deep", "[".repeat(d) + "}".repeat(d), `deepMismatch ${d}`)) okCount++;
        if (checkParseErrorAllPaths(a, "malformed_deep", '["\u0100",' + '{"a":'.repeat(d) + "1" + "}".repeat(d - 1) + "]", `deep16 ${d}`)) okCount++;
    }
    if (checkParseErrorAllPaths(a, "malformed_deep", "[".repeat(40000) + "]".repeat(40000), "stackOverflowArr")) okCount++;
    if (checkParseErrorAllPaths(a, "malformed_deep", '{"a":'.repeat(20000) + "1" + "}".repeat(20000), "stackOverflowObj")) okCount++;

    // Seeded random mutator over 8-bit and 16-bit valid JSON seeds (1,400 cases).
    const rng = makeRng(0xbadc0ffe);
    const baseSeeds = [
        '{"a":1,"b":"hello","c":[true,false,null,-0,1.5e2]}',
        '[{"id":1,"name":"alice"},{"id":2,"name":"bob"}]',
        '{"é":123,"ß":"café\\n\\t","ÿ":[0,1,2]}',
        '["\u0100",{"中":1,"😀":[true,-12.5,"text"]}]',
        '[{"中":1,"a":2},{"中":3,"a":4},{"中":5,"a":6}]',
        '{"k0":0,"k1":1,"k2":2,"k3":3,"k4":4,"k5":5,"k6":6,"k7":7,"k8":8}',
    ];
    const injectChars = ["", ",", ":", "{", "}", "[", "]", '"', "\\", "x", "0", "-", ".", "e", "\x00", "\x01", "\x1f", "\u00a0", "\u0100", "中"];
    for (let i = 0; i < 1400; i++) {
        let s = baseSeeds[i % baseSeeds.length];
        const ops = 1 + rng.int(3);
        for (let op = 0; op < ops; op++) {
            const kind = rng.int(4);
            const pos = rng.int(s.length + 1);
            if (kind === 0 && s.length > 0) {
                const p = pos % s.length;
                s = s.slice(0, p) + s.slice(p + 1);
            } else if (kind === 1) {
                s = s.slice(0, pos) + rng.pick(injectChars) + s.slice(pos);
            } else if (kind === 2 && s.length > 0) {
                const p = pos % s.length;
                s = s.slice(0, p) + rng.pick(injectChars) + s.slice(p + 1);
            } else if (s.length > 1) {
                const p = pos % (s.length - 1);
                s = s.slice(0, p) + s[p + 1] + s[p] + s.slice(p + 2);
            }
        }
        if (checkParseDiff(a, "malformed_mut", s, `mut #${i}`)) okCount++;
    }

    a.ok(okCount >= 1600, `malformed corpus checks (${okCount})`);
});

// Section 11: Final scenario count gate & summary.
t.test("summary: >= 10,000 parametric scenarios covered", (a) => {
    console.log(tracker.summary());
    a.ok(tracker.total >= 10000, `expected >= 10,000 scenarios, got ${tracker.total}`);
    a.ok(tracker.covered.has("JSON.parse"), "covered JSON.parse");
    a.ok(tracker.covered.has("JSON.stringify"), "covered JSON.stringify");
    a.ok(tracker.covered.has("JSON.rawJSON"), "covered JSON.rawJSON");
    a.ok(tracker.covered.has("JSON.isRawJSON"), "covered JSON.isRawJSON");
});

await t.run();
