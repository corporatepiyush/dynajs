// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0xc404);
const pick = (a) => a[r.int(a.length)];
function field(lo, hi) {
    const k = r.int(7), v = () => lo + r.int(hi - lo + 1);
    if (k === 0 || k === 1) return { s: "*", all: true };
    if (k === 2) { const a = v(); return { s: String(a), set: [a] }; }
    if (k === 3) { let a = v(), b = v(); if (a > b) [a, b] = [b, a]; return { s: a + "-" + b, set: range(a, b, 1) }; }
    if (k === 4) { const step = 1 + r.int(Math.max(1, (hi - lo) >> 1)); return { s: "*/" + step, set: range(lo, hi, step), star: true }; }
    if (k === 5) { let a = v(), b = v(); if (a > b) [a, b] = [b, a]; const step = 1 + r.int(5); return { s: `${a}-${b}/${step}`, set: range(a, b, step) }; }
    const list = [...new Set(Array.from({ length: 2 + r.int(4) }, v))];
    return { s: list.join(","), set: list };
}
function range(a, b, step) { const out = []; for (let v = a; v <= b; v += step) out.push(v); return out; }
const has = (f, v) => f.all || f.set.includes(v);
const cases = [];
while (cases.length < 500) {
    const min = field(0, 59), hour = field(0, 23), dom = field(1, 31), month = field(1, 12), dow = field(0, 6);
    // Vixie cron: when both day fields are restricted either may match; a field starting with * counts as unrestricted
    const domStar = dom.all || dom.star, dowStar = dow.all || dow.star;
    const dayOk = (d) => { const a = has(dom, d.getUTCDate()), b = has(dow, d.getUTCDay()); return domStar || dowStar ? a && b : a || b; };
    const times = [];
    for (const h of range(0, 23, 1).filter((v) => has(hour, v))) for (const m of range(0, 59, 1).filter((v) => has(min, v))) times.push((h * 60 + m) * 60000);
    const from = Date.UTC(1971 + r.int(120), r.int(12), 1 + r.int(28), r.int(24), r.int(60), r.int(60), r.int(1000));
    const walk = (dir) => {
        const out = [];
        for (let day = Math.floor(from / 86400000), n = 0; n < 1500 && out.length < 6; day += dir, n++) {
            const d = new Date(day * 86400000);
            if (!has(month, d.getUTCMonth() + 1) || !dayOk(d)) continue;
            for (const t of dir > 0 ? times : [...times].reverse()) {
                const at = day * 86400000 + t;
                if (dir > 0 ? at > from : at < from) out.push(at);
                if (out.length === 6) break;
            }
        }
        return out;
    };
    const next = walk(1), prev = walk(-1);
    if (next.length < 6 || prev.length < 6) continue;
    cases.push({ expr: [min, hour, dom, month, dow].map((f) => f.s).join(" "), from, next, prev });
}
put("cron/schedule", ({ cases }));
