// tools/js/gen-unicode-width.js -- regenerate src/core/unicode-width/uw-tables.c: a two-stage table (blocks of UW_BLK code points)
// of one 16-bit property word per code point of Unicode 18.0.0: Grapheme_Cluster_Break (bits 0-3, uw-int.h UW_G_*), Indic_Conjunct_Break
// (4-5), Extended_Pictographic (6), display width (7-8: 0, 1, 2, 3 = East Asian Ambiguous), Emoji (9), Emoji_Presentation (10),
// Emoji_Modifier_Base (11), Emoji_Modifier (12).
//
//     ./dynajs tools/js/gen-unicode-width.js > src/core/unicode-width/uw-tables.c
//
// Sources (data, never committed): UCD_DIR (default tests/corpus/ucd/18.0.0, fetched by ./dynajs tools/test-data.js fetch) holding
// UnicodeData.txt, EastAsianWidth.txt, GraphemeBreakProperty.txt, DerivedCoreProperties.txt and emoji-data.txt of
// https://www.unicode.org/Public/18.0.0/ucd/, sha256-pinned below. Without them check-generated reports SKIPPED.
// Width policy (the one definition; the d.ts states it for users): 0 for General_Category Mn, Me, Cf (except U+00AD), Cc, Zl, Zp
// and Grapheme_Cluster_Break Control, V, T; else 2 for East_Asian_Width W and F, 3 (ambiguous) for A, 1 otherwise; surrogates are 1.
import * as sysmod from "dyna:sys";
import * as file from "dyna:file";
import { sha256Hex } from "dyna:hash";
import { writeOut } from "../../tests/lib/sysio.js";

export const VERSION = "18.0.0";
export const PIN = {
    "UnicodeData.txt": "0736451de439ae7baf1425136617da495e09ee5afbe6e394374db7009ea08950",
    "EastAsianWidth.txt": "a0cf29eacd00cfcaec4381c6b7c281685f18dbb4e7ff82b4076ccb342ca839aa",
    "GraphemeBreakProperty.txt": "0839dcb79e4ac639ecd538b1abf7c9d22e3f9dd265b7e182d33627aa4d75b45a",
    "DerivedCoreProperties.txt": "09c928886a178fcafd93c29e4bd59073a058e5a100b716d425cb563ab50f68c9",
    "emoji-data.txt": "80d00f8e616a0ef27fd6b8de3b758c06383b5d917e2977709578e68baf733bf1",
};
const GCB = ["Other", "CR", "LF", "Control", "Extend", "ZWJ", "Regional_Indicator", "Prepend", "SpacingMark", "L", "V", "T", "LV", "LVT"];
const INCB = ["None", "Linker", "Consonant", "Extend"];
const NCP = 0x110000;
const BLK = 128;

function src(name) {
    const dir = sysmod.getEnv("UCD_DIR") || "tests/corpus/ucd/18.0.0";
    let bytes;
    try { bytes = file.readFile(dir + "/" + name, { bytes: true }); } catch (e) { throw new Error("unicode-width ucd sources missing: " + dir + "/" + name + " (set UCD_DIR)"); }
    const h = sha256Hex(bytes);
    if (h !== PIN[name]) throw new Error("unicode-width ucd source " + name + " has sha256 " + h + ", pinned " + PIN[name]);
    return new TextDecoder().decode(bytes);
}

function eachRange(text, fn) {
    for (const line of text.split("\n")) {
        const m = /^([0-9A-F]{4,6})(?:\.\.([0-9A-F]{4,6}))?\s*;\s*([^#]*?)\s*(?:#.*)?$/.exec(line);
        if (!m) continue;
        const a = parseInt(m[1], 16), b = m[2] ? parseInt(m[2], 16) : a;
        fn(a, b, m[3]);
    }
}

export function load() {
    const gc = new Array(NCP).fill("Cn");
    let first = -1, firstGc = "";
    for (const line of src("UnicodeData.txt").split("\n")) {
        if (!line) continue;
        const f = line.split(";");
        const cp = parseInt(f[0], 16);
        if (/, First>$/.test(f[1])) { first = cp; firstGc = f[2]; continue; }
        if (/, Last>$/.test(f[1])) { for (let c = first; c <= cp; c++) gc[c] = firstGc; first = -1; continue; }
        gc[cp] = f[2];
    }
    const gcb = new Uint8Array(NCP);
    eachRange(src("GraphemeBreakProperty.txt"), (a, b, v) => {
        const i = GCB.indexOf(v);
        if (i < 0) throw new Error("unknown Grapheme_Cluster_Break " + v);
        for (let c = a; c <= b; c++) gcb[c] = i;
    });
    const incb = new Uint8Array(NCP);
    eachRange(src("DerivedCoreProperties.txt"), (a, b, v) => {
        if (!v.startsWith("InCB;")) return;
        const i = INCB.indexOf(v.slice(5).trim());
        if (i < 0) throw new Error("unknown InCB " + v);
        for (let c = a; c <= b; c++) incb[c] = i;
    });
    const eaw = new Array(NCP).fill("N");
    for (const [a, b] of [[0x3400, 0x4DBF], [0x4E00, 0x9FFF], [0xF900, 0xFAFF], [0x20000, 0x2FFFD], [0x30000, 0x3FFFD]])
        for (let c = a; c <= b; c++) eaw[c] = "W";
    eachRange(src("EastAsianWidth.txt"), (a, b, v) => {
        if (!["A", "F", "H", "N", "Na", "W"].includes(v)) throw new Error("unknown East_Asian_Width " + v);
        for (let c = a; c <= b; c++) eaw[c] = v;
    });
    const emo = new Uint8Array(NCP);
    const EM = { Emoji: 1, Emoji_Presentation: 2, Emoji_Modifier_Base: 4, Emoji_Modifier: 8, Extended_Pictographic: 16 };
    eachRange(src("emoji-data.txt"), (a, b, v) => {
        const bit = EM[v];
        if (!bit) return;
        for (let c = a; c <= b; c++) emo[c] |= bit;
    });
    return { gc, gcb, incb, eaw, emo };
}

export function props(d, c) {
    let w;
    const g = d.gc[c];
    if (c >= 0xD800 && c <= 0xDFFF) w = 1;
    else if (c === 0xAD) w = 1;
    else if (g === "Mn" || g === "Me" || g === "Cf" || g === "Cc" || g === "Zl" || g === "Zp" || d.gcb[c] === 3 || d.gcb[c] === 10 || d.gcb[c] === 11) w = 0;
    else if (d.eaw[c] === "W" || d.eaw[c] === "F") w = 2;
    else if (d.eaw[c] === "A") w = 3;
    else w = 1;
    const e = d.emo[c];
    return d.gcb[c] | d.incb[c] << 4 | (e & 16 ? 1 << 6 : 0) | w << 7 | (e & 1 ? 1 << 9 : 0) | (e & 2 ? 1 << 10 : 0) | (e & 4 ? 1 << 11 : 0) | (e & 8 ? 1 << 12 : 0);
}

export function build() {
    const d = load();
    const val = new Uint16Array(NCP);
    for (let c = 0; c < NCP; c++) val[c] = props(d, c);
    const blocks = [], seen = new Map(), idx = [];
    for (let b = 0; b < NCP / BLK; b++) {
        const sl = val.subarray(b * BLK, (b + 1) * BLK);
        const key = Array.prototype.join.call(sl, ",");
        let id = seen.get(key);
        if (id === undefined) { id = blocks.length; seen.set(key, id); blocks.push(sl); }
        idx.push(id);
    }
    return { idx, blocks, val };
}

export function generate() {
    const { idx, blocks } = build();
    if (blocks.length > 255) throw new Error("unicode-width: " + blocks.length + " blocks do not fit uw_idx as uint8_t");
    const out = ['#include "uw-int.h"', "", `const uint8_t uw_idx[${idx.length}] = {`];
    for (let i = 0; i < idx.length; i += 32) out.push("    " + idx.slice(i, i + 32).join(", ") + ",");
    out.push("};", "", `const uint16_t uw_blk[${blocks.length * BLK}] = {`);
    for (const b of blocks) for (let i = 0; i < BLK; i += 16) out.push("    " + Array.from(b.subarray(i, i + 16)).join(", ") + ",");
    out.push("};", "");
    return out.join("\n");
}

if (/gen-unicode-width\.js$/.test(scriptArgs[0] || "")) {
    if (scriptArgs[1] === "stats") {
        for (const B of [32, 64, 128, 256]) {
            const d = load(), val = new Uint16Array(NCP);
            for (let c = 0; c < NCP; c++) val[c] = props(d, c);
            const seen = new Set();
            for (let b = 0; b < NCP / B; b++) seen.add(Array.prototype.join.call(val.subarray(b * B, (b + 1) * B), ","));
            print("BLK " + B + ": blocks " + seen.size + " bytes " + (seen.size * B * 2 + (NCP / B) * (seen.size > 256 ? 2 : 1)));
        }
    } else writeOut(generate());
}
