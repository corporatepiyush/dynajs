// Builds this folder's reference data in memory; importing the module is what builds it.
import { put } from "../lib/memory.js";
import { rng } from "../lib/gen_corpus.mjs";

const r = rng(0xda7e);
const pick = (a) => a[r.int(a.length)];
// days up to 28 so that month and year arithmetic has no end-of-month clamping, which the docs leave open
const fields = () => [pick([1970, 1999, 2000, 2023, 2024, 2025, 2038, 2100, 1900, 1600, 1000 + r.int(2000)]), r.int(12), 1 + r.int(28), r.int(24), r.int(60), r.int(60), r.int(1000)];
const edge = () => pick([fields(), [2024, 1, 29, 12, 0, 0, 0], [2024, 11, 31, 23, 59, 59, 999], [2021, 0, 3, 0, 0, 0, 0], [2020, 11, 28, 12, 0, 0, 0], [2015, 11, 31, 12, 0, 0, 0], [2023, 0, 1, 0, 0, 0, 0]]);
const out = { dates: Array.from({ length: 1500 }, edge), pairs: Array.from({ length: 1500 }, () => [fields(), r.int(2001) - 1000]), deltas: [] };
for (let i = 0; i < 800; i++) {
    const delta = {};
    for (const k of ["years", "months", "weeks", "days", "hours", "minutes", "seconds", "milliseconds"]) if (r.int(3) === 0) delta[k] = r.int(41) - 20;
    out.deltas.push([fields(), delta]);
}
put("esworst/ext_date", (out));
