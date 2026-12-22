// covers: contract dyna:mmapds.* -- Wave 4 standalone hash, LRU, and ConsistentHash
// Tests: 64K..64M partition matrix & demand-paging RSS, ehash inline <=128B vs >128B transitions,
// buddy-merge compact & global_depth shrink, LRU 1-touch meta-resident MRU + SIMD SwissTable + TTL + maxSize,
// Table/BiMap/Multiset/Multimap differential oracles + node repack compact, ConsistentHash incremental merge +
// getN + getMany + compact, globalThis.Date re-entrancy UAF guard, P10 fail-closed corruption, pure-JSON options.
import { suite } from '../lib/kit.js';
import * as rawMmapds from 'dyna:mmapds';
import * as F from 'dyna:file';
import { initMmapdsMode } from './mode_helper.js';

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

const { Path } = F;
const {
  LRU,
  Table,
  BiMap,
  Multiset,
  Multimap,
  ConsistentHash,
} = rawMmapds;

const { mmapds: M, mode, cleanup } = await initMmapdsMode(rawMmapds, 'wave4_hash_lru');
const t = suite(`mmapds-wave4-hash-lru-parametric (${mode})`);
const tmpRoot = F.makeTempDir(`dyna-w4-hl-${mode}-`);
let seq = 0;
const mkDir = (tag) => new Path(`${tmpRoot}/${tag}_${seq++}`);

t.after(() => {
  F.removeAll(tmpRoot);
  cleanup();
});

function makeRng(seed) {
  let s = seed >>> 0;
  return () => {
    s = (Math.imul(s, 1664525) + 1013904223) >>> 0;
    return s;
  };
}

function makeStr(prefix, idx, len) {
  const base = `${prefix}_${idx}_`;
  if (len <= base.length) return base.slice(0, len);
  return base + 'x'.repeat(len - base.length);
}

// 1. Partition size matrix (64K/16K .. 64M/16M) + 64 MiB RSS demand-paging
t.test('1. Partition matrix (64K/16K..64M/16M) + 64MiB RSS demand-paging across all 6 classes', async (a) => {
  const configs = [
    { partitionSize: 65536, metaPartitionSize: 16384 },
    { partitionSize: 262144, metaPartitionSize: 65536 },
    { partitionSize: 1048576, metaPartitionSize: 262144 },
    { partitionSize: 67108864, metaPartitionSize: 16777216 },
  ];

  for (const cfg of configs) {
    for (const m of ['memory', 'disk']) {
      const mkOpts = (tag, extra = {}) =>
        m === 'disk' ? { path: mkDir(tag), ...cfg, ...extra } : { ...cfg, ...extra };

      // LRU
      const lruOpts = mkOpts('lru', { capacity: 1024 });
      const lru = new LRU(lruOpts);
      for (let i = 0; i < 64; i++) lru.put(`k${i}`, `val_${i}_${'a'.repeat(i % 40)}`);
      a.eq(lru.size, 64);
      a.eq(lru.get('k0'), 'val_0_');
      a.eq(lru.entries()[0][0], 'k0');
      if (cfg.partitionSize === 67108864) {
        a.ok(lru.storeStats().residentBytes <= 16 * 1024 * 1024, 'LRU 64M demand-paged');
      }
      if (m === 'disk') {
        await lru.persist({ full: false });
        a.eq(await lru.verify(), true);
        lru.close();
        const ro = LRU.open({ path: lruOpts.path, readOnly: true });
        a.eq(ro.size, 64);
        a.eq(ro.get('k0'), 'val_0_');
        a.eq(ro.peek('k63'), `val_63_${'a'.repeat(23)}`);
        a.throws(() => ro.put('x', 'y'));
        ro.close();
      } else {
        lru.close();
      }

      // Table
      const tblOpts = mkOpts('tbl');
      const tbl = new Table(tblOpts);
      for (let i = 0; i < 64; i++) tbl.put(`r${i & 7}`, `c${i}`, `v_${i}_${'b'.repeat(i % 30)}`);
      a.eq(tbl.size, 64);
      a.eq(tbl.get('r0', 'c0'), 'v_0_');
      if (cfg.partitionSize === 67108864) {
        a.ok(tbl.stats().residentBytes <= 16 * 1024 * 1024, 'Table 64M demand-paged');
      }
      if (m === 'disk') {
        await tbl.persist({ full: false });
        a.eq(await tbl.verify(), true);
        tbl.close();
        const ro = Table.open({ path: tblOpts.path, readOnly: true });
        a.eq(ro.size, 64);
        a.eq(ro.get('r3', 'c11'), `v_11_${'b'.repeat(11)}`);
        a.throws(() => ro.put('r', 'c', 1));
        ro.close();
      } else {
        tbl.close();
      }

      // BiMap
      const bmOpts = mkOpts('bm');
      const bm = new BiMap(bmOpts);
      for (let i = 0; i < 64; i++) bm.set(`bk_${i}`, `bv_${i}_${'c'.repeat(i % 32)}`);
      a.eq(bm.size, 64);
      a.eq(bm.keyOf(`bv_5_${'c'.repeat(5)}`), 'bk_5');
      if (cfg.partitionSize === 67108864) {
        a.ok(bm.stats().residentBytes <= 16 * 1024 * 1024, 'BiMap 64M demand-paged');
      }
      if (m === 'disk') {
        await bm.persist({ full: false });
        a.eq(await bm.verify(), true);
        bm.close();
        const ro = BiMap.open({ path: bmOpts.path, readOnly: true });
        a.eq(ro.size, 64);
        a.eq(ro.get('bk_5'), `bv_5_${'c'.repeat(5)}`);
        a.eq(ro.keyOf(`bv_5_${'c'.repeat(5)}`), 'bk_5');
        a.throws(() => ro.set('a', 'b'));
        ro.close();
      } else {
        bm.close();
      }

      // Multiset
      const msOpts = mkOpts('ms');
      const ms = new Multiset(msOpts);
      for (let i = 0; i < 64; i++) ms.add(`ms_${i}`, (i % 5) + 1);
      a.eq(ms.size, 64);
      if (cfg.partitionSize === 67108864) {
        a.ok(ms.stats().residentBytes <= 16 * 1024 * 1024, 'Multiset 64M demand-paged');
      }
      if (m === 'disk') {
        await ms.persist({ full: false });
        a.eq(await ms.verify(), true);
        ms.close();
        const ro = Multiset.open({ path: msOpts.path, readOnly: true });
        a.eq(ro.size, 64);
        a.eq(ro.count('ms_4'), 5);
        a.throws(() => ro.add('z', 1));
        ro.close();
      } else {
        ms.close();
      }

      // Multimap
      const mmOpts = mkOpts('mm');
      const mm = new Multimap(mmOpts);
      for (let i = 0; i < 64; i++) mm.put(`mm_${i & 15}`, `mv_${i}`);
      a.eq(mm.size, 64);
      a.eq(mm.keyCount, 16);
      if (cfg.partitionSize === 67108864) {
        a.ok(mm.stats().residentBytes <= 16 * 1024 * 1024, 'Multimap 64M demand-paged');
      }
      if (m === 'disk') {
        await mm.persist({ full: false });
        a.eq(await mm.verify(), true);
        mm.close();
        const ro = Multimap.open({ path: mmOpts.path, readOnly: true });
        a.eq(ro.size, 64);
        a.eq(ro.get('mm_0').length, 4);
        a.throws(() => ro.put('x', 'y'));
        ro.close();
      } else {
        mm.close();
      }

      // ConsistentHash
      const chOpts = mkOpts('ch', { replicas: 32, seed: 42 });
      const ch = new ConsistentHash(chOpts);
      for (let i = 0; i < 12; i++) ch.addNode(`node-${i}`, (i % 3) + 1);
      const picked = ch.get('hot-key-1');
      a.ok(typeof picked === 'string' && picked.startsWith('node-'));
      if (cfg.partitionSize === 67108864) {
        a.ok(ch.stats().residentBytes <= 16 * 1024 * 1024, 'ConsistentHash 64M demand-paged');
      }
      if (m === 'disk') {
        await ch.persist({ full: false });
        a.eq(await ch.verify(), true);
        ch.close();
        const ro = ConsistentHash.open({ path: chOpts.path, readOnly: true });
        a.eq(ro.size, 12);
        a.eq(ro.get('hot-key-1'), picked);
        a.throws(() => ro.addNode('extra', 1));
        ro.close();
      } else {
        ch.close();
      }
    }
  }
});

// 2. ehash inline <=128B vs external >128B + progressive grow + buddy merge compact
t.test('2. ehash inline/local/external value & key transitions + buddy-merge compact', async (a) => {
  for (const psize of [65536, 262144]) {
    const dir = mkDir(`eh_compact_${psize}`);
    const tbl = new Table({ path: dir, partitionSize: psize, metaPartitionSize: 16384 });
    const oracle = new Map();
    const lens = [0, 1, 7, 15, 16, 48, 127, 128, 129, 320, 1024];

    for (let i = 0; i < 4500; i++) {
      const rlen = lens[i % 8];
      const clen = lens[(i * 3) % 9];
      const row = makeStr('R', i, rlen === 0 ? 0 : Math.max(rlen, 10));
      const col = makeStr('C', i, clen === 0 ? 0 : Math.max(clen, 10));
      const vlen = lens[(i * 7) % lens.length];
      let val;
      if (i % 11 === 0) val = i * 1.5;
      else if (i % 13 === 0) val = { idx: i, arr: [1, 2, i] };
      else val = makeStr('V', i, vlen);
      tbl.put(row, col, val);
      oracle.set(`${row}\0${col}`, { row, col, val });
    }
    a.eq(tbl.size, oracle.size);

    // Overwrite across size boundaries: inline -> local -> external -> local -> inline
    for (let i = 0; i < 600; i++) {
      const row = makeStr('R', i, Math.max(lens[i % 8], 10));
      const col = makeStr('C', i, Math.max(lens[(i * 3) % 9], 10));
      const k = `${row}\0${col}`;
      for (const nlen of [3, 64, 400, 128, 12]) {
        const nv = makeStr('OV', i, nlen);
        tbl.put(row, col, nv);
        oracle.set(k, { row, col, val: nv });
      }
      a.eq(tbl.get(row, col), oracle.get(k).val);
    }

    // Delete 80% of entries -> force buddy merge & global_depth shrink on compact()
    let kept = 0;
    const entries = Array.from(oracle.entries());
    for (let i = 0; i < entries.length; i++) {
      const [k, rec] = entries[i];
      if (i % 5 !== 0) {
        a.eq(tbl.delete(rec.row, rec.col), true);
        a.eq(tbl.delete(rec.row, rec.col), false);
        oracle.delete(k);
      } else {
        kept++;
      }
    }
    a.eq(tbl.size, kept);
    await tbl.persist({ full: false });
    const before = tbl.stats();
    await tbl.compact();
    await tbl.persist({ full: false });
    const after = tbl.stats();
    a.ok(after.diskBytes < before.diskBytes * 0.72,
      `Table compact (${psize}) shrink diskBytes: ${before.diskBytes} -> ${after.diskBytes}`);
    a.ok(after.liveParts < before.liveParts,
      `Table compact (${psize}) merge buckets: ${before.liveParts} -> ${after.liveParts}`);
    a.eq(await tbl.verify(), true);
    tbl.close();

    const ro = Table.open({ path: dir, readOnly: true });
    a.eq(ro.size, oracle.size);
    for (const [, rec] of oracle) {
      const got = ro.get(rec.row, rec.col);
      if (typeof rec.val === 'object') a.eq(JSON.stringify(got), JSON.stringify(rec.val));
      else a.eq(got, rec.val);
    }
    a.eq(ro.cells().length, oracle.size);
    ro.close();
  }
});

// 3. LRU deep differential + multi-part 1-touch MRU + TTL + maxSize + compact
t.test('3. LRU multi-part 1-touch MRU, BigInt/number/string keys, TTL, maxSize, compact', async (a) => {
  const dir = mkDir('lru_deep');
  const lru = new LRU({ path: dir, capacity: 2500, partitionSize: 65536, metaPartitionSize: 16384 });
  const oracle = new Map();
  const rng = makeRng(0x1337C0DE);

  for (let i = 0; i < 2400; i++) {
    const k = i % 3 === 0 ? `k_${i}_${'z'.repeat(i % 30)}`
      : (i % 3 === 1 ? i * 0.5 : BigInt(i) * 1000000000003n);
    const v = i % 4 === 0 ? { n: i, s: 'v'.repeat(20 + (i % 200)) } : `v_${i}`;
    lru.put(k, v);
    oracle.delete(k);
    oracle.set(k, v);
  }
  a.eq(lru.size, 2400);

  const keys = Array.from(oracle.keys());
  for (let i = 0; i < 1500; i++) {
    const k = keys[rng() % keys.length];
    const got = lru.get(k);
    const exp = oracle.get(k);
    if (typeof exp === 'object') a.eq(JSON.stringify(got), JSON.stringify(exp));
    else a.eq(got, exp);
    oracle.delete(k);
    oracle.set(k, exp);
  }

  const expMru = Array.from(oracle.keys()).reverse();
  const gotMru = lru.keys();
  a.eq(gotMru.length, expMru.length);
  for (let i = 0; i < expMru.length; i++) a.eq(gotMru[i], expMru[i]);
  const gotLru = lru.rentries().map((e) => e[0]);
  for (let i = 0; i < expMru.length; i++) a.eq(gotLru[i], expMru[expMru.length - 1 - i]);

  // Delete 66%, compact -> reclaim >28% disk & preserve MRU order
  for (let i = 0; i < keys.length; i++) {
    if (i % 3 !== 0) {
      a.eq(lru.delete(keys[i]), true);
      oracle.delete(keys[i]);
    }
  }
  a.eq(lru.size, oracle.size);
  await lru.persist({ full: false });
  const before = lru.storeStats();
  await lru.compact();
  await lru.persist({ full: false });
  const after = lru.storeStats();
  a.ok(after.diskBytes < before.diskBytes * 0.72,
    `LRU compact reclaim disk: ${before.diskBytes} -> ${after.diskBytes}`);
  a.eq(await lru.verify(), true);
  lru.close();

  const re = LRU.open({ path: dir });
  a.eq(re.size, oracle.size);
  const expAfter = Array.from(oracle.keys()).reverse();
  const gotAfter = re.keys();
  a.eq(gotAfter.length, expAfter.length);
  for (let i = 0; i < expAfter.length; i++) a.eq(gotAfter[i], expAfter[i]);
  re.clear();
  a.eq(re.size, 0);
  re.put('fresh', 123);
  a.eq(re.get('fresh'), 123);
  re.close();

  // TTL + allowStale + maxSize + ttl:0 override
  const ttlCache = new M.LRU({ capacity: 100, ttlMs: 40, allowStale: true, maxSize: 100 });
  ttlCache.set('a', 'va', { size: 40 });
  ttlCache.set('b', 'vb', { size: 40 });
  ttlCache.set('c', 'vc', { size: 40 });
  a.eq(ttlCache.has('a'), false);
  a.eq(ttlCache.calculatedSize, 80);
  ttlCache.set('huge', 'vh', { size: 200 });
  a.eq(ttlCache.has('huge'), false);
  await sleep(60);
  a.eq(ttlCache.get('b'), 'vb');
  a.eq(ttlCache.peek('b'), undefined);
  a.ok(ttlCache.purgeExpired() >= 1);
  a.eq(ttlCache.size, 0);
  ttlCache.close();
});

// 4. BiMap differential fuzz (local + external strings) + compact + reopen
t.test('4. BiMap differential fuzz (local + external strings) + compact + reopen', async (a) => {
  const dir = mkDir('bmap_fuzz');
  const bm = new BiMap({ path: dir, partitionSize: 65536, metaPartitionSize: 16384 });
  const k2v = new Map();
  const v2k = new Map();
  const rng = makeRng(0xB13A9123);

  for (let step = 0; step < 3000; step++) {
    const op = rng() % 10;
    const ki = rng() % 1200;
    const vi = rng() % 1200;
    const k = makeStr('K', ki, (ki % 9 === 0) ? 200 : ((ki % 3) * 32 + 5));
    const v = makeStr('V', vi, (vi % 11 === 0) ? 220 : ((vi % 3) * 30 + 6));
    if (op < 4) {
      const force = (op === 3);
      const conflict = v2k.has(v) && v2k.get(v) !== k;
      if (conflict && !force) {
        a.throws(() => bm.set(k, v));
      } else {
        if (force) bm.forceSet(k, v);
        else bm.set(k, v);
        if (conflict) {
          const oldK = v2k.get(v);
          k2v.delete(oldK);
          v2k.delete(v);
        }
        if (k2v.has(k)) v2k.delete(k2v.get(k));
        k2v.set(k, v);
        v2k.set(v, k);
      }
    } else if (op < 6) {
      a.eq(bm.get(k), k2v.get(k));
      a.eq(bm.keyOf(v), v2k.get(v));
      a.eq(bm.has(k), k2v.has(k));
      a.eq(bm.hasValue(v), v2k.has(v));
    } else if (op < 8) {
      const had = k2v.has(k);
      a.eq(bm.delete(k), had);
      if (had) {
        v2k.delete(k2v.get(k));
        k2v.delete(k);
      }
    } else {
      const had = v2k.has(v);
      a.eq(bm.deleteValue(v), had);
      if (had) {
        k2v.delete(v2k.get(v));
        v2k.delete(v);
      }
    }
    a.eq(bm.size, k2v.size);
  }

  for (let i = 0; i < 2000; i++) {
    const k = `bulk_k_${i}_${'a'.repeat(30)}`;
    const v = `bulk_v_${i}_${'b'.repeat(30)}`;
    bm.forceSet(k, v);
    k2v.set(k, v);
    v2k.set(v, k);
  }
  for (let i = 0; i < 1600; i++) {
    const k = `bulk_k_${i}_${'a'.repeat(30)}`;
    bm.delete(k);
    v2k.delete(k2v.get(k));
    k2v.delete(k);
  }
  await bm.persist({ full: false });
  const before = bm.stats();
  await bm.compact();
  await bm.persist({ full: false });
  const after = bm.stats();
  a.ok(after.diskBytes < before.diskBytes * 0.72,
    `BiMap compact shrink diskBytes: ${before.diskBytes} -> ${after.diskBytes}`);
  a.eq(await bm.verify(), true);
  bm.close();

  const ro = BiMap.open({ path: dir, readOnly: true });
  a.eq(ro.size, k2v.size);
  a.eq(ro.entries().length, k2v.size);
  a.eq(ro.inverseEntries().length, k2v.size);
  for (const [k, v] of k2v) {
    a.eq(ro.get(k), v);
    a.eq(ro.keyOf(v), k);
  }
  ro.close();
});

// 5. Multimap multi-part node chains + removeAt + compact disk reclaim
t.test('5. Multimap multi-part node chains + removeAt + compact disk reclaim', async (a) => {
  const dir = mkDir('mmap_deep');
  const mm = new Multimap({ path: dir, partitionSize: 65536, metaPartitionSize: 16384 });
  const oracle = new Map();

  for (let i = 0; i < 6500; i++) {
    const k = `mk_${i % 650}`;
    const v = (i % 7 === 0) ? `ext_${i}_${'q'.repeat(200)}` : `val_${i}`;
    mm.put(k, v);
    if (!oracle.has(k)) oracle.set(k, []);
    oracle.get(k).push(v);
  }
  a.eq(mm.size, 6500);
  a.eq(mm.keyCount, 650);

  for (let k = 0; k < 50; k++) {
    const key = `mk_${k}`;
    const arr = oracle.get(key);
    a.eq(mm.removeAt(key, 0), arr.shift());
    a.eq(mm.removeAt(key, arr.length - 1), arr.pop());
    const mid = Math.floor(arr.length / 2);
    a.eq(mm.removeAt(key, mid), arr.splice(mid, 1)[0]);
    a.eq(mm.removeAt(key, 99999), undefined);
  }

  for (let k = 150; k < 650; k++) {
    const key = `mk_${k}`;
    const expected = oracle.get(key).length;
    a.eq(mm.delete(key), expected);
    oracle.delete(key);
  }
  await mm.persist({ full: false });
  const before = mm.stats();
  await mm.compact();
  await mm.persist({ full: false });
  const after = mm.stats();
  a.ok(after.diskBytes < before.diskBytes * 0.65,
    `Multimap compact shrink diskBytes: ${before.diskBytes} -> ${after.diskBytes}`);
  a.ok(after.liveParts < before.liveParts,
    `Multimap compact free parts: ${before.liveParts} -> ${after.liveParts}`);
  a.eq(await mm.verify(), true);
  mm.close();

  const ro = Multimap.open({ path: dir, readOnly: true });
  a.eq(ro.keyCount, oracle.size);
  let tot = 0;
  for (const [k, exp] of oracle) {
    tot += exp.length;
    a.eq(ro.count(k), exp.length);
    a.eq(JSON.stringify(ro.get(k)), JSON.stringify(exp));
  }
  a.eq(ro.size, tot);
  a.eq(ro.keys().length, oracle.size);
  a.eq(ro.entries().length, tot);
  ro.close();
});

// 6. Multiset differential + compact + reopen
t.test('6. Multiset differential + compact + reopen', async (a) => {
  const dir = mkDir('mset_deep');
  const ms = new Multiset({ path: dir, partitionSize: 65536, metaPartitionSize: 16384 });
  const oracle = new Map();

  for (let i = 0; i < 3000; i++) {
    const k = `item_${i}_${'m'.repeat(i % 45)}`;
    const c = (i % 7) + 1;
    a.eq(ms.add(k, c), c);
    oracle.set(k, c);
  }
  for (let i = 0; i < 2400; i++) {
    const k = `item_${i}_${'m'.repeat(i % 45)}`;
    a.eq(ms.delete(k), true);
    oracle.delete(k);
  }
  await ms.persist({ full: false });
  const before = ms.stats();
  await ms.compact();
  await ms.persist({ full: false });
  const after = ms.stats();
  a.ok(after.diskBytes < before.diskBytes * 0.72,
    `Multiset compact shrink: ${before.diskBytes} -> ${after.diskBytes}`);
  a.eq(await ms.verify(), true);
  ms.close();

  const ro = Multiset.open({ path: dir, readOnly: true });
  a.eq(ro.size, oracle.size);
  let sum = 0;
  for (const [k, c] of oracle) {
    a.eq(ro.count(k), c);
    sum += c;
  }
  a.eq(ro.totalSize, sum);
  a.eq(ro.elementSet().length, oracle.size);
  a.eq(ro.entrySet().length, oracle.size);
  ro.close();
});

// 7. ConsistentHash: incremental merge == fresh build + getN + getMany + compact
t.test('7. ConsistentHash incremental merge equivalence, getN wrap, getMany, compact', async (a) => {
  const dir1 = mkDir('ch_inc');
  const ch1 = new ConsistentHash({ path: dir1, replicas: 80, seed: 9999, partitionSize: 65536 });
  const ch2 = new ConsistentHash({ replicas: 80, seed: 9999 });

  for (let i = 0; i < 40; i++) ch1.addNode(`srv-${i}-${'n'.repeat(i % 25)}`, (i % 4) + 1);
  for (let i = 0; i < 10; i++) a.eq(ch1.removeNode(`srv-${i}-${'n'.repeat(i % 25)}`), true);
  ch1.addNode(`srv-15-${'n'.repeat(15)}`, 5);

  for (let i = 39; i >= 10; i--) {
    const w = (i === 15) ? 5 : ((i % 4) + 1);
    ch2.addNode(`srv-${i}-${'n'.repeat(i % 25)}`, w);
  }

  a.eq(ch1.size, ch2.size);
  a.eq(ch1.points, ch2.points);

  const probeKeys = [];
  for (let i = 0; i < 1000; i++) {
    const k = `req:${i}:payload`;
    probeKeys.push(k);
    a.eq(ch1.get(k), ch2.get(k));
    const n1 = ch1.getN(k, 5);
    const n2 = ch2.getN(k, 5);
    a.eq(JSON.stringify(n1), JSON.stringify(n2));
    a.eq(new Set(n1).size, 5);
  }

  a.eq(ch1.getN('k', 0).length, 0);
  a.eq(ch1.getN('k', 9999).length, ch1.size);

  const nodes1 = ch1.nodes();
  const many = await ch1.getMany(probeKeys);
  a.eq(many.length, probeKeys.length);
  for (let i = 0; i < probeKeys.length; i++) {
    a.eq(nodes1[many[i]], ch1.get(probeKeys[i]));
  }

  await ch1.compact();
  await ch1.persist({ full: false });
  a.eq(await ch1.verify(), true);
  ch1.close();
  ch2.close();

  const ro = ConsistentHash.open({ path: dir1, readOnly: true });
  a.eq(ro.size, 30);
  for (let i = 0; i < 200; i++) {
    a.eq(ro.nodes()[many[i]], ro.get(probeKeys[i]));
  }
  ro.close();

  a.eq(ConsistentHash.jump('user:42', 16), ConsistentHash.jump('user:42', 16));
  a.ok(ConsistentHash.jump('user:42', 16) < 16);

  // Circular ring wrap-around & removal-fallback invariant:
  // If getN(k, 2) === [X, Y], then removing X MUST route k to Y (catches wrap-around bugs).
  const ringNodes = ['alpha', 'beta', 'gamma', 'delta'];
  for (const rmNode of ringNodes) {
    const cr = new ConsistentHash({ replicas: 1, seed: 4242 });
    for (const rn of ringNodes) cr.addNode(rn, 1);
    const expectedAfter = [];
    for (let i = 0; i < 400; i++) {
      const k = `wrap_probe_${i}`;
      const pair = cr.getN(k, 2);
      expectedAfter.push([k, pair[0] === rmNode ? pair[1] : pair[0]]);
    }
    a.eq(cr.removeNode(rmNode), true);
    for (const [k, exp] of expectedAfter) {
      a.eq(cr.get(k), exp, `removeNode(${rmNode}) fallback for ${k}`);
    }
    cr.close();
  }
});

// 8. globalThis.Date re-entrancy UAF torture on LRU / Table / Multimap
t.test('8. globalThis.Date re-entrant clear() during entries/cells/get is UAF-free', (a) => {
  const OrigDate = globalThis.Date;
  try {
    const lru = new M.LRU({ capacity: 100 });
    for (let i = 0; i < 10; i++) lru.put(`k${i}`, new OrigDate(1700000000000 + i * 1000));
    let fired = 0;
    globalThis.Date = function (ms) {
      if (!fired++) lru.clear();
      return new OrigDate(ms);
    };
    const lruEntries = lru.entries();
    a.eq(lruEntries.length, 10);
    a.eq(lru.size, 0);
    lru.close();

    globalThis.Date = OrigDate;
    const tbl = new M.Table();
    for (let i = 0; i < 10; i++) tbl.put('r', `c${i}`, new OrigDate(1700000000000 + i * 1000));
    fired = 0;
    globalThis.Date = function (ms) {
      if (!fired++) tbl.clear();
      return new OrigDate(ms);
    };
    const cells = tbl.cells();
    a.eq(cells.length, 10);
    a.eq(tbl.size, 0);
    tbl.close();

    globalThis.Date = OrigDate;
    const mm = new M.Multimap();
    for (let i = 0; i < 10; i++) mm.put('k', new OrigDate(1700000000000 + i * 1000));
    fired = 0;
    globalThis.Date = function (ms) {
      if (!fired++) mm.delete('k');
      return new OrigDate(ms);
    };
    const vals = mm.get('k');
    a.eq(vals.length, 10);
    a.eq(mm.size, 0);
    mm.close();
  } finally {
    globalThis.Date = OrigDate;
  }
});

// 9. P10 Fail-Closed Disk Corruption Matrix (idx.mds + slab 64B headers)
t.test('9. P10 fail-closed corruption on idx.mds and data headers across all 6 classes', async (a) => {
  const cases = [
    {
      name: 'LRU',
      create: (p) => { const x = new LRU({ path: p, capacity: 64 }); x.put('a', '1'); return x; },
      open: (p) => LRU.open({ path: p }),
    },
    {
      name: 'Table',
      create: (p) => { const x = new Table({ path: p }); x.put('r', 'c', 'v'); return x; },
      open: (p) => Table.open({ path: p }),
    },
    {
      name: 'BiMap',
      create: (p) => { const x = new BiMap({ path: p }); x.set('k', 'v'); return x; },
      open: (p) => BiMap.open({ path: p }),
    },
    {
      name: 'Multiset',
      create: (p) => { const x = new Multiset({ path: p }); x.add('k', 3); return x; },
      open: (p) => Multiset.open({ path: p }),
    },
    {
      name: 'Multimap',
      create: (p) => { const x = new Multimap({ path: p }); x.put('k', 'v'); return x; },
      open: (p) => Multimap.open({ path: p }),
    },
    {
      name: 'ConsistentHash',
      create: (p) => { const x = new ConsistentHash({ path: p, replicas: 16 }); x.addNode('n1', 1); return x; },
      open: (p) => ConsistentHash.open({ path: p }),
    },
  ];

  for (const c of cases) {
    // Corrupt idx.mds magic (first 4 bytes)
    const p1 = mkDir(`corrupt_idx_${c.name}`);
    const s1 = c.create(p1);
    await s1.persist({ full: false });
    s1.close();
    const idxPath = new Path(`${p1}/idx.mds`);
    const ib = new Uint8Array(F.readBytes(idxPath));
    ib[0] ^= 0xFF;
    F.writeFile(idxPath, ib);
    a.throws(() => c.open(p1), /corrupt/i, `${c.name}: corrupted idx.mds must fail closed`);

    // Corrupt s00000000.part header (64B mds_dpart_hdr_t magic)
    const p2 = mkDir(`corrupt_slab_${c.name}`);
    const s2 = c.create(p2);
    await s2.persist({ full: false });
    s2.close();
    const slabPath = new Path(`${p2}/s00000000.part`);
    const sb = new Uint8Array(F.readBytes(slabPath));
    sb[0] ^= 0xFF;
    F.writeFile(slabPath, sb);
    a.throws(() => c.open(p2), /corrupt/i, `${c.name}: corrupted slab header must fail closed`);
  }
});

// 10. Strict pure-JSON options validation + prototype pollution + adversarial regressions
t.test('10. Strict pure-JSON options, Object.prototype isolation, Multiset overflow & adversarial regressions', async (a) => {
  a.throws(() => new LRU(10));
  a.throws(() => new LRU({ capacity: 10 }, {}));
  a.throws(() => new LRU(() => {}));
  a.throws(() => new LRU({ capacity: 10, readOnly: true }));
  a.throws(() => new LRU({ capacity: 10, bogus: 1 }));
  a.throws(() => new LRU({ capacity: 10, allowStale: 'yes' }));
  a.throws(() => new LRU({ capacity: 10, updateAgeOnGet: 1 }));
  a.throws(() => new Table({}, {}));
  a.throws(() => new Table(() => {}));
  a.throws(() => new Table({ readOnly: true }));
  a.throws(() => new BiMap({}, {}));
  a.throws(() => new BiMap(() => {}));
  a.throws(() => new Multiset({}, {}));
  a.throws(() => new Multiset(() => {}));
  a.throws(() => new Multimap({}, {}));
  a.throws(() => new Multimap(() => {}));
  a.throws(() => new ConsistentHash(10));
  a.throws(() => new ConsistentHash(() => {}));
  a.throws(() => new ConsistentHash({ replicas: 10 }, {}));
  a.throws(() => new ConsistentHash({ readOnly: true }));

  // LRU.set unknown key rejection
  const lruSet = new M.LRU({ capacity: 8 });
  a.throws(() => lruSet.set('k', 'v', { bogus: 1 }));
  lruSet.close();

  // Object.prototype pollution MUST NOT leak into options parsing
  Object.prototype.maxSize = 1;
  Object.prototype.ttlMs = 10;
  Object.prototype.allowStale = true;
  Object.prototype.replicas = 99;
  Object.prototype.readOnly = true;
  try {
    const l = new LRU({ capacity: 16 });
    a.eq(l.maxSize, 0);
    l.put('k', 'v');
    a.eq(l.getRemainingTTL('k'), Infinity);
    l.close();
    const ch = new ConsistentHash({});
    a.eq(ch.replicas, 160);
    ch.close();
  } finally {
    delete Object.prototype.maxSize;
    delete Object.prototype.ttlMs;
    delete Object.prototype.allowStale;
    delete Object.prototype.replicas;
    delete Object.prototype.readOnly;
  }

  // Multiset overflow/saturation MUST throw RangeError before mutating & never self-brick reopen!
  const dMs = mkDir('ms_overflow');
  const ms = new Multiset({ path: dMs });
  a.throws(() => ms.add('a', 1e30), RangeError);
  a.throws(() => ms.setCount('a', 1e30), RangeError);
  for (let i = 0; i < 2048; i++) ms.setCount(`k${i}`, Number.MAX_SAFE_INTEGER);
  a.throws(() => ms.setCount('overflow_key', Number.MAX_SAFE_INTEGER), RangeError);
  a.throws(() => ms.add('overflow_key', Number.MAX_SAFE_INTEGER), RangeError);
  ms.setCount('survivor', 100);
  for (let i = 0; i < 2048; i++) a.eq(ms.delete(`k${i}`), true);
  a.eq(ms.size, 1);
  a.eq(ms.totalSize, 100);
  await ms.persist({ full: false });
  a.eq(await ms.verify(), true);
  ms.close();
  const msRe = Multiset.open({ path: dMs, readOnly: true });
  a.eq(msRe.size, 1);
  a.eq(msRe.totalSize, 100);
  a.eq(msRe.count('survivor'), 100);
  msRe.close();

  // Embedded NULs, Table concatenation ambiguity & >64KiB chunked values
  const dTbl = mkDir('tbl_edge');
  const tbl = new Table({ path: dTbl, partitionSize: 65536 });
  const big70k = 'Z'.repeat(70000);
  tbl.put('a', 'bc', 'v1');
  tbl.put('ab', 'c', 'v2');
  tbl.put('a\0b', 'c\0d', big70k);
  tbl.put('a\0c', 'c\0d', 'other');
  a.eq(tbl.get('a', 'bc'), 'v1');
  a.eq(tbl.get('ab', 'c'), 'v2');
  a.eq(tbl.get('a\0b', 'c\0d'), big70k);
  a.eq(tbl.get('a\0c', 'c\0d'), 'other');
  await tbl.compact();
  await tbl.persist({ full: false });
  a.eq(await tbl.verify(), true);
  tbl.close();
  // Cross-class type confusion open must fail closed
  a.throws(() => LRU.open({ path: dTbl }));
  a.throws(() => BiMap.open({ path: dTbl }));

  // Multimap.entries() globalThis.Date re-entrant delete+put must NOT corrupt remaining chains
  const OrigDate = globalThis.Date;
  const mmR = new M.Multimap();
  mmR.put('a', new OrigDate(1700000001000));
  mmR.put('b', new OrigDate(1700000002000));
  mmR.put('b', new OrigDate(1700000003000));
  let hit = 0;
  try {
    globalThis.Date = function (ms) {
      if (!hit++) {
        mmR.delete('b');
        mmR.put('c', 'hijacked');
      }
      return new OrigDate(ms);
    };
    const ents = mmR.entries();
    a.eq(ents.length, 3);
  } finally {
    globalThis.Date = OrigDate;
    mmR.close();
  }

  // ConsistentHash >1024 nodes (heap bitset path in getN) + size === 0 / 1 + concurrent async ops
  const dCh = mkDir('ch_large');
  const chBig = new ConsistentHash({ path: dCh, replicas: 2, seed: 7 });
  a.eq(chBig.get('empty'), undefined);
  a.eq(chBig.getN('empty', 3).length, 0);
  for (let i = 0; i < 1100; i++) chBig.addNode(`n${i}`, 1);
  const top50 = chBig.getN('probe', 50);
  a.eq(top50.length, 50);
  a.eq(new Set(top50).size, 50);
  const [okV, manyR] = await Promise.all([
    chBig.verify(),
    chBig.getMany(['k1', 'k2', 'k3']),
    chBig.persist({ full: false }),
    chBig.evictCold(),
  ]);
  a.eq(okV, true);
  a.eq(manyR.length, 3);
  chBig.close();

  // Multimap >32 node partitions (hits indirect list_dir_pid) + removeAt drain to 0 + compact + reopen
  const dMm = mkDir('mm_indir');
  const mmInd = new Multimap({ path: dMm, partitionSize: 65536 });
  for (let i = 0; i < 66000; i++) mmInd.put(`k${i & 511}`, i);
  a.eq(mmInd.size, 66000);
  for (let k = 64; k < 512; k++) mmInd.delete(`k${k}`);
  await mmInd.compact();
  await mmInd.persist({ full: false });
  a.eq(await mmInd.verify(), true);
  mmInd.close();
  const mmIndRo = Multimap.open({ path: dMm, readOnly: true });
  a.eq(mmIndRo.keyCount, 64);
  a.eq(mmIndRo.get('k0').length, mmIndRo.count('k0'));
  mmIndRo.close();
});

await t.run();
