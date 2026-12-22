// covers: contract dyna:kv.* -- Wave 1 storage v2 parametric suite (P1-P10, partitions, vsep, corruption, delRange pre-compact durability, A/B rollback, SIGKILL DIRTY, readOnly 0555/locks, KVStats 30 fields)
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import {
    KV, KVSnapshot,
    MIN_PARTITION_SIZE, MAX_PARTITION_SIZE, DEFAULT_PARTITION_SIZE,
    MIN_META_PARTITION_SIZE, MAX_META_PARTITION_SIZE, DEFAULT_META_PARTITION_SIZE,
} from "dyna:kv";
import * as F from "dyna:file";
import * as S from "dyna:sys";

const t = suite("kv-storage-v2-parametric");
const dec = new TextDecoder();

const unlockTree = (p) => {
    try { F.chmod(p, 0o755); } catch (_) {}
    try {
        for (const e of F.readDir(p)) {
            const name = typeof e === "string" ? e : e.name;
            const child = p + "/" + name;
            let isDir = false;
            try { isDir = !!F.stat(child).isDir; } catch (_) {}
            if (isDir) unlockTree(child);
            else try { F.chmod(child, 0o644); } catch (_) {}
        }
    } catch (_) {}
};

const withDir = async (fn) => {
    const dir = F.makeTempDir("dyna-kv-v2-");
    try {
        await fn(dir);
    } finally {
        unlockTree(dir);
        F.removeAll(dir);
    }
};

function makePayload(seed, len) {
    const out = new Uint8Array(len);
    let x = (seed ^ 0x9e3779b9) >>> 0;
    for (let i = 0; i < len; i++) {
        x = (x * 1664525 + 1013904223) >>> 0;
        out[i] = (x >>> 24) & 0xff;
    }
    return out;
}

function eqBytes(a, b) {
    if (!a || !b || a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

t.test("1. Exported partition constants, pure-JSON memory/disk ctor, Path support, and empty lifecycle", async (a) => {
    a.eq(MIN_PARTITION_SIZE, 65536);
    a.eq(MAX_PARTITION_SIZE, 67108864);
    a.eq(DEFAULT_PARTITION_SIZE, 65536);
    a.eq(MIN_META_PARTITION_SIZE, 16384);
    a.eq(MAX_META_PARTITION_SIZE, 16777216);
    a.eq(DEFAULT_META_PARTITION_SIZE, 16384);

    a.throws(() => new KVSnapshot(), TypeError, "KVSnapshot constructor is private");

    const mem = new KV();
    a.eq((await mem.stats()).isDisk, false);
    await mem.put("m1", "v1");
    a.eq(dec.decode(await mem.get("m1")), "v1");
    a.eq((await mem.scan({ limit: 0 })).length, 0, "scan limit:0 returns []");
    await mem.persist();
    await mem.verify();
    await mem.evictCold();
    await mem.close();

    // Supplying Path => implicit disk mode via new KV({ path: new Path(...) })
    await withDir(async (dir) => {
        const sub = new F.Path(dir + "/nested/auto");
        const dk = new KV({ path: sub });
        a.eq((await dk.stats()).isDisk, true);
        // Empty store full lifecycle
        a.eq((await dk.scan()).length, 0);
        a.eq((await dk.range()).length, 0);
        a.eq(await dk.get("x"), undefined);
        a.eq(await dk.has("x"), false);
        await dk.del("x");
        await dk.delRange("a", "z");
        await dk.batch([]);
        const esnap = await dk.snapshot();
        a.eq((await esnap.scan()).length, 0);
        esnap.close();
        await dk.flush();
        await dk.compact();
        await dk.persist({ full: true });
        await dk.verify();
        await dk.evictCold();
        await dk.put("d1", "diskval");
        await dk.persist({ full: true });
        await dk.close();

        const dk2 = await KV.open({ path: sub, readOnly: true });
        a.eq(dec.decode(await dk2.get("d1")), "diskval");
        await dk2.verify();
        await dk2.close();
    });
});

t.test("2. Partition matrix (64K/16K, 256K/64K, 1M/256K, 64M/16M) + 64 MiB demand-paging RSS + mismatch rejection", async (a) => {
    const configs = [
        [65536, 16384],
        [262144, 65536],
        [1048576, 262144],
        [67108864, 16777216],
    ];
    for (const [ps, mps] of configs) {
        await withDir(async (dir) => {
            const kv = await KV.open({ path: dir, partitionSize: ps, metaPartitionSize: mps, flushBytes: 16384 });
            for (let i = 0; i < 120; i++) {
                await kv.put(`k${String(i).padStart(5, "0")}`, `v-${ps}-${mps}-${i}`);
            }
            await kv.persist();
            await kv.verify();
            const st = await kv.stats();
            a.eq(st.partitionSize, ps, `ps=${ps}`);
            a.eq(st.metaPartitionSize, mps, `mps=${mps}`);
            a.eq(st.persistCount, 1);
            if (ps === 67108864) {
                a.ok(st.residentBytes < 16 * 1024 * 1024, `64M demand-paging residentBytes=${st.residentBytes} < 16 MiB`);
            }
            await kv.close();

            const kv2 = await KV.open({ path: dir });
            const st2 = await kv2.stats();
            a.eq(st2.partitionSize, ps, `reopen adopted ps=${ps}`);
            a.eq(st2.metaPartitionSize, mps, `reopen adopted mps=${mps}`);
            for (let i = 0; i < 120; i += 7) {
                a.eq(dec.decode(await kv2.get(`k${String(i).padStart(5, "0")}`)), `v-${ps}-${mps}-${i}`);
            }
            await kv2.close();

            await a.rejects(() => KV.open({ path: dir, partitionSize: ps === 65536 ? 131072 : 65536 }), RangeError);
            await a.rejects(() => KV.open({ path: dir, metaPartitionSize: mps === 16384 ? 32768 : 16384 }), RangeError);
        });
    }
});

t.test("3. Value separation boundaries (0B..256KiB), threshold change across reopen, preload:true, bloomBits:0", async (a) => {
    const sizes = [0, 1, 511, 512, 513, 1024, 8192, 65536, 262144];
    for (const thresh of [512, 64, 0]) {
        await withDir(async (dir) => {
            const kv = await KV.open({ path: dir, valueThreshold: thresh, flushBytes: 8192, bloomBits: thresh === 0 ? 0 : 10 });
            const oracle = new Map();
            for (let i = 0; i < sizes.length; i++) {
                const k = `sz-${String(i).padStart(2, "0")}-${sizes[i]}`;
                const v = makePayload(i + thresh * 17, sizes[i]);
                oracle.set(k, v);
                await kv.put(k, v);
            }
            await kv.flush();
            const st = await kv.stats();
            if (thresh === 0) {
                a.eq(st.vslabs, 0, "valueThreshold=0 disables value separation");
            } else {
                a.ok(st.vslabs >= 1, `valueThreshold=${thresh} creates .val slabs`);
                const expectLive = sizes.filter((n) => n > thresh).reduce((x, y) => x + y, 0);
                a.eq(st.vslabLiveBytes, expectLive, `exact live vslab bytes for thresh=${thresh}`);
            }
            await kv.compact();
            await kv.persist({ full: true });
            await kv.verify();
            await kv.close();

            // Reopen with preload: true + switched valueThreshold/bloomBits
            const kv2 = await KV.open({
                path: dir,
                preload: true,
                valueThreshold: thresh === 64 ? 0 : 512,
                bloomBits: thresh === 0 ? 0 : 32,
            });
            await kv2.verify();
            for (const [k, want] of oracle) {
                const got = await kv2.get(k);
                a.ok(eqBytes(got, want), `thresh=${thresh} key=${k} exact byte roundtrip`);
            }
            a.eq(await kv2.get("definitely-absent-key"), undefined, `thresh=${thresh} absent key`);
            const scanned = await kv2.scan();
            a.eq(scanned.length, oracle.size);
            for (const row of scanned) {
                const k = dec.decode(row.key);
                a.ok(eqBytes(row.value, oracle.get(k)), `thresh=${thresh} scan key=${k} exact`);
            }
            await kv2.close();
        });
    }
});

t.test("4. P1-P8 sequential/random + 50% delete + compact() reclaims >28% disk & vslab + full 30-field KVStats", (a) => withDir(async (dir) => {
    const kv = await KV.open({
        path: dir,
        flushBytes: 64 * 1024,
        valueThreshold: 512,
        l0Trigger: 4,
        maxResidentBytes: 32 * 1024 * 1024,
    });
    const nLarge = sanScale(360, 140);
    const nSmall = sanScale(1200, 500);
    const oracle = new Map();

    await kv.put("pre_flush_probe", "abc");
    a.ok((await kv.stats()).memBytes > 0, "memBytes > 0 before flush");
    await kv.del("pre_flush_probe");

    for (let i = 0; i < nLarge; i++) {
        const k = `L${String(i).padStart(6, "0")}`;
        const v = makePayload(1000 + i, 8192);
        oracle.set(k, v);
        await kv.put(k, v);
    }
    for (let i = nSmall - 1; i >= 0; i--) {
        const k = `S${String(i).padStart(6, "0")}`;
        const v = makePayload(5000 + i, 64);
        oracle.set(k, v);
        await kv.put(k, v);
    }
    for (let i = 0; i < nLarge; i += 4) {
        const k = `L${String(i).padStart(6, "0")}`;
        const v = makePayload(9000 + i, 8192);
        oracle.set(k, v);
        await kv.put(k, v);
    }
    await kv.persist();
    const stBefore = await kv.stats();

    for (let i = 0; i < nLarge; i += 2) {
        const k = `L${String(i).padStart(6, "0")}`;
        oracle.delete(k);
        await kv.del(k);
    }
    for (let i = 0; i < nSmall; i += 2) {
        const k = `S${String(i).padStart(6, "0")}`;
        oracle.delete(k);
        await kv.del(k);
    }
    await kv.compact();
    await kv.persist();
    await kv.verify();
    const stAfter = await kv.stats();

    a.ok(stAfter.diskBytes < stBefore.diskBytes * 0.72,
        `compact() must reclaim dead space: before=${stBefore.diskBytes}, after=${stAfter.diskBytes}`);
    a.eq(stAfter.vslabLiveBytes, Math.floor(nLarge / 2) * 8192, "exact live vslab bytes after 50% delete + compact");
    a.ok(stAfter.vslabBytes < stBefore.vslabBytes * 0.72,
        `vslab GC reclaimed space: before=${stBefore.vslabBytes}, after=${stAfter.vslabBytes}`);

    // Full 30-field KVStats schema & invariant verification
    a.eq(stAfter.isDisk, true);
    a.eq(stAfter.readOnly, false);
    a.eq(stAfter.partitionSize, 65536);
    a.eq(stAfter.metaPartitionSize, 16384);
    a.eq(stAfter.maxResidentBytes, 32 * 1024 * 1024);
    a.ok(stAfter.lastSeq > 0);
    a.ok(stAfter.tables >= 1);
    a.eq(stAfter.levelTables.reduce((x, y) => x + y, 0), stAfter.tables, "levelTables sum === tables");
    a.ok(stAfter.tableEntries >= oracle.size);
    a.ok(stAfter.tableBytes > 0);
    a.ok(stAfter.vslabs >= 1);
    a.ok(stAfter.vslabLiveBytes <= stAfter.vslabBytes);
    a.eq(stAfter.rangeTombstones, 0);
    a.ok(stAfter.diskBytes >= stAfter.tableBytes + stAfter.vslabBytes);
    a.ok(stAfter.mappedBytes > 0);
    a.ok(typeof stAfter.residentBytes === "number" && stAfter.residentBytes >= 0);
    a.ok(stAfter.flushes >= 1);
    a.ok(stAfter.compactions >= 1);
    a.ok(typeof stAfter.moves === "number" && stAfter.moves >= 0);
    a.ok(typeof stAfter.stalls === "number" && stAfter.stalls >= 0);
    a.ok(stAfter.flushWritten > 0);
    a.ok(stAfter.compactWritten > 0);
    a.ok(stAfter.vslabGcWritten > 0, "vslabGcWritten > 0 after fragmented vslab GC");
    a.ok(stAfter.manifestBytes >= 16384);
    a.ok(typeof stAfter.memBytes === "number");
    a.eq(stAfter.snapshots, 0);
    a.eq(stAfter.persistCount, 2);
    a.eq(stAfter.flushing, false);
    a.eq(stAfter.compacting, false);

    for (let i = 0; i < nLarge; i++) {
        const k = `L${String(i).padStart(6, "0")}`;
        const got = await kv.get(k);
        if (oracle.has(k)) a.ok(eqBytes(got, oracle.get(k)), `live large key ${k}`);
        else a.eq(got, undefined, `deleted large key ${k}`);
    }
    await kv.close();
}));

t.test("5. delRange + MVCC + pre-compact reopen persistence + binary/NUL/0xff keys + vslab pin/GC", async (a) => {
    for (const mode of ["memory", "disk"]) {
        const runMode = async (dir) => {
            const kv = mode === "disk"
                ? await KV.open({ path: dir, flushBytes: 4096, valueThreshold: 128 })
                : new KV();
            for (let i = 0; i < 50; i++) {
                await kv.put(`k${String(i).padStart(3, "0")}`, `v${i}-` + "p".repeat(i % 2 ? 256 : 16));
            }
            await kv.flush();
            const snapBefore = await kv.snapshot();
            const vBytesBefore = (await kv.stats()).vslabBytes;

            // Delete [k010, k040), overlapping [k035, k045), plus batch delRange [k002, k005)
            await kv.delRange("k010", "k040");
            await kv.delRange("k040", "k010");
            await kv.delRange("k020", "k020");
            await kv.put("k025", "resurrected");
            await kv.delRange("k035", "k045");
            await kv.batch([
                { type: "put", key: "k042", value: "b42" },
                { type: "delRange", start: "k002", end: "k005" },
            ]);

            if (mode === "disk") {
                // Persist WITHOUT compacting first -> verify active range tombstones survive reopen!
                await kv.persist({ full: true });
                a.ok((await kv.stats()).rangeTombstones >= 3, "rangeTombstones persisted before compact");
                await kv.compact();
                // Snapshot pins old vslabs and keys across compact!
                a.eq((await snapBefore.scan()).length, 50, "snapBefore pins all 50 keys across compact");
                a.ok(dec.decode(await snapBefore.get("k025")).startsWith("v25-"));
                a.ok((await kv.stats()).vslabBytes >= vBytesBefore, "snapshot pins old vslab bytes");
                snapBefore.close();

                // Reopen BEFORE pruning range tombstones (re-add one, persist, close, reopen RO + RW)
                await kv.delRange("k046", "k048");
                await kv.persist({ full: true });
                await kv.close();

                const ro = await KV.open({ path: dir, readOnly: true });
                await ro.verify();
                a.ok((await ro.stats()).rangeTombstones >= 1, "reopened RO sees persisted range tombstones");
                a.eq(await ro.has("k001"), true);
                a.eq(await ro.has("k002"), false);
                a.eq(await ro.has("k005"), true);
                a.eq(dec.decode(await ro.get("k025")), "resurrected");
                a.eq(dec.decode(await ro.get("k042")), "b42");
                a.eq(await ro.has("k046"), false);
                a.eq(await ro.has("k048"), true);
                const fwd = await ro.scan();
                const rev = await ro.scan({ reverse: true });
                a.eq(fwd.length, rev.length);
                await ro.close();

                const rw = await KV.open({ path: dir });
                await rw.compact();
                await rw.persist();
                await rw.verify();
                const stAfter = await rw.stats();
                a.eq(stAfter.rangeTombstones, 0, "rangeTombstones pruned to 0 after compact");
                a.ok(stAfter.vslabBytes < vBytesBefore, "delRange + compact reclaimed vslab bytes");
                await rw.close();
            } else {
                a.eq((await snapBefore.scan()).length, 50, "memory snapBefore sees all 50 keys");
                await snapBefore[Symbol.asyncDispose]();
                a.eq(snapBefore.closed, true, "KVSnapshot Symbol.asyncDispose closes snapshot");
                await kv.compact();
                a.eq((await kv.stats()).rangeTombstones, 0);
                await kv.close();
            }
        };
        if (mode === "disk") await withDir(runMode);
        else await runMode(null);
    }

    // Binary/NUL/empty/0xff unsigned ordering for delRange and prefix scan + subarray/mutation isolation
    await withDir(async (dir) => {
        const kv = await KV.open({ path: dir, flushBytes: 2048 });
        const keys = [
            new Uint8Array([]),
            new Uint8Array([0x00]),
            new Uint8Array([0x61]),
            new Uint8Array([0x61, 0x00, 0x00]),
            new Uint8Array([0x61, 0x00, 0x01]),
            new Uint8Array([0x61, 0x00, 0x02]),
            new Uint8Array([0x7f]),
            new Uint8Array([0x80]),
            new Uint8Array([0xff]),
            new Uint8Array([0xff, 0xff]),
            new Uint8Array([0xff, 0xff, 0x00]),
        ];
        // Use sliced subarrays with byteOffset > 0
        const backing = new Uint8Array(64);
        for (let i = 0; i < keys.length; i++) {
            backing.fill(0xee);
            backing.set(keys[i], 7);
            const kSlice = backing.subarray(7, 7 + keys[i].length);
            const vSlice = new Uint8Array([0xaa, i, 0xbb, 0xcc]).subarray(1, 3);
            await kv.put(kSlice, vSlice);
        }
        await kv.flush();
        await kv.delRange(new Uint8Array([]), new Uint8Array([0x61]));
        await kv.delRange(new Uint8Array([0x61, 0x00, 0x00]), new Uint8Array([0x61, 0x00, 0x02]));
        await kv.delRange(new Uint8Array([0x7f]), new Uint8Array([0xff]));
        await kv.delRange(new Uint8Array([]), new Uint8Array([]));
        await kv.delRange(new Uint8Array([0x61]), new Uint8Array([]));

        a.eq(await kv.has(new Uint8Array([])), false);
        a.eq(await kv.has(new Uint8Array([0x00])), false);
        a.eq(await kv.has(new Uint8Array([0x61])), true);
        a.eq(await kv.has(new Uint8Array([0x61, 0x00, 0x00])), false);
        a.eq(await kv.has(new Uint8Array([0x61, 0x00, 0x01])), false);
        a.eq(await kv.has(new Uint8Array([0x61, 0x00, 0x02])), true);
        a.eq(await kv.has(new Uint8Array([0x7f])), false);
        a.eq(await kv.has(new Uint8Array([0x80])), false);
        a.eq(await kv.has(new Uint8Array([0xff])), true);

        const ffFwd = await kv.scan({ prefix: new Uint8Array([0xff, 0xff]) });
        const ffRev = await kv.scan({ prefix: new Uint8Array([0xff, 0xff]), reverse: true });
        a.eq(ffFwd.length, 2, "0xff,0xff prefix scan finds both keys without carry overflow");
        a.eq(ffRev.length, 2, "0xff,0xff reverse prefix scan finds both keys");
        a.eq((await kv.scan({ prefix: "" })).length, 5, "empty prefix returns all 5 live keys");

        // Mutating returned Uint8Array must NOT corrupt store memory
        const got1 = await kv.get(new Uint8Array([0x61]));
        const savedByte = got1[0];
        got1[0] ^= 0xff;
        const got2 = await kv.get(new Uint8Array([0x61]));
        a.eq(got2[0], savedByte, "returned Uint8Array is isolated from store mmap/memtable");
        await kv.close();
    });
});

t.test("6. Dual-Slot A/B meta.kv rollback (incl. non-magic flip, RW recovery, truncated) + deterministic .val/.sst corruption", (a) => withDir(async (dir) => {
    const kv = await KV.open({ path: dir, flushBytes: 65536, valueThreshold: 64 });
    await kv.put("gen", "gen1");
    await kv.put("keep", "from1");
    await kv.put("big1", "B".repeat(512));
    await kv.persist({ full: true });
    await kv.put("gen", "gen2");
    await kv.put("only2", "from2");
    await kv.put("big2", "C".repeat(512));
    await kv.persist({ full: true });
    await kv.close();

    const metaPath = dir + "/meta.kv";
    const orig = F.readBytes(metaPath);

    // 6a: Flip non-magic CRC/payload byte inside active Slot 0 -> rolls back to Slot 1 (Gen 1)
    const c0 = orig.slice();
    c0[44] ^= 0x01;
    F.writeFile(metaPath, c0);
    const rb1 = await KV.open({ path: dir, readOnly: true });
    a.eq(dec.decode(await rb1.get("gen")), "gen1", "non-magic Slot 0 flip rolls back to Gen 1");
    a.eq(dec.decode(await rb1.get("keep")), "from1");
    a.eq(await rb1.get("only2"), undefined);
    await rb1.close();

    // 6b: Corrupt Slot 1 -> opens Slot 0 (Gen 2)
    const c1 = orig.slice();
    c1[4096 + 44] ^= 0x01;
    F.writeFile(metaPath, c1);
    const rb2 = await KV.open({ path: dir, readOnly: true });
    a.eq(dec.decode(await rb2.get("gen")), "gen2", "corrupt Slot 1 opens active Gen 2");
    await rb2.close();

    // 6c: Corrupt active Slot 0's state block -> rolls back to Slot 1 (Gen 1)
    const cState = orig.slice();
    const dv = new DataView(orig.buffer, orig.byteOffset, orig.byteLength);
    const mps = dv.getUint32(20, true);
    const sStart = dv.getUint32(68, true);
    cState[sStart * mps] ^= 0xff;
    F.writeFile(metaPath, cState);
    const rb3 = await KV.open({ path: dir, readOnly: true });
    a.eq(dec.decode(await rb3.get("gen")), "gen1", "corrupt active state block rolls back to Gen 1");
    await rb3.close();

    // 6d: Corrupt BOTH slots -> fails closed; truncated meta.kv (0B, 100B) -> fails closed
    const cBoth = orig.slice();
    cBoth[0] ^= 0xff;
    cBoth[4096] ^= 0xff;
    F.writeFile(metaPath, cBoth);
    await a.rejects(() => KV.open({ path: dir }), SyntaxError, "both slots corrupt fails closed");
    F.writeFile(metaPath, new Uint8Array(100));
    await a.rejects(() => KV.open({ path: dir }), SyntaxError, "100B truncated meta.kv fails closed");

    // 6e: Restore Slot 0 corrupt only, reopen RW and advance to Gen 3!
    F.writeFile(metaPath, c0);
    const rwRec = await KV.open({ path: dir });
    a.eq(dec.decode(await rwRec.get("gen")), "gen1");
    await rwRec.put("gen", "gen3");
    await rwRec.persist({ full: true });
    await rwRec.verify();
    await rwRec.close();
    const rwCheck = await KV.open({ path: dir });
    a.eq(dec.decode(await rwCheck.get("gen")), "gen3", "RW recovery after rollback persisted Gen 3");
    await rwCheck.close();

    // 6f: Deterministic .val slab and .sst corruption caught by verify(), get(), and scan()!
    const allFiles = F.readDir(dir).map((e) => (typeof e === "string" ? e : e.name));
    const valFile = allFiles.find((n) => n.endsWith(".val"));
    const sstFile = allFiles.find((n) => n.endsWith(".sst"));
    a.ok(!!valFile && !!sstFile, "both .val and .sst files exist");

    // Corrupt .val payload byte
    const vOrig = F.readBytes(dir + "/" + valFile);
    const vBad = vOrig.slice();
    vBad[vBad.length - 16] ^= 0xff;
    F.writeFile(dir + "/" + valFile, vBad);
    const kvValCor = await KV.open({ path: dir, readOnly: true });
    await a.rejects(() => kvValCor.verify(), SyntaxError, "verify() catches corrupted .val payload");
    await a.rejects(() => kvValCor.get("big1"), SyntaxError, "get() catches corrupted .val payload");
    await a.rejects(() => kvValCor.scan(), SyntaxError, "scan() catches corrupted .val payload");
    await kvValCor.close();
    F.writeFile(dir + "/" + valFile, vOrig);

    // Corrupt .sst inline value byte (structurally valid block; ONLY data_crc32c detects silent value bit-rot!)
    const sOrig = F.readBytes(dir + "/" + sstFile);
    const sBad = sOrig.slice();
    const needle = new TextEncoder().encode("from1");
    let vpos = -1;
    for (let i = 64; i + needle.length <= sBad.length; i++) {
        let match = true;
        for (let j = 0; j < needle.length; j++) if (sBad[i + j] !== needle[j]) { match = false; break; }
        if (match) { vpos = i + 2; break; }
    }
    a.ok(vpos >= 64, "located inline value payload inside .sst data partition");
    sBad[vpos] ^= 0x01;
    F.writeFile(dir + "/" + sstFile, sBad);
    const kvSstCor = await KV.open({ path: dir, readOnly: true });
    await a.rejects(() => kvSstCor.verify(), SyntaxError, "verify() catches silent .sst inline value bit-rot");
    await a.rejects(() => kvSstCor.scan(), SyntaxError, "scan() catches silent .sst inline value bit-rot");
    await kvSstCor.close();

    // Missing .sst fails closed at KV.open
    F.remove(dir + "/" + sstFile);
    await a.rejects(() => KV.open({ path: dir, readOnly: true }), SyntaxError, "missing .sst fails closed at open");
    F.writeFile(dir + "/" + sstFile, sOrig);
}));

t.test("7. SIGKILL while dirty fails closed (RW & RO), SIGKILL after clean persist reopens cleanly, dispose() flushes dirty", (a) => withDir(async (dir) => {
    const exe = S.args()[0];

    // 7a: SIGKILL after clean persist({ full: true }) -> reopens cleanly!
    const cleanDir = dir + "/clean_kill";
    const cleanScript = dir + "/clean_kill.js";
    F.writeFile(cleanScript, `
        import { KV } from "dyna:kv";
        import * as S from "dyna:sys";
        import * as P from "dyna:posix";
        const kv = await KV.open({ path: ${JSON.stringify(cleanDir)} });
        await kv.put("persisted", "yes");
        await kv.persist({ full: true });
        P.kill(S.pid(), 9);
    `);
    const crClean = S.exec(exe, [cleanScript]);
    a.ok(crClean.code !== 0, "clean child killed by SIGKILL");
    const afterClean = await KV.open({ path: cleanDir });
    a.eq(dec.decode(await afterClean.get("persisted")), "yes", "clean persist survives SIGKILL");
    await afterClean.close();

    // 7b: SIGKILL while dirty -> BOTH RW and readOnly reopen fail closed with DIRTY SyntaxError!
    const dirtyDir = dir + "/dirty_kill";
    const kv = await KV.open({ path: dirtyDir });
    await kv.put("seed", "ok");
    await kv.persist();
    await kv.close();

    const dirtyScript = dir + "/dirty_kill.js";
    F.writeFile(dirtyScript, `
        import { KV } from "dyna:kv";
        import * as S from "dyna:sys";
        import * as P from "dyna:posix";
        const kv = await KV.open({ path: ${JSON.stringify(dirtyDir)} });
        await kv.put("unflushed", "dirty-val");
        P.kill(S.pid(), 9);
    `);
    const crDirty = S.exec(exe, [dirtyScript]);
    a.ok(crDirty.code !== 0, "dirty child killed by SIGKILL");

    for (const ro of [false, true]) {
        let err;
        try {
            const k = await KV.open({ path: dirtyDir, readOnly: ro });
            await k.close();
        } catch (e) {
            err = e;
        }
        a.ok(err instanceof SyntaxError && /dirty/i.test(err.message),
            `reopen(readOnly=${ro}) after SIGKILL fails closed with DIRTY SyntaxError: ${String(err)}`);
    }

    // 7c: dispose() / using / await using on dirty disk stores cleanly flush & close (reopen succeeds!)
    for (const kind of ["dispose", "using", "await-using"]) {
        const dd = dir + "/disp_" + kind;
        if (kind === "dispose") {
            const k = await KV.open({ path: dd });
            await k.put("dk", "dv-" + kind);
            k.dispose();
            a.eq(k.closed, true);
        } else if (kind === "using") {
            using k = await KV.open({ path: dd });
            await k.put("dk", "dv-" + kind);
        } else {
            await using k = await KV.open({ path: dd });
            await k.put("dk", "dv-" + kind);
        }
        const re = await KV.open({ path: dd });
        await re.verify();
        a.eq(dec.decode(await re.get("dk")), "dv-" + kind, `${kind} on dirty disk store flushed & reopened cleanly`);
        await re.close();
    }
}));

t.test("8. readOnly on 0555/0444 dir + bidirectional RW/RO flock contention + clean close skips meta.kv rewrite", (a) => withDir(async (dir) => {
    const emptyDir = dir + "/empty";
    F.makeDir(emptyDir);
    await a.rejects(() => KV.open({ path: emptyDir, readOnly: true }), Error, "readOnly on empty dir fails without creating meta.kv");
    a.eq(F.exists(emptyDir + "/meta.kv"), false, "readOnly created nothing");

    const storeDir = dir + "/store";
    const kv = await KV.open({ path: storeDir, valueThreshold: 64 });
    await kv.put("a", "small");
    await kv.put("b", "B".repeat(256));
    await kv.persist({ full: true });
    // RW exclusive lock blocks readOnly opener!
    await a.rejects(() => KV.open({ path: storeDir, readOnly: true }), Error, "RW lock blocks RO open");
    await kv.close();

    const metaBefore = F.readBytes(storeDir + "/meta.kv");

    // Clean RW open + read-only ops + close must NOT rewrite meta.kv
    const rwClean = await KV.open({ path: storeDir });
    a.eq(dec.decode(await rwClean.get("a")), "small");
    await rwClean.close();
    const metaAfterClean = F.readBytes(storeDir + "/meta.kv");
    a.ok(eqBytes(metaBefore, metaAfterClean), "clean close skips rewriting meta.kv");

    // Shared RO lock on writable 0755 dir blocks RW KV.open and new KV({ path })!
    const roA = await KV.open({ path: storeDir, readOnly: true });
    const roB = await KV.open({ path: storeDir, readOnly: true, preload: true });
    await a.rejects(() => KV.open({ path: storeDir }), Error, "RO lock blocks RW KV.open");
    a.throws(() => new KV({ path: storeDir }), Error, "RO lock blocks RW new KV({ path })");
    await roA.close();
    await roB.close();

    // After RO handles close, RW open succeeds again
    const rwAfter = await KV.open({ path: storeDir });
    await rwAfter.close();

    // Now chmod 0555/0444 and verify readOnly operations
    for (const e of F.readDir(storeDir)) {
        const name = typeof e === "string" ? e : e.name;
        F.chmod(storeDir + "/" + name, 0o444);
    }
    F.chmod(storeDir, 0o555);

    const ro1 = await KV.open({ path: storeDir, readOnly: true });
    const ro2 = await KV.open({ path: storeDir, readOnly: true });
    a.eq((await ro1.stats()).readOnly, true);
    a.eq(await ro1.has("a"), true);
    a.eq(dec.decode(await ro1.get("a")), "small");
    a.eq(dec.decode(await ro2.get("b")), "B".repeat(256));
    a.eq((await ro1.scan()).length, 2);
    a.eq((await ro1.range({ reverse: true })).length, 2);
    const rsnap = await ro1.snapshot();
    a.eq(dec.decode(await rsnap.get("a")), "small");
    rsnap.close();
    await ro1.verify();
    await ro2.evictCold();

    for (const [name, fn] of [
        ["put", () => ro1.put("x", "1")],
        ["del", () => ro1.del("a")],
        ["delRange", () => ro1.delRange("a", "z")],
        ["batch", () => ro1.batch([{ type: "put", key: "x", value: "1" }])],
        ["batch([])", () => ro1.batch([])],
        ["flush", () => ro1.flush()],
        ["compact", () => ro1.compact()],
        ["persist", () => ro1.persist()],
    ]) {
        await a.rejects(fn, TypeError, `readOnly rejects ${name}`);
    }

    await ro1.close();
    await ro2.close();
    F.chmod(storeDir, 0o755);
    for (const e of F.readDir(storeDir)) {
        const name = typeof e === "string" ? e : e.name;
        F.chmod(storeDir + "/" + name, 0o644);
    }

    // 8b: persist() -> compact() -> close() (no further writes) must commit meta.kv cleanly so reopen succeeds!
    const compactDir = dir + "/compact_close";
    const kc = await KV.open({ path: compactDir, flushBytes: 4096, valueThreshold: 128 });
    for (let i = 0; i < 80; i++) await kc.put(`ck${String(i).padStart(3, "0")}`, "V".repeat(256));
    await kc.persist({ full: true });
    await kc.compact();
    await kc.close();
    const kc2 = await KV.open({ path: compactDir });
    await kc2.verify();
    a.eq(dec.decode(await kc2.get("ck000")), "V".repeat(256), "persist->compact->close reopens cleanly");
    a.eq(dec.decode(await kc2.get("ck079")), "V".repeat(256), "all compacted keys intact on reopen");
    await kc2.close();

    // 8c: Deleting meta.kv after 000001.sst was compacted away must fail closed (never silently wipe!)
    F.remove(compactDir + "/meta.kv");
    await a.rejects(() => KV.open({ path: compactDir }), SyntaxError, "missing meta.kv with later-numbered .sst/.val fails closed");
    a.eq(F.exists(compactDir + "/meta.kv"), false, "refused open did not leave empty meta.kv behind");

    // 8d: SharedArrayBuffer views & extra args on persist/scan are rejected; concurrent verify + read + write safe
    const mc = await KV.open({ path: dir + "/sab_conc", flushBytes: 2048 });
    const sab = new SharedArrayBuffer(16);
    await a.rejects(() => mc.put(new Uint8Array(sab), "v"), TypeError, "SAB-backed Uint8Array key rejected");
    await a.rejects(() => mc.put("k", new Uint8Array(sab)), TypeError, "SAB-backed Uint8Array value rejected");
    await a.rejects(() => mc.persist(undefined, "extra"), TypeError, "persist(undefined, extra) rejected");
    await a.rejects(() => mc.scan(undefined, "extra"), TypeError, "scan(undefined, extra) rejected");
    const ops = [];
    for (let i = 0; i < 60; i++) {
        ops.push(mc.put("cw" + i, "val-" + i));
        if (i % 5 === 0) ops.push(mc.verify());
        if (i % 3 === 0) ops.push(mc.get("cw" + Math.max(0, i - 1)));
    }
    await Promise.all(ops);
    await mc.verify();
    await mc.close();
}));

await t.run();
