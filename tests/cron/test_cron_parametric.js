// covers: contract dyna:cron.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { CronSchedule, validate, zoneOffset, Scheduler } from "dyna:cron";

const t = suite("cron-parametric");
const tr = createTracker("cron");

t.test("CronSchedule, validate, zoneOffset: 5/6 fields, aliases, Quartz extensions, timezones, next/prev/matches/between", (a) => {
    const baseMs = Date.UTC(2026, 0, 1, 0, 0, 0);

    const hourly = new CronSchedule("0 * * * *", { timeZone: "UTC", fields: 5 });
    a.eq(hourly.expression, "0 * * * *");
    a.eq(hourly.timeZone, "UTC");
    a.eq(hourly.hasSeconds, false);
    a.eq(hourly.reboot, false);
    a.eq(hourly.matches(baseMs), true);
    a.eq(hourly.matches(baseMs + 60000), false);
    a.eq(hourly.next(baseMs), baseMs + 3600000);
    a.eq(hourly.prev(baseMs), baseMs - 3600000);
    const bet = hourly.between(baseMs, baseMs + 5 * 3600000);
    a.eq(bet.length, 5);
    for (let i = 0; i < 5; i++) a.eq(bet[i], baseMs + (i + 1) * 3600000);

    const sixField = new CronSchedule("*/15 * * * * *", { fields: 6 });
    a.eq(sixField.hasSeconds, true);
    a.eq(sixField.next(baseMs), baseMs + 15000);

    const reboot = new CronSchedule("@reboot");
    a.eq(reboot.reboot, true);
    a.eq(reboot.next(baseMs), null);
    a.eq(reboot.prev(baseMs), null);
    a.eq(reboot.matches(baseMs), false);

    for (const alias of ["@yearly", "@annually", "@monthly", "@weekly", "@daily", "@midnight", "@hourly"]) {
        const s = new CronSchedule(alias);
        const nxt = s.next(baseMs);
        a.ok(typeof nxt === "number" && nxt > baseMs);
        a.eq(s.matches(nxt), true);
        a.eq(s.prev(nxt + 1), nxt);
        tr.hit("edge", `alias.${alias}`);
    }

    const qtz = new CronSchedule("0 0 L * ?", { extensions: true });
    const qNxt = qtz.next(Date.UTC(2026, 0, 1, 0, 0, 0));
    a.eq(new Date(qNxt).getUTCDate(), 31);
    a.throws(() => new CronSchedule("0 0 L * ?"), SyntaxError);

    const andMode = new CronSchedule("0 0 13 * 5", { dayMatch: "and" });
    const fri13 = andMode.next(Date.UTC(2026, 0, 1, 0, 0, 0));
    const d13 = new Date(fri13);
    a.eq(d13.getUTCDate(), 13);
    a.eq(d13.getUTCDay(), 5);

    a.eq(zoneOffset("UTC", baseMs), 0);
    a.eq(zoneOffset("+05:30", baseMs), 5 * 3600 + 1800);
    a.eq(zoneOffset("-0400", baseMs), -4 * 3600);
    a.throws(() => zoneOffset("Mars/Olympus_Mons", baseMs), RangeError);

    a.eq(validate("*/5 * * * *"), null);
    a.eq(typeof validate("99 * * * *"), "string");
    a.eq(typeof validate("* * * * *", { timeZone: "No/Such_Zone" }), "string");
    a.throws(() => validate(123), TypeError);
    a.throws(() => hourly.next(Infinity), RangeError);
    a.throws(() => hourly.between(baseMs, baseMs + 100 * 3600000, 10), RangeError);
    tr.hitN("edge", 20, "CronSchedule");

    const rng = makeRng(3001);
    const iters = sanScale(160, 60);
    for (let i = 0; i < iters; i++) {
        const minStep = rng.pick([1, 2, 3, 5, 6, 10, 15, 20, 30]);
        const hr = rng.bool() ? "*" : String(rng.int(24));
        const expr = `*/${minStep} ${hr} * * *`;
        const sch = new CronSchedule(expr, { timeZone: rng.pick(["UTC", "+02:00", "-05:00"]) });
        const start = baseMs + rng.int(86400 * 30) * 1000;
        const n1 = sch.next(start);
        a.ok(n1 !== null && n1 > start);
        a.eq(sch.matches(n1), true);
        a.eq(sch.prev(n1 + 1), n1);
        const n2 = sch.next(n1);
        a.ok(n2 > n1);
        a.eq(sch.prev(n2), n1, "prev(next(n1)) === n1");
        tr.hitN("random", 3, "CronSchedule.nextPrev");
    }
});

t.test("Scheduler lifecycle: add, remove, jobs, start, @reboot, runNow, onError, stop, AbortSignal", async (a) => {
    const errors = [];
    const ran = [];
    let clock = Date.UTC(2026, 0, 1, 0, 0, 0);
    const ac = new AbortController();

    const sched = new Scheduler({
        now: () => clock,
        onError(err, info) { errors.push([String(err), info.name]); },
        signal: ac.signal,
        overlap: "skip",
        catchUp: "skip",
    });
    a.eq(sched.size, 0);
    a.eq(sched.running, 0);
    a.eq(sched.started, false);

    a.eq(sched.add("boot", "@reboot", (ctx) => {
        ran.push(["boot", ctx.name, ctx.scheduledAt]);
        return "boot-ok";
    }), sched);
    sched.add("tick", "0 * * * *", (ctx) => {
        ran.push(["tick", ctx.name]);
        return 42;
    });
    sched.add("failer", new CronSchedule("0 0 * * *"), () => {
        throw new Error("boom");
    });
    a.eq(sched.size, 3);
    a.throws(() => sched.add("tick", "* * * * *", () => {}), TypeError);
    a.throws(() => sched.add("bad", new CronSchedule("* * * * *"), () => {}, { timeZone: "UTC" }), TypeError);

    a.eq(sched.start(), sched);
    a.eq(sched.started, true);
    const infos = sched.jobs();
    a.eq(infos.length, 3);
    const tickInfo = infos.find((j) => j.name === "tick");
    a.eq(tickInfo.next, clock + 3600000);
    const res = await sched.runNow("tick");
    a.eq(res, 42);
    await a.rejects(() => sched.runNow("failer"), Error);
    await a.rejects(() => sched.runNow("missing"), Error);

    a.eq(sched.remove("failer"), true);
    a.eq(sched.remove("failer"), false);
    a.eq(sched.size, 2);

    await sched.stop({ abort: true });
    a.eq(sched.started, false);
    a.ok(ran.some((r) => r[0] === "boot"));
    a.ok(ran.some((r) => r[0] === "tick"));

    const aborted = new AbortController();
    aborted.abort();
    const sAb = new Scheduler({ signal: aborted.signal });
    a.throws(() => sAb.start(), TypeError);
    tr.hitN("edge", 14, "Scheduler");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
