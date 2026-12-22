// covers: dyna:time.parseRFC3339
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError } from "../lib/worstcase.js";
import * as T from "dyna:time";

const t = suite("time-parse-rfc3339-hostile-worst-case");

t.test("malformed text is refused, non-strings return or throw an Error", (a) => {
    for (const s of ["", " ", "x", "2024", "2024-1-1", "2024-01-32", "2024-02-30", "2024-01-01T", "2024-01-01T00:00:00", "2024-01-01T24:00:00Z", "2024-01-01 00:00:00Z ", "2024-01-01T00:00:00+24:00", "2024-01-01T00:00:00Z\0", "１２", "-1-01-01"]) a.throws(() => T.parseRFC3339(s), undefined, JSON.stringify(s));
    for (const v of nonStrings()) returnsOrThrowsError(a, () => T.parseRFC3339(v), typeof v);
});

t.test("random text never escapes as non-Error", (a) => {
    for (const s of inputs("time/soup", sanScale(8000, 1500), (rng) => {
        const A = "0123456789-:TZ+. hmsun%MonJanSunday";
        let s = "";
        for (let n = rng.int(30); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) returnsOrThrowsError(a, () => T.parseRFC3339(s), JSON.stringify(s));
});

await t.run();
