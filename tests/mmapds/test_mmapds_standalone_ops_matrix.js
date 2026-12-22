// covers: contract dyna:mmapds.* -- exhaustive 46-class standalone store/ops lifecycle, rw/ro reopen, dual-open lock, slab/meta corruption fail-closed, cross-kind open rejection, and non-tmpfs real-FS fallocate path
import { suite } from "../lib/kit.js";
import * as M from "dyna:mmapds";
import * as F from "dyna:file";
import * as S from "dyna:sys";
import {
    cloneStoreDir, readMetaABSlots, corruptMetaSlot, corruptBothMetaSlots,
} from "../lib/storage_param_kit.js";

const { Path } = F;
const t = suite("mmapds-standalone-ops-matrix");
const tmpRoot = F.makeTempDir("dyna-mds-standalone-ops-");
const workFsDir = new Path(`.obj/mds-realfs-test-${S.pid()}-${Date.now()}`);
let seq = 0;
const mkDir = (tag) => new Path(`${tmpRoot}/${tag}_${seq++}`);

t.after(() => {
    F.removeAll(tmpRoot);
    try { F.removeAll(workFsDir); } catch (_) {}
});

function corruptFirstSlab(dir) {
    for (const ent of F.readDir(dir)) {
        if (ent.isFile && ent.name.endsWith(".part")) {
            const p = dir.join(ent.name);
            const buf = F.readBytes(p);
            if (buf.length > 128) {
                buf[64] ^= 0xff;
                F.writeFile(p, buf);
                return ent.name;
            }
        }
    }
    return null;
}

// Every one of the 46 exported dyna:mmapds classes:
// [name, baseOpts, statsFn, mutate1, mutate2, verifyData(inst, phase)]
const CLASSES = [
    ["BTree", () => ({}), "mmapStats",
        (x) => { x.set(1, "alpha_payload_beyond_sso_123456"); x.set(2, 42); },
        (x) => { x.set(3, "beta"); x.delete(2); },
        (x, p) => p === 1 ? x.get(1) === "alpha_payload_beyond_sso_123456" && x.get(2) === 42 : x.get(3) === "beta" && !x.has(2)],
    ["BloomFilter", () => ({ bits: 4096 }), "mmapStats",
        (x) => { x.add("k1"); x.add("k2"); },
        (x) => { x.add("k3"); },
        (x, p) => x.mayContain("k1") && x.mayContain("k2") && (p === 1 || x.mayContain("k3"))],
    ["CountMinSketch", () => ({ width: 128, depth: 4 }), "mmapStats",
        (x) => { x.add("a", 5); },
        (x) => { x.add("a", 7); },
        (x, p) => x.count("a") >= (p === 1 ? 5 : 12)],
    ["HyperLogLog", () => ({ precision: 10 }), "mmapStats",
        (x) => { for (let i = 0; i < 40; i++) x.add("u" + i); },
        (x) => { for (let i = 40; i < 80; i++) x.add("u" + i); },
        (x, p) => x.count() >= (p === 1 ? 25 : 50)],
    ["CuckooFilter", () => ({ capacity: 128 }), "mmapStats",
        (x) => { x.add("c1"); x.add("c2"); },
        (x) => { x.delete("c1"); x.add("c3"); },
        (x, p) => p === 1 ? x.mayContain("c1") && x.mayContain("c2") : !x.mayContain("c1") && x.mayContain("c3")],
    ["BitSet", () => ({ size: 1024 }), "mmapStats",
        (x) => { x.set(7); x.set(500); },
        (x) => { x.clear(7); x.set(900); },
        (x, p) => p === 1 ? x.get(7) && x.get(500) : !x.get(7) && x.get(500) && x.get(900)],
    ["Fenwick", () => ({ size: 16 }), "mmapStats",
        (x) => { x.update(0, 10); x.update(5, 20); },
        (x) => { x.update(5, 5); },
        (x, p) => x.prefixSum(5) === (p === 1 ? 30 : 35)],
    ["SegTree", () => ({ size: 16 }), "mmapStats",
        (x) => { x.update(1, 10); x.update(4, 25); },
        (x) => { x.update(4, 5); },
        (x, p) => x.rangeQuery(0, 5) === (p === 1 ? 35 : 15)],
    ["UnionFind", () => ({ size: 16 }), "mmapStats",
        (x) => { x.union(1, 2); x.union(2, 3); },
        (x) => { x.union(3, 8); },
        (x, p) => x.connected(1, 3) && (p === 1 ? !x.connected(1, 8) : x.connected(1, 8))],
    ["CSRGraph", () => ({ nodes: 4, edges: [[0, 1, 2], [1, 2, 3], [2, 3, 4]] }), "mmapStats",
        null, null,
        (x) => x.nodes === 4 && x.edgeCount === 3],
    ["KDTree", () => ({ points: [[0, 0], [3, 4], [10, 10]] }), "mmapStats",
        null, null,
        (x) => x.size === 3 && x.nearest([0.1, 0.1]) === 0],
    ["BKDTree", () => ({ values: [10, 20, 30, 40] }), "mmapStats",
        null, null,
        async (x) => x.size === 4 && (await x.rangeCount(15, 35)) === 2],
    ["SuffixArray", () => ({ text: "abracadabra" }), "mmapStats",
        null, null,
        (x) => x.count("abra") === 2],
    ["RStarTree", () => ({ dims: 2 }), "mmapStats",
        (x) => { x.insert([0, 0], [2, 2], 1); x.insert([5, 5], [7, 7], 2); },
        (x) => { x.remove([0, 0], [2, 2], 1); x.insert([1, 1], [3, 3], 3); },
        async (x, p) => p === 1 ? x.size === 2 : x.size === 2 && (await x.search([0.5, 0.5], [1.5, 1.5])).length === 1],
    ["RangeSet", () => ({}), "mmapStats",
        (x) => { x.add(10, 20); x.add(30, 40); },
        (x) => { x.add(18, 32); },
        (x, p) => p === 1 ? x.contains(15) && !x.contains(25) : x.contains(25) && x.contains(35)],
    ["TDigest", () => ({ compression: 50 }), "mmapStats",
        (x) => { for (let i = 1; i <= 100; i++) x.add(i); },
        (x) => { for (let i = 101; i <= 200; i++) x.add(i); },
        (x, p) => p === 1 ? x.count === 100 : x.count === 200],
    ["RoaringBitmap", () => ({}), "mmapStats",
        (x) => { x.add(1); x.add(70000); },
        (x) => { x.delete(1); x.add(140000); },
        (x, p) => p === 1 ? x.has(1) && x.has(70000) : !x.has(1) && x.has(140000)],
    ["Interner", () => ({}), "mmapStats",
        (x) => { x.intern("hello"); x.intern("world"); },
        (x) => { x.intern("standalone"); },
        (x, p) => x.has("hello") && (p === 1 || x.has("standalone"))],
    ["Trie", () => ({}), "mmapStats",
        (x) => { x.insert("apple"); x.insert("app"); },
        (x) => { x.delete("app"); x.insert("apricot"); },
        (x, p) => p === 1 ? x.has("app") && x.has("apple") : !x.has("app") && x.has("apricot")],
    ["PatriciaTrie", () => ({}), "mmapStats",
        (x) => { x.set("alpha", 10); x.set("alpine", 20); },
        (x) => { x.delete("alpha"); x.set("alps", 30); },
        (x, p) => p === 1 ? x.get("alpha") === 10 : !x.has("alpha") && x.get("alps") === 30],
    ["XArray", () => ({}), "mmapStats",
        (x) => { x.set(0, "v0"); x.set(1000, "v1000_out_of_line_payload"); },
        (x) => { x.delete(0); x.set(2000, 99); },
        (x, p) => p === 1 ? x.get(0) === "v0" : !x.has(0) && x.get(2000) === 99],
    ["InvertedIndex", () => ({}), "mmapStats",
        (x) => { x.add(1, "fast mmap storage"); x.add(2, "storage engine"); },
        (x) => { x.remove(1); x.add(3, "standalone mmap"); },
        async (x, p) => p === 1 ? (await x.search("mmap")).length === 1 : (await x.search("standalone")).length === 1 && (await x.search("fast")).length === 0],
    ["Graph", () => ({}), "mmapStats",
        (x) => { x.addNode(); x.addNode(); x.addNode(); x.addNode(); x.addEdge(0, 1, 1.5); x.addEdge(1, 2, 2.0); },
        (x) => { x.addEdge(2, 3, 3.0); },
        (x, p) => p === 1 ? x.hasEdge(0, 1) : x.hasEdge(0, 1) && x.hasEdge(2, 3)],
    ["LRU", () => ({ capacity: 32 }), "storeStats",
        (x) => { x.set("k1", "value_1_long_string_payload"); x.set("k2", 2); },
        (x) => { x.delete("k1"); x.set("k3", { nested: true }); },
        (x, p) => p === 1 ? x.get("k1") === "value_1_long_string_payload" : !x.has("k1") && x.get("k3").nested === true],
    ["Multiset", () => ({}), "stats",
        (x) => { x.add("a", 3); x.add("b", 1); },
        (x) => { x.remove("a", 2); x.add("c", 4); },
        (x, p) => p === 1 ? x.count("a") === 3 : x.count("a") === 1 && x.count("c") === 4],
    ["Multimap", () => ({}), "stats",
        (x) => { x.put("k", "v1"); x.put("k", "v2"); },
        (x) => { x.put("k2", "v3_long_blob_string_xyz"); },
        (x, p) => p === 1 ? x.get("k").length === 2 : x.get("k2")[0] === "v3_long_blob_string_xyz"],
    ["BiMap", () => ({}), "stats",
        (x) => { x.set("a", "one"); x.set("b", "two"); },
        (x) => { x.delete("a"); x.set("c", "three"); },
        (x, p) => p === 1 ? x.keyOf("one") === "a" : !x.has("a") && x.keyOf("three") === "c"],
    ["Table", () => ({}), "stats",
        (x) => { x.put("r1", "c1", 10); x.put("r1", "c2", 20); },
        (x) => { x.delete("r1", "c1"); x.put("r2", "c1", "cell_val"); },
        (x, p) => p === 1 ? x.get("r1", "c1") === 10 : !x.has("r1", "c1") && x.get("r2", "c1") === "cell_val"],
    ["ConsistentHash", () => ({}), "stats",
        (x) => { x.addNode("n1", 20); x.addNode("n2", 20); },
        (x) => { x.removeNode("n1"); x.addNode("n3", 20); },
        (x, p) => p === 1 ? x.hasNode("n1") : !x.hasNode("n1") && x.hasNode("n3")],
    ["TopK", () => ({ k: 4 }), "stats",
        (x) => { x.add("a", 10); x.add("b", 50); },
        (x) => { x.add("c", 90); },
        (x, p) => p === 1 ? x.count("b") >= 50 : x.count("c") >= 90],
    ["Deque", () => ({}), "stats",
        (x) => { x.pushBack("a"); x.pushFront("b_long_blob_payload_12345"); },
        (x) => { x.popFront(); x.pushBack("c"); },
        (x, p) => p === 1 ? x.peekFront() === "b_long_blob_payload_12345" : x.peekFront() === "a" && x.peekBack() === "c"],
    ["RingBuffer", () => ({ capacity: 8 }), "stats",
        (x) => { x.push("r1"); x.push("r2"); },
        (x) => { x.shift(); x.push("r3"); },
        (x, p) => p === 1 ? x.get(0) === "r1" : x.get(0) === "r2" && x.size === 2],
    ["List", () => ({}), "stats",
        (x) => { x.pushBack(10); x.pushBack(20); },
        (x) => { x.popFront(); x.pushBack(30); },
        (x, p) => p === 1 ? x.front() === 10 : x.front() === 20 && x.back() === 30],
    ["Heap", () => ({}), "stats",
        (x) => { x.push(30); x.push(10); x.push(20); },
        (x) => { x.pop(); x.push(5); },
        (x, p) => p === 1 ? x.peek() === 10 : x.peek() === 5],
    ["MinMaxHeap", () => ({}), "stats",
        (x) => { x.push(30); x.push(10); x.push(50); },
        (x) => { x.popMax(); x.push(5); },
        (x, p) => p === 1 ? x.peekMin() === 10 && x.peekMax() === 50 : x.peekMin() === 5 && x.peekMax() === 30],
    ["IndexedHeap", () => ({}), "stats",
        (x) => { x.push(1, 30); x.push(2, 10); },
        (x) => { x.push(1, 2); },
        (x, p) => p === 1 ? x.priority(2) === 10 : x.priority(1) === 2],
    ["SortedSet", () => ({}), "stats",
        (x) => { x.add(10); x.add(2); x.add(5); },
        (x) => { x.delete(2); x.add(1); },
        (x, p) => p === 1 ? x.first() === 2 : x.first() === 1 && !x.has(2)],
    ["SortedMap", () => ({}), "stats",
        (x) => { x.set(10, "ten"); x.set(2, "two_long_out_of_line_val"); },
        (x) => { x.delete(2); x.set(1, "one"); },
        (x, p) => p === 1 ? x.get(2) === "two_long_out_of_line_val" : !x.has(2) && x.get(1) === "one"],
    ["RBTree", () => ({}), "stats",
        (x) => { x.set(5, "v5"); x.set(1, "v1"); },
        (x) => { x.delete(1); x.set(0, "v0"); },
        (x, p) => p === 1 ? x.firstKey() === 1 : x.firstKey() === 0 && !x.has(1)],
    ["WBTree", () => ({ keys: "string" }), "stats",
        (x) => { x.set("beta", "b_long_payload_123456"); x.set("alpha", 1); },
        (x) => { x.delete("alpha"); x.set("aaa", 99); },
        (x, p) => p === 1 ? x.firstKey() === "alpha" : x.firstKey() === "aaa" && !x.has("alpha")],
    ["SkipList", () => ({ keys: "string" }), "stats",
        (x) => { x.set("k2", 2); x.set("k1", 1); },
        (x) => { x.delete("k1"); x.set("k0", 0); },
        (x, p) => p === 1 ? x.firstKey() === "k1" : x.firstKey() === "k0" && !x.has("k1")],
    ["OrderedMap", () => ({}), "stats",
        (x) => { x.set("user:2", 2); x.set("user:1", "one_long_string_payload"); },
        (x) => { x.delete("user:1"); x.set("user:0", 0); },
        (x, p) => p === 1 ? x.firstKey() === "user:1" : x.firstKey() === "user:0" && !x.has("user:1")],
    ["RangeMap", () => ({}), "stats",
        (x) => { x.put(0, 10, "a"); x.put(20, 30, "b"); },
        (x) => { x.put(5, 25, "mid_long_blob_string_1234"); },
        (x, p) => p === 1 ? x.get(5) === "a" && x.get(15) === undefined : x.get(15) === "mid_long_blob_string_1234"],
    ["IntervalTree", () => ({}), "stats",
        (x) => { x.insert(0, 10, "i1"); x.insert(5, 15, "i2"); },
        (x) => { x.insert(20, 30, "i3"); },
        async (x, p) => p === 1 ? (await x.at(7)).length === 2 : (await x.at(25)).length === 1],
    ["ZSet", () => ({}), "stats",
        (x) => { x.add("alice", 10); x.add("bob", 20); },
        (x) => { x.delete("alice"); x.add("carol", 30); },
        (x, p) => p === 1 ? x.score("alice") === 10 : x.score("alice") === undefined && x.score("carol") === 30],
    ["SyntaxTree", () => ({
        columns: { parent: new Uint32Array([0xffffffff, 0]), kind: new Uint16Array([0, 1]) },
        kinds: ["Root", "Leaf"],
    }), "mmapStats",
        null, null,
        (x) => x.size === 2 && x.kindName(1) === "Leaf"],
];

t.test("all 46 classes: full standalone ops lifecycle, rw/ro reopen, dual-open lock, and slab/meta corruption", async (a) => {
    a.eq(CLASSES.length, 46, "all 46 exported classes covered");

    for (const [name, baseOpts, statsFn, mutate1, mutate2, check] of CLASSES) {
        const Cls = M[name];

        // 1. In-memory full ops lifecycle
        const mem = new Cls({ ...baseOpts(), partitionSize: 65536, metaPartitionSize: 16384 });
        if (mutate1) mutate1(mem);
        a.ok(await check(mem, 1), `${name} mem phase1 data`);
        await mem.evictCold();
        if (typeof mem.compact === "function") await mem.compact();
        a.eq(await mem.verify(), true, `${name} mem verify`);
        await mem.persist();
        const ms = mem[statsFn]();
        a.eq(ms.isDisk, false, `${name} mem isDisk=false`);
        mem.close();

        // 2. Disk full ops lifecycle (2 persists so both A/B superblock slots become populated!)
        const dir = mkDir(`full_${name}`);
        const d = new Cls({ ...baseOpts(), path: dir, partitionSize: 65536, metaPartitionSize: 16384 });
        if (mutate1) mutate1(d);
        a.ok(await check(d, 1), `${name} disk phase1 data`);
        if (typeof d.compact === "function") await d.compact();
        await d.persist({ full: false });
        await d.persist({ full: true });
        a.eq(await d.verify(), true, `${name} disk verify`);
        await d.evictCold();

        // Dual-open writable lock while d is still open MUST fail closed
        a.throws(() => Cls.open({ path: dir }), undefined, `${name} dual writable open locked`);
        d.close();

        // 3. Writable reopen -> mutate2 -> compact -> persist -> verify -> close
        const rw = Cls.open({ path: dir });
        a.eq(rw[statsFn]().readOnly, false, `${name} rw open readOnly=false`);
        a.ok(await check(rw, 1), `${name} rw reopened phase1 data`);
        if (mutate2) {
            mutate2(rw);
            a.ok(await check(rw, 2), `${name} rw phase2 data`);
        }
        if (typeof rw.compact === "function") await rw.compact();
        await rw.persist({ full: false });
        await rw.persist({ full: true });
        a.eq(await rw.verify(), true, `${name} rw verify after phase2`);
        rw.close();

        // 4. Read-only reopen -> verify -> reject persist/compact -> close
        const ro = Cls.open({ path: dir, readOnly: true, preload: true });
        a.eq(ro[statsFn]().readOnly, true, `${name} ro readOnly=true`);
        a.ok(await check(ro, mutate2 ? 2 : 1), `${name} ro phase2 data`);
        a.eq(await ro.verify(), true, `${name} ro verify`);
        if (typeof ro.compact === "function")
            await a.rejects(ro.compact(), undefined, `${name} ro compact rejects`);
        await a.rejects(ro.persist(), undefined, `${name} ro persist rejects`);
        ro.close();

        // 5. A/B superblock stale-slot recovery + both-slot corruption fail-closed
        const abClone = cloneStoreDir(dir, mkDir(`ab_${name}`));
        const slots = readMetaABSlots(abClone);
        if (slots.gen0 > 0n && slots.gen1 > 0n) {
            corruptMetaSlot(abClone, slots.staleSlot);
            const rec = Cls.open({ path: abClone, readOnly: true });
            a.eq(await rec.verify(), true, `${name} stale-slot A/B recovery ok`);
            rec.close();
            corruptMetaSlot(abClone, slots.activeSlot);
        } else {
            corruptBothMetaSlots(abClone);
        }
        a.throws(() => Cls.open({ path: abClone, readOnly: true }), undefined,
            `${name} both A/B superblocks corrupted fails closed`);

        // 6. 1-byte slab corruption fail-closed (when a slab file exists)
        const slabClone = cloneStoreDir(dir, mkDir(`slab_${name}`));
        const badSlab = corruptFirstSlab(slabClone);
        if (badSlab) {
            a.throws(() => Cls.open({ path: slabClone, readOnly: true }), undefined,
                `${name} 1-byte slab corruption fails closed (${badSlab})`);
        }
    }
});

t.test("cross-kind .open() rejection across standalone engine families", async (a) => {
    const sampleClasses = [
        ["BTree", () => ({})],
        ["BitSet", () => ({ size: 128 })],
        ["LRU", () => ({ capacity: 16 })],
        ["Graph", () => ({})],
        ["OrderedMap", () => ({})],
        ["RBTree", () => ({ keys: "string" })],
        ["WBTree", () => ({ keys: "number" })],
        ["SkipList", () => ({ keys: "string" })],
        ["Trie", () => ({})],
        ["TDigest", () => ({ compression: 50 })],
        ["IntervalTree", () => ({})],
        ["RStarTree", () => ({ dims: 2 })],
        ["RoaringBitmap", () => ({})],
        ["Heap", () => ({})],
        ["Deque", () => ({})],
        ["RingBuffer", () => ({ capacity: 8 })],
        ["List", () => ({})],
        ["TopK", () => ({ k: 4 })],
        ["BloomFilter", () => ({ bits: 1024 })],
        ["Fenwick", () => ({ size: 8 })],
        ["SyntaxTree", () => ({
            columns: { parent: new Uint32Array([0xffffffff]), kind: new Uint16Array([0]) },
            kinds: ["Root"],
        })],
    ];
    const dirs = [];
    for (const [name, opts] of sampleClasses) {
        const d = mkDir(`xkind_${name}`);
        const inst = new M[name]({ ...opts(), path: d });
        await inst.persist();
        inst.close();
        dirs.push([name, d]);
    }
    for (let i = 0; i < dirs.length; i++) {
        const [owner, dir] = dirs[i];
        // Open with 3 different wrong classes (shifted across engines)
        for (const delta of [1, 5, 11]) {
            const [wrongName] = dirs[(i + delta) % dirs.length];
            a.throws(() => M[wrongName].open({ path: dir, readOnly: true }), undefined,
                `${wrongName}.open must reject ${owner} directory`);
        }
    }
});

t.test("non-tmpfs workspace filesystem fallocate + 64 MiB sparse demand-paging path", async (a) => {
    // Exercises real block/overlayfs fallocate(fd, 0, ...) outside /tmp tmpfs on Linux
    F.makeDir(workFsDir, { recursive: true });
    const d1 = workFsDir.join("bpt_64m");
    const bt = new M.BTree({ path: d1, partitionSize: M.MAX_PARTITION_SIZE, metaPartitionSize: 65536 });
    for (let i = 0; i < 64; i++) bt.set(i, `val_${i}`);
    await bt.persist({ full: true });
    a.eq(await bt.verify(), true, "real-fs 64MiB BTree verify");
    a.ok(bt.mmapStats().residentBytes < 8 * 1024 * 1024, "real-fs 64MiB BTree sparse residentBytes < 8 MiB");
    bt.close();

    const ro = M.BTree.open({ path: d1, readOnly: true });
    a.eq(ro.size, 64, "real-fs reopened BTree size");
    a.eq(ro.get(42), "val_42", "real-fs reopened BTree value");
    a.eq(await ro.verify(), true, "real-fs reopened BTree verify");
    ro.close();

    const d2 = workFsDir.join("bs_compact");
    const bs = new M.BitSet({ path: d2, partitionSize: 65536 });
    const bpp = 65536 * 8;
    for (let blk = 0; blk < 8; blk++) bs.set(blk * bpp + 13);
    for (let blk = 1; blk < 7; blk++) bs.clear(blk * bpp + 13);
    await bs.compact();
    await bs.persist({ full: true });
    a.eq(await bs.verify(), true, "real-fs BitSet compact + persist verify");
    bs.close();
});

await t.run();
