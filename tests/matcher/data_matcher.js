// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0x3a7c);
const POOLS = [["a", "b"], ["a", "b", "c", "d", " "], ["é", "a", "中", "😀", "b"], ["x", "\0", "y", "\n"], [..."abcdefghijklmnop"]];
const str = (pool, n) => Array.from({ length: n }, () => pool[r.int(pool.length)]).join("");

function lev(a, b, transpose) {
    const x = [...a], y = [...b];
    const d = Array.from({ length: x.length + 1 }, (_, i) => [i, ...Array(y.length).fill(0)]);
    for (let j = 0; j <= y.length; j++) d[0][j] = j;
    for (let i = 1; i <= x.length; i++) for (let j = 1; j <= y.length; j++) {
        d[i][j] = Math.min(d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + (x[i - 1] === y[j - 1] ? 0 : 1));
        if (transpose && i > 1 && j > 1 && x[i - 1] === y[j - 2] && x[i - 2] === y[j - 1]) d[i][j] = Math.min(d[i][j], d[i - 2][j - 2] + 1);
    }
    return d[x.length][y.length];
}
function jaroWinkler(a, b) {
    const x = [...a], y = [...b];
    if (!x.length && !y.length) return 1;
    const w = Math.max(0, Math.floor(Math.max(x.length, y.length) / 2) - 1);
    const used = Array(y.length).fill(false), xm = [];
    for (let i = 0; i < x.length; i++) for (let j = Math.max(0, i - w); j <= Math.min(y.length - 1, i + w); j++) {
        if (!used[j] && y[j] === x[i]) { used[j] = true; xm.push(x[i]); break; }
    }
    const m = xm.length;
    if (!m) return 0;
    const ym = y.filter((_, j) => used[j]);
    const tr = xm.filter((c, i) => c !== ym[i]).length / 2;
    const jaro = (m / x.length + m / y.length + (m - Math.floor(tr)) / m) / 3;
    let p = 0;
    while (p < 4 && p < x.length && p < y.length && x[p] === y[p]) p++;
    // Winkler's 0.7 boost threshold: dynajs.d.ts states none, so this choice was fitted to the engine
    return jaro > 0.7 ? jaro + p * 0.1 * (1 - jaro) : jaro;
}
const single = [], multi = [], dist = [];
for (let i = 0; i < 2500; i++) {
    const pool = POOLS[i % POOLS.length];
    const pat = str(pool, 1 + r.int(i % 29 === 0 ? 80 : 6));
    let text = str(pool, r.int(i % 31 === 0 ? 2000 : 60));
    for (let k = r.int(4); k > 0; k--) { const at = r.int(text.length + 1); text = text.slice(0, at) + pat + text.slice(at); }
    const all = [];
    for (let at = text.indexOf(pat); at >= 0; at = text.indexOf(pat, at + 1)) all.push(at);
    const from = r.int(text.length + 3) - 1;
    single.push([pat, text, all, from, text.indexOf(pat, from), text.split(pat).join("<$&>")]);
}
for (let i = 0; i < 2000; i++) {
    const pool = POOLS[i % POOLS.length];
    const pats = Array.from({ length: 1 + r.int(i % 23 === 0 ? 60 : 8) }, () => str(pool, 1 + r.int(5)));
    const text = str(pool, r.int(80));
    const hits = [];
    const firstIndex = new Map();
    pats.forEach((p, k) => { if (!firstIndex.has(p)) firstIndex.set(p, k); });
    for (const [p, k] of firstIndex) for (let at = text.indexOf(p); at >= 0; at = text.indexOf(p, at + 1)) hits.push({ index: k, at, end: at + p.length });
    hits.sort((a, b) => a.end - b.end || a.at - b.at);
    multi.push([pats, text, hits.map((h) => [h.index, h.at])]);
}
for (let i = 0; i < 3000; i++) {
    const pool = POOLS[i % POOLS.length];
    const a = str(pool, r.int(i % 19 === 0 ? 200 : 16));
    let b = [...a];
    if (i % 3 === 0) b = [...str(pool, r.int(16))];
    else for (let k = r.int(6); k > 0; k--) {
        const at = r.int(b.length + 1), op = r.int(4);
        if (op === 0) b.splice(at, 1); else if (op === 1) b.splice(at, 0, pool[r.int(pool.length)]);
        else if (op === 2) b[at] = pool[r.int(pool.length)]; else if (at + 1 < b.length) [b[at], b[at + 1]] = [b[at + 1], b[at]];
    }
    b = b.join("");
    dist.push([a, b, lev(a, b, false), lev(a, b, true), jaroWinkler(a, b)]);
}
put("matcher/matcher", ({ single, multi, dist }));
