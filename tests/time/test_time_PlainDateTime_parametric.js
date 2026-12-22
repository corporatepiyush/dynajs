// covers: contract dyna:time.PlainDateTime -- instants, RFC 3339, layouts, calendar arithmetic and durations against saved vectors
import "./data_time.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as T from "dyna:time";

const t = suite("time-vectors-parametric-PlainDateTime");
const D = load("time/time");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);
const LONG = "Monday, 02 January 2006 15:04:05 %z", SHORT = "Mon Jan 02 2006";

// the correctly rounded double of n / 10^d: let the number parser round the exact decimal once
const scaled = (n, d) => { const s = String(n < 0n ? -n : n).padStart(d + 1, "0"); return Number((n < 0n ? "-" : "") + s.slice(0, -d) + "." + s.slice(-d)); };

t.test("PlainDateTime and PlainTime round-trips", (a) => {
    for (const [i, v] of part(D.calendar).entries()) {
        const ms = (i * 7919) % 1000, h = i % 24, mi = (i * 7) % 60, s = (i * 13) % 60;
        const x = new T.PlainDateTime(...v.d, h, mi, s, ms), y = new T.PlainDateTime(...v.sum, 23 - h, 59 - mi, s, 999 - ms);
        a.eq(x.add(x.until(y)).compare(y), 0, "until " + x + " " + y);
        a.eq(y.add(y.until(x)).compare(x), 0, "until backwards " + y + " " + x);
        a.eq(T.toPlainDateTime(x.toPlainDate(), x.toPlainTime()).compare(x), 0);
        const time = new T.PlainTime(h, mi, s, ms);
        a.eq(time.msSinceMidnight, h * 3600000 + mi * 60000 + s * 1000 + ms);
        a.eq(T.parseTime(time.toString()).compare(time), 0, time.toString());
        const shift = (i * 104729) % 200000000 - 100000000;
        a.eq(time.add(T.durationMs(shift)).msSinceMidnight, ((time.msSinceMidnight + shift) % 86400000 + 86400000) % 86400000, time + " + " + shift + "ms");
    }
});

await t.run();
