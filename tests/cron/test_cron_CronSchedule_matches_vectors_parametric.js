// covers: contract dyna:cron.CronSchedule.matches -- fires found by walking the calendar
import "./data_cron.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { CronSchedule } from "dyna:cron";

const t = suite("cron-matches-parametric");
const D = load("cron/cron");
const cases = D.cases.filter((_, i) => i % sanScale(1, 5) === 0);
const make = (c, extra) => new CronSchedule(c.expr, { dayMatch: c.dayMatch, ...extra });

t.test("matches is true on fires and false between them", (a) => {
    for (const c of cases) {
        const s = make(c);
        for (let i = 0; i + 1 < c.next.length; i++) {
            a.eq(s.matches(c.next[i]), true, `"${c.expr}" ${c.next[i]}`);
            if (c.next[i + 1] - c.next[i] > 1000) a.eq(s.matches(c.next[i] + 1000), false, `"${c.expr}" after ${c.next[i]}`);
        }
    }
});

await t.run();
