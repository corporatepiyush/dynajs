// covers: dyna:uuid.compare
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:uuid";

const t = suite("uuid-worst-compare");
const hex = (u) => Array.from(u, (b) => b.toString(16).padStart(2, "0")).join("");
const dashed = (h) => [h.slice(0, 8), h.slice(8, 12), h.slice(12, 16), h.slice(16, 20), h.slice(20)].join("-");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const randomBytes = (rng, n) => Uint8Array.from({ length: n }, () => rng.int(256));

t.test("the order of the sixteen bytes, whatever the letter case", (a) => {
    const rng = makeRng(84);
    for (let i = 0; i < sanScale(5000, 500); i++) {
        const x = randomBytes(rng, 16), y = x.slice();
        if (rng.int(4)) y[rng.int(16)] = rng.int(256);
        const want = Math.sign(hex(x).localeCompare(hex(y))), sx = dashed(hex(x)).toUpperCase(), sy = dashed(hex(y));
        if (M.compare(sx, sy) !== want || M.compare(sy, sx) !== (want ? -want : 0)) a.ok(false, sx + " " + sy);
    }
    a.ok(true);
    for (const bad of ["", "zz", 1, null]) a.throws(() => M.compare(M.NIL, bad), undefined, String(bad));
});

await t.run();
