// covers: contract dyna:cron.Scheduler -- Scheduler registration, runNow, @reboot, remove and stop over many jobs
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { Scheduler } from "dyna:cron";

const t = suite("cron-scheduler-parametric-Scheduler");

t.test("add, remove, size and duplicate names over random sequences", (a) => {
    const s = new Scheduler(), live = new Set();
    for (const [name, add] of inputs("cron/scheduler_ops", sanScale(3000, 600), (rng) => ["j" + rng.int(40), rng.bool()])) {
        if (add) {
            if (live.has(name)) a.throws(() => s.add(name, "0 0 1 1 *", () => {}), TypeError, "duplicate " + name);
            else { a.ok(s.add(name, "0 0 1 1 *", () => {}) === s); live.add(name); }
        } else a.eq(s.remove(name), live.delete(name), "remove " + name);
        a.eq(s.size, live.size);
    }
    a.deep(s.jobs().map((j) => j.name).sort(), [...live].sort());
});

t.test("runNow resolves with the job's value or rejects with its error", async (a) => {
    const s = new Scheduler();
    const n = sanScale(200, 50);
    for (let i = 0; i < n; i++) s.add("ok" + i, "0 0 1 1 *", async () => i).add("bad" + i, "0 0 1 1 *", () => { throw new RangeError("boom" + i); });
    for (let i = 0; i < n; i++) {
        a.eq(await s.runNow("ok" + i), i);
        await a.rejects(() => s.runNow("bad" + i), RangeError);
    }
    await a.rejects(() => s.runNow("missing"));
    a.eq(s.running, 0);
});

t.test("@reboot runs once per start and stop resolves", async (a) => {
    let runs = 0;
    const s = new Scheduler();
    s.add("boot", "@reboot", () => { runs++; });
    for (let i = 1; i <= 5; i++) {
        s.start(); s.start();
        a.eq(s.started, true);
        await s.stop();
        a.eq(s.started, false);
        a.eq(runs, i);
    }
});

t.test("bad names, functions and schedules are TypeError", (a) => {
    const s = new Scheduler();
    for (const [name, sch, fn] of [["", "* * * * *", () => {}], ["x".repeat(257), "* * * * *", () => {}], ["n", "* * *", () => {}], ["n", "61 * * * *", () => {}], ["n", "* * * * *", 1]]) {
        a.throws(() => s.add(name, sch, fn), sch === "* * *" || sch === "61 * * * *" ? SyntaxError : TypeError, JSON.stringify([name.slice(0, 8), sch]));
    }
    a.eq(s.size, 0);
});

await t.run();
