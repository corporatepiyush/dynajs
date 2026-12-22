// covers: contract dyna:cron.* -- function-level spec for CronSchedule, validate, zoneOffset, and Scheduler
import { CronSchedule, Scheduler, validate, zoneOffset } from "dyna:cron";
import { describeModule, gen, verify } from "dyna:test";

const m = describeModule("dyna:cron");

// ============================================================================
// validate and zoneOffset
// ============================================================================
m.fn("validate", (t) => {
    t.it("returns null for valid expressions and error messages for invalid syntax or zones", (a) => {
        a.expect(validate("*/5 * * * *")).toBeNull();
        a.expect(validate("0 30 9 * * MON-FRI", { fields: 6 })).toBeNull();
        a.expect(validate("@daily")).toBeNull();
        a.expect(validate("0 0 L * ?", { extensions: true })).toBeNull();
        a.expect(validate("0 0 * * *", { timeZone: "+05:30" })).toBeNull();

        a.expect(typeof validate("not a cron")).toBe("string");
        a.expect(typeof validate("60 * * * *")).toBe("string");
        a.expect(typeof validate("0 0 L * ?", { extensions: false })).toBe("string");
        a.expect(typeof validate("0 * * * *", { fields: 6 })).toBe("string");
        a.expect(typeof validate("0 * * * *", { timeZone: "No/Such_Zone" })).toBe("string");

        a.throws(() => validate(123), TypeError);
        a.throws(() => validate("* * * * *", { bogus: true }), TypeError);
    });
});

m.fn("zoneOffset", (t) => {
    t.it("returns UTC offset in seconds for UTC, fixed offsets, and IANA DST transitions", (a) => {
        const winter = Date.UTC(2024, 0, 15, 12, 0, 0);
        const summer = Date.UTC(2024, 6, 15, 12, 0, 0);

        a.expect(zoneOffset("UTC", winter)).toBe(0);
        a.expect(zoneOffset("+05:30", winter)).toBe(19800);
        a.expect(zoneOffset("-0400", winter)).toBe(-14400);
        a.expect(zoneOffset("+02", winter)).toBe(7200);
        a.expect(zoneOffset("America/New_York", winter)).toBe(-18000);
        a.expect(zoneOffset("America/New_York", summer)).toBe(-14400);
        a.expect(typeof zoneOffset("local")).toBe("number");

        a.throws(() => zoneOffset("Mars/Olympus", winter), RangeError);
        a.throws(() => zoneOffset("UTC", NaN), RangeError);
    });
});

// ============================================================================
// CronSchedule
// ============================================================================
m.cls("CronSchedule", (c) => {
    c.fn("constructor", (t) => {
        t.it("parses 5-field, 6-field, aliases, dayMatch modes, and Quartz extensions", (a) => {
            const s5 = new CronSchedule("15 10 * * MON-FRI");
            a.expect(s5.expression).toBe("15 10 * * MON-FRI");
            a.expect(s5.timeZone).toBe("UTC");
            a.expect(s5.hasSeconds).toBe(false);
            a.expect(s5.reboot).toBe(false);

            const s6 = new CronSchedule("30 15 10 * JAN-DEC SUN", { fields: 6, timeZone: "+01:00" });
            a.expect(s6.hasSeconds).toBe(true);
            a.expect(s6.timeZone).toBe("+01:00");

            const reb = new CronSchedule("@reboot");
            a.expect(reb.reboot).toBe(true);
            a.expect(reb.next(Date.UTC(2025, 0, 1))).toBeNull();
            a.expect(reb.prev(Date.UTC(2025, 0, 1))).toBeNull();
            a.expect(reb.matches(Date.UTC(2025, 0, 1))).toBe(false);

            // Standard aliases
            for (const alias of ["@yearly", "@annually", "@monthly", "@weekly", "@daily", "@midnight", "@hourly"]) {
                const sc = new CronSchedule(alias);
                a.expect(sc.reboot).toBe(false);
                a.expect(sc.next(Date.UTC(2025, 0, 1, 0, 0, 0))).toBeGreaterThan(Date.UTC(2025, 0, 1, 0, 0, 0));
            }

            // dayMatch "or" (Vixie default) vs "and"
            const base = Date.UTC(2025, 0, 1, 0, 0, 0);
            const sOr = new CronSchedule("0 0 15 * 1", { dayMatch: "or" });
            const sAnd = new CronSchedule("0 0 15 * 1", { dayMatch: "and" });
            const nextOr = sOr.next(base);
            const nextAnd = sAnd.next(base);
            // 2025-01-06 is Monday (matches OR); next Monday the 15th is 2025-09-15 (matches AND)
            a.expect(nextOr).toBe(Date.UTC(2025, 0, 6, 0, 0, 0));
            a.expect(nextAnd).toBe(Date.UTC(2025, 8, 15, 0, 0, 0));

            // Quartz extensions: L, L-n, LW, nW, nL, n#k, ?
            const lastDay = new CronSchedule("0 0 L * ?", { extensions: true });
            a.expect(lastDay.next(Date.UTC(2024, 1, 1))).toBe(Date.UTC(2024, 1, 29, 0, 0, 0));
            const thirdFri = new CronSchedule("0 9 ? * 5#3", { extensions: true });
            a.expect(thirdFri.next(Date.UTC(2025, 0, 1))).toBe(Date.UTC(2025, 0, 17, 9, 0, 0));
            const lastFri = new CronSchedule("0 17 ? * 5L", { extensions: true });
            a.expect(lastFri.next(Date.UTC(2025, 0, 1))).toBe(Date.UTC(2025, 0, 31, 17, 0, 0));

            // Invalid expressions and options
            a.throws(() => new CronSchedule(""), SyntaxError);
            a.throws(() => new CronSchedule("* * *"), SyntaxError);
            a.throws(() => new CronSchedule("0 0 L * ?"), SyntaxError);
            a.throws(() => new CronSchedule("* * * * *", { fields: 6 }), SyntaxError);
            a.throws(() => new CronSchedule("* * * * *", { timeZone: "Invalid/Zone" }), RangeError);
            a.throws(() => new CronSchedule("* * * * *", { unknownOpt: 1 }), TypeError);
        });
    });

    c.fn("next", (t) => {
        t.it("computes next-N and prev-N with strict symmetry, leap years, and impossible dates", (a) => {
            const sched = new CronSchedule("*/15 8-10 * * *");
            let cursor = Date.UTC(2025, 5, 1, 0, 0, 0);
            const fires = [];
            for (let i = 0; i < 20; i++) {
                const nxt = sched.next(cursor);
                a.expect(nxt).toBeGreaterThan(cursor);
                a.expect(sched.matches(nxt)).toBe(true);
                a.expect(sched.matches(nxt + 1000)).toBe(false);
                fires.push(nxt);
                cursor = nxt;
            }

            // Walk backwards with prev() and verify exact reverse sequence
            let back = fires[fires.length - 1] + 1;
            const rev = [];
            for (let i = 0; i < fires.length; i++) {
                const p = sched.prev(back);
                rev.push(p);
                back = p;
            }
            rev.reverse();
            a.expect(rev).toEqual(fires);

            // Leap year Feb 29
            const leap = new CronSchedule("0 0 29 2 *");
            const f2024 = leap.next(Date.UTC(2023, 0, 1));
            const f2028 = leap.next(f2024);
            const f2032 = leap.next(f2028);
            a.expect(f2024).toBe(Date.UTC(2024, 1, 29, 0, 0, 0));
            a.expect(f2028).toBe(Date.UTC(2028, 1, 29, 0, 0, 0));
            a.expect(f2032).toBe(Date.UTC(2032, 1, 29, 0, 0, 0));
            a.expect(leap.prev(f2028)).toBe(f2024);

            // Impossible date Feb 30 -> null
            const feb30 = new CronSchedule("0 0 30 2 *");
            a.expect(feb30.next(Date.UTC(2025, 0, 1))).toBeNull();
            a.expect(feb30.prev(Date.UTC(2025, 0, 1))).toBeNull();

            // Out-of-range timestamps
            a.throws(() => sched.next(NaN), RangeError);
            a.throws(() => sched.next(9e15), RangeError);
            a.throws(() => sched.prev(-9e15), RangeError);
        });

        t.it("handles DST spring-forward gap and fall-back overlap per spec", (a) => {
            // America/New_York spring forward: 2024-03-10 02:00 EST -> 03:00 EDT (07:00 UTC)
            const gapSched = new CronSchedule("30 2 10 3 *", { timeZone: "America/New_York" });
            const gapFire = gapSched.next(Date.UTC(2024, 2, 10, 0, 0, 0));
            // Fires once at first instant after the gap: 03:00 EDT == 07:00:00 UTC
            a.expect(gapFire).toBe(Date.UTC(2024, 2, 10, 7, 0, 0));
            a.expect(gapSched.matches(gapFire)).toBe(true);

            // America/New_York fall back: 2024-11-03 01:30 occurs at 05:30 UTC (EDT) and 06:30 UTC (EST)
            const overlapSched = new CronSchedule("30 1 3 11 *", { timeZone: "America/New_York" });
            const firstOcc = overlapSched.next(Date.UTC(2024, 10, 3, 0, 0, 0));
            a.expect(firstOcc).toBe(Date.UTC(2024, 10, 3, 5, 30, 0));
            // Must NOT fire a second time at 06:30 UTC on the same day
            const nextOcc = overlapSched.next(firstOcc);
            a.expect(nextOcc).toBe(Date.UTC(2025, 10, 3, 6, 30, 0));
        });
    });

    c.fn("between", (t) => {
        t.it("returns ascending fires in (startMs, endMs] and enforces limit", (a) => {
            const sched = new CronSchedule("0 * * * *");
            const start = Date.UTC(2025, 0, 1, 0, 0, 0);
            const end = Date.UTC(2025, 0, 1, 4, 0, 0);
            const list = sched.between(start, end);
            a.expect(list).toEqual([
                Date.UTC(2025, 0, 1, 1, 0, 0),
                Date.UTC(2025, 0, 1, 2, 0, 0),
                Date.UTC(2025, 0, 1, 3, 0, 0),
                Date.UTC(2025, 0, 1, 4, 0, 0),
            ]);
            a.expect(sched.between(end, start)).toEqual([]);
            a.throws(() => sched.between(start, end, 2), RangeError);
        });
    });

    c.fn("order", (t) => {
        t.property("preserves monotonicity and prev(next(t)) consistency across random timestamps",
            { seed: 20261216, trials: 40 },
            [gen.int(0, 50000), gen.int(0, 50000)],
            (a, s1, s2) => {
                const sched = new CronSchedule("*/7 * * * *");
                const base = Date.UTC(2025, 0, 1, 0, 0, 0);
                const lo = base + Math.min(s1, s2) * 1000;
                const hi = base + Math.max(s1, s2) * 1000;
                const nLo = sched.next(lo);
                const nHi = sched.next(hi);
                a.expect(nLo).toBeLessThanOrEqual(nHi);
                a.expect(sched.matches(nLo)).toBe(true);
                a.expect(sched.prev(nLo + 1000)).toBe(nLo);
            }
        );
    });
});

// ============================================================================
// Scheduler
// ============================================================================
m.cls("Scheduler", (c) => {
    c.fn("lifecycle", (t) => {
        t.it("adds, inspects jobs(), starts @reboot, runs runNow(), removes, handles errors, and stops cleanly", async (a) => {
            let fakeNow = Date.UTC(2025, 0, 1, 12, 0, 0);
            const errors = [];
            const rebootCalls = [];
            const ac = new AbortController();

            const sched = new Scheduler({
                now: () => fakeNow,
                overlap: "skip",
                catchUp: "skip",
                misfireGraceMs: 60000,
                maxCatchUp: 10,
                maxQueue: 10,
                maxParallel: 4,
                jitterMs: 0,
                signal: ac.signal,
                onError: (err, info) => errors.push({ msg: String(err), info }),
            });

            try {
                a.expect(sched.size).toBe(0);
                a.expect(sched.running).toBe(0);
                a.expect(sched.started).toBe(false);

                const customCron = new CronSchedule("0 * * * *");
                sched
                    .add("hourly", customCron, (ctx) => {
                        return { name: ctx.name, scheduledAt: ctx.scheduledAt, aborted: ctx.signal.aborted };
                    })
                    .add("boot", "@reboot", (ctx) => {
                        rebootCalls.push(ctx.name);
                        return "booted";
                    })
                    .add("failing", "0 0 1 1 *", () => {
                        throw new Error("boom");
                    });

                a.expect(sched.size).toBe(3);

                // Duplicate name or CronOptions beside CronSchedule throws TypeError
                a.throws(() => sched.add("hourly", "* * * * *", () => {}), TypeError);
                a.throws(() => sched.add("bad", customCron, () => {}, { timeZone: "UTC" }), TypeError);
                a.throws(() => sched.add("", "* * * * *", () => {}), TypeError);

                const infosBefore = sched.jobs();
                a.expect(infosBefore.length).toBe(3);
                const hourlyBefore = infosBefore.find((j) => j.name === "hourly");
                a.expect(hourlyBefore.next).toBeNull();
                a.expect(hourlyBefore.runs).toBe(0);

                // runNow executes immediately and returns value or rejects with job error
                const res = await sched.runNow("hourly");
                a.expect(res.name).toBe("hourly");
                a.expect(res.aborted).toBe(false);
                await a.rejects(() => sched.runNow("failing"), /boom/);
                await a.rejects(() => sched.runNow("missing"), TypeError);

                // start() is idempotent, schedules next fire, and runs @reboot once
                sched.start();
                a.expect(sched.started).toBe(true);
                const hourlyStarted = sched.jobs().find((j) => j.name === "hourly");
                a.expect(hourlyStarted.next).toBe(Date.UTC(2025, 0, 1, 13, 0, 0));
                sched.start();
                await sched.stop();
                a.expect(sched.started).toBe(false);
                a.expect(rebootCalls).toEqual(["boot"]);

                // remove() returns true once, then false
                a.expect(sched.remove("failing")).toBe(true);
                a.expect(sched.remove("failing")).toBe(false);
                a.expect(sched.size).toBe(2);

                // Pre-aborted signal makes start() throw TypeError
                ac.abort();
                a.throws(() => sched.start(), TypeError);
            } finally {
                await sched.stop({ abort: true });
            }
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile arguments and preserves prototype integrity", (a) => {
            verify.hostileArgs(a, (x) => new CronSchedule(x));
            verify.hostileArgs(a, (x) => new CronSchedule("* * * * *", x));
            verify.hostileArgs(a, (x) => new Scheduler(x));
            verify.prototypeIntegrity(a, () => {
                const s = new CronSchedule("0 0 * * *");
                const t0 = Date.UTC(2025, 0, 1);
                const t1 = s.next(t0);
                a.expect(s.matches(t1)).toBe(true);
                a.expect(validate("0 0 * * *")).toBeNull();
                a.expect(zoneOffset("UTC", t0)).toBe(0);
            });
        });
    });
});

m.run();
