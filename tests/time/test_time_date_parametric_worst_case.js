// covers: contract dyna:time.date -- impossible dates, malformed text, documented limits and hostile arguments
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as T from "dyna:time";

const t = suite("time-worst-case-date");

t.test("documented limits: date fields, offsets, duration components", (a) => {
    for (const args of [[2000, 1, 1e9 + 1], [2000, 1, -1e9 - 1], [2000, 1, 1, 1e6 + 1], [2000, 1, 1, 0, -1e6 - 1]]) a.throws(() => T.date(...args), RangeError, "date " + args);
    for (const args of [[2000, 1, 1e9], [2000, 1, 1, 1e6, 1e6, 1e6], [2000, 25, 1]]) a.ok(Number.isFinite(T.date(...args)), "date " + args);
    for (const o of [1440, -1440, 0.5, NaN]) a.throws(() => T.formatRFC3339(0, { offsetMinutes: o }), undefined, "offset " + o);
    for (const k of ["years", "months", "weeks", "days", "hours", "minutes", "seconds", "milliseconds"]) {
        a.throws(() => new T.Duration({ [k]: 1e12 + 1 }), RangeError, k);
        returnsOrThrowsError(a, () => new T.Duration({ [k]: -1e12 }), k + " at the limit");
    }
    a.throws(() => new T.Duration({ months: 1, days: -1 }).toString(), undefined, "mixed sign");
    a.throws(() => new T.PlainTime().add(new T.Duration({ months: 1 })), RangeError);
    a.throws(() => T.formatRFC3339("0"), undefined, "typed slot");
});

await t.run();
