// covers: dyna:uuid.variant
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:uuid";

const t = suite("uuid-worst-variant");
const hex = (u) => Array.from(u, (b) => b.toString(16).padStart(2, "0")).join("");
const dashed = (h) => [h.slice(0, 8), h.slice(8, 12), h.slice(12, 16), h.slice(16, 20), h.slice(20)].join("-");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const randomBytes = (rng, n) => Uint8Array.from({ length: n }, () => rng.int(256));

t.test("the family named by the top bits of byte 8", (a) => {
    const rng = makeRng(87);
    for (let i = 0; i < sanScale(8000, 800); i++) {
        const b = randomBytes(rng, 16), s = dashed(hex(b));
        const top = b[8], kind = top < 0x80 ? "NCS" : top < 0xc0 ? "RFC4122" : top < 0xe0 ? "Microsoft" : "Future";
        if (M.variant(s) !== kind) a.ok(false, s + " " + M.variant(s));
    }
    a.ok(true);
    for (const bad of ["", "x", "0".repeat(31)]) a.throws(() => M.variant(bad), undefined, JSON.stringify(bad));
});

await t.run();
