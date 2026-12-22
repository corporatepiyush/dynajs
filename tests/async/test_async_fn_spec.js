// covers: contract dyna:async.* -- spec for offload, sleep, withTimeout, retry, Semaphore, Queue, Channel, pmap, Pool
import {
    offload,
    sleep,
    withTimeout,
    retry,
    Semaphore,
    Queue,
    Channel,
    pmap,
    Pool,
    debounce,
    throttle,
} from "dyna:async";
import { gzip } from "dyna:compress";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:async");

// ============================================================================
// offload
// ============================================================================
m.fn("offload", (t) => {
    t.it("runs offloadable native functions off-thread and read-locks input bytes zero-copy", async (a) => {
        const input = new Uint8Array([1, 2, 3, 4, 5, 6, 7, 8]);
        const expected = gzip(input);
        const p = offload(gzip, input);
        // Zero-copy read-lock: reading stays allowed, mutating while in flight throws TypeError.
        a.expect(input[0]).toBe(1);
        a.expect(() => input.fill(0xff)).toThrow(TypeError);
        const got = await p;
        a.expect(got).toEqual(expected);
        // Writable again once the offloaded op settles.
        input.fill(0xff);
        a.expect(input[0]).toBe(0xff);

        const batch = await Promise.all([
            offload(gzip, new TextEncoder().encode("alpha")),
            offload(gzip, new TextEncoder().encode("beta")),
            offload(gzip, new TextEncoder().encode("gamma")),
        ]);
        a.expect(batch[0]).toEqual(gzip(new TextEncoder().encode("alpha")));
        a.expect(batch[1]).toEqual(gzip(new TextEncoder().encode("beta")));
        a.expect(batch[2]).toEqual(gzip(new TextEncoder().encode("gamma")));
    });

    t.it("rejects non-native JS functions, non-functions, and propagates native errors", async (a) => {
        a.expect(() => offload(() => 42)).toThrow(TypeError);
        a.expect(() => offload(null)).toThrow(TypeError);
        a.expect(() => offload(123)).toThrow(TypeError);
        a.expect(() => offload()).toThrow(TypeError);
        await a.rejects(() => offload(gzip, 12345), TypeError);
        verify.hostileArgs(a, (x) => offload(x));
        verify.prototypeIntegrity(a, () => {
            a.expect(() => offload(() => {})).toThrow(TypeError);
        });
    });
});

// ============================================================================
// sleep
// ============================================================================
m.fn("sleep", (t) => {
    t.it("resolves to undefined for valid finite non-negative delays", async (a) => {
        const r0 = await sleep(0);
        a.expect(r0).toBeUndefined();
        const r1 = await sleep(1);
        a.expect(r1).toBeUndefined();
    });

    t.it("throws TypeError synchronously on invalid delays", (a) => {
        const bad = [-1, -0.001, NaN, Infinity, -Infinity, "5", null, undefined, {}, []];
        for (const v of bad) {
            a.expect(() => sleep(v)).toThrow(TypeError);
        }
        verify.hostileArgs(a, (x) => sleep(x));
    });
});

// ============================================================================
// withTimeout
// ============================================================================
m.fn("withTimeout", (t) => {
    t.it("resolves or rejects with the inner promise when settled before deadline", async (a) => {
        const v = await withTimeout(Promise.resolve("ok"), 500);
        a.expect(v).toBe("ok");

        const thenable = {
            then(resolve) {
                resolve(77);
            },
        };
        a.expect(await withTimeout(thenable, 500)).toBe(77);

        const boom = new Error("inner-fail");
        let caught = null;
        try {
            await withTimeout(Promise.reject(boom), 500);
        } catch (err) {
            caught = err;
        }
        a.expect(caught).toBe(boom);
    });

    t.it("rejects on expiry with optional custom reason and suppresses late inner rejection", async (a) => {
        const never = new Promise(() => {});
        await a.rejects(() => withTimeout(never, 2), Error);

        let customErr = null;
        try {
            await withTimeout(new Promise(() => {}), 2, "custom deadline exceeded");
        } catch (err) {
            customErr = err;
        }
        a.expect(customErr).toBeInstanceOf(Error);
        a.expect(customErr.message).toContain("custom deadline exceeded");

        // Late rejection after timeout must not become an unhandled rejection.
        let rejectLate = null;
        const late = new Promise((_res, rej) => {
            rejectLate = rej;
        });
        await a.rejects(() => withTimeout(late, 2, "timed out"), /timed out/);
        rejectLate(new Error("late boom"));
        await sleep(5);
        a.ok(true, "late rejection absorbed cleanly");
    });

    t.it("validates arguments synchronously", (a) => {
        a.expect(() => withTimeout(Promise.resolve(1), -1)).toThrow(TypeError);
        a.expect(() => withTimeout(Promise.resolve(1), NaN)).toThrow(TypeError);
        a.expect(() => withTimeout(Promise.resolve(1), Infinity)).toThrow(TypeError);
        a.expect(() => withTimeout(Promise.resolve(1), "10")).toThrow(TypeError);
        verify.hostileArgs(a, (x) => withTimeout(Promise.resolve(1), x));
    });
});

// ============================================================================
// retry
// ============================================================================
m.fn("retry", (t) => {
    t.it("retries failing attempts, invokes onRetry, and resolves on success", async (a) => {
        let calls = 0;
        const seen = [];
        const out = await retry(
            async () => {
                calls++;
                if (calls < 3) throw new Error(`fail-${calls}`);
                return "done";
            },
            {
                retries: 4,
                backoffMs: 0,
                factor: 2,
                onRetry(err, attempt) {
                    seen.push([err.message, attempt]);
                },
            }
        );
        a.expect(out).toBe("done");
        a.expect(calls).toBe(3);
        a.expect(seen.length).toBe(2);
        a.expect(seen[0][0]).toBe("fail-1");
        a.expect(seen[1][0]).toBe("fail-2");
    });

    t.it("supports sync return values, retries: 0, and surfaces the LAST error", async (a) => {
        const syncVal = await retry(() => 123, { retries: 0, backoffMs: 0 });
        a.expect(syncVal).toBe(123);

        let n = 0;
        let lastErr = null;
        try {
            await retry(
                () => {
                    n++;
                    throw new Error(`attempt-${n}`);
                },
                { retries: 2, backoffMs: 0, factor: 1 }
            );
        } catch (err) {
            lastErr = err;
        }
        a.expect(n).toBe(3);
        a.expect(lastErr).toBeInstanceOf(Error);
        a.expect(lastErr.message).toBe("attempt-3");
    });

    t.it("validates fn and RetryOptions strictly", (a) => {
        a.expect(() => retry(123)).toThrow(TypeError);
        a.expect(() => retry(() => 1, { retries: -1 })).toThrow(TypeError);
        a.expect(() => retry(() => 1, { retries: 1.5 })).toThrow(TypeError);
        a.expect(() => retry(() => 1, { retries: 2147483648 })).toThrow(TypeError);
        a.expect(() => retry(() => 1, { backoffMs: -1 })).toThrow(TypeError);
        a.expect(() => retry(() => 1, { backoffMs: NaN })).toThrow(TypeError);
        a.expect(() => retry(() => 1, { backoffMs: Infinity })).toThrow(TypeError);
        a.expect(() => retry(() => 1, { factor: -1 })).toThrow(TypeError);
        a.expect(() => retry(() => 1, { factor: NaN })).toThrow(TypeError);
        a.expect(() => retry(() => 1, { onRetry: "nope" })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => retry(x));
    });
});

// ============================================================================
// Semaphore
// ============================================================================
m.cls("Semaphore", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates permit count and requires new", (a) => {
            const s = new Semaphore(3);
            a.expect(s.available).toBe(3);
            a.expect(s.waiting).toBe(0);

            a.expect(() => Semaphore(1)).toThrow(TypeError);
            for (const bad of [0, -1, 1.5, NaN, Infinity, 2147483648, "2", null, undefined]) {
                a.expect(() => new Semaphore(bad)).toThrow(TypeError);
            }
            verify.hostileArgs(a, (x) => new Semaphore(x));
        });
    });

    c.fn("acquire", (t) => {
        t.it("enforces FIFO direct hand-off and idempotent release", async (a) => {
            const sem = new Semaphore(1);
            const r1 = await sem.acquire();
            a.expect(sem.available).toBe(0);
            a.expect(sem.waiting).toBe(0);

            const order = [];
            const p2 = sem.acquire().then((rel) => {
                order.push(2);
                return rel;
            });
            const p3 = sem.acquire().then((rel) => {
                order.push(3);
                return rel;
            });
            a.expect(sem.waiting).toBe(2);

            r1();
            // Repeated release call must be idempotent and not inflate available permits.
            r1();
            const r2 = await p2;
            a.expect(sem.available).toBe(0);
            a.expect(sem.waiting).toBe(1);

            r2();
            const r3 = await p3;
            a.expect(order).toEqual([2, 3]);
            a.expect(sem.waiting).toBe(0);
            r3();
            a.expect(sem.available).toBe(1);
        });
    });

    c.fn("run", (t) => {
        t.it("bounds concurrency, forwards args, and releases on sync throw or async rejection", async (a) => {
            const sem = new Semaphore(2);
            let active = 0;
            let peak = 0;

            const jobs = Array.from({ length: 8 }, (_, i) =>
                sem.run(async (x, y) => {
                    active++;
                    if (active > peak) peak = active;
                    await Promise.resolve();
                    active--;
                    return x * 10 + y;
                }, i, 5)
            );
            const results = await Promise.all(jobs);
            a.expect(peak).toBe(2);
            a.expect(results).toEqual([5, 15, 25, 35, 45, 55, 65, 75]);
            a.expect(sem.available).toBe(2);

            await a.rejects(
                () =>
                    sem.run(() => {
                        throw new Error("sync-err");
                    }),
                /sync-err/
            );
            a.expect(sem.available).toBe(2);

            await a.rejects(
                () =>
                    sem.run(async () => {
                        await Promise.resolve();
                        throw new Error("async-err");
                    }),
                /async-err/
            );
            a.expect(sem.available).toBe(2);

            await a.rejects(() => sem.run(123), TypeError);
            verify.prototypeIntegrity(a, () => {
                const s2 = new Semaphore(1);
                a.expect(s2.available).toBe(1);
            });
        });
    });
});

// ============================================================================
// Queue
// ============================================================================
m.cls("Queue", (c) => {
    c.fn("constructor", (t) => {
        t.it("supports default, finite, and Infinity capacity and validates bounds", (a) => {
            const qDefault = new Queue();
            a.expect(qDefault.length).toBe(0);
            a.expect(qDefault.closed).toBe(false);

            const qInf = new Queue(Infinity);
            a.expect(qInf.length).toBe(0);

            const qCap = new Queue(2);
            a.expect(qCap.length).toBe(0);

            a.expect(() => Queue(2)).toThrow(TypeError);
            a.expect(() => new Queue(0)).toThrow(RangeError);
            a.expect(() => new Queue(-1)).toThrow(RangeError);
            a.expect(() => new Queue(1.5)).toThrow(RangeError);
            a.expect(() => new Queue(NaN)).toThrow(TypeError);
            a.expect(() => new Queue(2147483648)).toThrow(RangeError);
            verify.hostileArgs(a, (x) => new Queue(x));
        });
    });

    c.fn("push_tryPush_shift_close", (t) => {
        t.it("preserves FIFO order, enforces capacity, and freezes on close", (a) => {
            const q = new Queue(2);
            a.expect(q.shift()).toBeUndefined();
            a.expect(q.push("a")).toBe(q);
            a.expect(q.tryPush("b")).toBe(true);
            a.expect(q.length).toBe(2);

            a.expect(q.tryPush("c")).toBe(false);
            a.expect(() => q.push("c")).toThrow();

            a.expect(q.shift()).toBe("a");
            a.expect(q.length).toBe(1);

            q.close();
            a.expect(q.closed).toBe(true);
            // Closing again is idempotent.
            q.close();
            a.expect(q.tryPush("d")).toBe(false);
            a.expect(() => q.push("d")).toThrow();

            // Remaining items still drain after close.
            a.expect(q.shift()).toBe("b");
            a.expect(q.length).toBe(0);
            a.expect(q.shift()).toBeUndefined();
        });

        t.it("matches a reference FIFO model under randomized state-machine operations", (a) => {
            const CAP = 5;
            verify.stateMachine(a, {
                create: () => new Queue(CAP),
                model: () => ({ items: [], closed: false }),
                trials: 20,
                steps: 40,
                seed: 20261216,
                commands: [
                    {
                        name: "push",
                        run(sut, model, rng, assert) {
                            const v = rng.int(-100, 100);
                            if (model.closed || model.items.length >= CAP) {
                                assert.expect(() => sut.push(v)).toThrow();
                            } else {
                                const ret = sut.push(v);
                                model.items.push(v);
                                assert.expect(ret).toBe(sut);
                            }
                        },
                    },
                    {
                        name: "tryPush",
                        run(sut, model, rng, assert) {
                            const v = rng.int(-100, 100);
                            const ok = sut.tryPush(v);
                            if (model.closed || model.items.length >= CAP) {
                                assert.expect(ok).toBe(false);
                            } else {
                                model.items.push(v);
                                assert.expect(ok).toBe(true);
                            }
                        },
                    },
                    {
                        name: "shift",
                        run(sut, model, _rng, assert) {
                            const got = sut.shift();
                            const want = model.items.length > 0 ? model.items.shift() : undefined;
                            assert.expect(got).toBe(want);
                        },
                    },
                    {
                        name: "close",
                        run(sut, model, rng) {
                            if (rng.bool(0.15)) {
                                sut.close();
                                model.closed = true;
                            }
                        },
                    },
                ],
                invariant(sut, model, assert) {
                    assert.expect(sut.length).toBe(model.items.length);
                    assert.expect(sut.closed).toBe(model.closed);
                },
            });
            verify.prototypeIntegrity(a, () => {
                const q = new Queue(2);
                q.push(1);
                q.shift();
                q.close();
            });
        });
    });
});

// ============================================================================
// Channel
// ============================================================================
m.cls("Channel", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates capacity and requires new", (a) => {
            const ch = new Channel();
            a.expect(ch.length).toBe(0);
            a.expect(ch.closed).toBe(false);

            const chInf = new Channel(Infinity);
            a.expect(chInf.length).toBe(0);

            a.expect(() => Channel(1)).toThrow(TypeError);
            a.expect(() => new Channel(0)).toThrow(RangeError);
            a.expect(() => new Channel(-2)).toThrow(RangeError);
            a.expect(() => new Channel(1.25)).toThrow(RangeError);
            a.expect(() => new Channel(NaN)).toThrow(TypeError);
            a.expect(() => new Channel(2147483648)).toThrow(RangeError);
            verify.hostileArgs(a, (x) => new Channel(x));
        });
    });

    c.fn("send_recv_close", (t) => {
        t.it("backpressures senders at capacity, drains on recv, and resolves done after close", async (a) => {
            const ch = new Channel(2);
            await ch.send("first");
            await ch.send("second");
            a.expect(ch.length).toBe(2);

            let thirdSent = false;
            const pThird = ch.send("third").then(() => {
                thirdSent = true;
            });
            await Promise.resolve();
            a.expect(thirdSent).toBe(false);

            a.expect(await ch.recv()).toEqual({ value: "first", done: false });
            await pThird;
            a.expect(thirdSent).toBe(true);

            ch.close();
            a.expect(ch.closed).toBe(true);
            ch.close();

            await a.rejects(() => ch.send("after-close"), Error);

            a.expect(await ch.recv()).toEqual({ value: "second", done: false });
            a.expect(await ch.recv()).toEqual({ value: "third", done: false });
            a.expect(await ch.recv()).toEqual({ done: true });
        });

        t.it("wakes waiting receiver with done and rejects waiting sender on close", async (a) => {
            const chEmpty = new Channel(1);
            const waitingRecv = chEmpty.recv();
            chEmpty.close();
            a.expect(await waitingRecv).toEqual({ done: true });

            const chFull = new Channel(1);
            await chFull.send(1);
            const blockedSend = chFull.send(2);
            chFull.close();
            await a.rejects(() => blockedSend, Error);
        });
    });

    c.fn("asyncIterator", (t) => {
        t.it("iterates MPSC items and rejects a second concurrent consumer", async (a) => {
            const ch = new Channel(2);
            const producer1 = (async () => {
                await ch.send("p1-a");
                await ch.send("p1-b");
            })();
            const producer2 = (async () => {
                await ch.send("p2-a");
                await ch.send("p2-b");
            })();

            const collected = [];
            const consumer = (async () => {
                for await (const item of ch) {
                    collected.push(item);
                }
            })();

            await Promise.all([producer1, producer2]);
            ch.close();
            await consumer;

            a.expect(collected.length).toBe(4);
            a.expect(collected.slice().sort()).toEqual(["p1-a", "p1-b", "p2-a", "p2-b"]);

            // Single-consumer guard: concurrent for-await must fail with TypeError.
            const ch2 = new Channel(2);
            const it1 = ch2[Symbol.asyncIterator]();
            const firstNext = it1.next();
            let secondErr = null;
            try {
                for await (const _x of ch2) {
                    break;
                }
            } catch (err) {
                secondErr = err;
            }
            a.expect(secondErr).toBeInstanceOf(TypeError);
            ch2.close();
            a.expect(await firstNext).toEqual({ done: true });

            verify.prototypeIntegrity(a, () => {
                const c3 = new Channel(1);
                c3.close();
            });
        });
    });
});

// ============================================================================
// pmap
// ============================================================================
m.fn("pmap", (t) => {
    t.it("preserves item order under bounded concurrency and handles empty input", async (a) => {
        a.expect(await pmap([], (x) => x)).toEqual([]);

        let active = 0;
        let peak = 0;
        const items = [10, 20, 30, 40, 50, 60];
        const out = await pmap(
            items,
            async (item, idx, arr) => {
                a.expect(arr).toBe(items);
                active++;
                if (active > peak) peak = active;
                // Reverse microtask depth so later items finish earlier.
                for (let k = items.length - idx; k > 0; k--) {
                    await Promise.resolve();
                }
                active--;
                return `${idx}:${item}`;
            },
            { concurrency: 2 }
        );
        a.expect(peak).toBe(2);
        a.expect(out).toEqual(["0:10", "1:20", "2:30", "3:40", "4:50", "5:60"]);
    });

    t.it("surfaces first rejection and validates arguments strictly", async (a) => {
        await a.rejects(
            () =>
                pmap(
                    [1, 2, 3, 4],
                    async (x) => {
                        if (x === 2) throw new Error("boom-2");
                        await Promise.resolve();
                        if (x === 3) throw new Error("boom-3");
                        return x;
                    },
                    { concurrency: 2 }
                ),
            /boom-2/
        );

        a.expect(() => pmap(null, (x) => x)).toThrow(TypeError);
        a.expect(() => pmap([1], "not-fn")).toThrow(TypeError);
        a.expect(() => pmap([1], (x) => x, { concurrency: 0 })).toThrow(TypeError);
        a.expect(() => pmap([1], (x) => x, { concurrency: -1 })).toThrow(TypeError);
        a.expect(() => pmap([1], (x) => x, { concurrency: 1.5 })).toThrow(TypeError);
        a.expect(() => pmap([1], (x) => x, { concurrency: 2147483648 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => pmap(x, (v) => v));
    });
});

// ============================================================================
// Pool
// ============================================================================
m.cls("Pool", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates size and requires new", (a) => {
            const p = new Pool(3);
            a.expect(p.size).toBe(3);
            a.expect(p.active).toBe(0);
            a.expect(p.pending).toBe(0);

            a.expect(() => Pool(2)).toThrow(TypeError);
            for (const bad of [0, -1, 1.5, NaN, Infinity, 2147483648, "2", null, undefined]) {
                a.expect(() => new Pool(bad)).toThrow(TypeError);
            }
            verify.hostileArgs(a, (x) => new Pool(x));
        });
    });

    c.fn("submit", (t) => {
        t.it("schedules jobs up to size, tracks active/pending, and frees slots on failure", async (a) => {
            const pool = new Pool(2);
            const resolvers = [];
            const makeDeferred = () => {
                let res;
                const pr = new Promise((r) => {
                    res = r;
                });
                resolvers.push(res);
                return pr;
            };

            const p1 = pool.submit(() => makeDeferred());
            const p2 = pool.submit(() => makeDeferred());
            const p3 = pool.submit(() => "third");
            const p4 = pool.submit(() => {
                throw new Error("slot-err");
            });
            const p4Caught = p4.then(
                () => null,
                (err) => err
            );

            a.expect(pool.active).toBe(2);
            a.expect(pool.pending).toBe(2);
            await Promise.resolve();

            resolvers[0]("first");
            a.expect(await p1).toBe("first");

            resolvers[1]("second");
            a.expect(await p2).toBe("second");
            a.expect(await p3).toBe("third");
            const p4Err = await p4Caught;
            a.expect(p4Err).toBeInstanceOf(Error);
            a.expect(p4Err.message).toBe("slot-err");

            a.expect(pool.active).toBe(0);
            a.expect(pool.pending).toBe(0);

            // Pool remains healthy after job failures.
            const p5 = await pool.submit(async () => 99);
            a.expect(p5).toBe(99);

            a.expect(() => pool.submit(123)).toThrow(TypeError);
            verify.prototypeIntegrity(a, () => {
                const p = new Pool(1);
                a.expect(p.size).toBe(1);
            });
        });
    });
});

// ============================================================================
// debounce
// ============================================================================
m.fn("debounce", (t) => {
    t.it("coalesces rapid calls on trailing edge, preserves this/args, and supports pending/cancel", async (a) => {
        const calls = [];
        let resolveDone;
        const done = new Promise((r) => {
            resolveDone = r;
        });

        const fn = debounce(function (x, y) {
            calls.push({ self: this, x, y });
            resolveDone();
        }, 10);

        a.expect(fn.pending()).toBe(false);
        const ctx1 = { id: 1 };
        const ctx2 = { id: 2 };
        fn.call(ctx1, "a", 1);
        a.expect(fn.pending()).toBe(true);
        fn.apply(ctx2, ["b", 2]);
        a.expect(fn.pending()).toBe(true);

        await done;
        a.expect(fn.pending()).toBe(false);
        a.expect(calls.length).toBe(1);
        a.expect(calls[0].self).toBe(ctx2);
        a.expect(calls[0].x).toBe("b");
        a.expect(calls[0].y).toBe(2);

        // cancel() drops pending invocation.
        let cancelledRan = false;
        const fn2 = debounce(() => {
            cancelledRan = true;
        }, 10);
        fn2();
        a.expect(fn2.pending()).toBe(true);
        fn2.cancel();
        a.expect(fn2.pending()).toBe(false);
        await sleep(25);
        a.expect(cancelledRan).toBe(false);
    });

    t.it("validates fn and ms synchronously", (a) => {
        a.expect(() => debounce(123, 10)).toThrow(TypeError);
        for (const bad of [-1, NaN, Infinity, -Infinity, "5", null, undefined]) {
            a.expect(() => debounce(() => {}, bad)).toThrow(TypeError);
        }
        verify.hostileArgs(a, (x) => debounce(x, 10));
    });
});

// ============================================================================
// throttle
// ============================================================================
m.fn("throttle", (t) => {
    t.it("runs leading call immediately, coalesces trailing call, and supports pending/cancel", async (a) => {
        const calls = [];
        let resolveTrailing;
        const trailingDone = new Promise((r) => {
            resolveTrailing = r;
        });

        const fn = throttle(function (v) {
            calls.push({ self: this, v });
            if (calls.length === 2) resolveTrailing();
        }, 15);

        const c1 = { tag: "lead" };
        const c2 = { tag: "mid" };
        const c3 = { tag: "trail" };

        a.expect(fn.pending()).toBe(false);
        fn.call(c1, 1);
        a.expect(calls.length).toBe(1);
        a.expect(calls[0].self).toBe(c1);
        a.expect(calls[0].v).toBe(1);
        a.expect(fn.pending()).toBe(false);

        fn.call(c2, 2);
        fn.call(c3, 3);
        a.expect(calls.length).toBe(1);
        a.expect(fn.pending()).toBe(true);

        await trailingDone;
        a.expect(fn.pending()).toBe(false);
        a.expect(calls.length).toBe(2);
        a.expect(calls[1].self).toBe(c3);
        a.expect(calls[1].v).toBe(3);

        // cancel() drops pending trailing call.
        let count = 0;
        const fn2 = throttle(() => {
            count++;
        }, 15);
        fn2();
        fn2();
        a.expect(count).toBe(1);
        a.expect(fn2.pending()).toBe(true);
        fn2.cancel();
        a.expect(fn2.pending()).toBe(false);
        await sleep(30);
        a.expect(count).toBe(1);
    });

    t.it("validates fn and ms synchronously", (a) => {
        a.expect(() => throttle(null, 10)).toThrow(TypeError);
        for (const bad of [-1, NaN, Infinity, -Infinity, "5", null, undefined]) {
            a.expect(() => throttle(() => {}, bad)).toThrow(TypeError);
        }
        verify.hostileArgs(a, (x) => throttle(x, 10));
    });
});

m.run();
