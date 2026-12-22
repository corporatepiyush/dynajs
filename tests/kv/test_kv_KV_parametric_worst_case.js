// covers: contract dyna:kv.KV -- option and key limits, unknown keys, pure-JSON API, use after close, lock contention, damaged files
import { words } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources } from "../lib/worstcase.js";
import { KV } from "dyna:kv";
import * as F from "dyna:file";

const t = suite("kv-worst-case-KV");
const withDir = async (f) => { const dir = F.makeTempDir("dyna-param-kvw-"); try { await f(dir); } finally { F.removeAll(dir); } };
const refused = async (a, f, type, msg) => {
    let err;
    try { await f(); } catch (e) { err = e; }
    a.ok(err !== undefined && (!type || err instanceof type), msg + ": " + (err === undefined ? "accepted" : String(err)));
};

t.test("pure-JSON options, ranges, and unknown keys are strictly validated", (a) => withDir(async (dir) => {
    await refused(a, () => KV.open(), TypeError, "0 args to KV.open");
    await refused(a, () => KV.open(null), TypeError, "null to KV.open");
    await refused(a, () => KV.open(dir), TypeError, "positional KV.open(dir)");
    await refused(a, () => KV.open(String(dir)), TypeError, "positional string KV.open(str)");
    await refused(a, () => KV.open({ path: dir }, {}), TypeError, "2 args to KV.open");
    await refused(a, () => KV.open({}), TypeError, "KV.open without path");
    await refused(a, () => KV.open({ path: undefined }), TypeError, "KV.open path:undefined");
    await refused(a, () => KV.open({ path: 123 }), TypeError, "KV.open numeric path");
    await refused(a, () => KV.open({ path: "" }), RangeError, "KV.open empty path");
    await refused(a, () => new KV(dir), TypeError, "positional Path new KV(dir)");
    await refused(a, () => new KV(String(dir)), TypeError, "positional string new KV(str)");
    await refused(a, () => new KV(null), TypeError, "new KV(null)");
    await refused(a, () => new KV(123), TypeError, "new KV(123)");
    await refused(a, () => new KV({}, {}), TypeError, "2 args to new KV");
    await refused(a, () => new KV({ path: dir, readOnly: true }), TypeError, "readOnly:true on new KV");
    await refused(a, () => new KV({ path: dir, readOnly: false }), TypeError, "readOnly:false on new KV");
    await refused(a, () => new KV({ readOnly: true }), TypeError, "memory readOnly on new KV");
    await refused(a, () => new KV({ bogus: 1 }), TypeError, "unknown option on new KV");

    const rangeBad = [
        { flushBytes: 0 }, { flushBytes: 2 ** 30 + 1 }, { flushBytes: NaN }, { flushBytes: Infinity },
        { partitionSize: 0 }, { partitionSize: 16384 }, { partitionSize: 65537 }, { partitionSize: 196608 },
        { partitionSize: 65536.5 }, { partitionSize: 128 * 1024 * 1024 },
        { metaPartitionSize: 0 }, { metaPartitionSize: 8192 }, { metaPartitionSize: 20000 }, { metaPartitionSize: 49152 },
        { metaPartitionSize: 32 * 1024 * 1024 },
        { maxResidentBytes: 1024 }, { valueThreshold: -1 }, { valueThreshold: 64 * 1024 * 1024 + 1 },
        { bloomBits: 33 }, { bloomBits: -1 },
        { l0Trigger: 0 }, { l0Trigger: 1000001 }, { l0Stop: 0 }, { l0Stop: 3 }, { l0Stop: 1000001 },
        { l0Trigger: 4, l0Stop: 3 }, { levelBytes: 0 }, { tableBytes: 0 }, { levelMult: 1 }, { levelMult: 101 },
    ];
    for (const o of rangeBad) {
        await refused(a, async () => (await KV.open({ path: dir, ...o })).close(), RangeError, JSON.stringify(o));
    }
    for (const o of [{ partitionSize: "65536" }, { levelBytes: "4096" }, { preload: 1 }, { background: "yes" }]) {
        await refused(a, async () => (await KV.open({ path: dir, ...o })).close(), TypeError, JSON.stringify(o));
    }
    for (const o of [{ bogus: 1 }, { cacheBytes: 4096 }, { blockSize: 4096 }, { manifestBytes: 16384 }, { sync: true }]) {
        await refused(a, () => KV.open({ path: dir, ...o }), TypeError, "removed/unknown open option " + JSON.stringify(o));
        await refused(a, () => new KV({ path: dir, ...o }), TypeError, "removed/unknown ctor option " + JSON.stringify(o));
    }
    const regFile = dir + "/not_a_dir";
    F.writeFile(regFile, "file");
    await refused(a, () => KV.open({ path: regFile }), Error, "open regular file as dir");

    const db = await KV.open({ path: dir });
    await refused(a, () => db.put("k", "v", { sync: true }), TypeError, "removed put sync option");
    await refused(a, () => db.del("k", { sync: true }), TypeError, "removed del sync option");
    await refused(a, () => db.delRange("a", "b", { sync: true }), TypeError, "extra arg on delRange");
    await refused(a, () => db.batch([], { sync: true }), TypeError, "removed batch sync option");
    await refused(a, () => db.persist(true), TypeError, "positional persist(true)");
    await refused(a, () => db.persist(null), TypeError, "persist(null)");
    await refused(a, () => db.persist({ full: 1 }), TypeError, "persist({ full: 1 })");
    await refused(a, () => db.persist({ bogus: 1 }), TypeError, "unknown persist option");
    await refused(a, () => db.scan(null), TypeError, "scan(null)");
    await refused(a, () => db.scan("prefix"), TypeError, "scan(string)");
    await refused(a, () => db.scan({ bogus: 1 }), TypeError, "unknown scan option");
    await refused(a, () => db.range({ bogus: 1 }), TypeError, "unknown range option");
    await refused(a, () => db.scan({ limit: 1048577 }), RangeError, "limit > max");
    await refused(a, () => db.scan({ limit: -1 }), RangeError, "negative limit");
    await refused(a, () => db.scan({ limit: 1.5 }), RangeError, "fractional limit");
    await refused(a, () => db.scan({ reverse: 1 }), TypeError, "non-boolean reverse");
    await db.close();
}));

t.test("key and value size limits; a refused batch writes nothing", (a) => withDir(async (dir) => {
    const db = await KV.open({ path: dir });
    const k65536 = new Uint8Array(65536);
    await db.put(new Uint8Array(65535), "v");
    await refused(a, () => db.put(k65536, "v"), RangeError, "put 65536B key");
    await refused(a, () => db.get(k65536), RangeError, "get 65536B key");
    await refused(a, () => db.has(k65536), RangeError, "has 65536B key");
    await refused(a, () => db.del(k65536), RangeError, "del 65536B key");
    await refused(a, () => db.delRange(k65536, "z"), RangeError, "delRange 65536B start");
    await refused(a, () => db.delRange("a", k65536), RangeError, "delRange 65536B end");
    await refused(a, () => db.scan({ start: k65536 }), RangeError, "scan 65536B start");
    await refused(a, () => db.scan({ end: k65536 }), RangeError, "scan 65536B end");
    await refused(a, () => db.scan({ prefix: k65536 }), RangeError, "scan 65536B prefix");
    await refused(a, () => db.put("k"), TypeError, "put missing value");
    await refused(a, () => db.put("k", 123), TypeError, "put numeric value");
    await refused(a, () => db.batch([{ type: "put", key: "first", value: "1" }, { type: "put", key: k65536, value: "2" }]), RangeError, "batch oversized");
    a.eq(await db.has("first"), false, "nothing written on failed batch");
    for (const bad of [
        null, 1, {}, [{}], [{ type: "nop", key: "a" }], [null],
        [{ type: "put", key: "k" }], [{ type: "del" }], [{ type: "delRange", start: "a" }],
        [{ type: "put", key: "k", value: "v", extra: 1 }],
    ]) {
        await refused(a, () => db.batch(bad), TypeError, "batch " + JSON.stringify(bad));
    }
    for (const bad of nonByteSources()) if (typeof bad !== "string") await refused(a, () => db.put(bad, "v"), TypeError, "key " + typeof bad);
    await db.close();
}));

t.test("every method rejects with TypeError after close; snapshot closes with parent; second RW open locked out", (a) => withDir(async (dir) => {
    const db = await KV.open({ path: dir });
    await refused(a, () => KV.open({ path: dir }), Error, "second open");
    const snap = await db.snapshot();
    await refused(a, () => snap.scan({ bogus: 1 }), TypeError, "snap.scan unknown option");
    await refused(a, () => snap.range({ bogus: 1 }), TypeError, "snap.range unknown option");
    await db.close();
    await db.close();
    a.eq(db.closed, true);
    a.eq(snap.closed, true, "snapshot marked closed when parent closes");
    for (const [n, f] of [
        ["get", () => db.get("a")], ["has", () => db.has("a")], ["put", () => db.put("a", "b")],
        ["del", () => db.del("a")], ["delRange", () => db.delRange("a", "b")], ["batch", () => db.batch([])],
        ["scan", () => db.scan()], ["range", () => db.range()], ["snapshot", () => db.snapshot()],
        ["flush", () => db.flush()], ["compact", () => db.compact()], ["persist", () => db.persist()],
        ["verify", () => db.verify()], ["evictCold", () => db.evictCold()], ["stats", () => db.stats()],
    ]) await refused(a, f, TypeError, n);
    for (const [n, f] of [
        ["snap.get", () => snap.get("a")], ["snap.has", () => snap.has("a")],
        ["snap.scan", () => snap.scan()], ["snap.range", () => snap.range()],
    ]) await refused(a, f, TypeError, n);
    await refused(a, () => KV.open({ path: dir + "/missing/deeper", readOnly: true }), Error, "readOnly missing directory");
}));

t.test("a damaged store either opens or throws an Error, and reads never return a changed value", async (a) => {
    for (const [which, where, bit] of words("kv/damage", sanScale(12, 6), 3)) {
        await withDir(async (dir) => {
            let db = await KV.open({ path: dir, flushBytes: 512, valueThreshold: 16 });
            for (let i = 0; i < 30; i++) await db.put("key" + i, "value-payload-" + i + "-" + "x".repeat(20));
            await db.persist({ full: false });
            await db.close();
            const files = F.readDir(dir).map((e) => (typeof e === "string" ? e : e.name)).filter((n) => F.readBytes(dir + "/" + n).length > 0);
            const path = dir + "/" + files[which % files.length];
            const data = F.readBytes(path);
            a.ok(data.length > 0, "a file to damage");
            const at = where % data.length;
            data[at] ^= 1 << (bit % 8);
            F.writeFile(path, data);
            try {
                db = await KV.open({ path: dir });
            } catch (e) { a.ok(e instanceof Error); return; }
            for (let i = 0; i < 30; i++) {
                try {
                    const v = await db.get("key" + i);
                    const want = "value-payload-" + i + "-" + "x".repeat(20);
                    if (v !== undefined && new TextDecoder().decode(v) !== want) {
                        a.ok(false, "silently changed key" + i + " after flipping " + path.split("/").pop() + " byte " + at);
                        break;
                    }
                } catch (e) { a.ok(e instanceof Error); }
            }
            a.ok(true);
            await db.close();
        });
    }
});

await t.run();
