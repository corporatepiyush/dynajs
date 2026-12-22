// covers: contract dyna:cron.CronSchedule.between -- fires found by walking the calendar
import "./data_cron.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { CronSchedule } from "dyna:cron";

const t = suite("cron-between-parametric");
const D = load("cron/cron");
const cases = D.cases.filter((_, i) => i % sanScale(1, 5) === 0);
const make = (c, extra) => new CronSchedule(c.expr, { dayMatch: c.dayMatch, ...extra });

t.test("between is (start, end]: exactly the fires, ascending", (a) => {
    for (const c of cases) {
        const s = make(c), last = c.next.at(-1);
        a.deep(s.between(c.from, last), c.next, c.expr);
        a.deep(s.between(c.next[0], last), c.next.slice(1), "start excluded " + c.expr);
        a.deep(s.between(c.from, last - 1), c.next.slice(0, -1), "end included " + c.expr);
        a.throws(() => s.between(c.from, last, c.next.length - 1), RangeError, "limit " + c.expr);
        a.eq(s.between(c.from, last, c.next.length).length, c.next.length);
    }
});

await t.run();
