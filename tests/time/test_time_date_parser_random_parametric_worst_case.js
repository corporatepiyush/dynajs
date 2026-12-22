// covers: contract dyna:time.DateParser -- random text never escapes as non-Error
import { suite } from "../lib/kit.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError } from "../lib/worstcase.js";
import * as T from "dyna:time";

const t = suite("time-date-parser-random-worst-case");

t.test("random text returns or throws an Error", (a) => {
    for (const s of inputs("time/soup", sanScale(8000, 1500), (rng) => {
        const A = "0123456789-:TZ+. hmsun%MonJanSunday";
        let s = "";
        for (let n = rng.int(30); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) returnsOrThrowsError(a, () => new T.DateParser("en", { now: 0 }).parse(s), JSON.stringify(s));
});

await t.run();
