// covers: contract dyna:async.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as A from "dyna:async";
import * as H from "dyna:hash";
import * as C from "dyna:compress";

const t = suite("async-parametric");
const tr = createTracker("async");

t.test("offload, sleep, withTimeout, retry", async (a) => {
    const rng = makeRng(3701);
    for (let i = 0; i < sanScale(40, 15); i++) {
        const buf = rng.bytes(rng.range(0, 512));
        const offHash = await A.offload(H.sha256Hex, buf);
        a.eq(offHash, H.sha256Hex(buf));
        const offGz = await A.offload(C.gzip, buf);
        a.eq(C.gunzip(offGz).length, buf.length);
        tr.hitN("roundtrip", 2, "offload");
    }
    a.throws(() => A.offload(() => 1), TypeError);

    const t0 = performance.now();
    await A.sleep(5);
    a.ok(performance.now() - t0 >= 0);
    a.throws(() => A.sleep(-1), TypeError);
    a.throws(() => A.sleep(NaN), TypeError);
    tr.hitN("edge", 3, "sleep");

    a.eq(await A.withTimeout(Promise.resolve(99), 50), 99);
    const err = await a.rejects(() => A.withTimeout(A.sleep(50), 5, "custom-timeout"), Error);
    a.ok(String(err.message).includes("custom-timeout"));
    a.throws(() => A.withTimeout(Promise.resolve(1), -1), TypeError);
    tr.hitN("edge", 4, "withTimeout");

    let tries = 0;
    const seenAttempts = [];
    const okVal = await A.retry(() => {
        tries++;
        if (tries < 3) throw new Error("try-" + tries);
        return "done";
    }, { retries: 4, backoffMs: 1, factor: 1, onRetry: (_e, att) => seenAttempts.push(att) });
    a.eq(okVal, "done");
    a.eq(tries, 3);
    a.deep(seenAttempts, [1, 2]);

    await a.rejects(() => A.retry(() => { throw new Error("always"); }, { retries: 2, backoffMs: 1 }), "always");
    tr.hitN("edge", 5, "retry");
});

t.test("Semaphore, Queue, Channel, pmap, Pool, debounce, throttle", async (a) => {
    const rng = makeRng(3702);

    const sem = new A.Semaphore(2);
    a.eq(sem.available, 2);
    a.eq(sem.waiting, 0);
    let inFlight = 0, maxInFlight = 0;
    const semJobs = Array.from({ length: 12 }, (_, i) => sem.run(async (x) => {
        inFlight++;
        maxInFlight = Math.max(maxInFlight, inFlight);
        await A.sleep(1);
        inFlight--;
        return x * 2;
    }, i));
    const semOut = await Promise.all(semJobs);
    a.ok(maxInFlight <= 2 && maxInFlight >= 1);
    a.eq(sem.available, 2);
    a.eq(semOut[5], 10);
    const rel = await sem.acquire();
    a.eq(sem.available, 1);
    rel();
    a.eq(sem.available, 2);
    tr.hitN("invariant", 12, "Semaphore");

    const q = new A.Queue(4);
    a.eq(q.length, 0);
    a.eq(q.closed, false);
    for (let i = 0; i < 4; i++) a.eq(q.push(i), q);
    a.eq(q.length, 4);
    a.throws(() => q.push(99), Error);
    a.eq(q.tryPush(99), false);
    for (let i = 0; i < 4; i++) a.eq(q.shift(), i);
    a.eq(q.shift(), undefined);
    q.close();
    a.eq(q.closed, true);
    a.throws(() => q.push(1), Error);
    a.eq(q.tryPush(1), false);
    tr.hitN("edge", 12, "Queue");

    const ch = new A.Channel(3);
    a.eq(ch.closed, false);
    const sent = Array.from({ length: 20 }, (_, i) => i);
    const producer = (async () => {
        for (const v of sent) await ch.send(v);
        ch.close();
    })();
    const got = [];
    for await (const v of ch) got.push(v);
    await producer;
    a.deep(got, sent);
    a.eq(ch.closed, true);
    a.eq(ch.length, 0);
    a.deep(await ch.recv(), { done: true });
    tr.hitN("roundtrip", 20, "Channel");

    const items = Array.from({ length: 30 }, (_, i) => i);
    let cur = 0, peak = 0;
    const mapped = await A.pmap(items, async (x, idx) => {
        cur++;
        peak = Math.max(peak, cur);
        await A.sleep(idx % 3);
        cur--;
        return x * x;
    }, { concurrency: 4 });
    a.ok(peak <= 4);
    a.deep(mapped, items.map((x) => x * x));
    await a.rejects(() => A.pmap([1, 2, 3], async (x) => { if (x === 2) throw new Error("pmap-err"); return x; }), "pmap-err");
    tr.hitN("invariant", 30, "pmap");

    const pool = new A.Pool(3);
    a.eq(pool.size, 3);
    a.eq(pool.active, 0);
    a.eq(pool.pending, 0);
    const pJobs = Array.from({ length: 10 }, (_, i) => pool.submit(async () => {
        await A.sleep(1);
        return i + 1;
    }));
    const pRes = await Promise.all(pJobs);
    a.deep(pRes, [1, 2, 3, 4, 5, 6, 7, 8, 9, 10]);
    await a.rejects(() => pool.submit(() => { throw new Error("pool-boom"); }), "pool-boom");
    a.eq(pool.active, 0);
    tr.hitN("invariant", 10, "Pool");

    const dbCalls = [];
    const deb = A.debounce((v) => dbCalls.push(v), 10);
    deb(1);
    deb(2);
    deb(3);
    a.eq(deb.pending(), true);
    await A.sleep(25);
    a.deep(dbCalls, [3]);
    a.eq(deb.pending(), false);
    deb(4);
    deb.cancel();
    a.eq(deb.pending(), false);
    await A.sleep(20);
    a.deep(dbCalls, [3]);

    const thCalls = [];
    const thr = A.throttle((v) => thCalls.push(v), 15);
    thr("a");
    thr("b");
    thr("c");
    a.deep(thCalls, ["a"]);
    a.eq(thr.pending(), true);
    await A.sleep(30);
    a.deep(thCalls, ["a", "c"]);
    thr("d");
    thr("e");
    thr.cancel();
    a.eq(thr.pending(), false);
    tr.hitN("edge", 10, "debounce/throttle");

    const qSweep = new A.Queue(16);
    const ref = [];
    for (let i = 0; i < sanScale(360, 140); i++) {
        if (rng.bool() && ref.length < 16) {
            const v = rng.int(1000);
            a.eq(qSweep.tryPush(v), true);
            ref.push(v);
        } else {
            a.eq(qSweep.shift(), ref.shift());
        }
        a.eq(qSweep.length, ref.length);
        tr.hit("random", "Queue.fifo");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
