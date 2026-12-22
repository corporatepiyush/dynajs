// covers: contract dyna:cron.CronSchedule -- CronSchedule documented errors and limits
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError, nonStrings } from "../lib/worstcase.js";
import { CronSchedule } from "dyna:cron";

const t = suite("cron-schedule-worst-case-CronSchedule");

t.test("SyntaxError for bad expressions, RangeError for unknown zones, TypeError for wrong types", (a) => {
    for (const s of ["", " ", "*", "* * * *", "* * * * * * *", "60 * * * *", "* 24 * * *", "* * 0 * *", "* * 32 * *", "* * * 13 * ", "* * * * 8", "a * * * *", "1- * * * *", "*/0 * * * *", "1,, * * * *",
        "* * * * *\0", "é * * * *", "1".repeat(513)]) a.throws(() => new CronSchedule(s), SyntaxError, JSON.stringify(s).slice(0, 60));
    for (const zone of ["Nope/Zone", "", "UTC\0"]) a.throws(() => new CronSchedule("* * * * *", { timeZone: zone }), RangeError, JSON.stringify(zone));
    for (const v of nonStrings()) a.throws(() => new CronSchedule(v), TypeError, typeof v);
});

t.test("fromMs outside +-8.64e15 or not finite is a RangeError; impossible dates give null", (a) => {
    const s = new CronSchedule("* * * * *", { timeZone: "UTC" });
    for (const v of [8.64e15 + 2, -8.64e15 - 2, NaN, Infinity, -Infinity]) { a.throws(() => s.next(v), RangeError, "next " + v); a.throws(() => s.prev(v), RangeError, "prev " + v); }
    for (const v of [8.64e15, -8.64e15]) returnsOrThrowsError(a, () => [s.next(v), s.prev(v)], "edge " + v);
    const never = new CronSchedule("0 0 30 2 *", { timeZone: "UTC" });
    a.eq(never.next(0), null); a.eq(never.prev(0), null);
    const reboot = new CronSchedule("@reboot");
    a.eq(reboot.reboot, true); a.eq(reboot.next(0), null);
    for (const limit of [0, -1, 1e6 + 1, 1.5]) returnsOrThrowsError(a, () => s.between(0, 60000, limit), "limit " + limit);
    a.throws(() => s.between(0, 6e11), RangeError, "over the default limit");
});

t.test("random expressions construct or throw an Error", (a) => {
    for (const s of inputs("cron_schedule/soup", sanScale(20000, 3000), (rng) => {
        const A = ["*", "1", "9", "0", " ", "-", "/", ",", "?", "L", "W", "#", "@", "daily", "JAN", "MON", "59"], H = [""];
        let s = H[rng.int(H.length)];
        for (let n = 0 + rng.int(16); n > 0; n--) s += A[rng.int(A.length)];
        return s;
    })) {
        returnsOrThrowsError(a, () => new CronSchedule(s, { timeZone: "UTC" }).next(0), JSON.stringify(s));
    }
});

await t.run();
