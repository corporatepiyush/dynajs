// covers: dyna:uuid.bytes
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:uuid";

const t = suite("uuid-worst-bytes");
const hex = (u) => Array.from(u, (b) => b.toString(16).padStart(2, "0")).join("");
const dashed = (h) => [h.slice(0, 8), h.slice(8, 12), h.slice(12, 16), h.slice(16, 20), h.slice(20)].join("-");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const randomBytes = (rng, n) => Uint8Array.from({ length: n }, () => rng.int(256));

t.test("the sixteen bytes of the text, either case", (a) => {
    const rng = makeRng(88);
    for (let i = 0; i < sanScale(8000, 800); i++) {
        const b = randomBytes(rng, 16), s = dashed(hex(b));
        if (hex(M.bytes(s)) !== hex(b) || hex(M.bytes(s.toUpperCase())) !== hex(b)) a.ok(false, s);
    }
    a.ok(true);
    for (const bad of ["", "x", "0".repeat(31)]) a.throws(() => M.bytes(bad), undefined, JSON.stringify(bad));
});

await t.run();
