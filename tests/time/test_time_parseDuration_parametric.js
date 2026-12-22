// covers: contract dyna:time.parseDuration -- instants, RFC 3339, layouts, calendar arithmetic and durations against saved vectors
import "./data_time.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import * as T from "dyna:time";

const t = suite("time-vectors-parametric-parseDuration");
const D = load("time/time");
const part = (arr) => arr.filter((_, i) => i % sanScale(1, 4) === 0);
const LONG = "Monday, 02 January 2006 15:04:05 %z", SHORT = "Mon Jan 02 2006";

// the correctly rounded double of n / 10^d: let the number parser round the exact decimal once
const scaled = (n, d) => { const s = String(n < 0n ? -n : n).padStart(d + 1, "0"); return Number((n < 0n ? "-" : "") + s.slice(0, -d) + "." + s.slice(-d)); };

t.test("parseDuration, its ms and s forms, and durationString round-trip", (a) => {
    for (const [text, ns] of part(D.durations)) {
        const n = BigInt(ns), big = n >= 1n << 53n || -n >= 1n << 53n;
        a.eq(T.parseDuration(text), big ? n : Number(n), text);
        a.eq(T.parseDurationMs(text), scaled(n, 6), "ms " + text);
        a.eq(T.parseDurationSecs(text), scaled(n, 9), "s " + text);
        a.eq(BigInt(T.parseDuration(T.durationString(n))), n, "round-trip " + ns);
    }
});

await t.run();
