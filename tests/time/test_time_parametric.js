// covers: contract dyna:time.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as T from "dyna:time";

const t = suite("time-parametric");
const tr = createTracker("time");

t.test("duration constants, parseDuration/Ms/Secs, durationString, Duration, clocks", (a) => {
    a.eq(T.Nanosecond, 1);
    a.eq(T.Microsecond, 1000);
    a.eq(T.Millisecond, 1000000);
    a.eq(T.Second, 1e9);
    a.eq(T.Minute, 60e9);
    a.eq(T.Hour, 3600e9);

    a.eq(T.parseDuration("300ms"), 300 * T.Millisecond);
    a.eq(T.parseDuration("-1.5h"), -5400 * T.Second);
    a.eq(T.parseDuration("2h45m"), 2 * T.Hour + 45 * T.Minute);
    a.eq(T.parseDurationMs("1.5s"), 1500);
    a.eq(T.parseDurationSecs("90m"), 5400);
    a.eq(T.durationString(0), "0s");
    a.eq(T.durationString(2 * T.Hour + 45 * T.Minute), "2h45m0s");
    a.eq(typeof T.parseDuration("100000h"), "bigint");
    a.throws(() => T.parseDuration("1d"), Error);

    const dur = new T.Duration({ years: 1, months: 2, weeks: 1, days: 3, hours: 4, minutes: 5, seconds: 6, milliseconds: 7 });
    a.eq(dur.sign, 1);
    a.eq(dur.blank, false);
    a.eq(dur.days, 10);
    a.ok(dur.toString().startsWith("P"));
    a.eq(new T.Duration({}).blank, true);
    a.eq(new T.Duration({}).sign, 0);
    a.eq(T.durationMs(1500).sign, 1);
    a.eq(T.durationSecs(-10).sign, -1);
    a.throws(() => new T.Duration({ days: 1, hours: -1 }).toString(), Error);
    a.throws(() => new T.Duration({ days: 2e12 }), RangeError);

    const n = T.now();
    a.ok(n.sec > 1700000000 && n.nsec >= 0 && n.nsec < 1e9);
    a.ok(Math.abs(T.nowSec() - n.sec) <= 2);
    a.eq(typeof T.nowUnixNano(), "bigint");
    a.eq(typeof T.nowNanos(), "bigint");
    a.ok(T.nowMillis() > 1700000000000);
    const m1 = T.monotonicNano();
    const m2 = T.monotonicNano();
    a.ok(m2 >= m1);
    tr.hitN("edge", 24, "time.durationsAndClocks");
});

t.test("RFC3339, formatUnix, date, fromUnix, Format class, DateParser", (a) => {
    const sec = T.date(2026, 5, 1, 12, 34, 56);
    const rfc = T.formatRFC3339(sec, 123000000, true);
    a.eq(rfc, "2026-05-01T12:34:56.123Z");
    const parsed = T.parseRFC3339(rfc);
    a.eq(parsed.sec, sec);
    a.eq(parsed.nsec, 123000000);

    const rfcOff = T.formatRFC3339(sec, { nsec: 0, offsetMinutes: 330 });
    a.eq(T.parseRFC3339(rfcOff).sec, sec);

    const parts = T.fromUnix(sec);
    a.eq(parts.year, 2026);
    a.eq(parts.month, 5);
    a.eq(parts.day, 1);
    a.eq(parts.hour, 12);
    a.eq(parts.min, 34);
    a.eq(parts.sec, 56);
    a.eq(parts.weekday, 5);

    const lay = "2006-01-02 15:04:05";
    a.eq(T.formatUnix(sec, lay), "2026-05-01 12:34:56");
    const fmt = new T.Format(lay);
    a.eq(fmt.layout, lay);
    a.eq(fmt.format(sec), "2026-05-01 12:34:56");
    a.eq(fmt.parse("2026-05-01 12:34:56"), sec);

    const dp = new T.DateParser("en", { now: sec });
    a.eq(dp.locale, "en");
    a.eq(typeof dp.dayFirst, "boolean");
    a.eq(typeof dp.parse("2026-05-01"), "number");
    a.eq(dp.parse("not a date at all xyzzy"), null);
    tr.hitN("roundtrip", 14, "time.format");

    const rng = makeRng(3501);
    for (let i = 0; i < sanScale(140, 50); i++) {
        const y = rng.range(1970, 2099);
        const mo = rng.range(1, 12);
        const d = rng.range(1, 28);
        const h = rng.int(24), mi = rng.int(60), s = rng.int(60);
        const u = T.date(y, mo, d, h, mi, s);
        const fr = T.fromUnix(u);
        a.eq(fr.year, y);
        a.eq(fr.month, mo);
        a.eq(fr.day, d);
        a.eq(fr.hour, h);
        a.eq(fr.min, mi);
        a.eq(fr.sec, s);
        const txt = T.formatRFC3339(u);
        a.eq(T.parseRFC3339(txt).sec, u);
        a.eq(fmt.parse(fmt.format(u)), u);
        tr.hitN("random", 2, "time.dateRoundtrip");
    }
});

t.test("PlainDate, PlainDateTime, PlainTime, parseDate/Time, dateFromEpochDay, toPlainDateTime, RRule", (a) => {
    const pd = new T.PlainDate(2024, 2, 29);
    a.eq(pd.inLeapYear, true);
    a.eq(pd.daysInMonth, 29);
    a.eq(pd.daysInYear, 366);
    a.eq(pd.dayOfYear, 60);
    a.eq(pd.dayOfWeek, 4);
    a.eq(pd.toString(), "2024-02-29");
    a.eq(T.parseDate("2024-02-29").compare(pd), 0);
    a.eq(T.dateFromEpochDay(pd.epochDay).compare(pd), 0);
    a.throws(() => new T.PlainDate(2023, 2, 29), Error);

    const pt = new T.PlainTime(14, 30, 15, 250);
    a.eq(pt.msSinceMidnight, ((14 * 60 + 30) * 60 + 15) * 1000 + 250);
    a.eq(pt.toString(), "14:30:15.250");
    a.eq(T.parseTime("14:30:15.250").compare(pt), 0);
    a.eq(pt.add(T.durationSecs(3600)).hour, 15);
    a.eq(pt.subtract(T.durationSecs(3600)).hour, 13);
    a.throws(() => new T.PlainTime(24, 0, 0), Error);
    a.throws(() => pt.add(new T.Duration({ months: 1 })), RangeError);

    const pdt = T.toPlainDateTime(pd, pt);
    a.eq(pdt.toPlainDate().compare(pd), 0);
    a.eq(pdt.toPlainTime().compare(pt), 0);
    a.eq(pdt.toString(), "2024-02-29T14:30:15.250");
    const pdt2 = pdt.add(new T.Duration({ days: 5, hours: 12 }));
    const diffDur = pdt.until(pdt2);
    a.eq(pdt.add(diffDur).compare(pdt2), 0, "a.add(a.until(b)) === b");
    a.eq(pdt2.subtract(diffDur).compare(pdt), 0);
    tr.hitN("edge", 18, "PlainDate/Time/DateTime");

    const rng = makeRng(3502);
    for (let i = 0; i < sanScale(100, 40); i++) {
        const d1 = T.dateFromEpochDay(rng.range(-10000, 30000));
        const d2 = T.dateFromEpochDay(d1.epochDay + rng.range(0, 1000));
        const u = d1.until(d2);
        a.eq(d1.add(u).compare(d2), 0);
        a.eq(d1.compare(d2), d1.epochDay === d2.epochDay ? 0 : -1);
        a.eq(T.parseDate(d1.toString()).epochDay, d1.epochDay);
        tr.hitN("random", 2, "PlainDate.until");
    }

    const start = new Date(Date.UTC(2026, 0, 1, 9, 0, 0));
    const rr = new T.RRule({ freq: "DAILY", interval: 2, count: 5, dtstart: start });
    const all = rr.all();
    a.eq(all.length, 5);
    a.eq(all[0].getTime(), start.getTime());
    a.eq(all[4].getTime(), start.getTime() + 8 * 86400000);
    const bet = rr.between(new Date(start.getTime() + 86400000), new Date(start.getTime() + 5 * 86400000), true);
    a.eq(bet.length, 2);
    a.eq(rr.next(start).getTime(), start.getTime() + 2 * 86400000);
    a.eq(rr.prev(all[4]).getTime(), all[3].getTime());

    const rrStr = rr.toString();
    const rrParsed = T.RRule.fromString(rrStr, { dtstart: start });
    a.eq(rrParsed.all().length, 5);

    const wk = new T.RRule({ freq: "WEEKLY", byweekday: ["MO", "FR"], count: 4, dtstart: start });
    a.eq(wk.all().length, 4);

    a.throws(() => new T.RRule({ freq: "DAILY", count: 5, until: new Date(Date.UTC(2026, 1, 1)) }), TypeError);
    tr.hitN("edge", 10, "RRule");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
