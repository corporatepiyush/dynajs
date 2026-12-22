// covers: contract dyna:mmapds.* -- Wave 6 standalone RStarTree, KDTree, BKDTree, Graph, CSRGraph
// Tests: multi-dim RStarTree SoA + Hilbert/Morton compact reclaim, KDTree meta-resident split tree + knnMany,
// BKDTree tight leaf bbox + f64/i64/ip/latlon, Graph inline-3 + 64-bit bloom + 8-edge chunk compact,
// CSRGraph unit-weight fast path + algorithms, concurrency, prototype pollution, pure-JSON & P10 corruption.
import { suite } from '../lib/kit.js';
import * as rawMmapds from 'dyna:mmapds';
import * as F from 'dyna:file';
import { initMmapdsMode } from './mode_helper.js';

const { RStarTree, KDTree, BKDTree, Graph, CSRGraph } = rawMmapds;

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

function arrEq(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) {
    if (a[i] !== b[i]) return false;
  }
  return true;
}

const { mmapds: MMode, mode, cleanup } = await initMmapdsMode(rawMmapds, 'wave6_spatial_graph');
const t = suite(`mmapds-wave6-spatial-graph-parametric (${mode})`);
const tmp = F.makeTempDir(`dyna-w6-${mode}-`);
let seq = 0;
const mkDir = (tag) => new F.Path(`${tmp}/${tag}_${seq++}`);

  // 1. RStarTree: 1D/2D/4D/8D differential oracle, Hilbert/Morton compact, space reclaim, extreme coords
  t.test('1. RStarTree: multi-dim differential oracle, remove/reinsert, Hilbert compact reclaim, extreme coords', async (a) => {
    const rng = makeRng(0x60001);
    for (const dims of [1, 2, 4, 8]) {
      const dir = mkDir(`rstar_d${dims}`);
      const rs = new MMode.RStarTree({ path: dir, dims, partitionSize: 65536, metaPartitionSize: 16384 });
      a.eq(rs.dims, dims);
      a.eq(rs.size, 0);
      a.eq(rs.height, 1);

      // Empty tree search / nearest / remove / compact
      a.eq((await rs.search(new Array(dims).fill(0), new Array(dims).fill(10))).length, 0);
      a.eq((await rs.nearest(new Array(dims).fill(0), 5)).length, 0);
      a.eq(rs.remove(new Array(dims).fill(0), new Array(dims).fill(1), 1), false);
      await rs.compact();
      a.eq(rs.size, 0);

      // Build reference items (mix of clusters, uniform boxes, point boxes, and duplicate boxes with distinct IDs)
      const N = dims === 2 ? 4000 : 320;
      const ref = [];
      for (let i = 0; i < N; i++) {
        const lo = new Array(dims);
        const hi = new Array(dims);
        if (i === 5 || i === 6) {
          // Exact duplicate boxes with distinct IDs
          for (let d = 0; d < dims; d++) {
            lo[d] = 42.5;
            hi[d] = 42.5;
          }
        } else {
          for (let d = 0; d < dims; d++) {
            const x = ((rng() % 10000) / 10.0) - 500.0;
            const w = (i % 7 === 0) ? 0.0 : ((rng() % 50) / 2.0);
            lo[d] = x;
            hi[d] = x + w;
          }
        }
        rs.insert(lo, hi, i + 100);
        ref.push({ lo, hi, id: i + 100, alive: true });
      }
      a.eq(rs.size, N);
      a.ok(rs.height >= 2, `d=${dims} grew beyond height 1`);

      const oracleSearch = (qlo, qhi) => {
        const out = [];
        for (const it of ref) {
          if (!it.alive) continue;
          let hit = true;
          for (let d = 0; d < dims; d++) {
            if (it.hi[d] < qlo[d] || qhi[d] < it.lo[d]) {
              hit = false;
              break;
            }
          }
          if (hit) out.push(it.id);
        }
        out.sort((x, y) => x - y);
        return out;
      };

      const boxMinDist = (it, pt) => {
        let s = 0;
        for (let d = 0; d < dims; d++) {
          let c = 0;
          if (pt[d] < it.lo[d]) c = it.lo[d] - pt[d];
          else if (pt[d] > it.hi[d]) c = pt[d] - it.hi[d];
          s += c * c;
        }
        return Math.sqrt(s);
      };

      const checkQueries = async (tag) => {
        // Out-of-bounds global root MBR miss fast path
        const miss = await rs.search(new Array(dims).fill(9000), new Array(dims).fill(9010));
        a.eq(miss.length, 0, `${tag} global miss`);

        for (let q = 0; q < 20; q++) {
          const qlo = new Array(dims);
          const qhi = new Array(dims);
          for (let d = 0; d < dims; d++) {
            const c = ((rng() % 10000) / 10.0) - 500.0;
            qlo[d] = c;
            qhi[d] = c + (dims <= 2 ? 120.0 : 350.0);
          }
          const got = [...(await rs.search(qlo, qhi))].sort((x, y) => x - y);
          const exp = oracleSearch(qlo, qhi);
          a.ok(arrEq(got, exp), `${tag} search d=${dims} q=${q} got=${got.length} exp=${exp.length}`);
        }
        for (let q = 0; q < 10; q++) {
          const pt = new Array(dims);
          for (let d = 0; d < dims; d++) pt[d] = ((rng() % 10000) / 10.0) - 500.0;
          const k = 7;
          const got = await rs.nearest(pt, k);
          const alive = ref.filter((it) => it.alive).map((it) => ({ id: it.id, d: boxMinDist(it, pt) }));
          alive.sort((x, y) => x.d - y.d);
          const expK = Math.min(k, alive.length);
          a.eq(got.length, expK, `${tag} nearest count`);
          for (let i = 0; i < expK; i++) {
            a.ok(Math.abs(got[i].distance - alive[i].d) <= 1e-9 * (1 + alive[i].d), `${tag} nearest dist[${i}]`);
          }
        }
      };

      await checkQueries(`pre_rm_d${dims}`);

      // Record disk footprint on 2D before deleting 60% and running Hilbert compact
      if (dims === 2 && rs.mmapStats().isDisk) {
        await rs.persist({ full: false });
      }
      const beforeParts = rs.mmapStats().liveParts;
      const beforeDisk = rs.mmapStats().diskBytes;

      // Remove 60% of entries (including one of the duplicate boxes!)
      let removed = 0;
      for (let i = 0; i < N; i++) {
        if (i === 5 || i % 5 < 3) {
          const ok = rs.remove(ref[i].lo, ref[i].hi, ref[i].id);
          a.eq(ok, true, `remove ${i}`);
          a.eq(rs.remove(ref[i].lo, ref[i].hi, ref[i].id), false, `double remove ${i}`);
          ref[i].alive = false;
          removed++;
        }
      }
      a.eq(rs.size, N - removed);
      await checkQueries(`post_rm_d${dims}`);

      // Hilbert / Morton bulk-load compact!
      await rs.compact();
      a.eq(rs.size, N - removed);
      await checkQueries(`post_compact_d${dims}`);

      // Re-insert new items AFTER compact to verify mutable post-compact invariants
      for (let i = 0; i < 60; i++) {
        const lo = new Array(dims).fill(i * 3.0);
        const hi = new Array(dims).fill(i * 3.0 + 5.0);
        rs.insert(lo, hi, 900000 + i);
        ref.push({ lo, hi, id: 900000 + i, alive: true });
      }
      a.eq(rs.size, N - removed + 60);
      await checkQueries(`post_reins_d${dims}`);

      await rs.persist({ full: true });
      a.eq(await rs.verify(), true, `verify d=${dims}`);
      const afterParts = rs.mmapStats().liveParts;
      const afterDisk = rs.mmapStats().diskBytes;
      if (dims === 2 && rs.mmapStats().isDisk) {
        a.ok(afterParts <= Math.ceil(beforeParts * 0.7), `2D compact reclaimed parts: ${beforeParts} -> ${afterParts}`);
        a.ok(afterDisk < beforeDisk * 0.72, `2D compact reclaimed disk: ${beforeDisk} -> ${afterDisk}`);
      }
      const isDisk = rs.mmapStats().isDisk;
      rs.close();

      if (isDisk) {
        const ro = RStarTree.open({ path: dir, readOnly: true });
        a.eq(ro.size, N - removed + 60);
        a.eq(ro.dims, dims);
        const got = [...(await ro.search(new Array(dims).fill(0), new Array(dims).fill(50)))].sort((x, y) => x - y);
        const exp = oracleSearch(new Array(dims).fill(0), new Array(dims).fill(50));
        a.ok(arrEq(got, exp), `reopen ro search d=${dims}`);
        a.throws(() => ro.insert(new Array(dims).fill(0), new Array(dims).fill(1), 1));
        ro.close();
      }
    }

    // Extreme coordinate magnitudes (1e200, 1e-200) & height-1 mirror-only tree & drain-to-empty + compact
    const ext = new MMode.RStarTree({ path: mkDir('rstar_ext'), dims: 2, partitionSize: 65536 });
    ext.insert([1e200, 1e200], [1e200, 1e200], 1);
    ext.insert([2e200, 2e200], [2e200, 2e200], 2);
    ext.insert([1e-200, 1e-200], [2e-200, 2e-200], 3);
    a.eq(ext.height, 1);
    const nr1 = await ext.nearest([1e200, 1e200], 3);
    a.eq(nr1.length, 3);
    a.eq(nr1[0].id, 1);
    a.eq(nr1[0].distance, 0);
    a.ok(Number.isFinite(nr1[1].distance), 'overflow-safe 1e200 mindist');
    a.eq(ext.remove([1e200, 1e200], [1e200, 1e200], 1), true);
    a.eq(ext.remove([2e200, 2e200], [2e200, 2e200], 2), true);
    a.eq(ext.remove([1e-200, 1e-200], [2e-200, 2e-200], 3), true);
    a.eq(ext.size, 0);
    await ext.compact();
    ext.insert([1, 2], [3, 4], 99);
    a.eq((await ext.search([0, 0], [5, 5]))[0], 99);
    ext.close();
  });

  // 2. KDTree: multi-dim differential oracle, ties, duplicate points, extreme coords, knnMany, persist/reopen
  t.test('2. KDTree: differential oracle across dims/scales, ties, duplicates, extreme coords, knnMany', async (a) => {
    const rng = makeRng(0x60002);

    // Empty + 1-point + 16-point + 17-point boundary + duplicate points (spread == 0)
    const empty = new MMode.KDTree({ path: mkDir('kd_empty'), points: new Float64Array(0), dims: 3 });
    a.eq(empty.size, 0);
    a.eq(empty.nearest([1, 2, 3]), -1);
    a.eq((await empty.knn([1, 2, 3], 5)).indices.length, 0);
    a.eq((await empty.radius([1, 2, 3], 10)).indices.length, 0);
    a.eq((await empty.box([0, 0, 0], [1, 1, 1])).length, 0);
    a.eq(empty.point(0), undefined);
    empty.close();

    // All identical points (exercises spread <= 0 leaf shortcut!)
    const dupPts = new Float64Array(40 * 2).fill(7.5);
    const dupKd = new MMode.KDTree({ path: mkDir('kd_dup'), points: dupPts, dims: 2 });
    a.eq(dupKd.size, 40);
    a.eq(dupKd.nearest([7.5, 7.5]), 0); // lowest index tie-break!
    const dk = await dupKd.knn([7.5, 7.5], 5);
    a.ok(arrEq([...dk.indices], [0, 1, 2, 3, 4]), 'duplicate tie-break ascending idx');
    dupKd.close();

    // Extreme magnitudes (1e200 & 1e-200) -> exercises overflow/underflow L2 fallback!
    const extPts = new Float64Array([
      1e200, 1e200,
      1.5e200, 1.5e200,
      1e-200, 1e-200,
      2e-200, 2e-200,
    ]);
    const extKd = new MMode.KDTree({ path: mkDir('kd_ext'), points: extPts, dims: 2 });
    a.eq(extKd.nearest([1.4e200, 1.4e200]), 1);
    a.eq(extKd.nearest([1.9e-200, 1.9e-200]), 3);
    const er = await extKd.knn([1.9e-200, 1.9e-200], 2);
    a.eq(er.indices[0], 3);
    a.ok(er.distances[0] > 0 && er.distances[0] < 1e-199, 'underflow-safe 1e-200 distance');
    extKd.close();

    // Main multi-partition 3D + 16D differential oracle
    for (const [dims, N] of [[3, 6000], [16, 400]]) {
      const pts = new Float64Array(N * dims);
      for (let i = 0; i < N * dims; i++) pts[i] = ((rng() / 4294967296) - 0.5) * 200.0;
      const dir = mkDir(`kd_d${dims}`);
      const kd = new MMode.KDTree({ path: dir, points: pts, dims, partitionSize: 65536, metaPartitionSize: 16384 });
      a.eq(kd.size, N);
      a.eq(kd.dims, dims);

      // Verify point() round-trip
      for (let i = 0; i < 40; i++) {
        const idx = rng() % N;
        const p = kd.point(idx);
        a.eq(p.length, dims);
        for (let d = 0; d < dims; d++) a.eq(p[d], pts[idx * dims + d]);
      }

      const l2 = (i, q) => {
        let s = 0;
        for (let d = 0; d < dims; d++) {
          const df = pts[i * dims + d] - q[d];
          s += df * df;
        }
        return Math.sqrt(s);
      };

      const nq = 25;
      const queries = new Float64Array(nq * dims);
      for (let i = 0; i < queries.length; i++) queries[i] = ((rng() / 4294967296) - 0.5) * 200.0;

      // Verify nearest + knnMany vs brute force
      const k = 11;
      const km = await kd.knnMany(queries, k);
      a.eq(km.indices.length, nq * k);
      for (let q = 0; q < nq; q++) {
        const qv = queries.subarray(q * dims, (q + 1) * dims);
        const all = new Array(N);
        for (let i = 0; i < N; i++) all[i] = { idx: i, d: l2(i, qv) };
        all.sort((x, y) => (x.d !== y.d ? x.d - y.d : x.idx - y.idx));
        a.eq(kd.nearest(qv), all[0].idx, `nearest d=${dims} q=${q}`);
        for (let j = 0; j < k; j++) {
          a.eq(km.indices[q * k + j], all[j].idx, `knnMany idx d=${dims} q=${q} j=${j}`);
          a.ok(Math.abs(km.distances[q * k + j] - all[j].d) <= 1e-10 * (1 + all[j].d));
        }
      }

      // Verify radius & box vs brute force
      for (let q = 0; q < 8; q++) {
        const qv = queries.subarray(q * dims, (q + 1) * dims);
        const rad = dims === 3 ? 35.0 : 180.0;
        const gotR = await kd.radius(qv, rad);
        const expR = [];
        for (let i = 0; i < N; i++) {
          const d = l2(i, qv);
          if (d <= rad) expR.push({ idx: i, d });
        }
        expR.sort((x, y) => (x.d !== y.d ? x.d - y.d : x.idx - y.idx));
        a.eq(gotR.indices.length, expR.length, `radius len d=${dims} q=${q}`);
        for (let j = 0; j < expR.length; j++) a.eq(gotR.indices[j], expR[j].idx);

        const lo = new Float64Array(dims);
        const hi = new Float64Array(dims);
        for (let d = 0; d < dims; d++) {
          lo[d] = qv[d] - (dims === 3 ? 25 : 80);
          hi[d] = qv[d] + (dims === 3 ? 25 : 80);
        }
        const gotB = [...(await kd.box(lo, hi))];
        const expB = [];
        for (let i = 0; i < N; i++) {
          let ok = true;
          for (let d = 0; d < dims; d++) {
            const v = pts[i * dims + d];
            if (v < lo[d] || v > hi[d]) {
              ok = false;
              break;
            }
          }
          if (ok) expB.push(i);
        }
        a.ok(arrEq(gotB, expB), `box d=${dims} q=${q}`);
      }

      await kd.persist({ full: true });
      a.eq(await kd.verify(), true);
      const isDisk = kd.mmapStats().isDisk;
      kd.close();

      if (isDisk) {
        const ro = KDTree.open({ path: dir, readOnly: true });
        a.eq(ro.size, N);
        a.eq(ro.nearest(queries.subarray(0, dims)), km.indices[0]);
        ro.close();
      }
    }
  });

  // 3. BKDTree: f64 / i64 / ip (v4+v6) / latlon (antimeridian + polar) + tight leaf bbox + duplicate docIds
  t.test('3. BKDTree: all 4 types differential oracle, duplicate docIds, tight leaf bbox, CIDR v4/v6, geo', async (a) => {
    const rng = makeRng(0x60003);

    // 3a. Clustered 2D f64 with duplicate docIds & small leafSize (exercises tight leaf bbox INSIDE & OUTSIDE!)
    const N = 8000;
    const vals = new Float64Array(N * 2);
    const docs = new Uint32Array(N);
    for (let i = 0; i < N; i++) {
      // 4 separated clusters with huge empty gaps between them
      const cl = i & 3;
      const bx = cl * 1000.0;
      const by = ((cl & 1) * 1000.0);
      vals[i * 2] = bx + (rng() % 10000) / 100.0;
      vals[i * 2 + 1] = by + (rng() % 10000) / 100.0;
      docs[i] = i >> 1; // intentional duplicate docIds (every doc appears twice!)
    }
    const dirF = mkDir('bkd_f64');
    const bf = new MMode.BKDTree({ path: dirF, values: vals, dims: 2, type: 'f64', docIds: docs, leafSize: 32, partitionSize: 65536 });
    a.eq(bf.size, N);
    a.eq(bf.dims, 2);
    a.eq(bf.type, 'f64');
    a.eq(bf.leafSize, 32);

    const boxes = [
      [[0, 0], [100, 100]],           // covers cluster 0 completely -> tight leaf INSIDE!
      [[400, 400], [600, 600]],       // completely inside empty gap -> tight leaf OUTSIDE!
      [[1020, 1020], [1080, 1080]],   // partial cluster 1 -> CROSSES + INSIDE + OUTSIDE!
      [[-50, -50], [4000, 2000]],     // everything
      [[50, 50], [40, 60]],           // inverted lo > hi -> 0
    ];
    for (const [lo, hi] of boxes) {
      const got = [...(await bf.range(lo, hi))];
      const gotCnt = await bf.rangeCount(lo, hi);
      const docSet = new Set();
      let rawCnt = 0;
      for (let i = 0; i < N; i++) {
        const x = vals[i * 2];
        const y = vals[i * 2 + 1];
        if (x >= lo[0] && x <= hi[0] && y >= lo[1] && y <= hi[1]) {
          rawCnt++;
          docSet.add(docs[i]);
        }
      }
      const exp = [...docSet].sort((x, y) => x - y);
      a.eq(gotCnt, rawCnt, `bkd f64 rangeCount ${JSON.stringify(lo)}`);
      a.ok(arrEq(got, exp), `bkd f64 range ${JSON.stringify(lo)}`);
    }
    await bf.persist({ full: true });
    a.eq(await bf.verify(), true);
    const isDisk = bf.mmapStats().isDisk;
    bf.close();
    if (isDisk) {
      const ro = BKDTree.open({ path: dirF, readOnly: true });
      a.eq(await ro.rangeCount([0, 0], [100, 100]), await (async () => {
        let c = 0;
        for (let i = 0; i < N; i++) if (vals[i * 2] <= 100 && vals[i * 2 + 1] <= 100) c++;
        return c;
      })());
      ro.close();
    }

    // 3b. i64 with BigInt64Array including INT64_MIN & INT64_MAX
    const i64 = new BigInt64Array([-9223372036854775808n, -1000n, -1n, 0n, 1n, 1000n, 9223372036854775807n]);
    const bi = new MMode.BKDTree({ path: mkDir('bkd_i64'), values: i64, type: 'i64', leafSize: 2 });
    a.ok(arrEq([...(await bi.range(-1000n, 1000n))], [1, 2, 3, 4, 5]));
    a.eq(await bi.rangeCount(-9223372036854775808n, 9223372036854775807n), 7);
    bi.close();

    // 3c. IPv4 + IPv6 CIDR (exercises 16B bpd comparisons!)
    const ips = [
      '10.0.0.1', '10.0.1.255', '10.1.0.1', '192.168.1.5',
      '2001:db8::1', '2001:db8:abcd::42', '2001:db9::1', '::1',
    ];
    const bip = new MMode.BKDTree({ path: mkDir('bkd_ip'), values: ips, type: 'ip', leafSize: 2 });
    a.ok(arrEq([...(await bip.cidr('10.0.0.0/16'))], [0, 1]));
    a.ok(arrEq([...(await bip.cidr('10.0.0.0/8'))], [0, 1, 2]));
    a.ok(arrEq([...(await bip.cidr('2001:db8::/32'))], [4, 5]));
    a.ok(arrEq([...(await bip.cidr('::1/128'))], [7]));
    a.ok(arrEq([...(await bip.cidr('::/0'))], [0, 1, 2, 3, 4, 5, 6, 7]));
    bip.close();

    // 3d. latlon geo box (including antimeridian wrap!) & distance (including polar cap!)
    const ll = [
      [37.7749, -122.4194],  // 0: SF
      [37.8044, -122.2712],  // 1: Oakland (~13km from SF)
      [10.0, 179.5],         // 2: west of antimeridian
      [10.0, -179.5],        // 3: east of antimeridian
      [89.5, 0.0],           // 4: near North Pole
      [89.5, 180.0],         // 5: opposite lon near North Pole
    ];
    const bgeo = new MMode.BKDTree({ path: mkDir('bkd_geo'), values: ll, type: 'latlon', leafSize: 2 });
    a.ok(arrEq([...(await bgeo.box(5, 15, 178, -178))], [2, 3]), 'antimeridian wrap box');
    a.ok(arrEq([...(await bgeo.distance(37.7749, -122.4194, 20000))], [0, 1]), 'SF 20km radius');
    a.ok(arrEq([...(await bgeo.distance(90.0, 0.0, 100000))], [4, 5]), 'North Pole cap');
    bgeo.close();
  });

  // 4. Graph: inline-4 + 32-edge chunks + compact() + all analytics + 64 MiB demand-paging
  t.test('4. Graph: inline-4/chunk-32 boundaries, compact(), all analytics, 64 MiB demand-paging', async (a) => {
    const dir = mkDir('graph_main');
    const g = new MMode.Graph({ path: dir, directed: true, weighted: true, partitionSize: 65536, metaPartitionSize: 16384 });
    const V = 200;
    for (let i = 0; i < V; i++) a.eq(g.addNode(), i);

    const refAdj = Array.from({ length: V }, () => []);
    const addBoth = (u, v, w, type = 0) => {
      g.addEdge(u, v, w, type);
      refAdj[u].push({ v, w, type });
    };

    // Exact boundary degrees:
    // node 0: deg 0
    // node 1: deg 4 (exact inline cap!)
    for (let k = 0; k < 4; k++) addBoth(1, 10 + k, 1.5 + k, k);
    // node 2: deg 5 (exact 4->5 chunk transition!)
    for (let k = 0; k < 5; k++) addBoth(2, 20 + k, 2.0 + k, k & 3);
    // node 3: deg 36 (4 inline + 32 full chunk 1!)
    for (let k = 0; k < 36; k++) addBoth(3, 30 + k, 1.0 + (k % 5), k & 7);
    // node 4: deg 37 (4 inline + 32 chunk 1 + 1 chunk 2!)
    for (let k = 0; k < 37; k++) addBoth(4, 40 + k, 3.0, k & 7);
    // Interleave edges across hubs 5..15 so chunks are fragmented across multiple allocations before compact!
    for (let r = 0; r < 90; r++) {
      for (let h = 5; h <= 15; h++) {
        addBoth(h, (h * 7 + r) % V, 1.0 + (r % 9), r & 3);
      }
    }
    // Add chain + parallel edges + self-loop for bridges/articulation/shortestPath/SCC tests
    addBoth(100, 101, 2.0, 1);
    addBoth(101, 102, 3.0, 1);
    addBoth(102, 103, 4.0, 1);
    addBoth(102, 103, 5.0, 2); // parallel edge -> (102,103) is NOT a bridge!
    addBoth(101, 101, 1.0, 0); // self-loop!

    const checkGraph = async (tag) => {
      a.eq(g.nodeCount, V, `${tag} nodeCount`);
      for (let u = 0; u < 20; u++) {
        const got = [...g.neighbors(u)];
        const exp = refAdj[u].map((e) => e.v);
        a.ok(arrEq(got, exp), `${tag} neighbors(${u}) exact order`);
        for (const e of refAdj[u]) a.eq(g.hasEdge(u, e.v), true, `${tag} hasEdge hit`);
        a.eq(g.hasEdge(u, 199), refAdj[u].some((e) => e.v === 199), `${tag} hasEdge miss`);
      }
      const sp = await g.shortestPath(100, 103);
      a.eq(sp.dist, 9.0, `${tag} shortestPath dist`);
      a.ok(arrEq([...sp.path], [100, 101, 102, 103]), `${tag} shortestPath`);
      // Type-filtered BFS (only type 1 => mask 2)
      const bfsT1 = [...(await g.bfs(100, { types: 1 << 1 }))];
      a.ok(arrEq(bfsT1, [100, 101, 102, 103]), `${tag} typed bfs`);
      // Bridges: (100,101) & (101,102) are bridges, (102,103) is NOT (parallel edge!)
      const br = [...(await g.bridges())];
      let has102_103 = false;
      for (let i = 0; i < br.length; i += 2) {
        if ((br[i] === 102 && br[i + 1] === 103) || (br[i] === 103 && br[i + 1] === 102)) has102_103 = true;
      }
      a.eq(has102_103, false, `${tag} parallel edge not bridge`);
      const csr = g.exportCSR();
      a.eq(csr.offsets.length, V + 1);
      a.eq(csr.directed, true);
      const pr = await g.pageRank({ damping: 0.85, maxIterations: 20 });
      a.eq(pr.length, V);
      const scc = await g.stronglyConnectedComponents();
      a.ok(scc.count >= 1);
      const lv = await g.louvain({ seed: 42 });
      a.eq(lv.communities.length, V);
    };

    await checkGraph('pre_compact');
    await g.compact();
    await checkGraph('post_compact');

    // Add more edges AFTER compact to ensure head/tail chunk pointers remain valid
    addBoth(5, 199, 7.5, 3);
    a.eq(g.hasEdge(5, 199), true);
    await g.persist({ full: true });
    a.eq(await g.verify(), true);
    const isDisk = g.mmapStats().isDisk;
    g.close();

    if (isDisk) {
      const ro = Graph.open({ path: dir, readOnly: true });
      a.eq(ro.nodeCount, V);
      a.eq(ro.hasEdge(5, 199), true);
      a.eq(ro.hasEdge(1, 13), true);
      a.eq(ro.hasEdge(4, 76), true);
      a.throws(() => ro.addNode());
      ro.close();
    }

    // 64 MiB partitionSize demand-paging check (must NOT fault/zero 64 MiB!)
    const bigG = new MMode.Graph({ path: mkDir('graph_64m'), partitionSize: 64 * 1024 * 1024, metaPartitionSize: 16384 });
    bigG.addEdge(0, 1, 1.0);
    bigG.addEdge(1, 2, 1.0);
    await bigG.persist({ full: false });
    a.eq(bigG.hasEdge(0, 1), true);
    bigG.close();
  });

  // 5. CSRGraph: unit-weight zero-w-part optimization + weighted + negative-weight reject + multi-part algorithms
  t.test('5. CSRGraph: unit-weight fast path, weighted multi-part BFS/Dijkstra/PageRank/CC, neg reject', async (a) => {
    const rng = makeRng(0x60005);
    const V = 20000; // exceeds 1 row partition (16368 u32s/64K part) -> forces multi-part row/col/w!
    const unitEdges = [];
    const weightedEdges = [];
    for (let i = 0; i < V - 1; i++) {
      unitEdges.push([i, i + 1]);
      weightedEdges.push([i, i + 1, 1.0 + (i % 5) * 0.5]);
    }
    for (let i = 0; i < 15000; i++) {
      const u = rng() % V;
      const v = rng() % V;
      unitEdges.push([u, v, 1.0]);
      weightedEdges.push([u, v, 2.0 + (i % 7)]);
    }

    const dirU = mkDir('csr_unit');
    const cu = new MMode.CSRGraph({ path: dirU, nodes: V, edges: unitEdges, directed: true, partitionSize: 65536 });
    const dirW = mkDir('csr_weighted');
    const cw = new MMode.CSRGraph({ path: dirW, nodes: V, edges: weightedEdges, directed: true, partitionSize: 65536 });

    // Unit-weight CSR allocates ZERO weight partitions!
    a.ok(cu.mmapStats().liveParts < cw.mmapStats().liveParts,
      `unit-weight skips w_parts (${cu.mmapStats().liveParts} < ${cw.mmapStats().liveParts})`);
    a.eq(cu.nodes, V);
    a.eq(cu.edgeCount, unitEdges.length);

    // Check cross-partition boundary vertices (around 16367, 16368)
    for (const v of [0, 1, 16367, 16368, V - 1]) {
      const deg = cu.degree(v);
      const nbrs = cu.neighbors(v);
      const ws = cu.weights(v);
      a.eq(nbrs.length, deg);
      a.eq(ws.length, deg);
      for (let i = 0; i < ws.length; i++) a.eq(ws[i], 1.0);
    }

    const bfsU = await cu.bfs(0);
    const dijU = await cu.dijkstra(0);
    a.eq(bfsU[0], 0);
    a.eq(dijU.dist[0], 0);
    for (let i = 0; i < 200; i++) a.eq(dijU.dist[i], bfsU[i], `unit dijkstra == bfs at ${i}`);

    const dijW = await cw.dijkstra(0);
    a.eq(dijW.dist[0], 0);
    a.ok(Number.isFinite(dijW.dist[V - 1]));

    const prU = await cu.pagerank({ damping: 0.85, iterations: 15, tolerance: 0 });
    let prSum = 0;
    for (let i = 0; i < V; i++) prSum += prU[i];
    a.ok(Math.abs(prSum - 1.0) < 1e-6, `pagerank sums to 1 (${prSum})`);

    const ccU = await cu.components();
    a.eq(ccU.count, 1);

    await cu.persist({ full: true });
    await cw.persist({ full: true });
    a.eq(await cu.verify(), true);
    a.eq(await cw.verify(), true);
    const isDisk = cu.mmapStats().isDisk;
    cu.close();
    cw.close();

    if (isDisk) {
      const ro = CSRGraph.open({ path: dirU, readOnly: true });
      a.eq(ro.nodes, V);
      a.eq(ro.degree(16367), unitEdges.filter((e) => e[0] === 16367).length);
      ro.close();
    }

    // Negative weight on unreachable component MUST still reject dijkstra!
    const cneg = new MMode.CSRGraph({
      path: mkDir('csr_neg'),
      nodes: 4,
      edges: [[0, 1, 1.0], [2, 3, -5.0]],
      directed: true,
    });
    let negErr = false;
    try {
      await cneg.dijkstra(0);
    } catch (_) {
      negErr = true;
    }
    a.eq(negErr, true, 'dijkstra rejects negative weight even on unreachable component');
    cneg.close();
  });

  // 6. Concurrency, prototype pollution, pure-JSON strictness, and P10 disk corruption fail-closed
  t.test('6. Concurrency, prototype pollution/setters, pure-JSON strictness, P10 corruption fail-closed', async (a) => {
    // Prototype pollution & setter guards
    Object.prototype.dims = 8;
    Object.prototype.directed = false;
    Object.prototype.weighted = true;
    Object.prototype.type = 'ip';
    Object.prototype.leafSize = 999999;
    Object.prototype.damping = 999;
    Object.prototype.iterations = -1;
    Object.prototype.resolution = -1;
    let setterFired = 0;
    const trapKeys = ['id', 'distance', 'indices', 'distances', 'dist', 'prev', 'pred', 'path', 'count', 'labels'];
    for (const k of trapKeys) {
      Object.defineProperty(Object.prototype, k, {
        configurable: true,
        set() { setterFired++; },
        get() { return undefined; },
      });
    }
    try {
      const rs = new RStarTree({});
      a.eq(rs.dims, 2);
      rs.insert([0, 0], [1, 1], 1);
      const nr = await rs.nearest([0, 0], 1);
      a.eq(nr[0].id, 1);
      rs.close();

      const kd = new KDTree({ points: [[0, 0], [1, 1]] });
      a.eq(kd.dims, 2);
      a.eq((await kd.knn([0, 0], 1)).indices[0], 0);
      kd.close();

      const bkd = new BKDTree({ values: [1, 2, 3] });
      a.eq(bkd.type, 'f64');
      a.eq(bkd.leafSize, 512);
      bkd.close();

      const g = new Graph({});
      g.addEdge(0, 1, 5.0);
      a.eq(g.hasEdge(1, 0), false); // directed defaulted to true!
      a.eq((await g.shortestPath(0, 1)).dist, 1.0); // weighted defaulted to false!
      a.eq((await g.louvain({})).count >= 1, true);
      g.close();

      const csr = new CSRGraph({ nodes: 2, edges: [[0, 1, 2.0]] });
      a.eq(csr.edgeCount, 1); // directed defaulted to true!
      a.eq((await csr.dijkstra(0)).dist[1], 2.0);
      a.eq((await csr.components()).count, 1);
      a.eq((await csr.pagerank({})).length, 2);
      csr.close();

      a.eq(setterFired, 0, 'Object.prototype setters must NEVER fire on Wave 6 result objects');
    } finally {
      delete Object.prototype.dims;
      delete Object.prototype.directed;
      delete Object.prototype.weighted;
      delete Object.prototype.type;
      delete Object.prototype.leafSize;
      delete Object.prototype.damping;
      delete Object.prototype.iterations;
      delete Object.prototype.resolution;
      for (const k of trapKeys) delete Object.prototype[k];
    }

    // Pure-JSON strictness
    a.throws(() => new RStarTree({ unknownOpt: 1 }));
    a.throws(() => new RStarTree({ readOnly: true }));
    a.throws(() => new RStarTree({}, {}));
    a.throws(() => new RStarTree(() => {}));
    a.throws(() => new KDTree(() => {}));
    a.throws(() => new BKDTree(() => {}));
    a.throws(() => new Graph({ unknownOpt: 1 }));
    a.throws(() => new CSRGraph(() => {}));

    // Concurrent Promise.all reads across all 5 Wave 6 structures
    const rsC = new MMode.RStarTree({ path: mkDir('conc_rs'), dims: 2 });
    for (let i = 0; i < 200; i++) rsC.insert([i, i], [i + 2, i + 2], i);
    const kdC = new MMode.KDTree({ path: mkDir('conc_kd'), points: Float64Array.from({ length: 400 }, (_, i) => i) , dims: 2 });
    const bkC = new MMode.BKDTree({ path: mkDir('conc_bk'), values: Float64Array.from({ length: 400 }, (_, i) => i), dims: 2 });
    const gC = new MMode.Graph({ path: mkDir('conc_g') });
    for (let i = 0; i < 100; i++) gC.addEdge(i, (i + 1) % 100);
    const cC = new MMode.CSRGraph({ path: mkDir('conc_csr'), nodes: 100, edges: Array.from({ length: 100 }, (_, i) => [i, (i + 1) % 100, 1.0]) });

    const resAll = await Promise.all([
      rsC.search([10, 10], [50, 50]),
      rsC.nearest([25, 25], 5),
      kdC.knn([20, 21], 5),
      kdC.box([10, 10], [50, 50]),
      bkC.range([10, 10], [50, 50]),
      bkC.rangeCount([10, 10], [50, 50]),
      gC.bfs(0),
      gC.pageRank({ maxIterations: 10 }),
      cC.bfs(0),
      cC.dijkstra(0),
    ]);
    a.eq(resAll.length, 10);
    rsC.close();
    kdC.close();
    bkC.close();
    gC.close();
    cC.close();

    // P10 Disk corruption fail-closed (idx.mds + s00000000.part dpart header + cross-class open)
    if (mode === 'disk') {
      const corruptCases = [
        {
          name: 'RStarTree',
          open: (p) => RStarTree.open({ path: p }),
          make: async (p) => {
            const x = new RStarTree({ path: p, dims: 2 });
            for (let i = 0; i < 40; i++) x.insert([i, i], [i + 1, i + 1], i);
            await x.persist({ full: true });
            x.close();
          },
        },
        {
          name: 'KDTree',
          open: (p) => KDTree.open({ path: p }),
          make: async (p) => {
            const x = new KDTree({ path: p, points: Float64Array.from({ length: 100 }, (_, i) => i), dims: 2 });
            await x.persist({ full: true });
            x.close();
          },
        },
        {
          name: 'BKDTree',
          open: (p) => BKDTree.open({ path: p }),
          make: async (p) => {
            const x = new BKDTree({ path: p, values: Float64Array.from({ length: 100 }, (_, i) => i), dims: 2 });
            await x.persist({ full: true });
            x.close();
          },
        },
        {
          name: 'Graph',
          open: (p) => Graph.open({ path: p }),
          make: async (p) => {
            const x = new Graph({ path: p });
            for (let i = 0; i < 30; i++) x.addEdge(0, i + 1, 1.0);
            await x.persist({ full: true });
            x.close();
          },
        },
        {
          name: 'CSRGraph',
          open: (p) => CSRGraph.open({ path: p }),
          make: async (p) => {
            const x = new CSRGraph({ path: p, nodes: 10, edges: [[0, 1, 1.0], [1, 2, 2.0]] });
            await x.persist({ full: true });
            x.close();
          },
        },
      ];

      for (const cc of corruptCases) {
        // Flip byte in idx.mds -> open MUST fail closed
        const p1 = mkDir(`cor_idx_${cc.name}`);
        await cc.make(p1);
        const idxFile = new F.Path(`${p1}/idx.mds`);
        const rawIdx = F.readBytes(idxFile);
        rawIdx[0] ^= 0xff;
        F.writeFile(idxFile, rawIdx);
        a.throws(() => cc.open(p1), /corrupt/i, `${cc.name} rejects corrupted idx.mds`);

        // Flip byte in s00000000.part (dpart header magic) -> open MUST fail closed
        const p2 = mkDir(`cor_part_${cc.name}`);
        await cc.make(p2);
        const partFile = new F.Path(`${p2}/s00000000.part`);
        const rawPart = F.readBytes(partFile);
        rawPart[0] ^= 0xff;
        F.writeFile(partFile, rawPart);
        a.throws(() => cc.open(p2), /corrupt/i, `${cc.name} rejects corrupted s00000000.part`);
      }

      // Cross-class open rejection
      const pRs = mkDir('xclass_rs');
      await corruptCases[0].make(pRs);
      a.throws(() => KDTree.open({ path: pRs }), /corrupt|mismatch/i, 'KDTree.open rejects RStarTree');
      a.throws(() => Graph.open({ path: pRs }), /corrupt|mismatch/i, 'Graph.open rejects RStarTree');
      a.throws(() => CSRGraph.open({ path: pRs }), /corrupt|mismatch/i, 'CSRGraph.open rejects RStarTree');
    }
  });

  // 7. Harsh-review regression matrix
  t.test('7. Harsh-review regressions: IEEE-754 bounds, poles/antimeridian, pageRank, detached TA, plain opts', async (a) => {
    // H1: KDTree exact sqrt(3) radius boundary + tie-break determinism
    const kd3 = new MMode.KDTree({ path: mkDir('reg_kd3'), points: [[1, 1, 1]] });
    const r3 = await kd3.radius([0, 0, 0], Math.sqrt(3));
    a.eq(r3.indices.length, 1, 'KDTree.radius hits exact sqrt(3) boundary');
    a.eq(r3.indices[0], 0);
    kd3.close();

    const kdTie = new MMode.KDTree({
      path: mkDir('reg_kdtie'),
      points: [[1.0, Math.pow(2, -26)], [1.0, 0.0]],
    });
    a.eq(kdTie.nearest([0, 0]), 0, 'KDTree.nearest preserves smallest-index tie-breaker');
    a.eq((await kdTie.knn([0, 0], 1)).indices[0], 0, 'KDTree.knn preserves smallest-index tie-breaker');
    kdTie.close();

    // M6: Empty KDTree NaN box rejects synchronously; NaN rejected in nearest/knn/knnMany/radius
    const kdEmpty = new MMode.KDTree({ path: mkDir('reg_kdem'), points: [], dims: 2 });
    a.throws(() => kdEmpty.box([NaN, 0], [1, 1]), RangeError, 'empty KDTree.box rejects NaN synchronously');
    kdEmpty.close();
    const kdFin = new MMode.KDTree({ path: mkDir('reg_kdfin'), points: [[0, 0], [10, 0], [100, 0]] });
    a.throws(() => kdFin.nearest([NaN, 0]), RangeError, 'KDTree.nearest rejects NaN');
    a.throws(() => kdFin.knn([NaN, 0], 1), RangeError, 'KDTree.knn rejects NaN');
    a.throws(() => kdFin.knnMany([NaN, 0], 1), RangeError, 'KDTree.knnMany rejects NaN');
    a.throws(() => kdFin.radius([NaN, 0], 10), RangeError, 'KDTree.radius rejects NaN');

    // C4 + BUG-6: Detached TypedArrays rejected cleanly with TypeError (zero dangling exceptions)
    const ab1 = new ArrayBuffer(16);
    const detF64 = new Float64Array(ab1);
    ab1.transfer();
    a.throws(() => kdFin.knnMany(detF64, 1), TypeError, 'KDTree.knnMany rejects detached Float64Array');
    a.throws(() => kdFin.knn(detF64, 1), TypeError, 'KDTree.knn rejects detached Float64Array');
    a.throws(() => kdFin.radius(detF64, 1), TypeError, 'KDTree.radius rejects detached Float64Array');
    a.throws(() => kdFin.box(detF64, [1, 1]), TypeError, 'KDTree.box rejects detached Float64Array');
    kdFin.close();

    const ab2 = new ArrayBuffer(16);
    const detU32 = new Uint32Array(ab2);
    ab2.transfer();
    a.throws(() => new BKDTree({ values: [], docIds: detU32, type: 'f64' }), TypeError, 'BKDTree rejects detached docIds');

    // L1: Flat KDTree array mutating length during getter
    const mutArr = [1, 2, 3, 4];
    Object.defineProperty(mutArr, 0, { get() { mutArr.length = 3; return 1; } });
    a.throws(() => new KDTree({ points: mutArr, dims: 2 }), RangeError, 'KDTree flat array shrinking length rejects');

    // BUG-3: BKDTree poles (lat=+/-90, meters=0) & antimeridian (lon=+/-180, meters=0 & 1e-9)
    const bkdPole = new MMode.BKDTree({
      path: mkDir('reg_bkdpole'),
      values: [[90, -120], [90, 45], [90, 180], [-90, -170], [-90, 10]],
      type: 'latlon',
      leafSize: 2,
    });
    a.eq(JSON.stringify([...(await bkdPole.distance(90, 45, 0))]), '[0,1,2]', 'BKDTree north pole distance(0)');
    a.eq(JSON.stringify([...(await bkdPole.distance(-90, 99, 0))]), '[3,4]', 'BKDTree south pole distance(0)');
    bkdPole.close();

    const bkdAnti = new MMode.BKDTree({
      path: mkDir('reg_bkdanti'),
      values: [[0, 180], [0, -180]],
      type: 'latlon',
      leafSize: 2,
    });
    a.eq(JSON.stringify([...(await bkdAnti.distance(0, 180, 0))]), '[0,1]', 'BKDTree antimeridian distance(0)');
    a.eq(JSON.stringify([...(await bkdAnti.distance(0, 180, 1e-9))]), '[0,1]', 'BKDTree antimeridian distance(1e-9)');
    bkdAnti.close();

    // BUG-4: BKDTree f64 NaN bounds return empty/0; latlon TypedArray validates coordinate ranges
    const bkdNan = new MMode.BKDTree({
      path: mkDir('reg_bkdnan'),
      values: [-10, 0, 10, NaN, Infinity, -Infinity],
      type: 'f64',
      leafSize: 2,
    });
    a.eq((await bkdNan.range(NaN, NaN)).length, 0, 'BKDTree range(NaN, NaN) empty');
    a.eq((await bkdNan.range(0, NaN)).length, 0, 'BKDTree range(0, NaN) empty');
    a.eq(await bkdNan.rangeCount(-Infinity, NaN), 0, 'BKDTree rangeCount(-Inf, NaN) == 0');
    a.eq((await bkdNan.range(-Infinity, Infinity)).length, 5, 'BKDTree range(-Inf, Inf) excludes NaN');
    bkdNan.close();
    const bkd2dExact = new MMode.BKDTree({
      path: mkDir('reg_bkd2de'),
      values: Array.from({ length: 100 }, (_, i) => [i % 10, Math.floor(i / 10)]),
      dims: 2,
      type: 'f64',
      leafSize: 16,
    });
    a.eq(await bkd2dExact.rangeCount([2, 3], [5, 6]), 16, 'BKDTree 2D rangeCount exact inclusive bounds');
    a.eq((await bkd2dExact.range([2, 3], [5, 6])).length, 16, 'BKDTree 2D range exact inclusive bounds');
    bkd2dExact.close();
    a.throws(() => new BKDTree({ values: new Float64Array([95, 0]), type: 'latlon' }), RangeError, 'BKDTree latlon TA validates lat');
    a.throws(() => new BKDTree({ values: new Float64Array([0, 200]), type: 'latlon' }), RangeError, 'BKDTree latlon TA validates lon');

    // BUG-1, BUG-2, H6, BUG-10: Graph pageRank convergence & strict uint32 option validation
    const gPr = new MMode.Graph({ path: mkDir('reg_gpr'), directed: true, weighted: true });
    gPr.addEdge(0, 1, 1.0, 0);
    gPr.addEdge(1, 2, 1.0, 0);
    gPr.addEdge(2, 1, 1.0, 0);
    const pr5 = await gPr.pageRank({ maxIterations: 5, tolerance: 1e-6 });
    a.eq(pr5.length, 3, 'Graph.pageRank non-converged at maxIterations=5 resolves');
    const pr0 = await gPr.pageRank({ maxIterations: 1, tolerance: 0 });
    a.eq(pr0.length, 3, 'Graph.pageRank tolerance=0 maxIterations=1 resolves');
    for (const badIter of [-1, 0, 1.5, NaN, Infinity, 2 ** 32, '5']) {
      a.throws(() => gPr.pageRank({ maxIterations: badIter }), RangeError, `Graph.pageRank rejects maxIterations=${String(badIter)}`);
    }
    for (const badMask of [-1, 1.5, NaN, Infinity, 2 ** 32, '1']) {
      a.throws(() => gPr.bfs(0, { types: badMask }), RangeError, `Graph.bfs rejects types=${String(badMask)}`);
      a.throws(() => gPr.dfs(0, { types: badMask }), RangeError, `Graph.dfs rejects types=${String(badMask)}`);
      a.throws(() => gPr.shortestPath(0, 1, { types: badMask }), RangeError, `Graph.shortestPath rejects types=${String(badMask)}`);
      a.throws(() => gPr.louvain({ seed: badMask }), RangeError, `Graph.louvain rejects seed=${String(badMask)}`);
    }
    a.throws(() => gPr.louvain(null), TypeError, 'Graph.louvain(null) rejects');
    gPr.close();

    // BUG-8 + BUG-9: CSRGraph -Infinity weight rejected + strict neighbors/weights bounds
    a.throws(() => new CSRGraph({ nodes: 2, edges: [[0, 1, -Infinity]] }), RangeError, 'CSRGraph rejects -Infinity weight');
    const csrB = new MMode.CSRGraph({ path: mkDir('reg_csrb'), nodes: 3, edges: [[0, 1, 2]] });
    a.throws(() => csrB.neighbors(3), RangeError, 'CSRGraph.neighbors(nodes) throws RangeError');
    a.throws(() => csrB.neighbors(1e9), RangeError, 'CSRGraph.neighbors(1e9) throws RangeError');
    a.throws(() => csrB.weights(3), RangeError, 'CSRGraph.weights(nodes) throws RangeError');
    csrB.close();

    // BUG-11: Plain-object options strictness (exotic built-ins rejected)
    for (const exotic of [new Date(), new Map(), new Set(), /re/, new Error()]) {
      a.throws(() => new RStarTree(exotic), TypeError, 'RStarTree rejects exotic opts');
      a.throws(() => new Graph(exotic), TypeError, 'Graph rejects exotic opts');
      const d = new Date();
      d.points = [[0, 0]];
      a.throws(() => new KDTree(d), TypeError, 'KDTree rejects Date opts');
      const m = new Map();
      m.values = [1];
      a.throws(() => new BKDTree(m), TypeError, 'BKDTree rejects Map opts');
      const s = new Set();
      s.nodes = 1;
      s.edges = [];
      a.throws(() => new CSRGraph(s), TypeError, 'CSRGraph rejects Set opts');
    }

    // M1: RStarTree extreme [-1e308, 1e308] + zero-width degenerate boxes split + compact
    const rsExt = new MMode.RStarTree({ path: mkDir('reg_rsext'), dims: 2 });
    for (let i = 0; i < 40; i++) {
      const lo = i % 2 === 0 ? [-1e308, 0] : [0, -1e308];
      const hi = i % 2 === 0 ? [1e308, 0] : [0, 1e308];
      rsExt.insert(lo, hi, i);
    }
    await rsExt.compact();
    a.eq((await rsExt.search([-1, -1], [1, 1])).length, 40, 'RStarTree extreme [-1e308, 1e308] survives split + compact');
    rsExt.close();
  });

try {
  await t.run();
} finally {
  F.removeAll(tmp);
  cleanup();
}
