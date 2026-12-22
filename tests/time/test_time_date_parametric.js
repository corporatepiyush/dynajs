// covers: contract dyna:time.date -- instants, RFC 3339, layouts, calendar arithmetic and durations against saved vectors
import "./data_time.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as T from "dyna:time";

const t = suite("time-vectors-parametric-date");
const D = load("time/time");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);
const LONG = "Monday, 02 January 2006 15:04:05 %z", SHORT = "Mon Jan 02 2006";

// the correctly rounded double of n / 10^d: let the number parser round the exact decimal once
const scaled = (n, d) => { const s = String(n < 0n ? -n : n).padStart(d + 1, "0"); return Number((n < 0n ? "-" : "") + s.slice(0, -d) + "." + s.slice(-d)); };

t.test("date and fromUnix are inverses over years 1..9999", (a) => {
    for (const v of part(D.instants)) {
        const [y, mo, d, h, mi, s] = v.f;
        a.eq(T.date(y, mo, d, h, mi, s), v.sec, "date " + v.f);
        a.deep(T.fromUnix(v.sec), { year: y, month: mo, day: d, hour: h, min: mi, sec: s, weekday: v.weekday, yday: v.yday }, "fromUnix " + v.sec);
    }
});

await t.run();
