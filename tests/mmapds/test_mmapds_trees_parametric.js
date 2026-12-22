// covers: contract dyna:mmapds.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as DS from "dyna:mmapds";
import * as F from "dyna:file";

const t = suite("mmapds-trees-parametric");
const tr = createTracker("mmapds-trees");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-mmapds-t-");
    return tmpDir;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("constants, BTree, SortedSet, SortedMap, RBTree, WBTree, SkipList, OrderedMap", async (a) => {
    a.ok(DS.MIN_PARTITION_SIZE > 0 && DS.MAX_PARTITION_SIZE >= DS.DEFAULT_PARTITION_SIZE && DS.SLAB_SIZE > 0);
    const dir = ensureTmpDir();

    const btPath = dir.join("btree.ds");
    const bt = new DS.BTree({ path: btPath });
    for (let i = 0; i < 40; i++) bt.set(i * 2, "v" + i);
    a.eq(bt.size, 40);
    a.eq(bt.get(10), "v5");
    a.eq(bt.has(10), true);
    a.deep(bt.first(), [0, "v0"]);
    a.deep(bt.last(), [78, "v39"]);
    a.eq(bt.rank(10), 5);
    a.deep(bt.at(5), [10, "v5"]);
    a.eq((await bt.scan(4, 12, { limit: 10 })).items.length, 5);
    a.deep(await bt.getMany([0, 10, 999]), ["v0", "v5", undefined]);
    a.eq(bt.delete(10), true);
    await bt.persist({ full: true });
    a.eq(await bt.verify(), true);
    await bt.evictCold();
    await bt.compact();
    a.eq(bt.mmapStats().isDisk, true);
    bt.close();
    const bt2 = DS.BTree.open({ path: btPath });
    a.eq(bt2.size, 39);
    a.eq(bt2.get(12), "v6");
    bt2.clear();
    bt2.dispose();
    tr.hitN("roundtrip", 15, "BTree");

    const ss = new DS.SortedSet();
    for (const x of [10, 30, 20, 40, 20]) ss.add(x);
    a.eq(ss.size, 4);
    a.eq(ss.has(20), true);
    a.eq(ss.first(), 10);
    a.eq(ss.last(), 40);
    a.eq(ss.floor(25), 20);
    a.eq(ss.ceil(25), 30);
    a.eq(ss.rank(30), 2);
    a.eq(ss.at(1), 20);
    a.deep(ss.rangeQuery(15, 35), [20, 30]);
    a.eq((await ss.scan(10, 40)).items.length, 4);
    a.deep(ss.toArray(), [10, 20, 30, 40]);
    a.eq(ss.delete(20), true);
    a.eq(await ss.verify(), true);
    ss.clear();
    ss.close();

    const sm = new DS.SortedMap();
    sm.set(3, "c").set(1, "a").set(2, "b");
    a.eq(sm.size, 3);
    a.eq(sm.get(2), "b");
    a.eq(sm.firstKey(), 1);
    a.eq(sm.lastKey(), 3);
    a.eq(sm.floorKey(2.5), 2);
    a.eq(sm.ceilKey(1.5), 2);
    a.deep(sm.keys(), [1, 2, 3]);
    a.eq(sm.rangeQuery(1, 2).length, 2);
    a.eq((await sm.scan(1, 3)).items.length, 3);
    sm.delete(2);
    sm.close();

    for (const [name, Cls] of [["RBTree", DS.RBTree], ["WBTree", DS.WBTree], ["SkipList", DS.SkipList]]) {
        const trInst = new Cls({ keys: "string" });
        trInst.set("b", 2).set("a", 1).set("c", 3);
        a.eq(trInst.size, 3);
        a.eq(trInst.get("a"), 1);
        a.eq(trInst.has("b"), true);
        a.eq(trInst.firstKey(), "a");
        a.eq(trInst.lastKey(), "c");
        a.eq(trInst.floorKey("b"), "b");
        a.eq(trInst.ceilKey("b"), "b");
        a.deep(trInst.keys(), ["a", "b", "c"]);
        a.deep(trInst.values(), [1, 2, 3]);
        a.eq(trInst.entries().length, 3);
        if (name !== "RBTree") {
            a.eq(trInst.rank("b"), 1);
            a.deep(trInst.at(1), ["b", 2]);
        }
        a.eq(trInst.delete("b"), true);
        a.eq(await trInst.verify(), true);
        trInst.clear();
        trInst.close();
        tr.hitN("roundtrip", 10, name);
    }

    const om = new DS.OrderedMap();
    om.set("app:1", 1).set("app:2", 2).set("beta", 3).set("cat", 4);
    a.eq(om.firstKey(), "app:1");
    a.eq(om.lastKey(), "cat");
    a.eq(om.lowerKey("beta"), "app:2");
    a.eq(om.higherKey("beta"), "cat");
    a.eq(om.rank("beta"), 2);
    a.deep(om.at(2), ["beta", 3]);
    a.eq(om.prefix("app:").length, 2);
    a.eq(om.rangeQuery("app:1", "beta", { reverse: true }).length, 3);
    a.eq(om.deleteRange("app:1", "app:2"), 2);
    om.close();
    tr.hitN("roundtrip", 12, "Sorted/OrderedMap");
});

t.test("RangeSet, RangeMap, IntervalTree, ZSet, XArray, SyntaxTree, and randomized model checks", async (a) => {
    const rs = new DS.RangeSet();
    rs.add(0, 10).add(5, 20).add(30, 40);
    a.eq(rs.size, 2);
    a.eq(rs.measure, 30);
    a.eq(rs.contains(15), true);
    a.eq(rs.encloses(2, 18), true);
    a.eq(rs.intersects(19, 25), true);
    rs.remove(8, 12);
    a.eq(rs.contains(10), false);
    a.ok((await rs.ranges()).length === 3);
    a.ok((await rs.complement(0, 40)).length >= 2);
    a.ok((await rs.scan(0, 40)).items.length >= 2);
    rs.close();

    const rm = new DS.RangeMap();
    rm.put(0, 10, "a").put(5, 15, "b");
    a.eq(rm.get(2), "a");
    a.eq(rm.get(10), "b");
    rm.remove(6, 9);
    a.eq(rm.get(7), undefined);
    a.ok(rm.entries().length >= 2);
    rm.close();

    const it = new DS.IntervalTree();
    it.insert(1, 5, "x").insert(3, 8, "y").insert(10, 12, "z");
    a.eq(it.size, 3);
    a.eq((await it.overlapping(4, 6)).length, 2);
    a.eq((await it.at(4)).length, 2);
    it.close();

    const zs = new DS.ZSet();
    a.eq(zs.add("alice", 10), true);
    a.eq(zs.add("bob", 20), true);
    a.eq(zs.add("carol", 30), true);
    a.eq(zs.incrBy("alice", 15), 25);
    a.eq(zs.score("alice"), 25);
    a.eq(zs.rank("bob"), 0);
    a.eq(zs.revRank("carol"), 0);
    a.deep(zs.at(1), ["alice", 25]);
    a.eq(zs.range(0, 2).length, 3);
    a.eq(zs.countByScore(15, 30), 3);
    a.eq(zs.rangeByScore(20, 30).length, 3);
    a.deep(zs.popMin(), ["bob", 20]);
    a.deep(zs.popMax(), ["carol", 30]);
    zs.close();

    const xa = new DS.XArray();
    xa.set(10, "ten").set(1000n, "thousand");
    a.eq(xa.get(10), "ten");
    a.eq(xa.get(1000n), "thousand");
    a.eq(xa.mark(10, 0, true), true);
    a.eq(xa.isMarked(10, 0), true);
    a.deep(xa.next(0), [10, "ten"]);
    a.deep(xa.nextMarked(0, 0), [10, "ten"]);
    a.eq((await xa.findMarked(0, 0, 2000)).length, 1);
    a.eq((await xa.scan(0, 2000)).items.length, 2);
    a.eq(xa.eraseRange(0, 50), 1);
    xa.close();

    const st = DS.SyntaxTree.fromParents({
        columns: {
            parent: new Uint32Array([0xffffffff, 0, 0, 1]),
            kind: new Uint16Array([0, 1, 2, 2]),
            role: new Uint8Array([0, 1, 2, 1]),
            tok: new Uint32Array([0, 0, 2, 0]),
            tokEnd: new Uint32Array([3, 2, 3, 1]),
            value: new Uint32Array([0, 10, 20, 30]),
        },
        kinds: ["Root", "Expr", "Lit"],
        roles: ["none", "lhs", "rhs"],
    });
    a.eq(st.size, 4);
    a.eq(st.roots, 1);
    a.eq(st.kindName(0), "Root");
    a.eq(st.children(0).length, 2);
    a.eq(st.ofKind("Lit").length, 2);
    a.eq(st.isAncestor(0, 2), true);
    a.eq(st.ancestorOfKind(2, "Expr"), 1);
    a.eq(st.childByRole(0, "lhs"), 1);
    a.eq((await st.findInSubtree(0, { kind: "Lit" })).length, 2);
    a.eq(await st.equals(st), true);
    const stClone = await st.clone();
    a.eq(await st.equals(stClone), true);
    stClone.close();
    st.close();
    tr.hitN("roundtrip", 30, "Range/Interval/ZSet/XArray/SyntaxTree");

    const rng = makeRng(5401);
    const btRand = new DS.BTree();
    const ref = new Map();
    const iters = sanScale(420, 150);
    for (let i = 0; i < iters; i++) {
        const k = rng.int(100);
        if (rng.int(3) < 2) {
            const v = rng.int(10000);
            btRand.set(k, v);
            ref.set(k, v);
        } else {
            a.eq(btRand.delete(k), ref.delete(k));
        }
        a.eq(btRand.get(k), ref.get(k));
        a.eq(btRand.size, ref.size);
        tr.hit("random", "BTree.modelCheck");
    }
    btRand.close();
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
