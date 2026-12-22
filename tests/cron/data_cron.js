// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0xc201);
const pick = (a) => a[r.int(a.length)];
const MON = ["JAN", "FEB", "MAR", "APR", "MAY", "JUN", "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"];
const DOW = ["SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"];
const FIELDS = [[0, 59], [0, 59], [0, 23], [1, 31], [1, 12], [0, 7]];

/** A field's text and the set of values it selects. */
function field(k) {
    const [lo, hi] = FIELDS[k];
    const name = (v) => (r.int(3) !== 0 ? String(v) : k === 4 ? MON[v - 1] : k === 5 && v < 7 ? DOW[v] : String(v));
    const set = new Set();
    const span = (a, b, step) => { for (let v = a; v <= b; v += step) set.add(k === 5 ? v % 7 : v); };
    const term = () => {
        const a = lo + r.int(hi - lo + 1), b = a + r.int(hi - a + 1), step = 1 + r.int(k === 5 ? 4 : 15);
        switch (r.int(5)) {
            case 0: span(a, a, 1); return name(a);
            case 1: span(a, b, 1); return name(a) + "-" + name(b);
            case 2: span(a, b, step); return `${name(a)}-${name(b)}/${step}`;
            case 3: span(lo, k === 5 ? 6 : hi, step); return "*/" + step;
            default: span(a, a, 1); return name(a);
        }
    };
    let text;
    if (r.int(3) === 0) { span(lo, hi, 1); text = "*"; }
    else text = Array.from({ length: r.int(3) === 0 ? 2 + r.int(3) : 1 }, term).join(",");
    return { text, set: [...set].sort((a, b) => a - b), star: text.startsWith("*") };
}

function fires(f, from, dir, count, dayMatch) {
    const [sec, min, hour, dom, mon, dow] = f;
    const out = [];
    let day = Math.floor(from / 86400000) * 86400000;
    for (let guard = 0; guard < 4000 && out.length < count; guard++, day += dir * 86400000) {
        const d = new Date(day);
        if (!mon.set.includes(d.getUTCMonth() + 1)) continue;
        const okDom = dom.set.includes(d.getUTCDate()), okDow = dow.set.includes(d.getUTCDay());
        const either = dayMatch !== "and" && !dom.star && !dow.star;
        if (either ? !(okDom || okDow) : !(okDom && okDow)) continue;
        const hs = dir > 0 ? hour.set : [...hour.set].reverse();
        for (const h of hs) {
            const hourStart = day + h * 3600000;
            if (dir > 0 ? hourStart + 3599999 <= from : hourStart >= from) continue;
            for (const m of dir > 0 ? min.set : [...min.set].reverse()) {
                for (const s of dir > 0 ? sec.set : [...sec.set].reverse()) {
                    const t = hourStart + m * 60000 + s * 1000;
                    if (dir > 0 ? t > from : t < from) out.push(t);
                    if (out.length >= count) return out;
                }
            }
        }
    }
    return out;
}

const cases = [];
while (cases.length < 2500) {
    const six = r.int(3) === 0;
    const f = [0, 1, 2, 3, 4, 5].map(field);
    if (!six) f[0] = { text: null, set: [0], star: false };
    const expr = f.map((x) => x.text).filter((x) => x !== null).join(" ");
    const dayMatch = r.int(5) === 0 ? "and" : "or";
    const from = Date.UTC(1971 + r.int(120), r.int(12), 1 + r.int(31), r.int(24), r.int(60), r.int(60), r.int(2) ? 0 : r.int(1000));
    const next = fires(f, from, 1, 8, dayMatch), prev = fires(f, from, -1, 5, dayMatch);
    if (next.length < 8 || prev.length < 5) continue;
    cases.push({ expr, six, dayMatch, from, next, prev });
}
put("cron/cron", ({ cases }));
