// covers: contract dyna:jobqueue.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { JobQueue } from "dyna:jobqueue";

const t = suite("jobqueue-parametric");
const tr = createTracker("jobqueue");

t.test("JobQueue add, lease, complete, extend, fail, retry, dead, purge, get, remove, counts, dedup key, priority", async (a) => {
    const q = new JobQueue(":memory:", {
        queue: "main",
        maxAttempts: 2,
        backoffMs: 1,
        backoffMaxMs: 50,
        jitter: 0,
        leaseMs: 5000,
    });
    a.eq(q.closed, false);

    const a1 = await q.add("low", { priority: 1, key: "k1" });
    a.eq(a1.added, true);
    const aDup = await q.add("dup", { key: "k1" });
    a.eq(aDup.added, false);
    a.eq(aDup.id, a1.id);

    const a2 = await q.add(new Uint8Array([10, 20, 30]), { priority: 10 });
    const aDel = await q.add("delayed", { delayMs: 60000 });

    const info1 = await q.get(a1.id);
    a.eq(info1.state, "waiting");
    a.eq(info1.payload, "low");
    a.eq(info1.key, "k1");
    a.eq((await q.get(aDel.id)).state, "delayed");

    const cnts = await q.counts();
    a.eq(cnts.waiting, 2);
    a.eq(cnts.delayed, 1);
    a.eq(cnts.active, 0);
    a.eq(cnts.dead, 0);

    const leased = await q.lease({ max: 1 });
    a.eq(leased.length, 1);
    a.ok(leased[0].payload instanceof Uint8Array && leased[0].payload.length === 3, "higher priority leased first");
    a.eq(await q.extend(leased[0].id, leased[0].token, 10000), true);
    a.eq(await q.extend(leased[0].id, leased[0].token + 999), false);
    a.eq(await q.complete(leased[0].id, leased[0].token), true);
    a.eq(await q.complete(leased[0].id, leased[0].token), false);
    a.eq(await q.get(leased[0].id), null);

    const [j1] = await q.lease({ max: 1 });
    a.eq(j1.id, a1.id);
    a.eq(await q.fail(j1.id, j1.token, "err1", { retry: true, delayMs: 0 }), "retry");
    const [j1b] = await q.lease({ max: 1 });
    a.eq(j1b.attempts, 2);
    a.eq(await q.fail(j1b.id, j1b.token, "err2"), "dead");

    const deadList = await q.dead({ limit: 10 });
    a.eq(deadList.length, 1);
    a.eq(deadList[0].id, a1.id);
    a.eq(deadList[0].error, "err2");

    a.eq(await q.retry(a1.id), true);
    a.eq(await q.retry(999999), false);
    const [j1c] = await q.lease({ max: 1 });
    a.eq(await q.fail(j1c.id, j1c.token, "dead-again", { retry: false }), "dead");
    a.eq(await q.purge({ olderThanMs: 0 }), 1);

    a.eq(await q.remove(aDel.id), true);
    a.eq(await q.remove(aDel.id), false);

    const rep = await q.repeat("every-sec", "@every 500ms", "tick", { priority: 2 });
    a.ok(typeof rep.next === "number");
    a.eq(await q.unrepeat("every-sec"), true);
    a.eq(await q.unrepeat("every-sec"), false);

    await q.close();
    a.eq(q.closed, true);
    await q[Symbol.asyncDispose]();
    tr.hitN("roundtrip", 26, "JobQueue.core");
});

t.test("JobQueue.process worker, error validation, and randomized enqueue/lease/complete sweep", async (a) => {
    const q = new JobQueue(":memory:", { backoffMs: 1, jitter: 0 });
    const processed = [];
    for (let i = 0; i < 10; i++) await q.add("job-" + i);

    const worker = q.process(async (job) => {
        processed.push(job.payload);
    }, { concurrency: 3, pollMs: 5, rate: { tokensPerSec: 1000, burst: 20 } });
    a.eq(worker.stopped, false);

    const deadline = Date.now() + 2000;
    while (processed.length < 10 && Date.now() < deadline) {
        await new Promise((r) => setTimeout(r, 5));
    }
    await worker.stop();
    a.eq(worker.stopped, true);
    a.eq(worker.active, 0);
    a.eq(processed.length, 10);
    tr.hitN("roundtrip", 10, "JobQueue.process");

    const rng = makeRng(4601);
    const iters = sanScale(240, 80);
    for (let i = 0; i < iters; i++) {
        const pay = rng.bool() ? rng.ascii(rng.range(0, 24)) : rng.bytes(rng.range(1, 24));
        const prio = rng.range(-10, 10);
        const added = await q.add(pay, { priority: prio });
        a.eq(added.added, true);
        const [job] = await q.lease({ max: 1 });
        a.eq(job.id, added.id);
        a.eq(job.priority, prio);
        a.eq(await q.complete(job.id, job.token), true);
        tr.hitN("random", 2, "JobQueue.sweep");
    }

    a.throws(() => new JobQueue(":memory:", { maxAttempts: 0 }), RangeError);
    a.throws(() => new JobQueue(":memory:", { bogus: 1 }), TypeError);
    a.throws(() => q.add("x", { delayMs: -1 }), RangeError);
    a.throws(() => q.add("x", { key: "repeat:bad" }), RangeError);
    a.throws(() => q.lease({ max: 0 }), RangeError);
    await q.close();
    a.throws(() => q.add("after-close"), TypeError);
    tr.hitN("error", 6, "JobQueue.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
