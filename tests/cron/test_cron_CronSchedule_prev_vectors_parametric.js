// covers: contract dyna:cron.CronSchedule.prev -- fires found by walking the calendar
import "./data_cron.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { CronSchedule } from "dyna:cron";

const t = suite("cron-prev-parametric");
const D = load("cron/cron");
const cases = D.cases.filter((_, i) => i % sanScale(1, 5) === 0);
const make = (c, extra) => new CronSchedule(c.expr, { dayMatch: c.dayMatch, ...extra });

t.test("prev: five successive fires backwards", (a) => {
    for (const c of cases) {
        const s = make(c);
        let at = c.from;
        for (const want of c.prev) {
            const got = s.prev(at);
            if (!a.eq(got, want, `"${c.expr}" prev(${at})`)) break;
            at = got;
        }
    }
});

await t.run();
