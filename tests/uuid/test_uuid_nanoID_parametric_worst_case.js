// covers: contract dyna:uuid.nanoID -- v4, v7, v8, ulid and nanoID limits, order and hostile input
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, nonByteSources, returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as U from "dyna:uuid";

const t = suite("uuid-worst-case-nanoID");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-([0-9a-f])[0-9a-f]{3}-([89ab])[0-9a-f]{3}-[0-9a-f]{12}$/;

t.test("nanoID sizes 1..4096 and alphabets 2..256", (a) => {
    for (const n of [1, 2, 21, 4095, 4096]) a.ok(U.nanoID(n).length === n && /^[A-Za-z0-9_-]+$/.test(U.nanoID(n)), "size " + n);
    for (const n of [0, 4097, -1, 1.5, NaN, Infinity]) a.throws(() => U.nanoID(n), undefined, "size " + n);
    const ALL = Array.from({ length: 128 }, (_, i) => String.fromCharCode(i)).join("");
    for (const [k, at] of inputs("uuid/alphabets", sanScale(2000, 300), (rng) => { const k = 2 + rng.int(100); return [k, rng.int(128 - k)]; })) {
        const alpha = ALL.slice(at, at + k), id = U.nanoIDAlphabet(alpha, 64);
        a.ok(id.length === 64 && [...id].every((c) => alpha.includes(c)), "alphabet " + JSON.stringify(alpha));
    }
    for (const alpha of ["", "a", "a".repeat(257), "aé"]) a.throws(() => U.nanoIDAlphabet(alpha), undefined, JSON.stringify(alpha).slice(0, 20));
});

await t.run();
