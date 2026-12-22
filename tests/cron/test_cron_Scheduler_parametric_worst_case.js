// covers: contract dyna:cron.Scheduler -- malformed expressions, range limits, hostile options, impossible and DST schedules
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError } from "../lib/worstcase.js";
import { CronSchedule, Scheduler, validate, zoneOffset } from "dyna:cron";

const t = suite("cron-worst-case-Scheduler");

t.test("Scheduler: names, policies and clock limits", async (a) => {
    const s = new Scheduler();
    const fn = () => {};
    for (const name of ["", "x".repeat(257), 1, null]) a.throws(() => s.add(name, "* * * * *", fn), TypeError, "name " + String(name).slice(0, 8));
    s.add("x".repeat(256), "* * * * *", fn);
    a.throws(() => s.add("x".repeat(256), "* * * * *", fn), TypeError, "duplicate");
    for (const o of [{ misfireGraceMs: -1 }, { misfireGraceMs: 86400001 }, { maxCatchUp: 0 }, { maxCatchUp: 10001 }, { maxQueue: -1 }, { maxQueue: 10001 },
        { maxParallel: 0 }, { maxParallel: 1001 }, { jitterMs: -1 }, { jitterMs: 86400001 }, { overlap: "drop" }, { catchUp: "some" }]) {
        a.throws(() => s.add("p", "* * * * *", fn, o), undefined, JSON.stringify(o));
        a.throws(() => new Scheduler(o), undefined, "ctor " + JSON.stringify(o));
    }
    a.throws(() => s.add("p", "bad", fn), SyntaxError);
    a.throws(() => s.add("p", "* * * * *", 1), TypeError);
    a.eq(s.size, 1, "refused adds left nothing behind");
    a.eq(s.remove("nope"), false);
    await a.rejects(s.runNow("nope"));
    await s.stop();
});

await t.run();
