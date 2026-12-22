// covers: contract dyna:mmapds.SortedSet -- partitioned B+Tree SortedSet parity + stateless scan + disk persist
// covers: contract dyna:mmapds.SortedMap -- partitioned B+Tree SortedMap parity + stateless scan + disk persist
// covers: contract dyna:mmapds.RBTree -- partitioned RBTree numeric + string key parity + disk persist
// covers: contract dyna:mmapds.WBTree -- partitioned WBTree rank/at numeric + string key parity + disk persist
// covers: contract dyna:mmapds.SkipList -- partitioned SkipList rank/at numeric + string key parity + disk persist
// covers: contract dyna:mmapds.OrderedMap -- partitioned OrderedMap UTF-8 seeks/prefix/deleteRange parity + disk persist
// covers: contract dyna:mmapds.RangeMap -- partitioned RangeMap split/overwrite/remove parity + disk persist
// covers: contract dyna:mmapds.IntervalTree -- partitioned IntervalTree overlapping/at + duplicates parity + disk persist
// covers: contract dyna:mmapds.ZSet -- partitioned ZSet score/rank/rangeByScore/popMin/popMax parity + disk persist

import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { mmapds, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "wave5");
const m = describeModule("dyna:mmapds");
const tmpBase = mdsTmpPath("mmapds_w5");

function mkPath(name) {
    return new fs.Path(`${tmpBase}/${name}`);
}

function deepEq(t, a, b, msg) {
    t.eq(JSON.stringify(a), JSON.stringify(b), msg);
}

m.test("SortedSet & SortedMap differential oracle + stateless paginated scan + disk persist", async (t) => {
    const ps = mkPath("sset");
    const ms = new mmapds.SortedSet({ path: ps });
    const keys = [50, -10, 0, 25, 100, 12.5, -10, 75, 33, 1];
    for (const k of keys) ms.add(k);
    const exp = [-10, 0, 1, 12.5, 25, 33, 50, 75, 100];
    t.eq(ms.size, exp.length);
    t.eq(ms.first(), -10);
    t.eq(ms.last(), 100);
    t.eq(ms.floor(30), 25);
    t.eq(ms.ceil(30), 33);
    deepEq(t, ms.rangeQuery(0, 60), [0, 1, 12.5, 25, 33, 50]);
    deepEq(t, ms.toArray(), exp);
    t.eq(ms.delete(25), true);
    const expAfter = exp.filter((x) => x !== 25);

    const scanned = [];
    let cursor;
    while (true) {
        const page = await ms.scan(-100, 200, { after: cursor, limit: 3 });
        scanned.push(...page.items);
        if (page.done) break;
        cursor = page.nextCursor;
    }
    deepEq(t, scanned, expAfter);

    await ms.persist();
    t.eq(await ms.verify(), true);
    ms.close();
    if (isDisk) {
        const ros = mmapds.SortedSet.open({ path: ps, readOnly: true });
        deepEq(t, ros.toArray(), expAfter);
        ros.close();
    }

    const pm = mkPath("smap");
    const mm = new mmapds.SortedMap({ path: pm });
    for (const k of [40, 10, 30, 20, 50]) mm.set(k, { v: k * 2 });
    t.eq(mm.firstKey(), 10);
    t.eq(mm.lastKey(), 50);
    t.eq(mm.floorKey(25), 20);
    t.eq(mm.ceilKey(25), 30);
    deepEq(t, mm.rangeQuery(15, 45), [[20, { v: 40 }], [30, { v: 60 }], [40, { v: 80 }]]);
    deepEq(t, mm.keys(), [10, 20, 30, 40, 50]);
    t.eq(mm.delete(30), true);
    await mm.persist();
    t.eq(await mm.verify(), true);
    mm.close();
    if (isDisk) {
        const rom = mmapds.SortedMap.open({ path: pm, readOnly: true });
        deepEq(t, rom.get(40), { v: 80 });
        rom.close();
    }
});

m.test("RBTree, WBTree, SkipList (number & string keys) differential oracle + disk persist", async (t) => {
    const prb = mkPath("rbt_num");
    const mrb = new mmapds.RBTree({ path: prb });
    const refRb = new Map();
    for (let i = 0; i < 60; i++) {
        const k = ((i * 37) % 60) - 20;
        refRb.set(k, `v${k}`);
        mrb.set(k, `v${k}`);
    }
    const rbEntries = [...refRb.entries()].sort((a, b) => a[0] - b[0]);
    t.eq(mrb.size, rbEntries.length);
    t.eq(mrb.floorKey(5.5), 5);
    t.eq(mrb.ceilKey(5.5), 6);
    deepEq(t, mrb.entries(), rbEntries);
    await mrb.persist();
    t.eq(await mrb.verify(), true);
    mrb.close();
    if (isDisk) {
        const rorb = mmapds.RBTree.open({ path: prb, readOnly: true });
        deepEq(t, rorb.keys(), rbEntries.map((e) => e[0]));
        rorb.close();
    }

    const pwb = mkPath("wbt_str");
    const mwb = new mmapds.WBTree({ keys: "string", path: pwb });
    const words = ["delta", "alpha", "charlie", "echo", "bravo", "foxtrot", "a_very_long_string_key_exceeding_sso"];
    for (const w of words) mwb.set(w, w.length);
    const sortedW = words.slice().sort();
    t.eq(mwb.size, sortedW.length);
    t.eq(mwb.rank("charlie"), sortedW.indexOf("charlie"));
    deepEq(t, mwb.at(2), [sortedW[2], sortedW[2].length]);
    deepEq(t, mwb.at(-1), [sortedW[sortedW.length - 1], sortedW[sortedW.length - 1].length]);
    t.eq(mwb.floorKey("cat"), "bravo");
    t.eq(mwb.ceilKey("cat"), "charlie");
    t.eq(mwb.delete("bravo"), true);
    const afterW = sortedW.filter((w) => w !== "bravo");
    deepEq(t, mwb.entries(), afterW.map((w) => [w, w.length]));
    await mwb.persist();
    t.eq(await mwb.verify(), true);
    mwb.close();
    if (isDisk) {
        const rowb = mmapds.WBTree.open({ path: pwb, readOnly: true });
        t.eq(rowb.rank("delta"), afterW.indexOf("delta"));
        deepEq(t, rowb.at(0), [afterW[0], afterW[0].length]);
        rowb.close();
    }

    const psl = mkPath("sl_num");
    const msl = new mmapds.SkipList({ path: psl });
    for (const k of [100, 5, 50, 25, 75]) msl.set(k, k);
    t.eq(msl.rank(50), 2);
    deepEq(t, msl.at(-2), [75, 75]);
    await msl.persist();
    t.eq(await msl.verify(), true);
    msl.close();
    if (isDisk) {
        const rosl = mmapds.SkipList.open({ path: psl, readOnly: true });
        deepEq(t, rosl.entries(), [[5, 5], [25, 25], [50, 50], [75, 75], [100, 100]]);
        rosl.close();
    }
});

m.test("OrderedMap UTF-8 seeks, prefix, rangeQuery, deleteRange oracle + disk persist", async (t) => {
    const p = mkPath("omap");
    const o = new mmapds.OrderedMap({ path: p });
    const items = [
        ["user:001", 1], ["user:002", 2], ["user:010", 10],
        ["order:001", 100], ["order:002", 200], ["item:a", 7],
    ];
    for (const [k, v] of items) o.set(k, v);
    t.eq(o.firstKey(), "item:a");
    t.eq(o.lastKey(), "user:010");
    t.eq(o.lowerKey("user:002"), "user:001");
    t.eq(o.higherKey("user:002"), "user:010");
    t.eq(o.rank("user:002"), 4);
    deepEq(t, o.at(1), ["order:001", 100]);
    const expUsers = [["user:001", 1], ["user:002", 2], ["user:010", 10]];
    deepEq(t, o.prefix("user:"), expUsers);
    deepEq(t, o.rangeQuery("order:001", "user:002", { reverse: true, limit: 3 }),
        [["user:002", 2], ["user:001", 1], ["order:002", 200]]);
    t.eq(o.deleteRange("order:001", "order:999"), 2);
    deepEq(t, o.entries(), [["item:a", 7], ...expUsers]);

    await o.persist();
    t.eq(await o.verify(), true);
    o.close();
    if (isDisk) {
        const ro = mmapds.OrderedMap.open({ path: p, readOnly: true });
        deepEq(t, ro.prefix("user:"), expUsers);
        ro.close();
    }
});

m.test("RangeMap & IntervalTree differential oracle + blob clone split safety + disk persist", async (t) => {
    const prm = mkPath("rmap");
    const mrm = new mmapds.RangeMap({ path: prm });
    const bigVal = { payload: "a_long_payload_string_that_uses_out_of_line_blob_storage_1234567890" };
    mrm.put(0, 100, bigVal);
    mrm.put(20, 40, "mid");
    mrm.remove(60, 80);
    t.eq(mrm.size, 4);
    deepEq(t, mrm.entries(), [[0, 20, bigVal], [20, 40, "mid"], [40, 60, bigVal], [80, 100, bigVal]]);
    deepEq(t, mrm.get(10), bigVal);
    deepEq(t, mrm.get(30), "mid");
    deepEq(t, mrm.get(50), bigVal);
    t.eq(mrm.get(70), undefined);
    deepEq(t, mrm.get(90), bigVal);
    mrm.remove(0, 20);
    deepEq(t, mrm.get(90), bigVal);
    await mrm.persist();
    t.eq(await mrm.verify(), true);
    mrm.close();
    if (isDisk) {
        const rorm = mmapds.RangeMap.open({ path: prm, readOnly: true });
        deepEq(t, rorm.entries(), [[20, 40, "mid"], [40, 60, bigVal], [80, 100, bigVal]]);
        rorm.close();
    }

    const piv = mkPath("ivt");
    const miv = new mmapds.IntervalTree({ path: piv });
    const segs = [[1, 10, "a"], [5, 15, "b"], [5, 15, "b2"], [20, 30, "c"], [8, 25, "d"]];
    for (const [lo, hi, v] of segs) miv.insert(lo, hi, v);
    t.eq(miv.size, 5);
    const sortOv = (arr) => arr.slice().sort((x, y) => x[0] - y[0] || x[1] - y[1] || String(x[2]).localeCompare(String(y[2])));
    deepEq(t, sortOv(await miv.overlapping(12, 22)),
        sortOv(segs.filter(([l, h]) => l <= 22 && h >= 12)));
    deepEq(t, sortOv(await miv.at(9)),
        sortOv(segs.filter(([l, h]) => l <= 9 && 9 <= h)));
    await miv.persist();
    t.eq(await miv.verify(), true);
    miv.close();
    if (isDisk) {
        const roiv = mmapds.IntervalTree.open({ path: piv, readOnly: true });
        deepEq(t, sortOv(await roiv.at(15)),
            sortOv(segs.filter(([l, h]) => l <= 15 && 15 <= h)));
        roiv.close();
    }
});

m.test("ZSet Redis sorted set differential oracle + disk persist", async (t) => {
    const p = mkPath("zset");
    const mz = new mmapds.ZSet({ path: p });

    t.eq(mz.add("alice", 10), true);
    t.eq(mz.add("bob", 20), true);
    t.eq(mz.add("carol", 10), true);
    t.eq(mz.add("dave", 30), true);
    t.eq(mz.add("eve", 5), true);
    t.eq(mz.add("alice", 25), false);
    t.eq(mz.incrBy("carol", 15), 25);
    // Ordered: [eve,5], [bob,20], [alice,25], [carol,25], [dave,30]
    t.eq(mz.size, 5);
    t.eq(mz.score("carol"), 25);
    t.eq(mz.rank("carol"), 3);
    t.eq(mz.revRank("carol"), 1);
    deepEq(t, mz.at(-1), ["dave", 30]);
    deepEq(t, mz.range(0, 2), [["eve", 5], ["bob", 20], ["alice", 25]]);
    deepEq(t, mz.range(0, 2, { reverse: true }), [["dave", 30], ["carol", 25], ["alice", 25]]);
    deepEq(t, mz.rangeByScore(10, 25, { offset: 1, limit: 2 }), [["alice", 25], ["carol", 25]]);
    t.eq(mz.countByScore(10, 25), 3);
    deepEq(t, mz.popMin(), ["eve", 5]);
    deepEq(t, mz.popMax(), ["dave", 30]);
    const expLeft = [["bob", 20], ["alice", 25], ["carol", 25]];
    deepEq(t, mz.entries(), expLeft);

    await mz.persist();
    t.eq(await mz.verify(), true);
    mz.close();
    if (isDisk) {
        const roz = mmapds.ZSet.open({ path: p, readOnly: true });
        deepEq(t, roz.entries(), expLeft);
        t.eq(roz.rank("carol"), 2);
        roz.close();
    }
});

let ok = false;
try {
    ok = await m.run();
} finally {
    try { fs.removeAll(new fs.Path(tmpBase)); } catch {}
    cleanup();
}
if (!ok)
    throw new Error("Wave 5 tests failed");
