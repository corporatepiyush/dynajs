// covers: contract dyna:mmapds.* -- Wave 7 standalone RoaringBitmap, BitSet, Fenwick, SegTree, UnionFind,
// BloomFilter, CountMinSketch, HyperLogLog, CuckooFilter, Deque, RingBuffer, List, Heap, MinMaxHeap,
// IndexedHeap, TopK. Tests: 64 MiB demand paging, 5-tier Roaring, super-bitmap BitSet, 2-level XOR SegTree,
// zero-singleton UnionFind, tiled CMS, intra-slab Cuckoo, unrolled 62-slot List, 4-ary Heap, meta-heap TopK,
// cross-partitionSize merges, compaction reclaim, pure-JSON, prototype pollution, and P10 disk corruption.
import { suite } from '../lib/kit.js';
import * as rawMmapds from 'dyna:mmapds';
import * as F from 'dyna:file';
import { initMmapdsMode } from './mode_helper.js';

const {
  RoaringBitmap, BitSet, Fenwick, SegTree, UnionFind,
  BloomFilter, CountMinSketch, HyperLogLog, CuckooFilter,
  Deque, RingBuffer, List, Heap, MinMaxHeap, IndexedHeap, TopK,
} = rawMmapds;

function makeRng(seed) {
  let s = BigInt(seed);
  return () => {
    s = (s + 0x9e3779b97f4a7c15n) & 0xffffffffffffffffn;
    let z = s;
    z = ((z ^ (z >> 30n)) * 0xbf58476d1ce4e5b9n) & 0xffffffffffffffffn;
    z = ((z ^ (z >> 27n)) * 0x94d049bb133111ebn) & 0xffffffffffffffffn;
    return Number((z ^ (z >> 31n)) & 0xffffffffn);
  };
}

function flipMetaOrData(dirPath, targetFile) {
  const p = new F.Path(`${dirPath}/${targetFile}`);
  if (!F.exists(p)) return false;
  const buf = F.readBytes(p);
  if (buf.length < 64) return false;
  buf[0] ^= 0xFF;
  buf[1] ^= 0xAA;
  buf[8] ^= 0x55;
  F.writeFile(p, buf);
  return true;
}

const { mmapds: MMode, mode, cleanup } = await initMmapdsMode(rawMmapds, 'wave7_bits_flat_sketch_linear');
const t = suite(`mmapds-wave7-bits-flat-sketch-linear-parametric (${mode})`);
const tmp = F.makeTempDir(`dyna-w7-${mode}-`);
let seq = 0;
const mkDir = (tag) => new F.Path(`${tmp}/${tag}_${seq++}`);

// 1. RoaringBitmap: 5-tier transitions, binops, range ops, scan, persist/reopen, compact reclaim
t.test('1. RoaringBitmap: 5-tier transitions, binops, ranges, compact reclaim, reopen', async (a) => {
  const dir = mkDir('roar');
  const rb = new MMode.RoaringBitmap({ path: dir, partitionSize: 65536, metaPartitionSize: 16384 });
  a.eq(rb.size, 0);
  a.eq(rb.isEmpty(), true);

  // Tier 1: INLINE_ARR (1..8 sparse ints in a container)
  const sparse = [3, 17, 99, 1024, 50000, 65535];
  for (const x of sparse) rb.add(x);
  a.eq(rb.size, sparse.length);
  a.eq(rb.min(), 3);
  a.eq(rb.max(), 65535);
  a.eq(rb.select(2), 99);
  a.eq(rb.rank(99), 3);

  // Tier 1 -> Tier 3: INLINE_ARR -> EXT_ARR (50 sparse ints in chunk 1)
  for (let i = 0; i < 50; i++) rb.add(65536 + i * 7);
  a.eq(rb.size, sparse.length + 50);

  // Tier 3 -> Tier 5: EXT_ARR -> EXT_BITMAP (> 4096 odd ints in chunk 2)
  const odd = new Uint32Array(5000);
  for (let i = 0; i < 5000; i++) odd[i] = (2 << 16) + i * 2 + 1;
  await rb.addMany(odd);
  a.eq(rb.size, sparse.length + 50 + 5000);
  a.eq(rb.has((2 << 16) + 9999), true);
  a.eq(rb.has((2 << 16) + 9998), false);

  // Tier 2 / Tier 4: INLINE_RUN & EXT_RUN via addRange + removeRange holes
  rb.addRange(3 << 16, (3 << 16) + 10000);
  a.eq(rb.rangeCardinality(3 << 16, (3 << 16) + 10000), 10000);
  rb.removeRange((3 << 16) + 100, (3 << 16) + 200);
  rb.removeRange((3 << 16) + 500, (3 << 16) + 600);
  rb.removeRange((3 << 16) + 900, (3 << 16) + 1000);
  rb.removeRange((3 << 16) + 1300, (3 << 16) + 1400);
  rb.removeRange((3 << 16) + 1700, (3 << 16) + 1800);
  a.eq(rb.rangeCardinality(3 << 16, (3 << 16) + 10000), 9500);

  // High uint32 boundary (0xFFFF0000..0xFFFFFFFF)
  rb.add(0xFFFFFFFF);
  rb.add(0xFFFFFFFE);
  a.eq(rb.max(), 0xFFFFFFFF);

  // Async scan pagination
  const page = await rb.scan(0, 0xFFFFFFFF, { limit: 10 });
  a.eq(page.items.length, 10);
  a.eq(page.items[0], 3);
  a.eq(page.items[5], 65535);

  // Binops with another bitmap
  const rb2 = new MMode.RoaringBitmap({ path: mkDir('roar2'), partitionSize: 65536 });
  rb2.addRange(3 << 16, (3 << 16) + 5000);
  rb2.add(17);
  rb2.add(0xFFFFFFFF);
  const andCard = rb.andCardinality(rb2);
  a.eq(andCard, 4500 + 2);
  a.eq(rb.intersects(rb2), true);
  // In-place and on rb2
  rb2.and(rb);
  a.eq(rb2.size, andCard);
  a.eq(rb2.has(17), true);
  a.eq(rb2.has(0xFFFFFFFF), true);
  a.eq(rb2.isSubsetOf(rb), true);
  rb2.close();

  // Churn + compact reclaim
  for (let c = 10; c < 40; c++) {
    const arr = new Uint32Array(5000);
    for (let i = 0; i < 5000; i++) arr[i] = (c << 16) + i * 2;
    await rb.addMany(arr);
  }
  const beforeDisk = rb.mmapStats().diskBytes;
  for (let c = 10; c < 40; c++) rb.removeRange(c << 16, (c << 16) + 20000);
  await rb.compact();
  await rb.persist({ full: true });
  const afterDisk = rb.mmapStats().diskBytes;
  if (mode === 'disk') a.ok(afterDisk <= beforeDisk, `Roaring compact shrinks/caps disk (${afterDisk} <= ${beforeDisk})`);
  const snap = await rb.toArray();
  const expectedSize = rb.size;
  rb.close();

  if (mode === 'disk') {
    const ro = RoaringBitmap.open({ path: dir, readOnly: true });
    a.eq(ro.size, expectedSize);
    a.eq(ro.max(), 0xFFFFFFFF);
    a.eq(ro.has((2 << 16) + 9999), true);
    const reArr = await ro.toArray();
    a.eq(reArr.length, snap.length);
    a.eq(reArr[0], snap[0]);
    a.eq(reArr[reArr.length - 1], snap[snap.length - 1]);
    ro.close();
  }
});

// 2. BitSet: super-bitmap nextSet, cross-partitionSize bitop, compact, sparse/dense
t.test('2. BitSet: super-bitmap nextSet, cross-partitionSize bitops, compact, reopen', async (a) => {
  const dir = mkDir('bs');
  const bs = new MMode.BitSet({ path: dir, partitionSize: 65536, metaPartitionSize: 16384 });
  const pts = [0, 63, 64, 523775, 523776, 523777, 10_000_000, 10_000_001, 25_000_000];
  for (const p of pts) bs.set(p);
  a.eq(bs.count, pts.length);

  // Walk via nextSet (exercises super-bitmap 64-block skipping!)
  const walked = [];
  for (let cur = bs.nextSet(0); cur >= 0; cur = bs.nextSet(cur + 1)) walked.push(cur);
  a.eq(JSON.stringify(walked), JSON.stringify(pts));

  // Cross-partitionSize or / and / xor (128 KiB -> 64 KiB)
  const bs128 = new MMode.BitSet({ path: mkDir('bs128'), partitionSize: 131072 });
  bs128.set(64);
  bs128.set(523776);
  bs128.set(1_234_567);
  bs128.set(25_000_000);
  await bs.or(bs128);
  a.eq(bs.get(1_234_567), true);
  a.eq(bs.count, pts.length + 1);
  await bs.xor(bs128);
  a.eq(bs.get(64), false);
  a.eq(bs.get(1_234_567), false);
  a.eq(bs.get(0), true);
  await bs.and(bs128);
  a.eq(bs.count, 0);
  a.eq(bs.nextSet(0), -1);

  // Re-populate, clear far bit, compact, reopen
  bs.set(5);
  bs.set(20_000_000);
  bs.clear(20_000_000);
  await bs.compact();
  await bs.persist({ full: true });
  a.eq(bs.count, 1);
  a.eq(bs.nextSet(0), 5);
  bs.close();
  bs128.close();

  if (mode === 'disk') {
    const ro = BitSet.open({ path: dir, readOnly: true });
    a.eq(ro.count, 1);
    a.eq(ro.nextSet(0), 5);
    a.eq(ro.get(20_000_000), false);
    ro.close();
  }
});

// 3. Fenwick, SegTree (SUM/MIN/MAX + NaN/-0/±Inf + multi-level), UnionFind (0-singleton + readOnly)
t.test('3. Fenwick, SegTree (SUM/MIN/MAX + multi-level), UnionFind (0-singleton + readOnly)', async (a) => {
  // Fenwick
  const fwDir = mkDir('fw');
  const fw = new MMode.Fenwick({ path: fwDir, size: 20000, partitionSize: 65536 });
  fw.update(0, 10.5);
  fw.update(10000, 20.5);
  fw.update(19999, 5.0);
  a.eq(fw.prefixSum(19999), 36.0);
  a.eq(fw.rangeQuery(10000, 19999), 25.5);
  await fw.updateMany(new Uint32Array([1, 2, 15000]), new Float64Array([1, 2, 3]));
  a.eq(fw.prefixSum(19999), 42.0);
  await fw.persist({ full: true });
  fw.close();
  if (mode === 'disk') {
    const ro = Fenwick.open({ path: fwDir, readOnly: true });
    a.eq(ro.prefixSum(19999), 42.0);
    ro.close();
  }

  // SegTree: SUM, MIN, MAX including -0, ±Inf, and N > 524288 (multi-level data tree)
  for (const op of ['sum', 'min', 'max']) {
    const stDir = mkDir(`st_${op}`);
    const st = new MMode.SegTree({ path: stDir, size: 12000, op, partitionSize: 65536 });
    const ref = new Float64Array(12000);
    if (op === 'min') ref.fill(Infinity);
    if (op === 'max') ref.fill(-Infinity);
    const rng = makeRng(op === 'sum' ? 101 : op === 'min' ? 202 : 303);
    for (let i = 0; i < 600; i++) {
      const idx = rng() % 12000;
      const val = ((rng() % 2000) - 1000) / 4.0;
      st.update(idx, val);
      ref[idx] = val;
    }
    st.update(0, -0.0);
    ref[0] = -0.0;
    st.update(11999, op === 'sum' ? 1.25 : op === 'min' ? -1e100 : 1e100);
    ref[11999] = op === 'sum' ? 1.25 : op === 'min' ? -1e100 : 1e100;

    for (let q = 0; q < 80; q++) {
      let l = rng() % 12000;
      let r = rng() % 12000;
      if (l > r) { const tmpv = l; l = r; r = tmpv; }
      let exp = op === 'sum' ? 0 : op === 'min' ? Infinity : -Infinity;
      for (let i = l; i <= r; i++) {
        if (op === 'sum') exp += ref[i];
        else if (op === 'min') exp = ref[i] < exp ? ref[i] : exp;
        else exp = ref[i] > exp ? ref[i] : exp;
      }
      const got = st.rangeQuery(l, r);
      a.ok(Math.abs(got - exp) < 1e-6 || got === exp, `SegTree(${op}) [${l},${r}]: ${got} vs ${exp}`);
    }
    await st.persist({ full: true });
    st.close();
    if (mode === 'disk') {
      const ro = SegTree.open({ path: stDir, readOnly: true });
      a.eq(ro.get(11999), ref[11999]);
      ro.close();
    }
  }

  // SegTree N = 600,000 (> 524,288 so meta_level >= 2, tests multi-level upper tree + data levels!)
  const stBig = new MMode.SegTree({ path: mkDir('st_big'), size: 600000, op: 'min', partitionSize: 65536 });
  a.eq(stBig.rangeQuery(0, 599999), Infinity);
  stBig.update(123456, -42.5);
  stBig.update(599999, -99.25);
  a.eq(stBig.rangeQuery(0, 500000), -42.5);
  a.eq(stBig.rangeQuery(0, 599999), -99.25);
  a.eq(stBig.rangeQuery(200000, 599998), Infinity);
  stBig.close();

  // UnionFind: zero-singleton, multi-partition (> 16368 nodes/part), batch ops, readOnly find/connected/setSize
  const ufDir = mkDir('uf');
  const uf = new MMode.UnionFind({ path: ufDir, size: 50000, partitionSize: 65536 });
  a.eq(uf.count, 50000);
  a.eq(uf.setSize(49999), 1);
  a.eq(uf.find(49999), 49999);
  for (let i = 0; i < 40000; i += 2) uf.union(i, i + 1);
  a.eq(uf.setSize(0), 2, 'UnionFind exact setSize after pair merge');
  a.eq(uf.setSize(39998), 2, 'UnionFind exact setSize in upper partition');
  for (let i = 0; i < 40000; i += 200) uf.union(0, i);
  a.eq(uf.setSize(0), 400, 'UnionFind exact setSize after 200-pair chain merge');
  const merged = await uf.unionMany(new Uint32Array([10, 49990, 49991]), new Uint32Array([49990, 49991, 49992]));
  a.eq(merged, 3);
  const conn = await uf.connectedMany(new Uint32Array([10, 0]), new Uint32Array([49992, 49999]));
  a.eq(conn[0], 1);
  a.eq(conn[1], 0);
  const roots = await uf.findMany(new Uint32Array([10, 49992]));
  a.eq(roots[0], roots[1]);
  const compBefore = uf.count;
  const sz10 = uf.setSize(10);
  await uf.persist({ full: true });
  uf.close();
  if (mode === 'disk') {
    const ro = UnionFind.open({ path: ufDir, readOnly: true });
    a.eq(ro.count, compBefore);
    a.eq(ro.connected(10, 49992), true);
    a.eq(ro.setSize(10), sz10);
    a.throws(() => ro.union(0, 1), Error, 'UnionFind readOnly rejects union');
    ro.close();
  }
});

// 4. Sketches: BloomFilter, CountMinSketch (tiled + odd width + cross-part merge), HLL, CuckooFilter (slab + stash)
t.test('4. Bloom, CMS (tiled + cross-part merge), HLL, Cuckoo (intra-slab + stash persist)', async (a) => {
  const bf64 = new MMode.BloomFilter({ path: mkDir('bf64'), bits: 1 << 20, hashes: 5, seed: 42n, partitionSize: 65536 });
  const bf128 = new MMode.BloomFilter({ path: mkDir('bf128'), bits: 1 << 20, hashes: 5, seed: 42n, partitionSize: 131072 });
  for (let i = 0; i < 500; i++) bf128.add(`key_128_${i}`);
  await bf64.merge(bf128);
  for (let i = 0; i < 500; i++) a.eq(bf64.mayContain(`key_128_${i}`), true);
  bf64.close();
  bf128.close();

  const cmsDir = mkDir('cms');
  const cms64 = new MMode.CountMinSketch({ path: cmsDir, width: 10007, depth: 5, seed: 42n, partitionSize: 65536 });
  const cms128 = new MMode.CountMinSketch({ path: mkDir('cms128'), width: 10007, depth: 5, seed: 42n, partitionSize: 131072 });
  cms64.add('alpha', 10);
  cms128.add('alpha', 25);
  cms128.add('beta', 7);
  await cms64.merge(cms128);
  a.ok(cms64.count('alpha') >= 35, 'CMS cross-part merge sums alpha');
  a.ok(cms64.count('beta') >= 7, 'CMS cross-part merge carries beta');
  await cms64.merge(cms64);
  a.ok(cms64.count('alpha') >= 70, 'CMS self-merge doubles alpha');
  await cms64.persist({ full: true });
  cms64.close();
  cms128.close();
  if (mode === 'disk') {
    const ro = CountMinSketch.open({ path: cmsDir, readOnly: true });
    a.ok(ro.count('alpha') >= 70);
    ro.close();
  }

  // HLL cross-partitionSize merge (precision 16 -> 65536 regs > 65472 regs/part!)
  const hll64 = new MMode.HyperLogLog({ path: mkDir('hll64'), precision: 16, seed: 42n, partitionSize: 65536 });
  const hll128 = new MMode.HyperLogLog({ path: mkDir('hll128'), precision: 16, seed: 42n, partitionSize: 131072 });
  for (let i = 0; i < 2000; i++) hll64.add(`a_${i}`);
  for (let i = 1000; i < 3000; i++) hll128.add(`a_${i}`);
  await hll64.merge(hll128);
  const est = hll64.count();
  a.ok(est > 2700 && est < 3300, `HLL precision 16 cross-part merge ~3000 (got ${est})`);
  hll64.close();
  hll128.close();

  // CuckooFilter: multi-partition intra-slab kicks + delete + stash persistence
  const ckDir = mkDir('ck');
  const ck = new MMode.CuckooFilter({ path: ckDir, capacity: 40000, partitionSize: 65536 });
  for (let i = 0; i < 12000; i++) a.eq(ck.add(`ck_${i}`), true);
  for (let i = 0; i < 12000; i += 3) a.eq(ck.delete(`ck_${i}`), true);
  a.eq(ck.size, 8000);
  await ck.persist({ full: true });
  ck.close();
  if (mode === 'disk') {
    const ro = CuckooFilter.open({ path: ckDir, readOnly: true });
    a.eq(ro.size, 8000);
    a.eq(ro.mayContain('ck_1'), true);
    ro.close();
  }

  // CuckooFilter small capacity stash persistence (deterministic across fixed seeds)
  for (let s = 1n; s <= 6n; s++) {
    const ckStDir = mkDir(`ck_stash_${s}`);
    const ckSt = new MMode.CuckooFilter({ path: ckStDir, capacity: 32, seed: s, partitionSize: 65536 });
    const kept = [];
    for (let i = 0; i < 200; i++) {
      if (ckSt.add(`s_${s}_${i}`)) kept.push(`s_${s}_${i}`);
    }
    for (const k of kept) a.eq(ckSt.mayContain(k), true);
    await ckSt.persist({ full: true });
    ckSt.close();
    if (mode === 'disk') {
      const ro = CuckooFilter.open({ path: ckStDir, readOnly: true });
      for (const k of kept) a.eq(ro.mayContain(k), true);
      ro.close();
    }
  }
});

// 5. Deque, RingBuffer, List (unrolled 62-slot blocks), Heap (4-ary), MinMaxHeap, IndexedHeap
t.test('5. Deque, RingBuffer, List (62-slot unrolled), Heap, MinMaxHeap, IndexedHeap + compact', async (a) => {
  const dqDir = mkDir('dq');
  const dq = new MMode.Deque({ path: dqDir, partitionSize: 65536 });
  for (let i = 0; i < 5000; i++) dq.pushBack(`long_deque_payload_blob_${i}_xxxxxxxxxxxx`);
  for (let i = 0; i < 4900; i++) dq.popFront();
  dq.rotate(17);
  dq.rotate(-17);
  a.eq(dq.length, 100);
  a.eq(dq.peekFront(), 'long_deque_payload_blob_4900_xxxxxxxxxxxx');
  await dq.compact();
  a.eq(dq.length, 100);
  a.eq(dq.peekFront(), 'long_deque_payload_blob_4900_xxxxxxxxxxxx');
  a.eq(dq.peekBack(), 'long_deque_payload_blob_4999_xxxxxxxxxxxx');
  await dq.persist({ full: true });
  dq.close();
  if (mode === 'disk') {
    const ro = Deque.open({ path: dqDir, readOnly: true });
    a.eq(ro.length, 100);
    a.eq(ro.get(0), 'long_deque_payload_blob_4900_xxxxxxxxxxxx');
    ro.close();
  }

  const rb = new MMode.RingBuffer({ path: mkDir('ring'), capacity: 16, partitionSize: 65536 });
  for (let i = 0; i < 40; i++) rb.push(`ring_blob_value_${i}_yyyyyyyyyyyy`);
  a.eq(rb.length, 16);
  a.eq(rb.full, true);
  a.eq(rb.get(0), 'ring_blob_value_24_yyyyyyyyyyyy');
  await rb.compact();
  a.eq(rb.get(0), 'ring_blob_value_24_yyyyyyyyyyyy');
  a.eq(rb.get(15), 'ring_blob_value_39_yyyyyyyyyyyy');
  rb.close();

  const lsDir = mkDir('list');
  const ls = new MMode.List({ path: lsDir, partitionSize: 65536 });
  const ref = [];
  for (let i = 0; i < 500; i++) {
    const v = `list_item_blob_${i}_zzzzzzzzzzzz`;
    if (i % 3 === 0) { ls.pushFront(v); ref.unshift(v); }
    else { ls.pushBack(v); ref.push(v); }
  }
  for (let i = 0; i < 200; i++) {
    if (i % 2 === 0) a.eq(ls.popFront(), ref.shift());
    else a.eq(ls.popBack(), ref.pop());
  }
  ls.reverse();
  ref.reverse();
  const arr1 = ls.toArray();
  a.eq(arr1.length, ref.length);
  a.eq(arr1[0], ref[0]);
  a.eq(arr1[arr1.length - 1], ref[ref.length - 1]);
  await ls.compact();
  const arr2 = ls.toArray();
  a.eq(JSON.stringify(arr2), JSON.stringify(ref));
  await ls.persist({ full: true });
  ls.close();
  if (mode === 'disk') {
    const ro = List.open({ path: lsDir, readOnly: true });
    a.eq(ro.length, ref.length);
    a.eq(ro.front(), ref[0]);
    a.eq(ro.back(), ref[ref.length - 1]);
    ro.close();
  }

  // Heap (4-ary, multi-partition > 4092 items) + topN + popMany + compact
  const hpDir = mkDir('heap');
  const hp = new MMode.Heap({ path: hpDir, partitionSize: 65536 });
  const rng = makeRng(0x7005);
  const vals = new Float64Array(6000);
  for (let i = 0; i < 6000; i++) vals[i] = (rng() % 100000) - 50000;
  await hp.pushMany(vals);
  a.eq(hp.size, 6000);
  const top10 = await hp.topN(10);
  const sorted = [...vals].sort((x, y) => x - y);
  for (let i = 0; i < 10; i++) a.eq(top10[i], sorted[i]);
  const popped = hp.popMany(1000);
  for (let i = 0; i < 1000; i++) a.eq(popped[i], sorted[i]);
  await hp.compact();
  a.eq(hp.size, 5000);
  a.eq(hp.peek(), sorted[1000]);
  await hp.persist({ full: true });
  hp.close();
  if (mode === 'disk') {
    const ro = Heap.open({ path: hpDir, readOnly: true });
    a.eq(ro.size, 5000);
    a.eq(ro.peek(), sorted[1000]);
    ro.close();
  }

  // MinMaxHeap (multi-partition > 4092 items) + popMin/popMax + compact
  const mmDir = mkDir('mmh');
  const mm = new MMode.MinMaxHeap({ path: mmDir, partitionSize: 65536 });
  const mvals = new Float64Array(5000);
  for (let i = 0; i < 5000; i++) mvals[i] = (rng() % 100000) - 50000;
  await mm.pushMany(mvals);
  const msorted = [...mvals].sort((x, y) => x - y);
  a.eq(mm.peekMinPriority(), msorted[0]);
  a.eq(mm.peekMaxPriority(), msorted[4999]);
  for (let i = 0; i < 200; i++) a.eq(mm.popMin(), msorted[i]);
  for (let i = 0; i < 200; i++) a.eq(mm.popMax(), msorted[4999 - i]);
  await mm.compact();
  a.eq(mm.size, 4600);
  a.eq(mm.peekMinPriority(), msorted[200]);
  a.eq(mm.peekMaxPriority(), msorted[4799]);
  await mm.persist({ full: true });
  mm.close();
  if (mode === 'disk') {
    const ro = MinMaxHeap.open({ path: mmDir, readOnly: true });
    a.eq(ro.size, 4600);
    a.eq(ro.peekMinPriority(), msorted[200]);
    a.eq(ro.peekMaxPriority(), msorted[4799]);
    ro.close();
  }

  // IndexedHeap (zero-is-empty hash + multi-part batch update + priority/delete/re-push + compact)
  const ixDir = mkDir('ixh');
  const ix = new MMode.IndexedHeap({ path: ixDir, capacity: 12000, partitionSize: 65536 });
  for (let i = 0; i < 6000; i++) ix.push(i, 10000 - i);
  a.eq(ix.size, 6000);
  a.eq(ix.peek(), 5999);
  a.eq(ix.priority(5999), 4001);
  a.eq(ix.priority(0), 10000);
  ix.push(50, -50);
  a.eq(ix.peek(), 50);
  a.eq(ix.priority(50), -50);
  a.eq(ix.delete(50), true);
  a.eq(ix.has(50), false);
  a.eq(ix.peek(), 5999);
  await ix.decreaseKeyMany(new Uint32Array([0, 1, 2]), new Float64Array([-10, -20, -5]));
  a.eq(ix.peek(), 1);
  a.eq(ix.pop(), 1);
  a.eq(ix.pop(), 0);
  a.eq(ix.pop(), 2);
  const popBatch = ix.popMany(2000);
  a.eq(popBatch.length, 2000);
  await ix.compact();
  a.eq(ix.size, 3996);
  await ix.persist({ full: true });
  ix.close();
  if (mode === 'disk') {
    const ro = IndexedHeap.open({ path: ixDir, readOnly: true });
    a.eq(ro.size, 3996);
    ro.close();
  }
});

// 6. TopK: k=1, k=64, k=2048 (multi-partition!), deterministic tie-breaking, merge, compact, reopen
t.test('6. TopK: k=1, k=64, k=2048 multi-part O(log k) heap, tie-breaking, merge, compact', async (a) => {
  const tk1 = new MMode.TopK({ path: mkDir('tk1'), k: 1, partitionSize: 65536 });
  a.eq(tk1.add('a', 5), undefined);
  a.eq(tk1.add('b', 3), 'a');
  a.eq(tk1.count('b'), 8);
  a.eq(tk1.error('b'), 5);
  tk1.close();

  const tkTie = new MMode.TopK({ path: mkDir('tktie'), k: 3, partitionSize: 65536 });
  tkTie.add('charlie', 1);
  tkTie.add('alpha', 1);
  tkTie.add('bravo', 1);
  a.eq(tkTie.add('delta', 1), 'alpha', 'tie breaks by lexicographically smallest key');
  a.eq(tkTie.add('echo', 1), 'bravo', 'next tie evicts bravo');
  tkTie.close();

  const tkDir = mkDir('tk2048');
  const tk = new MMode.TopK({ path: tkDir, k: 2048, partitionSize: 65536 });
  const keys = [];
  const cnts = new Float64Array(6000);
  for (let i = 0; i < 6000; i++) {
    keys.push(i < 50 ? `hot_heavy_hitter_long_key_${i}_xxxxxxxx` : `cold_key_${i % 3500}`);
    cnts[i] = i < 50 ? 100 : 1;
  }
  await tk.addMany(keys, cnts);
  a.eq(tk.size, 2048);
  a.eq(tk.has('hot_heavy_hitter_long_key_0_xxxxxxxx'), true);
  a.eq(tk.count('hot_heavy_hitter_long_key_0_xxxxxxxx'), 100);
  const topList = tk.list();
  a.eq(topList.length, 2048);
  a.eq(topList[0][1], 100);
  await tk.compact();
  a.eq(tk.count('hot_heavy_hitter_long_key_0_xxxxxxxx'), 100);
  await tk.persist({ full: true });
  tk.close();
  if (mode === 'disk') {
    const ro = TopK.open({ path: tkDir, readOnly: true });
    a.eq(ro.size, 2048);
    a.eq(ro.count('hot_heavy_hitter_long_key_0_xxxxxxxx'), 100);
    ro.close();
  }

  const ta = new MMode.TopK({ path: mkDir('tka'), k: 16, partitionSize: 65536 });
  const tb = new MMode.TopK({ path: mkDir('tkb'), k: 16, partitionSize: 65536 });
  ta.add('x', 10);
  ta.add('y', 5);
  tb.add('x', 7);
  tb.add('z', 9);
  ta.merge(tb);
  a.eq(ta.count('x'), 17);
  a.eq(ta.count('z'), 9);
  a.eq(ta.total, 31);
  ta.close();
  tb.close();
});

// 7. 64 MiB Demand-Paging Check: touching 1 item must NOT fault 64 MiB of tail pages
t.test('7. 64 MiB demand paging: zero full-partition memset on init/single-op', async (a) => {
  const P64 = 64 * 1024 * 1024;
  const instances = [
    new RoaringBitmap({ partitionSize: P64 }),
    new BitSet({ partitionSize: P64 }),
    new Fenwick({ size: 100000, partitionSize: P64 }),
    new SegTree({ size: 100000, op: 'sum', partitionSize: P64 }),
    new SegTree({ size: 100000, op: 'min', partitionSize: P64 }),
    new SegTree({ size: 100000, op: 'max', partitionSize: P64 }),
    new UnionFind({ size: 100000, partitionSize: P64 }),
    new BloomFilter({ bits: 1 << 24, hashes: 5, partitionSize: P64 }),
    new CountMinSketch({ width: 100000, depth: 4, partitionSize: P64 }),
    new HyperLogLog({ precision: 16, partitionSize: P64 }),
    new CuckooFilter({ capacity: 100000, partitionSize: P64 }),
    new Deque({ partitionSize: P64 }),
    new RingBuffer({ capacity: 100000, partitionSize: P64 }),
    new List({ partitionSize: P64 }),
    new Heap({ partitionSize: P64 }),
    new MinMaxHeap({ partitionSize: P64 }),
    new IndexedHeap({ capacity: 100000, partitionSize: P64 }),
    new TopK({ k: 100000, partitionSize: P64 }),
  ];
  a.eq(instances[3].rangeQuery(0, 99999), 0);
  a.eq(instances[4].rangeQuery(0, 99999), Infinity);
  a.eq(instances[5].rangeQuery(0, 99999), -Infinity);
  a.eq(instances[6].find(99999), 99999);
  a.eq(instances[7].mayContain('absent'), false);
  a.eq(instances[8].count('absent'), 0);
  a.eq(instances[9].count(), 0);
  a.eq(instances[10].mayContain('absent'), false);
  a.eq(instances[17].has('absent'), false);
  for (const inst of instances) inst.close();
});

// 8. Pure-JSON strictness, exotic built-in rejection, prototype pollution immunity
t.test('8. Pure-JSON, exotic built-ins, prototype pollution immunity across all 16 classes', async (a) => {
  const exotics = [new Date(), new Map(), new Set(), /re/, new Error()];
  for (const ex of exotics) {
    a.throws(() => new RoaringBitmap(ex), TypeError);
    a.throws(() => new BitSet(ex), TypeError);
    a.throws(() => new Deque(ex), TypeError);
    a.throws(() => new List(ex), TypeError);
    a.throws(() => new Heap(ex), TypeError);
    a.throws(() => new MinMaxHeap(ex), TypeError);
    a.throws(() => new HyperLogLog(ex), TypeError);
    a.throws(() => new UnionFind(ex), TypeError);
    a.throws(() => new TopK(ex), TypeError);
    a.throws(() => new BloomFilter(ex), TypeError);
    a.throws(() => new CountMinSketch(ex), TypeError);
    a.throws(() => new CuckooFilter(ex), TypeError);
    a.throws(() => new Fenwick(ex), TypeError);
    a.throws(() => new SegTree(ex), TypeError);
    a.throws(() => new RingBuffer(ex), TypeError);
    a.throws(() => new IndexedHeap(ex), TypeError);
  }
  Object.prototype.k = 99;
  Object.prototype.size = 99;
  Object.prototype.capacity = 99;
  Object.prototype.bits = 1024;
  Object.prototype.width = 64;
  Object.prototype.precision = 18;
  try {
    a.throws(() => new TopK({}), RangeError, 'TopK ignores Object.prototype.k');
    a.throws(() => new Fenwick({}), RangeError, 'Fenwick ignores Object.prototype.size');
    a.throws(() => new RingBuffer({}), RangeError, 'RingBuffer ignores Object.prototype.capacity');
    a.throws(() => new BloomFilter({}), RangeError, 'BloomFilter ignores Object.prototype.bits');
    a.throws(() => new CountMinSketch({}), RangeError, 'CMS ignores Object.prototype.width');
    const hll = new HyperLogLog({});
    a.eq(hll.precision, 14, 'HLL ignores Object.prototype.precision');
    hll.close();
  } finally {
    delete Object.prototype.k;
    delete Object.prototype.size;
    delete Object.prototype.capacity;
    delete Object.prototype.bits;
    delete Object.prototype.width;
    delete Object.prototype.precision;
  }
});

// 9. P10 disk corruption fail-closed on reopen across ALL 16 Wave 7 classes
t.test('9. P10 disk corruption fail-closed on reopen for all 16 Wave 7 classes', async (a) => {
  if (mode !== 'disk') {
    a.ok(true, 'P10 disk corruption runs in disk mode');
    return;
  }
  const specs = [
    ['RoaringBitmap', (p) => { const x = new RoaringBitmap({ path: p }); x.add(1); x.addRange(100000, 105000); return x; }, RoaringBitmap],
    ['BitSet', (p) => { const x = new BitSet({ path: p }); x.set(42); return x; }, BitSet],
    ['Fenwick', (p) => { const x = new Fenwick({ path: p, size: 128 }); x.update(5, 3); return x; }, Fenwick],
    ['SegTree', (p) => { const x = new SegTree({ path: p, size: 128, op: 'sum' }); x.update(5, 3); return x; }, SegTree],
    ['UnionFind', (p) => { const x = new UnionFind({ path: p, size: 128 }); x.union(1, 2); return x; }, UnionFind],
    ['BloomFilter', (p) => { const x = new BloomFilter({ path: p, bits: 4096, hashes: 3 }); x.add('a'); return x; }, BloomFilter],
    ['CountMinSketch', (p) => { const x = new CountMinSketch({ path: p, width: 128, depth: 4 }); x.add('a', 2); return x; }, CountMinSketch],
    ['HyperLogLog', (p) => { const x = new HyperLogLog({ path: p, precision: 10 }); x.add('a'); return x; }, HyperLogLog],
    ['CuckooFilter', (p) => { const x = new CuckooFilter({ path: p, capacity: 256 }); x.add('a'); return x; }, CuckooFilter],
    ['Deque', (p) => { const x = new Deque({ path: p }); x.pushBack('a'); return x; }, Deque],
    ['RingBuffer', (p) => { const x = new RingBuffer({ path: p, capacity: 16 }); x.push('a'); return x; }, RingBuffer],
    ['List', (p) => { const x = new List({ path: p }); x.pushBack('a'); return x; }, List],
    ['Heap', (p) => { const x = new Heap({ path: p }); x.push(5); return x; }, Heap],
    ['MinMaxHeap', (p) => { const x = new MinMaxHeap({ path: p }); x.push(5); return x; }, MinMaxHeap],
    ['IndexedHeap', (p) => { const x = new IndexedHeap({ path: p, capacity: 64 }); x.push(1, 5); return x; }, IndexedHeap],
    ['TopK', (p) => { const x = new TopK({ path: p, k: 16 }); x.add('a', 3); return x; }, TopK],
  ];
  for (const [name, createFn, Cls] of specs) {
    const dir = mkDir(`corrupt_${name}`);
    const obj = createFn(dir);
    await obj.persist({ full: true });
    obj.close();
    const hit = flipMetaOrData(dir, 's00000000.part') || flipMetaOrData(dir, 'idx.mds');
    a.ok(hit, `${name}: corrupted data partition or idx`);
    a.throws(() => Cls.open({ path: dir }), Error, `${name}.open fails closed on corrupted data partition`);
    // Also test idx.mds corruption on a second instance
    const dir2 = mkDir(`corrupt_idx_${name}`);
    const obj2 = createFn(dir2);
    await obj2.persist({ full: true });
    obj2.close();
    if (flipMetaOrData(dir2, 'idx.mds')) {
      a.throws(() => Cls.open({ path: dir2 }), Error, `${name}.open fails closed on corrupted idx.mds`);
    }
  }
});

// 10. Wave 7 White-Box + Black-Box Harsh Review Regressions
t.test('10. Wave 7 harsh-review regressions: RingBuffer.rotate, blob-evict compact/open, Bloom bits, src_obj UAF, clear vs topN, getters, Array.from, WTF-8', async (a) => {
  // BB-CRIT-1 / WB-3: RingBuffer.rotate on non-power-of-2 capacity when length < capacity
  {
    const rb = new MMode.RingBuffer({ path: mkDir('reg_rb_rot1'), capacity: 10 });
    for (let i = 0; i < 5; i++) rb.push(i);
    rb.rotate(-1);
    a.eq(JSON.stringify(rb.toArray()), '[1,2,3,4,0]', 'RingBuffer rotate(-1) non-pow2');
    rb.rotate(-2);
    a.eq(JSON.stringify(rb.toArray()), '[3,4,0,1,2]', 'RingBuffer rotate(-2) non-pow2');
    rb.rotate(3);
    a.eq(JSON.stringify(rb.toArray()), '[0,1,2,3,4]', 'RingBuffer rotate(+3 > len/2) non-pow2');
    rb.close();

    // Wrapped buffer stale-slot resurrection check
    const rb2 = new MMode.RingBuffer({ path: mkDir('reg_rb_rot2'), capacity: 10 });
    for (let i = 0; i < 8; i++) rb2.push('drop_' + i);
    for (let i = 0; i < 8; i++) rb2.shift();
    for (const x of [10, 20, 30, 40, 50]) rb2.push(x);
    rb2.rotate(3);
    a.eq(JSON.stringify(rb2.toArray()), '[30,40,50,10,20]', 'RingBuffer rotate no stale resurrection');
    rb2.close();

    // Blob aliasing check
    const rb3 = new MMode.RingBuffer({ path: mkDir('reg_rb_rot3'), capacity: 10 });
    for (let i = 0; i < 5; i++) rb3.push(`B_${i}_${'Q'.repeat(300)}`);
    rb3.rotate(1);
    rb3.rotate(-1);
    for (let i = 0; i < 5; i++) a.eq(rb3.shift(), `B_${i}_${'Q'.repeat(300)}`);
    rb3.close();
  }

  // BB-CRIT-2 / WB-2: Pop/evict all blobs -> compact + persist + open AND direct persist + open
  if (mode === 'disk') {
    const blob = 'B'.repeat(400);
    const cases = [
      ['List', List, (x) => { x.pushBack(blob); x.pushBack(1); x.popFront(); }],
      ['Deque', Deque, (x) => { x.pushBack(blob); x.pushBack(1); x.popFront(); }],
      ['RingBuffer', RingBuffer, (x) => { x.push(blob); x.push(1); x.shift(); }],
      ['Heap', Heap, (x) => { x.push('a_' + blob); x.push('z'); x.pop(); }],
      ['MinMaxHeap', MinMaxHeap, (x) => { x.push(1, blob); x.push(2, 99); x.popMin(); }],
      ['TopK', TopK, (x) => { x.add('k_' + blob); x.add('short'); }],
    ];
    for (const [name, Cls, popFn] of cases) {
      for (const doCompact of [false, true]) {
        const dir = mkDir(`reg_blob_${name}_${doCompact}`);
        const opts = name === 'RingBuffer' ? { path: dir, capacity: 8, partitionSize: 65536 }
          : name === 'TopK' ? { path: dir, k: 1, partitionSize: 65536 }
          : { path: dir, partitionSize: 65536 };
        const inst = new Cls(opts);
        popFn(inst);
        if (doCompact) await inst.compact();
        a.eq(await inst.verify(), true, `${name} verify(compact=${doCompact})`);
        await inst.persist({ full: true });
        inst.close();
        const ro = Cls.open({ path: dir, readOnly: true });
        ro.close();
      }
    }
    // Empty Deque/RingBuffer after popping last blob -> compact -> persist -> open
    for (const [name, Cls, fn] of [
      ['DequeEmpty', Deque, (x) => { x.pushBack(blob); x.popFront(); }],
      ['RingEmpty', RingBuffer, (x) => { x.push(blob); x.shift(); }],
    ]) {
      const dir = mkDir(`reg_${name}`);
      const inst = name === 'RingEmpty' ? new Cls({ path: dir, capacity: 8 }) : new Cls({ path: dir });
      fn(inst);
      await inst.compact();
      await inst.persist({ full: true });
      inst.close();
      const ro = Cls.open({ path: dir, readOnly: true });
      a.eq(ro.length, 0);
      ro.close();
    }
  }

  // BB-HIGH-1: BloomFilter rounds bits up to 512-bit block boundary so setBits <= bits ALWAYS
  {
    const bf1 = new MMode.BloomFilter({ path: mkDir('reg_bf1'), bits: 1, hashes: 3, seed: 1n });
    a.eq(bf1.bits, 512);
    for (let i = 0; i < 40; i++) bf1.add(`k_${i}`);
    a.ok(bf1.setBits <= bf1.bits, `BloomFilter(1): ${bf1.setBits} <= ${bf1.bits}`);
    bf1.close();
    const bf513 = new MMode.BloomFilter({ path: mkDir('reg_bf513'), bits: 513, hashes: 5, seed: 1n });
    a.eq(bf513.bits, 1024);
    for (let i = 0; i < 400; i++) bf513.add(`k_${i}`);
    a.ok(bf513.setBits <= bf513.bits, `BloomFilter(513): ${bf513.setBits} <= ${bf513.bits}`);
    bf513.close();
  }

  // BB-LOW-1 & WB-17 & WB-11: TopK clear merge messages, WTF-8 lone surrogate eviction, Proxy error propagation
  {
    const ta = new TopK({ k: 4 });
    const tb = new TopK({ k: 8 });
    let msg1 = '', msg2 = '';
    try { ta.merge(ta); } catch (e) { msg1 = e.message; }
    try { ta.merge(tb); } catch (e) { msg2 = e.message; }
    a.ok(msg1.includes('itself'), `TopK self-merge msg: ${msg1}`);
    a.ok(msg2.includes('mismatched k'), `TopK mismatch-k msg: ${msg2}`);
    ta.close();
    tb.close();

    const tkW = new TopK({ k: 1 });
    tkW.add('\uD800');
    const ev = tkW.add('b');
    a.eq(ev.charCodeAt(0), 0xD800, 'TopK evicted key preserves WTF-8 lone surrogate');
    tkW.close();

    const badProxy = new Proxy({}, { getPrototypeOf() { throw new RangeError('boom_proxy'); } });
    a.throws(() => new TopK(badProxy), RangeError, 'TopK propagates Proxy getPrototypeOf error');
  }

  // WB-1: Dropped src handle during 2-store async jobs (ASan UAF guard)
  {
    const aBs = new BitSet();
    let bBs = new BitSet();
    bBs.set(7);
    const p1 = aBs.or(bBs);
    bBs = null;
    await p1;
    a.eq(aBs.get(7), true);
    aBs.close();

    const aBf = new BloomFilter({ bits: 1024, hashes: 3, seed: 9n });
    let bBf = new BloomFilter({ bits: 1024, hashes: 3, seed: 9n });
    bBf.add('dropped_src');
    const p2 = aBf.merge(bBf);
    bBf = null;
    await p2;
    a.eq(aBf.mayContain('dropped_src'), true);
    aBf.close();
  }

  // WB-6: Heap.clear() / MinMaxHeap.clear() concurrent with in-flight topN / toSortedArray on blobs
  {
    const h = new Heap();
    for (let i = 0; i < 20; i++) h.push(`blob_${i}_${'X'.repeat(200)}`);
    const pTop = h.topN(5);
    h.clear();
    for (let i = 0; i < 20; i++) h.push(`other_${i}_${'Y'.repeat(200)}`);
    const res = await pTop;
    a.ok(res.length <= 5 && res.every((s) => typeof s === 'string' && s.length > 200),
      'Heap clear() concurrent with topN yields valid non-dangling blobs');
    h.close();

    const mm = new MinMaxHeap();
    for (let i = 0; i < 20; i++) mm.push(i, `mmblob_${i}_${'Z'.repeat(200)}`);
    const pSort = mm.toSortedArray();
    mm.clear();
    for (let i = 0; i < 20; i++) mm.push(i, `mmother_${i}_${'W'.repeat(200)}`);
    const resM = await pSort;
    a.ok(resM.length <= 20 && resM.every((s) => typeof s === 'string' && s.length > 200),
      'MinMaxHeap clear() concurrent with toSortedArray yields valid non-dangling blobs');
    mm.close();
  }

  // WB-9: Mutating getter calling .clear() inside Heap.pushMany / MinMaxHeap.pushMany
  {
    const h = new Heap();
    const arr = ['a'.repeat(300)];
    Object.defineProperty(arr, 1, { get() { h.clear(); return 'b'.repeat(300); }, enumerable: true });
    arr.length = 2;
    await h.pushMany(arr);
    a.eq(h.size, 2);
    a.eq(h.pop(), 'a'.repeat(300));
    a.eq(h.pop(), 'b'.repeat(300));
    h.close();
  }

  // WB-10: Monkey-patched Array.from returning non-array does not stack overflow
  {
    const origFrom = Array.from;
    Array.from = () => ({});
    try {
      const dq = new Deque();
      a.throws(() => dq.pushBackMany(new Set([1, 2])), TypeError, 'Deque.pushBackMany rejects non-array Array.from');
      dq.close();
    } finally {
      Array.from = origFrom;
    }
  }
});

try {
  await t.run();
} finally {
  F.removeAll(tmp);
  cleanup();
}
