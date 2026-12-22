// covers: contract dyna:mmapds.CSRGraph -- partitioned CSR graph parity, BFS/Dijkstra/PageRank/components, disk persist/reopen
// covers: contract dyna:mmapds.KDTree -- partitioned leaf-ordered KDTree parity, knn/knnMany/radius/box/nearest/point, disk persist
// covers: contract dyna:mmapds.BKDTree -- partitioned BKDTree f64/i64/ip/latlon parity, range/cidr/box/distance, disk persist
// covers: contract dyna:mmapds.SuffixArray -- partitioned SA-IS + LCP + UTF-16 parity, count/find/countMany/longestRepeat, disk persist
// covers: contract dyna:mmapds.RStarTree -- partitioned R*-tree insert/remove/search/nearest parity, disk persist & reopen
// covers: contract dyna:mmapds.RangeSet -- partitioned B+Tree RangeSet add/remove/contains/encloses/intersects/complement/scan parity
// covers: contract dyna:mmapds.TDigest -- partitioned k1 TDigest add/addMany/quantile/cdf/merge/readOnly parity, disk persist

import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { mmapds, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "wave2");
const m = describeModule("dyna:mmapds");
const tmpRoot = mdsTmpPath("dyna_mmapds_wave2");

function mkPath(sub) {
    return new fs.Path(`${tmpRoot}/${sub}`);
}

function deepEq(t, a, b) {
    t.eq(JSON.stringify(a), JSON.stringify(b));
}

function refBfs(nodes, adj, src) {
    const dist = new Int32Array(nodes).fill(-1);
    dist[src] = 0;
    const q = [src];
    for (let h = 0; h < q.length; h++) {
        const u = q[h];
        for (const [v] of adj[u]) {
            if (dist[v] === -1) { dist[v] = dist[u] + 1; q.push(v); }
        }
    }
    return dist;
}

function refDijkstra(nodes, adj, src) {
    const dist = new Float64Array(nodes).fill(Infinity);
    const prev = new Int32Array(nodes).fill(-1);
    const vis = new Uint8Array(nodes);
    dist[src] = 0;
    for (let iter = 0; iter < nodes; iter++) {
        let u = -1, best = Infinity;
        for (let i = 0; i < nodes; i++) if (!vis[i] && dist[i] < best) { best = dist[i]; u = i; }
        if (u < 0) break;
        vis[u] = 1;
        for (const [v, w] of adj[u]) {
            if (dist[u] + w < dist[v]) { dist[v] = dist[u] + w; prev[v] = u; }
        }
    }
    return { dist, prev };
}

m.test("CSRGraph differential oracle + disk persist + Promise.all", async (t) => {
    const nodes = 80;
    const edges = [];
    const adj = Array.from({ length: nodes }, () => []);
    for (let i = 0; i < nodes; i++) {
        edges.push([i, (i + 1) % nodes, (i % 7) + 1]);
        adj[i].push([(i + 1) % nodes, (i % 7) + 1]);
        if (i % 3 === 0) {
            edges.push([i, (i + 13) % nodes, 2.5]);
            adj[i].push([(i + 13) % nodes, 2.5]);
        }
    }
    const p = mkPath("csr_dir");
    const mg = new mmapds.CSRGraph({ nodes, edges, directed: true, path: p, partitionSize: 65536 });

    t.eq(mg.nodes, nodes);
    t.eq(mg.edgeCount, edges.length);
    for (let v = 0; v < 20; v++) {
        t.eq(mg.degree(v), adj[v].length);
        deepEq(t, Array.from(mg.neighbors(v)), adj[v].map((e) => e[0]));
        deepEq(t, Array.from(mg.weights(v)), adj[v].map((e) => e[1]));
    }

    const [bfs, dij, pr, cc] = await Promise.all([
        mg.bfs(0),
        mg.dijkstra(0),
        mg.pagerank({ damping: 0.85, iterations: 100, tolerance: 1e-10 }),
        mg.components(),
    ]);
    deepEq(t, Array.from(bfs), Array.from(refBfs(nodes, adj, 0)));
    const rdij = refDijkstra(nodes, adj, 0);
    for (let i = 0; i < nodes; i++) t.ok(Math.abs(dij.dist[i] - rdij.dist[i]) < 1e-12);
    let prSum = 0;
    for (let i = 0; i < nodes; i++) { t.ok(pr[i] > 0); prSum += pr[i]; }
    t.ok(Math.abs(prSum - 1.0) < 1e-6);
    t.eq(cc.count, 1);

    await mg.persist();
    t.eq(await mg.verify(), true);
    mg.close();

    if (isDisk) {
        const ro = mmapds.CSRGraph.open({ path: p, readOnly: true });
        t.eq(ro.nodes, nodes);
        deepEq(t, Array.from(await ro.bfs(5)), Array.from(refBfs(nodes, adj, 5)));
        ro.close();
    }
});

m.test("KDTree differential oracle + disk persist", async (t) => {
    const pts = [];
    for (let i = 0; i < 600; i++) {
        pts.push([(i * 37) % 100 - 50, (i * 53) % 100 - 50, (i * 19) % 50]);
    }
    const dist = (a, b) => Math.hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]);
    const refKnn = (q, k) => pts.map((pt, i) => [dist(pt, q), i]).sort((a, b) => a[0] - b[0] || a[1] - b[1]).slice(0, k);
    const p = mkPath("kdtree");
    const mk = new mmapds.KDTree({ points: pts, path: p, partitionSize: 65536 });

    t.eq(mk.size, pts.length);
    t.eq(mk.dims, 3);
    for (let i = 0; i < 20; i++) deepEq(t, Array.from(mk.point(i)), pts[i]);
    t.eq(mk.point(9999), undefined);

    const q = [3.2, -11.7, 14.5];
    const rknn = refKnn(q, 10);
    t.eq(mk.nearest(q), rknn[0][1]);
    const mknn = await mk.knn(q, 10);
    deepEq(t, Array.from(mknn.indices), rknn.map((x) => x[1]));
    for (let i = 0; i < 10; i++) t.ok(Math.abs(mknn.distances[i] - rknn[i][0]) < 1e-12);

    const qMany = new Float64Array([0, 0, 0, 20, -20, 10, -40, 40, 5]);
    const mkm = await mk.knnMany(qMany, 5);
    const expMany = [
        ...refKnn([0, 0, 0], 5).map((x) => x[1]),
        ...refKnn([20, -20, 10], 5).map((x) => x[1]),
        ...refKnn([-40, 40, 5], 5).map((x) => x[1]),
    ];
    deepEq(t, Array.from(mkm.indices), expMany);

    const mrad = await mk.radius(q, 18.0);
    const rrad = pts.map((pt, i) => [dist(pt, q), i]).filter((x) => x[0] <= 18.0).sort((a, b) => a[0] - b[0] || a[1] - b[1]).map((x) => x[1]);
    deepEq(t, Array.from(mrad.indices), rrad);

    const mbox = await mk.box([-15, -20, 5], [25, 10, 30]);
    const rbox = [];
    for (let i = 0; i < pts.length; i++) {
        if (pts[i][0] >= -15 && pts[i][0] <= 25 && pts[i][1] >= -20 && pts[i][1] <= 10 && pts[i][2] >= 5 && pts[i][2] <= 30) rbox.push(i);
    }
    deepEq(t, Array.from(mbox).sort((a, b) => a - b), rbox);

    await mk.persist();
    t.eq(await mk.verify(), true);
    mk.close();

    if (isDisk) {
        const ro = mmapds.KDTree.open({ path: p, readOnly: true });
        t.eq(ro.nearest(q), rknn[0][1]);
        deepEq(t, Array.from(await ro.box([-15, -20, 5], [25, 10, 30])).sort((a, b) => a - b), rbox);
        ro.close();
    }
});

m.test("BKDTree f64/i64/ip/latlon differential oracle + disk persist", async (t) => {
    const pts2d = [];
    const docIds = new Uint32Array(400);
    const expDocs = new Set();
    let expPts = 0;
    for (let i = 0; i < 400; i++) {
        const x = (i * 13) % 100, y = (i * 29) % 100;
        pts2d.push([x, y]);
        docIds[i] = i % 200;
        if (x >= 10 && x <= 50 && y >= 20 && y <= 70) { expDocs.add(docIds[i]); expPts++; }
    }
    const expArr = [...expDocs].sort((a, b) => a - b);
    const p2 = mkPath("bkd_f64");
    const mb2 = new mmapds.BKDTree({ values: pts2d, type: "f64", dims: 2, docIds, leafSize: 32, path: p2 });
    t.eq(mb2.size, 400);
    t.eq(mb2.dims, 2);
    t.eq(mb2.type, "f64");
    deepEq(t, Array.from(await mb2.range([10, 20], [50, 70])), expArr);
    t.eq(await mb2.rangeCount([10, 20], [50, 70]), expPts);
    await mb2.persist();
    t.eq(await mb2.verify(), true);
    mb2.close();
    if (isDisk) {
        const ro2 = mmapds.BKDTree.open({ path: p2, readOnly: true });
        deepEq(t, Array.from(await ro2.range([10, 20], [50, 70])), expArr);
        ro2.close();
    }

    const i64Vals = new BigInt64Array([-1000000000000n, -5n, 0n, 42n, 9000000000000n]);
    const mbi = new mmapds.BKDTree({ values: i64Vals, type: "i64", leafSize: 2 });
    deepEq(t, Array.from(await mbi.range(-10n, 100n)), [1, 2, 3]);
    mbi.close();

    const ips = ["10.0.0.1", "10.0.1.5", "192.168.1.10", "2001:db8::1", "2001:db8:1::5", "::ffff:10.0.0.2"];
    const mbip = new mmapds.BKDTree({ values: ips, type: "ip", leafSize: 2 });
    deepEq(t, Array.from(await mbip.cidr("10.0.0.0/16")), [0, 1, 5]);
    deepEq(t, Array.from(await mbip.cidr("2001:db8::/32")), [3, 4]);
    mbip.close();

    const geo = [[37.7749, -122.4194], [34.0522, -118.2437], [35.6762, 139.6503], [-33.8688, 151.2093], [18.0, 179.5], [18.0, -179.5]];
    const mbg = new mmapds.BKDTree({ values: geo, type: "latlon", leafSize: 2 });
    deepEq(t, Array.from(await mbg.box(10, 40, 170, -170)), [4, 5]);
    deepEq(t, Array.from(await mbg.distance(37.7749, -122.4194, 600000)), [0, 1]);
    mbg.close();
});

m.test("SuffixArray differential oracle (ASCII + UTF-8 + Uint8Array) + disk persist", async (t) => {
    const text = "banana$bandana$cabana$café$🚀rocket🚀$banana";
    const refFind = (s, pat) => {
        if (!pat.length) return [];
        const out = [];
        for (let i = 0; (i = s.indexOf(pat, i)) >= 0; i++) out.push(i);
        return out;
    };
    const p = mkPath("sa_str");
    const ms = new mmapds.SuffixArray({ text, cache: true, path: p });

    const cpLen = [...text].length;
    t.eq(ms.length, text.length);
    const sa = await ms.array();
    t.eq(sa.length, cpLen);
    const lcp = await ms.lcp();
    t.eq(lcp.length, cpLen);
    for (const pat of ["ana", "banana", "🚀", "café", "xyz", ""]) {
        const exp = refFind(text, pat);
        t.eq(ms.count(pat), exp.length);
        deepEq(t, Array.from(await ms.find(pat)).sort((a, b) => a - b), exp);
    }
    deepEq(t, Array.from(await ms.countMany(["ana", "ba", "🚀", "nope"])),
        ["ana", "ba", "🚀", "nope"].map((p2) => refFind(text, p2).length));
    t.eq(ms.longestRepeat().length, "banana".length);

    await ms.persist();
    t.eq(await ms.verify(), true);
    ms.close();

    if (isDisk) {
        const ro = mmapds.SuffixArray.open({ path: p, readOnly: true });
        t.eq(ro.count("ana"), refFind(text, "ana").length);
        deepEq(t, Array.from(await ro.find("🚀")).sort((a, b) => a - b), refFind(text, "🚀"));
        ro.close();
    }

    const raw = new Uint8Array([1, 2, 3, 1, 2, 4, 1, 2, 3, 5]);
    const msb = new mmapds.SuffixArray({ text: raw });
    t.eq(msb.length, raw.length);
    deepEq(t, Array.from(await msb.find(new Uint8Array([1, 2, 3]))).sort((a, b) => a - b), [0, 6]);
    msb.close();
});

m.test("RStarTree differential oracle + remove + disk persist", async (t) => {
    const p = mkPath("rstar");
    const mr = new mmapds.RStarTree({ dims: 2, path: p, partitionSize: 65536 });
    const live = [];
    for (let i = 0; i < 200; i++) {
        const x = (i * 17) % 100;
        const y = (i * 23) % 100;
        const lo = [x, y], hi = [x + 5, y + 7];
        live.push({ lo, hi, id: i });
        mr.insert(lo, hi, i);
    }
    const refSearch = (qlo, qhi) => live
        .filter((b) => b.lo[0] <= qhi[0] && b.hi[0] >= qlo[0] && b.lo[1] <= qhi[1] && b.hi[1] >= qlo[1])
        .map((b) => b.id).sort((a, b) => a - b);
    const sortNum = (a) => Array.from(a).sort((x, y) => x - y);
    t.eq(mr.size, 200);
    t.eq(mr.dims, 2);
    deepEq(t, sortNum(await mr.search([20, 20], [50, 60])), refSearch([20, 20], [50, 60]));

    for (let i = 0; i < 60; i++) {
        const b = live.shift();
        t.eq(mr.remove(b.lo, b.hi, b.id), true);
    }
    t.eq(mr.size, 140);
    deepEq(t, sortNum(await mr.search([20, 20], [50, 60])), refSearch([20, 20], [50, 60]));

    const ptDist = (b, pt) => {
        const dx = pt[0] < b.lo[0] ? b.lo[0] - pt[0] : pt[0] > b.hi[0] ? pt[0] - b.hi[0] : 0;
        const dy = pt[1] < b.lo[1] ? b.lo[1] - pt[1] : pt[1] > b.hi[1] ? pt[1] - b.hi[1] : 0;
        return Math.hypot(dx, dy);
    };
    const mn = await mr.nearest([42.5, 33.1], 8);
    const rn = live.map((b) => ptDist(b, [42.5, 33.1])).sort((a, b) => a - b).slice(0, 8);
    t.eq(mn.length, 8);
    for (let i = 0; i < 8; i++) t.ok(Math.abs(mn[i].distance - rn[i]) < 1e-12);

    await mr.persist();
    t.eq(await mr.verify(), true);
    mr.close();

    if (isDisk) {
        const ro = mmapds.RStarTree.open({ path: p, readOnly: true });
        t.eq(ro.size, 140);
        deepEq(t, sortNum(await ro.search([20, 20], [50, 60])), refSearch([20, 20], [50, 60]));
        ro.close();
    }
});

m.test("RangeSet differential oracle + paginated scan + disk persist", async (t) => {
    const p = mkPath("rset");
    const mr = new mmapds.RangeSet({ path: p, partitionSize: 65536 });
    const ops = [
        ["add", 10, 20], ["add", 30, 40], ["add", 15, 35], ["add", -5, 2],
        ["add", 50, 60], ["add", 60, 70], ["rm", 18, 25], ["rm", 55, 65],
        ["add", 100, 120], ["rm", -10, 0], ["add", 22, 26],
    ];
    for (const [op, a, b] of ops) {
        if (op === "add") mr.add(a, b);
        else mr.remove(a, b);
    }
    const exp = [[0, 2], [10, 18], [22, 40], [50, 55], [65, 70], [100, 120]];
    const expMeasure = exp.reduce((s, [a, b]) => s + (b - a), 0);
    t.eq(mr.size, exp.length);
    t.ok(Math.abs(mr.measure - expMeasure) < 1e-12);
    deepEq(t, await mr.ranges(), exp);
    deepEq(t, await mr.complement(-10, 130), [[-10, 0], [2, 10], [18, 22], [40, 50], [55, 65], [70, 100], [120, 130]]);

    const refContains = (x) => exp.some(([a, b]) => x >= a && x < b);
    const refEncloses = (l, r) => exp.some(([a, b]) => a <= l && r <= b);
    const refIntersects = (l, r) => exp.some(([a, b]) => a < r && l < b);
    for (const x of [-5, 0, 1, 2, 10, 18, 22, 25, 30, 55, 65, 119.9, 120]) t.eq(mr.contains(x), refContains(x));
    for (const [a, b] of [[10, 18], [10, 20], [22, 35], [50, 55], [55, 65], [70, 100]]) {
        t.eq(mr.encloses(a, b), refEncloses(a, b));
        t.eq(mr.intersects(a, b), refIntersects(a, b));
    }

    const scanned = [];
    let after;
    for (;;) {
        const page = await mr.scan(-Infinity, Infinity, after === undefined ? { limit: 2 } : { after, limit: 2 });
        scanned.push(...page.items);
        if (page.done) break;
        after = page.nextCursor;
    }
    deepEq(t, scanned, exp);

    await mr.persist();
    t.eq(await mr.verify(), true);
    mr.close();

    if (isDisk) {
        const ro = mmapds.RangeSet.open({ path: p, readOnly: true });
        deepEq(t, await ro.ranges(), exp);
        ro.close();
    }
});

m.test("TDigest differential oracle + readOnly query + disk persist", async (t) => {
    const vals = new Float64Array(5000);
    for (let i = 0; i < 5000; i++) vals[i] = ((i * 7919) % 10000) / 100.0;
    const sorted = Float64Array.from(vals).sort();
    let sum = 0;
    for (let i = 0; i < sorted.length; i++) sum += sorted[i];
    const p = mkPath("tdigest");
    const mt = new mmapds.TDigest({ compression: 100, path: p });

    await mt.addMany(vals);
    t.eq(mt.count, 5000);
    t.eq(mt.min, sorted[0]);
    t.eq(mt.max, sorted[4999]);
    t.ok(Math.abs(mt.mean - sum / 5000) < 1e-9);
    t.eq(mt.compression, 100);

    const qs = new Float64Array([0.01, 0.1, 0.5, 0.9, 0.99]);
    const mq = await mt.quantiles(qs);
    for (let i = 0; i < qs.length; i++) {
        const exact = sorted[Math.floor(qs[i] * 4999)];
        t.ok(Math.abs(mq[i] - exact) < 2.0);
    }
    const xs = new Float64Array([10, 25, 50, 75, 90]);
    const mc = await mt.cdfs(xs);
    for (let i = 0; i < xs.length; i++) {
        let le = 0;
        for (let j = 0; j < sorted.length; j++) if (sorted[j] <= xs[i]) le++;
        t.ok(Math.abs(mc[i] - le / 5000) < 0.02);
    }

    const mt2 = new mmapds.TDigest({ compression: 100 });
    mt2.add(1000.0, 10);
    mt.merge(mt2);
    t.eq(mt.count, 5010);
    t.eq(mt.max, 1000.0);
    mt2.close();

    await mt.persist();
    t.eq(await mt.verify(), true);
    mt.close();

    if (isDisk) {
        const ro = mmapds.TDigest.open({ path: p, readOnly: true });
        t.eq(ro.count, 5010);
        t.ok(Math.abs(ro.quantile(0.5) - mq[2]) < 2.0);
        t.throws(() => ro.add(1.0));
        ro.close();
    }
});

m.test("Cleanup temporary Wave 2 test directory", async (t) => {
    try { fs.removeAll(new fs.Path(tmpRoot)); } catch (_) {}
    t.ok(true);
});

try {
    await m.run();
} finally {
    cleanup();
}
