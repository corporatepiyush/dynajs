// covers: contract dyna:time.formatUnix -- instants, RFC 3339, layouts, calendar arithmetic and durations against saved vectors
import "./data_time.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as T from "dyna:time";

const t = suite("time-vectors-parametric-formatUnix");
const D = load("time/time");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);
const LONG = "Monday, 02 January 2006 15:04:05 %z", SHORT = "Mon Jan 02 2006";

// the correctly rounded double of n / 10^d: let the number parser round the exact decimal once
const scaled = (n, d) => { const s = String(n < 0n ? -n : n).padStart(d + 1, "0"); return Number((n < 0n ? "-" : "") + s.slice(0, -d) + "." + s.slice(-d)); };

t.test("formatUnix and Format: long and short names, offsets, parse back", (a) => {
    for (const v of part(D.instants).filter((x) => x.inRange)) {
        const o = { offsetMinutes: v.offset };
        // dynajs.d.ts names %z but not its spelling: accept +hhmm or +hh:mm
        a.eq(T.formatUnix(v.sec, LONG, o).replace(/Z$/, "+0000").replace(/([+-]\d\d):(\d\d)$/, "$1$2"), v.long, "long " + v.sec + " " + v.offset);
        a.eq(T.formatUnix(v.sec, SHORT, o), v.short);
        const f = new T.Format(LONG, o);
        a.eq(f.layout, LONG);
        const own = f.format(v.sec);
        a.eq(own, T.formatUnix(v.sec, LONG, o));
        a.eq(f.parse(own), v.sec, "parse " + own);
        a.eq(new T.Format(LONG).parse(own), v.sec, "%z supplies the offset " + own);
    }
});

await t.run();
