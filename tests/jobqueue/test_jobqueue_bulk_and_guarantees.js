// covers: contract dyna:jobqueue.* -- bulk operations, strictLease fencing, cache coherence, multi-process contention, worker batching, verify and checkpoint
import { JobQueue } from "dyna:jobqueue";
import { Path, exists, makeTempDir, readFile, removeAll, writeFile } from "dyna:file";
import { SQLite } from "dyna:sqlite";
import { describeModule } from "dyna:test";
import * as sys from "dyna:sys";

const m = describeModule("dyna:jobqueue");

let rootDir = null;
let dbSeq = 0;

function nextDbPath(prefix = "jqbg") {
    return `${rootDir}/${prefix}_${++dbSeq}.sqlite`;
}

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

async function drainPipe(pipe) {
    const parts = [];
    for await (const c of pipe) parts.push(c);
    let len = 0;
    for (const p of parts) len += p.length;
    const all = new Uint8Array(len);
    let o = 0;
    for (const p of parts) {
        all.set(p, o);
        o += p.length;
    }
    return new TextDecoder().decode(all);
}

async function runChild(argv) {
    const p = new sys.Spawn(argv[0], argv.slice(1), { stdin: "ignore", timeoutMs: 30000 });
    const [stdout, stderr] = await Promise.all([drainPipe(p.stdout), drainPipe(p.stderr)]);
    const r = await p.wait();
    p.close();
    return { code: r.code === null ? -1 : r.code, stdout, stderr };
}

m.beforeAll(() => {
    rootDir = makeTempDir("dyna-jobqueue-bulk-");
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

m.cls("JobQueue", (c) => {
    c.fn("addMany", (t) => {
        t.it("atomically adds mixed shorthand and object jobs, deduplicates keys, and preserves priority/FIFO order", async (a) => {
            for (const path of [":memory:", nextDbPath("addmany_wal"), nextDbPath("addmany_dur")]) {
                const durable = path.includes("addmany_dur");
                const q = new JobQueue(path, { durable, maxAttempts: 4 });
                try {
                    a.expect(await q.addMany([])).toEqual([]);
                    a.expect(await q.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });

                    const bin = new Uint8Array([0, 1, 254, 255]);
                    const ab = new Uint8Array([9, 8, 7]).buffer;
                    const dv = new DataView(new Uint8Array([42, 43]).buffer, 1, 1);
                    const res = await q.addMany([
                        "plain-str",
                        bin,
                        ab,
                        dv,
                        "",
                        new Uint8Array(0),
                        { payload: "high-1", priority: 100, key: "k-dup", maxAttempts: 2 },
                        { payload: "high-dup", priority: 100, key: "k-dup" },
                        { payload: "high-2", priority: 100 },
                        { payload: "delayed-item", delayMs: 60000, priority: 500 },
                        { payload: "surr-\ud800-end", priority: -5 },
                    ]);
                    a.expect(res.length).toBe(11);
                    a.expect(res[0].added).toBe(true);
                    a.expect(res[6].added).toBe(true);
                    a.expect(res[7].added).toBe(false);
                    a.expect(res[7].id).toBe(res[6].id);

                    // Cross-batch dedup hit
                    const dup2 = await q.addMany([{ payload: "again", key: "k-dup" }]);
                    a.expect(dup2).toEqual([{ id: res[6].id, added: false }]);

                    a.expect(await q.counts()).toEqual({ waiting: 9, delayed: 1, active: 0, dead: 0 });

                    const leased = await q.lease({ max: 20 });
                    a.expect(leased.length).toBe(9);
                    // Highest priority first, FIFO among ties
                    a.expect(leased[0].id).toBe(res[6].id);
                    a.expect(leased[0].maxAttempts).toBe(2);
                    a.expect(leased[0].key).toBe("k-dup");
                    a.expect(leased[1].id).toBe(res[8].id);
                    a.expect(leased[2].payload).toBe("plain-str");
                    a.expect(Array.from(leased[3].payload)).toEqual([0, 1, 254, 255]);
                    a.expect(Array.from(leased[4].payload)).toEqual([9, 8, 7]);
                    a.expect(Array.from(leased[5].payload)).toEqual([43]);
                    a.expect(leased[6].payload).toBe("");
                    a.expect(leased[7].payload instanceof Uint8Array && leased[7].payload.length === 0).toBe(true);
                    a.expect(leased[8].payload).toBe("surr-\ufffd-end");

                    // After completing k-dup, the key can be added again
                    a.expect(await q.complete(leased[0].id, leased[0].token)).toBe(true);
                    const readd = await q.addMany([{ payload: "reborn", key: "k-dup" }]);
                    a.expect(readd[0].added).toBe(true);
                    a.expect(readd[0].id).toBeGreaterThan(res[6].id);
                } finally {
                    await q.close();
                }
            }
        });

        t.it("enforces strict all-or-nothing validation, caps, hostile inputs, and closed-queue errors", async (a) => {
            const q = new JobQueue(":memory:");
            try {
                // Non-array
                for (const bad of [undefined, null, 123, "abc", {}, () => {}]) {
                    a.throws(() => q.addMany(bad), TypeError);
                }
                // Invalid item in last slot must leave DB completely untouched
                const valid99 = Array.from({ length: 99 }, (_, i) => `ok-${i}`);
                a.throws(() => q.addMany([...valid99, { payload: "x", bogus: 1 }]), TypeError);
                a.throws(() => q.addMany([...valid99, { payload: 42 }]), TypeError);
                a.throws(() => q.addMany([...valid99, () => {}]), TypeError);
                a.throws(() => q.addMany([...valid99, null]), TypeError);
                a.throws(() => q.addMany([...valid99, new SharedArrayBuffer(8)]), TypeError);
                a.throws(() => q.addMany([...valid99, new Uint8Array(new SharedArrayBuffer(8))]), TypeError);
                a.throws(() => q.addMany([...valid99, { payload: "x", key: "repeat:bad" }]), RangeError);
                a.throws(() => q.addMany([...valid99, { payload: "x", key: "a\0b" }]), RangeError);
                a.throws(() => q.addMany([...valid99, { payload: "x", key: "\ud800" }]), RangeError);
                a.throws(() => q.addMany([...valid99, { payload: "x", key: "" }]), RangeError);
                a.throws(() => q.addMany([...valid99, { payload: "x", delayMs: -1 }]), RangeError);
                a.throws(() => q.addMany([...valid99, { payload: "x", maxAttempts: 0 }]), RangeError);
                a.throws(() => q.addMany([...valid99, new Uint8Array((1 << 20) + 1)]), RangeError);
                a.throws(() => q.addMany(new Array(10001).fill("x")), RangeError);

                // >64 MiB cumulative batch cap (65 items x 1 MiB)
                const oneMiB = new Uint8Array(1 << 20);
                a.throws(() => q.addMany(new Array(65).fill(oneMiB)), RangeError);

                a.expect(await q.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });

                // Hostile getter closing the queue mid-validation
                const q2 = new JobQueue(":memory:");
                a.throws(() => q2.addMany([
                    "first",
                    { get payload() { q2.dispose(); return "second"; } },
                ]), TypeError);
                a.expect(q2.closed).toBe(true);
            } finally {
                await q.close();
            }
            a.throws(() => q.addMany([]), TypeError);
        });
    });

    c.fn("completeMany", (t) => {
        t.it("atomically completes, extends, fails, gets, retries, and removes batches across mixed states", async (a) => {
            for (const path of [":memory:", nextDbPath("bulk_lifecycle")]) {
                const q = new JobQueue(path, { maxAttempts: 2, backoffMs: 0, jitter: 0, leaseMs: 10000 });
                try {
                    const added = await q.addMany([
                        { payload: "j0", key: "k0" },
                        { payload: "j1", key: "k1" },
                        { payload: "j2", key: "k2" },
                        { payload: "j3", key: "k3" },
                        { payload: "j4", delayMs: 60000 },
                    ]);
                    const ids = added.map((r) => r.id);

                    // getMany snapshot across waiting, delayed, missing
                    const snap0 = await q.getMany([ids[0], ids[4], 999999]);
                    a.expect(snap0.length).toBe(3);
                    a.expect(snap0[0].state).toBe("waiting");
                    a.expect(snap0[0].payload).toBe("j0");
                    a.expect(snap0[1].state).toBe("delayed");
                    a.expect(snap0[2]).toBeNull();
                    a.expect(await q.getMany([])).toEqual([]);

                    // Lease first 4
                    const leased = await q.lease({ max: 10 });
                    a.expect(leased.length).toBe(4);

                    // extendMany with custom leaseMs + stale token
                    const extRes = await q.extendMany([
                        { id: leased[0].id, token: leased[0].token, leaseMs: 45000 },
                        { id: leased[1].id, token: leased[1].token },
                        { id: leased[2].id, token: leased[2].token + 77 },
                    ]);
                    a.expect(extRes).toEqual([true, true, false]);
                    const afterExt = await q.get(leased[0].id);
                    a.expect(afterExt.at).toBeGreaterThan(leased[0].leaseUntil + 20000);

                    // completeMany: valid, stale, duplicate in same batch
                    const compRes = await q.completeMany([
                        { id: leased[0].id, token: leased[0].token },
                        { id: leased[0].id, token: leased[0].token },
                        { id: leased[1].id, token: leased[1].token + 1 },
                    ]);
                    a.expect(compRes).toEqual([true, false, false]);

                    // failMany: retry, dead via retry:false, UTF-8 boundary + surrogate scrub, stale
                    const longErr = "€".repeat(2000) + "\ud800";
                    const failRes = await q.failMany([
                        { id: leased[1].id, token: leased[1].token, error: longErr, delayMs: 0 },
                        { id: leased[2].id, token: leased[2].token, error: "fatal-\ud800", retry: false },
                        { id: leased[3].id, token: leased[3].token, retry: false },
                        { id: leased[2].id, token: leased[2].token, error: "stale" },
                    ]);
                    a.expect(failRes).toEqual(["retry", "dead", "dead", null]);

                    const info1 = await q.get(leased[1].id);
                    a.expect(info1.state).toBe("waiting");
                    // 4096 bytes cut on 3-byte UTF-8 boundary = 1365 x 3 = 4095 bytes
                    a.expect(new TextEncoder().encode(info1.error).length).toBeLessThanOrEqual(4096);
                    a.expect(info1.error.endsWith("€")).toBe(true);

                    const info2 = await q.get(leased[2].id);
                    a.expect(info2.state).toBe("dead");
                    a.expect(info2.error).toBe("fatal-\ufffd");

                    // retryMany: one dead, one waiting (false), one missing (false)
                    const retRes = await q.retryMany([leased[2].id, leased[1].id, 888888]);
                    a.expect(retRes).toEqual([true, false, false]);
                    a.expect((await q.get(leased[2].id)).state).toBe("waiting");
                    a.expect((await q.get(leased[2].id)).attempts).toBe(0);

                    // retryDead with cursor & limit
                    a.expect(await q.retryDead({ after: leased[3].id, limit: 10 })).toBe(0);
                    a.expect(await q.retryDead({ limit: 10 })).toBe(1);
                    a.expect((await q.get(leased[3].id)).state).toBe("waiting");

                    // removeMany across waiting, delayed, duplicate, missing
                    const remRes = await q.removeMany([leased[1].id, ids[4], leased[1].id, 777777]);
                    a.expect(remRes).toEqual([true, true, false, false]);
                    a.expect(await q.removeMany([leased[2].id, leased[3].id])).toEqual([true, true]);
                    a.expect(await q.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });

                    // Empty arrays
                    a.expect(await q.completeMany([])).toEqual([]);
                    a.expect(await q.extendMany([])).toEqual([]);
                    a.expect(await q.failMany([])).toEqual([]);
                    a.expect(await q.retryMany([])).toEqual([]);
                    a.expect(await q.removeMany([])).toEqual([]);

                    // Strict unknown key / invalid arg validation throws synchronously
                    a.throws(() => q.completeMany([{ id: 1, token: 1, extra: 1 }]), TypeError);
                    a.throws(() => q.extendMany([{ id: 1, token: 1, extra: 1 }]), TypeError);
                    a.throws(() => q.failMany([{ id: 1, token: 1, extra: 1 }]), TypeError);
                    a.throws(() => q.completeMany([null]), TypeError);
                    a.throws(() => q.completeMany([() => {}]), TypeError);
                    a.throws(() => q.removeMany([0]), RangeError);
                    a.throws(() => q.retryMany([-1]), RangeError);
                    a.throws(() => q.getMany(["1"]), TypeError);
                    a.throws(() => q.retryDead({ bogus: 1 }), TypeError);
                    a.throws(() => q.retryDead({ limit: 0 }), RangeError);
                } finally {
                    await q.close();
                }
            }
        });
    });

    c.fn("strictLease", (t) => {
        t.it("fences expired leases from extend, complete, and fail and rotates token on requeue", async (a) => {
            a.throws(() => new JobQueue(":memory:", { strictLease: "yes" }), TypeError);
            for (const path of [":memory:", nextDbPath("strict_lease")]) {
                const q = new JobQueue(path, { strictLease: true, maxAttempts: 3, backoffMs: 0, jitter: 0 });
                try {
                    const { id: id1 } = await q.add("expiring", { priority: 1 });
                    const { id: id2 } = await q.add("live", { priority: 1 });
                    const [j1] = await q.lease({ max: 1, leaseMs: 40 });
                    const [j2] = await q.lease({ max: 1, leaseMs: 30000 });
                    a.expect(j1.id).toBe(id1);
                    a.expect(j2.id).toBe(id2);

                    await sleep(75);

                    // j1 is expired even before any other caller runs lease()!
                    a.expect(await q.extend(j1.id, j1.token, 10000)).toBe(false);
                    a.expect(await q.complete(j1.id, j1.token)).toBe(false);
                    a.expect(await q.fail(j1.id, j1.token, "too late")).toBeNull();

                    // Bulk ops also fence j1 while succeeding on live j2
                    a.expect(await q.extendMany([
                        { id: j1.id, token: j1.token, leaseMs: 10000 },
                        { id: j2.id, token: j2.token, leaseMs: 30000 },
                    ])).toEqual([false, true]);
                    a.expect(await q.failMany([
                        { id: j1.id, token: j1.token, error: "late" },
                    ])).toEqual([null]);
                    a.expect(await q.completeMany([
                        { id: j1.id, token: j1.token },
                        { id: j2.id, token: j2.token },
                    ])).toEqual([false, true]);

                    // Add a higher-priority job so next lease(max:1) requeues j1 without immediately re-leasing j1
                    const { id: hiId } = await q.add("urgent", { priority: 100 });
                    const [hi] = await q.lease({ max: 1, leaseMs: 30000 });
                    a.expect(hi.id).toBe(hiId);
                    a.expect((await q.get(id1)).state).toBe("waiting");

                    // j1 was requeued with rotated seq, so stale token STILL cannot complete or fail it
                    a.expect(await q.complete(j1.id, j1.token)).toBe(false);
                    a.expect(await q.fail(j1.id, j1.token, "stale-requeued")).toBeNull();
                    if (path !== ":memory:") {
                        // Even a non-strict peer handle (whose SQL permits state=0) is fenced by rotated seq
                        const qLoose = new JobQueue(path, { strictLease: false });
                        try {
                            a.expect(await qLoose.complete(j1.id, j1.token)).toBe(false);
                            a.expect(await qLoose.fail(j1.id, j1.token, "stale-loose")).toBeNull();
                        } finally {
                            await qLoose.close();
                        }
                    }

                    // Next lease picks up j1 with attempts=2 and seq rotated by expiry (+1) + re-lease (+1) = +2
                    const [j1b] = await q.lease({ max: 1, leaseMs: 30000 });
                    a.expect(j1b.id).toBe(id1);
                    a.expect(j1b.attempts).toBe(2);
                    a.expect(j1b.token).toBe(j1.token + 2);
                    a.expect(await q.complete(j1b.id, j1b.token)).toBe(true);
                    a.expect(await q.complete(hi.id, hi.token)).toBe(true);
                } finally {
                    await q.close();
                }
            }
        });
    });

    c.fn("listRepeats", (t) => {
        t.it("lists repeat schedules ordered by name, isolated by queue, and reflects updates/unrepeat", async (a) => {
            const p = nextDbPath("list_repeats");
            const q1 = new JobQueue(p, { queue: "q1" });
            const q2 = new JobQueue(p, { queue: "q2" });
            try {
                a.expect(await q1.listRepeats()).toEqual([]);
                await q1.repeat("zeta", "@every 5s", "z-pay", { priority: 3, maxAttempts: 7 });
                await q1.repeat("alpha", "0 12 * * *", new Uint8Array([1, 2, 3]), { timeZone: "UTC", priority: -1 });
                await q2.repeat("other", "@every 1s", "o-pay");

                const list = await q1.listRepeats();
                a.expect(list.length).toBe(2);
                a.expect(list[0].name).toBe("alpha");
                a.expect(list[0].schedule).toBe("0 12 * * *");
                a.expect(list[0].timeZone).toBe("UTC");
                a.expect(list[0].priority).toBe(-1);
                a.expect(Array.from(list[0].payload)).toEqual([1, 2, 3]);
                a.expect(list[0].next).toBeGreaterThan(0);

                a.expect(list[1].name).toBe("zeta");
                a.expect(list[1].schedule).toBe("@every 5s");
                a.expect(list[1].payload).toBe("z-pay");
                a.expect(list[1].priority).toBe(3);
                a.expect(list[1].maxAttempts).toBe(7);

                a.expect(await q1.unrepeat("alpha")).toBe(true);
                const after = await q1.listRepeats();
                a.expect(after.map((r) => r.name)).toEqual(["zeta"]);
                a.expect((await q2.listRepeats()).map((r) => r.name)).toEqual(["other"]);
            } finally {
                await q1.close();
                await q2.close();
            }
        });
    });

    c.fn("verify", (t) => {
        t.it("checks structural integrity and WAL checkpoints across all modes and interleaved batches", async (a) => {
            // :memory:
            const qm = new JobQueue(":memory:");
            try {
                await qm.addMany(["a", "b"]);
                a.expect(await qm.verify()).toEqual({ ok: true, detail: "ok" });
                a.expect(await qm.checkpoint()).toEqual({ busy: false, log: 0, checkpointed: 0 });
                a.expect(await qm.checkpoint("truncate")).toEqual({ busy: false, log: 0, checkpointed: 0 });
                a.throws(() => qm.checkpoint("invalid"), RangeError);
                a.throws(() => qm.checkpoint(123), TypeError);
            } finally {
                await qm.close();
            }

            // Disk WAL + interleaved Promise.all with checkpoint barrier
            const p = nextDbPath("verify_ckpt");
            const qd = new JobQueue(p, { durable: true });
            try {
                const [r1, ck1, r2] = await Promise.all([
                    qd.addMany(["x1", "x2", "x3"]),
                    qd.checkpoint("passive"),
                    qd.add("x4"),
                ]);
                a.expect(r1.length).toBe(3);
                a.expect(r2.added).toBe(true);
                a.expect(typeof ck1.busy).toBe("boolean");
                a.expect(ck1.log).toBeGreaterThanOrEqual(0);
                a.expect(ck1.checkpointed).toBeGreaterThanOrEqual(0);

                for (const mode of ["passive", "full", "restart", "truncate"]) {
                    const ck = await qd.checkpoint(mode);
                    a.expect(ck.busy).toBe(false);
                    a.expect(ck.checkpointed).toBe(ck.log);
                }
                a.expect(await qd.verify()).toEqual({ ok: true, detail: "ok" });
            } finally {
                await qd.close();
            }
        });
    });

    c.fn("counts", (t) => {
        t.it("keeps cross-connection PRAGMA data_version cache strictly coherent for counts() and empty lease()", async (a) => {
            for (const durable of [false, true]) {
                const p = nextDbPath(`coherence_${durable}`);
                const qA = new JobQueue(p, { durable, backoffMs: 0, jitter: 0 });
                const qB = new JobQueue(p, { durable, backoffMs: 0, jitter: 0 });
                try {
                    // Warm qA's fast-read cache on empty queue
                    a.expect(await qA.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });
                    a.expect(await qA.lease({ max: 5 })).toEqual([]);
                    a.expect(await qA.lease({ max: 5 })).toEqual([]);
                    a.expect(await qA.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });

                    // qB adds jobs -> qA MUST immediately observe them via PRAGMA data_version invalidation
                    const added = await qB.addMany(["ext-1", "ext-2"]);
                    a.expect(await qA.counts()).toEqual({ waiting: 2, delayed: 0, active: 0, dead: 0 });
                    const leased = await qA.lease({ max: 5 });
                    a.expect(leased.length).toBe(2);

                    // qA is now empty again; warm fast-read cache
                    a.expect(await qA.lease({ max: 5 })).toEqual([]);
                    a.expect(await qA.counts()).toEqual({ waiting: 0, delayed: 0, active: 2, dead: 0 });

                    // qB completes one and fails the other to dead
                    a.expect(await qB.complete(leased[0].id, leased[0].token)).toBe(true);
                    a.expect(await qB.fail(leased[1].id, leased[1].token, "dead", { retry: false })).toBe("dead");
                    a.expect(await qA.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 1 });

                    // qB retries dead -> qA immediately leases it
                    a.expect(await qB.retryDead({ limit: 5 })).toBe(1);
                    a.expect(await qA.counts()).toEqual({ waiting: 1, delayed: 0, active: 0, dead: 0 });
                    const [again] = await qA.lease({ max: 5 });
                    a.expect(again.id).toBe(added[1].id);
                    a.expect(await qA.complete(again.id, again.token)).toBe(true);

                    // Saturation boundary check: huge olderThanMs and max delayMs
                    a.expect(await qA.purge({ olderThanMs: Number.MAX_SAFE_INTEGER })).toBe(0);
                    const far = await qA.add("far-future", { delayMs: 315360000000 });
                    a.expect((await qA.get(far.id)).state).toBe("delayed");
                    a.expect(await qA.remove(far.id)).toBe(true);
                } finally {
                    await qA.close();
                    await qB.close();
                }
            }
        });
    });

    c.fn("process", (t) => {
        t.it("batches heartbeats, wakes on bulk ops, releases unstarted leases on stop, and drains high-concurrency bursts", async (a) => {
            // 1. Batched heartbeats keep 12 concurrent slow handlers alive past leaseMs
            const qBeat = new JobQueue(nextDbPath("worker_beat"), { strictLease: true, maxAttempts: 1 });
            try {
                await qBeat.addMany(Array.from({ length: 12 }, (_, i) => `slow-${i}`));
                let completed = 0;
                let maxAttemptsSeen = 0;
                let errors = 0;
                const w = qBeat.process(async (job) => {
                    if (job.attempts > maxAttemptsSeen) maxAttemptsSeen = job.attempts;
                    await sleep(320);
                    completed++;
                }, {
                    concurrency: 12,
                    leaseMs: 150,
                    pollMs: 40,
                    onError: () => { errors++; },
                });
                const dl = Date.now() + 5000;
                while (completed < 12 && Date.now() < dl) await sleep(10);
                await w.stop();
                a.expect(completed).toBe(12);
                a.expect(maxAttemptsSeen).toBe(1);
                a.expect(errors).toBe(0);
                a.expect(await qBeat.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });
            } finally {
                await qBeat.close();
            }

            // 2. High-concurrency burst across :memory:, WAL, durable + wake on addMany & retryDead
            for (const cfg of [
                { path: ":memory:", durable: false, n: 400 },
                { path: nextDbPath("worker_wal"), durable: false, n: 400 },
                { path: nextDbPath("worker_dur"), durable: true, n: 120 },
            ]) {
                const q = new JobQueue(cfg.path, { durable: cfg.durable, backoffMs: 0, jitter: 0 });
                try {
                    const seen = new Set();
                    let dups = 0;
                    const w = q.process((job) => {
                        if (seen.has(job.id)) dups++;
                        seen.add(job.id);
                    }, { concurrency: 64, pollMs: 5000 });

                    // Let worker hit empty queue first, then wake it via addMany!
                    await sleep(15);
                    await q.addMany(Array.from({ length: cfg.n }, (_, i) => `w-${i}`));

                    const dl = Date.now() + 5000;
                    while (seen.size < cfg.n && Date.now() < dl) await sleep(5);
                    await w.stop();
                    a.expect(seen.size).toBe(cfg.n);
                    a.expect(dups).toBe(0);
                    a.expect(await q.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });
                } finally {
                    await q.close();
                }
            }

            // 3. Multi-process contention: 4 producers + 4 consumers hammering one WAL file with strictLease
            const mpDb = nextDbPath("multiprocess");
            const dynaBin = sys.args()[0];
            const PRODUCERS = 4;
            const PER_PROD = 80;
            const TOTAL = PRODUCERS * PER_PROD;
            const prodPath = `${rootDir}/mp_prod.js`;
            const consPath = `${rootDir}/mp_cons.js`;
            writeFile(prodPath, `
import { JobQueue } from "dyna:jobqueue";
import * as sys from "dyna:sys";
const a = sys.args();
const [db, idx, count] = [a[2], Number(a[3]), Number(a[4])];
const q = new JobQueue(db, { busyTimeoutMs: 15000, strictLease: true });
const batch = [];
for (let i = 0; i < count; i++) batch.push({ payload: idx + ":" + i, key: "mp-" + idx + "-" + i, priority: i & 7 });
await q.addMany(batch);
await q.close();
`);
            writeFile(consPath, `
import { JobQueue } from "dyna:jobqueue";
import * as sys from "dyna:sys";
const db = sys.args()[2];
const q = new JobQueue(db, { busyTimeoutMs: 15000, strictLease: true });
const ids = [];
for (;;) {
    const jobs = await q.lease({ max: 16, leaseMs: 60000 });
    if (jobs.length === 0) break;
    const ok = await q.completeMany(jobs.map((j) => ({ id: j.id, token: j.token })));
    for (let i = 0; i < jobs.length; i++) {
        if (!ok[i]) throw new Error("completeMany returned false for " + jobs[i].id);
        ids.push(jobs[i].id);
    }
}
await q.close();
console.log(JSON.stringify(ids));
`);
            const prodJobs = [];
            for (let p = 0; p < PRODUCERS; p++) {
                prodJobs.push(runChild([dynaBin, prodPath, mpDb, String(p), String(PER_PROD)]));
            }
            const prodRes = await Promise.all(prodJobs);
            for (const r of prodRes) {
                a.expect(r.code).toBe(0);
            }
            const consJobs = [];
            for (let cIdx = 0; cIdx < 4; cIdx++) {
                consJobs.push(runChild([dynaBin, consPath, mpDb]));
            }
            const consRes = await Promise.all(consJobs);
            const allIds = [];
            for (const r of consRes) {
                a.expect(r.code).toBe(0);
                const parsed = JSON.parse(r.stdout.trim());
                for (const id of parsed) allIds.push(id);
            }
            const unique = new Set(allIds);
            a.expect(allIds.length).toBe(TOTAL);
            a.expect(unique.size).toBe(TOTAL);

            const qCheck = new JobQueue(mpDb, { strictLease: true });
            try {
                a.expect(await qCheck.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });
                a.expect(await qCheck.verify()).toEqual({ ok: true, detail: "ok" });
                const ck = await qCheck.checkpoint("truncate");
                a.expect(ck.busy).toBe(false);
            } finally {
                await qCheck.close();
            }
            // 4. Wake idle pollMs=60000 worker via retryDead & retryMany, release unstarted leases on stop, and survive hostile handler throws
            const qWake = new JobQueue(nextDbPath("worker_wake_stop"), { strictLease: true, maxAttempts: 1, backoffMs: 0, jitter: 0 });
            try {
                // Dead-letter 2 jobs first
                const added = await qWake.addMany(["rd-1", "rm-1"]);
                const leased = await qWake.lease({ max: 2, leaseMs: 60000 });
                await qWake.failMany(leased.map((j) => ({ id: j.id, token: j.token, retry: false })));
                a.expect((await qWake.counts()).dead).toBe(2);

                const seen = [];
                const w = qWake.process((job) => { seen.push(job.payload); }, { concurrency: 2, pollMs: 60000 });
                await sleep(15);
                // Wake via retryDead
                a.expect(await qWake.retryDead({ limit: 1 })).toBe(1);
                let dl = Date.now() + 2000;
                while (seen.length < 1 && Date.now() < dl) await sleep(5);
                a.expect(seen.length).toBe(1);

                // Wake via retryMany
                a.expect(await qWake.retryMany([added[1].id])).toEqual([true]);
                dl = Date.now() + 2000;
                while (seen.length < 2 && Date.now() < dl) await sleep(5);
                a.expect(seen.length).toBe(2);
                await w.stop();

                // Release unstarted leases on synchronous stop() inside first handler of a 5-job leased batch
                await qWake.addMany(["u0", "u1", "u2", "u3", "u4"]);
                let handled = 0;
                let stopP = null;
                const wStop = qWake.process(async () => {
                    handled++;
                    if (handled === 1) stopP = wStop.stop();
                    await sleep(15);
                }, { concurrency: 5, pollMs: 60000 });
                dl = Date.now() + 2000;
                while (!stopP && Date.now() < dl) await sleep(5);
                await stopP;
                a.expect(handled).toBe(1);
                a.expect(await qWake.counts()).toEqual({ waiting: 4, delayed: 0, active: 0, dead: 0 });
                const remaining = await qWake.lease({ max: 10 });
                a.expect(remaining.length).toBe(4);
                for (const j of remaining) a.expect(j.attempts).toBe(1);
                await qWake.completeMany(remaining.map((j) => ({ id: j.id, token: j.token })));

                // Immediate stop() while initial 5-job lease is still in flight hits batched jqw_release_batch
                const immAdded = await qWake.addMany(["rb0", "rb1", "rb2", "rb3", "rb4"]);
                let immHandled = 0;
                const wImm = qWake.process(() => { immHandled++; }, { concurrency: 5, pollMs: 60000 });
                await wImm.stop();
                a.expect(immHandled).toBe(0);
                a.expect(await qWake.counts()).toEqual({ waiting: 5, delayed: 0, active: 0, dead: 0 });
                const immJobs = await qWake.getMany(immAdded.map((r) => r.id));
                a.expect(immJobs.length).toBe(5);
                for (const j of immJobs) {
                    a.expect(j.state).toBe("waiting");
                    a.expect(j.attempts).toBe(0);
                }
                a.expect(await qWake.removeMany(immAdded.map((r) => r.id))).toEqual([true, true, true, true, true]);

                // Hostile handler throws: Symbol, Object.create(null), throwing toString
                await qWake.addMany(["sym", "nullproto", "badstr", "after"]);
                let afterOk = false;
                const wHostile = qWake.process((job) => {
                    if (job.payload === "sym") throw Symbol("boom");
                    if (job.payload === "nullproto") throw Object.create(null);
                    if (job.payload === "badstr") throw { toString() { throw new Error("nope"); } };
                    afterOk = true;
                }, { concurrency: 1, pollMs: 10 });
                dl = Date.now() + 3000;
                while (!afterOk && Date.now() < dl) await sleep(5);
                await wHostile.stop();
                a.expect(afterOk).toBe(true);
                const deadHostile = await qWake.dead();
                a.expect(deadHostile.length).toBe(3);
            } finally {
                await qWake.close();
            }
        });
    });

    c.fn("checkpoint", (t) => {
        t.it("detects DB corruption in verify(), reports busy:true on held WAL snapshot, and validates all contract boundaries", async (a) => {
            // 1. Exact 64 MiB batch cap (payloads + keys, excluding internal NULs)
            const qCap = new JobQueue(":memory:");
            try {
                const oneMiB = new Uint8Array(1024 * 1024);
                const exact64 = new Array(64).fill(oneMiB);
                const res64 = await qCap.addMany(exact64);
                a.expect(res64.length).toBe(64);
                await qCap.removeMany(res64.map((r) => r.id));

                // 64 MiB + 1 byte must fail
                a.throws(() => qCap.addMany([...exact64, "x"]), RangeError);
                // 64 MiB payload + 1-byte key must fail (key bytes count toward 64 MiB)
                const withKey = [...exact64];
                withKey[63] = { payload: oneMiB, key: "k" };
                a.throws(() => qCap.addMany(withKey), RangeError);

                // 10,000 items * 6,710 bytes = 67,100,000 bytes (< 64 MiB) must succeed!
                const small = new Uint8Array(6710);
                const res10k = await qCap.addMany(new Array(10000).fill(small));
                a.expect(res10k.length).toBe(10000);
            } finally {
                await qCap.close();
            }

            // 2. Path 1..4096 bytes, dispose receiver check, synchronous repeat timeZone/fireability without DB side effects
            a.throws(() => new JobQueue(new Path("a".repeat(4097))), RangeError);
            a.throws(() => JobQueue.prototype.dispose.call({}), TypeError);
            a.throws(() => JobQueue.prototype.dispose.call(null), TypeError);
            a.throws(() => JobQueue.prototype[Symbol.dispose].call(123), TypeError);

            const noDbPath = nextDbPath("unopened_repeat_reject");
            const qUnopened = new JobQueue(noDbPath);
            try {
                a.throws(() => qUnopened.repeat("r1", "@every 1s", "p", { timeZone: "Mars/Olympus" }), RangeError);
                a.throws(() => qUnopened.repeat("r2", "0 12 * * *", "p", { timeZone: "Mars/Olympus" }), RangeError);
                a.throws(() => qUnopened.repeat("r3", "0 0 31 2 *", "p"), RangeError);
                a.expect(exists(noDbPath)).toBe(false);
            } finally {
                await qUnopened.close();
            }

            // 3. Hostile Proxy single-enumeration unknown-option check & array option bag rejection
            const qBag = new JobQueue(":memory:");
            try {
                const makeSneakyProxy = () => {
                    let calls = 0;
                    return new Proxy({}, {
                        ownKeys() { return ++calls === 1 ? ["bogus"] : []; },
                        getOwnPropertyDescriptor(_t, k) {
                            return k === "bogus" ? { enumerable: true, configurable: true, value: 1 } : undefined;
                        },
                    });
                };
                a.throws(() => qBag.add("x", makeSneakyProxy()), TypeError);
                a.throws(() => qBag.lease(makeSneakyProxy()), TypeError);
                a.throws(() => qBag.addMany([makeSneakyProxy()]), TypeError);
                a.throws(() => qBag.completeMany([makeSneakyProxy()]), TypeError);
                a.throws(() => qBag.extendMany([makeSneakyProxy()]), TypeError);
                a.throws(() => qBag.failMany([makeSneakyProxy()]), TypeError);

                a.throws(() => new JobQueue(":memory:", []), TypeError);
                a.throws(() => qBag.add("x", []), TypeError);
                a.throws(() => qBag.lease([]), TypeError);
                a.throws(() => qBag.addMany([[]]), TypeError);
                a.throws(() => qBag.completeMany([[]]), TypeError);
                a.throws(() => qBag.process(() => {}, []), TypeError);
                a.throws(() => qBag.process(() => {}, { rate: [] }), TypeError);

                // 4. All 7 bulk methods: 10001 length cap, sparse arrays, trailing-invalid atomicity, cross-queue isolation
                const over10k = new Array(10001).fill(1);
                const over10kTok = new Array(10001).fill({ id: 1, token: 1 });
                a.throws(() => qBag.getMany(over10k), RangeError);
                a.throws(() => qBag.removeMany(over10k), RangeError);
                a.throws(() => qBag.retryMany(over10k), RangeError);
                a.throws(() => qBag.completeMany(over10kTok), RangeError);
                a.throws(() => qBag.extendMany(over10kTok), RangeError);
                a.throws(() => qBag.failMany(over10kTok), RangeError);

                const sparse = [1, , 3];
                a.throws(() => qBag.getMany(sparse), TypeError);
                a.throws(() => qBag.removeMany(sparse), TypeError);
                a.throws(() => qBag.retryMany(sparse), TypeError);
                a.throws(() => qBag.completeMany([{ id: 1, token: 1 }, ,]), TypeError);

                const a0 = await qBag.add("keep-me");
                const [l0] = await qBag.lease({ max: 1, leaseMs: 60000 });
                a.throws(() => qBag.completeMany([{ id: l0.id, token: l0.token }, { id: "bad", token: 1 }]), TypeError);
                a.throws(() => qBag.extendMany([{ id: l0.id, token: l0.token, leaseMs: 1000 }, { id: l0.id, token: -1 }]), RangeError);
                a.throws(() => qBag.failMany([{ id: l0.id, token: l0.token }, { id: l0.id, token: l0.token, retry: "no" }]), TypeError);
                a.throws(() => qBag.removeMany([l0.id, 0]), RangeError);
                a.expect((await qBag.get(a0.id)).state).toBe("active");
                a.expect(await qBag.fail(l0.id, l0.token, "d", { retry: false })).toBe("dead");
                a.throws(() => qBag.retryMany([l0.id, -5]), RangeError);
                a.expect((await qBag.get(a0.id)).state).toBe("dead");
            } finally {
                await qBag.close();
            }

            // 5. Cross-queue isolation for all bulk ops + unrepeat + full cross-connection invalidation & time-only delayed->waiting
            const isoPath = nextDbPath("iso_full");
            const q1 = new JobQueue(isoPath, { queue: "q1", maxAttempts: 1, backoffMs: 0, jitter: 0 });
            const q2 = new JobQueue(isoPath, { queue: "q2", maxAttempts: 1, backoffMs: 0, jitter: 0 });
            const q1Peer = new JobQueue(isoPath, { queue: "q1", maxAttempts: 1, backoffMs: 0, jitter: 0 });
            try {
                const [j1] = await q1.addMany(["q1-job"]);
                await q1.repeat("rep", "@every 10s", "p");
                a.expect(await q2.getMany([j1.id])).toEqual([null]);
                a.expect(await q2.removeMany([j1.id])).toEqual([false]);
                a.expect(await q2.unrepeat("rep")).toBe(false);
                const [lj1] = await q1.lease({ max: 1, leaseMs: 60000 });
                a.expect(await q2.extendMany([{ id: lj1.id, token: lj1.token }])).toEqual([false]);
                a.expect(await q2.failMany([{ id: lj1.id, token: lj1.token }])).toEqual([null]);
                a.expect(await q2.completeMany([{ id: lj1.id, token: lj1.token }])).toEqual([false]);
                a.expect(await q1.fail(lj1.id, lj1.token, "err", { retry: false })).toBe("dead");
                a.expect(await q2.retryMany([lj1.id])).toEqual([false]);
                a.expect(await q2.retryDead({ limit: 10 })).toBe(0);

                // Cross-connection invalidation on retryMany, removeMany, purge, repeat, unrepeat, and time-only delayed->waiting
                a.expect(await q1Peer.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 1 });
                a.expect(await q1.retryMany([lj1.id])).toEqual([true]);
                a.expect(await q1Peer.counts()).toEqual({ waiting: 1, delayed: 0, active: 0, dead: 0 });
                a.expect(await q1.removeMany([lj1.id])).toEqual([true]);
                a.expect(await q1Peer.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });

                const [dJob] = await q1.addMany([{ payload: "soon", delayMs: 40 }]);
                a.expect(await q1Peer.counts()).toEqual({ waiting: 0, delayed: 1, active: 0, dead: 0 });
                await sleep(60);
                // No writes occurred between the two counts() calls: time alone matured delayed -> waiting
                a.expect(await q1Peer.counts()).toEqual({ waiting: 1, delayed: 0, active: 0, dead: 0 });
                const [dueJ] = await q1Peer.lease({ max: 1 });
                a.expect(dueJ.id).toBe(dJob.id);
                a.expect(await q1.fail(dueJ.id, dueJ.token, "x", { retry: false })).toBe("dead");
                a.expect(await q1Peer.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 1 });
                a.expect(await q1.purge()).toBe(1);
                a.expect(await q1Peer.counts()).toEqual({ waiting: 0, delayed: 0, active: 0, dead: 0 });
                a.expect(await q1.unrepeat("rep")).toBe(true);
                a.expect(await q1Peer.listRepeats()).toEqual([]);
            } finally {
                await q1.close();
                await q2.close();
                await q1Peer.close();
            }

            // 6. checkpoint() busy:true while a concurrent SQLite reader holds a WAL snapshot
            const busyPath = nextDbPath("ckpt_busy");
            const qBusy = new JobQueue(busyPath);
            try {
                await qBusy.addMany(["b1", "b2", "b3"]);
                const reader = new SQLite(busyPath, { readonly: true });
                try {
                    reader.exec("BEGIN");
                    reader.query("SELECT count(*) FROM dyn_jobs_v1");
                    await qBusy.addMany(["b4", "b5", "b6"]);
                    const ckBusy = await qBusy.checkpoint("truncate");
                    a.expect(ckBusy.busy).toBe(true);
                    reader.exec("COMMIT");
                } finally {
                    reader.close();
                }
                const ckFree = await qBusy.checkpoint("truncate");
                a.expect(ckFree.busy).toBe(false);
                a.expect(ckFree.checkpointed).toBe(ckFree.log);
            } finally {
                await qBusy.close();
            }

            // 7. verify() detects corrupted SQLite B-tree pages on disk
            const badPath = nextDbPath("verify_corrupt");
            const qBad = new JobQueue(badPath);
            await qBad.addMany(Array.from({ length: 100 }, (_, i) => `row-${i}-${"z".repeat(128)}`));
            await qBad.checkpoint("truncate");
            await qBad.close();

            const bytes = new Uint8Array(readFile(badPath, { bytes: true }));
            a.expect(bytes.length).toBeGreaterThanOrEqual(16384);
            // Corrupt page 2 (offset 8192) B-tree header bytes while keeping page 1 header readable
            for (let k = 8192; k < 8256; k++) bytes[k] ^= 0xff;
            writeFile(badPath, bytes);

            const qCheckBad = new JobQueue(badPath);
            try {
                const vr = await qCheckBad.verify();
                a.expect(vr.ok).toBe(false);
                a.expect(vr.detail.length).toBeGreaterThan(0);
                a.expect(vr.detail).not.toBe("ok");
            } finally {
                await qCheckBad.close();
            }
        });
    });
});

await m.run();
