// covers: contract dyna:kv.* -- atheist concurrent rwlock, value separation, separate flush/compact, snapshot isolation, reopen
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

t.test("concurrent Promise.all reads + writes + scans + value separation + persist across configs", async (a) => {
    const configs = [
        { name: "64k-16k-vsep64-bg", mode: "disk", flushBytes: 2048, partitionSize: 65536, metaPartitionSize: 16384, valueThreshold: 64, background: true, l0Trigger: 2, l0Stop: 4 },
        { name: "256k-64k-vsep512-bg", mode: "disk", flushBytes: 4096, partitionSize: 262144, metaPartitionSize: 65536, valueThreshold: 512, background: true, l0Trigger: 2, l0Stop: 5 },
        { name: "64k-16k-novsep-fg", mode: "disk", flushBytes: 2048, partitionSize: 65536, metaPartitionSize: 16384, valueThreshold: 0, background: false, l0Trigger: 2, l0Stop: 4 },
        { name: "memory-mode", mode: "memory", flushBytes: 4096 },
    ];
    let seed = 0x517cc1b7;
    const nextInt = (n) => {
        seed = (seed ^ (seed << 13)) >>> 0;
        seed = (seed ^ (seed >>> 17)) >>> 0;
        seed = (seed ^ (seed << 5)) >>> 0;
        return seed % n;
    };
    const rounds = sanScale(16, 8);
    const burst = sanScale(44, 22);

    for (const cfg of configs) {
        const runOne = async (dir) => {
            const db = cfg.mode === "disk"
                ? await KV.open({
                    path: dir,
                    flushBytes: cfg.flushBytes,
                    partitionSize: cfg.partitionSize,
                    metaPartitionSize: cfg.metaPartitionSize,
                    valueThreshold: cfg.valueThreshold,
                    background: cfg.background,
                    l0Trigger: cfg.l0Trigger,
                    l0Stop: cfg.l0Stop,
                })
                : new KV({ flushBytes: cfg.flushBytes });
            const oracle = new Map();

            const initN = sanScale(220, 110);
            const initOps = [];
            for (let i = 0; i < initN; i++) {
                const k = `p${String(i % 16).padStart(2, "0")}:k${String(i).padStart(5, "0")}`;
                const v = `init-${i}-` + "x".repeat(20 + (i % 6) * 140);
                oracle.set(k, v);
                initOps.push({ type: "put", key: k, value: v });
            }
            await db.batch(initOps);
            await db.flush();

            for (let r = 0; r < rounds; r++) {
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
                        const id = initN + r * burst + i;
                        const k = `p${String(id % 16).padStart(2, "0")}:w${String(id).padStart(6, "0")}`;
                        const v = `w-${cfg.name}-${r}-${i}-` + "z".repeat(16 + (i % 8) * 100);
                        writeTargets.set(k, v);
                        jobs.push(db.put(k, v));
                    } else if (roll < 94) {
                        const k1 = `b:${r}:${i}:a`;
                        const k2 = `b:${r}:${i}:b`;
                        const v1 = `bv1-${r}-${i}`;
                        const v2 = `bv2-${r}-${i}` + "y".repeat(600);
                        writeTargets.set(k1, v1);
                        writeTargets.set(k2, v2);
                        jobs.push(db.batch([
                            { type: "put", key: k1, value: v1 },
                            { type: "put", key: k2, value: v2 },
                        ]));
                    } else {
                        const delId = nextInt(initN);
                        const dk = `p${String(delId % 16).padStart(2, "0")}:k${String(delId).padStart(5, "0")}`;
                        writeTargets.set(dk, null);
                        jobs.push(db.del(dk));
                    }
                }

                if ((r % 6) === 3) jobs.push(db.flush());
                if ((r % 8) === 7) jobs.push(db.compact());
                if ((r % 9) === 4) jobs.push(db.persist({ full: false }));

                await Promise.all(jobs);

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

            await db.persist();
            await db.verify();
            await db.close();

            if (cfg.mode === "disk") {
                const db2 = await KV.open({ path: dir, background: cfg.background });
                await db2.verify();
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
            }
        };
        if (cfg.mode === "disk") await withDir(runOne);
        else await runOne(null);
    }
});

t.test("extreme binary keys/values, NUL bytes, common prefixes, and concurrent write batching", (a) => withDir(async (dir) => {
    const db = await KV.open({ path: dir, flushBytes: 4096, valueThreshold: 512, background: true });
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

    await Promise.all(pairs.map(([k, v]) => db.put(k, v)));
    const reads = await Promise.all(pairs.map(([k]) => db.get(k)));
    for (let i = 0; i < pairs.length; i++) {
        a.ok(bytesEq(reads[i], pairs[i][1]), `pair ${i} exact binary match`);
    }

    await db.compact();
    await db.persist({ full: true });
    await db.verify();
    await db.close();

    const db2 = await KV.open({ path: dir });
    for (let i = 0; i < pairs.length; i++) {
        const got = await db2.get(pairs[i][0]);
        a.ok(bytesEq(got, pairs[i][1]), `reopen pair ${i} exact binary match`);
    }
    await db2.close();
}));

t.test("close while concurrent reads and writes are in flight settles cleanly without UAF", (a) => withDir(async (dir) => {
    const db = await KV.open({ path: dir, flushBytes: 2048, background: true });
    for (let i = 0; i < 60; i++) await db.put("k" + i, "v" + i);
    const inflight = [];
    for (let i = 0; i < 32; i++) {
        inflight.push(db.get("k" + (i % 60)));
        inflight.push(db.put("w" + i, "val-" + i));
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
    const db2 = await KV.open({ path: dir });
    a.eq(dec.decode(await db2.get("k0")), "v0", "store remains intact and reopenable after close-under-load");
    await db2.close();
}));

await t.run();
