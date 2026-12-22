// covers: contract dyna:jobqueue.* -- function-level spec for JobQueue, JobWorker, stateMachine, and adversarial checks
import { JobQueue } from "dyna:jobqueue";
import { Path, makeTempDir, removeAll } from "dyna:file";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:jobqueue");

let rootDir = null;
let dbSeq = 0;

function nextDbPath(prefix = "jq") {
    return `${rootDir}/${prefix}_${++dbSeq}.sqlite`;
}

m.beforeAll(() => {
    rootDir = makeTempDir("dyna-jobqueue-spec-");
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

// ============================================================================
// JobQueue
// ============================================================================
m.cls("JobQueue", (c) => {
    c.fn("constructor", (t) => {
        t.it("opens with string or Path, validates all JobQueueOptions, and supports close/dispose/Symbol.dispose", async (a) => {
            const p1 = nextDbPath("ctor");
            const q1 = new JobQueue(new Path(p1), {
                queue: "emails",
                maxAttempts: 3,
                backoffMs: 100,
                backoffMaxMs: 5000,
                jitter: 0.25,
                leaseMs: 10000,
                busyTimeoutMs: 2000,
                durable: false,
            });
            a.expect(q1.closed).toBe(false);
            await q1.add("welcome");
            await q1.close();
            a.expect(q1.closed).toBe(true);
            // Idempotent close
            await q1.close();
            a.throws(() => q1.add("after-close"), TypeError);

            // await using drains through close(): a queued add finishes before the queue is closed
            a.expect(typeof JobQueue.prototype[Symbol.asyncDispose]).toBe("function");
            let aq;
            let pendingAdd;
            {
                await using q3 = new JobQueue(":memory:");
                aq = q3;
                pendingAdd = q3.add("drained");
            }
            a.expect(aq.closed).toBe(true);
            a.expect((await pendingAdd).added).toBe(true);
            a.expect(await aq[Symbol.asyncDispose]()).toBe(undefined);

            // Explicit dispose() and Symbol.dispose
            const qDisp = new JobQueue(":memory:");
            a.expect(qDisp.closed).toBe(false);
            qDisp.dispose();
            a.expect(qDisp.closed).toBe(true);

            let refQ;
            {
                using q2 = new JobQueue(":memory:");
                refQ = q2;
                a.expect(q2.closed).toBe(false);
                await q2.counts();
            }
            a.expect(refQ.closed).toBe(true);

            // Strict option and range validation
            a.throws(() => new JobQueue(":memory:", { unknownOpt: 1 }), TypeError);
            a.throws(() => new JobQueue(":memory:", { maxAttempts: 0 }), RangeError);
            a.throws(() => new JobQueue(":memory:", { jitter: 1.5 }), RangeError);
            a.throws(() => new JobQueue(":memory:", { queue: "" }), RangeError);
        });
    });

    c.fn("add", (t) => {
        t.it("enqueues string and binary payloads, enforces priority/FIFO order, delayMs, and idempotency key", async (a) => {
            const q = new JobQueue(":memory:");
            try {
                const r1 = await q.add("low", { priority: 1 });
                const r2 = await q.add("high-first", { priority: 10 });
                const r3 = await q.add("high-second", { priority: 10 });
                const bin = new Uint8Array([0, 1, 2, 255]);
                const rBin = await q.add(bin, { priority: 5 });
                const rDelayed = await q.add("later", { delayMs: 60000, priority: 100 });

                a.expect(r1.added).toBe(true);
                a.expect(rDelayed.added).toBe(true);

                // Idempotency key deduplicates until completed/removed
                const k1 = await q.add("once", { key: "idem-1", maxAttempts: 2 });
                const k2 = await q.add("twice", { key: "idem-1" });
                a.expect(k1.added).toBe(true);
                a.expect(k2.added).toBe(false);
                a.expect(k2.id).toBe(k1.id);

                // Reserved repeat: prefix rejected
                a.throws(() => q.add("bad", { key: "repeat:foo" }), RangeError);

                const leased = await q.lease({ max: 10 });
                a.expect(leased.map((j) => j.id)).toEqual([r2.id, r3.id, rBin.id, r1.id, k1.id]);
                a.expect(Array.from(leased[2].payload)).toEqual([0, 1, 2, 255]);
                a.expect(leased[4].key).toBe("idem-1");
                a.expect(leased[4].maxAttempts).toBe(2);

                const delayedInfo = await q.get(rDelayed.id);
                a.expect(delayedInfo.state).toBe("delayed");
            } finally {
                await q.close();
            }
        });
    });

    c.fn("lease", (t) => {
        t.it("leases exclusively, extends leaseUntil, completes, and rejects stale tokens", async (a) => {
            const q = new JobQueue(":memory:", { leaseMs: 10000 });
            try {
                const { id } = await q.add("task-1");
                const [job] = await q.lease({ max: 1, leaseMs: 5000 });
                a.expect(job.id).toBe(id);
                a.expect(job.attempts).toBe(1);
                a.expect(typeof job.token).toBe("number");
                a.expect(job.leaseUntil).toBeGreaterThan(0);

                // Second lease returns empty while active
                a.expect(await q.lease({ max: 1 })).toEqual([]);

                // Extend with valid vs stale token
                a.expect(await q.extend(job.id, job.token, 20000)).toBe(true);
                a.expect(await q.extend(job.id, job.token + 999, 20000)).toBe(false);

                const activeInfo = await q.get(id);
                a.expect(activeInfo.state).toBe("active");
                a.expect(activeInfo.at).toBeGreaterThanOrEqual(job.leaseUntil);

                // Complete with stale token fails, valid token succeeds and removes job
                a.expect(await q.complete(job.id, job.token + 1)).toBe(false);
                a.expect(await q.complete(job.id, job.token)).toBe(true);
                a.expect(await q.complete(job.id, job.token)).toBe(false);
                a.expect(await q.get(id)).toBeNull();
            } finally {
                await q.close();
            }
        });
    });

    c.fn("fail", (t) => {
        t.it("retries with delayMs, dead-letters on exhaustion or retry:false, lists dead(), retries, and purges", async (a) => {
            const q = new JobQueue(":memory:", { maxAttempts: 2, backoffMs: 0, jitter: 0 });
            try {
                const { id } = await q.add("flaky");

                // Attempt 1 fails with retry
                const [j1] = await q.lease();
                const f1 = await q.fail(j1.id, j1.token, "err-1", { delayMs: 0 });
                a.expect(f1).toBe("retry");
                // Stale fail returns null
                a.expect(await q.fail(j1.id, j1.token, "stale")).toBeNull();

                // Attempt 2 exhausts maxAttempts -> dead
                const [j2] = await q.lease();
                a.expect(j2.attempts).toBe(2);
                const f2 = await q.fail(j2.id, j2.token, "err-2");
                a.expect(f2).toBe("dead");

                // Explicit retry: false dead-letters immediately on attempt 1
                const { id: id2 } = await q.add("no-retry");
                const [j3] = await q.lease();
                a.expect(await q.fail(j3.id, j3.token, "fatal", { retry: false })).toBe("dead");

                // dead() listing and pagination
                const deadAll = await q.dead({ limit: 10 });
                a.expect(deadAll.length).toBe(2);
                a.expect(deadAll[0].id).toBe(id);
                a.expect(deadAll[0].error).toBe("err-2");
                a.expect(deadAll[0].diedAt).toBeGreaterThan(0);

                const deadAfter = await q.dead({ limit: 10, after: id });
                a.expect(deadAfter.length).toBe(1);
                a.expect(deadAfter[0].id).toBe(id2);

                // retry() resurrects dead job with attempts reset to 0
                a.expect(await q.retry(id)).toBe(true);
                a.expect(await q.retry(id)).toBe(false);
                const info = await q.get(id);
                a.expect(info.state).toBe("waiting");
                a.expect(info.attempts).toBe(0);

                // purge() removes remaining dead jobs
                const purged = await q.purge({ olderThanMs: 0 });
                a.expect(purged).toBe(1);
                a.expect(await q.dead()).toEqual([]);
            } finally {
                await q.close();
            }
        });
    });

    c.fn("remove", (t) => {
        t.it("removes jobs in waiting or active state and invalidates in-flight leases", async (a) => {
            const q = new JobQueue(":memory:");
            try {
                const { id: wId } = await q.add("waiting-job");
                const { id: aId } = await q.add("active-job");
                a.expect(await q.remove(wId)).toBe(true);
                a.expect(await q.remove(wId)).toBe(false);

                const [leased] = await q.lease();
                a.expect(leased.id).toBe(aId);
                a.expect(await q.remove(aId)).toBe(true);
                a.expect(await q.complete(leased.id, leased.token)).toBe(false);
                a.expect(await q.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });
            } finally {
                await q.close();
            }
        });
    });

    c.fn("repeat", (t) => {
        t.it("creates, updates, and removes cron and @every repeating schedules", async (a) => {
            const q = new JobQueue(":memory:");
            try {
                const r1 = await q.repeat("nightly", "0 0 * * *", "cleanup", {
                    timeZone: "UTC",
                    priority: 5,
                    maxAttempts: 3,
                });
                a.expect(typeof r1.next).toBe("number");
                a.expect(r1.next).toBeGreaterThan(0);

                // Re-registering unchanged schedule keeps next
                const r1Same = await q.repeat("nightly", "0 0 * * *", "cleanup", { timeZone: "UTC" });
                a.expect(r1Same.next).toBe(r1.next);

                const r2 = await q.repeat("heartbeat", "@every 500ms", new Uint8Array([1, 2]));
                a.expect(r2.next).toBeGreaterThan(0);

                a.expect(await q.unrepeat("nightly")).toBe(true);
                a.expect(await q.unrepeat("nightly")).toBe(false);
                a.expect(await q.unrepeat("heartbeat")).toBe(true);

                a.throws(() => q.repeat("", "@every 1s", "x"), RangeError);
                a.throws(() => q.repeat("bad", "@every 10ms", "x"), SyntaxError);
            } finally {
                await q.close();
            }
        });
    });

    c.fn("process", (t) => {
        t.it("processes jobs via JobWorker with concurrency and rate limit, completing successes and failing throws", async (a) => {
            const q = new JobQueue(":memory:", { maxAttempts: 1, backoffMs: 0, jitter: 0 });
            try {
                await q.add("ok-1");
                await q.add("ok-2");
                await q.add("fail-1");

                const processed = [];
                let doneResolve;
                const allDone = new Promise((resolve) => {
                    doneResolve = resolve;
                });

                const worker = q.process(
                    async (job) => {
                        processed.push(job.payload);
                        if (processed.length === 3) {
                            queueMicrotask(doneResolve);
                        }
                        if (job.payload === "fail-1") {
                            throw new Error("handler-boom");
                        }
                    },
                    {
                        concurrency: 2,
                        leaseMs: 10000,
                        pollMs: 25,
                        rate: { tokensPerSec: 1000, burst: 10 },
                        onError: () => {},
                    }
                );

                a.expect(worker.stopped).toBe(false);
                await allDone;
                await worker.stop();
                a.expect(worker.stopped).toBe(true);
                a.expect(worker.active).toBe(0);
                // Idempotent stop
                await worker.stop();

                a.expect(processed.sort()).toEqual(["fail-1", "ok-1", "ok-2"]);
                const dead = await q.dead();
                a.expect(dead.length).toBe(1);
                a.expect(dead[0].payload).toBe("fail-1");
                a.expect(dead[0].error).toContain("handler-boom");
            } finally {
                await q.close();
            }
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches reference model across enqueue/claim/ack/nack/retry/dlq/cancel and survives reopen", async (a) => {
            const traces = [];
            verify.stateMachine(a, {
                trials: 4,
                steps: 30,
                seed: 20261216,
                create() {
                    const trace = { ops: [] };
                    traces.push(trace);
                    return trace;
                },
                model() {
                    return { nextId: 1, jobs: new Map() };
                },
                commands: [
                    {
                        name: "enqueue",
                        run(sut, model, rng) {
                            const id = model.nextId++;
                            const priority = rng.int(-2, 5);
                            const maxAttempts = rng.int(1, 3);
                            const payload = `p-${id}`;
                            model.jobs.set(id, { id, state: "waiting", attempts: 0, maxAttempts, priority, payload });
                            sut.ops.push({ type: "add", expectedId: id, payload, priority, maxAttempts });
                        },
                    },
                    {
                        name: "claim",
                        run(sut, model) {
                            const waiting = Array.from(model.jobs.values())
                                .filter((j) => j.state === "waiting")
                                .sort((x, y) => (y.priority - x.priority) || (x.id - y.id));
                            if (waiting.length === 0) {
                                sut.ops.push({ type: "leaseEmpty" });
                                return;
                            }
                            const pick = waiting[0];
                            pick.state = "active";
                            pick.attempts += 1;
                            sut.ops.push({ type: "lease", expectedId: pick.id, expectedAttempts: pick.attempts });
                        },
                    },
                    {
                        name: "ack",
                        run(sut, model, rng) {
                            const active = Array.from(model.jobs.values()).filter((j) => j.state === "active");
                            if (active.length === 0) return;
                            const pick = rng.pick(active);
                            model.jobs.delete(pick.id);
                            sut.ops.push({ type: "complete", id: pick.id });
                        },
                    },
                    {
                        name: "nack",
                        run(sut, model, rng) {
                            const active = Array.from(model.jobs.values()).filter((j) => j.state === "active");
                            if (active.length === 0) return;
                            const pick = rng.pick(active);
                            const forceDead = rng.bool(0.3);
                            const outcome = (forceDead || pick.attempts >= pick.maxAttempts) ? "dead" : "retry";
                            pick.state = outcome === "dead" ? "dead" : "waiting";
                            sut.ops.push({ type: "fail", id: pick.id, retry: !forceDead, outcome });
                        },
                    },
                    {
                        name: "retryDead",
                        run(sut, model, rng) {
                            const dead = Array.from(model.jobs.values()).filter((j) => j.state === "dead");
                            if (dead.length === 0) return;
                            const pick = rng.pick(dead);
                            pick.state = "waiting";
                            pick.attempts = 0;
                            sut.ops.push({ type: "retry", id: pick.id });
                        },
                    },
                    {
                        name: "cancel",
                        run(sut, model, rng) {
                            const all = Array.from(model.jobs.values());
                            if (all.length === 0) return;
                            const pick = rng.pick(all);
                            model.jobs.delete(pick.id);
                            sut.ops.push({ type: "remove", id: pick.id });
                        },
                    },
                ],
                invariant(sut, model, asrt) {
                    const counts = { waiting: 0, delayed: 0, active: 0, dead: 0 };
                    for (const j of model.jobs.values()) counts[j.state] += 1;
                    sut.ops.push({ type: "checkCounts", counts });
                    asrt.gte(model.jobs.size, 0);
                },
            });

            // Replay each trace against a persistent SQLite-backed JobQueue + reopen check
            for (const trace of traces) {
                const dbPath = nextDbPath("sm");
                let q = new JobQueue(dbPath, { backoffMs: 0, jitter: 0, leaseMs: 60000 });
                const tokens = new Map();
                let lastCounts = { waiting: 0, delayed: 0, active: 0, dead: 0 };
                try {
                    for (const op of trace.ops) {
                        if (op.type === "add") {
                            const r = await q.add(op.payload, { priority: op.priority, maxAttempts: op.maxAttempts });
                            a.eq(r.id, op.expectedId);
                            a.eq(r.added, true);
                        } else if (op.type === "leaseEmpty") {
                            a.eq((await q.lease({ max: 1 })).length, 0);
                        } else if (op.type === "lease") {
                            const [job] = await q.lease({ max: 1 });
                            a.eq(job.id, op.expectedId);
                            a.eq(job.attempts, op.expectedAttempts);
                            tokens.set(job.id, job.token);
                        } else if (op.type === "complete") {
                            a.eq(await q.complete(op.id, tokens.get(op.id)), true);
                            tokens.delete(op.id);
                        } else if (op.type === "fail") {
                            const res = await q.fail(op.id, tokens.get(op.id), "nack", { retry: op.retry, delayMs: 0 });
                            a.eq(res, op.outcome);
                            tokens.delete(op.id);
                        } else if (op.type === "retry") {
                            a.eq(await q.retry(op.id), true);
                        } else if (op.type === "remove") {
                            a.eq(await q.remove(op.id), true);
                            tokens.delete(op.id);
                        } else if (op.type === "checkCounts") {
                            lastCounts = op.counts;
                            a.deep(await q.counts(), op.counts);
                        }
                    }
                    await q.close();

                    // Reopen durability check
                    q = new JobQueue(dbPath, { backoffMs: 0, jitter: 0, leaseMs: 60000 });
                    a.deep(await q.counts(), lastCounts);
                } finally {
                    if (!q.closed) await q.close();
                }
            }
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile arguments and preserves prototype integrity", async (a) => {
            verify.hostileArgs(a, (x) => new JobQueue(x));
            verify.hostileArgs(a, (x) => new JobQueue(":memory:", x));
            const q = new JobQueue(":memory:");
            try {
                verify.hostileArgs(a, (x) => q.add("ok", x));
                verify.hostileArgs(a, (x) => q.lease(x));
                verify.hostileArgs(a, (x) => q.dead(x));
                verify.prototypeIntegrity(a, () => {
                    a.expect(typeof JobQueue).toBe("function");
                    a.expect(q.closed).toBe(false);
                });
            } finally {
                await q.close();
            }
        });
    });
});

m.run();
