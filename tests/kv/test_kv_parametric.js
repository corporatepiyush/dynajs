// covers: contract dyna:kv.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import { KV } from "dyna:kv";
import * as F from "dyna:file";

const t = suite("kv-parametric");
const tr = createTracker("kv");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-kv-");
    return tmpDir;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("KV open, put/get/has/del/delRange, batch, scan/range, MVCC snapshot, flush, compact, persist, verify, reopen", async (a) => {
    const dir = ensureTmpDir().join("store1");
    F.makeDir(dir, { recursive: true });
    const td = new TextDecoder();

    const kv = await KV.open({ path: dir, flushBytes: 4096, partitionSize: 65536, metaPartitionSize: 16384, bloomBits: 10 });
    a.eq(kv.closed, false);

    await kv.put("a:1", "one");
    await kv.put("a:2", "two");
    await kv.put("b:1", "bee");
    a.eq(await kv.has("a:1"), true);
    a.eq(await kv.has("missing"), false);
    a.eq(td.decode(await kv.get("a:1")), "one");
    a.eq(await kv.get("missing"), undefined);

    const snap = await kv.snapshot();
    a.ok(snap.seq > 0);
    a.eq(snap.closed, false);

    await kv.batch([
        { type: "put", key: "a:1", value: "ONE-NEW" },
        { type: "put", key: "a:3", value: "three" },
        { type: "del", key: "b:1" },
    ]);
    a.eq(td.decode(await kv.get("a:1")), "ONE-NEW");
    a.eq(await kv.has("b:1"), false);
    a.eq(td.decode(await snap.get("a:1")), "one", "snapshot preserves old value");
    a.eq(await snap.has("b:1"), true, "snapshot preserves deleted key");
    a.eq((await snap.scan({ prefix: "a:" })).length, 2);
    a.eq((await snap.range({ prefix: "a:", reverse: true })).length, 2);
    snap.close();
    a.eq(snap.closed, true);

    const asc = await kv.scan({ prefix: "a:" });
    a.deep(asc.map((e) => td.decode(e.key)), ["a:1", "a:2", "a:3"]);
    const rev = await kv.range({ start: "a:1", end: "a:3", reverse: true, limit: 10 });
    a.deep(rev.map((e) => td.decode(e.key)), ["a:2", "a:1"]);

    await kv.del("a:2");
    await kv.put("z:1", "z1");
    await kv.put("z:2", "z2");
    await kv.delRange("z:1", "z:2");
    a.eq(await kv.has("z:1"), false);
    a.eq(await kv.has("z:2"), true);
    await kv.del("z:2");
    await kv.flush();
    await kv.compact();
    await kv.persist();
    await kv.verify();
    await kv.evictCold();
    const st = await kv.stats();
    a.ok(st.lastSeq > 0 && Array.isArray(st.levelTables) && st.partitionSize === 65536 && st.persistCount === 1);

    await kv.close();
    a.eq(kv.closed, true);
    await a.rejects(() => kv.get("a:1"), TypeError);

    const kv2 = await KV.open({ path: dir });
    a.eq(td.decode(await kv2.get("a:1")), "ONE-NEW");
    a.eq(await kv2.has("a:2"), false);
    a.eq(td.decode(await kv2.get("a:3")), "three");
    await kv2[Symbol.asyncDispose]();
    a.eq(kv2.closed, true);

    await a.rejects(() => KV.open({ path: dir, bogus: 1 }), TypeError);
    tr.hitN("roundtrip", 26, "KV.core");
});

t.test("KV randomized model-checking state machine against JS Map (memory + disk)", async (a) => {
    for (const mode of ["memory", "disk"]) {
        const dir = mode === "disk" ? ensureTmpDir().join("store-fuzz-" + mode) : null;
        if (dir) F.makeDir(dir, { recursive: true });
        const kv = mode === "disk" ? await KV.open({ path: dir, flushBytes: 1 << 20 }) : new KV();
        const model = new Map();
        const rng = makeRng(4801);
        const td = new TextDecoder();

        const batches = sanScale(48, 20);
        for (let b = 0; b < batches; b++) {
            const ops = [];
            for (let j = 0; j < 10; j++) {
                const key = "k" + String(rng.int(40)).padStart(3, "0");
                if (rng.int(3) < 2) {
                    const val = rng.ascii(rng.range(0, 32));
                    ops.push({ type: "put", key, value: val });
                    model.set(key, val);
                } else {
                    ops.push({ type: "del", key });
                    model.delete(key);
                }
                tr.hit("random", "KV.modelCheck");
            }
            await kv.batch(ops);
            if (b % 12 === 11) {
                const entries = await kv.scan({});
                const wantSorted = Array.from(model.keys()).sort();
                a.deep(entries.map((e) => td.decode(e.key)), wantSorted);
                for (const e of entries) a.eq(td.decode(e.value), model.get(td.decode(e.key)));
            }
        }
        await kv.close();
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
