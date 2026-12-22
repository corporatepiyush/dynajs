// covers: contract dyna:cron.validate -- CronSchedule next/prev/matches/between against fires found by walking the calendar
import "./data_cron.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { CronSchedule, validate, zoneOffset } from "dyna:cron";

const t = suite("cron-vectors-parametric-validate");
const D = load("cron/cron");
const cases = D.cases.filter((_, i) => i % sanScale(1, 5) === 0);
const make = (c, extra) => new CronSchedule(c.expr, { dayMatch: c.dayMatch, ...extra });

t.test("validate returns null for every vector expression", (a) => {
    for (const c of cases) a.eq(validate(c.expr), null, c.expr);
});

await t.run();
