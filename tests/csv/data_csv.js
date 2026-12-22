// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0xc5f);
const pick = (a) => a[r.int(a.length)];
const DELIMS = [",", ";", "\t", "|", ":", " ", "^", "~", "#"];
const QUOTES = ['"', "'", "`", "%"];
const ATOMS = ["a", "b", "Z", "0", "7", "-", "+", ".", "é", "中", "😀", " ", "  ", ",", ";", "\t", "|", '"', '""', "'", "\n", "\r\n", "\r", "\\", "=", "@", "\0", "\uFEFF", ":", "^", "~", "#", "`", "%"];
const cell = () => {
    if (r.int(6) === 0) return "";
    if (r.int(40) === 0) return pick(ATOMS).repeat(60 + r.int(400));
    return Array.from({ length: 1 + r.int(6) }, () => pick(ATOMS)).join("");
};

/** Quotes exactly when the field needs it, or always with probability 1/8; a lone empty field on a line is quoted so it is not a blank line. */
function field(v, d, q, lone, force) {
    const need = v.includes(d) || v.includes(q) || /[\r\n]/.test(v) || v.startsWith("\uFEFF") || (lone && v === "") || force;
    return need ? q + v.split(q).join(q + q) + q : v;
}

const tables = [];
for (let i = 0; i < 900; i++) {
    const d = i % 3 === 0 ? pick(DELIMS) : ",";
    let q = i % 5 === 0 ? pick(QUOTES) : '"';
    if (q === d) q = '"';
    const width = i % 197 === 0 ? 100 + r.int(100) : 1 + r.int(8);
    const height = i % 181 === 0 ? 200 + r.int(100) : 1 + r.int(7);
    const rows = Array.from({ length: height }, () => Array.from({ length: width }, cell));
    const eol = r.int(3) === 0 ? "\r\n" : "\n";
    const text = rows.map((row) => row.map((v) => field(v, d, q, width === 1, r.int(8) === 0)).join(d)).join(eol) + (r.int(4) === 0 ? "" : eol);
    tables.push({ d, q, rows, text: (r.int(10) === 0 ? "\uFEFF" : "") + text });
}
put("csv/csv", ({ tables }));
