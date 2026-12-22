// covers: contract dyna:kv.* -- atheist concurrent rwlock, group-commit, cache striping, snapshot isolation, reopen
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { KV } from "dyna:kv";
import * as F from "dyna:file";

const t = suite("kv-atheist-concurrent-parametric-worst-case");
const enc = new TextEncoder();
const dec = new TextDecoder();

const withDir = async (fn) => {
    const dir = F.makeTempDir("dyna-kv-atheist-");
    try {
        await fn(dir);
    } finally {
        F.removeAll(dir);
    }
};

function lexCmp(a, b) {
    const n = Math.min(a.length, b.length);
    for (let i = 0; i < n; i++) {
        if (a[i] !== b[i]) return a[i] - b[i];
    }
    return a.length - b.length;
}

function bytesEq(a, b) {
    if (!a || !b || a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) {
        if (a[i] !== b[i]) return false;
    }
    return true;
}

t.test("concurrent Promise.all reads + group-commit sync/nosync writes + scans across cache tiers", async (a) => {
    const configs = [
        { name: "tiny-1shard-bg", flushBytes: 1024, cacheBytes: 32 * 1024, background: true, l0Trigger: 2, l0Stop: 4 },
        { name: "med-4shard-bg", flushBytes: 4096, cacheBytes: 300 * 1024, background: true, l0Trigger: 2, l0Stop: 5 },
        { name: "big-16shard-fg", flushBytes: 2048, cacheBytes: 1536 * 1024, background: false, l0Trigger: 2, l0Stop: 4 },
        { name: "nocache-bg", flushBytes: 1024, cacheBytes: 0, background: true, l0Trigger: 2, l0Stop: 4 },
    ];
    let seed = 0x517cc1b7;
    const nextInt = (n) => {
        seed = (seed ^ (seed << 13)) >>> 0;
        seed = (seed ^ (seed >>> 17)) >>> 0;
        seed = (seed ^ (seed << 5)) >>> 0;
        return seed % n;
    };
    const rounds = sanScale(18, 8);
    const burst = sanScale(48, 24);

    for (const cfg of configs) {
        await withDir(async (dir) => {
            const db = await KV.open(dir, {
                flushBytes: cfg.flushBytes,
                cacheBytes: cfg.cacheBytes,
                background: cfg.background,
                l0Trigger: cfg.l0Trigger,
                l0Stop: cfg.l0Stop,
            });
            const oracle = new Map();

            const initN = sanScale(240, 120);
            const initOps = [];
            for (let i = 0; i < initN; i++) {
                const k = `p${String(i % 16).padStart(2, "0")}:k${String(i).padStart(5, "0")}`;
                const v = `init-${i}-` + "x".repeat(20 + (i % 40));
                oracle.set(k, v);
                initOps.push({ type: "put", key: k, value: v });
            }
            await db.batch(initOps);
            await db.flush();

            for (let r = 0; r < rounds; r++) {
                // Capture point-in-time snapshot before concurrent write storm
                const snap = await db.snapshot();
                const snapOracle = new Map(oracle);
                const snapSampleKeys = Array.from(snapOracle.keys()).slice(0, 12);

                const jobs = [];
                const writeTargets = new Map();

                for (let i = 0; i < burst; i++) {
                    const roll = nextInt(100);
                    if (roll < 42) {
                        const id = nextInt(initN + 60);
                        const k = `p${String(id % 16).padStart(2, "0")}:k${String(id).padStart(5, "0")}`;
                        jobs.push(db.get(k).then((val) => {
                            if (val !== undefined) a.ok(val instanceof Uint8Array, cfg.name + " get returns Uint8Array");
                        }));
                    } else if (roll < 56) {
                        const pfx = `p${String(nextInt(16)).padStart(2, "0")}:`;
                        const rev = (i & 1) === 1;
                        jobs.push(db.scan({ prefix: pfx, limit: 16, reverse: rev }).then((rows) => {
                            a.ok(rows.length <= 16, cfg.name + " scan limit respected");
                            for (let j = 1; j < rows.length; j++) {
                                const c = lexCmp(rows[j - 1].key, rows[j].key);
                                a.ok(rev ? c > 0 : c < 0, cfg.name + " scan strictly ordered");
                            }
                        }));
                    } else if (roll < 64) {
                        const sk = snapSampleKeys[i % snapSampleKeys.length];
                        const expected = snapOracle.get(sk);
                        jobs.push(snap.get(sk).then((got) => {
                            a.ok(got !== undefined && dec.decode(got) === expected,
                                cfg.name + " snapshot isolated during concurrent writes");
                        }));
                    } else if (roll < 86) {
                        // Use distinct keys per burst so deterministic post-burst oracle matches exactly
                        const id = initN + r * burst + i;
                        const k = `p${String(id % 16).padStart(2, "0")}:w${String(id).padStart(6, "0")}`;
                        const v = `w-${cfg.name}-${r}-${i}-` + "z".repeat(16 + (i % 64));
                        const sync = (i % 5) === 0;
                        writeTargets.set(k, v);
                        jobs.push(db.put(k, v, { sync }));
                    } else if (roll < 94) {
                        const k1 = `b:${r}:${i}:a`;
                        const k2 = `b:${r}:${i}:b`;
                        const v1 = `bv1-${r}-${i}`;
                        const v2 = `bv2-${r}-${i}`;
                        writeTargets.set(k1, v1);
                        writeTargets.set(k2, v2);
                        jobs.push(db.batch([
                            { type: "put", key: k1, value: v1 },
                            { type: "put", key: k2, value: v2 },
                        ], { sync: (i % 3) === 0 }));
                    } else {
                        const delId = nextInt(initN);
                        const dk = `p${String(delId % 16).padStart(2, "0")}:k${String(delId).padStart(5, "0")}`;
                        writeTargets.set(dk, null);
                        jobs.push(db.del(dk, { sync: (i & 1) === 1 }));
                    }
                }

                if ((r % 6) === 3) jobs.push(db.flush());
                if ((r % 8) === 7) jobs.push(db.compact());

                await Promise.all(jobs);

                // Snapshot still sees pre-burst state even after flush/compact
                for (const sk of snapSampleKeys) {
                    const got = await snap.get(sk);
                    a.eq(got ? dec.decode(got) : undefined, snapOracle.get(sk), cfg.name + " post-storm snap exact");
                }
                snap.close();

                for (const [k, v] of writeTargets) {
                    if (v === null) oracle.delete(k);
                    else oracle.set(k, v);
                }
            }

            // Full forward + reverse scan oracle verification before close
            const expectedKeys = Array.from(oracle.keys()).sort();
            const fwd = [];
            let cur;
            while (true) {
                const page = await db.scan(cur ? { start: cur, limit: 128 } : { limit: 128 });
                if (page.length === 0) break;
                for (const row of page) fwd.push([dec.decode(row.key), dec.decode(row.value)]);
                const last = page[page.length - 1].key;
                const next = new Uint8Array(last.length + 1);
                next.set(last);
                next[last.length] = 0;
                cur = next;
            }
            a.eq(fwd.length, expectedKeys.length, cfg.name + " live scan count matches oracle");
            for (let i = 0; i < expectedKeys.length; i++) {
                a.eq(fwd[i][0], expectedKeys[i], cfg.name + " live key order");
                a.eq(fwd[i][1], oracle.get(expectedKeys[i]), cfg.name + " live value match");
            }

            await db.close();

            // Reopen from disk and re-verify every key + reverse scan
            const db2 = await KV.open(dir, { cacheBytes: cfg.cacheBytes, background: cfg.background });
            const revAll = await db2.scan({ reverse: true, limit: expectedKeys.length + 10 });
            a.eq(revAll.length, expectedKeys.length, cfg.name + " reopen reverse scan count");
            for (let i = 0; i < expectedKeys.length; i++) {
                const k = expectedKeys[expectedKeys.length - 1 - i];
                a.eq(dec.decode(revAll[i].key), k, cfg.name + " reopen rev key");
                a.eq(dec.decode(revAll[i].value), oracle.get(k), cfg.name + " reopen rev val");
            }
            for (let i = 0; i < Math.min(40, expectedKeys.length); i++) {
                const k = expectedKeys[(i * 17) % expectedKeys.length];
                const got = await db2.get(k);
                a.eq(got ? dec.decode(got) : undefined, oracle.get(k), cfg.name + " reopen point get");
            }
            await db2.close();
        });
    }
});

t.test("extreme binary keys/values, NUL bytes, common prefixes, and group-commit sync storm", (a) => withDir(async (dir) => {
    const db = await KV.open(dir, { flushBytes: 4096, cacheBytes: 256 * 1024, background: true });
    const sharedPrefix = "shared/prefix/".repeat(40);
    const pairs = [
        [new Uint8Array(0), new Uint8Array(0)],
        [new Uint8Array([0]), new Uint8Array([0, 1, 2, 0])],
        [new Uint8Array([0, 0, 0]), new Uint8Array(32768).fill(0xab)],
        [enc.encode(sharedPrefix + "a\0b"), enc.encode("val-nul-\0-end")],
        [enc.encode(sharedPrefix + "a\0c"), new Uint8Array(16384).fill(0x55)],
        [new Uint8Array(8192).fill(0x7a), enc.encode("big-key-val")],
    ];
    for (let i = 0; i < 64; i++) {
        const k = enc.encode(sharedPrefix + String(i).padStart(4, "0"));
        const v = enc.encode(`gc-${i}-` + "q".repeat(i * 13));
        pairs.push([k, v]);
    }

    // Fire all 70 durable sync:true writes concurrently through the event-loop group-commit queue
    await Promise.all(pairs.map(([k, v]) => db.put(k, v, { sync: true })));

    // Verify all reads in parallel under rwlock
    const reads = await Promise.all(pairs.map(([k]) => db.get(k)));
    for (let i = 0; i < pairs.length; i++) {
        a.ok(bytesEq(reads[i], pairs[i][1]), `pair ${i} exact binary match`);
    }

    await db.compact();
    await db.close();

    const db2 = await KV.open(dir);
    for (let i = 0; i < pairs.length; i++) {
        const got = await db2.get(pairs[i][0]);
        a.ok(bytesEq(got, pairs[i][1]), `reopen pair ${i} exact binary match`);
    }
    await db2.close();
}));

t.test("close while concurrent reads and durable writes are in flight settles cleanly without UAF", (a) => withDir(async (dir) => {
    const db = await KV.open(dir, { flushBytes: 2048, cacheBytes: 128 * 1024, background: true });
    for (let i = 0; i < 60; i++) await db.put("k" + i, "v" + i);
    const inflight = [];
    for (let i = 0; i < 32; i++) {
        inflight.push(db.get("k" + (i % 60)));
        inflight.push(db.put("w" + i, "val-" + i, { sync: (i & 3) === 0 }));
        if ((i & 7) === 0) inflight.push(db.scan({ limit: 10 }));
    }
    const closeProm = db.close();
    const settled = await Promise.allSettled([closeProm, ...inflight]);
    a.eq(settled[0].status, "fulfilled", "close() resolves cleanly");
    a.eq(db.closed, true, "db marked closed");
    for (let i = 1; i < settled.length; i++) {
        if (settled[i].status === "rejected") {
            a.ok(settled[i].reason instanceof Error, "rejected in-flight op throws Error");
        }
    }
    const db2 = await KV.open(dir);
    a.eq(dec.decode(await db2.get("k0")), "v0", "store remains intact and reopenable after close-under-load");
    await db2.close();
}));

await t.run();
