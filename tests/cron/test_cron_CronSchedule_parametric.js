// covers: contract dyna:cron.CronSchedule -- CronSchedule next, prev, matches and between against brute-force fire times in UTC
import "./data_schedule.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { CronSchedule } from "dyna:cron";

const t = suite("cron-schedule-parametric-CronSchedule");
const D = load("cron/schedule");

t.test("next and prev chains, matches, between", (a) => {
    for (const v of D.cases.filter((_, i) => i % sanScale(1, 4) === 0)) {
        try {
            const s = new CronSchedule(v.expr, { timeZone: "UTC" });
            a.eq(s.expression, v.expr); a.eq(s.hasSeconds, false); a.eq(s.reboot, false);
            for (const [dir, want] of [["next", v.next], ["prev", v.prev]]) {
                let at = v.from;
                const got = want.map(() => (at = at === null ? null : s[dir](at)));
                a.deep(got, want, dir + " " + v.expr + " from " + v.from);
            }
            for (const at of v.next) { a.eq(s.matches(at), true, "matches " + v.expr + " " + at); a.eq(s.matches(at + 1000), false, "one second later " + v.expr); }
            a.deep(s.between(v.from, v.next[5]), v.next, "between is (start, end] " + v.expr);
            a.deep(s.between(v.next[0], v.next[2]), v.next.slice(1, 3), "start excluded " + v.expr);
            a.throws(() => s.between(v.from, v.next[5], 5), RangeError, "limit " + v.expr);
        } catch (e) { a.ok(false, v.expr + " " + e.message); }
    }
});

await t.run();
