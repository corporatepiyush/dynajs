// covers: contract dyna:time.* -- function-level spec for clocks, duration codecs, RFC 3339/Go layouts, civil PlainDate/PlainDateTime/PlainTime with verify.order, RRule, DateParser, hostile args, and prototype integrity
import { describeModule, gen, verify } from "dyna:test";
import {
    Nanosecond, Microsecond, Millisecond, Second, Minute, Hour,
    parseDuration, parseDurationMs, parseDurationSecs, durationString,
    Duration, durationMs, durationSecs,
    now, nowSec, nowUnixNano, nowNanos, nowMillis, monotonicNano,
    formatRFC3339, formatUnix, parseRFC3339, date, fromUnix,
    Format,
    PlainDate, PlainDateTime, PlainTime,
    RRule, DateParser,
    parseDate, dateFromEpochDay, parseTime, toPlainDateTime,
} from "dyna:time";

const m = describeModule("dyna:time");

// ============================================================================
// Constants & Duration codecs
// ============================================================================
m.fn("constants", (t) => {
    t.it("exposes exact Go-style duration unit constants in nanoseconds", (a) => {
        a.expect(Nanosecond).toBe(1);
        a.expect(Microsecond).toBe(1000);
        a.expect(Millisecond).toBe(1_000_000);
        a.expect(Second).toBe(1_000_000_000);
        a.expect(Minute).toBe(60 * Second);
        a.expect(Hour).toBe(60 * Minute);
    });
});

m.fn("parseDuration", (t) => {
    t.param("valid duration strings", [
        { s: "0", want: 0 },
        { s: "0s", want: 0 },
        { s: "500ns", want: 500 },
        { s: "2us", want: 2 * Microsecond },
        { s: "2µs", want: 2 * Microsecond },
        { s: "300ms", want: 300 * Millisecond },
        { s: "1.5s", want: 1.5 * Second },
        { s: "-1.5h", want: -1.5 * Hour },
        { s: "2h45m", want: 2 * Hour + 45 * Minute },
        { s: "1h2m3s4ms5us6ns", want: Hour + 2 * Minute + 3 * Second + 4 * Millisecond + 5 * Microsecond + 6 },
    ], (a, row) => {
        a.expect(parseDuration(row.s)).toBe(row.want);
    });

    t.it("returns bigint at or above 2^53 ns and rejects unsupported units like 'd'", (a) => {
        const big = parseDuration("3000h");
        a.expect(typeof big).toBe("bigint");
        a.expect(big).toBe(3000n * 3600n * 1_000_000_000n);

        verify.rejectsAll(a, (bad) => parseDuration(bad), [
            "", "1d", "10", "abc", "1h2", "1w", "--1s",
        ]);
        verify.hostileArgs(a, (x) => parseDuration(x));
        verify.prototypeIntegrity(a, () => {
            parseDuration("2h45m");
        });
    });
});

m.fn("parseDurationMs", (t) => {
    t.param("millisecond conversions", [
        { s: "0s", want: 0 },
        { s: "300ms", want: 300 },
        { s: "1.5s", want: 1500 },
        { s: "-2m", want: -120_000 },
        { s: "500us", want: 0.5 },
    ], (a, row) => {
        a.expect(parseDurationMs(row.s)).toBeCloseTo(row.want, 1e-9);
    });

    t.it("always returns number and rejects hostile args", (a) => {
        const bigMs = parseDurationMs("3000h");
        a.expect(typeof bigMs).toBe("number");
        a.expect(bigMs).toBe(3000 * 3600 * 1000);
        verify.hostileArgs(a, (x) => parseDurationMs(x));
    });
});

m.fn("parseDurationSecs", (t) => {
    t.param("second conversions", [
        { s: "0s", want: 0 },
        { s: "1500ms", want: 1.5 },
        { s: "2h", want: 7200 },
        { s: "-30m", want: -1800 },
    ], (a, row) => {
        a.expect(parseDurationSecs(row.s)).toBeCloseTo(row.want, 1e-9);
    });

    t.it("always returns number and rejects hostile args", (a) => {
        const bigS = parseDurationSecs("3000h");
        a.expect(typeof bigS).toBe("number");
        a.expect(bigS).toBe(3000 * 3600);
        verify.hostileArgs(a, (x) => parseDurationSecs(x));
    });
});

m.fn("durationString", (t) => {
    t.it("formats 0, positive, negative, and bigint nanoseconds and roundtrips with parseDuration", (a) => {
        a.expect(durationString(0)).toBe("0s");
        a.expect(durationString(2 * Hour + 45 * Minute)).toBe("2h45m0s");
        a.expect(durationString(-500 * Millisecond)).toBe("-500ms");
        a.expect(durationString(3000n * 3600n * 1_000_000_000n)).toBe("3000h0m0s");

        verify.roundtrip(a, {
            gen: gen.int(-1_000_000_000, 1_000_000_000),
            trials: 100,
            seed: 4201,
            encode: (ns) => durationString(ns),
            decode: (s) => parseDuration(s),
        });

        // Large bigint roundtrip
        const bigNs = 10_000_000_000_000_123n;
        a.expect(parseDuration(durationString(bigNs))).toBe(bigNs);

        verify.hostileArgs(a, (x) => durationString(x));
        verify.prototypeIntegrity(a, () => {
            durationString(123456789);
        });
    });
});

// ============================================================================
// Duration class and helpers
// ============================================================================
m.cls("Duration", (c) => {
    c.fn("constructor", (t) => {
        t.it("folds years into months and weeks into days, tracks sign/blank, and formats ISO 8601", (a) => {
            const zero = new Duration({});
            a.expect(zero.blank).toBe(true);
            a.expect(zero.sign).toBe(0);
            a.expect(zero.years).toBe(0);
            a.expect(zero.months).toBe(0);
            a.expect(zero.days).toBe(0);
            a.expect(zero.toString()).toBe("P0D");

            const d = new Duration({ years: 1, months: 2, weeks: 1, days: 3, hours: 4, minutes: 5, seconds: 6 });
            a.expect(d.blank).toBe(false);
            a.expect(d.sign).toBe(1);
            a.expect(d.days).toBe(10);
            a.expect(d.years * 12 + d.months).toBe(14);
            a.expect(d.toString()).toContain("P");

            const neg = new Duration({ days: -2, hours: -3 });
            a.expect(neg.sign).toBe(-1);
            a.expect(neg.toString().startsWith("-P")).toBe(true);

            // Mixed-sign Duration throws on toString()
            const mixed = new Duration({ days: 2, hours: -1 });
            a.expect(() => mixed.toString()).toThrow();

            // Component > 1e12 throws RangeError
            a.expect(() => new Duration({ days: 1e13 })).toThrow(RangeError);
            verify.hostileArgs(a, (x) => new Duration(x));
        });
    });
});

m.fn("durationMs", (t) => {
    t.it("creates a Duration from ms (number or bigint) truncating non-integers toward zero", (a) => {
        const d1 = durationMs(1500.9);
        a.expect(d1).toBeInstanceOf(Duration);
        a.expect(d1.sign).toBe(1);
        a.expect(d1.toString()).toBe("PT1.500S");

        const d2 = durationMs(-250n);
        a.expect(d2.sign).toBe(-1);
        a.expect(d2.toString()).toBe("-PT0.250S");

        a.expect(durationMs(0).blank).toBe(true);
        verify.hostileArgs(a, (x) => durationMs(x));
    });
});

m.fn("durationSecs", (t) => {
    t.it("creates a Duration from whole seconds truncating fractional input first", (a) => {
        const d1 = durationSecs(90.9);
        a.expect(d1).toBeInstanceOf(Duration);
        a.expect(d1.toString()).toBe("PT1M30S");

        const d2 = durationSecs(-5n);
        a.expect(d2.sign).toBe(-1);
        a.expect(d2.toString()).toBe("-PT5S");

        a.expect(durationSecs(0).blank).toBe(true);
        verify.hostileArgs(a, (x) => durationSecs(x));
    });
});

// ============================================================================
// Clocks
// ============================================================================
m.fn("now", (t) => {
    t.it("returns consistent wall-clock readings across now/nowSec/nowMillis/nowUnixNano/nowNanos", (a) => {
        const n = now();
        const sec = nowSec();
        const ms = nowMillis();
        const ns1 = nowUnixNano();
        const ns2 = nowNanos();

        a.expect(n.sec).toBeGreaterThan(1_700_000_000);
        a.expect(n.nsec).toBeBetween(0, 999_999_999);
        a.expect(Math.abs(sec - n.sec)).toBeLessThanOrEqual(2);
        a.expect(Math.abs(ms - Date.now())).toBeLessThan(2000);
        a.expect(typeof ns1).toBe("bigint");
        a.expect(typeof ns2).toBe("bigint");
        a.expect(ns2 >= ns1).toBe(true);
        a.expect(Number(ns1 / 1_000_000_000n)).toBeGreaterThan(1_700_000_000);
    });
});

m.fn("monotonicNano", (t) => {
    t.it("returns non-decreasing bigint nanoseconds", (a) => {
        const t0 = monotonicNano();
        let sum = 0;
        for (let i = 0; i < 1000; i++) sum += i;
        const t1 = monotonicNano();
        a.expect(typeof t0).toBe("bigint");
        a.expect(t1 >= t0).toBe(true);
        a.expect(sum).toBe(499500);
    });
});

// ============================================================================
// RFC 3339, formatUnix, date, fromUnix, Format
// ============================================================================
m.fn("formatRFC3339", (t) => {
    t.it("formats UTC and fixed offsets and roundtrips with parseRFC3339", (a) => {
        a.expect(formatRFC3339(0, 0, true)).toBe("1970-01-01T00:00:00Z");
        a.expect(formatRFC3339(0, { nsec: 123456789, offsetMinutes: 330 })).toBe("1970-01-01T05:30:00.123456789+05:30");
        a.expect(formatRFC3339(0, { offsetMinutes: -300 })).toBe("1969-12-31T19:00:00-05:00");

        // Strict option bag & offset bounds
        a.expect(() => formatRFC3339(0, { badKey: 1 })).toThrow(TypeError);
        a.expect(() => formatRFC3339(0, { offsetMinutes: 1440 })).toThrow(RangeError);
        a.expect(() => formatRFC3339(0, { offsetMinutes: -1440 })).toThrow(RangeError);

        verify.roundtrip(a, {
            gen: gen.record({
                sec: gen.int(-2_000_000_000, 4_000_000_000),
                nsec: gen.int(0, 999_999_999),
            }),
            trials: 100,
            seed: 9101,
            encode: ({ sec, nsec }) => formatRFC3339(sec, nsec, true),
            decode: (s) => parseRFC3339(s),
        });

        verify.roundtrip(a, {
            gen: gen.record({
                sec: gen.int(0, 2_500_000_000),
                nsec: gen.int(0, 999_999_999),
                off: gen.int(-720, 840),
            }),
            trials: 60,
            seed: 9102,
            encode: ({ sec, nsec, off }) => ({ text: formatRFC3339(sec, { nsec, offsetMinutes: off }), off }),
            decode: ({ text, off }) => {
                const p = parseRFC3339(text);
                return { sec: p.sec, nsec: p.nsec, off };
            },
        });

        verify.hostileArgs(a, (x) => formatRFC3339(x));
        verify.prototypeIntegrity(a, () => {
            formatRFC3339(1700000000, 500, true);
        });
    });
});

m.fn("parseRFC3339", (t) => {
    t.it("parses strict RFC 3339 timestamps and rejects malformed inputs", (a) => {
        a.expect(parseRFC3339("2024-02-29T12:34:56.789Z")).toEqual({
            sec: date(2024, 2, 29, 12, 34, 56),
            nsec: 789_000_000,
        });
        a.expect(parseRFC3339("1970-01-01T05:30:00+05:30")).toEqual({ sec: 0, nsec: 0 });
        verify.rejectsAll(a, (bad) => parseRFC3339(bad), [
            "", "2024-02-29", "2023-02-29T00:00:00Z", "2024-13-01T00:00:00Z",
            "2024-01-01T25:00:00Z", "not-a-date",
        ]);
        verify.hostileArgs(a, (x) => parseRFC3339(x));
    });
});

m.fn("formatUnix", (t) => {
    t.it("formats Go-style layouts with long-name precedence and offsetMinutes", (a) => {
        const ts = date(2024, 1, 15, 9, 5, 3); // Monday
        a.expect(formatUnix(ts, "2006-01-02 15:04:05")).toBe("2024-01-15 09:05:03");
        a.expect(formatUnix(ts, "Monday, January 02 2006")).toBe("Monday, January 15 2024");
        a.expect(formatUnix(ts, "Mon Jan 02 %z", { offsetMinutes: 120 })).toBe("Mon Jan 15 +02:00");
        verify.hostileArgs(a, (x) => formatUnix(x, "2006-01-02"));
        verify.hostileArgs(a, (x) => formatUnix(0, x));
    });
});

m.fn("date", (t) => {
    t.it("computes UTC unix seconds, carries out-of-range months, and enforces bounds", (a) => {
        a.expect(date(1970, 1, 1, 0, 0, 0)).toBe(0);
        a.expect(date(2024, 13, 1)).toBe(date(2025, 1, 1));
        a.expect(date(2024, 0, 1)).toBe(date(2023, 12, 1));
        a.expect(() => date(2024, 1, 2e9)).toThrow(RangeError);
        a.expect(() => date(2024, 1, 1, 2e6)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => date(x, 1, 1));
    });
});

m.fn("fromUnix", (t) => {
    t.it("breaks unix seconds into UTC civil components and roundtrips with date()", (a) => {
        a.expect(fromUnix(0)).toEqual({
            year: 1970, month: 1, day: 1, hour: 0, min: 0, sec: 0, weekday: 4, yday: 1,
        });
        verify.roundtrip(a, {
            gen: gen.int(-2_000_000_000, 4_000_000_000),
            trials: 100,
            seed: 5511,
            encode: (sec) => fromUnix(sec),
            decode: (f) => date(f.year, f.month, f.day, f.hour, f.min, f.sec),
        });
        verify.hostileArgs(a, (x) => fromUnix(x));
    });
});

m.cls("Format", (c) => {
    c.fn("constructor", (t) => {
        t.it("stores layout and validates options", (a) => {
            const fmt = new Format("2006-01-02T15:04:05%z", { offsetMinutes: -240 });
            a.expect(fmt.layout).toBe("2006-01-02T15:04:05%z");
            a.expect(() => new Format("2006", { badOpt: 1 })).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new Format(x));
        });
    });

    c.fn("format", (t) => {
        t.it("formats and parses roundtrip with Format.parse", (a) => {
            const fmt = new Format("2006-01-02 15:04:05");
            verify.roundtrip(a, {
                gen: gen.int(0, 2_500_000_000),
                trials: 80,
                seed: 6601,
                encode: (sec) => fmt.format(sec),
                decode: (s) => fmt.parse(s),
            });

            const fmtOff = new Format("2006-01-02 15:04:05", { offsetMinutes: 60 });
            a.expect(fmtOff.format(0)).toBe("1970-01-01 01:00:00");
            a.expect(fmtOff.parse("1970-01-01 01:00:00")).toBe(0);

            // Omitted fields default to 1970-01-01T00:00:00Z
            const dateOnly = new Format("2006-01-02");
            a.expect(dateOnly.parse("1970-01-02")).toBe(86400);

            a.expect(() => fmt.parse("not-a-timestamp")).toThrow();
            verify.hostileArgs(a, (x) => fmt.format(x));
            verify.hostileArgs(a, (x) => fmt.parse(x));
        });
    });
});

// ============================================================================
// PlainDate & helpers
// ============================================================================
const plainDateGen = gen.map(gen.int(-20000, 40000), (ep) => dateFromEpochDay(ep));

m.cls("PlainDate", (c) => {
    c.fn("constructor", (t) => {
        t.it("exposes calendar properties and rejects impossible dates", (a) => {
            const leap = new PlainDate(2024, 2, 29);
            a.expect(leap.year).toBe(2024);
            a.expect(leap.month).toBe(2);
            a.expect(leap.day).toBe(29);
            a.expect(leap.dayOfWeek).toBe(4); // Thursday
            a.expect(leap.dayOfYear).toBe(60);
            a.expect(leap.daysInMonth).toBe(29);
            a.expect(leap.daysInYear).toBe(366);
            a.expect(leap.inLeapYear).toBe(true);
            a.expect(leap.toString()).toBe("2024-02-29");

            // Century leap-year rules: 1900 non-leap, 2000 leap
            a.expect(new PlainDate(1900, 2, 28).inLeapYear).toBe(false);
            a.expect(new PlainDate(1900, 2, 28).daysInYear).toBe(365);
            a.expect(new PlainDate(2000, 2, 29).inLeapYear).toBe(true);
            a.expect(new PlainDate(2000, 2, 29).daysInYear).toBe(366);
            a.expect(new PlainDate(1970, 1, 1).epochDay).toBe(0);

            // Impossible dates refused
            a.expect(() => new PlainDate(2023, 2, 29)).toThrow();
            a.expect(() => new PlainDate(1900, 2, 29)).toThrow();
            a.expect(() => new PlainDate(2024, 2, 31)).toThrow();
            a.expect(() => new PlainDate(2024, 4, 31)).toThrow();
            a.expect(() => new PlainDate(2024, 13, 1)).toThrow();
            a.expect(() => new PlainDate(2024, 0, 1)).toThrow();
            verify.hostileArgs(a, (x) => new PlainDate(x, 1, 1));
        });
    });

    c.fn("add", (t) => {
        t.it("clamps month-end boundaries and handles leap years on add/subtract", (a) => {
            // Month-end clamping: Jan 31 + 1 month -> Feb 28 (non-leap) or Feb 29 (leap)
            a.expect(new PlainDate(2023, 1, 31).add(new Duration({ months: 1 })).toString()).toBe("2023-02-28");
            a.expect(new PlainDate(2024, 1, 31).add(new Duration({ months: 1 })).toString()).toBe("2024-02-29");
            // Leap day + 1 year -> Feb 28
            a.expect(new PlainDate(2024, 2, 29).add(new Duration({ years: 1 })).toString()).toBe("2025-02-28");
            // Subtract month-end: Mar 31 - 1 month -> Feb 28/29
            a.expect(new PlainDate(2023, 3, 31).subtract(new Duration({ months: 1 })).toString()).toBe("2023-02-28");
            a.expect(new PlainDate(2024, 3, 31).subtract(new Duration({ months: 1 })).toString()).toBe("2024-02-29");
            // Days added exact
            a.expect(new PlainDate(2024, 2, 28).add(new Duration({ days: 2 })).toString()).toBe("2024-03-01");
            verify.hostileArgs(a, (x) => new PlainDate(2024, 1, 1).add(x));
            verify.hostileArgs(a, (x) => new PlainDate(2024, 1, 1).subtract(x));
        });
    });

    c.fn("until", (t) => {
        t.property(
            "satisfies a.add(a.until(b)) === b",
            { trials: 80, seed: 7101 },
            [plainDateGen, plainDateGen],
            (a, d1, d2) => {
                const diff = d1.until(d2);
                a.expect(d1.add(diff).compare(d2)).toBe(0);
            },
        );
    });

    c.fn("compare", (t) => {
        t.it("satisfies total-order laws via verify.order", (a) => {
            verify.order(a, {
                gen: plainDateGen,
                trials: 80,
                seed: 7102,
                compare: (x, y) => x.compare(y),
            });
            verify.hostileArgs(a, (x) => new PlainDate(2024, 1, 1).compare(x));
            verify.prototypeIntegrity(a, () => {
                new PlainDate(2024, 2, 29).add(new Duration({ days: 1 })).toString();
            });
        });
    });
});

m.fn("parseDate", (t) => {
    t.it("parses strict ISO YYYY-MM-DD and roundtrips with PlainDate.toString", (a) => {
        verify.roundtrip(a, {
            gen: plainDateGen,
            trials: 80,
            seed: 7201,
            encode: (d) => d.toString(),
            decode: (s) => parseDate(s),
            compare: (x, y) => x.compare(y) === 0,
        });
        verify.rejectsAll(a, (bad) => parseDate(bad), [
            "", "2024-2-1", "2023-02-29", "2024-01-32", "2024/01/01", "2024-01-01T00:00:00Z",
        ]);
        verify.hostileArgs(a, (x) => parseDate(x));
    });
});

m.fn("dateFromEpochDay", (t) => {
    t.it("roundtrips with PlainDate.epochDay", (a) => {
        a.expect(dateFromEpochDay(0).toString()).toBe("1970-01-01");
        a.expect(dateFromEpochDay(-1).toString()).toBe("1969-12-31");
        verify.roundtrip(a, {
            gen: gen.int(-100000, 100000),
            trials: 80,
            seed: 7202,
            encode: (n) => dateFromEpochDay(n),
            decode: (d) => d.epochDay,
        });
        verify.hostileArgs(a, (x) => dateFromEpochDay(x));
    });
});

// ============================================================================
// PlainTime & parseTime
// ============================================================================
const plainTimeGen = gen.map(gen.int(0, 86_399_999), (ms) => {
    const h = Math.floor(ms / 3_600_000);
    const rem1 = ms % 3_600_000;
    const mi = Math.floor(rem1 / 60_000);
    const rem2 = rem1 % 60_000;
    const s = Math.floor(rem2 / 1000);
    const mls = rem2 % 1000;
    return new PlainTime(h, mi, s, mls);
});

m.cls("PlainTime", (c) => {
    c.fn("constructor", (t) => {
        t.it("exposes fields, msSinceMidnight, and refuses 24:00", (a) => {
            const midnight = new PlainTime();
            a.expect(midnight.hour).toBe(0);
            a.expect(midnight.minute).toBe(0);
            a.expect(midnight.second).toBe(0);
            a.expect(midnight.millisecond).toBe(0);
            a.expect(midnight.msSinceMidnight).toBe(0);
            a.expect(midnight.toString()).toBe("00:00:00");

            const t1 = new PlainTime(23, 59, 59, 999);
            a.expect(t1.msSinceMidnight).toBe(86_399_999);
            a.expect(t1.toString()).toBe("23:59:59.999");

            a.expect(() => new PlainTime(24, 0, 0, 0)).toThrow();
            a.expect(() => new PlainTime(-1, 0, 0, 0)).toThrow();
            a.expect(() => new PlainTime(0, 60, 0, 0)).toThrow();
            a.expect(() => new PlainTime(0, 0, 60, 0)).toThrow();
            a.expect(() => new PlainTime(0, 0, 0, 1000)).toThrow();
            verify.hostileArgs(a, (x) => new PlainTime(x));
        });
    });

    c.fn("add", (t) => {
        t.it("wraps at midnight, ignores days/weeks, and refuses months", (a) => {
            const late = new PlainTime(23, 30, 0);
            a.expect(late.add(new Duration({ hours: 1 })).toString()).toBe("00:30:00");
            a.expect(new PlainTime(0, 15, 0).subtract(new Duration({ minutes: 30 })).toString()).toBe("23:45:00");
            a.expect(late.add(new Duration({ days: 5, minutes: 10 })).toString()).toBe("23:40:00");
            a.expect(() => late.add(new Duration({ months: 1 }))).toThrow(RangeError);
            verify.hostileArgs(a, (x) => late.add(x));
            verify.hostileArgs(a, (x) => late.subtract(x));
        });
    });

    c.fn("compare", (t) => {
        t.it("satisfies total-order laws via verify.order", (a) => {
            verify.order(a, {
                gen: plainTimeGen,
                trials: 80,
                seed: 7301,
                compare: (x, y) => x.compare(y),
            });
            verify.hostileArgs(a, (x) => new PlainTime(12, 0).compare(x));
        });
    });
});

m.fn("parseTime", (t) => {
    t.it("parses strict HH:MM[:SS[.mmm]], rejects leap second 60, and roundtrips", (a) => {
        a.expect(parseTime("09:30").toString()).toBe("09:30:00");
        a.expect(parseTime("14:05:09.050").millisecond).toBe(50);
        verify.roundtrip(a, {
            gen: plainTimeGen,
            trials: 80,
            seed: 7302,
            encode: (pt) => pt.toString(),
            decode: (s) => parseTime(s),
            compare: (x, y) => x.compare(y) === 0,
        });
        verify.rejectsAll(a, (bad) => parseTime(bad), [
            "", "24:00:00", "23:59:60", "9:30", "12:60", "abc",
        ]);
        verify.hostileArgs(a, (x) => parseTime(x));
    });
});

// ============================================================================
// PlainDateTime & toPlainDateTime
// ============================================================================
const plainDateTimeGen = gen.map(
    gen.tuple(plainDateGen, plainTimeGen),
    ([d, tm]) => toPlainDateTime(d, tm),
);

m.cls("PlainDateTime", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs date+time, converts to PlainDate/PlainTime, and formats ISO 8601", (a) => {
            const dt = new PlainDateTime(2024, 2, 29, 23, 59, 59, 500);
            a.expect(dt.year).toBe(2024);
            a.expect(dt.month).toBe(2);
            a.expect(dt.day).toBe(29);
            a.expect(dt.hour).toBe(23);
            a.expect(dt.minute).toBe(59);
            a.expect(dt.second).toBe(59);
            a.expect(dt.millisecond).toBe(500);
            a.expect(dt.dayOfWeek).toBe(4);
            a.expect(dt.epochDay).toBe(new PlainDate(2024, 2, 29).epochDay);
            a.expect(dt.toString()).toBe("2024-02-29T23:59:59.500");

            const d = dt.toPlainDate();
            const tm = dt.toPlainTime();
            a.expect(d.toString()).toBe("2024-02-29");
            a.expect(tm.toString()).toBe("23:59:59.500");
            a.expect(toPlainDateTime(d, tm).compare(dt)).toBe(0);

            // Milliseconds omitted when zero
            a.expect(new PlainDateTime(2024, 1, 1, 8, 0, 0, 0).toString()).toBe("2024-01-01T08:00:00");
            verify.hostileArgs(a, (x) => new PlainDateTime(x, 1, 1));
        });
    });

    c.fn("add", (t) => {
        t.it("carries time overflow/underflow into calendar date", (a) => {
            const dt = new PlainDateTime(2024, 2, 29, 23, 30, 0);
            a.expect(dt.add(new Duration({ hours: 1 })).toString()).toBe("2024-03-01T00:30:00");
            a.expect(new PlainDateTime(2024, 3, 1, 0, 15, 0).subtract(new Duration({ minutes: 30 })).toString()).toBe("2024-02-29T23:45:00");
            verify.hostileArgs(a, (x) => dt.add(x));
            verify.hostileArgs(a, (x) => dt.subtract(x));
        });
    });

    c.fn("until", (t) => {
        t.property(
            "satisfies a.add(a.until(b)) === b",
            { trials: 80, seed: 7401 },
            [plainDateTimeGen, plainDateTimeGen],
            (a, dt1, dt2) => {
                const diff = dt1.until(dt2);
                a.expect(dt1.add(diff).compare(dt2)).toBe(0);
            },
        );
    });

    c.fn("compare", (t) => {
        t.it("satisfies total-order laws via verify.order", (a) => {
            verify.order(a, {
                gen: plainDateTimeGen,
                trials: 80,
                seed: 7402,
                compare: (x, y) => x.compare(y),
            });
            verify.hostileArgs(a, (x) => new PlainDateTime(2024, 1, 1).compare(x));
        });
    });
});

m.fn("toPlainDateTime", (t) => {
    t.it("joins PlainDate and PlainTime and rejects non-date/non-time args", (a) => {
        const dt = toPlainDateTime(new PlainDate(2025, 6, 15), new PlainTime(10, 20, 30, 40));
        a.expect(dt.toString()).toBe("2025-06-15T10:20:30.040");
        verify.hostileArgs(a, (x) => toPlainDateTime(x, new PlainTime(0, 0)));
        verify.hostileArgs(a, (x) => toPlainDateTime(new PlainDate(2025, 1, 1), x));
    });
});

// ============================================================================
// RRule
// ============================================================================
m.cls("RRule", (c) => {
    c.fn("constructor", (t) => {
        t.it("expands DAILY/WEEKLY/MONTHLY/YEARLY rules and enforces RFC 5545 restrictions", (a) => {
            const start = new Date("2024-01-01T09:00:00Z");
            const r = new RRule({
                freq: "WEEKLY",
                interval: 1,
                count: 4,
                dtstart: start,
                byweekday: ["MO", "WE"],
                wkst: "MO",
            });
            const all = r.all();
            a.expect(all).toHaveLength(4);
            a.expect(all.map((d) => d.toISOString())).toEqual([
                "2024-01-01T09:00:00.000Z",
                "2024-01-03T09:00:00.000Z",
                "2024-01-08T09:00:00.000Z",
                "2024-01-10T09:00:00.000Z",
            ]);

            // count and until are mutually exclusive
            a.expect(() => new RRule({
                freq: "DAILY",
                count: 5,
                until: new Date("2024-02-01T00:00:00Z"),
                dtstart: start,
            })).toThrow(TypeError);

            // Uncounted infinite rule refuses all() without limit
            const inf = new RRule({ freq: "DAILY", dtstart: start });
            a.expect(() => inf.all()).toThrow();
            a.expect(inf.all(3)).toHaveLength(3);

            verify.hostileArgs(a, (x) => new RRule(x));
        });
    });

    c.fn("fromString", (t) => {
        t.it("parses RFC 5545 strings, rejects BYHOUR/BYMINUTE/BYSECOND/BYEASTER, and roundtrips with toString()", (a) => {
            const rule = RRule.fromString("DTSTART:20240115T000000Z\nRRULE:FREQ=MONTHLY;BYMONTHDAY=15;COUNT=3");
            a.expect(rule.all().map((d) => d.toISOString().slice(0, 10))).toEqual([
                "2024-01-15", "2024-02-15", "2024-03-15",
            ]);
            const reparsed = RRule.fromString(rule.toString(), { dtstart: new Date("2024-01-15T00:00:00Z") });
            a.expect(reparsed.all().map((d) => d.getTime())).toEqual(rule.all().map((d) => d.getTime()));

            verify.rejectsAll(a, (s) => RRule.fromString(s), [
                "RRULE:FREQ=DAILY;BYHOUR=9;COUNT=2",
                "RRULE:FREQ=DAILY;BYMINUTE=30;COUNT=2",
                "RRULE:FREQ=DAILY;BYSECOND=0;COUNT=2",
                "RRULE:FREQ=YEARLY;BYEASTER=0;COUNT=2",
                "RRULE:FREQ=DAILY;COUNT=2;UNTIL=20250101T000000Z",
            ]);
            verify.hostileArgs(a, (x) => RRule.fromString(x));
        });
    });

    c.fn("between", (t) => {
        t.it("returns occurrences in [start, end] (inclusive or exclusive) and supports next/prev", (a) => {
            const dtstart = new Date("2024-01-01T00:00:00Z");
            const r = new RRule({ freq: "DAILY", interval: 2, dtstart });
            const s = new Date("2024-01-03T00:00:00Z");
            const e = new Date("2024-01-07T00:00:00Z");

            const inc = r.between(s, e, true);
            a.expect(inc.map((d) => d.toISOString().slice(0, 10))).toEqual([
                "2024-01-03", "2024-01-05", "2024-01-07",
            ]);
            const exc = r.between(s, e, false);
            a.expect(exc.map((d) => d.toISOString().slice(0, 10))).toEqual(["2024-01-05"]);

            // next() is strictly after, prev() is strictly before
            a.expect(r.next(s).toISOString().slice(0, 10)).toBe("2024-01-05");
            a.expect(r.prev(e).toISOString().slice(0, 10)).toBe("2024-01-05");
            a.expect(r.prev(dtstart)).toBeNull();

            // Finite rule next() past last occurrence returns null
            const finite = new RRule({ freq: "DAILY", count: 2, dtstart });
            a.expect(finite.next(new Date("2024-01-10T00:00:00Z"))).toBeNull();

            verify.prototypeIntegrity(a, () => {
                r.between(s, e, true);
                r.next(s);
                r.prev(e);
            });
        });
    });
});

// ============================================================================
// DateParser
// ============================================================================
m.cls("DateParser", (c) => {
    c.fn("constructor", (t) => {
        t.it("exposes locale, dayFirst, parses natural-language dates, and enforces strict options", (a) => {
            const ref = date(2024, 6, 15, 12, 0, 0);
            const en = new DateParser("en-US", { now: ref });
            a.expect(en.locale).toBe("en-US");
            a.expect(en.dayFirst).toBe(false);
            a.expect(en.parse("2024-02-29")).toBe(date(2024, 2, 29, 0, 0, 0));
            a.expect(en.parse("March 15, 2024")).toBe(date(2024, 3, 15, 0, 0, 0));
            a.expect(en.parse("not a date at all xyz")).toBeNull();

            const gb = new DateParser("en-GB", { now: ref });
            a.expect(gb.dayFirst).toBe(true);
            a.expect(gb.parse("01/02/2024")).toBe(date(2024, 2, 1, 0, 0, 0));
            a.expect(en.parse("01/02/2024")).toBe(date(2024, 1, 2, 0, 0, 0));

            a.expect(() => new DateParser("en-US", { badKey: 1 })).toThrow(TypeError);
            verify.hostileArgs(a, (x) => en.parse(x));
            verify.prototypeIntegrity(a, () => {
                en.parse("2024-06-15");
            });
        });
    });
});

m.run();
