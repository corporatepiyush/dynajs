import {
    MIN_PARTITION_SIZE, MAX_PARTITION_SIZE, DEFAULT_PARTITION_SIZE,
    MIN_META_PARTITION_SIZE, MAX_META_PARTITION_SIZE, DEFAULT_META_PARTITION_SIZE, SLAB_SIZE,
    BTree, BloomFilter, CountMinSketch, HyperLogLog, CuckooFilter,
    BitSet, Fenwick, SegTree, UnionFind,
    CSRGraph, KDTree, BKDTree, SuffixArray, RStarTree, RangeSet, TDigest,
    RoaringBitmap, Interner, Trie, PatriciaTrie, XArray, InvertedIndex, Graph,
    LRU, Multiset, Multimap, BiMap, Table, ConsistentHash, TopK,
    Deque, RingBuffer, List, Heap, MinMaxHeap, IndexedHeap,
    SortedSet, SortedMap, RBTree, WBTree, SkipList, OrderedMap, RangeMap, IntervalTree, ZSet,
    SyntaxTree,
} from "dyna:mmapds";
import { Path } from "dyna:file";

const _c: number = MIN_PARTITION_SIZE + MAX_PARTITION_SIZE + DEFAULT_PARTITION_SIZE
    + MIN_META_PARTITION_SIZE + MAX_META_PARTITION_SIZE + DEFAULT_META_PARTITION_SIZE + SLAB_SIZE;
const p = new Path("/tmp/test_mds_types");

async function _typeCheck(): Promise<void> {
    const bt = new BTree<string>({ path: p, partitionSize: 65536, metaPartitionSize: 16384, maxResidentBytes: 1024 * 1024, preload: false });
    bt.set(1, "a");
    const _v: string | undefined = bt.get(1);
    const _pg = await bt.scan(0, 10, { limit: 5 });
    await bt.persist({ full: true });
    const _ok: boolean = await bt.verify();
    bt.close();

    const bf = new BloomFilter({ bits: 1000, hashes: 7, seed: 42n });
    await bf.addMany(["a", "b"]);
    bf.close();

    const cms = new CountMinSketch({ width: 64, depth: 4 });
    cms.add("x", 2);
    cms.close();

    const hll = new HyperLogLog({ precision: 12 });
    hll.add("x");
    hll.close();

    const cf = new CuckooFilter({ capacity: 100 });
    cf.add("x");
    cf.close();

    const bs = new BitSet();
    bs.set(10);
    bs.close();

    const fw = new Fenwick({ size: 100 });
    fw.update(1, 5.5);
    fw.close();

    const st = new SegTree({ size: 100 });
    st.update(1, 5.5);
    st.close();

    const uf = new UnionFind({ size: 100 });
    uf.union(0, 1);
    uf.close();

    const csr = new CSRGraph({ nodes: 3, edges: [[0, 1, 1.0]] });
    await csr.bfs(0);
    csr.close();

    const kd = new KDTree({ points: [[0, 0], [1, 1]] });
    await kd.knn([0, 0], 1);
    kd.close();

    const bkd = new BKDTree({ values: [1, 2, 3] });
    await bkd.range(1, 2);
    bkd.close();

    const sa = new SuffixArray({ text: "banana" });
    sa.count("ana");
    sa.close();

    const rs = new RStarTree({ dims: 2 });
    rs.insert([0, 0], [1, 1], 1);
    rs.close();

    const rset = new RangeSet();
    rset.add(0, 10);
    rset.close();

    const td = new TDigest({ compression: 100 });
    td.add(1.0);
    td.close();

    const rb = new RoaringBitmap();
    rb.add(42);
    rb.close();

    const intern = new Interner();
    intern.intern("hello");
    intern.close();

    const tr = new Trie();
    tr.insert("abc");
    tr.close();

    const pt = new PatriciaTrie<number>();
    pt.set("a", 1);
    pt.close();

    const xa = new XArray<string>();
    xa.set(1n, "x");
    xa.close();

    const inv = new InvertedIndex();
    inv.add(1, "hello world");
    inv.close();

    const g = new Graph({ directed: true, weighted: true });
    g.addNode();
    g.close();

    const lru = new LRU<number>({ capacity: 16 });
    lru.put("a", 1);
    lru.close();

    const ms = new Multiset();
    ms.add("a", 2);
    ms.close();

    const mm = new Multimap<number>();
    mm.put("a", 1);
    mm.close();

    const bm = new BiMap();
    bm.set("a", "b");
    bm.close();

    const tbl = new Table<number>();
    tbl.put("r", "c", 1);
    tbl.close();

    const ch = new ConsistentHash({ replicas: 32 });
    const _j: number = ConsistentHash.jump("k", 8);
    ch.addNode("n1");
    ch.close();

    const tk = new TopK({ k: 8 });
    tk.add("a");
    tk.close();

    const dq = new Deque<number>();
    dq.pushBack(1);
    dq.close();

    const rng = new RingBuffer<number>({ capacity: 4 });
    rng.push(1);
    rng.close();

    const ls = new List<number>();
    ls.pushBack(1);
    ls.close();

    const hp = new Heap<number>();
    hp.push(1);
    hp.close();

    const mmh = new MinMaxHeap<string>();
    mmh.push(1, "a");
    mmh.close();

    const ixh = new IndexedHeap();
    ixh.push(1, 2.0);
    ixh.close();

    const ss = new SortedSet();
    ss.add(1);
    ss.close();

    const sm = new SortedMap<string>();
    sm.set(1, "a");
    sm.close();

    const rbt = new RBTree<string, number>({ keys: "string" });
    rbt.set("a", 1);
    rbt.close();

    const wbt = new WBTree<number, string>();
    wbt.set(1, "a");
    wbt.close();

    const sl = new SkipList<number, string>();
    sl.set(1, "a");
    sl.close();

    const om = new OrderedMap<number>();
    om.set("a", 1);
    om.close();

    const rmap = new RangeMap<string>();
    rmap.put(0, 10, "a");
    rmap.close();

    const ivt = new IntervalTree<string>();
    ivt.insert(0, 10, "a");
    await ivt.overlapping(5, 6);
    ivt.close();

    const zs = new ZSet();
    zs.add("a", 1.5);
    zs.close();

    const ast = new SyntaxTree({
        columns: {
            parent: new Uint32Array([0xFFFFFFFF]),
            kind: new Uint16Array([0]),
        },
        kinds: ["Root"],
    });
    const _stFound: Uint32Array = await ast.findInSubtree(0, { kind: "Root" });
    const _stJoin: Uint32Array = await ast.subtreesJoin("Root", "Root", { directOnly: true });
    const _stEq: boolean = await ast.equals(ast);
    const _stCp: SyntaxTree = await ast.clone({ partitionSize: 65536, metaPartitionSize: 16384 });
    await ast.evictCold();
    await ast.persist({ full: false });
    await ast.compact();
    const _stRo: SyntaxTree = SyntaxTree.open({ path: p, readOnly: true });
    // @ts-expect-error readOnly is only valid on .open(), not constructors
    const _badCtor = new BTree({ path: p, readOnly: true });
    void _badCtor;
    _stRo.close();
    _stCp.close();
    ast.close();

    void _c;
    void _v;
    void _pg;
    void _ok;
    void _j;
    void _stFound;
    void _stJoin;
    void _stEq;
}

void _typeCheck;
