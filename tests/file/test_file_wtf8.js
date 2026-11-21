// covers: dyna:file.readFile dyna:file.writeFile dyna:file.async.readFile dyna:file.async.writeFile
// F-WTF8-READ: readFile/writeFile {wtf8} (sync and async) are a lossless text round trip for any UTF-16 string, lone surrogates
// included (WTF-8, https://simonsapin.github.io/wtf-8/): a lone surrogate is its 3-byte generalized-UTF-8 form, a pair the 4-byte form.
// Decode = the WHATWG UTF-8 decoder with lead ED allowed up to BF (surrogate code points); every other ill-formed byte run is one
// U+FFFD per maximal subpart. Oracles: an independent JS model (prefix validity by interval test), TextDecoder on inputs with no
// ED A0..BF, a JS WTF-8 encoder for the written bytes. Replaces tests/lib/sysio.js readWtf8OrNull (tools/wpt.js uses readFile {wtf8});
// a deliberate change: a truncated surrogate prefix (ED A0, ED BF 41) is one U+FFFD here, two from that helper's TextDecoder split.
// Rule 18: hostile option getters/valueOf/Proxies/toString, bytes+wtf8, NUL bytes, empty, 1 Mi lone surrogates, a one-shot interrupt
// (small payloads and a 64-step op pad per turn: the engine polls interrupts per 10000 ops, so a loop of native calls can outlast the CLI grace: exit 113).
// Allocation failure and GC in flight for {wtf8}: tests/file/test_file_async_api.c (alloc hook, gc cases).
import { sections as __kitSections } from "../lib/kit.js";
import * as file from "dyna:file";
import * as sys from "dyna:sys";

const __kitS = __kitSections("test_file_wtf8");
const A = file.async;
const BIN = sys.args()[0];
let n = 0, bad = 0;
function ok(c, what) { n++; if (!c) { bad++; print("FAIL: " + what); } }
function thrown(f) { try { f(); return null; } catch (e) { return e; } }
const hex = (b) => Array.from(b, (x) => x.toString(16).padStart(2, "0")).join(" ");
const units = (s) => Array.from({ length: s.length }, (_, i) => s.charCodeAt(i).toString(16)).join(" ");
const TMPD = file.makeTempDir("wtf8_");
const T = TMPD.toString();
const P = (x) => T + "/" + x;
const SEED = +(sys.getEnv("DYN_FUZZ_SEED") || ((Date.now() % 1000000) + 1));
const ITERS = +(sys.getEnv("DYN_FUZZ_ITERS") || 1);
print("test_file_wtf8 seed " + SEED + " (DYN_FUZZ_SEED replays)");
let rs = SEED >>> 0;
function rnd() { rs ^= rs << 13; rs >>>= 0; rs ^= rs >>> 17; rs ^= rs << 5; rs >>>= 0; return rs / 4294967296; }
const below = (k) => Math.floor(rnd() * k);

function encModel(s) {
    const o = [];
    for (let i = 0; i < s.length; i++) {
        let c = s.charCodeAt(i);
        if (c >= 0xd800 && c <= 0xdbff && i + 1 < s.length) {
            const d = s.charCodeAt(i + 1);
            if (d >= 0xdc00 && d <= 0xdfff) { c = 0x10000 + ((c - 0xd800) << 10) + (d - 0xdc00); i++; }
        }
        if (c < 0x80) o.push(c);
        else if (c < 0x800) o.push(0xc0 | (c >> 6), 0x80 | (c & 63));
        else if (c < 0x10000) o.push(0xe0 | (c >> 12), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
        else o.push(0xf0 | (c >> 18), 0x80 | ((c >> 12) & 63), 0x80 | ((c >> 6) & 63), 0x80 | (c & 63));
    }
    return new Uint8Array(o);
}

const RANGE = [null, null, [0x80, 0x7ff], [0x800, 0xffff], [0x10000, 0x10ffff]];
function seqLen(b) { return b >= 0xc0 && b <= 0xdf ? 2 : b >= 0xe0 && b <= 0xef ? 3 : b >= 0xf0 && b <= 0xf7 ? 4 : 0; }
function fill(b, i, L, k, cont) {
    let c = b[i] & (k === 2 ? 0x1f : k === 3 ? 0x0f : 0x07);
    for (let j = 1; j < k; j++) c = c * 64 + ((j < L ? b[i + j] : cont) & 63);
    return c;
}
function prefixOk(b, i, L, k) {
    for (let j = 1; j < L; j++) if (b[i + j] < 0x80 || b[i + j] > 0xbf) return false;
    const lo = fill(b, i, L, k, 0x80), hi = fill(b, i, L, k, 0xbf), r = RANGE[k];
    return hi >= r[0] && lo <= r[1];
}
function decModel(b) {
    let s = "";
    for (let i = 0; i < b.length;) {
        const k = seqLen(b[i]);
        if (b[i] < 0x80) { s += String.fromCharCode(b[i++]); continue; }
        if (!k || !prefixOk(b, i, 1, k)) { s += "�"; i++; continue; }
        let L = 1;
        while (L < k && i + L < b.length && prefixOk(b, i, L + 1, k)) L++;
        if (L < k) { s += "�"; i += L; continue; }
        s += String.fromCodePoint(fill(b, i, k, k, 0));
        i += k;
    }
    return s;
}
const hasSurr = (b) => { for (let i = 0; i + 1 < b.length; i++) if (b[i] === 0xed && b[i + 1] >= 0xa0 && b[i + 1] <= 0xbf) return true; return false; };

function readW(bytes) { file.writeFile(P("r"), bytes); return file.readFile(P("r"), { wtf8: true }); }

__kitS.section("conformance vectors: surrogate code points, pairs, maximal subparts", () => {
    const V = [
        [[0xed, 0xa0, 0x80], "\ud800"], [[0xed, 0xaf, 0xbf], "\udbff"], [[0xed, 0xb0, 0x80], "\udc00"], [[0xed, 0xbf, 0xbf], "\udfff"],
        [[0xed, 0x9f, 0xbf], "퟿"], [[0xee, 0x80, 0x80], ""], [[0xf0, 0x90, 0x80, 0x80], "𐀀"],
        [[0xf4, 0x8f, 0xbf, 0xbf], "􏿿"], [[0xed, 0xa0, 0xbd, 0xed, 0xb8, 0x80], "😀"],
        [[0x61, 0xed, 0xa0, 0x80, 0x62], "a\ud800b"], [[0xed, 0xa0], "�"], [[0xed, 0xa0, 0x41], "�A"], [[0xed], "�"],
        [[0xed, 0xc0, 0x80], "���"], [[0xc0, 0x80], "��"], [[0xe0, 0x80, 0x80], "���"],
        [[0xe0, 0xa0], "�"], [[0xf0, 0x80, 0x80, 0x80], "����"], [[0xf4, 0x90, 0x80, 0x80], "����"],
        [[0xf0, 0x90, 0x80], "�"], [[0xf5], "�"], [[0xff, 0xfe], "��"], [[0x80], "�"], [[0xc2], "�"],
        [[0xef, 0xbb, 0xbf, 0x61], "﻿a"], [[0, 0xed, 0xa0, 0x80, 0], "\0\ud800\0"], [[], ""],
    ];
    for (const [b, want] of V) {
        const got = readW(new Uint8Array(b));
        ok(got === want, "[" + hex(b) + "] -> " + units(want) + ", got " + units(got));
        ok(decModel(new Uint8Array(b)) === want, "model agrees on [" + hex(b) + "]");
    }
    const lone = ["\ud800", "\udfff", "x\udbffy", "\udc00\ud800", "😀", "\ud83d"];
    for (const s of lone) {
        file.writeFile(P("w"), s, { wtf8: true });
        const b = file.readBytes(P("w"));
        ok(hex(b) === hex(encModel(s)), "writeFile {wtf8} " + units(s) + " -> " + hex(encModel(s)) + ", got " + hex(b));
        file.writeFile(P("u"), s);
        ok(file.readFile(P("u")) === s.toWellFormed(), "the default write still replaces lone surrogates (" + units(s) + ")");
    }
});

__kitS.section("property: random UTF-16 round-trips; random bytes match the model and TextDecoder", () => {
    const pool = [0x41, 0, 0x7f, 0x80, 0x7ff, 0x800, 0xd7ff, 0xd800, 0xdbff, 0xdc00, 0xdfff, 0xe000, 0xfeff, 0xfffd, 0xffff];
    let rt = 0, eqb = 0;
    for (let it = 0; it < 400 * ITERS; it++) {
        const L = [0, 1, 2, 3, 7, 64, 1000][below(7)];
        let s = "";
        for (let i = 0; i < L; i++) s += String.fromCharCode(rnd() < 0.6 ? pool[below(pool.length)] : below(0x10000));
        file.writeFile(P("p"), s, { wtf8: true });
        const b = file.readBytes(P("p"));
        if (hex(b) === hex(encModel(s))) eqb++; else if (eqb >= 0) print("bytes differ for " + units(s.slice(0, 16)));
        if (file.readFile(P("p"), { wtf8: true }) === s) rt++; else print("round trip lost " + units(s.slice(0, 16)));
    }
    ok(rt === 400 * ITERS && eqb === 400 * ITERS, "UTF-16 -> WTF-8 -> UTF-16 identity and encoder-model bytes (" + rt + ", " + eqb + " of " + 400 * ITERS + ")");
    const alpha = [0x00, 0x41, 0x7f, 0x80, 0x8f, 0x90, 0x9f, 0xa0, 0xbf, 0xc0, 0xc1, 0xc2, 0xdf, 0xe0, 0xed, 0xee, 0xef, 0xf0, 0xf4, 0xf5, 0xff];
    const td = new TextDecoder("utf-8");
    let mod = 0, tdc = 0, tdn = 0, dflt = 0;
    for (let it = 0; it < 3000 * ITERS; it++) {
        const b = new Uint8Array(below(20));
        for (let i = 0; i < b.length; i++) b[i] = rnd() < 0.75 ? alpha[below(alpha.length)] : below(256);
        const got = readW(b);
        if (got === decModel(b)) mod++; else if (mod - it > -4) print("model diff [" + hex(b) + "] " + units(got) + " vs " + units(decModel(b)));
        if (!hasSurr(b)) {
            tdn++;
            if (got === td.decode(b)) tdc++; else print("TextDecoder diff [" + hex(b) + "]");
        } else if (file.readFile(P("r")) === td.decode(b)) dflt++;
    }
    ok(mod === 3000 * ITERS, "readFile {wtf8} equals the independent model on " + mod + "/" + 3000 * ITERS + " random byte strings");
    ok(tdc === tdn && tdn > 500, "with no ED A0..BF it equals TextDecoder (" + tdc + "/" + tdn + ")");
    ok(dflt === 3000 * ITERS - tdn, "the default readFile still equals TextDecoder on surrogate-bearing input (" + dflt + ")");
});

await __kitS.section("async twins: same strings and bytes as sync", async () => {
    const s = "q𐀀\udfff\ud800\0" + "é".repeat(100);
    const w = await A.writeFile(P("a"), s, { wtf8: true });
    ok(w === encModel(s).length && hex(file.readBytes(P("a"))) === hex(encModel(s)), "async write {wtf8} writes the WTF-8 bytes (" + w + ")");
    ok((await A.readFile(P("a"), { wtf8: true })) === s, "async read {wtf8} round-trips");
    ok((await A.readFile(P("a"))) === file.readFile(P("a")) && file.readFile(P("a")).includes("�"), "async default read still repairs to U+FFFD");
    file.writeFile(P("ok8"), "plain é\u{1f600}");
    ok((await A.readFile(P("ok8"), { wtf8: true })) === "plain é\u{1f600}" && file.readFile(P("ok8"), { wtf8: true }) === "plain é\u{1f600}", "valid UTF-8 reads the same with {wtf8}");
    const ps = [];
    for (let i = 0; i < 32; i++) ps.push(A.readFile(P("a"), { wtf8: true }));
    ok((await Promise.all(ps)).every((x) => x === s), "32 concurrent async {wtf8} reads agree");
    ok((await A.writeFile(P("ab"), new Uint8Array([0xed, 0xa0]), { wtf8: true })) === 2 && hex(file.readBytes(P("ab"))) === "ed a0", "a bytes payload is written unchanged under {wtf8}");
});

__kitS.section("limits: empty, NUL, 1 Mi lone surrogates, a 4 MiB valid fast path", () => {
    file.writeFile(P("e"), "", { wtf8: true });
    ok(file.readFile(P("e"), { wtf8: true }) === "" && file.readBytes(P("e")).length === 0, "empty");
    const big = "\udc00".repeat(1 << 20);
    const t0 = Date.now();
    ok(file.writeFile(P("big"), big, { wtf8: true }) === 3 << 20, "1 Mi lone surrogates write 3 MiB");
    const back = file.readFile(P("big"), { wtf8: true });
    ok(back.length === 1 << 20 && back === big, "and read back as 1 Mi units (" + (Date.now() - t0) + " ms)");
    const v = "abcé".repeat(1 << 20);
    file.writeFile(P("v"), v);
    ok(file.readFile(P("v"), { wtf8: true }) === v, "4 MiB valid UTF-8 equals the default read");
    file.writeFile(P("tail"), new Uint8Array([0x61, 0xed, 0xbf]));
    ok(file.readFile(P("tail"), { wtf8: true }) === "a�", "a surrogate prefix cut at EOF is one U+FFFD");
});

await __kitS.section("hostile options", async () => {
    file.writeFile(P("h"), new Uint8Array([0xed, 0xa0, 0x80]));
    const e1 = thrown(() => file.readFile(P("h"), { bytes: true, wtf8: true }));
    ok(e1 instanceof TypeError && /bytes and wtf8/.test(e1.message), "bytes + wtf8 is a TypeError: " + e1);
    ok(thrown(() => A.readFile(P("h"), { bytes: true, wtf8: true })) instanceof TypeError, "async bytes + wtf8 throws synchronously");
    ok(thrown(() => file.readFile(P("h"), { wtf8: true, extra: 1 })) instanceof TypeError, "an unknown key next to wtf8 is a TypeError");
    let calls = 0;
    const vo = { valueOf() { calls++; return 0; } };
    ok(file.readFile(P("h"), { wtf8: vo }) === "\ud800" && calls === 0, "an object is truthy (ToBoolean), valueOf never called");
    ok(file.readFile(P("h"), { wtf8: 0 }) === "���" && file.readFile(P("h"), { wtf8: "" }) === "���", "falsy wtf8 is the default read");
    const g = thrown(() => file.readFile(P("h"), { get wtf8() { throw new RangeError("boom-w"); } }));
    ok(g instanceof RangeError && g.message === "boom-w", "a throwing wtf8 getter propagates (read)");
    const gw = thrown(() => file.writeFile(P("hw"), "\ud800", { get wtf8() { throw new RangeError("boom-ww"); } }));
    ok(gw instanceof RangeError && gw.message === "boom-ww" && !file.exists(P("hw")), "a throwing wtf8 getter propagates before anything is written");
    const ga = thrown(() => A.writeFile(P("hw"), "\ud800", { get wtf8() { throw new RangeError("boom-aw"); } }));
    ok(ga instanceof RangeError && ga.message === "boom-aw", "async: a throwing wtf8 getter throws synchronously");
    let reads = 0;
    const px = new Proxy({ wtf8: true }, { get(t, k) { if (k === "wtf8") reads++; return t[k]; } });
    ok(file.readFile(P("h"), px) === "\ud800" && reads === 1, "a Proxy bag: wtf8 read once (" + reads + ")");
    reads = 0;
    const pw = new Proxy({ wtf8: true }, { get(t, k) { if (k === "wtf8") reads++; return t[k]; } });
    ok(file.writeFile(P("hp"), "\udfff", pw) === 3 && reads === 1 && hex(file.readBytes(P("hp"))) === "ed bf bf", "a Proxy write bag: wtf8 read once, honoured");
    ok(thrown(() => file.writeFile(P("hx"), "\ud800", { wtf8: true, append: true, atomic: true })) instanceof TypeError, "atomic + append still a TypeError with wtf8");
    file.writeFile(P("ha"), "\ud800", { wtf8: true, atomic: true });
    file.writeFile(P("ha"), "\udc00", { wtf8: true, append: true });
    ok(file.readFile(P("ha"), { wtf8: true }) === "𐀀" && hex(file.readBytes(P("ha"))) === "ed a0 80 ed b0 80", "atomic then append: two lone halves on disk, one pair in the string");
    let ts = 0;
    ok(file.writeFile(P("hs"), { toString() { ts++; return "\udbff!"; } }, { wtf8: true }) === 4 && ts === 1 && file.readFile(P("hs"), { wtf8: true }) === "\udbff!", "an object payload is stringified once and written as WTF-8 too");
    const tt = thrown(() => file.writeFile(P("ht"), { toString() { throw new RangeError("boom-ts"); } }, { wtf8: true }));
    ok(tt instanceof RangeError && !file.exists(P("ht")), "a throwing toString propagates, nothing written");
    const d = new Uint8Array([1, 2, 3]);
    const te = thrown(() => file.writeFile(P("hd"), d, { get wtf8() { d.buffer.transfer(); return true; } }));
    ok(te instanceof TypeError && !file.exists(P("hd")), "an option getter that detaches the data: TypeError, nothing written (" + te + ")");
});

__kitS.section("a one-shot interrupt during a {wtf8} read/write loop ends the script cleanly", () => {
    for (const [name, body] of [["sync", "for (;;) { for (let k = 0; k < 64; k++); file.writeFile(p, s, { wtf8: true }); if (file.readFile(p, { wtf8: true }) !== s) throw 1; }"],
        ["async", "for (;;) { for (let k = 0; k < 64; k++); await file.async.writeFile(p, s, { wtf8: true }); if ((await file.async.readFile(p, { wtf8: true })) !== s) throw 1; }"]]) {
        const src = P("irq-" + name + ".mjs");
        file.writeFile(src, "import * as file from 'dyna:file';\nconst p = " + JSON.stringify(P("irq-" + name)) + ", s = '\\ud800x'.repeat(64);\n" + body + "\n");
        const r = sys.Exec(BIN, ["--timeout-ms", "300", src], { timeoutMs: 20000, encoding: "utf8" });
        ok(r.timedOut === false && r.code !== 0 && r.code !== 113 && /interrupted/.test(r.stderr), name + ": interrupted, not a hard exit: " + JSON.stringify(r).slice(0, 300));
        ok(file.readFile(P("irq-" + name), { wtf8: true }) === "\ud800x".repeat(64), name + ": the file holds a whole payload");
    }
});

file.removeAll(TMPD);
print("test_file_wtf8: " + n + " checks, " + bad + " failures");
__kitS.end();
