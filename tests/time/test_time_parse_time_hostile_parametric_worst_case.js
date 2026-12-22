// covers: dyna:time.parseTime
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import * as T from "dyna:time";

const t = suite("time-parse-time-hostile-worst-case");

t.test("malformed text is refused, non-strings return or throw an Error", (a) => {
    for (const s of ["", "1:00", "24:00", "00:60", "00:00:60", "00:00:00.1", "00:00x"]) a.throws(() => T.parseTime(s), undefined, JSON.stringify(s));
    for (const v of nonStrings()) returnsOrThrowsError(a, () => T.parseTime(v), typeof v);
});

t.test("random text never escapes as non-Error", (a) => {
    for (const s of inputs("time/soup", sanScale(8000, 1500), (rng) => {
        const A = "0123456789-:TZ+. hmsun%MonJanSunday";
        let s = "";
        for (let n = rng.int(30); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) returnsOrThrowsError(a, () => T.parseTime(s), JSON.stringify(s));
});

await t.run();
