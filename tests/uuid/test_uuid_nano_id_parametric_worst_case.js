// covers: dyna:uuid.nanoID
import { suite } from "../lib/kit.js";
import * as M from "dyna:uuid";

const t = suite("uuid-worst-nano-id");
const hex = (u) => Array.from(u, (b) => b.toString(16).padStart(2, "0")).join("");
const dashed = (h) => [h.slice(0, 8), h.slice(8, 12), h.slice(12, 16), h.slice(16, 20), h.slice(20)].join("-");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const randomBytes = (rng, n) => Uint8Array.from({ length: n }, () => rng.int(256));

t.test("sizes 1..4096 over the URL-safe alphabet, others refused", (a) => {
    for (const n of [1, 2, 21, 63, 64, 65, 4095, 4096]) {
        const s = M.nanoID(n);
        a.ok(s.length === n && /^[A-Za-z0-9_-]+$/.test(s), "size " + n);
    }
    for (const n of [0, -1, 4097, 1.5, NaN, Infinity, 2 ** 32 + 5]) a.throws(() => M.nanoID(n), RangeError, "size " + n);
});

await t.run();
