// covers: contract dyna:cron.zoneOffset -- CronSchedule next/prev/matches/between against fires found by walking the calendar
import "./data_cron.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { CronSchedule, validate, zoneOffset } from "dyna:cron";

const t = suite("cron-vectors-parametric-zoneOffset");
const D = load("cron/cron");
const cases = D.cases.filter((_, i) => i % sanScale(1, 5) === 0);
const make = (c, extra) => new CronSchedule(c.expr, { dayMatch: c.dayMatch, ...extra });

t.test("fixed offsets shift every fire by the offset", (a) => {
    const ZONES = [["+01", 3600], ["+0530", 19800], ["+05:45", 20700], ["-08:00", -28800], ["+14", 50400], ["-12", -43200]];
    for (const [i, c] of cases.entries()) {
        const [tz, sec] = ZONES[i % ZONES.length];
        const s = make(c, { timeZone: tz });
        let at = c.from - sec * 1000;
        for (const want of c.next.slice(0, 4)) {
            const got = s.next(at);
            if (!a.eq(got, want - sec * 1000, `"${c.expr}" ${tz}`)) break;
            at = got;
        }
        a.eq(zoneOffset(tz, c.from), sec, tz);
    }
});

await t.run();
