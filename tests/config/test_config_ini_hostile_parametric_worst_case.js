// covers: contract dyna:config.INI.parse -- hostile and malformed text
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import { INI } from "dyna:config";

const t = suite("config-ini-hostile-worst-case");

t.test("non-string text is a TypeError", (a) => {
    for (const bad of nonStrings()) a.throws(() => INI.parse(bad), TypeError, typeof bad);
});

t.test("random soup and truncations terminate with a value or an Error", (a) => {
    for (const s of inputs("config/soup", sanScale(15000, 2500), (rng) => {
        const A = ["a", "b", "1", " ", "\n", "=", "[", "]", "{", "}", ",", ".", "\"", "'", "#", ";", "\\", "-", ":", "T", "Z", "\t", "\0", "é"];
        let s = "";
        for (let n = rng.int(30); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) returnsOrThrowsError(a, () => INI.parse(s), JSON.stringify(s));
});

await t.run();
