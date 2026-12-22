// covers: c:src/builtins/builtin-atomics.c -- Atomics.notify wakes exactly `count` waiters of the notified index, oldest first,
// returns how many it woke, and leaves waiters of other indexes asleep. Mutants (red): no cond signal, ignore the count limit,
// leave a woken waiter marked linked.
import { suite } from "../lib/kit.js";

const t = suite("atomics_notify_workers");
const nap = (ms) => new Promise((res) => setTimeout(res, ms));

async function until(pred, ms) {
    const end = Date.now() + ms;
    while (!pred() && Date.now() < end) await nap(5);
    return pred();
}

t.test("notify wakes exactly count waiters of the index and reports them", async (a) => {
    const ia = new Int32Array(new SharedArrayBuffer(16));
    const plan = [0, 0, 0, 1];
    let waiting = 0;
    const results = [];
    const ws = plan.map((idx, id) => {
        const w = new Worker("./atomics_notify_worker.js");
        w.onmessage = (e) => {
            if (e.data.type === "waiting") waiting++;
            else results.push({ id: e.data.id, r: e.data.r });
        };
        w.postMessage({ sab: ia.buffer, idx, id, timeoutMs: 6000 });
        return w;
    });
    try {
        a.must(await until(() => waiting === plan.length, 10000), "all four workers reached their wait");
        a.eq(Atomics.notify(ia, 0, 0), 0, "count 0 wakes nobody");
        let woke = 0;
        const end = Date.now() + 10000;
        while (woke < 2 && Date.now() < end) {
            const n = Atomics.notify(ia, 0, 2 - woke);
            a.ok(n >= 0 && n <= 2 - woke, "a notify never wakes more than the count left: " + n);
            woke += n;
            if (n === 0) await nap(5);
        }
        a.eq(woke, 2, "two waiters woken by count 2");
        a.ok(await until(() => results.length === 2, 3000), "the two woken workers answered");
        await nap(300);
        a.eq(results.length, 2, "only the two woken workers answered");
        a.ok(results.every((x) => x.r === "ok" && plan[x.id] === 0), "both woken workers were index-0 waiters and got ok");
        woke = 0;
        const end2 = Date.now() + 10000;
        while (woke < 1 && Date.now() < end2) {
            const n = Atomics.notify(ia, 0);
            woke += n;
            if (n === 0) await nap(5);
        }
        a.eq(woke, 1, "an uncapped notify wakes the last index-0 waiter");
        a.ok(await until(() => results.length === 3, 3000), "the third answered");
        await nap(300);
        a.eq(results.length, 3, "the index-1 waiter stays asleep");
        a.eq(Atomics.notify(ia, 2), 0, "an index with no waiter reports 0");
        a.eq(Atomics.notify(ia, 1), 1, "the index-1 waiter wakes");
        a.ok(await until(() => results.length === 4, 3000), "the fourth answered");
        a.ok(results.every((x) => x.r === "ok"), "every worker was woken, none timed out");
    } finally {
        for (const w of ws) w.onmessage = null;
    }
});

await t.run();
