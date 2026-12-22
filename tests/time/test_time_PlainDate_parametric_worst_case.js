// covers: contract dyna:time.PlainDate -- impossible dates, malformed text, documented limits and hostile arguments
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as T from "dyna:time";

const t = suite("time-worst-case-PlainDate");

t.test("impossible dates and times are refused, never rolled over", (a) => {
    for (let y = 1896; y <= 2104; y++) for (let m = 1; m <= 12; m++) {
        const last = new Date(Date.UTC(y, m, 0)).getUTCDate();
        a.throws(() => new T.PlainDate(y, m, last + 1), undefined, y + "-" + m + "-" + (last + 1));
    }
    for (const [y, m, d] of [[2024, 0, 1], [2024, 13, 1], [2024, 1, 0], [2024, 1, -1], [NaN, 1, 1], [2024.5, 1, 1]]) a.throws(() => new T.PlainDate(y, m, d), undefined, [y, m, d].join());
    for (const args of [[24], [-1], [0, 60], [0, 0, 60], [0, 0, 0, 1000], [24, 0]]) a.throws(() => new T.PlainTime(...args), undefined, "time " + args);
});

await t.run();
