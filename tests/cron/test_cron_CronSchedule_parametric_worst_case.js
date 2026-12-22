// covers: contract dyna:cron.CronSchedule -- malformed expressions, range limits, hostile options, impossible and DST schedules
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonStrings, throwingCoercer, returnsOrThrowsError } from "../lib/worstcase.js";
import { CronSchedule, Scheduler, validate, zoneOffset } from "dyna:cron";

const t = suite("cron-worst-case-CronSchedule");

t.test("wrong argument types are TypeError; unknown zones RangeError", (a) => {
    for (const bad of nonStrings()) {
        a.throws(() => new CronSchedule(bad), TypeError, "expression " + typeof bad);
        a.throws(() => validate(bad), TypeError, "validate " + typeof bad);
    }
    for (const o of [{ timeZone: 1 }, { fields: 4 }, { fields: "5" }, { extensions: "yes" }, { dayMatch: "xor" }, { bogus: 1 }]) {
        a.throws(() => new CronSchedule("* * * * *", o), TypeError, JSON.stringify(o));
    }
    for (const tz of ["Nowhere/City", "../../etc/passwd", "UTC\0x", "+25", "+01:60", ""]) {
        a.throws(() => new CronSchedule("* * * * *", { timeZone: tz }), RangeError, JSON.stringify(tz));
        a.throws(() => zoneOffset(tz), RangeError, "zoneOffset " + JSON.stringify(tz));
    }
    a.throws(() => new CronSchedule("* * * * *", { fields: 6 }), undefined, "5 fields when 6 required");
    a.throws(() => new CronSchedule("* * * * * *", { fields: 5 }), undefined, "6 fields when 5 required");
});

t.test("next/prev outside the time range throw RangeError; the edges do not", (a) => {
    const s = new CronSchedule("* * * * *");
    for (const bad of [8.64e15 + 1, -8.64e15 - 1, Infinity, -Infinity, NaN]) {
        a.throws(() => s.next(bad), RangeError, "next " + bad);
        a.throws(() => s.prev(bad), RangeError, "prev " + bad);
    }
    for (const edge of [8.64e15, -8.64e15]) {
        returnsOrThrowsError(a, () => s.next(edge), "next " + edge);
        returnsOrThrowsError(a, () => s.prev(edge), "prev " + edge);
    }
});

t.test("impossible dates and @reboot yield null", (a) => {
    for (const e of ["0 0 30 2 *", "0 0 31 4,6,9,11 *", "0 0 31 2 *", "@reboot"]) {
        const s = new CronSchedule(e);
        a.eq(s.next(0), null, e + " next");
        a.eq(s.prev(0), null, e + " prev");
    }
    a.eq(new CronSchedule("@reboot").reboot, true);
    const leap = new CronSchedule("0 0 29 2 *");
    a.eq(leap.next(Date.UTC(2097, 0, 1)), Date.UTC(2104, 1, 29), "2100 is not a leap year");
});

t.test("between refuses more than its limit and bad limits", (a) => {
    const s = new CronSchedule("* * * * * *");
    a.throws(() => s.between(0, 1e9), RangeError, "default limit");
    a.eq(s.between(0, 10000 * 1000).length, 10000);
    a.throws(() => s.between(0, 10001 * 1000), RangeError);
    for (const lim of [-1, 1e6 + 1, 2 ** 32, NaN]) a.throws(() => s.between(0, 1000, lim), undefined, "limit " + lim);
    a.deep(s.between(5000, 5000), []);
    returnsOrThrowsError(a, () => s.between(10000, 0), "end before start");
});

t.test("DST: every daily local time fires exactly once per calendar day across transitions", (a) => {
    for (const tz of ["America/New_York", "Europe/London", "Australia/Lord_Howe", "America/Havana"]) {
        for (let h = 0; h < 4; h++) for (const m of [0, 15, 30, 59]) {
            const s = new CronSchedule(`${m} ${h} * * *`, { timeZone: tz });
            const fires = s.between(Date.UTC(2023, 0, 1, 12), Date.UTC(2025, 0, 1, 12));
            const days = new Set(fires.map((f) => new Date(f + zoneOffset(tz, f) * 1000).toISOString().slice(0, 10)));
            a.ok(fires.length >= 730 && fires.length <= 732, tz + " " + h + ":" + m + " fired " + fires.length);
            a.eq(days.size, fires.length, tz + " " + h + ":" + m + " fired twice on a day");
        }
    }
});

t.test("throwing hooks in arguments propagate", (a) => {
    const marker = new Error("marker"), s = new CronSchedule("* * * * *");
    for (const [name, f] of [["next", () => s.next(throwingCoercer(marker))], ["matches", () => s.matches(throwingCoercer(marker))],
        ["between", () => s.between(0, throwingCoercer(marker))], ["opts", () => new CronSchedule("* * * * *", { get timeZone() { throw marker; } })]]) {
        let caught;
        try { f(); } catch (e) { caught = e; }
        a.ok(caught === marker || caught instanceof TypeError, name + ": " + String(caught));
    }
});

await t.run();
