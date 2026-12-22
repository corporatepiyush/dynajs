// covers: contract dyna:time.PlainDate -- instants, RFC 3339, layouts, calendar arithmetic and durations against saved vectors
import "./data_time.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as T from "dyna:time";

const t = suite("time-vectors-parametric-PlainDate");
const D = load("time/time");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);
const LONG = "Monday, 02 January 2006 15:04:05 %z", SHORT = "Mon Jan 02 2006";

// the correctly rounded double of n / 10^d: let the number parser round the exact decimal once
const scaled = (n, d) => { const s = String(n < 0n ? -n : n).padStart(d + 1, "0"); return Number((n < 0n ? "-" : "") + s.slice(0, -d) + "." + s.slice(-d)); };

t.test("PlainDate: fields, add, subtract, until, compare, text", (a) => {
    for (const v of part(D.calendar)) {
        const [y, m, d] = v.d, p = new T.PlainDate(y, m, d), text = `${y}-${String(m).padStart(2, "0")}-${String(d).padStart(2, "0")}`;
        a.eq(p.toString(), text);
        a.eq(T.parseDate(text).compare(p), 0);
        a.eq(p.epochDay, v.epochDay, "epochDay " + text);
        a.eq(T.dateFromEpochDay(v.epochDay).toString(), text);
        a.eq(p.dayOfWeek, v.isoDow, "dow " + text);
        a.eq(p.daysInMonth, v.dim);
        a.eq(p.inLeapYear, (y % 4 === 0 && y % 100 !== 0) || y % 400 === 0);
        const sum = p.add(new T.Duration({ months: v.months, days: v.days }));
        a.deep([sum.year, sum.month, sum.day], v.sum, `${text} + ${v.months}M ${v.days}D`);
        const back = p.subtract(new T.Duration({ months: -v.months, days: -v.days }));
        a.eq(back.toString(), sum.toString(), "subtract of the negation " + text);
        const reached = p.add(p.until(sum));
        a.eq(reached.toString(), sum.toString(), "add(until) " + text + " -> " + sum);
        a.eq(p.compare(sum), Math.sign(p.epochDay - sum.epochDay));
    }
});

await t.run();
