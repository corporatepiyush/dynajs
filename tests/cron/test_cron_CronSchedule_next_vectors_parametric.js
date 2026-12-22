// covers: contract dyna:cron.CronSchedule.next -- fires found by walking the calendar
import "./data_cron.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { CronSchedule } from "dyna:cron";

const t = suite("cron-next-parametric");
const D = load("cron/cron");
const cases = D.cases.filter((_, i) => i % sanScale(1, 5) === 0);
const make = (c, extra) => new CronSchedule(c.expr, { dayMatch: c.dayMatch, ...extra });

t.test("next: eight successive fires", (a) => {
    for (const c of cases) {
        const s = make(c);
        a.eq(s.hasSeconds, c.six, c.expr);
        a.eq(s.expression, c.expr);
        a.eq(s.timeZone, "UTC");
        let at = c.from;
        for (const want of c.next) {
            const got = s.next(at);
            if (!a.eq(got, want, `"${c.expr}" ${c.dayMatch} next(${at})`)) break;
            at = got;
        }
    }
});

await t.run();
