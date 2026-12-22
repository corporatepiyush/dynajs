// covers: contract dyna:time.DateParser -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, join } from "../lib/grammar.js";
import * as T from "dyna:time";

const t = suite("time-parsers-worst-case-DateParser");

// input grammars
const dur = (r) => r.pick(["", "-", "+"]) + join(r, 1 + r.int(4), () => r.pick([String(r.int(1000)), "1.5", ".5", "0", "9223372036854775807", "2562047"]) + r.pick(["ns", "us", "µs", "ms", "s", "m", "h", "d", ""]), "");
const two = (r, max) => String(r.int(max)).padStart(2, "0");
const date = (r) => r.pick([String(r.int(10000)).padStart(4, "0"), "2024", "2023", "0000", "+275760", "-000001"]) + "-" + two(r, 15) + "-" + two(r, 34);
const clock = (r) => two(r, 26) + ":" + two(r, 62) + r.pick(["", ":" + two(r, 62), ":" + two(r, 62) + "." + "9".repeat(r.int(12))]);
const rfc3339 = (r) => date(r) + r.pick(["T", "t", " "]) + clock(r) + r.pick(["Z", "z", "+" + two(r, 26) + ":" + two(r, 62), "-00:00", ""]);
const rrule = (r) => r.pick(["", "DTSTART:20240101T000000Z\n", "DTSTART;TZID=Europe/London:20240331T013000\n"]) + r.pick(["RRULE:", ""]) + "FREQ=" + r.pick(["SECONDLY", "MINUTELY", "HOURLY", "DAILY", "WEEKLY", "MONTHLY", "YEARLY", "NOPE"]) + join(r, r.int(6), () => ";" + r.pick([() => "INTERVAL=" + r.pick(["0", "1", "1000000", "-1"]), () => "COUNT=" + r.int(2000), () => "UNTIL=20" + two(r, 100) + "0101T000000Z", () => "BYDAY=" + r.pick(["MO", "1MO", "-1SU", "53FR", "0TU", "XX"]), () => "BYMONTHDAY=" + (r.int(70) - 35), () => "BYMONTH=" + r.int(15), () => "BYSETPOS=" + (r.int(10) - 5), () => "BYYEARDAY=" + (r.int(740) - 370), () => "BYWEEKNO=" + (r.int(110) - 55), () => "WKST=" + r.pick(["MO", "SU"]), () => "BYHOUR=" + r.int(26)])(), "");
const phrase = (r) => r.pick(["", " ", "next ", "last ", "in ", "every "]) + join(r, 1 + r.int(5), () => r.pick(["tomorrow", "today", "yesterday", "monday", "jan", "31", "1st", "2024", "3 days", "ago", "from now", "at", "5pm", "17:30", "noon", "week", "month", "year", "/", "-", ",", "second"]), r.pick([" ", " ", ""]));

parserCase(t, "time.DateParser.parse", "text", sanScale(30000, 3000), 1000, phrase, (v) => new T.DateParser("en", { now: 0 }).parse(v));

await t.run();
