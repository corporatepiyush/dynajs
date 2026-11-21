// tools/js/gen-textk-tables.js -- regenerate src/core/textk/textk-tables.c: two-stage tables (128-code-point blocks) of
// the Unicode 17.0.0 General_Category (low 5 bits, textk.h TEXTK_GC_*) and White_Space (bit 7) of every code point, and of the
// normalization info (ccc, quick-check, has_lower) with full decompositions, primary compositions and simple lowercase mappings.
//
//     ./dynajs tools/js/gen-textk-tables.js > src/core/textk/textk-tables.c
//
// Sources (data, never committed): UCD_DIR (default .agent-work/ugc/ucd) holding UnicodeData.txt, PropList.txt, DerivedNormalizationProps.txt, CompositionExclusions.txt,
// GraphemeBreakProperty.txt (auxiliary/), emoji-data.txt (emoji/) and DerivedCoreProperties.txt of
// https://www.unicode.org/Public/17.0.0/ucd/, sha256-pinned below. Without them check-generated reports SKIPPED.
import * as sysmod from "dyna:sys";
import * as file from "dyna:file";
import { SHA256Hex } from "dyna:hash";
import { writeOut } from "../../tests/lib/sysio.js";

const PIN = {
    "UnicodeData.txt": "2e1efc1dcb59c575eedf5ccae60f95229f706ee6d031835247d843c11d96470c",
    "PropList.txt": "130dcddcaadaf071008bdfce1e7743e04fdfbc910886f017d9f9ac931d8c64dd",
    "DerivedNormalizationProps.txt": "71fd6a206a2c0cdd41feb6b7f656aa31091db45e9cedc926985d718397f9e488",
    "CompositionExclusions.txt": "2f239196ef3b5b61db5cc476e9bd80f534d15aa1b74e1be1dea5d042a344c85f",
    "GraphemeBreakProperty.txt": "d6b51d1d2ae5c33b451b7ed994b48f1f4dc62b2272a5831e7fd418514a6bae89",
    "emoji-data.txt": "2cb2bb9455cda83e8481541ecf5b6dfda66a3bb89efa3fa7c5297eccf607b72b",
    "DerivedCoreProperties.txt": "24c7fed1195c482faaefd5c1e7eb821c5ee1fb6de07ecdbaa64b56a99da22c08",
};
const GC = ["Lu", "Ll", "Lt", "Lm", "Lo", "Mn", "Mc", "Me", "Nd", "Nl", "No", "Pc", "Pd", "Ps", "Pe", "Pi", "Pf", "Po",
    "Sm", "Sc", "Sk", "So", "Zs", "Zl", "Zp", "Cc", "Cf", "Cs", "Co", "Cn"];
const BLK = 128;
const NCP = 0x110000;

function src(name) {
    const dir = sysmod.getEnv("UCD_DIR") || ".agent-work/ugc/ucd";
    let bytes;
    try { bytes = file.readFile(dir + "/" + name, { bytes: true }); } catch (e) { throw new Error("textk ucd sources missing: " + dir + "/" + name + " (set UCD_DIR)"); }
    const h = SHA256Hex(bytes);
    if (h !== PIN[name]) throw new Error("textk ucd source " + name + " has sha256 " + h + ", pinned " + PIN[name]);
    return new TextDecoder().decode(bytes);
}

export function build() {
    const val = new Uint8Array(NCP).fill(GC.indexOf("Cn"));
    let first = -1, firstGc = 0;
    for (const line of src("UnicodeData.txt").split("\n")) {
        if (!line) continue;
        const f = line.split(";");
        const cp = parseInt(f[0], 16);
        const gc = GC.indexOf(f[2]);
        if (gc < 0) throw new Error("unknown general category " + f[2]);
        if (/, First>$/.test(f[1])) { first = cp; firstGc = gc; continue; }
        if (/, Last>$/.test(f[1])) {
            if (first < 0 || firstGc !== gc) throw new Error("range mismatch at " + f[0]);
            val.fill(gc, first, cp + 1);
            first = -1;
            continue;
        }
        val[cp] = gc;
    }
    let ws = 0;
    for (const line of src("PropList.txt").split("\n")) {
        const m = /^([0-9A-F]+)(?:\.\.([0-9A-F]+))?\s*;\s*White_Space\b/.exec(line);
        if (!m) continue;
        const a = parseInt(m[1], 16), b = m[2] ? parseInt(m[2], 16) : a;
        for (let c = a; c <= b; c++) { val[c] |= 0x80; ws++; }
    }
    if (ws !== 25) throw new Error("expected 25 White_Space code points, found " + ws);
    const want = [[0x41, "Lu"], [0x61, "Ll"], [0x1c5, "Lt"], [0x2b0, "Lm"], [0x4e00, "Lo"], [0x300, "Mn"], [0x30, "Nd"], [0x20, "Zs"],
        [0x85, "Cc"], [0xe000, "Co"], [0xd800, "Cs"], [0x378, "Cn"], [0x10ffff, "Cn"], [0x2028, "Zl"], [0x2029, "Zp"], [0x2160, "Nl"], [0xbd, "No"]];
    for (const [c, g] of want) if ((val[c] & 0x1f) !== GC.indexOf(g)) throw new Error("self-check: U+" + c.toString(16) + " is not " + g);
    for (const c of [0x9, 0xa, 0xd, 0x20, 0x85, 0xa0, 0x1680, 0x2000, 0x200a, 0x2028, 0x2029, 0x202f, 0x205f, 0x3000])
        if (!(val[c] & 0x80)) throw new Error("self-check: U+" + c.toString(16) + " lost White_Space");
    if (val[0xfeff] & 0x80 || val[0x200b] & 0x80) throw new Error("self-check: U+FEFF/U+200B must not be White_Space");
    const blocks = [], seen = new Map(), idx = [];
    for (let b = 0; b < NCP / BLK; b++) {
        const key = String.fromCharCode(...val.subarray(b * BLK, (b + 1) * BLK));
        let id = seen.get(key);
        if (id === undefined) { id = blocks.length; seen.set(key, id); blocks.push(val.subarray(b * BLK, (b + 1) * BLK)); }
        idx.push(id);
    }
    return { idx, blocks };
}


function ranges(text, prop) {
    const out = [];
    const re = new RegExp("^([0-9A-F]+)(?:\\.\\.([0-9A-F]+))?\\s*;\\s*" + prop + "\\s*(?:;\\s*([A-Z]+))?\\s*(?:#|$)");
    for (const line of text.split("\n")) {
        const m = re.exec(line);
        if (m) out.push([parseInt(m[1], 16), m[2] ? parseInt(m[2], 16) : parseInt(m[1], 16), m[3] || ""]);
    }
    return out;
}

const SBASE = 0xac00, SCOUNT = 11172;

export function buildNorm() {
    const ccc = new Uint8Array(NCP), lower = new Int32Array(NCP).fill(-1);
    const canon = new Map(), compat = new Map();
    let first = -1;
    for (const line of src("UnicodeData.txt").split("\n")) {
        if (!line) continue;
        const f = line.split(";");
        const cp = parseInt(f[0], 16);
        if (/, First>$/.test(f[1])) { first = cp; continue; }
        const lo = first >= 0 ? first : cp;
        first = -1;
        for (let c = lo; c <= cp; c++) ccc[c] = parseInt(f[3], 10);
        if (f[5]) {
            const isCompat = f[5][0] === "<";
            const seq = f[5].replace(/^<[^>]*>\s*/, "").split(" ").map((x) => parseInt(x, 16));
            (isCompat ? compat : canon).set(cp, seq);
        }
        if (f[13]) lower[cp] = parseInt(f[13], 16);
    }
    const dnp = src("DerivedNormalizationProps.txt");
    const qc = (prop) => { const a = new Uint8Array(NCP); for (const [x, y, v] of ranges(dnp, prop)) a.fill(v === "M" ? 1 : 2, x, y + 1); return a; };
    const nfdQc = qc("NFD_QC"), nfkdQc = qc("NFKD_QC"), nfcQc = qc("NFC_QC"), nfkcQc = qc("NFKC_QC");
    const fce = new Uint8Array(NCP);
    for (const [x, y] of ranges(dnp, "Full_Composition_Exclusion")) fce.fill(1, x, y + 1);
    const memoC = new Map(), memoK = new Map();
    const fullC = (cp) => {
        if (memoC.has(cp)) return memoC.get(cp);
        const m = canon.get(cp);
        const r = m ? m.flatMap(fullC) : [cp];
        memoC.set(cp, r);
        return r;
    };
    const fullK = (cp) => {
        if (memoK.has(cp)) return memoK.get(cp);
        const m = canon.get(cp) || compat.get(cp);
        const r = m ? m.flatMap(fullK) : [cp];
        memoK.set(cp, r);
        return r;
    };
    const info = new Uint16Array(NCP);
    for (let c = 0; c < NCP; c++) {
        let v = ccc[c];
        const hangul = c >= SBASE && c < SBASE + SCOUNT;
        const hasC = canon.has(c) || hangul, hasK = hasC || compat.has(c);
        if (hasC !== (nfdQc[c] === 2)) throw new Error("NFD_QC disagrees with the canonical mappings at U+" + c.toString(16));
        if (hasK !== (nfkdQc[c] === 2)) throw new Error("NFKD_QC disagrees with the mappings at U+" + c.toString(16));
        if (hasC) v |= 0x100;
        if (hasK) v |= 0x200;
        v |= nfcQc[c] << 10;
        v |= nfkcQc[c] << 12;
        if (lower[c] >= 0 && lower[c] !== c) v |= 0x4000;
        info[c] = v;
    }
    const exclusions = new Set();
    for (const line of src("CompositionExclusions.txt").split("\n")) {
        const m = /^([0-9A-F]{4,6})\b/.exec(line);
        if (m) exclusions.add(parseInt(m[1], 16));
    }
    const pairs = [];
    for (const [cp, seq] of canon) {
        const single = seq.length === 1, nonStarter = ccc[cp] !== 0 || (seq.length > 1 && ccc[seq[0]] !== 0);
        const excl = exclusions.has(cp) || single || nonStarter;
        if (excl !== (fce[cp] === 1)) throw new Error("Full_Composition_Exclusion disagrees at U+" + cp.toString(16));
        if (!excl) {
            if (seq.length !== 2) throw new Error("primary composite with " + seq.length + " chars at U+" + cp.toString(16));
            pairs.push([seq[0] * 0x200000 + seq[1], cp]);
        }
    }
    pairs.sort((a, b) => a[0] - b[0]);
    for (let i = 1; i < pairs.length; i++) if (pairs[i][0] === pairs[i - 1][0]) throw new Error("duplicate composition pair");
    for (const [k, cp] of pairs) {
        const b = k % 0x200000;
        if (((info[b] >> 10) & 3) !== 1) throw new Error("second char U+" + b.toString(16) + " of a composition is not NFC_QC=Maybe");
    }
    const lowers = [];
    for (let c = 0; c < NCP; c++) if (info[c] & 0x4000) lowers.push([c, lower[c]]);
    const pool = [], recs = [];
    const dec = new Uint16Array(NCP);
    const utf16 = (seq) => seq.flatMap((c) => c >= 0x10000 ? [0xd800 + ((c - 0x10000) >> 10), 0xdc00 + ((c - 0x10000) & 0x3ff)] : [c]);
    const seen = new Map();
    const place = (seq) => {
        const u = utf16(seq), key = u.join(",");
        let off = seen.get(key);
        if (off === undefined) { off = pool.length; seen.set(key, off); pool.push(...u); }
        return [off, u.length];
    };
    for (let c = 0; c < NCP; c++) {
        if (!(info[c] & 0x200) || (c >= SBASE && c < SBASE + SCOUNT)) continue;
        const [co, cl] = place(fullC(c)), [ko, kl] = place(fullK(c));
        if (cl > 255 || kl > 255 || co > 65535 || ko > 65535) throw new Error("decomposition record overflow at U+" + c.toString(16));
        recs.push([co, cl, ko, kl]);
        dec[c] = recs.length;
    }
    return { info, dec, recs, pool, pairs, lowers };
}

export function buildGrapheme() {
    const names = ["Other", "CR", "LF", "Control", "Extend", "ZWJ", "Regional_Indicator", "Prepend", "SpacingMark", "L", "V", "T", "LV", "LVT"];
    const v = new Uint8Array(NCP);
    const incb = ["None", "Linker", "Consonant", "Extend"];
    for (const line of src("GraphemeBreakProperty.txt").split("\n")) {
        const m = /^([0-9A-F]+)(?:\.\.([0-9A-F]+))?\s*;\s*(\w+)/.exec(line);
        if (!m) continue;
        const g = names.indexOf(m[3]);
        if (g < 0) throw new Error("unknown Grapheme_Cluster_Break " + m[3]);
        v.fill(g, parseInt(m[1], 16), (m[2] ? parseInt(m[2], 16) : parseInt(m[1], 16)) + 1);
    }
    for (const [x, y] of ranges(src("emoji-data.txt"), "Extended_Pictographic")) for (let c = x; c <= y; c++) v[c] |= 0x10;
    for (const line of src("DerivedCoreProperties.txt").split("\n")) {
        const m = /^([0-9A-F]+)(?:\.\.([0-9A-F]+))?\s*;\s*InCB\s*;\s*(\w+)/.exec(line);
        if (!m) continue;
        const k = incb.indexOf(m[3]);
        if (k < 0) throw new Error("unknown InCB " + m[3]);
        const a = parseInt(m[1], 16), b = m[2] ? parseInt(m[2], 16) : a;
        for (let c = a; c <= b; c++) v[c] |= k << 5;
    }
    const want = [[0x0d, 1], [0x0a, 2], [0x200d, 5], [0x300, 4], [0x1f1e6, 6], [0x600, 7], [0x903, 8], [0x1100, 9], [0x1160, 10], [0x11a8, 11], [0xac00, 12], [0xac01, 13], [0x41, 0], [0x7f, 3]];
    for (const [c, g] of want) if ((v[c] & 15) !== g) throw new Error("self-check: Grapheme_Cluster_Break of U+" + c.toString(16));
    if (!(v[0x1f600] & 0x10) || !(v[0xa9] & 0x10) || (v[0x41] & 0x10)) throw new Error("self-check: Extended_Pictographic");
    if (((v[0x94d] >> 5) & 3) !== 1 || ((v[0x915] >> 5) & 3) !== 2 || ((v[0x300] >> 5) & 3) !== 3) throw new Error("self-check: InCB");
    return v;
}

function twoStage(val, name, type) {
    const blocks = [], seen = new Map(), idx = [];
    for (let b = 0; b < NCP / BLK; b++) {
        const sl = val.subarray(b * BLK, (b + 1) * BLK);
        const key = Array.prototype.join.call(sl, ",");
        let id = seen.get(key);
        if (id === undefined) { id = blocks.length; seen.set(key, id); blocks.push(sl); }
        idx.push(id);
    }
    const out = [`const uint16_t textk_${name}_idx[${idx.length}] = {`];
    for (let i = 0; i < idx.length; i += 16) out.push("    " + idx.slice(i, i + 16).join(", ") + ",");
    out.push("};", "", `const ${type} textk_${name}_blk[${blocks.length * BLK}] = {`);
    for (const b of blocks) for (let i = 0; i < BLK; i += 16) out.push("    " + Array.from(b.subarray(i, i + 16)).join(", ") + ",");
    out.push("};", "");
    return out;
}

function flat(type, name, arr, per) {
    const out = [`const ${type} textk_${name}[${arr.length}] = {`];
    for (let i = 0; i < arr.length; i += per) out.push("    " + arr.slice(i, i + per).join(", ") + ",");
    out.push("};", "");
    return out;
}

export function generate() {
    const { idx, blocks } = build();
    const out = ['#include "textk-int.h"', "", `const uint16_t textk_ucd_idx[${idx.length}] = {`];
    for (let i = 0; i < idx.length; i += 16) out.push("    " + idx.slice(i, i + 16).join(", ") + ",");
    out.push("};", "", `const uint8_t textk_ucd_blk[${blocks.length * BLK}] = {`);
    for (const b of blocks) for (let i = 0; i < BLK; i += 32) out.push("    " + Array.from(b.subarray(i, i + 32)).join(", ") + ",");
    out.push("};", "");
    const n = buildNorm();
    out.push(...twoStage(n.info, "norm", "uint16_t"));
    out.push(...twoStage(n.dec, "dec", "uint16_t"));
    out.push(...flat("uint16_t", "dec_coff", n.recs.map((r) => r[0]), 16), ...flat("uint16_t", "dec_koff", n.recs.map((r) => r[2]), 16));
    out.push(...flat("uint8_t", "dec_clen", n.recs.map((r) => r[1]), 32), ...flat("uint8_t", "dec_klen", n.recs.map((r) => r[3]), 32));
    out.push(...flat("uint16_t", "dec_pool", n.pool, 16));
    out.push(...flat("uint64_t", "comp_key", n.pairs.map((p) => p[0] + "ull"), 8), ...flat("uint32_t", "comp_val", n.pairs.map((p) => p[1]), 12));
    out.push(...flat("uint32_t", "lc_cp", n.lowers.map((p) => p[0]), 12), ...flat("uint32_t", "lc_to", n.lowers.map((p) => p[1]), 12));
    out.push(...twoStage(buildGrapheme(), "gcb", "uint8_t"));
    return out.join("\n");
}

if (/gen-textk-tables\.js$/.test(scriptArgs[0] || "")) writeOut(generate());
