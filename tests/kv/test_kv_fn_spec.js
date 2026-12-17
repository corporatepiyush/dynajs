// covers: contract dyna:kv.* -- function-level spec for KV, KVSnapshot, MVCC isolation, stateMachine + reopen durability, and adversarial checks
import { KV, KVSnapshot } from "dyna:kv";
import { Path, makeTempDir, removeAll } from "dyna:file";
import { describeModule, verify } from "dyna:test";

const m = describeModule("dyna:kv");
const dec = new TextDecoder();
const s = (u8) => (u8 === undefined ? undefined : dec.decode(u8));

let rootDir = null;
let dirSeq = 0;
function nextDir(prefix = "kv") {
    return makeTempDir(`${prefix}_${++dirSeq}_`, rootDir);
}

m.beforeAll(() => {
    rootDir = makeTempDir("dyna-kv-spec-");
});

m.afterAll(() => {
    if (rootDir) {
        removeAll(rootDir);
        rootDir = null;
    }
});

// ============================================================================
// KV class
// ============================================================================
m.cls("KV", (c) => {
    c.fn("open", (t) => {
        t.it("opens with string or Path and validates strict option bags", async (a) => {
            const d1 = nextDir("open1");
            const kv1 = await KV.open(new Path(d1), {
                flushBytes: 4096,
                cacheBytes: 16384,
                blockSize: 1024,
                bloomBits: 10,
                l0Trigger: 2,
                l0Stop: 6,
                levelBytes: 16384,
                levelMult: 4,
                tableBytes: 4096,
                manifestBytes: 4096,
                background: false,
            });
            a.expect(kv1.closed).toBe(false);
            await kv1.close();
            a.expect(kv1.closed).toBe(true);

            const d2 = nextDir("open2");
            await a.rejects(() => KV.open(d2, { bogusOption: 123 }), TypeError);
        });
    });

    c.fn("put", (t) => {
        t.it("stores string, empty, and binary keys/values with sync option and reads back via get/has", async (a) => {
            const dir = nextDir("put");
            const kv = await KV.open(dir);
            try {
                a.expect(await kv.get("missing")).toBeUndefined();
                a.expect(await kv.has("missing")).toBe(false);

                await kv.put("alpha", "hello", { sync: true });
                a.expect(s(await kv.get("alpha"))).toBe("hello");
                a.expect(await kv.has("alpha")).toBe(true);

                await kv.put("", new Uint8Array([0, 1, 255]));
                a.expect(Array.from(await kv.get(""))).toEqual([0, 1, 255]);

                const nulKey = new Uint8Array([0x61, 0x00, 0x62, 0xff]);
                await kv.put(nulKey, new Uint8Array([9, 8, 7]).buffer);
                a.expect(Array.from(await kv.get(nulKey))).toEqual([9, 8, 7]);

                // Concurrent synced writes exercise WAL group commit and reopen durability
                const ps = [];
                for (let i = 0; i < 32; i++) {
                    ps.push(kv.put(`gc-${String(i).padStart(2, "0")}`, `val-${i}`, { sync: true }));
                }
                await Promise.all(ps);
                for (let i = 0; i < 32; i++) {
                    a.expect(s(await kv.get(`gc-${String(i).padStart(2, "0")}`))).toBe(`val-${i}`);
                }
            } finally {
                await kv.close();
            }
            const kv2 = await KV.open(dir);
            try {
                for (let i = 0; i < 32; i++) {
                    a.expect(s(await kv2.get(`gc-${String(i).padStart(2, "0")}`))).toBe(`val-${i}`);
                }
            } finally {
                await kv2.close();
            }
        });
    });

    c.fn("del", (t) => {
        t.it("removes existing keys and is a no-op for missing keys", async (a) => {
            const dir = nextDir("del");
            const kv = await KV.open(dir);
            try {
                await kv.put("k1", "v1");
                a.expect(await kv.has("k1")).toBe(true);
                await kv.del("k1", { sync: true });
                a.expect(await kv.has("k1")).toBe(false);
                a.expect(await kv.get("k1")).toBeUndefined();
                await kv.del("never-existed");
                a.expect(await kv.has("never-existed")).toBe(false);
            } finally {
                await kv.close();
            }
        });
    });

    c.fn("batch", (t) => {
        t.it("applies puts and deletes atomically in one WAL batch", async (a) => {
            const dir = nextDir("batch");
            const kv = await KV.open(dir);
            try {
                await kv.batch([
                    { type: "put", key: "k1", value: "v1" },
                    { type: "put", key: "k2", value: "v2" },
                    { type: "put", key: "k3", value: "v3" },
                    { type: "del", key: "k2" },
                ], { sync: true });
                a.expect(s(await kv.get("k1"))).toBe("v1");
                a.expect(await kv.has("k2")).toBe(false);
                a.expect(s(await kv.get("k3"))).toBe("v3");

                await kv.batch([]);
                await a.rejects(() => kv.batch([{ type: "nope", key: "x" }]), TypeError);
            } finally {
                await kv.close();
            }
        });
    });

    c.fn("scan", (t) => {
        t.it("supports prefix, start, end, limit, reverse, and range alias", async (a) => {
            const dir = nextDir("scan");
            const kv = await KV.open(dir);
            try {
                await kv.batch([
                    { type: "put", key: "a:1", value: "1" },
                    { type: "put", key: "a:2", value: "2" },
                    { type: "put", key: "a:3", value: "3" },
                    { type: "put", key: "b:1", value: "4" },
                    { type: "put", key: "b:2", value: "5" },
                ]);

                const all = await kv.scan();
                a.expect(all.map((e) => s(e.key))).toEqual(["a:1", "a:2", "a:3", "b:1", "b:2"]);

                const prefA = await kv.scan({ prefix: "a:" });
                a.expect(prefA.map((e) => s(e.key))).toEqual(["a:1", "a:2", "a:3"]);

                const rev = await kv.range({ prefix: "a:", reverse: true, limit: 2 });
                a.expect(rev.map((e) => s(e.key))).toEqual(["a:3", "a:2"]);

                const bounded = await kv.scan({ start: "a:2", end: "b:2" });
                a.expect(bounded.map((e) => s(e.key))).toEqual(["a:2", "a:3", "b:1"]);

                const combined = await kv.scan({ prefix: "a:", start: "a:2", end: "a:3" });
                a.expect(combined.map((e) => s(e.key))).toEqual(["a:2"]);
            } finally {
                await kv.close();
            }
        });
    });

    c.fn("flush", (t) => {
        t.it("flushes memtable, compacts levels, and reports accurate stats", async (a) => {
            const dir = nextDir("flush");
            const kv = await KV.open(dir, { flushBytes: 1024, cacheBytes: 8192, l0Trigger: 2 });
            try {
                for (let i = 0; i < 40; i++) {
                    await kv.put(`k${String(i).padStart(3, "0")}`, "x".repeat(48));
                }
                await kv.flush();
                const st1 = await kv.stats();
                a.expect(st1.lastSeq).toBeGreaterThanOrEqual(40);
                a.expect(st1.flushes).toBeGreaterThanOrEqual(1);
                a.expect(st1.tables).toBeGreaterThanOrEqual(1);
                a.expect(Array.isArray(st1.levelTables)).toBe(true);
                a.expect(typeof st1.cache.hits).toBe("number");
                a.expect(typeof st1.cache.misses).toBe("number");

                await kv.compact();
                const st2 = await kv.stats();
                a.expect(st2.tableEntries).toBeGreaterThanOrEqual(40);
            } finally {
                await kv.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close, dispose, Symbol.dispose, Symbol.asyncDispose and rejects ops after close", async (a) => {
            const d1 = nextDir("close1");
            const kv1 = await KV.open(d1);
            await kv1.close();
            a.expect(kv1.closed).toBe(true);
            await kv1.close(); // idempotent
            await a.rejects(() => kv1.get("a"), TypeError);
            await a.rejects(() => kv1.put("a", "b"), TypeError);

            const d2 = nextDir("close2");
            let ref2;
            {
                using kv2 = await KV.open(d2);
                ref2 = kv2;
                a.expect(kv2.closed).toBe(false);
            }
            a.expect(ref2.closed).toBe(true);

            const d3 = nextDir("close3");
            let ref3;
            {
                await using kv3 = await KV.open(d3);
                ref3 = kv3;
                a.expect(kv3.closed).toBe(false);
            }
            a.expect(ref3.closed).toBe(true);

            const d4 = nextDir("close4");
            const kv4 = await KV.open(d4);
            kv4.dispose();
            a.expect(kv4.closed).toBe(true);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches JS Map reference model across puts, dels, batches, flush, compact, and reopen durability", async (a) => {
            const KEYS = ["k0", "k1", "k2", "k3", "k4", "k5", "k6", "k7", "k8", "k9", "a:1", "a:2", "b:1"];
            const traces = [];

            // Generate and validate deterministic traces against JS Map model via verify.stateMachine
            verify.stateMachine(a, {
                create() {
                    const trace = { ops: [] };
                    traces.push(trace);
                    return trace;
                },
                model: () => new Map(),
                trials: 3,
                steps: 35,
                seed: 7001,
                commands: [
                    {
                        name: "put",
                        run(sut, ref, rng) {
                            const k = rng.pick(KEYS);
                            const v = `v_${rng.int(0, 999)}`;
                            ref.set(k, v);
                            sut.ops.push({ type: "put", key: k, value: v, expected: new Map(ref) });
                        },
                    },
                    {
                        name: "del",
                        run(sut, ref, rng) {
                            const k = rng.pick(KEYS);
                            ref.delete(k);
                            sut.ops.push({ type: "del", key: k, expected: new Map(ref) });
                        },
                    },
                    {
                        name: "batch",
                        run(sut, ref, rng) {
                            const n = rng.int(1, 3);
                            const batchOps = [];
                            for (let i = 0; i < n; i++) {
                                const k = rng.pick(KEYS);
                                if (rng.bool(0.65)) {
                                    const v = `bv_${rng.int(0, 999)}`;
                                    ref.set(k, v);
                                    batchOps.push({ type: "put", key: k, value: v });
                                } else {
                                    ref.delete(k);
                                    batchOps.push({ type: "del", key: k });
                                }
                            }
                            sut.ops.push({ type: "batch", ops: batchOps, expected: new Map(ref) });
                        },
                    },
                    {
                        name: "flush",
                        run(sut, ref) {
                            sut.ops.push({ type: "flush", expected: new Map(ref) });
                        },
                    },
                    {
                        name: "compact",
                        run(sut, ref) {
                            sut.ops.push({ type: "compact", expected: new Map(ref) });
                        },
                    },
                ],
                invariant(sut, ref, asrt) {
                    asrt.gte(ref.size, 0);
                    asrt.gte(sut.ops.length, 0);
                },
            });

            // Replay every generated trace against real KV + verify reopen durability
            for (const trace of traces) {
                const dir = nextDir("sm");
                let kv = await KV.open(dir, { flushBytes: 512, l0Trigger: 2, cacheBytes: 4096 });
                let finalExpected = new Map();
                try {
                    for (let idx = 0; idx < trace.ops.length; idx++) {
                        const step = trace.ops[idx];
                        if (step.type === "put") {
                            await kv.put(step.key, step.value);
                        } else if (step.type === "del") {
                            await kv.del(step.key);
                        } else if (step.type === "batch") {
                            await kv.batch(step.ops);
                        } else if (step.type === "flush") {
                            await kv.flush();
                        } else if (step.type === "compact") {
                            await kv.compact();
                        }
                        finalExpected = step.expected;

                        // Periodic mid-trace scan verification
                        if (idx % 7 === 0 || idx === trace.ops.length - 1) {
                            const entries = await kv.scan();
                            const gotPairs = entries.map((e) => [s(e.key), s(e.value)]);
                            const wantPairs = Array.from(finalExpected.entries()).sort((x, y) => (x[0] < y[0] ? -1 : x[0] > y[0] ? 1 : 0));
                            a.deep(gotPairs, wantPairs);
                        }
                    }
                    await kv.close();

                    // Reopen durability check
                    kv = await KV.open(dir, { cacheBytes: 4096 });
                    const reopened = await kv.scan();
                    const gotReopen = reopened.map((e) => [s(e.key), s(e.value)]);
                    const wantFinal = Array.from(finalExpected.entries()).sort((x, y) => (x[0] < y[0] ? -1 : x[0] > y[0] ? 1 : 0));
                    a.deep(gotReopen, wantFinal);
                    for (const k of KEYS) {
                        a.eq(await kv.has(k), finalExpected.has(k));
                        a.eq(s(await kv.get(k)), finalExpected.get(k));
                    }
                } finally {
                    await kv.close();
                }
            }
        });
    });

    c.fn("adversarial", (t) => {
        t.it("rejects hostile args and preserves prototype integrity", async (a) => {
            const dir = nextDir("adv");
            const kv = await KV.open(dir);
            try {
                await a.rejects(() => kv.put("k", "v", { unknownKey: true }), TypeError);
                await a.rejects(() => kv.scan({ unknownKey: true }), TypeError);
                await a.rejects(() => kv.del("k", { unknownKey: true }), TypeError);
                verify.prototypeIntegrity(a, () => {
                    a.expect(typeof KV.open).toBe("function");
                    a.expect(typeof KVSnapshot).toBe("function");
                });
            } finally {
                await kv.close();
            }
        });
    });
});

// ============================================================================
// KVSnapshot class (MVCC isolation)
// ============================================================================
m.cls("KVSnapshot", (c) => {
    c.fn("isolation", (t) => {
        t.it("pins point-in-time reads across puts, dels, flushes, and compactions", async (a) => {
            const dir = nextDir("mvcc");
            const kv = await KV.open(dir, { flushBytes: 512, l0Trigger: 2 });
            try {
                await kv.put("a", "v1");
                await kv.put("b", "v1");
                const snap1 = await kv.snapshot();
                a.expect(snap1 instanceof KVSnapshot).toBe(true);
                a.expect(snap1.closed).toBe(false);
                a.expect(snap1.seq).toBeGreaterThanOrEqual(2);

                await kv.put("a", "v2");
                await kv.del("b");
                await kv.put("c", "v2");
                const snap2 = await kv.snapshot();
                a.expect(snap2.seq).toBeGreaterThan(snap1.seq);

                // Force flush & compaction while snapshots are pinned
                await kv.flush();
                await kv.put("a", "v3");
                await kv.compact();

                const st = await kv.stats();
                a.expect(st.snapshots).toBe(2);

                // snap1 still sees v1
                a.expect(s(await snap1.get("a"))).toBe("v1");
                a.expect(await snap1.has("b")).toBe(true);
                a.expect(await snap1.has("c")).toBe(false);
                a.expect((await snap1.scan()).map((e) => [s(e.key), s(e.value)])).toEqual([["a", "v1"], ["b", "v1"]]);

                // snap2 sees v2
                a.expect(s(await snap2.get("a"))).toBe("v2");
                a.expect(await snap2.has("b")).toBe(false);
                a.expect(s(await snap2.get("c"))).toBe("v2");
                a.expect((await snap2.range({ reverse: true })).map((e) => [s(e.key), s(e.value)])).toEqual([["c", "v2"], ["a", "v2"]]);

                // Live DB sees v3
                a.expect(s(await kv.get("a"))).toBe("v3");

                snap1.close();
                a.expect(snap1.closed).toBe(true);
                snap1.close(); // idempotent
                await a.rejects(() => snap1.get("a"), TypeError);

                snap2.dispose();
                a.expect(snap2.closed).toBe(true);

                // Explicit using disposal
                let refSnap;
                {
                    using snap3 = await kv.snapshot();
                    refSnap = snap3;
                    a.expect(snap3.closed).toBe(false);
                    a.expect(s(await snap3.get("a"))).toBe("v3");
                }
                a.expect(refSnap.closed).toBe(true);

                const stAfter = await kv.stats();
                a.expect(stAfter.snapshots).toBe(0);
            } finally {
                await kv.close();
            }
        });
    });
});

m.run();
