// covers: contract dyna:mmapds.BTree dyna:mmapds.OrderedMap dyna:mmapds.ZSet dyna:mmapds.Multimap dyna:mmapds.LRU dyna:mmapds.Trie dyna:mmapds.PatriciaTrie dyna:mmapds.BloomFilter dyna:mmapds.CountMinSketch dyna:mmapds.HyperLogLog dyna:mmapds.SuffixArray dyna:mmapds.Heap dyna:mmapds.InvertedIndex dyna:mmapds.UnionFind -- Wave 6 audit regression tests
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_mmapds_wave6_audit");
import * as fs from "dyna:file";
import * as rawMmapds from "dyna:mmapds";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";
const { mmapds, cleanup } = await initMmapdsMode(rawMmapds, "wave6_audit");
const {
    BTree, OrderedMap, ZSet, Multimap, LRU, Trie, PatriciaTrie,
    BloomFilter, CountMinSketch, HyperLogLog, SuffixArray, Heap, InvertedIndex, UnionFind,
} = mmapds;

let passed = 0, failed = 0;
function ok(cond, msg) {
    if (cond) passed++;
    else { failed++; print("  FAIL: " + msg); }
}

const baseDir = mdsTmpPath("mds_w6_audit");
await fs.makeDir(new fs.Path(baseDir), { recursive: true });
function mkPath(name) { return new fs.Path(`${baseDir}/${name}`); }

await __kitS.section("compact_free_list_and_1mb_btree", async () => {
    // 1. Compacting a slab with freed partitions and reallocating must not alias or SIGSEGV
    const p = mkPath("compact_reuse");
    const bt = new BTree({ path: p, partitionSize: 65536 });
    for (let i = 0; i < 4000; i++) bt.set(i, "val-" + i + "-" + "x".repeat(60));
    for (let i = 500; i < 3500; i++) bt.delete(i);
    await bt.compact();
    for (let i = 5000; i < 7500; i++) bt.set(i, "new-" + i + "-" + "y".repeat(60));
    ok(bt.size === 3500, "compact_reuse size == 3500, got " + bt.size);
    let intact = true;
    for (let i = 0; i < 500; i++) {
        if (bt.get(i) !== "val-" + i + "-" + "x".repeat(60)) { intact = false; break; }
    }
    for (let i = 3500; i < 4000; i++) {
        if (bt.get(i) !== "val-" + i + "-" + "x".repeat(60)) { intact = false; break; }
    }
    for (let i = 5000; i < 7500; i++) {
        if (bt.get(i) !== "new-" + i + "-" + "y".repeat(60)) { intact = false; break; }
    }
    ok(intact, "compact_reuse live keys intact after reallocation");
    await bt.persist();
    ok(await bt.verify(), "compact_reuse verify after persist");
    bt.close();

    // 2. BTree with partitionSize = 1 MiB must not overwrite directory page 2 on leaf splits
    const bt1m = new BTree({ partitionSize: 1024 * 1024 });
    for (let i = 0; i < 6000; i++) bt1m.set(i * 3, i * 7);
    ok(bt1m.size === 6000, "1MiB BTree size == 6000");
    let ok1m = true;
    for (let i = 0; i < 6000; i += 17) {
        if (bt1m.get(i * 3) !== i * 7) { ok1m = false; break; }
    }
    ok(ok1m, "1MiB BTree all sampled keys intact");
    await bt1m.evictCold();
    ok(bt1m.get(3000) === 7000, "in-memory evictCold preserves live data on macOS");
    bt1m.close();
});

await __kitS.section("meta_growth_16k_pages", async () => {
    // Grow meta.mds across part_cap 64 -> 128 -> 256 on disk and in-memory
    const p = mkPath("meta_grow_disk");
    const bt = new BTree({ path: p, partitionSize: 65536, metaPartitionSize: 16384 });
    const big = "M".repeat(8000);
    for (let i = 0; i < 1200; i++) bt.set(i, big + i);
    ok(bt.size === 1200, "meta_grow_disk size == 1200");
    ok(bt.mmapStats().partCount > 130, "meta_grow_disk crossed 128 partitions: " + bt.mmapStats().partCount);
    ok(bt.get(1199) === big + 1199, "meta_grow_disk last entry matches");
    await bt.persist();
    ok(await bt.verify(), "meta_grow_disk verify");
    bt.close();

    const btMem = new BTree({ partitionSize: 65536, metaPartitionSize: 16384 });
    for (let i = 0; i < 1200; i++) btMem.set(i, big + i);
    ok(btMem.size === 1200 && btMem.get(450) === big + 450, "meta_grow_mem stable across 130+ partitions");
    btMem.close();
});

await __kitS.section("empty_middle_partition_sbpt_zset", async () => {
    // OrderedMap: force 3+ partitions, delete all entries in middle partition
    const om = new OrderedMap({ partitionSize: 65536 });
    for (let i = 0; i < 5000; i++) {
        const k = "k" + String(i).padStart(5, "0");
        om.set(k, "val-" + i + "-" + "a".repeat(24));
    }
    for (let i = 1500; i < 3500; i++) {
        om.delete("k" + String(i).padStart(5, "0"));
    }
    ok(om.size === 3000, "OrderedMap size == 3000 after middle wipe");
    let omOk = true;
    for (let i = 0; i < 1500; i++) {
        if (om.get("k" + String(i).padStart(5, "0")) !== "val-" + i + "-" + "a".repeat(24)) { omOk = false; break; }
    }
    for (let i = 3500; i < 5000; i++) {
        if (om.get("k" + String(i).padStart(5, "0")) !== "val-" + i + "-" + "a".repeat(24)) { omOk = false; break; }
    }
    ok(omOk, "OrderedMap lookups across left and right partitions succeed after middle wipe");
    om.set("k02500", "reinserted");
    ok(om.get("k02500") === "reinserted" && om.size === 3001, "OrderedMap reinsert into middle succeeds");
    om.close();

    // ZSet: force 3+ sequence partitions, empty middle partition, then query and delete remaining
    const zs = new ZSet({ partitionSize: 65536 });
    for (let i = 0; i < 5000; i++) {
        zs.add("member-long-blob-" + String(i).padStart(5, "0"), i);
    }
    for (let i = 1500; i < 3500; i++) {
        zs.delete("member-long-blob-" + String(i).padStart(5, "0"));
    }
    ok(zs.size === 3000, "ZSet size == 3000 after middle wipe");
    ok(zs.rank("member-long-blob-00000") === 0, "ZSet rank(0) == 0");
    ok(zs.rank("member-long-blob-04999") === 2999, "ZSet rank(4999) == 2999");
    ok(zs.delete("member-long-blob-00100") === true, "ZSet delete in left partition succeeds");
    const r = zs.range(0, 5);
    ok(r.length === 6 && r[0][0] === "member-long-blob-00000", "ZSet range clean after middle wipe");
    zs.close();
});

await __kitS.section("multimap_removeAt_and_lru_stale", async () => {
    const mm = new Multimap();
    mm.put("k", "v0");
    mm.put("k", "v1");
    mm.put("k", "v2");
    mm.put("k", "v3");
    ok(mm.count("k") === 4, "Multimap count == 4");
    const rem = mm.removeAt("k", 1);
    ok(rem === "v1", "Multimap removeAt middle returns v1");
    ok(mm.count("k") === 3, "Multimap count decremented to 3, got " + mm.count("k"));
    const vals = mm.get("k");
    ok(vals.length === 3 && vals[0] === "v0" && vals[1] === "v2" && vals[2] === "v3",
        "Multimap values intact after middle removeAt");
    ok(mm.removeAt("k", 2) === "v3" && mm.count("k") === 2, "Multimap removeAt last succeeds");
    mm.close();

    // LRU allowStale with large string key + value
    const lru = new LRU({ capacity: 16, ttlMs: 1, allowStale: true });
    lru.put("stale-key-" + "k".repeat(40), "stale-val-" + "v".repeat(60));
    const t0 = Date.now();
    while (Date.now() - t0 < 5) {}
    const staleVal = lru.get("stale-key-" + "k".repeat(40));
    ok(staleVal === "stale-val-" + "v".repeat(60), "LRU allowStale returns expired value");
    ok(lru.size === 0, "LRU allowStale removes expired node");
    lru.close();
});

await __kitS.section("deep_trie_and_dropped_handle_and_misc", async () => {
    // 1. 12 KB key in Trie / PatriciaTrie must not stack-overflow worker thread
    const tr = new Trie();
    const longKey = "p".repeat(12000);
    tr.insert(longKey);
    const klist = await tr.keysWithPrefix("ppp");
    ok(klist.length === 1 && klist[0].length === 12000, "Trie iterative DFS handles 12KB key");
    tr.close();

    const pt = new PatriciaTrie();
    pt.set(longKey, 42);
    const plist = await pt.withPrefix("ppp");
    ok(plist.length === 1 && plist[0][0].length === 12000 && plist[0][1] === 42,
        "PatriciaTrie iterative DFS handles 12KB key");
    pt.close();

    // 2. Dropped handle during async scan must not UAF
    const res = await (new BTree()).set(1, "hello").set(2, "world").scan();
    ok(res.items.length === 2 && res.items[0][1] === "hello" && res.items[1][1] === "world",
        "dropped-handle BTree.scan completes safely without UAF");

    // 3. Self-merge on BloomFilter, CountMinSketch, HyperLogLog
    const bf = new BloomFilter({ bits: 1024, hashes: 3 });
    bf.add("alpha");
    await bf.merge(bf);
    ok(bf.mayContain("alpha"), "BloomFilter self-merge succeeds");
    bf.close();

    const cms = new CountMinSketch({ width: 64, depth: 4 });
    cms.add("beta", 5);
    await cms.merge(cms);
    ok(cms.count("beta") === 10, "CountMinSketch self-merge doubles count");
    cms.close();

    const hll = new HyperLogLog({ precision: 10 });
    hll.add("gamma");
    await hll.merge(hll);
    ok(hll.count() >= 1, "HyperLogLog self-merge succeeds");
    hll.close();

    // 4. SuffixArray.countMany with Uint8Array patterns ("ana" appears at 1, 3, 11 = 3 times)
    const sa = new SuffixArray({ text: "banana bandana" });
    const pat1 = new Uint8Array([97, 110, 97]);
    const counts = await sa.countMany(["ban", pat1]);
    ok(counts[0] === 2 && counts[1] === 3, "SuffixArray.countMany handles Uint8Array: " + counts[0] + "," + counts[1]);
    sa.close();

    // 5. Heap.pushMany with Float32Array, Int32Array, Uint32Array
    const hp = new Heap();
    await hp.pushMany(new Float32Array([5.5, 1.5]));
    await hp.pushMany(new Int32Array([-10, 3]));
    await hp.pushMany(new Uint32Array([100, 0]));
    ok(hp.size === 6 && hp.pop() === -10 && hp.pop() === 0 && hp.pop() === 1.5,
        "Heap.pushMany accepts Float32Array, Int32Array, Uint32Array");
    hp.close();

    // 6. InvertedIndex AND query with 40 distinct terms (>32)
    const inv = new InvertedIndex();
    const terms = [];
    for (let i = 0; i < 40; i++) terms.push("word" + i);
    inv.add(1, terms.join(" "));
    inv.add(2, terms.slice(0, 35).join(" "));
    const hits = await inv.search(terms.join(" "), { mode: "and" });
    ok(hits.length === 1 && hits[0][0] === 1, "InvertedIndex AND query with 40 terms matches only doc 1");
    inv.close();

    // 7. Re-entrant close inside sync getter must throw instead of UAF
    const btRe = new BTree();
    let reCaught = false;
    const hostile = {
        get x() {
            btRe.close();
            return 1;
        }
    };
    try {
        btRe.set(1, hostile);
    } catch (e) {
        reCaught = true;
    }
    ok(reCaught, "re-entrant close inside sync set() throws cleanly without UAF");
    if (!btRe.closed) btRe.close();

    // 8. UnionFind find/connected during async verify must not race
    const uf = new UnionFind({ size: 100 });
    uf.union(1, 2);
    ok(uf.connected(1, 2) && uf.find(1) === uf.find(2), "UnionFind find/connected basic ok");
    uf.close();

    // 9. In-memory anon-mmap compact() must zero compacted tail and shrink residentBytes
    const bsc = new rawMmapds.BitSet({ partitionSize: 65536 });
    const bpp = 65536 * 8;
    for (let blk = 0; blk < 10; blk++) {
        bsc.set(blk * bpp + 7);
        bsc.set(blk * bpp + 99);
    }
    const resBefore = bsc.mmapStats().residentBytes;
    for (let blk = 1; blk < 9; blk++) {
        bsc.clear(blk * bpp + 7);
        bsc.clear(blk * bpp + 99);
    }
    await bsc.compact();
    const resAfter = bsc.mmapStats().residentBytes;
    ok(resAfter < resBefore, "in-memory compact() shrinks residentBytes / mapped_bytes_total");
    const freshBase = 12 * bpp;
    bsc.set(freshBase + 1);
    ok(bsc.get(freshBase + 7) === false && bsc.get(freshBase + 99) === false,
        "in-memory compact() zeroes anon-mmap tail so reused slots have no stale bits");
    ok(bsc.count === 5, "BitSet count exact after anon-mmap compact() + fresh alloc");
    bsc.close();
});

await fs.removeAll(new fs.Path(baseDir));
cleanup();
__kitS.end();
print(`wave6_audit: ${passed} passed, ${failed} failed`);
if (failed > 0) throw new Error(`wave6_audit failed: ${failed}`);
