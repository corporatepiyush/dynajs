// covers: dyna:uuid.nanoIDAlphabet
import { suite } from "../lib/kit.js";
import * as M from "dyna:uuid";

const t = suite("uuid-worst-nano-id-alphabet");
const hex = (u) => Array.from(u, (b) => b.toString(16).padStart(2, "0")).join("");
const dashed = (h) => [h.slice(0, 8), h.slice(8, 12), h.slice(12, 16), h.slice(16, 20), h.slice(20)].join("-");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const randomBytes = (rng, n) => Uint8Array.from({ length: n }, () => rng.int(256));

t.test("only alphabet symbols, every one of them used, sizes 1..4096", (a) => {
    for (const n of [1, 2, 21, 63, 64, 65, 4095, 4096]) {
        const c = M.nanoIDAlphabet("xy", n);
        a.ok(c.length === n && /^[xy]+$/.test(c), "size " + n);
    }
    const all = M.nanoIDAlphabet("abc", 4096);
    for (const ch of "abc") a.ok(all.split(ch).length > 1000, "symbol " + ch + " appears");
    for (const n of [0, -1, 4097, 1.5, NaN, Infinity, 2 ** 32 + 5]) a.throws(() => M.nanoIDAlphabet("ab", n), RangeError, "size " + n);
});
t.test("an alphabet of fewer than 2, more than 256 or non-ASCII symbols is refused", (a) => {
    for (const bad of ["", "a", "é!", "a😀", "x".repeat(257)]) a.throws(() => M.nanoIDAlphabet(bad, 8), undefined, JSON.stringify(bad.slice(0, 8)) + " " + bad.length);
    for (const v of [undefined, null, 5, {}]) a.throws(() => M.nanoIDAlphabet(v, 8), TypeError, typeof v);
});

await t.run();
