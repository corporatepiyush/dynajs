// covers: contract dyna:time.RRule -- impossible dates, malformed text, documented limits and hostile arguments
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, returnsOrThrowsError, throwingCoercer } from "../lib/worstcase.js";
import * as T from "dyna:time";

const t = suite("time-worst-case-RRule");

t.test("RRule refuses contradictory, unsupported and unbounded rules", (a) => {
    a.throws(() => new T.RRule({ freq: "DAILY", count: 1, until: 0 }), TypeError);
    a.throws(() => T.RRule.fromString("FREQ=DAILY;COUNT=1;UNTIL=20240101T000000Z"), SyntaxError);
    for (const part of ["BYHOUR=1", "BYMINUTE=1", "BYSECOND=1", "BYEASTER=0"]) a.throws(() => T.RRule.fromString("FREQ=DAILY;" + part), undefined, part);
    a.throws(() => new T.RRule({ freq: "DAILY", dtstart: 0 }).all(), undefined, "infinite without limit");
    for (const o of [{ freq: "FORTNIGHTLY" }, { freq: "DAILY", interval: 0 }, { freq: "DAILY", bymonth: [13] }]) a.throws(() => new T.RRule(o), undefined, JSON.stringify(o));
});

await t.run();
