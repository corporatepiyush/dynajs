// covers: contract dyna:time.formatRFC3339 -- instants, RFC 3339, layouts, calendar arithmetic and durations against saved vectors
import "./data_time.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as T from "dyna:time";

const t = suite("time-vectors-parametric-formatRFC3339");
const D = load("time/time");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);
const LONG = "Monday, 02 January 2006 15:04:05 %z", SHORT = "Mon Jan 02 2006";

// the correctly rounded double of n / 10^d: let the number parser round the exact decimal once
const scaled = (n, d) => { const s = String(n < 0n ? -n : n).padStart(d + 1, "0"); return Number((n < 0n ? "-" : "") + s.slice(0, -d) + "." + s.slice(-d)); };

t.test("formatRFC3339 at an offset and parseRFC3339 back", (a) => {
    for (const v of part(D.instants).filter((x) => x.inRange)) {
        const text = T.formatRFC3339(v.sec, { nsec: v.nsec, offsetMinutes: v.offset });
        const full = v.stamp + v.frac + v.zone;
        a.deep(T.parseRFC3339(full), { sec: v.sec, nsec: v.nsec }, "parse " + full);
        a.deep(T.parseRFC3339(text), { sec: v.sec, nsec: v.nsec }, "parse own " + text);
        a.ok(text.startsWith(v.stamp), "civil part " + text + " want " + v.stamp);
    }
});

await t.run();
