// covers: contract dyna:kv.KV -- option and key limits, unknown keys, use after close, lock contention, damaged files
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

t.test("options outside the documented ranges and unknown keys are refused", (a) => withDir(async (dir) => {
    for (const o of [{ flushBytes: 0 }, { flushBytes: 2 ** 30 + 1 }, { cacheBytes: -1 }, { blockSize: 0 }, { blockSize: 2 ** 24 + 1 }, { bloomBits: 33 }, { bloomBits: -1 }, { l0Trigger: 0 },
        { l0Trigger: 4, l0Stop: 3 }, { levelMult: 1 }, { levelMult: 101 }, { manifestBytes: 0 }]) await refused(a, async () => (await KV.open(dir, o)).close(), null, JSON.stringify(o));
    await refused(a, () => KV.open(dir, { bogus: 1 }), TypeError, "unknown open option");
    const db = await KV.open(dir);
    await refused(a, () => db.put("k", "v", { bogus: 1 }), TypeError, "unknown write option");
    await refused(a, () => db.scan({ bogus: 1 }), TypeError, "unknown scan option");
    await refused(a, () => db.scan({ limit: 1048577 }), null, "limit");
    await refused(a, () => db.scan({ limit: -1 }), null, "negative limit");
    await db.close();
}));

t.test("key and value size limits; a refused batch writes nothing", (a) => withDir(async (dir) => {
    const db = await KV.open(dir);
    await db.put(new Uint8Array(65535), "v");
    await refused(a, () => db.put(new Uint8Array(65536), "v"), null, "65536 byte key");
    await refused(a, () => db.batch([{ type: "put", key: "first", value: "1" }, { type: "put", key: new Uint8Array(65536), value: "2" }]), null, "batch");
    a.eq(await db.has("first"), false, "nothing written");
    for (const bad of [null, 1, {}, [{}], [{ type: "nop", key: "a" }], [null]]) await refused(a, () => db.batch(bad), null, "batch " + JSON.stringify(bad));
    for (const bad of nonByteSources()) if (typeof bad !== "string") await refused(a, () => db.put(bad, "v"), TypeError, "key " + typeof bad);
    await db.close();
}));

t.test("every method rejects with TypeError after close; a second open is locked out", (a) => withDir(async (dir) => {
    const db = await KV.open(dir);
    await refused(a, () => KV.open(dir), null, "second open");
    const snap = await db.snapshot();
    await db.close();
    await db.close();
    a.eq(db.closed, true);
    for (const [n, f] of [["get", () => db.get("a")], ["has", () => db.has("a")], ["put", () => db.put("a", "b")], ["del", () => db.del("a")], ["batch", () => db.batch([])],
        ["scan", () => db.scan()], ["snapshot", () => db.snapshot()], ["flush", () => db.flush()], ["compact", () => db.compact()], ["stats", () => db.stats()]]) await refused(a, f, TypeError, n);
    await refused(a, () => snap.get("a"), null, "snapshot after close");
    await refused(a, () => KV.open(dir + "/missing/deeper"), null, "missing directory");
}));

t.test("a damaged store either opens or throws an Error, and reads never return a changed value", async (a) => {
    for (const [which, where, bit] of words("kv/damage", sanScale(12, 6), 3)) {
        await withDir(async (dir) => {
            let db = await KV.open(dir, { flushBytes: 512 });
            for (let i = 0; i < 30; i++) await db.put("key" + i, "value-" + i);
            await db.close();
            const files = F.readDir(dir).map((e) => (typeof e === "string" ? e : e.name)).filter((n) => !/lock/i.test(n) && F.readBytes(dir + "/" + n).length > 0);
            const path = dir + "/" + files[which % files.length];
            const data = F.readBytes(path);
            a.ok(data.length > 0, "a file to damage");
            const at = where % data.length;
            data[at] ^= 1 << (bit % 8);
            F.writeFile(path, data);
            try {
                db = await KV.open(dir);
            } catch (e) { a.ok(e instanceof Error); return; }
            for (let i = 0; i < 30; i++) {
                try {
                    const v = await db.get("key" + i);
                    if (v !== undefined && new TextDecoder().decode(v) !== "value-" + i) { a.ok(false, "silently changed key" + i + " after flipping " + path.split("/").pop() + " byte " + at); break; }
                } catch (e) { a.ok(e instanceof Error); }
            }
            a.ok(true);
            await db.close();
        });
    }
});

await t.run();
